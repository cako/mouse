#include "database.hpp"
#include "main_window.hpp"
#include "settings.hpp"
#include "theme.hpp"
#include "url_opener.hpp"

#include <QApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <filesystem>

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("Mouse"));
    QApplication::setApplicationVersion(QStringLiteral("0.1.0"));
    mouse::QuietUrlOpener::install(&app);

    mouse::init_theme_system(app);

    const std::filesystem::path settings_path = mouse::default_settings_path();
    const mouse::AppSettings settings = mouse::load_settings(settings_path);
    mouse::apply_mouse_theme(app, settings.theme);

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Bare-bones Mouse paper browser (Qt 6)"));
    parser.addHelpOption();
    parser.addVersionOption();

    const QCommandLineOption db_option(
        QStringLiteral("db"), QStringLiteral("Path to mouse.db SQLite database."),
        QStringLiteral("path"));
    parser.addOption(db_option);
    parser.process(app);

    std::filesystem::path db_path = parser.isSet(db_option)
                                        ? std::filesystem::path(parser.value(db_option).toStdString())
                                        : mouse::Database::default_db_path();

    mouse::MainWindow window(std::move(db_path), settings_path, settings);
    if (settings.window.maximized) {
        window.showMaximized();
    } else {
        window.show();
    }

    return app.exec();
}
