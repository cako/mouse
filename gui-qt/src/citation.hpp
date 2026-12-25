#pragma once

#include "paper.hpp"

#include <QString>

namespace mouse {

enum class CitationFormat {
    BibTeX,
    Apa,
    Ieee,
};

/// Generates a clean lowercase ASCII BibTeX citation key (e.g. `smith2022migration`).
[[nodiscard]] QString make_bibtex_key(const PaperDetails& details);

/// Formats `details` into BibTeX, APA, or IEEE citation text.
[[nodiscard]] QString format_citation(const PaperDetails& details,
                                      CitationFormat format,
                                      const QString& doi_resolver = {});

}  // namespace mouse
