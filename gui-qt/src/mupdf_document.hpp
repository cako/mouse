#pragma once

#include "document_backend.hpp"

#include <QByteArray>
#include <array>
#include <memory>
#include <mutex>

#ifdef MOUSE_HAS_MUPDF
#include <mupdf/fitz.h>
#endif

#ifdef MOUSE_HAS_QT_PDF_FALLBACK
class QPdfDocument;
#endif

namespace mouse {

#ifdef MOUSE_HAS_MUPDF
/// Thread-safe MuPDF document wrapper with cached display lists, structured text, and links.
class MuPdfDocument final : public DocumentBackend {
public:
    ~MuPdfDocument() override;

    MuPdfDocument(const MuPdfDocument&) = delete;
    MuPdfDocument& operator=(const MuPdfDocument&) = delete;
    MuPdfDocument(MuPdfDocument&&) = delete;
    MuPdfDocument& operator=(MuPdfDocument&&) = delete;

    [[nodiscard]] static std::shared_ptr<MuPdfDocument> open(const QString& file_path,
                                                             QString* error_out = nullptr);

    [[nodiscard]] int page_count() const noexcept override { return page_count_; }
    [[nodiscard]] QSizeF page_point_size(int page) const override;

    [[nodiscard]] std::vector<PdfOutlineNode> load_outline() const override;
    [[nodiscard]] std::vector<PdfPageLink> page_links(int page) const override;

    [[nodiscard]] QImage render_page(int page,
                                     QSize target_px,
                                     PdfColorMode color_mode,
                                     std::atomic<bool>* abort_flag = nullptr) const override;

    [[nodiscard]] PdfTextSelection select_range(int page, QPointF a_pt, QPointF b_pt) const override;
    [[nodiscard]] PdfTextSelection select_word_at(int page, QPointF pt) const override;
    [[nodiscard]] PdfTextSelection select_sentence_at(int page, QPointF pt) const override;
    [[nodiscard]] PdfTextSelection select_all_text(int page) const override;
    [[nodiscard]] std::vector<PdfSearchHit> search_page(int page,
                                                        const QString& query) const override;
    [[nodiscard]] std::vector<PageHorizontalBox> page_horizontal_boxes(int page) const override;

private:
    MuPdfDocument() = default;

    [[nodiscard]] fz_display_list* retain_display_list(fz_context* ctx, int page) const;
    [[nodiscard]] fz_stext_page* retain_stext_page(fz_context* ctx, int page) const;
    [[nodiscard]] QPointF page_origin_pt(int page) const noexcept;

    static void lock_mutex(void* user, int lock);
    static void unlock_mutex(void* user, int lock);

    // Must outlive base_ctx_ and all MuPDF objects.
    mutable std::array<std::mutex, FZ_LOCK_MAX> locks_;
    fz_locks_context locks_ctx_{};
    mutable std::mutex doc_mutex_;
    mutable std::mutex stext_mutex_;

    QString file_path_;
    QByteArray file_bytes_;
    fz_context* base_ctx_ = nullptr;
    fz_document* doc_ = nullptr;
    int page_count_ = 0;

#ifdef MOUSE_HAS_QT_PDF_FALLBACK
    mutable std::mutex fallback_mutex_;
    mutable std::unique_ptr<QPdfDocument> fallback_pdf_;
    mutable bool fallback_pdf_failed_ = false;
#endif

    std::vector<fz_rect> page_bounds_;
    mutable std::vector<fz_display_list*> display_lists_;
    mutable std::vector<fz_stext_page*> stext_pages_;
    mutable std::vector<bool> links_loaded_;
    mutable std::vector<std::vector<PdfPageLink>> links_cache_;
};
#endif

}  // namespace mouse
