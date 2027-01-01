#include "api_keys_dialog.hpp"
#include "theme.hpp"

#include "gemini_client.hpp"
#include "settings.hpp"
#include "shared_rate_limit.hpp"

#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QTabWidget>
#include <QToolButton>
#include <QUrl>
#include <QUrlQuery>
#include <QVBoxLayout>
#include <algorithm>
#include <filesystem>
#include <memory>

namespace mouse {

namespace {

struct ReplyDeleter {
    void operator()(QNetworkReply* reply) const noexcept {
        if (reply != nullptr) {
            reply->deleteLater();
        }
    }
};
using NetworkReplyPtr = std::unique_ptr<QNetworkReply, ReplyDeleter>;

[[nodiscard]] QString read_mathpix_quota_summary() {
    const QString path = QDir::home().filePath(QStringLiteral(".mouse/mathpix_usage.json"));
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return QStringLiteral("Free tier defaults: 200 req/min, 20,000 pages/month.");
    }
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject()) {
        return QStringLiteral("Free tier defaults: 200 req/min, 20,000 pages/month.");
    }
    const QJsonObject obj = doc.object();
    const QString month = obj.value(QStringLiteral("month")).toString();
    const qint64 used = obj.value(QStringLiteral("pages_used")).toInteger(0);
    const qint64 limit = obj.value(QStringLiteral("page_limit")).toInteger(20000);
    return QStringLiteral("Quota (%1): %2 / %3 pages used (%4 remaining).")
        .arg(month)
        .arg(used)
        .arg(limit)
        .arg(std::max<qint64>(0, limit - used));
}

[[nodiscard]] QString source_badge_text(SecretSource src, const QString& detail) {
    switch (src) {
        case SecretSource::Environment:
            return detail.isEmpty() ? QStringLiteral("Env")
                                    : QStringLiteral("Env: %1").arg(detail);
        case SecretSource::DotEnvFile:
            return QStringLiteral(".env file");
        case SecretSource::OsKeyring:
            return QStringLiteral("Keyring");
        case SecretSource::None:
            return {};
    }
    return {};
}

}  // namespace

ApiKeysDialog::ApiKeysDialog(QWidget* parent, bool allow_keyring, bool embedded)
    : QDialog(parent),
      allow_keyring_(allow_keyring),
      embedded_(embedded),
      client_(new GeminiClient(this)) {
    setWindowTitle(QStringLiteral("API Keys"));
    if (embedded_) {
        setObjectName(QStringLiteral("embeddedApiKeys"));
        setWindowFlags(Qt::Widget);
        setModal(false);
    } else {
        setModal(true);
    }
    setup_ui();
    refresh_all_tabs();
}

ApiKeysDialog::~ApiKeysDialog() {
    if (client_ != nullptr) {
        client_->cancel_all();
    }
}

void ApiKeysDialog::setup_ui() {
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    auto* root = new QVBoxLayout();
    if (embedded_) {
        root->setContentsMargins(0, 0, 0, 0);
    } else {
        outer->addWidget(make_dialog_title_bar(this, QStringLiteral("API Keys")));
        root->setContentsMargins(16, 16, 16, 16);
    }
    root->setSpacing(10);
    outer->addLayout(root, 1);

    auto* intro = new QLabel(
        QStringLiteral("Configure one or more API keys per service. If a key hits an HTTP 429 "
                       "rate limit or quota limit, Mouse automatically rotates to the next key. "
                       "Keys saved here are stored securely in your OS keyring and can never be "
                       "viewed in full again. Environment variables and ~/.mouse/.env are still "
                       "read as fallback."),
        this);
    intro->setWordWrap(true);
    root->addWidget(intro);

    auto* storage_row = new QHBoxLayout();
    storage_row->setSpacing(8);
    auto* storage_title = new QLabel(QStringLiteral("Storage Vault:"), this);
    storage_title->setObjectName(QStringLiteral("sectionHeading"));
    backend_label_ = new QLabel(this);
    backend_label_->setWordWrap(true);
    storage_row->addWidget(storage_title);
    storage_row->addWidget(backend_label_, 1);
    root->addLayout(storage_row);

    tabs_ = new QTabWidget(this);
    tabs_->setObjectName(QStringLiteral("apiKeysTabs"));

    service_tabs_[0].service = ApiService::Gemini;
    tabs_->addTab(
        create_service_tab(
            service_tabs_[0], QStringLiteral("geminiStatusLabel"), QStringLiteral("geminiKeysList"),
            QStringLiteral("geminiKeyLabelInput"), QStringLiteral("apiKeyInput"),
            QStringLiteral("apiKeyVisibilityBtn"), QStringLiteral("geminiAddKeyBtn"),
            QStringLiteral("geminiSetActiveBtn"), QStringLiteral("geminiRemoveKeyBtn"),
            QStringLiteral("Paste GEMINI_API_KEY (AIza...)"),
            QStringLiteral("Used for AI Free-Text Search & Google Search DOI fallback."),
            QStringLiteral("Get a Gemini API key"),
            QStringLiteral("https://aistudio.google.com/api-keys")),
        QStringLiteral("Gemini"));

    service_tabs_[1].service = ApiService::OpenRouter;
    tabs_->addTab(
        create_service_tab(
            service_tabs_[1], QStringLiteral("openrouterStatusLabel"),
            QStringLiteral("openrouterKeysList"), QStringLiteral("openrouterKeyLabelInput"),
            QStringLiteral("openrouterKeyInput"), QStringLiteral("openrouterKeyVisibilityBtn"),
            QStringLiteral("openrouterAddKeyBtn"), QStringLiteral("openrouterSetActiveBtn"),
            QStringLiteral("openrouterRemoveKeyBtn"),
            QStringLiteral("Paste OPENROUTER_API_KEY (sk-or-...)"),
            QStringLiteral("Unified LLM, embeddings & web search fallback."),
            QStringLiteral("Get an OpenRouter API key"),
            QStringLiteral("https://openrouter.ai/keys")),
        QStringLiteral("OpenRouter"));

    service_tabs_[2].service = ApiService::OpenAlex;
    tabs_->addTab(
        create_service_tab(
            service_tabs_[2], QStringLiteral("openalexStatusLabel"),
            QStringLiteral("openalexKeysList"), QStringLiteral("openalexKeyLabelInput"),
            QStringLiteral("openalexKeyInput"), QStringLiteral("openalexKeyVisibilityBtn"),
            QStringLiteral("openalexAddKeyBtn"), QStringLiteral("openalexSetActiveBtn"),
            QStringLiteral("openalexRemoveKeyBtn"),
            QStringLiteral("Optional OPENALEX_API_KEY (higher daily quota)"),
            QStringLiteral("Used for DOI metadata & batch reference resolution."),
            QStringLiteral("Get an OpenAlex API key"),
            QStringLiteral("https://openalex.org/settings/api")),
        QStringLiteral("OpenAlex"));

    service_tabs_[3].service = ApiService::SemanticScholar;
    tabs_->addTab(
        create_service_tab(
            service_tabs_[3], QStringLiteral("s2StatusLabel"), QStringLiteral("s2KeysList"),
            QStringLiteral("s2KeyLabelInput"), QStringLiteral("s2KeyInput"),
            QStringLiteral("s2KeyVisibilityBtn"), QStringLiteral("s2AddKeyBtn"),
            QStringLiteral("s2SetActiveBtn"), QStringLiteral("s2RemoveKeyBtn"),
            QStringLiteral("Optional SEMANTIC_SCHOLAR_API_KEY (avoids shared 429s)"),
            QStringLiteral("Used for DOI/arXiv metadata & supplemental reference lookup."),
            QStringLiteral("Request a Semantic Scholar API key"),
            QStringLiteral("https://www.semanticscholar.org/product/api")),
        QStringLiteral("Semantic Scholar"));

    const QString mathpix_quota_note = read_mathpix_quota_summary();
    service_tabs_[4].service = ApiService::MathpixAppId;
    service_tabs_[4].note_text =
        QStringLiteral("Used for citation-prioritized PDF OCR backfill. Mathpix requires both App ID and App Key together. %1")
            .arg(mathpix_quota_note);
    service_tabs_[4].get_key_label = QStringLiteral("Open Mathpix Console");
    service_tabs_[4].get_key_url = QStringLiteral("https://console.mathpix.com/");
    service_tabs_[5].service = ApiService::MathpixAppKey;

    auto* mathpix_page = new QWidget(tabs_);
    auto* mathpix_lay = new QVBoxLayout(mathpix_page);
    mathpix_lay->setContentsMargins(10, 10, 10, 10);
    mathpix_lay->setSpacing(10);

    service_tabs_[4].note_label = new QLabel(mathpix_page);
    service_tabs_[4].note_label->setWordWrap(true);
    service_tabs_[4].note_label->setOpenExternalLinks(true);
    mathpix_lay->addWidget(service_tabs_[4].note_label);

    service_tabs_[4].status_label = new QLabel(mathpix_page);
    service_tabs_[4].status_label->setObjectName(QStringLiteral("mathpixAppIdStatusLabel"));
    service_tabs_[4].status_label->setWordWrap(true);
    mathpix_lay->addWidget(service_tabs_[4].status_label);

    service_tabs_[5].status_label = new QLabel(mathpix_page);
    service_tabs_[5].status_label->setObjectName(QStringLiteral("mathpixAppKeyStatusLabel"));
    service_tabs_[5].status_label->setWordWrap(true);
    mathpix_lay->addWidget(service_tabs_[5].status_label);

    auto* mathpix_form = new QFormLayout();
    mathpix_form->setSpacing(8);
    mathpix_form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

    auto* id_edit = new QLineEdit(mathpix_page);
    id_edit->setObjectName(QStringLiteral("mathpixAppIdInput"));
    id_edit->setPlaceholderText(QStringLiteral("Paste MATHPIX_APP_ID"));
    service_tabs_[4].key_edit = id_edit;
    connect(id_edit, &QLineEdit::textChanged, this,
            [this](const QString&) { update_test_button_state(); });
    mathpix_form->addRow(QStringLiteral("App ID:"), id_edit);

    auto* key_row = new QHBoxLayout();
    key_row->setSpacing(6);
    auto* key_edit = new QLineEdit(mathpix_page);
    key_edit->setObjectName(QStringLiteral("mathpixAppKeyInput"));
    key_edit->setEchoMode(QLineEdit::Password);
    key_edit->setPlaceholderText(QStringLiteral("Paste MATHPIX_APP_KEY"));
    service_tabs_[5].key_edit = key_edit;
    connect(key_edit, &QLineEdit::textChanged, this,
            [this](const QString&) { update_test_button_state(); });
    key_row->addWidget(key_edit, 1);

    auto* key_vis_btn = new QToolButton(mathpix_page);
    key_vis_btn->setObjectName(QStringLiteral("mathpixAppKeyVisibilityBtn"));
    key_vis_btn->setText(QStringLiteral("Show"));
    key_vis_btn->setCheckable(true);
    connect(key_vis_btn, &QToolButton::toggled, this, [key_edit, key_vis_btn](bool shown) {
        key_edit->setEchoMode(shown ? QLineEdit::Normal : QLineEdit::Password);
        key_vis_btn->setText(shown ? QStringLiteral("Hide") : QStringLiteral("Show"));
    });
    service_tabs_[5].visibility_btn = key_vis_btn;
    key_row->addWidget(key_vis_btn);
    mathpix_form->addRow(QStringLiteral("App Key:"), key_row);

    mathpix_lay->addLayout(mathpix_form);

    auto* mathpix_actions = new QHBoxLayout();
    mathpix_actions->setSpacing(8);
    auto* mathpix_remove_btn = new QPushButton(QStringLiteral("Clear Pair"), mathpix_page);
    mathpix_remove_btn->setObjectName(QStringLiteral("mathpixRemovePairBtn"));
    connect(mathpix_remove_btn, &QPushButton::clicked, this, [this]() {
        const auto id_res = SecretStore::clear_api_keys(ApiService::MathpixAppId, allow_keyring_);
        const auto key_res = SecretStore::clear_api_keys(ApiService::MathpixAppKey, allow_keyring_);
        if (!id_res || !key_res) {
            feedback_label_->setText(
                QStringLiteral("Failed to clear Mathpix credentials: %1")
                    .arg(!id_res ? id_res.error() : key_res.error()));
            feedback_label_->show();
            return;
        }
        service_tabs_[4].key_edit->clear();
        service_tabs_[5].key_edit->clear();
        refresh_tab(service_tabs_[4]);
        refresh_tab(service_tabs_[5]);
        update_test_button_state();
        feedback_label_->setText(QStringLiteral("Cleared Mathpix App ID and App Key."));
        feedback_label_->show();
    });
    mathpix_actions->addWidget(mathpix_remove_btn);
    mathpix_actions->addStretch(1);
    mathpix_lay->addLayout(mathpix_actions);
    mathpix_lay->addStretch(1);

    tabs_->addTab(mathpix_page, QStringLiteral("Mathpix"));

    connect(&ThemeManager::instance(), &ThemeManager::theme_changed, this,
            &ApiKeysDialog::update_note_links);
    update_note_links();

    root->addWidget(tabs_, 1);

    feedback_label_ = new QLabel(this);
    feedback_label_->setObjectName(QStringLiteral("apiKeyStatusLabel"));
    feedback_label_->setWordWrap(true);
    feedback_label_->hide();
    root->addWidget(feedback_label_);

    auto* btn_row = new QHBoxLayout();
    btn_row->setSpacing(8);

    test_btn_ = new QPushButton(QStringLiteral("Test Gemini Key"), this);
    test_btn_->setObjectName(QStringLiteral("testKeyButton"));
    test_nam_ = new QNetworkAccessManager(this);
    connect(test_btn_, &QPushButton::clicked, this, &ApiKeysDialog::on_test_clicked);
    connect(tabs_, &QTabWidget::currentChanged, this, [this](int) {
        update_test_button_state();
    });

    clear_btn_ = new QPushButton(QStringLiteral("Remove All Stored"), this);
    clear_btn_->setObjectName(QStringLiteral("clearKeyButton"));
    connect(clear_btn_, &QPushButton::clicked, this, &ApiKeysDialog::on_clear_all_clicked);

    cancel_btn_ = new QPushButton(QStringLiteral("Cancel"), this);
    cancel_btn_->setObjectName(QStringLiteral("ghostButton"));
    connect(cancel_btn_, &QPushButton::clicked, this, &QDialog::reject);

    save_btn_ = new QPushButton(QStringLiteral("Save"), this);
    save_btn_->setObjectName(QStringLiteral("primaryButton"));
    save_btn_->setDefault(true);
    connect(save_btn_, &QPushButton::clicked, this, &ApiKeysDialog::on_save_clicked);

    btn_row->addWidget(test_btn_);
    btn_row->addWidget(clear_btn_);
    btn_row->addStretch(1);
    if (embedded_) {
        cancel_btn_->hide();
        save_btn_->hide();
    } else {
        btn_row->addWidget(cancel_btn_);
        btn_row->addWidget(save_btn_);
    }
    root->addLayout(btn_row);

    if (!embedded_) {
        resize(660, 480);
        setMinimumWidth(520);
    }
}

QWidget* ApiKeysDialog::create_service_tab(ServiceTabUi& tab,
                                           const QString& status_obj_name,
                                           const QString& list_obj_name,
                                           const QString& label_obj_name,
                                           const QString& key_obj_name,
                                           const QString& vis_obj_name,
                                           const QString& add_obj_name,
                                           const QString& active_obj_name,
                                           const QString& remove_obj_name,
                                           const QString& key_placeholder,
                                           const QString& helper_note,
                                           const QString& get_key_label,
                                           const QString& get_key_url) {
    auto* scroll = new QScrollArea(tabs_);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);

    auto* page = new QWidget(scroll);
    auto* lay = new QVBoxLayout(page);
    lay->setContentsMargins(10, 10, 10, 10);
    lay->setSpacing(8);

    tab.note_label = new QLabel(page);
    tab.note_text = helper_note;
    tab.get_key_label = get_key_label;
    tab.get_key_url = get_key_url;
    tab.note_label->setWordWrap(true);
    tab.note_label->setTextFormat(Qt::RichText);
    tab.note_label->setTextInteractionFlags(Qt::TextBrowserInteraction);
    tab.note_label->setOpenExternalLinks(true);
    lay->addWidget(tab.note_label);

    tab.status_label = new QLabel(page);
    tab.status_label->setObjectName(status_obj_name);
    tab.status_label->setWordWrap(true);
    lay->addWidget(tab.status_label);

    tab.list_widget = new QListWidget(page);
    tab.list_widget->setObjectName(list_obj_name);
    tab.list_widget->setSelectionMode(QAbstractItemView::SingleSelection);
    tab.list_widget->setMinimumHeight(56);
    tab.list_widget->setMaximumHeight(96);
    connect(tab.list_widget, &QListWidget::currentRowChanged, this,
            [this, &tab](int) {
                update_tab_selection_buttons(tab);
                update_test_button_state();
            });
    lay->addWidget(tab.list_widget);

    auto* list_actions = new QHBoxLayout();
    list_actions->setSpacing(8);
    tab.set_active_btn = new QPushButton(QStringLiteral("Set Active"), page);
    tab.set_active_btn->setObjectName(active_obj_name);
    tab.set_active_btn->setFocusPolicy(Qt::NoFocus);
    connect(tab.set_active_btn, &QPushButton::clicked, this,
            [this, &tab]() { on_set_active_clicked(tab); });

    tab.remove_btn = new QPushButton(QStringLiteral("Remove Selected"), page);
    tab.remove_btn->setObjectName(remove_obj_name);
    tab.remove_btn->setFocusPolicy(Qt::NoFocus);
    connect(tab.remove_btn, &QPushButton::clicked, this,
            [this, &tab]() { on_remove_selected_clicked(tab); });

    list_actions->addWidget(tab.set_active_btn);
    list_actions->addWidget(tab.remove_btn);
    list_actions->addStretch(1);
    lay->addLayout(list_actions);

    auto* add_frame = new QFrame(page);
    add_frame->setObjectName(QStringLiteral("inspectorCard"));
    auto* add_lay = new QHBoxLayout(add_frame);
    add_lay->setContentsMargins(8, 8, 8, 8);
    add_lay->setSpacing(6);

    tab.label_edit = new QLineEdit(add_frame);
    tab.label_edit->setObjectName(label_obj_name);
    tab.label_edit->setPlaceholderText(QStringLiteral("Label (e.g. Personal, Lab)"));
    tab.label_edit->setMaximumWidth(170);

    tab.key_edit = new QLineEdit(add_frame);
    tab.key_edit->setObjectName(key_obj_name);
    tab.key_edit->setEchoMode(QLineEdit::Password);
    tab.key_edit->setClearButtonEnabled(true);
    tab.key_edit->setPlaceholderText(key_placeholder);
    connect(tab.key_edit, &QLineEdit::textChanged, this,
            [this](const QString&) { update_test_button_state(); });

    tab.visibility_btn = new QToolButton(add_frame);
    tab.visibility_btn->setObjectName(vis_obj_name);
    tab.visibility_btn->setCheckable(true);
    tab.visibility_btn->setText(QStringLiteral("Show"));
    tab.visibility_btn->setFocusPolicy(Qt::NoFocus);
    QLineEdit* edit_ptr = tab.key_edit;
    QToolButton* vis_ptr = tab.visibility_btn;
    connect(vis_ptr, &QToolButton::toggled, add_frame, [edit_ptr, vis_ptr](bool visible) {
        edit_ptr->setEchoMode(visible ? QLineEdit::Normal : QLineEdit::Password);
        vis_ptr->setText(visible ? QStringLiteral("Hide") : QStringLiteral("Show"));
    });

    tab.add_btn = new QPushButton(QStringLiteral("Add Key"), add_frame);
    tab.add_btn->setObjectName(add_obj_name);
    tab.add_btn->setFocusPolicy(Qt::NoFocus);
    connect(tab.add_btn, &QPushButton::clicked, this,
            [this, &tab]() { on_add_key_clicked(tab); });

    add_lay->addWidget(tab.label_edit);
    add_lay->addWidget(tab.key_edit, 1);
    add_lay->addWidget(tab.visibility_btn);
    add_lay->addWidget(tab.add_btn);
    lay->addWidget(add_frame);

    if (tab.service == ApiService::Gemini || tab.service == ApiService::OpenRouter) {
        const bool is_gemini = (tab.service == ApiService::Gemini);
        auto* models_frame = new QFrame(page);
        models_frame->setObjectName(QStringLiteral("inspectorCard"));
        auto* models_lay = new QFormLayout(models_frame);
        models_lay->setContentsMargins(8, 8, 8, 8);
        models_lay->setHorizontalSpacing(10);
        models_lay->setVerticalSpacing(6);

        tab.model_combo = new QComboBox(models_frame);
        tab.model_combo->setObjectName(is_gemini ? QStringLiteral("geminiModelCombo")
                                                 : QStringLiteral("openrouterModelCombo"));
        if (is_gemini) {
            tab.model_combo->addItems({
                QStringLiteral("gemini-3.8-flash"),
                QStringLiteral("gemini-flash-latest"),
                QStringLiteral("gemini-flash-lite-latest"),
                QStringLiteral("gemini-2.5-flash"),
                QStringLiteral("gemini-2.5-flash-lite"),
            });
        } else {
            tab.model_combo->addItems({
                QStringLiteral("google/gemini-3.8-flash"),
                QStringLiteral("google/gemini-flash-latest"),
                QStringLiteral("google/gemini-2.5-flash"),
                QStringLiteral("google/gemini-2.5-flash-lite"),
            });
        }
        tab.model_combo->setToolTip(
            QStringLiteral("Model used for all text, vision, search, and link-label tasks on %1.")
                .arg(is_gemini ? QStringLiteral("Google Gemini") : QStringLiteral("OpenRouter")));
        models_lay->addRow(QStringLiteral("Model:"), tab.model_combo);

        auto* emb_row = new QHBoxLayout();
        emb_row->setSpacing(6);
        tab.embedding_combo = new QComboBox(models_frame);
        tab.embedding_combo->setObjectName(is_gemini ? QStringLiteral("geminiEmbeddingCombo")
                                                     : QStringLiteral("openrouterEmbeddingCombo"));
        if (is_gemini) {
            tab.embedding_combo->addItems({QStringLiteral("gemini-embedding-2")});
        } else {
            tab.embedding_combo->addItems({
                QStringLiteral("google/gemini-embedding-2"),
                QStringLiteral("google/gemini-embedding-2-preview"),
            });
        }
        tab.embedding_combo->setEnabled(false);

        tab.embedding_unlock_btn = new QPushButton(QStringLiteral("Unlock…"), models_frame);
        tab.embedding_unlock_btn->setObjectName(
            is_gemini ? QStringLiteral("geminiEmbeddingUnlockBtn")
                      : QStringLiteral("openrouterEmbeddingUnlockBtn"));
        tab.embedding_unlock_btn->setFocusPolicy(Qt::NoFocus);
        QPointer<QComboBox> emb_ptr = tab.embedding_combo;
        QPointer<QPushButton> unlock_ptr = tab.embedding_unlock_btn;
        connect(tab.embedding_unlock_btn, &QPushButton::clicked, this,
                [this, emb_ptr, unlock_ptr]() {
                    if (emb_ptr.isNull() || unlock_ptr.isNull()) {
                        return;
                    }
                    const auto reply = QMessageBox::warning(
                        this,
                        QStringLiteral("Change Embedding Model?"),
                        QStringLiteral(
                            "Changing the embedding model will mismatch all existing vector "
                            "embeddings in your library database and break similarity search "
                            "and the Topic Map until every paper is re-embedded.\n\n"
                            "Re-embedding a large library is slow and may incur API charges. "
                            "Only unlock this if you intend to re-embed your entire library."),
                        QMessageBox::Cancel | QMessageBox::Yes,
                        QMessageBox::Cancel);
                    if (reply == QMessageBox::Yes) {
                        emb_ptr->setEnabled(true);
                        unlock_ptr->setEnabled(false);
                        unlock_ptr->setText(QStringLiteral("Unlocked"));
                    }
                });

        emb_row->addWidget(tab.embedding_combo, 1);
        emb_row->addWidget(tab.embedding_unlock_btn);
        models_lay->addRow(QStringLiteral("Embedding Model:"), emb_row);

        auto* emb_warn = new QLabel(
            QStringLiteral("Warning: Changing the embedding model breaks similarity search and "
                           "the Topic Map until the entire library is re-embedded."),
            models_frame);
        emb_warn->setWordWrap(true);
        emb_warn->setStyleSheet(QStringLiteral("color: #d97706; font-size: 0.9em;"));
        models_lay->addRow(QString(), emb_warn);

        lay->addWidget(models_frame);
    }

    lay->addStretch(1);

    scroll->setWidget(page);
    return scroll;
}

void ApiKeysDialog::load_model_settings(const LibraryConfig& cfg) {
    auto select_or_insert = [](QComboBox* combo, const QString& value) {
        if (combo == nullptr) {
            return;
        }
        const QString trimmed = value.trimmed();
        if (trimmed.isEmpty()) {
            return;
        }
        int idx = combo->findText(trimmed);
        if (idx < 0) {
            combo->addItem(trimmed);
            idx = combo->count() - 1;
        }
        combo->setCurrentIndex(idx);
    };

    select_or_insert(service_tabs_[0].model_combo, cfg.llm_model_gemini);
    select_or_insert(service_tabs_[0].embedding_combo, cfg.embedding_model_gemini);
    select_or_insert(service_tabs_[1].model_combo, cfg.llm_model_openrouter);
    select_or_insert(service_tabs_[1].embedding_combo, cfg.embedding_model_openrouter);
}

QString ApiKeysDialog::llm_model_gemini() const {
    return service_tabs_[0].model_combo != nullptr
               ? service_tabs_[0].model_combo->currentText().trimmed()
               : QString::fromLatin1(LibraryConfig::kDefaultLlmModelGemini);
}

QString ApiKeysDialog::llm_model_openrouter() const {
    return service_tabs_[1].model_combo != nullptr
               ? service_tabs_[1].model_combo->currentText().trimmed()
               : QString::fromLatin1(LibraryConfig::kDefaultLlmModelOpenRouter);
}

QString ApiKeysDialog::embedding_model_gemini() const {
    return service_tabs_[0].embedding_combo != nullptr
               ? service_tabs_[0].embedding_combo->currentText().trimmed()
               : QString::fromLatin1(LibraryConfig::kDefaultEmbeddingModelGemini);
}

QString ApiKeysDialog::embedding_model_openrouter() const {
    return service_tabs_[1].embedding_combo != nullptr
               ? service_tabs_[1].embedding_combo->currentText().trimmed()
               : QString::fromLatin1(LibraryConfig::kDefaultEmbeddingModelOpenRouter);
}

void ApiKeysDialog::update_note_links() {
    const QString link_color = ThemeManager::instance().tokens().link.name();
    for (ServiceTabUi& tab : service_tabs_) {
        if (tab.note_label == nullptr) {
            continue;
        }
        tab.note_label->setText(
            QStringLiteral("%1 <a href=\"%2\" style=\"color:%3; text-decoration:underline;\">%4 ↗</a>")
                .arg(tab.note_text.toHtmlEscaped(), tab.get_key_url.toHtmlEscaped(), link_color,
                     tab.get_key_label.toHtmlEscaped()));
    }
}

void ApiKeysDialog::refresh_all_tabs() {
    backend_label_->setText(allow_keyring_ ? SecretStore::backend_name()
                                           : QStringLiteral("~/.mouse/.env (0600 fallback)"));

    bool any_stored = false;
    for (ServiceTabUi& tab : service_tabs_) {
        refresh_tab(tab);
        if (!SecretStore::list_stored_keys(tab.service, nullptr, allow_keyring_).empty()) {
            any_stored = true;
        }
    }
    if (!any_stored && std::filesystem::exists(SecretStore::default_dotenv_path())) {
        any_stored = true;
    }
    clear_btn_->setEnabled(any_stored);
    update_test_button_state();
}

void ApiKeysDialog::refresh_tab(ServiceTabUi& tab) {
    if (tab.list_widget == nullptr) {
        const ResolvedSecret active_secret =
            SecretStore::resolve_api_key(tab.service, {}, allow_keyring_);
        const QString prefix =
            (tab.service == ApiService::MathpixAppId) ? QStringLiteral("App ID")
                                                      : QStringLiteral("App Key");
        if (active_secret.source == SecretSource::None) {
            tab.status_label->setText(
                QStringLiteral("%1: Not configured (using free tier)").arg(prefix));
        } else {
            tab.status_label->setText(
                QStringLiteral("%1: Configured — %2 (%3)")
                    .arg(prefix, active_secret.source_detail,
                         SecretStore::mask_secret(active_secret.value)));
        }
        return;
    }

    tab.list_widget->clear();
    tab.row_values.clear();
    tab.row_stored_indices.clear();

    int active_stored_idx = 0;
    const std::vector<StoredApiKey> stored =
        SecretStore::list_stored_keys(tab.service, &active_stored_idx, allow_keyring_);
    const std::vector<ResolvedKeyEntry> all_entries =
        SecretStore::resolve_api_keys(tab.service, {}, allow_keyring_);

    const ResolvedSecret active_secret =
        SecretStore::resolve_api_key(tab.service, {}, allow_keyring_);

    if (active_secret.source == SecretSource::None) {
        const bool is_llm_tab =
            (tab.service == ApiService::Gemini || tab.service == ApiService::OpenRouter);
        tab.status_label->setText(
            is_llm_tab ? QStringLiteral("Status: Not configured")
                       : QStringLiteral("Status: Not configured (using free tier)"));
    } else {
        const QString masked = SecretStore::mask_secret(active_secret.value);
        const QString failover_note =
            (all_entries.size() > 1)
                ? QStringLiteral(" • %1 keys configured (auto-failover enabled)")
                      .arg(all_entries.size())
                : QString{};
        tab.status_label->setText(QStringLiteral("Active: %1 (%2)%3")
                                      .arg(active_secret.source_detail, masked, failover_note));
    }

    // Stored keys first (preserving stored index for Set Active / Remove).
    for (std::size_t i = 0; i < stored.size(); ++i) {
        const StoredApiKey& sk = stored[i];
        const bool is_active = (static_cast<int>(i) == active_stored_idx);
        const bool limited = SecretStore::is_key_rate_limited(tab.service, sk.value);
        QString text = is_active ? QStringLiteral("★ ") : QStringLiteral("   ");
        text.append(sk.label);
        text.append(QStringLiteral("   (") + SecretStore::mask_secret(sk.value) + QLatin1Char(')'));
        if (is_active) {
            text.append(QStringLiteral("  [Active]"));
        }
        if (limited) {
            text.append(QStringLiteral("  [Cooldown]"));
        }
        tab.list_widget->addItem(text);
        tab.row_values.push_back(sk.value);
        tab.row_stored_indices.push_back(static_cast<int>(i));
    }

    // Ambient keys from env / .env that are not duplicated in the stored list.
    for (const ResolvedKeyEntry& entry : all_entries) {
        if (std::find(tab.row_values.begin(), tab.row_values.end(), entry.value) !=
            tab.row_values.end()) {
            continue;
        }
        QString text = QStringLiteral("   %1   (%2)  [%3]")
                           .arg(entry.label, SecretStore::mask_secret(entry.value),
                                source_badge_text(entry.source, entry.source_detail));
        if (SecretStore::is_key_rate_limited(tab.service, entry.value)) {
            text.append(QStringLiteral("  [Cooldown]"));
        }
        tab.list_widget->addItem(text);
        tab.row_values.push_back(entry.value);
        tab.row_stored_indices.push_back(-1);
    }

    if (tab.list_widget->count() > 0) {
        const int select_row =
            (!stored.empty() && active_stored_idx >= 0 &&
             active_stored_idx < static_cast<int>(stored.size()))
                ? active_stored_idx
                : 0;
        tab.list_widget->setCurrentRow(select_row);
    }
    update_tab_selection_buttons(tab);
}

void ApiKeysDialog::update_tab_selection_buttons(ServiceTabUi& tab) {
    if (tab.list_widget == nullptr || tab.set_active_btn == nullptr || tab.remove_btn == nullptr) {
        return;
    }
    const int row = tab.list_widget->currentRow();
    const bool valid_stored =
        (row >= 0 && static_cast<std::size_t>(row) < tab.row_stored_indices.size() &&
         tab.row_stored_indices[static_cast<std::size_t>(row)] >= 0);
    tab.set_active_btn->setEnabled(valid_stored);
    tab.remove_btn->setEnabled(valid_stored);
}

void ApiKeysDialog::on_add_key_clicked(ServiceTabUi& tab) {
    const QString key_val = tab.key_edit->text().trimmed();
    if (key_val.isEmpty()) {
        feedback_label_->setText(
            QStringLiteral("Paste a %1 API key before clicking Add.")
                .arg(SecretStore::service_display_name(tab.service)));
        feedback_label_->show();
        tab.key_edit->setFocus();
        return;
    }

    const QString label_val = tab.label_edit->text().trimmed();
    const bool first_key =
        SecretStore::list_stored_keys(tab.service, nullptr, allow_keyring_).empty();
    const auto res = SecretStore::add_api_key(
        tab.service, key_val, label_val, first_key, allow_keyring_);
    if (!res) {
        feedback_label_->setText(QStringLiteral("Failed to save key: %1").arg(res.error()));
        feedback_label_->show();
        return;
    }

    tab.key_edit->clear();
    tab.label_edit->clear();
    feedback_label_->setText(
        QStringLiteral("Added %1 key (%2) to %3.")
            .arg(SecretStore::service_display_name(tab.service),
                 SecretStore::mask_secret(key_val),
                 *res == SecretSource::OsKeyring ? QStringLiteral("OS keyring")
                                                 : QStringLiteral("~/.mouse/.env")));
    feedback_label_->show();
    refresh_all_tabs();
}

void ApiKeysDialog::on_set_active_clicked(ServiceTabUi& tab) {
    const int row = tab.list_widget->currentRow();
    if (row < 0 || static_cast<std::size_t>(row) >= tab.row_stored_indices.size()) {
        return;
    }
    const int stored_idx = tab.row_stored_indices[static_cast<std::size_t>(row)];
    if (stored_idx < 0) {
        return;
    }
    const auto res = SecretStore::set_active_api_key(
        tab.service, static_cast<std::size_t>(stored_idx), allow_keyring_);
    if (!res) {
        feedback_label_->setText(QStringLiteral("Failed to update active key: %1").arg(res.error()));
        feedback_label_->show();
        return;
    }
    feedback_label_->setText(
        QStringLiteral("Updated primary active %1 key.")
            .arg(SecretStore::service_display_name(tab.service)));
    feedback_label_->show();
    refresh_all_tabs();
}

void ApiKeysDialog::on_remove_selected_clicked(ServiceTabUi& tab) {
    const int row = tab.list_widget->currentRow();
    if (row < 0 || static_cast<std::size_t>(row) >= tab.row_stored_indices.size()) {
        return;
    }
    const int stored_idx = tab.row_stored_indices[static_cast<std::size_t>(row)];
    if (stored_idx < 0) {
        return;
    }
    const auto res = SecretStore::remove_api_key_at(
        tab.service, static_cast<std::size_t>(stored_idx), allow_keyring_);
    if (!res) {
        feedback_label_->setText(QStringLiteral("Failed to remove key: %1").arg(res.error()));
        feedback_label_->show();
        return;
    }
    feedback_label_->setText(
        QStringLiteral("Removed selected %1 key.")
            .arg(SecretStore::service_display_name(tab.service)));
    feedback_label_->show();
    refresh_all_tabs();
}

bool ApiKeysDialog::tab_has_candidate(const ServiceTabUi& tab) const {
    if (tab.key_edit != nullptr && !tab.key_edit->text().trimmed().isEmpty()) {
        return true;
    }
    if (tab.list_widget != nullptr) {
        const int row = tab.list_widget->currentRow();
        if (row >= 0 && static_cast<std::size_t>(row) < tab.row_values.size() &&
            !tab.row_values[static_cast<std::size_t>(row)].isEmpty()) {
            return true;
        }
    }
    return !SecretStore::resolve_api_key(tab.service, {}, allow_keyring_).value.isEmpty();
}

void ApiKeysDialog::update_test_button_state() {
    if (test_btn_ == nullptr || tabs_ == nullptr) {
        return;
    }
    const int idx = tabs_->currentIndex();
    test_btn_->setVisible(true);
    bool has_key = false;
    switch (idx) {
        case 1:
            test_btn_->setText(QStringLiteral("Test OpenRouter Key"));
            has_key = tab_has_candidate(service_tabs_[1]);
            break;
        case 2:
            test_btn_->setText(QStringLiteral("Test OpenAlex Key"));
            has_key = tab_has_candidate(service_tabs_[2]);
            break;
        case 3:
            test_btn_->setText(QStringLiteral("Test Semantic Scholar Key"));
            has_key = tab_has_candidate(service_tabs_[3]);
            break;
        case 4:
            test_btn_->setText(QStringLiteral("Test Mathpix Credentials"));
            has_key = tab_has_candidate(service_tabs_[4]) && tab_has_candidate(service_tabs_[5]);
            break;
        default:
            test_btn_->setText(QStringLiteral("Test Gemini Key"));
            has_key = tab_has_candidate(service_tabs_[0]);
            break;
    }
    test_btn_->setEnabled(has_key);
}

void ApiKeysDialog::send_key_test(const QNetworkRequest& request, const QString& provider_name) {
    QPointer<ApiKeysDialog> self(this);
    NetworkReplyPtr reply(test_nam_->get(request));
    QNetworkReply* raw_reply = reply.get();
    connect(raw_reply, &QNetworkReply::finished, this,
            [self, reply = std::move(reply), provider_name]() mutable {
                const int status =
                    reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                // Qt's message repeats the address, which holds the key for OpenAlex.
                const QString err_str = reply->errorString().replace(
                    reply->url().toString(), reply->url().host());
                const bool net_ok = (reply->error() == QNetworkReply::NoError);
                reply.reset();
                if (!self) {
                    return;
                }
                self->set_testing(false);
                if (net_ok || status == 200) {
                    self->feedback_label_->setText(
                        QStringLiteral("Connected to %1 API successfully.").arg(provider_name));
                } else if (status == 401 || status == 403) {
                    self->feedback_label_->setText(
                        QStringLiteral("%1 rejected the API key (HTTP %2).")
                            .arg(provider_name)
                            .arg(status));
                } else if (status == 429) {
                    self->feedback_label_->setText(
                        QStringLiteral(
                            "%1 API key is reachable but currently rate-limited (HTTP 429).")
                            .arg(provider_name));
                } else {
                    self->feedback_label_->setText(
                        QStringLiteral("%1 test failed (HTTP %2): %3")
                            .arg(provider_name)
                            .arg(status)
                            .arg(err_str));
                }
                self->feedback_label_->show();
            });
}

void ApiKeysDialog::set_testing(bool active) {
    save_btn_->setEnabled(!active);
    if (active) {
        test_btn_->setEnabled(false);
        test_btn_->setText(QStringLiteral("Testing..."));
        return;
    }
    update_test_button_state();
}

void ApiKeysDialog::on_test_clicked() {
    const int idx = (tabs_ != nullptr) ? tabs_->currentIndex() : 0;

    auto resolve_tab_candidate = [this](ServiceTabUi& tab) -> QString {
        QString val = (tab.key_edit != nullptr) ? tab.key_edit->text().trimmed() : QString{};
        if (val.isEmpty() && tab.list_widget != nullptr) {
            const int row = tab.list_widget->currentRow();
            if (row >= 0 && static_cast<std::size_t>(row) < tab.row_values.size()) {
                val = tab.row_values[static_cast<std::size_t>(row)];
            }
        }
        if (val.isEmpty()) {
            val = SecretStore::resolve_api_key(tab.service, {}, allow_keyring_).value;
        }
        return val;
    };

    if (idx == 0 || idx == 1) {
        const bool test_openrouter = (idx == 1);
        const LlmProvider provider =
            test_openrouter ? LlmProvider::OpenRouter : LlmProvider::Gemini;
        ServiceTabUi& target_tab = service_tabs_[test_openrouter ? 1 : 0];
        const QString provider_name =
            test_openrouter ? QStringLiteral("OpenRouter") : QStringLiteral("Gemini");

        const QString candidate = resolve_tab_candidate(target_tab);
        if (candidate.isEmpty()) {
            feedback_label_->setText(
                QStringLiteral("Enter a %1 API key first or store one before testing.")
                    .arg(provider_name));
            feedback_label_->show();
            return;
        }

        set_testing(true);
        feedback_label_->setText(
            QStringLiteral("Contacting %1 API with %2...")
                .arg(provider_name, SecretStore::mask_secret(candidate)));
        feedback_label_->show();

        client_->test_api_key(provider, candidate, [this](std::expected<QString, QString> res) {
            set_testing(false);
            feedback_label_->setText(res ? *res : res.error());
            feedback_label_->show();
        });
        return;
    }

    if (idx == 2 || idx == 3) {
        const bool is_s2 = (idx == 3);
        ServiceTabUi& target_tab = service_tabs_[is_s2 ? 3 : 2];
        const QString provider_name =
            is_s2 ? QStringLiteral("Semantic Scholar") : QStringLiteral("OpenAlex");
        const QString candidate = resolve_tab_candidate(target_tab);
        if (candidate.isEmpty()) {
            feedback_label_->setText(
                QStringLiteral("Enter a %1 API key first or store one before testing.")
                    .arg(provider_name));
            feedback_label_->show();
            return;
        }

        QNetworkRequest req;
        req.setTransferTimeout(15000);
        if (is_s2) {
            req.setUrl(QUrl(QStringLiteral(
                "https://api.semanticscholar.org/graph/v1/paper/search?query=test&limit=1")));
            req.setRawHeader("x-api-key", candidate.toUtf8());
        } else {
            QUrl url(QStringLiteral("https://api.openalex.org/works"));
            QUrlQuery q;
            q.addQueryItem(QStringLiteral("per-page"), QStringLiteral("1"));
            q.addQueryItem(QStringLiteral("api_key"), candidate);
            url.setQuery(q);
            req.setUrl(url);
        }

        set_testing(true);
        feedback_label_->setText(
            QStringLiteral("Contacting %1 API with %2...")
                .arg(provider_name, SecretStore::mask_secret(candidate)));
        feedback_label_->show();

        if (is_s2) {
            send_key_test(req, provider_name);
        } else {
            after_shared_rate_limit(
                QStringLiteral("openalex"), kOpenAlexSpacing, this,
                [this, req, provider_name]() { send_key_test(req, provider_name); });
        }
        return;
    }

    if (idx == 4) {
        const QString app_id = resolve_tab_candidate(service_tabs_[4]);
        const QString app_key = resolve_tab_candidate(service_tabs_[5]);
        if (app_id.isEmpty() || app_key.isEmpty()) {
            feedback_label_->setText(
                QStringLiteral("Enter both MATHPIX_APP_ID and MATHPIX_APP_KEY before testing."));
            feedback_label_->show();
            return;
        }

        // Auth check against a non-existent pdf_id: HTTP 401/403 = bad creds, HTTP 404/400/200 = auth ok
        // without consuming any page quota.
        QString base_url = SecretStore::resolve_config_var(QStringLiteral("MATHPIX_BASE_URL"))
                               .value_or(QStringLiteral("https://api.mathpix.com"));
        while (base_url.endsWith(QLatin1Char('/'))) {
            base_url.chop(1);
        }
        QNetworkRequest req(
            QUrl(base_url + QStringLiteral("/v3/pdf/00000000-0000-0000-0000-000000000000")));
        req.setTransferTimeout(15000);
        req.setRawHeader("app_id", app_id.toUtf8());
        req.setRawHeader("app_key", app_key.toUtf8());

        set_testing(true);
        feedback_label_->setText(
            QStringLiteral("Verifying Mathpix credentials (%1 / %2)...")
                .arg(SecretStore::mask_secret(app_id), SecretStore::mask_secret(app_key)));
        feedback_label_->show();

        QPointer<ApiKeysDialog> self(this);
        NetworkReplyPtr reply(test_nam_->get(req));
        QNetworkReply* raw_reply = reply.get();
        connect(raw_reply, &QNetworkReply::finished, this,
                [self, reply = std::move(reply)]() mutable {
                    const int status =
                        reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                    const QString err_str = reply->errorString();
                    reply.reset();
                    if (!self) {
                        return;
                    }
                    self->set_testing(false);
                    if (status == 401 || status == 403) {
                        self->feedback_label_->setText(
                            QStringLiteral("Mathpix rejected the App ID / App Key (HTTP %1).")
                                .arg(status));
                    } else if (status == 200 || status == 400 || status == 404) {
                        self->feedback_label_->setText(
                            QStringLiteral(
                                "Mathpix credentials verified (no page quota consumed). %1")
                                .arg(read_mathpix_quota_summary()));
                    } else if (status == 429) {
                        self->feedback_label_->setText(
                            QStringLiteral(
                                "Mathpix API is reachable but rate-limited (HTTP 429)."));
                    } else {
                        self->feedback_label_->setText(
                            QStringLiteral("Mathpix test failed (HTTP %1): %2")
                                .arg(status)
                                .arg(err_str));
                    }
                    self->feedback_label_->show();
                });
    }
}

void ApiKeysDialog::on_clear_all_clicked() {
    QStringList errs;
    for (ServiceTabUi& tab : service_tabs_) {
        if (auto res = SecretStore::clear_api_keys(tab.service, allow_keyring_); !res) {
            errs.append(res.error());
        }
        if (tab.key_edit != nullptr) {
            tab.key_edit->clear();
        }
        if (tab.label_edit != nullptr) {
            tab.label_edit->clear();
        }
    }
    if (!errs.isEmpty()) {
        feedback_label_->setText(
            QStringLiteral("Failed to remove stored keys: %1").arg(errs.join(QStringLiteral("; "))));
    } else {
        feedback_label_->setText(
            QStringLiteral("Removed stored Gemini, OpenRouter, OpenAlex, Semantic Scholar, and Mathpix credentials."));
    }
    feedback_label_->show();
    refresh_all_tabs();
}

bool ApiKeysDialog::save_pending_keys() {
    for (ServiceTabUi& tab : service_tabs_) {
        if (tab.key_edit == nullptr) {
            continue;
        }
        const QString val = tab.key_edit->text().trimmed();
        if (val.isEmpty()) {
            continue;
        }
        const QString lbl =
            (tab.label_edit != nullptr) ? tab.label_edit->text().trimmed() : QString{};
        const bool make_active =
            SecretStore::list_stored_keys(tab.service, nullptr, allow_keyring_).empty();
        const auto res = SecretStore::add_api_key(
            tab.service, val, lbl, make_active, allow_keyring_);
        if (!res) {
            feedback_label_->setText(
                QStringLiteral("Failed to save %1 key: %2")
                    .arg(SecretStore::service_display_name(tab.service), res.error()));
            feedback_label_->show();
            return false;
        }
        tab.key_edit->clear();
        if (tab.label_edit != nullptr) {
            tab.label_edit->clear();
        }
    }
    refresh_all_tabs();
    return true;
}

void ApiKeysDialog::on_save_clicked() {
    if (save_pending_keys()) {
        accept();
    }
}

}  // namespace mouse
