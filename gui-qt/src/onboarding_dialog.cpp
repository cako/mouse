#include "onboarding_dialog.hpp"

#include "theme.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QToolButton>
#include <QVBoxLayout>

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

OnboardingDialog::OnboardingDialog(QWidget* parent,
                                   std::filesystem::path config_path,
                                   bool allow_keyring)
    : QDialog(parent),
      config_path_(config_path.empty()
                       ? std::filesystem::path(QDir::homePath().toStdString()) / ".mouse" /
                             "config.json"
                       : std::move(config_path)),
      allow_keyring_(allow_keyring) {
    setWindowTitle(QStringLiteral("Welcome to Mouse"));
    setModal(true);
    setup_ui();
    load_existing_config();
    update_provider_link();
    update_optional_keys_note();
}

void OnboardingDialog::setup_ui() {
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    outer->addWidget(make_dialog_title_bar(this, QStringLiteral("Welcome to Mouse")));

    auto* root = new QVBoxLayout();
    root->setContentsMargins(20, 18, 20, 18);
    root->setSpacing(14);
    outer->addLayout(root, 1);

    auto* intro = new QLabel(
        QStringLiteral("Choose where Mouse stores your papers. API keys are optional — "
                       "you can skip this or change anything later in Settings."),
        this);
    intro->setWordWrap(true);
    root->addWidget(intro);

    // Folders card
    auto* folders_card = new QFrame(this);
    folders_card->setObjectName(QStringLiteral("inspectorCard"));
    auto* folders_lay = new QVBoxLayout(folders_card);
    folders_lay->setContentsMargins(14, 12, 14, 12);
    folders_lay->setSpacing(8);

    auto* folders_heading = new QLabel(QStringLiteral("Library Folders"), folders_card);
    folders_heading->setObjectName(QStringLiteral("sectionHeading"));
    folders_lay->addWidget(folders_heading);

    auto* form = new QFormLayout();
    form->setSpacing(8);

    auto make_folder_row = [this, folders_card](QLineEdit*& edit, const QString& obj_name,
                                                const QString& title) {
        auto* row = new QHBoxLayout();
        row->setSpacing(6);
        edit = new QLineEdit(folders_card);
        edit->setObjectName(obj_name);
        auto* browse = new QPushButton(QStringLiteral("Browse..."), folders_card);
        browse->setFocusPolicy(Qt::NoFocus);
        connect(browse, &QPushButton::clicked, this, [this, edit, title]() {
            const QString start = expand_tilde_qstring(edit->text().trimmed());
            const QString picked = QFileDialog::getExistingDirectory(this, title, start);
            if (!picked.isEmpty()) {
                edit->setText(picked);
            }
        });
        row->addWidget(edit, 1);
        row->addWidget(browse);
        return row;
    };

    form->addRow(QStringLiteral("Library folder:"),
                 make_folder_row(library_dir_edit_, QStringLiteral("onboardingLibraryDirInput"),
                                 QStringLiteral("Choose Library Folder")));
    form->addRow(QStringLiteral("Inbox folder:"),
                 make_folder_row(inbox_dir_edit_, QStringLiteral("onboardingInboxDirInput"),
                                 QStringLiteral("Choose Inbox Folder")));
    folders_lay->addLayout(form);

    watch_inbox_check_ = new QCheckBox(
        QStringLiteral("Automatically watch Inbox and import new PDFs"), folders_card);
    watch_inbox_check_->setObjectName(QStringLiteral("onboardingWatchInboxCheck"));
    watch_inbox_check_->setChecked(true);
    folders_lay->addWidget(watch_inbox_check_);
    root->addWidget(folders_card);

    // Optional AI key card
    auto* ai_card = new QFrame(this);
    ai_card->setObjectName(QStringLiteral("inspectorCard"));
    auto* ai_lay = new QVBoxLayout(ai_card);
    ai_lay->setContentsMargins(14, 12, 14, 12);
    ai_lay->setSpacing(8);

    auto* ai_heading = new QLabel(QStringLiteral("AI Search & Lookup Key (Optional)"), ai_card);
    ai_heading->setObjectName(QStringLiteral("sectionHeading"));
    ai_lay->addWidget(ai_heading);

    auto* key_row = new QHBoxLayout();
    key_row->setSpacing(6);

    provider_combo_ = new QComboBox(ai_card);
    provider_combo_->setObjectName(QStringLiteral("onboardingProviderCombo"));
    provider_combo_->addItem(QStringLiteral("Gemini"), static_cast<int>(ApiService::Gemini));
    provider_combo_->addItem(QStringLiteral("OpenRouter"), static_cast<int>(ApiService::OpenRouter));
    connect(provider_combo_, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this](int) {
                update_provider_link();
                api_key_edit_->setPlaceholderText(
                    provider_combo_->currentData().toInt() == static_cast<int>(ApiService::OpenRouter)
                        ? QStringLiteral("Paste OPENROUTER_API_KEY (sk-or-...)")
                        : QStringLiteral("Paste GEMINI_API_KEY (AIza...)"));
            });

    api_key_edit_ = new QLineEdit(ai_card);
    api_key_edit_->setObjectName(QStringLiteral("onboardingApiKeyInput"));
    api_key_edit_->setEchoMode(QLineEdit::Password);
    api_key_edit_->setClearButtonEnabled(true);
    api_key_edit_->setPlaceholderText(QStringLiteral("Paste GEMINI_API_KEY (AIza...)"));

    visibility_btn_ = new QToolButton(ai_card);
    visibility_btn_->setObjectName(QStringLiteral("onboardingKeyVisibilityBtn"));
    visibility_btn_->setCheckable(true);
    visibility_btn_->setText(QStringLiteral("Show"));
    visibility_btn_->setFocusPolicy(Qt::NoFocus);
    connect(visibility_btn_, &QToolButton::toggled, this, [this](bool visible) {
        api_key_edit_->setEchoMode(visible ? QLineEdit::Normal : QLineEdit::Password);
        visibility_btn_->setText(visible ? QStringLiteral("Hide") : QStringLiteral("Show"));
    });

    key_row->addWidget(provider_combo_);
    key_row->addWidget(api_key_edit_, 1);
    key_row->addWidget(visibility_btn_);
    ai_lay->addLayout(key_row);

    provider_link_label_ = new QLabel(ai_card);
    provider_link_label_->setObjectName(QStringLiteral("onboardingProviderLinkLabel"));
    provider_link_label_->setWordWrap(true);
    provider_link_label_->setTextFormat(Qt::RichText);
    provider_link_label_->setTextInteractionFlags(Qt::TextBrowserInteraction);
    provider_link_label_->setOpenExternalLinks(true);
    ai_lay->addWidget(provider_link_label_);

    optional_keys_label_ = new QLabel(ai_card);
    optional_keys_label_->setObjectName(QStringLiteral("onboardingOptionalKeysLabel"));
    optional_keys_label_->setWordWrap(true);
    optional_keys_label_->setTextFormat(Qt::RichText);
    optional_keys_label_->setTextInteractionFlags(Qt::TextBrowserInteraction);
    optional_keys_label_->setOpenExternalLinks(true);
    ai_lay->addWidget(optional_keys_label_);

    root->addWidget(ai_card);

    error_label_ = new QLabel(this);
    error_label_->setObjectName(QStringLiteral("onboardingErrorLabel"));
    error_label_->setWordWrap(true);
    error_label_->hide();
    root->addWidget(error_label_);

    auto* btn_row = new QHBoxLayout();
    btn_row->setSpacing(8);
    skip_btn_ = new QPushButton(QStringLiteral("Skip for now"), this);
    skip_btn_->setObjectName(QStringLiteral("onboardingSkipBtn"));
    connect(skip_btn_, &QPushButton::clicked, this, &QDialog::reject);

    start_btn_ = new QPushButton(QStringLiteral("Get Started"), this);
    start_btn_->setObjectName(QStringLiteral("primaryButton"));
    start_btn_->setDefault(true);
    connect(start_btn_, &QPushButton::clicked, this, &OnboardingDialog::on_get_started_clicked);

    btn_row->addStretch(1);
    btn_row->addWidget(skip_btn_);
    btn_row->addWidget(start_btn_);
    root->addLayout(btn_row);

    connect(&ThemeManager::instance(), &ThemeManager::theme_changed, this, [this]() {
        update_provider_link();
        update_optional_keys_note();
    });

    setMinimumWidth(560);
    resize(600, 390);
}

void OnboardingDialog::load_existing_config() {
    QString library_dir = QString::fromLatin1(kDefaultLibraryDir);
    QString inbox_dir = QString::fromLatin1(kDefaultInboxDir);
    bool watch_inbox = true;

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
            if (obj.contains(QStringLiteral("watch_inbox"))) {
                watch_inbox = obj.value(QStringLiteral("watch_inbox")).toBool(watch_inbox);
            }
        }
    }

    library_dir_edit_->setText(library_dir);
    inbox_dir_edit_->setText(inbox_dir);
    watch_inbox_check_->setChecked(watch_inbox);
}

void OnboardingDialog::update_provider_link() {
    if (provider_link_label_ == nullptr || provider_combo_ == nullptr) {
        return;
    }
    const QString link_color = ThemeManager::instance().tokens().link.name();
    const bool is_openrouter =
        provider_combo_->currentData().toInt() == static_cast<int>(ApiService::OpenRouter);
    if (is_openrouter) {
        provider_link_label_->setText(
            QStringLiteral("Unified LLM &amp; embeddings key. "
                           "<a href=\"https://openrouter.ai/keys\" style=\"color:%1; "
                           "text-decoration:underline;\">Get an OpenRouter API key ↗</a>")
                .arg(link_color));
    } else {
        provider_link_label_->setText(
            QStringLiteral("Powers AI Free-Text Search &amp; DOI lookup fallback. "
                           "<a href=\"https://aistudio.google.com/api-keys\" style=\"color:%1; "
                           "text-decoration:underline;\">Get a Gemini API key ↗</a>")
                .arg(link_color));
    }
}

void OnboardingDialog::update_optional_keys_note() {
    if (optional_keys_label_ == nullptr) {
        return;
    }
    const QString link_color = ThemeManager::instance().tokens().link.name();
    optional_keys_label_->setText(
        QStringLiteral("Optional higher-quota keys in Settings: "
                       "<a href=\"https://openalex.org/settings/api\" style=\"color:%1; "
                       "text-decoration:underline;\">OpenAlex ↗</a> · "
                       "<a href=\"https://www.semanticscholar.org/product/api\" style=\"color:%1; "
                       "text-decoration:underline;\">Semantic Scholar ↗</a>")
            .arg(link_color));
}

void OnboardingDialog::on_get_started_clicked() {
    error_label_->hide();

    const QString lib_dir = library_dir_edit_->text().trimmed();
    const QString inbox_dir = inbox_dir_edit_->text().trimmed();
    if (lib_dir.isEmpty() || inbox_dir.isEmpty()) {
        error_label_->setText(QStringLiteral("Library folder and Inbox folder cannot be empty."));
        error_label_->show();
        return;
    }

    // Preserve any existing config fields when updating ~/.mouse/config.json.
    QJsonObject obj;
    QFile read_file(QString::fromStdString(config_path_.string()));
    if (read_file.open(QIODevice::ReadOnly)) {
        QJsonParseError err{};
        const QJsonDocument doc = QJsonDocument::fromJson(read_file.readAll(), &err);
        if (err.error == QJsonParseError::NoError && doc.isObject()) {
            obj = doc.object();
        }
        read_file.close();
    }

    obj.insert(QStringLiteral("library_dir"), lib_dir);
    obj.insert(QStringLiteral("inbox_dir"), inbox_dir);
    if (!obj.contains(QStringLiteral("filename_template"))) {
        obj.insert(QStringLiteral("filename_template"), QString::fromLatin1(kDefaultTemplate));
    }
    if (!obj.contains(QStringLiteral("auto_enrich"))) {
        obj.insert(QStringLiteral("auto_enrich"), true);
    }
    if (!obj.contains(QStringLiteral("auto_embed"))) {
        obj.insert(QStringLiteral("auto_embed"), false);
    }
    obj.insert(QStringLiteral("watch_inbox"), watch_inbox_check_->isChecked());

    std::error_code ec;
    std::filesystem::create_directories(config_path_.parent_path(), ec);
    if (ec) {
        error_label_->setText(QStringLiteral("Could not create config directory: %1")
                                  .arg(QString::fromStdString(ec.message())));
        error_label_->show();
        return;
    }

    QFile write_file(QString::fromStdString(config_path_.string()));
    if (!write_file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        error_label_->setText(QStringLiteral("Could not write %1: %2")
                                  .arg(QString::fromStdString(config_path_.string()),
                                       write_file.errorString()));
        error_label_->show();
        return;
    }
    write_file.write(QJsonDocument(obj).toJson(QJsonDocument::Indented));
    write_file.write("\n");
    write_file.close();

    QDir().mkpath(expand_tilde_qstring(lib_dir));
    QDir().mkpath(expand_tilde_qstring(inbox_dir));

    const QString key_val = api_key_edit_->text().trimmed();
    if (!key_val.isEmpty()) {
        const auto service = static_cast<ApiService>(provider_combo_->currentData().toInt());
        const bool make_active =
            SecretStore::list_stored_keys(service, nullptr, allow_keyring_).empty();
        const auto res =
            SecretStore::add_api_key(service, key_val, QStringLiteral("Default"), make_active,
                                     allow_keyring_);
        if (!res) {
            error_label_->setText(QStringLiteral("Saved folders, but failed to store API key: %1")
                                      .arg(res.error()));
            error_label_->show();
            return;
        }
    }

    accept();
}

}  // namespace mouse
