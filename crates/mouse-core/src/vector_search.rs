use serde::{Deserialize, Serialize};
use std::collections::HashMap;

/// A stored document chunk and its L2-normalized embedding vector.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct ChunkEmbeddingRecord {
    pub document_id: String,
    pub chunk_idx: usize,
    pub chunk_text: String,
    pub embedding: Vec<f32>,
    pub model: String,
}

/// Search result representing a matched document chunk.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct ChunkSearchMatch {
    pub document_id: String,
    pub chunk_idx: usize,
    pub chunk_text: String,
    pub title: String,
    pub authors: String,
    pub year: Option<i32>,
    pub venue: Option<String>,
    pub doi: Option<String>,
    pub arxiv_id: Option<String>,
    pub similarity: f32,
    pub distance: f32,
}

/// Aggregated search result representing a matched document via MaxSim across its chunks.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct DocumentSearchMatch {
    pub document_id: String,
    pub title: String,
    pub authors: String,
    pub year: Option<i32>,
    pub venue: Option<String>,
    pub doi: Option<String>,
    pub arxiv_id: Option<String>,
    pub best_similarity: f32,
    pub best_distance: f32,
    pub best_chunk_idx: usize,
    pub best_chunk_text: String,
    pub matching_chunks_count: usize,
}

/// Optional metadata filters shared across lexical and vector search queries.
#[derive(Debug, Clone, Default, PartialEq, Serialize, Deserialize)]
pub struct SearchFilter {
    pub author: Option<String>,
    pub year_min: Option<i32>,
    pub year_max: Option<i32>,
    pub venue: Option<String>,
    pub tag: Option<String>,
    pub model: Option<String>,
    #[serde(default)]
    pub added_after: Option<String>,
    #[serde(default)]
    pub added_before: Option<String>,
}

/// Compact document summary for search listings without loading fulltext payloads.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct DocumentSummary {
    pub id: String,
    pub title: String,
    pub authors: Vec<String>,
    pub year: Option<i32>,
    pub venue: Option<String>,
    pub venue_short: Option<String>,
    pub doi: Option<String>,
    pub arxiv_id: Option<String>,
    pub isbn: Option<String>,
    pub document_type: String,
    pub tags: Vec<String>,
    pub abstract_snippet: Option<String>,
    pub has_fulltext: bool,
    pub fulltext_format: String,
    pub reference_count: usize,
    #[serde(default)]
    pub added_at: Option<String>,
}

/// Aggregate library statistics for status reporting and agent orientation.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct LibraryStats {
    pub total_documents: usize,
    pub enriched_documents: usize,
    pub fulltext_documents: usize,
    pub tex_documents: usize,
    pub embedded_documents: usize,
    pub total_chunks: usize,
    pub embedding_model: String,
    pub total_references: usize,
    pub resolved_references: usize,
    pub min_year: Option<i32>,
    pub max_year: Option<i32>,
    pub top_venues: Vec<(String, usize)>,
}

/// L2-normalizes a vector in place. Leaves zero-norm vectors unchanged.
pub fn l2_normalize(vec: &mut [f32]) {
    let norm_sq: f32 = vec.iter().map(|v| v * v).sum();
    let norm = norm_sq.sqrt();
    if norm > 1e-12 {
        let inv = 1.0 / norm;
        for v in vec.iter_mut() {
            *v *= inv;
        }
    }
}

/// Computes cosine similarity between two vectors. Returns `0.0` if dimensions differ or norms are zero.
pub fn cosine_similarity(a: &[f32], b: &[f32]) -> f32 {
    if a.is_empty() || a.len() != b.len() {
        return 0.0;
    }
    let mut dot = 0.0f32;
    let mut norm_a_sq = 0.0f32;
    let mut norm_b_sq = 0.0f32;
    for (&x, &y) in a.iter().zip(b.iter()) {
        dot += x * y;
        norm_a_sq += x * x;
        norm_b_sq += y * y;
    }
    let denom = (norm_a_sq * norm_b_sq).sqrt();
    if denom <= 1e-12 {
        0.0
    } else {
        (dot / denom).clamp(-1.0, 1.0)
    }
}

/// Encodes a slice of `f32` values into little-endian bytes for SQLite BLOB storage.
pub fn encode_f32_le(vec: &[f32]) -> Vec<u8> {
    let mut bytes = Vec::with_capacity(vec.len() * 4);
    for &v in vec {
        bytes.extend_from_slice(&v.to_le_bytes());
    }
    bytes
}

/// Decodes little-endian `f32` bytes from a SQLite BLOB. Returns empty vec on invalid length.
pub fn decode_f32_le(bytes: &[u8]) -> Vec<f32> {
    if bytes.is_empty() || bytes.len() % 4 != 0 {
        return Vec::new();
    }
    bytes
        .chunks_exact(4)
        .map(|c| f32::from_le_bytes([c[0], c[1], c[2], c[3]]))
        .collect()
}

/// Generates a deterministic L2-normalized pseudo-embedding from text for offline unit tests.
pub fn compute_pseudo_embedding(text: &str, dim: usize) -> Vec<f32> {
    if dim == 0 {
        return Vec::new();
    }
    let mut vec = vec![0.0f32; dim];
    for word in text.split_whitespace() {
        let lower = word.to_lowercase();
        let mut h: u64 = 5381;
        for b in lower.bytes() {
            h = h.wrapping_mul(33).wrapping_add(b as u64);
        }
        let idx = (h as usize) % dim;
        vec[idx] += 1.0;
    }
    l2_normalize(&mut vec);
    vec
}

/// Fuses lexical and semantic ranked document ID lists using Reciprocal Rank Fusion (RRF).
/// Returns `(document_id, rrf_score)` sorted descending by score.
pub fn rrf_fuse(lexical_ids: &[String], semantic_ids: &[String], k: f32) -> Vec<(String, f32)> {
    let k = if k > 0.0 { k } else { 60.0 };
    let mut scores: HashMap<String, f32> = HashMap::new();
    let mut first_seen: HashMap<String, usize> = HashMap::new();

    for (rank, id) in lexical_ids.iter().enumerate() {
        let idx = first_seen.len();
        first_seen.entry(id.clone()).or_insert(idx);
        *scores.entry(id.clone()).or_insert(0.0) += 1.0 / (k + (rank + 1) as f32);
    }

    for (rank, id) in semantic_ids.iter().enumerate() {
        let idx = first_seen.len();
        first_seen.entry(id.clone()).or_insert(idx);
        *scores.entry(id.clone()).or_insert(0.0) += 1.0 / (k + (rank + 1) as f32);
    }

    let mut ranked: Vec<(String, f32)> = scores.into_iter().collect();
    ranked.sort_by(|a, b| {
        b.1.partial_cmp(&a.1)
            .unwrap_or(std::cmp::Ordering::Equal)
            .then_with(|| {
                first_seen
                    .get(&a.0)
                    .copied()
                    .unwrap_or(usize::MAX)
                    .cmp(&first_seen.get(&b.0).copied().unwrap_or(usize::MAX))
            })
    });
    ranked
}

/// Strips unescaped LaTeX comments (`% ...`) line-by-line while preserving escaped `\%`.
pub fn strip_tex_comments(tex: &str) -> String {
    let mut out = String::with_capacity(tex.len());
    for (line_idx, line) in tex.lines().enumerate() {
        if line_idx > 0 {
            out.push('\n');
        }
        let mut backslash_run = 0usize;
        let mut cut_at: Option<usize> = None;
        for (byte_idx, ch) in line.char_indices() {
            if ch == '\\' {
                backslash_run += 1;
            } else {
                if ch == '%' && backslash_run % 2 == 0 {
                    cut_at = Some(byte_idx);
                    break;
                }
                backslash_run = 0;
            }
        }
        match cut_at {
            Some(idx) => out.push_str(line[..idx].trim_end()),
            None => out.push_str(line),
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_l2_normalize_and_cosine_similarity() {
        let mut a = vec![3.0, 4.0, 0.0];
        l2_normalize(&mut a);
        let norm: f32 = a.iter().map(|x| x * x).sum::<f32>().sqrt();
        assert!((norm - 1.0).abs() < 1e-5);
        assert!((cosine_similarity(&a, &a) - 1.0).abs() < 1e-5);

        let b = vec![0.0, 0.0, 1.0];
        assert!(cosine_similarity(&a, &b).abs() < 1e-5);
        assert_eq!(cosine_similarity(&a, &[1.0, 2.0]), 0.0);
    }

    #[test]
    fn test_encode_decode_f32_le_roundtrip() {
        let orig = vec![0.125f32, -0.5, 42.25, 0.0];
        let bytes = encode_f32_le(&orig);
        assert_eq!(bytes.len(), orig.len() * 4);
        assert_eq!(decode_f32_le(&bytes), orig);
        assert!(decode_f32_le(&[1, 2, 3]).is_empty());
    }

    #[test]
    fn test_rrf_fuse_prioritizes_overlap() {
        let lex = vec!["docA".to_string(), "docB".to_string(), "docC".to_string()];
        let sem = vec!["docC".to_string(), "docD".to_string(), "docA".to_string()];
        let fused = rrf_fuse(&lex, &sem, 60.0);
        // docA (rank 1 + rank 3) and docC (rank 3 + rank 1) tie at the top above single-list items
        let top_two: Vec<&str> = fused.iter().take(2).map(|(id, _)| id.as_str()).collect();
        assert!(top_two.contains(&"docA"));
        assert!(top_two.contains(&"docC"));
        assert!(fused[0].1 > fused[2].1);
    }

    #[test]
    fn test_strip_tex_comments_preserves_escaped_percent() {
        let input = "\
% full line comment
\\section{Results} % inline comment
Accuracy improved by 12\\% on ImageNet. % trailing
Escaped backslash before comment \\\\% real comment
";
        let stripped = strip_tex_comments(input);
        assert!(!stripped.contains("full line comment"));
        assert!(!stripped.contains("inline comment"));
        assert!(!stripped.contains("trailing"));
        assert!(!stripped.contains("real comment"));
        assert!(stripped.contains("\\section{Results}"));
        assert!(stripped.contains("12\\% on ImageNet."));
        assert!(stripped.contains("Escaped backslash before comment \\\\"));
    }
}
