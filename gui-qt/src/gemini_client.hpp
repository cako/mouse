#pragma once

#include "crossref.hpp"

#include <QByteArray>
#include <QObject>
#include <QPointer>
#include <QString>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

class QNetworkAccessManager;
class QNetworkReply;

namespace mouse {

/// Supported LLM / embedding API providers.
enum class LlmProvider {
    Gemini,
    OpenRouter,
};

/// Resolved LLM credential pairing a provider with its API key.
struct LlmCredential {
    LlmProvider provider = LlmProvider::Gemini;
    QString api_key;
};

/// Structured metadata filters inferred from a natural-language user question.
struct AiQueryFilter {
    std::optional<QString> author;
    std::optional<int> year_min;
    std::optional<int> year_max;
    std::optional<QString> venue;
};

/// Result of LLM query understanding (expanded semantic query + lexical terms + filters).
struct AiQueryUnderstanding {
    QString semantic_query;
    std::vector<QString> lexical_terms;
    AiQueryFilter filters;
    bool used_llm = false;
};

/// Lightweight candidate summary sent to the LLM for answer synthesis / top-pick rationale.
struct AiCandidateSummary {
    QString doc_id;
    QString title;
    QString authors;
    std::optional<int> year;
    QString venue;
    QString excerpt;
    double score = 0.0;
};

/// Grounded answer + per-paper rationales synthesized from top hybrid search candidates.
struct AiAnswerSynthesis {
    QString answer_text;
    std::vector<QString> best_doc_ids;
    std::unordered_map<std::string, QString> reasons;
};

/// Async LLM / embedding API client (supports direct Google Gemini and OpenRouter)
/// for natural-language query understanding, embeddings, synthesis, and web-grounded DOI lookup.
class GeminiClient final : public QObject {
    Q_OBJECT

public:
    static constexpr const char* kEmbeddingModelId = "gemini-embedding-2";
    static constexpr const char* kEmbeddingModelResource = "models/gemini-embedding-2";
    static constexpr int kEmbeddingDim = 768;
    static constexpr const char* kDefaultLlmModel = "gemini-flash-lite-latest";
    static constexpr const char* kGroundedSearchModel = "gemini-flash-latest";
    static constexpr const char* kApiBaseUrl = "https://generativelanguage.googleapis.com/v1beta";

    static constexpr const char* kOpenRouterApiBaseUrl = "https://openrouter.ai/api/v1";
    static constexpr const char* kOpenRouterDefaultLlmModel = "google/gemini-2.5-flash-lite";
    static constexpr const char* kOpenRouterGroundedSearchModel = "google/gemini-2.5-flash";
    static constexpr const char* kOpenRouterEmbeddingModel = "google/gemini-embedding-2";
    static constexpr const char* kOpenRouterEmbeddingFallbackModel =
        "google/gemini-embedding-2-preview";

    explicit GeminiClient(QObject* parent = nullptr);
    ~GeminiClient() override;

    /// Aborts all in-flight HTTP requests and ignores their completions.
    void cancel_all();

    /// Returns `LlmProvider::OpenRouter` when `api_key` starts with `"sk-or-"`, else `LlmProvider::Gemini`.
    [[nodiscard]] static LlmProvider detect_provider_for_key(const QString& api_key);

    /// Discovers the highest-priority LLM credential (OpenRouter or Gemini) from env, keyring, or `.env`.
    [[nodiscard]] static std::optional<LlmCredential> discover_llm_credential(
        const std::vector<std::filesystem::path>& extra_env_files = {});

    /// Discovers an LLM API key (OpenRouter or Gemini) from env, keyring, or `.env` files.
    [[nodiscard]] static std::optional<QString> discover_api_key(
        const std::vector<std::filesystem::path>& extra_env_files = {});

    /// Parses `.env` file text for `GEMINI_API_KEY` (preferred) or `GOOGLE_API_KEY`.
    [[nodiscard]] static std::optional<QString> parse_env_file_for_key(std::string_view content);

    /// Redacts `key=...` URL query parameters, `Bearer ...` tokens, and any literal `api_key` occurrences.
    [[nodiscard]] static QString redact_api_key(const QString& text, const QString& api_key = {});

    /// Normalizes a vector in-place to unit L2 norm; returns false if empty, non-finite, or zero.
    [[nodiscard]] static bool l2_normalize(std::vector<float>& vec);

    /// Builds the Gemini `generateContent` JSON body for query understanding / acronym expansion.
    [[nodiscard]] static QByteArray build_understand_query_body(const QString& raw_query);

    /// Builds the OpenRouter `/chat/completions` JSON body for query understanding.
    [[nodiscard]] static QByteArray build_openrouter_understand_query_body(
        const QString& raw_query,
        const QString& model = QString::fromUtf8(kOpenRouterDefaultLlmModel));

    /// Parses a Gemini `generateContent` or OpenRouter `/chat/completions` response from `understand_query`.
    [[nodiscard]] static std::expected<AiQueryUnderstanding, QString>
    parse_understand_query_response(const QByteArray& body, const QString& fallback_raw_query);

    /// Builds a Gemini `:batchEmbedContents` JSON body (`RETRIEVAL_QUERY`) for 1 or more query strings.
    [[nodiscard]] static QByteArray build_embed_batch_body(const std::vector<QString>& texts,
                                                           int output_dim = kEmbeddingDim);

    /// Builds an OpenRouter `/embeddings` JSON body for 1 or more query strings.
    [[nodiscard]] static QByteArray build_openrouter_embed_batch_body(
        const std::vector<QString>& texts,
        const QString& model = QString::fromUtf8(kOpenRouterEmbeddingModel),
        int output_dim = kEmbeddingDim);

    /// Parses Gemini (`embeddings`/`embedding`) or OpenRouter (`data[]`) embedding JSON and L2-normalizes each vector.
    [[nodiscard]] static std::expected<std::vector<std::vector<float>>, QString>
    parse_embed_batch_response(const QByteArray& body,
                               int expected_count,
                               int expected_dim = kEmbeddingDim);

    /// Builds the Gemini `generateContent` JSON body for grounded answer synthesis over top candidates.
    [[nodiscard]] static QByteArray build_synthesize_answer_body(
        const QString& raw_query,
        const std::vector<AiCandidateSummary>& candidates);

    /// Builds the OpenRouter `/chat/completions` JSON body for grounded answer synthesis.
    [[nodiscard]] static QByteArray build_openrouter_synthesize_answer_body(
        const QString& raw_query,
        const std::vector<AiCandidateSummary>& candidates,
        const QString& model = QString::fromUtf8(kOpenRouterDefaultLlmModel));

    /// Parses a Gemini or OpenRouter response from `synthesize_answer`.
    [[nodiscard]] static std::expected<AiAnswerSynthesis, QString>
    parse_synthesize_answer_response(const QByteArray& body);

    /// Extracts and redacts an API error message from HTTP status + response payload.
    [[nodiscard]] static QString extract_api_error_message(
        int http_status,
        const QByteArray& body,
        const QString& fallback,
        const QString& api_key = {},
        LlmProvider provider = LlmProvider::Gemini);

    /// Returns true if an HTTP status + error JSON indicates rate-limit/quota/credit exhaustion.
    [[nodiscard]] static bool is_rate_limit_or_quota_error(int http_status,
                                                            const QByteArray& body);

    /// Builds the Gemini `generateContent` JSON body with `tools: [{ "google_search": {} }]` for DOI lookup.
    [[nodiscard]] static QByteArray build_doi_search_grounding_body(
        const QString& doi,
        const QString& title_hint = {},
        const QString& author_hint = {});

    /// Builds the OpenRouter `/chat/completions` JSON body with web search plugin for DOI lookup.
    [[nodiscard]] static QByteArray build_openrouter_doi_search_grounding_body(
        const QString& doi,
        const QString& title_hint = {},
        const QString& author_hint = {},
        const QString& model = QString::fromUtf8(kOpenRouterGroundedSearchModel));

    /// Parses a Gemini Search Grounding or OpenRouter Web Search response into `std::optional<CrossRefWork>`.
    [[nodiscard]] static std::expected<std::optional<CrossRefWork>, QString>
    parse_doi_search_grounding_response(const QByteArray& body, const QString& expected_doi);

    /// Async Step 1: parse natural-language query into semantic phrasing, lexical terms, & filters.
    void understand_query(
        const QString& api_key,
        const QString& raw_query,
        std::function<void(std::expected<AiQueryUnderstanding, QString>)> callback);
    void understand_query(
        LlmProvider provider,
        const QString& api_key,
        const QString& raw_query,
        std::function<void(std::expected<AiQueryUnderstanding, QString>)> callback);

    /// Async Step 2: compute 768-d `RETRIEVAL_QUERY` embeddings via `gemini-embedding-2`.
    void embed_queries(
        const QString& api_key,
        const std::vector<QString>& texts,
        std::function<void(std::expected<std::vector<std::vector<float>>, QString>)> callback);
    void embed_queries(
        LlmProvider provider,
        const QString& api_key,
        const std::vector<QString>& texts,
        std::function<void(std::expected<std::vector<std::vector<float>>, QString>)> callback);

    /// Async Step 3: synthesize a concise grounded answer and per-paper match reasons.
    void synthesize_answer(
        const QString& api_key,
        const QString& raw_query,
        const std::vector<AiCandidateSummary>& candidates,
        std::function<void(std::expected<AiAnswerSynthesis, QString>)> callback);
    void synthesize_answer(
        LlmProvider provider,
        const QString& api_key,
        const QString& raw_query,
        const std::vector<AiCandidateSummary>& candidates,
        std::function<void(std::expected<AiAnswerSynthesis, QString>)> callback);

    /// Validates an API key (Gemini `GET models/gemini-embedding-2` or OpenRouter `GET /key`).
    void test_api_key(const QString& api_key,
                      std::function<void(std::expected<QString, QString>)> callback);
    void test_api_key(LlmProvider provider,
                      const QString& api_key,
                      std::function<void(std::expected<QString, QString>)> callback);

    /// Async DOI metadata lookup using Gemini Search Grounding or OpenRouter Web Search.
    void lookup_doi_with_search(
        const QString& api_key,
        const QString& doi,
        const QString& title_hint,
        const QString& author_hint,
        std::function<void(std::expected<std::optional<CrossRefWork>, QString>)> callback);
    void lookup_doi_with_search(
        LlmProvider provider,
        const QString& api_key,
        const QString& doi,
        const QString& title_hint,
        const QString& author_hint,
        std::function<void(std::expected<std::optional<CrossRefWork>, QString>)> callback);

private:
    void dispatch_understand_query(
        LlmProvider provider,
        std::vector<QString> tried_keys,
        const QString& current_key,
        const QString& raw_query,
        std::function<void(std::expected<AiQueryUnderstanding, QString>)> callback);
    void dispatch_embed_queries(
        LlmProvider provider,
        std::vector<QString> tried_keys,
        const QString& current_key,
        const std::vector<QString>& texts,
        const QString& openrouter_model,
        bool allow_openrouter_fallback,
        std::function<void(std::expected<std::vector<std::vector<float>>, QString>)> callback);
    void dispatch_synthesize_answer(
        LlmProvider provider,
        std::vector<QString> tried_keys,
        const QString& current_key,
        const QString& raw_query,
        const std::vector<AiCandidateSummary>& candidates,
        std::function<void(std::expected<AiAnswerSynthesis, QString>)> callback);
    void dispatch_doi_search_grounding(
        LlmProvider provider,
        std::vector<QString> tried_keys,
        const QString& current_key,
        const QString& expected_doi,
        const QByteArray& body,
        const QString& model,
        bool allow_fallback_model,
        std::function<void(std::expected<std::optional<CrossRefWork>, QString>)> callback);
    [[nodiscard]] static std::optional<QString> pick_next_untried_key(
        LlmProvider provider,
        const std::vector<QString>& tried_keys);
    void track_reply(QNetworkReply* reply);
    void untrack_reply(QNetworkReply* reply);

    QNetworkAccessManager* nam_ = nullptr;
    std::vector<QPointer<QNetworkReply>> active_replies_;
};

}  // namespace mouse
