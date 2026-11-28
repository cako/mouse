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
        let client = crate::create_blocking_http_client(120, None);

        Ok(Self {
            api_key,
            client,
            model: "gemini-flash-lite-latest".to_string(),
        })
    }

    /// Generates 384-dimensional text embeddings in batch using Gemini's batchEmbedContents API.
    pub fn generate_embeddings_batch(&self, texts: &[&str]) -> Result<Vec<Vec<f32>>, LlmError> {
        if texts.is_empty() {
            return Ok(Vec::new());
        }

        let url = format!(
            "https://generativelanguage.googleapis.com/v1beta/models/gemini-embedding-001:batchEmbedContents?key={}",
            self.api_key
        );

        let mut all_embeddings = Vec::with_capacity(texts.len());

        // Process in sub-batches of up to 16 items so even 3,500-char chunks stay well below
        // Gemini's 30,000 tokens/minute free-tier single-request ceiling.
        for chunk in texts.chunks(16) {
            let requests: Vec<Value> = chunk
                .iter()
                .map(|text| {
                    let clean = if text.len() > 8000 {
                        crate::text_utils::safe_truncate_str(text, 8000)
                    } else if text.trim().is_empty() {
                        "academic research document"
                    } else {
                        text
                    };
                    json!({
                        "model": "models/gemini-embedding-001",
                        "content": {
                            "parts": [
                                { "text": clean }
                            ]
                        },
                        "outputDimensionality": 384
                    })
                })
                .collect();

            let body = json!({
                "requests": requests
            });

            let mut attempt = 0;
            let text = loop {
                attempt += 1;
                let client = self.client.clone();
                let url_clone = url.clone();
                let body_clone = body.clone();
                let (status_code, text_res) = crate::run_blocking_safe(move || {
                    let resp = match client.post(&url_clone).json(&body_clone).send() {
                        Ok(r) => r,
                        Err(e) => return (0, Err(LlmError::Network(e.to_string()))),
                    };
                    let code = resp.status().as_u16();
                    let txt = resp.text().map_err(|e| LlmError::Network(e.to_string()));
                    (code, txt)
                });

                let resp_text = text_res?;
                if (200..300).contains(&status_code) {
                    break resp_text;
                }

                let retryable =
                    (status_code == 429 && !is_daily_quota_error(&resp_text)) || status_code == 503;
                if retryable && attempt <= 4 {
                    let wait_secs =
                        parse_gemini_retry_delay_secs(&resp_text).unwrap_or(15 * attempt as u64);
                    std::thread::sleep(std::time::Duration::from_secs(wait_secs));
                    continue;
                }

                return Err(LlmError::Status(status_code, resp_text));
            };

            let resp_json: Value =
                serde_json::from_str(&text).map_err(|e| LlmError::Json(e.to_string()))?;
            let embeddings_arr = resp_json
                .get("embeddings")
                .and_then(|v| v.as_array())
                .ok_or_else(|| {
                    LlmError::Json("Missing 'embeddings' array in Gemini batch response".into())
                })?;

            for item in embeddings_arr {
                let values_val = item
                    .get("values")
                    .and_then(|v| v.as_array())
                    .ok_or_else(|| LlmError::Json("Missing 'values' in embedding item".into()))?;

                let mut vector = Vec::with_capacity(values_val.len());
                for val in values_val {
                    if let Some(f) = val.as_f64() {
                        vector.push(f as f32);
                    }
                }

                if vector.len() != 384 {
                    return Err(LlmError::Json(format!(
                        "Expected 384-dim embedding, got {} dimensions",
                        vector.len()
                    )));
                }

                all_embeddings.push(vector);
            }
        }

        Ok(all_embeddings)
    }

    /// Generates a single 384-dimensional text embedding using Gemini's text embedding model.
    pub fn generate_embedding(&self, text: &str) -> Result<Vec<f32>, LlmError> {
        let mut results = self.generate_embeddings_batch(&[text])?;
        results
            .pop()
            .ok_or_else(|| LlmError::Json("No embedding returned from Gemini".to_string()))
    }

    /// Single-shot comprehensive metadata & references extraction to minimize token cost and API calls.
    pub fn extract(&self, text_snippet: &str) -> Result<LlmExtractedMetadata, LlmError> {
        // Generous limit of 60,000 chars to allow complete front matter and bibliography
        let clean_snippet = crate::text_utils::safe_truncate_str(text_snippet, 60000);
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
        let (status_code, text_res) = crate::run_blocking_safe(move || {
            let resp = match client.post(&url).json(&body).send() {
                Ok(r) => r,
                Err(e) => return (0, Err(LlmError::Network(e.to_string()))),
            };
            let code = resp.status().as_u16();
            let txt = resp.text().map_err(|e| LlmError::Network(e.to_string()));
            (code, txt)
        });

        let text = text_res?;
        if status_code < 200 || status_code >= 300 {
            return Err(LlmError::Status(status_code, text));
        }

        let resp_json: Value =
            serde_json::from_str(&text).map_err(|e| LlmError::Json(e.to_string()))?;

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

    /// Dedicated extraction of academic references from isolated bibliography text.
    pub fn extract_references_from_text(
        &self,
        references_text: &str,
    ) -> Result<Vec<ReferenceNode>, LlmError> {
        if references_text.trim().is_empty() {
            return Ok(Vec::new());
        }

        let clean = crate::text_utils::safe_truncate_str(references_text, 100_000);
        let prompt = format!(
            "You are an expert academic reference and citation extractor. Analyze the following bibliography / references section from a research paper or thesis.\n\
Extract EVERY cited reference into a clean JSON array.\n\
Strictly return ONLY a valid JSON array matching this schema:\n\
[\n\
  {{\n\
    \"title\": \"Cited title\",\n\
    \"authors\": [{{\"first_name\": \"First Middle\", \"last_name\": \"Last\"}}],\n\
    \"year\": 2015,\n\
    \"venue\": \"Cited journal or conference name\",\n\
    \"doi\": \"10.xxxx/... or null\",\n\
    \"raw_citation\": \"Unstructured citation text\"\n\
  }}\n\
]\n\n\
BIBLIOGRAPHY TEXT:\n\
---\n\
{clean}\n\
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
        let (status_code, text_res) = crate::run_blocking_safe(move || {
            let resp = match client.post(&url).json(&body).send() {
                Ok(r) => r,
                Err(e) => return (0, Err(LlmError::Network(e.to_string()))),
            };
            let code = resp.status().as_u16();
            let txt = resp.text().map_err(|e| LlmError::Network(e.to_string()));
            (code, txt)
        });

        let text = text_res?;
        if status_code < 200 || status_code >= 300 {
            return Err(LlmError::Status(status_code, text));
        }

        let resp_json: Value =
            serde_json::from_str(&text).map_err(|e| LlmError::Json(e.to_string()))?;

        let text_part = resp_json
            .pointer("/candidates/0/content/parts/0/text")
            .and_then(|t| t.as_str())
            .ok_or_else(|| {
                LlmError::Json("Missing candidate text in Gemini response".to_string())
            })?;

        let parsed: Value = match serde_json::from_str(text_part) {
            Ok(v) => v,
            Err(e) => {
                if let Some(repaired) = try_repair_json_array(text_part) {
                    serde_json::from_str(&repaired).map_err(|e2| {
                        LlmError::Json(format!(
                            "Failed to parse LLM JSON: {e} (repair also failed: {e2}) - Raw: {text_part}"
                        ))
                    })?
                } else {
                    return Err(LlmError::Json(format!(
                        "Failed to parse LLM JSON: {e} - Raw: {text_part}"
                    )));
                }
            }
        };

        if let Some(arr) = parsed.as_array() {
            Ok(parse_reference_array(arr))
        } else if let Some(arr) = parsed.get("references").and_then(|r| r.as_array()) {
            Ok(parse_reference_array(arr))
        } else {
            Ok(Vec::new())
        }
    }

    /// Dedicated visual OCR extraction of academic references from rendered page images.
    pub fn extract_references_from_images(
        &self,
        image_bytes: &[Vec<u8>],
    ) -> Result<Vec<ReferenceNode>, LlmError> {
        if image_bytes.is_empty() {
            return Ok(Vec::new());
        }

        let mut parts = Vec::new();
        for bytes in image_bytes {
            let b64 = base64_encode(bytes);
            parts.push(json!({
                "inline_data": {
                    "mime_type": "image/png",
                    "data": b64
                }
            }));
        }
        parts.push(json!({
            "text": "You are an expert academic bibliography and citation extractor. Perform OCR on these research paper bibliography / references pages.\nExtract EVERY cited reference into a clean JSON array matching this schema:\n[\n  {\n    \"title\": \"Cited title\",\n    \"authors\": [{\"first_name\": \"First Middle\", \"last_name\": \"Last\"}],\n    \"year\": 2015,\n    \"venue\": \"Cited journal or conference name\",\n    \"doi\": \"10.xxxx/... or null\",\n    \"raw_citation\": \"Unstructured citation text\"\n  }\n]"
        }));

        let url = format!(
            "https://generativelanguage.googleapis.com/v1beta/models/{}:generateContent?key={}",
            self.model, self.api_key
        );

        let body = json!({
            "contents": [
                {
                    "parts": parts
                }
            ],
            "generationConfig": {
                "responseMimeType": "application/json"
            }
        });

        let client = self.client.clone();
        let (status_code, text_res) = crate::run_blocking_safe(move || {
            let resp = match client.post(&url).json(&body).send() {
                Ok(r) => r,
                Err(e) => return (0, Err(LlmError::Network(e.to_string()))),
            };
            let code = resp.status().as_u16();
            let txt = resp.text().map_err(|e| LlmError::Network(e.to_string()));
            (code, txt)
        });

        let text = text_res?;
        if status_code < 200 || status_code >= 300 {
            return Err(LlmError::Status(status_code, text));
        }

        let resp_json: Value =
            serde_json::from_str(&text).map_err(|e| LlmError::Json(e.to_string()))?;

        let text_part = resp_json
            .pointer("/candidates/0/content/parts/0/text")
            .and_then(|t| t.as_str())
            .ok_or_else(|| {
                LlmError::Json("Missing candidate text in Gemini vision response".to_string())
            })?;

        let parsed: Value = match serde_json::from_str(text_part) {
            Ok(v) => v,
            Err(e) => {
                if let Some(repaired) = try_repair_json_array(text_part) {
                    serde_json::from_str(&repaired).map_err(|e2| {
                        LlmError::Json(format!(
                            "Failed to parse LLM vision JSON: {e} (repair also failed: {e2}) - Raw: {text_part}"
                        ))
                    })?
                } else {
                    return Err(LlmError::Json(format!(
                        "Failed to parse LLM vision JSON: {e} - Raw: {text_part}"
                    )));
                }
            }
        };

        if let Some(arr) = parsed.as_array() {
            Ok(parse_reference_array(arr))
        } else if let Some(arr) = parsed.get("references").and_then(|r| r.as_array()) {
            Ok(parse_reference_array(arr))
        } else {
            Ok(Vec::new())
        }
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
        let (status_code, text_res) = crate::run_blocking_safe(move || {
            let resp = match client.post(&url).json(&body).send() {
                Ok(r) => r,
                Err(e) => return (0, Err(LlmError::Network(e.to_string()))),
            };
            let code = resp.status().as_u16();
            let txt = resp.text().map_err(|e| LlmError::Network(e.to_string()));
            (code, txt)
        });

        let text = text_res?;
        if status_code < 200 || status_code >= 300 {
            return Err(LlmError::Status(status_code, text));
        }

        let resp_json: Value =
            serde_json::from_str(&text).map_err(|e| LlmError::Json(e.to_string()))?;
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

    let references = parsed
        .get("references")
        .and_then(|r| r.as_array())
        .map(|arr| parse_reference_array(arr))
        .unwrap_or_default();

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

/// Parses an array of JSON reference objects into normalized `ReferenceNode` structs.
pub fn parse_reference_array(ref_arr: &[Value]) -> Vec<ReferenceNode> {
    let mut references = Vec::new();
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

        let mut node = ReferenceNode {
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
            abstract_text: None,
            global_citations: None,
        };
        if node.simhash.is_none() {
            node.simhash = Some(node.calculate_simhash());
        }
        references.push(node);
    }
    references
}

/// Standard base64 encoding without external dependencies.
pub fn base64_encode(data: &[u8]) -> String {
    const ALPHABET: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let mut out = String::with_capacity((data.len() + 2) / 3 * 4);
    for chunk in data.chunks(3) {
        let b0 = chunk[0] as u32;
        let b1 = chunk.get(1).copied().unwrap_or(0) as u32;
        let b2 = chunk.get(2).copied().unwrap_or(0) as u32;
        let triple = (b0 << 16) | (b1 << 8) | b2;
        out.push(ALPHABET[((triple >> 18) & 0x3F) as usize] as char);
        out.push(ALPHABET[((triple >> 12) & 0x3F) as usize] as char);
        if chunk.len() > 1 {
            out.push(ALPHABET[((triple >> 6) & 0x3F) as usize] as char);
        } else {
            out.push('=');
        }
        if chunk.len() > 2 {
            out.push(ALPHABET[(triple & 0x3F) as usize] as char);
        } else {
            out.push('=');
        }
    }
    out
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

/// Attempts to repair a truncated JSON array by finding the last complete object and closing the array.
pub fn try_repair_json_array(s: &str) -> Option<String> {
    let trimmed = s.trim();
    if !trimmed.starts_with('[') {
        return None;
    }
    if let Some(last_brace) = trimmed.rfind('}') {
        let candidate = format!("{}]", &trimmed[..=last_brace]);
        Some(candidate)
    } else {
        None
    }
}

/// Parses Gemini `RetryInfo.retryDelay` (e.g. `"17s"` or `"17.613s"`) with a +2s margin.
fn parse_gemini_retry_delay_secs(err_body: &str) -> Option<u64> {
    if let Ok(json) = serde_json::from_str::<Value>(err_body) {
        if let Some(details) = json
            .get("error")
            .and_then(|e| e.get("details"))
            .and_then(|d| d.as_array())
        {
            for item in details {
                if let Some(delay) = item.get("retryDelay").and_then(|v| v.as_str()) {
                    let trimmed = delay.trim().trim_end_matches('s');
                    if let Ok(secs) = trimmed.parse::<f64>() {
                        return Some((secs.ceil() as u64 + 2).clamp(3, 90));
                    }
                }
            }
        }
        if let Some(msg) = json
            .get("error")
            .and_then(|e| e.get("message"))
            .and_then(|m| m.as_str())
        {
            if let Some(idx) = msg.find("Please retry in ") {
                let rest = &msg[idx + "Please retry in ".len()..];
                let num_str: String = rest
                    .chars()
                    .take_while(|c| c.is_ascii_digit() || *c == '.')
                    .collect();
                if let Ok(secs) = num_str.parse::<f64>() {
                    return Some((secs.ceil() as u64 + 2).clamp(3, 90));
                }
            }
        }
    }
    None
}

/// Returns true when Gemini indicates a daily quota exhaustion that won't clear within seconds.
fn is_daily_quota_error(err_body: &str) -> bool {
    let lower = err_body.to_ascii_lowercase();
    lower.contains("perday") || lower.contains("per_day") || lower.contains("daily")
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_gemini_embedding_live_if_key_available() {
        if let Ok(extractor) = GeminiExtractor::new() {
            match extractor.generate_embedding("Deep learning seismic inversion") {
                Ok(vec) => assert_eq!(vec.len(), 384),
                Err(e)
                    if e.to_string().contains("RESOURCE_EXHAUSTED")
                        || e.to_string().contains("429") =>
                {
                    eprintln!("Skipping test due to Gemini API quota exhaustion: {e}");
                }
                Err(e) => panic!("generate embedding failed: {e}"),
            }
        }
    }

    #[test]
    fn test_gemini_embeddings_batch_live_if_key_available() {
        if let Ok(extractor) = GeminiExtractor::new() {
            let chunks = vec![
                "Chunk 1: Seismic interferometry principles and virtual sources.",
                "Chunk 2: Multidimensional deconvolution with point-spread functions.",
            ];
            match extractor.generate_embeddings_batch(&chunks) {
                Ok(vectors) => {
                    assert_eq!(vectors.len(), 2);
                    assert_eq!(vectors[0].len(), 384);
                    assert_eq!(vectors[1].len(), 384);
                }
                Err(e)
                    if e.to_string().contains("RESOURCE_EXHAUSTED")
                        || e.to_string().contains("429") =>
                {
                    eprintln!("Skipping test due to Gemini API quota exhaustion: {e}");
                }
                Err(e) => panic!("generate batch embeddings failed: {e}"),
            }
        }
    }

    #[test]
    fn test_try_repair_json_array() {
        let truncated = r#"[{"title": "Paper 1", "year": 2020}, {"title": "Paper 2", "yea"#;
        let repaired = try_repair_json_array(truncated).expect("should repair");
        let parsed: serde_json::Value = serde_json::from_str(&repaired).expect("valid json");
        assert_eq!(parsed.as_array().unwrap().len(), 1);
    }

    #[test]
    fn test_parse_gemini_retry_delay_secs() {
        let body = r#"{
          "error": {
            "code": 429,
            "message": "Please retry in 17.613361364s.",
            "details": [
              { "@type": "type.googleapis.com/google.rpc.QuotaFailure", "violations": [{ "quotaId": "EmbedContentTokensPerMinutePerProjectPerModel-FreeTier" }] },
              { "@type": "type.googleapis.com/google.rpc.RetryInfo", "retryDelay": "17s" }
            ]
          }
        }"#;
        assert_eq!(parse_gemini_retry_delay_secs(body), Some(19));
        assert!(!is_daily_quota_error(body));
        assert!(is_daily_quota_error(
            r#"{"quotaId": "RequestsPerDay-FreeTier"}"#
        ));
    }
}
