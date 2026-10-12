use crate::model::{Author, ReferenceNode};
use crate::publisher::normalize_publisher;
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::path::Path;

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct LlmExtractedMetadata {
    pub title: String,
    pub authors: Vec<Author>,
    pub publication_date: Option<String>,
    pub year: Option<i32>,
    pub venue: Option<String>,
    pub author_keywords: Vec<String>,
    pub publisher: Option<String>,
    pub doi: Option<String>,
    pub arxiv_id: Option<String>,
    pub references: Vec<ReferenceNode>,
}

#[derive(Debug)]
pub enum LlmError {
    NoApiKey,
    Network(String),
    Status(u16, String),
    Json(String),
}

impl std::fmt::Display for LlmError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            LlmError::NoApiKey => write!(f, "No GEMINI_API_KEY found in environment or .env"),
            LlmError::Network(s) => write!(f, "Network error: {s}"),
            LlmError::Status(c, s) => write!(f, "API status {c}: {s}"),
            LlmError::Json(s) => write!(f, "JSON error: {s}"),
        }
    }
}

impl std::error::Error for LlmError {}

pub struct GeminiExtractor {
    api_key: String,
    client: reqwest::blocking::Client,
    model: String,
}

impl GeminiExtractor {
    /// Initializes GeminiExtractor with key from environment or `.env`
    pub fn new() -> Result<Self, LlmError> {
        let api_key = find_gemini_api_key().ok_or(LlmError::NoApiKey)?;
        let client = crate::create_blocking_http_client(20, None);

        Ok(Self {
            api_key,
            client,
            model: "gemini-flash-lite-latest".to_string(),
        })
    }

    /// Single-shot comprehensive metadata & references extraction to minimize token cost and API calls.
    pub fn extract(&self, text_snippet: &str) -> Result<LlmExtractedMetadata, LlmError> {
        // Limit snippet to first ~6,000 chars to minimize latency and tokens
        let clean_snippet = if text_snippet.len() > 6000 {
            &text_snippet[..6000]
        } else {
            text_snippet
        };
        let prompt = format!(
            "You are an expert academic paper metadata extractor. Analyze the following text extracted from a research paper (header, front matter, and bibliography/references section).\n\
Extract ALL requested fields into a clean JSON object.\n\
Strictly return ONLY a valid JSON object matching this schema:\n\
{{\n\
  \"title\": \"Exact paper title\",\n\
  \"authors\": [\n\
    {{\"first_name\": \"First Middle\", \"last_name\": \"Last\"}}\n\
  ],\n\
  \"publication_date\": \"YYYY-MM-DD or YYYY-MM or YYYY\",\n\
  \"year\": 2013,\n\
  \"venue\": \"Conference, Journal, or Workshop name\",\n\
  \"author_keywords\": [\"keyword1\", \"keyword2\"],\n\
  \"publisher\": \"Publisher organization (e.g. IEEE, SBGf, SEG, Elsevier, Springer)\",\n\
  \"doi\": \"10.xxxx/... or null\",\n\
  \"arxiv_id\": \"arXiv ID or null\",\n\
  \"references\": [\n\
    {{\n\
      \"title\": \"Cited title\",\n\
      \"authors\": [{{\"first_name\": \"First\", \"last_name\": \"Last\"}}],\n\
      \"year\": 2010,\n\
      \"venue\": \"Cited venue or journal\",\n\
      \"doi\": \"DOI or null\",\n\
      \"raw_citation\": \"Unstructured citation text\"\n\
    }}\n\
  ]\n\
}}\n\n\
PAPER TEXT:\n\
---\n\
{clean_snippet}\n\
---"
        );

        let url = format!(
            "https://generativelanguage.googleapis.com/v1beta/models/{}:generateContent?key={}",
            self.model, self.api_key
        );

        let body = json!({
            "contents": [
                {
                    "parts": [
                        { "text": prompt }
                    ]
                }
            ],
            "generationConfig": {
                "responseMimeType": "application/json"
            }
        });

        let client = self.client.clone();
        let resp = crate::run_blocking_safe(move || {
            client
                .post(&url)
                .json(&body)
                .send()
                .map_err(|e| LlmError::Network(e.to_string()))
        })?;

        if !resp.status().is_success() {
            let code = resp.status().as_u16();
            let err_txt = resp.text().unwrap_or_default();
            return Err(LlmError::Status(code, err_txt));
        }

        let resp_json: Value = resp.json().map_err(|e| LlmError::Json(e.to_string()))?;

        let text_part = resp_json
            .pointer("/candidates/0/content/parts/0/text")
            .and_then(|t| t.as_str())
            .ok_or_else(|| {
                LlmError::Json("Missing candidate text in Gemini response".to_string())
            })?;

        let parsed: Value = serde_json::from_str(text_part).map_err(|e| {
            LlmError::Json(format!("Failed to parse LLM JSON: {e} - Raw: {text_part}"))
        })?;

        parse_llm_json(&parsed)
    }

    /// Batch extraction for multiple papers in a single API call to save money and latency.
    pub fn batch_extract(
        &self,
        snippets: &[(&str, &str)],
    ) -> Result<Vec<(String, LlmExtractedMetadata)>, LlmError> {
        if snippets.is_empty() {
            return Ok(Vec::new());
        }

        // If only 1, use single extract
        if snippets.len() == 1 {
            let (id, text) = snippets[0];
            let meta = self.extract(text)?;
            return Ok(vec![(id.to_string(), meta)]);
        }

        let mut papers_payload = Vec::new();
        for (id, text) in snippets {
            papers_payload.push(json!({
                "paper_id": id,
                "text": text,
            }));
        }

        let prompt = format!(
            "You are an expert academic paper metadata extractor. Analyze the following batch of research papers.\n\
Extract ALL metadata and references for EACH paper into a JSON array.\n\
Schema:\n\
[\n\
  {{\n\
    \"paper_id\": \"...\",\n\
    \"title\": \"Exact title\",\n\
    \"authors\": [{{\"first_name\": \"...\", \"last_name\": \"...\"}}],\n\
    \"publication_date\": \"YYYY-MM-DD or YYYY\",\n\
    \"year\": 2020,\n\
    \"venue\": \"...\",\n\
    \"author_keywords\": [\"...\"],\n\
    \"publisher\": \"...\",\n\
    \"doi\": \"... or null\",\n\
    \"arxiv_id\": \"... or null\",\n\
    \"references\": [\n\
      {{\"title\": \"...\", \"authors\": [{{\"first_name\": \"...\", \"last_name\": \"...\"}}], \"year\": 2010, \"venue\": \"...\", \"doi\": null, \"raw_citation\": \"...\"}}\n\
    ]\n\
  }}\n\
]\n\n\
PAPERS BATCH:\n\
{}",
            serde_json::to_string_pretty(&papers_payload).unwrap_or_default()
        );

        let url = format!(
            "https://generativelanguage.googleapis.com/v1beta/models/{}:generateContent?key={}",
            self.model, self.api_key
        );

        let body = json!({
            "contents": [
                {
                    "parts": [
                        { "text": prompt }
                    ]
                }
            ],
            "generationConfig": {
                "responseMimeType": "application/json"
            }
        });

        let client = self.client.clone();
        let resp = crate::run_blocking_safe(move || {
            client
                .post(&url)
                .json(&body)
                .send()
                .map_err(|e| LlmError::Network(e.to_string()))
        })?;

        if !resp.status().is_success() {
            return Err(LlmError::Status(
                resp.status().as_u16(),
                resp.text().unwrap_or_default(),
            ));
        }

        let resp_json: Value = resp.json().map_err(|e| LlmError::Json(e.to_string()))?;
        let text_part = resp_json
            .pointer("/candidates/0/content/parts/0/text")
            .and_then(|t| t.as_str())
            .ok_or_else(|| LlmError::Json("Missing candidate text".to_string()))?;

        let parsed_arr: Value = serde_json::from_str(text_part)
            .map_err(|e| LlmError::Json(format!("Failed to parse batch JSON: {e}")))?;

        let mut results = Vec::new();
        if let Some(arr) = parsed_arr.as_array() {
            for item in arr {
                let p_id = item
                    .get("paper_id")
                    .and_then(|p| p.as_str())
                    .unwrap_or("unknown")
                    .to_string();
                if let Ok(meta) = parse_llm_json(item) {
                    results.push((p_id, meta));
                }
            }
        }

        Ok(results)
    }
}

fn parse_llm_json(parsed: &Value) -> Result<LlmExtractedMetadata, LlmError> {
    let title = parsed
        .get("title")
        .and_then(|t| t.as_str())
        .unwrap_or("Untitled")
        .trim()
        .to_string();

    let mut authors = Vec::new();
    if let Some(arr) = parsed.get("authors").and_then(|a| a.as_array()) {
        for a_val in arr {
            if let Some(s) = a_val.as_str() {
                authors.push(Author::parse(s));
            } else {
                let first = a_val
                    .get("first_name")
                    .or_else(|| a_val.get("first"))
                    .and_then(|f| f.as_str())
                    .unwrap_or("")
                    .trim();
                let last = a_val
                    .get("last_name")
                    .or_else(|| a_val.get("last"))
                    .and_then(|l| l.as_str())
                    .unwrap_or("")
                    .trim();
                if !first.is_empty() || !last.is_empty() {
                    authors.push(Author::new(first, last));
                }
            }
        }
    }

    let publication_date = parsed
        .get("publication_date")
        .and_then(|d| d.as_str())
        .map(|s| s.trim().to_string());
    let year = parsed
        .get("year")
        .and_then(|y| y.as_i64())
        .map(|n| n as i32);
    let venue = parsed
        .get("venue")
        .and_then(|v| v.as_str())
        .map(|s| s.trim().to_string());

    let mut author_keywords = Vec::new();
    if let Some(kw_arr) = parsed.get("author_keywords").and_then(|k| k.as_array()) {
        for kw in kw_arr {
            if let Some(s) = kw.as_str() {
                author_keywords.push(s.trim().to_string());
            }
        }
    }

    let raw_publisher = parsed
        .get("publisher")
        .and_then(|p| p.as_str())
        .unwrap_or("")
        .trim();
    let publisher = if !raw_publisher.is_empty() {
        Some(normalize_publisher(raw_publisher))
    } else {
        None
    };

    let doi = parsed
        .get("doi")
        .and_then(|d| d.as_str())
        .map(|s| s.trim().to_string());
    let arxiv_id = parsed
        .get("arxiv_id")
        .and_then(|a| a.as_str())
        .map(|s| s.trim().to_string());

    let mut references = Vec::new();
    if let Some(ref_arr) = parsed.get("references").and_then(|r| r.as_array()) {
        for (i, r_val) in ref_arr.iter().enumerate() {
            let ref_title = r_val
                .get("title")
                .and_then(|t| t.as_str())
                .map(|s| s.trim().to_string());
            let ref_year = r_val.get("year").and_then(|y| y.as_i64()).map(|n| n as i32);
            let ref_venue = r_val
                .get("venue")
                .and_then(|v| v.as_str())
                .map(|s| s.trim().to_string());
            let ref_doi = r_val
                .get("doi")
                .and_then(|d| d.as_str())
                .map(|s| s.trim().to_string());
            let raw_citation = r_val
                .get("raw_citation")
                .and_then(|c| c.as_str())
                .map(|s| s.trim().to_string());

            let mut ref_authors = Vec::new();
            if let Some(a_arr) = r_val.get("authors").and_then(|a| a.as_array()) {
                for a_val in a_arr {
                    if let Some(s) = a_val.as_str() {
                        ref_authors.push(Author::parse(s));
                    } else {
                        let first = a_val
                            .get("first_name")
                            .or_else(|| a_val.get("first"))
                            .and_then(|f| f.as_str())
                            .unwrap_or("")
                            .trim();
                        let last = a_val
                            .get("last_name")
                            .or_else(|| a_val.get("last"))
                            .and_then(|l| l.as_str())
                            .unwrap_or("")
                            .trim();
                        if !first.is_empty() || !last.is_empty() {
                            ref_authors.push(Author::new(first, last));
                        }
                    }
                }
            }

            let id = if let Some(d) = &ref_doi {
                format!("doi:{}", d.to_lowercase())
            } else if let Some(t) = &ref_title {
                let norm = t
                    .to_lowercase()
                    .chars()
                    .filter(|c| c.is_alphanumeric())
                    .collect::<String>();
                format!("llm_ref:{}:{}", ref_year.unwrap_or(0), norm)
            } else {
                format!("llm_ref:{i}")
            };

            references.push(ReferenceNode {
                id,
                raw_citation,
                title: ref_title,
                authors: ref_authors,
                year: ref_year,
                venue: ref_venue,
                venue_short: None,
                doi: ref_doi,
                arxiv_id: None,
                resolved_document_id: None,
                simhash: None,
            });
        }
    }

    Ok(LlmExtractedMetadata {
        title,
        authors,
        publication_date,
        year,
        venue,
        author_keywords,
        publisher,
        doi,
        arxiv_id,
        references,
    })
}

/// Helper to search for GEMINI_API_KEY from environment or `.env` files
pub fn find_gemini_api_key() -> Option<String> {
    if let Ok(key) = std::env::var("GEMINI_API_KEY") {
        if !key.trim().is_empty() {
            return Some(key.trim().to_string());
        }
    }

    // Check .env in current directory or parent directories
    let candidates = [
        Path::new(".env"),
        Path::new("../.env"),
        Path::new("../../.env"),
    ];

    for path in &candidates {
        if let Ok(content) = std::fs::read_to_string(path) {
            for line in content.lines() {
                if let Some(val) = line.strip_prefix("GEMINI_API_KEY=") {
                    let key = val.trim().trim_matches('"').trim_matches('\'');
                    if !key.is_empty() {
                        return Some(key.to_string());
                    }
                }
            }
        }
    }

    None
}
