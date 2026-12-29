use crate::http_client::send_with_global_backoff;
use crate::model::{Author, ReferenceNode};
use crate::publisher::normalize_publisher;
use serde_json::Value;
use std::sync::Mutex;
use std::time::{Duration, Instant};

static LAST_CROSSREF_REQ: Mutex<Option<Instant>> = Mutex::new(None);
const CROSSREF_MIN_SPACING: Duration = Duration::from_millis(200);
const CROSSREF_MAX_RETRIES: usize = 3;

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
            Some("Mouse/0.1 (https://github.com/cako/mouse; mailto:mouse-app@users.noreply.github.com)"),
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
            let resp = send_with_global_backoff(
                "crossref",
                &LAST_CROSSREF_REQ,
                CROSSREF_MIN_SPACING,
                CROSSREF_MAX_RETRIES,
                || client.get(&url),
            )?;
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
        self.search_bibliographic_inner(title, author, false)
    }

    /// Searches CrossRef for book-level works matching `title` and `author`.
    pub fn search_book(
        &self,
        title: &str,
        author: &str,
    ) -> Result<Option<CrossRefMetadata>, CrossRefError> {
        self.search_bibliographic_inner(title, author, true)
    }

    fn search_bibliographic_inner(
        &self,
        title: &str,
        author: &str,
        books_only: bool,
    ) -> Result<Option<CrossRefMetadata>, CrossRefError> {
        let client = self.client.clone();
        let title_s = title.to_string();
        let author_s = author.to_string();

        crate::run_blocking_safe(move || {
            let url = "https://api.crossref.org/works";

            let search_with_author =
                |auth_opt: Option<&str>| -> Result<Option<Value>, CrossRefError> {
                    let resp = send_with_global_backoff(
                        "crossref",
                        &LAST_CROSSREF_REQ,
                        CROSSREF_MIN_SPACING,
                        CROSSREF_MAX_RETRIES,
                        || {
                            let mut req = client
                                .get(url)
                                .query(&[("query.title", title_s.as_str()), ("rows", "5")]);
                            if books_only {
                                req = req.query(&[(
                                    "filter",
                                    "type:book,type:monograph,type:edited-book,type:reference-book",
                                )]);
                            }
                            if let Some(a) = auth_opt {
                                req = req.query(&[("query.author", a)]);
                            }
                            req
                        },
                    )?;
                    if !resp.status().is_success() {
                        return Ok(None);
                    }
                    let body_val: Value = resp
                        .json()
                        .map_err(|e| CrossRefError::Json(e.to_string()))?;
                    Ok(Some(body_val))
                };

            let author_trimmed = author_s.trim();
            let has_author = !author_trimmed.is_empty()
                && crate::text_utils::is_plausible_author_name(author_trimmed);

            if has_author {
                if let Some(body_val) = search_with_author(Some(author_trimmed))? {
                    if let Some(items) = body_val
                        .pointer("/message/items")
                        .and_then(|v| v.as_array())
                    {
                        if let Some(best) = select_best_crossref_candidate(
                            items,
                            &title_s,
                            author_trimmed,
                            has_author,
                            books_only,
                        ) {
                            return parse_crossref_message(best).map(Some);
                        }
                    }
                }
            }

            // Fall back to a title-only query when the author-filtered query returned no
            // valid candidate (e.g. CrossRef missed a diacritic like Hörmander vs Hormander).
            if let Some(body_val) = search_with_author(None)? {
                if let Some(items) = body_val
                    .pointer("/message/items")
                    .and_then(|v| v.as_array())
                {
                    if let Some(best) = select_best_crossref_candidate(
                        items,
                        &title_s,
                        author_trimmed,
                        has_author,
                        books_only,
                    ) {
                        return parse_crossref_message(best).map(Some);
                    }
                }
            }

            Ok(None)
        })
    }

    /// Fetches book metadata by ISBN via CrossRef `/works?filter=isbn:{isbn},type:...`.
    pub fn fetch_by_isbn(&self, isbn: &str) -> Result<Option<CrossRefMetadata>, CrossRefError> {
        let Some(clean_isbn) = crate::isbn::normalize_isbn(isbn) else {
            return Ok(None);
        };
        let client = self.client.clone();

        crate::run_blocking_safe(move || {
            let filter_val = format!(
                "isbn:{clean_isbn},type:book,type:monograph,type:edited-book,type:reference-book,type:book-series,type:book-set"
            );
            let resp = send_with_global_backoff(
                "crossref",
                &LAST_CROSSREF_REQ,
                CROSSREF_MIN_SPACING,
                CROSSREF_MAX_RETRIES,
                || {
                    client
                        .get("https://api.crossref.org/works")
                        .query(&[("filter", filter_val.as_str()), ("rows", "5")])
                },
            )?;
            let status = resp.status();
            if status.as_u16() == 404 {
                return Ok(None);
            }
            if !status.is_success() {
                let body = resp.text().unwrap_or_default();
                return Err(CrossRefError::Status(status.as_u16(), body));
            }
            let body_val: Value = resp
                .json()
                .map_err(|e| CrossRefError::Json(e.to_string()))?;
            let Some(items) = body_val
                .pointer("/message/items")
                .and_then(|v| v.as_array())
            else {
                return Ok(None);
            };

            let best = items
                .iter()
                .filter(|item| {
                    let work_type = item.get("type").and_then(|t| t.as_str()).unwrap_or("");
                    let title = item
                        .get("title")
                        .and_then(|t| t.as_array())
                        .and_then(|a| a.first())
                        .and_then(|s| s.as_str())
                        .unwrap_or("");
                    book_work_rank(work_type) > 0 && !is_generic_book_part_title(title)
                })
                .max_by_key(|item| {
                    let work_type = item.get("type").and_then(|t| t.as_str()).unwrap_or("");
                    book_work_rank(work_type)
                });
            if let Some(item) = best {
                return parse_crossref_message(item).map(Some);
            }
            Ok(None)
        })
    }
}

fn select_best_crossref_candidate<'a>(
    items: &'a [Value],
    title_s: &str,
    author_trimmed: &str,
    has_author: bool,
    books_only: bool,
) -> Option<&'a Value> {
    let folded_orig = crate::text_utils::fold_diacritics_lowercase(title_s);
    let norm_orig: String = folded_orig
        .chars()
        .filter(|c| c.is_alphanumeric())
        .collect();
    let words_orig: std::collections::HashSet<String> = folded_orig
        .split(|c: char| !c.is_alphanumeric())
        .filter(|w| w.len() > 2)
        .map(|w| w.to_string())
        .collect();
    let folded_author = crate::text_utils::fold_diacritics_lowercase(author_trimmed);

    struct Candidate<'a> {
        item: &'a Value,
        exact_title: bool,
        valid_substring: bool,
        dice: f64,
        score: f64,
        author_matched: bool,
        is_journal: bool,
        book_rank: u8,
    }

    let mut candidates = Vec::new();

    for item in items {
        let cand_title = match item
            .get("title")
            .and_then(|t| t.as_array())
            .and_then(|a| a.first())
            .and_then(|s| s.as_str())
        {
            Some(t) => t,
            None => continue,
        };

        let work_type = item.get("type").and_then(|t| t.as_str()).unwrap_or("");
        let book_rank = book_work_rank(work_type);
        if books_only && (book_rank == 0 || is_generic_book_part_title(cand_title)) {
            continue;
        }

        let score = item.get("score").and_then(|s| s.as_f64()).unwrap_or(0.0);
        let folded_cand = crate::text_utils::fold_diacritics_lowercase(cand_title);
        let norm_cand: String = folded_cand
            .chars()
            .filter(|c| c.is_alphanumeric())
            .collect();

        let words_cand: std::collections::HashSet<String> = folded_cand
            .split(|c: char| !c.is_alphanumeric())
            .filter(|w| w.len() > 2)
            .map(|w| w.to_string())
            .collect();
        let matches = words_orig.intersection(&words_cand).count();
        let total_words = words_orig.len() + words_cand.len();
        let dice = if total_words > 0 {
            (2.0 * matches as f64) / (total_words as f64)
        } else {
            0.0
        };

        let len_ratio = if !norm_cand.is_empty() && !norm_orig.is_empty() {
            (norm_cand.len().min(norm_orig.len()) as f64)
                / (norm_cand.len().max(norm_orig.len()) as f64)
        } else {
            0.0
        };
        let substring_title = (norm_cand.contains(&norm_orig) || norm_orig.contains(&norm_cand))
            && !norm_orig.is_empty();

        let author_matched = if has_author {
            item.get("author")
                .and_then(|a| a.as_array())
                .map(|arr| {
                    arr.iter().any(|author_val| {
                        let fam = author_val
                            .get("family")
                            .and_then(|f| f.as_str())
                            .unwrap_or("");
                        let full = author_val
                            .get("name")
                            .and_then(|n| n.as_str())
                            .unwrap_or("");
                        if fam.is_empty() && full.is_empty() {
                            return false;
                        }
                        let folded_fam = crate::text_utils::fold_diacritics_lowercase(fam);
                        let folded_full = crate::text_utils::fold_diacritics_lowercase(full);
                        folded_fam == folded_author
                            || (!folded_fam.is_empty()
                                && folded_author
                                    .split(|c: char| !c.is_alphanumeric())
                                    .any(|w| w == folded_fam))
                            || (!folded_full.is_empty()
                                && (folded_full == folded_author
                                    || folded_full.contains(&folded_author)))
                    })
                })
                .unwrap_or(false)
        } else {
            false
        };

        let is_journal = work_type == "journal-article";

        let exact_title = norm_cand == norm_orig;
        let valid_substring = substring_title
            && (len_ratio >= 0.60 || (has_author && author_matched && len_ratio >= 0.40));

        let is_valid = if books_only && has_author && !author_matched {
            false
        } else if exact_title {
            !has_author || author_matched
        } else if has_author {
            if !author_matched {
                false
            } else {
                score >= 20.0 && (valid_substring || dice >= 0.85)
            }
        } else {
            score >= 25.0 && ((valid_substring && dice >= 0.70) || dice >= 0.85)
        };

        if is_valid {
            candidates.push(Candidate {
                item,
                exact_title,
                valid_substring,
                dice,
                score,
                author_matched,
                is_journal,
                book_rank,
            });
        }
    }

    // Rank candidates:
    // 1. Exact title match
    // 2. Author match
    // 3. Book-level type (when books_only) or journal article over proceedings
    // 4. Substring title match
    // 5. Higher Dice word similarity
    // 6. CrossRef relevance score
    candidates.sort_by(|a, b| {
        b.exact_title
            .cmp(&a.exact_title)
            .then_with(|| b.author_matched.cmp(&a.author_matched))
            .then_with(|| {
                if books_only {
                    b.book_rank.cmp(&a.book_rank)
                } else {
                    b.is_journal.cmp(&a.is_journal)
                }
            })
            .then_with(|| b.valid_substring.cmp(&a.valid_substring))
            .then_with(|| {
                b.dice
                    .partial_cmp(&a.dice)
                    .unwrap_or(std::cmp::Ordering::Equal)
            })
            .then_with(|| {
                b.score
                    .partial_cmp(&a.score)
                    .unwrap_or(std::cmp::Ordering::Equal)
            })
    });

    candidates.first().map(|c| c.item)
}

fn book_work_rank(work_type: &str) -> u8 {
    match work_type {
        "book" | "monograph" | "edited-book" | "reference-book" => 2,
        "book-series" | "book-set" => 1,
        _ => 0,
    }
}

fn is_generic_book_part_title(title: &str) -> bool {
    let lower = title.trim().to_ascii_lowercase();
    if matches!(
        lower.as_str(),
        "references"
            | "bibliography"
            | "index"
            | "author index"
            | "subject index"
            | "preface"
            | "foreword"
            | "introduction"
            | "contents"
            | "table of contents"
            | "title page"
            | "frontmatter"
            | "backmatter"
            | "copyright"
            | "book review"
            | "book reviews"
            | "errata"
            | "acknowledgments"
            | "acknowledgements"
            | "glossary"
            | "notation"
            | "exercises"
            | "solutions"
            | "list of figures"
            | "list of tables"
    ) {
        return true;
    }

    ["chapter ", "appendix ", "part ", "section ", "book review"]
        .iter()
        .any(|prefix| lower.starts_with(prefix))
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

            let (parsed_title, parsed_authors, parsed_year, parsed_venue, parsed_doi, parsed_arxiv) =
                if let Some(ref raw) = raw_citation {
                    let p = crate::citation_parser::parse_citation_string(raw);
                    (p.title, p.authors, p.year, p.venue, p.doi, p.arxiv_id)
                } else {
                    (None, Vec::new(), None, None, None, None)
                };

            let final_title = ref_title.or(parsed_title);
            let final_authors = if let Some(a) = ref_author {
                vec![a]
            } else {
                parsed_authors
            };
            let final_year = ref_year.or(parsed_year);
            let final_venue = ref_venue.or(parsed_venue);
            let final_doi = ref_doi.or(parsed_doi);
            let final_arxiv = parsed_arxiv;

            let simhash = crate::simhash::compute_paper_simhash(
                final_title.as_deref().unwrap_or(""),
                final_authors.first().map(|a| a.last_name.as_str()),
                final_year,
            );

            let id = if let Some(d) = &final_doi {
                format!("doi:{}", d.to_lowercase())
            } else if let Some(t) = &final_title {
                let norm = t
                    .to_lowercase()
                    .chars()
                    .filter(|c| c.is_alphanumeric())
                    .collect::<String>();
                format!("ref:{}:{}", final_year.unwrap_or(0), norm)
            } else {
                format!("ref:{}:{i}", doi.as_deref().unwrap_or("anon"))
            };

            references.push(ReferenceNode {
                id,
                raw_citation,
                title: final_title,
                authors: final_authors,
                year: final_year,
                venue: final_venue,
                venue_short: None,
                doi: final_doi,
                arxiv_id: final_arxiv,
                resolved_document_id: None,
                simhash: Some(simhash),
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
    #[ignore = "hits live CrossRef API"]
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
    #[ignore = "hits live CrossRef API"]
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

    #[test]
    #[ignore = "hits live CrossRef API"]
    fn test_search_bibliographic_alkhalifah() {
        let client = CrossRefClient::new();
        let res = client
            .search_bibliographic(
                "Velocity analysis for transversely isotropic media",
                "Alkhalifah",
            )
            .unwrap();
        assert!(res.is_some());
        let meta = res.unwrap();
        assert_eq!(meta.doi.as_deref(), Some("10.1190/1.1443888"));
        assert!(
            meta.venue.as_deref().unwrap_or("").contains("Geophysics"),
            "Expected Geophysics venue, got: {:?}",
            meta.venue
        );
        assert!(meta.authors.iter().any(|a| a.last_name == "Alkhalifah"));
        assert!(meta.authors.iter().any(|a| a.last_name == "Tsvankin"));
    }

    #[test]
    #[ignore = "hits live CrossRef API"]
    fn test_search_bibliographic_rejects_spurious_real_numbers_overlap() {
        let client = CrossRefClient::new();
        let res = client
            .search_bibliographic("How Real are the Real Numbers", "Sher")
            .unwrap();
        assert!(
            res.is_none(),
            "Expected no spurious match for Jeremy Sher's 1999 paper, but got: {:?}",
            res
        );
    }

    #[test]
    fn test_book_work_rank_and_generic_part_titles() {
        assert_eq!(book_work_rank("book"), 2);
        assert_eq!(book_work_rank("monograph"), 2);
        assert_eq!(book_work_rank("edited-book"), 2);
        assert_eq!(book_work_rank("reference-book"), 2);
        assert_eq!(book_work_rank("book-series"), 1);
        assert_eq!(book_work_rank("book-set"), 1);
        assert_eq!(book_work_rank("book-chapter"), 0);
        assert_eq!(book_work_rank("journal-article"), 0);
        assert_eq!(book_work_rank("other"), 0);

        assert!(is_generic_book_part_title("References"));
        assert!(is_generic_book_part_title("Author Index"));
        assert!(is_generic_book_part_title("Book Review"));
        assert!(is_generic_book_part_title(
            "Chapter 14: Classical Mechanics"
        ));
        assert!(is_generic_book_part_title("Appendix D: Rough-Background"));
        assert!(is_generic_book_part_title("Preface"));
        assert!(is_generic_book_part_title("Introduction"));
        assert!(!is_generic_book_part_title("Introduction to Algorithms"));
        assert!(!is_generic_book_part_title(
            "A History of Western Philosophy"
        ));
    }

    #[test]
    fn test_select_best_crossref_candidate_folds_author_diacritics() {
        let items = vec![
            serde_json::json!({
                "DOI": "10.1007/978-3-662-03030-1_2",
                "type": "book-chapter",
                "title": ["Fourier Integral Operators. I"],
                "author": [{"given": "Lars", "family": "Hörmander"}],
                "score": 80.0
            }),
            serde_json::json!({
                "DOI": "10.1007/bf02392052",
                "type": "journal-article",
                "title": ["Fourier integral operators. I"],
                "author": [{"given": "Lars", "family": "Hörmander"}],
                "score": 79.0
            }),
        ];

        let best = select_best_crossref_candidate(
            &items,
            "Fourier integral operators. I",
            "Hormander",
            true,
            false,
        )
        .expect("should match Hörmander when query author is ASCII Hormander");
        assert_eq!(best["DOI"], "10.1007/bf02392052");
    }

    #[test]
    fn test_select_best_crossref_candidate_rejects_scale_vs_monoscale() {
        let items = vec![serde_json::json!({
            "DOI": "10.1029/2001gl013020",
            "type": "journal-article",
            "title": ["Seismic facies characterization by monoscale analysis"],
            "author": [
                {"given": "Felix J.", "family": "Herrmann"},
                {"given": "William J.", "family": "Lyons"},
                {"given": "Colin P.", "family": "Stark"}
            ],
            "score": 85.0
        })];

        let best = select_best_crossref_candidate(
            &items,
            "Seismic Facies Characterization By Scale Analysis",
            "Herrmann",
            true,
            false,
        );
        assert!(
            best.is_none(),
            "Expected scale vs monoscale title mismatch to be rejected, got: {:?}",
            best
        );
    }

    #[test]
    #[ignore = "hits live CrossRef API"]
    fn test_fetch_by_isbn_rejects_book_chapters() {
        let client = CrossRefClient::new();
        // Vermeer 9781560803034 only has SEG chapter entries ("References") on CrossRef
        let res = client.fetch_by_isbn("9781560803034").unwrap();
        if let Some(meta) = res {
            assert!(!is_generic_book_part_title(&meta.title));
        }
    }
}
