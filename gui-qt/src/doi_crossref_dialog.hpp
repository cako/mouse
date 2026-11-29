#pragma once

#include "crossref.hpp"
#include "paper.hpp"

#include <QDialog>
#include <filesystem>
#include <optional>

class QCheckBox;
class QFrame;
class QLabel;
class QLineEdit;
class QNetworkAccessManager;
class QNetworkReply;
class QPushButton;
class QTableWidget;

namespace mouse {

/// Deliberate modal dialog for inspecting/unlocking a paper's DOI, querying CrossRef,
/// reviewing a side-by-side metadata diff preview, and applying updates atomically.
class DoiCrossRefDialog final : public QDialog {
    Q_OBJECT

public:
    enum class Outcome {
        None,
        SavedDoiOnly,
        AppliedCrossRef,
    };

    explicit DoiCrossRefDialog(std::filesystem::path db_path,
                               PaperDetails details,
                               QString initial_doi = {},
                               bool auto_fetch = false,
                               QWidget* parent = nullptr);
    ~DoiCrossRefDialog() override;

    [[nodiscard]] Outcome outcome() const noexcept { return outcome_; }

signals:
    void fetching_changed(bool fetching);

private slots:
    void on_doi_text_changed(const QString& text);
    void on_unlock_toggled(bool unlocked);
    void fetch_from_crossref();
    void save_doi_only();
    void apply_crossref_update();

private:
    void setup_ui();
    void update_action_states();
    void populate_preview_table(const CrossRefWork* work);
    void set_status(const QString& text, bool is_error = false);

    std::filesystem::path db_path_;
    PaperDetails details_;
    QString original_doi_;
    std::optional<CrossRefWork> fetched_work_;
    Outcome outcome_ = Outcome::None;

    QLabel* file_label_ = nullptr;
    QLabel* title_label_ = nullptr;
    QFrame* lock_callout_ = nullptr;
    QLabel* lock_warning_label_ = nullptr;
    QLineEdit* doi_edit_ = nullptr;
    QCheckBox* unlock_cb_ = nullptr;
    QLabel* norm_status_label_ = nullptr;

    QPushButton* fetch_btn_ = nullptr;
    QPushButton* save_doi_btn_ = nullptr;
    QTableWidget* diff_table_ = nullptr;

    QCheckBox* replace_refs_cb_ = nullptr;
    QCheckBox* overwrite_abs_cb_ = nullptr;
    QLabel* fetch_status_label_ = nullptr;

    QPushButton* cancel_btn_ = nullptr;
    QPushButton* apply_btn_ = nullptr;

    QNetworkAccessManager* nam_ = nullptr;
    QNetworkReply* active_reply_ = nullptr;
};

}  // namespace mouse
