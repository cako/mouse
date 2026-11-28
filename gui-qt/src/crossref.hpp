#pragma once

#include "paper.hpp"

#include <QByteArray>
#include <QString>
#include <expected>
#include <optional>
#include <vector>

namespace mouse {

/// Parsed metadata returned by CrossRef `/works/<doi>`.
struct CrossRefWork {
    QString doi;
    QString title;
    QString venue;
    QString venue_short;
    QString publisher;
    QString volume;
    QString pages;
    QString document_type;
    QString publication_date;
    QString abstract_text;
    std::optional<int> year;
    std::vector<AuthorName> authors;
    std::vector<PaperReference> references;
};

/// Trims whitespace, strips `doi:` / `doi.org/` prefixes and trailing periods.
[[nodiscard]] QString normalize_doi(const QString& raw);

/// Validates normalized DOI against `^10\.\d{4,9}/\S+$`.
[[nodiscard]] bool is_valid_doi(const QString& normalized_doi);

/// Parses a CrossRef `/works/<doi>` JSON response into `CrossRefWork`.
[[nodiscard]] std::expected<CrossRefWork, QString> parse_crossref_work_json(
    const QByteArray& json_bytes);

}  // namespace mouse
