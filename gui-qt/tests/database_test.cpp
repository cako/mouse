#ifdef NDEBUG
#undef NDEBUG
#endif

#include "database.hpp"

#include <array>
#include <cassert>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sqlite3.h>
#include <string>

namespace {

struct TempDir {
    std::filesystem::path path;

    TempDir() {
        const auto stamp =
            std::chrono::steady_clock::now().time_since_epoch().count();
        path = std::filesystem::temp_directory_path() /
               ("mouse_qt_test_" + std::to_string(stamp));
        std::filesystem::create_directories(path);
    }

    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

void exec_sql(sqlite3* db, const char* sql) {
    char* err = nullptr;
    const int rc = sqlite3_exec(db, sql, nullptr, nullptr, &err);
    if (rc != SQLITE_OK) {
        std::cerr << "SQLite setup error: " << (err ? err : "unknown") << "\n";
        sqlite3_free(err);
        assert(false);
    }
}

void insert_embedding(sqlite3* db, const char* doc_id, std::array<float, 4> vec) {
    sqlite3_stmt* stmt = nullptr;
    assert(sqlite3_prepare_v2(
               db, "INSERT INTO document_embeddings (document_id, embedding) VALUES (?1, ?2)", -1,
               &stmt, nullptr) == SQLITE_OK);
    mouse::StmtPtr guard(stmt);
    assert(sqlite3_bind_text(stmt, 1, doc_id, -1, SQLITE_TRANSIENT) == SQLITE_OK);
    assert(sqlite3_bind_blob(stmt, 2, vec.data(), static_cast<int>(sizeof(vec)),
                             SQLITE_TRANSIENT) == SQLITE_OK);
    assert(sqlite3_step(stmt) == SQLITE_DONE);
}

void test_search_fields_label() {
    assert(mouse::search_fields_label(mouse::SearchField::Author) == "Author");
    assert(mouse::search_fields_label(mouse::SearchField::DefaultFields) == "Author+Title");
    assert(mouse::search_fields_label(mouse::SearchField::Title | mouse::SearchField::Abstract) ==
           "Title+Abstract");
    assert(mouse::search_fields_label(mouse::SearchField::All) == "All");
}

void test_exact_word_match() {
    assert(mouse::Database::exact_word_match("Wei Chan, Alice Smith", "chan"));
    assert(!mouse::Database::exact_word_match("Wei Chang, Alice Smith", "chan"));
    assert(mouse::Database::exact_word_match("Full Waveform Inversion", "full waveform"));
    assert(!mouse::Database::exact_word_match("Full Waveforms", "full waveform"));
    assert(mouse::Database::exact_word_match("3-D seismic imaging", "3-D seismic"));
    assert(!mouse::Database::exact_word_match("13-D seismic imaging", "3-D seismic"));
    assert(mouse::Database::exact_word_match("Modern C++ Guide", "C++"));
    assert(!mouse::Database::exact_word_match("Modern AC++ Guide", "C++"));
}

void test_parse_search_terms() {
    {
        const auto t = mouse::Database::parse_search_terms("chan");
        assert(t.size() == 1 && t[0].text == "chan" && !t[0].exact);
    }
    {
        const auto t = mouse::Database::parse_search_terms("\"chan\"");
        assert(t.size() == 1 && t[0].text == "chan" && t[0].exact);
    }
    {
        const auto t = mouse::Database::parse_search_terms("\"full waveform\" seismic");
        assert(t.size() == 2);
        assert(t[0].text == "full waveform" && t[0].exact);
        assert(t[1].text == "seismic" && !t[1].exact);
    }
    {
        assert(mouse::Database::parse_search_terms("   \"\"   ").empty());
    }
    {
        const auto t = mouse::Database::parse_search_terms("\"chan");
        assert(t.size() == 1 && t[0].text == "chan" && t[0].exact);
    }
}

void test_build_fts_query() {
    assert(mouse::Database::build_fts_query("") == "");
    assert(mouse::Database::build_fts_query("   \t\n  ") == "");
    assert(mouse::Database::build_fts_query("chan") == "\"chan\"*");
    assert(mouse::Database::build_fts_query("\"chan\"") == "\"chan\"");
    assert(mouse::Database::build_fts_query("3-D migration") == "\"3-D\"* \"migration\"*");
    assert(mouse::Database::build_fts_query("say \"hello\"") == "\"say\"* \"hello\"");

    assert(mouse::Database::build_fts_query("\"chan\" seismic", mouse::SearchField::Title) ==
           "title : \"chan\" title : \"seismic\"*");
    assert(mouse::Database::build_fts_query("smith", mouse::SearchField::Author) ==
           "authors : \"smith\"*");
    assert(mouse::Database::build_fts_query("summary", mouse::SearchField::Abstract) ==
           "abstract_text : \"summary\"*");
    assert(mouse::Database::build_fts_query("appendix", mouse::SearchField::Text) ==
           "fulltext_content : \"appendix\"*");

    assert(mouse::Database::build_fts_query("wave", mouse::SearchField::DefaultFields) ==
           "{authors title} : \"wave\"*");
    assert(mouse::Database::build_fts_query(
               "wave", mouse::SearchField::Title | mouse::SearchField::Abstract) ==
           "{title abstract_text} : \"wave\"*");
    assert(mouse::Database::build_fts_query("wave", mouse::SearchField::All) == "\"wave\"*");
}

void test_parse_search_input() {
    {
        const auto parsed = mouse::Database::parse_search_input(
            "author:jane doe", mouse::SearchField::DefaultFields);
        assert(parsed.fields == mouse::SearchField::Author);
        assert(parsed.query == "jane doe");
    }
    {
        const auto parsed = mouse::Database::parse_search_input(
            "  TITLE:  seismic", mouse::SearchField::DefaultFields);
        assert(parsed.fields == mouse::SearchField::Title);
        assert(parsed.query == "seismic");
    }
    {
        const auto parsed = mouse::Database::parse_search_input(
            "abstract: inversion", mouse::SearchField::DefaultFields);
        assert(parsed.fields == mouse::SearchField::Abstract);
        assert(parsed.query == "inversion");
    }
    {
        const auto parsed =
            mouse::Database::parse_search_input("abs:adjoint", mouse::SearchField::Title);
        assert(parsed.fields == mouse::SearchField::Abstract);
        assert(parsed.query == "adjoint");
    }
    {
        const auto parsed = mouse::Database::parse_search_input(
            "text: derivation", mouse::SearchField::DefaultFields);
        assert(parsed.fields == mouse::SearchField::Text);
        assert(parsed.query == "derivation");
    }
    {
        const auto parsed =
            mouse::Database::parse_search_input("  foo:bar", mouse::SearchField::DefaultFields);
        assert(parsed.fields == mouse::SearchField::DefaultFields);
        assert(parsed.query == "foo:bar");
    }
}

void test_open_missing_db() {
    auto res = mouse::Database::open_readonly("/tmp/nonexistent_mouse_qt_test_12345.db");
    assert(!res.has_value());
}

void test_classify_enrichment_status() {
    using mouse::Database;
    using mouse::EnrichmentStatus;

    assert(Database::classify_enrichment_status("", "") == EnrichmentStatus::Enriched);
    assert(Database::classify_enrichment_status("Enriched", "[]") == EnrichmentStatus::Enriched);
    assert(Database::classify_enrichment_status(
               "Parsed", R"(["extracted:local","enriched_by:api"])") == EnrichmentStatus::Enriched);
    assert(Database::classify_enrichment_status(
               "Parsed", R"(["enriched_by:gemini","stage2:gemini"])") == EnrichmentStatus::Enriched);
    assert(Database::classify_enrichment_status(
               "Parsed", R"(["stage2:api"])") == EnrichmentStatus::Enriched);
    assert(Database::classify_enrichment_status(
               "Parsed", R"(["enrich:api_attempted","enrich:gemini_attempted"])") ==
           EnrichmentStatus::Unresolved);
    assert(Database::classify_enrichment_status(
               "Parsed", R"(["extracted:local","stage1:completed","enrich:gemini_attempted"])") ==
           EnrichmentStatus::Unresolved);
    assert(Database::classify_enrichment_status(
               "Parsed", R"(["extracted:local","stage1:completed"])") ==
           EnrichmentStatus::Pending);
}

void test_list_and_search_wal_db() {
    TempDir dir;
    const auto db_path = dir.path / "test_mouse.db";

    sqlite3* raw = nullptr;
    assert(sqlite3_open(db_path.c_str(), &raw) == SQLITE_OK);
    mouse::SqlitePtr db(raw);

    exec_sql(db.get(), R"sql(
        PRAGMA journal_mode = WAL;
        CREATE TABLE documents (
            id TEXT PRIMARY KEY,
            file_path TEXT NOT NULL,
            file_name TEXT NOT NULL,
            title TEXT NOT NULL,
            has_et_al INTEGER NOT NULL DEFAULT 0,
            publication_date TEXT,
            year INTEGER,
            venue TEXT,
            venue_short TEXT,
            journal TEXT,
            volume TEXT,
            pages TEXT,
            publisher TEXT,
            doi TEXT,
            arxiv_id TEXT,
            abstract_text TEXT,
            fulltext_content TEXT,
            pdftotext_content TEXT,
            file_size_bytes INTEGER NOT NULL DEFAULT 0,
            processing_status TEXT NOT NULL DEFAULT 'Enriched',
            tags TEXT,
            document_type TEXT NOT NULL DEFAULT 'document'
        );
        CREATE TABLE document_authors (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            document_id TEXT NOT NULL,
            position INTEGER NOT NULL,
            first_name TEXT NOT NULL,
            last_name TEXT NOT NULL
        );
        CREATE TABLE document_keywords (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            document_id TEXT NOT NULL,
            keyword TEXT NOT NULL
        );
        CREATE TABLE references_graph (
            id TEXT NOT NULL,
            source_document_id TEXT NOT NULL,
            raw_citation TEXT,
            title TEXT,
            authors_json TEXT,
            year INTEGER,
            venue TEXT,
            doi TEXT,
            arxiv_id TEXT,
            resolved_document_id TEXT,
            PRIMARY KEY (source_document_id, id)
        );
        CREATE TABLE document_embeddings (
            document_id TEXT PRIMARY KEY,
            embedding BLOB NOT NULL
        );
        CREATE VIRTUAL TABLE documents_fts USING fts5(
            id UNINDEXED,
            title,
            authors,
            abstract_text,
            fulltext_content,
            tags,
            tokenize = 'porter unicode61'
        );

        INSERT INTO documents (id, file_path, file_name, title, has_et_al, publication_date, year, venue, venue_short,
                               journal, volume, pages, publisher, doi, arxiv_id, abstract_text, fulltext_content, pdftotext_content,
                               file_size_bytes, processing_status, tags, document_type)
        VALUES
            ('doc1', '/tmp/a.pdf', 'a.pdf', 'AlphaTitleOnly Migration', 1, '2022-05-01', 2022, 'Geophysics', '',
             'Geophysics', '87', 'S1-S12', 'SEG', '10.1190/geo2022-0001', '2205.00001',
             'AbstractOnlyKeyword reflection study', 'FulltextOnlyKeyword <appendix> derivation in seismology', 'FulltextOnlyKeyword',
             2097152, 'Enriched', '["extracted:local","enriched_by:api"]', 'journal-article'),
            ('doc2', '/tmp/b.pdf', 'b.pdf', 'Beta Migrating Solver', 0, '2025-01-10', 2025, 'International Conference', 'ICML',
             NULL, NULL, NULL, NULL, NULL, NULL,
             'Optimization methods', 'Gradient descent steps', 'Gradient descent steps',
             102400, 'Parsed', '["enrich:api_attempted","enrich:gemini_attempted"]', 'proceedings-article'),
            ('doc3', '/tmp/c.pdf', 'c.pdf', 'Full Waveform Inversion', 0, NULL, 2024, 'IEEE', '',
             NULL, NULL, NULL, NULL, NULL, NULL,
             '', '', '', 0, 'Parsed', '["extracted:local","stage1:completed"]', 'document'),
            ('doc4', '/tmp/d.pdf', 'd.pdf', 'Full Waveforms Study', 0, NULL, NULL, NULL, NULL,
             NULL, NULL, NULL, NULL, NULL, NULL,
             NULL, NULL, NULL, 0, 'Enriched', '["enriched_by:gemini"]', 'document');

        INSERT INTO document_authors (document_id, position, first_name, last_name)
        VALUES
            ('doc1', 1, 'Wei', 'Chan'),
            ('doc1', 0, 'John', 'Smith'),
            ('doc2', 0, 'Wei', 'Chang'),
            ('doc3', 0, 'Ada', 'Lovelace');

        INSERT INTO document_keywords (document_id, keyword)
        VALUES
            ('doc1', 'seismic'),
            ('doc1', 'migration'),
            ('doc1', 'Seismic');

        INSERT INTO references_graph (id, source_document_id, raw_citation, title, authors_json, year, venue, doi, arxiv_id, resolved_document_id)
        VALUES
            ('doc1:r1', 'doc1', 'Chang (2025) Beta Migrating Solver', 'Beta Migrating Solver', '[{"first_name":"Wei","last_name":"Chang"}]', 2025, 'ICML', '', '', 'doc2'),
            ('doc1:r2', 'doc1', 'Chang (2025) Beta Migrating Solver dup', 'Beta Migrating Solver', '[{"first_name":"Wei","last_name":"Chang"}]', 2025, 'ICML', '', '', 'doc2'),
            ('doc1:r3', 'doc1', 'Claerbout (1985) Imaging the Earth Interior', 'Imaging the Earth Interior', '[{"first_name":"Jon","last_name":"Claerbout"}]', 1985, 'Blackwell', '10.1000/earth1985', '', NULL),
            ('doc1:r4', 'doc1', 'External resolved ref', 'External Paper Title', '[{"first_name":"E","last_name":"Xternal"}]', 2020, 'External', '', '2001.00001', 'external_only_id'),
            ('doc3:r1', 'doc3', 'Claerbout (1985)', 'Imaging the Earth Interior', '[]', 1985, 'Blackwell', '10.1000/earth1985', '', NULL),
            ('doc3:r2', 'doc3', 'Chang (2025)', 'Beta Migrating Solver', '[]', 2025, 'ICML', '', '', 'doc2'),
            ('doc3:r3', 'doc3', 'Smith et al (2022)', 'AlphaTitleOnly Migration', '[]', 2022, 'Geophysics', '', '', 'doc1'),
            ('doc4:r1', 'doc4', 'Claerbout (1985)', 'Imaging the Earth Interior', '[]', 1985, 'Blackwell', '10.1000/earth1985', '', NULL);

        INSERT INTO documents_fts (id, title, authors, abstract_text, fulltext_content, tags)
        VALUES
            ('doc1', 'AlphaTitleOnly Migration', 'Smith et al.', 'AbstractOnlyKeyword reflection study',
             'FulltextOnlyKeyword <appendix> derivation in seismology', ''),
            ('doc2', 'Beta Migrating Solver', 'Wei Chang', 'Optimization methods',
             'Gradient descent steps', ''),
            ('doc3', 'Full Waveform Inversion', 'Ada Lovelace', '', '', ''),
            ('doc4', 'Full Waveforms Study', '', '', '', '');
    )sql");

    insert_embedding(db.get(), "doc1", {1.0f, 0.0f, 0.0f, 0.0f});
    insert_embedding(db.get(), "doc2", {0.8f, 0.6f, 0.0f, 0.0f});
    insert_embedding(db.get(), "doc3", {0.2f, 0.98f, 0.0f, 0.0f});
    db.reset();

    auto opened = mouse::Database::open_readonly(db_path);
    assert(opened.has_value());

    const auto all = opened->list_all();
    assert(all.has_value());
    assert(all->size() == 4);

    // Ordered by year DESC (2025, 2024, 2022, NULL->0)
    assert((*all)[0].id == "doc2");
    assert((*all)[0].venue == "ICML");
    assert((*all)[0].authors == "Chang");

    assert((*all)[1].id == "doc3");
    assert((*all)[2].id == "doc1");
    assert((*all)[2].authors == "Smith, Chan et al.");
    assert((*all)[3].id == "doc4");
    assert(!(*all)[3].year.has_value());

    // Searching by first name + last name still matches even though display shows last names only
    const auto by_full_name = opened->search("John Smith", mouse::SearchField::Author);
    assert(by_full_name.has_value());
    assert(by_full_name->size() == 1);
    assert((*by_full_name)[0].id == "doc1");
    assert((*by_full_name)[0].authors == "Smith, Chan et al.");

    const auto by_exact_full_name = opened->search("\"Wei Chan\"", mouse::SearchField::Author);
    assert(by_exact_full_name.has_value());
    assert(by_exact_full_name->size() == 1);
    assert((*by_exact_full_name)[0].id == "doc1");

    // Unquoted `chan` finds BOTH Chan and Chang
    const auto chan_prefix = opened->search("chan");
    assert(chan_prefix.has_value());
    assert(chan_prefix->size() == 2);

    // Quoted `"chan"` finds ONLY Chan, NOT Chang (default Author | Title and Author-only)
    const auto chan_exact = opened->search("\"chan\"");
    assert(chan_exact.has_value());
    assert(chan_exact->size() == 1);
    assert((*chan_exact)[0].id == "doc1");

    const auto chan_exact_author = opened->search("\"chan\"", mouse::SearchField::Author);
    assert(chan_exact_author.has_value());
    assert(chan_exact_author->size() == 1);
    assert((*chan_exact_author)[0].id == "doc1");

    // Unquoted `migrat` matches both Migration and Migrating
    const auto migrat_prefix = opened->search("migrat", mouse::SearchField::Title);
    assert(migrat_prefix.has_value());
    assert(migrat_prefix->size() == 2);

    // Quoted `"migration"` matches ONLY Migration, NOT Porter-stemmed Migrating
    const auto migrat_exact = opened->search("\"migration\"", mouse::SearchField::Title);
    assert(migrat_exact.has_value());
    assert(migrat_exact->size() == 1);
    assert((*migrat_exact)[0].id == "doc1");

    // Quoted phrase `"full waveform"` matches Full Waveform Inversion, NOT Full Waveforms
    const auto phrase_exact = opened->search("\"full waveform\"", mouse::SearchField::Title);
    assert(phrase_exact.has_value());
    assert(phrase_exact->size() == 1);
    assert((*phrase_exact)[0].id == "doc3");

    // Mixed `"chan" migration` matches only Chan's paper
    const auto mixed = opened->search("\"chan\" migration");
    assert(mixed.has_value());
    assert(mixed->size() == 1);
    assert((*mixed)[0].id == "doc1");

    // Default (Author | Title) excludes abstract-only and fulltext-only keywords
    assert(opened->search("AbstractOnlyKeyword")->empty());
    assert(opened->search("FulltextOnlyKeyword")->empty());

    // Multi-field (Title | Abstract) finds both title and abstract, excludes fulltext-only
    const auto title_or_abs = mouse::SearchField::Title | mouse::SearchField::Abstract;
    assert(opened->search("AlphaTitleOnly", title_or_abs)->size() == 1);
    assert(opened->search("AbstractOnlyKeyword", title_or_abs)->size() == 1);
    assert(opened->search("FulltextOnlyKeyword", title_or_abs)->empty());

    // All fields supports cross-field co-author + fulltext
    const auto all_cross = opened->search("\"chan\" FulltextOnlyKeyword", mouse::SearchField::All);
    assert(all_cross.has_value());
    assert(all_cross->size() == 1);
    assert((*all_cross)[0].id == "doc1");

    // Rich paper details lookup
    const auto d1 = opened->get_paper_details("doc1");
    assert(d1.has_value() && d1->has_value());
    assert((*d1)->title == "AlphaTitleOnly Migration");
    assert((*d1)->document_type == "journal-article");
    assert((*d1)->full_authors == "John Smith, Wei Chan et al.");
    assert((*d1)->publication_date == "2022-05-01");
    assert((*d1)->publisher == "SEG");
    assert((*d1)->doi == "10.1190/geo2022-0001");
    assert((*d1)->arxiv_id == "2205.00001");
    assert((*d1)->keywords == "seismic, migration");
    assert((*d1)->abstract_text == "AbstractOnlyKeyword reflection study");
    assert((*d1)->file_size_bytes == 2097152);
    assert((*d1)->in_library_references_count == 1);
    assert((*d1)->in_library_cited_by_count == 1);
    assert((*d1)->has_embedding);
    assert((*d1)->enrichment_status == mouse::EnrichmentStatus::Enriched);

    assert((*all)[0].id == "doc2");
    assert((*all)[0].enrichment_status == mouse::EnrichmentStatus::Unresolved);
    assert((*all)[1].id == "doc3");
    assert((*all)[1].enrichment_status == mouse::EnrichmentStatus::Pending);
    assert((*all)[2].id == "doc1");
    assert((*all)[2].enrichment_status == mouse::EnrichmentStatus::Enriched);

    const auto d2 = opened->get_paper_details("doc2");
    assert(d2.has_value() && d2->has_value());
    assert((*d2)->enrichment_status == mouse::EnrichmentStatus::Unresolved);

    const auto missing = opened->get_paper_details("nonexistent_id");
    assert(missing.has_value() && !missing->has_value());

    // Citation graph lookup in library (deduplicated)
    const auto refs_doc1 = opened->find_references_in_library("doc1");
    assert(refs_doc1.has_value());
    assert(refs_doc1->size() == 1);
    assert((*refs_doc1)[0].id == "doc2");

    const auto cited_doc2 = opened->find_cited_by_in_library("doc2");
    assert(cited_doc2.has_value());
    assert(cited_doc2->size() == 2);
    assert((*cited_doc2)[0].id == "doc3");
    assert((*cited_doc2)[1].id == "doc1");

    // Embedding similarity ranking (excludes anchor, ranks doc2 > doc3, un-embedded doc4 last)
    const auto sim_doc1 = opened->find_similar("doc1");
    assert(sim_doc1.has_value());
    assert(sim_doc1->used_embeddings);
    assert(sim_doc1->papers.size() == 3);
    assert(sim_doc1->papers[0].id == "doc2");
    assert(sim_doc1->papers[0].similarity.has_value());
    assert(std::abs(*sim_doc1->papers[0].similarity - 0.8) < 1e-4);
    assert(sim_doc1->papers[1].id == "doc3");
    assert(sim_doc1->papers[1].similarity.has_value());
    assert(*sim_doc1->papers[0].similarity > *sim_doc1->papers[1].similarity);
    assert(sim_doc1->papers[2].id == "doc4");
    assert(!sim_doc1->papers[2].similarity.has_value());

    // Un-embedded paper falls back to FTS5 title+abstract similarity with calibrated scores
    const auto sim_doc4 = opened->find_similar("doc4");
    assert(sim_doc4.has_value());
    assert(!sim_doc4->used_embeddings);
    assert(!sim_doc4->papers.empty());
    assert(sim_doc4->papers[0].id == "doc3");
    assert(sim_doc4->papers[0].similarity.has_value());
    assert(*sim_doc4->papers[0].similarity > 0.0 && *sim_doc4->papers[0].similarity <= 1.0);

    // Keyword search prefix + deduplicated keyword_list + structured authors in PaperDetails
    assert((*d1)->has_et_al);
    assert((*d1)->authors.size() == 2);
    assert((*d1)->authors[0].display_name() == "John Smith");
    assert((*d1)->keyword_list.size() == 2);
    assert((*d1)->keywords == "seismic, migration");
    assert((*d1)->journal == "Geophysics");
    assert((*d1)->volume == "87");
    assert((*d1)->pages == "S1-S12");
    assert((*d1)->total_references_count == 4);

    const auto by_kw = opened->search("keyword:\"seismic\"");
    assert(by_kw.has_value() && by_kw->size() == 1 && (*by_kw)[0].id == "doc1");

    // Full reference list (in-library ordered first, authors parsed from JSON)
    const auto all_refs = opened->get_paper_references("doc1");
    assert(all_refs.has_value());
    assert(all_refs->size() == 4);
    assert((*all_refs)[0].resolved_document_id == "doc2");
    assert((*all_refs)[1].resolved_document_id == "doc2");
    assert((*all_refs)[0].authors_display == "Wei Chang");
    assert((*all_refs)[2].resolved_document_id.isEmpty());

    // Multi-paper centroid similarity excludes both seeds and ranks doc2 highest
    // Centroid of doc1 (1,0) and doc3 (0.2, 0.98) normalized points closest to doc2 (0.8, 0.6).
    const auto sim_multi = opened->find_similar_multi({"doc1", "doc3"});
    assert(sim_multi.has_value());
    assert(sim_multi->used_embeddings);
    assert(sim_multi->used_seed_count == 2);
    assert(sim_multi->papers.size() == 2);
    assert(sim_multi->papers[0].id == "doc2");
    assert(sim_multi->papers[1].id == "doc4");

    // Bibliographic coupling: doc1 shares 2 refs with doc3 (Claerbout DOI + doc2) and 1 with doc4
    const auto coupled = opened->find_bibliographic_coupling("doc1");
    assert(coupled.has_value());
    assert(coupled->size() == 2);
    assert((*coupled)[0].id == "doc3");
    assert((*coupled)[0].shared_count == 2);
    assert((*coupled)[1].id == "doc4");
    assert((*coupled)[1].shared_count == 1);

    // Co-citation: doc3 cites both doc1 and doc2 -> co-cited for doc1 contains doc2
    const auto cocited = opened->find_co_cited("doc1");
    assert(cocited.has_value());
    assert(cocited->size() == 1);
    assert((*cocited)[0].id == "doc2");
    assert((*cocited)[0].shared_count == 1);

    // Search snippets (direct match + HTML escaping + stemmed FTS fallback)
    const auto direct_snips =
        opened->get_search_snippets("doc1", "appendix", mouse::SearchField::Text);
    assert(!direct_snips.empty());
    assert(direct_snips[0].field == "Text");
    assert(direct_snips[0].search_term == "appendix");
    assert(direct_snips[0].html.contains("&lt;<b>appendix</b>&gt;"));

    const auto stemmed_snips =
        opened->get_search_snippets("doc1", "seismologies", mouse::SearchField::Text);
    assert(!stemmed_snips.empty());
    assert(stemmed_snips[0].html.contains("<b>seismology</b>"));
}

void test_mean_centered_anisotropic_similarity() {
    TempDir dir;
    const auto db_path = dir.path / "anisotropic.db";

    sqlite3* raw = nullptr;
    assert(sqlite3_open(db_path.c_str(), &raw) == SQLITE_OK);
    mouse::SqlitePtr db(raw);

    exec_sql(db.get(), R"sql(
        PRAGMA journal_mode = WAL;
        CREATE TABLE documents (
            id TEXT PRIMARY KEY,
            file_path TEXT NOT NULL,
            file_name TEXT NOT NULL,
            title TEXT NOT NULL,
            has_et_al INTEGER NOT NULL DEFAULT 0,
            year INTEGER,
            venue TEXT,
            venue_short TEXT
        );
        CREATE TABLE document_authors (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            document_id TEXT NOT NULL,
            position INTEGER NOT NULL,
            first_name TEXT NOT NULL,
            last_name TEXT NOT NULL
        );
        CREATE TABLE document_keywords (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            document_id TEXT NOT NULL,
            keyword TEXT NOT NULL
        );
        CREATE TABLE document_embeddings (
            document_id TEXT PRIMARY KEY,
            embedding BLOB NOT NULL
        );
    )sql");

    auto insert_doc_vec = [&](const char* id, const char* title, std::array<float, 4> vec) {
        sqlite3_stmt* s1 = nullptr;
        assert(sqlite3_prepare_v2(
                   db.get(),
                   "INSERT INTO documents (id, file_path, file_name, title, year) "
                   "VALUES (?1, '/tmp/x.pdf', 'x.pdf', ?2, 2024)",
                   -1, &s1, nullptr) == SQLITE_OK);
        mouse::StmtPtr g1(s1);
        assert(sqlite3_bind_text(s1, 1, id, -1, SQLITE_TRANSIENT) == SQLITE_OK);
        assert(sqlite3_bind_text(s1, 2, title, -1, SQLITE_TRANSIENT) == SQLITE_OK);
        assert(sqlite3_step(s1) == SQLITE_DONE);
        insert_embedding(db.get(), id, vec);
    };

    // 14 papers all sharing a strong anisotropic common component [0.92, ...]
    // Topic A shares +dim1, Topic B has +dim2, Topic C has +dim3.
    insert_doc_vec("a0", "Anchor Topic A", {0.92f, 0.30f, 0.00f, 0.00f});
    insert_doc_vec("a1", "Close Topic A1", {0.92f, 0.28f, 0.02f, 0.00f});
    insert_doc_vec("a2", "Close Topic A2", {0.92f, 0.25f, -0.02f, 0.00f});
    for (int i = 0; i < 6; ++i) {
        const std::string id = "b" + std::to_string(i);
        insert_doc_vec(id.c_str(), "Unrelated Topic B", {0.92f, -0.15f, 0.28f, 0.00f});
    }
    for (int i = 0; i < 5; ++i) {
        const std::string id = "c" + std::to_string(i);
        insert_doc_vec(id.c_str(), "Unrelated Topic C", {0.92f, -0.15f, 0.00f, 0.28f});
    }
    db.reset();

    auto opened = mouse::Database::open_readonly(db_path);
    assert(opened.has_value());

    const auto sim = opened->find_similar("a0");
    assert(sim.has_value());
    assert(sim->used_embeddings);
    assert(sim->scored_count == 13);
    assert(sim->unembedded_count == 0);
    assert(sim->papers[0].id == "a1" || sim->papers[0].id == "a2");
    assert(sim->papers[0].similarity.has_value() && *sim->papers[0].similarity > 0.70);
    assert(sim->papers[0].raw_similarity.has_value() && *sim->papers[0].raw_similarity > 0.90);
    assert(sim->papers[0].z_score.has_value() && *sim->papers[0].z_score > 1.5);

    // Unrelated Topic B/C papers collapse to 0% centered score despite high raw cosine (> 0.80).
    const auto& last = sim->papers.back();
    assert(last.raw_similarity.has_value() && *last.raw_similarity > 0.80);
    assert(last.similarity.has_value() && *last.similarity == 0.0);
}

void test_doi_and_crossref_writes() {
    TempDir dir;
    const auto db_path = dir.path / "write_test.db";

    sqlite3* raw = nullptr;
    assert(sqlite3_open(db_path.c_str(), &raw) == SQLITE_OK);
    mouse::SqlitePtr db(raw);

    exec_sql(db.get(), R"sql(
        PRAGMA journal_mode = WAL;
        CREATE TABLE documents (
            id TEXT PRIMARY KEY,
            file_path TEXT NOT NULL,
            file_name TEXT NOT NULL,
            title TEXT NOT NULL,
            has_et_al INTEGER NOT NULL DEFAULT 0,
            publication_date TEXT,
            year INTEGER,
            venue TEXT,
            venue_short TEXT,
            volume TEXT,
            pages TEXT,
            publisher TEXT,
            doi TEXT,
            arxiv_id TEXT,
            abstract_text TEXT,
            fulltext_content TEXT,
            pdftotext_content TEXT,
            file_size_bytes INTEGER NOT NULL DEFAULT 0,
            processing_status TEXT NOT NULL DEFAULT 'Parsed',
            tags TEXT,
            document_type TEXT NOT NULL DEFAULT 'document',
            updated_at DATETIME DEFAULT CURRENT_TIMESTAMP
        );
        CREATE TABLE document_authors (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            document_id TEXT NOT NULL,
            position INTEGER NOT NULL,
            first_name TEXT NOT NULL,
            last_name TEXT NOT NULL
        );
        CREATE TABLE document_keywords (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            document_id TEXT NOT NULL,
            keyword TEXT NOT NULL
        );
        CREATE TABLE references_graph (
            id TEXT NOT NULL,
            source_document_id TEXT NOT NULL,
            raw_citation TEXT,
            title TEXT,
            authors_json TEXT,
            year INTEGER,
            venue TEXT,
            doi TEXT,
            arxiv_id TEXT,
            resolved_document_id TEXT,
            PRIMARY KEY (source_document_id, id)
        );
        CREATE TABLE document_embeddings (
            document_id TEXT PRIMARY KEY,
            embedding BLOB NOT NULL
        );
        CREATE VIRTUAL TABLE documents_fts USING fts5(
            id UNINDEXED,
            title,
            authors,
            abstract_text,
            fulltext_content,
            tags,
            tokenize = 'porter unicode61'
        );

        INSERT INTO documents (id, file_path, file_name, title, year, doi, abstract_text,
                               fulltext_content, processing_status, tags)
        VALUES
            ('target', '/tmp/hm.pdf', 'hm.pdf', 'Old Unresolved Title', 1997, NULL, '',
             'optimal control history matching fulltext', 'Parsed',
             '["extracted:local","enrich:api_attempted","enrich:gemini_attempted"]'),
            ('other_lib', '/tmp/other.pdf', 'other.pdf', 'Resolved Target Paper', 2010,
             '10.1000/in-library', '', '', 'Enriched', '["enriched_by:api"]');

        INSERT INTO documents_fts (id, title, authors, abstract_text, fulltext_content, tags)
        VALUES
            ('target', 'Old Unresolved Title', '', '', 'optimal control history matching fulltext', '[]'),
            ('other_lib', 'Resolved Target Paper', '', '', '', '[]');
    )sql");
    db.reset();

    const auto doi_res =
        mouse::Database::update_document_doi(db_path, "target", "10.2118/4627-PA");
    assert(doi_res.has_value());

    mouse::CrossRefWork work;
    work.doi = QStringLiteral("10.2118/4627-PA");
    work.title = QStringLiteral("History Matching by Use of Optimal Theory");
    work.year = 1975;
    work.publication_date = QStringLiteral("1975-02-01");
    work.venue = QStringLiteral("Society of Petroleum Engineers Journal");
    work.venue_short = QStringLiteral("SPE J.");
    work.publisher = QStringLiteral("SPE");
    work.volume = QStringLiteral("15");
    work.pages = QStringLiteral("74-86");
    work.document_type = QStringLiteral("journal_article");
    work.abstract_text = QStringLiteral("CrossRef abstract text.");
    work.authors = {
        {QStringLiteral("Guy"), QStringLiteral("Chavent")},
        {QStringLiteral("Marcel"), QStringLiteral("Dupuy")},
    };
    mouse::PaperReference r1;
    r1.id = QStringLiteral("cr:0");
    r1.title = QStringLiteral("Resolved Target Paper");
    r1.authors_display = QStringLiteral("Author");
    r1.year = 2010;
    r1.venue = QStringLiteral("Geophysics");
    r1.doi = QStringLiteral("10.1000/in-library");
    r1.raw_citation = QStringLiteral("Author (2010) Resolved Target Paper");
    work.references.push_back(std::move(r1));

    const auto apply_res =
        mouse::Database::apply_crossref_metadata(db_path, "target", work, true, true);
    assert(apply_res.has_value());

    auto opened = mouse::Database::open_readonly(db_path);
    assert(opened.has_value());

    const auto det = opened->get_paper_details("target");
    assert(det.has_value() && det->has_value());
    assert((*det)->enrichment_status == mouse::EnrichmentStatus::Enriched);
    assert((*det)->doi == QStringLiteral("10.2118/4627-PA"));
    assert((*det)->title == QStringLiteral("History Matching by Use of Optimal Theory"));
    assert((*det)->year == 1975);
    assert((*det)->authors.size() == 2);
    assert((*det)->in_library_references_count == 1);
    assert((*det)->total_references_count == 1);

    const auto refs = opened->get_paper_references("target");
    assert(refs.has_value() && refs->size() == 1);
    assert((*refs)[0].resolved_document_id == QStringLiteral("other_lib"));

    // Verify FTS5 index synced cleanly AND original fulltext_content was preserved.
    const auto by_auth = opened->search("Chavent", mouse::SearchField::Author);
    assert(by_auth.has_value() && by_auth->size() == 1 && (*by_auth)[0].id == "target");
    const auto by_ft = opened->search("matching", mouse::SearchField::Text);
    assert(by_ft.has_value() && by_ft->size() == 1 && (*by_ft)[0].id == "target");
}

void test_manual_metadata_edit() {
    TempDir dir;
    const auto db_path = dir.path / "manual_edit.db";
    sqlite3* raw = nullptr;
    assert(sqlite3_open(db_path.c_str(), &raw) == SQLITE_OK);
    mouse::SqlitePtr db(raw);
    exec_sql(db.get(), R"sql(
        PRAGMA journal_mode = WAL;
        CREATE TABLE documents (
            id TEXT PRIMARY KEY,
            file_path TEXT NOT NULL,
            file_name TEXT NOT NULL,
            title TEXT NOT NULL,
            has_et_al INTEGER NOT NULL DEFAULT 0,
            publication_date TEXT,
            year INTEGER,
            venue TEXT,
            venue_short TEXT,
            volume TEXT,
            pages TEXT,
            publisher TEXT,
            doi TEXT,
            arxiv_id TEXT,
            abstract_text TEXT,
            fulltext_content TEXT,
            pdftotext_content TEXT,
            file_size_bytes INTEGER NOT NULL DEFAULT 0,
            processing_status TEXT NOT NULL DEFAULT 'Parsed',
            tags TEXT,
            document_type TEXT NOT NULL DEFAULT 'document',
            updated_at DATETIME DEFAULT CURRENT_TIMESTAMP
        );
        CREATE TABLE document_authors (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            document_id TEXT NOT NULL,
            position INTEGER NOT NULL,
            first_name TEXT NOT NULL,
            last_name TEXT NOT NULL
        );
        CREATE TABLE document_keywords (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            document_id TEXT NOT NULL,
            keyword TEXT NOT NULL
        );
        CREATE VIRTUAL TABLE documents_fts USING fts5(
            id UNINDEXED,
            title,
            authors,
            abstract_text,
            fulltext_content,
            tags,
            tokenize = 'porter unicode61'
        );

        INSERT INTO documents (id, file_path, file_name, title, year, venue, publisher, doi,
                               abstract_text, fulltext_content, processing_status, document_type, tags)
        VALUES
            ('doc_edit', '/tmp/edit.pdf', 'edit.pdf', 'Initial Title', 2020, 'Old Conf',
             'Old Pub', '10.1000/old', 'Old abstract.', 'unique preserved fulltext',
             'Enriched', 'conference_paper', '["enriched_by:api"]');
        INSERT INTO document_authors (document_id, position, first_name, last_name)
        VALUES ('doc_edit', 0, 'Old', 'Author');
        INSERT INTO document_keywords (document_id, keyword)
        VALUES ('doc_edit', 'legacy_kw');
        INSERT INTO documents_fts (id, title, authors, abstract_text, fulltext_content, tags)
        VALUES ('doc_edit', 'Initial Title', 'Old Author', 'Old abstract.',
                'unique preserved fulltext', '["enriched_by:api"]');
    )sql");
    db.reset();

    mouse::EditablePaperMetadata meta;
    meta.title = QStringLiteral("Edited Seismic Inversion Paper");
    meta.document_type = QStringLiteral("journal_article");
    meta.authors = {
        {QStringLiteral("Yuting"), QStringLiteral("Duan")},
        {QStringLiteral("Paul"), QStringLiteral("Sava")},
    };
    meta.has_et_al = false;
    meta.year = 2024;
    meta.publication_date = QStringLiteral("2024-05");
    meta.venue = QStringLiteral("Geophysics");
    meta.venue_short = QStringLiteral("GEOPHYSICS");
    meta.publisher = QStringLiteral("SEG");
    meta.doi = QStringLiteral("10.1190/geo2024-0001.1");
    meta.arxiv_id = QStringLiteral("2405.01234");
    meta.keywords = {QStringLiteral("elastic RTM"), QStringLiteral("imaging")};
    meta.abstract_text = QStringLiteral("Updated elastic reverse time migration abstract.");

    const auto upd_res =
        mouse::Database::update_document_metadata(db_path, "doc_edit", meta);
    if (!upd_res.has_value()) {
        std::cerr << "update_document_metadata failed: " << upd_res.error() << "\n";
        std::abort();
    }

    auto opened = mouse::Database::open_readonly(db_path);
    if (!opened.has_value()) {
        std::abort();
    }
    const auto det = opened->get_paper_details("doc_edit");
    if (!det.has_value() || !det->has_value() ||
        (*det)->title != QStringLiteral("Edited Seismic Inversion Paper") ||
        (*det)->document_type != QStringLiteral("journal_article") ||
        (*det)->year != 2024 ||
        (*det)->publication_date != QStringLiteral("2024-05") ||
        (*det)->venue != QStringLiteral("Geophysics") ||
        (*det)->venue_short != QStringLiteral("GEOPHYSICS") ||
        (*det)->publisher != QStringLiteral("SEG") ||
        (*det)->doi != QStringLiteral("10.1190/geo2024-0001.1") ||
        (*det)->arxiv_id != QStringLiteral("2405.01234") ||
        (*det)->authors.size() != 2 ||
        (*det)->authors[0].last_name != QStringLiteral("Duan") ||
        (*det)->authors[1].last_name != QStringLiteral("Sava") ||
        (*det)->keyword_list.size() != 2 ||
        (*det)->abstract_text != QStringLiteral("Updated elastic reverse time migration abstract.")) {
        std::cerr << "get_paper_details mismatch after update_document_metadata\n";
        std::abort();
    }

    const auto by_title = opened->search("Seismic Inversion", mouse::SearchField::Title);
    const auto by_author = opened->search("Sava", mouse::SearchField::Author);
    const auto by_kw = opened->search("keyword:\"elastic RTM\"", mouse::SearchField::DefaultFields);
    const auto by_ft = opened->search("preserved", mouse::SearchField::Text);
    if (!by_title.has_value() || by_title->size() != 1 || (*by_title)[0].id != "doc_edit" ||
        !by_author.has_value() || by_author->size() != 1 || (*by_author)[0].id != "doc_edit" ||
        !by_kw.has_value() || by_kw->size() != 1 || (*by_kw)[0].id != "doc_edit" ||
        !by_ft.has_value() || by_ft->size() != 1 || (*by_ft)[0].id != "doc_edit") {
        std::cerr << "FTS5/keyword search mismatch after update_document_metadata\n";
        std::abort();
    }
}

void test_snippets_phrase_and_close_occurrences() {
    TempDir dir;
    const auto db_path = dir.path / "snippets_phrase.db";
    sqlite3* raw = nullptr;
    assert(sqlite3_open(db_path.c_str(), &raw) == SQLITE_OK);
    mouse::SqlitePtr db(raw);

    exec_sql(db.get(), R"sql(
        PRAGMA journal_mode = WAL;
        CREATE TABLE documents (
            id TEXT PRIMARY KEY,
            file_path TEXT NOT NULL,
            file_name TEXT NOT NULL,
            title TEXT NOT NULL,
            has_et_al INTEGER NOT NULL DEFAULT 0,
            year INTEGER,
            venue TEXT,
            doi TEXT,
            abstract_text TEXT,
            fulltext_content TEXT,
            pdftotext_content TEXT,
            processing_status TEXT NOT NULL DEFAULT 'Parsed',
            tags TEXT
        );
        CREATE VIRTUAL TABLE documents_fts USING fts5(
            id UNINDEXED,
            title,
            authors,
            abstract_text,
            fulltext_content,
            tags,
            tokenize = 'porter unicode61'
        );
    )sql");

    const char* fulltext =
        "First we inspect spin alone and harmonics alone. "
        "Section 1 introduces spin harmonics in a smooth spherical harmonic basis. "
        "Section 2 tests spin harmonics right here, followed closely by spin harmonics within fifty chars. "
        "Section 3 revisits spin alone before spin harmonics enter the regularized inverse problem. "
        "Section 4 evaluates spin harmonics across higher angular momentum channels. "
        "Section 5 demonstrates that spin harmonics converge rapidly on refined grids. "
        "Section 6 concludes with spin harmonics stability bounds for noisy observations.";

    {
        sqlite3_stmt* stmt = nullptr;
        assert(sqlite3_prepare_v2(
                   db.get(),
                   "INSERT INTO documents (id, file_path, file_name, title, abstract_text, "
                   "fulltext_content) VALUES (?1, ?2, ?3, ?4, ?5, ?6)",
                   -1, &stmt, nullptr) == SQLITE_OK);
        mouse::StmtPtr guard(stmt);
        assert(sqlite3_bind_text(stmt, 1, "snip_doc", -1, SQLITE_TRANSIENT) == SQLITE_OK);
        assert(sqlite3_bind_text(stmt, 2, "/tmp/snip.pdf", -1, SQLITE_TRANSIENT) == SQLITE_OK);
        assert(sqlite3_bind_text(stmt, 3, "snip.pdf", -1, SQLITE_TRANSIENT) == SQLITE_OK);
        assert(sqlite3_bind_text(stmt, 4, "Spin Harmonics Study", -1, SQLITE_TRANSIENT) == SQLITE_OK);
        assert(sqlite3_bind_text(stmt, 5, "", -1, SQLITE_TRANSIENT) == SQLITE_OK);
        assert(sqlite3_bind_text(stmt, 6, fulltext, -1, SQLITE_TRANSIENT) == SQLITE_OK);
        assert(sqlite3_step(stmt) == SQLITE_DONE);
    }
    {
        sqlite3_stmt* stmt = nullptr;
        assert(sqlite3_prepare_v2(
                   db.get(),
                   "INSERT INTO documents_fts (id, title, authors, abstract_text, "
                   "fulltext_content, tags) VALUES (?1, ?2, '', '', ?3, '[]')",
                   -1, &stmt, nullptr) == SQLITE_OK);
        mouse::StmtPtr guard(stmt);
        assert(sqlite3_bind_text(stmt, 1, "snip_doc", -1, SQLITE_TRANSIENT) == SQLITE_OK);
        assert(sqlite3_bind_text(stmt, 2, "Spin Harmonics Study", -1, SQLITE_TRANSIENT) == SQLITE_OK);
        assert(sqlite3_bind_text(stmt, 3, fulltext, -1, SQLITE_TRANSIENT) == SQLITE_OK);
        assert(sqlite3_step(stmt) == SQLITE_DONE);
    }
    db.reset();

    auto opened = mouse::Database::open_readonly(db_path);
    assert(opened.has_value());

    const auto snippets =
        opened->get_search_snippets("snip_doc", "spin harmonics", mouse::SearchField::Text, 50);
    assert(snippets.size() == 7);
    for (std::size_t i = 0; i < snippets.size(); ++i) {
        assert(snippets[i].field == QStringLiteral("Text"));
        assert(!snippets[i].context_plain.isEmpty());
        assert(!snippets[i].html.isEmpty());
        assert(snippets[i].search_term == QStringLiteral("spin harmonics"));
        assert(snippets[i].occurrence_index == static_cast<int>(i));
    }

    assert(mouse::Database::exact_word_match("... spin\nharmonics ...", "spin harmonics"));
    assert(!mouse::Database::exact_word_match("... spin\nharmonic ...", "spin harmonics"));
}

void test_reference_coalescing_and_batch_doi_update() {
    TempDir dir;
    const auto db_path = dir.path / "ref_coalesce.db";
    sqlite3* raw = nullptr;
    assert(sqlite3_open(db_path.c_str(), &raw) == SQLITE_OK);
    mouse::SqlitePtr db(raw);

    exec_sql(db.get(), R"sql(
        PRAGMA journal_mode = WAL;
        CREATE TABLE documents (
            id TEXT PRIMARY KEY,
            file_path TEXT NOT NULL,
            file_name TEXT NOT NULL,
            title TEXT NOT NULL,
            has_et_al INTEGER NOT NULL DEFAULT 0,
            publication_date TEXT,
            year INTEGER,
            venue TEXT,
            venue_short TEXT,
            volume TEXT,
            pages TEXT,
            publisher TEXT,
            doi TEXT,
            arxiv_id TEXT,
            abstract_text TEXT,
            fulltext_content TEXT,
            pdftotext_content TEXT,
            file_size_bytes INTEGER NOT NULL DEFAULT 0,
            processing_status TEXT NOT NULL DEFAULT 'Parsed',
            tags TEXT,
            document_type TEXT NOT NULL DEFAULT 'document',
            updated_at DATETIME DEFAULT CURRENT_TIMESTAMP
        );
        CREATE TABLE document_authors (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            document_id TEXT NOT NULL,
            position INTEGER NOT NULL,
            first_name TEXT NOT NULL,
            last_name TEXT NOT NULL
        );
        CREATE TABLE references_graph (
            id TEXT NOT NULL,
            source_document_id TEXT NOT NULL,
            raw_citation TEXT,
            title TEXT,
            authors_json TEXT,
            year INTEGER,
            venue TEXT,
            doi TEXT,
            arxiv_id TEXT,
            resolved_document_id TEXT,
            PRIMARY KEY (source_document_id, id)
        );

        INSERT INTO documents (id, file_path, file_name, title, year, venue, doi, processing_status)
        VALUES
            ('lib_ref', '/tmp/lib_ref.pdf', 'lib_ref.pdf', 'In-Library Title', 2019,
             'J. Library', '10.1000/in-lib', 'Enriched'),
            ('other_paper', '/tmp/other.pdf', 'other.pdf', 'Other Citing Paper', 2023,
             'Conf', '10.1000/other', 'Enriched'),
            ('target', '/tmp/target.pdf', 'target.pdf', 'Target Citing Paper', 2024,
             'Conf', '10.1000/target', 'Enriched');

        INSERT INTO document_authors (document_id, position, first_name, last_name)
        VALUES ('lib_ref', 0, 'Alice', 'Smith');

        INSERT INTO references_graph
            (id, source_document_id, raw_citation, title, authors_json, year, venue, doi,
             resolved_document_id)
        VALUES
            ('sib_0', 'other_paper', 'White (2021) Shared Title', 'Shared Sibling Title',
             '[{"first_name":"Carol","last_name":"White"}]', 2021, 'IEEE Trans.',
             '10.1000/shared-doi', NULL),
            ('ref_0', 'target', '', '', NULL, NULL, '', '10.1000/in-lib', NULL),
            ('ref_1', 'target', '', '', NULL, NULL, '', '10.1000/shared-doi', NULL),
            ('ref_2', 'target', '', '', NULL, NULL, '', '10.1000/needs-api', NULL);
    )sql");
    db.reset();

    mouse::Database::SchemaCaps caps;
    auto find_by_doi = [](const std::vector<mouse::PaperReference>& refs, const QString& doi)
        -> const mouse::PaperReference& {
        for (const auto& r : refs) {
            if (r.doi == doi) {
                return r;
            }
        }
        std::abort();
    };

    {
        auto opened = mouse::Database::open_readonly(db_path);
        assert(opened.has_value());
        caps = opened->schema_caps();

        const auto refs_res = opened->get_paper_references("target");
        assert(refs_res.has_value() && refs_res->size() == 3);

        const auto& r_lib = find_by_doi(*refs_res, QStringLiteral("10.1000/in-lib"));
        assert(r_lib.resolved_document_id == QStringLiteral("lib_ref"));
        assert(r_lib.title == QStringLiteral("In-Library Title"));
        assert(r_lib.authors_display == QStringLiteral("Alice Smith"));
        assert(r_lib.year == 2019);
        assert(r_lib.venue == QStringLiteral("J. Library"));

        const auto& r_sib = find_by_doi(*refs_res, QStringLiteral("10.1000/shared-doi"));
        assert(r_sib.resolved_document_id.isEmpty());
        assert(r_sib.title == QStringLiteral("Shared Sibling Title"));
        assert(r_sib.authors_display == QStringLiteral("Carol White"));
        assert(r_sib.year == 2021);
        assert(r_sib.venue == QStringLiteral("IEEE Trans."));

        const auto& r_api = find_by_doi(*refs_res, QStringLiteral("10.1000/needs-api"));
        assert(r_api.title.isEmpty());
    }

    const auto batch_res = mouse::Database::update_references_by_doi(
        db_path,
        {mouse::ResolvedRefMetadata{QStringLiteral("10.1000/needs-api"),
                                    QStringLiteral("Resolved From API"),
                                    QStringLiteral("Bob Jones"),
                                    2022,
                                    QStringLiteral("SIAM J.")}});
    assert(batch_res.has_value() && *batch_res == 1);

    auto reopened = mouse::Database::open_readonly_lightweight(db_path, caps);
    assert(reopened.has_value());
    const auto refs_after = reopened->get_paper_references("target");
    assert(refs_after.has_value() && refs_after->size() == 3);

    const auto& r_api_after = find_by_doi(*refs_after, QStringLiteral("10.1000/needs-api"));
    assert(r_api_after.title == QStringLiteral("Resolved From API"));
    assert(r_api_after.authors_display == QStringLiteral("Bob Jones"));
    assert(r_api_after.year == 2022);
    assert(r_api_after.venue == QStringLiteral("SIAM J."));
}

void test_arxiv_id_update_preserves_doi() {
    TempDir dir;
    const auto db_path = dir.path / "arxiv_preserve_doi.db";
    sqlite3* raw = nullptr;
    assert(sqlite3_open(db_path.c_str(), &raw) == SQLITE_OK);
    mouse::SqlitePtr db(raw);

    exec_sql(db.get(), R"sql(
        PRAGMA journal_mode = WAL;
        CREATE TABLE documents (
            id TEXT PRIMARY KEY,
            file_path TEXT NOT NULL,
            file_name TEXT NOT NULL,
            title TEXT NOT NULL,
            has_et_al INTEGER NOT NULL DEFAULT 0,
            publication_date TEXT,
            year INTEGER,
            venue TEXT,
            venue_short TEXT,
            volume TEXT,
            pages TEXT,
            publisher TEXT,
            doi TEXT,
            arxiv_id TEXT,
            abstract_text TEXT,
            fulltext_content TEXT,
            pdftotext_content TEXT,
            file_size_bytes INTEGER NOT NULL DEFAULT 0,
            processing_status TEXT NOT NULL DEFAULT 'Parsed',
            tags TEXT,
            document_type TEXT NOT NULL DEFAULT 'document',
            updated_at DATETIME DEFAULT CURRENT_TIMESTAMP
        );
        CREATE TABLE document_authors (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            document_id TEXT NOT NULL,
            position INTEGER NOT NULL,
            first_name TEXT NOT NULL,
            last_name TEXT NOT NULL
        );
        CREATE TABLE document_keywords (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            document_id TEXT NOT NULL,
            keyword TEXT NOT NULL
        );
        CREATE TABLE references_graph (
            id TEXT NOT NULL,
            source_document_id TEXT NOT NULL,
            raw_citation TEXT,
            title TEXT,
            authors_json TEXT,
            year INTEGER,
            venue TEXT,
            doi TEXT,
            arxiv_id TEXT,
            resolved_document_id TEXT,
            PRIMARY KEY (source_document_id, id)
        );
        CREATE VIRTUAL TABLE documents_fts USING fts5(
            id UNINDEXED,
            title,
            authors,
            abstract_text,
            fulltext_content,
            tags,
            tokenize = 'porter unicode61'
        );

        INSERT INTO documents (id, file_path, file_name, title, doi, arxiv_id,
                               abstract_text, fulltext_content, processing_status, tags)
        VALUES
            ('target', '/tmp/target.pdf', 'target.pdf', 'Original Paper',
             '10.1190/existing', NULL, '', 'body text', 'Parsed', '["extracted:local"]'),
            ('doc_meta', '/tmp/doc_meta.pdf', 'doc_meta.pdf', 'Second Paper',
             '10.1190/existing', NULL, '', 'second body', 'Parsed', '["extracted:local"]');

        INSERT INTO documents_fts (id, title, authors, abstract_text, fulltext_content, tags)
        VALUES
            ('target', 'Original Paper', '', '', 'body text', '["extracted:local"]'),
            ('doc_meta', 'Second Paper', '', '', 'second body', '["extracted:local"]');
    )sql");
    db.reset();

    const auto arxiv_res =
        mouse::Database::update_document_arxiv_id(db_path, "target", "2401.12345");
    assert(arxiv_res.has_value());

    {
        auto opened = mouse::Database::open_readonly(db_path);
        assert(opened.has_value());
        const auto det = opened->get_paper_details("target");
        assert(det.has_value() && det->has_value());
        assert((*det)->arxiv_id == QStringLiteral("2401.12345"));
        assert((*det)->doi == QStringLiteral("10.1190/existing"));
    }

    mouse::CrossRefWork work;
    work.arxiv_id = QStringLiteral("2401.12345");
    work.doi = QString();
    work.title = QStringLiteral("arXiv Enriched Paper");
    work.year = 2024;
    work.keywords = {QStringLiteral("math.NA"), QStringLiteral("cs.LG")};

    const auto apply_target =
        mouse::Database::apply_crossref_metadata(db_path, "target", work, false, false);
    assert(apply_target.has_value());

    const auto apply_meta =
        mouse::Database::apply_crossref_metadata(db_path, "doc_meta", work, false, false);
    assert(apply_meta.has_value());

    auto opened = mouse::Database::open_readonly(db_path);
    assert(opened.has_value());
    for (const char* id : {"target", "doc_meta"}) {
        const auto det = opened->get_paper_details(id);
        assert(det.has_value() && det->has_value());
        assert((*det)->doi == QStringLiteral("10.1190/existing"));
        assert((*det)->arxiv_id == QStringLiteral("2401.12345"));
        assert((*det)->keyword_list.size() == 2);
        assert((*det)->keyword_list[0] == QStringLiteral("math.NA"));
        assert((*det)->keyword_list[1] == QStringLiteral("cs.LG"));
    }
}

void insert_chunk(sqlite3* db,
                  const char* doc_id,
                  int chunk_idx,
                  const char* model,
                  std::array<float, 4> vec) {
    sqlite3_stmt* stmt = nullptr;
    assert(sqlite3_prepare_v2(
               db,
               "INSERT INTO document_chunks (document_id, chunk_idx, chunk_text, embedding, model) "
               "VALUES (?1, ?2, 'chunk', ?3, ?4)",
               -1, &stmt, nullptr) == SQLITE_OK);
    mouse::StmtPtr guard(stmt);
    assert(sqlite3_bind_text(stmt, 1, doc_id, -1, SQLITE_TRANSIENT) == SQLITE_OK);
    assert(sqlite3_bind_int(stmt, 2, chunk_idx) == SQLITE_OK);
    assert(sqlite3_bind_blob(stmt, 3, vec.data(), static_cast<int>(vec.size() * sizeof(float)),
                             SQLITE_TRANSIENT) == SQLITE_OK);
    assert(sqlite3_bind_text(stmt, 4, model, -1, SQLITE_TRANSIENT) == SQLITE_OK);
    assert(sqlite3_step(stmt) == SQLITE_DONE);
}

void test_document_chunks_embeddings() {
    TempDir tmp;
    const auto db_path = tmp.path / "chunks.db";

    sqlite3* raw = nullptr;
    assert(sqlite3_open(db_path.c_str(), &raw) == SQLITE_OK);
    mouse::SqlitePtr db(raw);

    exec_sql(db.get(), R"sql(
        CREATE TABLE documents (
            id TEXT PRIMARY KEY,
            file_path TEXT NOT NULL,
            file_name TEXT NOT NULL,
            title TEXT NOT NULL,
            has_et_al INTEGER NOT NULL DEFAULT 0,
            publication_date TEXT,
            year INTEGER,
            venue TEXT,
            venue_short TEXT,
            publisher TEXT,
            doi TEXT,
            arxiv_id TEXT,
            abstract_text TEXT,
            file_size_bytes INTEGER NOT NULL DEFAULT 0,
            document_type TEXT NOT NULL DEFAULT 'document'
        );
        CREATE TABLE document_authors (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            document_id TEXT NOT NULL,
            position INTEGER NOT NULL,
            first_name TEXT NOT NULL,
            last_name TEXT NOT NULL
        );
        CREATE TABLE document_keywords (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            document_id TEXT NOT NULL,
            keyword TEXT NOT NULL
        );
        CREATE TABLE document_chunks (
            document_id TEXT NOT NULL,
            chunk_idx INTEGER NOT NULL,
            chunk_text TEXT NOT NULL,
            embedding BLOB NOT NULL,
            model TEXT NOT NULL,
            PRIMARY KEY (document_id, chunk_idx)
        );
        CREATE TABLE document_embeddings (
            document_id TEXT PRIMARY KEY,
            embedding BLOB NOT NULL
        );

        INSERT INTO documents (id, file_path, file_name, title, year, venue) VALUES
            ('seed1', '/tmp/s1.pdf', 's1.pdf', 'Seed Paper One', 2024, 'Geophysics'),
            ('seed2', '/tmp/s2.pdf', 's2.pdf', 'Seed Paper Two', 2024, 'Geophysics'),
            ('match_c1', '/tmp/m1.pdf', 'm1.pdf', 'Second Chunk Matches', 2023, 'GJI'),
            ('weak', '/tmp/w.pdf', 'w.pdf', 'Weaker Paper', 2022, 'GJI'),
            ('noemb', '/tmp/n.pdf', 'n.pdf', 'Unembedded Paper', 2021, 'GJI');
    )sql");

    // MaxSim: seed1 has [1,0,0,0]; match_c1 chunk 0 is orthogonal, chunk 1 is exact match!
    insert_chunk(db.get(), "seed1", 0, "gemini-embedding-2", {1.0f, 0.0f, 0.0f, 0.0f});
    insert_chunk(db.get(), "seed2", 0, "gemini-embedding-2", {0.0f, 1.0f, 0.0f, 0.0f});
    insert_chunk(db.get(), "match_c1", 0, "gemini-embedding-2", {0.0f, 0.0f, 1.0f, 0.0f});
    insert_chunk(db.get(), "match_c1", 1, "gemini-embedding-2", {1.0f, 0.0f, 0.0f, 0.0f});
    insert_chunk(db.get(), "weak", 0, "gemini-embedding-2", {0.4f, 0.9f, 0.0f, 0.0f});

    // Deliberately insert stale/opposite legacy document_embeddings to prove document_chunks wins.
    insert_embedding(db.get(), "seed1", {1.0f, 0.0f, 0.0f, 0.0f});
    insert_embedding(db.get(), "match_c1", {0.0f, 0.0f, 0.0f, 1.0f});
    insert_embedding(db.get(), "weak", {0.95f, 0.1f, 0.0f, 0.0f});
    db.reset();

    auto opened = mouse::Database::open_readonly(db_path);
    assert(opened.has_value());

    const auto d_seed1 = opened->get_paper_details("seed1");
    assert(d_seed1.has_value() && d_seed1->has_value());
    assert((*d_seed1)->has_embedding);

    const auto d_noemb = opened->get_paper_details("noemb");
    assert(d_noemb.has_value() && d_noemb->has_value());
    assert(!(*d_noemb)->has_embedding);

    const auto sim1 = opened->find_similar("seed1");
    assert(sim1.has_value());
    assert(sim1->used_embeddings);
    assert(sim1->scored_count == 3);
    assert(sim1->unembedded_count == 1);
    assert(!sim1->papers.empty());
    assert(sim1->papers[0].id == QStringLiteral("match_c1"));
    assert(sim1->papers[0].similarity.has_value() && *sim1->papers[0].similarity > 0.99);

    const auto sim_multi = opened->find_similar_multi({"seed1", "seed2"});
    assert(sim_multi.has_value());
    assert(sim_multi->used_embeddings);
    assert(sim_multi->used_seed_count == 2);
    assert(sim_multi->scored_count == 2);
}

void test_get_paper_files_roles_and_dedupe() {
    TempDir tmp;
    const auto db_path = tmp.path / "files.db";
    const auto preprint_path = tmp.path / "Author - 2024 - Generic Name.pdf";
    const auto journal_path = tmp.path / "Author - 2024 - Generic Name(2).pdf";
    const auto dup_path = tmp.path / "Author - 2024 - Copy.pdf";
    const auto ignored_dup_path = tmp.path / "Author - 2024 - Ignored.pdf";

    {
        std::ofstream f1(preprint_path, std::ios::binary);
        f1 << "%PDF-1.4 preprint content";
        std::ofstream f2(journal_path, std::ios::binary);
        f2 << "%PDF-1.4 journal published content";
        std::ofstream f3(dup_path, std::ios::binary);
        f3 << "%PDF-1.4 preprint content";  // byte-identical to preprint_path
        std::ofstream f4(ignored_dup_path, std::ios::binary);
        f4 << "%PDF-1.4 ignored duplicate_paths entry";
    }

    sqlite3* raw = nullptr;
    assert(sqlite3_open(db_path.c_str(), &raw) == SQLITE_OK);
    mouse::SqlitePtr db(raw);

    exec_sql(db.get(), R"sql(
        CREATE TABLE documents (
            id TEXT PRIMARY KEY,
            file_path TEXT NOT NULL,
            file_name TEXT NOT NULL,
            title TEXT NOT NULL,
            has_et_al INTEGER NOT NULL DEFAULT 0,
            duplicate_paths TEXT
        );
        CREATE TABLE document_files (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            document_id TEXT NOT NULL,
            file_path TEXT NOT NULL,
            role TEXT NOT NULL,
            file_size_bytes INTEGER NOT NULL
        );
    )sql");

    sqlite3_stmt* ins_doc = nullptr;
    assert(sqlite3_prepare_v2(
               db.get(),
               "INSERT INTO documents (id, file_path, file_name, title, duplicate_paths) "
               "VALUES ('d1', ?1, 'Author - 2024 - Generic Name.pdf', 'Generic Paper', ?2)",
               -1, &ins_doc, nullptr) == SQLITE_OK);
    mouse::StmtPtr g1(ins_doc);
    const std::string pre_str = preprint_path.string();
    const std::string jrn_str = journal_path.string();
    const std::string dup_str = dup_path.string();
    const std::string dup_json = "[\"" + ignored_dup_path.string() + "\"]";
    assert(sqlite3_bind_text(ins_doc, 1, pre_str.c_str(), -1, SQLITE_TRANSIENT) == SQLITE_OK);
    assert(sqlite3_bind_text(ins_doc, 2, dup_json.c_str(), -1, SQLITE_TRANSIENT) == SQLITE_OK);
    assert(sqlite3_step(ins_doc) == SQLITE_DONE);

    auto add_df = [&](const std::string& p, const char* role) {
        sqlite3_stmt* st = nullptr;
        assert(sqlite3_prepare_v2(
                   db.get(),
                   "INSERT INTO document_files (document_id, file_path, role, file_size_bytes) "
                   "VALUES ('d1', ?1, ?2, 10)",
                   -1, &st, nullptr) == SQLITE_OK);
        mouse::StmtPtr g(st);
        assert(sqlite3_bind_text(st, 1, p.c_str(), -1, SQLITE_TRANSIENT) == SQLITE_OK);
        assert(sqlite3_bind_text(st, 2, role, -1, SQLITE_TRANSIENT) == SQLITE_OK);
        assert(sqlite3_step(st) == SQLITE_DONE);
    };
    // Deliberately put explicit Preprint on main file even though filename has no "arxiv".
    add_df(pre_str, "Preprint");
    add_df(jrn_str, "Journal");
    add_df(dup_str, "Duplicate");
    db.reset();

    auto opened = mouse::Database::open_readonly(db_path);
    assert(opened.has_value());
    const auto files = opened->get_paper_files("d1");
    assert(files.size() == 2);
    assert(files[0].path == QString::fromStdString(pre_str));
    assert(files[0].role == QStringLiteral("Preprint"));
    assert(files[1].path == QString::fromStdString(jrn_str));
    assert(files[1].role == QStringLiteral("Journal"));
}

void test_merge_documents() {
    TempDir tmp;
    const auto db_path = tmp.path / "merge.db";
    const auto jrn_path = tmp.path / "paper_journal.pdf";
    const auto pre_path = tmp.path / "paper_preprint.pdf";
    {
        std::ofstream f1(jrn_path, std::ios::binary);
        f1 << "%PDF-1.4 journal";
        std::ofstream f2(pre_path, std::ios::binary);
        f2 << "%PDF-1.4 preprint";
    }

    sqlite3* raw = nullptr;
    assert(sqlite3_open(db_path.c_str(), &raw) == SQLITE_OK);
    mouse::SqlitePtr db(raw);

    exec_sql(db.get(), R"sql(
        PRAGMA foreign_keys = ON;
        CREATE TABLE documents (
            id TEXT PRIMARY KEY,
            file_path TEXT NOT NULL,
            file_name TEXT NOT NULL,
            title TEXT NOT NULL,
            has_et_al INTEGER NOT NULL DEFAULT 0,
            publication_date TEXT,
            year INTEGER,
            venue TEXT,
            venue_short TEXT,
            publisher TEXT,
            doi TEXT,
            arxiv_id TEXT,
            abstract_text TEXT,
            fulltext_content TEXT,
            fulltext_format TEXT NOT NULL DEFAULT 'None',
            pdftotext_content TEXT,
            tex_content TEXT,
            tags TEXT,
            file_size_bytes INTEGER NOT NULL DEFAULT 0,
            duplicate_paths TEXT,
            processing_status TEXT NOT NULL DEFAULT 'Parsed',
            document_type TEXT NOT NULL DEFAULT 'document',
            updated_at DATETIME DEFAULT CURRENT_TIMESTAMP
        );
        CREATE TABLE document_authors (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            document_id TEXT NOT NULL,
            position INTEGER NOT NULL,
            first_name TEXT NOT NULL,
            last_name TEXT NOT NULL,
            FOREIGN KEY(document_id) REFERENCES documents(id) ON DELETE CASCADE
        );
        CREATE TABLE document_keywords (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            document_id TEXT NOT NULL,
            keyword TEXT NOT NULL,
            FOREIGN KEY(document_id) REFERENCES documents(id) ON DELETE CASCADE
        );
        CREATE TABLE document_files (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            document_id TEXT NOT NULL,
            file_path TEXT NOT NULL,
            role TEXT NOT NULL,
            file_size_bytes INTEGER NOT NULL,
            FOREIGN KEY(document_id) REFERENCES documents(id) ON DELETE CASCADE
        );
        CREATE TABLE document_chunks (
            document_id TEXT NOT NULL,
            chunk_idx INTEGER NOT NULL,
            chunk_text TEXT NOT NULL,
            embedding BLOB NOT NULL,
            model TEXT NOT NULL,
            PRIMARY KEY (document_id, chunk_idx),
            FOREIGN KEY(document_id) REFERENCES documents(id) ON DELETE CASCADE
        );
        CREATE TABLE references_graph (
            id TEXT NOT NULL,
            source_document_id TEXT NOT NULL,
            raw_citation TEXT,
            resolved_document_id TEXT,
            PRIMARY KEY (source_document_id, id),
            FOREIGN KEY(source_document_id) REFERENCES documents(id) ON DELETE CASCADE
        );
        CREATE VIRTUAL TABLE documents_fts USING fts5(
            id UNINDEXED,
            title,
            authors,
            abstract_text,
            fulltext_content,
            tags,
            tokenize = 'porter unicode61'
        );
    )sql");

    const std::string jrn_str = jrn_path.string();
    const std::string pre_str = pre_path.string();
    const std::string pre_dup_json = "[\"" + jrn_str + "\", \"/tmp/extra_dup.pdf\"]";

    auto exec_bind2 = [&](const char* sql, const std::string& a, const std::string& b) {
        sqlite3_stmt* st = nullptr;
        assert(sqlite3_prepare_v2(db.get(), sql, -1, &st, nullptr) == SQLITE_OK);
        mouse::StmtPtr g(st);
        assert(sqlite3_bind_text(st, 1, a.c_str(), -1, SQLITE_TRANSIENT) == SQLITE_OK);
        assert(sqlite3_bind_text(st, 2, b.c_str(), -1, SQLITE_TRANSIENT) == SQLITE_OK);
        assert(sqlite3_step(st) == SQLITE_DONE);
    };

    exec_bind2(
        "INSERT INTO documents (id, file_path, file_name, title, year, venue, doi, document_type, "
        "duplicate_paths) VALUES ('pub', ?1, 'paper_journal.pdf', 'Wavelets on Sphere', 2006, "
        "'A&A', '10.1051/123', 'journal_article', ?2)",
        jrn_str, "[]");
    exec_bind2(
        "INSERT INTO documents (id, file_path, file_name, title, year, arxiv_id, abstract_text, "
        "document_type, duplicate_paths) VALUES ('pre', ?1, 'paper_preprint.pdf', 'Wavelets on Sphere', "
        "2006, 'astro-ph/0509883v1', 'Preprint abstract', 'preprint', ?2)",
        pre_str, pre_dup_json);
    exec_sql(db.get(), R"sql(
        INSERT INTO documents (id, file_path, file_name, title)
        VALUES ('citer', '/tmp/citer.pdf', 'citer.pdf', 'Citing Paper');
        INSERT INTO document_authors (document_id, position, first_name, last_name)
        VALUES ('pub', 0, 'J.', 'Starck');
        INSERT INTO documents_fts (id, title, authors, abstract_text, fulltext_content, tags)
        VALUES ('pub', 'Wavelets on Sphere', 'J. Starck', '', '', '[]'),
               ('pre', 'Wavelets on Sphere', '', 'Preprint abstract', '', '[]');
        INSERT INTO references_graph (id, source_document_id, raw_citation, resolved_document_id)
        VALUES ('r1', 'citer', 'Starck 2006', 'pre'),
               ('r2', 'pre', 'Self-like', 'pub');
    )sql");
    insert_chunk(db.get(), "pre", 0, "gemini-embedding-2", {1.0f, 0.0f, 0.0f, 0.0f});
    db.reset();

    const std::vector<mouse::MergeFileSpec> final_files{
        {QString::fromStdString(jrn_str), QStringLiteral("Journal")},
        {QString::fromStdString(pre_str), QStringLiteral("Preprint")},
    };
    const auto merge_res = mouse::Database::merge_documents(db_path, "pub", {"pre"}, final_files);
    assert(merge_res.has_value());

    auto opened = mouse::Database::open_readonly(db_path);
    assert(opened.has_value());

    const auto pub_det = opened->get_paper_details("pub");
    assert(pub_det.has_value() && pub_det->has_value());
    assert((*pub_det)->arxiv_id == QStringLiteral("astro-ph/0509883v1"));
    assert((*pub_det)->abstract_text == QStringLiteral("Preprint abstract"));
    assert((*pub_det)->has_embedding);
    assert((*pub_det)->in_library_cited_by_count == 1);
    assert((*pub_det)->in_library_references_count == 0);  // self-loop cleared!

    const auto pre_det = opened->get_paper_details("pre");
    assert(pre_det.has_value() && !pre_det->has_value());

    const auto files = opened->get_paper_files("pub");
    assert(files.size() == 2);
    assert(files[0].role == QStringLiteral("Journal"));
    assert(files[1].role == QStringLiteral("Preprint"));

    // Verify secondary removed from FTS and duplicate_paths cleaned of jrn_str
    sqlite3* ro = nullptr;
    assert(sqlite3_open_v2(db_path.c_str(), &ro, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK);
    mouse::SqlitePtr ro_guard(ro);
    sqlite3_stmt* st = nullptr;
    assert(sqlite3_prepare_v2(ro, "SELECT COUNT(*) FROM documents_fts WHERE id = 'pre'", -1, &st,
                              nullptr) == SQLITE_OK);
    mouse::StmtPtr g_st(st);
    assert(sqlite3_step(st) == SQLITE_ROW && sqlite3_column_int(st, 0) == 0);

    sqlite3_stmt* st2 = nullptr;
    assert(sqlite3_prepare_v2(ro, "SELECT duplicate_paths FROM documents WHERE id = 'pub'", -1,
                              &st2, nullptr) == SQLITE_OK);
    mouse::StmtPtr g_st2(st2);
    assert(sqlite3_step(st2) == SQLITE_ROW);
    const std::string dups_out(reinterpret_cast<const char*>(sqlite3_column_text(st2, 0)));
    assert(dups_out == "[\"/tmp/extra_dup.pdf\"]");
}

}  // namespace

int main() {
    test_search_fields_label();
    test_exact_word_match();
    test_parse_search_terms();
    test_build_fts_query();
    test_parse_search_input();
    test_open_missing_db();
    test_classify_enrichment_status();
    test_list_and_search_wal_db();
    test_mean_centered_anisotropic_similarity();
    test_doi_and_crossref_writes();
    test_manual_metadata_edit();
    test_snippets_phrase_and_close_occurrences();
    test_reference_coalescing_and_batch_doi_update();
    test_arxiv_id_update_preserves_doi();
    test_document_chunks_embeddings();
    test_get_paper_files_roles_and_dedupe();
    test_merge_documents();
    std::cout << "All mouse_qt_tests passed.\n";
    return 0;
}
