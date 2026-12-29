use crate::crossref::CrossRefClient;
use crate::http_client::{find_env_var, send_with_global_backoff};
use crate::model::Author;
use crate::publisher::normalize_publisher;
use regex::Regex;
use serde::{Deserialize, Serialize};
use serde_json::Value;
use std::path::PathBuf;
use std::sync::{LazyLock, Mutex};
use std::time::{Duration, Instant};

static LAST_OPEN_LIBRARY_REQ: Mutex<Option<Instant>> = Mutex::new(None);
static LAST_GOOGLE_BOOKS_REQ: Mutex<Option<Instant>> = Mutex::new(None);

const OPEN_LIBRARY_MIN_SPACING: Duration = Duration::from_millis(1000);
const GOOGLE_BOOKS_MIN_SPACING: Duration = Duration::from_millis(1000);
const ISBN_API_MAX_RETRIES: usize = 3;

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct BookMetadata {
    pub title: String,
    pub authors: Vec<Author>,
    pub year: Option<i32>,
    pub publication_date: Option<String>,
    pub publisher: Option<String>,
    pub isbn: String,
    pub doi: Option<String>,
    pub abstract_text: Option<String>,
    pub subjects: Vec<String>,
    pub source: String,
}

#[derive(Debug)]
pub enum IsbnError {
    InvalidIsbn(String),
    Network(String),
    Status(u16, String),
    Json(String),
    NotFound,
}

impl std::fmt::Display for IsbnError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            IsbnError::InvalidIsbn(s) => write!(f, "Invalid ISBN: {s}"),
            IsbnError::Network(s) => write!(f, "Network error: {s}"),
            IsbnError::Status(c, s) => write!(f, "Status {c}: {s}"),
            IsbnError::Json(s) => write!(f, "JSON parse error: {s}"),
            IsbnError::NotFound => write!(f, "ISBN metadata not found"),
        }
    }
}

impl std::error::Error for IsbnError {}

impl From<reqwest::Error> for IsbnError {
    fn from(e: reqwest::Error) -> Self {
        IsbnError::Network(e.to_string())
    }
}

/// Validates a clean 10-character ISBN-10 string (9 digits + digit or `'X'`/`'x'`).
pub fn is_valid_isbn10(digits: &str) -> bool {
    let bytes = digits.as_bytes();
    if bytes.len() != 10 {
        return false;
    }
    let mut sum: u32 = 0;
    for (i, &b) in bytes.iter().enumerate() {
        let val = if i < 9 {
            if !b.is_ascii_digit() {
                return false;
            }
            (b - b'0') as u32
        } else if b.is_ascii_digit() {
            (b - b'0') as u32
        } else if b == b'X' || b == b'x' {
            10
        } else {
            return false;
        };
        sum += (10 - i as u32) * val;
    }
    sum % 11 == 0
}

/// Validates a clean 13-digit ISBN-13 string (`978...` or `979...`).
pub fn is_valid_isbn13(digits: &str) -> bool {
    let bytes = digits.as_bytes();
    if bytes.len() != 13 || (!digits.starts_with("978") && !digits.starts_with("979")) {
        return false;
    }
    let mut sum: u32 = 0;
    for (i, &b) in bytes.iter().enumerate() {
        if !b.is_ascii_digit() {
            return false;
        }
        let d = (b - b'0') as u32;
        let weight = if i % 2 == 0 { 1 } else { 3 };
        sum += weight * d;
    }
    sum % 10 == 0
}

/// Converts a valid ISBN-10 into its canonical 13-digit ISBN-13 representation.
pub fn isbn10_to_isbn13(isbn10: &str) -> Option<String> {
    let clean: String = isbn10
        .chars()
        .filter(|c| *c != '-' && !c.is_whitespace())
        .collect();
    if !is_valid_isbn10(&clean) {
        return None;
    }
    let prefix = format!("978{}", &clean[..9]);
    let mut sum: u32 = 0;
    for (i, b) in prefix.bytes().enumerate() {
        let d = (b - b'0') as u32;
        let weight = if i % 2 == 0 { 1 } else { 3 };
        sum += weight * d;
    }
    let check = (10 - (sum % 10)) % 10;
    Some(format!("{prefix}{check}"))
}

/// Normalizes an ISBN-10 or ISBN-13 string (stripping prefixes, hyphens, spaces)
/// and returns its checksum-verified 13-digit ISBN-13 string.
pub fn normalize_isbn(raw: &str) -> Option<String> {
    let trimmed = raw.trim();
    let lower = trimmed.to_lowercase();
    let without_label = [
        "e-isbn-13:",
        "e-isbn-10:",
        "e-isbn:",
        "eisbn:",
        "isbn-13:",
        "isbn-10:",
        "isbn13:",
        "isbn10:",
        "isbn:",
        "e-isbn-13",
        "e-isbn-10",
        "e-isbn",
        "eisbn",
        "isbn-13",
        "isbn-10",
        "isbn13",
        "isbn10",
        "isbn",
    ]
    .iter()
    .find_map(|prefix| {
        if lower.starts_with(prefix) {
            Some(&trimmed[prefix.len()..])
        } else {
            None
        }
    })
    .unwrap_or(trimmed);

    let clean: String = without_label
        .chars()
        .filter(|c| *c != '-' && !c.is_whitespace() && *c != ':')
        .collect();

    if clean.len() == 13 && is_valid_isbn13(&clean) {
        Some(clean)
    } else if clean.len() == 10 && is_valid_isbn10(&clean) {
        isbn10_to_isbn13(&clean)
    } else {
        None
    }
}

/// Extracts and normalizes the best checksum-valid ISBN-13 from front-matter / copyright text.
/// Prefers print ISBN-13 over print ISBN-10 over e-ISBN.
pub fn extract_isbn_from_text(text: &str) -> Option<String> {
    static LABELED_ISBN_RE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(r"(?i)\b(e-?)?isbn(?:-?1[03])?[:\s#]*([0-9][0-9\- ]{8,16}[0-9Xx])\b").unwrap()
    });

    let mut best: Option<(u8, String)> = None;
    for caps in LABELED_ISBN_RE.captures_iter(text) {
        let is_eisbn = caps.get(1).is_some();
        let Some(raw_digits) = caps.get(2).map(|m| m.as_str()) else {
            continue;
        };
        let clean_len = raw_digits
            .chars()
            .filter(|c| *c != '-' && !c.is_whitespace())
            .count();
        let Some(norm) = normalize_isbn(raw_digits) else {
            continue;
        };
        // Priority: 0 = print ISBN-13, 1 = print ISBN-10, 2 = e-ISBN-13, 3 = e-ISBN-10
        let priority = match (is_eisbn, clean_len == 13) {
            (false, true) => 0,
            (false, false) => 1,
            (true, true) => 2,
            (true, false) => 3,
        };
        let replace = best.as_ref().is_none_or(|(p, _)| priority < *p);
        if replace {
            best = Some((priority, norm));
            if priority == 0 {
                break;
            }
        }
    }

    best.map(|(_, isbn)| isbn)
}

/// Extracts and normalizes a checksum-valid ISBN-13 from a filename (e.g. `Author - Title - 0387401229.djvu`).
pub fn extract_isbn_from_filename(file_name: &str) -> Option<String> {
    static FILENAME_ISBN_RE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(r"(?i)(?:^|[^0-9A-Za-z])(97[89][0-9\-]{10,14}|[0-9][0-9\-]{8,12}[0-9Xx])(?:[^0-9A-Za-z]|$)").unwrap()
    });

    let stem = crate::scanner::strip_document_extension(file_name);

    // Check separator-delimited tokens first
    for tok in stem.split(|c: char| c.is_whitespace() || matches!(c, '_' | '(' | ')' | '[' | ']')) {
        let trimmed = tok.trim_matches('-');
        if let Some(norm) = normalize_isbn(trimmed) {
            return Some(norm);
        }
    }

    for caps in FILENAME_ISBN_RE.captures_iter(stem) {
        if let Some(m) = caps.get(1) {
            if let Some(norm) = normalize_isbn(m.as_str()) {
                return Some(norm);
            }
        }
    }

    None
}

pub struct IsbnClient {
    client: reqwest::blocking::Client,
    crossref: CrossRefClient,
    google_books_api_key: Option<String>,
    cache_dir: Option<PathBuf>,
}

impl Default for IsbnClient {
    fn default() -> Self {
        Self::new()
    }
}

fn default_isbn_cache_dir() -> Option<PathBuf> {
    std::env::var_os("HOME")
        .map(PathBuf::from)
        .map(|h| h.join(".mouse").join("cache").join("isbn"))
}

impl IsbnClient {
    pub fn new() -> Self {
        Self::with_cache_dir(default_isbn_cache_dir())
    }

    pub fn with_cache_dir(cache_dir: Option<PathBuf>) -> Self {
        let client = crate::create_blocking_http_client(
            12,
            Some("Mouse/0.1 (https://github.com/cako/mouse; mailto:mouse-app@users.noreply.github.com)"),
        );
        let google_books_api_key = find_env_var(&["GOOGLE_BOOKS_API_KEY"]);
        Self {
            client,
            crossref: CrossRefClient::new(),
            google_books_api_key,
            cache_dir,
        }
    }

    fn read_cache(&self, isbn: &str) -> Option<BookMetadata> {
        let dir = self.cache_dir.as_ref()?;
        let path = dir.join(format!("{isbn}.json"));
        let content = std::fs::read_to_string(path).ok()?;
        serde_json::from_str(&content).ok()
    }

    fn write_cache(&self, meta: &BookMetadata) {
        let Some(dir) = self.cache_dir.as_ref() else {
            return;
        };
        if std::fs::create_dir_all(dir).is_err() {
            return;
        }
        let path = dir.join(format!("{}.json", meta.isbn));
        if let Ok(json) = serde_json::to_string_pretty(meta) {
            let _ = std::fs::write(path, json);
        }
    }

    /// Resolves book metadata by ISBN across local cache, CrossRef ISBN, Open Library, and Google Books.
    pub fn fetch_by_isbn(&self, raw_isbn: &str) -> Result<BookMetadata, IsbnError> {
        let isbn =
            normalize_isbn(raw_isbn).ok_or_else(|| IsbnError::InvalidIsbn(raw_isbn.to_string()))?;

        if let Some(cached) = self.read_cache(&isbn) {
            tracing::debug!("ISBN cache hit for {}", isbn);
            return Ok(cached);
        }

        let mut last_err: Option<IsbnError> = None;

        // 1. CrossRef ISBN filter (best for STEM academic books & DOI resolution)
        match self.crossref.fetch_by_isbn(&isbn) {
            Ok(Some(cr)) if !cr.title.is_empty() && cr.title != "Untitled" => {
                let meta = BookMetadata {
                    title: cr.title,
                    authors: cr.authors,
                    year: cr.year,
                    publication_date: cr.publication_date,
                    publisher: cr.publisher,
                    isbn,
                    doi: cr.doi,
                    abstract_text: cr.abstract_text,
                    subjects: cr.author_keywords,
                    source: "CrossRef (ISBN)".to_string(),
                };
                self.write_cache(&meta);
                return Ok(meta);
            }
            Ok(_) => {}
            Err(e) => {
                tracing::warn!("CrossRef ISBN lookup failed for {}: {:?}", isbn, e);
                last_err = Some(match e {
                    crate::crossref::CrossRefError::Network(s) => IsbnError::Network(s),
                    crate::crossref::CrossRefError::Status(c, s) => IsbnError::Status(c, s),
                    crate::crossref::CrossRefError::Json(s) => IsbnError::Json(s),
                    crate::crossref::CrossRefError::NotFound => IsbnError::NotFound,
                });
            }
        }

        // 2. Open Library Books API (free, keyless, rate-limited to 1 req/s)
        match self.fetch_open_library(&isbn) {
            Ok(Some(ol)) => {
                self.write_cache(&ol);
                return Ok(ol);
            }
            Ok(None) => {}
            Err(e) => {
                tracing::warn!("Open Library ISBN lookup failed for {}: {}", isbn, e);
                last_err = Some(e);
            }
        }

        // 3. Google Books Volumes API (optional GOOGLE_BOOKS_API_KEY, rate-limited to 1 req/s)
        match self.fetch_google_books(&isbn) {
            Ok(Some(gb)) => {
                self.write_cache(&gb);
                return Ok(gb);
            }
            Ok(None) => {}
            Err(e) => {
                tracing::warn!("Google Books ISBN lookup failed for {}: {}", isbn, e);
                last_err = Some(e);
            }
        }

        Err(last_err.unwrap_or(IsbnError::NotFound))
    }

    fn fetch_open_library(&self, isbn: &str) -> Result<Option<BookMetadata>, IsbnError> {
        let url =
            format!("https://openlibrary.org/api/books?bibkeys=ISBN:{isbn}&format=json&jscmd=data");
        let client = self.client.clone();
        let isbn_owned = isbn.to_string();

        crate::run_blocking_safe(move || {
            let resp = send_with_global_backoff(
                "open_library",
                &LAST_OPEN_LIBRARY_REQ,
                OPEN_LIBRARY_MIN_SPACING,
                ISBN_API_MAX_RETRIES,
                || client.get(&url),
            )?;
            let status = resp.status();
            if status.as_u16() == 404 {
                return Ok(None);
            }
            if !status.is_success() {
                let body = resp.text().unwrap_or_default();
                return Err(IsbnError::Status(status.as_u16(), body));
            }
            let body: Value = resp.json().map_err(|e| IsbnError::Json(e.to_string()))?;
            Ok(parse_open_library_response(&body, &isbn_owned))
        })
    }

    fn fetch_google_books(&self, isbn: &str) -> Result<Option<BookMetadata>, IsbnError> {
        let query_val = format!("isbn:{isbn}");
        let client = self.client.clone();
        let isbn_owned = isbn.to_string();
        let api_key = self.google_books_api_key.clone();

        crate::run_blocking_safe(move || {
            let resp = send_with_global_backoff(
                "google_books",
                &LAST_GOOGLE_BOOKS_REQ,
                GOOGLE_BOOKS_MIN_SPACING,
                ISBN_API_MAX_RETRIES,
                || {
                    let mut req = client
                        .get("https://www.googleapis.com/books/v1/volumes")
                        .query(&[("q", query_val.as_str())]);
                    if let Some(ref key) = api_key {
                        req = req.query(&[("key", key.as_str())]);
                    }
                    req
                },
            )?;
            let status = resp.status();
            if status.as_u16() == 404 {
                return Ok(None);
            }
            if !status.is_success() {
                let body = resp.text().unwrap_or_default();
                return Err(IsbnError::Status(status.as_u16(), body));
            }
            let body: Value = resp.json().map_err(|e| IsbnError::Json(e.to_string()))?;
            Ok(parse_google_books_response(&body, &isbn_owned))
        })
    }
}

fn parse_year_from_date_str(s: &str) -> Option<i32> {
    static YEAR_RE: LazyLock<Regex> =
        LazyLock::new(|| Regex::new(r"\b(1[89]\d{2}|20\d{2})\b").unwrap());
    YEAR_RE
        .captures(s)
        .and_then(|c| c.get(1))
        .and_then(|m| m.as_str().parse::<i32>().ok())
}

pub(crate) fn parse_open_library_response(body: &Value, isbn: &str) -> Option<BookMetadata> {
    let key = format!("ISBN:{isbn}");
    let entry = body.get(&key)?;
    let raw_title = entry.get("title").and_then(|v| v.as_str())?.trim();
    if raw_title.is_empty() {
        return None;
    }
    let subtitle = entry
        .get("subtitle")
        .and_then(|v| v.as_str())
        .map(str::trim)
        .filter(|s| !s.is_empty());
    let title = match subtitle {
        Some(sub) => format!("{raw_title}: {sub}"),
        None => raw_title.to_string(),
    };

    let authors = entry
        .get("authors")
        .and_then(|v| v.as_array())
        .map(|arr| {
            arr.iter()
                .filter_map(|a| a.get("name").and_then(|n| n.as_str()))
                .map(Author::parse)
                .filter(|a| a.is_plausible())
                .collect::<Vec<_>>()
        })
        .unwrap_or_default();

    let pub_date = entry
        .get("publish_date")
        .and_then(|v| v.as_str())
        .map(|s| s.trim().to_string())
        .filter(|s| !s.is_empty());
    let year = pub_date.as_deref().and_then(parse_year_from_date_str);

    let publisher = entry
        .get("publishers")
        .and_then(|v| v.as_array())
        .and_then(|arr| arr.first())
        .and_then(|p| p.get("name").and_then(|n| n.as_str()))
        .map(|p| normalize_publisher(p.trim()))
        .filter(|p| !p.is_empty());

    let subjects = entry
        .get("subjects")
        .and_then(|v| v.as_array())
        .map(|arr| {
            arr.iter()
                .filter_map(|s| s.get("name").and_then(|n| n.as_str()))
                .map(|s| s.trim().to_string())
                .filter(|s| !s.is_empty())
                .take(10)
                .collect::<Vec<_>>()
        })
        .unwrap_or_default();

    let abstract_text = entry
        .get("notes")
        .and_then(|v| v.as_str())
        .or_else(|| {
            entry
                .get("excerpts")
                .and_then(|v| v.as_array())
                .and_then(|a| a.first())
                .and_then(|e| e.get("text").and_then(|t| t.as_str()))
        })
        .map(|s| s.trim().to_string())
        .filter(|s| !s.is_empty());

    Some(BookMetadata {
        title,
        authors,
        year,
        publication_date: pub_date,
        publisher,
        isbn: isbn.to_string(),
        doi: None,
        abstract_text,
        subjects,
        source: "Open Library".to_string(),
    })
}

pub(crate) fn parse_google_books_response(body: &Value, isbn: &str) -> Option<BookMetadata> {
    let info = body
        .get("items")
        .and_then(|v| v.as_array())
        .and_then(|arr| arr.first())
        .and_then(|item| item.get("volumeInfo"))?;

    let raw_title = info.get("title").and_then(|v| v.as_str())?.trim();
    if raw_title.is_empty() {
        return None;
    }
    let subtitle = info
        .get("subtitle")
        .and_then(|v| v.as_str())
        .map(str::trim)
        .filter(|s| !s.is_empty());
    let title = match subtitle {
        Some(sub) => format!("{raw_title}: {sub}"),
        None => raw_title.to_string(),
    };

    let authors = info
        .get("authors")
        .and_then(|v| v.as_array())
        .map(|arr| {
            arr.iter()
                .filter_map(|a| a.as_str())
                .map(Author::parse)
                .filter(|a| a.is_plausible())
                .collect::<Vec<_>>()
        })
        .unwrap_or_default();

    let pub_date = info
        .get("publishedDate")
        .and_then(|v| v.as_str())
        .map(|s| s.trim().to_string())
        .filter(|s| !s.is_empty());
    let year = pub_date.as_deref().and_then(parse_year_from_date_str);

    let publisher = info
        .get("publisher")
        .and_then(|v| v.as_str())
        .map(|p| normalize_publisher(p.trim()))
        .filter(|p| !p.is_empty());

    let subjects = info
        .get("categories")
        .and_then(|v| v.as_array())
        .map(|arr| {
            arr.iter()
                .filter_map(|s| s.as_str())
                .map(|s| s.trim().to_string())
                .filter(|s| !s.is_empty())
                .take(10)
                .collect::<Vec<_>>()
        })
        .unwrap_or_default();

    let abstract_text = info
        .get("description")
        .and_then(|v| v.as_str())
        .map(|s| s.trim().to_string())
        .filter(|s| !s.is_empty());

    Some(BookMetadata {
        title,
        authors,
        year,
        publication_date: pub_date,
        publisher,
        isbn: isbn.to_string(),
        doi: None,
        abstract_text,
        subjects,
        source: "Google Books".to_string(),
    })
}

#[cfg(test)]
mod tests;
