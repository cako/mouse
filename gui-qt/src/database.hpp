#pragma once

#include "crossref.hpp"
#include "family_tree.hpp"
#include "paper.hpp"
#include "topic_map.hpp"

#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <sqlite3.h>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace mouse {

enum class SearchField : std::uint8_t {
    None          = 0,
    Author        = 1u << 0,
    Title         = 1u << 1,
    Abstract      = 1u << 2,
    Text          = 1u << 3,
    Keyword       = 1u << 4,
    DefaultFields = (1u << 0) | (1u << 1),
    All           = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | (1u << 4),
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
    int used_seed_count = 0;
    int scored_count = 0;
    int unembedded_count = 0;
};

struct AiChunkMatch {
    int chunk_idx = 0;
    double similarity = 0.0;
    QString chunk_text;
};

struct AiHybridQuery {
    std::vector<std::vector<float>> query_embeddings;
    std::vector<std::string> lexical_terms;
    std::string explicit_filter_query;
    std::string inferred_filter_query;
    bool unresolved_only = false;
};

struct AiHybridSearchResult {
    std::vector<Paper> papers;
    std::unordered_map<std::string, std::vector<AiChunkMatch>> top_chunks;
    int embedded_doc_count = 0;
    int lexical_hit_count = 0;
    bool relaxed_inferred_filters = false;
};

struct FacetValue {
    QString value;
    int count = 0;
};

struct SearchFacets {
    std::vector<FacetValue> authors;
    std::vector<FacetValue> venues;
    std::vector<FacetValue> keywords;
    std::vector<FacetValue> tags;
    std::vector<FacetValue> types;
    std::vector<FacetValue> publishers;
    std::optional<int> min_year;
    std::optional<int> max_year;
};

struct SqliteCloser {
    void operator()(sqlite3* db) const noexcept {
        if (db != nullptr) {
            sqlite3_close_v2(db);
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
    /// Probed schema capabilities for a Mouse SQLite database.
    struct SchemaCaps {
        bool has_enrichment_cols = false;
        bool has_references_graph = false;
        bool has_document_chunks = false;
        bool has_document_embeddings = false;
        bool has_document_projections = false;
        bool has_document_authors = false;
        bool has_document_keywords = false;
        bool has_documents_fts = false;
        bool has_abstract_text_col = false;
        bool has_journal_vol_pages = false;
        bool has_ref_full_cols = false;
        bool has_arxiv_id_col = false;
        bool has_isbn_col = false;
        bool has_created_at_col = false;
        bool has_updated_at_col = false;
        bool has_ref_ext_cols = false;
        bool has_tex_content_col = false;
        bool has_decompiled_content_col = false;
        bool has_pdftotext_content_col = false;
        bool has_document_type_col = false;
        bool has_publisher_col = false;
        bool has_doi_col = false;
    };

    Database(const Database&) = delete;
    Database& operator=(const Database&) = delete;
    Database(Database&&) noexcept = default;
    Database& operator=(Database&&) noexcept = default;
    ~Database() = default;

    /// Returns `$HOME/.mouse/mouse.db` (or `./mouse.db` if `HOME` is unset).
    [[nodiscard]] static std::filesystem::path default_db_path();

    /// Opens an existing SQLite database in read-only mode, probing schema and caching enrichment status.
    [[nodiscard]] static std::expected<Database, std::string> open_readonly(
        const std::filesystem::path& path);

    /// Opens a read-only connection using pre-probed `SchemaCaps` without scanning enrichment status.
    [[nodiscard]] static std::expected<Database, std::string> open_readonly_lightweight(
        const std::filesystem::path& path,
        const SchemaCaps& caps);

    /// Returns the cached schema capabilities probed on open.
    [[nodiscard]] const SchemaCaps& schema_caps() const noexcept { return caps_; }

    /// Attaches cached enrichment statuses to `papers` if the cache is populated.
    void attach_enrichment_status(std::vector<Paper>& papers) const;

    /// Returns the number of documents lacking any embedding vector.
    [[nodiscard]] int count_unembedded_documents() const;

    /// Parses optional inline prefixes (`author:`, `title:`, `abstract:`, `abs:`, `text:`).
    [[nodiscard]] static ParsedSearch parse_search_input(std::string_view raw_input,
                                                         SearchField default_fields) noexcept;

    /// Splits user input into quoted exact terms and unquoted prefix terms.
    [[nodiscard]] static std::vector<SearchTerm> parse_search_terms(std::string_view raw_input);

    /// Case-insensitive Unicode whole-word/phrase boundary match.
    [[nodiscard]] static bool exact_word_match(std::string_view haystack, std::string_view needle);

    /// Maps `processing_status` and JSON `tags` to `EnrichmentStatus`.
    [[nodiscard]] static EnrichmentStatus classify_enrichment_status(
        std::string_view processing_status,
        std::string_view tags_json) noexcept;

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
    /// File copies for `doc_id` from `document_files` (plus main file fallback if missing).
    [[nodiscard]] std::vector<PaperFile> get_paper_files(std::string_view doc_id) const;

    [[nodiscard]] std::expected<std::optional<PaperDetails>, std::string> get_paper_details(
        std::string_view id) const;

    /// Fetches all parsed references for `doc_id` (both in-library and external).
    [[nodiscard]] std::expected<std::vector<PaperReference>, std::string> get_paper_references(
        std::string_view doc_id) const;

    /// Finds distinct papers in the library cited by `doc_id`.
    [[nodiscard]] std::expected<std::vector<Paper>, std::string> find_references_in_library(
        std::string_view doc_id) const;

    /// Finds distinct papers in the library that cite `doc_id`.
    [[nodiscard]] std::expected<std::vector<Paper>, std::string> find_cited_by_in_library(
        std::string_view doc_id) const;

    /// Ranks library papers sharing outgoing references with `doc_id` (bibliographic coupling).
    [[nodiscard]] std::expected<std::vector<Paper>, std::string> find_bibliographic_coupling(
        std::string_view doc_id,
        int limit = 200) const;

    /// Ranks library papers frequently cited alongside `doc_id` (co-citation).
    [[nodiscard]] std::expected<std::vector<Paper>, std::string> find_co_cited(
        std::string_view doc_id,
        int limit = 200) const;

    /// Ranks other library papers by embedding cosine similarity (or FTS5 title fallback).
    [[nodiscard]] std::expected<SimilarityResult, std::string> find_similar(
        std::string_view doc_id) const;

    /// Ranks other library papers by cosine similarity to the centroid of `doc_ids`.
    [[nodiscard]] std::expected<SimilarityResult, std::string> find_similar_multi(
        const std::vector<std::string>& doc_ids) const;

    /// Loads document metadata, keywords, projections, and embeddings for the 2D Topic Map.
    [[nodiscard]] std::expected<std::vector<TopicMapInputDoc>, std::string>
    load_topic_map_inputs() const;

    /// Loads every paper and every citation between two library papers for the family tree.
    [[nodiscard]] std::expected<FamilyGraph, std::string> load_citation_graph() const;

    /// Adds the references that are not in the library to `graph`, without their abstracts.
    /// Together with `reference_abstract` this is all the family tree knows about how Mouse
    /// stores them.
    [[nodiscard]] std::expected<void, std::string> load_outside_references(FamilyGraph& graph) const;

    /// The abstract stored on one `references_graph` row; empty if there is none (yet).
    [[nodiscard]] QString reference_abstract(std::string_view row_id) const;

    /// The abstract stored on one `documents` row; empty if there is none.
    [[nodiscard]] QString document_abstract(std::string_view doc_id) const;

    /// Hybrid semantic chunk MaxSim + FTS5 BM25 + RRF search across `document_chunks` & `documents_fts`.
    [[nodiscard]] std::expected<AiHybridSearchResult, std::string> search_hybrid_ai(
        const AiHybridQuery& query,
        int limit = 100) const;

    /// Extracts a focused excerpt around matched technical terms inside a chunk, skipping headers.
    [[nodiscard]] static QString extract_focused_excerpt(const QString& chunk_text,
                                                         const std::vector<std::string>& terms,
                                                         int max_chars,
                                                         QString* out_anchor_term = nullptr);

    /// Converts top semantic chunks (and optional AI rationale) into clickable inspector snippets.
    [[nodiscard]] static std::vector<TextSnippet> build_ai_chunk_snippets(
        const std::vector<AiChunkMatch>& chunks,
        const std::vector<std::string>& highlight_terms,
        const QString& ai_reason = {});

    /// Extracts highlighted context snippets for `doc_id` across active Text/Abstract scopes.
    [[nodiscard]] std::vector<TextSnippet> get_search_snippets(
        std::string_view doc_id,
        std::string_view raw_query,
        SearchField fields,
        int max_snippets = 50) const;

    /// Queries top facet values (authors, venues, keywords, tags, types, publishers, year bounds).
    [[nodiscard]] SearchFacets get_search_facets() const;

    /// Atomically updates a document's DOI on a short-lived read-write connection.
    [[nodiscard]] static std::expected<void, std::string> update_document_doi(
        const std::filesystem::path& db_path,
        std::string_view doc_id,
        std::string_view normalized_doi);

    /// Atomically updates a document's arXiv ID on a short-lived read-write connection.
    [[nodiscard]] static std::expected<void, std::string> update_document_arxiv_id(
        const std::filesystem::path& db_path,
        std::string_view doc_id,
        std::string_view normalized_arxiv_id);

    /// Atomically updates a document's ISBN-13 on a short-lived read-write connection.
    [[nodiscard]] static std::expected<void, std::string> update_document_isbn(
        const std::filesystem::path& db_path,
        std::string_view doc_id,
        std::string_view normalized_isbn);

    /// Atomically updates missing metadata on `references_graph` rows matching normalized DOIs.
    [[nodiscard]] static std::expected<int, std::string> update_references_by_doi(
        const std::filesystem::path& db_path,
        const std::vector<ResolvedRefMetadata>& resolved);

    /// Atomically updates manually edited bibliographic metadata, authors, keywords, and FTS5 index.
    [[nodiscard]] static std::expected<void, std::string> update_document_metadata(
        const std::filesystem::path& db_path,
        std::string_view doc_id,
        const EditablePaperMetadata& meta);

    /// Atomically marks documents as resolved (`processing_status = 'Enriched'`) on a short-lived
    /// read-write connection. Returns the number of rows updated.
    [[nodiscard]] static std::expected<int, std::string> mark_documents_resolved(
        const std::filesystem::path& db_path,
        const std::vector<std::string>& doc_ids);

    /// Atomically applies fetched CrossRef metadata (and optional references/abstract) to `doc_id`.
    [[nodiscard]] static std::expected<void, std::string> apply_crossref_metadata(
        const std::filesystem::path& db_path,
        std::string_view doc_id,
        const CrossRefWork& work,
        bool replace_references,
        bool overwrite_abstract);

    /// Atomically merges `secondary_doc_ids` into `primary_doc_id` and sets `document_files` to `final_files`.
    [[nodiscard]] static std::expected<void, std::string> merge_documents(
        const std::filesystem::path& db_path,
        std::string_view primary_doc_id,
        const std::vector<std::string>& secondary_doc_ids,
        const std::vector<MergeFileSpec>& final_files);

    /// Atomically deletes documents by ID from SQLite, FTS5, and auxiliary tables, and clears
    /// incoming `references_graph.resolved_document_id` links. Never modifies files on disk.
    /// Returns the number of rows deleted from `documents`.
    [[nodiscard]] static std::expected<int, std::string> delete_documents(
        const std::filesystem::path& db_path,
        const std::vector<std::string>& doc_ids);

    /// Updates a document's primary `file_path`, `file_name`, and `file_size_bytes` in place
    /// (used for Attach PDF, Relocate File, and Rename from Metadata).
    [[nodiscard]] static std::expected<void, std::string> update_document_file_path(
        const std::filesystem::path& db_path,
        const std::string& doc_id,
        const std::string& new_file_path,
        const std::string& old_file_path = {});

private:
    explicit Database(
        SqlitePtr db,
        SchemaCaps caps,
        std::shared_ptr<const std::unordered_map<std::string, EnrichmentStatus>> enrichment_cache) noexcept
        : db_(std::move(db)),
          caps_(caps),
          enrichment_status_cache_(std::move(enrichment_cache)) {}

    SqlitePtr db_;
    SchemaCaps caps_;
    std::shared_ptr<const std::unordered_map<std::string, EnrichmentStatus>> enrichment_status_cache_;
};

}  // namespace mouse
