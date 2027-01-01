use crate::model::{normalize_arxiv_id, normalize_doi, Author};
use crate::publisher::normalize_publisher;
use serde_json::Value;
use std::collections::HashSet;
use std::sync::Mutex;
use std::time::{Duration, Instant};

const OPENALEX_SELECT_FIELDS: &str = "id,doi,title,publication_year,publication_date,authorships,primary_location,cited_by_count,abstract_inverted_index,keywords,type,ids";
const OPENALEX_WORKS_URL: &str = "https://api.openalex.org/works";
/// Largest page OpenAlex serves in one request.
const MAX_PER_PAGE: usize = 200;
const MAX_ABSTRACT_POSITIONS: usize = 20_000;

#[derive(Debug, Clone)]
pub struct OpenAlexMetadata {
    pub title: String,
    pub authors: Vec<Author>,
    pub publication_date: Option<String>,
    pub year: Option<i32>,
    pub venue: Option<String>,
    pub publisher: Option<String>,
    pub doi: Option<String>,
    pub arxiv_id: Option<String>,
    pub author_keywords: Vec<String>,
    pub abstract_text: Option<String>,
    pub global_citations: Option<i64>,
    pub openalex_id: Option<String>,
    pub work_type: Option<String>,
}

#[derive(Debug)]
pub enum OpenAlexError {
    Network(String),
    Status(u16, String),
    Json(String),
    NotFound,
}

impl std::fmt::Display for OpenAlexError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            OpenAlexError::Network(s) => write!(f, "OpenAlex network error: {s}"),
            OpenAlexError::Status(c, s) => write!(f, "OpenAlex HTTP {c}: {s}"),
            OpenAlexError::Json(s) => write!(f, "OpenAlex JSON error: {s}"),
            OpenAlexError::NotFound => write!(f, "OpenAlex work not found"),
        }
    }
}

impl std::error::Error for OpenAlexError {}

impl OpenAlexError {
    /// Seconds until the free daily budget resets, if OpenAlex refused because it is used up.
    pub fn daily_limit_reset_secs(&self) -> Option<u64> {
        let OpenAlexError::Status(429, body) = self else {
            return None;
        };
        let body: Value = serde_json::from_str(body).ok()?;
        if body.get("reason")?.as_str()? != "daily_budget" {
            return None;
        }
        Some(body.get("retryAfter").and_then(Value::as_u64).unwrap_or(0))
    }
}

/// Works citing one paper, most cited first. `total` can exceed `works.len()`.
#[derive(Debug, Clone)]
pub struct CitingWorks {
    pub openalex_id: String,
    pub total: u64,
    pub works: Vec<OpenAlexMetadata>,
}

impl From<reqwest::Error> for OpenAlexError {
    fn from(e: reqwest::Error) -> Self {
        // The request URL carries the API key, so it must never reach a message or a log.
        OpenAlexError::Network(e.without_url().to_string())
    }
}

pub struct OpenAlexClient {
    client: reqwest::blocking::Client,
    api_key: Option<String>,
    works_url: String,
}

impl Default for OpenAlexClient {
    fn default() -> Self {
        Self::new()
    }
}

fn wait_for_openalex_rate_limit() {
    static LAST_OPENALEX_REQ: Mutex<Option<Instant>> = Mutex::new(None);
    crate::http_client::wait_for_global_rate_limit(
        "openalex",
        &LAST_OPENALEX_REQ,
        Duration::from_millis(120),
    );
}

impl OpenAlexClient {
    pub fn new() -> Self {
        let api_key = crate::http_client::find_env_var(&["OPENALEX_API_KEY"]);
        #[cfg(feature = "keyring")]
        let api_key = api_key.or_else(crate::keyring::read_keyring_openalex_key);
        Self::with_api_key(api_key)
    }

    pub fn with_api_key(api_key: Option<String>) -> Self {
        let client = crate::create_blocking_http_client(
            12,
            Some("Mouse/0.1 (https://github.com/cako/mouse; mailto:mouse-app@users.noreply.github.com)"),
        );
        Self {
            client,
            api_key,
            works_url: OPENALEX_WORKS_URL.to_string(),
        }
    }

    /// Overrides the `/works` URL (useful for testing against mock servers).
    pub fn with_works_url(mut self, works_url: impl Into<String>) -> Self {
        self.works_url = works_url.into().trim_end_matches('/').to_string();
        self
    }

    /// Fetches the list of `referenced_works` OpenAlex IDs (`W...`) for a single DOI.
    /// Single-record lookups are free on OpenAlex.
    pub fn fetch_referenced_work_ids(&self, doi: &str) -> Result<Vec<String>, OpenAlexError> {
        let clean_doi = normalize_doi(doi);
        if clean_doi.is_empty() {
            return Err(OpenAlexError::NotFound);
        }
        let url = format!("{}/https://doi.org/{clean_doi}", self.works_url);
        let client = self.client.clone();
        let api_key = self.api_key.clone();

        crate::run_blocking_safe(move || {
            wait_for_openalex_rate_limit();
            let mut req = client.get(&url).query(&[("select", "referenced_works")]);
            if let Some(ref key) = api_key {
                req = req.query(&[("api_key", key.as_str())]);
            }
            let resp = req.send()?;
            let status = resp.status();
            if status.as_u16() == 404 {
                return Err(OpenAlexError::NotFound);
            }
            if !status.is_success() {
                let body = resp.text().unwrap_or_default();
                return Err(OpenAlexError::Status(status.as_u16(), body));
            }
            let body: Value = resp
                .json()
                .map_err(|e| OpenAlexError::Json(e.without_url().to_string()))?;
            let ids = body
                .get("referenced_works")
                .and_then(|v| v.as_array())
                .map(|arr| {
                    arr.iter()
                        .filter_map(|x| x.as_str())
                        .filter_map(|s| s.rsplit('/').next())
                        .filter(|id| id.starts_with('W'))
                        .map(str::to_string)
                        .collect()
                })
                .unwrap_or_default();
            Ok(ids)
        })
    }

    /// Fetches metadata for a single OpenAlex work ID (`W...` or full URL).
    /// Single-record lookups are free on OpenAlex.
    pub fn fetch_work_by_id(&self, openalex_id: &str) -> Result<OpenAlexMetadata, OpenAlexError> {
        let short_id = openalex_id
            .trim()
            .rsplit('/')
            .next()
            .unwrap_or("")
            .trim()
            .to_string();
        if !short_id.starts_with('W') {
            return Err(OpenAlexError::NotFound);
        }
        let url = format!("{}/{short_id}", self.works_url);
        let client = self.client.clone();
        let api_key = self.api_key.clone();

        crate::run_blocking_safe(move || {
            wait_for_openalex_rate_limit();
            let mut req = client
                .get(&url)
                .query(&[("select", OPENALEX_SELECT_FIELDS)]);
            if let Some(ref key) = api_key {
                req = req.query(&[("api_key", key.as_str())]);
            }
            let resp = req.send()?;
            let status = resp.status();
            if status.as_u16() == 404 {
                return Err(OpenAlexError::NotFound);
            }
            if !status.is_success() {
                let body = resp.text().unwrap_or_default();
                return Err(OpenAlexError::Status(status.as_u16(), body));
            }
            let body: Value = resp
                .json()
                .map_err(|e| OpenAlexError::Json(e.without_url().to_string()))?;
            parse_openalex_work(&body)
        })
    }

    /// Fetches work metadata by DOI from the OpenAlex REST API.
    pub fn fetch_by_doi(&self, doi: &str) -> Result<OpenAlexMetadata, OpenAlexError> {
        let clean_doi = normalize_doi(doi);
        if clean_doi.is_empty() {
            return Err(OpenAlexError::NotFound);
        }
        let url = format!("{}/https://doi.org/{clean_doi}", self.works_url);
        let client = self.client.clone();
        let api_key = self.api_key.clone();

        crate::run_blocking_safe(move || {
            wait_for_openalex_rate_limit();
            let mut req = client
                .get(&url)
                .query(&[("select", OPENALEX_SELECT_FIELDS)]);
            if let Some(ref key) = api_key {
                req = req.query(&[("api_key", key.as_str())]);
            }
            let resp = req.send()?;
            let status = resp.status();
            if status.as_u16() == 404 {
                return Err(OpenAlexError::NotFound);
            }
            if !status.is_success() {
                let body = resp.text().unwrap_or_default();
                return Err(OpenAlexError::Status(status.as_u16(), body));
            }
            let work: Value = resp
                .json()
                .map_err(|e| OpenAlexError::Json(e.without_url().to_string()))?;
            parse_openalex_work(&work)
        })
    }

    /// Batch-fetches work metadata for up to many DOIs in chunks of 50 using
    /// OpenAlex's `filter=doi:...|...` endpoint. Keys in the returned map are
    /// lowercased normalized DOIs.
    pub fn fetch_works_by_dois(
        &self,
        dois: &[String],
    ) -> std::collections::HashMap<String, OpenAlexMetadata> {
        let mut out = std::collections::HashMap::new();
        let mut unique = Vec::new();
        let mut seen = std::collections::HashSet::new();
        for d in dois {
            let norm = normalize_doi(d);
            if !norm.is_empty() && norm.starts_with("10.") && seen.insert(norm.clone()) {
                unique.push(norm);
            }
        }
        if unique.is_empty() {
            return out;
        }

        const BATCH_SIZE: usize = 50;
        let client = self.client.clone();
        let api_key = self.api_key.clone();

        for chunk in unique.chunks(BATCH_SIZE) {
            let filter_val = format!("doi:{}", chunk.join("|"));
            let client_c = client.clone();
            let api_key_c = api_key.clone();
            let works_url = self.works_url.clone();
            let per_page = chunk.len().to_string();

            let res: Result<Value, OpenAlexError> = crate::run_blocking_safe(move || {
                wait_for_openalex_rate_limit();
                let mut req = client_c.get(&works_url).query(&[
                    ("filter", filter_val.as_str()),
                    ("per-page", per_page.as_str()),
                    ("select", OPENALEX_SELECT_FIELDS),
                ]);
                if let Some(ref key) = api_key_c {
                    req = req.query(&[("api_key", key.as_str())]);
                }
                let resp = req.send()?;
                let status = resp.status();
                if !status.is_success() {
                    let body = resp.text().unwrap_or_default();
                    return Err(OpenAlexError::Status(status.as_u16(), body));
                }
                resp.json()
                    .map_err(|e| OpenAlexError::Json(e.without_url().to_string()))
            });

            match res {
                Ok(body) => {
                    if let Some(results) = body.get("results").and_then(|r| r.as_array()) {
                        for work in results {
                            if let Ok(meta) = parse_openalex_work(work) {
                                if let Some(ref d) = meta.doi {
                                    let key = normalize_doi(d);
                                    if !key.is_empty() {
                                        out.insert(key, meta);
                                    }
                                }
                            }
                        }
                    }
                }
                Err(e) => {
                    tracing::warn!("OpenAlex batch DOI hydration failed: {e}");
                }
            }
        }

        out
    }

    /// Searches OpenAlex by title (`filter=title.search:...`) and verifies candidate match against `title` and `author`.
    pub fn search_bibliographic(
        &self,
        title: &str,
        author: &str,
    ) -> Result<Option<OpenAlexMetadata>, OpenAlexError> {
        let sanitized = sanitize_openalex_filter_value(title);
        if sanitized.is_empty() {
            return Ok(None);
        }
        let filter_val = format!("title.search:{sanitized}");
        let client = self.client.clone();
        let api_key = self.api_key.clone();
        let title_owned = title.to_string();
        let author_owned = author.to_string();
        let works_url = self.works_url.clone();

        crate::run_blocking_safe(move || {
            wait_for_openalex_rate_limit();
            let mut req = client.get(&works_url).query(&[
                ("filter", filter_val.as_str()),
                ("per-page", "5"),
                ("select", OPENALEX_SELECT_FIELDS),
            ]);
            if let Some(ref key) = api_key {
                req = req.query(&[("api_key", key.as_str())]);
            }
            let resp = req.send()?;
            let status = resp.status();
            if !status.is_success() {
                let body = resp.text().unwrap_or_default();
                return Err(OpenAlexError::Status(status.as_u16(), body));
            }
            let body_val: Value = resp
                .json()
                .map_err(|e| OpenAlexError::Json(e.without_url().to_string()))?;
            let Some(items) = body_val.get("results").and_then(|v| v.as_array()) else {
                return Ok(None);
            };
            if let Some(best) = select_best_openalex_candidate(items, &title_owned, &author_owned) {
                return parse_openalex_work(best).map(Some);
            }
            Ok(None)
        })
    }

    /// Finds one paper by OpenAlex ID, DOI or title, whichever identifies it first.
    ///
    /// ID and DOI lookups are free single-record requests, so the title search comes last.
    fn find_work(
        &self,
        query: &str,
        title: &str,
        author: &str,
    ) -> Result<OpenAlexMetadata, OpenAlexError> {
        let query = query.trim();
        let is_id = query
            .strip_prefix('W')
            .is_some_and(|digits| !digits.is_empty() && digits.chars().all(|c| c.is_ascii_digit()));
        if is_id {
            return self.fetch_work_by_id(query);
        }
        let is_doi = normalize_doi(query).starts_with("10.");
        if is_doi {
            match self.fetch_by_doi(query) {
                Err(OpenAlexError::NotFound) => {}
                other => return other,
            }
        }
        let title = if title.trim().is_empty() && !is_doi {
            query
        } else {
            title
        };
        self.search_bibliographic(title, author)?
            .ok_or(OpenAlexError::NotFound)
    }

    /// Fetches up to `limit` (at most 200) works citing the paper named by `query`, which is an
    /// OpenAlex ID, a DOI or a title. `title` and `author` are the fallback for an unknown DOI.
    pub fn fetch_citing_works(
        &self,
        query: &str,
        title: &str,
        author: &str,
        limit: usize,
    ) -> Result<CitingWorks, OpenAlexError> {
        let subject = self.find_work(query, title, author)?;
        let openalex_id = subject
            .openalex_id
            .as_deref()
            .and_then(|id| id.rsplit('/').next())
            .filter(|id| id.starts_with('W'))
            .ok_or(OpenAlexError::NotFound)?
            .to_string();
        let filter_val = format!("cites:{openalex_id}");
        let per_page = limit.clamp(1, MAX_PER_PAGE).to_string();
        let works_url = self.works_url.clone();
        let client = self.client.clone();
        let api_key = self.api_key.clone();

        crate::run_blocking_safe(move || {
            wait_for_openalex_rate_limit();
            let mut req = client.get(&works_url).query(&[
                ("filter", filter_val.as_str()),
                ("sort", "cited_by_count:desc"),
                ("per-page", per_page.as_str()),
                ("select", OPENALEX_SELECT_FIELDS),
            ]);
            if let Some(ref key) = api_key {
                req = req.query(&[("api_key", key.as_str())]);
            }
            let resp = req.send()?;
            let status = resp.status();
            if !status.is_success() {
                let body = resp.text().unwrap_or_default();
                return Err(OpenAlexError::Status(status.as_u16(), body));
            }
            let body: Value = resp
                .json()
                .map_err(|e| OpenAlexError::Json(e.without_url().to_string()))?;
            let works = body
                .get("results")
                .and_then(|r| r.as_array())
                .ok_or_else(|| OpenAlexError::Json("missing results".to_string()))?
                .iter()
                .filter_map(|work| parse_openalex_work(work).ok())
                .collect();
            Ok(CitingWorks {
                openalex_id,
                total: body
                    .pointer("/meta/count")
                    .and_then(Value::as_u64)
                    .unwrap_or(0),
                works,
            })
        })
    }
}

/// Replaces OpenAlex filter-special punctuation with spaces and collapses whitespace.
pub fn sanitize_openalex_filter_value(title: &str) -> String {
    let replaced: String = title
        .chars()
        .map(|c| match c {
            ',' | ':' | ';' | '|' | '(' | ')' | '"' | '\'' | '/' | '\\' => ' ',
            _ => c,
        })
        .collect();
    replaced.split_whitespace().collect::<Vec<_>>().join(" ")
}

fn extract_arxiv_id_from_openalex(raw: &str) -> String {
    let trimmed = raw.trim();
    let without_url = trimmed
        .strip_prefix("https://arxiv.org/abs/")
        .or_else(|| trimmed.strip_prefix("http://arxiv.org/abs/"))
        .or_else(|| trimmed.strip_prefix("https://arxiv.org/pdf/"))
        .or_else(|| trimmed.strip_prefix("http://arxiv.org/pdf/"))
        .unwrap_or(trimmed);
    let without_ext = without_url.strip_suffix(".pdf").unwrap_or(without_url);
    normalize_arxiv_id(without_ext)
}

/// Reconstructs plain-text abstract from an OpenAlex `abstract_inverted_index` object.
pub fn reconstruct_abstract(inverted_index: &Value) -> Option<String> {
    let obj = inverted_index.as_object()?;
    if obj.is_empty() {
        return None;
    }

    let mut max_pos: usize = 0;
    let mut has_pos = false;
    for positions in obj.values() {
        if let Some(arr) = positions.as_array() {
            for pos_val in arr {
                if let Some(p) = pos_val.as_u64() {
                    let idx = p as usize;
                    if idx >= MAX_ABSTRACT_POSITIONS {
                        continue;
                    }
                    if idx > max_pos {
                        max_pos = idx;
                    }
                    has_pos = true;
                }
            }
        }
    }

    if !has_pos {
        return None;
    }

    let mut tokens: Vec<&str> = vec![""; max_pos + 1];
    for (word, positions) in obj {
        if let Some(arr) = positions.as_array() {
            for pos_val in arr {
                if let Some(p) = pos_val.as_u64() {
                    let idx = p as usize;
                    if idx < tokens.len() {
                        tokens[idx] = word.as_str();
                    }
                }
            }
        }
    }

    let joined = tokens
        .into_iter()
        .filter(|w| !w.is_empty())
        .collect::<Vec<_>>()
        .join(" ");
    let trimmed = joined.trim();
    if trimmed.is_empty() {
        None
    } else {
        Some(trimmed.to_string())
    }
}

/// Parses an OpenAlex Work JSON object into `OpenAlexMetadata`.
pub fn parse_openalex_work(work: &Value) -> Result<OpenAlexMetadata, OpenAlexError> {
    let raw_title = work
        .get("title")
        .and_then(|t| t.as_str())
        .unwrap_or("Untitled")
        .trim();
    let title = crate::text_utils::clean_title_html(raw_title);

    let mut authors = Vec::new();
    if let Some(authorships) = work.get("authorships").and_then(|a| a.as_array()) {
        for item in authorships {
            let name = item
                .pointer("/author/display_name")
                .and_then(|n| n.as_str())
                .or_else(|| item.get("raw_author_name").and_then(|n| n.as_str()))
                .map(str::trim)
                .unwrap_or("");
            if !name.is_empty() {
                authors.push(Author::parse(name));
            }
        }
    }

    let year = work
        .get("publication_year")
        .and_then(|y| y.as_i64())
        .map(|y| y as i32);
    let publication_date = work
        .get("publication_date")
        .and_then(|d| d.as_str())
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .map(str::to_string)
        .or_else(|| year.map(|y| y.to_string()));

    let venue = work
        .pointer("/primary_location/source/display_name")
        .and_then(|v| v.as_str())
        .map(crate::text_utils::clean_title_html)
        .filter(|s| !s.is_empty());

    let publisher = work
        .pointer("/primary_location/source/host_organization_name")
        .and_then(|p| p.as_str())
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .map(normalize_publisher);

    let doi = work
        .get("doi")
        .and_then(|d| d.as_str())
        .map(normalize_doi)
        .filter(|s| !s.is_empty());

    let arxiv_id = work
        .pointer("/ids/arxiv")
        .and_then(|a| a.as_str())
        .or_else(|| {
            work.pointer("/primary_location/landing_page_url")
                .and_then(|u| u.as_str())
                .filter(|u| u.contains("arxiv.org/"))
        })
        .map(extract_arxiv_id_from_openalex)
        .filter(|s| !s.is_empty());

    let mut author_keywords = Vec::new();
    if let Some(kw_arr) = work.get("keywords").and_then(|k| k.as_array()) {
        for kw in kw_arr {
            if let Some(name) = kw.get("display_name").and_then(|n| n.as_str()) {
                let cleaned = name.trim();
                if !cleaned.is_empty() {
                    author_keywords.push(cleaned.to_string());
                }
            }
        }
    }

    let abstract_text = work
        .get("abstract_inverted_index")
        .and_then(reconstruct_abstract);

    let global_citations = work.get("cited_by_count").and_then(|c| c.as_i64());
    let openalex_id = work
        .get("id")
        .and_then(|v| v.as_str())
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .map(str::to_string);
    let work_type = work
        .get("type")
        .and_then(|v| v.as_str())
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .map(str::to_string);

    Ok(OpenAlexMetadata {
        title,
        authors,
        publication_date,
        year,
        venue,
        publisher,
        doi,
        arxiv_id,
        author_keywords,
        abstract_text,
        global_citations,
        openalex_id,
        work_type,
    })
}

fn author_matches_openalex(item: &Value, author_trimmed: &str) -> bool {
    let Some(authorships) = item.get("authorships").and_then(|a| a.as_array()) else {
        return false;
    };
    let target_lower = author_trimmed.to_lowercase();
    authorships.iter().any(|entry| {
        let name = entry
            .pointer("/author/display_name")
            .and_then(|n| n.as_str())
            .or_else(|| entry.get("raw_author_name").and_then(|n| n.as_str()))
            .unwrap_or("")
            .trim();
        if name.is_empty() {
            return false;
        }
        let parsed = Author::parse(name);
        parsed.last_name.eq_ignore_ascii_case(author_trimmed)
            || (!parsed.last_name.is_empty()
                && author_trimmed
                    .split(|c: char| !c.is_alphanumeric())
                    .any(|w| w.eq_ignore_ascii_case(&parsed.last_name)))
            || name.eq_ignore_ascii_case(author_trimmed)
            || name.to_lowercase().contains(&target_lower)
    })
}

/// Selects the best verified OpenAlex candidate matching `title` and `author`.
pub fn select_best_openalex_candidate<'a>(
    items: &'a [Value],
    title: &str,
    author: &str,
) -> Option<&'a Value> {
    let norm_orig: String = title
        .chars()
        .filter(|c| c.is_alphanumeric())
        .flat_map(|c| c.to_lowercase())
        .collect();
    if norm_orig.is_empty() {
        return None;
    }

    let words_orig: HashSet<String> = title
        .split(|c: char| !c.is_alphanumeric())
        .filter(|w| w.len() > 2)
        .map(|w| w.to_lowercase())
        .collect();

    let author_trimmed = author.trim();
    let has_author =
        !author_trimmed.is_empty() && crate::text_utils::is_plausible_author_name(author_trimmed);

    struct Candidate<'a> {
        item: &'a Value,
        exact_title: bool,
        valid_substring: bool,
        dice: f64,
        author_matched: bool,
        citations: i64,
    }

    let mut candidates = Vec::new();
    for item in items {
        let Some(cand_title) = item.get("title").and_then(|t| t.as_str()) else {
            continue;
        };
        let norm_cand: String = cand_title
            .chars()
            .filter(|c| c.is_alphanumeric())
            .flat_map(|c| c.to_lowercase())
            .collect();
        if norm_cand.is_empty() {
            continue;
        }

        let words_cand: HashSet<String> = cand_title
            .split(|c: char| !c.is_alphanumeric())
            .filter(|w| w.len() > 2)
            .map(|w| w.to_lowercase())
            .collect();
        let matches = words_orig.intersection(&words_cand).count();
        let total_words = words_orig.len() + words_cand.len();
        let dice = if total_words > 0 {
            (2.0 * matches as f64) / (total_words as f64)
        } else {
            0.0
        };

        let len_ratio = (norm_cand.len().min(norm_orig.len()) as f64)
            / (norm_cand.len().max(norm_orig.len()) as f64);
        let substring_title = norm_cand.contains(&norm_orig) || norm_orig.contains(&norm_cand);
        let author_matched = has_author && author_matches_openalex(item, author_trimmed);

        let exact_title = norm_cand == norm_orig;
        let valid_substring = substring_title
            && (len_ratio >= 0.60 || (has_author && author_matched && len_ratio >= 0.40));

        let is_valid = if exact_title {
            true
        } else if has_author {
            author_matched && (valid_substring || dice >= 0.65)
        } else {
            (valid_substring && dice >= 0.70) || dice >= 0.80
        };

        if is_valid {
            candidates.push(Candidate {
                item,
                exact_title,
                valid_substring,
                dice,
                author_matched,
                citations: item
                    .get("cited_by_count")
                    .and_then(|c| c.as_i64())
                    .unwrap_or(0),
            });
        }
    }

    candidates.sort_by(|a, b| {
        b.exact_title
            .cmp(&a.exact_title)
            .then_with(|| b.author_matched.cmp(&a.author_matched))
            .then_with(|| b.valid_substring.cmp(&a.valid_substring))
            .then_with(|| {
                b.dice
                    .partial_cmp(&a.dice)
                    .unwrap_or(std::cmp::Ordering::Equal)
            })
            .then_with(|| b.citations.cmp(&a.citations))
    });

    candidates.first().map(|c| c.item)
}

#[cfg(test)]
mod tests;
