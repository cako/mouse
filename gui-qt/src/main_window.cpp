#include "main_window.hpp"

#include "paper_details_widget.hpp"
#include "paper_table_model.hpp"
#include "pdf_thumbnail_widget.hpp"

#include <QApplication>
#include <QClipboard>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QShortcut>
#include <QSplitter>
#include <QStatusBar>
#include <QTabWidget>
#include <QTableView>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <chrono>

namespace mouse {

namespace {

[[nodiscard]] QString expand_home_path(const QString& raw_path) {
    if (raw_path.startsWith(QStringLiteral("~/"))) {
        return QDir::homePath() + raw_path.mid(1);
    }
    return raw_path;
}

[[nodiscard]] QString placeholder_for_fields(SearchField fields) {
    const std::string label = search_fields_label(fields);
    return QStringLiteral("Search %1...  [\"exact\" | Click: solo, Ctrl+Click: multi]")
        .arg(QString::fromUtf8(label.data(), static_cast<int>(label.size())));
}

}  // namespace

MainWindow::MainWindow(std::filesystem::path db_path, QWidget* parent)
    : QMainWindow(parent), db_path_(std::move(db_path)) {
    setup_ui();
    setup_shortcuts();
    reload_database();
}

void MainWindow::setup_ui() {
    setWindowTitle(QStringLiteral("Mouse"));

    const double app_pt = QApplication::font().pointSizeF();
    base_font_pt_ = (app_pt > 0.0) ? app_pt : 10.0;

    auto* central = new QWidget(this);
    auto* layout = new QVBoxLayout(central);
    layout->setContentsMargins(8, 8, 8, 4);
    layout->setSpacing(6);

    auto* search_row = new QHBoxLayout();
    search_row->setSpacing(4);

    search_edit_ = new QLineEdit(central);
    search_edit_->setClearButtonEnabled(true);
    search_edit_->setPlaceholderText(placeholder_for_fields(current_fields_));
    search_edit_->installEventFilter(this);
    search_row->addWidget(search_edit_, 1);

    struct ScopeDef {
        SearchField field;
        const char* label;
        const char* shortcut_hint;
    };
    constexpr std::array<ScopeDef, 4> kScopes{{
        {SearchField::Author, "Author", "Alt+1"},
        {SearchField::Title, "Title", "Alt+2"},
        {SearchField::Abstract, "Abstract", "Alt+3"},
        {SearchField::Text, "Text", "Alt+4"},
    }};

    for (std::size_t i = 0; i < kScopes.size(); ++i) {
        const auto& scope = kScopes[i];
        auto* btn = new QToolButton(central);
        btn->setText(QString::fromLatin1(scope.label));
        btn->setToolTip(QStringLiteral("Search %1 (Click: solo, Ctrl+Click: toggle, %2)")
                            .arg(scope.label, scope.shortcut_hint));
        btn->setCheckable(true);
        btn->setAutoRaise(false);
        btn->setFocusPolicy(Qt::NoFocus);
        btn->setStyleSheet(QStringLiteral(
            "QToolButton { padding: 3px 8px; }"
            "QToolButton:checked { font-weight: 600; }"));

        const SearchField field = scope.field;
        connect(btn, &QToolButton::clicked, this,
                [this, field]() { on_scope_button_clicked(field); });

        scope_buttons_[i] = ScopeButton{field, btn};
        search_row->addWidget(btn);
    }
    sync_scope_buttons();

    auto* main_splitter = new QSplitter(Qt::Horizontal, central);

    model_ = new PaperTableModel(this);

    table_view_ = new QTableView(main_splitter);
    table_view_->setModel(model_);
    table_view_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_view_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_view_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_view_->setAlternatingRowColors(true);
    table_view_->setShowGrid(false);
    table_view_->setWordWrap(false);
    table_view_->setSortingEnabled(true);
    table_view_->setContextMenuPolicy(Qt::CustomContextMenu);
    table_view_->verticalHeader()->setVisible(false);
    table_view_->verticalHeader()->setDefaultSectionSize(26);
    table_view_->installEventFilter(this);

    auto* header = table_view_->horizontalHeader();
    header->setSectionResizeMode(PaperTableModel::ColYear, QHeaderView::Interactive);
    header->setSectionResizeMode(PaperTableModel::ColTitle, QHeaderView::Interactive);
    header->setSectionResizeMode(PaperTableModel::ColAuthors, QHeaderView::Interactive);
    header->setSectionResizeMode(PaperTableModel::ColVenue, QHeaderView::Interactive);
    header->setStretchLastSection(true);
    table_view_->setColumnWidth(PaperTableModel::ColYear, 72);
    table_view_->setColumnWidth(PaperTableModel::ColTitle, 440);
    table_view_->setColumnWidth(PaperTableModel::ColAuthors, 180);
    table_view_->setColumnWidth(PaperTableModel::ColVenue, 140);
    header->setSortIndicatorShown(false);

    auto* right_splitter = new QSplitter(Qt::Vertical, main_splitter);

    inspector_tabs_ = new QTabWidget(right_splitter);
    details_widget_ = new PaperDetailsWidget(inspector_tabs_);
    inspector_tabs_->addTab(details_widget_, QStringLiteral("Details"));

    thumbnail_widget_ = new PdfThumbnailWidget(right_splitter);

    right_splitter->addWidget(inspector_tabs_);
    right_splitter->addWidget(thumbnail_widget_);
    right_splitter->setStretchFactor(0, 1);
    right_splitter->setStretchFactor(1, 0);
    right_splitter->setSizes({370, 360});

    main_splitter->addWidget(table_view_);
    main_splitter->addWidget(right_splitter);
    main_splitter->setStretchFactor(0, 1);
    main_splitter->setStretchFactor(1, 0);
    main_splitter->setSizes({860, 410});

    layout->addLayout(search_row);
    layout->addWidget(main_splitter, 1);
    setCentralWidget(central);

    search_timer_ = new QTimer(this);
    search_timer_->setSingleShot(true);
    search_timer_->setInterval(120);

    connect(search_edit_, &QLineEdit::textChanged, this, [this]() { search_timer_->start(); });
    connect(search_timer_, &QTimer::timeout, this, &MainWindow::run_query);
    connect(search_edit_, &QLineEdit::returnPressed, this, [this]() {
        search_timer_->stop();
        run_query();
        if (model_->rowCount() > 0) {
            table_view_->setFocus();
        }
    });
    connect(table_view_, &QTableView::doubleClicked, this,
            [this](const QModelIndex& idx) { open_paper_row(idx.row()); });
    connect(table_view_->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
            [this](const QModelIndex& current, const QModelIndex&) {
                update_inspector_for_row(current.isValid() ? current.row() : -1);
            });
    connect(thumbnail_widget_, &PdfThumbnailWidget::activated, this,
            &MainWindow::open_selected_paper);
    connect(details_widget_, &PaperDetailsWidget::open_pdf_requested, this,
            &MainWindow::open_selected_paper);
    connect(details_widget_, &PaperDetailsWidget::status_message, this,
            [this](const QString& msg) { statusBar()->showMessage(msg, 2500); });
    connect(table_view_, &QTableView::customContextMenuRequested, this,
            &MainWindow::show_context_menu);
    connect(header, &QHeaderView::sectionClicked, this,
            [header](int) { header->setSortIndicatorShown(true); });

    apply_zoom(false);
    search_edit_->setFocus();
}

void MainWindow::setup_shortcuts() {
    auto* focus_search = new QShortcut(QKeySequence(QStringLiteral("Ctrl+F")), this);
    connect(focus_search, &QShortcut::activated, this, [this]() {
        search_edit_->setFocus();
        search_edit_->selectAll();
    });

    auto* reload_ctrl_r = new QShortcut(QKeySequence(QStringLiteral("Ctrl+R")), this);
    connect(reload_ctrl_r, &QShortcut::activated, this, &MainWindow::reload_database);

    auto* reload_f5 = new QShortcut(QKeySequence(Qt::Key_F5), this);
    connect(reload_f5, &QShortcut::activated, this, &MainWindow::reload_database);

    auto* quit_shortcut = new QShortcut(QKeySequence(QStringLiteral("Ctrl+Q")), this);
    connect(quit_shortcut, &QShortcut::activated, this, &QWidget::close);

    struct ScopeShortcut {
        const char* seq;
        SearchField fields;
    };
    constexpr std::array<ScopeShortcut, 6> kScopeShortcuts{{
        {"Alt+1", SearchField::Author},
        {"Alt+2", SearchField::Title},
        {"Alt+3", SearchField::Abstract},
        {"Alt+4", SearchField::Text},
        {"Alt+5", SearchField::All},
        {"Alt+0", SearchField::DefaultFields},
    }};
    for (const auto& sc : kScopeShortcuts) {
        auto* shortcut = new QShortcut(QKeySequence(QString::fromLatin1(sc.seq)), this);
        const SearchField target = sc.fields;
        connect(shortcut, &QShortcut::activated, this, [this, target]() {
            set_search_fields(target);
            search_edit_->setFocus();
        });
    }

    auto* zoom_in = new QShortcut(QKeySequence::ZoomIn, this);
    connect(zoom_in, &QShortcut::activated, this, [this]() { adjust_zoom(1); });

    auto* zoom_in_equal = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_Equal), this);
    connect(zoom_in_equal, &QShortcut::activated, this, [this]() { adjust_zoom(1); });

    auto* zoom_out = new QShortcut(QKeySequence::ZoomOut, this);
    connect(zoom_out, &QShortcut::activated, this, [this]() { adjust_zoom(-1); });

    auto* zoom_reset = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_0), this);
    connect(zoom_reset, &QShortcut::activated, this, &MainWindow::reset_zoom);
}

void MainWindow::on_scope_button_clicked(SearchField clicked_field) {
    const bool ctrl_held = (QApplication::keyboardModifiers() & Qt::ControlModifier) != 0;
    if (ctrl_held) {
        const SearchField next = current_fields_ ^ clicked_field;
        if (any(next)) {
            set_search_fields(next);
        } else {
            sync_scope_buttons();
        }
        return;
    }

    set_search_fields(clicked_field);
}

void MainWindow::set_search_fields(SearchField fields) {
    current_fields_ = any(fields) ? fields : SearchField::DefaultFields;
    sync_scope_buttons();
    search_edit_->setPlaceholderText(placeholder_for_fields(current_fields_));
    if (!search_edit_->text().trimmed().isEmpty()) {
        search_timer_->stop();
        run_query();
    }
}

void MainWindow::sync_scope_buttons() {
    for (const auto& entry : scope_buttons_) {
        if (entry.button != nullptr) {
            entry.button->setChecked(has_field(current_fields_, entry.field));
        }
    }
}

void MainWindow::adjust_zoom(int delta_steps) {
    zoom_steps_ = std::clamp(zoom_steps_ + delta_steps, -5, 16);
    apply_zoom(true);
}

void MainWindow::reset_zoom() {
    zoom_steps_ = kDefaultZoomSteps;
    apply_zoom(true);
}

void MainWindow::apply_zoom(bool show_status) {
    const double pt = std::clamp(base_font_pt_ + static_cast<double>(zoom_steps_), 6.0, 28.0);
    QFont zoomed = font();
    zoomed.setPointSizeF(pt);

    setFont(zoomed);
    search_edit_->setFont(zoomed);
    table_view_->setFont(zoomed);
    table_view_->horizontalHeader()->setFont(zoomed);
    statusBar()->setFont(zoomed);
    inspector_tabs_->setFont(zoomed);
    details_widget_->apply_font(zoomed);
    thumbnail_widget_->setFont(zoomed);
    for (const auto& entry : scope_buttons_) {
        if (entry.button != nullptr) {
            entry.button->setFont(zoomed);
        }
    }

    const QFontMetrics fm(zoomed);
    table_view_->verticalHeader()->setDefaultSectionSize(std::max(20, fm.height() + 10));
    table_view_->setColumnWidth(PaperTableModel::ColYear,
                                std::max(72, fm.horizontalAdvance(QStringLiteral("2025")) + 24));

    if (show_status) {
        statusBar()->showMessage(QStringLiteral("Zoom: %1 pt").arg(pt, 0, 'f', 0), 1500);
    }
}

void MainWindow::update_inspector_for_row(int row) {
    const Paper* paper = model_->paper_at(row);
    if (paper == nullptr || !db_) {
        details_widget_->clear();
        thumbnail_widget_->clear();
        return;
    }

    thumbnail_widget_->set_paper(paper->id, paper->file_path);

    auto details_res = db_->get_paper_details(paper->id.toUtf8().toStdString());
    if (details_res && details_res->has_value()) {
        details_widget_->set_details(**details_res);
    } else {
        details_widget_->clear();
    }
}

bool MainWindow::eventFilter(QObject* watched, QEvent* event) {
    if (event->type() == QEvent::KeyPress) {
        const auto* key_event = static_cast<const QKeyEvent*>(event);
        if (watched == search_edit_ && key_event->key() == Qt::Key_Down) {
            if (model_->rowCount() > 0) {
                if (!table_view_->currentIndex().isValid()) {
                    table_view_->selectRow(0);
                }
                table_view_->setFocus();
                return true;
            }
        } else if (watched == table_view_ &&
                   (key_event->key() == Qt::Key_Return || key_event->key() == Qt::Key_Enter)) {
            open_selected_paper();
            return true;
        }
    }
    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::reload_database() {
    auto opened = Database::open_readonly(db_path_);
    if (!opened) {
        db_.reset();
        model_->set_papers({});
        details_widget_->clear();
        thumbnail_widget_->clear();
        statusBar()->showMessage(QString::fromStdString(opened.error()));
        return;
    }

    db_ = std::move(*opened);
    run_query();
}

void MainWindow::run_query() {
    if (!db_) {
        return;
    }

    const std::string query_utf8 = search_edit_->text().toUtf8().toStdString();
    const ParsedSearch parsed = Database::parse_search_input(query_utf8, current_fields_);

    const auto t0 = std::chrono::steady_clock::now();
    auto res = db_->search(query_utf8, current_fields_);
    const auto t1 = std::chrono::steady_clock::now();

    if (!res) {
        statusBar()->showMessage(QString::fromStdString(res.error()));
        return;
    }

    const auto count = res->size();
    const double elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    // Preserve FTS5 BM25 ranking during active search; allow manual header sorting anytime.
    table_view_->horizontalHeader()->setSortIndicatorShown(false);
    model_->set_papers(std::move(*res));
    if (count > 0) {
        table_view_->selectRow(0);
        update_inspector_for_row(0);
    } else {
        details_widget_->clear();
        thumbnail_widget_->clear();
    }

    const QString db_display = QString::fromStdString(db_path_.string());
    if (parsed.query.empty()) {
        statusBar()->showMessage(QStringLiteral("%1 papers  |  %2 ms  |  %3")
                                     .arg(count)
                                     .arg(elapsed_ms, 0, 'f', 1)
                                     .arg(db_display));
    } else {
        const std::string label = search_fields_label(parsed.fields);
        const QString field_str = QString::fromUtf8(label.data(), static_cast<int>(label.size()));
        statusBar()->showMessage(QStringLiteral("%1 matches [%2]  |  %3 ms  |  %4")
                                     .arg(count)
                                     .arg(field_str)
                                     .arg(elapsed_ms, 0, 'f', 1)
                                     .arg(db_display));
    }
}

int MainWindow::selected_row() const {
    const QModelIndex current = table_view_->currentIndex();
    return current.isValid() ? current.row() : -1;
}

void MainWindow::open_selected_paper() {
    const int row = selected_row();
    if (row >= 0) {
        open_paper_row(row);
    }
}

void MainWindow::open_paper_row(int row) {
    const Paper* paper = model_->paper_at(row);
    if (paper == nullptr) {
        return;
    }

    const QString resolved = expand_home_path(paper->file_path);
    if (resolved.isEmpty() || !QFileInfo::exists(resolved)) {
        statusBar()->showMessage(QStringLiteral("File not found: %1").arg(resolved), 5000);
        return;
    }

    if (!QDesktopServices::openUrl(QUrl::fromLocalFile(resolved))) {
        statusBar()->showMessage(QStringLiteral("Failed to launch viewer for: %1").arg(resolved),
                                 5000);
    }
}

void MainWindow::show_context_menu(const QPoint& pos) {
    const QModelIndex idx = table_view_->indexAt(pos);
    if (!idx.isValid()) {
        return;
    }
    const int row = idx.row();
    const Paper* paper = model_->paper_at(row);
    if (paper == nullptr) {
        return;
    }

    QMenu menu(this);
    QAction* open_action = menu.addAction(QStringLiteral("Open PDF"));
    QAction* copy_path_action = menu.addAction(QStringLiteral("Copy File Path"));
    QAction* copy_title_action = menu.addAction(QStringLiteral("Copy Title"));

    QAction* chosen = menu.exec(table_view_->viewport()->mapToGlobal(pos));
    if (chosen == open_action) {
        open_paper_row(row);
    } else if (chosen == copy_path_action) {
        QApplication::clipboard()->setText(expand_home_path(paper->file_path));
        statusBar()->showMessage(QStringLiteral("Copied file path"), 2000);
    } else if (chosen == copy_title_action) {
        QApplication::clipboard()->setText(paper->title);
        statusBar()->showMessage(QStringLiteral("Copied title"), 2000);
    }
}

}  // namespace mouse
