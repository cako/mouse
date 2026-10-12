pub use crate::metadata_engine::clean_title;
use crate::model::{Author, Document};
use regex::Regex;
use std::collections::hash_map::DefaultHasher;
use std::hash::{Hash, Hasher};
use std::path::{Path, PathBuf};
use std::sync::LazyLock;
use walkdir::WalkDir;

/// Scanner for the local academic paper library.
pub struct LibraryScanner {
    root_path: PathBuf,
}

impl LibraryScanner {
    /// Create a scanner pointing to the specified directory.
    /// Supports `~` prefix expansion to the user's home directory.
    pub fn new(path: impl AsRef<Path>) -> Self {
        let p = path.as_ref();
        let expanded = expand_tilde(p);
        Self {
            root_path: expanded,
        }
    }

    /// Default documents directory
    pub fn default_documents_dir() -> PathBuf {
        if let Some(home) = std::env::var_os("HOME") {
            PathBuf::from(home).join("Articles")
        } else {
            PathBuf::from("./Articles")
        }
    }

    /// Alias for default_documents_dir
    pub fn default_articles_dir() -> PathBuf {
        Self::default_documents_dir()
    }

    /// Experiment dataset directory (`sample_articles/`)
    pub fn default_experiment_dir() -> PathBuf {
        if let Ok(curr) = std::env::current_dir() {
            let candidate = curr.join("sample_articles");
            if candidate.exists() {
                return candidate;
            }
        }
        let sample = PathBuf::from("./sample_articles");
        if sample.exists() {
            sample
        } else {
            Self::default_documents_dir()
        }
    }

    pub fn root_path(&self) -> &Path {
        &self.root_path
    }

    /// Scan a single arbitrary PDF file anywhere on the system.
    pub fn scan_single_file(path: impl AsRef<Path>) -> Option<Document> {
        let p = path.as_ref();
        let expanded = expand_tilde(p);
        if expanded.is_file() {
            parse_document_from_pdf_path(&expanded)
        } else {
            None
        }
    }

    /// Recursively scan the root path for `.pdf` files, deduplicating copies by metadata fingerprint and content hash.
    pub fn scan(&self) -> Vec<Document> {
        self.scan_with_limit(None)
    }

    /// Scan with an optional count limit and automatic deduplication.
    pub fn scan_with_limit(&self, limit: Option<usize>) -> Vec<Document> {
        let mut documents: Vec<Document> = Vec::new();
        let mut meta_map: std::collections::HashMap<String, usize> =
            std::collections::HashMap::new();
        let mut content_map: std::collections::HashMap<u64, usize> =
            std::collections::HashMap::new();

        if !self.root_path.exists() {
            tracing::warn!("Target path {:?} does not exist", self.root_path);
            return documents;
        }

        // Handle single file input
        if self.root_path.is_file() {
            if let Some(doc) = parse_document_from_pdf_path(&self.root_path) {
                documents.push(doc);
            }
            return documents;
        }

        // Exclude system/hidden directories like .paperly, .git, etc.
        for entry in WalkDir::new(&self.root_path)
            .follow_links(true)
            .into_iter()
            .filter_entry(|e| {
                let name = e.file_name().to_string_lossy();
                !name.starts_with('.') && !name.ends_with(".paperly")
            })
            .filter_map(|e| e.ok())
        {
            let path = entry.path();
            if path.is_file() {
                if let Some(ext) = path.extension() {
                    if ext.eq_ignore_ascii_case("pdf") {
                        if let Some(doc) = parse_document_from_pdf_path(path) {
                            let fp = doc.fingerprint();
                            let content_fp = quick_file_fingerprint(path);

                            // Check if this document already exists by metadata fingerprint or content hash
                            let existing_idx = meta_map
                                .get(&fp)
                                .copied()
                                .or_else(|| content_fp.and_then(|h| content_map.get(&h).copied()));

                            if let Some(idx) = existing_idx {
                                let existing = &mut documents[idx];
                                if is_better_canonical(&doc, existing) {
                                    let mut new_canonical = doc;
                                    new_canonical
                                        .duplicate_paths
                                        .push(existing.file_path.clone());
                                    new_canonical
                                        .duplicate_paths
                                        .append(&mut existing.duplicate_paths);
                                    new_canonical
                                        .duplicate_paths
                                        .retain(|p| p != &new_canonical.file_path);
                                    let new_fp = new_canonical.fingerprint();
                                    let new_content_fp =
                                        quick_file_fingerprint(&new_canonical.file_path);
                                    documents[idx] = new_canonical;
                                    meta_map.insert(new_fp, idx);
                                    if let Some(h) = new_content_fp {
                                        content_map.insert(h, idx);
                                    }
                                } else {
                                    if !existing.duplicate_paths.contains(&doc.file_path)
                                        && existing.file_path != doc.file_path
                                    {
                                        existing.duplicate_paths.push(doc.file_path);
                                    }
                                }
                            } else {
                                let idx = documents.len();
                                meta_map.insert(fp, idx);
                                if let Some(h) = content_fp {
                                    content_map.insert(h, idx);
                                }
                                documents.push(doc);

                                if let Some(max) = limit {
                                    if documents.len() >= max {
                                        break;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        // Sort by primary author, then year descending, then title
        documents.sort_by(|a, b| {
            a.primary_author()
                .cmp(b.primary_author())
                .then_with(|| b.year.cmp(&a.year))
                .then_with(|| a.title.cmp(&b.title))
        });

        documents
    }
}

/// Expands leading `~` to the user's home directory.
pub fn expand_tilde(path: &Path) -> PathBuf {
    let path_str = path.to_string_lossy();
    if path_str == "~" || path_str.starts_with("~/") {
        if let Some(home) = std::env::var_os("HOME") {
            let home_buf = PathBuf::from(home);
            if path_str == "~" {
                return home_buf;
            }
            return home_buf.join(path_str.trim_start_matches("~/"));
        }
    }
    path.to_path_buf()
}

/// Parses a `Document` from a PDF path using best-guess regex and smart text extraction.
pub fn parse_document_from_pdf_path(path: &Path) -> Option<Document> {
    Some(crate::metadata_engine::smart_extract_local(path))
}

/// Backward compatibility: parses an `Article` (alias for `Document`) from a PDF path.
pub fn parse_article_from_pdf_path(path: &Path) -> Option<Document> {
    parse_document_from_pdf_path(path)
}

/// Splits author strings like "Vaswani et al.", "Sanders, Kandrot", "Grimbergen, Dessing, Wapenaar"
pub fn parse_authors_string(raw: &str) -> Vec<Author> {
    let unescaped = crate::text_utils::unescape_html(raw);
    let mut trimmed = unescaped.trim();

    // Strip "et al." or "et al" suffix so the person's actual name is preserved
    if let Some(rest) = trimmed.strip_suffix("et al.") {
        trimmed = rest.trim();
    } else if let Some(rest) = trimmed.strip_suffix("et al") {
        trimmed = rest.trim();
    }
    // Also remove trailing comma/semicolon/dots if any (e.g. "Caron, et al.")
    trimmed = trimmed.trim_end_matches([',', ';', '.']).trim();

    // Normalize Oxford comma and ampersands
    let normalized = trimmed.replace(", and ", ", ").replace(", & ", ", ");

    let raw_parts: Vec<String> = if normalized.contains(';') {
        normalized
            .split(';')
            .map(|s| s.trim().to_string())
            .filter(|s| !s.is_empty())
            .collect()
    } else if normalized.contains(',') {
        // Handles "Carlos A. da Costa Filho, Leonardo T. Duarte, and Martin Tygel"
        // and Mendeley filenames "Sanders, Kandrot", "da Costa Filho, Duarte, Tygel"
        normalized
            .split(',')
            .flat_map(|chunk| {
                if chunk.contains(" and ") {
                    chunk
                        .split(" and ")
                        .map(|s| s.trim().to_string())
                        .collect::<Vec<_>>()
                } else if chunk.contains(" & ") {
                    chunk
                        .split(" & ")
                        .map(|s| s.trim().to_string())
                        .collect::<Vec<_>>()
                } else {
                    vec![chunk.trim().to_string()]
                }
            })
            .filter(|s| !s.is_empty())
            .collect()
    } else if normalized.contains(" and ") {
        normalized
            .split(" and ")
            .map(|s| s.trim().to_string())
            .filter(|s| !s.is_empty())
            .collect()
    } else if normalized.contains(" & ") {
        normalized
            .split(" & ")
            .map(|s| s.trim().to_string())
            .filter(|s| !s.is_empty())
            .collect()
    } else if normalized.is_empty() {
        vec!["Unknown".to_string()]
    } else {
        vec![normalized.to_string()]
    };

    raw_parts.into_iter().map(|s| Author::parse(&s)).collect()
}

static DUP_COUNTER_RE: LazyLock<Regex> =
    LazyLock::new(|| Regex::new(r"(?i)\s*\((?:copy|[1-9]\d{0,2})\)$").unwrap());

/// Check whether a file's name stem indicates it is a browser/system duplicate copy (e.g. `(2)`, `(3)`, `(copy)`).
pub fn is_duplicate_filename(path: &Path) -> bool {
    if let Some(stem) = path.file_stem().and_then(|s| s.to_str()) {
        DUP_COUNTER_RE.is_match(stem)
    } else {
        false
    }
}

/// Determines which document should be chosen as the primary canonical document when duplicates are merged.
fn is_better_canonical(candidate: &Document, existing: &Document) -> bool {
    let candidate_has_dup_name = is_duplicate_filename(&candidate.file_path);
    let existing_has_dup_name = is_duplicate_filename(&existing.file_path);

    // Prefer a filename without duplicate markers like (2), (3)
    if existing_has_dup_name && !candidate_has_dup_name {
        return true;
    }
    if candidate_has_dup_name && !existing_has_dup_name {
        return false;
    }

    // Prefer regular files over symlinks
    let candidate_is_symlink = candidate.file_path.is_symlink();
    let existing_is_symlink = existing.file_path.is_symlink();
    if existing_is_symlink && !candidate_is_symlink {
        return true;
    }
    if candidate_is_symlink && !existing_is_symlink {
        return false;
    }

    // If both have or don't have dup markers, prefer larger file size
    // (aborted/truncated downloads like 5.5MB vs 30.9MB are smaller)
    if candidate.file_size_bytes != existing.file_size_bytes {
        return candidate.file_size_bytes > existing.file_size_bytes;
    }

    // Tie-breaker: shorter path length
    candidate.file_path.to_string_lossy().len() < existing.file_path.to_string_lossy().len()
}

/// Computes a fast content fingerprint of a file (file size + first 8KB + last 8KB hash).
/// Runs in microseconds per file, guaranteeing identical files produce the exact same fingerprint.
pub fn quick_file_fingerprint(path: &Path) -> Option<u64> {
    use std::fs::File;
    use std::io::{Read, Seek, SeekFrom};

    let meta = std::fs::metadata(path).ok()?;
    let len = meta.len();
    if len == 0 {
        return Some(0);
    }

    let mut file = File::open(path).ok()?;
    let mut hasher = DefaultHasher::new();
    len.hash(&mut hasher);

    // Read up to 8KB from beginning
    let mut head_buf = [0u8; 8192];
    let head_read = file.read(&mut head_buf).ok()?;
    head_buf[..head_read].hash(&mut hasher);

    // If file is larger than 16KB, also hash up to 8KB from end
    if len > 16384 {
        if file.seek(SeekFrom::End(-8192)).is_ok() {
            let mut tail_buf = [0u8; 8192];
            if let Ok(tail_read) = file.read(&mut tail_buf) {
                tail_buf[..tail_read].hash(&mut hasher);
            }
        }
    }

    Some(hasher.finish())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_parse_mendeley_filename() {
        let p = Path::new("/home/user/Articles/Vaswani et al/2017/Vaswani et al. - 2017 - Attention Is All You Need.pdf");
        let article = parse_article_from_pdf_path(p).expect("Should parse");
        assert_eq!(article.year, Some(2017));
        assert_eq!(article.title, "Attention Is All You Need");
        assert_eq!(article.authors, vec!["Vaswani"]);
        assert!(article.has_et_al);
        assert_eq!(article.display_authors(), "Vaswani et al.");
        assert_eq!(article.citation_key(), "vaswani2017attention");
    }

    #[test]
    fn test_clean_title_strips_duplicate_counters() {
        assert_eq!(
            clean_title("Emerging Properties in Self-Supervised Vision Transformers(2)"),
            "Emerging Properties in Self-Supervised Vision Transformers"
        );
        assert_eq!(
            clean_title("Emerging Properties in Self-Supervised Vision Transformers(3)"),
            "Emerging Properties in Self-Supervised Vision Transformers"
        );
        assert_eq!(
            clean_title("DINOv2 Learning Robust Visual Features without Supervision(3)"),
            "DINOv2 Learning Robust Visual Features without Supervision"
        );
        assert_eq!(
            clean_title("DINOv2 Learning Robust Visual Features without Supervision (copy)"),
            "DINOv2 Learning Robust Visual Features without Supervision"
        );
        // Preserves 4-digit years in parentheses
        assert_eq!(
            clean_title("Multiple attenuation Recent advances and the road ahead (2011)"),
            "Multiple attenuation Recent advances and the road ahead (2011)"
        );
    }

    #[test]
    fn test_duplicate_fingerprint_matching() {
        let p1 = Path::new("/home/user/Articles/Caron et al/2021/Caron et al. - 2021 - Emerging Properties in Self-Supervised Vision Transformers.pdf");
        let p2 = Path::new("/home/user/Articles/Caron et al/2021/Caron et al. - 2021 - Emerging Properties in Self-Supervised Vision Transformers(2).pdf");
        let p3 = Path::new("/home/user/Articles/Caron et al/2021/Caron et al. - 2021 - Emerging Properties in Self-Supervised Vision Transformers(3).pdf");

        let doc1 = parse_document_from_pdf_path(p1).unwrap();
        let doc2 = parse_document_from_pdf_path(p2).unwrap();
        let doc3 = parse_document_from_pdf_path(p3).unwrap();

        assert_eq!(
            doc1.title,
            "Emerging Properties in Self-Supervised Vision Transformers"
        );
        assert_eq!(
            doc2.title,
            "Emerging Properties in Self-Supervised Vision Transformers"
        );
        assert_eq!(
            doc3.title,
            "Emerging Properties in Self-Supervised Vision Transformers"
        );

        assert_eq!(doc1.fingerprint(), doc2.fingerprint());
        assert_eq!(doc1.fingerprint(), doc3.fingerprint());
    }

    #[test]
    fn test_parse_multi_authors() {
        let p = Path::new("/home/user/Articles/Sanders, Kandrot - 2010 - CUDA by Example.pdf");
        let article = parse_article_from_pdf_path(p).expect("Should parse");
        assert_eq!(article.year, Some(2010));
        assert_eq!(article.title, "CUDA by Example");
        assert_eq!(article.authors.len(), 2);
        assert_eq!(article.display_authors(), "Sanders & Kandrot");
    }

    #[test]
    fn test_parse_raw_arxiv_filename() {
        let p = Path::new("/home/user/Articles/1805.02632.pdf");
        let article = parse_article_from_pdf_path(p).expect("Should parse");
        assert_eq!(article.arxiv_id, Some("1805.02632".to_string()));
        assert_eq!(article.title, "arXiv:1805.02632");
    }

    #[test]
    fn test_expand_tilde() {
        let p = Path::new("~/Articles");
        let expanded = expand_tilde(p);
        assert!(!expanded.to_string_lossy().starts_with('~'));
    }

    #[test]
    fn test_parse_authors_string_speaker_marker_and_html() {
        let authors = parse_authors_string("Ping Wang*, Suryadeep Ray, Kawin Nimsaila");
        assert_eq!(authors.len(), 3);
        assert_eq!(authors[0].full_name(), "Ping Wang");
        assert_eq!(authors[0].last_name, "Wang");
        assert_eq!(authors[1].full_name(), "Suryadeep Ray");
        assert_eq!(authors[1].last_name, "Ray");
        assert_eq!(authors[2].full_name(), "Kawin Nimsaila");
        assert_eq!(authors[2].last_name, "Nimsaila");

        let mendeley_authors = parse_authors_string("Wang*, Ray, Nimsaila");
        assert_eq!(mendeley_authors.len(), 3);
        assert_eq!(mendeley_authors[0].display_name(), "Wang");
        assert_eq!(mendeley_authors[1].display_name(), "Ray");
        assert_eq!(mendeley_authors[2].display_name(), "Nimsaila");

        let html_authors = parse_authors_string("Ping Wang*, Suryadeep Ray &amp; Kawin Nimsaila");
        assert_eq!(html_authors.len(), 3);
        assert_eq!(html_authors[0].full_name(), "Ping Wang");
        assert_eq!(html_authors[1].full_name(), "Suryadeep Ray");
        assert_eq!(html_authors[2].full_name(), "Kawin Nimsaila");
    }
}
