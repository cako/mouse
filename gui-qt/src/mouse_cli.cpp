#include "mouse_cli.hpp"

#include <QCoreApplication>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QStringList>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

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

void configure_hidden_console(QProcess* process) {
#ifdef Q_OS_WIN
    if (process == nullptr) {
        return;
    }
    process->setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args) {
        args->flags |= CREATE_NO_WINDOW;
    });
#else
    (void)process;
#endif
}

}  // namespace mouse
