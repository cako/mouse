#pragma once

#include "settings.hpp"

#include <QImage>
#include <QPointF>
#include <QPolygonF>
#include <QRectF>
#include <QSize>
#include <QSizeF>
#include <QString>
#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <vector>

#ifdef MOUSE_HAS_MUPDF
#include <mupdf/fitz.h>
#endif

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

/// Applies a reading tone (Sepia or hue-preserving Dark inversion) in-place on ARGB32 images.
void apply_pdf_color_mode(QImage& img, PdfColorMode mode);

#ifdef MOUSE_HAS_MUPDF
/// Thread-safe MuPDF document wrapper with cached display lists, structured text, and links.
class MuPdfDocument final {
public:
    ~MuPdfDocument();

    MuPdfDocument(const MuPdfDocument&) = delete;
    MuPdfDocument& operator=(const MuPdfDocument&) = delete;

    [[nodiscard]] static std::shared_ptr<MuPdfDocument> open(const QString& file_path,
                                                             QString* error_out = nullptr);

    [[nodiscard]] int page_count() const noexcept { return page_count_; }
    [[nodiscard]] QSizeF page_point_size(int page) const;

    [[nodiscard]] std::vector<PdfOutlineNode> load_outline() const;
    [[nodiscard]] std::vector<PdfPageLink> page_links(int page) const;

    [[nodiscard]] QImage render_page(int page,
                                     QSize target_px,
                                     PdfColorMode color_mode,
                                     std::atomic<bool>* abort_flag = nullptr) const;

    [[nodiscard]] PdfTextSelection select_range(int page, QPointF a_pt, QPointF b_pt) const;
    [[nodiscard]] PdfTextSelection select_word_at(int page, QPointF pt) const;
    [[nodiscard]] PdfTextSelection select_all_text(int page) const;
    [[nodiscard]] std::vector<PdfSearchHit> search_page(int page, const QString& query) const;

private:
    MuPdfDocument() = default;

    [[nodiscard]] fz_display_list* retain_display_list(int page) const;
    [[nodiscard]] fz_stext_page* retain_stext_page(int page) const;
    [[nodiscard]] QPointF page_origin_pt(int page) const noexcept;

    static void lock_mutex(void* user, int lock);
    static void unlock_mutex(void* user, int lock);

    // Must outlive base_ctx_ and all MuPDF objects.
    mutable std::array<std::mutex, FZ_LOCK_MAX> locks_;
    fz_locks_context locks_ctx_{};
    mutable std::mutex doc_mutex_;
    mutable std::mutex stext_mutex_;

    fz_context* base_ctx_ = nullptr;
    fz_document* doc_ = nullptr;
    int page_count_ = 0;

    std::vector<fz_rect> page_bounds_;
    mutable std::vector<fz_display_list*> display_lists_;
    mutable std::vector<fz_stext_page*> stext_pages_;
    mutable std::vector<bool> links_loaded_;
    mutable std::vector<std::vector<PdfPageLink>> links_cache_;
};
#endif

}  // namespace mouse
