#include "model_picker.hpp"

#include "gemini_client.hpp"
#include "secret_store.hpp"
#include "settings.hpp"

#include <QComboBox>
#include <QCompleter>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSignalBlocker>
#include <QStringListModel>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <utility>
#include <vector>

namespace mouse {

namespace {

constexpr const char* kPriceSeparator = "  \u00b7  ";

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

[[nodiscard]] QStringList fallback_models(const QString& provider) {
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

}  // namespace

QString ModelPicker::clean_model_id(const QString& text) {
    const QString sep = QString::fromUtf8(kPriceSeparator);
    const qsizetype idx = text.indexOf(sep);
    return (idx >= 0 ? text.left(idx) : text).trimmed();
}

ModelPicker::ModelPicker(QWidget* parent) : QWidget(parent) {
    auto* vbox = new QVBoxLayout(this);
    vbox->setContentsMargins(0, 0, 0, 0);
    vbox->setSpacing(4);

    combo_ = new QComboBox(this);
    combo_->setEditable(true);
    combo_->setInsertPolicy(QComboBox::NoInsert);
    combo_->setMaxVisibleItems(16);
    combo_->lineEdit()->setPlaceholderText(
        QStringLiteral("Type to filter models or enter a model ID"));
    list_model_ = new QStringListModel(this);
    combo_->setModel(list_model_);
    completer_ = new QCompleter(list_model_, combo_);
    completer_->setFilterMode(Qt::MatchContains);
    completer_->setCaseSensitivity(Qt::CaseInsensitive);
    completer_->setCompletionMode(QCompleter::PopupCompletion);
    combo_->setCompleter(completer_);
    vbox->addWidget(combo_);

    status_label_ = new QLabel(this);
    status_label_->setWordWrap(true);
    status_label_->setTextFormat(Qt::PlainText);
    status_label_->hide();
    vbox->addWidget(status_label_);

    nam_ = new QNetworkAccessManager(this);
    connect(combo_, &QComboBox::currentTextChanged, this, [this](const QString& text) {
        update_status();
        emit model_changed(clean_model_id(text));
    });
}

ModelPicker::~ModelPicker() {
    for (QPointer<QNetworkReply> reply : {openrouter_reply_, gemini_reply_}) {
        if (!reply.isNull()) {
            reply->disconnect(this);
            reply->abort();
            reply->deleteLater();
        }
    }
}

void ModelPicker::set_combo_object_name(const QString& name) {
    combo_->setObjectName(name);
}

void ModelPicker::set_combo_tooltip(const QString& tip) {
    combo_->setToolTip(tip);
}

void ModelPicker::set_picker_enabled(bool enabled) {
    picker_enabled_ = enabled;
    combo_->setEnabled(enabled);
}

void ModelPicker::set_model(const QString& model_id) {
    const QString cleaned = clean_model_id(model_id);
    const QSignalBlocker blocker(combo_);
    combo_->setCurrentIndex(-1);
    combo_->setEditText(cleaned);
    update_status();
}

QString ModelPicker::model() const {
    return clean_model_id(combo_->currentText());
}

void ModelPicker::set_items(const QStringList& models, const QString& keep_text) {
    const QSignalBlocker blocker(combo_);
    list_model_->setStringList(models);
    combo_->setCurrentIndex(-1);
    combo_->setEditText(clean_model_id(keep_text));
}

void ModelPicker::set_provider(const QString& provider) {
    provider_ = provider;
    const QString keep = model();
    QStringList models;
    if (provider == QLatin1String(LinkLabelChoice::kOpenRouter) && openrouter_loaded_) {
        models = openrouter_models_;
        for (const QString& id : fallback_models(provider)) {
            if (!openrouter_prices_.contains(id)) {
                models.append(id);
            }
        }
    } else {
        models = fallback_models(provider);
        if (provider == QLatin1String(LinkLabelChoice::kGemini)) {
            for (const QString& id : gemini_models_) {
                if (!models.contains(id)) {
                    models.append(id);
                }
            }
        }
    }
    set_items(models, keep);
    combo_->setEnabled(picker_enabled_ && !provider.isEmpty());
    if (provider == QLatin1String(LinkLabelChoice::kOpenRouter)) {
        if (openrouter_loaded_) {
            update_status();
        } else {
            fetch_openrouter_models();
        }
    } else if (provider == QLatin1String(LinkLabelChoice::kGemini)) {
        if (gemini_loaded_) {
            update_status();
        } else {
            fetch_gemini_models();
        }
    } else {
        status_label_->hide();
    }
}

void ModelPicker::fetch_openrouter_models() {
    if (openrouter_loaded_ || fetching_openrouter_) {
        return;
    }
    fetching_openrouter_ = true;
    status_label_->setText(QStringLiteral("Loading models from OpenRouter..."));
    status_label_->show();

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
    const QPointer<ModelPicker> self(this);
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
            if (self->provider_ == QLatin1String(LinkLabelChoice::kOpenRouter)) {
                self->status_label_->setText(
                    QStringLiteral("Could not load OpenRouter models: %1").arg(err_str));
                self->status_label_->show();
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
        if (self->provider_ == QLatin1String(LinkLabelChoice::kOpenRouter)) {
            QStringList combined = self->openrouter_models_;
            for (const QString& id : fallback_models(self->provider_)) {
                if (!self->openrouter_prices_.contains(id)) {
                    combined.append(id);
                }
            }
            self->set_items(combined, self->model());
            self->update_status();
        }
    });
}

void ModelPicker::fetch_gemini_models() {
    if (gemini_loaded_ || fetching_gemini_) {
        return;
    }
    const auto keys = SecretStore::resolve_api_keys(ApiService::Gemini);
    if (keys.empty()) {
        status_label_->hide();
        return;
    }
    fetching_gemini_ = true;
    status_label_->setText(QStringLiteral("Loading models from Gemini..."));
    status_label_->show();

    const QUrl url(QString::fromLatin1(GeminiClient::kApiBaseUrl) +
                   QStringLiteral("/models?pageSize=1000"));
    QNetworkRequest req(url);
    req.setRawHeader("Accept", "application/json");
    req.setRawHeader("x-goog-api-key", keys.front().value.toUtf8());
    req.setTransferTimeout(10000);
    QNetworkReply* reply = nam_->get(req);
    gemini_reply_ = reply;
    const QPointer<ModelPicker> self(this);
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
            if (self->provider_ == QLatin1String(LinkLabelChoice::kGemini)) {
                self->status_label_->setText(
                    QStringLiteral("Could not load Gemini models: %1").arg(err_str));
                self->status_label_->show();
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
        if (self->provider_ == QLatin1String(LinkLabelChoice::kGemini)) {
            QStringList combined = fallback_models(self->provider_);
            for (const QString& id : self->gemini_models_) {
                if (!combined.contains(id)) {
                    combined.append(id);
                }
            }
            self->set_items(combined, self->model());
            self->update_status();
        }
    });
}

void ModelPicker::update_status() {
    if (provider_ == QLatin1String(LinkLabelChoice::kOpenRouter)) {
        if (!openrouter_loaded_) {
            if (fetching_openrouter_) {
                status_label_->setText(QStringLiteral("Loading models from OpenRouter..."));
                status_label_->show();
            }
            return;
        }
        const QString price = openrouter_prices_.value(model());
        if (!price.isEmpty()) {
            status_label_->setText(
                QStringLiteral("%1 models loaded (cheapest first) \u00b7 %2")
                    .arg(openrouter_models_.size())
                    .arg(price));
        } else {
            status_label_->setText(
                QStringLiteral("%1 models loaded (cheapest first). Type to filter.")
                    .arg(openrouter_models_.size()));
        }
        status_label_->show();
        return;
    }
    if (provider_ == QLatin1String(LinkLabelChoice::kGemini)) {
        if (!gemini_loaded_) {
            if (fetching_gemini_) {
                status_label_->setText(QStringLiteral("Loading models from Gemini..."));
                status_label_->show();
            }
            return;
        }
        status_label_->setText(
            QStringLiteral("%1 models loaded. Type to filter.").arg(gemini_models_.size()));
        status_label_->show();
        return;
    }
    status_label_->hide();
}

}  // namespace mouse
