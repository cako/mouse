#pragma once

#include "database.hpp"

#include <QMainWindow>
#include <array>
#include <filesystem>
#include <optional>

class QLineEdit;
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
    explicit MainWindow(std::filesystem::path db_path, QWidget* parent = nullptr);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private slots:
    void run_query();
    void reload_database();
    void open_selected_paper();
    void show_context_menu(const QPoint& pos);

private:
    struct ScopeButton {
        SearchField field = SearchField::None;
        QToolButton* button = nullptr;
    };

    void setup_ui();
    void setup_shortcuts();
    void on_scope_button_clicked(SearchField clicked_field);
    void set_search_fields(SearchField fields);
    void sync_scope_buttons();
    void adjust_zoom(int delta_steps);
    void reset_zoom();
    void apply_zoom(bool show_status = true);
    void update_inspector_for_row(int row);
    void open_paper_row(int row);
    [[nodiscard]] int selected_row() const;

    static constexpr int kDefaultZoomSteps = 2;

    std::filesystem::path db_path_;
    std::optional<Database> db_;
    SearchField current_fields_ = SearchField::DefaultFields;
    double base_font_pt_ = 10.0;
    int zoom_steps_ = kDefaultZoomSteps;

    QLineEdit* search_edit_ = nullptr;
    std::array<ScopeButton, 4> scope_buttons_{};
    QTabWidget* inspector_tabs_ = nullptr;
    PaperDetailsWidget* details_widget_ = nullptr;
    PdfThumbnailWidget* thumbnail_widget_ = nullptr;
    QTableView* table_view_ = nullptr;
    PaperTableModel* model_ = nullptr;
    QTimer* search_timer_ = nullptr;
};

}  // namespace mouse
