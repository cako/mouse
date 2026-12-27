#pragma once

#include "settings.hpp"

#include <QImage>
#include <QPointF>
#include <QPolygonF>
#include <QRectF>
#include <QSize>
#include <QSizeF>
#include <QString>
#include <atomic>
#include <memory>
#include <utility>
#include <vector>

namespace mouse {

struct PdfOutlineNode {
    QString title;
    int page = -1;
    QPointF location_pt;
    QString uri;
    std::vector<PdfOutlineNode> children;
};

struct PdfPageLink {
    QRectF rect_pt;
    int dest_page = -1;
    QPointF dest_pt;
    QString external_uri;
};

struct PdfTextSelection {
    QString text;
    std::vector<QPolygonF> quads_pt;
};

struct PdfSearchHit {
    int page = 0;
    std::vector<QPolygonF> quads_pt;
    QPointF location_pt;
    QString context;
};

/// Normalized horizontal (and optional vertical) extent of a text line or image block on a page.
struct PageHorizontalBox {
    double left_frac = 0.0;
    double right_frac = 1.0;
    bool is_rotated = false;
    bool is_image = false;
    QString text;
    double top_frac = 0.0;
    double bottom_frac = 1.0;
};

/// Returns the [start, end) UTF-16 code-unit range (trimmed of leading/trailing whitespace)
/// of the sentence containing `anchor_idx` within `text`.
/// Returns `{0, 0}` if `text` is empty or `anchor_idx` is out of range.
[[nodiscard]] std::pair<int, int> find_sentence_bounds(const QString& text, int anchor_idx);

/// Applies a reading tone (Sepia or hue-preserving Dark inversion) in-place on ARGB32 images.
void apply_pdf_color_mode(QImage& img, PdfColorMode mode);

/// Abstract thread-safe paged document backend (MuPDF for PDF, DjVuLibre for DjVu).
class DocumentBackend {
public:
    DocumentBackend() = default;
    virtual ~DocumentBackend() = default;
    DocumentBackend(const DocumentBackend&) = delete;
    DocumentBackend& operator=(const DocumentBackend&) = delete;
    DocumentBackend(DocumentBackend&&) = delete;
    DocumentBackend& operator=(DocumentBackend&&) = delete;

    [[nodiscard]] virtual int page_count() const noexcept = 0;
    [[nodiscard]] virtual QSizeF page_point_size(int page) const = 0;

    [[nodiscard]] virtual std::vector<PdfOutlineNode> load_outline() const = 0;
    [[nodiscard]] virtual std::vector<PdfPageLink> page_links(int page) const = 0;

    [[nodiscard]] virtual QImage render_page(int page,
                                             QSize target_px,
                                             PdfColorMode color_mode,
                                             std::atomic<bool>* abort_flag = nullptr) const = 0;

    [[nodiscard]] virtual PdfTextSelection select_range(int page,
                                                         QPointF a_pt,
                                                         QPointF b_pt) const = 0;
    [[nodiscard]] virtual PdfTextSelection select_word_at(int page, QPointF pt) const = 0;
    [[nodiscard]] virtual PdfTextSelection select_sentence_at(int page, QPointF pt) const {
        (void)page;
        (void)pt;
        return {};
    }
    [[nodiscard]] virtual PdfTextSelection select_all_text(int page) const = 0;
    [[nodiscard]] virtual std::vector<PdfSearchHit> search_page(int page,
                                                                  const QString& query) const = 0;
    [[nodiscard]] virtual std::vector<PageHorizontalBox> page_horizontal_boxes(int page) const {
        (void)page;
        return {};
    }
};

/// Returns true if the path has a `.djvu` or `.djv` extension (case-insensitive).
[[nodiscard]] bool is_djvu_file_path(const QString& file_path);

/// Opens a PDF or DjVu file using the appropriate compiled-in backend.
[[nodiscard]] std::shared_ptr<DocumentBackend> open_document_backend(const QString& file_path,
                                                                     QString* error_out = nullptr);

}  // namespace mouse

