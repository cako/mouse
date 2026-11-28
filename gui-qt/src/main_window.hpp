#pragma once

#include "database.hpp"
#include "settings.hpp"

#include <QMainWindow>
#include <array>
#include <filesystem>
#include <optional>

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
class QTimer;
class QToolButton;

namespace mouse {

class PaperDetailsWidget;
class PaperTableModel;
class PdfThumbnailWidget;

/// Bare-bones paper search and launcher window backed by SQLite FTS5.
class MainWindow final : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(std::filesystem::path db_path,
                        std::filesystem::path settings_path,
                        AppSettings settings,
                        QWidget* parent = nullptr);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void moveEvent(QMoveEvent* event) override;

private slots:
    void run_query();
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
    void set_theme_mode(ThemeMode mode);
    void set_pdf_open_mode(PdfOpenMode mode);
    void set_zoom_level(int level, bool show_status);
    void adjust_zoom(int delta_steps);
    void reset_zoom();
    void apply_zoom(bool show_status = true);
    void restore_layout();
    void schedule_layout_save();
    void capture_layout_into_settings();
    void persist_settings();
    void update_inspector_for_row(int row);
    void show_similar_for_row(int row);
    void show_references_for_row(int row);
    void show_cited_by_for_row(int row);
    void clear_relation_mode();
    void apply_relation_results(RelationMode mode,
                                const QString& anchor_id,
                                const QString& anchor_title,
                                std::vector<Paper> papers,
                                bool show_similarity_col,
                                const QString& banner_text,
                                const QString& status_text);
    void open_paper_row(int row);
    void open_paper_in_tab(int row);
    void open_paper_external(int row);
    void open_path_external(const QString& raw_path);
    [[nodiscard]] int selected_row() const;

    std::filesystem::path db_path_;
    std::filesystem::path settings_path_;
    AppSettings settings_;
    std::optional<Database> db_;
    SearchField current_fields_ = SearchField::DefaultFields;
    RelationMode relation_mode_ = RelationMode::None;
    QString relation_anchor_id_;
    QString relation_anchor_title_;
    double base_font_pt_ = 10.0;
    bool restoring_layout_ = true;

    QTabWidget* workspace_tabs_ = nullptr;
    QWidget* library_page_ = nullptr;
    QLineEdit* search_edit_ = nullptr;
    std::array<ScopeButton, 4> scope_buttons_{};
    QFrame* relation_banner_ = nullptr;
    QLabel* relation_label_ = nullptr;
    QPushButton* relation_clear_btn_ = nullptr;
    QMenu* file_menu_ = nullptr;
    QMenu* settings_menu_ = nullptr;
    std::array<QAction*, 3> theme_actions_{};
    std::array<QAction*, 2> pdf_open_actions_{};
    QLabel* zoom_menu_label_ = nullptr;
    QSpinBox* zoom_spin_ = nullptr;
    QSplitter* main_splitter_ = nullptr;
    QSplitter* right_splitter_ = nullptr;
    QTabWidget* inspector_tabs_ = nullptr;
    PaperDetailsWidget* details_widget_ = nullptr;
    PdfThumbnailWidget* thumbnail_widget_ = nullptr;
    QTableView* table_view_ = nullptr;
    PaperTableModel* model_ = nullptr;
    QTimer* search_timer_ = nullptr;
    QTimer* layout_save_timer_ = nullptr;
};

}  // namespace mouse
