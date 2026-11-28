#include "settings.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
#include <cstdlib>

namespace mouse {

namespace {

constexpr int kMinWindowWidth = 480;
constexpr int kMinWindowHeight = 320;
constexpr std::size_t kMaxSavedSizes = 16;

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
    if (const char* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
        return std::filesystem::path(home) / ".mouse" / "settings.json";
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
    if (obj.contains(QStringLiteral("pdf_open_mode")) &&
        obj.value(QStringLiteral("pdf_open_mode")).isString()) {
        settings.pdf_open_mode =
            pdf_open_mode_from_string(obj.value(QStringLiteral("pdf_open_mode")).toString());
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
    }

    settings.column_widths = read_int_array(obj, "column_widths", kMaxSavedSizes);
    settings.main_splitter = read_int_array(obj, "main_splitter", kMaxSavedSizes);
    settings.right_splitter = read_int_array(obj, "right_splitter", kMaxSavedSizes);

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
    obj.insert(QStringLiteral("pdf_open_mode"), pdf_open_mode_to_string(settings.pdf_open_mode));
    obj.insert(QStringLiteral("zoom_level"),
               std::clamp(settings.zoom_level, AppSettings::kMinZoomLevel,
                          AppSettings::kMaxZoomLevel));

    if (settings.window.maximized || settings.window.x.has_value() ||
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
        wobj.insert(QStringLiteral("maximized"), settings.window.maximized);
        obj.insert(QStringLiteral("window"), wobj);
    }

    write_int_array(obj, "column_widths", settings.column_widths);
    write_int_array(obj, "main_splitter", settings.main_splitter);
    write_int_array(obj, "right_splitter", settings.right_splitter);

    const QByteArray json = QJsonDocument(obj).toJson(QJsonDocument::Indented);
    return file.write(json) == json.size();
}

}  // namespace mouse
