use crate::model::{normalize_arxiv_id, normalize_doi, Author};
use crate::publisher::normalize_publisher;
use serde_json::Value;
use std::collections::HashSet;
use std::sync::Mutex;
use std::time::{Duration, Instant};

const OPENALEX_SELECT_FIELDS: &str = "id,doi,title,publication_year,publication_date,authorships,primary_location,cited_by_count,abstract_inverted_index,keywords,type,ids";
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

impl From<reqwest::Error> for OpenAlexError {
    fn from(e: reqwest::Error) -> Self {
        OpenAlexError::Network(e.to_string())
    }
}

pub struct OpenAlexClient {
    client: reqwest::blocking::Client,
    api_key: Option<String>,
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
        let mut api_key = crate::http_client::find_env_var(&["OPENALEX_API_KEY"]);
        #[cfg(feature = "keyring")]
        if api_key.is_none() {
            api_key = crate::keyring::read_keyring_openalex_key();
        }
        Self::with_api_key(api_key)
    }

    pub fn with_api_key(api_key: Option<String>) -> Self {
        let client = crate::create_blocking_http_client(
            12,
            Some("Mouse/0.1 (https://github.com/cako/mouse; mailto:mouse-app@users.noreply.github.com)"),
        );
        Self { client, api_key }
    }

    /// Fetches the list of `referenced_works` OpenAlex IDs (`W...`) for a single DOI.
    /// Single-record lookups are free on OpenAlex.
    pub fn fetch_referenced_work_ids(&self, doi: &str) -> Result<Vec<String>, OpenAlexError> {
        let clean_doi = normalize_doi(doi);
        if clean_doi.is_empty() {
            return Err(OpenAlexError::NotFound);
        }
        let url = format!("https://api.openalex.org/works/https://doi.org/{clean_doi}");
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
                .map_err(|e| OpenAlexError::Json(e.to_string()))?;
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
        let url = format!("https://api.openalex.org/works/{short_id}");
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
                .map_err(|e| OpenAlexError::Json(e.to_string()))?;
            parse_openalex_work(&body)
        })
    }

    /// Fetches work metadata by DOI from the OpenAlex REST API.
    pub fn fetch_by_doi(&self, doi: &str) -> Result<OpenAlexMetadata, OpenAlexError> {
        let clean_doi = normalize_doi(doi);
        if clean_doi.is_empty() {
            return Err(OpenAlexError::NotFound);
        }
        let url = format!("https://api.openalex.org/works/https://doi.org/{clean_doi}");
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
                .map_err(|e| OpenAlexError::Json(e.to_string()))?;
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
            let per_page = chunk.len().to_string();

            let res: Result<Value, OpenAlexError> = crate::run_blocking_safe(move || {
                wait_for_openalex_rate_limit();
                let mut req = client_c.get("https://api.openalex.org/works").query(&[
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
                resp.json().map_err(|e| OpenAlexError::Json(e.to_string()))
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

        crate::run_blocking_safe(move || {
            wait_for_openalex_rate_limit();
            let mut req = client.get("https://api.openalex.org/works").query(&[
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
                .map_err(|e| OpenAlexError::Json(e.to_string()))?;
            let Some(items) = body_val.get("results").and_then(|v| v.as_array()) else {
                return Ok(None);
            };
            if let Some(best) = select_best_openalex_candidate(items, &title_owned, &author_owned) {
                return parse_openalex_work(best).map(Some);
            }
            Ok(None)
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
mod tests {
    use super::*;
    use serde_json::json;

    #[test]
    fn test_reconstruct_abstract() {
        let idx = json!({
            "Linearized": [0],
            "inversion": [1],
            "beyond": [2],
            "migration.": [3]
        });
        assert_eq!(
            reconstruct_abstract(&idx).as_deref(),
            Some("Linearized inversion beyond migration.")
        );
        assert_eq!(reconstruct_abstract(&json!({})), None);
    }

    #[test]
    fn test_sanitize_openalex_filter_value() {
        assert_eq!(
            sanitize_openalex_filter_value("Linearized inversion: a step, (beyond) 'migration'"),
            "Linearized inversion a step beyond migration"
        );
    }

    #[test]
    fn test_parse_openalex_work() {
        let work = json!({
            "id": "https://openalex.org/W2118597633",
            "doi": "https://doi.org/10.1111/j.1365-246x.1989.tb01700.x",
            "title": "Linearized inversion: a significant step<sup>*</sup> beyond pre-stack &amp; post-stack migration",
            "publication_year": 1989,
            "publication_date": "1989-11-01",
            "type": "article",
            "cited_by_count": 42,
            "ids": {
                "arxiv": "https://arxiv.org/abs/1706.03762"
            },
            "authorships": [
                {
                    "author": { "display_name": "A. Bourgeois" },
                    "raw_author_name": "A. Bourgeois"
                },
                {
                    "author": { "display_name": "Patrick Lailly" }
                }
            ],
            "primary_location": {
                "source": {
                    "display_name": "Geophysical Journal International",
                    "host_organization_name": "Oxford University Press"
                }
            },
            "keywords": [
                { "display_name": "Seismic inversion" }
            ],
            "abstract_inverted_index": {
                "We": [0],
                "study": [1],
                "inversion.": [2]
            }
        });

        let meta = parse_openalex_work(&work).expect("parse openalex work");
        assert_eq!(
            meta.title,
            "Linearized inversion: a significant step beyond pre-stack & post-stack migration"
        );
        assert_eq!(meta.authors.len(), 2);
        assert_eq!(meta.authors[1].last_name, "Lailly");
        assert_eq!(meta.year, Some(1989));
        assert_eq!(meta.publication_date.as_deref(), Some("1989-11-01"));
        assert_eq!(
            meta.venue.as_deref(),
            Some("Geophysical Journal International")
        );
        assert_eq!(meta.publisher.as_deref(), Some("Oxford University Press"));
        assert_eq!(
            meta.doi.as_deref(),
            Some("10.1111/j.1365-246x.1989.tb01700.x")
        );
        assert_eq!(meta.arxiv_id.as_deref(), Some("1706.03762"));
        assert_eq!(meta.author_keywords, vec!["Seismic inversion"]);
        assert_eq!(meta.abstract_text.as_deref(), Some("We study inversion."));
        assert_eq!(meta.global_citations, Some(42));
    }

    #[test]
    fn test_select_best_openalex_candidate_accepts_match_and_rejects_unrelated() {
        let items = vec![
            json!({
                "title": "How Real are the Real Numbers in Physics",
                "cited_by_count": 100,
                "authorships": [{ "author": { "display_name": "Someone Else" } }]
            }),
            json!({
                "title": "Linearized inversion: a significant step beyond pre-stack migration",
                "cited_by_count": 33,
                "authorships": [{ "author": { "display_name": "Patrick Lailly" } }]
            }),
        ];

        let matched = select_best_openalex_candidate(
            &items,
            "Linearized inversion: a significant step beyond pre-stack migration",
            "Lailly",
        );
        assert!(matched.is_some());
        assert_eq!(
            matched
                .unwrap()
                .get("cited_by_count")
                .and_then(|v| v.as_i64()),
            Some(33)
        );

        let rejected =
            select_best_openalex_candidate(&items, "How Real are the Real Numbers", "Sher");
        assert!(rejected.is_none());
    }
}
