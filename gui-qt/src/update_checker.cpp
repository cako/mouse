#include "update_checker.hpp"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QRegularExpression>
#include <QUrl>

namespace mouse {

namespace {

constexpr auto kLatestReleaseApiUrl = "https://api.github.com/repos/cako/mouse/releases/latest";

QNetworkRequest make_request(const QUrl& url) {
    QNetworkRequest req(url);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                     QNetworkRequest::NoLessSafeRedirectPolicy);
    const QString ver = QCoreApplication::applicationVersion().isEmpty()
                            ? QStringLiteral("0.1.0")
                            : QCoreApplication::applicationVersion();
    req.setRawHeader("User-Agent", QStringLiteral("Mouse/%1").arg(ver).toUtf8());
    req.setRawHeader("Accept", "application/vnd.github+json");
    return req;
}

}  // namespace

UpdateChecker::UpdateChecker(QObject* parent)
    : QObject(parent), nam_(new QNetworkAccessManager(this)) {}

std::optional<std::array<int, 3>> UpdateChecker::parse_semver(const QString& raw) {
    QString s = raw.trimmed();
    if (s.startsWith(QLatin1Char('v')) || s.startsWith(QLatin1Char('V'))) {
        s.remove(0, 1);
    }
    static const QRegularExpression re(QStringLiteral(R"(^(\d+)\.(\d+)(?:\.(\d+))?)"));
    const auto m = re.match(s);
    if (!m.hasMatch()) {
        return std::nullopt;
    }
    bool ok0 = false;
    bool ok1 = false;
    bool ok2 = true;
    const int major = m.captured(1).toInt(&ok0);
    const int minor = m.captured(2).toInt(&ok1);
    const int patch = m.captured(3).isEmpty() ? 0 : m.captured(3).toInt(&ok2);
    if (!ok0 || !ok1 || !ok2) {
        return std::nullopt;
    }
    return std::array<int, 3>{major, minor, patch};
}

bool UpdateChecker::is_newer_version(const QString& current, const QString& candidate) {
    const auto cur = parse_semver(current);
    const auto cand = parse_semver(candidate);
    if (!cur || !cand) {
        return false;
    }
    return *cand > *cur;
}

QString UpdateChecker::extract_sha256_for_asset(const QByteArray& sha256sums,
                                                const QString& asset_name) {
    const QList<QByteArray> lines = sha256sums.split('\n');
    for (const QByteArray& raw_line : lines) {
        const QString line = QString::fromUtf8(raw_line).trimmed();
        if (line.isEmpty()) {
            continue;
        }
        // Format: "<64-hex>  <filename>" or "<64-hex> *<filename>"
        static const QRegularExpression re(QStringLiteral(R"(^([0-9a-fA-F]{64})\s+\*?(.+)$)"));
        const auto m = re.match(line);
        if (m.hasMatch() && m.captured(2).trimmed() == asset_name) {
            return m.captured(1).toLower();
        }
    }
    return {};
}

bool UpdateChecker::verify_file_sha256(const QString& file_path, const QString& expected_hex) {
    if (expected_hex.size() != 64) {
        return false;
    }
    QFile f(file_path);
    if (!f.open(QIODevice::ReadOnly)) {
        return false;
    }
    QCryptographicHash hasher(QCryptographicHash::Sha256);
    if (!hasher.addData(&f)) {
        return false;
    }
    return QString::fromLatin1(hasher.result().toHex()).compare(expected_hex,
                                                                Qt::CaseInsensitive) == 0;
}

void UpdateChecker::check_for_updates(bool manual) {
    QNetworkReply* reply = nam_->get(make_request(QUrl(QString::fromLatin1(kLatestReleaseApiUrl))));
    connect(reply, &QNetworkReply::finished, this, [this, reply, manual]() {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            if (manual) {
                emit check_failed(reply->errorString());
            }
            return;
        }
        QJsonParseError err{};
        const QJsonDocument doc = QJsonDocument::fromJson(reply->readAll(), &err);
        if (err.error != QJsonParseError::NoError || !doc.isObject()) {
            if (manual) {
                emit check_failed(QStringLiteral("Invalid response from GitHub Releases."));
            }
            return;
        }
        const QJsonObject obj = doc.object();
        const QString tag = obj.value(QStringLiteral("tag_name")).toString();
        const QString current = QCoreApplication::applicationVersion().isEmpty()
                                    ? QStringLiteral("0.1.0")
                                    : QCoreApplication::applicationVersion();
        if (!is_newer_version(current, tag)) {
            if (manual) {
                emit no_update_available(current);
            }
            return;
        }

        UpdateInfo info;
        info.tag_name = tag;
        info.version = tag.startsWith(QLatin1Char('v')) ? tag.mid(1) : tag;
        info.html_url = obj.value(QStringLiteral("html_url")).toString();

        const QJsonArray assets = obj.value(QStringLiteral("assets")).toArray();
        for (const QJsonValue& v : assets) {
            const QJsonObject a = v.toObject();
            const QString name = a.value(QStringLiteral("name")).toString();
            const QString url = a.value(QStringLiteral("browser_download_url")).toString();
            if (name.endsWith(QLatin1String("-windows-x86_64-setup.exe"))) {
                info.installer_name = name;
                info.installer_url = url;
            } else if (name == QLatin1String("SHA256SUMS.txt")) {
                info.checksums_url = url;
            }
        }
        emit update_available(info);
    });
}

void UpdateChecker::download_and_install_windows(const UpdateInfo& info) {
    if (info.installer_url.isEmpty() || info.checksums_url.isEmpty() ||
        info.installer_name.isEmpty()) {
        emit install_failed(
            QStringLiteral("Release is missing the Windows installer or SHA256SUMS.txt."));
        return;
    }

    emit install_status(QStringLiteral("Downloading checksums for %1…").arg(info.tag_name));
    QNetworkReply* sum_reply = nam_->get(make_request(QUrl(info.checksums_url)));
    connect(sum_reply, &QNetworkReply::finished, this, [this, sum_reply, info]() {
        sum_reply->deleteLater();
        if (sum_reply->error() != QNetworkReply::NoError) {
            emit install_failed(
                QStringLiteral("Failed to download SHA256SUMS.txt: %1").arg(sum_reply->errorString()));
            return;
        }
        const QString expected_sha =
            extract_sha256_for_asset(sum_reply->readAll(), info.installer_name);
        if (expected_sha.isEmpty()) {
            emit install_failed(
                QStringLiteral("SHA256SUMS.txt did not contain an entry for %1.")
                    .arg(info.installer_name));
            return;
        }

        emit install_status(QStringLiteral("Downloading %1…").arg(info.installer_name));
        QNetworkReply* exe_reply = nam_->get(make_request(QUrl(info.installer_url)));
        connect(exe_reply, &QNetworkReply::finished, this,
                [this, exe_reply, info, expected_sha]() {
                    exe_reply->deleteLater();
                    if (exe_reply->error() != QNetworkReply::NoError) {
                        emit install_failed(QStringLiteral("Failed to download installer: %1")
                                                .arg(exe_reply->errorString()));
                        return;
                    }
                    const QString dest = QDir::temp().filePath(info.installer_name);
                    QFile f(dest);
                    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                        emit install_failed(
                            QStringLiteral("Could not write %1: %2").arg(dest, f.errorString()));
                        return;
                    }
                    f.write(exe_reply->readAll());
                    f.close();

                    if (!verify_file_sha256(dest, expected_sha)) {
                        QFile::remove(dest);
                        emit install_failed(
                            QStringLiteral("SHA-256 checksum mismatch for %1; update aborted.")
                                .arg(info.installer_name));
                        return;
                    }

                    const bool started = QProcess::startDetached(
                        dest, {QStringLiteral("/SILENT"), QStringLiteral("/CLOSEAPPLICATIONS"),
                               QStringLiteral("/RESTARTAPPLICATIONS")});
                    if (!started) {
                        emit install_failed(QStringLiteral("Could not launch installer: %1").arg(dest));
                        return;
                    }
                    emit ready_to_restart();
                });
    });
}

}  // namespace mouse
