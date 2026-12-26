#include "theme.hpp"
#include "icons.hpp"

#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QDialog>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMouseEvent>
#include <QPalette>
#include <QStyle>
#include <QStyleFactory>
#include <QStyleHints>
#include <QToolButton>
#include <QWidget>
#include <QWindow>
#include <algorithm>
#include <array>
#include <functional>
#include <map>

static void ensure_mouse_qt_resources_loaded() {
    static const bool loaded = []() {
        Q_INIT_RESOURCE(resources);
        return true;
    }();
    (void)loaded;
}

namespace mouse {

namespace {

struct NativeThemeSnapshot {
    bool initialized = false;
    bool fonts_loaded = false;
    QString style_name;
    QPalette palette;
    QString ui_family;
    QString mono_family;
};

NativeThemeSnapshot& native_snapshot() {
    static NativeThemeSnapshot snap;
    return snap;
}

[[nodiscard]] bool system_prefers_dark() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    if (const QStyleHints* hints = QGuiApplication::styleHints()) {
        const Qt::ColorScheme scheme = hints->colorScheme();
        if (scheme == Qt::ColorScheme::Dark) {
            return true;
        }
        if (scheme == Qt::ColorScheme::Light) {
            return false;
        }
    }
#endif
    const auto& snap = native_snapshot();
    if (snap.initialized) {
        return snap.palette.color(QPalette::Window).lightness() < 128;
    }
    return QApplication::palette().color(QPalette::Window).lightness() < 128;
}

[[nodiscard]] QColor read_color(const QJsonObject& colors,
                                const char* key,
                                const QColor& fallback) {
    const QJsonValue v = colors.value(QLatin1StringView(key));
    if (!v.isString()) {
        return fallback;
    }
    const QColor c(v.toString().trimmed());
    return c.isValid() ? c : fallback;
}

[[nodiscard]] int read_int(const QJsonObject& obj,
                           const char* key,
                           int fallback,
                           int min_val,
                           int max_val) {
    const QJsonValue v = obj.value(QLatin1StringView(key));
    if (!v.isDouble()) {
        return fallback;
    }
    return std::clamp(v.toInt(fallback), min_val, max_val);
}

[[nodiscard]] QString read_file_utf8(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return {};
    }
    return QString::fromUtf8(f.readAll());
}

[[nodiscard]] QByteArray read_file_bytes(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return {};
    }
    return f.readAll();
}

void load_bundled_fonts_once() {
    auto& snap = native_snapshot();
    if (snap.fonts_loaded) {
        return;
    }
    snap.fonts_loaded = true;
    ensure_mouse_qt_resources_loaded();

    static constexpr std::array<const char*, 5> kFontResources{{
        ":/fonts/Inter-Regular.ttf",
        ":/fonts/Inter-Medium.ttf",
        ":/fonts/Inter-SemiBold.ttf",
        ":/fonts/Inter-Bold.ttf",
        ":/fonts/JetBrainsMono-Regular.ttf",
    }};

    for (const char* res_path : kFontResources) {
        const int font_id = QFontDatabase::addApplicationFont(QString::fromLatin1(res_path));
        if (font_id >= 0) {
            const QStringList families = QFontDatabase::applicationFontFamilies(font_id);
            for (const QString& fam : families) {
                if (fam.contains(QStringLiteral("Inter"), Qt::CaseInsensitive) &&
                    snap.ui_family.isEmpty()) {
                    snap.ui_family = fam;
                }
                if (fam.contains(QStringLiteral("JetBrains"), Qt::CaseInsensitive) &&
                    snap.mono_family.isEmpty()) {
                    snap.mono_family = fam;
                }
            }
        }
    }

    if (snap.ui_family.isEmpty()) {
        snap.ui_family = QStringLiteral("Inter");
    }
    if (snap.mono_family.isEmpty()) {
        snap.mono_family = QStringLiteral("JetBrains Mono");
    }
}

[[nodiscard]] QPalette build_palette(const ThemeTokens& t) {
    QPalette palette;
    palette.setColor(QPalette::Window, t.bg_canvas);
    palette.setColor(QPalette::WindowText, t.text_primary);
    palette.setColor(QPalette::Base, t.bg_surface);
    palette.setColor(QPalette::AlternateBase, t.bg_surface_alt);
    palette.setColor(QPalette::ToolTipBase, t.bg_elevated);
    palette.setColor(QPalette::ToolTipText, t.text_primary);
    palette.setColor(QPalette::Text, t.text_primary);
    palette.setColor(QPalette::PlaceholderText, t.text_muted);
    palette.setColor(QPalette::Button, t.bg_elevated);
    palette.setColor(QPalette::ButtonText, t.text_primary);
    palette.setColor(QPalette::BrightText, t.text_on_accent);
    palette.setColor(QPalette::Link, t.link);
    palette.setColor(QPalette::LinkVisited, t.link_visited);
    palette.setColor(QPalette::Highlight, t.bg_selected);
    palette.setColor(QPalette::HighlightedText, t.text_selected);
    palette.setColor(QPalette::Mid, t.border);
    palette.setColor(QPalette::Dark, t.bg_well);

    palette.setColor(QPalette::Disabled, QPalette::WindowText, t.text_disabled);
    palette.setColor(QPalette::Disabled, QPalette::Text, t.text_disabled);
    palette.setColor(QPalette::Disabled, QPalette::ButtonText, t.text_disabled);
    palette.setColor(QPalette::Disabled, QPalette::Highlight, t.bg_selected_inactive);
    palette.setColor(QPalette::Disabled, QPalette::HighlightedText, t.text_disabled);
    return palette;
}

[[nodiscard]] ThemeTokens tokens_from_native_palette(const QPalette& pal) {
    const bool dark = pal.color(QPalette::Window).lightness() < 128;
    ThemeTokens t = dark ? ThemeManager::default_dark_tokens() : ThemeManager::default_light_tokens();
    t.id = QStringLiteral("native");
    t.name = QStringLiteral("System (OS Native)");
    t.is_dark = dark;
    t.bg_canvas = pal.color(QPalette::Window);
    t.bg_surface = pal.color(QPalette::Base);
    t.bg_surface_alt = pal.color(QPalette::AlternateBase);
    t.bg_elevated = pal.color(QPalette::Button);
    t.bg_selected = pal.color(QPalette::Highlight);
    t.text_primary = pal.color(QPalette::WindowText);
    t.text_disabled = pal.color(QPalette::Disabled, QPalette::Text);
    t.text_selected = pal.color(QPalette::HighlightedText);
    t.link = pal.color(QPalette::Link);
    t.link_visited = pal.color(QPalette::LinkVisited);
    return t;
}

[[nodiscard]] QString resolve_effective_id(const QString& theme_id_or_auto, ThemeMode legacy_mode) {
    const QString trimmed = theme_id_or_auto.trimmed();
    if (trimmed.isEmpty()) {
        switch (legacy_mode) {
            case ThemeMode::Dark:
                return QStringLiteral("slate_dark");
            case ThemeMode::Light:
                return QStringLiteral("slate_light");
            case ThemeMode::System:
                return QStringLiteral("auto");
        }
    }
    return trimmed;
}

}  // namespace

ThemeManager& ThemeManager::instance() {
    static ThemeManager mgr;
    return mgr;
}

ThemeTokens ThemeManager::default_dark_tokens() {
    ThemeTokens t;
    t.id = QStringLiteral("slate_dark");
    t.name = QStringLiteral("Precision Aegean (Dark)");
    t.is_dark = true;

    t.bg_canvas = QColor(0x0D, 0x10, 0x17);
    t.bg_toolbar = QColor(0x11, 0x15, 0x1F);
    t.bg_surface = QColor(0x14, 0x19, 0x24);
    t.bg_surface_alt = QColor(0x18, 0x1E, 0x2B);
    t.bg_elevated = QColor(0x1B, 0x21, 0x30);
    t.bg_well = QColor(0x0A, 0x0D, 0x13);
    t.bg_hover = QColor(0x1F, 0x27, 0x38);
    t.bg_active = QColor(0x27, 0x31, 0x46);
    t.bg_selected = QColor(0x1B, 0x29, 0x3C);
    t.bg_selected_inactive = QColor(0x19, 0x21, 0x2E);

    t.border_subtle = QColor(0x1F, 0x27, 0x38);
    t.border = QColor(0x30, 0x3B, 0x52);
    t.border_strong = QColor(0x42, 0x51, 0x6E);

    t.text_primary = QColor(0xF1, 0xF5, 0xF9);
    t.text_secondary = QColor(0x9A, 0xA8, 0xBC);
    t.text_muted = QColor(0x6B, 0x7A, 0x90);
    t.text_disabled = QColor(0x4A, 0x56, 0x6B);
    t.text_on_accent = QColor(0xF8, 0xFA, 0xFC);
    t.text_selected = QColor(0xF1, 0xF5, 0xF9);

    t.accent = QColor(0x54, 0x7D, 0xA6);
    t.accent_hover = QColor(0x66, 0x8F, 0xB8);
    t.accent_active = QColor(0x46, 0x6A, 0x8E);
    t.accent_subtle = QColor(0x1A, 0x29, 0x3B);
    t.accent_border = QColor(0x54, 0x7D, 0xA6);
    t.link = QColor(0x7D, 0xA3, 0xC8);
    t.link_visited = QColor(0x9B, 0xBC, 0xE0);

    t.status_success = QColor(0x34, 0xD3, 0x99);
    t.status_success_bg = QColor(0x0D, 0x2B, 0x24);
    t.status_success_border = QColor(0x1A, 0x52, 0x43);
    t.status_info = QColor(0x7D, 0xA3, 0xC8);
    t.status_info_bg = QColor(0x16, 0x24, 0x36);
    t.status_info_border = QColor(0x35, 0x53, 0x73);
    t.status_warning = QColor(0xFB, 0xBF, 0x24);
    t.status_warning_bg = QColor(0x2D, 0x21, 0x0B);
    t.status_warning_border = QColor(0x78, 0x49, 0x0E);
    t.status_danger = QColor(0xF8, 0x71, 0x71);
    t.status_danger_bg = QColor(0x31, 0x12, 0x17);
    t.status_danger_border = QColor(0x7F, 0x1D, 0x1D);
    t.status_neutral = QColor(0x9A, 0xA8, 0xBC);
    t.status_neutral_bg = QColor(0x1B, 0x21, 0x30);
    t.status_neutral_border = QColor(0x30, 0x3B, 0x52);

    t.scrollbar_handle = QColor(0x30, 0x3B, 0x52);
    t.scrollbar_handle_hover = QColor(0x46, 0x56, 0x75);
    return t;
}

ThemeTokens ThemeManager::default_light_tokens() {
    ThemeTokens t;
    t.id = QStringLiteral("slate_light");
    t.name = QStringLiteral("Precision Aegean (Light)");
    t.is_dark = false;

    t.bg_canvas = QColor(0xF5, 0xF6, 0xF8);
    t.bg_toolbar = QColor(0xF8, 0xF9, 0xFB);
    t.bg_surface = QColor(0xFF, 0xFF, 0xFF);
    t.bg_surface_alt = QColor(0xF7, 0xF9, 0xFC);
    t.bg_elevated = QColor(0xFF, 0xFF, 0xFF);
    t.bg_well = QColor(0xED, 0xF2, 0xF7);
    t.bg_hover = QColor(0xED, 0xF2, 0xF7);
    t.bg_active = QColor(0xE2, 0xE8, 0xF0);
    t.bg_selected = QColor(0xE7, 0xEF, 0xF7);
    t.bg_selected_inactive = QColor(0xED, 0xF2, 0xF7);

    t.border_subtle = QColor(0xE2, 0xE8, 0xF0);
    t.border = QColor(0xB8, 0xC5, 0xD6);
    t.border_strong = QColor(0x94, 0xA6, 0xBC);

    t.text_primary = QColor(0x0F, 0x17, 0x2A);
    t.text_secondary = QColor(0x47, 0x55, 0x69);
    t.text_muted = QColor(0x64, 0x74, 0x8B);
    t.text_disabled = QColor(0x94, 0xA3, 0xB8);
    t.text_on_accent = QColor(0xFF, 0xFF, 0xFF);
    t.text_selected = QColor(0x1E, 0x3A, 0x57);

    t.accent = QColor(0x3B, 0x65, 0x90);
    t.accent_hover = QColor(0x31, 0x55, 0x7A);
    t.accent_active = QColor(0x27, 0x46, 0x66);
    t.accent_subtle = QColor(0xE7, 0xEF, 0xF7);
    t.accent_border = QColor(0x9B, 0xB7, 0xD3);
    t.link = QColor(0x3B, 0x65, 0x90);
    t.link_visited = QColor(0x2A, 0x4C, 0x6E);

    t.status_success = QColor(0x05, 0x96, 0x69);
    t.status_success_bg = QColor(0xEC, 0xFD, 0xF5);
    t.status_success_border = QColor(0xA7, 0xF3, 0xD0);
    t.status_info = QColor(0x5A, 0x85, 0xB0);
    t.status_info_bg = QColor(0xEB, 0xF2, 0xF9);
    t.status_info_border = QColor(0xB8, 0xCB, 0xE0);
    t.status_warning = QColor(0xB4, 0x53, 0x09);
    t.status_warning_bg = QColor(0xFF, 0xFB, 0xEB);
    t.status_warning_border = QColor(0xFC, 0xD3, 0x4D);
    t.status_danger = QColor(0xDC, 0x26, 0x26);
    t.status_danger_bg = QColor(0xFE, 0xF2, 0xF2);
    t.status_danger_border = QColor(0xFE, 0xCA, 0xCA);
    t.status_neutral = QColor(0x47, 0x55, 0x69);
    t.status_neutral_bg = QColor(0xF1, 0xF5, 0xF9);
    t.status_neutral_border = QColor(0xCB, 0xD5, 0xE1);

    t.scrollbar_handle = QColor(0xB8, 0xC5, 0xD6);
    t.scrollbar_handle_hover = QColor(0x94, 0xA6, 0xBC);
    return t;
}

std::optional<ThemeTokens> ThemeManager::load_theme_json(const QByteArray& json_bytes,
                                                         const ThemeTokens& fallback) {
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(json_bytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return std::nullopt;
    }

    const QJsonObject obj = doc.object();
    const bool is_dark = obj.value(QStringLiteral("is_dark")).isBool()
                             ? obj.value(QStringLiteral("is_dark")).toBool()
                             : fallback.is_dark;
    ThemeTokens base = is_dark ? default_dark_tokens() : default_light_tokens();
    base.is_dark = is_dark;

    if (obj.value(QStringLiteral("id")).isString()) {
        const QString id_val = obj.value(QStringLiteral("id")).toString().trimmed();
        if (!id_val.isEmpty()) {
            base.id = id_val;
        }
    }
    if (obj.value(QStringLiteral("name")).isString()) {
        const QString name_val = obj.value(QStringLiteral("name")).toString().trimmed();
        if (!name_val.isEmpty()) {
            base.name = name_val;
        }
    }
    if (obj.value(QStringLiteral("qss")).isString()) {
        base.qss_override_path = obj.value(QStringLiteral("qss")).toString().trimmed();
    }

    const QJsonObject colors = obj.value(QStringLiteral("colors")).toObject();
    if (!colors.isEmpty()) {
        base.bg_canvas = read_color(colors, "bg_canvas", base.bg_canvas);
        base.bg_toolbar = read_color(colors, "bg_toolbar", base.bg_toolbar);
        base.bg_surface = read_color(colors, "bg_surface", base.bg_surface);
        base.bg_surface_alt = read_color(colors, "bg_surface_alt", base.bg_surface_alt);
        base.bg_elevated = read_color(colors, "bg_elevated", base.bg_elevated);
        base.bg_well = read_color(colors, "bg_well", base.bg_well);
        base.bg_hover = read_color(colors, "bg_hover", base.bg_hover);
        base.bg_active = read_color(colors, "bg_active", base.bg_active);
        base.bg_selected = read_color(colors, "bg_selected", base.bg_selected);
        base.bg_selected_inactive =
            read_color(colors, "bg_selected_inactive", base.bg_selected_inactive);

        base.border_subtle = read_color(colors, "border_subtle", base.border_subtle);
        base.border = read_color(colors, "border", base.border);
        base.border_strong = read_color(colors, "border_strong", base.border_strong);

        base.text_primary = read_color(colors, "text_primary", base.text_primary);
        base.text_secondary = read_color(colors, "text_secondary", base.text_secondary);
        base.text_muted = read_color(colors, "text_muted", base.text_muted);
        base.text_disabled = read_color(colors, "text_disabled", base.text_disabled);
        base.text_on_accent = read_color(colors, "text_on_accent", base.text_on_accent);
        base.text_selected = read_color(colors, "text_selected", base.text_selected);

        base.accent = read_color(colors, "accent", base.accent);
        base.accent_hover = read_color(colors, "accent_hover", base.accent_hover);
        base.accent_active = read_color(colors, "accent_active", base.accent_active);
        base.accent_subtle = read_color(colors, "accent_subtle", base.accent_subtle);
        base.accent_border = read_color(colors, "accent_border", base.accent_border);
        base.link = read_color(colors, "link", base.link);
        base.link_visited = read_color(colors, "link_visited", base.link_visited);

        base.status_success = read_color(colors, "status_success", base.status_success);
        base.status_success_bg = read_color(colors, "status_success_bg", base.status_success_bg);
        base.status_success_border =
            read_color(colors, "status_success_border", base.status_success_border);
        base.status_info = read_color(colors, "status_info", base.status_info);
        base.status_info_bg = read_color(colors, "status_info_bg", base.status_info_bg);
        base.status_info_border = read_color(colors, "status_info_border", base.status_info_border);
        base.status_warning = read_color(colors, "status_warning", base.status_warning);
        base.status_warning_bg = read_color(colors, "status_warning_bg", base.status_warning_bg);
        base.status_warning_border =
            read_color(colors, "status_warning_border", base.status_warning_border);
        base.status_danger = read_color(colors, "status_danger", base.status_danger);
        base.status_danger_bg = read_color(colors, "status_danger_bg", base.status_danger_bg);
        base.status_danger_border =
            read_color(colors, "status_danger_border", base.status_danger_border);
        base.status_neutral = read_color(colors, "status_neutral", base.status_neutral);
        base.status_neutral_bg = read_color(colors, "status_neutral_bg", base.status_neutral_bg);
        base.status_neutral_border =
            read_color(colors, "status_neutral_border", base.status_neutral_border);

        base.scrollbar_handle = read_color(colors, "scrollbar_handle", base.scrollbar_handle);
        base.scrollbar_handle_hover =
            read_color(colors, "scrollbar_handle_hover", base.scrollbar_handle_hover);
    }

    const QJsonObject metrics = obj.value(QStringLiteral("metrics")).toObject();
    if (!metrics.isEmpty()) {
        base.radius_sm = read_int(metrics, "radius_sm", base.radius_sm, 0, 16);
        base.radius_md = read_int(metrics, "radius_md", base.radius_md, 0, 20);
        base.radius_lg = read_int(metrics, "radius_lg", base.radius_lg, 0, 24);
        base.radius_pill = read_int(metrics, "radius_pill", base.radius_pill, 0, 24);
        base.table_row_height =
            read_int(metrics, "table_row_height", base.table_row_height, 22, 56);
    }

    const QJsonObject fonts = obj.value(QStringLiteral("fonts")).toObject();
    if (!fonts.isEmpty()) {
        if (fonts.value(QStringLiteral("ui")).isString()) {
            const QString ui_f = fonts.value(QStringLiteral("ui")).toString().trimmed();
            if (!ui_f.isEmpty()) {
                base.font_ui = ui_f;
            }
        }
        if (fonts.value(QStringLiteral("mono")).isString()) {
            const QString mono_f = fonts.value(QStringLiteral("mono")).toString().trimmed();
            if (!mono_f.isEmpty()) {
                base.font_mono = mono_f;
            }
        }
    }

    return base;
}

QString ThemeManager::render_qss_template(const QString& qss_template, const ThemeTokens& t) {
    QString out = qss_template;
    const auto sub = [&out](const char* token, const QString& value) {
        out.replace(QLatin1StringView(token), value);
    };
    const auto sub_color = [&sub](const char* token, const QColor& c) {
        sub(token, c.name(QColor::HexArgb));
    };

    sub_color("@bg_canvas@", t.bg_canvas);
    sub_color("@bg_toolbar@", t.bg_toolbar);
    sub_color("@bg_surface@", t.bg_surface);
    sub_color("@bg_surface_alt@", t.bg_surface_alt);
    sub_color("@bg_elevated@", t.bg_elevated);
    sub_color("@bg_well@", t.bg_well);
    sub_color("@bg_hover@", t.bg_hover);
    sub_color("@bg_active@", t.bg_active);
    sub_color("@bg_selected@", t.bg_selected);
    sub_color("@bg_selected_inactive@", t.bg_selected_inactive);

    sub_color("@border_subtle@", t.border_subtle);
    sub_color("@border@", t.border);
    sub_color("@border_strong@", t.border_strong);

    sub_color("@text_primary@", t.text_primary);
    sub_color("@text_secondary@", t.text_secondary);
    sub_color("@text_muted@", t.text_muted);
    sub_color("@text_disabled@", t.text_disabled);
    sub_color("@text_on_accent@", t.text_on_accent);
    sub_color("@text_selected@", t.text_selected);

    sub_color("@accent@", t.accent);
    sub_color("@accent_hover@", t.accent_hover);
    sub_color("@accent_active@", t.accent_active);
    sub_color("@accent_subtle@", t.accent_subtle);
    sub_color("@accent_border@", t.accent_border);
    sub_color("@link@", t.link);
    sub_color("@link_visited@", t.link_visited);

    sub_color("@status_success@", t.status_success);
    sub_color("@status_success_bg@", t.status_success_bg);
    sub_color("@status_success_border@", t.status_success_border);
    sub_color("@status_info@", t.status_info);
    sub_color("@status_info_bg@", t.status_info_bg);
    sub_color("@status_info_border@", t.status_info_border);
    sub_color("@status_warning@", t.status_warning);
    sub_color("@status_warning_bg@", t.status_warning_bg);
    sub_color("@status_warning_border@", t.status_warning_border);
    sub_color("@status_danger@", t.status_danger);
    sub_color("@status_danger_bg@", t.status_danger_bg);
    sub_color("@status_danger_border@", t.status_danger_border);
    sub_color("@status_neutral@", t.status_neutral);
    sub_color("@status_neutral_bg@", t.status_neutral_bg);
    sub_color("@status_neutral_border@", t.status_neutral_border);

    sub_color("@scrollbar_handle@", t.scrollbar_handle);
    sub_color("@scrollbar_handle_hover@", t.scrollbar_handle_hover);

    sub("@radius_sm@", QString::number(t.radius_sm));
    sub("@radius_md@", QString::number(t.radius_md));
    sub("@radius_lg@", QString::number(t.radius_lg));
    sub("@radius_pill@", QString::number(t.radius_pill));
    sub("@table_row_height@", QString::number(t.table_row_height));
    sub("@font_ui@", t.font_ui);
    sub("@font_mono@", t.font_mono);

    return out;
}

void ThemeManager::set_extra_search_dirs(std::vector<QString> dirs) {
    extra_search_dirs_ = std::move(dirs);
}

std::vector<QString> ThemeManager::search_directories() const {
    std::vector<QString> dirs;
    // Highest-priority user/test overrides come last in the merge loop, so collect low -> high.
    dirs.push_back(QStringLiteral(":/themes"));

    const QString app_dir = QCoreApplication::applicationDirPath();
    if (!app_dir.isEmpty()) {
        const QString near_bin = app_dir + QStringLiteral("/themes");
        if (QDir(near_bin).exists()) {
            dirs.push_back(near_bin);
        }
        const QString dev_parent = QDir(app_dir).filePath(QStringLiteral("../themes"));
        if (QDir(dev_parent).exists()) {
            dirs.push_back(QDir(dev_parent).canonicalPath());
        }
    }

    const QString cwd_themes = QDir::current().filePath(QStringLiteral("themes"));
    if (QDir(cwd_themes).exists()) {
        dirs.push_back(QDir(cwd_themes).canonicalPath());
    }

    const QString home = QDir::homePath();
    if (!home.isEmpty()) {
        const QString user_themes = home + QStringLiteral("/.mouse/themes");
        if (QDir(user_themes).exists()) {
            dirs.push_back(user_themes);
        }
    }

    for (const QString& extra : extra_search_dirs_) {
        if (!extra.isEmpty() && QDir(extra).exists()) {
            dirs.push_back(extra);
        }
    }
    return dirs;
}

std::vector<ThemeDescriptor> ThemeManager::available_themes() const {
    ensure_mouse_qt_resources_loaded();

    std::map<QString, ThemeDescriptor> by_id;
    for (const QString& dir_path : search_directories()) {
        QDir dir(dir_path);
        const QStringList files =
            dir.entryList({QStringLiteral("*.json")}, QDir::Files | QDir::Readable, QDir::Name);
        for (const QString& file_name : files) {
            const QString full_path = dir.filePath(file_name);
            const QByteArray bytes = read_file_bytes(full_path);
            if (bytes.isEmpty()) {
                continue;
            }
            const auto parsed = load_theme_json(bytes, default_dark_tokens());
            if (!parsed.has_value()) {
                continue;
            }
            QString id = parsed->id;
            if (id.isEmpty()) {
                id = QFileInfo(file_name).completeBaseName();
            }
            QString display_name = parsed->name.isEmpty() ? id : parsed->name;
            by_id[id] = ThemeDescriptor{id, display_name, parsed->is_dark, full_path};
        }
    }

    static constexpr std::array<const char*, 13> kPreferredOrder{{
        "monokai_pro",
        "obsidian_ember",
        "midnight_jade",
        "tokyo_graphite",
        "gruvbox_modern",
        "studio_alabaster",
        "nordic_mist",
        "linear_dark",
        "linear_light",
        "slate_dark",
        "slate_light",
        "warm_dark",
        "warm_light",
    }};

    std::vector<ThemeDescriptor> result;
    result.reserve(by_id.size());
    for (const char* pref : kPreferredOrder) {
        const auto it = by_id.find(QString::fromLatin1(pref));
        if (it != by_id.end()) {
            result.push_back(it->second);
            by_id.erase(it);
        }
    }
    for (const auto& [_, desc] : by_id) {
        result.push_back(desc);
    }
    return result;
}

ThemeTokens ThemeManager::resolve_tokens_for_id(const QString& target_id) const {
    const std::vector<ThemeDescriptor> all = available_themes();
    for (const ThemeDescriptor& desc : all) {
        if (desc.id.compare(target_id, Qt::CaseInsensitive) == 0) {
            const QByteArray bytes = read_file_bytes(desc.source_path);
            const ThemeTokens fallback =
                desc.is_dark ? default_dark_tokens() : default_light_tokens();
            if (auto parsed = load_theme_json(bytes, fallback)) {
                if (parsed->id.isEmpty()) {
                    parsed->id = desc.id;
                }
                if (parsed->name.isEmpty()) {
                    parsed->name = desc.name;
                }
                return *parsed;
            }
        }
    }

    if (target_id.contains(QStringLiteral("light"), Qt::CaseInsensitive)) {
        return default_light_tokens();
    }
    return default_dark_tokens();
}

QString ThemeManager::load_base_qss(const ThemeTokens& t) const {
    ensure_mouse_qt_resources_loaded();

    QString qss;
    // Prefer filesystem base.qss during dev/user customization if present, else resource base.qss.
    const std::vector<QString> dirs = search_directories();
    for (auto it = dirs.rbegin(); it != dirs.rend(); ++it) {
        const QString candidate = QDir(*it).filePath(QStringLiteral("base.qss"));
        if (QFileInfo::exists(candidate)) {
            qss = read_file_utf8(candidate);
            if (!qss.isEmpty()) {
                break;
            }
        }
    }
    if (qss.isEmpty()) {
        qss = read_file_utf8(QStringLiteral(":/themes/base.qss"));
    }

    // Optional per-theme QSS file or ~/.mouse/themes/override.qss appended after base.qss
    if (!t.qss_override_path.isEmpty()) {
        QString resolved_override = t.qss_override_path;
        if (resolved_override.startsWith(QStringLiteral("~/"))) {
            resolved_override = QDir::homePath() + resolved_override.mid(1);
        }
        const QString extra_qss = read_file_utf8(resolved_override);
        if (!extra_qss.isEmpty()) {
            qss.append(QLatin1Char('\n'));
            qss.append(extra_qss);
        }
    }

    const QString home = QDir::homePath();
    if (!home.isEmpty()) {
        const QString user_override = home + QStringLiteral("/.mouse/themes/override.qss");
        if (QFileInfo::exists(user_override)) {
            const QString extra_qss = read_file_utf8(user_override);
            if (!extra_qss.isEmpty()) {
                qss.append(QLatin1Char('\n'));
                qss.append(extra_qss);
            }
        }
    }

    return render_qss_template(qss, t);
}

QFont ThemeManager::ui_font(double pt_size, QFont::Weight weight) const {
    load_bundled_fonts_once();
    QString fam = tokens_.font_ui;
    if (fam.isEmpty()) {
        fam = native_snapshot().ui_family;
    }
    QFont f(fam);
    if (pt_size > 0.0) {
        f.setPointSizeF(pt_size);
    }
    f.setWeight(weight);
    f.setStyleStrategy(QFont::PreferAntialias);
    return f;
}

QFont ThemeManager::mono_font(double pt_size) const {
    load_bundled_fonts_once();
    QString fam = tokens_.font_mono;
    if (fam.isEmpty()) {
        fam = native_snapshot().mono_family;
    }
    QFont f(fam);
    if (pt_size > 0.0) {
        f.setPointSizeF(pt_size);
    }
    f.setStyleHint(QFont::Monospace);
    f.setStyleStrategy(QFont::PreferAntialias);
    return f;
}

void ThemeManager::apply(QApplication& app, const QString& theme_id_or_auto, ThemeMode legacy_mode) {
    init_theme_system(app);
    last_legacy_mode_ = legacy_mode;
    active_theme_id_ = resolve_effective_id(theme_id_or_auto, legacy_mode);

    if (active_theme_id_.compare(QStringLiteral("native"), Qt::CaseInsensitive) == 0) {
        app.setStyleSheet(QString());
        const auto& snap = native_snapshot();
        if (snap.initialized) {
            if (!snap.style_name.isEmpty()) {
                if (QStyle* native_style = QStyleFactory::create(snap.style_name)) {
                    app.setStyle(native_style);
                }
            }
            app.setPalette(snap.palette);
        }
        tokens_ = tokens_from_native_palette(app.palette());
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
        if (QStyleHints* hints = QGuiApplication::styleHints()) {
            hints->unsetColorScheme();
        }
#endif
        clear_icon_cache();
        emit theme_changed();
        return;
    }

    QString concrete_id = active_theme_id_;
    if (concrete_id.compare(QStringLiteral("auto"), Qt::CaseInsensitive) == 0) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
        if (QStyleHints* hints = QGuiApplication::styleHints()) {
            hints->unsetColorScheme();
        }
#endif
        concrete_id = system_prefers_dark() ? QStringLiteral("linear_dark")
                                            : QStringLiteral("linear_light");
    }

    if (QStyle* fusion = QStyleFactory::create(QStringLiteral("Fusion"))) {
        app.setStyle(fusion);
    }

    tokens_ = resolve_tokens_for_id(concrete_id);
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    if (QStyleHints* hints = QGuiApplication::styleHints()) {
        const Qt::ColorScheme desired =
            tokens_.is_dark ? Qt::ColorScheme::Dark : Qt::ColorScheme::Light;
        if (hints->colorScheme() != desired) {
            hints->setColorScheme(desired);
        }
    }
#endif
    app.setPalette(build_palette(tokens_));
    app.setStyleSheet(load_base_qss(tokens_));

    clear_icon_cache();
    emit theme_changed();
}

void ThemeManager::reload(QApplication& app) {
    apply(app, active_theme_id_, last_legacy_mode_);
}

void init_theme_system(QApplication& app) {
    load_bundled_fonts_once();
    auto& snap = native_snapshot();
    if (snap.initialized) {
        return;
    }
    snap.initialized = true;
    if (QStyle* s = app.style()) {
        snap.style_name = s->objectName();
    }
    snap.palette = app.palette();

    QFont default_font = app.font();
    default_font.setFamily(snap.ui_family);
    default_font.setStyleStrategy(QFont::PreferAntialias);
    app.setFont(default_font);
}

void apply_mouse_theme(QApplication& app, ThemeMode mode, const QString& theme_id) {
    ThemeManager::instance().apply(app, theme_id, mode);
}

QWidget* make_dialog_title_bar(QDialog* dialog, const QString& title) {
    if (dialog == nullptr) {
        return nullptr;
    }
    // On Wayland (GNOME Mutter), any modal QDialog with a parent widget gets attached via
    // xdg_toplevel.set_parent when attach-modal-dialogs=true, so dragging moves/resizes
    // MainWindow instead of the dialog. Detach the parent on Wayland while keeping dialogs
    // centered on the owner and closed if the owner is destroyed.
    const Qt::WindowFlags flags =
        (dialog->windowFlags() & ~Qt::Dialog) | Qt::Window | Qt::FramelessWindowHint;
    if (QGuiApplication::platformName().startsWith(QLatin1String("wayland")) &&
        dialog->parentWidget() != nullptr) {
        QWidget* owner = dialog->parentWidget();
        const QPoint center = owner->geometry().center();
        QObject::connect(owner, &QObject::destroyed, dialog, &QWidget::close);
        dialog->setParent(nullptr, flags);
        dialog->move(center - QPoint(dialog->width() / 2, dialog->height() / 2));
    } else {
        dialog->setWindowFlags(flags);
    }
    dialog->setMouseTracking(true);
    dialog->setSizeGripEnabled(true);

    auto edges_at = [dialog](const QPoint& dlg_pos) -> Qt::Edges {
        constexpr int kBorder = 5;
        Qt::Edges edges;
        if (dlg_pos.x() <= kBorder) edges |= Qt::LeftEdge;
        if (dlg_pos.x() >= dialog->width() - kBorder) edges |= Qt::RightEdge;
        if (dlg_pos.y() <= kBorder) edges |= Qt::TopEdge;
        if (dlg_pos.y() >= dialog->height() - kBorder) edges |= Qt::BottomEdge;
        return edges;
    };

    auto bar_edges_at = [dialog](const QPoint& dlg_pos) -> Qt::Edges {
        // Keep the top strip of the title bar strictly draggable except at the left/right edges.
        constexpr int kSideBorder = 5;
        Qt::Edges edges;
        if (dlg_pos.x() <= kSideBorder) edges |= Qt::LeftEdge;
        if (dlg_pos.x() >= dialog->width() - kSideBorder) edges |= Qt::RightEdge;
        return edges;
    };

    auto cursor_for_edges = [](Qt::Edges edges) -> std::optional<Qt::CursorShape> {
        const bool left = edges.testFlag(Qt::LeftEdge);
        const bool right = edges.testFlag(Qt::RightEdge);
        const bool top = edges.testFlag(Qt::TopEdge);
        const bool bottom = edges.testFlag(Qt::BottomEdge);
        if ((left && top) || (right && bottom)) return Qt::SizeFDiagCursor;
        if ((right && top) || (left && bottom)) return Qt::SizeBDiagCursor;
        if (left || right) return Qt::SizeHorCursor;
        if (top || bottom) return Qt::SizeVerCursor;
        return std::nullopt;
    };

    class ResizeFilter final : public QObject {
    public:
        explicit ResizeFilter(QDialog* dlg,
                              std::function<Qt::Edges(const QPoint&)> edges_fn,
                              std::function<std::optional<Qt::CursorShape>(Qt::Edges)> cursor_fn)
            : QObject(dlg),
              dlg_(dlg),
              edges_fn_(std::move(edges_fn)),
              cursor_fn_(std::move(cursor_fn)) {}

    protected:
        bool eventFilter(QObject* watched, QEvent* event) override {
            if (dlg_ == nullptr || event == nullptr || dlg_->isMaximized() ||
                dlg_->isFullScreen()) {
                return QObject::eventFilter(watched, event);
            }
            if (event->type() == QEvent::MouseMove) {
                const auto* me = static_cast<const QMouseEvent*>(event);
                QWidget* w = qobject_cast<QWidget*>(watched);
                if (w != nullptr) {
                    const QPoint dlg_pos = w->mapTo(dlg_, me->position().toPoint());
                    const Qt::Edges edges = edges_fn_(dlg_pos);
                    if (const auto shape = cursor_fn_(edges)) {
                        w->setCursor(*shape);
                    } else {
                        w->unsetCursor();
                    }
                }
            } else if (event->type() == QEvent::MouseButtonPress) {
                const auto* me = static_cast<const QMouseEvent*>(event);
                if (me->button() == Qt::LeftButton && dlg_->windowHandle() != nullptr) {
                    QWidget* w = qobject_cast<QWidget*>(watched);
                    if (w != nullptr) {
                        const QPoint dlg_pos = w->mapTo(dlg_, me->position().toPoint());
                        const Qt::Edges edges = edges_fn_(dlg_pos);
                        if (edges != Qt::Edges{}) {
                            dlg_->windowHandle()->startSystemResize(edges);
                            return true;
                        }
                    }
                }
            }
            return QObject::eventFilter(watched, event);
        }

    private:
        QDialog* dlg_ = nullptr;
        std::function<Qt::Edges(const QPoint&)> edges_fn_;
        std::function<std::optional<Qt::CursorShape>(Qt::Edges)> cursor_fn_;
    };

    class DragBar final : public QWidget {
    public:
        explicit DragBar(QDialog* dlg,
                         std::function<Qt::Edges(const QPoint&)> edges_fn,
                         QWidget* parent = nullptr)
            : QWidget(parent), dlg_(dlg), edges_fn_(std::move(edges_fn)) {
            setMouseTracking(true);
        }

    protected:
        void mousePressEvent(QMouseEvent* event) override {
            if (event != nullptr && event->button() == Qt::LeftButton && dlg_ != nullptr &&
                dlg_->windowHandle() != nullptr) {
                const QPoint dlg_pos = mapTo(dlg_, event->position().toPoint());
                const Qt::Edges edges = edges_fn_(dlg_pos);
                if (edges != Qt::Edges{}) {
                    dlg_->windowHandle()->startSystemResize(edges);
                } else {
                    dlg_->windowHandle()->startSystemMove();
                }
                event->accept();
                return;
            }
            QWidget::mousePressEvent(event);
        }

    private:
        QDialog* dlg_ = nullptr;
        std::function<Qt::Edges(const QPoint&)> edges_fn_;
    };

    auto* filter = new ResizeFilter(dialog, edges_at, cursor_for_edges);
    dialog->installEventFilter(filter);

    auto* bar_filter = new ResizeFilter(dialog, bar_edges_at, cursor_for_edges);
    auto* bar = new DragBar(dialog, bar_edges_at, dialog);
    bar->setObjectName(QStringLiteral("dialogTitleBar"));
    bar->setFixedHeight(32);
    bar->installEventFilter(bar_filter);

    auto* lay = new QHBoxLayout(bar);
    lay->setContentsMargins(12, 0, 4, 0);
    lay->setSpacing(8);

    auto* title_lbl = new QLabel(title, bar);
    title_lbl->setObjectName(QStringLiteral("dialogTitleLabel"));
    title_lbl->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    lay->addWidget(title_lbl, 1);

    auto* close_btn = new QToolButton(bar);
    close_btn->setObjectName(QStringLiteral("winCloseBtn"));
    close_btn->setText(QStringLiteral("\u2715"));
    close_btn->setToolTip(QStringLiteral("Close"));
    close_btn->setFocusPolicy(Qt::NoFocus);
    close_btn->setAutoRaise(true);
    QObject::connect(close_btn, &QToolButton::clicked, dialog, &QDialog::reject);
    lay->addWidget(close_btn);

    return bar;
}

}  // namespace mouse
