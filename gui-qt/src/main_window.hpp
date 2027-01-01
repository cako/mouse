#pragma once

#include "citation.hpp"
#include "database.hpp"
#include "doi_crossref_dialog.hpp"
#include "gemini_client.hpp"
#include "search_completer_popup.hpp"
#include "search_query.hpp"
#include "settings.hpp"
#include "settings_dialog.hpp"
#include "update_checker.hpp"

#include <QHash>
#include <QMainWindow>
#include <QPointer>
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
class QDockWidget;
class QDragEnterEvent;
class QDropEvent;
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

class FamilyTreeTab;
class ImportActivityWidget;
class PaperDetailsWidget;
class PaperReferencesWidget;
class PaperTableModel;
class PdfThumbnailWidget;
class PdfViewerTab;
class SearchChipBar;
class SearchFilterPopover;
class TopicMapTab;
class UpdateChecker;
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

    void open_onboarding_dialog();
    void apply_target_screen();
    void open_standalone_file(const QString& file_path, bool switch_to_tab = true);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void moveEvent(QMoveEvent* event) override;
    void changeEvent(QEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
#ifdef Q_OS_WIN
    bool nativeEvent(const QByteArray& eventType, void* message, qintptr* result) override;
#endif

private slots:
    void run_query(bool immediate_sync = false);
    void open_file_dialog();
    void import_pdfs_dialog();
    void import_folder_dialog();
    void import_bibtex_dialog();
    void add_by_identifier_dialog();
    void sync_inbox();
    void attach_or_relocate_file_for_row(int row, bool relocate_mode);
    QString rename_document_to_canonical(const QString& doc_id,
                                         bool only_if_managed,
                                         bool show_dialogs);
    void reload_database();
    void open_selected_paper();
    void close_current_tab();
    void close_tab(int index);
    void show_context_menu(const QPoint& pos);
    void show_header_context_menu(const QPoint& pos);

private:
    enum class RelationMode {
        None,
        Similar,
        References,
        CitedBy,
        BibliographicCoupling,
        CoCited,
        AiSearch,
    };

    void setup_ui();
    void setup_menu_bar();
    void setup_shortcuts();
    void refresh_unresolved_badge_count();
    void update_window_controls();
    void update_title_brand_geometry();
#ifdef Q_OS_WIN
    void apply_windows_frameless_style();
#endif
    void toggle_maximize();
    void toggle_fullscreen();
    void set_theme_id(const QString& theme_id);
    void refresh_theme_icons();
    void set_pdf_open_mode(PdfOpenMode mode);
    void set_pdf_color_mode(PdfColorMode mode, bool propagate_to_tabs = true);
    void set_pdf_auto_detect_columns(bool enabled);
    void set_doi_resolver(const QString& resolver);
    void set_isbn_resolver(const QString& resolver);
    void set_search_resolver(const QString& resolver);
    void set_resolve_non_pdf_on_double_click(bool enabled);
    void set_zoom_level(int level, bool show_status);
    void adjust_zoom(int delta_steps);
    void reset_zoom();
    void apply_zoom(bool show_status = true);
    void restore_layout();
    void fit_columns_to_width(bool schedule_save = true);
    void restore_open_tabs();
    void schedule_layout_save();
    void capture_layout_into_settings();
    void persist_settings();
    void clear_inspector();
    void update_inspector_for_row(int row);
    void on_search_finished(std::uint64_t gen,
                            const QString& query_text,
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
    void sync_library_filter_to_map();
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
    void open_family_tree(const QString& doc_id);
    void select_paper_by_id(const QString& doc_id);
    void show_on_topic_map(const QString& doc_id);
    void record_paper_navigation(const QString& doc_id);
    void navigate_paper_history(int delta);
    void navigate_paper_back();
    void navigate_paper_forward();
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
    void open_api_keys_dialog();
    void open_settings_dialog();
    void open_settings_page(SettingsPage page);
    void set_link_labels(const LinkLabelChoice& choice);
    void update_chip_bar();
    void trigger_autocomplete(bool manual_trigger);
    void toggle_filter_popover();
    void set_ai_search_mode(bool enabled, bool run_if_non_empty);
    void refresh_active_search();
    void run_ai_search();
    void start_ai_embedding_stage(std::uint64_t gen,
                                  const QString& api_key,
                                  const QString& clean_question,
                                  const std::string& explicit_filter_query,
                                  const AiQueryUnderstanding& understanding);
    void start_ai_hybrid_retrieval(std::uint64_t gen,
                                   const QString& api_key,
                                   const QString& clean_question,
                                   const std::string& explicit_filter_query,
                                   const AiQueryUnderstanding& understanding,
                                   std::vector<std::vector<float>> query_embeddings);
    void on_ai_hybrid_search_finished(std::uint64_t gen,
                                      const QString& api_key,
                                      const QString& clean_question,
                                      const AiQueryUnderstanding& understanding,
                                      double elapsed_ms,
                                      std::expected<AiHybridSearchResult, std::string> res);
    void start_ai_synthesis_stage(std::uint64_t gen,
                                  const QString& api_key,
                                  const QString& clean_question);
    void show_ai_banner_message(const QString& mode_prop,
                                const QString& badge_text,
                                const QString& message,
                                const QString& answer_html = {});
    void apply_completion_suggestion(const SearchCompleterPopup::Suggestion& item);
    void on_remove_chip_requested(std::size_t span_start, std::size_t span_end);
    void on_edit_chip_requested(std::size_t span_start, std::size_t span_end);
    void on_clear_all_chips_requested();
    [[nodiscard]] int selected_row() const;
    [[nodiscard]] std::vector<int> selected_rows() const;
    void update_merge_action_state();
    void merge_selected_papers();
    void delete_selected_papers();
    void mark_documents_resolved(const std::vector<std::string>& doc_ids,
                                 const QString& focus_doc_id = {});

    std::filesystem::path db_path_;
    std::filesystem::path settings_path_;
    AppSettings settings_;
    std::optional<Database> db_;
    SearchFacets search_facets_;
    RelationMode relation_mode_ = RelationMode::None;
    QString relation_anchor_id_;
    QString relation_anchor_title_;
    QString last_inspected_key_;
    QString preserve_selection_id_;
    int preserve_scroll_value_ = -1;
    std::optional<int> pending_initial_scroll_y_;
    bool initial_scroll_restore_scheduled_ = false;
    std::vector<QString> paper_nav_history_;
    int paper_nav_index_ = -1;
    bool suppress_paper_nav_record_ = false;
    bool focus_table_on_search_done_ = false;
    double base_font_pt_ = 10.0;
    bool restoring_layout_ = true;
    bool fitting_columns_ = false;
    int last_table_viewport_width_ = -1;
    std::shared_ptr<std::atomic<std::uint64_t>> search_gen_;
    std::shared_ptr<std::atomic<std::uint64_t>> ai_search_gen_;
    std::uint64_t ai_synthesis_rev_ = 0;
    bool ai_search_mode_ = false;
    LlmProvider ai_search_provider_ = LlmProvider::Gemini;
    GeminiClient* gemini_client_ = nullptr;
    QHash<QString, std::vector<float>> ai_embedding_cache_;
    std::unordered_map<std::string, std::vector<AiChunkMatch>> ai_chunk_matches_;
    std::unordered_map<std::string, QString> ai_paper_reasons_;
    std::vector<std::string> ai_lexical_terms_;

    WorkspaceTabWidget* workspace_tabs_ = nullptr;
    QWidget* library_page_ = nullptr;
    TopicMapTab* map_tab_ = nullptr;
    QLineEdit* search_edit_ = nullptr;
    QToolButton* ai_search_btn_ = nullptr;
    QToolButton* no_pdf_btn_ = nullptr;
    QToolButton* add_filter_btn_ = nullptr;
    QToolButton* update_pill_ = nullptr;
    QAction* update_act_ = nullptr;
    std::optional<UpdateInfo> pending_update_;
    SearchChipBar* chip_bar_ = nullptr;
    SearchCompleterPopup* completer_popup_ = nullptr;
    SearchFilterPopover* filter_popover_ = nullptr;
    CompletionContext active_completion_ctx_;
    QToolButton* unresolved_btn_ = nullptr;
    QToolButton* unembedded_btn_ = nullptr;
    QAction* merge_menu_act_ = nullptr;
    QAction* delete_menu_act_ = nullptr;
    QFrame* relation_banner_ = nullptr;
    QLabel* relation_mode_badge_ = nullptr;
    QLabel* relation_label_ = nullptr;
    QLabel* ai_answer_label_ = nullptr;
    QPushButton* relation_clear_btn_ = nullptr;
    QMenu* file_menu_ = nullptr;
    QMenu* library_menu_ = nullptr;
    QMenu* settings_menu_ = nullptr;
    QWidget* title_brand_ = nullptr;
    QLabel* title_brand_icon_ = nullptr;
    QToolButton* win_max_btn_ = nullptr;
    bool title_drag_pending_ = false;
    QPoint title_drag_press_pos_;
    QPointer<QWidget> last_resize_cursor_widget_;
#ifdef Q_OS_WIN
    bool win_frame_initialized_ = false;
#endif
    QAction* fullscreen_act_ = nullptr;
    QAction* search_icon_action_ = nullptr;
    QMainWindow* library_dock_host_ = nullptr;
    QDockWidget* inspector_dock_ = nullptr;
    QDockWidget* thumbnail_dock_ = nullptr;
    QDockWidget* import_activity_dock_ = nullptr;
    QTabWidget* inspector_tabs_ = nullptr;
    PaperDetailsWidget* details_widget_ = nullptr;
    PaperReferencesWidget* references_widget_ = nullptr;
    PdfThumbnailWidget* thumbnail_widget_ = nullptr;
    QTableView* table_view_ = nullptr;
    PaperTableModel* model_ = nullptr;
    QThreadPool* search_pool_ = nullptr;
    QTimer* search_timer_ = nullptr;
    QTimer* layout_save_timer_ = nullptr;
    QTimer* import_reload_timer_ = nullptr;
    ImportActivityWidget* import_activity_ = nullptr;
    UpdateChecker* update_checker_ = nullptr;
    QHash<QWidget*, QPointer<QWidget>> pdf_tab_return_target_;
};

}  // namespace mouse
