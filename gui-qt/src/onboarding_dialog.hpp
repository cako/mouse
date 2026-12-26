#pragma once

#include "secret_store.hpp"

#include <QDialog>
#include <array>
#include <filesystem>

class QCheckBox;
class QComboBox;
class QGraphicsOpacityEffect;
class QLabel;
class QLineEdit;
class QPushButton;
class QStackedWidget;
class QToolButton;
class QVariantAnimation;

namespace mouse {

class CheckBadgeWidget;
class OnboardingProgressBar;
class OnboardingShowcase;

/// Interactive, skippable multi-step onboarding wizard featuring theme-aware
/// screenshots with Ken Burns / click-to-zoom animations, crossfade transitions,
/// Library/Inbox setup (`~/.mouse/config.json`), and optional API key setup.
class OnboardingDialog final : public QDialog {
    Q_OBJECT

public:
    enum Step {
        TourStep = 0,
        FoldersStep = 1,
        KeysStep = 2,
        ReadyStep = 3,
        StepCount = 4,
    };

    explicit OnboardingDialog(QWidget* parent = nullptr,
                              std::filesystem::path config_path = {},
                              bool allow_keyring = true);

    [[nodiscard]] int current_step() const noexcept;
    void set_step(int step, bool animate = true);

private:
    void setup_ui();
    QWidget* build_tour_page();
    QWidget* build_folders_page();
    QWidget* build_keys_page();
    QWidget* build_ready_page();
    void load_existing_config();
    void update_step_ui(bool animate);
    void update_showcase_caption(int slide_index);
    void update_provider_link();
    void update_optional_keys_note();
    void update_ready_summary();
    void update_preview_banners();
    void on_primary_clicked();
    bool save_configuration();

    std::filesystem::path config_path_;
    bool allow_keyring_ = true;

    OnboardingProgressBar* progress_bar_ = nullptr;
    std::array<QPushButton*, StepCount> step_pills_{};
    QStackedWidget* stack_ = nullptr;
    std::array<QGraphicsOpacityEffect*, StepCount> page_effects_{};
    QVariantAnimation* page_fade_anim_ = nullptr;

    // Step 1: Feature tour
    OnboardingShowcase* showcase_ = nullptr;
    QToolButton* prev_slide_btn_ = nullptr;
    QToolButton* next_slide_btn_ = nullptr;
    std::array<QPushButton*, 3> slide_buttons_{};
    QLabel* showcase_headline_ = nullptr;
    QLabel* showcase_caption_ = nullptr;

    // Step 2: Folders
    QLabel* folders_banner_ = nullptr;
    QLineEdit* library_dir_edit_ = nullptr;
    QLineEdit* inbox_dir_edit_ = nullptr;
    QCheckBox* watch_inbox_check_ = nullptr;

    // Step 3: Optional AI key
    QLabel* keys_banner_ = nullptr;
    QComboBox* provider_combo_ = nullptr;
    QLineEdit* api_key_edit_ = nullptr;
    QToolButton* visibility_btn_ = nullptr;
    QLabel* provider_link_label_ = nullptr;
    QLabel* optional_keys_label_ = nullptr;

    // Step 4: Ready
    CheckBadgeWidget* ready_badge_ = nullptr;
    QLabel* ready_summary_label_ = nullptr;
    std::array<QLabel*, 3> ready_thumbs_{};

    // Footer & status
    QLabel* error_label_ = nullptr;
    QPushButton* skip_btn_ = nullptr;
    QPushButton* back_btn_ = nullptr;
    QPushButton* next_btn_ = nullptr;
    QPushButton* start_btn_ = nullptr;
};

}  // namespace mouse
