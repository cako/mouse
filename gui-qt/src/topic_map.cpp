#include "topic_map.hpp"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <numeric>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace mouse {

namespace {

[[nodiscard]] bool l2_normalize_inplace(std::vector<float>& vec) {
    double sum_sq = 0.0;
    for (float v : vec) {
        const double dv = static_cast<double>(v);
        sum_sq += dv * dv;
    }
    const double norm = std::sqrt(sum_sq);
    if (norm <= 1e-12) {
        return false;
    }
    const float inv = static_cast<float>(1.0 / norm);
    for (float& v : vec) {
        v *= inv;
    }
    return true;
}

[[nodiscard]] float dot_product(const std::vector<float>& a, const std::vector<float>& b) {
    const std::size_t n = std::min(a.size(), b.size());
    float acc = 0.0f;
    for (std::size_t i = 0; i < n; ++i) {
        acc += a[i] * b[i];
    }
    return acc;
}

[[nodiscard]] const std::unordered_set<std::string>& stop_words() {
    static const std::unordered_set<std::string> kStop = {
        "the",         "and",          "for",         "with",        "from",        "that",
        "this",        "are",          "was",         "were",        "been",        "being",
        "have",        "has",          "had",         "can",         "could",       "may",
        "might",       "will",         "would",       "should",      "not",         "but",
        "into",        "over",         "under",       "between",     "through",     "within",
        "without",     "across",       "among",       "about",       "above",       "below",
        "during",      "before",       "after",       "while",       "where",       "when",
        "which",       "who",          "whose",       "what",        "how",         "than",
        "then",        "also",         "such",        "each",        "other",       "more",
        "most",        "some",         "many",        "both",        "all",         "any",
        "only",        "very",         "well",        "their",       "there",       "these",
        "those",       "them",         "they",        "its",         "our",         "out",
        "use",         "used",         "using",       "based",       "via",         "due",
        "per",         "one",          "two",         "three",       "four",        "five",
        "first",       "second",       "third",       "new",         "novel",       "high",
        "low",         "large",        "small",       "multi",       "non",         "sub",
        "pre",         "post",         "paper",       "study",       "studies",     "work",
        "works",       "method",       "methods",     "methodology", "approach",    "approaches",
        "technique",   "techniques",   "algorithm",   "algorithms",  "analysis",    "analyses",
        "result",      "results",      "finding",     "findings",    "show",        "shows",
        "shown",       "present",      "presents",    "presented",   "propose",     "proposes",
        "proposed",    "develop",      "developed",   "demonstrate", "demonstrates","evaluate",
        "evaluated",   "evaluation",   "model",       "models",      "modeling",    "modelling",
        "data",        "dataset",      "datasets",    "system",      "systems",     "problem",
        "problems",    "application",  "applications","effect",      "effects",     "case",
        "cases",       "example",      "examples",    "compare",     "compared",    "comparison",
        "performance", "improved",     "improve",     "improvement", "provide",     "provides",
        "different",   "various",      "several",     "important",   "significant", "recent",
        "existing",    "standard",     "general",     "simple",      "efficient",   "accurate",
        "accuracy",    "framework",    "structure",   "process",     "processes",   "function",
        "functions",   "properties",   "property",    "feature",     "features",    "parameter",
        "parameters",  "value",        "values",      "number",      "time",        "space",
        "state",       "order",        "form",        "set",         "given",       "well-known",
        "abstract",    "introduction", "conclusion",  "figure",      "table",       "section",
    };
    return kStop;
}

[[nodiscard]] std::vector<std::string> tokenize_text(const QString& text) {
    const std::string utf8 = text.toLower().toUtf8().toStdString();
    std::vector<std::string> tokens;
    std::string cur;

    auto flush = [&]() {
        while (!cur.empty() && cur.front() == '-') {
            cur.erase(cur.begin());
        }
        while (!cur.empty() && cur.back() == '-') {
            cur.pop_back();
        }
        if (cur.size() >= 3) {
            bool has_alpha = false;
            for (unsigned char ch : cur) {
                if (ch >= 'a' && ch <= 'z') {
                    has_alpha = true;
                    break;
                }
            }
            if (has_alpha && !stop_words().contains(cur)) {
                tokens.push_back(cur);
            }
        }
        cur.clear();
    };

    for (unsigned char ch : utf8) {
        const bool is_alnum = (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9');
        if (is_alnum || ch == '-') {
            cur.push_back(static_cast<char>(ch));
        } else {
            flush();
        }
    }
    flush();
    return tokens;
}

void accumulate_weighted_terms(const QString& text,
                               double base_weight,
                               std::unordered_map<std::string, double>& out_terms) {
    const std::vector<std::string> unigrams = tokenize_text(text);
    for (std::size_t i = 0; i < unigrams.size(); ++i) {
        out_terms[unigrams[i]] += base_weight;
        if (i + 1 < unigrams.size()) {
            const std::string bigram = unigrams[i] + " " + unigrams[i + 1];
            out_terms[bigram] += base_weight * 1.15;
        }
    }
}

[[nodiscard]] QString title_case_term(const std::string& term) {
    QString raw = QString::fromUtf8(term.data(), static_cast<int>(term.size()));
    QStringList words = raw.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    for (QString& w : words) {
        if (w.size() <= 4) {
            bool all_ascii_short = true;
            for (QChar c : w) {
                if (!c.isLetter()) {
                    all_ascii_short = false;
                    break;
                }
            }
            if (all_ascii_short &&
                (w == QStringLiteral("fwi") || w == QStringLiteral("adc") ||
                 w == QStringLiteral("pinn") || w == QStringLiteral("cnn") ||
                 w == QStringLiteral("gan") || w == QStringLiteral("mcmc") ||
                 w == QStringLiteral("gpr") || w == QStringLiteral("avc") ||
                 w == QStringLiteral("rtm") || w == QStringLiteral("svd") ||
                 w == QStringLiteral("gpu") || w == QStringLiteral("3d") ||
                 w == QStringLiteral("2d"))) {
                w = w.toUpper();
                continue;
            }
        }
        if (!w.isEmpty()) {
            w[0] = w[0].toUpper();
        }
    }
    return words.join(QLatin1Char(' '));
}

[[nodiscard]] bool terms_overlap(const std::string& a, const std::string& b) {
    if (a == b) {
        return true;
    }
    const auto a_pos = a.find(' ');
    const auto b_pos = b.find(' ');
    if (a_pos == std::string::npos && b_pos != std::string::npos) {
        return b.substr(0, b_pos) == a || b.substr(b_pos + 1) == a;
    }
    if (b_pos == std::string::npos && a_pos != std::string::npos) {
        return a.substr(0, a_pos) == b || a.substr(a_pos + 1) == b;
    }
    if (a_pos != std::string::npos && b_pos != std::string::npos) {
        const std::string a1 = a.substr(0, a_pos);
        const std::string a2 = a.substr(a_pos + 1);
        const std::string b1 = b.substr(0, b_pos);
        const std::string b2 = b.substr(b_pos + 1);
        return a1 == b1 || a1 == b2 || a2 == b1 || a2 == b2;
    }
    return false;
}

[[nodiscard]] std::vector<std::pair<double, double>> compute_pca_2d(
    const std::vector<std::vector<float>>& vectors,
    std::size_t dims) {
    const std::size_t n = vectors.size();
    std::vector<std::pair<double, double>> coords(n, {0.0, 0.0});
    if (n == 0 || dims == 0) {
        return coords;
    }
    if (n == 1) {
        return coords;
    }

    // Power iteration for top-2 principal directions of X^T X
    auto compute_pc = [&](const std::vector<double>* ortho_axis, int seed_offset) {
        std::vector<double> axis(dims, 0.0);
        for (std::size_t k = 0; k < dims; ++k) {
            axis[k] = std::sin(static_cast<double>(k + 1) * (1.13 + 0.37 * seed_offset) + 0.5);
        }
        if (ortho_axis != nullptr) {
            double proj = 0.0;
            for (std::size_t k = 0; k < dims; ++k) {
                proj += axis[k] * (*ortho_axis)[k];
            }
            for (std::size_t k = 0; k < dims; ++k) {
                axis[k] -= proj * (*ortho_axis)[k];
            }
        }
        double norm_sq = 0.0;
        for (double v : axis) {
            norm_sq += v * v;
        }
        if (norm_sq > 1e-18) {
            const double inv = 1.0 / std::sqrt(norm_sq);
            for (double& v : axis) {
                v *= inv;
            }
        }

        std::vector<double> next_axis(dims, 0.0);
        for (int iter = 0; iter < 18; ++iter) {
            std::fill(next_axis.begin(), next_axis.end(), 0.0);
            for (std::size_t i = 0; i < n; ++i) {
                double dot = 0.0;
                const float* vp = vectors[i].data();
                for (std::size_t k = 0; k < dims; ++k) {
                    dot += static_cast<double>(vp[k]) * axis[k];
                }
                for (std::size_t k = 0; k < dims; ++k) {
                    next_axis[k] += dot * static_cast<double>(vp[k]);
                }
            }
            if (ortho_axis != nullptr) {
                double proj = 0.0;
                for (std::size_t k = 0; k < dims; ++k) {
                    proj += next_axis[k] * (*ortho_axis)[k];
                }
                for (std::size_t k = 0; k < dims; ++k) {
                    next_axis[k] -= proj * (*ortho_axis)[k];
                }
            }
            double nsq = 0.0;
            for (double v : next_axis) {
                nsq += v * v;
            }
            if (nsq <= 1e-18) {
                break;
            }
            const double inv = 1.0 / std::sqrt(nsq);
            for (double& v : next_axis) {
                v *= inv;
            }
            axis.swap(next_axis);
        }
        return axis;
    };

    const std::vector<double> pc1 = compute_pc(nullptr, 0);
    const std::vector<double> pc2 = compute_pc(&pc1, 1);

    double min_x = std::numeric_limits<double>::infinity();
    double max_x = -std::numeric_limits<double>::infinity();
    double min_y = std::numeric_limits<double>::infinity();
    double max_y = -std::numeric_limits<double>::infinity();

    for (std::size_t i = 0; i < n; ++i) {
        double px = 0.0;
        double py = 0.0;
        const float* vp = vectors[i].data();
        for (std::size_t k = 0; k < dims; ++k) {
            const double val = static_cast<double>(vp[k]);
            px += val * pc1[k];
            py += val * pc2[k];
        }
        coords[i] = {px, py};
        min_x = std::min(min_x, px);
        max_x = std::max(max_x, px);
        min_y = std::min(min_y, py);
        max_y = std::max(max_y, py);
    }

    const double span_x = std::max(1e-9, max_x - min_x);
    const double span_y = std::max(1e-9, max_y - min_y);
    const double mid_x = 0.5 * (min_x + max_x);
    const double mid_y = 0.5 * (min_y + max_y);
    const double scale = 1800.0 / std::max(span_x, span_y);

    for (auto& pt : coords) {
        pt.first = (pt.first - mid_x) * scale;
        pt.second = (pt.second - mid_y) * scale;
    }
    return coords;
}

[[nodiscard]] double median_value(std::vector<double>& vals) {
    if (vals.empty()) {
        return 0.0;
    }
    const std::size_t mid = vals.size() / 2;
    std::nth_element(vals.begin(), vals.begin() + static_cast<std::ptrdiff_t>(mid), vals.end());
    double res = vals[mid];
    if ((vals.size() % 2) == 0) {
        const auto max_lower =
            std::max_element(vals.begin(), vals.begin() + static_cast<std::ptrdiff_t>(mid));
        res = 0.5 * (res + *max_lower);
    }
    return res;
}

}  // namespace

TopicMapData compute_topic_map(const std::vector<TopicMapInputDoc>& inputs,
                               const TopicGroupingParams& params) {
    TopicMapData out;
    if (inputs.empty()) {
        return out;
    }

    // 1. Determine dominant embedding dimension across all provided chunks
    std::unordered_map<std::size_t, std::size_t> dim_counts;
    for (const TopicMapInputDoc& doc : inputs) {
        for (const auto& vec : doc.chunk_embeddings) {
            if (!vec.empty()) {
                dim_counts[vec.size()] += 1;
            }
        }
    }

    std::size_t dims = 0;
    std::size_t best_dim_count = 0;
    for (const auto& [d, cnt] : dim_counts) {
        if (cnt > best_dim_count || (cnt == best_dim_count && d > dims)) {
            dims = d;
            best_dim_count = cnt;
        }
    }

    if (dims == 0) {
        out.unembedded_count = static_cast<int>(inputs.size());
        return out;
    }

    struct EmbeddedDoc {
        std::size_t input_idx = 0;
        std::vector<std::vector<float>> chunks;
        std::vector<float> doc_vec;
        double x = 0.0;
        double y = 0.0;
        bool has_projection = false;
    };

    std::vector<EmbeddedDoc> docs;
    docs.reserve(inputs.size());

    for (std::size_t i = 0; i < inputs.size(); ++i) {
        const TopicMapInputDoc& in = inputs[i];
        std::vector<std::vector<float>> valid_chunks;
        for (const auto& raw_vec : in.chunk_embeddings) {
            if (raw_vec.size() != dims) {
                continue;
            }
            std::vector<float> norm_vec = raw_vec;
            if (l2_normalize_inplace(norm_vec)) {
                valid_chunks.push_back(std::move(norm_vec));
            }
        }
        if (valid_chunks.empty()) {
            ++out.unembedded_count;
            continue;
        }
        EmbeddedDoc ed;
        ed.input_idx = i;
        ed.chunks = std::move(valid_chunks);
        ed.x = in.x;
        ed.y = in.y;
        ed.has_projection = in.has_projection && std::isfinite(in.x) && std::isfinite(in.y);
        docs.push_back(std::move(ed));
    }

    const std::size_t n = docs.size();
    if (n == 0) {
        return out;
    }

    // Sort deterministically by document ID so clustering and colors are reproducible
    std::sort(docs.begin(), docs.end(), [&](const EmbeddedDoc& a, const EmbeddedDoc& b) {
        return inputs[a.input_idx].id < inputs[b.input_idx].id;
    });

    // 2. Mean-center chunk vectors when corpus is large enough (>= 10 docs) to mitigate anisotropy
    if (n >= 10) {
        std::vector<double> corpus_mean(dims, 0.0);
        std::size_t total_chunks = 0;
        for (const EmbeddedDoc& ed : docs) {
            for (const auto& c : ed.chunks) {
                for (std::size_t k = 0; k < dims; ++k) {
                    corpus_mean[k] += static_cast<double>(c[k]);
                }
                ++total_chunks;
            }
        }
        if (total_chunks > 0) {
            const double inv_total = 1.0 / static_cast<double>(total_chunks);
            for (double& m : corpus_mean) {
                m *= inv_total;
            }
            for (EmbeddedDoc& ed : docs) {
                std::vector<std::vector<float>> centered;
                centered.reserve(ed.chunks.size());
                for (const auto& c : ed.chunks) {
                    std::vector<float> cv(dims);
                    for (std::size_t k = 0; k < dims; ++k) {
                        cv[k] = static_cast<float>(static_cast<double>(c[k]) - corpus_mean[k]);
                    }
                    if (l2_normalize_inplace(cv)) {
                        centered.push_back(std::move(cv));
                    }
                }
                if (!centered.empty()) {
                    ed.chunks = std::move(centered);
                }
            }
        }
    }

    // Compute L2-normalized document mean vectors from their chunks
    for (EmbeddedDoc& ed : docs) {
        std::vector<double> sum(dims, 0.0);
        for (const auto& c : ed.chunks) {
            for (std::size_t k = 0; k < dims; ++k) {
                sum[k] += static_cast<double>(c[k]);
            }
        }
        ed.doc_vec.resize(dims);
        for (std::size_t k = 0; k < dims; ++k) {
            ed.doc_vec[k] = static_cast<float>(sum[k]);
        }
        if (!l2_normalize_inplace(ed.doc_vec)) {
            ed.doc_vec = ed.chunks.front();
        }
    }

    // 3. Resolve 2D coordinates (prefer DB projections; interpolate missing; fallback to 2D PCA)
    std::size_t proj_count = 0;
    for (const EmbeddedDoc& ed : docs) {
        if (ed.has_projection) {
            ++proj_count;
        }
    }

    if (proj_count >= std::max<std::size_t>(2, n / 2)) {
        out.used_db_projections = true;
        std::vector<std::size_t> proj_indices;
        proj_indices.reserve(proj_count);
        for (std::size_t i = 0; i < n; ++i) {
            if (docs[i].has_projection) {
                proj_indices.push_back(i);
            }
        }
        for (std::size_t i = 0; i < n; ++i) {
            if (docs[i].has_projection) {
                continue;
            }
            // Place doc missing DB projection at average of top-5 cosine neighbors with projections
            std::vector<std::pair<float, std::size_t>> sims;
            sims.reserve(proj_indices.size());
            for (std::size_t j : proj_indices) {
                sims.emplace_back(dot_product(docs[i].doc_vec, docs[j].doc_vec), j);
            }
            const std::size_t top_k = std::min<std::size_t>(5, sims.size());
            std::partial_sort(
                sims.begin(), sims.begin() + static_cast<std::ptrdiff_t>(top_k), sims.end(),
                [](const auto& a, const auto& b) { return a.first > b.first; });
            double sx = 0.0;
            double sy = 0.0;
            double wsum = 0.0;
            for (std::size_t m = 0; m < top_k; ++m) {
                const double w = std::max(0.05, static_cast<double>(sims[m].first) + 1.0);
                sx += w * docs[sims[m].second].x;
                sy += w * docs[sims[m].second].y;
                wsum += w;
            }
            if (wsum > 0.0) {
                docs[i].x = sx / wsum;
                docs[i].y = sy / wsum;
            }
        }
    } else {
        out.used_db_projections = false;
        std::vector<std::vector<float>> doc_vecs;
        doc_vecs.reserve(n);
        for (const EmbeddedDoc& ed : docs) {
            doc_vecs.push_back(ed.doc_vec);
        }
        const auto pca_coords = compute_pca_2d(doc_vecs, dims);
        for (std::size_t i = 0; i < n; ++i) {
            docs[i].x = pca_coords[i].first;
            docs[i].y = pca_coords[i].second;
        }
    }

    // 4. Deterministic spherical k-means++ in full embedding space
    const int max_iters = std::max(1, params.max_kmeans_iters);
    std::vector<std::vector<float>> doc_vecs;
    doc_vecs.reserve(n);
    for (const EmbeddedDoc& ed : docs) {
        doc_vecs.push_back(ed.doc_vec);
    }

    auto run_spherical_kmeans = [&](int k_val, std::vector<std::vector<float>>& out_centroids,
                                    std::vector<int>& out_assign,
                                    std::vector<int>& out_counts) {
        out_centroids.clear();
        out_centroids.reserve(static_cast<std::size_t>(k_val));
        out_centroids.push_back(doc_vecs[0]);

        if (k_val > 1) {
            std::vector<float> max_sim_to_chosen(n, -2.0f);
            for (int c = 1; c < k_val; ++c) {
                const auto& prev_c = out_centroids.back();
                std::size_t farthest_idx = 0;
                float lowest_max_sim = std::numeric_limits<float>::infinity();
                for (std::size_t i = 0; i < n; ++i) {
                    const float sim = dot_product(doc_vecs[i], prev_c);
                    if (sim > max_sim_to_chosen[i]) {
                        max_sim_to_chosen[i] = sim;
                    }
                    if (max_sim_to_chosen[i] < lowest_max_sim) {
                        lowest_max_sim = max_sim_to_chosen[i];
                        farthest_idx = i;
                    }
                }
                out_centroids.push_back(doc_vecs[farthest_idx]);
            }
        }

        out_assign.assign(n, 0);
        out_counts.assign(static_cast<std::size_t>(k_val), 0);
        for (int iter = 0; iter < max_iters; ++iter) {
            bool changed = false;
            for (std::size_t i = 0; i < n; ++i) {
                float best_sim = -std::numeric_limits<float>::infinity();
                int best_g = 0;
                for (int g = 0; g < k_val; ++g) {
                    const float sim = dot_product(doc_vecs[i], out_centroids[static_cast<std::size_t>(g)]);
                    if (sim > best_sim) {
                        best_sim = sim;
                        best_g = g;
                    }
                }
                if (out_assign[i] != best_g) {
                    out_assign[i] = best_g;
                    changed = true;
                }
            }
            if (!changed && iter > 0) {
                break;
            }

            std::vector<std::vector<double>> accum(static_cast<std::size_t>(k_val),
                                                   std::vector<double>(dims, 0.0));
            out_counts.assign(static_cast<std::size_t>(k_val), 0);
            for (std::size_t i = 0; i < n; ++i) {
                const std::size_t g = static_cast<std::size_t>(out_assign[i]);
                ++out_counts[g];
                const float* vp = doc_vecs[i].data();
                for (std::size_t d = 0; d < dims; ++d) {
                    accum[g][d] += static_cast<double>(vp[d]);
                }
            }

            for (int g = 0; g < k_val; ++g) {
                const std::size_t gu = static_cast<std::size_t>(g);
                if (out_counts[gu] == 0) {
                    continue;
                }
                std::vector<float> next_c(dims);
                for (std::size_t d = 0; d < dims; ++d) {
                    next_c[d] = static_cast<float>(accum[gu][d]);
                }
                if (l2_normalize_inplace(next_c)) {
                    out_centroids[gu] = std::move(next_c);
                }
            }
        }
    };

    auto spherical_distortion = [&](const std::vector<std::vector<float>>& c_vecs,
                                    const std::vector<int>& assign) -> double {
        double total = 0.0;
        for (std::size_t i = 0; i < n; ++i) {
            const float sim = dot_product(doc_vecs[i], c_vecs[static_cast<std::size_t>(assign[i])]);
            total += std::max(0.0, 1.0 - static_cast<double>(sim));
        }
        return total;
    };

    int k = std::clamp(params.num_groups, 1, static_cast<int>(std::min<std::size_t>(20, n)));
    std::vector<std::vector<float>> centroids;
    std::vector<int> hard_assign;
    std::vector<int> counts;

    if (params.auto_num_groups && n >= 2) {
        const int max_k = static_cast<int>(std::min<std::size_t>(20, n));
        const int k_min = (n >= 40) ? 4 : 2;
        const int k_max = std::clamp(
            static_cast<int>(std::ceil(std::sqrt(static_cast<double>(n)) * 0.5)) + 6,
            k_min, max_k);
        const int min_cluster_size =
            (n >= 50) ? std::max(2, static_cast<int>(std::floor(0.01 * static_cast<double>(n))))
                      : ((n >= 12) ? 2 : 1);

        struct Candidate {
            int k_val = 0;
            double distortion = 0.0;
            bool valid_sizes = false;
            std::vector<std::vector<float>> centroids;
            std::vector<int> assign;
            std::vector<int> counts;
        };

        std::vector<Candidate> candidates;
        candidates.reserve(static_cast<std::size_t>(k_max - k_min + 1));

        for (int kc = k_min; kc <= k_max; ++kc) {
            Candidate cand;
            cand.k_val = kc;
            run_spherical_kmeans(kc, cand.centroids, cand.assign, cand.counts);
            cand.valid_sizes = true;
            for (int c_sz : cand.counts) {
                if (c_sz < min_cluster_size) {
                    cand.valid_sizes = false;
                    break;
                }
            }
            cand.distortion = spherical_distortion(cand.centroids, cand.assign);
            candidates.push_back(std::move(cand));
        }

        // Kneedle / elbow selection on the normalized spherical distortion curve:
        // pick the candidate farthest below the chord joining (k_min, J_min) and (k_max, J_max).
        const double j_first = candidates.front().distortion;
        const double j_last = candidates.back().distortion;
        const double j_span = j_first - j_last;
        const double k_span = static_cast<double>(std::max(1, k_max - k_min));

        bool has_valid = false;
        for (const auto& cand : candidates) {
            if (cand.valid_sizes) {
                has_valid = true;
                break;
            }
        }

        std::size_t best_idx = 0;
        double best_knee = -std::numeric_limits<double>::infinity();
        for (std::size_t i = 0; i < candidates.size(); ++i) {
            if (has_valid && !candidates[i].valid_sizes) {
                continue;
            }
            const double t = static_cast<double>(candidates[i].k_val - k_min) / k_span;
            const double norm_j =
                (j_span > 1e-9) ? ((candidates[i].distortion - j_last) / j_span) : 0.0;
            const double knee = (1.0 - t) - norm_j;
            if (knee > best_knee) {
                best_knee = knee;
                best_idx = i;
            }
        }

        k = candidates[best_idx].k_val;
        centroids = std::move(candidates[best_idx].centroids);
        hard_assign = std::move(candidates[best_idx].assign);
        counts = std::move(candidates[best_idx].counts);
    } else {
        run_spherical_kmeans(k, centroids, hard_assign, counts);
    }

    out.chosen_num_groups = k;

    // Reorder groups deterministically by descending primary count (tie-break by mean x, y)
    struct GroupSortKey {
        int old_idx = 0;
        int count = 0;
        double mean_x = 0.0;
        double mean_y = 0.0;
    };
    std::vector<GroupSortKey> sort_keys(static_cast<std::size_t>(k));
    for (int g = 0; g < k; ++g) {
        sort_keys[static_cast<std::size_t>(g)].old_idx = g;
    }
    for (std::size_t i = 0; i < n; ++i) {
        const std::size_t g = static_cast<std::size_t>(hard_assign[i]);
        ++sort_keys[g].count;
        sort_keys[g].mean_x += docs[i].x;
        sort_keys[g].mean_y += docs[i].y;
    }
    for (auto& sk : sort_keys) {
        if (sk.count > 0) {
            sk.mean_x /= static_cast<double>(sk.count);
            sk.mean_y /= static_cast<double>(sk.count);
        }
    }
    std::sort(sort_keys.begin(), sort_keys.end(), [](const GroupSortKey& a, const GroupSortKey& b) {
        if (a.count != b.count) {
            return a.count > b.count;
        }
        if (std::abs(a.mean_x - b.mean_x) > 1e-6) {
            return a.mean_x < b.mean_x;
        }
        return a.mean_y < b.mean_y;
    });

    std::vector<std::vector<float>> ordered_centroids(static_cast<std::size_t>(k));
    for (int new_idx = 0; new_idx < k; ++new_idx) {
        ordered_centroids[static_cast<std::size_t>(new_idx)] =
            std::move(centroids[static_cast<std::size_t>(sort_keys[static_cast<std::size_t>(new_idx)].old_idx)]);
    }
    centroids = std::move(ordered_centroids);

    // 5. Overlapping group assignment combining document centroid similarity & max chunk similarity
    out.groups.resize(static_cast<std::size_t>(k));
    for (int g = 0; g < k; ++g) {
        out.groups[static_cast<std::size_t>(g)].id = g;
    }

    const int max_groups_per_doc = std::max(1, params.max_groups_per_doc);
    const double overlap_ratio = std::clamp(params.overlap_ratio, 0.0, 1.0);
    const bool allow_overlap = (overlap_ratio < 0.995) && (max_groups_per_doc > 1) && (k > 1);
    const double min_sec_score = params.min_secondary_score;

    out.points.reserve(n);
    std::vector<std::vector<double>> primary_xs(static_cast<std::size_t>(k));
    std::vector<std::vector<double>> primary_ys(static_cast<std::size_t>(k));
    std::vector<std::vector<double>> all_xs(static_cast<std::size_t>(k));
    std::vector<std::vector<double>> all_ys(static_cast<std::size_t>(k));

    double min_x = std::numeric_limits<double>::infinity();
    double max_x = -std::numeric_limits<double>::infinity();
    double min_y = std::numeric_limits<double>::infinity();
    double max_y = -std::numeric_limits<double>::infinity();

    for (std::size_t i = 0; i < n; ++i) {
        const EmbeddedDoc& ed = docs[i];
        const TopicMapInputDoc& in = inputs[ed.input_idx];

        std::vector<std::pair<int, float>> scores;
        scores.reserve(static_cast<std::size_t>(k));
        for (int g = 0; g < k; ++g) {
            const auto& cg = centroids[static_cast<std::size_t>(g)];
            const float doc_sim = dot_product(ed.doc_vec, cg);
            float max_chunk_sim = -1.0f;
            for (const auto& ch : ed.chunks) {
                const float cs = dot_product(ch, cg);
                if (cs > max_chunk_sim) {
                    max_chunk_sim = cs;
                }
            }
            const float combined = 0.5f * doc_sim + 0.5f * max_chunk_sim;
            scores.emplace_back(g, combined);
        }

        std::sort(scores.begin(), scores.end(), [](const auto& a, const auto& b) {
            if (a.second != b.second) {
                return a.second > b.second;
            }
            return a.first < b.first;
        });

        TopicMapPoint pt;
        pt.doc_id = in.id;
        pt.title = in.title;
        pt.authors = in.authors_display;
        pt.year = in.year;
        pt.venue = in.venue;
        pt.file_path = in.file_path;
        pt.x = ed.x;
        pt.y = ed.y;

        const float best_score = scores[0].second;
        pt.groups.push_back(scores[0]);

        if (allow_overlap && best_score > 0.0f) {
            const int limit = std::min(k, max_groups_per_doc);
            for (int m = 1; m < limit; ++m) {
                const float sec_score = scores[static_cast<std::size_t>(m)].second;
                if (static_cast<double>(sec_score) >= min_sec_score &&
                    static_cast<double>(sec_score) >= overlap_ratio * static_cast<double>(best_score)) {
                    pt.groups.push_back(scores[static_cast<std::size_t>(m)]);
                } else {
                    break;
                }
            }
        }

        if (pt.groups.size() > 1) {
            ++out.multi_group_doc_count;
        }

        const int prim = pt.groups[0].first;
        ++out.groups[static_cast<std::size_t>(prim)].primary_count;
        primary_xs[static_cast<std::size_t>(prim)].push_back(pt.x);
        primary_ys[static_cast<std::size_t>(prim)].push_back(pt.y);

        for (const auto& [gid, sc] : pt.groups) {
            (void)sc;
            ++out.groups[static_cast<std::size_t>(gid)].total_count;
            all_xs[static_cast<std::size_t>(gid)].push_back(pt.x);
            all_ys[static_cast<std::size_t>(gid)].push_back(pt.y);
        }

        min_x = std::min(min_x, pt.x);
        max_x = std::max(max_x, pt.x);
        min_y = std::min(min_y, pt.y);
        max_y = std::max(max_y, pt.y);

        out.points.push_back(std::move(pt));
    }

    if (std::isfinite(min_x) && std::isfinite(max_x) && std::isfinite(min_y) && std::isfinite(max_y)) {
        if (max_x - min_x < 1e-6) {
            min_x -= 1.0;
            max_x += 1.0;
        }
        if (max_y - min_y < 1e-6) {
            min_y -= 1.0;
            max_y += 1.0;
        }
        out.min_x = min_x;
        out.max_x = max_x;
        out.min_y = min_y;
        out.max_y = max_y;
    }

    // 6. Compute coordinate-wise median 2D centroids for each group
    for (int g = 0; g < k; ++g) {
        const std::size_t gu = static_cast<std::size_t>(g);
        if (!primary_xs[gu].empty()) {
            out.groups[gu].centroid_x = median_value(primary_xs[gu]);
            out.groups[gu].centroid_y = median_value(primary_ys[gu]);
        } else if (!all_xs[gu].empty()) {
            out.groups[gu].centroid_x = median_value(all_xs[gu]);
            out.groups[gu].centroid_y = median_value(all_ys[gu]);
        }
    }

    // 7. Automatic group naming via c-TF-IDF over keywords, titles, and abstract prefixes
    std::vector<std::unordered_map<std::string, double>> doc_terms(n);
    for (std::size_t i = 0; i < n; ++i) {
        const TopicMapInputDoc& in = inputs[docs[i].input_idx];
        auto& terms = doc_terms[i];
        for (const QString& kw : in.keywords) {
            accumulate_weighted_terms(kw, 3.0, terms);
        }
        accumulate_weighted_terms(in.title, 2.0, terms);
        if (!in.abstract_text.isEmpty()) {
            accumulate_weighted_terms(in.abstract_text.left(300), 1.0, terms);
        }
    }

    std::vector<std::unordered_map<std::string, double>> group_tf(static_cast<std::size_t>(k));
    std::unordered_map<std::string, int> term_group_df;

    for (std::size_t i = 0; i < n; ++i) {
        const auto& pt = out.points[i];
        const auto& terms = doc_terms[i];
        for (const auto& [gid, sc] : pt.groups) {
            const double w = std::max(0.25, static_cast<double>(sc));
            auto& gmap = group_tf[static_cast<std::size_t>(gid)];
            for (const auto& [term, tf] : terms) {
                gmap[term] += tf * w;
            }
        }
    }

    for (int g = 0; g < k; ++g) {
        for (const auto& [term, tf] : group_tf[static_cast<std::size_t>(g)]) {
            if (tf > 0.0) {
                term_group_df[term] += 1;
            }
        }
    }

    for (int g = 0; g < k; ++g) {
        const std::size_t gu = static_cast<std::size_t>(g);
        const auto& gmap = group_tf[gu];
        if (gmap.empty()) {
            out.groups[gu].label = QStringLiteral("Group %1").arg(g + 1);
            continue;
        }

        std::vector<std::pair<std::string, double>> ranked;
        ranked.reserve(gmap.size());
        for (const auto& [term, tf] : gmap) {
            const int df = std::max(1, term_group_df[term]);
            const double idf = std::log(1.0 + static_cast<double>(k) / static_cast<double>(df));
            ranked.emplace_back(term, tf * idf);
        }
        std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
            if (a.second != b.second) {
                return a.second > b.second;
            }
            return a.first < b.first;
        });

        std::vector<std::string> chosen;
        chosen.reserve(5);
        for (const auto& [term, score] : ranked) {
            (void)score;
            bool overlaps = false;
            for (const std::string& prev : chosen) {
                if (terms_overlap(term, prev)) {
                    overlaps = true;
                    break;
                }
            }
            if (!overlaps) {
                chosen.push_back(term);
                if (chosen.size() >= 5) {
                    break;
                }
            }
        }

        if (chosen.empty()) {
            out.groups[gu].label = QStringLiteral("Group %1").arg(g + 1);
        } else {
            QStringList display_terms;
            for (const std::string& t : chosen) {
                display_terms.append(title_case_term(t));
            }
            out.groups[gu].top_terms = display_terms;
            if (display_terms.size() >= 2) {
                out.groups[gu].label =
                    display_terms[0] + QStringLiteral(" · ") + display_terms[1];
            } else {
                out.groups[gu].label = display_terms[0];
            }
        }
    }

    return out;
}

namespace {

inline void fnv1a_mix(std::uint64_t& h, std::uint64_t v) {
    h ^= v;
    h *= 1099511628211ULL;
}

inline void fnv1a_mix_bytes(std::uint64_t& h, const QByteArray& bytes) {
    for (unsigned char b : bytes) {
        fnv1a_mix(h, static_cast<std::uint64_t>(b));
    }
}

}  // namespace

std::filesystem::path default_topic_map_cache_path() {
    return std::filesystem::path(QDir::homePath().toStdString()) / ".mouse" / "cache" /
           "topic_map_cache.json";
}

std::uint64_t topic_map_inputs_fingerprint(const std::vector<TopicMapInputDoc>& inputs,
                                           const TopicGroupingParams& params) {
    // Combine per-document hashes via commutative XOR+sum so DB row ordering doesn't matter.
    std::uint64_t xor_acc = 0;
    std::uint64_t sum_acc = 0;
    for (const TopicMapInputDoc& doc : inputs) {
        std::uint64_t dh = 14695981039346656037ULL;
        fnv1a_mix_bytes(dh, doc.id.toUtf8());
        fnv1a_mix(dh, doc.has_projection ? 1ULL : 0ULL);
        fnv1a_mix(dh, static_cast<std::uint64_t>(std::llround(doc.x * 1e4)));
        fnv1a_mix(dh, static_cast<std::uint64_t>(std::llround(doc.y * 1e4)));
        fnv1a_mix(dh, static_cast<std::uint64_t>(doc.chunk_embeddings.size()));
        xor_acc ^= dh;
        sum_acc += dh;
    }

    std::uint64_t h = 14695981039346656037ULL;
    fnv1a_mix(h, 2ULL);  // cache schema version
    fnv1a_mix(h, static_cast<std::uint64_t>(inputs.size()));
    fnv1a_mix(h, xor_acc);
    fnv1a_mix(h, sum_acc);
    fnv1a_mix(h, params.auto_num_groups ? 1ULL : 0ULL);
    if (!params.auto_num_groups) {
        fnv1a_mix(h, static_cast<std::uint64_t>(params.num_groups));
    }
    fnv1a_mix(h, static_cast<std::uint64_t>(std::llround(params.overlap_ratio * 1000.0)));
    fnv1a_mix(h, static_cast<std::uint64_t>(params.max_groups_per_doc));
    return h;
}

std::optional<TopicMapData> load_topic_map_cache(const std::filesystem::path& path,
                                                 std::uint64_t expected_fingerprint) {
    QFile f(QString::fromStdString(path.string()));
    if (!f.open(QIODevice::ReadOnly)) {
        return std::nullopt;
    }
    QJsonParseError perr{};
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &perr);
    if (perr.error != QJsonParseError::NoError || !doc.isObject()) {
        return std::nullopt;
    }
    const QJsonObject root = doc.object();
    const QString fp_str = root.value(QStringLiteral("fingerprint")).toString();
    bool ok = false;
    const std::uint64_t stored_fp = fp_str.toULongLong(&ok, 16);
    if (!ok || stored_fp != expected_fingerprint) {
        return std::nullopt;
    }

    TopicMapData data;
    data.chosen_num_groups = root.value(QStringLiteral("chosen_num_groups")).toInt();
    data.multi_group_doc_count = root.value(QStringLiteral("multi_group_doc_count")).toInt();
    data.unembedded_count = root.value(QStringLiteral("unembedded_count")).toInt();
    data.used_db_projections = root.value(QStringLiteral("used_db_projections")).toBool();
    data.min_x = root.value(QStringLiteral("min_x")).toDouble(-1.0);
    data.max_x = root.value(QStringLiteral("max_x")).toDouble(1.0);
    data.min_y = root.value(QStringLiteral("min_y")).toDouble(-1.0);
    data.max_y = root.value(QStringLiteral("max_y")).toDouble(1.0);

    for (const QJsonValue& gv : root.value(QStringLiteral("groups")).toArray()) {
        const QJsonObject go = gv.toObject();
        TopicGroup g;
        g.id = go.value(QStringLiteral("id")).toInt();
        g.label = go.value(QStringLiteral("label")).toString();
        for (const QJsonValue& tv : go.value(QStringLiteral("top_terms")).toArray()) {
            g.top_terms.append(tv.toString());
        }
        g.primary_count = go.value(QStringLiteral("primary_count")).toInt();
        g.total_count = go.value(QStringLiteral("total_count")).toInt();
        g.centroid_x = go.value(QStringLiteral("centroid_x")).toDouble();
        g.centroid_y = go.value(QStringLiteral("centroid_y")).toDouble();
        data.groups.push_back(std::move(g));
    }

    for (const QJsonValue& pv : root.value(QStringLiteral("points")).toArray()) {
        const QJsonObject po = pv.toObject();
        TopicMapPoint pt;
        pt.doc_id = po.value(QStringLiteral("doc_id")).toString();
        pt.title = po.value(QStringLiteral("title")).toString();
        pt.authors = po.value(QStringLiteral("authors")).toString();
        if (po.contains(QStringLiteral("year")) && po.value(QStringLiteral("year")).isDouble()) {
            pt.year = po.value(QStringLiteral("year")).toInt();
        }
        pt.venue = po.value(QStringLiteral("venue")).toString();
        pt.file_path = po.value(QStringLiteral("file_path")).toString();
        pt.x = po.value(QStringLiteral("x")).toDouble();
        pt.y = po.value(QStringLiteral("y")).toDouble();
        for (const QJsonValue& pair_v : po.value(QStringLiteral("groups")).toArray()) {
            const QJsonArray pair_a = pair_v.toArray();
            if (pair_a.size() == 2) {
                pt.groups.emplace_back(pair_a.at(0).toInt(),
                                       static_cast<float>(pair_a.at(1).toDouble()));
            }
        }
        data.points.push_back(std::move(pt));
    }
    return data;
}

bool save_topic_map_cache(const std::filesystem::path& path,
                          std::uint64_t fingerprint,
                          const TopicMapData& data) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);

    QJsonObject root;
    root.insert(QStringLiteral("fingerprint"), QString::number(fingerprint, 16));
    root.insert(QStringLiteral("chosen_num_groups"), data.chosen_num_groups);
    root.insert(QStringLiteral("multi_group_doc_count"), data.multi_group_doc_count);
    root.insert(QStringLiteral("unembedded_count"), data.unembedded_count);
    root.insert(QStringLiteral("used_db_projections"), data.used_db_projections);
    root.insert(QStringLiteral("min_x"), data.min_x);
    root.insert(QStringLiteral("max_x"), data.max_x);
    root.insert(QStringLiteral("min_y"), data.min_y);
    root.insert(QStringLiteral("max_y"), data.max_y);

    QJsonArray groups_arr;
    for (const TopicGroup& g : data.groups) {
        QJsonObject go;
        go.insert(QStringLiteral("id"), g.id);
        go.insert(QStringLiteral("label"), g.label);
        QJsonArray terms;
        for (const QString& term : g.top_terms) {
            terms.append(term);
        }
        go.insert(QStringLiteral("top_terms"), terms);
        go.insert(QStringLiteral("primary_count"), g.primary_count);
        go.insert(QStringLiteral("total_count"), g.total_count);
        go.insert(QStringLiteral("centroid_x"), g.centroid_x);
        go.insert(QStringLiteral("centroid_y"), g.centroid_y);
        groups_arr.append(go);
    }
    root.insert(QStringLiteral("groups"), groups_arr);

    QJsonArray points_arr;
    for (const TopicMapPoint& pt : data.points) {
        QJsonObject po;
        po.insert(QStringLiteral("doc_id"), pt.doc_id);
        po.insert(QStringLiteral("title"), pt.title);
        po.insert(QStringLiteral("authors"), pt.authors);
        if (pt.year.has_value()) {
            po.insert(QStringLiteral("year"), *pt.year);
        }
        po.insert(QStringLiteral("venue"), pt.venue);
        po.insert(QStringLiteral("file_path"), pt.file_path);
        po.insert(QStringLiteral("x"), pt.x);
        po.insert(QStringLiteral("y"), pt.y);
        QJsonArray ga;
        for (const auto& [gid, score] : pt.groups) {
            QJsonArray pair;
            pair.append(gid);
            pair.append(static_cast<double>(score));
            ga.append(pair);
        }
        po.insert(QStringLiteral("groups"), ga);
        points_arr.append(po);
    }
    root.insert(QStringLiteral("points"), points_arr);

    QSaveFile out(QString::fromStdString(path.string()));
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    out.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
    return out.commit();
}

}  // namespace mouse
