#include "settings_dialog.hpp"

#include "api_keys_dialog.hpp"
#include "link_label_settings.hpp"
#include "secret_store.hpp"
#include "theme.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFontMetrics>
#include <QFormLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QSpinBox>
#include <QStackedWidget>
#include <QVBoxLayout>
#include <algorithm>

namespace mouse {

namespace {

constexpr auto kDefaultLibraryDir = "~/Mouseion";
constexpr auto kDefaultInboxDir = "~/Mouseion/Inbox";
constexpr auto kDefaultTemplate = "{author} - {year} - {title}";

QString expand_tilde_qstring(const QString& raw) {
    if (raw == QLatin1String("~")) {
        return QDir::homePath();
    }
    if (raw.startsWith(QLatin1String("~/"))) {
        return QDir::homePath() + raw.mid(1);
    }
    return raw;
}

}  // namespace

SettingsDialog::SettingsDialog(const AppSettings& current_settings, QWidget* parent)
    : QDialog(parent), config_path_(default_config_path()) {
    setWindowTitle(QStringLiteral("Settings"));
    setMinimumSize(1034, 580);
    setup_ui(current_settings);
    load_library_config();
    update_filename_preview();
}

std::filesystem::path SettingsDialog::default_config_path() {
    const QString home = QDir::homePath();
    return std::filesystem::path(home.toStdString()) / ".mouse" / "config.json";
}

QString SettingsDialog::doi_resolver() const {
    return doi_resolver_edit_ != nullptr
               ? normalize_doi_resolver(doi_resolver_edit_->text())
               : QString::fromLatin1(AppSettings::kDefaultDoiResolver);
}

QString SettingsDialog::isbn_resolver() const {
    return isbn_resolver_edit_ != nullptr
               ? normalize_isbn_resolver(isbn_resolver_edit_->text())
               : QString::fromLatin1(AppSettings::kDefaultIsbnResolver);
}

QString SettingsDialog::search_resolver() const {
    return search_resolver_edit_ != nullptr
               ? normalize_search_resolver(search_resolver_edit_->text())
               : QString::fromLatin1(AppSettings::kDefaultSearchResolver);
}

bool SettingsDialog::resolve_non_pdf_on_double_click() const {
    return resolve_non_pdf_check_ == nullptr || resolve_non_pdf_check_->isChecked();
}

bool SettingsDialog::pdf_auto_detect_columns() const {
    return auto_detect_columns_check_ == nullptr || auto_detect_columns_check_->isChecked();
}

void SettingsDialog::setup_ui(const AppSettings& current_settings) {
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    outer->addWidget(make_dialog_title_bar(this, QStringLiteral("Settings")));

    auto* root = new QVBoxLayout();
    root->setContentsMargins(12, 12, 12, 12);
    root->setSpacing(12);
    outer->addLayout(root, 1);

    auto* body = new QHBoxLayout();
    body->setSpacing(16);

    sidebar_ = new QListWidget(this);
    sidebar_->setFixedWidth(170);
    sidebar_->addItem(QStringLiteral("Library & Inbox"));
    sidebar_->addItem(QStringLiteral("Appearance"));
    sidebar_->addItem(QStringLiteral("Reading"));
    sidebar_->addItem(QStringLiteral("Family Tree"));
    sidebar_->addItem(QStringLiteral("API Keys"));
    sidebar_->setCurrentRow(0);

    pages_ = new QStackedWidget(this);
    pages_->addWidget(build_library_page());
    pages_->addWidget(build_appearance_page(current_settings));
    pages_->addWidget(build_reading_page(current_settings));
    pages_->addWidget(build_family_tree_page(current_settings));
    pages_->addWidget(build_api_keys_page());

    connect(sidebar_, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row == static_cast<int>(SettingsPage::FamilyTree)) {
            link_label_settings_->refresh_keys();  // A key may have just been added.
        }
        pages_->setCurrentIndex(row);
    });

    body->addWidget(sidebar_);
    body->addWidget(pages_, 1);
    root->addLayout(body, 1);

    auto* footer = new QHBoxLayout();
    auto* reset_factory_btn = new QPushButton(QStringLiteral("Reset to Factory Settings"), this);
    reset_factory_btn->setToolTip(
        QStringLiteral("Reset all app preferences, reading defaults, resolvers, and saved layout "
                       "to factory defaults. Your library database, files, and API keys are kept."));
    QPointer<SettingsDialog> self(this);
    connect(reset_factory_btn, &QPushButton::clicked, this, [self]() {
        if (self.isNull()) {
            return;
        }
        const auto reply = QMessageBox::question(
            self,
            QStringLiteral("Reset to Factory Settings"),
            QStringLiteral("Reset all preferences (appearance, zoom, reading defaults, resolvers, "
                           "and saved layout/view state) to factory defaults?\n\n"
                           "Your library database, files, and API keys will not be affected."),
            QMessageBox::Reset | QMessageBox::Cancel,
            QMessageBox::Cancel);
        if (self.isNull() || reply != QMessageBox::Reset) {
            return;
        }
        self->reset_to_factory_requested_ = true;
        self->accept();
    });
    footer->addWidget(reset_factory_btn);
    footer->addStretch(1);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Close, this);
    connect(buttons, &QDialogButtonBox::accepted, this, [this]() {
        if (save_library_config() &&
            (api_keys_widget_ == nullptr || api_keys_widget_->save_pending_keys())) {
            accept();
        }
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    footer->addWidget(buttons);
    root->addLayout(footer);
}

QWidget* SettingsDialog::build_library_page() {
    auto* page = new QWidget(this);
    auto* vbox = new QVBoxLayout(page);
    vbox->setContentsMargins(0, 0, 0, 0);
    vbox->setSpacing(12);

    auto* title = new QLabel(QStringLiteral("Library & Inbox"), page);
    page_titles_.push_back(title);
    QFont tf = title->font();
    tf.setPointSizeF(tf.pointSizeF() + 2.0);
    tf.setBold(true);
    title->setFont(tf);
    vbox->addWidget(title);

    auto* desc = new QLabel(
        QStringLiteral("Shared with <code>mouse</code> CLI via <code>~/.mouse/config.json</code>. "
                       "Explicit imports copy into the library folder; files dropped into "
                       "the Inbox are moved and renamed automatically."),
        page);
    desc->setWordWrap(true);
    desc->setTextFormat(Qt::RichText);
    vbox->addWidget(desc);

    auto* form = new QFormLayout();
    form->setHorizontalSpacing(10);
    form->setVerticalSpacing(10);

    auto* lib_row = new QHBoxLayout();
    library_dir_edit_ = new QLineEdit(page);
    auto* lib_browse = new QPushButton(QStringLiteral("Browse..."), page);
    connect(lib_browse, &QPushButton::clicked, this, [this]() {
        browse_dir(library_dir_edit_, QStringLiteral("Choose Library Folder"));
    });
    lib_row->addWidget(library_dir_edit_, 1);
    lib_row->addWidget(lib_browse);
    form->addRow(QStringLiteral("Library Folder:"), lib_row);

    auto* inbox_row = new QHBoxLayout();
    inbox_dir_edit_ = new QLineEdit(page);
    auto* inbox_browse = new QPushButton(QStringLiteral("Browse..."), page);
    connect(inbox_browse, &QPushButton::clicked, this, [this]() {
        browse_dir(inbox_dir_edit_, QStringLiteral("Choose Inbox Folder"));
    });
    inbox_row->addWidget(inbox_dir_edit_, 1);
    inbox_row->addWidget(inbox_browse);
    form->addRow(QStringLiteral("Inbox Folder:"), inbox_row);

    template_edit_ = new QLineEdit(page);
    template_edit_->setPlaceholderText(QString::fromLatin1(kDefaultTemplate));
    connect(template_edit_, &QLineEdit::textChanged, this,
            &SettingsDialog::update_filename_preview);
    form->addRow(QStringLiteral("Filename Template:"), template_edit_);

    preview_label_ = new QLabel(page);
    preview_label_->setWordWrap(true);
    form->addRow(QStringLiteral("Preview:"), preview_label_);

    auto_enrich_check_ = new QCheckBox(
        QStringLiteral("Automatically enrich metadata on import / watch"), page);
    form->addRow(QString(), auto_enrich_check_);

    auto_embed_check_ = new QCheckBox(
        QStringLiteral("Generate embeddings and update topic map (uses paid API)"), page);
    form->addRow(QString(), auto_embed_check_);

    watch_inbox_check_ = new QCheckBox(
        QStringLiteral("Watch Inbox folder automatically while Mouse is open"), page);
    form->addRow(QString(), watch_inbox_check_);

    vbox->addLayout(form);
    vbox->addStretch(1);
    return page;
}

QWidget* SettingsDialog::build_appearance_page(const AppSettings& current_settings) {
    auto* page = new QWidget(this);
    auto* vbox = new QVBoxLayout(page);
    vbox->setContentsMargins(0, 0, 0, 0);
    vbox->setSpacing(12);

    auto* title = new QLabel(QStringLiteral("Appearance"), page);
    page_titles_.push_back(title);
    QFont tf = title->font();
    tf.setPointSizeF(tf.pointSizeF() + 2.0);
    tf.setBold(true);
    title->setFont(tf);
    vbox->addWidget(title);

    auto* form = new QFormLayout();
    form->setHorizontalSpacing(10);
    form->setVerticalSpacing(10);

    theme_combo_ = new QComboBox(page);
    theme_combo_->addItem(QStringLiteral("Default (Follow System)"), QStringLiteral("auto"));
    theme_combo_->addItem(QStringLiteral("System (OS Native)"), QStringLiteral("native"));
    for (const ThemeDescriptor& desc : ThemeManager::instance().available_themes()) {
        theme_combo_->addItem(desc.name, desc.id);
    }
    const QString active_id =
        current_settings.theme_id.isEmpty() ? QStringLiteral("auto") : current_settings.theme_id;
    const int theme_idx = theme_combo_->findData(active_id);
    theme_combo_->setCurrentIndex(theme_idx >= 0 ? theme_idx : 0);
    connect(theme_combo_, &QComboBox::currentIndexChanged, this, [this](int idx) {
        if (idx >= 0) {
            emit theme_id_selected(theme_combo_->itemData(idx).toString());
        }
    });

    auto* theme_row = new QHBoxLayout();
    auto* reload_btn = new QPushButton(QStringLiteral("Reload Theme Files"), page);
    connect(reload_btn, &QPushButton::clicked, this, &SettingsDialog::reload_themes_requested);
    theme_row->addWidget(theme_combo_, 1);
    theme_row->addWidget(reload_btn);
    form->addRow(QStringLiteral("Theme:"), theme_row);

    zoom_spin_ = new QSpinBox(page);
    zoom_spin_->setRange(AppSettings::kMinZoomLevel, AppSettings::kMaxZoomLevel);
    zoom_spin_->setValue(current_settings.zoom_level);
    zoom_spin_->setToolTip(QStringLiteral("0 = factory normal; +3 = 3 steps larger"));
    connect(zoom_spin_, &QSpinBox::valueChanged, this, &SettingsDialog::zoom_level_changed);

    auto* zoom_row = new QHBoxLayout();
    auto* reset_zoom_btn = new QPushButton(QStringLiteral("Reset"), page);
    connect(reset_zoom_btn, &QPushButton::clicked, this,
            [this]() { zoom_spin_->setValue(AppSettings::kFactoryZoomLevel); });
    zoom_row->addWidget(zoom_spin_);
    zoom_row->addWidget(reset_zoom_btn);
    zoom_row->addStretch(1);
    form->addRow(QStringLiteral("UI Zoom Level:"), zoom_row);

    vbox->addLayout(form);
    vbox->addStretch(1);
    return page;
}

QWidget* SettingsDialog::build_reading_page(const AppSettings& current_settings) {
    auto* page = new QWidget(this);
    auto* vbox = new QVBoxLayout(page);
    vbox->setContentsMargins(0, 0, 0, 0);
    vbox->setSpacing(12);

    auto* title = new QLabel(QStringLiteral("Reading"), page);
    page_titles_.push_back(title);
    QFont tf = title->font();
    tf.setPointSizeF(tf.pointSizeF() + 2.0);
    tf.setBold(true);
    title->setFont(tf);
    vbox->addWidget(title);

    auto* form = new QFormLayout();
    form->setHorizontalSpacing(10);
    form->setVerticalSpacing(10);

    open_mode_combo_ = new QComboBox(page);
    open_mode_combo_->addItem(QStringLiteral("Open in New Tab (In-App)"),
                              static_cast<int>(PdfOpenMode::InApp));
    open_mode_combo_->addItem(QStringLiteral("Open in External Viewer"),
                              static_cast<int>(PdfOpenMode::External));
    open_mode_combo_->setCurrentIndex(current_settings.pdf_open_mode == PdfOpenMode::InApp ? 0 : 1);
    connect(open_mode_combo_, &QComboBox::currentIndexChanged, this, [this](int idx) {
        if (idx >= 0) {
            emit pdf_open_mode_changed(
                static_cast<PdfOpenMode>(open_mode_combo_->itemData(idx).toInt()));
        }
    });
    form->addRow(QStringLiteral("Default PDF Open:"), open_mode_combo_);

    color_mode_combo_ = new QComboBox(page);
    color_mode_combo_->addItem(QStringLiteral("Auto (Follow Theme)"),
                               static_cast<int>(PdfColorMode::Auto));
    color_mode_combo_->addItem(QStringLiteral("Normal"), static_cast<int>(PdfColorMode::Normal));
    color_mode_combo_->addItem(QStringLiteral("Warm Sepia"), static_cast<int>(PdfColorMode::Sepia));
    color_mode_combo_->addItem(QStringLiteral("Dark Reading"),
                               static_cast<int>(PdfColorMode::Dark));
    color_mode_combo_->addItem(QStringLiteral("Dark Sepia"),
                               static_cast<int>(PdfColorMode::DarkSepia));
    color_mode_combo_->addItem(QStringLiteral("Duotone Light"),
                               static_cast<int>(PdfColorMode::DuotoneLight));
    color_mode_combo_->addItem(QStringLiteral("Duotone Dark"),
                               static_cast<int>(PdfColorMode::DuotoneDark));
    const int color_idx =
        color_mode_combo_->findData(static_cast<int>(current_settings.pdf_color_mode));
    color_mode_combo_->setCurrentIndex(color_idx >= 0 ? color_idx : 0);
    connect(color_mode_combo_, &QComboBox::currentIndexChanged, this, [this](int idx) {
        if (idx >= 0) {
            emit pdf_color_mode_changed(
                static_cast<PdfColorMode>(color_mode_combo_->itemData(idx).toInt()));
        }
    });
    form->addRow(QStringLiteral("PDF Reading Tone:"), color_mode_combo_);

    auto_detect_columns_check_ = new QCheckBox(
        QStringLiteral("Auto-detect multi-column layout when opening PDFs"), page);
    auto_detect_columns_check_->setChecked(current_settings.pdf_auto_detect_columns);
    auto_detect_columns_check_->setToolTip(
        QStringLiteral("When opening a PDF for the first time, automatically detect "
                       "multi-column academic layouts and switch to column reading mode."));
    connect(auto_detect_columns_check_, &QCheckBox::toggled, this,
            &SettingsDialog::pdf_auto_detect_columns_changed);
    form->addRow(QString(), auto_detect_columns_check_);

    resolve_non_pdf_check_ = new QCheckBox(
        QStringLiteral("Open non-PDF items in browser on double-click"), page);
    resolve_non_pdf_check_->setChecked(current_settings.resolve_non_pdf_on_double_click);
    resolve_non_pdf_check_->setToolTip(
        QStringLiteral("When double-clicking a metadata-only paper or unresolved reference "
                       "without a local file, resolve it in your browser "
                       "(DOI, arXiv, ISBN, or fallback search)."));
    connect(resolve_non_pdf_check_, &QCheckBox::toggled, this,
            &SettingsDialog::resolve_non_pdf_on_double_click_changed);
    form->addRow(QString(), resolve_non_pdf_check_);

    auto* resolver_row = new QHBoxLayout();
    doi_resolver_edit_ = new QLineEdit(page);
    doi_resolver_edit_->setPlaceholderText(QString::fromLatin1(AppSettings::kDefaultDoiResolver));
    doi_resolver_edit_->setText(current_settings.doi_resolver);
    doi_resolver_edit_->setToolTip(
        QStringLiteral("Base URL prepended when opening or citing DOIs (e.g. "
                       "https://dx.doi.org/ or https://doi.org/)."));
    connect(doi_resolver_edit_, &QLineEdit::editingFinished, this, [this]() {
        const QString normalized = normalize_doi_resolver(doi_resolver_edit_->text());
        if (doi_resolver_edit_->text() != normalized) {
            doi_resolver_edit_->setText(normalized);
        }
        emit doi_resolver_changed(normalized);
    });
    auto* reset_resolver_btn = new QPushButton(QStringLiteral("Reset"), page);
    connect(reset_resolver_btn, &QPushButton::clicked, this, [this]() {
        const QString def = QString::fromLatin1(AppSettings::kDefaultDoiResolver);
        doi_resolver_edit_->setText(def);
        emit doi_resolver_changed(def);
    });
    resolver_row->addWidget(doi_resolver_edit_, 1);
    resolver_row->addWidget(reset_resolver_btn);
    form->addRow(QStringLiteral("DOI Resolver:"), resolver_row);

    auto* isbn_row = new QHBoxLayout();
    isbn_resolver_edit_ = new QLineEdit(page);
    isbn_resolver_edit_->setPlaceholderText(
        QStringLiteral("https://openlibrary.org/isbn/{isbn}"));
    isbn_resolver_edit_->setText(current_settings.isbn_resolver);
    isbn_resolver_edit_->setToolTip(
        QStringLiteral("URL prefix or template containing {isbn} used when opening ISBNs in a "
                       "browser (e.g. https://openlibrary.org/isbn/ or a custom catalog URL)."));
    connect(isbn_resolver_edit_, &QLineEdit::editingFinished, this, [this]() {
        const QString normalized = normalize_isbn_resolver(isbn_resolver_edit_->text());
        if (isbn_resolver_edit_->text() != normalized) {
            isbn_resolver_edit_->setText(normalized);
        }
        emit isbn_resolver_changed(normalized);
    });
    auto* reset_isbn_btn = new QPushButton(QStringLiteral("Reset"), page);
    connect(reset_isbn_btn, &QPushButton::clicked, this, [this]() {
        const QString def = QString::fromLatin1(AppSettings::kDefaultIsbnResolver);
        isbn_resolver_edit_->setText(def);
        emit isbn_resolver_changed(def);
    });
    isbn_row->addWidget(isbn_resolver_edit_, 1);
    isbn_row->addWidget(reset_isbn_btn);
    form->addRow(QStringLiteral("ISBN Resolver:"), isbn_row);

    auto* search_row = new QHBoxLayout();
    search_resolver_edit_ = new QLineEdit(page);
    search_resolver_edit_->setPlaceholderText(
        QString::fromLatin1(AppSettings::kDefaultSearchResolver));
    search_resolver_edit_->setText(current_settings.search_resolver);
    search_resolver_edit_->setToolTip(
        QStringLiteral("Fallback browser search URL template. Supports {title}, {authors}, "
                       "{year}, {doi}, {arxiv}, and {isbn} ({title}/{authors} use + for spaces)."));
    connect(search_resolver_edit_, &QLineEdit::editingFinished, this, [this]() {
        const QString normalized = normalize_search_resolver(search_resolver_edit_->text());
        if (search_resolver_edit_->text() != normalized) {
            search_resolver_edit_->setText(normalized);
        }
        emit search_resolver_changed(normalized);
    });
    auto* reset_search_btn = new QPushButton(QStringLiteral("Reset"), page);
    connect(reset_search_btn, &QPushButton::clicked, this, [this]() {
        const QString def = QString::fromLatin1(AppSettings::kDefaultSearchResolver);
        search_resolver_edit_->setText(def);
        emit search_resolver_changed(def);
    });
    search_row->addWidget(search_resolver_edit_, 1);
    search_row->addWidget(reset_search_btn);
    form->addRow(QStringLiteral("Fallback Search:"), search_row);

    vbox->addLayout(form);
    vbox->addStretch(1);
    return page;
}

QWidget* SettingsDialog::build_family_tree_page(const AppSettings& current_settings) {
    auto* page = new QWidget(this);
    auto* vbox = new QVBoxLayout(page);
    vbox->setContentsMargins(0, 0, 0, 0);
    vbox->setSpacing(12);

    auto* layout_title = new QLabel(QStringLiteral("Layout"), page);
    page_titles_.push_back(layout_title);
    QFont ltf = layout_title->font();
    ltf.setPointSizeF(ltf.pointSizeF() + 2.0);
    ltf.setBold(true);
    layout_title->setFont(ltf);
    vbox->addWidget(layout_title);

    auto* form = new QFormLayout();
    form->setContentsMargins(0, 0, 0, 0);
    form->setSpacing(8);
    family_orientation_combo_ = new QComboBox(page);
    family_orientation_combo_->addItem(QStringLiteral("Horizontal (ancestors left, descendants right)"),
                                       family_tree_orientation_to_string(FamilyTreeOrientation::Horizontal));
    family_orientation_combo_->addItem(QStringLiteral("Vertical (ancestors above, descendants below)"),
                                       family_tree_orientation_to_string(FamilyTreeOrientation::Vertical));
    const int orient_idx = family_orientation_combo_->findData(
        family_tree_orientation_to_string(current_settings.family_tree_orientation));
    family_orientation_combo_->setCurrentIndex(orient_idx >= 0 ? orient_idx : 0);
    form->addRow(QStringLiteral("Default orientation:"), family_orientation_combo_);
    vbox->addLayout(form);
    vbox->addSpacing(8);

    auto* title = new QLabel(QStringLiteral("Label Connections"), page);
    page_titles_.push_back(title);
    QFont tf = title->font();
    tf.setPointSizeF(tf.pointSizeF() + 2.0);
    tf.setBold(true);
    title->setFont(tf);
    vbox->addWidget(title);

    const auto has_key = [](const QString& provider) {
        const ApiService service = provider == QLatin1String(LinkLabelChoice::kGemini)
                                       ? ApiService::Gemini
                                       : ApiService::OpenRouter;
        return !SecretStore::resolve_api_keys(service).empty();
    };
    link_label_settings_ = new LinkLabelSettings(current_settings.link_labels, has_key, page);
    connect(link_label_settings_, &LinkLabelSettings::api_keys_requested, this,
            [this]() { show_page(SettingsPage::ApiKeys); });
    vbox->addWidget(link_label_settings_, 1);
    return page;
}

LinkLabelChoice SettingsDialog::link_labels() const {
    return link_label_settings_->choice();
}

FamilyTreeOrientation SettingsDialog::family_tree_orientation() const {
    return family_tree_orientation_from_string(
        family_orientation_combo_->currentData().toString());
}

void SettingsDialog::show_page(SettingsPage page) {
    sidebar_->setCurrentRow(static_cast<int>(page));
}

QWidget* SettingsDialog::build_api_keys_page() {
    auto* page = new QWidget(this);
    auto* vbox = new QVBoxLayout(page);
    vbox->setContentsMargins(0, 0, 0, 0);
    vbox->setSpacing(10);

    auto* title = new QLabel(QStringLiteral("API Keys & Models"), page);
    page_titles_.push_back(title);
    QFont tf = title->font();
    tf.setPointSizeF(tf.pointSizeF() + 2.0);
    tf.setBold(true);
    title->setFont(tf);
    vbox->addWidget(title);

    auto* models_note = new QLabel(
        QStringLiteral("Drag providers to set priority (top is used first when keys exist for "
                       "both). Each provider's model is configured inside its tab below."),
        page);
    models_note->setWordWrap(true);
    vbox->addWidget(models_note);

    auto* prio_row = new QHBoxLayout();
    prio_row->setSpacing(8);
    llm_priority_list_ = new QListWidget(page);
    llm_priority_list_->setObjectName(QStringLiteral("llmProviderPriorityList"));
    llm_priority_list_->setDragDropMode(QAbstractItemView::InternalMove);
    llm_priority_list_->setDefaultDropAction(Qt::MoveAction);
    llm_priority_list_->setSelectionMode(QAbstractItemView::SingleSelection);
    llm_priority_list_->setFixedHeight(56);

    auto add_prio_item = [this](const QString& label, const QString& id) {
        auto* item = new QListWidgetItem(label, llm_priority_list_);
        item->setData(Qt::UserRole, id);
    };
    add_prio_item(QStringLiteral("Google Gemini (free tier)"), QStringLiteral("gemini"));
    add_prio_item(QStringLiteral("OpenRouter"), QStringLiteral("openrouter"));
    llm_priority_list_->setCurrentRow(0);
    prio_row->addWidget(llm_priority_list_, 1);

    auto* move_btns = new QVBoxLayout();
    move_btns->setSpacing(4);
    auto* up_btn = new QPushButton(QStringLiteral("Up"), page);
    up_btn->setObjectName(QStringLiteral("llmPriorityUpBtn"));
    up_btn->setFocusPolicy(Qt::NoFocus);
    auto* down_btn = new QPushButton(QStringLiteral("Down"), page);
    down_btn->setObjectName(QStringLiteral("llmPriorityDownBtn"));
    down_btn->setFocusPolicy(Qt::NoFocus);
    connect(up_btn, &QPushButton::clicked, this, [this]() {
        const int row = llm_priority_list_->currentRow();
        if (row > 0) {
            QListWidgetItem* item = llm_priority_list_->takeItem(row);
            llm_priority_list_->insertItem(row - 1, item);
            llm_priority_list_->setCurrentRow(row - 1);
        }
    });
    connect(down_btn, &QPushButton::clicked, this, [this]() {
        const int row = llm_priority_list_->currentRow();
        if (row >= 0 && row + 1 < llm_priority_list_->count()) {
            QListWidgetItem* item = llm_priority_list_->takeItem(row);
            llm_priority_list_->insertItem(row + 1, item);
            llm_priority_list_->setCurrentRow(row + 1);
        }
    });
    move_btns->addWidget(up_btn);
    move_btns->addWidget(down_btn);
    prio_row->addLayout(move_btns);
    vbox->addLayout(prio_row);

    api_keys_widget_ = new ApiKeysDialog(page, /*allow_keyring=*/true, /*embedded=*/true);
    vbox->addWidget(api_keys_widget_, 1);
    return page;
}

void SettingsDialog::apply_ui_font(const QFont& base_font) {
    setFont(base_font);
    for (QWidget* w : findChildren<QWidget*>()) {
        w->setFont(base_font);
    }
    QFont title_font = base_font;
    if (title_font.pointSizeF() > 0.0) {
        title_font.setPointSizeF(title_font.pointSizeF() + 2.0);
    }
    title_font.setBold(true);
    for (QLabel* t : page_titles_) {
        if (t != nullptr) {
            t->setFont(title_font);
        }
    }
    const QFontMetrics fm(base_font);
    if (sidebar_ != nullptr) {
        sidebar_->setFixedWidth(
            std::max(180, fm.horizontalAdvance(QStringLiteral("Library & Inbox")) + 44));
        const int item_h = std::max(30, fm.height() + 12);
        for (int i = 0; i < sidebar_->count(); ++i) {
            if (QListWidgetItem* item = sidebar_->item(i)) {
                item->setSizeHint(QSize(sidebar_->width() - 8, item_h));
            }
        }
    }
    if (pages_ != nullptr) {
        for (int i = 0; i < pages_->count(); ++i) {
            if (QWidget* p = pages_->widget(i)) {
                p->updateGeometry();
            }
        }
        pages_->updateGeometry();
    }
    if (auto* l = layout()) {
        l->activate();
    }
    QSize desired = size().expandedTo(sizeHint()).expandedTo(minimumSizeHint());
    const QScreen* scr = screen() ? screen() : QGuiApplication::primaryScreen();
    if (scr != nullptr) {
        const QSize avail = scr->availableGeometry().size();
        const int max_w = std::max(minimumWidth(), static_cast<int>(avail.width() * 0.92));
        const int max_h = std::max(minimumHeight(), static_cast<int>(avail.height() * 0.92));
        desired = QSize(std::min(desired.width(), max_w), std::min(desired.height(), max_h));
    }
    resize(desired);
}

void SettingsDialog::browse_dir(QLineEdit* target, const QString& title) {
    if (target == nullptr) {
        return;
    }
    const QPointer<QLineEdit> target_guard(target);
    const QString initial = expand_tilde_qstring(target->text().trimmed());
    const QString chosen = QFileDialog::getExistingDirectory(nullptr, title, initial);
    if (!chosen.isEmpty() && !target_guard.isNull()) {
        target_guard->setText(chosen);
    }
}

void SettingsDialog::load_library_config() {
    QString library_dir = QString::fromLatin1(kDefaultLibraryDir);
    QString inbox_dir = QString::fromLatin1(kDefaultInboxDir);
    QString tpl = QString::fromLatin1(kDefaultTemplate);
    bool auto_enrich = true;
    bool auto_embed = false;
    bool watch_inbox = true;
    QString llm_priority = QString::fromLatin1(LibraryConfig::kDefaultLlmProviderPriority);
    QString llm_model_gemini = QString::fromLatin1(LibraryConfig::kDefaultLlmModelGemini);
    QString llm_model_openrouter = QString::fromLatin1(LibraryConfig::kDefaultLlmModelOpenRouter);
    QString embedding_model_gemini =
        QString::fromLatin1(LibraryConfig::kDefaultEmbeddingModelGemini);
    QString embedding_model_openrouter =
        QString::fromLatin1(LibraryConfig::kDefaultEmbeddingModelOpenRouter);

    QFile f(QString::fromStdString(config_path_.string()));
    if (f.open(QIODevice::ReadOnly)) {
        QJsonParseError err{};
        const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
        if (err.error == QJsonParseError::NoError && doc.isObject()) {
            const QJsonObject obj = doc.object();
            if (obj.contains(QStringLiteral("library_dir"))) {
                library_dir = obj.value(QStringLiteral("library_dir")).toString(library_dir);
            }
            if (obj.contains(QStringLiteral("inbox_dir"))) {
                inbox_dir = obj.value(QStringLiteral("inbox_dir")).toString(inbox_dir);
            }
            if (obj.contains(QStringLiteral("filename_template"))) {
                tpl = obj.value(QStringLiteral("filename_template")).toString(tpl);
            }
            if (obj.contains(QStringLiteral("auto_enrich"))) {
                auto_enrich = obj.value(QStringLiteral("auto_enrich")).toBool(auto_enrich);
            }
            if (obj.contains(QStringLiteral("auto_embed"))) {
                auto_embed = obj.value(QStringLiteral("auto_embed")).toBool(auto_embed);
            }
            if (obj.contains(QStringLiteral("watch_inbox"))) {
                watch_inbox = obj.value(QStringLiteral("watch_inbox")).toBool(watch_inbox);
            }
            const QString raw_prio =
                obj.value(QStringLiteral("llm_provider_priority")).toString().trimmed().toLower();
            if (raw_prio == QLatin1String("openrouter") || raw_prio == QLatin1String("gemini")) {
                llm_priority = raw_prio;
            }
            const QString raw_gm = obj.value(QStringLiteral("llm_model_gemini")).toString().trimmed();
            if (!raw_gm.isEmpty()) {
                llm_model_gemini = raw_gm;
            }
            const QString raw_om =
                obj.value(QStringLiteral("llm_model_openrouter")).toString().trimmed();
            if (!raw_om.isEmpty()) {
                llm_model_openrouter = raw_om;
            }
            const QString raw_ge =
                obj.value(QStringLiteral("embedding_model_gemini")).toString().trimmed();
            if (!raw_ge.isEmpty()) {
                embedding_model_gemini = raw_ge;
            }
            const QString raw_oe =
                obj.value(QStringLiteral("embedding_model_openrouter")).toString().trimmed();
            if (!raw_oe.isEmpty()) {
                embedding_model_openrouter = raw_oe;
            }
        }
    }

    library_dir_edit_->setText(library_dir);
    inbox_dir_edit_->setText(inbox_dir);
    template_edit_->setText(tpl);
    auto_enrich_check_->setChecked(auto_enrich);
    auto_embed_check_->setChecked(auto_embed);
    watch_inbox_check_->setChecked(watch_inbox);

    llm_priority_list_->clear();
    auto add_prio_item = [this](const QString& label, const QString& id) {
        auto* item = new QListWidgetItem(label, llm_priority_list_);
        item->setData(Qt::UserRole, id);
    };
    if (llm_priority == QLatin1String("openrouter")) {
        add_prio_item(QStringLiteral("OpenRouter"), QStringLiteral("openrouter"));
        add_prio_item(QStringLiteral("Google Gemini (free tier)"), QStringLiteral("gemini"));
    } else {
        add_prio_item(QStringLiteral("Google Gemini (free tier)"), QStringLiteral("gemini"));
        add_prio_item(QStringLiteral("OpenRouter"), QStringLiteral("openrouter"));
    }
    llm_priority_list_->setCurrentRow(0);

    LibraryConfig model_cfg;
    model_cfg.llm_provider_priority = llm_priority;
    model_cfg.llm_model_gemini = llm_model_gemini;
    model_cfg.llm_model_openrouter = llm_model_openrouter;
    model_cfg.embedding_model_gemini = embedding_model_gemini;
    model_cfg.embedding_model_openrouter = embedding_model_openrouter;
    if (api_keys_widget_ != nullptr) {
        api_keys_widget_->load_model_settings(model_cfg);
    }
}

bool SettingsDialog::save_library_config() {
    const QString lib_dir = library_dir_edit_->text().trimmed();
    const QString inbox_dir = inbox_dir_edit_->text().trimmed();
    const QString tpl = template_edit_->text().trimmed();

    if (lib_dir.isEmpty() || inbox_dir.isEmpty() || tpl.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("Invalid Settings"),
                             QStringLiteral("Library folder, Inbox folder, and filename template "
                                            "cannot be empty."));
        return false;
    }

    std::error_code ec;
    std::filesystem::create_directories(config_path_.parent_path(), ec);
    if (ec) {
        QMessageBox::critical(this, QStringLiteral("Save Failed"),
                              QStringLiteral("Could not create config directory: %1")
                                  .arg(QString::fromStdString(ec.message())));
        return false;
    }

    QJsonObject obj;
    obj.insert(QStringLiteral("library_dir"), lib_dir);
    obj.insert(QStringLiteral("inbox_dir"), inbox_dir);
    obj.insert(QStringLiteral("filename_template"), tpl);
    obj.insert(QStringLiteral("auto_enrich"), auto_enrich_check_->isChecked());
    obj.insert(QStringLiteral("auto_embed"), auto_embed_check_->isChecked());
    obj.insert(QStringLiteral("watch_inbox"), watch_inbox_check_->isChecked());
    const QString prio = llm_priority_list_->count() > 0
                             ? llm_priority_list_->item(0)->data(Qt::UserRole).toString()
                             : QString::fromLatin1(LibraryConfig::kDefaultLlmProviderPriority);
    obj.insert(QStringLiteral("llm_provider_priority"),
               prio.isEmpty() ? QString::fromLatin1(LibraryConfig::kDefaultLlmProviderPriority)
                              : prio);
    const QString gm = api_keys_widget_ != nullptr ? api_keys_widget_->llm_model_gemini()
                                                   : QString::fromLatin1(LibraryConfig::kDefaultLlmModelGemini);
    obj.insert(QStringLiteral("llm_model_gemini"),
               gm.isEmpty() ? QString::fromLatin1(LibraryConfig::kDefaultLlmModelGemini) : gm);
    const QString om = api_keys_widget_ != nullptr ? api_keys_widget_->llm_model_openrouter()
                                                   : QString::fromLatin1(LibraryConfig::kDefaultLlmModelOpenRouter);
    obj.insert(QStringLiteral("llm_model_openrouter"),
               om.isEmpty() ? QString::fromLatin1(LibraryConfig::kDefaultLlmModelOpenRouter) : om);
    const QString ge = api_keys_widget_ != nullptr ? api_keys_widget_->embedding_model_gemini()
                                                   : QString::fromLatin1(LibraryConfig::kDefaultEmbeddingModelGemini);
    obj.insert(QStringLiteral("embedding_model_gemini"),
               ge.isEmpty() ? QString::fromLatin1(LibraryConfig::kDefaultEmbeddingModelGemini)
                            : ge);
    const QString oe = api_keys_widget_ != nullptr ? api_keys_widget_->embedding_model_openrouter()
                                                   : QString::fromLatin1(LibraryConfig::kDefaultEmbeddingModelOpenRouter);
    obj.insert(QStringLiteral("embedding_model_openrouter"),
               oe.isEmpty() ? QString::fromLatin1(LibraryConfig::kDefaultEmbeddingModelOpenRouter)
                            : oe);

    QFile f(QString::fromStdString(config_path_.string()));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        QMessageBox::critical(this, QStringLiteral("Save Failed"),
                              QStringLiteral("Could not write %1: %2")
                                  .arg(QString::fromStdString(config_path_.string()),
                                       f.errorString()));
        return false;
    }
    f.write(QJsonDocument(obj).toJson(QJsonDocument::Indented));
    f.write("\n");
    f.close();

    QDir().mkpath(expand_tilde_qstring(lib_dir));
    QDir().mkpath(expand_tilde_qstring(inbox_dir));
    return true;
}

void SettingsDialog::update_filename_preview() {
    QString tpl = template_edit_->text().trimmed();
    if (tpl.isEmpty()) {
        tpl = QString::fromLatin1(kDefaultTemplate);
    }
    tpl.replace(QLatin1String("{author}"), QStringLiteral("Vaswani et al."));
    tpl.replace(QLatin1String("{year}"), QStringLiteral("2017"));
    tpl.replace(QLatin1String("{title}"), QStringLiteral("Attention Is All You Need"));
    preview_label_->setText(tpl + QStringLiteral(".pdf"));
}

}  // namespace mouse
