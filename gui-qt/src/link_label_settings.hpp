#pragma once

#include "settings.hpp"

#include <QString>
#include <QWidget>
#include <functional>

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;

namespace mouse {

class ModelPicker;

/// Settings for labelling connections in the family tree: which provider, and an optional model
/// override (otherwise inherits the provider's default model from API Keys).
class LinkLabelSettings final : public QWidget {
    Q_OBJECT

public:
    /// Tells whether Mouse has an API key for a provider.
    using HasKey = std::function<bool(const QString& provider)>;

    LinkLabelSettings(const LinkLabelChoice& choice, HasKey has_key, QWidget* parent = nullptr);

    [[nodiscard]] LinkLabelChoice choice() const;
    /// Looks for API keys again. Only providers with one can be chosen.
    void refresh_keys();

signals:
    void api_keys_requested();

private:
    void provider_changed();
    void update_model_state();
    [[nodiscard]] static QString provider_default_model(const QString& provider);

    HasKey has_key_;
    /// The last choice shown, so that switching to another provider and back keeps the model.
    LinkLabelChoice saved_;
    QString shown_provider_;
    QComboBox* provider_combo_ = nullptr;
    QCheckBox* override_check_ = nullptr;
    ModelPicker* model_picker_ = nullptr;
    QLabel* key_note_ = nullptr;
    QPushButton* keys_btn_ = nullptr;
};

}  // namespace mouse
