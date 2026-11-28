#include "database.hpp"

#include <array>
#include <cassert>
#include <chrono>
#include <cmath>
#include <filesystem>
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
            publisher TEXT,
            doi TEXT,
            arxiv_id TEXT,
            abstract_text TEXT,
            fulltext_content TEXT,
            pdftotext_content TEXT,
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
        CREATE TABLE references_graph (
            id TEXT NOT NULL,
            source_document_id TEXT NOT NULL,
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
                               publisher, doi, arxiv_id, abstract_text, fulltext_content, pdftotext_content,
                               file_size_bytes, document_type)
        VALUES
            ('doc1', '/tmp/a.pdf', 'a.pdf', 'AlphaTitleOnly Migration', 1, '2022-05-01', 2022, 'Geophysics', '',
             'SEG', '10.1190/geo2022-0001', '2205.00001',
             'AbstractOnlyKeyword reflection study', 'FulltextOnlyKeyword appendix derivation', 'FulltextOnlyKeyword',
             2097152, 'journal-article'),
            ('doc2', '/tmp/b.pdf', 'b.pdf', 'Beta Migrating Solver', 0, '2025-01-10', 2025, 'International Conference', 'ICML',
             NULL, NULL, NULL,
             'Optimization methods', 'Gradient descent steps', 'Gradient descent steps',
             102400, 'proceedings-article'),
            ('doc3', '/tmp/c.pdf', 'c.pdf', 'Full Waveform Inversion', 0, NULL, 2024, 'IEEE', '',
             NULL, NULL, NULL,
             '', '', '', 0, 'document'),
            ('doc4', '/tmp/d.pdf', 'd.pdf', 'Full Waveforms Study', 0, NULL, NULL, NULL, NULL,
             NULL, NULL, NULL,
             NULL, NULL, NULL, 0, 'document');

        INSERT INTO document_authors (document_id, position, first_name, last_name)
        VALUES
            ('doc1', 1, 'Wei', 'Chan'),
            ('doc1', 0, 'John', 'Smith'),
            ('doc2', 0, 'Wei', 'Chang'),
            ('doc3', 0, 'Ada', 'Lovelace');

        INSERT INTO document_keywords (document_id, keyword)
        VALUES
            ('doc1', 'seismic'),
            ('doc1', 'migration');

        INSERT INTO references_graph (id, source_document_id, resolved_document_id)
        VALUES
            ('doc1:r1', 'doc1', 'doc2'),
            ('doc1:r2', 'doc1', 'doc2'),
            ('doc1:r3', 'doc1', NULL),
            ('doc1:r4', 'doc1', 'external_only_id');

        INSERT INTO documents_fts (id, title, authors, abstract_text, fulltext_content, tags)
        VALUES
            ('doc1', 'AlphaTitleOnly Migration', 'Smith et al.', 'AbstractOnlyKeyword reflection study',
             'FulltextOnlyKeyword appendix derivation', ''),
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
    assert((*d1)->in_library_cited_by_count == 0);
    assert((*d1)->has_embedding);

    const auto missing = opened->get_paper_details("nonexistent_id");
    assert(missing.has_value() && !missing->has_value());

    // Citation graph lookup in library (deduplicated)
    const auto refs_doc1 = opened->find_references_in_library("doc1");
    assert(refs_doc1.has_value());
    assert(refs_doc1->size() == 1);
    assert((*refs_doc1)[0].id == "doc2");

    const auto cited_doc2 = opened->find_cited_by_in_library("doc2");
    assert(cited_doc2.has_value());
    assert(cited_doc2->size() == 1);
    assert((*cited_doc2)[0].id == "doc1");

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

    // Un-embedded paper falls back to FTS5 title similarity
    const auto sim_doc4 = opened->find_similar("doc4");
    assert(sim_doc4.has_value());
    assert(!sim_doc4->used_embeddings);
    assert(!sim_doc4->papers.empty());
    assert(sim_doc4->papers[0].id == "doc3");
}

}  // namespace

int main() {
    test_search_fields_label();
    test_exact_word_match();
    test_parse_search_terms();
    test_build_fts_query();
    test_parse_search_input();
    test_open_missing_db();
    test_list_and_search_wal_db();
    std::cout << "All mouse_qt_tests passed.\n";
    return 0;
}
