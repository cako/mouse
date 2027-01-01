#include "mouse_cli.hpp"

#include <QCoreApplication>
#include <QFileInfo>
#include <QStandardPaths>
#include <QStringList>

namespace mouse {

QString resolve_mouse_cli() {
    const QString in_path = QStandardPaths::findExecutable(QStringLiteral("mouse"));
    if (!in_path.isEmpty()) {
        return in_path;
    }
    const QString app_dir = QCoreApplication::applicationDirPath();
    const QStringList candidates = {
#ifdef Q_OS_WIN
        app_dir + QStringLiteral("/mouse.exe"),
        app_dir + QStringLiteral("/../target/release/mouse.exe"),
        app_dir + QStringLiteral("/../target/debug/mouse.exe"),
#else
        app_dir + QStringLiteral("/mouse"),
        app_dir + QStringLiteral("/../target/release/mouse"),
        app_dir + QStringLiteral("/../target/debug/mouse"),
        app_dir + QStringLiteral("/../../target/release/mouse"),
        app_dir + QStringLiteral("/../../target/debug/mouse"),
#endif
    };
    for (const QString& c : candidates) {
        const QFileInfo fi(c);
        if (fi.exists() && fi.isExecutable()) {
            return fi.canonicalFilePath();
        }
    }
    return QStringLiteral("mouse");
}

}  // namespace mouse
