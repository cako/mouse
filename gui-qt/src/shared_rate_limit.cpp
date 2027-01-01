#include "shared_rate_limit.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QPointer>
#include <QThread>
#include <QThreadPool>
#include <algorithm>
#include <utility>

#ifdef Q_OS_WIN
#include <io.h>
#include <windows.h>
#else
#include <sys/file.h>
#endif

namespace mouse {

namespace {

[[nodiscard]] QString lock_dir() {
    const QString dir = qEnvironmentVariable("MOUSE_RATE_LIMIT_DIR");
    return dir.isEmpty() ? QDir::homePath() + QStringLiteral("/.mouse/locks") : dir;
}

/// Blocks until this process holds the file, with the same kind of lock as Rust's `File::lock`.
/// Closing the file releases it.
[[nodiscard]] bool lock_exclusively(const QFile& file) {
#ifdef Q_OS_WIN
    OVERLAPPED whole_file{};
    return LockFileEx(reinterpret_cast<HANDLE>(_get_osfhandle(file.handle())),
                      LOCKFILE_EXCLUSIVE_LOCK, 0, MAXDWORD, MAXDWORD, &whole_file) != 0;
#else
    return ::flock(file.handle(), LOCK_EX) == 0;
#endif
}

[[nodiscard]] QThreadPool* waiting_pool() {
    static QPointer<QThreadPool> pool;
    if (pool.isNull()) {
        auto* app = QCoreApplication::instance();
        pool = new QThreadPool(app);
        pool->setMaxThreadCount(1);
        QObject::connect(app, &QCoreApplication::aboutToQuit, pool, [p = pool.data()]() {
            p->clear();
            p->waitForDone();
        });
    }
    return pool.data();
}

}  // namespace

void wait_for_shared_rate_limit(const QString& provider, std::chrono::milliseconds spacing) {
    const QDir dir(lock_dir());
    QFile file(dir.filePath(provider + QStringLiteral(".lock")));
    if (!dir.mkpath(QStringLiteral(".")) ||
        !file.open(QIODevice::ReadWrite | QIODevice::Unbuffered) || !lock_exclusively(file)) {
        return;
    }
    bool ok = false;
    const qint64 last_ms = file.readAll().trimmed().toLongLong(&ok);
    const qint64 since_ms = QDateTime::currentMSecsSinceEpoch() - last_ms;
    if (ok && since_ms >= 0 && since_ms < spacing.count()) {
        QThread::msleep(static_cast<unsigned long>(spacing.count() - since_ms));
    }
    file.resize(0);
    file.seek(0);
    file.write(QByteArray::number(QDateTime::currentMSecsSinceEpoch()));
}

void after_shared_rate_limit(const QString& provider, std::chrono::milliseconds spacing,
                             QObject* context, std::function<void()> then) {
    // The pointer is only looked at on the GUI thread, where `context` lives.
    waiting_pool()->start(
        [provider, spacing, guard = QPointer<QObject>(context), then = std::move(then)]() mutable {
            wait_for_shared_rate_limit(provider, spacing);
            QMetaObject::invokeMethod(
                QCoreApplication::instance(),
                [guard = std::move(guard), then = std::move(then)]() {
                    if (!guard.isNull()) {
                        then();
                    }
                },
                Qt::QueuedConnection);
        });
}

}  // namespace mouse
