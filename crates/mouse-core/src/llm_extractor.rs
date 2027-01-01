use crate::model::{Author, ReferenceNode};
use crate::publisher::normalize_publisher;
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::Mutex;
use std::time::{Duration, Instant};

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
    #[serde(default)]
    pub abstract_text: Option<String>,
    pub references: Vec<ReferenceNode>,
}

pub const GEMINI_API_BASE_URL: &str = "https://generativelanguage.googleapis.com/v1beta";
pub const OPENROUTER_API_BASE_URL: &str = "https://openrouter.ai/api/v1";
/// The text model of each provider, for every task. Keep both in step with `GeminiClient` in
/// `gui-qt/src/gemini_client.hpp`.
pub const GEMINI_DEFAULT_MODEL: &str = "gemini-3.8-flash";
pub const OPENROUTER_DEFAULT_MODEL: &str = "google/gemini-3.8-flash";

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum LlmProvider {
    Gemini,
    OpenRouter,
}

impl LlmProvider {
    pub fn display_name(self) -> &'static str {
        match self {
            LlmProvider::Gemini => "Gemini",
            LlmProvider::OpenRouter => "OpenRouter",
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct LlmCredential {
    pub provider: LlmProvider,
    pub api_key: String,
}

/// Returns true if `api_key` matches OpenRouter's `sk-or-` key prefix.
pub fn is_openrouter_key(api_key: &str) -> bool {
    api_key.trim().starts_with("sk-or-")
}

#[derive(Debug)]
pub enum LlmError {
    NoApiKey,
    Network(String),
    Status(u16, String),
    /// The provider does not offer this model, or no longer.
    UnknownModel {
        provider: LlmProvider,
        model: String,
    },
    /// The answer reached the length limit before it was complete.
    CutOff,
    Json(String),
}

impl std::fmt::Display for LlmError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            LlmError::NoApiKey => write!(
                f,
                "No OPENROUTER_API_KEY, GEMINI_API_KEY, or GOOGLE_API_KEY found in environment, keyring, or .env"
            ),
            LlmError::Network(s) => write!(f, "Network error: {s}"),
            LlmError::Status(402, s) => write!(f, "Not enough credit at the model provider: {s}"),
            LlmError::Status(c, s) => write!(f, "API status {c}: {s}"),
            LlmError::UnknownModel { provider, model } => write!(
                f,
                "{} no longer offers the model {model}. Choose another one, for OpenRouter with \
                 OPENROUTER_MODEL or OPENROUTER_SEARCH_MODEL in ~/.mouse/.env",
                provider.display_name()
            ),
            LlmError::CutOff => write!(f, "The model's answer was cut off"),
            LlmError::Json(s) => write!(f, "JSON error: {s}"),
        }
    }
}

impl std::error::Error for LlmError {}

/// A model's answer, with what the provider says it used.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct ChatReply {
    pub text: String,
    pub input_tokens: u64,
    pub output_tokens: u64,
    /// In US dollars. Only OpenRouter reports it.
    pub cost_usd: Option<f64>,
}

/// Longest answers, thinking included. Without a limit, OpenRouter refuses a request unless the
/// credit covers the longest answer the model could give.
const SHORT_ANSWER_MAX_TOKENS: u32 = 4000;
const SEARCH_ANSWER_MAX_TOKENS: u32 = 8000;

/// Least time between two requests to one provider, over all Mouse processes.
const LLM_REQUEST_SPACING: Duration = Duration::from_millis(250);
/// How often a "too many requests" answer is waited out.
const LLM_MAX_RETRIES: usize = 3;

/// Room for an answer that repeats a paper's references as JSON.
fn extraction_max_tokens(prompt_len: usize) -> u32 {
    (4000 + prompt_len / 2).min(64_000) as u32
}

/// Limits the answer's length and asks for as little thinking as the model allows. OpenRouter
/// uses the closest setting the model has.
fn limit_openrouter_answer(body: &mut Value, max_tokens: u32) {
    body["max_tokens"] = json!(max_tokens);
    body["reasoning"] = json!({ "effort": "minimal" });
}

/// Fails when either provider says the answer stopped at the length limit.
fn check_complete(resp_json: &Value) -> Result<(), LlmError> {
    let reason = |path| resp_json.pointer(path).and_then(Value::as_str);
    if reason("/candidates/0/finishReason") == Some("MAX_TOKENS")
        || reason("/choices/0/finish_reason") == Some("length")
    {
        return Err(LlmError::CutOff);
    }
    Ok(())
}

pub struct GeminiExtractor {
    provider: LlmProvider,
    api_keys: Vec<String>,
    active_key_idx: AtomicUsize,
    client: reqwest::blocking::Client,
    model: String,
    search_model: String,
    base_url: String,
}

impl GeminiExtractor {
    /// Initializes GeminiExtractor using the highest-priority configured LLM credential
    /// (OpenRouter or Gemini) from environment, OS keyring, or `.env`.
    pub fn new() -> Result<Self, LlmError> {
        let cred = find_llm_credential().ok_or(LlmError::NoApiKey)?;
        let mut keys = find_llm_keys_for_provider(cred.provider);
        // Ensure the resolved primary credential is tried first.
        if let Some(pos) = keys.iter().position(|k| k == &cred.api_key) {
            keys.rotate_left(pos);
        } else {
            keys.insert(0, cred.api_key.clone());
        }
        Ok(Self::with_credential_and_pool(cred, keys))
    }

    /// Initializes the extractor with an explicit `LlmCredential`.
    pub fn with_credential(cred: LlmCredential) -> Self {
        let key = cred.api_key.clone();
        Self::with_credential_and_pool(cred, vec![key])
    }

    fn with_credential_and_pool(cred: LlmCredential, api_keys: Vec<String>) -> Self {
        let client = crate::create_blocking_http_client(120, Some("Mouse/0.1"));
        let cfg = crate::config::load_config();
        let (model, base_url) = match cred.provider {
            LlmProvider::Gemini => {
                let model = crate::http_client::find_env_var(&["GEMINI_MODEL"])
                    .filter(|s| !s.trim().is_empty())
                    .or_else(|| {
                        let m = cfg.llm_model_gemini.trim();
                        (!m.is_empty()).then(|| m.to_string())
                    })
                    .unwrap_or_else(|| GEMINI_DEFAULT_MODEL.to_string());
                (model, GEMINI_API_BASE_URL.to_string())
            }
            LlmProvider::OpenRouter => {
                let model = crate::http_client::find_env_var(&["OPENROUTER_MODEL"])
                    .filter(|s| !s.trim().is_empty())
                    .or_else(|| {
                        let m = cfg.llm_model_openrouter.trim();
                        (!m.is_empty()).then(|| m.to_string())
                    })
                    .unwrap_or_else(|| OPENROUTER_DEFAULT_MODEL.to_string());
                let base_url = crate::http_client::find_env_var(&["OPENROUTER_BASE_URL"])
                    .unwrap_or_else(|| OPENROUTER_API_BASE_URL.to_string())
                    .trim_end_matches('/')
                    .to_string();
                (model, base_url)
            }
        };

        let keys = if api_keys.is_empty() {
            vec![cred.api_key]
        } else {
            api_keys
        };

        Self {
            provider: cred.provider,
            api_keys: keys,
            active_key_idx: AtomicUsize::new(0),
            client,
            search_model: model.clone(),
            model,
            base_url,
        }
    }

    fn current_api_key(&self) -> &str {
        let idx = self.active_key_idx.load(Ordering::Relaxed) % self.api_keys.len();
        &self.api_keys[idx]
    }

    fn rotate_api_key(&self) -> bool {
        if self.api_keys.len() <= 1 {
            return false;
        }
        let prev = self.active_key_idx.load(Ordering::Relaxed);
        let next = (prev + 1) % self.api_keys.len();
        self.active_key_idx.store(next, Ordering::Relaxed);
        true
    }

    /// Overrides the API base URL (useful for testing against mock servers).
    pub fn with_base_url(mut self, base_url: impl Into<String>) -> Self {
        self.base_url = base_url.into().trim_end_matches('/').to_string();
        self
    }

    /// Uses `model` instead of the provider's default for text work.
    pub fn with_model(mut self, model: impl Into<String>) -> Self {
        self.model = model.into();
        self
    }

    pub fn model(&self) -> &str {
        &self.model
    }

    pub fn provider(&self) -> LlmProvider {
        self.provider
    }

    pub fn provider_name(&self) -> &'static str {
        self.provider.display_name()
    }

    fn send_json_post(
        &self,
        url_template: &str,
        body: &Value,
        openrouter_auth: bool,
    ) -> Result<(u16, String), LlmError> {
        let limiter_name = match self.provider {
            LlmProvider::Gemini => "gemini-text",
            LlmProvider::OpenRouter => "openrouter-text",
        };
        // Gemini's request URL carries the API key, so it must never reach a message or a log.
        let network_error = |e: reqwest::Error| LlmError::Network(e.without_url().to_string());
        let max_key_attempts = self.api_keys.len().max(1);
        let mut last_res = (0u16, String::new());

        for key_attempt in 0..max_key_attempts {
            let client = self.client.clone();
            let api_key = self.current_api_key().to_string();
            let url_owned = if openrouter_auth {
                url_template.to_string()
            } else {
                format!("{url_template}?key={api_key}")
            };
            let body_owned = body.clone();
            let (status_code, text_res) = crate::run_blocking_safe(move || {
                static LAST_LLM_REQ: Mutex<Option<Instant>> = Mutex::new(None);
                let sent = crate::http_client::send_with_global_backoff(
                    limiter_name,
                    &LAST_LLM_REQ,
                    LLM_REQUEST_SPACING,
                    LLM_MAX_RETRIES,
                    || {
                        let req = client.post(&url_owned).json(&body_owned);
                        if openrouter_auth {
                            req.bearer_auth(&api_key)
                                .header("HTTP-Referer", "https://github.com/cako/mouse")
                                .header("X-Title", "Mouse")
                        } else {
                            req
                        }
                    },
                );
                let resp = match sent {
                    Ok(r) => r,
                    Err(e) => return (0, Err(network_error(e))),
                };
                let code = resp.status().as_u16();
                let txt = resp.text().map_err(network_error);
                (code, txt)
            });
            let text = text_res?;
            if status_code == 429 && key_attempt + 1 < max_key_attempts && self.rotate_api_key() {
                tracing::info!(
                    "{} key hit HTTP 429; rotating to next key in pool",
                    self.provider.display_name()
                );
                last_res = (status_code, text);
                continue;
            }
            return Ok((status_code, text));
        }

        Ok(last_res)
    }

    /// Sends a prompt whose answer is a short JSON object, with as little thinking as possible.
    pub fn ask_for_json(&self, prompt: &str) -> Result<ChatReply, LlmError> {
        self.post_chat(prompt, true, SHORT_ANSWER_MAX_TOKENS)
    }

    /// The error for an answer that is not a success.
    fn status_error(&self, model: &str, status: u16, text: String) -> LlmError {
        // OpenRouter also answers 404 when the account's privacy settings rule out a model.
        if status == 404 && !text.contains("data policy") {
            return LlmError::UnknownModel {
                provider: self.provider,
                model: model.to_string(),
            };
        }
        LlmError::Status(status, text)
    }

    fn post_chat_text(&self, prompt: &str, json_object_mode: bool) -> Result<String, LlmError> {
        let max_tokens = extraction_max_tokens(prompt.len());
        Ok(self.post_chat(prompt, json_object_mode, max_tokens)?.text)
    }

    fn gemini_generation_config(&self, max_tokens: u32) -> Value {
        let mut config = json!({
            "responseMimeType": "application/json",
            "maxOutputTokens": max_tokens,
        });
        // Older models reject this setting.
        if self.model.starts_with("gemini-3") {
            config["thinkingConfig"] = json!({ "thinkingLevel": "low" });
        }
        config
    }

    fn post_chat(
        &self,
        prompt: &str,
        json_object_mode: bool,
        max_tokens: u32,
    ) -> Result<ChatReply, LlmError> {
        match self.provider {
            LlmProvider::Gemini => {
                let url = format!("{}/models/{}:generateContent", self.base_url, self.model);
                let body = json!({
                    "contents": [{ "parts": [{ "text": prompt }] }],
                    "generationConfig": self.gemini_generation_config(max_tokens)
                });
                let (status_code, text) = self.send_json_post(&url, &body, false)?;
                if !(200..300).contains(&status_code) {
                    return Err(self.status_error(&self.model, status_code, text));
                }
                let resp_json: Value =
                    serde_json::from_str(&text).map_err(|e| LlmError::Json(e.to_string()))?;
                check_complete(&resp_json)?;
                let text = resp_json
                    .pointer("/candidates/0/content/parts/0/text")
                    .and_then(|t| t.as_str())
                    .map(str::to_string)
                    .ok_or_else(|| {
                        LlmError::Json("Missing candidate text in Gemini response".to_string())
                    })?;
                let count =
                    |path: &str| resp_json.pointer(path).and_then(Value::as_u64).unwrap_or(0);
                Ok(ChatReply {
                    text,
                    input_tokens: count("/usageMetadata/promptTokenCount"),
                    output_tokens: count("/usageMetadata/candidatesTokenCount"),
                    cost_usd: None,
                })
            }
            LlmProvider::OpenRouter => {
                let url = format!("{}/chat/completions", self.base_url);
                let mut body = json!({
                    "model": self.model,
                    "messages": [{ "role": "user", "content": prompt }],
                });
                if json_object_mode {
                    body["response_format"] = json!({ "type": "json_object" });
                    body["temperature"] = json!(0);
                }
                limit_openrouter_answer(&mut body, max_tokens);
                let (status_code, text) = self.send_json_post(&url, &body, true)?;
                if !(200..300).contains(&status_code) {
                    return Err(self.status_error(&self.model, status_code, text));
                }
                let resp_json: Value =
                    serde_json::from_str(&text).map_err(|e| LlmError::Json(e.to_string()))?;
                check_complete(&resp_json)?;
                let count =
                    |path: &str| resp_json.pointer(path).and_then(Value::as_u64).unwrap_or(0);
                Ok(ChatReply {
                    text: extract_openrouter_content(&resp_json)?,
                    input_tokens: count("/usage/prompt_tokens"),
                    output_tokens: count("/usage/completion_tokens"),
                    cost_usd: resp_json.pointer("/usage/cost").and_then(Value::as_f64),
                })
            }
        }
    }

    fn post_chat_with_images(
        &self,
        image_bytes: &[Vec<u8>],
        prompt: &str,
    ) -> Result<String, LlmError> {
        let max_tokens = SHORT_ANSWER_MAX_TOKENS + 6000 * image_bytes.len() as u32;
        match self.provider {
            LlmProvider::Gemini => {
                let mut parts = Vec::with_capacity(image_bytes.len() + 1);
                for bytes in image_bytes {
                    parts.push(json!({
                        "inline_data": {
                            "mime_type": "image/png",
                            "data": base64_encode(bytes)
                        }
                    }));
                }
                parts.push(json!({ "text": prompt }));

                let url = format!("{}/models/{}:generateContent", self.base_url, self.model);
                let body = json!({
                    "contents": [{ "parts": parts }],
                    "generationConfig": self.gemini_generation_config(max_tokens)
                });
                let (status_code, text) = self.send_json_post(&url, &body, false)?;
                if !(200..300).contains(&status_code) {
                    return Err(self.status_error(&self.model, status_code, text));
                }
                let resp_json: Value =
                    serde_json::from_str(&text).map_err(|e| LlmError::Json(e.to_string()))?;
                check_complete(&resp_json)?;
                resp_json
                    .pointer("/candidates/0/content/parts/0/text")
                    .and_then(|t| t.as_str())
                    .map(str::to_string)
                    .ok_or_else(|| {
                        LlmError::Json(
                            "Missing candidate text in Gemini vision response".to_string(),
                        )
                    })
            }
            LlmProvider::OpenRouter => {
                let mut content_parts = Vec::with_capacity(image_bytes.len() + 1);
                for bytes in image_bytes {
                    let data_url = format!("data:image/png;base64,{}", base64_encode(bytes));
                    content_parts.push(json!({
                        "type": "image_url",
                        "image_url": { "url": data_url }
                    }));
                }
                content_parts.push(json!({
                    "type": "text",
                    "text": prompt
                }));

                let url = format!("{}/chat/completions", self.base_url);
                let mut body = json!({
                    "model": self.model,
                    "messages": [{ "role": "user", "content": content_parts }],
                });
                limit_openrouter_answer(&mut body, max_tokens);
                let (status_code, text) = self.send_json_post(&url, &body, true)?;
                if !(200..300).contains(&status_code) {
                    return Err(self.status_error(&self.model, status_code, text));
                }
                let resp_json: Value =
                    serde_json::from_str(&text).map_err(|e| LlmError::Json(e.to_string()))?;
                check_complete(&resp_json)?;
                extract_openrouter_content(&resp_json)
            }
        }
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

        let text_part = self.post_chat_text(&prompt, true)?;
        let stripped = strip_code_fences(&text_part);
        let parsed: Value = match serde_json::from_str(stripped) {
            Ok(v) => v,
            Err(e) => {
                if let Some(obj_slice) = extract_json_object(&text_part) {
                    serde_json::from_str(obj_slice).map_err(|e2| {
                        LlmError::Json(format!("Failed to parse LLM JSON: {e2} - Raw: {text_part}"))
                    })?
                } else {
                    return Err(LlmError::Json(format!(
                        "Failed to parse LLM JSON: {e} - Raw: {text_part}"
                    )));
                }
            }
        };

        parse_llm_json(&parsed)
    }

    /// Dedicated extraction of academic references from isolated bibliography text.
    /// Splits large bibliographies into ~8k-char chunks on paragraph/line boundaries so
    /// Gemini's output token limit never truncates long reference lists.
    pub fn extract_references_from_text(
        &self,
        references_text: &str,
    ) -> Result<Vec<ReferenceNode>, LlmError> {
        if references_text.trim().is_empty() {
            return Ok(Vec::new());
        }

        let clean = crate::text_utils::safe_truncate_str(references_text, 120_000);
        let chunks = chunk_bibliography_text(clean, 8_000);
        if chunks.is_empty() {
            return Ok(Vec::new());
        }

        let mut merged = Vec::new();
        let mut seen = std::collections::HashSet::new();
        let mut last_err: Option<LlmError> = None;
        let mut any_ok = false;

        for (idx, chunk) in chunks.iter().enumerate() {
            match self.extract_references_chunk(chunk) {
                Ok(refs) => {
                    // Reject degenerate LLM loops (e.g. >150 entries in a single ~8k-char chunk
                    // is <53 chars/entry and indicates body prose was hallucinated as citations).
                    const MAX_REFS_PER_CHUNK: usize = 150;
                    if refs.len() > MAX_REFS_PER_CHUNK {
                        tracing::warn!(
                            "Bibliography chunk {}/{} returned {} entries (> {MAX_REFS_PER_CHUNK}); rejecting likely LLM loop",
                            idx + 1,
                            chunks.len(),
                            refs.len()
                        );
                        last_err = Some(LlmError::Json(format!(
                            "Rejected degenerate chunk output ({} refs in {} chars)",
                            refs.len(),
                            chunk.len()
                        )));
                        continue;
                    }
                    any_ok = true;
                    for r in refs {
                        let key = if let Some(ref d) = r.doi {
                            format!("doi:{}", crate::model::normalize_doi(d))
                        } else if let Some(ref a) = r.arxiv_id {
                            format!("arxiv:{}", crate::model::normalize_arxiv_id(a))
                        } else if let Some(ref t) = r.title {
                            let norm_t: String = t
                                .to_lowercase()
                                .chars()
                                .filter(|c| c.is_alphanumeric())
                                .collect();
                            format!("t:{}:{}", r.year.unwrap_or(0), norm_t)
                        } else if let Some(ref raw) = r.raw_citation {
                            let norm_r: String = raw
                                .to_lowercase()
                                .chars()
                                .filter(|c| c.is_alphanumeric())
                                .collect();
                            format!("raw:{norm_r}")
                        } else {
                            continue;
                        };
                        if seen.insert(key) {
                            merged.push(r);
                        }
                    }
                }
                Err(e) => {
                    tracing::warn!(
                        "Bibliography chunk {}/{} extraction failed: {e}",
                        idx + 1,
                        chunks.len()
                    );
                    last_err = Some(e);
                }
            }
        }

        if any_ok {
            Ok(merged)
        } else if let Some(err) = last_err {
            Err(err)
        } else {
            Ok(Vec::new())
        }
    }

    fn extract_references_chunk(&self, clean: &str) -> Result<Vec<ReferenceNode>, LlmError> {
        let prompt = format!(
            "You are an expert academic reference and citation extractor. Analyze the following text from the end of a research paper or thesis.\n\
Extract ONLY actual bibliographic reference entries into a clean JSON array.\n\
IMPORTANT:\n\
- IGNORE body prose, equations, figures, tables, acknowledgments, section headings, running headers/footers (e.g. 'PHYSICAL REVIEW A 65 012707'), and internal cross-references such as 'See Eq. (13).', 'See Sec. IV', or 'Fig. 2'.\n\
- If the text contains NO actual bibliographic reference entries, return ONLY: []\n\
- Only use a 4-digit publication year (1500-2030) or null; never use a journal volume number as the year.\n\
Strictly return ONLY a valid JSON array matching this schema:\n\
[\n\
  {{\n\
    \"title\": \"Cited title or null\",\n\
    \"authors\": [{{\"first_name\": \"First Middle\", \"last_name\": \"Last\"}}],\n\
    \"year\": 2015,\n\
    \"venue\": \"Cited journal or conference name\",\n\
    \"doi\": \"10.xxxx/... or null\",\n\
    \"arxiv_id\": \"YYMM.NNNNN or null\",\n\
    \"raw_citation\": \"Unstructured citation text\"\n\
  }}\n\
]\n\n\
BIBLIOGRAPHY TEXT:\n\
---\n\
{clean}\n\
---"
        );

        let text_part = self.post_chat_text(&prompt, false)?;
        let clean_json = strip_code_fences(&text_part);

        let parsed: Value = match serde_json::from_str(clean_json) {
            Ok(v) => v,
            Err(e) => {
                if let Some(repaired) = try_repair_json_array(clean_json) {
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

        let prompt = "You are an expert academic bibliography and citation extractor. Perform OCR on these research paper bibliography / references pages.\nExtract EVERY cited reference into a clean JSON array matching this schema:\n[\n  {\n    \"title\": \"Cited title\",\n    \"authors\": [{\"first_name\": \"First Middle\", \"last_name\": \"Last\"}],\n    \"year\": 2015,\n    \"venue\": \"Cited journal or conference name\",\n    \"doi\": \"10.xxxx/... or null\",\n    \"raw_citation\": \"Unstructured citation text\"\n  }\n]\nIf none of the provided pages contain a bibliography or references section, return ONLY an empty JSON array: []";

        let text_part = self.post_chat_with_images(image_bytes, prompt)?;
        let clean_json = strip_code_fences(&text_part);

        let parsed: Value = match serde_json::from_str(clean_json) {
            Ok(v) => v,
            Err(e) => {
                if let Some(v) = extract_json_array_slice(clean_json)
                    .and_then(|s| serde_json::from_str::<Value>(s).ok())
                {
                    v
                } else if let Some(repaired) = try_repair_json_array(clean_json) {
                    serde_json::from_str(&repaired).map_err(|e2| {
                        LlmError::Json(format!(
                            "Failed to parse LLM vision JSON: {e} (repair also failed: {e2}) - Raw: {text_part}"
                        ))
                    })?
                } else if looks_like_no_references_prose(clean_json) {
                    return Ok(Vec::new());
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

        let text_part = self.post_chat_text(&prompt, false)?;
        let clean_json = strip_code_fences(&text_part);

        let parsed_arr: Value = serde_json::from_str(clean_json)
            .map_err(|e| LlmError::Json(format!("Failed to parse batch JSON: {e}")))?;

        let items = parsed_arr
            .as_array()
            .or_else(|| parsed_arr.get("papers").and_then(|p| p.as_array()));

        let mut results = Vec::new();
        if let Some(arr) = items {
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

    /// Looks up bibliographic metadata via Gemini using the official Google Search Grounding tool.
    /// Useful for unregistered/orphan DOIs (e.g., publisher e-book chapters missing from CrossRef/OpenAlex).
    pub fn lookup_doi_with_search(
        &self,
        doi: &str,
    ) -> Result<Option<LlmExtractedMetadata>, LlmError> {
        self.lookup_metadata_with_search(Some(doi), None, None, None)
    }

    /// Looks up bibliographic metadata via Gemini using the official Google Search Grounding tool.
    pub fn lookup_metadata_with_search(
        &self,
        doi: Option<&str>,
        title: Option<&str>,
        author: Option<&str>,
        isbn: Option<&str>,
    ) -> Result<Option<LlmExtractedMetadata>, LlmError> {
        let mut hints = Vec::new();
        if let Some(d) = doi
            .map(crate::model::normalize_doi)
            .filter(|s| !s.is_empty())
        {
            hints.push(format!("- DOI: {d}"));
        }
        if let Some(i) = isbn.map(str::trim).filter(|s| !s.is_empty()) {
            hints.push(format!("- ISBN: {i}"));
        }
        if let Some(t) = title
            .map(str::trim)
            .filter(|s| !s.is_empty() && *s != "Untitled")
        {
            hints.push(format!("- Title: {t}"));
        }
        if let Some(a) = author.map(str::trim).filter(|s| !s.is_empty()) {
            hints.push(format!("- Author: {a}"));
        }
        if hints.is_empty() {
            return Ok(None);
        }

        let hint_block = hints.join("\n");
        let expected_doi = doi
            .map(crate::model::normalize_doi)
            .filter(|s| !s.is_empty());

        let prompt = format!(
            "Use Google Search to find the authoritative publisher or academic catalog page for this publication:\n\
{hint_block}\n\n\
Rules:\n\
1. Only report facts directly supported by search results. Never fabricate or guess authors, titles, venues, or years.\n\
2. If you cannot verify the exact publication from search results, return {{\"found\": false}}.\n\
3. Return ONLY a single raw JSON object (no markdown fences or commentary) matching this schema:\n\
{{\n\
  \"found\": true,\n\
  \"title\": \"Exact paper or chapter title\",\n\
  \"authors\": [{{\"first_name\": \"First Middle\", \"last_name\": \"Last\"}}],\n\
  \"publication_date\": \"YYYY-MM-DD or YYYY-MM or YYYY or null\",\n\
  \"year\": 1983,\n\
  \"venue\": \"Journal, conference, or book/proceedings title or null\",\n\
  \"publisher\": \"Publisher organization or null\",\n\
  \"doi\": \"10.xxxx/... or null\",\n\
  \"arxiv_id\": \"arXiv ID or null\",\n\
  \"author_keywords\": [\"keyword1\"],\n\
  \"abstract_text\": \"Abstract text if found, else null\"\n\
}}"
        );

        if self.provider == LlmProvider::OpenRouter {
            let url = format!("{}/chat/completions", self.base_url);
            let mut body = json!({
                "model": self.search_model,
                "messages": [{ "role": "user", "content": prompt }],
            });
            limit_openrouter_answer(&mut body, SEARCH_ANSWER_MAX_TOKENS);
            if !self.search_model.ends_with(":online") {
                body["plugins"] = json!([{ "id": "web", "max_results": 5 }]);
            }
            let (status_code, text) = self.send_json_post(&url, &body, true)?;
            if !(200..300).contains(&status_code) {
                return Err(self.status_error(&self.search_model, status_code, text));
            }
            let resp_json: Value =
                serde_json::from_str(&text).map_err(|e| LlmError::Json(e.to_string()))?;
            check_complete(&resp_json)?;
            let cost = resp_json.pointer("/usage/cost").and_then(Value::as_f64);
            tracing::info!("Web search with {}: {cost:?} US dollars", self.search_model);
            let content = extract_openrouter_content(&resp_json)?;
            return parse_grounded_search_text(&content, expected_doi.as_deref());
        }

        // Gemini rejects combining `tools: [{ "google_search": {} }]` with `responseMimeType: "application/json"`.
        let body = json!({
            "contents": [
                {
                    "parts": [
                        { "text": prompt }
                    ]
                }
            ],
            "tools": [
                { "google_search": {} }
            ]
        });

        let mut models = vec![self.search_model.clone()];
        if self.model != self.search_model {
            models.push(self.model.clone());
        }

        let mut last_err: Option<LlmError> = None;
        for model in models {
            let url = format!("{}/models/{}:generateContent", self.base_url, model);
            let (status_code, text) = match self.send_json_post(&url, &body, false) {
                Ok(res) => res,
                Err(e) => {
                    last_err = Some(e);
                    continue;
                }
            };

            if status_code == 404 {
                last_err = Some(self.status_error(&model, status_code, text));
                continue;
            }
            if !(200..300).contains(&status_code) {
                return Err(LlmError::Status(status_code, text));
            }

            let resp_json: Value =
                serde_json::from_str(&text).map_err(|e| LlmError::Json(e.to_string()))?;

            match parse_grounded_search_response(&resp_json, expected_doi.as_deref()) {
                Ok(res) => return Ok(res),
                Err(LlmError::Json(msg)) if msg.contains("Missing candidate parts") => {
                    tracing::warn!(
                        "Gemini search grounding via {model} returned no candidate parts: {msg}"
                    );
                    last_err = Some(LlmError::Json(msg));
                    continue;
                }
                Err(e) => return Err(e),
            }
        }

        Err(last_err.unwrap_or_else(|| {
            LlmError::Json("Gemini search grounding failed for all candidate models".to_string())
        }))
    }
}

/// Strips optional markdown code fences (` ```json ... ``` ` or ` ``` ... ``` `) from raw LLM output.
pub fn strip_code_fences(raw: &str) -> &str {
    let trimmed = raw.trim();
    if !trimmed.starts_with("```") {
        return trimmed;
    }
    let Some(first_nl) = trimmed.find('\n') else {
        return trimmed;
    };
    let inner = &trimmed[first_nl + 1..];
    if let Some(last_fence) = inner.rfind("```") {
        inner[..last_fence].trim()
    } else {
        inner.trim()
    }
}

/// Extracts the assistant message text from an OpenRouter `/chat/completions` JSON response.
pub fn extract_openrouter_content(resp_json: &Value) -> Result<String, LlmError> {
    if let Some(err_msg) = resp_json.pointer("/error/message").and_then(|m| m.as_str()) {
        let code = resp_json
            .pointer("/error/code")
            .and_then(|c| c.as_u64())
            .unwrap_or(500) as u16;
        return Err(LlmError::Status(code, err_msg.to_string()));
    }

    let content_val = resp_json
        .pointer("/choices/0/message/content")
        .ok_or_else(|| {
            LlmError::Json("Missing choices[0].message.content in OpenRouter response".to_string())
        })?;

    if let Some(s) = content_val.as_str() {
        let trimmed = s.trim();
        if trimmed.is_empty() {
            return Err(LlmError::Json(
                "Empty content in OpenRouter response".to_string(),
            ));
        }
        return Ok(trimmed.to_string());
    }

    if let Some(arr) = content_val.as_array() {
        let mut combined = String::new();
        for part in arr {
            if let Some(t) = part.get("text").and_then(|v| v.as_str()) {
                if !t.is_empty() {
                    if !combined.is_empty() {
                        combined.push('\n');
                    }
                    combined.push_str(t);
                }
            }
        }
        let trimmed = combined.trim();
        if !trimmed.is_empty() {
            return Ok(trimmed.to_string());
        }
    }

    Err(LlmError::Json(
        "Missing text content in OpenRouter response".to_string(),
    ))
}

/// Extracts the outermost balanced `{ ... }` JSON object from raw LLM output,
/// stripping optional markdown code fences and ignoring braces inside JSON strings.
pub fn extract_json_object(raw: &str) -> Option<&str> {
    let stripped = strip_code_fences(raw);

    let start = stripped.find('{')?;
    let bytes = stripped.as_bytes();
    let mut depth: usize = 0;
    let mut in_string = false;
    let mut escaped = false;

    for (rel_idx, &b) in bytes[start..].iter().enumerate() {
        if in_string {
            if escaped {
                escaped = false;
                continue;
            }
            if b == b'\\' {
                escaped = true;
            } else if b == b'"' {
                in_string = false;
            }
            continue;
        }
        match b {
            b'"' => in_string = true,
            b'{' => depth += 1,
            b'}' => {
                depth = depth.saturating_sub(1);
                if depth == 0 {
                    return Some(&stripped[start..=start + rel_idx]);
                }
            }
            _ => {}
        }
    }

    None
}

/// Parses grounded search JSON text returned by either Gemini Search Grounding
/// or OpenRouter web search into `Option<LlmExtractedMetadata>`.
pub fn parse_grounded_search_text(
    combined: &str,
    expected_doi: Option<&str>,
) -> Result<Option<LlmExtractedMetadata>, LlmError> {
    if combined.trim().is_empty() {
        return Err(LlmError::Json(
            "Missing candidate text in grounded search response".to_string(),
        ));
    }

    let json_slice = extract_json_object(combined).ok_or_else(|| {
        LlmError::Json(format!(
            "Failed to locate JSON object in grounded search response: {combined}"
        ))
    })?;

    let parsed: Value = serde_json::from_str(json_slice).map_err(|e| {
        LlmError::Json(format!(
            "Failed to parse grounded search JSON: {e} - Raw: {json_slice}"
        ))
    })?;

    if parsed.get("found").and_then(|v| v.as_bool()) == Some(false) {
        return Ok(None);
    }

    let mut meta = parse_llm_json(&parsed)?;
    if meta.title.is_empty()
        || meta.title == "Untitled"
        || !crate::text_utils::is_plausible_title(&meta.title)
    {
        return Ok(None);
    }

    meta.doi = meta
        .doi
        .as_deref()
        .map(crate::model::normalize_doi)
        .filter(|s| !s.is_empty() && !s.eq_ignore_ascii_case("null"));

    if let Some(exp) = expected_doi {
        let exp_norm = crate::model::normalize_doi(exp);
        if !exp_norm.is_empty() {
            match meta.doi.as_deref() {
                None => {
                    meta.doi = Some(exp_norm);
                }
                Some(found) => {
                    let found_l = found.to_lowercase();
                    let exp_l = exp_norm.to_lowercase();
                    let compatible = found.eq_ignore_ascii_case(&exp_norm)
                        || exp_l.starts_with(&found_l)
                        || found_l.starts_with(&exp_l);
                    if !compatible {
                        return Ok(None);
                    }
                    // If search returned the parent book DOI for a chapter DOI, keep the chapter DOI.
                    if exp_l.starts_with(&found_l) && exp_norm.len() > found.len() {
                        meta.doi = Some(exp_norm);
                    }
                }
            }
        }
    }

    Ok(Some(meta))
}

/// Parses a Gemini `generateContent` response with Google Search grounding into `Option<LlmExtractedMetadata>`.
pub fn parse_grounded_search_response(
    resp_json: &Value,
    expected_doi: Option<&str>,
) -> Result<Option<LlmExtractedMetadata>, LlmError> {
    if let Some(gm) = resp_json.pointer("/candidates/0/groundingMetadata") {
        let chunk_count = gm
            .get("groundingChunks")
            .and_then(|c| c.as_array())
            .map(|a| a.len())
            .unwrap_or(0);
        let queries: Vec<&str> = gm
            .get("webSearchQueries")
            .and_then(|q| q.as_array())
            .map(|arr| arr.iter().filter_map(|v| v.as_str()).collect())
            .unwrap_or_default();
        tracing::debug!(
            "Gemini Search Grounding returned {} chunks for queries {:?}",
            chunk_count,
            queries
        );
    }

    let parts = resp_json
        .pointer("/candidates/0/content/parts")
        .and_then(|p| p.as_array())
        .ok_or_else(|| {
            let finish = resp_json
                .pointer("/candidates/0/finishReason")
                .and_then(|v| v.as_str())
                .unwrap_or("unknown");
            let raw_json = resp_json.to_string();
            let raw = crate::text_utils::safe_truncate_str(&raw_json, 300);
            LlmError::Json(format!(
                "Missing candidate parts in Gemini response (finishReason={finish}): {raw}"
            ))
        })?;

    let mut combined = String::new();
    for part in parts {
        if let Some(t) = part.get("text").and_then(|v| v.as_str()) {
            if !combined.is_empty() {
                combined.push('\n');
            }
            combined.push_str(t);
        }
    }

    if combined.trim().is_empty() {
        return Err(LlmError::Json(
            "Missing candidate text in Gemini response".to_string(),
        ));
    }

    parse_grounded_search_text(&combined, expected_doi)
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
    let abstract_text = parsed
        .get("abstract_text")
        .or_else(|| parsed.get("abstract"))
        .and_then(|a| a.as_str())
        .map(str::trim)
        .filter(|s| !s.is_empty() && !s.eq_ignore_ascii_case("null"))
        .map(str::to_string);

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
        abstract_text,
        references,
    })
}

/// Returns `true` when an LLM-extracted reference entry is clearly bogus prose,
/// an internal cross-reference (`"See Eq. (13)."`), or a bare running header.
fn is_bogus_llm_reference(
    title: Option<&str>,
    authors: &[Author],
    year: Option<i32>,
    venue: Option<&str>,
    doi: Option<&str>,
    arxiv_id: Option<&str>,
    raw_citation: Option<&str>,
) -> bool {
    if doi.is_some() || arxiv_id.is_some() {
        return false;
    }

    let raw_lower = raw_citation
        .map(|s| s.trim().to_ascii_lowercase())
        .unwrap_or_default();
    let is_internal_ptr = [
        "see eq",
        "see sec",
        "see fig",
        "see table",
        "see ref",
        "see appendix",
        "eq. (",
        "eq.(",
        "sec. ",
        "fig. ",
        "table ",
    ]
    .iter()
    .any(|p| raw_lower.starts_with(p));

    let has_title = title.map(|t| !t.trim().is_empty()).unwrap_or(false);
    let has_authors = !authors.is_empty();

    // No title, no authors, no DOI/arXiv: reject internal pointers and very short fragments.
    if !has_title && !has_authors {
        if is_internal_ptr || raw_lower.len() < 25 {
            return true;
        }
    }

    // Running-header-only junk: e.g. title="PHYSICAL REVIEW A", no authors/year/venue/DOI.
    if has_title && !has_authors && year.is_none() && venue.is_none() {
        let t = title.unwrap_or("").trim();
        let all_upper_or_punct = t
            .chars()
            .all(|c| !c.is_alphabetic() || c.is_ascii_uppercase());
        if all_upper_or_punct && t.len() <= 35 {
            return true;
        }
    }

    false
}

/// Parses an array of JSON reference objects into normalized `ReferenceNode` structs.
pub fn parse_reference_array(ref_arr: &[Value]) -> Vec<ReferenceNode> {
    let mut references = Vec::new();
    for (i, r_val) in ref_arr.iter().enumerate() {
        let ref_title = r_val
            .get("title")
            .and_then(|t| t.as_str())
            .map(|s| s.trim().to_string())
            .filter(|s| !s.is_empty() && !s.eq_ignore_ascii_case("null"));
        let ref_year = r_val
            .get("year")
            .and_then(|y| y.as_i64())
            .map(|n| n as i32)
            .filter(|&y| (1500..=2030).contains(&y));
        let ref_venue = r_val
            .get("venue")
            .and_then(|v| v.as_str())
            .map(|s| s.trim().to_string())
            .filter(|s| !s.is_empty() && !s.eq_ignore_ascii_case("null"));
        let raw_citation = r_val
            .get("raw_citation")
            .and_then(|c| c.as_str())
            .map(|s| s.trim().to_string())
            .filter(|s| !s.is_empty() && !s.eq_ignore_ascii_case("null"));

        let ref_doi = r_val
            .get("doi")
            .and_then(|d| d.as_str())
            .map(crate::model::normalize_doi)
            .filter(|s| !s.is_empty() && s != "null")
            .or_else(|| {
                raw_citation
                    .as_deref()
                    .and_then(crate::citation_parser::extract_doi)
                    .map(|d| crate::model::normalize_doi(&d))
            });

        let ref_arxiv = r_val
            .get("arxiv_id")
            .and_then(|a| a.as_str())
            .map(crate::model::normalize_arxiv_id)
            .filter(|s| !s.is_empty() && s != "null")
            .or_else(|| {
                raw_citation
                    .as_deref()
                    .and_then(crate::citation_parser::extract_arxiv_id)
                    .map(|a| crate::model::normalize_arxiv_id(&a))
            });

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

        if is_bogus_llm_reference(
            ref_title.as_deref(),
            &ref_authors,
            ref_year,
            ref_venue.as_deref(),
            ref_doi.as_deref(),
            ref_arxiv.as_deref(),
            raw_citation.as_deref(),
        ) {
            continue;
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
            arxiv_id: ref_arxiv,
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

fn read_non_empty_env(name: &str) -> Option<String> {
    std::env::var(name)
        .ok()
        .map(|v| v.trim().to_string())
        .filter(|v| !v.is_empty())
}

fn provider_for_key(default_provider: LlmProvider, api_key: String) -> LlmCredential {
    let provider = if is_openrouter_key(&api_key) {
        LlmProvider::OpenRouter
    } else {
        default_provider
    };
    LlmCredential { provider, api_key }
}

/// Searches for `GEMINI_API_KEY` or `GOOGLE_API_KEY` from process environment,
/// the OS keyring (when the `keyring` feature is enabled), `.env` files, or `~/.mouse/.env`.
pub fn find_gemini_api_key() -> Option<String> {
    for name in ["GEMINI_API_KEY", "GOOGLE_API_KEY"] {
        if let Some(val) = read_non_empty_env(name) {
            return Some(val);
        }
    }

    #[cfg(feature = "keyring")]
    if let Some(key) = crate::keyring::read_keyring_gemini_key() {
        return Some(key);
    }

    crate::http_client::find_env_var_in_dotenv(&["GEMINI_API_KEY", "GOOGLE_API_KEY"])
}

/// Searches for `OPENROUTER_API_KEY` from process environment,
/// the OS keyring (when the `keyring` feature is enabled), `.env` files, or `~/.mouse/.env`.
pub fn find_openrouter_api_key() -> Option<String> {
    if let Some(val) = read_non_empty_env("OPENROUTER_API_KEY") {
        return Some(val);
    }

    #[cfg(feature = "keyring")]
    if let Some(key) = crate::keyring::read_keyring_openrouter_key() {
        return Some(key);
    }

    crate::http_client::find_env_var_in_dotenv(&["OPENROUTER_API_KEY"])
}

/// Collects all unique API keys for `provider` across Environment, OS keyring pool, and `.env`
/// files, ordered highest-priority (and active pool key) first.
pub fn find_llm_keys_for_provider(provider: LlmProvider) -> Vec<String> {
    let mut keys = Vec::new();
    let mut push_unique = |k: String| {
        let trimmed = k.trim();
        if !trimmed.is_empty() && !keys.iter().any(|existing| existing == trimmed) {
            keys.push(trimmed.to_string());
        }
    };

    match provider {
        LlmProvider::Gemini => {
            for name in ["GEMINI_API_KEY", "GOOGLE_API_KEY"] {
                if let Some(val) = read_non_empty_env(name) {
                    if !is_openrouter_key(&val) {
                        push_unique(val);
                    }
                }
            }
            #[cfg(feature = "keyring")]
            for k in crate::keyring::read_keyring_gemini_keys() {
                if !is_openrouter_key(&k) {
                    push_unique(k);
                }
            }
            if let Some(val) =
                crate::http_client::find_env_var_in_dotenv(&["GEMINI_API_KEY", "GOOGLE_API_KEY"])
            {
                if !is_openrouter_key(&val) {
                    push_unique(val);
                }
            }
        }
        LlmProvider::OpenRouter => {
            if let Some(val) = read_non_empty_env("OPENROUTER_API_KEY") {
                push_unique(val);
            }
            #[cfg(feature = "keyring")]
            for k in crate::keyring::read_keyring_openrouter_keys() {
                push_unique(k);
            }
            if let Some(val) = crate::http_client::find_env_var_in_dotenv(&["OPENROUTER_API_KEY"]) {
                push_unique(val);
            }
        }
    }

    keys
}

/// Resolves the highest-priority LLM credential across Gemini and OpenRouter.
///
/// Precedence:
/// 1. Optional `MOUSE_LLM_PROVIDER` (`"openrouter"` or `"gemini"`, env or `.env`) forces that provider.
/// 2. Otherwise checks source tiers in order: **Environment > OS Keyring > `.env` files**.
///    Within the same tier, order is controlled by `llm_provider_priority` in `~/.mouse/config.json`
///    (default: **Gemini first**, then OpenRouter).
/// 3. Any key starting with `"sk-or-"` is treated as `LlmProvider::OpenRouter`.
pub fn find_llm_credential() -> Option<LlmCredential> {
    if let Some(pref) = crate::http_client::find_env_var(&["MOUSE_LLM_PROVIDER"]) {
        let lower = pref.trim().to_ascii_lowercase();
        if lower == "openrouter" {
            return find_openrouter_api_key().map(|k| LlmCredential {
                provider: LlmProvider::OpenRouter,
                api_key: k,
            });
        }
        if lower == "gemini" || lower == "google" {
            return find_gemini_api_key().map(|k| provider_for_key(LlmProvider::Gemini, k));
        }
    }

    let prefer_openrouter = matches!(
        crate::config::load_config().llm_provider_priority,
        crate::config::LlmProviderPriority::OpenRouter
    );
    let tier_order = if prefer_openrouter {
        [LlmProvider::OpenRouter, LlmProvider::Gemini]
    } else {
        [LlmProvider::Gemini, LlmProvider::OpenRouter]
    };

    let check_env = |p: LlmProvider| match p {
        LlmProvider::OpenRouter => {
            read_non_empty_env("OPENROUTER_API_KEY").map(|k| LlmCredential {
                provider: LlmProvider::OpenRouter,
                api_key: k,
            })
        }
        LlmProvider::Gemini => ["GEMINI_API_KEY", "GOOGLE_API_KEY"]
            .into_iter()
            .find_map(read_non_empty_env)
            .map(|k| provider_for_key(LlmProvider::Gemini, k)),
    };

    #[cfg(feature = "keyring")]
    let check_keyring = |p: LlmProvider| match p {
        LlmProvider::OpenRouter => {
            crate::keyring::read_keyring_openrouter_key().map(|k| LlmCredential {
                provider: LlmProvider::OpenRouter,
                api_key: k,
            })
        }
        LlmProvider::Gemini => crate::keyring::read_keyring_gemini_key()
            .map(|k| provider_for_key(LlmProvider::Gemini, k)),
    };

    let check_dotenv = |p: LlmProvider| match p {
        LlmProvider::OpenRouter => {
            crate::http_client::find_env_var_in_dotenv(&["OPENROUTER_API_KEY"]).map(|k| {
                LlmCredential {
                    provider: LlmProvider::OpenRouter,
                    api_key: k,
                }
            })
        }
        LlmProvider::Gemini => {
            crate::http_client::find_env_var_in_dotenv(&["GEMINI_API_KEY", "GOOGLE_API_KEY"])
                .map(|k| provider_for_key(LlmProvider::Gemini, k))
        }
    };

    // Tier 1: Process environment
    for p in tier_order {
        if let Some(c) = check_env(p) {
            return Some(c);
        }
    }

    // Tier 2: OS keyring
    #[cfg(feature = "keyring")]
    for p in tier_order {
        if let Some(c) = check_keyring(p) {
            return Some(c);
        }
    }

    // Tier 3: .env files
    for p in tier_order {
        if let Some(c) = check_dotenv(p) {
            return Some(c);
        }
    }

    None
}

/// Splits a bibliography text into chunks of at most `max_chars` without breaking mid-line.
pub fn chunk_bibliography_text(text: &str, max_chars: usize) -> Vec<String> {
    let trimmed = text.trim();
    if trimmed.is_empty() {
        return Vec::new();
    }
    let limit = max_chars.max(500);
    if trimmed.len() <= limit {
        return vec![trimmed.to_string()];
    }

    // Group lines into paragraphs separated by blank lines
    let mut paragraphs: Vec<String> = Vec::new();
    let mut current_para: Vec<&str> = Vec::new();
    for line in trimmed.lines() {
        if line.trim().is_empty() {
            if !current_para.is_empty() {
                paragraphs.push(current_para.join("\n"));
                current_para.clear();
            }
        } else {
            current_para.push(line);
        }
    }
    if !current_para.is_empty() {
        paragraphs.push(current_para.join("\n"));
    }

    let mut chunks = Vec::new();
    let mut buf = String::new();

    for para in paragraphs {
        if para.len() <= limit {
            let needed = if buf.is_empty() {
                para.len()
            } else {
                buf.len() + 2 + para.len()
            };
            if needed <= limit {
                if !buf.is_empty() {
                    buf.push_str("\n\n");
                }
                buf.push_str(&para);
            } else {
                chunks.push(std::mem::take(&mut buf));
                buf.push_str(&para);
            }
        } else {
            if !buf.is_empty() {
                chunks.push(std::mem::take(&mut buf));
            }
            // Paragraph exceeds `limit`: split on single lines
            for line in para.lines() {
                if line.len() > limit {
                    if !buf.is_empty() {
                        chunks.push(std::mem::take(&mut buf));
                    }
                    let mut rest = line;
                    while rest.len() > limit {
                        let piece = crate::text_utils::safe_truncate_str(rest, limit);
                        if piece.is_empty() {
                            break;
                        }
                        chunks.push(piece.to_string());
                        rest = &rest[piece.len()..];
                    }
                    if !rest.is_empty() {
                        buf.push_str(rest);
                    }
                    continue;
                }
                let needed = if buf.is_empty() {
                    line.len()
                } else {
                    buf.len() + 1 + line.len()
                };
                if needed <= limit {
                    if !buf.is_empty() {
                        buf.push('\n');
                    }
                    buf.push_str(line);
                } else {
                    chunks.push(std::mem::take(&mut buf));
                    buf.push_str(line);
                }
            }
        }
    }

    if !buf.is_empty() {
        chunks.push(buf);
    }

    chunks
}

/// Detects prose-only refusals/explanations where a vision model explicitly states no
/// bibliography or references section appears in the rendered pages.
fn looks_like_no_references_prose(s: &str) -> bool {
    let low = s.to_lowercase();
    (low.contains("bibliography") || low.contains("reference"))
        && (low.contains("not appear to contain")
            || low.contains("do not contain")
            || low.contains("does not contain")
            || low.contains("did not find")
            || low.contains("no bibliography")
            || low.contains("no references"))
}

/// Extracts the outermost `[...]` JSON array substring when a model wraps its response in prose.
fn extract_json_array_slice(s: &str) -> Option<&str> {
    let start = s.find('[')?;
    let end = s.rfind(']')?;
    if end > start {
        Some(&s[start..=end])
    } else {
        None
    }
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

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_missing_model_and_cut_off_answer_are_named() {
        let llm = GeminiExtractor::with_credential(LlmCredential {
            provider: LlmProvider::OpenRouter,
            api_key: "test".to_string(),
        });
        let gone = llm.status_error("maker/old", 404, "No endpoints found".to_string());
        assert!(gone
            .to_string()
            .starts_with("OpenRouter no longer offers the model maker/old."));
        let blocked = llm.status_error("maker/old", 404, "… your data policy".to_string());
        assert!(matches!(blocked, LlmError::Status(404, _)));

        let cut = [
            json!({ "choices": [{ "finish_reason": "length" }] }),
            json!({ "candidates": [{ "finishReason": "MAX_TOKENS" }] }),
        ];
        assert!(cut
            .iter()
            .all(|r| matches!(check_complete(r), Err(LlmError::CutOff))));
        assert!(check_complete(&json!({ "choices": [{ "finish_reason": "stop" }] })).is_ok());
    }

    #[test]
    fn test_looks_like_no_references_prose() {
        assert!(looks_like_no_references_prose(
            "I did not find any bibliography or references section in the provided pages."
        ));
        assert!(looks_like_no_references_prose(
            "The provided images do not appear to contain any bibliography or reference lists."
        ));
        assert!(!looks_like_no_references_prose("Internal server error"));
        assert!(!looks_like_no_references_prose(
            "{\"error\": \"rate limited\"}"
        ));
    }

    #[test]
    fn test_extract_json_array_slice() {
        let wrapped = "I did not find any bibliography.\n[]";
        assert_eq!(extract_json_array_slice(wrapped), Some("[]"));
        let wrapped_obj = "Here are the refs:\n[{\"title\": \"A\"}]\nDone.";
        assert_eq!(
            extract_json_array_slice(wrapped_obj),
            Some("[{\"title\": \"A\"}]")
        );
        assert_eq!(extract_json_array_slice("no array here"), None);
    }

    #[test]
    fn test_try_repair_json_array() {
        let truncated = r#"[{"title": "Paper 1", "year": 2020}, {"title": "Paper 2", "yea"#;
        let repaired = try_repair_json_array(truncated).expect("should repair");
        let parsed: serde_json::Value = serde_json::from_str(&repaired).expect("valid json");
        assert_eq!(parsed.as_array().unwrap().len(), 1);
    }

    #[test]
    fn test_chunk_bibliography_text_respects_paragraphs_and_lines() {
        let p1 = "Author A (2020). First paper title that is reasonably long.".repeat(6);
        let p2 = "Author B (2021). Second paper title that is reasonably long.".repeat(6);
        let p3 = "Author C (2022). Third paper title that is reasonably long.".repeat(6);
        let text = format!("{p1}\n\n{p2}\n\n{p3}");
        let chunks = chunk_bibliography_text(&text, 500);
        assert!(chunks.len() >= 2);
        for c in &chunks {
            assert!(c.len() <= 500, "chunk len {} exceeded 500", c.len());
        }
        let rejoined = chunks.join("\n\n");
        assert!(rejoined.contains("Author A"));
        assert!(rejoined.contains("Author B"));
        assert!(rejoined.contains("Author C"));
    }

    #[test]
    fn test_parse_reference_array_extracts_arxiv_and_doi_from_raw() {
        let arr = serde_json::json!([
            {
                "title": "Group Invariant Scattering",
                "authors": [{"first_name": "Stephane", "last_name": "Mallat"}],
                "year": 2012,
                "venue": "CPAM",
                "doi": null,
                "raw_citation": "S. Mallat. Group invariant scattering. arXiv preprint arXiv:1101.2286v3, 2012. doi:10.1002/cpa.21413"
            },
            {
                "title": "Neural Tangents",
                "authors": [],
                "year": 2020,
                "arxiv_id": "arXiv:1912.02803v1",
                "doi": "https://doi.org/10.5555/test"
            }
        ]);
        let refs = parse_reference_array(arr.as_array().unwrap());
        assert_eq!(refs.len(), 2);
        assert_eq!(refs[0].arxiv_id.as_deref(), Some("1101.2286"));
        assert_eq!(refs[0].doi.as_deref(), Some("10.1002/cpa.21413"));
        assert_eq!(refs[1].arxiv_id.as_deref(), Some("1912.02803"));
        assert_eq!(refs[1].doi.as_deref(), Some("10.5555/test"));
    }

    #[test]
    fn test_extract_json_object_handles_fences_prose_and_string_braces() {
        let fenced = "Here is what I found:\n```json\n{\"found\": true, \"title\": \"Brace {test} paper\"}\n```\nDone.";
        let extracted = extract_json_object(fenced).expect("extract fenced json");
        assert_eq!(
            extracted,
            "{\"found\": true, \"title\": \"Brace {test} paper\"}"
        );
    }

    #[test]
    fn test_parse_grounded_search_response_siam_chapter() {
        let resp = serde_json::json!({
            "candidates": [{
                "content": {
                    "parts": [{
                        "text": "```json\n{\n  \"found\": true,\n  \"title\": \"The Seismic Inverse Problem as a Sequence of Before Stack Migrations\",\n  \"authors\": [{\"first_name\": \"Patrick\", \"last_name\": \"Lailly\"}],\n  \"publication_date\": \"1983\",\n  \"year\": 1983,\n  \"venue\": \"Conference on Inverse Scattering: Theory and Application\",\n  \"publisher\": \"SIAM\",\n  \"doi\": \"10.1137/1.9781611979312\",\n  \"arxiv_id\": null,\n  \"author_keywords\": [],\n  \"abstract_text\": null\n}\n```"
                    }]
                },
                "groundingMetadata": {
                    "webSearchQueries": ["10.1137/1.9781611979312.11"],
                    "groundingChunks": [{"web": {"uri": "https://epubs.siam.org/doi/abs/10.1137/1.9781611979312.11"}}]
                }
            }]
        });

        let meta = parse_grounded_search_response(&resp, Some("10.1137/1.9781611979312.11"))
            .expect("valid parse")
            .expect("should find metadata");
        assert_eq!(
            meta.title,
            "The Seismic Inverse Problem as a Sequence of Before Stack Migrations"
        );
        assert_eq!(meta.authors.len(), 1);
        assert_eq!(meta.authors[0].last_name, "Lailly");
        assert_eq!(meta.year, Some(1983));
        assert_eq!(meta.doi.as_deref(), Some("10.1137/1.9781611979312.11"));
        assert_eq!(meta.publisher.as_deref(), Some("SIAM"));
    }

    #[test]
    fn test_parse_grounded_search_response_not_found_and_doi_mismatch() {
        let not_found = serde_json::json!({
            "candidates": [{
                "content": { "parts": [{ "text": "{\"found\": false}" }] }
            }]
        });
        assert!(
            parse_grounded_search_response(&not_found, Some("10.1137/1.9781611979312.11"))
                .unwrap()
                .is_none()
        );

        let wrong_doi = serde_json::json!({
            "candidates": [{
                "content": {
                    "parts": [{
                        "text": "{\"found\": true, \"title\": \"Some Other Paper\", \"doi\": \"10.1000/unrelated\"}"
                    }]
                }
            }]
        });
        assert!(
            parse_grounded_search_response(&wrong_doi, Some("10.1137/1.9781611979312.11"))
                .unwrap()
                .is_none()
        );
    }

    #[test]
    fn test_openrouter_helpers_and_grounded_search() {
        assert!(is_openrouter_key("sk-or-v1-abc123"));
        assert!(!is_openrouter_key("AIzaSyDummy"));

        assert_eq!(
            strip_code_fences("```json\n[{\"title\":\"A\"}]\n```"),
            "[{\"title\":\"A\"}]"
        );

        let or_str_resp = serde_json::json!({
            "choices": [{
                "message": {
                    "role": "assistant",
                    "content": "```json\n{\"found\": true, \"title\": \"Wave Equation Migration\", \"authors\": [{\"first_name\": \"Jon\", \"last_name\": \"Claerbout\"}], \"year\": 1985, \"doi\": \"10.1190/test\"}\n```"
                }
            }]
        });
        let content = extract_openrouter_content(&or_str_resp).expect("content string");
        let meta = parse_grounded_search_text(&content, Some("10.1190/test"))
            .expect("parse")
            .expect("found");
        assert_eq!(meta.title, "Wave Equation Migration");
        assert_eq!(meta.year, Some(1985));

        let or_parts_resp = serde_json::json!({
            "choices": [{
                "message": {
                    "content": [
                        { "type": "text", "text": "{\"found\": false}" }
                    ]
                }
            }]
        });
        let content_parts = extract_openrouter_content(&or_parts_resp).expect("content parts");
        assert!(parse_grounded_search_text(&content_parts, None)
            .unwrap()
            .is_none());

        let err_resp = serde_json::json!({
            "error": { "code": 402, "message": "Insufficient credits" }
        });
        assert!(matches!(
            extract_openrouter_content(&err_resp),
            Err(LlmError::Status(402, _))
        ));
    }

    #[test]
    fn test_parse_reference_array_filters_bogus_entries_and_clamps_year() {
        let arr = serde_json::json!([
            {
                "title": "PHYSICAL REVIEW A",
                "authors": [],
                "year": 65,
                "venue": null,
                "doi": null,
                "raw_citation": "PHYSICAL REVIEW A 65 012707"
            },
            {
                "title": null,
                "authors": [],
                "year": null,
                "raw_citation": "See Eq. (13)."
            },
            {
                "title": null,
                "authors": [],
                "year": null,
                "raw_citation": "See Sec. IV"
            },
            {
                "title": "Elements of Soliton Theory",
                "authors": [{"first_name": "G. L.", "last_name": "Lamb"}],
                "year": 1980,
                "venue": "Wiley",
                "doi": null,
                "raw_citation": "G. L. Lamb, Jr., Elements of Soliton Theory (Wiley, New York, 1980)."
            },
            {
                "title": null,
                "authors": [],
                "year": 2001,
                "doi": "10.1103/PhysRevA.65.012707",
                "raw_citation": null
            }
        ]);
        let refs = parse_reference_array(arr.as_array().unwrap());
        assert_eq!(refs.len(), 2);
        assert_eq!(refs[0].title.as_deref(), Some("Elements of Soliton Theory"));
        assert_eq!(refs[0].year, Some(1980));
        assert_eq!(refs[1].doi.as_deref(), Some("10.1103/physreva.65.012707"));
    }
}
