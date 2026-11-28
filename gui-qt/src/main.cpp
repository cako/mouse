#include "database.hpp"
#include "main_window.hpp"

#include <QApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <filesystem>

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("Mouse"));
    QApplication::setApplicationVersion(QStringLiteral("0.1.0"));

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

    mouse::MainWindow window(std::move(db_path));
    window.resize(1280, 780);
    window.show();

    return app.exec();
}
