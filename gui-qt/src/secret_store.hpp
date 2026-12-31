#pragma once

#include <QString>
#include <QStringList>
#include <expected>
#include <filesystem>
#include <optional>
#include <vector>

namespace mouse {

enum class SecretSource {
    None,
    Environment,
    OsKeyring,
    DotEnvFile,
};

enum class ApiService {
    Gemini,
    OpenRouter,
    OpenAlex,
    SemanticScholar,
    MathpixAppId,
    MathpixAppKey,
};

struct StoredApiKey {
    QString label;
    QString value;
};

struct ResolvedSecret {
    QString value;
    SecretSource source = SecretSource::None;
    QString source_detail;
};

struct ResolvedKeyEntry {
    QString label;
    QString value;
    SecretSource source = SecretSource::None;
    QString source_detail;
};

struct ResolvedLlmSecret {
    ApiService service = ApiService::Gemini;
    ResolvedSecret secret;
};

/// Cross-platform encrypted API key storage (FreeDesktop Secret Service, macOS Keychain,
/// Windows Credential Manager) with `~/.mouse/.env` (`0600`) fallback.
class SecretStore {
public:
    static constexpr const char* kServiceName = "mouse";
    static constexpr const char* kGeminiAccount = "gemini_api_key";
    static constexpr const char* kGeminiLabel = "Mouse - Gemini API Key";
    static constexpr const char* kOpenRouterAccount = "openrouter_api_key";
    static constexpr const char* kOpenRouterLabel = "Mouse - OpenRouter API Key";
    static constexpr const char* kOpenAlexAccount = "openalex_api_key";
    static constexpr const char* kOpenAlexLabel = "Mouse - OpenAlex API Key";
    static constexpr const char* kSemanticScholarAccount = "semantic_scholar_api_key";
    static constexpr const char* kSemanticScholarLabel = "Mouse - Semantic Scholar API Key";
    static constexpr const char* kMathpixAppIdAccount = "mathpix_app_id";
    static constexpr const char* kMathpixAppIdLabel = "Mouse - Mathpix App ID";
    static constexpr const char* kMathpixAppKeyAccount = "mathpix_app_key";
    static constexpr const char* kMathpixAppKeyLabel = "Mouse - Mathpix App Key";

    /// Human-readable backend name for the current OS / session.
    [[nodiscard]] static QString backend_name();

    /// Returns true if the native OS credential vault is reachable in this session.
    [[nodiscard]] static bool is_keyring_available();

    /// Reads a secret from the native OS keyring. Returns nullopt if no item exists.
    [[nodiscard]] static std::expected<std::optional<QString>, QString> get_keyring_secret(
        const QString& service,
        const QString& account);

    /// Writes or replaces a secret in the native OS keyring.
    [[nodiscard]] static std::expected<void, QString> set_keyring_secret(
        const QString& service,
        const QString& account,
        const QString& label,
        const QString& secret);

    /// Deletes matching secret(s) from the native OS keyring.
    [[nodiscard]] static std::expected<void, QString> delete_keyring_secret(
        const QString& service,
        const QString& account);

    /// Returns `~/.mouse/.env`.
    [[nodiscard]] static std::filesystem::path default_dotenv_path();

    /// Parses `.env` file content for the highest-priority key in `preferred_names`.
    [[nodiscard]] static std::optional<QString> parse_env_file_for_named_key(
        const QString& content,
        const QStringList& preferred_names);

    /// Parses `.env` file content for `GEMINI_API_KEY` (preferred) or `GOOGLE_API_KEY`.
    [[nodiscard]] static std::optional<QString> parse_env_file_for_key(
        const QString& content);

    /// Inserts, updates, or removes `key_name=...` in `env_path`, preserving all other lines
    /// and enforcing `0600` permissions on Unix.
    [[nodiscard]] static std::expected<void, QString> upsert_dotenv_key(
        const std::filesystem::path& env_path,
        const QString& key_name,
        const std::optional<QString>& value);

    /// Human-readable display name for `service`.
    [[nodiscard]] static QString service_display_name(ApiService service);

    /// Parses a stored keyring payload (either legacy plain key or JSON multi-key pool).
    [[nodiscard]] static std::vector<StoredApiKey> parse_keyring_pool(
        const QString& raw,
        int* out_active_index = nullptr);

    /// Serializes a multi-key pool for keyring storage (plain string for single "Default" entry).
    [[nodiscard]] static QString serialize_keyring_pool(const std::vector<StoredApiKey>& keys,
                                                        int active_index = 0);

    /// Parses `.env` content for all keys matching `single_names`, `list_names` (comma/semicolon-separated),
    /// and numbered suffixes (`<SINGLE>_1`, `<SINGLE>_2`, ...), deduplicated preserving priority order.
    [[nodiscard]] static std::vector<QString> parse_env_file_for_named_keys(
        const QString& content,
        const QStringList& single_names,
        const QStringList& list_names);

    /// Masks a secret for safe UI display (e.g. `AIza••••9xQ2`).
    [[nodiscard]] static QString mask_secret(const QString& secret);

    /// Resolves all available keys for `service` across env vars -> OS keyring -> `.env` files.
    [[nodiscard]] static std::vector<ResolvedKeyEntry> resolve_api_keys(
        ApiService service,
        const std::vector<std::filesystem::path>& extra_env_files = {},
        bool allow_keyring = true);

    /// Resolves the highest-priority non-rate-limited key for `service`.
    [[nodiscard]] static ResolvedSecret resolve_api_key(
        ApiService service,
        const std::vector<std::filesystem::path>& extra_env_files = {},
        bool allow_keyring = true);

    /// Returns candidate key values ordered with non-rate-limited keys first.
    [[nodiscard]] static std::vector<QString> resolve_api_key_values_for_retry(
        ApiService service,
        const std::vector<std::filesystem::path>& extra_env_files = {},
        bool allow_keyring = true);

    /// Records a temporary rate-limit/quota cooldown for a specific key (in memory only).
    static void report_key_rate_limited(ApiService service,
                                        const QString& api_key,
                                        int cooldown_seconds = 65);

    /// Returns true if `api_key` is currently inside an active rate-limit cooldown.
    [[nodiscard]] static bool is_key_rate_limited(ApiService service, const QString& api_key);

    /// Clears all recorded cooldowns for `service`.
    static void clear_rate_limits(ApiService service);

    /// Lists keys explicitly stored in the OS keyring (or `~/.mouse/.env` fallback).
    [[nodiscard]] static std::vector<StoredApiKey> list_stored_keys(
        ApiService service,
        int* out_active_index = nullptr,
        bool allow_keyring = true);

    /// Replaces the stored key pool for `service` in OS keyring (or `~/.mouse/.env` fallback).
    [[nodiscard]] static std::expected<SecretSource, QString> save_api_key_pool(
        ApiService service,
        const std::vector<StoredApiKey>& keys,
        int active_index = 0,
        bool allow_keyring = true);

    /// Appends or updates a single key in `service`'s stored pool (preserving other keys).
    [[nodiscard]] static std::expected<SecretSource, QString> add_api_key(
        ApiService service,
        const QString& api_key,
        const QString& label = {},
        bool make_active = false,
        bool allow_keyring = true);

    /// Removes the stored key at `index` from `service`'s stored pool.
    [[nodiscard]] static std::expected<void, QString> remove_api_key_at(
        ApiService service,
        std::size_t index,
        bool allow_keyring = true);

    /// Sets the active key index for `service`'s stored pool.
    [[nodiscard]] static std::expected<void, QString> set_active_api_key(
        ApiService service,
        std::size_t index,
        bool allow_keyring = true);

    /// Clears all stored keys for `service` from both the OS keyring and `~/.mouse/.env`.
    [[nodiscard]] static std::expected<void, QString> clear_api_keys(
        ApiService service,
        bool allow_keyring = true);

    /// Resolves the Gemini API key in order: env vars -> OS keyring -> `.env` files.
    [[nodiscard]] static ResolvedSecret resolve_gemini_api_key(
        const std::vector<std::filesystem::path>& extra_env_files = {},
        bool allow_keyring = true);

    /// Saves the Gemini API key to the OS keyring (preferred) or `~/.mouse/.env` fallback.
    [[nodiscard]] static std::expected<SecretSource, QString> save_gemini_api_key(
        const QString& api_key,
        bool allow_keyring = true);

    /// Removes stored Gemini API key entries from both the OS keyring and `~/.mouse/.env`.
    [[nodiscard]] static std::expected<void, QString> clear_gemini_api_key(
        bool allow_keyring = true);

    /// Resolves the OpenRouter API key in order: env (`OPENROUTER_API_KEY`) -> OS keyring -> `.env` files.
    [[nodiscard]] static ResolvedSecret resolve_openrouter_api_key(
        const std::vector<std::filesystem::path>& extra_env_files = {},
        bool allow_keyring = true);

    /// Saves the OpenRouter API key to the OS keyring (preferred) or `~/.mouse/.env` fallback.
    [[nodiscard]] static std::expected<SecretSource, QString> save_openrouter_api_key(
        const QString& api_key,
        bool allow_keyring = true);

    /// Removes stored OpenRouter API key entries from both the OS keyring and `~/.mouse/.env`.
    [[nodiscard]] static std::expected<void, QString> clear_openrouter_api_key(
        bool allow_keyring = true);

    /// Resolves the best available LLM credential across OpenRouter and Gemini.
    /// Respects `MOUSE_LLM_PROVIDER` (`"openrouter"` / `"gemini"`), then checks
    /// `Environment > OS Keyring > .env` (preferring OpenRouter on tier ties unless rate-limited).
    [[nodiscard]] static ResolvedLlmSecret resolve_llm_api_key(
        const std::vector<std::filesystem::path>& extra_env_files = {},
        bool allow_keyring = true);

    /// Reads an optional non-secret config variable (e.g. `OPENROUTER_MODEL`) from env or `.env`.
    [[nodiscard]] static std::optional<QString> resolve_config_var(
        const QString& var_name,
        const std::vector<std::filesystem::path>& extra_env_files = {});

    /// Resolves the OpenAlex API key in order: env (`OPENALEX_API_KEY`) -> OS keyring -> `.env` files.
    [[nodiscard]] static ResolvedSecret resolve_openalex_api_key(
        const std::vector<std::filesystem::path>& extra_env_files = {},
        bool allow_keyring = true);

    /// Saves the OpenAlex API key to the OS keyring (preferred) or `~/.mouse/.env` fallback.
    [[nodiscard]] static std::expected<SecretSource, QString> save_openalex_api_key(
        const QString& api_key,
        bool allow_keyring = true);

    /// Removes stored OpenAlex API key entries from both the OS keyring and `~/.mouse/.env`.
    [[nodiscard]] static std::expected<void, QString> clear_openalex_api_key(
        bool allow_keyring = true);

    /// Resolves the Semantic Scholar API key in order: env (`SEMANTIC_SCHOLAR_API_KEY` / `S2_API_KEY`) -> OS keyring -> `.env` files.
    [[nodiscard]] static ResolvedSecret resolve_semantic_scholar_api_key(
        const std::vector<std::filesystem::path>& extra_env_files = {},
        bool allow_keyring = true);

    /// Saves the Semantic Scholar API key to the OS keyring (preferred) or `~/.mouse/.env` fallback.
    [[nodiscard]] static std::expected<SecretSource, QString> save_semantic_scholar_api_key(
        const QString& api_key,
        bool allow_keyring = true);

    /// Removes stored Semantic Scholar API key entries from both the OS keyring and `~/.mouse/.env`.
    [[nodiscard]] static std::expected<void, QString> clear_semantic_scholar_api_key(
        bool allow_keyring = true);

    /// Resolves the Mathpix App ID in order: env (`MATHPIX_APP_ID`) -> OS keyring -> `.env` files.
    [[nodiscard]] static ResolvedSecret resolve_mathpix_app_id(
        const std::vector<std::filesystem::path>& extra_env_files = {},
        bool allow_keyring = true);

    /// Saves the Mathpix App ID to the OS keyring (preferred) or `~/.mouse/.env` fallback.
    [[nodiscard]] static std::expected<SecretSource, QString> save_mathpix_app_id(
        const QString& app_id,
        bool allow_keyring = true);

    /// Removes stored Mathpix App ID entries from both the OS keyring and `~/.mouse/.env`.
    [[nodiscard]] static std::expected<void, QString> clear_mathpix_app_id(
        bool allow_keyring = true);

    /// Resolves the Mathpix App Key in order: env (`MATHPIX_APP_KEY`) -> OS keyring -> `.env` files.
    [[nodiscard]] static ResolvedSecret resolve_mathpix_app_key(
        const std::vector<std::filesystem::path>& extra_env_files = {},
        bool allow_keyring = true);

    /// Saves the Mathpix App Key to the OS keyring (preferred) or `~/.mouse/.env` fallback.
    [[nodiscard]] static std::expected<SecretSource, QString> save_mathpix_app_key(
        const QString& app_key,
        bool allow_keyring = true);

    /// Removes stored Mathpix App Key entries from both the OS keyring and `~/.mouse/.env`.
    [[nodiscard]] static std::expected<void, QString> clear_mathpix_app_key(
        bool allow_keyring = true);
};

}  // namespace mouse
