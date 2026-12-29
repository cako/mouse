#include "pdf_viewer_tab.hpp"
#include "icons.hpp"
#include "theme.hpp"

#if defined(MOUSE_HAS_MUPDF) || defined(MOUSE_HAS_DJVU)
#include "mupdf_pdf_view.hpp"
#elif defined(MOUSE_HAS_QT_PDF)
#include "selectable_pdf_view.hpp"
#endif

#include <QAbstractItemView>
#include <QAbstractSpinBox>
#include <QAction>
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QFont>
#include <QFontMetrics>
#include <QFrame>
#include <QGraphicsEffect>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMetaObject>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QShowEvent>
#include <QRunnable>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSet>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QStandardItem>
#include <QStandardItemModel>
#include <QStringList>
#include <QThreadPool>
#include <QTimer>
#include <QToolButton>
#include <QTransform>
#include <QTreeView>
#include <QUrl>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

#ifdef MOUSE_HAS_QT_PDF
#include <QPdfBookmarkModel>
#include <QPdfDocument>
#include <QPdfLink>
#include <QPdfPageNavigator>
#include <QPdfSearchModel>
#include <QPdfView>
#elif !defined(MOUSE_HAS_MUPDF) && !defined(MOUSE_HAS_DJVU)
#include <QProcess>
#endif

namespace mouse {

namespace {

[[nodiscard]] QString expand_home_path(const QString& raw_path) {
    if (raw_path.startsWith(QStringLiteral("~/"))) {
        return QDir::homePath() + raw_path.mid(1);
    }
    return raw_path;
}

[[nodiscard]] QString longest_token_for_fallback(const QString& term) {
    const QStringList parts = term.simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (parts.size() <= 1) {
        return {};
    }
    QString best;
    for (const QString& p : parts) {
        QString cleaned;
        for (QChar ch : p) {
            if (ch.isLetterOrNumber() || ch == QLatin1Char('-')) {
                cleaned.append(ch);
            }
        }
        if (cleaned.size() >= 3 && cleaned.size() > best.size()) {
            best = cleaned;
        }
    }
    return best;
}

#ifdef MOUSE_HAS_MUPDF
constexpr int kOutlinePageRole = Qt::UserRole + 1;
constexpr int kOutlineLocRole = Qt::UserRole + 2;
constexpr int kOutlineUriRole = Qt::UserRole + 3;

[[nodiscard]] std::vector<QString> tokenize_context_words(const QString& text) {
    std::vector<QString> tokens;
    QString current;
    for (const QChar ch : text) {
        if (ch.isLetterOrNumber()) {
            current.append(ch.toLower());
        } else if (!current.isEmpty()) {
            if (current.size() >= 2) {
                tokens.push_back(std::move(current));
            }
            current.clear();
        }
    }
    if (current.size() >= 2) {
        tokens.push_back(std::move(current));
    }
    return tokens;
}

void append_outline_items(QStandardItem* parent, const std::vector<PdfOutlineNode>& nodes) {
    for (const PdfOutlineNode& node : nodes) {
        auto* item = new QStandardItem(
            node.title.isEmpty() ? QStringLiteral("(Untitled)") : node.title);
        item->setData(node.page, kOutlinePageRole);
        item->setData(node.location_pt, kOutlineLocRole);
        item->setData(node.uri, kOutlineUriRole);
        append_outline_items(item, node.children);
        parent->appendRow(item);
    }
}

class AsyncDocumentOpenTask final : public QRunnable {
public:
    AsyncDocumentOpenTask(QPointer<PdfViewerTab> owner,
                          QString path,
                          std::shared_ptr<std::atomic<uint64_t>> gen_counter,
                          uint64_t gen,
                          std::function<void(uint64_t, std::shared_ptr<DocumentBackend>, QString)> on_done)
        : owner_(std::move(owner)),
          path_(std::move(path)),
          gen_counter_(std::move(gen_counter)),
          gen_(gen),
          on_done_(std::move(on_done)) {
        setAutoDelete(true);
    }

    void run() override {
        if (!gen_counter_ || gen_counter_->load(std::memory_order_relaxed) != gen_) {
            return;
        }
        QString err;
        std::shared_ptr<DocumentBackend> doc = open_document_backend(path_, &err);
        if (gen_counter_->load(std::memory_order_relaxed) != gen_) {
            return;
        }
        auto* app = QCoreApplication::instance();
        if (app == nullptr) {
            return;
        }
        QPointer<PdfViewerTab> target = owner_;
        auto cb = std::move(on_done_);
        const uint64_t g = gen_;
        // Post via QCoreApplication so `target` is only checked/dereferenced on the GUI thread.
        QMetaObject::invokeMethod(
            app,
            [target, g, doc = std::move(doc), err = std::move(err), cb = std::move(cb)]() mutable {
                if (!target.isNull() && cb) {
                    cb(g, std::move(doc), std::move(err));
                }
            },
            Qt::QueuedConnection);
    }

private:
    QPointer<PdfViewerTab> owner_;
    QString path_;
    std::shared_ptr<std::atomic<uint64_t>> gen_counter_;
    uint64_t gen_ = 0;
    std::function<void(uint64_t, std::shared_ptr<DocumentBackend>, QString)> on_done_;
};

class AsyncPdfSearchTask final : public QRunnable {
public:
    AsyncPdfSearchTask(QPointer<PdfViewerTab> owner,
                       std::shared_ptr<DocumentBackend> doc,
                       std::shared_ptr<std::atomic<uint64_t>> gen_counter,
                       uint64_t gen,
                       QString query,
                       std::function<void(uint64_t, std::vector<PdfSearchHit>)> on_done)
        : owner_(std::move(owner)),
          doc_(std::move(doc)),
          gen_counter_(std::move(gen_counter)),
          gen_(gen),
          query_(std::move(query)),
          on_done_(std::move(on_done)) {
        setAutoDelete(true);
    }

    void run() override {
        if (!doc_ || !gen_counter_ ||
            gen_counter_->load(std::memory_order_relaxed) != gen_) {
            return;
        }
        std::vector<PdfSearchHit> all_hits;
        const int pages = doc_->page_count();
        for (int p = 0; p < pages; ++p) {
            if (gen_counter_->load(std::memory_order_relaxed) != gen_) {
                return;
            }
            std::vector<PdfSearchHit> page_hits = doc_->search_page(p, query_);
            all_hits.insert(all_hits.end(),
                            std::make_move_iterator(page_hits.begin()),
                            std::make_move_iterator(page_hits.end()));
        }
        if (gen_counter_->load(std::memory_order_relaxed) != gen_) {
            return;
        }
        auto* app = QCoreApplication::instance();
        if (app == nullptr) {
            return;
        }
        QPointer<PdfViewerTab> target = owner_;
        auto cb = std::move(on_done_);
        const uint64_t g = gen_;
        // Post via QCoreApplication so `target` is only checked/dereferenced on the GUI thread.
        QMetaObject::invokeMethod(
            app,
            [target, g, hits = std::move(all_hits), cb = std::move(cb)]() mutable {
                if (!target.isNull() && cb) {
                    cb(g, std::move(hits));
                }
            },
            Qt::QueuedConnection);
    }

private:
    QPointer<PdfViewerTab> owner_;
    std::shared_ptr<DocumentBackend> doc_;
    std::shared_ptr<std::atomic<uint64_t>> gen_counter_;
    uint64_t gen_ = 0;
    QString query_;
    std::function<void(uint64_t, std::vector<PdfSearchHit>)> on_done_;
};

class AsyncContentBoundsTask final : public QRunnable {
public:
    AsyncContentBoundsTask(QPointer<PdfViewerTab> owner,
                           std::shared_ptr<DocumentBackend> doc,
                           std::shared_ptr<std::atomic<uint64_t>> gen_counter,
                           uint64_t gen,
                           int zero_page,
                           int page_count,
                           std::function<void(uint64_t, int, PdfViewerTab::ContentBounds)> on_done)
        : owner_(std::move(owner)),
          doc_(std::move(doc)),
          gen_counter_(std::move(gen_counter)),
          gen_(gen),
          zero_page_(zero_page),
          page_count_(page_count),
          on_done_(std::move(on_done)) {
        setAutoDelete(true);
    }

    void run() override {
        if (!doc_ || !gen_counter_ ||
            gen_counter_->load(std::memory_order_relaxed) != gen_) {
            return;
        }
        const PdfViewerTab::ContentBounds bounds = probe_bounds();
        if (gen_counter_->load(std::memory_order_relaxed) != gen_) {
            return;
        }
        auto* app = QCoreApplication::instance();
        if (app == nullptr) {
            return;
        }
        QPointer<PdfViewerTab> target = owner_;
        auto cb = std::move(on_done_);
        const uint64_t g = gen_;
        const int page = zero_page_;
        // Post via QCoreApplication so `target` is only checked/dereferenced on the GUI thread.
        QMetaObject::invokeMethod(
            app,
            [target, g, page, bounds, cb = std::move(cb)]() mutable {
                if (!target.isNull() && cb) {
                    cb(g, page, bounds);
                }
            },
            Qt::QueuedConnection);
    }

private:
    [[nodiscard]] PdfViewerTab::ContentBounds probe_bounds() const {
        if (zero_page_ < 0 || zero_page_ >= page_count_) {
            return {};
        }
        const QSizeF pt = doc_->page_point_size(zero_page_);
        if (!pt.isValid() || pt.width() <= 1.0 || pt.height() <= 1.0) {
            return {};
        }

        // 1. Prefer MuPDF structured text/image boxes (filters rotated stamps and repeated margins).
        //    For sparse figure/diagram pages (< 12 non-rotated text lines with no block images),
        //    fall through to pixel ink projection so vector graphics aren't cropped off.
        const std::vector<PageHorizontalBox> primary_boxes =
            doc_->page_horizontal_boxes(zero_page_);
        if (gen_counter_->load(std::memory_order_relaxed) != gen_) {
            return {};
        }
        if (!primary_boxes.empty()) {
            int body_text_lines = 0;
            bool has_image_box = false;
            for (const PageHorizontalBox& b : primary_boxes) {
                if (b.is_image) {
                    has_image_box = true;
                } else if (!b.is_rotated && !b.text.isEmpty()) {
                    ++body_text_lines;
                }
            }
            const bool likely_vector_figure_page = (body_text_lines < 12 && !has_image_box);
            if (!likely_vector_figure_page) {
                std::vector<std::vector<PageHorizontalBox>> neighbor_boxes;
                const std::array<int, 3> cand_pages{
                    {zero_page_ - 1, zero_page_ + 1, zero_page_ + 2}};
                for (int cand : cand_pages) {
                    if (gen_counter_->load(std::memory_order_relaxed) != gen_) {
                        return {};
                    }
                    if (cand >= 0 && cand < page_count_ && cand != zero_page_) {
                        auto nb = doc_->page_horizontal_boxes(cand);
                        if (!nb.empty()) {
                            neighbor_boxes.push_back(std::move(nb));
                        }
                    }
                }
                const PdfViewerTab::ContentBounds structured =
                    PdfViewerTab::compute_structured_content_bounds(primary_boxes, neighbor_boxes);
                if (structured.valid) {
                    return structured;
                }
            }
        }

        // 2. Fallback to pixel-based ink projection for scanned/image-only pages.
        constexpr int kProbeWidth = 320;
        const int probe_height = std::clamp(
            static_cast<int>(std::lround(kProbeWidth * (pt.height() / pt.width()))), 120, 900);
        const QImage rendered =
            doc_->render_page(zero_page_, QSize(kProbeWidth, probe_height), PdfColorMode::Normal);
        return PdfViewerTab::compute_content_bounds(rendered);
    }

    QPointer<PdfViewerTab> owner_;
    std::shared_ptr<DocumentBackend> doc_;
    std::shared_ptr<std::atomic<uint64_t>> gen_counter_;
    uint64_t gen_ = 0;
    int zero_page_ = 0;
    int page_count_ = 0;
    std::function<void(uint64_t, int, PdfViewerTab::ContentBounds)> on_done_;
};
#endif

}  // namespace

#ifndef MOUSE_HAS_MUPDF
class PdfToneEffect final : public QGraphicsEffect {
public:
    explicit PdfToneEffect(QObject* parent = nullptr) : QGraphicsEffect(parent) {
        setEnabled(false);
    }

    void set_mode(PdfColorMode mode) {
        if (mode_ == mode) {
            return;
        }
        mode_ = mode;
        setEnabled(mode_ != PdfColorMode::Normal);
        update();
    }

    [[nodiscard]] PdfColorMode mode() const noexcept { return mode_; }

protected:
    void draw(QPainter* painter) override {
        QPoint offset;
        const QPixmap pix = sourcePixmap(Qt::DeviceCoordinates, &offset, QGraphicsEffect::NoPad);
        if (pix.isNull()) {
            return;
        }

        if (mode_ == PdfColorMode::Normal) {
            painter->save();
            painter->setWorldTransform(QTransform());
            painter->drawPixmap(offset, pix);
            painter->restore();
            return;
        }

        QImage img = pix.toImage().convertToFormat(QImage::Format_ARGB32);
        const int w = img.width();
        const int h = img.height();

        if (mode_ == PdfColorMode::Sepia) {
            for (int y = 0; y < h; ++y) {
                auto* line = reinterpret_cast<QRgb*>(img.scanLine(y));
                for (int x = 0; x < w; ++x) {
                    const QRgb px = line[x];
                    const int a = qAlpha(px);
                    const int r = (qRed(px) * 250) / 255;
                    const int g = (qGreen(px) * 237) / 255;
                    const int b = (qBlue(px) * 209) / 255;
                    line[x] = qRgba(r, g, b, a);
                }
            }
        } else if (mode_ == PdfColorMode::Dark || mode_ == PdfColorMode::DarkSepia) {
            // Hue-preserving lightness inversion mapped into dark reading ranges.
            const bool warm = (mode_ == PdfColorMode::DarkSepia);
            const int base_r = warm ? 30 : 24;
            const int base_g = warm ? 26 : 24;
            const int base_b = warm ? 20 : 24;
            const int span_r = warm ? 200 : 208;
            const int span_g = warm ? 190 : 208;
            const int span_b = warm ? 168 : 208;
            for (int y = 0; y < h; ++y) {
                auto* line = reinterpret_cast<QRgb*>(img.scanLine(y));
                for (int x = 0; x < w; ++x) {
                    const QRgb px = line[x];
                    const int a = qAlpha(px);
                    const int r = qRed(px);
                    const int g = qGreen(px);
                    const int b = qBlue(px);
                    const int max_c = std::max({r, g, b});
                    const int min_c = std::min({r, g, b});
                    const int sum_mm = max_c + min_c;
                    const int inv_r = std::clamp(255 - sum_mm + r, 0, 255);
                    const int inv_g = std::clamp(255 - sum_mm + g, 0, 255);
                    const int inv_b = std::clamp(255 - sum_mm + b, 0, 255);
                    const int out_r = base_r + (inv_r * span_r) / 255;
                    const int out_g = base_g + (inv_g * span_g) / 255;
                    const int out_b = base_b + (inv_b * span_b) / 255;
                    line[x] = qRgba(out_r, out_g, out_b, a);
                }
            }
        } else if (mode_ == PdfColorMode::DuotoneLight) {
            // Grayscale mapped to dark espresso ink (#3A2A1C) on warm parchment (#F5E8CC).
            for (int y = 0; y < h; ++y) {
                auto* line = reinterpret_cast<QRgb*>(img.scanLine(y));
                for (int x = 0; x < w; ++x) {
                    const QRgb px = line[x];
                    const int a = qAlpha(px);
                    const int lum = (qRed(px) * 77 + qGreen(px) * 150 + qBlue(px) * 29) >> 8;
                    const int out_r = 58 + (lum * 187) / 255;
                    const int out_g = 42 + (lum * 190) / 255;
                    const int out_b = 28 + (lum * 176) / 255;
                    line[x] = qRgba(out_r, out_g, out_b, a);
                }
            }
        } else if (mode_ == PdfColorMode::DuotoneDark) {
            // Inverted grayscale mapped to cream ink (#EAD9B7) on dark walnut (#241C16).
            for (int y = 0; y < h; ++y) {
                auto* line = reinterpret_cast<QRgb*>(img.scanLine(y));
                for (int x = 0; x < w; ++x) {
                    const QRgb px = line[x];
                    const int a = qAlpha(px);
                    const int lum = (qRed(px) * 77 + qGreen(px) * 150 + qBlue(px) * 29) >> 8;
                    const int inv_lum = 255 - lum;
                    const int out_r = 36 + (inv_lum * 198) / 255;
                    const int out_g = 28 + (inv_lum * 189) / 255;
                    const int out_b = 22 + (inv_lum * 161) / 255;
                    line[x] = qRgba(out_r, out_g, out_b, a);
                }
            }
        }

        painter->save();
        painter->setWorldTransform(QTransform());
        painter->drawImage(offset, img);
        painter->restore();
    }

private:
    PdfColorMode mode_ = PdfColorMode::Normal;
};
#endif

namespace {

[[nodiscard]] PdfColorMode resolve_pdf_color_mode(PdfColorMode mode) noexcept {
    if (mode != PdfColorMode::Auto) {
        return mode;
    }
    const ThemeTokens& t = ThemeManager::instance().tokens();
    const QString id_lower = t.id.toLower();
    const bool is_warm_id = id_lower.contains(QStringLiteral("sepia")) ||
                            id_lower.contains(QStringLiteral("paper")) ||
                            id_lower.contains(QStringLiteral("warm"));
    if (t.is_dark) {
        if (is_warm_id ||
            (t.text_primary.isValid() && t.text_primary.red() - t.text_primary.blue() >= 18)) {
            return PdfColorMode::DarkSepia;
        }
        return PdfColorMode::Dark;
    }
    if (is_warm_id || (t.bg_canvas.isValid() && t.bg_canvas.red() - t.bg_canvas.blue() >= 18)) {
        return PdfColorMode::Sepia;
    }
    return PdfColorMode::Normal;
}

}  // namespace

PdfViewerTab::PdfViewerTab(QString doc_id,
                           QString title,
                           QString file_path,
                           PdfReadingState initial_state,
                           PdfColorMode initial_color_mode,
                           bool initial_outline_visible,
                           bool auto_detect_columns,
                           QWidget* parent)
    : QWidget(parent),
      doc_id_(std::move(doc_id)),
      title_(std::move(title)),
      resolved_path_(expand_home_path(file_path)),
      file_path_(std::move(file_path)),
      zoom_mode_(initial_state.zoom_mode),
      zoom_factor_(std::clamp(initial_state.zoom_factor, 0.25, 4.0)),
      content_centering_(initial_state.content_centering),
      column_mode_(initial_state.column_mode),
      auto_detect_columns_(auto_detect_columns),
      color_mode_(initial_color_mode),
      outline_visible_(initial_outline_visible),
      pending_initial_state_(initial_state) {
    pending_initial_state_.page = std::max(1, pending_initial_state_.page);
    pending_initial_state_.zoom_factor = std::clamp(pending_initial_state_.zoom_factor, 0.25, 4.0);
    setObjectName(QStringLiteral("pdfViewerTab"));

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    toolbar_ = new QFrame(this);
    toolbar_->setObjectName(QStringLiteral("pdfToolbar"));
    setup_toolbar(toolbar_);

    toolbar_scroll_ = new QScrollArea(this);
    toolbar_scroll_->setFrameShape(QFrame::NoFrame);
    toolbar_scroll_->setWidgetResizable(true);
    toolbar_scroll_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    toolbar_scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    toolbar_scroll_->setMinimumWidth(0);
    toolbar_scroll_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    toolbar_scroll_->setWidget(toolbar_);
    toolbar_scroll_->setFixedHeight(toolbar_->sizeHint().height());
    layout->addWidget(toolbar_scroll_);

    find_bar_ = new QFrame(this);
    find_bar_->setObjectName(QStringLiteral("pdfFindBar"));
    setup_find_bar(find_bar_);
    find_bar_->hide();
    layout->addWidget(find_bar_);

    find_timer_ = new QTimer(this);
    find_timer_->setSingleShot(true);
    find_timer_->setInterval(150);
    connect(find_timer_, &QTimer::timeout, this, &PdfViewerTab::run_find);

    save_state_timer_ = new QTimer(this);
    save_state_timer_->setSingleShot(true);
    save_state_timer_->setInterval(400);
    connect(save_state_timer_, &QTimer::timeout, this, [this]() {
        emit reading_state_changed(doc_id_, reading_state());
    });

    auto_reload_enabled_ = is_standalone_doc_id(doc_id_);
    if (watch_btn_ != nullptr) {
        QSignalBlocker block(watch_btn_);
        watch_btn_->setChecked(auto_reload_enabled_);
    }

    reload_debounce_timer_ = new QTimer(this);
    reload_debounce_timer_->setSingleShot(true);
    reload_debounce_timer_->setInterval(250);
    connect(reload_debounce_timer_, &QTimer::timeout, this, [this]() {
        const bool manual = reload_manual_pending_;
        reload_manual_pending_ = false;
        start_reload(manual);
    });

    file_watcher_ = new QFileSystemWatcher(this);
    connect(file_watcher_, &QFileSystemWatcher::fileChanged, this,
            [this](const QString& path) { on_watched_path_changed(path, false); });
    connect(file_watcher_, &QFileSystemWatcher::directoryChanged, this,
            [this](const QString& path) { on_watched_path_changed(path, true); });
    if (auto_reload_enabled_) {
        rearm_file_watcher();
    }

#ifdef MOUSE_HAS_MUPDF
    search_generation_ = std::make_shared<std::atomic<uint64_t>>(0);
    bounds_probe_generation_ = std::make_shared<std::atomic<uint64_t>>(0);
    reload_generation_ = std::make_shared<std::atomic<uint64_t>>(0);

    mupdf_view_ = new MuPdfView(this);
    mupdf_view_->set_color_mode(resolve_pdf_color_mode(color_mode_));
    if (mupdf_view_->viewport() != nullptr) {
        mupdf_view_->viewport()->installEventFilter(this);
    }

    connect(mupdf_view_, &MuPdfView::status_message, this,
            &PdfViewerTab::status_message);
    connect(mupdf_view_, &MuPdfView::find_in_pdf_requested, this,
            [this](const QString& text) { find_and_jump(text); });
    connect(mupdf_view_, &MuPdfView::search_in_library_requested, this,
            &PdfViewerTab::search_in_library_requested);
    connect(mupdf_view_, &MuPdfView::open_paper_in_background_requested, this,
            &PdfViewerTab::open_paper_in_background_requested);
    connect(mupdf_view_, &MuPdfView::zoom_by_wheel_requested, this,
            &PdfViewerTab::apply_anchored_zoom);
    connect(mupdf_view_, &MuPdfView::current_page_changed, this, [this](int zero_page) {
        if (applying_fit_content_) {
            return;
        }
        const int next_page = std::clamp(zero_page + 1, 1, page_count_);
        if (next_page != current_page_) {
            current_page_ = next_page;
            update_nav_state();
            schedule_state_emit();
        }
    });
    connect(mupdf_view_, &MuPdfView::vertical_scroll_changed, this,
            &PdfViewerTab::update_content_centering_on_scroll);
    connect(mupdf_view_, &MuPdfView::scroll_position_changed, this, [this]() {
        if (doc_ready_ && !applying_fit_content_) {
            schedule_state_emit();
        }
    });

    outline_model_ = new QStandardItemModel(this);
    outline_panel_ = new QWidget(this);
    auto* outline_layout = new QVBoxLayout(outline_panel_);
    outline_layout->setContentsMargins(4, 0, 0, 0);
    outline_layout->setSpacing(4);

    outline_view_ = new QTreeView(outline_panel_);
    outline_view_->setModel(outline_model_);
    outline_view_->setHeaderHidden(true);
    outline_view_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    outline_view_->setUniformRowHeights(true);
    outline_view_->setAnimated(true);

    outline_empty_label_ =
        new QLabel(QStringLiteral("No outline in this PDF."), outline_panel_);
    outline_empty_label_->setAlignment(Qt::AlignCenter);
    outline_empty_label_->setObjectName(QStringLiteral("detailsMetaLabel"));
    outline_empty_label_->hide();

    outline_layout->addWidget(outline_view_, 1);
    outline_layout->addWidget(outline_empty_label_);
    outline_panel_->setVisible(outline_visible_);

    reader_splitter_ = new QSplitter(Qt::Horizontal, this);
    reader_splitter_->addWidget(outline_panel_);
    reader_splitter_->addWidget(mupdf_view_);
    reader_splitter_->setStretchFactor(0, 0);
    reader_splitter_->setStretchFactor(1, 1);
    reader_splitter_->setSizes({240, 800});
    layout->addWidget(reader_splitter_, 1);

    auto jump_bookmark = [this](const QModelIndex& idx) {
        if (!idx.isValid() || mupdf_view_ == nullptr) {
            return;
        }
        const int page = idx.data(kOutlinePageRole).toInt();
        const QPointF loc = idx.data(kOutlineLocRole).toPointF();
        const QString uri = idx.data(kOutlineUriRole).toString();
        if (!uri.isEmpty()) {
            QDesktopServices::openUrl(QUrl(uri));
        } else if (page >= 0) {
            mupdf_view_->jump_to(page, loc, true);
        }
    };
    connect(outline_view_, &QTreeView::clicked, this, jump_bookmark);
    connect(outline_view_, &QTreeView::activated, this, jump_bookmark);

    QString open_err;
    mupdf_doc_ = open_document_backend(resolved_path_, &open_err);
    if (mupdf_doc_) {
        doc_ready_ = true;
        record_file_signature();
        page_count_ = std::max(1, mupdf_doc_->page_count());
        current_page_ = std::clamp(pending_initial_state_.page, 1, page_count_);
        zoom_mode_ = pending_initial_state_.zoom_mode;
        zoom_factor_ = pending_initial_state_.zoom_factor;
        content_centering_ = pending_initial_state_.content_centering;
        column_mode_ = pending_initial_state_.column_mode;

        mupdf_view_->set_document(mupdf_doc_);
        mupdf_view_->set_column_context_visible(content_centering_);
        populate_outline();

        if (column_mode_) {
            if (zoom_mode_ == PdfZoomMode::Custom) {
                mupdf_view_->set_zoom_factor(zoom_factor_);
            } else {
                mupdf_view_->set_zoom_mode(PdfZoomMode::FitWidth);
            }
            mupdf_view_->set_column_mode(true);
        } else {
            if (zoom_mode_ == PdfZoomMode::Custom) {
                mupdf_view_->set_zoom_factor(zoom_factor_);
            } else {
                mupdf_view_->set_zoom_mode(PdfZoomMode::FitWidth);
            }
            if (content_centering_) {
                apply_content_centering(true);
                QTimer::singleShot(0, this, [this]() {
                    if (doc_ready_ && content_centering_ && !column_mode_) {
                        apply_content_centering(true);
                        if (search_result_idx_ >= 0) {
                            jump_to_search_result(search_result_idx_);
                        }
                    }
                });
            }
            if (auto_detect_columns_ && mupdf_doc_) {
                struct AutoColDetectTask final : public QRunnable {
                    QPointer<PdfViewerTab> owner;
                    std::shared_ptr<DocumentBackend> doc;
                    std::shared_ptr<std::atomic<uint64_t>> gen_counter;
                    uint64_t gen = 0;

                    AutoColDetectTask(QPointer<PdfViewerTab> o,
                                      std::shared_ptr<DocumentBackend> d,
                                      std::shared_ptr<std::atomic<uint64_t>> g,
                                      uint64_t gv)
                        : owner(std::move(o)), doc(std::move(d)), gen_counter(std::move(g)), gen(gv) {
                        setAutoDelete(true);
                    }

                    void run() override {
                        if (!doc || !gen_counter ||
                            gen_counter->load(std::memory_order_relaxed) != gen) {
                            return;
                        }
                        const int pages = doc->page_count();
                        if (pages <= 0) {
                            return;
                        }
                        std::vector<int> sample_pages;
                        if (pages == 1) {
                            sample_pages.push_back(0);
                        } else if (pages == 2) {
                            sample_pages.push_back(1);
                        } else {
                            sample_pages.push_back(1);
                            sample_pages.push_back(2);
                        }
                        std::vector<std::pair<int, std::vector<MuPdfView::ReadingSegment>>> results;
                        bool all_two_col = true;
                        for (int p : sample_pages) {
                            if (gen_counter->load(std::memory_order_relaxed) != gen) {
                                return;
                            }
                            auto segs = MuPdfView::probe_page_segments(*doc, p);
                            const bool has_two_col = std::any_of(
                                segs.begin(), segs.end(),
                                [](const MuPdfView::ReadingSegment& s) {
                                    return s.column_count == 2;
                                });
                            if (!has_two_col) {
                                all_two_col = false;
                            }
                            results.emplace_back(p, std::move(segs));
                        }
                        if (!all_two_col ||
                            gen_counter->load(std::memory_order_relaxed) != gen) {
                            return;
                        }
                        auto* app = QCoreApplication::instance();
                        if (app == nullptr) {
                            return;
                        }
                        QPointer<PdfViewerTab> target = owner;
                        auto g = gen_counter;
                        const uint64_t gv = gen;
                        QMetaObject::invokeMethod(
                            app,
                            [target, g, gv, results = std::move(results)]() mutable {
                                if (target.isNull() || !g ||
                                    g->load(std::memory_order_relaxed) != gv ||
                                    target->user_toggled_columns_ || target->column_mode_) {
                                    return;
                                }
                                if (target->mupdf_view_ != nullptr) {
                                    for (auto& [p, segs] : results) {
                                        target->mupdf_view_->set_page_segments(p, std::move(segs));
                                    }
                                }
                                target->set_column_mode(true);
                            },
                            Qt::QueuedConnection);
                    }
                };
                const uint64_t gen = bounds_probe_generation_->load(std::memory_order_relaxed);
                QThreadPool::globalInstance()->start(new AutoColDetectTask(
                    QPointer<PdfViewerTab>(this), mupdf_doc_, bounds_probe_generation_, gen));
            }
        }

        if (pending_initial_state_.scroll_y_frac.has_value()) {
            mupdf_view_->restore_scroll_anchor(current_page_ - 1,
                                               *pending_initial_state_.scroll_y_frac,
                                               pending_initial_state_.scroll_x_frac);
        } else if (current_page_ > 1) {
            mupdf_view_->jump_to(current_page_ - 1, QPointF{}, false);
        }
        if (!pending_find_term_.isEmpty()) {
            const QString pending = pending_find_term_;
            const int pending_occ = pending_target_occurrence_;
            const QString pending_hint = pending_context_hint_;
            pending_find_term_.clear();
            pending_target_occurrence_ = 0;
            pending_context_hint_.clear();
            find_and_jump(pending, pending_occ, pending_hint);
        }
    } else {
        emit status_message(
            QStringLiteral("Failed to load document: %1 (%2)").arg(resolved_path_, open_err));
    }
#elif defined(MOUSE_HAS_QT_PDF)
    pdf_doc_ = new QPdfDocument(this);
    pdf_view_ = new SelectablePdfView(this);
    pdf_view_->setDocument(pdf_doc_);
    pdf_view_->setPageMode(QPdfView::PageMode::MultiPage);
    pdf_view_->setZoomMode(QPdfView::ZoomMode::FitToWidth);
    pdf_view_->viewport()->installEventFilter(this);

    connect(pdf_view_, &SelectablePdfView::status_message, this,
            &PdfViewerTab::status_message);
    connect(pdf_view_, &SelectablePdfView::find_in_pdf_requested, this,
            [this](const QString& text) { find_and_jump(text); });
    connect(pdf_view_, &SelectablePdfView::search_in_library_requested, this,
            &PdfViewerTab::search_in_library_requested);

    tone_effect_ = new PdfToneEffect(pdf_view_->viewport());
    pdf_view_->viewport()->setGraphicsEffect(tone_effect_);
    tone_effect_->set_mode(resolve_pdf_color_mode(color_mode_));

    bookmark_model_ = new QPdfBookmarkModel(this);
    bookmark_model_->setDocument(pdf_doc_);
    connect(bookmark_model_, &QAbstractItemModel::modelReset, this,
            &PdfViewerTab::update_outline_state);

    outline_panel_ = new QWidget(this);
    auto* outline_layout = new QVBoxLayout(outline_panel_);
    outline_layout->setContentsMargins(4, 0, 0, 0);
    outline_layout->setSpacing(4);

    outline_view_ = new QTreeView(outline_panel_);
    outline_view_->setModel(bookmark_model_);
    outline_view_->setHeaderHidden(true);
    outline_view_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    outline_view_->setUniformRowHeights(true);
    outline_view_->setAnimated(true);

    outline_empty_label_ =
        new QLabel(QStringLiteral("No outline in this PDF."), outline_panel_);
    outline_empty_label_->setAlignment(Qt::AlignCenter);
    outline_empty_label_->setObjectName(QStringLiteral("detailsMetaLabel"));
    outline_empty_label_->hide();

    outline_layout->addWidget(outline_view_, 1);
    outline_layout->addWidget(outline_empty_label_);
    outline_panel_->setVisible(outline_visible_);

    reader_splitter_ = new QSplitter(Qt::Horizontal, this);
    reader_splitter_->addWidget(outline_panel_);
    reader_splitter_->addWidget(pdf_view_);
    reader_splitter_->setStretchFactor(0, 0);
    reader_splitter_->setStretchFactor(1, 1);
    reader_splitter_->setSizes({240, 800});
    layout->addWidget(reader_splitter_, 1);

    auto jump_bookmark = [this](const QModelIndex& idx) {
        if (!idx.isValid() || pdf_view_ == nullptr) {
            return;
        }
        const int page =
            idx.data(static_cast<int>(QPdfBookmarkModel::Role::Page)).toInt();
        const QPointF loc =
            idx.data(static_cast<int>(QPdfBookmarkModel::Role::Location)).toPointF();
        if (auto* nav = pdf_view_->pageNavigator()) {
            nav->jump(std::max(0, page), loc);
        }
    };
    connect(outline_view_, &QTreeView::clicked, this, jump_bookmark);
    connect(outline_view_, &QTreeView::activated, this, jump_bookmark);

    search_model_ = new QPdfSearchModel(this);
    search_model_->setDocument(pdf_doc_);
    pdf_view_->setSearchModel(search_model_);

    auto on_search_changed = [this]() {
        const int total = search_model_->rowCount(QModelIndex{});
        if (total == 0 && !pending_fallback_token_.isEmpty()) {
            const QString retry = pending_fallback_token_;
            pending_fallback_token_.clear();
            const QSignalBlocker blocker(find_edit_);
            find_edit_->setText(retry);
            run_find();
            return;
        }
        if (total > 0 && search_result_idx_ < 0) {
            pending_fallback_token_.clear();
            const int target_idx = std::clamp(pending_target_occurrence_, 0, total - 1);
            pending_target_occurrence_ = 0;
            pending_context_hint_.clear();
            jump_to_search_result(target_idx);
        } else {
            update_find_status();
        }
    };
    connect(search_model_, &QAbstractItemModel::modelReset, this, on_search_changed);
    connect(search_model_, &QAbstractItemModel::rowsInserted, this, on_search_changed);
    connect(search_model_, &QAbstractItemModel::rowsRemoved, this, on_search_changed);

    connect(pdf_doc_, &QPdfDocument::statusChanged, this, [this](QPdfDocument::Status st) {
        if (st == QPdfDocument::Status::Ready) {
            doc_ready_ = true;
            content_bounds_cache_.clear();
            page_count_ = std::max(1, pdf_doc_->pageCount());

            const int target_page =
                std::clamp(pending_initial_state_.page, 1, page_count_);
            current_page_ = target_page;

            zoom_mode_ = pending_initial_state_.zoom_mode;
            zoom_factor_ = pending_initial_state_.zoom_factor;
            content_centering_ = pending_initial_state_.content_centering;

            if (zoom_mode_ == PdfZoomMode::Custom) {
                pdf_view_->setZoomMode(QPdfView::ZoomMode::Custom);
                pdf_view_->setZoomFactor(zoom_factor_);
            } else {
                pdf_view_->setZoomMode(QPdfView::ZoomMode::FitToWidth);
            }
            if (content_centering_) {
                apply_content_centering(false);
            }

            if (target_page > 1) {
                if (auto* nav = pdf_view_->pageNavigator()) {
                    nav->jump(target_page - 1, QPointF{});
                }
            }

            update_outline_state();
            update_nav_state();
            update_zoom_label();

            if (!pending_find_term_.isEmpty()) {
                const QString pending = pending_find_term_;
                const int pending_occ = pending_target_occurrence_;
                const QString pending_hint = pending_context_hint_;
                pending_find_term_.clear();
                pending_target_occurrence_ = 0;
                pending_context_hint_.clear();
                find_and_jump(pending, pending_occ, pending_hint);
            }
        } else if (st == QPdfDocument::Status::Error) {
            emit status_message(
                QStringLiteral("Failed to load PDF: %1").arg(resolved_path_));
        }
    });

    if (auto* nav = pdf_view_->pageNavigator()) {
        connect(nav, &QPdfPageNavigator::currentPageChanged, this, [this](int zero_page) {
            const int next_page = std::clamp(zero_page + 1, 1, page_count_);
            if (next_page != current_page_) {
                current_page_ = next_page;
                update_nav_state();
                if (doc_ready_ && content_centering_) {
                    apply_content_centering(false);
                }
                schedule_state_emit();
            }
        });
    }

    pdf_doc_->load(resolved_path_);
#else
    if (outline_btn_ != nullptr) {
        outline_btn_->setEnabled(false);
        outline_btn_->setToolTip(QStringLiteral("Outline requires MuPDF or Qt6 PdfWidgets"));
    }

    scroll_area_ = new QScrollArea(this);
    scroll_area_->setObjectName(QStringLiteral("pdfThumbnailFrame"));
    scroll_area_->setWidgetResizable(true);
    scroll_area_->setAlignment(Qt::AlignCenter);
    scroll_area_->viewport()->installEventFilter(this);

    page_label_ = new QLabel(scroll_area_);
    page_label_->setObjectName(QStringLiteral("pdfThumbnailImage"));
    page_label_->setAlignment(Qt::AlignCenter);
    page_label_->setText(QStringLiteral("Rendering page 1..."));
    tone_effect_ = new PdfToneEffect(page_label_);
    page_label_->setGraphicsEffect(tone_effect_);
    tone_effect_->set_mode(resolve_pdf_color_mode(color_mode_));
    scroll_area_->setWidget(page_label_);
    layout->addWidget(scroll_area_, 1);

    current_page_ = std::max(1, pending_initial_state_.page);

    if (resolved_path_.isEmpty() || !QFileInfo::exists(resolved_path_)) {
        page_label_->setText(QStringLiteral("File not found:\n%1").arg(resolved_path_));
    } else {
        probe_page_count();
        render_current_page();
    }
#endif

    update_nav_state();
    update_zoom_label();
    update_tone_button();
    connect(&ThemeManager::instance(), &ThemeManager::theme_changed, this, [this]() {
        refresh_icons();
        if (color_mode_ == PdfColorMode::Auto) {
            set_color_mode(PdfColorMode::Auto);
        }
    });
    refresh_icons();
}

PdfViewerTab::~PdfViewerTab() {
    if (find_timer_ != nullptr) {
        find_timer_->stop();
    }
    if (save_state_timer_ != nullptr) {
        save_state_timer_->stop();
    }
    if (reload_debounce_timer_ != nullptr) {
        reload_debounce_timer_->stop();
    }
    if (file_watcher_ != nullptr) {
        disconnect(file_watcher_, nullptr, this, nullptr);
    }
#ifdef MOUSE_HAS_MUPDF
    if (search_generation_) {
        search_generation_->fetch_add(1, std::memory_order_relaxed);
    }
    if (bounds_probe_generation_) {
        bounds_probe_generation_->fetch_add(1, std::memory_order_relaxed);
    }
    if (reload_generation_) {
        reload_generation_->fetch_add(1, std::memory_order_relaxed);
    }
    if (outline_view_ != nullptr) {
        disconnect(outline_view_, nullptr, this, nullptr);
    }
    if (mupdf_view_ != nullptr) {
        disconnect(mupdf_view_, nullptr, this, nullptr);
    }
    delete reader_splitter_;
    reader_splitter_ = nullptr;
    mupdf_view_ = nullptr;
    outline_view_ = nullptr;
    outline_panel_ = nullptr;
    outline_empty_label_ = nullptr;
    mupdf_doc_.reset();
#elif defined(MOUSE_HAS_QT_PDF)
    // Disconnect and destroy observer widgets/models BEFORE pdf_doc_ so ~QPdfDocument
    // has zero attached observers and we never pass nullptr into setDocument(nullptr)
    // (which in Qt6 emits invalid nullptr QObject::connect warnings).
    if (bookmark_model_ != nullptr) {
        disconnect(bookmark_model_, nullptr, this, nullptr);
    }
    if (search_model_ != nullptr) {
        disconnect(search_model_, nullptr, this, nullptr);
    }
    if (outline_view_ != nullptr) {
        disconnect(outline_view_, nullptr, this, nullptr);
    }
    if (pdf_view_ != nullptr) {
        disconnect(pdf_view_, nullptr, this, nullptr);
        if (auto* nav = pdf_view_->pageNavigator()) {
            disconnect(nav, nullptr, this, nullptr);
        }
        if (pdf_view_->viewport() != nullptr) {
            pdf_view_->viewport()->removeEventFilter(this);
        }
    }
    if (pdf_doc_ != nullptr) {
        disconnect(pdf_doc_, nullptr, this, nullptr);
    }

    delete reader_splitter_;
    reader_splitter_ = nullptr;
    pdf_view_ = nullptr;
    outline_view_ = nullptr;
    outline_panel_ = nullptr;
    outline_empty_label_ = nullptr;

    delete search_model_;
    search_model_ = nullptr;

    delete bookmark_model_;
    bookmark_model_ = nullptr;

    if (pdf_doc_ != nullptr) {
        pdf_doc_->close();
        delete pdf_doc_;
        pdf_doc_ = nullptr;
    }
#else
    cancel_processes(true);
#endif
}

bool PdfViewerTab::is_find_bar_visible() const noexcept {
    return find_bar_ != nullptr && find_bar_->isVisible();
}

bool PdfViewerTab::has_text_selection() const noexcept {
#ifdef MOUSE_HAS_MUPDF
    return mupdf_view_ != nullptr && mupdf_view_->has_selection();
#elif defined(MOUSE_HAS_QT_PDF)
    return pdf_view_ != nullptr && pdf_view_->has_selection();
#else
    return false;
#endif
}

QString PdfViewerTab::selected_text() const {
#ifdef MOUSE_HAS_MUPDF
    return mupdf_view_ != nullptr ? mupdf_view_->selected_text() : QString();
#elif defined(MOUSE_HAS_QT_PDF)
    return pdf_view_ != nullptr ? pdf_view_->selected_text() : QString();
#else
    return {};
#endif
}

void PdfViewerTab::clear_text_selection() {
#ifdef MOUSE_HAS_MUPDF
    if (mupdf_view_ != nullptr) {
        mupdf_view_->clear_selection();
    }
#elif defined(MOUSE_HAS_QT_PDF)
    if (pdf_view_ != nullptr) {
        pdf_view_->clear_selection();
    }
#endif
}

void PdfViewerTab::select_current_page_text() {
#ifdef MOUSE_HAS_MUPDF
    if (mupdf_view_ != nullptr) {
        mupdf_view_->select_current_page();
    }
#elif defined(MOUSE_HAS_QT_PDF)
    if (pdf_view_ != nullptr) {
        pdf_view_->select_current_page();
    }
#endif
}

PdfReadingState PdfViewerTab::reading_state() const noexcept {
    PdfReadingState state{
        std::max(1, current_page_),
        zoom_mode_,
        std::clamp(zoom_factor_, 0.25, 4.0),
        content_centering_,
        column_mode_,
        std::nullopt,
        std::nullopt,
    };
#if defined(MOUSE_HAS_MUPDF) || defined(MOUSE_HAS_DJVU)
    if (mupdf_view_ != nullptr && doc_ready_) {
        if (const auto anchor = mupdf_view_->scroll_anchor(current_page_ - 1)) {
            state.scroll_y_frac = anchor->y_frac;
            state.scroll_x_frac = anchor->x_frac;
        }
    }
#endif
    return state;
}

void PdfViewerTab::setup_toolbar(QWidget* parent_bar) {
    auto* row = new QHBoxLayout(parent_bar);
    row->setContentsMargins(10, 5, 10, 5);
    row->setSpacing(6);

    auto make_group = [parent_bar](QHBoxLayout*& out_layout) -> QFrame* {
        auto* grp = new QFrame(parent_bar);
        grp->setObjectName(QStringLiteral("pdfControlGroup"));
        out_layout = new QHBoxLayout(grp);
        out_layout->setContentsMargins(2, 2, 2, 2);
        out_layout->setSpacing(2);
        return grp;
    };

    auto make_divider = [parent_bar]() {
        auto* div = new QFrame(parent_bar);
        div->setObjectName(QStringLiteral("toolbarDivider"));
        div->setFixedWidth(1);
        div->setFixedHeight(18);
        return div;
    };

    auto configure_tool_btn = [](QToolButton* btn,
                                 const char* obj_name,
                                 Qt::ToolButtonStyle style,
                                 bool checkable = false) {
        btn->setObjectName(QString::fromLatin1(obj_name));
        btn->setToolButtonStyle(style);
        btn->setAutoRaise(false);
        btn->setCheckable(checkable);
        btn->setFocusPolicy(Qt::NoFocus);
        btn->setIconSize(QSize(14, 14));
    };

    outline_btn_ = new QToolButton(parent_bar);
    outline_btn_->setText(QStringLiteral("Outline"));
    configure_tool_btn(outline_btn_, "pdfToolbarBtn", Qt::ToolButtonTextBesideIcon, true);
    outline_btn_->setChecked(outline_visible_);
    outline_btn_->setToolTip(QStringLiteral("Toggle Document Outline (Ctrl+B)"));

    // Page navigation group: [<] [page] / N [>]
    QHBoxLayout* page_grp_layout = nullptr;
    QFrame* page_group = make_group(page_grp_layout);

    prev_btn_ = new QToolButton(page_group);
    configure_tool_btn(prev_btn_, "pdfGroupBtn", Qt::ToolButtonIconOnly);
    prev_btn_->setToolTip(QStringLiteral("Previous page"));

    page_spin_ = new QSpinBox(page_group);
    page_spin_->setObjectName(QStringLiteral("pdfPageSpin"));
    page_spin_->setButtonSymbols(QAbstractSpinBox::NoButtons);
    page_spin_->setAlignment(Qt::AlignCenter);
    page_spin_->setRange(1, 1);
    page_spin_->setValue(1);
    page_spin_->setFixedWidth(44);
    page_spin_->setFocusPolicy(Qt::ClickFocus);
    page_spin_->setToolTip(QStringLiteral("Jump to page number"));

    page_total_label_ = new QLabel(QStringLiteral("/ 1"), page_group);
    page_total_label_->setObjectName(QStringLiteral("detailsMetaLabel"));
    page_total_label_->setContentsMargins(0, 0, 4, 0);

    next_btn_ = new QToolButton(page_group);
    configure_tool_btn(next_btn_, "pdfGroupBtn", Qt::ToolButtonIconOnly);
    next_btn_->setToolTip(QStringLiteral("Next page"));

    page_grp_layout->addWidget(prev_btn_);
    page_grp_layout->addWidget(page_spin_);
    page_grp_layout->addWidget(page_total_label_);
    page_grp_layout->addWidget(next_btn_);

    // Editable zoom group: [-] [ 125% ] [+]
    QHBoxLayout* zoom_grp_layout = nullptr;
    QFrame* zoom_group = make_group(zoom_grp_layout);

    zoom_out_btn_ = new QToolButton(zoom_group);
    configure_tool_btn(zoom_out_btn_, "pdfGroupBtn", Qt::ToolButtonIconOnly);
    zoom_out_btn_->setToolTip(QStringLiteral("Zoom out"));

    zoom_edit_ = new QLineEdit(QStringLiteral("100%"), zoom_group);
    zoom_edit_->setObjectName(QStringLiteral("pdfZoomInput"));
    zoom_edit_->setAlignment(Qt::AlignCenter);
    zoom_edit_->setFixedWidth(58);
    zoom_edit_->setFocusPolicy(Qt::ClickFocus);
    zoom_edit_->setToolTip(QStringLiteral("Type zoom percentage (25%–400%) and press Enter"));
    zoom_edit_->installEventFilter(this);

    zoom_in_btn_ = new QToolButton(zoom_group);
    configure_tool_btn(zoom_in_btn_, "pdfGroupBtn", Qt::ToolButtonIconOnly);
    zoom_in_btn_->setToolTip(QStringLiteral("Zoom in"));

    zoom_grp_layout->addWidget(zoom_out_btn_);
    zoom_grp_layout->addWidget(zoom_edit_);
    zoom_grp_layout->addWidget(zoom_in_btn_);

    // Independent toggles: [ Width | Center | Columns ]
    QHBoxLayout* fit_grp_layout = nullptr;
    QFrame* fit_group = make_group(fit_grp_layout);

    fit_width_btn_ = new QToolButton(fit_group);
    fit_width_btn_->setText(QStringLiteral("Width"));
    configure_tool_btn(fit_width_btn_, "pdfSegmentBtn", Qt::ToolButtonTextBesideIcon, true);
    fit_width_btn_->setToolTip(QStringLiteral("Fit Page Width"));

    fit_content_btn_ = new QToolButton(fit_group);
    fit_content_btn_->setText(QStringLiteral("Center"));
    configure_tool_btn(fit_content_btn_, "pdfSegmentBtn", Qt::ToolButtonTextBesideIcon, true);
    fit_content_btn_->setToolTip(
        QStringLiteral("Center text content horizontally (independent of zoom)"));

    columns_btn_ = new QToolButton(fit_group);
    columns_btn_->setText(QStringLiteral("Columns"));
    configure_tool_btn(columns_btn_, "pdfSegmentBtn", Qt::ToolButtonTextBesideIcon, true);
    columns_btn_->setToolTip(
        QStringLiteral("Double-column reading mode: zoom each column and scroll sequentially"));
#if !defined(MOUSE_HAS_MUPDF) && !defined(MOUSE_HAS_DJVU)
    columns_btn_->setEnabled(false);
    columns_btn_->setToolTip(QStringLiteral("Double-column reading mode requires MuPDF"));
#endif

    fit_grp_layout->addWidget(fit_width_btn_);
    fit_grp_layout->addWidget(fit_content_btn_);
    fit_grp_layout->addWidget(columns_btn_);

    // Right-side reading tools
    tone_btn_ = new QToolButton(parent_bar);
    tone_btn_->setText(QStringLiteral("Normal"));
    configure_tool_btn(tone_btn_, "pdfToolbarBtn", Qt::ToolButtonTextBesideIcon);
    tone_btn_->setToolTip(QStringLiteral(
        "Cycle reading tone: Auto / Normal / Sepia / Dark / Dark Sepia / Duotone Light / "
        "Duotone Dark"));

    find_btn_ = new QToolButton(parent_bar);
    find_btn_->setText(QStringLiteral("Find"));
    configure_tool_btn(find_btn_, "pdfToolbarBtn", Qt::ToolButtonTextBesideIcon);
    find_btn_->setToolTip(QStringLiteral("Find in PDF (Ctrl+F)"));

    watch_btn_ = new QToolButton(parent_bar);
    watch_btn_->setText(QStringLiteral("Watch"));
    configure_tool_btn(watch_btn_, "pdfToolbarBtn", Qt::ToolButtonTextBesideIcon, true);
    watch_btn_->setToolTip(
        QStringLiteral("Auto-reload when this file changes on disk (great for LaTeX)"));

    reload_btn_ = new QToolButton(parent_bar);
    configure_tool_btn(reload_btn_, "pdfToolbarBtn", Qt::ToolButtonIconOnly);
    reload_btn_->setToolTip(QStringLiteral("Reload PDF from disk (Ctrl+R / F5)"));

    open_external_btn_ = new QToolButton(parent_bar);
    open_external_btn_->setText(QStringLiteral("External"));
    configure_tool_btn(open_external_btn_, "pdfToolbarBtn", Qt::ToolButtonTextBesideIcon);
    open_external_btn_->setToolTip(QStringLiteral("Open in External PDF Viewer"));

    row->addWidget(outline_btn_);
    row->addWidget(page_group);
    row->addWidget(zoom_group);
    row->addWidget(fit_group);
    row->addStretch(1);
    row->addWidget(tone_btn_);
    row->addWidget(find_btn_);
    row->addWidget(make_divider());
    row->addWidget(watch_btn_);
    row->addWidget(reload_btn_);
    row->addWidget(open_external_btn_);

    connect(outline_btn_, &QToolButton::clicked, this, [this](bool checked) {
        set_outline_visible(checked);
    });
    connect(prev_btn_, &QToolButton::clicked, this, [this]() {
        go_to_page(current_page_ - 1);
    });
    connect(next_btn_, &QToolButton::clicked, this, [this]() {
        go_to_page(current_page_ + 1);
    });
    connect(page_spin_, &QSpinBox::valueChanged, this, [this](int val) {
        go_to_page(val);
    });
    connect(zoom_out_btn_, &QToolButton::clicked, this, &PdfViewerTab::zoom_out);
    connect(zoom_in_btn_, &QToolButton::clicked, this, &PdfViewerTab::zoom_in);
    connect(zoom_edit_, &QLineEdit::returnPressed, this, &PdfViewerTab::commit_zoom_edit);
    connect(zoom_edit_, &QLineEdit::editingFinished, this, [this]() {
        if (zoom_edit_ != nullptr && zoom_edit_->isModified()) {
            commit_zoom_edit();
        } else {
            update_zoom_label();
        }
    });
    connect(fit_width_btn_, &QToolButton::clicked, this, &PdfViewerTab::toggle_fit_width);
    connect(fit_content_btn_, &QToolButton::clicked, this, &PdfViewerTab::toggle_content_centering);
    connect(columns_btn_, &QToolButton::clicked, this, &PdfViewerTab::toggle_column_mode);
    connect(tone_btn_, &QToolButton::clicked, this, [this]() {
        PdfColorMode next = PdfColorMode::Auto;
        if (color_mode_ == PdfColorMode::Auto) {
            next = PdfColorMode::Normal;
        } else if (color_mode_ == PdfColorMode::Normal) {
            next = PdfColorMode::Sepia;
        } else if (color_mode_ == PdfColorMode::Sepia) {
            next = PdfColorMode::Dark;
        } else if (color_mode_ == PdfColorMode::Dark) {
            next = PdfColorMode::DarkSepia;
        } else if (color_mode_ == PdfColorMode::DarkSepia) {
            next = PdfColorMode::DuotoneLight;
        } else if (color_mode_ == PdfColorMode::DuotoneLight) {
            next = PdfColorMode::DuotoneDark;
        } else {
            next = PdfColorMode::Auto;
        }
        set_color_mode(next);
        emit color_mode_changed(next);
    });
    connect(find_btn_, &QToolButton::clicked, this, &PdfViewerTab::open_find_bar);
    connect(watch_btn_, &QToolButton::clicked, this, [this](bool checked) {
        set_auto_reload(checked);
    });
    connect(reload_btn_, &QToolButton::clicked, this, [this]() { reload_document(true); });
    connect(open_external_btn_, &QToolButton::clicked, this, [this]() {
        emit open_external_requested(file_path_);
    });
}

void PdfViewerTab::setup_find_bar(QWidget* parent_bar) {
    auto* row = new QHBoxLayout(parent_bar);
    row->setContentsMargins(10, 6, 10, 6);
    row->setSpacing(6);

    find_edit_ = new QLineEdit(parent_bar);
    find_edit_->setObjectName(QStringLiteral("searchInput"));
    find_edit_->setClearButtonEnabled(true);
    find_edit_->setPlaceholderText(
        QStringLiteral("Find in PDF...  [Enter: next, Shift+Enter: prev, Esc: close]"));
    find_icon_action_ = find_edit_->addAction(QIcon(), QLineEdit::LeadingPosition);
    find_edit_->installEventFilter(this);

    find_prev_btn_ = new QPushButton(parent_bar);
    find_prev_btn_->setToolTip(QStringLiteral("Previous match (Shift+Enter)"));
    find_next_btn_ = new QPushButton(parent_bar);
    find_next_btn_->setToolTip(QStringLiteral("Next match (Enter)"));
    find_status_label_ = new QLabel(QStringLiteral("0 matches"), parent_bar);
    find_status_label_->setObjectName(QStringLiteral("detailsMetaLabel"));
    find_close_btn_ = new QPushButton(parent_bar);
    find_close_btn_->setToolTip(QStringLiteral("Close find bar (Esc)"));

    for (QPushButton* b : {find_prev_btn_, find_next_btn_, find_close_btn_}) {
        b->setObjectName(QStringLiteral("ghostButton"));
        b->setIconSize(QSize(14, 14));
        b->setFocusPolicy(Qt::NoFocus);
    }

    row->addWidget(find_edit_, 1);
    row->addWidget(find_prev_btn_);
    row->addWidget(find_next_btn_);
    row->addWidget(find_status_label_);
    row->addWidget(find_close_btn_);

    connect(find_edit_, &QLineEdit::textChanged, this, [this]() {
        pending_fallback_token_.clear();
        pending_target_occurrence_ = 0;
        pending_context_hint_.clear();
        find_timer_->start();
    });
    connect(find_prev_btn_, &QPushButton::clicked, this, &PdfViewerTab::find_prev);
    connect(find_next_btn_, &QPushButton::clicked, this, &PdfViewerTab::find_next);
    connect(find_close_btn_, &QPushButton::clicked, this, &PdfViewerTab::close_find_bar);
}

void PdfViewerTab::refresh_icons() {
    const ThemeTokens& t = ThemeManager::instance().tokens();
    if (outline_btn_ != nullptr) {
        outline_btn_->setIcon(icon(IconId::Sidebar, t.text_secondary, 14));
    }
    if (prev_btn_ != nullptr) {
        prev_btn_->setIcon(icon(IconId::ChevronLeft, t.text_secondary, 14));
    }
    if (next_btn_ != nullptr) {
        next_btn_->setIcon(icon(IconId::ChevronRight, t.text_secondary, 14));
    }
    if (zoom_out_btn_ != nullptr) {
        zoom_out_btn_->setIcon(icon(IconId::Minus, t.text_secondary, 14));
    }
    if (zoom_in_btn_ != nullptr) {
        zoom_in_btn_->setIcon(icon(IconId::Plus, t.text_secondary, 14));
    }
    if (fit_width_btn_ != nullptr) {
        fit_width_btn_->setIcon(icon(IconId::FitWidth, t.text_secondary, 14));
    }
    if (fit_content_btn_ != nullptr) {
        fit_content_btn_->setIcon(icon(IconId::FitContent, t.text_secondary, 14));
    }
    if (columns_btn_ != nullptr) {
        columns_btn_->setIcon(icon(IconId::Columns, t.text_secondary, 14));
    }
    if (tone_btn_ != nullptr) {
        tone_btn_->setIcon(icon(IconId::Tone, t.text_secondary, 14));
    }
    if (find_btn_ != nullptr) {
        find_btn_->setIcon(icon(IconId::Search, t.text_secondary, 14));
    }
    if (watch_btn_ != nullptr) {
        watch_btn_->setIcon(icon(IconId::Refresh, t.text_secondary, 14));
    }
    if (reload_btn_ != nullptr) {
        reload_btn_->setIcon(icon(IconId::Refresh, t.text_secondary, 14));
    }
    if (open_external_btn_ != nullptr) {
        open_external_btn_->setIcon(icon(IconId::ExternalLink, t.text_secondary, 14));
    }
    if (find_icon_action_ != nullptr) {
        find_icon_action_->setIcon(icon(IconId::Search, t.text_muted, 14));
    }
    if (find_prev_btn_ != nullptr) {
        find_prev_btn_->setIcon(icon(IconId::ChevronLeft, t.text_secondary, 14));
    }
    if (find_next_btn_ != nullptr) {
        find_next_btn_->setIcon(icon(IconId::ChevronRight, t.text_secondary, 14));
    }
    if (find_close_btn_ != nullptr) {
        find_close_btn_->setIcon(icon(IconId::Close, t.text_secondary, 14));
    }
}

bool PdfViewerTab::eventFilter(QObject* watched, QEvent* event) {
#if defined(MOUSE_HAS_MUPDF)
    if (event->type() == QEvent::Resize && mupdf_view_ != nullptr &&
        watched == mupdf_view_->viewport()) {
        if (doc_ready_ && isVisible() && content_centering_ &&
            !applying_fit_content_ && mupdf_view_->viewport()->width() >= 160) {
            apply_content_centering(false);
        }
        return false;
    }
#elif defined(MOUSE_HAS_QT_PDF)
    if (event->type() == QEvent::Resize && pdf_view_ != nullptr &&
        watched == pdf_view_->viewport()) {
        if (doc_ready_ && isVisible() && content_centering_ &&
            !applying_fit_content_ && pdf_view_->viewport()->width() >= 160) {
            apply_content_centering(false);
        }
        return false;
    }
#endif
#if !defined(MOUSE_HAS_MUPDF)
    if (event->type() == QEvent::Wheel) {
#ifdef MOUSE_HAS_QT_PDF
        const bool is_pdf_viewport = (pdf_view_ != nullptr && watched == pdf_view_->viewport());
#else
        const bool is_pdf_viewport = (scroll_area_ != nullptr && watched == scroll_area_->viewport());
#endif
        if (is_pdf_viewport) {
            const auto* wheel = static_cast<const QWheelEvent*>(event);
            if ((wheel->modifiers() & Qt::ControlModifier) != 0) {
                if (wheel->angleDelta().y() > 0) {
                    zoom_in();
                } else if (wheel->angleDelta().y() < 0) {
                    zoom_out();
                }
                return true;
            }
        }
    }
#endif
    if (watched == zoom_edit_) {
        if (event->type() == QEvent::FocusIn) {
            QTimer::singleShot(0, zoom_edit_, &QLineEdit::selectAll);
        } else if (event->type() == QEvent::KeyPress) {
            const auto* key = static_cast<const QKeyEvent*>(event);
            if (key->key() == Qt::Key_Escape) {
                zoom_edit_->setModified(false);
                update_zoom_label();
#ifdef MOUSE_HAS_MUPDF
                if (mupdf_view_ != nullptr) {
                    mupdf_view_->setFocus();
                }
#elif defined(MOUSE_HAS_QT_PDF)
                if (pdf_view_ != nullptr) {
                    pdf_view_->setFocus();
                }
#else
                if (scroll_area_ != nullptr) {
                    scroll_area_->setFocus();
                }
#endif
                return true;
            }
        }
    }
    if (event->type() == QEvent::KeyPress && watched == find_edit_) {
        const auto* key = static_cast<const QKeyEvent*>(event);
        if (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) {
            find_timer_->stop();
            if ((key->modifiers() & Qt::ShiftModifier) != 0) {
                find_prev();
            } else {
                find_next();
            }
            return true;
        }
        if (key->key() == Qt::Key_Escape) {
            close_find_bar();
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void PdfViewerTab::open_find_bar() {
    find_bar_->show();
    find_edit_->setFocus();
    find_edit_->selectAll();
    if (!find_edit_->text().isEmpty()) {
        run_find();
    }
}

void PdfViewerTab::close_find_bar() {
    find_timer_->stop();
    pending_fallback_token_.clear();
    pending_target_occurrence_ = 0;
    pending_context_hint_.clear();
    find_bar_->hide();
#ifdef MOUSE_HAS_MUPDF
    if (search_generation_) {
        search_generation_->fetch_add(1, std::memory_order_relaxed);
    }
    search_in_flight_ = false;
    last_completed_query_.clear();
    search_hits_.clear();
    search_result_idx_ = -1;
    if (mupdf_view_ != nullptr) {
        mupdf_view_->clear_search_hits();
        mupdf_view_->setFocus();
    }
#elif defined(MOUSE_HAS_QT_PDF)
    search_result_idx_ = -1;
    search_model_->setSearchString(QString());
    pdf_view_->setCurrentSearchResultIndex(-1);
    pdf_view_->setFocus();
#else
    matching_pages_.clear();
    match_page_idx_ = -1;
    scroll_area_->setFocus();
#endif
    update_find_status();
}

void PdfViewerTab::find_and_jump(const QString& term,
                                 int target_occurrence,
                                 const QString& context_hint) {
    const QString cleaned = term.simplified();
    if (cleaned.isEmpty()) {
        return;
    }
#if defined(MOUSE_HAS_MUPDF) || defined(MOUSE_HAS_QT_PDF)
    if (!doc_ready_) {
        pending_find_term_ = cleaned;
        pending_target_occurrence_ = target_occurrence;
        pending_context_hint_ = context_hint;
        return;
    }
#endif
    find_bar_->show();
    find_timer_->stop();
    pending_fallback_token_ = longest_token_for_fallback(cleaned);
    {
        const QSignalBlocker blocker(find_edit_);
        find_edit_->setText(cleaned);
    }
    find_edit_->setFocus();
#ifdef MOUSE_HAS_MUPDF
    if (!search_in_flight_ && !search_hits_.empty() &&
        last_completed_query_.compare(cleaned, Qt::CaseInsensitive) == 0) {
        pending_fallback_token_.clear();
        pending_target_occurrence_ = 0;
        pending_context_hint_.clear();
        const int best_idx =
            select_best_search_hit(search_hits_, target_occurrence, context_hint);
        if (best_idx >= 0) {
            jump_to_search_result(best_idx);
        }
        return;
    }
#endif
    pending_target_occurrence_ = target_occurrence;
    pending_context_hint_ = context_hint;
    run_find();
}

void PdfViewerTab::set_color_mode(PdfColorMode mode) {
    color_mode_ = mode;
    const PdfColorMode effective = resolve_pdf_color_mode(mode);
#ifdef MOUSE_HAS_MUPDF
    if (mupdf_view_ != nullptr) {
        mupdf_view_->set_color_mode(effective);
    }
#else
    if (tone_effect_ != nullptr) {
        tone_effect_->set_mode(effective);
    }
#endif
    update_tone_button();
}

void PdfViewerTab::set_outline_visible(bool visible) {
    outline_visible_ = visible;
    if (outline_btn_ != nullptr) {
        const QSignalBlocker blocker(outline_btn_);
        outline_btn_->setChecked(visible);
    }
#if defined(MOUSE_HAS_MUPDF) || defined(MOUSE_HAS_QT_PDF)
    if (outline_panel_ != nullptr) {
        outline_panel_->setVisible(visible);
    }
    if (content_centering_ && doc_ready_) {
        QTimer::singleShot(0, this, [this]() { apply_content_centering(false); });
    }
#endif
    emit outline_visibility_changed(visible);
}

void PdfViewerTab::toggle_outline() {
    set_outline_visible(!outline_visible_);
}

void PdfViewerTab::run_find() {
    const QString query = find_edit_->text();
#ifdef MOUSE_HAS_MUPDF
    const uint64_t gen = search_generation_->fetch_add(1, std::memory_order_relaxed) + 1;
    search_hits_.clear();
    search_result_idx_ = -1;
    last_completed_query_.clear();
    search_in_flight_ = false;
    if (mupdf_view_ != nullptr) {
        mupdf_view_->clear_search_hits();
    }

    const QString trimmed = query.trimmed();
    if (trimmed.isEmpty() || !mupdf_doc_) {
        update_find_status();
        return;
    }

    if (find_status_label_ != nullptr) {
        find_status_label_->setText(QStringLiteral("Searching..."));
    }

    search_in_flight_ = true;
    auto* task = new AsyncPdfSearchTask(
        QPointer<PdfViewerTab>(this), mupdf_doc_, search_generation_, gen, trimmed,
        [this, trimmed](uint64_t done_gen, std::vector<PdfSearchHit> hits) {
            if (!search_generation_ ||
                done_gen != search_generation_->load(std::memory_order_relaxed)) {
                return;
            }
            search_in_flight_ = false;
            if (hits.empty() && !pending_fallback_token_.isEmpty()) {
                const QString retry = pending_fallback_token_;
                pending_fallback_token_.clear();
                const QSignalBlocker blocker(find_edit_);
                find_edit_->setText(retry);
                run_find();
                return;
            }
            pending_fallback_token_.clear();
            last_completed_query_ = trimmed;
            search_hits_ = std::move(hits);
            if (mupdf_view_ != nullptr) {
                mupdf_view_->set_search_hits(search_hits_);
            }
            if (!search_hits_.empty()) {
                const int best_idx = select_best_search_hit(
                    search_hits_, pending_target_occurrence_, pending_context_hint_);
                jump_to_search_result(best_idx);
            } else {
                update_find_status();
            }
            pending_target_occurrence_ = 0;
            pending_context_hint_.clear();
        });
    QThreadPool::globalInstance()->start(task);
#elif defined(MOUSE_HAS_QT_PDF)
    search_result_idx_ = -1;
    pdf_view_->setCurrentSearchResultIndex(-1);
    search_model_->setSearchString(query);
    update_find_status();
#else
    matching_pages_.clear();
    match_page_idx_ = -1;
    if (query.trimmed().isEmpty()) {
        update_find_status();
        return;
    }
    if (!text_extracted_) {
        extract_text_pages();
        update_find_status();
        return;
    }
    for (int i = 0; i < page_texts_.size(); ++i) {
        if (page_texts_[i].contains(query, Qt::CaseInsensitive)) {
            matching_pages_.push_back(i + 1);
        }
    }
    if (matching_pages_.empty() && !pending_fallback_token_.isEmpty()) {
        const QString retry = pending_fallback_token_;
        pending_fallback_token_.clear();
        const QSignalBlocker blocker(find_edit_);
        find_edit_->setText(retry);
        run_find();
        return;
    }
    if (!matching_pages_.empty()) {
        pending_fallback_token_.clear();
        match_page_idx_ = 0;
        go_to_page(matching_pages_[0]);
    }
    update_find_status();
#endif
}

void PdfViewerTab::find_next() {
#ifdef MOUSE_HAS_MUPDF
    const int total = static_cast<int>(search_hits_.size());
    if (total <= 0) {
        run_find();
        return;
    }
    const int next_idx = (search_result_idx_ + 1) % total;
    jump_to_search_result(next_idx);
#elif defined(MOUSE_HAS_QT_PDF)
    const int total = search_model_->rowCount(QModelIndex{});
    if (total <= 0) {
        run_find();
        return;
    }
    const int next_idx = (search_result_idx_ + 1) % total;
    jump_to_search_result(next_idx);
#else
    if (!text_extracted_ || (matching_pages_.empty() && !find_edit_->text().trimmed().isEmpty())) {
        run_find();
        return;
    }
    if (matching_pages_.empty()) {
        return;
    }
    match_page_idx_ = (match_page_idx_ + 1) % static_cast<int>(matching_pages_.size());
    go_to_page(matching_pages_[static_cast<std::size_t>(match_page_idx_)]);
    update_find_status();
#endif
}

void PdfViewerTab::find_prev() {
#ifdef MOUSE_HAS_MUPDF
    const int total = static_cast<int>(search_hits_.size());
    if (total <= 0) {
        run_find();
        return;
    }
    const int prev_idx = (search_result_idx_ <= 0) ? (total - 1) : (search_result_idx_ - 1);
    jump_to_search_result(prev_idx);
#elif defined(MOUSE_HAS_QT_PDF)
    const int total = search_model_->rowCount(QModelIndex{});
    if (total <= 0) {
        run_find();
        return;
    }
    const int prev_idx = (search_result_idx_ <= 0) ? (total - 1) : (search_result_idx_ - 1);
    jump_to_search_result(prev_idx);
#else
    if (!text_extracted_ || (matching_pages_.empty() && !find_edit_->text().trimmed().isEmpty())) {
        run_find();
        return;
    }
    if (matching_pages_.empty()) {
        return;
    }
    const int n = static_cast<int>(matching_pages_.size());
    match_page_idx_ = (match_page_idx_ <= 0) ? (n - 1) : (match_page_idx_ - 1);
    go_to_page(matching_pages_[static_cast<std::size_t>(match_page_idx_)]);
    update_find_status();
#endif
}

void PdfViewerTab::update_find_status() {
    if (find_status_label_ == nullptr) {
        return;
    }
    const QString query = find_edit_->text().trimmed();
    if (query.isEmpty()) {
        find_status_label_->setText(QStringLiteral("0 matches"));
        return;
    }
#ifdef MOUSE_HAS_MUPDF
    const int total = static_cast<int>(search_hits_.size());
    if (total <= 0) {
        find_status_label_->setText(QStringLiteral("0 matches"));
    } else if (search_result_idx_ >= 0 && search_result_idx_ < total) {
        find_status_label_->setText(
            QStringLiteral("%1 / %2").arg(search_result_idx_ + 1).arg(total));
    } else {
        find_status_label_->setText(QStringLiteral("%1 matches").arg(total));
    }
#elif defined(MOUSE_HAS_QT_PDF)
    const int total = search_model_->rowCount(QModelIndex{});
    if (total <= 0) {
        find_status_label_->setText(QStringLiteral("0 matches"));
    } else if (search_result_idx_ >= 0 && search_result_idx_ < total) {
        find_status_label_->setText(
            QStringLiteral("%1 / %2").arg(search_result_idx_ + 1).arg(total));
    } else {
        find_status_label_->setText(QStringLiteral("%1 matches").arg(total));
    }
#else
    if (text_extracting_) {
        find_status_label_->setText(QStringLiteral("Indexing text..."));
        return;
    }
    if (matching_pages_.empty()) {
        find_status_label_->setText(QStringLiteral("0 pages"));
    } else {
        const int idx = std::max(0, match_page_idx_);
        find_status_label_->setText(
            QStringLiteral("Page %1 (%2/%3 pages)")
                .arg(matching_pages_[static_cast<std::size_t>(idx)])
                .arg(idx + 1)
                .arg(matching_pages_.size()));
    }
#endif
}

PdfViewerTab::ContentBounds PdfViewerTab::compute_content_bounds(const QImage& img) {
    ContentBounds bounds;
    if (img.isNull() || img.width() < 16 || img.height() < 16) {
        return bounds;
    }

    const QImage gray = img.convertToFormat(QImage::Format_Grayscale8);
    const int w = gray.width();
    const int h = gray.height();

    auto collect_columns = [&](int y_top, int y_bot, int x_pad, std::vector<int>& col_ink) -> int {
        std::fill(col_ink.begin(), col_ink.end(), 0);
        int total = 0;
        const int x_end = std::max(x_pad, w - x_pad);
        for (int y = y_top; y < y_bot; ++y) {
            const uchar* row = gray.constScanLine(y);
            for (int x = x_pad; x < x_end; ++x) {
                if (row[x] < 225) {
                    ++col_ink[static_cast<std::size_t>(x)];
                    ++total;
                }
            }
        }
        return total;
    };

    int y_top = std::clamp(static_cast<int>(std::lround(h * 0.07)), 0, h - 1);
    int y_bot = std::clamp(static_cast<int>(std::lround(h * 0.93)), y_top + 1, h);
    int x_pad = std::max(1, static_cast<int>(std::floor(w * 0.01)));
    std::vector<int> col_ink(static_cast<std::size_t>(w), 0);

    int total_ink_in_band = collect_columns(y_top, y_bot, x_pad, col_ink);
    if (total_ink_in_band < std::max(16, w / 4)) {
        y_top = std::clamp(static_cast<int>(std::lround(h * 0.02)), 0, h - 1);
        y_bot = std::clamp(static_cast<int>(std::lround(h * 0.98)), y_top + 1, h);
        x_pad = 0;
        total_ink_in_band = collect_columns(y_top, y_bot, x_pad, col_ink);
        if (total_ink_in_band == 0) {
            return bounds;
        }
    }

    const int body_h = std::max(1, y_bot - y_top);
    const int primary_thresh = std::max(3, static_cast<int>(std::lround(body_h * 0.012)));

    auto has_active_col = [&](int min_ink) -> bool {
        for (int x = 0; x < w; ++x) {
            if (col_ink[static_cast<std::size_t>(x)] >= min_ink) {
                return true;
            }
        }
        return false;
    };

    int active_thresh = primary_thresh;
    if (!has_active_col(active_thresh)) {
        active_thresh = has_active_col(2) ? 2 : 1;
    }

    struct HorizontalRun {
        int start_x = 0;
        int end_x = 0;
        int ink_sum = 0;
    };
    const int bridge_px = std::max(2, static_cast<int>(std::lround(w * 0.012)));
    std::vector<HorizontalRun> runs;
    int run_start = -1;
    int run_end = -1;
    int run_ink = 0;
    int gap = 0;

    for (int x = 0; x < w; ++x) {
        const int c = col_ink[static_cast<std::size_t>(x)];
        if (c >= active_thresh) {
            if (run_start < 0) {
                run_start = x;
                run_end = x;
                run_ink = c;
            } else {
                run_end = x;
                run_ink += c;
            }
            gap = 0;
        } else if (run_start >= 0) {
            ++gap;
            if (gap > bridge_px) {
                runs.push_back(HorizontalRun{run_start, run_end, run_ink});
                run_start = -1;
                run_end = -1;
                run_ink = 0;
                gap = 0;
            }
        }
    }
    if (run_start >= 0) {
        runs.push_back(HorizontalRun{run_start, run_end, run_ink});
    }
    if (runs.empty()) {
        return bounds;
    }

    auto should_trim_edge = [w](const HorizontalRun& edge,
                               const HorizontalRun& neighbor,
                               int total_ink) -> bool {
        const int gap_px = (edge.end_x < neighbor.start_x)
                               ? (neighbor.start_x - edge.end_x - 1)
                               : (edge.start_x - neighbor.end_x - 1);
        const double gap_frac = static_cast<double>(gap_px) / static_cast<double>(w);
        if (gap_frac < 0.018) {
            return false;
        }
        const double width_frac =
            static_cast<double>(edge.end_x - edge.start_x + 1) / static_cast<double>(w);
        const double neighbor_width_frac =
            static_cast<double>(neighbor.end_x - neighbor.start_x + 1) / static_cast<double>(w);
        const double ink_frac =
            static_cast<double>(edge.ink_sum) / static_cast<double>(std::max(1, total_ink));
        const bool thin_watermark =
            width_frac <= 0.055 && ink_frac <= 0.14 && neighbor_width_frac >= width_frac * 2.5;
        return (width_frac <= 0.09 && ink_frac <= 0.07) ||
               (width_frac <= 0.14 && ink_frac <= 0.03) ||
               thin_watermark;
    };

    while (runs.size() > 1) {
        int total_ink = 0;
        for (const HorizontalRun& r : runs) {
            total_ink += r.ink_sum;
        }
        bool trimmed = false;
        if (should_trim_edge(runs.front(), runs[1], total_ink)) {
            runs.erase(runs.begin());
            trimmed = true;
        }
        if (runs.size() > 1 && should_trim_edge(runs.back(), runs[runs.size() - 2], total_ink)) {
            runs.pop_back();
            trimmed = true;
        }
        if (!trimmed) {
            break;
        }
    }

    const int min_x = runs.front().start_x;
    const int max_x = runs.back().end_x;
    if (max_x < min_x) {
        return bounds;
    }

    const int span_px = max_x - min_x + 1;
    if (span_px < static_cast<int>(std::lround(w * 0.12))) {
        return bounds;
    }

    const double raw_left = static_cast<double>(min_x) / static_cast<double>(w);
    const double raw_right = static_cast<double>(max_x + 1) / static_cast<double>(w);
    bounds.left_frac = std::clamp(raw_left - 0.015, 0.0, 1.0);
    bounds.right_frac = std::clamp(raw_right + 0.015, 0.0, 1.0);
    bounds.valid = (bounds.right_frac - bounds.left_frac) >= 0.15;
    return bounds;
}

#if defined(MOUSE_HAS_MUPDF) || defined(MOUSE_HAS_DJVU)
namespace {

QString normalize_margin_key(const QString& text) {
    QString out;
    out.reserve(text.size());
    bool prev_space = true;
    for (const QChar ch : text) {
        if (ch.isDigit()) {
            continue;
        }
        if (ch.isSpace()) {
            if (!prev_space) {
                out.append(QLatin1Char(' '));
                prev_space = true;
            }
        } else {
            out.append(ch.toLower());
            prev_space = false;
        }
    }
    return out.trimmed();
}

bool is_left_margin_strip(const PageHorizontalBox& b) {
    const double w = b.right_frac - b.left_frac;
    return (b.left_frac < 0.16 && b.right_frac <= 0.22 && w <= 0.14) ||
           (b.left_frac < 0.08 && w <= 0.50);
}

bool is_right_margin_strip(const PageHorizontalBox& b) {
    const double w = b.right_frac - b.left_frac;
    return (b.right_frac > 0.84 && b.left_frac >= 0.78 && w <= 0.14) ||
           (b.right_frac > 0.92 && w <= 0.50);
}

}  // namespace

PdfViewerTab::ContentBounds PdfViewerTab::compute_structured_content_bounds(
    const std::vector<PageHorizontalBox>& primary,
    const std::vector<std::vector<PageHorizontalBox>>& neighbors) {
    ContentBounds bounds;
    if (primary.empty()) {
        return bounds;
    }

    QSet<QString> repeated_left;
    QSet<QString> repeated_right;
    for (const auto& nb_boxes : neighbors) {
        for (const PageHorizontalBox& b : nb_boxes) {
            if (b.is_image || b.text.isEmpty()) {
                continue;
            }
            const QString key = normalize_margin_key(b.text);
            if (key.size() < 2) {
                continue;
            }
            if (is_left_margin_strip(b)) {
                repeated_left.insert(key);
            } else if (is_right_margin_strip(b)) {
                repeated_right.insert(key);
            }
        }
    }

    bool has_non_rotated_text = false;
    bool has_full_page_image = false;
    for (const PageHorizontalBox& b : primary) {
        if (!b.is_image && !b.is_rotated && !b.text.isEmpty()) {
            has_non_rotated_text = true;
        } else if (b.is_image && (b.right_frac - b.left_frac) >= 0.88) {
            has_full_page_image = true;
        }
    }
    if (!has_non_rotated_text && has_full_page_image) {
        // Scanned page with no usable text layer: let pixel fallback crop margins.
        return bounds;
    }

    double min_left = 1.0;
    double max_right = 0.0;
    bool found = false;

    for (const PageHorizontalBox& b : primary) {
        if (b.is_rotated) {
            continue;
        }
        if (b.is_image) {
            if ((b.right_frac - b.left_frac) >= 0.90) {
                continue;
            }
        } else {
            if (b.text.isEmpty()) {
                continue;
            }
            const QString key = normalize_margin_key(b.text);
            if (key.size() >= 2) {
                if (is_left_margin_strip(b) && repeated_left.contains(key)) {
                    continue;
                }
                if (is_right_margin_strip(b) && repeated_right.contains(key)) {
                    continue;
                }
            }
        }
        min_left = std::min(min_left, std::clamp(b.left_frac, 0.0, 1.0));
        max_right = std::max(max_right, std::clamp(b.right_frac, 0.0, 1.0));
        found = true;
    }

    if (!found || (max_right - min_left) < 0.15) {
        return bounds;
    }

    bounds.left_frac = std::clamp(min_left - 0.015, 0.0, 1.0);
    bounds.right_frac = std::clamp(max_right + 0.015, 0.0, 1.0);
    bounds.valid = (bounds.right_frac - bounds.left_frac) >= 0.15;
    return bounds;
}
#endif

PdfViewerTab::ContentFitTarget PdfViewerTab::interpolate_content_fit(
    const ContentFitTarget& a,
    const ContentFitTarget& b,
    double linear_t) {
    if (!a.valid && !b.valid) {
        return ContentFitTarget{1.0, 0.5, false};
    }
    if (!a.valid) {
        return b;
    }
    if (!b.valid) {
        return a;
    }

    constexpr double kEdgeLow = 0.15;
    constexpr double kEdgeHigh = 0.85;
    const double t = std::clamp(linear_t, 0.0, 1.0);
    const double s = std::clamp((t - kEdgeLow) / (kEdgeHigh - kEdgeLow), 0.0, 1.0);
    const double w = s * s * (3.0 - 2.0 * s);

    const double za = std::clamp(a.zoom, 0.25, 4.0);
    const double zb = std::clamp(b.zoom, 0.25, 4.0);
    const double zoom = std::clamp(za * std::pow(zb / za, w), 0.25, 4.0);
    const double center = std::clamp(a.center_frac + (b.center_frac - a.center_frac) * w, 0.0, 1.0);
    return ContentFitTarget{zoom, center, true};
}

#ifdef MOUSE_HAS_MUPDF
PdfViewerTab::ContentBounds PdfViewerTab::cached_page_bounds(int zero_page) const {
    if (zero_page < 0 || zero_page >= page_count_) {
        return {};
    }
    if (const auto it = content_bounds_cache_.find(zero_page); it != content_bounds_cache_.end()) {
        return it->second;
    }
    return {};
}

PdfViewerTab::ContentBounds PdfViewerTab::effective_cached_content_bounds(int zero_page,
                                                                          bool* needs_probe) const {
    if (zero_page >= 0 && zero_page < page_count_) {
        if (const auto it = content_bounds_cache_.find(zero_page);
            it != content_bounds_cache_.end()) {
            if (it->second.valid) {
                return it->second;
            }
        } else if (needs_probe != nullptr) {
            *needs_probe = true;
        }
    }

    const std::array<int, 3> candidates{{zero_page + 1, zero_page + 2, zero_page - 1}};
    ContentBounds merged;
    bool found_any = false;
    for (int cand : candidates) {
        if (cand < 0 || cand >= page_count_) {
            continue;
        }
        const ContentBounds b = cached_page_bounds(cand);
        if (!b.valid) {
            continue;
        }
        if (!found_any) {
            merged = b;
            found_any = true;
        } else {
            merged.left_frac = std::min(merged.left_frac, b.left_frac);
            merged.right_frac = std::max(merged.right_frac, b.right_frac);
        }
    }
    if (found_any) {
        merged.valid = true;
        return merged;
    }
    return ContentBounds{0.0, 1.0, false};
}

PdfViewerTab::ContentFitTarget PdfViewerTab::compute_page_fit_target(int zero_page,
                                                                     bool* needs_probe) const {
    if (!mupdf_doc_ || mupdf_view_ == nullptr || mupdf_view_->viewport() == nullptr ||
        !doc_ready_) {
        return {};
    }
    const int clamped_page = std::clamp(zero_page, 0, std::max(0, page_count_ - 1));
    const QSizeF page_pt = mupdf_doc_->page_point_size(clamped_page);
    if (!page_pt.isValid() || page_pt.width() <= 1.0) {
        return {};
    }

    const int vp_w = mupdf_view_->viewport()->width();
    if (vp_w < 160) {
        return {};
    }
    const ContentBounds bounds = effective_cached_content_bounds(clamped_page, needs_probe);
    if (!bounds.valid) {
        return {};
    }
    const int avail_w = std::max(120, vp_w - 32);
    const QScreen* scr = screen() ? screen() : QGuiApplication::primaryScreen();
    const double dpi_x = scr ? std::max<double>(72.0, scr->logicalDotsPerInch()) : 96.0;
    const double page_w_at_1 = page_pt.width() * (dpi_x / 72.0);
    const double span = std::clamp(bounds.right_frac - bounds.left_frac, 0.35, 1.0);
    const double target_zoom =
        std::clamp(static_cast<double>(avail_w) / (page_w_at_1 * span), 0.25, 4.0);
    const double center = std::clamp(0.5 * (bounds.left_frac + bounds.right_frac), 0.0, 1.0);
    return ContentFitTarget{target_zoom, center, true};
}

void PdfViewerTab::request_content_bounds_probe(int page_a, int page_b) {
    if (!mupdf_doc_ || !doc_ready_ || !bounds_probe_generation_) {
        return;
    }
    pending_probe_page_a_ = std::clamp(page_a, 0, std::max(0, page_count_ - 1));
    pending_probe_page_b_ = std::clamp(page_b, 0, std::max(0, page_count_ - 1));
    if (!bounds_probe_in_flight_) {
        dispatch_next_content_bounds_probe();
    }
}

void PdfViewerTab::dispatch_next_content_bounds_probe() {
    if (!mupdf_doc_ || !doc_ready_ || !bounds_probe_generation_ || bounds_probe_in_flight_) {
        return;
    }

    int target_page = -1;
    if (pending_probe_page_a_ >= 0 && pending_probe_page_a_ < page_count_ &&
        !content_bounds_cache_.contains(pending_probe_page_a_)) {
        target_page = pending_probe_page_a_;
    } else if (pending_probe_page_b_ >= 0 && pending_probe_page_b_ < page_count_ &&
               !content_bounds_cache_.contains(pending_probe_page_b_)) {
        target_page = pending_probe_page_b_;
    }
    if (target_page < 0) {
        return;
    }

    bounds_probe_in_flight_ = true;
    const uint64_t gen = bounds_probe_generation_->load(std::memory_order_relaxed);
    auto* task = new AsyncContentBoundsTask(
        QPointer<PdfViewerTab>(this),
        mupdf_doc_,
        bounds_probe_generation_,
        gen,
        target_page,
        page_count_,
        [this](uint64_t done_gen, int done_page, ContentBounds bounds) {
            if (!bounds_probe_generation_ ||
                done_gen != bounds_probe_generation_->load(std::memory_order_relaxed)) {
                return;
            }
            bounds_probe_in_flight_ = false;
            content_bounds_cache_.insert_or_assign(done_page, bounds);
            if (doc_ready_ && isVisible() && content_centering_) {
                update_content_centering_on_scroll();
            }
            dispatch_next_content_bounds_probe();
        });
    QThreadPool::globalInstance()->start(task);
}

void PdfViewerTab::update_content_centering_on_scroll() {
    if (!doc_ready_ || !isVisible() || !content_centering_ || column_mode_ ||
        applying_fit_content_ || mupdf_view_ == nullptr || mupdf_view_->viewport() == nullptr ||
        mupdf_view_->viewport()->width() < 160) {
        return;
    }

    const MuPdfView::ScrollTransition tr = mupdf_view_->vertical_scroll_transition();
    if (!tr.valid) {
        return;
    }

    bool needs_probe = false;
    const ContentFitTarget target_a = compute_page_fit_target(tr.page_a, &needs_probe);
    const ContentFitTarget target_b =
        (tr.page_b == tr.page_a) ? target_a : compute_page_fit_target(tr.page_b, &needs_probe);
    if (needs_probe) {
        request_content_bounds_probe(tr.page_a, tr.page_b);
    }
    const ContentFitTarget interp = interpolate_content_fit(target_a, target_b, tr.linear_t);
    if (!interp.valid) {
        return;
    }

    last_content_center_ = interp.center_frac;
    mupdf_view_->apply_content_center(interp.center_frac, tr.page_a, tr.page_b, tr.linear_t);
}

void PdfViewerTab::populate_outline() {
    if (!mupdf_doc_ || outline_model_ == nullptr || outline_view_ == nullptr ||
        outline_empty_label_ == nullptr) {
        return;
    }
    outline_model_->clear();
    const std::vector<PdfOutlineNode> nodes = mupdf_doc_->load_outline();
    append_outline_items(outline_model_->invisibleRootItem(), nodes);
    const bool has_bookmarks = outline_model_->rowCount() > 0;
    outline_view_->setVisible(has_bookmarks);
    outline_empty_label_->setVisible(!has_bookmarks);
    if (has_bookmarks) {
        outline_view_->expandToDepth(1);
    }
}

int PdfViewerTab::select_best_search_hit(const std::vector<PdfSearchHit>& hits,
                                         int target_occurrence,
                                         const QString& context_hint) {
    if (hits.empty()) {
        return -1;
    }
    const int fallback_idx = std::clamp(target_occurrence, 0, static_cast<int>(hits.size()) - 1);
    if (context_hint.trimmed().isEmpty()) {
        return fallback_idx;
    }

    const std::vector<QString> hint_words = tokenize_context_words(context_hint);
    if (hint_words.empty()) {
        return fallback_idx;
    }

    QSet<QString> hint_unigrams;
    hint_unigrams.reserve(static_cast<qsizetype>(hint_words.size()));
    for (const QString& w : hint_words) {
        hint_unigrams.insert(w);
    }

    QSet<QString> hint_bigrams;
    if (hint_words.size() >= 2) {
        hint_bigrams.reserve(static_cast<qsizetype>(hint_words.size() - 1));
        for (std::size_t k = 0; k + 1 < hint_words.size(); ++k) {
            hint_bigrams.insert(hint_words[k] + QChar(0x001F) + hint_words[k + 1]);
        }
    }

    int best_idx = -1;
    int best_score = 0;
    int best_dist = std::numeric_limits<int>::max();

    for (int i = 0; i < static_cast<int>(hits.size()); ++i) {
        const std::vector<QString> hit_words =
            tokenize_context_words(hits[static_cast<std::size_t>(i)].context);
        if (hit_words.empty()) {
            continue;
        }

        QSet<QString> hit_unigrams;
        hit_unigrams.reserve(static_cast<qsizetype>(hit_words.size()));
        for (const QString& w : hit_words) {
            hit_unigrams.insert(w);
        }

        int score = 0;
        for (const QString& w : hit_unigrams) {
            if (hint_unigrams.contains(w)) {
                ++score;
            }
        }

        if (!hint_bigrams.isEmpty() && hit_words.size() >= 2) {
            QSet<QString> hit_bigrams;
            hit_bigrams.reserve(static_cast<qsizetype>(hit_words.size() - 1));
            for (std::size_t k = 0; k + 1 < hit_words.size(); ++k) {
                hit_bigrams.insert(hit_words[k] + QChar(0x001F) + hit_words[k + 1]);
            }
            for (const QString& bg : hit_bigrams) {
                if (hint_bigrams.contains(bg)) {
                    score += 2;
                }
            }
        }

        const int dist = std::abs(i - target_occurrence);
        if (score > best_score || (score == best_score && dist < best_dist)) {
            best_score = score;
            best_dist = dist;
            best_idx = i;
        }
    }

    if (best_score > 0 && best_idx >= 0) {
        return best_idx;
    }
    return fallback_idx;
}

void PdfViewerTab::jump_to_search_result(int idx) {
    const int total = static_cast<int>(search_hits_.size());
    if (idx < 0 || idx >= total || mupdf_view_ == nullptr) {
        return;
    }
    const bool record_history = (idx != search_result_idx_);
    search_result_idx_ = idx;
    mupdf_view_->set_current_search_hit(idx);
    const PdfSearchHit& hit = search_hits_[static_cast<std::size_t>(idx)];
    mupdf_view_->jump_to(hit.page, hit.location_pt, record_history);
    update_find_status();
}

void PdfViewerTab::apply_anchored_zoom(double multiplier, QPointF anchor) {
    if (mupdf_view_ == nullptr) {
        return;
    }
    if (zoom_mode_ == PdfZoomMode::FitWidth) {
        zoom_factor_ = mupdf_view_->effective_zoom_factor();
    }
    zoom_mode_ = PdfZoomMode::Custom;
    zoom_factor_ = std::clamp(zoom_factor_ * multiplier, 0.25, 4.0);
    mupdf_view_->set_zoom_anchored(zoom_factor_, anchor);
    if (content_centering_) {
        apply_content_centering(false);
    }
    update_zoom_label();
    emit zoom_state_changed(zoom_mode_, zoom_factor_);
    schedule_state_emit();
}
#elif defined(MOUSE_HAS_QT_PDF)
PdfViewerTab::ContentBounds PdfViewerTab::probe_page_bounds(int zero_page) {
    if (pdf_doc_ == nullptr || !doc_ready_ || zero_page < 0 || zero_page >= page_count_) {
        return {};
    }
    if (const auto it = content_bounds_cache_.find(zero_page); it != content_bounds_cache_.end()) {
        return it->second;
    }

    const QSizeF pt = pdf_doc_->pagePointSize(zero_page);
    if (!pt.isValid() || pt.width() <= 1.0 || pt.height() <= 1.0) {
        ContentBounds invalid;
        content_bounds_cache_.emplace(zero_page, invalid);
        return invalid;
    }

    constexpr int kProbeWidth = 320;
    const int probe_height =
        std::clamp(static_cast<int>(std::lround(kProbeWidth * (pt.height() / pt.width()))), 120, 900);
    const QImage rendered = pdf_doc_->render(zero_page, QSize(kProbeWidth, probe_height));
    const ContentBounds bounds = compute_content_bounds(rendered);
    content_bounds_cache_.emplace(zero_page, bounds);
    return bounds;
}

PdfViewerTab::ContentBounds PdfViewerTab::effective_content_bounds(int zero_page) {
    ContentBounds primary = probe_page_bounds(zero_page);
    if (primary.valid) {
        return primary;
    }

    const std::array<int, 3> candidates{{zero_page + 1, zero_page + 2, zero_page - 1}};
    ContentBounds merged;
    bool found_any = false;
    for (int cand : candidates) {
        if (cand < 0 || cand >= page_count_) {
            continue;
        }
        const ContentBounds b = probe_page_bounds(cand);
        if (!b.valid) {
            continue;
        }
        if (!found_any) {
            merged = b;
            found_any = true;
        } else {
            merged.left_frac = std::min(merged.left_frac, b.left_frac);
            merged.right_frac = std::max(merged.right_frac, b.right_frac);
        }
    }
    if (found_any) {
        merged.valid = true;
        return merged;
    }
    return ContentBounds{0.0, 1.0, false};
}

void PdfViewerTab::update_outline_state() {
    if (bookmark_model_ == nullptr || outline_view_ == nullptr || outline_empty_label_ == nullptr) {
        return;
    }
    const bool has_bookmarks = bookmark_model_->rowCount(QModelIndex{}) > 0;
    outline_view_->setVisible(has_bookmarks);
    outline_empty_label_->setVisible(!has_bookmarks);
    if (has_bookmarks) {
        outline_view_->expandToDepth(1);
    }
}

void PdfViewerTab::jump_to_search_result(int idx) {
    const int total = search_model_->rowCount(QModelIndex{});
    if (idx < 0 || idx >= total) {
        return;
    }
    search_result_idx_ = idx;
    pdf_view_->setCurrentSearchResultIndex(idx);
    const QPdfLink link = search_model_->resultAtIndex(idx);
    if (link.isValid()) {
        if (auto* nav = pdf_view_->pageNavigator()) {
            nav->jump(link.page(), link.location());
        }
    }
    update_find_status();
}

double PdfViewerTab::effective_fit_width_zoom() const {
    if (pdf_doc_ == nullptr || pdf_view_ == nullptr || !doc_ready_ ||
        pdf_view_->viewport() == nullptr) {
        return 1.0;
    }
    const int zero_page = std::clamp(current_page_ - 1, 0, std::max(0, page_count_ - 1));
    const QSizeF page_pt = pdf_doc_->pagePointSize(zero_page);
    if (!page_pt.isValid() || page_pt.width() <= 1.0) {
        return 1.0;
    }
    const QMargins margins = pdf_view_->documentMargins();
    const int avail_w =
        std::max(120, pdf_view_->viewport()->width() - margins.left() - margins.right());
    const QScreen* screen = QGuiApplication::primaryScreen();
    const double dpi = screen ? std::max<double>(72.0, screen->logicalDotsPerInch()) : 96.0;
    const double page_w_at_1 = page_pt.width() * (dpi / 72.0);
    return std::clamp(static_cast<double>(avail_w) / page_w_at_1, 0.25, 4.0);
}
#endif

void PdfViewerTab::go_to_page(int one_based_page) {
    const int clamped = std::clamp(one_based_page, 1, std::max(1, page_count_));
    if (clamped == current_page_) {
        return;
    }
    current_page_ = clamped;
    update_nav_state();
    schedule_state_emit();

#ifdef MOUSE_HAS_MUPDF
    if (mupdf_view_ != nullptr) {
        mupdf_view_->jump_to(current_page_ - 1, QPointF{}, false);
    }
    if (doc_ready_ && content_centering_) {
        apply_content_centering(false);
    }
#elif defined(MOUSE_HAS_QT_PDF)
    if (auto* nav = pdf_view_->pageNavigator()) {
        nav->jump(current_page_ - 1, QPointF{});
    }
    if (doc_ready_ && content_centering_) {
        apply_content_centering(false);
    }
#else
    render_current_page();
#endif
}

void PdfViewerTab::zoom_in() {
    if (zoom_mode_ == PdfZoomMode::FitWidth) {
        zoom_factor_ = displayed_zoom_factor();
    }
    set_custom_zoom(zoom_factor_ * 1.15);
}

void PdfViewerTab::zoom_out() {
    if (zoom_mode_ == PdfZoomMode::FitWidth) {
        zoom_factor_ = displayed_zoom_factor();
    }
    set_custom_zoom(zoom_factor_ / 1.15);
}

void PdfViewerTab::reset_zoom() {
    fit_to_width();
}

void PdfViewerTab::set_custom_zoom(double factor) {
    zoom_mode_ = PdfZoomMode::Custom;
    zoom_factor_ = std::clamp(factor, 0.25, 4.0);
#ifdef MOUSE_HAS_MUPDF
    if (mupdf_view_ != nullptr) {
        mupdf_view_->set_zoom_factor(zoom_factor_);
        if (content_centering_ && doc_ready_) {
            apply_content_centering(false);
        }
    }
#elif defined(MOUSE_HAS_QT_PDF)
    pdf_view_->setZoomMode(QPdfView::ZoomMode::Custom);
    pdf_view_->setZoomFactor(zoom_factor_);
    if (content_centering_ && doc_ready_) {
        apply_content_centering(false);
    }
#else
    render_current_page();
#endif
    update_zoom_label();
    emit zoom_state_changed(zoom_mode_, zoom_factor_);
    schedule_state_emit();
}

void PdfViewerTab::fit_to_width() {
    zoom_mode_ = PdfZoomMode::FitWidth;
    zoom_factor_ = 1.0;
#ifdef MOUSE_HAS_MUPDF
    if (mupdf_view_ != nullptr) {
        mupdf_view_->set_zoom_mode(PdfZoomMode::FitWidth);
        if (content_centering_ && doc_ready_) {
            apply_content_centering(false);
        }
    }
#elif defined(MOUSE_HAS_QT_PDF)
    pdf_view_->setZoomMode(QPdfView::ZoomMode::FitToWidth);
    if (content_centering_ && doc_ready_) {
        apply_content_centering(false);
    }
#else
    update_fallback_pixmap();
#endif
    update_zoom_label();
    emit zoom_state_changed(zoom_mode_, zoom_factor_);
    schedule_state_emit();
}

void PdfViewerTab::toggle_fit_width() {
    if (zoom_mode_ == PdfZoomMode::FitWidth) {
        set_custom_zoom(displayed_zoom_factor());
    } else {
        fit_to_width();
    }
}

void PdfViewerTab::set_content_centering(bool enabled) {
    if (content_centering_ == enabled) {
        if (enabled && doc_ready_ && !column_mode_) {
            apply_content_centering(true);
        }
        return;
    }
    content_centering_ = enabled;
#ifdef MOUSE_HAS_MUPDF
    if (mupdf_view_ != nullptr) {
        mupdf_view_->set_column_context_visible(content_centering_);
    }
#endif
    if (content_centering_) {
        if (!column_mode_) {
            apply_content_centering(true);
        }
    } else {
#ifdef MOUSE_HAS_MUPDF
        if (mupdf_view_ != nullptr) {
            mupdf_view_->clear_content_centering();
        }
#endif
    }
    update_zoom_label();
    emit content_centering_changed(content_centering_);
    schedule_state_emit();
}

void PdfViewerTab::toggle_content_centering() {
    set_content_centering(!content_centering_);
}

void PdfViewerTab::set_column_mode(bool enabled) {
    if (column_mode_ == enabled) {
        return;
    }
    column_mode_ = enabled;
#ifdef MOUSE_HAS_MUPDF
    if (mupdf_view_ != nullptr) {
        mupdf_view_->set_column_context_visible(content_centering_);
        mupdf_view_->set_column_mode(column_mode_);
    }
#endif
    update_zoom_label();
    schedule_state_emit();
}

void PdfViewerTab::toggle_column_mode() {
    user_toggled_columns_ = true;
    set_column_mode(!column_mode_);
}

void PdfViewerTab::fit_to_content() {
    set_content_centering(true);
}

void PdfViewerTab::apply_content_centering(bool user_initiated) {
    if (applying_fit_content_) {
        return;
    }
    struct Guard {
        bool& flag;
        explicit Guard(bool& f) : flag(f) { flag = true; }
        ~Guard() { flag = false; }
    } guard(applying_fit_content_);

    if (!content_centering_ || column_mode_) {
        update_zoom_label();
        return;
    }
#ifdef MOUSE_HAS_MUPDF
    if (!mupdf_doc_ || mupdf_view_ == nullptr || mupdf_view_->viewport() == nullptr ||
        !doc_ready_) {
        update_zoom_label();
        return;
    }
    if (!isVisible() || mupdf_view_->viewport()->width() < 160) {
        update_zoom_label();
        return;
    }

    const MuPdfView::ScrollTransition tr = mupdf_view_->vertical_scroll_transition();
    ContentFitTarget target;
    int ref_page_a = std::clamp(current_page_ - 1, 0, std::max(0, page_count_ - 1));
    int ref_page_b = ref_page_a;
    double ref_weight = 0.0;
    bool needs_probe = false;
    if (tr.valid) {
        ref_page_a = tr.page_a;
        ref_page_b = tr.page_b;
        ref_weight = tr.linear_t;
        const ContentFitTarget ta = compute_page_fit_target(tr.page_a, &needs_probe);
        const ContentFitTarget tb =
            (tr.page_b == tr.page_a) ? ta : compute_page_fit_target(tr.page_b, &needs_probe);
        target = interpolate_content_fit(ta, tb, tr.linear_t);
    } else {
        target = compute_page_fit_target(ref_page_a, &needs_probe);
    }
    if (needs_probe) {
        request_content_bounds_probe(ref_page_a, ref_page_b);
    }

    if (!target.valid) {
        if (!needs_probe) {
            mupdf_view_->clear_content_centering();
        }
        update_zoom_label();
        return;
    }

    const double center = target.center_frac;
    last_content_center_ = center;
    mupdf_view_->apply_content_center(center, ref_page_a, ref_page_b, ref_weight);
    update_zoom_label();
#elif defined(MOUSE_HAS_QT_PDF)
    if (pdf_doc_ == nullptr || pdf_view_ == nullptr || !doc_ready_) {
        update_zoom_label();
        return;
    }
    if (pdf_view_->viewport() == nullptr || !isVisible() ||
        pdf_view_->viewport()->width() < 160) {
        update_zoom_label();
        return;
    }

    const int zero_page = std::clamp(current_page_ - 1, 0, std::max(0, page_count_ - 1));
    const ContentBounds bounds = effective_content_bounds(zero_page);
    const double center = 0.5 * (bounds.left_frac + bounds.right_frac);
    const bool center_changed = std::abs(center - last_content_center_) > 0.02;

    if (user_initiated || center_changed) {
        last_content_center_ = center;
        QTimer::singleShot(0, this, [this, center]() {
            if (pdf_view_ == nullptr) {
                return;
            }
            if (auto* hbar = pdf_view_->horizontalScrollBar()) {
                const int min_v = hbar->minimum();
                const int max_v = hbar->maximum();
                if (max_v > min_v) {
                    const double total_w =
                        static_cast<double>(pdf_view_->viewport()->width()) +
                        static_cast<double>(max_v - min_v);
                    const double desired =
                        center * total_w - 0.5 * static_cast<double>(pdf_view_->viewport()->width());
                    hbar->setValue(std::clamp(static_cast<int>(std::lround(desired)), min_v, max_v));
                }
            }
        });
    }
    update_zoom_label();
#else
    if (user_initiated) {
        render_current_page();
    } else {
        update_fallback_pixmap();
    }
    update_zoom_label();
#endif
    if (user_initiated) {
        schedule_state_emit();
    }
}

void PdfViewerTab::schedule_state_emit() {
    if (save_state_timer_ != nullptr) {
        save_state_timer_->start();
    }
}

void PdfViewerTab::apply_ui_font(const QFont& base_font) {
    setFont(base_font);
    for (QPushButton* b : findChildren<QPushButton*>()) {
        b->setFont(base_font);
    }
    for (QToolButton* b : findChildren<QToolButton*>()) {
        b->setFont(base_font);
    }
    for (QLabel* l : findChildren<QLabel*>()) {
        l->setFont(base_font);
    }

    const QFontMetrics fm(base_font);
    const int ctrl_h = std::max(28, fm.height() + 10);
    const int inner_h = std::max(22, ctrl_h - 6);

    for (QFrame* grp : findChildren<QFrame*>(QStringLiteral("pdfControlGroup"))) {
        grp->setFixedHeight(ctrl_h);
    }
    for (QToolButton* b : findChildren<QToolButton*>(QStringLiteral("pdfToolbarBtn"))) {
        b->setFixedHeight(ctrl_h);
    }
    for (QToolButton* b : findChildren<QToolButton*>(QStringLiteral("pdfGroupBtn"))) {
        b->setFixedSize(inner_h, inner_h);
    }
    for (QToolButton* b : findChildren<QToolButton*>(QStringLiteral("pdfSegmentBtn"))) {
        b->setFixedHeight(inner_h);
    }

    const QFont mono = ThemeManager::instance().mono_font(
        base_font.pointSizeF() > 0.0 ? base_font.pointSizeF() - 0.5 : -1.0);
    if (page_spin_ != nullptr) {
        page_spin_->setFont(mono);
        page_spin_->setFixedHeight(inner_h);
    }
    if (page_total_label_ != nullptr) {
        page_total_label_->setFont(mono);
    }
    if (zoom_edit_ != nullptr) {
        zoom_edit_->setFont(mono);
        zoom_edit_->setFixedHeight(inner_h);
        zoom_edit_->setFixedWidth(std::max(54, QFontMetrics(mono).horizontalAdvance(QStringLiteral("400%")) + 16));
    }
    if (find_status_label_ != nullptr) {
        find_status_label_->setFont(mono);
    }
    if (find_edit_ != nullptr) {
        find_edit_->setFont(base_font);
    }
#if defined(MOUSE_HAS_MUPDF) || defined(MOUSE_HAS_QT_PDF)
    if (outline_view_ != nullptr) {
        outline_view_->setFont(base_font);
    }
#endif
    refresh_icons();
    if (toolbar_ != nullptr && toolbar_scroll_ != nullptr) {
        if (toolbar_->layout() != nullptr) {
            toolbar_->layout()->activate();
        }
        toolbar_scroll_->setFixedHeight(toolbar_->sizeHint().height());
    }
}

void PdfViewerTab::update_nav_state() {
    if (page_spin_ != nullptr) {
        const QSignalBlocker blocker(page_spin_);
        page_spin_->setRange(1, std::max(1, page_count_));
        page_spin_->setValue(current_page_);
    }
    if (page_total_label_ != nullptr) {
        page_total_label_->setText(QStringLiteral("/ %1").arg(std::max(1, page_count_)));
    }
    if (prev_btn_ != nullptr) {
        prev_btn_->setEnabled(current_page_ > 1);
    }
    if (next_btn_ != nullptr) {
        next_btn_->setEnabled(current_page_ < page_count_);
    }
}

double PdfViewerTab::displayed_zoom_factor() const {
    if (zoom_mode_ == PdfZoomMode::FitWidth) {
#ifdef MOUSE_HAS_MUPDF
        return mupdf_view_ ? mupdf_view_->effective_zoom_factor() : 1.0;
#elif defined(MOUSE_HAS_QT_PDF)
        return effective_fit_width_zoom();
#else
        return 1.0;
#endif
    }
    return zoom_factor_;
}

void PdfViewerTab::commit_zoom_edit() {
    if (zoom_edit_ == nullptr) {
        return;
    }
    QString raw = zoom_edit_->text().trimmed();
    if (raw.endsWith(QLatin1Char('%'))) {
        raw.chop(1);
        raw = raw.trimmed();
    }
    bool ok = false;
    const double pct = raw.toDouble(&ok);
    if (!ok || pct <= 0.0) {
        zoom_edit_->setModified(false);
        update_zoom_label();
        return;
    }

    zoom_edit_->setModified(false);
    set_custom_zoom(pct / 100.0);
#ifdef MOUSE_HAS_MUPDF
    if (mupdf_view_ != nullptr) {
        mupdf_view_->setFocus();
    }
#elif defined(MOUSE_HAS_QT_PDF)
    if (pdf_view_ != nullptr) {
        pdf_view_->setFocus();
    }
#else
    if (scroll_area_ != nullptr) {
        scroll_area_->setFocus();
    }
#endif
}

void PdfViewerTab::update_zoom_label() {
    if (fit_width_btn_ != nullptr) {
        const QSignalBlocker b(fit_width_btn_);
        fit_width_btn_->setChecked(zoom_mode_ == PdfZoomMode::FitWidth);
    }
    if (fit_content_btn_ != nullptr) {
        const QSignalBlocker b(fit_content_btn_);
        fit_content_btn_->setChecked(content_centering_);
    }
    if (columns_btn_ != nullptr) {
        const QSignalBlocker b(columns_btn_);
        columns_btn_->setChecked(column_mode_);
    }
    if (zoom_edit_ == nullptr || zoom_edit_->hasFocus()) {
        return;
    }
    const int pct = static_cast<int>(std::lround(displayed_zoom_factor() * 100.0));
    const QSignalBlocker blocker(zoom_edit_);
    zoom_edit_->setText(QStringLiteral("%1%").arg(pct));
    zoom_edit_->setModified(false);
}

void PdfViewerTab::update_tone_button() {
    if (tone_btn_ == nullptr) {
        return;
    }
    QString label = QStringLiteral("Normal");
    QString tip = QStringLiteral(
        "Cycle PDF reading tone (Auto / Normal / Sepia / Dark / Dark Sepia / Duotone Light / "
        "Duotone Dark)");
    if (color_mode_ == PdfColorMode::Auto) {
        const PdfColorMode resolved = resolve_pdf_color_mode(PdfColorMode::Auto);
        QString resolved_name = QStringLiteral("Normal");
        if (resolved == PdfColorMode::Dark) {
            resolved_name = QStringLiteral("Dark");
        } else if (resolved == PdfColorMode::DarkSepia) {
            resolved_name = QStringLiteral("Dark Sepia");
        } else if (resolved == PdfColorMode::Sepia) {
            resolved_name = QStringLiteral("Sepia");
        }
        label = QStringLiteral("Auto");
        tip = QStringLiteral("PDF tone follows theme (currently %1). Click to cycle.")
                  .arg(resolved_name);
    } else if (color_mode_ == PdfColorMode::Sepia) {
        label = QStringLiteral("Sepia");
    } else if (color_mode_ == PdfColorMode::Dark) {
        label = QStringLiteral("Dark");
    } else if (color_mode_ == PdfColorMode::DarkSepia) {
        label = QStringLiteral("Dark Sepia");
    } else if (color_mode_ == PdfColorMode::DuotoneLight) {
        label = QStringLiteral("Duotone Light");
    } else if (color_mode_ == PdfColorMode::DuotoneDark) {
        label = QStringLiteral("Duotone Dark");
    }
    tone_btn_->setText(label);
    tone_btn_->setToolTip(tip);
}

void PdfViewerTab::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
#if defined(MOUSE_HAS_MUPDF) || defined(MOUSE_HAS_QT_PDF)
    if (content_centering_ && doc_ready_) {
        apply_content_centering(false);
    }
    if (zoom_mode_ == PdfZoomMode::FitWidth && doc_ready_) {
        update_zoom_label();
    }
#else
    if (zoom_mode_ == PdfZoomMode::FitWidth) {
        update_fallback_pixmap();
    }
#endif
}

void PdfViewerTab::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
#if defined(MOUSE_HAS_MUPDF) || defined(MOUSE_HAS_QT_PDF)
    if (content_centering_ && doc_ready_) {
        QTimer::singleShot(0, this, [this]() {
            if (doc_ready_ && isVisible() && content_centering_) {
                apply_content_centering(false);
            }
        });
    }
#endif
}

#if !defined(MOUSE_HAS_MUPDF) && !defined(MOUSE_HAS_QT_PDF)
void PdfViewerTab::probe_page_count() {
    info_proc_ = new QProcess(this);
    QProcess* proc = info_proc_;
    connect(proc, &QProcess::finished, this, [this, proc](int exit_code, QProcess::ExitStatus) {
        const QString stdout_str = QString::fromUtf8(proc->readAllStandardOutput());
        if (info_proc_ == proc) {
            info_proc_ = nullptr;
        }
        proc->deleteLater();
        if (exit_code != 0) {
            return;
        }
        static const QRegularExpression pages_re(QStringLiteral("Pages:\\s+(\\d+)"));
        const auto match = pages_re.match(stdout_str);
        if (match.hasMatch()) {
            const int parsed = match.captured(1).toInt();
            if (parsed > 0) {
                page_count_ = parsed;
                current_page_ = std::clamp(current_page_, 1, page_count_);
                update_nav_state();
            }
        }
    });
    connect(proc, &QProcess::errorOccurred, this, [this, proc](QProcess::ProcessError) {
        if (info_proc_ == proc) {
            info_proc_ = nullptr;
        }
        proc->deleteLater();
    });
    proc->start(QStringLiteral("pdfinfo"), {resolved_path_});
}

void PdfViewerTab::extract_text_pages() {
    if (text_extracted_ || text_extracting_ || resolved_path_.isEmpty() ||
        !QFileInfo::exists(resolved_path_)) {
        return;
    }

    text_extracting_ = true;
    text_proc_ = new QProcess(this);
    QProcess* proc = text_proc_;
    connect(proc, &QProcess::finished, this, [this, proc](int exit_code, QProcess::ExitStatus) {
        const QString stdout_str = QString::fromUtf8(proc->readAllStandardOutput());
        if (text_proc_ == proc) {
            text_proc_ = nullptr;
        }
        proc->deleteLater();
        text_extracting_ = false;
        text_extracted_ = true;
        if (exit_code == 0) {
            page_texts_ = stdout_str.split(QChar(0x0C));
        } else {
            page_texts_.clear();
        }
        if (!find_edit_->text().trimmed().isEmpty()) {
            run_find();
        } else {
            update_find_status();
        }
    });
    connect(proc, &QProcess::errorOccurred, this, [this, proc](QProcess::ProcessError) {
        if (text_proc_ == proc) {
            text_proc_ = nullptr;
        }
        proc->deleteLater();
        text_extracting_ = false;
        text_extracted_ = true;
        page_texts_.clear();
        update_find_status();
    });
    proc->start(QStringLiteral("pdftotext"), {resolved_path_, QStringLiteral("-")});
}

void PdfViewerTab::render_current_page() {
    if (resolved_path_.isEmpty() || !QFileInfo::exists(resolved_path_)) {
        return;
    }

    if (render_proc_ != nullptr) {
        QProcess* old = render_proc_;
        render_proc_ = nullptr;
        disconnect(old, nullptr, this, nullptr);
        if (old->state() != QProcess::NotRunning) {
            old->kill();
            old->waitForFinished(500);
        }
        old->deleteLater();
    }

    const int target_page = current_page_;
    const int dpi = (zoom_mode_ != PdfZoomMode::Custom)
                        ? 150
                        : std::clamp(static_cast<int>(std::lround(150.0 * zoom_factor_)), 72, 300);

    page_label_->setPixmap(QPixmap());
    page_label_->setText(QStringLiteral("Rendering page %1...").arg(target_page));

    render_proc_ = new QProcess(this);
    QProcess* proc = render_proc_;
    connect(proc, &QProcess::finished, this,
            [this, proc, target_page](int exit_code, QProcess::ExitStatus exit_status) {
                const QByteArray png = proc->readAllStandardOutput();
                if (render_proc_ == proc) {
                    render_proc_ = nullptr;
                }
                proc->deleteLater();

                if (target_page != current_page_) {
                    return;
                }

                QPixmap rendered;
                if (exit_status == QProcess::NormalExit && exit_code == 0 &&
                    rendered.loadFromData(png, "PNG")) {
                    full_pixmap_ = rendered;
                    update_fallback_pixmap();
                } else {
                    full_pixmap_ = QPixmap();
                    page_label_->setText(QStringLiteral("Failed to render page %1").arg(target_page));
                }
            });
    connect(proc, &QProcess::errorOccurred, this, [this, proc](QProcess::ProcessError) {
        if (render_proc_ == proc) {
            render_proc_ = nullptr;
        }
        proc->deleteLater();
        full_pixmap_ = QPixmap();
        page_label_->setText(QStringLiteral("pdftoppm unavailable"));
    });

    const QString page_str = QString::number(target_page);
    proc->start(QStringLiteral("pdftoppm"),
                {QStringLiteral("-png"), QStringLiteral("-singlefile"), QStringLiteral("-f"),
                 page_str, QStringLiteral("-l"), page_str, QStringLiteral("-r"),
                 QString::number(dpi), resolved_path_});
}

void PdfViewerTab::update_fallback_pixmap() {
    if (full_pixmap_.isNull() || scroll_area_ == nullptr || page_label_ == nullptr) {
        return;
    }

    const qreal dpr = std::max<qreal>(1.0, devicePixelRatioF());
    QPixmap display;
    if (zoom_mode_ == PdfZoomMode::FitWidth) {
        const int avail_w = std::max(120, scroll_area_->viewport()->width() - 28);
        const int phys_w = static_cast<int>(avail_w * dpr);
        display = full_pixmap_.scaledToWidth(phys_w, Qt::SmoothTransformation);
    } else {
        display = full_pixmap_;
    }
    display.setDevicePixelRatio(dpr);
    page_label_->setText(QString());
    page_label_->setPixmap(display);
}

void PdfViewerTab::cancel_processes(bool deleting) {
    auto stop_proc = [this, deleting](QProcess*& proc) {
        if (proc == nullptr) {
            return;
        }
        QProcess* p = proc;
        proc = nullptr;
        disconnect(p, nullptr, this, nullptr);
        if (p->state() != QProcess::NotRunning) {
            p->kill();
            p->waitForFinished(1000);
        }
        if (deleting) {
            delete p;
        } else {
            p->deleteLater();
        }
    };
    stop_proc(info_proc_);
    stop_proc(render_proc_);
    stop_proc(text_proc_);
}
#endif

QString PdfViewerTab::standalone_doc_id(const QString& file_path) {
    const QString expanded = expand_home_path(file_path);
    const QFileInfo fi(expanded);
    QString canonical = fi.canonicalFilePath();
    if (canonical.isEmpty()) {
        canonical = fi.absoluteFilePath();
    }
    return QStringLiteral("file:") + canonical;
}

bool PdfViewerTab::is_standalone_doc_id(const QString& doc_id) {
    return doc_id.startsWith(QLatin1String("file:"));
}

void PdfViewerTab::set_auto_reload(bool enabled) {
    if (auto_reload_enabled_ == enabled) {
        return;
    }
    auto_reload_enabled_ = enabled;
    if (watch_btn_ != nullptr) {
        QSignalBlocker block(watch_btn_);
        watch_btn_->setChecked(enabled);
    }
    if (enabled) {
        record_file_signature();
        rearm_file_watcher();
        emit status_message(QStringLiteral("Watching %1 for changes")
                                .arg(QFileInfo(resolved_path_).fileName()));
    } else {
        if (reload_debounce_timer_ != nullptr) {
            reload_debounce_timer_->stop();
        }
        if (file_watcher_ != nullptr) {
            const QStringList paths = file_watcher_->files() + file_watcher_->directories();
            if (!paths.isEmpty()) {
                file_watcher_->removePaths(paths);
            }
        }
        emit status_message(QStringLiteral("Stopped watching %1")
                                .arg(QFileInfo(resolved_path_).fileName()));
    }
}

void PdfViewerTab::reload_document(bool manual) {
    reload_retry_count_ = 0;
    if (manual) {
        if (reload_debounce_timer_ != nullptr) {
            reload_debounce_timer_->stop();
        }
        reload_manual_pending_ = false;
        start_reload(true);
    } else {
        reload_manual_pending_ = false;
        if (reload_debounce_timer_ != nullptr) {
            reload_debounce_timer_->start(250);
        }
    }
}

void PdfViewerTab::rearm_file_watcher() {
    if (file_watcher_ == nullptr || resolved_path_.isEmpty()) {
        return;
    }
    const QStringList existing = file_watcher_->files() + file_watcher_->directories();
    if (!existing.isEmpty()) {
        file_watcher_->removePaths(existing);
    }
    const QFileInfo fi(resolved_path_);
    const QString parent_dir = fi.absolutePath();
    if (!parent_dir.isEmpty() && QFileInfo::exists(parent_dir)) {
        file_watcher_->addPath(parent_dir);
    }
    if (fi.exists()) {
        file_watcher_->addPath(fi.absoluteFilePath());
    }
}

void PdfViewerTab::set_references(std::vector<PaperReference> refs) {
#if defined(MOUSE_HAS_MUPDF) || defined(MOUSE_HAS_DJVU)
    if (mupdf_view_ != nullptr) {
        mupdf_view_->set_references(std::move(refs));
    }
#else
    (void)refs;
#endif
}

void PdfViewerTab::set_library_papers(std::vector<PreviewLibraryPaper> papers) {
#if defined(MOUSE_HAS_MUPDF) || defined(MOUSE_HAS_DJVU)
    if (mupdf_view_ != nullptr) {
        mupdf_view_->set_library_papers(std::move(papers));
    }
#else
    (void)papers;
#endif
}

void PdfViewerTab::set_doi_resolver(const QString& resolver) {
#if defined(MOUSE_HAS_MUPDF) || defined(MOUSE_HAS_DJVU)
    if (mupdf_view_ != nullptr) {
        mupdf_view_->set_doi_resolver(resolver);
    }
#else
    (void)resolver;
#endif
}

void PdfViewerTab::update_file_path(const QString& new_file_path, const QString& new_title) {
    if (!new_file_path.isEmpty()) {
        file_path_ = new_file_path;
        resolved_path_ = expand_home_path(new_file_path);
        record_file_signature();
        if (auto_reload_enabled_) {
            rearm_file_watcher();
        }
    }
    if (!new_title.trimmed().isEmpty()) {
        title_ = new_title.trimmed();
    }
}

void PdfViewerTab::record_file_signature() {
    const QFileInfo fi(resolved_path_);
    if (fi.exists()) {
        last_file_size_ = fi.size();
        last_file_mtime_ms_ = fi.lastModified().toMSecsSinceEpoch();
    } else {
        last_file_size_ = -1;
        last_file_mtime_ms_ = -1;
    }
}

bool PdfViewerTab::file_signature_changed() const {
    const QFileInfo fi(resolved_path_);
    if (!fi.exists()) {
        return false;
    }
    return fi.size() != last_file_size_ ||
           fi.lastModified().toMSecsSinceEpoch() != last_file_mtime_ms_;
}

void PdfViewerTab::on_watched_path_changed(const QString& /*path*/, bool from_directory) {
    if (!auto_reload_enabled_) {
        return;
    }
    // Always re-arm because LaTeX atomic renames replace the watched inode.
    rearm_file_watcher();
    // Ignore unrelated .aux/.log/.toc writes in the same directory.
    if (from_directory && !file_signature_changed()) {
        return;
    }
    reload_retry_count_ = 0;
    reload_manual_pending_ = false;
    if (reload_debounce_timer_ != nullptr) {
        reload_debounce_timer_->start(250);
    }
}

void PdfViewerTab::start_reload(bool manual) {
    if (resolved_path_.isEmpty()) {
        return;
    }
    const QFileInfo fi(resolved_path_);
    if (!fi.exists()) {
        if (!manual && reload_retry_count_ < 4) {
            ++reload_retry_count_;
            if (reload_debounce_timer_ != nullptr) {
                reload_debounce_timer_->start(300);
            }
            return;
        }
        emit status_message(QStringLiteral("File missing: %1").arg(resolved_path_));
        return;
    }

#ifdef MOUSE_HAS_MUPDF
    if (mupdf_view_ == nullptr || !reload_generation_) {
        return;
    }
    const uint64_t gen = reload_generation_->fetch_add(1, std::memory_order_relaxed) + 1;
    reload_in_flight_ = true;
    const QString path = resolved_path_;
    auto* task = new AsyncDocumentOpenTask(
        QPointer<PdfViewerTab>(this),
        path,
        reload_generation_,
        gen,
        [this, manual](uint64_t done_gen, std::shared_ptr<DocumentBackend> new_doc, QString err) {
            if (!reload_generation_ ||
                reload_generation_->load(std::memory_order_relaxed) != done_gen) {
                return;
            }
            reload_in_flight_ = false;
            if (!new_doc) {
                if (!manual && reload_retry_count_ < 4) {
                    ++reload_retry_count_;
                    if (reload_debounce_timer_ != nullptr) {
                        reload_debounce_timer_->start(300);
                    }
                    return;
                }
                const QString msg = err.isEmpty()
                                        ? QStringLiteral("Reload failed: %1")
                                              .arg(QFileInfo(resolved_path_).fileName())
                                        : QStringLiteral("Reload failed: %1").arg(err);
                emit status_message(msg);
                return;
            }

            reload_retry_count_ = 0;

            // Cancel any stale search / bounds-probe work against the old document.
            if (search_generation_) {
                search_generation_->fetch_add(1, std::memory_order_relaxed);
            }
            if (bounds_probe_generation_) {
                bounds_probe_generation_->fetch_add(1, std::memory_order_relaxed);
            }
            search_in_flight_ = false;
            bounds_probe_in_flight_ = false;
            pending_probe_page_a_ = -1;
            pending_probe_page_b_ = -1;
            content_bounds_cache_.clear();
            search_hits_.clear();
            search_result_idx_ = -1;
            last_completed_query_.clear();

            const std::optional<MuPdfView::ScrollAnchor> anchor = mupdf_view_->scroll_anchor();
            const PdfZoomMode saved_zoom_mode = zoom_mode_;
            const double saved_zoom_factor = zoom_factor_;
            const bool saved_column_mode = column_mode_;
            const bool saved_content_centering = content_centering_;

            mupdf_doc_ = std::move(new_doc);
            doc_ready_ = true;
            record_file_signature();
            page_count_ = std::max(1, mupdf_doc_->page_count());

            mupdf_view_->set_document(mupdf_doc_);
            mupdf_view_->set_column_context_visible(saved_content_centering);
            if (saved_zoom_mode == PdfZoomMode::Custom) {
                mupdf_view_->set_zoom_factor(saved_zoom_factor);
            } else {
                mupdf_view_->set_zoom_mode(PdfZoomMode::FitWidth);
            }
            mupdf_view_->set_column_mode(saved_column_mode);

            if (anchor.has_value()) {
                const int clamped_page = std::clamp(anchor->page, 0, page_count_ - 1);
                mupdf_view_->restore_scroll_anchor(clamped_page, anchor->y_frac, anchor->x_frac);
                current_page_ = clamped_page + 1;
            } else {
                current_page_ = std::clamp(current_page_, 1, page_count_);
            }

            populate_outline();
            update_nav_state();
            update_zoom_label();

            if (saved_content_centering && !saved_column_mode) {
                apply_content_centering(false);
            }
            if (is_find_bar_visible() && find_edit_ != nullptr &&
                !find_edit_->text().trimmed().isEmpty()) {
                run_find();
            }
            if (auto_reload_enabled_) {
                rearm_file_watcher();
            }
            emit status_message(QStringLiteral("Reloaded %1")
                                    .arg(QFileInfo(resolved_path_).fileName()));
        });
    QThreadPool::globalInstance()->start(task);
#elif defined(MOUSE_HAS_QT_PDF)
    if (pdf_doc_ == nullptr || pdf_view_ == nullptr) {
        return;
    }
    const int saved_page = std::max(0, current_page_ - 1);
    const int saved_v =
        pdf_view_->verticalScrollBar() != nullptr ? pdf_view_->verticalScrollBar()->value() : 0;
    const QPdfDocument::Error err = pdf_doc_->load(resolved_path_);
    if (err != QPdfDocument::Error::None) {
        if (!manual && reload_retry_count_ < 4) {
            ++reload_retry_count_;
            if (reload_debounce_timer_ != nullptr) {
                reload_debounce_timer_->start(300);
            }
            return;
        }
        emit status_message(QStringLiteral("Reload failed: %1")
                                .arg(QFileInfo(resolved_path_).fileName()));
        return;
    }
    reload_retry_count_ = 0;
    record_file_signature();
    content_bounds_cache_.clear();
    page_count_ = std::max(1, pdf_doc_->pageCount());
    const int clamped_page = std::clamp(saved_page, 0, page_count_ - 1);
    current_page_ = clamped_page + 1;
    if (auto* nav = pdf_view_->pageNavigator()) {
        nav->jump(clamped_page, {});
    }
    if (pdf_view_->verticalScrollBar() != nullptr) {
        pdf_view_->verticalScrollBar()->setValue(saved_v);
    }
    update_nav_state();
    if (auto_reload_enabled_) {
        rearm_file_watcher();
    }
    emit status_message(QStringLiteral("Reloaded %1")
                            .arg(QFileInfo(resolved_path_).fileName()));
#else
    record_file_signature();
    probe_page_count();
    render_current_page();
    if (auto_reload_enabled_) {
        rearm_file_watcher();
    }
    emit status_message(QStringLiteral("Reloaded %1")
                            .arg(QFileInfo(resolved_path_).fileName()));
#endif
}

}  // namespace mouse
