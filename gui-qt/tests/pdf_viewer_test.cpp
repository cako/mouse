#include "pdf_viewer_tab.hpp"
#if defined(MOUSE_HAS_MUPDF) || defined(MOUSE_HAS_DJVU)
#include "document_backend.hpp"
#include "mupdf_pdf_view.hpp"
#endif
#ifdef MOUSE_HAS_MUPDF
#include "mupdf_document.hpp"
#endif

#include <QAbstractScrollArea>
#include <QApplication>
#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QGraphicsEffect>
#include <QGuiApplication>
#include <QImage>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QProcess>
#include <QScreen>
#include <QScrollBar>
#include <QStandardPaths>
#include <cmath>
#include <cstdlib>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

#define MOUSE_REQUIRE(cond)                                                               \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::cerr << "Assertion failed: " << #cond << " at " << __FILE__ << ":"       \
                      << __LINE__ << "\n";                                                \
            return 1;                                                                     \
        }                                                                                 \
    } while (false)

struct TempDir {
    std::filesystem::path path;

    TempDir() {
        const auto stamp =
            std::chrono::steady_clock::now().time_since_epoch().count();
        path = std::filesystem::temp_directory_path() /
               ("mouse_qt_pdf_test_" + std::to_string(stamp));
        std::filesystem::create_directories(path);
    }

    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

void write_minimal_pdf(const std::filesystem::path& pdf_path, const std::string& text) {
    const std::string stream_body =
        "BT /F1 18 Tf 72 700 Td (" + text + ") Tj ET\n";

    std::vector<std::string> objs;
    objs.emplace_back("1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n");
    objs.emplace_back("2 0 obj\n<< /Type /Pages /Kids [3 0 R] /Count 1 >>\nendobj\n");
    objs.emplace_back(
        "3 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] "
        "/Resources << /Font << /F1 4 0 R >> >> /Contents 5 0 R >>\nendobj\n");
    objs.emplace_back(
        "4 0 obj\n<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>\nendobj\n");
    {
        std::ostringstream s;
        s << "5 0 obj\n<< /Length " << stream_body.size() << " >>\nstream\n"
          << stream_body << "endstream\nendobj\n";
        objs.push_back(s.str());
    }

    std::ostringstream out;
    out << "%PDF-1.4\n";
    std::vector<std::size_t> offsets(objs.size() + 1, 0);
    for (std::size_t i = 0; i < objs.size(); ++i) {
        offsets[i + 1] = static_cast<std::size_t>(out.tellp());
        out << objs[i];
    }
    const std::size_t xref_pos = static_cast<std::size_t>(out.tellp());
    out << "xref\n0 " << (objs.size() + 1) << "\n";
    out << "0000000000 65535 f \n";
    for (std::size_t i = 1; i <= objs.size(); ++i) {
        out << std::setw(10) << std::setfill('0') << offsets[i] << " 00000 n \n";
    }
    out << "trailer\n<< /Size " << (objs.size() + 1) << " /Root 1 0 R >>\n";
    out << "startxref\n" << xref_pos << "\n%%EOF\n";

    std::ofstream file(pdf_path, std::ios::binary);
    const std::string data = out.str();
    file.write(data.data(), static_cast<std::streamsize>(data.size()));
}

void write_two_page_pdf(const std::filesystem::path& pdf_path,
                        const std::string& page1_text,
                        const std::string& page2_text) {
    const std::string stream1 =
        "BT /F1 14 Tf 72 700 Td (" + page1_text + ") Tj ET\n";
    const std::string stream2 =
        "BT /F1 14 Tf 72 300 Td (" + page2_text + ") Tj ET\n";

    std::vector<std::string> objs;
    objs.emplace_back("1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n");
    objs.emplace_back("2 0 obj\n<< /Type /Pages /Kids [3 0 R 4 0 R] /Count 2 >>\nendobj\n");
    objs.emplace_back(
        "3 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] "
        "/Resources << /Font << /F1 5 0 R >> >> /Contents 6 0 R >>\nendobj\n");
    objs.emplace_back(
        "4 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] "
        "/Resources << /Font << /F1 5 0 R >> >> /Contents 7 0 R >>\nendobj\n");
    objs.emplace_back(
        "5 0 obj\n<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>\nendobj\n");
    {
        std::ostringstream s;
        s << "6 0 obj\n<< /Length " << stream1.size() << " >>\nstream\n"
          << stream1 << "endstream\nendobj\n";
        objs.push_back(s.str());
    }
    {
        std::ostringstream s;
        s << "7 0 obj\n<< /Length " << stream2.size() << " >>\nstream\n"
          << stream2 << "endstream\nendobj\n";
        objs.push_back(s.str());
    }

    std::ostringstream out;
    out << "%PDF-1.4\n";
    std::vector<std::size_t> offsets(objs.size() + 1, 0);
    for (std::size_t i = 0; i < objs.size(); ++i) {
        offsets[i + 1] = static_cast<std::size_t>(out.tellp());
        out << objs[i];
    }
    const std::size_t xref_pos = static_cast<std::size_t>(out.tellp());
    out << "xref\n0 " << (objs.size() + 1) << "\n";
    out << "0000000000 65535 f \n";
    for (std::size_t i = 1; i <= objs.size(); ++i) {
        out << std::setw(10) << std::setfill('0') << offsets[i] << " 00000 n \n";
    }
    out << "trailer\n<< /Size " << (objs.size() + 1) << " /Root 1 0 R >>\n";
    out << "startxref\n" << xref_pos << "\n%%EOF\n";

    std::ofstream file(pdf_path, std::ios::binary);
    const std::string data = out.str();
    file.write(data.data(), static_cast<std::streamsize>(data.size()));
}

void fill_text_block(QImage& img, int x0, int y0, int x1, int y1, int row_step = 4) {
    QPainter p(&img);
    p.setPen(QColor(25, 25, 25));
    for (int y = y0; y <= y1; y += row_step) {
        p.drawLine(x0, y, x1, y);
        if (y + 1 <= y1) {
            p.drawLine(x0, y + 1, x1, y + 1);
        }
    }
}

bool test_compute_content_bounds() {
    // 1. Vertical left-margin watermark / download stamp should be trimmed.
    {
        QImage img(320, 420, QImage::Format_RGB32);
        img.fill(Qt::white);
        fill_text_block(img, 12, 80, 18, 300, 10);
        fill_text_block(img, 50, 50, 270, 370, 4);
        const auto b = mouse::PdfViewerTab::compute_content_bounds(img);
        if (!b.valid || b.left_frac < 0.12 || b.right_frac < 0.84 || b.right_frac > 0.88) {
            std::cerr << "Watermark test failed: valid=" << b.valid
                      << " left=" << b.left_frac << " right=" << b.right_frac << "\n";
            return false;
        }
    }

    // 2. Running header/footer corner page number should be ignored.
    {
        QImage img(320, 420, QImage::Format_RGB32);
        img.fill(Qt::white);
        fill_text_block(img, 290, 8, 305, 16, 2);
        fill_text_block(img, 50, 50, 265, 370, 4);
        const auto b = mouse::PdfViewerTab::compute_content_bounds(img);
        if (!b.valid || b.left_frac < 0.12 || b.left_frac > 0.17 || b.right_frac > 0.88) {
            std::cerr << "Header/footer test failed: valid=" << b.valid
                      << " left=" << b.left_frac << " right=" << b.right_frac << "\n";
            return false;
        }
    }

    // 3. Two-column academic layout should preserve both columns.
    {
        QImage img(320, 420, QImage::Format_RGB32);
        img.fill(Qt::white);
        fill_text_block(img, 40, 50, 150, 370, 4);
        fill_text_block(img, 170, 50, 280, 370, 4);
        const auto b = mouse::PdfViewerTab::compute_content_bounds(img);
        if (!b.valid || b.left_frac > 0.14 || b.right_frac < 0.86) {
            std::cerr << "Two-column test failed: valid=" << b.valid
                      << " left=" << b.left_frac << " right=" << b.right_frac << "\n";
            return false;
        }
    }

    // 4. Left-margin line numbers + right-margin stray text should both be trimmed.
    {
        QImage img(320, 420, QImage::Format_RGB32);
        img.fill(Qt::white);
        fill_text_block(img, 14, 60, 22, 340, 12);
        fill_text_block(img, 60, 50, 250, 370, 4);
        fill_text_block(img, 292, 120, 302, 220, 14);
        const auto b = mouse::PdfViewerTab::compute_content_bounds(img);
        if (!b.valid || b.left_frac < 0.15 || b.right_frac > 0.83) {
            std::cerr << "Margin noise test failed: valid=" << b.valid
                      << " left=" << b.left_frac << " right=" << b.right_frac << "\n";
            return false;
        }
    }

    // 5. Dense tall thin vertical watermark (high ink_frac, narrow width) should be trimmed.
    {
        QImage img(320, 420, QImage::Format_RGB32);
        img.fill(Qt::white);
        fill_text_block(img, 8, 30, 14, 390, 2);
        fill_text_block(img, 55, 60, 265, 360, 6);
        const auto b = mouse::PdfViewerTab::compute_content_bounds(img);
        if (!b.valid || b.left_frac < 0.13 || b.right_frac < 0.82) {
            std::cerr << "Dense vertical watermark test failed: valid=" << b.valid
                      << " left=" << b.left_frac << " right=" << b.right_frac << "\n";
            return false;
        }
    }
    return true;
}

#if defined(MOUSE_HAS_MUPDF) || defined(MOUSE_HAS_DJVU)
bool test_compute_structured_content_bounds() {
    using mouse::PageHorizontalBox;
    using mouse::PdfViewerTab;

    // 1. Rotated vertical watermark in left margin is excluded.
    {
        const std::vector<PageHorizontalBox> primary = {
            PageHorizontalBox{0.02, 0.05, true, false,
                              QStringLiteral("Redistribution subject to SEG license")},
            PageHorizontalBox{0.14, 0.86, false, false, QStringLiteral("Main body line")},
        };
        const auto b = PdfViewerTab::compute_structured_content_bounds(primary, {});
        if (!b.valid || b.left_frac < 0.11 || b.right_frac < 0.85) {
            std::cerr << "Rotated stamp test failed: valid=" << b.valid
                      << " left=" << b.left_frac << " right=" << b.right_frac << "\n";
            return false;
        }
    }

    // 2. Repeated outer-margin boilerplate across pages is excluded (digits ignored).
    {
        const std::vector<PageHorizontalBox> primary = {
            PageHorizontalBox{0.03, 0.11, false, false,
                              QStringLiteral("Downloaded 2026-12-25 Terms of Use")},
            PageHorizontalBox{0.16, 0.84, false, false, QStringLiteral("Body paragraph text")},
            PageHorizontalBox{0.89, 0.96, false, false, QStringLiteral("Copy ID 1042")},
        };
        const std::vector<std::vector<PageHorizontalBox>> neighbors = {{
            PageHorizontalBox{0.03, 0.11, false, false,
                              QStringLiteral("Downloaded 2026-12-24 Terms of Use")},
            PageHorizontalBox{0.89, 0.96, false, false, QStringLiteral("Copy ID 9981")},
        }};
        const auto b = PdfViewerTab::compute_structured_content_bounds(primary, neighbors);
        if (!b.valid || b.left_frac < 0.13 || b.right_frac > 0.87) {
            std::cerr << "Repeated margin test failed: valid=" << b.valid
                      << " left=" << b.left_frac << " right=" << b.right_frac << "\n";
            return false;
        }
    }

    // 3. Full-page scanned image with no text layer returns invalid so pixel fallback runs.
    {
        const std::vector<PageHorizontalBox> primary = {
            PageHorizontalBox{0.0, 1.0, false, true, {}},
        };
        const auto b = PdfViewerTab::compute_structured_content_bounds(primary, {});
        if (b.valid) {
            std::cerr << "Scanned fallback test failed: expected invalid bounds\n";
            return false;
        }
    }

    // 4. Full-page background image WITH OCR text layer uses the text bounds instead.
    {
        const std::vector<PageHorizontalBox> primary = {
            PageHorizontalBox{0.0, 1.0, false, true, {}},
            PageHorizontalBox{0.18, 0.82, false, false, QStringLiteral("OCR body text")},
        };
        const auto b = PdfViewerTab::compute_structured_content_bounds(primary, {});
        if (!b.valid || b.left_frac < 0.15 || b.right_frac > 0.85) {
            std::cerr << "OCR + full-page image test failed: valid=" << b.valid
                      << " left=" << b.left_frac << " right=" << b.right_frac << "\n";
            return false;
        }
    }
    return true;
}
#endif

#ifdef MOUSE_HAS_MUPDF
bool test_select_best_search_hit() {
    using mouse::PdfSearchHit;
    using mouse::PdfViewerTab;

    // 1. Empty hits returns -1.
    {
        const std::vector<PdfSearchHit> empty;
        if (PdfViewerTab::select_best_search_hit(empty, 0, QStringLiteral("anything")) != -1) {
            return false;
        }
    }

    // 2. Empty context_hint falls back to clamped target_occurrence.
    {
        std::vector<PdfSearchHit> hits(3);
        hits[0].page = 0;
        hits[1].page = 1;
        hits[2].page = 2;
        if (PdfViewerTab::select_best_search_hit(hits, -5, QString()) != 0 ||
            PdfViewerTab::select_best_search_hit(hits, 1, QStringLiteral("   ")) != 1 ||
            PdfViewerTab::select_best_search_hit(hits, 99, QString()) != 2) {
            std::cerr << "Fallback clamping test failed\n";
            return false;
        }
    }

    // 3. Multi-hit context disambiguation across pages.
    {
        std::vector<PdfSearchHit> hits(3);
        hits[0].page = 0;
        hits[0].context = QStringLiteral("Introduction to attention mechanism in standard encoders");
        hits[1].page = 2;
        hits[1].context = QStringLiteral("Sparse attention improves long-context memory efficiency");
        hits[2].page = 5;
        hits[2].context = QStringLiteral("Conclusion regarding attention layers and future work");

        if (PdfViewerTab::select_best_search_hit(
                hits, 0, QStringLiteral("sparse attention improves long context memory")) != 1) {
            std::cerr << "Cross-page disambiguation (hit 1) failed\n";
            return false;
        }
        if (PdfViewerTab::select_best_search_hit(
                hits, 0, QStringLiteral("conclusion layers future work")) != 2) {
            std::cerr << "Cross-page disambiguation (hit 2) failed\n";
            return false;
        }
        // Unmatched context falls back to clamped target_occurrence.
        if (PdfViewerTab::select_best_search_hit(
                hits, 2, QStringLiteral("quantum entanglement spectroscopy")) != 2) {
            std::cerr << "Zero-overlap fallback failed\n";
            return false;
        }
    }

    // 4. Ordered bigram overlap breaks unigram ties.
    {
        std::vector<PdfSearchHit> hits(2);
        hits[0].page = 0;
        hits[0].context = QStringLiteral("method optimization with gradient");
        hits[1].page = 1;
        hits[1].context = QStringLiteral("optimization method with gradient");

        if (PdfViewerTab::select_best_search_hit(
                hits, 0, QStringLiteral("optimization method")) != 1) {
            std::cerr << "Ordered bigram preference test failed\n";
            return false;
        }
    }

    // 5. Equal-score tie-breaking by minimal |i - target_occurrence|.
    {
        std::vector<PdfSearchHit> hits(3);
        hits[0].page = 0;
        hits[0].context = QStringLiteral("neural network weights converged");
        hits[1].page = 1;
        hits[1].context = QStringLiteral("unrelated appendix table");
        hits[2].page = 3;
        hits[2].context = QStringLiteral("neural network weights converged");

        if (PdfViewerTab::select_best_search_hit(
                hits, 2, QStringLiteral("neural network weights")) != 2) {
            std::cerr << "Tie-breaking toward target_occurrence=2 failed\n";
            return false;
        }
        if (PdfViewerTab::select_best_search_hit(
                hits, 0, QStringLiteral("neural network weights")) != 0) {
            std::cerr << "Tie-breaking toward target_occurrence=0 failed\n";
            return false;
        }
        if (PdfViewerTab::select_best_search_hit(
                hits, 1, QStringLiteral("neural network weights")) != 0) {
            std::cerr << "Equidistant tie-breaking failed\n";
            return false;
        }
    }

    return true;
}
#endif

bool test_interpolate_content_fit() {
    using Target = mouse::PdfViewerTab::ContentFitTarget;
    const Target a{1.67, 0.44, true};
    const Target b{1.71, 0.56, true};

    // Deadzone plateau near page A keeps page A steady.
    {
        const Target r0 = mouse::PdfViewerTab::interpolate_content_fit(a, b, 0.0);
        const Target r1 = mouse::PdfViewerTab::interpolate_content_fit(a, b, 0.15);
        if (!r0.valid || std::abs(r0.zoom - a.zoom) > 1e-6 ||
            std::abs(r0.center_frac - a.center_frac) > 1e-6 ||
            std::abs(r1.zoom - a.zoom) > 1e-6 ||
            std::abs(r1.center_frac - a.center_frac) > 1e-6) {
            std::cerr << "Interpolate plateau A failed\n";
            return false;
        }
    }

    // Deadzone plateau near page B locks onto page B.
    {
        const Target r0 = mouse::PdfViewerTab::interpolate_content_fit(a, b, 0.85);
        const Target r1 = mouse::PdfViewerTab::interpolate_content_fit(a, b, 1.0);
        if (!r0.valid || std::abs(r0.zoom - b.zoom) > 1e-6 ||
            std::abs(r0.center_frac - b.center_frac) > 1e-6 ||
            std::abs(r1.zoom - b.zoom) > 1e-6 ||
            std::abs(r1.center_frac - b.center_frac) > 1e-6) {
            std::cerr << "Interpolate plateau B failed\n";
            return false;
        }
    }

    // Midpoint is exact geometric zoom mean and arithmetic center midpoint.
    {
        const Target mid = mouse::PdfViewerTab::interpolate_content_fit(a, b, 0.5);
        const double expected_zoom = std::sqrt(a.zoom * b.zoom);
        if (!mid.valid || std::abs(mid.zoom - expected_zoom) > 1e-6 ||
            std::abs(mid.center_frac - 0.50) > 1e-6) {
            std::cerr << "Interpolate midpoint failed: zoom=" << mid.zoom
                      << " center=" << mid.center_frac << "\n";
            return false;
        }
    }

    // Monotonicity across [0, 1].
    {
        double prev_zoom = a.zoom;
        double prev_center = a.center_frac;
        for (int i = 1; i <= 20; ++i) {
            const double t = static_cast<double>(i) / 20.0;
            const Target cur = mouse::PdfViewerTab::interpolate_content_fit(a, b, t);
            if (!cur.valid || cur.zoom + 1e-9 < prev_zoom || cur.center_frac + 1e-9 < prev_center) {
                std::cerr << "Interpolate monotonicity failed at t=" << t << "\n";
                return false;
            }
            prev_zoom = cur.zoom;
            prev_center = cur.center_frac;
        }
    }

    // Invalid side falls back to valid side.
    {
        const Target invalid{};
        const Target only_a = mouse::PdfViewerTab::interpolate_content_fit(a, invalid, 0.6);
        const Target only_b = mouse::PdfViewerTab::interpolate_content_fit(invalid, b, 0.4);
        const Target none = mouse::PdfViewerTab::interpolate_content_fit(invalid, invalid, 0.5);
        if (!only_a.valid || std::abs(only_a.center_frac - a.center_frac) > 1e-6 ||
            !only_b.valid || std::abs(only_b.center_frac - b.center_frac) > 1e-6 || none.valid) {
            std::cerr << "Interpolate invalid fallback failed\n";
            return false;
        }
    }
    return true;
}

#if defined(MOUSE_HAS_MUPDF) || defined(MOUSE_HAS_DJVU)
bool test_compute_scroll_transition() {
    using mouse::MuPdfView;

    // Empty spans.
    if (MuPdfView::compute_scroll_transition({}, 100.0).valid) {
        std::cerr << "Empty scroll transition should be invalid\n";
        return false;
    }

    // Single page.
    {
        const auto tr = MuPdfView::compute_scroll_transition({{0.0, 1000.0}}, 300.0);
        if (!tr.valid || tr.page_a != 0 || tr.page_b != 0 || tr.linear_t != 0.0) {
            std::cerr << "Single page scroll transition failed\n";
            return false;
        }
    }

    // Three pages: mids at 500, 1512, 2524.
    const std::vector<std::pair<double, double>> spans = {
        {0.0, 1000.0},
        {1012.0, 2012.0},
        {2024.0, 3024.0},
    };
    {
        const auto top = MuPdfView::compute_scroll_transition(spans, 200.0);
        if (!top.valid || top.page_a != 0 || top.page_b != 0 || top.linear_t != 0.0) {
            std::cerr << "Top clamp scroll transition failed\n";
            return false;
        }
        const auto mid01 = MuPdfView::compute_scroll_transition(spans, 1006.0);
        if (!mid01.valid || mid01.page_a != 0 || mid01.page_b != 1 ||
            std::abs(mid01.linear_t - 0.5) > 1e-6) {
            std::cerr << "Mid 0->1 scroll transition failed\n";
            return false;
        }
        const auto q12 = MuPdfView::compute_scroll_transition(spans, 1512.0 + 253.0);
        if (!q12.valid || q12.page_a != 1 || q12.page_b != 2 ||
            std::abs(q12.linear_t - 0.25) > 1e-6) {
            std::cerr << "Quarter 1->2 scroll transition failed\n";
            return false;
        }
        const auto bot = MuPdfView::compute_scroll_transition(spans, 2900.0);
        if (!bot.valid || bot.page_a != 2 || bot.page_b != 2 || bot.linear_t != 0.0) {
            std::cerr << "Bottom clamp scroll transition failed\n";
            return false;
        }
    }
    return true;
}
#endif

}  // namespace

int main(int argc, char* argv[]) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);

    MOUSE_REQUIRE(test_compute_content_bounds());
    MOUSE_REQUIRE(test_interpolate_content_fit());
#if defined(MOUSE_HAS_MUPDF) || defined(MOUSE_HAS_DJVU)
    MOUSE_REQUIRE(test_compute_structured_content_bounds());
    MOUSE_REQUIRE(test_compute_scroll_transition());
#endif
#ifdef MOUSE_HAS_MUPDF
    MOUSE_REQUIRE(test_select_best_search_hit());
#endif

    TempDir dir;
    const auto pdf_path = dir.path / "sample.pdf";
    write_minimal_pdf(pdf_path, "Hello Mouse PDF Selection");

    auto* tab = new mouse::PdfViewerTab(
        QStringLiteral("test_doc"),
        QStringLiteral("Sample Paper"),
        QString::fromStdString(pdf_path.string()),
        mouse::PdfReadingState{1, mouse::PdfZoomMode::FitWidth, 1.0, true, false, std::nullopt,
                               std::nullopt},
        mouse::PdfColorMode::Normal,
        false);
    tab->resize(800, 600);
    tab->show();

    std::vector<std::pair<mouse::PdfZoomMode, double>> emitted_zooms;
    QObject::connect(tab, &mouse::PdfViewerTab::zoom_state_changed,
                     [&emitted_zooms](mouse::PdfZoomMode mode, double factor) {
                         emitted_zooms.emplace_back(mode, factor);
                     });

    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 3000) {
        QCoreApplication::processEvents();
        tab->select_current_page_text();
        if (tab->has_text_selection()) {
            break;
        }
    }

    MOUSE_REQUIRE(tab->has_text_selection());
    MOUSE_REQUIRE(tab->selected_text().contains(QStringLiteral("Hello Mouse PDF Selection")));

    std::vector<bool> emitted_centering;
    QObject::connect(tab, &mouse::PdfViewerTab::content_centering_changed,
                     [&emitted_centering](bool enabled) {
                         emitted_centering.push_back(enabled);
                     });

    tab->zoom_in();
    MOUSE_REQUIRE(!emitted_zooms.empty());
    MOUSE_REQUIRE(emitted_zooms.back().first == mouse::PdfZoomMode::Custom);
    MOUSE_REQUIRE(emitted_zooms.back().second > 0.25 && emitted_zooms.back().second <= 4.0);
    // Zooming does not turn off content centering.
    MOUSE_REQUIRE(tab->content_centering());

    tab->set_content_centering(false);
    MOUSE_REQUIRE(!tab->content_centering());
    MOUSE_REQUIRE(!emitted_centering.empty() && !emitted_centering.back());
    // Toggling content centering does not change zoom mode.
    MOUSE_REQUIRE(tab->reading_state().zoom_mode == mouse::PdfZoomMode::Custom);

    tab->fit_to_content();
    MOUSE_REQUIRE(tab->content_centering());
    MOUSE_REQUIRE(emitted_centering.back());
    MOUSE_REQUIRE(tab->reading_state().zoom_mode == mouse::PdfZoomMode::Custom);

    tab->fit_to_width();
    MOUSE_REQUIRE(emitted_zooms.back().first == mouse::PdfZoomMode::FitWidth);
    MOUSE_REQUIRE(emitted_zooms.back().second == 1.0);
    MOUSE_REQUIRE(tab->content_centering());

    // Manual zoom editing via QLineEdit#pdfZoomInput and set_custom_zoom().
    auto* zoom_input = tab->findChild<QLineEdit*>(QStringLiteral("pdfZoomInput"));
    MOUSE_REQUIRE(zoom_input != nullptr);
    zoom_input->setText(QStringLiteral("135%"));
    emit zoom_input->returnPressed();
    QCoreApplication::processEvents();
    MOUSE_REQUIRE(emitted_zooms.back().first == mouse::PdfZoomMode::Custom);
    MOUSE_REQUIRE(emitted_zooms.back().second > 1.34 && emitted_zooms.back().second < 1.36);
    MOUSE_REQUIRE(zoom_input->text() == QStringLiteral("135%"));

    zoom_input->setText(QStringLiteral("999"));
    emit zoom_input->returnPressed();
    QCoreApplication::processEvents();
    MOUSE_REQUIRE(emitted_zooms.back().second == 4.0);
    MOUSE_REQUIRE(zoom_input->text() == QStringLiteral("400%"));

    zoom_input->setText(QStringLiteral("10"));
    emit zoom_input->returnPressed();
    QCoreApplication::processEvents();
    MOUSE_REQUIRE(emitted_zooms.back().second == 0.25);
    MOUSE_REQUIRE(zoom_input->text() == QStringLiteral("25%"));

    tab->set_custom_zoom(1.6);
    QCoreApplication::processEvents();
    MOUSE_REQUIRE(zoom_input->text() == QStringLiteral("160%"));

    tab->clear_text_selection();
    MOUSE_REQUIRE(!tab->has_text_selection());

    tab->set_color_mode(mouse::PdfColorMode::Sepia);
    tab->set_color_mode(mouse::PdfColorMode::Dark);
    tab->set_color_mode(mouse::PdfColorMode::DarkSepia);
    tab->set_color_mode(mouse::PdfColorMode::DuotoneLight);
    tab->set_color_mode(mouse::PdfColorMode::DuotoneDark);
#ifdef MOUSE_HAS_MUPDF
    // Verify no QGraphicsEffect is attached anywhere under MuPdfView.
    for (QWidget* w : tab->findChildren<QWidget*>()) {
        MOUSE_REQUIRE(w->graphicsEffect() == nullptr);
    }

    tab->find_and_jump(QStringLiteral("Selection"));
    MOUSE_REQUIRE(tab->is_find_bar_visible());
    QElapsedTimer search_timer;
    search_timer.start();
    while (search_timer.elapsed() < 2000) {
        QCoreApplication::processEvents();
    }

    auto mupdf = mouse::MuPdfDocument::open(QString::fromStdString(pdf_path.string()));
    MOUSE_REQUIRE(mupdf != nullptr);
    MOUSE_REQUIRE(mupdf->page_count() == 1);

    const QImage normal_img = mupdf->render_page(0, QSize(300, 390), mouse::PdfColorMode::Normal);
    MOUSE_REQUIRE(!normal_img.isNull());
    bool has_dark_ink = false;
    for (int y = 0; y < normal_img.height() && !has_dark_ink; ++y) {
        for (int x = 0; x < normal_img.width(); ++x) {
            if (qRed(normal_img.pixel(x, y)) < 128) {
                has_dark_ink = true;
                break;
            }
        }
    }
    MOUSE_REQUIRE(has_dark_ink);

    const QImage sepia_img = mupdf->render_page(0, QSize(300, 390), mouse::PdfColorMode::Sepia);
    const QImage dark_img = mupdf->render_page(0, QSize(300, 390), mouse::PdfColorMode::Dark);
    const QImage dark_sepia_img =
        mupdf->render_page(0, QSize(300, 390), mouse::PdfColorMode::DarkSepia);
    const QImage duotone_light_img =
        mupdf->render_page(0, QSize(300, 390), mouse::PdfColorMode::DuotoneLight);
    const QImage duotone_dark_img =
        mupdf->render_page(0, QSize(300, 390), mouse::PdfColorMode::DuotoneDark);
    MOUSE_REQUIRE(!sepia_img.isNull());
    MOUSE_REQUIRE(!dark_img.isNull());
    MOUSE_REQUIRE(!dark_sepia_img.isNull());
    MOUSE_REQUIRE(!duotone_light_img.isNull());
    MOUSE_REQUIRE(!duotone_dark_img.isNull());
    // Sepia background should be warm-tinted (R > B); Dark background should be dark (< 40);
    // Dark Sepia should be both dark (< 40) and warm-tinted (R > B);
    // Duotone Light should be warm and light; Duotone Dark should be warm and dark.
    const QRgb sepia_bg = sepia_img.pixel(5, 5);
    const QRgb dark_bg = dark_img.pixel(5, 5);
    const QRgb dark_sepia_bg = dark_sepia_img.pixel(5, 5);
    const QRgb duotone_light_bg = duotone_light_img.pixel(5, 5);
    const QRgb duotone_dark_bg = duotone_dark_img.pixel(5, 5);
    MOUSE_REQUIRE(qRed(sepia_bg) > qBlue(sepia_bg));
    MOUSE_REQUIRE(qRed(dark_bg) < 40 && qGreen(dark_bg) < 40 && qBlue(dark_bg) < 40);
    MOUSE_REQUIRE(qRed(dark_sepia_bg) < 40 && qGreen(dark_sepia_bg) < 40 &&
                  qBlue(dark_sepia_bg) < 40 && qRed(dark_sepia_bg) > qBlue(dark_sepia_bg));
    MOUSE_REQUIRE(qRed(duotone_light_bg) > 200 &&
                  qRed(duotone_light_bg) > qBlue(duotone_light_bg));
    MOUSE_REQUIRE(qRed(duotone_dark_bg) < 45 && qGreen(duotone_dark_bg) < 45 &&
                  qBlue(duotone_dark_bg) < 45 && qRed(duotone_dark_bg) > qBlue(duotone_dark_bg));

    const auto hits = mupdf->search_page(0, QStringLiteral("Selection"));
    MOUSE_REQUIRE(!hits.empty());
    MOUSE_REQUIRE(!hits.front().quads_pt.empty());
    MOUSE_REQUIRE(hits.front().context.contains(QStringLiteral("Hello Mouse PDF Selection")));

    // Multi-page context extraction, disambiguated find_and_jump, cached re-jump, and 25% scroll.
    {
        const auto multi_path = dir.path / "multi.pdf";
        write_two_page_pdf(multi_path,
                           "Gaussian radial basis kernel approximation",
                           "Epanechnikov density kernel estimator");

        auto multi_doc = mouse::MuPdfDocument::open(QString::fromStdString(multi_path.string()));
        MOUSE_REQUIRE(multi_doc != nullptr);
        MOUSE_REQUIRE(multi_doc->page_count() == 2);

        const auto p0_hits = multi_doc->search_page(0, QStringLiteral("kernel"));
        const auto p1_hits = multi_doc->search_page(1, QStringLiteral("kernel"));
        MOUSE_REQUIRE(p0_hits.size() == 1);
        MOUSE_REQUIRE(p1_hits.size() == 1);
        MOUSE_REQUIRE(p0_hits[0].context.contains(QStringLiteral("Gaussian radial basis kernel")));
        MOUSE_REQUIRE(p1_hits[0].context.contains(QStringLiteral("Epanechnikov density kernel")));

        auto* multi_tab = new mouse::PdfViewerTab(
            QStringLiteral("multi_doc"),
            QStringLiteral("Multi Paper"),
            QString::fromStdString(multi_path.string()),
            mouse::PdfReadingState{1, mouse::PdfZoomMode::FitWidth, 1.0, true, false, std::nullopt,
                               std::nullopt},
            mouse::PdfColorMode::Normal,
            false);
        multi_tab->resize(800, 600);
        multi_tab->show();
        QCoreApplication::processEvents();

        multi_tab->find_and_jump(QStringLiteral("kernel"), 0,
                                 QStringLiteral("Epanechnikov density kernel estimator"));
        QElapsedTimer jump_timer;
        jump_timer.start();
        while (jump_timer.elapsed() < 3000 && multi_tab->reading_state().page != 2) {
            QCoreApplication::processEvents();
        }
        MOUSE_REQUIRE(multi_tab->reading_state().page == 2);

        // Second find_and_jump with the same query uses cached search_hits_ immediately.
        multi_tab->find_and_jump(QStringLiteral("KERNEL"), 0,
                                 QStringLiteral("Gaussian radial basis kernel approximation"));
        MOUSE_REQUIRE(multi_tab->reading_state().page == 1);

        // Verify jump_to ~25% viewport offset and resize preservation.
        auto* view = multi_tab->findChild<mouse::MuPdfView*>();
        MOUSE_REQUIRE(view != nullptr);
        view->jump_to(1, QPointF(72.0, 492.0), false);
        QCoreApplication::processEvents();
        auto* vbar = view->verticalScrollBar();
        MOUSE_REQUIRE(vbar != nullptr);
        const int scroll_before_resize = vbar->value();
        MOUSE_REQUIRE(scroll_before_resize > 0);
        MOUSE_REQUIRE(view->current_page() == 1);

        multi_tab->resize(920, 720);
        QCoreApplication::processEvents();
        MOUSE_REQUIRE(view->current_page() == 1);
        MOUSE_REQUIRE(vbar->value() > 0);

        // Verify exact fractional scroll position round-trips across tab reopen and resize.
        multi_tab->close_find_bar();
        QCoreApplication::processEvents();
        view->restore_scroll_anchor(1, 0.22);
        QCoreApplication::processEvents();
        const auto saved_mid = multi_tab->reading_state();
        MOUSE_REQUIRE(saved_mid.page == 2);
        MOUSE_REQUIRE(saved_mid.scroll_y_frac.has_value());
        MOUSE_REQUIRE(std::abs(*saved_mid.scroll_y_frac - 0.22) < 0.01);

        auto* reopened_tab = new mouse::PdfViewerTab(
            QStringLiteral("multi_doc"),
            QStringLiteral("Multi Paper"),
            QString::fromStdString(multi_path.string()),
            saved_mid,
            mouse::PdfColorMode::Normal,
            false);
        reopened_tab->resize(920, 720);
        reopened_tab->show();
        QCoreApplication::processEvents();

        const auto restored_mid = reopened_tab->reading_state();
        MOUSE_REQUIRE(restored_mid.page == 2);
        MOUSE_REQUIRE(restored_mid.scroll_y_frac.has_value());
        MOUSE_REQUIRE(std::abs(*restored_mid.scroll_y_frac - *saved_mid.scroll_y_frac) < 0.01);

        reopened_tab->resize(1100, 820);
        QCoreApplication::processEvents();
        const auto restored_after_resize = reopened_tab->reading_state();
        MOUSE_REQUIRE(restored_after_resize.page == 2);
        MOUSE_REQUIRE(restored_after_resize.scroll_y_frac.has_value());
        MOUSE_REQUIRE(std::abs(*restored_after_resize.scroll_y_frac - *saved_mid.scroll_y_frac) <
                      0.01);
        delete reopened_tab;

        delete multi_tab;
        QCoreApplication::processEvents();
    }
#endif

    // Verify clean destruction (no dangling worker callbacks or Qt6 warnings).
    delete tab;
    QCoreApplication::processEvents();

#ifdef MOUSE_HAS_DJVU
    if (!QStandardPaths::findExecutable(QStringLiteral("c44")).isEmpty() &&
        !QStandardPaths::findExecutable(QStringLiteral("djvused")).isEmpty()) {
        const auto ppm_path = dir.path / "djvu_page.ppm";
        const auto djvu_path = dir.path / "sample.djvu";
        {
            std::ofstream ppm(ppm_path, std::ios::binary);
            ppm << "P6\n200 260\n255\n";
            for (int y = 0; y < 260; ++y) {
                for (int x = 0; x < 200; ++x) {
                    const unsigned char v = (x >= 40 && x < 160 && y >= 40 && y < 60) ? 10 : 250;
                    ppm.put(static_cast<char>(v));
                    ppm.put(static_cast<char>(v));
                    ppm.put(static_cast<char>(v));
                }
            }
        }
        QProcess c44;
        c44.start(QStringLiteral("c44"),
                  {QString::fromStdString(ppm_path.string()),
                   QString::fromStdString(djvu_path.string())});
        MOUSE_REQUIRE(c44.waitForFinished(5000) && c44.exitCode() == 0);

        const auto script_path = dir.path / "djvu_text.dsed";
        {
            std::ofstream dsed(script_path);
            dsed << "select 1\n"
                 << "set-txt\n"
                 << "(page 0 0 200 260\n"
                 << "  (line 40 200 160 220\n"
                 << "    (word 40 200 95 220 \"Hello\")\n"
                 << "    (word 100 200 160 220 \"DjVu\")))\n"
                 << ".\n"
                 << "set-outline\n"
                 << "(bookmarks (\"Introduction\" \"#1\"))\n"
                 << ".\n"
                 << "save\n";
        }
        QProcess djvused;
        djvused.start(QStringLiteral("djvused"),
                      {QString::fromStdString(djvu_path.string()), QStringLiteral("-f"),
                       QString::fromStdString(script_path.string())});
        MOUSE_REQUIRE(djvused.waitForFinished(5000) && djvused.exitCode() == 0);

        QString djvu_err;
        auto djvu_doc =
            mouse::open_document_backend(QString::fromStdString(djvu_path.string()), &djvu_err);
        MOUSE_REQUIRE(djvu_doc != nullptr);
        MOUSE_REQUIRE(djvu_doc->page_count() == 1);
        const QSizeF djvu_pt = djvu_doc->page_point_size(0);
        MOUSE_REQUIRE(djvu_pt.width() > 0.0 && djvu_pt.height() > 0.0);

        const QImage djvu_normal =
            djvu_doc->render_page(0, QSize(200, 260), mouse::PdfColorMode::Normal);
        const QImage djvu_dark =
            djvu_doc->render_page(0, QSize(200, 260), mouse::PdfColorMode::Dark);
        MOUSE_REQUIRE(!djvu_normal.isNull());
        MOUSE_REQUIRE(!djvu_dark.isNull());
        MOUSE_REQUIRE(qRed(djvu_dark.pixel(5, 5)) < 40);

        const auto outline = djvu_doc->load_outline();
        MOUSE_REQUIRE(outline.size() == 1);
        MOUSE_REQUIRE(outline[0].title == QStringLiteral("Introduction"));
        MOUSE_REQUIRE(outline[0].page == 0);

        const auto djvu_all = djvu_doc->select_all_text(0);
        MOUSE_REQUIRE(djvu_all.text == QStringLiteral("Hello DjVu"));
        MOUSE_REQUIRE(djvu_all.quads_pt.size() == 2);

        const auto djvu_hits = djvu_doc->search_page(0, QStringLiteral("DjVu"));
        MOUSE_REQUIRE(djvu_hits.size() == 1);
        MOUSE_REQUIRE(djvu_hits[0].context.contains(QStringLiteral("Hello DjVu")));

        auto* djvu_tab = new mouse::PdfViewerTab(
            QStringLiteral("djvu_doc"),
            QStringLiteral("Sample DjVu"),
            QString::fromStdString(djvu_path.string()),
            mouse::PdfReadingState{1, mouse::PdfZoomMode::FitWidth, 1.0, true, false, std::nullopt,
                               std::nullopt},
            mouse::PdfColorMode::Normal,
            true);
        djvu_tab->resize(800, 600);
        djvu_tab->show();
        QCoreApplication::processEvents();
        MOUSE_REQUIRE(djvu_tab->reading_state().page == 1);
        delete djvu_tab;
        QCoreApplication::processEvents();
    }
#endif

#if defined(MOUSE_HAS_MUPDF) || defined(MOUSE_HAS_DJVU)
    // Verify Evince-style internal link destination preview popup on hover.
    {
        class MockLinkDocument final : public mouse::DocumentBackend {
        public:
            int page_count() const noexcept override { return 2; }
            QSizeF page_point_size(int /*page*/) const override { return QSizeF(612.0, 792.0); }
            std::vector<mouse::PdfOutlineNode> load_outline() const override { return {}; }
            std::vector<mouse::PdfPageLink> page_links(int page) const override {
                if (page != 0) {
                    return {};
                }
                mouse::PdfPageLink link;
                link.rect_pt = QRectF(72.0, 100.0, 48.0, 20.0);
                link.dest_page = 1;
                link.dest_pt = QPointF(72.0, 492.0);
                return {link};
            }
            QImage render_page(int page,
                               QSize target_px,
                               mouse::PdfColorMode /*color_mode*/,
                               std::atomic<bool>* /*abort_flag*/) const override {
                QImage img(target_px, QImage::Format_ARGB32_Premultiplied);
                img.fill(page == 1 ? QColor(245, 248, 255) : QColor(255, 255, 255));
                return img;
            }
            mouse::PdfTextSelection select_range(int, QPointF, QPointF) const override { return {}; }
            mouse::PdfTextSelection select_word_at(int, QPointF) const override { return {}; }
            mouse::PdfTextSelection select_all_text(int) const override { return {}; }
            std::vector<mouse::PdfSearchHit> search_page(int, const QString&) const override {
                return {};
            }
        };

        auto* link_view = new mouse::MuPdfView();
        link_view->resize(800, 600);
        link_view->set_zoom_factor(1.0);
        link_view->set_document(std::make_shared<MockLinkDocument>());
        link_view->show();
        QCoreApplication::processEvents();

        auto* popup = link_view->findChild<QWidget*>(QStringLiteral("linkPreviewPopup"));
        MOUSE_REQUIRE(popup != nullptr);
        MOUSE_REQUIRE(!popup->isVisible());

        // Compute viewport coordinates of point (90, 110) on page 0 using the same DPI scaling.
        const QScreen* scr = link_view->screen() ? link_view->screen() : QGuiApplication::primaryScreen();
        const double dpi = scr ? std::max(72.0, scr->logicalDotsPerInch()) : 96.0;
        const double scale = link_view->effective_zoom_factor() * (dpi / 72.0);
        const double page_w_px = 612.0 * scale;
        const double offset_x = std::max(16.0, (link_view->viewport()->width() - page_w_px) * 0.5);
        const QPointF link_vp_pos(offset_x + 90.0 * scale, 16.0 + 110.0 * scale);
        const QPointF global_pos = link_view->viewport()->mapToGlobal(link_vp_pos);

        QMouseEvent hover_in(QEvent::MouseMove,
                             link_vp_pos,
                             global_pos,
                             Qt::NoButton,
                             Qt::NoButton,
                             Qt::NoModifier);
        QApplication::sendEvent(link_view->viewport(), &hover_in);
        MOUSE_REQUIRE(link_view->viewport()->cursor().shape() == Qt::PointingHandCursor);

        QElapsedTimer preview_timer;
        preview_timer.start();
        while (preview_timer.elapsed() < 2000 && !popup->isVisible()) {
            QCoreApplication::processEvents();
        }
        MOUSE_REQUIRE(popup->isVisible());
        MOUSE_REQUIRE(popup->width() >= 160);
        MOUSE_REQUIRE(popup->height() > 24);

        // Moving off the link should keep the popup visible briefly so the user can move onto it.
        const QPointF off_vp_pos(offset_x + 10.0, 16.0 + 10.0);
        QMouseEvent hover_out(QEvent::MouseMove,
                              off_vp_pos,
                              link_view->viewport()->mapToGlobal(off_vp_pos),
                              Qt::NoButton,
                              Qt::NoButton,
                              Qt::NoModifier);
        QApplication::sendEvent(link_view->viewport(), &hover_out);
        QCoreApplication::processEvents();
        MOUSE_REQUIRE(popup->isVisible());

        // Clicking the preview popup should jump to the destination page and hide the popup.
        const QPointF popup_center(popup->width() * 0.5, popup->height() * 0.5);
        QMouseEvent click_popup(QEvent::MouseButtonPress,
                                popup_center,
                                popup->mapToGlobal(popup_center.toPoint()),
                                Qt::LeftButton,
                                Qt::LeftButton,
                                Qt::NoModifier);
        QApplication::sendEvent(popup, &click_popup);
        QCoreApplication::processEvents();
        MOUSE_REQUIRE(!popup->isVisible());
        MOUSE_REQUIRE(link_view->current_page() == 1);

        // Hover back on page 0 and verify it hides after the grace period when moving off.
        link_view->jump_to(0, QPointF(0.0, 0.0), false);
        if (auto* hbar = link_view->horizontalScrollBar()) {
            hbar->setValue(0);
        }
        QCoreApplication::processEvents();
        QApplication::sendEvent(link_view->viewport(), &hover_in);
        preview_timer.restart();
        while (preview_timer.elapsed() < 2000 && !popup->isVisible()) {
            QCoreApplication::processEvents();
        }
        MOUSE_REQUIRE(popup->isVisible());

        QApplication::sendEvent(link_view->viewport(), &hover_out);
        QElapsedTimer hide_timer;
        hide_timer.start();
        while (hide_timer.elapsed() < 1500 && popup->isVisible()) {
            QCoreApplication::processEvents();
        }
        MOUSE_REQUIRE(!popup->isVisible());

        delete link_view;
        QCoreApplication::processEvents();
    }

    // Double-column detection and sequential column strip layout.
    {
        using mouse::MuPdfView;
        using mouse::PageHorizontalBox;

        // 1. Standard two-column academic page (with a rotated margin stamp).
        std::vector<PageHorizontalBox> two_col;
        two_col.push_back(PageHorizontalBox{
            0.02, 0.05, true, false, QStringLiteral("arXiv:2501.00001v1"), 0.20, 0.80});
        for (int i = 0; i < 8; ++i) {
            const double top = 0.12 + i * 0.06;
            two_col.push_back(PageHorizontalBox{
                0.08, 0.46, false, false, QStringLiteral("Left column line"), top, top + 0.02});
            two_col.push_back(PageHorizontalBox{
                0.54, 0.92, false, false, QStringLiteral("Right column line"), top, top + 0.02});
        }
        const auto segs_two = MuPdfView::detect_page_segments(0, two_col);
        MOUSE_REQUIRE(segs_two.size() == 2);
        MOUSE_REQUIRE(segs_two[0].column_count == 2 && segs_two[0].column_index == 0);
        MOUSE_REQUIRE(segs_two[1].column_count == 2 && segs_two[1].column_index == 1);
        MOUSE_REQUIRE(segs_two[0].right_frac < 0.52);
        MOUSE_REQUIRE(segs_two[1].left_frac > 0.48);

        // 2. Title + abstract above two columns.
        std::vector<PageHorizontalBox> title_two_col = two_col;
        title_two_col.push_back(PageHorizontalBox{
            0.12, 0.88, false, false, QStringLiteral("Paper Title"), 0.04, 0.065});
        title_two_col.push_back(PageHorizontalBox{
            0.14, 0.86, false, false, QStringLiteral("Abstract text"), 0.07, 0.09});
        const auto segs_hdr = MuPdfView::detect_page_segments(0, title_two_col);
        MOUSE_REQUIRE(segs_hdr.size() == 3);
        MOUSE_REQUIRE(segs_hdr[0].column_count == 1);
        MOUSE_REQUIRE(segs_hdr[1].column_count == 2 && segs_hdr[1].column_index == 0);
        MOUSE_REQUIRE(segs_hdr[2].column_count == 2 && segs_hdr[2].column_index == 1);

        // 3. Single-column page stays a single full-page segment.
        std::vector<PageHorizontalBox> single_col;
        for (int i = 0; i < 10; ++i) {
            const double top = 0.10 + i * 0.06;
            single_col.push_back(PageHorizontalBox{
                0.14, 0.86, false, false, QStringLiteral("Full width line"), top, top + 0.02});
        }
        const auto segs_one = MuPdfView::detect_page_segments(0, single_col);
        MOUSE_REQUIRE(segs_one.size() == 1);
        MOUSE_REQUIRE(segs_one[0].column_count == 1);

        // 3b. Two-column page with tiny centered plot/axis labels in the gutter still detects two columns.
        std::vector<PageHorizontalBox> two_col_fig = two_col;
        two_col_fig.push_back(PageHorizontalBox{
            0.490, 0.509, false, false, QStringLiteral("500"), 0.169, 0.174});
        two_col_fig.push_back(PageHorizontalBox{
            0.488, 0.510, false, false, QStringLiteral("x (m)"), 0.181, 0.186});
        two_col_fig.push_back(PageHorizontalBox{
            0.491, 0.503, false, false, QStringLiteral("(b)"), 0.200, 0.207});
        two_col_fig.push_back(PageHorizontalBox{
            0.490, 0.509, false, false, QStringLiteral("500"), 0.299, 0.304});
        two_col_fig.push_back(PageHorizontalBox{
            0.488, 0.510, false, false, QStringLiteral("x (m)"), 0.310, 0.316});
        two_col_fig.push_back(PageHorizontalBox{
            0.492, 0.502, false, false, QStringLiteral("(e)"), 0.336, 0.342});
        const auto segs_fig = MuPdfView::detect_page_segments(0, two_col_fig);
        MOUSE_REQUIRE(segs_fig.size() == 2);
        MOUSE_REQUIRE(segs_fig[0].column_count == 2 && segs_fig[0].column_index == 0);
        MOUSE_REQUIRE(segs_fig[1].column_count == 2 && segs_fig[1].column_index == 1);

        // 3c. Elsevier-style page 1 with centered masthead/header lines crossing the gutter.
        std::vector<PageHorizontalBox> elsevier_p1;
        elsevier_p1.push_back(PageHorizontalBox{
            0.382, 0.620, false, false, QStringLiteral("Contents lists"), 0.079, 0.087});
        elsevier_p1.push_back(PageHorizontalBox{
            0.360, 0.643, false, false, QStringLiteral("Journal Name"), 0.110, 0.126});
        elsevier_p1.push_back(PageHorizontalBox{
            0.338, 0.664, false, false, QStringLiteral("journal homepage"), 0.149, 0.158});
        elsevier_p1.push_back(PageHorizontalBox{
            0.339, 0.940, false, false, QStringLiteral("Abstract line 1"), 0.338, 0.347});
        elsevier_p1.push_back(PageHorizontalBox{
            0.339, 0.681, false, false, QStringLiteral("Abstract last line"), 0.531, 0.540});
        for (int i = 0; i < 16; ++i) {
            const double top = 0.57 + i * 0.015;
            elsevier_p1.push_back(PageHorizontalBox{
                0.063, 0.491, false, false, QStringLiteral("Left column prose"), top, top + 0.01});
            elsevier_p1.push_back(PageHorizontalBox{
                0.515, 0.942, false, false, QStringLiteral("Right column prose"), top, top + 0.01});
        }
        const auto segs_els = MuPdfView::detect_page_segments(0, elsevier_p1);
        MOUSE_REQUIRE(segs_els.size() == 3);
        MOUSE_REQUIRE(segs_els[0].column_count == 1);
        MOUSE_REQUIRE(segs_els[1].column_count == 2 && segs_els[1].column_index == 0);
        MOUSE_REQUIRE(segs_els[2].column_count == 2 && segs_els[2].column_index == 1);

        // 3d. Three-column layout (Science/Nature style) detects all 3 columns.
        std::vector<PageHorizontalBox> three_col;
        for (int i = 0; i < 10; ++i) {
            const double top = 0.12 + i * 0.07;
            three_col.push_back(PageHorizontalBox{
                0.06, 0.32, false, false, QStringLiteral("Col 1 prose"), top, top + 0.02});
            three_col.push_back(PageHorizontalBox{
                0.37, 0.63, false, false, QStringLiteral("Col 2 prose"), top, top + 0.02});
            three_col.push_back(PageHorizontalBox{
                0.68, 0.94, false, false, QStringLiteral("Col 3 prose"), top, top + 0.02});
        }
        const auto segs_three = MuPdfView::detect_page_segments(0, three_col);
        MOUSE_REQUIRE(segs_three.size() == 3);
        MOUSE_REQUIRE(segs_three[0].column_count == 3 && segs_three[0].column_index == 0);
        MOUSE_REQUIRE(segs_three[1].column_count == 3 && segs_three[1].column_index == 1);
        MOUSE_REQUIRE(segs_three[2].column_count == 3 && segs_three[2].column_index == 2);

        // 3e. Asymmetric margin notes beside a single body column must NOT falsely split.
        std::vector<PageHorizontalBox> margin_notes;
        for (int i = 0; i < 12; ++i) {
            const double top = 0.10 + i * 0.06;
            margin_notes.push_back(PageHorizontalBox{
                0.12, 0.56, false, false, QStringLiteral("Main body text"), top, top + 0.02});
        }
        for (int i = 0; i < 6; ++i) {
            const double top = 0.15 + i * 0.10;
            margin_notes.push_back(PageHorizontalBox{
                0.80, 0.88, false, false, QStringLiteral("Margin note"), top, top + 0.02});
        }
        const auto segs_margin = MuPdfView::detect_page_segments(0, margin_notes);
        MOUSE_REQUIRE(segs_margin.size() == 1);
        MOUSE_REQUIRE(segs_margin[0].column_count == 1);

        // 3f. Sub-band fallback catches a page with many centered header/abstract lines
        //     obscuring the gutter in the top half and crisp two-column body below.
        std::vector<PageHorizontalBox> obscured_top;
        for (int i = 0; i < 12; ++i) {
            const double top = 0.06 + i * 0.032;
            obscured_top.push_back(PageHorizontalBox{
                0.28, 0.72, false, false, QStringLiteral("Centered header/abstract"), top, top + 0.02});
        }
        for (int i = 0; i < 12; ++i) {
            const double top = 0.52 + i * 0.035;
            obscured_top.push_back(PageHorizontalBox{
                0.08, 0.46, false, false, QStringLiteral("Left body line"), top, top + 0.02});
            obscured_top.push_back(PageHorizontalBox{
                0.54, 0.92, false, false, QStringLiteral("Right body line"), top, top + 0.02});
        }
        const auto segs_sub = MuPdfView::detect_page_segments(0, obscured_top);
        MOUSE_REQUIRE(segs_sub.size() == 3);
        MOUSE_REQUIRE(segs_sub[0].column_count == 1);
        MOUSE_REQUIRE(segs_sub[1].column_count == 2 && segs_sub[1].column_index == 0);
        MOUSE_REQUIRE(segs_sub[2].column_count == 2 && segs_sub[2].column_index == 1);

        // 3g. Ultra-tight IEEE Transactions gutter (0.8% wide: 0.496..0.504).
        std::vector<PageHorizontalBox> tight_ieee;
        for (int i = 0; i < 20; ++i) {
            const double top = 0.08 + i * 0.04;
            tight_ieee.push_back(PageHorizontalBox{
                0.078, 0.496, false, false, QStringLiteral("Left IEEE line"), top, top + 0.02});
            tight_ieee.push_back(PageHorizontalBox{
                0.504, 0.922, false, false, QStringLiteral("Right IEEE line"), top, top + 0.02});
        }
        const auto segs_ieee = MuPdfView::detect_page_segments(0, tight_ieee);
        MOUSE_REQUIRE(segs_ieee.size() == 2);
        MOUSE_REQUIRE(segs_ieee[0].column_count == 2 && segs_ieee[0].column_index == 0);
        MOUSE_REQUIRE(segs_ieee[1].column_count == 2 && segs_ieee[1].column_index == 1);

        // 3h. Image-based fallback for scanned PDFs / DjVu without a text layer.
        auto make_scan_canvas = []() {
            QImage img(400, 520, QImage::Format_ARGB32);
            img.fill(Qt::white);
            return img;
        };
        auto draw_lines = [](QImage& img, int x0, int x1, int y0, int y1, int step = 9) {
            QPainter p(&img);
            const QColor ink(25, 25, 25);
            // Draw font-independent pseudo-glyph strokes so offscreen CI runners
            // without DejaVu Serif installed produce deterministic ink patterns.
            int line_idx = 0;
            for (int y = y0; y + 6 < y1; y += step, ++line_idx) {
                int x = x0 + (line_idx % 3);
                int word_idx = line_idx * 5;
                while (x + 2 < x1) {
                    const int glyphs = 3 + ((word_idx * 7 + line_idx * 3) % 6);
                    for (int g = 0; g < glyphs && x + 2 <= x1; ++g) {
                        const int gw = ((g + word_idx) % 3 == 0) ? 2 : 1;
                        const int h = ((g + word_idx) % 4 == 0) ? 5 : 4;
                        p.fillRect(x, y + (5 - h), gw, h, ink);
                        x += gw + 1;
                    }
                    x += 3;  // word space
                    ++word_idx;
                }
            }
        };

        // Synthetic scanned 2-column page.
        QImage scan_two = make_scan_canvas();
        draw_lines(scan_two, 30, 188, 50, 460);
        draw_lines(scan_two, 212, 370, 50, 460);
        const auto scan_two_segs = MuPdfView::detect_page_segments_from_image(0, scan_two);
        MOUSE_REQUIRE(scan_two_segs.size() == 2);
        MOUSE_REQUIRE(scan_two_segs[0].column_count == 2 && scan_two_segs[0].column_index == 0);
        MOUSE_REQUIRE(scan_two_segs[1].column_count == 2 && scan_two_segs[1].column_index == 1);
        MOUSE_REQUIRE(scan_two_segs[0].right_frac < 0.52);
        MOUSE_REQUIRE(scan_two_segs[1].left_frac > 0.48);

        // Synthetic scanned title + bordered abstract box + 2-column body + footnotes.
        QImage scan_p1 = make_scan_canvas();
        {
            QPainter p(&scan_p1);
            const QColor title_ink(20, 20, 20);
            for (int y : {72, 100}) {
                // Ensure continuous title glyph strokes cross the page center so
                // the title is recognized as a full-width 1-column header band.
                for (int x = 52; x + 3 <= 348; x += 4) {
                    const bool in_center = (x >= 175 && x <= 225);
                    if (!in_center && ((x / 4 + y) % 9 == 0)) {
                        continue;  // word space away from center
                    }
                    p.fillRect(x, y, 2, 10, title_ink);
                }
            }
            p.setPen(QPen(QColor(30, 30, 30), 1));
            p.setBrush(Qt::NoBrush);
            p.drawRect(30, 170, 160, 150);  // Left abstract box
            p.drawRect(210, 170, 160, 150); // Right abstract box
        }
        draw_lines(scan_p1, 38, 182, 180, 310);
        draw_lines(scan_p1, 218, 362, 180, 310);
        draw_lines(scan_p1, 30, 188, 340, 440);
        draw_lines(scan_p1, 212, 370, 340, 440);
        draw_lines(scan_p1, 30, 370, 460, 488, 8);  // Footnotes
        const auto scan_p1_segs = MuPdfView::detect_page_segments_from_image(0, scan_p1);
        MOUSE_REQUIRE(scan_p1_segs.size() >= 3);
        MOUSE_REQUIRE(scan_p1_segs[0].column_count == 1);
        MOUSE_REQUIRE(scan_p1_segs[1].column_count == 2 && scan_p1_segs[1].column_index == 0);
        MOUSE_REQUIRE(scan_p1_segs[2].column_count == 2 && scan_p1_segs[2].column_index == 1);

        // Synthetic scanned 3-column page.
        QImage scan_three = make_scan_canvas();
        draw_lines(scan_three, 24, 126, 60, 460);
        draw_lines(scan_three, 148, 250, 60, 460);
        draw_lines(scan_three, 272, 376, 60, 460);
        const auto scan_three_segs = MuPdfView::detect_page_segments_from_image(0, scan_three);
        MOUSE_REQUIRE(scan_three_segs.size() == 3);
        MOUSE_REQUIRE(scan_three_segs[0].column_count == 3 && scan_three_segs[0].column_index == 0);
        MOUSE_REQUIRE(scan_three_segs[1].column_count == 3 && scan_three_segs[1].column_index == 1);
        MOUSE_REQUIRE(scan_three_segs[2].column_count == 3 && scan_three_segs[2].column_index == 2);

        // Synthetic scanned single-column page must NOT split.
        QImage scan_one = make_scan_canvas();
        draw_lines(scan_one, 45, 355, 50, 460);
        const auto scan_one_segs = MuPdfView::detect_page_segments_from_image(0, scan_one);
        MOUSE_REQUIRE(scan_one_segs.size() == 1);
        MOUSE_REQUIRE(scan_one_segs[0].column_count == 1);

        // Local scanned PDF regression test (skipped when local library file is absent).
        const std::filesystem::path margrave_pdf =
            "/home/cdacosta/Mouseion/Margrave - 1998 - Theory of nonstationary linear filtering "
            "in the Fourier domain with application to time-variant filtering.pdf";
        if (std::filesystem::exists(margrave_pdf)) {
            QString m_err;
            auto m_doc =
                mouse::open_document_backend(QString::fromStdString(margrave_pdf.string()), &m_err);
            MOUSE_REQUIRE(m_doc != nullptr);
            for (int p = 0; p < 3 && p < m_doc->page_count(); ++p) {
                const auto segs = MuPdfView::probe_page_segments(*m_doc, p);
                const bool has_two_col = std::any_of(
                    segs.begin(), segs.end(),
                    [](const MuPdfView::ReadingSegment& s) { return s.column_count == 2; });
                MOUSE_REQUIRE(has_two_col);
            }
        }

        // 4. Enabling column mode keeps intact pages and pans diagonally across columns.
        const auto col_pdf = dir.path / "col_layout.pdf";
        write_minimal_pdf(col_pdf, "Column layout test");
        QString err;
        auto backend = mouse::open_document_backend(QString::fromStdString(col_pdf.string()), &err);
        MOUSE_REQUIRE(backend != nullptr);

        auto* col_view = new MuPdfView();
        col_view->resize(800, 600);
        col_view->set_document(backend);
        col_view->show();
        QCoreApplication::processEvents();
        const int normal_max_y = col_view->verticalScrollBar()->maximum();

        col_view->set_page_segments(0, segs_two);
        col_view->set_column_mode(true);
        QCoreApplication::processEvents();
        MOUSE_REQUIRE(col_view->column_mode());
        MOUSE_REQUIRE(col_view->active_column_index() == 0);
        MOUSE_REQUIRE(col_view->verticalScrollBar()->maximum() > normal_max_y);
        MOUSE_REQUIRE(col_view->horizontalScrollBar()->maximum() > 0);

        // Scroll to the bottom of column 0, then send a wheel-down event to pan to column 1.
        col_view->verticalScrollBar()->setValue(col_view->verticalScrollBar()->maximum());
        QCoreApplication::processEvents();
        const QPointF vp_center(col_view->viewport()->width() * 0.5,
                                col_view->viewport()->height() * 0.5);
        QWheelEvent wheel_down(vp_center,
                               col_view->viewport()->mapToGlobal(vp_center.toPoint()),
                               QPoint(0, 0),
                               QPoint(0, -120),
                               Qt::NoButton,
                               Qt::NoModifier,
                               Qt::NoScrollPhase,
                               false);
        QApplication::sendEvent(col_view->viewport(), &wheel_down);
        QCoreApplication::processEvents();
        MOUSE_REQUIRE(col_view->active_column_index() == 1);

        // 5. Center + Columns keeps the active column strictly centered at every zoom level
        //    (zoomed out non-scrollable, intermediate scrollable where hbar clamps, and zoomed in).
        col_view->set_column_context_visible(true);
        const auto check_active_col_centered = [&](double zoom, const char* label) -> int {
            col_view->set_zoom_factor(zoom);
            QCoreApplication::processEvents();
            const int active = col_view->active_column_index();
            const auto& seg = segs_two[static_cast<std::size_t>(active)];
            const double center_frac = 0.5 * (seg.left_frac + seg.right_frac);
            const auto vp_rect = col_view->page_viewport_rect(0);
            MOUSE_REQUIRE(vp_rect.has_value());
            const double col_center_vp_x = vp_rect->left() + center_frac * vp_rect->width();
            const double vp_mid_x = 0.5 * static_cast<double>(col_view->viewport()->width());
            if (std::abs(col_center_vp_x - vp_mid_x) > 1.0) {
                std::cerr << "Center+Columns off-center (" << label << ", zoom=" << zoom
                          << ", col=" << active << "): col_center=" << col_center_vp_x
                          << " vp_mid=" << vp_mid_x << "\n";
                return 1;
            }
            return 0;
        };
        for (double zoom : {0.35, 0.75, 1.05, 1.25, 1.6, 2.5}) {
            MOUSE_REQUIRE(check_active_col_centered(zoom, "col1") == 0);
        }
        // Switch back to column 0 by using a fresh column view at the left column.
        auto* col0_view = new MuPdfView();
        col0_view->resize(800, 600);
        col0_view->set_document(backend);
        col0_view->show();
        QCoreApplication::processEvents();
        col0_view->set_page_segments(0, segs_two);
        col0_view->set_column_context_visible(true);
        col0_view->set_column_mode(true);
        QCoreApplication::processEvents();
        MOUSE_REQUIRE(col0_view->active_column_index() == 0);
        for (double zoom : {0.35, 0.75, 1.05, 1.25, 1.6, 2.5}) {
            col0_view->set_zoom_factor(zoom);
            QCoreApplication::processEvents();
            const auto& seg = segs_two[0];
            const double center_frac = 0.5 * (seg.left_frac + seg.right_frac);
            const auto vp_rect = col0_view->page_viewport_rect(0);
            MOUSE_REQUIRE(vp_rect.has_value());
            const double col_center_vp_x = vp_rect->left() + center_frac * vp_rect->width();
            const double vp_mid_x = 0.5 * static_cast<double>(col0_view->viewport()->width());
            MOUSE_REQUIRE(std::abs(col_center_vp_x - vp_mid_x) <= 1.0);
        }
        // Also verify set_zoom_anchored keeps the column centered.
        col0_view->set_zoom_anchored(1.2, QPointF(150.0, 200.0));
        QCoreApplication::processEvents();
        {
            const auto& seg = segs_two[0];
            const double center_frac = 0.5 * (seg.left_frac + seg.right_frac);
            const auto vp_rect = col0_view->page_viewport_rect(0);
            MOUSE_REQUIRE(vp_rect.has_value());
            const double col_center_vp_x = vp_rect->left() + center_frac * vp_rect->width();
            const double vp_mid_x = 0.5 * static_cast<double>(col0_view->viewport()->width());
            MOUSE_REQUIRE(std::abs(col_center_vp_x - vp_mid_x) <= 1.0);
        }
        // Also verify extreme narrow column (near left edge) is still centered when zoomed out.
        const std::vector<MuPdfView::ReadingSegment> segs_edge{
            MuPdfView::ReadingSegment{0, 0.01, 0.09, 0.0, 1.0, 0, 2},
            MuPdfView::ReadingSegment{0, 0.91, 0.99, 0.0, 1.0, 1, 2},
        };
        col0_view->set_page_segments(0, segs_edge);
        col0_view->set_zoom_factor(0.5);
        QCoreApplication::processEvents();
        {
            const auto& seg = segs_edge[0];
            const double center_frac = 0.5 * (seg.left_frac + seg.right_frac);
            const auto vp_rect = col0_view->page_viewport_rect(0);
            MOUSE_REQUIRE(vp_rect.has_value());
            const double col_center_vp_x = vp_rect->left() + center_frac * vp_rect->width();
            const double vp_mid_x = 0.5 * static_cast<double>(col0_view->viewport()->width());
            MOUSE_REQUIRE(std::abs(col_center_vp_x - vp_mid_x) <= 1.0);
        }
        delete col0_view;
        QCoreApplication::processEvents();

        col_view->set_column_mode(false);
        QCoreApplication::processEvents();
        MOUSE_REQUIRE(!col_view->column_mode());
        delete col_view;
        QCoreApplication::processEvents();
    }
#endif

    // Standalone file doc_id helpers and live auto-reload behavior.
    {
        TempDir watch_dir;
        const auto watched_pdf = watch_dir.path / "draft.pdf";
        write_minimal_pdf(watched_pdf, "Draft version 1");
        const QString qpath = QString::fromStdString(watched_pdf.string());
        const QString standalone_id = mouse::PdfViewerTab::standalone_doc_id(qpath);
        MOUSE_REQUIRE(mouse::PdfViewerTab::is_standalone_doc_id(standalone_id));
        MOUSE_REQUIRE(!mouse::PdfViewerTab::is_standalone_doc_id(QStringLiteral("doc-123")));

        // Library tab defaults to auto-reload OFF; standalone tab defaults to ON.
        {
            mouse::PdfViewerTab lib_tab(QStringLiteral("doc-123"), QStringLiteral("Lib"), qpath);
            MOUSE_REQUIRE(!lib_tab.auto_reload());
            lib_tab.set_auto_reload(true);
            MOUSE_REQUIRE(lib_tab.auto_reload());
            lib_tab.set_auto_reload(false);
            MOUSE_REQUIRE(!lib_tab.auto_reload());
        }

        mouse::PdfViewerTab live_tab(standalone_id, QStringLiteral("draft.pdf"), qpath);
        MOUSE_REQUIRE(live_tab.auto_reload());
        MOUSE_REQUIRE(live_tab.is_document_ready());

        QString last_status;
        QObject::connect(&live_tab, &mouse::PdfViewerTab::status_message, &live_tab,
                         [&last_status](const QString& msg) { last_status = msg; });

        // 1. Atomic rename replacement (simulating pdflatex/latexmk) triggers auto-reload.
        const auto tmp_pdf = watch_dir.path / "draft.tmp.pdf";
        write_minimal_pdf(tmp_pdf, "Draft version 2 with updated text content");
        std::error_code rename_ec;
        std::filesystem::rename(tmp_pdf, watched_pdf, rename_ec);
        if (rename_ec) {
            std::cerr << "rename failed: " << rename_ec.message() << "\n";
        }
        MOUSE_REQUIRE(!rename_ec);

        QElapsedTimer wait;
        wait.start();
        while (wait.elapsed() < 3000 && !last_status.startsWith(QLatin1String("Reloaded "))) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 25);
        }
        MOUSE_REQUIRE(last_status.startsWith(QLatin1String("Reloaded ")));
        MOUSE_REQUIRE(live_tab.is_document_ready());

        // 2. Manual reload on a corrupt/truncated file keeps the document ready and reports error.
        last_status.clear();
        {
            std::ofstream bad(watched_pdf, std::ios::binary | std::ios::trunc);
            bad << "not a valid pdf";
        }
        live_tab.reload_document(true);
        wait.restart();
        while (wait.elapsed() < 3000 && !last_status.startsWith(QLatin1String("Reload failed:"))) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 25);
        }
        MOUSE_REQUIRE(last_status.startsWith(QLatin1String("Reload failed:")));
        MOUSE_REQUIRE(live_tab.is_document_ready());

#if defined(__linux__) && defined(MOUSE_HAS_MUPDF)
        // 3. Repeatedly opening a valid 0-page PDF must not leak MuPDF document FDs.
        {
            const auto zero_page_pdf = watch_dir.path / "empty_pages.pdf";
            {
                std::ofstream f(zero_page_pdf, std::ios::binary | std::ios::trunc);
                f << "%PDF-1.4\n"
                     "1 0 obj << /Type /Catalog /Pages 2 0 R >> endobj\n"
                     "2 0 obj << /Type /Pages /Kids [] /Count 0 >> endobj\n"
                     "xref\n0 3\n"
                     "0000000000 65535 f \n"
                     "0000000009 00000 n \n"
                     "0000000058 00000 n \n"
                     "trailer << /Size 3 /Root 1 0 R >>\n"
                     "startxref\n115\n%%EOF\n";
            }
            const auto count_open_fds = []() -> int {
                return static_cast<int>(
                    QDir(QStringLiteral("/proc/self/fd")).entryList(QDir::NoDotAndDotDot |
                                                                    QDir::AllEntries).size());
            };
            const QString zero_path = QString::fromStdString(zero_page_pdf.string());
            const int fds_before = count_open_fds();
            for (int i = 0; i < 16; ++i) {
                QString err;
                auto doc = mouse::MuPdfDocument::open(zero_path, &err);
                MOUSE_REQUIRE(!doc);
            }
            const int fds_after = count_open_fds();
            MOUSE_REQUIRE(fds_after <= fds_before + 1);
        }
#endif
    }

#if defined(MOUSE_HAS_MUPDF) || defined(MOUSE_HAS_DJVU)
    // Triple-click sentence boundary helper tests.
    {
        auto slice = [](const QString& text, int anchor) {
            const auto [s, e] = mouse::find_sentence_bounds(text, anchor);
            return text.mid(s, e - s);
        };

        MOUSE_REQUIRE(mouse::find_sentence_bounds(QString(), 0) == std::pair(0, 0));
        MOUSE_REQUIRE(slice(QStringLiteral("Hello"), 2) == QStringLiteral("Hello"));

        const QString two = QStringLiteral("First sentence. Second sentence!");
        MOUSE_REQUIRE(slice(two, 0) == QStringLiteral("First sentence."));
        MOUSE_REQUIRE(slice(two, 14) == QStringLiteral("First sentence."));
        MOUSE_REQUIRE(slice(two, 16) == QStringLiteral("Second sentence!"));
        MOUSE_REQUIRE(slice(two, 30) == QStringLiteral("Second sentence!"));

        // Academic abbreviations, initials, and decimals must not split sentences.
        const QString acad = QStringLiteral(
            "Smith et al. (2024) show e.g. 98.5% accuracy in Fig. 2. Next sentence.");
        const int acc_idx = static_cast<int>(acad.indexOf(QStringLiteral("accuracy")));
        MOUSE_REQUIRE(slice(acad, acc_idx) ==
                      QStringLiteral("Smith et al. (2024) show e.g. 98.5% accuracy in Fig. 2."));
        const int next_idx = static_cast<int>(acad.indexOf(QStringLiteral("Next")));
        MOUSE_REQUIRE(slice(acad, next_idx) == QStringLiteral("Next sentence."));

        const QString initial = QStringLiteral("J. Smith proposed this. Another one.");
        MOUSE_REQUIRE(slice(initial, 10) == QStringLiteral("J. Smith proposed this."));

        const QString quoted = QStringLiteral("He asked \"why?\" Then he left.");
        MOUSE_REQUIRE(slice(quoted, 3) == QStringLiteral("He asked \"why?\""));
        MOUSE_REQUIRE(slice(quoted, 20) == QStringLiteral("Then he left."));
    }
#endif

#ifdef MOUSE_HAS_MUPDF
    // End-to-end MuPdfDocument::select_sentence_at and MuPdfView triple-click test.
    {
        TempDir sent_dir;
        const auto sent_pdf = sent_dir.path / "sentences.pdf";
        write_minimal_pdf(sent_pdf,
                          "First sentence here. See Fig. 2 for details. Third sentence!");
        QString err;
        auto doc = mouse::MuPdfDocument::open(QString::fromStdString(sent_pdf.string()), &err);
        MOUSE_REQUIRE(doc != nullptr);

        // Text is drawn at (72, 700) in PDF coords (y=92 in top-down pt coords), 18pt Helvetica.
        const mouse::PdfTextSelection first = doc->select_sentence_at(0, QPointF(85.0, 86.0));
        MOUSE_REQUIRE(first.text == QStringLiteral("First sentence here."));
        MOUSE_REQUIRE(!first.quads_pt.empty());

        const mouse::PdfTextSelection second = doc->select_sentence_at(0, QPointF(290.0, 86.0));
        MOUSE_REQUIRE(second.text == QStringLiteral("See Fig. 2 for details."));
        MOUSE_REQUIRE(!second.quads_pt.empty());

        // Verify triple-click event sequence on MuPdfView selects the sentence.
        mouse::MuPdfView view;
        view.resize(800, 600);
        view.set_document(doc);
        view.show();
        QCoreApplication::processEvents();

        const double scale =
            (static_cast<double>(view.viewport()->width()) - 32.0) / doc->page_point_size(0).width();
        const QPointF click_vp(16.0 + 85.0 * scale, 16.0 + 86.0 * scale);
        auto send_mouse = [&](QEvent::Type type) {
            QMouseEvent ev(type, click_vp, click_vp, Qt::LeftButton,
                           type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton,
                           Qt::NoModifier);
            QApplication::sendEvent(view.viewport(), &ev);
        };
        send_mouse(QEvent::MouseButtonPress);
        send_mouse(QEvent::MouseButtonRelease);
        send_mouse(QEvent::MouseButtonDblClick);
        send_mouse(QEvent::MouseButtonRelease);
        MOUSE_REQUIRE(view.selected_text() == QStringLiteral("First"));

        send_mouse(QEvent::MouseButtonPress);
        send_mouse(QEvent::MouseButtonRelease);
        MOUSE_REQUIRE(view.selected_text() == QStringLiteral("First sentence here."));
        QCoreApplication::processEvents();
    }
#endif

    // Citation hover preview link extraction and merging.
    {
        using mouse::PageHorizontalBox;
        using mouse::PdfPageLink;
        using mouse::extract_preview_text_links;
        using mouse::merge_preview_links;

        const QSizeF page_sz(600.0, 800.0);
        std::vector<PageHorizontalBox> boxes;
        boxes.push_back(PageHorizontalBox{
            0.08, 0.90, false, false,
            QStringLiteral("[28] A. Smith, Attention Mechanisms in Vision Transformers, 2021. doi: 10.1000/xyz123."),
            0.10, 0.115});
        boxes.push_back(PageHorizontalBox{
            0.08, 0.90, false, false,
            QStringLiteral("[29] B. Jones, Deep Residual Learning for Image Recognition, arXiv:2301.04567v2."),
            0.125, 0.140});
        boxes.push_back(PageHorizontalBox{
            0.08, 0.90, false, false,
            QStringLiteral("[30] C. Lee, Graph Neural Networks for Citation Analysis, https://example.org/paper30."),
            0.150, 0.165});

        const auto text_links = extract_preview_text_links(boxes, page_sz, QStringLiteral("https://doi.org/"));
        MOUSE_REQUIRE(text_links.size() == 3);
        MOUSE_REQUIRE(text_links[0].uri == QStringLiteral("https://doi.org/10.1000/xyz123"));
        MOUSE_REQUIRE(text_links[0].label == QStringLiteral("Open DOI"));
        MOUSE_REQUIRE(text_links[1].uri == QStringLiteral("https://arxiv.org/abs/2301.04567v2"));
        MOUSE_REQUIRE(text_links[1].label == QStringLiteral("Open arXiv"));
        MOUSE_REQUIRE(text_links[2].uri == QStringLiteral("https://example.org/paper30"));

        // Embedded PDF link overlapping the DOI span should win over the text-detected span.
        std::vector<PdfPageLink> embedded;
        embedded.push_back(PdfPageLink{
            text_links[0].rect_pt,
            -1,
            QPointF{},
            QStringLiteral("https://custom.resolver/10.1000/xyz123"),
        });
        const auto merged = merge_preview_links(embedded, text_links);
        MOUSE_REQUIRE(merged.size() == 3);
        MOUSE_REQUIRE(merged[0].uri == QStringLiteral("https://custom.resolver/10.1000/xyz123"));
    }

    std::cout << "All mouse_qt_pdf_viewer_tests passed.\n";
    return 0;
}
