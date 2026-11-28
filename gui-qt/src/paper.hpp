#pragma once

#include <QString>
#include <cstdint>
#include <optional>

namespace mouse {

/// Minimal read-only paper metadata displayed in the table view.
struct Paper {
    QString id;
    QString title;
    QString authors;
    QString venue;
    QString file_path;
    std::optional<int> year;
};

/// Full bibliographic and file metadata displayed in the Details tab.
struct PaperDetails {
    QString id;
    QString title;
    QString document_type;
    QString full_authors;
    std::optional<int> year;
    QString publication_date;
    QString venue;
    QString venue_short;
    QString publisher;
    QString doi;
    QString arxiv_id;
    QString keywords;
    QString abstract_text;
    QString file_name;
    QString file_path;
    std::int64_t file_size_bytes = 0;
};

}  // namespace mouse
