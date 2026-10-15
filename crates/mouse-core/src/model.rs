use regex::Regex;
use serde::{Deserialize, Serialize};
use std::path::PathBuf;
use std::sync::LazyLock;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
pub enum CitationStyle {
    Apa,
    Ieee,
    Chicago,
    Mla,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct Author {
    pub first_name: String,
    pub last_name: String,
}

impl Author {
    pub fn new(first_name: impl Into<String>, last_name: impl Into<String>) -> Self {
        Self {
            first_name: crate::text_utils::clean_author_token(&first_name.into()),
            last_name: crate::text_utils::clean_author_token(&last_name.into()),
        }
    }

    /// Full display name: "First Last" or just "Last" / "First" if one is empty
    pub fn full_name(&self) -> String {
        if self.first_name.is_empty() {
            self.last_name.clone()
        } else if self.last_name.is_empty() {
            self.first_name.clone()
        } else {
            format!("{} {}", self.first_name, self.last_name)
        }
    }

    /// Short display name (e.g. for concise citations "Vaswani")
    pub fn display_name(&self) -> &str {
        if !self.last_name.is_empty() {
            &self.last_name
        } else if !self.first_name.is_empty() {
            &self.first_name
        } else {
            "Unknown"
        }
    }

    /// Formats as BibTeX standard "Last, First"
    pub fn to_bibtex_author(&self) -> String {
        if self.first_name.is_empty() {
            self.last_name.clone()
        } else if self.last_name.is_empty() {
            self.first_name.clone()
        } else {
            format!("{}, {}", self.last_name, self.first_name)
        }
    }

    /// Parses an author string such as "Vaswani, Ashish" or "Ashish Vaswani"
    /// and handles compound surnames with particles (da, de, do, van, von)
    /// and generational suffixes (Filho, Neto, Junior, Jr., etc.).
    pub fn parse(s: &str) -> Self {
        let cleaned = crate::text_utils::clean_author_raw_str(s);
        let s = cleaned.trim();
        if s.is_empty() {
            return Self::new("", "");
        }
        if let Some((last, first)) = s.split_once(',') {
            Self::new(first, last)
        } else {
            let parts: Vec<&str> = s.split_whitespace().collect();
            if parts.len() == 1 {
                Self::new("", parts[0])
            } else {
                let last_token = *parts.last().unwrap();
                let is_suffix = is_generational_suffix(last_token);

                let mut surname_start_idx = if is_suffix && parts.len() >= 3 {
                    parts.len() - 2
                } else {
                    parts.len() - 1
                };

                while surname_start_idx > 0 && is_name_particle(parts[surname_start_idx - 1]) {
                    surname_start_idx -= 1;
                }

                let first = parts[..surname_start_idx].join(" ");
                let last = parts[surname_start_idx..].join(" ");
                Self::new(first, last)
            }
        }
    }

    pub fn contains(&self, pat: &str) -> bool {
        let p = pat.to_lowercase();
        self.full_name().to_lowercase().contains(&p)
    }

    pub fn eq_ignore_ascii_case(&self, other: &str) -> bool {
        self.full_name().eq_ignore_ascii_case(other)
            || self.last_name.eq_ignore_ascii_case(other)
            || self.first_name.eq_ignore_ascii_case(other)
    }

    pub fn trim(&self) -> &str {
        self.display_name()
    }

    pub fn as_str(&self) -> &str {
        self.display_name()
    }
}

impl std::fmt::Display for Author {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "{}", self.full_name())
    }
}

impl From<&str> for Author {
    fn from(s: &str) -> Self {
        Author::parse(s)
    }
}

impl From<String> for Author {
    fn from(s: String) -> Self {
        Author::parse(&s)
    }
}

fn is_name_particle(s: &str) -> bool {
    matches!(
        s.to_lowercase().as_str(),
        "da" | "de"
            | "do"
            | "das"
            | "dos"
            | "del"
            | "della"
            | "di"
            | "du"
            | "des"
            | "la"
            | "le"
            | "van"
            | "von"
            | "der"
            | "den"
            | "ter"
            | "te"
            | "ten"
            | "al"
            | "el"
            | "bin"
            | "ibn"
    )
}

fn is_generational_suffix(s: &str) -> bool {
    matches!(
        s.to_lowercase().trim_end_matches('.'),
        "filho" | "neto" | "sobrinho" | "junior" | "júnior" | "jr" | "sr" | "ii" | "iii" | "iv"
    )
}

impl PartialEq<&str> for Author {
    fn eq(&self, other: &&str) -> bool {
        self.last_name == *other || self.full_name() == *other
    }
}

impl PartialEq<String> for Author {
    fn eq(&self, other: &String) -> bool {
        self.last_name == other.as_str() || self.full_name() == other.as_str()
    }
}

#[derive(Debug, Clone, Copy, Serialize, Deserialize, PartialEq, Eq)]
pub enum FileRole {
    Canonical,
    Supplementary,
    DecompiledTex,
    ExtractedTxt,
    Duplicate,
}

impl std::fmt::Display for FileRole {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            FileRole::Canonical => write!(f, "Canonical"),
            FileRole::Supplementary => write!(f, "Supplementary"),
            FileRole::DecompiledTex => write!(f, "LaTeX Source"),
            FileRole::ExtractedTxt => write!(f, "Extracted Text"),
            FileRole::Duplicate => write!(f, "Duplicate"),
        }
    }
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct DocumentFile {
    pub path: PathBuf,
    pub role: FileRole,
    pub file_size_bytes: u64,
}

#[derive(Debug, Clone, Copy, Serialize, Deserialize, PartialEq, Eq, Default)]
pub enum FulltextFormat {
    Tex,
    Decompiled,
    Txt,
    #[default]
    None,
}

impl std::fmt::Display for FulltextFormat {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            FulltextFormat::Tex => write!(f, "LaTeX (.tex)"),
            FulltextFormat::Decompiled => write!(f, "Decompiled LaTeX"),
            FulltextFormat::Txt => write!(f, "Plain text (.txt)"),
            FulltextFormat::None => write!(f, "None"),
        }
    }
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq, Default)]
pub struct Venue {
    pub name: String,
    pub short_name: Option<String>,
}

impl Venue {
    pub fn new(name: impl Into<String>, short_name: Option<String>) -> Self {
        Self {
            name: name.into(),
            short_name,
        }
    }

    pub fn display(&self) -> String {
        if let Some(short) = &self.short_name {
            if !short.is_empty() && short != &self.name {
                return format!("{} ({})", self.name, short);
            }
        }
        self.name.clone()
    }
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Default)]
pub struct ReferenceNode {
    pub id: String,
    #[serde(default)]
    pub raw_citation: Option<String>,
    #[serde(default)]
    pub title: Option<String>,
    #[serde(default)]
    pub authors: Vec<Author>,
    #[serde(default)]
    pub year: Option<i32>,
    #[serde(default)]
    pub venue: Option<String>,
    #[serde(default)]
    pub venue_short: Option<String>,
    #[serde(default)]
    pub doi: Option<String>,
    #[serde(default)]
    pub arxiv_id: Option<String>,
    #[serde(default)]
    pub resolved_document_id: Option<String>,
    #[serde(default)]
    pub simhash: Option<u64>,
}

impl ReferenceNode {
    pub fn display_citation(&self) -> String {
        if let Some(raw) = &self.raw_citation {
            if !raw.trim().is_empty() {
                return raw.clone();
            }
        }
        let author_str = if self.authors.is_empty() {
            "Unknown".to_string()
        } else if self.authors.len() == 1 {
            self.authors[0].full_name()
        } else if self.authors.len() == 2 {
            format!(
                "{} & {}",
                self.authors[0].full_name(),
                self.authors[1].full_name()
            )
        } else {
            format!("{} et al.", self.authors[0].full_name())
        };

        let year_str = self.year.map(|y| format!(" ({y})")).unwrap_or_default();
        let title_str = self.title.as_deref().unwrap_or("Untitled");
        let venue_str = match (&self.venue, &self.venue_short) {
            (Some(v), Some(s)) if !s.is_empty() && s != v => {
                format!(
                    ". {} ({})",
                    crate::text_utils::unescape_html(v),
                    crate::text_utils::unescape_html(s)
                )
            }
            (Some(v), _) => format!(". {}", crate::text_utils::unescape_html(v)),
            (None, Some(s)) => format!(". {}", crate::text_utils::unescape_html(s)),
            (None, None) => String::new(),
        };
        format!("{author_str}{year_str}. {title_str}{venue_str}")
    }

    pub fn calculate_simhash(&self) -> u64 {
        let title = self
            .title
            .as_deref()
            .or(self.raw_citation.as_deref())
            .unwrap_or_default();
        let first_author = self.authors.first().map(|a| a.last_name.as_str());
        crate::simhash::compute_paper_simhash(title, first_author, self.year)
    }
}

/// Distinguishes between documents that are simple raw PDFs with little/no processing
/// vs. those that have been deeply parsed and metadata-enhanced.
#[derive(Debug, Clone, Copy, Serialize, Deserialize, PartialEq, Eq, Default)]
pub enum ProcessingStatus {
    /// Raw PDF scanned from filesystem with only filename heuristics; little to no processing.
    #[default]
    Unprocessed,
    /// Extracted embedded PDF text or structure locally.
    Parsed,
    /// Deeply enriched with verified metadata (CrossRef, arXiv, LLM, normalized venue, publisher, abstract, references graph).
    Enriched,
}

impl ProcessingStatus {
    pub fn as_str(&self) -> &'static str {
        match self {
            ProcessingStatus::Unprocessed => "Unprocessed",
            ProcessingStatus::Parsed => "Parsed",
            ProcessingStatus::Enriched => "Enriched",
        }
    }

    pub fn display_label(&self) -> &'static str {
        match self {
            ProcessingStatus::Unprocessed => "Simple PDF",
            ProcessingStatus::Parsed => "Parsed PDF",
            ProcessingStatus::Enriched => "Enriched Metadata",
        }
    }

    pub fn badge_text(&self) -> &'static str {
        match self {
            ProcessingStatus::Unprocessed => "📄 Raw PDF",
            ProcessingStatus::Parsed => "📑 Parsed",
            ProcessingStatus::Enriched => "⚡ Enriched",
        }
    }
}

impl std::fmt::Display for ProcessingStatus {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "{}", self.as_str())
    }
}

impl From<&str> for ProcessingStatus {
    fn from(s: &str) -> Self {
        match s.to_lowercase().as_str() {
            "enriched" => ProcessingStatus::Enriched,
            "parsed" => ProcessingStatus::Parsed,
            _ => ProcessingStatus::Unprocessed,
        }
    }
}

/// Standard publication document types.
#[derive(Debug, Clone, Copy, Serialize, Deserialize, PartialEq, Eq, Default, Hash)]
pub enum DocumentType {
    /// Generic or unidentified document.
    #[default]
    Document,
    /// Peer-reviewed journal article.
    JournalArticle,
    /// Conference proceeding / workshop paper.
    ConferenceProceedings,
    /// Preprint (arXiv, bioRxiv, ChemRxiv, etc.).
    Preprint,
    /// Standalone book or monograph.
    Book,
    /// Book chapter or section in an edited collection.
    BookChapter,
    /// Doctoral dissertation or Master's thesis.
    Thesis,
    /// Technical report, white paper, or working paper.
    Report,
    /// Presentation slides, talk, or poster.
    Presentation,
}

impl DocumentType {
    pub fn as_str(&self) -> &'static str {
        match self {
            DocumentType::JournalArticle => "Journal Article",
            DocumentType::ConferenceProceedings => "Conference Proceedings",
            DocumentType::Preprint => "Preprint",
            DocumentType::Book => "Book",
            DocumentType::BookChapter => "Book Chapter",
            DocumentType::Thesis => "Thesis",
            DocumentType::Report => "Report",
            DocumentType::Presentation => "Presentation",
            DocumentType::Document => "Document",
        }
    }

    pub fn display_label(&self) -> &'static str {
        self.as_str()
    }

    pub fn db_str(&self) -> &'static str {
        match self {
            DocumentType::JournalArticle => "journal_article",
            DocumentType::ConferenceProceedings => "conference_proceedings",
            DocumentType::Preprint => "preprint",
            DocumentType::Book => "book",
            DocumentType::BookChapter => "book_chapter",
            DocumentType::Thesis => "thesis",
            DocumentType::Report => "report",
            DocumentType::Presentation => "presentation",
            DocumentType::Document => "document",
        }
    }

    pub fn bibtex_entry_type(&self) -> &'static str {
        match self {
            DocumentType::JournalArticle => "article",
            DocumentType::ConferenceProceedings => "inproceedings",
            DocumentType::Preprint => "misc",
            DocumentType::Book => "book",
            DocumentType::BookChapter => "incollection",
            DocumentType::Thesis => "phdthesis",
            DocumentType::Report => "techreport",
            DocumentType::Presentation => "misc",
            DocumentType::Document => "misc",
        }
    }
}

impl std::fmt::Display for DocumentType {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "{}", self.as_str())
    }
}

impl From<&str> for DocumentType {
    fn from(s: &str) -> Self {
        match s.trim().to_lowercase().as_str() {
            "journal_article" | "journal article" | "journal" | "article" => {
                DocumentType::JournalArticle
            }
            "conference_proceedings"
            | "conference proceedings"
            | "conference"
            | "proceedings"
            | "inproceedings" => DocumentType::ConferenceProceedings,
            "preprint" | "preprints" | "preprint (arxiv)" | "arxiv" => DocumentType::Preprint,
            "book" => DocumentType::Book,
            "book_chapter" | "book chapter" | "chapter" | "incollection" | "inbook" => {
                DocumentType::BookChapter
            }
            "thesis" | "phdthesis" | "mastersthesis" | "dissertation" => DocumentType::Thesis,
            "report" | "techreport" | "technical report" | "white paper" | "working paper" => {
                DocumentType::Report
            }
            "presentation" | "slides" | "poster" | "talk" => DocumentType::Presentation,
            _ => DocumentType::Document,
        }
    }
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
pub struct Document {
    pub id: String,
    pub file_path: PathBuf,
    pub file_name: String,
    pub title: String,
    pub authors: Vec<Author>,
    #[serde(default)]
    pub has_et_al: bool,
    #[serde(default)]
    pub publication_date: Option<String>,
    pub year: Option<i32>,
    pub venue: Option<String>,
    #[serde(default)]
    pub venue_short: Option<String>,
    #[serde(default)]
    pub author_keywords: Vec<String>,
    pub publisher: Option<String>,
    pub doi: Option<String>,
    pub arxiv_id: Option<String>,
    pub journal: Option<String>,
    pub volume: Option<String>,
    pub pages: Option<String>,
    pub abstract_text: Option<String>,
    pub text_content: Option<String>,
    pub fulltext_content: Option<String>,
    #[serde(default)]
    pub fulltext_format: FulltextFormat,
    #[serde(default)]
    pub pdftotext_content: Option<String>,
    #[serde(default)]
    pub tex_content: Option<String>,
    #[serde(default)]
    pub decompiled_content: Option<String>,
    #[serde(default)]
    pub references: Vec<ReferenceNode>,
    #[serde(default)]
    pub files: Vec<DocumentFile>,
    pub tags: Vec<String>,
    pub file_size_bytes: u64,
    #[serde(default)]
    pub duplicate_paths: Vec<PathBuf>,
    #[serde(default)]
    pub simhash: Option<u64>,
    #[serde(default)]
    pub processing_status: ProcessingStatus,
    #[serde(default)]
    pub document_type: DocumentType,
}

/// Backward-compatibility alias for Document
pub type Article = Document;

impl Document {
    /// Returns a concise display string for the authors, e.g. "Vaswani et al." or "Author 1 & Author 2".
    pub fn display_authors(&self) -> String {
        if self.authors.is_empty() {
            return "Unknown Author".to_string();
        }

        // Theses should only have a single author
        if self.doc_type() == DocumentType::Thesis {
            return self.authors[0].full_name();
        }

        if self.has_et_al {
            return format!("{} et al.", self.authors[0].display_name());
        }

        if self.authors.len() == 1 {
            return self.authors[0].full_name();
        }

        if self.authors.len() == 2 {
            return format!(
                "{} & {}",
                self.authors[0].full_name(),
                self.authors[1].full_name()
            );
        }

        format!("{} et al.", self.authors[0].display_name())
    }

    /// Display string for venue showing only the full title (or short title if full is missing).
    /// Does not append parenthesized short venue e.g. "Venue (Short Venue)".
    pub fn venue_display(&self) -> Option<String> {
        let raw = match (&self.venue, &self.venue_short) {
            (Some(v), _) if !v.trim().is_empty() => Some(v.as_str()),
            (_, Some(s)) if !s.trim().is_empty() => Some(s.as_str()),
            _ => None,
        }?;

        // Format thesis venues into clean "PhD Thesis" / "MSc Thesis"
        if crate::venue::is_thesis_venue(raw) || self.doc_type() == DocumentType::Thesis {
            return Some(crate::venue::normalize_thesis_venue(
                raw,
                self.publisher.as_deref(),
            ));
        }

        let unescaped = crate::text_utils::unescape_html(raw.trim());
        if let Some(short) = &self.venue_short {
            let short_suffix = format!("({})", short.trim());
            if unescaped.ends_with(&short_suffix) {
                let trimmed = unescaped[..unescaped.len() - short_suffix.len()].trim();
                if !trimmed.is_empty() {
                    return Some(trimmed.to_string());
                }
            }
        }

        if unescaped.ends_with(')') {
            if let Some(open_idx) = unescaped.rfind('(') {
                let inner = unescaped[open_idx + 1..unescaped.len() - 1].trim();
                let prefix = unescaped[..open_idx].trim();
                if !prefix.is_empty()
                    && !inner.is_empty()
                    && inner.len() <= 12
                    && inner.chars().all(|c| {
                        c.is_ascii_uppercase()
                            || c.is_ascii_digit()
                            || c == ' '
                            || c == '-'
                            || c == '.'
                    })
                {
                    return Some(prefix.to_string());
                }
            }
        }

        Some(unescaped)
    }

    /// Computes the 64-bit SimHash of this document using title, primary author surname, and year.
    pub fn calculate_simhash(&self) -> u64 {
        let first_author = self.authors.first().map(|a| a.last_name.as_str());
        crate::simhash::compute_paper_simhash(&self.title, first_author, self.year)
    }

    /// Primary author (first author or single author).
    pub fn primary_author(&self) -> &str {
        self.authors
            .first()
            .map(|a| a.display_name())
            .unwrap_or("Unknown")
    }

    /// List of author full names as strings
    pub fn author_names(&self) -> Vec<String> {
        self.authors.iter().map(|a| a.full_name()).collect()
    }

    /// Returns the active/highest-priority fulltext content according to precedence:
    /// 1. `.tex` (LaTeX source from arXiv or companion source)
    /// 2. `decompiled` (Decompiled via LLM)
    /// 3. `pdftotext` (Extracted plain text)
    /// Fallback to legacy `fulltext_content` or `text_content`.
    pub fn effective_fulltext(&self) -> Option<&str> {
        if let Some(ref tex) = self.tex_content {
            Some(tex)
        } else if let Some(ref dec) = self.decompiled_content {
            Some(dec)
        } else if let Some(ref pdf) = self.pdftotext_content {
            Some(pdf)
        } else if let Some(ref ft) = self.fulltext_content {
            Some(ft)
        } else if let Some(ref tc) = self.text_content {
            Some(tc)
        } else {
            None
        }
    }

    /// Label describing which source of fulltext is active/prioritized
    pub fn active_fulltext_source_label(&self) -> &'static str {
        if self.tex_content.is_some() {
            "LaTeX (.tex)"
        } else if self.decompiled_content.is_some() {
            "Decompiled LLM"
        } else if self.pdftotext_content.is_some() {
            "pdftotext"
        } else if self.fulltext_content.is_some() {
            match self.fulltext_format {
                FulltextFormat::Tex => "LaTeX (.tex)",
                FulltextFormat::Decompiled => "Decompiled LLM",
                _ => "pdftotext",
            }
        } else {
            "None"
        }
    }

    /// Checks if this paper is identified as an arXiv document
    pub fn is_arxiv(&self) -> bool {
        self.arxiv_id.is_some()
            || self.file_name.to_lowercase().contains("arxiv")
            || self
                .doi
                .as_deref()
                .map(|d| d.to_lowercase().contains("arxiv"))
                .unwrap_or(false)
    }

    /// Checks if bibliographic metadata has been extracted or enriched
    pub fn has_metadata(&self) -> bool {
        self.tags.iter().any(|t| {
            t == "extracted:local"
                || t == "stage1:completed"
                || t == "stage1"
                || t.starts_with("enriched_by:")
                || t == "stage2:completed"
                || t == "stage2:api"
                || t == "stage2:gemini"
        }) || self.is_enriched()
            || self.pdftotext_content.is_some()
    }

    /// Label describing the origin and status of bibliographic metadata
    pub fn metadata_source_label(&self) -> &'static str {
        if self
            .tags
            .iter()
            .any(|t| t == "enriched_by:gemini" || t == "stage2:gemini")
        {
            "✓ Gemini LLM"
        } else if self
            .tags
            .iter()
            .any(|t| t == "enriched_by:api" || t == "stage2:api")
            || self.is_enriched()
        {
            if self.arxiv_id.is_some() {
                "✓ arXiv API"
            } else if self.doi.is_some() {
                "✓ CrossRef DOI"
            } else {
                "✓ API Enriched"
            }
        } else if self.has_metadata() {
            "✓ Local Extracted"
        } else {
            "○ Pending"
        }
    }

    /// Checks if fulltext is available (LaTeX .tex, decompiled LaTeX, or pdftotext)
    pub fn has_fulltext(&self) -> bool {
        self.tex_content.is_some()
            || self.decompiled_content.is_some()
            || self.pdftotext_content.is_some()
            || self.fulltext_content.is_some()
    }

    /// Label describing available fulltext source format
    pub fn fulltext_source_label(&self) -> &'static str {
        if self.tex_content.is_some() {
            "✓ LaTeX (.tex)"
        } else if self.decompiled_content.is_some() {
            "✓ Decompiled LLM"
        } else if self.pdftotext_content.is_some() {
            "✓ pdftotext"
        } else if self.fulltext_content.is_some() {
            match self.fulltext_format {
                FulltextFormat::Tex => "✓ LaTeX (.tex)",
                FulltextFormat::Decompiled => "✓ Decompiled LLM",
                _ => "✓ pdftotext",
            }
        } else {
            "○ No text extracted"
        }
    }

    /// Checks if vector embeddings have been generated and indexed in LanceDB
    pub fn has_embeddings(&self) -> bool {
        self.tags
            .iter()
            .any(|t| t == "vectorized" || t == "embedded")
    }

    /// Label describing vector embeddings status
    pub fn embeddings_status_label(&self) -> &'static str {
        if self.has_embeddings() {
            "✓ LanceDB (384-d)"
        } else {
            "○ Not generated"
        }
    }

    /// Checks if decompiled LaTeX fulltext is available
    pub fn has_decompiled(&self) -> bool {
        self.decompiled_content.is_some()
            || self
                .tags
                .iter()
                .any(|t| t == "decompiled" || t == "stage4:completed")
    }

    /// Count of completed steps across the 3 core pipeline items (0 to 3)
    pub fn completed_pipeline_steps(&self) -> usize {
        let mut count = 0;
        if self.has_metadata() {
            count += 1;
        }
        if self.has_fulltext() {
            count += 1;
        }
        if self.has_embeddings() {
            count += 1;
        }
        count
    }

    /// Percentage of pipeline completion (0% to 100%)
    pub fn pipeline_progress_percent(&self) -> u32 {
        match self.completed_pipeline_steps() {
            0 => 0,
            1 => 33,
            2 => 66,
            3 => 100,
            _ => 100,
        }
    }

    // --- Aliases for backward compatibility ---

    #[inline]
    pub fn has_stage_1(&self) -> bool {
        self.has_metadata()
    }

    #[inline]
    pub fn stage_1_source_label(&self) -> &'static str {
        self.metadata_source_label()
    }

    #[inline]
    pub fn has_stage_2(&self) -> bool {
        self.has_fulltext()
    }

    #[inline]
    pub fn stage_2_fulltext_label(&self) -> &'static str {
        self.fulltext_source_label()
    }

    #[inline]
    pub fn stage_2_source_label(&self) -> Option<&'static str> {
        Some(self.fulltext_source_label())
    }

    #[inline]
    pub fn has_stage_3(&self) -> bool {
        self.has_embeddings()
    }

    #[inline]
    pub fn stage_3_embeddings_label(&self) -> &'static str {
        self.embeddings_status_label()
    }

    #[inline]
    pub fn has_stage_4(&self) -> bool {
        self.has_decompiled()
    }

    #[inline]
    pub fn completed_stages_count(&self) -> usize {
        self.completed_pipeline_steps()
    }

    #[inline]
    pub fn stage_progress_percent(&self) -> u32 {
        self.pipeline_progress_percent()
    }

    /// Determines the effective processing status, falling back to heuristic inference
    /// if the document was loaded without an explicit processing_status set.
    pub fn status(&self) -> ProcessingStatus {
        if self.processing_status != ProcessingStatus::Unprocessed {
            return self.processing_status;
        }
        // Inference fallback: if abstract or references or fulltext or normalized venue/publisher exist
        if self.abstract_text.is_some()
            || !self.references.is_empty()
            || self.tex_content.is_some()
            || self.decompiled_content.is_some()
            || self.fulltext_format != FulltextFormat::None
            || (self.venue.is_some() && self.venue_short.is_some())
            || (self.venue.is_some() && self.publisher.is_some())
        {
            ProcessingStatus::Enriched
        } else if self.text_content.is_some()
            || self.fulltext_content.is_some()
            || self.pdftotext_content.is_some()
        {
            ProcessingStatus::Parsed
        } else {
            ProcessingStatus::Unprocessed
        }
    }

    /// Infers document type based on metadata fields, venue, journal, and title.
    pub fn infer_document_type(&self) -> DocumentType {
        fn contains_word(text: &str, target: &str) -> bool {
            text.split(|c: char| !c.is_alphanumeric() && c != '.' && c != '\'')
                .any(|w| w.eq_ignore_ascii_case(target))
        }

        let venue_lower = self.venue.as_deref().unwrap_or("").to_lowercase();
        let journal_lower = self.journal.as_deref().unwrap_or("").to_lowercase();
        let publisher_lower = self.publisher.as_deref().unwrap_or("").to_lowercase();
        let title_lower = self.title.to_lowercase();
        let file_name_lower = self.file_name.to_lowercase();

        // 1. Presentation slides / talk / poster
        let is_presentation = |s: &str| {
            contains_word(s, "presentation")
                || contains_word(s, "slides")
                || contains_word(s, "poster")
                || contains_word(s, "keynote")
                || s.contains("slide deck")
                || contains_word(s, "talk")
        };
        if is_presentation(&title_lower)
            || is_presentation(&file_name_lower)
            || is_presentation(&venue_lower)
            || self.tags.iter().any(|t| is_presentation(&t.to_lowercase()))
        {
            return DocumentType::Presentation;
        }

        // 2. Thesis / Dissertation detection across languages (EN, PT, ES, FR, DE, NL, IT, Scand)
        let is_thesis = |s: &str| {
            contains_word(s, "thesis")
                || contains_word(s, "dissertation")
                || contains_word(s, "phd")
                || contains_word(s, "doctoral")
                || contains_word(s, "doctorate")
                // Portuguese & Spanish
                || contains_word(s, "tese")
                || contains_word(s, "tesis")
                || contains_word(s, "dissertacao")
                || contains_word(s, "disertacion")
                || contains_word(s, "doutorado")
                || contains_word(s, "doctorado")
                || contains_word(s, "mestrado")
                || contains_word(s, "maestria")
                || s.contains("dissertação")
                || s.contains("disertación")
                || s.contains("maestría")
                // French
                || contains_word(s, "these")
                || contains_word(s, "memoire")
                || s.contains("thèse")
                || s.contains("mémoire")
                // German
                || contains_word(s, "doktorarbeit")
                || contains_word(s, "masterarbeit")
                || contains_word(s, "diplomarbeit")
                || contains_word(s, "habilitation")
                // Dutch
                || contains_word(s, "proefschrift")
                || contains_word(s, "dissertatie")
                || contains_word(s, "masterscriptie")
                // Italian
                || contains_word(s, "dottorato")
                // Scandinavian
                || contains_word(s, "avhandling")
                || contains_word(s, "doktorsavhandling")
                || contains_word(s, "doktoravhandling")
                || contains_word(s, "masteroppgave")
                || contains_word(s, "hovedoppgave")
                || s.contains("ph.d.")
                || s.contains("master's thesis")
                || s.contains("masters thesis")
                || s.contains("master thesis")
                || s.contains("msc thesis")
                || s.contains("m.sc. thesis")
                || s.contains("doctor of philosophy")
        };
        if is_thesis(&venue_lower)
            || is_thesis(&journal_lower)
            || is_thesis(&publisher_lower)
            || is_thesis(&title_lower)
            || is_thesis(&file_name_lower)
            || self.tags.iter().any(|t| is_thesis(&t.to_lowercase()))
        {
            return DocumentType::Thesis;
        }

        // 3. Technical Report / White paper / Working paper
        let is_report = |s: &str| {
            s.contains("technical report")
                || s.contains("tech report")
                || s.contains("tech. rep.")
                || s.contains("research report")
                || s.contains("open-file report")
                || s.contains("annual report")
                || s.contains("white paper")
                || s.contains("working paper")
                || s.contains("technical note")
                || s.contains("lecture notes")
                || s.contains("inversion project")
                || s.contains("sep report")
                || s.contains("cwp report")
        };
        if is_report(&venue_lower)
            || is_report(&journal_lower)
            || is_report(&publisher_lower)
            || is_report(&title_lower)
            || self.tags.iter().any(|t| is_report(&t.to_lowercase()))
        {
            return DocumentType::Report;
        }

        // 4. Conference Proceedings
        if venue_lower.contains("proceeding")
            || venue_lower.contains("conference")
            || venue_lower.contains("proc.")
            || venue_lower.contains("symposium")
            || venue_lower.contains("workshop")
            || venue_lower.contains("congress")
            || venue_lower.contains("iclr")
            || venue_lower.contains("neurips")
            || venue_lower.contains("icml")
            || venue_lower.contains("cvpr")
            || venue_lower.contains("eccv")
            || venue_lower.contains("iccv")
            || venue_lower.contains("acl")
            || venue_lower.contains("emnlp")
            || venue_lower.contains("extended abstract")
            || venue_lower.contains("expanded abstract")
        {
            return DocumentType::ConferenceProceedings;
        }

        // 5. Book or Book Chapter
        let is_book_related = venue_lower.contains("book")
            || publisher_lower.contains("press")
            || publisher_lower.contains("springer")
            || venue_lower.contains("in:")
            || venue_lower.contains("in ")
            || venue_lower.contains("chapter")
            || venue_lower.contains("handbook")
            || venue_lower.contains("advances in");

        if is_book_related {
            // Classify as Book Chapter if page numbers or chapter indicators are present, otherwise Book
            let has_chapter_indicators = self.pages.is_some()
                || venue_lower.contains("chapter")
                || venue_lower.contains("in:")
                || venue_lower.contains("in ")
                || venue_lower.contains("handbook")
                || title_lower.contains("chapter");

            if has_chapter_indicators {
                return DocumentType::BookChapter;
            } else {
                return DocumentType::Book;
            }
        }

        // 6. Preprint (arXiv, bioRxiv, medRxiv, EarthArXiv, ChemRxiv, SSRN, TechRxiv, etc.)
        let is_preprint = |s: &str| {
            contains_word(s, "preprint")
                || contains_word(s, "preprints")
                || contains_word(s, "eprint")
                || s.contains("arxiv")
                || s.contains("biorxiv")
                || s.contains("medrxiv")
                || s.contains("chemrxiv")
                || s.contains("eartharxiv")
                || s.contains("techrxiv")
                || s.contains("ssrn")
                || s.contains("research square")
                || s.contains("osf preprints")
                || s.contains("preprints.org")
        };
        if self.arxiv_id.is_some()
            || is_preprint(&venue_lower)
            || is_preprint(&journal_lower)
            || is_preprint(&publisher_lower)
            || is_preprint(&title_lower)
            || self.tags.iter().any(|t| is_preprint(&t.to_lowercase()))
        {
            return DocumentType::Preprint;
        }

        // 7. Journal Article
        if !venue_lower.is_empty() || !journal_lower.is_empty() || self.doi.is_some() {
            return DocumentType::JournalArticle;
        }

        // 8. Fallbacks
        if self.arxiv_id.is_some() {
            DocumentType::Preprint
        } else {
            DocumentType::Document
        }
    }

    /// Returns the effective document type, using the explicit type if set,
    /// or falling back to heuristic inference.
    pub fn doc_type(&self) -> DocumentType {
        if self.document_type != DocumentType::Document {
            self.document_type
        } else {
            self.infer_document_type()
        }
    }

    /// Whether this document has been deeply parsed and enhanced with metadata.
    pub fn is_enriched(&self) -> bool {
        self.status() == ProcessingStatus::Enriched
    }

    /// Whether this is a simple raw PDF with little to no processing.
    pub fn is_unprocessed(&self) -> bool {
        self.status() == ProcessingStatus::Unprocessed
    }

    /// Returns a detailed summary of what metadata components are present vs missing.
    pub fn metadata_health(&self) -> MetadataHealth {
        MetadataHealth {
            is_enriched: self.is_enriched(),
            has_abstract: self
                .abstract_text
                .as_ref()
                .map(|a| !a.trim().is_empty())
                .unwrap_or(false),
            has_fulltext: self.effective_fulltext().is_some(),
            fulltext_format: self.fulltext_format,
            has_pdftotext: self.pdftotext_content.is_some(),
            has_tex: self.tex_content.is_some(),
            has_decompiled: self.decompiled_content.is_some(),
            references_count: self.references.len(),
            has_venue: self.venue.is_some(),
            has_venue_short: self.venue_short.is_some(),
            has_publisher: self.publisher.is_some(),
            has_doi: self.doi.is_some(),
            has_arxiv: self.arxiv_id.is_some(),
            has_simhash: self.simhash.is_some(),
            author_count: self.authors.len(),
            stage_1: self.has_stage_1(),
            stage_2: self.has_stage_2(),
            stage_3: self.has_stage_3(),
            stage_4: self.has_stage_4(),
        }
    }

    /// Deterministic citation key (e.g. `vaswani2017attention`).
    pub fn citation_key(&self) -> String {
        let author_token = self
            .authors
            .first()
            .map(|a| {
                a.last_name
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

        let clean_title = crate::text_utils::strip_html_tags(&self.title);
        let title_word = clean_title
            .split_whitespace()
            .next()
            .unwrap_or("paper")
            .chars()
            .filter(|c| c.is_alphanumeric())
            .collect::<String>()
            .to_lowercase();

        format!("{}{}{}", author_token, year_str, title_word)
    }

    /// Returns the document title with all HTML tags stripped to clean plain text.
    pub fn plain_title(&self) -> String {
        crate::text_utils::strip_html_tags(&self.title)
    }

    /// Format as clean BibTeX entry.
    pub fn to_bibtex(&self) -> String {
        let key = self.citation_key();
        let effective_type = self.doc_type();
        let author_str = if self.authors.is_empty() {
            "Unknown".to_string()
        } else if effective_type == DocumentType::Thesis {
            self.authors[0].to_bibtex_author()
        } else {
            let names: Vec<String> = self.authors.iter().map(|a| a.to_bibtex_author()).collect();
            if self.has_et_al {
                format!("{} and others", names.join(" and "))
            } else {
                names.join(" and ")
            }
        };

        let entry_type = match effective_type {
            DocumentType::Thesis => {
                let s = self.title.to_lowercase();
                let v = self.venue.as_deref().unwrap_or("").to_lowercase();
                let is_master = s.contains("master")
                    || v.contains("master")
                    || s.contains("msc")
                    || v.contains("msc")
                    || s.contains("m.sc.")
                    || v.contains("m.sc.")
                    || s.contains("mestrado")
                    || v.contains("mestrado")
                    || s.contains("maestría")
                    || v.contains("maestria")
                    || s.contains("mémoire")
                    || v.contains("memoire")
                    || s.contains("masterarbeit")
                    || v.contains("masterarbeit")
                    || s.contains("diplomarbeit")
                    || v.contains("diplomarbeit")
                    || s.contains("magisterarbeit")
                    || v.contains("magisterarbeit")
                    || s.contains("masterscriptie")
                    || v.contains("masterscriptie")
                    || s.contains("afstudeerscriptie")
                    || v.contains("afstudeerscriptie")
                    || s.contains("tesi magistrale")
                    || v.contains("tesi magistrale")
                    || s.contains("masteroppgave")
                    || v.contains("masteroppgave")
                    || s.contains("hovedoppgave")
                    || v.contains("hovedoppgave");
                if is_master {
                    "mastersthesis"
                } else {
                    "phdthesis"
                }
            }
            DocumentType::Preprint => {
                if self.venue.is_some() || self.journal.is_some() {
                    "article"
                } else {
                    "misc"
                }
            }
            other => other.bibtex_entry_type(),
        };

        let bib_title = crate::text_utils::html_to_bibtex(&self.title);

        let mut lines = Vec::new();
        lines.push(format!("@{entry_type}{{{key},"));
        lines.push(format!("  title   = {{{bib_title}}},"));
        lines.push(format!("  author  = {{{author_str}}},"));

        if let Some(year) = self.year {
            lines.push(format!("  year    = {{{year}}},"));
        }

        if effective_type == DocumentType::ConferenceProceedings
            || effective_type == DocumentType::BookChapter
        {
            if let Some(venue) = &self.venue {
                lines.push(format!("  booktitle = {{{venue}}},"));
            } else if let Some(journal) = &self.journal {
                lines.push(format!("  booktitle = {{{journal}}},"));
            }
        } else if effective_type == DocumentType::Thesis {
            if let Some(publisher) = &self.publisher {
                lines.push(format!("  school  = {{{publisher}}},"));
            } else if let Some(venue) = &self.venue {
                lines.push(format!("  school  = {{{venue}}},"));
            }
        } else if effective_type == DocumentType::Report {
            if let Some(publisher) = &self.publisher {
                lines.push(format!("  institution = {{{publisher}}},"));
            } else if let Some(venue) = &self.venue {
                lines.push(format!("  institution = {{{venue}}},"));
            }
        } else if effective_type != DocumentType::Book {
            if let Some(venue) = &self.venue {
                lines.push(format!("  journal = {{{venue}}},"));
            } else if let Some(journal) = &self.journal {
                lines.push(format!("  journal = {{{journal}}},"));
            }
        }

        if let Some(publisher) = &self.publisher {
            if effective_type != DocumentType::Thesis && effective_type != DocumentType::Report {
                lines.push(format!("  publisher = {{{publisher}}},"));
            }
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

    /// Returns canonical file
    pub fn canonical_file(&self) -> Option<&DocumentFile> {
        self.files.iter().find(|f| f.role == FileRole::Canonical)
    }

    /// Returns supplementary files
    pub fn supplementary_files(&self) -> Vec<&DocumentFile> {
        self.files
            .iter()
            .filter(|f| f.role == FileRole::Supplementary)
            .collect()
    }

    /// Extracts text from the first pages of the PDF if not already loaded.
    pub fn extract_text_snippet(&mut self) -> Option<&str> {
        if self.fulltext_content.is_none() && self.file_path.exists() {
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
                    self.text_content = Some(text.clone());
                    self.fulltext_content = Some(text);
                    self.fulltext_format = FulltextFormat::Txt;
                }
            }
        }
        self.fulltext_content.as_deref()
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
            if author.full_name().to_lowercase().contains(token) {
                return true;
            }
        }
        if let Some(year) = self.year {
            if year.to_string().contains(token) {
                return true;
            }
        }
        if let Some(venue) = &self.venue {
            if venue.to_lowercase().contains(token) {
                return true;
            }
        }
        if let Some(publisher) = &self.publisher {
            if publisher.to_lowercase().contains(token) {
                return true;
            }
        }
        for kw in &self.author_keywords {
            if kw.to_lowercase().contains(token) {
                return true;
            }
        }
        if let Some(arxiv_id) = &self.arxiv_id {
            let aid_lower = arxiv_id.to_lowercase();
            let clean_aid = aid_lower.trim_start_matches("arxiv:").trim();
            let clean_tok = token
                .trim_start_matches("arxiv:")
                .trim_start_matches("https://arxiv.org/abs/")
                .trim_start_matches("https://arxiv.org/pdf/")
                .trim();
            if aid_lower.contains(token)
                || clean_aid.contains(clean_tok)
                || (!clean_tok.is_empty() && clean_tok.contains(clean_aid))
            {
                return true;
            }
        }
        if let Some(doi) = &self.doi {
            let doi_lower = doi.to_lowercase();
            let clean_d = doi_lower
                .trim_start_matches("doi:")
                .trim_start_matches("https://doi.org/")
                .trim();
            let clean_tok = token
                .trim_start_matches("doi:")
                .trim_start_matches("https://doi.org/")
                .trim();
            if doi_lower.contains(token)
                || clean_d.contains(clean_tok)
                || (!clean_tok.is_empty() && clean_tok.contains(clean_d))
            {
                return true;
            }
        }
        if let Some(journal) = &self.journal {
            if journal.to_lowercase().contains(token) {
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
        if self
            .file_path
            .to_string_lossy()
            .to_lowercase()
            .contains(token)
        {
            return true;
        }
        if let Some(abs) = &self.abstract_text {
            if abs.to_lowercase().contains(token) {
                return true;
            }
        }
        if let Some(txt) = self.effective_fulltext() {
            if txt.to_lowercase().contains(token) {
                return true;
            }
        }
        false
    }

    /// Opens the PDF using the system's default viewer (e.g. xdg-open on Linux).
    pub fn open_in_system_viewer(&self) -> Result<(), std::io::Error> {
        Self::open_in_system_viewer_for_path(&self.file_path)
    }

    /// Opens an arbitrary PDF path using the system's default viewer.
    pub fn open_in_system_viewer_for_path(path: &std::path::Path) -> Result<(), std::io::Error> {
        opener::open(path)
            .map_err(|e| std::io::Error::new(std::io::ErrorKind::Other, e.to_string()))
    }

    /// Opens the containing folder in the system file manager and reveals the file.
    pub fn open_file_location(&self) -> Result<(), std::io::Error> {
        Self::open_file_location_for_path(&self.file_path)
    }

    /// Opens the containing folder in the system file manager for an arbitrary path.
    pub fn open_file_location_for_path(path: &std::path::Path) -> Result<(), std::io::Error> {
        let p_canon = path.canonicalize().unwrap_or_else(|_| path.to_path_buf());

        #[cfg(target_os = "linux")]
        {
            // 1. Primary: Standard FreeDesktop FileManager1 D-Bus interface.
            // This is the cleanest cross-DE approach: whichever file manager owns the active session bus
            // (Dolphin on KDE, Nautilus on GNOME, Nemo on Cinnamon, Thunar on XFCE) receives the ShowItems
            // call without conflicting even if multiple file managers are installed.
            // Using standard RFC percent-encoded file URI ensures commas and spaces never break parsing.
            if let Ok(file_url) = url::Url::from_file_path(&p_canon) {
                let uri_str = file_url.as_str();
                if let Ok(status) = std::process::Command::new("dbus-send")
                    .args([
                        "--session",
                        "--dest=org.freedesktop.FileManager1",
                        "--type=method_call",
                        "/org/freedesktop/FileManager1",
                        "org.freedesktop.FileManager1.ShowItems",
                        &format!("array:string:{uri_str}"),
                        "string:",
                    ])
                    .status()
                {
                    if status.success() {
                        return Ok(());
                    }
                }
            }

            // 2. Secondary: If D-Bus call did not succeed, inspect XDG_CURRENT_DESKTOP to target the active DE
            let current_desktop = std::env::var("XDG_CURRENT_DESKTOP")
                .unwrap_or_default()
                .to_lowercase();

            if current_desktop.contains("kde") {
                if std::process::Command::new("dolphin")
                    .arg("--select")
                    .arg(&p_canon)
                    .spawn()
                    .is_ok()
                {
                    return Ok(());
                }
            } else if current_desktop.contains("cinnamon") {
                if std::process::Command::new("nemo")
                    .arg("--no-desktop")
                    .arg(&p_canon)
                    .spawn()
                    .is_ok()
                {
                    return Ok(());
                }
            } else if current_desktop.contains("mate") {
                if std::process::Command::new("caja")
                    .arg("--select")
                    .arg(&p_canon)
                    .spawn()
                    .is_ok()
                {
                    return Ok(());
                }
            } else if current_desktop.contains("gnome") || current_desktop.contains("ubuntu") {
                if std::process::Command::new("nautilus")
                    .arg("--select")
                    .arg(&p_canon)
                    .spawn()
                    .is_ok()
                {
                    return Ok(());
                }
            }

            // 3. Tertiary fallback: try any known file manager binary in order
            for (bin, arg) in [
                ("nautilus", "--select"),
                ("dolphin", "--select"),
                ("nemo", "--no-desktop"),
                ("caja", "--select"),
            ] {
                if std::process::Command::new(bin)
                    .arg(arg)
                    .arg(&p_canon)
                    .spawn()
                    .is_ok()
                {
                    return Ok(());
                }
            }
        }

        #[cfg(target_os = "macos")]
        {
            // macOS Finder reveal
            if std::process::Command::new("open")
                .arg("-R")
                .arg(&p_canon)
                .spawn()
                .is_ok()
            {
                return Ok(());
            }
        }

        #[cfg(target_os = "windows")]
        {
            // Windows Explorer select
            if std::process::Command::new("explorer")
                .arg(format!("/select,\"{}\"", p_canon.to_string_lossy()))
                .spawn()
                .is_ok()
            {
                return Ok(());
            }
        }

        let target = path.parent().unwrap_or(path);
        opener::open(target).map_err(|e| std::io::Error::other(e.to_string()))
    }

    /// Authoritatively determines if two documents represent the exact same scholarly article or publication,
    /// relying on DOI, arXiv ID, or title + authors + year + venue equivalence,
    /// rather than brittle filesystem filenames.
    pub fn is_same_article(&self, other: &Document) -> bool {
        // Fast path: identical document ID or exact same canonical file path
        if self.id == other.id || self.file_path == other.file_path {
            return true;
        }

        // 1. Authoritative DOI equivalence
        if let (Some(doi_a), Some(doi_b)) = (&self.doi, &other.doi) {
            let clean_a = normalize_doi(doi_a);
            let clean_b = normalize_doi(doi_b);
            if !clean_a.is_empty() && !clean_b.is_empty() {
                if clean_a == clean_b {
                    // Guard against OCR/fuzzy mismatch where years differ wildly (> 3 yrs) and titles share no words
                    if let (Some(y_a), Some(y_b)) = (self.year, other.year) {
                        if (y_a - y_b).abs() > 3 {
                            let norm_a = normalize_title(&self.title);
                            let norm_b = normalize_title(&other.title);
                            if !check_title_similarity(&norm_a, &norm_b) {
                                return false;
                            }
                        }
                    }
                    return true;
                } else {
                    // Different valid DOIs denote distinct published articles
                    return false;
                }
            }
        }

        // 2. Authoritative arXiv ID equivalence
        if let (Some(arxiv_a), Some(arxiv_b)) = (&self.arxiv_id, &other.arxiv_id) {
            let clean_a = normalize_arxiv_id(arxiv_a);
            let clean_b = normalize_arxiv_id(arxiv_b);
            if !clean_a.is_empty() && !clean_b.is_empty() {
                if clean_a == clean_b {
                    return true;
                } else {
                    return false;
                }
            }
        }

        // 3. Multi-part publications must NEVER be merged (Part I vs Part II, Chapter 1 vs 2)
        if has_conflicting_parts(&self.title, &other.title)
            || has_conflicting_parts(&self.file_name, &other.file_name)
        {
            return false;
        }

        // 4. Normalized title similarity
        let norm_title_a = normalize_title(&self.title);
        let norm_title_b = normalize_title(&other.title);

        let title_matches = if !norm_title_a.is_empty() && !norm_title_b.is_empty() {
            check_title_similarity(&norm_title_a, &norm_title_b)
        } else {
            false
        };

        let simhash_matches = {
            let h_a = self.simhash.unwrap_or_else(|| self.calculate_simhash());
            let h_b = other.simhash.unwrap_or_else(|| other.calculate_simhash());
            h_a != 0
                && h_b != 0
                && crate::simhash::hamming_distance(h_a, h_b) <= 3
                && !norm_title_a.is_empty()
                && !norm_title_b.is_empty()
        };

        if !title_matches && !simhash_matches {
            return false;
        }

        // 5. Author compatibility: must share at least one author surname when authors are known
        if !check_authors_compatibility(&self.authors, &other.authors) {
            return false;
        }

        // 6. Year compatibility: within 2 years (accounts for preprint vs journal publication lag)
        if let (Some(y_a), Some(y_b)) = (self.year, other.year) {
            if (y_a - y_b).abs() > 2 {
                return false;
            }
        }

        // 7. Venue compatibility
        if !check_venues_compatibility(self.venue.as_deref(), other.venue.as_deref()) {
            return false;
        }

        true
    }

    /// Returns a deterministic deduplication fingerprint for the document.
    pub fn fingerprint(&self) -> String {
        if let Some(arxiv) = &self.arxiv_id {
            let base_arxiv = normalize_arxiv_id(arxiv);
            if !base_arxiv.is_empty() {
                return format!("arxiv:{}", base_arxiv);
            }
        }

        if let Some(doi) = &self.doi {
            let clean_doi = normalize_doi(doi);
            if !clean_doi.is_empty() {
                return format!("doi:{}", clean_doi);
            }
        }

        let norm_author = self
            .authors
            .first()
            .map(|a| {
                a.last_name
                    .chars()
                    .filter(|c| c.is_alphabetic())
                    .collect::<String>()
                    .to_lowercase()
            })
            .filter(|s| !s.is_empty() && s != "unknown")
            .unwrap_or_else(|| "unknown".to_string());

        let year_str = self
            .year
            .map(|y| y.to_string())
            .unwrap_or_else(|| "none".to_string());

        let norm_title = normalize_title(&self.title);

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
    pub fn remove_duplicate_files_from_disk(&mut self) -> Result<(usize, u64), std::io::Error> {
        let mut count = 0;
        let mut bytes_freed = 0;
        let mut errors = Vec::new();

        let canonical_self = std::fs::canonicalize(&self.file_path).ok();
        let paths_to_remove: Vec<PathBuf> = self.duplicate_paths.drain(..).collect();

        for path in paths_to_remove {
            let size = std::fs::metadata(&path).map(|m| m.len()).unwrap_or(0);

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

/// Normalizes a DOI string by removing common URL/protocol prefixes, trimming whitespace, and converting to lowercase.
pub fn normalize_doi(doi: &str) -> String {
    let s = doi.trim();
    let s = s.strip_prefix("https://doi.org/").unwrap_or(s);
    let s = s.strip_prefix("http://dx.doi.org/").unwrap_or(s);
    let s = s.strip_prefix("https://dx.doi.org/").unwrap_or(s);
    let s = s.strip_prefix("http://doi.org/").unwrap_or(s);
    let s = s.strip_prefix("doi:").unwrap_or(s);
    s.trim().to_lowercase()
}

/// Normalizes an arXiv ID string by stripping the "arxiv:" prefix, trailing version (e.g. v1, v2), and lowercase.
pub fn normalize_arxiv_id(arxiv_id: &str) -> String {
    let s = arxiv_id.trim();
    let s = s.strip_prefix("arxiv:").unwrap_or(s);
    let s = s.strip_prefix("arXiv:").unwrap_or(s);
    let s = s.trim().to_lowercase();
    if let Some((base, ver)) = s.split_once('v') {
        if !ver.is_empty() && ver.chars().all(|c| c.is_ascii_digit()) {
            return base.to_string();
        }
    }
    s
}

/// Cleans duplicate title/filename copy counters like "(2)", "(3)", "(copy)" while preserving 4-digit years.
fn clean_duplicate_title_suffixes(title: &str) -> &str {
    let s = title.trim();
    if let Some(idx) = s.rfind('(') {
        if s.ends_with(')') {
            let inside = s[idx + 1..s.len() - 1].trim();
            if (inside.len() < 4 && inside.chars().all(|c| c.is_ascii_digit()))
                || inside.eq_ignore_ascii_case("copy")
            {
                return s[..idx].trim();
            }
        }
    }
    s
}

/// Normalizes an article title for authoritative bibliographic comparison:
/// strips duplicate counters, removes punctuation/symbols, collapses whitespace, and lowercases.
pub fn normalize_title(title: &str) -> String {
    let cleaned = clean_duplicate_title_suffixes(title);
    cleaned
        .chars()
        .filter(|c| c.is_alphanumeric() || c.is_whitespace())
        .collect::<String>()
        .split_whitespace()
        .collect::<Vec<_>>()
        .join(" ")
        .to_lowercase()
}

/// Returns true if a file stem or path indicates a duplicate copy on disk (e.g. `(2)`, `(3)`, `(copy)`).
pub fn is_duplicate_filename(path: &std::path::Path) -> bool {
    if let Some(stem) = path.file_stem().and_then(|s| s.to_str()) {
        let trimmed = stem.trim();
        if let Some(idx) = trimmed.rfind('(') {
            if trimmed.ends_with(')') {
                let inside = trimmed[idx + 1..trimmed.len() - 1].trim();
                return (inside.len() < 4 && inside.chars().all(|c| c.is_ascii_digit()))
                    || inside.eq_ignore_ascii_case("copy");
            }
        }
    }
    false
}

/// Checks if a filename is a non-informative raw hash, UUID, or raw arXiv ID (e.g. `lrLw-...`, `1805.02632.pdf`, `book0.pdf.pdf`).
pub fn is_raw_hash_filename(file_name: &str) -> bool {
    let name = file_name.trim();
    let stem = name
        .strip_suffix(".pdf")
        .or_else(|| name.strip_suffix(".PDF"))
        .unwrap_or(name);
    if stem.chars().all(|c| c.is_ascii_digit() || c == '.') && stem.contains('.') {
        return true;
    }
    if !stem.contains(' ')
        && stem.len() >= 20
        && stem
            .chars()
            .all(|c| c.is_ascii_alphanumeric() || c == '-' || c == '_')
    {
        return true;
    }
    let lower_stem = stem.to_lowercase();
    static GENERIC_PLACEHOLDER_RE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(r"(?i)^(?:untitled|no\s*title|unknown|download|\d+|[a-z]?\d{4,}|(?:book|doc|document|paper|file|draft|manuscript|output|main)\d*)$").unwrap()
    });
    if lower_stem.starts_with("unknown - unknown") || GENERIC_PLACEHOLDER_RE.is_match(&lower_stem) {
        return true;
    }
    false
}

/// Determines which document should be chosen as the primary canonical document when duplicates are merged.
pub fn is_better_canonical(candidate: &Document, existing: &Document) -> bool {
    // 1. Prefer enriched / parsed status over unprocessed
    let cand_status = match candidate.processing_status {
        ProcessingStatus::Enriched => 3,
        ProcessingStatus::Parsed => 2,
        ProcessingStatus::Unprocessed => 1,
    };
    let exist_status = match existing.processing_status {
        ProcessingStatus::Enriched => 3,
        ProcessingStatus::Parsed => 2,
        ProcessingStatus::Unprocessed => 1,
    };
    if cand_status != exist_status {
        return cand_status > exist_status;
    }

    // 2. Prefer standard persistent user documents over temporary, trash, or hidden cache directories
    let is_cache_or_temp = |p: &std::path::Path| {
        let lossy = p.to_string_lossy();
        lossy.starts_with("/tmp")
            || lossy.contains("/.cache/")
            || lossy.contains("/.trash/")
            || p.components().any(|c| {
                if let std::path::Component::Normal(s) = c {
                    let s_str = s.to_string_lossy();
                    s_str.starts_with('.') || s_str.starts_with("temp")
                } else {
                    false
                }
            })
    };
    let cand_is_temp = is_cache_or_temp(&candidate.file_path);
    let exist_is_temp = is_cache_or_temp(&existing.file_path);
    if cand_is_temp != exist_is_temp {
        return !cand_is_temp;
    }

    // 3. Prefer a clean, descriptive filename without duplicate markers like (2), (3)
    let cand_has_dup_name = is_duplicate_filename(&candidate.file_path);
    let exist_has_dup_name = is_duplicate_filename(&existing.file_path);
    if exist_has_dup_name && !cand_has_dup_name {
        return true;
    }
    if cand_has_dup_name && !exist_has_dup_name {
        return false;
    }

    // Prefer meaningful Mendeley filename over raw hash or arxiv ID filename (e.g. lrLw-... or 1805.02632.pdf)
    let cand_is_hash = is_raw_hash_filename(&candidate.file_name);
    let exist_is_hash = is_raw_hash_filename(&existing.file_name);
    if exist_is_hash && !cand_is_hash {
        return true;
    }
    if cand_is_hash && !exist_is_hash {
        return false;
    }

    // 4. Prefer regular files over symlinks
    let cand_is_symlink = candidate.file_path.is_symlink();
    let exist_is_symlink = existing.file_path.is_symlink();
    if exist_is_symlink && !cand_is_symlink {
        return true;
    }
    if cand_is_symlink && !exist_is_symlink {
        return false;
    }

    // 5. Prefer document with more metadata fields (DOI, venue, abstract, fulltext)
    let cand_score = (candidate.doi.is_some() as i32 * 2)
        + (candidate.venue.is_some() as i32 * 2)
        + (candidate.abstract_text.is_some() as i32)
        + (candidate.pdftotext_content.is_some() as i32);
    let exist_score = (existing.doi.is_some() as i32 * 2)
        + (existing.venue.is_some() as i32 * 2)
        + (existing.abstract_text.is_some() as i32)
        + (existing.pdftotext_content.is_some() as i32);
    if cand_score != exist_score {
        return cand_score > exist_score;
    }

    // 6. Prefer larger file size (aborted/truncated downloads are smaller)
    if candidate.file_size_bytes != existing.file_size_bytes {
        return candidate.file_size_bytes > existing.file_size_bytes;
    }

    // Tie-breaker: shorter path length
    candidate.file_path.to_string_lossy().len() < existing.file_path.to_string_lossy().len()
}

fn has_conflicting_parts(a: &str, b: &str) -> bool {
    let a_lower = a.to_lowercase();
    let b_lower = b.to_lowercase();
    let part_pairs = [
        ("part i", "part ii"),
        ("part 1", "part 2"),
        ("part 1", "part ii"),
        ("part i", "part 2"),
        ("part 2", "part 3"),
        ("part ii", "part iii"),
        ("chapter 1", "chapter 2"),
        ("parameter estimation i", "parameter estimation ii"),
    ];
    for (p1, p2) in part_pairs {
        if (a_lower.contains(p1) && b_lower.contains(p2))
            || (a_lower.contains(p2) && b_lower.contains(p1))
        {
            return true;
        }
    }
    false
}

fn author_surnames(authors: &[Author]) -> Vec<String> {
    authors
        .iter()
        .map(|a| {
            a.last_name
                .chars()
                .filter(|c| c.is_alphabetic())
                .collect::<String>()
                .to_lowercase()
        })
        .filter(|s| !s.is_empty() && s != "unknown" && s != "et" && s != "al")
        .collect()
}

fn check_authors_compatibility(a_authors: &[Author], b_authors: &[Author]) -> bool {
    if a_authors.is_empty() || b_authors.is_empty() {
        return true;
    }
    let a_surnames = author_surnames(a_authors);
    let b_surnames = author_surnames(b_authors);
    if a_surnames.is_empty() || b_surnames.is_empty() {
        return true;
    }

    for a in &a_surnames {
        for b in &b_surnames {
            if a == b || a.contains(b) || b.contains(a) {
                return true;
            }
        }
    }
    false
}

fn check_title_similarity(t1: &str, t2: &str) -> bool {
    if t1 == t2 && !t1.is_empty() {
        return true;
    }

    let words1: std::collections::HashSet<&str> = t1
        .split_whitespace()
        .filter(|w| !is_title_stopword(w))
        .collect();
    let words2: std::collections::HashSet<&str> = t2
        .split_whitespace()
        .filter(|w| !is_title_stopword(w))
        .collect();

    if words1.is_empty() || words2.is_empty() {
        return false;
    }

    let intersection = words1.intersection(&words2).count();
    let union = words1.union(&words2).count();
    let jaccard = (intersection as f64) / (union as f64);

    if jaccard >= 0.70 {
        return true;
    }

    // Prefix/subtitle containment
    if intersection >= 3 && (t1.starts_with(t2) || t2.starts_with(t1)) {
        return true;
    }

    if jaccard >= 0.50 && intersection >= 3 {
        return true;
    }

    // Character 3-gram similarity for compound words (e.g. "antialiasing" vs "anti aliasing")
    if char_trigram_jaccard(t1, t2) >= 0.65 {
        return true;
    }

    false
}

fn char_trigram_jaccard(s1: &str, s2: &str) -> f64 {
    let clean1: Vec<char> = s1.chars().filter(|c| c.is_alphanumeric()).collect();
    let clean2: Vec<char> = s2.chars().filter(|c| c.is_alphanumeric()).collect();
    if clean1.len() < 3 || clean2.len() < 3 {
        return 0.0;
    }
    let mut trigrams1 = std::collections::HashSet::new();
    for w in clean1.windows(3) {
        trigrams1.insert((w[0], w[1], w[2]));
    }
    let mut trigrams2 = std::collections::HashSet::new();
    for w in clean2.windows(3) {
        trigrams2.insert((w[0], w[1], w[2]));
    }
    let inter = trigrams1.intersection(&trigrams2).count();
    let union = trigrams1.union(&trigrams2).count();
    if union == 0 {
        0.0
    } else {
        (inter as f64) / (union as f64)
    }
}

fn is_title_stopword(w: &str) -> bool {
    matches!(
        w,
        "a" | "an"
            | "the"
            | "and"
            | "or"
            | "of"
            | "in"
            | "on"
            | "at"
            | "to"
            | "for"
            | "with"
            | "by"
            | "from"
            | "via"
            | "using"
            | "is"
            | "are"
            | "was"
    )
}

fn check_venues_compatibility(v1: Option<&str>, v2: Option<&str>) -> bool {
    let (v1, v2) = match (v1, v2) {
        (Some(a), Some(b)) => (a.trim(), b.trim()),
        _ => return true,
    };
    if v1.is_empty() || v2.is_empty() {
        return true;
    }

    let low1 = v1.to_lowercase();
    let low2 = v2.to_lowercase();

    // Preprints are compatible with journals/conferences
    if low1.contains("arxiv")
        || low1.contains("preprint")
        || low2.contains("arxiv")
        || low2.contains("preprint")
    {
        return true;
    }

    if low1 == low2 || low1.contains(&low2) || low2.contains(&low1) {
        return true;
    }

    let is_seg1 = low1.contains("seg") || low1.contains("exploration geophysicists");
    let is_seg2 = low2.contains("seg") || low2.contains("exploration geophysicists");
    if is_seg1 && is_seg2 {
        return true;
    }

    let is_eage1 = low1.contains("eage") || low1.contains("geoscientists & engineers");
    let is_eage2 = low2.contains("eage") || low2.contains("geoscientists & engineers");
    if is_eage1 && is_eage2 {
        return true;
    }

    let is_ieee1 = low1.contains("ieee");
    let is_ieee2 = low2.contains("ieee");
    if is_ieee1 && is_ieee2 {
        return true;
    }

    let is_major1 = is_mutually_exclusive_journal(&low1);
    let is_major2 = is_mutually_exclusive_journal(&low2);
    if is_major1 && is_major2 && low1 != low2 {
        return false;
    }

    true
}

fn is_mutually_exclusive_journal(low: &str) -> bool {
    low == "geophysics"
        || low == "geophysical prospecting"
        || low == "geophysical journal international"
        || low.contains("physical review")
        || low.contains("nature")
        || low.contains("science")
        || low.contains("acoustical society of america")
}

/// Metadata health breakdown assessing deep parsing and extraction coverage.
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct MetadataHealth {
    pub is_enriched: bool,
    pub has_abstract: bool,
    pub has_fulltext: bool,
    pub fulltext_format: FulltextFormat,
    pub has_pdftotext: bool,
    pub has_tex: bool,
    pub has_decompiled: bool,
    pub references_count: usize,
    pub has_venue: bool,
    pub has_venue_short: bool,
    pub has_publisher: bool,
    pub has_doi: bool,
    pub has_arxiv: bool,
    pub has_simhash: bool,
    pub author_count: usize,
    pub stage_1: bool,
    pub stage_2: bool,
    pub stage_3: bool,
    pub stage_4: bool,
}

#[cfg(test)]
mod tests;
