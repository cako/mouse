#pragma once

#include "settings.hpp"

#include <QColor>
#include <QFont>
#include <QObject>
#include <QString>
#include <optional>
#include <vector>

class QApplication;
class QByteArray;
class QDialog;
class QWidget;

namespace mouse {

struct ThemeTokens {
    QString id;
    QString name;
    bool is_dark = true;
    QString qss_override_path;

    // Surfaces (luminance-layered)
    QColor bg_canvas;
    QColor bg_toolbar;
    QColor bg_surface;
    QColor bg_surface_alt;
    QColor bg_elevated;
    QColor bg_well;
    QColor bg_hover;
    QColor bg_active;
    QColor bg_selected;
    QColor bg_selected_inactive;

    // Borders
    QColor border_subtle;
    QColor border;
    QColor border_strong;

    // Text
    QColor text_primary;
    QColor text_secondary;
    QColor text_muted;
    QColor text_disabled;
    QColor text_on_accent;
    QColor text_selected;

    // Accent & links
    QColor accent;
    QColor accent_hover;
    QColor accent_active;
    QColor accent_subtle;
    QColor accent_border;
    QColor link;
    QColor link_visited;

    // Semantic statuses
    QColor status_success;
    QColor status_success_bg;
    QColor status_success_border;
    QColor status_info;
    QColor status_info_bg;
    QColor status_info_border;
    QColor status_warning;
    QColor status_warning_bg;
    QColor status_warning_border;
    QColor status_danger;
    QColor status_danger_bg;
    QColor status_danger_border;
    QColor status_neutral;
    QColor status_neutral_bg;
    QColor status_neutral_border;

    // Scrollbars
    QColor scrollbar_handle;
    QColor scrollbar_handle_hover;

    // Metrics & fonts
    int radius_sm = 4;
    int radius_md = 6;
    int radius_lg = 8;
    int radius_pill = 10;
    int table_row_height = 32;
    QString font_ui = QStringLiteral("Inter");
    QString font_mono = QStringLiteral("JetBrains Mono");
};

struct ThemeDescriptor {
    QString id;
    QString name;
    bool is_dark = true;
    QString source_path;
};

/// Central decoupled theme loader, token store, and live QSS renderer.
class ThemeManager final : public QObject {
    Q_OBJECT

public:
    static ThemeManager& instance();

    [[nodiscard]] std::vector<ThemeDescriptor> available_themes() const;
    [[nodiscard]] const ThemeTokens& tokens() const noexcept { return tokens_; }
    [[nodiscard]] const QString& active_theme_id() const noexcept { return active_theme_id_; }
    [[nodiscard]] QString resolved_theme_id() const noexcept { return tokens_.id; }

    [[nodiscard]] QFont ui_font(double pt_size = -1.0,
                                QFont::Weight weight = QFont::Normal) const;
    [[nodiscard]] QFont mono_font(double pt_size = -1.0) const;

    [[nodiscard]] static ThemeTokens default_dark_tokens();
    [[nodiscard]] static ThemeTokens default_light_tokens();
    [[nodiscard]] static std::optional<ThemeTokens> load_theme_json(
        const QByteArray& json_bytes,
        const ThemeTokens& fallback);
    [[nodiscard]] static QString render_qss_template(const QString& qss_template,
                                                     const ThemeTokens& tokens);

    void apply(QApplication& app, const QString& theme_id_or_auto, ThemeMode legacy_mode);
    void reload(QApplication& app);

    /// Allows tests to register extra search directories ahead of built-in resources.
    void set_extra_search_dirs(std::vector<QString> dirs);

signals:
    void theme_changed();

private:
    ThemeManager() = default;

    [[nodiscard]] std::vector<QString> search_directories() const;
    [[nodiscard]] ThemeTokens resolve_tokens_for_id(const QString& target_id) const;
    [[nodiscard]] QString load_base_qss(const ThemeTokens& t) const;

    ThemeTokens tokens_ = default_dark_tokens();
    QString active_theme_id_ = QStringLiteral("auto");
    ThemeMode last_legacy_mode_ = ThemeMode::System;
    std::vector<QString> extra_search_dirs_;
};

/// Captures the native system Qt style/palette and loads bundled fonts once.
void init_theme_system(QApplication& app);

/// Applies a theme by explicit ID (or legacy ThemeMode when theme_id is empty).
void apply_mouse_theme(QApplication& app, ThemeMode mode, const QString& theme_id = {});

/// Converts a top-level QDialog to frameless mode and returns a sleek draggable
/// dark/light title bar with a close button (matching the active theme).
[[nodiscard]] QWidget* make_dialog_title_bar(QDialog* dialog, const QString& title);

}  // namespace mouse
