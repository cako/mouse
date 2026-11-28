#pragma once

#include "paper.hpp"

#include <QString>
#include <QWidget>
#include <vector>

class QFont;
class QLabel;
class QLineEdit;
class QToolButton;
class QTreeWidget;
class QTreeWidgetItem;

namespace mouse {

/// Inspector tab displaying all parsed references of the selected paper.
class PaperReferencesWidget final : public QWidget {
    Q_OBJECT

public:
    explicit PaperReferencesWidget(QWidget* parent = nullptr);

    void set_references(std::vector<PaperReference> refs);
    void clear();
    void apply_font(const QFont& base_font);

signals:
    void select_paper_requested(const QString& doc_id);
    void open_paper_in_tab_requested(const QString& doc_id);
    void open_paper_external_requested(const QString& doc_id);
    void search_title_requested(const QString& title);
    void status_message(const QString& msg);

private:
    void rebuild_tree();
    void activate_item(QTreeWidgetItem* item);
    void show_context_menu(const QPoint& pos);
    [[nodiscard]] const PaperReference* ref_for_item(const QTreeWidgetItem* item) const noexcept;

    QLineEdit* filter_edit_ = nullptr;
    QToolButton* in_library_btn_ = nullptr;
    QLabel* summary_label_ = nullptr;
    QTreeWidget* tree_ = nullptr;
    QLabel* empty_label_ = nullptr;

    std::vector<PaperReference> references_;
};

}  // namespace mouse
