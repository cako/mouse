//! First-page PDF thumbnails, cached under `~/.mouse/cache/thumbnails/`.

use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};

/// Cache location of the thumbnail PNG for `pdf` (does not check existence).
pub fn thumbnail_cache_path(pdf: &Path) -> PathBuf {
    let canonical = std::fs::canonicalize(pdf).unwrap_or_else(|_| pdf.to_path_buf());
    let hash = crate::metadata_engine::compute_path_hash(&canonical);
    let base = std::env::var_os("HOME")
        .map(PathBuf::from)
        .unwrap_or_else(|| PathBuf::from("."));
    base.join(".mouse")
        .join("cache")
        .join("thumbnails")
        .join(format!("{hash:016x}.png"))
}

/// Returns the cached first-page thumbnail for `pdf`, rendering it with `pdftoppm` if needed.
/// Returns `None` if the file is missing/unsupported or rendering failed.
pub fn ensure_thumbnail(pdf: &Path) -> Option<PathBuf> {
    let out = thumbnail_cache_path(pdf);
    if out.exists() {
        return Some(out);
    }
    if !pdf.is_file()
        || pdf
            .extension()
            .and_then(|e| e.to_str())
            .map(str::to_lowercase)
            != Some("pdf".to_string())
    {
        return None;
    }
    std::fs::create_dir_all(out.parent()?).ok()?;
    let prefix = out.with_extension("");
    let status = Command::new("pdftoppm")
        .args([
            "-png",
            "-f",
            "1",
            "-l",
            "1",
            "-singlefile",
            "-scale-to",
            "360",
        ])
        .arg(pdf)
        .arg(&prefix)
        .stdout(Stdio::null())
        .stderr(Stdio::null())
        .status()
        .ok()?;
    if status.success() && out.exists() {
        Some(out)
    } else {
        None
    }
}
