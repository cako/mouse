#pragma once

#include "settings.hpp"

#include <QHash>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QWidget>
#include <functional>

class QComboBox;
class QCompleter;
class QLabel;
class QNetworkAccessManager;
class QNetworkReply;
class QPushButton;
class QStringListModel;

namespace mouse {

/// Settings for labelling connections in the family tree: which provider, and which model.
class LinkLabelSettings final : public QWidget {
    Q_OBJECT

public:
    /// Tells whether Mouse has an API key for a provider.
    using HasKey = std::function<bool(const QString& provider)>;

    LinkLabelSettings(const LinkLabelChoice& choice, HasKey has_key, QWidget* parent = nullptr);
    ~LinkLabelSettings() override;

    [[nodiscard]] LinkLabelChoice choice() const;
    /// Looks for API keys again. Only providers with one can be chosen.
    void refresh_keys();

signals:
    void api_keys_requested();

private:
    void provider_changed();
    void fetch_openrouter_models();
    void fetch_gemini_models();
    void update_model_status();
    void set_model_items(const QStringList& models, const QString& keep_text);

    HasKey has_key_;
    /// The last choice shown, so that switching to another provider and back keeps the model.
    LinkLabelChoice saved_;
    QString shown_provider_;
    QStringList openrouter_models_;
    QHash<QString, QString> openrouter_prices_;
    QStringList gemini_models_;
    bool openrouter_loaded_ = false;
    bool fetching_openrouter_ = false;
    bool gemini_loaded_ = false;
    bool fetching_gemini_ = false;
    QNetworkAccessManager* nam_ = nullptr;
    QPointer<QNetworkReply> openrouter_reply_;
    QPointer<QNetworkReply> gemini_reply_;
    QStringListModel* model_list_ = nullptr;
    QCompleter* model_completer_ = nullptr;
    QComboBox* provider_combo_ = nullptr;
    QComboBox* model_combo_ = nullptr;
    QLabel* model_status_ = nullptr;
    QLabel* key_note_ = nullptr;
    QPushButton* keys_btn_ = nullptr;
};

}  // namespace mouse
