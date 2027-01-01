#pragma once

#include "settings.hpp"

#include <QDialog>
#include <QFont>
#include <QString>
#include <filesystem>
#include <vector>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QSpinBox;
class QStackedWidget;

namespace mouse {

class ApiKeysDialog;
class LinkLabelSettings;

enum class SettingsPage {
    Library,
    Appearance,
    Reading,
    FamilyTree,
    ApiKeys,
};

/// Unified Preferences dialog with a left sidebar (`QListWidget` + `QStackedWidget`):
/// - Library & Inbox (`~/.mouse/config.json`)
/// - Appearance (theme + UI zoom + reload theme files)
/// - Reading (PDF open default + reading tone)
/// - Family Tree (text model that labels connections)
/// - API Keys (embedded directly)
class SettingsDialog final : public QDialog {
    Q_OBJECT

public:
    explicit SettingsDialog(const AppSettings& current_settings, QWidget* parent = nullptr);

    [[nodiscard]] static std::filesystem::path default_config_path();
    [[nodiscard]] QString doi_resolver() const;
    [[nodiscard]] QString isbn_resolver() const;
    [[nodiscard]] QString search_resolver() const;
    [[nodiscard]] bool resolve_non_pdf_on_double_click() const;
    [[nodiscard]] bool pdf_auto_detect_columns() const;
    [[nodiscard]] bool reset_to_factory_requested() const noexcept {
        return reset_to_factory_requested_;
    }
    [[nodiscard]] LinkLabelChoice link_labels() const;
    void show_page(SettingsPage page);
    void apply_ui_font(const QFont& base_font);

signals:
    void theme_id_selected(const QString& theme_id);
    void reload_themes_requested();
    void zoom_level_changed(int level);
    void pdf_open_mode_changed(PdfOpenMode mode);
    void pdf_color_mode_changed(PdfColorMode mode);
    void pdf_auto_detect_columns_changed(bool enabled);
    void doi_resolver_changed(const QString& resolver);
    void isbn_resolver_changed(const QString& resolver);
    void search_resolver_changed(const QString& resolver);
    void resolve_non_pdf_on_double_click_changed(bool enabled);

private:
    void setup_ui(const AppSettings& current_settings);
    QWidget* build_library_page();
    QWidget* build_appearance_page(const AppSettings& current_settings);
    QWidget* build_reading_page(const AppSettings& current_settings);
    QWidget* build_family_tree_page(const AppSettings& current_settings);
    QWidget* build_api_keys_page();
    void load_library_config();
    bool save_library_config();
    void update_filename_preview();
    void browse_dir(QLineEdit* target, const QString& title);

    std::filesystem::path config_path_;
    QListWidget* sidebar_ = nullptr;
    QStackedWidget* pages_ = nullptr;
    std::vector<QLabel*> page_titles_;

    QLineEdit* library_dir_edit_ = nullptr;
    QLineEdit* inbox_dir_edit_ = nullptr;
    QLineEdit* template_edit_ = nullptr;
    QLabel* preview_label_ = nullptr;
    QCheckBox* auto_enrich_check_ = nullptr;
    QCheckBox* auto_embed_check_ = nullptr;
    QCheckBox* watch_inbox_check_ = nullptr;

    QComboBox* theme_combo_ = nullptr;
    QSpinBox* zoom_spin_ = nullptr;
    QComboBox* open_mode_combo_ = nullptr;
    QComboBox* color_mode_combo_ = nullptr;
    QCheckBox* auto_detect_columns_check_ = nullptr;
    QLineEdit* doi_resolver_edit_ = nullptr;
    QLineEdit* isbn_resolver_edit_ = nullptr;
    QLineEdit* search_resolver_edit_ = nullptr;
    QCheckBox* resolve_non_pdf_check_ = nullptr;
    LinkLabelSettings* link_label_settings_ = nullptr;
    QComboBox* llm_priority_combo_ = nullptr;
    QLineEdit* llm_model_gemini_edit_ = nullptr;
    QLineEdit* llm_model_openrouter_edit_ = nullptr;
    QLineEdit* embedding_model_gemini_edit_ = nullptr;
    QLineEdit* embedding_model_openrouter_edit_ = nullptr;
    ApiKeysDialog* api_keys_widget_ = nullptr;
    bool reset_to_factory_requested_ = false;
};

}  // namespace mouse
