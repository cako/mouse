use crate::model::{Author, ReferenceNode};
use flate2::read::GzDecoder;
use regex::Regex;
use std::io::Read;
use std::sync::LazyLock;
use tar::Archive;

#[derive(Debug, Clone)]
pub struct ArxivMetadata {
    pub title: String,
    pub authors: Vec<Author>,
    pub publication_date: Option<String>,
    pub year: Option<i32>,
    pub venue: Option<String>,
    pub author_keywords: Vec<String>,
    pub publisher: Option<String>,
    pub doi: Option<String>,
    pub arxiv_id: String,
    pub abstract_text: Option<String>,
    pub tex_source: Option<String>,
    pub references: Vec<ReferenceNode>,
}

#[derive(Debug)]
pub enum ArxivError {
    Network(String),
    Status(u16, String),
    Parse(String),
}

impl std::fmt::Display for ArxivError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            ArxivError::Network(s) => write!(f, "Network error: {s}"),
            ArxivError::Status(c, s) => write!(f, "Status {c}: {s}"),
            ArxivError::Parse(s) => write!(f, "Parse error: {s}"),
        }
    }
}

impl std::error::Error for ArxivError {}

impl From<reqwest::Error> for ArxivError {
    fn from(e: reqwest::Error) -> Self {
        ArxivError::Network(e.to_string())
    }
}

pub struct ArxivClient {
    client: reqwest::blocking::Client,
}

impl Default for ArxivClient {
    fn default() -> Self {
        Self::new()
    }
}

static ID_RE: LazyLock<Regex> = LazyLock::new(|| Regex::new(r"(?s)<id>(.*?)</id>").unwrap());
static TITLE_RE: LazyLock<Regex> =
    LazyLock::new(|| Regex::new(r"(?s)<title>(.*?)</title>").unwrap());
static AUTHOR_RE: LazyLock<Regex> =
    LazyLock::new(|| Regex::new(r"(?s)<author>\s*<name>(.*?)</name>").unwrap());
static PUBLISHED_RE: LazyLock<Regex> =
    LazyLock::new(|| Regex::new(r"<published>(\d{4})-(\d{2})-(\d{2})").unwrap());
static SUMMARY_RE: LazyLock<Regex> =
    LazyLock::new(|| Regex::new(r"(?s)<summary>(.*?)</summary>").unwrap());
static CATEGORY_RE: LazyLock<Regex> =
    LazyLock::new(|| Regex::new(r#"<category term="([^"]+)""#).unwrap());
static DOI_RE: LazyLock<Regex> =
    LazyLock::new(|| Regex::new(r"<arxiv:doi>([^<]+)</arxiv:doi>").unwrap());
static JOURNAL_RE: LazyLock<Regex> =
    LazyLock::new(|| Regex::new(r"<arxiv:journal_ref>([^<]+)</arxiv:journal_ref>").unwrap());

fn wait_for_arxiv_rate_limit() {
    static LAST_ARXIV_REQ: std::sync::Mutex<Option<std::time::Instant>> =
        std::sync::Mutex::new(None);
    let mut last = LAST_ARXIV_REQ.lock().unwrap();
    if let Some(t) = *last {
        let elapsed = t.elapsed();
        if elapsed < std::time::Duration::from_millis(3000) {
            std::thread::sleep(std::time::Duration::from_millis(3000) - elapsed);
        }
    }
    *last = Some(std::time::Instant::now());
}

/// Strips a trailing version suffix (e.g. `1706.03762v7` -> `1706.03762`).
pub fn strip_arxiv_version(arxiv_id: &str) -> String {
    let trimmed = arxiv_id
        .trim()
        .trim_start_matches("arXiv:")
        .trim_start_matches("arxiv:");
    if let Some((base, ver)) = trimmed.rsplit_once('v') {
        if !ver.is_empty() && ver.chars().all(|c| c.is_ascii_digit()) {
            return base.to_string();
        }
    }
    trimmed.to_string()
}

fn parse_atom_entry(entry: &str, fallback_id: &str) -> ArxivMetadata {
    let parsed_id = ID_RE
        .captures(entry)
        .and_then(|c| c.get(1))
        .map(|m| {
            let raw = m.as_str().trim();
            if let Some(idx) = raw.find("/abs/") {
                raw[idx + "/abs/".len()..].to_string()
            } else {
                raw.to_string()
            }
        })
        .filter(|s| !s.is_empty())
        .unwrap_or_else(|| fallback_id.to_string());

    let raw_title = TITLE_RE
        .captures(entry)
        .and_then(|c| c.get(1))
        .map(|m| {
            let unescaped = crate::text_utils::unescape_html(m.as_str());
            let cleaned = unescaped
                .replace('\n', " ")
                .split_whitespace()
                .collect::<Vec<_>>()
                .join(" ");
            crate::text_utils::clean_title_html(&cleaned)
        })
        .unwrap_or_else(|| format!("arXiv:{parsed_id}"));

    let mut authors = Vec::new();
    for cap in AUTHOR_RE.captures_iter(entry) {
        if let Some(m) = cap.get(1) {
            let name = m.as_str().trim();
            if !name.is_empty() {
                authors.push(Author::parse(name));
            }
        }
    }

    let mut publication_date = None;
    let mut year = None;
    if let Some(cap) = PUBLISHED_RE.captures(entry) {
        year = cap[1].parse::<i32>().ok();
        publication_date = Some(format!("{}-{}-{}", &cap[1], &cap[2], &cap[3]));
    }

    let mut author_keywords = Vec::new();
    for cap in CATEGORY_RE.captures_iter(entry) {
        if let Some(m) = cap.get(1) {
            let cat = m.as_str().trim();
            if !cat.is_empty() && !author_keywords.contains(&cat.to_string()) {
                author_keywords.push(cat.to_string());
            }
        }
    }

    let abstract_text = SUMMARY_RE.captures(entry).and_then(|c| c.get(1)).map(|m| {
        let unescaped = crate::text_utils::unescape_html(m.as_str());
        unescaped
            .replace('\n', " ")
            .split_whitespace()
            .collect::<Vec<_>>()
            .join(" ")
    });

    let doi = DOI_RE
        .captures(entry)
        .and_then(|c| c.get(1))
        .map(|m| m.as_str().trim().to_string());
    let venue = JOURNAL_RE
        .captures(entry)
        .and_then(|c| c.get(1))
        .map(|m| crate::text_utils::unescape_html(m.as_str().trim()))
        .or_else(|| author_keywords.first().map(|k| format!("arXiv [{k}]")))
        .or_else(|| Some("arXiv".to_string()));

    ArxivMetadata {
        title: raw_title,
        authors,
        publication_date,
        year,
        venue,
        author_keywords,
        publisher: Some("arXiv".to_string()),
        doi,
        arxiv_id: parsed_id,
        abstract_text,
        tex_source: None,
        references: Vec::new(),
    }
}

fn parse_atom_feed(xml: &str, fallback_id: &str) -> Vec<ArxivMetadata> {
    xml.split("<entry>")
        .skip(1)
        .filter(|entry| !entry.contains("arxiv.org/api/errors#"))
        .map(|entry| parse_atom_entry(entry, fallback_id))
        .filter(|meta| {
            let low = meta.title.trim().to_ascii_lowercase();
            !low.starts_with("arxiv query:") && low != "error"
        })
        .collect()
}

impl ArxivClient {
    pub fn new() -> Self {
        let client = crate::create_blocking_http_client(
            60,
            Some("Mouse/0.1 (https://github.com/cako/mouse; mailto:mouse-app@users.noreply.github.com)"),
        );
        Self { client }
    }

    /// Downloads the paper PDF from `https://arxiv.org/pdf/{id}.pdf` to `dest_path`.
    /// Respects arXiv's 3-second rate limit and validates the `%PDF` header.
    pub fn download_pdf(
        &self,
        arxiv_id: &str,
        dest_path: &std::path::Path,
    ) -> Result<u64, ArxivError> {
        let clean_id = arxiv_id
            .trim()
            .trim_start_matches("arXiv:")
            .trim_start_matches("arxiv:")
            .trim_end_matches(".pdf")
            .to_string();
        if clean_id.is_empty() {
            return Err(ArxivError::Parse("Empty arXiv ID".into()));
        }

        wait_for_arxiv_rate_limit();
        let url = format!("https://arxiv.org/pdf/{clean_id}.pdf");
        let resp = self.client.get(&url).send()?;
        if !resp.status().is_success() {
            return Err(ArxivError::Status(
                resp.status().as_u16(),
                format!("Failed to download arXiv PDF from {url}"),
            ));
        }

        let bytes = resp.bytes()?;
        if bytes.len() < 5 || !bytes.starts_with(b"%PDF") {
            return Err(ArxivError::Parse(format!(
                "Response from {url} is not a valid PDF ({} bytes)",
                bytes.len()
            )));
        }

        if let Some(parent) = dest_path.parent() {
            std::fs::create_dir_all(parent)
                .map_err(|e| ArxivError::Network(format!("Could not create directory: {e}")))?;
        }
        std::fs::write(dest_path, &bytes)
            .map_err(|e| ArxivError::Network(format!("Could not write PDF: {e}")))?;
        Ok(bytes.len() as u64)
    }

    /// Fetches metadata only for a single arXiv ID (does NOT download the `.tex` tarball).
    pub fn fetch_metadata(&self, arxiv_id: &str) -> Result<ArxivMetadata, ArxivError> {
        let clean_id = arxiv_id.trim().to_string();
        let base_id = strip_arxiv_version(&clean_id);
        let client = self.client.clone();

        crate::run_blocking_safe(move || {
            wait_for_arxiv_rate_limit();
            let api_url = format!("https://export.arxiv.org/api/query?id_list={base_id}");
            let resp = client.get(&api_url).send()?;
            if !resp.status().is_success() {
                return Err(ArxivError::Status(
                    resp.status().as_u16(),
                    resp.text().unwrap_or_default(),
                ));
            }
            let xml = resp.text().map_err(|e| ArxivError::Parse(e.to_string()))?;
            let mut entries = parse_atom_feed(&xml, &clean_id);
            let mut meta = entries
                .pop()
                .ok_or_else(|| ArxivError::Parse(format!("No arXiv entry for {clean_id}")))?;
            meta.arxiv_id = clean_id;
            Ok(meta)
        })
    }

    /// Fetches metadata for many arXiv IDs in batched Atom API calls (50 IDs per request,
    /// one 3-second rate-limit delay per batch instead of per paper).
    /// Returns a map keyed by lowercase base arXiv ID (without version suffix).
    pub fn fetch_metadata_batch(
        &self,
        arxiv_ids: &[String],
    ) -> Result<std::collections::HashMap<String, ArxivMetadata>, ArxivError> {
        const BATCH_SIZE: usize = 50;
        let mut unique: Vec<String> = arxiv_ids
            .iter()
            .map(|id| strip_arxiv_version(id))
            .filter(|id| !id.is_empty())
            .collect();
        unique.sort();
        unique.dedup();

        let mut map = std::collections::HashMap::new();
        if unique.is_empty() {
            return Ok(map);
        }

        for chunk in unique.chunks(BATCH_SIZE) {
            let id_list = chunk.join(",");
            let max_results = chunk.len();
            let client = self.client.clone();
            let xml = crate::run_blocking_safe(move || {
                wait_for_arxiv_rate_limit();
                let api_url = format!(
                    "https://export.arxiv.org/api/query?id_list={id_list}&max_results={max_results}"
                );
                let resp = client.get(&api_url).send()?;
                if !resp.status().is_success() {
                    return Err(ArxivError::Status(
                        resp.status().as_u16(),
                        resp.text().unwrap_or_default(),
                    ));
                }
                resp.text().map_err(|e| ArxivError::Parse(e.to_string()))
            })?;

            for meta in parse_atom_feed(&xml, "") {
                let key = strip_arxiv_version(&meta.arxiv_id).to_ascii_lowercase();
                if !key.is_empty() {
                    map.insert(key, meta);
                }
            }
        }
        Ok(map)
    }

    /// Fetches arXiv metadata and attempts to download the LaTeX source (.tex)
    pub fn fetch(&self, arxiv_id: &str) -> Result<ArxivMetadata, ArxivError> {
        let clean_id = arxiv_id.trim().to_string();
        let (tex_source, references) = self.download_latex_source(&clean_id);
        let mut meta = self.fetch_metadata(&clean_id)?;
        meta.tex_source = tex_source;
        meta.references = references;
        Ok(meta)
    }

    /// Downloads and decompresses the arXiv LaTeX source archive, extracting the main .tex content and .bbl references
    pub fn download_latex_source(&self, arxiv_id: &str) -> (Option<String>, Vec<ReferenceNode>) {
        let cache_dir = crate::expand_tilde(std::path::Path::new("~/.mouse/cache/arxiv_sources"));
        let _ = std::fs::create_dir_all(&cache_dir);
        let safe_name = arxiv_id.replace('/', "_");
        let base_id = if let Some((base, _)) = safe_name.split_once('v') {
            base
        } else {
            &safe_name
        };
        let cache_file = if cache_dir.join(format!("{safe_name}.tar.gz")).exists() {
            Some(cache_dir.join(format!("{safe_name}.tar.gz")))
        } else if let Ok(entries) = std::fs::read_dir(&cache_dir) {
            entries.flatten().map(|e| e.path()).find(|p| {
                if let Some(name) = p.file_name().and_then(|n| n.to_str()) {
                    name == format!("{base_id}.tar.gz")
                        || (name.starts_with(&format!("{base_id}v")) && name.ends_with(".tar.gz"))
                } else {
                    false
                }
            })
        } else {
            None
        };

        let bytes_opt: Option<Vec<u8>> = if let Some(ref cf) = cache_file {
            std::fs::read(cf).ok()
        } else {
            let target_cache = cache_dir.join(format!("{safe_name}.tar.gz"));
            let src_url = format!("https://arxiv.org/src/{arxiv_id}");
            let client = self.client.clone();
            let downloaded: Option<Vec<u8>> = crate::run_blocking_safe(move || {
                wait_for_arxiv_rate_limit();
                let resp = client.get(&src_url).send().ok()?;
                if !resp.status().is_success() {
                    return None;
                }
                resp.bytes().ok().map(|b| b.to_vec())
            });
            if let Some(ref b) = downloaded {
                let _ = std::fs::write(&target_cache, b);
            }
            downloaded
        };

        let bytes = match bytes_opt {
            Some(b) => b,
            None => return (None, Vec::new()),
        };

        // Decompress Gzip
        let gz = GzDecoder::new(&bytes[..]);
        let mut archive = Archive::new(gz);

        let mut tex_files: Vec<(String, String)> = Vec::new();
        let mut bbl_files: Vec<String> = Vec::new();
        let mut bib_files: Vec<String> = Vec::new();

        if let Ok(entries) = archive.entries() {
            for entry in entries.flatten() {
                if let Ok(path) = entry.path() {
                    let path_str = path.to_string_lossy().to_string();
                    let lower = path_str.to_lowercase();
                    if lower.ends_with(".tex") {
                        let mut buf = Vec::new();
                        let mut reader = entry;
                        if reader.read_to_end(&mut buf).is_ok() {
                            tex_files.push((path_str, decode_tex_bytes(&buf)));
                        }
                    } else if lower.ends_with(".bbl") {
                        let mut buf = Vec::new();
                        let mut reader = entry;
                        if reader.read_to_end(&mut buf).is_ok() {
                            bbl_files.push(decode_tex_bytes(&buf));
                        }
                    } else if lower.ends_with(".bib") {
                        let mut buf = Vec::new();
                        let mut reader = entry;
                        if reader.read_to_end(&mut buf).is_ok() {
                            bib_files.push(decode_tex_bytes(&buf));
                        }
                    }
                }
            }
        }

        // If no files were unarchived as tar (sometimes arXiv returns a raw gzipped .tex file instead of tar)
        if tex_files.is_empty() {
            let mut buf = Vec::new();
            let mut single_gz = GzDecoder::new(&bytes[..]);
            if single_gz.read_to_end(&mut buf).is_ok() {
                let decompressed = decode_tex_bytes(&buf);
                if decompressed.contains("\\documentclass") {
                    let refs = parse_tex_bibitem_references(&decompressed);
                    return (Some(decompressed), refs);
                }
            }
        }

        // Pick the primary .tex file
        let main_tex = tex_files
            .iter()
            .find(|(name, content)| {
                name.contains("main.tex")
                    || (content.contains("\\documentclass")
                        && content.contains("\\begin{document}"))
            })
            .or_else(|| tex_files.iter().max_by_key(|(_, content)| content.len()))
            .map(|(_, content)| content.clone());

        let mut references: Vec<ReferenceNode> = if !bbl_files.is_empty() {
            bbl_files
                .iter()
                .flat_map(|b| parse_tex_bibitem_references(b))
                .collect()
        } else {
            Vec::new()
        };

        if references.is_empty() {
            if let Some(ref tex) = main_tex {
                references = parse_tex_bibitem_references(tex);
            }
            if references.is_empty() {
                references = tex_files
                    .iter()
                    .flat_map(|(_, tex)| parse_tex_bibitem_references(tex))
                    .collect();
            }
        }

        if references.is_empty() && !bib_files.is_empty() {
            references = bib_files
                .iter()
                .flat_map(|b| parse_bibtex_references(b))
                .collect();
        }

        let references = dedup_reference_nodes(references);
        (main_tex, references)
    }
}

/// Deduplicates extracted `ReferenceNode` entries in-place while preserving order,
/// using lowercase `id` (e.g. `bibitem:key` or `bibtex:key`) so nested archive copies
/// like `arxiv.bbl` and `subdir/arxiv.bbl` do not produce duplicate edges.
fn dedup_reference_nodes(refs: Vec<ReferenceNode>) -> Vec<ReferenceNode> {
    let mut seen = std::collections::HashSet::with_capacity(refs.len());
    let mut out = Vec::with_capacity(refs.len());
    for r in refs {
        if seen.insert(r.id.to_ascii_lowercase()) {
            out.push(r);
        }
    }
    out
}

/// Decodes raw TeX/BBL/BibTeX bytes, preferring UTF-8 and falling back to ISO-8859-1.
fn decode_tex_bytes(bytes: &[u8]) -> String {
    match std::str::from_utf8(bytes) {
        Ok(s) => s.to_string(),
        Err(_) => bytes.iter().map(|&b| b as char).collect(),
    }
}

/// Parses `\bibitem` entries from LaTeX/BBL into ReferenceNodes without regex lookaround
fn parse_tex_bibitem_references(tex: &str) -> Vec<ReferenceNode> {
    let mut refs = Vec::new();

    for part in tex.split("\\bibitem").skip(1) {
        let clean_part = if let Some((before, _)) = part.split_once("\\end{thebibliography}") {
            before
        } else {
            part
        };

        let mut key = "ref";
        let mut rest = clean_part.trim_start();

        // Skip optional [label] only when present right after \bibitem (respecting nested braces)
        if rest.starts_with('[') {
            let mut brace_depth = 0usize;
            let mut end_idx = None;
            for (idx, ch) in rest.char_indices().skip(1) {
                match ch {
                    '{' => brace_depth += 1,
                    '}' => brace_depth = brace_depth.saturating_sub(1),
                    ']' if brace_depth == 0 => {
                        end_idx = Some(idx);
                        break;
                    }
                    _ => {}
                }
            }
            if let Some(idx) = end_idx {
                rest = rest[idx + 1..].trim_start();
            }
        }

        if rest.starts_with('{') {
            if let Some(close) = rest.find('}') {
                key = &rest[1..close];
                rest = &rest[close + 1..];
            }
        } else if let Some(open) = rest.find('{') {
            if open < 32 {
                if let Some(close) = rest[open..].find('}') {
                    key = &rest[open + 1..open + close];
                    rest = &rest[open + close + 1..];
                }
            }
        }

        let raw = rest
            .trim()
            .replace('\n', " ")
            .split_whitespace()
            .collect::<Vec<_>>()
            .join(" ");
        if raw.is_empty() {
            continue;
        }

        let parsed = crate::citation_parser::parse_citation_string(&raw);
        let clean_raw = crate::citation_parser::clean_latex_citation_text(&raw);

        let final_title = parsed.title.unwrap_or_else(|| clean_raw.clone());
        let simhash = crate::simhash::compute_paper_simhash(
            &final_title,
            parsed.authors.first().map(|a| a.last_name.as_str()),
            parsed.year,
        );

        refs.push(ReferenceNode {
            id: format!("bibitem:{}", key.trim()),
            raw_citation: Some(clean_raw),
            title: Some(final_title),
            authors: parsed.authors,
            year: parsed.year,
            venue: parsed.venue,
            venue_short: None,
            doi: parsed.doi,
            arxiv_id: parsed.arxiv_id,
            resolved_document_id: None,
            simhash: Some(simhash),
            abstract_text: None,
            global_citations: None,
        });
    }
    refs
}

static BIB_YEAR_RE: LazyLock<Regex> =
    LazyLock::new(|| Regex::new(r"\b(19\d{2}|20\d{2})\b").unwrap());
static BIB_AND_SPLIT_RE: LazyLock<Regex> = LazyLock::new(|| Regex::new(r"(?i)\s+and\s+").unwrap());

/// Parses BibTeX (`.bib`) entries into `ReferenceNode` structs.
pub fn parse_bibtex_references(bib: &str) -> Vec<ReferenceNode> {
    let mut refs = Vec::new();
    let mut pos = 0usize;
    let len = bib.len();

    while pos < len {
        let Some(at_rel) = bib[pos..].find('@') else {
            break;
        };
        let at_idx = pos + at_rel;
        let after_at = &bib[at_idx + 1..];

        // Read entry type (e.g. article, inproceedings, misc)
        let type_end_rel = after_at
            .find(|c: char| !c.is_ascii_alphanumeric() && c != '_' && c != '-')
            .unwrap_or(after_at.len());
        let entry_type = after_at[..type_end_rel].to_ascii_lowercase();
        let after_type = &after_at[type_end_rel..];
        let trimmed_after_type = after_type.trim_start();
        let ws_len = after_type.len() - trimmed_after_type.len();
        let open_idx = at_idx + 1 + type_end_rel + ws_len;

        let Some(open_ch) = bib[open_idx..].chars().next() else {
            break;
        };
        if open_ch != '{' && open_ch != '(' {
            pos = at_idx + 1;
            continue;
        }
        let close_ch = if open_ch == '{' { '}' } else { ')' };

        // Find matching closing delimiter tracking balanced braces and quotes
        let body_start = open_idx + open_ch.len_utf8();
        let mut depth = 1usize;
        let mut in_quotes = false;
        let mut prev_backslash = false;
        let mut body_end = None;

        for (rel, ch) in bib[body_start..].char_indices() {
            if prev_backslash {
                prev_backslash = false;
                continue;
            }
            if ch == '\\' {
                prev_backslash = true;
                continue;
            }
            if ch == '"' && depth == 1 {
                in_quotes = !in_quotes;
                continue;
            }
            if !in_quotes {
                if ch == open_ch {
                    depth += 1;
                } else if ch == close_ch {
                    depth -= 1;
                    if depth == 0 {
                        body_end = Some(body_start + rel);
                        break;
                    }
                }
            }
        }

        let Some(end_idx) = body_end else {
            break;
        };
        let entry_body = &bib[body_start..end_idx];
        pos = end_idx + close_ch.len_utf8();

        if matches!(entry_type.as_str(), "string" | "preamble" | "comment" | "") {
            continue;
        }

        let Some((raw_key, fields_str)) = entry_body.split_once(',') else {
            continue;
        };
        let key = raw_key.trim();
        if key.is_empty() {
            continue;
        }

        let fields = parse_bibtex_fields(fields_str);
        let title = fields
            .get("title")
            .map(|t| crate::citation_parser::clean_latex_citation_text(t))
            .filter(|t| !t.is_empty());

        let authors: Vec<Author> = fields
            .get("author")
            .or_else(|| fields.get("editor"))
            .map(|raw_auth| {
                let normalized = raw_auth.replace('\n', " ");
                BIB_AND_SPLIT_RE
                    .split(&normalized)
                    .map(|chunk| crate::citation_parser::clean_latex_citation_text(chunk.trim()))
                    .filter(|s| !s.is_empty())
                    .map(|s| Author::parse(&s))
                    .filter(|a| !a.last_name.is_empty())
                    .collect()
            })
            .unwrap_or_default();

        if title.is_none() && authors.is_empty() {
            continue;
        }

        let year = fields
            .get("year")
            .and_then(|y| BIB_YEAR_RE.captures(y))
            .and_then(|c| c[1].parse::<i32>().ok());

        let venue = ["journal", "booktitle", "publisher", "school", "institution"]
            .iter()
            .find_map(|k| fields.get(*k))
            .map(|v| crate::citation_parser::clean_latex_citation_text(v))
            .filter(|v| !v.is_empty() && !v.eq_ignore_ascii_case("na"));

        let doi = fields.get("doi").and_then(|d| {
            crate::citation_parser::extract_doi(d).or_else(|| {
                let t = d.trim();
                if t.is_empty() {
                    None
                } else {
                    Some(t.to_string())
                }
            })
        });

        let arxiv_id = fields
            .get("eprint")
            .map(|e| e.trim().trim_start_matches("arXiv:").to_string())
            .filter(|e| !e.is_empty())
            .or_else(|| {
                ["url", "journal", "note", "howpublished"]
                    .iter()
                    .find_map(|k| {
                        fields
                            .get(*k)
                            .and_then(|v| crate::citation_parser::extract_arxiv_id(v))
                    })
            });

        let mut raw_parts = Vec::new();
        if !authors.is_empty() {
            let auth_str = authors
                .iter()
                .map(|a| a.full_name())
                .collect::<Vec<_>>()
                .join(", ");
            raw_parts.push(auth_str);
        }
        if let Some(ref t) = title {
            raw_parts.push(t.clone());
        }
        if let Some(ref v) = venue {
            raw_parts.push(v.clone());
        }
        if let Some(y) = year {
            raw_parts.push(y.to_string());
        }
        let raw_citation = raw_parts.join(". ");

        let final_title = title.clone().unwrap_or_else(|| raw_citation.clone());
        let simhash = crate::simhash::compute_paper_simhash(
            &final_title,
            authors.first().map(|a| a.last_name.as_str()),
            year,
        );

        refs.push(ReferenceNode {
            id: format!("bibtex:{key}"),
            raw_citation: Some(raw_citation),
            title: Some(final_title),
            authors,
            year,
            venue,
            venue_short: None,
            doi,
            arxiv_id,
            resolved_document_id: None,
            simhash: Some(simhash),
            abstract_text: None,
            global_citations: None,
        });
    }

    refs
}

fn parse_bibtex_fields(fields_str: &str) -> std::collections::HashMap<String, String> {
    let mut map = std::collections::HashMap::new();
    let mut pos = 0usize;
    let len = fields_str.len();

    while pos < len {
        // Skip whitespace and commas
        let rest = &fields_str[pos..];
        let trimmed = rest.trim_start_matches(|c: char| c.is_whitespace() || c == ',');
        pos += rest.len() - trimmed.len();
        if pos >= len {
            break;
        }

        // Read field name up to '='
        let Some(eq_rel) = fields_str[pos..].find('=') else {
            break;
        };
        let field_name = fields_str[pos..pos + eq_rel].trim().to_ascii_lowercase();
        pos += eq_rel + 1;

        let mut val_parts = Vec::new();
        loop {
            let after_ws = fields_str[pos..].trim_start();
            pos += fields_str[pos..].len() - after_ws.len();
            if pos >= len {
                break;
            }

            let Some(first_ch) = fields_str[pos..].chars().next() else {
                break;
            };
            if first_ch == '{' {
                let start = pos + 1;
                let mut depth = 1usize;
                let mut end_rel = fields_str[start..].len();
                let mut prev_bs = false;
                for (r, ch) in fields_str[start..].char_indices() {
                    if prev_bs {
                        prev_bs = false;
                        continue;
                    }
                    if ch == '\\' {
                        prev_bs = true;
                        continue;
                    }
                    if ch == '{' {
                        depth += 1;
                    } else if ch == '}' {
                        depth -= 1;
                        if depth == 0 {
                            end_rel = r;
                            break;
                        }
                    }
                }
                val_parts.push(fields_str[start..start + end_rel].trim().to_string());
                pos = (start + end_rel + 1).min(len);
            } else if first_ch == '"' {
                let start = pos + 1;
                let mut depth = 0usize;
                let mut end_rel = fields_str[start..].len();
                let mut prev_bs = false;
                for (r, ch) in fields_str[start..].char_indices() {
                    if prev_bs {
                        prev_bs = false;
                        continue;
                    }
                    if ch == '\\' {
                        prev_bs = true;
                        continue;
                    }
                    if ch == '{' {
                        depth += 1;
                    } else if ch == '}' {
                        depth = depth.saturating_sub(1);
                    } else if ch == '"' && depth == 0 {
                        end_rel = r;
                        break;
                    }
                }
                val_parts.push(fields_str[start..start + end_rel].trim().to_string());
                pos = (start + end_rel + 1).min(len);
            } else {
                let end_rel = fields_str[pos..]
                    .find(|c: char| c == ',' || c == '#' || c.is_whitespace())
                    .unwrap_or(fields_str[pos..].len());
                let token = fields_str[pos..pos + end_rel].trim();
                if !token.is_empty() {
                    val_parts.push(token.to_string());
                }
                pos += end_rel;
            }

            let next_ws = fields_str[pos..].trim_start();
            pos += fields_str[pos..].len() - next_ws.len();
            if fields_str[pos..].starts_with('#') {
                pos += 1;
                continue;
            }
            break;
        }

        if !field_name.is_empty() && !val_parts.is_empty() {
            map.insert(field_name, val_parts.join(" "));
        }
    }

    map
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_parse_atom_feed_batch_and_strip_version() {
        assert_eq!(strip_arxiv_version("1706.03762v7"), "1706.03762");
        assert_eq!(strip_arxiv_version("arXiv:2404.03592v3"), "2404.03592");
        assert_eq!(strip_arxiv_version("hep-th/9901001v2"), "hep-th/9901001");

        let xml = r#"
<feed>
  <entry>
    <id>http://arxiv.org/abs/1706.03762v7</id>
    <published>2017-06-12T17:57:34Z</published>
    <title>Attention Is All You Need</title>
    <summary>The dominant sequence transduction models.</summary>
    <author><name>Ashish Vaswani</name></author>
    <category term="cs.CL"/>
  </entry>
  <entry>
    <id>http://arxiv.org/abs/2404.03592v3</id>
    <published>2024-04-04T10:00:00Z</published>
    <title>ReFT: Representation Finetuning</title>
    <summary>Representation finetuning for language models.</summary>
    <author><name>Zhengxuan Wu</name></author>
    <category term="cs.LG"/>
  </entry>
  <entry>
    <id>https://arxiv.org/api/errors#incorrect_id_format_for_bad</id>
    <title>Error</title>
  </entry>
</feed>"#;
        let entries = parse_atom_feed(xml, "");
        assert_eq!(entries.len(), 2);
        assert_eq!(entries[0].arxiv_id, "1706.03762v7");
        assert_eq!(entries[0].title, "Attention Is All You Need");
        assert_eq!(entries[0].year, Some(2017));
        assert_eq!(entries[1].arxiv_id, "2404.03592v3");
        assert_eq!(entries[1].title, "ReFT: Representation Finetuning");
        assert_eq!(entries[1].year, Some(2024));
    }

    #[test]
    fn test_decode_tex_bytes_utf8_and_latin1() {
        let utf8 = "José Mallat".as_bytes();
        assert_eq!(decode_tex_bytes(utf8), "José Mallat");

        // ISO-8859-1 byte 0xf3 ('ó') invalid in UTF-8
        let latin1 = b"Calder\\'{o}n and M\xf3nica";
        assert_eq!(decode_tex_bytes(latin1), "Calder\\'{o}n and Mónica");
    }

    #[test]
    fn test_parse_tex_bibitem_without_label_and_with_brackets_in_body() {
        let tex = r#"
\begin{thebibliography}{10}
\bibitem{mallat2012}
S.~Mallat.
\newblock Group invariant scattering.
\newblock {\em Comm. Pure Appl. Math.}, 2012. [Online]. Available: https://arxiv.org/abs/1101.2286

\bibitem[{\natexlab{a}}]{novak2020}
Roman Novak, Lechao Xiao.
\newblock Neural Tangents: Fast and Easy Infinite Neural Networks in Python.
\newblock In {\em ICLR}, 2020.
\end{thebibliography}
"#;
        let refs = parse_tex_bibitem_references(tex);
        assert_eq!(refs.len(), 2);
        assert_eq!(refs[0].id, "bibitem:mallat2012");
        assert_eq!(refs[0].title.as_deref(), Some("Group invariant scattering"));
        assert_eq!(refs[0].arxiv_id.as_deref(), Some("1101.2286"));
        assert_eq!(refs[1].id, "bibitem:novak2020");
        assert_eq!(
            refs[1].title.as_deref(),
            Some("Neural Tangents: Fast and Easy Infinite Neural Networks in Python")
        );
    }

    #[test]
    fn test_parse_bibtex_references_nested_braces_and_fields() {
        let bib = r#"
@string{iclr = "ICLR"}
@article{shapiro1965analysis,
  title={An {A}nalysis of {V}ariance Test for {N}ormality (Complete Samples)},
  author={Shapiro, Samuel Sanford and Wilk, Martin B},
  journal={Biometrika},
  volume={52},
  year={1965},
  doi={10.1093/biomet/52.3-4.591}
}
@inproceedings{novak2020neural,
  title = "Neural Tangents: Fast and Easy Infinite Neural Networks in Python",
  author = "Roman Novak and Lechao Xiao",
  booktitle = {International Conference on Learning Representations},
  year = 2020,
  eprint = {1912.02803}
}
"#;
        let refs = parse_bibtex_references(bib);
        assert_eq!(refs.len(), 2);
        assert_eq!(refs[0].id, "bibtex:shapiro1965analysis");
        assert_eq!(
            refs[0].title.as_deref(),
            Some("An Analysis of Variance Test for Normality (Complete Samples)")
        );
        assert_eq!(refs[0].authors.len(), 2);
        assert_eq!(refs[0].authors[0].last_name, "Shapiro");
        assert_eq!(refs[0].venue.as_deref(), Some("Biometrika"));
        assert_eq!(refs[0].year, Some(1965));
        assert_eq!(refs[0].doi.as_deref(), Some("10.1093/biomet/52.3-4.591"));

        assert_eq!(refs[1].id, "bibtex:novak2020neural");
        assert_eq!(refs[1].arxiv_id.as_deref(), Some("1912.02803"));
        assert_eq!(refs[1].year, Some(2020));
    }

    #[test]
    fn test_dedup_reference_nodes_preserves_order_and_removes_duplicates() {
        let bbl = r#"
\bibitem{alpha2020} A. Author. Alpha paper. 2020.
\bibitem{beta2021} B. Author. Beta paper. 2021.
"#;
        let mut combined = parse_tex_bibitem_references(bbl);
        combined.extend(parse_tex_bibitem_references(bbl));
        assert_eq!(combined.len(), 4);

        let deduped = dedup_reference_nodes(combined);
        assert_eq!(deduped.len(), 2);
        assert_eq!(deduped[0].id, "bibitem:alpha2020");
        assert_eq!(deduped[1].id, "bibitem:beta2021");
    }
}
