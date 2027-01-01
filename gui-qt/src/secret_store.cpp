#include "secret_store.hpp"
#include "settings.hpp"

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStringList>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <sstream>
#include <system_error>
#include <unordered_map>
#include <unordered_set>

#if defined(Q_OS_LINUX) && defined(MOUSE_HAS_QT_DBUS)
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusInterface>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QDBusReply>
#include <QDBusVariant>
#include <QList>
#include <QMap>
#include <QMetaType>
#elif defined(Q_OS_MACOS)
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#elif defined(Q_OS_WIN)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincred.h>
#include <string>
#endif

#if defined(Q_OS_LINUX) && defined(MOUSE_HAS_QT_DBUS)
namespace mouse {

struct SecretDbusRecord {
    QDBusObjectPath session;
    QByteArray parameters;
    QByteArray value;
    QString content_type;
};

QDBusArgument& operator<<(QDBusArgument& arg, const SecretDbusRecord& rec) {
    arg.beginStructure();
    arg << rec.session << rec.parameters << rec.value << rec.content_type;
    arg.endStructure();
    return arg;
}

const QDBusArgument& operator>>(const QDBusArgument& arg, SecretDbusRecord& rec) {
    arg.beginStructure();
    arg >> rec.session >> rec.parameters >> rec.value >> rec.content_type;
    arg.endStructure();
    return arg;
}

}  // namespace mouse

Q_DECLARE_METATYPE(mouse::SecretDbusRecord)
#endif

namespace mouse {

namespace {

[[nodiscard]] QString read_env_text(const std::filesystem::path& path) {
    std::error_code ec;
    if (!std::filesystem::exists(path, ec) || !std::filesystem::is_regular_file(path, ec)) {
        return {};
    }
    std::ifstream ifs(path);
    if (!ifs.is_open()) {
        return {};
    }
    std::ostringstream ss;
    ss << ifs.rdbuf();
    return QString::fromUtf8(ss.str());
}

[[nodiscard]] bool line_matches_env_key(const QString& raw_line, const QString& key_name) {
    QString s = raw_line.trimmed();
    if (s.isEmpty() || s.startsWith(QLatin1Char('#'))) {
        return false;
    }
    if (s.startsWith(QStringLiteral("export "))) {
        s = s.mid(7).trimmed();
    }
    const qsizetype eq = s.indexOf(QLatin1Char('='));
    if (eq <= 0) {
        return false;
    }
    return s.left(eq).trimmed() == key_name;
}

[[nodiscard]] QString format_dotenv_assignment(const QString& key_name, const QString& value) {
    const bool needs_quotes = value.contains(QLatin1Char(' ')) ||
                              value.contains(QLatin1Char('#')) ||
                              value.contains(QLatin1Char('\'')) ||
                              value.contains(QLatin1Char('"'));
    if (!needs_quotes) {
        return key_name + QLatin1Char('=') + value;
    }
    QString escaped = value;
    escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    escaped.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    return key_name + QStringLiteral("=\"") + escaped + QLatin1Char('"');
}

#if defined(Q_OS_LINUX) && defined(MOUSE_HAS_QT_DBUS)
constexpr const char* kSecretServiceName = "org.freedesktop.secrets";
constexpr const char* kSecretServicePath = "/org/freedesktop/secrets";
constexpr const char* kSecretServiceIface = "org.freedesktop.Secret.Service";
constexpr const char* kSecretCollectionIface = "org.freedesktop.Secret.Collection";
constexpr const char* kSecretItemIface = "org.freedesktop.Secret.Item";
constexpr const char* kSecretSessionIface = "org.freedesktop.Secret.Session";
constexpr const char* kDefaultAliasPath = "/org/freedesktop/secrets/aliases/default";

void ensure_secret_dbus_types_registered() {
    static std::once_flag flag;
    std::call_once(flag, []() {
        qDBusRegisterMetaType<SecretDbusRecord>();
        qDBusRegisterMetaType<QMap<QString, QString>>();
        qDBusRegisterMetaType<QList<QDBusObjectPath>>();
        qDBusRegisterMetaType<QMap<QDBusObjectPath, SecretDbusRecord>>();
    });
}

class DbusSecretSession {
public:
    explicit DbusSecretSession(const QDBusConnection& bus) : bus_(bus) {}

    DbusSecretSession(const DbusSecretSession&) = delete;
    DbusSecretSession& operator=(const DbusSecretSession&) = delete;

    ~DbusSecretSession() {
        if (!session_path_.path().isEmpty() && session_path_.path() != QStringLiteral("/")) {
            QDBusMessage msg = QDBusMessage::createMethodCall(
                QString::fromLatin1(kSecretServiceName), session_path_.path(),
                QString::fromLatin1(kSecretSessionIface), QStringLiteral("Close"));
            bus_.call(msg, QDBus::NoBlock);
        }
    }

    [[nodiscard]] std::expected<QDBusObjectPath, QString> open() {
        QDBusMessage call_msg = QDBusMessage::createMethodCall(
            QString::fromLatin1(kSecretServiceName), QString::fromLatin1(kSecretServicePath),
            QString::fromLatin1(kSecretServiceIface), QStringLiteral("OpenSession"));
        call_msg << QStringLiteral("plain") << QVariant::fromValue(QDBusVariant(QString()));

        const QDBusMessage reply = bus_.call(call_msg);
        if (reply.type() == QDBusMessage::ErrorMessage) {
            return std::unexpected(QStringLiteral("Keyring OpenSession failed: %1")
                                       .arg(reply.errorMessage()));
        }
        if (reply.arguments().size() < 2) {
            return std::unexpected(
                QStringLiteral("Keyring OpenSession returned unexpected response"));
        }
        session_path_ = reply.arguments().at(1).value<QDBusObjectPath>();
        if (session_path_.path().isEmpty() || session_path_.path() == QStringLiteral("/")) {
            return std::unexpected(QStringLiteral("Keyring OpenSession returned empty path"));
        }
        return session_path_;
    }

private:
    QDBusConnection bus_;
    QDBusObjectPath session_path_;
};

[[nodiscard]] QMap<QString, QString> make_item_attributes(const QString& service,
                                                          const QString& account) {
    QMap<QString, QString> attrs;
    attrs.insert(QStringLiteral("application"), QStringLiteral("mouse"));
    attrs.insert(QStringLiteral("service"), service);
    attrs.insert(QStringLiteral("username"), account);
    return attrs;
}

[[nodiscard]] std::expected<QDBusObjectPath, QString> resolve_default_collection(
    const QDBusConnection& bus) {
    QDBusMessage msg = QDBusMessage::createMethodCall(
        QString::fromLatin1(kSecretServiceName), QString::fromLatin1(kSecretServicePath),
        QString::fromLatin1(kSecretServiceIface), QStringLiteral("ReadAlias"));
    msg << QStringLiteral("default");
    const QDBusMessage reply = bus.call(msg);
    if (reply.type() != QDBusMessage::ErrorMessage && !reply.arguments().isEmpty()) {
        const QDBusObjectPath col = reply.arguments().at(0).value<QDBusObjectPath>();
        if (!col.path().isEmpty() && col.path() != QStringLiteral("/")) {
            return col;
        }
    }
    return QDBusObjectPath(QString::fromLatin1(kDefaultAliasPath));
}

[[nodiscard]] std::expected<QList<QDBusObjectPath>, QString> unlock_paths_if_needed(
    const QDBusConnection& bus,
    const QList<QDBusObjectPath>& locked) {
    if (locked.isEmpty()) {
        return QList<QDBusObjectPath>{};
    }
    QDBusMessage msg = QDBusMessage::createMethodCall(
        QString::fromLatin1(kSecretServiceName), QString::fromLatin1(kSecretServicePath),
        QString::fromLatin1(kSecretServiceIface), QStringLiteral("Unlock"));
    msg << QVariant::fromValue(locked);
    const QDBusMessage reply = bus.call(msg);
    if (reply.type() == QDBusMessage::ErrorMessage) {
        return std::unexpected(QStringLiteral("Keyring Unlock failed: %1")
                                   .arg(reply.errorMessage()));
    }
    if (reply.arguments().size() < 2) {
        return std::unexpected(QStringLiteral("Keyring Unlock returned unexpected response"));
    }
    const QList<QDBusObjectPath> unlocked =
        qdbus_cast<QList<QDBusObjectPath>>(reply.arguments().at(0));
    const QDBusObjectPath prompt = reply.arguments().at(1).value<QDBusObjectPath>();
    if (unlocked.isEmpty() && !prompt.path().isEmpty() && prompt.path() != QStringLiteral("/")) {
        return std::unexpected(QStringLiteral("OS keyring is locked"));
    }
    return unlocked;
}

[[nodiscard]] std::expected<std::pair<QList<QDBusObjectPath>, QList<QDBusObjectPath>>, QString>
search_keyring_items(const QDBusConnection& bus, const QString& service, const QString& account) {
    QDBusMessage msg = QDBusMessage::createMethodCall(
        QString::fromLatin1(kSecretServiceName), QString::fromLatin1(kSecretServicePath),
        QString::fromLatin1(kSecretServiceIface), QStringLiteral("SearchItems"));
    msg << QVariant::fromValue(make_item_attributes(service, account));
    const QDBusMessage reply = bus.call(msg);
    if (reply.type() == QDBusMessage::ErrorMessage) {
        return std::unexpected(
            QStringLiteral("Keyring SearchItems failed: %1").arg(reply.errorMessage()));
    }
    if (reply.arguments().size() < 2) {
        return std::unexpected(QStringLiteral("Keyring SearchItems returned unexpected response"));
    }
    QList<QDBusObjectPath> unlocked =
        qdbus_cast<QList<QDBusObjectPath>>(reply.arguments().at(0));
    QList<QDBusObjectPath> locked =
        qdbus_cast<QList<QDBusObjectPath>>(reply.arguments().at(1));
    return std::make_pair(std::move(unlocked), std::move(locked));
}
#endif

}  // namespace

QString SecretStore::backend_name() {
#if defined(Q_OS_LINUX) && defined(MOUSE_HAS_QT_DBUS)
    return is_keyring_available() ? QStringLiteral("OS Keyring (Secret Service)")
                                  : QStringLiteral("~/.mouse/.env (0600)");
#elif defined(Q_OS_MACOS)
    return QStringLiteral("OS Keyring (macOS Keychain)");
#elif defined(Q_OS_WIN)
    return QStringLiteral("OS Keyring (Windows Credential Manager)");
#else
    return QStringLiteral("~/.mouse/.env (0600)");
#endif
}

bool SecretStore::is_keyring_available() {
#if defined(Q_OS_LINUX) && defined(MOUSE_HAS_QT_DBUS)
    const QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected() || bus.interface() == nullptr) {
        return false;
    }
    if (bus.interface()->isServiceRegistered(QString::fromLatin1(kSecretServiceName))) {
        return true;
    }
    // Check activatable services so a lazy-activated daemon (e.g. KWallet) is detected.
    const QDBusReply<QStringList> activatable = bus.interface()->activatableServiceNames();
    return activatable.isValid() &&
           activatable.value().contains(QString::fromLatin1(kSecretServiceName));
#elif defined(Q_OS_MACOS) || defined(Q_OS_WIN)
    return true;
#else
    return false;
#endif
}

std::expected<std::optional<QString>, QString> SecretStore::get_keyring_secret(
    const QString& service,
    const QString& account) {
#if defined(Q_OS_LINUX) && defined(MOUSE_HAS_QT_DBUS)
    ensure_secret_dbus_types_registered();
    const QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) {
        return std::unexpected(QStringLiteral("Session D-Bus is not connected"));
    }
    auto search_res = search_keyring_items(bus, service, account);
    if (!search_res) {
        return std::unexpected(search_res.error());
    }
    QList<QDBusObjectPath> items = search_res->first;
    if (items.isEmpty() && !search_res->second.isEmpty()) {
        auto unlocked_res = unlock_paths_if_needed(bus, search_res->second);
        if (!unlocked_res) {
            return std::unexpected(unlocked_res.error());
        }
        items = *unlocked_res;
    }
    if (items.isEmpty()) {
        return std::optional<QString>{};
    }

    DbusSecretSession session(bus);
    auto sess_res = session.open();
    if (!sess_res) {
        return std::unexpected(sess_res.error());
    }

    QDBusMessage get_msg = QDBusMessage::createMethodCall(
        QString::fromLatin1(kSecretServiceName), QString::fromLatin1(kSecretServicePath),
        QString::fromLatin1(kSecretServiceIface), QStringLiteral("GetSecrets"));
    get_msg << QVariant::fromValue(QList<QDBusObjectPath>{items.front()})
            << QVariant::fromValue(*sess_res);
    const QDBusMessage reply = bus.call(get_msg);
    if (reply.type() == QDBusMessage::ErrorMessage) {
        return std::unexpected(
            QStringLiteral("Keyring GetSecrets failed: %1").arg(reply.errorMessage()));
    }
    if (reply.arguments().isEmpty()) {
        return std::optional<QString>{};
    }
    const QMap<QDBusObjectPath, SecretDbusRecord> secrets =
        qdbus_cast<QMap<QDBusObjectPath, SecretDbusRecord>>(reply.arguments().at(0));
    const auto it = secrets.constFind(items.front());
    if (it == secrets.constEnd()) {
        return std::optional<QString>{};
    }
    const QString val = QString::fromUtf8(it.value().value).trimmed();
    if (val.isEmpty()) {
        return std::optional<QString>{};
    }
    return val;
#elif defined(Q_OS_MACOS)
    struct CFDeleter {
        void operator()(CFTypeRef ref) const noexcept {
            if (ref != nullptr) {
                CFRelease(ref);
            }
        }
    };
    using CFScopedStr = std::unique_ptr<const __CFString, CFDeleter>;
    using CFScopedDict = std::unique_ptr<__CFDictionary, CFDeleter>;
    using CFScopedType = std::unique_ptr<const void, CFDeleter>;

    const QByteArray svc_utf8 = service.toUtf8();
    const QByteArray acc_utf8 = account.toUtf8();
    CFScopedStr svc_cf(CFStringCreateWithBytes(
        kCFAllocatorDefault, reinterpret_cast<const UInt8*>(svc_utf8.constData()), svc_utf8.size(),
        kCFStringEncodingUTF8, false));
    CFScopedStr acc_cf(CFStringCreateWithBytes(
        kCFAllocatorDefault, reinterpret_cast<const UInt8*>(acc_utf8.constData()), acc_utf8.size(),
        kCFStringEncodingUTF8, false));
    CFScopedDict query(CFDictionaryCreateMutable(
        kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks));
    if (!svc_cf || !acc_cf || !query) {
        return std::unexpected(QStringLiteral("macOS Keychain allocation error"));
    }

    CFDictionarySetValue(query.get(), kSecClass, kSecClassGenericPassword);
    CFDictionarySetValue(query.get(), kSecAttrService, svc_cf.get());
    CFDictionarySetValue(query.get(), kSecAttrAccount, acc_cf.get());
    CFDictionarySetValue(query.get(), kSecReturnData, kCFBooleanTrue);
    CFDictionarySetValue(query.get(), kSecMatchLimit, kSecMatchLimitOne);

    CFTypeRef result_raw = nullptr;
    const OSStatus status = SecItemCopyMatching(query.get(), &result_raw);
    CFScopedType result_ref(result_raw);

    if (status == errSecItemNotFound) {
        return std::optional<QString>{};
    }
    if (status != errSecSuccess || !result_ref ||
        CFGetTypeID(result_ref.get()) != CFDataGetTypeID()) {
        return std::unexpected(
            QStringLiteral("macOS Keychain read error: %1").arg(static_cast<int>(status)));
    }
    const auto data_ref = static_cast<CFDataRef>(result_ref.get());
    const QByteArray bytes(reinterpret_cast<const char*>(CFDataGetBytePtr(data_ref)),
                           static_cast<qsizetype>(CFDataGetLength(data_ref)));
    const QString out = QString::fromUtf8(bytes).trimmed();
    return out.isEmpty() ? std::optional<QString>{} : std::optional<QString>{out};
#elif defined(Q_OS_WIN)
    const std::wstring target = (service + QLatin1Char('/') + account).toStdWString();
    PCREDENTIALW cred_raw = nullptr;
    if (!CredReadW(target.c_str(), CRED_TYPE_GENERIC, 0, &cred_raw)) {
        const DWORD err = GetLastError();
        if (err == ERROR_NOT_FOUND) {
            return std::optional<QString>{};
        }
        return std::unexpected(
            QStringLiteral("Windows Credential Manager read error: %1").arg(err));
    }
    struct CredDeleter {
        void operator()(PCREDENTIALW p) const noexcept {
            if (p != nullptr) {
                CredFree(p);
            }
        }
    };
    std::unique_ptr<CREDENTIALW, CredDeleter> cred(cred_raw);
    QString out;
    if (cred && cred->CredentialBlob != nullptr && cred->CredentialBlobSize > 0) {
        out = QString::fromUtf8(reinterpret_cast<const char*>(cred->CredentialBlob),
                                static_cast<qsizetype>(cred->CredentialBlobSize))
                  .trimmed();
    }
    return out.isEmpty() ? std::optional<QString>{} : std::optional<QString>{out};
#else
    Q_UNUSED(service);
    Q_UNUSED(account);
    return std::optional<QString>{};
#endif
}

std::expected<void, QString> SecretStore::set_keyring_secret(const QString& service,
                                                             const QString& account,
                                                             const QString& label,
                                                             const QString& secret) {
    const QString clean = secret.trimmed();
    if (clean.isEmpty()) {
        return delete_keyring_secret(service, account);
    }

#if defined(Q_OS_LINUX) && defined(MOUSE_HAS_QT_DBUS)
    ensure_secret_dbus_types_registered();
    const QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) {
        return std::unexpected(QStringLiteral("Session D-Bus is not connected"));
    }

    DbusSecretSession session(bus);
    auto sess_res = session.open();
    if (!sess_res) {
        return std::unexpected(sess_res.error());
    }

    auto col_res = resolve_default_collection(bus);
    if (!col_res) {
        return std::unexpected(col_res.error());
    }
    QDBusObjectPath col_path = *col_res;
    auto unlocked_col = unlock_paths_if_needed(bus, {col_path});
    if (!unlocked_col) {
        return std::unexpected(unlocked_col.error());
    }
    if (!unlocked_col->isEmpty()) {
        col_path = unlocked_col->front();
    }

    QVariantMap props;
    props.insert(QStringLiteral("org.freedesktop.Secret.Item.Label"), label);
    props.insert(QStringLiteral("org.freedesktop.Secret.Item.Attributes"),
                 QVariant::fromValue(make_item_attributes(service, account)));

    SecretDbusRecord record;
    record.session = *sess_res;
    record.parameters = QByteArray{};
    record.value = clean.toUtf8();
    record.content_type = QStringLiteral("text/plain; charset=utf8");

    QDBusMessage create_msg = QDBusMessage::createMethodCall(
        QString::fromLatin1(kSecretServiceName), col_path.path(),
        QString::fromLatin1(kSecretCollectionIface), QStringLiteral("CreateItem"));
    create_msg << props << QVariant::fromValue(record) << true;
    const QDBusMessage reply = bus.call(create_msg);
    if (reply.type() == QDBusMessage::ErrorMessage) {
        return std::unexpected(
            QStringLiteral("Keyring CreateItem failed: %1").arg(reply.errorMessage()));
    }
    return {};
#elif defined(Q_OS_MACOS)
    struct CFDeleter {
        void operator()(CFTypeRef ref) const noexcept {
            if (ref != nullptr) {
                CFRelease(ref);
            }
        }
    };
    using CFScopedStr = std::unique_ptr<const __CFString, CFDeleter>;
    using CFScopedData = std::unique_ptr<const __CFData, CFDeleter>;
    using CFScopedDict = std::unique_ptr<__CFDictionary, CFDeleter>;

    const QByteArray svc_utf8 = service.toUtf8();
    const QByteArray acc_utf8 = account.toUtf8();
    const QByteArray val_utf8 = clean.toUtf8();
    const QByteArray lbl_utf8 = label.toUtf8();
    CFScopedStr svc_cf(CFStringCreateWithBytes(
        kCFAllocatorDefault, reinterpret_cast<const UInt8*>(svc_utf8.constData()), svc_utf8.size(),
        kCFStringEncodingUTF8, false));
    CFScopedStr acc_cf(CFStringCreateWithBytes(
        kCFAllocatorDefault, reinterpret_cast<const UInt8*>(acc_utf8.constData()), acc_utf8.size(),
        kCFStringEncodingUTF8, false));
    CFScopedStr lbl_cf(CFStringCreateWithBytes(
        kCFAllocatorDefault, reinterpret_cast<const UInt8*>(lbl_utf8.constData()), lbl_utf8.size(),
        kCFStringEncodingUTF8, false));
    CFScopedData val_cf(CFDataCreate(
        kCFAllocatorDefault, reinterpret_cast<const UInt8*>(val_utf8.constData()), val_utf8.size()));
    CFScopedDict attrs(CFDictionaryCreateMutable(
        kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks));
    if (!svc_cf || !acc_cf || !lbl_cf || !val_cf || !attrs) {
        return std::unexpected(QStringLiteral("macOS Keychain allocation error"));
    }

    CFDictionarySetValue(attrs.get(), kSecClass, kSecClassGenericPassword);
    CFDictionarySetValue(attrs.get(), kSecAttrService, svc_cf.get());
    CFDictionarySetValue(attrs.get(), kSecAttrAccount, acc_cf.get());
    CFDictionarySetValue(attrs.get(), kSecAttrLabel, lbl_cf.get());
    CFDictionarySetValue(attrs.get(), kSecValueData, val_cf.get());

    OSStatus status = SecItemAdd(attrs.get(), nullptr);
    if (status == errSecDuplicateItem) {
        CFScopedDict query(CFDictionaryCreateMutable(
            kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks,
            &kCFTypeDictionaryValueCallBacks));
        CFScopedDict update(CFDictionaryCreateMutable(
            kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks,
            &kCFTypeDictionaryValueCallBacks));
        if (!query || !update) {
            return std::unexpected(QStringLiteral("macOS Keychain allocation error"));
        }
        CFDictionarySetValue(query.get(), kSecClass, kSecClassGenericPassword);
        CFDictionarySetValue(query.get(), kSecAttrService, svc_cf.get());
        CFDictionarySetValue(query.get(), kSecAttrAccount, acc_cf.get());
        CFDictionarySetValue(update.get(), kSecValueData, val_cf.get());
        CFDictionarySetValue(update.get(), kSecAttrLabel, lbl_cf.get());
        status = SecItemUpdate(query.get(), update.get());
    }

    if (status != errSecSuccess) {
        return std::unexpected(
            QStringLiteral("macOS Keychain write error: %1").arg(static_cast<int>(status)));
    }
    return {};
#elif defined(Q_OS_WIN)
    std::wstring target = (service + QLatin1Char('/') + account).toStdWString();
    std::wstring user = account.toStdWString();
    std::wstring comment = label.toStdWString();
    const QByteArray val_utf8 = clean.toUtf8();

    CREDENTIALW cred{};
    cred.Type = CRED_TYPE_GENERIC;
    cred.TargetName = target.data();
    cred.Comment = comment.data();
    cred.CredentialBlobSize = static_cast<DWORD>(val_utf8.size());
    cred.CredentialBlob = reinterpret_cast<LPBYTE>(const_cast<char*>(val_utf8.constData()));
    cred.Persist = CRED_PERSIST_LOCAL_MACHINE;
    cred.UserName = user.data();

    if (!CredWriteW(&cred, 0)) {
        return std::unexpected(
            QStringLiteral("Windows Credential Manager write error: %1").arg(GetLastError()));
    }
    return {};
#else
    Q_UNUSED(label);
    return std::unexpected(QStringLiteral("Native OS keyring is not available on this platform"));
#endif
}

std::expected<void, QString> SecretStore::delete_keyring_secret(const QString& service,
                                                                const QString& account) {
#if defined(Q_OS_LINUX) && defined(MOUSE_HAS_QT_DBUS)
    ensure_secret_dbus_types_registered();
    const QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) {
        return {};
    }
    auto search_res = search_keyring_items(bus, service, account);
    if (!search_res) {
        return std::unexpected(search_res.error());
    }
    QList<QDBusObjectPath> to_delete = search_res->first;
    if (!search_res->second.isEmpty()) {
        if (auto unlocked = unlock_paths_if_needed(bus, search_res->second)) {
            to_delete.append(*unlocked);
        }
    }
    for (const QDBusObjectPath& path : to_delete) {
        QDBusMessage del_msg = QDBusMessage::createMethodCall(
            QString::fromLatin1(kSecretServiceName), path.path(),
            QString::fromLatin1(kSecretItemIface), QStringLiteral("Delete"));
        const QDBusMessage reply = bus.call(del_msg);
        if (reply.type() == QDBusMessage::ErrorMessage) {
            return std::unexpected(
                QStringLiteral("Keyring Delete failed: %1").arg(reply.errorMessage()));
        }
    }
    return {};
#elif defined(Q_OS_MACOS)
    struct CFDeleter {
        void operator()(CFTypeRef ref) const noexcept {
            if (ref != nullptr) {
                CFRelease(ref);
            }
        }
    };
    using CFScopedStr = std::unique_ptr<const __CFString, CFDeleter>;
    using CFScopedDict = std::unique_ptr<__CFDictionary, CFDeleter>;

    const QByteArray svc_utf8 = service.toUtf8();
    const QByteArray acc_utf8 = account.toUtf8();
    CFScopedStr svc_cf(CFStringCreateWithBytes(
        kCFAllocatorDefault, reinterpret_cast<const UInt8*>(svc_utf8.constData()), svc_utf8.size(),
        kCFStringEncodingUTF8, false));
    CFScopedStr acc_cf(CFStringCreateWithBytes(
        kCFAllocatorDefault, reinterpret_cast<const UInt8*>(acc_utf8.constData()), acc_utf8.size(),
        kCFStringEncodingUTF8, false));
    CFScopedDict query(CFDictionaryCreateMutable(
        kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks));
    if (!svc_cf || !acc_cf || !query) {
        return std::unexpected(QStringLiteral("macOS Keychain allocation error"));
    }

    CFDictionarySetValue(query.get(), kSecClass, kSecClassGenericPassword);
    CFDictionarySetValue(query.get(), kSecAttrService, svc_cf.get());
    CFDictionarySetValue(query.get(), kSecAttrAccount, acc_cf.get());
    const OSStatus status = SecItemDelete(query.get());
    if (status != errSecSuccess && status != errSecItemNotFound) {
        return std::unexpected(
            QStringLiteral("macOS Keychain delete error: %1").arg(static_cast<int>(status)));
    }
    return {};
#elif defined(Q_OS_WIN)
    const std::wstring target = (service + QLatin1Char('/') + account).toStdWString();
    if (!CredDeleteW(target.c_str(), CRED_TYPE_GENERIC, 0)) {
        const DWORD err = GetLastError();
        if (err != ERROR_NOT_FOUND) {
            return std::unexpected(
                QStringLiteral("Windows Credential Manager delete error: %1").arg(err));
        }
    }
    return {};
#else
    Q_UNUSED(service);
    Q_UNUSED(account);
    return {};
#endif
}

std::filesystem::path SecretStore::default_dotenv_path() {
    return std::filesystem::path(QDir::homePath().toStdString()) / ".mouse" / ".env";
}

std::optional<QString> SecretStore::parse_env_file_for_named_key(
    const QString& content,
    const QStringList& preferred_names) {
    if (preferred_names.isEmpty()) {
        return std::nullopt;
    }
    std::vector<std::optional<QString>> matches(static_cast<std::size_t>(preferred_names.size()));
    const QStringList lines = content.split(QLatin1Char('\n'));
    for (const QString& raw_line : lines) {
        QString line = raw_line.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) {
            continue;
        }
        if (line.startsWith(QStringLiteral("export "))) {
            line = line.mid(7).trimmed();
        }
        const qsizetype eq = line.indexOf(QLatin1Char('='));
        if (eq <= 0) {
            continue;
        }
        const QString name = line.left(eq).trimmed();
        QString value = line.mid(eq + 1).trimmed();

        if (value.startsWith(QLatin1Char('"')) || value.startsWith(QLatin1Char('\''))) {
            const QChar quote = value.at(0);
            const qsizetype close_pos = value.indexOf(quote, 1);
            if (close_pos > 0) {
                const QString tail = value.mid(close_pos + 1).trimmed();
                if (tail.isEmpty() || tail.startsWith(QLatin1Char('#'))) {
                    value = value.mid(1, close_pos - 1);
                }
            }
        } else {
            if (const qsizetype hash_pos = value.indexOf(QStringLiteral(" #")); hash_pos >= 0) {
                value = value.left(hash_pos).trimmed();
            }
        }

        value = value.trimmed();
        if (value.isEmpty()) {
            continue;
        }

        for (qsizetype idx = 0; idx < preferred_names.size(); ++idx) {
            if (name == preferred_names.at(idx)) {
                if (idx == 0) {
                    return value;
                }
                auto& slot = matches[static_cast<std::size_t>(idx)];
                if (!slot.has_value()) {
                    slot = value;
                }
                break;
            }
        }
    }
    for (const auto& m : matches) {
        if (m.has_value()) {
            return m;
        }
    }
    return std::nullopt;
}

std::optional<QString> SecretStore::parse_env_file_for_key(const QString& content) {
    return parse_env_file_for_named_key(
        content, {QStringLiteral("GEMINI_API_KEY"), QStringLiteral("GOOGLE_API_KEY")});
}

std::expected<void, QString> SecretStore::upsert_dotenv_key(
    const std::filesystem::path& env_path,
    const QString& key_name,
    const std::optional<QString>& value) {
    const QString clean_key = key_name.trimmed();
    if (clean_key.isEmpty()) {
        return std::unexpected(QStringLiteral("Environment variable key name cannot be empty"));
    }

    const QString clean_val = value.has_value() ? value->trimmed() : QString{};
    const bool deleting = clean_val.isEmpty();

    std::error_code ec;
    const bool exists = std::filesystem::exists(env_path, ec);
    if (!exists && deleting) {
        return {};
    }

    QStringList kept_lines;
    bool replaced = false;
    if (exists) {
        const QString existing = read_env_text(env_path);
        const QStringList existing_lines = existing.split(QLatin1Char('\n'));
        for (qsizetype i = 0; i < existing_lines.size(); ++i) {
            QString line = existing_lines[i];
            if (line.endsWith(QLatin1Char('\r'))) {
                line.chop(1);
            }
            if (i + 1 == existing_lines.size() && line.isEmpty()) {
                continue;
            }
            if (line_matches_env_key(line, clean_key)) {
                if (!deleting && !replaced) {
                    kept_lines.append(format_dotenv_assignment(clean_key, clean_val));
                    replaced = true;
                }
                continue;
            }
            kept_lines.append(line);
        }
    }

    if (!deleting && !replaced) {
        kept_lines.append(format_dotenv_assignment(clean_key, clean_val));
    }

    if (deleting && kept_lines.isEmpty() && exists) {
        std::filesystem::remove(env_path, ec);
        if (ec) {
            return std::unexpected(QStringLiteral("Failed to remove empty .env file: %1")
                                       .arg(QString::fromStdString(ec.message())));
        }
        return {};
    }

    if (env_path.has_parent_path()) {
        std::filesystem::create_directories(env_path.parent_path(), ec);
        if (ec) {
            return std::unexpected(QStringLiteral("Failed to create directory %1: %2")
                                       .arg(QString::fromStdString(env_path.parent_path().string()),
                                            QString::fromStdString(ec.message())));
        }
    }

    const QString out_path = QString::fromStdString(env_path.string());
    QSaveFile file(out_path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        return std::unexpected(
            QStringLiteral("Failed to open %1 for writing: %2").arg(out_path, file.errorString()));
    }
    const QByteArray payload = (kept_lines.join(QLatin1Char('\n')) + QLatin1Char('\n')).toUtf8();
    if (file.write(payload) != payload.size()) {
        file.cancelWriting();
        return std::unexpected(QStringLiteral("Failed writing %1").arg(out_path));
    }
    if (!file.commit()) {
        return std::unexpected(
            QStringLiteral("Failed saving %1: %2").arg(out_path, file.errorString()));
    }

    QFile::setPermissions(out_path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    return {};
}

QString SecretStore::mask_secret(const QString& secret) {
    const QString s = secret.trimmed();
    if (s.isEmpty()) {
        return {};
    }
    if (s.size() < 10) {
        return QStringLiteral("••••");
    }
    return s.left(4) + QStringLiteral("••••") + s.right(4);
}

namespace {

struct ServiceSpec {
    ApiService service;
    const char* account;
    const char* keyring_label;
    const char* display_name;
    QStringList single_env_names;
    QStringList list_env_names;
    QString primary_dotenv_key;
    QString list_dotenv_key;
    QStringList cleanup_dotenv_keys;
};

[[nodiscard]] ServiceSpec service_spec_for(ApiService service) {
    switch (service) {
        case ApiService::Gemini:
            return ServiceSpec{
                ApiService::Gemini,
                SecretStore::kGeminiAccount,
                SecretStore::kGeminiLabel,
                "Gemini",
                {QStringLiteral("GEMINI_API_KEY"), QStringLiteral("GOOGLE_API_KEY")},
                {QStringLiteral("GEMINI_API_KEYS"), QStringLiteral("GOOGLE_API_KEYS")},
                QStringLiteral("GEMINI_API_KEY"),
                QStringLiteral("GEMINI_API_KEYS"),
                {QStringLiteral("GEMINI_API_KEY"), QStringLiteral("GEMINI_API_KEYS")},
            };
        case ApiService::OpenRouter:
            return ServiceSpec{
                ApiService::OpenRouter,
                SecretStore::kOpenRouterAccount,
                SecretStore::kOpenRouterLabel,
                "OpenRouter",
                {QStringLiteral("OPENROUTER_API_KEY")},
                {QStringLiteral("OPENROUTER_API_KEYS")},
                QStringLiteral("OPENROUTER_API_KEY"),
                QStringLiteral("OPENROUTER_API_KEYS"),
                {QStringLiteral("OPENROUTER_API_KEY"), QStringLiteral("OPENROUTER_API_KEYS")},
            };
        case ApiService::OpenAlex:
            return ServiceSpec{
                ApiService::OpenAlex,
                SecretStore::kOpenAlexAccount,
                SecretStore::kOpenAlexLabel,
                "OpenAlex",
                {QStringLiteral("OPENALEX_API_KEY")},
                {QStringLiteral("OPENALEX_API_KEYS")},
                QStringLiteral("OPENALEX_API_KEY"),
                QStringLiteral("OPENALEX_API_KEYS"),
                {QStringLiteral("OPENALEX_API_KEY"), QStringLiteral("OPENALEX_API_KEYS")},
            };
        case ApiService::SemanticScholar:
            return ServiceSpec{
                ApiService::SemanticScholar,
                SecretStore::kSemanticScholarAccount,
                SecretStore::kSemanticScholarLabel,
                "Semantic Scholar",
                {QStringLiteral("SEMANTIC_SCHOLAR_API_KEY"), QStringLiteral("S2_API_KEY")},
                {QStringLiteral("SEMANTIC_SCHOLAR_API_KEYS"), QStringLiteral("S2_API_KEYS")},
                QStringLiteral("SEMANTIC_SCHOLAR_API_KEY"),
                QStringLiteral("SEMANTIC_SCHOLAR_API_KEYS"),
                {QStringLiteral("SEMANTIC_SCHOLAR_API_KEY"),
                 QStringLiteral("SEMANTIC_SCHOLAR_API_KEYS"), QStringLiteral("S2_API_KEY"),
                 QStringLiteral("S2_API_KEYS")},
            };
        case ApiService::MathpixAppId:
            return ServiceSpec{
                ApiService::MathpixAppId,
                SecretStore::kMathpixAppIdAccount,
                SecretStore::kMathpixAppIdLabel,
                "Mathpix App ID",
                {QStringLiteral("MATHPIX_APP_ID")},
                {},
                QStringLiteral("MATHPIX_APP_ID"),
                QString(),
                {QStringLiteral("MATHPIX_APP_ID")},
            };
        case ApiService::MathpixAppKey:
            return ServiceSpec{
                ApiService::MathpixAppKey,
                SecretStore::kMathpixAppKeyAccount,
                SecretStore::kMathpixAppKeyLabel,
                "Mathpix App Key",
                {QStringLiteral("MATHPIX_APP_KEY")},
                {},
                QStringLiteral("MATHPIX_APP_KEY"),
                QString(),
                {QStringLiteral("MATHPIX_APP_KEY")},
            };
    }
    return service_spec_for(ApiService::Gemini);
}

[[nodiscard]] QStringList split_env_list_values(const QString& raw) {
    QStringList out;
    QString normalized = raw;
    normalized.replace(QLatin1Char(';'), QLatin1Char(','));
    for (const QString& part : normalized.split(QLatin1Char(','))) {
        const QString clean = part.trimmed();
        if (!clean.isEmpty()) {
            out.append(clean);
        }
    }
    return out;
}

[[nodiscard]] std::vector<std::filesystem::path> build_dotenv_candidates(
    const std::vector<std::filesystem::path>& extra_env_files) {
    std::vector<std::filesystem::path> candidates = extra_env_files;
    candidates.emplace_back(".env");
    candidates.emplace_back("../.env");
    candidates.emplace_back("../../.env");
    if (QCoreApplication::instance() != nullptr) {
        const std::filesystem::path app_dir(
            QCoreApplication::applicationDirPath().toStdString());
        candidates.push_back(app_dir / ".env");
        candidates.push_back(app_dir.parent_path() / ".env");
        candidates.push_back(app_dir.parent_path().parent_path() / ".env");
    }
    candidates.push_back(SecretStore::default_dotenv_path());
    return candidates;
}

struct CooldownKey {
    int service_int = 0;
    std::string key_utf8;

    bool operator==(const CooldownKey& o) const noexcept {
        return service_int == o.service_int && key_utf8 == o.key_utf8;
    }
};

struct CooldownHash {
    std::size_t operator()(const CooldownKey& k) const noexcept {
        const std::size_t h1 = std::hash<int>{}(k.service_int);
        const std::size_t h2 = std::hash<std::string>{}(k.key_utf8);
        return h1 ^ (h2 + 0x9e3779b97f4a7c15ULL + (h1 << 6) + (h1 >> 2));
    }
};

std::mutex g_cooldown_mutex;
std::unordered_map<CooldownKey, std::chrono::steady_clock::time_point, CooldownHash> g_cooldowns;

void prune_expired_cooldowns_locked(std::chrono::steady_clock::time_point now) {
    std::erase_if(g_cooldowns, [now](const auto& kv) { return kv.second <= now; });
}

}  // namespace

QString SecretStore::service_display_name(ApiService service) {
    return QString::fromUtf8(service_spec_for(service).display_name);
}

std::vector<StoredApiKey> SecretStore::parse_keyring_pool(const QString& raw,
                                                          int* out_active_index) {
    if (out_active_index != nullptr) {
        *out_active_index = 0;
    }
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) {
        return {};
    }

    if (trimmed.startsWith(QLatin1Char('{'))) {
        QJsonParseError err{};
        const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
        if (err.error == QJsonParseError::NoError && doc.isObject()) {
            const QJsonObject obj = doc.object();
            if (obj.value(QStringLiteral("keys")).isArray()) {
                const QJsonArray arr = obj.value(QStringLiteral("keys")).toArray();
                const int raw_active = obj.value(QStringLiteral("active")).toInt(0);
                std::vector<StoredApiKey> out;
                std::unordered_set<std::string> seen;
                int resolved_active = 0;

                for (qsizetype i = 0; i < arr.size(); ++i) {
                    if (!arr.at(i).isObject()) {
                        continue;
                    }
                    const QJsonObject item = arr.at(i).toObject();
                    const QString val = item.value(QStringLiteral("key")).toString().trimmed();
                    if (val.isEmpty()) {
                        continue;
                    }
                    const std::string utf8 = val.toUtf8().toStdString();
                    if (!seen.insert(utf8).second) {
                        continue;
                    }
                    QString lbl = item.value(QStringLiteral("label")).toString().trimmed();
                    if (lbl.isEmpty()) {
                        lbl = out.empty() ? QStringLiteral("Default")
                                          : QStringLiteral("Key %1").arg(out.size() + 1);
                    }
                    if (static_cast<int>(i) == raw_active) {
                        resolved_active = static_cast<int>(out.size());
                    }
                    out.push_back(StoredApiKey{lbl, val});
                }

                if (out_active_index != nullptr) {
                    *out_active_index = out.empty() ? 0
                                                    : std::clamp(resolved_active, 0,
                                                                 static_cast<int>(out.size() - 1));
                }
                return out;
            }
        }
    }

    return {StoredApiKey{QStringLiteral("Default"), trimmed}};
}

QString SecretStore::serialize_keyring_pool(const std::vector<StoredApiKey>& keys,
                                            int active_index) {
    std::vector<StoredApiKey> clean;
    std::unordered_set<std::string> seen;
    int resolved_active = 0;

    for (std::size_t i = 0; i < keys.size(); ++i) {
        const QString val = keys[i].value.trimmed();
        if (val.isEmpty()) {
            continue;
        }
        const std::string utf8 = val.toUtf8().toStdString();
        if (!seen.insert(utf8).second) {
            continue;
        }
        QString lbl = keys[i].label.trimmed();
        if (static_cast<int>(i) == active_index) {
            resolved_active = static_cast<int>(clean.size());
        }
        clean.push_back(StoredApiKey{lbl, val});
    }

    if (clean.empty()) {
        return {};
    }

    if (clean.size() == 1 &&
        (clean[0].label.isEmpty() ||
         clean[0].label.compare(QStringLiteral("Default"), Qt::CaseInsensitive) == 0)) {
        return clean[0].value;
    }

    QJsonArray arr;
    for (std::size_t i = 0; i < clean.size(); ++i) {
        QJsonObject item;
        const QString lbl = clean[i].label.isEmpty()
                                ? QStringLiteral("Key %1").arg(i + 1)
                                : clean[i].label;
        item.insert(QStringLiteral("label"), lbl);
        item.insert(QStringLiteral("key"), clean[i].value);
        arr.append(item);
    }

    QJsonObject root;
    root.insert(QStringLiteral("v"), 1);
    root.insert(QStringLiteral("active"),
                std::clamp(resolved_active, 0, static_cast<int>(clean.size() - 1)));
    root.insert(QStringLiteral("keys"), arr);
    return QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact));
}

std::vector<QString> SecretStore::parse_env_file_for_named_keys(const QString& content,
                                                                const QStringList& single_names,
                                                                const QStringList& list_names) {
    if (single_names.isEmpty() && list_names.isEmpty()) {
        return {};
    }

    std::vector<std::optional<QString>> single_hits(static_cast<std::size_t>(single_names.size()));
    std::vector<QStringList> list_hits(static_cast<std::size_t>(list_names.size()));
    struct NumberedHit {
        qsizetype single_idx = 0;
        int suffix_num = 0;
        QString value;
    };
    std::vector<NumberedHit> numbered_hits;

    const QStringList lines = content.split(QLatin1Char('\n'));
    for (const QString& raw_line : lines) {
        QString line = raw_line.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) {
            continue;
        }
        if (line.startsWith(QStringLiteral("export "))) {
            line = line.mid(7).trimmed();
        }
        const qsizetype eq = line.indexOf(QLatin1Char('='));
        if (eq <= 0) {
            continue;
        }
        const QString name = line.left(eq).trimmed();
        QString value = line.mid(eq + 1).trimmed();

        if (value.startsWith(QLatin1Char('"')) || value.startsWith(QLatin1Char('\''))) {
            const QChar quote = value.at(0);
            const qsizetype close_pos = value.indexOf(quote, 1);
            if (close_pos > 0) {
                const QString tail = value.mid(close_pos + 1).trimmed();
                if (tail.isEmpty() || tail.startsWith(QLatin1Char('#'))) {
                    value = value.mid(1, close_pos - 1);
                }
            }
        } else {
            if (const qsizetype hash_pos = value.indexOf(QStringLiteral(" #")); hash_pos >= 0) {
                value = value.left(hash_pos).trimmed();
            }
        }
        value = value.trimmed();
        if (value.isEmpty()) {
            continue;
        }

        bool matched = false;
        for (qsizetype i = 0; i < single_names.size(); ++i) {
            if (name == single_names.at(i)) {
                if (!single_hits[static_cast<std::size_t>(i)].has_value()) {
                    single_hits[static_cast<std::size_t>(i)] = value;
                }
                matched = true;
                break;
            }
        }
        if (matched) {
            continue;
        }

        for (qsizetype i = 0; i < list_names.size(); ++i) {
            if (name == list_names.at(i)) {
                list_hits[static_cast<std::size_t>(i)].append(split_env_list_values(value));
                matched = true;
                break;
            }
        }
        if (matched) {
            continue;
        }

        for (qsizetype i = 0; i < single_names.size(); ++i) {
            const QString prefix = single_names.at(i) + QLatin1Char('_');
            if (name.startsWith(prefix)) {
                bool ok = false;
                const int num = name.mid(prefix.size()).toInt(&ok);
                if (ok && num >= 0) {
                    numbered_hits.push_back(NumberedHit{i, num, value});
                }
                break;
            }
        }
    }

    std::sort(numbered_hits.begin(), numbered_hits.end(),
              [](const NumberedHit& a, const NumberedHit& b) {
                  if (a.single_idx != b.single_idx) {
                      return a.single_idx < b.single_idx;
                  }
                  return a.suffix_num < b.suffix_num;
              });

    std::vector<QString> result;
    std::unordered_set<std::string> seen;
    auto push_unique = [&](const QString& val) {
        const QString clean = val.trimmed();
        if (clean.isEmpty()) {
            return;
        }
        if (seen.insert(clean.toUtf8().toStdString()).second) {
            result.push_back(clean);
        }
    };

    for (const auto& s : single_hits) {
        if (s.has_value()) {
            push_unique(*s);
        }
    }
    for (const QStringList& l : list_hits) {
        for (const QString& v : l) {
            push_unique(v);
        }
    }
    for (const NumberedHit& n : numbered_hits) {
        push_unique(n.value);
    }
    return result;
}

std::vector<ResolvedKeyEntry> SecretStore::resolve_api_keys(
    ApiService service,
    const std::vector<std::filesystem::path>& extra_env_files,
    bool allow_keyring) {
    const ServiceSpec spec = service_spec_for(service);
    std::vector<ResolvedKeyEntry> out;
    std::unordered_set<std::string> seen;

    auto append_unique = [&](const QString& lbl,
                             const QString& val,
                             SecretSource src,
                             const QString& detail) {
        const QString clean = val.trimmed();
        if (clean.isEmpty()) {
            return;
        }
        if (seen.insert(clean.toUtf8().toStdString()).second) {
            out.push_back(ResolvedKeyEntry{lbl, clean, src, detail});
        }
    };

    if (allow_keyring && is_keyring_available()) {
        const auto kr_res = get_keyring_secret(
            QString::fromLatin1(kServiceName), QString::fromLatin1(spec.account));
        if (kr_res && kr_res->has_value()) {
            int active_idx = 0;
            const std::vector<StoredApiKey> pool = parse_keyring_pool(**kr_res, &active_idx);
            const QString bname = backend_name();
            if (!pool.empty()) {
                const int clamped = std::clamp(active_idx, 0, static_cast<int>(pool.size() - 1));
                append_unique(pool[static_cast<std::size_t>(clamped)].label,
                              pool[static_cast<std::size_t>(clamped)].value,
                              SecretSource::OsKeyring, bname);
                for (std::size_t i = 0; i < pool.size(); ++i) {
                    if (static_cast<int>(i) != clamped) {
                        append_unique(pool[i].label, pool[i].value, SecretSource::OsKeyring, bname);
                    }
                }
            }
        }
    }

    for (const std::filesystem::path& path : build_dotenv_candidates(extra_env_files)) {
        const QString text = read_env_text(path);
        if (text.isEmpty()) {
            continue;
        }
        const QString path_str = QString::fromStdString(path.string());
        for (const QString& k :
             parse_env_file_for_named_keys(text, spec.single_env_names, spec.list_env_names)) {
            append_unique(QStringLiteral(".env"), k, SecretSource::DotEnvFile, path_str);
        }
    }

    return out;
}

ResolvedSecret SecretStore::resolve_api_key(
    ApiService service,
    const std::vector<std::filesystem::path>& extra_env_files,
    bool allow_keyring) {
    const std::vector<ResolvedKeyEntry> entries =
        resolve_api_keys(service, extra_env_files, allow_keyring);
    if (entries.empty()) {
        return {};
    }
    for (const ResolvedKeyEntry& entry : entries) {
        if (!is_key_rate_limited(service, entry.value)) {
            return ResolvedSecret{entry.value, entry.source, entry.source_detail};
        }
    }
    // Every configured key is currently in cooldown — return highest priority so caller can try.
    return ResolvedSecret{entries.front().value, entries.front().source,
                          entries.front().source_detail};
}

std::vector<QString> SecretStore::resolve_api_key_values_for_retry(
    ApiService service,
    const std::vector<std::filesystem::path>& extra_env_files,
    bool allow_keyring) {
    const std::vector<ResolvedKeyEntry> entries =
        resolve_api_keys(service, extra_env_files, allow_keyring);
    std::vector<QString> healthy;
    std::vector<QString> cooled;
    healthy.reserve(entries.size());
    for (const ResolvedKeyEntry& entry : entries) {
        if (is_key_rate_limited(service, entry.value)) {
            cooled.push_back(entry.value);
        } else {
            healthy.push_back(entry.value);
        }
    }
    healthy.insert(healthy.end(), cooled.begin(), cooled.end());
    return healthy;
}

void SecretStore::report_key_rate_limited(ApiService service,
                                          const QString& api_key,
                                          int cooldown_seconds) {
    const QString clean = api_key.trimmed();
    if (clean.isEmpty() || cooldown_seconds <= 0) {
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    const auto until = now + std::chrono::seconds(cooldown_seconds);
    std::lock_guard lock(g_cooldown_mutex);
    prune_expired_cooldowns_locked(now);
    g_cooldowns[CooldownKey{static_cast<int>(service), clean.toUtf8().toStdString()}] = until;
}

bool SecretStore::is_key_rate_limited(ApiService service, const QString& api_key) {
    const QString clean = api_key.trimmed();
    if (clean.isEmpty()) {
        return false;
    }
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard lock(g_cooldown_mutex);
    prune_expired_cooldowns_locked(now);
    const auto it =
        g_cooldowns.find(CooldownKey{static_cast<int>(service), clean.toUtf8().toStdString()});
    return it != g_cooldowns.end() && it->second > now;
}

void SecretStore::clear_rate_limits(ApiService service) {
    const int target = static_cast<int>(service);
    std::lock_guard lock(g_cooldown_mutex);
    std::erase_if(g_cooldowns, [target](const auto& kv) { return kv.first.service_int == target; });
}

std::vector<StoredApiKey> SecretStore::list_stored_keys(ApiService service,
                                                        int* out_active_index,
                                                        bool allow_keyring) {
    if (out_active_index != nullptr) {
        *out_active_index = 0;
    }
    const ServiceSpec spec = service_spec_for(service);

    if (allow_keyring && is_keyring_available()) {
        const auto kr_res = get_keyring_secret(
            QString::fromLatin1(kServiceName), QString::fromLatin1(spec.account));
        if (kr_res && kr_res->has_value() && !(*kr_res)->isEmpty()) {
            return parse_keyring_pool(**kr_res, out_active_index);
        }
    }

    const QString env_text = read_env_text(default_dotenv_path());
    if (env_text.isEmpty()) {
        return {};
    }
    const std::vector<QString> vals =
        parse_env_file_for_named_keys(env_text, spec.single_env_names, spec.list_env_names);
    std::vector<StoredApiKey> out;
    out.reserve(vals.size());
    for (std::size_t i = 0; i < vals.size(); ++i) {
        out.push_back(StoredApiKey{
            i == 0 ? QStringLiteral("Default") : QStringLiteral("Key %1").arg(i + 1),
            vals[i],
        });
    }
    return out;
}

std::expected<SecretSource, QString> SecretStore::save_api_key_pool(
    ApiService service,
    const std::vector<StoredApiKey>& keys,
    int active_index,
    bool allow_keyring) {
    std::vector<StoredApiKey> clean;
    std::unordered_set<std::string> seen;
    int resolved_active = 0;

    for (std::size_t i = 0; i < keys.size(); ++i) {
        const QString val = keys[i].value.trimmed();
        if (val.isEmpty()) {
            continue;
        }
        const std::string utf8 = val.toUtf8().toStdString();
        if (!seen.insert(utf8).second) {
            continue;
        }
        if (static_cast<int>(i) == active_index) {
            resolved_active = static_cast<int>(clean.size());
        }
        QString lbl = keys[i].label.trimmed();
        if (lbl.isEmpty()) {
            lbl = clean.empty() ? QStringLiteral("Default")
                                : QStringLiteral("Key %1").arg(clean.size() + 1);
        }
        clean.push_back(StoredApiKey{lbl, val});
    }

    if (clean.empty()) {
        auto clr = clear_api_keys(service, allow_keyring);
        if (!clr) {
            return std::unexpected(clr.error());
        }
        return SecretSource::None;
    }

    const ServiceSpec spec = service_spec_for(service);
    const int clamped_active = std::clamp(resolved_active, 0, static_cast<int>(clean.size() - 1));

    if (!allow_keyring || !is_keyring_available()) {
        return std::unexpected(
            QStringLiteral("OS keyring is unavailable. Set API keys via environment variables or "
                           "~/.mouse/.env (read-only fallback)."));
    }

    const QString payload = serialize_keyring_pool(clean, clamped_active);
    const auto kr_res = set_keyring_secret(
        QString::fromLatin1(kServiceName), QString::fromLatin1(spec.account),
        QString::fromLatin1(spec.keyring_label), payload);
    if (!kr_res) {
        return std::unexpected(kr_res.error());
    }
    return SecretSource::OsKeyring;
}

std::expected<SecretSource, QString> SecretStore::add_api_key(ApiService service,
                                                              const QString& api_key,
                                                              const QString& label,
                                                              bool make_active,
                                                              bool allow_keyring) {
    const QString clean_val = api_key.trimmed();
    if (clean_val.isEmpty()) {
        return std::unexpected(QStringLiteral("API key cannot be empty"));
    }

    int active_idx = 0;
    std::vector<StoredApiKey> pool = list_stored_keys(service, &active_idx, allow_keyring);

    const QString clean_label = label.trimmed();
    std::optional<std::size_t> existing_idx;
    for (std::size_t i = 0; i < pool.size(); ++i) {
        if (pool[i].value == clean_val) {
            existing_idx = i;
            break;
        }
    }

    if (existing_idx.has_value()) {
        if (!clean_label.isEmpty()) {
            pool[*existing_idx].label = clean_label;
        }
        if (make_active) {
            active_idx = static_cast<int>(*existing_idx);
        }
    } else {
        const QString assigned_label =
            !clean_label.isEmpty()
                ? clean_label
                : (pool.empty() ? QStringLiteral("Default")
                                : QStringLiteral("Key %1").arg(pool.size() + 1));
        pool.push_back(StoredApiKey{assigned_label, clean_val});
        if (make_active || pool.size() == 1) {
            active_idx = static_cast<int>(pool.size() - 1);
        }
    }

    clear_rate_limits(service);
    return save_api_key_pool(service, pool, active_idx, allow_keyring);
}

std::expected<void, QString> SecretStore::remove_api_key_at(ApiService service,
                                                            std::size_t index,
                                                            bool allow_keyring) {
    int active_idx = 0;
    std::vector<StoredApiKey> pool = list_stored_keys(service, &active_idx, allow_keyring);
    if (index >= pool.size()) {
        return std::unexpected(QStringLiteral("Key index out of range"));
    }

    pool.erase(pool.begin() + static_cast<std::ptrdiff_t>(index));
    if (pool.empty()) {
        return clear_api_keys(service, allow_keyring);
    }
    if (static_cast<int>(index) == active_idx) {
        active_idx = 0;
    } else if (static_cast<int>(index) < active_idx) {
        --active_idx;
    }

    auto res = save_api_key_pool(service, pool, active_idx, allow_keyring);
    if (!res) {
        return std::unexpected(res.error());
    }
    return {};
}

std::expected<void, QString> SecretStore::set_active_api_key(ApiService service,
                                                             std::size_t index,
                                                             bool allow_keyring) {
    int active_idx = 0;
    std::vector<StoredApiKey> pool = list_stored_keys(service, &active_idx, allow_keyring);
    if (index >= pool.size()) {
        return std::unexpected(QStringLiteral("Key index out of range"));
    }
    clear_rate_limits(service);
    auto res = save_api_key_pool(service, pool, static_cast<int>(index), allow_keyring);
    if (!res) {
        return std::unexpected(res.error());
    }
    return {};
}

std::expected<void, QString> SecretStore::clear_api_keys(ApiService service, bool allow_keyring) {
    const ServiceSpec spec = service_spec_for(service);
    QString first_err;
    if (allow_keyring && is_keyring_available()) {
        if (auto kr_res = delete_keyring_secret(
                QString::fromLatin1(kServiceName), QString::fromLatin1(spec.account));
            !kr_res) {
            first_err = kr_res.error();
        }
    }
    clear_rate_limits(service);
    if (!first_err.isEmpty()) {
        return std::unexpected(first_err);
    }
    return {};
}

ResolvedSecret SecretStore::resolve_gemini_api_key(
    const std::vector<std::filesystem::path>& extra_env_files,
    bool allow_keyring) {
    return resolve_api_key(ApiService::Gemini, extra_env_files, allow_keyring);
}

std::expected<SecretSource, QString> SecretStore::save_gemini_api_key(const QString& api_key,
                                                                      bool allow_keyring) {
    return add_api_key(ApiService::Gemini, api_key, {}, true, allow_keyring);
}

std::expected<void, QString> SecretStore::clear_gemini_api_key(bool allow_keyring) {
    return clear_api_keys(ApiService::Gemini, allow_keyring);
}

ResolvedSecret SecretStore::resolve_openrouter_api_key(
    const std::vector<std::filesystem::path>& extra_env_files,
    bool allow_keyring) {
    return resolve_api_key(ApiService::OpenRouter, extra_env_files, allow_keyring);
}

std::expected<SecretSource, QString> SecretStore::save_openrouter_api_key(const QString& api_key,
                                                                          bool allow_keyring) {
    return add_api_key(ApiService::OpenRouter, api_key, {}, true, allow_keyring);
}

std::expected<void, QString> SecretStore::clear_openrouter_api_key(bool allow_keyring) {
    return clear_api_keys(ApiService::OpenRouter, allow_keyring);
}

std::optional<QString> SecretStore::resolve_config_var(
    const QString& var_name,
    const std::vector<std::filesystem::path>& extra_env_files) {
    const QString clean = qEnvironmentVariable(var_name.toUtf8().constData()).trimmed();
    if (!clean.isEmpty()) {
        return clean;
    }
    const QStringList names{var_name};
    for (const std::filesystem::path& path : build_dotenv_candidates(extra_env_files)) {
        const QString text = read_env_text(path);
        if (text.isEmpty()) {
            continue;
        }
        if (const auto hit = parse_env_file_for_named_key(text, names)) {
            return hit;
        }
    }
    return std::nullopt;
}

ResolvedLlmSecret SecretStore::resolve_llm_api_key(
    const std::vector<std::filesystem::path>& extra_env_files,
    bool allow_keyring) {
    auto finalize_gemini = [](ResolvedSecret s) -> ResolvedLlmSecret {
        const ApiService svc = s.value.trimmed().startsWith(QStringLiteral("sk-or-"))
                                   ? ApiService::OpenRouter
                                   : ApiService::Gemini;
        return ResolvedLlmSecret{svc, std::move(s)};
    };

    if (const auto pref =
            resolve_config_var(QStringLiteral("MOUSE_LLM_PROVIDER"), extra_env_files)) {
        const QString lower = pref->trimmed().toLower();
        if (lower == QStringLiteral("openrouter")) {
            return ResolvedLlmSecret{
                ApiService::OpenRouter,
                resolve_api_key(ApiService::OpenRouter, extra_env_files, allow_keyring),
            };
        }
        if (lower == QStringLiteral("gemini") || lower == QStringLiteral("google")) {
            return finalize_gemini(
                resolve_api_key(ApiService::Gemini, extra_env_files, allow_keyring));
        }
    }

    const std::vector<ResolvedKeyEntry> or_entries =
        resolve_api_keys(ApiService::OpenRouter, extra_env_files, allow_keyring);
    const std::vector<ResolvedKeyEntry> gem_entries =
        resolve_api_keys(ApiService::Gemini, extra_env_files, allow_keyring);

    auto pick_healthy_in_tier = [](ApiService svc, const std::vector<ResolvedKeyEntry>& entries,
                                   SecretSource tier) -> std::optional<ResolvedSecret> {
        for (const ResolvedKeyEntry& entry : entries) {
            if (entry.source == tier && !is_key_rate_limited(svc, entry.value)) {
                return ResolvedSecret{entry.value, entry.source, entry.source_detail};
            }
        }
        return std::nullopt;
    };

    const bool prefer_openrouter =
        load_library_config().llm_provider_priority == QLatin1String("openrouter");

    auto pick_tier = [&](SecretSource tier) -> std::optional<ResolvedLlmSecret> {
        if (prefer_openrouter) {
            if (auto or_hit = pick_healthy_in_tier(ApiService::OpenRouter, or_entries, tier)) {
                return ResolvedLlmSecret{ApiService::OpenRouter, std::move(*or_hit)};
            }
            if (auto gem_hit = pick_healthy_in_tier(ApiService::Gemini, gem_entries, tier)) {
                return finalize_gemini(std::move(*gem_hit));
            }
        } else {
            if (auto gem_hit = pick_healthy_in_tier(ApiService::Gemini, gem_entries, tier)) {
                return finalize_gemini(std::move(*gem_hit));
            }
            if (auto or_hit = pick_healthy_in_tier(ApiService::OpenRouter, or_entries, tier)) {
                return ResolvedLlmSecret{ApiService::OpenRouter, std::move(*or_hit)};
            }
        }
        return std::nullopt;
    };

    for (SecretSource tier : {SecretSource::OsKeyring, SecretSource::DotEnvFile}) {
        if (auto hit = pick_tier(tier)) {
            return std::move(*hit);
        }
    }

    if (prefer_openrouter) {
        if (!or_entries.empty()) {
            return ResolvedLlmSecret{
                ApiService::OpenRouter,
                ResolvedSecret{or_entries.front().value, or_entries.front().source,
                               or_entries.front().source_detail},
            };
        }
        if (!gem_entries.empty()) {
            return finalize_gemini(ResolvedSecret{
                gem_entries.front().value, gem_entries.front().source,
                gem_entries.front().source_detail});
        }
    } else {
        if (!gem_entries.empty()) {
            return finalize_gemini(ResolvedSecret{
                gem_entries.front().value, gem_entries.front().source,
                gem_entries.front().source_detail});
        }
        if (!or_entries.empty()) {
            return ResolvedLlmSecret{
                ApiService::OpenRouter,
                ResolvedSecret{or_entries.front().value, or_entries.front().source,
                               or_entries.front().source_detail},
            };
        }
    }

    return {};
}

ResolvedSecret SecretStore::resolve_openalex_api_key(
    const std::vector<std::filesystem::path>& extra_env_files,
    bool allow_keyring) {
    return resolve_api_key(ApiService::OpenAlex, extra_env_files, allow_keyring);
}

std::expected<SecretSource, QString> SecretStore::save_openalex_api_key(const QString& api_key,
                                                                        bool allow_keyring) {
    return add_api_key(ApiService::OpenAlex, api_key, {}, true, allow_keyring);
}

std::expected<void, QString> SecretStore::clear_openalex_api_key(bool allow_keyring) {
    return clear_api_keys(ApiService::OpenAlex, allow_keyring);
}

ResolvedSecret SecretStore::resolve_semantic_scholar_api_key(
    const std::vector<std::filesystem::path>& extra_env_files,
    bool allow_keyring) {
    return resolve_api_key(ApiService::SemanticScholar, extra_env_files, allow_keyring);
}

std::expected<SecretSource, QString> SecretStore::save_semantic_scholar_api_key(
    const QString& api_key,
    bool allow_keyring) {
    return add_api_key(ApiService::SemanticScholar, api_key, {}, true, allow_keyring);
}

std::expected<void, QString> SecretStore::clear_semantic_scholar_api_key(bool allow_keyring) {
    return clear_api_keys(ApiService::SemanticScholar, allow_keyring);
}

ResolvedSecret SecretStore::resolve_mathpix_app_id(
    const std::vector<std::filesystem::path>& extra_env_files,
    bool allow_keyring) {
    return resolve_api_key(ApiService::MathpixAppId, extra_env_files, allow_keyring);
}

std::expected<SecretSource, QString> SecretStore::save_mathpix_app_id(const QString& app_id,
                                                                      bool allow_keyring) {
    return add_api_key(ApiService::MathpixAppId, app_id, {}, true, allow_keyring);
}

std::expected<void, QString> SecretStore::clear_mathpix_app_id(bool allow_keyring) {
    return clear_api_keys(ApiService::MathpixAppId, allow_keyring);
}

ResolvedSecret SecretStore::resolve_mathpix_app_key(
    const std::vector<std::filesystem::path>& extra_env_files,
    bool allow_keyring) {
    return resolve_api_key(ApiService::MathpixAppKey, extra_env_files, allow_keyring);
}

std::expected<SecretSource, QString> SecretStore::save_mathpix_app_key(const QString& app_key,
                                                                       bool allow_keyring) {
    return add_api_key(ApiService::MathpixAppKey, app_key, {}, true, allow_keyring);
}

std::expected<void, QString> SecretStore::clear_mathpix_app_key(bool allow_keyring) {
    return clear_api_keys(ApiService::MathpixAppKey, allow_keyring);
}

}  // namespace mouse
