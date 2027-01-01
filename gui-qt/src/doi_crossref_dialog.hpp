#pragma once

#include "crossref.hpp"
#include "paper.hpp"
#include "secret_store.hpp"

#include <QByteArray>
#include <QDialog>
#include <QStringList>
#include <QUrl>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <vector>

class QButtonGroup;
class QCheckBox;
class QFrame;
class QLabel;
class QLineEdit;
class QNetworkAccessManager;
class QNetworkReply;
class QPushButton;
class QTableWidget;
class QToolButton;

namespace mouse {

class GeminiClient;

/// Modal dialog for inspecting/unlocking a paper's DOI or arXiv ID, querying metadata
/// sources with fallback, reviewing a side-by-side diff preview, and applying updates atomically.
class DoiCrossRefDialog final : public QDialog {
    Q_OBJECT

public:
    enum class LookupMode {
        Doi,
        Arxiv,
        Isbn,
    };

    enum class Outcome {
        None,
        SavedDoiOnly,
        SavedArxivOnly,
        SavedIsbnOnly,
        AppliedCrossRef,
        AppliedMetadata = AppliedCrossRef,
    };

    explicit DoiCrossRefDialog(std::filesystem::path db_path,
                               PaperDetails details,
                               QString initial_identifier = {},
                               bool auto_fetch = false,
                               QWidget* parent = nullptr,
                               LookupMode initial_mode = LookupMode::Doi);
    ~DoiCrossRefDialog() override;

    void done(int result) override;

    [[nodiscard]] Outcome outcome() const noexcept { return outcome_; }
    [[nodiscard]] QString applied_source_name() const { return applied_source_name_; }
    [[nodiscard]] LookupMode lookup_mode() const noexcept { return mode_; }

signals:
    void fetching_changed(bool fetching);

private slots:
    void on_identifier_text_changed(const QString& text);
    void on_unlock_toggled(bool unlocked);
    void fetch_metadata();
    void save_identifier_only();
    void apply_metadata_update();

private:
    struct FetchStep {
        QString source_name;
        QUrl url;
        QByteArray accept_header;
        QString user_agent;
        std::expected<CrossRefWork, QString> (*parser)(const QByteArray&) = nullptr;
        bool is_arxiv = false;
        int min_spacing_ms = 0;
        std::uint64_t rate_limit_bucket = 0;
        /// Provider whose rate limit is shared with the mouse command, or empty.
        QString shared_limit{};
        int retries_remaining = 0;
        QByteArray extra_header_name;
        QByteArray extra_header_value;
        std::optional<ApiService> api_service;
        QString api_key;
        std::vector<QString> tried_keys;
    };

    void setup_ui();
    void set_lookup_mode(LookupMode new_mode);
    void apply_mode_ui();
    void update_action_states();
    void populate_preview_table(const CrossRefWork* work);
    void set_status(const QString& text, bool is_error = false);
    void abort_active_fetch();
    void start_next_step(std::uint64_t generation);
    void dispatch_current_step(std::uint64_t generation);
    void send_current_step(std::uint64_t generation);
    void start_gemini_search_fallback(std::uint64_t generation);
    void start_supplemental_references_fetch(std::uint64_t generation,
                                             std::vector<QString> tried_s2_keys = {},
                                             const QString& override_s2_key = {});
    void finalize_fetch_success(const QString& extra_note = {});
    void finish_fetch_failure();

    [[nodiscard]] QString current_original_id() const;
    [[nodiscard]] QString normalized_current_input() const;
    [[nodiscard]] bool is_current_input_valid() const;

    std::filesystem::path db_path_;
    PaperDetails details_;
    QString original_doi_;
    QString original_arxiv_id_;
    QString original_isbn_;
    QString doi_input_;
    QString arxiv_input_;
    QString isbn_input_;
    bool doi_unlocked_ = false;
    bool arxiv_unlocked_ = false;
    bool isbn_unlocked_ = false;
    LookupMode mode_ = LookupMode::Doi;

    std::optional<CrossRefWork> fetched_work_;
    Outcome outcome_ = Outcome::None;
    QString applied_source_name_;

    QLabel* file_label_ = nullptr;
    QLabel* title_label_ = nullptr;
    QFrame* mode_frame_ = nullptr;
    QToolButton* doi_mode_btn_ = nullptr;
    QToolButton* arxiv_mode_btn_ = nullptr;
    QToolButton* isbn_mode_btn_ = nullptr;
    QButtonGroup* mode_group_ = nullptr;

    QFrame* lock_callout_ = nullptr;
    QLabel* lock_warning_label_ = nullptr;
    QLabel* id_label_ = nullptr;
    QLineEdit* id_edit_ = nullptr;
    QCheckBox* unlock_cb_ = nullptr;
    QLabel* norm_status_label_ = nullptr;

    QPushButton* fetch_btn_ = nullptr;
    QPushButton* save_id_btn_ = nullptr;
    QTableWidget* diff_table_ = nullptr;

    QCheckBox* replace_refs_cb_ = nullptr;
    QCheckBox* overwrite_abs_cb_ = nullptr;
    QLabel* fetch_status_label_ = nullptr;

    QPushButton* cancel_btn_ = nullptr;
    QPushButton* apply_btn_ = nullptr;

    QNetworkAccessManager* nam_ = nullptr;
    QNetworkReply* active_reply_ = nullptr;
    GeminiClient* gemini_client_ = nullptr;
    bool is_fetching_ = false;
    bool tried_gemini_search_ = false;
    std::uint64_t fetch_generation_ = 0;
    std::vector<FetchStep> pending_steps_;
    std::size_t step_index_ = 0;
    QStringList attempt_errors_;
    QString last_error_short_;
    bool all_404_ = true;
    QString active_fetch_id_;
};

}  // namespace mouse
