#pragma once

#include "citation.hpp"
#include "database.hpp"
#include "doi_crossref_dialog.hpp"
#include "settings.hpp"

#include <QMainWindow>
#include <array>
#include <atomic>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class QAction;
class QCloseEvent;
class QFrame;
class QLabel;
class QLineEdit;
class QMenu;
class QMoveEvent;
class QPushButton;
class QResizeEvent;
class QSpinBox;
class QSplitter;
class QTabWidget;
class QTableView;
class QThreadPool;
class QTimer;
class QToolButton;

namespace mouse {

class PaperDetailsWidget;
class PaperReferencesWidget;
class PaperTableModel;
class PdfThumbnailWidget;
class PdfViewerTab;
class WorkspaceTabWidget;

/// Bare-bones paper search and launcher window backed by SQLite FTS5.
class MainWindow final : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(std::filesystem::path db_path,
                        std::filesystem::path settings_path,
                        AppSettings settings,
                        QWidget* parent = nullptr);
    ~MainWindow() override;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void moveEvent(QMoveEvent* event) override;

private slots:
    void run_query(bool immediate_sync = false);
    void reload_database();
    void open_selected_paper();
    void close_current_tab();
    void close_tab(int index);
    void show_context_menu(const QPoint& pos);

private:
    enum class RelationMode {
        None,
        Similar,
        References,
        CitedBy,
        BibliographicCoupling,
        CoCited,
    };

    struct ScopeButton {
        SearchField field = SearchField::None;
        QToolButton* button = nullptr;
    };

    void setup_ui();
    void setup_menu_bar();
    void setup_shortcuts();
    void on_scope_button_clicked(SearchField clicked_field);
    void set_search_fields(SearchField fields);
    void sync_scope_buttons();
    void refresh_unresolved_badge_count();
    void set_theme_id(const QString& theme_id);
    void sync_theme_menu_checks();
    void refresh_theme_icons();
    void set_pdf_open_mode(PdfOpenMode mode);
    void set_pdf_color_mode(PdfColorMode mode, bool propagate_to_tabs = true);
    void set_zoom_level(int level, bool show_status);
    void adjust_zoom(int delta_steps);
    void reset_zoom();
    void apply_zoom(bool show_status = true);
    void restore_layout();
    void restore_open_tabs();
    void schedule_layout_save();
    void capture_layout_into_settings();
    void persist_settings();
    void clear_inspector();
    void update_inspector_for_row(int row);
    void on_search_finished(std::uint64_t gen,
                            const QString& query_text,
                            SearchField fields,
                            double elapsed_ms,
                            std::expected<std::vector<Paper>, std::string> res);
    void show_similar_for_row(int row);
    void show_similar_for_rows(const std::vector<int>& rows);
    void show_references_for_row(int row);
    void show_cited_by_for_row(int row);
    void show_bibliographic_coupling_for_row(int row);
    void show_co_cited_for_row(int row);
    void reset_relation_banner();
    void clear_relation_mode();
    void apply_relation_results(RelationMode mode,
                                const QString& anchor_id,
                                const QString& anchor_title,
                                std::vector<Paper> papers,
                                bool show_metric_col,
                                const QString& metric_header,
                                const QString& mode_prop,
                                const QString& badge_text,
                                const QString& banner_text,
                                const QString& status_text);
    void open_paper_row(int row);
    void open_paper_in_tab(int row,
                           const QString& jump_search_term = {},
                           int target_occurrence = 0,
                           const QString& context_hint = {});
    PdfViewerTab* create_or_focus_pdf_tab(const QString& doc_id,
                                          const QString& title,
                                          const QString& file_path,
                                          bool switch_to_tab);
    void open_paper_external(int row);
    void open_paper_by_id_in_tab(const QString& doc_id,
                                 const QString& jump_search_term = {},
                                 int target_occurrence = 0,
                                 const QString& context_hint = {});
    void open_paper_by_id_external(const QString& doc_id);
    void select_paper_by_id(const QString& doc_id);
    void open_path_external(const QString& raw_path);
    void copy_citation_for_row(int row, CitationFormat fmt);
    void copy_citation_for_current(CitationFormat fmt);
    void edit_doi_for_row(int row, const QString& candidate_doi = {}, bool auto_fetch = false);
    void edit_metadata_lookup_for_row(int row,
                                      DoiCrossRefDialog::LookupMode mode,
                                      const QString& candidate_id = {},
                                      bool auto_fetch = false);
    void filter_by_author(const QString& author_name);
    void filter_by_keyword(const QString& keyword);
    void filter_by_title(const QString& title);
    [[nodiscard]] int selected_row() const;
    [[nodiscard]] std::vector<int> selected_rows() const;
    void update_merge_action_state();
    void merge_selected_papers();

    std::filesystem::path db_path_;
    std::filesystem::path settings_path_;
    AppSettings settings_;
    std::optional<Database> db_;
    SearchField current_fields_ = SearchField::DefaultFields;
    RelationMode relation_mode_ = RelationMode::None;
    QString relation_anchor_id_;
    QString relation_anchor_title_;
    QString last_inspected_key_;
    bool focus_table_on_search_done_ = false;
    double base_font_pt_ = 10.0;
    bool restoring_layout_ = true;
    std::shared_ptr<std::atomic<std::uint64_t>> search_gen_;

    WorkspaceTabWidget* workspace_tabs_ = nullptr;
    QWidget* library_page_ = nullptr;
    QLineEdit* search_edit_ = nullptr;
    QFrame* scope_frame_ = nullptr;
    std::array<ScopeButton, 4> scope_buttons_{};
    QToolButton* unresolved_btn_ = nullptr;
    QToolButton* merge_btn_ = nullptr;
    QAction* merge_menu_act_ = nullptr;
    QFrame* relation_banner_ = nullptr;
    QLabel* relation_mode_badge_ = nullptr;
    QLabel* relation_label_ = nullptr;
    QPushButton* relation_clear_btn_ = nullptr;
    QMenu* file_menu_ = nullptr;
    QMenu* settings_menu_ = nullptr;
    QMenu* theme_menu_ = nullptr;
    QAction* theme_auto_action_ = nullptr;
    QAction* theme_native_action_ = nullptr;
    std::vector<std::pair<QString, QAction*>> theme_id_actions_;
    QAction* search_icon_action_ = nullptr;
    std::array<QAction*, 2> pdf_open_actions_{};
    std::array<QAction*, 3> pdf_color_actions_{};
    QLabel* zoom_menu_label_ = nullptr;
    QSpinBox* zoom_spin_ = nullptr;
    QSplitter* main_splitter_ = nullptr;
    QSplitter* right_splitter_ = nullptr;
    QTabWidget* inspector_tabs_ = nullptr;
    PaperDetailsWidget* details_widget_ = nullptr;
    PaperReferencesWidget* references_widget_ = nullptr;
    PdfThumbnailWidget* thumbnail_widget_ = nullptr;
    QTableView* table_view_ = nullptr;
    PaperTableModel* model_ = nullptr;
    QThreadPool* search_pool_ = nullptr;
    QTimer* search_timer_ = nullptr;
    QTimer* layout_save_timer_ = nullptr;
};

}  // namespace mouse
