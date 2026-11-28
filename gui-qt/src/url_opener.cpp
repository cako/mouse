#include "url_opener.hpp"

#include <QDesktopServices>
#include <QProcess>
#include <QStandardPaths>
#include <QUrl>

#include <utility>

namespace mouse {

QuietUrlOpener::QuietUrlOpener(QString xdg_open_path, QObject* parent)
    : QObject(parent), xdg_open_path_(std::move(xdg_open_path)) {}

QuietUrlOpener::~QuietUrlOpener() {
#ifdef Q_OS_LINUX
    QDesktopServices::unsetUrlHandler(QStringLiteral("http"));
    QDesktopServices::unsetUrlHandler(QStringLiteral("https"));
    QDesktopServices::unsetUrlHandler(QStringLiteral("file"));
#endif
}

void QuietUrlOpener::install(QObject* parent) {
#ifdef Q_OS_LINUX
    QString xdg_open = QStandardPaths::findExecutable(QStringLiteral("xdg-open"));
    if (xdg_open.isEmpty()) {
        return;
    }

    auto* opener = new QuietUrlOpener(std::move(xdg_open), parent);
    QDesktopServices::setUrlHandler(QStringLiteral("http"), opener, "open_url");
    QDesktopServices::setUrlHandler(QStringLiteral("https"), opener, "open_url");
    QDesktopServices::setUrlHandler(QStringLiteral("file"), opener, "open_url");
#else
    Q_UNUSED(parent);
#endif
}

void QuietUrlOpener::open_url(const QUrl& url) {
    if (!url.isValid() || url.isEmpty()) {
        return;
    }

    const QString target = url.isLocalFile() ? url.toLocalFile() : url.toString(QUrl::FullyEncoded);
    if (target.isEmpty()) {
        return;
    }

    QProcess process;
    process.setProgram(xdg_open_path_);
    process.setArguments({target});
    process.setStandardInputFile(QProcess::nullDevice());
    process.setStandardOutputFile(QProcess::nullDevice());
    process.setStandardErrorFile(QProcess::nullDevice());
    process.startDetached();
}

}  // namespace mouse
