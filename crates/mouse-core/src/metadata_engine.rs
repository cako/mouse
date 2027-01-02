use crate::arxiv::ArxivClient;
use crate::crossref::CrossRefClient;
use crate::db::Database;
use crate::isbn::{BookMetadata, IsbnClient};
use crate::llm_extractor::{GeminiExtractor, LlmExtractedMetadata, LlmProvider};
use crate::model::{
    Author, Document, DocumentFile, DocumentType, FileRole, FulltextFormat, ProcessingStatus,
    ReferenceNode,
};
use crate::openalex::{OpenAlexClient, OpenAlexMetadata};
use crate::publisher::normalize_publisher;
use crate::semantic_scholar::{SemanticScholarClient, SemanticScholarMetadata};
use regex::Regex;
use serde::{Deserialize, Serialize};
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

/// Structured error describing why local fulltext extraction failed for a document.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum FulltextExtractionError {
    FileMissing,
    InvalidFileHeader {
        expected: &'static str,
        detail: String,
    },
    NoTextLayer {
        format: &'static str,
    },
    ExtractorFailed {
        tool: &'static str,
        detail: String,
    },
}

impl std::fmt::Display for FulltextExtractionError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            FulltextExtractionError::FileMissing => write!(f, "file not found on disk"),
            FulltextExtractionError::InvalidFileHeader { expected, detail } => {
                write!(f, "invalid {expected} header ({detail})")
            }
            FulltextExtractionError::NoTextLayer { format } => {
                write!(f, "{format} has no embedded text layer (image-only scan)")
            }
            FulltextExtractionError::ExtractorFailed { tool, detail } => {
                write!(f, "{tool} failed: {detail}")
            }
        }
    }
}

impl std::error::Error for FulltextExtractionError {}

fn diagnose_invalid_header(path: &Path, is_djvu: bool) -> String {
    let len = std::fs::metadata(path).map(|m| m.len()).unwrap_or(0);
    if len == 0 {
        return "empty file".to_string();
    }
    if len < 32 {
        return format!("file too small ({len} bytes)");
    }

    if let Ok(mut file) = std::fs::File::open(path) {
        let mut buf = [0u8; 256];
        if let Ok(n) = std::io::Read::read(&mut file, &mut buf) {
            let prefix = String::from_utf8_lossy(&buf[..n])
                .trim_start()
                .to_lowercase();
            if prefix.starts_with("<!doctype")
                || prefix.starts_with("<html")
                || prefix.starts_with("<!--")
                || prefix.starts_with("<?xml")
                || prefix.starts_with("<head")
                || prefix.starts_with("<script")
            {
                return "HTML/XML web page saved with document extension".to_string();
            }
        }
    }

    if is_djvu {
        "missing AT&TFORM signature".to_string()
    } else {
        "missing %PDF- signature".to_string()
    }
}

fn validate_document_header(path: &Path) -> Result<(), FulltextExtractionError> {
    if !path.exists() {
        return Err(FulltextExtractionError::FileMissing);
    }
    if crate::model::check_pdf_file_health(path) == Some(false) {
        let is_djvu = crate::scanner::is_djvu_path(path);
        return Err(FulltextExtractionError::InvalidFileHeader {
            expected: if is_djvu { "DjVu" } else { "PDF" },
            detail: diagnose_invalid_header(path, is_djvu),
        });
    }
    Ok(())
}

fn first_error_line(stderr: &[u8], status: std::process::ExitStatus) -> String {
    let stderr_str = String::from_utf8_lossy(stderr);
    stderr_str
        .lines()
        .map(str::trim)
        .find(|line| !line.is_empty())
        .map(str::to_string)
        .unwrap_or_else(|| format!("exit status {status}"))
}

pub(crate) fn apply_local_fulltext_outcome_tags(
    doc: &mut Document,
    err: Option<&FulltextExtractionError>,
) -> bool {
    let original = doc.tags.clone();
    match err {
        None => {
            doc.tags
                .retain(|t| t != "file:corrupted" && t != "fulltext:no_text_layer");
        }
        Some(FulltextExtractionError::InvalidFileHeader { .. }) => {
            doc.tags.retain(|t| t != "fulltext:no_text_layer");
            if !doc.tags.iter().any(|t| t == "file:corrupted") {
                doc.tags.push("file:corrupted".to_string());
            }
        }
        Some(FulltextExtractionError::NoTextLayer { .. }) => {
            doc.tags.retain(|t| t != "file:corrupted");
            if !doc.tags.iter().any(|t| t == "fulltext:no_text_layer") {
                doc.tags.push("fulltext:no_text_layer".to_string());
            }
        }
        Some(
            FulltextExtractionError::FileMissing | FulltextExtractionError::ExtractorFailed { .. },
        ) => {}
    }
    doc.tags != original
}

fn extract_local_fulltext_for_doc(
    doc: &Document,
) -> Result<(String, FulltextFormat, bool), FulltextExtractionError> {
    validate_document_header(&doc.file_path)?;
    if doc.doc_type() == DocumentType::Book {
        if let Some(book_ft) = extract_book_toc_and_index(&doc.file_path) {
            return Ok((book_ft, FulltextFormat::Txt, true));
        }
    }
    extract_fulltext_detailed(&doc.file_path).map(|(text, fmt)| (text, fmt, false))
}

static DOI_RE: LazyLock<Regex> =
    LazyLock::new(|| Regex::new(r"(?i)\b(10\.\d{4,9}/[-._;()/:A-Za-z0-9]+)").unwrap());

static ARXIV_RE: LazyLock<Regex> = LazyLock::new(|| {
    Regex::new(r"(?i)(?:arxiv[:\s/]+|arxiv[._-])([a-z\-]+(?:\.[a-z\-]+)?/\d{7}(?:v\d+)?|\d{4}\.\d{4,5}(?:v\d+)?)").unwrap()
});

static PII_RE: LazyLock<Regex> =
    LazyLock::new(|| Regex::new(r"(?i)\bPII:?\s*([S0-9][0-9A-Za-z\(\)\-]{10,25})").unwrap());

static REF_SECTION_RE: LazyLock<Regex> = LazyLock::new(|| {
    Regex::new(r"(?i)\n\s*(?:(?:[0-9IVXABCDEF\.]+\s+)|(?:#+\s+)|(?:\\(?:sub)*section\*?\{))?(?:R\s*E\s*F\s*E\s*R\s*E\s*N\s*C\s*E\s*S|B\s*I\s*B\s*L\s*I\s*O\s*G\s*R\s*A\s*P\s*H\s*Y|R\s*E\s*F\s*E\s*R\s*Ê\s*N\s*C\s*I\s*A\s*S|LITERATURE\s+CITED|General\s+References)\}?\s*\n").unwrap()
});

static APP_SECTION_RE: LazyLock<Regex> = LazyLock::new(|| {
    Regex::new(r"(?i)\n\s*(?:[0-9IVXABCDEF\.]+\s+)?(?:A\s*P\s*P\s*E\s*N\s*D\s*I\s*X|A\s*P\s*Ê\s*N\s*D\s*I\s*C\s*E|ABOUT\s+THE\s+AUTHOR|BIOGRAPHY|AUTHOR\s+BIOGRAPHY|SUPPLEMENTARY\s+MATERIAL|SUPPORTING\s+INFORMATION)\b").unwrap()
});

static REF_BRACKET_ITEM_RE: LazyLock<Regex> =
    LazyLock::new(|| Regex::new(r"(?m)^\s*\[(\d{1,3})\]\s+\S").unwrap());

static APS_REF_START_RE: LazyLock<Regex> =
    LazyLock::new(|| Regex::new(r"(?m)^\s*@1#\s+\S").unwrap());

static REF_YEAR_RE: LazyLock<Regex> =
    LazyLock::new(|| Regex::new(r"\b(19\d{2}|20[0-2]\d)\b").unwrap());

pub struct MetadataEngine {
    crossref: CrossRefClient,
    openalex: OpenAlexClient,
    semantic_scholar: SemanticScholarClient,
    arxiv: ArxivClient,
    isbn_client: IsbnClient,
    llm: Option<GeminiExtractor>,
    embedder: Option<crate::embeddings::GeminiEmbeddingClient>,
    db: Database,
}

/// Result of online metadata enrichment, reporting the updated document and which sources succeeded.
#[derive(Debug, Clone)]
pub struct EnrichmentReport {
    pub document: Document,
    pub sources: Vec<String>,
}

/// Result of resolving a single DOI across CrossRef, OpenAlex, Semantic Scholar,
/// and optionally Gemini with Google Search Grounding.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct ResolvedDoiMetadata {
    pub title: String,
    pub authors: Vec<Author>,
    pub publication_date: Option<String>,
    pub year: Option<i32>,
    pub venue: Option<String>,
    pub publisher: Option<String>,
    pub doi: String,
    pub arxiv_id: Option<String>,
    pub abstract_text: Option<String>,
    pub author_keywords: Vec<String>,
    pub references: Vec<ReferenceNode>,
    pub global_citations: Option<i64>,
    pub source: String,
}

/// Normalizes venues and computes missing simhashes for a slice of references.
pub(crate) fn normalize_reference_nodes(refs: &mut [ReferenceNode]) {
    for r in refs {
        if let Some(ref v) = r.venue {
            let norm_v = crate::venue::normalize_venue_with_year(v, r.year);
            r.venue = Some(norm_v.name);
            r.venue_short = norm_v.short_name;
        }
        if r.simhash.is_none() {
            r.simhash = Some(r.calculate_simhash());
        }
    }
}

pub(crate) fn titles_compatible(local_t: &str, remote_t: &str) -> bool {
    let norm_local: String = local_t
        .chars()
        .filter(|c| c.is_alphanumeric())
        .flat_map(|c| c.to_lowercase())
        .collect();
    let norm_remote: String = remote_t
        .chars()
        .filter(|c| c.is_alphanumeric())
        .flat_map(|c| c.to_lowercase())
        .collect();
    norm_local == norm_remote
        || norm_local.contains(&norm_remote)
        || norm_remote.contains(&norm_local)
}

pub(crate) fn apply_openalex_metadata_to_doc(
    doc: &mut Document,
    oa: OpenAlexMetadata,
    already_resolved: bool,
) {
    if (!already_resolved || doc.title.is_empty() || doc.title == "Untitled")
        && !oa.title.is_empty()
    {
        doc.title = clean_title(&oa.title);
    }
    if !oa.authors.is_empty()
        && (!already_resolved || doc.authors.is_empty() || doc.authors[0].last_name == "Unknown")
    {
        doc.authors = oa.authors;
    }
    if oa.publication_date.is_some() {
        doc.publication_date = oa.publication_date;
    }
    if oa.year.is_some() {
        doc.year = oa.year;
    }
    if oa.venue.is_some() {
        doc.venue = oa.venue;
    }
    if oa.publisher.is_some() {
        doc.publisher = oa.publisher;
    }
    if doc.doi.is_none() && oa.doi.is_some() {
        doc.doi = oa.doi;
    }
    if doc.arxiv_id.is_none() && oa.arxiv_id.is_some() {
        doc.arxiv_id = oa.arxiv_id;
    }
    if !oa.author_keywords.is_empty() {
        doc.author_keywords.extend(oa.author_keywords);
        doc.author_keywords.dedup();
    }
    if doc.abstract_text.is_none() && oa.abstract_text.is_some() {
        doc.abstract_text = oa.abstract_text;
    }
}

pub(crate) fn apply_openalex_metadata_to_ref(
    r: &mut ReferenceNode,
    meta: &OpenAlexMetadata,
) -> bool {
    let mut identity_changed = false;
    let mut any_changed = false;
    if r.title
        .as_deref()
        .map(|t| t.trim().is_empty())
        .unwrap_or(true)
        && !meta.title.trim().is_empty()
        && meta.title != "Untitled"
    {
        r.title = Some(meta.title.clone());
        identity_changed = true;
        any_changed = true;
    }
    if r.authors.is_empty() && !meta.authors.is_empty() {
        r.authors = meta.authors.clone();
        identity_changed = true;
        any_changed = true;
    }
    if r.year.is_none() && meta.year.is_some() {
        r.year = meta.year;
        identity_changed = true;
        any_changed = true;
    }
    if r.venue
        .as_deref()
        .map(|v| v.trim().is_empty())
        .unwrap_or(true)
        && meta.venue.is_some()
    {
        r.venue = meta.venue.clone();
        identity_changed = true;
        any_changed = true;
    }
    if r.abstract_text
        .as_deref()
        .map(|a| a.trim().is_empty())
        .unwrap_or(true)
        && meta
            .abstract_text
            .as_deref()
            .map(|a| !a.trim().is_empty())
            .unwrap_or(false)
    {
        r.abstract_text = meta.abstract_text.clone();
        any_changed = true;
    }
    if r.global_citations.is_none() && meta.global_citations.is_some() {
        r.global_citations = meta.global_citations;
    }
    if identity_changed {
        r.simhash = Some(r.calculate_simhash());
    }
    any_changed
}

/// Counts references that have a non-empty title or meaningful `raw_citation` text.
fn count_rich_references(refs: &[ReferenceNode]) -> usize {
    refs.iter()
        .filter(|r| {
            r.title
                .as_deref()
                .map(|t| !t.trim().is_empty())
                .unwrap_or(false)
                || r.raw_citation
                    .as_deref()
                    .map(|s| s.trim().len() > 10)
                    .unwrap_or(false)
        })
        .count()
}

/// Returns `true` when `refs` is empty or mostly bare stubs lacking both a title
/// and meaningful `raw_citation` text (common with older IOP/CrossRef deposits).
pub fn references_are_sparse(refs: &[ReferenceNode]) -> bool {
    if refs.is_empty() {
        return true;
    }
    count_rich_references(refs) * 10 < refs.len() * 3
}

/// Returns `true` when `refs` is non-empty and at least 70% of entries have both
/// a non-empty `title` and at least one author — strong enough to accept directly
/// from CrossRef + OpenAlex without calling an LLM.
pub fn references_are_complete(refs: &[ReferenceNode]) -> bool {
    if refs.is_empty() {
        return false;
    }
    let complete = refs
        .iter()
        .filter(|r| {
            r.title
                .as_deref()
                .map(|t| !t.trim().is_empty())
                .unwrap_or(false)
                && !r.authors.is_empty()
        })
        .count();
    complete * 10 >= refs.len() * 7
}

pub(crate) fn apply_s2_metadata_to_doc(
    doc: &mut Document,
    s2: SemanticScholarMetadata,
    already_resolved: bool,
) {
    if (!already_resolved || doc.title.is_empty() || doc.title == "Untitled")
        && !s2.title.is_empty()
    {
        doc.title = clean_title(&s2.title);
    }
    if !s2.authors.is_empty()
        && (!already_resolved || doc.authors.is_empty() || doc.authors[0].last_name == "Unknown")
    {
        doc.authors = s2.authors;
    }
    if s2.publication_date.is_some() {
        doc.publication_date = s2.publication_date;
    }
    if s2.year.is_some() {
        doc.year = s2.year;
    }
    if s2.venue.is_some() {
        doc.venue = s2.venue;
    }
    if s2.publisher.is_some() {
        doc.publisher = s2.publisher;
    }
    if doc.doi.is_none() && s2.doi.is_some() {
        doc.doi = s2.doi;
    }
    if doc.arxiv_id.is_none() && s2.arxiv_id.is_some() {
        doc.arxiv_id = s2.arxiv_id;
    }
    if doc.abstract_text.is_none() && s2.abstract_text.is_some() {
        doc.abstract_text = s2.abstract_text;
    }
    if !s2.references.is_empty()
        && ((references_are_sparse(&doc.references) && !references_are_sparse(&s2.references))
            || s2.references.len() > doc.references.len())
    {
        doc.references = s2.references;
    }
}

pub(crate) fn apply_grounded_llm_metadata_to_doc(doc: &mut Document, meta: LlmExtractedMetadata) {
    if !meta.title.is_empty() && meta.title != "Untitled" {
        doc.title = clean_title(&meta.title);
    }
    if !meta.authors.is_empty() {
        doc.authors = meta.authors;
    }
    if meta.publication_date.is_some() {
        doc.publication_date = meta.publication_date;
    }
    if meta.year.is_some() {
        doc.year = meta.year;
    }
    if meta.venue.is_some() {
        doc.venue = meta.venue;
    }
    if meta.publisher.is_some() {
        doc.publisher = meta.publisher;
    }
    if doc.doi.is_none() && meta.doi.is_some() {
        doc.doi = meta.doi;
    }
    if doc.arxiv_id.is_none() && meta.arxiv_id.is_some() {
        doc.arxiv_id = meta.arxiv_id;
    }
    if !meta.author_keywords.is_empty() {
        doc.author_keywords.extend(meta.author_keywords);
        doc.author_keywords.dedup();
    }
    if doc.abstract_text.is_none() && meta.abstract_text.is_some() {
        doc.abstract_text = meta.abstract_text;
    }
}

/// Applies fetched arXiv LaTeX source (`.tex`) onto `doc`, replacing any local
/// `pdftotext_content` and setting `fulltext_format` to `FulltextFormat::Tex`.
pub(crate) fn apply_arxiv_tex_fulltext(
    doc: &mut Document,
    tex: String,
    mut bbl_refs: Vec<ReferenceNode>,
) {
    doc.tex_content = Some(tex.clone());
    doc.fulltext_content = Some(tex);
    doc.fulltext_format = FulltextFormat::Tex;
    doc.pdftotext_content = None;
    doc.tags.retain(|t| t != "arxiv:no_tex");
    if !bbl_refs.is_empty()
        && (references_are_sparse(&doc.references) || bbl_refs.len() > doc.references.len())
    {
        normalize_reference_nodes(&mut bbl_refs);
        doc.references = bbl_refs;
    }
}

impl MetadataEngine {
    pub fn new(db: Database) -> Self {
        let llm = GeminiExtractor::new().ok();
        let embedder = crate::embeddings::GeminiEmbeddingClient::new().ok();
        Self {
            crossref: CrossRefClient::new(),
            openalex: OpenAlexClient::new(),
            semantic_scholar: SemanticScholarClient::new(),
            arxiv: ArxivClient::new(),
            isbn_client: IsbnClient::new(),
            llm,
            embedder,
            db,
        }
    }

    pub fn db(&self) -> &Database {
        &self.db
    }

    /// Returns true if an LLM credential (`OPENROUTER_API_KEY`, `GEMINI_API_KEY`, or `GOOGLE_API_KEY`) was found.
    pub fn has_embedding_client(&self) -> bool {
        self.embedder.is_some()
    }

    /// Returns the active LLM provider name (`"OpenRouter"` or `"Gemini"`), if configured.
    pub fn llm_provider_name(&self) -> Option<&'static str> {
        self.llm.as_ref().map(|l| l.provider_name())
    }

    /// Returns the active embedding provider name (`"OpenRouter"` or `"Gemini"`), if configured.
    pub fn embedding_provider_name(&self) -> Option<&'static str> {
        self.embedder.as_ref().map(|e| e.provider_name())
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
        let (embedded_title, embedded_authors, embedded_keywords, embedded_year, raw_pdf_info) =
            extract_pdf_embedded_info(path);

        // Step 3: Extract text snippet from PDF header (pages 1-2) and bibliography (last pages)
        let (header_text, total_pages) = extract_pdf_header_text(path);
        let references_text = locate_and_extract_references_text(path, None).unwrap_or_else(|| {
            if total_pages > 1 {
                extract_pdf_tail_text(path, total_pages)
            } else {
                String::new()
            }
        });

        // Step 4: Scan for explicit identifiers (DOI, arXiv ID)
        let arxiv_id = extract_arxiv_id_from_context(&file_name, &header_text);
        let doi = extract_doi_from_context(&file_name, &header_text, Some(&raw_pdf_info));

        let mut enriched_title =
            embedded_title.filter(|t| crate::text_utils::is_plausible_title(t));
        let mut enriched_authors: Vec<Author> = embedded_authors
            .into_iter()
            .filter(|a| a.is_plausible())
            .collect();
        let mut enriched_year = extract_year_from_header_text(&header_text).or(embedded_year);
        let mut enriched_pub_date = enriched_year.map(|y| y.to_string());
        let mut enriched_venue = crate::publisher::detect_venue_in_text(&header_text);
        let mut enriched_publisher = crate::publisher::detect_publisher_in_text(&header_text);
        let mut enriched_keywords = embedded_keywords;
        let mut enriched_doi = doi.clone();
        let mut enriched_arxiv = arxiv_id.clone();

        if enriched_title.is_none() && !header_text.trim().is_empty() {
            enriched_title = extract_candidate_title_from_text(&header_text);
        }
        if enriched_authors.is_empty() && !header_text.trim().is_empty() {
            let candidates = extract_candidate_authors_from_text(&header_text);
            if !candidates.is_empty() && candidates.iter().all(|a| a.is_plausible()) {
                enriched_authors = candidates;
            }
        }

        // Fallback to identifiers already recorded in DB if text extraction missed them and doc is healthy
        let id_candidate = format!("{:016x}", compute_path_hash(path));
        if let Ok(Some(existing_doc)) = self.db.get_document(&id_candidate) {
            if !existing_doc.needs_attention() {
                if enriched_arxiv.is_none() && existing_doc.arxiv_id.is_some() {
                    enriched_arxiv = existing_doc.arxiv_id;
                }
                if enriched_doi.is_none() && existing_doc.doi.is_some() {
                    enriched_doi = existing_doc.doi;
                }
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

        // Branch B: DOI resolution across CrossRef -> OpenAlex -> Semantic Scholar
        if let Some(ref d) = enriched_doi.clone() {
            tracing::info!("Resolving via CrossRef DOI: {}", d);
            if let Ok(cr_meta) = self.crossref.fetch_by_doi(d) {
                if enriched_title
                    .as_deref()
                    .map(|local_t| titles_compatible(local_t, &cr_meta.title))
                    .unwrap_or(true)
                {
                    if enriched_title.is_none() || !resolved_via_api {
                        enriched_title = Some(clean_title(&cr_meta.title));
                    }
                    if !cr_meta.authors.is_empty()
                        && (!resolved_via_api || enriched_authors.is_empty())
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
                    if abstract_text.is_none() && cr_meta.abstract_text.is_some() {
                        abstract_text = cr_meta.abstract_text;
                    }

                    resolved_via_api = true;
                }
            }

            // CrossRef frequently omits abstracts and arXiv IDs (e.g. NeurIPS proceedings).
            // Backfill those from OpenAlex even when CrossRef resolved the DOI.
            if !resolved_via_api || abstract_text.is_none() || enriched_arxiv.is_none() {
                if resolved_via_api {
                    tracing::info!(
                        "CrossRef DOI {} missing abstract/arXiv ID; checking OpenAlex to backfill...",
                        d
                    );
                } else {
                    tracing::info!("CrossRef DOI unresolved; trying OpenAlex DOI: {}", d);
                }
                if let Ok(oa_meta) = self.openalex.fetch_by_doi(d) {
                    if enriched_title
                        .as_deref()
                        .map(|local_t| titles_compatible(local_t, &oa_meta.title))
                        .unwrap_or(true)
                    {
                        if !resolved_via_api {
                            if enriched_title.is_none() {
                                enriched_title = Some(clean_title(&oa_meta.title));
                            }
                            if !oa_meta.authors.is_empty() {
                                enriched_authors = oa_meta.authors;
                            }
                            if oa_meta.publication_date.is_some() {
                                enriched_pub_date = oa_meta.publication_date;
                            }
                            if oa_meta.year.is_some() {
                                enriched_year = oa_meta.year;
                            }
                            if oa_meta.venue.is_some() {
                                enriched_venue = oa_meta.venue;
                            }
                            if oa_meta.publisher.is_some() {
                                enriched_publisher = oa_meta.publisher;
                            }
                        }
                        if !oa_meta.author_keywords.is_empty() {
                            enriched_keywords.extend(oa_meta.author_keywords);
                            enriched_keywords.dedup();
                        }
                        if abstract_text.is_none() && oa_meta.abstract_text.is_some() {
                            abstract_text = oa_meta.abstract_text;
                        }
                        if enriched_arxiv.is_none() && oa_meta.arxiv_id.is_some() {
                            enriched_arxiv = oa_meta.arxiv_id;
                        }
                        resolved_via_api = true;
                    }
                }
            }

            if !resolved_via_api {
                tracing::info!(
                    "OpenAlex DOI unresolved; trying Semantic Scholar DOI: {}",
                    d
                );
                if let Ok(s2_meta) = self.semantic_scholar.fetch_by_doi(d) {
                    if enriched_title
                        .as_deref()
                        .map(|local_t| titles_compatible(local_t, &s2_meta.title))
                        .unwrap_or(true)
                    {
                        if enriched_title.is_none() || !resolved_via_api {
                            enriched_title = Some(clean_title(&s2_meta.title));
                        }
                        if !s2_meta.authors.is_empty() {
                            enriched_authors = s2_meta.authors;
                        }
                        if s2_meta.publication_date.is_some() {
                            enriched_pub_date = s2_meta.publication_date;
                        }
                        if s2_meta.year.is_some() {
                            enriched_year = s2_meta.year;
                        }
                        if s2_meta.venue.is_some() {
                            enriched_venue = s2_meta.venue;
                        }
                        if references_are_sparse(&references)
                            && !s2_meta.references.is_empty()
                            && !references_are_sparse(&s2_meta.references)
                        {
                            references = s2_meta.references;
                        }
                        if abstract_text.is_none() && s2_meta.abstract_text.is_some() {
                            abstract_text = s2_meta.abstract_text;
                        }
                        if enriched_arxiv.is_none() && s2_meta.arxiv_id.is_some() {
                            enriched_arxiv = s2_meta.arxiv_id;
                        }
                        resolved_via_api = true;
                    }
                }
            }
        }

        // Branch C: Bibliographic search across CrossRef -> OpenAlex -> Semantic Scholar
        // Guard against hijacking consortium/annual reports (e.g. Annual WIT Report, SEP Report)
        // with a parallel conference/journal paper sharing the same title.
        let consortium_report = if !resolved_via_api {
            crate::publisher::detect_consortium_report(&header_text)
        } else {
            None
        };
        if let Some(ref report) = consortium_report {
            tracing::info!(
                "Detected consortium report '{}'; skipping bibliographic API overwrite",
                report.venue
            );
            enriched_venue = Some(report.venue.clone());
            enriched_publisher = Some(report.publisher.clone());
            if report.year.is_some() {
                enriched_year = report.year;
                enriched_pub_date = report.year.map(|y| y.to_string());
            }
        }
        if !resolved_via_api && consortium_report.is_none() {
            if let Some(ref t) = enriched_title.clone() {
                if crate::text_utils::is_plausible_title(t) {
                    let author_last = enriched_authors
                        .first()
                        .filter(|a| a.is_plausible())
                        .map(|a| crate::text_utils::clean_author_token(&a.last_name))
                        .unwrap_or_default();
                    tracing::info!(
                        "Searching CrossRef for bibliographic query: {} ({})",
                        t,
                        author_last
                    );
                    let mut resolved_via_non_crossref = false;
                    if let Ok(Some(cr_meta)) = self.crossref.search_bibliographic(t, &author_last) {
                        enriched_title = Some(clean_title(&cr_meta.title));
                        enriched_authors = cr_meta.authors;
                        enriched_pub_date = cr_meta.publication_date;
                        enriched_year = cr_meta.year.or(enriched_year);
                        enriched_venue = cr_meta.venue;
                        enriched_publisher = cr_meta.publisher;
                        enriched_doi = cr_meta.doi;
                        if !cr_meta.author_keywords.is_empty() {
                            enriched_keywords = cr_meta.author_keywords;
                        }
                        if !cr_meta.references.is_empty() {
                            references = cr_meta.references;
                        }
                        if abstract_text.is_none() && cr_meta.abstract_text.is_some() {
                            abstract_text = cr_meta.abstract_text;
                        }
                        resolved_via_api = true;
                    } else if let Ok(Some(oa_meta)) =
                        self.openalex.search_bibliographic(t, &author_last)
                    {
                        enriched_title = Some(clean_title(&oa_meta.title));
                        if !oa_meta.authors.is_empty() {
                            enriched_authors = oa_meta.authors;
                        }
                        enriched_pub_date = oa_meta.publication_date.or(enriched_pub_date);
                        enriched_year = oa_meta.year.or(enriched_year);
                        enriched_venue = oa_meta.venue.or(enriched_venue);
                        enriched_publisher = oa_meta.publisher.or(enriched_publisher);
                        if oa_meta.doi.is_some() {
                            enriched_doi = oa_meta.doi;
                        }
                        if enriched_arxiv.is_none() {
                            enriched_arxiv = oa_meta.arxiv_id;
                        }
                        if !oa_meta.author_keywords.is_empty() {
                            enriched_keywords = oa_meta.author_keywords;
                        }
                        if abstract_text.is_none() {
                            abstract_text = oa_meta.abstract_text;
                        }
                        resolved_via_api = true;
                        resolved_via_non_crossref = true;
                    } else if let Ok(Some(s2_meta)) =
                        self.semantic_scholar.search_bibliographic(t, &author_last)
                    {
                        enriched_title = Some(clean_title(&s2_meta.title));
                        if !s2_meta.authors.is_empty() {
                            enriched_authors = s2_meta.authors;
                        }
                        enriched_pub_date = s2_meta.publication_date.or(enriched_pub_date);
                        enriched_year = s2_meta.year.or(enriched_year);
                        enriched_venue = s2_meta.venue.or(enriched_venue);
                        if s2_meta.doi.is_some() {
                            enriched_doi = s2_meta.doi;
                        }
                        if enriched_arxiv.is_none() {
                            enriched_arxiv = s2_meta.arxiv_id;
                        }
                        if !s2_meta.references.is_empty()
                            && references_are_sparse(&references)
                            && !references_are_sparse(&s2_meta.references)
                        {
                            references = s2_meta.references;
                        }
                        if abstract_text.is_none() {
                            abstract_text = s2_meta.abstract_text;
                        }
                        resolved_via_api = true;
                        resolved_via_non_crossref = true;
                    }

                    // OpenAlex does not return reference lists; if fallback resolved a DOI
                    // with empty references, follow up with CrossRef to populate them.
                    if resolved_via_non_crossref && references.is_empty() {
                        if let Some(ref d) = enriched_doi.clone() {
                            if let Ok(cr_meta) = self.crossref.fetch_by_doi(d) {
                                if enriched_title
                                    .as_deref()
                                    .map(|local_t| titles_compatible(local_t, &cr_meta.title))
                                    .unwrap_or(true)
                                    && !cr_meta.references.is_empty()
                                {
                                    references = cr_meta.references;
                                }
                            }
                        }
                    }
                }
            }
        }

        // Step 4: Fallback to LLM Agent (Gemini Flash) if API resolution failed or metadata has gaps / missing DOI
        let needs_llm_fallback = !resolved_via_api
            || enriched_doi.is_none()
            || enriched_authors.is_empty()
            || enriched_authors.iter().any(|a| !a.is_plausible())
            || enriched_title.is_none()
            || enriched_venue.is_none()
            || enriched_publisher.is_none();

        let mut enriched_by_gemini = false;
        if needs_llm_fallback {
            if let Some(ref llm) = self.llm {
                tracing::info!("Invoking Gemini Flash LLM metadata extraction fallback...");
                let snippet = format!(
                    "FRONT MATTER / HEADER TEXT:\n{}\n\nBIBLIOGRAPHY / REFERENCES SECTION:\n{}",
                    header_text, references_text
                );
                if let Ok(llm_meta) = llm.extract(&snippet) {
                    enriched_by_gemini = true;
                    if enriched_title.is_none() || enriched_title.as_deref() == Some("Untitled") {
                        enriched_title = Some(clean_title(&llm_meta.title));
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
                    if enriched_doi.is_none() && llm_meta.doi.is_some() {
                        enriched_doi = llm_meta.doi;
                    }
                    if enriched_arxiv.is_none() && llm_meta.arxiv_id.is_some() {
                        enriched_arxiv = llm_meta.arxiv_id;
                    }
                    if enriched_keywords.is_empty() {
                        enriched_keywords = llm_meta.author_keywords;
                    }
                    if references.is_empty() && !llm_meta.references.is_empty() {
                        references = llm_meta.references;
                    }

                    // If Gemini discovered a DOI, attempt CrossRef / OpenAlex / Semantic Scholar / Search Grounding verification
                    if !resolved_via_api {
                        if let Some(ref d) = enriched_doi.clone() {
                            if let Ok(cr_meta) = self.crossref.fetch_by_doi(d) {
                                if !cr_meta.title.is_empty() {
                                    enriched_title = Some(clean_title(&cr_meta.title));
                                }
                                if !cr_meta.authors.is_empty() {
                                    enriched_authors = cr_meta.authors;
                                }
                                if cr_meta.publication_date.is_some() {
                                    enriched_pub_date = cr_meta.publication_date;
                                }
                                if cr_meta.year.is_some() {
                                    enriched_year = cr_meta.year;
                                }
                                if cr_meta.venue.is_some() {
                                    enriched_venue = cr_meta.venue;
                                }
                                if cr_meta.publisher.is_some() {
                                    enriched_publisher = cr_meta.publisher;
                                }
                                if references.is_empty() && !cr_meta.references.is_empty() {
                                    references = cr_meta.references;
                                }
                                resolved_via_api = true;
                            } else if let Ok(oa_meta) = self.openalex.fetch_by_doi(d) {
                                if !oa_meta.title.is_empty() {
                                    enriched_title = Some(clean_title(&oa_meta.title));
                                }
                                if !oa_meta.authors.is_empty() {
                                    enriched_authors = oa_meta.authors;
                                }
                                if oa_meta.publication_date.is_some() {
                                    enriched_pub_date = oa_meta.publication_date;
                                }
                                if oa_meta.year.is_some() {
                                    enriched_year = oa_meta.year;
                                }
                                if oa_meta.venue.is_some() {
                                    enriched_venue = oa_meta.venue;
                                }
                                if oa_meta.publisher.is_some() {
                                    enriched_publisher = oa_meta.publisher;
                                }
                                if abstract_text.is_none() {
                                    abstract_text = oa_meta.abstract_text;
                                }
                                resolved_via_api = true;
                            } else if let Ok(s2_meta) = self.semantic_scholar.fetch_by_doi(d) {
                                if !s2_meta.title.is_empty() {
                                    enriched_title = Some(clean_title(&s2_meta.title));
                                }
                                if !s2_meta.authors.is_empty() {
                                    enriched_authors = s2_meta.authors;
                                }
                                if s2_meta.publication_date.is_some() {
                                    enriched_pub_date = s2_meta.publication_date;
                                }
                                if s2_meta.year.is_some() {
                                    enriched_year = s2_meta.year;
                                }
                                if s2_meta.venue.is_some() {
                                    enriched_venue = s2_meta.venue;
                                }
                                if references.is_empty() && !s2_meta.references.is_empty() {
                                    references = s2_meta.references;
                                }
                                if abstract_text.is_none() {
                                    abstract_text = s2_meta.abstract_text;
                                }
                                resolved_via_api = true;
                            } else if let Some(grounded) =
                                llm.lookup_doi_with_search(d).unwrap_or_else(|e| {
                                    tracing::warn!("Web search for {d} failed: {e}");
                                    None
                                })
                            {
                                if enriched_title.is_none()
                                    || enriched_title.as_deref() == Some("Untitled")
                                {
                                    enriched_title = Some(clean_title(&grounded.title));
                                }
                                if !grounded.authors.is_empty() && enriched_authors.is_empty() {
                                    enriched_authors = grounded.authors;
                                }
                                if enriched_pub_date.is_none() {
                                    enriched_pub_date = grounded.publication_date;
                                }
                                if enriched_year.is_none() {
                                    enriched_year = grounded.year;
                                }
                                if enriched_venue.is_none() {
                                    enriched_venue = grounded.venue;
                                }
                                if enriched_publisher.is_none() {
                                    enriched_publisher = grounded.publisher;
                                }
                                if abstract_text.is_none() {
                                    abstract_text = grounded.abstract_text;
                                }
                            }
                        }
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
        let final_title = enriched_title.unwrap_or_else(|| clean_title(&stem));

        if enriched_authors.is_empty() {
            enriched_authors = vec![Author::new("", "Unknown")];
        }

        let final_year = enriched_year;

        // Normalize venue into long title, short title, and publisher
        let mut final_venue = enriched_venue;
        let mut final_venue_short = None;
        let mut final_publisher = enriched_publisher;

        if let Some(ref v) = final_venue {
            let norm_v = crate::venue::normalize_venue_with_year(v, final_year);
            final_venue = Some(norm_v.name);
            final_venue_short = norm_v.short_name;
            if final_publisher.is_none() {
                final_publisher = norm_v.publisher;
            }
        }
        let final_publisher = final_publisher.map(|p| normalize_publisher(&p));
        if let Some(ref v) = final_venue {
            if crate::venue::is_thesis_venue(v) {
                final_venue = Some(crate::venue::normalize_thesis_venue(
                    v,
                    final_publisher.as_deref(),
                ));
            }
        }
        let is_thesis = final_venue
            .as_deref()
            .map(crate::venue::is_thesis_venue)
            .unwrap_or(false);
        if is_thesis && enriched_authors.len() > 1 {
            enriched_authors.truncate(1);
        }

        // Normalize references and calculate reference simhashes
        normalize_reference_nodes(&mut references);

        let first_author = enriched_authors.first().map(|a| a.last_name.as_str());
        let simhash = Some(crate::simhash::compute_paper_simhash(
            &final_title,
            first_author,
            final_year,
        ));

        let id = format!("{:016x}", compute_path_hash(path));

        let mut tags = Vec::new();
        if enriched_by_gemini {
            tags.push("enriched_by:gemini".to_string());
            tags.push("stage2:gemini".to_string());
        }
        if resolved_via_api {
            tags.push("enriched_by:api".to_string());
            tags.push("stage2:api".to_string());
        }

        let processing_status = if resolved_via_api || enriched_by_gemini {
            ProcessingStatus::Enriched
        } else {
            ProcessingStatus::Parsed
        };

        let isbn = extract_isbn_from_context(
            path,
            &file_name,
            &header_text,
            Some(&raw_pdf_info),
            Some(total_pages),
        );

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
            isbn,
            journal: None,
            volume: None,
            pages: None,
            abstract_text,
            text_content: None,
            fulltext_content: fulltext_content.clone(),
            fulltext_format,
            pdftotext_content: if fulltext_format == FulltextFormat::Txt {
                fulltext_content.clone()
            } else {
                None
            },
            tex_content: if fulltext_format == FulltextFormat::Tex {
                fulltext_content.clone()
            } else {
                None
            },
            decompiled_content: None,
            references,
            files,
            tags,
            file_size_bytes,
            duplicate_paths: Vec::new(),
            simhash,
            processing_status,
            document_type: DocumentType::Document,
            created_at: None,
        };

        // Save into SQLite
        self.db.upsert_document(&doc)?;
        // Update knowledge graph references
        let _ = self.db.resolve_reference_edges_for_doc(&doc.id);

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

    /// Stage 1 Action: Extracts title, authors, DOI, arXiv ID, and fulltext via pdftotext
    /// from the local PDF file.
    pub fn extract_local_info_and_fulltext(&self, doc: &Document) -> Result<Document, EngineError> {
        let path = &doc.file_path;
        if !path.exists() {
            return Err(EngineError::Extractor(format!(
                "File does not exist: {:?}",
                path
            )));
        }

        let mut updated = doc.clone();

        // 1. Embedded PDF metadata
        let (embedded_title, embedded_authors, embedded_keywords, embedded_year, raw_pdf_info) =
            extract_pdf_embedded_info(path);

        // 2. Header text from first 2 pages
        let (header_text, _pages) = extract_pdf_header_text(path);

        // 3. Scan for explicit identifiers (DOI, arXiv ID, ISBN)
        let arxiv_id = extract_arxiv_id_from_context(&updated.file_name, &header_text);
        let doi = extract_doi_from_context(&updated.file_name, &header_text, Some(&raw_pdf_info));
        let isbn = extract_isbn_from_context(
            path,
            &updated.file_name,
            &header_text,
            Some(&raw_pdf_info),
            None,
        );

        if updated.doi.is_none() && doi.is_some() {
            updated.doi = doi;
        }
        if updated.arxiv_id.is_none() && arxiv_id.is_some() {
            updated.arxiv_id = arxiv_id;
        }
        if updated.isbn.is_none() && isbn.is_some() {
            updated.isbn = isbn;
        }

        let is_book_hint = is_likely_book_path(path) || updated.isbn.is_some();
        let stem = path
            .file_stem()
            .map(|s| s.to_string_lossy().to_string())
            .unwrap_or_default();
        let (fn_title, fn_authors) = if is_book_hint {
            parse_book_filename_fallback(&stem)
        } else {
            (None, Vec::new())
        };

        let is_raw_book_stem = is_book_hint
            && !fn_authors.is_empty()
            && fn_title.is_some()
            && updated.title == clean_title(&stem);
        let matches_parsed_book_title = is_book_hint
            && !fn_authors.is_empty()
            && fn_title.as_deref() == Some(updated.title.as_str());

        if !matches_parsed_book_title
            && (is_raw_book_stem
                || updated.title.is_empty()
                || updated.title == "Untitled"
                || !crate::text_utils::is_plausible_title(&updated.title)
                || updated
                    .title
                    .to_lowercase()
                    .starts_with("unknown - unknown")
                || crate::model::is_raw_hash_filename(&updated.file_name))
        {
            if let Some(ref t) = embedded_title.filter(|t| is_valid_embedded_title(t)) {
                updated.title = clean_title(t);
            } else if let (Some(ref bt), true) = (&fn_title, !fn_authors.is_empty()) {
                updated.title = bt.clone();
            } else if let Some(t) = extract_candidate_title_from_text(&header_text) {
                updated.title = t;
            } else if let Some(ref bt) = fn_title {
                updated.title = bt.clone();
            }
        }

        if updated.authors.is_empty() || updated.authors.iter().any(|a| !a.is_plausible()) {
            let valid_emb: Vec<Author> = embedded_authors
                .into_iter()
                .filter(|a| a.is_plausible())
                .collect();
            if !fn_authors.is_empty() && fn_authors.len() > valid_emb.len() {
                updated.authors = fn_authors;
            } else if !valid_emb.is_empty() {
                updated.authors = valid_emb;
            } else {
                let valid_text = extract_candidate_authors_from_text(&header_text);
                if !valid_text.is_empty() {
                    updated.authors = valid_text;
                } else if !fn_authors.is_empty() {
                    updated.authors = fn_authors;
                }
            }
        }

        if updated.year.is_none() {
            if let Some(y) = extract_year_from_header_text(&header_text).or(embedded_year) {
                updated.year = Some(y);
                updated.publication_date = Some(y.to_string());
            }
        }

        if updated.venue.is_none() {
            updated.venue = crate::publisher::detect_venue_in_text(&header_text);
        }

        if updated.document_type == DocumentType::Document {
            updated.document_type = updated.infer_document_type();
        }
        if updated.document_type == DocumentType::Thesis && updated.authors.len() > 1 {
            updated.authors.truncate(1);
        }

        if !embedded_keywords.is_empty() {
            updated.author_keywords.extend(embedded_keywords);
            updated.author_keywords.dedup();
        }

        // 4. Full text extraction (ToC + Index for books to avoid huge blobs; full body for papers)
        match extract_local_fulltext_for_doc(&updated) {
            Ok((text, fmt, used_toc_index)) => {
                updated.pdftotext_content = Some(text.clone());
                if updated.tex_content.is_none() && updated.decompiled_content.is_none() {
                    updated.fulltext_content = Some(text);
                    updated.fulltext_format = fmt;
                }
                if used_toc_index && !updated.tags.iter().any(|t| t == "fulltext:toc_index") {
                    updated.tags.push("fulltext:toc_index".to_string());
                }
                apply_local_fulltext_outcome_tags(&mut updated, None);
            }
            Err(err) => {
                apply_local_fulltext_outcome_tags(&mut updated, Some(&err));
            }
        }
        if updated.tex_content.is_some() {
            updated.fulltext_format = FulltextFormat::Tex;
            if updated.fulltext_content.is_none() {
                updated.fulltext_content = updated.tex_content.clone();
            }
        }

        if !updated.tags.iter().any(|t| t == "extracted:local") {
            updated.tags.push("extracted:local".to_string());
        }
        if !updated.tags.iter().any(|t| t == "stage1:completed") {
            updated.tags.push("stage1:completed".to_string());
        }

        if updated.processing_status == ProcessingStatus::Unprocessed {
            updated.processing_status = ProcessingStatus::Parsed;
        }

        updated.simhash = Some(updated.calculate_simhash());

        self.db.upsert_document(&updated)?;

        Ok(updated)
    }

    /// Stage 2a Action: Populates and enriches document fields using CrossRef / arXiv APIs based on DOI or arXiv ID,
    /// including downloading arXiv LaTeX (.tex) fulltext if available. If identifiers are unresolved,
    /// routes to Gemini Flash LLM for comprehensive extraction.
    pub fn populate_from_identifiers(&self, doc: &Document) -> Result<Document, EngineError> {
        self.enrich_from_online_sources(doc, true)
            .map(|report| report.document)
    }

    /// Enriches `doc` from online sources (arXiv API/source, CrossRef DOI/search, and optionally Gemini LLM),
    /// returning the updated document along with the list of sources that supplied data.
    /// Persists `"enrich:api_attempted"` / `"enrich:gemini_attempted"` tags on unresolved documents so
    /// interrupted runs resume cleanly without re-querying already-processed items.
    pub fn enrich_from_online_sources(
        &self,
        doc: &Document,
        allow_llm: bool,
    ) -> Result<EnrichmentReport, EngineError> {
        self.enrich_from_online_sources_inner(doc, allow_llm, true)
    }

    fn enrich_from_online_sources_inner(
        &self,
        doc: &Document,
        allow_llm: bool,
        persist_failure: bool,
    ) -> Result<EnrichmentReport, EngineError> {
        let mut updated = doc.clone();
        let mut resolved = false;
        let mut sources: Vec<String> = Vec::new();

        // 1. Try arXiv if arxiv_id is present
        if let Some(ref aid) = updated.arxiv_id.clone() {
            tracing::info!("Populating from arXiv API: {}", aid);
            if let Ok(arxiv_meta) = self.arxiv.fetch(aid) {
                updated.title = clean_title(&arxiv_meta.title);
                if !arxiv_meta.authors.is_empty() {
                    updated.authors = arxiv_meta.authors;
                }
                if arxiv_meta.publication_date.is_some() {
                    updated.publication_date = arxiv_meta.publication_date;
                }
                if arxiv_meta.year.is_some() {
                    updated.year = arxiv_meta.year;
                }
                if arxiv_meta.venue.is_some() {
                    updated.venue = arxiv_meta.venue;
                }
                if arxiv_meta.publisher.is_some() {
                    updated.publisher = arxiv_meta.publisher;
                }
                if !arxiv_meta.author_keywords.is_empty() {
                    updated.author_keywords = arxiv_meta.author_keywords;
                }
                if arxiv_meta.abstract_text.is_some() {
                    updated.abstract_text = arxiv_meta.abstract_text;
                }
                if !arxiv_meta.references.is_empty()
                    && (updated.references.is_empty()
                        || arxiv_meta.references.len() > updated.references.len())
                {
                    updated.references = arxiv_meta.references;
                }
                if let Some(tex) = arxiv_meta.tex_source {
                    apply_arxiv_tex_fulltext(&mut updated, tex, Vec::new());
                    sources.push("arXiv .tex".to_string());
                }
                if updated.doi.is_none() && arxiv_meta.doi.is_some() {
                    updated.doi = arxiv_meta.doi;
                }
                sources.push("arXiv API".to_string());
                resolved = true;
            }
        }

        // 2. Try CrossRef, then OpenAlex, then Semantic Scholar if DOI is present (or found from arXiv)
        if let Some(ref d) = updated.doi.clone() {
            tracing::info!("Populating from CrossRef DOI: {}", d);
            if let Ok(cr_meta) = self.crossref.fetch_by_doi(d) {
                if !resolved || updated.title.is_empty() || updated.title == "Untitled" {
                    updated.title = clean_title(&cr_meta.title);
                }
                if !cr_meta.authors.is_empty()
                    && (!resolved
                        || updated.authors.is_empty()
                        || updated.authors[0].last_name == "Unknown")
                {
                    updated.authors = cr_meta.authors;
                }
                if cr_meta.publication_date.is_some() {
                    updated.publication_date = cr_meta.publication_date;
                }
                if cr_meta.year.is_some() {
                    updated.year = cr_meta.year;
                }
                if cr_meta.venue.is_some() {
                    updated.venue = cr_meta.venue;
                }
                if cr_meta.publisher.is_some() {
                    updated.publisher = cr_meta.publisher;
                }
                if !cr_meta.author_keywords.is_empty() {
                    updated.author_keywords.extend(cr_meta.author_keywords);
                    updated.author_keywords.dedup();
                }
                if updated.abstract_text.is_none() && cr_meta.abstract_text.is_some() {
                    updated.abstract_text = cr_meta.abstract_text;
                }
                if (updated.references.is_empty()
                    || cr_meta.references.len() > updated.references.len())
                    && !cr_meta.references.is_empty()
                {
                    updated.references = cr_meta.references;
                }
                sources.push("CrossRef (DOI)".to_string());
                resolved = true;

                // CrossRef frequently omits abstracts and arXiv IDs (e.g. NeurIPS proceedings).
                // Backfill those from OpenAlex even when CrossRef resolved the DOI.
                if updated.abstract_text.is_none() || updated.arxiv_id.is_none() {
                    tracing::info!(
                        "CrossRef DOI {} missing abstract/arXiv ID; checking OpenAlex to backfill...",
                        d
                    );
                    if let Ok(oa_meta) = self.openalex.fetch_by_doi(d) {
                        let mut backfilled = false;
                        if updated.abstract_text.is_none() && oa_meta.abstract_text.is_some() {
                            updated.abstract_text = oa_meta.abstract_text;
                            backfilled = true;
                        }
                        if updated.arxiv_id.is_none() && oa_meta.arxiv_id.is_some() {
                            updated.arxiv_id = oa_meta.arxiv_id;
                            backfilled = true;
                        }
                        if !oa_meta.author_keywords.is_empty() {
                            updated.author_keywords.extend(oa_meta.author_keywords);
                            updated.author_keywords.dedup();
                        }
                        if backfilled {
                            sources.push("OpenAlex (DOI backfill)".to_string());
                        }
                    }
                }
            } else {
                tracing::info!("CrossRef DOI {} unresolved; trying OpenAlex...", d);
                if let Ok(oa_meta) = self.openalex.fetch_by_doi(d) {
                    apply_openalex_metadata_to_doc(&mut updated, oa_meta, resolved);
                    sources.push("OpenAlex (DOI)".to_string());
                    resolved = true;
                } else {
                    tracing::info!("OpenAlex DOI {} unresolved; trying Semantic Scholar...", d);
                    if let Ok(s2_meta) = self.semantic_scholar.fetch_by_doi(d) {
                        apply_s2_metadata_to_doc(&mut updated, s2_meta, resolved);
                        sources.push("Semantic Scholar (DOI)".to_string());
                        resolved = true;
                    }
                }
            }
        }

        // 2b. Try ISBN lookup (CrossRef ISBN -> Open Library -> Google Books) when unresolved
        // or when earlier sources left the publication year missing.
        if !resolved || updated.year.is_none() {
            if let Some(ref isbn) = updated.isbn.clone() {
                tracing::info!("Populating from ISBN: {}", isbn);
                if let Ok(book_meta) = self.isbn_client.fetch_by_isbn(isbn) {
                    if !resolved && !book_meta.title.is_empty() && book_meta.title != "Untitled" {
                        updated.title = clean_title(&book_meta.title);
                    }
                    if (!resolved || updated.authors.is_empty()) && !book_meta.authors.is_empty() {
                        updated.authors = book_meta.authors;
                    }
                    if (!resolved || updated.publication_date.is_none())
                        && book_meta.publication_date.is_some()
                    {
                        updated.publication_date = book_meta.publication_date;
                    }
                    if (!resolved || updated.year.is_none()) && book_meta.year.is_some() {
                        updated.year = book_meta.year;
                    }
                    if (!resolved || updated.publisher.is_none()) && book_meta.publisher.is_some() {
                        updated.publisher = book_meta.publisher;
                    }
                    if updated.doi.is_none() && book_meta.doi.is_some() {
                        updated.doi = book_meta.doi;
                    }
                    if updated.abstract_text.is_none() && book_meta.abstract_text.is_some() {
                        updated.abstract_text = book_meta.abstract_text;
                    }
                    if !book_meta.subjects.is_empty() {
                        updated.author_keywords.extend(book_meta.subjects);
                        updated.author_keywords.dedup();
                    }
                    if !resolved && updated.document_type != DocumentType::BookChapter {
                        updated.document_type = DocumentType::Book;
                    }
                    sources.push(book_meta.source);
                    resolved = true;
                }
            }
        }

        // 3. Fallback: If neither DOI nor arXiv ID resolved, try CrossRef -> OpenAlex -> Semantic Scholar search.
        // Skip bibliographic title search for consortium/annual reports so they are not overwritten
        // by a parallel conference/journal paper sharing the same title.
        if !resolved {
            let report_text = updated
                .pdftotext_content
                .as_deref()
                .or(updated.fulltext_content.as_deref())
                .unwrap_or("");
            if let Some(report) = crate::publisher::detect_consortium_report(report_text) {
                updated.venue = Some(report.venue);
                if report.venue_short.is_some() {
                    updated.venue_short = report.venue_short;
                }
                updated.publisher = Some(report.publisher);
                if report.year.is_some() {
                    updated.year = report.year;
                    if updated.publication_date.is_none() {
                        updated.publication_date = report.year.map(|y| y.to_string());
                    }
                }
                updated.document_type = DocumentType::Report;
                sources.push("Consortium report (local)".to_string());
                resolved = true;
            }
        }

        if !resolved && updated.document_type != DocumentType::Report {
            let author_last = updated
                .authors
                .first()
                .filter(|a| a.is_plausible())
                .map(|a| crate::text_utils::clean_author_token(&a.last_name))
                .unwrap_or_default();

            if !updated.title.is_empty()
                && updated.title != "Untitled"
                && crate::text_utils::is_plausible_title(&updated.title)
            {
                tracing::info!(
                    "Searching CrossRef for: {} ({})",
                    updated.title,
                    author_last
                );
                let cr_res = if updated.document_type == DocumentType::Book {
                    self.crossref.search_book(&updated.title, &author_last)
                } else {
                    self.crossref
                        .search_bibliographic(&updated.title, &author_last)
                };
                if let Ok(Some(cr_meta)) = cr_res {
                    updated.title = clean_title(&cr_meta.title);
                    if !cr_meta.authors.is_empty() {
                        updated.authors = cr_meta.authors;
                    }
                    if cr_meta.publication_date.is_some() {
                        updated.publication_date = cr_meta.publication_date;
                    }
                    if cr_meta.year.is_some() {
                        updated.year = cr_meta.year;
                    }
                    if cr_meta.venue.is_some() {
                        updated.venue = cr_meta.venue;
                    }
                    if cr_meta.publisher.is_some() {
                        updated.publisher = cr_meta.publisher;
                    }
                    if cr_meta.doi.is_some() {
                        updated.doi = cr_meta.doi;
                    }
                    if !cr_meta.author_keywords.is_empty() {
                        updated.author_keywords = cr_meta.author_keywords;
                    }
                    if (updated.references.is_empty()
                        || cr_meta.references.len() > updated.references.len())
                        && !cr_meta.references.is_empty()
                    {
                        updated.references = cr_meta.references;
                    }
                    sources.push("CrossRef (search)".to_string());
                    resolved = true;
                } else if updated.document_type != DocumentType::Book {
                    let mut resolved_via_non_crossref = false;
                    if let Ok(Some(oa_meta)) = self
                        .openalex
                        .search_bibliographic(&updated.title, &author_last)
                    {
                        apply_openalex_metadata_to_doc(&mut updated, oa_meta, false);
                        sources.push("OpenAlex (search)".to_string());
                        resolved = true;
                        resolved_via_non_crossref = true;
                    } else if let Ok(Some(s2_meta)) = self
                        .semantic_scholar
                        .search_bibliographic(&updated.title, &author_last)
                    {
                        apply_s2_metadata_to_doc(&mut updated, s2_meta, false);
                        sources.push("Semantic Scholar (search)".to_string());
                        resolved = true;
                        resolved_via_non_crossref = true;
                    }

                    // OpenAlex does not return reference lists; if fallback resolved a DOI
                    // with empty references, follow up with CrossRef to populate them.
                    if resolved_via_non_crossref && updated.references.is_empty() {
                        if let Some(ref d) = updated.doi.clone() {
                            if let Ok(cr_meta) = self.crossref.fetch_by_doi(d) {
                                if titles_compatible(&updated.title, &cr_meta.title)
                                    && !cr_meta.references.is_empty()
                                {
                                    updated.references = cr_meta.references;
                                    sources.push("CrossRef (references)".to_string());
                                }
                            }
                        }
                    }
                }
            }
        }

        // 4. Fallback to Gemini (Google Search Grounding for orphan DOIs, then PDF text LLM extraction)
        let is_transient_err = |err: &EngineError| {
            let s = err.to_string();
            s.contains("402")
                || s.contains("429")
                || s.contains("ResourceExhausted")
                || s.contains("RESOURCE_EXHAUSTED")
                || s.contains("503")
                || s.contains("timeout")
                || s.contains("timed out")
                || s.contains("Network")
        };

        let mut resolved_via_gemini_search = false;
        if !resolved && allow_llm {
            if let Some(ref llm) = self.llm {
                // 4a. Orphan/unregistered DOI: try Gemini with Google Search Grounding first
                if updated.doi.is_some() {
                    let title_hint = (!updated.title.is_empty()
                        && updated.title != "Untitled"
                        && crate::text_utils::is_plausible_title(&updated.title))
                    .then_some(updated.title.as_str());
                    let author_hint = updated
                        .authors
                        .first()
                        .filter(|a| a.is_plausible())
                        .map(|a| a.last_name.as_str());

                    tracing::info!(
                        "DOI {:?} unresolved by CrossRef/OpenAlex/S2; trying Gemini Google Search Grounding...",
                        updated.doi
                    );
                    match llm.lookup_metadata_with_search(
                        updated.doi.as_deref(),
                        title_hint,
                        author_hint,
                        updated.isbn.as_deref(),
                    ) {
                        Ok(Some(grounded)) => {
                            let src_label = if llm.provider() == LlmProvider::OpenRouter {
                                "OpenRouter (Web Search)"
                            } else {
                                "Gemini (Google Search)"
                            };
                            apply_grounded_llm_metadata_to_doc(&mut updated, grounded);
                            sources.push(src_label.to_string());
                            resolved = true;
                            resolved_via_gemini_search = true;
                        }
                        Ok(None) => {}
                        Err(e) => {
                            let err = EngineError::Extractor(format!(
                                "Gemini search grounding failed: {e}"
                            ));
                            if is_transient_err(&err) || !updated.file_path.exists() {
                                if persist_failure && !is_transient_err(&err) {
                                    if !updated.tags.iter().any(|t| t == "enrich:api_attempted") {
                                        updated.tags.push("enrich:api_attempted".to_string());
                                    }
                                    if !updated.tags.iter().any(|t| t == "enrich:gemini_attempted")
                                    {
                                        updated.tags.push("enrich:gemini_attempted".to_string());
                                    }
                                    let _ = self.db.upsert_document(&updated);
                                }
                                return Err(err);
                            }
                            tracing::warn!(
                                "Gemini search grounding failed for {:?}, falling back to PDF extraction: {e}",
                                updated.doi
                            );
                        }
                    }
                }

                // 4b. PDF text LLM extraction fallback
                if !resolved && updated.file_path.exists() {
                    let llm_src = if llm.provider() == LlmProvider::OpenRouter {
                        "OpenRouter LLM"
                    } else {
                        "Gemini LLM"
                    };
                    tracing::info!("Identifiers unresolved; routing document to {llm_src}...");
                    match self.extract_with_llm(&updated) {
                        Ok(gemini_doc) => {
                            return Ok(EnrichmentReport {
                                document: gemini_doc,
                                sources: vec![llm_src.to_string()],
                            });
                        }
                        Err(e) => {
                            if persist_failure && !is_transient_err(&e) {
                                if !updated.tags.iter().any(|t| t == "enrich:api_attempted") {
                                    updated.tags.push("enrich:api_attempted".to_string());
                                }
                                if !updated.tags.iter().any(|t| t == "enrich:gemini_attempted") {
                                    updated.tags.push("enrich:gemini_attempted".to_string());
                                }
                                let _ = self.db.upsert_document(&updated);
                            }
                            return Err(e);
                        }
                    }
                }
            }
        }

        if !resolved {
            if persist_failure {
                if !updated.tags.iter().any(|t| t == "enrich:api_attempted") {
                    updated.tags.push("enrich:api_attempted".to_string());
                }
                if allow_llm
                    && self.llm.is_some()
                    && !updated.tags.iter().any(|t| t == "enrich:gemini_attempted")
                {
                    updated.tags.push("enrich:gemini_attempted".to_string());
                }
                let _ = self.db.upsert_document(&updated);
            }
            return Err(EngineError::Extractor(
                "Could not resolve metadata via DOI, arXiv, CrossRef, OpenAlex, Semantic Scholar, or Gemini."
                    .to_string(),
            ));
        }

        // Normalize venue & publisher
        if let Some(ref v) = updated.venue {
            let norm_v = crate::venue::normalize_venue_with_year(v, updated.year);
            updated.venue = Some(norm_v.name);
            updated.venue_short = norm_v.short_name;
            if updated.publisher.is_none() {
                updated.publisher = norm_v.publisher;
            }
        }
        updated.publisher = updated.publisher.map(|p| normalize_publisher(&p));
        if let Some(ref v) = updated.venue {
            if crate::venue::is_thesis_venue(v) {
                updated.venue = Some(crate::venue::normalize_thesis_venue(
                    v,
                    updated.publisher.as_deref(),
                ));
            }
        }

        // Normalize references simhashes
        normalize_reference_nodes(&mut updated.references);

        let first_author = updated.authors.first().map(|a| a.last_name.as_str());
        updated.simhash = Some(crate::simhash::compute_paper_simhash(
            &updated.title,
            first_author,
            updated.year,
        ));
        updated.processing_status = ProcessingStatus::Enriched;
        updated
            .tags
            .retain(|t| t != "enrich:api_attempted" && t != "enrich:gemini_attempted");

        if resolved_via_gemini_search {
            if !updated.tags.iter().any(|t| t == "enriched_by:gemini") {
                updated.tags.push("enriched_by:gemini".to_string());
            }
            if !updated.tags.iter().any(|t| t == "stage2:gemini") {
                updated.tags.push("stage2:gemini".to_string());
            }
        } else {
            if !updated.tags.iter().any(|t| t == "enriched_by:api") {
                updated.tags.push("enriched_by:api".to_string());
            }
            if !updated.tags.iter().any(|t| t == "stage2:api") {
                updated.tags.push("stage2:api".to_string());
            }
        }

        self.db.upsert_document(&updated)?;
        let _ = self.db.resolve_reference_edges_for_doc(&updated.id);

        Ok(EnrichmentReport {
            document: updated,
            sources,
        })
    }

    /// Resolves metadata for a single DOI across CrossRef, OpenAlex, Semantic Scholar,
    /// and optionally Gemini with Google Search Grounding (for unregistered/orphan DOIs).
    pub fn resolve_doi(
        &self,
        doi: &str,
        allow_search_grounding: bool,
    ) -> Result<ResolvedDoiMetadata, EngineError> {
        let clean_doi = crate::model::normalize_doi(doi);
        if clean_doi.is_empty() {
            return Err(EngineError::Extractor("Empty or invalid DOI".to_string()));
        }

        let finalize = |title: String,
                        authors: Vec<Author>,
                        publication_date: Option<String>,
                        year: Option<i32>,
                        raw_venue: Option<String>,
                        raw_publisher: Option<String>,
                        resolved_doi: Option<String>,
                        arxiv_id: Option<String>,
                        abstract_text: Option<String>,
                        author_keywords: Vec<String>,
                        mut references: Vec<ReferenceNode>,
                        global_citations: Option<i64>,
                        source: &str| {
            let mut venue = raw_venue;
            let mut publisher = raw_publisher;
            if let Some(ref v) = venue {
                let norm_v = crate::venue::normalize_venue_with_year(v, year);
                venue = Some(norm_v.name);
                if publisher.is_none() {
                    publisher = norm_v.publisher;
                }
            }
            publisher = publisher.map(|p| normalize_publisher(&p));
            normalize_reference_nodes(&mut references);

            ResolvedDoiMetadata {
                title: clean_title(&title),
                authors,
                publication_date,
                year,
                venue,
                publisher,
                doi: resolved_doi.unwrap_or_else(|| clean_doi.clone()),
                arxiv_id,
                abstract_text,
                author_keywords,
                references,
                global_citations,
                source: source.to_string(),
            }
        };

        if let Ok(cr) = self.crossref.fetch_by_doi(&clean_doi) {
            return Ok(finalize(
                cr.title,
                cr.authors,
                cr.publication_date,
                cr.year,
                cr.venue,
                cr.publisher,
                cr.doi,
                None,
                cr.abstract_text,
                cr.author_keywords,
                cr.references,
                cr.global_citations,
                "CrossRef (DOI)",
            ));
        }

        if let Ok(oa) = self.openalex.fetch_by_doi(&clean_doi) {
            return Ok(finalize(
                oa.title,
                oa.authors,
                oa.publication_date,
                oa.year,
                oa.venue,
                oa.publisher,
                oa.doi,
                oa.arxiv_id,
                oa.abstract_text,
                oa.author_keywords,
                Vec::new(),
                oa.global_citations,
                "OpenAlex (DOI)",
            ));
        }

        if let Ok(s2) = self.semantic_scholar.fetch_by_doi(&clean_doi) {
            return Ok(finalize(
                s2.title,
                s2.authors,
                s2.publication_date,
                s2.year,
                s2.venue,
                s2.publisher,
                s2.doi,
                s2.arxiv_id,
                s2.abstract_text,
                Vec::new(),
                s2.references,
                s2.global_citations,
                "Semantic Scholar (DOI)",
            ));
        }

        if allow_search_grounding {
            let llm = self.llm.as_ref().ok_or_else(|| {
                EngineError::Extractor(
                    "CrossRef, OpenAlex, and Semantic Scholar did not find this DOI, and no OPENROUTER_API_KEY, GEMINI_API_KEY, or GOOGLE_API_KEY was found for web search grounding."
                        .to_string(),
                )
            })?;
            let search_source = if llm.provider() == LlmProvider::OpenRouter {
                "OpenRouter (Web Search)"
            } else {
                "Gemini (Google Search)"
            };
            match llm.lookup_doi_with_search(&clean_doi) {
                Ok(Some(grounded)) => {
                    return Ok(finalize(
                        grounded.title,
                        grounded.authors,
                        grounded.publication_date,
                        grounded.year,
                        grounded.venue,
                        grounded.publisher,
                        grounded.doi,
                        grounded.arxiv_id,
                        grounded.abstract_text,
                        grounded.author_keywords,
                        grounded.references,
                        None,
                        search_source,
                    ));
                }
                Ok(None) => {
                    return Err(EngineError::Extractor(format!(
                        "DOI {clean_doi} was not found via CrossRef, OpenAlex, Semantic Scholar, or {search_source}."
                    )));
                }
                Err(e) => {
                    return Err(EngineError::Extractor(format!(
                        "CrossRef/OpenAlex/Semantic Scholar returned not found for {clean_doi}, and {search_source} failed: {e}"
                    )));
                }
            }
        }

        Err(EngineError::Extractor(format!(
            "DOI {clean_doi} not found in CrossRef, OpenAlex, or Semantic Scholar (re-run with Gemini search grounding to check web results)."
        )))
    }

    /// Resolves book metadata for a single ISBN-10 or ISBN-13 across local cache,
    /// CrossRef, Open Library, and Google Books while respecting per-API rate limits.
    pub fn resolve_isbn(&self, isbn: &str) -> Result<BookMetadata, EngineError> {
        let mut meta = self
            .isbn_client
            .fetch_by_isbn(isbn)
            .map_err(|e| EngineError::Extractor(e.to_string()))?;
        meta.title = clean_title(&meta.title);
        Ok(meta)
    }

    /// Fetches the original LaTeX source (.tex) directly from arXiv (using local cache),
    /// replaces any local `pdftotext_content`, and updates the database.
    pub fn fetch_arxiv_source_tex(&self, doc: &Document) -> Result<Document, EngineError> {
        let aid = doc.arxiv_id.as_deref().ok_or_else(|| {
            EngineError::Extractor(
                "No arXiv ID found on document. Run Stage 1 or 2a first.".to_string(),
            )
        })?;

        let (tex_opt, bbl_refs) = self.arxiv.download_latex_source(aid);
        let mut updated = doc.clone();

        if let Some(tex) = tex_opt {
            apply_arxiv_tex_fulltext(&mut updated, tex, bbl_refs);
            self.db.upsert_document(&updated)?;
            let _ = self.db.resolve_reference_edges_for_doc(&updated.id);
            Ok(updated)
        } else {
            if !updated.tags.iter().any(|t| t == "arxiv:no_tex") {
                updated.tags.push("arxiv:no_tex".to_string());
                let _ = self.db.upsert_document(&updated);
            }
            Err(EngineError::Extractor(format!(
                "arXiv does not provide LaTeX source for {aid}"
            )))
        }
    }

    /// Extracts plain text fulltext using pdftotext/djvutxt (or ToC + Index for Books) and updates database
    pub fn extract_pdftotext_only(&self, doc: &Document) -> Result<Document, EngineError> {
        let mut updated = doc.clone();
        match extract_local_fulltext_for_doc(doc) {
            Ok((text, fmt, used_toc_index)) => {
                updated.pdftotext_content = Some(text.clone());
                if updated.tex_content.is_none() && updated.decompiled_content.is_none() {
                    updated.fulltext_content = Some(text);
                    updated.fulltext_format = fmt;
                }
                if used_toc_index && !updated.tags.iter().any(|t| t == "fulltext:toc_index") {
                    updated.tags.push("fulltext:toc_index".to_string());
                }
                apply_local_fulltext_outcome_tags(&mut updated, None);
                self.db.upsert_document(&updated)?;

                Ok(updated)
            }
            Err(err) => {
                if apply_local_fulltext_outcome_tags(&mut updated, Some(&err)) {
                    let _ = self.db.upsert_document(&updated);
                }
                Err(EngineError::Extractor(format!(
                    "{}: {}",
                    doc.file_name, err
                )))
            }
        }
    }

    /// Decompiles a PDF into Mathpix Markdown (`.mmd`) using the Mathpix OCR API v3,
    /// storing it in `decompiled_content` (preferred over `pdftotext`, below arXiv `.tex`).
    ///
    /// Respects Mouse's cost-minimization guideline: skips documents that already have
    /// free arXiv LaTeX (`.tex`) source unless `force` is `true`.
    pub fn mathpix_decompile_pdf(
        &self,
        doc: &Document,
        force: bool,
    ) -> Result<(Document, crate::mathpix::MathpixPdfResult), crate::mathpix::MathpixError> {
        let client = crate::mathpix::MathpixClient::from_env()?;
        let path = doc.file_path.clone();
        let cache_key = doc.id.clone();

        let scan = if crate::scanner::is_pdf_path(&path) {
            crate::mathpix::detect_math_pages(&path)
        } else {
            None
        };

        if let Some(ref s) = scan {
            if s.math_pages.is_empty() && !force {
                let mut updated = doc.clone();
                updated.tags.retain(|t| t != "fulltext:mathpix_pending");
                if !updated
                    .tags
                    .iter()
                    .any(|t| t == "fulltext:mathpix_skipped_no_math")
                {
                    updated
                        .tags
                        .push("fulltext:mathpix_skipped_no_math".to_string());
                }
                let _ = self.db.upsert_document(&updated);
                return Ok((
                    updated,
                    crate::mathpix::MathpixPdfResult {
                        pdf_id: "skipped:no_math_pages".to_string(),
                        mmd: String::new(),
                        num_pages: 0,
                        cached: false,
                    },
                ));
            }
        }

        let selective_pages = scan
            .as_ref()
            .filter(|s| !s.math_pages.is_empty() && s.math_pages.len() < s.total_pages)
            .map(|s| s.math_pages.clone());

        let pages_for_call = selective_pages.clone();
        let path_for_call = path.clone();
        let res = match crate::http_client::run_blocking_safe(move || {
            client.convert_pdf_pages(
                &path_for_call,
                Some(&cache_key),
                force,
                pages_for_call.as_deref(),
            )
        }) {
            Ok(r) => r,
            Err(err @ crate::mathpix::MathpixError::MonthlyQuotaExceeded { .. }) => {
                let mut pending = doc.clone();
                if !pending.tags.iter().any(|t| t == "fulltext:mathpix_pending") {
                    pending.tags.push("fulltext:mathpix_pending".to_string());
                    let _ = self.db.upsert_document(&pending);
                }
                return Err(err);
            }
            Err(err) => return Err(err),
        };

        let final_mmd = if let (Some(ref s), Some(ref math_pages)) = (&scan, &selective_pages) {
            let local_pages: Vec<String> = (1..=s.total_pages)
                .map(|p| extract_pages_text(&path, p, p).unwrap_or_default())
                .collect();
            crate::mathpix::splice_mathpix_pages(&local_pages, math_pages, &res.mmd)
        } else {
            res.mmd.clone()
        };

        let mut updated = doc.clone();
        updated.decompiled_content = Some(final_mmd.clone());
        if updated.tex_content.is_none() {
            updated.fulltext_content = Some(final_mmd);
            updated.fulltext_format = FulltextFormat::Decompiled;
        }
        updated
            .tags
            .retain(|t| t != "fulltext:mathpix_pending" && t != "fulltext:mathpix_skipped_no_math");
        if !updated.tags.iter().any(|t| t == "fulltext:mathpix") {
            updated.tags.push("fulltext:mathpix".to_string());
        }
        let _ = self.db.upsert_document(&updated);
        Ok((updated, res))
    }

    /// Button 2 Action: Extracts metadata, identifiers (DOI/arXiv), and references from PDF text using Google Gemini LLM.
    /// If Gemini discovers a DOI or arXiv ID, it also queries CrossRef/arXiv to pull verified authoritative records.
    pub fn extract_with_llm(&self, doc: &Document) -> Result<Document, EngineError> {
        let llm = self.llm.as_ref().ok_or_else(|| {
            EngineError::Extractor(
                "No OPENROUTER_API_KEY, GEMINI_API_KEY, or GOOGLE_API_KEY found in environment, keyring, or .env"
                    .to_string(),
            )
        })?;

        let is_book = doc.doc_type() == DocumentType::Book;
        let (header_text, total_pages) = if is_book {
            let pages_cnt = get_pdf_page_count(&doc.file_path).unwrap_or(6);
            let front = extract_pages_text(&doc.file_path, 1, 6.min(pages_cnt.max(1)))
                .unwrap_or_else(|| extract_pdf_header_text(&doc.file_path).0);
            (truncate_utf8_chars(&front, 10_000).to_string(), pages_cnt)
        } else {
            extract_pdf_header_text(&doc.file_path)
        };
        let references_text = if is_book {
            String::new()
        } else {
            let fulltext_ref = doc
                .fulltext_content
                .as_deref()
                .or(doc.pdftotext_content.as_deref());
            locate_and_extract_references_text(&doc.file_path, fulltext_ref).unwrap_or_else(|| {
                if total_pages > 1 {
                    extract_pdf_tail_text(&doc.file_path, total_pages)
                } else {
                    String::new()
                }
            })
        };

        let snippet = format!(
            "FILENAME: {}\n\nFRONT MATTER / HEADER TEXT:\n{}\n\nBIBLIOGRAPHY / REFERENCES SECTION:\n{}",
            doc.file_name, header_text, references_text
        );

        let llm_meta = llm
            .extract(&snippet)
            .map_err(|e| EngineError::Extractor(format!("Gemini extraction failed: {e}")))?;

        let mut updated = doc.clone();
        if !llm_meta.title.is_empty() && llm_meta.title != "Untitled" {
            updated.title = clean_title(&llm_meta.title);
        }
        if !llm_meta.authors.is_empty() {
            updated.authors = llm_meta.authors;
        }
        if llm_meta.publication_date.is_some() {
            updated.publication_date = llm_meta.publication_date;
        }
        if llm_meta.year.is_some() {
            updated.year = llm_meta.year;
        }
        if llm_meta.venue.is_some() {
            updated.venue = llm_meta.venue;
        }
        if llm_meta.publisher.is_some() {
            updated.publisher = llm_meta.publisher;
        }
        if llm_meta.doi.is_some() {
            updated.doi = llm_meta.doi;
        }
        if llm_meta.arxiv_id.is_some() {
            updated.arxiv_id = llm_meta.arxiv_id;
        }
        if !llm_meta.author_keywords.is_empty() {
            updated.author_keywords = llm_meta.author_keywords;
        }
        if !llm_meta.references.is_empty() {
            updated.references = llm_meta.references;
        }
        if updated.isbn.is_some() && updated.document_type != DocumentType::BookChapter {
            updated.document_type = DocumentType::Book;
        }

        // Attempt official resolution: if an identifier was found, or via CrossRef bibliographic search by title & author
        if updated.doi.is_some()
            || updated.arxiv_id.is_some()
            || (!updated.title.is_empty() && updated.title != "Untitled")
        {
            if let Ok(report) = self.enrich_from_online_sources_inner(&updated, false, false) {
                return Ok(report.document);
            }
        }

        // Normalize venue & publisher
        if let Some(ref v) = updated.venue {
            let norm_v = crate::venue::normalize_venue_with_year(v, updated.year);
            updated.venue = Some(norm_v.name);
            updated.venue_short = norm_v.short_name;
            if updated.publisher.is_none() {
                updated.publisher = norm_v.publisher;
            }
        }
        updated.publisher = updated.publisher.map(|p| normalize_publisher(&p));
        if let Some(ref v) = updated.venue {
            if crate::venue::is_thesis_venue(v) {
                updated.venue = Some(crate::venue::normalize_thesis_venue(
                    v,
                    updated.publisher.as_deref(),
                ));
            }
        }

        normalize_reference_nodes(&mut updated.references);

        let first_author = updated.authors.first().map(|a| a.last_name.as_str());
        updated.simhash = Some(crate::simhash::compute_paper_simhash(
            &updated.title,
            first_author,
            updated.year,
        ));
        updated.processing_status = ProcessingStatus::Enriched;
        updated
            .tags
            .retain(|t| t != "enrich:api_attempted" && t != "enrich:gemini_attempted");

        if !updated.tags.iter().any(|t| t == "enriched_by:gemini") {
            updated.tags.push("enriched_by:gemini".to_string());
        }
        if !updated.tags.iter().any(|t| t == "stage2:gemini") {
            updated.tags.push("stage2:gemini".to_string());
        }

        self.db.upsert_document(&updated)?;
        let _ = self.db.resolve_reference_edges_for_doc(&updated.id);

        Ok(updated)
    }

    /// Generates 768-dimensional Google `gemini-embedding-2` embeddings (8k context)
    /// in batches and stores each chunk individually in SQLite (`document_chunks`) without averaging.
    pub fn generate_and_store_embedding(&self, doc: &Document) -> Result<Document, EngineError> {
        self.generate_and_store_embedding_with_batch_size(
            doc,
            crate::embeddings::DEFAULT_EMBED_BATCH_SIZE,
        )
    }

    /// Generates 768-dimensional Google `gemini-embedding-2` embeddings with an explicit batch size
    /// and stores each chunk individually in SQLite (`document_chunks`) without averaging.
    pub fn generate_and_store_embedding_with_batch_size(
        &self,
        doc: &Document,
        batch_size: usize,
    ) -> Result<Document, EngineError> {
        let embedder = self.embedder.as_ref().ok_or_else(|| {
            EngineError::Extractor(
                "No OPENROUTER_API_KEY, GEMINI_API_KEY, or GOOGLE_API_KEY found in environment, keyring, .env, or ~/.mouse/.env"
                    .to_string(),
            )
        })?;

        let chunks = prepare_document_chunks(doc);
        let vectors = embedder
            .embed_documents(&chunks, Some(batch_size.max(1)))
            .map_err(|e| EngineError::Extractor(format!("Gemini embedding failed: {e}")))?;

        let chunk_count = vectors.len();
        let indexed_chunks: Vec<(String, Vec<f32>)> =
            chunks.into_iter().zip(vectors.into_iter()).collect();

        self.db.save_document_chunks(
            &doc.id,
            crate::embeddings::EMBEDDING_MODEL_ID,
            &indexed_chunks,
        )?;

        let mut updated = doc.clone();
        updated.tags.retain(|t| !t.starts_with("vectorized"));
        updated.tags.push("vectorized".to_string());
        updated
            .tags
            .push(format!("vectorized:{}chunks", chunk_count));
        if !updated.tags.iter().any(|t| t == "embedded") {
            updated.tags.push("embedded".to_string());
        }

        self.db.upsert_document(&updated)?;
        Ok(updated)
    }

    /// Enriches a document's references using arXiv `.bbl`/`.bib` first, then the smart reference locator and Gemini LLM/Vision.
    pub fn enrich_document_references(&self, doc: &Document) -> Result<Document, EngineError> {
        self.enrich_document_references_with_options(doc, false, false)
            .map(|(d, _)| d)
    }

    /// Enriches a document's references with explicit mode controls:
    /// - `arxiv_only`: only try free arXiv `.bbl`/`.bib`/`.tex` extraction (skip Gemini LLM/Vision)
    /// - `force_replace`: replace existing references even if the new count is not strictly larger
    ///
    /// Returns `(updated_document, source_label)`.
    /// Batch-hydrates bare reference stubs that carry a DOI but lack a title or authors
    /// using OpenAlex (`filter=doi:...|...`, 50 DOIs per request). Returns the number of
    /// reference rows enriched.
    /// Batch-fetches OpenAlex metadata for a slice of DOIs (50 per request).
    pub fn fetch_openalex_works_by_dois(
        &self,
        dois: &[String],
    ) -> std::collections::HashMap<String, OpenAlexMetadata> {
        self.openalex.fetch_works_by_dois(dois)
    }

    /// Batch-fetches Semantic Scholar metadata for a slice of DOIs (up to 500 per POST).
    pub fn fetch_s2_works_by_dois(
        &self,
        dois: &[String],
    ) -> std::collections::HashMap<String, SemanticScholarMetadata> {
        self.semantic_scholar.fetch_works_by_dois(dois)
    }

    /// Searches OpenAlex by title and first author for bibliographic resolution.
    pub fn search_openalex_bibliographic(
        &self,
        title: &str,
        author: &str,
    ) -> Result<Option<OpenAlexMetadata>, crate::openalex::OpenAlexError> {
        self.openalex.search_bibliographic(title, author)
    }

    /// Fetches `referenced_works` OpenAlex IDs (`W...`) for a single DOI (free single-record call).
    pub fn fetch_openalex_referenced_work_ids(
        &self,
        doi: &str,
    ) -> Result<Vec<String>, crate::openalex::OpenAlexError> {
        self.openalex.fetch_referenced_work_ids(doi)
    }

    /// Fetches a single OpenAlex work by ID (`W...`) (free single-record call).
    pub fn fetch_openalex_work_by_id(
        &self,
        openalex_id: &str,
    ) -> Result<OpenAlexMetadata, crate::openalex::OpenAlexError> {
        self.openalex.fetch_work_by_id(openalex_id)
    }

    pub fn hydrate_sparse_doi_references(&self, refs: &mut [ReferenceNode]) -> usize {
        let missing_dois: Vec<String> = refs
            .iter()
            .filter(|r| {
                let needs_title = r
                    .title
                    .as_deref()
                    .map(|t| t.trim().is_empty())
                    .unwrap_or(true);
                let needs_authors = r.authors.is_empty();
                let needs_abstract = r.resolved_document_id.is_none()
                    && r.abstract_text
                        .as_deref()
                        .map(|a| a.trim().is_empty())
                        .unwrap_or(true);
                (needs_title || needs_authors || needs_abstract)
                    && r.doi
                        .as_deref()
                        .map(|d| !d.trim().is_empty())
                        .unwrap_or(false)
            })
            .filter_map(|r| r.doi.clone())
            .collect();

        if missing_dois.is_empty() {
            return 0;
        }

        let hydrated_map = self.openalex.fetch_works_by_dois(&missing_dois);
        if hydrated_map.is_empty() {
            return 0;
        }

        let mut updated_count = 0usize;
        for r in refs.iter_mut() {
            let Some(ref doi) = r.doi else {
                continue;
            };
            let key = crate::model::normalize_doi(doi);
            let Some(meta) = hydrated_map.get(&key) else {
                continue;
            };
            if apply_openalex_metadata_to_ref(r, meta) {
                updated_count += 1;
            }
        }
        updated_count
    }

    pub fn enrich_document_references_with_options(
        &self,
        doc: &Document,
        arxiv_only: bool,
        force_replace: bool,
    ) -> Result<(Document, String), EngineError> {
        let mut updated = doc.clone();
        let mut extracted_refs = Vec::new();
        let mut source_label = String::new();

        // 1. Free arXiv source (.bbl / \bibitem / .bib) first when arxiv_id is present
        if let Some(ref aid) = updated.arxiv_id.clone() {
            let (tex_opt, bbl_refs) = self.arxiv.download_latex_source(aid);
            if updated.tex_content.is_none() {
                if let Some(tex) = tex_opt {
                    updated.tex_content = Some(tex.clone());
                    if updated.fulltext_content.is_none() {
                        updated.fulltext_content = Some(tex);
                        updated.fulltext_format = FulltextFormat::Tex;
                    }
                    updated.tags.retain(|t| t != "arxiv:no_tex");
                }
            }
            if !bbl_refs.is_empty() {
                extracted_refs = bbl_refs;
                source_label = "arXiv .bbl/.bib".to_string();
            }
        }

        if extracted_refs.is_empty() && arxiv_only {
            return Err(EngineError::Extractor(format!(
                "No arXiv .bbl/.bib references found for \"{}\"",
                updated.title
            )));
        }

        // 2. CrossRef DOI + OpenAlex batch DOI hydration (free, ~1s, verified DOIs).
        //    Accept directly when >=70% of refs have both title and authors (e.g. IEEE, AGU,
        //    Royal Society). Otherwise stash as a fallback and fall through to LLM extraction
        //    (e.g. SEG/APS deposits that lack authors/DOIs).
        let mut crossref_fallback: Option<(Vec<ReferenceNode>, String)> = None;
        if extracted_refs.is_empty() {
            let mut candidate_refs = Vec::new();
            let mut candidate_label = String::new();
            if let Some(ref doc_doi) = updated.doi.clone().filter(|d| !d.trim().is_empty()) {
                match self.crossref.fetch_by_doi(doc_doi) {
                    Ok(cr) if !cr.references.is_empty() => {
                        candidate_refs = cr.references;
                        candidate_label = "CrossRef DOI".to_string();
                    }
                    Ok(_) => {}
                    Err(e) => {
                        tracing::warn!("CrossRef DOI ref lookup failed for {doc_doi}: {e}");
                    }
                }
            }
            if candidate_refs.is_empty() && !doc.references.is_empty() {
                candidate_refs = doc.references.clone();
                candidate_label = "OpenAlex DOI hydrate".to_string();
            }
            if !candidate_refs.is_empty() {
                let hydrated = self.hydrate_sparse_doi_references(&mut candidate_refs);
                if hydrated > 0 && !candidate_label.contains("OpenAlex") {
                    candidate_label = format!("{candidate_label} +{hydrated} OpenAlex");
                }
                if references_are_complete(&candidate_refs) {
                    extracted_refs = candidate_refs;
                    source_label = candidate_label;
                } else {
                    crossref_fallback = Some((candidate_refs, candidate_label));
                }
            }
        }

        // 3. Smart bibliography locator + chunked LLM text extraction
        let mut last_llm_err: Option<String> = None;
        let is_rate_limit_msg = |msg: &str| {
            let low = msg.to_lowercase();
            msg.contains("429")
                || low.contains("resourceexhausted")
                || low.contains("resource_exhausted")
                || low.contains("quota")
        };

        let has_local_source = updated.file_path.exists()
            || updated
                .fulltext_content
                .as_deref()
                .map(|s| s.len() > 80)
                .unwrap_or(false)
            || updated
                .pdftotext_content
                .as_deref()
                .map(|s| s.len() > 80)
                .unwrap_or(false);

        if extracted_refs.is_empty() && has_local_source {
            let llm = self.llm.as_ref().ok_or_else(|| {
                EngineError::Extractor(
                    "No OPENROUTER_API_KEY, GEMINI_API_KEY, or GOOGLE_API_KEY found in environment, keyring, or .env"
                        .to_string(),
                )
            })?;
            let is_openrouter = llm.provider() == LlmProvider::OpenRouter;

            let ref_text_opt = locate_bibliography_for_doc(&updated);

            if let Some(ref_text) =
                ref_text_opt.filter(|t| is_usable_extracted_text(t) && t.len() > 80)
            {
                tracing::info!(
                    "Extracting references from text (len={}) for \"{}\"",
                    ref_text.len(),
                    updated.title
                );
                match llm.extract_references_from_text(&ref_text) {
                    Ok(refs) if !refs.is_empty() => {
                        extracted_refs = refs;
                        source_label = if is_openrouter {
                            "OpenRouter text".to_string()
                        } else {
                            "Gemini text".to_string()
                        };
                    }
                    Ok(_) => {}
                    Err(e) => {
                        let es = e.to_string();
                        tracing::warn!(
                            "LLM text reference extraction failed for \"{}\": {es}",
                            updated.title
                        );
                        last_llm_err = Some(es);
                    }
                }
            }

            // 3. Fallback to visual OCR on tail pages if text extraction yielded nothing
            //    (skip if text extraction already hit a rate limit / quota error).
            //    Start with the last 3 pages, then step backwards in non-overlapping windows
            //    so references placed before appendices/plates (e.g. classic Geophysics papers)
            //    are still discovered without penalizing the common end-of-paper case.
            let hit_rate_limit = last_llm_err
                .as_deref()
                .map(is_rate_limit_msg)
                .unwrap_or(false);
            if extracted_refs.is_empty() && !hit_rate_limit && updated.file_path.exists() {
                tracing::info!(
                    "Falling back to LLM Vision OCR for references on \"{}\"",
                    updated.title
                );
                let total_pages = get_pdf_page_count(&updated.file_path).unwrap_or(1);
                for (start_page, end_page) in vision_fallback_page_windows(total_pages) {
                    let images = render_pdf_pages_to_png(&updated.file_path, start_page, end_page);
                    if images.is_empty() {
                        continue;
                    }
                    match llm.extract_references_from_images(&images) {
                        Ok(refs) if !refs.is_empty() => {
                            extracted_refs = refs;
                            source_label = if is_openrouter {
                                "OpenRouter vision".to_string()
                            } else {
                                "Gemini vision".to_string()
                            };
                            break;
                        }
                        Ok(_) => {
                            tracing::info!(
                                "No references found in pages {}-{} of \"{}\"; checking earlier window if available",
                                start_page,
                                end_page,
                                updated.title
                            );
                        }
                        Err(e) => {
                            let es = e.to_string();
                            tracing::warn!(
                                "LLM vision reference extraction failed for \"{}\" (pages {}-{}): {es}",
                                updated.title,
                                start_page,
                                end_page
                            );
                            last_llm_err = Some(es);
                            break;
                        }
                    }
                }
            }
        }

        // 4. Use the stashed CrossRef/OpenAlex fallback when local extraction yielded nothing
        //    (e.g. metadata-only documents with no PDF/fulltext, or failed local extraction).
        if extracted_refs.is_empty() {
            if let Some((fb_refs, fb_label)) = crossref_fallback {
                extracted_refs = fb_refs;
                source_label = fb_label;
            }
        }

        // Hydrate any remaining bare DOI-bearing reference stubs (missing title or authors) via OpenAlex.
        if !extracted_refs.is_empty() && !source_label.contains("OpenAlex") {
            let hydrated = self.hydrate_sparse_doi_references(&mut extracted_refs);
            if hydrated > 0 {
                if source_label.is_empty() {
                    source_label = format!("OpenAlex ({hydrated} hydrated)");
                } else {
                    source_label = format!("{source_label} +{hydrated} OpenAlex");
                }
            }
        }

        if extracted_refs.is_empty() {
            if let Some(err) = last_llm_err {
                return Err(EngineError::Extractor(format!(
                    "LLM reference extraction failed for \"{}\": {err}",
                    updated.title
                )));
            }
            if !updated.tags.iter().any(|t| t == "no_references_found") {
                updated.tags.push("no_references_found".to_string());
                let _ = self.db.upsert_document(&updated);
            }
            return Err(EngineError::Extractor(format!(
                "Could not extract any references for \"{}\"",
                updated.title
            )));
        }

        // Quality & non-regressing guards:
        // - Don't replace a rich existing list with a sparse/hallucinated one.
        // - Don't replace even a sparse list with a wildly inflated sparse LLM loop.
        // - Don't replace a larger list with a smaller one unless forced or upgrading sparse -> rich.
        let old_sparse = references_are_sparse(&doc.references);
        let new_sparse = references_are_sparse(&extracted_refs);
        if !force_replace && !doc.references.is_empty() {
            if !old_sparse && new_sparse {
                return Ok((
                    doc.clone(),
                    format!(
                        "kept existing (new {} refs were sparse/low-quality)",
                        extracted_refs.len()
                    ),
                ));
            }
            if old_sparse
                && new_sparse
                && extracted_refs.len() > doc.references.len().saturating_mul(3)
                && extracted_refs.len() > 25
            {
                return Ok((
                    doc.clone(),
                    format!(
                        "kept existing (rejected inflated sparse output: {} -> {})",
                        doc.references.len(),
                        extracted_refs.len()
                    ),
                ));
            }
        }

        let replacing_sparse = old_sparse && !new_sparse;
        if !force_replace
            && !replacing_sparse
            && !doc.references.is_empty()
            && extracted_refs.len() <= doc.references.len()
        {
            // Still persist OpenAlex hydration improvements if any titles/authors were filled in.
            let old_rich = count_rich_references(&doc.references);
            let new_rich = count_rich_references(&extracted_refs);
            if new_rich <= old_rich {
                return Ok((
                    doc.clone(),
                    format!(
                        "kept existing ({} >= {})",
                        doc.references.len(),
                        extracted_refs.len()
                    ),
                ));
            }
        }

        normalize_reference_nodes(&mut extracted_refs);

        updated.references = extracted_refs;
        updated.tags.retain(|t| t != "no_references_found");
        let ref_tag = if source_label.starts_with("arXiv") {
            "enriched_refs:arxiv"
        } else {
            "enriched_refs:gemini"
        };
        if !updated.tags.iter().any(|t| t == ref_tag) {
            updated.tags.push(ref_tag.to_string());
        }

        self.db.upsert_document(&updated)?;
        let _ = self.db.resolve_reference_edges_for_doc(&updated.id);

        Ok((updated, source_label))
    }
}

/// Chunks a document into 8k-token-aware semantic passages for `nomic-embed-text-v1.5`.
/// - Papers whose overview + cleaned body fit within `SINGLE_CHUNK_MAX_CHARS` (20,000 chars)
///   stay whole in a single chunk.
/// - Larger papers emit Chunk 0 as the overview anchor (Title, Authors, Year, Venue, Abstract)
///   followed by overlapping `MULTI_CHUNK_SIZE` (18,000 chars, 1,500 overlap) body passages.
/// Precedence for body text: 1. .tex (comments stripped), 2. decompiled, 3. pdftotext, 4. fallback.
pub fn prepare_document_chunks(doc: &Document) -> Vec<String> {
    const SINGLE_CHUNK_MAX_CHARS: usize = 20_000;
    const MULTI_CHUNK_SIZE: usize = 18_000;
    const MULTI_CHUNK_OVERLAP: usize = 1_500;
    const MIN_TRAILING_CHUNK_CHARS: usize = 3_000;
    const MAX_BODY_CHUNKS: usize = 64;

    let mut overview = format!("Title: {}\nAuthors: {}\n", doc.title, doc.display_authors());
    if let Some(y) = doc.year {
        overview.push_str(&format!("Year: {}\n", y));
    }
    if let Some(ref ven) = doc.venue {
        overview.push_str(&format!("Venue: {}\n", ven));
    }
    if let Some(ref abs) = doc.abstract_text {
        overview.push_str(&format!("Abstract: {}\n", abs));
    }

    let body_opt = if let Some(ref tex) = doc.tex_content {
        Some(crate::vector_search::strip_tex_comments(tex))
    } else if let Some(ref dec) = doc.decompiled_content {
        Some(crate::vector_search::strip_tex_comments(dec))
    } else if let Some(ref pdf) = doc.pdftotext_content {
        Some(pdf.clone())
    } else if let Some(ref ft) = doc.fulltext_content {
        if doc.fulltext_format == FulltextFormat::Tex
            || doc.fulltext_format == FulltextFormat::Decompiled
        {
            Some(crate::vector_search::strip_tex_comments(ft))
        } else {
            Some(ft.clone())
        }
    } else if let Some(ref tc) = doc.text_content {
        Some(tc.clone())
    } else if doc.file_path.exists() {
        extract_fulltext(&doc.file_path).0
    } else {
        None
    };

    let Some(fulltext) = body_opt else {
        return vec![overview];
    };

    let trimmed = fulltext.trim();
    if trimmed.is_empty() {
        return vec![overview];
    }

    let overview_chars = overview.chars().count();
    let body_chars: Vec<char> = trimmed.chars().collect();
    if overview_chars + body_chars.len() <= SINGLE_CHUNK_MAX_CHARS {
        return vec![format!("{overview}\n{trimmed}")];
    }

    let mut chunks = Vec::new();
    chunks.push(overview);

    let mut start = 0usize;
    let mut body_idx = 1usize;
    while start < body_chars.len() && body_idx <= MAX_BODY_CHUNKS {
        let mut end = (start + MULTI_CHUNK_SIZE).min(body_chars.len());
        // Avoid emitting a tiny trailing stub chunk: if what remains after `end` is small,
        // fold it into this chunk instead of creating a separate mostly-overlap chunk.
        if end < body_chars.len() && body_chars.len() - end < MIN_TRAILING_CHUNK_CHARS {
            end = body_chars.len();
        }
        let slice: String = body_chars[start..end].iter().collect();
        let clean_slice = slice.trim();
        if !clean_slice.is_empty() {
            chunks.push(format!(
                "Title: {}\nPassage {} (chars {}-{}):\n{}",
                doc.title, body_idx, start, end, clean_slice
            ));
            body_idx += 1;
        }
        if end == body_chars.len() {
            break;
        }
        start = end.saturating_sub(MULTI_CHUNK_OVERLAP);
    }

    chunks
}

/// Detects canonical file and any supplementary, presentation, or preprint sibling files in the same directory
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
            let stem_lower = stem.to_lowercase();
            for entry in entries.flatten() {
                let candidate = entry.path();
                if candidate == canonical_path || !candidate.is_file() {
                    continue;
                }
                let Some(cand_stem) = candidate.file_stem().and_then(|s| s.to_str()) else {
                    continue;
                };
                if !cand_stem.to_lowercase().starts_with(&stem_lower) {
                    continue;
                }
                let role = if crate::model::is_supplementary_path(&candidate) {
                    Some(FileRole::Supplementary)
                } else if crate::model::is_presentation_path(&candidate) {
                    Some(FileRole::Presentation)
                } else if crate::model::is_preprint_path(&candidate) {
                    Some(FileRole::Preprint)
                } else {
                    None
                };
                if let Some(role) = role {
                    let size = std::fs::metadata(&candidate).map(|m| m.len()).unwrap_or(0);
                    files.push(DocumentFile {
                        path: candidate,
                        role,
                        file_size_bytes: size,
                    });
                }
            }
        }
    }

    files
}

/// Check if extracted text from pdftotext is usable or corrupted/empty/Type-3 font gibberish
pub fn is_usable_extracted_text(text: &str) -> bool {
    let trimmed = text.trim();
    if trimmed.is_empty() {
        return false;
    }
    let alpha_count = trimmed.chars().filter(|c| c.is_alphabetic()).count();
    if alpha_count < 25 {
        return false;
    }
    let non_ws_count = trimmed.chars().filter(|c| !c.is_whitespace()).count();
    if non_ws_count > 0 && (alpha_count as f64 / non_ws_count as f64) < 0.40 {
        return false;
    }
    let common_tokens = [
        "the",
        "and",
        "of",
        "in",
        "to",
        "for",
        "with",
        "on",
        "at",
        "by",
        "from",
        "an",
        "abstract",
        "university",
        "department",
        "introduction",
        "paper",
        "data",
        "model",
        "results",
        "method",
        "seismic",
        "wave",
        "imaging",
        "analysis",
        "theory",
        "journal",
    ];
    let lower = trimmed.to_lowercase();
    let words: Vec<&str> = lower
        .split_whitespace()
        .map(|w| w.trim_matches(|c: char| !c.is_alphanumeric()))
        .filter(|w| !w.is_empty())
        .collect();
    if words.is_empty() {
        return false;
    }

    let mut matched_words = 0usize;
    let mut distinct_hits = std::collections::HashSet::new();
    for word in &words {
        if common_tokens.contains(word) {
            matched_words += 1;
            distinct_hits.insert(*word);
        }
    }

    if words.len() >= 50 {
        // Long documents must show a real stopword density, not accidental 2-letter hits
        // in tens of thousands of Type-3 CMap mojibake tokens.
        distinct_hits.len() >= 3 && (matched_words as f64 / words.len() as f64) >= 0.02
    } else {
        matched_words >= 1
    }
}

/// Fallback OCR for an inclusive 1-based page range.
/// Uses `pdftoppm`/`ddjvu` + `tesseract stdin stdout tsv` on Linux (or when present on `PATH`),
/// and native WinRT OCR (`Windows.Data.Pdf` + `Windows.Media.Ocr`) on Windows.
pub fn extract_pdf_pages_ocr(path: &Path, start_page: usize, end_page: usize) -> Option<String> {
    let pages = crate::ocr::recognize_pdf_pages(path, start_page, end_page)?;
    let combined = crate::ocr::ocr_pages_to_plain_text(&pages);
    (!combined.trim().is_empty()).then_some(combined)
}

/// Fallback OCR for page 1 using pdftoppm (or ddjvu for DjVu) piped directly into tesseract stdin/stdout (zero temp files)
pub fn extract_pdf_page1_ocr(path: &Path) -> Option<String> {
    extract_pdf_pages_ocr(path, 1, 1)
}

/// Extract plain text for an inclusive 1-based page range using pure-Rust `pdf_oxide`'s
/// full reading-order pipeline (`to_plain_text`, incl. XY-cut for multi-column layouts).
fn extract_pages_text_with_pdf_oxide(
    path: &Path,
    start_page: usize,
    end_page: usize,
) -> Option<String> {
    let doc = pdf_oxide::PdfDocument::open(path).ok()?;
    let page_count = doc.page_count().ok()?;
    if page_count == 0 {
        return None;
    }
    let start_idx = start_page.max(1).saturating_sub(1);
    if start_idx >= page_count {
        return None;
    }
    let end_idx = end_page.min(page_count);
    let options = pdf_oxide::converters::ConversionOptions::default();
    let mut text = String::new();
    for i in start_idx..end_idx {
        if let Ok(page_text) = doc
            .to_plain_text(i, &options)
            .or_else(|_| doc.extract_text(i))
        {
            text.push_str(&page_text);
            text.push('\n');
        }
    }
    (!text.trim().is_empty()).then_some(text)
}

/// Extract plain text for an inclusive 1-based page range from a PDF (pure-Rust `pdf_oxide` primary,
/// with Poppler `pdftotext` fallback) or DjVu (`djvutxt`).
pub(crate) fn extract_pages_text(
    path: &Path,
    start_page: usize,
    end_page: usize,
) -> Option<String> {
    let start = start_page.max(1);
    if end_page < start {
        return None;
    }

    if crate::scanner::is_djvu_path(path) {
        let page_spec = if start == end_page {
            start.to_string()
        } else {
            format!("{start}-{end_page}")
        };
        let output = std::process::Command::new("djvutxt")
            .arg(format!("-page={page_spec}"))
            .arg(path)
            .output()
            .ok()?;
        return output
            .status
            .success()
            .then(|| String::from_utf8_lossy(&output.stdout).to_string());
    }

    if let Some(text) = extract_pages_text_with_pdf_oxide(path, start, end_page) {
        return Some(text);
    }

    if let Ok(output) = std::process::Command::new("pdftotext")
        .arg("-f")
        .arg(start.to_string())
        .arg("-l")
        .arg(end_page.to_string())
        .arg(path)
        .arg("-")
        .output()
    {
        if output.status.success() {
            let text = String::from_utf8_lossy(&output.stdout).to_string();
            if !text.trim().is_empty() {
                return Some(text);
            }
        }
    }

    None
}

/// Extract text from first 2 pages using pdftotext/djvutxt, falling back to page 1 OCR if text is empty or corrupted
pub fn extract_pdf_header_text(path: &Path) -> (String, usize) {
    let total_pages = get_pdf_page_count(path).unwrap_or(1);
    let end_page = total_pages.min(2).max(1);

    if let Some(text) = extract_pages_text(path, 1, end_page) {
        if is_usable_extracted_text(&text) {
            return (text, total_pages);
        }
    }

    if let Some(ocr_text) = extract_pdf_pages_ocr(path, 1, end_page) {
        if is_usable_extracted_text(&ocr_text) {
            return (ocr_text, total_pages);
        }
    }

    (String::new(), total_pages)
}

/// Extract references section from tail pages
pub fn extract_pdf_tail_text(path: &Path, total_pages: usize) -> String {
    let end_page = total_pages.max(1);
    let start_page = if end_page > 4 { end_page - 3 } else { 1 };
    extract_pages_text(path, start_page, end_page).unwrap_or_default()
}

/// Estimates the number of cited references contained in an isolated bibliography snippet.
pub fn estimate_reference_count(bibliography_snippet: &str) -> usize {
    let trimmed = bibliography_snippet.trim();
    if trimmed.is_empty() {
        return 0;
    }

    let mut bracket_nums = std::collections::HashSet::new();
    for cap in REF_BRACKET_ITEM_RE.captures_iter(trimmed) {
        if let Some(m) = cap.get(1) {
            if let Ok(n) = m.as_str().parse::<usize>() {
                bracket_nums.insert(n);
            }
        }
    }
    if bracket_nums.len() >= 4 {
        return bracket_nums.len();
    }

    let mut paragraphs: Vec<String> = Vec::new();
    let mut cur: Vec<&str> = Vec::new();
    for line in trimmed.lines() {
        if line.trim().is_empty() {
            if !cur.is_empty() {
                paragraphs.push(cur.join("\n"));
                cur.clear();
            }
        } else {
            cur.push(line);
        }
    }
    if !cur.is_empty() {
        paragraphs.push(cur.join("\n"));
    }

    let start_idx = if paragraphs.first().map(|p| p.len() < 40).unwrap_or(false) {
        1
    } else {
        0
    };

    let mut count = 0usize;
    let mut non_cit_streak = 0usize;
    for para in paragraphs.iter().skip(start_idx) {
        let plen = para.len();
        if (30..=1500).contains(&plen) && REF_YEAR_RE.is_match(para) {
            if plen > 400 {
                let yrs = REF_YEAR_RE.find_iter(para).count();
                count += yrs.min(plen / 80 + 1).max(1);
            } else {
                count += 1;
            }
            non_cit_streak = 0;
        } else {
            non_cit_streak += 1;
            if count >= 4 && non_cit_streak >= 6 {
                break;
            }
        }
    }

    count
}

/// Locates the bibliography section for `doc`, preferring `pdftotext_content` or non-TeX
/// `fulltext_content` so short multi-file LaTeX stubs never hide the PDF's bibliography.
pub fn locate_bibliography_for_doc(doc: &Document) -> Option<String> {
    let text_candidate = doc.pdftotext_content.as_deref().or_else(|| {
        if doc.fulltext_format != FulltextFormat::Tex {
            doc.fulltext_content.as_deref()
        } else {
            None
        }
    });
    locate_and_extract_references_text(&doc.file_path, text_candidate)
}

/// Smart reference locator that finds and isolates the bibliography/references section from a PDF.
/// It first inspects available fulltext, and if absent or missing a clear header, performs a
/// targeted backwards-page scan using `pdftotext`.
pub fn locate_and_extract_references_text(path: &Path, fulltext: Option<&str>) -> Option<String> {
    // 1. Check fulltext if already extracted
    if let Some(ft) = fulltext {
        if ft.len() > 500 && is_usable_extracted_text(ft) {
            if let Some(snippet) = extract_references_snippet_from_text(ft) {
                return Some(snippet);
            }
        }
    }

    // 2. If not found in fulltext or fulltext missing, scan the PDF pages directly
    if path.exists() {
        let total_pages = get_pdf_page_count(path).unwrap_or(1);
        if total_pages <= 4 {
            let tail = extract_pdf_tail_text(path, total_pages);
            if is_usable_extracted_text(&tail) && !tail.trim().is_empty() {
                return Some(extract_references_snippet_from_text(&tail).unwrap_or(tail));
            }
        } else {
            // Scan backwards from total_pages down to (total_pages * 3 / 10).max(1), up to 25 pages back
            let min_page = (total_pages * 3 / 10).max(1);
            let check_start = total_pages;
            let check_limit = check_start.saturating_sub(25).max(min_page);

            for page in (check_limit..=check_start).rev() {
                if let Some(page_text) = extract_pages_text(path, page, page) {
                    let wrapped = format!("\n{page_text}\n");
                    if REF_SECTION_RE.is_match(&wrapped) {
                        // Found bibliography starting on `page`! Extract from `page` up to `page + 10`
                        let end_page = total_pages.min(page + 10);
                        if let Some(combined_text) = extract_pages_text(path, page, end_page) {
                            if is_usable_extracted_text(&combined_text) {
                                return Some(
                                    extract_references_snippet_from_text(&combined_text)
                                        .unwrap_or(combined_text),
                                );
                            }
                        }
                    }
                }
            }

            // Fallback: take the last 4 pages
            let tail = extract_pdf_tail_text(path, total_pages);
            if is_usable_extracted_text(&tail) && !tail.trim().is_empty() {
                return Some(extract_references_snippet_from_text(&tail).unwrap_or(tail));
            }
        }
    }

    None
}

/// Helper: isolates bibliography from text by slicing between the reference heading and the next appendix.
pub fn extract_references_snippet_from_text(text: &str) -> Option<String> {
    let matches: Vec<_> = REF_SECTION_RE.find_iter(text).collect();
    let start_pos = if !matches.is_empty() {
        // Skip occurrences in the first 25% of the document (e.g. Table of Contents or intro citations)
        let threshold = text.len() / 4;
        matches
            .iter()
            .find(|m| m.start() >= threshold)
            .or_else(|| matches.last())?
            .start()
    } else if let Some(m) = APS_REF_START_RE.find(text) {
        // Legacy APS/Physical Review papers omit a "References" heading and start with `@1# ...`.
        if m.start() >= text.len() / 2 {
            m.start()
        } else {
            return None;
        }
    } else {
        return None;
    };

    let remaining = &text[start_pos..];

    // Check where the references end (e.g. an Appendix or Author Biography)
    let cutoff = if remaining.len() > 100 {
        let mut offset = 100;
        while offset < remaining.len() && !remaining.is_char_boundary(offset) {
            offset += 1;
        }
        APP_SECTION_RE
            .find(&remaining[offset..])
            .map(|m| offset + m.start())
            .unwrap_or(remaining.len())
    } else {
        remaining.len()
    };

    let snippet = remaining[..cutoff].trim().to_string();
    if snippet.len() >= 80 {
        Some(snippet)
    } else {
        None
    }
}

/// Render a single DjVu page (1-based) to PNG bytes by piping `ddjvu` PPM output into a PNG encoder.
fn render_djvu_page_to_png(path: &Path, page: usize) -> Option<Vec<u8>> {
    const PNG_SIG: &[u8] = b"\x89PNG\r\n\x1a\n";
    let converters: &[(&str, &[&str])] = &[
        ("pnmtopng", &[]),
        ("magick", &["ppm:-", "png:-"]),
        ("convert", &["ppm:-", "png:-"]),
    ];

    for (bin, args) in converters {
        let Ok(mut ddjvu_child) = std::process::Command::new("ddjvu")
            .arg("-format=ppm")
            .arg("-scale=150")
            .arg(format!("-page={page}"))
            .arg(path)
            .stdout(std::process::Stdio::piped())
            .stderr(std::process::Stdio::null())
            .spawn()
        else {
            return None;
        };

        let Some(ddjvu_out) = ddjvu_child.stdout.take() else {
            let _ = ddjvu_child.wait();
            return None;
        };

        let conv_child = std::process::Command::new(bin)
            .args(*args)
            .stdin(ddjvu_out)
            .stdout(std::process::Stdio::piped())
            .stderr(std::process::Stdio::null())
            .spawn();

        let Ok(conv_child) = conv_child else {
            let _ = ddjvu_child.wait();
            continue;
        };

        let conv_out = conv_child.wait_with_output().ok();
        let ddjvu_status = ddjvu_child.wait().ok();

        if ddjvu_status.is_some_and(|s| s.success()) {
            if let Some(out) = conv_out {
                if out.status.success() && out.stdout.starts_with(PNG_SIG) {
                    return Some(out.stdout);
                }
            }
        }
    }

    None
}

/// Renders PDF (or DjVu) pages into PNG image bytes (150 DPI) using pdftoppm or ddjvu.
/// Computes non-overlapping tail-to-earlier PDF page windows `(start_page, end_page)` (1-indexed,
/// inclusive) for LLM vision reference extraction fallback.
///
/// The first window covers the last 3 pages (common case). If no references are found there (e.g.
/// scanned PDFs where `REFERENCES` precedes appendices or figure plates), subsequent windows step
/// backwards up to 11 trailing pages total.
fn vision_fallback_page_windows(total_pages: usize) -> Vec<(usize, usize)> {
    const FIRST_WINDOW: usize = 3;
    const STEP_WINDOW: usize = 4;
    const MAX_WINDOWS: usize = 3;

    if total_pages == 0 {
        return Vec::new();
    }

    let mut windows = Vec::new();
    let mut end = total_pages;
    for i in 0..MAX_WINDOWS {
        if end == 0 {
            break;
        }
        let width = if i == 0 { FIRST_WINDOW } else { STEP_WINDOW };
        let start = end.saturating_sub(width - 1).max(1);
        windows.push((start, end));
        if start == 1 {
            break;
        }
        end = start - 1;
    }
    windows
}

pub fn render_pdf_pages_to_png(path: &Path, start_page: usize, end_page: usize) -> Vec<Vec<u8>> {
    if crate::scanner::is_djvu_path(path) {
        let start = start_page.max(1);
        if end_page < start {
            return Vec::new();
        }
        return (start..=end_page)
            .filter_map(|p| render_djvu_page_to_png(path, p))
            .collect();
    }

    let temp_dir = std::env::temp_dir().join(format!("mouse_ocr_{:016x}", compute_path_hash(path)));
    let _ = std::fs::create_dir_all(&temp_dir);
    let output_prefix = temp_dir.join("page");

    let status = std::process::Command::new("pdftoppm")
        .arg("-png")
        .arg("-r")
        .arg("150")
        .arg("-f")
        .arg(start_page.to_string())
        .arg("-l")
        .arg(end_page.to_string())
        .arg(path)
        .arg(&output_prefix)
        .status();

    let mut images = Vec::new();
    if status.map(|s| s.success()).unwrap_or(false) {
        if let Ok(entries) = std::fs::read_dir(&temp_dir) {
            let mut paths: Vec<_> = entries
                .flatten()
                .map(|e| e.path())
                .filter(|p| p.extension().map(|e| e == "png").unwrap_or(false))
                .collect();
            paths.sort();
            for p in paths {
                if let Ok(bytes) = std::fs::read(&p) {
                    images.push(bytes);
                }
            }
        }
    }

    let _ = std::fs::remove_dir_all(&temp_dir);
    images
}

/// Extract fulltext content with structured error diagnostics.
/// Uses `djvutxt` for DjVu files, or pure-Rust `pdf_oxide` with `pdftotext` fallback for PDFs.
pub fn extract_fulltext_detailed(
    path: &Path,
) -> Result<(String, FulltextFormat), FulltextExtractionError> {
    validate_document_header(path)?;

    if crate::scanner::is_djvu_path(path) {
        let out = std::process::Command::new("djvutxt")
            .arg(path)
            .output()
            .map_err(|e| FulltextExtractionError::ExtractorFailed {
                tool: "djvutxt",
                detail: e.to_string(),
            })?;
        if !out.status.success() {
            return Err(FulltextExtractionError::ExtractorFailed {
                tool: "djvutxt",
                detail: first_error_line(&out.stderr, out.status),
            });
        }
        let text = String::from_utf8_lossy(&out.stdout).to_string();
        if !is_usable_extracted_text(&text) {
            return Err(FulltextExtractionError::NoTextLayer { format: "DjVu" });
        }
        return Ok((text, FulltextFormat::Txt));
    }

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
            if is_usable_extracted_text(&text) {
                return Ok((text, FulltextFormat::Txt));
            }
        }
    }

    // Fallback to pdftotext CLI
    let out = std::process::Command::new("pdftotext")
        .arg(path)
        .arg("-")
        .output()
        .map_err(|e| FulltextExtractionError::ExtractorFailed {
            tool: "pdftotext",
            detail: e.to_string(),
        })?;

    if !out.status.success() {
        return Err(FulltextExtractionError::ExtractorFailed {
            tool: "pdftotext",
            detail: first_error_line(&out.stderr, out.status),
        });
    }

    let text = String::from_utf8_lossy(&out.stdout).to_string();
    if !is_usable_extracted_text(&text) {
        return Err(FulltextExtractionError::NoTextLayer { format: "PDF" });
    }
    Ok((text, FulltextFormat::Txt))
}

/// Extract fulltext content: uses `djvutxt` for DjVu files, or pure-Rust `pdf_oxide` with `pdftotext` fallback for PDFs.
pub fn extract_fulltext(path: &Path) -> (Option<String>, FulltextFormat) {
    match extract_fulltext_detailed(path) {
        Ok((text, fmt)) => (Some(text), fmt),
        Err(_) => (None, FulltextFormat::None),
    }
}

fn truncate_utf8_chars(s: &str, max_bytes: usize) -> &str {
    if s.len() <= max_bytes {
        return s;
    }
    let mut end = max_bytes;
    while end > 0 && !s.is_char_boundary(end) {
        end -= 1;
    }
    &s[..end]
}

fn is_likely_book_path(path: &Path) -> bool {
    if path.components().any(|c| {
        matches!(c, std::path::Component::Normal(s) if s.to_string_lossy().eq_ignore_ascii_case("books"))
    }) {
        return true;
    }
    path.file_name()
        .and_then(|f| f.to_str())
        .and_then(crate::isbn::extract_isbn_from_filename)
        .is_some()
}

pub(crate) fn parse_book_filename_fallback(stem: &str) -> (Option<String>, Vec<Author>) {
    let mut cleaned = stem.trim().trim_end_matches('-').trim().to_string();
    if let Some(idx) = cleaned.rfind(" - ") {
        let tail = cleaned[idx + 3..].trim();
        if tail.is_empty()
            || tail.eq_ignore_ascii_case("free")
            || tail.eq_ignore_ascii_case("noisbn")
            || crate::isbn::normalize_isbn(tail).is_some()
        {
            cleaned = cleaned[..idx].trim().to_string();
        }
    }

    let parts: Vec<&str> = cleaned.split(" - ").collect();
    let (lhs_opt, rhs_opt): (Option<&str>, Option<String>) =
        if parts.len() >= 3 && crate::isbn::normalize_isbn(parts[1].trim()).is_some() {
            (Some(parts[0].trim()), Some(parts[2..].join(" - ")))
        } else if let Some((lhs, rhs)) = cleaned.split_once(" - ") {
            (Some(lhs.trim()), Some(rhs.trim().to_string()))
        } else {
            (None, None)
        };

    if let (Some(lhs_trim), Some(rhs_trim)) = (lhs_opt, rhs_opt) {
        let looks_like_authors = lhs_trim.contains(';')
            || lhs_trim.contains(',')
            || lhs_trim.split_whitespace().count() <= 4;
        if looks_like_authors && !rhs_trim.trim().is_empty() {
            let authors: Vec<Author> = lhs_trim
                .split(';')
                .map(str::trim)
                .filter(|s| !s.is_empty())
                .map(Author::parse)
                .filter(|a| a.is_plausible())
                .collect();
            if !authors.is_empty() {
                return (Some(clean_title(rhs_trim.trim())), authors);
            }
        }
    }

    (Some(clean_title(&cleaned)), Vec::new())
}

pub(crate) fn extract_toc_snippet_from_text(text: &str) -> Option<String> {
    static TOC_HEADING_RE: LazyLock<Regex> =
        LazyLock::new(|| Regex::new(r"(?im)^\s*(?:table\s+of\s+)?contents\b").unwrap());
    let m = TOC_HEADING_RE.find(text)?;
    let snippet = truncate_utf8_chars(&text[m.start()..], 25_000).trim();
    if snippet.len() >= 40 {
        Some(snippet.to_string())
    } else {
        None
    }
}

pub(crate) fn extract_index_snippet_from_text(text: &str) -> Option<String> {
    static INDEX_HEADING_RE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(r"(?im)^\s*(?:subject\s+|author\s+and\s+subject\s+|general\s+)?index\b").unwrap()
    });
    let m = INDEX_HEADING_RE.find(text)?;
    let snippet = truncate_utf8_chars(&text[m.start()..], 45_000).trim();
    if snippet.len() >= 40 {
        Some(snippet.to_string())
    } else {
        None
    }
}

fn extract_djvu_outline_titles(path: &Path) -> Option<String> {
    let out = std::process::Command::new("djvused")
        .arg("-e")
        .arg("print-outline")
        .arg(path)
        .output()
        .ok()?;
    if !out.status.success() {
        return None;
    }
    let raw = String::from_utf8_lossy(&out.stdout);
    static OUTLINE_TITLE_RE: LazyLock<Regex> =
        LazyLock::new(|| Regex::new(r#"\(\s*"([^"\n]{2,200})""#).unwrap());
    let titles: Vec<&str> = OUTLINE_TITLE_RE
        .captures_iter(&raw)
        .filter_map(|c| c.get(1).map(|m| m.as_str().trim()))
        .filter(|t| !t.is_empty())
        .collect();
    if titles.is_empty() {
        return None;
    }
    let joined = titles.join("\n");
    Some(truncate_utf8_chars(&joined, 25_000).to_string())
}

/// Extracts compact Table of Contents and Subject Index text for books (PDF and DjVu),
/// avoiding storing multi-megabyte full textbook bodies.
pub fn extract_book_toc_and_index(path: &Path) -> Option<String> {
    if !path.exists() {
        return None;
    }
    let total_pages = get_pdf_page_count(path).unwrap_or(40).max(1);
    let front_end = 25.min(total_pages);
    let back_start = total_pages.saturating_sub(29).max(1);

    let toc = if crate::scanner::is_djvu_path(path) {
        extract_djvu_outline_titles(path).or_else(|| {
            extract_pages_text(path, 1, front_end).and_then(|t| extract_toc_snippet_from_text(&t))
        })
    } else {
        extract_pages_text(path, 1, front_end).and_then(|t| extract_toc_snippet_from_text(&t))
    };

    let index = extract_pages_text(path, back_start, total_pages)
        .and_then(|t| extract_index_snippet_from_text(&t));

    let mut sections = Vec::new();
    if let Some(ref t) = toc {
        sections.push(format!("=== TABLE OF CONTENTS ===\n{t}"));
    }
    if let Some(ref idx) = index {
        sections.push(format!("=== INDEX ===\n{idx}"));
    }

    if !sections.is_empty() {
        return Some(sections.join("\n\n"));
    }

    // Fallback: front matter (1..=15) + back pages when neither Contents nor Index headings matched
    let mut fallback = String::new();
    if let Some(front) = extract_pages_text(path, 1, 15.min(total_pages)) {
        let trimmed = front.trim();
        if !trimmed.is_empty() {
            fallback.push_str(truncate_utf8_chars(trimmed, 25_000));
        }
    }
    if total_pages > 15 {
        let tail_start = total_pages.saturating_sub(4).max(16);
        if let Some(back) = extract_pages_text(path, tail_start, total_pages) {
            let trimmed = back.trim();
            if !trimmed.is_empty() {
                if !fallback.is_empty() {
                    fallback.push_str("\n\n");
                }
                fallback.push_str(truncate_utf8_chars(trimmed, 15_000));
            }
        }
    }

    if fallback.trim().is_empty() {
        None
    } else {
        Some(truncate_utf8_chars(&fallback, 40_000).to_string())
    }
}

fn extract_isbn_from_context(
    path: &Path,
    file_name: &str,
    header_text: &str,
    raw_pdf_info: Option<&str>,
    total_pages_hint: Option<usize>,
) -> Option<String> {
    if let Some(isbn) = crate::isbn::extract_isbn_from_filename(file_name) {
        return Some(isbn);
    }
    if let Some(isbn) = crate::isbn::extract_isbn_from_text(header_text) {
        return Some(isbn);
    }
    if let Some(raw) = raw_pdf_info {
        if let Some(isbn) = crate::isbn::extract_isbn_from_text(raw) {
            return Some(isbn);
        }
    }
    if path.exists() {
        let should_scan_front = is_likely_book_path(path)
            || total_pages_hint
                .or_else(|| get_pdf_page_count(path))
                .is_some_and(|p| p >= 40);
        if should_scan_front {
            let end_page = total_pages_hint
                .or_else(|| get_pdf_page_count(path))
                .map(|p| p.min(10))
                .unwrap_or(10);
            if let Some(front_text) = extract_pages_text(path, 1, end_page) {
                if let Some(isbn) = crate::isbn::extract_isbn_from_text(&front_text) {
                    return Some(isbn);
                }
            }
        }
    }
    None
}

fn unescape_djvused_value(raw_val: &str) -> String {
    let trimmed = raw_val.trim();
    let inner = trimmed
        .strip_prefix('"')
        .and_then(|s| s.strip_suffix('"'))
        .unwrap_or(trimmed);

    let mut out = String::with_capacity(inner.len());
    let mut chars = inner.chars();
    while let Some(c) = chars.next() {
        if c == '\\' {
            match chars.next() {
                Some('"') => out.push('"'),
                Some('\\') => out.push('\\'),
                Some('n' | 'r' | 't') => out.push(' '),
                Some(other) => out.push(other),
                None => break,
            }
        } else {
            out.push(c);
        }
    }
    out
}

/// Parses `djvused -u -e 'print-meta'` key-value lines into `(title, authors, keywords, year)`.
pub fn parse_djvu_metadata(raw: &str) -> (Option<String>, Vec<Author>, Vec<String>, Option<i32>) {
    static YR_RE: LazyLock<Regex> = LazyLock::new(|| Regex::new(r"\b(19\d{2}|20\d{2})\b").unwrap());

    let mut title = None;
    let mut primary_authors = Vec::new();
    let mut creator_authors = Vec::new();
    let mut keywords = Vec::new();
    let mut explicit_year = None;
    let mut fallback_year = None;

    for line in raw.lines() {
        let trimmed = line.trim();
        if trimmed.is_empty() {
            continue;
        }
        let Some(sep_idx) = trimmed.find(char::is_whitespace) else {
            continue;
        };
        let key = trimmed[..sep_idx].trim().to_ascii_lowercase();
        let val = unescape_djvused_value(&trimmed[sep_idx..]);
        let val_trimmed = val.trim();
        if val_trimmed.is_empty() {
            continue;
        }

        match key.as_str() {
            "title" => {
                let candidate = val_trimmed.split('|').next().unwrap_or(val_trimmed).trim();
                if is_valid_embedded_title(candidate) {
                    title = Some(clean_title(candidate));
                }
            }
            "author" | "authors" => {
                let parsed = crate::scanner::parse_authors_string(val_trimmed);
                if !parsed.is_empty() {
                    primary_authors = parsed;
                }
            }
            "creator" => {
                if creator_authors.is_empty() {
                    let parsed = crate::scanner::parse_authors_string(val_trimmed);
                    if !parsed.is_empty() {
                        creator_authors = parsed;
                    }
                }
            }
            "keywords" => {
                for kw in val_trimmed
                    .split([',', ';'])
                    .map(|s| s.trim().to_string())
                    .filter(|s| !s.is_empty())
                {
                    if !keywords.contains(&kw) {
                        keywords.push(kw);
                    }
                }
            }
            "year" => {
                if let Some(c) = YR_RE.captures(val_trimmed) {
                    explicit_year = c[1].parse().ok();
                }
            }
            "date" | "creationdate" | "moddate" => {
                if fallback_year.is_none() {
                    if let Some(c) = YR_RE.captures(val_trimmed) {
                        fallback_year = c[1].parse().ok();
                    }
                }
            }
            _ => {}
        }
    }

    let authors = if !primary_authors.is_empty() {
        primary_authors
    } else {
        creator_authors
    };
    let year = explicit_year.or(fallback_year);
    (title, authors, keywords, year)
}

fn extract_djvu_embedded_info(
    path: &Path,
) -> (
    Option<String>,
    Vec<Author>,
    Vec<String>,
    Option<i32>,
    String,
) {
    let mut raw_info = String::new();
    for script in ["select-shared-ant; print-meta", "select 1; print-meta"] {
        if let Ok(out) = std::process::Command::new("djvused")
            .arg("-u")
            .arg("-e")
            .arg(script)
            .arg(path)
            .output()
        {
            if out.status.success() {
                let text = String::from_utf8_lossy(&out.stdout).to_string();
                if !text.trim().is_empty() {
                    raw_info = text;
                    break;
                }
            }
        }
    }

    let (title, authors, keywords, year) = parse_djvu_metadata(&raw_info);
    (title, authors, keywords, year, raw_info)
}

fn parse_pdfinfo_lines(raw_info: &str) -> (Option<String>, Vec<Author>, Vec<String>, Option<i32>) {
    let mut title = None;
    let mut authors = Vec::new();
    let mut keywords = Vec::new();
    let mut year = None;

    for line in raw_info.lines() {
        if let Some(val) = line.strip_prefix("Title:") {
            let t = val.trim();
            let cleaned = if t.contains('|') {
                t.split('|').next().unwrap_or(t).trim()
            } else {
                t
            };
            if is_valid_embedded_title(cleaned) {
                title = Some(clean_title(cleaned));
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
            static PDF_DATE_RE: LazyLock<Regex> =
                LazyLock::new(|| Regex::new(r"^D:((?:19|20)\d{2})").unwrap());
            static YR_RE: LazyLock<Regex> =
                LazyLock::new(|| Regex::new(r"\b(19\d{2}|20\d{2})\b").unwrap());
            if let Some(c) = PDF_DATE_RE
                .captures(date_str)
                .or_else(|| YR_RE.captures(date_str))
            {
                year = c[1].parse().ok();
            }
        }
    }

    (title, authors, keywords, year)
}

/// Extract any DOI / basic Dublin Core metadata present in a PDF catalog XMP `/Metadata` stream.
fn extract_xmp_metadata_lines(doc: &lopdf::Document, existing_keys: &[&str]) -> Vec<String> {
    let mut lines = Vec::new();
    let Ok(catalog) = doc.catalog() else {
        return lines;
    };
    let Ok(meta_ref) = catalog.get(b"Metadata") else {
        return lines;
    };
    let meta_obj = doc
        .dereference(meta_ref)
        .map(|(_, obj)| obj)
        .unwrap_or(meta_ref);
    let lopdf::Object::Stream(stream) = meta_obj else {
        return lines;
    };
    let bytes = stream
        .decompressed_content()
        .unwrap_or_else(|_| stream.content.clone());
    let xmp = String::from_utf8_lossy(&bytes);
    if xmp.trim().is_empty() {
        return lines;
    }

    static XMP_DOI_RE: LazyLock<Regex> =
        LazyLock::new(|| Regex::new(r"(?is)<prism:doi>\s*([^<]+?)\s*</prism:doi>").unwrap());
    static XMP_DC_TITLE_RE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(r"(?is)<dc:title>.*?<rdf:li[^>]*>\s*([^<]+?)\s*</rdf:li>.*?</dc:title>").unwrap()
    });
    static XMP_PDF_KW_RE: LazyLock<Regex> =
        LazyLock::new(|| Regex::new(r"(?is)<pdf:Keywords>\s*([^<]+?)\s*</pdf:Keywords>").unwrap());

    if !existing_keys.contains(&"Title") {
        if let Some(cap) = XMP_DC_TITLE_RE.captures(&xmp) {
            let t = crate::text_utils::unescape_html(cap[1].trim());
            if !t.is_empty() {
                lines.push(format!("Title: {t}"));
            }
        }
    }
    if !existing_keys.contains(&"Keywords") {
        if let Some(cap) = XMP_PDF_KW_RE.captures(&xmp) {
            let kw = crate::text_utils::unescape_html(cap[1].trim());
            if !kw.is_empty() {
                lines.push(format!("Keywords: {kw}"));
            }
        }
    }
    if let Some(cap) = XMP_DOI_RE.captures(&xmp) {
        let doi = clean_doi(&crate::text_utils::unescape_html(cap[1].trim()));
        if !doi.is_empty() {
            lines.push(format!("Subject: doi:{doi}"));
        }
    } else if !existing_keys.contains(&"Subject") {
        if let Some(cap) = DOI_RE.captures(&xmp) {
            let doi = clean_doi(&cap[1]);
            if !doi.is_empty() {
                lines.push(format!("Subject: doi:{doi}"));
            }
        }
    }
    lines
}

/// Extract embedded PDF `/Info` + XMP metadata in `pdfinfo`-compatible `Key: Value` format
/// using pure-Rust `lopdf`.
fn extract_pdf_raw_info_with_lopdf(path: &Path) -> Option<String> {
    let doc = lopdf::Document::load(path).ok()?;
    let mut lines: Vec<String> = Vec::new();
    let mut seen_keys: Vec<&str> = Vec::new();

    if let Ok(info_obj) = doc.trailer.get(b"Info") {
        let info_dict = match info_obj {
            lopdf::Object::Dictionary(d) => Some(d),
            lopdf::Object::Reference(id) => doc.get_dictionary(*id).ok(),
            _ => None,
        };
        if let Some(dict) = info_dict {
            const KEYS: [&str; 8] = [
                "Title",
                "Subject",
                "Keywords",
                "Author",
                "Creator",
                "Producer",
                "CreationDate",
                "ModDate",
            ];
            for key in KEYS {
                if let Ok(val_obj) = dict.get(key.as_bytes()) {
                    let resolved = doc
                        .dereference(val_obj)
                        .map(|(_, obj)| obj)
                        .unwrap_or(val_obj);
                    if let Ok(decoded) = lopdf::decode_text_string(resolved) {
                        let trimmed = decoded.trim();
                        if !trimmed.is_empty() {
                            lines.push(format!("{key}: {trimmed}"));
                            seen_keys.push(key);
                        }
                    }
                }
            }
        }
    }

    lines.extend(extract_xmp_metadata_lines(&doc, &seen_keys));

    let page_count = doc.get_pages().len();
    if page_count > 0 {
        lines.push(format!("Pages: {page_count}"));
    }

    (!lines.is_empty()).then(|| lines.join("\n"))
}

pub fn extract_pdf_embedded_info(
    path: &Path,
) -> (
    Option<String>,
    Vec<Author>,
    Vec<String>,
    Option<i32>,
    String,
) {
    if crate::scanner::is_djvu_path(path) {
        return extract_djvu_embedded_info(path);
    }

    // Native pure-Rust `lopdf` first (reads `/Info` + XMP `/Metadata`), `pdfinfo` as fallback.
    let mut raw_info = extract_pdf_raw_info_with_lopdf(path).unwrap_or_default();

    if raw_info.trim().is_empty() {
        raw_info = std::process::Command::new("pdfinfo")
            .arg(path)
            .output()
            .ok()
            .filter(|out| out.status.success())
            .map(|out| String::from_utf8_lossy(&out.stdout).to_string())
            .unwrap_or_default();
    }

    let (title, authors, keywords, year) = parse_pdfinfo_lines(&raw_info);
    (title, authors, keywords, year, raw_info)
}

pub fn get_pdf_page_count(path: &Path) -> Option<usize> {
    if crate::scanner::is_djvu_path(path) {
        let output = std::process::Command::new("djvused")
            .arg("-u")
            .arg("-e")
            .arg("n")
            .arg(path)
            .output()
            .ok()?;
        if output.status.success() {
            let count = String::from_utf8_lossy(&output.stdout)
                .trim()
                .parse::<usize>()
                .ok()?;
            return (count > 0).then_some(count);
        }
        return None;
    }

    // Native pure-Rust page count first (`pdf_oxide`, then `lopdf`), `pdfinfo` as fallback.
    if let Some(count) = pdf_oxide::PdfDocument::open(path)
        .ok()
        .and_then(|d| d.page_count().ok())
        .filter(|&count| count > 0)
    {
        return Some(count);
    }
    if let Some(count) = lopdf::Document::load(path)
        .ok()
        .map(|d| d.get_pages().len())
        .filter(|&count| count > 0)
    {
        return Some(count);
    }

    if let Ok(output) = std::process::Command::new("pdfinfo").arg(path).output() {
        if output.status.success() {
            let text = String::from_utf8_lossy(&output.stdout);
            for line in text.lines() {
                if let Some(rest) = line.strip_prefix("Pages:") {
                    if let Ok(count) = rest.trim().parse::<usize>() {
                        if count > 0 {
                            return Some(count);
                        }
                    }
                }
            }
        }
    }

    None
}

pub fn clean_doi(raw: &str) -> String {
    let mut s = raw.trim();
    while let Some(last) = s.chars().last() {
        if last == '.' || last == ',' || last == ';' || last == '>' || last == '"' || last == '\'' {
            s = &s[..s.len() - last.len_utf8()];
        } else if last == ')' && s.matches('(').count() < s.matches(')').count() {
            s = &s[..s.len() - last.len_utf8()];
        } else {
            break;
        }
    }
    s.to_string()
}

pub fn extract_doi_from_context(
    file_name: &str,
    text: &str,
    extra_info: Option<&str>,
) -> Option<String> {
    if let Some(cap) = DOI_RE.captures(file_name) {
        return Some(clean_doi(&cap[1]));
    }
    if let Some(info) = extra_info {
        if let Some(cap) = DOI_RE.captures(info) {
            return Some(clean_doi(&cap[1]));
        }
    }
    if let Some(cap) = DOI_RE.captures(text) {
        return Some(clean_doi(&cap[1]));
    }
    // Check for Elsevier PII in extra_info, file_name, or text
    if let Some(info) = extra_info {
        if let Some(cap) = PII_RE.captures(info) {
            return Some(format!("10.1016/{}", cap[1].trim()));
        }
    }
    if let Some(cap) = PII_RE.captures(file_name) {
        return Some(format!("10.1016/{}", cap[1].trim()));
    }
    if let Some(cap) = PII_RE.captures(text) {
        return Some(format!("10.1016/{}", cap[1].trim()));
    }
    None
}

pub fn extract_arxiv_id_from_context(file_name: &str, text: &str) -> Option<String> {
    let stem = crate::scanner::strip_document_extension(file_name);
    static FILENAME_ARXIV_RE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(r"(?i)^(?:arxiv[._-]?)?([a-z\-]+(?:\.[a-z\-]+)?/\d{7}(?:v\d+)?|\d{4}\.\d{4,5}(?:v\d+)?)$").unwrap()
    });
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
        Regex::new(r"(?i)arxiv\.org/(?:abs|pdf)/([a-z\-]+(?:\.[a-z\-]+)?/\d{7}(?:v\d+)?|\d{4}\.\d{4,5}(?:v\d+)?)").unwrap()
    });
    if let Some(cap) = ARXIV_URL_RE.captures(text) {
        return Some(cap[1].to_string());
    }
    None
}

pub fn clean_title(title: &str) -> String {
    let stripped = crate::text_utils::strip_control_and_unprintable(title);
    let unescaped = crate::text_utils::unescape_html(&stripped)
        .replace('‐', "-")
        .replace('—', "-")
        .replace('_', " ");

    let mut result = unescaped.split_whitespace().collect::<Vec<_>>().join(" ");

    static DUP_COUNTER_RE: LazyLock<Regex> =
        LazyLock::new(|| Regex::new(r"(?i)\s*\((?:copy|[1-9]\d{0,2})\)$").unwrap());
    while let Some(m) = DUP_COUNTER_RE.find(&result) {
        let matched = m.as_str();
        let prefix = &result[..m.start()];
        // Do not strip numeric arguments of short uppercase math/Lie groups like SO(3), SE(3), SU(2), U(1)
        if !matched.starts_with(char::is_whitespace) && !matched.to_lowercase().contains("copy") {
            let last_tok = prefix.split_whitespace().next_back().unwrap_or("");
            if (1..=3).contains(&last_tok.len()) && last_tok.chars().all(|c| c.is_ascii_uppercase())
            {
                break;
            }
        }
        result = prefix.trim().to_string();
    }

    let without_footnote = crate::text_utils::strip_trailing_title_footnote(&result);

    // Strip IEEE Xplore trailing journal suffix (e.g. " - Information Theory, IEEE Transactions on")
    static IEEE_SUFFIX_RE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(
            r"(?i)\s*-\s*[^-]+,\s*IEEE\s+(?:Transactions|Journal|Letters|Magazine|Access)(?:\s+on|\s+of|\s+in)?\s*$",
        )
        .unwrap()
    });
    let without_ieee = IEEE_SUFFIX_RE.replace(without_footnote, "");
    let without_trailing_dash = without_ieee
        .trim_end()
        .trim_end_matches(['-', '–'])
        .trim_end();

    crate::text_utils::normalize_all_caps_title(without_trailing_dash)
}

pub fn compute_path_hash(path: &Path) -> u64 {
    use std::collections::hash_map::DefaultHasher;
    use std::hash::{Hash, Hasher};
    let canonical = std::fs::canonicalize(path).unwrap_or_else(|_| path.to_path_buf());
    let mut hasher = DefaultHasher::new();
    canonical.to_string_lossy().hash(&mut hasher);
    hasher.finish()
}

pub fn is_valid_embedded_title(t: &str) -> bool {
    let trimmed = t.trim();
    if trimmed.len() < 4 || trimmed.len() > 300 {
        return false;
    }
    if !crate::text_utils::is_plausible_title(trimmed) {
        return false;
    }
    let lower = trimmed.to_lowercase();
    if lower == "untitled" {
        return false;
    }
    let bad_prefixes = [
        "microsoft word",
        "powerpoint",
        "latex template",
        "pii:",
        "pii :",
        "paper title",
        "insert title",
        "click here",
        "type your title",
        "your title here",
        "arxiv query:",
    ];
    if bad_prefixes.iter().any(|p| lower.starts_with(p)) {
        return false;
    }
    let bad_substrings = [
        "example seg abstract",
        "terms of use",
        "all rights reserved",
        "siam journal",
        "sciencedirect",
        "wiley online",
        "springerlink",
        "ieee xplore",
        "is collaborating with jstor",
        "jstor to digitize",
        "session ",
    ];
    if bad_substrings.iter().any(|s| lower.contains(s)) {
        return false;
    }
    let bad_exts = [
        ".pdf", ".djvu", ".djv", ".dvi", ".tex", ".indb", ".indd", ".doc", ".docx", ".ps", ".eps",
    ];
    if bad_exts.iter().any(|ext| lower.ends_with(ext)) {
        return false;
    }
    true
}

pub fn clean_spaced_letters(s: &str) -> String {
    static SINGLE_BEFORE_WORD: LazyLock<Regex> =
        LazyLock::new(|| Regex::new(r"\b([A-Z])\s+([A-Z]{2,})\b").unwrap());
    static SINGLE_AND_SINGLE: LazyLock<Regex> =
        LazyLock::new(|| Regex::new(r"\b([A-Z])\s+([A-Z])\b").unwrap());
    let s1 = SINGLE_BEFORE_WORD.replace_all(s, "$1$2");
    SINGLE_AND_SINGLE.replace_all(&s1, "$1$2").to_string()
}

fn is_copyright_or_issn_line(trimmed: &str) -> bool {
    static COPYRIGHT_LINE_RE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(
            r"(?i)(?:^\s*(?:©|\(c\)|copyright\s+(?:©|\(c\)|by\b|(?:19|20)\d{2}\b))|^[0oO©]\s+(?:19|20)\d{2}\b|\b\d{4}-\d{3}[\dXx]/\d{2,4}\b|\b\d{4}-\d{3}[\dXx]\s*\$)",
        )
        .unwrap()
    });
    COPYRIGHT_LINE_RE.is_match(trimmed)
}

fn is_header_or_skip_line(line: &str) -> bool {
    let trimmed = line.trim();
    if trimmed.len() < 4 {
        return true;
    }
    let lower = trimmed.to_lowercase();
    if trimmed.chars().all(|c| c.is_ascii_digit()) || lower.starts_with("page ") {
        return true;
    }

    // Check for letter-spaced running headers or OCR character fragments (e.g. "M u", "l t i p l", "e a tMt ue...")
    let words: Vec<&str> = trimmed.split_whitespace().collect();
    if words.len() >= 2 && words.iter().filter(|w| w.len() == 1).count() * 10 >= words.len() * 6 {
        return true;
    }

    // Standalone common section headings and genre banners that appear at the top of a page
    let standalone_skips = [
        "method",
        "methods",
        "data",
        "results",
        "discussion",
        "conclusions",
        "references",
        "acknowledgment",
        "acknowledgements",
        "contents",
        "special",
        "section:",
        "special section",
        "special issue",
        "editorial",
        "erratum",
        "invited paper",
        "review article",
        "technical paper",
    ];
    if standalone_skips.contains(&lower.as_str()) {
        return true;
    }

    static DATE_LINE_RE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(r"(?i)^(?:(?:\d{1,2}\s+[a-z]+\s+\d{4})|(?:[a-z]+\s+\d{1,2},?\s+\d{4})|\d{4})$")
            .unwrap()
    });
    if DATE_LINE_RE.is_match(trimmed) {
        return true;
    }
    static CONF_BANNER_RE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(r"(?i)^\d{1,3}(?:th|st|nd|rd)\s+.*(?:conference|meeting|workshop|exhibition|symposium|convention)").unwrap()
    });
    if CONF_BANNER_RE.is_match(trimmed) {
        return true;
    }
    let publishers = [
        "elsevier",
        "springer",
        "pergamon",
        "wiley",
        "nature",
        "ieee",
        "acm",
        "oup",
        "cup",
        "academic press",
        "society for industrial and applied mathematics",
    ];
    if publishers.contains(&lower.as_str()) {
        return true;
    }
    let bad_substrings = [
        "downloaded ",
        "redistribution subject",
        "terms of use",
        "all rights reserved",
        "library.seg.org",
        "siam.org",
        "ieeexplore",
        "sciencedirect",
        "springerlink",
        "is collaborating with jstor",
        "jstor to digitize",
        "proper attribution",
        "grants permission",
        "solely for use in",
        "scholarly works",
        "reproduce the tables",
        "date of current version",
        "this article has been accepted",
        "index terms",
        "the leading edge",
        "special section",
        "first break",
        "annual conference",
        "annual meeting",
        "conference & exhibition",
        "table ",
        "figure ",
    ];
    if bad_substrings.iter().any(|k| lower.contains(k)) {
        return true;
    }
    let bad_prefixes = [
        "geophysics,",
        "geophys.",
        "pageoph,",
        "siam review",
        "siam j.",
        "signal processing",
        "physical review",
        "prl ",
        "proceedings",
        "prctceedings",
        "letters to the editor",
        "advance access",
        "express letter",
        "special section",
        "workshop on",
        "treitel section",
        "gji ",
        "gji",
        "an international joumal",
        "computers & mathematics",
        "arxiv:",
        "doi:",
        "pii:",
        "issn:",
        "isbn:",
        "http://",
        "https://",
        "published as",
        "published in",
        "presented at",
        "accepted to",
        "accepted for",
        "week ending",
        "(received",
        "(accepted",
        "received ",
        "revised ",
        "abstract",
        "keywords",
        "summary",
        "introduction",
        "table ",
        "figure ",
        "10.",
        "inverse problems",
        "geophysical journal",
        "geophysical prospecting",
        "journal of geophysics",
        "author(s):",
        "vol.",
        "volume ",
    ];
    if bad_prefixes.iter().any(|p| lower.starts_with(p)) {
        return true;
    }
    static SESSION_CODE_RE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(r"(?i)^(?:[a-z]{1,3}\s+[a-z0-9]{1,4}\s+\d{1,3}|[a-z]\d{3}|\d{4}-\d{2})$")
            .unwrap()
    });
    if SESSION_CODE_RE.is_match(trimmed) {
        return true;
    }

    // Copyright notices (including OCR'd '0' for '©') and ISSN/fee stamps
    if is_copyright_or_issn_line(trimmed) {
        return true;
    }

    // General journal citation mastheads (journal-agnostic):
    // Any line containing an inline DOI stamp (e.g. "... 168, 182–196 doi: 10.1111/...")
    static INLINE_DOI_RE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(r"(?i)(?:\bdoi\s*:\s*10\.\d{4,}/|doi\.org/10\.\d{4,}/)").unwrap()
    });
    if INLINE_DOI_RE.is_match(trimmed) {
        return true;
    }

    // e.g. "ULTRASONIC IMAGING 12, 245-267 (1990)", "J. Acoust. Soc. Am. 78(2), 871-876 (1985)",
    //      "Phys. Rev. E 71, 016706 (2005)", "Nature 489, 123–128, 2012"
    static BIB_VOL_PAGES_YEAR_RE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(
            r"(?i)^[a-z][\w\s.&,'/:-]{1,90}?\s+\d{1,4}(?:\s*[-–—]\s*\d{1,4})?(?:\s*\(\s*\d{1,4}\s*\))?\s*,\s*(?:pp?\.?\s*)?\d{1,7}(?:\s*[-–—]\s*\d{1,7})?\s*(?:\(\s*(?:19|20)\d{2}\s*\)|,\s*(?:19|20)\d{2})\s*\.?$",
        )
        .unwrap()
    });
    if BIB_VOL_PAGES_YEAR_RE.is_match(trimmed) {
        return true;
    }

    // e.g. "Signal Processing 24 (1991) 1-10", "Tectonophysics 532–535 (2012) 1–26",
    //      "Journal of Sound and Vibration (1998) 215(3), 451–468",
    //      "Petroleum Science (2020) 17:334–351", "J. Geophys. Eng. 15 (2018) 461–477 (17pp)"
    static BIB_VOL_YEAR_PAGES_RE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(
            r"(?i)^[a-z][\w\s.&,'/:-]{1,90}?\s+(?:\d{1,4}(?:\s*[-–—]\s*\d{1,4})?(?:\s*\(\s*\d{1,4}\s*\))?\s*\(\s*(?:19|20)\d{2}\s*\)\s*[,:]?\s*(?:pp?\.?\s*)?[a-z]?\d{1,7}(?:\s*[-–—]\s*[a-z]?\d{1,7})?|\(\s*(?:19|20)\d{2}\s*\)\s*\d{1,4}(?:\s*[-–—]\s*\d{1,4})?(?:\s*\(\s*\d{1,4}\s*\))?\s*[,:]?\s*(?:pp?\.?\s*)?[a-z]?\d{1,7}(?:\s*[-–—]\s*[a-z]?\d{1,7})?)(?:\s*\(\d+\s*pp\.?\)|\s+\d{1,4})?\s*\.?$",
        )
        .unwrap()
    });
    if BIB_VOL_YEAR_PAGES_RE.is_match(trimmed) {
        return true;
    }

    // e.g. "Geophysical Prospecting, 2012, 60, 681–695"
    static BIB_YEAR_VOL_PAGES_RE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(
            r"(?i)^[a-z][\w\s.&,'/:-]{1,90}?,\s*(?:19|20)\d{2}\s*,\s*\d{1,4}(?:\s*\(\s*\d{1,4}\s*\))?\s*,\s*(?:pp?\.?\s*)?\d{1,7}(?:\s*[-–—]\s*\d{1,7})?\s*\.?$",
        )
        .unwrap()
    });
    if BIB_YEAR_VOL_PAGES_RE.is_match(trimmed) {
        return true;
    }

    // e.g. "Ultrasound in Med. & Biol., Vol. 14, No. 5, pp. 377–385, 1988",
    //      "IEEE Trans. Med. Imaging, vol. 23, no. 4, pp. 425-433, Apr. 2004",
    //      "IEEE TRANSACTIONS ON VISUALIZATION AND COMPUTER GRAPHICS, VOL. 25,"
    static BIB_VOL_ISSUE_HEADER_RE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(
            r"(?i)(?:\bvol(?:ume)?\.?\s*\d{1,4}\b.*\b(?:no\.?|num\.?|issue|pp?\.?|(?:19|20)\d{2})\b|\bvol(?:ume)?\.?\s*\d{1,4}\s*,$)",
        )
        .unwrap()
    });
    if trimmed.len() <= 140 && BIB_VOL_ISSUE_HEADER_RE.is_match(trimmed) {
        return true;
    }

    // e.g. "864   The Leading Edge   August 2011"
    static PAGE_JOURNAL_DATE_RE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(
            r"(?i)^\d{1,5}\s+[a-z][a-z\s.&,'-]{2,60}\s+(?:jan|feb|mar|apr|may|jun|jul|aug|sep|oct|nov|dec)[a-z]*\.?\s+(?:19|20)\d{2}$",
        )
        .unwrap()
    });
    if PAGE_JOURNAL_DATE_RE.is_match(trimmed) {
        return true;
    }

    false
}

fn is_author_or_stop_line(line: &str) -> bool {
    let trimmed = line.trim();
    let lower = trimmed.to_lowercase();

    if lower == "by" || lower.starts_with("by ") {
        return true;
    }

    let stop_prefixes = [
        "abstract",
        "keywords",
        "summary",
        "introduction",
        "arxiv:",
        "doi:",
        "received ",
        "revised ",
        "accepted ",
        "published ",
        "thesis",
        "faculty of",
        "department of",
    ];
    if stop_prefixes.iter().any(|p| lower.starts_with(p)) {
        return true;
    }
    let affil_keywords = [
        "@",
        "university",
        "department",
        "institute",
        "laboratory",
        "school of",
        "cgg in",
        "statoil",
        "google brain",
        "google research",
        "caltech",
        "ucla",
        "college",
        ", tgs",
        "nvidia",
        "ph.d",
        "master of science",
        "b.sc",
        "m.sc",
    ];
    if affil_keywords.iter().any(|k| lower.contains(k)) {
        return true;
    }
    if line.contains(['*', '∗', '†', '‡', '♯', '§', '¶']) {
        return true;
    }

    // Trailing question mark from corrupt footnote symbol: e.g. "Carion? , Massa?"
    static CORRUPT_FOOTNOTE_RE: LazyLock<Regex> =
        LazyLock::new(|| Regex::new(r"(?i)\b\p{L}+\?").unwrap());
    if CORRUPT_FOOTNOTE_RE.is_match(trimmed) {
        return true;
    }

    // Affiliation superscript numbers on author surnames: e.g. "Zhou1", "Caron1,2", "Darcet1,2", "Xie1", "ZHOU1"
    // Require capitalized surname (>= 2 letters, or >= 3 if all-caps) so math tokens like "S3", "R3", "L2", "SE3", "CO2" don't truncate titles.
    static AFFIL_NUM_RE: LazyLock<Regex> =
        LazyLock::new(|| Regex::new(r"\b(?:\p{Lu}\p{Ll}+|\p{Lu}{3,})[1-9](?:,[1-9])*\b").unwrap());
    if AFFIL_NUM_RE.is_match(trimmed) {
        return true;
    }

    // Author name with initials: e.g. "C. Zhou", "J. Brittan"
    static INITIAL_AUTHOR_RE: LazyLock<Regex> =
        LazyLock::new(|| Regex::new(r"^\p{Lu}\.\s+\p{Lu}[\p{L}\p{M}]+").unwrap());
    if INITIAL_AUTHOR_RE.is_match(trimmed) {
        return true;
    }

    // Single author with middle initial: e.g. "David L. Donoho", "Sam T. Kaplan"
    static MIDDLE_INITIAL_AUTHOR_RE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(r"^\p{Lu}[\p{L}\p{M}]+\s+\p{Lu}\.\s+\p{Lu}[\p{L}\p{M}]+$").unwrap()
    });
    if MIDDLE_INITIAL_AUTHOR_RE.is_match(trimmed) {
        return true;
    }

    // Multiple authors separated by "and" or "&": e.g. "Emmanuel J. Candès and David L. Donoho"
    static MULTI_AUTHOR_AND_RE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(r"^\p{Lu}[\p{L}\p{M}]+(?:\s+\p{Lu}\.?)*\s+\p{Lu}[\p{L}\p{M}]+\s+(?:and|&)\s+\p{Lu}[\p{L}\p{M}]+").unwrap()
    });
    if MULTI_AUTHOR_AND_RE.is_match(trimmed) {
        return true;
    }

    // Comma-separated author list: e.g. "Nicolas Carion, Francisco Massa, Gabriel Synnaeve"
    static COMMA_AUTHORS_RE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(r"^\p{Lu}[\p{L}\p{M}'-]+\s+\p{Lu}[\p{L}\p{M}'-]+,\s+\p{Lu}[\p{L}\p{M}'-]+")
            .unwrap()
    });
    if COMMA_AUTHORS_RE.is_match(trimmed) {
        return true;
    }

    // Consecutive full names without connectors: e.g. "Alexey Dosovitskiy Thomas Brox"
    static CONSECUTIVE_NAMES_RE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(
            r"^(?:\p{Lu}\p{Ll}[\p{L}\p{M}'-]*\s+(?:\p{Lu}\.?\s+)?\p{Lu}\p{Ll}[\p{L}\p{M}'-]*(?:\s+|$)){2,}$",
        )
        .unwrap()
    });
    if CONSECUTIVE_NAMES_RE.is_match(trimmed) {
        return true;
    }

    false
}

pub fn extract_candidate_title_from_text(text: &str) -> Option<String> {
    let lines: Vec<String> = text
        .lines()
        .map(|l| clean_spaced_letters(l.trim()))
        .filter(|l| !l.is_empty())
        .collect();

    // If an Abstract / Summary is found within the first 120 lines,
    // check if there are References or Conclusions preceding it (indicating
    // a multi-paper digest page where the new article begins mid-page).
    let mut start_idx = 0;
    if let Some(abs_pos) = lines.iter().take(120).position(|l| {
        let low = l.to_lowercase();
        low.starts_with("abstract") || low.starts_with("summary")
    }) {
        for i in (0..abs_pos).rev() {
            let low = lines[i].to_lowercase();
            if low == "references" || low == "conclusions" || low == "acknowledgment" {
                start_idx = i + 1;
                break;
            }
        }
    }

    let mut cand_lines: Vec<String> = Vec::new();
    let mut started = false;

    let scan_slice = if start_idx < lines.len() {
        &lines[start_idx..]
    } else {
        &lines[..]
    };

    for l in scan_slice.iter().take(35) {
        if !started {
            if is_header_or_skip_line(l) {
                continue;
            }
            started = true;
            cand_lines.push(l.clone());
        } else {
            // Skip floating copyright/ISSN stamps interleaved between wrapped title lines
            if is_copyright_or_issn_line(l.trim()) {
                continue;
            }
            if is_author_or_stop_line(l) {
                break;
            }
            let prev = cand_lines.last().unwrap();
            let prev_lower = prev.to_lowercase();
            let ends_with_punct = prev.ends_with(':')
                || prev.ends_with('-')
                || prev.ends_with('–')
                || prev.ends_with('—')
                || prev.ends_with(',')
                || prev.ends_with('"')
                || prev.ends_with('\'');
            let connectors = [
                " in", " on", " of", " for", " with", " by", " to", " at", " from", " and", " or",
                " a", " an", " the", " using", " through", " via",
            ];
            let ends_with_connector =
                ends_with_punct || connectors.iter().any(|c| prev_lower.ends_with(c));

            let starts_connectors = [
                "and ", "& ", "of ", "for ", "with ", "by ", "to ", "at ", "from ", "in ", "on ",
                "the ", "a ", "an ", "based on", "having ",
            ];
            let starts_with_connector = starts_connectors
                .iter()
                .any(|c| l.to_lowercase().starts_with(c));

            let starts_with_lowercase = l.chars().next().map_or(false, |c| c.is_lowercase());

            let is_continuation = (ends_with_connector
                || starts_with_connector
                || starts_with_lowercase
                || (cand_lines.len() < 3 && prev.len() < 65 && !prev.ends_with('.')))
                && !is_header_or_skip_line(l);

            if is_continuation && cand_lines.len() < 3 {
                cand_lines.push(l.clone());
            } else {
                break;
            }
        }
    }

    if !cand_lines.is_empty() {
        let mut res = cand_lines.join(" ");
        if res.ends_with(':') {
            res = res[..res.len() - 1].trim().to_string();
        }
        let cleaned = clean_title(&res);
        if !cleaned.is_empty() && crate::text_utils::is_plausible_title(&cleaned) {
            return Some(cleaned);
        }
    }
    None
}

pub fn extract_candidate_authors_from_text(text: &str) -> Vec<Author> {
    let lines: Vec<&str> = text
        .lines()
        .map(|l| l.trim())
        .filter(|l| !l.is_empty())
        .collect();

    let mut past_title = false;
    let mut title_lines_seen = 0;

    for line in lines.iter().take(30) {
        let lower = line.to_lowercase();
        if lower.starts_with("abstract")
            || lower.starts_with("summary")
            || lower.starts_with("keywords")
            || lower.starts_with("introduction")
        {
            break;
        }

        if !past_title {
            if is_header_or_skip_line(line) {
                continue;
            }
            if title_lines_seen == 0 {
                title_lines_seen = 1;
                continue;
            }
            if is_author_or_stop_line(line) {
                past_title = true;
            } else {
                title_lines_seen += 1;
                if title_lines_seen >= 3 {
                    past_title = true;
                }
                continue;
            }
        }

        if is_author_or_stop_line(line) {
            let affil_keywords = [
                "@",
                "university",
                "department",
                "dept.",
                "dept ",
                "institute",
                "laboratory",
                "school of",
                "cgg in",
                "statoil",
                "google brain",
                "google research",
                "caltech",
                "ucla",
                "college",
            ];
            if affil_keywords.iter().any(|k| lower.contains(k)) {
                // Handle inline author + affiliation lines (e.g. SEG Expanded Abstracts:
                // "Qiang Fu, Yanglei Zou, and Arthur B. Weglein, M-OSRP/Physics Dept./University of Houston").
                let author_prefix: Vec<&str> = line
                    .split(',')
                    .take_while(|seg| {
                        let s_low = seg.to_lowercase();
                        !seg.contains('/') && !affil_keywords.iter().any(|k| s_low.contains(k))
                    })
                    .map(|seg| seg.trim())
                    .filter(|seg| !seg.is_empty())
                    .collect();
                if !author_prefix.is_empty() {
                    let candidate = author_prefix.join(", ");
                    let parsed = crate::scanner::parse_authors_string(&candidate);
                    if !parsed.is_empty()
                        && parsed
                            .iter()
                            .all(|a| a.is_plausible() && !a.first_name.trim().is_empty())
                    {
                        return parsed;
                    }
                } else if !line.contains('/') {
                    // Handle multi-column author blocks flattened onto one line by layout extractors:
                    // e.g. "Ashish Vaswani∗ Noam Shazeer∗ ... Google Brain ... a@google.com".
                    let cut_idx = affil_keywords
                        .iter()
                        .filter_map(|kw| lower.find(kw))
                        .min()
                        .unwrap_or(line.len());
                    let prefix = line[..cut_idx].trim();
                    let by_marker: Vec<&str> = prefix
                        .split(['∗', '*', '†', '‡'])
                        .map(str::trim)
                        .filter(|s| !s.is_empty() && !s.contains('@'))
                        .collect();
                    if by_marker.len() >= 2 {
                        let parsed: Vec<Author> = by_marker
                            .iter()
                            .flat_map(|seg| crate::scanner::parse_authors_string(seg))
                            .filter(|a| a.is_plausible() && !a.first_name.trim().is_empty())
                            .collect();
                        if !parsed.is_empty() {
                            return parsed;
                        }
                    }
                }
                continue;
            }
        }

        let parsed = crate::scanner::parse_authors_string(line);
        if !parsed.is_empty() && parsed.iter().all(|a| a.is_plausible()) {
            return parsed;
        }
    }
    Vec::new()
}

/// Heuristic extraction of candidate publication year from PDF header text snippet.
pub fn extract_year_from_header_text(text: &str) -> Option<i32> {
    static ARXIV_DATE_RE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(
            r"(?i)arxiv:[^\s]+\s+(?:\[[^\]]+\]\s+)?\d{1,2}\s+[A-Za-z]{3,9}\s+((?:19|20)\d{2})",
        )
        .unwrap()
    });
    static YEAR_RE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(
            r"(?i)(?:©|copyright|\b(?:published|accepted|received)\b[^\d\n]{0,20})\s*(\d{4})",
        )
        .unwrap()
    });
    static VENUE_YEAR_RE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(r"(?i)\((?:[A-Z][A-Za-z0-9\-/]*\s+)((?:19|20)\d{2})\)").unwrap()
    });
    static SIMPLE_YEAR_RE: LazyLock<Regex> =
        LazyLock::new(|| Regex::new(r"\b(19\d{2}|20\d{2})\b").unwrap());

    let wide = crate::text_utils::safe_truncate_str(text, 4000);
    for re in [&*ARXIV_DATE_RE, &*YEAR_RE, &*VENUE_YEAR_RE] {
        if let Some(cap) = re.captures(wide) {
            if let Some(m) = cap.get(1) {
                if let Ok(y) = m.as_str().parse::<i32>() {
                    if (1900..=2030).contains(&y) {
                        return Some(y);
                    }
                }
            }
        }
    }

    let snippet = crate::text_utils::safe_truncate_str(text, 1500);
    for cap in SIMPLE_YEAR_RE.captures_iter(snippet) {
        if let Ok(y) = cap[1].parse::<i32>() {
            if (1950..=2026).contains(&y) {
                return Some(y);
            }
        }
    }
    None
}

/// Best-guess regex and smart text extractor that operates 100% locally with zero external network or LLM calls.
/// Extracts title, authors, DOI, arXiv ID, and companion files directly from PDF metadata and contents.
pub fn smart_extract_local(path: &Path) -> Document {
    let file_name = path
        .file_name()
        .map(|f| f.to_string_lossy().to_string())
        .unwrap_or_default();
    let stem = path
        .file_stem()
        .map(|f| f.to_string_lossy().to_string())
        .unwrap_or_default();
    let file_size_bytes = std::fs::metadata(path).map(|m| m.len()).unwrap_or(0);
    let is_corrupted = path.exists() && !crate::model::is_valid_pdf_file(path);

    let files = detect_document_files(path, file_size_bytes);

    // 1. Embedded PDF metadata & 2. Header text from first 2 pages
    let (
        (embedded_title, embedded_authors, embedded_keywords, embedded_year, raw_pdf_info),
        (header_text, pages),
    ) = if is_corrupted {
        (
            (None, Vec::new(), Vec::new(), None, String::new()),
            (String::new(), 0),
        )
    } else {
        (
            extract_pdf_embedded_info(path),
            extract_pdf_header_text(path),
        )
    };

    // 3. Scan for explicit identifiers (DOI, arXiv ID, ISBN)
    let arxiv_id = extract_arxiv_id_from_context(&file_name, &header_text);
    let doi = extract_doi_from_context(&file_name, &header_text, Some(&raw_pdf_info));
    let isbn = if is_corrupted {
        crate::isbn::extract_isbn_from_filename(&file_name)
    } else {
        extract_isbn_from_context(
            path,
            &file_name,
            &header_text,
            Some(&raw_pdf_info),
            if pages > 0 { Some(pages) } else { None },
        )
    };
    let is_book_hint = is_likely_book_path(path) || isbn.is_some();
    let (fn_book_title, fn_book_authors) = if is_book_hint {
        parse_book_filename_fallback(&stem)
    } else {
        (None, Vec::new())
    };

    // Title: Priority 1 embedded PDF title, Priority 2 structured book filename (when book hint + authors),
    // Priority 3 PDF header text candidate, Priority 4 fallback
    let mut title = embedded_title.filter(|t| crate::text_utils::is_plausible_title(t));

    if title.is_none() && fn_book_title.is_some() && !fn_book_authors.is_empty() {
        title = fn_book_title.clone();
    }

    if title.is_none() && !header_text.trim().is_empty() {
        title = extract_candidate_title_from_text(&header_text);
    }

    let final_title = if let Some(t) = title {
        t
    } else if let Some(ref aid) = arxiv_id {
        if stem.to_lowercase().contains(aid) {
            format!("arXiv:{aid}")
        } else {
            clean_title(&stem)
        }
    } else if let Some(bt) = fn_book_title {
        bt
    } else {
        clean_title(&stem)
    };

    let is_valid_author = |a: &Author| -> bool {
        let last = a.last_name.trim().to_lowercase();
        let first = a.first_name.trim().to_lowercase();
        !last.is_empty()
            && last != "unknown"
            && last != "admin"
            && last != "administrator"
            && last != "user"
            && last != "root"
            && last != "tex"
            && last != "latex"
            && last != "dvips"
            && last != "dvipdfm"
            && last != "ghostscript"
            && last != "microsoft"
            && first != "microsoft"
            && a.is_plausible()
    };

    // Authors: Priority 1 embedded PDF authors (or structured book filename authors when richer),
    // Priority 2 PDF header text candidates, Priority 3 fallback
    let mut authors: Vec<Author> = embedded_authors
        .into_iter()
        .filter(is_valid_author)
        .collect();

    if !fn_book_authors.is_empty() && fn_book_authors.len() > authors.len() {
        authors = fn_book_authors.clone();
    }

    if authors.is_empty() && !header_text.trim().is_empty() {
        authors = extract_candidate_authors_from_text(&header_text)
            .into_iter()
            .filter(is_valid_author)
            .collect();
    }

    let has_et_al = false;

    if authors.is_empty() || (authors.len() == 1 && authors[0].last_name == "Unknown") {
        if let Some(ref aid) = arxiv_id {
            if stem.to_lowercase().contains(aid) {
                authors = vec![Author::parse("arXiv pre-print")];
            }
        }
    }

    if authors.is_empty() && !fn_book_authors.is_empty() {
        authors = fn_book_authors;
    }

    if authors.is_empty() {
        authors = vec![Author::new("", "Unknown")];
    }

    // Year: Priority 1 header text regex (actual publication date on document), Priority 2 PDF creation date
    let year = extract_year_from_header_text(&header_text).or(embedded_year);
    let pub_date = year.map(|y| y.to_string());

    let publisher = crate::publisher::detect_publisher_in_text(&header_text);
    let venue = crate::publisher::detect_venue_in_text(&header_text);

    let id = format!("{:016x}", compute_path_hash(path));
    let has_doi = doi.is_some();
    let has_arxiv = arxiv_id.is_some();
    let has_isbn = isbn.is_some();

    let processing_status = if has_doi || has_arxiv || has_isbn || !header_text.trim().is_empty() {
        ProcessingStatus::Parsed
    } else {
        ProcessingStatus::Unprocessed
    };

    let first_author = authors.first().map(|a| a.last_name.as_str());
    let simhash = Some(crate::simhash::compute_paper_simhash(
        &final_title,
        first_author,
        year,
    ));

    let mut tags = Vec::new();
    if is_corrupted {
        tags.push("file:corrupted".to_string());
    }

    let mut doc = Document {
        id,
        file_path: path.to_path_buf(),
        file_name,
        title: final_title,
        authors,
        has_et_al,
        publication_date: pub_date,
        year,
        venue,
        venue_short: None,
        author_keywords: embedded_keywords,
        publisher,
        doi,
        arxiv_id,
        isbn,
        journal: None,
        volume: None,
        pages: None,
        abstract_text: None,
        text_content: if header_text.is_empty() {
            None
        } else {
            Some(header_text)
        },
        fulltext_content: None,
        fulltext_format: FulltextFormat::None,
        pdftotext_content: None,
        tex_content: None,
        decompiled_content: None,
        references: Vec::new(),
        files,
        tags,
        file_size_bytes,
        duplicate_paths: Vec::new(),
        simhash,
        processing_status,
        document_type: DocumentType::Document,
        created_at: None,
    };
    doc.document_type = doc.infer_document_type();
    doc
}

#[cfg(test)]
mod tests;
