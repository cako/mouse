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
};

/// Trims whitespace, strips `doi:` / `doi.org/` prefixes and trailing periods.
[[nodiscard]] QString normalize_doi(const QString& raw);

/// Validates normalized DOI against `^10\.\d{4,9}/\S+$`.
[[nodiscard]] bool is_valid_doi(const QString& normalized_doi);

/// Trims whitespace, strips `arXiv:` / `arxiv.org/abs|pdf/` prefixes and `.pdf` suffix.
[[nodiscard]] QString normalize_arxiv_id(const QString& raw);

/// Validates normalized arXiv identifier (new `YYMM.NNNNN[vN]` or legacy `cat/YYMMNNN[vN]`).
[[nodiscard]] bool is_valid_arxiv_id(const QString& normalized_arxiv_id);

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
