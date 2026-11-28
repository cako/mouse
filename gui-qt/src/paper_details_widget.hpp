#pragma once

#include "paper.hpp"

#include <QScrollArea>
#include <QString>

class QFont;
class QFormLayout;
class QLabel;
class QPushButton;
class QWidget;

namespace mouse {

/// Mendeley-style bibliographic details pane for the currently selected paper.
class PaperDetailsWidget final : public QScrollArea {
    Q_OBJECT

public:
    explicit PaperDetailsWidget(QWidget* parent = nullptr);

    void set_details(const PaperDetails& details);
    void clear();
    void apply_font(const QFont& base_font);

signals:
    void open_pdf_requested();
    void find_similar_requested();
    void find_references_requested();
    void find_cited_by_requested();
    void status_message(const QString& msg);

private:
    void add_meta_row(const QString& label_text, QLabel* field_label);
    void set_form_row(QLabel* field_label, const QString& value, const QString& tooltip = {});
    void set_link_row(QLabel* field_label, const QString& display, const QString& url);

    QWidget* content_widget_ = nullptr;
    QLabel* empty_label_ = nullptr;
    QWidget* details_body_ = nullptr;

    QLabel* type_label_ = nullptr;
    QLabel* title_label_ = nullptr;
    QFormLayout* form_layout_ = nullptr;

    QLabel* authors_val_ = nullptr;
    QLabel* venue_val_ = nullptr;
    QLabel* date_val_ = nullptr;
    QLabel* publisher_val_ = nullptr;
    QLabel* doi_val_ = nullptr;
    QLabel* arxiv_val_ = nullptr;
    QLabel* keywords_val_ = nullptr;
    QLabel* file_val_ = nullptr;

    QPushButton* open_btn_ = nullptr;
    QPushButton* reveal_btn_ = nullptr;
    QPushButton* copy_path_btn_ = nullptr;
    QPushButton* similar_btn_ = nullptr;
    QPushButton* references_btn_ = nullptr;
    QPushButton* cited_by_btn_ = nullptr;

    QLabel* abstract_heading_ = nullptr;
    QLabel* abstract_val_ = nullptr;

    QString current_file_path_;
};

}  // namespace mouse
