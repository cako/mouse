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

impl ArxivClient {
    pub fn new() -> Self {
        let client = crate::create_blocking_http_client(
            15,
            Some("Mouse/0.1 (https://github.com/cdacosta/mouse; mailto:mouse-app@users.noreply.github.com)"),
        );
        Self { client }
    }

    /// Fetches arXiv metadata and attempts to download the LaTeX source (.tex)
    pub fn fetch(&self, arxiv_id: &str) -> Result<ArxivMetadata, ArxivError> {
        let clean_id = arxiv_id.trim().to_string();
        // Query base id without version suffix for API query (e.g. 1706.03762v7 -> 1706.03762)
        let base_id = if let Some((base, ver)) = clean_id.split_once('v') {
            if ver.chars().all(|c| c.is_ascii_digit()) {
                base.to_string()
            } else {
                clean_id.clone()
            }
        } else {
            clean_id.clone()
        };

        let (tex_source, references) = self.download_latex_source(&clean_id);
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

            // Extract <entry> section
            let entry = xml.split("<entry>").nth(1).unwrap_or(&xml);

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
                .unwrap_or_else(|| format!("arXiv:{clean_id}"));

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
                let y = cap[1].parse::<i32>().ok();
                year = y;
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

            Ok(ArxivMetadata {
                title: raw_title,
                authors,
                publication_date,
                year,
                venue,
                author_keywords,
                publisher: Some("arXiv".to_string()),
                doi,
                arxiv_id: clean_id,
                abstract_text,
                tex_source,
                references,
            })
        })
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
        let mut bbl_content: Option<String> = None;

        if let Ok(entries) = archive.entries() {
            for entry in entries.flatten() {
                if let Ok(path) = entry.path() {
                    let path_str = path.to_string_lossy().to_string();
                    if path_str.ends_with(".tex") {
                        let mut content = String::new();
                        let mut reader = entry;
                        if reader.read_to_string(&mut content).is_ok() {
                            tex_files.push((path_str, content));
                        }
                    } else if path_str.ends_with(".bbl") {
                        let mut content = String::new();
                        let mut reader = entry;
                        if reader.read_to_string(&mut content).is_ok() {
                            bbl_content = Some(content);
                        }
                    }
                }
            }
        }

        // If no files were unarchived as tar (sometimes arXiv returns a raw gzipped .tex file instead of tar)
        if tex_files.is_empty() {
            let mut decompressed = String::new();
            let mut single_gz = GzDecoder::new(&bytes[..]);
            if single_gz.read_to_string(&mut decompressed).is_ok()
                && decompressed.contains("\\documentclass")
            {
                let refs = parse_tex_bibitem_references(&decompressed);
                return (Some(decompressed), refs);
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

        let references = if let Some(bbl) = bbl_content {
            parse_tex_bibitem_references(&bbl)
        } else if let Some(ref tex) = main_tex {
            parse_tex_bibitem_references(tex)
        } else {
            Vec::new()
        };

        (main_tex, references)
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
        let mut rest = clean_part;

        // Skip optional [label]
        if let Some((_, after_bracket)) = rest.split_once(']') {
            rest = after_bracket;
        }

        if let Some(open) = rest.find('{') {
            if let Some(close) = rest[open..].find('}') {
                key = &rest[open + 1..open + close];
                rest = &rest[open + close + 1..];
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
