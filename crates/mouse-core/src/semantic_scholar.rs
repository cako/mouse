use crate::model::{normalize_arxiv_id, normalize_doi, Author, ReferenceNode};
use serde_json::Value;
use std::collections::HashSet;
use std::sync::Mutex;
use std::time::{Duration, Instant};

const S2_PAPER_FIELDS: &str = "paperId,title,authors,year,publicationDate,venue,publicationVenue,abstract,citationCount,externalIds,references.title,references.authors,references.year,references.venue,references.externalIds";
const S2_SEARCH_FIELDS: &str = "paperId,title,authors,year,publicationDate,venue,publicationVenue,abstract,citationCount,externalIds";

#[derive(Debug, Clone)]
pub struct SemanticScholarMetadata {
    pub title: String,
    pub authors: Vec<Author>,
    pub publication_date: Option<String>,
    pub year: Option<i32>,
    pub venue: Option<String>,
    pub publisher: Option<String>,
    pub doi: Option<String>,
    pub arxiv_id: Option<String>,
    pub abstract_text: Option<String>,
    pub global_citations: Option<i64>,
    pub references: Vec<ReferenceNode>,
    pub paper_id: Option<String>,
}

#[derive(Debug)]
pub enum SemanticScholarError {
    Network(String),
    Status(u16, String),
    RateLimited,
    Json(String),
    NotFound,
}

impl std::fmt::Display for SemanticScholarError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            SemanticScholarError::Network(s) => write!(f, "Semantic Scholar network error: {s}"),
            SemanticScholarError::Status(c, s) => write!(f, "Semantic Scholar HTTP {c}: {s}"),
            SemanticScholarError::RateLimited => {
                write!(f, "Semantic Scholar HTTP 429: rate limited")
            }
            SemanticScholarError::Json(s) => write!(f, "Semantic Scholar JSON error: {s}"),
            SemanticScholarError::NotFound => write!(f, "Semantic Scholar paper not found"),
        }
    }
}

impl std::error::Error for SemanticScholarError {}

impl From<reqwest::Error> for SemanticScholarError {
    fn from(e: reqwest::Error) -> Self {
        SemanticScholarError::Network(e.to_string())
    }
}

pub struct SemanticScholarClient {
    client: reqwest::blocking::Client,
    api_key: Option<String>,
}

impl Default for SemanticScholarClient {
    fn default() -> Self {
        Self::new()
    }
}

fn wait_for_s2_rate_limit() {
    static LAST_S2_REQ: Mutex<Option<Instant>> = Mutex::new(None);
    crate::http_client::wait_for_global_rate_limit(
        "semantic_scholar",
        &LAST_S2_REQ,
        Duration::from_millis(1100),
    );
}

fn strip_arxiv_version(id: &str) -> &str {
    if let Some((base, ver)) = id.rsplit_once('v') {
        if !base.is_empty() && !ver.is_empty() && ver.chars().all(|c| c.is_ascii_digit()) {
            return base;
        }
    }
    id
}

impl SemanticScholarClient {
    pub fn new() -> Self {
        let mut api_key =
            crate::http_client::find_env_var(&["SEMANTIC_SCHOLAR_API_KEY", "S2_API_KEY"]);
        #[cfg(feature = "keyring")]
        if api_key.is_none() {
            api_key = crate::keyring::read_keyring_s2_key();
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

    /// Fetches paper metadata by DOI from the Semantic Scholar Academic Graph API.
    pub fn fetch_by_doi(&self, doi: &str) -> Result<SemanticScholarMetadata, SemanticScholarError> {
        let clean_doi = normalize_doi(doi);
        if clean_doi.is_empty() {
            return Err(SemanticScholarError::NotFound);
        }
        self.fetch_by_paper_id(&format!("DOI:{clean_doi}"))
    }

    /// Fetches paper metadata by arXiv ID from the Semantic Scholar Academic Graph API.
    pub fn fetch_by_arxiv(
        &self,
        arxiv_id: &str,
    ) -> Result<SemanticScholarMetadata, SemanticScholarError> {
        let norm = normalize_arxiv_id(arxiv_id);
        let base_id = strip_arxiv_version(&norm);
        if base_id.is_empty() {
            return Err(SemanticScholarError::NotFound);
        }
        self.fetch_by_paper_id(&format!("ARXIV:{base_id}"))
    }

    fn fetch_by_paper_id(
        &self,
        paper_id: &str,
    ) -> Result<SemanticScholarMetadata, SemanticScholarError> {
        let url = format!("https://api.semanticscholar.org/graph/v1/paper/{paper_id}");
        let client = self.client.clone();
        let api_key = self.api_key.clone();

        crate::run_blocking_safe(move || {
            wait_for_s2_rate_limit();
            let mut req = client.get(&url).query(&[("fields", S2_PAPER_FIELDS)]);
            if let Some(ref key) = api_key {
                req = req.header("x-api-key", key.as_str());
            }
            let resp = req.send()?;
            let status = resp.status().as_u16();
            if status == 404 {
                return Err(SemanticScholarError::NotFound);
            }
            if status == 429 {
                return Err(SemanticScholarError::RateLimited);
            }
            if !(200..300).contains(&status) {
                let body = resp.text().unwrap_or_default();
                return Err(SemanticScholarError::Status(status, body));
            }
            let paper: Value = resp
                .json()
                .map_err(|e| SemanticScholarError::Json(e.to_string()))?;
            parse_s2_paper(&paper)
        })
    }

    /// Searches Semantic Scholar by title (and optional author) and verifies candidate match.
    pub fn search_bibliographic(
        &self,
        title: &str,
        author: &str,
    ) -> Result<Option<SemanticScholarMetadata>, SemanticScholarError> {
        let trimmed_title = title.trim();
        if trimmed_title.is_empty() {
            return Ok(None);
        }
        let query_str = if !author.trim().is_empty()
            && crate::text_utils::is_plausible_author_name(author.trim())
        {
            format!("{trimmed_title} {}", author.trim())
        } else {
            trimmed_title.to_string()
        };

        let client = self.client.clone();
        let api_key = self.api_key.clone();
        let title_owned = trimmed_title.to_string();
        let author_owned = author.trim().to_string();

        crate::run_blocking_safe(move || {
            wait_for_s2_rate_limit();
            let mut req = client
                .get("https://api.semanticscholar.org/graph/v1/paper/search")
                .query(&[
                    ("query", query_str.as_str()),
                    ("limit", "5"),
                    ("fields", S2_SEARCH_FIELDS),
                ]);
            if let Some(ref key) = api_key {
                req = req.header("x-api-key", key.as_str());
            }
            let resp = req.send()?;
            let status = resp.status().as_u16();
            if status == 429 {
                return Err(SemanticScholarError::RateLimited);
            }
            if !(200..300).contains(&status) {
                let body = resp.text().unwrap_or_default();
                return Err(SemanticScholarError::Status(status, body));
            }
            let body_val: Value = resp
                .json()
                .map_err(|e| SemanticScholarError::Json(e.to_string()))?;
            let Some(items) = body_val.get("data").and_then(|v| v.as_array()) else {
                return Ok(None);
            };
            if let Some(best) = select_best_s2_candidate(items, &title_owned, &author_owned) {
                return parse_s2_paper(best).map(Some);
            }
            Ok(None)
        })
    }

    /// Batch-fetches paper metadata for up to 500 DOIs per POST via `/graph/v1/paper/batch`.
    /// Returns a map keyed by lowercased normalized DOI.
    pub fn fetch_works_by_dois(
        &self,
        dois: &[String],
    ) -> std::collections::HashMap<String, SemanticScholarMetadata> {
        let mut out = std::collections::HashMap::new();
        let mut unique = Vec::new();
        let mut seen = HashSet::new();
        for d in dois {
            let norm = normalize_doi(d);
            if !norm.is_empty() && norm.starts_with("10.") && seen.insert(norm.clone()) {
                unique.push(norm);
            }
        }
        if unique.is_empty() {
            return out;
        }

        const BATCH_SIZE: usize = 500;
        const BATCH_FIELDS: &str = "paperId,title,abstract,citationCount,externalIds,year";
        let client = self.client.clone();
        let api_key = self.api_key.clone();

        for chunk in unique.chunks(BATCH_SIZE) {
            let ids: Vec<String> = chunk.iter().map(|d| format!("DOI:{d}")).collect();
            let payload = serde_json::json!({ "ids": ids });
            let client_c = client.clone();
            let api_key_c = api_key.clone();

            let res: Result<Vec<Value>, SemanticScholarError> =
                crate::run_blocking_safe(move || {
                    for attempt in 0..2 {
                        wait_for_s2_rate_limit();
                        let mut req = client_c
                            .post("https://api.semanticscholar.org/graph/v1/paper/batch")
                            .query(&[("fields", BATCH_FIELDS)])
                            .json(&payload);
                        if let Some(ref key) = api_key_c {
                            req = req.header("x-api-key", key.as_str());
                        }
                        let resp = req.send()?;
                        let status = resp.status().as_u16();
                        if status == 429 && attempt == 0 {
                            std::thread::sleep(Duration::from_secs(3));
                            continue;
                        }
                        if status == 429 {
                            return Err(SemanticScholarError::RateLimited);
                        }
                        if !(200..300).contains(&status) {
                            let body = resp.text().unwrap_or_default();
                            return Err(SemanticScholarError::Status(status, body));
                        }
                        return resp
                            .json::<Vec<Value>>()
                            .map_err(|e| SemanticScholarError::Json(e.to_string()));
                    }
                    Err(SemanticScholarError::RateLimited)
                });

            match res {
                Ok(items) => {
                    for (idx, item) in items.into_iter().enumerate() {
                        if item.is_null() {
                            continue;
                        }
                        if let Ok(meta) = parse_s2_paper(&item) {
                            let key = meta
                                .doi
                                .as_deref()
                                .map(normalize_doi)
                                .filter(|d| !d.is_empty())
                                .or_else(|| chunk.get(idx).cloned());
                            if let Some(k) = key {
                                out.insert(k, meta);
                            }
                        }
                    }
                }
                Err(e) => {
                    tracing::warn!("Semantic Scholar batch DOI hydration failed: {e}");
                }
            }
        }

        out
    }
}

/// Parses a Semantic Scholar paper JSON payload into `SemanticScholarMetadata`.
pub fn parse_s2_paper(paper: &Value) -> Result<SemanticScholarMetadata, SemanticScholarError> {
    let raw_title = paper
        .get("title")
        .and_then(|t| t.as_str())
        .unwrap_or("Untitled")
        .trim();
    let title = crate::text_utils::clean_title_html(raw_title);

    let mut authors = Vec::new();
    if let Some(arr) = paper.get("authors").and_then(|a| a.as_array()) {
        for a in arr {
            if let Some(name) = a.get("name").and_then(|n| n.as_str()) {
                let trimmed = name.trim();
                if !trimmed.is_empty() {
                    authors.push(Author::parse(trimmed));
                }
            }
        }
    }

    let year = paper.get("year").and_then(|y| y.as_i64()).map(|y| y as i32);
    let publication_date = paper
        .get("publicationDate")
        .and_then(|d| d.as_str())
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .map(str::to_string)
        .or_else(|| year.map(|y| y.to_string()));

    let venue = paper
        .pointer("/publicationVenue/name")
        .and_then(|v| v.as_str())
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .or_else(|| {
            paper
                .get("venue")
                .and_then(|v| v.as_str())
                .map(str::trim)
                .filter(|s| !s.is_empty())
        })
        .map(crate::text_utils::clean_title_html)
        .filter(|s| !s.is_empty());

    let doi = paper
        .pointer("/externalIds/DOI")
        .and_then(|d| d.as_str())
        .map(normalize_doi)
        .filter(|s| !s.is_empty());

    let arxiv_id = paper
        .pointer("/externalIds/ArXiv")
        .and_then(|a| a.as_str())
        .map(normalize_arxiv_id)
        .filter(|s| !s.is_empty());

    let abstract_text = paper
        .get("abstract")
        .and_then(|a| a.as_str())
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .map(str::to_string);

    let global_citations = paper.get("citationCount").and_then(|c| c.as_i64());
    let paper_id = paper
        .get("paperId")
        .and_then(|id| id.as_str())
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .map(str::to_string);

    let mut references = Vec::new();
    if let Some(ref_arr) = paper.get("references").and_then(|r| r.as_array()) {
        for (i, r_val) in ref_arr.iter().enumerate() {
            let ref_title = r_val
                .get("title")
                .and_then(|t| t.as_str())
                .map(crate::text_utils::clean_title_html)
                .filter(|s| !s.is_empty());
            let ref_doi = r_val
                .pointer("/externalIds/DOI")
                .and_then(|d| d.as_str())
                .map(normalize_doi)
                .filter(|s| !s.is_empty());
            let ref_arxiv = r_val
                .pointer("/externalIds/ArXiv")
                .and_then(|a| a.as_str())
                .map(normalize_arxiv_id)
                .filter(|s| !s.is_empty());

            if ref_title.is_none() && ref_doi.is_none() && ref_arxiv.is_none() {
                continue;
            }

            let ref_year = r_val.get("year").and_then(|y| y.as_i64()).map(|y| y as i32);
            let ref_venue = r_val
                .get("venue")
                .and_then(|v| v.as_str())
                .map(str::trim)
                .filter(|s| !s.is_empty())
                .map(str::to_string);

            let mut ref_authors = Vec::new();
            if let Some(a_arr) = r_val.get("authors").and_then(|a| a.as_array()) {
                for a_val in a_arr {
                    if let Some(name) = a_val.get("name").and_then(|n| n.as_str()) {
                        let trimmed = name.trim();
                        if !trimmed.is_empty() {
                            ref_authors.push(Author::parse(trimmed));
                        }
                    }
                }
            }

            let id = if let Some(ref d) = ref_doi {
                format!("doi:{}", d.to_lowercase())
            } else if let Some(ref a) = ref_arxiv {
                format!("arxiv:{}", a.to_lowercase())
            } else if let Some(ref t) = ref_title {
                let norm: String = t
                    .to_lowercase()
                    .chars()
                    .filter(|c| c.is_alphanumeric())
                    .collect();
                format!("s2_ref:{}:{}", ref_year.unwrap_or(0), norm)
            } else {
                format!("s2_ref:{i}")
            };

            let mut node = ReferenceNode {
                id,
                raw_citation: None,
                title: ref_title,
                authors: ref_authors,
                year: ref_year,
                venue: ref_venue,
                venue_short: None,
                doi: ref_doi,
                arxiv_id: ref_arxiv,
                resolved_document_id: None,
                simhash: None,
                abstract_text: None,
                global_citations: None,
            };
            node.simhash = Some(node.calculate_simhash());
            references.push(node);
        }
    }

    Ok(SemanticScholarMetadata {
        title,
        authors,
        publication_date,
        year,
        venue,
        publisher: None,
        doi,
        arxiv_id,
        abstract_text,
        global_citations,
        references,
        paper_id,
    })
}

fn author_matches_s2(item: &Value, author_trimmed: &str) -> bool {
    let Some(authors) = item.get("authors").and_then(|a| a.as_array()) else {
        return false;
    };
    let target_lower = author_trimmed.to_lowercase();
    authors.iter().any(|entry| {
        let name = entry
            .get("name")
            .and_then(|n| n.as_str())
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

/// Selects the best verified Semantic Scholar candidate matching `title` and `author`.
pub fn select_best_s2_candidate<'a>(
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
        let author_matched = has_author && author_matches_s2(item, author_trimmed);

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
                    .get("citationCount")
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
    fn test_parse_s2_paper_with_uppercase_doi_and_references() {
        let payload = json!({
            "paperId": "6d7c3fcaad9a43c2156880e5b886ac9909a4896b",
            "title": "Linearized inversion: a significant step beyond pre-stack migration",
            "year": 1989,
            "publicationDate": "1989-11-01",
            "venue": "",
            "publicationVenue": { "name": "Geophysical Journal International" },
            "citationCount": 33,
            "abstract": "We analyze linearized seismic inversion.",
            "externalIds": {
                "DOI": "10.1111/J.1365-246X.1989.TB01700.X",
                "ArXiv": "1706.03762"
            },
            "authors": [
                { "authorId": "1", "name": "A. Bourgeois" },
                { "authorId": "2", "name": "P. Lailly" }
            ],
            "references": [
                {
                    "title": "The seismic inverse problem as a sequence of before stack migrations",
                    "year": 1983,
                    "venue": "Conference on Inverse Scattering",
                    "authors": [{ "name": "Patrick Lailly" }],
                    "externalIds": { "DOI": "10.1137/1.9781611979312.11" }
                },
                {
                    "title": null,
                    "externalIds": null
                }
            ]
        });

        let meta = parse_s2_paper(&payload).expect("parse s2 paper");
        assert_eq!(
            meta.doi.as_deref(),
            Some("10.1111/j.1365-246x.1989.tb01700.x")
        );
        assert_eq!(meta.arxiv_id.as_deref(), Some("1706.03762"));
        assert_eq!(
            meta.venue.as_deref(),
            Some("Geophysical Journal International")
        );
        assert_eq!(meta.authors.len(), 2);
        assert_eq!(meta.authors[1].last_name, "Lailly");
        assert_eq!(meta.global_citations, Some(33));
        assert_eq!(meta.references.len(), 1);
        assert_eq!(
            meta.references[0].doi.as_deref(),
            Some("10.1137/1.9781611979312.11")
        );
        assert!(meta.references[0].simhash.is_some());
    }

    #[test]
    fn test_parse_s2_paper_handles_null_references() {
        let payload = json!({
            "paperId": "abc",
            "title": "Sample Paper",
            "year": 2020,
            "venue": "ICLR",
            "authors": [{ "name": "Jane Doe" }],
            "references": null
        });
        let meta = parse_s2_paper(&payload).expect("parse s2 paper with null refs");
        assert!(meta.references.is_empty());
        assert_eq!(meta.venue.as_deref(), Some("ICLR"));
    }

    #[test]
    fn test_select_best_s2_candidate() {
        let items = vec![
            json!({
                "title": "Unrelated Paper About Biology",
                "citationCount": 200,
                "authors": [{ "name": "Alice Smith" }]
            }),
            json!({
                "title": "Attention Is All You Need",
                "citationCount": 99999,
                "authors": [{ "name": "Ashish Vaswani" }]
            }),
        ];

        let found = select_best_s2_candidate(&items, "Attention Is All You Need", "Vaswani");
        assert!(found.is_some());
        assert_eq!(
            found.unwrap().get("title").and_then(|v| v.as_str()),
            Some("Attention Is All You Need")
        );

        let none = select_best_s2_candidate(&items, "Completely Different Title", "Vaswani");
        assert!(none.is_none());
    }
}
