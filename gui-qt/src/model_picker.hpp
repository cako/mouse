#pragma once

#include <QHash>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QWidget>

class QComboBox;
class QCompleter;
class QLabel;
class QNetworkAccessManager;
class QNetworkReply;
class QStringListModel;

namespace mouse {

/// Reusable live-fetched, filterable model selector for OpenRouter and Gemini.
///
/// OpenRouter models are sorted cheapest-first (by input price) with an inline
/// average price tag (`· $X.XX/1M` or `· free`). `model()` always returns the
/// pure provider model ID with any display price tag stripped.
class ModelPicker final : public QWidget {
    Q_OBJECT

public:
    explicit ModelPicker(QWidget* parent = nullptr);
    ~ModelPicker() override;

    void set_provider(const QString& provider);
    [[nodiscard]] const QString& provider() const noexcept { return provider_; }

    void set_model(const QString& model_id);
    [[nodiscard]] QString model() const;

    void set_picker_enabled(bool enabled);
    void set_combo_object_name(const QString& name);
    void set_combo_tooltip(const QString& tip);

    [[nodiscard]] QComboBox* combo() const noexcept { return combo_; }

    /// Strips any inline price tag suffix (`  ·  ...`) from a displayed model string.
    [[nodiscard]] static QString clean_model_id(const QString& text);

signals:
    void model_changed(const QString& model_id);

private:
    void fetch_openrouter_models();
    void fetch_gemini_models();
    void set_items(const QStringList& models, const QString& keep_text);
    void update_status();

    QString provider_;
    QStringList openrouter_models_;
    QHash<QString, QString> openrouter_prices_;
    QStringList gemini_models_;
    bool openrouter_loaded_ = false;
    bool fetching_openrouter_ = false;
    bool gemini_loaded_ = false;
    bool fetching_gemini_ = false;
    bool picker_enabled_ = true;

    QNetworkAccessManager* nam_ = nullptr;
    QPointer<QNetworkReply> openrouter_reply_;
    QPointer<QNetworkReply> gemini_reply_;
    QStringListModel* list_model_ = nullptr;
    QCompleter* completer_ = nullptr;
    QComboBox* combo_ = nullptr;
    QLabel* status_label_ = nullptr;
};

}  // namespace mouse
