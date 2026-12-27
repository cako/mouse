#pragma once

#include "document_backend.hpp"

#include <mutex>

#ifdef MOUSE_HAS_DJVU
#include <libdjvu/ddjvuapi.h>
#include <libdjvu/miniexp.h>
#endif

namespace mouse {

#ifdef MOUSE_HAS_DJVU
/// Thread-safe DjVuLibre document wrapper implementing DocumentBackend.
class DjvuDocument final : public DocumentBackend {
public:
    ~DjvuDocument() override;

    DjvuDocument(const DjvuDocument&) = delete;
    DjvuDocument& operator=(const DjvuDocument&) = delete;
    DjvuDocument(DjvuDocument&&) = delete;
    DjvuDocument& operator=(DjvuDocument&&) = delete;

    [[nodiscard]] static std::shared_ptr<DjvuDocument> open(const QString& file_path,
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

private:
    struct PageMetrics {
        bool loaded = false;
        int width_px = 0;
        int height_px = 0;
        int dpi = 300;
        QSizeF point_size{612.0, 792.0};
    };

    struct DjvuWord {
        QRectF rect_pt;
        QString text;
        bool ends_line = false;
    };

    DjvuDocument() = default;

    void pump_messages_locked(bool wait, QString* last_error = nullptr) const;
    [[nodiscard]] PageMetrics ensure_page_metrics_locked(int page) const;
    [[nodiscard]] const std::vector<DjvuWord>& ensure_words_locked(int page) const;

    mutable std::mutex djvu_mutex_;
    ddjvu_context_t* ctx_ = nullptr;
    ddjvu_document_t* doc_ = nullptr;
    int page_count_ = 0;

    mutable std::vector<PageMetrics> page_metrics_;
    mutable std::vector<bool> words_loaded_;
    mutable std::vector<std::vector<DjvuWord>> words_cache_;
};
#endif

}  // namespace mouse

