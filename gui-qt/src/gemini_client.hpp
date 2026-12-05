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

/// Async Gemini API client for natural-language query understanding, embeddings, and synthesis.
class GeminiClient final : public QObject {
    Q_OBJECT

public:
    static constexpr const char* kEmbeddingModelId = "gemini-embedding-2";
    static constexpr const char* kEmbeddingModelResource = "models/gemini-embedding-2";
    static constexpr int kEmbeddingDim = 768;
    static constexpr const char* kDefaultLlmModel = "gemini-flash-lite-latest";
    static constexpr const char* kGroundedSearchModel = "gemini-flash-latest";
    static constexpr const char* kApiBaseUrl = "https://generativelanguage.googleapis.com/v1beta";

    explicit GeminiClient(QObject* parent = nullptr);
    ~GeminiClient() override;

    /// Aborts all in-flight HTTP requests and ignores their completions.
    void cancel_all();

    /// Discovers a Gemini API key from env (`GEMINI_API_KEY` / `GOOGLE_API_KEY`) or `.env` files.
    [[nodiscard]] static std::optional<QString> discover_api_key(
        const std::vector<std::filesystem::path>& extra_env_files = {});

    /// Parses `.env` file text for `GEMINI_API_KEY` (preferred) or `GOOGLE_API_KEY`.
    [[nodiscard]] static std::optional<QString> parse_env_file_for_key(std::string_view content);

    /// Redacts `key=...` URL query parameters and any literal `api_key` occurrences.
    [[nodiscard]] static QString redact_api_key(const QString& text, const QString& api_key = {});

    /// Normalizes a vector in-place to unit L2 norm; returns false if empty, non-finite, or zero.
    [[nodiscard]] static bool l2_normalize(std::vector<float>& vec);

    /// Builds the `generateContent` JSON body for query understanding / acronym expansion.
    [[nodiscard]] static QByteArray build_understand_query_body(const QString& raw_query);

    /// Parses a Gemini `generateContent` response from `understand_query`.
    [[nodiscard]] static std::expected<AiQueryUnderstanding, QString>
    parse_understand_query_response(const QByteArray& body, const QString& fallback_raw_query);

    /// Builds a `:batchEmbedContents` JSON body (`RETRIEVAL_QUERY`) for 1 or more query strings.
    [[nodiscard]] static QByteArray build_embed_batch_body(const std::vector<QString>& texts,
                                                           int output_dim = kEmbeddingDim);

    /// Parses `:batchEmbedContents` (or `:embedContent`) JSON and L2-normalizes each vector.
    [[nodiscard]] static std::expected<std::vector<std::vector<float>>, QString>
    parse_embed_batch_response(const QByteArray& body,
                               int expected_count,
                               int expected_dim = kEmbeddingDim);

    /// Builds the `generateContent` JSON body for grounded answer synthesis over top candidates.
    [[nodiscard]] static QByteArray build_synthesize_answer_body(
        const QString& raw_query,
        const std::vector<AiCandidateSummary>& candidates);

    /// Parses a Gemini `generateContent` response from `synthesize_answer`.
    [[nodiscard]] static std::expected<AiAnswerSynthesis, QString>
    parse_synthesize_answer_response(const QByteArray& body);

    /// Extracts and redacts an API error message from HTTP status + response payload.
    [[nodiscard]] static QString extract_api_error_message(int http_status,
                                                           const QByteArray& body,
                                                           const QString& fallback,
                                                           const QString& api_key = {});

    /// Returns true if an HTTP status + Gemini error JSON indicates rate-limit/quota exhaustion.
    [[nodiscard]] static bool is_rate_limit_or_quota_error(int http_status,
                                                            const QByteArray& body);

    /// Builds the `generateContent` JSON body with `tools: [{ "google_search": {} }]` for DOI lookup.
    [[nodiscard]] static QByteArray build_doi_search_grounding_body(
        const QString& doi,
        const QString& title_hint = {},
        const QString& author_hint = {});

    /// Parses a Gemini Search Grounding response into `std::optional<CrossRefWork>`.
    [[nodiscard]] static std::expected<std::optional<CrossRefWork>, QString>
    parse_doi_search_grounding_response(const QByteArray& body, const QString& expected_doi);

    /// Async Step 1: parse natural-language query into semantic phrasing, lexical terms, & filters.
    void understand_query(
        const QString& api_key,
        const QString& raw_query,
        std::function<void(std::expected<AiQueryUnderstanding, QString>)> callback);

    /// Async Step 2: compute 768-d `RETRIEVAL_QUERY` embeddings via `models/gemini-embedding-2`.
    void embed_queries(
        const QString& api_key,
        const std::vector<QString>& texts,
        std::function<void(std::expected<std::vector<std::vector<float>>, QString>)> callback);

    /// Async Step 3: synthesize a concise grounded answer and per-paper match reasons.
    void synthesize_answer(
        const QString& api_key,
        const QString& raw_query,
        const std::vector<AiCandidateSummary>& candidates,
        std::function<void(std::expected<AiAnswerSynthesis, QString>)> callback);

    /// Validates an API key using a lightweight GET on `models/gemini-embedding-2` (0 token cost).
    void test_api_key(const QString& api_key,
                      std::function<void(std::expected<QString, QString>)> callback);

    /// Async DOI metadata lookup using Gemini with official Google Search Grounding.
    void lookup_doi_with_search(
        const QString& api_key,
        const QString& doi,
        const QString& title_hint,
        const QString& author_hint,
        std::function<void(std::expected<std::optional<CrossRefWork>, QString>)> callback);

private:
    void dispatch_understand_query(
        std::vector<QString> tried_keys,
        const QString& current_key,
        const QString& raw_query,
        std::function<void(std::expected<AiQueryUnderstanding, QString>)> callback);
    void dispatch_embed_queries(
        std::vector<QString> tried_keys,
        const QString& current_key,
        const std::vector<QString>& texts,
        std::function<void(std::expected<std::vector<std::vector<float>>, QString>)> callback);
    void dispatch_synthesize_answer(
        std::vector<QString> tried_keys,
        const QString& current_key,
        const QString& raw_query,
        const std::vector<AiCandidateSummary>& candidates,
        std::function<void(std::expected<AiAnswerSynthesis, QString>)> callback);
    void dispatch_doi_search_grounding(
        std::vector<QString> tried_keys,
        const QString& current_key,
        const QString& expected_doi,
        const QByteArray& body,
        const QString& model,
        bool allow_fallback_model,
        std::function<void(std::expected<std::optional<CrossRefWork>, QString>)> callback);
    [[nodiscard]] static std::optional<QString> pick_next_untried_gemini_key(
        const std::vector<QString>& tried_keys);
    void track_reply(QNetworkReply* reply);
    void untrack_reply(QNetworkReply* reply);

    QNetworkAccessManager* nam_ = nullptr;
    std::vector<QPointer<QNetworkReply>> active_replies_;
};

}  // namespace mouse
