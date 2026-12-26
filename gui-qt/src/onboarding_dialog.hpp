#pragma once

#include "secret_store.hpp"

#include <QDialog>
#include <filesystem>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QToolButton;

namespace mouse {

/// Lightweight, skippable first-run onboarding dialog for configuring Library/Inbox
/// folders (`~/.mouse/config.json`) and an optional LLM API key (Gemini or OpenRouter).
class OnboardingDialog final : public QDialog {
    Q_OBJECT

public:
    explicit OnboardingDialog(QWidget* parent = nullptr,
                              std::filesystem::path config_path = {},
                              bool allow_keyring = true);

private:
    void setup_ui();
    void load_existing_config();
    void update_provider_link();
    void update_optional_keys_note();
    void on_get_started_clicked();

    std::filesystem::path config_path_;
    bool allow_keyring_ = true;

    QLineEdit* library_dir_edit_ = nullptr;
    QLineEdit* inbox_dir_edit_ = nullptr;
    QCheckBox* watch_inbox_check_ = nullptr;

    QComboBox* provider_combo_ = nullptr;
    QLineEdit* api_key_edit_ = nullptr;
    QToolButton* visibility_btn_ = nullptr;
    QLabel* provider_link_label_ = nullptr;
    QLabel* optional_keys_label_ = nullptr;
    QLabel* error_label_ = nullptr;
    QPushButton* skip_btn_ = nullptr;
    QPushButton* start_btn_ = nullptr;
};

}  // namespace mouse

