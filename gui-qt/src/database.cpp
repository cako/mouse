#include "database.hpp"

#include <QString>
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

namespace mouse {

namespace {

constexpr std::size_t kMaxTokens = 16;

constexpr std::string_view kListAllSql = R"sql(
SELECT d.id,
       d.title,
       d.year,
       COALESCE(NULLIF(d.venue_short, ''), d.venue, ''),
       d.file_path,
       d.has_et_al,
       COALESCE((SELECT GROUP_CONCAT(COALESCE(NULLIF(TRIM(a.last_name), ''), TRIM(a.first_name)), ', ' ORDER BY a.position)
                 FROM document_authors a WHERE a.document_id = d.id), '')
FROM documents d
ORDER BY COALESCE(d.year, 0) DESC, d.title COLLATE NOCASE ASC
)sql";

constexpr std::string_view kSearchFtsBaseSql = R"sql(
SELECT d.id,
       d.title,
       d.year,
       COALESCE(NULLIF(d.venue_short, ''), d.venue, ''),
       d.file_path,
       d.has_et_al,
       COALESCE(NULLIF((SELECT GROUP_CONCAT(COALESCE(NULLIF(TRIM(a.last_name), ''), TRIM(a.first_name)), ', ' ORDER BY a.position)
                        FROM document_authors a WHERE a.document_id = d.id), ''),
                fts.authors, '')
FROM documents_fts fts
JOIN documents d ON fts.id = d.id
WHERE documents_fts MATCH ?
)sql";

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

constexpr std::string_view kGetPaperDetailsFullSql = R"sql(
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
                 FROM document_keywords k WHERE k.document_id = d.id), ''),
       (SELECT COUNT(DISTINCT r.resolved_document_id)
        FROM references_graph r
        JOIN documents t ON t.id = r.resolved_document_id
        WHERE r.source_document_id = d.id AND r.resolved_document_id != d.id),
       (SELECT COUNT(DISTINCT r.source_document_id)
        FROM references_graph r
        JOIN documents s ON s.id = r.source_document_id
        WHERE r.resolved_document_id = d.id AND r.source_document_id != d.id),
       EXISTS (SELECT 1 FROM document_embeddings e WHERE e.document_id = d.id)
FROM documents d
WHERE d.id = ?1
)sql";

constexpr std::string_view kFindReferencesSql = R"sql(
SELECT DISTINCT d.id,
                d.title,
                d.year,
                COALESCE(NULLIF(d.venue_short, ''), d.venue, ''),
                d.file_path,
                d.has_et_al,
                COALESCE((SELECT GROUP_CONCAT(COALESCE(NULLIF(TRIM(a.last_name), ''), TRIM(a.first_name)), ', ' ORDER BY a.position)
                          FROM document_authors a WHERE a.document_id = d.id), '')
FROM documents d
JOIN references_graph r ON r.resolved_document_id = d.id
WHERE r.source_document_id = ?1 AND d.id != ?1
ORDER BY COALESCE(d.year, 0) DESC, d.title COLLATE NOCASE ASC
)sql";

constexpr std::string_view kFindCitedBySql = R"sql(
SELECT DISTINCT d.id,
                d.title,
                d.year,
                COALESCE(NULLIF(d.venue_short, ''), d.venue, ''),
                d.file_path,
                d.has_et_al,
                COALESCE((SELECT GROUP_CONCAT(COALESCE(NULLIF(TRIM(a.last_name), ''), TRIM(a.first_name)), ', ' ORDER BY a.position)
                          FROM document_authors a WHERE a.document_id = d.id), '')
FROM documents d
JOIN references_graph r ON r.source_document_id = d.id
WHERE r.resolved_document_id = ?1 AND d.id != ?1
ORDER BY COALESCE(d.year, 0) DESC, d.title COLLATE NOCASE ASC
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
    constexpr std::array<LabelEntry, 4> kLabels{{
        {SearchField::Author, "Author"},
        {SearchField::Title, "Title"},
        {SearchField::Abstract, "Abstract"},
        {SearchField::Text, "Text"},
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
    if (const char* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
        return std::filesystem::path(home) / ".mouse" / "mouse.db";
    }
    return std::filesystem::path("./mouse.db");
}

std::expected<Database, std::string> Database::open_readonly(const std::filesystem::path& path) {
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

    return Database(std::move(db));
}

ParsedSearch Database::parse_search_input(std::string_view raw_input,
                                          SearchField default_fields) noexcept {
    const std::string_view trimmed = trim_leading_ascii_space(raw_input);

    struct PrefixMapping {
        std::string_view prefix;
        SearchField field;
    };
    constexpr std::array<PrefixMapping, 5> kPrefixes{{
        {"author:", SearchField::Author},
        {"title:", SearchField::Title},
        {"abstract:", SearchField::Abstract},
        {"abs:", SearchField::Abstract},
        {"text:", SearchField::Text},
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

    const QString h = QString::fromUtf8(haystack.data(), static_cast<int>(haystack.size())).toLower();
    const QString n = QString::fromUtf8(needle.data(), static_cast<int>(needle.size())).toLower();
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
    auto stmt_res = prepare_stmt(db_.get(), kListAllSql);
    if (!stmt_res) {
        return std::unexpected(stmt_res.error());
    }
    return collect_papers(db_.get(), stmt_res->get());
}

std::expected<std::vector<Paper>, std::string> Database::search(std::string_view query,
                                                                SearchField fields,
                                                                int limit) const {
    const ParsedSearch parsed = parse_search_input(query, fields);
    auto terms = parse_search_terms(parsed.query);
    if (terms.empty()) {
        return list_all();
    }
    if (terms.size() > kMaxTokens) {
        terms.resize(kMaxTokens);
    }

    if (has_field(parsed.fields, SearchField::Author)) {
        return search_with_author_join(terms, parsed.fields, limit);
    }
    return search_fts_only(terms, parsed.fields, limit);
}

std::expected<std::optional<PaperDetails>, std::string> Database::get_paper_details(
    std::string_view id) const {
    const bool has_relations =
        table_exists(db_.get(), "references_graph") &&
        table_exists(db_.get(), "document_embeddings");
    const std::string_view sql = has_relations ? kGetPaperDetailsFullSql : kGetPaperDetailsBasicSql;

    auto stmt_res = prepare_stmt(db_.get(), sql);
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
    details.full_authors = column_qstring(stmt, 15).trimmed();
    if (has_et_al && !details.full_authors.isEmpty() &&
        !details.full_authors.endsWith(QStringLiteral("et al."))) {
        details.full_authors.append(QStringLiteral(" et al."));
    }
    details.keywords = column_qstring(stmt, 16);

    if (has_relations) {
        details.in_library_references_count = sqlite3_column_int(stmt, 17);
        details.in_library_cited_by_count = sqlite3_column_int(stmt, 18);
        details.has_embedding = sqlite3_column_int(stmt, 19) != 0;
    }

    return std::optional<PaperDetails>{std::move(details)};
}

std::expected<std::vector<Paper>, std::string> Database::find_references_in_library(
    std::string_view doc_id) const {
    if (!table_exists(db_.get(), "references_graph")) {
        return std::vector<Paper>{};
    }
    auto stmt_res = prepare_stmt(db_.get(), kFindReferencesSql);
    if (!stmt_res) {
        return std::unexpected(stmt_res.error());
    }
    if (!bind_utf8(stmt_res->get(), 1, doc_id)) {
        return std::unexpected(std::string("SQLite bind error: ") + sqlite3_errmsg(db_.get()));
    }
    return collect_papers(db_.get(), stmt_res->get());
}

std::expected<std::vector<Paper>, std::string> Database::find_cited_by_in_library(
    std::string_view doc_id) const {
    if (!table_exists(db_.get(), "references_graph")) {
        return std::vector<Paper>{};
    }
    auto stmt_res = prepare_stmt(db_.get(), kFindCitedBySql);
    if (!stmt_res) {
        return std::unexpected(stmt_res.error());
    }
    if (!bind_utf8(stmt_res->get(), 1, doc_id)) {
        return std::unexpected(std::string("SQLite bind error: ") + sqlite3_errmsg(db_.get()));
    }
    return collect_papers(db_.get(), stmt_res->get());
}

std::expected<SimilarityResult, std::string> Database::find_similar(std::string_view doc_id) const {
    if (table_exists(db_.get(), "document_embeddings")) {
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

            const auto target_it = embeddings.find(std::string(doc_id));
            if (target_it != embeddings.end()) {
                const EmbVec& target = target_it->second;
                const std::size_t dims = target.values.size();

                auto all_res = list_all();
                if (!all_res) {
                    return std::unexpected(all_res.error());
                }

                std::vector<Paper> ranked;
                ranked.reserve(all_res->size());
                for (Paper& p : *all_res) {
                    const std::string pid = p.id.toUtf8().toStdString();
                    if (pid == doc_id) {
                        continue;
                    }
                    const auto it = embeddings.find(pid);
                    if (it != embeddings.end() && it->second.values.size() == dims) {
                        double dot = 0.0;
                        const auto& other = it->second;
                        for (std::size_t i = 0; i < dims; ++i) {
                            dot += static_cast<double>(target.values[i]) *
                                   static_cast<double>(other.values[i]);
                        }
                        p.similarity = dot / (target.norm * other.norm);
                    }
                    ranked.push_back(std::move(p));
                }

                std::ranges::stable_sort(ranked, [](const Paper& a, const Paper& b) {
                    if (a.similarity.has_value() != b.similarity.has_value()) {
                        return a.similarity.has_value();
                    }
                    if (a.similarity.has_value()) {
                        return *a.similarity > *b.similarity;
                    }
                    return false;
                });

                return SimilarityResult{std::move(ranked), true};
            }
        }
    }

    // Lexical FTS5 fallback when no embedding exists for `doc_id`.
    auto title_stmt = prepare_stmt(db_.get(), "SELECT title FROM documents WHERE id = ?1 LIMIT 1");
    if (!title_stmt) {
        return std::unexpected(title_stmt.error());
    }
    if (!bind_utf8(title_stmt->get(), 1, doc_id)) {
        return std::unexpected(std::string("SQLite bind error: ") + sqlite3_errmsg(db_.get()));
    }
    if (sqlite3_step(title_stmt->get()) != SQLITE_ROW) {
        return SimilarityResult{{}, false};
    }

    const QString title_q = column_qstring(title_stmt->get(), 0);
    const std::vector<std::string> keywords = extract_title_keywords(title_q.toUtf8().toStdString());
    if (keywords.empty()) {
        return SimilarityResult{{}, false};
    }

    std::string fts_or;
    for (const std::string& kw : keywords) {
        if (!fts_or.empty()) {
            fts_or.append(" OR ");
        }
        fts_or.append("title : \"");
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
                fts.authors, '')
FROM documents_fts fts
JOIN documents d ON fts.id = d.id
WHERE documents_fts MATCH ?1 AND d.id != ?2
ORDER BY bm25(documents_fts)
LIMIT 500
)sql";

    auto lex_stmt = prepare_stmt(db_.get(), kLexicalSimilarSql);
    if (!lex_stmt) {
        return SimilarityResult{{}, false};
    }
    if (!bind_utf8(lex_stmt->get(), 1, fts_or) || !bind_utf8(lex_stmt->get(), 2, doc_id)) {
        return std::unexpected(std::string("SQLite bind error: ") + sqlite3_errmsg(db_.get()));
    }
    auto papers = collect_papers(db_.get(), lex_stmt->get());
    if (!papers) {
        return std::unexpected(papers.error());
    }
    return SimilarityResult{std::move(*papers), false};
}

std::expected<std::vector<Paper>, std::string> Database::search_fts_only(
    const std::vector<SearchTerm>& terms,
    SearchField fields,
    int limit) const {
    const std::string col_prefix = fts_column_prefix(fields);
    std::string combined_fts;
    for (const SearchTerm& term : terms) {
        if (!combined_fts.empty()) {
            combined_fts.push_back(' ');
        }
        combined_fts.append(format_fts_term(term, col_prefix));
    }

    const auto fts_cols = active_fts_columns(fields);
    const std::string exact_pred = build_fts_exact_predicate(fts_cols, "fts.");

    std::string sql(kSearchFtsBaseSql);
    for (const SearchTerm& term : terms) {
        if (term.exact) {
            sql.append(" AND ");
            sql.append(exact_pred);
        }
    }
    sql.append("\nORDER BY bm25(documents_fts)\nLIMIT ?");

    auto stmt_res = prepare_stmt(db_.get(), sql);
    if (!stmt_res) {
        return run_like_fallback(terms, fields, limit);
    }

    sqlite3_stmt* stmt = stmt_res->get();
    int param_idx = 1;
    if (!bind_utf8(stmt, param_idx++, combined_fts)) {
        return run_like_fallback(terms, fields, limit);
    }
    for (const SearchTerm& term : terms) {
        if (term.exact) {
            for (std::size_t c = 0; c < fts_cols.size(); ++c) {
                if (!bind_utf8(stmt, param_idx++, term.text)) {
                    return run_like_fallback(terms, fields, limit);
                }
            }
        }
    }
    if (sqlite3_bind_int(stmt, param_idx, limit) != SQLITE_OK) {
        return run_like_fallback(terms, fields, limit);
    }

    auto fts_results = collect_papers(db_.get(), stmt);
    if (!fts_results) {
        return run_like_fallback(terms, fields, limit);
    }
    return fts_results;
}

std::expected<std::vector<Paper>, std::string> Database::search_with_author_join(
    const std::vector<SearchTerm>& terms,
    SearchField fields,
    int limit) const {
    const std::string col_prefix = fts_column_prefix(fields);
    const auto fts_cols = active_fts_columns(fields);
    const std::string fts_exact_pred = build_fts_exact_predicate(fts_cols, "");

    std::string sql = R"sql(
SELECT d.id,
       d.title,
       d.year,
       COALESCE(NULLIF(d.venue_short, ''), d.venue, ''),
       d.file_path,
       d.has_et_al,
       COALESCE(NULLIF((SELECT GROUP_CONCAT(COALESCE(NULLIF(TRIM(a.last_name), ''), TRIM(a.first_name)), ', ' ORDER BY a.position)
                        FROM document_authors a WHERE a.document_id = d.id), ''),
                COALESCE((SELECT f.authors FROM documents_fts f WHERE f.id = d.id LIMIT 1), ''))
FROM documents d
WHERE )sql";

    for (std::size_t i = 0; i < terms.size(); ++i) {
        if (i > 0) {
            sql.append(" AND ");
        }
        if (terms[i].exact) {
            sql.append(
                "(EXISTS (SELECT 1 FROM document_authors a "
                "WHERE a.document_id = d.id "
                "AND mouse_exact_match(a.first_name || ' ' || a.last_name, ?)) "
                "OR d.id IN (SELECT id FROM documents_fts WHERE documents_fts MATCH ? AND ");
            sql.append(fts_exact_pred);
            sql.append("))");
        } else {
            sql.append(
                "(EXISTS (SELECT 1 FROM document_authors a "
                "WHERE a.document_id = d.id "
                "AND (a.first_name || ' ' || a.last_name) LIKE ? ESCAPE '\\') "
                "OR d.id IN (SELECT id FROM documents_fts WHERE documents_fts MATCH ?))");
        }
    }

    sql.append(
        "\nORDER BY COALESCE(d.year, 0) DESC, d.title COLLATE NOCASE ASC\n"
        "LIMIT ?");

    if (auto stmt_res = prepare_stmt(db_.get(), sql)) {
        sqlite3_stmt* stmt = stmt_res->get();
        int param_idx = 1;
        bool bind_ok = true;
        for (const SearchTerm& term : terms) {
            const std::string fts_tok = format_fts_term(term, col_prefix);
            if (term.exact) {
                bind_ok = bind_ok && bind_utf8(stmt, param_idx++, term.text) &&
                          bind_utf8(stmt, param_idx++, fts_tok);
                for (std::size_t c = 0; c < fts_cols.size(); ++c) {
                    bind_ok = bind_ok && bind_utf8(stmt, param_idx++, term.text);
                }
            } else {
                const std::string pattern = escape_like_pattern(term.text);
                bind_ok = bind_ok && bind_utf8(stmt, param_idx++, pattern) &&
                          bind_utf8(stmt, param_idx++, fts_tok);
            }
            if (!bind_ok) {
                break;
            }
        }
        if (bind_ok && sqlite3_bind_int(stmt, param_idx, limit) == SQLITE_OK) {
            if (auto res = collect_papers(db_.get(), stmt)) {
                return res;
            }
        }
    }

    return run_like_fallback(terms, fields, limit);
}

std::expected<std::vector<Paper>, std::string> Database::run_like_fallback(
    const std::vector<SearchTerm>& terms,
    SearchField fields,
    int limit) const {
    const SearchField effective = any(fields) ? fields : SearchField::DefaultFields;

    std::string sql =
        "SELECT d.id, d.title, d.year, "
        "COALESCE(NULLIF(d.venue_short, ''), d.venue, ''), "
        "d.file_path, d.has_et_al, "
        "COALESCE((SELECT GROUP_CONCAT(COALESCE(NULLIF(TRIM(a.last_name), ''), TRIM(a.first_name)), ', ' ORDER BY a.position) "
        "          FROM document_authors a WHERE a.document_id = d.id), '') "
        "FROM documents d WHERE ";

    std::vector<std::string> bind_values;
    for (std::size_t i = 0; i < terms.size(); ++i) {
        if (i > 0) {
            sql.append(" AND ");
        }
        const SearchTerm& term = terms[i];
        const std::string arg = term.exact ? term.text : escape_like_pattern(term.text);

        std::vector<std::string_view> clauses;
        if (has_field(effective, SearchField::Author)) {
            if (term.exact) {
                clauses.push_back(
                    "EXISTS (SELECT 1 FROM document_authors a WHERE a.document_id = d.id "
                    "AND mouse_exact_match(a.first_name || ' ' || a.last_name, ?))");
            } else {
                clauses.push_back(
                    "EXISTS (SELECT 1 FROM document_authors a WHERE a.document_id = d.id "
                    "AND (a.first_name || ' ' || a.last_name) LIKE ? ESCAPE '\\')");
            }
            bind_values.push_back(arg);
        }
        if (has_field(effective, SearchField::Title)) {
            clauses.push_back(term.exact ? "mouse_exact_match(d.title, ?)"
                                         : "d.title LIKE ? ESCAPE '\\'");
            bind_values.push_back(arg);
        }
        if (has_field(effective, SearchField::Abstract)) {
            clauses.push_back(term.exact ? "mouse_exact_match(d.abstract_text, ?)"
                                         : "d.abstract_text LIKE ? ESCAPE '\\'");
            bind_values.push_back(arg);
        }
        if (has_field(effective, SearchField::Text)) {
            clauses.push_back(
                term.exact ? "(mouse_exact_match(d.fulltext_content, ?) OR mouse_exact_match(d.pdftotext_content, ?))"
                           : "(d.fulltext_content LIKE ? ESCAPE '\\' OR d.pdftotext_content LIKE ? ESCAPE '\\')");
            bind_values.push_back(arg);
            bind_values.push_back(arg);
        }

        sql.push_back('(');
        for (std::size_t c = 0; c < clauses.size(); ++c) {
            if (c > 0) {
                sql.append(" OR ");
            }
            sql.append(clauses[c]);
        }
        sql.push_back(')');
    }

    sql.append(" ORDER BY COALESCE(d.year, 0) DESC, d.title COLLATE NOCASE ASC LIMIT ?");

    auto stmt_res = prepare_stmt(db_.get(), sql);
    if (!stmt_res) {
        return std::unexpected(stmt_res.error());
    }

    sqlite3_stmt* stmt = stmt_res->get();
    int param_idx = 1;
    for (const std::string& val : bind_values) {
        if (!bind_utf8(stmt, param_idx++, val)) {
            return std::unexpected(std::string("SQLite bind error: ") + sqlite3_errmsg(db_.get()));
        }
    }
    if (sqlite3_bind_int(stmt, param_idx, limit) != SQLITE_OK) {
        return std::unexpected(std::string("SQLite bind error: ") + sqlite3_errmsg(db_.get()));
    }

    return collect_papers(db_.get(), stmt);
}

}  // namespace mouse
