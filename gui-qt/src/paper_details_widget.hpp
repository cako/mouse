#pragma once

#include "citation.hpp"
#include "paper.hpp"

#include <QScrollArea>
#include <QString>
#include <optional>
#include <vector>

class QFont;
class QFormLayout;
class QLabel;
class QLineEdit;
class QPushButton;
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

    [[nodiscard]] const std::optional<PaperDetails>& current_details() const noexcept {
        return current_details_;
    }

signals:
    void open_pdf_requested();
    void find_similar_requested();
    void find_references_requested();
    void find_cited_by_requested();
    void find_coupling_requested();
    void author_clicked(const QString& author_name);
    void keyword_clicked(const QString& keyword);
    void snippet_clicked(const QString& search_term);
    void copy_citation_requested(CitationFormat format);
    void crossref_search_requested(const QString& candidate_doi);
    void status_message(const QString& msg);

private:
    void add_meta_row(const QString& label_text, QWidget* field_widget);
    void set_form_row(QLabel* field_label, const QString& value, const QString& tooltip = {});
    void set_rich_form_row(QLabel* field_label, const QString& html, const QString& tooltip = {});
    void set_link_row(QLabel* field_label, const QString& display, const QString& url);
    void set_doi_unlocked(bool unlocked);
    void update_doi_controls();
    void refresh_doi_icons();
    void clear_snippets();

    QWidget* content_widget_ = nullptr;
    QLabel* empty_label_ = nullptr;
    QWidget* details_body_ = nullptr;

    QLabel* type_label_ = nullptr;
    QLabel* status_badge_label_ = nullptr;
    QLabel* title_label_ = nullptr;
    QFormLayout* form_layout_ = nullptr;

    QLabel* authors_val_ = nullptr;
    QLabel* venue_val_ = nullptr;
    QLabel* date_val_ = nullptr;
    QLabel* publisher_val_ = nullptr;
    QWidget* doi_row_widget_ = nullptr;
    QLabel* doi_val_ = nullptr;
    QLineEdit* doi_edit_ = nullptr;
    QToolButton* doi_lock_btn_ = nullptr;
    QToolButton* doi_search_btn_ = nullptr;
    QLabel* arxiv_val_ = nullptr;
    QLabel* keywords_val_ = nullptr;
    QLabel* file_val_ = nullptr;

    QPushButton* open_btn_ = nullptr;
    QPushButton* reveal_btn_ = nullptr;
    QPushButton* copy_path_btn_ = nullptr;
    QPushButton* cite_btn_ = nullptr;
    QPushButton* similar_btn_ = nullptr;
    QPushButton* references_btn_ = nullptr;
    QPushButton* cited_by_btn_ = nullptr;
    QPushButton* coupling_btn_ = nullptr;

    QLabel* snippets_heading_ = nullptr;
    QWidget* snippets_box_ = nullptr;
    QVBoxLayout* snippets_layout_ = nullptr;

    QLabel* abstract_heading_ = nullptr;
    QLabel* abstract_val_ = nullptr;

    QFont current_font_;
    QString current_file_path_;
    QString saved_doi_;
    std::optional<PaperDetails> current_details_;
};

}  // namespace mouse
