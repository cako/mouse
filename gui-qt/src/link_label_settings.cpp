#include "link_label_settings.hpp"

#include "gemini_client.hpp"
#include "secret_store.hpp"
#include "settings.hpp"

#include <QComboBox>
#include <QCompleter>
#include <QFormLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QStringListModel>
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

constexpr const char* kPriceSeparator = "  \u00b7  ";

[[nodiscard]] QString clean_model_id(const QString& text) {
    const QString sep = QString::fromUtf8(kPriceSeparator);
    const qsizetype idx = text.indexOf(sep);
    return (idx >= 0 ? text.left(idx) : text).trimmed();
}

[[nodiscard]] QString format_per_million(double price_per_token) {
    const double per_m = price_per_token * 1'000'000.0;
    if (per_m == 0.0) {
        return QStringLiteral("$0");
    }
    if (per_m < 0.01) {
        return QStringLiteral("$%1").arg(per_m, 0, 'f', 4);
    }
    if (per_m < 1.0) {
        return QStringLiteral("$%1").arg(per_m, 0, 'f', 3);
    }
    return QStringLiteral("$%1").arg(per_m, 0, 'f', 2);
}

[[nodiscard]] QString format_openrouter_price(const QJsonObject& pricing) {
    bool ok_p = false;
    bool ok_c = false;
    const double prompt = pricing.value(QStringLiteral("prompt")).toString().toDouble(&ok_p);
    const double completion =
        pricing.value(QStringLiteral("completion")).toString().toDouble(&ok_c);
    if (!ok_p || !ok_c || prompt < 0.0 || completion < 0.0) {
        return {};
    }
    if (prompt == 0.0 && completion == 0.0) {
        return QStringLiteral("free");
    }
    return QStringLiteral("%1 / %2 per 1M tokens (in / out)")
        .arg(format_per_million(prompt), format_per_million(completion));
}

[[nodiscard]] QString format_openrouter_short_price(double prompt, double completion) {
    if (prompt < 0.0 || completion < 0.0) {
        return {};
    }
    if (prompt == 0.0 && completion == 0.0) {
        return QStringLiteral("free");
    }
    return format_per_million(0.5 * (prompt + completion)) + QStringLiteral("/1M");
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
    model_combo_->setMaxVisibleItems(16);
    model_combo_->lineEdit()->setPlaceholderText(
        QStringLiteral("Type to filter models or enter a model ID"));
    model_list_ = new QStringListModel(this);
    model_combo_->setModel(model_list_);
    model_completer_ = new QCompleter(model_list_, model_combo_);
    model_completer_->setFilterMode(Qt::MatchContains);
    model_completer_->setCaseSensitivity(Qt::CaseInsensitive);
    model_completer_->setCompletionMode(QCompleter::PopupCompletion);
    model_combo_->setCompleter(model_completer_);
    form->addRow(QStringLiteral("Model:"), model_combo_);
    model_status_ = make_note(QString(), this);
    model_status_->setObjectName(QStringLiteral("linkLabelModelStatus"));
    model_status_->hide();
    form->addRow(QString(), model_status_);
    vbox->addLayout(form);
    nam_ = new QNetworkAccessManager(this);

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
    connect(model_combo_, &QComboBox::currentTextChanged, this,
            &LinkLabelSettings::update_model_status);
    provider_changed();
    refresh_keys();
}

LinkLabelSettings::~LinkLabelSettings() {
    for (QPointer<QNetworkReply> reply : {openrouter_reply_, gemini_reply_}) {
        if (!reply.isNull()) {
            reply->disconnect(this);
            reply->abort();
            reply->deleteLater();
        }
    }
}

LinkLabelChoice LinkLabelSettings::choice() const {
    LinkLabelChoice choice;
    choice.provider = provider_combo_->currentData().toString();
    if (!choice.provider.isEmpty()) {
        choice.model = clean_model_id(model_combo_->currentText());
    }
    return choice;
}

void LinkLabelSettings::set_model_items(const QStringList& models, const QString& keep_text) {
    const QSignalBlocker blocker(model_combo_);
    model_list_->setStringList(models);
    model_combo_->setCurrentIndex(-1);
    model_combo_->setEditText(keep_text);
}

void LinkLabelSettings::fetch_openrouter_models() {
    if (openrouter_loaded_ || fetching_openrouter_) {
        return;
    }
    fetching_openrouter_ = true;
    model_status_->setText(QStringLiteral("Loading models from OpenRouter..."));
    model_status_->show();

    QString base = SecretStore::resolve_config_var(QStringLiteral("OPENROUTER_BASE_URL"))
                       .value_or(QStringLiteral("https://openrouter.ai/api/v1"));
    while (base.endsWith(QLatin1Char('/'))) {
        base.chop(1);
    }
    QNetworkRequest req(QUrl(base + QStringLiteral("/models")));
    req.setRawHeader("Accept", "application/json");
    req.setTransferTimeout(10000);
    QNetworkReply* reply = nam_->get(req);
    openrouter_reply_ = reply;
    const QPointer<LinkLabelSettings> self(this);
    connect(reply, &QNetworkReply::finished, this, [self, reply]() {
        if (self.isNull()) {
            reply->deleteLater();
            return;
        }
        self->fetching_openrouter_ = false;
        self->openrouter_reply_ = nullptr;
        const auto err = reply->error();
        const QString err_str = reply->errorString();
        const QByteArray payload = (err == QNetworkReply::NoError) ? reply->readAll() : QByteArray();
        reply->deleteLater();

        if (err != QNetworkReply::NoError) {
            if (self->shown_provider_ == QLatin1String(LinkLabelChoice::kOpenRouter)) {
                self->model_status_->setText(
                    QStringLiteral("Could not load OpenRouter models: %1").arg(err_str));
                self->model_status_->show();
            }
            return;
        }

        const QJsonDocument doc = QJsonDocument::fromJson(payload);
        const QJsonArray entries = doc.object().value(QStringLiteral("data")).toArray();
        struct ModelEntry {
            QString id;
            double prompt = -1.0;
            double completion = -1.0;
            QString price_text;
            QString short_price;
        };
        std::vector<ModelEntry> parsed;
        parsed.reserve(static_cast<std::size_t>(entries.size()));
        for (const QJsonValue& item : entries) {
            const QJsonObject obj = item.toObject();
            const QString id = obj.value(QStringLiteral("id")).toString().trimmed();
            if (id.isEmpty()) {
                continue;
            }
            const QJsonObject pricing = obj.value(QStringLiteral("pricing")).toObject();
            bool ok_p = false;
            bool ok_c = false;
            const double prompt =
                pricing.value(QStringLiteral("prompt")).toString().toDouble(&ok_p);
            const double completion =
                pricing.value(QStringLiteral("completion")).toString().toDouble(&ok_c);
            ModelEntry entry;
            entry.id = id;
            if (ok_p && ok_c && prompt >= 0.0 && completion >= 0.0) {
                entry.prompt = prompt;
                entry.completion = completion;
                entry.price_text = format_openrouter_price(pricing);
                entry.short_price = format_openrouter_short_price(prompt, completion);
            }
            parsed.push_back(std::move(entry));
        }
        std::sort(parsed.begin(), parsed.end(), [](const ModelEntry& a, const ModelEntry& b) {
            const bool a_has = a.prompt >= 0.0;
            const bool b_has = b.prompt >= 0.0;
            if (a_has != b_has) {
                return a_has;
            }
            if (a_has && a.prompt != b.prompt) {
                return a.prompt < b.prompt;
            }
            if (a_has && a.completion != b.completion) {
                return a.completion < b.completion;
            }
            return a.id.compare(b.id, Qt::CaseInsensitive) < 0;
        });
        QStringList ids;
        QHash<QString, QString> prices;
        ids.reserve(static_cast<qsizetype>(parsed.size()));
        for (const ModelEntry& entry : parsed) {
            if (prices.contains(entry.id)) {
                continue;
            }
            const QString display =
                entry.short_price.isEmpty()
                    ? entry.id
                    : entry.id + QString::fromUtf8(kPriceSeparator) + entry.short_price;
            ids.append(display);
            prices.insert(entry.id, entry.price_text);
        }
        if (ids.isEmpty()) {
            return;
        }
        self->openrouter_models_ = ids;
        self->openrouter_prices_ = std::move(prices);
        self->openrouter_loaded_ = true;
        if (self->shown_provider_ == QLatin1String(LinkLabelChoice::kOpenRouter)) {
            QStringList combined = self->openrouter_models_;
            for (const QString& id : known_models(self->shown_provider_)) {
                if (!self->openrouter_prices_.contains(id)) {
                    combined.append(id);
                }
            }
            const QString keep = clean_model_id(self->model_combo_->currentText());
            self->set_model_items(combined, keep);
            self->update_model_status();
        }
    });
}

void LinkLabelSettings::fetch_gemini_models() {
    if (gemini_loaded_ || fetching_gemini_) {
        return;
    }
    const auto keys = SecretStore::resolve_api_keys(ApiService::Gemini);
    if (keys.empty()) {
        model_status_->hide();
        return;
    }
    fetching_gemini_ = true;
    model_status_->setText(QStringLiteral("Loading models from Gemini..."));
    model_status_->show();

    const QUrl url(QString::fromLatin1(GeminiClient::kApiBaseUrl) +
                   QStringLiteral("/models?pageSize=1000"));
    QNetworkRequest req(url);
    req.setRawHeader("Accept", "application/json");
    req.setRawHeader("x-goog-api-key", keys.front().value.toUtf8());
    req.setTransferTimeout(10000);
    QNetworkReply* reply = nam_->get(req);
    gemini_reply_ = reply;
    const QPointer<LinkLabelSettings> self(this);
    connect(reply, &QNetworkReply::finished, this, [self, reply]() {
        if (self.isNull()) {
            reply->deleteLater();
            return;
        }
        self->fetching_gemini_ = false;
        self->gemini_reply_ = nullptr;
        const auto err = reply->error();
        const QString err_str = reply->errorString();
        const QByteArray payload = (err == QNetworkReply::NoError) ? reply->readAll() : QByteArray();
        reply->deleteLater();

        if (err != QNetworkReply::NoError) {
            if (self->shown_provider_ == QLatin1String(LinkLabelChoice::kGemini)) {
                self->model_status_->setText(
                    QStringLiteral("Could not load Gemini models: %1").arg(err_str));
                self->model_status_->show();
            }
            return;
        }

        const QJsonDocument doc = QJsonDocument::fromJson(payload);
        const QJsonArray entries = doc.object().value(QStringLiteral("models")).toArray();
        QStringList ids;
        ids.reserve(entries.size());
        for (const QJsonValue& item : entries) {
            const QJsonObject obj = item.toObject();
            const QJsonArray methods =
                obj.value(QStringLiteral("supportedGenerationMethods")).toArray();
            const bool can_generate =
                std::any_of(methods.begin(), methods.end(), [](const QJsonValue& m) {
                    return m.toString() == QLatin1String("generateContent");
                });
            if (!can_generate) {
                continue;
            }
            QString name = obj.value(QStringLiteral("name")).toString().trimmed();
            if (name.startsWith(QLatin1String("models/"))) {
                name = name.mid(7);
            }
            if (!name.isEmpty()) {
                ids.append(name);
            }
        }
        ids.sort(Qt::CaseInsensitive);
        ids.removeDuplicates();
        if (ids.isEmpty()) {
            return;
        }
        self->gemini_models_ = ids;
        self->gemini_loaded_ = true;
        if (self->shown_provider_ == QLatin1String(LinkLabelChoice::kGemini)) {
            QStringList combined = known_models(self->shown_provider_);
            for (const QString& id : self->gemini_models_) {
                if (!combined.contains(id)) {
                    combined.append(id);
                }
            }
            const QString keep = self->model_combo_->currentText();
            self->set_model_items(combined, keep);
            self->update_model_status();
        }
    });
}

void LinkLabelSettings::update_model_status() {
    if (shown_provider_ == QLatin1String(LinkLabelChoice::kOpenRouter)) {
        if (!openrouter_loaded_) {
            if (fetching_openrouter_) {
                model_status_->setText(QStringLiteral("Loading models from OpenRouter..."));
                model_status_->show();
            }
            return;
        }
        const QString current = clean_model_id(model_combo_->currentText());
        const QString price = openrouter_prices_.value(current);
        if (!price.isEmpty()) {
            model_status_->setText(
                QStringLiteral("%1 models loaded (cheapest first) \u00b7 %2")
                    .arg(openrouter_models_.size())
                    .arg(price));
        } else {
            model_status_->setText(
                QStringLiteral("%1 models loaded (cheapest first). Type to filter.")
                    .arg(openrouter_models_.size()));
        }
        model_status_->show();
        return;
    }
    if (shown_provider_ == QLatin1String(LinkLabelChoice::kGemini)) {
        if (!gemini_loaded_) {
            if (fetching_gemini_) {
                model_status_->setText(QStringLiteral("Loading models from Gemini..."));
                model_status_->show();
            }
            return;
        }
        model_status_->setText(
            QStringLiteral("%1 models loaded. Type to filter.").arg(gemini_models_.size()));
        model_status_->show();
        return;
    }
    model_status_->hide();
}

void LinkLabelSettings::provider_changed() {
    const QString provider = provider_combo_->currentData().toString();
    if (!shown_provider_.isEmpty()) {
        saved_ = {shown_provider_, clean_model_id(model_combo_->currentText())};
    }
    shown_provider_ = provider;
    const QString keep = provider == saved_.provider ? saved_.model : QString();
    QStringList models;
    if (provider == QLatin1String(LinkLabelChoice::kOpenRouter) && openrouter_loaded_) {
        models = openrouter_models_;
        for (const QString& id : known_models(provider)) {
            if (!openrouter_prices_.contains(id)) {
                models.append(id);
            }
        }
    } else {
        models = known_models(provider);
        if (provider == QLatin1String(LinkLabelChoice::kGemini)) {
            for (const QString& id : gemini_models_) {
                if (!models.contains(id)) {
                    models.append(id);
                }
            }
        }
    }
    set_model_items(models, keep);
    model_combo_->setEnabled(!provider.isEmpty());
    if (provider == QLatin1String(LinkLabelChoice::kOpenRouter)) {
        if (openrouter_loaded_) {
            update_model_status();
        } else {
            fetch_openrouter_models();
        }
    } else if (provider == QLatin1String(LinkLabelChoice::kGemini)) {
        if (gemini_loaded_) {
            update_model_status();
        } else {
            fetch_gemini_models();
        }
    } else {
        model_status_->hide();
    }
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
