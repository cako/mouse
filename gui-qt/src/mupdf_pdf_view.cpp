#include "mupdf_pdf_view.hpp"
#include "theme.hpp"

#if defined(MOUSE_HAS_MUPDF) || defined(MOUSE_HAS_DJVU)
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QEnterEvent>
#include <QEvent>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QMenu>
#include <QMetaObject>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPaintEvent>
#include <QPointer>
#include <QResizeEvent>
#include <QRunnable>
#include <QScreen>
#include <QScrollBar>
#include <QStringList>
#include <QStyleHints>
#include <QThread>
#include <QThreadPool>
#include <QTimer>
#include <QToolTip>
#include <QUrl>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>

namespace mouse {

namespace {

constexpr int kPageSpacing = 12;
constexpr int kDocMargin = 16;
constexpr int kPrefetchPages = 2;
constexpr int kMaxRenderDimPx = 3600;
constexpr std::size_t kMaxCacheBytes = 200ull * 1024ull * 1024ull;
constexpr double kSmoothWheelStepPx = 120.0;
constexpr double kSmoothScrollRate = 18.0;
constexpr int kLinkHoverDelayMs = 110;
constexpr int kLinkHideGraceMs = 380;
constexpr double kPreviewMaxHeightPt = 75.0;
constexpr std::size_t kMaxPreviewPageCache = 4;
constexpr std::size_t kMaxFallbackCachePages = 24;

struct ScopedFlag {
    bool& flag;
    bool prev;

    explicit ScopedFlag(bool& target_flag) : flag(target_flag), prev(target_flag) {
        flag = true;
    }
    ~ScopedFlag() { flag = prev; }
};

QThreadPool* mupdf_render_pool() {
    static QPointer<QThreadPool> pool;
    if (pool.isNull()) {
        auto* app = QCoreApplication::instance();
        auto* p = new QThreadPool(app);
        const int cores = std::max(2, QThread::idealThreadCount());
        p->setMaxThreadCount(std::clamp(cores / 2, 2, 4));
        if (app != nullptr) {
            QObject::connect(app, &QCoreApplication::aboutToQuit, p, [p]() {
                p->clear();
                p->waitForDone();
            });
        }
        pool = p;
    }
    return pool.data();
}

constexpr uint64_t pack_visible_range(int first_vis, int last_vis) noexcept {
    return (static_cast<uint64_t>(static_cast<uint32_t>(first_vis)) << 32) |
           static_cast<uint64_t>(static_cast<uint32_t>(last_vis));
}

constexpr std::pair<int, int> unpack_visible_range(uint64_t packed) noexcept {
    const int first_vis = static_cast<int>(static_cast<int32_t>(packed >> 32));
    const int last_vis = static_cast<int>(static_cast<int32_t>(packed & 0xFFFFFFFFu));
    return {first_vis, last_vis};
}

class PageRenderTask final : public QRunnable {
public:
    PageRenderTask(QPointer<MuPdfView> view,
                   std::shared_ptr<DocumentBackend> doc,
                   std::shared_ptr<std::atomic<bool>> cancel_token,
                   std::shared_ptr<std::atomic<uint64_t>> visible_range,
                   uint64_t epoch,
                   int page,
                   QSize phys_size,
                   qreal dpr,
                   PdfColorMode mode,
                   std::function<void(uint64_t, int, QSize, qreal, PdfColorMode, QImage)> callback)
        : view_(std::move(view)),
          doc_(std::move(doc)),
          cancel_token_(std::move(cancel_token)),
          visible_range_(std::move(visible_range)),
          epoch_(epoch),
          page_(page),
          phys_size_(phys_size),
          dpr_(dpr),
          mode_(mode),
          callback_(std::move(callback)) {
        setAutoDelete(true);
    }

    void run() override {
        if (!doc_ || !cancel_token_ || cancel_token_->load(std::memory_order_relaxed)) {
            return;
        }
        if (visible_range_) {
            const auto [fv, lv] =
                unpack_visible_range(visible_range_->load(std::memory_order_relaxed));
            if (fv >= 0 && lv >= fv &&
                (page_ < fv - kPrefetchPages || page_ > lv + kPrefetchPages)) {
                post_result({});
                return;
            }
        }
        QImage img = doc_->render_page(page_, phys_size_, mode_, cancel_token_.get());
        if (img.isNull() || cancel_token_->load(std::memory_order_relaxed)) {
            post_result({});
            return;
        }
        post_result(std::move(img));
    }

private:
    void post_result(QImage img) {
        QPointer<MuPdfView> target = view_;
        auto* app = QCoreApplication::instance();
        if (app == nullptr) {
            return;
        }
        auto cb = std::move(callback_);
        const uint64_t epoch = epoch_;
        const int page = page_;
        const QSize sz = phys_size_;
        const qreal dpr = dpr_;
        const PdfColorMode mode = mode_;
        // Post via QCoreApplication so `target` is only checked/dereferenced on the GUI thread.
        QMetaObject::invokeMethod(
            app,
            [target, epoch, page, sz, dpr, mode, img = std::move(img),
             cb = std::move(cb)]() mutable {
                if (!target.isNull() && cb) {
                    cb(epoch, page, sz, dpr, mode, img);
                }
            },
            Qt::QueuedConnection);
    }

    QPointer<MuPdfView> view_;
    std::shared_ptr<DocumentBackend> doc_;
    std::shared_ptr<std::atomic<bool>> cancel_token_;
    std::shared_ptr<std::atomic<uint64_t>> visible_range_;
    uint64_t epoch_ = 0;
    int page_ = 0;
    QSize phys_size_;
    qreal dpr_ = 1.0;
    PdfColorMode mode_ = PdfColorMode::Normal;
    std::function<void(uint64_t, int, QSize, qreal, PdfColorMode, QImage)> callback_;
};

class PageSegmentProbeTask final : public QRunnable {
public:
    PageSegmentProbeTask(QPointer<MuPdfView> view,
                         std::shared_ptr<DocumentBackend> doc,
                         std::shared_ptr<std::atomic<bool>> cancel_token,
                         uint64_t doc_epoch,
                         int page,
                         std::function<void(uint64_t, int, std::vector<MuPdfView::ReadingSegment>)> cb)
        : view_(std::move(view)),
          doc_(std::move(doc)),
          cancel_token_(std::move(cancel_token)),
          doc_epoch_(doc_epoch),
          page_(page),
          cb_(std::move(cb)) {
        setAutoDelete(true);
    }

    void run() override {
        if (!doc_ || !cancel_token_ || cancel_token_->load(std::memory_order_relaxed)) {
            return;
        }
        const std::vector<PageHorizontalBox> boxes = doc_->page_horizontal_boxes(page_);
        if (cancel_token_->load(std::memory_order_relaxed)) {
            return;
        }
        std::vector<MuPdfView::ReadingSegment> segments =
            MuPdfView::detect_page_segments(page_, boxes);
        auto* app = QCoreApplication::instance();
        if (app == nullptr) {
            return;
        }
        QPointer<MuPdfView> target = view_;
        auto callback = std::move(cb_);
        const uint64_t epoch = doc_epoch_;
        const int page = page_;
        // Post via QCoreApplication so `target` is only checked/dereferenced on the GUI thread.
        QMetaObject::invokeMethod(
            app,
            [target, epoch, page, segments = std::move(segments),
             callback = std::move(callback)]() mutable {
                if (!target.isNull() && callback) {
                    callback(epoch, page, std::move(segments));
                }
            },
            Qt::QueuedConnection);
    }

private:
    QPointer<MuPdfView> view_;
    std::shared_ptr<DocumentBackend> doc_;
    std::shared_ptr<std::atomic<bool>> cancel_token_;
    uint64_t doc_epoch_ = 0;
    int page_ = 0;
    std::function<void(uint64_t, int, std::vector<MuPdfView::ReadingSegment>)> cb_;
};

}  // namespace

/// Floating Evince-style popup showing a cropped preview of an internal PDF link destination.
class LinkPreviewPopup final : public QWidget {
public:
    explicit LinkPreviewPopup(QWidget* parent = nullptr)
        : QWidget(parent,
                  Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint |
                      Qt::WindowDoesNotAcceptFocus) {
        setObjectName(QStringLiteral("linkPreviewPopup"));
        setAttribute(Qt::WA_TranslucentBackground, true);
        setAttribute(Qt::WA_ShowWithoutActivating, true);
        setFocusPolicy(Qt::NoFocus);
        setCursor(Qt::PointingHandCursor);
        setMouseTracking(true);
    }

    void set_callbacks(std::function<void(int, QPointF, QPointF)> on_clicked,
                       std::function<void()> on_enter,
                       std::function<void()> on_leave) {
        on_clicked_ = std::move(on_clicked);
        on_enter_ = std::move(on_enter);
        on_leave_ = std::move(on_leave);
    }

    void show_preview(const QPixmap& pixmap,
                      int dest_page,
                      const QPointF& dest_pt,
                      const QPointF& crop_origin_pt,
                      double logical_scale_x,
                      double logical_scale_y,
                      const QPointF& marker_rel,
                      const QPoint& global_cursor_pos,
                      const QWidget* anchor_widget) {
        if (pixmap.isNull()) {
            hide();
            return;
        }
        pixmap_ = pixmap;
        dest_page_ = dest_page;
        dest_pt_ = dest_pt;
        crop_origin_pt_ = crop_origin_pt;
        logical_scale_x_ = logical_scale_x;
        logical_scale_y_ = logical_scale_y;
        marker_rel_ = marker_rel;

        const QSizeF img_logical = pixmap_.deviceIndependentSize();
        const int w = std::max(160, static_cast<int>(std::ceil(img_logical.width())) + 2);
        const int h = kHeaderHeightPx + static_cast<int>(std::ceil(img_logical.height())) + 2;
        setFixedSize(w, h);

        QScreen* screen = QGuiApplication::screenAt(global_cursor_pos);
        if (screen == nullptr && anchor_widget != nullptr) {
            screen = anchor_widget->screen();
        }
        if (screen == nullptr) {
            screen = QGuiApplication::primaryScreen();
        }

        QPoint pos(global_cursor_pos.x() - w / 2, global_cursor_pos.y() + 22);
        if (screen != nullptr) {
            const QRect avail = screen->availableGeometry();
            if (pos.y() + h > avail.bottom() - 8) {
                pos.setY(global_cursor_pos.y() - h - 14);
            }
            pos.setX(std::clamp(pos.x(),
                                avail.left() + 8,
                                std::max(avail.left() + 8, avail.right() - w - 8)));
            pos.setY(std::clamp(pos.y(),
                                avail.top() + 8,
                                std::max(avail.top() + 8, avail.bottom() - h - 8)));
        }

        move(pos);
        show();
        raise();
        update();
    }

protected:
    void paintEvent(QPaintEvent* /*event*/) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);

        const ThemeTokens& tokens = ThemeManager::instance().tokens();
        const QColor bg = tokens.bg_elevated.isValid()
                              ? tokens.bg_elevated
                              : (tokens.is_dark ? QColor(32, 34, 42) : QColor(250, 250, 252));
        const QColor border = tokens.border_strong.isValid()
                                  ? tokens.border_strong
                                  : (tokens.is_dark ? QColor(72, 76, 90) : QColor(180, 185, 198));
        const QColor divider = tokens.border_subtle.isValid() ? tokens.border_subtle : border;
        const QColor fg = tokens.text_primary.isValid()
                              ? tokens.text_primary
                              : (tokens.is_dark ? QColor(235, 238, 245) : QColor(24, 26, 32));
        const QColor muted = tokens.text_muted.isValid()
                                 ? tokens.text_muted
                                 : (tokens.is_dark ? QColor(150, 156, 170) : QColor(110, 115, 128));
        const QColor accent = tokens.accent.isValid() ? tokens.accent : QColor(99, 102, 241);

        const QRectF card_rect(0.5, 0.5, width() - 1.0, height() - 1.0);
        constexpr qreal kRadius = 6.0;
        QPainterPath clip_path;
        clip_path.addRoundedRect(card_rect, kRadius, kRadius);

        p.save();
        p.setClipPath(clip_path);
        p.fillRect(rect(), bg);

        // Header strip
        QFont title_font = font();
        title_font.setPixelSize(11);
        title_font.setWeight(QFont::DemiBold);
        p.setFont(title_font);
        p.setPen(fg);
        p.drawText(QRect(10, 0, width() - 100, kHeaderHeightPx),
                   Qt::AlignVCenter | Qt::AlignLeft,
                   QStringLiteral("Page %1").arg(dest_page_ + 1));

        QFont hint_font = font();
        hint_font.setPixelSize(10);
        p.setFont(hint_font);
        p.setPen(muted);
        p.drawText(QRect(10, 0, width() - 20, kHeaderHeightPx),
                   Qt::AlignVCenter | Qt::AlignRight,
                   QStringLiteral("Click to jump"));

        p.setPen(divider);
        p.drawLine(QPointF(1.0, kHeaderHeightPx - 0.5), QPointF(width() - 1.0, kHeaderHeightPx - 0.5));

        // Cropped destination preview
        const QRectF img_rect(1.0, kHeaderHeightPx, width() - 2.0, height() - kHeaderHeightPx - 1.0);
        p.drawPixmap(img_rect.topLeft(), pixmap_);

        // Subtle target indicator when destination point is known
        if (marker_rel_.y() >= 0.0) {
            const qreal band_y =
                std::clamp(img_rect.top() + marker_rel_.y() - 2.0, img_rect.top(), img_rect.bottom() - 14.0);
            const qreal bar_x = (marker_rel_.x() >= 0.0)
                                    ? std::clamp(img_rect.left() + marker_rel_.x() - 8.0,
                                                 img_rect.left() + 3.0,
                                                 img_rect.right() - 6.0)
                                    : (img_rect.left() + 4.0);
            const qreal band_w = (marker_rel_.x() >= 0.0)
                                     ? std::min(img_rect.right() - bar_x, img_rect.width() * 0.48)
                                     : img_rect.width();
            QColor band_col = accent;
            band_col.setAlpha(20);
            p.fillRect(QRectF(bar_x, band_y, band_w, 16.0), band_col);

            p.setPen(Qt::NoPen);
            p.setBrush(accent);
            p.drawRoundedRect(QRectF(bar_x, band_y + 1.0, 3.0, 14.0), 1.5, 1.5);
        }
        p.restore();

        p.setPen(QPen(border, 1.0));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(card_rect, kRadius, kRadius);
    }

    void enterEvent(QEnterEvent* event) override {
        if (on_enter_) {
            on_enter_();
        }
        QWidget::enterEvent(event);
    }

    void leaveEvent(QEvent* event) override {
        if (on_leave_) {
            on_leave_();
        }
        QWidget::leaveEvent(event);
    }

    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton && dest_page_ >= 0) {
            if (on_clicked_) {
                const qreal img_x = event->position().x() - 1.0;
                const qreal img_y = event->position().y() - kHeaderHeightPx;
                QPointF clicked_pt(-1.0, -1.0);
                if (img_x >= 0.0 && img_y >= 0.0 && logical_scale_x_ > 0.0 &&
                    logical_scale_y_ > 0.0) {
                    clicked_pt = QPointF(crop_origin_pt_.x() + img_x / logical_scale_x_,
                                         crop_origin_pt_.y() + img_y / logical_scale_y_);
                }
                on_clicked_(dest_page_, dest_pt_, clicked_pt);
            }
            event->accept();
            return;
        }
        QWidget::mousePressEvent(event);
    }

private:
    static constexpr int kHeaderHeightPx = 24;

    QPixmap pixmap_;
    int dest_page_ = 0;
    QPointF dest_pt_;
    QPointF crop_origin_pt_;
    double logical_scale_x_ = 1.0;
    double logical_scale_y_ = 1.0;
    QPointF marker_rel_{-1.0, -1.0};
    std::function<void(int, QPointF, QPointF)> on_clicked_;
    std::function<void()> on_enter_;
    std::function<void()> on_leave_;
};

MuPdfView::MuPdfView(QWidget* parent) : QAbstractScrollArea(parent) {
    setMouseTracking(true);
    if (viewport() != nullptr) {
        viewport()->setMouseTracking(true);
        viewport()->setAttribute(Qt::WA_OpaquePaintEvent, true);
    }
    setFocusPolicy(Qt::StrongFocus);
    setFrameShape(QFrame::NoFrame);

    cancel_token_ = std::make_shared<std::atomic<bool>>(false);
    visible_range_ = std::make_shared<std::atomic<uint64_t>>(pack_visible_range(0, -1));

    smooth_scroll_timer_ = new QTimer(this);
    smooth_scroll_timer_->setTimerType(Qt::PreciseTimer);
    smooth_scroll_timer_->setInterval(8);
    connect(smooth_scroll_timer_, &QTimer::timeout, this, &MuPdfView::on_smooth_scroll_tick);

    link_preview_popup_ = new LinkPreviewPopup(this);
    link_preview_popup_->set_callbacks(
        [this](int dest_page, QPointF dest_pt, QPointF clicked_pt) {
            hide_link_preview();
            if (doc_ && clicked_pt.x() >= 0.0 && clicked_pt.y() >= 0.0) {
                for (const PdfPageLink& sub : doc_->page_links(dest_page)) {
                    if (sub.rect_pt.contains(clicked_pt) && !sub.external_uri.isEmpty()) {
                        QDesktopServices::openUrl(QUrl(sub.external_uri));
                        return;
                    }
                }
            }
            jump_to(dest_page, dest_pt, true);
        },
        [this]() {
            if (link_hide_timer_ != nullptr && link_hide_timer_->isActive()) {
                link_hide_timer_->stop();
            }
        },
        [this]() { schedule_hide_link_preview(); });

    link_hover_timer_ = new QTimer(this);
    link_hover_timer_->setSingleShot(true);
    link_hover_timer_->setInterval(kLinkHoverDelayMs);
    connect(link_hover_timer_, &QTimer::timeout, this, &MuPdfView::show_link_preview_now);

    link_hide_timer_ = new QTimer(this);
    link_hide_timer_->setSingleShot(true);
    link_hide_timer_->setInterval(kLinkHideGraceMs);
    connect(link_hide_timer_, &QTimer::timeout, this, &MuPdfView::hide_link_preview);

    if (auto* vbar = verticalScrollBar()) {
        connect(vbar, &QScrollBar::sliderPressed, this, [this]() {
            last_jump_page_ = -1;
            last_jump_pt_ = QPointF{};
            stop_smooth_scroll();
        });
    }
    if (auto* hbar = horizontalScrollBar()) {
        connect(hbar, &QScrollBar::sliderPressed, this, [this]() {
            last_jump_page_ = -1;
            last_jump_pt_ = QPointF{};
            stop_smooth_scroll();
        });
    }
    if (auto* app = QCoreApplication::instance()) {
        app->installEventFilter(this);
    }
}

MuPdfView::~MuPdfView() {
    if (auto* app = QCoreApplication::instance()) {
        app->removeEventFilter(this);
    }
    if (link_preview_popup_ != nullptr) {
        link_preview_popup_->set_callbacks({}, {}, {});
    }
    hide_link_preview();
    stop_smooth_scroll();
    if (cancel_token_) {
        cancel_token_->store(true, std::memory_order_relaxed);
    }
    page_cache_.clear();
    fallback_cache_.clear();
    preview_page_cache_.clear();
}

void MuPdfView::set_document(std::shared_ptr<DocumentBackend> doc) {
    hide_link_preview();
    stop_smooth_scroll();
    content_shift_x_ = 0.0;
    smooth_target_shift_x_ = 0.0;
    ++doc_epoch_;
    doc_ = std::move(doc);
    current_page_ = 0;
    selections_.clear();
    search_hits_.clear();
    search_hits_by_page_.clear();
    current_search_hit_ = -1;
    nav_history_.clear();
    last_jump_page_ = -1;
    last_jump_pt_ = QPointF{};
    pending_restore_anchor_.reset();
    segments_by_page_.clear();
    segment_probes_in_flight_.clear();
    fallback_cache_.clear();
    preview_page_cache_.clear();
    invalidate_renders();
    ScopedFlag guard(programmatic_scroll_);
    rebuild_layout();
    if (verticalScrollBar() != nullptr) {
        verticalScrollBar()->setValue(0);
    }
    if (horizontalScrollBar() != nullptr) {
        horizontalScrollBar()->setValue(0);
    }
    if (viewport() != nullptr) {
        viewport()->update();
    }
}

void MuPdfView::set_zoom_mode(PdfZoomMode mode) {
    if (zoom_mode_ == mode) {
        return;
    }
    zoom_mode_ = mode;
    invalidate_renders();
    rebuild_layout();
    if (viewport() != nullptr) {
        viewport()->update();
    }
}

void MuPdfView::set_zoom_factor(double factor) {
    const double clamped = std::clamp(factor, 0.25, 4.0);
    if (zoom_mode_ == PdfZoomMode::Custom && std::abs(zoom_factor_ - clamped) < 1e-4) {
        return;
    }
    last_jump_page_ = -1;
    last_jump_pt_ = QPointF{};
    pending_restore_anchor_.reset();
    zoom_mode_ = PdfZoomMode::Custom;
    zoom_factor_ = clamped;
    invalidate_renders();
    ScopedFlag guard(programmatic_scroll_);
    rebuild_layout();
    if (viewport() != nullptr) {
        viewport()->update();
    }
}

double MuPdfView::effective_zoom_factor() const {
    if (zoom_mode_ != PdfZoomMode::FitWidth || !doc_ || doc_->page_count() <= 0 ||
        viewport() == nullptr) {
        return std::clamp(zoom_factor_, 0.25, 4.0);
    }
    const int page = std::clamp(current_page_, 0, doc_->page_count() - 1);
    const QSizeF pt = doc_->page_point_size(page);
    if (!pt.isValid() || pt.width() <= 1.0) {
        return zoom_factor_;
    }
    double content_w_pt = pt.width();
    if (column_mode_) {
        if (const auto seg_it = segments_by_page_.find(page);
            seg_it != segments_by_page_.end() && !seg_it->second.empty()) {
            const ReadingSegment& seg = seg_it->second.front();
            content_w_pt = std::max(1.0, (seg.right_frac - seg.left_frac) * pt.width());
        }
    }
    const QScreen* scr = screen() ? screen() : QGuiApplication::primaryScreen();
    const double dpi = scr ? std::max(72.0, scr->logicalDotsPerInch()) : 96.0;
    const double avail_w = static_cast<double>(std::max(120, viewport()->width() - 2 * kDocMargin));
    const double page_w_at_1 = content_w_pt * (dpi / 72.0);
    return std::clamp(avail_w / page_w_at_1, 0.25, 4.0);
}

void MuPdfView::set_zoom_anchored(double new_factor, const QPointF& viewport_anchor) {
    const double clamped = std::clamp(new_factor, 0.25, 4.0);
    if (layout_.empty() || viewport() == nullptr) {
        set_zoom_factor(clamped);
        return;
    }

    stop_smooth_scroll();
    PageHit hit;
    double rel_x = 0.5;
    double rel_y = 0.0;
    int anchor_page = current_page_;
    if (hit_test(viewport_anchor, true, hit) &&
        hit.page >= 0 && hit.page < static_cast<int>(layout_.size())) {
        const PageGeometry& g = layout_[static_cast<std::size_t>(hit.page)];
        anchor_page = hit.page;
        rel_x = std::clamp(hit.page_pt.x() / std::max(1.0, g.pt_size.width()), 0.0, 1.0);
        rel_y = std::clamp(hit.page_pt.y() / std::max(1.0, g.pt_size.height()), 0.0, 1.0);
    }

    last_jump_page_ = -1;
    last_jump_pt_ = QPointF{};
    pending_restore_anchor_.reset();
    zoom_mode_ = PdfZoomMode::Custom;
    zoom_factor_ = clamped;
    invalidate_renders();
    ScopedFlag guard(programmatic_scroll_);
    rebuild_layout();

    if (column_mode_ && column_context_visible_) {
        snap_horizontal_to_active_column();
        if (anchor_page >= 0 && anchor_page < static_cast<int>(layout_.size())) {
            const PageGeometry& ng = layout_[static_cast<std::size_t>(anchor_page)];
            const double target_doc_y = ng.doc_rect.top() + rel_y * ng.doc_rect.height();
            if (auto* vbar = verticalScrollBar()) {
                vbar->setValue(static_cast<int>(std::lround(target_doc_y - viewport_anchor.y())));
                smooth_pos_y_ = smooth_target_y_ = static_cast<double>(vbar->value());
            }
        }
    } else if (anchor_page >= 0 && anchor_page < static_cast<int>(layout_.size())) {
        const PageGeometry& ng = layout_[static_cast<std::size_t>(anchor_page)];
        const double target_doc_x = ng.doc_rect.left() + rel_x * ng.doc_rect.width();
        const double target_doc_y = ng.doc_rect.top() + rel_y * ng.doc_rect.height();
        if (auto* hbar = horizontalScrollBar()) {
            hbar->setValue(static_cast<int>(std::lround(target_doc_x - viewport_anchor.x())));
            smooth_pos_x_ = smooth_target_x_ = static_cast<double>(hbar->value());
        }
        if (auto* vbar = verticalScrollBar()) {
            vbar->setValue(static_cast<int>(std::lround(target_doc_y - viewport_anchor.y())));
            smooth_pos_y_ = smooth_target_y_ = static_cast<double>(vbar->value());
        }
    }
    update_current_page();
    if (viewport() != nullptr) {
        viewport()->update();
    }
}

void MuPdfView::set_color_mode(PdfColorMode mode) {
    if (color_mode_ == mode) {
        return;
    }
    color_mode_ = mode;
    preview_page_cache_.clear();
    hide_link_preview();
    invalidate_renders();
    if (viewport() != nullptr) {
        viewport()->update();
    }
}

std::vector<MuPdfView::ReadingSegment> MuPdfView::detect_page_segments(
    int page,
    const std::vector<PageHorizontalBox>& boxes) {
    auto full_page = [page]() {
        return std::vector<ReadingSegment>{
            ReadingSegment{page, 0.0, 1.0, 0.0, 1.0, 0, 1},
        };
    };

    std::vector<const PageHorizontalBox*> text_lines;
    std::vector<const PageHorizontalBox*> image_boxes;
    text_lines.reserve(boxes.size());
    for (const PageHorizontalBox& b : boxes) {
        if (b.is_rotated) {
            continue;
        }
        if (b.is_image) {
            if (b.right_frac > b.left_frac && b.bottom_frac > b.top_frac) {
                image_boxes.push_back(&b);
            }
            continue;
        }
        if (!b.text.isEmpty() && b.right_frac > b.left_frac && b.bottom_frac > b.top_frac) {
            text_lines.push_back(&b);
        }
    }

    if (text_lines.size() < 8) {
        return full_page();
    }

    constexpr int kBins = 400;
    struct Valley {
        double left = 0.0;
        double right = 0.0;
        double ratio = 1.0;
    };

    auto is_margin_page_num = [](const PageHorizontalBox* b) {
        return (b->right_frac - b->left_frac) < 0.06 &&
               (b->bottom_frac < 0.07 || b->top_frac > 0.92);
    };

    auto compute_bounds = [](const std::vector<const PageHorizontalBox*>& items) {
        double l = 1.0;
        double r = 0.0;
        double t = 1.0;
        double bt = 0.0;
        for (const PageHorizontalBox* b : items) {
            l = std::min(l, b->left_frac);
            r = std::max(r, b->right_frac);
            t = std::min(t, b->top_frac);
            bt = std::max(bt, b->bottom_frac);
        }
        return std::array<double, 4>{l, r, t, bt};
    };

    constexpr double kPadX = 0.025;
    constexpr double kPadY = 0.015;

    auto detect_in_band = [&](double y_lo,
                              double y_hi,
                              int min_narrow,
                              int min_flank,
                              int min_col_lines,
                              double min_col_w,
                              double max_cross_ratio) -> std::vector<ReadingSegment> {
        std::vector<const PageHorizontalBox*> band_lines;
        band_lines.reserve(text_lines.size());
        for (const PageHorizontalBox* b : text_lines) {
            if (b->bottom_frac > y_lo && b->top_frac < y_hi) {
                band_lines.push_back(b);
            }
        }
        if (static_cast<int>(band_lines.size()) < std::max(8, min_col_lines * 2)) {
            return {};
        }

        std::array<int, kBins> hist{};
        int narrow_count = 0;
        for (const PageHorizontalBox* b : band_lines) {
            const double width = b->right_frac - b->left_frac;
            if (width < 0.06 || width >= 0.55) {
                continue;
            }
            ++narrow_count;
            const int b0 = std::clamp(static_cast<int>(std::floor(b->left_frac * kBins)), 0, kBins - 1);
            const int b1 = std::clamp(static_cast<int>(std::ceil(b->right_frac * kBins)), b0 + 1, kBins);
            for (int i = b0; i < b1; ++i) {
                ++hist[static_cast<std::size_t>(i)];
            }
        }
        if (narrow_count < min_narrow) {
            return {};
        }

        // Scan using local flanking-peak thresholds so centered headers/abstracts don't hide
        // a real gutter and shorter second columns don't widen the valley past the cutoff.
        auto find_valleys = [&](int search_lo, int search_hi, int min_bins, int max_bins) {
            std::vector<Valley> valleys;
            int i = search_lo;
            while (i < search_hi) {
                int lp = 0;
                for (int j = 0; j < i; ++j) {
                    lp = std::max(lp, hist[static_cast<std::size_t>(j)]);
                }
                int rp = 0;
                for (int j = i; j < kBins; ++j) {
                    rp = std::max(rp, hist[static_cast<std::size_t>(j)]);
                }
                const int flank = std::min(lp, rp);
                if (flank < min_flank) {
                    ++i;
                    continue;
                }
                const int thresh = std::max(1, static_cast<int>(flank * 0.35));
                if (hist[static_cast<std::size_t>(i)] <= thresh) {
                    const int s = i;
                    while (i < search_hi && hist[static_cast<std::size_t>(i)] <= thresh) {
                        ++i;
                    }
                    const int e = i;
                    int lp_e = 0;
                    for (int j = 0; j < s; ++j) {
                        lp_e = std::max(lp_e, hist[static_cast<std::size_t>(j)]);
                    }
                    int rp_e = 0;
                    for (int j = e; j < kBins; ++j) {
                        rp_e = std::max(rp_e, hist[static_cast<std::size_t>(j)]);
                    }
                    const int flank_e = std::min(lp_e, rp_e);
                    if (flank_e >= min_flank && (e - s) >= min_bins && (e - s) <= max_bins) {
                        int v_min = hist[static_cast<std::size_t>(s)];
                        for (int j = s + 1; j < e; ++j) {
                            v_min = std::min(v_min, hist[static_cast<std::size_t>(j)]);
                        }
                        if (v_min <= std::max(1, static_cast<int>(flank_e * 0.35))) {
                            valleys.push_back(Valley{
                                static_cast<double>(s) / static_cast<double>(kBins),
                                static_cast<double>(e) / static_cast<double>(kBins),
                                static_cast<double>(v_min) / static_cast<double>(flank_e),
                            });
                        }
                    }
                } else {
                    ++i;
                }
            }
            return valleys;
        };

        // 1. Try 3-column split first (Science/Nature/PNAS/cheat sheets).
        const std::vector<Valley> all_valleys =
            find_valleys((kBins * 24) / 100, (kBins * 76) / 100, 2, 28);
        bool found_3 = false;
        double best_3_score = 1e9;
        Valley best_va, best_vb;
        std::array<std::vector<const PageHorizontalBox*>, 3> best_3_cols;

        for (std::size_t ia = 0; ia < all_valleys.size(); ++ia) {
            const Valley& va = all_valleys[ia];
            const double gca = 0.5 * (va.left + va.right);
            if (gca < 0.25 || gca > 0.42) {
                continue;
            }
            for (std::size_t ib = ia + 1; ib < all_valleys.size(); ++ib) {
                const Valley& vb = all_valleys[ib];
                const double gcb = 0.5 * (vb.left + vb.right);
                if (gcb < 0.58 || gcb > 0.75 || (gcb - gca) < 0.20) {
                    continue;
                }
                std::array<std::vector<const PageHorizontalBox*>, 3> cols;
                for (const PageHorizontalBox* b : band_lines) {
                    if (is_margin_page_num(b)) {
                        continue;
                    }
                    if (b->right_frac <= va.right + 0.005 && b->right_frac <= gca + 0.01) {
                        cols[0].push_back(b);
                    } else if (b->left_frac >= va.left - 0.005 && b->left_frac >= gca - 0.01 &&
                               b->right_frac <= vb.right + 0.005 && b->right_frac <= gcb + 0.01) {
                        cols[1].push_back(b);
                    } else if (b->left_frac >= vb.left - 0.005 && b->left_frac >= gcb - 0.01) {
                        cols[2].push_back(b);
                    }
                }
                if (static_cast<int>(cols[0].size()) < min_col_lines ||
                    static_cast<int>(cols[1].size()) < min_col_lines ||
                    static_cast<int>(cols[2].size()) < min_col_lines) {
                    continue;
                }
                const auto b0 = compute_bounds(cols[0]);
                const auto b1 = compute_bounds(cols[1]);
                const auto b2 = compute_bounds(cols[2]);
                const double w0 = b0[1] - b0[0];
                const double w1 = b1[1] - b1[0];
                const double w2 = b2[1] - b2[0];
                const double min_w = std::min({w0, w1, w2});
                const double max_w = std::max({w0, w1, w2});
                if (min_w < 0.16 || max_w / min_w > 1.60) {
                    continue;
                }
                const double score = 0.5 * (va.ratio + vb.ratio);
                if (!found_3 || score < best_3_score) {
                    found_3 = true;
                    best_3_score = score;
                    best_va = va;
                    best_vb = vb;
                    best_3_cols = std::move(cols);
                }
            }
        }

        if (found_3) {
            const double gca = 0.5 * (best_va.left + best_va.right);
            const double gcb = 0.5 * (best_vb.left + best_vb.right);
            const auto b0 = compute_bounds(best_3_cols[0]);
            const auto b1 = compute_bounds(best_3_cols[1]);
            const auto b2 = compute_bounds(best_3_cols[2]);
            const double three_top = std::min({b0[2], b1[2], b2[2]});

            std::vector<const PageHorizontalBox*> top_spanning;
            for (const PageHorizontalBox* b : text_lines) {
                if (!is_margin_page_num(b) && b->bottom_frac <= three_top + 0.02 &&
                    b->left_frac < best_va.right && b->right_frac > best_vb.left) {
                    top_spanning.push_back(b);
                }
            }

            std::vector<ReadingSegment> out;
            if (top_spanning.size() >= 2) {
                const auto hb = compute_bounds(top_spanning);
                const double hl = std::clamp(hb[0] - kPadX, 0.0, 1.0);
                const double hr = std::clamp(hb[1] + kPadX, hl + 0.1, 1.0);
                const double ht = std::clamp(hb[2] - kPadY, 0.0, 1.0);
                const double hbt = std::clamp(std::min(three_top, hb[3] + kPadY), ht + 0.02, 1.0);
                out.push_back(ReadingSegment{page, hl, hr, ht, hbt, 0, 1});
            }
            auto make_col = [&](const std::array<double, 4>& cb, double min_l, double max_r, int idx) {
                const double l = std::clamp(cb[0] - kPadX, min_l, max_r - 0.1);
                const double r = std::clamp(cb[1] + kPadX, l + 0.1, max_r);
                const double t = std::clamp(cb[2] - kPadY, 0.0, 1.0);
                const double bt = std::clamp(cb[3] + kPadY, t + 0.05, 1.0);
                return ReadingSegment{page, l, r, t, bt, idx, 3};
            };
            out.push_back(make_col(b0, 0.0, gca + 0.005, 0));
            out.push_back(make_col(b1, gca - 0.005, gcb + 0.005, 1));
            out.push_back(make_col(b2, gcb - 0.005, 1.0, 2));
            return out;
        }

        // 2. Try 2-column split (best balanced valley inside [0.36, 0.64]).
        const std::vector<Valley> mid_valleys =
            find_valleys((kBins * 36) / 100, (kBins * 64) / 100, 2, 40);
        bool found_2 = false;
        double best_2_score = 1e9;
        Valley best_v;
        std::vector<const PageHorizontalBox*> left_lines;
        std::vector<const PageHorizontalBox*> right_lines;
        std::vector<const PageHorizontalBox*> spanning_lines;

        for (const Valley& v : mid_valleys) {
            const double gc = 0.5 * (v.left + v.right);
            std::vector<const PageHorizontalBox*> cand_left;
            std::vector<const PageHorizontalBox*> cand_right;
            std::vector<const PageHorizontalBox*> cand_span;
            std::vector<const PageHorizontalBox*> cand_cross;
            for (const PageHorizontalBox* b : band_lines) {
                if (is_margin_page_num(b)) {
                    continue;
                }
                const double width = b->right_frac - b->left_frac;
                if (b->right_frac <= v.right + 0.005 && b->right_frac <= gc + 0.01) {
                    cand_left.push_back(b);
                } else if (b->left_frac >= v.left - 0.005 && b->left_frac >= gc - 0.01) {
                    cand_right.push_back(b);
                } else if (b->left_frac < v.right && b->right_frac > v.left) {
                    cand_span.push_back(b);
                    if (width >= 0.12 && width < 0.50 && b->left_frac < v.left - 0.01 &&
                        b->right_frac > v.right + 0.01) {
                        cand_cross.push_back(b);
                    }
                }
            }
            if (static_cast<int>(cand_left.size()) < min_col_lines ||
                static_cast<int>(cand_right.size()) < min_col_lines) {
                continue;
            }
            const auto lb = compute_bounds(cand_left);
            const auto rb = compute_bounds(cand_right);
            const double w0 = lb[1] - lb[0];
            const double w1 = rb[1] - rb[0];
            if (std::min(w0, w1) < min_col_w || std::max(w0, w1) / std::min(w0, w1) > 1.65) {
                continue;
            }
            const double two_top = std::min(lb[2], rb[2]);
            const double two_bot = std::max(lb[3], rb[3]);
            int body_cross = 0;
            for (const PageHorizontalBox* b : cand_cross) {
                if (b->bottom_frac > two_top + 0.02 && b->top_frac < two_bot - 0.02) {
                    ++body_cross;
                }
            }
            const int total_body =
                static_cast<int>(cand_left.size() + cand_right.size()) + body_cross;
            if (static_cast<double>(body_cross) / static_cast<double>(std::max(1, total_body)) >
                max_cross_ratio) {
                continue;
            }
            const double score = v.ratio + std::abs(gc - 0.50) * 0.5 - (v.right - v.left) * 0.5;
            if (!found_2 || score < best_2_score) {
                found_2 = true;
                best_2_score = score;
                best_v = v;
                left_lines = std::move(cand_left);
                right_lines = std::move(cand_right);
                spanning_lines = std::move(cand_span);
            }
        }

        if (!found_2) {
            return {};
        }

        const double gutter_left = best_v.left;
        const double gutter_right = best_v.right;
        const double gutter_center = 0.5 * (gutter_left + gutter_right);

        const auto left_b = compute_bounds(left_lines);
        const auto right_b = compute_bounds(right_lines);
        const double two_top = std::min(left_b[2], right_b[2]);
        const double two_bot = std::max(left_b[3], right_b[3]);

        // Re-collect top/bottom spanning lines across the entire page height when using a sub-band.
        if (y_lo > 0.0 || y_hi < 1.0) {
            spanning_lines.clear();
            for (const PageHorizontalBox* b : text_lines) {
                if (!is_margin_page_num(b) && b->left_frac < gutter_right &&
                    b->right_frac > gutter_left) {
                    spanning_lines.push_back(b);
                }
            }
        }

        double col0_top = left_b[2];
        double col0_bot = left_b[3];
        double col1_top = right_b[2];
        double col1_bot = right_b[3];
        std::vector<const PageHorizontalBox*> top_spanning;
        std::vector<const PageHorizontalBox*> bot_spanning;

        for (const PageHorizontalBox* b : spanning_lines) {
            if (b->bottom_frac <= two_top + 0.02) {
                top_spanning.push_back(b);
            } else if (b->top_frac >= two_bot - 0.02) {
                bot_spanning.push_back(b);
            }
        }
        for (const PageHorizontalBox* img : image_boxes) {
            const bool is_wide =
                (img->left_frac < gutter_left - 0.02 && img->right_frac > gutter_right + 0.02);
            if (is_wide) {
                if (img->bottom_frac <= two_top + 0.02) {
                    top_spanning.push_back(img);
                } else if (img->top_frac >= two_bot - 0.02) {
                    bot_spanning.push_back(img);
                }
            } else if (img->right_frac <= gutter_right + 0.02) {
                col0_top = std::min(col0_top, img->top_frac);
                col0_bot = std::max(col0_bot, img->bottom_frac);
            } else if (img->left_frac >= gutter_left - 0.02) {
                col1_top = std::min(col1_top, img->top_frac);
                col1_bot = std::max(col1_bot, img->bottom_frac);
            }
        }

        const double col0_l = std::clamp(left_b[0] - kPadX, 0.0, gutter_center);
        const double col0_r = std::clamp(left_b[1] + kPadX, col0_l + 0.1, gutter_center + 0.005);
        const double col1_l = std::clamp(right_b[0] - kPadX, gutter_center - 0.005, 1.0);
        const double col1_r = std::clamp(right_b[1] + kPadX, col1_l + 0.1, 1.0);

        std::vector<ReadingSegment> out;
        if (top_spanning.size() >= 2) {
            const auto hb = compute_bounds(top_spanning);
            const double hl = std::clamp(hb[0] - kPadX, 0.0, 1.0);
            const double hr = std::clamp(hb[1] + kPadX, hl + 0.1, 1.0);
            const double ht = std::clamp(hb[2] - kPadY, 0.0, 1.0);
            const double hbt = std::clamp(std::min(two_top, hb[3] + kPadY), ht + 0.02, 1.0);
            out.push_back(ReadingSegment{page, hl, hr, ht, hbt, 0, 1});
        }

        const double c0t = std::clamp(col0_top - kPadY, 0.0, 1.0);
        const double c0b = std::clamp(col0_bot + kPadY, c0t + 0.05, 1.0);
        const double c1t = std::clamp(col1_top - kPadY, 0.0, 1.0);
        const double c1b = std::clamp(col1_bot + kPadY, c1t + 0.05, 1.0);
        out.push_back(ReadingSegment{page, col0_l, col0_r, c0t, c0b, 0, 2});
        out.push_back(ReadingSegment{page, col1_l, col1_r, c1t, c1b, 1, 2});

        if (bot_spanning.size() >= 2) {
            const auto fb = compute_bounds(bot_spanning);
            const double fl = std::clamp(fb[0] - kPadX, 0.0, 1.0);
            const double fr = std::clamp(fb[1] + kPadX, fl + 0.1, 1.0);
            const double ft = std::clamp(std::max(two_bot, fb[2] - kPadY), 0.0, 1.0);
            const double fbt = std::clamp(fb[3] + kPadY, ft + 0.02, 1.0);
            out.push_back(ReadingSegment{page, fl, fr, ft, fbt, 0, 1});
        }
        return out;
    };

    // 1. Full-page detection first.
    if (auto full = detect_in_band(0.0, 1.0, 8, 4, 5, 0.20, 0.15); !full.empty()) {
        return full;
    }

    // 2. Strict sub-band fallback: handles title pages, abstracts, and full-width figures
    //    obscuring the gutter while rejecting small tables/lists in single-column books.
    if (text_lines.size() >= 16) {
        const std::array<std::pair<double, double>, 4> bands{{
            {0.35, 1.0},
            {0.50, 1.0},
            {0.20, 0.80},
            {0.0, 0.55},
        }};
        for (const auto& [ylo, yhi] : bands) {
            if (auto sub = detect_in_band(ylo, yhi, 14, 6, 8, 0.25, 0.05); !sub.empty()) {
                return sub;
            }
        }
    }

    return full_page();
}

void MuPdfView::set_column_mode(bool enabled) {
    if (column_mode_ == enabled) {
        return;
    }
    stop_smooth_scroll();
    column_mode_ = enabled;
    column_pan_active_ = false;
    active_column_page_ = current_page_;
    active_column_index_ = 0;
    content_shift_x_ = 0.0;
    smooth_target_shift_x_ = 0.0;
    last_jump_page_ = -1;
    last_jump_pt_ = QPointF{};
    invalidate_renders();
    {
        ScopedFlag guard(programmatic_scroll_);
        rebuild_layout();
    }
    if (column_mode_ && doc_) {
        const int cur = std::clamp(current_page_, 0, std::max(0, doc_->page_count() - 1));
        if (segments_by_page_.contains(cur)) {
            active_column_index_ = best_column_index_for_viewport(cur);
            pending_column_snap_ = false;
            snap_horizontal_to_active_column();
        } else {
            pending_column_snap_ = true;
            schedule_segment_probes(cur, cur);
        }
    } else {
        pending_column_snap_ = false;
    }
    if (viewport() != nullptr) {
        viewport()->update();
    }
}

void MuPdfView::set_column_context_visible(bool enabled) {
    if (column_context_visible_ == enabled) {
        return;
    }
    column_context_visible_ = enabled;
    if (column_mode_) {
        if (column_context_visible_) {
            snap_horizontal_to_active_column();
        }
        if (viewport() != nullptr) {
            viewport()->update();
        }
    }
}

void MuPdfView::set_page_segments(int page, std::vector<ReadingSegment> segments) {
    if (page < 0 || segments.empty()) {
        return;
    }
    segments_by_page_.insert_or_assign(page, std::move(segments));
    if (column_mode_) {
        invalidate_renders();
        ScopedFlag guard(programmatic_scroll_);
        rebuild_layout();
        if (page == current_page_) {
            snap_horizontal_to_active_column();
        }
        if (viewport() != nullptr) {
            viewport()->update();
        }
    }
}

MuPdfView::ReadingSegment MuPdfView::column_segment_at(int page, int seg_idx) const {
    if (const auto it = segments_by_page_.find(page);
        it != segments_by_page_.end() && !it->second.empty()) {
        const int clamped = std::clamp(seg_idx, 0, static_cast<int>(it->second.size()) - 1);
        return it->second[static_cast<std::size_t>(clamped)];
    }
    return ReadingSegment{page, 0.0, 1.0, 0.0, 1.0, 0, 1};
}

int MuPdfView::best_column_index_for_viewport(int page) const {
    const auto it = segments_by_page_.find(page);
    if (it == segments_by_page_.end() || it->second.size() <= 1 ||
        layout_.empty() || viewport() == nullptr ||
        page < 0 || page >= static_cast<int>(layout_.size())) {
        return 0;
    }
    const auto& segs = it->second;
    const PageGeometry& g = layout_[static_cast<std::size_t>(page)];
    const double sy = verticalScrollBar() ? static_cast<double>(verticalScrollBar()->value()) : 0.0;
    const double sx = horizontalScrollBar() ? static_cast<double>(horizontalScrollBar()->value()) : 0.0;
    const double vp_w = static_cast<double>(viewport()->width());
    const double vp_h = static_cast<double>(viewport()->height());
    const double probe_y_frac = std::clamp(
        (sy + vp_h * 0.30 - g.doc_rect.top()) / std::max(1.0, g.doc_rect.height()), 0.0, 1.0);
    const double probe_x_frac = std::clamp(
        (sx + vp_w * 0.50 - g.doc_rect.left()) / std::max(1.0, g.doc_rect.width()), 0.0, 1.0);

    // If the user is clearly above the two-column region on a title/header segment, keep it.
    if (segs[0].column_count == 1 && probe_y_frac < segs[0].bottom_frac) {
        return 0;
    }

    // Prefer the column segment whose horizontal center is closest to the viewport center
    // (biasing slightly toward the left column when the full page is centered).
    int best_idx = (segs[0].column_count == 1) ? 1 : 0;
    double best_dist = 1e9;
    for (int i = 0; i < static_cast<int>(segs.size()); ++i) {
        const ReadingSegment& s = segs[static_cast<std::size_t>(i)];
        if (s.column_count < 2) {
            continue;
        }
        const double cx = 0.5 * (s.left_frac + s.right_frac);
        const double d = std::abs(probe_x_frac - cx) + (i == best_idx ? 0.0 : 0.06);
        if (d < best_dist) {
            best_dist = d;
            best_idx = i;
        }
    }
    return best_idx;
}

bool MuPdfView::try_advance_column(int direction) {
    if (!column_mode_ || !doc_ || layout_.empty() || viewport() == nullptr || direction == 0) {
        return false;
    }
    if (column_pan_active_ ||
        (column_pan_cooldown_.isValid() && column_pan_cooldown_.elapsed() < 260)) {
        return true;
    }
    const int p = std::clamp(current_page_, 0, static_cast<int>(layout_.size()) - 1);
    const auto it = segments_by_page_.find(p);
    if (it == segments_by_page_.end() || it->second.size() <= 1) {
        return false;
    }
    const auto& segs = it->second;
    if (active_column_page_ != p) {
        active_column_page_ = p;
        active_column_index_ = (direction > 0) ? 0 : static_cast<int>(segs.size()) - 1;
    }
    active_column_index_ =
        std::clamp(active_column_index_, 0, static_cast<int>(segs.size()) - 1);

    const PageGeometry& g = layout_[static_cast<std::size_t>(p)];
    const ReadingSegment& seg = segs[static_cast<std::size_t>(active_column_index_)];
    const double seg_top_y = g.doc_rect.top() + seg.top_frac * g.doc_rect.height();
    const double seg_bot_y = g.doc_rect.top() + seg.bottom_frac * g.doc_rect.height();
    const double sy = verticalScrollBar() ? static_cast<double>(verticalScrollBar()->value()) : 0.0;
    const double min_y =
        verticalScrollBar() ? static_cast<double>(verticalScrollBar()->minimum()) : 0.0;
    const double max_y =
        verticalScrollBar() ? static_cast<double>(verticalScrollBar()->maximum()) : sy;
    const double vp_h = static_cast<double>(viewport()->height());
    // Allow ~28% viewport leeway so the last/first line moves closer to mid-screen before switching.
    const double leeway_y = std::min(vp_h * 0.28, std::max(24.0, (seg_bot_y - seg_top_y) * 0.25));

    if (direction > 0) {
        const double down_trigger = std::min(max_y - 12.0, seg_bot_y - (vp_h - leeway_y));
        if (sy >= down_trigger &&
            active_column_index_ + 1 < static_cast<int>(segs.size())) {
            ++active_column_index_;
            animate_to_column(p, active_column_index_, false);
            return true;
        }
    } else {
        const double up_trigger = std::max(min_y + 12.0, seg_top_y - leeway_y);
        if (sy <= up_trigger && active_column_index_ > 0) {
            const ReadingSegment& prev_seg = segs[static_cast<std::size_t>(active_column_index_ - 1)];
            // Avoid snapping right to center (0.5) for a short title/header strip when
            // scrolling up to the top of page 1 from the left column.
            if (prev_seg.column_count == 1 &&
                (prev_seg.bottom_frac - prev_seg.top_frac) < 0.20) {
                return false;
            }
            --active_column_index_;
            animate_to_column(p, active_column_index_, true);
            return true;
        }
    }
    return false;
}

void MuPdfView::animate_to_column(int page, int col_idx, bool align_bottom) {
    if (layout_.empty() || viewport() == nullptr ||
        page < 0 || page >= static_cast<int>(layout_.size())) {
        return;
    }
    const PageGeometry& g = layout_[static_cast<std::size_t>(page)];
    const ReadingSegment seg = column_segment_at(page, col_idx);
    const double vp_w = static_cast<double>(viewport()->width());
    const double vp_h = static_cast<double>(viewport()->height());
    constexpr double kColPadY = 20.0;

    const double seg_top_y = g.doc_rect.top() + seg.top_frac * g.doc_rect.height();
    const double seg_bot_y = g.doc_rect.top() + seg.bottom_frac * g.doc_rect.height();
    double desired_y = align_bottom ? (seg_bot_y - vp_h + kColPadY) : (seg_top_y - kColPadY);

    if (auto* vbar = verticalScrollBar()) {
        smooth_pos_y_ = static_cast<double>(vbar->value());
        smooth_target_y_ = std::clamp(
            desired_y, static_cast<double>(vbar->minimum()), static_cast<double>(vbar->maximum()));
    }

    const double center_frac = 0.5 * (seg.left_frac + seg.right_frac);
    const double target_base_x = g.base_x + center_frac * g.doc_rect.width();
    auto* hbar = horizontalScrollBar();
    const bool scrollable = (hbar != nullptr && hbar->maximum() > hbar->minimum());
    if (scrollable) {
        smooth_pos_x_ = static_cast<double>(hbar->value());
        smooth_target_x_ = std::clamp(
            target_base_x - 0.5 * vp_w,
            static_cast<double>(hbar->minimum()),
            static_cast<double>(hbar->maximum()));
        smooth_target_shift_x_ = 0.0;
    } else {
        const double raw_shift = 0.5 * vp_w - target_base_x;
        smooth_target_shift_x_ =
            std::clamp(raw_shift, -0.45 * g.doc_rect.width(), 0.45 * g.doc_rect.width());
        smooth_pos_x_ = smooth_target_x_ = 0.0;
    }

    column_pan_active_ = true;
    column_pan_cooldown_.start();
    smooth_clock_.start();
    if (smooth_scroll_timer_ != nullptr && !smooth_scroll_timer_->isActive()) {
        smooth_scroll_timer_->start();
    }
}

void MuPdfView::pan_horizontal_to_active_column() {
    if (!column_mode_ || layout_.empty() || viewport() == nullptr) {
        return;
    }
    const int p = std::clamp(current_page_, 0, static_cast<int>(layout_.size()) - 1);
    active_column_page_ = p;
    const ReadingSegment seg = column_segment_at(p, active_column_index_);
    const PageGeometry& g = layout_[static_cast<std::size_t>(p)];
    const double center_frac = 0.5 * (seg.left_frac + seg.right_frac);
    const double target_base_x = g.base_x + center_frac * g.doc_rect.width();
    const double vp_w = static_cast<double>(viewport()->width());

    auto* hbar = horizontalScrollBar();
    const bool scrollable = (hbar != nullptr && hbar->maximum() > hbar->minimum());
    if (scrollable) {
        smooth_pos_x_ = static_cast<double>(hbar->value());
        smooth_target_x_ = std::clamp(
            target_base_x - 0.5 * vp_w,
            static_cast<double>(hbar->minimum()),
            static_cast<double>(hbar->maximum()));
        smooth_target_shift_x_ = 0.0;
    } else {
        const double raw_shift = 0.5 * vp_w - target_base_x;
        smooth_target_shift_x_ =
            std::clamp(raw_shift, -0.45 * g.doc_rect.width(), 0.45 * g.doc_rect.width());
        smooth_pos_x_ = smooth_target_x_ = 0.0;
    }
    if (auto* vbar = verticalScrollBar();
        smooth_scroll_timer_ == nullptr || !smooth_scroll_timer_->isActive()) {
        if (vbar != nullptr) {
            smooth_pos_y_ = smooth_target_y_ = static_cast<double>(vbar->value());
        }
        smooth_clock_.start();
    }
    if (smooth_scroll_timer_ != nullptr && !smooth_scroll_timer_->isActive()) {
        smooth_scroll_timer_->start();
    }
}

void MuPdfView::snap_horizontal_to_active_column() {
    if (!column_mode_ || layout_.empty() || viewport() == nullptr) {
        return;
    }
    const int p = std::clamp(current_page_, 0, static_cast<int>(layout_.size()) - 1);
    active_column_page_ = p;
    const ReadingSegment seg = column_segment_at(p, active_column_index_);
    const PageGeometry& g = layout_[static_cast<std::size_t>(p)];
    const double center_frac = 0.5 * (seg.left_frac + seg.right_frac);
    const double target_base_x = g.base_x + center_frac * g.doc_rect.width();
    const double vp_w = static_cast<double>(viewport()->width());

    auto* hbar = horizontalScrollBar();
    const bool scrollable = (hbar != nullptr && hbar->maximum() > hbar->minimum());
    if (scrollable) {
        if (std::abs(content_shift_x_) > 1e-4) {
            content_shift_x_ = 0.0;
            smooth_target_shift_x_ = 0.0;
            for (PageGeometry& pg : layout_) {
                pg.doc_rect.moveLeft(pg.base_x);
            }
        }
        const int desired = std::clamp(
            static_cast<int>(std::lround(target_base_x - 0.5 * vp_w)),
            hbar->minimum(),
            hbar->maximum());
        ScopedFlag guard(applying_content_frame_);
        hbar->setValue(desired);
        smooth_pos_x_ = smooth_target_x_ = static_cast<double>(hbar->value());
    } else {
        const double raw_shift = 0.5 * vp_w - target_base_x;
        const double new_shift =
            std::clamp(raw_shift, -0.45 * g.doc_rect.width(), 0.45 * g.doc_rect.width());
        content_shift_x_ = smooth_target_shift_x_ = new_shift;
        for (PageGeometry& pg : layout_) {
            pg.doc_rect.moveLeft(pg.base_x + content_shift_x_);
        }
    }
}

std::optional<MuPdfView::ScrollAnchor> MuPdfView::scroll_anchor(int zero_page) const {
    if (layout_.empty() || viewport() == nullptr) {
        return std::nullopt;
    }
    const int target =
        (zero_page >= 0) ? std::clamp(zero_page, 0, static_cast<int>(layout_.size()) - 1)
                         : std::clamp(current_page_, 0, static_cast<int>(layout_.size()) - 1);
    const PageGeometry& g = layout_[static_cast<std::size_t>(target)];
    const double sy = verticalScrollBar() ? static_cast<double>(verticalScrollBar()->value()) : 0.0;
    const double y_frac =
        std::clamp((sy - g.doc_rect.top()) / std::max(1.0, g.doc_rect.height()), -2.0, 2.0);

    std::optional<double> x_frac;
    if (const auto* hbar = horizontalScrollBar(); hbar != nullptr && hbar->maximum() > 0) {
        const double sx = static_cast<double>(hbar->value());
        x_frac = std::clamp((sx - g.doc_rect.left()) / std::max(1.0, g.doc_rect.width()),
                            -0.5, 1.5);
    }
    return ScrollAnchor{g.page, y_frac, x_frac};
}

void MuPdfView::restore_scroll_anchor(int zero_page,
                                      double y_frac,
                                      std::optional<double> x_frac) {
    if (layout_.empty()) {
        return;
    }
    const int target = std::clamp(zero_page, 0, static_cast<int>(layout_.size()) - 1);
    ScrollAnchor anchor;
    anchor.page = target;
    anchor.y_frac = std::clamp(y_frac, -2.0, 2.0);
    if (x_frac && std::isfinite(*x_frac)) {
        anchor.x_frac = std::clamp(*x_frac, -0.5, 1.5);
    }

    stop_smooth_scroll();
    last_jump_page_ = -1;
    last_jump_pt_ = QPointF{};
    pending_restore_anchor_ = anchor;
    {
        ScopedFlag guard(programmatic_scroll_);
        apply_scroll_anchor(anchor);
    }

    if (current_page_ != target) {
        current_page_ = target;
        emit current_page_changed(current_page_);
    } else {
        update_current_page();
    }
    if (viewport() != nullptr) {
        viewport()->update();
    }
}

void MuPdfView::apply_scroll_anchor(const ScrollAnchor& anchor) {
    if (layout_.empty()) {
        return;
    }
    const int target = std::clamp(anchor.page, 0, static_cast<int>(layout_.size()) - 1);
    const PageGeometry& g = layout_[static_cast<std::size_t>(target)];
    if (auto* vbar = verticalScrollBar()) {
        const int sy = static_cast<int>(
            std::lround(g.doc_rect.top() + anchor.y_frac * g.doc_rect.height()));
        vbar->setValue(std::clamp(sy, vbar->minimum(), vbar->maximum()));
        smooth_pos_y_ = smooth_target_y_ = static_cast<double>(vbar->value());
    }
    if (anchor.x_frac.has_value()) {
        if (auto* hbar = horizontalScrollBar(); hbar != nullptr && hbar->maximum() > 0) {
            const int sx = static_cast<int>(
                std::lround(g.doc_rect.left() + *anchor.x_frac * g.doc_rect.width()));
            hbar->setValue(std::clamp(sx, hbar->minimum(), hbar->maximum()));
            smooth_pos_x_ = smooth_target_x_ = static_cast<double>(hbar->value());
        }
    }
}

void MuPdfView::jump_to(int zero_page, const QPointF& page_pt, bool record_history) {
    if (layout_.empty()) {
        return;
    }
    const int target = std::clamp(zero_page, 0, static_cast<int>(layout_.size()) - 1);

    if (record_history && viewport() != nullptr) {
        PageHit cur_hit;
        if (hit_test(QPointF(viewport()->width() * 0.5, 24.0), true, cur_hit)) {
            if (cur_hit.page != target ||
                (cur_hit.page_pt - page_pt).manhattanLength() > 24.0) {
                nav_history_.push_back(NavLocation{cur_hit.page, QPointF(0.0, cur_hit.page_pt.y())});
                if (nav_history_.size() > 64) {
                    nav_history_.erase(nav_history_.begin());
                }
            }
        }
    }

    stop_smooth_scroll();
    pending_restore_anchor_.reset();
    last_jump_page_ = target;
    last_jump_pt_ = page_pt;
    {
        ScopedFlag guard(programmatic_scroll_);
        apply_jump_scroll(target, page_pt);
    }

    if (current_page_ != target) {
        current_page_ = target;
        emit current_page_changed(current_page_);
    } else {
        update_current_page();
    }
    if (viewport() != nullptr) {
        viewport()->update();
    }
}

void MuPdfView::apply_jump_scroll(int target, const QPointF& page_pt) {
    if (target < 0 || target >= static_cast<int>(layout_.size())) {
        return;
    }
    const PageGeometry& g = layout_[static_cast<std::size_t>(target)];
    const double top_pad =
        (viewport() != nullptr) ? std::clamp(viewport()->height() * 0.25, 24.0, 180.0) : 24.0;
    const int sy = static_cast<int>(
        std::lround(g.doc_rect.top() + page_pt.y() * g.scale_y - top_pad));
    if (auto* vbar = verticalScrollBar()) {
        vbar->setValue(std::clamp(sy, vbar->minimum(), vbar->maximum()));
        smooth_pos_y_ = smooth_target_y_ = static_cast<double>(vbar->value());
    }
    if (page_pt.x() > 1.0) {
        if (auto* hbar = horizontalScrollBar()) {
            if (hbar->maximum() > 0) {
                const int sx = static_cast<int>(
                    std::lround(g.doc_rect.left() + page_pt.x() * g.scale_x - 40.0));
                hbar->setValue(std::clamp(sx, hbar->minimum(), hbar->maximum()));
                smooth_pos_x_ = smooth_target_x_ = static_cast<double>(hbar->value());
            }
        }
    }
}

void MuPdfView::navigate_back() {
    if (nav_history_.empty()) {
        return;
    }
    const NavLocation prev = nav_history_.back();
    nav_history_.pop_back();
    jump_to(prev.page, QPointF(0.0, prev.page_pt.y()), false);
    emit vertical_scroll_changed();
}

void MuPdfView::recenter_on_current_search_hit() {
    if (current_search_hit_ >= 0 &&
        current_search_hit_ < static_cast<int>(search_hits_.size())) {
        const PdfSearchHit& hit = search_hits_[static_cast<std::size_t>(current_search_hit_)];
        jump_to(hit.page, hit.location_pt, false);
    } else if (last_jump_page_ >= 0 &&
               last_jump_page_ < static_cast<int>(layout_.size())) {
        ScopedFlag guard(programmatic_scroll_);
        apply_jump_scroll(last_jump_page_, last_jump_pt_);
    }
}

void MuPdfView::set_search_hits(std::vector<PdfSearchHit> hits) {
    search_hits_ = std::move(hits);
    search_hits_by_page_.clear();
    for (std::size_t i = 0; i < search_hits_.size(); ++i) {
        search_hits_by_page_[search_hits_[i].page].push_back(i);
    }
    current_search_hit_ = -1;
    if (viewport() != nullptr) {
        viewport()->update();
    }
}

void MuPdfView::set_current_search_hit(int idx) {
    current_search_hit_ =
        (idx >= 0 && idx < static_cast<int>(search_hits_.size())) ? idx : -1;
    if (viewport() != nullptr) {
        viewport()->update();
    }
}

void MuPdfView::clear_search_hits() {
    if (search_hits_.empty() && current_search_hit_ < 0) {
        return;
    }
    search_hits_.clear();
    search_hits_by_page_.clear();
    current_search_hit_ = -1;
    if (viewport() != nullptr) {
        viewport()->update();
    }
}

bool MuPdfView::has_selection() const noexcept {
    for (const PageSelection& entry : selections_) {
        if (!entry.sel.text.isEmpty() && !entry.sel.quads_pt.empty()) {
            return true;
        }
    }
    return false;
}

QString MuPdfView::selected_text() const {
    QStringList parts;
    for (const PageSelection& entry : selections_) {
        if (!entry.sel.text.isEmpty()) {
            parts.append(entry.sel.text);
        }
    }
    return parts.join(QStringLiteral("\n"));
}

void MuPdfView::copy_selection() {
    const QString text = selected_text();
    if (text.isEmpty()) {
        return;
    }
    QApplication::clipboard()->setText(text);
    emit status_message(QStringLiteral("Copied %1 characters").arg(text.size()));
}

void MuPdfView::clear_selection() {
    if (selections_.empty()) {
        return;
    }
    selections_.clear();
    anchor_page_ = -1;
    dragging_ = false;
    if (viewport() != nullptr) {
        viewport()->update();
    }
}

void MuPdfView::select_current_page() {
    if (!doc_ || doc_->page_count() <= 0) {
        return;
    }
    const int page = std::clamp(current_page_, 0, doc_->page_count() - 1);
    PdfTextSelection all = doc_->select_all_text(page);
    selections_.clear();
    if (!all.text.isEmpty()) {
        selections_.push_back(PageSelection{page, std::move(all)});
    }
    if (viewport() != nullptr) {
        viewport()->update();
    }
}

void MuPdfView::rebuild_layout() {
    if (rebuilding_layout_) {
        return;
    }
    ScopedFlag rebuild_guard(rebuilding_layout_);
    ScopedFlag guard(programmatic_scroll_);

    int anchor_page = -1;
    int anchor_col = 0;
    double anchor_rel_y = 0.0;
    if (!layout_.empty() && verticalScrollBar() != nullptr && viewport() != nullptr) {
        const double sy = static_cast<double>(verticalScrollBar()->value());
        const double probe_y = sy + static_cast<double>(viewport()->height()) * 0.35;
        auto it = std::lower_bound(
            layout_.begin(), layout_.end(), probe_y,
            [](const PageGeometry& g, double y) { return g.doc_rect.bottom() < y; });
        const PageGeometry& g = (it != layout_.end()) ? *it : layout_.back();
        anchor_page = g.page;
        anchor_col = g.column_index;
        if (g.doc_rect.height() > 1.0) {
            anchor_rel_y = std::clamp((sy - g.doc_rect.top()) / g.doc_rect.height(), -0.5, 1.5);
        }
    }

    const double prev_ratio_y =
        (verticalScrollBar() && verticalScrollBar()->maximum() > 0)
            ? static_cast<double>(verticalScrollBar()->value()) /
                  static_cast<double>(verticalScrollBar()->maximum())
            : 0.0;

    layout_.clear();
    total_doc_w_ = 0;
    total_doc_h_ = 0;

    if (!doc_ || doc_->page_count() <= 0 || viewport() == nullptr) {
        if (verticalScrollBar() != nullptr) {
            verticalScrollBar()->setRange(0, 0);
        }
        if (horizontalScrollBar() != nullptr) {
            horizontalScrollBar()->setRange(0, 0);
        }
        return;
    }

    const int count = doc_->page_count();
    const QScreen* scr = screen() ? screen() : QGuiApplication::primaryScreen();
    const double dpi = scr ? std::max(72.0, scr->logicalDotsPerInch()) : 96.0;
    const double screen_res = dpi / 72.0;

    const QSize vp_size = viewport()->size();
    const int avail_w = std::max(120, vp_size.width() - 2 * kDocMargin);

    struct RawSize {
        int page = 0;
        int column_index = 0;
        int column_count = 1;
        QSize px_size;
        QRectF crop_pt;
        QSizeF pt_size;
    };
    std::vector<RawSize> sizes;
    sizes.reserve(static_cast<std::size_t>(count));

    int max_page_w = 0;
    for (int p = 0; p < count; ++p) {
        const QSizeF pt = doc_->page_point_size(p);
        if (!pt.isValid() || pt.width() <= 0.0 || pt.height() <= 0.0) {
            continue;
        }
        QSize px;
        if (zoom_mode_ == PdfZoomMode::Custom) {
            px = QSize(static_cast<int>(std::lround(pt.width() * zoom_factor_ * screen_res)),
                       static_cast<int>(std::lround(pt.height() * zoom_factor_ * screen_res)));
        } else if (column_mode_) {
            const ReadingSegment seg = column_segment_at(p, 0);
            const double col_frac = std::clamp(seg.right_frac - seg.left_frac, 0.25, 1.0);
            const int w = static_cast<int>(std::lround(avail_w / col_frac));
            const int h = static_cast<int>(std::lround(pt.height() * w / pt.width()));
            px = QSize(w, std::max(1, h));
        } else {
            const int w = avail_w;
            const int h = static_cast<int>(std::lround(pt.height() * w / pt.width()));
            px = QSize(w, std::max(1, h));
        }
        px.setWidth(std::max(1, px.width()));
        px.setHeight(std::max(1, px.height()));
        max_page_w = std::max(max_page_w, px.width());
        sizes.push_back(
            RawSize{p, 0, 1, px, QRectF(0.0, 0.0, pt.width(), pt.height()), pt});
    }

    if (sizes.empty()) {
        return;
    }

    total_doc_w_ = std::max(vp_size.width(), max_page_w + 2 * kDocMargin);
    const int content_w = total_doc_w_ - 2 * kDocMargin;

    int y = kDocMargin;
    layout_.reserve(sizes.size());
    for (std::size_t i = 0; i < sizes.size(); ++i) {
        const RawSize& rs = sizes[i];
        const double base_x =
            static_cast<double>(kDocMargin) + 0.5 * static_cast<double>(content_w - rs.px_size.width());
        PageGeometry g;
        g.page = rs.page;
        g.column_index = rs.column_index;
        g.column_count = rs.column_count;
        g.base_x = base_x;
        g.doc_rect = QRectF(base_x + content_shift_x_, static_cast<double>(y),
                            static_cast<double>(rs.px_size.width()),
                            static_cast<double>(rs.px_size.height()));
        g.crop_pt = rs.crop_pt;
        g.pt_size = rs.pt_size;
        g.scale_x = static_cast<double>(rs.px_size.width()) / std::max(1.0, rs.crop_pt.width());
        g.scale_y = static_cast<double>(rs.px_size.height()) / std::max(1.0, rs.crop_pt.height());
        layout_.push_back(g);

        y += rs.px_size.height() + (i + 1 < sizes.size() ? kPageSpacing : 0);
    }
    total_doc_h_ = std::max(vp_size.height(), y + kDocMargin);

    if (auto* hbar = horizontalScrollBar()) {
        const int max_x = std::max(0, total_doc_w_ - vp_size.width());
        hbar->setRange(0, max_x);
        hbar->setPageStep(vp_size.width());
        hbar->setSingleStep(40);
        if (last_jump_page_ < 0 && hbar->value() > max_x) {
            hbar->setValue(max_x);
        }
        smooth_pos_x_ = smooth_target_x_ = static_cast<double>(hbar->value());
    }
    if (auto* vbar = verticalScrollBar()) {
        const int max_y = std::max(0, total_doc_h_ - vp_size.height());
        vbar->setRange(0, max_y);
        vbar->setPageStep(vp_size.height());
        vbar->setSingleStep(48);
        if (pending_restore_anchor_.has_value()) {
            apply_scroll_anchor(*pending_restore_anchor_);
        } else if (last_jump_page_ >= 0 && last_jump_page_ < count) {
            apply_jump_scroll(last_jump_page_, last_jump_pt_);
        } else {
            int restored_y = -1;
            if (anchor_page >= 0) {
                int best_idx = -1;
                for (int i = 0; i < static_cast<int>(layout_.size()); ++i) {
                    const PageGeometry& g = layout_[static_cast<std::size_t>(i)];
                    if (g.page == anchor_page) {
                        if (best_idx < 0 || g.column_index == anchor_col) {
                            best_idx = i;
                        }
                        if (g.column_index == anchor_col) {
                            break;
                        }
                    }
                }
                if (best_idx >= 0) {
                    const PageGeometry& g = layout_[static_cast<std::size_t>(best_idx)];
                    restored_y = static_cast<int>(
                        std::lround(g.doc_rect.top() + anchor_rel_y * g.doc_rect.height()));
                }
            }
            if (restored_y < 0 && max_y > 0 && prev_ratio_y > 0.0) {
                restored_y = static_cast<int>(std::lround(prev_ratio_y * max_y));
            }
            if (restored_y >= 0) {
                vbar->setValue(std::clamp(restored_y, 0, max_y));
            }
            smooth_pos_y_ = smooth_target_y_ = static_cast<double>(vbar->value());
        }
    }
}

void MuPdfView::invalidate_renders() {
    if (cancel_token_) {
        cancel_token_->store(true, std::memory_order_relaxed);
    }
    cancel_token_ = std::make_shared<std::atomic<bool>>(false);
    visible_range_ = std::make_shared<std::atomic<uint64_t>>(pack_visible_range(0, -1));
    ++render_epoch_;
    in_flight_pages_.clear();
    page_cache_.clear();
    cache_bytes_ = 0;
}

std::pair<int, int> MuPdfView::visible_page_range() const {
    if (layout_.empty() || viewport() == nullptr) {
        return {0, -1};
    }
    const double sy = verticalScrollBar() ? static_cast<double>(verticalScrollBar()->value()) : 0.0;
    const double vp_h = static_cast<double>(viewport()->height());
    const double vp_top = sy;
    const double vp_bot = sy + vp_h;

    auto it = std::lower_bound(
        layout_.begin(), layout_.end(), vp_top,
        [](const PageGeometry& g, double top) { return g.doc_rect.bottom() < top; });
    if (it == layout_.end()) {
        return {0, -1};
    }
    const int first = static_cast<int>(std::distance(layout_.begin(), it));
    int last = first;
    while (last + 1 < static_cast<int>(layout_.size()) &&
           layout_[static_cast<std::size_t>(last + 1)].doc_rect.top() <= vp_bot) {
        ++last;
    }
    return {first, last};
}

QSize MuPdfView::target_render_size(const PageGeometry& geom, qreal dpr) const {
    int pw = std::max(1, static_cast<int>(std::lround(geom.pt_size.width() * geom.scale_x * dpr)));
    int ph = std::max(1, static_cast<int>(std::lround(geom.pt_size.height() * geom.scale_y * dpr)));
    const int max_side = std::max(pw, ph);
    if (max_side > kMaxRenderDimPx) {
        const double s = static_cast<double>(kMaxRenderDimPx) / static_cast<double>(max_side);
        pw = std::max(1, static_cast<int>(std::lround(pw * s)));
        ph = std::max(1, static_cast<int>(std::lround(ph * s)));
    }
    return QSize(pw, ph);
}

QSize MuPdfView::target_render_size_for_page(int page, qreal dpr) const {
    if (!column_mode_) {
        for (const PageGeometry& g : layout_) {
            if (g.page == page) {
                return target_render_size(g, dpr);
            }
        }
        return QSize(1, 1);
    }
    int max_pw = 1;
    int max_ph = 1;
    bool found = false;
    for (const PageGeometry& g : layout_) {
        if (g.page != page) {
            continue;
        }
        found = true;
        const QSize s = target_render_size(g, dpr);
        max_pw = std::max(max_pw, s.width());
        max_ph = std::max(max_ph, s.height());
    }
    return found ? QSize(max_pw, max_ph) : QSize(1, 1);
}

void MuPdfView::schedule_renders(int first_vis, int last_vis) {
    if (!doc_ || layout_.empty() || last_vis < first_vis) {
        return;
    }
    const int first_page = layout_[static_cast<std::size_t>(first_vis)].page;
    const int last_page = layout_[static_cast<std::size_t>(last_vis)].page;
    if (visible_range_) {
        visible_range_->store(pack_visible_range(first_page, last_page), std::memory_order_relaxed);
    }
    if (column_mode_) {
        schedule_segment_probes(first_page, last_page);
    }
    const qreal dpr = std::max<qreal>(1.0, devicePixelRatioF());
    const int max_page = doc_->page_count() - 1;

    for (int p = first_page; p <= last_page; ++p) {
        const QSize phys = target_render_size_for_page(p, dpr);
        enqueue_render(p, phys, dpr, 1);
    }
    for (int offset = 1; offset <= kPrefetchPages; ++offset) {
        const int after = last_page + offset;
        if (after <= max_page) {
            const QSize phys = target_render_size_for_page(after, dpr);
            enqueue_render(after, phys, dpr, 0);
        }
        const int before = first_page - offset;
        if (before >= 0) {
            const QSize phys = target_render_size_for_page(before, dpr);
            enqueue_render(before, phys, dpr, 0);
        }
    }
}

void MuPdfView::schedule_segment_probes(int first_page, int last_page) {
    if (!doc_ || !column_mode_) {
        return;
    }
    const int max_page = doc_->page_count() - 1;
    const int lo = std::clamp(first_page - kPrefetchPages, 0, max_page);
    const int hi = std::clamp(last_page + kPrefetchPages, 0, max_page);
    for (int p = lo; p <= hi; ++p) {
        if (segments_by_page_.contains(p) || segment_probes_in_flight_.contains(p)) {
            continue;
        }
        segment_probes_in_flight_.insert(p);
        const uint64_t captured_epoch = doc_epoch_;
        auto* task = new PageSegmentProbeTask(
            QPointer<MuPdfView>(this), doc_, cancel_token_, captured_epoch, p,
            [this](uint64_t epoch, int page, std::vector<ReadingSegment> segments) {
                on_page_segments_probed(epoch, page, std::move(segments));
            });
        mupdf_render_pool()->start(task, 2);
    }
}

void MuPdfView::on_page_segments_probed(uint64_t doc_epoch,
                                        int page,
                                        std::vector<ReadingSegment> segments) {
    if (doc_epoch != doc_epoch_) {
        return;
    }
    segment_probes_in_flight_.erase(page);
    segments_by_page_.insert_or_assign(page, std::move(segments));
    if (column_mode_) {
        // Only invalidate if this page actually split into multiple segments or cropped.
        const auto& stored = segments_by_page_[page];
        const bool is_nontrivial =
            stored.size() > 1 ||
            (!stored.empty() &&
             (stored[0].left_frac > 0.01 || stored[0].right_frac < 0.99 ||
              stored[0].top_frac > 0.01 || stored[0].bottom_frac < 0.99));
        if (is_nontrivial) {
            invalidate_renders();
            ScopedFlag guard(programmatic_scroll_);
            rebuild_layout();
            if (page == current_page_ && pending_column_snap_) {
                active_column_page_ = page;
                active_column_index_ = best_column_index_for_viewport(page);
                pending_column_snap_ = false;
                snap_horizontal_to_active_column();
            } else if (page == current_page_) {
                snap_horizontal_to_active_column();
            }
            if (viewport() != nullptr) {
                viewport()->update();
            }
        } else if (page == current_page_) {
            pending_column_snap_ = false;
        }
    }
}

void MuPdfView::enqueue_render(int page, const QSize& phys_size, qreal dpr, int priority) {
    if (!doc_ || page < 0 || page >= doc_->page_count()) {
        return;
    }
    if (const auto it = page_cache_.find(page); it != page_cache_.end()) {
        if (it->second.phys_size == phys_size && it->second.mode == color_mode_) {
            it->second.last_used = ++cache_tick_;
            return;
        }
    }
    if (in_flight_pages_.contains(page)) {
        return;
    }
    in_flight_pages_.insert(page);

    const uint64_t captured_doc_epoch = doc_epoch_;
    auto* task = new PageRenderTask(
        QPointer<MuPdfView>(this), doc_, cancel_token_, visible_range_, render_epoch_, page,
        phys_size, dpr, color_mode_,
        [this, captured_doc_epoch](uint64_t epoch, int p, QSize sz, qreal r_dpr, PdfColorMode mode,
                                   QImage img) {
            on_page_rendered(captured_doc_epoch, epoch, p, sz, r_dpr, mode, img);
        });
    mupdf_render_pool()->start(task, priority);
}

void MuPdfView::on_page_rendered(uint64_t doc_epoch,
                                 uint64_t epoch,
                                 int page,
                                 const QSize& phys_size,
                                 qreal dpr,
                                 PdfColorMode mode,
                                 const QImage& image) {
    if (doc_epoch != doc_epoch_) {
        return;
    }
    if (image.isNull()) {
        if (epoch == render_epoch_) {
            in_flight_pages_.erase(page);
            const auto [fv, lv] = visible_page_range();
            if (page >= fv && page <= lv && viewport() != nullptr) {
                viewport()->update();
            }
        }
        return;
    }

    QPixmap pix = QPixmap::fromImage(image);
    pix.setDevicePixelRatio(dpr);

    auto store_fallback = [this](int pg, const QPixmap& pm) {
        if (!fallback_cache_.contains(pg) && fallback_cache_.size() >= kMaxFallbackCachePages) {
            // Evict the page furthest from current_page_.
            int furthest = -1;
            int max_dist = -1;
            for (const auto& [cached_pg, _] : fallback_cache_) {
                const int d = std::abs(cached_pg - current_page_);
                if (d > max_dist) {
                    max_dist = d;
                    furthest = cached_pg;
                }
            }
            if (furthest >= 0) {
                fallback_cache_.erase(furthest);
            }
        }
        fallback_cache_[pg] = pm;
    };

    if (epoch != render_epoch_ || mode != color_mode_) {
        if (mode == color_mode_ && !fallback_cache_.contains(page)) {
            store_fallback(page, pix);
        }
        return;
    }

    in_flight_pages_.erase(page);
    store_fallback(page, pix);

    const std::size_t bytes = static_cast<std::size_t>(image.sizeInBytes());
    if (const auto old = page_cache_.find(page); old != page_cache_.end()) {
        cache_bytes_ -= std::min(cache_bytes_, old->second.bytes);
    }
    page_cache_[page] = CacheEntry{std::move(pix), phys_size, mode, bytes, ++cache_tick_};
    cache_bytes_ += bytes;

    const auto [first_vis, last_vis] = visible_page_range();
    evict_cache_if_needed(first_vis, last_vis);

    if (viewport() != nullptr && page >= 0 && doc_ && page < doc_->page_count()) {
        const double sx = horizontalScrollBar() ? static_cast<double>(horizontalScrollBar()->value()) : 0.0;
        const double sy = verticalScrollBar() ? static_cast<double>(verticalScrollBar()->value()) : 0.0;
        for (const PageGeometry& g : layout_) {
            if (g.page == page) {
                const QRectF vp_rect = g.doc_rect.translated(-sx, -sy);
                viewport()->update(vp_rect.toAlignedRect().adjusted(-4, -4, 4, 4));
            }
        }
    }
}

void MuPdfView::evict_cache_if_needed(int first_vis, int last_vis) {
    while (cache_bytes_ > kMaxCacheBytes && !page_cache_.empty()) {
        int victim = -1;
        uint64_t oldest_tick = UINT64_MAX;
        for (const auto& [pg, entry] : page_cache_) {
            const bool keep_warm = (pg >= first_vis - kPrefetchPages && pg <= last_vis + kPrefetchPages);
            if (keep_warm) {
                continue;
            }
            if (entry.last_used < oldest_tick) {
                oldest_tick = entry.last_used;
                victim = pg;
            }
        }
        if (victim < 0) {
            break;
        }
        cache_bytes_ -= std::min(cache_bytes_, page_cache_[victim].bytes);
        page_cache_.erase(victim);
    }
}

void MuPdfView::update_current_page() {
    if (layout_.empty() || viewport() == nullptr) {
        return;
    }
    const double sy = verticalScrollBar() ? static_cast<double>(verticalScrollBar()->value()) : 0.0;
    const double probe_y = sy + static_cast<double>(viewport()->height()) * 0.35;

    auto it = std::lower_bound(
        layout_.begin(), layout_.end(), probe_y,
        [](const PageGeometry& g, double y) { return g.doc_rect.bottom() < y; });
    int next_page = current_page_;
    if (it != layout_.end()) {
        next_page = it->page;
    } else {
        next_page = layout_.back().page;
    }
    if (next_page != current_page_) {
        const int prev_page = current_page_;
        current_page_ = next_page;
        if (column_mode_ && !programmatic_scroll_ && !rebuilding_layout_) {
            const bool vbar_dragging =
                (verticalScrollBar() != nullptr && verticalScrollBar()->isSliderDown());
            const bool hbar_dragging =
                (horizontalScrollBar() != nullptr && horizontalScrollBar()->isSliderDown());
            active_column_page_ = next_page;
            if (next_page > prev_page) {
                active_column_index_ = 0;
            } else {
                const auto it_seg = segments_by_page_.find(next_page);
                active_column_index_ =
                    (it_seg != segments_by_page_.end() && !it_seg->second.empty())
                        ? static_cast<int>(it_seg->second.size()) - 1
                        : 0;
            }
            // Don't hijack scrolling while the user is dragging a scrollbar thumb.
            column_pan_active_ = false;
            if (!vbar_dragging && !hbar_dragging) {
                pan_horizontal_to_active_column();
            }
        }
        emit current_page_changed(current_page_);
    }
}

MuPdfView::ScrollTransition MuPdfView::compute_scroll_transition(
    const std::vector<std::pair<double, double>>& page_y_spans,
    double viewport_mid_y) {
    ScrollTransition out;
    if (page_y_spans.empty()) {
        return out;
    }
    out.valid = true;
    const int n = static_cast<int>(page_y_spans.size());
    if (n == 1) {
        out.page_a = 0;
        out.page_b = 0;
        out.linear_t = 0.0;
        return out;
    }

    auto mid_y = [&](int idx) -> double {
        const auto& span = page_y_spans[static_cast<std::size_t>(idx)];
        return 0.5 * (span.first + span.second);
    };

    if (viewport_mid_y <= mid_y(0)) {
        out.page_a = 0;
        out.page_b = 0;
        out.linear_t = 0.0;
        return out;
    }
    if (viewport_mid_y >= mid_y(n - 1)) {
        out.page_a = n - 1;
        out.page_b = n - 1;
        out.linear_t = 0.0;
        return out;
    }

    int lo = 0;
    int hi = n - 1;
    while (lo + 1 < hi) {
        const int mid = lo + (hi - lo) / 2;
        if (mid_y(mid) <= viewport_mid_y) {
            lo = mid;
        } else {
            hi = mid;
        }
    }

    const double y0 = mid_y(lo);
    const double y1 = mid_y(lo + 1);
    const double denom = std::max(1.0, y1 - y0);
    out.page_a = lo;
    out.page_b = lo + 1;
    out.linear_t = std::clamp((viewport_mid_y - y0) / denom, 0.0, 1.0);
    return out;
}

MuPdfView::ScrollTransition MuPdfView::vertical_scroll_transition() const {
    if (layout_.empty() || viewport() == nullptr) {
        return {};
    }
    std::vector<std::pair<double, double>> spans;
    spans.reserve(layout_.size());
    for (const PageGeometry& g : layout_) {
        spans.emplace_back(g.doc_rect.top(), g.doc_rect.bottom());
    }
    const double sy = verticalScrollBar() ? static_cast<double>(verticalScrollBar()->value()) : 0.0;
    const double vp_mid = sy + 0.5 * static_cast<double>(viewport()->height());
    return compute_scroll_transition(spans, vp_mid);
}

void MuPdfView::clear_content_centering() {
    smooth_target_shift_x_ = 0.0;
    if (std::abs(content_shift_x_) <= 1e-4) {
        content_shift_x_ = 0.0;
        return;
    }
    content_shift_x_ = 0.0;
    for (PageGeometry& g : layout_) {
        g.doc_rect.moveLeft(g.base_x);
    }
    if (viewport() != nullptr) {
        viewport()->update();
    }
}

void MuPdfView::apply_content_center(double content_center_frac,
                                     int page_a,
                                     int page_b,
                                     double weight) {
    if (layout_.empty() || viewport() == nullptr) {
        return;
    }
    const int max_idx = static_cast<int>(layout_.size()) - 1;
    const int idx_a = std::clamp(page_a, 0, max_idx);
    const int idx_b = std::clamp(page_b, 0, max_idx);
    const double w = std::clamp(weight, 0.0, 1.0);

    const PageGeometry& ga = layout_[static_cast<std::size_t>(idx_a)];
    const PageGeometry& gb = layout_[static_cast<std::size_t>(idx_b)];
    const double page_base_x = ga.base_x + (gb.base_x - ga.base_x) * w;
    const double page_width = ga.doc_rect.width() + (gb.doc_rect.width() - ga.doc_rect.width()) * w;

    const double clamped_center = std::clamp(content_center_frac, 0.0, 1.0);
    const double target_base_x = page_base_x + clamped_center * page_width;
    const double vp_w = static_cast<double>(viewport()->width());

    auto* hbar = horizontalScrollBar();
    const bool scrollable = (hbar != nullptr && hbar->maximum() > hbar->minimum());
    if (scrollable) {
        smooth_target_shift_x_ = 0.0;
        if (std::abs(content_shift_x_) > 1e-4) {
            content_shift_x_ = 0.0;
            for (PageGeometry& g : layout_) {
                g.doc_rect.moveLeft(g.base_x);
            }
            viewport()->update();
        }
        const int min_v = hbar->minimum();
        const int max_v = hbar->maximum();
        const int desired = std::clamp(
            static_cast<int>(std::lround(target_base_x - 0.5 * vp_w)), min_v, max_v);
        if (hbar->value() != desired) {
            ScopedFlag content_guard(applying_content_frame_);
            hbar->setValue(desired);
        }
        smooth_pos_x_ = smooth_target_x_ = static_cast<double>(hbar->value());
        return;
    }

    const double raw_shift = 0.5 * vp_w - target_base_x;
    const double new_shift = std::clamp(raw_shift, -0.45 * page_width, 0.45 * page_width);
    if (std::abs(new_shift - content_shift_x_) > 0.25) {
        content_shift_x_ = new_shift;
        smooth_target_shift_x_ = content_shift_x_;
        for (PageGeometry& g : layout_) {
            g.doc_rect.moveLeft(g.base_x + content_shift_x_);
        }
        viewport()->update();
    } else {
        smooth_target_shift_x_ = content_shift_x_;
    }
}

void MuPdfView::stop_smooth_scroll() {
    if (smooth_scroll_timer_ != nullptr && smooth_scroll_timer_->isActive()) {
        smooth_scroll_timer_->stop();
    }
    column_pan_active_ = false;
    smooth_target_shift_x_ = content_shift_x_;
    if (auto* hbar = horizontalScrollBar()) {
        smooth_pos_x_ = smooth_target_x_ = static_cast<double>(hbar->value());
    }
    if (auto* vbar = verticalScrollBar()) {
        smooth_pos_y_ = smooth_target_y_ = static_cast<double>(vbar->value());
    }
}

void MuPdfView::on_smooth_scroll_tick() {
    const double dt = std::clamp(static_cast<double>(smooth_clock_.restart()) / 1000.0, 0.001, 0.05);
    const double rate = column_pan_active_ ? 12.0 : kSmoothScrollRate;
    const double alpha = 1.0 - std::exp(-dt * rate);

    const double dx_rem = smooth_target_x_ - smooth_pos_x_;
    const double dy_rem = smooth_target_y_ - smooth_pos_y_;
    const double ds_rem = smooth_target_shift_x_ - content_shift_x_;
    const bool done_x = std::abs(dx_rem) < 0.5;
    const bool done_y = std::abs(dy_rem) < 0.5;
    const bool done_s = std::abs(ds_rem) < 0.25;

    smooth_pos_x_ = done_x ? smooth_target_x_ : (smooth_pos_x_ + dx_rem * alpha);
    smooth_pos_y_ = done_y ? smooth_target_y_ : (smooth_pos_y_ + dy_rem * alpha);

    applying_smooth_scroll_ = true;
    if (!done_s) {
        content_shift_x_ = content_shift_x_ + ds_rem * alpha;
        for (PageGeometry& pg : layout_) {
            pg.doc_rect.moveLeft(pg.base_x + content_shift_x_);
        }
        if (viewport() != nullptr) {
            viewport()->update();
        }
    } else if (std::abs(ds_rem) > 0.01) {
        content_shift_x_ = smooth_target_shift_x_;
        for (PageGeometry& pg : layout_) {
            pg.doc_rect.moveLeft(pg.base_x + content_shift_x_);
        }
    }
    if (auto* hbar = horizontalScrollBar()) {
        hbar->setValue(static_cast<int>(std::lround(smooth_pos_x_)));
    }
    if (auto* vbar = verticalScrollBar()) {
        vbar->setValue(static_cast<int>(std::lround(smooth_pos_y_)));
    }
    applying_smooth_scroll_ = false;

    if (done_x && done_y && done_s) {
        column_pan_active_ = false;
        if (smooth_scroll_timer_ != nullptr) {
            smooth_scroll_timer_->stop();
        }
    }
}

bool MuPdfView::hit_test(const QPointF& vp_pos, bool clamp_to_nearest, PageHit& out) const {
    if (layout_.empty()) {
        return false;
    }
    const double sx = horizontalScrollBar() ? static_cast<double>(horizontalScrollBar()->value()) : 0.0;
    const double sy = verticalScrollBar() ? static_cast<double>(verticalScrollBar()->value()) : 0.0;
    const QPointF doc_pos(vp_pos.x() + sx, vp_pos.y() + sy);

    auto it = std::lower_bound(
        layout_.begin(), layout_.end(), doc_pos.y(),
        [](const PageGeometry& g, double y) { return g.doc_rect.bottom() < y; });

    const PageGeometry* chosen = nullptr;
    if (it != layout_.end() && it->doc_rect.contains(doc_pos)) {
        chosen = &(*it);
    } else if (clamp_to_nearest) {
        if (it == layout_.end()) {
            chosen = &layout_.back();
        } else if (it == layout_.begin()) {
            chosen = &layout_.front();
        } else {
            const auto prev = std::prev(it);
            const double d_prev = std::abs(doc_pos.y() - prev->doc_rect.bottom());
            const double d_cur = std::abs(it->doc_rect.top() - doc_pos.y());
            chosen = (d_prev <= d_cur) ? &(*prev) : &(*it);
        }
    }

    if (chosen == nullptr || chosen->scale_x <= 0.0 || chosen->scale_y <= 0.0) {
        return false;
    }

    const double clamped_x = std::clamp(doc_pos.x(), chosen->doc_rect.left(), chosen->doc_rect.right());
    const double clamped_y = std::clamp(doc_pos.y(), chosen->doc_rect.top(), chosen->doc_rect.bottom());
    out.page = chosen->page;
    out.page_pt =
        QPointF(chosen->crop_pt.left() + (clamped_x - chosen->doc_rect.left()) / chosen->scale_x,
                chosen->crop_pt.top() + (clamped_y - chosen->doc_rect.top()) / chosen->scale_y);
    return true;
}

std::optional<PdfPageLink> MuPdfView::link_at(const PageHit& hit) const {
    if (!doc_) {
        return std::nullopt;
    }
    const std::vector<PdfPageLink> links = doc_->page_links(hit.page);
    for (const PdfPageLink& link : links) {
        if (link.rect_pt.contains(hit.page_pt)) {
            return link;
        }
    }
    return std::nullopt;
}

void MuPdfView::update_drag_selection(const PageHit& cur) {
    if (!doc_ || anchor_page_ < 0) {
        return;
    }
    selections_.clear();
    if (cur.page == anchor_page_) {
        PdfTextSelection s = doc_->select_range(cur.page, anchor_pt_, cur.page_pt);
        if (!s.text.isEmpty() || !s.quads_pt.empty()) {
            selections_.push_back(PageSelection{cur.page, std::move(s)});
        }
    } else {
        int start_page = anchor_page_;
        QPointF start_pt = anchor_pt_;
        int end_page = cur.page;
        QPointF end_pt = cur.page_pt;
        if (end_page < start_page) {
            std::swap(start_page, end_page);
            std::swap(start_pt, end_pt);
        }
        for (int p = start_page; p <= end_page; ++p) {
            const QSizeF pt_sz = doc_->page_point_size(p);
            if (p == start_page) {
                PdfTextSelection s =
                    doc_->select_range(p, start_pt, QPointF(pt_sz.width(), pt_sz.height()));
                if (!s.text.isEmpty() || !s.quads_pt.empty()) {
                    selections_.push_back(PageSelection{p, std::move(s)});
                }
            } else if (p == end_page) {
                PdfTextSelection s = doc_->select_range(p, QPointF(0.0, 0.0), end_pt);
                if (!s.text.isEmpty() || !s.quads_pt.empty()) {
                    selections_.push_back(PageSelection{p, std::move(s)});
                }
            } else {
                PdfTextSelection s = doc_->select_all_text(p);
                if (!s.text.isEmpty() || !s.quads_pt.empty()) {
                    selections_.push_back(PageSelection{p, std::move(s)});
                }
            }
        }
    }

    if (viewport() != nullptr) {
        viewport()->update();
    }
}

void MuPdfView::paintEvent(QPaintEvent* event) {
    if (viewport() == nullptr) {
        return;
    }
    QPainter painter(viewport());
    const ThemeTokens& tokens = ThemeManager::instance().tokens();

    QColor bg = tokens.bg_well;
    if (!bg.isValid()) {
        bg = palette().color(QPalette::Window);
    }
    if (color_mode_ == PdfColorMode::Dark || color_mode_ == PdfColorMode::DarkSepia ||
        color_mode_ == PdfColorMode::DuotoneDark) {
        bg = bg.darker(150);
    }
    const QRect update_rect = event ? event->rect() : viewport()->rect();
    painter.fillRect(update_rect, bg);

    if (layout_.empty()) {
        return;
    }

    const auto [first_vis, last_vis] = visible_page_range();
    if (last_vis < first_vis) {
        return;
    }

    schedule_renders(first_vis, last_vis);

    const double sx = horizontalScrollBar() ? static_cast<double>(horizontalScrollBar()->value()) : 0.0;
    const double sy = verticalScrollBar() ? static_cast<double>(verticalScrollBar()->value()) : 0.0;
    const qreal dpr = std::max<qreal>(1.0, devicePixelRatioF());

    QColor placeholder_fill(Qt::white);
    if (color_mode_ == PdfColorMode::Sepia) {
        placeholder_fill = QColor(250, 237, 209);
    } else if (color_mode_ == PdfColorMode::Dark) {
        placeholder_fill = QColor(24, 24, 24);
    } else if (color_mode_ == PdfColorMode::DarkSepia) {
        placeholder_fill = QColor(30, 26, 20);
    } else if (color_mode_ == PdfColorMode::DuotoneLight) {
        placeholder_fill = QColor(245, 232, 204);
    } else if (color_mode_ == PdfColorMode::DuotoneDark) {
        placeholder_fill = QColor(36, 28, 22);
    }

    QColor border_col = tokens.border_subtle.isValid() ? tokens.border_subtle : QColor(0, 0, 0, 40);
    QColor shadow_col(0, 0, 0, tokens.is_dark ? 70 : 28);

    QColor sel_fill = tokens.accent.isValid() ? tokens.accent : palette().color(QPalette::Highlight);
    sel_fill.setAlpha(90);

    QColor hit_fill(255, 193, 7, 95);
    QColor active_hit_fill(255, 120, 0, 135);
    QColor active_hit_border(230, 81, 0, 220);

    for (int seg_idx = first_vis; seg_idx <= last_vis; ++seg_idx) {
        const PageGeometry& geom = layout_[static_cast<std::size_t>(seg_idx)];
        const int p = geom.page;
        const QRectF vp_rect = geom.doc_rect.translated(-sx, -sy);

        const bool is_cropped =
            column_mode_ &&
            (geom.crop_pt.left() > 0.5 || geom.crop_pt.top() > 0.5 ||
             geom.crop_pt.width() + 0.5 < geom.pt_size.width() ||
             geom.crop_pt.height() + 0.5 < geom.pt_size.height());
        const bool show_full_horiz = is_cropped && column_context_visible_ &&
                                     geom.pt_size.width() > 1.0 && geom.pt_size.height() > 1.0;

        // When column context is enabled (Center + Columns), reveal the full page width
        // horizontally while keeping the active column centered at vp_rect.
        const QRectF draw_rect =
            show_full_horiz
                ? QRectF(vp_rect.left() - geom.crop_pt.left() * geom.scale_x,
                         vp_rect.top(),
                         geom.pt_size.width() * geom.scale_x,
                         vp_rect.height())
                : vp_rect;

        if (!draw_rect.intersects(QRectF(update_rect))) {
            continue;
        }

        const QRect page_px_rect = draw_rect.toAlignedRect();
        painter.fillRect(page_px_rect.translated(2, 3), shadow_col);

        auto draw_pm = [&](const QPixmap& pm, bool smooth) {
            if (smooth) {
                painter.save();
                painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
            }
            if (is_cropped && geom.pt_size.width() > 1.0 && geom.pt_size.height() > 1.0) {
                const QSize pm_px = pm.size();
                const double src_sx = static_cast<double>(pm_px.width()) / geom.pt_size.width();
                const double src_sy = static_cast<double>(pm_px.height()) / geom.pt_size.height();
                const QRectF src_rect =
                    show_full_horiz
                        ? QRectF(0.0,
                                 geom.crop_pt.top() * src_sy,
                                 static_cast<double>(pm_px.width()),
                                 geom.crop_pt.height() * src_sy)
                        : QRectF(geom.crop_pt.left() * src_sx,
                                 geom.crop_pt.top() * src_sy,
                                 geom.crop_pt.width() * src_sx,
                                 geom.crop_pt.height() * src_sy);
                painter.drawPixmap(QRectF(page_px_rect), pm, src_rect);
            } else {
                painter.drawPixmap(page_px_rect, pm);
            }
            if (smooth) {
                painter.restore();
            }
        };

        const QSize target_phys = target_render_size_for_page(p, dpr);
        const auto cache_it = page_cache_.find(p);
        if (cache_it != page_cache_.end() && cache_it->second.phys_size == target_phys &&
            cache_it->second.mode == color_mode_) {
            cache_it->second.last_used = ++cache_tick_;
            draw_pm(cache_it->second.pixmap, false);
        } else if (const auto fb_it = fallback_cache_.find(p); fb_it != fallback_cache_.end()) {
            draw_pm(fb_it->second, true);
        } else {
            painter.fillRect(page_px_rect, placeholder_fill);
        }

        painter.setPen(border_col);
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(page_px_rect);

        if (const auto hit_it = search_hits_by_page_.find(p);
            hit_it != search_hits_by_page_.end()) {
            painter.save();
            painter.setRenderHint(QPainter::Antialiasing, true);
            if (is_cropped) {
                painter.setClipRect(draw_rect);
            }
            for (std::size_t hit_idx : hit_it->second) {
                const bool is_active = (static_cast<int>(hit_idx) == current_search_hit_);
                painter.setPen(is_active ? QPen(active_hit_border, 1.5) : Qt::NoPen);
                painter.setBrush(is_active ? active_hit_fill : hit_fill);
                for (const QPolygonF& poly : search_hits_[hit_idx].quads_pt) {
                    QPolygonF mapped;
                    mapped.reserve(poly.size());
                    for (const QPointF& pt : poly) {
                        mapped.append(QPointF(
                            vp_rect.left() + (pt.x() - geom.crop_pt.left()) * geom.scale_x,
                            vp_rect.top() + (pt.y() - geom.crop_pt.top()) * geom.scale_y));
                    }
                    painter.drawPolygon(mapped);
                }
            }
            painter.restore();
        }

        for (const PageSelection& entry : selections_) {
            if (entry.page != p) {
                continue;
            }
            painter.save();
            painter.setRenderHint(QPainter::Antialiasing, true);
            if (is_cropped) {
                painter.setClipRect(draw_rect);
            }
            painter.setPen(Qt::NoPen);
            painter.setBrush(sel_fill);
            for (const QPolygonF& poly : entry.sel.quads_pt) {
                QPolygonF mapped;
                mapped.reserve(poly.size());
                for (const QPointF& pt : poly) {
                    mapped.append(QPointF(
                        vp_rect.left() + (pt.x() - geom.crop_pt.left()) * geom.scale_x,
                        vp_rect.top() + (pt.y() - geom.crop_pt.top()) * geom.scale_y));
                }
                painter.drawPolygon(mapped);
            }
            painter.restore();
        }
    }
}

void MuPdfView::resizeEvent(QResizeEvent* event) {
    QAbstractScrollArea::resizeEvent(event);
    if (rebuilding_layout_) {
        return;
    }
    rebuild_layout();
    update_current_page();
    if (viewport() != nullptr) {
        viewport()->update();
    }
}

void MuPdfView::scrollContentsBy(int dx, int dy) {
    hide_link_preview();
    QAbstractScrollArea::scrollContentsBy(dx, dy);
    if (rebuilding_layout_) {
        return;
    }
    if (!programmatic_scroll_) {
        last_jump_page_ = -1;
        last_jump_pt_ = QPointF{};
        pending_restore_anchor_.reset();
    }
    if (!applying_smooth_scroll_ &&
        (smooth_scroll_timer_ == nullptr || !smooth_scroll_timer_->isActive())) {
        if (auto* hbar = horizontalScrollBar()) {
            smooth_pos_x_ = smooth_target_x_ = static_cast<double>(hbar->value());
        }
        if (auto* vbar = verticalScrollBar()) {
            smooth_pos_y_ = smooth_target_y_ = static_cast<double>(vbar->value());
        }
    }
    update_current_page();
    if (dy != 0 && !applying_content_frame_ &&
        !(programmatic_scroll_ && last_jump_pt_.x() > 1.0)) {
        emit vertical_scroll_changed();
    }
    if ((dx != 0 || dy != 0) && !programmatic_scroll_ && !applying_content_frame_) {
        emit scroll_position_changed();
    }
    if (viewport() != nullptr) {
        viewport()->update();
    }
}

bool MuPdfView::eventFilter(QObject* watched, QEvent* event) {
    if (event != nullptr) {
        switch (event->type()) {
            case QEvent::KeyPress: {
                auto* key = static_cast<QKeyEvent*>(event);
                if (key->key() == Qt::Key_Shift) {
                    shift_held_ = true;
                }
                break;
            }
            case QEvent::KeyRelease: {
                auto* key = static_cast<QKeyEvent*>(event);
                if (key->key() == Qt::Key_Shift && !key->isAutoRepeat()) {
                    shift_held_ = false;
                }
                break;
            }
            case QEvent::ApplicationStateChange:
                if (QGuiApplication::applicationState() != Qt::ApplicationActive) {
                    shift_held_ = false;
                }
                break;
            case QEvent::WindowDeactivate:
                if (watched == window()) {
                    shift_held_ = false;
                }
                break;
            default:
                break;
        }
    }
    return QAbstractScrollArea::eventFilter(watched, event);
}

void MuPdfView::wheelEvent(QWheelEvent* event) {
    hide_link_preview();
    if ((event->modifiers() & Qt::ControlModifier) != 0) {
        const int dy = event->angleDelta().y();
        const int py = event->pixelDelta().y();
        double mult = 1.0;
        if (dy != 0) {
            mult = std::pow(1.15, static_cast<double>(dy) / 120.0);
        } else if (py != 0) {
            mult = std::pow(1.15, static_cast<double>(py) / 40.0);
        }
        if (std::abs(mult - 1.0) > 1e-4) {
            mult = std::clamp(mult, 0.75, 1.35);
            emit zoom_by_wheel_requested(mult, event->position());
        }
        event->accept();
        return;
    }

    last_jump_page_ = -1;
    last_jump_pt_ = QPointF{};

    const QPoint px_delta = event->pixelDelta();
    if (!px_delta.isNull()) {
        const bool shift = shift_held_ && (event->modifiers() & Qt::ShiftModifier) != 0;
        const int dx = shift && px_delta.x() == 0 ? px_delta.y() : px_delta.x();
        const int dy = shift && px_delta.x() == 0 ? 0 : px_delta.y();
        if (column_mode_ && dy != 0 && try_advance_column(dy < 0 ? 1 : -1)) {
            event->accept();
            return;
        }
        if (dx != 0) {
            stop_smooth_scroll();
        } else if (auto* vbar = verticalScrollBar()) {
            // Keep any active horizontal column pan running while applying vertical trackpad ticks.
            smooth_pos_y_ = smooth_target_y_ = static_cast<double>(vbar->value());
        }
        if (auto* hbar = horizontalScrollBar(); hbar != nullptr && dx != 0) {
            hbar->setValue(hbar->value() - dx);
            smooth_pos_x_ = smooth_target_x_ = static_cast<double>(hbar->value());
        }
        if (auto* vbar = verticalScrollBar(); vbar != nullptr && dy != 0) {
            vbar->setValue(vbar->value() - dy);
            smooth_pos_y_ = smooth_target_y_ = static_cast<double>(vbar->value());
        }
        event->accept();
        return;
    }

    const QPoint ang = event->angleDelta();
    if (ang.isNull()) {
        QAbstractScrollArea::wheelEvent(event);
        return;
    }

    const bool shift = shift_held_ && (event->modifiers() & Qt::ShiftModifier) != 0;
    const double delta_x =
        shift && ang.x() == 0 ? static_cast<double>(ang.y()) : static_cast<double>(ang.x());
    const double delta_y =
        shift && ang.x() == 0 ? 0.0 : static_cast<double>(ang.y());

    if (column_mode_ && delta_y != 0.0 && try_advance_column(delta_y < 0.0 ? 1 : -1)) {
        event->accept();
        return;
    }

    if (smooth_scroll_timer_ == nullptr || !smooth_scroll_timer_->isActive()) {
        smooth_pos_x_ = smooth_target_x_ =
            horizontalScrollBar() ? static_cast<double>(horizontalScrollBar()->value()) : 0.0;
        smooth_pos_y_ = smooth_target_y_ =
            verticalScrollBar() ? static_cast<double>(verticalScrollBar()->value()) : 0.0;
        smooth_target_shift_x_ = content_shift_x_;
        smooth_clock_.start();
    }

    if (auto* hbar = horizontalScrollBar(); hbar != nullptr && delta_x != 0.0) {
        smooth_target_x_ = std::clamp(
            smooth_target_x_ - (delta_x / 120.0) * kSmoothWheelStepPx,
            static_cast<double>(hbar->minimum()), static_cast<double>(hbar->maximum()));
    }
    if (auto* vbar = verticalScrollBar(); vbar != nullptr && delta_y != 0.0) {
        smooth_target_y_ = std::clamp(
            smooth_target_y_ - (delta_y / 120.0) * kSmoothWheelStepPx,
            static_cast<double>(vbar->minimum()), static_cast<double>(vbar->maximum()));
    }
    if (smooth_scroll_timer_ != nullptr && !smooth_scroll_timer_->isActive()) {
        smooth_scroll_timer_->start();
    }
    event->accept();
}

void MuPdfView::mousePressEvent(QMouseEvent* event) {
    hide_link_preview();
    if (event->button() == Qt::BackButton) {
        navigate_back();
        event->accept();
        return;
    }
    if (event->button() == Qt::MiddleButton) {
        last_jump_page_ = -1;
        last_jump_pt_ = QPointF{};
        stop_smooth_scroll();
        panning_ = true;
        pan_last_pos_ = event->pos();
        if (viewport() != nullptr) {
            viewport()->setCursor(Qt::ClosedHandCursor);
        }
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton) {
        setFocus();
        PageHit hit;
        if (hit_test(event->position(), false, hit)) {
            const int dbl_interval =
                QGuiApplication::styleHints() != nullptr
                    ? QGuiApplication::styleHints()->mouseDoubleClickInterval()
                    : 400;
            const double max_drift =
                std::max(6.0, static_cast<double>(QApplication::startDragDistance()));
            if (doc_ && double_click_timer_.isValid() &&
                double_click_timer_.elapsed() <= dbl_interval &&
                hit.page == double_click_page_ &&
                (event->position() - double_click_pos_vp_).manhattanLength() <= max_drift) {
                double_click_timer_.invalidate();
                double_click_page_ = -1;
                just_triple_clicked_ = true;
                anchor_page_ = -1;
                dragging_ = false;
                PdfTextSelection sentence = doc_->select_sentence_at(hit.page, hit.page_pt);
                selections_.clear();
                if (!sentence.text.isEmpty() && !sentence.quads_pt.empty()) {
                    selections_.push_back(PageSelection{hit.page, std::move(sentence)});
                }
                if (viewport() != nullptr) {
                    viewport()->update();
                }
                event->accept();
                return;
            }
            just_triple_clicked_ = false;
            press_pos_vp_ = event->position();
            clear_selection();
            anchor_page_ = hit.page;
            anchor_pt_ = hit.page_pt;
            dragging_ = false;
        } else {
            just_triple_clicked_ = false;
            clear_selection();
        }
        event->accept();
        return;
    }
    QAbstractScrollArea::mousePressEvent(event);
}

void MuPdfView::mouseMoveEvent(QMouseEvent* event) {
    if (panning_) {
        const QPoint delta = event->pos() - pan_last_pos_;
        pan_last_pos_ = event->pos();
        if (auto* hbar = horizontalScrollBar()) {
            hbar->setValue(hbar->value() - delta.x());
            smooth_pos_x_ = smooth_target_x_ = static_cast<double>(hbar->value());
        }
        if (auto* vbar = verticalScrollBar()) {
            vbar->setValue(vbar->value() - delta.y());
            smooth_pos_y_ = smooth_target_y_ = static_cast<double>(vbar->value());
        }
        event->accept();
        return;
    }

    if ((event->buttons() & Qt::LeftButton) != 0 && anchor_page_ >= 0) {
        if (!dragging_ && (event->position() - press_pos_vp_).manhattanLength() >= 4.0) {
            dragging_ = true;
        }
        if (dragging_) {
            PageHit hit;
            if (hit_test(event->position(), true, hit)) {
                update_drag_selection(hit);
            }
            if (viewport() != nullptr) {
                viewport()->setCursor(Qt::IBeamCursor);
            }
            event->accept();
            return;
        }
    }

    if (viewport() != nullptr) {
        PageHit hit;
        if (hit_test(event->position(), false, hit)) {
            if (const std::optional<PdfPageLink> link = link_at(hit)) {
                viewport()->setCursor(Qt::PointingHandCursor);
                if (!link->external_uri.isEmpty()) {
                    hide_link_preview();
                    QToolTip::showText(event->globalPosition().toPoint(), link->external_uri,
                                       viewport());
                } else if (link->dest_page >= 0) {
                    QToolTip::hideText();
                    schedule_link_preview(hit.page, *link, event->globalPosition().toPoint());
                } else {
                    schedule_hide_link_preview();
                    QToolTip::hideText();
                }
            } else {
                schedule_hide_link_preview();
                viewport()->setCursor(Qt::IBeamCursor);
                QToolTip::hideText();
            }
        } else {
            schedule_hide_link_preview();
            viewport()->unsetCursor();
            QToolTip::hideText();
        }
    }
    event->accept();
}

void MuPdfView::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() == Qt::MiddleButton && panning_) {
        panning_ = false;
        if (viewport() != nullptr) {
            viewport()->unsetCursor();
        }
        event->accept();
        return;
    }

    if (event->button() == Qt::LeftButton) {
        if (just_triple_clicked_) {
            just_triple_clicked_ = false;
            event->accept();
            return;
        }
        const bool was_dragging = dragging_;
        dragging_ = false;
        anchor_page_ = -1;
        if (!was_dragging && (event->position() - press_pos_vp_).manhattanLength() < 4.0) {
            PageHit hit;
            if (hit_test(event->position(), false, hit)) {
                if (const std::optional<PdfPageLink> link = link_at(hit)) {
                    if (!link->external_uri.isEmpty()) {
                        QDesktopServices::openUrl(QUrl(link->external_uri));
                    } else if (link->dest_page >= 0) {
                        jump_to(link->dest_page, link->dest_pt, true);
                    }
                }
            }
        }
        event->accept();
        return;
    }
    QAbstractScrollArea::mouseReleaseEvent(event);
}

void MuPdfView::mouseDoubleClickEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton || !doc_) {
        QAbstractScrollArea::mouseDoubleClickEvent(event);
        return;
    }

    PageHit hit;
    if (!hit_test(event->position(), false, hit)) {
        return;
    }

    PdfTextSelection word = doc_->select_word_at(hit.page, hit.page_pt);
    selections_.clear();
    if (!word.text.isEmpty() && !word.quads_pt.empty()) {
        selections_.push_back(PageSelection{hit.page, std::move(word)});
    }
    double_click_timer_.start();
    double_click_page_ = hit.page;
    double_click_pos_vp_ = event->position();
    if (viewport() != nullptr) {
        viewport()->update();
    }
    event->accept();
}

void MuPdfView::leaveEvent(QEvent* event) {
    schedule_hide_link_preview();
    QToolTip::hideText();
    QAbstractScrollArea::leaveEvent(event);
}

void MuPdfView::keyPressEvent(QKeyEvent* event) {
    if (event->matches(QKeySequence::Copy)) {
        if (has_selection()) {
            copy_selection();
            event->accept();
            return;
        }
    } else if (event->matches(QKeySequence::SelectAll)) {
        select_current_page();
        event->accept();
        return;
    } else if (event->key() == Qt::Key_Escape) {
        hide_link_preview();
        if (has_selection()) {
            clear_selection();
            event->accept();
            return;
        }
    } else if (event->key() == Qt::Key_Left &&
               (event->modifiers() & Qt::AltModifier) != 0) {
        navigate_back();
        event->accept();
        return;
    } else if (event->key() == Qt::Key_Space) {
        if (auto* vbar = verticalScrollBar()) {
            const int dir = (event->modifiers() & Qt::ShiftModifier) ? -1 : 1;
            if (column_mode_ && try_advance_column(dir)) {
                event->accept();
                return;
            }
            last_jump_page_ = -1;
            last_jump_pt_ = QPointF{};
            const int step = std::max(80, vbar->pageStep() - 40);
            stop_smooth_scroll();
            vbar->setValue(vbar->value() + dir * step);
            event->accept();
            return;
        }
    } else if (event->key() == Qt::Key_Home) {
        last_jump_page_ = -1;
        last_jump_pt_ = QPointF{};
        stop_smooth_scroll();
        if (auto* vbar = verticalScrollBar()) {
            vbar->setValue(vbar->minimum());
        }
        event->accept();
        return;
    } else if (event->key() == Qt::Key_End) {
        last_jump_page_ = -1;
        last_jump_pt_ = QPointF{};
        stop_smooth_scroll();
        if (auto* vbar = verticalScrollBar()) {
            vbar->setValue(vbar->maximum());
        }
        event->accept();
        return;
    }
    QAbstractScrollArea::keyPressEvent(event);
}

void MuPdfView::contextMenuEvent(QContextMenuEvent* event) {
    QMenu menu(this);
    QAction* copy_act = nullptr;
    QAction* find_act = nullptr;
    QAction* lib_act = nullptr;
    QAction* clear_act = nullptr;
    QAction* select_page_act = nullptr;
    QAction* back_act = nullptr;

    const QString sel_text = selected_text().simplified();
    if (!sel_text.isEmpty()) {
        copy_act = menu.addAction(QStringLiteral("Copy (Ctrl+C)"));
        find_act = menu.addAction(QStringLiteral("Find Selected Text in PDF"));
        lib_act = menu.addAction(QStringLiteral("Search Selected Text in Library"));
        menu.addSeparator();
        clear_act = menu.addAction(QStringLiteral("Clear Selection"));
    } else {
        select_page_act = menu.addAction(QStringLiteral("Select Page Text (Ctrl+A)"));
    }
    if (!nav_history_.empty()) {
        menu.addSeparator();
        back_act = menu.addAction(QStringLiteral("Back to Previous Location (Alt+Left)"));
    }

    QAction* chosen = menu.exec(event->globalPos());
    if (chosen == nullptr) {
        return;
    }
    if (chosen == copy_act) {
        copy_selection();
    } else if (chosen == find_act) {
        emit find_in_pdf_requested(sel_text.left(120));
    } else if (chosen == lib_act) {
        emit search_in_library_requested(sel_text.left(120));
    } else if (chosen == clear_act) {
        clear_selection();
    } else if (chosen == select_page_act) {
        select_current_page();
    } else if (chosen == back_act) {
        navigate_back();
    }
}

void MuPdfView::schedule_link_preview(int src_page,
                                      const PdfPageLink& link,
                                      const QPoint& global_pos) {
    if (link_hide_timer_ != nullptr && link_hide_timer_->isActive()) {
        link_hide_timer_->stop();
    }
    const bool same_link = has_hovered_link_ && hovered_link_src_page_ == src_page &&
                           hovered_link_.dest_page == link.dest_page &&
                           hovered_link_.rect_pt == link.rect_pt &&
                           hovered_link_.dest_pt == link.dest_pt;
    if (same_link) {
        hovered_link_global_pos_ = global_pos;
        return;
    }

    has_hovered_link_ = true;
    hovered_link_src_page_ = src_page;
    hovered_link_ = link;
    hovered_link_global_pos_ = global_pos;
    ++link_preview_epoch_;

    if (link_hover_timer_ != nullptr) {
        link_hover_timer_->start();
    }
}

void MuPdfView::schedule_hide_link_preview() {
    if (link_hover_timer_ != nullptr && link_hover_timer_->isActive()) {
        link_hover_timer_->stop();
        has_hovered_link_ = false;
        hovered_link_src_page_ = -1;
        ++link_preview_epoch_;
    }
    if (link_preview_popup_ != nullptr && link_preview_popup_->isVisible()) {
        if (link_hide_timer_ != nullptr && !link_hide_timer_->isActive()) {
            link_hide_timer_->start();
        }
    } else {
        hide_link_preview();
    }
}

void MuPdfView::hide_link_preview() {
    if (link_hover_timer_ != nullptr && link_hover_timer_->isActive()) {
        link_hover_timer_->stop();
    }
    if (link_hide_timer_ != nullptr && link_hide_timer_->isActive()) {
        link_hide_timer_->stop();
    }
    has_hovered_link_ = false;
    hovered_link_src_page_ = -1;
    hovered_link_ = PdfPageLink{};
    ++link_preview_epoch_;
    if (link_preview_popup_ != nullptr && link_preview_popup_->isVisible()) {
        link_preview_popup_->hide();
    }
}

void MuPdfView::show_link_preview_now() {
    if (!has_hovered_link_ || !doc_) {
        return;
    }
    const int dest_page = hovered_link_.dest_page;
    if (dest_page < 0 || dest_page >= doc_->page_count()) {
        return;
    }

    const QSizeF pt_sz = doc_->page_point_size(dest_page);
    if (pt_sz.width() <= 0.0 || pt_sz.height() <= 0.0) {
        return;
    }

    const qreal dpr = std::max(1.0, devicePixelRatioF());
    const QScreen* scr = screen() ? screen() : QGuiApplication::primaryScreen();
    const double dpi = scr ? std::max(72.0, scr->logicalDotsPerInch()) : 96.0;
    const double avail_w = scr ? static_cast<double>(scr->availableGeometry().width()) : 1280.0;
    const double target_logical_w = std::clamp(avail_w * 0.82, 880.0, 1320.0);
    const double scale_for_width = target_logical_w / pt_sz.width();
    const double min_readable_scale = 1.75 * (dpi / 72.0);
    const double max_scale = std::max(0.25, std::min(3.0, (avail_w - 32.0) / pt_sz.width()));
    const double min_scale = std::min(1.75, max_scale);
    const double preview_scale =
        std::clamp(std::max(scale_for_width, min_readable_scale), min_scale, max_scale);

    int pw = std::max(1, static_cast<int>(std::lround(pt_sz.width() * preview_scale * dpr)));
    int ph = std::max(1, static_cast<int>(std::lround(pt_sz.height() * preview_scale * dpr)));
    const int max_dim = std::max(pw, ph);
    if (max_dim > kMaxRenderDimPx) {
        const double factor = static_cast<double>(kMaxRenderDimPx) / static_cast<double>(max_dim);
        pw = std::max(1, static_cast<int>(std::lround(pw * factor)));
        ph = std::max(1, static_cast<int>(std::lround(ph * factor)));
    }
    const QSize target_phys(pw, ph);

    for (const PreviewPageCacheEntry& entry : preview_page_cache_) {
        if (entry.page == dest_page && entry.mode == color_mode_ &&
            entry.phys_size == target_phys && !entry.image.isNull()) {
            present_link_preview_image(entry.image, hovered_link_, hovered_link_global_pos_);
            return;
        }
    }

    const uint64_t expected_epoch = link_preview_epoch_;
    auto* task = new PageRenderTask(
        this,
        doc_,
        cancel_token_,
        nullptr,
        expected_epoch,
        dest_page,
        target_phys,
        dpr,
        color_mode_,
        [this, captured_doc_epoch = doc_epoch_](uint64_t epoch,
                                                int page,
                                                QSize phys_size,
                                                qreal /*dpr*/,
                                                PdfColorMode mode,
                                                QImage img) {
            if (captured_doc_epoch != doc_epoch_ || img.isNull() || mode != color_mode_) {
                return;
            }
            if (preview_page_cache_.size() >= kMaxPreviewPageCache) {
                preview_page_cache_.erase(preview_page_cache_.begin());
            }
            preview_page_cache_.push_back(PreviewPageCacheEntry{page, mode, phys_size, img});

            if (epoch != link_preview_epoch_ || !has_hovered_link_ ||
                hovered_link_.dest_page != page) {
                return;
            }
            present_link_preview_image(img, hovered_link_, hovered_link_global_pos_);
        });
    mupdf_render_pool()->start(task, 2);
}

void MuPdfView::present_link_preview_image(const QImage& full_page_img,
                                           const PdfPageLink& link,
                                           const QPoint& global_pos) {
    if (link_preview_popup_ == nullptr || !doc_ || full_page_img.isNull() ||
        link.dest_page < 0 || link.dest_page >= doc_->page_count()) {
        return;
    }

    const QSizeF pt_sz = doc_->page_point_size(link.dest_page);
    if (pt_sz.width() <= 0.0 || pt_sz.height() <= 0.0) {
        return;
    }

    const qreal dpr = std::max(1.0, devicePixelRatioF());
    const double phys_scale_x = static_cast<double>(full_page_img.width()) / pt_sz.width();
    const double phys_scale_y = static_cast<double>(full_page_img.height()) / pt_sz.height();
    const double logical_scale_x = phys_scale_x / dpr;
    const double logical_scale_y = phys_scale_y / dpr;

    const double crop_w_pt = pt_sz.width();
    const double crop_h_pt = std::min(pt_sz.height(), kPreviewMaxHeightPt);

    const double crop_x_pt = 0.0;
    const double crop_y_pt =
        std::clamp(link.dest_pt.y() - 12.0, 0.0, std::max(0.0, pt_sz.height() - crop_h_pt));

    const int src_x =
        std::clamp(static_cast<int>(std::floor(crop_x_pt * phys_scale_x)), 0, full_page_img.width() - 1);
    const int src_y =
        std::clamp(static_cast<int>(std::floor(crop_y_pt * phys_scale_y)), 0, full_page_img.height() - 1);
    const int src_w = std::clamp(static_cast<int>(std::ceil(crop_w_pt * phys_scale_x)),
                                 1,
                                 full_page_img.width() - src_x);
    const int src_h = std::clamp(static_cast<int>(std::ceil(crop_h_pt * phys_scale_y)),
                                 1,
                                 full_page_img.height() - src_y);

    const QImage cropped = full_page_img.copy(src_x, src_y, src_w, src_h);
    QPixmap pm = QPixmap::fromImage(cropped);
    pm.setDevicePixelRatio(dpr);

    QPointF marker_rel(-1.0, -1.0);
    if (link.dest_pt.x() > 0.5 || link.dest_pt.y() > 0.5) {
        marker_rel.setY((link.dest_pt.y() - crop_y_pt) * logical_scale_y);
        if (link.dest_pt.x() > 0.5) {
            marker_rel.setX((link.dest_pt.x() - crop_x_pt) * logical_scale_x);
        }
    }

    link_preview_popup_->show_preview(pm,
                                      link.dest_page,
                                      link.dest_pt,
                                      QPointF(crop_x_pt, crop_y_pt),
                                      logical_scale_x,
                                      logical_scale_y,
                                      marker_rel,
                                      global_pos,
                                      this);
}

}  // namespace mouse
#else
namespace mouse {
}  // namespace mouse
#endif
