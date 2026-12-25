#include "pdf_thumbnail_widget.hpp"
#include "djvu_document.hpp"
#include "document_backend.hpp"
#include "mupdf_document.hpp"
#include "theme.hpp"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QScrollArea>
#include <QToolButton>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QPainter>
#if defined(MOUSE_HAS_QT_PDF) || defined(MOUSE_HAS_QT_PDF_FALLBACK)
#include <QPdfDocument>
#endif
#include <QPointer>
#include <QProcess>
#include <QResizeEvent>
#include <QThreadPool>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <atomic>
#include <functional>

namespace mouse {

namespace {

[[nodiscard]] QString expand_home_path(const QString& raw_path) {
    if (raw_path.startsWith(QStringLiteral("~/"))) {
        return QDir::homePath() + raw_path.mid(1);
    }
    return raw_path;
}

[[nodiscard]] QString sanitize_doc_id(const QString& doc_id) {
    QString out;
    out.reserve(doc_id.size());
    for (QChar ch : doc_id) {
        if (ch.isLetterOrNumber() || ch == QLatin1Char('_') || ch == QLatin1Char('-')) {
            out.append(ch);
        } else {
            out.append(QLatin1Char('_'));
        }
    }
    return out.isEmpty() ? QStringLiteral("doc") : out;
}

[[nodiscard]] QString thumbnail_cache_dir() {
    const QString home = QDir::homePath();
    if (!home.isEmpty()) {
        return home + QStringLiteral("/.mouse/cache/thumbnails");
    }
    return QStringLiteral("./.mouse/cache/thumbnails");
}

[[nodiscard]] QString thumbnail_cache_path(const QString& doc_id) {
    return thumbnail_cache_dir() + QLatin1Char('/') + sanitize_doc_id(doc_id) +
           QStringLiteral("_720.png");
}

[[nodiscard]] QString file_thumb_cache_path(const QString& resolved_path) {
    const QByteArray h =
        QCryptographicHash::hash(resolved_path.toUtf8(), QCryptographicHash::Sha1).toHex();
    return thumbnail_cache_dir() + QStringLiteral("/file_") + QString::fromLatin1(h.left(16)) +
           QStringLiteral("_260.png");
}

bool is_pdf_thumb_path(const QString& path) {
    return path.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive);
}

bool is_djvu_thumb_path(const QString& path) {
    return path.endsWith(QStringLiteral(".djvu"), Qt::CaseInsensitive) ||
           path.endsWith(QStringLiteral(".djv"), Qt::CaseInsensitive);
}

#if defined(MOUSE_HAS_MUPDF) || defined(MOUSE_HAS_DJVU) || defined(MOUSE_HAS_QT_PDF) || \
    defined(MOUSE_HAS_QT_PDF_FALLBACK)
QSize compute_thumb_target(const QSizeF& pt, int max_side) {
    if (pt.width() > 0.0 && pt.height() > 0.0) {
        const qreal scale = static_cast<qreal>(max_side) / std::max(pt.width(), pt.height());
        return QSize(std::max(1, static_cast<int>(pt.width() * scale)),
                       std::max(1, static_cast<int>(pt.height() * scale)));
    }
    return QSize(max_side, static_cast<int>(max_side * 1.294));
}

QImage flatten_to_white(const QImage& raw) {
    if (raw.isNull()) {
        return {};
    }
    QImage out(raw.size(), QImage::Format_ARGB32_Premultiplied);
    out.fill(Qt::white);
    QPainter painter(&out);
    painter.drawImage(0, 0, raw);
    return out;
}

#if !defined(MOUSE_HAS_MUPDF) && (defined(MOUSE_HAS_QT_PDF) || defined(MOUSE_HAS_QT_PDF_FALLBACK))
QMutex& pdfium_render_mutex() {
    static QMutex m;
    return m;
}
#endif

/// Renders page 0 of a PDF (via MuPDF or QtPdf) or DjVu (via DjvuDocument) to an opaque white-backed
/// QImage and writes it to `cache_path`. Safe to call from a worker thread.
[[nodiscard]] QImage render_doc_thumb_image(const QString& resolved_path,
                                            const QString& cache_path,
                                            int max_side,
                                            bool is_djvu) {
    QImage result;
    if (is_djvu) {
#ifdef MOUSE_HAS_DJVU
        auto doc = DjvuDocument::open(resolved_path);
        if (!doc || doc->page_count() <= 0) {
            return {};
        }
        const QSize target = compute_thumb_target(doc->page_point_size(0), max_side);
        result = flatten_to_white(doc->render_page(0, target, PdfColorMode::Normal));
#endif
    } else {
#ifdef MOUSE_HAS_MUPDF
        auto doc = MuPdfDocument::open(resolved_path);
        if (doc && doc->page_count() > 0) {
            const QSize target = compute_thumb_target(doc->page_point_size(0), max_side);
            result = flatten_to_white(doc->render_page(0, target, PdfColorMode::Normal));
        }
#elif defined(MOUSE_HAS_QT_PDF) || defined(MOUSE_HAS_QT_PDF_FALLBACK)
        QMutexLocker lock(&pdfium_render_mutex());
        QPdfDocument doc;
        doc.load(resolved_path);
        if (doc.error() != QPdfDocument::Error::None || doc.pageCount() <= 0) {
            return {};
        }
        const QSize target = compute_thumb_target(doc.pagePointSize(0), max_side);
        result = flatten_to_white(doc.render(0, target));
#endif
    }
    if (!result.isNull() && !cache_path.isEmpty()) {
        QDir().mkpath(thumbnail_cache_dir());
        result.save(cache_path, "PNG");
    }
    return result;
}

QThreadPool* thumb_render_pool() {
    static QPointer<QThreadPool> pool;
    if (pool.isNull()) {
        auto* app = QCoreApplication::instance();
        auto* p = new QThreadPool(app);
        p->setMaxThreadCount(2);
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

/// Enqueues an async thumbnail render on `thumb_render_pool()` and invokes `on_done` on the GUI thread.
template <typename Target, typename Fn>
void render_doc_thumb_async(Target* target,
                            const QString& resolved_path,
                            const QString& cache_path,
                            int max_side,
                            bool is_djvu,
                            Fn on_done) {
    QPointer<Target> guard(target);
    thumb_render_pool()->start([guard, resolved_path, cache_path, max_side, is_djvu,
                                on_done = std::move(on_done)]() mutable {
        auto* app = QCoreApplication::instance();
        if (app == nullptr) {
            return;
        }
        QImage img = render_doc_thumb_image(resolved_path, cache_path, max_side, is_djvu);
        // Post via QCoreApplication so `guard` is only checked/dereferenced on the GUI thread.
        QMetaObject::invokeMethod(
            app,
            [guard, img = std::move(img), on_done = std::move(on_done)]() mutable {
                if (guard) {
                    on_done(img);
                }
            },
            Qt::QueuedConnection);
    });
}
#endif

[[nodiscard]] bool has_in_process_thumb_backend(bool is_pdf, bool is_djvu) {
    if (is_djvu) {
#ifdef MOUSE_HAS_DJVU
        return true;
#else
        return false;
#endif
    }
    if (is_pdf) {
#if defined(MOUSE_HAS_MUPDF) || defined(MOUSE_HAS_QT_PDF) || defined(MOUSE_HAS_QT_PDF_FALLBACK)
        return true;
#else
        return false;
#endif
    }
    return false;
}

[[nodiscard]] QImage themed_thumb_image(const QImage& source, bool is_dark) {
    if (source.isNull() || !is_dark) {
        return source;
    }
    QImage copy = source;
    apply_pdf_color_mode(copy, PdfColorMode::Dark);
    return copy;
}

[[nodiscard]] QPixmap themed_thumb_pixmap(const QPixmap& source, bool is_dark) {
    if (source.isNull() || !is_dark) {
        return source;
    }
    return QPixmap::fromImage(themed_thumb_image(source.toImage(), true));
}

/// Clickable small page-1 thumbnail of one PDF/DjVu copy, rendered asynchronously in-process.
class FileThumbButton final : public QToolButton {
public:
    FileThumbButton(const PaperFile& file, QWidget* parent) : QToolButton(parent) {
        const QString resolved = expand_home_path(file.path);
        setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
        setIconSize(QSize(130, 170));
        setAutoRaise(true);
        setCursor(Qt::PointingHandCursor);
        setText(file.role);
        setToolTip(QStringLiteral("Open ") + resolved);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        setMinimumWidth(110);

        connect(&ThemeManager::instance(), &ThemeManager::theme_changed, this,
                &FileThumbButton::apply_theme_icon);

        const QString cache = file_thumb_cache_path(resolved);
        QImage cached;
        if (QFileInfo::exists(cache) && cached.load(cache)) {
            source_image_ = std::move(cached);
            apply_theme_icon();
            return;
        }
        const bool is_pdf = is_pdf_thumb_path(resolved);
        const bool is_djvu = is_djvu_thumb_path(resolved);
        if (!QFileInfo::exists(resolved) || (!is_pdf && !is_djvu)) {
            return;
        }
#if defined(MOUSE_HAS_MUPDF) || defined(MOUSE_HAS_DJVU) || defined(MOUSE_HAS_QT_PDF) || \
    defined(MOUSE_HAS_QT_PDF_FALLBACK)
        if (has_in_process_thumb_backend(is_pdf, is_djvu)) {
            render_doc_thumb_async(this, resolved, cache, 260, is_djvu, [this](const QImage& img) {
                if (!img.isNull()) {
                    source_image_ = img;
                    apply_theme_icon();
                }
            });
            return;
        }
#endif
        if (is_djvu) {
            return;
        }
        proc_ = new QProcess(this);
        QPointer<QProcess> proc(proc_);
        connect(proc_, &QProcess::finished, this,
                [this, proc, cache](int code, QProcess::ExitStatus st) {
                    if (!proc) {
                        return;
                    }
                    const QByteArray img_bytes = proc->readAllStandardOutput();
                    QImage rendered;
                    if (st == QProcess::NormalExit && code == 0 &&
                        rendered.loadFromData(img_bytes, "PNG")) {
                        QDir().mkpath(thumbnail_cache_dir());
                        QFile out(cache);
                        if (out.open(QIODevice::WriteOnly)) {
                            out.write(img_bytes);
                        }
                        source_image_ = std::move(rendered);
                        apply_theme_icon();
                    }
                    if (proc_ == proc) {
                        proc_ = nullptr;
                    }
                    proc->deleteLater();
                });
        connect(proc_, &QProcess::errorOccurred, this,
                [this, proc](QProcess::ProcessError err) {
                    if (err != QProcess::FailedToStart || !proc) {
                        return;
                    }
                    if (proc_ == proc) {
                        proc_ = nullptr;
                    }
                    proc->deleteLater();
                });
        proc_->start(QStringLiteral("pdftoppm"),
                     {QStringLiteral("-png"), QStringLiteral("-singlefile"), QStringLiteral("-f"),
                      QStringLiteral("1"), QStringLiteral("-l"), QStringLiteral("1"),
                      QStringLiteral("-scale-to"), QStringLiteral("260"), resolved});
    }

    ~FileThumbButton() override {
        if (proc_ != nullptr) {
            proc_->blockSignals(true);
            disconnect(proc_, nullptr, this, nullptr);
            if (proc_->state() != QProcess::NotRunning) {
                proc_->kill();
                proc_->waitForFinished(300);
            }
        }
    }

private:
    void apply_theme_icon() {
        if (source_image_.isNull()) {
            return;
        }
        const bool is_dark = ThemeManager::instance().tokens().is_dark;
        setIcon(QIcon(QPixmap::fromImage(themed_thumb_image(source_image_, is_dark))));
    }

    QImage source_image_;
    QPointer<QProcess> proc_;
};

}  // namespace

/// Zero-allocation live-resize canvas: fast blits during splitter drags, deferred HiDPI smooth scale after settle.
class ThumbnailCanvas final : public QWidget {
public:
    explicit ThumbnailCanvas(QWidget* parent = nullptr) : QWidget(parent) {
        setAttribute(Qt::WA_OpaquePaintEvent, true);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        setMinimumHeight(220);

        hi_res_timer_ = new QTimer(this);
        hi_res_timer_->setSingleShot(true);
        hi_res_timer_->setInterval(180);
        connect(hi_res_timer_, &QTimer::timeout, this, &ThumbnailCanvas::rebuild_hi_res);
    }

    void set_live_resize_active(bool active) {
        if (live_resize_active_ == active) {
            return;
        }
        live_resize_active_ = active;
        if (!active && !full_pixmap_.isNull()) {
            hi_res_timer_->stop();
            rebuild_hi_res();
        }
    }

    void set_pixmap(const QPixmap& pm) {
        source_pixmap_ = pm;
        placeholder_text_.clear();
        apply_theme_pixmap(true);
    }

    void refresh_theme() {
        if (!source_pixmap_.isNull()) {
            apply_theme_pixmap(false);
        }
        update();
    }

    void show_placeholder(const QString& text) {
        hi_res_timer_->stop();
        source_pixmap_ = QPixmap();
        full_pixmap_ = QPixmap();
        fast_pixmap_ = QPixmap();
        hi_res_pixmap_ = QPixmap();
        hi_res_target_size_ = QSize();
        placeholder_text_ = text;
        update();
    }

    [[nodiscard]] bool has_pixmap() const noexcept { return !full_pixmap_.isNull(); }

protected:
    void resizeEvent(QResizeEvent* event) override {
        QWidget::resizeEvent(event);
        if (!full_pixmap_.isNull() && !live_resize_active_) {
            hi_res_timer_->start();
        }
    }

    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        const ThemeTokens& t = ThemeManager::instance().tokens();
        painter.fillRect(rect(), t.bg_well);

        if (full_pixmap_.isNull()) {
            painter.setPen(t.text_muted);
            painter.setFont(font());
            painter.drawText(contentsRect(), Qt::AlignCenter | Qt::TextWordWrap, placeholder_text_);
            return;
        }

        const QRect target = target_rect();
        if (target.isEmpty()) {
            return;
        }

        const qreal dpr = std::max<qreal>(1.0, devicePixelRatioF());
        if (!hi_res_pixmap_.isNull() && hi_res_target_size_ == target.size() &&
            qFuzzyCompare(hi_res_dpr_, dpr)) {
            painter.drawPixmap(target.topLeft(), hi_res_pixmap_);
        } else {
            // Instant low-bandwidth blit while splitter is actively dragging.
            painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
            painter.drawPixmap(target, fast_pixmap_.isNull() ? full_pixmap_ : fast_pixmap_);
        }

        painter.setPen(QPen(t.border, 1.0));
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(target.adjusted(0, 0, -1, -1));
    }

private:
    [[nodiscard]] QRect target_rect() const {
        const QRect avail = contentsRect().adjusted(1, 1, -1, -1);
        if (avail.width() <= 4 || avail.height() <= 4 || full_pixmap_.isNull()) {
            return {};
        }
        const QSize fitted = full_pixmap_.size().scaled(avail.size(), Qt::KeepAspectRatio);
        if (fitted.width() <= 0 || fitted.height() <= 0) {
            return {};
        }
        const int x = avail.left() + (avail.width() - fitted.width()) / 2;
        const int y = avail.top() + (avail.height() - fitted.height()) / 2;
        return QRect(x, y, fitted.width(), fitted.height());
    }

    void rebuild_hi_res() {
        if (full_pixmap_.isNull()) {
            return;
        }
        const QRect target = target_rect();
        if (target.isEmpty()) {
            return;
        }
        const qreal dpr = std::max<qreal>(1.0, devicePixelRatioF());
        if (!hi_res_pixmap_.isNull() && hi_res_target_size_ == target.size() &&
            qFuzzyCompare(hi_res_dpr_, dpr)) {
            return;
        }
        const QSize phys_target(std::max(1, static_cast<int>(target.width() * dpr)),
                                std::max(1, static_cast<int>(target.height() * dpr)));
        hi_res_pixmap_ =
            full_pixmap_.scaled(phys_target, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        hi_res_pixmap_.setDevicePixelRatio(dpr);
        hi_res_target_size_ = target.size();
        hi_res_dpr_ = dpr;
        update();
    }

    void apply_theme_pixmap(bool force) {
        const bool is_dark = ThemeManager::instance().tokens().is_dark;
        if (!force && is_dark == applied_dark_) {
            return;
        }
        applied_dark_ = is_dark;
        full_pixmap_ = themed_thumb_pixmap(source_pixmap_, is_dark);
        fast_pixmap_ = (!full_pixmap_.isNull() && full_pixmap_.width() > 260)
                           ? full_pixmap_.scaledToWidth(260, Qt::SmoothTransformation)
                           : full_pixmap_;
        hi_res_pixmap_ = QPixmap();
        hi_res_target_size_ = QSize();
        rebuild_hi_res();
        update();
    }

    QPixmap source_pixmap_;
    QPixmap full_pixmap_;
    QPixmap fast_pixmap_;
    QPixmap hi_res_pixmap_;
    QSize hi_res_target_size_;
    qreal hi_res_dpr_ = 1.0;
    QString placeholder_text_;
    QTimer* hi_res_timer_ = nullptr;
    bool live_resize_active_ = false;
    bool applied_dark_ = false;
};

PdfThumbnailWidget::PdfThumbnailWidget(QWidget* parent) : QFrame(parent) {
    setObjectName(QStringLiteral("pdfThumbnailFrame"));
    setFrameShape(QFrame::StyledPanel);
    setFrameShadow(QFrame::Plain);
    setMinimumWidth(220);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(10, 8, 10, 8);
    layout->setSpacing(6);

    canvas_ = new ThumbnailCanvas(this);
    canvas_->setObjectName(QStringLiteral("pdfThumbnailImage"));

    layout->addWidget(canvas_, 1);

    strip_scroll_ = new QScrollArea(this);
    strip_scroll_->setObjectName(QStringLiteral("pdfFileStrip"));
    strip_scroll_->setFrameShape(QFrame::NoFrame);
    strip_scroll_->setWidgetResizable(true);
    strip_scroll_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* strip_inner = new QWidget(strip_scroll_);
    strip_layout_ = new QHBoxLayout(strip_inner);
    strip_layout_->setContentsMargins(0, 0, 0, 0);
    strip_layout_->setSpacing(6);
    strip_scroll_->setWidget(strip_inner);
    strip_scroll_->hide();
    layout->addWidget(strip_scroll_);

    debounce_timer_ = new QTimer(this);
    debounce_timer_->setSingleShot(true);
    debounce_timer_->setInterval(60);
    connect(debounce_timer_, &QTimer::timeout, this, &PdfThumbnailWidget::start_pending_preview);
    connect(&ThemeManager::instance(), &ThemeManager::theme_changed, canvas_,
            [this]() { canvas_->refresh_theme(); });

    clear();
}

PdfThumbnailWidget::~PdfThumbnailWidget() {
    cancel_render(true);
}

void PdfThumbnailWidget::set_paper(const QString& doc_id, const QString& file_path) {
    if (doc_id == pending_doc_id_ && file_path == pending_path_ &&
        (canvas_->has_pixmap() || render_proc_ != nullptr)) {
        return;
    }

    pending_doc_id_ = doc_id;
    pending_path_ = file_path;
    debounce_timer_->start();
}

void PdfThumbnailWidget::set_files(const QString& doc_id, const std::vector<PaperFile>& files) {
    while (QLayoutItem* item = strip_layout_->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    if (files.size() < 2) {
        strip_scroll_->hide();
        canvas_->show();
        return;
    }
    // The strip replaces the single large preview, so N versions show exactly N thumbnails.
    canvas_->hide();
    strip_scroll_->setMinimumHeight(250);
    strip_scroll_->setMaximumHeight(QWIDGETSIZE_MAX);
    for (const PaperFile& f : files) {
        auto* btn = new FileThumbButton(f, strip_scroll_->widget());
        const QString path = f.path;
        const QString role = f.role;
        connect(btn, &QToolButton::clicked, this,
                [this, doc_id, path, role] { emit file_activated(doc_id, path, role); });
        strip_layout_->addWidget(btn);
    }
    strip_scroll_->show();
}

void PdfThumbnailWidget::clear() {
    if (strip_scroll_ != nullptr) {
        set_files(QString(), {});
    }
    debounce_timer_->stop();
    cancel_render(false);
    pending_doc_id_.clear();
    pending_path_.clear();
    active_doc_id_.clear();
    canvas_->show_placeholder(QStringLiteral("Select a document"));
}

void PdfThumbnailWidget::apply_font(const QFont& base_font) {
    setFont(base_font);
    canvas_->setFont(base_font);
}

void PdfThumbnailWidget::set_live_resize_active(bool active) {
    if (canvas_ != nullptr) {
        canvas_->set_live_resize_active(active);
    }
}

void PdfThumbnailWidget::start_pending_preview() {
    const QString doc_id = pending_doc_id_;
    const QString resolved = expand_home_path(pending_path_);

    active_doc_id_ = doc_id;

    const bool is_pdf = is_pdf_thumb_path(resolved);
    const bool is_djvu = is_djvu_thumb_path(resolved);
    if (resolved.isEmpty() || !QFileInfo::exists(resolved) || (!is_pdf && !is_djvu)) {
        cancel_render(false);
        show_placeholder(QStringLiteral("No preview"));
        return;
    }

    const QString cache_path = thumbnail_cache_path(doc_id);
    QPixmap cached;
    if (QFileInfo::exists(cache_path) && cached.load(cache_path)) {
        cancel_render(false);
        canvas_->set_pixmap(cached);
        return;
    }

    cancel_render(false);
    show_placeholder(QStringLiteral("Rendering preview..."));

    const std::uint64_t gen = ++render_gen_;

#if defined(MOUSE_HAS_MUPDF) || defined(MOUSE_HAS_DJVU) || defined(MOUSE_HAS_QT_PDF) || \
    defined(MOUSE_HAS_QT_PDF_FALLBACK)
    if (has_in_process_thumb_backend(is_pdf, is_djvu)) {
        in_flight_doc_id_ = doc_id;
        in_flight_cache_path_ = cache_path;
        render_doc_thumb_async(
            this, resolved, cache_path, 720, is_djvu, [this, doc_id, gen](const QImage& img) {
                if (gen != render_gen_ || doc_id != active_doc_id_) {
                    return;
                }
                in_flight_doc_id_.clear();
                in_flight_cache_path_.clear();
                if (!img.isNull()) {
                    canvas_->set_pixmap(QPixmap::fromImage(img));
                } else {
                    show_placeholder(QStringLiteral("Preview unavailable"));
                }
            });
        return;
    }
#endif

    if (is_djvu) {
        show_placeholder(QStringLiteral("DjVu unavailable"));
        return;
    }

    in_flight_doc_id_ = doc_id;
    in_flight_cache_path_ = cache_path;

    render_proc_ = new QProcess(this);
    QProcess* proc = render_proc_;
    connect(proc, &QProcess::finished, this,
            [this, proc, doc_id, gen, cache_path](int exit_code,
                                                  QProcess::ExitStatus exit_status) {
                const QByteArray img_bytes = proc->readAllStandardOutput();
                if (render_proc_ == proc) {
                    render_proc_ = nullptr;
                }
                proc->deleteLater();

                if (gen != render_gen_ || doc_id != active_doc_id_) {
                    return;
                }

                QPixmap rendered;
                if (exit_status == QProcess::NormalExit && exit_code == 0 &&
                    rendered.loadFromData(img_bytes, "PNG")) {
                    QDir().mkpath(thumbnail_cache_dir());
                    QFile out(cache_path);
                    if (out.open(QIODevice::WriteOnly)) {
                        out.write(img_bytes);
                    }
                    canvas_->set_pixmap(rendered);
                } else {
                    show_placeholder(QStringLiteral("Preview unavailable"));
                }
            });

    connect(proc, &QProcess::errorOccurred, this,
            [this, proc, doc_id, gen](QProcess::ProcessError err) {
                if (err != QProcess::FailedToStart) {
                    return;
                }
                if (render_proc_ == proc) {
                    render_proc_ = nullptr;
                }
                proc->deleteLater();
                if (gen == render_gen_ && doc_id == active_doc_id_) {
                    show_placeholder(QStringLiteral("pdftoppm unavailable"));
                }
            });

    proc->start(QStringLiteral("pdftoppm"),
                {QStringLiteral("-png"), QStringLiteral("-singlefile"), QStringLiteral("-f"),
                 QStringLiteral("1"), QStringLiteral("-l"), QStringLiteral("1"),
                 QStringLiteral("-scale-to"), QStringLiteral("720"), resolved});
}

void PdfThumbnailWidget::cancel_render(bool deleting) {
    ++render_gen_;
    in_flight_doc_id_.clear();
    in_flight_cache_path_.clear();
    if (render_proc_ == nullptr) {
        return;
    }
    QProcess* proc = render_proc_;
    render_proc_ = nullptr;

    disconnect(proc, nullptr, this, nullptr);
    if (proc->state() != QProcess::NotRunning) {
        proc->kill();
        proc->waitForFinished(1000);
    }
    if (deleting) {
        delete proc;
    } else {
        proc->deleteLater();
    }
}

void PdfThumbnailWidget::show_placeholder(const QString& text) {
    canvas_->show_placeholder(text);
}

}  // namespace mouse
