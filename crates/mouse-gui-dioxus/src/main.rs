mod reference_graph;
mod styles;

use dioxus::desktop::{Config, LogicalSize, WindowBuilder};
use dioxus::prelude::*;
use mouse_core::{
    bibtex::{generate_bibtex, generate_formatted_citation},
    db::Database,
    metadata_engine::MetadataEngine,
    model::{Author, CitationStyle, Document, DocumentType},
    scanner::LibraryScanner,
};
use std::collections::{BTreeMap, HashSet};
use std::sync::Arc;
use std::time::Instant;

fn main() {
    tracing_subscriber::fmt::init();

    let cfg = Config::default().with_window(
        WindowBuilder::new()
            .with_title("Mouse")
            .with_maximized(true)
            .with_inner_size(LogicalSize::new(1440.0, 920.0)),
    );

    dioxus::LaunchBuilder::desktop().with_cfg(cfg).launch(App);
}

#[derive(Debug, Clone, PartialEq)]
struct ContextMenuState {
    x: f64,
    y: f64,
    doc_id: String,
}

const DEFAULT_TITLE_WIDTH: f64 = 380.0;
const DEFAULT_AUTHORS_WIDTH: f64 = 240.0;
const DEFAULT_YEAR_WIDTH: f64 = 75.0;
const DEFAULT_VENUE_WIDTH: f64 = 220.0;
const DEFAULT_SIDEBAR_WIDTH: f64 = 250.0;
const DEFAULT_INSPECTOR_WIDTH: f64 = 390.0;

// Virtual Windowing Parameters
const TABLE_ROW_HEIGHT: f64 = 37.0;
const TABLE_WINDOW_SIZE: usize = 35;
const TABLE_OVERSCAN: usize = 12;

const CARD_ROW_HEIGHT: f64 = 84.0;
const CARD_WINDOW_SIZE: usize = 20;
const CARD_OVERSCAN: usize = 8;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum ResizableColumn {
    Title,
    Authors,
    Year,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum SortColumn {
    Title,
    Authors,
    Year,
    Venue,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum SortDirection {
    Ascending,
    Descending,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
struct SortState {
    column: SortColumn,
    direction: SortDirection,
}

fn toggle_column_sort(mut sort_state: Signal<Option<SortState>>, col: SortColumn) {
    let cur = *sort_state.read();
    match cur {
        Some(s) if s.column == col => match s.direction {
            SortDirection::Ascending => sort_state.set(Some(SortState {
                column: col,
                direction: SortDirection::Descending,
            })),
            SortDirection::Descending => sort_state.set(None),
        },
        _ => sort_state.set(Some(SortState {
            column: col,
            direction: SortDirection::Ascending,
        })),
    }
}

fn format_author_bubble(author: &Author) -> String {
    if author.last_name.is_empty() {
        return author.first_name.clone();
    }
    if author.first_name.is_empty() {
        return author.last_name.clone();
    }
    let initials: Vec<String> = author
        .first_name
        .split_whitespace()
        .filter_map(|w| {
            let ch = w.chars().next()?;
            if ch.is_alphabetic() {
                Some(format!("{ch}."))
            } else {
                None
            }
        })
        .collect();

    if initials.is_empty() {
        author.last_name.clone()
    } else {
        format!("{}, {}", author.last_name, initials.join(" "))
    }
}

pub fn author_matches_selection(author: &Author, target: &str) -> bool {
    let target = target.trim();
    if target.is_empty() {
        return false;
    }

    let parsed_target = Author::parse(target);

    // 1. Direct string equality (case-insensitive) against to_bibtex_author() or full_name()
    let bib = author.to_bibtex_author();
    if bib.eq_ignore_ascii_case(target) || author.full_name().eq_ignore_ascii_case(target) {
        return true;
    }

    // 2. Normalized last name comparison
    let a_last = author.last_name.trim().to_lowercase();
    let t_last = parsed_target.last_name.trim().to_lowercase();

    if !a_last.is_empty() && !t_last.is_empty() {
        if a_last != t_last {
            return false;
        }

        // Surnames match! Now verify first name
        let a_first = author.first_name.trim().to_lowercase();
        let t_first = parsed_target.first_name.trim().to_lowercase();

        if a_first.is_empty() || t_first.is_empty() {
            // One of them has no first name specified
            return true;
        }

        if a_first == t_first {
            return true;
        }

        // Check initials: e.g. "C." or "Carlos" vs "C." or "Carlos"
        let a_init = a_first.chars().find(|c| c.is_alphabetic());
        let t_init = t_first.chars().find(|c| c.is_alphabetic());

        if a_init != t_init {
            // Different initial letter means definitely different person (e.g. "John" vs "Alice")
            return false;
        }

        // Same initial. If one is an initial or abbreviation (e.g. "C." or "C" or len <= 2), they match
        let a_is_abbrev = a_first.len() <= 2 || a_first.ends_with('.');
        let t_is_abbrev = t_first.len() <= 2 || t_first.ends_with('.');

        if a_is_abbrev || t_is_abbrev {
            return true;
        }

        // Both are multi-character first names: compare primary tokens
        let a_token = a_first.split_whitespace().next().unwrap_or(&a_first);
        let t_token = t_first.split_whitespace().next().unwrap_or(&t_first);
        return a_token == t_token;
    }

    // Fallback if last name was empty in either
    author
        .full_name()
        .to_lowercase()
        .contains(&target.to_lowercase())
}

// In-Memory Search Index and Advanced Query Parser
#[derive(Debug, Clone, PartialEq)]
enum SearchPredicate {
    Author(String),
    YearExact(i32),
    YearSubstr(String),
    YearGreater(i32),
    YearLess(i32),
    YearRange(i32, i32),
    Venue(String),
    Title(String),
    Doi(String),
    Arxiv(String),
    Tag(String),
    General(String),
    Negated(Box<SearchPredicate>),
}

#[derive(Debug, Clone, Default)]
struct ParsedSearchQuery {
    predicates: Vec<SearchPredicate>,
}

impl ParsedSearchQuery {
    pub fn parse(input: &str) -> Self {
        let input = input.trim();
        if input.is_empty() {
            return Self::default();
        }

        let mut predicates = Vec::new();
        for raw_clause in input.split('&') {
            let clause = raw_clause.trim();
            if clause.is_empty() {
                continue;
            }
            let tokens = tokenize_search_clause(clause);
            for tok in tokens {
                if let Some(pred) = parse_token_predicate(&tok) {
                    predicates.push(pred);
                }
            }
        }
        Self { predicates }
    }

    pub fn is_empty(&self) -> bool {
        self.predicates.is_empty()
    }
}

fn tokenize_search_clause(s: &str) -> Vec<String> {
    let mut tokens = Vec::new();
    let mut current = String::new();
    let mut in_quotes = false;

    let chars: Vec<char> = s.chars().collect();
    let mut i = 0;
    while i < chars.len() {
        let c = chars[i];
        if c == '"' {
            in_quotes = !in_quotes;
            i += 1;
        } else if c.is_whitespace() && !in_quotes {
            if !current.is_empty() {
                tokens.push(current.clone());
                current.clear();
            }
            i += 1;
        } else {
            current.push(c);
            i += 1;
        }
    }
    if !current.is_empty() {
        tokens.push(current);
    }

    let mut merged = Vec::new();
    let mut j = 0;
    while j < tokens.len() {
        let tok = &tokens[j];
        let lower = tok.to_lowercase();
        let is_prefix = [
            "author:", "a:", "year:", "y:", "yr:", "venue:", "v:", "journal:", "j:", "title:",
            "t:", "doi:", "arxiv:", "tag:",
        ]
        .iter()
        .any(|&p| lower == p);

        if is_prefix && j + 1 < tokens.len() {
            merged.push(format!("{}{}", tok, tokens[j + 1]));
            j += 2;
        } else {
            merged.push(tok.clone());
            j += 1;
        }
    }

    merged
}

fn parse_token_predicate(tok: &str) -> Option<SearchPredicate> {
    let tok = tok.trim();
    if tok.is_empty() {
        return None;
    }

    let (is_negated, core) = if tok.starts_with('!') {
        (true, &tok[1..])
    } else if tok.starts_with('-') && tok.len() > 1 && !tok[1..].chars().all(|c| c.is_ascii_digit())
    {
        (true, &tok[1..])
    } else {
        (false, tok)
    };

    let pred = if let Some(val) = strip_ci(core, "author:").or_else(|| strip_ci(core, "a:")) {
        SearchPredicate::Author(clean_query_val(val))
    } else if let Some(val) = strip_ci(core, "year:")
        .or_else(|| strip_ci(core, "y:"))
        .or_else(|| strip_ci(core, "yr:"))
    {
        let clean = clean_query_val(val);
        if let Some(gt) = clean.strip_prefix('>') {
            if let Ok(y) = gt.trim().parse::<i32>() {
                SearchPredicate::YearGreater(y)
            } else {
                SearchPredicate::YearSubstr(clean)
            }
        } else if let Some(lt) = clean.strip_prefix('<') {
            if let Ok(y) = lt.trim().parse::<i32>() {
                SearchPredicate::YearLess(y)
            } else {
                SearchPredicate::YearSubstr(clean)
            }
        } else if let Some((s_str, e_str)) = clean.split_once('-') {
            if let (Ok(s), Ok(e)) = (s_str.trim().parse::<i32>(), e_str.trim().parse::<i32>()) {
                SearchPredicate::YearRange(s, e)
            } else {
                SearchPredicate::YearSubstr(clean)
            }
        } else if let Ok(y) = clean.parse::<i32>() {
            SearchPredicate::YearExact(y)
        } else {
            SearchPredicate::YearSubstr(clean)
        }
    } else if let Some(val) = strip_ci(core, "venue:")
        .or_else(|| strip_ci(core, "v:"))
        .or_else(|| strip_ci(core, "journal:"))
        .or_else(|| strip_ci(core, "j:"))
    {
        SearchPredicate::Venue(clean_query_val(val))
    } else if let Some(val) = strip_ci(core, "title:").or_else(|| strip_ci(core, "t:")) {
        SearchPredicate::Title(clean_query_val(val))
    } else if let Some(val) = strip_ci(core, "doi:") {
        SearchPredicate::Doi(clean_query_val(val))
    } else if let Some(val) = strip_ci(core, "arxiv:") {
        SearchPredicate::Arxiv(clean_query_val(val))
    } else if let Some(val) = strip_ci(core, "tag:") {
        SearchPredicate::Tag(clean_query_val(val))
    } else {
        SearchPredicate::General(clean_query_val(core))
    };

    if is_negated {
        Some(SearchPredicate::Negated(Box::new(pred)))
    } else {
        Some(pred)
    }
}

fn strip_ci<'a>(s: &'a str, prefix: &str) -> Option<&'a str> {
    if s.len() >= prefix.len() && s[..prefix.len()].eq_ignore_ascii_case(prefix) {
        Some(&s[prefix.len()..])
    } else {
        None
    }
}

fn strip_accents(s: &str) -> String {
    s.chars()
        .map(|c| match c {
            'á' | 'à' | 'â' | 'ã' | 'ä' | 'å' | 'ā' | 'ă' | 'ą' => 'a',
            'é' | 'è' | 'ê' | 'ë' | 'ē' | 'ė' | 'ę' => 'e',
            'í' | 'ì' | 'î' | 'ï' | 'ī' | 'į' => 'i',
            'ó' | 'ò' | 'ô' | 'õ' | 'ö' | 'ō' | 'ő' | 'ø' => 'o',
            'ú' | 'ù' | 'û' | 'ü' | 'ū' | 'ů' | 'ű' | 'ų' => 'u',
            'ç' | 'ć' | 'č' => 'c',
            'ñ' | 'ń' | 'ň' => 'n',
            'ý' | 'ÿ' => 'y',
            'ß' => 's',
            'Á' | 'À' | 'Â' | 'Ã' | 'Ä' | 'Å' => 'a',
            'É' | 'È' | 'Ê' | 'Ë' => 'e',
            'Í' | 'Ì' | 'Î' | 'Ï' => 'i',
            'Ó' | 'Ò' | 'Ô' | 'Õ' | 'Ö' => 'o',
            'Ú' | 'Ù' | 'Û' | 'Ü' => 'u',
            'Ç' | 'Ć' | 'Č' => 'c',
            'Ñ' | 'Ń' => 'n',
            other => other.to_ascii_lowercase(),
        })
        .collect()
}

fn clean_query_val(s: &str) -> String {
    strip_accents(s.trim_matches('"').trim())
}

#[derive(Clone, PartialEq)]
struct SearchIndexItem {
    authors: String,
    year: Option<i32>,
    venue: String,
    title: String,
    doi: String,
    arxiv_id: String,
    tags: String,
    all_text: String,
}

impl SearchIndexItem {
    pub fn from_document(doc: &Document) -> Self {
        let raw_title = doc.title.to_lowercase();
        let plain_title = doc.plain_title().to_lowercase();
        let title = if raw_title == plain_title {
            raw_title
        } else {
            format!("{raw_title} {plain_title}")
        };
        let authors = doc
            .authors
            .iter()
            .flat_map(|a| {
                vec![
                    a.full_name().to_lowercase(),
                    a.to_bibtex_author().to_lowercase(),
                    format_author_bubble(a).to_lowercase(),
                    a.last_name.to_lowercase(),
                ]
            })
            .collect::<Vec<_>>()
            .join(" ");
        let venue = doc
            .venue_display()
            .unwrap_or_else(|| doc.venue.clone().unwrap_or_default())
            .to_lowercase();
        let doi = doc.doi.as_deref().unwrap_or_default().to_lowercase();
        let arxiv_id = doc.arxiv_id.as_deref().unwrap_or_default().to_lowercase();
        let tags = doc.tags.join(" ").to_lowercase();
        let abstract_snippet = doc
            .abstract_text
            .as_deref()
            .unwrap_or_default()
            .to_lowercase();
        let filename = doc.file_name.to_lowercase();

        let title_clean = strip_accents(&title);
        let authors_clean = strip_accents(&authors);
        let venue_clean = strip_accents(&venue);
        let filename_clean = strip_accents(&filename);
        let abstract_clean = strip_accents(&abstract_snippet);

        let all_text = format!(
            "{title} {title_clean} {authors} {authors_clean} {venue} {venue_clean} {doi} {arxiv_id} {tags} {filename} {filename_clean} {abstract_snippet} {abstract_clean}"
        );

        Self {
            title: format!("{title} {title_clean}"),
            authors: format!("{authors} {authors_clean}"),
            year: doc.year,
            venue: format!("{venue} {venue_clean}"),
            doi,
            arxiv_id,
            tags,
            all_text,
        }
    }

    pub fn matches(&self, query: &ParsedSearchQuery) -> bool {
        query.predicates.iter().all(|p| self.matches_predicate(p))
    }

    fn matches_predicate(&self, pred: &SearchPredicate) -> bool {
        match pred {
            SearchPredicate::Author(auth) => self.authors.contains(auth),
            SearchPredicate::YearExact(yr) => self.year == Some(*yr),
            SearchPredicate::YearSubstr(s) => {
                if let Some(y) = self.year {
                    y.to_string().contains(s)
                } else {
                    false
                }
            }
            SearchPredicate::YearGreater(yr) => self.year.map(|y| y > *yr).unwrap_or(false),
            SearchPredicate::YearLess(yr) => self.year.map(|y| y < *yr).unwrap_or(false),
            SearchPredicate::YearRange(s, e) => {
                self.year.map(|y| y >= *s && y <= *e).unwrap_or(false)
            }
            SearchPredicate::Venue(ven) => self.venue.contains(ven),
            SearchPredicate::Title(title) => self.title.contains(title),
            SearchPredicate::Doi(doi) => self.doi.contains(doi),
            SearchPredicate::Arxiv(aid) => self.arxiv_id.contains(aid),
            SearchPredicate::Tag(tag) => self.tags.contains(tag),
            SearchPredicate::General(txt) => self.all_text.contains(txt),
            SearchPredicate::Negated(inner) => !self.matches_predicate(inner),
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq)]
enum ActiveResize {
    Sidebar {
        start_x: f64,
        start_width: f64,
    },
    Inspector {
        start_x: f64,
        start_width: f64,
    },
    Column {
        col: ResizableColumn,
        start_x: f64,
        start_width: f64,
    },
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum ViewMode {
    Table,
    Stacked,
    ReferenceLandscape,
    SemanticLandscape,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Theme {
    Light,
    Dark,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum LibraryFilter {
    All,
    Enriched,
    Unprocessed,
    Starred,
    Duplicates,
}

fn copy_to_clipboard(text: &str) -> bool {
    if let Ok(mut cb) = arboard::Clipboard::new() {
        cb.set_text(text).is_ok()
    } else {
        false
    }
}

/// Helper: Deep-parse and enrich document metadata in background thread, write to SQLite DB, then reload UI from DB
fn enrich_document_and_sync(
    db: Database,
    engine: Arc<MetadataEngine>,
    path: std::path::PathBuf,
    mut documents: Signal<Vec<Document>>,
    mut selected_id: Signal<Option<String>>,
    mut notification: Signal<Option<String>>,
    mut status_msg: Signal<String>,
) {
    let file_name = path
        .file_name()
        .map(|f| f.to_string_lossy().to_string())
        .unwrap_or_else(|| "document".to_string());
    status_msg.set(format!("Enriching metadata for \"{file_name}\"..."));
    notification.set(Some(format!("⏳ Parsing & enriching \"{file_name}\"...")));

    spawn(async move {
        let (tx, rx) = futures_channel::oneshot::channel();
        let path_clone = path.clone();
        let engine_clone = engine.clone();

        std::thread::spawn(move || {
            let res = engine_clone.process_document(&path_clone);
            let _ = tx.send(res);
        });

        match rx.await {
            Ok(Ok(enriched)) => {
                let title = enriched.title.clone();
                let enriched_id = enriched.id.clone();
                let _ = db.upsert_document(&enriched);
                let docs = db.get_all_documents().unwrap_or_default();
                documents.set(docs);
                selected_id.set(Some(enriched_id));
                notification.set(Some(format!("✓ Enriched metadata for \"{title}\"!")));
                status_msg.set(format!("Updated and saved \"{title}\" in database"));
            }
            Ok(Err(e)) => {
                notification.set(Some(format!("Enrichment error: {e}")));
                status_msg.set(format!("Enrichment error: {e}"));
            }
            Err(_) => {
                notification.set(Some("Enrichment task interrupted".into()));
                status_msg.set("Enrichment task interrupted".into());
            }
        }
    });
}

/// Helper: Find first unprocessed paper in SQLite DB, enrich it, and sync DB
fn enrich_next_unprocessed_document(
    db: Database,
    engine: Arc<MetadataEngine>,
    documents: Signal<Vec<Document>>,
    selected_id: Signal<Option<String>>,
    mut notification: Signal<Option<String>>,
    status_msg: Signal<String>,
) {
    let all = db.get_all_documents().unwrap_or_default();
    if let Some(target) = all.iter().find(|d| d.is_unprocessed()) {
        enrich_document_and_sync(
            db,
            engine,
            target.file_path.clone(),
            documents,
            selected_id,
            notification,
            status_msg,
        );
    } else {
        notification.set(Some(
            "All papers in the database are fully enriched!".into(),
        ));
    }
}

/// Helper: Run Stage 1 extraction (embedded info, headers, DOI/arXiv, and pdftotext) in a background thread
fn extract_local_action(
    db: Database,
    engine: Arc<MetadataEngine>,
    doc: Document,
    mut documents: Signal<Vec<Document>>,
    mut selected_id: Signal<Option<String>>,
    mut notification: Signal<Option<String>>,
    mut status_msg: Signal<String>,
) {
    let title = doc.title.clone();
    status_msg.set(format!(
        "Stage 1: Extracting local info & pdftotext for \"{title}\"..."
    ));
    notification.set(Some(format!(
        "⏳ Extracting local PDF metadata & fulltext for \"{title}\"..."
    )));

    spawn(async move {
        let (tx, rx) = futures_channel::oneshot::channel();
        let engine_clone = engine.clone();

        std::thread::spawn(move || {
            let res = engine_clone.extract_local_info_and_fulltext(&doc);
            let _ = tx.send(res);
        });

        match rx.await {
            Ok(Ok(updated)) => {
                let updated_title = updated.title.clone();
                let updated_id = updated.id.clone();
                let docs = db.get_all_documents().unwrap_or_default();
                documents.set(docs);
                selected_id.set(Some(updated_id));
                notification.set(Some(format!("✓ Stage 1 complete for \"{updated_title}\"!")));
                status_msg.set(format!(
                    "Extracted local metadata & pdftotext for \"{updated_title}\""
                ));
            }
            Ok(Err(e)) => {
                notification.set(Some(format!("Stage 1 extraction error: {e}")));
                status_msg.set(format!("Stage 1 extraction error: {e}"));
            }
            Err(_) => {
                notification.set(Some("Stage 1 task interrupted".into()));
                status_msg.set("Stage 1 task interrupted".into());
            }
        }
    });
}

/// Helper: Resolve & populate metadata from DOI or arXiv APIs in a background thread
fn populate_from_identifiers_action(
    db: Database,
    engine: Arc<MetadataEngine>,
    doc: Document,
    mut documents: Signal<Vec<Document>>,
    mut selected_id: Signal<Option<String>>,
    mut notification: Signal<Option<String>>,
    mut status_msg: Signal<String>,
) {
    let title = doc.title.clone();
    status_msg.set(format!(
        "Resolving metadata for \"{title}\" via DOI/arXiv..."
    ));
    notification.set(Some(format!(
        "⏳ Fetching official records for \"{title}\"..."
    )));

    spawn(async move {
        let (tx, rx) = futures_channel::oneshot::channel();
        let engine_clone = engine.clone();

        std::thread::spawn(move || {
            let res = engine_clone.populate_from_identifiers(&doc);
            let _ = tx.send(res);
        });

        match rx.await {
            Ok(Ok(enriched)) => {
                let enriched_title = enriched.title.clone();
                let enriched_id = enriched.id.clone();
                let docs = db.get_all_documents().unwrap_or_default();
                documents.set(docs);
                selected_id.set(Some(enriched_id));
                notification.set(Some(format!(
                    "✓ Populated metadata for \"{enriched_title}\"!"
                )));
                status_msg.set(format!(
                    "Updated and saved \"{enriched_title}\" in database"
                ));
            }
            Ok(Err(e)) => {
                notification.set(Some(format!("Resolution error: {e}")));
                status_msg.set(format!("Resolution error: {e}"));
            }
            Err(_) => {
                notification.set(Some("Task interrupted".into()));
                status_msg.set("Task interrupted".into());
            }
        }
    });
}

/// Helper: Extract metadata & references using Gemini LLM in a background thread
fn extract_with_llm_action(
    db: Database,
    engine: Arc<MetadataEngine>,
    doc: Document,
    mut documents: Signal<Vec<Document>>,
    mut selected_id: Signal<Option<String>>,
    mut notification: Signal<Option<String>>,
    mut status_msg: Signal<String>,
) {
    let title = doc.title.clone();
    status_msg.set(format!(
        "Extracting metadata for \"{title}\" via Gemini LLM..."
    ));
    notification.set(Some(format!("🤖 Invoking Gemini Flash on \"{title}\"...")));

    spawn(async move {
        let (tx, rx) = futures_channel::oneshot::channel();
        let engine_clone = engine.clone();

        std::thread::spawn(move || {
            let res = engine_clone.extract_with_llm(&doc);
            let _ = tx.send(res);
        });

        match rx.await {
            Ok(Ok(enriched)) => {
                let enriched_title = enriched.title.clone();
                let enriched_id = enriched.id.clone();
                let docs = db.get_all_documents().unwrap_or_default();
                documents.set(docs);
                selected_id.set(Some(enriched_id));
                notification.set(Some(format!(
                    "✓ Extracted metadata via Gemini for \"{enriched_title}\"!"
                )));
                status_msg.set(format!("Saved Gemini metadata for \"{enriched_title}\""));
            }
            Ok(Err(e)) => {
                notification.set(Some(format!("Gemini extraction error: {e}")));
                status_msg.set(format!("Gemini extraction error: {e}"));
            }
            Err(_) => {
                notification.set(Some("Task interrupted".into()));
                status_msg.set("Task interrupted".into());
            }
        }
    });
}

/// Helper: Extract references using Smart Locator & Gemini in a background thread
fn enrich_references_action(
    db: Database,
    engine: Arc<MetadataEngine>,
    doc: Document,
    mut documents: Signal<Vec<Document>>,
    mut selected_id: Signal<Option<String>>,
    mut notification: Signal<Option<String>>,
    mut status_msg: Signal<String>,
) {
    let title = doc.title.clone();
    status_msg.set(format!(
        "Extracting references for \"{title}\" via Smart Locator & Gemini..."
    ));
    notification.set(Some(format!("📚 Extracting references for \"{title}\"...")));

    spawn(async move {
        let (tx, rx) = futures_channel::oneshot::channel();
        let engine_clone = engine.clone();

        std::thread::spawn(move || {
            let res = engine_clone.enrich_document_references(&doc);
            let _ = tx.send(res);
        });

        match rx.await {
            Ok(Ok(enriched)) => {
                let count = enriched.references.len();
                let enriched_title = enriched.title.clone();
                let enriched_id = enriched.id.clone();
                let docs = db.get_all_documents().unwrap_or_default();
                documents.set(docs);
                selected_id.set(Some(enriched_id));
                notification.set(Some(format!(
                    "✓ Extracted {count} references for \"{enriched_title}\"!"
                )));
                status_msg.set(format!("Saved {count} references for \"{enriched_title}\""));
            }
            Ok(Err(e)) => {
                notification.set(Some(format!("Reference extraction error: {e}")));
                status_msg.set(format!("Reference extraction error: {e}"));
            }
            Err(_) => {
                notification.set(Some("Task interrupted".into()));
                status_msg.set("Task interrupted".into());
            }
        }
    });
}

/// Helper: Generate 768-d Gemini (`gemini-embedding-2`) embeddings and store non-averaged chunks in SQLite
fn generate_embeddings_action(
    db: Database,
    engine: Arc<MetadataEngine>,
    doc: Document,
    mut documents: Signal<Vec<Document>>,
    mut selected_id: Signal<Option<String>>,
    mut notification: Signal<Option<String>>,
    mut status_msg: Signal<String>,
) {
    let title = doc.title.clone();
    status_msg.set(format!(
        "Generating 768-d Gemini embeddings for \"{title}\"..."
    ));
    notification.set(Some(
        "🧠 Generating Gemini embeddings & storing chunks in SQLite...".to_string(),
    ));

    spawn(async move {
        let (tx, rx) = futures_channel::oneshot::channel();
        let engine_clone = engine.clone();

        std::thread::spawn(move || {
            let res = engine_clone.generate_and_store_embedding(&doc);
            let _ = tx.send(res);
        });

        match rx.await {
            Ok(Ok(enriched)) => {
                let enriched_title = enriched.title.clone();
                let enriched_id = enriched.id.clone();
                let chunk_info = enriched
                    .tags
                    .iter()
                    .find(|t| t.starts_with("vectorized:") && t.ends_with("chunks"))
                    .map(|t| t.trim_start_matches("vectorized:").to_string())
                    .unwrap_or_else(|| "multi-chunk".to_string());
                let docs = db.get_all_documents().unwrap_or_default();
                documents.set(docs);
                selected_id.set(Some(enriched_id));
                notification.set(Some(format!(
                    "✓ Embeddings stored in SQLite ({chunk_info}, 768-d Gemini) for \"{enriched_title}\"!"
                )));
                status_msg.set(format!(
                    "Generated 768-d Gemini SQLite embeddings ({chunk_info}) for \"{enriched_title}\""
                ));
            }
            Ok(Err(e)) => {
                notification.set(Some(format!("Embedding error: {e}")));
                status_msg.set(format!("Embedding error: {e}"));
            }
            Err(_) => {
                notification.set(Some("Task interrupted".into()));
                status_msg.set("Task interrupted".into());
            }
        }
    });
}

/// Helper: Fetch arXiv LaTeX source (.tex) in background thread
fn fetch_arxiv_tex_action(
    db: Database,
    engine: Arc<MetadataEngine>,
    doc: Document,
    mut documents: Signal<Vec<Document>>,
    mut selected_id: Signal<Option<String>>,
    mut notification: Signal<Option<String>>,
    mut status_msg: Signal<String>,
) {
    let title = doc.title.clone();
    status_msg.set(format!("Fetching arXiv LaTeX source for \"{title}\"..."));
    notification.set(Some(format!(
        "📥 Downloading .tex from arXiv for \"{title}\"..."
    )));

    spawn(async move {
        let (tx, rx) = futures_channel::oneshot::channel();
        let engine_clone = engine.clone();

        std::thread::spawn(move || {
            let res = engine_clone.fetch_arxiv_source_tex(&doc);
            let _ = tx.send(res);
        });

        match rx.await {
            Ok(Ok(updated)) => {
                let updated_title = updated.title.clone();
                let updated_id = updated.id.clone();
                documents.set(db.get_all_documents().unwrap_or_default());
                selected_id.set(Some(updated_id));
                notification.set(Some(format!(
                    "✓ Fetched arXiv .tex for \"{updated_title}\"!"
                )));
                status_msg.set(format!("LaTeX source (.tex) saved for \"{updated_title}\""));
            }
            Ok(Err(e)) => {
                notification.set(Some(format!("arXiv .tex fetch error: {e}")));
                status_msg.set(format!("arXiv .tex fetch error: {e}"));
            }
            Err(_) => {
                notification.set(Some("arXiv .tex task interrupted".into()));
                status_msg.set("arXiv .tex task interrupted".into());
            }
        }
    });
}

/// Helper: Extract pdftotext plain text in background thread
fn extract_pdftotext_action(
    db: Database,
    engine: Arc<MetadataEngine>,
    doc: Document,
    mut documents: Signal<Vec<Document>>,
    mut selected_id: Signal<Option<String>>,
    mut notification: Signal<Option<String>>,
    mut status_msg: Signal<String>,
) {
    let title = doc.title.clone();
    status_msg.set(format!("Extracting pdftotext for \"{title}\"..."));
    notification.set(Some(format!("📄 Running pdftotext on \"{title}\"...")));

    spawn(async move {
        let (tx, rx) = futures_channel::oneshot::channel();
        let engine_clone = engine.clone();

        std::thread::spawn(move || {
            let res = engine_clone.extract_pdftotext_only(&doc);
            let _ = tx.send(res);
        });

        match rx.await {
            Ok(Ok(updated)) => {
                let updated_title = updated.title.clone();
                let updated_id = updated.id.clone();
                documents.set(db.get_all_documents().unwrap_or_default());
                selected_id.set(Some(updated_id));
                notification.set(Some(format!(
                    "✓ Extracted pdftotext for \"{updated_title}\"!"
                )));
                status_msg.set(format!("pdftotext extracted for \"{updated_title}\""));
            }
            Ok(Err(e)) => {
                notification.set(Some(format!("pdftotext extraction error: {e}")));
                status_msg.set(format!("pdftotext extraction error: {e}"));
            }
            Err(_) => {
                notification.set(Some("pdftotext task interrupted".into()));
                status_msg.set("pdftotext task interrupted".into());
            }
        }
    });
}

/// Helper: Run Batch Metadata Extraction on all documents missing metadata
fn run_batch_extract_local_action(
    db: Database,
    engine: Arc<MetadataEngine>,
    mut documents: Signal<Vec<Document>>,
    mut is_batch_running: Signal<bool>,
    mut notification: Signal<Option<String>>,
    mut status_msg: Signal<String>,
) {
    let all = db.get_all_documents().unwrap_or_default();
    let targets: Vec<Document> = all.into_iter().filter(|d| !d.has_metadata()).collect();
    let total = targets.len();
    if total == 0 {
        notification.set(Some(
            "All documents already have metadata extracted!".into(),
        ));
        return;
    }

    is_batch_running.set(true);
    status_msg.set(format!(
        "Batch: Starting metadata extraction for {total} documents..."
    ));
    notification.set(Some(format!("⏳ Extracting metadata for {total} files...")));

    spawn(async move {
        let (tx, rx) = futures_channel::oneshot::channel();
        let engine_clone = engine.clone();

        std::thread::spawn(move || {
            let mut count = 0;
            for doc in targets {
                if engine_clone.extract_local_info_and_fulltext(&doc).is_ok() {
                    count += 1;
                }
            }
            let _ = tx.send(count);
        });

        match rx.await {
            Ok(count) => {
                documents.set(db.get_all_documents().unwrap_or_default());
                is_batch_running.set(false);
                notification.set(Some(format!(
                    "✓ Batch complete: extracted metadata for {count}/{total} documents!"
                )));
                status_msg.set(format!(
                    "Metadata extraction completed ({count}/{total} files)"
                ));
            }
            Err(_) => {
                is_batch_running.set(false);
                notification.set(Some("Batch metadata extraction interrupted".into()));
            }
        }
    });
}

/// Helper: Run Batch Metadata Enrichment on all documents missing online enrichment that have DOI or arXiv ID
fn run_batch_enrich_metadata_action(
    db: Database,
    engine: Arc<MetadataEngine>,
    mut documents: Signal<Vec<Document>>,
    mut is_batch_running: Signal<bool>,
    mut notification: Signal<Option<String>>,
    mut status_msg: Signal<String>,
) {
    let all = db.get_all_documents().unwrap_or_default();
    let targets: Vec<Document> = all
        .into_iter()
        .filter(|d| {
            let has_id = d.arxiv_id.is_some() || d.doi.is_some();
            let missing_id = (d.doi.is_none() || d.doi.as_deref() == Some(""))
                && (d.arxiv_id.is_none() || d.arxiv_id.as_deref() == Some(""))
                && !d.title.is_empty()
                && d.title != "Untitled";
            let missing_refs = has_id && d.references.is_empty();
            (!d.is_enriched() && has_id) || missing_id || missing_refs
        })
        .collect();
    let total = targets.len();
    if total == 0 {
        notification.set(Some(
            "All eligible documents already have metadata enriched!".into(),
        ));
        return;
    }

    is_batch_running.set(true);
    status_msg.set(format!(
        "Batch: Querying DOI / arXiv for {total} documents..."
    ));
    notification.set(Some(format!(
        "⏳ Querying DOI / arXiv for {total} files..."
    )));

    spawn(async move {
        let (tx, rx) = futures_channel::oneshot::channel();
        let engine_clone = engine.clone();
        let db_clone = db.clone();

        std::thread::spawn(move || {
            let mut count = 0;
            for doc in targets {
                if engine_clone.populate_from_identifiers(&doc).is_ok() {
                    count += 1;
                }
            }
            let _ = db_clone.resolve_reference_edges();
            let _ = tx.send(count);
        });

        match rx.await {
            Ok(count) => {
                documents.set(db.get_all_documents().unwrap_or_default());
                is_batch_running.set(false);
                notification.set(Some(format!(
                    "✓ Batch complete: enriched {count}/{total} documents via DOI / arXiv!"
                )));
                status_msg.set(format!(
                    "DOI / arXiv enrichment completed ({count}/{total} files)"
                ));
            }
            Err(_) => {
                is_batch_running.set(false);
                notification.set(Some("Batch DOI / arXiv enrichment interrupted".into()));
            }
        }
    });
}

/// Helper: Run Batch Fulltext extraction (pdftotext or arXiv .tex) on all documents missing fulltext
fn run_batch_fulltext_action(
    db: Database,
    engine: Arc<MetadataEngine>,
    mut documents: Signal<Vec<Document>>,
    mut is_batch_running: Signal<bool>,
    mut notification: Signal<Option<String>>,
    mut status_msg: Signal<String>,
) {
    let all = db.get_all_documents().unwrap_or_default();
    let targets: Vec<Document> = all
        .into_iter()
        .filter(|d| !d.has_fulltext() && !d.is_tagged_corrupted() && !d.has_no_local_text_layer())
        .collect();
    let total = targets.len();
    if total == 0 {
        notification.set(Some(
            "All documents already have fulltext extracted!".into(),
        ));
        return;
    }

    is_batch_running.set(true);
    status_msg.set(format!(
        "Batch: Extracting fulltext for {total} documents..."
    ));
    notification.set(Some(format!("⏳ Extracting fulltext for {total} files...")));

    spawn(async move {
        let (tx, rx) = futures_channel::oneshot::channel();
        let engine_clone = engine.clone();

        std::thread::spawn(move || {
            let mut count = 0;
            for doc in targets {
                if doc.is_arxiv() {
                    if engine_clone.fetch_arxiv_source_tex(&doc).is_ok() {
                        count += 1;
                        continue;
                    }
                }
                if engine_clone.extract_pdftotext_only(&doc).is_ok() {
                    count += 1;
                }
            }
            let _ = tx.send(count);
        });

        match rx.await {
            Ok(count) => {
                documents.set(db.get_all_documents().unwrap_or_default());
                is_batch_running.set(false);
                notification.set(Some(format!(
                    "✓ Batch complete: extracted fulltext for {count}/{total} documents!"
                )));
                status_msg.set(format!(
                    "Fulltext extraction completed ({count}/{total} files)"
                ));
            }
            Err(_) => {
                is_batch_running.set(false);
                notification.set(Some("Batch fulltext extraction task interrupted".into()));
            }
        }
    });
}

/// Helper: Run Batch Embeddings on all documents with fulltext missing embeddings
fn run_batch_embed_action(
    db: Database,
    engine: Arc<MetadataEngine>,
    mut documents: Signal<Vec<Document>>,
    mut is_batch_running: Signal<bool>,
    mut notification: Signal<Option<String>>,
    mut status_msg: Signal<String>,
) {
    let all = db.get_all_documents().unwrap_or_default();
    let targets: Vec<Document> = all
        .into_iter()
        .filter(|d| !d.has_embeddings() && d.has_fulltext())
        .collect();
    let total = targets.len();
    if total == 0 {
        notification.set(Some(
            "All eligible documents already have embeddings generated!".into(),
        ));
        return;
    }

    is_batch_running.set(true);
    status_msg.set(format!(
        "Batch: Generating vector embeddings for {total} documents..."
    ));
    notification.set(Some(format!(
        "⏳ Generating embeddings for {total} files..."
    )));

    spawn(async move {
        let (tx, rx) = futures_channel::oneshot::channel();
        let engine_clone = engine.clone();

        std::thread::spawn(move || {
            let mut count = 0;
            for doc in targets {
                if engine_clone.generate_and_store_embedding(&doc).is_ok() {
                    count += 1;
                }
            }
            let _ = tx.send(count);
        });

        match rx.await {
            Ok(count) => {
                documents.set(db.get_all_documents().unwrap_or_default());
                is_batch_running.set(false);
                notification.set(Some(format!(
                    "✓ Batch complete: generated embeddings for {count}/{total} documents!"
                )));
                status_msg.set(format!(
                    "Embeddings batch completed ({count}/{total} files)"
                ));
            }
            Err(_) => {
                is_batch_running.set(false);
                notification.set(Some("Batch embeddings task interrupted".into()));
            }
        }
    });
}

/// Helper: Run Batch All Steps sequentially across all documents
fn run_batch_all_action(
    db: Database,
    engine: Arc<MetadataEngine>,
    mut documents: Signal<Vec<Document>>,
    mut is_batch_running: Signal<bool>,
    mut notification: Signal<Option<String>>,
    mut status_msg: Signal<String>,
) {
    let all = db.get_all_documents().unwrap_or_default();
    is_batch_running.set(true);
    status_msg.set(format!(
        "Batch All: Processing pipeline across {} documents...",
        all.len()
    ));
    notification.set(Some(
        "⏳ Running full pipeline across all library documents...".into(),
    ));

    spawn(async move {
        let (tx, rx) = futures_channel::oneshot::channel();
        let engine_clone = engine.clone();

        std::thread::spawn(move || {
            let docs = all;
            let mut s1_count = 0;
            let mut s2_count = 0;
            let mut s3_count = 0;

            for doc in docs {
                let mut current = doc;
                // 1. Metadata & local extraction
                if !current.has_metadata() {
                    if let Ok(u) = engine_clone.extract_local_info_and_fulltext(&current) {
                        current = u;
                        s1_count += 1;
                    }
                }
                // 2. Online enrichment via DOI / arXiv
                let has_id = current.arxiv_id.is_some() || current.doi.is_some();
                let missing_id = (current.doi.is_none() || current.doi.as_deref() == Some(""))
                    && (current.arxiv_id.is_none() || current.arxiv_id.as_deref() == Some(""))
                    && !current.title.is_empty()
                    && current.title != "Untitled";
                let missing_refs = has_id && current.references.is_empty();
                if (!current.is_enriched() && has_id) || missing_id || missing_refs {
                    if let Ok(u) = engine_clone.populate_from_identifiers(&current) {
                        current = u;
                        s2_count += 1;
                    }
                }
                // 3. Fallback Fulltext extraction if still missing
                if !current.has_fulltext() {
                    if current.is_arxiv() {
                        if let Ok(u) = engine_clone.fetch_arxiv_source_tex(&current) {
                            current = u;
                        }
                    }
                    if !current.has_fulltext() {
                        if let Ok(u) = engine_clone.extract_pdftotext_only(&current) {
                            current = u;
                        }
                    }
                }
                // 4. Vector embeddings in SQLite (gemini-embedding-2, 768-d)
                if !current.has_embeddings() && current.has_fulltext() {
                    if engine_clone.generate_and_store_embedding(&current).is_ok() {
                        s3_count += 1;
                    }
                }
            }
            let _ = tx.send((s1_count, s2_count, s3_count));
        });

        match rx.await {
            Ok((s1, s2, s3)) => {
                documents.set(db.get_all_documents().unwrap_or_default());
                is_batch_running.set(false);
                notification.set(Some(format!(
                    "✓ Full batch complete: Metadata +{s1}, DOI/arXiv +{s2}, Embeddings +{s3}!"
                )));
                status_msg.set(format!(
                    "Full pipeline completed (Metadata: +{s1}, DOI/arXiv: +{s2}, Embeddings: +{s3})"
                ));
            }
            Err(_) => {
                is_batch_running.set(false);
                notification.set(Some("Batch task interrupted".into()));
            }
        }
    });
}

fn render_context_menu(
    menu: ContextMenuState,
    doc: Document,
    is_starred: bool,
    mut starred_ids: Signal<HashSet<String>>,
    documents: Signal<Vec<Document>>,
    selected_id: Signal<Option<String>>,
    mut context_menu: Signal<Option<ContextMenuState>>,
    mut notification: Signal<Option<String>>,
    status_msg: Signal<String>,
    mut confirm_delete_doc: Signal<Option<Document>>,
    db: Database,
    engine: Arc<MetadataEngine>,
) -> Element {
    let menu_x = if menu.x + 230.0 > 1400.0 {
        (menu.x - 220.0).max(10.0)
    } else {
        menu.x
    };
    let menu_y = if menu.y + 400.0 > 880.0 {
        (menu.y - 380.0).max(10.0)
    } else {
        menu.y
    };
    let doc_key = doc.citation_key();
    let doc_path_str = doc.file_path.to_string_lossy().to_string();
    let doc_id = doc.id.clone();
    let doc_open = doc.clone();
    let doc_loc = doc.clone();
    let doc_bib = doc.clone();
    let doc_apa = doc.clone();
    let doc_ieee = doc.clone();

    rsx! {
        div {
            class: "context-menu",
            style: "position: fixed; left: {menu_x}px; top: {menu_y}px; z-index: 1000;",
            onclick: move |e| e.stop_propagation(),
            div {
                class: "context-menu-item",
                onclick: move |_| {
                    context_menu.set(None);
                    if let Err(e) = doc_open.open_in_system_viewer() {
                        notification.set(Some(format!("Error opening PDF: {e}")));
                    } else {
                        notification.set(Some(format!("Opened {}", doc_open.file_name)));
                    }
                },
                "📖 Open PDF"
            }
            div {
                class: "context-menu-item",
                onclick: move |_| {
                    context_menu.set(None);
                    if let Err(e) = doc_loc.open_file_location() {
                        notification.set(Some(format!("Error opening file location: {e}")));
                    } else {
                        notification.set(Some(format!("Revealed folder for {}", doc_loc.file_name)));
                    }
                },
                "📂 Open File Location"
            }
            div {
                class: "context-menu-item",
                onclick: {
                    let doc_c = doc.clone();
                    let db = db.clone();
                    let engine = engine.clone();
                    move |_| {
                        context_menu.set(None);
                        populate_from_identifiers_action(db.clone(), engine.clone(), doc_c.clone(), documents, selected_id, notification, status_msg);
                    }
                },
                "🌐 Populate from DOI/arXiv"
            }
            div {
                class: "context-menu-item",
                onclick: {
                    let doc_c = doc.clone();
                    let db = db.clone();
                    let engine = engine.clone();
                    move |_| {
                        context_menu.set(None);
                        extract_with_llm_action(db.clone(), engine.clone(), doc_c.clone(), documents, selected_id, notification, status_msg);
                    }
                },
                "🤖 Extract with Gemini LLM"
            }
            div {
                class: "context-menu-item",
                onclick: {
                    let doc_c = doc.clone();
                    let db = db.clone();
                    let engine = engine.clone();
                    move |_| {
                        context_menu.set(None);
                        enrich_references_action(db.clone(), engine.clone(), doc_c.clone(), documents, selected_id, notification, status_msg);
                    }
                },
                "📚 Extract References (Gemini OCR)"
            }
            div {
                class: "context-menu-item",
                onclick: {
                    let doc_c = doc.clone();
                    let db = db.clone();
                    let engine = engine.clone();
                    move |_| {
                        context_menu.set(None);
                        generate_embeddings_action(db.clone(), engine.clone(), doc_c.clone(), documents, selected_id, notification, status_msg);
                    }
                },
                "🧠 Generate Embeddings (Gemini)"
            }
            div { class: "context-menu-divider" }
            div {
                class: "context-menu-item",
                onclick: move |_| {
                    context_menu.set(None);
                    let bib = generate_bibtex(&doc_bib);
                    copy_to_clipboard(&bib);
                    notification.set(Some("BibTeX copied to clipboard!".into()));
                },
                "📋 Copy BibTeX"
            }
            div {
                class: "context-menu-item",
                onclick: move |_| {
                    context_menu.set(None);
                    let apa = generate_formatted_citation(&doc_apa, CitationStyle::Apa);
                    copy_to_clipboard(&apa);
                    notification.set(Some("APA citation copied!".into()));
                },
                "📋 Copy APA"
            }
            div {
                class: "context-menu-item",
                onclick: move |_| {
                    context_menu.set(None);
                    let ieee = generate_formatted_citation(&doc_ieee, CitationStyle::Ieee);
                    copy_to_clipboard(&ieee);
                    notification.set(Some("IEEE citation copied!".into()));
                },
                "📋 Copy IEEE"
            }
            div {
                class: "context-menu-item",
                onclick: {
                    let k = doc_key.clone();
                    move |_| {
                        context_menu.set(None);
                        copy_to_clipboard(&k);
                        notification.set(Some("Citation key copied!".into()));
                    }
                },
                "📋 Copy Key ({doc_key})"
            }
            div {
                class: "context-menu-item",
                onclick: {
                    let p = doc_path_str.clone();
                    move |_| {
                        context_menu.set(None);
                        copy_to_clipboard(&p);
                        notification.set(Some("File path copied!".into()));
                    }
                },
                "📁 Copy File Path"
            }
            div { class: "context-menu-divider" }
            div {
                class: "context-menu-item",
                onclick: move |_| {
                    context_menu.set(None);
                    let mut stars = starred_ids.write();
                    if stars.contains(&doc_id) {
                        stars.remove(&doc_id);
                    } else {
                        stars.insert(doc_id.clone());
                    }
                },
                if is_starred { "☆ Unstar Document" } else { "⭐ Star Document" }
            }
            div { class: "context-menu-divider" }
            div {
                class: "context-menu-item danger",
                onclick: {
                    let doc_c = doc.clone();
                    move |_| {
                        context_menu.set(None);
                        confirm_delete_doc.set(Some(doc_c.clone()));
                    }
                },
                "🗑️ Remove Document"
            }
        }
    }
}

fn render_formatted_title(title: &str) -> Element {
    if !title.contains('<') {
        return rsx! { span { "{title}" } };
    }

    let tokens = mouse_core::parse_title_tokens(title);
    rsx! {
        span { class: "formatted-title",
            for (idx, token) in tokens.into_iter().enumerate() {
                {
                    match token {
                        mouse_core::TitleToken::Text(t) => rsx! { span { key: "{idx}", "{t}" } },
                        mouse_core::TitleToken::Italic(t) => rsx! { i { key: "{idx}", "{t}" } },
                        mouse_core::TitleToken::Bold(t) => rsx! { b { key: "{idx}", "{t}" } },
                        mouse_core::TitleToken::Superscript(t) => rsx! { sup { key: "{idx}", "{t}" } },
                        mouse_core::TitleToken::Subscript(t) => rsx! { sub { key: "{idx}", "{t}" } },
                    }
                }
            }
        }
    }
}

fn infer_document_type(doc: &Document) -> &'static str {
    if doc.doc_type() == DocumentType::Thesis {
        let tax = mouse_core::Taxonomy::global();
        if tax.is_master_thesis_text(&doc.title)
            || doc
                .venue
                .as_deref()
                .map(|v| tax.is_master_thesis_text(v))
                .unwrap_or(false)
        {
            "MSc Thesis"
        } else {
            "PhD Thesis"
        }
    } else {
        doc.doc_type().as_str()
    }
}

fn render_metadata_inspector(
    doc: Document,
    db: Database,
    engine: Arc<MetadataEngine>,
    documents: Signal<Vec<Document>>,
    selected_id: Signal<Option<String>>,
    mut notification: Signal<Option<String>>,
    status_msg: Signal<String>,
) -> Element {
    let doc_type = infer_document_type(&doc);
    let authors_str = if doc.doc_type() == DocumentType::Thesis && !doc.authors.is_empty() {
        doc.authors[0].full_name()
    } else {
        doc.author_names().join(", ")
    };
    let year_str = doc.year.map(|y| y.to_string()).unwrap_or_default();
    let simhash_str = doc
        .simhash
        .map(|s| format!("{s:#018x}"))
        .unwrap_or_default();
    let author_keywords_str = doc.author_keywords.join(", ");
    let size_mb_str = format!(
        "{} ({:.2} MB)",
        doc.file_size_bytes,
        doc.file_size_bytes as f64 / 1_048_576.0
    );
    let is_embedded = doc
        .tags
        .iter()
        .any(|t| t == "vectorized" || t == "embedded");
    let active_source_label = doc.active_fulltext_source_label();
    let embeddings_info_str = if is_embedded {
        let chunk_suffix = doc
            .tags
            .iter()
            .find(|t| t.starts_with("vectorized:") && t.ends_with("chunks"))
            .map(|t| format!(" ({}, 768-dim)", t.trim_start_matches("vectorized:")))
            .unwrap_or_else(|| " (768-dim)".to_string());
        format!("✓ Stored in SQLite via {active_source_label}{chunk_suffix}")
    } else {
        format!("Not generated (Active source: {active_source_label})")
    };
    let file_path_str = doc.file_path.to_string_lossy().to_string();
    let file_path_for_open = doc.file_path.clone();
    let file_path_for_loc = doc.file_path.clone();
    let duplicate_paths = doc.duplicate_paths.clone();

    let pct = doc.pipeline_progress_percent();
    let completed_count = doc.completed_pipeline_steps();
    let pct_str = format!("{pct}%");
    let progress_bar_style = format!("width: {pct}%;");
    let has_metadata = doc.has_metadata();
    let has_fulltext = doc.has_fulltext();
    let has_embeddings = doc.has_embeddings();
    let metadata_badge = doc.metadata_source_label();
    let fulltext_badge = doc.fulltext_source_label();
    let embeddings_badge = doc.embeddings_status_label();
    let is_arxiv_doc = doc.is_arxiv();

    let tex_detail_str = doc
        .tex_content
        .as_ref()
        .map(|t| format!("✓ Available ({:.1} KB)", t.len() as f64 / 1024.0))
        .unwrap_or_else(|| "— None".to_string());

    let decompiled_detail_str = doc
        .decompiled_content
        .as_ref()
        .map(|t| format!("✓ Available ({:.1} KB)", t.len() as f64 / 1024.0))
        .unwrap_or_else(|| "— None".to_string());

    let pdftotext_detail_str = doc
        .pdftotext_content
        .as_ref()
        .map(|t| {
            format!(
                "✓ Extracted ({:.1} KB, ~{} words)",
                t.len() as f64 / 1024.0,
                t.len() / 6
            )
        })
        .unwrap_or_else(|| "— Not extracted".to_string());

    rsx! {
        // Stage Progress Bar Card with Integrated In-Stage Actions
        div {
            class: "inspector-stage-card",
            div {
                class: "inspector-stage-header",
                span { class: "stage-header-title", "Pipeline Progress" }
                span { class: "stage-header-pct", "{completed_count}/3 Completed ({pct_str})" }
            }
            div {
                class: "stage-progress-bar-track",
                div {
                    class: "stage-progress-bar-fill",
                    style: "{progress_bar_style}",
                }
            }
            div {
                class: "stage-sections-list",

                // 1. Metadata Stage
                div {
                    class: if has_metadata { "stage-section-item completed" } else { "stage-section-item" },
                    div {
                        class: "stage-section-header",
                        div {
                            class: "stage-section-title-wrap",
                            span { class: "stage-pill-num", "1" }
                            span { class: "stage-section-name", "Metadata" }
                        }
                        span { class: "stage-section-badge", "{metadata_badge}" }
                    }
                    div {
                        class: "stage-section-actions",
                        button {
                            class: "btn-stage-action",
                            title: "Extract heuristics (title, authors, DOI, arXiv) from local PDF",
                            onclick: {
                                let doc_c = doc.clone();
                                let db = db.clone();
                                let engine = engine.clone();
                                move |_| extract_local_action(db.clone(), engine.clone(), doc_c.clone(), documents, selected_id, notification, status_msg)
                            },
                            "📄 Local"
                        }
                        button {
                            class: "btn-stage-action",
                            title: "Fetch authoritative metadata from CrossRef DOI or arXiv API",
                            onclick: {
                                let doc_c = doc.clone();
                                let db = db.clone();
                                let engine = engine.clone();
                                move |_| populate_from_identifiers_action(db.clone(), engine.clone(), doc_c.clone(), documents, selected_id, notification, status_msg)
                            },
                            "🌐 DOI / arXiv"
                        }
                        button {
                            class: "btn-stage-action",
                            title: "Extract missing metadata and references using Google Gemini LLM",
                            onclick: {
                                let doc_c = doc.clone();
                                let db = db.clone();
                                let engine = engine.clone();
                                move |_| extract_with_llm_action(db.clone(), engine.clone(), doc_c.clone(), documents, selected_id, notification, status_msg)
                            },
                            "🤖 Gemini"
                        }
                    }
                }

                // 2. Fulltext Stage
                div {
                    class: if has_fulltext { "stage-section-item completed" } else { "stage-section-item" },
                    div {
                        class: "stage-section-header",
                        div {
                            class: "stage-section-title-wrap",
                            span { class: "stage-pill-num", "2" }
                            span { class: "stage-section-name", "Fulltext" }
                        }
                        span { class: "stage-section-badge", "{fulltext_badge}" }
                    }
                    div {
                        class: "stage-section-actions",
                        if is_arxiv_doc {
                            button {
                                class: "btn-stage-action",
                                title: "Fetch original LaTeX source (.tex) from arXiv",
                                onclick: {
                                    let doc_c = doc.clone();
                                    let db = db.clone();
                                    let engine = engine.clone();
                                    move |_| fetch_arxiv_tex_action(db.clone(), engine.clone(), doc_c.clone(), documents, selected_id, notification, status_msg)
                                },
                                "📥 arXiv .tex"
                            }
                        }
                        button {
                            class: "btn-stage-action",
                            title: "Extract plain text fulltext using pdftotext",
                            onclick: {
                                let doc_c = doc.clone();
                                let db = db.clone();
                                let engine = engine.clone();
                                move |_| extract_pdftotext_action(db.clone(), engine.clone(), doc_c.clone(), documents, selected_id, notification, status_msg)
                            },
                            "📄 pdftotext"
                        }
                        button {
                            class: "btn-stage-action btn-stage-planned",
                            title: "Decompile full paper to LaTeX via LLM OCR (Planned in next release)",
                            onclick: move |_| {
                                notification.set(Some("Stage 4 (LLM LaTeX Decompilation) is planned for the next release pipeline.".into()));
                            },
                            "⚡ Decompile"
                        }
                    }
                }

                // 3. Embeddings Stage
                div {
                    class: if has_embeddings { "stage-section-item completed" } else { "stage-section-item" },
                    div {
                        class: "stage-section-header",
                        div {
                            class: "stage-section-title-wrap",
                            span { class: "stage-pill-num", "3" }
                            span { class: "stage-section-name", "Embeddings" }
                        }
                        span { class: "stage-section-badge", "{embeddings_badge}" }
                    }
                    div {
                        class: "stage-section-actions",
                        button {
                            class: "btn-stage-action btn-stage-primary",
                            title: "Generate 768-dimensional Google gemini-embedding-2 embeddings and store chunks in SQLite (.tex first priority, then decompiled, then pdftotext)",
                            onclick: {
                                let doc_c = doc.clone();
                                let db = db.clone();
                                let engine = engine.clone();
                                move |_| generate_embeddings_action(db.clone(), engine.clone(), doc_c.clone(), documents, selected_id, notification, status_msg)
                            },
                            if has_embeddings { "🧠 Re-generate Embeddings" } else { "🧠 Generate Embeddings" }
                        }
                    }
                }
            }
        }

        // Simple 2-column metadata table matching SQLite schema
        div { style: "border: 1px solid var(--border); border-radius: 6px; margin-bottom: 20px;",
            table { class: "meta-table",
                thead {
                    tr {
                        th { class: "meta-th-name", "Metadata Name" }
                        th { class: "meta-th-val", "Metadata Value" }
                    }
                }
                tbody {
                    tr {
                        td { class: "meta-label", "id" }
                        td { class: "meta-value", "{doc.id}" }
                    }
                    tr {
                        td { class: "meta-label", "title" }
                        td { class: "meta-value", {render_formatted_title(&doc.title)} }
                    }
                    tr {
                        td { class: "meta-label", "type" }
                        td { class: "meta-value",
                            span { style: "font-weight: 600; color: var(--accent);", "{doc_type}" }
                        }
                    }
                    tr {
                        td { class: "meta-label", "authors" }
                        td { class: "meta-value",
                            "{authors_str}"
                            if doc.has_et_al {
                                span { style: "color: var(--text-muted); font-style: italic; margin-left: 4px;", " et al." }
                            }
                        }
                    }
                    tr {
                        td { class: "meta-label", "year" }
                        td { class: "meta-value", "{year_str}" }
                    }
                    tr {
                        td { class: "meta-label", "venue" }
                        td { class: "meta-value", "{doc.venue.clone().unwrap_or_default()}" }
                    }
                    tr {
                        td { class: "meta-label", "venue_short" }
                        td { class: "meta-value", "{doc.venue_short.clone().unwrap_or_default()}" }
                    }
                    tr {
                        td { class: "meta-label", "publisher" }
                        td { class: "meta-value", "{doc.publisher.clone().unwrap_or_default()}" }
                    }
                    tr {
                        td { class: "meta-label", "doi" }
                        td { class: "meta-value",
                            if let Some(ref d) = doc.doi {
                                span {
                                    class: "meta-clickable-path",
                                    onclick: {
                                        let doi_val = d.clone();
                                        move |_| {
                                            let url = if doi_val.starts_with("http") { doi_val.clone() } else { format!("https://doi.org/{doi_val}") };
                                            let _ = opener::open(&url);
                                        }
                                    },
                                    title: "Click to open DOI in browser",
                                    "{d}"
                                }
                            }
                        }
                    }
                    tr {
                        td { class: "meta-label", "arxiv_id" }
                        td { class: "meta-value",
                            if let Some(ref a) = doc.arxiv_id {
                                span {
                                    class: "meta-clickable-path",
                                    onclick: {
                                        let aid = a.clone();
                                        move |_| {
                                            let url = format!("https://arxiv.org/abs/{aid}");
                                            let _ = opener::open(&url);
                                        }
                                    },
                                    title: "Click to open arXiv abstract in browser",
                                    "arXiv:{a}"
                                }
                            }
                        }
                    }
                    tr {
                        td { class: "meta-label", "author keywords" }
                        td { class: "meta-value", "{author_keywords_str}" }
                    }
                    tr {
                        td { class: "meta-label", "embeddings" }
                        td { class: "meta-value",
                            if is_embedded {
                                span { style: "color: var(--success); font-weight: 600;", "{embeddings_info_str}" }
                            } else {
                                span { style: "color: var(--text-muted); font-style: italic;", "{embeddings_info_str}" }
                            }
                        }
                    }
                    tr {
                        td { class: "meta-label", "file_name" }
                        td { class: "meta-value", "{doc.file_name}" }
                    }
                    tr {
                        td { class: "meta-label", "file_path" }
                        td { class: "meta-value",
                            div {
                                class: "meta-clickable-path",
                                onclick: {
                                    let p = file_path_for_open.clone();
                                    move |_| {
                                        let _ = Document::open_in_system_viewer_for_path(&p);
                                    }
                                },
                                title: "Click to open PDF",
                                "{file_path_str}"
                            }
                            div { class: "path-actions",
                                button {
                                    class: "path-btn",
                                    onclick: {
                                        let p = file_path_for_loc.clone();
                                        move |_| {
                                            let _ = Document::open_file_location_for_path(&p);
                                        }
                                    },
                                    "📂 Reveal in Folder"
                                }
                                button {
                                    class: "path-btn",
                                    onclick: {
                                        let p = file_path_str.clone();
                                        move |_| {
                                            copy_to_clipboard(&p);
                                            notification.set(Some("File path copied to clipboard!".into()));
                                        }
                                    },
                                    "📋 Copy Path"
                                }
                            }
                        }
                    }
                    tr {
                        td { class: "meta-label", "file_size_bytes" }
                        td { class: "meta-value", "{size_mb_str}" }
                    }
                    tr {
                        td { class: "meta-label", "processing_status" }
                        td { class: "meta-value", "{doc.processing_status.as_str()}" }
                    }
                    tr {
                        td { class: "meta-label", "simhash" }
                        td { class: "meta-value", "{simhash_str}" }
                    }
                    tr {
                        td { class: "meta-label", "publication_date" }
                        td { class: "meta-value", "{doc.publication_date.clone().unwrap_or_default()}" }
                    }
                    tr {
                        td { class: "meta-label", "fulltext_format" }
                        td { class: "meta-value", "{doc.fulltext_format}" }
                    }
                    tr {
                        td { class: "meta-label", "pipeline_stage" }
                        td { class: "meta-value",
                            span { style: "font-weight: 600; color: var(--accent);", "{completed_count}/4 ({pct_str})" }
                        }
                    }
                    tr {
                        td { class: "meta-label", "active_fulltext" }
                        td { class: "meta-value",
                            span { style: "font-weight: 600; color: var(--text-primary);", "{active_source_label}" }
                        }
                    }
                    tr {
                        td { class: "meta-label", "tex_source" }
                        td { class: "meta-value", "{tex_detail_str}" }
                    }
                    tr {
                        td { class: "meta-label", "decompiled_source" }
                        td { class: "meta-value", "{decompiled_detail_str}" }
                    }
                    tr {
                        td { class: "meta-label", "pdftotext_source" }
                        td { class: "meta-value", "{pdftotext_detail_str}" }
                    }
                    tr {
                        td { class: "meta-label", "duplicate_paths" }
                        td { class: "meta-value",
                            if duplicate_paths.is_empty() {
                                span { style: "color: var(--text-muted); font-size: 11.5px;", "None" }
                            } else {
                                div { style: "display: flex; flex-direction: column; gap: 6px;",
                                    for p in duplicate_paths {
                                        div {
                                            key: "{p.to_string_lossy()}",
                                            style: "padding: 4px 6px; background: var(--bg-hover); border-radius: 4px;",
                                            div {
                                                class: "meta-clickable-path",
                                                onclick: {
                                                    let p = p.clone();
                                                    move |_| {
                                                        let _ = Document::open_in_system_viewer_for_path(&p);
                                                    }
                                                },
                                                title: "Click to open duplicate PDF",
                                                "{p.to_string_lossy()}"
                                            }
                                            div { class: "path-actions",
                                                button {
                                                    class: "path-btn",
                                                    onclick: {
                                                        let p = p.clone();
                                                        move |_| {
                                                            let _ = Document::open_file_location_for_path(&p);
                                                        }
                                                    },
                                                    "📂 Reveal"
                                                }
                                                button {
                                                    class: "path-btn",
                                                    onclick: {
                                                        let p_str = p.to_string_lossy().to_string();
                                                        move |_| {
                                                            copy_to_clipboard(&p_str);
                                                            notification.set(Some("Duplicate path copied!".into()));
                                                        }
                                                    },
                                                    "📋 Copy"
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}

fn render_external_reference_inspector(
    canonical_key: String,
    db: Database,
    mut selected_id: Signal<Option<String>>,
    mut notification: Signal<Option<String>>,
) -> Element {
    let landmark_opt = db
        .get_external_reference_by_key(&canonical_key)
        .unwrap_or(None);

    if let Some(node) = landmark_opt {
        let citing_docs: Vec<Document> = node
            .citing_doc_ids
            .iter()
            .filter_map(|id| db.get_document(id).unwrap_or(None))
            .collect();

        let doi_url = node
            .doi
            .as_ref()
            .map(|d| format!("https://doi.org/{}", d.trim_start_matches("doi:").trim()));

        let global_cites_str = node
            .global_citations
            .map(|c| format!("🌍 {} global citations", c))
            .unwrap_or_else(|| "Global citation count unavailable".to_string());

        rsx! {
            div { class: "inspector-content",
                div { class: "inspector-header",
                    div { style: "display: flex; align-items: center; justify-content: space-between; margin-bottom: 8px;",
                        span {
                            style: "display: inline-flex; align-items: center; gap: 5px; font-size: 11px; font-weight: 700; text-transform: uppercase; letter-spacing: 0.05em; padding: 3px 8px; border-radius: 6px; background: rgba(192, 132, 252, 0.2); color: #c084fc; border: 1px solid rgba(192, 132, 252, 0.4);",
                            "🔭 Literature Discovery Reference"
                        }
                        span {
                            style: "font-size: 11px; color: var(--text-muted); font-weight: 600;",
                            "Not in ~/Articles"
                        }
                    }
                    h2 { class: "inspector-title", "{node.title}" }
                    div { class: "inspector-authors",
                        span { style: "font-weight: 600; color: var(--text-primary);", "{node.author}" }
                        if let Some(y) = node.year {
                            span { style: "color: var(--text-muted); margin-left: 6px;", "({y})" }
                        }
                    }
                    if let Some(ref v) = node.venue {
                        div { style: "font-size: 12px; color: var(--text-muted); margin-top: 4px; font-style: italic;", "{v}" }
                    }
                }

                // Global Citations & DOI Badge
                div { style: "padding: 12px 16px; border-bottom: 1px solid var(--border-color); display: flex; flex-direction: column; gap: 8px; background: var(--bg-secondary); border-radius: 8px; margin: 12px 16px;",
                    div { style: "font-size: 12px; font-weight: 600; color: #c084fc;", "{global_cites_str}" }
                    if let Some(url) = doi_url {
                        a {
                            href: "{url}",
                            target: "_blank",
                            style: "font-size: 11.5px; color: var(--accent-color); text-decoration: underline; word-break: break-all; font-family: monospace;",
                            "🔗 {url}"
                        }
                    }
                }

                // Citing Library Papers Section
                div { style: "padding: 12px 16px; border-bottom: 1px solid var(--border-color);",
                    div { style: "font-size: 12px; font-weight: 700; color: var(--text-primary); margin-bottom: 8px; display: flex; align-items: center; justify-content: space-between;",
                        span { "📚 Cited By In Your Library ({node.in_degree})" }
                        span { style: "font-size: 11px; color: #f59e0b;", "★ Influential Citation" }
                    }
                    div { style: "display: flex; flex-direction: column; gap: 6px;",
                        for doc in citing_docs {
                            {
                                let did = doc.id.clone();
                                let d_title = doc.title.clone();
                                let auth_str = doc.authors.first().map(|a| a.last_name.clone()).unwrap_or_else(|| "Unknown".to_string());
                                let yr_str = doc.year.map(|y| format!(" ({y})")).unwrap_or_default();
                                let ven_str = doc.venue.as_deref().unwrap_or("Article");
                                let sub_info = format!("{auth_str}{yr_str} • {ven_str}");
                                rsx! {
                                    div {
                                        key: "{did}",
                                        style: "padding: 8px 10px; border-radius: 6px; background: var(--bg-secondary); border: 1px solid var(--border-color); cursor: pointer; transition: all 0.15s ease;",
                                        onclick: move |_| {
                                            selected_id.set(Some(did.clone()));
                                            notification.set(Some(format!("Navigated to library paper: {d_title}")));
                                        },
                                        div { style: "font-size: 12px; font-weight: 600; color: var(--text-primary); line-height: 1.3;", "{doc.title}" }
                                        div { style: "font-size: 11px; color: var(--text-muted); margin-top: 2px;", "{sub_info}" }
                                    }
                                }
                            }
                        }
                    }
                }

                // Abstract Section
                if let Some(ref abs) = node.abstract_text {
                    if !abs.trim().is_empty() {
                        div { style: "padding: 12px 16px;",
                            div { style: "font-size: 12px; font-weight: 700; color: var(--text-primary); margin-bottom: 6px;", "Abstract" }
                            p { style: "font-size: 12px; line-height: 1.5; color: var(--text-secondary); margin: 0;", "{abs}" }
                        }
                    }
                }
            }
        }
    } else {
        rsx! {
            div { style: "margin: auto; text-align: center; color: var(--text-muted); font-size: 13.5px; padding: 40px 20px;",
                "Reference not found in database"
            }
        }
    }
}

#[component]
fn App() -> Element {
    // Determine initial directory: default articles directory (~/Articles)
    let initial_path = LibraryScanner::default_documents_dir();

    // Open or initialize SQLite database (~/.mouse/mouse.db)
    // The UI ONLY reads documents from the database.
    let db = use_hook(|| {
        Database::open_default()
            .unwrap_or_else(|_| Database::open_in_memory().expect("in-memory database fallback"))
    });
    let metadata_engine = use_hook(|| Arc::new(MetadataEngine::new(db.clone())));

    // Seed database if currently empty (e.g. first app launch) - cached via use_hook
    let init_path_clone = initial_path.clone();
    let db_clone = db.clone();
    let (db_docs, load_ms) = use_hook(|| {
        let start_load = Instant::now();
        let mut docs = db_clone.get_all_documents().unwrap_or_default();
        if docs.is_empty() {
            let scanner = LibraryScanner::new(&init_path_clone);
            let scanned = scanner.scan();
            for doc in &scanned {
                let _ = db_clone.upsert_document(doc);
            }
            docs = db_clone.get_all_documents().unwrap_or_default();
        }
        let ms = start_load.elapsed().as_secs_f64() * 1000.0;
        (docs, ms)
    });
    let initial_selected_id = db_docs.first().map(|d| d.id.clone());

    // Reactive State
    let mut documents = use_signal(|| db_docs);
    let mut selected_id = use_signal(|| initial_selected_id);
    let mut search_query = use_signal(String::new);
    let mut selected_author = use_signal(|| None::<String>);
    let mut selected_year = use_signal(|| None::<i32>);
    let mut selected_venue = use_signal(|| None::<String>);
    let mut starred_ids = use_signal(HashSet::<String>::new);
    let mut library_filter = use_signal(|| LibraryFilter::All);
    let mut view_mode = use_signal(|| ViewMode::Table);
    let mut theme = use_signal(|| Theme::Light);
    let mut library_path = use_signal(|| initial_path);
    let mut status_msg = use_signal(|| {
        format!(
            "Loaded {} documents from SQLite database in {:.1} ms",
            documents.read().len(),
            load_ms
        )
    });
    let mut notification = use_signal(|| None::<String>);
    let mut import_feedback = use_signal(|| None::<String>);
    let mut context_menu = use_signal(|| None::<ContextMenuState>);
    let mut confirm_delete_doc = use_signal(|| None::<Document>);
    let is_batch_running = use_signal(|| false);

    // Resizing & Sorting State
    let mut sidebar_width = use_signal(|| DEFAULT_SIDEBAR_WIDTH);
    let mut col_title_width = use_signal(|| DEFAULT_TITLE_WIDTH);
    let mut col_authors_width = use_signal(|| DEFAULT_AUTHORS_WIDTH);
    let mut col_year_width = use_signal(|| DEFAULT_YEAR_WIDTH);
    let col_venue_width = use_signal(|| DEFAULT_VENUE_WIDTH);
    let mut inspector_width = use_signal(|| DEFAULT_INSPECTOR_WIDTH);
    let mut active_resize = use_signal(|| None::<ActiveResize>);
    let sort_state = use_signal(|| None::<SortState>);

    let mut scroll_start_row = use_signal(|| 0usize);

    // Reset scroll window on filter/search/sort changes
    use_effect(move || {
        let _ = (
            search_query.read().clone(),
            *library_filter.read(),
            selected_author.read().clone(),
            *selected_year.read(),
            selected_venue.read().clone(),
            *sort_state.read(),
        );
        scroll_start_row.set(0);
        let _ = document::eval(
            r#"
            let c = document.querySelector('.table-container') || document.querySelector('.stacked-list');
            if (c) c.scrollTop = 0;
        "#,
        );
    });

    use_hook(|| {
        let mut eval = document::eval(
            r#"
            let lastRow = -1;
            function handleScroll(e) {
                let el = e.target;
                if (!el || !el.classList) return;
                let isTable = el.classList.contains('table-container');
                let isCards = el.classList.contains('stacked-list');
                if (!isTable && !isCards) return;

                let rowHeight = isCards ? 84.0 : 37.0;
                let row = Math.floor(el.scrollTop / rowHeight);
                if (el.scrollTop <= 5) {
                    row = 0;
                }
                if (Math.abs(row - lastRow) >= 2 || (row === 0 && lastRow !== 0)) {
                    lastRow = row;
                    dioxus.send(row);
                }
            }
            window.addEventListener('scroll', handleScroll, { capture: true, passive: true });

            function attachDirect() {
                let containers = document.querySelectorAll('.table-container, .stacked-list');
                containers.forEach(el => {
                    if (!el.__vscroll_init) {
                        el.__vscroll_init = true;
                        el.addEventListener('scroll', handleScroll, { passive: true });
                    }
                });
            }
            attachDirect();
            let observer = new MutationObserver(attachDirect);
            observer.observe(document.body, { childList: true, subtree: true });
        "#,
        );
        spawn(async move {
            while let Ok(row) = eval.recv::<usize>().await {
                scroll_start_row.set(row);
            }
        });
    });

    // Cached In-Memory Search Index for Instant Filtering
    let search_index = use_memo(move || {
        let docs = documents.read();
        let mut map = std::collections::HashMap::with_capacity(docs.len());
        for doc in docs.iter() {
            map.insert(doc.id.clone(), SearchIndexItem::from_document(doc));
        }
        map
    });

    // Force surface layout & input hitbox commit on startup
    use_effect(move || {
        let win = dioxus::desktop::window();
        let cur = win.inner_size();
        win.set_inner_size(LogicalSize::new(cur.width as f64, (cur.height + 1) as f64));
        win.set_inner_size(LogicalSize::new(cur.width as f64, cur.height as f64));
    });

    // Document counts & aggregations from DB (Memoized)
    let doc_stats = use_memo(move || {
        let all_docs = documents.read();
        let enriched = all_docs.iter().filter(|d| d.is_enriched()).count();
        let unprocessed = all_docs.iter().filter(|d| d.is_unprocessed()).count();
        let total_dups: usize = all_docs.iter().map(|d| d.duplicate_count()).sum();
        let total_dup_bytes: u64 = all_docs.iter().map(|d| d.duplicate_size_bytes()).sum();
        let docs_with_dups: usize = all_docs.iter().filter(|d| d.has_duplicates()).count();
        let metadata_ready = all_docs.iter().filter(|d| d.has_metadata()).count();
        let fulltext_ready = all_docs.iter().filter(|d| d.has_fulltext()).count();
        let embeddings_ready = all_docs.iter().filter(|d| d.has_embeddings()).count();
        (
            enriched,
            unprocessed,
            total_dups,
            total_dup_bytes,
            docs_with_dups,
            metadata_ready,
            fulltext_ready,
            embeddings_ready,
        )
    });

    let (
        enriched_count,
        unprocessed_count,
        total_duplicates,
        total_duplicate_bytes,
        docs_with_duplicates,
        metadata_ready_count,
        fulltext_ready_count,
        embeddings_ready_count,
    ) = *doc_stats.read();

    // Query & Filtering (Memoized)
    let filtered_docs = use_memo(move || {
        let all_docs = documents.read();
        let q = search_query.read().trim().to_string();
        let parsed_query = ParsedSearchQuery::parse(&q);
        let index_map = search_index.read();

        let sel_auth = selected_author.read().clone();
        let sel_yr = *selected_year.read();
        let sel_ven = selected_venue.read().clone();
        let cur_filter = *library_filter.read();
        let starred_set = starred_ids.read().clone();

        let mut list: Vec<Document> = all_docs
            .iter()
            .filter(|d| {
                match cur_filter {
                    LibraryFilter::All => {}
                    LibraryFilter::Enriched => {
                        if !d.is_enriched() {
                            return false;
                        }
                    }
                    LibraryFilter::Unprocessed => {
                        if !d.is_unprocessed() {
                            return false;
                        }
                    }
                    LibraryFilter::Starred => {
                        if !starred_set.contains(&d.id) {
                            return false;
                        }
                    }
                    LibraryFilter::Duplicates => {
                        if !d.has_duplicates() {
                            return false;
                        }
                    }
                }
                if let Some(yr) = sel_yr {
                    if d.year != Some(yr) {
                        return false;
                    }
                }
                if let Some(ref auth) = sel_auth {
                    if !d.authors.iter().any(|a| author_matches_selection(a, auth)) {
                        return false;
                    }
                }
                if let Some(ref ven) = sel_ven {
                    let matches_ven = d.venue_display().as_ref() == Some(ven)
                        || d.venue.as_ref() == Some(ven)
                        || d.venue_short.as_ref() == Some(ven);
                    if !matches_ven {
                        return false;
                    }
                }
                if !parsed_query.is_empty() {
                    if let Some(item) = index_map.get(&d.id) {
                        if !item.matches(&parsed_query) {
                            return false;
                        }
                    } else {
                        return false;
                    }
                }
                true
            })
            .cloned()
            .collect();

        // Column Sorting
        if let Some(sort) = *sort_state.read() {
            match sort.column {
                SortColumn::Title => {
                    list.sort_by(|a, b| {
                        let cmp = a
                            .title
                            .trim()
                            .to_lowercase()
                            .cmp(&b.title.trim().to_lowercase());
                        if sort.direction == SortDirection::Ascending {
                            cmp
                        } else {
                            cmp.reverse()
                        }
                    });
                }
                SortColumn::Authors => {
                    list.sort_by(|a, b| {
                        let a_auth = a
                            .authors
                            .first()
                            .map(|x| x.last_name.to_lowercase())
                            .unwrap_or_default();
                        let b_auth = b
                            .authors
                            .first()
                            .map(|x| x.last_name.to_lowercase())
                            .unwrap_or_default();
                        let cmp = a_auth.cmp(&b_auth);
                        if sort.direction == SortDirection::Ascending {
                            cmp
                        } else {
                            cmp.reverse()
                        }
                    });
                }
                SortColumn::Year => {
                    list.sort_by(|a, b| {
                        let a_yr =
                            a.year
                                .unwrap_or(if sort.direction == SortDirection::Ascending {
                                    i32::MAX
                                } else {
                                    i32::MIN
                                });
                        let b_yr =
                            b.year
                                .unwrap_or(if sort.direction == SortDirection::Ascending {
                                    i32::MAX
                                } else {
                                    i32::MIN
                                });
                        let cmp = a_yr.cmp(&b_yr);
                        if sort.direction == SortDirection::Ascending {
                            cmp
                        } else {
                            cmp.reverse()
                        }
                    });
                }
                SortColumn::Venue => {
                    list.sort_by(|a, b| {
                        let a_ven = a
                            .venue_display()
                            .unwrap_or_else(|| a.venue.clone().unwrap_or_default())
                            .to_lowercase();
                        let b_ven = b
                            .venue_display()
                            .unwrap_or_else(|| b.venue.clone().unwrap_or_default())
                            .to_lowercase();
                        let cmp = a_ven.cmp(&b_ven);
                        if sort.direction == SortDirection::Ascending {
                            cmp
                        } else {
                            cmp.reverse()
                        }
                    });
                }
            }
        }
        list
    });

    // Sidebar facet counts (cascading / progressive drill-down) (Memoized)
    let facet_counts = use_memo(move || {
        let all_docs = documents.read();
        let q = search_query.read().trim().to_string();
        let parsed_query = ParsedSearchQuery::parse(&q);
        let index_map = search_index.read();

        let cur_filter = *library_filter.read();
        let starred_set = starred_ids.read().clone();
        let sel_auth = selected_author.read().clone();
        let sel_yr = *selected_year.read();
        let sel_ven = selected_venue.read().clone();

        let mut year_counts: BTreeMap<i32, usize> = BTreeMap::new();
        let mut author_counts: BTreeMap<String, usize> = BTreeMap::new();
        let mut venue_counts: std::collections::HashMap<String, usize> =
            std::collections::HashMap::new();

        for d in all_docs.iter() {
            let matches_lib = match cur_filter {
                LibraryFilter::All => true,
                LibraryFilter::Enriched => d.is_enriched(),
                LibraryFilter::Unprocessed => d.is_unprocessed(),
                LibraryFilter::Starred => starred_set.contains(&d.id),
                LibraryFilter::Duplicates => d.has_duplicates(),
            };
            if !matches_lib {
                continue;
            }

            if !parsed_query.is_empty() {
                if let Some(item) = index_map.get(&d.id) {
                    if !item.matches(&parsed_query) {
                        continue;
                    }
                } else {
                    continue;
                }
            }

            let matches_yr = sel_yr.is_none() || d.year == sel_yr;
            let matches_auth = sel_auth
                .as_ref()
                .map(|auth| d.authors.iter().any(|a| author_matches_selection(a, auth)))
                .unwrap_or(true);
            let matches_ven = sel_ven
                .as_ref()
                .map(|ven| {
                    d.venue_display().as_ref() == Some(ven)
                        || d.venue.as_ref() == Some(ven)
                        || d.venue_short.as_ref() == Some(ven)
                })
                .unwrap_or(true);

            if matches_auth && matches_ven {
                if let Some(yr) = d.year {
                    *year_counts.entry(yr).or_insert(0) += 1;
                }
            }

            if matches_yr && matches_ven {
                for a in &d.authors {
                    let key = a.to_bibtex_author();
                    if !key.trim().is_empty() {
                        *author_counts.entry(key).or_insert(0) += 1;
                    }
                }
            }

            if matches_yr && matches_auth {
                if let Some(v) = d.venue_display() {
                    if !v.trim().is_empty() {
                        *venue_counts.entry(v).or_insert(0) += 1;
                    }
                } else if let Some(ref v) = d.venue {
                    if !v.trim().is_empty() {
                        *venue_counts.entry(v.clone()).or_insert(0) += 1;
                    }
                }
            }
        }

        let mut top_years: Vec<(i32, usize)> = year_counts.into_iter().collect();
        top_years.sort_by(|a, b| b.1.cmp(&a.1).then_with(|| b.0.cmp(&a.0)));
        let top_years = top_years.into_iter().take(10).collect::<Vec<_>>();

        let mut top_authors: Vec<(String, usize)> = author_counts.into_iter().collect();
        top_authors.sort_by(|a, b| b.1.cmp(&a.1).then_with(|| a.0.cmp(&b.0)));
        let top_authors = top_authors.into_iter().take(12).collect::<Vec<_>>();

        let mut top_venues: Vec<(String, usize)> = venue_counts.into_iter().collect();
        top_venues.sort_by(|a, b| b.1.cmp(&a.1).then_with(|| a.0.cmp(&b.0)));
        let top_venues = top_venues.into_iter().take(10).collect::<Vec<_>>();

        (top_years, top_authors, top_venues)
    });

    let (top_years, top_authors, top_venues) = facet_counts.read().clone();
    let all_docs = documents.read();
    let filtered_docs_list = filtered_docs.read();
    let total_filtered = filtered_docs_list.len();

    // Prevent virtual window clamp starvation when list shrinks from search
    let raw_scroll = *scroll_start_row.read();
    let cur_scroll = if raw_scroll >= total_filtered {
        0
    } else {
        raw_scroll
    };

    // Virtual Windowing for Table View (fixed 37px row height)
    let table_start_idx = cur_scroll
        .saturating_sub(TABLE_OVERSCAN)
        .min(total_filtered);
    let table_end_idx = (cur_scroll + TABLE_WINDOW_SIZE + TABLE_OVERSCAN)
        .min(total_filtered)
        .max(table_start_idx);
    let table_top_spacer = (table_start_idx as f64) * TABLE_ROW_HEIGHT;
    let table_bottom_spacer =
        ((total_filtered.saturating_sub(table_end_idx)) as f64) * TABLE_ROW_HEIGHT;
    let visible_table_docs = &filtered_docs_list[table_start_idx..table_end_idx];

    // Virtual Windowing for Stacked Cards View (fixed 84px card pitch)
    let card_start_idx = cur_scroll.saturating_sub(CARD_OVERSCAN).min(total_filtered);
    let card_end_idx = (cur_scroll + CARD_WINDOW_SIZE + CARD_OVERSCAN)
        .min(total_filtered)
        .max(card_start_idx);
    let card_top_spacer = (card_start_idx as f64) * CARD_ROW_HEIGHT;
    let card_bottom_spacer =
        ((total_filtered.saturating_sub(card_end_idx)) as f64) * CARD_ROW_HEIGHT;
    let visible_card_docs = &filtered_docs_list[card_start_idx..card_end_idx];

    let sel_auth = selected_author.read().clone();
    let sel_yr = *selected_year.read();
    let sel_ven = selected_venue.read().clone();
    let cur_filter = *library_filter.read();

    let selected_doc = selected_id
        .read()
        .as_ref()
        .and_then(|id| all_docs.iter().find(|d| &d.id == id).cloned());

    let theme_attr = match *theme.read() {
        Theme::Light => "light",
        Theme::Dark => "dark",
    };

    let title_w = *col_title_width.read();
    let authors_w = *col_authors_width.read();
    let year_w = *col_year_width.read();
    let venue_w = *col_venue_width.read();
    let total_table_w = title_w + authors_w + year_w + venue_w;
    let insp_w = *inspector_width.read();
    let side_w = *sidebar_width.read();

    let table_style = format!("table-layout: fixed; width: 100%; min-width: {total_table_w:.0}px;");
    let th_title_style =
        format!("width: {title_w:.0}px; min-width: {title_w:.0}px; max-width: {title_w:.0}px;");
    let th_authors_style = format!(
        "width: {authors_w:.0}px; min-width: {authors_w:.0}px; max-width: {authors_w:.0}px;"
    );
    let th_year_style =
        format!("width: {year_w:.0}px; min-width: {year_w:.0}px; max-width: {year_w:.0}px;");
    let th_venue_style = format!("min-width: {venue_w:.0}px;");
    let sidebar_style = format!("width: {side_w:.0}px;");
    let inspector_style = format!("width: {insp_w:.0}px;");
    let is_sidebar_resizing = matches!(*active_resize.read(), Some(ActiveResize::Sidebar { .. }));
    let is_inspector_resizing =
        matches!(*active_resize.read(), Some(ActiveResize::Inspector { .. }));

    let title_sort_icon = match *sort_state.read() {
        Some(s) if s.column == SortColumn::Title => match s.direction {
            SortDirection::Ascending => " ▲",
            SortDirection::Descending => " ▼",
        },
        _ => "",
    };
    let authors_sort_icon = match *sort_state.read() {
        Some(s) if s.column == SortColumn::Authors => match s.direction {
            SortDirection::Ascending => " ▲",
            SortDirection::Descending => " ▼",
        },
        _ => "",
    };
    let year_sort_icon = match *sort_state.read() {
        Some(s) if s.column == SortColumn::Year => match s.direction {
            SortDirection::Ascending => " ▲",
            SortDirection::Descending => " ▼",
        },
        _ => "",
    };
    let venue_sort_icon = match *sort_state.read() {
        Some(s) if s.column == SortColumn::Venue => match s.direction {
            SortDirection::Ascending => " ▲",
            SortDirection::Descending => " ▼",
        },
        _ => "",
    };

    rsx! {
        style { {styles::APP_CSS} }
        div {
            class: "app-shell",
            "data-theme": "{theme_attr}",
            onclick: move |_| context_menu.set(None),
            oncontextmenu: move |e| e.prevent_default(),
            onmouseup: move |_| active_resize.set(None),

            if active_resize.read().is_some() {
                div {
                    class: "resize-overlay",
                    onmousemove: move |e: MouseEvent| {
                        let coords = e.client_coordinates();
                        if let Some(active) = *active_resize.read() {
                            match active {
                                ActiveResize::Sidebar { start_x, start_width } => {
                                    let delta = coords.x - start_x;
                                    let new_w = (start_width + delta).clamp(160.0, 650.0);
                                    sidebar_width.set(new_w);
                                }
                                ActiveResize::Inspector { start_x, start_width } => {
                                    let delta = start_x - coords.x;
                                    let new_w = (start_width + delta).clamp(240.0, 850.0);
                                    inspector_width.set(new_w);
                                }
                                ActiveResize::Column { col, start_x, start_width } => {
                                    let delta = coords.x - start_x;
                                    match col {
                                        ResizableColumn::Title => {
                                            col_title_width.set((start_width + delta).clamp(120.0, 1200.0));
                                        }
                                        ResizableColumn::Authors => {
                                            col_authors_width.set((start_width + delta).clamp(80.0, 800.0));
                                        }
                                        ResizableColumn::Year => {
                                            col_year_width.set((start_width + delta).clamp(50.0, 180.0));
                                        }
                                    }
                                }
                            }
                        }
                    },
                    onmouseup: move |_| {
                        active_resize.set(None);
                    },
                }
            }

            // Top Header
            header {
                class: "app-header",
                ondoubleclick: move |_| {
                    let win = dioxus::desktop::window();
                    win.set_maximized(!win.is_maximized());
                },
                div { class: "header-row-1",
                    div { class: "brand-section",
                        span { class: "brand-title", "🐭 Mouse" }
                        div { class: "header-stage-tracker",
                            div { class: "stage-pill", title: "Metadata (Title, Authors, DOI/arXiv)",
                                span { class: "stage-pill-label", "Metadata" }
                                span { class: "stage-pill-count", "{metadata_ready_count}" }
                            }
                            span { class: "stage-pill-arrow", "→" }
                            div { class: "stage-pill", title: "Fulltext (.tex / pdftotext / Decompiled)",
                                span { class: "stage-pill-label", "Fulltext" }
                                span { class: "stage-pill-count", "{fulltext_ready_count}" }
                            }
                            span { class: "stage-pill-arrow", "→" }
                            div { class: "stage-pill", title: "Vector Embeddings (gemini-embedding-2 768-d, SQLite)",
                                span { class: "stage-pill-label", "Embeddings" }
                                span { class: "stage-pill-count", "{embeddings_ready_count}" }
                            }
                        }

                        // Dedicated Batch Pipeline Toolbar for ALL files
                        div { class: "header-batch-toolbar",
                            button {
                                class: "btn-batch btn-batch-all",
                                disabled: *is_batch_running.read(),
                                title: "Run full pipeline (Metadata -> DOI/arXiv -> Fulltext -> Embeddings) across all library documents",
                                onclick: {
                                    let db = db.clone();
                                    let engine = metadata_engine.clone();
                                    move |_| {
                                        run_batch_all_action(db.clone(), engine.clone(), documents, is_batch_running, notification, status_msg);
                                    }
                                },
                                if *is_batch_running.read() { "⏳ Running..." } else { "▶ Run All" }
                            }
                            button {
                                class: "btn-batch",
                                disabled: *is_batch_running.read(),
                                title: "Extract local metadata (embedded PDF tags, header, identifiers) for all files missing metadata",
                                onclick: {
                                    let db = db.clone();
                                    let engine = metadata_engine.clone();
                                    move |_| {
                                        run_batch_extract_local_action(db.clone(), engine.clone(), documents, is_batch_running, notification, status_msg);
                                    }
                                },
                                "Metadata"
                            }
                            button {
                                class: "btn-batch",
                                disabled: *is_batch_running.read(),
                                title: "Query CrossRef and arXiv APIs for authoritative metadata for all eligible papers",
                                onclick: {
                                    let db = db.clone();
                                    let engine = metadata_engine.clone();
                                    move |_| {
                                        run_batch_enrich_metadata_action(db.clone(), engine.clone(), documents, is_batch_running, notification, status_msg);
                                    }
                                },
                                "DOI / arXiv"
                            }
                            button {
                                class: "btn-batch",
                                disabled: *is_batch_running.read(),
                                title: "Extract fulltext (pdftotext / arXiv LaTeX source) for all files missing fulltext",
                                onclick: {
                                    let db = db.clone();
                                    let engine = metadata_engine.clone();
                                    move |_| {
                                        run_batch_fulltext_action(db.clone(), engine.clone(), documents, is_batch_running, notification, status_msg);
                                    }
                                },
                                "Fulltext"
                            }
                            button {
                                class: "btn-batch",
                                disabled: *is_batch_running.read(),
                                title: "Generate Google gemini-embedding-2 vector embeddings and store chunks in SQLite for all files having fulltext",
                                onclick: {
                                    let db = db.clone();
                                    let engine = metadata_engine.clone();
                                    move |_| {
                                        run_batch_embed_action(db.clone(), engine.clone(), documents, is_batch_running, notification, status_msg);
                                    }
                                },
                                "Embeddings"
                            }
                        }
                    }

                    div { class: "header-actions",
                        // Add PDF button: writes info directly to DB, reloads from DB
                        button {
                            class: "btn btn-primary",
                            onclick: {
                                let db = db.clone();
                                move |_| {
                                    if let Some(path) = rfd::FileDialog::new()
                                        .set_title("Select Academic Document PDF")
                                        .add_filter("PDF files", &["pdf", "PDF"])
                                        .pick_file()
                                    {
                                        if let Some(doc) = LibraryScanner::scan_single_file(&path) {
                                            let title = doc.title.clone();
                                            let doc_id = doc.id.clone();
                                            let _ = db.upsert_document(&doc);
                                            documents.set(db.get_all_documents().unwrap_or_default());
                                            selected_id.set(Some(doc_id));
                                            import_feedback.set(Some("✓ Added to DB!".into()));
                                            notification.set(Some(format!("Added \"{title}\" to database!")));
                                        }
                                    }
                                }
                            },
                            if let Some(ref msg) = *import_feedback.read() {
                                "{msg}"
                            } else {
                                "➕ Add PDF..."
                            }
                        }

                        // Open Folder button: scans folder into DB with live progress, reloads from DB
                        button {
                            class: "btn",
                            onclick: {
                                let db = db.clone();
                                move |_| {
                                    if let Some(folder) = rfd::FileDialog::new()
                                        .set_title("Select Documents Directory")
                                        .pick_folder()
                                    {
                                        library_path.set(folder.clone());
                                        let db_bg = db.clone();
                                        let db_ui = db.clone();
                                        notification.set(None);
                                        let folder_str = folder.display().to_string();
                                        status_msg.set(format!("Searching {folder_str} for PDFs..."));
                                        spawn(async move {
                                            let (tx, mut rx) = tokio::sync::mpsc::unbounded_channel::<String>();
                                            let folder_bg = folder.clone();
                                            std::thread::spawn(move || {
                                                let sc = LibraryScanner::new(&folder_bg);
                                                let _ = tx.send(format!("Scanning directory {folder_str}..."));
                                                let scanned = sc.scan();
                                                let total = scanned.len();
                                                let _ = tx.send(format!("Found {total} documents. Indexing into SQLite..."));
                                                for (i, doc) in scanned.iter().enumerate() {
                                                    let _ = db_bg.upsert_document(doc);
                                                    if (i + 1) % 15 == 0 || i + 1 == total {
                                                        let _ = tx.send(format!(
                                                            "Indexing [{}/{}] {}...",
                                                            i + 1,
                                                            total,
                                                            doc.file_name
                                                        ));
                                                    }
                                                }
                                                let docs = db_bg.get_all_documents().unwrap_or_default();
                                                let count = docs.len();
                                                let _ = tx.send(format!("DONE:{count}"));
                                            });
                                            while let Some(msg) = rx.recv().await {
                                                if let Some(count_str) = msg.strip_prefix("DONE:") {
                                                    let docs = db_ui.get_all_documents().unwrap_or_default();
                                                    documents.set(docs);
                                                    status_msg.set(format!("✓ Finished indexing {count_str} documents from {}", folder.display()));
                                                    break;
                                                } else {
                                                    status_msg.set(msg);
                                                }
                                            }
                                        });
                                    }
                                }
                            },
                            "📁 Open Folder..."
                        }


                        // Batch action: Enrich Next Unprocessed Document
                        if unprocessed_count > 0 {
                            button {
                                class: "btn",
                                style: "color: var(--badge-enriched-text); background: var(--badge-enriched-bg); border-color: var(--badge-enriched-border); font-weight: 600;",
                                onclick: {
                                    let db = db.clone();
                                    let engine = metadata_engine.clone();
                                    move |_| {
                                        enrich_next_unprocessed_document(db.clone(), engine.clone(), documents, selected_id, notification, status_msg);
                                    }
                                },
                                "⚡ Enrich Next ({unprocessed_count} raw)"
                            }
                        }

                        // View Mode Switcher
                        button {
                            class: if *view_mode.read() == ViewMode::Table { "btn btn-primary" } else { "btn" },
                            onclick: move |_| {
                                view_mode.set(ViewMode::Table);
                                scroll_start_row.set(0);
                                let _ = document::eval(r#"
                                    let c = document.querySelector('.table-container') || document.querySelector('.stacked-list');
                                    if (c) c.scrollTop = 0;
                                "#);
                            },
                            title: "Tabular library view",
                            "☰ Table"
                        }
                        button {
                            class: if *view_mode.read() == ViewMode::ReferenceLandscape { "btn btn-primary" } else { "btn" },
                            onclick: move |_| {
                                view_mode.set(ViewMode::ReferenceLandscape);
                            },
                            title: "Citation topology & literature discovery graph",
                            "🌐 Reference Landscape"
                        }
                        button {
                            class: if *view_mode.read() == ViewMode::SemanticLandscape { "btn btn-primary" } else { "btn" },
                            onclick: move |_| {
                                view_mode.set(ViewMode::SemanticLandscape);
                            },
                            title: "Full-text & abstract semantic clusters across your library",
                            "🌌 Semantic Landscape"
                        }

                        // Theme toggle
                        button {
                            class: "btn",
                            onclick: move |_| {
                                let next_t = match *theme.read() {
                                    Theme::Light => Theme::Dark,
                                    Theme::Dark => Theme::Light,
                                };
                                theme.set(next_t);
                            },
                            match *theme.read() {
                                Theme::Light => "☀️ Light",
                                Theme::Dark => "🌙 Dark",
                            }
                        }
                    }
                }

                // Header Row 2: Search Bar
                div { class: "header-row-2",
                    div { class: "search-container",
                        span { "🔍" }
                        input {
                            class: "search-input",
                            r#type: "text",
                            placeholder: "Search library (e.g. title, author:bla & year:2024, venue:neurips)...",
                            autofocus: true,
                            oninput: move |evt| {
                                let val = evt.value();
                                search_query.set(val);
                                scroll_start_row.set(0);
                            },
                            onkeydown: move |evt: KeyboardEvent| {
                                if evt.key() == Key::Escape {
                                    search_query.set(String::new());
                                    scroll_start_row.set(0);
                                    let _ = document::eval(r#"
                                        let inp = document.querySelector('.search-input');
                                        if (inp) {
                                            inp.value = '';
                                        }
                                    "#);
                                }
                            },
                        }
                        if !search_query.read().is_empty() {
                            button {
                                class: "search-clear-btn",
                                title: "Clear search (Escape)",
                                onclick: move |_| {
                                    search_query.set(String::new());
                                    scroll_start_row.set(0);
                                    let _ = document::eval(r#"
                                        let inp = document.querySelector('.search-input');
                                        if (inp) {
                                            inp.value = '';
                                            inp.focus();
                                        }
                                        let c = document.querySelector('.table-container') || document.querySelector('.stacked-list');
                                        if (c) c.scrollTop = 0;
                                    "#);
                                },
                                "✕ Clear"
                            }
                        }
                    }

                    span { class: "results-count",
                        "Showing {total_filtered} / {all_docs.len()} documents"
                    }
                    if total_duplicates > 0 {
                        button {
                            class: if cur_filter == LibraryFilter::Duplicates { "btn btn-danger" } else { "btn" },
                            style: "padding: 3px 9px; font-size: 11.5px; border-radius: 12px; display: flex; align-items: center; gap: 4px;",
                            onclick: move |_| {
                                if cur_filter == LibraryFilter::Duplicates {
                                    library_filter.set(LibraryFilter::All);
                                } else {
                                    library_filter.set(LibraryFilter::Duplicates);
                                    selected_author.set(None);
                                    selected_year.set(None);
                                    selected_venue.set(None);
                                }
                            },
                            "⚠️ {total_duplicates} Duplicates ({total_duplicate_bytes as f64 / (1024.0 * 1024.0):.1} MB)"
                        }
                    }
                }
            }

            // Main Body: Sidebar, Content, Inspector
            div { class: "app-body",
                // Sidebar
                aside {
                    class: "app-sidebar",
                    style: "{sidebar_style}",
                    div {
                        div { class: "sidebar-section-title", "Library (SQLite DB)" }
                        // All Documents
                        div {
                            class: if cur_filter == LibraryFilter::All && selected_author.read().is_none() && selected_year.read().is_none() && selected_venue.read().is_none() { "sidebar-item active" } else { "sidebar-item" },
                            onclick: move |_| {
                                library_filter.set(LibraryFilter::All);
                                selected_author.set(None);
                                selected_year.set(None);
                                selected_venue.set(None);
                            },
                            span { "📚 All Documents" }
                            span { class: "sidebar-badge", "{all_docs.len()}" }
                        }
                        // Enriched & Parsed Documents Filter
                        div {
                            class: if cur_filter == LibraryFilter::Enriched { "sidebar-item active" } else { "sidebar-item" },
                            onclick: move |_| {
                                library_filter.set(LibraryFilter::Enriched);
                                selected_author.set(None);
                                selected_year.set(None);
                                selected_venue.set(None);
                            },
                            span { "⚡ Enriched & Parsed" }
                            span {
                                class: "sidebar-badge",
                                style: "background: var(--badge-enriched-bg); color: var(--badge-enriched-text); border: 1px solid var(--badge-enriched-border); font-weight: 600;",
                                "{enriched_count}"
                            }
                        }
                        // Simple / Raw PDFs Filter
                        div {
                            class: if cur_filter == LibraryFilter::Unprocessed { "sidebar-item active" } else { "sidebar-item" },
                            onclick: move |_| {
                                library_filter.set(LibraryFilter::Unprocessed);
                                selected_author.set(None);
                                selected_year.set(None);
                                selected_venue.set(None);
                            },
                            span { "📄 Raw / Simple PDFs" }
                            span {
                                class: "sidebar-badge",
                                style: "background: var(--badge-unprocessed-bg); color: var(--badge-unprocessed-text); border: 1px solid var(--badge-unprocessed-border); font-weight: 600;",
                                "{unprocessed_count}"
                            }
                        }
                        // Starred Documents
                        div {
                            class: if cur_filter == LibraryFilter::Starred { "sidebar-item active" } else { "sidebar-item" },
                            onclick: move |_| {
                                library_filter.set(LibraryFilter::Starred);
                                selected_author.set(None);
                                selected_year.set(None);
                                selected_venue.set(None);
                            },
                            span { "⭐ Starred Documents" }
                            span { class: "sidebar-badge", "{starred_ids.read().len()}" }
                        }
                        // Duplicates
                        if docs_with_duplicates > 0 {
                            div {
                                class: if cur_filter == LibraryFilter::Duplicates { "sidebar-item active" } else { "sidebar-item" },
                                onclick: move |_| {
                                    library_filter.set(LibraryFilter::Duplicates);
                                    selected_author.set(None);
                                    selected_year.set(None);
                                    selected_venue.set(None);
                                },
                                span { "⚠️ With Duplicates" }
                                span { class: "sidebar-badge", style: "background: #FEE2E2; color: #B91C1C;", "{docs_with_duplicates}" }
                            }
                        }
                    }

                    // Top Years Section
                    div {
                        div { class: "sidebar-section-title", "Top Years" }
                        if let Some(yr) = sel_yr {
                            if !top_years.iter().any(|(y, _)| *y == yr) {
                                div {
                                    class: "sidebar-item active",
                                    onclick: move |_| selected_year.set(None),
                                    span { "📅 {yr} (active)" }
                                    span { class: "sidebar-badge", "✕" }
                                }
                            }
                        }
                        for (yr, cnt) in top_years {
                            div {
                                class: if *selected_year.read() == Some(yr) { "sidebar-item active" } else { "sidebar-item" },
                                onclick: move |_| {
                                    if *selected_year.read() == Some(yr) {
                                        selected_year.set(None);
                                    } else {
                                        selected_year.set(Some(yr));
                                    }
                                },
                                span { "{yr}" }
                                span { class: "sidebar-badge", "{cnt}" }
                            }
                        }
                    }

                    // Top Authors Section
                    div {
                        div { class: "sidebar-section-title", "Top Authors" }
                        if let Some(ref auth) = sel_auth {
                            if !top_authors.iter().any(|(a, _)| {
                                let parsed_a = Author::parse(a);
                                author_matches_selection(&parsed_a, auth)
                            }) {
                                div {
                                    class: "sidebar-item active",
                                    onclick: move |_| selected_author.set(None),
                                    span {
                                        title: "{auth}",
                                        "👤 {auth} (active)"
                                    }
                                    span { class: "sidebar-badge", "✕" }
                                }
                            }
                        }
                        for (auth, cnt) in top_authors {
                            {
                                let is_auth_active = selected_author
                                    .read()
                                    .as_ref()
                                    .map(|sel| {
                                        let parsed_a = Author::parse(&auth);
                                        author_matches_selection(&parsed_a, sel)
                                    })
                                    .unwrap_or(false);
                                rsx! {
                                    div {
                                        key: "{auth}",
                                        class: if is_auth_active { "sidebar-item active" } else { "sidebar-item" },
                                        onclick: {
                                            let auth = auth.clone();
                                            move |_| {
                                                let cur_opt = selected_author.read().clone();
                                                if let Some(ref cur) = cur_opt {
                                                    let parsed = Author::parse(&auth);
                                                    if author_matches_selection(&parsed, cur) {
                                                        selected_author.set(None);
                                                        return;
                                                    }
                                                }
                                                selected_author.set(Some(auth.clone()));
                                            }
                                        },
                                        span { title: "{auth}", "{auth}" }
                                        span { class: "sidebar-badge", "{cnt}" }
                                    }
                                }
                            }
                        }
                    }

                    // Top Venues Section
                    div {
                        div { class: "sidebar-section-title", "Top Venues" }
                        if let Some(ref ven) = sel_ven {
                            if !top_venues.iter().any(|(v, _)| v == ven) {
                                div {
                                    class: "sidebar-item active",
                                    onclick: move |_| selected_venue.set(None),
                                    span {
                                        title: "{ven}",
                                        "🏛 {ven} (active)"
                                    }
                                    span { class: "sidebar-badge", "✕" }
                                }
                            }
                        }
                        for (ven, cnt) in top_venues {
                            div {
                                key: "{ven}",
                                class: if selected_venue.read().as_ref() == Some(&ven) { "sidebar-item active" } else { "sidebar-item" },
                                onclick: {
                                    let ven = ven.clone();
                                    move |_| {
                                        if selected_venue.read().as_ref() == Some(&ven) {
                                            selected_venue.set(None);
                                        } else {
                                            selected_venue.set(Some(ven.clone()));
                                        }
                                    }
                                },
                                span {
                                    title: "{ven}",
                                    "{ven}"
                                }
                                span { class: "sidebar-badge", "{cnt}" }
                            }
                        }
                    }
                }

                // Resizer Splitter between Sidebar and Content
                div {
                    class: if is_sidebar_resizing { "panel-resizer active" } else { "panel-resizer" },
                    title: "Drag to resize sidebar (Double-click to reset)",
                    onmousedown: move |e: MouseEvent| {
                        e.stop_propagation();
                        e.prevent_default();
                        let coords = e.client_coordinates();
                        active_resize.set(Some(ActiveResize::Sidebar {
                            start_x: coords.x,
                            start_width: *sidebar_width.read(),
                        }));
                    },
                    ondoubleclick: move |e: MouseEvent| {
                        e.stop_propagation();
                        sidebar_width.set(DEFAULT_SIDEBAR_WIDTH);
                    },
                }

                // Central Main Documents Content
                main { class: "app-content",
                    if *view_mode.read() == ViewMode::Table {
                        div { class: "table-container",
                            table {
                                class: "doc-table",
                                style: "{table_style}",
                                thead {
                                    tr {
                                        th {
                                            class: "col-title",
                                            style: "{th_title_style}",
                                            onclick: move |_| toggle_column_sort(sort_state, SortColumn::Title),
                                            span { class: "th-label", "Title{title_sort_icon}" }
                                            span {
                                                class: "col-resizer",
                                                title: "Drag to resize (Double-click to reset)",
                                                onmousedown: move |e: MouseEvent| {
                                                    e.stop_propagation();
                                                    e.prevent_default();
                                                    let coords = e.client_coordinates();
                                                    active_resize.set(Some(ActiveResize::Column {
                                                        col: ResizableColumn::Title,
                                                        start_x: coords.x,
                                                        start_width: *col_title_width.read(),
                                                    }));
                                                },
                                                ondoubleclick: move |e: MouseEvent| {
                                                    e.stop_propagation();
                                                    col_title_width.set(DEFAULT_TITLE_WIDTH);
                                                },
                                            }
                                        }
                                        th {
                                            class: "col-authors",
                                            style: "{th_authors_style}",
                                            onclick: move |_| toggle_column_sort(sort_state, SortColumn::Authors),
                                            span { class: "th-label", "Authors{authors_sort_icon}" }
                                            span {
                                                class: "col-resizer",
                                                title: "Drag to resize (Double-click to reset)",
                                                onmousedown: move |e: MouseEvent| {
                                                    e.stop_propagation();
                                                    e.prevent_default();
                                                    let coords = e.client_coordinates();
                                                    active_resize.set(Some(ActiveResize::Column {
                                                        col: ResizableColumn::Authors,
                                                        start_x: coords.x,
                                                        start_width: *col_authors_width.read(),
                                                    }));
                                                },
                                                ondoubleclick: move |e: MouseEvent| {
                                                    e.stop_propagation();
                                                    col_authors_width.set(DEFAULT_AUTHORS_WIDTH);
                                                },
                                            }
                                        }
                                        th {
                                            class: "col-year",
                                            style: "{th_year_style}",
                                            onclick: move |_| toggle_column_sort(sort_state, SortColumn::Year),
                                            span { class: "th-label", "Year{year_sort_icon}" }
                                            span {
                                                class: "col-resizer",
                                                title: "Drag to resize (Double-click to reset)",
                                                onmousedown: move |e: MouseEvent| {
                                                    e.stop_propagation();
                                                    e.prevent_default();
                                                    let coords = e.client_coordinates();
                                                    active_resize.set(Some(ActiveResize::Column {
                                                        col: ResizableColumn::Year,
                                                        start_x: coords.x,
                                                        start_width: *col_year_width.read(),
                                                    }));
                                                },
                                                ondoubleclick: move |e: MouseEvent| {
                                                    e.stop_propagation();
                                                    col_year_width.set(DEFAULT_YEAR_WIDTH);
                                                },
                                            }
                                        }
                                        th {
                                            class: "col-venue",
                                            style: "{th_venue_style}",
                                            onclick: move |_| toggle_column_sort(sort_state, SortColumn::Venue),
                                            span { class: "th-label", "Venue{venue_sort_icon}" }
                                        }
                                    }
                                }
                                tbody {
                                    if table_top_spacer > 0.0 {
                                        tr {
                                            key: "table-spacer-top",
                                            class: "virtual-spacer-row",
                                            style: "height: {table_top_spacer:.1}px; line-height: 0; font-size: 0; border: none;",
                                            td {
                                                colspan: "4",
                                                class: "virtual-spacer-cell",
                                                style: "height: {table_top_spacer:.1}px; line-height: 0; font-size: 0; padding: 0; border: none;",
                                            }
                                        }
                                    }
                                    for doc in visible_table_docs.iter() {
                                        tr {
                                            key: "{doc.id}",
                                            class: if selected_id.read().as_ref() == Some(&doc.id) { "selected" } else { "" },
                                            onclick: {
                                                let doc_id = doc.id.clone();
                                                move |_| {
                                                    selected_id.set(Some(doc_id.clone()));
                                                }
                                            },
                                            ondoubleclick: {
                                                let doc_open = doc.clone();
                                                move |_| {
                                                    if let Err(e) = doc_open.open_in_system_viewer() {
                                                        notification.set(Some(format!("Error opening PDF: {e}")));
                                                    } else {
                                                        notification.set(Some(format!("Opened {}", doc_open.file_name)));
                                                    }
                                                }
                                            },
                                            oncontextmenu: {
                                                let doc_id = doc.id.clone();
                                                move |e: MouseEvent| {
                                                    e.prevent_default();
                                                    e.stop_propagation();
                                                    let coords = e.client_coordinates();
                                                    selected_id.set(Some(doc_id.clone()));
                                                    context_menu.set(Some(ContextMenuState {
                                                        x: coords.x,
                                                        y: coords.y,
                                                        doc_id: doc_id.clone(),
                                                    }));
                                                }
                                            },
                                            td { class: "doc-title-cell",
                                                {render_formatted_title(&doc.title)}
                                                if doc.has_duplicates() {
                                                    span { class: "badge badge-duplicate", style: "margin-left: 6px; font-size: 10.5px;",
                                                        "{doc.duplicate_count()} dupes"
                                                    }
                                                }
                                            }
                                            td { class: "doc-authors-cell",
                                                div { class: "author-bubbles-container",
                                                    for author in doc.authors.iter() {
                                                        {
                                                            let bubble_text = format_author_bubble(author);
                                                            let filter_key = author.to_bibtex_author();
                                                            let is_auth_active = selected_author
                                                                .read()
                                                                .as_ref()
                                                                .map(|sel| author_matches_selection(author, sel))
                                                                .unwrap_or(false);
                                                            let a_clone = author.clone();
                                                            rsx! {
                                                                span {
                                                                    key: "{filter_key}",
                                                                    class: if is_auth_active { "author-bubble active" } else { "author-bubble" },
                                                                    title: "Filter library by author: {filter_key}",
                                                                    onclick: {
                                                                        let fk = filter_key.clone();
                                                                        let a_for_click = a_clone.clone();
                                                                        move |e: MouseEvent| {
                                                                            e.stop_propagation();
                                                                            let cur_opt = selected_author.read().clone();
                                                                            if let Some(ref cur) = cur_opt {
                                                                                if author_matches_selection(&a_for_click, cur) {
                                                                                    selected_author.set(None);
                                                                                    return;
                                                                                }
                                                                            }
                                                                            selected_author.set(Some(fk.clone()));
                                                                        }
                                                                    },
                                                                    "{bubble_text}"
                                                                }
                                                            }
                                                        }
                                                    }
                                                }
                                            }
                                            td { class: "doc-year-cell",
                                                if let Some(yr) = doc.year {
                                                    span {
                                                        class: if *selected_year.read() == Some(yr) { "badge badge-year active" } else { "badge badge-year" },
                                                        title: "Filter library by year {yr}",
                                                        onclick: move |e: MouseEvent| {
                                                            e.stop_propagation();
                                                            if *selected_year.read() == Some(yr) {
                                                                selected_year.set(None);
                                                            } else {
                                                                selected_year.set(Some(yr));
                                                            }
                                                        },
                                                        "{yr}"
                                                    }
                                                }
                                            }
                                            td { class: "doc-venue-cell",
                                                if let Some(v_disp) = doc.venue_display() {
                                                    {
                                                        let v_clone = v_disp.clone();
                                                        let is_ven_active = selected_venue.read().as_ref().map(|sel| {
                                                            &v_disp == sel
                                                                || doc.venue.as_deref() == Some(sel)
                                                                || doc.venue_short.as_deref() == Some(sel)
                                                        }).unwrap_or(false);
                                                        rsx! {
                                                            span {
                                                                class: if is_ven_active { "venue-badge active" } else { "venue-badge" },
                                                                title: "Filter by venue: {v_disp}",
                                                                style: "cursor: pointer;",
                                                                onclick: move |e: MouseEvent| {
                                                                    e.stop_propagation();
                                                                    if is_ven_active {
                                                                        selected_venue.set(None);
                                                                    } else {
                                                                        selected_venue.set(Some(v_clone.clone()));
                                                                    }
                                                                },
                                                                "{v_disp}"
                                                            }
                                                        }
                                                    }
                                                }
                                            }
                                        }
                                    }
                                    if table_bottom_spacer > 0.0 {
                                        tr {
                                            key: "table-spacer-bottom",
                                            class: "virtual-spacer-row",
                                            style: "height: {table_bottom_spacer:.1}px; line-height: 0; font-size: 0; border: none;",
                                            td {
                                                colspan: "4",
                                                class: "virtual-spacer-cell",
                                                style: "height: {table_bottom_spacer:.1}px; line-height: 0; font-size: 0; padding: 0; border: none;",
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    } else if *view_mode.read() == ViewMode::Stacked {
                        // Stacked Cards View
                        div { class: "stacked-list",
                            if card_top_spacer > 0.0 {
                                div {
                                    key: "card-spacer-top",
                                    class: "virtual-spacer-card",
                                    style: "height: {card_top_spacer:.1}px; flex-shrink: 0;",
                                }
                            }
                            for doc in visible_card_docs.iter() {
                                div {
                                    key: "{doc.id}",
                                    class: if selected_id.read().as_ref() == Some(&doc.id) { "stacked-card selected" } else { "stacked-card" },
                                    onclick: {
                                        let doc_id = doc.id.clone();
                                        move |_| selected_id.set(Some(doc_id.clone()))
                                    },
                                    ondoubleclick: {
                                        let doc_open = doc.clone();
                                        move |_| {
                                            if let Err(e) = doc_open.open_in_system_viewer() {
                                                notification.set(Some(format!("Error opening PDF: {e}")));
                                            } else {
                                                notification.set(Some(format!("Opened {}", doc_open.file_name)));
                                            }
                                        }
                                    },
                                    oncontextmenu: {
                                        let doc_id = doc.id.clone();
                                        move |e: MouseEvent| {
                                            e.prevent_default();
                                            e.stop_propagation();
                                            let coords = e.client_coordinates();
                                            selected_id.set(Some(doc_id.clone()));
                                            context_menu.set(Some(ContextMenuState {
                                                x: coords.x,
                                                y: coords.y,
                                                doc_id: doc_id.clone(),
                                            }));
                                        }
                                    },
                                    div { class: "card-title",
                                        {render_formatted_title(&doc.title)}
                                        if doc.has_duplicates() {
                                            span { class: "badge badge-duplicate", style: "margin-left: 6px; font-size: 10.5px;",
                                                "{doc.duplicate_count()} dupes"
                                            }
                                        }
                                        div { style: "margin-left: auto; display: flex; gap: 4px; align-items: center;",
                                            if doc.is_enriched() {
                                                span { class: "badge badge-enriched", "⚡ Enriched" }
                                            } else {
                                                span { class: "badge badge-unprocessed", "📄 Raw PDF" }
                                            }
                                            if let Some(ref aid) = doc.arxiv_id {
                                                span { class: "badge badge-arxiv", "arXiv:{aid}" }
                                            } else if doc.doi.is_some() {
                                                span { class: "badge badge-doi", "DOI" }
                                            }
                                            if let Some(yr) = doc.year {
                                                span {
                                                    class: if *selected_year.read() == Some(yr) { "badge badge-year active" } else { "badge badge-year" },
                                                    title: "Filter library by year {yr}",
                                                    onclick: move |e: MouseEvent| {
                                                        e.stop_propagation();
                                                        if *selected_year.read() == Some(yr) {
                                                            selected_year.set(None);
                                                        } else {
                                                            selected_year.set(Some(yr));
                                                        }
                                                    },
                                                    "{yr}"
                                                }
                                            }
                                        }
                                    }
                                    div { class: "card-meta",
                                        div { class: "author-bubbles-container", style: "display: inline-flex; margin-right: 6px;",
                                            for author in doc.authors.iter() {
                                                {
                                                    let bubble_text = format_author_bubble(author);
                                                    let filter_key = author.to_bibtex_author();
                                                    let is_auth_active = selected_author
                                                        .read()
                                                        .as_ref()
                                                        .map(|sel| author_matches_selection(author, sel))
                                                        .unwrap_or(false);
                                                    let a_clone = author.clone();
                                                    rsx! {
                                                        span {
                                                            key: "{filter_key}",
                                                            class: if is_auth_active { "author-bubble active" } else { "author-bubble" },
                                                            title: "Filter library by author: {filter_key}",
                                                            onclick: {
                                                                let fk = filter_key.clone();
                                                                let a_for_click = a_clone.clone();
                                                                move |e: MouseEvent| {
                                                                    e.stop_propagation();
                                                                    let cur_opt = selected_author.read().clone();
                                                                    if let Some(ref cur) = cur_opt {
                                                                        if author_matches_selection(&a_for_click, cur) {
                                                                            selected_author.set(None);
                                                                            return;
                                                                        }
                                                                    }
                                                                    selected_author.set(Some(fk.clone()));
                                                                }
                                                            },
                                                            "{bubble_text}"
                                                        }
                                                    }
                                                }
                                            }
                                        }
                                        span { "•" }
                                        span { "{doc.file_name} ({doc.file_size_bytes as f64 / 1_048_576.0:.1} MB)" }
                                        if let Some(ref v) = doc.venue_display() {
                                            {
                                                let v_clone = v.clone();
                                                let is_ven_active = selected_venue.read().as_ref().map(|sel| {
                                                    v == sel
                                                        || doc.venue.as_deref() == Some(sel)
                                                        || doc.venue_short.as_deref() == Some(sel)
                                                }).unwrap_or(false);
                                                rsx! {
                                                    span { "•" }
                                                    span {
                                                        style: if is_ven_active { "color: var(--accent); font-weight: 500; cursor: pointer;" } else { "color: var(--text-muted); cursor: pointer;" },
                                                        title: "Filter by venue: {v}",
                                                        onclick: move |e: MouseEvent| {
                                                            e.stop_propagation();
                                                            if is_ven_active {
                                                                selected_venue.set(None);
                                                            } else {
                                                                selected_venue.set(Some(v_clone.clone()));
                                                            }
                                                        },
                                                        "{v}"
                                                    }
                                                }
                                            }
                                        }
                                        if !doc.references.is_empty() {
                                            span { "•" }
                                            span { style: "color: var(--accent); font-weight: 500;", "{doc.references.len()} refs" }
                                        }
                                    }
                                }
                            }
                            if card_bottom_spacer > 0.0 {
                                div {
                                    key: "card-spacer-bottom",
                                    class: "virtual-spacer-card",
                                    style: "height: {card_bottom_spacer:.1}px; flex-shrink: 0;",
                                }
                            }
                        }
                    } else if *view_mode.read() == ViewMode::ReferenceLandscape {
                        // Reference Landscape View (Citation Topology & Literature Discovery)
                        {reference_graph::render_landscape(
                            reference_graph::LandscapeMode::Reference,
                            db.clone(),
                            selected_id,
                            documents,
                            notification,
                        )}
                    } else {
                        // Semantic Landscape View (Full-Text & Abstract Semantic Clusters)
                        {reference_graph::render_landscape(
                            reference_graph::LandscapeMode::Semantic,
                            db.clone(),
                            selected_id,
                            documents,
                            notification,
                        )}
                    }
                }

                // Resizer Splitter between Content and Inspector
                div {
                    class: if is_inspector_resizing { "panel-resizer active" } else { "panel-resizer" },
                    title: "Drag to resize inspector (Double-click to reset)",
                    onmousedown: move |e: MouseEvent| {
                        e.stop_propagation();
                        e.prevent_default();
                        let coords = e.client_coordinates();
                        active_resize.set(Some(ActiveResize::Inspector {
                            start_x: coords.x,
                            start_width: *inspector_width.read(),
                        }));
                    },
                    ondoubleclick: move |e: MouseEvent| {
                        e.stop_propagation();
                        inspector_width.set(DEFAULT_INSPECTOR_WIDTH);
                    },
                }

                // Inspector Panel (Right)
                aside {
                    class: "app-inspector",
                    style: "{inspector_style}",
                    if let Some(ref sel_id) = *selected_id.read() {
                        if sel_id.starts_with("ext:") {
                            {
                                let key = sel_id.trim_start_matches("ext:").to_string();
                                render_external_reference_inspector(
                                    key,
                                    db.clone(),
                                    selected_id,
                                    notification,
                                )
                            }
                        } else if let Some(doc) = selected_doc {
                            {render_metadata_inspector(
                                doc,
                                db.clone(),
                                metadata_engine.clone(),
                                documents,
                                selected_id,
                                notification,
                                status_msg,
                            )}
                        } else {
                            div { style: "margin: auto; text-align: center; color: var(--text-muted); font-size: 13.5px; padding: 40px 20px;",
                                "Select a document to inspect metadata"
                            }
                        }
                    } else {
                        div { style: "margin: auto; text-align: center; color: var(--text-muted); font-size: 13.5px; padding: 40px 20px;",
                            "Select a document to inspect metadata"
                        }
                    }
                }
            }

            // Footer / Status Bar
            footer { class: "app-footer",
                div {
                    if let Some(ref notif) = *notification.read() {
                        span { class: "footer-notification", "✓ {notif}" }
                    } else {
                        span { "{status_msg.read()}" }
                    }
                }
                div {
                    "SQLite Database: ~/.mouse/mouse.db • Dioxus WebKit Desktop"
                }
            }

            // Right-Click Context Menu Popup
            if let Some(cm) = context_menu.read().clone() {
                if let Some(cm_doc) = all_docs.iter().find(|d| d.id == cm.doc_id).cloned() {
                    {
                        render_context_menu(
                            cm.clone(),
                            cm_doc,
                            starred_ids.read().contains(&cm.doc_id),
                            starred_ids,
                            documents,
                            selected_id,
                            context_menu,
                            notification,
                            status_msg,
                            confirm_delete_doc,
                            db.clone(),
                            metadata_engine.clone(),
                        )
                    }
                }
            }

            // "Are You Sure?" Confirmation Dialog for Document Removal
            if let Some(doc_to_remove) = confirm_delete_doc.read().clone() {
                {
                    let doc_id = doc_to_remove.id.clone();
                    let doc_title = doc_to_remove.title.clone();
                    let db = db.clone();
                    rsx! {
                        div {
                            class: "modal-backdrop",
                            onclick: move |_| confirm_delete_doc.set(None),
                            div {
                                class: "modal-dialog",
                                onclick: move |e| e.stop_propagation(),
                                div { class: "modal-header",
                                    div { class: "modal-icon-danger", "⚠️" }
                                    h3 { class: "modal-title", "Remove Document" }
                                    button {
                                        class: "modal-close-btn",
                                        onclick: move |_| confirm_delete_doc.set(None),
                                        "✕"
                                    }
                                }
                                div { class: "modal-body",
                                    p { "Are you sure you want to remove this document from your library?" }
                                    div { class: "modal-doc-highlight",
                                        "{doc_title}"
                                    }
                                    div { class: "modal-note",
                                        "Note: This removes the document and its index from your Mouse database. The original file on disk will not be deleted."
                                    }
                                }
                                div { class: "modal-actions",
                                    button {
                                        class: "btn",
                                        onclick: move |_| confirm_delete_doc.set(None),
                                        "Cancel"
                                    }
                                    button {
                                        class: "btn btn-danger",
                                        onclick: {
                                            let doc_id = doc_id.clone();
                                            let doc_title = doc_title.clone();
                                            let db = db.clone();
                                            move |_| {
                                                confirm_delete_doc.set(None);
                                                match db.delete_document(&doc_id) {
                                                    Ok(true) => {
                                                        documents.write().retain(|d| d.id != doc_id);
                                                        if selected_id.read().as_deref() == Some(&doc_id) {
                                                            selected_id.set(None);
                                                        }
                                                        starred_ids.write().remove(&doc_id);
                                                        notification.set(Some(format!("Removed \"{doc_title}\" from library")));
                                                        status_msg.set(format!("Removed \"{doc_title}\" from database"));
                                                    }
                                                    Ok(false) => {
                                                        notification.set(Some("Document not found in database".into()));
                                                    }
                                                    Err(e) => {
                                                        notification.set(Some(format!("Error removing document: {e}")));
                                                        status_msg.set(format!("Error removing document: {e}"));
                                                    }
                                                }
                                            }
                                        },
                                        "Remove Document"
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use mouse_core::Author;

    #[test]
    fn test_author_matches_selection_same_last_different_first() {
        let auth1 = Author::new("John", "Smith");
        let auth2 = Author::new("Alice", "Smith");
        assert!(!author_matches_selection(&auth1, "Smith, Alice"));
        assert!(!author_matches_selection(&auth2, "Smith, John"));
        assert!(author_matches_selection(&auth1, "Smith, John"));
        assert!(author_matches_selection(&auth2, "Smith, Alice"));
    }

    #[test]
    fn test_author_matches_selection_initials_and_abbrev() {
        let auth = Author::new("Carlos", "da Costa Filho");
        assert!(author_matches_selection(&auth, "da Costa Filho, Carlos"));
        assert!(author_matches_selection(&auth, "da Costa Filho, C."));
        assert!(author_matches_selection(&auth, "da Costa Filho, C"));

        let auth_antonio = Author::new("Antonio", "da Costa Filho");
        assert!(!author_matches_selection(
            &auth_antonio,
            "da Costa Filho, Carlos"
        ));
        assert!(!author_matches_selection(
            &auth_antonio,
            "da Costa Filho, C."
        ));
    }

    #[test]
    fn test_author_matches_selection_single_letter_initials() {
        let auth_y = Author::new("Y.", "Wang");
        let auth_h = Author::new("H.", "Wang");
        assert!(author_matches_selection(&auth_y, "Wang, Y."));
        assert!(!author_matches_selection(&auth_y, "Wang, H."));
        assert!(!author_matches_selection(&auth_h, "Wang, Y."));
        assert!(author_matches_selection(&auth_h, "Wang, H."));
    }

    #[test]
    fn test_author_bubble_formatting() {
        let auth1 = Author::new("Carlos", "da Costa Filho");
        assert_eq!(format_author_bubble(&auth1), "da Costa Filho, C.");

        let auth2 = Author::new("Ashish", "Vaswani");
        assert_eq!(format_author_bubble(&auth2), "Vaswani, A.");

        let auth3 = Author::new("Yoshua", "Bengio");
        assert_eq!(format_author_bubble(&auth3), "Bengio, Y.");
    }

    #[test]
    fn test_search_carneiro() {
        let db = Database::open_default().unwrap();
        let docs = db.get_all_documents().unwrap();
        let carneiro_docs: Vec<_> = docs
            .iter()
            .filter(|d| {
                d.authors
                    .iter()
                    .any(|a| a.last_name.to_lowercase().contains("carneiro"))
            })
            .collect();
        assert_eq!(carneiro_docs.len(), 2);
        for d in &carneiro_docs {
            let item = SearchIndexItem::from_document(d);

            // Test lowercase
            let q1 = ParsedSearchQuery::parse("carneiro");
            assert!(item.matches(&q1));

            // Test capitalized
            let q2 = ParsedSearchQuery::parse("Carneiro");
            assert!(item.matches(&q2));

            // Test author prefix
            let q3 = ParsedSearchQuery::parse("author:carneiro");
            assert!(item.matches(&q3));

            // Test unaccented search for accented terms in title or author
            let q4 = ParsedSearchQuery::parse("sismica");
            if d.title.to_lowercase().contains("sísmica") {
                assert!(item.matches(&q4));
            }
        }
    }
}
