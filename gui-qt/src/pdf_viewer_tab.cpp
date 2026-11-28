#include "pdf_viewer_tab.hpp"

#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QFont>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <algorithm>
#include <array>
#include <cmath>

#ifdef MOUSE_HAS_QT_PDF
#include <QPdfDocument>
#include <QPdfLink>
#include <QPdfPageNavigator>
#include <QPdfSearchModel>
#include <QPdfView>
#else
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

}  // namespace

PdfViewerTab::PdfViewerTab(QString doc_id,
                           QString title,
                           QString file_path,
                           QWidget* parent)
    : QWidget(parent),
      doc_id_(std::move(doc_id)),
      title_(std::move(title)),
      resolved_path_(expand_home_path(file_path)),
      file_path_(std::move(file_path)) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 6, 0, 0);
    layout->setSpacing(6);

    auto* toolbar = new QWidget(this);
    setup_toolbar(toolbar);
    layout->addWidget(toolbar);

    find_bar_ = new QWidget(this);
    setup_find_bar(find_bar_);
    find_bar_->hide();
    layout->addWidget(find_bar_);

    find_timer_ = new QTimer(this);
    find_timer_->setSingleShot(true);
    find_timer_->setInterval(150);
    connect(find_timer_, &QTimer::timeout, this, &PdfViewerTab::run_find);

#ifdef MOUSE_HAS_QT_PDF
    pdf_doc_ = new QPdfDocument(this);
    pdf_view_ = new QPdfView(this);
    pdf_view_->setDocument(pdf_doc_);
    pdf_view_->setPageMode(QPdfView::PageMode::MultiPage);
    pdf_view_->setZoomMode(QPdfView::ZoomMode::FitToWidth);
    pdf_view_->viewport()->installEventFilter(this);

    search_model_ = new QPdfSearchModel(this);
    search_model_->setDocument(pdf_doc_);
    pdf_view_->setSearchModel(search_model_);

    auto on_search_changed = [this]() {
        const int total = search_model_->rowCount(QModelIndex{});
        if (total > 0 && search_result_idx_ < 0) {
            jump_to_search_result(0);
        } else {
            update_find_status();
        }
    };
    connect(search_model_, &QAbstractItemModel::modelReset, this, on_search_changed);
    connect(search_model_, &QAbstractItemModel::rowsInserted, this, on_search_changed);
    connect(search_model_, &QAbstractItemModel::rowsRemoved, this, on_search_changed);

    layout->addWidget(pdf_view_, 1);

    connect(pdf_doc_, &QPdfDocument::statusChanged, this, [this](QPdfDocument::Status st) {
        if (st == QPdfDocument::Status::Ready) {
            page_count_ = std::max(1, pdf_doc_->pageCount());
            current_page_ = 1;
            update_nav_state();
        } else if (st == QPdfDocument::Status::Error) {
            emit status_message(
                QStringLiteral("Failed to load PDF: %1").arg(resolved_path_));
        }
    });

    if (auto* nav = pdf_view_->pageNavigator()) {
        connect(nav, &QPdfPageNavigator::currentPageChanged, this, [this](int zero_page) {
            current_page_ = std::clamp(zero_page + 1, 1, page_count_);
            update_nav_state();
        });
    }

    pdf_doc_->load(resolved_path_);
#else
    scroll_area_ = new QScrollArea(this);
    scroll_area_->setObjectName(QStringLiteral("pdfThumbnailFrame"));
    scroll_area_->setWidgetResizable(true);
    scroll_area_->setAlignment(Qt::AlignCenter);
    scroll_area_->viewport()->installEventFilter(this);

    page_label_ = new QLabel(scroll_area_);
    page_label_->setObjectName(QStringLiteral("pdfThumbnailImage"));
    page_label_->setAlignment(Qt::AlignCenter);
    page_label_->setText(QStringLiteral("Rendering page 1..."));
    scroll_area_->setWidget(page_label_);
    layout->addWidget(scroll_area_, 1);

    if (resolved_path_.isEmpty() || !QFileInfo::exists(resolved_path_)) {
        page_label_->setText(QStringLiteral("File not found:\n%1").arg(resolved_path_));
    } else {
        probe_page_count();
        render_current_page();
    }
#endif

    update_nav_state();
    update_zoom_label();
}

PdfViewerTab::~PdfViewerTab() {
#ifndef MOUSE_HAS_QT_PDF
    cancel_processes(true);
#endif
}

bool PdfViewerTab::is_find_bar_visible() const noexcept {
    return find_bar_ != nullptr && find_bar_->isVisible();
}

void PdfViewerTab::setup_toolbar(QWidget* parent_bar) {
    auto* row = new QHBoxLayout(parent_bar);
    row->setContentsMargins(4, 0, 4, 0);
    row->setSpacing(6);

    prev_btn_ = new QPushButton(QStringLiteral("Prev"), parent_bar);
    page_spin_ = new QSpinBox(parent_bar);
    page_spin_->setRange(1, 1);
    page_spin_->setValue(1);
    page_total_label_ = new QLabel(QStringLiteral("/ 1"), parent_bar);
    next_btn_ = new QPushButton(QStringLiteral("Next"), parent_bar);

    zoom_out_btn_ = new QPushButton(QStringLiteral("-"), parent_bar);
    zoom_label_ = new QLabel(QStringLiteral("Fit Width"), parent_bar);
    zoom_in_btn_ = new QPushButton(QStringLiteral("+"), parent_bar);
    fit_width_btn_ = new QPushButton(QStringLiteral("Fit Width"), parent_bar);
    find_btn_ = new QPushButton(QStringLiteral("Find"), parent_bar);
    find_btn_->setToolTip(QStringLiteral("Find in PDF (Ctrl+F)"));
    open_external_btn_ = new QPushButton(QStringLiteral("Open External"), parent_bar);

    const std::array<QPushButton*, 7> btns{{
        prev_btn_,
        next_btn_,
        zoom_out_btn_,
        zoom_in_btn_,
        fit_width_btn_,
        find_btn_,
        open_external_btn_,
    }};
    for (QPushButton* b : btns) {
        b->setObjectName(QStringLiteral("detailsActionButton"));
        b->setFocusPolicy(Qt::NoFocus);
    }

    row->addWidget(prev_btn_);
    row->addWidget(page_spin_);
    row->addWidget(page_total_label_);
    row->addWidget(next_btn_);
    row->addSpacing(10);
    row->addWidget(zoom_out_btn_);
    row->addWidget(zoom_label_);
    row->addWidget(zoom_in_btn_);
    row->addWidget(fit_width_btn_);
    row->addSpacing(6);
    row->addWidget(find_btn_);
    row->addStretch(1);
    row->addWidget(open_external_btn_);

    connect(prev_btn_, &QPushButton::clicked, this, [this]() {
        go_to_page(current_page_ - 1);
    });
    connect(next_btn_, &QPushButton::clicked, this, [this]() {
        go_to_page(current_page_ + 1);
    });
    connect(page_spin_, &QSpinBox::valueChanged, this, [this](int val) {
        go_to_page(val);
    });
    connect(zoom_out_btn_, &QPushButton::clicked, this, &PdfViewerTab::zoom_out);
    connect(zoom_in_btn_, &QPushButton::clicked, this, &PdfViewerTab::zoom_in);
    connect(fit_width_btn_, &QPushButton::clicked, this, &PdfViewerTab::reset_zoom);
    connect(find_btn_, &QPushButton::clicked, this, &PdfViewerTab::open_find_bar);
    connect(open_external_btn_, &QPushButton::clicked, this, [this]() {
        emit open_external_requested(file_path_);
    });
}

void PdfViewerTab::setup_find_bar(QWidget* parent_bar) {
    auto* row = new QHBoxLayout(parent_bar);
    row->setContentsMargins(4, 0, 4, 0);
    row->setSpacing(6);

    find_edit_ = new QLineEdit(parent_bar);
    find_edit_->setClearButtonEnabled(true);
    find_edit_->setPlaceholderText(
        QStringLiteral("Find in PDF...  [Enter: next, Shift+Enter: prev, Esc: close]"));
    find_edit_->installEventFilter(this);

    find_prev_btn_ = new QPushButton(QStringLiteral("Prev"), parent_bar);
    find_next_btn_ = new QPushButton(QStringLiteral("Next"), parent_bar);
    find_status_label_ = new QLabel(QStringLiteral("0 matches"), parent_bar);
    find_close_btn_ = new QPushButton(QStringLiteral("Close"), parent_bar);

    for (QPushButton* b : {find_prev_btn_, find_next_btn_, find_close_btn_}) {
        b->setObjectName(QStringLiteral("detailsActionButton"));
        b->setFocusPolicy(Qt::NoFocus);
    }

    row->addWidget(find_edit_, 1);
    row->addWidget(find_prev_btn_);
    row->addWidget(find_next_btn_);
    row->addWidget(find_status_label_);
    row->addWidget(find_close_btn_);

    connect(find_edit_, &QLineEdit::textChanged, this, [this]() { find_timer_->start(); });
    connect(find_prev_btn_, &QPushButton::clicked, this, &PdfViewerTab::find_prev);
    connect(find_next_btn_, &QPushButton::clicked, this, &PdfViewerTab::find_next);
    connect(find_close_btn_, &QPushButton::clicked, this, &PdfViewerTab::close_find_bar);
}

bool PdfViewerTab::eventFilter(QObject* watched, QEvent* event) {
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
    } else if (event->type() == QEvent::KeyPress && watched == find_edit_) {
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
    find_bar_->hide();
#ifdef MOUSE_HAS_QT_PDF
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

void PdfViewerTab::run_find() {
    const QString query = find_edit_->text();
#ifdef MOUSE_HAS_QT_PDF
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
    if (!matching_pages_.empty()) {
        match_page_idx_ = 0;
        go_to_page(matching_pages_[0]);
    }
    update_find_status();
#endif
}

void PdfViewerTab::find_next() {
#ifdef MOUSE_HAS_QT_PDF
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
#ifdef MOUSE_HAS_QT_PDF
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
#ifdef MOUSE_HAS_QT_PDF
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

#ifdef MOUSE_HAS_QT_PDF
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
#endif

void PdfViewerTab::go_to_page(int one_based_page) {
    const int clamped = std::clamp(one_based_page, 1, std::max(1, page_count_));
    if (clamped == current_page_) {
        return;
    }
    current_page_ = clamped;
    update_nav_state();

#ifdef MOUSE_HAS_QT_PDF
    if (auto* nav = pdf_view_->pageNavigator()) {
        nav->jump(current_page_ - 1, QPointF{});
    }
#else
    render_current_page();
#endif
}

void PdfViewerTab::zoom_in() {
    if (fit_width_) {
#ifdef MOUSE_HAS_QT_PDF
        zoom_factor_ = std::max(0.5, pdf_view_->zoomFactor());
#else
        zoom_factor_ = 1.0;
#endif
    }
    fit_width_ = false;
    zoom_factor_ = std::clamp(zoom_factor_ * 1.15, 0.25, 4.0);
#ifdef MOUSE_HAS_QT_PDF
    pdf_view_->setZoomMode(QPdfView::ZoomMode::Custom);
    pdf_view_->setZoomFactor(zoom_factor_);
#else
    render_current_page();
#endif
    update_zoom_label();
}

void PdfViewerTab::zoom_out() {
    if (fit_width_) {
#ifdef MOUSE_HAS_QT_PDF
        zoom_factor_ = std::max(0.5, pdf_view_->zoomFactor());
#else
        zoom_factor_ = 1.0;
#endif
    }
    fit_width_ = false;
    zoom_factor_ = std::clamp(zoom_factor_ / 1.15, 0.25, 4.0);
#ifdef MOUSE_HAS_QT_PDF
    pdf_view_->setZoomMode(QPdfView::ZoomMode::Custom);
    pdf_view_->setZoomFactor(zoom_factor_);
#else
    render_current_page();
#endif
    update_zoom_label();
}

void PdfViewerTab::reset_zoom() {
    fit_width_ = true;
    zoom_factor_ = 1.0;
#ifdef MOUSE_HAS_QT_PDF
    pdf_view_->setZoomMode(QPdfView::ZoomMode::FitToWidth);
#else
    update_fallback_pixmap();
#endif
    update_zoom_label();
}

void PdfViewerTab::apply_ui_font(const QFont& base_font) {
    setFont(base_font);
    for (QPushButton* b : findChildren<QPushButton*>()) {
        b->setFont(base_font);
    }
    for (QLabel* l : findChildren<QLabel*>()) {
        l->setFont(base_font);
    }
    if (page_spin_ != nullptr) {
        page_spin_->setFont(base_font);
    }
    if (find_edit_ != nullptr) {
        find_edit_->setFont(base_font);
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

void PdfViewerTab::update_zoom_label() {
    if (zoom_label_ == nullptr) {
        return;
    }
    if (fit_width_) {
        zoom_label_->setText(QStringLiteral("Fit Width"));
    } else {
        const int pct = static_cast<int>(std::lround(zoom_factor_ * 100.0));
        zoom_label_->setText(QStringLiteral("%1%").arg(pct));
    }
}

void PdfViewerTab::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
#ifndef MOUSE_HAS_QT_PDF
    if (fit_width_) {
        update_fallback_pixmap();
    }
#endif
}

#ifndef MOUSE_HAS_QT_PDF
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
    const int dpi = fit_width_ ? 150
                               : std::clamp(static_cast<int>(std::lround(150.0 * zoom_factor_)),
                                            72, 300);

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
    if (fit_width_) {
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

}  // namespace mouse
