#pragma once

#include "settings.hpp"
#include "topic_map.hpp"

#include <QColor>
#include <QFont>
#include <QImage>
#include <QPainterPath>
#include <QPointF>
#include <QRectF>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QWidget>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <vector>

class QLabel;
class QLineEdit;
class QListWidget;
class QMainWindow;
class QMouseEvent;
class QPaintEvent;
class QPushButton;
class QResizeEvent;
class QSlider;
class QSpinBox;
class QSplitter;
class QThreadPool;
class QTimer;
class QToolButton;
class QWheelEvent;

namespace mouse {

/// Interactive 2D scatter & overlapping-topic contour canvas painted natively with QPainter.
class TopicMapCanvas final : public QWidget {
    Q_OBJECT

public:
    explicit TopicMapCanvas(QWidget* parent = nullptr);

    [[nodiscard]] static QColor group_color(int group_id, bool dark_theme);

    void set_data(TopicMapData map_data);
    void set_loading(bool loading, const QString& message = {});
    void set_active_group_filter(int group_id);
    void set_multi_group_only(bool enabled);
    void set_show_regions(bool enabled);
    void set_library_filter(bool active, const QSet<QString>& allowed_doc_ids);
    void set_selected_doc_id(const QString& doc_id);
    void set_isolate_selected(bool enabled);
    void clear_box_selection();

    void fit_to_view();
    void set_view_state(double zoom, double pan_x, double pan_y);
    [[nodiscard]] double zoom() const noexcept { return zoom_; }
    [[nodiscard]] QPointF pan() const noexcept { return pan_; }
    [[nodiscard]] bool has_fitted() const noexcept { return has_fitted_; }
    void apply_theme();

    [[nodiscard]] int hovered_point_index() const noexcept { return hovered_point_idx_; }
    [[nodiscard]] int hit_test_point_for_test(const QPointF& screen_pos) const {
        return hit_test_point(screen_pos);
    }
    [[nodiscard]] QPointF world_to_screen_for_test(double wx, double wy) const {
        return world_to_screen(wx, wy);
    }

signals:
    void paper_selected(const QString& doc_id);
    void papers_box_selected(const QStringList& doc_ids);
    void paper_activated(const QString& doc_id);
    void group_filter_changed(int group_id);

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    struct GroupPillBox {
        int group_id = -1;
        QRectF rect;
    };

    struct RegionContour {
        int group_id = -1;
        QPainterPath outer_path;
        QPainterPath inner_path;
    };

    static constexpr int kGridCols = 32;
    static constexpr int kGridRows = 32;
    static constexpr int kRegionMaxTexSize = 256;

    [[nodiscard]] QPointF world_to_screen(double wx, double wy) const noexcept;
    [[nodiscard]] QPointF screen_to_world(const QPointF& sp) const noexcept;
    [[nodiscard]] bool point_matches_filters(const TopicMapPoint& pt) const;
    [[nodiscard]] int hit_test_point(const QPointF& screen_pos) const;
    [[nodiscard]] int hit_test_group_pill(const QPointF& screen_pos) const;

    void rebuild_spatial_grid();
    void rebuild_search_matches();
    void rebuild_region_layer();
    void draw_tooltip_card(QPainter& p, const TopicMapPoint& pt, const QPointF& anchor_screen) const;

    TopicMapData data_;
    std::vector<bool> search_matches_;
    std::vector<int> spatial_grid_[kGridCols * kGridRows];
    double grid_min_x_ = -1.0;
    double grid_max_x_ = 1.0;
    double grid_min_y_ = -1.0;
    double grid_max_y_ = 1.0;

    std::vector<RegionContour> region_contours_;
    QRectF region_world_rect_;
    bool region_dirty_ = true;

    double zoom_ = 1.0;
    double fit_zoom_ = 1.0;
    QPointF pan_{0.0, 0.0};
    bool has_fitted_ = false;

    int active_group_filter_ = -1;
    bool multi_group_only_ = false;
    bool isolate_selected_ = false;
    bool show_regions_ = true;
    bool library_filter_active_ = false;
    QSet<QString> library_filter_ids_;
    QString selected_doc_id_;
    int selected_point_idx_ = -1;
    int hovered_point_idx_ = -1;
    int hovered_group_pill_ = -1;

    bool loading_ = false;
    QString loading_message_;

    bool dragging_ = false;
    bool box_selecting_ = false;
    QPointF box_start_;
    QPointF box_current_;
    QSet<QString> box_selected_ids_;
    QPointF press_pos_;
    QPointF last_mouse_pos_;
    double drag_distance_ = 0.0;

    std::vector<GroupPillBox> group_pill_boxes_;
};

/// Pinned workspace tab combining `TopicMapCanvas` with live grouping controls and side lists.
class TopicMapTab final : public QWidget {
    Q_OBJECT

public:
    explicit TopicMapTab(std::filesystem::path db_path, QWidget* parent = nullptr);
    ~TopicMapTab() override;

    void ensure_loaded();
    void select_doc_id(const QString& doc_id);
    void set_library_filter(bool active,
                            const QSet<QString>& allowed_doc_ids,
                            const QString& description = {});
    void reload_from_database();
    void invalidate_and_reload_if_visible(const std::filesystem::path& db_path);

    void apply_theme();
    void apply_ui_font(const QFont& font);
    [[nodiscard]] QByteArray save_dock_state() const;
    bool restore_dock_state(const QByteArray& state);
    [[nodiscard]] TopicMapViewState save_view_state() const;
    void restore_view_state(const TopicMapViewState& state);

    [[nodiscard]] TopicMapCanvas* canvas() const noexcept { return canvas_; }
    [[nodiscard]] QListWidget* groups_list() const noexcept { return groups_list_; }
    [[nodiscard]] QListWidget* papers_list() const noexcept { return papers_list_; }
    void set_data_for_test(std::vector<TopicMapInputDoc> inputs);

signals:
    void paper_open_requested(const QString& doc_id);
    void paper_reveal_in_library_requested(const QString& doc_id);
    void clear_library_filter_requested();
    void dock_layout_changed();

private:
    void setup_ui();
    void schedule_recluster();
    void launch_load_and_cluster(bool reload_db, bool auto_groups = false,
                                 bool force_recompute = false);
    void apply_computed_data(TopicMapData map_data, double elapsed_ms, bool fit_view,
                             bool sync_groups_spin = false);
    void populate_groups_list();
    void populate_papers_list();
    void reset_options();
    void update_status_label(double elapsed_ms);
    [[nodiscard]] TopicGroupingParams current_params() const;

    std::filesystem::path db_path_;
    std::vector<TopicMapInputDoc> cached_inputs_;
    bool has_loaded_ = false;
    bool is_loading_ = false;
    bool dirty_needs_reload_ = false;
    TopicMapData current_data_;
    double last_elapsed_ms_ = 0.0;

    int active_group_filter_ = -1;
    std::optional<int> cached_auto_num_groups_;
    bool library_filter_active_ = false;
    QSet<QString> library_filter_ids_;
    QString selected_doc_id_;
    QSet<QString> box_selected_ids_;
    std::optional<TopicMapViewState> pending_restored_camera_;

    std::shared_ptr<std::atomic<std::uint64_t>> compute_gen_;
    QThreadPool* worker_pool_ = nullptr;
    QTimer* recluster_timer_ = nullptr;

    QSpinBox* groups_spin_ = nullptr;
    QToolButton* auto_groups_btn_ = nullptr;
    QSlider* overlap_slider_ = nullptr;
    QLabel* overlap_value_label_ = nullptr;
    QToolButton* regions_btn_ = nullptr;
    QToolButton* multi_group_btn_ = nullptr;
    QToolButton* library_filter_chip_ = nullptr;
    QToolButton* fit_btn_ = nullptr;
    QToolButton* reset_btn_ = nullptr;
    QToolButton* refresh_btn_ = nullptr;
    QLabel* status_label_ = nullptr;

    QMainWindow* dock_host_ = nullptr;
    TopicMapCanvas* canvas_ = nullptr;
    QListWidget* groups_list_ = nullptr;
    QListWidget* papers_list_ = nullptr;
};

}  // namespace mouse
