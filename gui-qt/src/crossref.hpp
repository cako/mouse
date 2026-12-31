#pragma once

#include "paper.hpp"

#include <QByteArray>
#include <QString>
#include <expected>
#include <optional>
#include <vector>

namespace mouse {

/// Parsed metadata returned by CrossRef `/works/<doi>` and fallback sources.
struct CrossRefWork {
    QString doi;
    QString arxiv_id;
    QString isbn;
    QString title;
    QString venue;
    QString venue_short;
    QString publisher;
    QString volume;
    QString pages;
    QString document_type;
    QString publication_date;
    QString abstract_text;
    QString source_name;
    std::optional<int> year;
    std::vector<AuthorName> authors;
    std::vector<QString> keywords;
    std::vector<PaperReference> references;
};

/// Minimal resolved bibliographic metadata for a single cited reference DOI.
struct ResolvedRefMetadata {
    QString doi;
    QString title;
    QString authors_display;
    std::optional<int> year;
    QString venue;
    QString abstract_text;
};

/// Trims whitespace, strips `doi:` / `doi.org/` prefixes and trailing periods.
[[nodiscard]] QString normalize_doi(const QString& raw);

/// Validates normalized DOI against `^10\.\d{4,9}/\S+$`.
[[nodiscard]] bool is_valid_doi(const QString& normalized_doi);

/// Trims whitespace, strips `arXiv:` / `arxiv.org/abs|pdf/` prefixes and `.pdf` suffix.
[[nodiscard]] QString normalize_arxiv_id(const QString& raw);

/// Validates normalized arXiv identifier (new `YYMM.NNNNN[vN]` or legacy `cat/YYMMNNN[vN]`).
[[nodiscard]] bool is_valid_arxiv_id(const QString& normalized_arxiv_id);

/// Validates a clean 10-character ISBN-10 string (9 digits + digit or `'X'`/`'x'`).
[[nodiscard]] bool is_valid_isbn10(const QString& digits);

/// Validates a clean 13-digit ISBN-13 string (`978...` or `979...`).
[[nodiscard]] bool is_valid_isbn13(const QString& digits);

/// Converts a valid ISBN-10 into its canonical 13-digit ISBN-13 representation.
[[nodiscard]] QString isbn10_to_isbn13(const QString& isbn10);

/// Strips prefixes/hyphens/spaces and returns checksum-verified 13-digit ISBN-13, or empty if invalid.
[[nodiscard]] QString normalize_isbn(const QString& raw);

/// Validates normalized 13-digit ISBN-13.
[[nodiscard]] bool is_valid_isbn(const QString& normalized_isbn);

/// Parses a CrossRef `/works?filter=isbn:...` JSON response into `CrossRefWork`.
[[nodiscard]] std::expected<CrossRefWork, QString> parse_crossref_isbn_search_json(
    const QByteArray& json_bytes);

/// Parses an Open Library `/api/books?bibkeys=ISBN:...&jscmd=data` JSON response into `CrossRefWork`.
[[nodiscard]] std::expected<CrossRefWork, QString> parse_open_library_json(
    const QByteArray& json_bytes);

/// Parses a Google Books `/books/v1/volumes?q=isbn:...` JSON response into `CrossRefWork`.
[[nodiscard]] std::expected<CrossRefWork, QString> parse_google_books_json(
    const QByteArray& json_bytes);

/// Parses a CrossRef `/works/<doi>` JSON response into `CrossRefWork`.
[[nodiscard]] std::expected<CrossRefWork, QString> parse_crossref_work_json(
    const QByteArray& json_bytes);

/// Parses an OpenAlex `/works/...` JSON response into `CrossRefWork`.
[[nodiscard]] std::expected<CrossRefWork, QString> parse_openalex_work_json(
    const QByteArray& json_bytes);

/// Parses a DataCite `/dois/<doi>` JSON response into `CrossRefWork`.
[[nodiscard]] std::expected<CrossRefWork, QString> parse_datacite_work_json(
    const QByteArray& json_bytes);

/// Parses a Semantic Scholar Graph API JSON response into `CrossRefWork`.
[[nodiscard]] std::expected<CrossRefWork, QString> parse_semanticscholar_work_json(
    const QByteArray& json_bytes);

/// Parses a Semantic Scholar Graph API JSON response's `references` array.
[[nodiscard]] std::expected<std::vector<PaperReference>, QString>
parse_semanticscholar_references_json(const QByteArray& json_bytes);

/// Parses a `doi.org` CSL-JSON response into `CrossRefWork`.
[[nodiscard]] std::expected<CrossRefWork, QString> parse_csl_json(
    const QByteArray& json_bytes);

/// Parses an arXiv Atom API XML response into `CrossRefWork`.
[[nodiscard]] std::expected<CrossRefWork, QString> parse_arxiv_atom_xml(
    const QByteArray& xml_bytes);

/// Parses an OpenAlex batch `/works?filter=doi:...` JSON response into `ResolvedRefMetadata`.
[[nodiscard]] std::vector<ResolvedRefMetadata> parse_openalex_works_batch_json(
    const QByteArray& json_bytes);

}  // namespace mouse
