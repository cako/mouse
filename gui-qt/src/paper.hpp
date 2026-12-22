#pragma once

#include <QString>
#include <cstdint>
#include <optional>
#include <vector>

namespace mouse {

/// Individual author name belonging to a paper.
struct AuthorName {
    QString first_name;
    QString last_name;

    [[nodiscard]] QString display_name() const {
        const QString f = first_name.trimmed();
        const QString l = last_name.trimmed();
        if (!f.isEmpty() && !l.isEmpty()) {
            return f + QLatin1Char(' ') + l;
        }
        return l.isEmpty() ? f : l;
    }
};

/// Pipeline resolution state derived from `processing_status` and `tags`.
enum class EnrichmentStatus : std::uint8_t {
    Enriched,
    Unresolved,
    Pending,
};

/// Minimal read-only paper metadata displayed in the table view.
struct Paper {
    QString id;
    QString title;
    QString authors;
    QString venue;
    QString file_path;
    QString created_at;
    std::optional<int> year;
    std::optional<double> similarity;
    std::optional<double> raw_similarity;
    std::optional<double> z_score;
    std::optional<int> shared_count;
    EnrichmentStatus enrichment_status = EnrichmentStatus::Enriched;
};

/// One PDF/file copy attached to a work (journal version, arXiv preprint, ...).
struct PaperFile {
    QString path;
    QString role;
};

/// File entry specification passed to `Database::merge_documents`.
struct MergeFileSpec {
    QString file_path;
    QString role;
};

/// Single bibliographic reference cited by a paper.
struct PaperReference {
    QString id;
    QString raw_citation;
    QString title;
    QString authors_display;
    std::optional<int> year;
    QString venue;
    QString doi;
    QString arxiv_id;
    QString resolved_document_id;
};

/// Context snippet extracted from abstract or fulltext for active search hits.
struct TextSnippet {
    QString field;
    QString html;
    QString search_term;
    QString context_plain;
    int occurrence_index = 0;
};

/// Full bibliographic and file metadata displayed in the Details tab.
struct PaperDetails {
    QString id;
    QString title;
    QString document_type;
    QString full_authors;
    std::vector<AuthorName> authors;
    bool has_et_al = false;
    std::optional<int> year;
    QString publication_date;
    QString venue;
    QString venue_short;
    QString journal;
    QString volume;
    QString pages;
    QString publisher;
    QString doi;
    QString arxiv_id;
    QString isbn;
    QString keywords;
    std::vector<QString> keyword_list;
    QString abstract_text;
    QString file_name;
    QString file_path;
    std::int64_t file_size_bytes = 0;
    int total_references_count = 0;
    int in_library_references_count = 0;
    int in_library_cited_by_count = 0;
    bool has_embedding = false;
    EnrichmentStatus enrichment_status = EnrichmentStatus::Enriched;
};

/// User-editable bibliographic metadata submitted from the Details inspector.
struct EditablePaperMetadata {
    QString title;
    QString document_type;
    std::vector<AuthorName> authors;
    bool has_et_al = false;
    std::optional<int> year;
    QString publication_date;
    QString venue;
    QString venue_short;
    QString publisher;
    QString doi;
    QString arxiv_id;
    QString isbn;
    std::vector<QString> keywords;
    QString abstract_text;
};

}  // namespace mouse
