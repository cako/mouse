use crate::model::Document;
use crate::scanner::expand_tilde;
use serde::{Deserialize, Serialize};
use std::io;
use std::path::{Path, PathBuf};

/// Preferred LLM provider when credentials exist for both in the same source tier.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize, Default)]
#[serde(rename_all = "lowercase")]
pub enum LlmProviderPriority {
    #[default]
    Gemini,
    OpenRouter,
}

fn default_llm_model_gemini() -> String {
    crate::llm_extractor::GEMINI_DEFAULT_MODEL.to_string()
}

fn default_llm_model_openrouter() -> String {
    crate::llm_extractor::OPENROUTER_DEFAULT_MODEL.to_string()
}

fn default_embedding_model_gemini() -> String {
    crate::embeddings::EMBEDDING_MODEL_ID.to_string()
}

fn default_embedding_model_openrouter() -> String {
    crate::embeddings::OPENROUTER_EMBEDDING_MODEL.to_string()
}

/// Shared configuration stored at `~/.mouse/config.json` and read by both `mouse-cli` and `gui-qt`.
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
#[serde(default)]
pub struct MouseConfig {
    /// Root managed library directory (default: `~/Mouseion`).
    pub library_dir: String,
    /// Watched inbox directory whose incoming files are moved into `library_dir` (default: `~/Mouseion/Inbox`).
    pub inbox_dir: String,
    /// Naming template applied when filing papers (supports `{author}`, `{year}`, `{title}`).
    pub filename_template: String,
    /// Automatically run online enrichment after adding papers.
    pub auto_enrich: bool,
    /// Automatically generate embeddings and update the topic map (uses paid API).
    pub auto_embed: bool,
    /// Automatically watch `inbox_dir` while the desktop app is open.
    pub watch_inbox: bool,
    /// Provider priority when both Gemini and OpenRouter keys are available in the same tier.
    #[serde(default)]
    pub llm_provider_priority: LlmProviderPriority,
    /// Unified text/vision/search model for direct Google Gemini API.
    #[serde(default = "default_llm_model_gemini")]
    pub llm_model_gemini: String,
    /// Unified text/vision/search model for OpenRouter API.
    #[serde(default = "default_llm_model_openrouter")]
    pub llm_model_openrouter: String,
    /// Embedding model for direct Google Gemini API (kept separate from text model).
    #[serde(default = "default_embedding_model_gemini")]
    pub embedding_model_gemini: String,
    /// Embedding model for OpenRouter API (kept separate from text model).
    #[serde(default = "default_embedding_model_openrouter")]
    pub embedding_model_openrouter: String,
}

impl Default for MouseConfig {
    fn default() -> Self {
        Self {
            library_dir: "~/Mouseion".to_string(),
            inbox_dir: "~/Mouseion/Inbox".to_string(),
            filename_template: "{author} - {year} - {title}".to_string(),
            auto_enrich: true,
            auto_embed: false,
            watch_inbox: true,
            llm_provider_priority: LlmProviderPriority::default(),
            llm_model_gemini: default_llm_model_gemini(),
            llm_model_openrouter: default_llm_model_openrouter(),
            embedding_model_gemini: default_embedding_model_gemini(),
            embedding_model_openrouter: default_embedding_model_openrouter(),
        }
    }
}

impl MouseConfig {
    pub fn resolved_library_dir(&self) -> PathBuf {
        expand_tilde(Path::new(&self.library_dir))
    }

    pub fn resolved_inbox_dir(&self) -> PathBuf {
        expand_tilde(Path::new(&self.inbox_dir))
    }

    /// Creates `library_dir` and `inbox_dir` if they do not exist yet.
    pub fn ensure_dirs(&self) -> io::Result<()> {
        std::fs::create_dir_all(self.resolved_library_dir())?;
        std::fs::create_dir_all(self.resolved_inbox_dir())?;
        Ok(())
    }
}

/// How an imported file is transferred into `library_dir`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum ImportMode {
    Copy,
    Move,
}

/// Returns the default shared config path (`~/.mouse/config.json`).
pub fn default_config_path() -> PathBuf {
    if let Some(home) = std::env::var_os("HOME") {
        PathBuf::from(home).join(".mouse").join("config.json")
    } else {
        PathBuf::from(".mouse").join("config.json")
    }
}

/// Loads `~/.mouse/config.json`, returning defaults if the file does not exist yet.
pub fn load_config() -> MouseConfig {
    load_config_from(&default_config_path())
}

/// Loads config from an explicit path, returning defaults if missing or unreadable.
pub fn load_config_from(path: &Path) -> MouseConfig {
    let Ok(raw) = std::fs::read_to_string(path) else {
        return MouseConfig::default();
    };
    serde_json::from_str(&raw).unwrap_or_default()
}

/// Saves config to `~/.mouse/config.json` (creating `~/.mouse/` if needed).
pub fn save_config(cfg: &MouseConfig) -> io::Result<()> {
    save_config_to(&default_config_path(), cfg)
}

/// Saves config to an explicit path.
pub fn save_config_to(path: &Path, cfg: &MouseConfig) -> io::Result<()> {
    if let Some(parent) = path.parent() {
        std::fs::create_dir_all(parent)?;
    }
    let json = serde_json::to_string_pretty(cfg)
        .map_err(|e| io::Error::new(io::ErrorKind::InvalidData, e))?;
    std::fs::write(path, format!("{json}\n"))
}

/// Sanitizes a string segment so it is safe on Linux, macOS, and Windows filesystems.
pub fn sanitize_filename_segment(input: &str) -> String {
    let mut out = String::with_capacity(input.len());
    for ch in input.chars() {
        if ch.is_control()
            || matches!(
                ch,
                '/' | '\\' | ':' | '*' | '?' | '"' | '<' | '>' | '|' | '\n' | '\r' | '\t'
            )
        {
            out.push(' ');
        } else {
            out.push(ch);
        }
    }
    // Collapse repeated whitespace and trim outer spaces (preserve abbreviations like "et al.").
    let collapsed = out.split_whitespace().collect::<Vec<_>>().join(" ");
    collapsed.trim().to_string()
}

/// Truncates a string to at most `max_chars` characters, preferring a word boundary.
fn truncate_clean(input: &str, max_chars: usize) -> String {
    if input.chars().count() <= max_chars {
        return input.to_string();
    }
    let cut: String = input.chars().take(max_chars).collect();
    if let Some(idx) = cut.rfind(' ') {
        if idx > max_chars / 2 {
            return cut[..idx]
                .trim_end_matches([' ', '.', '-', ','])
                .to_string();
        }
    }
    cut.trim_end_matches([' ', '.', '-', ',']).to_string()
}

/// Returns a short display author string suitable for filenames (e.g. `"Vaswani et al."` or `"Knuth"`).
fn filename_author(doc: &Document) -> String {
    if doc.authors.is_empty() {
        return String::new();
    }
    let first = doc
        .authors
        .first()
        .map(|a| {
            if !a.last_name.trim().is_empty() {
                a.last_name.trim().to_string()
            } else {
                a.display_name().to_string()
            }
        })
        .unwrap_or_default();
    let clean = sanitize_filename_segment(&first);
    if clean.is_empty() || clean.eq_ignore_ascii_case("unknown") {
        return String::new();
    }
    if doc.authors.len() > 2 {
        format!("{clean} et al.")
    } else if doc.authors.len() == 2 {
        let second = doc
            .authors
            .get(1)
            .map(|a| {
                if !a.last_name.trim().is_empty() {
                    a.last_name.trim().to_string()
                } else {
                    a.display_name().to_string()
                }
            })
            .unwrap_or_default();
        let second_clean = sanitize_filename_segment(&second);
        if second_clean.is_empty() {
            clean
        } else {
            format!("{clean} & {second_clean}")
        }
    } else {
        clean
    }
}

/// Formats a canonical filename (with extension) from a document and template.
///
/// Supports `{author}`, `{year}`, and `{title}`. Missing parts are omitted cleanly
/// without leaving dangling separators. Falls back to the original filename if metadata
/// produces an empty stem.
pub fn format_canonical_filename(doc: &Document, template: &str, ext: &str) -> String {
    let author = truncate_clean(&filename_author(doc), 50);
    let year = doc.year.map(|y| y.to_string()).unwrap_or_default();
    let title = truncate_clean(&sanitize_filename_segment(&doc.title), 120);

    let clean_ext = ext.trim().trim_start_matches('.').to_ascii_lowercase();
    let ext_suffix = if clean_ext.is_empty() {
        String::new()
    } else {
        format!(".{clean_ext}")
    };

    if title.is_empty() && author.is_empty() {
        if let Some(orig) = doc.file_path.file_name().and_then(|s| s.to_str()) {
            return orig.to_string();
        }
        return format!("document{ext_suffix}");
    }

    let rendered = template
        .replace("{author}", &author)
        .replace("{year}", &year)
        .replace("{title}", &title);

    // Clean empty separator sequences like " -  - " or leading/trailing " - ".
    let parts: Vec<String> = rendered
        .split(" - ")
        .map(sanitize_filename_segment)
        .filter(|s| !s.is_empty())
        .collect();

    let stem = if parts.is_empty() {
        if !title.is_empty() {
            title
        } else {
            author
        }
    } else {
        parts.join(" - ")
    };

    let stem = truncate_clean(&stem, 180)
        .trim_end_matches([' ', '.'])
        .to_string();
    format!("{stem}{ext_suffix}")
}

/// Returns a collision-safe destination path inside `dir`.
/// If `dir/desired_name` already exists (and isn't the same file as `existing_src`),
/// appends ` (2)`, ` (3)`, ... before the extension.
pub fn resolve_collision_safe_path(
    dir: &Path,
    desired_name: &str,
    existing_src: Option<&Path>,
) -> PathBuf {
    let candidate = dir.join(desired_name);
    if !candidate.exists() {
        return candidate;
    }
    if let Some(src) = existing_src {
        let same = match (
            std::fs::canonicalize(src),
            std::fs::canonicalize(&candidate),
        ) {
            (Ok(a), Ok(b)) => a == b,
            _ => src == candidate,
        };
        if same {
            return candidate;
        }
    }

    let path = Path::new(desired_name);
    let stem = path
        .file_stem()
        .and_then(|s| s.to_str())
        .unwrap_or("document");
    let ext = path.extension().and_then(|s| s.to_str()).unwrap_or("");

    for n in 2..10_000 {
        let name = if ext.is_empty() {
            format!("{stem} ({n})")
        } else {
            format!("{stem} ({n}).{ext}")
        };
        let next = dir.join(name);
        if !next.exists() {
            return next;
        }
    }
    dir.join(format!("{stem} ({}).{ext}", chrono::Utc::now().timestamp()))
}

/// Copies or moves `src` to `dest`, creating parent directories if needed.
/// `ImportMode::Move` falls back to copy + remove across filesystems.
pub fn copy_or_move_file(src: &Path, dest: &Path, mode: ImportMode) -> io::Result<()> {
    if let (Ok(a), Ok(b)) = (std::fs::canonicalize(src), std::fs::canonicalize(dest)) {
        if a == b {
            return Ok(());
        }
    }
    if let Some(parent) = dest.parent() {
        std::fs::create_dir_all(parent)?;
    }
    match mode {
        ImportMode::Copy => {
            std::fs::copy(src, dest)?;
            Ok(())
        }
        ImportMode::Move => match std::fs::rename(src, dest) {
            Ok(()) => Ok(()),
            Err(_) => {
                std::fs::copy(src, dest)?;
                std::fs::remove_file(src)?;
                Ok(())
            }
        },
    }
}

/// Returns true if `path` looks like a completely written, non-empty file ready to ingest.
/// Skips browser temp/partial downloads such as `.part`, `.crdownload`, `.tmp`.
pub fn is_ready_for_inbox_ingest(path: &Path) -> bool {
    let Some(name) = path.file_name().and_then(|s| s.to_str()) else {
        return false;
    };
    if name.starts_with('.') {
        return false;
    }
    let lower = name.to_ascii_lowercase();
    if lower.ends_with(".part") || lower.ends_with(".crdownload") || lower.ends_with(".tmp") {
        return false;
    }
    crate::scanner::is_supported_document_path(path)
        && std::fs::metadata(path)
            .map(|m| m.is_file() && m.len() > 0)
            .unwrap_or(false)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::test_utils::{mock_author, mock_document};

    #[test]
    fn test_default_config_values() {
        let cfg = MouseConfig::default();
        assert_eq!(cfg.library_dir, "~/Mouseion");
        assert_eq!(cfg.inbox_dir, "~/Mouseion/Inbox");
        assert_eq!(cfg.filename_template, "{author} - {year} - {title}");
        assert!(cfg.auto_enrich);
        assert!(!cfg.auto_embed);
        assert!(cfg.watch_inbox);
    }

    #[test]
    fn test_config_roundtrip() {
        let tmp = tempfile::tempdir().unwrap();
        let path = tmp.path().join("config.json");
        let cfg = MouseConfig {
            library_dir: "/tmp/lib".into(),
            inbox_dir: "/tmp/lib/Inbox".into(),
            filename_template: "{year} - {title}".into(),
            auto_enrich: false,
            auto_embed: true,
            watch_inbox: false,
            ..MouseConfig::default()
        };
        save_config_to(&path, &cfg).unwrap();
        assert_eq!(load_config_from(&path), cfg);
    }

    #[test]
    fn test_format_canonical_filename_and_sanitize() {
        let mut doc = mock_document("id1", "Attention: Is All / You Need?");
        doc.year = Some(2017);
        doc.authors = vec![
            mock_author("Ashish", "Vaswani"),
            mock_author("Noam", "Shazeer"),
            mock_author("Niki", "Parmar"),
        ];
        let name = format_canonical_filename(&doc, "{author} - {year} - {title}", "pdf");
        assert_eq!(
            name,
            "Vaswani et al. - 2017 - Attention Is All You Need.pdf"
        );
    }

    #[test]
    fn test_format_canonical_filename_missing_fields() {
        let mut doc = mock_document("id2", "Standalone Note");
        doc.year = None;
        doc.authors.clear();
        let name = format_canonical_filename(&doc, "{author} - {year} - {title}", ".pdf");
        assert_eq!(name, "Standalone Note.pdf");
    }

    #[test]
    fn test_collision_safe_and_copy_move() {
        let tmp = tempfile::tempdir().unwrap();
        let lib = tmp.path().join("lib");
        let inbox = tmp.path().join("inbox");
        std::fs::create_dir_all(&lib).unwrap();
        std::fs::create_dir_all(&inbox).unwrap();

        let src = inbox.join("weird.pdf");
        std::fs::write(&src, b"pdf-bytes").unwrap();

        let dest1 = resolve_collision_safe_path(&lib, "Paper.pdf", Some(&src));
        copy_or_move_file(&src, &dest1, ImportMode::Copy).unwrap();
        assert!(src.exists());
        assert!(dest1.exists());

        let dest2 = resolve_collision_safe_path(&lib, "Paper.pdf", Some(&src));
        assert_eq!(dest2.file_name().unwrap(), "Paper (2).pdf");
        copy_or_move_file(&src, &dest2, ImportMode::Move).unwrap();
        assert!(!src.exists());
        assert!(dest2.exists());
    }
}
