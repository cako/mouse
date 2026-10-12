use crate::model::Document;
use regex::Regex;
use std::collections::hash_map::DefaultHasher;
use std::hash::{Hash, Hasher};
use std::path::{Path, PathBuf};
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
        Self { root_path: expanded }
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

    /// Recursively scan the root path for `.pdf` files, supporting single files or folders.
    pub fn scan(&self) -> Vec<Document> {
        self.scan_with_limit(None)
    }

    /// Scan with an optional count limit.
    pub fn scan_with_limit(&self, limit: Option<usize>) -> Vec<Document> {
        let mut documents = Vec::new();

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

/// Computes a stable hash id for a file path.
fn compute_path_id(path: &Path) -> String {
    let mut hasher = DefaultHasher::new();
    path.to_string_lossy().hash(&mut hasher);
    format!("{:016x}", hasher.finish())
}

use std::sync::LazyLock;

static MENDELEY_RE: LazyLock<Regex> = LazyLock::new(|| {
    Regex::new(r"^(?P<authors>.+?)\s*-\s*(?P<year>\d{4})\s*-\s*(?P<title>.+)$").unwrap()
});

static ARXIV_RE: LazyLock<Regex> = LazyLock::new(|| {
    Regex::new(r"^(?:arxiv[._-]?)?(?P<id>\d{4}\.\d{4,5}(?:v\d+)?)$").unwrap()
});

static EXTRACT_ARXIV_RE: LazyLock<Regex> = LazyLock::new(|| {
    Regex::new(r"(?:arxiv[:\s]*)?(\d{4}\.\d{4,5}(?:v\d+)?)").unwrap()
});

static EXTRACT_DOI_RE: LazyLock<Regex> = LazyLock::new(|| {
    Regex::new(r"(10\.\d{4,9}/[-._;()/:A-Za-z0-9]+)").unwrap()
});

/// Parses a `Document` from a PDF path using Mendeley conventions and filename heuristics.
pub fn parse_document_from_pdf_path(path: &Path) -> Option<Document> {
    let file_name = path.file_name()?.to_string_lossy().to_string();
    let file_size_bytes = std::fs::metadata(path).map(|m| m.len()).unwrap_or(0);
    let stem = path.file_stem()?.to_string_lossy().to_string();

    let id = compute_path_id(path);

    if let Some(caps) = MENDELEY_RE.captures(&stem) {
        let raw_authors = caps.name("authors").map(|m| m.as_str()).unwrap_or("Unknown");
        let year: Option<i32> = caps.name("year").and_then(|m| m.as_str().parse().ok());
        let raw_title = caps.name("title").map(|m| m.as_str()).unwrap_or(&stem);

        let has_et_al = raw_authors.to_lowercase().contains("et al");
        let authors = parse_authors_string(raw_authors);
        let title = clean_title(raw_title);

        // Check if title or filename has an embedded arXiv id
        let arxiv_id = extract_arxiv_id(&file_name).or_else(|| extract_arxiv_id(&title));
        let doi = extract_doi(&file_name).or_else(|| extract_doi(&title));

        Some(Document {
            id,
            file_path: path.to_path_buf(),
            file_name,
            title,
            authors,
            has_et_al,
            year,
            doi,
            arxiv_id,
            journal: None,
            volume: None,
            pages: None,
            abstract_text: None,
            text_content: None,
            tags: Vec::new(),
            file_size_bytes,
        })
    } else if let Some(caps) = ARXIV_RE.captures(&stem.to_lowercase()) {
        let arxiv_id = caps.name("id").map(|m| m.as_str().to_string());
        let title = format!("arXiv:{}", arxiv_id.as_deref().unwrap_or(&stem));

        Some(Document {
            id,
            file_path: path.to_path_buf(),
            file_name,
            title,
            authors: vec!["arXiv pre-print".to_string()],
            has_et_al: false,
            year: None,
            doi: None,
            arxiv_id,
            journal: Some("arXiv".to_string()),
            volume: None,
            pages: None,
            abstract_text: None,
            text_content: None,
            tags: vec!["arXiv".to_string()],
            file_size_bytes,
        })
    } else {
        // Fallback: clean up filename stem as title
        let title = clean_title(&stem);
        Some(Document {
            id,
            file_path: path.to_path_buf(),
            file_name,
            title,
            authors: vec!["Unknown".to_string()],
            has_et_al: false,
            year: None,
            doi: extract_doi(&stem),
            arxiv_id: extract_arxiv_id(&stem),
            journal: None,
            volume: None,
            pages: None,
            abstract_text: None,
            text_content: None,
            tags: Vec::new(),
            file_size_bytes,
        })
    }
}

/// Backward compatibility: parses an `Article` (alias for `Document`) from a PDF path.
pub fn parse_article_from_pdf_path(path: &Path) -> Option<Document> {
    parse_document_from_pdf_path(path)
}

/// Splits author strings like "Vaswani et al.", "Sanders, Kandrot", "Grimbergen, Dessing, Wapenaar"
pub fn parse_authors_string(raw: &str) -> Vec<String> {
    let mut trimmed = raw.trim();

    // Strip "et al." or "et al" suffix so the person's actual name is preserved
    if let Some(rest) = trimmed.strip_suffix("et al.") {
        trimmed = rest.trim();
    } else if let Some(rest) = trimmed.strip_suffix("et al") {
        trimmed = rest.trim();
    }
    // Also remove trailing comma/semicolon/dots if any (e.g. "Caron, et al.")
    trimmed = trimmed.trim_end_matches([',', ';', '.']).trim();

    if trimmed.contains(';') {
        return trimmed
            .split(';')
            .map(|s| s.trim().to_string())
            .filter(|s| !s.is_empty())
            .collect();
    }

    if trimmed.contains(" and ") {
        return trimmed
            .split(" and ")
            .map(|s| s.trim().to_string())
            .filter(|s| !s.is_empty())
            .collect();
    }

    // Mendeley separates author surnames by commas: e.g. "Sanders, Kandrot" or "Grimbergen, Dessing, Wapenaar"
    if trimmed.contains(',') {
        return trimmed
            .split(',')
            .map(|s| s.trim().to_string())
            .filter(|s| !s.is_empty())
            .collect();
    }

    if trimmed.is_empty() {
        vec!["Unknown".to_string()]
    } else {
        vec![trimmed.to_string()]
    }
}

fn clean_title(raw: &str) -> String {
    raw.replace('_', " ")
        .replace("‐", "-") // Unicode hyphen to ascii
        .replace("—", "-") // Em-dash to hyphen
        .trim()
        .to_string()
}

fn extract_arxiv_id(text: &str) -> Option<String> {
    EXTRACT_ARXIV_RE.captures(text).and_then(|c| c.get(1)).map(|m| m.as_str().to_string())
}

fn extract_doi(text: &str) -> Option<String> {
    EXTRACT_DOI_RE.captures(text).and_then(|c| c.get(1)).map(|m| m.as_str().to_string())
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
}
