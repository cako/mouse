#include "pdf_viewer_tab.hpp"
#include "selectable_pdf_view.hpp"

#include <QAbstractItemView>
#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QFont>
#include <QGraphicsEffect>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPushButton>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QStringList>
#include <QTimer>
#include <QTransform>
#include <QTreeView>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <algorithm>
#include <array>
#include <cmath>

#ifdef MOUSE_HAS_QT_PDF
#include <QPdfBookmarkModel>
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

}  // namespace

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
        } else if (mode_ == PdfColorMode::Dark) {
            // Hue-preserving lightness inversion mapped into [24, 232] for dark reading.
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
                    const int out_r = 24 + (inv_r * 208) / 255;
                    const int out_g = 24 + (inv_g * 208) / 255;
                    const int out_b = 24 + (inv_b * 208) / 255;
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

PdfViewerTab::PdfViewerTab(QString doc_id,
                           QString title,
                           QString file_path,
                           PdfReadingState initial_state,
                           PdfColorMode initial_color_mode,
                           bool initial_outline_visible,
                           QWidget* parent)
    : QWidget(parent),
      doc_id_(std::move(doc_id)),
      title_(std::move(title)),
      resolved_path_(expand_home_path(file_path)),
      file_path_(std::move(file_path)),
      zoom_mode_(initial_state.zoom_mode),
      zoom_factor_(std::clamp(initial_state.zoom_factor, 0.25, 4.0)),
      color_mode_(initial_color_mode),
      outline_visible_(initial_outline_visible),
      pending_initial_state_(initial_state) {
    pending_initial_state_.page = std::max(1, pending_initial_state_.page);
    pending_initial_state_.zoom_factor = std::clamp(pending_initial_state_.zoom_factor, 0.25, 4.0);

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

    save_state_timer_ = new QTimer(this);
    save_state_timer_->setSingleShot(true);
    save_state_timer_->setInterval(400);
    connect(save_state_timer_, &QTimer::timeout, this, [this]() {
        emit reading_state_changed(doc_id_, reading_state());
    });

#ifdef MOUSE_HAS_QT_PDF
    pdf_doc_ = new QPdfDocument(this);
    pdf_view_ = new SelectablePdfView(this);
    pdf_view_->setDocument(pdf_doc_);
    pdf_view_->setPageMode(QPdfView::PageMode::MultiPage);
    pdf_view_->setZoomMode(QPdfView::ZoomMode::FitToWidth);
    pdf_view_->viewport()->installEventFilter(this);

    connect(pdf_view_, &SelectablePdfView::status_message, this,
            &PdfViewerTab::status_message);
    connect(pdf_view_, &SelectablePdfView::find_in_pdf_requested, this,
            &PdfViewerTab::find_and_jump);
    connect(pdf_view_, &SelectablePdfView::search_in_library_requested, this,
            &PdfViewerTab::search_in_library_requested);

    tone_effect_ = new PdfToneEffect(pdf_view_->viewport());
    pdf_view_->viewport()->setGraphicsEffect(tone_effect_);
    tone_effect_->set_mode(color_mode_);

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
            jump_to_search_result(0);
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

            if (zoom_mode_ == PdfZoomMode::Custom) {
                pdf_view_->setZoomMode(QPdfView::ZoomMode::Custom);
                pdf_view_->setZoomFactor(zoom_factor_);
            } else if (zoom_mode_ == PdfZoomMode::FitContent) {
                apply_fit_content(false);
            } else {
                pdf_view_->setZoomMode(QPdfView::ZoomMode::FitToWidth);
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
                pending_find_term_.clear();
                find_and_jump(pending);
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
                if (doc_ready_ && zoom_mode_ == PdfZoomMode::FitContent) {
                    apply_fit_content(false);
                }
                schedule_state_emit();
            }
        });
    }

    pdf_doc_->load(resolved_path_);
#else
    if (outline_btn_ != nullptr) {
        outline_btn_->setEnabled(false);
        outline_btn_->setToolTip(QStringLiteral("Outline requires Qt6 PdfWidgets"));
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
    tone_effect_->set_mode(color_mode_);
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
}

PdfViewerTab::~PdfViewerTab() {
    if (find_timer_ != nullptr) {
        find_timer_->stop();
    }
    if (save_state_timer_ != nullptr) {
        save_state_timer_->stop();
    }
#ifdef MOUSE_HAS_QT_PDF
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
#ifdef MOUSE_HAS_QT_PDF
    return pdf_view_ != nullptr && pdf_view_->has_selection();
#else
    return false;
#endif
}

QString PdfViewerTab::selected_text() const {
#ifdef MOUSE_HAS_QT_PDF
    return pdf_view_ != nullptr ? pdf_view_->selected_text() : QString();
#else
    return {};
#endif
}

void PdfViewerTab::clear_text_selection() {
#ifdef MOUSE_HAS_QT_PDF
    if (pdf_view_ != nullptr) {
        pdf_view_->clear_selection();
    }
#endif
}

void PdfViewerTab::select_current_page_text() {
#ifdef MOUSE_HAS_QT_PDF
    if (pdf_view_ != nullptr) {
        pdf_view_->select_current_page();
    }
#endif
}

PdfReadingState PdfViewerTab::reading_state() const noexcept {
    return PdfReadingState{
        std::max(1, current_page_),
        zoom_mode_,
        std::clamp(zoom_factor_, 0.25, 4.0),
    };
}

void PdfViewerTab::setup_toolbar(QWidget* parent_bar) {
    auto* row = new QHBoxLayout(parent_bar);
    row->setContentsMargins(4, 0, 4, 0);
    row->setSpacing(6);

    outline_btn_ = new QPushButton(QStringLiteral("Outline"), parent_bar);
    outline_btn_->setCheckable(true);
    outline_btn_->setChecked(outline_visible_);
    outline_btn_->setToolTip(QStringLiteral("Toggle Document Outline (Ctrl+B)"));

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
    fit_content_btn_ = new QPushButton(QStringLiteral("Fit Content"), parent_bar);
    fit_content_btn_->setToolTip(
        QStringLiteral("Zoom to crop empty PDF page margins around content"));
    tone_btn_ = new QPushButton(QStringLiteral("Tone: Normal"), parent_bar);
    tone_btn_->setToolTip(QStringLiteral("Cycle reading tone: Normal / Sepia / Dark"));
    find_btn_ = new QPushButton(QStringLiteral("Find"), parent_bar);
    find_btn_->setToolTip(QStringLiteral("Find in PDF (Ctrl+F)"));
    open_external_btn_ = new QPushButton(QStringLiteral("Open External"), parent_bar);

    const std::array<QPushButton*, 10> btns{{
        outline_btn_,
        prev_btn_,
        next_btn_,
        zoom_out_btn_,
        zoom_in_btn_,
        fit_width_btn_,
        fit_content_btn_,
        tone_btn_,
        find_btn_,
        open_external_btn_,
    }};
    for (QPushButton* b : btns) {
        b->setObjectName(QStringLiteral("detailsActionButton"));
        b->setFocusPolicy(Qt::NoFocus);
    }

    row->addWidget(outline_btn_);
    row->addSpacing(4);
    row->addWidget(prev_btn_);
    row->addWidget(page_spin_);
    row->addWidget(page_total_label_);
    row->addWidget(next_btn_);
    row->addSpacing(8);
    row->addWidget(zoom_out_btn_);
    row->addWidget(zoom_label_);
    row->addWidget(zoom_in_btn_);
    row->addWidget(fit_width_btn_);
    row->addWidget(fit_content_btn_);
    row->addSpacing(6);
    row->addWidget(tone_btn_);
    row->addWidget(find_btn_);
    row->addStretch(1);
    row->addWidget(open_external_btn_);

    connect(outline_btn_, &QPushButton::clicked, this, [this](bool checked) {
        set_outline_visible(checked);
    });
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
    connect(fit_width_btn_, &QPushButton::clicked, this, &PdfViewerTab::fit_to_width);
    connect(fit_content_btn_, &QPushButton::clicked, this, &PdfViewerTab::fit_to_content);
    connect(tone_btn_, &QPushButton::clicked, this, [this]() {
        PdfColorMode next = PdfColorMode::Normal;
        if (color_mode_ == PdfColorMode::Normal) {
            next = PdfColorMode::Sepia;
        } else if (color_mode_ == PdfColorMode::Sepia) {
            next = PdfColorMode::Dark;
        } else {
            next = PdfColorMode::Normal;
        }
        set_color_mode(next);
        emit color_mode_changed(next);
    });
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

    connect(find_edit_, &QLineEdit::textChanged, this, [this]() {
        pending_fallback_token_.clear();
        find_timer_->start();
    });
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
    pending_fallback_token_.clear();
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

void PdfViewerTab::find_and_jump(const QString& term) {
    const QString cleaned = term.simplified();
    if (cleaned.isEmpty()) {
        return;
    }
#ifdef MOUSE_HAS_QT_PDF
    if (!doc_ready_) {
        pending_find_term_ = cleaned;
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
    run_find();
}

void PdfViewerTab::set_color_mode(PdfColorMode mode) {
    color_mode_ = mode;
    if (tone_effect_ != nullptr) {
        tone_effect_->set_mode(mode);
    }
    update_tone_button();
}

void PdfViewerTab::set_outline_visible(bool visible) {
    outline_visible_ = visible;
    if (outline_btn_ != nullptr) {
        const QSignalBlocker blocker(outline_btn_);
        outline_btn_->setChecked(visible);
    }
#ifdef MOUSE_HAS_QT_PDF
    if (outline_panel_ != nullptr) {
        outline_panel_->setVisible(visible);
    }
    if (zoom_mode_ == PdfZoomMode::FitContent && doc_ready_) {
        QTimer::singleShot(0, this, [this]() { apply_fit_content(false); });
    }
#endif
    emit outline_visibility_changed(visible);
}

void PdfViewerTab::toggle_outline() {
    set_outline_visible(!outline_visible_);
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

PdfViewerTab::ContentBounds PdfViewerTab::compute_content_bounds(const QImage& img) {
    ContentBounds bounds;
    if (img.isNull() || img.width() < 16 || img.height() < 16) {
        return bounds;
    }

    const QImage gray = img.convertToFormat(QImage::Format_Grayscale8);
    const int w = gray.width();
    const int h = gray.height();
    std::vector<int> dark_counts(static_cast<std::size_t>(w), 0);

    for (int y = 0; y < h; ++y) {
        const uchar* row = gray.constScanLine(y);
        for (int x = 0; x < w; ++x) {
            if (row[x] < 245) {
                ++dark_counts[static_cast<std::size_t>(x)];
            }
        }
    }

    auto find_span = [&](int min_ink) -> std::pair<int, int> {
        int min_x = w;
        int max_x = -1;
        for (int x = 0; x < w; ++x) {
            if (dark_counts[static_cast<std::size_t>(x)] >= min_ink) {
                min_x = std::min(min_x, x);
                max_x = std::max(max_x, x);
            }
        }
        return {min_x, max_x};
    };

    auto [min_x, max_x] = find_span(2);
    if (max_x < min_x) {
        std::tie(min_x, max_x) = find_span(1);
    }
    if (max_x < min_x) {
        return bounds;
    }

    const int span_px = max_x - min_x + 1;
    if (span_px < static_cast<int>(std::lround(w * 0.12))) {
        return bounds;
    }

    const double raw_left = static_cast<double>(min_x) / static_cast<double>(w);
    const double raw_right = static_cast<double>(max_x + 1) / static_cast<double>(w);
    bounds.left_frac = std::clamp(raw_left - 0.02, 0.0, 1.0);
    bounds.right_frac = std::clamp(raw_right + 0.02, 0.0, 1.0);
    bounds.valid = (bounds.right_frac - bounds.left_frac) >= 0.15;
    return bounds;
}

#ifdef MOUSE_HAS_QT_PDF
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
#endif

void PdfViewerTab::go_to_page(int one_based_page) {
    const int clamped = std::clamp(one_based_page, 1, std::max(1, page_count_));
    if (clamped == current_page_) {
        return;
    }
    current_page_ = clamped;
    update_nav_state();
    schedule_state_emit();

#ifdef MOUSE_HAS_QT_PDF
    if (auto* nav = pdf_view_->pageNavigator()) {
        nav->jump(current_page_ - 1, QPointF{});
    }
    if (doc_ready_ && zoom_mode_ == PdfZoomMode::FitContent) {
        apply_fit_content(false);
    }
#else
    render_current_page();
#endif
}

void PdfViewerTab::zoom_in() {
    if (zoom_mode_ == PdfZoomMode::FitWidth) {
#ifdef MOUSE_HAS_QT_PDF
        zoom_factor_ = std::max(0.5, pdf_view_->zoomFactor());
#else
        zoom_factor_ = 1.0;
#endif
    }
    zoom_mode_ = PdfZoomMode::Custom;
    zoom_factor_ = std::clamp(zoom_factor_ * 1.15, 0.25, 4.0);
#ifdef MOUSE_HAS_QT_PDF
    pdf_view_->setZoomMode(QPdfView::ZoomMode::Custom);
    pdf_view_->setZoomFactor(zoom_factor_);
#else
    render_current_page();
#endif
    update_zoom_label();
    schedule_state_emit();
}

void PdfViewerTab::zoom_out() {
    if (zoom_mode_ == PdfZoomMode::FitWidth) {
#ifdef MOUSE_HAS_QT_PDF
        zoom_factor_ = std::max(0.5, pdf_view_->zoomFactor());
#else
        zoom_factor_ = 1.0;
#endif
    }
    zoom_mode_ = PdfZoomMode::Custom;
    zoom_factor_ = std::clamp(zoom_factor_ / 1.15, 0.25, 4.0);
#ifdef MOUSE_HAS_QT_PDF
    pdf_view_->setZoomMode(QPdfView::ZoomMode::Custom);
    pdf_view_->setZoomFactor(zoom_factor_);
#else
    render_current_page();
#endif
    update_zoom_label();
    schedule_state_emit();
}

void PdfViewerTab::reset_zoom() {
    fit_to_width();
}

void PdfViewerTab::fit_to_width() {
    zoom_mode_ = PdfZoomMode::FitWidth;
    zoom_factor_ = 1.0;
#ifdef MOUSE_HAS_QT_PDF
    pdf_view_->setZoomMode(QPdfView::ZoomMode::FitToWidth);
#else
    update_fallback_pixmap();
#endif
    update_zoom_label();
    schedule_state_emit();
}

void PdfViewerTab::fit_to_content() {
    apply_fit_content(true);
}

void PdfViewerTab::apply_fit_content(bool user_initiated) {
    zoom_mode_ = PdfZoomMode::FitContent;
#ifdef MOUSE_HAS_QT_PDF
    if (pdf_doc_ == nullptr || pdf_view_ == nullptr || !doc_ready_) {
        update_zoom_label();
        return;
    }

    const int zero_page = std::clamp(current_page_ - 1, 0, std::max(0, page_count_ - 1));
    const QSizeF page_pt = pdf_doc_->pagePointSize(zero_page);
    if (!page_pt.isValid() || page_pt.width() <= 1.0) {
        pdf_view_->setZoomMode(QPdfView::ZoomMode::FitToWidth);
        update_zoom_label();
        return;
    }

    const ContentBounds bounds = effective_content_bounds(zero_page);
    const int avail_w = std::max(120, pdf_view_->viewport()->width() - 24);
    const QScreen* screen = QGuiApplication::primaryScreen();
    const double dpi_x = screen ? std::max<double>(72.0, screen->logicalDotsPerInch()) : 96.0;
    const double page_w_at_1 = page_pt.width() * (dpi_x / 72.0);
    const double span = std::clamp(bounds.right_frac - bounds.left_frac, 0.35, 1.0);
    const double target_zoom = std::clamp(static_cast<double>(avail_w) / (page_w_at_1 * span), 0.25, 4.0);
    const double center = 0.5 * (bounds.left_frac + bounds.right_frac);

    const bool zoom_changed = std::abs(target_zoom - zoom_factor_) > 0.03;
    const bool center_changed = std::abs(center - last_content_center_) > 0.02;

    if (user_initiated || zoom_changed || pdf_view_->zoomMode() != QPdfView::ZoomMode::Custom) {
        zoom_factor_ = target_zoom;
        pdf_view_->setZoomMode(QPdfView::ZoomMode::Custom);
        pdf_view_->setZoomFactor(zoom_factor_);
    }

    if (user_initiated || zoom_changed || center_changed) {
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
    for (QLabel* l : findChildren<QLabel*>()) {
        l->setFont(base_font);
    }
    if (page_spin_ != nullptr) {
        page_spin_->setFont(base_font);
    }
    if (find_edit_ != nullptr) {
        find_edit_->setFont(base_font);
    }
#ifdef MOUSE_HAS_QT_PDF
    if (outline_view_ != nullptr) {
        outline_view_->setFont(base_font);
    }
#endif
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
    if (zoom_mode_ == PdfZoomMode::FitWidth) {
        zoom_label_->setText(QStringLiteral("Fit Width"));
    } else if (zoom_mode_ == PdfZoomMode::FitContent) {
#ifdef MOUSE_HAS_QT_PDF
        const int pct = static_cast<int>(std::lround(zoom_factor_ * 100.0));
        zoom_label_->setText(QStringLiteral("Fit Content (%1%)").arg(pct));
#else
        zoom_label_->setText(QStringLiteral("Fit Content"));
#endif
    } else {
        const int pct = static_cast<int>(std::lround(zoom_factor_ * 100.0));
        zoom_label_->setText(QStringLiteral("%1%").arg(pct));
    }
}

void PdfViewerTab::update_tone_button() {
    if (tone_btn_ == nullptr) {
        return;
    }
    QString label = QStringLiteral("Normal");
    if (color_mode_ == PdfColorMode::Sepia) {
        label = QStringLiteral("Sepia");
    } else if (color_mode_ == PdfColorMode::Dark) {
        label = QStringLiteral("Dark");
    }
    tone_btn_->setText(QStringLiteral("Tone: %1").arg(label));
}

void PdfViewerTab::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
#ifdef MOUSE_HAS_QT_PDF
    if (zoom_mode_ == PdfZoomMode::FitContent && doc_ready_) {
        apply_fit_content(false);
    }
#else
    if (zoom_mode_ == PdfZoomMode::FitWidth || zoom_mode_ == PdfZoomMode::FitContent) {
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
    if (zoom_mode_ == PdfZoomMode::FitContent) {
        const ContentBounds bounds = compute_content_bounds(full_pixmap_.toImage());
        QPixmap source = full_pixmap_;
        if (bounds.valid) {
            const int x0 = std::clamp(static_cast<int>(std::floor(bounds.left_frac * source.width())),
                                      0, std::max(0, source.width() - 2));
            const int cw = std::max(16, static_cast<int>(std::ceil((bounds.right_frac - bounds.left_frac) * source.width())));
            source = source.copy(x0, 0, std::min(cw, source.width() - x0), source.height());
        }
        const int avail_w = std::max(120, scroll_area_->viewport()->width() - 28);
        const int phys_w = static_cast<int>(avail_w * dpr);
        display = source.scaledToWidth(phys_w, Qt::SmoothTransformation);
    } else if (zoom_mode_ == PdfZoomMode::FitWidth) {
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
