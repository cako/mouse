#pragma once

#include <QString>
#include <filesystem>
#include <optional>
#include <vector>

namespace mouse {

enum class ThemeMode {
    Dark,
    Light,
    System,
};

struct WindowGeometry {
    std::optional<int> x;
    std::optional<int> y;
    std::optional<int> width;
    std::optional<int> height;
    bool maximized = false;
};

struct AppSettings {
    static constexpr int kMinZoomLevel = -5;
    static constexpr int kMaxZoomLevel = 16;
    static constexpr int kFactoryZoomLevel = 0;

    ThemeMode theme = ThemeMode::System;
    int zoom_level = kFactoryZoomLevel;
    WindowGeometry window;
    std::vector<int> column_widths;
    std::vector<int> main_splitter;
    std::vector<int> right_splitter;
};

[[nodiscard]] std::filesystem::path default_settings_path();
[[nodiscard]] QString theme_mode_to_string(ThemeMode mode);
[[nodiscard]] ThemeMode theme_mode_from_string(const QString& str) noexcept;
[[nodiscard]] AppSettings load_settings(const std::filesystem::path& path);
[[nodiscard]] bool save_settings(const std::filesystem::path& path, const AppSettings& settings);

}  // namespace mouse
