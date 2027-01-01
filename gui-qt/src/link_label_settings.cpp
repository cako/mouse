#include "link_label_settings.hpp"

#include "gemini_client.hpp"
#include "secret_store.hpp"
#include "settings.hpp"

#include <QComboBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QStandardItemModel>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <utility>

namespace mouse {

namespace {

/// The unified text model Mouse is configured to use. Any other model can be typed in.
[[nodiscard]] QStringList known_models(const QString& provider) {
    const auto cfg = load_library_config();
    if (provider == QLatin1String(LinkLabelChoice::kOpenRouter)) {
        QStringList out{cfg.llm_model_openrouter};
        const QString def = QString::fromLatin1(GeminiClient::kOpenRouterDefaultLlmModel);
        if (!out.contains(def)) {
            out << def;
        }
        return out;
    }
    if (provider == QLatin1String(LinkLabelChoice::kGemini)) {
        QStringList out{cfg.llm_model_gemini};
        const QString def = QString::fromLatin1(GeminiClient::kDefaultLlmModel);
        if (!out.contains(def)) {
            out << def;
        }
        return out;
    }
    return {};
}

/// What the environment variables Mouse honours do to this choice, if any is set.
[[nodiscard]] QString environment_note() {
    QStringList notes;
    if (const auto url = SecretStore::resolve_config_var(QStringLiteral("OPENROUTER_BASE_URL"))) {
        notes << QStringLiteral("OPENROUTER_BASE_URL is set, so what goes to OpenRouter is sent "
                                "to %1 instead.")
                     .arg(QUrl(*url).host());
    }
    for (const char* name : {"MOUSE_LLM_PROVIDER", "OPENROUTER_MODEL"}) {
        if (SecretStore::resolve_config_var(QString::fromLatin1(name))) {
            notes << QStringLiteral("%1 is set. It applies to Mouse's other text features, not to "
                                    "these labels.")
                         .arg(QLatin1String(name));
        }
    }
    return notes.join(QLatin1Char('\n'));
}

[[nodiscard]] QLabel* make_note(const QString& text, QWidget* parent) {
    auto* label = new QLabel(text, parent);
    label->setWordWrap(true);
    label->setTextFormat(Qt::PlainText);
    return label;
}

}  // namespace

LinkLabelSettings::LinkLabelSettings(const LinkLabelChoice& choice, HasKey has_key, QWidget* parent)
    : QWidget(parent), has_key_(std::move(has_key)), saved_(choice) {
    auto* vbox = new QVBoxLayout(this);
    vbox->setContentsMargins(0, 0, 0, 0);
    vbox->setSpacing(12);
    vbox->addWidget(make_note(
        QStringLiteral("\"Label connections\" in a family tree asks a text model what each later "
                       "paper did with the earlier one. It runs only when you press it, and the "
                       "provider may charge for it."),
        this));

    auto* form = new QFormLayout();
    form->setHorizontalSpacing(10);
    form->setVerticalSpacing(10);
    provider_combo_ = new QComboBox(this);
    provider_combo_->setObjectName(QStringLiteral("linkLabelProvider"));
    provider_combo_->addItem(QStringLiteral("None"), QString());
    for (const char* provider : {LinkLabelChoice::kOpenRouter, LinkLabelChoice::kGemini}) {
        const QString id = QString::fromLatin1(provider);
        provider_combo_->addItem(link_label_provider_name(id), id);
    }
    provider_combo_->setCurrentIndex(std::max(0, provider_combo_->findData(choice.provider)));
    form->addRow(QStringLiteral("Provider:"), provider_combo_);

    model_combo_ = new QComboBox(this);
    model_combo_->setObjectName(QStringLiteral("linkLabelModel"));
    model_combo_->setEditable(true);
    model_combo_->setInsertPolicy(QComboBox::NoInsert);
    model_combo_->lineEdit()->setPlaceholderText(
        QStringLiteral("Pick a model or type the provider's name for it"));
    form->addRow(QStringLiteral("Model:"), model_combo_);
    vbox->addLayout(form);

    key_note_ = make_note(QString(), this);
    key_note_->setObjectName(QStringLiteral("linkLabelKeyNote"));
    vbox->addWidget(key_note_);
    keys_btn_ = new QPushButton(QStringLiteral("Add an API key"), this);
    connect(keys_btn_, &QPushButton::clicked, this, &LinkLabelSettings::api_keys_requested);
    vbox->addWidget(keys_btn_, 0, Qt::AlignLeft);

    vbox->addWidget(make_note(
        QStringLiteral("Sent to the provider: passages that cite the earlier paper, and abstracts. "
                       "Only papers are sent, never books, slides or other documents."),
        this));
    if (const QString note = environment_note(); !note.isEmpty()) {
        vbox->addWidget(make_note(note, this));
    }
    vbox->addStretch(1);

    connect(provider_combo_, &QComboBox::currentIndexChanged, this,
            &LinkLabelSettings::provider_changed);
    provider_changed();
    refresh_keys();
}

LinkLabelChoice LinkLabelSettings::choice() const {
    LinkLabelChoice choice;
    choice.provider = provider_combo_->currentData().toString();
    if (!choice.provider.isEmpty()) {
        choice.model = model_combo_->currentText().trimmed();
    }
    return choice;
}

void LinkLabelSettings::provider_changed() {
    const QString provider = provider_combo_->currentData().toString();
    if (!shown_provider_.isEmpty()) {
        saved_ = {shown_provider_, model_combo_->currentText().trimmed()};
    }
    shown_provider_ = provider;
    model_combo_->clear();
    model_combo_->addItems(known_models(provider));
    model_combo_->setCurrentIndex(-1);
    model_combo_->setEditText(provider == saved_.provider ? saved_.model : QString());
    model_combo_->setEnabled(!provider.isEmpty());
}

void LinkLabelSettings::refresh_keys() {
    auto* items = qobject_cast<QStandardItemModel*>(provider_combo_->model());
    QStringList missing;
    for (int i = 1; i < provider_combo_->count(); ++i) {
        const QString provider = provider_combo_->itemData(i).toString();
        const QString name = link_label_provider_name(provider);
        const bool has_key = has_key_(provider);
        if (!has_key) {
            missing << name;
        }
        provider_combo_->setItemText(
            i, has_key ? name : name + QStringLiteral(" (needs an API key)"));
        if (items != nullptr) {
            items->item(i)->setEnabled(has_key);
        }
    }
    key_note_->setText(
        QStringLiteral("No API key yet for: %1").arg(missing.join(QStringLiteral(", "))));
    key_note_->setVisible(!missing.isEmpty());
    keys_btn_->setVisible(!missing.isEmpty());
}

}  // namespace mouse
