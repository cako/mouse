use crate::arxiv::ArxivClient;
use crate::crossref::CrossRefClient;
use crate::db::Database;
use crate::llm_extractor::GeminiExtractor;
use crate::model::{Author, Document, DocumentFile, FileRole, FulltextFormat, ProcessingStatus};
use crate::publisher::normalize_publisher;
use regex::Regex;
use std::path::{Path, PathBuf};
use std::sync::LazyLock;

#[derive(Debug)]
pub enum EngineError {
    Io(std::io::Error),
    Db(crate::db::DbError),
    Extractor(String),
}

impl std::fmt::Display for EngineError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            EngineError::Io(e) => write!(f, "IO error: {e}"),
            EngineError::Db(e) => write!(f, "Database error: {e}"),
            EngineError::Extractor(s) => write!(f, "Metadata extraction error: {s}"),
        }
    }
}

impl std::error::Error for EngineError {}

impl From<std::io::Error> for EngineError {
    fn from(e: std::io::Error) -> Self {
        EngineError::Io(e)
    }
}

impl From<crate::db::DbError> for EngineError {
    fn from(e: crate::db::DbError) -> Self {
        EngineError::Db(e)
    }
}

static DOI_RE: LazyLock<Regex> =
    LazyLock::new(|| Regex::new(r"(?i)\b(10\.\d{4,9}/[-._;()/:A-Za-z0-9]+)").unwrap());

static ARXIV_RE: LazyLock<Regex> = LazyLock::new(|| {
    Regex::new(r"(?i)(?:arxiv[:\s/]*|arxiv[._-])(\d{4}\.\d{4,5}(?:v\d+)?)").unwrap()
});

static MENDELEY_RE: LazyLock<Regex> = LazyLock::new(|| {
    Regex::new(r"^(?P<authors>.+?)\s*-\s*(?P<year>\d{4})\s*-\s*(?P<title>.+)$").unwrap()
});

pub struct MetadataEngine {
    crossref: CrossRefClient,
    arxiv: ArxivClient,
    llm: Option<GeminiExtractor>,
    db: Database,
}

impl MetadataEngine {
    pub fn new(db: Database) -> Self {
        let llm = GeminiExtractor::new().ok();
        Self {
            crossref: CrossRefClient::new(),
            arxiv: ArxivClient::new(),
            llm,
            db,
        }
    }

    pub fn db(&self) -> &Database {
        &self.db
    }

    /// Primary processing pipeline for a single document file or collection of files.
    pub fn process_document(&self, pdf_path: impl AsRef<Path>) -> Result<Document, EngineError> {
        let path = pdf_path.as_ref();
        if !path.exists() {
            return Err(EngineError::Extractor(format!(
                "File does not exist: {:?}",
                path
            )));
        }

        let file_name = path
            .file_name()
            .map(|f| f.to_string_lossy().to_string())
            .unwrap_or_default();
        let stem = path
            .file_stem()
            .map(|f| f.to_string_lossy().to_string())
            .unwrap_or_default();
        let file_size_bytes = std::fs::metadata(path).map(|m| m.len()).unwrap_or(0);

        // Step 1: Detect companion files (supplementary materials, LaTeX source)
        let files = detect_document_files(path, file_size_bytes);

        // Step 2: Extract embedded PDF metadata (title, author, keywords, year)
        let (embedded_title, embedded_authors, embedded_keywords, embedded_year) =
            extract_pdf_embedded_info(path);

        // Step 3: Extract text snippet from PDF header (pages 1-2) and bibliography (last pages)
        let (header_text, total_pages) = extract_pdf_header_text(path);
        let references_text = if total_pages > 1 {
            extract_pdf_tail_text(path, total_pages)
        } else {
            String::new()
        };

        // Step 4: Scan for explicit identifiers (DOI, arXiv ID)
        let arxiv_id = extract_arxiv_id_from_context(&file_name, &header_text);
        let doi = extract_doi_from_context(&file_name, &header_text);

        // Parse Mendeley filename heuristics if available
        let mendeley_parsed = MENDELEY_RE.captures(&stem).map(|caps| {
            let authors_raw = caps
                .name("authors")
                .map(|m| m.as_str())
                .unwrap_or("Unknown");
            let year: Option<i32> = caps.name("year").and_then(|m| m.as_str().parse().ok());
            let title = caps.name("title").map(|m| m.as_str()).unwrap_or(&stem);
            (authors_raw.to_string(), year, clean_title(title))
        });

        let mut enriched_title = embedded_title;
        let mut enriched_authors = embedded_authors;
        let mut enriched_pub_date = embedded_year.map(|y| y.to_string());
        let mut enriched_year = embedded_year;
        let mut enriched_venue = None;
        let mut enriched_publisher = None;
        let mut enriched_keywords = embedded_keywords;
        let mut enriched_doi = doi.clone();
        let mut enriched_arxiv = arxiv_id.clone();

        // Fallback to identifiers already recorded in DB if text extraction missed them
        let id_candidate = format!("{:016x}", compute_path_hash(path));
        if let Ok(Some(existing_doc)) = self.db.get_document(&id_candidate) {
            if enriched_arxiv.is_none() && existing_doc.arxiv_id.is_some() {
                enriched_arxiv = existing_doc.arxiv_id;
            }
            if enriched_doi.is_none() && existing_doc.doi.is_some() {
                enriched_doi = existing_doc.doi;
            }
        }

        let mut fulltext_content = None;
        let mut fulltext_format = FulltextFormat::None;
        let mut references = Vec::new();
        let mut abstract_text = None;

        let mut resolved_via_api = false;

        // Branch A: arXiv resolution
        if let Some(ref aid) = enriched_arxiv {
            tracing::info!("Resolving via arXiv API: {}", aid);
            if let Ok(arxiv_meta) = self.arxiv.fetch(aid) {
                enriched_title = Some(arxiv_meta.title);
                enriched_authors = arxiv_meta.authors;
                enriched_pub_date = arxiv_meta.publication_date;
                enriched_year = arxiv_meta.year;
                enriched_venue = arxiv_meta.venue;
                enriched_publisher = arxiv_meta.publisher;
                enriched_keywords = arxiv_meta.author_keywords;
                abstract_text = arxiv_meta.abstract_text;
                references = arxiv_meta.references;

                if let Some(tex) = arxiv_meta.tex_source {
                    fulltext_content = Some(tex);
                    fulltext_format = FulltextFormat::Tex;
                }

                if enriched_doi.is_none() && arxiv_meta.doi.is_some() {
                    enriched_doi = arxiv_meta.doi;
                }

                resolved_via_api = true;
            }
        }

        // Branch B: CrossRef DOI resolution (or DOI discovered from arXiv)
        if let Some(ref d) = enriched_doi {
            tracing::info!("Resolving via CrossRef DOI: {}", d);
            if let Ok(cr_meta) = self.crossref.fetch_by_doi(d) {
                if enriched_title.is_none() || !resolved_via_api {
                    enriched_title = Some(clean_title(&cr_meta.title));
                }
                if !cr_meta.authors.is_empty() && (!resolved_via_api || enriched_authors.is_empty())
                {
                    enriched_authors = cr_meta.authors;
                }
                if cr_meta.publication_date.is_some()
                    && (!resolved_via_api || enriched_pub_date.is_none())
                {
                    enriched_pub_date = cr_meta.publication_date;
                }
                if cr_meta.year.is_some() && (!resolved_via_api || enriched_year.is_none()) {
                    enriched_year = cr_meta.year;
                }
                if cr_meta.venue.is_some() && (!resolved_via_api || enriched_venue.is_none()) {
                    enriched_venue = cr_meta.venue;
                }
                if cr_meta.publisher.is_some() {
                    enriched_publisher = cr_meta.publisher;
                }
                if !cr_meta.author_keywords.is_empty() {
                    enriched_keywords.extend(cr_meta.author_keywords);
                    enriched_keywords.dedup();
                }
                if references.is_empty() && !cr_meta.references.is_empty() {
                    references = cr_meta.references;
                }

                resolved_via_api = true;
            }
        }

        // Branch C: Bibliographic search on CrossRef if title/author parsed from Mendeley
        if !resolved_via_api {
            if let Some((author_raw, year_opt, title_cand)) = &mendeley_parsed {
                tracing::info!("Searching CrossRef for bibliographic query: {}", title_cand);
                let first_author = author_raw.split(',').next().unwrap_or(author_raw).trim();
                if let Ok(Some(cr_meta)) =
                    self.crossref.search_bibliographic(title_cand, first_author)
                {
                    enriched_title = Some(cr_meta.title);
                    enriched_authors = cr_meta.authors;
                    enriched_pub_date = cr_meta.publication_date;
                    enriched_year = cr_meta.year.or(*year_opt);
                    enriched_venue = cr_meta.venue;
                    enriched_publisher = cr_meta.publisher;
                    enriched_doi = cr_meta.doi;
                    if !cr_meta.author_keywords.is_empty() {
                        enriched_keywords = cr_meta.author_keywords;
                    }
                    if !cr_meta.references.is_empty() {
                        references = cr_meta.references;
                    }
                    resolved_via_api = true;
                }
            }
        }

        // Step 4: Fallback to LLM Agent (Gemini Flash) if API resolution failed or metadata has gaps
        let needs_llm_fallback = !resolved_via_api
            || enriched_authors.is_empty()
            || enriched_venue.is_none()
            || enriched_publisher.is_none();

        if needs_llm_fallback {
            if let Some(ref llm) = self.llm {
                tracing::info!("Invoking Gemini Flash LLM metadata extraction fallback...");
                let snippet = format!(
                    "FRONT MATTER / HEADER TEXT:\n{}\n\nBIBLIOGRAPHY / REFERENCES SECTION:\n{}",
                    header_text, references_text
                );
                if let Ok(llm_meta) = llm.extract(&snippet) {
                    if enriched_title.is_none() || enriched_title.as_deref() == Some("Untitled") {
                        enriched_title = Some(llm_meta.title);
                    }
                    if !llm_meta.authors.is_empty() {
                        enriched_authors = llm_meta.authors;
                    }
                    if enriched_pub_date.is_none() || enriched_pub_date.as_deref() == Some("") {
                        enriched_pub_date = llm_meta.publication_date;
                    }
                    if enriched_year.is_none() {
                        enriched_year = llm_meta.year;
                    }
                    if enriched_venue.is_none() {
                        enriched_venue = llm_meta.venue;
                    }
                    if enriched_publisher.is_none() {
                        enriched_publisher = llm_meta.publisher;
                    }
                    if enriched_doi.is_none() {
                        enriched_doi = llm_meta.doi;
                    }
                    if enriched_arxiv.is_none() {
                        enriched_arxiv = llm_meta.arxiv_id;
                    }
                    if enriched_keywords.is_empty() {
                        enriched_keywords = llm_meta.author_keywords;
                    }
                    if references.is_empty() && !llm_meta.references.is_empty() {
                        references = llm_meta.references;
                    }
                }
            }
        }

        // Heuristic detection from header text if publisher or venue are still missing
        if enriched_publisher.is_none() {
            enriched_publisher = crate::publisher::detect_publisher_in_text(&header_text);
        }
        if enriched_venue.is_none() {
            enriched_venue = crate::publisher::detect_venue_in_text(&header_text);
        }

        // Step 5: Full text extraction if LaTeX was not available
        if fulltext_content.is_none() {
            let (fulltext, fmt) = extract_fulltext(path);
            fulltext_content = fulltext;
            fulltext_format = fmt;
        }

        // Final fallbacks for title and author if completely missing
        let final_title = enriched_title.unwrap_or_else(|| {
            mendeley_parsed
                .as_ref()
                .map(|(_, _, t)| t.clone())
                .unwrap_or_else(|| clean_title(&stem))
        });

        if enriched_authors.is_empty() {
            if let Some((author_raw, _, _)) = &mendeley_parsed {
                enriched_authors = crate::scanner::parse_authors_string(author_raw);
            } else {
                enriched_authors = vec![Author::new("", "Unknown")];
            }
        }

        let final_year =
            enriched_year.or_else(|| mendeley_parsed.as_ref().and_then(|(_, y, _)| *y));

        // Normalize venue into long title, short title, and publisher
        let mut final_venue = enriched_venue;
        let mut final_venue_short = None;
        let mut final_publisher = enriched_publisher;

        if let Some(ref v) = final_venue {
            let norm_v = crate::venue::normalize_venue(v);
            final_venue = Some(norm_v.name);
            final_venue_short = norm_v.short_name;
            if final_publisher.is_none() {
                final_publisher = norm_v.publisher;
            }
        }
        let final_publisher = final_publisher.map(|p| normalize_publisher(&p));

        // Normalize references and calculate reference simhashes
        for r in &mut references {
            if let Some(ref v) = r.venue {
                let norm_v = crate::venue::normalize_venue(v);
                r.venue = Some(norm_v.name);
                r.venue_short = norm_v.short_name;
            }
            if r.simhash.is_none() {
                r.simhash = Some(r.calculate_simhash());
            }
        }

        let first_author = enriched_authors.first().map(|a| a.last_name.as_str());
        let simhash = Some(crate::simhash::compute_paper_simhash(
            &final_title,
            first_author,
            final_year,
        ));

        let id = format!("{:016x}", compute_path_hash(path));

        let doc = Document {
            id,
            file_path: path.to_path_buf(),
            file_name,
            title: final_title,
            authors: enriched_authors,
            has_et_al: false,
            publication_date: enriched_pub_date,
            year: final_year,
            venue: final_venue,
            venue_short: final_venue_short,
            author_keywords: enriched_keywords,
            publisher: final_publisher,
            doi: enriched_doi,
            arxiv_id: enriched_arxiv,
            journal: None,
            volume: None,
            pages: None,
            abstract_text,
            text_content: fulltext_content.clone(),
            fulltext_content,
            fulltext_format,
            references,
            files,
            tags: Vec::new(),
            file_size_bytes,
            duplicate_paths: Vec::new(),
            simhash,
            processing_status: ProcessingStatus::Enriched,
        };

        // Save into SQLite
        self.db.upsert_document(&doc)?;
        // Update knowledge graph references
        let _ = self.db.resolve_reference_edges();

        Ok(doc)
    }

    /// Process a batch of PDFs
    pub fn process_batch(&self, pdf_paths: &[PathBuf]) -> Vec<Result<Document, EngineError>> {
        let mut results = Vec::new();
        for p in pdf_paths {
            results.push(self.process_document(p));
        }
        results
    }
}

/// Detects canonical file and any supplementary files in the same directory
fn detect_document_files(canonical_path: &Path, file_size_bytes: u64) -> Vec<DocumentFile> {
    let mut files = vec![DocumentFile {
        path: canonical_path.to_path_buf(),
        role: FileRole::Canonical,
        file_size_bytes,
    }];

    if let (Some(parent), Some(stem)) = (
        canonical_path.parent(),
        canonical_path.file_stem().and_then(|s| s.to_str()),
    ) {
        if let Ok(entries) = std::fs::read_dir(parent) {
            for entry in entries.flatten() {
                let candidate = entry.path();
                if candidate == canonical_path {
                    continue;
                }
                if let Some(cand_stem) = candidate.file_stem().and_then(|s| s.to_str()) {
                    let cand_lower = cand_stem.to_lowercase();
                    let stem_lower = stem.to_lowercase();
                    if cand_lower.starts_with(&stem_lower) {
                        let is_supp = cand_lower.contains("supp")
                            || cand_lower.contains("appendix")
                            || cand_lower.contains("si")
                            || cand_lower.contains("material");
                        if is_supp {
                            let size = std::fs::metadata(&candidate).map(|m| m.len()).unwrap_or(0);
                            files.push(DocumentFile {
                                path: candidate,
                                role: FileRole::Supplementary,
                                file_size_bytes: size,
                            });
                        }
                    }
                }
            }
        }
    }

    files
}

/// Extract text from first 2 pages using pdftotext
fn extract_pdf_header_text(path: &Path) -> (String, usize) {
    let total_pages = get_pdf_page_count(path).unwrap_or(1);
    let output = std::process::Command::new("pdftotext")
        .arg("-f")
        .arg("1")
        .arg("-l")
        .arg("2")
        .arg(path)
        .arg("-")
        .output();

    if let Ok(out) = output {
        if out.status.success() {
            let text = String::from_utf8_lossy(&out.stdout).to_string();
            return (text, total_pages);
        }
    }
    (String::new(), total_pages)
}

/// Extract references section from tail pages
fn extract_pdf_tail_text(path: &Path, total_pages: usize) -> String {
    let start_page = if total_pages > 4 { total_pages - 3 } else { 1 };
    let output = std::process::Command::new("pdftotext")
        .arg("-f")
        .arg(start_page.to_string())
        .arg("-l")
        .arg(total_pages.to_string())
        .arg(path)
        .arg("-")
        .output();

    if let Ok(out) = output {
        if out.status.success() {
            return String::from_utf8_lossy(&out.stdout).to_string();
        }
    }
    String::new()
}

/// Extract fulltext content, trying pure-Rust pdf_oxide first with pdftotext fallback
fn extract_fulltext(path: &Path) -> (Option<String>, FulltextFormat) {
    // Pure Rust pdf_oxide attempt
    if let Ok(doc) = pdf_oxide::PdfDocument::open(path) {
        if let Ok(page_count) = doc.page_count() {
            let mut text = String::new();
            for i in 0..page_count {
                if let Ok(page_text) = doc.extract_text(i) {
                    text.push_str(&page_text);
                    text.push('\n');
                }
            }
            if !text.trim().is_empty() {
                return (Some(text), FulltextFormat::Txt);
            }
        }
    }

    // Fallback to pdftotext CLI
    let output = std::process::Command::new("pdftotext")
        .arg(path)
        .arg("-")
        .output();

    if let Ok(out) = output {
        if out.status.success() {
            let text = String::from_utf8_lossy(&out.stdout).to_string();
            return (Some(text), FulltextFormat::Txt);
        }
    }
    (None, FulltextFormat::None)
}

fn extract_pdf_embedded_info(
    path: &Path,
) -> (Option<String>, Vec<Author>, Vec<String>, Option<i32>) {
    let output = std::process::Command::new("pdfinfo")
        .arg(path)
        .output()
        .ok();
    let mut title = None;
    let mut authors = Vec::new();
    let mut keywords = Vec::new();
    let mut year = None;

    if let Some(out) = output {
        if out.status.success() {
            let text = String::from_utf8_lossy(&out.stdout);
            for line in text.lines() {
                if let Some(val) = line.strip_prefix("Title:") {
                    let t = val.trim();
                    if !t.is_empty() && !t.ends_with(".pdf") {
                        title = Some(t.to_string());
                    }
                } else if let Some(val) = line.strip_prefix("Author:") {
                    let a = val.trim();
                    if !a.is_empty() {
                        authors = crate::scanner::parse_authors_string(a);
                    }
                } else if let Some(val) = line.strip_prefix("Keywords:") {
                    let kw = val.trim();
                    if !kw.is_empty() {
                        keywords = kw
                            .split(',')
                            .map(|s| s.trim().to_string())
                            .filter(|s| !s.is_empty())
                            .collect();
                    }
                } else if let Some(val) = line.strip_prefix("CreationDate:") {
                    let date_str = val.trim();
                    let yr_re = Regex::new(r"\b(19\d{2}|20\d{2})\b").unwrap();
                    if let Some(c) = yr_re.captures(date_str) {
                        year = c[1].parse().ok();
                    }
                }
            }
        }
    }
    (title, authors, keywords, year)
}

fn get_pdf_page_count(path: &Path) -> Option<usize> {
    let output = std::process::Command::new("pdfinfo")
        .arg(path)
        .output()
        .ok()?;
    if output.status.success() {
        let text = String::from_utf8_lossy(&output.stdout);
        for line in text.lines() {
            if let Some(rest) = line.strip_prefix("Pages:") {
                return rest.trim().parse().ok();
            }
        }
    }
    None
}

fn extract_doi_from_context(file_name: &str, text: &str) -> Option<String> {
    if let Some(cap) = DOI_RE.captures(file_name) {
        return Some(cap[1].to_string());
    }
    if let Some(cap) = DOI_RE.captures(text) {
        return Some(cap[1].to_string());
    }
    None
}

fn extract_arxiv_id_from_context(file_name: &str, text: &str) -> Option<String> {
    let stem = file_name.strip_suffix(".pdf").unwrap_or(file_name);
    static FILENAME_ARXIV_RE: LazyLock<Regex> =
        LazyLock::new(|| Regex::new(r"(?i)^(?:arxiv[._-]?)?(\d{4}\.\d{4,5}(?:v\d+)?)$").unwrap());
    if let Some(cap) = FILENAME_ARXIV_RE.captures(stem) {
        return Some(cap[1].to_string());
    }
    if let Some(cap) = ARXIV_RE.captures(file_name) {
        return Some(cap[1].to_string());
    }
    if let Some(cap) = ARXIV_RE.captures(text) {
        return Some(cap[1].to_string());
    }
    static ARXIV_URL_RE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(r"(?i)arxiv\.org/(?:abs|pdf)/(\d{4}\.\d{4,5}(?:v\d+)?)").unwrap()
    });
    if let Some(cap) = ARXIV_URL_RE.captures(text) {
        return Some(cap[1].to_string());
    }
    None
}

fn clean_title(title: &str) -> String {
    let unescaped = title
        .replace("&amp;", "&")
        .replace("&lt;", "<")
        .replace("&gt;", ">")
        .replace("&quot;", "\"")
        .replace("&#39;", "'")
        .replace("&apos;", "'")
        .replace("‐", "-")
        .replace("—", "-")
        .replace('_', " ");

    unescaped.split_whitespace().collect::<Vec<_>>().join(" ")
}

fn compute_path_hash(path: &Path) -> u64 {
    use std::collections::hash_map::DefaultHasher;
    use std::hash::{Hash, Hasher};
    let mut hasher = DefaultHasher::new();
    path.to_string_lossy().hash(&mut hasher);
    hasher.finish()
}
