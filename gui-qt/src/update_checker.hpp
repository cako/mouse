#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>
#include <array>
#include <optional>

class QNetworkAccessManager;

namespace mouse {

struct UpdateInfo {
    QString tag_name;
    QString version;
    QString html_url;
    QString installer_url;
    QString installer_name;
    QString linux_tarball_url;
    QString linux_tarball_name;
    QString checksums_url;
};

/// Checks GitHub Releases (`cako/mouse`) for newer versions, verifies SHA-256 checksums,
/// and (on Windows) downloads and launches the Inno Setup installer silently.
class UpdateChecker final : public QObject {
    Q_OBJECT

public:
    explicit UpdateChecker(QObject* parent = nullptr);

    /// Triggers an asynchronous check against GitHub Releases latest endpoint.
    void check_for_updates(bool manual = false);

    /// Downloads the Windows installer and `SHA256SUMS.txt`, verifies SHA-256,
    /// spawns the installer with silent upgrade flags, and emits `ready_to_restart()`.
    void download_and_install_windows(const UpdateInfo& info);

    /// Downloads the Linux tarball and `SHA256SUMS.txt`, verifies SHA-256, extracts,
    /// atomically replaces `~/.local/bin/{mouse-qt,mouse,mouse-mcp}`, relaunches `mouse-qt`,
    /// and emits `ready_to_restart()`.
    void download_and_install_linux(const UpdateInfo& info);

    // Pure helpers (unit-tested).
    [[nodiscard]] static std::optional<std::array<int, 3>> parse_semver(const QString& raw);
    [[nodiscard]] static bool is_newer_version(const QString& current, const QString& candidate);
    [[nodiscard]] static QString extract_sha256_for_asset(const QByteArray& sha256sums,
                                                          const QString& asset_name);
    [[nodiscard]] static bool verify_file_sha256(const QString& file_path,
                                                 const QString& expected_hex);
    [[nodiscard]] static QStringList windows_installer_args();

signals:
    void update_available(const mouse::UpdateInfo& info);
    void no_update_available(const QString& current_version);
    void check_failed(const QString& error);
    void install_status(const QString& message);
    void install_failed(const QString& error);
    void ready_to_restart();

private:
    QNetworkAccessManager* nam_ = nullptr;
    bool install_in_progress_ = false;
};

}  // namespace mouse
