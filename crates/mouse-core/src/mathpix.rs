//! Mathpix OCR API v3 client for converting PDFs to Mathpix Markdown (`.mmd`).
//!
//! Respects Mouse's cost-minimization policy: always prefer free arXiv `.tex` sources
//! before submitting a PDF to Mathpix. Tracks monthly page quota usage in
//! `~/.mouse/mathpix_usage.json` and enforces the per-minute rate limit globally
//! across Mouse processes via [`crate::http_client::send_with_global_backoff`].

use std::path::{Path, PathBuf};
use std::sync::{LazyLock, Mutex};
use std::time::{Duration, Instant};

use chrono::Utc;
use serde::{Deserialize, Serialize};
use thiserror::Error;

use crate::http_client::{create_blocking_http_client, find_env_var, send_with_global_backoff};

/// Default Mathpix base URL (US region). Override with `MATHPIX_BASE_URL` (e.g. EU endpoint).
pub const DEFAULT_MATHPIX_BASE_URL: &str = "https://api.mathpix.com";

/// Default free-tier per-minute request rate limit.
pub const DEFAULT_MATHPIX_RATE_LIMIT_PER_MIN: u64 = 200;

/// Default free-tier monthly page limit.
pub const DEFAULT_MATHPIX_MONTHLY_PAGE_LIMIT: u64 = 20_000;

const DEFAULT_POLL_INTERVAL_MS: u64 = 2_000;
const DEFAULT_MAX_POLL_ATTEMPTS: usize = 180; // ~6 minutes at 2s interval
const DEFAULT_MAX_RETRIES: usize = 4;

static MATHPIX_LAST_REQ: LazyLock<Mutex<Option<Instant>>> = LazyLock::new(|| Mutex::new(None));

/// Mathpix API credentials (`app_id` + `app_key`).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct MathpixCredentials {
    pub app_id: String,
    pub app_key: String,
}

/// Errors returned by [`MathpixClient`].
#[derive(Debug, Error)]
pub enum MathpixError {
    #[error("Missing Mathpix credentials: set MATHPIX_APP_ID and MATHPIX_APP_KEY in environment, keyring, or .env")]
    MissingCredentials,

    #[error("Mathpix monthly page quota exceeded ({used}/{limit} used, need {needed} more pages for {month})")]
    MonthlyQuotaExceeded {
        month: String,
        used: u64,
        limit: u64,
        needed: u64,
    },

    #[error("Mathpix only supports PDF files, got '{0}'")]
    UnsupportedFormat(String),

    #[error("Failed to read PDF '{path}': {message}")]
    FileRead { path: String, message: String },

    #[error("HTTP request to Mathpix failed: {0}")]
    Network(#[from] reqwest::Error),

    #[error("Mathpix API error (HTTP {status}): {message}")]
    ApiError { status: u16, message: String },

    #[error("Mathpix PDF processing failed: {0}")]
    ProcessingFailed(String),

    #[error("Mathpix PDF processing timed out after {attempts} poll attempts (pdf_id={pdf_id})")]
    Timeout { pdf_id: String, attempts: usize },

    #[error("Failed to persist Mathpix usage/cache: {0}")]
    Io(#[from] std::io::Error),
}

/// Result of converting a PDF with Mathpix.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct MathpixPdfResult {
    pub pdf_id: String,
    pub mmd: String,
    pub num_pages: u64,
    pub cached: bool,
}

/// Persisted monthly page usage counter (`~/.mouse/mathpix_usage.json`).
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct MathpixUsage {
    /// Calendar month in UTC (`YYYY-MM`).
    pub month: String,
    /// Number of pages consumed in `month`.
    pub pages_used: u64,
    /// Configured monthly page limit.
    pub page_limit: u64,
}

impl MathpixUsage {
    /// Current UTC month formatted as `YYYY-MM`.
    pub fn current_month() -> String {
        Utc::now().format("%Y-%m").to_string()
    }

    pub fn new(page_limit: u64) -> Self {
        Self {
            month: Self::current_month(),
            pages_used: 0,
            page_limit,
        }
    }

    /// Loads usage state from `path`, resetting `pages_used` to 0 if the UTC month rolled over.
    pub fn load_from(path: &Path, page_limit: u64) -> Self {
        let now_month = Self::current_month();
        let Ok(raw) = std::fs::read_to_string(path) else {
            return Self {
                month: now_month,
                pages_used: 0,
                page_limit,
            };
        };
        let mut usage: Self = match serde_json::from_str(&raw) {
            Ok(u) => u,
            Err(_) => {
                return Self {
                    month: now_month,
                    pages_used: 0,
                    page_limit,
                };
            }
        };
        if usage.month != now_month {
            usage.month = now_month;
            usage.pages_used = 0;
        }
        usage.page_limit = page_limit;
        usage
    }

    /// Saves usage state atomically to `path`.
    pub fn save_to(&self, path: &Path) -> std::io::Result<()> {
        if let Some(parent) = path.parent() {
            std::fs::create_dir_all(parent)?;
        }
        let json = serde_json::to_string_pretty(self)
            .map_err(|e| std::io::Error::new(std::io::ErrorKind::InvalidData, e))?;
        let tmp = path.with_extension("json.tmp");
        std::fs::write(&tmp, format!("{json}\n"))?;
        std::fs::rename(&tmp, path)?;
        Ok(())
    }

    /// Remaining pages available this month.
    pub fn remaining_pages(&self) -> u64 {
        self.page_limit.saturating_sub(self.pages_used)
    }

    /// Returns `Ok(())` if `needed` pages fit within the monthly limit.
    pub fn check_quota(&self, needed: u64) -> Result<(), MathpixError> {
        if self.pages_used.saturating_add(needed) > self.page_limit {
            return Err(MathpixError::MonthlyQuotaExceeded {
                month: self.month.clone(),
                used: self.pages_used,
                limit: self.page_limit,
                needed,
            });
        }
        Ok(())
    }

    /// Adds `pages` to `pages_used`.
    pub fn record_pages(&mut self, pages: u64) {
        self.pages_used = self.pages_used.saturating_add(pages);
    }
}

/// Default path for persisted Mathpix monthly usage (`~/.mouse/mathpix_usage.json`).
pub fn default_mathpix_usage_path() -> PathBuf {
    if let Some(override_path) = std::env::var_os("MOUSE_MATHPIX_USAGE_PATH") {
        if !override_path.is_empty() {
            return PathBuf::from(override_path);
        }
    }
    if let Some(home) = std::env::var_os("HOME").or_else(|| std::env::var_os("USERPROFILE")) {
        PathBuf::from(home)
            .join(".mouse")
            .join("mathpix_usage.json")
    } else {
        PathBuf::from(".mouse").join("mathpix_usage.json")
    }
}

/// Default cache directory for Mathpix `.mmd` outputs (`~/.mouse/cache/mathpix`).
pub fn default_mathpix_cache_dir() -> PathBuf {
    if let Some(home) = std::env::var_os("HOME").or_else(|| std::env::var_os("USERPROFILE")) {
        PathBuf::from(home)
            .join(".mouse")
            .join("cache")
            .join("mathpix")
    } else {
        PathBuf::from(".mouse").join("cache").join("mathpix")
    }
}

/// Reads the configured per-minute rate limit from `MATHPIX_RATE_LIMIT_PER_MIN` or defaults to 200.
pub fn configured_rate_limit_per_min() -> u64 {
    find_env_var(&["MATHPIX_RATE_LIMIT_PER_MIN"])
        .and_then(|v| v.parse::<u64>().ok())
        .filter(|&v| v > 0)
        .unwrap_or(DEFAULT_MATHPIX_RATE_LIMIT_PER_MIN)
}

/// Reads the configured monthly page limit from `MATHPIX_MONTHLY_PAGE_LIMIT` or defaults to 20,000.
pub fn configured_monthly_page_limit() -> u64 {
    find_env_var(&["MATHPIX_MONTHLY_PAGE_LIMIT"])
        .and_then(|v| v.parse::<u64>().ok())
        .filter(|&v| v > 0)
        .unwrap_or(DEFAULT_MATHPIX_MONTHLY_PAGE_LIMIT)
}

/// Minimum spacing between Mathpix requests for a given requests-per-minute limit.
pub fn min_spacing_for_rpm(rpm: u64) -> Duration {
    let safe_rpm = rpm.max(1);
    let ms = (60_000u64 + safe_rpm - 1) / safe_rpm;
    Duration::from_millis(ms)
}

/// Resolves Mathpix credentials from process env, OS keyring (when enabled), or `.env` files.
pub fn find_mathpix_credentials() -> Option<MathpixCredentials> {
    let mut app_id = std::env::var("MATHPIX_APP_ID")
        .ok()
        .map(|s| s.trim().to_string())
        .filter(|s| !s.is_empty());
    let mut app_key = std::env::var("MATHPIX_APP_KEY")
        .ok()
        .map(|s| s.trim().to_string())
        .filter(|s| !s.is_empty());

    #[cfg(feature = "keyring")]
    {
        if app_id.is_none() {
            app_id = crate::keyring::read_keyring_mathpix_app_id();
        }
        if app_key.is_none() {
            app_key = crate::keyring::read_keyring_mathpix_app_key();
        }
    }

    if app_id.is_none() {
        app_id = crate::http_client::find_env_var_in_dotenv(&["MATHPIX_APP_ID"]);
    }
    if app_key.is_none() {
        app_key = crate::http_client::find_env_var_in_dotenv(&["MATHPIX_APP_KEY"]);
    }

    match (app_id, app_key) {
        (Some(app_id), Some(app_key)) => Some(MathpixCredentials { app_id, app_key }),
        _ => None,
    }
}

/// Returns the current monthly usage snapshot using the default usage path and configured limit.
pub fn current_mathpix_usage() -> MathpixUsage {
    MathpixUsage::load_from(
        &default_mathpix_usage_path(),
        configured_monthly_page_limit(),
    )
}

/// Result of scanning a PDF locally to identify pages that contain mathematical equations.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct MathPageScan {
    pub total_pages: usize,
    /// 1-based sorted, deduplicated page numbers containing math signals.
    pub math_pages: Vec<usize>,
}

impl MathPageScan {
    /// Formats `math_pages` into a compact Mathpix `page_ranges` string (e.g. `"1-3,5,7-8"`).
    pub fn format_page_ranges(&self) -> Option<String> {
        format_page_ranges(&self.math_pages)
    }
}

/// Formats a slice of 1-based page numbers into a compact range string (e.g. `"1-3,5,7-8"`).
pub fn format_page_ranges(pages: &[usize]) -> Option<String> {
    let mut sorted: Vec<usize> = pages.iter().copied().filter(|&p| p >= 1).collect();
    if sorted.is_empty() {
        return None;
    }
    sorted.sort_unstable();
    sorted.dedup();

    let mut ranges: Vec<String> = Vec::new();
    let mut start = sorted[0];
    let mut end = sorted[0];
    for &p in &sorted[1..] {
        if p == end + 1 {
            end = p;
        } else {
            ranges.push(if start == end {
                start.to_string()
            } else {
                format!("{start}-{end}")
            });
            start = p;
            end = p;
        }
    }
    ranges.push(if start == end {
        start.to_string()
    } else {
        format!("{start}-{end}")
    });
    Some(ranges.join(","))
}

fn is_math_font_name(font_name: &str) -> bool {
    let upper = font_name.to_ascii_uppercase();
    const MATH_FONT_TOKENS: &[&str] = &[
        "CMMI",
        "CMSY",
        "CMEX",
        "MSAM",
        "MSBM",
        "MT2",
        "MTSYN",
        "MTEX",
        "STIX",
        "EULER",
        "CAMBRIAMATH",
        "LATINMODERNMATH",
        "SYMBOLMT",
        "MATHJAX",
        "EUCLIDMATH",
        "TXSY",
        "PXSY",
    ];
    MATH_FONT_TOKENS.iter().any(|tok| upper.contains(tok))
}

fn is_math_or_greek_char(c: char) -> bool {
    matches!(
        c,
        '±' | '×'
            | '÷'
            | '¬'
            | '∂'
            | '∇'
            | '∑'
            | '∫'
            | '∏'
            | '√'
            | '∞'
            | '≤'
            | '≥'
            | '≠'
            | '≈'
            | '≡'
            | '∈'
            | '∉'
            | '⊂'
            | '⊃'
            | '∪'
            | '∩'
            | '→'
            | '⇒'
            | '⇔'
            | '∝'
            | '∥'
            | '⊥'
            | '\u{0391}'..='\u{03C9}'
            | '\u{03D0}'..='\u{03D6}'
            | '\u{2200}'..='\u{22FF}'
            | '\u{27C0}'..='\u{27EF}'
            | '\u{2900}'..='\u{297F}'
            | '\u{2A00}'..='\u{2AFF}'
    )
}

/// Returns `true` if a page's extracted text or embedded font names indicate mathematical equations.
pub fn page_has_math_signals(text: &str, font_names: &[String]) -> bool {
    if font_names.iter().any(|f| is_math_font_name(f)) {
        return true;
    }

    let mut math_chars = 0usize;
    let mut pua_chars = 0usize;
    let mut equals_count = 0usize;
    for c in text.chars() {
        if is_math_or_greek_char(c) {
            math_chars += 1;
        } else if ('\u{E000}'..='\u{F8FF}').contains(&c) {
            pua_chars += 1;
        } else if c == '=' {
            equals_count += 1;
        }
    }

    if math_chars >= 3 || pua_chars >= 2 {
        return true;
    }

    if equals_count >= 2 {
        let has_eq_number = text.lines().any(|line| {
            let t = line.trim();
            t.ends_with(')')
                && t.rfind('(').is_some_and(|idx| {
                    let inside = &t[idx + 1..t.len() - 1];
                    !inside.is_empty()
                        && inside.len() <= 6
                        && inside
                            .bytes()
                            .next()
                            .is_some_and(|b| b.is_ascii_digit() && b != b'0')
                        && inside
                            .bytes()
                            .all(|b| b.is_ascii_digit() || b == b'.' || b.is_ascii_lowercase())
                })
        });
        if has_eq_number || (equals_count >= 3 && math_chars >= 1) {
            return true;
        }
    }

    false
}

fn extract_page_font_names(doc: &lopdf::Document, page_id: lopdf::ObjectId) -> Vec<String> {
    let mut names = Vec::new();
    let Ok((Some(resources), _)) = doc.get_page_resources(page_id) else {
        return names;
    };
    let Ok(font_obj) = resources.get(b"Font") else {
        return names;
    };
    let font_dict = match font_obj {
        lopdf::Object::Dictionary(d) => d,
        lopdf::Object::Reference(id) => match doc.get_dictionary(*id) {
            Ok(d) => d,
            Err(_) => return names,
        },
        _ => return names,
    };
    for (_key, val) in font_dict.iter() {
        let resolved = doc.dereference(val).map(|(_, o)| o).unwrap_or(val);
        if let Ok(fd) = resolved.as_dict() {
            if let Ok(base_font) = fd.get(b"BaseFont") {
                if let Ok(name) = base_font.as_name() {
                    names.push(String::from_utf8_lossy(name).to_string());
                }
            }
        }
    }
    names
}

/// Scans a PDF locally using pure-Rust `pdf_oxide` and `lopdf` to find pages likely containing equations.
///
/// Returns `None` if the PDF cannot be opened or appears to be an image-only scan with no text layer
/// and no font metadata (so callers safely fall back to sending the full PDF to Mathpix).
pub fn detect_math_pages(path: &Path) -> Option<MathPageScan> {
    let oxide_doc = pdf_oxide::PdfDocument::open(path).ok();
    let lopdf_doc = lopdf::Document::load(path).ok();

    let lopdf_pages = lopdf_doc.as_ref().map(|d| d.get_pages());
    let total_pages = oxide_doc
        .as_ref()
        .and_then(|d| d.page_count().ok())
        .filter(|&n| n > 0)
        .or_else(|| lopdf_pages.as_ref().map(|p| p.len()).filter(|&n| n > 0))?;

    let mut math_pages = Vec::new();
    let mut saw_any_text = false;
    let mut saw_any_fonts = false;

    for page_num in 1..=total_pages {
        let text = oxide_doc
            .as_ref()
            .and_then(|d| d.extract_text(page_num - 1).ok())
            .unwrap_or_default();
        if !text.trim().is_empty() {
            saw_any_text = true;
        }

        let font_names = match (lopdf_doc.as_ref(), lopdf_pages.as_ref()) {
            (Some(doc), Some(pages)) => pages
                .get(&(page_num as u32))
                .map(|&pid| extract_page_font_names(doc, pid))
                .unwrap_or_default(),
            _ => Vec::new(),
        };
        if !font_names.is_empty() {
            saw_any_fonts = true;
        }

        if page_has_math_signals(&text, &font_names) {
            math_pages.push(page_num);
        }
    }

    if !saw_any_text && !saw_any_fonts {
        return None;
    }

    Some(MathPageScan {
        total_pages,
        math_pages,
    })
}

/// Splices Mathpix `.mmd` output for a subset of 1-based `math_pages` back into `local_pages` text.
///
/// Mathpix separates PDF pages with form-feed (`\f`). When the chunk count matches `math_pages.len()`,
/// each math page is replaced in place; otherwise, non-math pages keep their local text and the Mathpix
/// output is appended under a labeled section so no content is lost.
pub fn splice_mathpix_pages(
    local_pages: &[String],
    math_pages: &[usize],
    mathpix_mmd: &str,
) -> String {
    let mmd_chunks: Vec<&str> = mathpix_mmd
        .split('\u{000C}')
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .collect();

    if !math_pages.is_empty() && mmd_chunks.len() == math_pages.len() {
        let mut out: Vec<String> = local_pages.to_vec();
        for (&page_num, chunk) in math_pages.iter().zip(mmd_chunks.iter()) {
            if let Some(slot) = page_num.checked_sub(1).and_then(|i| out.get_mut(i)) {
                *slot = (*chunk).to_string();
            }
        }
        return out
            .into_iter()
            .filter(|s| !s.trim().is_empty())
            .collect::<Vec<_>>()
            .join("\n\n");
    }

    let math_set: std::collections::HashSet<usize> = math_pages.iter().copied().collect();
    let mut parts: Vec<String> = Vec::new();
    for (idx, page_text) in local_pages.iter().enumerate() {
        if !math_set.contains(&(idx + 1)) && !page_text.trim().is_empty() {
            parts.push(page_text.trim().to_string());
        }
    }
    if !mathpix_mmd.trim().is_empty() {
        parts.push(mathpix_mmd.trim().to_string());
    }
    parts.join("\n\n")
}

/// Estimates a PDF's page count using `lopdf`, returning `1` if the file cannot be inspected quickly.
pub fn estimate_pdf_pages(path: &Path) -> u64 {
    lopdf::Document::load(path)
        .map(|doc| doc.get_pages().len().max(1) as u64)
        .unwrap_or(1)
}

#[derive(Debug, Deserialize)]
struct UploadResponse {
    pdf_id: Option<String>,
    error: Option<String>,
}

#[derive(Debug, Deserialize)]
struct StatusResponse {
    status: Option<String>,
    num_pages: Option<u64>,
    error: Option<String>,
}

/// Blocking client for the Mathpix OCR API v3 (`POST /v3/pdf` -> poll -> `GET /v3/pdf/{id}.mmd`).
#[derive(Clone)]
pub struct MathpixClient {
    http: reqwest::blocking::Client,
    creds: MathpixCredentials,
    base_url: String,
    min_spacing: Duration,
    monthly_page_limit: u64,
    usage_path: PathBuf,
    cache_dir: PathBuf,
    poll_interval: Duration,
    max_poll_attempts: usize,
}

impl MathpixClient {
    /// Creates a client using explicitly provided credentials and default free-tier limits.
    pub fn new(creds: MathpixCredentials) -> Self {
        let base_url = find_env_var(&["MATHPIX_BASE_URL"])
            .unwrap_or_else(|| DEFAULT_MATHPIX_BASE_URL.to_string())
            .trim_end_matches('/')
            .to_string();
        let rpm = configured_rate_limit_per_min();
        let page_limit = configured_monthly_page_limit();
        Self {
            http: create_blocking_http_client(120, Some("Mouse/0.1 (MathpixClient)")),
            creds,
            base_url,
            min_spacing: min_spacing_for_rpm(rpm),
            monthly_page_limit: page_limit,
            usage_path: default_mathpix_usage_path(),
            cache_dir: default_mathpix_cache_dir(),
            poll_interval: Duration::from_millis(DEFAULT_POLL_INTERVAL_MS),
            max_poll_attempts: DEFAULT_MAX_POLL_ATTEMPTS,
        }
    }

    /// Creates a client by resolving `MATHPIX_APP_ID` / `MATHPIX_APP_KEY` from env/keyring/`.env`.
    pub fn from_env() -> Result<Self, MathpixError> {
        let creds = find_mathpix_credentials().ok_or(MathpixError::MissingCredentials)?;
        Ok(Self::new(creds))
    }

    pub fn with_base_url(mut self, base_url: impl Into<String>) -> Self {
        self.base_url = base_url.into().trim_end_matches('/').to_string();
        self
    }

    pub fn with_limits(mut self, rate_limit_per_min: u64, monthly_page_limit: u64) -> Self {
        self.min_spacing = min_spacing_for_rpm(rate_limit_per_min);
        self.monthly_page_limit = monthly_page_limit;
        self
    }

    pub fn with_paths(mut self, usage_path: PathBuf, cache_dir: PathBuf) -> Self {
        self.usage_path = usage_path;
        self.cache_dir = cache_dir;
        self
    }

    pub fn with_polling(mut self, poll_interval: Duration, max_poll_attempts: usize) -> Self {
        self.poll_interval = poll_interval;
        self.max_poll_attempts = max_poll_attempts.max(1);
        self
    }

    pub fn usage(&self) -> MathpixUsage {
        MathpixUsage::load_from(&self.usage_path, self.monthly_page_limit)
    }

    fn cache_path(&self, cache_key: &str) -> PathBuf {
        let safe_key: String = cache_key
            .chars()
            .filter(|c| c.is_ascii_alphanumeric() || *c == '_' || *c == '-')
            .collect();
        self.cache_dir.join(format!("{safe_key}.mmd"))
    }

    /// Converts a local PDF file (all pages) to Mathpix Markdown (`.mmd`).
    ///
    /// - If `cache_key` is provided and `!force`, returns any cached `.mmd` without calling the API.
    /// - Checks the monthly page quota before uploading.
    /// - Respects the per-minute rate limit across processes via a lockfile.
    pub fn convert_pdf(
        &self,
        pdf_path: &Path,
        cache_key: Option<&str>,
        force: bool,
    ) -> Result<MathpixPdfResult, MathpixError> {
        self.convert_pdf_pages(pdf_path, cache_key, force, None)
    }

    /// Converts a local PDF file (or only the specified 1-based `page_ranges`) to Mathpix Markdown (`.mmd`).
    ///
    /// Passing `Some(&[])` returns immediately without calling the API or consuming quota.
    pub fn convert_pdf_pages(
        &self,
        pdf_path: &Path,
        cache_key: Option<&str>,
        force: bool,
        page_ranges: Option<&[usize]>,
    ) -> Result<MathpixPdfResult, MathpixError> {
        if !crate::scanner::is_pdf_path(pdf_path) {
            return Err(MathpixError::UnsupportedFormat(
                pdf_path.display().to_string(),
            ));
        }

        if let Some(pages) = page_ranges {
            if pages.is_empty() {
                return Ok(MathpixPdfResult {
                    pdf_id: "skipped:no_math_pages".to_string(),
                    mmd: String::new(),
                    num_pages: 0,
                    cached: false,
                });
            }
        }

        if let Some(key) = cache_key {
            if !force {
                let cpath = self.cache_path(key);
                if let Ok(cached_mmd) = std::fs::read_to_string(&cpath) {
                    if !cached_mmd.trim().is_empty() {
                        return Ok(MathpixPdfResult {
                            pdf_id: format!("cached:{key}"),
                            mmd: cached_mmd,
                            num_pages: 0,
                            cached: true,
                        });
                    }
                }
            }
        }

        let range_str = page_ranges.and_then(format_page_ranges);
        let estimated_pages = page_ranges
            .map(|p| {
                let mut uniq = p.to_vec();
                uniq.sort_unstable();
                uniq.dedup();
                uniq.len() as u64
            })
            .unwrap_or_else(|| estimate_pdf_pages(pdf_path));
        let mut usage = self.usage();
        usage.check_quota(estimated_pages)?;

        let file_bytes = std::fs::read(pdf_path).map_err(|e| MathpixError::FileRead {
            path: pdf_path.display().to_string(),
            message: e.to_string(),
        })?;
        let file_name = pdf_path
            .file_name()
            .and_then(|s| s.to_str())
            .unwrap_or("document.pdf")
            .to_string();

        let upload_url = format!("{}/v3/pdf", self.base_url);
        let mut options = serde_json::json!({
            "math_inline_delimiters": ["$", "$"],
            "math_display_delimiters": ["$$", "$$"],
            "rm_spaces": true,
        });
        if let Some(ref rs) = range_str {
            options["page_ranges"] = serde_json::Value::String(rs.clone());
        }
        let options_json = options.to_string();

        let upload_resp = send_with_global_backoff(
            "mathpix",
            &MATHPIX_LAST_REQ,
            self.min_spacing,
            DEFAULT_MAX_RETRIES,
            || {
                let file_part = reqwest::blocking::multipart::Part::bytes(file_bytes.clone())
                    .file_name(file_name.clone())
                    .mime_str("application/pdf")
                    .unwrap_or_else(|_| {
                        reqwest::blocking::multipart::Part::bytes(file_bytes.clone())
                            .file_name(file_name.clone())
                    });
                let form = reqwest::blocking::multipart::Form::new()
                    .part("file", file_part)
                    .text("options_json", options_json.clone());
                self.http
                    .post(&upload_url)
                    .header("app_id", &self.creds.app_id)
                    .header("app_key", &self.creds.app_key)
                    .multipart(form)
            },
        )?;

        let status_code = upload_resp.status().as_u16();
        let body = upload_resp.text().unwrap_or_default();
        if !(200..300).contains(&status_code) {
            return Err(MathpixError::ApiError {
                status: status_code,
                message: body,
            });
        }

        let parsed_upload: UploadResponse = serde_json::from_str(&body)
            .map_err(|e| MathpixError::ProcessingFailed(e.to_string()))?;
        let pdf_id = parsed_upload.pdf_id.ok_or_else(|| {
            MathpixError::ProcessingFailed(
                parsed_upload
                    .error
                    .unwrap_or_else(|| format!("missing pdf_id in upload response: {body}")),
            )
        })?;

        let num_pages = self.poll_until_completed(&pdf_id, estimated_pages)?;
        let mmd = self.fetch_mmd(&pdf_id)?;

        usage.record_pages(num_pages);
        let _ = usage.save_to(&self.usage_path);

        if let Some(key) = cache_key {
            let cpath = self.cache_path(key);
            if let Some(parent) = cpath.parent() {
                let _ = std::fs::create_dir_all(parent);
            }
            let _ = std::fs::write(&cpath, &mmd);
        }

        Ok(MathpixPdfResult {
            pdf_id,
            mmd,
            num_pages,
            cached: false,
        })
    }

    fn poll_until_completed(&self, pdf_id: &str, fallback_pages: u64) -> Result<u64, MathpixError> {
        let status_url = format!("{}/v3/pdf/{pdf_id}", self.base_url);
        for attempt in 0..self.max_poll_attempts {
            if attempt > 0 && !self.poll_interval.is_zero() {
                std::thread::sleep(self.poll_interval);
            }

            let resp = send_with_global_backoff(
                "mathpix",
                &MATHPIX_LAST_REQ,
                self.min_spacing,
                DEFAULT_MAX_RETRIES,
                || {
                    self.http
                        .get(&status_url)
                        .header("app_id", &self.creds.app_id)
                        .header("app_key", &self.creds.app_key)
                },
            )?;

            let code = resp.status().as_u16();
            let text = resp.text().unwrap_or_default();
            if !(200..300).contains(&code) {
                return Err(MathpixError::ApiError {
                    status: code,
                    message: text,
                });
            }

            let parsed: StatusResponse = serde_json::from_str(&text)
                .map_err(|e| MathpixError::ProcessingFailed(e.to_string()))?;
            match parsed.status.as_deref() {
                Some("completed") => return Ok(parsed.num_pages.unwrap_or(fallback_pages).max(1)),
                Some("error") => {
                    return Err(MathpixError::ProcessingFailed(
                        parsed
                            .error
                            .unwrap_or_else(|| format!("Mathpix reported error for {pdf_id}")),
                    ));
                }
                _ => continue,
            }
        }

        Err(MathpixError::Timeout {
            pdf_id: pdf_id.to_string(),
            attempts: self.max_poll_attempts,
        })
    }

    fn fetch_mmd(&self, pdf_id: &str) -> Result<String, MathpixError> {
        let mmd_url = format!("{}/v3/pdf/{pdf_id}.mmd", self.base_url);
        let resp = send_with_global_backoff(
            "mathpix",
            &MATHPIX_LAST_REQ,
            self.min_spacing,
            DEFAULT_MAX_RETRIES,
            || {
                self.http
                    .get(&mmd_url)
                    .header("app_id", &self.creds.app_id)
                    .header("app_key", &self.creds.app_key)
            },
        )?;

        let code = resp.status().as_u16();
        let text = resp.text().unwrap_or_default();
        if !(200..300).contains(&code) {
            return Err(MathpixError::ApiError {
                status: code,
                message: text,
            });
        }
        Ok(text)
    }
}

#[cfg(test)]
mod tests;
