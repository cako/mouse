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

void test_normalize_and_validate_arxiv_id() {
    assert(mouse::normalize_arxiv_id(QStringLiteral("  arXiv:2301.00001v2.  ")) ==
           QStringLiteral("2301.00001v2"));
    assert(mouse::normalize_arxiv_id(QStringLiteral("https://arxiv.org/abs/1706.03762")) ==
           QStringLiteral("1706.03762"));
    assert(mouse::normalize_arxiv_id(QStringLiteral("http://arxiv.org/abs/hep-th/9901001v1.")) ==
           QStringLiteral("hep-th/9901001v1"));
    assert(mouse::normalize_arxiv_id(QStringLiteral("https://arxiv.org/pdf/2402.12345.pdf")) ==
           QStringLiteral("2402.12345"));
    assert(mouse::normalize_arxiv_id(QStringLiteral("http://arxiv.org/pdf/math.GT/0309136.pdf.")) ==
           QStringLiteral("math.GT/0309136"));

    assert(mouse::is_valid_arxiv_id(QStringLiteral("2301.00001")));
    assert(mouse::is_valid_arxiv_id(QStringLiteral("2301.00001v2")));
    assert(mouse::is_valid_arxiv_id(QStringLiteral("0704.0001")));
    assert(mouse::is_valid_arxiv_id(QStringLiteral("hep-th/9901001")));
    assert(mouse::is_valid_arxiv_id(QStringLiteral("math.GT/0309136v1")));
    assert(mouse::is_valid_arxiv_id(QStringLiteral("astro-ph/0601001")));

    assert(!mouse::is_valid_arxiv_id(QStringLiteral("")));
    assert(!mouse::is_valid_arxiv_id(QStringLiteral("10.1190/1234")));
    assert(!mouse::is_valid_arxiv_id(QStringLiteral("2301.001")));
    assert(!mouse::is_valid_arxiv_id(QStringLiteral("2301.00001v")));
    assert(!mouse::is_valid_arxiv_id(QStringLiteral("math.gt/0309136")));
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
                    "unstructured": "<i>Unstructured</i> &lt;ref&gt; &quot;text&quot; &#39;A&#39; &amp; B (1979)"
                },
                {
                    "unstructured": "Doe, J., Vol. 2044, pp. 10-20"
                }
            ]
        }
    })json";

    const auto parsed = mouse::parse_crossref_work_json(payload);
    assert(parsed.has_value());
    assert(parsed->source_name == QStringLiteral("CrossRef"));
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
    assert(parsed->references.size() == 3);
    assert(parsed->references[0].doi == QStringLiteral("10.1000/earth1985"));
    assert(parsed->references[0].year == 1985);
    assert(parsed->references[1].raw_citation ==
           QStringLiteral("Unstructured <ref> \"text\" 'A' & B (1979)"));
    assert(parsed->references[1].year == 1979);
    assert(!parsed->references[2].year.has_value());

    const auto invalid = mouse::parse_crossref_work_json("not json");
    assert(!invalid.has_value());
}

void test_parse_openalex_work_json() {
    const QByteArray payload = R"json({
        "doi": "https://doi.org/10.1038/s41586-021-03819-2",
        "ids": {
            "doi": "https://doi.org/10.1038/s41586-021-03819-2",
            "arxiv": "https://arxiv.org/abs/2106.00001"
        },
        "title": null,
        "display_name": "Highly accurate protein structure prediction",
        "publication_year": 2021,
        "publication_date": "2021-07-15",
        "type": "article",
        "authorships": [
            {"author": {"display_name": "John Jumper"}},
            {"author": {"display_name": "Demis Hassabis"}}
        ],
        "primary_location": {
            "source": {
                "display_name": "Nature",
                "host_organization_name": "Springer Nature"
            }
        },
        "biblio": {
            "volume": "596",
            "first_page": "583",
            "last_page": "589"
        },
        "abstract_inverted_index": {
            "Proteins": [0],
            "are": [1],
            "essential": [2, 4],
            "and": [3]
        }
    })json";

    const auto parsed = mouse::parse_openalex_work_json(payload);
    assert(parsed.has_value());
    assert(parsed->source_name == QStringLiteral("OpenAlex"));
    assert(parsed->doi == QStringLiteral("10.1038/s41586-021-03819-2"));
    assert(parsed->arxiv_id == QStringLiteral("2106.00001"));
    assert(parsed->title == QStringLiteral("Highly accurate protein structure prediction"));
    assert(parsed->year == 2021);
    assert(parsed->publication_date == QStringLiteral("2021-07-15"));
    assert(parsed->document_type == QStringLiteral("journal_article"));
    assert(parsed->authors.size() == 2);
    assert(parsed->authors[0].first_name == QStringLiteral("John"));
    assert(parsed->authors[0].last_name == QStringLiteral("Jumper"));
    assert(parsed->authors[1].display_name() == QStringLiteral("Demis Hassabis"));
    assert(parsed->venue == QStringLiteral("Nature"));
    assert(parsed->publisher == QStringLiteral("Springer Nature"));
    assert(parsed->volume == QStringLiteral("596"));
    assert(parsed->pages == QStringLiteral("583-589"));
    assert(parsed->abstract_text == QStringLiteral("Proteins are essential and essential"));

    assert(!mouse::parse_openalex_work_json(R"({"error": "Not found"})").has_value());
    assert(!mouse::parse_openalex_work_json(R"({"doi": "10.1000/1"})").has_value());
}

void test_parse_datacite_work_json() {
    const QByteArray payload = R"json({
        "data": {
            "id": "10.5281/zenodo.123456",
            "attributes": {
                "doi": "10.5281/ZENODO.123456",
                "titles": [{"title": "Open Seismic Dataset"}],
                "creators": [
                    {"givenName": "Ada", "familyName": "Lovelace"},
                    {"name": "Babbage, Charles"}
                ],
                "publisher": "Zenodo",
                "publicationYear": 2023,
                "container": {
                    "title": "Zenodo Archive",
                    "volume": "12",
                    "firstPage": "1",
                    "lastPage": "10"
                },
                "descriptions": [
                    {"descriptionType": "Methods", "description": "Ignore methods"},
                    {"descriptionType": "Abstract", "description": "<p>Benchmark &amp; traces.</p>"}
                ],
                "types": {
                    "resourceTypeGeneral": "Dataset"
                }
            }
        }
    })json";

    const auto parsed = mouse::parse_datacite_work_json(payload);
    assert(parsed.has_value());
    assert(parsed->source_name == QStringLiteral("DataCite"));
    assert(parsed->doi == QStringLiteral("10.5281/ZENODO.123456"));
    assert(parsed->title == QStringLiteral("Open Seismic Dataset"));
    assert(parsed->authors.size() == 2);
    assert(parsed->authors[0].display_name() == QStringLiteral("Ada Lovelace"));
    assert(parsed->authors[1].first_name == QStringLiteral("Charles"));
    assert(parsed->authors[1].last_name == QStringLiteral("Babbage"));
    assert(parsed->publisher == QStringLiteral("Zenodo"));
    assert(parsed->year == 2023);
    assert(parsed->publication_date == QStringLiteral("2023"));
    assert(parsed->venue == QStringLiteral("Zenodo Archive"));
    assert(parsed->volume == QStringLiteral("12"));
    assert(parsed->pages == QStringLiteral("1-10"));
    assert(parsed->abstract_text == QStringLiteral("Benchmark & traces."));
    assert(parsed->document_type == QStringLiteral("dataset"));

    assert(!mouse::parse_datacite_work_json(R"({"errors": [{"title": "Not found"}]})").has_value());
}

void test_parse_semanticscholar_work_json() {
    const QByteArray payload = R"json({
        "title": "Deep Residual Learning for Image Recognition",
        "authors": [
            {"name": "Kaiming He"},
            {"name": "Xiangyu Zhang"}
        ],
        "year": 2016,
        "venue": "",
        "publicationVenue": {"name": "IEEE Conference on Computer Vision and Pattern Recognition"},
        "journal": {"volume": "1", "pages": "770-778"},
        "externalIds": {
            "DOI": "10.1109/CVPR.2016.90",
            "ArXiv": "1512.03385"
        },
        "abstract": "Deeper neural networks are more difficult to train.",
        "publicationTypes": ["Review", "Conference"],
        "references": [
            {
                "title": "ImageNet Classification with Deep Convolutional Neural Networks",
                "authors": [{"name": "Alex Krizhevsky"}, {"name": "Ilya Sutskever"}],
                "year": 2012,
                "venue": "NeurIPS",
                "externalIds": {"DOI": "10.1145/3065386"}
            },
            {
                "title": "Neural Tangents: Fast and Easy Infinite Neural Networks in Python",
                "authors": [{"name": "Roman Novak"}],
                "year": 2020,
                "venue": "ICLR",
                "externalIds": {"ArXiv": "arXiv:1912.02803"}
            }
        ]
    })json";

    const auto parsed = mouse::parse_semanticscholar_work_json(payload);
    assert(parsed.has_value());
    assert(parsed->source_name == QStringLiteral("Semantic Scholar"));
    assert(parsed->title == QStringLiteral("Deep Residual Learning for Image Recognition"));
    assert(parsed->authors.size() == 2);
    assert(parsed->authors[0].display_name() == QStringLiteral("Kaiming He"));
    assert(parsed->year == 2016);
    assert(parsed->venue ==
           QStringLiteral("IEEE Conference on Computer Vision and Pattern Recognition"));
    assert(parsed->volume == QStringLiteral("1"));
    assert(parsed->pages == QStringLiteral("770-778"));
    assert(parsed->doi == QStringLiteral("10.1109/CVPR.2016.90"));
    assert(parsed->arxiv_id == QStringLiteral("1512.03385"));
    assert(parsed->abstract_text ==
           QStringLiteral("Deeper neural networks are more difficult to train."));
    assert(parsed->document_type == QStringLiteral("conference_proceedings"));
    assert(parsed->references.size() == 2);
    assert(parsed->references[0].title ==
           QStringLiteral("ImageNet Classification with Deep Convolutional Neural Networks"));
    assert(parsed->references[0].authors_display ==
           QStringLiteral("Alex Krizhevsky, Ilya Sutskever"));
    assert(parsed->references[0].doi == QStringLiteral("10.1145/3065386"));
    assert(parsed->references[1].arxiv_id == QStringLiteral("1912.02803"));

    const QByteArray refs_only_payload = R"json({
        "paperId": "abc123",
        "references": [
            {
                "title": "Neural Tangent Kernel",
                "authors": [{"name": "Arthur Jacot"}],
                "year": 2018,
                "venue": "NeurIPS",
                "externalIds": {"ArXiv": "1806.07572"}
            }
        ]
    })json";
    const auto refs_only = mouse::parse_semanticscholar_references_json(refs_only_payload);
    assert(refs_only.has_value());
    assert(refs_only->size() == 1);
    assert((*refs_only)[0].title == QStringLiteral("Neural Tangent Kernel"));
    assert((*refs_only)[0].arxiv_id == QStringLiteral("1806.07572"));
    assert(!mouse::parse_semanticscholar_references_json(R"({"error": "Paper not found"})")
                .has_value());

    assert(!mouse::parse_semanticscholar_work_json(R"({"error": "Paper not found"})").has_value());
}

void test_parse_csl_json() {
    const QByteArray payload = R"json({
        "DOI": "10.1000/csl-test",
        "type": "article-journal",
        "title": "On Wave Equations",
        "container-title": "Journal of Computational Physics",
        "container-title-short": "J. Comput. Phys.",
        "publisher": "Elsevier",
        "volume": 412,
        "page": "109-125",
        "issued": {"date-parts": [[2020, 6]]},
        "abstract": "<jats:p>Wave propagation study.</jats:p>",
        "author": [
            {"given": "Maria", "family": "Curie"},
            {"literal": "Maxwell, James Clerk"}
        ]
    })json";

    const auto parsed = mouse::parse_csl_json(payload);
    assert(parsed.has_value());
    assert(parsed->source_name == QStringLiteral("doi.org (CSL-JSON)"));
    assert(parsed->doi == QStringLiteral("10.1000/csl-test"));
    assert(parsed->document_type == QStringLiteral("journal_article"));
    assert(parsed->title == QStringLiteral("On Wave Equations"));
    assert(parsed->venue == QStringLiteral("Journal of Computational Physics"));
    assert(parsed->venue_short == QStringLiteral("J. Comput. Phys."));
    assert(parsed->publisher == QStringLiteral("Elsevier"));
    assert(parsed->volume == QStringLiteral("412"));
    assert(parsed->pages == QStringLiteral("109-125"));
    assert(parsed->year == 2020);
    assert(parsed->publication_date == QStringLiteral("2020-06"));
    assert(parsed->abstract_text == QStringLiteral("Wave propagation study."));
    assert(parsed->authors.size() == 2);
    assert(parsed->authors[0].display_name() == QStringLiteral("Maria Curie"));
    assert(parsed->authors[1].first_name == QStringLiteral("James Clerk"));
    assert(parsed->authors[1].last_name == QStringLiteral("Maxwell"));

    assert(!mouse::parse_csl_json(R"({})").has_value());
}

void test_parse_arxiv_atom_xml() {
    const QByteArray xml = R"xml(<?xml version="1.0" encoding="UTF-8"?>
<feed xmlns="http://www.w3.org/2005/Atom"
      xmlns:arxiv="http://arxiv.org/schemas/atom">
  <title>ArXiv Query: id_list=1706.03762</title>
  <id>http://arxiv.org/api/query</id>
  <updated>2023-08-02T00:00:00Z</updated>
  <entry>
    <id>http://arxiv.org/abs/1706.03762v7</id>
    <published>2017-06-12T17:57:34Z</published>
    <title>Attention Is
      All You Need</title>
    <summary>The dominant sequence   transduction models.</summary>
    <author><name>Ashish Vaswani</name></author>
    <author><name>Noam Shazeer</name></author>
    <arxiv:doi>10.48550/arXiv.1706.03762</arxiv:doi>
    <arxiv:journal_ref>NeurIPS 2017</arxiv:journal_ref>
    <arxiv:primary_category term="cs.CL"/>
    <category term="cs.CL"/>
    <category term="cs.LG"/>
  </entry>
</feed>)xml";

    const auto parsed = mouse::parse_arxiv_atom_xml(xml);
    assert(parsed.has_value());
    assert(parsed->source_name == QStringLiteral("arXiv"));
    assert(parsed->arxiv_id == QStringLiteral("1706.03762v7"));
    assert(parsed->title == QStringLiteral("Attention Is All You Need"));
    assert(parsed->abstract_text == QStringLiteral("The dominant sequence transduction models."));
    assert(parsed->publication_date == QStringLiteral("2017-06-12"));
    assert(parsed->year == 2017);
    assert(parsed->authors.size() == 2);
    assert(parsed->authors[0].display_name() == QStringLiteral("Ashish Vaswani"));
    assert(parsed->doi == QStringLiteral("10.48550/arXiv.1706.03762"));
    assert(parsed->venue == QStringLiteral("NeurIPS 2017"));
    assert(parsed->publisher == QStringLiteral("arXiv"));
    assert(parsed->document_type == QStringLiteral("preprint"));
    assert(parsed->keywords.size() == 2);
    assert(parsed->keywords[0] == QStringLiteral("cs.CL"));
    assert(parsed->keywords[1] == QStringLiteral("cs.LG"));

    const QByteArray fallback_venue_xml = R"xml(<?xml version="1.0" encoding="UTF-8"?>
<feed xmlns="http://www.w3.org/2005/Atom" xmlns:arxiv="http://arxiv.org/schemas/atom">
  <entry>
    <id>http://arxiv.org/abs/2301.00001v1</id>
    <published>2023-01-01T00:00:00Z</published>
    <title>Fallback Venue Paper</title>
    <summary>Summary text.</summary>
    <author><name>Jane Doe</name></author>
    <arxiv:primary_category term="math.NA"/>
  </entry>
</feed>)xml";
    const auto fallback = mouse::parse_arxiv_atom_xml(fallback_venue_xml);
    assert(fallback.has_value());
    assert(fallback->venue == QStringLiteral("arXiv [math.NA]"));

    const QByteArray error_xml = R"xml(<?xml version="1.0" encoding="UTF-8"?>
<feed xmlns="http://www.w3.org/2005/Atom">
  <entry>
    <id>http://arxiv.org/api/errors#incorrect_id_format</id>
    <title>Error</title>
    <summary>incorrect id format for 12345</summary>
  </entry>
</feed>)xml";
    assert(!mouse::parse_arxiv_atom_xml(error_xml).has_value());
    assert(!mouse::parse_arxiv_atom_xml("<feed></feed>").has_value());
}

void test_parse_openalex_works_batch_json() {
    const QByteArray payload = R"json({
        "results": [
            {
                "doi": "https://doi.org/10.1000/one",
                "title": "First Paper",
                "publication_year": 2022,
                "authorships": [
                    {"author": {"display_name": "Alice A"}},
                    {"author": {"display_name": "Bob B"}},
                    {"author": {"display_name": "Carol C"}},
                    {"author": {"display_name": "Dave D"}}
                ],
                "primary_location": {"source": {"display_name": "Geophysics"}},
                "abstract_inverted_index": {"We": [0], "study": [1], "waves.": [2]}
            },
            {
                "ids": {"doi": "10.1000/two"},
                "display_name": "Second Paper",
                "publication_year": 2019,
                "authorships": [
                    {"author": {"display_name": "Eve E"}}
                ],
                "primary_location": {"source": {"display_name": "Nature"}}
            }
        ]
    })json";

    const auto results = mouse::parse_openalex_works_batch_json(payload);
    assert(results.size() == 2);
    assert(results[0].doi == QStringLiteral("10.1000/one"));
    assert(results[0].title == QStringLiteral("First Paper"));
    assert(results[0].authors_display == QStringLiteral("Alice A, Bob B, Carol C et al."));
    assert(results[0].year == 2022);
    assert(results[0].venue == QStringLiteral("Geophysics"));
    assert(results[0].abstract_text == QStringLiteral("We study waves."));

    assert(results[1].doi == QStringLiteral("10.1000/two"));
    assert(results[1].title == QStringLiteral("Second Paper"));
    assert(results[1].authors_display == QStringLiteral("Eve E"));
    assert(results[1].year == 2019);
    assert(results[1].venue == QStringLiteral("Nature"));

    assert(mouse::parse_openalex_works_batch_json("invalid").empty());
}

void test_normalize_and_validate_isbn() {
    assert(mouse::is_valid_isbn10(QStringLiteral("0387401229")));
    assert(mouse::is_valid_isbn10(QStringLiteral("038733646X")));
    assert(!mouse::is_valid_isbn10(QStringLiteral("0387401220")));

    assert(mouse::is_valid_isbn13(QStringLiteral("9780387336466")));
    assert(!mouse::is_valid_isbn13(QStringLiteral("9780387336460")));

    assert(mouse::isbn10_to_isbn13(QStringLiteral("0-387-33646-X")) ==
           QStringLiteral("9780387336466"));
    assert(mouse::normalize_isbn(QStringLiteral("ISBN-13: 978-0-387-33646-6")) ==
           QStringLiteral("9780387336466"));
    assert(mouse::normalize_isbn(QStringLiteral("ISBN-10: 0-387-40122-9")) ==
           QStringLiteral("9780387401225"));
    assert(mouse::normalize_isbn(QStringLiteral("ISBN: 000-0-000-00000-0")).isEmpty());
}

void test_parse_isbn_providers() {
    const QByteArray cr_payload = R"json({
        "message": {
            "items": [
                {
                    "type": "book-chapter",
                    "title": ["Chapter 1"],
                    "DOI": "10.1007/chap1"
                },
                {
                    "type": "monograph",
                    "title": ["Techniques of Constructive Analysis"],
                    "publisher": "Springer New York",
                    "DOI": "10.1007/978-0-387-33646-6",
                    "ISBN": ["9780387336466"],
                    "issued": {"date-parts": [[2007]]},
                    "author": [{"given": "Douglas S.", "family": "Bridges"}]
                }
            ]
        }
    })json";
    const auto cr = mouse::parse_crossref_isbn_search_json(cr_payload);
    assert(cr.has_value());
    assert(cr->source_name == QStringLiteral("CrossRef (ISBN)"));
    assert(cr->title == QStringLiteral("Techniques of Constructive Analysis"));
    assert(cr->isbn == QStringLiteral("9780387336466"));
    assert(cr->doi == QStringLiteral("10.1007/978-0-387-33646-6"));
    assert(cr->year == 2007);

    const QByteArray ol_payload = R"json({
        "ISBN:9780387336466": {
            "title": "Techniques of Constructive Analysis",
            "subtitle": "Universitext",
            "authors": [{"name": "Douglas S. Bridges"}],
            "publishers": [{"name": "Springer New York"}],
            "publish_date": "2007",
            "subjects": [{"name": "Constructive mathematics"}],
            "notes": "Introduction to constructive analysis."
        }
    })json";
    const auto ol = mouse::parse_open_library_json(ol_payload);
    assert(ol.has_value());
    assert(ol->source_name == QStringLiteral("Open Library"));
    assert(ol->title == QStringLiteral("Techniques of Constructive Analysis: Universitext"));
    assert(ol->isbn == QStringLiteral("9780387336466"));
    assert(ol->year == 2007);
    assert(ol->publisher == QStringLiteral("Springer New York"));
    assert(ol->authors.size() == 1);
    assert(ol->authors[0].last_name == QStringLiteral("Bridges"));

    const QByteArray gb_payload = R"json({
        "items": [{
            "volumeInfo": {
                "title": "Lie Groups, Lie Algebras, and Representations",
                "subtitle": "An Elementary Introduction",
                "authors": ["Brian C. Hall"],
                "publisher": "Springer-Verlag",
                "publishedDate": "2003-05-15",
                "description": "Graduate text on Lie theory.",
                "categories": ["Mathematics"],
                "industryIdentifiers": [
                    {"type": "ISBN_13", "identifier": "9780387401225"}
                ]
            }
        }]
    })json";
    const auto gb = mouse::parse_google_books_json(gb_payload);
    assert(gb.has_value());
    assert(gb->source_name == QStringLiteral("Google Books"));
    assert(gb->title == QStringLiteral("Lie Groups, Lie Algebras, and Representations: An Elementary Introduction"));
    assert(gb->isbn == QStringLiteral("9780387401225"));
    assert(gb->year == 2003);
    assert(gb->authors.size() == 1);
    assert(gb->authors[0].last_name == QStringLiteral("Hall"));
}

}  // namespace

int main() {
    test_normalize_and_validate_doi();
    test_normalize_and_validate_arxiv_id();
    test_parse_crossref_work_json();
    test_parse_openalex_work_json();
    test_parse_datacite_work_json();
    test_parse_semanticscholar_work_json();
    test_parse_csl_json();
    test_parse_arxiv_atom_xml();
    test_parse_openalex_works_batch_json();
    test_normalize_and_validate_isbn();
    test_parse_isbn_providers();
    std::cout << "All mouse_qt_crossref_tests passed.\n";
    return 0;
}
