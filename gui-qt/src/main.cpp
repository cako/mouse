#include "crash_logger.hpp"
#include "database.hpp"
#include "icons.hpp"
#include "main_window.hpp"
#include "settings.hpp"
#include "settings_dialog.hpp"
#include "theme.hpp"
#include "url_opener.hpp"

#include <QApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QGuiApplication>
#include <QIcon>
#include <QTimer>
#include <filesystem>

int main(int argc, char* argv[]) {
    // Set app metadata and desktop file name before QApplication so Qt's
    // QDesktopUnixServices registers the app ID with the host portal
    // immediately rather than deferring until after other portal D-Bus calls.
    QApplication::setApplicationName(QStringLiteral("Mouse"));
    QApplication::setApplicationVersion(QStringLiteral(MOUSE_VERSION));
    QGuiApplication::setDesktopFileName(QStringLiteral("mouse"));

    QApplication app(argc, argv);
    mouse::install_crash_logger();
    mouse::QuietUrlOpener::install(&app);

    mouse::init_theme_system(app);

    const std::filesystem::path settings_path = mouse::default_settings_path();
    const mouse::AppSettings settings = mouse::load_settings(settings_path);
    mouse::apply_mouse_theme(app, settings.theme, settings.theme_id);
    const QIcon win_icon = mouse::app_icon();
    app.setWindowIcon(win_icon);

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Bare-bones Mouse document browser (Qt 6)"));
    parser.addHelpOption();
    parser.addVersionOption();

    const QCommandLineOption db_option(
        QStringLiteral("db"), QStringLiteral("Path to mouse.db SQLite database."),
        QStringLiteral("path"));
    parser.addOption(db_option);
    parser.addPositionalArgument(
        QStringLiteral("files"),
        QStringLiteral("Optional PDF/DjVu file(s) to open directly without importing."),
        QStringLiteral("[files...]"));
    parser.process(app);

    std::filesystem::path db_path = parser.isSet(db_option)
                                        ? std::filesystem::path(parser.value(db_option).toStdString())
                                        : mouse::Database::default_db_path();

    mouse::MainWindow window(std::move(db_path), settings_path, settings);
    window.setWindowIcon(win_icon);
    window.apply_target_screen();
    if (settings.window.fullscreen) {
        window.showFullScreen();
    } else if (settings.window.maximized) {
        window.showMaximized();
    } else {
        window.show();
    }

    const QStringList file_args = parser.positionalArguments();
    if (!file_args.isEmpty()) {
        QTimer::singleShot(0, &window, [&window, file_args]() {
            for (int i = 0; i < file_args.size(); ++i) {
                window.open_standalone_file(file_args.at(i), /*switch_to_tab=*/(i == 0));
            }
        });
    }

    if (!settings.onboarding_completed &&
        !std::filesystem::exists(mouse::SettingsDialog::default_config_path())) {
        QTimer::singleShot(0, &window, &mouse::MainWindow::open_onboarding_dialog);
    }

    return app.exec();
}
