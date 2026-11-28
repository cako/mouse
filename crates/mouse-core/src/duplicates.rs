use crate::model::{
    check_title_similarity, has_conflicting_parts, is_preprint_doi, is_supplementary_path,
    normalize_arxiv_id, normalize_doi, normalize_title, Document, DocumentType,
};
use crate::scanner::quick_file_fingerprint;
use serde::{Deserialize, Serialize};
use std::collections::HashSet;
use std::fs::File;
use std::io::Read;
use std::path::Path;

/// Classification of how two library documents are related as potential duplicates.
#[derive(Debug, Clone, Copy, Serialize, Deserialize, PartialEq, Eq, Hash)]
pub enum DuplicateKind {
    ExactBytes,
    SameDoi,
    SameArxiv,
    PreprintPublished,
    SemanticText,
    MetadataSimilar,
}

impl DuplicateKind {
    pub fn as_str(&self) -> &'static str {
        match self {
            DuplicateKind::ExactBytes => "ExactBytes",
            DuplicateKind::SameDoi => "SameDoi",
            DuplicateKind::SameArxiv => "SameArxiv",
            DuplicateKind::PreprintPublished => "PreprintPublished",
            DuplicateKind::SemanticText => "SemanticText",
            DuplicateKind::MetadataSimilar => "MetadataSimilar",
        }
    }
}

impl std::fmt::Display for DuplicateKind {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "{}", self.as_str())
    }
}

impl From<&str> for DuplicateKind {
    fn from(s: &str) -> Self {
        match s.trim().to_lowercase().as_str() {
            "exactbytes" | "exact_bytes" => DuplicateKind::ExactBytes,
            "samedoi" | "same_doi" => DuplicateKind::SameDoi,
            "samearxiv" | "same_arxiv" => DuplicateKind::SameArxiv,
            "preprintpublished" | "preprint_published" => DuplicateKind::PreprintPublished,
            "semantictext" | "semantic_text" => DuplicateKind::SemanticText,
            _ => DuplicateKind::MetadataSimilar,
        }
    }
}

/// Review workflow status for a persisted duplicate candidate pair.
#[derive(Debug, Clone, Copy, Serialize, Deserialize, PartialEq, Eq, Default, Hash)]
pub enum DuplicateStatus {
    #[default]
    Pending,
    Merged,
    Dismissed,
}

impl DuplicateStatus {
    pub fn as_str(&self) -> &'static str {
        match self {
            DuplicateStatus::Pending => "Pending",
            DuplicateStatus::Merged => "Merged",
            DuplicateStatus::Dismissed => "Dismissed",
        }
    }
}

impl std::fmt::Display for DuplicateStatus {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "{}", self.as_str())
    }
}

impl From<&str> for DuplicateStatus {
    fn from(s: &str) -> Self {
        match s.trim().to_lowercase().as_str() {
            "merged" => DuplicateStatus::Merged,
            "dismissed" => DuplicateStatus::Dismissed,
            _ => DuplicateStatus::Pending,
        }
    }
}

/// A pair of documents flagged as potential duplicates (or preprint/published versions).
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
pub struct DuplicateCandidate {
    pub doc_id_a: String,
    pub doc_id_b: String,
    pub kind: DuplicateKind,
    pub confidence: f64,
    pub reason: String,
    pub status: DuplicateStatus,
}

impl DuplicateCandidate {
    /// Creates a new `DuplicateCandidate` with normalized `(doc_id_a <= doc_id_b)` ordering
    /// and `DuplicateStatus::Pending`.
    pub fn new(
        id_a: impl Into<String>,
        id_b: impl Into<String>,
        kind: DuplicateKind,
        confidence: f64,
        reason: impl Into<String>,
    ) -> Self {
        let (doc_id_a, doc_id_b) = normalize_pair(id_a.into(), id_b.into());
        Self {
            doc_id_a,
            doc_id_b,
            kind,
            confidence,
            reason: reason.into(),
            status: DuplicateStatus::Pending,
        }
    }
}

/// Normalizes a pair of document IDs so `a <= b`.
pub fn normalize_pair(a: String, b: String) -> (String, String) {
    if a <= b {
        (a, b)
    } else {
        (b, a)
    }
}

struct DocSignals {
    quick_fp: Option<u64>,
    norm_doi: Option<String>,
    norm_arxiv: Option<String>,
    is_preprint: bool,
    doc_type: DocumentType,
    is_supplementary: bool,
    norm_title: String,
    shingles: Option<HashSet<u64>>,
}

impl DocSignals {
    fn from_doc(doc: &Document) -> Self {
        let quick_fp = if doc.file_path.is_file()
            && std::fs::metadata(&doc.file_path)
                .map(|m| m.len() > 0)
                .unwrap_or(false)
        {
            quick_file_fingerprint(&doc.file_path)
        } else {
            None
        };

        let norm_doi = doc
            .doi
            .as_deref()
            .map(normalize_doi)
            .filter(|s| !s.is_empty());

        let norm_arxiv = doc
            .arxiv_id
            .as_deref()
            .map(normalize_arxiv_id)
            .filter(|s| !s.is_empty());

        let shingles = doc.effective_fulltext().and_then(build_body_word_shingles);

        Self {
            quick_fp,
            norm_doi,
            norm_arxiv,
            is_preprint: doc.is_preprint(),
            doc_type: doc.doc_type(),
            is_supplementary: is_supplementary_path(&doc.file_path),
            norm_title: normalize_title(&doc.title),
            shingles,
        }
    }
}

/// Scans `docs` pairwise to detect byte-exact, identifier, preprint-published,
/// watermarked semantic text, and metadata duplicates.
pub fn find_duplicate_candidates(docs: &[Document]) -> Vec<DuplicateCandidate> {
    let signals: Vec<DocSignals> = docs.iter().map(DocSignals::from_doc).collect();
    let mut candidates = Vec::new();

    for i in 0..docs.len() {
        for j in (i + 1)..docs.len() {
            if docs[i].id == docs[j].id {
                continue;
            }
            if let Some(candidate) = classify_pair(&docs[i], &signals[i], &docs[j], &signals[j]) {
                candidates.push(candidate);
            }
        }
    }

    candidates.sort_by(|a, b| {
        b.confidence
            .partial_cmp(&a.confidence)
            .unwrap_or(std::cmp::Ordering::Equal)
            .then_with(|| a.doc_id_a.cmp(&b.doc_id_a))
            .then_with(|| a.doc_id_b.cmp(&b.doc_id_b))
    });

    candidates
}

fn classify_pair(
    doc_a: &Document,
    sig_a: &DocSignals,
    doc_b: &Document,
    sig_b: &DocSignals,
) -> Option<DuplicateCandidate> {
    // Hard exclusion: presentation slides or supplementary files are attachments, not duplicates
    if (sig_a.doc_type == DocumentType::Presentation)
        != (sig_b.doc_type == DocumentType::Presentation)
    {
        return None;
    }
    if sig_a.is_supplementary != sig_b.is_supplementary {
        return None;
    }

    // Tier 1: Byte-exact identity (fast fingerprint + full streaming byte check)
    let is_exact_bytes = match (sig_a.quick_fp, sig_b.quick_fp) {
        (Some(fp_a), Some(fp_b)) if fp_a == fp_b => {
            files_are_byte_identical(&doc_a.file_path, &doc_b.file_path)
        }
        _ => false,
    };
    if is_exact_bytes {
        return Some(DuplicateCandidate::new(
            doc_a.id.clone(),
            doc_b.id.clone(),
            DuplicateKind::ExactBytes,
            1.0,
            format!(
                "Byte-identical files: '{}' and '{}'",
                doc_a.file_name, doc_b.file_name
            ),
        ));
    }

    // Hard exclusion: conference proceedings vs full journal article
    if (sig_a.doc_type == DocumentType::ConferenceProceedings
        && sig_b.doc_type == DocumentType::JournalArticle)
        || (sig_a.doc_type == DocumentType::JournalArticle
            && sig_b.doc_type == DocumentType::ConferenceProceedings)
    {
        return None;
    }

    // Hard exclusion: conflicting multi-part papers (Part I vs Part II, Chapter 1 vs 2)
    if has_conflicting_parts(&doc_a.title, &doc_b.title)
        || has_conflicting_parts(&doc_a.file_name, &doc_b.file_name)
    {
        return None;
    }

    // Hard exclusion: distinct non-preprint DOIs denote separate published works
    if let (Some(doi_a), Some(doi_b)) = (&sig_a.norm_doi, &sig_b.norm_doi) {
        if doi_a != doi_b && !is_preprint_doi(doi_a) && !is_preprint_doi(doi_b) {
            return None;
        }
    }

    // Tier 2: Same normalized DOI
    if let (Some(doi_a), Some(doi_b)) = (&sig_a.norm_doi, &sig_b.norm_doi) {
        if doi_a == doi_b {
            let year_mismatch_without_title = match (doc_a.year, doc_b.year) {
                (Some(ya), Some(yb)) if (ya - yb).abs() > 3 => {
                    !check_title_similarity(&sig_a.norm_title, &sig_b.norm_title)
                }
                _ => false,
            };
            if !year_mismatch_without_title {
                return Some(DuplicateCandidate::new(
                    doc_a.id.clone(),
                    doc_b.id.clone(),
                    DuplicateKind::SameDoi,
                    0.98,
                    format!("Matching DOI: {doi_a}"),
                ));
            }
        }
    }

    // Tier 3: Same normalized base arXiv ID (either PreprintPublished or SameArxiv)
    if let (Some(ax_a), Some(ax_b)) = (&sig_a.norm_arxiv, &sig_b.norm_arxiv) {
        if ax_a == ax_b {
            if sig_a.is_preprint != sig_b.is_preprint {
                let pub_venue = if !sig_a.is_preprint {
                    doc_a.venue.as_deref().unwrap_or("published venue")
                } else {
                    doc_b.venue.as_deref().unwrap_or("published venue")
                };
                return Some(DuplicateCandidate::new(
                    doc_a.id.clone(),
                    doc_b.id.clone(),
                    DuplicateKind::PreprintPublished,
                    0.96,
                    format!("arXiv:{ax_a} preprint matches published version ({pub_venue})"),
                ));
            }
            return Some(DuplicateCandidate::new(
                doc_a.id.clone(),
                doc_b.id.clone(),
                DuplicateKind::SameArxiv,
                0.98,
                format!(
                    "Matching arXiv ID: {ax_a} ({} vs {})",
                    doc_a.arxiv_id.as_deref().unwrap_or(ax_a),
                    doc_b.arxiv_id.as_deref().unwrap_or(ax_b)
                ),
            ));
        }
    }

    // Tier 4: Preprint vs Published detected via metadata/preprint-DOI + is_same_article
    if sig_a.is_preprint != sig_b.is_preprint && doc_a.is_same_article(doc_b) {
        let pub_venue = if !sig_a.is_preprint {
            doc_a.venue.as_deref().unwrap_or("published venue")
        } else {
            doc_b.venue.as_deref().unwrap_or("published venue")
        };
        return Some(DuplicateCandidate::new(
            doc_a.id.clone(),
            doc_b.id.clone(),
            DuplicateKind::PreprintPublished,
            0.92,
            format!("Preprint matches published version ({pub_venue})"),
        ));
    }

    // Tier 5: Semantic / Watermarked body-text overlap
    if let (Some(shingles_a), Some(shingles_b)) = (&sig_a.shingles, &sig_b.shingles) {
        let jaccard = shingle_jaccard(shingles_a, shingles_b);
        if jaccard >= 0.75 {
            return Some(DuplicateCandidate::new(
                doc_a.id.clone(),
                doc_b.id.clone(),
                DuplicateKind::SemanticText,
                jaccard.min(0.99),
                format!(
                    "High body-text overlap ({:.0}% word 3-gram Jaccard after watermark stripping)",
                    jaccard * 100.0
                ),
            ));
        }
    }

    // Tier 6: Metadata / SimHash similarity
    if doc_a.is_same_article(doc_b) {
        return Some(DuplicateCandidate::new(
            doc_a.id.clone(),
            doc_b.id.clone(),
            DuplicateKind::MetadataSimilar,
            0.85,
            "Matching normalized title, author, year, and venue metadata".to_string(),
        ));
    }

    None
}

/// Streams both files in 64 KB chunks to confirm true byte-for-byte identity.
fn files_are_byte_identical(path_a: &Path, path_b: &Path) -> bool {
    let (Ok(meta_a), Ok(meta_b)) = (std::fs::metadata(path_a), std::fs::metadata(path_b)) else {
        return false;
    };
    if !meta_a.is_file() || !meta_b.is_file() || meta_a.len() == 0 || meta_a.len() != meta_b.len() {
        return false;
    }

    let (Ok(mut file_a), Ok(mut file_b)) = (File::open(path_a), File::open(path_b)) else {
        return false;
    };

    let mut buf_a = [0u8; 65536];
    let mut buf_b = [0u8; 65536];

    loop {
        let Ok(n_a) = file_a.read(&mut buf_a) else {
            return false;
        };
        let Ok(n_b) = file_b.read(&mut buf_b) else {
            return false;
        };
        if n_a != n_b {
            return false;
        }
        if n_a == 0 {
            return true;
        }
        if buf_a[..n_a] != buf_b[..n_b] {
            return false;
        }
    }
}

fn is_watermark_or_download_line(line: &str) -> bool {
    let low = line.trim().to_lowercase();
    if low.is_empty() {
        return true;
    }
    low.contains("downloaded from")
        || low.contains("downloaded by")
        || low.contains("ip address")
        || low.contains("authorized licensed use")
        || low.contains("restrictions apply")
        || low.contains("copyright")
        || low.contains("http://")
        || low.contains("https://")
}

fn build_body_word_shingles(text: &str) -> Option<HashSet<u64>> {
    let mut words = Vec::new();
    for line in text.lines() {
        if is_watermark_or_download_line(line) {
            continue;
        }
        for raw_word in line.split(|c: char| !c.is_alphanumeric()) {
            let w = raw_word.trim();
            if !w.is_empty() {
                words.push(w.to_lowercase());
            }
        }
    }

    if words.len() < 100 {
        return None;
    }

    let mut shingles = HashSet::with_capacity(words.len());
    for window in words.windows(3) {
        let mut h = 0xcbf29ce484222325u64;
        for (idx, w) in window.iter().enumerate() {
            if idx > 0 {
                h ^= 0xff;
                h = h.wrapping_mul(0x100000001b3u64);
            }
            for &b in w.as_bytes() {
                h ^= b as u64;
                h = h.wrapping_mul(0x100000001b3u64);
            }
        }
        shingles.insert(h);
    }

    Some(shingles)
}

fn shingle_jaccard(a: &HashSet<u64>, b: &HashSet<u64>) -> f64 {
    if a.is_empty() || b.is_empty() {
        return 0.0;
    }
    let (smaller, larger) = if a.len() <= b.len() { (a, b) } else { (b, a) };
    let inter = smaller.iter().filter(|h| larger.contains(h)).count();
    let union = a.len() + b.len() - inter;
    if union == 0 {
        0.0
    } else {
        (inter as f64) / (union as f64)
    }
}

#[cfg(test)]
mod tests;
