use crate::model::{Author, ReferenceNode};
use crate::publisher::normalize_publisher;
use serde_json::Value;

#[derive(Debug, Clone)]
pub struct CrossRefMetadata {
    pub title: String,
    pub authors: Vec<Author>,
    pub publication_date: Option<String>,
    pub year: Option<i32>,
    pub venue: Option<String>,
    pub publisher: Option<String>,
    pub doi: Option<String>,
    pub author_keywords: Vec<String>,
    pub references: Vec<ReferenceNode>,
    pub abstract_text: Option<String>,
    pub global_citations: Option<i64>,
}

#[derive(Debug)]
pub enum CrossRefError {
    Network(String),
    Status(u16, String),
    Json(String),
    NotFound,
}

impl From<reqwest::Error> for CrossRefError {
    fn from(e: reqwest::Error) -> Self {
        CrossRefError::Network(e.to_string())
    }
}

pub struct CrossRefClient {
    client: reqwest::blocking::Client,
}

impl Default for CrossRefClient {
    fn default() -> Self {
        Self::new()
    }
}

impl CrossRefClient {
    pub fn new() -> Self {
        let client = crate::create_blocking_http_client(
            12,
            Some("Mouse/0.1 (https://github.com/cdacosta/mouse; mailto:mouse-app@users.noreply.github.com)"),
        );
        Self { client }
    }

    /// Fetches verified metadata by DOI from CrossRef REST API
    pub fn fetch_by_doi(&self, doi: &str) -> Result<CrossRefMetadata, CrossRefError> {
        let clean_doi = doi
            .trim()
            .trim_start_matches("https://doi.org/")
            .trim_start_matches("http://doi.org/");
        let url = format!("https://api.crossref.org/works/{clean_doi}");
        let client = self.client.clone();

        crate::run_blocking_safe(move || {
            let resp = client.get(&url).send()?;
            let status = resp.status();
            if !status.is_success() {
                let body = resp.text().unwrap_or_default();
                return Err(CrossRefError::Status(status.as_u16(), body));
            }

            let body_val: Value = resp
                .json()
                .map_err(|e| CrossRefError::Json(e.to_string()))?;
            let message = body_val.get("message").ok_or(CrossRefError::NotFound)?;
            parse_crossref_message(message)
        })
    }

    /// Searches CrossRef by bibliographic query (title and author)
    pub fn search_bibliographic(
        &self,
        title: &str,
        author: &str,
    ) -> Result<Option<CrossRefMetadata>, CrossRefError> {
        let client = self.client.clone();
        let title_s = title.to_string();
        let author_s = author.to_string();

        crate::run_blocking_safe(move || {
            let url = "https://api.crossref.org/works";
            let resp = client
                .get(url)
                .query(&[
                    ("query.bibliographic", title_s.as_str()),
                    ("query.author", author_s.as_str()),
                    ("rows", "1"),
                ])
                .send()?;

            if !resp.status().is_success() {
                return Ok(None);
            }

            let body_val: Value = resp
                .json()
                .map_err(|e| CrossRefError::Json(e.to_string()))?;
            if let Some(items) = body_val
                .pointer("/message/items")
                .and_then(|v| v.as_array())
            {
                if let Some(top_item) = items.first() {
                    // Verify candidate title similarity
                    if let Some(top_title) = top_item
                        .get("title")
                        .and_then(|t| t.as_array())
                        .and_then(|a| a.first())
                        .and_then(|s| s.as_str())
                    {
                        let score = top_item
                            .get("score")
                            .and_then(|s| s.as_f64())
                            .unwrap_or(0.0);
                        let norm_top = top_title
                            .to_lowercase()
                            .chars()
                            .filter(|c| c.is_alphanumeric())
                            .collect::<String>();
                        let norm_orig = title_s
                            .to_lowercase()
                            .chars()
                            .filter(|c| c.is_alphanumeric())
                            .collect::<String>();
                        let words_orig: Vec<&str> = title_s
                            .split(|c: char| !c.is_alphanumeric())
                            .filter(|w| w.len() > 3)
                            .collect();
                        let words_top: Vec<&str> = top_title
                            .split(|c: char| !c.is_alphanumeric())
                            .filter(|w| w.len() > 3)
                            .collect();
                        let matches = words_orig
                            .iter()
                            .filter(|w| words_top.iter().any(|t| t.eq_ignore_ascii_case(w)))
                            .count();
                        let overlap = if !words_orig.is_empty() {
                            (matches as f64) / (words_orig.len() as f64)
                        } else {
                            0.0
                        };

                        if score >= 20.0
                            && (norm_top.contains(&norm_orig)
                                || norm_orig.contains(&norm_top)
                                || norm_top == norm_orig
                                || overlap >= 0.65)
                        {
                            return parse_crossref_message(top_item).map(Some);
                        }
                    }
                }
            }
            Ok(None)
        })
    }
}

fn parse_crossref_message(message: &Value) -> Result<CrossRefMetadata, CrossRefError> {
    let raw_title = message
        .get("title")
        .and_then(|t| t.as_array())
        .and_then(|arr| arr.first())
        .and_then(|v| v.as_str())
        .unwrap_or("Untitled")
        .trim();
    let title = crate::text_utils::clean_title_html(raw_title);

    let mut authors = Vec::new();
    if let Some(author_arr) = message.get("author").and_then(|a| a.as_array()) {
        for a_val in author_arr {
            let given = a_val
                .get("given")
                .and_then(|g| g.as_str())
                .unwrap_or("")
                .trim();
            let family = a_val
                .get("family")
                .and_then(|f| f.as_str())
                .unwrap_or("")
                .trim();
            if !given.is_empty() || !family.is_empty() {
                authors.push(Author::new(given, family));
            } else if let Some(name) = a_val.get("name").and_then(|n| n.as_str()) {
                authors.push(Author::parse(name));
            }
        }
    }

    // Publication date extraction
    let mut publication_date = None;
    let mut year = None;

    let date_candidates = [
        message.pointer("/published-print/date-parts"),
        message.pointer("/published-online/date-parts"),
        message.pointer("/published/date-parts"),
        message.pointer("/created/date-parts"),
    ];

    for candidate in date_candidates.into_iter().flatten() {
        if let Some(parts_arr) = candidate
            .as_array()
            .and_then(|arr| arr.first())
            .and_then(|p| p.as_array())
        {
            if let Some(y) = parts_arr.first().and_then(|v| v.as_i64()) {
                year = Some(y as i32);
                if parts_arr.len() >= 3 {
                    let m = parts_arr[1].as_i64().unwrap_or(1);
                    let d = parts_arr[2].as_i64().unwrap_or(1);
                    publication_date = Some(format!("{y:04}-{m:02}-{d:02}"));
                } else if parts_arr.len() == 2 {
                    let m = parts_arr[1].as_i64().unwrap_or(1);
                    publication_date = Some(format!("{y:04}-{m:02}"));
                } else {
                    publication_date = Some(format!("{y:04}"));
                }
                break;
            }
        }
    }

    // In CrossRef, container-title is arranged hierarchically from broadest umbrella
    // down to the specific proceedings volume or journal section.
    // Selecting the last entry picks the most specific venue title.
    let venue = message
        .get("container-title")
        .and_then(|c| c.as_array())
        .and_then(|arr| arr.last())
        .and_then(|v| v.as_str())
        .map(|s| crate::text_utils::unescape_html(s.trim()));

    let raw_publisher = message
        .get("publisher")
        .and_then(|p| p.as_str())
        .unwrap_or("");
    let publisher = if !raw_publisher.is_empty() {
        let clean_pub = crate::text_utils::unescape_html(raw_publisher);
        Some(normalize_publisher(&clean_pub))
    } else {
        None
    };

    let doi = message
        .get("DOI")
        .and_then(|d| d.as_str())
        .map(|s| s.trim().to_string());

    let mut author_keywords = Vec::new();
    if let Some(subj_arr) = message.get("subject").and_then(|s| s.as_array()) {
        for subj in subj_arr {
            if let Some(s) = subj.as_str() {
                author_keywords.push(crate::text_utils::unescape_html(s.trim()));
            }
        }
    }

    // Extract reference list for graph edges
    let mut references = Vec::new();
    if let Some(ref_arr) = message.get("reference").and_then(|r| r.as_array()) {
        for (i, r_val) in ref_arr.iter().enumerate() {
            let ref_doi = r_val
                .get("DOI")
                .and_then(|d| d.as_str())
                .map(|s| s.trim().to_string());
            let ref_title = r_val
                .get("article-title")
                .or_else(|| r_val.get("volume-title"))
                .and_then(|t| t.as_str())
                .map(|s| crate::text_utils::unescape_html(s.trim()));
            let ref_author = r_val
                .get("author")
                .and_then(|a| a.as_str())
                .map(Author::parse);
            let ref_year = r_val.get("year").and_then(|y| {
                if let Some(n) = y.as_i64() {
                    Some(n as i32)
                } else if let Some(s) = y.as_str() {
                    s.chars()
                        .filter(|c| c.is_ascii_digit())
                        .collect::<String>()
                        .parse()
                        .ok()
                } else {
                    None
                }
            });
            let ref_venue = r_val
                .get("journal-title")
                .and_then(|j| j.as_str())
                .map(|s| crate::text_utils::unescape_html(s.trim()));
            let raw_citation = r_val
                .get("unstructured")
                .and_then(|u| u.as_str())
                .map(|s| s.trim().to_string());

            let id = if let Some(d) = &ref_doi {
                format!("doi:{}", d.to_lowercase())
            } else if let Some(t) = &ref_title {
                let norm = t
                    .to_lowercase()
                    .chars()
                    .filter(|c| c.is_alphanumeric())
                    .collect::<String>();
                format!("ref:{}:{}", ref_year.unwrap_or(0), norm)
            } else {
                format!("ref:{}:{i}", doi.as_deref().unwrap_or("anon"))
            };

            references.push(ReferenceNode {
                id,
                raw_citation,
                title: ref_title,
                authors: ref_author.into_iter().collect(),
                year: ref_year,
                venue: ref_venue,
                venue_short: None,
                doi: ref_doi,
                arxiv_id: None,
                resolved_document_id: None,
                simhash: None,
                abstract_text: None,
                global_citations: None,
            });
        }
    }

    let abstract_text = message
        .get("abstract")
        .and_then(|a| a.as_str())
        .map(|s| {
            let unescaped = crate::text_utils::unescape_html(s);
            let cleaned = crate::text_utils::strip_html_tags(&unescaped);
            let normalized = cleaned.split_whitespace().collect::<Vec<_>>().join(" ");
            if let Some(rest) = normalized.strip_prefix("Abstract: ") {
                rest.to_string()
            } else if let Some(rest) = normalized.strip_prefix("Abstract ") {
                rest.to_string()
            } else if let Some(rest) = normalized.strip_prefix("ABSTRACT ") {
                rest.to_string()
            } else {
                normalized
            }
        })
        .filter(|s| !s.is_empty());

    let global_citations = message
        .get("is-referenced-by-count")
        .and_then(|c| c.as_i64());

    Ok(CrossRefMetadata {
        title,
        authors,
        publication_date,
        year,
        venue,
        publisher,
        doi,
        author_keywords,
        references,
        abstract_text,
        global_citations,
    })
}

impl std::fmt::Display for CrossRefError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            CrossRefError::Network(s) => write!(f, "Network error: {s}"),
            CrossRefError::Status(c, s) => write!(f, "Status {c}: {s}"),
            CrossRefError::Json(s) => write!(f, "JSON error: {s}"),
            CrossRefError::NotFound => write!(f, "Not found"),
        }
    }
}

impl std::error::Error for CrossRefError {}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_search_bibliographic_valenciano() {
        let client = CrossRefClient::new();
        let res = client
            .search_bibliographic(
                "2-D deconvolution imaging condition for shot-profile migration",
                "Valenciano",
            )
            .unwrap();
        assert!(res.is_some());
        let meta = res.unwrap();
        assert_eq!(meta.doi.as_deref(), Some("10.1190/1.1817454"));
        // Should get the specific proceedings volume, not the IMAGE umbrella
        assert!(
            meta.venue
                .as_deref()
                .unwrap_or("")
                .contains("SEG Technical Program Expanded Abstracts"),
            "Expected SEG Technical Program Expanded Abstracts, got: {:?}",
            meta.venue,
        );
    }

    #[test]
    fn test_search_bibliographic_chang() {
        let client = CrossRefClient::new();
        let res = client
            .search_bibliographic(
                "3-D elastic prestack, reverse-time depth migration",
                "Chang",
            )
            .unwrap();
        assert!(res.is_some());
        let meta = res.unwrap();
        assert_eq!(meta.doi.as_deref(), Some("10.1190/1.1443620"));
    }
}
