#pragma once

#include "secret_store.hpp"

#include <QDialog>
#include <QString>
#include <array>
#include <vector>

class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QNetworkAccessManager;
class QNetworkRequest;
class QPushButton;
class QTabWidget;
class QToolButton;

namespace mouse {

class GeminiClient;
class ModelPicker;
struct LibraryConfig;

/// Modal dialog for configuring, testing, and rotating multiple API keys per service
/// (Gemini, OpenRouter, OpenAlex, Semantic Scholar, Mathpix) stored in the OS keyring or `~/.mouse/.env`.
class ApiKeysDialog final : public QDialog {
    Q_OBJECT

public:
    explicit ApiKeysDialog(QWidget* parent = nullptr,
                           bool allow_keyring = true,
                           bool embedded = false);
    ~ApiKeysDialog() override;

    /// Persists any non-empty key typed into the input fields. Returns false on error.
    bool save_pending_keys();

    /// Populates the per-provider model & embedding dropdowns from `cfg`.
    void load_model_settings(const LibraryConfig& cfg);
    /// Returns the selected model / embedding values for Gemini and OpenRouter.
    [[nodiscard]] QString llm_model_gemini() const;
    [[nodiscard]] QString llm_model_openrouter() const;
    [[nodiscard]] QString embedding_model_gemini() const;
    [[nodiscard]] QString embedding_model_openrouter() const;

private:
    struct ServiceTabUi {
        ApiService service = ApiService::Gemini;
        QLabel* note_label = nullptr;
        QString note_text;
        QString get_key_label;
        QString get_key_url;
        QLabel* status_label = nullptr;
        QListWidget* list_widget = nullptr;
        QPushButton* set_active_btn = nullptr;
        QPushButton* remove_btn = nullptr;
        QLineEdit* label_edit = nullptr;
        QLineEdit* key_edit = nullptr;
        QToolButton* visibility_btn = nullptr;
        QPushButton* add_btn = nullptr;
        ModelPicker* model_picker = nullptr;
        QComboBox* embedding_combo = nullptr;
        QPushButton* embedding_unlock_btn = nullptr;
        std::vector<QString> row_values;
        std::vector<int> row_stored_indices;
    };

    void setup_ui();
    QWidget* create_service_tab(ServiceTabUi& tab,
                                const QString& status_obj_name,
                                const QString& list_obj_name,
                                const QString& label_obj_name,
                                const QString& key_obj_name,
                                const QString& vis_obj_name,
                                const QString& add_obj_name,
                                const QString& active_obj_name,
                                const QString& remove_obj_name,
                                const QString& key_placeholder,
                                const QString& helper_note,
                                const QString& get_key_label,
                                const QString& get_key_url);
    void update_note_links();
    void refresh_all_tabs();
    void refresh_tab(ServiceTabUi& tab);
    void update_tab_selection_buttons(ServiceTabUi& tab);
    void update_test_button_state();
    [[nodiscard]] bool tab_has_candidate(const ServiceTabUi& tab) const;
    void on_add_key_clicked(ServiceTabUi& tab);
    void on_set_active_clicked(ServiceTabUi& tab);
    void on_remove_selected_clicked(ServiceTabUi& tab);
    void send_key_test(const QNetworkRequest& request, const QString& provider_name);
    void set_testing(bool active);
    void on_test_clicked();
    void on_clear_all_clicked();
    void on_save_clicked();

    bool allow_keyring_ = true;
    bool embedded_ = false;
    GeminiClient* client_ = nullptr;
    QNetworkAccessManager* test_nam_ = nullptr;
    QLabel* backend_label_ = nullptr;
    QTabWidget* tabs_ = nullptr;
    std::array<ServiceTabUi, 6> service_tabs_{};
    QLabel* feedback_label_ = nullptr;
    QPushButton* test_btn_ = nullptr;
    QPushButton* clear_btn_ = nullptr;
    QPushButton* cancel_btn_ = nullptr;
    QPushButton* save_btn_ = nullptr;
};

}  // namespace mouse
