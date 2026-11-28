#pragma once

#include "paper.hpp"

#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <sqlite3.h>
#include <string>
#include <string_view>
#include <vector>

namespace mouse {

enum class SearchField : std::uint8_t {
    None          = 0,
    Author        = 1u << 0,
    Title         = 1u << 1,
    Abstract      = 1u << 2,
    Text          = 1u << 3,
    DefaultFields = (1u << 0) | (1u << 1),
    All           = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 3),
};

[[nodiscard]] constexpr SearchField operator|(SearchField a, SearchField b) noexcept {
    return static_cast<SearchField>(static_cast<std::uint8_t>(a) | static_cast<std::uint8_t>(b));
}

[[nodiscard]] constexpr SearchField operator&(SearchField a, SearchField b) noexcept {
    return static_cast<SearchField>(static_cast<std::uint8_t>(a) & static_cast<std::uint8_t>(b));
}

[[nodiscard]] constexpr SearchField operator^(SearchField a, SearchField b) noexcept {
    return static_cast<SearchField>(static_cast<std::uint8_t>(a) ^ static_cast<std::uint8_t>(b));
}

constexpr SearchField& operator|=(SearchField& a, SearchField b) noexcept {
    a = a | b;
    return a;
}

constexpr SearchField& operator&=(SearchField& a, SearchField b) noexcept {
    a = a & b;
    return a;
}

[[nodiscard]] constexpr bool any(SearchField mask) noexcept {
    return static_cast<std::uint8_t>(mask) != 0;
}

[[nodiscard]] constexpr bool has_field(SearchField mask, SearchField flag) noexcept {
    return (static_cast<std::uint8_t>(mask) & static_cast<std::uint8_t>(flag)) != 0;
}

[[nodiscard]] std::string search_fields_label(SearchField fields);

struct ParsedSearch {
    SearchField fields = SearchField::DefaultFields;
    std::string_view query;
};

struct SearchTerm {
    std::string text;
    bool exact = false;
};

struct SimilarityResult {
    std::vector<Paper> papers;
    bool used_embeddings = false;
};

struct SqliteCloser {
    void operator()(sqlite3* db) const noexcept {
        if (db != nullptr) {
            sqlite3_close(db);
        }
    }
};

struct StmtFinalizer {
    void operator()(sqlite3_stmt* stmt) const noexcept {
        if (stmt != nullptr) {
            sqlite3_finalize(stmt);
        }
    }
};

using SqlitePtr = std::unique_ptr<sqlite3, SqliteCloser>;
using StmtPtr = std::unique_ptr<sqlite3_stmt, StmtFinalizer>;

/// Read-only SQLite + FTS5 accessor for `~/.mouse/mouse.db`.
class Database {
public:
    Database(const Database&) = delete;
    Database& operator=(const Database&) = delete;
    Database(Database&&) noexcept = default;
    Database& operator=(Database&&) noexcept = default;
    ~Database() = default;

    /// Returns `$HOME/.mouse/mouse.db` (or `./mouse.db` if `HOME` is unset).
    [[nodiscard]] static std::filesystem::path default_db_path();

    /// Opens an existing SQLite database in read-only mode.
    [[nodiscard]] static std::expected<Database, std::string> open_readonly(
        const std::filesystem::path& path);

    /// Parses optional inline prefixes (`author:`, `title:`, `abstract:`, `abs:`, `text:`).
    [[nodiscard]] static ParsedSearch parse_search_input(std::string_view raw_input,
                                                         SearchField default_fields) noexcept;

    /// Splits user input into quoted exact terms and unquoted prefix terms.
    [[nodiscard]] static std::vector<SearchTerm> parse_search_terms(std::string_view raw_input);

    /// Case-insensitive Unicode whole-word/phrase boundary match.
    [[nodiscard]] static bool exact_word_match(std::string_view haystack, std::string_view needle);

    /// Converts user input into an FTS5 query (exact `"tok"` vs prefix `"tok"*`), optionally scoped.
    [[nodiscard]] static std::string build_fts_query(std::string_view raw_input,
                                                     SearchField fields = SearchField::All);

    /// Lists all papers ordered by year descending, then title ascending.
    [[nodiscard]] std::expected<std::vector<Paper>, std::string> list_all() const;

    /// Searches papers via FTS5 BM25 / author lookup (or delegates to `list_all` if empty).
    [[nodiscard]] std::expected<std::vector<Paper>, std::string> search(
        std::string_view query,
        SearchField fields = SearchField::DefaultFields,
        int limit = 500) const;

    /// Fetches rich metadata for a single document by ID for the Details inspector.
    [[nodiscard]] std::expected<std::optional<PaperDetails>, std::string> get_paper_details(
        std::string_view id) const;

    /// Finds distinct papers in the library cited by `doc_id`.
    [[nodiscard]] std::expected<std::vector<Paper>, std::string> find_references_in_library(
        std::string_view doc_id) const;

    /// Finds distinct papers in the library that cite `doc_id`.
    [[nodiscard]] std::expected<std::vector<Paper>, std::string> find_cited_by_in_library(
        std::string_view doc_id) const;

    /// Ranks other library papers by embedding cosine similarity (or FTS5 title fallback).
    [[nodiscard]] std::expected<SimilarityResult, std::string> find_similar(
        std::string_view doc_id) const;

private:
    explicit Database(SqlitePtr db) noexcept : db_(std::move(db)) {}

    [[nodiscard]] std::expected<std::vector<Paper>, std::string> search_fts_only(
        const std::vector<SearchTerm>& terms,
        SearchField fields,
        int limit) const;

    [[nodiscard]] std::expected<std::vector<Paper>, std::string> search_with_author_join(
        const std::vector<SearchTerm>& terms,
        SearchField fields,
        int limit) const;

    [[nodiscard]] std::expected<std::vector<Paper>, std::string> run_like_fallback(
        const std::vector<SearchTerm>& terms,
        SearchField fields,
        int limit) const;

    SqlitePtr db_;
};

}  // namespace mouse
