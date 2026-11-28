#include "pdf_viewer_tab.hpp"

#include <QApplication>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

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

}  // namespace

int main(int argc, char* argv[]) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);

    TempDir dir;
    const auto pdf_path = dir.path / "sample.pdf";
    write_minimal_pdf(pdf_path, "Hello Mouse PDF Selection");

    auto* tab = new mouse::PdfViewerTab(
        QStringLiteral("test_doc"),
        QStringLiteral("Sample Paper"),
        QString::fromStdString(pdf_path.string()),
        mouse::PdfReadingState{1, mouse::PdfZoomMode::FitWidth, 1.0},
        mouse::PdfColorMode::Normal,
        false);
    tab->resize(800, 600);
    tab->show();

    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 3000) {
        QCoreApplication::processEvents();
        tab->select_current_page_text();
        if (tab->has_text_selection()) {
            break;
        }
    }

    assert(tab->has_text_selection());
    assert(tab->selected_text().contains(QStringLiteral("Hello Mouse PDF Selection")));

    tab->clear_text_selection();
    assert(!tab->has_text_selection());

    // Verify clean destruction (previously triggered Qt6 qobjectdefs_impl.h assert).
    delete tab;
    QCoreApplication::processEvents();

    std::cout << "All mouse_qt_pdf_viewer_tests passed.\n";
    return 0;
}
