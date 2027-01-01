#include "gemini_client.hpp"
#include "secret_store.hpp"
#include "settings.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QUrl>
#include <QUrlQuery>
#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace mouse {

namespace {

[[nodiscard]] QString strip_code_fences(const QString& raw) {
    QString trimmed = raw.trimmed();
    if (!trimmed.startsWith(QStringLiteral("```"))) {
        return trimmed;
    }
    const qsizetype first_nl = trimmed.indexOf(QLatin1Char('\n'));
    if (first_nl < 0) {
        return trimmed;
    }
    QString inner = trimmed.mid(first_nl + 1);
    const qsizetype last_fence = inner.lastIndexOf(QStringLiteral("```"));
    if (last_fence >= 0) {
        inner = inner.left(last_fence);
    }
    return inner.trimmed();
}

[[nodiscard]] std::optional<QString> extract_balanced_json_object(const QString& raw) {
    const QString stripped = strip_code_fences(raw);
    const qsizetype start = stripped.indexOf(QLatin1Char('{'));
    if (start < 0) {
        return std::nullopt;
    }

    int depth = 0;
    bool in_string = false;
    bool escaped = false;
    for (qsizetype i = start; i < stripped.size(); ++i) {
        const QChar ch = stripped.at(i);
        if (in_string) {
            if (escaped) {
                escaped = false;
                continue;
            }
            if (ch == QLatin1Char('\\')) {
                escaped = true;
            } else if (ch == QLatin1Char('"')) {
                in_string = false;
            }
            continue;
        }
        if (ch == QLatin1Char('"')) {
            in_string = true;
        } else if (ch == QLatin1Char('{')) {
            ++depth;
        } else if (ch == QLatin1Char('}')) {
            --depth;
            if (depth == 0) {
                return stripped.mid(start, i - start + 1);
            }
        }
    }
    return std::nullopt;
}

[[nodiscard]] AuthorName parse_author_display_string(const QString& full) {
    const QString trimmed = full.simplified();
    if (trimmed.isEmpty()) {
        return {};
    }
    if (const qsizetype comma = trimmed.indexOf(QLatin1Char(',')); comma > 0) {
        AuthorName a;
        a.last_name = trimmed.left(comma).trimmed();
        a.first_name = trimmed.mid(comma + 1).trimmed();
        return a;
    }
    const qsizetype last_sp = trimmed.lastIndexOf(QLatin1Char(' '));
    if (last_sp <= 0) {
        return AuthorName{QString(), trimmed};
    }
    return AuthorName{trimmed.left(last_sp).trimmed(), trimmed.mid(last_sp + 1).trimmed()};
}

[[nodiscard]] std::expected<QJsonObject, QString> extract_llm_candidate_json(
    const QByteArray& body,
    bool* out_is_openrouter = nullptr) {
    if (out_is_openrouter != nullptr) {
        *out_is_openrouter = false;
    }
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(body, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return std::unexpected(
            QStringLiteral("Invalid LLM JSON response: %1").arg(err.errorString()));
    }
    const QJsonObject root = doc.object();

    QString combined_text;
    if (root.contains(QStringLiteral("choices"))) {
        if (out_is_openrouter != nullptr) {
            *out_is_openrouter = true;
        }
        const QJsonArray choices = root.value(QStringLiteral("choices")).toArray();
        if (choices.isEmpty() || !choices.at(0).isObject()) {
            return std::unexpected(QStringLiteral("OpenRouter response missing choices array"));
        }
        const QJsonObject msg = choices.at(0).toObject().value(QStringLiteral("message")).toObject();
        const QJsonValue content_val = msg.value(QStringLiteral("content"));
        if (content_val.isString()) {
            combined_text = content_val.toString();
        } else if (content_val.isArray()) {
            for (const QJsonValue& part : content_val.toArray()) {
                if (part.isObject()) {
                    const QString t = part.toObject().value(QStringLiteral("text")).toString();
                    if (!t.isEmpty()) {
                        if (!combined_text.isEmpty()) {
                            combined_text.append(QLatin1Char('\n'));
                        }
                        combined_text.append(t);
                    }
                }
            }
        }
        if (combined_text.trimmed().isEmpty()) {
            return std::unexpected(QStringLiteral("OpenRouter choice contained empty content"));
        }
    } else {
        const QJsonArray candidates = root.value(QStringLiteral("candidates")).toArray();
        if (candidates.isEmpty() || !candidates.at(0).isObject()) {
            return std::unexpected(QStringLiteral("Gemini response missing candidates array"));
        }
        const QJsonObject cand = candidates.at(0).toObject();
        const QJsonObject content_obj = cand.value(QStringLiteral("content")).toObject();
        const QJsonValue parts_val = content_obj.value(QStringLiteral("parts"));
        const QJsonArray parts = parts_val.toArray();
        if (!parts_val.isArray() || parts.isEmpty()) {
            const QString finish = cand.value(QStringLiteral("finishReason"))
                                       .toString(QStringLiteral("unknown"));
            return std::unexpected(
                QStringLiteral("Missing candidate parts in Gemini response (finishReason=%1)")
                    .arg(finish));
        }
        for (const QJsonValue& part : parts) {
            if (part.isObject()) {
                const QString t = part.toObject().value(QStringLiteral("text")).toString();
                if (!t.isEmpty()) {
                    if (!combined_text.isEmpty()) {
                        combined_text.append(QLatin1Char('\n'));
                    }
                    combined_text.append(t);
                }
            }
        }
        if (combined_text.trimmed().isEmpty()) {
            return std::unexpected(QStringLiteral("Gemini candidate contained empty text"));
        }
    }

    const QString json_slice =
        extract_balanced_json_object(combined_text).value_or(strip_code_fences(combined_text));
    QJsonParseError inner_err{};
    const QJsonDocument inner_doc = QJsonDocument::fromJson(json_slice.toUtf8(), &inner_err);
    if (inner_err.error != QJsonParseError::NoError || !inner_doc.isObject()) {
        return std::unexpected(
            QStringLiteral("LLM structured output JSON error: %1").arg(inner_err.errorString()));
    }
    return inner_doc.object();
}

[[nodiscard]] std::optional<QString> clean_nullable_json_string(const QJsonValue& val) {
    if (!val.isString()) {
        return std::nullopt;
    }
    const QString s = val.toString().trimmed();
    if (s.isEmpty() || s.compare(QStringLiteral("null"), Qt::CaseInsensitive) == 0 ||
        s.compare(QStringLiteral("none"), Qt::CaseInsensitive) == 0) {
        return std::nullopt;
    }
    return s;
}

[[nodiscard]] std::optional<int> clean_nullable_year(const QJsonValue& val) {
    int y = 0;
    if (val.isDouble()) {
        y = static_cast<int>(std::lround(val.toDouble()));
    } else if (val.isString()) {
        bool ok = false;
        y = val.toString().trimmed().toInt(&ok);
        if (!ok) {
            return std::nullopt;
        }
    } else {
        return std::nullopt;
    }
    if (y < 1800 || y > 2100) {
        return std::nullopt;
    }
    return y;
}

[[nodiscard]] QByteArray make_generate_content_payload(const QString& prompt, double temperature) {
    QJsonObject text_part;
    text_part.insert(QStringLiteral("text"), prompt);

    QJsonArray parts;
    parts.append(text_part);

    QJsonObject content;
    content.insert(QStringLiteral("parts"), parts);

    QJsonArray contents;
    contents.append(content);

    QJsonObject gen_cfg;
    gen_cfg.insert(QStringLiteral("responseMimeType"), QStringLiteral("application/json"));
    gen_cfg.insert(QStringLiteral("temperature"), temperature);

    QJsonObject payload;
    payload.insert(QStringLiteral("contents"), contents);
    payload.insert(QStringLiteral("generationConfig"), gen_cfg);
    return QJsonDocument(payload).toJson(QJsonDocument::Compact);
}

[[nodiscard]] QByteArray make_openrouter_chat_payload(const QString& model,
                                                      const QString& prompt,
                                                      double temperature,
                                                      bool json_object_mode,
                                                      bool web_search) {
    QJsonObject msg;
    msg.insert(QStringLiteral("role"), QStringLiteral("user"));
    msg.insert(QStringLiteral("content"), prompt);

    QJsonArray messages;
    messages.append(msg);

    QJsonObject payload;
    payload.insert(QStringLiteral("model"), model);
    payload.insert(QStringLiteral("messages"), messages);
    payload.insert(QStringLiteral("temperature"), temperature);
    if (json_object_mode) {
        QJsonObject fmt;
        fmt.insert(QStringLiteral("type"), QStringLiteral("json_object"));
        payload.insert(QStringLiteral("response_format"), fmt);
    }
    if (web_search && !model.endsWith(QStringLiteral(":online"))) {
        QJsonObject web_plugin;
        web_plugin.insert(QStringLiteral("id"), QStringLiteral("web"));
        web_plugin.insert(QStringLiteral("max_results"), 5);
        QJsonArray plugins;
        plugins.append(web_plugin);
        payload.insert(QStringLiteral("plugins"), plugins);
    }
    return QJsonDocument(payload).toJson(QJsonDocument::Compact);
}

[[nodiscard]] QString openrouter_base_url() {
    if (const auto custom = SecretStore::resolve_config_var(QStringLiteral("OPENROUTER_BASE_URL"))) {
        QString trimmed = custom->trimmed();
        while (trimmed.endsWith(QLatin1Char('/'))) {
            trimmed.chop(1);
        }
        if (!trimmed.isEmpty()) {
            return trimmed;
        }
    }
    return QString::fromUtf8(GeminiClient::kOpenRouterApiBaseUrl);
}

[[nodiscard]] QString openrouter_model_or_default(const char* env_name, const QString& fallback) {
    if (const auto custom = SecretStore::resolve_config_var(QString::fromUtf8(env_name))) {
        return *custom;
    }
    return fallback;
}

[[nodiscard]] QString gemini_text_model() {
    if (const auto custom = SecretStore::resolve_config_var(QStringLiteral("GEMINI_MODEL"))) {
        if (!custom->trimmed().isEmpty()) {
            return custom->trimmed();
        }
    }
    return load_library_config().llm_model_gemini;
}

[[nodiscard]] QString openrouter_text_model() {
    return openrouter_model_or_default("OPENROUTER_MODEL",
                                       load_library_config().llm_model_openrouter);
}

[[nodiscard]] QNetworkRequest make_openrouter_request(const QUrl& url,
                                                      const QString& api_key,
                                                      int timeout_ms,
                                                      bool json_body = true) {
    QNetworkRequest req(url);
    if (json_body) {
        req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    }
    req.setRawHeader("Authorization",
                     QStringLiteral("Bearer %1").arg(api_key).toUtf8());
    req.setRawHeader("HTTP-Referer", "https://github.com/cako/mouse");
    req.setRawHeader("X-Title", "Mouse");
    req.setTransferTimeout(timeout_ms);
    return req;
}

[[nodiscard]] QUrl build_endpoint_url(const QString& resource_and_action, const QString& api_key) {
    QUrl url(QString::fromUtf8(GeminiClient::kApiBaseUrl) + QLatin1Char('/') +
             resource_and_action);
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("key"), api_key);
    url.setQuery(query);
    return url;
}

}  // namespace

GeminiClient::GeminiClient(QObject* parent)
    : QObject(parent), nam_(new QNetworkAccessManager(this)) {}

GeminiClient::~GeminiClient() {
    cancel_all();
}

void GeminiClient::cancel_all() {
    std::vector<QPointer<QNetworkReply>> to_abort = std::move(active_replies_);
    active_replies_.clear();
    for (const QPointer<QNetworkReply>& reply : to_abort) {
        if (!reply.isNull()) {
            reply->disconnect(this);
            reply->abort();
            reply->deleteLater();
        }
    }
}

void GeminiClient::track_reply(QNetworkReply* reply) {
    std::erase_if(active_replies_,
                  [](const QPointer<QNetworkReply>& p) { return p.isNull(); });
    active_replies_.emplace_back(reply);
}

void GeminiClient::untrack_reply(QNetworkReply* reply) {
    std::erase_if(active_replies_, [reply](const QPointer<QNetworkReply>& p) {
        return p.isNull() || p.data() == reply;
    });
}

std::optional<QString> GeminiClient::parse_env_file_for_key(std::string_view content) {
    return SecretStore::parse_env_file_for_key(
        QString::fromUtf8(content.data(), static_cast<int>(content.size())));
}

LlmProvider GeminiClient::detect_provider_for_key(const QString& api_key) {
    return api_key.trimmed().startsWith(QStringLiteral("sk-or-")) ? LlmProvider::OpenRouter
                                                                 : LlmProvider::Gemini;
}

std::optional<LlmCredential> GeminiClient::discover_llm_credential(
    const std::vector<std::filesystem::path>& extra_env_files) {
    const ResolvedLlmSecret resolved = SecretStore::resolve_llm_api_key(extra_env_files, true);
    if (resolved.secret.source == SecretSource::None || resolved.secret.value.isEmpty()) {
        return std::nullopt;
    }
    const LlmProvider provider = (resolved.service == ApiService::OpenRouter)
                                     ? LlmProvider::OpenRouter
                                     : detect_provider_for_key(resolved.secret.value);
    return LlmCredential{provider, resolved.secret.value};
}

std::optional<QString> GeminiClient::discover_api_key(
    const std::vector<std::filesystem::path>& extra_env_files) {
    if (const auto cred = discover_llm_credential(extra_env_files)) {
        return cred->api_key;
    }
    return std::nullopt;
}

QString GeminiClient::redact_api_key(const QString& text, const QString& api_key) {
    QString out = text;
    static const QRegularExpression key_param_re(
        QStringLiteral("([?&]key=)[^&\\s\"']+"),
        QRegularExpression::CaseInsensitiveOption);
    out.replace(key_param_re, QStringLiteral("\\1REDACTED"));
    static const QRegularExpression bearer_re(
        QStringLiteral("(Bearer\\s+)[^\\s\"']+"),
        QRegularExpression::CaseInsensitiveOption);
    out.replace(bearer_re, QStringLiteral("\\1REDACTED"));
    if (!api_key.isEmpty()) {
        out.replace(api_key, QStringLiteral("REDACTED"));
    }
    return out;
}

bool GeminiClient::l2_normalize(std::vector<float>& vec) {
    if (vec.empty()) {
        return false;
    }
    double sum_sq = 0.0;
    for (float v : vec) {
        if (!std::isfinite(v)) {
            return false;
        }
        const double dv = static_cast<double>(v);
        sum_sq += dv * dv;
    }
    const double norm = std::sqrt(sum_sq);
    if (!std::isfinite(norm) || norm <= 1e-12) {
        return false;
    }
    const double inv_norm = 1.0 / norm;
    for (float& v : vec) {
        v = static_cast<float>(static_cast<double>(v) * inv_norm);
    }
    return true;
}

namespace {

[[nodiscard]] QString build_understand_query_prompt(const QString& raw_query) {
    return QStringLiteral(
               "You are an expert scientific research librarian specializing in geophysics, physics, "
               "applied mathematics, computer science, and engineering.\n"
               "Rewrite the user's natural-language paper search question into structured search data.\n"
               "Return ONLY a valid JSON object matching this exact schema:\n"
               "{\n"
               "  \"semantic_query\": \"concise technical description preserving acronyms AND expanding domain acronyms inline (e.g. 'true amplitude diffraction-stack weights for 3D wide-azimuth reverse time migration WAZ RTM')\",\n"
               "  \"lexical_terms\": [\"2 to 6 high-signal technical terms, phrases, or acronyms — no filler words\"],\n"
               "  \"filters\": {\n"
               "    \"author\": null,\n"
               "    \"year_min\": null,\n"
               "    \"year_max\": null,\n"
               "    \"venue\": null\n"
               "  }\n"
               "}\n"
               "Rules:\n"
               "- Strip conversational phrasing ('hey', 'where was that paper', 'did someone show').\n"
               "- Keep 'filters' fields strictly null UNLESS the user explicitly specified an author name, year/range, or venue/journal.\n"
               "- Keep 'lexical_terms' focused on distinctive technical concepts, equations, methods, or acronyms.\n\n"
               "User question: %1")
        .arg(raw_query.trimmed());
}

}  // namespace

QByteArray GeminiClient::build_understand_query_body(const QString& raw_query) {
    return make_generate_content_payload(build_understand_query_prompt(raw_query), 0.1);
}

QByteArray GeminiClient::build_openrouter_understand_query_body(const QString& raw_query,
                                                               const QString& model) {
    return make_openrouter_chat_payload(model, build_understand_query_prompt(raw_query), 0.1, true,
                                        false);
}

std::expected<AiQueryUnderstanding, QString> GeminiClient::parse_understand_query_response(
    const QByteArray& body,
    const QString& fallback_raw_query) {
    auto obj_res = extract_llm_candidate_json(body);
    if (!obj_res) {
        return std::unexpected(obj_res.error());
    }
    const QJsonObject& obj = *obj_res;

    AiQueryUnderstanding out;
    out.used_llm = true;
    out.semantic_query = obj.value(QStringLiteral("semantic_query")).toString().trimmed();
    if (out.semantic_query.isEmpty()) {
        out.semantic_query = fallback_raw_query.trimmed();
    }

    std::unordered_set<std::string> seen;
    const QJsonArray lex_arr = obj.value(QStringLiteral("lexical_terms")).toArray();
    for (const QJsonValue& val : lex_arr) {
        const QString term = val.toString().trimmed();
        if (term.size() < 2) {
            continue;
        }
        const std::string lower_key = term.toLower().toUtf8().toStdString();
        if (seen.insert(lower_key).second) {
            out.lexical_terms.push_back(term);
            if (out.lexical_terms.size() >= 8) {
                break;
            }
        }
    }

    if (obj.value(QStringLiteral("filters")).isObject()) {
        const QJsonObject flt = obj.value(QStringLiteral("filters")).toObject();
        out.filters.author = clean_nullable_json_string(flt.value(QStringLiteral("author")));
        out.filters.venue = clean_nullable_json_string(flt.value(QStringLiteral("venue")));
        out.filters.year_min = clean_nullable_year(flt.value(QStringLiteral("year_min")));
        out.filters.year_max = clean_nullable_year(flt.value(QStringLiteral("year_max")));
        if (out.filters.year_min.has_value() && out.filters.year_max.has_value() &&
            *out.filters.year_min > *out.filters.year_max) {
            std::swap(out.filters.year_min, out.filters.year_max);
        }
    }

    return out;
}

QByteArray GeminiClient::build_embed_batch_body(const std::vector<QString>& texts, int output_dim) {
    QJsonArray requests;
    for (const QString& text : texts) {
        QJsonObject part;
        part.insert(QStringLiteral("text"), text.trimmed());

        QJsonArray parts;
        parts.append(part);

        QJsonObject content;
        content.insert(QStringLiteral("parts"), parts);

        QJsonObject req;
        req.insert(QStringLiteral("model"), QString::fromUtf8(kEmbeddingModelResource));
        req.insert(QStringLiteral("content"), content);
        req.insert(QStringLiteral("taskType"), QStringLiteral("RETRIEVAL_QUERY"));
        req.insert(QStringLiteral("outputDimensionality"), output_dim);
        requests.append(req);
    }

    QJsonObject payload;
    payload.insert(QStringLiteral("requests"), requests);
    return QJsonDocument(payload).toJson(QJsonDocument::Compact);
}

QByteArray GeminiClient::build_openrouter_embed_batch_body(const std::vector<QString>& texts,
                                                            const QString& model,
                                                            int output_dim) {
    QJsonArray input_arr;
    for (const QString& text : texts) {
        input_arr.append(text.trimmed());
    }
    QJsonObject payload;
    payload.insert(QStringLiteral("model"), model);
    payload.insert(QStringLiteral("input"), input_arr);
    payload.insert(QStringLiteral("dimensions"), output_dim);
    payload.insert(QStringLiteral("encoding_format"), QStringLiteral("float"));
    return QJsonDocument(payload).toJson(QJsonDocument::Compact);
}

std::expected<std::vector<std::vector<float>>, QString> GeminiClient::parse_embed_batch_response(
    const QByteArray& body,
    int expected_count,
    int expected_dim) {
    if (expected_count <= 0) {
        return std::vector<std::vector<float>>{};
    }

    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(body, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return std::unexpected(
            QStringLiteral("Invalid embedding JSON: %1").arg(err.errorString()));
    }
    const QJsonObject root = doc.object();

    if (root.contains(QStringLiteral("data"))) {
        const QJsonArray data_arr = root.value(QStringLiteral("data")).toArray();
        if (data_arr.size() != expected_count) {
            return std::unexpected(QStringLiteral("Embedding count mismatch: expected %1, got %2")
                                        .arg(expected_count)
                                        .arg(data_arr.size()));
        }
        std::vector<std::optional<std::vector<float>>> ordered(
            static_cast<std::size_t>(expected_count));
        for (int pos = 0; pos < data_arr.size(); ++pos) {
            const QJsonObject item = data_arr.at(pos).toObject();
            int idx = pos;
            if (item.contains(QStringLiteral("index"))) {
                const QJsonValue idx_val = item.value(QStringLiteral("index"));
                if (!idx_val.isDouble()) {
                    return std::unexpected(
                        QStringLiteral("Non-integer index in OpenRouter embedding response"));
                }
                idx = idx_val.toInt(-1);
            }
            if (idx < 0 || idx >= expected_count) {
                return std::unexpected(
                    QStringLiteral("Out-of-range embedding index %1").arg(idx));
            }
            if (ordered[static_cast<std::size_t>(idx)].has_value()) {
                return std::unexpected(
                    QStringLiteral("Duplicate embedding index %1").arg(idx));
            }
            const QJsonArray vals = item.value(QStringLiteral("embedding")).toArray();
            if (vals.size() != expected_dim) {
                return std::unexpected(
                    QStringLiteral("Embedding dimension mismatch: expected %1, got %2")
                        .arg(expected_dim)
                        .arg(vals.size()));
            }
            std::vector<float> vec;
            vec.reserve(static_cast<std::size_t>(expected_dim));
            for (const QJsonValue& v : vals) {
                if (!v.isDouble()) {
                    return std::unexpected(QStringLiteral("Non-numeric embedding component"));
                }
                vec.push_back(static_cast<float>(v.toDouble()));
            }
            if (!l2_normalize(vec)) {
                return std::unexpected(QStringLiteral("Zero or non-finite embedding vector"));
            }
            ordered[static_cast<std::size_t>(idx)] = std::move(vec);
        }

        std::vector<std::vector<float>> result;
        result.reserve(static_cast<std::size_t>(expected_count));
        for (int i = 0; i < expected_count; ++i) {
            auto& slot = ordered[static_cast<std::size_t>(i)];
            if (!slot.has_value()) {
                return std::unexpected(
                    QStringLiteral("Missing embedding index %1 in OpenRouter response").arg(i));
            }
            result.push_back(std::move(*slot));
        }
        return result;
    }

    QJsonArray embedding_objs;
    if (root.contains(QStringLiteral("embeddings"))) {
        embedding_objs = root.value(QStringLiteral("embeddings")).toArray();
    } else if (root.contains(QStringLiteral("embedding")) && expected_count == 1) {
        embedding_objs.append(root.value(QStringLiteral("embedding")));
    }

    if (embedding_objs.size() != expected_count) {
        return std::unexpected(QStringLiteral("Embedding count mismatch: expected %1, got %2")
                                    .arg(expected_count)
                                    .arg(embedding_objs.size()));
    }

    std::vector<std::vector<float>> result;
    result.reserve(static_cast<std::size_t>(expected_count));

    for (int i = 0; i < embedding_objs.size(); ++i) {
        const QJsonArray vals = embedding_objs.at(i).toObject().value(QStringLiteral("values")).toArray();
        if (vals.size() != expected_dim) {
            return std::unexpected(
                QStringLiteral("Embedding dimension mismatch: expected %1, got %2")
                    .arg(expected_dim)
                    .arg(vals.size()));
        }
        std::vector<float> vec;
        vec.reserve(static_cast<std::size_t>(expected_dim));
        for (const QJsonValue& v : vals) {
            if (!v.isDouble()) {
                return std::unexpected(QStringLiteral("Non-numeric embedding component"));
            }
            vec.push_back(static_cast<float>(v.toDouble()));
        }
        if (!l2_normalize(vec)) {
            return std::unexpected(QStringLiteral("Zero or non-finite embedding vector"));
        }
        result.push_back(std::move(vec));
    }

    return result;
}

namespace {

[[nodiscard]] QString build_synthesize_answer_prompt(
    const QString& raw_query,
    const std::vector<AiCandidateSummary>& candidates) {
    QString candidate_block;
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        const AiCandidateSummary& c = candidates[i];
        const QString year_str = c.year ? QString::number(*c.year) : QStringLiteral("n.d.");
        const QString venue_str = c.venue.isEmpty() ? QStringLiteral("unknown venue") : c.venue;
        candidate_block.append(
            QStringLiteral("[%1] doc_id=%2 | %3 (%4) — \"%5\" | %6\nExcerpt: %7\n\n")
                .arg(i + 1)
                .arg(c.doc_id, c.authors.isEmpty() ? QStringLiteral("Unknown") : c.authors,
                     year_str, c.title, venue_str, c.excerpt.trimmed()));
    }

    return QStringLiteral(
               "You are helping a researcher locate the exact paper(s) in their personal library that answer their question.\n"
               "Strictly base your answer ONLY on the numbered candidate papers and excerpts below.\n"
               "Do NOT invent claims or papers outside the candidates.\n"
               "Refer to specific papers inline using bracket numbers like [1] or [2].\n"
               "Return ONLY a valid JSON object matching this exact schema:\n"
               "{\n"
               "  \"answer\": \"1 to 2 concise sentences naming the best matching paper(s) with [1]/[2] markers and summarizing what they show, or stating clearly if none of the candidates directly address the question.\",\n"
               "  \"best_doc_ids\": [\"doc_id values of the 1-3 strongest matches\"],\n"
               "  \"reasons\": {\n"
               "    \"doc_id\": \"One short grounded sentence explaining how this paper relates to the question.\"\n"
               "  }\n"
               "}\n\n"
               "Question: %1\n\n"
               "Candidates:\n%2")
        .arg(raw_query.trimmed(), candidate_block);
}

}  // namespace

QByteArray GeminiClient::build_synthesize_answer_body(
    const QString& raw_query,
    const std::vector<AiCandidateSummary>& candidates) {
    return make_generate_content_payload(build_synthesize_answer_prompt(raw_query, candidates), 0.15);
}

QByteArray GeminiClient::build_openrouter_synthesize_answer_body(
    const QString& raw_query,
    const std::vector<AiCandidateSummary>& candidates,
    const QString& model) {
    return make_openrouter_chat_payload(
        model, build_synthesize_answer_prompt(raw_query, candidates), 0.15, true, false);
}

std::expected<AiAnswerSynthesis, QString> GeminiClient::parse_synthesize_answer_response(
    const QByteArray& body) {
    auto obj_res = extract_llm_candidate_json(body);
    if (!obj_res) {
        return std::unexpected(obj_res.error());
    }
    const QJsonObject& obj = *obj_res;

    AiAnswerSynthesis out;
    out.answer_text = obj.value(QStringLiteral("answer")).toString().trimmed();

    const QJsonArray ids = obj.value(QStringLiteral("best_doc_ids")).toArray();
    for (const QJsonValue& id_val : ids) {
        const QString id_str = id_val.toString().trimmed();
        if (!id_str.isEmpty()) {
            out.best_doc_ids.push_back(id_str);
        }
    }

    const QJsonObject reasons_obj = obj.value(QStringLiteral("reasons")).toObject();
    for (auto it = reasons_obj.constBegin(); it != reasons_obj.constEnd(); ++it) {
        const QString doc_id = it.key().trimmed();
        const QString reason = it.value().toString().trimmed();
        if (!doc_id.isEmpty() && !reason.isEmpty()) {
            out.reasons.emplace(doc_id.toUtf8().toStdString(), reason);
        }
    }

    return out;
}

QString GeminiClient::extract_api_error_message(int http_status,
                                                const QByteArray& body,
                                                const QString& fallback,
                                                const QString& api_key,
                                                LlmProvider provider) {
    const QString label =
        (provider == LlmProvider::OpenRouter) ? QStringLiteral("OpenRouter") : QStringLiteral("Gemini");
    QString msg;
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(body, &err);
    if (err.error == QJsonParseError::NoError && doc.isObject()) {
        const QJsonObject err_obj = doc.object().value(QStringLiteral("error")).toObject();
        const QString api_msg = err_obj.value(QStringLiteral("message")).toString().trimmed();
        if (!api_msg.isEmpty()) {
            msg = (http_status > 0)
                      ? QStringLiteral("%1 API error (%2): %3").arg(label).arg(http_status).arg(api_msg)
                      : api_msg;
        }
    }
    if (msg.isEmpty()) {
        if (http_status > 0) {
            msg = QStringLiteral("%1 HTTP %2: %3").arg(label).arg(http_status).arg(fallback);
        } else {
            msg = fallback;
        }
    }
    return redact_api_key(msg, api_key);
}

bool GeminiClient::is_rate_limit_or_quota_error(int http_status, const QByteArray& body) {
    if (http_status == 429 || http_status == 402) {
        return true;
    }
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(body, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return false;
    }
    const QJsonObject err_obj = doc.object().value(QStringLiteral("error")).toObject();
    const QString status_str = err_obj.value(QStringLiteral("status")).toString().trimmed();
    if (status_str.compare(QStringLiteral("RESOURCE_EXHAUSTED"), Qt::CaseInsensitive) == 0) {
        return true;
    }
    const QString msg = err_obj.value(QStringLiteral("message")).toString().toLower();
    return msg.contains(QStringLiteral("quota")) || msg.contains(QStringLiteral("rate limit")) ||
           msg.contains(QStringLiteral("rate-limit")) ||
           msg.contains(QStringLiteral("too many requests")) ||
           msg.contains(QStringLiteral("insufficient credits"));
}

std::optional<QString> GeminiClient::pick_next_untried_key(
    LlmProvider provider,
    const std::vector<QString>& tried_keys) {
    if (tried_keys.size() >= 6) {
        return std::nullopt;
    }
    const ApiService service =
        (provider == LlmProvider::OpenRouter) ? ApiService::OpenRouter : ApiService::Gemini;
    const std::vector<QString> candidates =
        SecretStore::resolve_api_key_values_for_retry(service);
    for (const QString& cand : candidates) {
        if (std::find(tried_keys.begin(), tried_keys.end(), cand) == tried_keys.end()) {
            return cand;
        }
    }
    return std::nullopt;
}

namespace {

[[nodiscard]] int quota_cooldown_seconds(const QByteArray& payload) {
    const QString lower = QString::fromUtf8(payload).toLower();
    if (lower.contains(QStringLiteral("per day")) ||
        lower.contains(QStringLiteral("daily")) ||
        lower.contains(QStringLiteral("exceeded your current quota"))) {
        return 3600;
    }
    return 65;
}

}  // namespace

void GeminiClient::understand_query(
    const QString& api_key,
    const QString& raw_query,
    std::function<void(std::expected<AiQueryUnderstanding, QString>)> callback) {
    understand_query(detect_provider_for_key(api_key), api_key, raw_query, std::move(callback));
}

void GeminiClient::understand_query(
    LlmProvider provider,
    const QString& api_key,
    const QString& raw_query,
    std::function<void(std::expected<AiQueryUnderstanding, QString>)> callback) {
    const QString clean = api_key.trimmed();
    dispatch_understand_query(provider, {clean}, clean, raw_query, std::move(callback));
}

void GeminiClient::dispatch_understand_query(
    LlmProvider provider,
    std::vector<QString> tried_keys,
    const QString& current_key,
    const QString& raw_query,
    std::function<void(std::expected<AiQueryUnderstanding, QString>)> callback) {
    QNetworkRequest req;
    QByteArray body;
    if (provider == LlmProvider::OpenRouter) {
        const QString model = openrouter_text_model();
        const QUrl url(openrouter_base_url() + QStringLiteral("/chat/completions"));
        req = make_openrouter_request(url, current_key, 12000);
        body = build_openrouter_understand_query_body(raw_query, model);
    } else {
        const QUrl url = build_endpoint_url(
            QStringLiteral("models/%1:generateContent").arg(gemini_text_model()),
            current_key);
        req = QNetworkRequest(url);
        req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        req.setTransferTimeout(12000);
        body = build_understand_query_body(raw_query);
    }

    QNetworkReply* reply = nam_->post(req, body);
    track_reply(reply);

    connect(reply, &QNetworkReply::finished, this,
            [this, reply, provider, tried_keys = std::move(tried_keys), current_key, raw_query,
             cb = std::move(callback)]() mutable {
                untrack_reply(reply);
                const auto err_code = reply->error();
                const int status =
                    reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                const QByteArray payload = reply->readAll();
                const QString net_err = reply->errorString();
                reply->deleteLater();

                if (err_code == QNetworkReply::OperationCanceledError) {
                    return;
                }
                if (err_code != QNetworkReply::NoError || status < 200 || status >= 300) {
                    if (is_rate_limit_or_quota_error(status, payload)) {
                        const ApiService svc = (provider == LlmProvider::OpenRouter)
                                                   ? ApiService::OpenRouter
                                                   : ApiService::Gemini;
                        SecretStore::report_key_rate_limited(
                            svc, current_key, quota_cooldown_seconds(payload));
                        if (auto next_key = pick_next_untried_key(provider, tried_keys)) {
                            tried_keys.push_back(*next_key);
                            dispatch_understand_query(
                                provider, std::move(tried_keys), *next_key, raw_query,
                                std::move(cb));
                            return;
                        }
                    }
                    cb(std::unexpected(extract_api_error_message(
                        status, payload, net_err, current_key, provider)));
                    return;
                }
                cb(parse_understand_query_response(payload, raw_query));
            });
}

void GeminiClient::embed_queries(
    const QString& api_key,
    const std::vector<QString>& texts,
    std::function<void(std::expected<std::vector<std::vector<float>>, QString>)> callback) {
    embed_queries(detect_provider_for_key(api_key), api_key, texts, std::move(callback));
}

void GeminiClient::embed_queries(
    LlmProvider provider,
    const QString& api_key,
    const std::vector<QString>& texts,
    std::function<void(std::expected<std::vector<std::vector<float>>, QString>)> callback) {
    if (texts.empty()) {
        callback(std::vector<std::vector<float>>{});
        return;
    }
    const QString clean = api_key.trimmed();
    const auto cfg = load_library_config();
    const auto custom_or_env =
        SecretStore::resolve_config_var(QStringLiteral("OPENROUTER_EMBEDDING_MODEL"));
    const QString or_model = custom_or_env.value_or(cfg.embedding_model_openrouter);
    const bool allow_or_fallback =
        !custom_or_env.has_value() && or_model == QString::fromUtf8(kOpenRouterEmbeddingModel);
    dispatch_embed_queries(
        provider, {clean}, clean, texts, or_model, allow_or_fallback, std::move(callback));
}

void GeminiClient::dispatch_embed_queries(
    LlmProvider provider,
    std::vector<QString> tried_keys,
    const QString& current_key,
    const std::vector<QString>& texts,
    const QString& openrouter_model,
    bool allow_openrouter_fallback,
    std::function<void(std::expected<std::vector<std::vector<float>>, QString>)> callback) {
    QNetworkRequest req;
    QByteArray body;
    if (provider == LlmProvider::OpenRouter) {
        const QUrl url(openrouter_base_url() + QStringLiteral("/embeddings"));
        req = make_openrouter_request(url, current_key, 20000);
        body = build_openrouter_embed_batch_body(texts, openrouter_model, kEmbeddingDim);
    } else {
        const QUrl url = build_endpoint_url(
            QStringLiteral("%1:batchEmbedContents").arg(QString::fromUtf8(kEmbeddingModelResource)),
            current_key);
        req = QNetworkRequest(url);
        req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        req.setTransferTimeout(20000);
        body = build_embed_batch_body(texts, kEmbeddingDim);
    }

    const int expected_count = static_cast<int>(texts.size());
    QNetworkReply* reply = nam_->post(req, body);
    track_reply(reply);

    connect(reply, &QNetworkReply::finished, this,
            [this, reply, provider, tried_keys = std::move(tried_keys), current_key, texts,
             openrouter_model, allow_openrouter_fallback, expected_count,
             cb = std::move(callback)]() mutable {
                untrack_reply(reply);
                const auto err_code = reply->error();
                const int status =
                    reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                const QByteArray payload = reply->readAll();
                const QString net_err = reply->errorString();
                reply->deleteLater();

                if (err_code == QNetworkReply::OperationCanceledError) {
                    return;
                }
                if (provider == LlmProvider::OpenRouter && allow_openrouter_fallback &&
                    status == 404) {
                    dispatch_embed_queries(
                        provider, std::move(tried_keys), current_key, texts,
                        QString::fromUtf8(kOpenRouterEmbeddingFallbackModel), false, std::move(cb));
                    return;
                }
                if (err_code != QNetworkReply::NoError || status < 200 || status >= 300) {
                    if (is_rate_limit_or_quota_error(status, payload)) {
                        const ApiService svc = (provider == LlmProvider::OpenRouter)
                                                   ? ApiService::OpenRouter
                                                   : ApiService::Gemini;
                        SecretStore::report_key_rate_limited(
                            svc, current_key, quota_cooldown_seconds(payload));
                        if (auto next_key = pick_next_untried_key(provider, tried_keys)) {
                            tried_keys.push_back(*next_key);
                            dispatch_embed_queries(
                                provider, std::move(tried_keys), *next_key, texts,
                                openrouter_model, allow_openrouter_fallback, std::move(cb));
                            return;
                        }
                    }
                    cb(std::unexpected(extract_api_error_message(
                        status, payload, net_err, current_key, provider)));
                    return;
                }
                cb(parse_embed_batch_response(payload, expected_count, kEmbeddingDim));
            });
}

void GeminiClient::synthesize_answer(
    const QString& api_key,
    const QString& raw_query,
    const std::vector<AiCandidateSummary>& candidates,
    std::function<void(std::expected<AiAnswerSynthesis, QString>)> callback) {
    synthesize_answer(detect_provider_for_key(api_key), api_key, raw_query, candidates,
                      std::move(callback));
}

void GeminiClient::synthesize_answer(
    LlmProvider provider,
    const QString& api_key,
    const QString& raw_query,
    const std::vector<AiCandidateSummary>& candidates,
    std::function<void(std::expected<AiAnswerSynthesis, QString>)> callback) {
    if (candidates.empty()) {
        callback(AiAnswerSynthesis{});
        return;
    }
    const QString clean = api_key.trimmed();
    dispatch_synthesize_answer(provider, {clean}, clean, raw_query, candidates,
                               std::move(callback));
}

void GeminiClient::dispatch_synthesize_answer(
    LlmProvider provider,
    std::vector<QString> tried_keys,
    const QString& current_key,
    const QString& raw_query,
    const std::vector<AiCandidateSummary>& candidates,
    std::function<void(std::expected<AiAnswerSynthesis, QString>)> callback) {
    QNetworkRequest req;
    QByteArray body;
    if (provider == LlmProvider::OpenRouter) {
        const QString model = openrouter_text_model();
        const QUrl url(openrouter_base_url() + QStringLiteral("/chat/completions"));
        req = make_openrouter_request(url, current_key, 18000);
        body = build_openrouter_synthesize_answer_body(raw_query, candidates, model);
    } else {
        const QUrl url = build_endpoint_url(
            QStringLiteral("models/%1:generateContent").arg(gemini_text_model()),
            current_key);
        req = QNetworkRequest(url);
        req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        req.setTransferTimeout(18000);
        body = build_synthesize_answer_body(raw_query, candidates);
    }

    QNetworkReply* reply = nam_->post(req, body);
    track_reply(reply);

    connect(reply, &QNetworkReply::finished, this,
            [this, reply, provider, tried_keys = std::move(tried_keys), current_key, raw_query,
             candidates, cb = std::move(callback)]() mutable {
                untrack_reply(reply);
                const auto err_code = reply->error();
                const int status =
                    reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                const QByteArray payload = reply->readAll();
                const QString net_err = reply->errorString();
                reply->deleteLater();

                if (err_code == QNetworkReply::OperationCanceledError) {
                    return;
                }
                if (err_code != QNetworkReply::NoError || status < 200 || status >= 300) {
                    if (is_rate_limit_or_quota_error(status, payload)) {
                        const ApiService svc = (provider == LlmProvider::OpenRouter)
                                                   ? ApiService::OpenRouter
                                                   : ApiService::Gemini;
                        SecretStore::report_key_rate_limited(
                            svc, current_key, quota_cooldown_seconds(payload));
                        if (auto next_key = pick_next_untried_key(provider, tried_keys)) {
                            tried_keys.push_back(*next_key);
                            dispatch_synthesize_answer(
                                provider, std::move(tried_keys), *next_key, raw_query, candidates,
                                std::move(cb));
                            return;
                        }
                    }
                    cb(std::unexpected(extract_api_error_message(
                        status, payload, net_err, current_key, provider)));
                    return;
                }
                cb(parse_synthesize_answer_response(payload));
            });
}

void GeminiClient::test_api_key(const QString& api_key,
                                std::function<void(std::expected<QString, QString>)> callback) {
    test_api_key(detect_provider_for_key(api_key), api_key, std::move(callback));
}

void GeminiClient::test_api_key(LlmProvider provider,
                                const QString& api_key,
                                std::function<void(std::expected<QString, QString>)> callback) {
    const QString clean_key = api_key.trimmed();
    if (clean_key.isEmpty()) {
        callback(std::unexpected(QStringLiteral("API key is empty")));
        return;
    }

    QNetworkRequest req;
    if (provider == LlmProvider::OpenRouter) {
        const QUrl url(openrouter_base_url() + QStringLiteral("/key"));
        req = make_openrouter_request(url, clean_key, 10000, false);
    } else {
        const QUrl url = build_endpoint_url(QString::fromUtf8(kEmbeddingModelResource), clean_key);
        req = QNetworkRequest(url);
        req.setTransferTimeout(10000);
    }

    QNetworkReply* reply = nam_->get(req);
    track_reply(reply);

    connect(reply, &QNetworkReply::finished, this,
            [this, reply, provider, clean_key, cb = std::move(callback)]() mutable {
                untrack_reply(reply);
                const auto err_code = reply->error();
                const int status =
                    reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                const QByteArray payload = reply->readAll();
                const QString net_err = reply->errorString();
                reply->deleteLater();

                if (err_code == QNetworkReply::OperationCanceledError) {
                    return;
                }
                if (err_code != QNetworkReply::NoError || status < 200 || status >= 300) {
                    cb(std::unexpected(extract_api_error_message(
                        status, payload, net_err, clean_key, provider)));
                    return;
                }
                const QJsonDocument doc = QJsonDocument::fromJson(payload);
                if (provider == LlmProvider::OpenRouter) {
                    const QString lbl = doc.object()
                                            .value(QStringLiteral("data"))
                                            .toObject()
                                            .value(QStringLiteral("label"))
                                            .toString()
                                            .trimmed();
                    if (!lbl.isEmpty()) {
                        cb(QStringLiteral("Valid OpenRouter API key (%1)").arg(lbl));
                    } else {
                        cb(QStringLiteral("Valid OpenRouter API key"));
                    }
                    return;
                }
                const QString display =
                    doc.object().value(QStringLiteral("displayName")).toString().trimmed();
                if (!display.isEmpty()) {
                    cb(QStringLiteral("Valid Gemini API key (%1 reachable)").arg(display));
                } else {
                    cb(QStringLiteral("Valid Gemini API key"));
                }
            });
}

namespace {

[[nodiscard]] QString build_doi_search_prompt(const QString& doi,
                                              const QString& title_hint,
                                              const QString& author_hint) {
    QStringList hints;
    const QString norm_doi = normalize_doi(doi);
    if (!norm_doi.isEmpty()) {
        hints.append(QStringLiteral("- DOI: %1").arg(norm_doi));
    }
    const QString clean_title = title_hint.trimmed();
    if (!clean_title.isEmpty() &&
        clean_title.compare(QStringLiteral("Untitled"), Qt::CaseInsensitive) != 0) {
        hints.append(QStringLiteral("- Title: %1").arg(clean_title));
    }
    const QString clean_author = author_hint.trimmed();
    if (!clean_author.isEmpty()) {
        hints.append(QStringLiteral("- Author: %1").arg(clean_author));
    }

    return QStringLiteral(
               "Use Google Search to find the authoritative publisher or academic catalog page for this publication:\n"
               "%1\n\n"
               "Rules:\n"
               "1. Only report facts directly supported by search results. Never fabricate or guess authors, titles, venues, or years.\n"
               "2. If you cannot verify the exact publication from search results, return {\"found\": false}.\n"
               "3. Return ONLY a single raw JSON object (no markdown fences or commentary) matching this schema:\n"
               "{\n"
               "  \"found\": true,\n"
               "  \"title\": \"Exact paper or chapter title\",\n"
               "  \"authors\": [{\"first_name\": \"First Middle\", \"last_name\": \"Last\"}],\n"
               "  \"publication_date\": \"YYYY-MM-DD or YYYY-MM or YYYY or null\",\n"
               "  \"year\": 1983,\n"
               "  \"venue\": \"Journal, conference, or book/proceedings title or null\",\n"
               "  \"publisher\": \"Publisher organization or null\",\n"
               "  \"doi\": \"10.xxxx/... or null\",\n"
               "  \"arxiv_id\": \"arXiv ID or null\",\n"
               "  \"author_keywords\": [\"keyword1\"],\n"
               "  \"abstract_text\": \"Abstract text if found, else null\"\n"
               "}")
        .arg(hints.join(QLatin1Char('\n')));
}

}  // namespace

QByteArray GeminiClient::build_doi_search_grounding_body(const QString& doi,
                                                         const QString& title_hint,
                                                         const QString& author_hint) {
    const QString prompt = build_doi_search_prompt(doi, title_hint, author_hint);

    QJsonObject text_part;
    text_part.insert(QStringLiteral("text"), prompt);
    QJsonArray parts;
    parts.append(text_part);
    QJsonObject content;
    content.insert(QStringLiteral("parts"), parts);
    QJsonArray contents;
    contents.append(content);

    QJsonObject search_tool;
    search_tool.insert(QStringLiteral("google_search"), QJsonObject{});
    QJsonArray tools;
    tools.append(search_tool);

    // Gemini rejects combining `tools: [{ "google_search": {} }]` with `responseMimeType: "application/json"`.
    QJsonObject payload;
    payload.insert(QStringLiteral("contents"), contents);
    payload.insert(QStringLiteral("tools"), tools);
    return QJsonDocument(payload).toJson(QJsonDocument::Compact);
}

QByteArray GeminiClient::build_openrouter_doi_search_grounding_body(const QString& doi,
                                                                    const QString& title_hint,
                                                                    const QString& author_hint,
                                                                    const QString& model) {
    return make_openrouter_chat_payload(
        model, build_doi_search_prompt(doi, title_hint, author_hint), 0.1, false, true);
}

std::expected<std::optional<CrossRefWork>, QString>
GeminiClient::parse_doi_search_grounding_response(const QByteArray& body,
                                                  const QString& expected_doi) {
    bool is_openrouter = false;
    auto obj_res = extract_llm_candidate_json(body, &is_openrouter);
    if (!obj_res) {
        return std::unexpected(obj_res.error());
    }
    const QJsonObject& obj = *obj_res;

    if (obj.value(QStringLiteral("found")).isBool() &&
        !obj.value(QStringLiteral("found")).toBool()) {
        return std::optional<CrossRefWork>{std::nullopt};
    }

    const QString title = obj.value(QStringLiteral("title")).toString().trimmed();
    if (title.isEmpty() || title.compare(QStringLiteral("Untitled"), Qt::CaseInsensitive) == 0) {
        return std::optional<CrossRefWork>{std::nullopt};
    }

    const QString exp_norm = normalize_doi(expected_doi);
    const QString raw_found_doi =
        clean_nullable_json_string(obj.value(QStringLiteral("doi"))).value_or(QString());
    QString resolved_doi = normalize_doi(raw_found_doi);
    if (!exp_norm.isEmpty()) {
        if (resolved_doi.isEmpty()) {
            resolved_doi = exp_norm;
        } else {
            const QString found_l = resolved_doi.toLower();
            const QString exp_l = exp_norm.toLower();
            const bool compatible =
                (found_l == exp_l) || exp_l.startsWith(found_l) || found_l.startsWith(exp_l);
            if (!compatible) {
                return std::optional<CrossRefWork>{std::nullopt};
            }
            if (exp_l.startsWith(found_l) && exp_norm.size() > resolved_doi.size()) {
                resolved_doi = exp_norm;
            }
        }
    }

    CrossRefWork work;
    work.doi = resolved_doi;
    work.title = title;
    work.source_name = is_openrouter ? QStringLiteral("OpenRouter (Web Search)")
                                     : QStringLiteral("Gemini (Google Search)");
    work.publication_date =
        clean_nullable_json_string(obj.value(QStringLiteral("publication_date")))
            .value_or(QString());
    work.year = clean_nullable_year(obj.value(QStringLiteral("year")));
    if (!work.year.has_value() && work.publication_date.size() >= 4) {
        bool ok = false;
        const int y = work.publication_date.left(4).toInt(&ok);
        if (ok && y >= 1800 && y <= 2100) {
            work.year = y;
        }
    }
    work.venue = clean_nullable_json_string(obj.value(QStringLiteral("venue"))).value_or(QString());
    work.publisher =
        clean_nullable_json_string(obj.value(QStringLiteral("publisher"))).value_or(QString());
    if (const auto aid = clean_nullable_json_string(obj.value(QStringLiteral("arxiv_id")))) {
        const QString norm_aid = normalize_arxiv_id(*aid);
        if (is_valid_arxiv_id(norm_aid)) {
            work.arxiv_id = norm_aid;
        }
    }
    work.abstract_text = clean_nullable_json_string(obj.value(QStringLiteral("abstract_text")))
                             .or_else([&obj]() {
                                 return clean_nullable_json_string(
                                     obj.value(QStringLiteral("abstract")));
                             })
                             .value_or(QString());

    for (const QJsonValue& a_val : obj.value(QStringLiteral("authors")).toArray()) {
        if (a_val.isString()) {
            const AuthorName parsed = parse_author_display_string(a_val.toString());
            if (!parsed.last_name.isEmpty() || !parsed.first_name.isEmpty()) {
                work.authors.push_back(parsed);
            }
        } else if (a_val.isObject()) {
            const QJsonObject a_obj = a_val.toObject();
            QString first = clean_nullable_json_string(a_obj.value(QStringLiteral("first_name")))
                                .or_else([&a_obj]() {
                                    return clean_nullable_json_string(
                                        a_obj.value(QStringLiteral("first")));
                                })
                                .value_or(QString());
            QString last = clean_nullable_json_string(a_obj.value(QStringLiteral("last_name")))
                               .or_else([&a_obj]() {
                                   return clean_nullable_json_string(
                                       a_obj.value(QStringLiteral("last")));
                               })
                               .value_or(QString());
            if (!first.isEmpty() || !last.isEmpty()) {
                work.authors.push_back(AuthorName{std::move(first), std::move(last)});
            }
        }
    }

    for (const QJsonValue& kw : obj.value(QStringLiteral("author_keywords")).toArray()) {
        if (const auto s = clean_nullable_json_string(kw)) {
            work.keywords.push_back(*s);
        }
    }

    return std::optional<CrossRefWork>{std::move(work)};
}

void GeminiClient::lookup_doi_with_search(
    const QString& api_key,
    const QString& doi,
    const QString& title_hint,
    const QString& author_hint,
    std::function<void(std::expected<std::optional<CrossRefWork>, QString>)> callback) {
    lookup_doi_with_search(detect_provider_for_key(api_key), api_key, doi, title_hint, author_hint,
                           std::move(callback));
}

void GeminiClient::lookup_doi_with_search(
    LlmProvider provider,
    const QString& api_key,
    const QString& doi,
    const QString& title_hint,
    const QString& author_hint,
    std::function<void(std::expected<std::optional<CrossRefWork>, QString>)> callback) {
    const QString norm_doi = normalize_doi(doi);
    if (norm_doi.isEmpty()) {
        callback(std::optional<CrossRefWork>{std::nullopt});
        return;
    }

    const QString clean = api_key.trimmed();
    if (provider == LlmProvider::OpenRouter) {
        const QString model = openrouter_text_model();
        const QByteArray body =
            build_openrouter_doi_search_grounding_body(norm_doi, title_hint, author_hint, model);
        dispatch_doi_search_grounding(provider, {clean}, clean, norm_doi, body, model, false,
                                      std::move(callback));
    } else {
        const QByteArray body = build_doi_search_grounding_body(norm_doi, title_hint, author_hint);
        dispatch_doi_search_grounding(provider, {clean}, clean, norm_doi, body,
                                      gemini_text_model(), false,
                                      std::move(callback));
    }
}

void GeminiClient::dispatch_doi_search_grounding(
    LlmProvider provider,
    std::vector<QString> tried_keys,
    const QString& current_key,
    const QString& expected_doi,
    const QByteArray& body,
    const QString& model,
    bool allow_fallback_model,
    std::function<void(std::expected<std::optional<CrossRefWork>, QString>)> callback) {
    QNetworkRequest req;
    if (provider == LlmProvider::OpenRouter) {
        const QUrl url(openrouter_base_url() + QStringLiteral("/chat/completions"));
        req = make_openrouter_request(url, current_key, 25000);
    } else {
        const QUrl url =
            build_endpoint_url(QStringLiteral("models/%1:generateContent").arg(model), current_key);
        req = QNetworkRequest(url);
        req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        req.setTransferTimeout(25000);
    }

    QNetworkReply* reply = nam_->post(req, body);
    track_reply(reply);

    connect(reply, &QNetworkReply::finished, this,
            [this, reply, provider, tried_keys = std::move(tried_keys), current_key, expected_doi,
             body, model, allow_fallback_model, cb = std::move(callback)]() mutable {
                untrack_reply(reply);
                const auto err_code = reply->error();
                const int status =
                    reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                const QByteArray payload = reply->readAll();
                const QString net_err = reply->errorString();
                reply->deleteLater();

                if (err_code == QNetworkReply::OperationCanceledError) {
                    return;
                }
                if (provider == LlmProvider::Gemini && allow_fallback_model && status == 404) {
                    dispatch_doi_search_grounding(
                        provider, std::move(tried_keys), current_key, expected_doi, body,
                        QString::fromUtf8(kDefaultLlmModel), false, std::move(cb));
                    return;
                }
                if (err_code != QNetworkReply::NoError || status < 200 || status >= 300) {
                    if (is_rate_limit_or_quota_error(status, payload)) {
                        const ApiService svc = (provider == LlmProvider::OpenRouter)
                                                   ? ApiService::OpenRouter
                                                   : ApiService::Gemini;
                        SecretStore::report_key_rate_limited(
                            svc, current_key, quota_cooldown_seconds(payload));
                        if (auto next_key = pick_next_untried_key(provider, tried_keys)) {
                            tried_keys.push_back(*next_key);
                            dispatch_doi_search_grounding(
                                provider, std::move(tried_keys), *next_key, expected_doi, body,
                                model, allow_fallback_model, std::move(cb));
                            return;
                        }
                    }
                    cb(std::unexpected(extract_api_error_message(
                        status, payload, net_err, current_key, provider)));
                    return;
                }

                auto parsed = parse_doi_search_grounding_response(payload, expected_doi);
                if (provider == LlmProvider::Gemini && !parsed && allow_fallback_model &&
                    parsed.error().contains(QStringLiteral("Missing candidate parts"))) {
                    dispatch_doi_search_grounding(
                        provider, std::move(tried_keys), current_key, expected_doi, body,
                        QString::fromUtf8(kDefaultLlmModel), false, std::move(cb));
                    return;
                }
                cb(std::move(parsed));
            });
}

}  // namespace mouse
