#include "topic_map_widget.hpp"

#include "database.hpp"
#include "icons.hpp"
#include "theme.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QDockWidget>
#include <QEvent>
#include <QFontMetrics>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QListWidgetItem>
#include <QMainWindow>
#include <QMenu>
#include <QMetaObject>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPaintEvent>
#include <QPixmap>
#include <QPointer>
#include <QResizeEvent>
#include <QRunnable>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QSplitter>
#include <QThreadPool>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace mouse {

namespace {

constexpr std::array<QRgb, 12> kDarkPalette = {{
    qRgb(96, 165, 250),   // Sky blue
    qRgb(52, 211, 153),   // Emerald
    qRgb(167, 139, 250),  // Violet
    qRgb(244, 114, 182),  // Pink
    qRgb(251, 146, 60),   // Orange
    qRgb(34, 211, 238),   // Cyan
    qRgb(250, 204, 21),   // Amber/Yellow
    qRgb(129, 140, 248),  // Indigo
    qRgb(163, 230, 53),   // Lime
    qRgb(248, 113, 113),  // Coral red
    qRgb(45, 212, 191),   // Teal
    qRgb(232, 121, 249),  // Fuchsia
}};

constexpr std::array<QRgb, 12> kLightPalette = {{
    qRgb(37, 99, 235),    // Cobalt blue
    qRgb(5, 150, 105),    // Emerald
    qRgb(124, 58, 237),   // Violet
    qRgb(219, 39, 119),   // Magenta/Pink
    qRgb(234, 88, 12),    // Deep orange
    qRgb(8, 145, 178),    // Cyan/Teal
    qRgb(202, 138, 4),    // Ochre/Gold
    qRgb(79, 70, 229),    // Indigo
    qRgb(101, 163, 13),   // Olive lime
    qRgb(220, 38, 38),    // Crimson
    qRgb(13, 148, 136),   // Teal
    qRgb(192, 38, 211),   // Orchid
}};

[[nodiscard]] QIcon color_swatch_icon(const QColor& color, int size_px = 12) {
    QPixmap pm(size_px * 2, size_px * 2);
    pm.setDevicePixelRatio(2.0);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(QPen(color.darker(130), 1.0));
    p.setBrush(color);
    p.drawEllipse(QRectF(1.5, 1.5, size_px - 3.0, size_px - 3.0));
    return QIcon(pm);
}

[[nodiscard]] double overlap_slider_to_ratio(int slider_val) {
    const int clamped = std::clamp(slider_val, 0, 100);
    // 0 -> 1.00 (no overlap), 45 -> ~0.7975 (balanced), 100 -> 0.55 (generous overlap)
    return 1.0 - 0.45 * (static_cast<double>(clamped) / 100.0);
}

}  // namespace

// ============================================================================
// TopicMapCanvas
// ============================================================================

TopicMapCanvas::TopicMapCanvas(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("topicMapCanvas"));
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setMinimumSize(240, 200);
}

QColor TopicMapCanvas::group_color(int group_id, bool dark_theme) {
    if (group_id < 0) {
        return dark_theme ? QColor(148, 163, 184) : QColor(100, 116, 139);
    }
    const auto& palette = dark_theme ? kDarkPalette : kLightPalette;
    const std::size_t idx = static_cast<std::size_t>(group_id) % palette.size();
    QColor base(palette[idx]);
    const int cycle = group_id / static_cast<int>(palette.size());
    if (cycle > 0) {
        int h = 0;
        int s = 0;
        int l = 0;
        base.getHsl(&h, &s, &l);
        h = (h + cycle * 19) % 360;
        l = std::clamp(dark_theme ? l - 12 : l + 12, 28, 220);
        base.setHsl(h, s, l);
    }
    return base;
}

void TopicMapCanvas::set_data(TopicMapData map_data) {
    data_ = std::move(map_data);
    hovered_point_idx_ = -1;
    hovered_group_pill_ = -1;
    selected_point_idx_ = -1;
    if (!selected_doc_id_.isEmpty()) {
        for (std::size_t i = 0; i < data_.points.size(); ++i) {
            if (data_.points[i].doc_id == selected_doc_id_) {
                selected_point_idx_ = static_cast<int>(i);
                break;
            }
        }
        if (selected_point_idx_ < 0) {
            selected_doc_id_.clear();
        }
    }

    rebuild_spatial_grid();
    rebuild_search_matches();
    region_dirty_ = true;

    if (!has_fitted_ && width() > 20 && height() > 20 && !data_.points.empty()) {
        fit_to_view();
    } else {
        update();
    }
}

void TopicMapCanvas::set_loading(bool loading, const QString& message) {
    loading_ = loading;
    loading_message_ = message;
    setCursor(loading ? Qt::BusyCursor : Qt::ArrowCursor);
    update();
}

void TopicMapCanvas::set_active_group_filter(int group_id) {
    if (active_group_filter_ == group_id) {
        return;
    }
    active_group_filter_ = group_id;
    region_dirty_ = true;
    update();
}

void TopicMapCanvas::set_multi_group_only(bool enabled) {
    if (multi_group_only_ == enabled) {
        return;
    }
    multi_group_only_ = enabled;
    update();
}

void TopicMapCanvas::set_show_regions(bool enabled) {
    if (show_regions_ == enabled) {
        return;
    }
    show_regions_ = enabled;
    if (show_regions_) {
        region_dirty_ = true;
    }
    update();
}

void TopicMapCanvas::set_library_filter(bool active, const QSet<QString>& allowed_doc_ids) {
    if (library_filter_active_ == active && library_filter_ids_ == allowed_doc_ids) {
        return;
    }
    library_filter_active_ = active;
    library_filter_ids_ = active ? allowed_doc_ids : QSet<QString>();
    rebuild_search_matches();
    update();
}

void TopicMapCanvas::set_selected_doc_id(const QString& doc_id) {
    if (selected_doc_id_ == doc_id) {
        return;
    }
    selected_doc_id_ = doc_id;
    selected_point_idx_ = -1;
    if (!selected_doc_id_.isEmpty()) {
        for (std::size_t i = 0; i < data_.points.size(); ++i) {
            if (data_.points[i].doc_id == selected_doc_id_) {
                selected_point_idx_ = static_cast<int>(i);
                break;
            }
        }
    } else {
        isolate_selected_ = false;
    }
    update();
}

void TopicMapCanvas::set_isolate_selected(bool enabled) {
    if (isolate_selected_ == enabled) {
        return;
    }
    isolate_selected_ = enabled;
    update();
}

void TopicMapCanvas::clear_box_selection() {
    if (box_selected_ids_.isEmpty() && !box_selecting_) {
        return;
    }
    box_selected_ids_.clear();
    box_selecting_ = false;
    update();
}

void TopicMapCanvas::fit_to_view() {
    if (data_.points.empty() || width() <= 10 || height() <= 10 || !isVisible()) {
        has_fitted_ = false;
        return;
    }

    const double span_x = std::max(10.0, data_.max_x - data_.min_x);
    const double span_y = std::max(10.0, data_.max_y - data_.min_y);
    const double cx = 0.5 * (data_.min_x + data_.max_x);
    const double cy = 0.5 * (data_.min_y + data_.max_y);

    constexpr double kPaddingRatio = 0.84;
    const double zx = (static_cast<double>(width()) * kPaddingRatio) / span_x;
    const double zy = (static_cast<double>(height()) * kPaddingRatio) / span_y;
    fit_zoom_ = std::max(0.02, std::min(zx, zy));
    zoom_ = fit_zoom_;
    pan_.setX(0.5 * static_cast<double>(width()) - cx * zoom_);
    pan_.setY(0.5 * static_cast<double>(height()) - cy * zoom_);
    has_fitted_ = true;
    update();
}

void TopicMapCanvas::set_view_state(double zoom, double pan_x, double pan_y) {
    if (!std::isfinite(zoom) || zoom <= 0.0 || !std::isfinite(pan_x) || !std::isfinite(pan_y)) {
        return;
    }
    zoom_ = std::clamp(zoom, 0.01, 50.0);
    pan_.setX(pan_x);
    pan_.setY(pan_y);
    has_fitted_ = true;
    update();
}

void TopicMapCanvas::apply_theme() {
    region_dirty_ = true;
    update();
}

QPointF TopicMapCanvas::world_to_screen(double wx, double wy) const noexcept {
    return QPointF(wx * zoom_ + pan_.x(), wy * zoom_ + pan_.y());
}

QPointF TopicMapCanvas::screen_to_world(const QPointF& sp) const noexcept {
    const double inv_z = (zoom_ > 1e-9) ? (1.0 / zoom_) : 1.0;
    return QPointF((sp.x() - pan_.x()) * inv_z, (sp.y() - pan_.y()) * inv_z);
}

bool TopicMapCanvas::point_matches_filters(const TopicMapPoint& pt) const {
    if (active_group_filter_ >= 0 && !pt.belongs_to_group(active_group_filter_)) {
        return false;
    }
    if (multi_group_only_ && pt.groups.size() < 2) {
        return false;
    }
    return true;
}

void TopicMapCanvas::rebuild_spatial_grid() {
    for (auto& cell : spatial_grid_) {
        cell.clear();
    }
    if (data_.points.empty()) {
        grid_min_x_ = -1.0;
        grid_max_x_ = 1.0;
        grid_min_y_ = -1.0;
        grid_max_y_ = 1.0;
        return;
    }

    grid_min_x_ = data_.min_x;
    grid_max_x_ = data_.max_x;
    grid_min_y_ = data_.min_y;
    grid_max_y_ = data_.max_y;

    const double span_x = std::max(1e-6, grid_max_x_ - grid_min_x_);
    const double span_y = std::max(1e-6, grid_max_y_ - grid_min_y_);

    for (std::size_t i = 0; i < data_.points.size(); ++i) {
        const auto& pt = data_.points[i];
        const int gx = std::clamp(
            static_cast<int>(((pt.x - grid_min_x_) / span_x) * (kGridCols - 1)), 0, kGridCols - 1);
        const int gy = std::clamp(
            static_cast<int>(((pt.y - grid_min_y_) / span_y) * (kGridRows - 1)), 0, kGridRows - 1);
        spatial_grid_[static_cast<std::size_t>(gy * kGridCols + gx)].push_back(static_cast<int>(i));
    }
}

void TopicMapCanvas::rebuild_search_matches() {
    search_matches_.assign(data_.points.size(), true);
    if (!library_filter_active_) {
        return;
    }
    for (std::size_t i = 0; i < data_.points.size(); ++i) {
        search_matches_[i] = library_filter_ids_.contains(data_.points[i].doc_id);
    }
}

namespace {

std::array<int, 3> box_radii_for_gauss(double sigma) {
    constexpr int kPasses = 3;
    const double w_ideal = std::sqrt((12.0 * sigma * sigma / kPasses) + 1.0);
    int wl = static_cast<int>(std::floor(w_ideal));
    if (wl % 2 == 0) {
        --wl;
    }
    wl = std::max(1, wl);
    const int wu = wl + 2;

    const double m_ideal =
        (12.0 * sigma * sigma - kPasses * wl * wl - 4.0 * kPasses * wl - 3.0 * kPasses) /
        (-4.0 * wl - 4.0);
    const int m = std::clamp(static_cast<int>(std::lround(m_ideal)), 0, kPasses);

    std::array<int, 3> radii{};
    for (int i = 0; i < kPasses; ++i) {
        const int w = (i < m) ? wl : wu;
        radii[static_cast<std::size_t>(i)] = (w - 1) / 2;
    }
    return radii;
}

void box_blur_h(const std::vector<float>& src, std::vector<float>& dst, int w, int h, int radius) {
    if (radius <= 0) {
        dst = src;
        return;
    }
    const double inv_diam = 1.0 / static_cast<double>(2 * radius + 1);
    for (int y = 0; y < h; ++y) {
        const std::size_t row = static_cast<std::size_t>(y * w);
        double acc = 0.0;
        for (int x = 0; x <= std::min(radius, w - 1); ++x) {
            acc += static_cast<double>(src[row + static_cast<std::size_t>(x)]);
        }
        for (int x = 0; x < w; ++x) {
            dst[row + static_cast<std::size_t>(x)] = static_cast<float>(acc * inv_diam);
            const int x_add = x + radius + 1;
            const int x_sub = x - radius;
            if (x_add < w) {
                acc += static_cast<double>(src[row + static_cast<std::size_t>(x_add)]);
            }
            if (x_sub >= 0) {
                acc -= static_cast<double>(src[row + static_cast<std::size_t>(x_sub)]);
            }
        }
    }
}

void box_blur_v(const std::vector<float>& src, std::vector<float>& dst, int w, int h, int radius) {
    if (radius <= 0) {
        dst = src;
        return;
    }
    const double inv_diam = 1.0 / static_cast<double>(2 * radius + 1);
    const std::size_t ws = static_cast<std::size_t>(w);
    for (int x = 0; x < w; ++x) {
        const std::size_t xs = static_cast<std::size_t>(x);
        double acc = 0.0;
        for (int y = 0; y <= std::min(radius, h - 1); ++y) {
            acc += static_cast<double>(src[static_cast<std::size_t>(y) * ws + xs]);
        }
        for (int y = 0; y < h; ++y) {
            dst[static_cast<std::size_t>(y) * ws + xs] = static_cast<float>(acc * inv_diam);
            const int y_add = y + radius + 1;
            const int y_sub = y - radius;
            if (y_add < h) {
                acc += static_cast<double>(src[static_cast<std::size_t>(y_add) * ws + xs]);
            }
            if (y_sub >= 0) {
                acc -= static_cast<double>(src[static_cast<std::size_t>(y_sub) * ws + xs]);
            }
        }
    }
}

QPainterPath build_iso_contour_path(const std::vector<float>& grid,
                                    int w,
                                    int h,
                                    float iso,
                                    const QRectF& world_rect) {
    QPainterPath path;
    path.setFillRule(Qt::OddEvenFill);
    if (w < 3 || h < 3 || iso <= 0.0f) {
        return path;
    }

    const double dx = world_rect.width() / static_cast<double>(w - 1);
    const double dy = world_rect.height() / static_cast<double>(h - 1);
    const double x0_w = world_rect.left();
    const double y0_w = world_rect.top();

    auto edge_key = [](bool is_horiz, int ex, int ey) -> std::uint64_t {
        return (static_cast<std::uint64_t>(is_horiz ? 1 : 0) << 32) |
               (static_cast<std::uint64_t>(static_cast<std::uint32_t>(ey)) << 16) |
               static_cast<std::uint64_t>(static_cast<std::uint32_t>(ex));
    };

    auto interp_t = [iso](float va, float vb) -> double {
        const float denom = vb - va;
        if (std::abs(denom) <= 1e-12f) {
            return 0.5;
        }
        return std::clamp(static_cast<double>((iso - va) / denom), 0.001, 0.999);
    };

    std::unordered_map<std::uint64_t, QPointF> edge_pos;
    std::unordered_map<std::uint64_t, std::array<std::uint64_t, 2>> adj;
    std::unordered_map<std::uint64_t, int> adj_count;

    auto add_segment = [&](std::uint64_t a, const QPointF& pa, std::uint64_t b, const QPointF& pb) {
        edge_pos.emplace(a, pa);
        edge_pos.emplace(b, pb);
        int& ca = adj_count[a];
        if (ca < 2) {
            adj[a][static_cast<std::size_t>(ca++)] = b;
        }
        int& cb = adj_count[b];
        if (cb < 2) {
            adj[b][static_cast<std::size_t>(cb++)] = a;
        }
    };

    const std::size_t ws = static_cast<std::size_t>(w);
    for (int y = 0; y < h - 1; ++y) {
        const std::size_t r0 = static_cast<std::size_t>(y) * ws;
        const std::size_t r1 = static_cast<std::size_t>(y + 1) * ws;
        for (int x = 0; x < w - 1; ++x) {
            const float tl = grid[r0 + static_cast<std::size_t>(x)];
            const float tr = grid[r0 + static_cast<std::size_t>(x + 1)];
            const float br = grid[r1 + static_cast<std::size_t>(x + 1)];
            const float bl = grid[r1 + static_cast<std::size_t>(x)];

            const int mask = (tl >= iso ? 8 : 0) | (tr >= iso ? 4 : 0) | (br >= iso ? 2 : 0) |
                             (bl >= iso ? 1 : 0);
            if (mask == 0 || mask == 15) {
                continue;
            }

            const std::uint64_t kT = edge_key(true, x, y);
            const std::uint64_t kB = edge_key(true, x, y + 1);
            const std::uint64_t kL = edge_key(false, x, y);
            const std::uint64_t kR = edge_key(false, x + 1, y);

            const QPointF pT(x0_w + (x + interp_t(tl, tr)) * dx, y0_w + y * dy);
            const QPointF pB(x0_w + (x + interp_t(bl, br)) * dx, y0_w + (y + 1) * dy);
            const QPointF pL(x0_w + x * dx, y0_w + (y + interp_t(tl, bl)) * dy);
            const QPointF pR(x0_w + (x + 1) * dx, y0_w + (y + interp_t(tr, br)) * dy);

            auto seg = [&](int e0, int e1) {
                const std::uint64_t keys[4] = {kT, kR, kB, kL};
                const QPointF pts[4] = {pT, pR, pB, pL};
                add_segment(keys[e0], pts[e0], keys[e1], pts[e1]);
            };

            // Edge indices: 0=T, 1=R, 2=B, 3=L
            switch (mask) {
                case 1:
                    seg(3, 2);
                    break;
                case 2:
                    seg(2, 1);
                    break;
                case 3:
                    seg(3, 1);
                    break;
                case 4:
                    seg(0, 1);
                    break;
                case 5: {
                    const float center = 0.25f * (tl + tr + br + bl);
                    if (center >= iso) {
                        seg(3, 0);
                        seg(2, 1);
                    } else {
                        seg(3, 2);
                        seg(0, 1);
                    }
                    break;
                }
                case 6:
                    seg(0, 2);
                    break;
                case 7:
                    seg(3, 0);
                    break;
                case 8:
                    seg(3, 0);
                    break;
                case 9:
                    seg(0, 2);
                    break;
                case 10: {
                    const float center = 0.25f * (tl + tr + br + bl);
                    if (center >= iso) {
                        seg(3, 2);
                        seg(0, 1);
                    } else {
                        seg(3, 0);
                        seg(2, 1);
                    }
                    break;
                }
                case 11:
                    seg(0, 1);
                    break;
                case 12:
                    seg(3, 1);
                    break;
                case 13:
                    seg(2, 1);
                    break;
                case 14:
                    seg(3, 2);
                    break;
                default:
                    break;
            }
        }
    }

    std::unordered_set<std::uint64_t> visited;
    visited.reserve(edge_pos.size());
    std::vector<QPointF> loop;

    for (const auto& [start_key, _] : adj) {
        if (visited.count(start_key) > 0) {
            continue;
        }
        loop.clear();
        std::uint64_t prev = std::numeric_limits<std::uint64_t>::max();
        std::uint64_t curr = start_key;

        while (true) {
            auto pos_it = edge_pos.find(curr);
            if (pos_it == edge_pos.end()) {
                break;
            }
            visited.insert(curr);
            loop.push_back(pos_it->second);

            auto adj_it = adj.find(curr);
            if (adj_it == adj.end()) {
                break;
            }
            const int cnt = adj_count[curr];
            std::uint64_t next = std::numeric_limits<std::uint64_t>::max();
            for (int i = 0; i < cnt; ++i) {
                const std::uint64_t cand = adj_it->second[static_cast<std::size_t>(i)];
                if (cand != prev && visited.count(cand) == 0) {
                    next = cand;
                    break;
                }
            }
            if (next == std::numeric_limits<std::uint64_t>::max()) {
                break;
            }
            prev = curr;
            curr = next;
        }

        const std::size_t n = loop.size();
        if (n < 3) {
            continue;
        }

        // Quadratic Bezier midpoint smoothing keeps curves silky at any zoom level.
        const QPointF first_mid = 0.5 * (loop[n - 1] + loop[0]);
        path.moveTo(first_mid);
        for (std::size_t i = 0; i < n; ++i) {
            const QPointF& p_curr = loop[i];
            const QPointF& p_next = loop[(i + 1) % n];
            path.quadTo(p_curr, 0.5 * (p_curr + p_next));
        }
        path.closeSubpath();
    }

    return path;
}

}  // namespace

void TopicMapCanvas::rebuild_region_layer() {
    region_dirty_ = false;
    region_contours_.clear();
    if (!show_regions_ || data_.points.empty() || data_.groups.empty()) {
        return;
    }

    const double span_x = std::max(20.0, data_.max_x - data_.min_x);
    const double span_y = std::max(20.0, data_.max_y - data_.min_y);
    const double pad_x = span_x * 0.22;
    const double pad_y = span_y * 0.22;
    region_world_rect_ =
        QRectF(data_.min_x - pad_x, data_.min_y - pad_y, span_x + 2.0 * pad_x, span_y + 2.0 * pad_y);

    // Match the texture aspect ratio to the world bounds so texels stay square.
    const double world_w = region_world_rect_.width();
    const double world_h = region_world_rect_.height();
    int tex_w = kRegionMaxTexSize;
    int tex_h = kRegionMaxTexSize;
    if (world_w >= world_h) {
        tex_h = std::max(128, static_cast<int>(std::lround(kRegionMaxTexSize * (world_h / world_w))));
    } else {
        tex_w = std::max(128, static_cast<int>(std::lround(kRegionMaxTexSize * (world_w / world_h))));
    }

    const int num_g = static_cast<int>(data_.groups.size());
    const std::size_t px_count = static_cast<std::size_t>(tex_w * tex_h);

    std::vector<std::vector<float>> density(static_cast<std::size_t>(num_g),
                                            std::vector<float>(px_count, 0.0f));
    std::vector<bool> group_has_points(static_cast<std::size_t>(num_g), false);

    // Bilinear splat each point into its group grids (O(1) per point).
    const double inv_w = 1.0 / world_w;
    const double inv_h = 1.0 / world_h;
    const double max_fx = static_cast<double>(tex_w - 1);
    const double max_fy = static_cast<double>(tex_h - 1);

    for (const TopicMapPoint& pt : data_.points) {
        const double fx =
            std::clamp(((pt.x - region_world_rect_.left()) * inv_w) * max_fx, 0.0, max_fx);
        const double fy =
            std::clamp(((pt.y - region_world_rect_.top()) * inv_h) * max_fy, 0.0, max_fy);
        const int x0 = static_cast<int>(std::floor(fx));
        const int y0 = static_cast<int>(std::floor(fy));
        const int x1 = std::min(tex_w - 1, x0 + 1);
        const int y1 = std::min(tex_h - 1, y0 + 1);
        const float tx = static_cast<float>(fx - x0);
        const float ty = static_cast<float>(fy - y0);
        const float w00 = (1.0f - tx) * (1.0f - ty);
        const float w10 = tx * (1.0f - ty);
        const float w01 = (1.0f - tx) * ty;
        const float w11 = tx * ty;

        const std::size_t r0 = static_cast<std::size_t>(y0 * tex_w);
        const std::size_t r1 = static_cast<std::size_t>(y1 * tex_w);

        for (const auto& [gid, score] : pt.groups) {
            if (gid < 0 || gid >= num_g) {
                continue;
            }
            if (active_group_filter_ >= 0 && gid != active_group_filter_) {
                continue;
            }
            const float weight = std::max(0.25f, score);
            const std::size_t gs = static_cast<std::size_t>(gid);
            group_has_points[gs] = true;
            auto& grid = density[gs];
            grid[r0 + static_cast<std::size_t>(x0)] += weight * w00;
            grid[r0 + static_cast<std::size_t>(x1)] += weight * w10;
            grid[r1 + static_cast<std::size_t>(x0)] += weight * w01;
            grid[r1 + static_cast<std::size_t>(x1)] += weight * w11;
        }
    }

    // Approximate an isotropic Gaussian KDE via 3 separable sliding-window box blurs (O(W*H)).
    const double sigma = std::max(2.0, static_cast<double>(kRegionMaxTexSize) * (7.5 / 180.0));
    const std::array<int, 3> radii = box_radii_for_gauss(sigma);
    std::vector<float> tmp(px_count, 0.0f);
    std::vector<float> max_d(static_cast<std::size_t>(num_g), 0.0f);

    for (int g = 0; g < num_g; ++g) {
        const std::size_t gs = static_cast<std::size_t>(g);
        if (!group_has_points[gs]) {
            continue;
        }
        auto& grid = density[gs];
        for (int r : radii) {
            box_blur_h(grid, tmp, tex_w, tex_h, r);
            box_blur_v(tmp, grid, tex_w, tex_h, r);
        }
        float mx = 0.0f;
        for (float v : grid) {
            if (v > mx) {
                mx = v;
            }
        }
        max_d[gs] = mx;
    }

    // Extract smooth vector iso-contours in world space so edges stay crisp at any zoom.
    region_contours_.reserve(static_cast<std::size_t>(num_g));
    for (int g = 0; g < num_g; ++g) {
        const std::size_t gs = static_cast<std::size_t>(g);
        const float mx = max_d[gs];
        if (mx <= 1e-5f) {
            continue;
        }
        auto& grid = density[gs];
        // Zero out the 1-px border so every contour loop is guaranteed closed.
        for (int x = 0; x < tex_w; ++x) {
            grid[static_cast<std::size_t>(x)] = 0.0f;
            grid[static_cast<std::size_t>((tex_h - 1) * tex_w + x)] = 0.0f;
        }
        for (int y = 0; y < tex_h; ++y) {
            grid[static_cast<std::size_t>(y * tex_w)] = 0.0f;
            grid[static_cast<std::size_t>(y * tex_w + (tex_w - 1))] = 0.0f;
        }

        RegionContour rc;
        rc.group_id = g;
        rc.outer_path = build_iso_contour_path(grid, tex_w, tex_h, mx * 0.16f, region_world_rect_);
        rc.inner_path = build_iso_contour_path(grid, tex_w, tex_h, mx * 0.48f, region_world_rect_);
        if (!rc.outer_path.isEmpty()) {
            region_contours_.push_back(std::move(rc));
        }
    }
}

int TopicMapCanvas::hit_test_point(const QPointF& screen_pos) const {
    if (data_.points.empty()) {
        return -1;
    }

    const double hit_radius_px = 14.0;
    const QPointF world_pos = screen_to_world(screen_pos);
    const double world_radius = hit_radius_px / std::max(1e-6, zoom_);

    const double span_x = std::max(1e-6, grid_max_x_ - grid_min_x_);
    const double span_y = std::max(1e-6, grid_max_y_ - grid_min_y_);

    const int gx0 = std::clamp(
        static_cast<int>(((world_pos.x() - world_radius - grid_min_x_) / span_x) * (kGridCols - 1)),
        0, kGridCols - 1);
    const int gx1 = std::clamp(
        static_cast<int>(((world_pos.x() + world_radius - grid_min_x_) / span_x) * (kGridCols - 1)),
        0, kGridCols - 1);
    const int gy0 = std::clamp(
        static_cast<int>(((world_pos.y() - world_radius - grid_min_y_) / span_y) * (kGridRows - 1)),
        0, kGridRows - 1);
    const int gy1 = std::clamp(
        static_cast<int>(((world_pos.y() + world_radius - grid_min_y_) / span_y) * (kGridRows - 1)),
        0, kGridRows - 1);

    int best_idx = -1;
    double best_dist_sq = hit_radius_px * hit_radius_px;
    bool best_is_active = false;

    for (int gy = gy0; gy <= gy1; ++gy) {
        for (int gx = gx0; gx <= gx1; ++gx) {
            for (int idx : spatial_grid_[static_cast<std::size_t>(gy * kGridCols + gx)]) {
                const TopicMapPoint& pt = data_.points[static_cast<std::size_t>(idx)];
                const QPointF sp = world_to_screen(pt.x, pt.y);
                const double dx = sp.x() - screen_pos.x();
                const double dy = sp.y() - screen_pos.y();
                const double d2 = dx * dx + dy * dy;
                if (d2 > hit_radius_px * hit_radius_px) {
                    continue;
                }
                const bool is_active =
                    point_matches_filters(pt) &&
                    (static_cast<std::size_t>(idx) >= search_matches_.size() ||
                     search_matches_[static_cast<std::size_t>(idx)]);
                if (best_idx < 0 || (is_active && !best_is_active) ||
                    (is_active == best_is_active && d2 < best_dist_sq)) {
                    best_idx = idx;
                    best_dist_sq = d2;
                    best_is_active = is_active;
                }
            }
        }
    }

    return best_idx;
}

int TopicMapCanvas::hit_test_group_pill(const QPointF& screen_pos) const {
    for (auto it = group_pill_boxes_.rbegin(); it != group_pill_boxes_.rend(); ++it) {
        if (it->rect.contains(screen_pos)) {
            return it->group_id;
        }
    }
    return -1;
}

void TopicMapCanvas::paintEvent(QPaintEvent* /*event*/) {
    const ThemeTokens& t = ThemeManager::instance().tokens();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    const int w = width();
    const int h = height();
    p.fillRect(rect(), t.bg_canvas);

    // Subtle cosmic dot grid
    const double grid_step = std::clamp(80.0 * (zoom_ / std::max(1e-4, fit_zoom_)), 24.0, 140.0);
    if (grid_step >= 20.0) {
        QColor grid_dot = t.text_muted;
        grid_dot.setAlpha(t.is_dark ? 28 : 24);
        p.setPen(Qt::NoPen);
        p.setBrush(grid_dot);
        const double ox = std::fmod(pan_.x(), grid_step);
        const double oy = std::fmod(pan_.y(), grid_step);
        const double start_x = (ox < 0.0) ? ox + grid_step : ox;
        const double start_y = (oy < 0.0) ? oy + grid_step : oy;
        for (double gx = start_x; gx < static_cast<double>(w); gx += grid_step) {
            for (double gy = start_y; gy < static_cast<double>(h); gy += grid_step) {
                p.drawEllipse(QPointF(gx, gy), 1.0, 1.0);
            }
        }
    }

    if (loading_ && data_.points.empty()) {
        p.setPen(t.text_secondary);
        p.setFont(ThemeManager::instance().ui_font(11.0, QFont::Medium));
        p.drawText(rect(), Qt::AlignCenter,
                   loading_message_.isEmpty() ? QStringLiteral("Computing topic groups...")
                                              : loading_message_);
        return;
    }

    if (data_.points.empty()) {
        p.setPen(t.text_muted);
        p.setFont(ThemeManager::instance().ui_font(10.5));
        p.drawText(rect(), Qt::AlignCenter,
                   QStringLiteral("No embedded papers found in the database.\n"
                                  "Generate embeddings with mouse-cli to populate the 2D Topic Map."));
        return;
    }

    if (region_dirty_) {
        rebuild_region_layer();
    }

    // 1. Overlapping vector topic density contours (razor sharp at any zoom level)
    if (show_regions_ && !region_contours_.empty()) {
        p.save();
        p.translate(pan_);
        p.scale(zoom_, zoom_);
        for (const RegionContour& rc : region_contours_) {
            const bool is_focused = (active_group_filter_ == rc.group_id);
            const QColor base_col = group_color(rc.group_id, t.is_dark);

            QColor fill = base_col;
            fill.setAlphaF(is_focused ? 0.20 : (t.is_dark ? 0.10 : 0.085));
            QColor stroke = base_col;
            stroke.setAlphaF(is_focused ? 0.45 : (t.is_dark ? 0.30 : 0.25));
            QPen pen(stroke, is_focused ? 1.8 : 1.3);
            pen.setCosmetic(true);
            pen.setJoinStyle(Qt::RoundJoin);
            p.setBrush(fill);
            p.setPen(pen);
            p.drawPath(rc.outer_path);

            if (!rc.inner_path.isEmpty()) {
                QColor inner_fill = base_col;
                inner_fill.setAlphaF(is_focused ? 0.10 : (t.is_dark ? 0.06 : 0.05));
                p.setBrush(inner_fill);
                p.setPen(Qt::NoPen);
                p.drawPath(rc.inner_path);
            }
        }
        p.restore();
    }

    // 2. Group tethers for selected / hovered multi-group paper
    auto draw_tethers_for = [&](int pt_idx) {
        if (pt_idx < 0 || static_cast<std::size_t>(pt_idx) >= data_.points.size()) {
            return;
        }
        const TopicMapPoint& pt = data_.points[static_cast<std::size_t>(pt_idx)];
        if (pt.groups.size() < 2) {
            return;
        }
        const QPointF p0 = world_to_screen(pt.x, pt.y);
        for (const auto& [gid, score] : pt.groups) {
            (void)score;
            if (gid < 0 || static_cast<std::size_t>(gid) >= data_.groups.size()) {
                continue;
            }
            const TopicGroup& grp = data_.groups[static_cast<std::size_t>(gid)];
            const QPointF p1 = world_to_screen(grp.centroid_x, grp.centroid_y);
            QColor col = group_color(gid, t.is_dark);
            col.setAlpha(185);
            QPen tether_pen(col, 1.6, Qt::DashLine, Qt::RoundCap);
            p.setPen(tether_pen);
            p.setBrush(Qt::NoBrush);
            QPainterPath curve;
            curve.moveTo(p0);
            const QPointF mid = 0.5 * (p0 + p1);
            const QPointF delta = p1 - p0;
            const QPointF ctrl(mid.x() - 0.14 * delta.y(), mid.y() + 0.14 * delta.x());
            curve.quadTo(ctrl, p1);
            p.drawPath(curve);
        }
    };
    draw_tethers_for(selected_point_idx_);
    if (hovered_point_idx_ != selected_point_idx_) {
        draw_tethers_for(hovered_point_idx_);
    }

    // 3. Paper dots (dimmed background first, active foreground next)
    const double rel_zoom = zoom_ / std::max(1e-4, fit_zoom_);
    // Group labels live in the side panel so the map stays unobstructed.
    group_pill_boxes_.clear();

    const double base_radius = std::clamp(4.4 * std::pow(rel_zoom, 0.28), 3.4, 10.0);
    const QColor outline_base = t.is_dark ? QColor(15, 23, 42, 210) : QColor(255, 255, 255, 230);
    const QColor multi_ring_col = t.is_dark ? QColor(248, 250, 252, 220) : QColor(15, 23, 42, 200);

    auto draw_point = [&](std::size_t idx, bool active_layer) {
        const TopicMapPoint& pt = data_.points[idx];
        const QPointF sp = world_to_screen(pt.x, pt.y);
        if (sp.x() < -24.0 || sp.x() > static_cast<double>(w) + 24.0 || sp.y() < -24.0 ||
            sp.y() > static_cast<double>(h) + 24.0) {
            return;
        }

        const bool matches_search =
            (idx >= search_matches_.size()) || search_matches_[idx];
        const bool is_active = point_matches_filters(pt) && matches_search;
        if (is_active != active_layer) {
            return;
        }

        const bool is_selected = (static_cast<int>(idx) == selected_point_idx_);
        const bool is_box_sel = box_selected_ids_.contains(pt.doc_id);
        const bool is_hovered = (static_cast<int>(idx) == hovered_point_idx_);
        const bool is_multi = pt.groups.size() > 1;
        const bool is_isolated_other =
            (isolate_selected_ && selected_point_idx_ >= 0 && !is_selected) ||
            (!box_selected_ids_.isEmpty() && !is_box_sel);

        double r = base_radius + (is_multi ? 0.9 : 0.0);
        if (is_selected || is_box_sel) {
            r += 2.2;
        } else if (is_hovered) {
            r += 1.8;
        }

        const double alpha = is_isolated_other ? 0.025 : (is_active ? 0.96 : 0.03);
        p.save();
        p.setOpacity(alpha);

        if (is_selected || is_box_sel || is_hovered) {
            QColor halo = (is_selected || is_box_sel) ? t.accent : t.text_primary;
            halo.setAlpha(95);
            p.setPen(QPen(halo, 3.2));
            p.setBrush(Qt::NoBrush);
            p.drawEllipse(sp, r + 3.0, r + 3.0);
        }

        const QRectF circle(sp.x() - r, sp.y() - r, r * 2.0, r * 2.0);
        if (pt.groups.size() <= 1) {
            const int gid = pt.primary_group();
            p.setPen(QPen(outline_base, 1.1));
            p.setBrush(group_color(gid, t.is_dark));
            p.drawEllipse(circle);
        } else {
            // Split-color pie segments proportional to group scores
            double sum_scores = 0.0;
            for (const auto& [gid, score] : pt.groups) {
                (void)gid;
                sum_scores += std::max(0.05, static_cast<double>(score));
            }
            int start_angle = 90 * 16;
            const int full_circle = 360 * 16;
            int accum_span = 0;
            for (std::size_t m = 0; m < pt.groups.size(); ++m) {
                const int gid = pt.groups[m].first;
                const double frac =
                    std::max(0.05, static_cast<double>(pt.groups[m].second)) / sum_scores;
                const int span = (m + 1 == pt.groups.size())
                                     ? (full_circle - accum_span)
                                     : static_cast<int>(std::lround(frac * full_circle));
                p.setPen(Qt::NoPen);
                p.setBrush(group_color(gid, t.is_dark));
                p.drawPie(circle, start_angle, span);
                start_angle += span;
                accum_span += span;
            }
            p.setPen(QPen(multi_ring_col, is_active ? 1.5 : 1.0));
            p.setBrush(Qt::NoBrush);
            p.drawEllipse(circle);
        }

        p.restore();
    };

    for (std::size_t i = 0; i < data_.points.size(); ++i) {
        draw_point(i, false);
    }
    for (std::size_t i = 0; i < data_.points.size(); ++i) {
        draw_point(i, true);
    }

    // Translucent right-click drag box selection marquee
    if (box_selecting_) {
        const QRectF sel_rect = QRectF(box_start_, box_current_).normalized();
        QColor fill = t.accent;
        fill.setAlpha(38);
        QColor border = t.accent;
        border.setAlpha(210);
        p.save();
        p.setBrush(fill);
        p.setPen(QPen(border, 1.4, Qt::DashLine));
        p.drawRoundedRect(sel_rect, 3.0, 3.0);
        p.restore();
    }

    // 5. Rich hover tooltip card
    if (hovered_point_idx_ >= 0 &&
        static_cast<std::size_t>(hovered_point_idx_) < data_.points.size()) {
        const TopicMapPoint& hovered_pt = data_.points[static_cast<std::size_t>(hovered_point_idx_)];
        const QPointF anchor = world_to_screen(hovered_pt.x, hovered_pt.y);
        draw_tooltip_card(p, hovered_pt, anchor);
    }

    // 6. Floating busy banner when recomputing over an already-rendered map
    if (loading_) {
        const QString msg = loading_message_.isEmpty() ? QStringLiteral("Computing topic groups...")
                                                       : loading_message_;
        const QFont msg_font = ThemeManager::instance().ui_font(9.5, QFont::DemiBold);
        const QFontMetrics fm(msg_font);
        const double pad_x = 16.0;
        const double badge_h = 30.0;
        const double badge_w = static_cast<double>(fm.horizontalAdvance(msg)) + 2.0 * pad_x;
        const QRectF badge_rect((static_cast<double>(width()) - badge_w) * 0.5, 14.0, badge_w,
                                badge_h);

        p.save();
        QColor bg = t.bg_elevated;
        bg.setAlpha(240);
        p.setBrush(bg);
        p.setPen(QPen(t.accent, 1.2));
        p.drawRoundedRect(badge_rect, badge_h * 0.5, badge_h * 0.5);
        p.setFont(msg_font);
        p.setPen(t.text_primary);
        p.drawText(badge_rect, Qt::AlignCenter, msg);
        p.restore();
    }
}

void TopicMapCanvas::draw_tooltip_card(QPainter& p,
                                       const TopicMapPoint& pt,
                                       const QPointF& anchor_screen) const {
    const ThemeTokens& t = ThemeManager::instance().tokens();
    const QFont title_font = ThemeManager::instance().ui_font(10.0, QFont::DemiBold);
    const QFont meta_font = ThemeManager::instance().ui_font(9.0);
    const QFont group_font = ThemeManager::instance().ui_font(9.0, QFont::Medium);
    const QFont hint_font = ThemeManager::instance().ui_font(8.2);

    const QFontMetrics title_fm(title_font);
    const QFontMetrics meta_fm(meta_font);
    const QFontMetrics grp_fm(group_font);
    const QFontMetrics hint_fm(hint_font);

    constexpr double kMaxCardWidth = 340.0;
    constexpr double kPadX = 12.0;
    constexpr double kPadY = 10.0;
    constexpr double kInnerW = kMaxCardWidth - 2.0 * kPadX;

    const QString raw_title =
        pt.title.trimmed().isEmpty() ? QStringLiteral("Untitled Document") : pt.title.trimmed();
    const QRect title_bound = title_fm.boundingRect(
        QRect(0, 0, static_cast<int>(kInnerW), title_fm.lineSpacing() * 3),
        Qt::TextWordWrap | Qt::AlignLeft, raw_title);
    const double title_h =
        std::min<double>(title_bound.height(), static_cast<double>(title_fm.lineSpacing() * 2 + 4));

    QStringList meta_parts;
    if (!pt.authors.trimmed().isEmpty()) {
        meta_parts.append(pt.authors.trimmed());
    }
    if (pt.year.has_value()) {
        meta_parts.append(QString::number(*pt.year));
    }
    if (!pt.venue.trimmed().isEmpty()) {
        meta_parts.append(pt.venue.trimmed());
    }
    const QString meta_line = meta_fm.elidedText(
        meta_parts.isEmpty() ? QStringLiteral("No bibliographic metadata")
                             : meta_parts.join(QStringLiteral(" · ")),
        Qt::ElideRight, static_cast<int>(kInnerW));

    const double groups_header_h = pt.groups.empty() ? 0.0 : static_cast<double>(grp_fm.height()) + 4.0;
    const double per_group_h = static_cast<double>(grp_fm.height()) + 3.0;
    const double groups_h = groups_header_h + static_cast<double>(pt.groups.size()) * per_group_h;

    const QString hint_text = QStringLiteral("Click to select · Double-click to open");
    const double hint_h = static_cast<double>(hint_fm.height()) + 4.0;

    double content_w = std::max(static_cast<double>(title_bound.width()),
                                static_cast<double>(meta_fm.horizontalAdvance(meta_line)));
    content_w = std::max(content_w, static_cast<double>(hint_fm.horizontalAdvance(hint_text)));

    struct GroupRowRender {
        QColor color;
        QString label;
        QString score_str;
    };
    std::vector<GroupRowRender> grp_rows;
    grp_rows.reserve(pt.groups.size());
    for (const auto& [gid, sc] : pt.groups) {
        QString glabel = QStringLiteral("Group %1").arg(gid + 1);
        if (gid >= 0 && static_cast<std::size_t>(gid) < data_.groups.size()) {
            glabel = data_.groups[static_cast<std::size_t>(gid)].label;
        }
        const QString sc_str = QString::number(static_cast<double>(sc), 'f', 2);
        const double row_w = 18.0 + grp_fm.horizontalAdvance(glabel) + 16.0 +
                             grp_fm.horizontalAdvance(sc_str);
        content_w = std::max(content_w, row_w);
        grp_rows.push_back(GroupRowRender{group_color(gid, t.is_dark), glabel, sc_str});
    }

    const double card_w = std::clamp(content_w + 2.0 * kPadX, 220.0, kMaxCardWidth);
    const double card_h =
        kPadY * 2.0 + title_h + 4.0 + static_cast<double>(meta_fm.height()) + 8.0 + groups_h + 6.0 +
        hint_h;

    double cx = anchor_screen.x() + 16.0;
    double cy = anchor_screen.y() - 0.5 * card_h;
    if (cx + card_w > static_cast<double>(width()) - 10.0) {
        cx = anchor_screen.x() - card_w - 16.0;
    }
    cx = std::clamp(cx, 10.0, std::max(10.0, static_cast<double>(width()) - card_w - 10.0));
    cy = std::clamp(cy, 10.0, std::max(10.0, static_cast<double>(height()) - card_h - 10.0));

    const QRectF card_rect(cx, cy, card_w, card_h);

    p.save();
    QColor bg = t.bg_elevated;
    bg.setAlpha(246);
    p.setPen(QPen(t.border_strong, 1.2));
    p.setBrush(bg);
    p.drawRoundedRect(card_rect, 8.0, 8.0);

    double y_cur = card_rect.top() + kPadY;
    const double left_x = card_rect.left() + kPadX;
    const double text_w = card_rect.width() - 2.0 * kPadX;

    p.setFont(title_font);
    p.setPen(t.text_primary);
    p.drawText(QRectF(left_x, y_cur, text_w, title_h),
               Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignTop, raw_title);
    y_cur += title_h + 4.0;

    p.setFont(meta_font);
    p.setPen(t.text_secondary);
    p.drawText(QRectF(left_x, y_cur, text_w, static_cast<double>(meta_fm.height())),
               Qt::AlignLeft | Qt::AlignVCenter, meta_line);
    y_cur += static_cast<double>(meta_fm.height()) + 8.0;

    if (!grp_rows.empty()) {
        p.setFont(group_font);
        p.setPen(t.text_muted);
        const QString grp_hdr =
            (grp_rows.size() > 1)
                ? QStringLiteral("Groups (%1 overlapping):").arg(grp_rows.size())
                : QStringLiteral("Group:");
        p.drawText(QRectF(left_x, y_cur, text_w, static_cast<double>(grp_fm.height())),
                   Qt::AlignLeft | Qt::AlignVCenter, grp_hdr);
        y_cur += groups_header_h;

        for (const GroupRowRender& row : grp_rows) {
            p.setPen(Qt::NoPen);
            p.setBrush(row.color);
            p.drawEllipse(QPointF(left_x + 5.0, y_cur + 0.5 * static_cast<double>(grp_fm.height())),
                          4.0, 4.0);

            const int score_w = grp_fm.horizontalAdvance(row.score_str);
            const QString elided_glabel = grp_fm.elidedText(
                row.label, Qt::ElideRight, std::max(40, static_cast<int>(text_w) - 18 - score_w - 8));
            p.setPen(t.text_primary);
            p.drawText(QRectF(left_x + 15.0, y_cur, text_w - 15.0 - score_w - 4.0,
                              static_cast<double>(grp_fm.height())),
                       Qt::AlignLeft | Qt::AlignVCenter, elided_glabel);

            p.setPen(t.text_muted);
            p.drawText(QRectF(left_x, y_cur, text_w, static_cast<double>(grp_fm.height())),
                       Qt::AlignRight | Qt::AlignVCenter, row.score_str);
            y_cur += per_group_h;
        }
        y_cur += 4.0;
    }

    p.setFont(hint_font);
    p.setPen(t.text_muted);
    p.drawText(QRectF(left_x, y_cur, text_w, static_cast<double>(hint_fm.height())),
               Qt::AlignLeft | Qt::AlignVCenter, hint_text);

    p.restore();
}

void TopicMapCanvas::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    if (!has_fitted_ && isVisible() && width() > 20 && height() > 20 && !data_.points.empty()) {
        fit_to_view();
    }
}

void TopicMapCanvas::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    if (!has_fitted_ && width() > 20 && height() > 20 && !data_.points.empty()) {
        fit_to_view();
    }
}

void TopicMapCanvas::mousePressEvent(QMouseEvent* event) {
    if (event != nullptr && event->button() == Qt::LeftButton) {
        dragging_ = true;
        press_pos_ = event->position();
        last_mouse_pos_ = event->position();
        drag_distance_ = 0.0;
        setCursor(Qt::ClosedHandCursor);
        event->accept();
        return;
    }
    if (event != nullptr && event->button() == Qt::RightButton) {
        box_selecting_ = true;
        box_start_ = event->position();
        box_current_ = event->position();
        setCursor(Qt::CrossCursor);
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}

void TopicMapCanvas::mouseMoveEvent(QMouseEvent* event) {
    if (event == nullptr) {
        return;
    }
    if (box_selecting_) {
        box_current_ = event->position();
        update();
        event->accept();
        return;
    }
    const QPointF pos = event->position();
    if (dragging_) {
        const QPointF delta = pos - last_mouse_pos_;
        pan_ += delta;
        drag_distance_ += std::hypot(delta.x(), delta.y());
        last_mouse_pos_ = pos;
        update();
        event->accept();
        return;
    }

    const int next_pt = hit_test_point(pos);
    const int next_pill = (next_pt >= 0) ? -1 : hit_test_group_pill(pos);
    if (next_pill != hovered_group_pill_ || next_pt != hovered_point_idx_) {
        hovered_group_pill_ = next_pill;
        hovered_point_idx_ = next_pt;
        if (hovered_group_pill_ >= 0 || hovered_point_idx_ >= 0) {
            setCursor(Qt::PointingHandCursor);
        } else {
            unsetCursor();
        }
        update();
    }
    event->accept();
}

void TopicMapCanvas::mouseReleaseEvent(QMouseEvent* event) {
    if (event != nullptr && event->button() == Qt::RightButton && box_selecting_) {
        box_selecting_ = false;
        box_current_ = event->position();
        unsetCursor();
        const QRectF sel_rect = QRectF(box_start_, box_current_).normalized();
        box_selected_ids_.clear();
        QStringList chosen;
        if (sel_rect.width() >= 6.0 || sel_rect.height() >= 6.0) {
            for (std::size_t i = 0; i < data_.points.size(); ++i) {
                const TopicMapPoint& pt = data_.points[i];
                const bool matches_search =
                    (i >= search_matches_.size()) || search_matches_[i];
                if (!point_matches_filters(pt) || !matches_search) {
                    continue;
                }
                if (sel_rect.contains(world_to_screen(pt.x, pt.y))) {
                    box_selected_ids_.insert(pt.doc_id);
                    chosen.append(pt.doc_id);
                }
            }
            isolate_selected_ = false;
        }
        emit papers_box_selected(chosen);
        update();
        event->accept();
        return;
    }
    if (event != nullptr && event->button() == Qt::LeftButton && dragging_) {
        dragging_ = false;
        const bool was_click = (drag_distance_ < 5.0);
        const QPointF pos = event->position();

        if (was_click) {
            const int hit_idx = hit_test_point(pos);
                if (hit_idx >= 0 && static_cast<std::size_t>(hit_idx) < data_.points.size()) {
                    isolate_selected_ = false;
                    selected_point_idx_ = hit_idx;
                    selected_doc_id_ = data_.points[static_cast<std::size_t>(hit_idx)].doc_id;
                    emit paper_selected(selected_doc_id_);
                    update();
                } else {
                    const int pill_gid = hit_test_group_pill(pos);
                    if (pill_gid >= 0) {
                        isolate_selected_ = false;
                        const int next_filter = (active_group_filter_ == pill_gid) ? -1 : pill_gid;
                        emit group_filter_changed(next_filter);
                    } else if (!selected_doc_id_.isEmpty() || isolate_selected_ ||
                               !box_selected_ids_.isEmpty()) {
                        isolate_selected_ = false;
                        box_selected_ids_.clear();
                        selected_point_idx_ = -1;
                        selected_doc_id_.clear();
                        emit papers_box_selected({});
                        emit paper_selected(QString());
                        update();
                    }
                }
        }

        const int pt_now = hit_test_point(pos);
        const int pill_now = (pt_now >= 0) ? -1 : hit_test_group_pill(pos);
        if (pill_now >= 0 || pt_now >= 0) {
            setCursor(Qt::PointingHandCursor);
        } else {
            unsetCursor();
        }
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void TopicMapCanvas::mouseDoubleClickEvent(QMouseEvent* event) {
    if (event != nullptr && event->button() == Qt::LeftButton) {
        const int hit_idx = hit_test_point(event->position());
        if (hit_idx >= 0 && static_cast<std::size_t>(hit_idx) < data_.points.size()) {
            selected_point_idx_ = hit_idx;
            selected_doc_id_ = data_.points[static_cast<std::size_t>(hit_idx)].doc_id;
            emit paper_selected(selected_doc_id_);
            emit paper_activated(selected_doc_id_);
            update();
            event->accept();
            return;
        }
    }
    QWidget::mouseDoubleClickEvent(event);
}

void TopicMapCanvas::wheelEvent(QWheelEvent* event) {
    if (event == nullptr) {
        return;
    }
    const double delta = static_cast<double>(event->angleDelta().y());
    if (std::abs(delta) < 1e-6) {
        QWidget::wheelEvent(event);
        return;
    }

    const double factor = std::pow(1.15, delta / 120.0);
    const double min_zoom = std::max(0.005, fit_zoom_ * 0.25);
    const double max_zoom = std::max(4.0, fit_zoom_ * 28.0);
    const double next_zoom = std::clamp(zoom_ * factor, min_zoom, max_zoom);
    if (std::abs(next_zoom - zoom_) < 1e-9) {
        return;
    }

    const QPointF cursor = event->position();
    const QPointF world_before = screen_to_world(cursor);
    zoom_ = next_zoom;
    pan_.setX(cursor.x() - world_before.x() * zoom_);
    pan_.setY(cursor.y() - world_before.y() * zoom_);
    update();
    event->accept();
}

void TopicMapCanvas::leaveEvent(QEvent* event) {
    if (hovered_point_idx_ != -1 || hovered_group_pill_ != -1) {
        hovered_point_idx_ = -1;
        hovered_group_pill_ = -1;
        update();
    }
    QWidget::leaveEvent(event);
}

// ============================================================================
// TopicMapTab
// ============================================================================

TopicMapTab::TopicMapTab(std::filesystem::path db_path, QWidget* parent)
    : QWidget(parent),
      db_path_(std::move(db_path)),
      compute_gen_(std::make_shared<std::atomic<std::uint64_t>>(0)) {
    setObjectName(QStringLiteral("topicMapTab"));

    worker_pool_ = new QThreadPool(this);
    worker_pool_->setMaxThreadCount(1);

    recluster_timer_ = new QTimer(this);
    recluster_timer_->setSingleShot(true);
    recluster_timer_->setInterval(120);
    connect(recluster_timer_, &QTimer::timeout, this, [this]() {
        if (has_loaded_ && !cached_inputs_.empty()) {
            launch_load_and_cluster(false);
        }
    });

    setup_ui();
    apply_theme();
}

TopicMapTab::~TopicMapTab() {
    if (recluster_timer_ != nullptr) {
        recluster_timer_->stop();
    }
    if (compute_gen_) {
        compute_gen_->fetch_add(1, std::memory_order_relaxed);
    }
    if (worker_pool_ != nullptr) {
        worker_pool_->clear();
        worker_pool_->waitForDone();
    }
}

void TopicMapTab::setup_ui() {
    auto* root_layout = new QVBoxLayout(this);
    root_layout->setContentsMargins(0, 0, 0, 0);
    root_layout->setSpacing(0);

    // Top control bar
    auto* toolbar = new QFrame(this);
    toolbar->setObjectName(QStringLiteral("topicMapToolbar"));
    auto* tb_layout = new QHBoxLayout(toolbar);
    tb_layout->setContentsMargins(10, 6, 10, 6);
    tb_layout->setSpacing(8);

    auto* groups_lbl = new QLabel(QStringLiteral("Groups:"), toolbar);
    groups_spin_ = new QSpinBox(toolbar);
    groups_spin_->setRange(2, 20);
    groups_spin_->setValue(10);
    groups_spin_->setToolTip(QStringLiteral("Number of automatic embedding topic groups"));

    auto_groups_btn_ = new QToolButton(toolbar);
    auto_groups_btn_->setText(QStringLiteral("Auto"));
    auto_groups_btn_->setCheckable(true);
    auto_groups_btn_->setAutoRaise(true);
    auto_groups_btn_->setToolTip(
        QStringLiteral("Automatically choose the optimal number of groups via elbow/Kneedle curvature"));

    auto* overlap_lbl = new QLabel(QStringLiteral("Overlap:"), toolbar);
    overlap_slider_ = new QSlider(Qt::Horizontal, toolbar);
    overlap_slider_->setRange(0, 100);
    overlap_slider_->setValue(45);
    overlap_slider_->setFixedWidth(100);
    overlap_slider_->setToolTip(
        QStringLiteral("How generously documents join multiple overlapping topic groups"));
    overlap_value_label_ = new QLabel(QStringLiteral("45%"), toolbar);
    overlap_value_label_->setMinimumWidth(34);

    regions_btn_ = new QToolButton(toolbar);
    regions_btn_->setText(QStringLiteral("Regions"));
    regions_btn_->setCheckable(true);
    regions_btn_->setChecked(true);
    regions_btn_->setAutoRaise(true);
    regions_btn_->setToolTip(QStringLiteral("Show overlapping translucent group contours"));

    multi_group_btn_ = new QToolButton(toolbar);
    multi_group_btn_->setText(QStringLiteral("Multi-group"));
    multi_group_btn_->setCheckable(true);
    multi_group_btn_->setChecked(false);
    multi_group_btn_->setAutoRaise(true);
    multi_group_btn_->setToolTip(QStringLiteral("Highlight only documents belonging to 2+ groups"));

    library_filter_chip_ = new QToolButton(toolbar);
    library_filter_chip_->setAutoRaise(true);
    library_filter_chip_->setToolTip(QStringLiteral("Click to clear the active Library filter"));
    library_filter_chip_->hide();

    fit_btn_ = new QToolButton(toolbar);
    fit_btn_->setText(QStringLiteral("Fit"));
    fit_btn_->setAutoRaise(true);
    fit_btn_->setToolTip(QStringLiteral("Fit all documents in view"));

    reset_btn_ = new QToolButton(toolbar);
    reset_btn_->setText(QStringLiteral("Reset"));
    reset_btn_->setAutoRaise(true);
    reset_btn_->setToolTip(QStringLiteral("Reset all map options and filters to defaults"));

    refresh_btn_ = new QToolButton(toolbar);
    refresh_btn_->setText(QStringLiteral("Refresh"));
    refresh_btn_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    refresh_btn_->setAutoRaise(true);
    refresh_btn_->setToolTip(QStringLiteral("Reload embeddings from database and recompute"));

    status_label_ = new QLabel(QStringLiteral("Open Map tab to compute topic groups"), toolbar);
    status_label_->setObjectName(QStringLiteral("topicMapStatus"));
    status_label_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    status_label_->setMinimumWidth(0);
    status_label_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

    tb_layout->addWidget(groups_lbl);
    tb_layout->addWidget(groups_spin_);
    tb_layout->addWidget(auto_groups_btn_);
    tb_layout->addSpacing(4);
    tb_layout->addWidget(overlap_lbl);
    tb_layout->addWidget(overlap_slider_);
    tb_layout->addWidget(overlap_value_label_);
    tb_layout->addSpacing(4);
    tb_layout->addWidget(regions_btn_);
    tb_layout->addWidget(multi_group_btn_);
    tb_layout->addWidget(library_filter_chip_);
    tb_layout->addWidget(fit_btn_);
    tb_layout->addWidget(reset_btn_);
    tb_layout->addWidget(refresh_btn_);
    tb_layout->addWidget(status_label_, 1);

    // Dockable map workspace: canvas in center, movable/floatable/tabbable side docks on right
    dock_host_ = new QMainWindow(this);
    dock_host_->setWindowFlags(Qt::Widget);
    dock_host_->setAnimated(false);
    dock_host_->setDockNestingEnabled(true);
    dock_host_->setObjectName(QStringLiteral("topicMapDockHost"));

    canvas_ = new TopicMapCanvas(dock_host_);
    dock_host_->setCentralWidget(canvas_);

    auto* groups_dock = new QDockWidget(QStringLiteral("Topic Groups"), dock_host_);
    groups_dock->setObjectName(QStringLiteral("topicGroupsDock"));
    groups_dock->setAllowedAreas(Qt::AllDockWidgetAreas);
    groups_dock->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable);
    groups_list_ = new QListWidget(groups_dock);
    groups_list_->setSelectionMode(QAbstractItemView::SingleSelection);
    groups_dock->setWidget(groups_list_);

    auto* papers_dock = new QDockWidget(QStringLiteral("Documents in View"), dock_host_);
    papers_dock->setObjectName(QStringLiteral("topicPapersDock"));
    papers_dock->setAllowedAreas(Qt::AllDockWidgetAreas);
    papers_dock->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable);
    papers_list_ = new QListWidget(papers_dock);
    papers_list_->setSelectionMode(QAbstractItemView::SingleSelection);
    papers_list_->setContextMenuPolicy(Qt::CustomContextMenu);
    papers_dock->setWidget(papers_list_);

    dock_host_->addDockWidget(Qt::RightDockWidgetArea, groups_dock);
    dock_host_->splitDockWidget(groups_dock, papers_dock, Qt::Vertical);
    dock_host_->resizeDocks({groups_dock, papers_dock}, {240, 360}, Qt::Vertical);
    dock_host_->resizeDocks({groups_dock}, {290}, Qt::Horizontal);

    connect(groups_dock, &QDockWidget::dockLocationChanged, this,
            [this](Qt::DockWidgetArea) { emit dock_layout_changed(); });
    connect(groups_dock, &QDockWidget::topLevelChanged, this,
            [this](bool) { emit dock_layout_changed(); });
    connect(papers_dock, &QDockWidget::dockLocationChanged, this,
            [this](Qt::DockWidgetArea) { emit dock_layout_changed(); });
    connect(papers_dock, &QDockWidget::topLevelChanged, this,
            [this](bool) { emit dock_layout_changed(); });

    root_layout->addWidget(toolbar);
    root_layout->addWidget(dock_host_, 1);

    // Control connections
    connect(groups_spin_, qOverload<int>(&QSpinBox::valueChanged), this, [this](int) {
        if (auto_groups_btn_ != nullptr && auto_groups_btn_->isChecked()) {
            const QSignalBlocker blocker(auto_groups_btn_);
            auto_groups_btn_->setChecked(false);
        }
        schedule_recluster();
    });

    connect(auto_groups_btn_, &QToolButton::clicked, this, [this]() {
        if (recluster_timer_ != nullptr) {
            recluster_timer_->stop();
        }
        if (auto_groups_btn_ != nullptr) {
            const QSignalBlocker blocker(auto_groups_btn_);
            auto_groups_btn_->setChecked(true);
        }
        if (has_loaded_ && !dirty_needs_reload_ && cached_auto_num_groups_.has_value()) {
            if (groups_spin_ != nullptr) {
                const QSignalBlocker blocker(groups_spin_);
                groups_spin_->setValue(*cached_auto_num_groups_);
            }
            launch_load_and_cluster(false, false);
            return;
        }
        launch_load_and_cluster(!has_loaded_, true);
    });

    connect(overlap_slider_, &QSlider::valueChanged, this, [this](int val) {
        overlap_value_label_->setText(QStringLiteral("%1%").arg(val));
        schedule_recluster();
    });

    connect(regions_btn_, &QToolButton::toggled, this, [this](bool checked) {
        canvas_->set_show_regions(checked);
    });

    connect(multi_group_btn_, &QToolButton::toggled, this, [this](bool checked) {
        canvas_->set_multi_group_only(checked);
        populate_papers_list();
    });

    connect(library_filter_chip_, &QToolButton::clicked, this,
            [this]() { emit clear_library_filter_requested(); });

    connect(fit_btn_, &QToolButton::clicked, canvas_, &TopicMapCanvas::fit_to_view);
    connect(reset_btn_, &QToolButton::clicked, this, &TopicMapTab::reset_options);
    connect(refresh_btn_, &QToolButton::clicked, this, &TopicMapTab::reload_from_database);

    // Canvas -> Tab sync
    connect(canvas_, &TopicMapCanvas::group_filter_changed, this, [this](int gid) {
        active_group_filter_ = gid;
        canvas_->set_active_group_filter(gid);
        {
            const QSignalBlocker blocker(groups_list_);
            for (int r = 0; r < groups_list_->count(); ++r) {
                if (QListWidgetItem* item = groups_list_->item(r)) {
                    if (item->data(Qt::UserRole).toInt() == gid) {
                        groups_list_->setCurrentRow(r);
                        break;
                    }
                }
            }
        }
        populate_papers_list();
    });

    connect(canvas_, &TopicMapCanvas::papers_box_selected, this, [this](const QStringList& ids) {
        box_selected_ids_.clear();
        for (const QString& id : ids) {
            box_selected_ids_.insert(id);
        }
        populate_papers_list();
        if (!ids.isEmpty() && status_label_ != nullptr) {
            status_label_->setText(
                QStringLiteral("%1 documents selected (click empty space to clear)").arg(ids.size()));
        }
    });

    connect(canvas_, &TopicMapCanvas::paper_selected, this, [this](const QString& doc_id) {
        selected_doc_id_ = doc_id;
        const QSignalBlocker blocker(papers_list_);
        if (doc_id.isEmpty()) {
            papers_list_->clearSelection();
            return;
        }
        for (int r = 0; r < papers_list_->count(); ++r) {
            if (QListWidgetItem* item = papers_list_->item(r)) {
                if (item->data(Qt::UserRole).toString() == doc_id) {
                    papers_list_->setCurrentRow(r);
                    papers_list_->scrollToItem(item);
                    break;
                }
            }
        }
    });

    connect(canvas_, &TopicMapCanvas::paper_activated, this,
            [this](const QString& doc_id) { emit paper_open_requested(doc_id); });

    // Sidebar -> Canvas sync
    connect(groups_list_, &QListWidget::currentItemChanged, this,
            [this](QListWidgetItem* current, QListWidgetItem* /*previous*/) {
                if (current == nullptr) {
                    return;
                }
                const int gid = current->data(Qt::UserRole).toInt();
                if (active_group_filter_ == gid) {
                    return;
                }
                active_group_filter_ = gid;
                canvas_->set_active_group_filter(gid);
                populate_papers_list();
            });

    connect(papers_list_, &QListWidget::currentItemChanged, this,
            [this](QListWidgetItem* current, QListWidgetItem* /*previous*/) {
                const QString doc_id =
                    (current != nullptr) ? current->data(Qt::UserRole).toString() : QString();
                if (doc_id.isEmpty() && current != nullptr) {
                    return;
                }
                selected_doc_id_ = doc_id;
                canvas_->set_selected_doc_id(selected_doc_id_);
            });

    connect(papers_list_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* item) {
        if (item == nullptr) {
            return;
        }
        const QString doc_id = item->data(Qt::UserRole).toString();
        if (!doc_id.isEmpty()) {
            emit paper_open_requested(doc_id);
        }
    });

    connect(papers_list_, &QListWidget::customContextMenuRequested, this,
            [this](const QPoint& pos) {
                QListWidgetItem* item = papers_list_->itemAt(pos);
                if (item == nullptr) {
                    return;
                }
                const QString doc_id = item->data(Qt::UserRole).toString();
                if (doc_id.isEmpty()) {
                    return;
                }
                papers_list_->setCurrentItem(item);

                QMenu menu(this);
                QAction* open_act = menu.addAction(QStringLiteral("Open Document"));
                QAction* reveal_act = menu.addAction(QStringLiteral("Show in Library"));
                QAction* chosen = menu.exec(papers_list_->viewport()->mapToGlobal(pos));
                if (chosen == open_act) {
                    emit paper_open_requested(doc_id);
                } else if (chosen == reveal_act) {
                    emit paper_reveal_in_library_requested(doc_id);
                }
            });
}

TopicGroupingParams TopicMapTab::current_params() const {
    TopicGroupingParams params;
    params.num_groups = (groups_spin_ != nullptr) ? groups_spin_->value() : 10;
    params.overlap_ratio =
        (overlap_slider_ != nullptr) ? overlap_slider_to_ratio(overlap_slider_->value()) : 0.80;
    params.max_groups_per_doc = 3;
    return params;
}

void TopicMapTab::ensure_loaded() {
    if (is_loading_) {
        return;
    }
    if (!has_loaded_ || dirty_needs_reload_) {
        launch_load_and_cluster(true, true);
    }
}

void TopicMapTab::select_doc_id(const QString& doc_id) {
    ensure_loaded();

    // Clear all active filters so only the requested document is highlighted.
    const bool had_filters =
        (active_group_filter_ != -1) ||
        (multi_group_btn_ != nullptr && multi_group_btn_->isChecked());
    active_group_filter_ = -1;
    if (multi_group_btn_ != nullptr) {
        const QSignalBlocker b(multi_group_btn_);
        multi_group_btn_->setChecked(false);
    }
    if (groups_list_ != nullptr) {
        const QSignalBlocker b(groups_list_);
        groups_list_->clearSelection();
        if (groups_list_->count() > 0) {
            groups_list_->setCurrentRow(0);
        }
    }
    if (canvas_ != nullptr) {
        canvas_->set_active_group_filter(-1);
        canvas_->set_multi_group_only(false);
    }
    if (library_filter_active_ && !library_filter_ids_.contains(doc_id)) {
        emit clear_library_filter_requested();
    } else if (had_filters) {
        populate_papers_list();
    }

    selected_doc_id_ = doc_id;
    if (canvas_ != nullptr) {
        canvas_->set_selected_doc_id(selected_doc_id_);
        canvas_->set_isolate_selected(!doc_id.isEmpty());
    }
    if (papers_list_ != nullptr) {
        const QSignalBlocker blocker(papers_list_);
        papers_list_->clearSelection();
        for (int i = 0; i < papers_list_->count(); ++i) {
            if (QListWidgetItem* item = papers_list_->item(i);
                item != nullptr && item->data(Qt::UserRole).toString() == doc_id) {
                papers_list_->setCurrentRow(i);
                papers_list_->scrollToItem(item);
                break;
            }
        }
    }
}

void TopicMapTab::set_library_filter(bool active,
                                     const QSet<QString>& allowed_doc_ids,
                                     const QString& description) {
    library_filter_active_ = active;
    library_filter_ids_ = active ? allowed_doc_ids : QSet<QString>();

    if (library_filter_chip_ != nullptr) {
        if (active) {
            library_filter_chip_->setText(
                QStringLiteral("Filter: %1 \u00D7").arg(library_filter_ids_.size()));
            const QString tip = description.trimmed().isEmpty()
                                    ? QStringLiteral("Active Library filter — click to clear")
                                    : QStringLiteral("Library filter: %1\nClick to clear")
                                          .arg(description.trimmed());
            library_filter_chip_->setToolTip(tip);
            library_filter_chip_->show();
        } else {
            library_filter_chip_->hide();
        }
    }

    if (canvas_ != nullptr) {
        canvas_->set_library_filter(active, library_filter_ids_);
    }
    populate_papers_list();
}

void TopicMapTab::reset_options() {
    if (recluster_timer_ != nullptr) {
        recluster_timer_->stop();
    }
    if (overlap_slider_ != nullptr) {
        const QSignalBlocker blocker(overlap_slider_);
        overlap_slider_->setValue(45);
    }
    if (overlap_value_label_ != nullptr) {
        overlap_value_label_->setText(QStringLiteral("45%"));
    }
    if (regions_btn_ != nullptr) {
        const QSignalBlocker blocker(regions_btn_);
        regions_btn_->setChecked(true);
    }
    if (multi_group_btn_ != nullptr) {
        const QSignalBlocker blocker(multi_group_btn_);
        multi_group_btn_->setChecked(false);
    }
    if (auto_groups_btn_ != nullptr) {
        const QSignalBlocker blocker(auto_groups_btn_);
        auto_groups_btn_->setChecked(true);
    }

    active_group_filter_ = -1;
    box_selected_ids_.clear();

    if (canvas_ != nullptr) {
        canvas_->set_show_regions(true);
        canvas_->set_multi_group_only(false);
        canvas_->set_active_group_filter(-1);
        canvas_->fit_to_view();
    }

    if (library_filter_active_) {
        emit clear_library_filter_requested();
    }

    if (has_loaded_ && !dirty_needs_reload_ && cached_auto_num_groups_.has_value()) {
        if (groups_spin_ != nullptr) {
            const QSignalBlocker blocker(groups_spin_);
            groups_spin_->setValue(*cached_auto_num_groups_);
        }
        launch_load_and_cluster(false, false);
    } else {
        if (groups_spin_ != nullptr) {
            const QSignalBlocker blocker(groups_spin_);
            groups_spin_->setValue(10);
        }
        launch_load_and_cluster(!has_loaded_, true);
    }
}

void TopicMapTab::reload_from_database() {
    cached_auto_num_groups_.reset();
    const bool keep_auto = auto_groups_btn_ != nullptr && auto_groups_btn_->isChecked();
    launch_load_and_cluster(true, /*auto_groups=*/keep_auto, /*force_recompute=*/true);
}

void TopicMapTab::invalidate_and_reload_if_visible(const std::filesystem::path& db_path) {
    db_path_ = db_path;
    cached_inputs_.clear();
    cached_auto_num_groups_.reset();
    has_loaded_ = false;
    dirty_needs_reload_ = true;
    if (isVisible()) {
        const bool keep_auto = auto_groups_btn_ != nullptr && auto_groups_btn_->isChecked();
        launch_load_and_cluster(true, keep_auto);
    }
}

void TopicMapTab::schedule_recluster() {
    if (recluster_timer_ != nullptr) {
        recluster_timer_->start();
    }
}

void TopicMapTab::launch_load_and_cluster(bool reload_db, bool auto_groups,
                                          bool force_recompute) {
    if (worker_pool_ == nullptr) {
        return;
    }

    const std::uint64_t next_gen = compute_gen_->fetch_add(1, std::memory_order_relaxed) + 1;
    is_loading_ = true;
    dirty_needs_reload_ = false;

    const QString loading_msg =
        reload_db
            ? (auto_groups ? QStringLiteral("Loading embeddings and finding optimal groups...")
                           : QStringLiteral("Loading embeddings and computing topic groups..."))
            : (auto_groups ? QStringLiteral("Finding optimal group count...")
                           : QStringLiteral("Recomputing groups..."));
    canvas_->set_loading(true, loading_msg);
    status_label_->setText(loading_msg);
    if (auto_groups_btn_ != nullptr) {
        auto_groups_btn_->setEnabled(false);
    }
    if (reset_btn_ != nullptr) {
        reset_btn_->setEnabled(false);
    }
    if (refresh_btn_ != nullptr) {
        refresh_btn_->setEnabled(false);
    }

    TopicGroupingParams params = current_params();
    params.auto_num_groups = auto_groups;
    const std::filesystem::path db_path_copy = db_path_;
    std::vector<TopicMapInputDoc> inputs_copy;
    if (!reload_db) {
        inputs_copy = cached_inputs_;
    }

    QPointer<TopicMapTab> guard(this);
    std::shared_ptr<std::atomic<std::uint64_t>> gen_ptr = compute_gen_;

    class InlineComputeRunnable final : public QRunnable {
    public:
        InlineComputeRunnable(std::filesystem::path path,
                              bool do_reload,
                              bool force_recompute,
                              std::vector<TopicMapInputDoc> cached,
                              TopicGroupingParams p,
                              std::shared_ptr<std::atomic<std::uint64_t>> g,
                              std::uint64_t tg,
                              QPointer<TopicMapTab> tgt)
            : path_(std::move(path)),
              do_reload_(do_reload),
              force_recompute_(force_recompute),
              cached_(std::move(cached)),
              params_(p),
              gen_(std::move(g)),
              task_gen_(tg),
              target_(std::move(tgt)) {}

        void run() override {
            if (gen_ && gen_->load(std::memory_order_relaxed) != task_gen_) {
                return;
            }
            const auto t0 = std::chrono::steady_clock::now();
            std::vector<TopicMapInputDoc> inputs;
            QString err;

            if (do_reload_) {
                auto opened = Database::open_readonly(path_);
                if (!opened) {
                    err = QString::fromStdString(opened.error());
                } else {
                    auto loaded = opened->load_topic_map_inputs();
                    if (!loaded) {
                        err = QString::fromStdString(loaded.error());
                    } else {
                        inputs = std::move(*loaded);
                    }
                }
            } else {
                inputs = std::move(cached_);
            }

            if (gen_ && gen_->load(std::memory_order_relaxed) != task_gen_) {
                return;
            }

            TopicMapData computed;
            if (err.isEmpty()) {
                const std::filesystem::path cache_path = default_topic_map_cache_path();
                const std::uint64_t fp = topic_map_inputs_fingerprint(inputs, params_);
                if (!force_recompute_) {
                    if (auto cached_data = load_topic_map_cache(cache_path, fp)) {
                        computed = std::move(*cached_data);
                    }
                }
                if (computed.points.empty() && !inputs.empty()) {
                    computed = compute_topic_map(inputs, params_);
                    save_topic_map_cache(cache_path, fp, computed);
                }
            }
            const auto t1 = std::chrono::steady_clock::now();
            const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

            if (gen_ && gen_->load(std::memory_order_relaxed) != task_gen_) {
                return;
            }

            QPointer<TopicMapTab> tgt = target_;
            std::shared_ptr<std::atomic<std::uint64_t>> gptr = gen_;
            const std::uint64_t expected = task_gen_;
            const bool store_inputs = do_reload_;
            const bool sync_groups = params_.auto_num_groups;

            if (!tgt.isNull()) {
                QMetaObject::invokeMethod(
                    tgt.data(),
                    [tgt, gptr, expected, store_inputs, sync_groups, in_vec = std::move(inputs),
                     out_data = std::move(computed), ms, err]() mutable {
                        if (tgt.isNull() ||
                            (gptr && gptr->load(std::memory_order_relaxed) != expected)) {
                            return;
                        }
                        tgt->is_loading_ = false;
                        tgt->canvas_->set_loading(false);
                        if (tgt->auto_groups_btn_ != nullptr) {
                            tgt->auto_groups_btn_->setEnabled(true);
                        }
                        if (tgt->reset_btn_ != nullptr) {
                            tgt->reset_btn_->setEnabled(true);
                        }
                        if (tgt->refresh_btn_ != nullptr) {
                            tgt->refresh_btn_->setEnabled(true);
                        }
                        if (!err.isEmpty()) {
                            tgt->status_label_->setText(err);
                            return;
                        }
                        if (store_inputs) {
                            tgt->cached_inputs_ = std::move(in_vec);
                            tgt->has_loaded_ = true;
                        }
                        tgt->apply_computed_data(std::move(out_data), ms, store_inputs,
                                                 sync_groups);
                    },
                    Qt::QueuedConnection);
            }
        }

    private:
        std::filesystem::path path_;
        bool do_reload_ = true;
        bool force_recompute_ = false;
        std::vector<TopicMapInputDoc> cached_;
        TopicGroupingParams params_;
        std::shared_ptr<std::atomic<std::uint64_t>> gen_;
        std::uint64_t task_gen_ = 0;
        QPointer<TopicMapTab> target_;
    };

    worker_pool_->start(new InlineComputeRunnable(db_path_copy, reload_db, force_recompute,
                                                  std::move(inputs_copy), params,
                                                  std::move(gen_ptr), next_gen, guard));
}

void TopicMapTab::set_data_for_test(std::vector<TopicMapInputDoc> inputs) {
    cached_inputs_ = std::move(inputs);
    has_loaded_ = true;
    dirty_needs_reload_ = false;
    is_loading_ = false;
    const auto t0 = std::chrono::steady_clock::now();
    TopicMapData computed = compute_topic_map(cached_inputs_, current_params());
    const auto t1 = std::chrono::steady_clock::now();
    const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    apply_computed_data(std::move(computed), ms, true);
}

void TopicMapTab::apply_computed_data(TopicMapData map_data, double elapsed_ms, bool fit_view,
                                      bool sync_groups_spin) {
    current_data_ = std::move(map_data);
    last_elapsed_ms_ = elapsed_ms;

    if (sync_groups_spin && current_data_.chosen_num_groups >= 2) {
        cached_auto_num_groups_ = current_data_.chosen_num_groups;
        if (groups_spin_ != nullptr) {
            const QSignalBlocker blocker(groups_spin_);
            groups_spin_->setValue(current_data_.chosen_num_groups);
        }
        if (auto_groups_btn_ != nullptr) {
            const QSignalBlocker blocker(auto_groups_btn_);
            auto_groups_btn_->setChecked(true);
        }
    }

    if (active_group_filter_ >= static_cast<int>(current_data_.groups.size())) {
        active_group_filter_ = -1;
    }

    canvas_->set_active_group_filter(active_group_filter_);
    if (!selected_doc_id_.isEmpty()) {
        canvas_->set_selected_doc_id(selected_doc_id_);
    }
    canvas_->set_data(current_data_);
    if (pending_restored_camera_.has_value() && pending_restored_camera_->zoom.has_value() &&
        pending_restored_camera_->pan_x.has_value() &&
        pending_restored_camera_->pan_y.has_value()) {
        canvas_->set_view_state(*pending_restored_camera_->zoom,
                                *pending_restored_camera_->pan_x,
                                *pending_restored_camera_->pan_y);
        pending_restored_camera_.reset();
    } else if (fit_view) {
        canvas_->fit_to_view();
    }

    populate_groups_list();
    populate_papers_list();
    update_status_label(elapsed_ms);
}

void TopicMapTab::populate_groups_list() {
    if (groups_list_ == nullptr) {
        return;
    }
    const QSignalBlocker blocker(groups_list_);
    groups_list_->clear();

    const bool dark = ThemeManager::instance().tokens().is_dark;
    auto* all_item = new QListWidgetItem(
        QStringLiteral("All Documents (%1)").arg(current_data_.points.size()), groups_list_);
    all_item->setData(Qt::UserRole, -1);

    int row_to_select = 0;
    for (const TopicGroup& grp : current_data_.groups) {
        const QString label = QStringLiteral("%1 (%2)").arg(grp.label).arg(grp.total_count);
        auto* item = new QListWidgetItem(
            color_swatch_icon(TopicMapCanvas::group_color(grp.id, dark)), label, groups_list_);
        item->setData(Qt::UserRole, grp.id);
        if (!grp.top_terms.isEmpty()) {
            item->setToolTip(QStringLiteral("%1\nPrimary: %2 · Total (with overlap): %3\nTerms: %4")
                                 .arg(grp.label)
                                 .arg(grp.primary_count)
                                 .arg(grp.total_count)
                                 .arg(grp.top_terms.join(QStringLiteral(", "))));
        }
        if (grp.id == active_group_filter_) {
            row_to_select = groups_list_->count() - 1;
        }
    }
    groups_list_->setCurrentRow(row_to_select);
}

void TopicMapTab::populate_papers_list() {
    if (papers_list_ == nullptr) {
        return;
    }
    const QSignalBlocker blocker(papers_list_);
    papers_list_->clear();

    const bool multi_only = (multi_group_btn_ != nullptr) && multi_group_btn_->isChecked();
    const bool dark = ThemeManager::instance().tokens().is_dark;

    constexpr int kMaxSidebarItems = 600;
    int total_matching = 0;
    int shown = 0;
    int row_to_select = -1;

    for (const TopicMapPoint& pt : current_data_.points) {
        if (!box_selected_ids_.isEmpty() && !box_selected_ids_.contains(pt.doc_id)) {
            continue;
        }
        if (active_group_filter_ >= 0 && !pt.belongs_to_group(active_group_filter_)) {
            continue;
        }
        if (multi_only && pt.groups.size() < 2) {
            continue;
        }
        if (library_filter_active_ && !library_filter_ids_.contains(pt.doc_id)) {
            continue;
        }

        ++total_matching;
        if (shown < kMaxSidebarItems) {
            QString text = pt.title.trimmed().isEmpty() ? pt.doc_id : pt.title.trimmed();
            if (pt.year.has_value()) {
                text += QStringLiteral(" (%1)").arg(*pt.year);
            }
            if (pt.groups.size() > 1) {
                text += QStringLiteral(" [%1 groups]").arg(pt.groups.size());
            }

            auto* item = new QListWidgetItem(
                color_swatch_icon(TopicMapCanvas::group_color(pt.primary_group(), dark), 10),
                text, papers_list_);
            item->setData(Qt::UserRole, pt.doc_id);
            item->setToolTip(pt.authors.isEmpty()
                                 ? pt.title
                                 : QStringLiteral("%1\n%2").arg(pt.title, pt.authors));
            if (!selected_doc_id_.isEmpty() && pt.doc_id == selected_doc_id_) {
                row_to_select = papers_list_->count() - 1;
            }
            ++shown;
        }
    }

    if (total_matching > kMaxSidebarItems) {
        auto* more_item = new QListWidgetItem(
            QStringLiteral("... and %1 more (filter to narrow)").arg(total_matching - kMaxSidebarItems),
            papers_list_);
        more_item->setFlags(Qt::NoItemFlags);
    }

    if (row_to_select >= 0) {
        papers_list_->setCurrentRow(row_to_select);
    }
}

void TopicMapTab::update_status_label(double elapsed_ms) {
    if (status_label_ == nullptr) {
        return;
    }
    if (current_data_.points.empty()) {
        status_label_->setText(QStringLiteral("No embedded documents"));
        return;
    }
    QString msg = QStringLiteral("%1 docs · %2 groups · %3 multi · %4 ms")
                      .arg(current_data_.points.size())
                      .arg(current_data_.groups.size())
                      .arg(current_data_.multi_group_doc_count)
                      .arg(elapsed_ms, 0, 'f', 0);
    if (current_data_.unembedded_count > 0) {
        msg += QStringLiteral(" · %1 unembedded").arg(current_data_.unembedded_count);
    }
    status_label_->setText(msg);
    status_label_->setToolTip(msg);
}

void TopicMapTab::apply_theme() {
    const ThemeTokens& t = ThemeManager::instance().tokens();
    if (refresh_btn_ != nullptr) {
        refresh_btn_->setIcon(icon(IconId::Refresh, t.text_secondary, 14));
    }
    if (canvas_ != nullptr) {
        canvas_->apply_theme();
    }
    if (has_loaded_) {
        populate_groups_list();
        populate_papers_list();
    }
}

void TopicMapTab::apply_ui_font(const QFont& font) {
    setFont(font);
    if (groups_list_ != nullptr) {
        groups_list_->setFont(font);
    }
    if (papers_list_ != nullptr) {
        papers_list_->setFont(font);
    }
    if (canvas_ != nullptr) {
        canvas_->update();
    }
}

QByteArray TopicMapTab::save_dock_state() const {
    return (dock_host_ != nullptr) ? dock_host_->saveState() : QByteArray();
}

bool TopicMapTab::restore_dock_state(const QByteArray& state) {
    if (dock_host_ == nullptr || state.isEmpty()) {
        return false;
    }
    return dock_host_->restoreState(state);
}

TopicMapViewState TopicMapTab::save_view_state() const {
    TopicMapViewState st;
    if (canvas_ != nullptr && (canvas_->has_fitted() || pending_restored_camera_.has_value())) {
        if (pending_restored_camera_.has_value() && pending_restored_camera_->zoom.has_value() &&
            pending_restored_camera_->pan_x.has_value() &&
            pending_restored_camera_->pan_y.has_value()) {
            st.zoom = pending_restored_camera_->zoom;
            st.pan_x = pending_restored_camera_->pan_x;
            st.pan_y = pending_restored_camera_->pan_y;
        } else {
            st.zoom = canvas_->zoom();
            st.pan_x = canvas_->pan().x();
            st.pan_y = canvas_->pan().y();
        }
    }
    if (active_group_filter_ >= 0) {
        st.active_group_filter = active_group_filter_;
    }
    if (multi_group_btn_ != nullptr) {
        st.multi_group_only = multi_group_btn_->isChecked();
    }
    if (regions_btn_ != nullptr) {
        st.show_regions = regions_btn_->isChecked();
    }
    st.selected_doc_id = selected_doc_id_;
    return st;
}

void TopicMapTab::restore_view_state(const TopicMapViewState& state) {
    active_group_filter_ = state.active_group_filter.value_or(-1);
    selected_doc_id_ = state.selected_doc_id;
    if (multi_group_btn_ != nullptr) {
        const QSignalBlocker blocker(multi_group_btn_);
        multi_group_btn_->setChecked(state.multi_group_only);
    }
    if (regions_btn_ != nullptr) {
        const QSignalBlocker blocker(regions_btn_);
        regions_btn_->setChecked(state.show_regions);
    }
    if (canvas_ != nullptr) {
        canvas_->set_multi_group_only(state.multi_group_only);
        canvas_->set_show_regions(state.show_regions);
        canvas_->set_active_group_filter(active_group_filter_);
        if (!selected_doc_id_.isEmpty()) {
            canvas_->set_selected_doc_id(selected_doc_id_);
        }
    }
    if (state.zoom.has_value() && state.pan_x.has_value() && state.pan_y.has_value()) {
        pending_restored_camera_ = state;
    } else {
        pending_restored_camera_.reset();
    }
}

}  // namespace mouse
