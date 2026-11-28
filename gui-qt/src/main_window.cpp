#include "main_window.hpp"

#include "paper_details_widget.hpp"
#include "paper_table_model.hpp"
#include "pdf_thumbnail_widget.hpp"
#include "pdf_viewer_tab.hpp"
#include "theme.hpp"

#include <QActionGroup>
#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QFontMetrics>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMoveEvent>
#include <QPushButton>
#include <QResizeEvent>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QStatusBar>
#include <QTabBar>
#include <QTabWidget>
#include <QTableView>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <QWidgetAction>
#include <algorithm>
#include <chrono>

namespace mouse {

namespace {

constexpr std::array<int, 4> kPersistentColumns{{
    PaperTableModel::ColYear,
    PaperTableModel::ColAuthors,
    PaperTableModel::ColTitle,
    PaperTableModel::ColVenue,
}};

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

[[nodiscard]] QString format_zoom_badge(int zoom_level) {
    if (zoom_level == 0) {
        return QStringLiteral("Normal");
    }
    if (zoom_level > 0) {
        return QStringLiteral("+%1").arg(zoom_level);
    }
    return QString::number(zoom_level);
}

[[nodiscard]] QString truncate_for_banner(const QString& title) {
    if (title.size() <= 80) {
        return title;
    }
    return title.left(77) + QStringLiteral("...");
}

[[nodiscard]] QString format_tab_title(const QString& title) {
    const QString clean = title.simplified();
    if (clean.isEmpty()) {
        return QStringLiteral("PDF");
    }
    if (clean.size() <= 28) {
        return clean;
    }
    return clean.left(25) + QStringLiteral("...");
}

}  // namespace

MainWindow::MainWindow(std::filesystem::path db_path,
                       std::filesystem::path settings_path,
                       AppSettings settings,
                       QWidget* parent)
    : QMainWindow(parent),
      db_path_(std::move(db_path)),
      settings_path_(std::move(settings_path)),
      settings_(std::move(settings)) {
    setup_ui();
    setup_menu_bar();
    setup_shortcuts();
    apply_zoom(false);
    restore_layout();
    reload_database();
}

void MainWindow::setup_ui() {
    setWindowTitle(QStringLiteral("Mouse"));

    const double app_pt = QApplication::font().pointSizeF();
    base_font_pt_ = (app_pt > 0.0) ? app_pt : 10.0;

    workspace_tabs_ = new QTabWidget(this);
    workspace_tabs_->setTabsClosable(true);
    workspace_tabs_->setDocumentMode(true);
    setCentralWidget(workspace_tabs_);

    library_page_ = new QWidget(workspace_tabs_);
    auto* layout = new QVBoxLayout(library_page_);
    layout->setContentsMargins(8, 8, 8, 4);
    layout->setSpacing(6);

    auto* search_row = new QHBoxLayout();
    search_row->setSpacing(4);

    search_edit_ = new QLineEdit(library_page_);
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
        auto* btn = new QToolButton(library_page_);
        btn->setText(QString::fromLatin1(scope.label));
        btn->setToolTip(QStringLiteral("Search %1 (Click: solo, Ctrl+Click: toggle, %2)")
                            .arg(scope.label, scope.shortcut_hint));
        btn->setCheckable(true);
        btn->setAutoRaise(false);
        btn->setFocusPolicy(Qt::NoFocus);
        btn->setObjectName(QStringLiteral("scopeButton"));

        const SearchField field = scope.field;
        connect(btn, &QToolButton::clicked, this,
                [this, field]() { on_scope_button_clicked(field); });

        scope_buttons_[i] = ScopeButton{field, btn};
        search_row->addWidget(btn);
    }
    sync_scope_buttons();

    relation_banner_ = new QFrame(library_page_);
    relation_banner_->setObjectName(QStringLiteral("relationBanner"));
    auto* banner_layout = new QHBoxLayout(relation_banner_);
    banner_layout->setContentsMargins(10, 4, 6, 4);
    banner_layout->setSpacing(8);

    relation_label_ = new QLabel(relation_banner_);
    relation_label_->setObjectName(QStringLiteral("relationBannerLabel"));
    relation_label_->setWordWrap(false);

    relation_clear_btn_ = new QPushButton(QStringLiteral("Clear (Esc)"), relation_banner_);
    relation_clear_btn_->setObjectName(QStringLiteral("detailsActionButton"));
    relation_clear_btn_->setFocusPolicy(Qt::NoFocus);
    connect(relation_clear_btn_, &QPushButton::clicked, this, &MainWindow::clear_relation_mode);

    banner_layout->addWidget(relation_label_, 1);
    banner_layout->addWidget(relation_clear_btn_);
    relation_banner_->hide();

    main_splitter_ = new QSplitter(Qt::Horizontal, library_page_);

    model_ = new PaperTableModel(this);

    table_view_ = new QTableView(main_splitter_);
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
    header->setSectionResizeMode(PaperTableModel::ColSimilarity, QHeaderView::Interactive);
    header->setSectionResizeMode(PaperTableModel::ColYear, QHeaderView::Interactive);
    header->setSectionResizeMode(PaperTableModel::ColAuthors, QHeaderView::Interactive);
    header->setSectionResizeMode(PaperTableModel::ColTitle, QHeaderView::Interactive);
    header->setSectionResizeMode(PaperTableModel::ColVenue, QHeaderView::Interactive);
    header->setStretchLastSection(true);
    table_view_->setColumnWidth(PaperTableModel::ColSimilarity, 76);
    table_view_->setColumnHidden(PaperTableModel::ColSimilarity, true);
    table_view_->setColumnWidth(PaperTableModel::ColYear, 72);
    table_view_->setColumnWidth(PaperTableModel::ColAuthors, 180);
    table_view_->setColumnWidth(PaperTableModel::ColTitle, 440);
    table_view_->setColumnWidth(PaperTableModel::ColVenue, 140);
    header->setSortIndicatorShown(false);

    right_splitter_ = new QSplitter(Qt::Vertical, main_splitter_);

    inspector_tabs_ = new QTabWidget(right_splitter_);
    details_widget_ = new PaperDetailsWidget(inspector_tabs_);
    inspector_tabs_->addTab(details_widget_, QStringLiteral("Details"));

    thumbnail_widget_ = new PdfThumbnailWidget(right_splitter_);

    right_splitter_->addWidget(inspector_tabs_);
    right_splitter_->addWidget(thumbnail_widget_);
    right_splitter_->setStretchFactor(0, 1);
    right_splitter_->setStretchFactor(1, 0);
    right_splitter_->setSizes({370, 360});

    main_splitter_->addWidget(table_view_);
    main_splitter_->addWidget(right_splitter_);
    main_splitter_->setStretchFactor(0, 1);
    main_splitter_->setStretchFactor(1, 0);
    main_splitter_->setSizes({860, 410});

    layout->addLayout(search_row);
    layout->addWidget(relation_banner_);
    layout->addWidget(main_splitter_, 1);

    workspace_tabs_->addTab(library_page_, QStringLiteral("Library"));
    workspace_tabs_->tabBar()->setTabButton(0, QTabBar::RightSide, nullptr);
    workspace_tabs_->tabBar()->setTabButton(0, QTabBar::LeftSide, nullptr);
    connect(workspace_tabs_, &QTabWidget::tabCloseRequested, this, &MainWindow::close_tab);

    search_timer_ = new QTimer(this);
    search_timer_->setSingleShot(true);
    search_timer_->setInterval(120);

    layout_save_timer_ = new QTimer(this);
    layout_save_timer_->setSingleShot(true);
    layout_save_timer_->setInterval(400);
    connect(layout_save_timer_, &QTimer::timeout, this, [this]() {
        capture_layout_into_settings();
        persist_settings();
    });

    connect(header, &QHeaderView::sectionResized, this,
            [this](int logical_index, int, int) {
                if (logical_index != PaperTableModel::ColSimilarity) {
                    schedule_layout_save();
                }
            });
    connect(main_splitter_, &QSplitter::splitterMoved, this,
            [this](int, int) { schedule_layout_save(); });
    connect(right_splitter_, &QSplitter::splitterMoved, this,
            [this](int, int) { schedule_layout_save(); });

    connect(search_edit_, &QLineEdit::textEdited, this, [this](const QString&) {
        if (relation_mode_ != RelationMode::None) {
            relation_mode_ = RelationMode::None;
            relation_anchor_id_.clear();
            relation_anchor_title_.clear();
            relation_banner_->hide();
            table_view_->setColumnHidden(PaperTableModel::ColSimilarity, true);
        }
        search_timer_->start();
    });
    connect(search_timer_, &QTimer::timeout, this, &MainWindow::run_query);
    connect(search_edit_, &QLineEdit::returnPressed, this, [this]() {
        search_timer_->stop();
        if (relation_mode_ != RelationMode::None) {
            relation_mode_ = RelationMode::None;
            relation_anchor_id_.clear();
            relation_anchor_title_.clear();
            relation_banner_->hide();
            table_view_->setColumnHidden(PaperTableModel::ColSimilarity, true);
        }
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
    connect(details_widget_, &PaperDetailsWidget::find_similar_requested, this,
            [this]() { show_similar_for_row(selected_row()); });
    connect(details_widget_, &PaperDetailsWidget::find_references_requested, this,
            [this]() { show_references_for_row(selected_row()); });
    connect(details_widget_, &PaperDetailsWidget::find_cited_by_requested, this,
            [this]() { show_cited_by_for_row(selected_row()); });
    connect(details_widget_, &PaperDetailsWidget::status_message, this,
            [this](const QString& msg) { statusBar()->showMessage(msg, 2500); });
    connect(table_view_, &QTableView::customContextMenuRequested, this,
            &MainWindow::show_context_menu);
    connect(header, &QHeaderView::sectionClicked, this,
            [header](int) { header->setSortIndicatorShown(true); });

    search_edit_->setFocus();
}

void MainWindow::setup_menu_bar() {
    file_menu_ = menuBar()->addMenu(QStringLiteral("&File"));

    QAction* open_act = file_menu_->addAction(QStringLiteral("Open Selected PDF"));
    connect(open_act, &QAction::triggered, this, &MainWindow::open_selected_paper);

    QAction* open_ext_act =
        file_menu_->addAction(QStringLiteral("Open Selected in External Viewer"));
    connect(open_ext_act, &QAction::triggered, this,
            [this]() { open_paper_external(selected_row()); });

    QAction* close_tab_act = file_menu_->addAction(QStringLiteral("Close Current Tab"));
    close_tab_act->setShortcut(QKeySequence(QStringLiteral("Ctrl+W")));
    connect(close_tab_act, &QAction::triggered, this, &MainWindow::close_current_tab);

    file_menu_->addSeparator();

    QAction* reload_act = file_menu_->addAction(QStringLiteral("Reload Database"));
    reload_act->setShortcuts(
        {QKeySequence(QStringLiteral("Ctrl+R")), QKeySequence(Qt::Key_F5)});
    connect(reload_act, &QAction::triggered, this, &MainWindow::reload_database);

    file_menu_->addSeparator();

    QAction* quit_act = file_menu_->addAction(QStringLiteral("Quit"));
    quit_act->setShortcut(QKeySequence(QStringLiteral("Ctrl+Q")));
    connect(quit_act, &QAction::triggered, this, &QWidget::close);

    settings_menu_ = menuBar()->addMenu(QStringLiteral("&Settings"));

    QAction* theme_hdr = settings_menu_->addAction(QStringLiteral("Theme"));
    theme_hdr->setEnabled(false);

    auto* theme_group = new QActionGroup(settings_menu_);
    theme_group->setExclusive(true);

    struct ThemeDef {
        ThemeMode mode;
        const char* label;
    };
    constexpr std::array<ThemeDef, 3> kThemes{{
        {ThemeMode::Dark, "Dark"},
        {ThemeMode::Light, "Light"},
        {ThemeMode::System, "System"},
    }};

    for (std::size_t i = 0; i < kThemes.size(); ++i) {
        QAction* act = settings_menu_->addAction(QString::fromLatin1(kThemes[i].label));
        act->setCheckable(true);
        act->setChecked(settings_.theme == kThemes[i].mode);
        theme_group->addAction(act);
        theme_actions_[i] = act;

        const ThemeMode mode = kThemes[i].mode;
        connect(act, &QAction::triggered, this, [this, mode]() { set_theme_mode(mode); });
    }

    settings_menu_->addSeparator();

    QAction* open_mode_hdr = settings_menu_->addAction(QStringLiteral("PDF Open Default"));
    open_mode_hdr->setEnabled(false);

    auto* open_mode_group = new QActionGroup(settings_menu_);
    open_mode_group->setExclusive(true);

    struct OpenModeDef {
        PdfOpenMode mode;
        const char* label;
    };
    constexpr std::array<OpenModeDef, 2> kOpenModes{{
        {PdfOpenMode::InApp, "Open in New Tab (In-App)"},
        {PdfOpenMode::External, "Open in External Viewer"},
    }};

    for (std::size_t i = 0; i < kOpenModes.size(); ++i) {
        QAction* act = settings_menu_->addAction(QString::fromLatin1(kOpenModes[i].label));
        act->setCheckable(true);
        act->setChecked(settings_.pdf_open_mode == kOpenModes[i].mode);
        open_mode_group->addAction(act);
        pdf_open_actions_[i] = act;

        const PdfOpenMode mode = kOpenModes[i].mode;
        connect(act, &QAction::triggered, this, [this, mode]() { set_pdf_open_mode(mode); });
    }

    settings_menu_->addSeparator();

    auto* zoom_row = new QWidget(settings_menu_);
    zoom_row->setObjectName(QStringLiteral("settingsZoomRow"));
    auto* zoom_layout = new QHBoxLayout(zoom_row);
    zoom_layout->setContentsMargins(12, 4, 12, 4);
    zoom_layout->setSpacing(8);

    zoom_menu_label_ = new QLabel(QStringLiteral("Zoom level:"), zoom_row);
    zoom_spin_ = new QSpinBox(zoom_row);
    zoom_spin_->setRange(AppSettings::kMinZoomLevel, AppSettings::kMaxZoomLevel);
    zoom_spin_->setValue(settings_.zoom_level);
    zoom_spin_->setToolTip(QStringLiteral("0 = factory normal; +3 = 3 steps larger"));

    zoom_layout->addWidget(zoom_menu_label_);
    zoom_layout->addWidget(zoom_spin_);

    auto* zoom_action = new QWidgetAction(settings_menu_);
    zoom_action->setDefaultWidget(zoom_row);
    settings_menu_->addAction(zoom_action);

    connect(zoom_spin_, &QSpinBox::valueChanged, this, [this](int val) {
        set_zoom_level(val, true);
    });

    QAction* zoom_in_act = settings_menu_->addAction(QStringLiteral("Zoom In"));
    zoom_in_act->setShortcuts(
        {QKeySequence::ZoomIn, QKeySequence(Qt::CTRL | Qt::Key_Equal)});
    connect(zoom_in_act, &QAction::triggered, this, [this]() { adjust_zoom(1); });

    QAction* zoom_out_act = settings_menu_->addAction(QStringLiteral("Zoom Out"));
    zoom_out_act->setShortcut(QKeySequence::ZoomOut);
    connect(zoom_out_act, &QAction::triggered, this, [this]() { adjust_zoom(-1); });

    QAction* reset_act = settings_menu_->addAction(QStringLiteral("Reset Zoom to Normal"));
    reset_act->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_0));
    connect(reset_act, &QAction::triggered, this, &MainWindow::reset_zoom);
}

void MainWindow::setup_shortcuts() {
    auto* focus_search = new QShortcut(QKeySequence(QStringLiteral("Ctrl+F")), this);
    connect(focus_search, &QShortcut::activated, this, [this]() {
        if (workspace_tabs_->currentIndex() > 0) {
            if (auto* pdf_tab = qobject_cast<PdfViewerTab*>(workspace_tabs_->currentWidget())) {
                pdf_tab->open_find_bar();
                return;
            }
        }
        workspace_tabs_->setCurrentIndex(0);
        search_edit_->setFocus();
        search_edit_->selectAll();
    });

    auto* esc_shortcut = new QShortcut(QKeySequence(Qt::Key_Escape), this);
    connect(esc_shortcut, &QShortcut::activated, this, [this]() {
        if (workspace_tabs_->currentIndex() > 0) {
            if (auto* pdf_tab = qobject_cast<PdfViewerTab*>(workspace_tabs_->currentWidget())) {
                if (pdf_tab->is_find_bar_visible()) {
                    pdf_tab->close_find_bar();
                }
            }
            return;
        }
        if (relation_mode_ != RelationMode::None) {
            clear_relation_mode();
        }
    });

    auto* open_settings = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_Comma), this);
    connect(open_settings, &QShortcut::activated, this, [this]() {
        if (settings_menu_ != nullptr) {
            const QRect rect = menuBar()->actionGeometry(settings_menu_->menuAction());
            settings_menu_->popup(menuBar()->mapToGlobal(rect.bottomLeft()));
        }
    });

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
            workspace_tabs_->setCurrentIndex(0);
            set_search_fields(target);
            search_edit_->setFocus();
        });
    }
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
    if (relation_mode_ == RelationMode::None && !search_edit_->text().trimmed().isEmpty()) {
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

void MainWindow::set_theme_mode(ThemeMode mode) {
    settings_.theme = mode;
    if (qApp != nullptr) {
        apply_mouse_theme(*qApp, mode);
    }

    const int idx = (mode == ThemeMode::Dark) ? 0 : (mode == ThemeMode::Light ? 1 : 2);
    if (theme_actions_[static_cast<std::size_t>(idx)] != nullptr) {
        theme_actions_[static_cast<std::size_t>(idx)]->setChecked(true);
    }

    apply_zoom(false);
    persist_settings();
    statusBar()->showMessage(
        QStringLiteral("Theme: %1").arg(theme_mode_to_string(mode)), 2000);
}

void MainWindow::set_pdf_open_mode(PdfOpenMode mode) {
    settings_.pdf_open_mode = mode;
    const std::size_t idx = (mode == PdfOpenMode::InApp) ? 0 : 1;
    if (pdf_open_actions_[idx] != nullptr) {
        pdf_open_actions_[idx]->setChecked(true);
    }
    persist_settings();
    statusBar()->showMessage(
        QStringLiteral("PDF double-click default: %1")
            .arg(mode == PdfOpenMode::InApp ? QStringLiteral("New Tab (In-App)")
                                            : QStringLiteral("External Viewer")),
        2500);
}

void MainWindow::set_zoom_level(int level, bool show_status) {
    const int clamped =
        std::clamp(level, AppSettings::kMinZoomLevel, AppSettings::kMaxZoomLevel);
    settings_.zoom_level = clamped;
    if (zoom_spin_ != nullptr) {
        const QSignalBlocker blocker(zoom_spin_);
        zoom_spin_->setValue(clamped);
    }
    apply_zoom(show_status);
    persist_settings();
}

void MainWindow::adjust_zoom(int delta_steps) {
    if (workspace_tabs_ != nullptr && workspace_tabs_->currentIndex() > 0) {
        if (auto* pdf_tab = qobject_cast<PdfViewerTab*>(workspace_tabs_->currentWidget())) {
            if (delta_steps > 0) {
                pdf_tab->zoom_in();
            } else if (delta_steps < 0) {
                pdf_tab->zoom_out();
            }
            return;
        }
    }
    set_zoom_level(settings_.zoom_level + delta_steps, true);
}

void MainWindow::reset_zoom() {
    if (workspace_tabs_ != nullptr && workspace_tabs_->currentIndex() > 0) {
        if (auto* pdf_tab = qobject_cast<PdfViewerTab*>(workspace_tabs_->currentWidget())) {
            pdf_tab->reset_zoom();
            return;
        }
    }
    set_zoom_level(AppSettings::kFactoryZoomLevel, true);
}

void MainWindow::apply_zoom(bool show_status) {
    const double pt =
        std::clamp(base_font_pt_ + static_cast<double>(settings_.zoom_level), 6.0, 28.0);
    QFont zoomed = font();
    zoomed.setPointSizeF(pt);

    setFont(zoomed);
    menuBar()->setFont(zoomed);
    if (file_menu_ != nullptr) {
        file_menu_->setFont(zoomed);
    }
    if (settings_menu_ != nullptr) {
        settings_menu_->setFont(zoomed);
    }
    if (zoom_menu_label_ != nullptr) {
        zoom_menu_label_->setFont(zoomed);
    }
    if (zoom_spin_ != nullptr) {
        zoom_spin_->setFont(zoomed);
    }
    if (workspace_tabs_ != nullptr) {
        workspace_tabs_->setFont(zoomed);
        workspace_tabs_->tabBar()->setFont(zoomed);
        for (int i = 1; i < workspace_tabs_->count(); ++i) {
            if (auto* pdf_tab = qobject_cast<PdfViewerTab*>(workspace_tabs_->widget(i))) {
                pdf_tab->apply_ui_font(zoomed);
            }
        }
    }
    search_edit_->setFont(zoomed);
    if (relation_label_ != nullptr) {
        relation_label_->setFont(zoomed);
    }
    if (relation_clear_btn_ != nullptr) {
        relation_clear_btn_->setFont(zoomed);
    }
    table_view_->setFont(zoomed);
    table_view_->horizontalHeader()->setFont(zoomed);
    statusBar()->setFont(zoomed);
    inspector_tabs_->setFont(zoomed);
    inspector_tabs_->tabBar()->setFont(zoomed);
    details_widget_->apply_font(zoomed);
    thumbnail_widget_->apply_font(zoomed);
    for (const auto& entry : scope_buttons_) {
        if (entry.button != nullptr) {
            entry.button->setFont(zoomed);
        }
    }

    const QFontMetrics fm(zoomed);
    table_view_->verticalHeader()->setDefaultSectionSize(std::max(20, fm.height() + 10));
    const int min_sim_w = std::max(72, fm.horizontalAdvance(QStringLiteral("100.0%")) + 22);
    if (table_view_->columnWidth(PaperTableModel::ColSimilarity) < min_sim_w) {
        table_view_->setColumnWidth(PaperTableModel::ColSimilarity, min_sim_w);
    }
    const int min_year_w = std::max(56, fm.horizontalAdvance(QStringLiteral("2025")) + 24);
    if (table_view_->columnWidth(PaperTableModel::ColYear) < min_year_w) {
        table_view_->setColumnWidth(PaperTableModel::ColYear, min_year_w);
    }

    if (show_status) {
        statusBar()->showMessage(
            QStringLiteral("Zoom: %1 (%2 pt)")
                .arg(format_zoom_badge(settings_.zoom_level))
                .arg(pt, 0, 'f', 0),
            1500);
    }
}

void MainWindow::restore_layout() {
    restoring_layout_ = true;

    const int w = settings_.window.width.value_or(1280);
    const int h = settings_.window.height.value_or(780);
    resize(w, h);
    if (settings_.window.x && settings_.window.y) {
        move(*settings_.window.x, *settings_.window.y);
    }

    if (settings_.column_widths.size() == kPersistentColumns.size()) {
        for (std::size_t i = 0; i < kPersistentColumns.size(); ++i) {
            table_view_->setColumnWidth(kPersistentColumns[i],
                                        std::max(32, settings_.column_widths[i]));
        }
    }

    if (settings_.main_splitter.size() == 2) {
        main_splitter_->setSizes({settings_.main_splitter[0], settings_.main_splitter[1]});
    }
    if (settings_.right_splitter.size() == 2) {
        right_splitter_->setSizes({settings_.right_splitter[0], settings_.right_splitter[1]});
    }

    restoring_layout_ = false;
}

void MainWindow::schedule_layout_save() {
    if (!restoring_layout_ && layout_save_timer_ != nullptr) {
        layout_save_timer_->start();
    }
}

void MainWindow::capture_layout_into_settings() {
    settings_.window.maximized = isMaximized();
    if (!isMaximized()) {
        if (width() >= 480 && height() >= 320) {
            settings_.window.x = pos().x();
            settings_.window.y = pos().y();
            settings_.window.width = width();
            settings_.window.height = height();
        }
    } else if (!settings_.window.width || !settings_.window.height) {
        const QRect norm = normalGeometry();
        if (norm.isValid() && norm.width() >= 480 && norm.height() >= 320) {
            settings_.window.x = norm.x();
            settings_.window.y = norm.y();
            settings_.window.width = norm.width();
            settings_.window.height = norm.height();
        }
    }

    settings_.column_widths.clear();
    settings_.column_widths.reserve(kPersistentColumns.size());
    for (int col : kPersistentColumns) {
        settings_.column_widths.push_back(std::max(32, table_view_->columnWidth(col)));
    }

    const QList<int> main_sizes = main_splitter_->sizes();
    if (main_sizes.size() == 2 && main_sizes[0] > 0 && main_sizes[1] > 0) {
        settings_.main_splitter = {main_sizes[0], main_sizes[1]};
    }

    const QList<int> right_sizes = right_splitter_->sizes();
    if (right_sizes.size() == 2 && right_sizes[0] > 0 && right_sizes[1] > 0) {
        settings_.right_splitter = {right_sizes[0], right_sizes[1]};
    }
}

void MainWindow::closeEvent(QCloseEvent* event) {
    if (layout_save_timer_ != nullptr) {
        layout_save_timer_->stop();
    }
    capture_layout_into_settings();
    persist_settings();
    QMainWindow::closeEvent(event);
}

void MainWindow::resizeEvent(QResizeEvent* event) {
    QMainWindow::resizeEvent(event);
    if (!restoring_layout_ && isVisible()) {
        schedule_layout_save();
    }
}

void MainWindow::moveEvent(QMoveEvent* event) {
    QMainWindow::moveEvent(event);
    if (!restoring_layout_ && isVisible()) {
        schedule_layout_save();
    }
}

void MainWindow::persist_settings() {
    if (!save_settings(settings_path_, settings_)) {
        statusBar()->showMessage(
            QStringLiteral("Failed to save settings to %1")
                .arg(QString::fromStdString(settings_path_.string())),
            3000);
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

void MainWindow::show_similar_for_row(int row) {
    const Paper* paper = model_->paper_at(row);
    if (paper == nullptr || !db_) {
        return;
    }

    const QString anchor_id = paper->id;
    const QString anchor_title = paper->title;

    const auto t0 = std::chrono::steady_clock::now();
    auto res = db_->find_similar(anchor_id.toUtf8().toStdString());
    const auto t1 = std::chrono::steady_clock::now();
    if (!res) {
        statusBar()->showMessage(QString::fromStdString(res.error()), 4000);
        return;
    }

    const double elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    const QString mode_tag = res->used_embeddings ? QStringLiteral("cosine embeddings")
                                                  : QStringLiteral("title lexical fallback");
    const QString banner = QStringLiteral("Similar to: %1 (%2)")
                               .arg(truncate_for_banner(anchor_title), mode_tag);
    const QString status = QStringLiteral("%1 papers ranked by %2  |  %3 ms  |  %4")
                               .arg(res->papers.size())
                               .arg(mode_tag)
                               .arg(elapsed_ms, 0, 'f', 1)
                               .arg(QString::fromStdString(db_path_.string()));

    apply_relation_results(RelationMode::Similar, anchor_id, anchor_title, std::move(res->papers),
                           res->used_embeddings, banner, status);
}

void MainWindow::show_references_for_row(int row) {
    const Paper* paper = model_->paper_at(row);
    if (paper == nullptr || !db_) {
        return;
    }

    const QString anchor_id = paper->id;
    const QString anchor_title = paper->title;

    const auto t0 = std::chrono::steady_clock::now();
    auto res = db_->find_references_in_library(anchor_id.toUtf8().toStdString());
    const auto t1 = std::chrono::steady_clock::now();
    if (!res) {
        statusBar()->showMessage(QString::fromStdString(res.error()), 4000);
        return;
    }

    const double elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    const QString banner =
        QStringLiteral("References in library (%1): %2")
            .arg(res->size())
            .arg(truncate_for_banner(anchor_title));
    const QString status = QStringLiteral("%1 references in library  |  %2 ms  |  %3")
                               .arg(res->size())
                               .arg(elapsed_ms, 0, 'f', 1)
                               .arg(QString::fromStdString(db_path_.string()));

    apply_relation_results(RelationMode::References, anchor_id, anchor_title, std::move(*res),
                           false, banner, status);
}

void MainWindow::show_cited_by_for_row(int row) {
    const Paper* paper = model_->paper_at(row);
    if (paper == nullptr || !db_) {
        return;
    }

    const QString anchor_id = paper->id;
    const QString anchor_title = paper->title;

    const auto t0 = std::chrono::steady_clock::now();
    auto res = db_->find_cited_by_in_library(anchor_id.toUtf8().toStdString());
    const auto t1 = std::chrono::steady_clock::now();
    if (!res) {
        statusBar()->showMessage(QString::fromStdString(res.error()), 4000);
        return;
    }

    const double elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    const QString banner =
        QStringLiteral("Cited by in library (%1): %2")
            .arg(res->size())
            .arg(truncate_for_banner(anchor_title));
    const QString status = QStringLiteral("%1 citing papers in library  |  %2 ms  |  %3")
                               .arg(res->size())
                               .arg(elapsed_ms, 0, 'f', 1)
                               .arg(QString::fromStdString(db_path_.string()));

    apply_relation_results(RelationMode::CitedBy, anchor_id, anchor_title, std::move(*res), false,
                           banner, status);
}

void MainWindow::apply_relation_results(RelationMode mode,
                                        const QString& anchor_id,
                                        const QString& anchor_title,
                                        std::vector<Paper> papers,
                                        bool show_similarity_col,
                                        const QString& banner_text,
                                        const QString& status_text) {
    relation_mode_ = mode;
    relation_anchor_id_ = anchor_id;
    relation_anchor_title_ = anchor_title;

    relation_label_->setText(banner_text);
    relation_banner_->show();
    table_view_->setColumnHidden(PaperTableModel::ColSimilarity, !show_similarity_col);
    table_view_->horizontalHeader()->setSortIndicatorShown(false);

    const auto count = papers.size();
    model_->set_papers(std::move(papers));
    if (count > 0) {
        table_view_->selectRow(0);
        update_inspector_for_row(0);
    } else {
        details_widget_->clear();
        thumbnail_widget_->clear();
    }

    statusBar()->showMessage(status_text);
}

void MainWindow::clear_relation_mode() {
    relation_mode_ = RelationMode::None;
    relation_anchor_id_.clear();
    relation_anchor_title_.clear();
    relation_banner_->hide();
    table_view_->setColumnHidden(PaperTableModel::ColSimilarity, true);
    run_query();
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
    relation_mode_ = RelationMode::None;
    relation_anchor_id_.clear();
    relation_anchor_title_.clear();
    relation_banner_->hide();
    table_view_->setColumnHidden(PaperTableModel::ColSimilarity, true);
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
    table_view_->setColumnHidden(PaperTableModel::ColSimilarity, true);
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
    if (settings_.pdf_open_mode == PdfOpenMode::InApp) {
        open_paper_in_tab(row);
    } else {
        open_paper_external(row);
    }
}

void MainWindow::open_paper_in_tab(int row) {
    const Paper* paper = model_->paper_at(row);
    if (paper == nullptr) {
        return;
    }

    const QString resolved = expand_home_path(paper->file_path);
    if (resolved.isEmpty() || !QFileInfo::exists(resolved)) {
        statusBar()->showMessage(QStringLiteral("File not found: %1").arg(resolved), 5000);
        return;
    }

    for (int i = 1; i < workspace_tabs_->count(); ++i) {
        if (auto* existing = qobject_cast<PdfViewerTab*>(workspace_tabs_->widget(i))) {
            if (existing->doc_id() == paper->id) {
                workspace_tabs_->setCurrentIndex(i);
                return;
            }
        }
    }

    auto* tab = new PdfViewerTab(paper->id, paper->title, paper->file_path, workspace_tabs_);
    tab->apply_ui_font(font());
    connect(tab, &PdfViewerTab::open_external_requested, this, &MainWindow::open_path_external);
    connect(tab, &PdfViewerTab::status_message, this,
            [this](const QString& msg) { statusBar()->showMessage(msg, 4000); });

    const int tab_idx = workspace_tabs_->addTab(tab, format_tab_title(paper->title));
    workspace_tabs_->setTabToolTip(tab_idx, paper->title);
    workspace_tabs_->setCurrentIndex(tab_idx);
}

void MainWindow::open_paper_external(int row) {
    const Paper* paper = model_->paper_at(row);
    if (paper == nullptr) {
        return;
    }
    open_path_external(paper->file_path);
}

void MainWindow::open_path_external(const QString& raw_path) {
    const QString resolved = expand_home_path(raw_path);
    if (resolved.isEmpty() || !QFileInfo::exists(resolved)) {
        statusBar()->showMessage(QStringLiteral("File not found: %1").arg(resolved), 5000);
        return;
    }

    if (!QDesktopServices::openUrl(QUrl::fromLocalFile(resolved))) {
        statusBar()->showMessage(QStringLiteral("Failed to launch viewer for: %1").arg(resolved),
                                 5000);
    }
}

void MainWindow::close_current_tab() {
    if (workspace_tabs_ != nullptr && workspace_tabs_->currentIndex() > 0) {
        close_tab(workspace_tabs_->currentIndex());
    }
}

void MainWindow::close_tab(int index) {
    if (workspace_tabs_ == nullptr || index <= 0 || index >= workspace_tabs_->count()) {
        return;
    }
    QWidget* w = workspace_tabs_->widget(index);
    workspace_tabs_->removeTab(index);
    if (w != nullptr) {
        w->deleteLater();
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

    int refs_count = 0;
    int cited_by_count = 0;
    if (db_) {
        auto details_res = db_->get_paper_details(paper->id.toUtf8().toStdString());
        if (details_res && details_res->has_value()) {
            refs_count = (*details_res)->in_library_references_count;
            cited_by_count = (*details_res)->in_library_cited_by_count;
        }
    }

    QMenu menu(this);
    QAction* open_tab_action = menu.addAction(QStringLiteral("Open in New Tab"));
    QAction* open_ext_action = menu.addAction(QStringLiteral("Open in External Viewer"));
    QAction* copy_path_action = menu.addAction(QStringLiteral("Copy File Path"));
    QAction* copy_title_action = menu.addAction(QStringLiteral("Copy Title"));
    menu.addSeparator();
    QAction* similar_action = menu.addAction(QStringLiteral("Find Similar Papers"));
    QAction* refs_action =
        menu.addAction(QStringLiteral("References in Library (%1)").arg(refs_count));
    refs_action->setEnabled(refs_count > 0);
    QAction* cited_by_action =
        menu.addAction(QStringLiteral("Cited By in Library (%1)").arg(cited_by_count));
    cited_by_action->setEnabled(cited_by_count > 0);

    QAction* chosen = menu.exec(table_view_->viewport()->mapToGlobal(pos));
    if (chosen == open_tab_action) {
        open_paper_in_tab(row);
    } else if (chosen == open_ext_action) {
        open_paper_external(row);
    } else if (chosen == copy_path_action) {
        QApplication::clipboard()->setText(expand_home_path(paper->file_path));
        statusBar()->showMessage(QStringLiteral("Copied file path"), 2000);
    } else if (chosen == copy_title_action) {
        QApplication::clipboard()->setText(paper->title);
        statusBar()->showMessage(QStringLiteral("Copied title"), 2000);
    } else if (chosen == similar_action) {
        show_similar_for_row(row);
    } else if (chosen == refs_action) {
        show_references_for_row(row);
    } else if (chosen == cited_by_action) {
        show_cited_by_for_row(row);
    }
}

}  // namespace mouse
