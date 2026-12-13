#include "gemini_client.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <cassert>
#include <cmath>
#include <iostream>
#include <vector>

namespace {

void test_parse_env_file_for_key() {
    assert(!mouse::GeminiClient::parse_env_file_for_key("# just a comment\nOTHER=123\n").has_value());

    const auto single_google = mouse::GeminiClient::parse_env_file_for_key(
        "GOOGLE_API_KEY='gkey-123' # comment\n");
    assert(single_google.has_value());
    assert(*single_google == QStringLiteral("gkey-123"));

    const auto exported = mouse::GeminiClient::parse_env_file_for_key(
        "  # leading comment\nexport GEMINI_API_KEY=\"gem-abc-999\"\nGOOGLE_API_KEY=ignored\n");
    assert(exported.has_value());
    assert(*exported == QStringLiteral("gem-abc-999"));

    // GEMINI_API_KEY takes precedence even if GOOGLE_API_KEY appears earlier.
    const auto priority = mouse::GeminiClient::parse_env_file_for_key(
        "GOOGLE_API_KEY=first-google\nGEMINI_API_KEY=second-gemini\n");
    assert(priority.has_value());
    assert(*priority == QStringLiteral("second-gemini"));
}

void test_redact_api_key() {
    const QString raw_err = QStringLiteral(
        "Error downloading https://generativelanguage.googleapis.com/v1beta/models/"
        "gemini-embedding-2:batchEmbedContents?key=AIzaSyDummySecret123&alt=json - Host unreachable "
        "(AIzaSyDummySecret123)");
    const QString redacted =
        mouse::GeminiClient::redact_api_key(raw_err, QStringLiteral("AIzaSyDummySecret123"));
    assert(!redacted.contains(QStringLiteral("AIzaSyDummySecret123")));
    assert(redacted.contains(QStringLiteral("key=REDACTED")));

    const QString api_json = QStringLiteral(
        R"({"error":{"code":400,"message":"API key not valid for ?key=secret999."}})");
    const QString err_msg = mouse::GeminiClient::extract_api_error_message(
        400, api_json.toUtf8(), QStringLiteral("Bad Request"), QStringLiteral("secret999"));
    assert(err_msg.contains(QStringLiteral("400")));
    assert(!err_msg.contains(QStringLiteral("secret999")));
    assert(err_msg.contains(QStringLiteral("REDACTED")));
}

void test_l2_normalize() {
    std::vector<float> zero{0.0f, 0.0f, 0.0f};
    assert(!mouse::GeminiClient::l2_normalize(zero));

    std::vector<float> empty;
    assert(!mouse::GeminiClient::l2_normalize(empty));

    std::vector<float> v{3.0f, 4.0f, 0.0f};
    assert(mouse::GeminiClient::l2_normalize(v));
    assert(std::abs(v[0] - 0.6f) < 1e-5f);
    assert(std::abs(v[1] - 0.8f) < 1e-5f);
    assert(std::abs(v[2] - 0.0f) < 1e-5f);
}

void test_understand_query_roundtrip() {
    const QByteArray req_body = mouse::GeminiClient::build_understand_query_body(
        QStringLiteral("hey where was that paper that showed true amplitude diffraction-stack weights for 3D waz rtm?"));
    const QJsonDocument req_doc = QJsonDocument::fromJson(req_body);
    assert(req_doc.isObject());
    assert(req_doc.object()
               .value(QStringLiteral("generationConfig"))
               .toObject()
               .value(QStringLiteral("responseMimeType"))
               .toString() == QStringLiteral("application/json"));

    const QByteArray resp_plain = R"json({
        "candidates": [{
            "content": {
                "parts": [{
                    "text": "{\"semantic_query\":\"true amplitude diffraction-stack weights for 3D wide-azimuth reverse time migration WAZ RTM\",\"lexical_terms\":[\"diffraction-stack\",\"true amplitude\",\"WAZ\",\"RTM\",\"RTM\"],\"filters\":{\"author\":null,\"year_min\":2005,\"year_max\":2020,\"venue\":\"Geophysics\"}}"
                }]
            }
        }]
    })json";
    const auto parsed = mouse::GeminiClient::parse_understand_query_response(
        resp_plain, QStringLiteral("fallback"));
    assert(parsed.has_value());
    assert(parsed->used_llm);
    assert(parsed->semantic_query.contains(QStringLiteral("wide-azimuth")));
    assert(parsed->lexical_terms.size() == 4);
    assert(!parsed->filters.author.has_value());
    assert(parsed->filters.year_min == 2005);
    assert(parsed->filters.year_max == 2020);
    assert(parsed->filters.venue == QStringLiteral("Geophysics"));

    const QByteArray resp_fenced = R"json({
        "candidates": [{
            "content": {
                "parts": [{
                    "text": "```json\n{\"semantic_query\":\"\",\"lexical_terms\":[\"x\",\"wavefield\"],\"filters\":{\"author\":\"Wapenaar\",\"year_min\":2025,\"year_max\":2015}}\n```"
                }]
            }
        }]
    })json";
    const auto parsed2 = mouse::GeminiClient::parse_understand_query_response(
        resp_fenced, QStringLiteral("my original fallback question"));
    assert(parsed2.has_value());
    assert(parsed2->semantic_query == QStringLiteral("my original fallback question"));
    // Single-char lexical term "x" filtered out.
    assert(parsed2->lexical_terms.size() == 1);
    assert(parsed2->lexical_terms[0] == QStringLiteral("wavefield"));
    assert(parsed2->filters.author == QStringLiteral("Wapenaar"));
    // Swapped year bounds normalized.
    assert(parsed2->filters.year_min == 2015);
    assert(parsed2->filters.year_max == 2025);

    const auto bad = mouse::GeminiClient::parse_understand_query_response(
        QByteArrayLiteral("{not json"), QStringLiteral("q"));
    assert(!bad.has_value());
}

void test_embed_batch_roundtrip() {
    const QByteArray body = mouse::GeminiClient::build_embed_batch_body(
        {QStringLiteral("first query"), QStringLiteral("second query")}, 4);
    const QJsonDocument req_doc = QJsonDocument::fromJson(body);
    assert(req_doc.isObject());
    const QJsonArray requests = req_doc.object().value(QStringLiteral("requests")).toArray();
    assert(requests.size() == 2);
    assert(requests.at(0).toObject().value(QStringLiteral("taskType")).toString() ==
           QStringLiteral("RETRIEVAL_QUERY"));
    assert(requests.at(0).toObject().value(QStringLiteral("outputDimensionality")).toInt() == 4);

    const QByteArray resp = R"json({
        "embeddings": [
            {"values": [3.0, 4.0, 0.0, 0.0]},
            {"values": [0.0, 0.0, 5.0, 12.0]}
        ]
    })json";
    const auto vecs = mouse::GeminiClient::parse_embed_batch_response(resp, 2, 4);
    assert(vecs.has_value());
    assert(vecs->size() == 2);
    assert(std::abs((*vecs)[0][0] - 0.6f) < 1e-5f);
    assert(std::abs((*vecs)[1][2] - (5.0f / 13.0f)) < 1e-5f);

    const QByteArray single_resp = R"json({"embedding": {"values": [1.0, 1.0, 1.0, 1.0]}})json";
    const auto single_vecs = mouse::GeminiClient::parse_embed_batch_response(single_resp, 1, 4);
    assert(single_vecs.has_value());
    assert(single_vecs->size() == 1);
    assert(std::abs((*single_vecs)[0][0] - 0.5f) < 1e-5f);

    const auto bad_dim = mouse::GeminiClient::parse_embed_batch_response(resp, 2, 768);
    assert(!bad_dim.has_value());
}

void test_synthesize_answer_roundtrip() {
    std::vector<mouse::AiCandidateSummary> cands{
        {QStringLiteral("doc-1"), QStringLiteral("True-amplitude WAZ RTM"),
         QStringLiteral("Y. Zhang"), 2007, QStringLiteral("Geophysics"),
         QStringLiteral("We derive true-amplitude diffraction-stack weights for 3D WAZ RTM."), 0.92},
    };
    const QByteArray req = mouse::GeminiClient::build_synthesize_answer_body(
        QStringLiteral("true amplitude diffraction-stack weights for 3D waz rtm"), cands);
    assert(req.contains("doc-1"));
    assert(req.contains("diffraction-stack weights"));

    const QByteArray resp = R"json({
        "candidates": [{
            "content": {
                "parts": [{
                    "text": "{\"answer\":\"[1] derives true-amplitude diffraction-stack weights for 3D wide-azimuth RTM.\",\"best_doc_ids\":[\"doc-1\"],\"reasons\":{\"doc-1\":\"Explicitly formulates diffraction-stack true-amplitude weights for 3D WAZ RTM.\"}}"
                }]
            }
        }]
    })json";
    const auto parsed = mouse::GeminiClient::parse_synthesize_answer_response(resp);
    assert(parsed.has_value());
    assert(parsed->answer_text.contains(QStringLiteral("[1]")));
    assert(parsed->best_doc_ids.size() == 1);
    assert(parsed->best_doc_ids[0] == QStringLiteral("doc-1"));
    assert(parsed->reasons.contains("doc-1"));
}

void test_doi_search_grounding_roundtrip() {
    const QByteArray req = mouse::GeminiClient::build_doi_search_grounding_body(
        QStringLiteral("10.1137/1.9781611979312.11"));
    const QJsonDocument req_doc = QJsonDocument::fromJson(req);
    assert(req_doc.isObject());
    const QJsonObject req_obj = req_doc.object();
    assert(!req_obj.contains(QStringLiteral("generationConfig")));
    const QJsonArray tools = req_obj.value(QStringLiteral("tools")).toArray();
    assert(tools.size() == 1);
    assert(tools.at(0).toObject().contains(QStringLiteral("google_search")));

    const QByteArray resp_siam = R"json({
        "candidates": [{
            "content": {
                "parts": [{
                    "text": "```json\n{\n  \"found\": true,\n  \"title\": \"The Seismic Inverse Problem as a Sequence of Before Stack Migrations\",\n  \"authors\": [{\"first_name\": \"Patrick\", \"last_name\": \"Lailly\"}],\n  \"publication_date\": \"1983\",\n  \"year\": 1983,\n  \"venue\": \"Conference on Inverse Scattering: Theory and Application\",\n  \"publisher\": \"SIAM\",\n  \"doi\": \"10.1137/1.9781611979312\",\n  \"arxiv_id\": null,\n  \"author_keywords\": [],\n  \"abstract_text\": null\n}\n```"
                }]
            }
        }]
    })json";
    const auto parsed = mouse::GeminiClient::parse_doi_search_grounding_response(
        resp_siam, QStringLiteral("10.1137/1.9781611979312.11"));
    assert(parsed.has_value());
    assert(parsed->has_value());
    assert((*parsed)->title ==
           QStringLiteral("The Seismic Inverse Problem as a Sequence of Before Stack Migrations"));
    assert((*parsed)->doi == QStringLiteral("10.1137/1.9781611979312.11"));
    assert((*parsed)->year == 1983);
    assert((*parsed)->publisher == QStringLiteral("SIAM"));
    assert((*parsed)->source_name == QStringLiteral("Gemini (Google Search)"));
    assert((*parsed)->authors.size() == 1);
    assert((*parsed)->authors[0].last_name == QStringLiteral("Lailly"));

    const QByteArray resp_not_found = R"json({
        "candidates": [{"content": {"parts": [{"text": "{\"found\": false}"}]}}]
    })json";
    const auto not_found = mouse::GeminiClient::parse_doi_search_grounding_response(
        resp_not_found, QStringLiteral("10.1137/1.9781611979312.11"));
    assert(not_found.has_value() && !not_found->has_value());

    const QByteArray resp_wrong_doi = R"json({
        "candidates": [{"content": {"parts": [{"text": "{\"found\": true, \"title\": \"Other Paper\", \"doi\": \"10.1000/other\"}"}]}}]
    })json";
    const auto wrong = mouse::GeminiClient::parse_doi_search_grounding_response(
        resp_wrong_doi, QStringLiteral("10.1137/1.9781611979312.11"));
    assert(wrong.has_value() && !wrong->has_value());

    const QByteArray resp_no_parts = R"json({
        "candidates": [{"finishReason": "STOP", "content": {}}]
    })json";
    const auto no_parts = mouse::GeminiClient::parse_doi_search_grounding_response(
        resp_no_parts, QStringLiteral("10.1137/1.9781611979312.11"));
    assert(!no_parts.has_value());
    assert(no_parts.error().contains(QStringLiteral("finishReason=STOP")));
}

void test_rate_limit_detection() {
    assert(mouse::GeminiClient::is_rate_limit_or_quota_error(429, QByteArray{}));
    assert(mouse::GeminiClient::is_rate_limit_or_quota_error(
        403, QByteArrayLiteral(R"({"error":{"status":"RESOURCE_EXHAUSTED","message":"Quota exceeded"}})")));
    assert(mouse::GeminiClient::is_rate_limit_or_quota_error(
        400, QByteArrayLiteral(R"({"error":{"message":"Rate limit reached for requests"}})")));
    assert(!mouse::GeminiClient::is_rate_limit_or_quota_error(
        400, QByteArrayLiteral(R"({"error":{"status":"INVALID_ARGUMENT","message":"Bad request"}})")));
    assert(mouse::GeminiClient::is_rate_limit_or_quota_error(402, QByteArray{}));
}

void test_openrouter_support() {
    assert(mouse::GeminiClient::detect_provider_for_key(QStringLiteral("sk-or-v1-abc")) ==
           mouse::LlmProvider::OpenRouter);
    assert(mouse::GeminiClient::detect_provider_for_key(QStringLiteral("AIzaSy123")) ==
           mouse::LlmProvider::Gemini);

    const QString bearer_redacted = mouse::GeminiClient::redact_api_key(
        QStringLiteral("Authorization: Bearer sk-or-v1-secret123 failed"),
        QStringLiteral("sk-or-v1-secret123"));
    assert(!bearer_redacted.contains(QStringLiteral("sk-or-v1-secret123")));
    assert(bearer_redacted.contains(QStringLiteral("Bearer REDACTED")));

    const QString or_err = mouse::GeminiClient::extract_api_error_message(
        401, QByteArrayLiteral(R"({"error":{"message":"Invalid token"}})"),
        QStringLiteral("Unauthorized"), QStringLiteral("sk-or-v1-secret123"),
        mouse::LlmProvider::OpenRouter);
    assert(or_err.contains(QStringLiteral("OpenRouter API error (401)")));

    // Understand query builder + OpenRouter chat completion response
    const QByteArray uq_req = mouse::GeminiClient::build_openrouter_understand_query_body(
        QStringLiteral("reverse time migration"));
    const QJsonDocument uq_doc = QJsonDocument::fromJson(uq_req);
    assert(uq_doc.object().value(QStringLiteral("model")).toString() ==
           QStringLiteral("google/gemini-2.5-flash-lite"));
    assert(uq_doc.object()
               .value(QStringLiteral("response_format"))
               .toObject()
               .value(QStringLiteral("type"))
               .toString() == QStringLiteral("json_object"));

    const QByteArray uq_resp = R"json({
        "choices": [{
            "message": {
                "content": "{\"semantic_query\": \"reverse time migration RTM\", \"lexical_terms\": [\"RTM\", \"migration\"], \"filters\": {\"author\": null, \"year_min\": 2010, \"year_max\": null, \"venue\": null}}"
            }
        }]
    })json";
    const auto uq_parsed = mouse::GeminiClient::parse_understand_query_response(
        uq_resp, QStringLiteral("rtm"));
    assert(uq_parsed.has_value());
    assert(uq_parsed->semantic_query == QStringLiteral("reverse time migration RTM"));
    assert(uq_parsed->filters.year_min == 2010);

    // OpenRouter embeddings builder + out-of-order response sorted by index
    const QByteArray emb_req = mouse::GeminiClient::build_openrouter_embed_batch_body(
        {QStringLiteral("first"), QStringLiteral("second")},
        QStringLiteral("google/gemini-embedding-2"), 4);
    const QJsonDocument emb_doc = QJsonDocument::fromJson(emb_req);
    assert(emb_doc.object().value(QStringLiteral("dimensions")).toInt() == 4);
    assert(emb_doc.object().value(QStringLiteral("input")).toArray().size() == 2);

    const QByteArray emb_resp = R"json({
        "object": "list",
        "data": [
            {"index": 1, "embedding": [0.0, 3.0, 4.0, 0.0]},
            {"index": 0, "embedding": [3.0, 4.0, 0.0, 0.0]}
        ]
    })json";
    const auto emb_parsed = mouse::GeminiClient::parse_embed_batch_response(emb_resp, 2, 4);
    assert(emb_parsed.has_value() && emb_parsed->size() == 2);
    assert(std::abs((*emb_parsed)[0][0] - 0.6f) < 1e-4f);
    assert(std::abs((*emb_parsed)[1][1] - 0.6f) < 1e-4f);

    // Synthesize answer OpenRouter builder + response
    const QByteArray synth_req = mouse::GeminiClient::build_openrouter_synthesize_answer_body(
        QStringLiteral("rtm"),
        {mouse::AiCandidateSummary{QStringLiteral("d1"), QStringLiteral("RTM Paper"),
                                   QStringLiteral("Baysal"), 1983, QStringLiteral("Geophysics"),
                                   QStringLiteral("Excerpt"), 0.9}});
    assert(!synth_req.isEmpty());
    const QByteArray synth_resp = R"json({
        "choices": [{
            "message": {
                "content": [
                    {"type": "text", "text": "{\"answer\": \"See [1].\", \"best_doc_ids\": [\"d1\"], \"reasons\": {\"d1\": \"Covers RTM.\"}}"}
                ]
            }
        }]
    })json";
    const auto synth_parsed = mouse::GeminiClient::parse_synthesize_answer_response(synth_resp);
    assert(synth_parsed.has_value());
    assert(synth_parsed->answer_text == QStringLiteral("See [1]."));
    assert(synth_parsed->best_doc_ids.size() == 1);

    // Web search DOI grounding OpenRouter builder + response
    const QByteArray doi_req = mouse::GeminiClient::build_openrouter_doi_search_grounding_body(
        QStringLiteral("10.1190/test"));
    const QJsonDocument doi_doc = QJsonDocument::fromJson(doi_req);
    assert(doi_doc.object().value(QStringLiteral("plugins")).toArray().size() == 1);

    const QByteArray doi_resp = R"json({
        "choices": [{
            "message": {
                "content": "```json\n{\"found\": true, \"title\": \"Reverse Time Migration\", \"authors\": [{\"first_name\": \"Edip\", \"last_name\": \"Baysal\"}], \"year\": 1983, \"doi\": \"10.1190/test\"}\n```"
            }
        }]
    })json";
    const auto doi_parsed = mouse::GeminiClient::parse_doi_search_grounding_response(
        doi_resp, QStringLiteral("10.1190/test"));
    assert(doi_parsed.has_value() && doi_parsed->has_value());
    assert((*doi_parsed)->source_name == QStringLiteral("OpenRouter (Web Search)"));
    assert((*doi_parsed)->year == 1983);
}

}  // namespace

int main() {
    test_parse_env_file_for_key();
    test_redact_api_key();
    test_l2_normalize();
    test_understand_query_roundtrip();
    test_embed_batch_roundtrip();
    test_synthesize_answer_roundtrip();
    test_doi_search_grounding_roundtrip();
    test_rate_limit_detection();
    test_openrouter_support();
    std::cout << "gemini_client_test: ALL PASSED\n";
    return 0;
}
