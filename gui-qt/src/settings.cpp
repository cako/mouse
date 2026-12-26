#include "settings.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace mouse {

namespace {

constexpr int kMinWindowWidth = 480;
constexpr int kMinWindowHeight = 320;
constexpr std::size_t kMaxSavedSizes = 16;
constexpr std::size_t kMaxSavedPositions = 500;
constexpr std::size_t kMaxSavedTabs = 20;
constexpr double kMinPdfZoomFactor = 0.25;
constexpr double kMaxPdfZoomFactor = 4.0;
constexpr double kMinPdfScrollYFrac = -2.0;
constexpr double kMaxPdfScrollYFrac = 2.0;
constexpr double kMinPdfScrollXFrac = -0.5;
constexpr double kMaxPdfScrollXFrac = 1.5;

[[nodiscard]] std::vector<int> read_int_array(const QJsonObject& obj,
                                              const char* key,
                                              std::size_t max_count) {
    std::vector<int> out;
    const QJsonValue val = obj.value(QLatin1StringView(key));
    if (!val.isArray()) {
        return out;
    }
    const QJsonArray arr = val.toArray();
    for (const QJsonValue& item : arr) {
        if (out.size() >= max_count) {
            break;
        }
        if (item.isDouble()) {
            const int v = item.toInt();
            if (v > 0) {
                out.push_back(v);
            }
        }
    }
    return out;
}

void write_int_array(QJsonObject& obj, const char* key, const std::vector<int>& values) {
    if (values.empty()) {
        return;
    }
    QJsonArray arr;
    for (int v : values) {
        if (v > 0) {
            arr.append(v);
        }
    }
    if (!arr.isEmpty()) {
        obj.insert(QLatin1StringView(key), arr);
    }
}

}  // namespace

std::filesystem::path default_settings_path() {
    if (const QByteArray home = qgetenv("HOME"); !home.isEmpty()) {
        return std::filesystem::path(home.constData()) / ".mouse" / "settings.json";
    }
    return std::filesystem::path("./settings.json");
}

QString theme_mode_to_string(ThemeMode mode) {
    switch (mode) {
        case ThemeMode::Dark:
            return QStringLiteral("dark");
        case ThemeMode::Light:
            return QStringLiteral("light");
        case ThemeMode::System:
            return QStringLiteral("system");
    }
    return QStringLiteral("system");
}

ThemeMode theme_mode_from_string(const QString& str) noexcept {
    const QString lower = str.trimmed().toLower();
    if (lower == QStringLiteral("dark")) {
        return ThemeMode::Dark;
    }
    if (lower == QStringLiteral("light")) {
        return ThemeMode::Light;
    }
    return ThemeMode::System;
}

QString pdf_open_mode_to_string(PdfOpenMode mode) {
    switch (mode) {
        case PdfOpenMode::InApp:
            return QStringLiteral("in_app");
        case PdfOpenMode::External:
            return QStringLiteral("external");
    }
    return QStringLiteral("in_app");
}

PdfOpenMode pdf_open_mode_from_string(const QString& str) noexcept {
    const QString lower = str.trimmed().toLower();
    if (lower == QStringLiteral("external")) {
        return PdfOpenMode::External;
    }
    return PdfOpenMode::InApp;
}

QString pdf_color_mode_to_string(PdfColorMode mode) {
    switch (mode) {
        case PdfColorMode::Auto:
            return QStringLiteral("auto");
        case PdfColorMode::Normal:
            return QStringLiteral("normal");
        case PdfColorMode::Sepia:
            return QStringLiteral("sepia");
        case PdfColorMode::Dark:
            return QStringLiteral("dark");
        case PdfColorMode::DarkSepia:
            return QStringLiteral("dark_sepia");
        case PdfColorMode::DuotoneLight:
            return QStringLiteral("duotone_light");
        case PdfColorMode::DuotoneDark:
            return QStringLiteral("duotone_dark");
    }
    return QStringLiteral("normal");
}

PdfColorMode pdf_color_mode_from_string(const QString& str) noexcept {
    const QString lower = str.trimmed().toLower();
    if (lower == QStringLiteral("auto")) {
        return PdfColorMode::Auto;
    }
    if (lower == QStringLiteral("sepia")) {
        return PdfColorMode::Sepia;
    }
    if (lower == QStringLiteral("dark")) {
        return PdfColorMode::Dark;
    }
    if (lower == QStringLiteral("dark_sepia")) {
        return PdfColorMode::DarkSepia;
    }
    if (lower == QStringLiteral("duotone_light")) {
        return PdfColorMode::DuotoneLight;
    }
    if (lower == QStringLiteral("duotone_dark")) {
        return PdfColorMode::DuotoneDark;
    }
    return PdfColorMode::Normal;
}

QString pdf_zoom_mode_to_string(PdfZoomMode mode) {
    switch (mode) {
        case PdfZoomMode::FitWidth:
            return QStringLiteral("fit_width");
        case PdfZoomMode::Custom:
            return QStringLiteral("custom");
    }
    return QStringLiteral("fit_width");
}

PdfZoomMode pdf_zoom_mode_from_string(const QString& str) noexcept {
    const QString lower = str.trimmed().toLower();
    if (lower == QStringLiteral("custom")) {
        return PdfZoomMode::Custom;
    }
    return PdfZoomMode::FitWidth;
}

static QString encode_query_plus(const QString& raw) {
    const QString collapsed = raw.simplified();
    if (collapsed.isEmpty()) {
        return {};
    }
    const QStringList words = collapsed.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    QStringList encoded;
    encoded.reserve(words.size());
    for (const QString& w : words) {
        encoded.push_back(QString::fromUtf8(QUrl::toPercentEncoding(w)));
    }
    return encoded.join(QLatin1Char('+'));
}

QString expand_url_template(const QString& raw_template, const UrlTemplateVars& vars) {
    QString out = raw_template.trimmed();
    QString clean_isbn = vars.isbn.trimmed();
    clean_isbn.remove(QLatin1Char('-'));
    out.replace(QStringLiteral("{doi}"), QString::fromUtf8(QUrl::toPercentEncoding(vars.doi.trimmed(), "/:")));
    out.replace(QStringLiteral("{arxiv}"), QString::fromUtf8(QUrl::toPercentEncoding(vars.arxiv.trimmed(), "/.:")));
    out.replace(QStringLiteral("{isbn}"), QString::fromUtf8(QUrl::toPercentEncoding(clean_isbn)));
    out.replace(QStringLiteral("{title}"), encode_query_plus(vars.title));
    out.replace(QStringLiteral("{authors}"), encode_query_plus(vars.authors));
    out.replace(QStringLiteral("{year}"), QString::fromUtf8(QUrl::toPercentEncoding(vars.year.trimmed())));
    // Collapse consecutive `+` separators when optional fields (e.g. authors/year) are empty.
    while (out.contains(QStringLiteral("++"))) {
        out.replace(QStringLiteral("++"), QStringLiteral("+"));
    }
    out.replace(QStringLiteral("=+"), QStringLiteral("="));
    if (out.endsWith(QLatin1Char('+'))) {
        out.chop(1);
    }
    return out;
}

static QString normalize_resolver_url(const QString& raw, const char* fallback) {
    QString cleaned = raw.trimmed();
    if (cleaned.isEmpty()) {
        return QString::fromLatin1(fallback);
    }
    if (!cleaned.startsWith(QStringLiteral("http://"), Qt::CaseInsensitive) &&
        !cleaned.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive)) {
        cleaned.prepend(QStringLiteral("https://"));
    }
    if (!cleaned.contains(QLatin1Char('{')) && !cleaned.endsWith(QLatin1Char('/')) &&
        !cleaned.endsWith(QLatin1Char('=')) && !cleaned.endsWith(QLatin1Char('?'))) {
        cleaned.append(QLatin1Char('/'));
    }
    return cleaned;
}

QString normalize_doi_resolver(const QString& raw) {
    return normalize_resolver_url(raw, AppSettings::kDefaultDoiResolver);
}

QString resolve_doi_url(const QString& doi,
                        const QString& resolver,
                        const UrlTemplateVars& extra) {
    const QString trimmed = doi.trimmed();
    if (trimmed.isEmpty()) {
        return {};
    }
    if (trimmed.startsWith(QStringLiteral("http://"), Qt::CaseInsensitive) ||
        trimmed.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive)) {
        return trimmed;
    }
    const QString tmpl = normalize_doi_resolver(resolver);
    if (tmpl.contains(QLatin1Char('{'))) {
        UrlTemplateVars vars = extra;
        vars.doi = trimmed;
        return expand_url_template(tmpl, vars);
    }
    return tmpl + trimmed;
}

QString normalize_isbn_resolver(const QString& raw) {
    return normalize_resolver_url(raw, AppSettings::kDefaultIsbnResolver);
}

QString resolve_isbn_url(const QString& isbn,
                         const QString& resolver,
                         const UrlTemplateVars& extra) {
    QString clean = isbn.trimmed();
    clean.remove(QLatin1Char('-'));
    if (clean.isEmpty()) {
        return {};
    }
    const QString tmpl = normalize_isbn_resolver(resolver);
    if (tmpl.contains(QLatin1Char('{'))) {
        UrlTemplateVars vars = extra;
        vars.isbn = clean;
        return expand_url_template(tmpl, vars);
    }
    return tmpl + QString::fromUtf8(QUrl::toPercentEncoding(clean));
}

QString normalize_search_resolver(const QString& raw) {
    return normalize_resolver_url(raw, AppSettings::kDefaultSearchResolver);
}

QString resolve_search_url(const UrlTemplateVars& vars, const QString& resolver) {
    const QString tmpl = normalize_search_resolver(resolver);
    if (tmpl.contains(QLatin1Char('{'))) {
        return expand_url_template(tmpl, vars);
    }
    QStringList parts;
    if (!vars.title.trimmed().isEmpty()) parts << vars.title;
    if (!vars.authors.trimmed().isEmpty()) parts << vars.authors;
    if (!vars.year.trimmed().isEmpty()) parts << vars.year;
    return tmpl + encode_query_plus(parts.join(QLatin1Char(' ')));
}

AppSettings load_settings(const std::filesystem::path& path) {
    AppSettings settings;
    const QString qpath = QString::fromStdString(path.string());
    QFile file(qpath);
    if (!file.exists() || !file.open(QIODevice::ReadOnly)) {
        return settings;
    }

    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return settings;
    }

    const QJsonObject obj = doc.object();
    if (obj.contains(QStringLiteral("theme")) && obj.value(QStringLiteral("theme")).isString()) {
        settings.theme = theme_mode_from_string(obj.value(QStringLiteral("theme")).toString());
    }
    if (obj.contains(QStringLiteral("theme_id")) && obj.value(QStringLiteral("theme_id")).isString()) {
        settings.theme_id = obj.value(QStringLiteral("theme_id")).toString().trimmed();
    }
    if (obj.value(QStringLiteral("doi_resolver")).isString()) {
        settings.doi_resolver =
            normalize_doi_resolver(obj.value(QStringLiteral("doi_resolver")).toString());
    }
    if (obj.value(QStringLiteral("isbn_resolver")).isString()) {
        settings.isbn_resolver =
            normalize_isbn_resolver(obj.value(QStringLiteral("isbn_resolver")).toString());
    }
    if (obj.value(QStringLiteral("search_resolver")).isString()) {
        settings.search_resolver =
            normalize_search_resolver(obj.value(QStringLiteral("search_resolver")).toString());
    }
    if (obj.value(QStringLiteral("resolve_non_pdf_on_double_click")).isBool()) {
        settings.resolve_non_pdf_on_double_click =
            obj.value(QStringLiteral("resolve_non_pdf_on_double_click")).toBool();
    }
    if (obj.contains(QStringLiteral("pdf_open_mode")) &&
        obj.value(QStringLiteral("pdf_open_mode")).isString()) {
        settings.pdf_open_mode =
            pdf_open_mode_from_string(obj.value(QStringLiteral("pdf_open_mode")).toString());
    }
    if (obj.contains(QStringLiteral("pdf_color_mode")) &&
        obj.value(QStringLiteral("pdf_color_mode")).isString()) {
        settings.pdf_color_mode =
            pdf_color_mode_from_string(obj.value(QStringLiteral("pdf_color_mode")).toString());
    }
    if (obj.value(QStringLiteral("pdf_outline_visible")).isBool()) {
        settings.pdf_outline_visible = obj.value(QStringLiteral("pdf_outline_visible")).toBool();
    }
    if (obj.value(QStringLiteral("pdf_zoom_mode")).isString()) {
        const QString mode_str = obj.value(QStringLiteral("pdf_zoom_mode")).toString();
        settings.pdf_zoom_mode = pdf_zoom_mode_from_string(mode_str);
        if (mode_str.trimmed().compare(QStringLiteral("fit_content"), Qt::CaseInsensitive) == 0 &&
            !obj.value(QStringLiteral("pdf_content_centering")).isBool()) {
            settings.pdf_content_centering = true;
        }
    }
    if (obj.value(QStringLiteral("pdf_content_centering")).isBool()) {
        settings.pdf_content_centering = obj.value(QStringLiteral("pdf_content_centering")).toBool();
    }
    if (obj.value(QStringLiteral("pdf_auto_detect_columns")).isBool()) {
        settings.pdf_auto_detect_columns =
            obj.value(QStringLiteral("pdf_auto_detect_columns")).toBool();
    }
    if (obj.value(QStringLiteral("pdf_zoom_factor")).isDouble()) {
        settings.pdf_zoom_factor =
            std::clamp(obj.value(QStringLiteral("pdf_zoom_factor")).toDouble(1.0),
                       kMinPdfZoomFactor, kMaxPdfZoomFactor);
    }
    if (obj.contains(QStringLiteral("zoom_level")) &&
        obj.value(QStringLiteral("zoom_level")).isDouble()) {
        const int raw_zoom =
            obj.value(QStringLiteral("zoom_level")).toInt(AppSettings::kFactoryZoomLevel);
        settings.zoom_level =
            std::clamp(raw_zoom, AppSettings::kMinZoomLevel, AppSettings::kMaxZoomLevel);
    }

    if (obj.value(QStringLiteral("window")).isObject()) {
        const QJsonObject wobj = obj.value(QStringLiteral("window")).toObject();
        if (wobj.value(QStringLiteral("x")).isDouble()) {
            settings.window.x = wobj.value(QStringLiteral("x")).toInt();
        }
        if (wobj.value(QStringLiteral("y")).isDouble()) {
            settings.window.y = wobj.value(QStringLiteral("y")).toInt();
        }
        if (wobj.value(QStringLiteral("width")).isDouble() &&
            wobj.value(QStringLiteral("height")).isDouble()) {
            const int w = wobj.value(QStringLiteral("width")).toInt();
            const int h = wobj.value(QStringLiteral("height")).toInt();
            if (w >= kMinWindowWidth && h >= kMinWindowHeight) {
                settings.window.width = w;
                settings.window.height = h;
            }
        }
        if (wobj.value(QStringLiteral("maximized")).isBool()) {
            settings.window.maximized = wobj.value(QStringLiteral("maximized")).toBool();
        }
        if (wobj.value(QStringLiteral("fullscreen")).isBool()) {
            settings.window.fullscreen = wobj.value(QStringLiteral("fullscreen")).toBool();
        }
        if (wobj.value(QStringLiteral("screen")).isString()) {
            settings.window.screen_name = wobj.value(QStringLiteral("screen")).toString().trimmed();
        }
    }

    settings.column_widths = read_int_array(obj, "column_widths", kMaxSavedSizes);
    settings.main_splitter = read_int_array(obj, "main_splitter", kMaxSavedSizes);
    settings.right_splitter = read_int_array(obj, "right_splitter", kMaxSavedSizes);
    if (obj.value(QStringLiteral("library_dock_state")).isString()) {
        settings.library_dock_state =
            QByteArray::fromBase64(obj.value(QStringLiteral("library_dock_state")).toString().toLatin1());
    }
    if (obj.value(QStringLiteral("topic_map_dock_state")).isString()) {
        settings.topic_map_dock_state = QByteArray::fromBase64(
            obj.value(QStringLiteral("topic_map_dock_state")).toString().toLatin1());
    }

    if (obj.value(QStringLiteral("pdf_positions")).isObject()) {
        const QJsonObject pos_obj = obj.value(QStringLiteral("pdf_positions")).toObject();
        for (auto it = pos_obj.begin(); it != pos_obj.end(); ++it) {
            if (settings.pdf_positions.size() >= kMaxSavedPositions) {
                break;
            }
            if (it.key().isEmpty() || !it.value().isObject()) {
                continue;
            }
            const QJsonObject st_obj = it.value().toObject();
            PdfReadingState state;
            if (st_obj.value(QStringLiteral("page")).isDouble()) {
                state.page = std::max(1, st_obj.value(QStringLiteral("page")).toInt(1));
            }
            if (st_obj.value(QStringLiteral("zoom_mode")).isString()) {
                const QString mode_str = st_obj.value(QStringLiteral("zoom_mode")).toString();
                state.zoom_mode = pdf_zoom_mode_from_string(mode_str);
                if (mode_str.trimmed().compare(QStringLiteral("fit_content"), Qt::CaseInsensitive) == 0 &&
                    !st_obj.value(QStringLiteral("content_centering")).isBool()) {
                    state.content_centering = true;
                }
            }
            if (st_obj.value(QStringLiteral("content_centering")).isBool()) {
                state.content_centering = st_obj.value(QStringLiteral("content_centering")).toBool();
            }
            if (st_obj.value(QStringLiteral("column_mode")).isBool()) {
                state.column_mode = st_obj.value(QStringLiteral("column_mode")).toBool();
            }
            if (st_obj.value(QStringLiteral("zoom_factor")).isDouble()) {
                state.zoom_factor = std::clamp(
                    st_obj.value(QStringLiteral("zoom_factor")).toDouble(1.0),
                    kMinPdfZoomFactor, kMaxPdfZoomFactor);
            }
            if (st_obj.value(QStringLiteral("scroll_y_frac")).isDouble()) {
                const double y = st_obj.value(QStringLiteral("scroll_y_frac")).toDouble();
                if (std::isfinite(y)) {
                    state.scroll_y_frac = std::clamp(y, kMinPdfScrollYFrac, kMaxPdfScrollYFrac);
                }
            }
            if (st_obj.value(QStringLiteral("scroll_x_frac")).isDouble()) {
                const double x = st_obj.value(QStringLiteral("scroll_x_frac")).toDouble();
                if (std::isfinite(x)) {
                    state.scroll_x_frac = std::clamp(x, kMinPdfScrollXFrac, kMaxPdfScrollXFrac);
                }
            }
            settings.pdf_positions.emplace(it.key().toUtf8().toStdString(), state);
        }
    }

    if (obj.value(QStringLiteral("open_pdf_tabs")).isArray()) {
        const QJsonArray tabs_arr = obj.value(QStringLiteral("open_pdf_tabs")).toArray();
        for (const QJsonValue& val : tabs_arr) {
            if (settings.open_pdf_tabs.size() >= kMaxSavedTabs) {
                break;
            }
            if (!val.isObject()) {
                continue;
            }
            const QJsonObject tobj = val.toObject();
            const QString doc_id = tobj.value(QStringLiteral("doc_id")).toString();
            const QString file_path = tobj.value(QStringLiteral("file_path")).toString();
            if (doc_id.isEmpty() || file_path.isEmpty()) {
                continue;
            }
            SavedPdfTab tab;
            tab.doc_id = doc_id;
            tab.title = tobj.value(QStringLiteral("title")).toString();
            tab.file_path = file_path;
            settings.open_pdf_tabs.push_back(std::move(tab));
        }
    }

    if (obj.value(QStringLiteral("active_tab_index")).isDouble()) {
        settings.active_tab_index =
            std::max(0, obj.value(QStringLiteral("active_tab_index")).toInt(0));
    }

    if (obj.value(QStringLiteral("onboarding_completed")).isBool()) {
        settings.onboarding_completed =
            obj.value(QStringLiteral("onboarding_completed")).toBool();
    }

    return settings;
}

bool save_settings(const std::filesystem::path& path, const AppSettings& settings) {
    const QString qpath = QString::fromStdString(path.string());
    const QFileInfo info(qpath);
    if (!info.dir().exists() && !QDir().mkpath(info.absolutePath())) {
        return false;
    }

    QFile file(qpath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }

    QJsonObject obj;
    obj.insert(QStringLiteral("theme"), theme_mode_to_string(settings.theme));
    if (!settings.theme_id.isEmpty()) {
        obj.insert(QStringLiteral("theme_id"), settings.theme_id);
    }
    obj.insert(QStringLiteral("doi_resolver"), normalize_doi_resolver(settings.doi_resolver));
    obj.insert(QStringLiteral("isbn_resolver"), normalize_isbn_resolver(settings.isbn_resolver));
    obj.insert(QStringLiteral("search_resolver"),
               normalize_search_resolver(settings.search_resolver));
    obj.insert(QStringLiteral("resolve_non_pdf_on_double_click"),
               settings.resolve_non_pdf_on_double_click);
    obj.insert(QStringLiteral("pdf_open_mode"), pdf_open_mode_to_string(settings.pdf_open_mode));
    obj.insert(QStringLiteral("pdf_color_mode"), pdf_color_mode_to_string(settings.pdf_color_mode));
    obj.insert(QStringLiteral("pdf_outline_visible"), settings.pdf_outline_visible);
    obj.insert(QStringLiteral("pdf_zoom_mode"), pdf_zoom_mode_to_string(settings.pdf_zoom_mode));
    obj.insert(QStringLiteral("pdf_content_centering"), settings.pdf_content_centering);
    obj.insert(QStringLiteral("pdf_auto_detect_columns"), settings.pdf_auto_detect_columns);
    obj.insert(QStringLiteral("pdf_zoom_factor"),
               std::clamp(settings.pdf_zoom_factor, kMinPdfZoomFactor, kMaxPdfZoomFactor));
    obj.insert(QStringLiteral("zoom_level"),
               std::clamp(settings.zoom_level, AppSettings::kMinZoomLevel,
                          AppSettings::kMaxZoomLevel));

    if (settings.window.maximized || settings.window.fullscreen ||
        !settings.window.screen_name.isEmpty() || settings.window.x.has_value() ||
        settings.window.y.has_value() || settings.window.width.has_value() ||
        settings.window.height.has_value()) {
        QJsonObject wobj;
        if (settings.window.x) {
            wobj.insert(QStringLiteral("x"), *settings.window.x);
        }
        if (settings.window.y) {
            wobj.insert(QStringLiteral("y"), *settings.window.y);
        }
        if (settings.window.width && settings.window.height) {
            wobj.insert(QStringLiteral("width"), *settings.window.width);
            wobj.insert(QStringLiteral("height"), *settings.window.height);
        }
        if (!settings.window.screen_name.isEmpty()) {
            wobj.insert(QStringLiteral("screen"), settings.window.screen_name);
        }
        wobj.insert(QStringLiteral("maximized"), settings.window.maximized);
        if (settings.window.fullscreen) {
            wobj.insert(QStringLiteral("fullscreen"), true);
        }
        obj.insert(QStringLiteral("window"), wobj);
    }

    write_int_array(obj, "column_widths", settings.column_widths);
    write_int_array(obj, "main_splitter", settings.main_splitter);
    write_int_array(obj, "right_splitter", settings.right_splitter);
    if (!settings.library_dock_state.isEmpty()) {
        obj.insert(QStringLiteral("library_dock_state"),
                   QString::fromLatin1(settings.library_dock_state.toBase64()));
    }
    if (!settings.topic_map_dock_state.isEmpty()) {
        obj.insert(QStringLiteral("topic_map_dock_state"),
                   QString::fromLatin1(settings.topic_map_dock_state.toBase64()));
    }

    if (!settings.pdf_positions.empty()) {
        QJsonObject pos_obj;
        std::size_t count = 0;
        for (const auto& [doc_id, st] : settings.pdf_positions) {
            if (count >= kMaxSavedPositions) {
                break;
            }
            if (doc_id.empty()) {
                continue;
            }
            QJsonObject st_obj;
            st_obj.insert(QStringLiteral("page"), std::max(1, st.page));
            st_obj.insert(QStringLiteral("zoom_mode"), pdf_zoom_mode_to_string(st.zoom_mode));
            st_obj.insert(QStringLiteral("content_centering"), st.content_centering);
            st_obj.insert(QStringLiteral("column_mode"), st.column_mode);
            st_obj.insert(QStringLiteral("zoom_factor"),
                          std::clamp(st.zoom_factor, kMinPdfZoomFactor, kMaxPdfZoomFactor));
            if (st.scroll_y_frac && std::isfinite(*st.scroll_y_frac)) {
                st_obj.insert(QStringLiteral("scroll_y_frac"),
                              std::clamp(*st.scroll_y_frac, kMinPdfScrollYFrac,
                                         kMaxPdfScrollYFrac));
            }
            if (st.scroll_x_frac && std::isfinite(*st.scroll_x_frac)) {
                st_obj.insert(QStringLiteral("scroll_x_frac"),
                              std::clamp(*st.scroll_x_frac, kMinPdfScrollXFrac,
                                         kMaxPdfScrollXFrac));
            }
            pos_obj.insert(QString::fromUtf8(doc_id.data(), static_cast<int>(doc_id.size())),
                           st_obj);
            ++count;
        }
        if (!pos_obj.isEmpty()) {
            obj.insert(QStringLiteral("pdf_positions"), pos_obj);
        }
    }

    if (!settings.open_pdf_tabs.empty()) {
        QJsonArray tabs_arr;
        for (const SavedPdfTab& tab : settings.open_pdf_tabs) {
            if (static_cast<std::size_t>(tabs_arr.size()) >= kMaxSavedTabs) {
                break;
            }
            if (tab.doc_id.isEmpty() || tab.file_path.isEmpty()) {
                continue;
            }
            QJsonObject tobj;
            tobj.insert(QStringLiteral("doc_id"), tab.doc_id);
            tobj.insert(QStringLiteral("title"), tab.title);
            tobj.insert(QStringLiteral("file_path"), tab.file_path);
            tabs_arr.append(tobj);
        }
        if (!tabs_arr.isEmpty()) {
            obj.insert(QStringLiteral("open_pdf_tabs"), tabs_arr);
        }
    }

    if (settings.active_tab_index > 0) {
        obj.insert(QStringLiteral("active_tab_index"), settings.active_tab_index);
    }

    obj.insert(QStringLiteral("onboarding_completed"), settings.onboarding_completed);

    const QByteArray json = QJsonDocument(obj).toJson(QJsonDocument::Indented);
    return file.write(json) == json.size();
}

}  // namespace mouse
