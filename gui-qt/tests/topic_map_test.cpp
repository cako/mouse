#ifdef NDEBUG
#undef NDEBUG
#endif

#include "database.hpp"
#include "topic_map.hpp"

#include <cassert>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <sqlite3.h>
#include <string>
#include <unordered_set>
#include <vector>

namespace {

struct TempDir {
    std::filesystem::path path;

    TempDir() {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = std::filesystem::temp_directory_path() /
               ("mouse_qt_topic_map_test_" + std::to_string(stamp));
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

std::vector<float> make_basis_vec(std::size_t dims, std::size_t primary_axis, float jitter = 0.0f) {
    std::vector<float> v(dims, 0.0f);
    v[primary_axis % dims] = 1.0f;
    v[(primary_axis + 1) % dims] = jitter;
    return v;
}

mouse::TopicMapInputDoc make_doc(const QString& id,
                                 const QString& title,
                                 const std::vector<QString>& keywords,
                                 double x,
                                 double y,
                                 bool has_proj,
                                 std::vector<std::vector<float>> chunks) {
    mouse::TopicMapInputDoc d;
    d.id = id;
    d.title = title;
    d.authors_display = QStringLiteral("Author");
    d.year = 2024;
    d.venue = QStringLiteral("Geophysics");
    d.keywords = keywords;
    d.x = x;
    d.y = y;
    d.has_projection = has_proj;
    d.chunk_embeddings = std::move(chunks);
    return d;
}

void test_synthetic_multi_group_and_labels() {
    constexpr std::size_t kDims = 16;
    std::vector<mouse::TopicMapInputDoc> inputs;

    // Cluster 0: Seismic Inversion (axis 0)
    for (int i = 0; i < 6; ++i) {
        inputs.push_back(make_doc(
            QStringLiteral("c0_%1").arg(i),
            QStringLiteral("Full Waveform Inversion of Elastic Seismic Data"),
            {QStringLiteral("waveform inversion"), QStringLiteral("seismic tomography")},
            -500.0 + i * 10.0, -200.0 + i * 5.0, true,
            {make_basis_vec(kDims, 0, 0.04f * static_cast<float>(i))}));
    }

    // Cluster 1: Neural Networks (axis 4)
    for (int i = 0; i < 6; ++i) {
        inputs.push_back(make_doc(
            QStringLiteral("c1_%1").arg(i),
            QStringLiteral("Deep Neural Operator Learning for Partial Differential Equations"),
            {QStringLiteral("neural operator"), QStringLiteral("deep learning")},
            500.0 + i * 10.0, -150.0 + i * 5.0, true,
            {make_basis_vec(kDims, 4, 0.04f * static_cast<float>(i))}));
    }

    // Cluster 2: Marchenko Imaging (axis 8)
    for (int i = 0; i < 6; ++i) {
        inputs.push_back(make_doc(
            QStringLiteral("c2_%1").arg(i),
            QStringLiteral("Marchenko Redatuming and Green Function Retrieval"),
            {QStringLiteral("marchenko"), QStringLiteral("redatuming")},
            0.0 + i * 10.0, 500.0 + i * 5.0, true,
            {make_basis_vec(kDims, 8, 0.04f * static_cast<float>(i))}));
    }

    // 2 bridge documents with one chunk in axis 0 and one chunk in axis 4
    inputs.push_back(make_doc(
        QStringLiteral("bridge_01"),
        QStringLiteral("Physics Informed Neural Networks for Seismic Waveform Inversion"),
        {QStringLiteral("waveform inversion"), QStringLiteral("neural operator")},
        0.0, -175.0, true,
        {make_basis_vec(kDims, 0, 0.01f), make_basis_vec(kDims, 4, 0.01f)}));

    inputs.push_back(make_doc(
        QStringLiteral("bridge_02"),
        QStringLiteral("Deep Learning Assisted Marchenko Imaging"),
        {QStringLiteral("marchenko"), QStringLiteral("deep learning")},
        250.0, 175.0, true,
        {make_basis_vec(kDims, 4, 0.01f), make_basis_vec(kDims, 8, 0.01f)}));

    mouse::TopicGroupingParams params;
    params.num_groups = 3;
    params.overlap_ratio = 0.70;
    params.max_groups_per_doc = 3;
    params.min_secondary_score = 0.10;

    const mouse::TopicMapData map = mouse::compute_topic_map(inputs, params);
    assert(map.groups.size() == 3);
    assert(map.points.size() == 20);
    assert(map.used_db_projections);
    assert(map.multi_group_doc_count >= 2);

    std::unordered_set<std::string> labels;
    for (const auto& grp : map.groups) {
        assert(!grp.label.isEmpty());
        assert(grp.total_count >= 6);
        labels.insert(grp.label.toUtf8().toStdString());
    }
    assert(labels.size() == 3);

    int bridge_hits = 0;
    for (const auto& pt : map.points) {
        if (pt.doc_id.startsWith(QStringLiteral("bridge_"))) {
            assert(pt.groups.size() >= 2);
            ++bridge_hits;
        }
    }
    assert(bridge_hits == 2);
}

void test_overlap_monotonicity_and_pca_fallback() {
    constexpr std::size_t kDims = 12;
    std::vector<mouse::TopicMapInputDoc> inputs;
    for (int i = 0; i < 9; ++i) {
        const std::size_t axis = static_cast<std::size_t>((i / 3) * 4);
        inputs.push_back(make_doc(
            QStringLiteral("doc_%1").arg(i),
            QStringLiteral("Topic %1 Paper %2").arg(axis).arg(i),
            {}, 0.0, 0.0, false,
            {make_basis_vec(kDims, axis, 0.03f * static_cast<float>(i % 3))}));
    }
    // Mixed doc
    inputs.push_back(make_doc(
        QStringLiteral("doc_mix"),
        QStringLiteral("Mixed Bridge Paper"),
        {}, 0.0, 0.0, false,
        {make_basis_vec(kDims, 0), make_basis_vec(kDims, 4)}));

    mouse::TopicGroupingParams strict;
    strict.num_groups = 3;
    strict.overlap_ratio = 1.0;
    const auto res_strict = mouse::compute_topic_map(inputs, strict);
    assert(!res_strict.used_db_projections);
    assert(res_strict.multi_group_doc_count == 0);

    double min_x = 1e9, max_x = -1e9;
    for (const auto& pt : res_strict.points) {
        assert(std::isfinite(pt.x) && std::isfinite(pt.y));
        min_x = std::min(min_x, pt.x);
        max_x = std::max(max_x, pt.x);
    }
    assert(max_x - min_x > 10.0);

    mouse::TopicGroupingParams mid = strict;
    mid.overlap_ratio = 0.85;
    mid.min_secondary_score = 0.10;
    const auto res_mid = mouse::compute_topic_map(inputs, mid);

    mouse::TopicGroupingParams loose = strict;
    loose.overlap_ratio = 0.65;
    loose.min_secondary_score = 0.10;
    const auto res_loose = mouse::compute_topic_map(inputs, loose);

    assert(res_loose.multi_group_doc_count >= res_mid.multi_group_doc_count);
    assert(res_loose.multi_group_doc_count >= 1);
}

void test_sqlite_load_topic_map_inputs_roundtrip() {
    TempDir tmp;
    const std::filesystem::path db_path = tmp.path / "topic_map.db";

    sqlite3* raw = nullptr;
    assert(sqlite3_open(db_path.string().c_str(), &raw) == SQLITE_OK);

    exec_sql(raw, R"sql(
        CREATE TABLE documents (
            id TEXT PRIMARY KEY,
            file_path TEXT NOT NULL,
            file_name TEXT NOT NULL,
            title TEXT NOT NULL,
            has_et_al INTEGER NOT NULL DEFAULT 0,
            year INTEGER,
            venue TEXT,
            venue_short TEXT,
            abstract_text TEXT
        );
        CREATE TABLE document_authors (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            document_id TEXT NOT NULL,
            first_name TEXT,
            last_name TEXT,
            position INTEGER NOT NULL DEFAULT 0
        );
        CREATE TABLE document_keywords (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            document_id TEXT NOT NULL,
            keyword TEXT NOT NULL
        );
        CREATE TABLE document_projections (
            document_id TEXT PRIMARY KEY,
            x REAL NOT NULL,
            y REAL NOT NULL,
            cluster INTEGER DEFAULT 0
        );
        CREATE TABLE document_chunks (
            document_id TEXT NOT NULL,
            chunk_idx INTEGER NOT NULL,
            chunk_text TEXT NOT NULL,
            embedding BLOB NOT NULL,
            model TEXT NOT NULL,
            PRIMARY KEY (document_id, chunk_idx)
        );
    )sql");

    exec_sql(raw, R"sql(
        INSERT INTO documents (id, file_path, file_name, title, year, venue, abstract_text) VALUES
            ('d1', '/tmp/1.pdf', '1.pdf', 'Seismic Migration Imaging', 2020, 'Geophysics', 'Reverse time migration study.'),
            ('d2', '/tmp/2.pdf', '2.pdf', 'Neural Network Inversion', 2022, 'TGRS', 'Deep neural network inversion.'),
            ('d3', '/tmp/3.pdf', '3.pdf', 'Migration with Neural Networks', 2024, 'Geophysics', 'Combining migration and neural networks.');
        INSERT INTO document_authors (document_id, first_name, last_name, position) VALUES
            ('d1', 'Alice', 'Smith', 0),
            ('d2', 'Bob', 'Jones', 0),
            ('d3', 'Carol', 'Lee', 0);
        INSERT INTO document_keywords (document_id, keyword) VALUES
            ('d1', 'migration'),
            ('d2', 'neural network'),
            ('d3', 'migration');
        INSERT INTO document_projections (document_id, x, y, cluster) VALUES
            ('d1', -120.0, 40.0, 0),
            ('d2', 140.0, -60.0, 1);
    )sql");

    auto insert_chunk = [&](const char* doc_id, int idx, const std::vector<float>& vec) {
        sqlite3_stmt* stmt = nullptr;
        assert(sqlite3_prepare_v2(
                   raw,
                   "INSERT INTO document_chunks (document_id, chunk_idx, chunk_text, embedding, model) "
                   "VALUES (?1, ?2, 'chunk', ?3, 'gemini-embedding-2')",
                   -1, &stmt, nullptr) == SQLITE_OK);
        mouse::StmtPtr guard(stmt);
        assert(sqlite3_bind_text(stmt, 1, doc_id, -1, SQLITE_TRANSIENT) == SQLITE_OK);
        assert(sqlite3_bind_int(stmt, 2, idx) == SQLITE_OK);
        assert(sqlite3_bind_blob(stmt, 3, vec.data(),
                                 static_cast<int>(vec.size() * sizeof(float)),
                                 SQLITE_TRANSIENT) == SQLITE_OK);
        assert(sqlite3_step(stmt) == SQLITE_DONE);
    };

    insert_chunk("d1", 0, {1.0f, 0.0f, 0.0f, 0.0f});
    insert_chunk("d2", 0, {0.0f, 1.0f, 0.0f, 0.0f});
    insert_chunk("d3", 0, {1.0f, 0.0f, 0.0f, 0.0f});
    insert_chunk("d3", 1, {0.0f, 1.0f, 0.0f, 0.0f});

    sqlite3_close(raw);

    auto db_res = mouse::Database::open_readonly(db_path);
    assert(db_res.has_value());
    assert(db_res->schema_caps().has_document_projections);

    auto inputs_res = db_res->load_topic_map_inputs();
    assert(inputs_res.has_value());
    assert(inputs_res->size() == 3);

    mouse::TopicGroupingParams params;
    params.num_groups = 2;
    params.overlap_ratio = 0.70;
    params.min_secondary_score = 0.10;
    const auto map = mouse::compute_topic_map(*inputs_res, params);
    assert(map.points.size() == 3);
    assert(map.groups.size() == 2);
    assert(map.used_db_projections);
    assert(map.multi_group_doc_count >= 1);
}

void test_auto_num_groups_selects_true_clusters() {
    // Construct 4 well-separated orthogonal clusters (6 docs each -> 24 docs total).
    std::vector<mouse::TopicMapInputDoc> docs;
    for (int c = 0; c < 4; ++c) {
        for (int j = 0; j < 6; ++j) {
            mouse::TopicMapInputDoc d;
            d.id = QStringLiteral("auto_%1_%2").arg(c).arg(j);
            d.title = QStringLiteral("Cluster %1 Paper %2").arg(c).arg(j);
            std::vector<float> vec(4, 0.0f);
            vec[static_cast<std::size_t>(c)] = 1.0f;
            // Small deterministic jitter within each cluster
            vec[static_cast<std::size_t>((c + 1) % 4)] = 0.03f * static_cast<float>(j);
            d.chunk_embeddings.push_back(std::move(vec));
            docs.push_back(std::move(d));
        }
    }

    mouse::TopicGroupingParams params;
    params.auto_num_groups = true;
    const auto map = mouse::compute_topic_map(docs, params);
    assert(map.chosen_num_groups == 4);
    assert(map.groups.size() == 4);
    assert(map.points.size() == 24);
}

}  // namespace

int main() {
    test_synthetic_multi_group_and_labels();
    test_overlap_monotonicity_and_pca_fallback();
    test_sqlite_load_topic_map_inputs_roundtrip();
    test_auto_num_groups_selects_true_clusters();
    std::cout << "All mouse_qt_topic_map_tests passed.\n";
    return 0;
}
