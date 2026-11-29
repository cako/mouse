use crate::llm_extractor::find_gemini_api_key;
use crate::vector_search::l2_normalize;
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use thiserror::Error;

/// Canonical model identifier stored in SQLite (`document_chunks.model` and `reference_embeddings.model`).
pub const EMBEDDING_MODEL_ID: &str = "gemini-embedding-2";
/// Full Gemini API resource name for `gemini-embedding-2` (8,192 input token limit).
pub const GEMINI_EMBEDDING_MODEL_RESOURCE: &str = "models/gemini-embedding-2";
/// Output dimensionality requested via Matryoshka truncation (`outputDimensionality`).
pub const EMBEDDING_DIM: usize = 768;
/// Maximum input context window (tokens) supported by `gemini-embedding-2`.
pub const MAX_CONTEXT_TOKENS: usize = 8192;
/// Default number of chunks sent per `batchEmbedContents` API request.
pub const DEFAULT_EMBED_BATCH_SIZE: usize = 16;
/// Character budget per `batchEmbedContents` HTTP request to stay safely under payload/TPM limits.
pub const DEFAULT_EMBED_MAX_BATCH_CHARS: usize = 80_000;

#[derive(Debug, Error)]
pub enum EmbeddingError {
    #[error("No GEMINI_API_KEY or GOOGLE_API_KEY found in environment, .env, or ~/.mouse/.env")]
    NoApiKey,
    #[error("Gemini embedding network error: {0}")]
    Network(String),
    #[error("Gemini embedding API status {0}: {1}")]
    Status(u16, String),
    #[error("Gemini embedding JSON error: {0}")]
    Json(String),
    #[error("Embedding dimension mismatch: expected {expected}, got {actual}")]
    DimensionMismatch { expected: usize, actual: usize },
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "SCREAMING_SNAKE_CASE")]
pub enum GeminiTaskType {
    RetrievalDocument,
    RetrievalQuery,
}

impl GeminiTaskType {
    fn as_str(self) -> &'static str {
        match self {
            GeminiTaskType::RetrievalDocument => "RETRIEVAL_DOCUMENT",
            GeminiTaskType::RetrievalQuery => "RETRIEVAL_QUERY",
        }
    }
}

/// REST client for Google's `models/gemini-embedding-2` (8,192-token context, 768-d Matryoshka vectors).
#[derive(Clone)]
pub struct GeminiEmbeddingClient {
    api_key: String,
    client: reqwest::blocking::Client,
    base_url: String,
}

impl GeminiEmbeddingClient {
    /// Initializes the client using `GEMINI_API_KEY` or `GOOGLE_API_KEY`.
    pub fn new() -> Result<Self, EmbeddingError> {
        let api_key = find_gemini_api_key().ok_or(EmbeddingError::NoApiKey)?;
        Ok(Self::with_api_key(api_key))
    }

    /// Initializes the client with an explicit API key.
    pub fn with_api_key(api_key: impl Into<String>) -> Self {
        let client = crate::create_blocking_http_client(120, Some("Mouse/0.1"));
        Self {
            api_key: api_key.into(),
            client,
            base_url: "https://generativelanguage.googleapis.com/v1beta".to_string(),
        }
    }

    /// Overrides the Gemini API base URL (useful for testing against mock servers).
    pub fn with_base_url(mut self, base_url: impl Into<String>) -> Self {
        self.base_url = base_url.into().trim_end_matches('/').to_string();
        self
    }

    /// Embeds document chunks in batches (`taskType = "RETRIEVAL_DOCUMENT"`) and L2-normalizes each vector.
    pub fn embed_documents<S: AsRef<str>>(
        &self,
        texts: &[S],
        batch_size: Option<usize>,
    ) -> Result<Vec<Vec<f32>>, EmbeddingError> {
        if texts.is_empty() {
            return Ok(Vec::new());
        }

        let cleaned: Vec<String> = texts
            .iter()
            .map(|t| normalize_input_text(t.as_ref()))
            .collect();
        let max_items = batch_size.unwrap_or(DEFAULT_EMBED_BATCH_SIZE).max(1);
        let batches = split_into_batches(&cleaned, max_items, DEFAULT_EMBED_MAX_BATCH_CHARS);

        let mut all_vectors = Vec::with_capacity(cleaned.len());
        for batch in batches {
            let mut vecs = self.batch_embed(&batch, GeminiTaskType::RetrievalDocument)?;
            all_vectors.append(&mut vecs);
        }
        Ok(all_vectors)
    }

    /// Embeds a single retrieval query (`taskType = "RETRIEVAL_QUERY"`) and L2-normalizes the vector.
    pub fn embed_query(&self, query: &str) -> Result<Vec<f32>, EmbeddingError> {
        let cleaned = vec![normalize_input_text(query)];
        let mut vecs = self.batch_embed(&cleaned, GeminiTaskType::RetrievalQuery)?;
        vecs.pop()
            .ok_or_else(|| EmbeddingError::Json("Empty embeddings array returned".to_string()))
    }

    fn batch_embed(
        &self,
        texts: &[String],
        task_type: GeminiTaskType,
    ) -> Result<Vec<Vec<f32>>, EmbeddingError> {
        let url = format!(
            "{}/{}:batchEmbedContents?key={}",
            self.base_url, GEMINI_EMBEDDING_MODEL_RESOURCE, self.api_key
        );

        let requests: Vec<Value> = texts
            .iter()
            .map(|text| {
                json!({
                    "model": GEMINI_EMBEDDING_MODEL_RESOURCE,
                    "content": {
                        "parts": [{ "text": text }]
                    },
                    "taskType": task_type.as_str(),
                    "outputDimensionality": EMBEDDING_DIM
                })
            })
            .collect();
        let body = json!({ "requests": requests });

        let mut attempt = 0u32;
        let resp_text = loop {
            attempt += 1;
            let client = self.client.clone();
            let url_clone = url.clone();
            let body_clone = body.clone();

            let (status_code, retry_after_secs, text_res) = crate::run_blocking_safe(move || {
                let resp = match client.post(&url_clone).json(&body_clone).send() {
                    Ok(r) => r,
                    Err(e) => return (0u16, None, Err(EmbeddingError::Network(e.to_string()))),
                };
                let code = resp.status().as_u16();
                let retry_after = resp
                    .headers()
                    .get("retry-after")
                    .and_then(|v| v.to_str().ok())
                    .and_then(|s| s.trim().parse::<u64>().ok());
                let txt = resp
                    .text()
                    .map_err(|e| EmbeddingError::Network(e.to_string()));
                (code, retry_after, txt)
            });

            let resp_body = text_res?;
            if (200..300).contains(&status_code) {
                break resp_body;
            }

            let retryable = (status_code == 429 && !is_daily_quota_error(&resp_body))
                || matches!(status_code, 502 | 503 | 504);
            if retryable && attempt <= 4 {
                let wait_secs = retry_after_secs
                    .or_else(|| parse_gemini_retry_delay_secs(&resp_body))
                    .unwrap_or(2u64 << attempt)
                    .clamp(2, 90);
                std::thread::sleep(std::time::Duration::from_secs(wait_secs));
                continue;
            }

            return Err(EmbeddingError::Status(status_code, resp_body));
        };

        parse_gemini_batch_response(&resp_text, texts.len())
    }
}

fn normalize_input_text(text: &str) -> String {
    let trimmed = text.trim();
    if trimmed.is_empty() {
        "academic research document".to_string()
    } else {
        trimmed.to_string()
    }
}

/// Splits input strings into batches respecting both `max_items` and `max_chars` budgets.
pub(crate) fn split_into_batches(
    texts: &[String],
    max_items: usize,
    max_chars: usize,
) -> Vec<Vec<String>> {
    let max_items = max_items.max(1);
    let max_chars = max_chars.max(1);
    let mut batches = Vec::new();
    let mut current: Vec<String> = Vec::new();
    let mut current_chars = 0usize;

    for text in texts {
        let len = text.len();
        let would_exceed_items = current.len() >= max_items;
        let would_exceed_chars = !current.is_empty() && current_chars + len > max_chars;
        if would_exceed_items || would_exceed_chars {
            batches.push(std::mem::take(&mut current));
            current_chars = 0;
        }
        current_chars += len;
        current.push(text.clone());
    }

    if !current.is_empty() {
        batches.push(current);
    }
    batches
}

/// Parses Gemini `batchEmbedContents` JSON (`{"embeddings": [{"values": [...]}]}`),
/// verifies vector count and `EMBEDDING_DIM` (768), and L2-normalizes each vector.
pub(crate) fn parse_gemini_batch_response(
    body: &str,
    expected_count: usize,
) -> Result<Vec<Vec<f32>>, EmbeddingError> {
    let parsed: Value =
        serde_json::from_str(body).map_err(|e| EmbeddingError::Json(e.to_string()))?;
    let arr = parsed
        .get("embeddings")
        .and_then(|v| v.as_array())
        .ok_or_else(|| {
            EmbeddingError::Json("Missing `embeddings` array in Gemini batch response".to_string())
        })?;

    if arr.len() != expected_count {
        return Err(EmbeddingError::Json(format!(
            "Expected {expected_count} embeddings, got {}",
            arr.len()
        )));
    }

    let mut vectors = Vec::with_capacity(arr.len());
    for item in arr {
        let values = item
            .get("values")
            .and_then(|v| v.as_array())
            .ok_or_else(|| {
                EmbeddingError::Json("Missing `values` in embedding item".to_string())
            })?;

        let mut vec = Vec::with_capacity(values.len());
        for val in values {
            let f = val.as_f64().ok_or_else(|| {
                EmbeddingError::Json("Non-numeric element in embedding values".to_string())
            })?;
            vec.push(f as f32);
        }

        if vec.len() != EMBEDDING_DIM {
            return Err(EmbeddingError::DimensionMismatch {
                expected: EMBEDDING_DIM,
                actual: vec.len(),
            });
        }
        l2_normalize(&mut vec);
        vectors.push(vec);
    }

    Ok(vectors)
}

/// Parses Gemini `RetryInfo.retryDelay` (e.g. `"17s"` or `"17.613s"`) with a +2s margin.
pub(crate) fn parse_gemini_retry_delay_secs(err_body: &str) -> Option<u64> {
    let json = serde_json::from_str::<Value>(err_body).ok()?;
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
    None
}

/// Returns true when Gemini indicates a daily quota exhaustion that won't clear within seconds.
pub(crate) fn is_daily_quota_error(err_body: &str) -> bool {
    let lower = err_body.to_ascii_lowercase();
    lower.contains("perday") || lower.contains("per_day") || lower.contains("daily")
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_gemini_embedding_constants() {
        assert_eq!(EMBEDDING_MODEL_ID, "gemini-embedding-2");
        assert_eq!(GEMINI_EMBEDDING_MODEL_RESOURCE, "models/gemini-embedding-2");
        assert_eq!(EMBEDDING_DIM, 768);
        assert_eq!(MAX_CONTEXT_TOKENS, 8192);
    }

    #[test]
    fn test_parse_gemini_batch_response_normalizes_and_validates() {
        let raw_vec: Vec<f32> = (0..EMBEDDING_DIM).map(|i| (i % 7) as f32 + 1.0).collect();
        let body = json!({
            "embeddings": [
                { "values": raw_vec }
            ]
        })
        .to_string();

        let parsed = parse_gemini_batch_response(&body, 1).expect("should parse");
        assert_eq!(parsed.len(), 1);
        assert_eq!(parsed[0].len(), EMBEDDING_DIM);
        let norm: f32 = parsed[0].iter().map(|x| x * x).sum::<f32>().sqrt();
        assert!((norm - 1.0).abs() < 1e-4);

        let wrong_dim = json!({ "embeddings": [{ "values": [1.0, 2.0, 3.0] }] }).to_string();
        assert!(matches!(
            parse_gemini_batch_response(&wrong_dim, 1),
            Err(EmbeddingError::DimensionMismatch {
                expected: 768,
                actual: 3
            })
        ));
    }

    #[test]
    fn test_split_into_batches_respects_count_and_chars() {
        let texts = vec![
            "a".repeat(50_000),
            "b".repeat(40_000),
            "c".repeat(10_000),
            "d".repeat(10_000),
            "e".repeat(10_000),
        ];
        let batches = split_into_batches(&texts, 2, 80_000);
        assert_eq!(batches.len(), 3);
        assert_eq!(batches[0].len(), 1); // 50k + 40k > 80k
        assert_eq!(batches[1].len(), 2); // 40k + 10k <= 80k, capped at max_items = 2
        assert_eq!(batches[2].len(), 2);
    }

    #[test]
    fn test_parse_gemini_retry_delay_and_daily_quota() {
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
