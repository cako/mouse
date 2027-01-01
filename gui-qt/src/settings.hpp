#pragma once

#include "paper.hpp"

#include <QByteArray>
#include <QString>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace mouse {

enum class ThemeMode {
    Dark,
    Light,
    System,
};

enum class PdfOpenMode {
    InApp,
    External,
};

enum class FamilyTreeOrientation {
    Horizontal,
    Vertical,
};

enum class PdfColorMode {
    Auto,
    Normal,
    Sepia,
    Dark,
    DarkSepia,
    DuotoneLight,
    DuotoneDark,
};

enum class PdfZoomMode {
    FitWidth,
    Custom,
};

struct PdfReadingState {
    int page = 1;
    PdfZoomMode zoom_mode = PdfZoomMode::FitWidth;
    double zoom_factor = 1.0;
    bool content_centering = true;
    bool column_mode = false;
    std::optional<double> scroll_y_frac;
    std::optional<double> scroll_x_frac;
};

struct SavedPdfTab {
    QString doc_id;
    QString title;
    QString file_path;
};

struct WindowGeometry {
    std::optional<int> x;
    std::optional<int> y;
    std::optional<int> width;
    std::optional<int> height;
    bool maximized = false;
    bool fullscreen = false;
    QString screen_name;
};

struct LibraryViewState {
    QString selected_doc_id;
    std::optional<int> scroll_y;
    std::optional<int> scroll_x;
    std::optional<int> sort_column;
    bool sort_ascending = false;
    QString search_query;
    bool unresolved_filter = false;
    bool unembedded_filter = false;
    int inspector_tab_index = 0;
};

struct TopicMapViewState {
    std::optional<double> zoom;
    std::optional<double> pan_x;
    std::optional<double> pan_y;
    std::optional<int> active_group_filter;
    bool multi_group_only = false;
    bool show_regions = true;
    QString selected_doc_id;
};

/// The text model that labels connections in the family tree. Mouse picks none by itself.
struct LinkLabelChoice {
    static constexpr const char* kOpenRouter = "openrouter";
    static constexpr const char* kGemini = "gemini";

    QString provider;  ///< `kOpenRouter`, `kGemini` or empty.
    QString model;     ///< The provider's own name for the model.

    [[nodiscard]] bool complete() const { return !provider.isEmpty() && !model.isEmpty(); }
    bool operator==(const LinkLabelChoice&) const = default;
};

/// "OpenRouter" or "Gemini".
[[nodiscard]] QString link_label_provider_name(const QString& provider);

struct AppSettings {
    static constexpr int kMinZoomLevel = -5;
    static constexpr int kMaxZoomLevel = 16;
    static constexpr int kFactoryZoomLevel = 0;
    static constexpr const char* kDefaultDoiResolver = "https://dx.doi.org/{doi}";
    static constexpr const char* kDefaultIsbnResolver = "https://openlibrary.org/isbn/{isbn}";
    static constexpr const char* kDefaultSearchResolver =
        "https://duckduckgo.com/?q={title}+{authors}+{year}";

    ThemeMode theme = ThemeMode::System;
    QString theme_id;
    QString doi_resolver = QString::fromLatin1(kDefaultDoiResolver);
    QString isbn_resolver = QString::fromLatin1(kDefaultIsbnResolver);
    QString search_resolver = QString::fromLatin1(kDefaultSearchResolver);
    bool resolve_non_pdf_on_double_click = true;
    LinkLabelChoice link_labels;
    FamilyTreeOrientation family_tree_orientation = FamilyTreeOrientation::Horizontal;
    PdfOpenMode pdf_open_mode = PdfOpenMode::InApp;
    PdfColorMode pdf_color_mode = PdfColorMode::Auto;
    bool pdf_outline_visible = false;
    PdfZoomMode pdf_zoom_mode = PdfZoomMode::FitWidth;
    double pdf_zoom_factor = 1.0;
    bool pdf_content_centering = true;
    bool pdf_auto_detect_columns = true;
    int zoom_level = kFactoryZoomLevel;
    WindowGeometry window;
    std::vector<int> column_widths;
    std::vector<int> main_splitter;
    std::vector<int> right_splitter;
    QByteArray library_dock_state;
    QByteArray topic_map_dock_state;
    LibraryViewState library_state;
    TopicMapViewState topic_map_state;
    std::unordered_map<std::string, PdfReadingState> pdf_positions;
    std::vector<SavedPdfTab> open_pdf_tabs;
    int active_tab_index = 0;
    bool onboarding_completed = false;
};

[[nodiscard]] std::filesystem::path default_settings_path();
[[nodiscard]] QString theme_mode_to_string(ThemeMode mode);
[[nodiscard]] ThemeMode theme_mode_from_string(const QString& str) noexcept;
[[nodiscard]] QString pdf_open_mode_to_string(PdfOpenMode mode);
[[nodiscard]] PdfOpenMode pdf_open_mode_from_string(const QString& str) noexcept;
[[nodiscard]] QString family_tree_orientation_to_string(FamilyTreeOrientation orientation);
[[nodiscard]] FamilyTreeOrientation family_tree_orientation_from_string(const QString& str) noexcept;
[[nodiscard]] QString pdf_color_mode_to_string(PdfColorMode mode);
[[nodiscard]] PdfColorMode pdf_color_mode_from_string(const QString& str) noexcept;
[[nodiscard]] QString pdf_zoom_mode_to_string(PdfZoomMode mode);
[[nodiscard]] PdfZoomMode pdf_zoom_mode_from_string(const QString& str) noexcept;
struct UrlTemplateVars {
    QString doi;
    QString arxiv;
    QString isbn;
    QString title;
    QString authors;
    QString year;
};

[[nodiscard]] QString expand_url_template(const QString& raw_template,
                                          const UrlTemplateVars& vars);
[[nodiscard]] QString normalize_doi_resolver(const QString& raw);
[[nodiscard]] QString resolve_doi_url(const QString& doi,
                                      const QString& resolver = {},
                                      const UrlTemplateVars& extra = {});
[[nodiscard]] QString normalize_isbn_resolver(const QString& raw);
[[nodiscard]] QString resolve_isbn_url(const QString& isbn,
                                       const QString& resolver = {},
                                       const UrlTemplateVars& extra = {});
[[nodiscard]] QString normalize_search_resolver(const QString& raw);
[[nodiscard]] QString resolve_search_url(const UrlTemplateVars& vars,
                                         const QString& resolver = {});

struct LibraryConfig {
    static constexpr const char* kDefaultLibraryDir = "~/Mouseion";
    static constexpr const char* kDefaultFilenameTemplate = "{author} - {year} - {title}";
    static constexpr const char* kDefaultLlmProviderPriority = "gemini";
    static constexpr const char* kDefaultLlmModelGemini = "gemini-3.8-flash";
    static constexpr const char* kDefaultLlmModelOpenRouter = "google/gemini-3.8-flash";
    static constexpr const char* kDefaultEmbeddingModelGemini = "gemini-embedding-2";
    static constexpr const char* kDefaultEmbeddingModelOpenRouter = "google/gemini-embedding-2";

    QString library_dir = QString::fromLatin1(kDefaultLibraryDir);
    QString filename_template = QString::fromLatin1(kDefaultFilenameTemplate);
    QString llm_provider_priority = QString::fromLatin1(kDefaultLlmProviderPriority);
    QString llm_model_gemini = QString::fromLatin1(kDefaultLlmModelGemini);
    QString llm_model_openrouter = QString::fromLatin1(kDefaultLlmModelOpenRouter);
    QString embedding_model_gemini = QString::fromLatin1(kDefaultEmbeddingModelGemini);
    QString embedding_model_openrouter = QString::fromLatin1(kDefaultEmbeddingModelOpenRouter);
};

[[nodiscard]] std::filesystem::path default_library_config_path();
[[nodiscard]] LibraryConfig load_library_config(
    const std::filesystem::path& config_path = default_library_config_path());
[[nodiscard]] QString format_canonical_filename(const std::vector<AuthorName>& authors,
                                                bool has_et_al,
                                                std::optional<int> year,
                                                const QString& title,
                                                const QString& filename_template,
                                                const QString& ext,
                                                const QString& fallback_filename = {});
[[nodiscard]] bool is_path_inside_library_dir(const QString& file_path,
                                              const QString& library_dir);
[[nodiscard]] QString resolve_collision_safe_path(const QString& dir,
                                                  const QString& desired_name,
                                                  const QString& existing_src = {});
[[nodiscard]] AppSettings load_settings(const std::filesystem::path& path);
[[nodiscard]] bool save_settings(const std::filesystem::path& path, const AppSettings& settings);

}  // namespace mouse
