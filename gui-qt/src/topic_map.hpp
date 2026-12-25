#pragma once

#include <QString>
#include <QStringList>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <utility>
#include <vector>

namespace mouse {

/// Input document record with optional 2D projection and chunk/document embeddings.
struct TopicMapInputDoc {
    QString id;
    QString title;
    QString authors_display;
    std::optional<int> year;
    QString venue;
    QString file_path;
    QString abstract_text;
    std::vector<QString> keywords;
    double x = 0.0;
    double y = 0.0;
    bool has_projection = false;
    std::vector<std::vector<float>> chunk_embeddings;
};

/// Tuning parameters for overlapping semantic grouping and map computation.
struct TopicGroupingParams {
    int num_groups = 10;
    bool auto_num_groups = false;
    double overlap_ratio = 0.80;
    int max_groups_per_doc = 3;
    int max_kmeans_iters = 25;
    double min_secondary_score = 0.15;
};

/// Auto-named semantic topic group with 2D label anchor coordinates.
struct TopicGroup {
    int id = 0;
    QString label;
    QStringList top_terms;
    int primary_count = 0;
    int total_count = 0;
    double centroid_x = 0.0;
    double centroid_y = 0.0;
};

/// Projected 2D point for a paper, including all groups it belongs to (sorted by score desc).
struct TopicMapPoint {
    QString doc_id;
    QString title;
    QString authors;
    std::optional<int> year;
    QString venue;
    QString file_path;
    double x = 0.0;
    double y = 0.0;
    std::vector<std::pair<int, float>> groups;

    [[nodiscard]] int primary_group() const noexcept {
        return groups.empty() ? -1 : groups.front().first;
    }

    [[nodiscard]] bool belongs_to_group(int group_id) const noexcept {
        for (const auto& [gid, score] : groups) {
            (void)score;
            if (gid == group_id) {
                return true;
            }
        }
        return false;
    }
};

/// Complete computed topic map payload for rendering in `TopicMapCanvas`.
struct TopicMapData {
    std::vector<TopicGroup> groups;
    std::vector<TopicMapPoint> points;
    int chosen_num_groups = 0;
    int multi_group_doc_count = 0;
    int unembedded_count = 0;
    bool used_db_projections = false;
    double min_x = -1.0;
    double max_x = 1.0;
    double min_y = -1.0;
    double max_y = 1.0;
};

/// Computes overlapping semantic topic groups, automatic c-TF-IDF labels, and 2D coordinates.
[[nodiscard]] TopicMapData compute_topic_map(
    const std::vector<TopicMapInputDoc>& inputs,
    const TopicGroupingParams& params = {});

/// Returns `~/.mouse/cache/topic_map_cache.json`.
[[nodiscard]] std::filesystem::path default_topic_map_cache_path();

/// Computes a deterministic fingerprint covering doc IDs, projections, and grouping params.
[[nodiscard]] std::uint64_t topic_map_inputs_fingerprint(
    const std::vector<TopicMapInputDoc>& inputs,
    const TopicGroupingParams& params);

/// Loads cached TopicMapData if the file exists, parses cleanly, and matches `expected_fingerprint`.
[[nodiscard]] std::optional<TopicMapData> load_topic_map_cache(
    const std::filesystem::path& path,
    std::uint64_t expected_fingerprint);

/// Persists TopicMapData atomically alongside its fingerprint.
bool save_topic_map_cache(const std::filesystem::path& path,
                          std::uint64_t fingerprint,
                          const TopicMapData& data);

}  // namespace mouse
