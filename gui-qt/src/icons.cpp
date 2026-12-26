#include "icons.hpp"
#include "theme.hpp"

#include <QDir>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPolygonF>
#include <array>
#include <cstdint>
#include <unordered_map>

static void ensure_mouse_qt_icon_resources_loaded() {
    static const bool loaded = []() {
        Q_INIT_RESOURCE(resources);
        return true;
    }();
    (void)loaded;
}

namespace mouse {

namespace {

struct IconCacheKey {
    std::uint32_t id = 0;
    QRgb rgba = 0;
    int size_px = 16;

    bool operator==(const IconCacheKey& other) const noexcept {
        return id == other.id && rgba == other.rgba && size_px == other.size_px;
    }
};

struct IconCacheHash {
    std::size_t operator()(const IconCacheKey& k) const noexcept {
        std::size_t h = std::hash<std::uint32_t>{}(k.id);
        h ^= std::hash<QRgb>{}(k.rgba) + 0x9e3779b9 + (h << 6) + (h >> 2);
        h ^= std::hash<int>{}(k.size_px) + 0x9e3779b9 + (h << 6) + (h >> 2);
        return h;
    }
};

std::unordered_map<IconCacheKey, QIcon, IconCacheHash>& icon_cache() {
    static std::unordered_map<IconCacheKey, QIcon, IconCacheHash> cache;
    return cache;
}

void draw_icon_paths(QPainter& p, IconId id, const QColor& color) {
    // Drawn in normalized 16x16 coordinate space.
    QPen pen(color, 1.45, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);

    switch (id) {
        case IconId::Search: {
            p.drawEllipse(QPointF(7.0, 7.0), 4.4, 4.4);
            p.drawLine(QPointF(10.3, 10.3), QPointF(13.8, 13.8));
            break;
        }
        case IconId::AlertTriangle: {
            QPainterPath path;
            path.moveTo(8.0, 2.2);
            path.lineTo(14.0, 13.2);
            path.lineTo(2.0, 13.2);
            path.closeSubpath();
            p.drawPath(path);
            p.drawLine(QPointF(8.0, 6.2), QPointF(8.0, 9.4));
            p.setPen(Qt::NoPen);
            p.setBrush(color);
            p.drawEllipse(QPointF(8.0, 11.4), 0.85, 0.85);
            break;
        }
        case IconId::CircleDot: {
            p.drawEllipse(QPointF(8.0, 8.0), 5.0, 5.0);
            p.setPen(Qt::NoPen);
            p.setBrush(color);
            p.drawEllipse(QPointF(8.0, 8.0), 1.6, 1.6);
            break;
        }
        case IconId::Library: {
            p.drawRoundedRect(QRectF(2.5, 3.0, 3.0, 10.0), 0.7, 0.7);
            p.drawRoundedRect(QRectF(6.5, 3.0, 3.0, 10.0), 0.7, 0.7);
            p.drawLine(QPointF(10.8, 3.3), QPointF(13.6, 12.8));
            p.drawLine(QPointF(12.6, 2.8), QPointF(14.8, 10.2));
            break;
        }
        case IconId::FileText: {
            QPainterPath page;
            page.moveTo(4.0, 2.0);
            page.lineTo(10.0, 2.0);
            page.lineTo(13.0, 5.0);
            page.lineTo(13.0, 14.0);
            page.lineTo(4.0, 14.0);
            page.closeSubpath();
            p.drawPath(page);
            p.drawLine(QPointF(9.8, 2.2), QPointF(9.8, 5.2));
            p.drawLine(QPointF(9.8, 5.2), QPointF(12.8, 5.2));
            p.drawLine(QPointF(6.0, 8.0), QPointF(11.0, 8.0));
            p.drawLine(QPointF(6.0, 10.8), QPointF(10.0, 10.8));
            break;
        }
        case IconId::BookOpen: {
            QPainterPath left;
            left.moveTo(8.0, 4.2);
            left.quadTo(5.0, 2.8, 2.2, 3.6);
            left.lineTo(2.2, 12.6);
            left.quadTo(5.0, 11.8, 8.0, 13.2);
            p.drawPath(left);

            QPainterPath right;
            right.moveTo(8.0, 4.2);
            right.quadTo(11.0, 2.8, 13.8, 3.6);
            right.lineTo(13.8, 12.6);
            right.quadTo(11.0, 11.8, 8.0, 13.2);
            p.drawPath(right);
            p.drawLine(QPointF(8.0, 4.2), QPointF(8.0, 13.2));
            break;
        }
        case IconId::FolderOpen: {
            QPainterPath folder;
            folder.moveTo(2.0, 5.0);
            folder.lineTo(2.0, 12.6);
            folder.lineTo(12.4, 12.6);
            folder.lineTo(14.3, 6.8);
            folder.lineTo(4.6, 6.8);
            folder.lineTo(2.5, 12.2);
            p.drawPath(folder);
            p.drawLine(QPointF(2.0, 5.0), QPointF(2.0, 3.6));
            p.drawLine(QPointF(2.0, 3.6), QPointF(6.2, 3.6));
            p.drawLine(QPointF(6.2, 3.6), QPointF(7.6, 5.0));
            p.drawLine(QPointF(7.6, 5.0), QPointF(12.8, 5.0));
            p.drawLine(QPointF(12.8, 5.0), QPointF(12.8, 6.6));
            break;
        }
        case IconId::Copy: {
            p.drawRoundedRect(QRectF(5.5, 5.5, 8.0, 8.5), 1.3, 1.3);
            QPainterPath back;
            back.moveTo(3.8, 10.5);
            back.lineTo(2.8, 10.5);
            back.lineTo(2.8, 2.8);
            back.lineTo(10.2, 2.8);
            back.lineTo(10.2, 3.8);
            p.drawPath(back);
            break;
        }
        case IconId::Quote: {
            p.drawRoundedRect(QRectF(2.5, 4.5, 4.2, 4.2), 1.0, 1.0);
            p.drawLine(QPointF(6.7, 8.6), QPointF(4.8, 11.8));
            p.drawRoundedRect(QRectF(9.3, 4.5, 4.2, 4.2), 1.0, 1.0);
            p.drawLine(QPointF(13.5, 8.6), QPointF(11.6, 11.8));
            break;
        }
        case IconId::Sparkles: {
            QPainterPath star;
            star.moveTo(8.0, 2.0);
            star.lineTo(9.3, 6.7);
            star.lineTo(14.0, 8.0);
            star.lineTo(9.3, 9.3);
            star.lineTo(8.0, 14.0);
            star.lineTo(6.7, 9.3);
            star.lineTo(2.0, 8.0);
            star.lineTo(6.7, 6.7);
            star.closeSubpath();
            p.drawPath(star);
            break;
        }
        case IconId::References: {
            p.drawLine(QPointF(3.0, 4.5), QPointF(13.0, 4.5));
            p.drawLine(QPointF(3.0, 8.0), QPointF(11.0, 8.0));
            p.drawLine(QPointF(3.0, 11.5), QPointF(9.0, 11.5));
            p.drawLine(QPointF(11.0, 11.5), QPointF(13.8, 11.5));
            p.drawLine(QPointF(12.4, 10.0), QPointF(13.8, 11.5));
            p.drawLine(QPointF(12.4, 13.0), QPointF(13.8, 11.5));
            break;
        }
        case IconId::CitedBy: {
            p.drawLine(QPointF(3.0, 12.0), QPointF(13.0, 12.0));
            p.drawLine(QPointF(8.0, 10.0), QPointF(8.0, 3.0));
            p.drawLine(QPointF(5.0, 5.8), QPointF(8.0, 2.8));
            p.drawLine(QPointF(11.0, 5.8), QPointF(8.0, 2.8));
            break;
        }
        case IconId::SharedRefs: {
            p.drawEllipse(QPointF(5.8, 8.0), 3.6, 3.6);
            p.drawEllipse(QPointF(10.2, 8.0), 3.6, 3.6);
            break;
        }
        case IconId::Lock: {
            p.drawArc(QRectF(4.8, 2.2, 6.4, 6.2), 0, 180 * 16);
            p.drawLine(QPointF(4.8, 5.2), QPointF(4.8, 7.2));
            p.drawLine(QPointF(11.2, 5.2), QPointF(11.2, 7.2));
            p.drawRoundedRect(QRectF(3.5, 7.2, 9.0, 6.6), 1.5, 1.5);
            p.setPen(Qt::NoPen);
            p.setBrush(color);
            p.drawEllipse(QPointF(8.0, 10.5), 1.0, 1.0);
            break;
        }
        case IconId::Unlock: {
            p.drawArc(QRectF(4.8, 2.0, 6.4, 6.2), 15 * 16, 165 * 16);
            p.drawLine(QPointF(4.8, 5.2), QPointF(4.8, 7.2));
            p.drawRoundedRect(QRectF(3.5, 7.2, 9.0, 6.6), 1.5, 1.5);
            p.setPen(Qt::NoPen);
            p.setBrush(color);
            p.drawEllipse(QPointF(8.0, 10.5), 1.0, 1.0);
            break;
        }
        case IconId::Refresh: {
            p.drawArc(QRectF(3.0, 3.0, 10.0, 10.0), 35 * 16, 285 * 16);
            p.drawLine(QPointF(11.5, 2.6), QPointF(13.2, 5.2));
            p.drawLine(QPointF(13.2, 5.2), QPointF(10.3, 5.8));
            break;
        }
        case IconId::Sidebar: {
            p.drawRoundedRect(QRectF(2.2, 2.8, 11.6, 10.4), 1.5, 1.5);
            p.drawLine(QPointF(6.2, 2.8), QPointF(6.2, 13.2));
            break;
        }
        case IconId::ChevronLeft: {
            p.drawLine(QPointF(10.0, 3.2), QPointF(5.5, 8.0));
            p.drawLine(QPointF(5.5, 8.0), QPointF(10.0, 12.8));
            break;
        }
        case IconId::ChevronRight: {
            p.drawLine(QPointF(6.0, 3.2), QPointF(10.5, 8.0));
            p.drawLine(QPointF(10.5, 8.0), QPointF(6.0, 12.8));
            break;
        }
        case IconId::Minus: {
            p.drawLine(QPointF(3.5, 8.0), QPointF(12.5, 8.0));
            break;
        }
        case IconId::Plus: {
            p.drawLine(QPointF(3.5, 8.0), QPointF(12.5, 8.0));
            p.drawLine(QPointF(8.0, 3.5), QPointF(8.0, 12.5));
            break;
        }
        case IconId::FitWidth: {
            p.drawLine(QPointF(2.2, 3.5), QPointF(2.2, 12.5));
            p.drawLine(QPointF(13.8, 3.5), QPointF(13.8, 12.5));
            p.drawLine(QPointF(4.2, 8.0), QPointF(11.8, 8.0));
            p.drawLine(QPointF(5.8, 6.2), QPointF(4.0, 8.0));
            p.drawLine(QPointF(5.8, 9.8), QPointF(4.0, 8.0));
            p.drawLine(QPointF(10.2, 6.2), QPointF(12.0, 8.0));
            p.drawLine(QPointF(10.2, 9.8), QPointF(12.0, 8.0));
            break;
        }
        case IconId::FitContent: {
            p.drawLine(QPointF(2.5, 5.5), QPointF(2.5, 2.5));
            p.drawLine(QPointF(2.5, 2.5), QPointF(5.5, 2.5));
            p.drawLine(QPointF(10.5, 2.5), QPointF(13.5, 2.5));
            p.drawLine(QPointF(13.5, 2.5), QPointF(13.5, 5.5));
            p.drawLine(QPointF(2.5, 10.5), QPointF(2.5, 13.5));
            p.drawLine(QPointF(2.5, 13.5), QPointF(5.5, 13.5));
            p.drawLine(QPointF(10.5, 13.5), QPointF(13.5, 13.5));
            p.drawLine(QPointF(13.5, 13.5), QPointF(13.5, 10.5));
            p.drawRoundedRect(QRectF(5.2, 5.2, 5.6, 5.6), 1.0, 1.0);
            break;
        }
        case IconId::Columns: {
            p.drawRoundedRect(QRectF(2.2, 2.8, 4.8, 10.4), 1.0, 1.0);
            p.drawRoundedRect(QRectF(9.0, 2.8, 4.8, 10.4), 1.0, 1.0);
            p.drawLine(QPointF(3.6, 5.6), QPointF(5.6, 5.6));
            p.drawLine(QPointF(3.6, 8.0), QPointF(5.6, 8.0));
            p.drawLine(QPointF(3.6, 10.4), QPointF(5.6, 10.4));
            p.drawLine(QPointF(10.4, 5.6), QPointF(12.4, 5.6));
            p.drawLine(QPointF(10.4, 8.0), QPointF(12.4, 8.0));
            p.drawLine(QPointF(10.4, 10.4), QPointF(12.4, 10.4));
            break;
        }
        case IconId::Tone: {
            p.drawEllipse(QPointF(8.0, 8.0), 5.2, 5.2);
            QPainterPath half;
            half.moveTo(8.0, 2.8);
            half.arcTo(QRectF(2.8, 2.8, 10.4, 10.4), 90, 180);
            half.closeSubpath();
            p.setPen(Qt::NoPen);
            p.setBrush(color);
            p.drawPath(half);
            break;
        }
        case IconId::ExternalLink: {
            QPainterPath box;
            box.moveTo(7.2, 3.2);
            box.lineTo(3.2, 3.2);
            box.lineTo(3.2, 12.8);
            box.lineTo(12.8, 12.8);
            box.lineTo(12.8, 8.8);
            p.drawPath(box);
            p.drawLine(QPointF(8.2, 7.8), QPointF(13.4, 2.6));
            p.drawLine(QPointF(9.6, 2.6), QPointF(13.4, 2.6));
            p.drawLine(QPointF(13.4, 2.6), QPointF(13.4, 6.4));
            break;
        }
        case IconId::Close: {
            p.drawLine(QPointF(4.0, 4.0), QPointF(12.0, 12.0));
            p.drawLine(QPointF(12.0, 4.0), QPointF(4.0, 12.0));
            break;
        }
        case IconId::Palette: {
            p.drawEllipse(QPointF(8.0, 8.0), 5.3, 5.3);
            p.setPen(Qt::NoPen);
            p.setBrush(color);
            p.drawEllipse(QPointF(6.2, 6.2), 0.9, 0.9);
            p.drawEllipse(QPointF(9.8, 6.0), 0.9, 0.9);
            p.drawEllipse(QPointF(5.8, 9.5), 0.9, 0.9);
            p.drawEllipse(QPointF(9.5, 9.8), 1.1, 1.1);
            break;
        }
        case IconId::Hourglass: {
            p.drawLine(QPointF(3.5, 2.2), QPointF(12.5, 2.2));
            p.drawLine(QPointF(3.5, 13.8), QPointF(12.5, 13.8));
            QPainterPath top_bulb;
            top_bulb.moveTo(4.6, 2.2);
            top_bulb.lineTo(4.6, 4.2);
            top_bulb.quadTo(4.6, 6.8, 8.0, 8.0);
            top_bulb.quadTo(11.4, 6.8, 11.4, 4.2);
            top_bulb.lineTo(11.4, 2.2);
            p.drawPath(top_bulb);

            QPainterPath bottom_bulb;
            bottom_bulb.moveTo(4.6, 13.8);
            bottom_bulb.lineTo(4.6, 11.8);
            bottom_bulb.quadTo(4.6, 9.2, 8.0, 8.0);
            bottom_bulb.quadTo(11.4, 9.2, 11.4, 11.8);
            bottom_bulb.lineTo(11.4, 13.8);
            p.drawPath(bottom_bulb);
            break;
        }
        case IconId::Trash: {
            p.drawLine(QPointF(2.8, 4.4), QPointF(13.2, 4.4));
            QPainterPath handle;
            handle.moveTo(6.0, 4.4);
            handle.lineTo(6.4, 2.5);
            handle.lineTo(9.6, 2.5);
            handle.lineTo(10.0, 4.4);
            p.drawPath(handle);

            QPainterPath body;
            body.moveTo(4.0, 4.4);
            body.lineTo(4.8, 13.4);
            body.lineTo(11.2, 13.4);
            body.lineTo(12.0, 4.4);
            p.drawPath(body);

            p.drawLine(QPointF(6.8, 6.8), QPointF(6.8, 11.2));
            p.drawLine(QPointF(9.2, 6.8), QPointF(9.2, 11.2));
            break;
        }
        case IconId::Map: {
            QPainterPath map_fold;
            map_fold.moveTo(2.2, 3.8);
            map_fold.lineTo(6.0, 2.4);
            map_fold.lineTo(10.0, 4.0);
            map_fold.lineTo(13.8, 2.6);
            map_fold.lineTo(13.8, 12.2);
            map_fold.lineTo(10.0, 13.6);
            map_fold.lineTo(6.0, 12.0);
            map_fold.lineTo(2.2, 13.4);
            map_fold.closeSubpath();
            p.drawPath(map_fold);
            p.drawLine(QPointF(6.0, 2.6), QPointF(6.0, 11.8));
            p.drawLine(QPointF(10.0, 4.2), QPointF(10.0, 13.4));
            break;
        }
    }
}

}  // namespace

QIcon icon(IconId id, const QColor& color, int size_px) {
    const int clamped_size = (size_px > 0) ? size_px : 16;
    const IconCacheKey key{static_cast<std::uint32_t>(id), color.rgba(), clamped_size};
    auto& cache = icon_cache();
    if (const auto it = cache.find(key); it != cache.end()) {
        return it->second;
    }

    constexpr int kDpr = 2;
    QPixmap pm(clamped_size * kDpr, clamped_size * kDpr);
    pm.setDevicePixelRatio(static_cast<qreal>(kDpr));
    pm.fill(Qt::transparent);

    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.translate(1.2, 1.2);
    const qreal scale = std::max<qreal>(0.25, (static_cast<qreal>(clamped_size) - 2.4) / 16.0);
    p.scale(scale, scale);
    draw_icon_paths(p, id, color);

    QIcon ic(pm);
    cache.emplace(key, ic);
    return ic;
}

QIcon app_icon(bool dark_theme) {
    ensure_mouse_qt_icon_resources_loaded();
    auto build_icon = [](const char* prefix) {
        QIcon out;
        static constexpr std::array<int, 7> kSizes{{16, 24, 32, 48, 64, 128, 256}};
        for (int sz : kSizes) {
            const QString path =
                QStringLiteral(":/icons/%1/mouse-icon-%2.png")
                    .arg(QString::fromLatin1(prefix))
                    .arg(sz);
            const QPixmap pm(path);
            if (!pm.isNull()) {
                out.addPixmap(pm);
            }
        }
        return out;
    };

    static const QIcon dark_ic = build_icon("dark");
    static const QIcon light_ic = build_icon("light");
    return dark_theme ? dark_ic : light_ic;
}

QIcon app_icon() {
    return app_icon(ThemeManager::instance().tokens().is_dark);
}

void clear_icon_cache() {
    icon_cache().clear();
}

}  // namespace mouse
