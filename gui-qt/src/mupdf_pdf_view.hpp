#pragma once

#include "document_backend.hpp"
#include "paper.hpp"
#include "settings.hpp"

#include <QAbstractScrollArea>
#include <QElapsedTimer>
#include <QImage>
#include <QPixmap>
#include <QPoint>
#include <QPointF>
#include <QPolygonF>
#include <QRectF>
#include <QSize>
#include <QSizeF>
#include <QString>
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class QContextMenuEvent;
class QEvent;
class QKeyEvent;
class QMouseEvent;
class QPaintEvent;
class QResizeEvent;
class QTimer;
class QWheelEvent;

namespace mouse {

class LinkPreviewPopup;

/// Interactive link target rendered as a hoverable overlay inside `LinkPreviewPopup`.
struct PreviewInteractiveLink {
    QRectF rect_pt;
    QString uri;
    QString label;
};

/// Matched bibliography entry inside a previewed page for per-entry background open.
struct PreviewReferenceTarget {
    QRectF rect_pt;
    QString resolved_document_id;
    QString title;
    QString external_uri;
};

/// Extracts plain-text URLs, DOIs, and arXiv IDs from line boxes on a page.
[[nodiscard]] std::vector<PreviewInteractiveLink> extract_preview_text_links(
    const std::vector<PageHorizontalBox>& boxes,
    const QSizeF& page_pt_size,
    const QString& doi_resolver = {});

/// Merges embedded PDF external links with plain-text detected links (embedded links win).
[[nodiscard]] std::vector<PreviewInteractiveLink> merge_preview_links(
    const std::vector<PdfPageLink>& page_links,
    const std::vector<PreviewInteractiveLink>& text_links);

/// Lightweight library document metadata used as a fallback when `references_graph`
/// is missing or contains sparse stubs (e.g. CrossRef entries without titles).
struct PreviewLibraryPaper {
    QString id;
    QString title;
    QString authors;
    std::optional<int> year;
};

/// Groups text lines into reference entries and matches them against a paper's bibliography
/// and (as a fallback for sparse/missing entries) directly against library papers.
[[nodiscard]] std::vector<PreviewReferenceTarget> match_preview_references(
    const std::vector<PageHorizontalBox>& boxes,
    const std::vector<PdfPageLink>& page_links,
    const QSizeF& page_pt_size,
    const std::vector<PaperReference>& refs,
    const QString& doi_resolver = {},
    const std::vector<PreviewLibraryPaper>& library_papers = {});

#if defined(MOUSE_HAS_MUPDF) || defined(MOUSE_HAS_DJVU)
/// High-performance, multi-threaded MuPDF viewport with 200 MB LRU page cache,
/// ±2 page prefetching, baked reading tones, smooth wheel scrolling, text selection,
/// search highlighting, and clickable PDF links.
class MuPdfView final : public QAbstractScrollArea {
    Q_OBJECT

public:
    explicit MuPdfView(QWidget* parent = nullptr);
    ~MuPdfView() override;

    void set_document(std::shared_ptr<DocumentBackend> doc);
    [[nodiscard]] std::shared_ptr<DocumentBackend> document() const noexcept { return doc_; }
    void set_references(std::vector<PaperReference> refs);
    void set_library_papers(std::vector<PreviewLibraryPaper> papers);
    void set_doi_resolver(const QString& resolver);

    struct ScrollTransition {
        int page_a = 0;
        int page_b = 0;
        double linear_t = 0.0;
        bool valid = false;
    };

    [[nodiscard]] static ScrollTransition compute_scroll_transition(
        const std::vector<std::pair<double, double>>& page_y_spans,
        double viewport_mid_y);
    [[nodiscard]] ScrollTransition vertical_scroll_transition() const;
    void apply_content_center(double content_center_frac,
                              int page_a,
                              int page_b,
                              double weight);
    void clear_content_centering();

    void set_zoom_mode(PdfZoomMode mode);
    [[nodiscard]] PdfZoomMode zoom_mode() const noexcept { return zoom_mode_; }

    void set_zoom_factor(double factor);
    [[nodiscard]] double zoom_factor() const noexcept { return zoom_factor_; }
    [[nodiscard]] double effective_zoom_factor() const;
    void set_zoom_anchored(double new_factor, const QPointF& viewport_anchor);

    void set_color_mode(PdfColorMode mode);
    [[nodiscard]] PdfColorMode color_mode() const noexcept { return color_mode_; }

    struct ReadingSegment {
        int page = 0;
        double left_frac = 0.0;
        double right_frac = 1.0;
        double top_frac = 0.0;
        double bottom_frac = 1.0;
        int column_index = 0;
        int column_count = 1;
    };

    [[nodiscard]] static std::vector<ReadingSegment> detect_page_segments(
        int page,
        const std::vector<PageHorizontalBox>& boxes);
    [[nodiscard]] static std::vector<ReadingSegment> detect_page_segments_from_image(
        int page,
        const QImage& image);
    [[nodiscard]] static std::vector<ReadingSegment> probe_page_segments(
        DocumentBackend& doc,
        int page,
        std::atomic<bool>* abort_flag = nullptr);

    void set_column_mode(bool enabled);
    [[nodiscard]] bool column_mode() const noexcept { return column_mode_; }
    void set_column_context_visible(bool enabled);
    [[nodiscard]] bool column_context_visible() const noexcept { return column_context_visible_; }
    [[nodiscard]] int active_column_index() const noexcept { return active_column_index_; }
    void set_page_segments(int page, std::vector<ReadingSegment> segments);

    struct ScrollAnchor {
        int page = 0;
        double y_frac = 0.0;
        std::optional<double> x_frac;
    };

    [[nodiscard]] std::optional<ScrollAnchor> scroll_anchor(int zero_page = -1) const;
    void restore_scroll_anchor(int zero_page,
                               double y_frac,
                               std::optional<double> x_frac = std::nullopt);

    [[nodiscard]] int current_page() const noexcept { return current_page_; }
    void jump_to(int zero_page, const QPointF& page_pt = {}, bool record_history = true);
    void navigate_back();
    void recenter_on_current_search_hit();

    void set_search_hits(std::vector<PdfSearchHit> hits);
    void set_current_search_hit(int idx);
    void clear_search_hits();

    [[nodiscard]] bool has_selection() const noexcept;
    [[nodiscard]] QString selected_text() const;
    void copy_selection();
    void clear_selection();
    void select_current_page();

signals:
    void current_page_changed(int zero_page);
    void vertical_scroll_changed();
    void scroll_position_changed();
    void zoom_by_wheel_requested(double factor_multiplier, QPointF viewport_anchor);
    void status_message(const QString& msg);
    void find_in_pdf_requested(const QString& text);
    void search_in_library_requested(const QString& text);
    void open_paper_in_background_requested(const QString& doc_id);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void scrollContentsBy(int dx, int dy) override;
    void wheelEvent(QWheelEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;

private:
    struct PageGeometry {
        int page = 0;
        int column_index = 0;
        int column_count = 1;
        double base_x = 0.0;
        QRectF doc_rect;
        QRectF crop_pt;
        QSizeF pt_size;
        double scale_x = 1.0;
        double scale_y = 1.0;
    };

    struct PageHit {
        int page = 0;
        QPointF page_pt;
    };

    struct PageSelection {
        int page = 0;
        PdfTextSelection sel;
    };

    struct CacheEntry {
        QPixmap pixmap;
        QSize phys_size;
        PdfColorMode mode = PdfColorMode::Normal;
        std::size_t bytes = 0;
        uint64_t last_used = 0;
    };

    struct NavLocation {
        int page = 0;
        QPointF page_pt;
    };

    struct PreviewPageCacheEntry {
        int page = -1;
        PdfColorMode mode = PdfColorMode::Normal;
        QSize phys_size;
        QImage image;
    };

    void rebuild_layout();
    void apply_jump_scroll(int target, const QPointF& page_pt);
    void apply_scroll_anchor(const ScrollAnchor& anchor);
    [[nodiscard]] ReadingSegment column_segment_at(int page, int seg_idx) const;
    [[nodiscard]] int best_column_index_for_viewport(int page) const;
    [[nodiscard]] bool try_advance_column(int direction);
    void animate_to_column(int page, int col_idx, bool align_bottom);
    void pan_horizontal_to_active_column();
    void snap_horizontal_to_active_column();
    void invalidate_renders();
    [[nodiscard]] std::pair<int, int> visible_page_range() const;
    [[nodiscard]] QSize target_render_size(const PageGeometry& geom, qreal dpr) const;
    [[nodiscard]] QSize target_render_size_for_page(int page, qreal dpr) const;
    void schedule_renders(int first_vis, int last_vis);
    void schedule_segment_probes(int first_vis, int last_vis);
    void on_page_segments_probed(uint64_t doc_epoch,
                                 int page,
                                 std::vector<ReadingSegment> segments);
    void enqueue_render(int page, const QSize& phys_size, qreal dpr, int priority);
    void on_page_rendered(uint64_t doc_epoch,
                          uint64_t epoch,
                          int page,
                          const QSize& phys_size,
                          qreal dpr,
                          PdfColorMode mode,
                          const QImage& image);
    void evict_cache_if_needed(int first_vis, int last_vis);
    void update_current_page();
    void stop_smooth_scroll();
    void on_smooth_scroll_tick();

    [[nodiscard]] bool hit_test(const QPointF& vp_pos,
                                bool clamp_to_nearest,
                                PageHit& out) const;
    [[nodiscard]] std::optional<PdfPageLink> link_at(const PageHit& hit) const;
    void update_drag_selection(const PageHit& cur);
    void schedule_link_preview(int src_page, const PdfPageLink& link, const QPoint& global_pos);
    void schedule_hide_link_preview();
    void hide_link_preview();
    void show_link_preview_now();
    void present_link_preview_image(const QImage& full_page_img,
                                    const PdfPageLink& link,
                                    const QPoint& global_pos);

    std::shared_ptr<DocumentBackend> doc_;
    PdfZoomMode zoom_mode_ = PdfZoomMode::FitWidth;
    double zoom_factor_ = 1.0;
    PdfColorMode color_mode_ = PdfColorMode::Normal;
    bool column_mode_ = false;
    bool column_context_visible_ = false;
    int active_column_page_ = 0;
    int active_column_index_ = 0;
    bool column_pan_active_ = false;
    bool pending_column_snap_ = false;
    QElapsedTimer column_pan_cooldown_;
    std::unordered_map<int, std::vector<ReadingSegment>> segments_by_page_;
    std::unordered_set<int> segment_probes_in_flight_;

    std::vector<PageGeometry> layout_;
    int total_doc_w_ = 0;
    int total_doc_h_ = 0;
    int current_page_ = 0;

    std::shared_ptr<std::atomic<bool>> cancel_token_;
    std::shared_ptr<std::atomic<uint64_t>> visible_range_;
    uint64_t doc_epoch_ = 1;
    uint64_t render_epoch_ = 1;
    uint64_t cache_tick_ = 0;
    std::size_t cache_bytes_ = 0;
    std::unordered_map<int, CacheEntry> page_cache_;
    std::unordered_map<int, QPixmap> fallback_cache_;
    std::unordered_set<int> in_flight_pages_;

    QTimer* smooth_scroll_timer_ = nullptr;
    QElapsedTimer smooth_clock_;
    double smooth_pos_x_ = 0.0;
    double smooth_pos_y_ = 0.0;
    double smooth_target_x_ = 0.0;
    double smooth_target_y_ = 0.0;
    double smooth_target_shift_x_ = 0.0;
    bool applying_smooth_scroll_ = false;

    bool panning_ = false;
    QPoint pan_last_pos_;

    QPointF press_pos_vp_;
    int anchor_page_ = -1;
    QPointF anchor_pt_;
    bool dragging_ = false;
    QElapsedTimer double_click_timer_;
    int double_click_page_ = -1;
    QPointF double_click_pos_vp_;
    bool just_triple_clicked_ = false;
    std::vector<PageSelection> selections_;

    std::vector<PdfSearchHit> search_hits_;
    std::unordered_map<int, std::vector<std::size_t>> search_hits_by_page_;
    int current_search_hit_ = -1;

    std::vector<NavLocation> nav_history_;
    int last_jump_page_ = -1;
    QPointF last_jump_pt_;
    std::optional<ScrollAnchor> pending_restore_anchor_;
    bool programmatic_scroll_ = false;
    bool rebuilding_layout_ = false;
    bool shift_held_ = false;
    bool alt_held_ = false;
    bool applying_content_frame_ = false;
    double content_shift_x_ = 0.0;

    LinkPreviewPopup* link_preview_popup_ = nullptr;
    QTimer* link_hover_timer_ = nullptr;
    QTimer* link_hide_timer_ = nullptr;
    bool has_hovered_link_ = false;
    int hovered_link_src_page_ = -1;
    PdfPageLink hovered_link_;
    QPoint hovered_link_global_pos_;
    uint64_t link_preview_epoch_ = 1;
    std::vector<PreviewPageCacheEntry> preview_page_cache_;
    std::vector<PaperReference> references_;
    std::vector<PreviewLibraryPaper> library_papers_;
    QString doi_resolver_;
    std::unordered_map<int, std::vector<PageHorizontalBox>> preview_boxes_by_page_;
    std::unordered_set<int> preview_boxes_in_flight_;
};
#else
class MuPdfView final : public QAbstractScrollArea {
    Q_OBJECT

public:
    explicit MuPdfView(QWidget* parent = nullptr) : QAbstractScrollArea(parent) {}
};
#endif

}  // namespace mouse
