#ifdef NDEBUG
#undef NDEBUG
#endif

#include "secret_store.hpp"

#include <QCoreApplication>
#include <cassert>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>

namespace {

struct TempDir {
    std::filesystem::path path;

    TempDir() {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = std::filesystem::temp_directory_path() /
               ("mouse_secret_test_" + std::to_string(stamp));
        std::filesystem::create_directories(path);
    }

    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

struct EnvVarGuard {
    const char* name = nullptr;
    std::optional<std::string> prev;

    explicit EnvVarGuard(const char* env_name) : name(env_name) {
        if (qEnvironmentVariableIsSet(env_name)) {
            prev = qgetenv(env_name).toStdString();
        }
#if defined(_WIN32)
        _putenv_s(name, "");
#else
        qunsetenv(name);
#endif
    }

    ~EnvVarGuard() {
#if defined(_WIN32)
        if (prev.has_value()) {
            _putenv_s(name, prev->c_str());
        } else {
            _putenv_s(name, "");
        }
#else
        if (prev.has_value()) {
            qputenv(name, prev->c_str());
        } else {
            qunsetenv(name);
        }
#endif
    }
};

[[nodiscard]] std::string read_text(const std::filesystem::path& p) {
    std::ifstream ifs(p);
    std::ostringstream ss;
    ss << ifs.rdbuf();
    return ss.str();
}

void test_mask_secret() {
    assert(mouse::SecretStore::mask_secret(QString()).isEmpty());
    assert(mouse::SecretStore::mask_secret(QStringLiteral("short")) == QStringLiteral("••••"));
    assert(mouse::SecretStore::mask_secret(QStringLiteral("AIzaSyDummyKey1234567890abcdWXYZ")) ==
           QStringLiteral("AIza••••WXYZ"));
}

void test_upsert_and_resolve_dotenv() {
    TempDir tmp;
    const std::filesystem::path env_path = tmp.path / "nested" / ".env";

    // Seed file with comment and unrelated key.
    {
        std::filesystem::create_directories(env_path.parent_path());
        std::ofstream ofs(env_path);
        ofs << "# Mouse config\nMATHPIX_API_KEY=mp-keep-me\n";
    }

    const auto set_res = mouse::SecretStore::upsert_dotenv_key(
        env_path, QStringLiteral("GEMINI_API_KEY"), QStringLiteral("test-gemini-key-001"));
    assert(set_res.has_value());

    const std::string content1 = read_text(env_path);
    assert(content1.find("# Mouse config") != std::string::npos);
    assert(content1.find("MATHPIX_API_KEY=mp-keep-me") != std::string::npos);
    assert(content1.find("GEMINI_API_KEY=test-gemini-key-001") != std::string::npos);

#if !defined(_WIN32)
    const auto perms = std::filesystem::status(env_path).permissions();
    assert((perms & std::filesystem::perms::group_all) == std::filesystem::perms::none);
    assert((perms & std::filesystem::perms::others_all) == std::filesystem::perms::none);
#endif

    // Resolve offline (without OS keyring or ambient env vars).
    {
        EnvVarGuard g1("GEMINI_API_KEY");
        EnvVarGuard g2("GOOGLE_API_KEY");
        const mouse::ResolvedSecret resolved =
            mouse::SecretStore::resolve_gemini_api_key({env_path}, false);
        assert(resolved.source == mouse::SecretSource::DotEnvFile);
        assert(resolved.value == QStringLiteral("test-gemini-key-001"));
    }

    // Update existing key while preserving other entries.
    const auto upd_res = mouse::SecretStore::upsert_dotenv_key(
        env_path, QStringLiteral("GEMINI_API_KEY"), QStringLiteral("test-gemini-key-002"));
    assert(upd_res.has_value());
    const std::string content2 = read_text(env_path);
    assert(content2.find("MATHPIX_API_KEY=mp-keep-me") != std::string::npos);
    assert(content2.find("GEMINI_API_KEY=test-gemini-key-002") != std::string::npos);
    assert(content2.find("test-gemini-key-001") == std::string::npos);

    // Delete GEMINI_API_KEY, MATHPIX_API_KEY remains.
    const auto del_res = mouse::SecretStore::upsert_dotenv_key(
        env_path, QStringLiteral("GEMINI_API_KEY"), std::nullopt);
    assert(del_res.has_value());
    assert(std::filesystem::exists(env_path));
    const std::string content3 = read_text(env_path);
    assert(content3.find("GEMINI_API_KEY") == std::string::npos);
    assert(content3.find("MATHPIX_API_KEY=mp-keep-me") != std::string::npos);

    // Deleting last key removes the file cleanly.
    const auto del_last = mouse::SecretStore::upsert_dotenv_key(
        env_path, QStringLiteral("MATHPIX_API_KEY"), std::nullopt);
    assert(del_last.has_value());
    const std::filesystem::path comment_only_path = tmp.path / "only_secret.env";
    assert(mouse::SecretStore::upsert_dotenv_key(
               comment_only_path, QStringLiteral("GEMINI_API_KEY"), QStringLiteral("abc"))
               .has_value());
    assert(std::filesystem::exists(comment_only_path));
    assert(mouse::SecretStore::upsert_dotenv_key(
               comment_only_path, QStringLiteral("GEMINI_API_KEY"), std::nullopt)
               .has_value());
    assert(!std::filesystem::exists(comment_only_path));
}

void test_named_openalex_and_s2_keys() {
    TempDir tmp;
    const std::filesystem::path env_path = tmp.path / ".env";

    {
        std::ofstream ofs(env_path);
        ofs << "OPENALEX_API_KEY=oa-key-123\n"
               "S2_API_KEY=s2-fallback\n"
               "SEMANTIC_SCHOLAR_API_KEY=s2-preferred\n";
    }

    const QString raw = QString::fromUtf8(read_text(env_path));
    const auto parsed_oa = mouse::SecretStore::parse_env_file_for_named_key(
        raw, {QStringLiteral("OPENALEX_API_KEY")});
    assert(parsed_oa.has_value() && *parsed_oa == QStringLiteral("oa-key-123"));

    const auto parsed_s2 = mouse::SecretStore::parse_env_file_for_named_key(
        raw, {QStringLiteral("SEMANTIC_SCHOLAR_API_KEY"), QStringLiteral("S2_API_KEY")});
    assert(parsed_s2.has_value() && *parsed_s2 == QStringLiteral("s2-preferred"));

    {
        EnvVarGuard g_oa("OPENALEX_API_KEY");
        EnvVarGuard g_s2a("SEMANTIC_SCHOLAR_API_KEY");
        EnvVarGuard g_s2b("S2_API_KEY");

        const auto res_oa = mouse::SecretStore::resolve_openalex_api_key({env_path}, false);
        assert(res_oa.source == mouse::SecretSource::DotEnvFile);
        assert(res_oa.value == QStringLiteral("oa-key-123"));

        const auto res_s2 =
            mouse::SecretStore::resolve_semantic_scholar_api_key({env_path}, false);
        assert(res_s2.source == mouse::SecretSource::DotEnvFile);
        assert(res_s2.value == QStringLiteral("s2-preferred"));
    }
}

void test_multi_key_pool_and_rotation() {
    // Legacy single plain secret parses cleanly as 1 Default entry.
    int active = -1;
    const auto legacy =
        mouse::SecretStore::parse_keyring_pool(QStringLiteral("AIzaLegacyKey001"), &active);
    assert(legacy.size() == 1);
    assert(active == 0);
    assert(legacy[0].label == QStringLiteral("Default"));
    assert(legacy[0].value == QStringLiteral("AIzaLegacyKey001"));
    assert(mouse::SecretStore::serialize_keyring_pool(legacy, 0) ==
           QStringLiteral("AIzaLegacyKey001"));

    // Multi-key pool preserves labels, active index, and deduplicates values.
    const std::vector<mouse::StoredApiKey> pool{
        {QStringLiteral("Personal"), QStringLiteral("AIzaKeyOne111")},
        {QStringLiteral("Lab"), QStringLiteral("AIzaKeyTwo222")},
        {QStringLiteral("Duplicate"), QStringLiteral("AIzaKeyOne111")},
        {QStringLiteral("Backup"), QStringLiteral("AIzaKeyThree333")},
    };
    const QString serialized = mouse::SecretStore::serialize_keyring_pool(pool, 3);
    assert(serialized.startsWith(QLatin1Char('{')));
    int parsed_active = -1;
    const auto parsed = mouse::SecretStore::parse_keyring_pool(serialized, &parsed_active);
    assert(parsed.size() == 3);
    assert(parsed_active == 2);
    assert(parsed[0].label == QStringLiteral("Personal"));
    assert(parsed[1].label == QStringLiteral("Lab"));
    assert(parsed[2].label == QStringLiteral("Backup"));

    // .env multi-key parsing (single, comma/semicolon list, and numbered suffix ordering).
    TempDir tmp;
    const std::filesystem::path env_path = tmp.path / ".env";
    {
        std::ofstream ofs(env_path);
        ofs << "GEMINI_API_KEY=g-primary\n"
               "GEMINI_API_KEYS=\"g-list-1; g-primary, g-list-2\"\n"
               "GEMINI_API_KEY_2=g-num-2\n"
               "GEMINI_API_KEY_1=g-num-1\n"
               "GOOGLE_API_KEY=g-alt\n";
    }
    const QString env_raw = QString::fromUtf8(read_text(env_path));
    const auto env_keys = mouse::SecretStore::parse_env_file_for_named_keys(
        env_raw, {QStringLiteral("GEMINI_API_KEY"), QStringLiteral("GOOGLE_API_KEY")},
        {QStringLiteral("GEMINI_API_KEYS")});
    assert(env_keys.size() == 6);
    assert(env_keys[0] == QStringLiteral("g-primary"));
    assert(env_keys[1] == QStringLiteral("g-alt"));
    assert(env_keys[2] == QStringLiteral("g-list-1"));
    assert(env_keys[3] == QStringLiteral("g-list-2"));
    assert(env_keys[4] == QStringLiteral("g-num-1"));
    assert(env_keys[5] == QStringLiteral("g-num-2"));

    // Cooldown rotation temporarily demotes rate-limited keys cleanly.
    EnvVarGuard g1("GEMINI_API_KEY");
    EnvVarGuard g2("GOOGLE_API_KEY");
    EnvVarGuard g3("GEMINI_API_KEYS");
    EnvVarGuard g4("GOOGLE_API_KEYS");
    EnvVarGuard g5("GEMINI_API_KEY_1");
    EnvVarGuard g6("GEMINI_API_KEY_2");
    mouse::SecretStore::clear_rate_limits(mouse::ApiService::Gemini);

    const auto all_before = mouse::SecretStore::resolve_api_keys(
        mouse::ApiService::Gemini, {env_path}, false);
    assert(all_before.size() >= 6);
    const auto first_before = mouse::SecretStore::resolve_api_key(
        mouse::ApiService::Gemini, {env_path}, false);
    assert(first_before.value == QStringLiteral("g-primary"));

    mouse::SecretStore::report_key_rate_limited(
        mouse::ApiService::Gemini, QStringLiteral("g-primary"), 60);
    assert(mouse::SecretStore::is_key_rate_limited(
        mouse::ApiService::Gemini, QStringLiteral("g-primary")));
    assert(!mouse::SecretStore::is_key_rate_limited(
        mouse::ApiService::Gemini, QStringLiteral("g-alt")));

    const auto next_after = mouse::SecretStore::resolve_api_key(
        mouse::ApiService::Gemini, {env_path}, false);
    assert(next_after.value == QStringLiteral("g-alt"));

    const auto retry_list = mouse::SecretStore::resolve_api_key_values_for_retry(
        mouse::ApiService::Gemini, {env_path}, false);
    assert(!retry_list.empty());
    assert(retry_list.front() == QStringLiteral("g-alt"));
    assert(retry_list.back() == QStringLiteral("g-primary"));

    mouse::SecretStore::clear_rate_limits(mouse::ApiService::Gemini);
    assert(mouse::SecretStore::resolve_api_key(mouse::ApiService::Gemini, {env_path}, false)
               .value == QStringLiteral("g-primary"));
}

void test_openrouter_and_llm_precedence() {
    TempDir tmp;
    const std::filesystem::path env_path = tmp.path / ".env";
    {
        std::ofstream ofs(env_path);
        ofs << "GEMINI_API_KEY=AIzaDotEnv\n"
               "OPENROUTER_API_KEY=sk-or-v1-dotenv\n";
    }

    EnvVarGuard g1("OPENROUTER_API_KEY");
    EnvVarGuard g2("OPENROUTER_API_KEYS");
    EnvVarGuard g3("GEMINI_API_KEY");
    EnvVarGuard g4("GOOGLE_API_KEY");
    EnvVarGuard g5("GEMINI_API_KEYS");
    EnvVarGuard g6("GOOGLE_API_KEYS");
    EnvVarGuard g7("MOUSE_LLM_PROVIDER");
    mouse::SecretStore::clear_rate_limits(mouse::ApiService::OpenRouter);
    mouse::SecretStore::clear_rate_limits(mouse::ApiService::Gemini);

    // 1. Default priority in the same .env tier: Gemini is preferred over OpenRouter.
    const auto resolved_dotenv = mouse::SecretStore::resolve_llm_api_key({env_path}, false);
    assert(resolved_dotenv.service == mouse::ApiService::Gemini);
    assert(resolved_dotenv.secret.value == QStringLiteral("AIzaDotEnv"));

    // 2. If all Gemini keys in the same tier are rate-limited while OpenRouter is healthy, OpenRouter is chosen.
    for (const auto& entry :
         mouse::SecretStore::resolve_api_keys(mouse::ApiService::Gemini, {env_path}, false)) {
        mouse::SecretStore::report_key_rate_limited(mouse::ApiService::Gemini, entry.value, 60);
    }
    const auto resolved_failover = mouse::SecretStore::resolve_llm_api_key({env_path}, false);
    assert(resolved_failover.service == mouse::ApiService::OpenRouter);
    assert(resolved_failover.secret.value == QStringLiteral("sk-or-v1-dotenv"));
    mouse::SecretStore::clear_rate_limits(mouse::ApiService::Gemini);

    // 3. Environment variable API keys are ignored by the Qt app.
    qputenv("OPENROUTER_API_KEY", "sk-or-v1-env");
    qputenv("GEMINI_API_KEY", "AIzaFromEnv");
    const auto resolved_ignores_env = mouse::SecretStore::resolve_llm_api_key({env_path}, false);
    assert(resolved_ignores_env.service == mouse::ApiService::Gemini);
    assert(resolved_ignores_env.secret.value == QStringLiteral("AIzaDotEnv"));

    // 4. MOUSE_LLM_PROVIDER=openrouter still forces OpenRouter provider selection.
    qputenv("MOUSE_LLM_PROVIDER", "openrouter");
    const auto resolved_forced_or = mouse::SecretStore::resolve_llm_api_key({env_path}, false);
    assert(resolved_forced_or.service == mouse::ApiService::OpenRouter);
    assert(resolved_forced_or.secret.value == QStringLiteral("sk-or-v1-dotenv"));

    // 5. sk-or- key in GEMINI_API_KEY slot auto-detects as OpenRouter (from .env file).
    qunsetenv("OPENROUTER_API_KEY");
    qunsetenv("GEMINI_API_KEY");
    qunsetenv("MOUSE_LLM_PROVIDER");
    const std::filesystem::path prefix_env = tmp.path / "prefix.env";
    {
        std::ofstream ofs(prefix_env);
        ofs << "GEMINI_API_KEY=sk-or-v1-in-gemini-slot\n";
    }
    const auto resolved_prefix = mouse::SecretStore::resolve_llm_api_key({prefix_env}, false);
    assert(resolved_prefix.service == mouse::ApiService::OpenRouter);
    assert(resolved_prefix.secret.value == QStringLiteral("sk-or-v1-in-gemini-slot"));
}

int migrate_from_dotenv_cli(const std::filesystem::path& dotenv_path) {
    if (!std::filesystem::exists(dotenv_path)) {
        std::cerr << "Source .env not found: " << dotenv_path << "\n";
        return 2;
    }
    const QString text = QString::fromUtf8(read_text(dotenv_path));
    const auto parsed = mouse::SecretStore::parse_env_file_for_key(text);
    if (!parsed.has_value() || parsed->trimmed().isEmpty()) {
        std::cerr << "No GEMINI_API_KEY found in " << dotenv_path << "\n";
        return 3;
    }

    const auto save_res = mouse::SecretStore::save_gemini_api_key(*parsed, true);
    if (!save_res) {
        std::cerr << "Failed to store key: " << save_res.error().toStdString() << "\n";
        return 4;
    }
    assert(*save_res == mouse::SecretSource::OsKeyring);

    const auto readback = mouse::SecretStore::get_keyring_secret(
        QString::fromLatin1(mouse::SecretStore::kServiceName),
        QString::fromLatin1(mouse::SecretStore::kGeminiAccount));
    if (!readback || !readback->has_value()) {
        std::cerr << "Keyring readback verification failed\n";
        return 5;
    }
    const auto pool = mouse::SecretStore::parse_keyring_pool(**readback);
    assert(!pool.empty() && pool[0].value == parsed->trimmed());

    std::cout << "Migrated GEMINI_API_KEY to " << mouse::SecretStore::backend_name().toStdString()
              << " (" << mouse::SecretStore::mask_secret(*parsed).toStdString() << ")\n";
    return 0;
}

}  // namespace

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);
    if (argc == 3 && std::string(argv[1]) == "--migrate-from-dotenv") {
        return migrate_from_dotenv_cli(std::filesystem::path(argv[2]));
    }

    test_mask_secret();
    test_upsert_and_resolve_dotenv();
    test_named_openalex_and_s2_keys();
    test_multi_key_pool_and_rotation();
    test_openrouter_and_llm_precedence();
    std::cout << "secret_store_test: ALL PASSED\n";
    return 0;
}
