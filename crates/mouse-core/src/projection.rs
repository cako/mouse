use crate::model::DocumentChunkProjection;
use bhtsne::tSNE;
use thiserror::Error;

#[derive(Error, Debug)]
pub enum ProjectionError {
    #[error("Insufficient samples for projection: found {0}, minimum required is 4")]
    InsufficientSamples(usize),
    #[error("Empty or inconsistent embedding dimension: sample {0} has dim {1}, expected {2}")]
    DimensionMismatch(usize, usize, usize),
    #[error("Perplexity {0} is too large for {1} samples (perplexity must be < {2})")]
    PerplexityTooHigh(f32, usize, usize),
    #[error("Calculation error during t-SNE projection: {0}")]
    CalculationError(String),
}

/// Options for computing 2D embeddings via Barnes-Hut / Fast Interpolation-based t-SNE (FIt-SNE).
#[derive(Debug, Clone)]
pub struct ProjectionOptions {
    /// t-SNE perplexity (roughly balancing attention between local and global aspects). Default: 30.0
    pub perplexity: f32,
    /// Number of optimization iterations. Default: 750
    pub epochs: usize,
    /// Whether to use spectral decomposition for initialization. Default: true
    pub use_spectral_init: bool,
}

impl Default for ProjectionOptions {
    fn default() -> Self {
        Self {
            perplexity: 30.0,
            epochs: 750,
            use_spectral_init: true,
        }
    }
}

/// A high-dimensional embedding for an individual document chunk or anchor passage.
#[derive(Debug, Clone)]
pub struct DocumentChunkEmbedding {
    pub document_id: String,
    pub chunk_idx: usize,
    pub is_anchor: bool,
    pub vector: Vec<f32>,
    /// Character length of the chunk text, used to weight body chunks proportionally.
    /// When all body chunks have `char_len == 0`, falls back to equal weighting.
    pub char_len: usize,
}

/// The result of multi-chunk projection: document 2D centroid, semantic cluster, and chunk coordinates.
#[derive(Debug, Clone)]
pub struct CentroidProjectionResult {
    pub document_id: String,
    pub x: f64,
    pub y: f64,
    pub cluster: i32,
    pub chunks: Vec<DocumentChunkProjection>,
}

/// Computes a 2D projection for high-dimensional vectors using native Rust `bhtsne`
/// with the FIt-SNE path (Fast Interpolation-based t-SNE) and spectral initialization.
pub fn fit_sne_2d(
    embeddings: &[Vec<f32>],
    options: Option<ProjectionOptions>,
) -> Result<Vec<(f32, f32)>, ProjectionError> {
    let n = embeddings.len();
    if n < 4 {
        return Err(ProjectionError::InsufficientSamples(n));
    }

    let dim = embeddings[0].len();
    if dim == 0 {
        return Err(ProjectionError::DimensionMismatch(0, 0, 1));
    }

    for (idx, vec) in embeddings.iter().enumerate() {
        if vec.len() != dim {
            return Err(ProjectionError::DimensionMismatch(idx, vec.len(), dim));
        }
    }

    let opts = options.unwrap_or_default();

    // In t-SNE, 3 * perplexity must be strictly less than n_samples
    let max_safe_perplexity = ((n as f32) / 3.0) - 1.0;
    let effective_perplexity = if opts.perplexity >= (n as f32 / 3.0) {
        if max_safe_perplexity < 1.0 {
            1.0
        } else {
            max_safe_perplexity
        }
    } else {
        opts.perplexity
    };

    let sample_slices: Vec<&[f32]> = embeddings.iter().map(|v| v.as_slice()).collect();

    let mut tsne = tSNE::<f32, &[f32], 2>::new(&sample_slices);
    tsne.perplexity(effective_perplexity).epochs(opts.epochs);

    if opts.use_spectral_init && n >= 10 {
        tsne.spectral_init();
    }

    // Run Fast Interpolation-based t-SNE (FIt-SNE path) with Euclidean distance metric
    tsne.fit_sne(|a, b| {
        a.iter()
            .zip(b.iter())
            .map(|(x, y)| {
                let d = x - y;
                d * d
            })
            .sum::<f32>()
            .sqrt()
    });

    let flat_coords = tsne.embedding();
    if flat_coords.len() != n * 2 {
        return Err(ProjectionError::CalculationError(format!(
            "Expected {} coordinates, got {}",
            n * 2,
            flat_coords.len()
        )));
    }

    let mut points = Vec::with_capacity(n);
    for i in 0..n {
        points.push((flat_coords[2 * i], flat_coords[2 * i + 1]));
    }

    Ok(points)
}

/// Computes the weighted 2D centroid for a document's projected chunks.
///
/// Gives 35% weight to the overview anchor chunk(s) and distributes the remaining
/// 65% across body chunks proportionally to `char_len` (falling back to equal
/// weighting when `char_len` values sum to 0).
fn weighted_centroid(entries: &[(bool, usize, f64, f64, usize)]) -> (f64, f64) {
    if entries.len() == 1 {
        return (entries[0].2, entries[0].3);
    }
    let anchor_count = entries.iter().filter(|e| e.0).count();
    let body_count = entries.len() - anchor_count;
    let body_len_sum: usize = entries.iter().filter(|e| !e.0).map(|e| e.4).sum();

    let (anchor_pool, body_pool) = if anchor_count > 0 && body_count > 0 {
        (0.35f64, 0.65f64)
    } else if anchor_count > 0 {
        (1.0f64, 0.0f64)
    } else {
        (0.0f64, 1.0f64)
    };

    let mut final_x = 0.0f64;
    let mut final_y = 0.0f64;
    for &(is_anchor, _, x, y, char_len) in entries {
        let w = if is_anchor {
            anchor_pool / anchor_count.max(1) as f64
        } else if body_len_sum > 0 {
            body_pool * (char_len as f64 / body_len_sum as f64)
        } else {
            body_pool / body_count.max(1) as f64
        };
        final_x += w * x;
        final_y += w * y;
    }
    (final_x, final_y)
}

/// Computes multi-chunk 2D projections via FIt-SNE and calculates 2D document centroids.
///
/// Each chunk is individually embedded into the 2D topic manifold.
/// For documents with multiple chunks, the final document position is the weighted centroid:
/// 35% weight is given to the canonical overview anchor, and 65% is distributed across
/// body chunks proportionally to their character length (falling back to equal weighting
/// when chunk lengths are unavailable).
pub fn project_multichunk_centroids(
    chunks: &[DocumentChunkEmbedding],
    options: Option<ProjectionOptions>,
    num_clusters: Option<usize>,
) -> Result<Vec<CentroidProjectionResult>, ProjectionError> {
    if chunks.is_empty() {
        return Ok(Vec::new());
    }

    let vectors: Vec<Vec<f32>> = chunks.iter().map(|c| c.vector.clone()).collect();
    let coords_2d = fit_sne_2d(&vectors, options)?;

    // Map each projected coordinate back to its document
    // Group by document_id preserving order of documents encountered
    let mut doc_order: Vec<String> = Vec::new();
    let mut doc_map: std::collections::HashMap<String, Vec<(bool, usize, f64, f64, usize)>> =
        std::collections::HashMap::new();

    for (idx, c) in chunks.iter().enumerate() {
        let (x, y) = coords_2d[idx];
        if !doc_map.contains_key(&c.document_id) {
            doc_order.push(c.document_id.clone());
        }
        doc_map.entry(c.document_id.clone()).or_default().push((
            c.is_anchor,
            c.chunk_idx,
            x as f64,
            y as f64,
            c.char_len,
        ));
    }

    let mut centroids: Vec<(f64, f64)> = Vec::with_capacity(doc_order.len());
    let mut doc_chunks: Vec<Vec<DocumentChunkProjection>> = Vec::with_capacity(doc_order.len());

    for doc_id in &doc_order {
        let entries = doc_map.get(doc_id).unwrap();
        let chunk_projs: Vec<DocumentChunkProjection> = entries
            .iter()
            .map(|&(_, chunk_idx, x, y, _)| DocumentChunkProjection {
                document_id: doc_id.clone(),
                chunk_idx,
                x,
                y,
            })
            .collect();

        centroids.push(weighted_centroid(entries));
        doc_chunks.push(chunk_projs);
    }

    // Run 2D KMeans clustering
    let k = num_clusters.unwrap_or(8).min(centroids.len()).max(1);
    let clusters = kmeans_2d(&centroids, k, 30);

    let mut results = Vec::with_capacity(doc_order.len());
    for (i, doc_id) in doc_order.into_iter().enumerate() {
        let (cx, cy) = centroids[i];
        results.push(CentroidProjectionResult {
            document_id: doc_id,
            x: cx,
            y: cy,
            cluster: clusters[i],
            chunks: doc_chunks[i].clone(),
        });
    }

    Ok(results)
}

/// Simple, robust, pure Rust 2D K-Means clustering.
pub fn kmeans_2d(points: &[(f64, f64)], k: usize, max_iters: usize) -> Vec<i32> {
    let n = points.len();
    if n == 0 {
        return Vec::new();
    }
    if k <= 1 || n <= k {
        return (0..n as i32).map(|i| i % k as i32).collect();
    }

    // Initialize centroids by deterministic striding across the dataset
    let step = n / k;
    let mut centroids: Vec<(f64, f64)> = (0..k).map(|i| points[i * step]).collect();
    let mut assignments = vec![0i32; n];

    for _ in 0..max_iters {
        let mut changed = false;

        // 1. Assign points to nearest centroid
        for (i, &(px, py)) in points.iter().enumerate() {
            let mut best_dist = f64::INFINITY;
            let mut best_cluster = 0i32;

            for (c_idx, &(cx, cy)) in centroids.iter().enumerate() {
                let dx = px - cx;
                let dy = py - cy;
                let dist_sq = dx * dx + dy * dy;
                if dist_sq < best_dist {
                    best_dist = dist_sq;
                    best_cluster = c_idx as i32;
                }
            }

            if assignments[i] != best_cluster {
                assignments[i] = best_cluster;
                changed = true;
            }
        }

        if !changed {
            break;
        }

        // 2. Recompute centroids
        let mut sums = vec![(0.0f64, 0.0f64, 0usize); k];
        for (i, &(px, py)) in points.iter().enumerate() {
            let c = assignments[i] as usize;
            sums[c].0 += px;
            sums[c].1 += py;
            sums[c].2 += 1;
        }

        for (c_idx, (sx, sy, count)) in sums.into_iter().enumerate() {
            if count > 0 {
                centroids[c_idx] = (sx / count as f64, sy / count as f64);
            }
        }
    }

    assignments
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_fit_sne_2d_basic() {
        let n = 20;
        let d = 16;
        let mut samples = Vec::new();
        for i in 0..n {
            let mut v = Vec::with_capacity(d);
            for j in 0..d {
                v.push(((i * d + j) as f32 * 0.1).sin());
            }
            samples.push(v);
        }

        let opts = ProjectionOptions {
            perplexity: 5.0,
            epochs: 50,
            use_spectral_init: true,
        };

        let result = fit_sne_2d(&samples, Some(opts));
        assert!(
            result.is_ok(),
            "FIt-SNE should succeed on synthetic vectors"
        );
        let coords = result.unwrap();
        assert_eq!(coords.len(), n);
        for (x, y) in coords {
            assert!(x.is_finite(), "x coordinate must be finite");
            assert!(y.is_finite(), "y coordinate must be finite");
        }
    }

    #[test]
    fn test_project_multichunk_centroids() {
        // 3 documents: doc1 (2 chunks), doc2 (2 chunks), doc3 (1 chunk) -> 5 total chunks
        let d = 8;
        let mut chunks = Vec::new();
        chunks.push(DocumentChunkEmbedding {
            document_id: "doc1".into(),
            chunk_idx: 0,
            is_anchor: true,
            vector: (0..d).map(|i| (i as f32 * 0.1).cos()).collect(),
            char_len: 500,
        });
        chunks.push(DocumentChunkEmbedding {
            document_id: "doc1".into(),
            chunk_idx: 1,
            is_anchor: false,
            vector: (0..d).map(|i| (i as f32 * 0.1).sin()).collect(),
            char_len: 18_000,
        });
        chunks.push(DocumentChunkEmbedding {
            document_id: "doc2".into(),
            chunk_idx: 0,
            is_anchor: true,
            vector: (0..d).map(|i| -(i as f32 * 0.1).cos()).collect(),
            char_len: 500,
        });
        chunks.push(DocumentChunkEmbedding {
            document_id: "doc2".into(),
            chunk_idx: 1,
            is_anchor: false,
            vector: (0..d).map(|i| -(i as f32 * 0.1).sin()).collect(),
            char_len: 18_000,
        });
        chunks.push(DocumentChunkEmbedding {
            document_id: "doc3".into(),
            chunk_idx: 0,
            is_anchor: true,
            vector: (0..d).map(|i| (i as f32 * 0.5).sin()).collect(),
            char_len: 1_200,
        });

        let opts = ProjectionOptions {
            perplexity: 1.0,
            epochs: 30,
            use_spectral_init: false,
        };

        let res = project_multichunk_centroids(&chunks, Some(opts), Some(2)).unwrap();
        assert_eq!(res.len(), 3, "Should have 3 document centroids");
        assert_eq!(res[0].document_id, "doc1");
        assert_eq!(res[0].chunks.len(), 2);
        assert_eq!(res[1].document_id, "doc2");
        assert_eq!(res[1].chunks.len(), 2);
        assert_eq!(res[2].document_id, "doc3");
        assert_eq!(res[2].chunks.len(), 1);
    }

    #[test]
    fn test_weighted_centroid_proportional_body_chunks() {
        // Anchor at (0, 0), full body chunk at (10, 0) (18_000 chars),
        // tiny 1-word trailing chunk at (100, 0) (5 chars).
        let entries = vec![
            (true, 0, 0.0, 0.0, 500),
            (false, 1, 10.0, 0.0, 18_000),
            (false, 2, 100.0, 0.0, 5),
        ];
        let (x, y) = weighted_centroid(&entries);
        let expected = 0.65 * (18_000.0 * 10.0 + 5.0 * 100.0) / 18_005.0;
        assert!((x - expected).abs() < 1e-9, "got {x}, expected {expected}");
        assert!(y.abs() < 1e-9);
    }

    #[test]
    fn test_weighted_centroid_zero_len_fallback() {
        let entries = vec![
            (true, 0, 0.0, 0.0, 0),
            (false, 1, 10.0, 0.0, 0),
            (false, 2, 20.0, 0.0, 0),
        ];
        let (x, y) = weighted_centroid(&entries);
        let expected = 0.35 * 0.0 + 0.325 * 10.0 + 0.325 * 20.0;
        assert!((x - expected).abs() < 1e-9, "got {x}, expected {expected}");
        assert!(y.abs() < 1e-9);
    }
}
