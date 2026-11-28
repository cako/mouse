#include "crossref.hpp"

#include <cassert>
#include <iostream>

namespace {

void test_normalize_and_validate_doi() {
    assert(mouse::normalize_doi("  https://doi.org/10.1190/geo2022-0001.  ") ==
           QStringLiteral("10.1190/geo2022-0001"));
    assert(mouse::normalize_doi("http://dx.doi.org/10.1000/182") ==
           QStringLiteral("10.1000/182"));
    assert(mouse::normalize_doi("DOI:10.1175/1520-0469(1982)039<2038:saoarc>2.0.co;2") ==
           QStringLiteral("10.1175/1520-0469(1982)039<2038:saoarc>2.0.co;2"));

    assert(mouse::is_valid_doi(QStringLiteral("10.1190/geo2022-0001")));
    assert(mouse::is_valid_doi(QStringLiteral("10.1175/1520-0469(1982)039<2038:saoarc>2.0.co;2")));
    assert(!mouse::is_valid_doi(QStringLiteral("")));
    assert(!mouse::is_valid_doi(QStringLiteral("11.1234/notadoi")));
    assert(!mouse::is_valid_doi(QStringLiteral("10.12/short")));
    assert(!mouse::is_valid_doi(QStringLiteral("10.1234/has space")));
}

void test_parse_crossref_work_json() {
    const QByteArray payload = R"json({
        "status": "ok",
        "message": {
            "DOI": "10.1190/1.1441345",
            "type": "journal-article",
            "title": ["Inversion of normal incidence seismograms"],
            "container-title": ["Geophysics"],
            "short-container-title": ["Geophys."],
            "publisher": "Society of Exploration Geophysicists",
            "volume": "47",
            "page": "757-770",
            "published-print": {"date-parts": [[1982, 5, 1]]},
            "abstract": "<jats:p>We study <jats:italic>1D</jats:italic> &amp; 2D inversion.</jats:p>",
            "author": [
                {"given": "Alain", "family": "Bamberger"},
                {"given": "Guy", "family": "Chavent"}
            ],
            "reference": [
                {
                    "DOI": "10.1000/earth1985",
                    "article-title": "Imaging the Earth Interior",
                    "author": "Claerbout",
                    "year": "1985",
                    "journal-title": "Blackwell"
                },
                {
                    "unstructured": "Unstructured ref text (1979)"
                }
            ]
        }
    })json";

    const auto parsed = mouse::parse_crossref_work_json(payload);
    assert(parsed.has_value());
    assert(parsed->doi == QStringLiteral("10.1190/1.1441345"));
    assert(parsed->title == QStringLiteral("Inversion of normal incidence seismograms"));
    assert(parsed->document_type == QStringLiteral("journal_article"));
    assert(parsed->venue == QStringLiteral("Geophysics"));
    assert(parsed->venue_short == QStringLiteral("Geophys."));
    assert(parsed->publisher == QStringLiteral("Society of Exploration Geophysicists"));
    assert(parsed->volume == QStringLiteral("47"));
    assert(parsed->pages == QStringLiteral("757-770"));
    assert(parsed->year == 1982);
    assert(parsed->publication_date == QStringLiteral("1982-05-01"));
    assert(parsed->abstract_text == QStringLiteral("We study 1D & 2D inversion."));
    assert(parsed->authors.size() == 2);
    assert(parsed->authors[0].display_name() == QStringLiteral("Alain Bamberger"));
    assert(parsed->authors[1].display_name() == QStringLiteral("Guy Chavent"));
    assert(parsed->references.size() == 2);
    assert(parsed->references[0].doi == QStringLiteral("10.1000/earth1985"));
    assert(parsed->references[0].year == 1985);
    assert(parsed->references[1].raw_citation == QStringLiteral("Unstructured ref text (1979)"));
    assert(parsed->references[1].year == 1979);

    const auto invalid = mouse::parse_crossref_work_json("not json");
    assert(!invalid.has_value());
}

}  // namespace

int main() {
    test_normalize_and_validate_doi();
    test_parse_crossref_work_json();
    std::cout << "All mouse_qt_crossref_tests passed.\n";
    return 0;
}
