#include "link_label_settings.hpp"

#include "model_picker.hpp"
#include "secret_store.hpp"
#include "settings.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QLabel>
#include <QPushButton>
#include <QStandardItemModel>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <utility>

namespace mouse {

namespace {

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

QString LinkLabelSettings::provider_default_model(const QString& provider) {
    const auto cfg = load_library_config();
    if (provider == QLatin1String(LinkLabelChoice::kOpenRouter)) {
        return cfg.llm_model_openrouter;
    }
    if (provider == QLatin1String(LinkLabelChoice::kGemini)) {
        return cfg.llm_model_gemini;
    }
    return {};
}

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

    override_check_ = new QCheckBox(
        QStringLiteral("Override default model from API Keys"), this);
    override_check_->setObjectName(QStringLiteral("linkLabelOverrideCheck"));
    const QString def_model = provider_default_model(choice.provider);
    override_check_->setChecked(!choice.provider.isEmpty() && !choice.model.isEmpty() &&
                                choice.model != def_model);
    form->addRow(QString(), override_check_);

    model_picker_ = new ModelPicker(this);
    model_picker_->set_combo_object_name(QStringLiteral("linkLabelModel"));
    form->addRow(QStringLiteral("Model:"), model_picker_);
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
    connect(override_check_, &QCheckBox::toggled, this, &LinkLabelSettings::update_model_state);
    provider_changed();
    refresh_keys();
}

LinkLabelChoice LinkLabelSettings::choice() const {
    LinkLabelChoice out;
    out.provider = provider_combo_->currentData().toString();
    if (!out.provider.isEmpty()) {
        out.model = override_check_->isChecked() ? model_picker_->model()
                                                 : provider_default_model(out.provider);
    }
    return out;
}

void LinkLabelSettings::update_model_state() {
    const QString provider = provider_combo_->currentData().toString();
    const bool has_provider = !provider.isEmpty();
    override_check_->setEnabled(has_provider);
    const bool overriding = has_provider && override_check_->isChecked();
    model_picker_->set_picker_enabled(overriding);
    if (has_provider && !overriding) {
        model_picker_->set_model(provider_default_model(provider));
    }
}

void LinkLabelSettings::provider_changed() {
    const QString provider = provider_combo_->currentData().toString();
    if (!shown_provider_.isEmpty() && override_check_->isChecked()) {
        saved_ = {shown_provider_, model_picker_->model()};
    }
    shown_provider_ = provider;
    const QString def_model = provider_default_model(provider);
    const bool keep_override =
        !provider.isEmpty() && provider == saved_.provider && !saved_.model.isEmpty() &&
        saved_.model != def_model;
    override_check_->setChecked(keep_override);
    model_picker_->set_model(keep_override ? saved_.model : def_model);
    model_picker_->set_provider(provider);
    update_model_state();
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
