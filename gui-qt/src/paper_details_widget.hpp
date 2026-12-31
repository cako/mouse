#pragma once

#include "citation.hpp"
#include "paper.hpp"

#include <QScrollArea>
#include <QString>
#include <optional>
#include <vector>

class QComboBox;
class QEvent;
class QFont;
class QFormLayout;
class QFrame;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QResizeEvent;
class QShowEvent;
class QTimer;
class QToolButton;
class QVBoxLayout;
class QWidget;

namespace mouse {

/// Mendeley-style bibliographic details pane for the currently selected paper.
class PaperDetailsWidget final : public QScrollArea {
    Q_OBJECT

public:
    explicit PaperDetailsWidget(QWidget* parent = nullptr);

    void set_details(const PaperDetails& details);
    void set_snippets(const std::vector<TextSnippet>& snippets);
    void clear();
    void apply_font(const QFont& base_font);
    void set_live_resize_active(bool active);
    void set_doi_resolver(const QString& resolver);
    void set_doi_fetching(bool fetching);
    void set_arxiv_fetching(bool fetching);
    void set_isbn_fetching(bool fetching);
    void set_edit_unlocked(bool unlocked);
    [[nodiscard]] bool is_edit_unlocked() const noexcept;

    [[nodiscard]] static QString format_authors_for_edit(const PaperDetails& details);
    [[nodiscard]] static std::vector<AuthorName> parse_authors_text(const QString& raw,
                                                                    bool& has_et_al_out);
    [[nodiscard]] static std::optional<int> extract_year(const QString& raw_date);

    [[nodiscard]] const std::optional<PaperDetails>& current_details() const noexcept {
        return current_details_;
    }

signals:
    void find_similar_requested();
    void find_references_requested();
    void find_cited_by_requested();
    void find_coupling_requested();
    void author_clicked(const QString& author_name);
    void keyword_clicked(const QString& keyword);
    void snippet_clicked(const TextSnippet& snippet);
    void copy_citation_requested(CitationFormat format);
    void crossref_search_requested(const QString& candidate_doi);
    void arxiv_search_requested(const QString& candidate_arxiv_id);
    void isbn_search_requested(const QString& candidate_isbn);
    void metadata_save_requested(const QString& doc_id, const EditablePaperMetadata& metadata);
    void mark_resolved_requested(const QString& doc_id);
    void family_tree_requested(const QString& doc_id);
    void status_message(const QString& msg);

protected:
    void resizeEvent(QResizeEvent* event) override;
    bool viewportEvent(QEvent* event) override;
    void showEvent(QShowEvent* event) override;

private:
    void add_meta_row(const QString& label_text, QWidget* field_widget);
    void set_form_row(QWidget* row_widget,
                      QLabel* field_label,
                      const QString& value,
                      const QString& tooltip = {});
    void set_rich_form_row(QWidget* row_widget,
                           QLabel* field_label,
                           const QString& html,
                           const QString& tooltip = {});
    void set_link_row(QWidget* row_widget,
                      QLabel* field_label,
                      const QString& display,
                      const QString& url);
    void populate_edit_fields();
    void restore_read_only_rows();
    void emit_save_metadata();
    void update_doi_controls();
    void update_arxiv_controls();
    void update_isbn_controls();
    void update_similar_button();
    void refresh_icons();
    void refresh_link_colors();
    void refresh_doi_icons();
    void render_snippets();
    void clear_snippets();
    void sync_content_geometry(bool force = false);
    void handle_viewport_resized();

    QWidget* content_widget_ = nullptr;
    QLabel* empty_label_ = nullptr;
    QWidget* details_body_ = nullptr;

    QLabel* type_label_ = nullptr;
    QComboBox* doc_type_combo_ = nullptr;
    QLabel* status_badge_label_ = nullptr;
    QPushButton* mark_resolved_btn_ = nullptr;
    QToolButton* edit_lock_btn_ = nullptr;
    QLabel* title_label_ = nullptr;
    QLineEdit* title_edit_ = nullptr;
    QWidget* edit_actions_bar_ = nullptr;
    QPushButton* save_edit_btn_ = nullptr;
    QPushButton* cancel_edit_btn_ = nullptr;
    QFrame* meta_card_ = nullptr;
    QFormLayout* form_layout_ = nullptr;

    QWidget* authors_row_widget_ = nullptr;
    QLabel* authors_val_ = nullptr;
    QLineEdit* authors_edit_ = nullptr;
    QWidget* venue_row_widget_ = nullptr;
    QLabel* venue_val_ = nullptr;
    QLineEdit* venue_edit_ = nullptr;
    QLineEdit* venue_short_edit_ = nullptr;
    QWidget* date_row_widget_ = nullptr;
    QLabel* date_val_ = nullptr;
    QLineEdit* date_edit_ = nullptr;
    QWidget* publisher_row_widget_ = nullptr;
    QLabel* publisher_val_ = nullptr;
    QLineEdit* publisher_edit_ = nullptr;
    QWidget* doi_row_widget_ = nullptr;
    QLabel* doi_val_ = nullptr;
    QLineEdit* doi_edit_ = nullptr;
    QToolButton* doi_search_btn_ = nullptr;
    QWidget* arxiv_row_widget_ = nullptr;
    QLabel* arxiv_val_ = nullptr;
    QLineEdit* arxiv_edit_ = nullptr;
    QToolButton* arxiv_search_btn_ = nullptr;
    QWidget* isbn_row_widget_ = nullptr;
    QLabel* isbn_val_ = nullptr;
    QLineEdit* isbn_edit_ = nullptr;
    QToolButton* isbn_search_btn_ = nullptr;
    QWidget* keywords_row_widget_ = nullptr;
    QLabel* keywords_val_ = nullptr;
    QLineEdit* keywords_edit_ = nullptr;
    QWidget* file_row_widget_ = nullptr;
    QLabel* file_val_ = nullptr;
    QToolButton* reveal_btn_ = nullptr;
    QToolButton* copy_path_btn_ = nullptr;

    QPushButton* family_btn_ = nullptr;
    QPushButton* cite_btn_ = nullptr;
    QPushButton* similar_btn_ = nullptr;
    QPushButton* references_btn_ = nullptr;
    QPushButton* cited_by_btn_ = nullptr;
    QPushButton* coupling_btn_ = nullptr;

    QLabel* explore_heading_ = nullptr;
    QLabel* snippets_heading_ = nullptr;
    QWidget* snippets_box_ = nullptr;
    QVBoxLayout* snippets_layout_ = nullptr;

    QLabel* abstract_heading_ = nullptr;
    QLabel* abstract_val_ = nullptr;
    QPlainTextEdit* abstract_edit_ = nullptr;

    QFont current_font_;
    QString current_file_path_;
    QString saved_doi_;
    QString doi_resolver_;
    QString saved_arxiv_id_;
    QString saved_isbn_;
    std::optional<PaperDetails> current_details_;
    std::vector<TextSnippet> current_snippets_;

    QTimer* reflow_timer_ = nullptr;
    int laid_out_width_ = -1;
    int laid_out_min_height_ = 0;
    bool content_dirty_ = true;
    bool live_resize_active_ = false;
    bool pending_width_reflow_ = false;
    bool syncing_geometry_ = false;
    bool doi_fetching_ = false;
    bool arxiv_fetching_ = false;
    bool isbn_fetching_ = false;
    bool snippets_expanded_ = false;
};

}  // namespace mouse
