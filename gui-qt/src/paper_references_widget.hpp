#pragma once

#include "crossref.hpp"
#include "paper.hpp"

#include <QSet>
#include <QString>
#include <QWidget>
#include <cstdint>
#include <filesystem>
#include <vector>

class QAction;
class QFont;
class QHideEvent;
class QLabel;
class QLineEdit;
class QNetworkAccessManager;
class QNetworkReply;
class QNetworkRequest;
class QShowEvent;
class QTimer;
class QToolButton;
class QTreeWidget;
class QTreeWidgetItem;

namespace mouse {

/// Inspector tab displaying all parsed references of the selected paper.
class PaperReferencesWidget final : public QWidget {
    Q_OBJECT

public:
    explicit PaperReferencesWidget(QWidget* parent = nullptr);
    ~PaperReferencesWidget() override;

    void set_database_path(std::filesystem::path db_path);
    void set_doi_resolver(const QString& resolver);
    void set_resolve_non_pdf_on_double_click(bool enabled);
    void set_references(std::vector<PaperReference> refs);
    void clear();
    void apply_font(const QFont& base_font);

signals:
    void select_paper_requested(const QString& doc_id);
    void open_paper_in_tab_requested(const QString& doc_id);
    void open_paper_external_requested(const QString& doc_id);
    void search_title_requested(const QString& title);
    void status_message(const QString& msg);

protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    void rebuild_tree();
    void refresh_icons();
    void update_resolve_button();
    [[nodiscard]] int count_unresolved_doi_refs() const;
    void start_doi_resolution(bool manual_trigger);
    void abort_active_resolution();
    void send_openalex_batch(const QNetworkRequest& request, std::uint64_t generation,
                             const std::vector<QString>& batch_dois, const QString& oa_key);
    void start_next_crossref_step(std::uint64_t generation);
    void apply_resolved_metadata(const std::vector<ResolvedRefMetadata>& resolved,
                                 bool persist_to_db);
    void activate_item(QTreeWidgetItem* item);
    void show_context_menu(const QPoint& pos);
    [[nodiscard]] const PaperReference* ref_for_item(const QTreeWidgetItem* item) const noexcept;

    QLineEdit* filter_edit_ = nullptr;
    QAction* filter_icon_action_ = nullptr;
    QToolButton* in_library_btn_ = nullptr;
    QToolButton* resolve_dois_btn_ = nullptr;
    QLabel* summary_label_ = nullptr;
    QTreeWidget* tree_ = nullptr;
    QLabel* empty_label_ = nullptr;

    QNetworkAccessManager* nam_ = nullptr;
    QNetworkReply* active_reply_ = nullptr;
    QTimer* crossref_step_timer_ = nullptr;

    std::filesystem::path db_path_;
    QString doi_resolver_;
    bool resolve_non_pdf_on_double_click_ = true;
    std::vector<PaperReference> references_;
    std::vector<QString> pending_crossref_dois_;
    QSet<QString> attempted_dois_;
    std::uint64_t resolve_generation_ = 0;
    bool tree_dirty_ = false;
    bool auto_resolve_attempted_for_current_refs_ = false;
    bool resolution_in_progress_ = false;
};

}  // namespace mouse
