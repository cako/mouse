use serde::{Deserialize, Serialize};
use std::path::PathBuf;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
pub enum CitationStyle {
    Apa,
    Ieee,
    Chicago,
    Mla,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
pub struct Document {
    pub id: String,
    pub file_path: PathBuf,
    pub file_name: String,
    pub title: String,
    pub authors: Vec<String>,
    #[serde(default)]
    pub has_et_al: bool,
    pub year: Option<i32>,
    pub doi: Option<String>,
    pub arxiv_id: Option<String>,
    pub journal: Option<String>,
    pub volume: Option<String>,
    pub pages: Option<String>,
    pub abstract_text: Option<String>,
    pub text_content: Option<String>,
    pub tags: Vec<String>,
    pub file_size_bytes: u64,
    #[serde(default)]
    pub duplicate_paths: Vec<PathBuf>,
}

/// Backward-compatibility alias for Document
pub type Article = Document;

impl Document {
    /// Returns a concise display string for the authors, e.g. "Vaswani et al." or "Author 1 & Author 2".
    pub fn display_authors(&self) -> String {
        if self.authors.is_empty() {
            return "Unknown Author".to_string();
        }

        if self.has_et_al {
            return format!("{} et al.", self.authors[0]);
        }

        if self.authors.len() == 1 {
            return self.authors[0].clone();
        }

        if self.authors.len() == 2 {
            return format!("{} & {}", self.authors[0], self.authors[1]);
        }

        format!("{} et al.", self.authors[0])
    }

    /// Primary author (first author or single author).
    pub fn primary_author(&self) -> &str {
        self.authors.first().map(|s| s.as_str()).unwrap_or("Unknown")
    }

    /// Deterministic citation key (e.g. `vaswani2017attention`).
    pub fn citation_key(&self) -> String {
        let author_token = self
            .authors
            .first()
            .map(|a| {
                a.split_whitespace()
                    .last()
                    .unwrap_or(a)
                    .chars()
                    .filter(|c| c.is_alphanumeric())
                    .collect::<String>()
                    .to_lowercase()
            })
            .filter(|s| !s.is_empty())
            .unwrap_or_else(|| "unknown".to_string());

        let year_str = self
            .year
            .map(|y| y.to_string())
            .unwrap_or_else(|| "nd".to_string());

        let title_word = self
            .title
            .split_whitespace()
            .next()
            .unwrap_or("paper")
            .chars()
            .filter(|c| c.is_alphanumeric())
            .collect::<String>()
            .to_lowercase();

        format!("{}{}{}", author_token, year_str, title_word)
    }

    /// Format as clean BibTeX entry.
    pub fn to_bibtex(&self) -> String {
        let key = self.citation_key();
        let author_str = if self.authors.is_empty() {
            "Unknown".to_string()
        } else if self.has_et_al {
            format!("{} and others", self.authors.join(" and "))
        } else {
            self.authors.join(" and ")
        };

        let mut lines = Vec::new();
        lines.push(format!("@article{{{key},"));
        lines.push(format!("  title   = {{{}}},", self.title));
        lines.push(format!("  author  = {{{author_str}}},"));

        if let Some(year) = self.year {
            lines.push(format!("  year    = {{{year}}},"));
        }

        if let Some(journal) = &self.journal {
            lines.push(format!("  journal = {{{journal}}},"));
        }

        if let Some(doi) = &self.doi {
            lines.push(format!("  doi     = {{{doi}}},"));
        }

        if let Some(arxiv_id) = &self.arxiv_id {
            lines.push(format!("  eprint  = {{{arxiv_id}}},"));
            lines.push("  archivePrefix = {arXiv},".to_string());
        }

        if let Some(vol) = &self.volume {
            lines.push(format!("  volume  = {{{vol}}},"));
        }

        if let Some(pages) = &self.pages {
            lines.push(format!("  pages   = {{{pages}}},"));
        }

        lines.push("}".to_string());
        lines.join("\n")
    }

    /// Formatted citation according to standard styles.
    pub fn to_formatted_citation(&self, style: CitationStyle) -> String {
        let authors = self.display_authors();
        let year_str = self
            .year
            .map(|y| y.to_string())
            .unwrap_or_else(|| "n.d.".to_string());

        match style {
            CitationStyle::Apa => {
                format!("{authors} ({year_str}). {}.", self.title)
            }
            CitationStyle::Ieee => {
                format!("{authors}, \"{},\" {year_str}.", self.title)
            }
            CitationStyle::Chicago => {
                format!("{authors}. \"{}.\" ({year_str}).", self.title)
            }
            CitationStyle::Mla => {
                format!("{authors}. \"{}.\" {year_str}.", self.title)
            }
        }
    }

    /// Extracts text from the first pages of the PDF if not already loaded.
    pub fn extract_text_snippet(&mut self) -> Option<&str> {
        if self.text_content.is_none() && self.file_path.exists() {
            if let Ok(output) = std::process::Command::new("pdftotext")
                .arg("-f")
                .arg("1")
                .arg("-l")
                .arg("2")
                .arg(&self.file_path)
                .arg("-")
                .output()
            {
                if output.status.success() {
                    let text = String::from_utf8_lossy(&output.stdout).to_string();
                    self.text_content = Some(text);
                }
            }
        }
        self.text_content.as_deref()
    }

    /// Matches a search string across all metadata fields AND text content.
    /// Supports multi-term queries where all words must match somewhere in the document.
    pub fn matches_query(&self, query: &str) -> bool {
        let q = query.trim().to_lowercase();
        if q.is_empty() {
            return true;
        }

        let words: Vec<&str> = q.split_whitespace().collect();
        if words.is_empty() {
            return true;
        }

        words.iter().all(|&w| self.matches_token(w))
    }

    fn matches_token(&self, token: &str) -> bool {
        if self.title.to_lowercase().contains(token) {
            return true;
        }
        for author in &self.authors {
            if author.to_lowercase().contains(token) {
                return true;
            }
        }
        if let Some(year) = self.year {
            if year.to_string().contains(token) {
                return true;
            }
        }
        if let Some(arxiv_id) = &self.arxiv_id {
            if arxiv_id.to_lowercase().contains(token) {
                return true;
            }
        }
        if let Some(doi) = &self.doi {
            if doi.to_lowercase().contains(token) {
                return true;
            }
        }
        if let Some(journal) = &self.journal {
            if journal.to_lowercase().contains(token) {
                return true;
            }
        }
        if let Some(volume) = &self.volume {
            if volume.to_lowercase().contains(token) {
                return true;
            }
        }
        if let Some(pages) = &self.pages {
            if pages.to_lowercase().contains(token) {
                return true;
            }
        }
        if self.citation_key().to_lowercase().contains(token) {
            return true;
        }
        for tag in &self.tags {
            if tag.to_lowercase().contains(token) {
                return true;
            }
        }
        if self.file_name.to_lowercase().contains(token) {
            return true;
        }
        if self.file_path.to_string_lossy().to_lowercase().contains(token) {
            return true;
        }
        if let Some(abs) = &self.abstract_text {
            if abs.to_lowercase().contains(token) {
                return true;
            }
        }
        if let Some(txt) = &self.text_content {
            if txt.to_lowercase().contains(token) {
                return true;
            }
        }
        false
    }

    /// Opens the PDF using the system's default viewer (e.g. xdg-open on Linux).
    pub fn open_in_system_viewer(&self) -> Result<(), std::io::Error> {
        opener::open(&self.file_path).map_err(|e| {
            std::io::Error::new(std::io::ErrorKind::Other, e.to_string())
        })
    }

    /// Returns a deterministic deduplication fingerprint for the document.
    /// Documents with the same fingerprint are considered duplicates or different download revisions of the same work.
    pub fn fingerprint(&self) -> String {
        if let Some(arxiv) = &self.arxiv_id {
            let clean_arxiv = arxiv.trim().to_lowercase();
            // Strip arXiv version suffix like v1, v2 so revisions match
            let base_arxiv = if let Some((base, ver)) = clean_arxiv.split_once('v') {
                if ver.chars().all(|c| c.is_ascii_digit()) {
                    base
                } else {
                    &clean_arxiv
                }
            } else {
                &clean_arxiv
            };
            return format!("arxiv:{}", base_arxiv);
        }

        if let Some(doi) = &self.doi {
            return format!("doi:{}", doi.trim().to_lowercase());
        }

        let norm_author = self
            .authors
            .first()
            .map(|a| {
                a.split_whitespace()
                    .last()
                    .unwrap_or(a)
                    .chars()
                    .filter(|c| c.is_alphanumeric())
                    .collect::<String>()
                    .to_lowercase()
            })
            .filter(|s| !s.is_empty())
            .unwrap_or_else(|| "unknown".to_string());

        let year_str = self
            .year
            .map(|y| y.to_string())
            .unwrap_or_else(|| "none".to_string());

        let norm_title: String = self
            .title
            .chars()
            .filter(|c| c.is_alphanumeric())
            .collect::<String>()
            .to_lowercase();

        format!("meta:{}:{}:{}", norm_author, year_str, norm_title)
    }

    /// Check if this document has duplicate files detected on disk.
    pub fn has_duplicates(&self) -> bool {
        !self.duplicate_paths.is_empty()
    }

    /// Number of duplicate files detected.
    pub fn duplicate_count(&self) -> usize {
        self.duplicate_paths.len()
    }

    /// Total bytes taken up by duplicate files.
    pub fn duplicate_size_bytes(&self) -> u64 {
        self.duplicate_paths
            .iter()
            .filter_map(|p| std::fs::metadata(p).ok().map(|m| m.len()))
            .sum()
    }

    /// Deletes duplicate files from disk and clears the `duplicate_paths` list.
    /// Safely ensures the canonical file is never deleted.
    /// Returns the number of files deleted and total bytes freed.
    pub fn remove_duplicate_files_from_disk(&mut self) -> Result<(usize, u64), std::io::Error> {
        let mut count = 0;
        let mut bytes_freed = 0;
        let mut errors = Vec::new();

        let canonical_self = std::fs::canonicalize(&self.file_path).ok();
        let paths_to_remove: Vec<PathBuf> = self.duplicate_paths.drain(..).collect();

        for path in paths_to_remove {
            let size = std::fs::metadata(&path).map(|m| m.len()).unwrap_or(0);

            // Check if it's a symlink pointing to another file
            if let Ok(target) = std::fs::canonicalize(&path) {
                if Some(&target) != canonical_self.as_ref()
                    && target != self.file_path
                    && target.exists()
                {
                    let _ = std::fs::remove_file(&target);
                }
            }

            if Some(&path) != canonical_self.as_ref()
                && path != self.file_path
                && (path.exists() || path.is_symlink())
            {
                match std::fs::remove_file(&path) {
                    Ok(_) => {
                        count += 1;
                        bytes_freed += size;
                    }
                    Err(e) => {
                        errors.push(e);
                    }
                }
            }
        }

        if let Some(e) = errors.into_iter().next() {
            Err(e)
        } else {
            Ok((count, bytes_freed))
        }
    }
}

/// Helper function to remove duplicate files across a collection of documents.
pub fn remove_all_duplicate_files(
    documents: &mut [Document],
) -> Result<(usize, u64), std::io::Error> {
    let mut total_count = 0;
    let mut total_bytes = 0;
    for doc in documents.iter_mut() {
        if doc.has_duplicates() {
            let (count, bytes) = doc.remove_duplicate_files_from_disk()?;
            total_count += count;
            total_bytes += bytes;
        }
    }
    Ok((total_count, total_bytes))
}
