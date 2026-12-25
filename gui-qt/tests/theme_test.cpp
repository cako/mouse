#include "icons.hpp"
#include "theme.hpp"

#include <QApplication>
#include <QFile>
#include <QFontInfo>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>

#define MOUSE_CHECK(cond)                                                               \
    do {                                                                                \
        if (!(cond)) {                                                                  \
            std::cerr << "Check failed: " #cond " at " << __FILE__ << ":" << __LINE__ \
                      << "\n";                                                          \
            std::abort();                                                               \
        }                                                                               \
    } while (false)

namespace {

struct TempDir {
    std::filesystem::path path;

    TempDir() {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = std::filesystem::temp_directory_path() /
               ("mouse_qt_theme_test_" + std::to_string(stamp));
        std::filesystem::create_directories(path);
    }

    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

void test_builtin_themes_and_qss_substitution(QApplication& app) {
    mouse::init_theme_system(app);
    auto& mgr = mouse::ThemeManager::instance();

    const auto themes = mgr.available_themes();
    MOUSE_CHECK(themes.size() >= 13);

    QFile qss_file(QStringLiteral(":/themes/base.qss"));
    MOUSE_CHECK(qss_file.open(QIODevice::ReadOnly | QIODevice::Text));
    const QString raw_qss = QString::fromUtf8(qss_file.readAll());
    MOUSE_CHECK(!raw_qss.isEmpty());
    // Must omit font-size: rules so Ctrl++ / Ctrl+- zoom scaling works cleanly.
    MOUSE_CHECK(!raw_qss.contains(QStringLiteral("font-size:")));

    for (const char* id : {"monokai_pro", "obsidian_ember", "midnight_jade", "tokyo_graphite",
                           "gruvbox_modern", "studio_alabaster", "nordic_mist", "linear_dark",
                           "linear_light", "slate_dark", "slate_light", "warm_dark",
                           "warm_light"}) {
        mgr.apply(app, QString::fromLatin1(id), mouse::ThemeMode::System);
        const mouse::ThemeTokens& t = mgr.tokens();
        MOUSE_CHECK(t.id == QString::fromLatin1(id));
        MOUSE_CHECK(t.bg_canvas.isValid());
        MOUSE_CHECK(t.bg_surface.isValid());
        MOUSE_CHECK(t.accent.isValid());
        MOUSE_CHECK(t.text_primary.isValid());

        const QString rendered = mouse::ThemeManager::render_qss_template(raw_qss, t);
        MOUSE_CHECK(!rendered.isEmpty());
        MOUSE_CHECK(!rendered.contains(QLatin1Char('@')));
        MOUSE_CHECK(!app.styleSheet().isEmpty());
    }

    // Verify bundled Inter & JetBrains Mono fonts resolve.
    const QFont ui = mgr.ui_font(10.0);
    const QFont mono = mgr.mono_font(10.0);
    MOUSE_CHECK(QFontInfo(ui).family().contains(QStringLiteral("Inter"), Qt::CaseInsensitive));
    MOUSE_CHECK(QFontInfo(mono).family().contains(QStringLiteral("JetBrains"), Qt::CaseInsensitive));
}

void test_custom_theme_override_and_malformed_fallback(QApplication& app) {
    TempDir dir;
    const auto custom_json = dir.path / "custom_nord.json";
    {
        std::ofstream out(custom_json);
        out << R"({
            "id": "custom_nord",
            "name": "Nord Test",
            "is_dark": true,
            "colors": {
                "bg_canvas": "#2E3440",
                "accent": "#88C0D0"
            },
            "metrics": {
                "table_row_height": 36
            }
        })";
    }
    const auto bad_json = dir.path / "broken.json";
    {
        std::ofstream out(bad_json);
        out << "{ invalid json !!!";
    }

    auto& mgr = mouse::ThemeManager::instance();
    mgr.set_extra_search_dirs({QString::fromStdString(dir.path.string())});

    const auto list = mgr.available_themes();
    bool found_custom = false;
    bool found_broken = false;
    for (const auto& d : list) {
        if (d.id == QStringLiteral("custom_nord")) {
            found_custom = true;
        }
        if (d.id == QStringLiteral("broken")) {
            found_broken = true;
        }
    }
    MOUSE_CHECK(found_custom);
    MOUSE_CHECK(!found_broken);

    mgr.apply(app, QStringLiteral("custom_nord"), mouse::ThemeMode::Dark);
    MOUSE_CHECK(mgr.tokens().id == QStringLiteral("custom_nord"));
    MOUSE_CHECK(mgr.tokens().bg_canvas == QColor(0x2E, 0x34, 0x40));
    MOUSE_CHECK(mgr.tokens().accent == QColor(0x88, 0xC0, 0xD0));
    MOUSE_CHECK(mgr.tokens().table_row_height == 36);

    // Malformed payload returns std::nullopt without crashing.
    const auto parsed_bad =
        mouse::ThemeManager::load_theme_json("{ bad", mouse::ThemeManager::default_dark_tokens());
    MOUSE_CHECK(!parsed_bad.has_value());

    mgr.set_extra_search_dirs({});
}

void test_auto_native_and_icons(QApplication& app) {
    auto& mgr = mouse::ThemeManager::instance();
    mgr.apply(app, QStringLiteral("auto"), mouse::ThemeMode::System);
    MOUSE_CHECK(mgr.active_theme_id() == QStringLiteral("auto"));
    MOUSE_CHECK(mgr.resolved_theme_id() == QStringLiteral("linear_dark") ||
                mgr.resolved_theme_id() == QStringLiteral("linear_light"));

    mgr.apply(app, QStringLiteral("native"), mouse::ThemeMode::System);
    MOUSE_CHECK(mgr.active_theme_id() == QStringLiteral("native"));
    MOUSE_CHECK(app.styleSheet().isEmpty());

    mgr.apply(app, QStringLiteral("slate_dark"), mouse::ThemeMode::Dark);
    MOUSE_CHECK(mgr.tokens().accent == QColor(0x54, 0x7D, 0xA6));
    MOUSE_CHECK(mgr.tokens().link == QColor(0x7D, 0xA3, 0xC8));
    MOUSE_CHECK(mgr.tokens().bg_elevated == QColor(0x1B, 0x21, 0x30));
    MOUSE_CHECK(mgr.tokens().border == QColor(0x30, 0x3B, 0x52));

    mgr.apply(app, QStringLiteral("slate_light"), mouse::ThemeMode::Light);
    MOUSE_CHECK(mgr.tokens().accent == QColor(0x3B, 0x65, 0x90));
    MOUSE_CHECK(mgr.tokens().bg_canvas == QColor(0xF5, 0xF6, 0xF8));
    MOUSE_CHECK(mgr.tokens().bg_well == QColor(0xED, 0xF2, 0xF7));
    MOUSE_CHECK(mgr.tokens().border == QColor(0xB8, 0xC5, 0xD6));

    mgr.apply(app, QStringLiteral("slate_dark"), mouse::ThemeMode::Dark);
    const QIcon ic1 = mouse::icon(mouse::IconId::Search, mgr.tokens().accent, 16);
    const QIcon ic2 = mouse::icon(mouse::IconId::BookOpen, mgr.tokens().text_on_accent, 14);
    const QIcon ic3 = mouse::icon(mouse::IconId::Hourglass, mgr.tokens().text_secondary, 14);
    const QIcon ic4 = mouse::icon(mouse::IconId::Trash, mgr.tokens().status_danger, 14);
    MOUSE_CHECK(!ic1.isNull());
    MOUSE_CHECK(!ic2.isNull());
    MOUSE_CHECK(!ic3.isNull());
    MOUSE_CHECK(!ic4.isNull());
    MOUSE_CHECK(!ic1.pixmap(16, 16).isNull());
    MOUSE_CHECK(!ic3.pixmap(14, 14).isNull());
    MOUSE_CHECK(!ic4.pixmap(14, 14).isNull());
    mouse::clear_icon_cache();

    for (bool dark : {true, false}) {
        const QIcon app_ic = mouse::app_icon(dark);
        MOUSE_CHECK(!app_ic.isNull());
        for (int sz : {16, 32, 64, 256}) {
            MOUSE_CHECK(!app_ic.pixmap(sz, sz).isNull());
        }
    }
}

}  // namespace

int main(int argc, char* argv[]) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);

    test_builtin_themes_and_qss_substitution(app);
    test_custom_theme_override_and_malformed_fallback(app);
    test_auto_native_and_icons(app);

    std::cout << "All mouse_qt_theme_tests passed.\n";
    return 0;
}
