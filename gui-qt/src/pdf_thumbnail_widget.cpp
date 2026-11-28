#include "pdf_thumbnail_widget.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QMouseEvent>
#include <QProcess>
#include <QResizeEvent>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>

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

}  // namespace

PdfThumbnailWidget::PdfThumbnailWidget(QWidget* parent) : QFrame(parent) {
    setObjectName(QStringLiteral("pdfThumbnailFrame"));
    setFrameShape(QFrame::StyledPanel);
    setFrameShadow(QFrame::Plain);
    setMinimumWidth(220);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(4);

    image_label_ = new QLabel(this);
    image_label_->setObjectName(QStringLiteral("pdfThumbnailImage"));
    image_label_->setAlignment(Qt::AlignCenter);
    image_label_->setMinimumHeight(290);
    image_label_->setWordWrap(true);
    image_label_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

    caption_label_ = new QLabel(this);
    caption_label_->setObjectName(QStringLiteral("pdfThumbnailCaption"));
    caption_label_->setAlignment(Qt::AlignCenter);
    caption_label_->setWordWrap(false);

    layout->addWidget(image_label_, 1);
    layout->addWidget(caption_label_);

    debounce_timer_ = new QTimer(this);
    debounce_timer_->setSingleShot(true);
    debounce_timer_->setInterval(60);
    connect(debounce_timer_, &QTimer::timeout, this, &PdfThumbnailWidget::start_pending_preview);

    clear();
}

PdfThumbnailWidget::~PdfThumbnailWidget() {
    cancel_render(true);
}

void PdfThumbnailWidget::set_paper(const QString& doc_id, const QString& file_path) {
    if (doc_id == pending_doc_id_ && file_path == pending_path_ &&
        (!full_pixmap_.isNull() || render_proc_ != nullptr)) {
        return;
    }

    pending_doc_id_ = doc_id;
    pending_path_ = file_path;
    debounce_timer_->start();
}

void PdfThumbnailWidget::clear() {
    debounce_timer_->stop();
    cancel_render(false);
    pending_doc_id_.clear();
    pending_path_.clear();
    active_doc_id_.clear();
    full_pixmap_ = QPixmap();
    has_valid_pdf_ = false;
    setCursor(Qt::ArrowCursor);
    show_placeholder(QStringLiteral("Select a paper"));
    caption_label_->setText(QStringLiteral("Preview"));
}

void PdfThumbnailWidget::apply_font(const QFont& base_font) {
    setFont(base_font);
    image_label_->setFont(base_font);
    caption_label_->setFont(base_font);
}

void PdfThumbnailWidget::start_pending_preview() {
    const QString doc_id = pending_doc_id_;
    const QString resolved = expand_home_path(pending_path_);

    active_doc_id_ = doc_id;
    full_pixmap_ = QPixmap();

    if (resolved.isEmpty() || !QFileInfo::exists(resolved) ||
        !resolved.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive)) {
        cancel_render(false);
        has_valid_pdf_ = false;
        setCursor(Qt::ArrowCursor);
        show_placeholder(QStringLiteral("No PDF preview"));
        caption_label_->setText(QStringLiteral("No PDF"));
        return;
    }

    has_valid_pdf_ = true;
    setCursor(Qt::PointingHandCursor);

    const QString cache_path = thumbnail_cache_path(doc_id);
    QPixmap cached;
    if (QFileInfo::exists(cache_path) && cached.load(cache_path)) {
        cancel_render(false);
        full_pixmap_ = cached;
        update_scaled_pixmap();
        caption_label_->setText(QStringLiteral("Page 1  (click to open)"));
        return;
    }

    cancel_render(false);
    show_placeholder(QStringLiteral("Rendering preview..."));
    caption_label_->setText(QStringLiteral("Loading..."));

    in_flight_doc_id_ = doc_id;
    in_flight_cache_path_ = cache_path;

    render_proc_ = new QProcess(this);
    QProcess* proc = render_proc_;
    connect(proc, &QProcess::finished, this,
            [this, proc, doc_id, cache_path](int exit_code, QProcess::ExitStatus exit_status) {
                const QByteArray png_bytes = proc->readAllStandardOutput();
                if (render_proc_ == proc) {
                    render_proc_ = nullptr;
                }
                proc->deleteLater();

                if (doc_id != active_doc_id_) {
                    return;
                }

                QPixmap rendered;
                if (exit_status == QProcess::NormalExit && exit_code == 0 &&
                    rendered.loadFromData(png_bytes, "PNG")) {
                    QDir().mkpath(thumbnail_cache_dir());
                    QFile out(cache_path);
                    if (out.open(QIODevice::WriteOnly)) {
                        out.write(png_bytes);
                    }
                    full_pixmap_ = rendered;
                    update_scaled_pixmap();
                    caption_label_->setText(QStringLiteral("Page 1  (click to open)"));
                } else {
                    full_pixmap_ = QPixmap();
                    show_placeholder(QStringLiteral("Preview unavailable"));
                    caption_label_->setText(QStringLiteral("Page 1 unavailable"));
                }
            });

    connect(proc, &QProcess::errorOccurred, this, [this, proc, doc_id](QProcess::ProcessError) {
        if (render_proc_ == proc) {
            render_proc_ = nullptr;
        }
        proc->deleteLater();
        if (doc_id == active_doc_id_) {
            full_pixmap_ = QPixmap();
            show_placeholder(QStringLiteral("pdftoppm unavailable"));
            caption_label_->setText(QStringLiteral("Preview unavailable"));
        }
    });

    proc->start(QStringLiteral("pdftoppm"),
                {QStringLiteral("-png"), QStringLiteral("-singlefile"), QStringLiteral("-f"),
                 QStringLiteral("1"), QStringLiteral("-l"), QStringLiteral("1"),
                 QStringLiteral("-scale-to"), QStringLiteral("720"), resolved});
}

void PdfThumbnailWidget::cancel_render(bool deleting) {
    if (render_proc_ == nullptr) {
        return;
    }
    QProcess* proc = render_proc_;
    render_proc_ = nullptr;
    in_flight_doc_id_.clear();
    in_flight_cache_path_.clear();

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

void PdfThumbnailWidget::update_scaled_pixmap() {
    if (full_pixmap_.isNull()) {
        return;
    }
    const QSize target = image_label_->contentsRect().size();
    if (target.width() <= 4 || target.height() <= 4) {
        return;
    }
    const qreal dpr = std::max<qreal>(1.0, devicePixelRatioF());
    const QSize phys_target(static_cast<int>(target.width() * dpr),
                            static_cast<int>(target.height() * dpr));
    QPixmap scaled = full_pixmap_.scaled(phys_target, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    scaled.setDevicePixelRatio(dpr);
    image_label_->setText(QString());
    image_label_->setPixmap(scaled);
}

void PdfThumbnailWidget::show_placeholder(const QString& text) {
    image_label_->setPixmap(QPixmap());
    image_label_->setText(text);
}

void PdfThumbnailWidget::resizeEvent(QResizeEvent* event) {
    QFrame::resizeEvent(event);
    update_scaled_pixmap();
}

void PdfThumbnailWidget::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton && has_valid_pdf_) {
        emit activated();
        event->accept();
        return;
    }
    QFrame::mousePressEvent(event);
}

}  // namespace mouse
