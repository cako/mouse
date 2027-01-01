#include "database.hpp"
#include "gemini_client.hpp"
#include "search_query.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <variant>

namespace mouse {

namespace {

constexpr std::size_t kMaxTokens = 16;

[[nodiscard]] const char* created_at_sql_expr(const Database::SchemaCaps& caps) noexcept {
    return caps.has_created_at_col ? "COALESCE(d.created_at, '')" : "''";
}

[[nodiscard]] const char* venue_display_sql_expr(const Database::SchemaCaps& caps) noexcept {
    return caps.has_publisher_col
        ? "COALESCE(NULLIF(TRIM(d.venue_short), ''), NULLIF(TRIM(d.venue), ''), NULLIF(TRIM(d.publisher), ''), '')"
        : "COALESCE(NULLIF(TRIM(d.venue_short), ''), NULLIF(TRIM(d.venue), ''), '')";
}

constexpr std::string_view kGetPaperDetailsBasicSql = R"sql(
SELECT d.id,
       d.title,
       COALESCE(d.document_type, 'document'),
       d.year,
       COALESCE(d.publication_date, ''),
       COALESCE(d.venue, ''),
       COALESCE(d.venue_short, ''),
       COALESCE(d.publisher, ''),
       COALESCE(d.doi, ''),
       COALESCE(d.arxiv_id, ''),
       COALESCE(d.abstract_text, ''),
       COALESCE(d.file_name, ''),
       d.file_path,
       COALESCE(d.file_size_bytes, 0),
       d.has_et_al,
       COALESCE((SELECT GROUP_CONCAT(TRIM(a.first_name || ' ' || a.last_name), ', ' ORDER BY a.position)
                 FROM document_authors a WHERE a.document_id = d.id), ''),
       COALESCE((SELECT GROUP_CONCAT(k.keyword, ', ')
                 FROM document_keywords k WHERE k.document_id = d.id), '')
FROM documents d
WHERE d.id = ?1
)sql";

[[nodiscard]] bool is_ascii_space(char ch) noexcept {
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f' || ch == '\v';
}

[[nodiscard]] std::string_view trim_leading_ascii_space(std::string_view sv) noexcept {
    while (!sv.empty() && is_ascii_space(sv.front())) {
        sv.remove_prefix(1);
    }
    return sv;
}

[[nodiscard]] std::string trim_ascii_space_copy(std::string_view sv) {
    while (!sv.empty() && is_ascii_space(sv.front())) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && is_ascii_space(sv.back())) {
        sv.remove_suffix(1);
    }
    return std::string(sv);
}

[[nodiscard]] bool starts_with_ci(std::string_view sv, std::string_view prefix) noexcept {
    if (sv.size() < prefix.size()) {
        return false;
    }
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        const auto a = static_cast<unsigned char>(sv[i]);
        const auto b = static_cast<unsigned char>(prefix[i]);
        if (std::tolower(a) != std::tolower(b)) {
            return false;
        }
    }
    return true;
}

void sqlite_exact_match(sqlite3_context* ctx, int argc, sqlite3_value** argv) {
    if (argc != 2 || sqlite3_value_type(argv[0]) == SQLITE_NULL ||
        sqlite3_value_type(argv[1]) == SQLITE_NULL) {
        sqlite3_result_int(ctx, 0);
        return;
    }

    const unsigned char* hay_ptr = sqlite3_value_text(argv[0]);
    const unsigned char* needle_ptr = sqlite3_value_text(argv[1]);
    if (hay_ptr == nullptr || needle_ptr == nullptr) {
        sqlite3_result_int(ctx, 0);
        return;
    }

    const int hay_len = sqlite3_value_bytes(argv[0]);
    const int needle_len = sqlite3_value_bytes(argv[1]);
    const std::string_view hay(reinterpret_cast<const char*>(hay_ptr),
                               static_cast<std::size_t>(hay_len));
    const std::string_view needle(reinterpret_cast<const char*>(needle_ptr),
                                  static_cast<std::size_t>(needle_len));

    sqlite3_result_int(ctx, Database::exact_word_match(hay, needle) ? 1 : 0);
}

void sqlite_enrichment_status(sqlite3_context* ctx, int argc, sqlite3_value** argv) {
    if (argc != 2) {
        sqlite3_result_text(ctx, "pending", 7, SQLITE_STATIC);
        return;
    }
    auto get_sv = [&](int idx) -> std::string_view {
        if (sqlite3_value_type(argv[idx]) == SQLITE_NULL) {
            return {};
        }
        const unsigned char* ptr = sqlite3_value_text(argv[idx]);
        const int bytes = sqlite3_value_bytes(argv[idx]);
        if (ptr == nullptr || bytes <= 0) {
            return {};
        }
        return std::string_view(reinterpret_cast<const char*>(ptr),
                                static_cast<std::size_t>(bytes));
    };

    const EnrichmentStatus st = Database::classify_enrichment_status(get_sv(0), get_sv(1));
    const char* label = "pending";
    if (st == EnrichmentStatus::Enriched) {
        label = "enriched";
    } else if (st == EnrichmentStatus::Unresolved) {
        label = "unresolved";
    }
    sqlite3_result_text(ctx, label, -1, SQLITE_STATIC);
}

[[nodiscard]] std::vector<std::string_view> active_fts_columns(SearchField fields) {
    const SearchField effective = any(fields) ? fields : SearchField::DefaultFields;
    std::vector<std::string_view> cols;
    cols.reserve(5);
    if (has_field(effective, SearchField::Author)) {
        cols.push_back("authors");
    }
    if (has_field(effective, SearchField::Title)) {
        cols.push_back("title");
    }
    if (has_field(effective, SearchField::Abstract)) {
        cols.push_back("abstract_text");
    }
    if (has_field(effective, SearchField::Text)) {
        cols.push_back("fulltext_content");
    }
    if ((effective & SearchField::All) == SearchField::All) {
        cols.push_back("tags");
    }
    return cols;
}

[[nodiscard]] std::string fts_column_prefix(SearchField fields) {
    if (!any(fields) || (fields & SearchField::All) == SearchField::All) {
        return {};
    }

    const auto cols = active_fts_columns(fields);
    if (cols.size() == 1) {
        return std::string(cols.front()) + " : ";
    }

    std::string prefix = "{";
    for (std::size_t i = 0; i < cols.size(); ++i) {
        if (i > 0) {
            prefix.push_back(' ');
        }
        prefix.append(cols[i]);
    }
    prefix.append("} : ");
    return prefix;
}

[[nodiscard]] std::string format_fts_term(const SearchTerm& term, std::string_view col_prefix) {
    std::string out(col_prefix);
    out.push_back('"');
    for (char ch : term.text) {
        if (ch == '"') {
            out.push_back('"');
        }
        out.push_back(ch);
    }
    out.push_back('"');
    if (!term.exact) {
        out.push_back('*');
    }
    return out;
}

[[nodiscard]] std::string build_fts_exact_predicate(const std::vector<std::string_view>& cols,
                                                    std::string_view table_alias) {
    std::string out = "(";
    for (std::size_t i = 0; i < cols.size(); ++i) {
        if (i > 0) {
            out.append(" OR ");
        }
        out.append("mouse_exact_match(");
        out.append(table_alias);
        out.append(cols[i]);
        out.append(", ?)");
    }
    out.push_back(')');
    return out;
}

[[nodiscard]] QString column_qstring(sqlite3_stmt* stmt, int col) {
    const unsigned char* text = sqlite3_column_text(stmt, col);
    if (text == nullptr) {
        return {};
    }
    const int bytes = sqlite3_column_bytes(stmt, col);
    return QString::fromUtf8(reinterpret_cast<const char*>(text), bytes);
}

[[nodiscard]] Paper read_paper_row(sqlite3_stmt* stmt) {
    Paper paper;
    paper.id = column_qstring(stmt, 0);
    paper.title = column_qstring(stmt, 1);
    if (sqlite3_column_type(stmt, 2) != SQLITE_NULL) {
        paper.year = sqlite3_column_int(stmt, 2);
    }
    paper.venue = column_qstring(stmt, 3);
    paper.file_path = column_qstring(stmt, 4);

    const bool has_et_al = sqlite3_column_int(stmt, 5) != 0;
    paper.authors = column_qstring(stmt, 6).trimmed();
    if (has_et_al && !paper.authors.isEmpty() && !paper.authors.endsWith(QStringLiteral("et al."))) {
        paper.authors.append(QStringLiteral(" et al."));
    }
    paper.created_at = column_qstring(stmt, 7);
    return paper;
}

[[nodiscard]] std::expected<StmtPtr, std::string> prepare_stmt(sqlite3* db, std::string_view sql) {
    sqlite3_stmt* raw = nullptr;
    const int rc = sqlite3_prepare_v2(db, sql.data(), static_cast<int>(sql.size()), &raw, nullptr);
    if (rc != SQLITE_OK) {
        return std::unexpected(std::string("SQLite prepare error: ") + sqlite3_errmsg(db));
    }
    return StmtPtr(raw);
}

[[nodiscard]] std::expected<std::vector<Paper>, std::string> collect_papers(sqlite3* db,
                                                                            sqlite3_stmt* stmt) {
    std::vector<Paper> papers;
    while (true) {
        const int rc = sqlite3_step(stmt);
        if (rc == SQLITE_ROW) {
            papers.push_back(read_paper_row(stmt));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            return std::unexpected(std::string("SQLite step error: ") + sqlite3_errmsg(db));
        }
    }
    return papers;
}

[[nodiscard]] std::string escape_like_pattern(std::string_view raw) {
    std::string pattern;
    pattern.reserve(raw.size() + 4);
    pattern.push_back('%');
    for (char ch : raw) {
        if (ch == '%' || ch == '_' || ch == '\\') {
            pattern.push_back('\\');
        }
        pattern.push_back(ch);
    }
    pattern.push_back('%');
    return pattern;
}

[[nodiscard]] bool bind_utf8(sqlite3_stmt* stmt, int index, std::string_view value) {
    return sqlite3_bind_text(stmt, index, value.data(), static_cast<int>(value.size()),
                             SQLITE_TRANSIENT) == SQLITE_OK;
}

[[nodiscard]] bool column_exists(sqlite3* db, std::string_view table, std::string_view column) {
    const std::string sql = "PRAGMA table_info(" + std::string(table) + ")";
    auto stmt_res = prepare_stmt(db, sql);
    if (!stmt_res) {
        return false;
    }
    sqlite3_stmt* stmt = stmt_res->get();
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const unsigned char* name_ptr = sqlite3_column_text(stmt, 1);
        const int bytes = sqlite3_column_bytes(stmt, 1);
        if (name_ptr != nullptr && bytes > 0) {
            const std::string_view name(reinterpret_cast<const char*>(name_ptr),
                                        static_cast<std::size_t>(bytes));
            if (name == column) {
                return true;
            }
        }
    }
    return false;
}

[[nodiscard]] QString format_ref_authors_list(const QStringList& names) {
    if (names.size() > 4) {
        return names.mid(0, 3).join(QStringLiteral(", ")) + QStringLiteral(" et al.");
    }
    return names.join(QStringLiteral(", "));
}

[[nodiscard]] QString parse_ref_authors_json(const QString& raw_json) {
    if (raw_json.trimmed().isEmpty()) {
        return {};
    }
    const QJsonDocument doc = QJsonDocument::fromJson(raw_json.toUtf8());
    if (!doc.isArray()) {
        return {};
    }
    QStringList names;
    const QJsonArray arr = doc.array();
    for (const QJsonValue& val : arr) {
        if (!val.isObject()) {
            continue;
        }
        const QJsonObject obj = val.toObject();
        const QString first = obj.value(QStringLiteral("first_name")).toString().trimmed();
        const QString last = obj.value(QStringLiteral("last_name")).toString().trimmed();
        if (!last.isEmpty() && !first.isEmpty()) {
            names.append(first + QLatin1Char(' ') + last);
        } else if (!last.isEmpty()) {
            names.append(last);
        } else if (!first.isEmpty()) {
            names.append(first);
        }
    }
    return format_ref_authors_list(names);
}

[[nodiscard]] bool is_ascii_boundary(const QString& text, qsizetype pos, qsizetype len) {
    if (len <= 0) {
        return false;
    }
    const bool need_left = text[pos].isLetterOrNumber();
    const bool need_right = text[pos + len - 1].isLetterOrNumber();
    const bool left_ok = !need_left || pos == 0 || !text[pos - 1].isLetterOrNumber();
    const qsizetype end = pos + len;
    const bool right_ok = !need_right || end == text.size() || !text[end].isLetterOrNumber();
    return left_ok && right_ok;
}

[[nodiscard]] std::vector<TextSnippet> extract_direct_snippets(
    const QString& text,
    const QString& field_name,
    const std::vector<SearchTerm>& terms,
    int max_snippets) {
    std::vector<TextSnippet> snippets;
    if (text.trimmed().isEmpty() || terms.empty() || max_snippets <= 0) {
        return snippets;
    }

    const QString norm = text.simplified();
    if (norm.isEmpty()) {
        return snippets;
    }

    const QString lower = norm.toLower();
    struct HitRange {
        qsizetype start = 0;
        qsizetype end = 0;
        QString term;
    };
    std::vector<HitRange> hits;

    bool used_phrase = false;
    if (terms.size() > 1) {
        QStringList parts;
        parts.reserve(static_cast<qsizetype>(terms.size()));
        for (const SearchTerm& t : terms) {
            const QString part =
                QString::fromUtf8(t.text.data(), static_cast<int>(t.text.size())).simplified();
            if (!part.isEmpty()) {
                parts.append(part);
            }
        }
        if (parts.size() > 1) {
            const QString phrase_lower = parts.join(QLatin1Char(' ')).toLower();
            qsizetype pos = 0;
            while ((pos = lower.indexOf(phrase_lower, pos)) != -1) {
                if (is_ascii_boundary(lower, pos, phrase_lower.size())) {
                    const qsizetype word_end = pos + phrase_lower.size();
                    hits.push_back(HitRange{pos, word_end, norm.mid(pos, word_end - pos)});
                    if (static_cast<int>(hits.size()) >= max_snippets) {
                        break;
                    }
                    pos = word_end;
                } else {
                    ++pos;
                }
            }
            used_phrase = !hits.empty();
        }
    }

    if (!used_phrase) {
        std::vector<std::vector<HitRange>> per_term_hits;
        per_term_hits.reserve(terms.size());
        const int per_term_cap = std::max(max_snippets * 2, 16);

        for (const SearchTerm& t : terms) {
            const QString needle =
                QString::fromUtf8(t.text.data(), static_cast<int>(t.text.size()))
                    .simplified()
                    .toLower();
            if (needle.size() < 2) {
                continue;
            }
            std::vector<HitRange> term_hits;
            qsizetype pos = 0;
            while ((pos = lower.indexOf(needle, pos)) != -1) {
                if (!t.exact || is_ascii_boundary(lower, pos, needle.size())) {
                    qsizetype word_end = pos + needle.size();
                    if (!t.exact) {
                        while (word_end < norm.size() && norm[word_end].isLetterOrNumber()) {
                            ++word_end;
                        }
                    }
                    term_hits.push_back(HitRange{pos, word_end, norm.mid(pos, word_end - pos)});
                    if (static_cast<int>(term_hits.size()) >= per_term_cap) {
                        break;
                    }
                    pos = word_end;
                } else {
                    ++pos;
                }
            }
            if (!term_hits.empty()) {
                per_term_hits.push_back(std::move(term_hits));
            }
        }

        std::vector<std::size_t> cursors(per_term_hits.size(), 0);
        while (static_cast<int>(hits.size()) < max_snippets) {
            bool added_any = false;
            for (std::size_t ti = 0; ti < per_term_hits.size(); ++ti) {
                const auto& th = per_term_hits[ti];
                while (cursors[ti] < th.size()) {
                    const HitRange& cand = th[cursors[ti]++];
                    const bool overlaps =
                        std::any_of(hits.begin(), hits.end(), [&](const HitRange& prev) {
                            return cand.start < prev.end && cand.end > prev.start;
                        });
                    if (!overlaps) {
                        hits.push_back(cand);
                        added_any = true;
                        break;
                    }
                }
                if (static_cast<int>(hits.size()) >= max_snippets) {
                    break;
                }
            }
            if (!added_any) {
                break;
            }
        }

        std::sort(hits.begin(), hits.end(), [](const HitRange& a, const HitRange& b) {
            return a.start < b.start;
        });
    }

    constexpr qsizetype kWindowHalf = 65;
    for (const HitRange& h : hits) {
        qsizetype win_start = std::max<qsizetype>(0, h.start - kWindowHalf);
        qsizetype win_end = std::min<qsizetype>(norm.size(), h.end + kWindowHalf);
        if (win_start > 0) {
            const qsizetype sp = norm.indexOf(QLatin1Char(' '), win_start);
            if (sp != -1 && sp < h.start) {
                win_start = sp + 1;
            }
        }
        if (win_end < norm.size()) {
            const qsizetype sp = norm.lastIndexOf(QLatin1Char(' '), win_end);
            if (sp > h.end) {
                win_end = sp;
            }
        }

        const QString before = norm.mid(win_start, h.start - win_start);
        const QString match = norm.mid(h.start, h.end - h.start);
        const QString after = norm.mid(h.end, win_end - h.end);

        QString html;
        if (win_start > 0) {
            html.append(QStringLiteral("..."));
        }
        html.append(before.toHtmlEscaped());
        html.append(QStringLiteral("<b>"));
        html.append(match.toHtmlEscaped());
        html.append(QStringLiteral("</b>"));
        html.append(after.toHtmlEscaped());
        if (win_end < norm.size()) {
            html.append(QStringLiteral("..."));
        }

        const QString term_lower = h.term.toLower();
        int occ_idx = 0;
        if (!term_lower.isEmpty()) {
            qsizetype scan_pos = 0;
            while ((scan_pos = lower.indexOf(term_lower, scan_pos)) != -1 && scan_pos < h.start) {
                ++occ_idx;
                scan_pos += term_lower.size();
            }
        }

        TextSnippet snip;
        snip.field = field_name;
        snip.html = std::move(html);
        snip.search_term = h.term;
        snip.context_plain = before + match + after;
        snip.occurrence_index = occ_idx;
        snippets.push_back(std::move(snip));
    }
    return snippets;
}

[[nodiscard]] bool table_exists(sqlite3* db, std::string_view name) {
    auto stmt_res = prepare_stmt(
        db, "SELECT 1 FROM sqlite_master WHERE type='table' AND name=?1 LIMIT 1");
    if (!stmt_res) {
        return false;
    }
    sqlite3_stmt* stmt = stmt_res->get();
    if (!bind_utf8(stmt, 1, name)) {
        return false;
    }
    return sqlite3_step(stmt) == SQLITE_ROW;
}

[[nodiscard]] std::unordered_set<std::string> fetch_table_columns(sqlite3* db,
                                                                  std::string_view table) {
    std::unordered_set<std::string> cols;
    const std::string sql = "PRAGMA table_info(" + std::string(table) + ")";
    auto stmt_res = prepare_stmt(db, sql);
    if (!stmt_res) {
        return cols;
    }
    sqlite3_stmt* stmt = stmt_res->get();
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const unsigned char* name_ptr = sqlite3_column_text(stmt, 1);
        const int bytes = sqlite3_column_bytes(stmt, 1);
        if (name_ptr != nullptr && bytes > 0) {
            cols.emplace(reinterpret_cast<const char*>(name_ptr),
                         static_cast<std::size_t>(bytes));
        }
    }
    return cols;
}

[[nodiscard]] Database::SchemaCaps probe_schema_caps(sqlite3* db) {
    Database::SchemaCaps caps;

    std::unordered_set<std::string> tables;
    if (auto tbl_stmt = prepare_stmt(db, "SELECT name FROM sqlite_master WHERE type='table'")) {
        sqlite3_stmt* stmt = tbl_stmt->get();
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            const unsigned char* name_ptr = sqlite3_column_text(stmt, 0);
            const int bytes = sqlite3_column_bytes(stmt, 0);
            if (name_ptr != nullptr && bytes > 0) {
                tables.emplace(reinterpret_cast<const char*>(name_ptr),
                               static_cast<std::size_t>(bytes));
            }
        }
    }

    caps.has_references_graph = tables.contains("references_graph");
    caps.has_document_chunks = tables.contains("document_chunks");
    caps.has_document_embeddings = tables.contains("document_embeddings");
    caps.has_document_projections = tables.contains("document_projections");
    caps.has_document_authors = tables.contains("document_authors");
    caps.has_document_keywords = tables.contains("document_keywords");
    caps.has_documents_fts = tables.contains("documents_fts");

    const auto doc_cols = fetch_table_columns(db, "documents");
    caps.has_abstract_text_col = doc_cols.contains("abstract_text");
    caps.has_enrichment_cols =
        doc_cols.contains("processing_status") && doc_cols.contains("tags");
    caps.has_journal_vol_pages =
        doc_cols.contains("journal") && doc_cols.contains("volume") && doc_cols.contains("pages");
    caps.has_arxiv_id_col = doc_cols.contains("arxiv_id");
    caps.has_isbn_col = doc_cols.contains("isbn");
    caps.has_created_at_col = doc_cols.contains("created_at");
    caps.has_updated_at_col = doc_cols.contains("updated_at");
    caps.has_tex_content_col = doc_cols.contains("tex_content");
    caps.has_decompiled_content_col = doc_cols.contains("decompiled_content");
    caps.has_pdftotext_content_col = doc_cols.contains("pdftotext_content");
    caps.has_document_type_col = doc_cols.contains("document_type");
    caps.has_publisher_col = doc_cols.contains("publisher");
    caps.has_doi_col = doc_cols.contains("doi");

    if (caps.has_references_graph) {
        const auto ref_cols = fetch_table_columns(db, "references_graph");
        caps.has_ref_ext_cols =
            ref_cols.contains("doi") && ref_cols.contains("arxiv_id") && ref_cols.contains("title");
        caps.has_ref_full_cols =
            caps.has_ref_ext_cols && ref_cols.contains("raw_citation") &&
            ref_cols.contains("authors_json") && ref_cols.contains("year") &&
            ref_cols.contains("venue");
    }

    return caps;
}

[[nodiscard]] std::shared_ptr<const std::unordered_map<std::string, EnrichmentStatus>>
load_enrichment_status_cache(sqlite3* db) {
    auto stmt_res = prepare_stmt(
        db, "SELECT id, COALESCE(processing_status, ''), COALESCE(tags, '') FROM documents");
    if (!stmt_res) {
        return {};
    }

    auto status_map = std::make_shared<std::unordered_map<std::string, EnrichmentStatus>>();
    sqlite3_stmt* stmt = stmt_res->get();
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const unsigned char* id_ptr = sqlite3_column_text(stmt, 0);
        const int id_bytes = sqlite3_column_bytes(stmt, 0);
        if (id_ptr == nullptr || id_bytes <= 0) {
            continue;
        }
        const unsigned char* ps_ptr = sqlite3_column_text(stmt, 1);
        const int ps_bytes = sqlite3_column_bytes(stmt, 1);
        const unsigned char* tags_ptr = sqlite3_column_text(stmt, 2);
        const int tags_bytes = sqlite3_column_bytes(stmt, 2);

        const std::string_view ps =
            (ps_ptr != nullptr && ps_bytes > 0)
                ? std::string_view(reinterpret_cast<const char*>(ps_ptr),
                                   static_cast<std::size_t>(ps_bytes))
                : std::string_view{};
        const std::string_view tags =
            (tags_ptr != nullptr && tags_bytes > 0)
                ? std::string_view(reinterpret_cast<const char*>(tags_ptr),
                                   static_cast<std::size_t>(tags_bytes))
                : std::string_view{};

        status_map->emplace(
            std::string(reinterpret_cast<const char*>(id_ptr), static_cast<std::size_t>(id_bytes)),
            Database::classify_enrichment_status(ps, tags));
    }
    return status_map;
}

[[nodiscard]] std::expected<SqlitePtr, std::string> open_readonly_connection(
    const std::filesystem::path& path) {
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        return std::unexpected("Database not found: " + path.string());
    }

    sqlite3* raw = nullptr;
    const std::string path_str = path.string();
    const int rc = sqlite3_open_v2(path_str.c_str(), &raw, SQLITE_OPEN_READONLY, nullptr);
    SqlitePtr db(raw);
    if (rc != SQLITE_OK) {
        const std::string err = db ? sqlite3_errmsg(db.get()) : sqlite3_errstr(rc);
        return std::unexpected("Failed to open SQLite database '" + path_str + "': " + err);
    }

    sqlite3_busy_timeout(db.get(), 2000);
    if (sqlite3_create_function_v2(db.get(), "mouse_exact_match", 2,
                                   SQLITE_UTF8 | SQLITE_DETERMINISTIC, nullptr, &sqlite_exact_match,
                                   nullptr, nullptr, nullptr) != SQLITE_OK) {
        return std::unexpected(std::string("Failed to register SQLite exact-match function: ") +
                               sqlite3_errmsg(db.get()));
    }
    if (sqlite3_create_function_v2(db.get(), "mouse_enrichment_status", 2,
                                   SQLITE_UTF8 | SQLITE_DETERMINISTIC, nullptr,
                                   &sqlite_enrichment_status, nullptr, nullptr,
                                   nullptr) != SQLITE_OK) {
        return std::unexpected(
            std::string("Failed to register SQLite enrichment-status function: ") +
            sqlite3_errmsg(db.get()));
    }
    return db;
}

[[nodiscard]] bool is_stopword(std::string_view tok) noexcept {
    constexpr std::array<std::string_view, 24> kStops{{
        "the", "and", "for", "with", "from", "using", "via", "into",
        "that", "this", "are", "was", "were", "can", "not", "all",
        "our", "its", "their", "based", "study", "analysis", "new", "method",
    }};
    for (std::string_view s : kStops) {
        if (tok == s) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] std::vector<std::string> extract_title_keywords(std::string_view title) {
    std::vector<std::string> out;
    std::string cur;
    auto flush = [&]() {
        if (cur.size() >= 3 && !is_stopword(cur) &&
            std::find(out.begin(), out.end(), cur) == out.end()) {
            out.push_back(cur);
        }
        cur.clear();
    };
    for (unsigned char ch : title) {
        if (std::isalnum(ch) != 0) {
            cur.push_back(static_cast<char>(std::tolower(ch)));
        } else {
            flush();
            if (out.size() >= 12) {
                break;
            }
        }
    }
    if (out.size() < 12) {
        flush();
    }
    return out;
}

}  // namespace

std::string search_fields_label(SearchField fields) {
    if ((fields & SearchField::All) == SearchField::All) {
        return "All";
    }

    struct LabelEntry {
        SearchField flag;
        std::string_view name;
    };
    constexpr std::array<LabelEntry, 5> kLabels{{
        {SearchField::Author, "Author"},
        {SearchField::Title, "Title"},
        {SearchField::Abstract, "Abstract"},
        {SearchField::Text, "Text"},
        {SearchField::Keyword, "Keyword"},
    }};

    std::string out;
    for (const auto& entry : kLabels) {
        if (has_field(fields, entry.flag)) {
            if (!out.empty()) {
                out.push_back('+');
            }
            out.append(entry.name);
        }
    }
    return out.empty() ? "None" : out;
}

std::filesystem::path Database::default_db_path() {
    if (const QByteArray home = qgetenv("HOME"); !home.isEmpty()) {
        return std::filesystem::path(home.constData()) / ".mouse" / "mouse.db";
    }
    return std::filesystem::path("./mouse.db");
}

std::expected<Database, std::string> Database::open_readonly(const std::filesystem::path& path) {
    auto conn = open_readonly_connection(path);
    if (!conn) {
        return std::unexpected(conn.error());
    }

    const SchemaCaps caps = probe_schema_caps(conn->get());
    std::shared_ptr<const std::unordered_map<std::string, EnrichmentStatus>> enrichment_cache;
    if (caps.has_enrichment_cols) {
        enrichment_cache = load_enrichment_status_cache(conn->get());
    }

    return Database(std::move(*conn), caps, std::move(enrichment_cache));
}

std::expected<Database, std::string> Database::open_readonly_lightweight(
    const std::filesystem::path& path,
    const SchemaCaps& caps) {
    auto conn = open_readonly_connection(path);
    if (!conn) {
        return std::unexpected(conn.error());
    }
    return Database(std::move(*conn), caps, nullptr);
}

EnrichmentStatus Database::classify_enrichment_status(
    std::string_view processing_status,
    std::string_view tags_json) noexcept {
    auto contains_ci = [](std::string_view hay, std::string_view needle) noexcept {
        if (hay.size() < needle.size()) {
            return false;
        }
        return std::search(hay.begin(), hay.end(), needle.begin(), needle.end(),
                           [](char a, char b) {
                               return std::tolower(static_cast<unsigned char>(a)) ==
                                      std::tolower(static_cast<unsigned char>(b));
                           }) != hay.end();
    };
    auto equals_ci = [](std::string_view a, std::string_view b) noexcept {
        return a.size() == b.size() &&
               std::equal(a.begin(), a.end(), b.begin(), [](char ca, char cb) {
                   return std::tolower(static_cast<unsigned char>(ca)) ==
                          std::tolower(static_cast<unsigned char>(cb));
               });
    };

    if (processing_status.empty() && tags_json.empty()) {
        return EnrichmentStatus::Enriched;
    }
    if (equals_ci(processing_status, "Enriched") ||
        contains_ci(tags_json, "\"enriched_by:api\"") ||
        contains_ci(tags_json, "\"enriched_by:gemini\"") ||
        contains_ci(tags_json, "\"stage2:api\"") ||
        contains_ci(tags_json, "\"stage2:gemini\"")) {
        return EnrichmentStatus::Enriched;
    }
    if (contains_ci(tags_json, "\"enrich:gemini_attempted\"") ||
        contains_ci(tags_json, "\"enrich:api_attempted\"")) {
        return EnrichmentStatus::Unresolved;
    }
    return EnrichmentStatus::Pending;
}

void Database::attach_enrichment_status(std::vector<Paper>& papers) const {
    if (!caps_.has_enrichment_cols || !enrichment_status_cache_ || papers.empty()) {
        return;
    }

    for (Paper& p : papers) {
        if (const auto it = enrichment_status_cache_->find(p.id.toUtf8().toStdString());
            it != enrichment_status_cache_->end()) {
            p.enrichment_status = it->second;
        }
    }
}

int Database::count_unembedded_documents() const {
    if (!db_) {
        return 0;
    }
    std::string sql =
        "SELECT COUNT(*) FROM documents d "
        "WHERE (d.file_path IS NOT NULL AND TRIM(d.file_path) != '') "
        "  AND (LENGTH(TRIM(COALESCE(d.fulltext_content, ''))) > 0 "
        "    OR LENGTH(TRIM(COALESCE(d.pdftotext_content, ''))) > 0 "
        "    OR LENGTH(TRIM(COALESCE(d.tex_content, ''))) > 0 "
        "    OR LENGTH(TRIM(COALESCE(d.decompiled_content, ''))) > 0)";
    if (caps_.has_document_chunks || caps_.has_document_embeddings) {
        sql.append(" AND NOT (");
        bool added = false;
        if (caps_.has_document_chunks) {
            sql.append("EXISTS (SELECT 1 FROM document_chunks c WHERE c.document_id = d.id)");
            added = true;
        }
        if (caps_.has_document_embeddings) {
            if (added) {
                sql.append(" OR ");
            }
            sql.append(
                "EXISTS (SELECT 1 FROM document_embeddings e WHERE e.document_id = d.id)");
        }
        sql.push_back(')');
    }
    sqlite3_stmt* raw_stmt = nullptr;
    if (sqlite3_prepare_v2(db_.get(), sql.c_str(), -1, &raw_stmt, nullptr) != SQLITE_OK) {
        return 0;
    }
    StmtPtr stmt(raw_stmt);
    if (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        return sqlite3_column_int(stmt.get(), 0);
    }
    return 0;
}

ParsedSearch Database::parse_search_input(std::string_view raw_input,
                                          SearchField default_fields) noexcept {
    const std::string_view trimmed = trim_leading_ascii_space(raw_input);

    struct PrefixMapping {
        std::string_view prefix;
        SearchField field;
    };
    constexpr std::array<PrefixMapping, 7> kPrefixes{{
        {"author:", SearchField::Author},
        {"title:", SearchField::Title},
        {"abstract:", SearchField::Abstract},
        {"abs:", SearchField::Abstract},
        {"text:", SearchField::Text},
        {"keyword:", SearchField::Keyword},
        {"kw:", SearchField::Keyword},
    }};

    for (const auto& entry : kPrefixes) {
        if (starts_with_ci(trimmed, entry.prefix)) {
            const std::string_view rest =
                trim_leading_ascii_space(trimmed.substr(entry.prefix.size()));
            return ParsedSearch{entry.field, rest};
        }
    }

    return ParsedSearch{any(default_fields) ? default_fields : SearchField::DefaultFields, trimmed};
}

std::vector<SearchTerm> Database::parse_search_terms(std::string_view raw_input) {
    std::vector<SearchTerm> terms;
    std::size_t i = 0;
    const std::size_t n = raw_input.size();

    while (i < n) {
        while (i < n && is_ascii_space(raw_input[i])) {
            ++i;
        }
        if (i >= n) {
            break;
        }

        if (raw_input[i] == '"') {
            ++i;
            std::string inner;
            while (i < n) {
                if (raw_input[i] == '"') {
                    if (i + 1 < n && raw_input[i + 1] == '"') {
                        inner.push_back('"');
                        i += 2;
                    } else {
                        ++i;
                        break;
                    }
                } else {
                    inner.push_back(raw_input[i++]);
                }
            }
            std::string cleaned = trim_ascii_space_copy(inner);
            if (!cleaned.empty()) {
                terms.push_back(SearchTerm{std::move(cleaned), true});
            }
        } else {
            const std::size_t start = i;
            while (i < n && !is_ascii_space(raw_input[i]) && raw_input[i] != '"') {
                ++i;
            }
            if (i > start) {
                terms.push_back(SearchTerm{std::string(raw_input.substr(start, i - start)), false});
            }
        }
    }

    return terms;
}

bool Database::exact_word_match(std::string_view haystack, std::string_view needle) {
    if (haystack.empty() || needle.empty()) {
        return false;
    }

    const QString h =
        QString::fromUtf8(haystack.data(), static_cast<int>(haystack.size())).simplified().toLower();
    const QString n =
        QString::fromUtf8(needle.data(), static_cast<int>(needle.size())).simplified().toLower();
    if (h.isEmpty() || n.isEmpty() || n.size() > h.size()) {
        return false;
    }

    const bool need_left = n.front().isLetterOrNumber();
    const bool need_right = n.back().isLetterOrNumber();

    qsizetype pos = 0;
    while ((pos = h.indexOf(n, pos)) != -1) {
        const bool left_ok = !need_left || pos == 0 || !h[pos - 1].isLetterOrNumber();
        const qsizetype end = pos + n.size();
        const bool right_ok = !need_right || end == h.size() || !h[end].isLetterOrNumber();
        if (left_ok && right_ok) {
            return true;
        }
        ++pos;
    }
    return false;
}

std::string Database::build_fts_query(std::string_view raw_input, SearchField fields) {
    const auto terms = parse_search_terms(raw_input);
    const std::string prefix = fts_column_prefix(fields);

    std::string out;
    for (const SearchTerm& term : terms) {
        if (!out.empty()) {
            out.push_back(' ');
        }
        out.append(format_fts_term(term, prefix));
    }
    return out;
}

std::expected<std::vector<Paper>, std::string> Database::list_all() const {
    std::string sql =
        "SELECT d.id, d.title, d.year, ";
    sql.append(venue_display_sql_expr(caps_));
    sql.append(
        ", d.file_path, d.has_et_al, "
        "COALESCE((SELECT GROUP_CONCAT(COALESCE(NULLIF(TRIM(a.last_name), ''), TRIM(a.first_name)), ', ' ORDER BY a.position) "
        "          FROM document_authors a WHERE a.document_id = d.id), ''), ");
    sql.append(created_at_sql_expr(caps_));
    sql.append(
        "\nFROM documents d\n"
        "ORDER BY COALESCE(d.year, 0) DESC, d.title COLLATE NOCASE ASC");
    auto stmt_res = prepare_stmt(db_.get(), sql);
    if (!stmt_res) {
        return std::unexpected(stmt_res.error());
    }
    auto papers = collect_papers(db_.get(), stmt_res->get());
    if (papers) {
        attach_enrichment_status(*papers);
    }
    return papers;
}

namespace {

using SqlBind = std::variant<std::string, int>;

[[nodiscard]] bool bind_all_and_limit(sqlite3* db,
                                      sqlite3_stmt* stmt,
                                      const std::vector<SqlBind>& binds,
                                      int limit) {
    int idx = 1;
    for (const SqlBind& val : binds) {
        bool ok = false;
        if (const auto* s = std::get_if<std::string>(&val)) {
            ok = bind_utf8(stmt, idx++, *s);
        } else if (const auto* n = std::get_if<int>(&val)) {
            ok = (sqlite3_bind_int(stmt, idx++, *n) == SQLITE_OK);
        }
        if (!ok) {
            (void)db;
            return false;
        }
    }
    return sqlite3_bind_int(stmt, idx, limit) == SQLITE_OK;
}

[[nodiscard]] std::string to_lower_ascii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char ch : sv) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    return out;
}

void append_text_match_expr(std::string_view col_expr,
                            std::string_view value,
                            bool exact,
                            std::string& sql,
                            std::vector<SqlBind>& binds) {
    if (exact) {
        sql.append("mouse_exact_match(");
        sql.append(col_expr);
        sql.append(", ?)");
        binds.emplace_back(std::string(value));
    } else {
        sql.append(col_expr);
        sql.append(" LIKE ? ESCAPE '\\'");
        binds.emplace_back(escape_like_pattern(value));
    }
}

void append_ci_exact_or_like(std::string_view col_expr,
                             std::string_view value,
                             bool exact,
                             std::string& sql,
                             std::vector<SqlBind>& binds) {
    if (exact) {
        sql.append("LOWER(COALESCE(");
        sql.append(col_expr);
        sql.append(", '')) = LOWER(?)");
        binds.emplace_back(std::string(value));
    } else {
        sql.append("COALESCE(");
        sql.append(col_expr);
        sql.append(", '') LIKE ? ESCAPE '\\'");
        binds.emplace_back(escape_like_pattern(value));
    }
}

void append_non_empty_text_col_checks(const Database::SchemaCaps& caps,
                                      std::string_view alias,
                                      std::string& sql) {
    std::vector<std::string> cols;
    cols.push_back(std::string(alias) + "fulltext_content");
    if (caps.has_pdftotext_content_col) {
        cols.push_back(std::string(alias) + "pdftotext_content");
    }
    if (caps.has_tex_content_col) {
        cols.push_back(std::string(alias) + "tex_content");
    }
    if (caps.has_decompiled_content_col) {
        cols.push_back(std::string(alias) + "decompiled_content");
    }
    sql.push_back('(');
    for (std::size_t i = 0; i < cols.size(); ++i) {
        if (i > 0) {
            sql.append(" OR ");
        }
        sql.push_back('(');
        sql.append(cols[i]);
        sql.append(" IS NOT NULL AND TRIM(");
        sql.append(cols[i]);
        sql.append(") != '')");
    }
    sql.push_back(')');
}

void append_text_cols_match(const Database::SchemaCaps& caps,
                            std::string_view value,
                            bool exact,
                            std::string& sql,
                            std::vector<SqlBind>& binds) {
    std::vector<std::string_view> cols;
    cols.push_back("d.fulltext_content");
    if (caps.has_pdftotext_content_col) {
        cols.push_back("d.pdftotext_content");
    }
    if (caps.has_tex_content_col) {
        cols.push_back("d.tex_content");
    }
    if (caps.has_decompiled_content_col) {
        cols.push_back("d.decompiled_content");
    }
    sql.push_back('(');
    for (std::size_t i = 0; i < cols.size(); ++i) {
        if (i > 0) {
            sql.append(" OR ");
        }
        append_text_match_expr(cols[i], value, exact, sql, binds);
    }
    sql.push_back(')');
}

void compile_predicate_sql(const QueryPredicate& pred,
                           SearchField default_fields,
                           const Database::SchemaCaps& caps,
                           bool allow_fts,
                           std::string& sql,
                           std::vector<SqlBind>& binds) {
    const SearchField effective = any(default_fields) ? default_fields : SearchField::DefaultFields;
    const bool use_fts = allow_fts && caps.has_documents_fts;
    const SearchTerm term{pred.value, pred.exact};

    switch (pred.kind) {
        case QualifierKind::FreeText: {
            if (use_fts && !has_field(effective, SearchField::Author) &&
                !has_field(effective, SearchField::Keyword)) {
                const std::string col_prefix = fts_column_prefix(effective);
                const auto fts_cols = active_fts_columns(effective);
                sql.append("d.id IN (SELECT id FROM documents_fts WHERE documents_fts MATCH ?");
                binds.emplace_back(format_fts_term(term, col_prefix));
                if (pred.exact) {
                    sql.append(" AND ");
                    sql.append(build_fts_exact_predicate(fts_cols, ""));
                    for (std::size_t c = 0; c < fts_cols.size(); ++c) {
                        binds.emplace_back(pred.value);
                    }
                }
                sql.push_back(')');
                return;
            }
            if (use_fts) {
                const std::string col_prefix = fts_column_prefix(effective);
                const auto fts_cols = active_fts_columns(effective);
                const bool inc_auth =
                    has_field(effective, SearchField::Author) && caps.has_document_authors;
                const bool inc_kw =
                    has_field(effective, SearchField::Keyword) && caps.has_document_keywords;

                sql.append("d.id IN (");
                bool has_branch = false;
                if (inc_auth) {
                    sql.append("SELECT document_id FROM document_authors a WHERE ");
                    append_text_match_expr("a.first_name || ' ' || a.last_name", pred.value,
                                           pred.exact, sql, binds);
                    has_branch = true;
                }
                if (inc_kw) {
                    if (has_branch) {
                        sql.append(" UNION ");
                    }
                    sql.append("SELECT document_id FROM document_keywords k WHERE ");
                    append_text_match_expr("k.keyword", pred.value, pred.exact, sql, binds);
                    has_branch = true;
                }
                if (has_branch) {
                    sql.append(" UNION ");
                }
                sql.append("SELECT id FROM documents_fts WHERE documents_fts MATCH ?");
                binds.emplace_back(format_fts_term(term, col_prefix));
                if (pred.exact) {
                    sql.append(" AND ");
                    sql.append(build_fts_exact_predicate(fts_cols, ""));
                    for (std::size_t c = 0; c < fts_cols.size(); ++c) {
                        binds.emplace_back(pred.value);
                    }
                }
                sql.push_back(')');
                return;
            }

            // LIKE fallback
            std::vector<std::string> parts;
            std::vector<SqlBind> local_binds;
            auto add_part = [&](auto fn) {
                std::string p;
                fn(p, local_binds);
                parts.push_back(std::move(p));
            };
            if (has_field(effective, SearchField::Author) && caps.has_document_authors) {
                add_part([&](std::string& p, std::vector<SqlBind>& b) {
                    p.append("EXISTS (SELECT 1 FROM document_authors a WHERE a.document_id = d.id AND ");
                    append_text_match_expr("a.first_name || ' ' || a.last_name", pred.value,
                                           pred.exact, p, b);
                    p.push_back(')');
                });
            }
            if (has_field(effective, SearchField::Title)) {
                add_part([&](std::string& p, std::vector<SqlBind>& b) {
                    append_text_match_expr("d.title", pred.value, pred.exact, p, b);
                });
            }
            if (has_field(effective, SearchField::Abstract)) {
                add_part([&](std::string& p, std::vector<SqlBind>& b) {
                    append_text_match_expr("COALESCE(d.abstract_text, '')", pred.value, pred.exact,
                                           p, b);
                });
            }
            if (has_field(effective, SearchField::Text)) {
                add_part([&](std::string& p, std::vector<SqlBind>& b) {
                    append_text_cols_match(caps, pred.value, pred.exact, p, b);
                });
            }
            if (has_field(effective, SearchField::Keyword) && caps.has_document_keywords) {
                add_part([&](std::string& p, std::vector<SqlBind>& b) {
                    p.append("EXISTS (SELECT 1 FROM document_keywords k WHERE k.document_id = d.id AND ");
                    append_text_match_expr("k.keyword", pred.value, pred.exact, p, b);
                    p.push_back(')');
                });
            }
            if (parts.empty()) {
                sql.push_back('0');
                return;
            }
            sql.push_back('(');
            for (std::size_t i = 0; i < parts.size(); ++i) {
                if (i > 0) {
                    sql.append(" OR ");
                }
                sql.append(parts[i]);
            }
            sql.push_back(')');
            binds.insert(binds.end(), std::make_move_iterator(local_binds.begin()),
                         std::make_move_iterator(local_binds.end()));
            return;
        }

        case QualifierKind::Author: {
            if (!caps.has_document_authors && !use_fts) {
                sql.push_back('0');
                return;
            }
            sql.push_back('(');
            bool has_branch = false;
            if (caps.has_document_authors) {
                sql.append("EXISTS (SELECT 1 FROM document_authors a WHERE a.document_id = d.id AND ");
                append_text_match_expr("a.first_name || ' ' || a.last_name", pred.value, pred.exact,
                                       sql, binds);
                sql.push_back(')');
                has_branch = true;
            }
            if (use_fts) {
                if (has_branch) {
                    sql.append(" OR (NOT EXISTS (SELECT 1 FROM document_authors a WHERE a.document_id = d.id) AND ");
                }
                sql.append("d.id IN (SELECT id FROM documents_fts WHERE documents_fts MATCH ?");
                binds.emplace_back(format_fts_term(term, "authors : "));
                if (pred.exact) {
                    sql.append(" AND mouse_exact_match(authors, ?)");
                    binds.emplace_back(pred.value);
                }
                sql.push_back(')');
                if (has_branch) {
                    sql.push_back(')');
                }
            }
            sql.push_back(')');
            return;
        }

        case QualifierKind::Title: {
            if (use_fts) {
                sql.append("d.id IN (SELECT id FROM documents_fts WHERE documents_fts MATCH ?");
                binds.emplace_back(format_fts_term(term, "title : "));
                if (pred.exact) {
                    sql.append(" AND mouse_exact_match(title, ?)");
                    binds.emplace_back(pred.value);
                }
                sql.push_back(')');
            } else {
                append_text_match_expr("d.title", pred.value, pred.exact, sql, binds);
            }
            return;
        }

        case QualifierKind::Abstract: {
            if (use_fts) {
                sql.append("d.id IN (SELECT id FROM documents_fts WHERE documents_fts MATCH ?");
                binds.emplace_back(format_fts_term(term, "abstract_text : "));
                if (pred.exact) {
                    sql.append(" AND mouse_exact_match(abstract_text, ?)");
                    binds.emplace_back(pred.value);
                }
                sql.push_back(')');
            } else {
                append_text_match_expr("COALESCE(d.abstract_text, '')", pred.value, pred.exact, sql,
                                       binds);
            }
            return;
        }

        case QualifierKind::Text: {
            if (use_fts) {
                sql.append("d.id IN (SELECT id FROM documents_fts WHERE documents_fts MATCH ?");
                binds.emplace_back(format_fts_term(term, "fulltext_content : "));
                if (pred.exact) {
                    sql.append(" AND mouse_exact_match(fulltext_content, ?)");
                    binds.emplace_back(pred.value);
                }
                sql.push_back(')');
            } else {
                append_text_cols_match(caps, pred.value, pred.exact, sql, binds);
            }
            return;
        }

        case QualifierKind::Keyword: {
            if (!caps.has_document_keywords) {
                sql.push_back('0');
                return;
            }
            sql.append("EXISTS (SELECT 1 FROM document_keywords k WHERE k.document_id = d.id AND ");
            append_text_match_expr("k.keyword", pred.value, pred.exact, sql, binds);
            sql.push_back(')');
            return;
        }

        case QualifierKind::Venue: {
            sql.push_back('(');
            append_text_match_expr("COALESCE(d.venue, '')", pred.value, pred.exact, sql, binds);
            sql.append(" OR ");
            append_text_match_expr("COALESCE(d.venue_short, '')", pred.value, pred.exact, sql,
                                   binds);
            if (caps.has_journal_vol_pages) {
                sql.append(" OR ");
                append_text_match_expr("COALESCE(d.journal, '')", pred.value, pred.exact, sql,
                                       binds);
            }
            sql.push_back(')');
            return;
        }

        case QualifierKind::Publisher: {
            if (!caps.has_publisher_col) {
                sql.push_back('0');
                return;
            }
            append_text_match_expr("COALESCE(d.publisher, '')", pred.value, pred.exact, sql, binds);
            return;
        }

        case QualifierKind::Tag: {
            if (!caps.has_enrichment_cols) {
                sql.push_back('0');
                return;
            }
            append_text_match_expr("COALESCE(d.tags, '')", pred.value, pred.exact, sql, binds);
            return;
        }

        case QualifierKind::Type: {
            if (!caps.has_document_type_col) {
                sql.push_back('0');
                return;
            }
            append_ci_exact_or_like("d.document_type", pred.value, pred.exact, sql, binds);
            return;
        }

        case QualifierKind::Doi: {
            if (!caps.has_doi_col) {
                sql.push_back('0');
                return;
            }
            append_ci_exact_or_like("d.doi", pred.value, pred.exact, sql, binds);
            return;
        }

        case QualifierKind::Arxiv: {
            if (!caps.has_arxiv_id_col) {
                sql.push_back('0');
                return;
            }
            append_ci_exact_or_like("d.arxiv_id", pred.value, pred.exact, sql, binds);
            return;
        }

        case QualifierKind::Year: {
            if (!pred.year.valid) {
                sql.push_back('0');
                return;
            }
            sql.append("(d.year IS NOT NULL");
            if (pred.year.min_year.has_value()) {
                sql.append(" AND d.year >= ?");
                binds.emplace_back(*pred.year.min_year);
            }
            if (pred.year.max_year.has_value()) {
                sql.append(" AND d.year <= ?");
                binds.emplace_back(*pred.year.max_year);
            }
            sql.push_back(')');
            return;
        }

        case QualifierKind::Has: {
            const std::string v = to_lower_ascii(pred.value);
            if (v == "pdf") {
                sql.append("(d.file_path IS NOT NULL AND TRIM(d.file_path) != '')");
            } else if (v == "abstract" || v == "abs") {
                sql.append("(d.abstract_text IS NOT NULL AND TRIM(d.abstract_text) != '')");
            } else if (v == "text" || v == "fulltext") {
                append_non_empty_text_col_checks(caps, "d.", sql);
            } else if (v == "tex") {
                if (caps.has_tex_content_col) {
                    sql.append("(d.tex_content IS NOT NULL AND TRIM(d.tex_content) != '')");
                } else {
                    sql.push_back('0');
                }
            } else if (v == "mathpix") {
                if (caps.has_decompiled_content_col) {
                    sql.append(
                        "((d.decompiled_content IS NOT NULL AND TRIM(d.decompiled_content) != '') "
                        "OR COALESCE(d.tags, '') LIKE '%\"fulltext:mathpix\"%')");
                } else {
                    sql.append("(COALESCE(d.tags, '') LIKE '%\"fulltext:mathpix\"%')");
                }
            } else if (v == "doi") {
                if (caps.has_doi_col) {
                    sql.append("(d.doi IS NOT NULL AND TRIM(d.doi) != '')");
                } else {
                    sql.push_back('0');
                }
            } else if (v == "arxiv") {
                if (caps.has_arxiv_id_col) {
                    sql.append("(d.arxiv_id IS NOT NULL AND TRIM(d.arxiv_id) != '')");
                } else {
                    sql.push_back('0');
                }
            } else if (v == "embedding" || v == "embeddings" || v == "emb") {
                if (!caps.has_document_chunks && !caps.has_document_embeddings) {
                    sql.push_back('0');
                } else {
                    sql.push_back('(');
                    bool added = false;
                    if (caps.has_document_chunks) {
                        sql.append(
                            "EXISTS (SELECT 1 FROM document_chunks c WHERE c.document_id = d.id)");
                        added = true;
                    }
                    if (caps.has_document_embeddings) {
                        if (added) {
                            sql.append(" OR ");
                        }
                        sql.append(
                            "EXISTS (SELECT 1 FROM document_embeddings e WHERE e.document_id = d.id)");
                    }
                    sql.push_back(')');
                }
            } else if (v == "refs" || v == "references") {
                if (caps.has_references_graph) {
                    sql.append(
                        "EXISTS (SELECT 1 FROM references_graph r WHERE r.source_document_id = d.id)");
                } else {
                    sql.push_back('0');
                }
            } else if (v == "citations" || v == "cited") {
                if (caps.has_references_graph) {
                    sql.append(
                        "EXISTS (SELECT 1 FROM references_graph r WHERE r.resolved_document_id = d.id AND r.source_document_id != d.id)");
                } else {
                    sql.push_back('0');
                }
            } else {
                sql.push_back('0');
            }
            return;
        }

        case QualifierKind::Is: {
            const std::string v = to_lower_ascii(pred.value);
            if (v == "embedded" || v == "unembedded") {
                if (!caps.has_document_chunks && !caps.has_document_embeddings) {
                    sql.push_back(v == "unembedded" ? '1' : '0');
                    return;
                }
                if (v == "unembedded") {
                    sql.append("NOT ");
                }
                sql.push_back('(');
                bool added = false;
                if (caps.has_document_chunks) {
                    sql.append(
                        "EXISTS (SELECT 1 FROM document_chunks c WHERE c.document_id = d.id)");
                    added = true;
                }
                if (caps.has_document_embeddings) {
                    if (added) {
                        sql.append(" OR ");
                    }
                    sql.append(
                        "EXISTS (SELECT 1 FROM document_embeddings e WHERE e.document_id = d.id)");
                }
                sql.push_back(')');
                return;
            }
            if (!caps.has_enrichment_cols) {
                sql.push_back(v == "enriched" ? '1' : '0');
                return;
            }
            if (v == "enriched") {
                sql.append(
                    "mouse_enrichment_status(COALESCE(d.processing_status, ''), COALESCE(d.tags, '')) = 'enriched'");
            } else if (v == "unresolved") {
                sql.append(
                    "mouse_enrichment_status(COALESCE(d.processing_status, ''), COALESCE(d.tags, '')) = 'unresolved'");
            } else if (v == "pending") {
                sql.append(
                    "mouse_enrichment_status(COALESCE(d.processing_status, ''), COALESCE(d.tags, '')) = 'pending'");
            } else if (v == "needs-review" || v == "review") {
                sql.append(
                    "mouse_enrichment_status(COALESCE(d.processing_status, ''), COALESCE(d.tags, '')) IN ('unresolved', 'pending')");
            } else {
                sql.push_back('0');
            }
            return;
        }

        case QualifierKind::Cites: {
            if (!caps.has_references_graph) {
                sql.push_back('0');
                return;
            }
            sql.append(
                "EXISTS (SELECT 1 FROM references_graph r "
                "LEFT JOIN documents t ON t.id = r.resolved_document_id "
                "WHERE r.source_document_id = d.id AND (r.resolved_document_id = ?");
            binds.emplace_back(pred.value);
            sql.append(" OR ");
            append_text_match_expr("COALESCE(t.title, '')", pred.value, pred.exact, sql, binds);
            if (caps.has_document_authors) {
                sql.append(
                    " OR (t.id IS NOT NULL AND EXISTS (SELECT 1 FROM document_authors a WHERE a.document_id = t.id AND ");
                append_text_match_expr("a.first_name || ' ' || a.last_name", pred.value, pred.exact,
                                       sql, binds);
                sql.append("))");
            }
            if (caps.has_ref_ext_cols) {
                sql.append(" OR ");
                append_text_match_expr("COALESCE(r.title, '')", pred.value, pred.exact, sql, binds);
                sql.append(" OR ");
                append_ci_exact_or_like("r.doi", pred.value, pred.exact, sql, binds);
            }
            if (caps.has_ref_full_cols) {
                sql.append(" OR ");
                append_text_match_expr("COALESCE(r.authors_json, '')", pred.value, pred.exact, sql,
                                       binds);
                sql.append(" OR ");
                append_text_match_expr("COALESCE(r.raw_citation, '')", pred.value, pred.exact, sql,
                                       binds);
            }
            sql.append("))");
            return;
        }

        case QualifierKind::CitedBy: {
            if (!caps.has_references_graph) {
                sql.push_back('0');
                return;
            }
            sql.append(
                "EXISTS (SELECT 1 FROM references_graph r "
                "JOIN documents s ON s.id = r.source_document_id "
                "WHERE r.resolved_document_id = d.id AND r.source_document_id != d.id "
                "AND (s.id = ?");
            binds.emplace_back(pred.value);
            sql.append(" OR ");
            append_text_match_expr("COALESCE(s.title, '')", pred.value, pred.exact, sql, binds);
            if (caps.has_document_authors) {
                sql.append(
                    " OR EXISTS (SELECT 1 FROM document_authors a WHERE a.document_id = s.id AND ");
                append_text_match_expr("a.first_name || ' ' || a.last_name", pred.value, pred.exact,
                                       sql, binds);
                sql.push_back(')');
            }
            sql.append("))");
            return;
        }
    }
}

void compile_node_sql(const QueryNode& node,
                      SearchField default_fields,
                      const Database::SchemaCaps& caps,
                      bool allow_fts,
                      std::string& sql,
                      std::vector<SqlBind>& binds) {
    switch (node.kind) {
        case QueryNode::Kind::Predicate:
            compile_predicate_sql(node.predicate, default_fields, caps, allow_fts, sql, binds);
            return;
        case QueryNode::Kind::Not:
            if (node.children.size() == 1) {
                sql.append("NOT (");
                compile_node_sql(node.children.front(), default_fields, caps, allow_fts, sql,
                                 binds);
                sql.push_back(')');
            } else {
                sql.push_back('1');
            }
            return;
        case QueryNode::Kind::And:
        case QueryNode::Kind::Or: {
            if (node.children.empty()) {
                sql.push_back('1');
                return;
            }
            const char* op = (node.kind == QueryNode::Kind::And) ? " AND " : " OR ";
            sql.push_back('(');
            for (std::size_t i = 0; i < node.children.size(); ++i) {
                if (i > 0) {
                    sql.append(op);
                }
                compile_node_sql(node.children[i], default_fields, caps, allow_fts, sql, binds);
            }
            sql.push_back(')');
            return;
        }
    }
}

void flatten_and_predicates(const QueryNode& node, std::vector<const QueryPredicate*>& out) {
    if (node.kind == QueryNode::Kind::Predicate) {
        out.push_back(&node.predicate);
    } else if (node.kind == QueryNode::Kind::And) {
        for (const QueryNode& child : node.children) {
            flatten_and_predicates(child, out);
        }
    }
}

void collect_positive_snippet_terms(const QueryNode& node,
                                    SearchField fields,
                                    std::vector<SearchTerm>& abs_terms,
                                    std::vector<SearchTerm>& text_terms) {
    if (node.kind == QueryNode::Kind::Not) {
        return;
    }
    if (node.kind == QueryNode::Kind::Predicate) {
        const QueryPredicate& p = node.predicate;
        if (p.value.empty()) {
            return;
        }
        const SearchTerm term{p.value, p.exact};
        if (p.kind == QualifierKind::Abstract) {
            abs_terms.push_back(term);
        } else if (p.kind == QualifierKind::Text) {
            text_terms.push_back(term);
        } else if (p.kind == QualifierKind::FreeText) {
            if (has_field(fields, SearchField::Abstract)) {
                abs_terms.push_back(term);
            }
            if (has_field(fields, SearchField::Text)) {
                text_terms.push_back(term);
            }
        }
        return;
    }
    for (const QueryNode& child : node.children) {
        collect_positive_snippet_terms(child, fields, abs_terms, text_terms);
    }
}

}  // namespace

std::expected<std::vector<Paper>, std::string> Database::search(std::string_view query,
                                                                SearchField fields,
                                                                int limit) const {
    const ParsedQuery parsed = parse_search_query(query);
    if (!parsed.root.has_value()) {
        return list_all();
    }

    const SearchField effective = any(fields) ? fields : SearchField::DefaultFields;

    // FTS5 BM25 fast path when query is purely conjunctive (no OR / NOT) and has FTS-eligible terms.
    if (!parsed.has_boolean_ops && caps_.has_documents_fts) {
        std::vector<const QueryPredicate*> all_preds;
        flatten_and_predicates(*parsed.root, all_preds);

        std::string combined_fts;
        std::vector<SqlBind> fts_binds;
        std::string exact_sql;
        std::vector<const QueryPredicate*> extra_preds;

        const bool freetext_uses_fts_only =
            !has_field(effective, SearchField::Author) &&
            !has_field(effective, SearchField::Keyword);

        for (const QueryPredicate* p : all_preds) {
            std::optional<std::string> col_prefix;
            std::vector<std::string_view> exact_cols;

            if (p->kind == QualifierKind::Title) {
                col_prefix = std::string("title : ");
                exact_cols = {"title"};
            } else if (p->kind == QualifierKind::Abstract) {
                col_prefix = std::string("abstract_text : ");
                exact_cols = {"abstract_text"};
            } else if (p->kind == QualifierKind::Text) {
                col_prefix = std::string("fulltext_content : ");
                exact_cols = {"fulltext_content"};
            } else if (p->kind == QualifierKind::FreeText && freetext_uses_fts_only) {
                col_prefix = fts_column_prefix(effective);
                exact_cols = active_fts_columns(effective);
            }

            if (col_prefix.has_value()) {
                if (!combined_fts.empty()) {
                    combined_fts.push_back(' ');
                }
                combined_fts.append(format_fts_term(SearchTerm{p->value, p->exact}, *col_prefix));
                if (p->exact && !exact_cols.empty()) {
                    exact_sql.append(" AND ");
                    exact_sql.append(build_fts_exact_predicate(exact_cols, "fts."));
                    for (std::size_t c = 0; c < exact_cols.size(); ++c) {
                        fts_binds.emplace_back(p->value);
                    }
                }
            } else {
                extra_preds.push_back(p);
            }
        }

        if (!combined_fts.empty()) {
            std::string sql =
                "SELECT d.id, d.title, d.year, ";
            sql.append(venue_display_sql_expr(caps_));
            sql.append(
                ", d.file_path, d.has_et_al, "
                "COALESCE(NULLIF((SELECT GROUP_CONCAT(COALESCE(NULLIF(TRIM(a.last_name), ''), TRIM(a.first_name)), ', ' ORDER BY a.position) "
                "                 FROM document_authors a WHERE a.document_id = d.id), ''), "
                "         fts.authors, ''), ");
            sql.append(created_at_sql_expr(caps_));
            sql.append(
                "\nFROM documents_fts fts\n"
                "JOIN documents d ON fts.id = d.id\n"
                "WHERE documents_fts MATCH ?\n");
            std::vector<SqlBind> all_binds;
            all_binds.emplace_back(std::move(combined_fts));
            all_binds.insert(all_binds.end(), fts_binds.begin(), fts_binds.end());
            sql.append(exact_sql);
            for (const QueryPredicate* extra : extra_preds) {
                sql.append(" AND (");
                compile_predicate_sql(*extra, effective, caps_, true, sql, all_binds);
                sql.push_back(')');
            }
            sql.append("\nORDER BY bm25(documents_fts)\nLIMIT ?");

            if (auto stmt_res = prepare_stmt(db_.get(), sql)) {
                if (bind_all_and_limit(db_.get(), stmt_res->get(), all_binds, limit)) {
                    if (auto fts_res = collect_papers(db_.get(), stmt_res->get())) {
                        attach_enrichment_status(*fts_res);
                        return fts_res;
                    }
                }
            }
        }
    }

    auto run_general = [&](bool allow_fts) -> std::expected<std::vector<Paper>, std::string> {
        std::string sql =
            "SELECT d.id, d.title, d.year, ";
        sql.append(venue_display_sql_expr(caps_));
        sql.append(", d.file_path, d.has_et_al, ");
        if (caps_.has_document_authors) {
            sql.append(
                "COALESCE(NULLIF((SELECT GROUP_CONCAT(COALESCE(NULLIF(TRIM(a.last_name), ''), TRIM(a.first_name)), ', ' ORDER BY a.position) "
                "                 FROM document_authors a WHERE a.document_id = d.id), ''), ");
            if (caps_.has_documents_fts) {
                sql.append("COALESCE((SELECT f.authors FROM documents_fts f WHERE f.id = d.id LIMIT 1), '')");
            } else {
                sql.append("''");
            }
            sql.append(") ");
        } else if (caps_.has_documents_fts) {
            sql.append("COALESCE((SELECT f.authors FROM documents_fts f WHERE f.id = d.id LIMIT 1), '') ");
        } else {
            sql.append("'' ");
        }
        sql.append(", ");
        sql.append(created_at_sql_expr(caps_));
        sql.append(" FROM documents d WHERE ");

        std::vector<SqlBind> binds;
        compile_node_sql(*parsed.root, effective, caps_, allow_fts, sql, binds);
        sql.append("\nORDER BY COALESCE(d.year, 0) DESC, d.title COLLATE NOCASE ASC\nLIMIT ?");

        auto stmt_res = prepare_stmt(db_.get(), sql);
        if (!stmt_res) {
            return std::unexpected(stmt_res.error());
        }
        if (!bind_all_and_limit(db_.get(), stmt_res->get(), binds, limit)) {
            return std::unexpected(std::string("SQLite bind error: ") + sqlite3_errmsg(db_.get()));
        }
        return collect_papers(db_.get(), stmt_res->get());
    };

    auto res = run_general(caps_.has_documents_fts);
    if (!res && caps_.has_documents_fts) {
        res = run_general(false);
    }
    if (res) {
        attach_enrichment_status(*res);
    }
    return res;
}

std::vector<PaperFile> Database::get_paper_files(std::string_view doc_id) const {
    std::vector<PaperFile> out;
    const auto looks_like_preprint = [](const QString& path) {
        static const QRegularExpression re(
            QStringLiteral("(arxiv|preprint|eprint|(^|/)\\d{4}\\.\\d{4,5}(v\\d+)?\\.pdf$)"),
            QRegularExpression::CaseInsensitiveOption);
        return re.match(path).hasMatch();
    };
    const auto normalize_role = [&](const QString& raw, const QString& path) {
        const QString r = raw.trimmed().toLower();
        if (r == QStringLiteral("preprint")) {
            return QStringLiteral("Preprint");
        }
        if (r == QStringLiteral("journal") || r == QStringLiteral("published")) {
            return QStringLiteral("Journal");
        }
        if (r == QStringLiteral("supplementary")) {
            return QStringLiteral("Supplementary");
        }
        if (r == QStringLiteral("presentation")) {
            return QStringLiteral("Presentation");
        }
        // Canonical / unknown: infer the version kind from the file itself.
        return looks_like_preprint(path) ? QStringLiteral("Preprint") : QStringLiteral("Journal");
    };
    std::vector<QByteArray> seen_hashes;
    const auto add = [&](const QString& path, const QString& raw_role) {
        if (path.isEmpty()) {
            return;
        }
        QString resolved = path.startsWith(QStringLiteral("~/")) ? QDir::homePath() + path.mid(1) : path;
        QFile f(resolved);
        if (!f.exists() || !f.open(QIODevice::ReadOnly)) {
            return;
        }
        QCryptographicHash hash(QCryptographicHash::Sha1);
        hash.addData(&f);
        const QByteArray digest = hash.result();
        // Byte-identical copies are the same PDF, not another version.
        for (const QByteArray& h : seen_hashes) {
            if (h == digest) {
                return;
            }
        }
        seen_hashes.push_back(digest);
        out.push_back(PaperFile{path, normalize_role(raw_role, path)});
    };
    const auto run = [&](const char* sql) {
        auto stmt_res = prepare_stmt(db_.get(), sql);
        if (!stmt_res) {
            return;
        }
        sqlite3_stmt* stmt = stmt_res->get();
        if (!bind_utf8(stmt, 1, doc_id)) {
            return;
        }
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            add(column_qstring(stmt, 0), column_qstring(stmt, 1));
        }
    };
    // Query explicit roles from document_files first so Canonical fallback does not shadow them.
    run("SELECT file_path, role FROM document_files "
        "WHERE document_id = ?1 AND LOWER(TRIM(role)) != 'duplicate' ORDER BY rowid");
    run("SELECT file_path, 'Canonical' FROM documents WHERE id = ?1");
    return out;
}

std::expected<std::optional<PaperDetails>, std::string> Database::get_paper_details(
    std::string_view id) const {
    const std::string details_sql =
        std::string(
            "SELECT d.id, d.title, COALESCE(d.document_type, 'document'), d.year, "
            "COALESCE(d.publication_date, ''), COALESCE(d.venue, ''), "
            "COALESCE(d.venue_short, ''), COALESCE(d.publisher, ''), "
            "COALESCE(d.doi, ''), COALESCE(d.arxiv_id, ''), COALESCE(d.abstract_text, ''), "
            "COALESCE(d.file_name, ''), d.file_path, COALESCE(d.file_size_bytes, 0), "
            "d.has_et_al, "
            "COALESCE((SELECT GROUP_CONCAT(TRIM(a.first_name || ' ' || a.last_name), ', ' ORDER BY a.position) "
            "          FROM document_authors a WHERE a.document_id = d.id), ''), "
            "COALESCE((SELECT GROUP_CONCAT(k.keyword, ', ') "
            "          FROM document_keywords k WHERE k.document_id = d.id), ''), ") +
        (caps_.has_isbn_col ? "COALESCE(d.isbn, '') " : "'' ") +
        "FROM documents d WHERE d.id = ?1";
    auto stmt_res = prepare_stmt(db_.get(), details_sql);
    if (!stmt_res) {
        return std::unexpected(stmt_res.error());
    }

    sqlite3_stmt* stmt = stmt_res->get();
    if (!bind_utf8(stmt, 1, id)) {
        return std::unexpected(std::string("SQLite bind error: ") + sqlite3_errmsg(db_.get()));
    }

    const int rc = sqlite3_step(stmt);
    if (rc == SQLITE_DONE) {
        return std::optional<PaperDetails>{};
    }
    if (rc != SQLITE_ROW) {
        return std::unexpected(std::string("SQLite step error: ") + sqlite3_errmsg(db_.get()));
    }

    PaperDetails details;
    details.id = column_qstring(stmt, 0);
    details.title = column_qstring(stmt, 1);
    details.document_type = column_qstring(stmt, 2);
    if (sqlite3_column_type(stmt, 3) != SQLITE_NULL) {
        details.year = sqlite3_column_int(stmt, 3);
    }
    details.publication_date = column_qstring(stmt, 4);
    details.venue = column_qstring(stmt, 5);
    details.venue_short = column_qstring(stmt, 6);
    details.publisher = column_qstring(stmt, 7);
    details.doi = column_qstring(stmt, 8);
    details.arxiv_id = column_qstring(stmt, 9);
    details.abstract_text = column_qstring(stmt, 10);
    details.file_name = column_qstring(stmt, 11);
    details.file_path = column_qstring(stmt, 12);
    details.file_size_bytes = sqlite3_column_int64(stmt, 13);

    const bool has_et_al = sqlite3_column_int(stmt, 14) != 0;
    details.has_et_al = has_et_al;
    details.full_authors = column_qstring(stmt, 15).trimmed();
    if (has_et_al && !details.full_authors.isEmpty() &&
        !details.full_authors.endsWith(QStringLiteral("et al."))) {
        details.full_authors.append(QStringLiteral(" et al."));
    }
    details.keywords = column_qstring(stmt, 16);
    details.isbn = column_qstring(stmt, 17);

    if (caps_.has_references_graph) {
        if (auto ref_stmt = prepare_stmt(
                db_.get(),
                "SELECT "
                "(SELECT COUNT(DISTINCT r.resolved_document_id) "
                " FROM references_graph r "
                " JOIN documents t ON t.id = r.resolved_document_id "
                " WHERE r.source_document_id = ?1 AND r.resolved_document_id != ?1), "
                "(SELECT COUNT(DISTINCT r.source_document_id) "
                " FROM references_graph r "
                " JOIN documents s ON s.id = r.source_document_id "
                " WHERE r.resolved_document_id = ?1 AND r.source_document_id != ?1)")) {
            if (bind_utf8(ref_stmt->get(), 1, id) && sqlite3_step(ref_stmt->get()) == SQLITE_ROW) {
                details.in_library_references_count = sqlite3_column_int(ref_stmt->get(), 0);
                details.in_library_cited_by_count = sqlite3_column_int(ref_stmt->get(), 1);
            }
        }
    }

    details.has_embedding = false;
    if (caps_.has_document_chunks) {
        if (auto chk_stmt = prepare_stmt(
                db_.get(), "SELECT 1 FROM document_chunks WHERE document_id = ?1 LIMIT 1")) {
            if (bind_utf8(chk_stmt->get(), 1, id) && sqlite3_step(chk_stmt->get()) == SQLITE_ROW) {
                details.has_embedding = true;
            }
        }
    }
    if (!details.has_embedding && caps_.has_document_embeddings) {
        if (auto emb_stmt = prepare_stmt(
                db_.get(), "SELECT 1 FROM document_embeddings WHERE document_id = ?1 LIMIT 1")) {
            if (bind_utf8(emb_stmt->get(), 1, id) && sqlite3_step(emb_stmt->get()) == SQLITE_ROW) {
                details.has_embedding = true;
            }
        }
    }

    if (caps_.has_document_authors) {
        if (auto auth_stmt = prepare_stmt(
                db_.get(),
                "SELECT first_name, last_name FROM document_authors WHERE document_id = ?1 "
                "ORDER BY position ASC")) {
            if (bind_utf8(auth_stmt->get(), 1, id)) {
                while (sqlite3_step(auth_stmt->get()) == SQLITE_ROW) {
                    AuthorName a;
                    a.first_name = column_qstring(auth_stmt->get(), 0).trimmed();
                    a.last_name = column_qstring(auth_stmt->get(), 1).trimmed();
                    if (!a.first_name.isEmpty() || !a.last_name.isEmpty()) {
                        details.authors.push_back(std::move(a));
                    }
                }
            }
        }
    }

    if (caps_.has_document_keywords) {
        if (auto kw_stmt = prepare_stmt(
                db_.get(),
                "SELECT keyword FROM document_keywords WHERE document_id = ?1 ORDER BY id ASC")) {
            if (bind_utf8(kw_stmt->get(), 1, id)) {
                QStringList unique_kw;
                std::unordered_set<std::string> seen_kw;
                while (sqlite3_step(kw_stmt->get()) == SQLITE_ROW) {
                    const QString kw = column_qstring(kw_stmt->get(), 0).trimmed();
                    if (kw.isEmpty()) {
                        continue;
                    }
                    const std::string lower_key = kw.toLower().toUtf8().toStdString();
                    if (seen_kw.insert(lower_key).second) {
                        unique_kw.append(kw);
                        details.keyword_list.push_back(kw);
                    }
                }
                if (!unique_kw.isEmpty()) {
                    details.keywords = unique_kw.join(QStringLiteral(", "));
                }
            }
        }
    }

    if (caps_.has_journal_vol_pages) {
        if (auto extra_stmt = prepare_stmt(
                db_.get(),
                "SELECT COALESCE(journal, ''), COALESCE(volume, ''), COALESCE(pages, '') "
                "FROM documents WHERE id = ?1 LIMIT 1")) {
            if (bind_utf8(extra_stmt->get(), 1, id) &&
                sqlite3_step(extra_stmt->get()) == SQLITE_ROW) {
                details.journal = column_qstring(extra_stmt->get(), 0).trimmed();
                details.volume = column_qstring(extra_stmt->get(), 1).trimmed();
                details.pages = column_qstring(extra_stmt->get(), 2).trimmed();
            }
        }
    }

    if (caps_.has_references_graph) {
        if (auto cnt_stmt = prepare_stmt(
                db_.get(),
                "SELECT COUNT(*) FROM references_graph WHERE source_document_id = ?1")) {
            if (bind_utf8(cnt_stmt->get(), 1, id) &&
                sqlite3_step(cnt_stmt->get()) == SQLITE_ROW) {
                details.total_references_count = sqlite3_column_int(cnt_stmt->get(), 0);
            }
        }
    }

    if (caps_.has_enrichment_cols) {
        if (enrichment_status_cache_) {
            if (const auto it = enrichment_status_cache_->find(std::string(id));
                it != enrichment_status_cache_->end()) {
                details.enrichment_status = it->second;
            }
        } else if (auto st_stmt = prepare_stmt(
                       db_.get(),
                       "SELECT COALESCE(processing_status, ''), COALESCE(tags, '') "
                       "FROM documents WHERE id = ?1 LIMIT 1")) {
            if (bind_utf8(st_stmt->get(), 1, id) &&
                sqlite3_step(st_stmt->get()) == SQLITE_ROW) {
                const QString ps = column_qstring(st_stmt->get(), 0);
                const QString tags = column_qstring(st_stmt->get(), 1);
                details.enrichment_status = classify_enrichment_status(
                    ps.toUtf8().toStdString(), tags.toUtf8().toStdString());
            }
        }
    }

    return std::optional<PaperDetails>{std::move(details)};
}

std::expected<std::vector<PaperReference>, std::string> Database::get_paper_references(
    std::string_view doc_id) const {
    if (!caps_.has_references_graph) {
        return std::vector<PaperReference>{};
    }

    const std::string_view sql = caps_.has_ref_full_cols
        ? std::string_view(R"sql(
SELECT r.id,
       COALESCE(r.raw_citation, ''),
       COALESCE(NULLIF(r.title, ''), t.title, ''),
       COALESCE(r.authors_json, ''),
       COALESCE(r.year, t.year),
       COALESCE(NULLIF(r.venue, ''), NULLIF(t.venue_short, ''), t.venue, ''),
       COALESCE(r.doi, ''),
       COALESCE(r.arxiv_id, ''),
       COALESCE(t.id, ''),
       COALESCE(r.resolved_document_id, '')
FROM references_graph r
LEFT JOIN documents t ON t.id = r.resolved_document_id
WHERE r.source_document_id = ?1
)sql")
        : std::string_view(R"sql(
SELECT r.id,
       '',
       COALESCE(t.title, ''),
       '',
       t.year,
       COALESCE(NULLIF(t.venue_short, ''), t.venue, ''),
       '',
       '',
       COALESCE(t.id, ''),
       COALESCE(r.resolved_document_id, '')
FROM references_graph r
LEFT JOIN documents t ON t.id = r.resolved_document_id
WHERE r.source_document_id = ?1
)sql");

    auto stmt_res = prepare_stmt(db_.get(), sql);
    if (!stmt_res) {
        return std::unexpected(stmt_res.error());
    }
    sqlite3_stmt* stmt = stmt_res->get();
    if (!bind_utf8(stmt, 1, doc_id)) {
        return std::unexpected(std::string("SQLite bind error: ") + sqlite3_errmsg(db_.get()));
    }

    struct RefEntry {
        PaperReference ref;
        bool allow_doi_lib_match = false;
    };
    std::vector<RefEntry> entries;
    while (true) {
        const int rc = sqlite3_step(stmt);
        if (rc == SQLITE_ROW) {
            RefEntry entry;
            entry.ref.id = column_qstring(stmt, 0);
            entry.ref.raw_citation = column_qstring(stmt, 1).trimmed();
            entry.ref.title = column_qstring(stmt, 2).trimmed();
            entry.ref.authors_display = parse_ref_authors_json(column_qstring(stmt, 3));
            if (sqlite3_column_type(stmt, 4) != SQLITE_NULL) {
                entry.ref.year = sqlite3_column_int(stmt, 4);
            }
            entry.ref.venue = column_qstring(stmt, 5).trimmed();
            entry.ref.doi = column_qstring(stmt, 6).trimmed();
            entry.ref.arxiv_id = column_qstring(stmt, 7).trimmed();
            entry.ref.resolved_document_id = column_qstring(stmt, 8).trimmed();
            const QString raw_resolved = column_qstring(stmt, 9).trimmed();
            entry.allow_doi_lib_match = raw_resolved.isEmpty() && entry.ref.resolved_document_id.isEmpty();
            entries.push_back(std::move(entry));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            return std::unexpected(std::string("SQLite step error: ") + sqlite3_errmsg(db_.get()));
        }
    }

    auto make_placeholders = [](std::size_t count) {
        std::string out;
        out.reserve(count * 4);
        for (std::size_t i = 0; i < count; ++i) {
            if (i > 0) {
                out.append(", ");
            }
            out.push_back('?');
            out.append(std::to_string(i + 1));
        }
        return out;
    };
    constexpr std::size_t kInBatch = 400;

    // 1. Match library documents by DOI when resolved_document_id is NULL/empty.
    if (caps_.has_ref_full_cols) {
        std::vector<std::string> lib_lookup_dois;
        std::unordered_set<std::string> seen_dois;
        for (const RefEntry& e : entries) {
            if (e.allow_doi_lib_match && !e.ref.doi.isEmpty()) {
                std::string d = e.ref.doi.toLower().toUtf8().toStdString();
                if (seen_dois.insert(d).second) {
                    lib_lookup_dois.push_back(std::move(d));
                }
            }
        }
        if (!lib_lookup_dois.empty()) {
            struct LibMatch {
                QString id;
                QString title;
                std::optional<int> year;
                QString venue;
            };
            std::unordered_map<std::string, LibMatch> lib_by_doi;
            for (std::size_t off = 0; off < lib_lookup_dois.size(); off += kInBatch) {
                const std::size_t end = std::min(lib_lookup_dois.size(), off + kInBatch);
                const std::string qsql =
                    "SELECT id, LOWER(TRIM(doi)), COALESCE(title, ''), year, "
                    "COALESCE(NULLIF(venue_short, ''), venue, '') "
                    "FROM documents WHERE doi IS NOT NULL AND TRIM(doi) != '' "
                    "AND LOWER(TRIM(doi)) IN (" +
                    make_placeholders(end - off) + ")";
                if (auto lstmt = prepare_stmt(db_.get(), qsql)) {
                    bool ok = true;
                    for (std::size_t i = off; i < end; ++i) {
                        ok = ok && bind_utf8(lstmt->get(), static_cast<int>(i - off + 1),
                                             lib_lookup_dois[i]);
                    }
                    while (ok && sqlite3_step(lstmt->get()) == SQLITE_ROW) {
                        const std::string doi_key =
                            column_qstring(lstmt->get(), 1).toUtf8().toStdString();
                        if (lib_by_doi.contains(doi_key)) {
                            continue;
                        }
                        LibMatch m;
                        m.id = column_qstring(lstmt->get(), 0).trimmed();
                        m.title = column_qstring(lstmt->get(), 2).trimmed();
                        if (sqlite3_column_type(lstmt->get(), 3) != SQLITE_NULL) {
                            m.year = sqlite3_column_int(lstmt->get(), 3);
                        }
                        m.venue = column_qstring(lstmt->get(), 4).trimmed();
                        lib_by_doi.emplace(doi_key, std::move(m));
                    }
                }
            }
            for (RefEntry& e : entries) {
                if (e.allow_doi_lib_match && !e.ref.doi.isEmpty()) {
                    const std::string d = e.ref.doi.toLower().toUtf8().toStdString();
                    if (const auto it = lib_by_doi.find(d); it != lib_by_doi.end()) {
                        e.ref.resolved_document_id = it->second.id;
                        if (e.ref.title.isEmpty() && !it->second.title.isEmpty()) {
                            e.ref.title = it->second.title;
                        }
                        if (!e.ref.year.has_value() && it->second.year.has_value()) {
                            e.ref.year = it->second.year;
                        }
                        if (e.ref.venue.isEmpty() && !it->second.venue.isEmpty()) {
                            e.ref.venue = it->second.venue;
                        }
                    }
                }
            }
        }
    }

    // 2. Pull formatted authors from document_authors for matched library docs with empty authors_json.
    if (caps_.has_document_authors) {
        std::vector<std::string> doc_ids_need_authors;
        std::unordered_set<std::string> seen_ids;
        for (const RefEntry& e : entries) {
            if (!e.ref.resolved_document_id.isEmpty() && e.ref.authors_display.isEmpty()) {
                std::string rid = e.ref.resolved_document_id.toUtf8().toStdString();
                if (seen_ids.insert(rid).second) {
                    doc_ids_need_authors.push_back(std::move(rid));
                }
            }
        }
        if (!doc_ids_need_authors.empty()) {
            std::unordered_map<std::string, QStringList> raw_authors_by_doc;
            for (std::size_t off = 0; off < doc_ids_need_authors.size(); off += kInBatch) {
                const std::size_t end = std::min(doc_ids_need_authors.size(), off + kInBatch);
                const std::string asql =
                    "SELECT document_id, first_name, last_name FROM document_authors "
                    "WHERE document_id IN (" +
                    make_placeholders(end - off) + ") ORDER BY document_id ASC, position ASC";
                if (auto astmt = prepare_stmt(db_.get(), asql)) {
                    bool ok = true;
                    for (std::size_t i = off; i < end; ++i) {
                        ok = ok && bind_utf8(astmt->get(), static_cast<int>(i - off + 1),
                                             doc_ids_need_authors[i]);
                    }
                    while (ok && sqlite3_step(astmt->get()) == SQLITE_ROW) {
                        const std::string did =
                            column_qstring(astmt->get(), 0).toUtf8().toStdString();
                        const QString first = column_qstring(astmt->get(), 1).trimmed();
                        const QString last = column_qstring(astmt->get(), 2).trimmed();
                        QString formatted;
                        if (!first.isEmpty() && !last.isEmpty()) {
                            formatted = first + QLatin1Char(' ') + last;
                        } else if (!last.isEmpty()) {
                            formatted = last;
                        } else if (!first.isEmpty()) {
                            formatted = first;
                        }
                        if (!formatted.isEmpty()) {
                            raw_authors_by_doc[did].append(formatted);
                        }
                    }
                }
            }
            for (RefEntry& e : entries) {
                if (!e.ref.resolved_document_id.isEmpty() && e.ref.authors_display.isEmpty()) {
                    const std::string rid = e.ref.resolved_document_id.toUtf8().toStdString();
                    if (const auto it = raw_authors_by_doc.find(rid);
                        it != raw_authors_by_doc.end()) {
                        e.ref.authors_display = format_ref_authors_list(it->second);
                    }
                }
            }
        }
    }

    // 3. Coalesce missing fields from sibling references_graph rows sharing normalized DOI.
    if (caps_.has_ref_full_cols) {
        std::vector<std::string> coalesce_dois;
        std::unordered_set<std::string> seen_dois;
        for (const RefEntry& e : entries) {
            if (!e.ref.doi.isEmpty() &&
                (e.ref.title.isEmpty() || e.ref.authors_display.isEmpty() ||
                 !e.ref.year.has_value() || e.ref.venue.isEmpty())) {
                std::string d = e.ref.doi.toLower().toUtf8().toStdString();
                if (seen_dois.insert(d).second) {
                    coalesce_dois.push_back(std::move(d));
                }
            }
        }
        if (!coalesce_dois.empty()) {
            struct SiblingMeta {
                QString title;
                QString authors_display;
                std::optional<int> year;
                QString venue;
            };
            std::unordered_map<std::string, SiblingMeta> sibling_by_doi;
            for (std::size_t off = 0; off < coalesce_dois.size(); off += kInBatch) {
                const std::size_t end = std::min(coalesce_dois.size(), off + kInBatch);
                const std::string ssql =
                    "SELECT LOWER(TRIM(doi)), COALESCE(title, ''), COALESCE(authors_json, ''), "
                    "year, COALESCE(venue, '') "
                    "FROM references_graph "
                    "WHERE doi IS NOT NULL AND TRIM(doi) != '' "
                    "AND LOWER(TRIM(doi)) IN (" +
                    make_placeholders(end - off) + ")";
                if (auto sstmt = prepare_stmt(db_.get(), ssql)) {
                    bool ok = true;
                    for (std::size_t i = off; i < end; ++i) {
                        ok = ok && bind_utf8(sstmt->get(), static_cast<int>(i - off + 1),
                                             coalesce_dois[i]);
                    }
                    while (ok && sqlite3_step(sstmt->get()) == SQLITE_ROW) {
                        const std::string doi_key =
                            column_qstring(sstmt->get(), 0).toUtf8().toStdString();
                        SiblingMeta& sib = sibling_by_doi[doi_key];
                        if (sib.title.isEmpty()) {
                            const QString t = column_qstring(sstmt->get(), 1).trimmed();
                            if (!t.isEmpty()) {
                                sib.title = t;
                            }
                        }
                        if (sib.authors_display.isEmpty()) {
                            const QString a = parse_ref_authors_json(column_qstring(sstmt->get(), 2));
                            if (!a.isEmpty()) {
                                sib.authors_display = a;
                            }
                        }
                        if (!sib.year.has_value() &&
                            sqlite3_column_type(sstmt->get(), 3) != SQLITE_NULL) {
                            sib.year = sqlite3_column_int(sstmt->get(), 3);
                        }
                        if (sib.venue.isEmpty()) {
                            const QString v = column_qstring(sstmt->get(), 4).trimmed();
                            if (!v.isEmpty()) {
                                sib.venue = v;
                            }
                        }
                    }
                }
            }
            for (RefEntry& e : entries) {
                if (!e.ref.doi.isEmpty()) {
                    const std::string d = e.ref.doi.toLower().toUtf8().toStdString();
                    if (const auto it = sibling_by_doi.find(d); it != sibling_by_doi.end()) {
                        if (e.ref.title.isEmpty() && !it->second.title.isEmpty()) {
                            e.ref.title = it->second.title;
                        }
                        if (e.ref.authors_display.isEmpty() &&
                            !it->second.authors_display.isEmpty()) {
                            e.ref.authors_display = it->second.authors_display;
                        }
                        if (!e.ref.year.has_value() && it->second.year.has_value()) {
                            e.ref.year = it->second.year;
                        }
                        if (e.ref.venue.isEmpty() && !it->second.venue.isEmpty()) {
                            e.ref.venue = it->second.venue;
                        }
                    }
                }
            }
        }
    }

    std::vector<PaperReference> refs;
    refs.reserve(entries.size());
    for (RefEntry& e : entries) {
        refs.push_back(std::move(e.ref));
    }

    std::stable_sort(refs.begin(), refs.end(), [](const PaperReference& a, const PaperReference& b) {
        const bool a_in_lib = !a.resolved_document_id.isEmpty();
        const bool b_in_lib = !b.resolved_document_id.isEmpty();
        if (a_in_lib != b_in_lib) {
            return a_in_lib;
        }
        const int ay = a.year.value_or(0);
        const int by = b.year.value_or(0);
        if (ay != by) {
            return ay > by;
        }
        const QString& a_key = !a.title.isEmpty() ? a.title : a.raw_citation;
        const QString& b_key = !b.title.isEmpty() ? b.title : b.raw_citation;
        return QString::compare(a_key, b_key, Qt::CaseInsensitive) < 0;
    });

    return refs;
}

std::expected<std::vector<Paper>, std::string> Database::find_references_in_library(
    std::string_view doc_id) const {
    if (!caps_.has_references_graph) {
        return std::vector<Paper>{};
    }
    const std::string_view sql = caps_.has_created_at_col
        ? std::string_view(R"sql(
SELECT DISTINCT d.id,
                d.title,
                d.year,
                COALESCE(NULLIF(d.venue_short, ''), d.venue, ''),
                d.file_path,
                d.has_et_al,
                COALESCE((SELECT GROUP_CONCAT(COALESCE(NULLIF(TRIM(a.last_name), ''), TRIM(a.first_name)), ', ' ORDER BY a.position)
                          FROM document_authors a WHERE a.document_id = d.id), ''),
                COALESCE(d.created_at, '')
FROM documents d
JOIN references_graph r ON r.resolved_document_id = d.id
WHERE r.source_document_id = ?1 AND d.id != ?1
ORDER BY COALESCE(d.year, 0) DESC, d.title COLLATE NOCASE ASC
)sql")
        : std::string_view(R"sql(
SELECT DISTINCT d.id,
                d.title,
                d.year,
                COALESCE(NULLIF(d.venue_short, ''), d.venue, ''),
                d.file_path,
                d.has_et_al,
                COALESCE((SELECT GROUP_CONCAT(COALESCE(NULLIF(TRIM(a.last_name), ''), TRIM(a.first_name)), ', ' ORDER BY a.position)
                          FROM document_authors a WHERE a.document_id = d.id), ''),
                ''
FROM documents d
JOIN references_graph r ON r.resolved_document_id = d.id
WHERE r.source_document_id = ?1 AND d.id != ?1
ORDER BY COALESCE(d.year, 0) DESC, d.title COLLATE NOCASE ASC
)sql");
    auto stmt_res = prepare_stmt(db_.get(), sql);
    if (!stmt_res) {
        return std::unexpected(stmt_res.error());
    }
    if (!bind_utf8(stmt_res->get(), 1, doc_id)) {
        return std::unexpected(std::string("SQLite bind error: ") + sqlite3_errmsg(db_.get()));
    }
    auto papers = collect_papers(db_.get(), stmt_res->get());
    if (papers) {
        attach_enrichment_status(*papers);
    }
    return papers;
}

std::expected<std::vector<Paper>, std::string> Database::find_cited_by_in_library(
    std::string_view doc_id) const {
    if (!caps_.has_references_graph) {
        return std::vector<Paper>{};
    }
    const std::string_view sql = caps_.has_created_at_col
        ? std::string_view(R"sql(
SELECT DISTINCT d.id,
                d.title,
                d.year,
                COALESCE(NULLIF(d.venue_short, ''), d.venue, ''),
                d.file_path,
                d.has_et_al,
                COALESCE((SELECT GROUP_CONCAT(COALESCE(NULLIF(TRIM(a.last_name), ''), TRIM(a.first_name)), ', ' ORDER BY a.position)
                          FROM document_authors a WHERE a.document_id = d.id), ''),
                COALESCE(d.created_at, '')
FROM documents d
JOIN references_graph r ON r.source_document_id = d.id
WHERE r.resolved_document_id = ?1 AND d.id != ?1
ORDER BY COALESCE(d.year, 0) DESC, d.title COLLATE NOCASE ASC
)sql")
        : std::string_view(R"sql(
SELECT DISTINCT d.id,
                d.title,
                d.year,
                COALESCE(NULLIF(d.venue_short, ''), d.venue, ''),
                d.file_path,
                d.has_et_al,
                COALESCE((SELECT GROUP_CONCAT(COALESCE(NULLIF(TRIM(a.last_name), ''), TRIM(a.first_name)), ', ' ORDER BY a.position)
                          FROM document_authors a WHERE a.document_id = d.id), ''),
                ''
FROM documents d
JOIN references_graph r ON r.source_document_id = d.id
WHERE r.resolved_document_id = ?1 AND d.id != ?1
ORDER BY COALESCE(d.year, 0) DESC, d.title COLLATE NOCASE ASC
)sql");
    auto stmt_res = prepare_stmt(db_.get(), sql);
    if (!stmt_res) {
        return std::unexpected(stmt_res.error());
    }
    if (!bind_utf8(stmt_res->get(), 1, doc_id)) {
        return std::unexpected(std::string("SQLite bind error: ") + sqlite3_errmsg(db_.get()));
    }
    auto papers = collect_papers(db_.get(), stmt_res->get());
    if (papers) {
        attach_enrichment_status(*papers);
    }
    return papers;
}

std::expected<std::vector<Paper>, std::string> Database::find_bibliographic_coupling(
    std::string_view doc_id,
    int limit) const {
    if (!caps_.has_references_graph) {
        return std::vector<Paper>{};
    }

    const bool has_ext_cols = caps_.has_ref_ext_cols || caps_.has_ref_full_cols;

    const std::string_view sql = has_ext_cols
        ? std::string_view(R"sql(
WITH norm_refs AS (
    SELECT DISTINCT
           r.source_document_id AS doc_id,
           COALESCE(
               CASE WHEN r.resolved_document_id IS NOT NULL AND TRIM(r.resolved_document_id) != ''
                    THEN 'id:' || TRIM(r.resolved_document_id) END,
               CASE WHEN r.doi IS NOT NULL AND TRIM(r.doi) != ''
                    THEN 'doi:' || LOWER(TRIM(r.doi)) END,
               CASE WHEN r.arxiv_id IS NOT NULL AND TRIM(r.arxiv_id) != ''
                    THEN 'arxiv:' || LOWER(TRIM(r.arxiv_id)) END,
               CASE WHEN r.title IS NOT NULL AND LENGTH(TRIM(r.title)) >= 12
                    THEN 'title:' || LOWER(TRIM(r.title)) END
           ) AS ref_key
    FROM references_graph r
),
anchor_refs AS (
    SELECT DISTINCT ref_key
    FROM norm_refs
    WHERE doc_id = ?1 AND ref_key IS NOT NULL
),
shared AS (
    SELECT n.doc_id, COUNT(DISTINCT n.ref_key) AS shared_count
    FROM norm_refs n
    JOIN anchor_refs a ON a.ref_key = n.ref_key
    WHERE n.doc_id != ?1
    GROUP BY n.doc_id
)
SELECT d.id,
       d.title,
       d.year,
       COALESCE(NULLIF(d.venue_short, ''), d.venue, ''),
       d.file_path,
       d.has_et_al,
       COALESCE((SELECT GROUP_CONCAT(COALESCE(NULLIF(TRIM(a.last_name), ''), TRIM(a.first_name)), ', ' ORDER BY a.position)
                 FROM document_authors a WHERE a.document_id = d.id), ''),
       '',
       s.shared_count
FROM shared s
JOIN documents d ON d.id = s.doc_id
ORDER BY s.shared_count DESC, COALESCE(d.year, 0) DESC, d.title COLLATE NOCASE ASC
LIMIT ?2
)sql")
        : std::string_view(R"sql(
WITH anchor_refs AS (
    SELECT DISTINCT resolved_document_id AS ref_id
    FROM references_graph
    WHERE source_document_id = ?1
      AND resolved_document_id IS NOT NULL
      AND TRIM(resolved_document_id) != ''
),
shared AS (
    SELECT r.source_document_id AS doc_id,
           COUNT(DISTINCT r.resolved_document_id) AS shared_count
    FROM references_graph r
    JOIN anchor_refs a ON a.ref_id = r.resolved_document_id
    WHERE r.source_document_id != ?1
    GROUP BY r.source_document_id
)
SELECT d.id,
       d.title,
       d.year,
       COALESCE(NULLIF(d.venue_short, ''), d.venue, ''),
       d.file_path,
       d.has_et_al,
       COALESCE((SELECT GROUP_CONCAT(COALESCE(NULLIF(TRIM(a.last_name), ''), TRIM(a.first_name)), ', ' ORDER BY a.position)
                 FROM document_authors a WHERE a.document_id = d.id), ''),
       '',
       s.shared_count
FROM shared s
JOIN documents d ON d.id = s.doc_id
ORDER BY s.shared_count DESC, COALESCE(d.year, 0) DESC, d.title COLLATE NOCASE ASC
LIMIT ?2
)sql");

    auto stmt_res = prepare_stmt(db_.get(), sql);
    if (!stmt_res) {
        return std::unexpected(stmt_res.error());
    }
    sqlite3_stmt* stmt = stmt_res->get();
    if (!bind_utf8(stmt, 1, doc_id) || sqlite3_bind_int(stmt, 2, limit) != SQLITE_OK) {
        return std::unexpected(std::string("SQLite bind error: ") + sqlite3_errmsg(db_.get()));
    }

    std::vector<Paper> papers;
    while (true) {
        const int rc = sqlite3_step(stmt);
        if (rc == SQLITE_ROW) {
            Paper p = read_paper_row(stmt);
            p.shared_count = sqlite3_column_int(stmt, 8);
            papers.push_back(std::move(p));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            return std::unexpected(std::string("SQLite step error: ") + sqlite3_errmsg(db_.get()));
        }
    }
    attach_enrichment_status(papers);
    return papers;
}

std::expected<std::vector<Paper>, std::string> Database::find_co_cited(
    std::string_view doc_id,
    int limit) const {
    if (!caps_.has_references_graph) {
        return std::vector<Paper>{};
    }

    constexpr std::string_view kCoCitedSql = R"sql(
WITH citers AS (
    SELECT DISTINCT source_document_id AS src_id
    FROM references_graph
    WHERE resolved_document_id = ?1
),
cocited AS (
    SELECT r.resolved_document_id AS doc_id,
           COUNT(DISTINCT r.source_document_id) AS shared_count
    FROM references_graph r
    JOIN citers c ON c.src_id = r.source_document_id
    WHERE r.resolved_document_id IS NOT NULL
      AND r.resolved_document_id != ?1
      AND r.resolved_document_id != r.source_document_id
    GROUP BY r.resolved_document_id
)
SELECT d.id,
       d.title,
       d.year,
       COALESCE(NULLIF(d.venue_short, ''), d.venue, ''),
       d.file_path,
       d.has_et_al,
       COALESCE((SELECT GROUP_CONCAT(COALESCE(NULLIF(TRIM(a.last_name), ''), TRIM(a.first_name)), ', ' ORDER BY a.position)
                 FROM document_authors a WHERE a.document_id = d.id), ''),
       '',
       c.shared_count
FROM cocited c
JOIN documents d ON d.id = c.doc_id
ORDER BY c.shared_count DESC, COALESCE(d.year, 0) DESC, d.title COLLATE NOCASE ASC
LIMIT ?2
)sql";

    auto stmt_res = prepare_stmt(db_.get(), kCoCitedSql);
    if (!stmt_res) {
        return std::unexpected(stmt_res.error());
    }
    sqlite3_stmt* stmt = stmt_res->get();
    if (!bind_utf8(stmt, 1, doc_id) || sqlite3_bind_int(stmt, 2, limit) != SQLITE_OK) {
        return std::unexpected(std::string("SQLite bind error: ") + sqlite3_errmsg(db_.get()));
    }

    std::vector<Paper> papers;
    while (true) {
        const int rc = sqlite3_step(stmt);
        if (rc == SQLITE_ROW) {
            Paper p = read_paper_row(stmt);
            p.shared_count = sqlite3_column_int(stmt, 8);
            papers.push_back(std::move(p));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            return std::unexpected(std::string("SQLite step error: ") + sqlite3_errmsg(db_.get()));
        }
    }
    attach_enrichment_status(papers);
    return papers;
}

std::expected<SimilarityResult, std::string> Database::find_similar(std::string_view doc_id) const {
    return find_similar_multi({std::string(doc_id)});
}

std::expected<SimilarityResult, std::string> Database::find_similar_multi(
    const std::vector<std::string>& doc_ids) const {
    if (doc_ids.empty()) {
        return SimilarityResult{{}, false, 0};
    }

    std::unordered_set<std::string> seed_set(doc_ids.begin(), doc_ids.end());

    if (caps_.has_document_chunks) {
        std::string active_model;
        std::size_t chunk_dims = 0;

        if (auto seed_chk_stmt = prepare_stmt(
                db_.get(),
                "SELECT model, length(embedding) FROM document_chunks "
                "WHERE document_id = ?1 ORDER BY chunk_idx LIMIT 1")) {
            for (const std::string& sid : doc_ids) {
                sqlite3_stmt* sraw = seed_chk_stmt->get();
                sqlite3_reset(sraw);
                sqlite3_clear_bindings(sraw);
                if (!bind_utf8(sraw, 1, sid)) {
                    continue;
                }
                if (sqlite3_step(sraw) == SQLITE_ROW) {
                    const unsigned char* mptr = sqlite3_column_text(sraw, 0);
                    const int mbytes = sqlite3_column_bytes(sraw, 0);
                    const int ebytes = sqlite3_column_int(sraw, 1);
                    if (mptr != nullptr && mbytes > 0 && ebytes >= 4 && (ebytes % 4) == 0) {
                        active_model.assign(reinterpret_cast<const char*>(mptr),
                                            static_cast<std::size_t>(mbytes));
                        chunk_dims = static_cast<std::size_t>(ebytes) / sizeof(float);
                        break;
                    }
                }
            }
        }

        if (chunk_dims > 0 && !active_model.empty()) {
            auto chk_stmt = prepare_stmt(
                db_.get(), "SELECT document_id, embedding FROM document_chunks WHERE model = ?1");
            if (chk_stmt && bind_utf8(chk_stmt->get(), 1, active_model)) {
                std::unordered_map<std::string, std::vector<std::vector<float>>> doc_chunks;
                const int expected_bytes = static_cast<int>(chunk_dims * sizeof(float));
                sqlite3_stmt* raw = chk_stmt->get();
                while (sqlite3_step(raw) == SQLITE_ROW) {
                    const unsigned char* id_ptr = sqlite3_column_text(raw, 0);
                    const int id_bytes = sqlite3_column_bytes(raw, 0);
                    const void* blob = sqlite3_column_blob(raw, 1);
                    const int bytes = sqlite3_column_bytes(raw, 1);
                    if (id_ptr == nullptr || id_bytes <= 0 || blob == nullptr ||
                        bytes != expected_bytes) {
                        continue;
                    }
                    std::string key(reinterpret_cast<const char*>(id_ptr),
                                    static_cast<std::size_t>(id_bytes));
                    std::vector<float> vec(chunk_dims);
                    std::memcpy(vec.data(), blob, static_cast<std::size_t>(bytes));

                    double sum_sq = 0.0;
                    for (float v : vec) {
                        const double dv = static_cast<double>(v);
                        sum_sq += dv * dv;
                    }
                    const double norm = std::sqrt(sum_sq);
                    if (norm > 1e-9) {
                        const float inv_norm = static_cast<float>(1.0 / norm);
                        for (float& v : vec) {
                            v *= inv_norm;
                        }
                        doc_chunks[std::move(key)].push_back(std::move(vec));
                    }
                }

                std::vector<std::string> seed_ids_with_chunks;
                std::unordered_set<std::string> seen_seed_ids;
                for (const std::string& sid : doc_ids) {
                    if (doc_chunks.contains(sid) && seen_seed_ids.insert(sid).second) {
                        seed_ids_with_chunks.push_back(sid);
                    }
                }

                if (!seed_ids_with_chunks.empty()) {
                    auto all_res = list_all();
                    if (!all_res) {
                        return std::unexpected(all_res.error());
                    }

                    const bool use_centered = doc_chunks.size() >= 10;
                    std::unordered_map<std::string, std::vector<std::vector<float>>> centered_chunks;
                    std::vector<std::string> cent_seed_ids;

                    if (use_centered) {
                        std::vector<double> corpus_mean(chunk_dims, 0.0);
                        std::size_t mean_count = 0;
                        for (const auto& [eid, chunks] : doc_chunks) {
                            (void)eid;
                            for (const auto& vec : chunks) {
                                for (std::size_t k = 0; k < chunk_dims; ++k) {
                                    corpus_mean[k] += static_cast<double>(vec[k]);
                                }
                                ++mean_count;
                            }
                        }
                        if (mean_count > 0) {
                            for (double& m : corpus_mean) {
                                m /= static_cast<double>(mean_count);
                            }
                            for (const auto& [eid, chunks] : doc_chunks) {
                                std::vector<std::vector<float>> cent_list;
                                cent_list.reserve(chunks.size());
                                for (const auto& vec : chunks) {
                                    std::vector<float> cv(chunk_dims);
                                    double sq = 0.0;
                                    for (std::size_t k = 0; k < chunk_dims; ++k) {
                                        const double diff =
                                            static_cast<double>(vec[k]) - corpus_mean[k];
                                        cv[k] = static_cast<float>(diff);
                                        sq += diff * diff;
                                    }
                                    const double cn = std::sqrt(sq);
                                    if (cn > 1e-9) {
                                        const float inv_cn = static_cast<float>(1.0 / cn);
                                        for (float& x : cv) {
                                            x *= inv_cn;
                                        }
                                        cent_list.push_back(std::move(cv));
                                    }
                                }
                                if (!cent_list.empty()) {
                                    centered_chunks.emplace(eid, std::move(cent_list));
                                }
                            }
                            for (const std::string& sid : seed_ids_with_chunks) {
                                if (centered_chunks.contains(sid)) {
                                    cent_seed_ids.push_back(sid);
                                }
                            }
                        }
                    }

                    const auto max_sim = [chunk_dims](const std::vector<std::vector<float>>& a,
                                                      const std::vector<std::vector<float>>& b) {
                        double best = -1.0;
                        for (const auto& u : a) {
                            const float* up = u.data();
                            for (const auto& v : b) {
                                const float* vp = v.data();
                                float dot = 0.0f;
                                for (std::size_t k = 0; k < chunk_dims; ++k) {
                                    dot += up[k] * vp[k];
                                }
                                const double d = static_cast<double>(dot);
                                if (d > best) {
                                    best = d;
                                }
                            }
                        }
                        return best;
                    };

                    struct ScoredItem {
                        Paper paper;
                        bool has_score = false;
                        double sort_primary = -1e9;
                        double sort_raw = -1e9;
                    };

                    std::vector<ScoredItem> items;
                    items.reserve(all_res->size());
                    double sum_primary = 0.0;
                    double sum_primary_sq = 0.0;
                    int scored_count = 0;
                    int unembedded_count = 0;

                    for (Paper& p : *all_res) {
                        const std::string pid = p.id.toUtf8().toStdString();
                        if (seed_set.contains(pid)) {
                            continue;
                        }
                        ScoredItem item{std::move(p), false, -1e9, -1e9};
                        const auto it = doc_chunks.find(pid);
                        if (it != doc_chunks.end()) {
                            double raw_sum = 0.0;
                            for (const std::string& sid : seed_ids_with_chunks) {
                                raw_sum += max_sim(doc_chunks.at(sid), it->second);
                            }
                            const double raw_score =
                                raw_sum / static_cast<double>(seed_ids_with_chunks.size());
                            const double raw_cos = std::clamp(raw_score, 0.0, 1.0);
                            item.paper.raw_similarity = raw_cos;

                            double primary = raw_score;
                            if (use_centered) {
                                const auto cit = centered_chunks.find(pid);
                                if (!cent_seed_ids.empty() && cit != centered_chunks.end()) {
                                    double cent_sum = 0.0;
                                    for (const std::string& sid : cent_seed_ids) {
                                        cent_sum += max_sim(centered_chunks.at(sid), cit->second);
                                    }
                                    const double cent_score =
                                        cent_sum / static_cast<double>(cent_seed_ids.size());
                                    primary = std::clamp(cent_score, -1.0, 1.0);
                                    item.paper.similarity = std::clamp(primary / 0.65, 0.0, 0.99);
                                } else {
                                    primary = 0.0;
                                    item.paper.similarity = 0.0;
                                }
                            } else {
                                item.paper.similarity = std::clamp(raw_score, 0.0, 1.0);
                            }

                            item.has_score = true;
                            item.sort_primary = primary;
                            item.sort_raw = raw_cos;
                            sum_primary += primary;
                            sum_primary_sq += primary * primary;
                            ++scored_count;
                        } else {
                            ++unembedded_count;
                        }
                        items.push_back(std::move(item));
                    }

                    if (scored_count > 1) {
                        const double mean_c = sum_primary / static_cast<double>(scored_count);
                        const double var_c =
                            std::max(0.0, (sum_primary_sq / static_cast<double>(scored_count)) -
                                              mean_c * mean_c);
                        const double std_c = std::sqrt(var_c);
                        if (std_c > 1e-6) {
                            for (ScoredItem& item : items) {
                                if (item.has_score) {
                                    item.paper.z_score = (item.sort_primary - mean_c) / std_c;
                                }
                            }
                        }
                    }

                    std::ranges::stable_sort(items, [](const ScoredItem& a, const ScoredItem& b) {
                        if (a.has_score != b.has_score) {
                            return a.has_score;
                        }
                        if (!a.has_score) {
                            return false;
                        }
                        if (std::abs(a.sort_primary - b.sort_primary) > 1e-9) {
                            return a.sort_primary > b.sort_primary;
                        }
                        return a.sort_raw > b.sort_raw;
                    });

                    std::vector<Paper> ranked;
                    ranked.reserve(items.size());
                    for (ScoredItem& item : items) {
                        ranked.push_back(std::move(item.paper));
                    }

                    return SimilarityResult{std::move(ranked), true,
                                            static_cast<int>(seed_ids_with_chunks.size()),
                                            scored_count, unembedded_count};
                }
            }
        }
    }

    if (caps_.has_document_embeddings) {
        struct EmbVec {
            std::vector<float> values;
            double norm = 0.0;
        };

        auto emb_stmt = prepare_stmt(db_.get(), "SELECT document_id, embedding FROM document_embeddings");
        if (emb_stmt) {
            std::unordered_map<std::string, EmbVec> embeddings;
            sqlite3_stmt* raw = emb_stmt->get();
            while (sqlite3_step(raw) == SQLITE_ROW) {
                const unsigned char* id_ptr = sqlite3_column_text(raw, 0);
                const void* blob = sqlite3_column_blob(raw, 1);
                const int bytes = sqlite3_column_bytes(raw, 1);
                if (id_ptr == nullptr || blob == nullptr || bytes < 4 || (bytes % 4) != 0) {
                    continue;
                }
                const int id_bytes = sqlite3_column_bytes(raw, 0);
                std::string key(reinterpret_cast<const char*>(id_ptr),
                                static_cast<std::size_t>(id_bytes));

                const std::size_t dims = static_cast<std::size_t>(bytes) / sizeof(float);
                EmbVec entry;
                entry.values.resize(dims);
                std::memcpy(entry.values.data(), blob, static_cast<std::size_t>(bytes));

                double sum_sq = 0.0;
                for (float v : entry.values) {
                    const double dv = static_cast<double>(v);
                    sum_sq += dv * dv;
                }
                entry.norm = std::sqrt(sum_sq);
                if (entry.norm > 0.0) {
                    embeddings.emplace(std::move(key), std::move(entry));
                }
            }

            std::size_t dims = 0;
            for (const std::string& sid : doc_ids) {
                const auto it = embeddings.find(sid);
                if (it != embeddings.end() && !it->second.values.empty()) {
                    dims = it->second.values.size();
                    break;
                }
            }

            if (dims > 0) {
                std::vector<double> raw_centroid(dims, 0.0);
                double raw_centroid_norm = 0.0;
                int used_seeds = 0;

                for (const std::string& sid : doc_ids) {
                    const auto it = embeddings.find(sid);
                    if (it == embeddings.end() || it->second.values.size() != dims) {
                        continue;
                    }
                    const EmbVec& vec = it->second;
                    for (std::size_t i = 0; i < dims; ++i) {
                        raw_centroid[i] += static_cast<double>(vec.values[i]) / vec.norm;
                    }
                    ++used_seeds;
                }

                if (used_seeds > 0) {
                    double sum_sq = 0.0;
                    for (double& v : raw_centroid) {
                        v /= static_cast<double>(used_seeds);
                        sum_sq += v * v;
                    }
                    raw_centroid_norm = std::sqrt(sum_sq);
                }

                if (used_seeds > 0 && raw_centroid_norm > 0.0) {
                    for (double& v : raw_centroid) {
                        v /= raw_centroid_norm;
                    }

                    auto all_res = list_all();
                    if (!all_res) {
                        return std::unexpected(all_res.error());
                    }

                    // Apply mean-centered ("All-but-the-Top" common-component removal) cosine
                    // on real corpora (>= 10 embeddings) so domain anisotropy no longer compresses
                    // every score into 70-90%. Keep small test fixtures (< 10) on raw cosine.
                    const bool use_centered = embeddings.size() >= 10;

                    std::unordered_map<std::string, std::vector<double>> centered_vecs;
                    std::vector<double> cent_centroid(dims, 0.0);
                    bool have_cent_centroid = false;

                    if (use_centered) {
                        std::vector<double> corpus_mean(dims, 0.0);
                        std::size_t mean_count = 0;
                        for (const auto& [eid, evec] : embeddings) {
                            if (evec.values.size() != dims) {
                                continue;
                            }
                            for (std::size_t i = 0; i < dims; ++i) {
                                corpus_mean[i] += static_cast<double>(evec.values[i]) / evec.norm;
                            }
                            ++mean_count;
                        }
                        if (mean_count > 0) {
                            for (double& m : corpus_mean) {
                                m /= static_cast<double>(mean_count);
                            }
                            for (const auto& [eid, evec] : embeddings) {
                                if (evec.values.size() != dims) {
                                    continue;
                                }
                                std::vector<double> cv(dims, 0.0);
                                double sq = 0.0;
                                for (std::size_t i = 0; i < dims; ++i) {
                                    const double diff =
                                        (static_cast<double>(evec.values[i]) / evec.norm) -
                                        corpus_mean[i];
                                    cv[i] = diff;
                                    sq += diff * diff;
                                }
                                const double cn = std::sqrt(sq);
                                if (cn > 1e-9) {
                                    for (double& x : cv) {
                                        x /= cn;
                                    }
                                    centered_vecs.emplace(eid, std::move(cv));
                                }
                            }

                            int cent_seeds = 0;
                            for (const std::string& sid : doc_ids) {
                                const auto cit = centered_vecs.find(sid);
                                if (cit == centered_vecs.end()) {
                                    continue;
                                }
                                for (std::size_t i = 0; i < dims; ++i) {
                                    cent_centroid[i] += cit->second[i];
                                }
                                ++cent_seeds;
                            }
                            if (cent_seeds > 0) {
                                double sq = 0.0;
                                for (double& v : cent_centroid) {
                                    v /= static_cast<double>(cent_seeds);
                                    sq += v * v;
                                }
                                const double cnorm = std::sqrt(sq);
                                if (cnorm > 1e-9) {
                                    for (double& v : cent_centroid) {
                                        v /= cnorm;
                                    }
                                    have_cent_centroid = true;
                                }
                            }
                        }
                    }

                    struct ScoredItem {
                        Paper paper;
                        bool has_score = false;
                        double sort_primary = -1e9;
                        double sort_raw = -1e9;
                    };

                    std::vector<ScoredItem> items;
                    items.reserve(all_res->size());
                    double sum_primary = 0.0;
                    double sum_primary_sq = 0.0;
                    int scored_count = 0;
                    int unembedded_count = 0;

                    for (Paper& p : *all_res) {
                        const std::string pid = p.id.toUtf8().toStdString();
                        if (seed_set.contains(pid)) {
                            continue;
                        }
                        ScoredItem item{std::move(p), false, -1e9, -1e9};
                        const auto it = embeddings.find(pid);
                        if (it != embeddings.end() && it->second.values.size() == dims) {
                            const auto& other = it->second;
                            double raw_dot = 0.0;
                            for (std::size_t i = 0; i < dims; ++i) {
                                raw_dot += raw_centroid[i] *
                                           (static_cast<double>(other.values[i]) / other.norm);
                            }
                            const double raw_cos = std::clamp(raw_dot, 0.0, 1.0);
                            item.paper.raw_similarity = raw_cos;

                            double primary = raw_cos;
                            if (have_cent_centroid) {
                                if (const auto cit = centered_vecs.find(pid);
                                    cit != centered_vecs.end()) {
                                    double cdot = 0.0;
                                    for (std::size_t i = 0; i < dims; ++i) {
                                        cdot += cent_centroid[i] * cit->second[i];
                                    }
                                    primary = std::clamp(cdot, -1.0, 1.0);
                                    item.paper.similarity =
                                        std::clamp(primary / 0.60, 0.0, 0.99);
                                } else {
                                    item.paper.similarity = 0.0;
                                    primary = 0.0;
                                }
                            } else {
                                item.paper.similarity = raw_dot;
                                primary = raw_dot;
                            }

                            item.has_score = true;
                            item.sort_primary = primary;
                            item.sort_raw = raw_cos;
                            sum_primary += primary;
                            sum_primary_sq += primary * primary;
                            ++scored_count;
                        } else {
                            ++unembedded_count;
                        }
                        items.push_back(std::move(item));
                    }

                    if (scored_count > 1) {
                        const double mean_c = sum_primary / static_cast<double>(scored_count);
                        const double var_c =
                            std::max(0.0, (sum_primary_sq / static_cast<double>(scored_count)) -
                                              mean_c * mean_c);
                        const double std_c = std::sqrt(var_c);
                        if (std_c > 1e-6) {
                            for (ScoredItem& item : items) {
                                if (item.has_score) {
                                    item.paper.z_score = (item.sort_primary - mean_c) / std_c;
                                }
                            }
                        }
                    }

                    std::ranges::stable_sort(items, [](const ScoredItem& a, const ScoredItem& b) {
                        if (a.has_score != b.has_score) {
                            return a.has_score;
                        }
                        if (!a.has_score) {
                            return false;
                        }
                        if (std::abs(a.sort_primary - b.sort_primary) > 1e-9) {
                            return a.sort_primary > b.sort_primary;
                        }
                        return a.sort_raw > b.sort_raw;
                    });

                    std::vector<Paper> ranked;
                    ranked.reserve(items.size());
                    for (ScoredItem& item : items) {
                        ranked.push_back(std::move(item.paper));
                    }

                    return SimilarityResult{std::move(ranked), true, used_seeds, scored_count,
                                            unembedded_count};
                }
            }
        }
    }

    // Lexical FTS5 fallback (title + abstract keywords + normalized BM25 score).
    std::vector<std::string> combined_keywords;
    std::size_t title_kw_count = 0;
    for (const std::string& sid : doc_ids) {
        auto meta_stmt = prepare_stmt(
            db_.get(),
            "SELECT COALESCE(title, ''), COALESCE(abstract_text, '') "
            "FROM documents WHERE id = ?1 LIMIT 1");
        if (!meta_stmt) {
            return std::unexpected(meta_stmt.error());
        }
        if (!bind_utf8(meta_stmt->get(), 1, sid)) {
            return std::unexpected(std::string("SQLite bind error: ") + sqlite3_errmsg(db_.get()));
        }
        if (sqlite3_step(meta_stmt->get()) == SQLITE_ROW) {
            const QString title_q = column_qstring(meta_stmt->get(), 0);
            const QString abs_q = column_qstring(meta_stmt->get(), 1);
            for (const std::string& kw : extract_title_keywords(title_q.toUtf8().toStdString())) {
                if (std::find(combined_keywords.begin(), combined_keywords.end(), kw) ==
                    combined_keywords.end()) {
                    combined_keywords.push_back(kw);
                    ++title_kw_count;
                    if (combined_keywords.size() >= 16) {
                        break;
                    }
                }
            }
            if (combined_keywords.size() < 16) {
                for (const std::string& kw : extract_title_keywords(abs_q.toUtf8().toStdString())) {
                    if (std::find(combined_keywords.begin(), combined_keywords.end(), kw) ==
                        combined_keywords.end()) {
                        combined_keywords.push_back(kw);
                        if (combined_keywords.size() >= 16) {
                            break;
                        }
                    }
                }
            }
        }
        if (combined_keywords.size() >= 16) {
            break;
        }
    }

    if (combined_keywords.empty()) {
        return SimilarityResult{{}, false, 0, 0, 0};
    }

    std::string fts_or;
    for (const std::string& kw : combined_keywords) {
        if (!fts_or.empty()) {
            fts_or.append(" OR ");
        }
        fts_or.append("{title abstract_text} : \"");
        fts_or.append(kw);
        fts_or.append("\"*");
    }

    constexpr std::string_view kLexicalSimilarSql = R"sql(
SELECT d.id,
       d.title,
       d.year,
       COALESCE(NULLIF(d.venue_short, ''), d.venue, ''),
       d.file_path,
       d.has_et_al,
       COALESCE(NULLIF((SELECT GROUP_CONCAT(COALESCE(NULLIF(TRIM(a.last_name), ''), TRIM(a.first_name)), ', ' ORDER BY a.position)
                        FROM document_authors a WHERE a.document_id = d.id), ''),
                fts.authors, ''),
       '',
       bm25(documents_fts)
FROM documents_fts fts
JOIN documents d ON fts.id = d.id
WHERE documents_fts MATCH ?1
ORDER BY bm25(documents_fts)
LIMIT 500
)sql";

    auto lex_stmt = prepare_stmt(db_.get(), kLexicalSimilarSql);
    if (!lex_stmt) {
        return SimilarityResult{{}, false, 0, 0, 0};
    }
    if (!bind_utf8(lex_stmt->get(), 1, fts_or)) {
        return std::unexpected(std::string("SQLite bind error: ") + sqlite3_errmsg(db_.get()));
    }

    struct LexHit {
        Paper paper;
        double neg_bm25 = 0.0;
    };
    std::vector<LexHit> lex_hits;
    double max_bm25 = 0.0;
    sqlite3_stmt* stmt = lex_stmt->get();
    while (true) {
        const int rc = sqlite3_step(stmt);
        if (rc == SQLITE_ROW) {
            Paper p = read_paper_row(stmt);
            const std::string pid = p.id.toUtf8().toStdString();
            if (seed_set.contains(pid)) {
                continue;
            }
            const double neg_bm25 = std::max(0.0, -sqlite3_column_double(stmt, 8));
            max_bm25 = std::max(max_bm25, neg_bm25);
            lex_hits.push_back(LexHit{std::move(p), neg_bm25});
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            return std::unexpected(std::string("SQLite step error: ") + sqlite3_errmsg(db_.get()));
        }
    }

    std::vector<Paper> papers;
    papers.reserve(lex_hits.size());
    const std::size_t denom_kw = std::max<std::size_t>(1, title_kw_count);
    for (LexHit& hit : lex_hits) {
        const double bm25_norm = (max_bm25 > 1e-6) ? (hit.neg_bm25 / max_bm25) : 0.0;
        const QString lower_title = hit.paper.title.toLower();
        std::size_t title_hits = 0;
        for (const std::string& kw : combined_keywords) {
            const QString kq = QString::fromUtf8(kw.data(), static_cast<int>(kw.size()));
            if (lower_title.contains(kq)) {
                ++title_hits;
            }
        }
        const double overlap =
            std::min(1.0, static_cast<double>(title_hits) / static_cast<double>(denom_kw));
        hit.paper.similarity = std::clamp(0.05 + 0.80 * (0.65 * bm25_norm + 0.35 * overlap),
                                          0.05, 0.85);
        papers.push_back(std::move(hit.paper));
    }

    std::ranges::stable_sort(papers, [](const Paper& a, const Paper& b) {
        return a.similarity.value_or(0.0) > b.similarity.value_or(0.0);
    });

    attach_enrichment_status(papers);
    const int scored = static_cast<int>(papers.size());
    return SimilarityResult{std::move(papers), false, 0, scored, 0};
}

std::vector<TextSnippet> Database::get_search_snippets(
    std::string_view doc_id,
    std::string_view raw_query,
    SearchField fields,
    int max_snippets) const {
    if (max_snippets <= 0) {
        return {};
    }
    const ParsedQuery parsed_ast = parse_search_query(raw_query);
    if (!parsed_ast.root.has_value()) {
        return {};
    }

    std::vector<SearchTerm> abs_terms;
    std::vector<SearchTerm> text_terms;
    collect_positive_snippet_terms(*parsed_ast.root, fields, abs_terms, text_terms);
    if (abs_terms.size() > kMaxTokens) {
        abs_terms.resize(kMaxTokens);
    }
    if (text_terms.size() > kMaxTokens) {
        text_terms.resize(kMaxTokens);
    }

    const bool want_abs = !abs_terms.empty();
    const bool want_text = !text_terms.empty();
    if (!want_text && !want_abs) {
        return {};
    }

    std::vector<TextSnippet> results;

    if (auto doc_stmt = prepare_stmt(
            db_.get(),
            "SELECT COALESCE(abstract_text, ''), "
            "COALESCE(NULLIF(fulltext_content, ''), pdftotext_content, '') "
            "FROM documents WHERE id = ?1 LIMIT 1")) {
        if (bind_utf8(doc_stmt->get(), 1, doc_id) &&
            sqlite3_step(doc_stmt->get()) == SQLITE_ROW) {
            if (want_abs && static_cast<int>(results.size()) < max_snippets) {
                const QString abs = column_qstring(doc_stmt->get(), 0);
                auto abs_snips = extract_direct_snippets(
                    abs, QStringLiteral("Abstract"), abs_terms,
                    max_snippets - static_cast<int>(results.size()));
                results.insert(results.end(), std::make_move_iterator(abs_snips.begin()),
                               std::make_move_iterator(abs_snips.end()));
            }
            if (want_text && static_cast<int>(results.size()) < max_snippets) {
                const QString fulltext = column_qstring(doc_stmt->get(), 1);
                auto ft_snips = extract_direct_snippets(
                    fulltext, QStringLiteral("Text"), text_terms,
                    max_snippets - static_cast<int>(results.size()));
                results.insert(results.end(), std::make_move_iterator(ft_snips.begin()),
                               std::make_move_iterator(ft_snips.end()));
            }
        }
    }

    // Fallback to SQLite FTS5 snippet() (e.g. Porter-stemmed variants not caught by literal match).
    if (results.empty() && caps_.has_documents_fts) {
        const std::vector<SearchTerm>& fts_terms = want_text ? text_terms : abs_terms;
        const SearchField fts_field = want_text ? SearchField::Text : SearchField::Abstract;
        const std::string col_prefix = fts_column_prefix(fts_field);
        std::string fts_q;
        for (const SearchTerm& t : fts_terms) {
            if (!fts_q.empty()) {
                fts_q.push_back(' ');
            }
            fts_q.append(format_fts_term(t, col_prefix));
        }
        if (!fts_q.empty()) {
            const int fts_col = want_text ? 4 : 3;
            const QString field_label = want_text ? QStringLiteral("Text") : QStringLiteral("Abstract");
            const std::string sql =
                "SELECT snippet(documents_fts, " + std::to_string(fts_col) +
                ", '\x01', '\x02', '...', 22) "
                "FROM documents_fts WHERE id = ?1 AND documents_fts MATCH ?2 LIMIT 1";
            if (auto fts_stmt = prepare_stmt(db_.get(), sql)) {
                if (bind_utf8(fts_stmt->get(), 1, doc_id) &&
                    bind_utf8(fts_stmt->get(), 2, fts_q) &&
                    sqlite3_step(fts_stmt->get()) == SQLITE_ROW) {
                    QString raw_snip = column_qstring(fts_stmt->get(), 0);
                    const qsizetype m0 = raw_snip.indexOf(QChar(0x01));
                    const qsizetype m1 = raw_snip.indexOf(QChar(0x02), m0 + 1);
                    if (m0 != -1 && m1 > m0) {
                        const QString matched_word = raw_snip.mid(m0 + 1, m1 - m0 - 1).simplified();
                        QString plain = raw_snip;
                        plain.remove(QChar(0x01));
                        plain.remove(QChar(0x02));
                        plain = plain.simplified();
                        QString escaped = raw_snip.simplified().toHtmlEscaped();
                        escaped.replace(QChar(0x01), QStringLiteral("<b>"));
                        escaped.replace(QChar(0x02), QStringLiteral("</b>"));
                        TextSnippet s;
                        s.field = field_label;
                        s.html = std::move(escaped);
                        s.search_term = matched_word;
                        s.context_plain = std::move(plain);
                        s.occurrence_index = 0;
                        results.push_back(std::move(s));
                    }
                }
            }
        }
    }

    return results;
}

namespace {

[[nodiscard]] QString build_ai_highlighted_html(const QString& plain,
                                                const std::vector<std::string>& terms) {
    if (plain.isEmpty()) {
        return {};
    }

    QStringList needles;
    needles.reserve(static_cast<qsizetype>(terms.size()));
    for (const std::string& raw : terms) {
        const QString t =
            QString::fromUtf8(raw.data(), static_cast<int>(raw.size())).simplified();
        if (t.size() >= 2) {
            needles.append(t);
        }
    }
    std::sort(needles.begin(), needles.end(),
              [](const QString& a, const QString& b) { return a.size() > b.size(); });

    struct Span {
        qsizetype start = 0;
        qsizetype end = 0;
    };
    std::vector<Span> spans;
    const QString lower = plain.toLower();
    for (const QString& needle : needles) {
        const QString nl = needle.toLower();
        qsizetype pos = 0;
        while ((pos = lower.indexOf(nl, pos)) != -1) {
            const qsizetype end = pos + nl.size();
            const bool overlaps = std::any_of(spans.begin(), spans.end(), [&](const Span& s) {
                return pos < s.end && end > s.start;
            });
            if (!overlaps) {
                spans.push_back(Span{pos, end});
            }
            pos = end;
        }
    }
    std::sort(spans.begin(), spans.end(),
              [](const Span& a, const Span& b) { return a.start < b.start; });

    QString html;
    html.reserve(plain.size() + static_cast<qsizetype>(spans.size() * 8));
    qsizetype cursor = 0;
    for (const Span& s : spans) {
        if (s.start > cursor) {
            html.append(plain.mid(cursor, s.start - cursor).toHtmlEscaped());
        }
        html.append(QStringLiteral("<b>"));
        html.append(plain.mid(s.start, s.end - s.start).toHtmlEscaped());
        html.append(QStringLiteral("</b>"));
        cursor = s.end;
    }
    if (cursor < plain.size()) {
        html.append(plain.mid(cursor).toHtmlEscaped());
    }
    return html;
}

[[nodiscard]] QString extract_fallback_anchor_phrase(const QString& excerpt) {
    static const QRegularExpression word_re(QStringLiteral("[A-Za-z0-9][A-Za-z0-9\\-]{2,}"));
    QRegularExpressionMatchIterator it = word_re.globalMatch(excerpt);
    QStringList chosen;
    while (it.hasNext() && chosen.size() < 3) {
        const QString w = it.next().captured(0);
        if (w.compare(QStringLiteral("Abstract"), Qt::CaseInsensitive) == 0 && chosen.isEmpty()) {
            continue;
        }
        chosen.append(w);
    }
    return chosen.join(QLatin1Char(' '));
}

[[nodiscard]] qsizetype find_chunk_body_offset(const QString& chunk_text) {
    qsizetype pos = 0;
    const qsizetype len = chunk_text.size();
    bool skipped_header = false;
    while (pos < len) {
        const qsizetype nl = chunk_text.indexOf(QLatin1Char('\n'), pos);
        const qsizetype line_end = (nl == -1) ? len : nl;
        const QStringView line = QStringView(chunk_text).mid(pos, line_end - pos).trimmed();
        if (line.isEmpty()) {
            pos = (nl == -1) ? len : nl + 1;
            continue;
        }
        if (line.startsWith(u"Title:", Qt::CaseInsensitive) ||
            line.startsWith(u"Authors:", Qt::CaseInsensitive) ||
            line.startsWith(u"Year:", Qt::CaseInsensitive) ||
            line.startsWith(u"Venue:", Qt::CaseInsensitive) ||
            line.startsWith(u"Keywords:", Qt::CaseInsensitive) ||
            line.startsWith(u"DOI:", Qt::CaseInsensitive) ||
            line.startsWith(u"arXiv:", Qt::CaseInsensitive)) {
            skipped_header = true;
            pos = (nl == -1) ? len : nl + 1;
            continue;
        }
        if (line.startsWith(u"Abstract:", Qt::CaseInsensitive)) {
            // Skip only the "Abstract:" prefix so the abstract prose itself stays in the body.
            const qsizetype colon = chunk_text.indexOf(QLatin1Char(':'), pos);
            if (colon != -1 && colon < line_end) {
                return colon + 1;
            }
        }
        break;
    }
    return skipped_header ? pos : 0;
}

}  // namespace

QString Database::extract_focused_excerpt(const QString& chunk_text,
                                          const std::vector<std::string>& terms,
                                          int max_chars,
                                          QString* out_anchor_term) {
    if (out_anchor_term != nullptr) {
        out_anchor_term->clear();
    }
    if (chunk_text.trimmed().isEmpty() || max_chars <= 0) {
        return {};
    }

    const qsizetype raw_body = find_chunk_body_offset(chunk_text);
    const QString prefix_norm = (raw_body > 0) ? chunk_text.left(raw_body).simplified() : QString{};
    const QString body_norm = chunk_text.mid(raw_body).simplified();

    QString norm;
    qsizetype body_start = 0;
    if (!prefix_norm.isEmpty() && !body_norm.isEmpty()) {
        norm = prefix_norm + QLatin1Char(' ') + body_norm;
        body_start = prefix_norm.size() + 1;
    } else if (!body_norm.isEmpty()) {
        norm = body_norm;
        body_start = 0;
    } else {
        norm = prefix_norm;
        body_start = 0;
    }

    if (norm.isEmpty()) {
        return {};
    }

    struct TermHit {
        qsizetype start = 0;
        qsizetype end = 0;
        std::size_t term_idx = 0;
    };

    const QString lower = norm.toLower();
    std::vector<TermHit> all_hits;
    for (std::size_t ti = 0; ti < terms.size(); ++ti) {
        const QString needle =
            QString::fromUtf8(terms[ti].data(), static_cast<int>(terms[ti].size()))
                .simplified()
                .toLower();
        if (needle.size() < 2) {
            continue;
        }
        qsizetype pos = 0;
        int per_term_count = 0;
        while ((pos = lower.indexOf(needle, pos)) != -1 && per_term_count < 64 &&
               all_hits.size() < 500) {
            all_hits.push_back(TermHit{pos, pos + needle.size(), ti});
            pos += needle.size();
            ++per_term_count;
        }
    }

    std::vector<TermHit> preferred_hits;
    preferred_hits.reserve(all_hits.size());
    for (const TermHit& h : all_hits) {
        if (h.start >= body_start) {
            preferred_hits.push_back(h);
        }
    }
    const std::vector<TermHit>& hits = preferred_hits.empty() ? all_hits : preferred_hits;

    const qsizetype win_len = std::max<qsizetype>(80, max_chars);
    qsizetype best_start = (body_start < norm.size()) ? body_start : 0;
    int best_distinct = -1;
    int best_total = -1;

    if (!hits.empty()) {
        std::vector<qsizetype> candidates;
        candidates.reserve(hits.size() * 2);
        const qsizetype lead_pad = win_len / 4;
        for (const TermHit& h : hits) {
            candidates.push_back(std::max<qsizetype>(0, h.start - lead_pad));
            candidates.push_back(std::max<qsizetype>(0, h.start - 24));
        }

        for (qsizetype cand_start : candidates) {
            const qsizetype effective_min =
                (cand_start >= body_start || preferred_hits.empty()) ? cand_start : body_start;
            const qsizetype cand_end = std::min(norm.size(), effective_min + win_len);

            std::unordered_set<std::size_t> distinct;
            int total = 0;
            for (const TermHit& h : hits) {
                if (h.start >= effective_min && h.end <= cand_end) {
                    distinct.insert(h.term_idx);
                    ++total;
                }
            }
            const int d_cnt = static_cast<int>(distinct.size());
            if (d_cnt > best_distinct || (d_cnt == best_distinct && total > best_total) ||
                (d_cnt == best_distinct && total == best_total && effective_min < best_start)) {
                best_distinct = d_cnt;
                best_total = total;
                best_start = effective_min;
            }
        }
    }

    qsizetype win_start = best_start;
    qsizetype win_end = std::min(norm.size(), win_start + win_len);
    if (win_end - win_start < win_len && norm.size() > win_len) {
        const qsizetype min_allowed = (preferred_hits.empty() ? 0 : body_start);
        win_start = std::max(min_allowed, win_end - win_len);
    }

    // Snap boundaries to word boundaries.
    if (win_start > 0 && win_start < norm.size() && !norm[win_start - 1].isSpace()) {
        const qsizetype next_sp = norm.indexOf(QLatin1Char(' '), win_start);
        if (next_sp != -1 && next_sp - win_start < 24) {
            win_start = next_sp + 1;
        }
    }
    if (win_end < norm.size() && !norm[win_end].isSpace()) {
        const qsizetype prev_sp = norm.lastIndexOf(QLatin1Char(' '), win_end);
        if (prev_sp > win_start + 32) {
            win_end = prev_sp;
        }
    }

    const QString slice = norm.mid(win_start, std::max<qsizetype>(0, win_end - win_start)).trimmed();
    QString out;
    if (win_start > 0) {
        out.append(QStringLiteral("..."));
    }
    out.append(slice);
    if (win_end < norm.size()) {
        out.append(QStringLiteral("..."));
    }

    if (out_anchor_term != nullptr) {
        qsizetype best_anchor_len = 0;
        for (const TermHit& h : hits) {
            if (h.start >= win_start && h.end <= win_end) {
                const qsizetype hlen = h.end - h.start;
                if (hlen > best_anchor_len) {
                    best_anchor_len = hlen;
                    *out_anchor_term = norm.mid(h.start, hlen);
                }
            }
        }
        if (out_anchor_term->isEmpty()) {
            *out_anchor_term = extract_fallback_anchor_phrase(slice);
        }
    }

    return out;
}

std::vector<TextSnippet> Database::build_ai_chunk_snippets(
    const std::vector<AiChunkMatch>& chunks,
    const std::vector<std::string>& highlight_terms,
    const QString& ai_reason) {
    std::vector<TextSnippet> out;
    const std::size_t max_chunks = std::min<std::size_t>(chunks.size(), 3);

    for (std::size_t i = 0; i < max_chunks; ++i) {
        const AiChunkMatch& ch = chunks[i];
        QString anchor;
        const QString excerpt = extract_focused_excerpt(ch.chunk_text, highlight_terms, 320, &anchor);
        if (excerpt.isEmpty()) {
            continue;
        }
        TextSnippet snip;
        if (ch.similarity > 0.0) {
            const int pct =
                static_cast<int>(std::lround(std::clamp(ch.similarity, 0.0, 1.0) * 100.0));
            snip.field = QStringLiteral("AI Passage (%1%)").arg(pct);
        } else {
            snip.field = QStringLiteral("AI Passage");
        }
        snip.html = build_ai_highlighted_html(excerpt, highlight_terms);
        snip.search_term = anchor;
        QString plain = excerpt;
        if (plain.startsWith(QStringLiteral("..."))) {
            plain = plain.mid(3);
        }
        if (plain.endsWith(QStringLiteral("..."))) {
            plain.chop(3);
        }
        snip.context_plain = plain.trimmed().left(200);
        snip.occurrence_index = 0;
        out.push_back(std::move(snip));
    }

    const QString reason_clean = ai_reason.trimmed();
    if (!reason_clean.isEmpty()) {
        TextSnippet reason_snip;
        reason_snip.field = QStringLiteral("AI Summary");
        reason_snip.html = reason_clean.toHtmlEscaped();
        if (!out.empty()) {
            reason_snip.search_term = out.front().search_term;
            reason_snip.context_plain = out.front().context_plain;
        } else {
            reason_snip.search_term = extract_fallback_anchor_phrase(reason_clean);
            reason_snip.context_plain = reason_clean.left(200);
        }
        reason_snip.occurrence_index = 0;
        out.insert(out.begin(), std::move(reason_snip));
    }

    return out;
}

std::expected<AiHybridSearchResult, std::string> Database::search_hybrid_ai(
    const AiHybridQuery& query,
    int limit) const {
    const int capped_limit = std::clamp(limit, 1, 500);
    AiHybridSearchResult result;

    // Normalize defensive local copies of query embeddings.
    std::vector<std::vector<float>> q_vecs;
    std::size_t dims = 0;
    for (const std::vector<float>& raw_vec : query.query_embeddings) {
        if (raw_vec.empty()) {
            continue;
        }
        if (dims == 0) {
            dims = raw_vec.size();
        } else if (raw_vec.size() != dims) {
            continue;
        }
        std::vector<float> copy = raw_vec;
        if (GeminiClient::l2_normalize(copy)) {
            q_vecs.push_back(std::move(copy));
        }
    }

    // Deduplicate non-trivial lexical terms.
    std::vector<std::string> lex_terms;
    {
        std::unordered_set<std::string> seen;
        for (const std::string& t : query.lexical_terms) {
            const QString qt = QString::fromUtf8(t.data(), static_cast<int>(t.size())).trimmed();
            if (qt.size() < 2) {
                continue;
            }
            const std::string lower_k = qt.toLower().toUtf8().toStdString();
            if (seen.insert(lower_k).second) {
                lex_terms.push_back(qt.toUtf8().toStdString());
                if (lex_terms.size() >= 8) {
                    break;
                }
            }
        }
    }

    if (q_vecs.empty() && lex_terms.empty()) {
        return result;
    }

    auto join_filters = [](const std::string& a, const std::string& b) {
        if (a.empty()) {
            return b;
        }
        if (b.empty()) {
            return a;
        }
        return a + " " + b;
    };

    auto collect_filter_ids =
        [&](const std::string& filter_str)
        -> std::expected<std::optional<std::unordered_set<std::string>>, std::string> {
        if (filter_str.empty()) {
            return std::optional<std::unordered_set<std::string>>{};
        }
        auto res = search(filter_str, SearchField::All, 100000);
        if (!res) {
            return std::unexpected(res.error());
        }
        std::unordered_set<std::string> ids;
        ids.reserve(res->size());
        for (const Paper& p : *res) {
            ids.insert(p.id.toUtf8().toStdString());
        }
        return ids;
    };

    const std::string unresolved_clause = query.unresolved_only ? "is:needs-review" : "";
    const std::string base_filter = join_filters(query.explicit_filter_query, unresolved_clause);
    const std::string full_filter = join_filters(base_filter, query.inferred_filter_query);

    auto allowed_res = collect_filter_ids(full_filter);
    if (!allowed_res) {
        return std::unexpected(allowed_res.error());
    }
    std::optional<std::unordered_set<std::string>> allowed_ids = std::move(*allowed_res);

    if (allowed_ids.has_value() && allowed_ids->empty() && !query.inferred_filter_query.empty()) {
        result.relaxed_inferred_filters = true;
        auto relaxed_res = collect_filter_ids(base_filter);
        if (!relaxed_res) {
            return std::unexpected(relaxed_res.error());
        }
        allowed_ids = std::move(*relaxed_res);
    }

    if (allowed_ids.has_value() && allowed_ids->empty()) {
        return result;
    }

    // Pass 1: Fast dense vector scan over document_chunks (without chunk_text) + legacy fallback.
    std::unordered_map<std::string, std::vector<AiChunkMatch>> sem_chunks;
    std::string active_model;
    std::vector<std::string> sem_ranked;

    if (!q_vecs.empty()) {
        const int expected_bytes = static_cast<int>(dims * sizeof(float));
        std::vector<float> buf(dims);

        auto score_vec = [&](const float* data) {
            double norm_sq = 0.0;
            for (std::size_t i = 0; i < dims; ++i) {
                const double v = static_cast<double>(data[i]);
                norm_sq += v * v;
            }
            const double norm = std::sqrt(norm_sq);
            if (!std::isfinite(norm) || norm <= 1e-12) {
                return -2.0;
            }
            const double inv_norm = 1.0 / norm;
            double best = -1.0;
            for (std::size_t qi = 0; qi < q_vecs.size(); ++qi) {
                double dot = 0.0;
                const auto& qv = q_vecs[qi];
                for (std::size_t i = 0; i < dims; ++i) {
                    dot += static_cast<double>(qv[i]) * static_cast<double>(data[i]) * inv_norm;
                }
                const double weighted = (qi == 0) ? dot : (0.95 * dot);
                if (weighted > best) {
                    best = weighted;
                }
            }
            return std::clamp(best, -1.0, 1.0);
        };

        auto record_chunk = [&](const std::string& doc_id, int chunk_idx, double sim) {
            if (sim <= -1.5) {
                return;
            }
            auto& top = sem_chunks[doc_id];
            top.push_back(AiChunkMatch{chunk_idx, sim, {}});
            std::sort(top.begin(), top.end(), [](const AiChunkMatch& a, const AiChunkMatch& b) {
                return a.similarity > b.similarity;
            });
            if (top.size() > 3) {
                top.resize(3);
            }
        };

        if (caps_.has_document_chunks) {
            if (auto pref_stmt = prepare_stmt(
                    db_.get(),
                    "SELECT model FROM document_chunks "
                    "WHERE model = ?1 AND length(embedding) = ?2 LIMIT 1")) {
                if (bind_utf8(pref_stmt->get(), 1, GeminiClient::kEmbeddingModelId) &&
                    sqlite3_bind_int(pref_stmt->get(), 2, expected_bytes) == SQLITE_OK &&
                    sqlite3_step(pref_stmt->get()) == SQLITE_ROW) {
                    active_model = column_qstring(pref_stmt->get(), 0).toUtf8().toStdString();
                }
            }
            if (active_model.empty()) {
                if (auto any_stmt = prepare_stmt(
                        db_.get(),
                        "SELECT model FROM document_chunks WHERE length(embedding) = ?1 LIMIT 1")) {
                    if (sqlite3_bind_int(any_stmt->get(), 1, expected_bytes) == SQLITE_OK &&
                        sqlite3_step(any_stmt->get()) == SQLITE_ROW) {
                        active_model = column_qstring(any_stmt->get(), 0).toUtf8().toStdString();
                    }
                }
            }

            if (!active_model.empty()) {
                if (auto chk_stmt = prepare_stmt(
                        db_.get(),
                        "SELECT document_id, chunk_idx, embedding "
                        "FROM document_chunks WHERE model = ?1")) {
                    if (bind_utf8(chk_stmt->get(), 1, active_model)) {
                        sqlite3_stmt* raw = chk_stmt->get();
                        while (sqlite3_step(raw) == SQLITE_ROW) {
                            const unsigned char* id_ptr = sqlite3_column_text(raw, 0);
                            const int id_bytes = sqlite3_column_bytes(raw, 0);
                            const void* blob = sqlite3_column_blob(raw, 2);
                            const int blob_bytes = sqlite3_column_bytes(raw, 2);
                            if (id_ptr == nullptr || id_bytes <= 0 || blob == nullptr ||
                                blob_bytes != expected_bytes) {
                                continue;
                            }
                            std::string doc_id(reinterpret_cast<const char*>(id_ptr),
                                               static_cast<std::size_t>(id_bytes));
                            if (allowed_ids.has_value() && !allowed_ids->contains(doc_id)) {
                                continue;
                            }
                            const int chunk_idx = sqlite3_column_int(raw, 1);
                            std::memcpy(buf.data(), blob, static_cast<std::size_t>(blob_bytes));
                            record_chunk(doc_id, chunk_idx, score_vec(buf.data()));
                        }
                    }
                }
            }
        }

        if (caps_.has_document_embeddings) {
            if (auto emb_stmt = prepare_stmt(
                    db_.get(), "SELECT document_id, embedding FROM document_embeddings")) {
                sqlite3_stmt* raw = emb_stmt->get();
                while (sqlite3_step(raw) == SQLITE_ROW) {
                    const unsigned char* id_ptr = sqlite3_column_text(raw, 0);
                    const int id_bytes = sqlite3_column_bytes(raw, 0);
                    const void* blob = sqlite3_column_blob(raw, 1);
                    const int blob_bytes = sqlite3_column_bytes(raw, 1);
                    if (id_ptr == nullptr || id_bytes <= 0 || blob == nullptr ||
                        blob_bytes != expected_bytes) {
                        continue;
                    }
                    std::string doc_id(reinterpret_cast<const char*>(id_ptr),
                                       static_cast<std::size_t>(id_bytes));
                    if (sem_chunks.contains(doc_id)) {
                        continue;
                    }
                    if (allowed_ids.has_value() && !allowed_ids->contains(doc_id)) {
                        continue;
                    }
                    std::memcpy(buf.data(), blob, static_cast<std::size_t>(blob_bytes));
                    record_chunk(doc_id, -1, score_vec(buf.data()));
                }
            }
        }

        result.embedded_doc_count = static_cast<int>(sem_chunks.size());

        struct SemDoc {
            std::string doc_id;
            double doc_score = 0.0;
            double top1_score = 0.0;
        };
        std::vector<SemDoc> sem_docs;
        sem_docs.reserve(sem_chunks.size());
        for (const auto& [doc_id, chunks] : sem_chunks) {
            if (chunks.empty()) {
                continue;
            }
            const double top1 = chunks[0].similarity;
            const double doc_score =
                (chunks.size() >= 2) ? (0.85 * top1 + 0.15 * chunks[1].similarity) : top1;
            sem_docs.push_back(SemDoc{doc_id, doc_score, top1});
        }
        std::sort(sem_docs.begin(), sem_docs.end(), [](const SemDoc& a, const SemDoc& b) {
            if (std::abs(a.doc_score - b.doc_score) > 1e-9) {
                return a.doc_score > b.doc_score;
            }
            return a.top1_score > b.top1_score;
        });
        sem_ranked.reserve(sem_docs.size());
        for (SemDoc& sd : sem_docs) {
            sem_ranked.push_back(std::move(sd.doc_id));
        }
    }

    // Multi-term FTS5 lexical retrieval.
    struct LexStats {
        int matched_terms = 0;
        double bm25_sum = 0.0;
    };
    std::unordered_map<std::string, LexStats> lex_stats;
    std::vector<std::string> lex_ranked;

    if (caps_.has_documents_fts && !lex_terms.empty()) {
        for (const std::string& term : lex_terms) {
            const std::string fts_q = build_fts_query(term, SearchField::All);
            if (fts_q.empty()) {
                continue;
            }
            auto fts_stmt = prepare_stmt(
                db_.get(),
                "SELECT id, bm25(documents_fts) FROM documents_fts "
                "WHERE documents_fts MATCH ?1 ORDER BY bm25(documents_fts) ASC LIMIT 250");
            if (!fts_stmt || !bind_utf8(fts_stmt->get(), 1, fts_q)) {
                continue;
            }
            std::unordered_set<std::string> seen_doc;
            sqlite3_stmt* raw = fts_stmt->get();
            while (sqlite3_step(raw) == SQLITE_ROW) {
                const unsigned char* id_ptr = sqlite3_column_text(raw, 0);
                const int id_bytes = sqlite3_column_bytes(raw, 0);
                if (id_ptr == nullptr || id_bytes <= 0) {
                    continue;
                }
                std::string doc_id(reinterpret_cast<const char*>(id_ptr),
                                   static_cast<std::size_t>(id_bytes));
                if (allowed_ids.has_value() && !allowed_ids->contains(doc_id)) {
                    continue;
                }
                if (!seen_doc.insert(doc_id).second) {
                    continue;
                }
                const double bm25_val = sqlite3_column_double(raw, 1);
                LexStats& st = lex_stats[doc_id];
                ++st.matched_terms;
                st.bm25_sum += bm25_val;
            }
        }

        result.lexical_hit_count = static_cast<int>(lex_stats.size());
        lex_ranked.reserve(lex_stats.size());
        for (const auto& [doc_id, _] : lex_stats) {
            lex_ranked.push_back(doc_id);
        }
        std::sort(lex_ranked.begin(), lex_ranked.end(),
                  [&](const std::string& a, const std::string& b) {
                      const LexStats& sa = lex_stats.at(a);
                      const LexStats& sb = lex_stats.at(b);
                      if (sa.matched_terms != sb.matched_terms) {
                          return sa.matched_terms > sb.matched_terms;
                      }
                      return sa.bm25_sum < sb.bm25_sum;
                  });
    }

    // Reciprocal Rank Fusion over top semantic + lexical candidates.
    std::unordered_map<std::string, int> sem_rank_map;
    const std::size_t sem_pool_cap = std::min<std::size_t>(sem_ranked.size(), 300);
    for (std::size_t i = 0; i < sem_pool_cap; ++i) {
        sem_rank_map.emplace(sem_ranked[i], static_cast<int>(i + 1));
    }

    std::unordered_map<std::string, int> lex_rank_map;
    const std::size_t lex_pool_cap = std::min<std::size_t>(lex_ranked.size(), 200);
    for (std::size_t i = 0; i < lex_pool_cap; ++i) {
        lex_rank_map.emplace(lex_ranked[i], static_cast<int>(i + 1));
    }

    std::unordered_set<std::string> pool_ids;
    pool_ids.reserve(sem_pool_cap + lex_pool_cap);
    for (std::size_t i = 0; i < sem_pool_cap; ++i) {
        pool_ids.insert(sem_ranked[i]);
    }
    for (std::size_t i = 0; i < lex_pool_cap; ++i) {
        pool_ids.insert(lex_ranked[i]);
    }

    struct FusedDoc {
        std::string doc_id;
        double rrf = 0.0;
        double top1_cos = -1.0;
        int sem_rank = 0;
        int lex_rank = 0;
        int matched_terms = 0;
        bool has_sem = false;
        bool has_lex = false;
    };

    constexpr double kRrfK = 40.0;
    std::vector<FusedDoc> fused;
    fused.reserve(pool_ids.size());
    for (const std::string& doc_id : pool_ids) {
        FusedDoc fd;
        fd.doc_id = doc_id;
        if (const auto sit = sem_rank_map.find(doc_id); sit != sem_rank_map.end()) {
            fd.has_sem = true;
            fd.sem_rank = sit->second;
            fd.rrf += 0.68 / (kRrfK + static_cast<double>(fd.sem_rank));
            if (const auto cit = sem_chunks.find(doc_id);
                cit != sem_chunks.end() && !cit->second.empty()) {
                fd.top1_cos = cit->second.front().similarity;
            }
        }
        if (const auto lit = lex_rank_map.find(doc_id); lit != lex_rank_map.end()) {
            fd.has_lex = true;
            fd.lex_rank = lit->second;
            fd.rrf += 0.32 / (kRrfK + static_cast<double>(fd.lex_rank));
            fd.matched_terms = lex_stats.at(doc_id).matched_terms;
        }
        if (fd.has_sem && fd.has_lex && fd.sem_rank <= 80 && fd.lex_rank <= 80) {
            fd.rrf += 0.004;
        }
        if (fd.matched_terms >= 2) {
            fd.rrf += 0.0015 * static_cast<double>(std::min(fd.matched_terms - 1, 4));
        }
        fused.push_back(std::move(fd));
    }

    std::sort(fused.begin(), fused.end(), [](const FusedDoc& a, const FusedDoc& b) {
        if (std::abs(a.rrf - b.rrf) > 1e-12) {
            return a.rrf > b.rrf;
        }
        if (std::abs(a.top1_cos - b.top1_cos) > 1e-9) {
            return a.top1_cos > b.top1_cos;
        }
        return a.matched_terms > b.matched_terms;
    });
    if (fused.size() > static_cast<std::size_t>(capped_limit)) {
        fused.resize(static_cast<std::size_t>(capped_limit));
    }
    if (fused.empty()) {
        return result;
    }

    // Fetch Paper metadata for winners in rank order.
    std::string paper_sql =
        "SELECT d.id, d.title, d.year, "
        "COALESCE(NULLIF(d.venue_short, ''), d.venue, ''), "
        "d.file_path, d.has_et_al, ";
    if (caps_.has_document_authors) {
        paper_sql.append(
            "COALESCE(NULLIF((SELECT GROUP_CONCAT(COALESCE(NULLIF(TRIM(a.last_name), ''), "
            "TRIM(a.first_name)), ', ' ORDER BY a.position) "
            "FROM document_authors a WHERE a.document_id = d.id), ''), ");
        paper_sql.append(
            caps_.has_documents_fts
                ? "COALESCE((SELECT f.authors FROM documents_fts f WHERE f.id = d.id LIMIT 1), '')"
                : "''");
        paper_sql.append(") ");
    } else if (caps_.has_documents_fts) {
        paper_sql.append(
            "COALESCE((SELECT f.authors FROM documents_fts f WHERE f.id = d.id LIMIT 1), '') ");
    } else {
        paper_sql.append("'' ");
    }
    paper_sql.append(", ");
    paper_sql.append(created_at_sql_expr(caps_));
    paper_sql.append(" FROM documents d WHERE d.id = ?1 LIMIT 1");

    auto paper_stmt_res = prepare_stmt(db_.get(), paper_sql);
    if (!paper_stmt_res) {
        return std::unexpected(paper_stmt_res.error());
    }
    sqlite3_stmt* paper_stmt = paper_stmt_res->get();

    // Pass 2 statement: fetch chunk_text only for winning docs' top chunks.
    std::optional<StmtPtr> chunk_text_stmt;
    if (caps_.has_document_chunks && !active_model.empty()) {
        if (auto cs = prepare_stmt(
                db_.get(),
                "SELECT chunk_text FROM document_chunks "
                "WHERE document_id = ?1 AND chunk_idx = ?2 AND model = ?3 LIMIT 1")) {
            chunk_text_stmt = std::move(*cs);
        }
    }
    std::optional<StmtPtr> fallback_abs_stmt;
    if (auto as = prepare_stmt(
            db_.get(),
            "SELECT COALESCE(NULLIF(abstract_text, ''), title, '') FROM documents WHERE id = ?1 LIMIT 1")) {
        fallback_abs_stmt = std::move(*as);
    }

    result.papers.reserve(fused.size());
    for (const FusedDoc& fd : fused) {
        sqlite3_reset(paper_stmt);
        sqlite3_clear_bindings(paper_stmt);
        if (!bind_utf8(paper_stmt, 1, fd.doc_id) || sqlite3_step(paper_stmt) != SQLITE_ROW) {
            continue;
        }
        Paper p = read_paper_row(paper_stmt);
        if (fd.has_sem) {
            p.raw_similarity = std::clamp(fd.top1_cos, 0.0, 1.0);
            const double base_score = std::clamp((fd.top1_cos - 0.25) / 0.60, 0.10, 0.95);
            const double lex_bonus =
                (fd.has_lex && fd.lex_rank <= 80)
                    ? std::min(0.06, 0.02 * static_cast<double>(fd.matched_terms))
                    : 0.0;
            p.similarity = std::clamp(base_score + lex_bonus, 0.08, 0.99);
        } else {
            p.similarity = std::clamp(
                0.45 + 0.12 * static_cast<double>(fd.matched_terms) -
                    0.002 * static_cast<double>(fd.lex_rank),
                0.15, 0.85);
        }
        result.papers.push_back(std::move(p));

        if (auto sit = sem_chunks.find(fd.doc_id); sit != sem_chunks.end()) {
            std::vector<AiChunkMatch> hydrated = std::move(sit->second);
            for (AiChunkMatch& ch : hydrated) {
                if (ch.chunk_idx >= 0 && chunk_text_stmt.has_value()) {
                    sqlite3_stmt* cs = chunk_text_stmt->get();
                    sqlite3_reset(cs);
                    sqlite3_clear_bindings(cs);
                    if (bind_utf8(cs, 1, fd.doc_id) &&
                        sqlite3_bind_int(cs, 2, ch.chunk_idx) == SQLITE_OK &&
                        bind_utf8(cs, 3, active_model) && sqlite3_step(cs) == SQLITE_ROW) {
                        ch.chunk_text = column_qstring(cs, 0);
                    }
                } else if (fallback_abs_stmt.has_value()) {
                    sqlite3_stmt* as = fallback_abs_stmt->get();
                    sqlite3_reset(as);
                    sqlite3_clear_bindings(as);
                    if (bind_utf8(as, 1, fd.doc_id) && sqlite3_step(as) == SQLITE_ROW) {
                        ch.chunk_text = column_qstring(as, 0);
                    }
                }
            }
            result.top_chunks.emplace(fd.doc_id, std::move(hydrated));
        } else if (fallback_abs_stmt.has_value()) {
            // Lexical-only match: provide abstract/title as a synthetic chunk so snippets still appear.
            sqlite3_stmt* as = fallback_abs_stmt->get();
            sqlite3_reset(as);
            sqlite3_clear_bindings(as);
            if (bind_utf8(as, 1, fd.doc_id) && sqlite3_step(as) == SQLITE_ROW) {
                const QString abs_text = column_qstring(as, 0);
                if (!abs_text.isEmpty()) {
                    result.top_chunks.emplace(
                        fd.doc_id, std::vector<AiChunkMatch>{AiChunkMatch{-1, 0.0, abs_text}});
                }
            }
        }
    }

    attach_enrichment_status(result.papers);
    return result;
}

SearchFacets Database::get_search_facets() const {
    SearchFacets facets;

    auto collect_counts = [&](const char* sql, std::vector<FacetValue>& out) {
        if (auto stmt_res = prepare_stmt(db_.get(), sql)) {
            sqlite3_stmt* stmt = stmt_res->get();
            while (sqlite3_step(stmt) == SQLITE_ROW) {
                const QString val = column_qstring(stmt, 0).trimmed();
                const int cnt = sqlite3_column_int(stmt, 1);
                if (!val.isEmpty() && cnt > 0) {
                    out.push_back(FacetValue{val, cnt});
                }
            }
        }
    };

    if (caps_.has_document_authors) {
        collect_counts(
            "SELECT TRIM(first_name || ' ' || last_name) AS name, COUNT(DISTINCT document_id) AS cnt "
            "FROM document_authors "
            "WHERE TRIM(first_name || ' ' || last_name) != '' "
            "GROUP BY name "
            "ORDER BY cnt DESC, name COLLATE NOCASE ASC "
            "LIMIT 5000",
            facets.authors);
    }

    collect_counts(
        "SELECT COALESCE(NULLIF(TRIM(venue_short), ''), TRIM(venue)) AS v, COUNT(*) AS cnt "
        "FROM documents "
        "WHERE COALESCE(NULLIF(TRIM(venue_short), ''), TRIM(venue), '') != '' "
        "GROUP BY v "
        "ORDER BY cnt DESC, v COLLATE NOCASE ASC "
        "LIMIT 2000",
        facets.venues);

    if (caps_.has_document_keywords) {
        collect_counts(
            "SELECT TRIM(keyword) AS kw, COUNT(DISTINCT document_id) AS cnt "
            "FROM document_keywords "
            "WHERE TRIM(keyword) != '' "
            "GROUP BY kw "
            "ORDER BY cnt DESC, kw COLLATE NOCASE ASC "
            "LIMIT 3000",
            facets.keywords);
    }

    if (caps_.has_document_type_col) {
        collect_counts(
            "SELECT TRIM(document_type) AS t, COUNT(*) AS cnt "
            "FROM documents "
            "WHERE document_type IS NOT NULL AND TRIM(document_type) != '' "
            "GROUP BY t "
            "ORDER BY cnt DESC, t COLLATE NOCASE ASC",
            facets.types);
    }

    if (caps_.has_publisher_col) {
        collect_counts(
            "SELECT TRIM(publisher) AS p, COUNT(*) AS cnt "
            "FROM documents "
            "WHERE publisher IS NOT NULL AND TRIM(publisher) != '' "
            "GROUP BY p "
            "ORDER BY cnt DESC, p COLLATE NOCASE ASC "
            "LIMIT 500",
            facets.publishers);
    }

    if (caps_.has_enrichment_cols) {
        if (auto stmt_res = prepare_stmt(
                db_.get(),
                "SELECT tags FROM documents WHERE tags IS NOT NULL AND TRIM(tags) != ''")) {
            sqlite3_stmt* stmt = stmt_res->get();
            std::unordered_map<std::string, int> tag_counts;
            while (sqlite3_step(stmt) == SQLITE_ROW) {
                const QString raw_json = column_qstring(stmt, 0);
                const QJsonDocument jdoc = QJsonDocument::fromJson(raw_json.toUtf8());
                if (!jdoc.isArray()) {
                    continue;
                }
                std::unordered_set<std::string> doc_seen;
                for (const QJsonValue& item : jdoc.array()) {
                    const QString t = item.toString().trimmed();
                    if (t.isEmpty()) {
                        continue;
                    }
                    const std::string utf8 = t.toUtf8().toStdString();
                    if (doc_seen.insert(utf8).second) {
                        ++tag_counts[utf8];
                    }
                }
            }
            facets.tags.reserve(tag_counts.size());
            for (const auto& [tag_str, cnt] : tag_counts) {
                facets.tags.push_back(FacetValue{QString::fromUtf8(tag_str), cnt});
            }
            std::ranges::sort(facets.tags, [](const FacetValue& a, const FacetValue& b) {
                if (a.count != b.count) {
                    return a.count > b.count;
                }
                return QString::compare(a.value, b.value, Qt::CaseInsensitive) < 0;
            });
            if (facets.tags.size() > 500) {
                facets.tags.resize(500);
            }
        }
    }

    if (auto y_stmt = prepare_stmt(
            db_.get(),
            "SELECT MIN(year), MAX(year) FROM documents WHERE year IS NOT NULL AND year > 0")) {
        if (sqlite3_step(y_stmt->get()) == SQLITE_ROW) {
            if (sqlite3_column_type(y_stmt->get(), 0) != SQLITE_NULL) {
                facets.min_year = sqlite3_column_int(y_stmt->get(), 0);
            }
            if (sqlite3_column_type(y_stmt->get(), 1) != SQLITE_NULL) {
                facets.max_year = sqlite3_column_int(y_stmt->get(), 1);
            }
        }
    }

    return facets;
}

namespace {

[[nodiscard]] std::expected<void, std::string> update_single_document_column(
    const std::filesystem::path& db_path,
    std::string_view doc_id,
    std::string_view column_name,
    std::string_view value) {
    std::error_code ec;
    if (!std::filesystem::exists(db_path, ec)) {
        return std::unexpected("Database not found: " + db_path.string());
    }

    sqlite3* raw = nullptr;
    const std::string path_str = db_path.string();
    const int rc = sqlite3_open_v2(path_str.c_str(), &raw, SQLITE_OPEN_READWRITE, nullptr);
    SqlitePtr db(raw);
    if (rc != SQLITE_OK) {
        const std::string err = db ? sqlite3_errmsg(db.get()) : sqlite3_errstr(rc);
        return std::unexpected("Failed to open SQLite database for write: " + err);
    }
    sqlite3_busy_timeout(db.get(), 5000);

    char* exec_err = nullptr;
    if (sqlite3_exec(db.get(), "BEGIN IMMEDIATE", nullptr, nullptr, &exec_err) != SQLITE_OK) {
        const std::string msg = exec_err ? exec_err : sqlite3_errmsg(db.get());
        sqlite3_free(exec_err);
        return std::unexpected("Failed to begin transaction: " + msg);
    }

    bool committed = false;
    struct RollbackGuard {
        sqlite3* handle;
        bool& done;
        ~RollbackGuard() {
            if (!done && handle != nullptr) {
                sqlite3_exec(handle, "ROLLBACK", nullptr, nullptr, nullptr);
            }
        }
    } guard{db.get(), committed};

    if (!column_exists(db.get(), "documents", column_name)) {
        return std::unexpected("Database schema missing column: " + std::string(column_name));
    }

    const bool has_updated_at = column_exists(db.get(), "documents", "updated_at");
    const std::string sql = has_updated_at
        ? "UPDATE documents SET " + std::string(column_name) +
              " = ?1, updated_at = CURRENT_TIMESTAMP WHERE id = ?2"
        : "UPDATE documents SET " + std::string(column_name) + " = ?1 WHERE id = ?2";

    auto stmt_res = prepare_stmt(db.get(), sql);
    if (!stmt_res) {
        return std::unexpected(stmt_res.error());
    }
    sqlite3_stmt* stmt = stmt_res->get();
    const bool bind_val_ok =
        value.empty() ? (sqlite3_bind_null(stmt, 1) == SQLITE_OK) : bind_utf8(stmt, 1, value);
    if (!bind_val_ok || !bind_utf8(stmt, 2, doc_id)) {
        return std::unexpected(std::string("SQLite bind error: ") + sqlite3_errmsg(db.get()));
    }
    if (sqlite3_step(stmt) != SQLITE_DONE) {
        return std::unexpected(std::string("SQLite update error: ") + sqlite3_errmsg(db.get()));
    }
    if (sqlite3_changes(db.get()) <= 0) {
        return std::unexpected("Document not found in database.");
    }

    if (sqlite3_exec(db.get(), "COMMIT", nullptr, nullptr, &exec_err) != SQLITE_OK) {
        const std::string msg = exec_err ? exec_err : sqlite3_errmsg(db.get());
        sqlite3_free(exec_err);
        return std::unexpected("Failed to commit transaction: " + msg);
    }
    committed = true;
    return {};
}

}  // namespace

std::expected<void, std::string> Database::update_document_doi(
    const std::filesystem::path& db_path,
    std::string_view doc_id,
    std::string_view normalized_doi) {
    return update_single_document_column(db_path, doc_id, "doi", normalized_doi);
}

std::expected<void, std::string> Database::update_document_arxiv_id(
    const std::filesystem::path& db_path,
    std::string_view doc_id,
    std::string_view normalized_arxiv_id) {
    return update_single_document_column(db_path, doc_id, "arxiv_id", normalized_arxiv_id);
}

std::expected<void, std::string> Database::update_document_isbn(
    const std::filesystem::path& db_path,
    std::string_view doc_id,
    std::string_view normalized_isbn) {
    return update_single_document_column(db_path, doc_id, "isbn", normalized_isbn);
}

std::expected<int, std::string> Database::mark_documents_resolved(
    const std::filesystem::path& db_path,
    const std::vector<std::string>& doc_ids) {
    if (doc_ids.empty()) {
        return 0;
    }

    std::error_code ec;
    if (!std::filesystem::exists(db_path, ec)) {
        return std::unexpected("Database not found: " + db_path.string());
    }

    sqlite3* raw = nullptr;
    const std::string path_str = db_path.string();
    const int rc = sqlite3_open_v2(path_str.c_str(), &raw, SQLITE_OPEN_READWRITE, nullptr);
    SqlitePtr db(raw);
    if (rc != SQLITE_OK) {
        const std::string err = db ? sqlite3_errmsg(db.get()) : sqlite3_errstr(rc);
        return std::unexpected("Failed to open SQLite database for write: " + err);
    }
    sqlite3_busy_timeout(db.get(), 5000);

    if (!column_exists(db.get(), "documents", "processing_status")) {
        return std::unexpected("Database schema is missing documents.processing_status column");
    }
    const bool has_updated_at = column_exists(db.get(), "documents", "updated_at");

    char* exec_err = nullptr;
    if (sqlite3_exec(db.get(), "BEGIN IMMEDIATE", nullptr, nullptr, &exec_err) != SQLITE_OK) {
        const std::string msg = exec_err ? exec_err : sqlite3_errmsg(db.get());
        sqlite3_free(exec_err);
        return std::unexpected("Failed to begin transaction: " + msg);
    }

    bool committed = false;
    struct RollbackGuard {
        sqlite3* handle;
        bool& done;
        ~RollbackGuard() {
            if (!done && handle != nullptr) {
                sqlite3_exec(handle, "ROLLBACK", nullptr, nullptr, nullptr);
            }
        }
    } guard{db.get(), committed};

    const std::string sql = has_updated_at
        ? "UPDATE documents SET processing_status = 'Enriched', updated_at = CURRENT_TIMESTAMP WHERE id = ?1"
        : "UPDATE documents SET processing_status = 'Enriched' WHERE id = ?1";

    auto stmt_res = prepare_stmt(db.get(), sql);
    if (!stmt_res) {
        return std::unexpected(stmt_res.error());
    }
    sqlite3_stmt* stmt = stmt_res->get();

    int updated = 0;
    for (const std::string& id : doc_ids) {
        sqlite3_reset(stmt);
        sqlite3_clear_bindings(stmt);
        if (!bind_utf8(stmt, 1, id)) {
            return std::unexpected(std::string("SQLite bind error: ") + sqlite3_errmsg(db.get()));
        }
        const int step_rc = sqlite3_step(stmt);
        if (step_rc != SQLITE_DONE) {
            return std::unexpected(std::string("SQLite update error: ") + sqlite3_errmsg(db.get()));
        }
        updated += sqlite3_changes(db.get());
    }

    if (sqlite3_exec(db.get(), "COMMIT", nullptr, nullptr, &exec_err) != SQLITE_OK) {
        const std::string msg = exec_err ? exec_err : sqlite3_errmsg(db.get());
        sqlite3_free(exec_err);
        return std::unexpected("Failed to commit transaction: " + msg);
    }
    committed = true;
    return updated;
}

std::expected<int, std::string> Database::update_references_by_doi(
    const std::filesystem::path& db_path,
    const std::vector<ResolvedRefMetadata>& resolved) {
    if (resolved.empty()) {
        return 0;
    }

    std::error_code ec;
    if (!std::filesystem::exists(db_path, ec)) {
        return std::unexpected("Database not found: " + db_path.string());
    }

    sqlite3* raw = nullptr;
    const std::string path_str = db_path.string();
    const int rc = sqlite3_open_v2(path_str.c_str(), &raw, SQLITE_OPEN_READWRITE, nullptr);
    SqlitePtr db(raw);
    if (rc != SQLITE_OK) {
        const std::string err = db ? sqlite3_errmsg(db.get()) : sqlite3_errstr(rc);
        return std::unexpected("Failed to open SQLite database for write: " + err);
    }
    sqlite3_busy_timeout(db.get(), 5000);

    char* exec_err = nullptr;
    if (sqlite3_exec(db.get(), "BEGIN IMMEDIATE", nullptr, nullptr, &exec_err) != SQLITE_OK) {
        const std::string msg = exec_err ? exec_err : sqlite3_errmsg(db.get());
        sqlite3_free(exec_err);
        return std::unexpected("Failed to begin transaction: " + msg);
    }

    bool committed = false;
    struct RollbackGuard {
        sqlite3* handle;
        bool& done;
        ~RollbackGuard() {
            if (!done && handle != nullptr) {
                sqlite3_exec(handle, "ROLLBACK", nullptr, nullptr, nullptr);
            }
        }
    } guard{db.get(), committed};

    if (!table_exists(db.get(), "references_graph")) {
        if (sqlite3_exec(db.get(), "COMMIT", nullptr, nullptr, &exec_err) != SQLITE_OK) {
            const std::string msg = exec_err ? exec_err : sqlite3_errmsg(db.get());
            sqlite3_free(exec_err);
            return std::unexpected("Failed to commit transaction: " + msg);
        }
        committed = true;
        return 0;
    }

    const bool has_abstract_col =
        fetch_table_columns(db.get(), "references_graph").contains("abstract_text");

    const char* update_sql =
        has_abstract_col
            ? "UPDATE references_graph "
              "SET title = COALESCE(NULLIF(TRIM(title), ''), ?2), "
              "    authors_json = CASE "
              "        WHEN ?3 IS NOT NULL AND (authors_json IS NULL OR TRIM(authors_json) IN ('', '[]')) "
              "        THEN ?3 ELSE authors_json END, "
              "    year = COALESCE(year, ?4), "
              "    venue = COALESCE(NULLIF(TRIM(venue), ''), ?5), "
              "    abstract_text = COALESCE(NULLIF(TRIM(abstract_text), ''), ?6) "
              "WHERE LOWER(TRIM(doi)) = LOWER(?1)"
            : "UPDATE references_graph "
              "SET title = COALESCE(NULLIF(TRIM(title), ''), ?2), "
              "    authors_json = CASE "
              "        WHEN ?3 IS NOT NULL AND (authors_json IS NULL OR TRIM(authors_json) IN ('', '[]')) "
              "        THEN ?3 ELSE authors_json END, "
              "    year = COALESCE(year, ?4), "
              "    venue = COALESCE(NULLIF(TRIM(venue), ''), ?5) "
              "WHERE LOWER(TRIM(doi)) = LOWER(?1)";
    auto stmt_res = prepare_stmt(db.get(), update_sql);
    if (!stmt_res) {
        return std::unexpected(stmt_res.error());
    }
    sqlite3_stmt* stmt = stmt_res->get();

    int total_updated = 0;
    for (const ResolvedRefMetadata& item : resolved) {
        const QString doi_trimmed = item.doi.trimmed();
        if (doi_trimmed.isEmpty()) {
            continue;
        }
        sqlite3_reset(stmt);
        sqlite3_clear_bindings(stmt);

        auto bind_opt_q = [stmt](int idx, const QString& val) -> bool {
            const QString t = val.trimmed();
            if (t.isEmpty()) {
                return sqlite3_bind_null(stmt, idx) == SQLITE_OK;
            }
            const QByteArray u = t.toUtf8();
            return bind_utf8(stmt, idx,
                             std::string_view(u.constData(), static_cast<std::size_t>(u.size())));
        };

        QString authors_json;
        const QString auth_trimmed = item.authors_display.trimmed();
        if (!auth_trimmed.isEmpty()) {
            QJsonObject aobj;
            aobj.insert(QStringLiteral("first_name"), QString());
            aobj.insert(QStringLiteral("last_name"), auth_trimmed);
            QJsonArray arr;
            arr.append(aobj);
            authors_json = QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact));
        }

        const bool ok =
            bind_opt_q(1, doi_trimmed) &&
            bind_opt_q(2, item.title) &&
            bind_opt_q(3, authors_json) &&
            (item.year.has_value() ? (sqlite3_bind_int(stmt, 4, *item.year) == SQLITE_OK)
                                   : (sqlite3_bind_null(stmt, 4) == SQLITE_OK)) &&
            bind_opt_q(5, item.venue) &&
            (!has_abstract_col || bind_opt_q(6, item.abstract_text));
        if (!ok || sqlite3_step(stmt) != SQLITE_DONE) {
            return std::unexpected(std::string("SQLite update error: ") + sqlite3_errmsg(db.get()));
        }
        total_updated += sqlite3_changes(db.get());
    }

    if (sqlite3_exec(db.get(), "COMMIT", nullptr, nullptr, &exec_err) != SQLITE_OK) {
        const std::string msg = exec_err ? exec_err : sqlite3_errmsg(db.get());
        sqlite3_free(exec_err);
        return std::unexpected("Failed to commit transaction: " + msg);
    }
    committed = true;
    return total_updated;
}

std::expected<void, std::string> Database::apply_crossref_metadata(
    const std::filesystem::path& db_path,
    std::string_view doc_id,
    const CrossRefWork& work,
    bool replace_references,
    bool overwrite_abstract) {
    std::error_code ec;
    if (!std::filesystem::exists(db_path, ec)) {
        return std::unexpected("Database not found: " + db_path.string());
    }

    sqlite3* raw = nullptr;
    const std::string path_str = db_path.string();
    const int rc = sqlite3_open_v2(path_str.c_str(), &raw, SQLITE_OPEN_READWRITE, nullptr);
    SqlitePtr db(raw);
    if (rc != SQLITE_OK) {
        const std::string err = db ? sqlite3_errmsg(db.get()) : sqlite3_errstr(rc);
        return std::unexpected("Failed to open SQLite database for write: " + err);
    }
    sqlite3_busy_timeout(db.get(), 5000);

    char* exec_err = nullptr;
    if (sqlite3_exec(db.get(), "BEGIN IMMEDIATE", nullptr, nullptr, &exec_err) != SQLITE_OK) {
        const std::string msg = exec_err ? exec_err : sqlite3_errmsg(db.get());
        sqlite3_free(exec_err);
        return std::unexpected("Failed to begin transaction: " + msg);
    }

    bool committed = false;
    struct RollbackGuard {
        sqlite3* handle;
        bool& done;
        ~RollbackGuard() {
            if (!done && handle != nullptr) {
                sqlite3_exec(handle, "ROLLBACK", nullptr, nullptr, nullptr);
            }
        }
    } guard{db.get(), committed};

    const bool has_tags_col = column_exists(db.get(), "documents", "tags");
    const bool has_status_col = column_exists(db.get(), "documents", "processing_status");
    const bool has_volume_col = column_exists(db.get(), "documents", "volume");
    const bool has_pages_col = column_exists(db.get(), "documents", "pages");
    const bool has_arxiv_col = column_exists(db.get(), "documents", "arxiv_id");
    const bool has_isbn_col = column_exists(db.get(), "documents", "isbn");
    const bool has_doc_type_col = column_exists(db.get(), "documents", "document_type");
    const bool has_updated_at_col = column_exists(db.get(), "documents", "updated_at");

    QString existing_title;
    QString existing_abs;
    QString existing_fulltext;
    QString existing_tags_raw;
    QString existing_doi;
    QString existing_arxiv_id;
    QString existing_isbn;
    QString existing_doc_type;
    int existing_has_et_al = 0;
    {
        const std::string sel_sql =
            std::string("SELECT COALESCE(title, ''), COALESCE(abstract_text, ''), "
                        "COALESCE(NULLIF(fulltext_content, ''), pdftotext_content, ''), "
                        "has_et_al, ") +
            (has_tags_col ? "COALESCE(tags, '[]'), " : "'[]', ") +
            "COALESCE(doi, ''), " +
            (has_arxiv_col ? "COALESCE(arxiv_id, ''), " : "'', ") +
            (has_doc_type_col ? "COALESCE(document_type, 'document'), " : "'document', ") +
            (has_isbn_col ? "COALESCE(isbn, '') " : "'' ") +
            "FROM documents WHERE id = ?1 LIMIT 1";
        auto sel_stmt = prepare_stmt(db.get(), sel_sql);
        if (!sel_stmt) {
            return std::unexpected(sel_stmt.error());
        }
        if (!bind_utf8(sel_stmt->get(), 1, doc_id)) {
            return std::unexpected(std::string("SQLite bind error: ") + sqlite3_errmsg(db.get()));
        }
        if (sqlite3_step(sel_stmt->get()) != SQLITE_ROW) {
            return std::unexpected("Document not found in database.");
        }
        existing_title = column_qstring(sel_stmt->get(), 0);
        existing_abs = column_qstring(sel_stmt->get(), 1);
        existing_fulltext = column_qstring(sel_stmt->get(), 2);
        existing_has_et_al = sqlite3_column_int(sel_stmt->get(), 3);
        existing_tags_raw = column_qstring(sel_stmt->get(), 4);
        existing_doi = column_qstring(sel_stmt->get(), 5);
        existing_arxiv_id = column_qstring(sel_stmt->get(), 6);
        existing_doc_type = column_qstring(sel_stmt->get(), 7);
        existing_isbn = column_qstring(sel_stmt->get(), 8);
    }

    QStringList updated_tags;
    {
        const QJsonDocument tdoc = QJsonDocument::fromJson(existing_tags_raw.toUtf8());
        if (tdoc.isArray()) {
            for (const QJsonValue& val : tdoc.array()) {
                if (!val.isString()) {
                    continue;
                }
                const QString tag = val.toString();
                if (tag == QStringLiteral("enrich:api_attempted") ||
                    tag == QStringLiteral("enrich:gemini_attempted")) {
                    continue;
                }
                if (!updated_tags.contains(tag)) {
                    updated_tags.append(tag);
                }
            }
        }
        for (const QString& required_tag :
             {QStringLiteral("enriched_by:api"), QStringLiteral("stage2:api")}) {
            if (!updated_tags.contains(required_tag)) {
                updated_tags.append(required_tag);
            }
        }
    }
    QJsonArray tags_arr;
    for (const QString& t : updated_tags) {
        tags_arr.append(t);
    }
    const QString tags_json =
        QString::fromUtf8(QJsonDocument(tags_arr).toJson(QJsonDocument::Compact));

    const QString final_doi =
        work.doi.trimmed().isEmpty() ? existing_doi.trimmed() : work.doi.trimmed();
    const QString final_arxiv_id =
        work.arxiv_id.trimmed().isEmpty() ? existing_arxiv_id.trimmed() : work.arxiv_id.trimmed();
    const QString final_isbn =
        work.isbn.trimmed().isEmpty() ? existing_isbn.trimmed() : work.isbn.trimmed();
    const QString final_title =
        work.title.trimmed().isEmpty() ? existing_title : work.title.trimmed();
    const QString final_abs =
        ((overwrite_abstract || existing_abs.trimmed().isEmpty()) &&
         !work.abstract_text.trimmed().isEmpty())
            ? work.abstract_text.trimmed()
            : existing_abs;
    const QString final_doc_type =
        work.document_type.trimmed().isEmpty()
            ? (existing_doc_type.trimmed().isEmpty() ? QStringLiteral("document")
                                                     : existing_doc_type.trimmed())
            : work.document_type.trimmed();
    const int final_has_et_al = work.authors.empty() ? existing_has_et_al : 0;

    std::string upd_sql =
        "UPDATE documents SET doi = ?1, title = ?2, year = ?3, publication_date = ?4, "
        "venue = ?5, venue_short = ?6, publisher = ?7, document_type = ?8, "
        "abstract_text = ?9, has_et_al = ?10";
    int next_param = 11;
    if (has_status_col) {
        upd_sql += ", processing_status = 'Enriched'";
    }
    if (has_updated_at_col) {
        upd_sql += ", updated_at = CURRENT_TIMESTAMP";
    }
    int tags_param = -1;
    int vol_param = -1;
    int pages_param = -1;
    int arxiv_param = -1;
    int isbn_param = -1;
    if (has_tags_col) {
        upd_sql += ", tags = ?" + std::to_string(next_param);
        tags_param = next_param++;
    }
    if (has_volume_col) {
        upd_sql += ", volume = ?" + std::to_string(next_param);
        vol_param = next_param++;
    }
    if (has_pages_col) {
        upd_sql += ", pages = ?" + std::to_string(next_param);
        pages_param = next_param++;
    }
    if (has_arxiv_col) {
        upd_sql += ", arxiv_id = ?" + std::to_string(next_param);
        arxiv_param = next_param++;
    }
    if (has_isbn_col) {
        upd_sql += ", isbn = ?" + std::to_string(next_param);
        isbn_param = next_param++;
    }
    const int id_param = next_param++;
    upd_sql += " WHERE id = ?" + std::to_string(id_param);

    {
        auto upd_stmt = prepare_stmt(db.get(), upd_sql);
        if (!upd_stmt) {
            return std::unexpected(upd_stmt.error());
        }
        sqlite3_stmt* s = upd_stmt->get();
        auto bind_qstr = [s](int idx, const QString& val) -> bool {
            const QByteArray u = val.toUtf8();
            return bind_utf8(s, idx, std::string_view(u.constData(), static_cast<std::size_t>(u.size())));
        };
        auto bind_opt_qstr = [s, &bind_qstr](int idx, const QString& val) -> bool {
            if (val.trimmed().isEmpty()) {
                return sqlite3_bind_null(s, idx) == SQLITE_OK;
            }
            return bind_qstr(idx, val.trimmed());
        };

        bool ok = bind_opt_qstr(1, final_doi) &&
                  bind_qstr(2, final_title) &&
                  (work.year.has_value()
                       ? (sqlite3_bind_int(s, 3, *work.year) == SQLITE_OK)
                       : (sqlite3_bind_null(s, 3) == SQLITE_OK)) &&
                  bind_opt_qstr(4, work.publication_date) &&
                  bind_opt_qstr(5, work.venue) &&
                  bind_opt_qstr(6, work.venue_short) &&
                  bind_opt_qstr(7, work.publisher) &&
                  bind_qstr(8, final_doc_type) &&
                  bind_opt_qstr(9, final_abs) &&
                  (sqlite3_bind_int(s, 10, final_has_et_al) == SQLITE_OK);
        if (tags_param > 0) {
            ok = ok && bind_qstr(tags_param, tags_json);
        }
        if (vol_param > 0) {
            ok = ok && bind_opt_qstr(vol_param, work.volume);
        }
        if (pages_param > 0) {
            ok = ok && bind_opt_qstr(pages_param, work.pages);
        }
        if (arxiv_param > 0) {
            ok = ok && bind_opt_qstr(arxiv_param, final_arxiv_id);
        }
        if (isbn_param > 0) {
            ok = ok && bind_opt_qstr(isbn_param, final_isbn);
        }
        ok = ok && bind_utf8(s, id_param, doc_id);
        if (!ok) {
            return std::unexpected(std::string("SQLite bind error: ") + sqlite3_errmsg(db.get()));
        }
        if (sqlite3_step(s) != SQLITE_DONE) {
            return std::unexpected(std::string("SQLite update error: ") + sqlite3_errmsg(db.get()));
        }
    }

    QString display_authors;
    if (!work.authors.empty() && table_exists(db.get(), "document_authors")) {
        {
            auto del_stmt = prepare_stmt(
                db.get(), "DELETE FROM document_authors WHERE document_id = ?1");
            if (!del_stmt || !bind_utf8(del_stmt->get(), 1, doc_id) ||
                sqlite3_step(del_stmt->get()) != SQLITE_DONE) {
                return std::unexpected(std::string("Failed to update authors: ") +
                                       sqlite3_errmsg(db.get()));
            }
        }
        QStringList auth_names;
        for (std::size_t pos = 0; pos < work.authors.size(); ++pos) {
            const AuthorName& a = work.authors[pos];
            auto ins_stmt = prepare_stmt(
                db.get(),
                "INSERT INTO document_authors (document_id, position, first_name, last_name) "
                "VALUES (?1, ?2, ?3, ?4)");
            if (!ins_stmt) {
                return std::unexpected(ins_stmt.error());
            }
            const QByteArray fn = a.first_name.toUtf8();
            const QByteArray ln = a.last_name.toUtf8();
            const bool ok =
                bind_utf8(ins_stmt->get(), 1, doc_id) &&
                (sqlite3_bind_int(ins_stmt->get(), 2, static_cast<int>(pos)) == SQLITE_OK) &&
                bind_utf8(ins_stmt->get(), 3,
                          std::string_view(fn.constData(), static_cast<std::size_t>(fn.size()))) &&
                bind_utf8(ins_stmt->get(), 4,
                          std::string_view(ln.constData(), static_cast<std::size_t>(ln.size())));
            if (!ok || sqlite3_step(ins_stmt->get()) != SQLITE_DONE) {
                return std::unexpected(std::string("Failed to insert author: ") +
                                       sqlite3_errmsg(db.get()));
            }
            const QString disp = a.display_name();
            if (!disp.isEmpty()) {
                auth_names.append(disp);
            }
        }
        display_authors = auth_names.join(QStringLiteral(", "));
    } else if (table_exists(db.get(), "document_authors")) {
        if (auto q_stmt = prepare_stmt(
                db.get(),
                "SELECT COALESCE(GROUP_CONCAT(TRIM(first_name || ' ' || last_name), ', ' ORDER BY position), '') "
                "FROM document_authors WHERE document_id = ?1")) {
            if (bind_utf8(q_stmt->get(), 1, doc_id) &&
                sqlite3_step(q_stmt->get()) == SQLITE_ROW) {
                display_authors = column_qstring(q_stmt->get(), 0).trimmed();
            }
        }
    }

    if (!work.keywords.empty() && table_exists(db.get(), "document_keywords")) {
        int existing_kw_count = 0;
        if (auto cnt_stmt = prepare_stmt(
                db.get(), "SELECT COUNT(*) FROM document_keywords WHERE document_id = ?1")) {
            if (bind_utf8(cnt_stmt->get(), 1, doc_id) &&
                sqlite3_step(cnt_stmt->get()) == SQLITE_ROW) {
                existing_kw_count = sqlite3_column_int(cnt_stmt->get(), 0);
            }
        }
        if (existing_kw_count == 0) {
            QStringList seen_kw;
            for (const QString& raw_kw : work.keywords) {
                const QString kw = raw_kw.trimmed();
                if (kw.isEmpty() || seen_kw.contains(kw, Qt::CaseInsensitive)) {
                    continue;
                }
                seen_kw.append(kw);
                auto ins_kw = prepare_stmt(
                    db.get(),
                    "INSERT INTO document_keywords (document_id, keyword) VALUES (?1, ?2)");
                if (!ins_kw) {
                    return std::unexpected(ins_kw.error());
                }
                const QByteArray kwb = kw.toUtf8();
                const bool ok =
                    bind_utf8(ins_kw->get(), 1, doc_id) &&
                    bind_utf8(ins_kw->get(), 2,
                              std::string_view(kwb.constData(), static_cast<std::size_t>(kwb.size())));
                if (!ok || sqlite3_step(ins_kw->get()) != SQLITE_DONE) {
                    return std::unexpected(std::string("Failed to insert keyword: ") +
                                           sqlite3_errmsg(db.get()));
                }
            }
        }
    }

    if (table_exists(db.get(), "documents_fts")) {
        if (auto del_fts = prepare_stmt(db.get(), "DELETE FROM documents_fts WHERE id = ?1")) {
            if (bind_utf8(del_fts->get(), 1, doc_id)) {
                sqlite3_step(del_fts->get());
            }
        }
        if (auto ins_fts = prepare_stmt(
                db.get(),
                "INSERT INTO documents_fts (id, title, authors, abstract_text, fulltext_content, tags) "
                "VALUES (?1, ?2, ?3, ?4, ?5, ?6)")) {
            auto bind_q = [&](int idx, const QString& v) -> bool {
                const QByteArray u = v.toUtf8();
                return bind_utf8(ins_fts->get(), idx,
                                 std::string_view(u.constData(), static_cast<std::size_t>(u.size())));
            };
            const bool fts_ok = bind_utf8(ins_fts->get(), 1, doc_id) &&
                                bind_q(2, final_title) &&
                                bind_q(3, display_authors) &&
                                bind_q(4, final_abs) &&
                                bind_q(5, existing_fulltext) &&
                                bind_q(6, tags_json);
            if (fts_ok) {
                sqlite3_step(ins_fts->get());
            }
        }
    }

    if (replace_references && !work.references.empty() &&
        table_exists(db.get(), "references_graph")) {
        auto strip_arxiv_ver = [](std::string s) {
            const auto pos = s.rfind('v');
            if (pos != std::string::npos && pos + 1 < s.size()) {
                bool all_digits = true;
                for (std::size_t i = pos + 1; i < s.size(); ++i) {
                    if (!std::isdigit(static_cast<unsigned char>(s[i]))) {
                        all_digits = false;
                        break;
                    }
                }
                if (all_digits) {
                    s.resize(pos);
                }
            }
            return s;
        };

        std::unordered_map<std::string, std::string> doi_to_id;
        if (auto map_stmt = prepare_stmt(
                db.get(),
                "SELECT id, LOWER(TRIM(doi)) FROM documents "
                "WHERE doi IS NOT NULL AND TRIM(doi) != '' AND id != ?1")) {
            if (bind_utf8(map_stmt->get(), 1, doc_id)) {
                while (sqlite3_step(map_stmt->get()) == SQLITE_ROW) {
                    const QString target_id = column_qstring(map_stmt->get(), 0);
                    const QString target_doi = column_qstring(map_stmt->get(), 1);
                    if (!target_id.isEmpty() && !target_doi.isEmpty()) {
                        doi_to_id.emplace(target_doi.toUtf8().toStdString(),
                                          target_id.toUtf8().toStdString());
                    }
                }
            }
        }

        std::unordered_map<std::string, std::string> arxiv_to_id;
        if (has_arxiv_col) {
            if (auto ax_stmt = prepare_stmt(
                    db.get(),
                    "SELECT id, LOWER(TRIM(arxiv_id)) FROM documents "
                    "WHERE arxiv_id IS NOT NULL AND TRIM(arxiv_id) != '' AND id != ?1")) {
                if (bind_utf8(ax_stmt->get(), 1, doc_id)) {
                    while (sqlite3_step(ax_stmt->get()) == SQLITE_ROW) {
                        const std::string tid = column_qstring(ax_stmt->get(), 0).toUtf8().toStdString();
                        const std::string tax = column_qstring(ax_stmt->get(), 1).toUtf8().toStdString();
                        if (!tid.empty() && !tax.empty()) {
                            arxiv_to_id.emplace(tax, tid);
                            arxiv_to_id.emplace(strip_arxiv_ver(tax), tid);
                        }
                    }
                }
            }
        }

        if (auto del_ref = prepare_stmt(
                db.get(), "DELETE FROM references_graph WHERE source_document_id = ?1")) {
            if (!bind_utf8(del_ref->get(), 1, doc_id) ||
                sqlite3_step(del_ref->get()) != SQLITE_DONE) {
                return std::unexpected(std::string("Failed to clear references: ") +
                                       sqlite3_errmsg(db.get()));
            }
        }

        const bool ref_has_cols =
            column_exists(db.get(), "references_graph", "raw_citation") &&
            column_exists(db.get(), "references_graph", "title") &&
            column_exists(db.get(), "references_graph", "authors_json") &&
            column_exists(db.get(), "references_graph", "year") &&
            column_exists(db.get(), "references_graph", "venue") &&
            column_exists(db.get(), "references_graph", "doi");
        const bool ref_has_arxiv = column_exists(db.get(), "references_graph", "arxiv_id");

        if (ref_has_cols) {
            const char* ins_sql =
                ref_has_arxiv
                    ? "INSERT OR REPLACE INTO references_graph "
                      "(id, source_document_id, raw_citation, title, authors_json, year, venue, doi, resolved_document_id, arxiv_id) "
                      "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10)"
                    : "INSERT OR REPLACE INTO references_graph "
                      "(id, source_document_id, raw_citation, title, authors_json, year, venue, doi, resolved_document_id) "
                      "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9)";

            for (std::size_t idx = 0; idx < work.references.size(); ++idx) {
                const PaperReference& ref = work.references[idx];
                const std::string edge_id =
                    std::string(doc_id) + ":cr:" + std::to_string(idx);

                QString authors_json = QStringLiteral("[]");
                if (!ref.authors_display.isEmpty()) {
                    QJsonObject aobj;
                    aobj.insert(QStringLiteral("first_name"), QString());
                    aobj.insert(QStringLiteral("last_name"), ref.authors_display);
                    QJsonArray arr;
                    arr.append(aobj);
                    authors_json = QString::fromUtf8(
                        QJsonDocument(arr).toJson(QJsonDocument::Compact));
                }

                std::string resolved_id;
                if (!ref.doi.isEmpty()) {
                    const std::string lower_doi = ref.doi.toLower().toUtf8().toStdString();
                    if (const auto it = doi_to_id.find(lower_doi); it != doi_to_id.end()) {
                        resolved_id = it->second;
                    }
                }
                if (resolved_id.empty() && !ref.arxiv_id.isEmpty()) {
                    const std::string lower_ax = ref.arxiv_id.toLower().toUtf8().toStdString();
                    if (const auto it = arxiv_to_id.find(lower_ax); it != arxiv_to_id.end()) {
                        resolved_id = it->second;
                    } else if (const auto it2 = arxiv_to_id.find(strip_arxiv_ver(lower_ax));
                               it2 != arxiv_to_id.end()) {
                        resolved_id = it2->second;
                    }
                }

                auto ins_ref = prepare_stmt(db.get(), ins_sql);
                if (!ins_ref) {
                    return std::unexpected(ins_ref.error());
                }
                sqlite3_stmt* rs = ins_ref->get();
                auto bind_rs_opt = [rs](int param, const QString& v) -> bool {
                    if (v.trimmed().isEmpty()) {
                        return sqlite3_bind_null(rs, param) == SQLITE_OK;
                    }
                    const QByteArray u = v.trimmed().toUtf8();
                    return bind_utf8(rs, param,
                                     std::string_view(u.constData(), static_cast<std::size_t>(u.size())));
                };
                const QByteArray aj = authors_json.toUtf8();
                bool ok =
                    bind_utf8(rs, 1, edge_id) &&
                    bind_utf8(rs, 2, doc_id) &&
                    bind_rs_opt(3, ref.raw_citation) &&
                    bind_rs_opt(4, ref.title) &&
                    bind_utf8(rs, 5, std::string_view(aj.constData(), static_cast<std::size_t>(aj.size()))) &&
                    (ref.year.has_value()
                         ? (sqlite3_bind_int(rs, 6, *ref.year) == SQLITE_OK)
                         : (sqlite3_bind_null(rs, 6) == SQLITE_OK)) &&
                    bind_rs_opt(7, ref.venue) &&
                    bind_rs_opt(8, ref.doi) &&
                    (resolved_id.empty()
                         ? (sqlite3_bind_null(rs, 9) == SQLITE_OK)
                         : bind_utf8(rs, 9, resolved_id));
                if (ok && ref_has_arxiv) {
                    ok = bind_rs_opt(10, ref.arxiv_id);
                }
                if (!ok || sqlite3_step(rs) != SQLITE_DONE) {
                    return std::unexpected(std::string("Failed to insert reference: ") +
                                           sqlite3_errmsg(db.get()));
                }
            }
        }
    }

    if (sqlite3_exec(db.get(), "COMMIT", nullptr, nullptr, &exec_err) != SQLITE_OK) {
        const std::string msg = exec_err ? exec_err : sqlite3_errmsg(db.get());
        sqlite3_free(exec_err);
        return std::unexpected("Failed to commit transaction: " + msg);
    }
    committed = true;
    return {};
}

std::expected<void, std::string> Database::update_document_metadata(
    const std::filesystem::path& db_path,
    std::string_view doc_id,
    const EditablePaperMetadata& meta) {
    const QString trimmed_title = meta.title.trimmed();
    if (trimmed_title.isEmpty()) {
        return std::unexpected("Title cannot be empty.");
    }

    std::error_code ec;
    if (!std::filesystem::exists(db_path, ec)) {
        return std::unexpected("Database not found: " + db_path.string());
    }

    sqlite3* raw = nullptr;
    const std::string path_str = db_path.string();
    const int rc = sqlite3_open_v2(path_str.c_str(), &raw, SQLITE_OPEN_READWRITE, nullptr);
    SqlitePtr db(raw);
    if (rc != SQLITE_OK) {
        const std::string err = db ? sqlite3_errmsg(db.get()) : sqlite3_errstr(rc);
        return std::unexpected("Failed to open SQLite database for write: " + err);
    }
    sqlite3_busy_timeout(db.get(), 5000);

    char* exec_err = nullptr;
    if (sqlite3_exec(db.get(), "BEGIN IMMEDIATE", nullptr, nullptr, &exec_err) != SQLITE_OK) {
        const std::string msg = exec_err ? exec_err : sqlite3_errmsg(db.get());
        sqlite3_free(exec_err);
        return std::unexpected("Failed to begin transaction: " + msg);
    }

    bool committed = false;
    struct RollbackGuard {
        sqlite3* handle;
        bool& done;
        ~RollbackGuard() {
            if (!done && handle != nullptr) {
                sqlite3_exec(handle, "ROLLBACK", nullptr, nullptr, nullptr);
            }
        }
    } guard{db.get(), committed};

    const bool has_tags_col = column_exists(db.get(), "documents", "tags");
    const bool has_doc_type_col = column_exists(db.get(), "documents", "document_type");
    const bool has_pub_date_col = column_exists(db.get(), "documents", "publication_date");
    const bool has_venue_short_col = column_exists(db.get(), "documents", "venue_short");
    const bool has_publisher_col = column_exists(db.get(), "documents", "publisher");
    const bool has_arxiv_col = column_exists(db.get(), "documents", "arxiv_id");
    const bool has_isbn_col = column_exists(db.get(), "documents", "isbn");
    const bool has_updated_at_col = column_exists(db.get(), "documents", "updated_at");

    QString existing_fulltext;
    QString existing_tags_raw = QStringLiteral("[]");
    {
        const std::string sel_sql =
            std::string("SELECT COALESCE(NULLIF(fulltext_content, ''), pdftotext_content, ''), ") +
            (has_tags_col ? "COALESCE(tags, '[]') " : "'[]' ") +
            "FROM documents WHERE id = ?1 LIMIT 1";
        auto sel_stmt = prepare_stmt(db.get(), sel_sql);
        if (!sel_stmt) {
            return std::unexpected(sel_stmt.error());
        }
        if (!bind_utf8(sel_stmt->get(), 1, doc_id)) {
            return std::unexpected(std::string("SQLite bind error: ") + sqlite3_errmsg(db.get()));
        }
        if (sqlite3_step(sel_stmt->get()) != SQLITE_ROW) {
            return std::unexpected("Document not found in database.");
        }
        existing_fulltext = column_qstring(sel_stmt->get(), 0);
        existing_tags_raw = column_qstring(sel_stmt->get(), 1);
    }

    const QString final_doc_type = meta.document_type.trimmed().isEmpty()
                                       ? QStringLiteral("document")
                                       : meta.document_type.trimmed().toLower();
    const int has_et_al_int = meta.has_et_al ? 1 : 0;

    std::string upd_sql =
        "UPDATE documents SET title = ?1, year = ?2, venue = ?3, doi = ?4, "
        "abstract_text = ?5, has_et_al = ?6";
    int next_param = 7;
    int doc_type_param = -1;
    int pub_date_param = -1;
    int venue_short_param = -1;
    int publisher_param = -1;
    int arxiv_param = -1;
    int isbn_param = -1;

    if (has_doc_type_col) {
        upd_sql += ", document_type = ?" + std::to_string(next_param);
        doc_type_param = next_param++;
    }
    if (has_pub_date_col) {
        upd_sql += ", publication_date = ?" + std::to_string(next_param);
        pub_date_param = next_param++;
    }
    if (has_venue_short_col) {
        upd_sql += ", venue_short = ?" + std::to_string(next_param);
        venue_short_param = next_param++;
    }
    if (has_publisher_col) {
        upd_sql += ", publisher = ?" + std::to_string(next_param);
        publisher_param = next_param++;
    }
    if (has_arxiv_col) {
        upd_sql += ", arxiv_id = ?" + std::to_string(next_param);
        arxiv_param = next_param++;
    }
    if (has_isbn_col) {
        upd_sql += ", isbn = ?" + std::to_string(next_param);
        isbn_param = next_param++;
    }
    if (has_updated_at_col) {
        upd_sql += ", updated_at = CURRENT_TIMESTAMP";
    }
    const int id_param = next_param++;
    upd_sql += " WHERE id = ?" + std::to_string(id_param);

    {
        auto upd_stmt = prepare_stmt(db.get(), upd_sql);
        if (!upd_stmt) {
            return std::unexpected(upd_stmt.error());
        }
        sqlite3_stmt* s = upd_stmt->get();
        auto bind_qstr = [s](int idx, const QString& val) -> bool {
            const QByteArray u = val.toUtf8();
            return bind_utf8(s, idx,
                             std::string_view(u.constData(), static_cast<std::size_t>(u.size())));
        };
        auto bind_opt_qstr = [&bind_qstr, s](int idx, const QString& val) -> bool {
            const QString t = val.trimmed();
            if (t.isEmpty()) {
                return sqlite3_bind_null(s, idx) == SQLITE_OK;
            }
            return bind_qstr(idx, t);
        };

        bool ok = bind_qstr(1, trimmed_title) &&
                  (meta.year.has_value()
                       ? (sqlite3_bind_int(s, 2, *meta.year) == SQLITE_OK)
                       : (sqlite3_bind_null(s, 2) == SQLITE_OK)) &&
                  bind_opt_qstr(3, meta.venue) &&
                  bind_opt_qstr(4, meta.doi) &&
                  bind_opt_qstr(5, meta.abstract_text) &&
                  (sqlite3_bind_int(s, 6, has_et_al_int) == SQLITE_OK);
        if (doc_type_param > 0) {
            ok = ok && bind_qstr(doc_type_param, final_doc_type);
        }
        if (pub_date_param > 0) {
            ok = ok && bind_opt_qstr(pub_date_param, meta.publication_date);
        }
        if (venue_short_param > 0) {
            ok = ok && bind_opt_qstr(venue_short_param, meta.venue_short);
        }
        if (publisher_param > 0) {
            ok = ok && bind_opt_qstr(publisher_param, meta.publisher);
        }
        if (arxiv_param > 0) {
            ok = ok && bind_opt_qstr(arxiv_param, meta.arxiv_id);
        }
        if (isbn_param > 0) {
            ok = ok && bind_opt_qstr(isbn_param, meta.isbn);
        }
        ok = ok && bind_utf8(s, id_param, doc_id);
        if (!ok || sqlite3_step(s) != SQLITE_DONE) {
            return std::unexpected(std::string("SQLite update error: ") + sqlite3_errmsg(db.get()));
        }
    }

    QString display_authors;
    if (table_exists(db.get(), "document_authors")) {
        auto del_stmt =
            prepare_stmt(db.get(), "DELETE FROM document_authors WHERE document_id = ?1");
        if (!del_stmt || !bind_utf8(del_stmt->get(), 1, doc_id) ||
            sqlite3_step(del_stmt->get()) != SQLITE_DONE) {
            return std::unexpected(std::string("Failed to update authors: ") +
                                   sqlite3_errmsg(db.get()));
        }

        QStringList auth_names;
        for (std::size_t pos = 0; pos < meta.authors.size(); ++pos) {
            const AuthorName& a = meta.authors[pos];
            const QString disp = a.display_name();
            if (disp.isEmpty()) {
                continue;
            }
            auto ins_stmt = prepare_stmt(
                db.get(),
                "INSERT INTO document_authors (document_id, position, first_name, last_name) "
                "VALUES (?1, ?2, ?3, ?4)");
            if (!ins_stmt) {
                return std::unexpected(ins_stmt.error());
            }
            const QByteArray fn = a.first_name.trimmed().toUtf8();
            const QByteArray ln = a.last_name.trimmed().toUtf8();
            const bool ok =
                bind_utf8(ins_stmt->get(), 1, doc_id) &&
                (sqlite3_bind_int(ins_stmt->get(), 2, static_cast<int>(pos)) == SQLITE_OK) &&
                bind_utf8(ins_stmt->get(), 3,
                          std::string_view(fn.constData(), static_cast<std::size_t>(fn.size()))) &&
                bind_utf8(ins_stmt->get(), 4,
                          std::string_view(ln.constData(), static_cast<std::size_t>(ln.size())));
            if (!ok || sqlite3_step(ins_stmt->get()) != SQLITE_DONE) {
                return std::unexpected(std::string("Failed to insert author: ") +
                                       sqlite3_errmsg(db.get()));
            }
            auth_names.append(disp);
        }
        display_authors = auth_names.join(QStringLiteral(", "));
    }

    if (table_exists(db.get(), "document_keywords")) {
        auto del_kw =
            prepare_stmt(db.get(), "DELETE FROM document_keywords WHERE document_id = ?1");
        if (!del_kw || !bind_utf8(del_kw->get(), 1, doc_id) ||
            sqlite3_step(del_kw->get()) != SQLITE_DONE) {
            return std::unexpected(std::string("Failed to update keywords: ") +
                                   sqlite3_errmsg(db.get()));
        }

        QStringList seen_kw;
        for (const QString& raw_kw : meta.keywords) {
            const QString kw = raw_kw.trimmed();
            if (kw.isEmpty() || seen_kw.contains(kw, Qt::CaseInsensitive)) {
                continue;
            }
            seen_kw.append(kw);
            auto ins_kw = prepare_stmt(
                db.get(),
                "INSERT INTO document_keywords (document_id, keyword) VALUES (?1, ?2)");
            if (!ins_kw) {
                return std::unexpected(ins_kw.error());
            }
            const QByteArray kwb = kw.toUtf8();
            const bool ok =
                bind_utf8(ins_kw->get(), 1, doc_id) &&
                bind_utf8(ins_kw->get(), 2,
                          std::string_view(kwb.constData(), static_cast<std::size_t>(kwb.size())));
            if (!ok || sqlite3_step(ins_kw->get()) != SQLITE_DONE) {
                return std::unexpected(std::string("Failed to insert keyword: ") +
                                       sqlite3_errmsg(db.get()));
            }
        }
    }

    if (table_exists(db.get(), "documents_fts")) {
        if (auto del_fts = prepare_stmt(db.get(), "DELETE FROM documents_fts WHERE id = ?1")) {
            if (bind_utf8(del_fts->get(), 1, doc_id)) {
                sqlite3_step(del_fts->get());
            }
        }
        if (auto ins_fts = prepare_stmt(
                db.get(),
                "INSERT INTO documents_fts (id, title, authors, abstract_text, fulltext_content, tags) "
                "VALUES (?1, ?2, ?3, ?4, ?5, ?6)")) {
            auto bind_q = [&](int idx, const QString& v) -> bool {
                const QByteArray u = v.toUtf8();
                return bind_utf8(ins_fts->get(), idx,
                                 std::string_view(u.constData(), static_cast<std::size_t>(u.size())));
            };
            const bool fts_ok = bind_utf8(ins_fts->get(), 1, doc_id) &&
                                bind_q(2, trimmed_title) &&
                                bind_q(3, display_authors) &&
                                bind_q(4, meta.abstract_text.trimmed()) &&
                                bind_q(5, existing_fulltext) &&
                                bind_q(6, existing_tags_raw);
            if (fts_ok) {
                sqlite3_step(ins_fts->get());
            }
        }
    }

    if (sqlite3_exec(db.get(), "COMMIT", nullptr, nullptr, &exec_err) != SQLITE_OK) {
        const std::string msg = exec_err ? exec_err : sqlite3_errmsg(db.get());
        sqlite3_free(exec_err);
        return std::unexpected("Failed to commit transaction: " + msg);
    }
    committed = true;
    return {};
}

std::expected<void, std::string> Database::merge_documents(
    const std::filesystem::path& db_path,
    std::string_view primary_doc_id,
    const std::vector<std::string>& secondary_doc_ids,
    const std::vector<MergeFileSpec>& final_files) {
    if (primary_doc_id.empty()) {
        return std::unexpected("Primary document ID cannot be empty.");
    }
    std::vector<std::string> secondaries;
    {
        std::unordered_set<std::string> seen;
        seen.emplace(primary_doc_id);
        for (const std::string& sid : secondary_doc_ids) {
            if (sid == primary_doc_id) {
                return std::unexpected("Secondary document ID cannot match primary document ID.");
            }
            if (!sid.empty() && seen.insert(sid).second) {
                secondaries.push_back(sid);
            }
        }
    }
    if (secondaries.empty()) {
        return std::unexpected("At least one secondary document ID is required to merge.");
    }

    std::error_code ec;
    if (!std::filesystem::exists(db_path, ec)) {
        return std::unexpected("Database not found: " + db_path.string());
    }

    sqlite3* raw = nullptr;
    const std::string path_str = db_path.string();
    const int rc = sqlite3_open_v2(path_str.c_str(), &raw, SQLITE_OPEN_READWRITE, nullptr);
    SqlitePtr db(raw);
    if (rc != SQLITE_OK) {
        const std::string err = db ? sqlite3_errmsg(db.get()) : sqlite3_errstr(rc);
        return std::unexpected("Failed to open SQLite database for write: " + err);
    }
    sqlite3_busy_timeout(db.get(), 5000);
    sqlite3_exec(db.get(), "PRAGMA foreign_keys = ON;", nullptr, nullptr, nullptr);

    char* exec_err = nullptr;
    if (sqlite3_exec(db.get(), "BEGIN IMMEDIATE", nullptr, nullptr, &exec_err) != SQLITE_OK) {
        const std::string msg = exec_err ? exec_err : sqlite3_errmsg(db.get());
        sqlite3_free(exec_err);
        return std::unexpected("Failed to begin transaction: " + msg);
    }

    bool committed = false;
    struct RollbackGuard {
        sqlite3* handle;
        bool& done;
        ~RollbackGuard() {
            if (!done && handle != nullptr) {
                sqlite3_exec(handle, "ROLLBACK", nullptr, nullptr, nullptr);
            }
        }
    } guard{db.get(), committed};

    const auto doc_exists = [&](std::string_view doc_id) -> std::expected<bool, std::string> {
        auto st = prepare_stmt(db.get(), "SELECT 1 FROM documents WHERE id = ?1 LIMIT 1");
        if (!st) {
            return std::unexpected(st.error());
        }
        if (!bind_utf8(st->get(), 1, doc_id)) {
            return std::unexpected(std::string("SQLite bind error: ") + sqlite3_errmsg(db.get()));
        }
        return sqlite3_step(st->get()) == SQLITE_ROW;
    };

    const auto prim_exists = doc_exists(primary_doc_id);
    if (!prim_exists) {
        return std::unexpected(prim_exists.error());
    }
    if (!*prim_exists) {
        return std::unexpected("Primary document not found in database.");
    }
    for (const std::string& sid : secondaries) {
        const auto sec_exists = doc_exists(sid);
        if (!sec_exists) {
            return std::unexpected(sec_exists.error());
        }
        if (!*sec_exists) {
            return std::unexpected("Secondary document not found in database: " + sid);
        }
    }

    const auto read_text_col = [&](std::string_view doc_id,
                                   const char* col) -> std::optional<QString> {
        if (!column_exists(db.get(), "documents", col)) {
            return std::nullopt;
        }
        const std::string sql =
            std::string("SELECT ") + col + " FROM documents WHERE id = ?1 LIMIT 1";
        auto st = prepare_stmt(db.get(), sql);
        if (!st || !bind_utf8(st->get(), 1, doc_id)) {
            return std::nullopt;
        }
        if (sqlite3_step(st->get()) == SQLITE_ROW &&
            sqlite3_column_type(st->get(), 0) != SQLITE_NULL) {
            return column_qstring(st->get(), 0);
        }
        return QString();
    };

    const auto write_text_col = [&](std::string_view doc_id, const char* col,
                                    const QString& val) -> std::expected<void, std::string> {
        const std::string sql =
            std::string("UPDATE documents SET ") + col + " = ?1 WHERE id = ?2";
        auto st = prepare_stmt(db.get(), sql);
        if (!st) {
            return std::unexpected(st.error());
        }
        const QByteArray utf8 = val.toUtf8();
        if (!bind_utf8(st->get(), 1,
                       std::string_view(utf8.constData(), static_cast<std::size_t>(utf8.size()))) ||
            !bind_utf8(st->get(), 2, doc_id) || sqlite3_step(st->get()) != SQLITE_DONE) {
            return std::unexpected(std::string("SQLite update error: ") + sqlite3_errmsg(db.get()));
        }
        return {};
    };

    // 1. Backfill missing scalar text metadata on primary from secondaries
    constexpr std::array<const char*, 10> kTextCols{{
        "doi",
        "arxiv_id",
        "venue",
        "venue_short",
        "publisher",
        "publication_date",
        "abstract_text",
        "tex_content",
        "pdftotext_content",
        "fulltext_content",
    }};
    for (const char* col : kTextCols) {
        const auto cur = read_text_col(primary_doc_id, col);
        if (!cur.has_value() || !cur->trimmed().isEmpty()) {
            continue;
        }
        for (const std::string& sid : secondaries) {
            const auto cand = read_text_col(sid, col);
            if (cand.has_value() && !cand->trimmed().isEmpty()) {
                if (auto w = write_text_col(primary_doc_id, col, *cand); !w) {
                    return w;
                }
                break;
            }
        }
    }

    // Backfill year if NULL
    if (column_exists(db.get(), "documents", "year")) {
        auto read_year = [&](std::string_view doc_id) -> std::optional<int> {
            auto st = prepare_stmt(db.get(), "SELECT year FROM documents WHERE id = ?1 LIMIT 1");
            if (st && bind_utf8(st->get(), 1, doc_id) && sqlite3_step(st->get()) == SQLITE_ROW &&
                sqlite3_column_type(st->get(), 0) != SQLITE_NULL) {
                return sqlite3_column_int(st->get(), 0);
            }
            return std::nullopt;
        };
        if (!read_year(primary_doc_id).has_value()) {
            for (const std::string& sid : secondaries) {
                if (const auto yr = read_year(sid); yr.has_value()) {
                    auto upd =
                        prepare_stmt(db.get(), "UPDATE documents SET year = ?1 WHERE id = ?2");
                    if (!upd || sqlite3_bind_int(upd->get(), 1, *yr) != SQLITE_OK ||
                        !bind_utf8(upd->get(), 2, primary_doc_id) ||
                        sqlite3_step(upd->get()) != SQLITE_DONE) {
                        return std::unexpected(std::string("SQLite update error: ") +
                                               sqlite3_errmsg(db.get()));
                    }
                    break;
                }
            }
        }
    }

    // Backfill fulltext_format if empty or 'None'
    if (const auto fmt = read_text_col(primary_doc_id, "fulltext_format");
        fmt.has_value() &&
        (fmt->trimmed().isEmpty() || fmt->compare(QStringLiteral("None"), Qt::CaseInsensitive) == 0)) {
        for (const std::string& sid : secondaries) {
            const auto cfmt = read_text_col(sid, "fulltext_format");
            if (cfmt.has_value() && !cfmt->trimmed().isEmpty() &&
                cfmt->compare(QStringLiteral("None"), Qt::CaseInsensitive) != 0) {
                if (auto w = write_text_col(primary_doc_id, "fulltext_format", *cfmt); !w) {
                    return w;
                }
                break;
            }
        }
    }

    // Upgrade document_type from preprint/document if Journal file or published secondary exists
    if (const auto dtype = read_text_col(primary_doc_id, "document_type"); dtype.has_value()) {
        const QString dl = dtype->trimmed().toLower();
        if (dl.isEmpty() || dl == QStringLiteral("preprint") || dl == QStringLiteral("document")) {
            bool has_journal_role = false;
            for (const MergeFileSpec& spec : final_files) {
                if (spec.role.trimmed().compare(QStringLiteral("Journal"), Qt::CaseInsensitive) == 0) {
                    has_journal_role = true;
                    break;
                }
            }
            QString upgraded_type;
            for (const std::string& sid : secondaries) {
                if (const auto stype = read_text_col(sid, "document_type"); stype.has_value()) {
                    const QString sl = stype->trimmed().toLower();
                    if (!sl.isEmpty() && sl != QStringLiteral("preprint") &&
                        sl != QStringLiteral("document")) {
                        upgraded_type = stype->trimmed();
                        break;
                    }
                }
            }
            if (upgraded_type.isEmpty() && has_journal_role) {
                upgraded_type = QStringLiteral("journal_article");
            }
            if (!upgraded_type.isEmpty()) {
                if (auto w = write_text_col(primary_doc_id, "document_type", upgraded_type); !w) {
                    return w;
                }
            }
        }
    }

    // 2. Cache file sizes and replace document_files on primary
    std::unordered_map<std::string, std::int64_t> cached_sizes;
    std::vector<std::string> all_ids;
    all_ids.emplace_back(primary_doc_id);
    all_ids.insert(all_ids.end(), secondaries.begin(), secondaries.end());

    for (const std::string& did : all_ids) {
        if (auto st = prepare_stmt(
                db.get(),
                "SELECT file_path, COALESCE(file_size_bytes, 0) FROM documents WHERE id = ?1")) {
            if (bind_utf8(st->get(), 1, did) && sqlite3_step(st->get()) == SQLITE_ROW) {
                const std::string fp = column_qstring(st->get(), 0).toUtf8().toStdString();
                const std::int64_t sz = sqlite3_column_int64(st->get(), 1);
                if (!fp.empty() && sz > 0) {
                    cached_sizes.try_emplace(fp, sz);
                }
            }
        }
        if (table_exists(db.get(), "document_files")) {
            if (auto st = prepare_stmt(
                    db.get(),
                    "SELECT file_path, file_size_bytes FROM document_files WHERE document_id = ?1")) {
                if (bind_utf8(st->get(), 1, did)) {
                    while (sqlite3_step(st->get()) == SQLITE_ROW) {
                        const std::string fp = column_qstring(st->get(), 0).toUtf8().toStdString();
                        const std::int64_t sz = sqlite3_column_int64(st->get(), 1);
                        if (!fp.empty() && sz > 0) {
                            cached_sizes.try_emplace(fp, sz);
                        }
                    }
                }
            }
        }
    }

    std::unordered_set<std::string> attached_paths;
    if (const auto prim_fp = read_text_col(primary_doc_id, "file_path");
        prim_fp.has_value() && !prim_fp->isEmpty()) {
        attached_paths.insert(prim_fp->toUtf8().toStdString());
    }

    if (table_exists(db.get(), "document_files")) {
        auto del_files =
            prepare_stmt(db.get(), "DELETE FROM document_files WHERE document_id = ?1");
        if (!del_files || !bind_utf8(del_files->get(), 1, primary_doc_id) ||
            sqlite3_step(del_files->get()) != SQLITE_DONE) {
            return std::unexpected(std::string("Failed to clear document_files: ") +
                                   sqlite3_errmsg(db.get()));
        }

        std::unordered_set<std::string> inserted_files;
        for (const MergeFileSpec& spec : final_files) {
            const QString fp_q = spec.file_path.trimmed();
            if (fp_q.isEmpty()) {
                continue;
            }
            const std::string fp = fp_q.toUtf8().toStdString();
            if (!inserted_files.insert(fp).second) {
                continue;
            }
            attached_paths.insert(fp);

            std::int64_t sz = 0;
            if (const auto it = cached_sizes.find(fp); it != cached_sizes.end()) {
                sz = it->second;
            } else {
                const QString expanded =
                    fp_q.startsWith(QStringLiteral("~/")) ? QDir::homePath() + fp_q.mid(1) : fp_q;
                std::error_code fsec;
                const auto fsz = std::filesystem::file_size(expanded.toStdString(), fsec);
                if (!fsec) {
                    sz = static_cast<std::int64_t>(fsz);
                }
            }

            const QString role_q =
                spec.role.trimmed().isEmpty() ? QStringLiteral("Journal") : spec.role.trimmed();
            const QByteArray role_utf8 = role_q.toUtf8();
            auto ins = prepare_stmt(
                db.get(),
                "INSERT INTO document_files (document_id, file_path, role, file_size_bytes) "
                "VALUES (?1, ?2, ?3, ?4)");
            if (!ins || !bind_utf8(ins->get(), 1, primary_doc_id) ||
                !bind_utf8(ins->get(), 2, fp) ||
                !bind_utf8(ins->get(), 3,
                           std::string_view(role_utf8.constData(),
                                            static_cast<std::size_t>(role_utf8.size()))) ||
                sqlite3_bind_int64(ins->get(), 4, sz) != SQLITE_OK ||
                sqlite3_step(ins->get()) != SQLITE_DONE) {
                return std::unexpected(std::string("Failed to insert document_files: ") +
                                       sqlite3_errmsg(db.get()));
            }
        }
    }

    // Clean & merge duplicate_paths on primary (strip paths now attached as real files)
    if (column_exists(db.get(), "documents", "duplicate_paths")) {
        QJsonArray merged_dups;
        std::unordered_set<std::string> seen_dups;
        for (const std::string& did : all_ids) {
            const auto raw_dups = read_text_col(did, "duplicate_paths");
            if (!raw_dups.has_value() || raw_dups->trimmed().isEmpty()) {
                continue;
            }
            const QJsonDocument jdoc = QJsonDocument::fromJson(raw_dups->toUtf8());
            if (!jdoc.isArray()) {
                continue;
            }
            for (const QJsonValue& val : jdoc.array()) {
                const QString p = val.toString().trimmed();
                if (p.isEmpty()) {
                    continue;
                }
                const std::string ps = p.toUtf8().toStdString();
                if (!attached_paths.contains(ps) && seen_dups.insert(ps).second) {
                    merged_dups.append(p);
                }
            }
        }
        const QString dups_json =
            QString::fromUtf8(QJsonDocument(merged_dups).toJson(QJsonDocument::Compact));
        if (auto w = write_text_col(primary_doc_id, "duplicate_paths", dups_json); !w) {
            return w;
        }
    }

    // 3. Authors & Keywords
    if (table_exists(db.get(), "document_authors")) {
        int prim_auth_count = 0;
        if (auto cnt = prepare_stmt(
                db.get(), "SELECT COUNT(*) FROM document_authors WHERE document_id = ?1")) {
            if (bind_utf8(cnt->get(), 1, primary_doc_id) && sqlite3_step(cnt->get()) == SQLITE_ROW) {
                prim_auth_count = sqlite3_column_int(cnt->get(), 0);
            }
        }
        if (prim_auth_count == 0) {
            for (const std::string& sid : secondaries) {
                int sec_cnt = 0;
                if (auto cnt = prepare_stmt(
                        db.get(),
                        "SELECT COUNT(*) FROM document_authors WHERE document_id = ?1")) {
                    if (bind_utf8(cnt->get(), 1, sid) && sqlite3_step(cnt->get()) == SQLITE_ROW) {
                        sec_cnt = sqlite3_column_int(cnt->get(), 0);
                    }
                }
                if (sec_cnt > 0) {
                    auto copy_st = prepare_stmt(
                        db.get(),
                        "INSERT INTO document_authors (document_id, position, first_name, last_name) "
                        "SELECT ?1, position, first_name, last_name FROM document_authors "
                        "WHERE document_id = ?2");
                    if (!copy_st || !bind_utf8(copy_st->get(), 1, primary_doc_id) ||
                        !bind_utf8(copy_st->get(), 2, sid) ||
                        sqlite3_step(copy_st->get()) != SQLITE_DONE) {
                        return std::unexpected(std::string("Failed to copy authors: ") +
                                               sqlite3_errmsg(db.get()));
                    }
                    break;
                }
            }
        }
    }

    if (table_exists(db.get(), "document_keywords")) {
        std::unordered_set<std::string> seen_kw;
        if (auto st = prepare_stmt(
                db.get(), "SELECT keyword FROM document_keywords WHERE document_id = ?1")) {
            if (bind_utf8(st->get(), 1, primary_doc_id)) {
                while (sqlite3_step(st->get()) == SQLITE_ROW) {
                    const QString kw = column_qstring(st->get(), 0).trimmed().toLower();
                    if (!kw.isEmpty()) {
                        seen_kw.insert(kw.toUtf8().toStdString());
                    }
                }
            }
        }
        for (const std::string& sid : secondaries) {
            if (auto st = prepare_stmt(
                    db.get(), "SELECT keyword FROM document_keywords WHERE document_id = ?1")) {
                if (bind_utf8(st->get(), 1, sid)) {
                    while (sqlite3_step(st->get()) == SQLITE_ROW) {
                        const QString kw = column_qstring(st->get(), 0).trimmed();
                        const std::string kl = kw.toLower().toUtf8().toStdString();
                        if (!kw.isEmpty() && seen_kw.insert(kl).second) {
                            auto ins = prepare_stmt(
                                db.get(),
                                "INSERT INTO document_keywords (document_id, keyword) VALUES (?1, ?2)");
                            const QByteArray kwb = kw.toUtf8();
                            if (!ins || !bind_utf8(ins->get(), 1, primary_doc_id) ||
                                !bind_utf8(ins->get(), 2,
                                           std::string_view(kwb.constData(),
                                                            static_cast<std::size_t>(kwb.size()))) ||
                                sqlite3_step(ins->get()) != SQLITE_DONE) {
                                return std::unexpected(std::string("Failed to merge keywords: ") +
                                                       sqlite3_errmsg(db.get()));
                            }
                        }
                    }
                }
            }
        }
    }

    // 4. Preserve chunk / doc embeddings if primary lacks them
    if (table_exists(db.get(), "document_chunks")) {
        bool prim_has_chunks = false;
        if (auto st = prepare_stmt(
                db.get(), "SELECT 1 FROM document_chunks WHERE document_id = ?1 LIMIT 1")) {
            if (bind_utf8(st->get(), 1, primary_doc_id) &&
                sqlite3_step(st->get()) == SQLITE_ROW) {
                prim_has_chunks = true;
            }
        }
        if (!prim_has_chunks) {
            for (const std::string& sid : secondaries) {
                bool sec_has_chunks = false;
                if (auto st = prepare_stmt(
                        db.get(),
                        "SELECT 1 FROM document_chunks WHERE document_id = ?1 LIMIT 1")) {
                    if (bind_utf8(st->get(), 1, sid) && sqlite3_step(st->get()) == SQLITE_ROW) {
                        sec_has_chunks = true;
                    }
                }
                if (sec_has_chunks) {
                    auto mv = prepare_stmt(
                        db.get(),
                        "UPDATE document_chunks SET document_id = ?1 WHERE document_id = ?2");
                    if (!mv || !bind_utf8(mv->get(), 1, primary_doc_id) ||
                        !bind_utf8(mv->get(), 2, sid) ||
                        sqlite3_step(mv->get()) != SQLITE_DONE) {
                        return std::unexpected(std::string("Failed to move chunk embeddings: ") +
                                               sqlite3_errmsg(db.get()));
                    }
                    break;
                }
            }
        }
    }

    if (table_exists(db.get(), "document_embeddings")) {
        bool prim_has_emb = false;
        if (auto st = prepare_stmt(
                db.get(), "SELECT 1 FROM document_embeddings WHERE document_id = ?1 LIMIT 1")) {
            if (bind_utf8(st->get(), 1, primary_doc_id) &&
                sqlite3_step(st->get()) == SQLITE_ROW) {
                prim_has_emb = true;
            }
        }
        if (!prim_has_emb) {
            for (const std::string& sid : secondaries) {
                bool sec_has_emb = false;
                if (auto st = prepare_stmt(
                        db.get(),
                        "SELECT 1 FROM document_embeddings WHERE document_id = ?1 LIMIT 1")) {
                    if (bind_utf8(st->get(), 1, sid) && sqlite3_step(st->get()) == SQLITE_ROW) {
                        sec_has_emb = true;
                    }
                }
                if (sec_has_emb) {
                    auto mv = prepare_stmt(
                        db.get(),
                        "UPDATE document_embeddings SET document_id = ?1 WHERE document_id = ?2");
                    if (!mv || !bind_utf8(mv->get(), 1, primary_doc_id) ||
                        !bind_utf8(mv->get(), 2, sid) ||
                        sqlite3_step(mv->get()) != SQLITE_DONE) {
                        return std::unexpected(std::string("Failed to move document embedding: ") +
                                               sqlite3_errmsg(db.get()));
                    }
                    break;
                }
            }
        }
    }

    // 5. Rewire references_graph incoming citations and preserve outgoing refs if primary has none
    if (table_exists(db.get(), "references_graph")) {
        for (const std::string& sid : secondaries) {
            auto rewire = prepare_stmt(
                db.get(),
                "UPDATE references_graph SET resolved_document_id = ?1 "
                "WHERE resolved_document_id = ?2");
            if (!rewire || !bind_utf8(rewire->get(), 1, primary_doc_id) ||
                !bind_utf8(rewire->get(), 2, sid) ||
                sqlite3_step(rewire->get()) != SQLITE_DONE) {
                return std::unexpected(std::string("Failed to rewire references: ") +
                                       sqlite3_errmsg(db.get()));
            }

            int prim_out_count = 0;
            if (auto cnt = prepare_stmt(
                    db.get(),
                    "SELECT COUNT(*) FROM references_graph WHERE source_document_id = ?1")) {
                if (bind_utf8(cnt->get(), 1, primary_doc_id) &&
                    sqlite3_step(cnt->get()) == SQLITE_ROW) {
                    prim_out_count = sqlite3_column_int(cnt->get(), 0);
                }
            }
            if (prim_out_count == 0) {
                auto mv_out = prepare_stmt(
                    db.get(),
                    "UPDATE OR IGNORE references_graph SET source_document_id = ?1 "
                    "WHERE source_document_id = ?2");
                if (!mv_out || !bind_utf8(mv_out->get(), 1, primary_doc_id) ||
                    !bind_utf8(mv_out->get(), 2, sid) ||
                    sqlite3_step(mv_out->get()) != SQLITE_DONE) {
                    return std::unexpected(std::string("Failed to move outgoing references: ") +
                                           sqlite3_errmsg(db.get()));
                }
            }
        }

        auto no_self = prepare_stmt(
            db.get(),
            "UPDATE references_graph SET resolved_document_id = NULL "
            "WHERE source_document_id = ?1 AND resolved_document_id = ?1");
        if (!no_self || !bind_utf8(no_self->get(), 1, primary_doc_id) ||
            sqlite3_step(no_self->get()) != SQLITE_DONE) {
            return std::unexpected(std::string("Failed to clear self-references: ") +
                                   sqlite3_errmsg(db.get()));
        }
    }

    // 6. Delete secondary document rows and FTS/projection leftovers
    const bool has_fts = table_exists(db.get(), "documents_fts");
    const bool has_bhtsne = table_exists(db.get(), "document_projections_bhtsne");
    for (const std::string& sid : secondaries) {
        if (has_fts) {
            if (auto del_fts = prepare_stmt(db.get(), "DELETE FROM documents_fts WHERE id = ?1")) {
                if (bind_utf8(del_fts->get(), 1, sid)) {
                    sqlite3_step(del_fts->get());
                }
            }
        }
        if (has_bhtsne) {
            if (auto del_bh = prepare_stmt(
                    db.get(), "DELETE FROM document_projections_bhtsne WHERE document_id = ?1")) {
                if (bind_utf8(del_bh->get(), 1, sid)) {
                    sqlite3_step(del_bh->get());
                }
            }
        }
        auto del_doc = prepare_stmt(db.get(), "DELETE FROM documents WHERE id = ?1");
        if (!del_doc || !bind_utf8(del_doc->get(), 1, sid) ||
            sqlite3_step(del_doc->get()) != SQLITE_DONE) {
            return std::unexpected(std::string("Failed to delete secondary document: ") +
                                   sqlite3_errmsg(db.get()));
        }
    }

    if (column_exists(db.get(), "documents", "updated_at")) {
        if (auto ts = prepare_stmt(
                db.get(), "UPDATE documents SET updated_at = CURRENT_TIMESTAMP WHERE id = ?1")) {
            if (bind_utf8(ts->get(), 1, primary_doc_id)) {
                sqlite3_step(ts->get());
            }
        }
    }

    // 7. Refresh documents_fts for primary
    if (has_fts) {
        if (auto del_fts = prepare_stmt(db.get(), "DELETE FROM documents_fts WHERE id = ?1")) {
            if (bind_utf8(del_fts->get(), 1, primary_doc_id)) {
                sqlite3_step(del_fts->get());
            }
        }

        const QString title = read_text_col(primary_doc_id, "title").value_or(QString());
        const QString abs = read_text_col(primary_doc_id, "abstract_text").value_or(QString());
        QString fulltext = read_text_col(primary_doc_id, "fulltext_content").value_or(QString());
        if (fulltext.isEmpty()) {
            fulltext = read_text_col(primary_doc_id, "pdftotext_content").value_or(QString());
        }
        const QString tags = read_text_col(primary_doc_id, "tags").value_or(QStringLiteral("[]"));

        QString display_authors;
        if (table_exists(db.get(), "document_authors")) {
            if (auto ast = prepare_stmt(
                    db.get(),
                    "SELECT COALESCE(GROUP_CONCAT(TRIM(first_name || ' ' || last_name), ', ' "
                    "ORDER BY position), '') FROM document_authors WHERE document_id = ?1")) {
                if (bind_utf8(ast->get(), 1, primary_doc_id) &&
                    sqlite3_step(ast->get()) == SQLITE_ROW) {
                    display_authors = column_qstring(ast->get(), 0);
                }
            }
        }

        if (auto ins_fts = prepare_stmt(
                db.get(),
                "INSERT INTO documents_fts (id, title, authors, abstract_text, fulltext_content, tags) "
                "VALUES (?1, ?2, ?3, ?4, ?5, ?6)")) {
            auto bind_q = [&](int idx, const QString& v) -> bool {
                const QByteArray u = v.toUtf8();
                return bind_utf8(ins_fts->get(), idx,
                                 std::string_view(u.constData(), static_cast<std::size_t>(u.size())));
            };
            if (bind_utf8(ins_fts->get(), 1, primary_doc_id) && bind_q(2, title) &&
                bind_q(3, display_authors) && bind_q(4, abs) && bind_q(5, fulltext) &&
                bind_q(6, tags)) {
                sqlite3_step(ins_fts->get());
            }
        }
    }

    if (sqlite3_exec(db.get(), "COMMIT", nullptr, nullptr, &exec_err) != SQLITE_OK) {
        const std::string msg = exec_err ? exec_err : sqlite3_errmsg(db.get());
        sqlite3_free(exec_err);
        return std::unexpected("Failed to commit transaction: " + msg);
    }
    committed = true;
    return {};
}

std::expected<int, std::string> Database::delete_documents(const std::filesystem::path& db_path,
                                                           const std::vector<std::string>& doc_ids) {
    std::vector<std::string> unique_ids;
    unique_ids.reserve(doc_ids.size());
    {
        std::unordered_set<std::string> seen;
        for (const std::string& id : doc_ids) {
            if (!id.empty() && seen.insert(id).second) {
                unique_ids.push_back(id);
            }
        }
    }
    if (unique_ids.empty()) {
        return 0;
    }

    std::error_code ec;
    if (!std::filesystem::exists(db_path, ec)) {
        return std::unexpected("Database not found: " + db_path.string());
    }

    sqlite3* raw = nullptr;
    const std::string path_str = db_path.string();
    const int rc = sqlite3_open_v2(path_str.c_str(), &raw, SQLITE_OPEN_READWRITE, nullptr);
    SqlitePtr db(raw);
    if (rc != SQLITE_OK) {
        const std::string err = db ? sqlite3_errmsg(db.get()) : sqlite3_errstr(rc);
        return std::unexpected("Failed to open SQLite database for write: " + err);
    }
    sqlite3_busy_timeout(db.get(), 5000);
    sqlite3_exec(db.get(), "PRAGMA foreign_keys = ON;", nullptr, nullptr, nullptr);

    char* exec_err = nullptr;
    if (sqlite3_exec(db.get(), "BEGIN IMMEDIATE", nullptr, nullptr, &exec_err) != SQLITE_OK) {
        const std::string msg = exec_err ? exec_err : sqlite3_errmsg(db.get());
        sqlite3_free(exec_err);
        return std::unexpected("Failed to begin transaction: " + msg);
    }

    bool committed = false;
    struct RollbackGuard {
        sqlite3* handle;
        bool& done;
        ~RollbackGuard() {
            if (!done && handle != nullptr) {
                sqlite3_exec(handle, "ROLLBACK", nullptr, nullptr, nullptr);
            }
        }
    } guard{db.get(), committed};

    const bool has_fts = table_exists(db.get(), "documents_fts");
    const bool has_refs = table_exists(db.get(), "references_graph");
    const bool has_dup_candidates = table_exists(db.get(), "duplicate_candidates");

    constexpr std::array<const char*, 8> kDocChildTables{{
        "document_authors",
        "document_keywords",
        "document_files",
        "document_projections",
        "document_projections_bhtsne",
        "document_embeddings",
        "document_chunks",
        "document_chunk_projections",
    }};
    std::vector<const char*> existing_child_tables;
    existing_child_tables.reserve(kDocChildTables.size());
    for (const char* tbl : kDocChildTables) {
        if (table_exists(db.get(), tbl)) {
            existing_child_tables.push_back(tbl);
        }
    }

    const auto exec_id_stmt = [&](const std::string& sql,
                                  const std::string& doc_id,
                                  const char* err_prefix) -> std::expected<void, std::string> {
        auto st = prepare_stmt(db.get(), sql);
        if (!st) {
            return std::unexpected(std::string(err_prefix) + st.error());
        }
        if (!bind_utf8(st->get(), 1, doc_id) || sqlite3_step(st->get()) != SQLITE_DONE) {
            return std::unexpected(std::string(err_prefix) + sqlite3_errmsg(db.get()));
        }
        return {};
    };

    int deleted_count = 0;
    for (const std::string& id : unique_ids) {
        if (has_fts) {
            if (auto r = exec_id_stmt("DELETE FROM documents_fts WHERE id = ?1", id,
                                      "Failed to delete from documents_fts: ");
                !r) {
                return std::unexpected(r.error());
            }
        }

        if (has_refs) {
            if (auto r = exec_id_stmt(
                    "UPDATE references_graph SET resolved_document_id = NULL "
                    "WHERE resolved_document_id = ?1",
                    id, "Failed to clear incoming references: ");
                !r) {
                return std::unexpected(r.error());
            }
            if (auto r = exec_id_stmt("DELETE FROM references_graph WHERE source_document_id = ?1",
                                      id, "Failed to delete outgoing references: ");
                !r) {
                return std::unexpected(r.error());
            }
        }

        for (const char* tbl : existing_child_tables) {
            const std::string sql = std::string("DELETE FROM ") + tbl + " WHERE document_id = ?1";
            if (auto r = exec_id_stmt(sql, id, "Failed to delete child rows: "); !r) {
                return std::unexpected(r.error());
            }
        }

        if (has_dup_candidates) {
            if (auto r = exec_id_stmt(
                    "DELETE FROM duplicate_candidates WHERE doc_id_a = ?1 OR doc_id_b = ?1", id,
                    "Failed to delete duplicate candidates: ");
                !r) {
                return std::unexpected(r.error());
            }
        }

        if (auto r = exec_id_stmt("DELETE FROM documents WHERE id = ?1", id,
                                  "Failed to delete document: ");
            !r) {
            return std::unexpected(r.error());
        }
        deleted_count += sqlite3_changes(db.get());
    }

    if (sqlite3_exec(db.get(), "COMMIT", nullptr, nullptr, &exec_err) != SQLITE_OK) {
        const std::string msg = exec_err ? exec_err : sqlite3_errmsg(db.get());
        sqlite3_free(exec_err);
        return std::unexpected("Failed to commit transaction: " + msg);
    }
    committed = true;
    return deleted_count;
}

std::expected<FamilyGraph, std::string> Database::load_citation_graph() const {
    auto papers = list_all();
    if (!papers) {
        return std::unexpected(papers.error());
    }

    std::unordered_map<std::string, QString> dois;
    if (caps_.has_doi_col) {
        auto stmt = prepare_stmt(db_.get(), "SELECT id, doi FROM documents WHERE doi != ''");
        if (!stmt) {
            return std::unexpected(stmt.error());
        }
        while (sqlite3_step(stmt->get()) == SQLITE_ROW) {
            dois.emplace(column_qstring(stmt->get(), 0).toUtf8().toStdString(),
                         column_qstring(stmt->get(), 1));
        }
    }

    std::vector<std::pair<QString, QString>> citations;
    std::unordered_map<std::string, int> cited_by_counts;
    if (caps_.has_references_graph) {
        auto stmt = prepare_stmt(db_.get(),
                                 "SELECT DISTINCT resolved_document_id, source_document_id "
                                 "FROM references_graph WHERE resolved_document_id != ''");
        if (!stmt) {
            return std::unexpected(stmt.error());
        }
        while (sqlite3_step(stmt->get()) == SQLITE_ROW) {
            citations.emplace_back(column_qstring(stmt->get(), 0), column_qstring(stmt->get(), 1));
            ++cited_by_counts[citations.back().first.toUtf8().toStdString()];
        }
    }

    FamilyGraph graph;
    for (Paper& p : *papers) {
        const std::string key = p.id.toUtf8().toStdString();
        FamilyPaper paper;
        paper.id = std::move(p.id);
        paper.title = std::move(p.title);
        paper.authors = std::move(p.authors);
        paper.year = p.year;
        if (const auto it = dois.find(key); it != dois.end()) {
            paper.doi = it->second;
        }
        if (const auto it = cited_by_counts.find(key); it != cited_by_counts.end()) {
            paper.cited_by_count = it->second;
        }
        graph.add_paper(std::move(paper));
    }
    for (auto& [earlier, later] : citations) {
        FamilyLink link;
        link.earlier = std::move(earlier);
        link.later = std::move(later);
        graph.add_link(std::move(link));
    }
    return graph;
}

std::expected<void, std::string> Database::load_outside_references(FamilyGraph& graph) const {
    if (!caps_.has_references_graph || !caps_.has_ref_full_cols) {
        return {};
    }
    // `mouse references` fills these in: --hydrate-abstracts by DOI, --resolve-dois by title.
    std::string looked_up = "0";
    for (const char* column : {"global_citations", "abstract_text", "abstract_checked_at"}) {
        if (column_exists(db_.get(), "references_graph", column)) {
            looked_up += std::string(" OR ") + column + " IS NOT NULL";
        }
    }
    const std::string sql =
        std::string("SELECT id, source_document_id, "
                    "COALESCE(NULLIF(TRIM(title), ''), NULLIF(TRIM(raw_citation), ''), doi, ''), "
                    "year, COALESCE(doi, ''), COALESCE(authors_json, ''), ") +
        (column_exists(db_.get(), "references_graph", "global_citations")
             ? "COALESCE(global_citations, 0), "
             : "0, ") +
        "(" + looked_up + ") " +
        // Rows with a DOI first, so rows of the same paper without one can join them by title.
        "FROM references_graph WHERE COALESCE(resolved_document_id, '') = '' "
        "ORDER BY COALESCE(TRIM(doi), '') = '', COALESCE(TRIM(title), '') = '', rowid";
    auto stmt = prepare_stmt(db_.get(), sql);
    if (!stmt) {
        return std::unexpected(stmt.error());
    }
    sqlite3_stmt* raw = stmt->get();
    while (sqlite3_step(raw) == SQLITE_ROW) {
        FamilyPaper paper;
        paper.reference_row = column_qstring(raw, 0);
        paper.title = column_qstring(raw, 2);
        if (paper.title.isEmpty()) {
            continue;
        }
        if (sqlite3_column_type(raw, 3) != SQLITE_NULL) {
            paper.year = sqlite3_column_int(raw, 3);
        }
        paper.doi = normalize_doi(column_qstring(raw, 4));
        paper.authors = parse_ref_authors_json(column_qstring(raw, 5));
        paper.cited_by_count = sqlite3_column_int(raw, 6);
        paper.looked_up = sqlite3_column_int(raw, 7) != 0;

        FamilyLink link;
        link.later = column_qstring(raw, 1);
        link.earlier = graph.add_outside_paper(std::move(paper));
        graph.add_link(std::move(link));
    }
    return {};
}

QString Database::reference_abstract(std::string_view row_id) const {
    if (!caps_.has_references_graph ||
        !column_exists(db_.get(), "references_graph", "abstract_text")) {
        return {};
    }
    auto stmt = prepare_stmt(db_.get(), "SELECT abstract_text FROM references_graph WHERE id = ?1");
    if (!stmt || !bind_utf8(stmt->get(), 1, row_id) || sqlite3_step(stmt->get()) != SQLITE_ROW) {
        return {};
    }
    return column_qstring(stmt->get(), 0).trimmed();
}

QString Database::document_abstract(std::string_view doc_id) const {
    if (!caps_.has_abstract_text_col && !column_exists(db_.get(), "documents", "abstract_text")) {
        return {};
    }
    auto stmt = prepare_stmt(db_.get(), "SELECT abstract_text FROM documents WHERE id = ?1");
    if (!stmt || !bind_utf8(stmt->get(), 1, doc_id) || sqlite3_step(stmt->get()) != SQLITE_ROW) {
        return {};
    }
    return column_qstring(stmt->get(), 0).trimmed();
}

std::expected<std::vector<TopicMapInputDoc>, std::string> Database::load_topic_map_inputs() const {
    auto all_res = list_all();
    if (!all_res) {
        return std::unexpected(all_res.error());
    }

    std::vector<TopicMapInputDoc> docs;
    docs.reserve(all_res->size());
    std::unordered_map<std::string, std::size_t> id_to_idx;
    id_to_idx.reserve(all_res->size());

    for (Paper& p : *all_res) {
        const std::string id_utf8 = p.id.toUtf8().toStdString();
        id_to_idx.emplace(id_utf8, docs.size());
        TopicMapInputDoc item;
        item.id = std::move(p.id);
        item.title = std::move(p.title);
        item.authors_display = std::move(p.authors);
        item.year = p.year;
        item.venue = std::move(p.venue);
        item.file_path = std::move(p.file_path);
        docs.push_back(std::move(item));
    }

    if (docs.empty()) {
        return docs;
    }

    if (caps_.has_abstract_text_col) {
        if (auto stmt = prepare_stmt(
                db_.get(),
                "SELECT id, abstract_text FROM documents "
                "WHERE abstract_text IS NOT NULL AND abstract_text != ''")) {
            sqlite3_stmt* raw = stmt->get();
            while (sqlite3_step(raw) == SQLITE_ROW) {
                const unsigned char* id_ptr = sqlite3_column_text(raw, 0);
                const int id_bytes = sqlite3_column_bytes(raw, 0);
                if (id_ptr == nullptr || id_bytes <= 0) {
                    continue;
                }
                const std::string key(reinterpret_cast<const char*>(id_ptr),
                                      static_cast<std::size_t>(id_bytes));
                if (const auto it = id_to_idx.find(key); it != id_to_idx.end()) {
                    docs[it->second].abstract_text = column_qstring(raw, 1);
                }
            }
        }
    }

    if (caps_.has_document_keywords) {
        if (auto stmt =
                prepare_stmt(db_.get(), "SELECT document_id, keyword FROM document_keywords")) {
            sqlite3_stmt* raw = stmt->get();
            while (sqlite3_step(raw) == SQLITE_ROW) {
                const unsigned char* id_ptr = sqlite3_column_text(raw, 0);
                const int id_bytes = sqlite3_column_bytes(raw, 0);
                if (id_ptr == nullptr || id_bytes <= 0) {
                    continue;
                }
                const std::string key(reinterpret_cast<const char*>(id_ptr),
                                      static_cast<std::size_t>(id_bytes));
                if (const auto it = id_to_idx.find(key); it != id_to_idx.end()) {
                    const QString kw = column_qstring(raw, 1).trimmed();
                    if (!kw.isEmpty()) {
                        docs[it->second].keywords.push_back(kw);
                    }
                }
            }
        }
    }

    if (caps_.has_document_projections) {
        if (auto stmt =
                prepare_stmt(db_.get(), "SELECT document_id, x, y FROM document_projections")) {
            sqlite3_stmt* raw = stmt->get();
            while (sqlite3_step(raw) == SQLITE_ROW) {
                const unsigned char* id_ptr = sqlite3_column_text(raw, 0);
                const int id_bytes = sqlite3_column_bytes(raw, 0);
                if (id_ptr == nullptr || id_bytes <= 0) {
                    continue;
                }
                const std::string key(reinterpret_cast<const char*>(id_ptr),
                                      static_cast<std::size_t>(id_bytes));
                if (const auto it = id_to_idx.find(key); it != id_to_idx.end()) {
                    const double px = sqlite3_column_double(raw, 1);
                    const double py = sqlite3_column_double(raw, 2);
                    if (std::isfinite(px) && std::isfinite(py)) {
                        docs[it->second].x = px;
                        docs[it->second].y = py;
                        docs[it->second].has_projection = true;
                    }
                }
            }
        }
    }

    auto decode_and_append = [](TopicMapInputDoc& target,
                                const void* blob,
                                int bytes,
                                std::size_t dims) {
        const int expected_bytes = static_cast<int>(dims * sizeof(float));
        if (blob == nullptr || bytes != expected_bytes || dims == 0) {
            return;
        }
        std::vector<float> vec(dims);
        std::memcpy(vec.data(), blob, static_cast<std::size_t>(bytes));
        double sum_sq = 0.0;
        for (float v : vec) {
            const double dv = static_cast<double>(v);
            sum_sq += dv * dv;
        }
        const double norm = std::sqrt(sum_sq);
        if (norm > 1e-9) {
            const float inv = static_cast<float>(1.0 / norm);
            for (float& v : vec) {
                v *= inv;
            }
            target.chunk_embeddings.push_back(std::move(vec));
        }
    };

    bool loaded_chunks = false;
    if (caps_.has_document_chunks) {
        std::string dominant_model;
        std::size_t chunk_dims = 0;
        if (auto dom_stmt = prepare_stmt(
                db_.get(),
                "SELECT model, length(embedding), COUNT(*) AS cnt "
                "FROM document_chunks "
                "WHERE embedding IS NOT NULL AND length(embedding) >= 4 "
                "AND (length(embedding) % 4) = 0 "
                "GROUP BY model, length(embedding) "
                "ORDER BY cnt DESC LIMIT 1")) {
            sqlite3_stmt* raw = dom_stmt->get();
            if (sqlite3_step(raw) == SQLITE_ROW) {
                const unsigned char* mptr = sqlite3_column_text(raw, 0);
                const int mbytes = sqlite3_column_bytes(raw, 0);
                const int ebytes = sqlite3_column_int(raw, 1);
                if (mptr != nullptr && mbytes > 0 && ebytes >= 4 && (ebytes % 4) == 0) {
                    dominant_model.assign(reinterpret_cast<const char*>(mptr),
                                          static_cast<std::size_t>(mbytes));
                    chunk_dims = static_cast<std::size_t>(ebytes) / sizeof(float);
                }
            }
        }

        if (chunk_dims > 0 && !dominant_model.empty()) {
            if (auto chk_stmt = prepare_stmt(
                    db_.get(),
                    "SELECT document_id, embedding FROM document_chunks "
                    "WHERE model = ?1 ORDER BY document_id, chunk_idx")) {
                if (bind_utf8(chk_stmt->get(), 1, dominant_model)) {
                    sqlite3_stmt* raw = chk_stmt->get();
                    while (sqlite3_step(raw) == SQLITE_ROW) {
                        const unsigned char* id_ptr = sqlite3_column_text(raw, 0);
                        const int id_bytes = sqlite3_column_bytes(raw, 0);
                        if (id_ptr == nullptr || id_bytes <= 0) {
                            continue;
                        }
                        const std::string key(reinterpret_cast<const char*>(id_ptr),
                                              static_cast<std::size_t>(id_bytes));
                        if (const auto it = id_to_idx.find(key); it != id_to_idx.end()) {
                            const void* blob = sqlite3_column_blob(raw, 1);
                            const int blob_bytes = sqlite3_column_bytes(raw, 1);
                            decode_and_append(docs[it->second], blob, blob_bytes, chunk_dims);
                            loaded_chunks = true;
                        }
                    }
                }
            }
        }
    }

    if (!loaded_chunks && caps_.has_document_embeddings) {
        std::size_t doc_dims = 0;
        if (auto dom_stmt = prepare_stmt(
                db_.get(),
                "SELECT length(embedding), COUNT(*) AS cnt "
                "FROM document_embeddings "
                "WHERE embedding IS NOT NULL AND length(embedding) >= 4 "
                "AND (length(embedding) % 4) = 0 "
                "GROUP BY length(embedding) "
                "ORDER BY cnt DESC LIMIT 1")) {
            sqlite3_stmt* raw = dom_stmt->get();
            if (sqlite3_step(raw) == SQLITE_ROW) {
                const int ebytes = sqlite3_column_int(raw, 0);
                if (ebytes >= 4 && (ebytes % 4) == 0) {
                    doc_dims = static_cast<std::size_t>(ebytes) / sizeof(float);
                }
            }
        }

        if (doc_dims > 0) {
            if (auto emb_stmt = prepare_stmt(
                    db_.get(), "SELECT document_id, embedding FROM document_embeddings")) {
                sqlite3_stmt* raw = emb_stmt->get();
                while (sqlite3_step(raw) == SQLITE_ROW) {
                    const unsigned char* id_ptr = sqlite3_column_text(raw, 0);
                    const int id_bytes = sqlite3_column_bytes(raw, 0);
                    if (id_ptr == nullptr || id_bytes <= 0) {
                        continue;
                    }
                    const std::string key(reinterpret_cast<const char*>(id_ptr),
                                          static_cast<std::size_t>(id_bytes));
                    if (const auto it = id_to_idx.find(key); it != id_to_idx.end()) {
                        const void* blob = sqlite3_column_blob(raw, 1);
                        const int blob_bytes = sqlite3_column_bytes(raw, 1);
                        decode_and_append(docs[it->second], blob, blob_bytes, doc_dims);
                    }
                }
            }
        }
    }

    return docs;
}

std::expected<void, std::string> Database::update_document_file_path(
    const std::filesystem::path& db_path,
    const std::string& doc_id,
    const std::string& new_file_path,
    const std::string& old_file_path) {
    if (doc_id.empty() || new_file_path.empty()) {
        return std::unexpected("Document ID and file path must not be empty.");
    }
    std::error_code ec;
    if (!std::filesystem::exists(db_path, ec)) {
        return std::unexpected("Database not found: " + db_path.string());
    }

    const std::filesystem::path p(new_file_path);
    const std::string file_name = p.filename().string();
    std::uint64_t file_size = 0;
    if (std::filesystem::exists(p, ec)) {
        file_size = std::filesystem::file_size(p, ec);
        if (ec) {
            file_size = 0;
        }
    }

    sqlite3* raw = nullptr;
    const std::string path_str = db_path.string();
    const int rc = sqlite3_open_v2(path_str.c_str(), &raw, SQLITE_OPEN_READWRITE, nullptr);
    SqlitePtr db(raw);
    if (rc != SQLITE_OK) {
        const std::string err = db ? sqlite3_errmsg(db.get()) : sqlite3_errstr(rc);
        return std::unexpected("Failed to open SQLite database for write: " + err);
    }
    sqlite3_busy_timeout(db.get(), 5000);

    char* exec_err = nullptr;
    if (sqlite3_exec(db.get(), "BEGIN IMMEDIATE", nullptr, nullptr, &exec_err) != SQLITE_OK) {
        const std::string msg = exec_err ? exec_err : sqlite3_errmsg(db.get());
        sqlite3_free(exec_err);
        return std::unexpected("Failed to begin transaction: " + msg);
    }

    bool committed = false;
    struct RollbackGuard {
        sqlite3* handle;
        bool& done;
        ~RollbackGuard() {
            if (!done && handle != nullptr) {
                sqlite3_exec(handle, "ROLLBACK", nullptr, nullptr, nullptr);
            }
        }
    } guard{db.get(), committed};

    {
        auto stmt_res = prepare_stmt(
            db.get(),
            "UPDATE documents SET file_path = ?1, file_name = ?2, file_size_bytes = ?3 "
            "WHERE id = ?4");
        if (!stmt_res) {
            return std::unexpected(stmt_res.error());
        }
        sqlite3_stmt* stmt = stmt_res->get();
        sqlite3_bind_text(stmt, 1, new_file_path.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, file_name.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 3, static_cast<sqlite3_int64>(file_size));
        sqlite3_bind_text(stmt, 4, doc_id.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) != SQLITE_DONE) {
            return std::unexpected(sqlite3_errmsg(db.get()));
        }
    }

    if (table_exists(db.get(), "document_files")) {
        if (!old_file_path.empty()) {
            if (auto stmt_res = prepare_stmt(
                    db.get(),
                    "UPDATE document_files SET file_path = ?1, file_size_bytes = ?2 "
                    "WHERE document_id = ?3 AND file_path = ?4")) {
                sqlite3_stmt* stmt = stmt_res->get();
                sqlite3_bind_text(stmt, 1, new_file_path.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_int64(stmt, 2, static_cast<sqlite3_int64>(file_size));
                sqlite3_bind_text(stmt, 3, doc_id.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 4, old_file_path.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_step(stmt);
            }
        } else {
            if (auto stmt_res = prepare_stmt(
                    db.get(),
                    "INSERT OR REPLACE INTO document_files "
                    "(document_id, file_path, role, file_size_bytes) "
                    "VALUES (?1, ?2, 'canonical', ?3)")) {
                sqlite3_stmt* stmt = stmt_res->get();
                sqlite3_bind_text(stmt, 1, doc_id.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt, 2, new_file_path.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_int64(stmt, 3, static_cast<sqlite3_int64>(file_size));
                sqlite3_step(stmt);
            }
        }
    }

    if (sqlite3_exec(db.get(), "COMMIT", nullptr, nullptr, &exec_err) != SQLITE_OK) {
        const std::string msg = exec_err ? exec_err : sqlite3_errmsg(db.get());
        sqlite3_free(exec_err);
        return std::unexpected("Failed to commit transaction: " + msg);
    }
    committed = true;
    return {};
}

}  // namespace mouse
