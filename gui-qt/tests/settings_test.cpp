#include "crash_logger.hpp"
#include "settings.hpp"
#include "update_checker.hpp"

#include <QFile>

#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>

namespace {

struct TempDir {
    std::filesystem::path path;

    TempDir() {
        const auto stamp =
            std::chrono::steady_clock::now().time_since_epoch().count();
        path = std::filesystem::temp_directory_path() /
               ("mouse_qt_settings_test_" + std::to_string(stamp));
        std::filesystem::create_directories(path);
    }

    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

void test_factory_defaults() {
    const mouse::AppSettings defaults;
    assert(defaults.theme == mouse::ThemeMode::System);
    assert(defaults.doi_resolver == QStringLiteral("https://dx.doi.org/"));
    assert(defaults.resolve_non_pdf_on_double_click);
    assert(defaults.pdf_open_mode == mouse::PdfOpenMode::InApp);
    assert(defaults.pdf_color_mode == mouse::PdfColorMode::Auto);
    assert(defaults.pdf_zoom_mode == mouse::PdfZoomMode::FitWidth);
    assert(defaults.pdf_zoom_factor == 1.0);
    assert(defaults.pdf_content_centering);
    assert(defaults.pdf_auto_detect_columns);
    assert(defaults.zoom_level == 0);
    assert(mouse::AppSettings::kFactoryZoomLevel == 0);
}

void test_missing_file_returns_defaults() {
    TempDir dir;
    const auto missing = dir.path / "does_not_exist.json";
    const auto loaded = mouse::load_settings(missing);
    assert(loaded.theme == mouse::ThemeMode::System);
    assert(loaded.zoom_level == 0);
}

void test_round_trip_and_clamping() {
    TempDir dir;
    const auto cfg_path = dir.path / "nested" / "settings.json";

    mouse::AppSettings s;
    s.theme = mouse::ThemeMode::Dark;
    s.theme_id = QStringLiteral("warm_dark");
    s.doi_resolver = QStringLiteral("doi.org");
    s.resolve_non_pdf_on_double_click = false;
    assert(!s.link_labels.complete());  // Mouse picks no model by itself.
    s.link_labels = {QStringLiteral("openrouter"), QStringLiteral("maker/some-model")};
    s.pdf_open_mode = mouse::PdfOpenMode::External;
    s.pdf_color_mode = mouse::PdfColorMode::Sepia;
    s.pdf_outline_visible = true;
    s.pdf_zoom_mode = mouse::PdfZoomMode::Custom;
    s.pdf_zoom_factor = 1.65;
    s.pdf_content_centering = false;
    s.pdf_auto_detect_columns = false;
    s.zoom_level = 3;
    s.pdf_positions["doc_a"] = mouse::PdfReadingState{
        12, mouse::PdfZoomMode::FitWidth, 1.45, true, false, 0.375, 0.125};
    s.pdf_positions["doc_b"] = mouse::PdfReadingState{
        -5, mouse::PdfZoomMode::Custom, 9.5, false, false, 5.0, -2.0};
    s.open_pdf_tabs = {
        {QStringLiteral("doc_a"), QStringLiteral("Paper A"), QStringLiteral("~/Articles/a.pdf")},
    };
    s.active_tab_index = 1;
    s.library_state.selected_doc_id = QStringLiteral("doc_42");
    s.library_state.scroll_y = 640;
    s.library_state.scroll_x = 120;
    s.library_state.sort_column = 1;
    s.library_state.sort_ascending = true;
    s.library_state.search_query = QStringLiteral("author:Knuth");
    s.library_state.unresolved_filter = true;
    s.library_state.unembedded_filter = true;
    s.library_state.inspector_tab_index = 1;
    s.topic_map_state.zoom = 2.5;
    s.topic_map_state.pan_x = -140.5;
    s.topic_map_state.pan_y = 88.25;
    s.topic_map_state.active_group_filter = 3;
    s.topic_map_state.multi_group_only = true;
    s.topic_map_state.show_regions = false;
    s.topic_map_state.selected_doc_id = QStringLiteral("doc_99");
    assert(mouse::save_settings(cfg_path, s));

    const auto loaded = mouse::load_settings(cfg_path);
    assert(loaded.theme == mouse::ThemeMode::Dark);
    assert(loaded.theme_id == QStringLiteral("warm_dark"));
    assert(loaded.doi_resolver == QStringLiteral("https://doi.org/"));
    assert(!loaded.resolve_non_pdf_on_double_click);
    assert(loaded.link_labels == s.link_labels);
    assert(loaded.pdf_open_mode == mouse::PdfOpenMode::External);
    assert(loaded.pdf_color_mode == mouse::PdfColorMode::Sepia);
    assert(loaded.pdf_outline_visible);
    assert(loaded.pdf_zoom_mode == mouse::PdfZoomMode::Custom);
    assert(loaded.pdf_zoom_factor > 1.64 && loaded.pdf_zoom_factor < 1.66);
    assert(!loaded.pdf_content_centering);
    assert(!loaded.pdf_auto_detect_columns);
    assert(loaded.zoom_level == 3);
    assert(loaded.pdf_positions.at("doc_a").page == 12);
    assert(loaded.pdf_positions.at("doc_a").zoom_mode == mouse::PdfZoomMode::FitWidth);
    assert(loaded.pdf_positions.at("doc_a").zoom_factor > 1.44);
    assert(loaded.pdf_positions.at("doc_a").content_centering);
    assert(loaded.pdf_positions.at("doc_a").scroll_y_frac.has_value());
    assert(*loaded.pdf_positions.at("doc_a").scroll_y_frac > 0.374 &&
           *loaded.pdf_positions.at("doc_a").scroll_y_frac < 0.376);
    assert(loaded.pdf_positions.at("doc_a").scroll_x_frac.has_value());
    assert(*loaded.pdf_positions.at("doc_a").scroll_x_frac > 0.124 &&
           *loaded.pdf_positions.at("doc_a").scroll_x_frac < 0.126);
    assert(loaded.pdf_positions.at("doc_b").page == 1);
    assert(loaded.pdf_positions.at("doc_b").zoom_factor == 4.0);
    assert(!loaded.pdf_positions.at("doc_b").content_centering);
    assert(loaded.pdf_positions.at("doc_b").scroll_y_frac.has_value());
    assert(*loaded.pdf_positions.at("doc_b").scroll_y_frac == 2.0);
    assert(loaded.pdf_positions.at("doc_b").scroll_x_frac.has_value());
    assert(*loaded.pdf_positions.at("doc_b").scroll_x_frac == -0.5);
    assert(loaded.open_pdf_tabs.size() == 1);
    assert(loaded.open_pdf_tabs[0].doc_id == QStringLiteral("doc_a"));
    assert(loaded.active_tab_index == 1);
    assert(loaded.library_state.selected_doc_id == QStringLiteral("doc_42"));
    assert(loaded.library_state.scroll_y.has_value());
    assert(*loaded.library_state.scroll_y == 640);
    assert(loaded.library_state.scroll_x.has_value());
    assert(*loaded.library_state.scroll_x == 120);
    assert(loaded.library_state.sort_column.has_value());
    assert(*loaded.library_state.sort_column == 1);
    assert(loaded.library_state.sort_ascending);
    assert(loaded.library_state.search_query == QStringLiteral("author:Knuth"));
    assert(loaded.library_state.unresolved_filter);
    assert(loaded.library_state.unembedded_filter);
    assert(loaded.library_state.inspector_tab_index == 1);
    assert(loaded.topic_map_state.zoom.has_value());
    assert(*loaded.topic_map_state.zoom > 2.49 && *loaded.topic_map_state.zoom < 2.51);
    assert(loaded.topic_map_state.pan_x.has_value());
    assert(*loaded.topic_map_state.pan_x > -140.6 && *loaded.topic_map_state.pan_x < -140.4);
    assert(loaded.topic_map_state.pan_y.has_value());
    assert(*loaded.topic_map_state.pan_y > 88.2 && *loaded.topic_map_state.pan_y < 88.3);
    assert(loaded.topic_map_state.active_group_filter.has_value());
    assert(*loaded.topic_map_state.active_group_filter == 3);
    assert(loaded.topic_map_state.multi_group_only);
    assert(!loaded.topic_map_state.show_regions);
    assert(loaded.topic_map_state.selected_doc_id == QStringLiteral("doc_99"));
    assert(mouse::pdf_color_mode_from_string("auto") == mouse::PdfColorMode::Auto);
    assert(mouse::pdf_color_mode_to_string(mouse::PdfColorMode::Auto) == QStringLiteral("auto"));
    assert(mouse::pdf_color_mode_from_string("dark") == mouse::PdfColorMode::Dark);
    assert(mouse::pdf_color_mode_from_string("dark_sepia") == mouse::PdfColorMode::DarkSepia);
    assert(mouse::pdf_color_mode_to_string(mouse::PdfColorMode::DarkSepia) ==
           QStringLiteral("dark_sepia"));
    assert(mouse::pdf_color_mode_from_string("duotone_light") == mouse::PdfColorMode::DuotoneLight);
    assert(mouse::pdf_color_mode_to_string(mouse::PdfColorMode::DuotoneLight) ==
           QStringLiteral("duotone_light"));
    assert(mouse::pdf_color_mode_from_string("duotone_dark") == mouse::PdfColorMode::DuotoneDark);
    assert(mouse::pdf_color_mode_to_string(mouse::PdfColorMode::DuotoneDark) ==
           QStringLiteral("duotone_dark"));
    assert(mouse::pdf_zoom_mode_from_string("fit_width") == mouse::PdfZoomMode::FitWidth);
    assert(mouse::pdf_zoom_mode_from_string("fit_content") == mouse::PdfZoomMode::FitWidth);
    assert(mouse::pdf_zoom_mode_from_string("unknown") == mouse::PdfZoomMode::FitWidth);

    s.theme = mouse::ThemeMode::Light;
    s.resolve_non_pdf_on_double_click = true;
    s.pdf_open_mode = mouse::PdfOpenMode::InApp;
    s.pdf_zoom_mode = mouse::PdfZoomMode::FitWidth;
    s.pdf_content_centering = true;
    s.pdf_auto_detect_columns = true;
    s.pdf_zoom_factor = 9.5;
    s.zoom_level = 999;
    assert(mouse::save_settings(cfg_path, s));
    const auto clamped_high = mouse::load_settings(cfg_path);
    assert(clamped_high.theme == mouse::ThemeMode::Light);
    assert(clamped_high.resolve_non_pdf_on_double_click);
    assert(clamped_high.pdf_open_mode == mouse::PdfOpenMode::InApp);
    assert(clamped_high.pdf_zoom_mode == mouse::PdfZoomMode::FitWidth);
    assert(clamped_high.pdf_content_centering);
    assert(clamped_high.pdf_auto_detect_columns);
    assert(clamped_high.pdf_zoom_factor == 4.0);
    assert(clamped_high.zoom_level == mouse::AppSettings::kMaxZoomLevel);

    assert(mouse::pdf_open_mode_from_string("unknown") == mouse::PdfOpenMode::InApp);

    s.theme = mouse::ThemeMode::System;
    s.pdf_zoom_factor = 0.01;
    s.zoom_level = -999;
    assert(mouse::save_settings(cfg_path, s));
    const auto clamped_low = mouse::load_settings(cfg_path);
    assert(clamped_low.theme == mouse::ThemeMode::System);
    assert(clamped_low.pdf_zoom_factor == 0.25);
    assert(clamped_low.zoom_level == mouse::AppSettings::kMinZoomLevel);
}

void test_corrupt_json_falls_back_to_defaults() {
    TempDir dir;
    const auto bad_path = dir.path / "bad.json";
    {
        std::ofstream out(bad_path);
        out << "{ not valid json !!!";
    }
    assert(mouse::normalize_doi_resolver(QStringLiteral("")) ==
           QStringLiteral("https://dx.doi.org/"));
    assert(mouse::normalize_doi_resolver(QStringLiteral("dx.doi.org")) ==
           QStringLiteral("https://dx.doi.org/"));
    assert(mouse::resolve_doi_url(QStringLiteral("10.1000/182")) ==
           QStringLiteral("https://dx.doi.org/10.1000/182"));
    assert(mouse::resolve_doi_url(QStringLiteral("10.1000/182"), QStringLiteral("https://doi.org/")) ==
           QStringLiteral("https://doi.org/10.1000/182"));
    assert(mouse::resolve_doi_url(QStringLiteral("https://example.org/10.1000/182")) ==
           QStringLiteral("https://example.org/10.1000/182"));

    const auto loaded = mouse::load_settings(bad_path);
    assert(loaded.theme == mouse::ThemeMode::System);
    assert(loaded.zoom_level == 0);
}

void test_window_geometry_and_layout() {
    TempDir dir;
    const auto cfg_path = dir.path / "layout.json";

    mouse::AppSettings s;
    s.theme = mouse::ThemeMode::Dark;
    s.zoom_level = 3;
    s.window.maximized = true;
    s.window.fullscreen = true;
    s.window.screen_name = QStringLiteral("DP-2");
    s.column_widths = {80, 520, 210, 170};
    s.main_splitter = {980, 440};
    s.right_splitter = {420, 460};
    s.library_dock_state = QByteArray("dock-state-bytes");
    assert(mouse::save_settings(cfg_path, s));

    const auto loaded = mouse::load_settings(cfg_path);
    assert(loaded.theme == mouse::ThemeMode::Dark);
    assert(loaded.zoom_level == 3);
    assert(loaded.window.x == 120);
    assert(loaded.window.y == 85);
    assert(loaded.window.width == 1440);
    assert(loaded.window.height == 900);
    assert(loaded.window.maximized);
    assert(loaded.window.fullscreen);
    assert(loaded.window.screen_name == QStringLiteral("DP-2"));
    assert((loaded.column_widths == std::vector<int>{80, 520, 210, 170}));
    assert((loaded.main_splitter == std::vector<int>{980, 440}));
    assert((loaded.right_splitter == std::vector<int>{420, 460}));
    assert(loaded.library_dock_state == QByteArray("dock-state-bytes"));

    // Tiny invalid dimensions are ignored while theme/zoom remain intact.
    const auto tiny_path = dir.path / "tiny.json";
    {
        std::ofstream out(tiny_path);
        out << R"({"theme":"light","zoom_level":1,"window":{"x":10,"y":10,"width":10,"height":10}})";
    }
    const auto tiny_loaded = mouse::load_settings(tiny_path);
    assert(tiny_loaded.theme == mouse::ThemeMode::Light);
    assert(tiny_loaded.zoom_level == 1);
    assert(!tiny_loaded.window.width.has_value());
    assert(!tiny_loaded.window.height.has_value());

    // Backward-compatible minimal settings file loads cleanly.
    const auto minimal_path = dir.path / "minimal.json";
    {
        std::ofstream out(minimal_path);
        out << R"({"theme":"dark","zoom_level":3})";
    }
    const auto min_loaded = mouse::load_settings(minimal_path);
    assert(min_loaded.theme == mouse::ThemeMode::Dark);
    assert(min_loaded.theme_id.isEmpty());
    assert(min_loaded.zoom_level == 3);
    assert(min_loaded.column_widths.empty());
    assert(!min_loaded.window.width.has_value());
    assert(min_loaded.family_tree_orientation == mouse::FamilyTreeOrientation::Horizontal);

    // Family tree default orientation round-trips and falls back cleanly on unknown values.
    mouse::AppSettings ft_settings;
    assert(ft_settings.family_tree_orientation == mouse::FamilyTreeOrientation::Horizontal);
    ft_settings.family_tree_orientation = mouse::FamilyTreeOrientation::Vertical;
    const auto ft_path = dir.path / "family_orientation.json";
    assert(mouse::save_settings(ft_settings, ft_path));
    assert(mouse::load_settings(ft_path).family_tree_orientation ==
           mouse::FamilyTreeOrientation::Vertical);
    assert(mouse::family_tree_orientation_from_string(QStringLiteral("unknown")) ==
           mouse::FamilyTreeOrientation::Horizontal);
}

void test_update_checker_helpers() {
    assert(mouse::UpdateChecker::is_newer_version(QStringLiteral("0.1.0"),
                                                  QStringLiteral("v0.1.1")));
    assert(mouse::UpdateChecker::is_newer_version(QStringLiteral("v0.1.0"),
                                                  QStringLiteral("0.2.0")));
    assert(!mouse::UpdateChecker::is_newer_version(QStringLiteral("0.1.0"),
                                                   QStringLiteral("v0.1.0")));
    assert(!mouse::UpdateChecker::is_newer_version(QStringLiteral("0.2.0"),
                                                   QStringLiteral("v0.1.9")));
    const QByteArray sums =
        "122bdfb2eb5a094feb9148cf781a767711d5a843ce8a8cfd9ecd89ccd744ff43  mouse-0.1.0-linux-x86_64.tar.gz\n"
        "c1f4632a870545b2f4dd78f0bfa1bbc314af1c63d4c3108eddf138bb0f79d303  mouse-0.1.0-windows-x86_64-setup.exe\n";
    assert(mouse::UpdateChecker::extract_sha256_for_asset(
               sums, QStringLiteral("mouse-0.1.0-windows-x86_64-setup.exe")) ==
           QStringLiteral("c1f4632a870545b2f4dd78f0bfa1bbc314af1c63d4c3108eddf138bb0f79d303"));
    assert(mouse::UpdateChecker::extract_sha256_for_asset(sums, QStringLiteral("missing.exe"))
               .isEmpty());
    const QStringList win_args = mouse::UpdateChecker::windows_installer_args();
    assert(win_args.contains(QStringLiteral("/SILENT")));
    assert(win_args.contains(QStringLiteral("/CLOSEAPPLICATIONS")));
    assert(win_args.contains(QStringLiteral("/RELAUNCH")));
}

void test_crash_logger() {
    TempDir dir;
    const auto log_path = dir.path / "logs" / "mouse-qt.log";
    const auto active = mouse::install_crash_logger(log_path);
    assert(active == log_path);
    assert(mouse::active_crash_log_path() == log_path);
    mouse::log_crash_message("WARN", "sample warning line");

    QFile f(QString::fromStdString(log_path.string()));
    assert(f.open(QIODevice::ReadOnly));
    const QByteArray content = f.readAll();
    assert(content.contains("mouse-qt session start"));
    assert(content.contains("sample warning line"));
}

void test_canonical_filename_and_managed_library_helpers() {
    // 1 author -> surname only (matching mouse-core).
    {
        const std::vector<mouse::AuthorName> authors = {
            {QStringLiteral("Leonid Maksimovich"), QStringLiteral("Brekhovskikh")},
        };
        const QString name = mouse::format_canonical_filename(
            authors, false, 1980, QStringLiteral("Waves in Layered Media"),
            QStringLiteral("{author} - {year} - {title}"), QStringLiteral("pdf"));
        assert(name == QStringLiteral("Brekhovskikh - 1980 - Waves in Layered Media.pdf"));
    }

    // 2 authors -> "Last1 & Last2".
    {
        const std::vector<mouse::AuthorName> authors = {
            {QStringLiteral("L. M."), QStringLiteral("Brekhovskikh")},
            {QStringLiteral("O. A."), QStringLiteral("Godin")},
        };
        const QString name = mouse::format_canonical_filename(
            authors, false, 1990, QStringLiteral("Acoustics of Layered Media: Part 1"),
            QStringLiteral("{author} - {year} - {title}"), QStringLiteral(".PDF"));
        assert(name == QStringLiteral("Brekhovskikh & Godin - 1990 - Acoustics of Layered Media Part 1.pdf"));
    }

    // 3+ authors or has_et_al -> "Last1 et al.".
    {
        const std::vector<mouse::AuthorName> authors = {
            {QStringLiteral("Ashish"), QStringLiteral("Vaswani")},
            {QStringLiteral("Noam"), QStringLiteral("Shazeer")},
            {QStringLiteral("Niki"), QStringLiteral("Parmar")},
        };
        const QString name = mouse::format_canonical_filename(
            authors, false, 2017, QStringLiteral("Attention Is All You Need"),
            QStringLiteral("{author} - {year} - {title}"), QStringLiteral("pdf"));
        assert(name == QStringLiteral("Vaswani et al. - 2017 - Attention Is All You Need.pdf"));
    }

    // Missing year / Unknown author -> clean separators without dangling dashes.
    {
        const std::vector<mouse::AuthorName> authors = {
            {QStringLiteral(""), QStringLiteral("Unknown")},
        };
        const QString name = mouse::format_canonical_filename(
            authors, false, std::nullopt, QStringLiteral("Notes on Scattering"),
            QStringLiteral("{author} - {year} - {title}"), QStringLiteral("djvu"));
        assert(name == QStringLiteral("Notes on Scattering.djvu"));
    }

    // Managed library boundary check (including prefix trap like Mouseion2).
    TempDir tmp;
    const auto lib_dir = tmp.path / "Mouseion";
    const auto sibling_dir = tmp.path / "Mouseion2";
    const auto sub_dir = lib_dir / "Books";
    std::filesystem::create_directories(sub_dir);
    std::filesystem::create_directories(sibling_dir);

    const auto in_lib = lib_dir / "Frenkiel - 1980 - Waves in Layered Media.pdf";
    const auto in_sub = sub_dir / "paper.pdf";
    const auto in_sibling = sibling_dir / "external.pdf";
    for (const auto& p : {in_lib, in_sub, in_sibling}) {
        QFile f(QString::fromStdString(p.string()));
        assert(f.open(QIODevice::WriteOnly));
        f.write("test");
    }

    const QString lib_q = QString::fromStdString(lib_dir.string());
    assert(mouse::is_path_inside_library_dir(QString::fromStdString(in_lib.string()), lib_q));
    assert(mouse::is_path_inside_library_dir(QString::fromStdString(in_sub.string()), lib_q));
    assert(!mouse::is_path_inside_library_dir(QString::fromStdString(in_sibling.string()), lib_q));

    // Collision-safe path resolution.
    const QString existing_same = mouse::resolve_collision_safe_path(
        lib_q, QStringLiteral("Frenkiel - 1980 - Waves in Layered Media.pdf"),
        QString::fromStdString(in_lib.string()));
    assert(QFileInfo(existing_same).canonicalFilePath() ==
           QFileInfo(QString::fromStdString(in_lib.string())).canonicalFilePath());

    const QString collided = mouse::resolve_collision_safe_path(
        lib_q, QStringLiteral("Frenkiel - 1980 - Waves in Layered Media.pdf"),
        QString::fromStdString(in_sub.string()));
    assert(QFileInfo(collided).fileName() ==
           QStringLiteral("Frenkiel - 1980 - Waves in Layered Media (2).pdf"));

    // load_library_config round-trip.
    const auto cfg_path = tmp.path / "config.json";
    {
        QFile cf(QString::fromStdString(cfg_path.string()));
        assert(cf.open(QIODevice::WriteOnly));
        cf.write(R"({"library_dir": "/tmp/MyLib", "filename_template": "{year} - {title}"})");
    }
    const mouse::LibraryConfig loaded = mouse::load_library_config(cfg_path);
    assert(loaded.library_dir == QStringLiteral("/tmp/MyLib"));
    assert(loaded.filename_template == QStringLiteral("{year} - {title}"));
}

}  // namespace

int main() {
    test_factory_defaults();
    test_missing_file_returns_defaults();
    test_round_trip_and_clamping();
    test_corrupt_json_falls_back_to_defaults();
    test_window_geometry_and_layout();
    test_update_checker_helpers();
    test_crash_logger();
    test_canonical_filename_and_managed_library_helpers();
    std::cout << "All mouse_qt_settings_tests passed.\n";
    return 0;
}
