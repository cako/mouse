use crate::arxiv::{ArxivClient, ArxivError, ArxivMetadata};
use crate::config::{format_canonical_filename, resolve_collision_safe_path, MouseConfig};
use crate::db::{Database, DbError};
use crate::isbn::{normalize_isbn, BookMetadata};
use crate::metadata_engine::{compute_path_hash, ResolvedDoiMetadata};
use crate::model::{normalize_arxiv_id, Document, DocumentType, FulltextFormat};
use std::path::Path;

/// Extracts a clean arXiv identifier from a raw string, `arXiv:` prefix, or `arxiv.org` URL.
/// Returns `None` for DOIs or strings that do not match modern (`YYMM.NNNNN[vN]`) or
/// legacy (`cat/YYMMNNN[vN]`) arXiv formats.
pub fn extract_arxiv_query(raw: &str) -> Option<String> {
    let trimmed = raw.trim();
    if trimmed.is_empty() {
        return None;
    }
    let lowered = trimmed.to_ascii_lowercase();
    let candidate = if let Some(idx) = lowered.find("arxiv.org/abs/") {
        &trimmed[idx + "arxiv.org/abs/".len()..]
    } else if let Some(idx) = lowered.find("arxiv.org/pdf/") {
        &trimmed[idx + "arxiv.org/pdf/".len()..]
    } else if let Some(rest) = lowered
        .strip_prefix("arxiv:")
        .map(|_| &trimmed["arxiv:".len()..])
    {
        rest
    } else {
        trimmed
    };
    let clean = candidate
        .split(['?', '#'])
        .next()
        .unwrap_or(candidate)
        .trim()
        .trim_end_matches(".pdf");

    // Never treat DOIs (10.xxxx/...) or doi: strings as legacy arXiv IDs.
    let clean_low = clean.to_ascii_lowercase();
    if clean_low.starts_with("10.")
        || clean_low.starts_with("doi:")
        || clean_low.contains("doi.org/")
    {
        return None;
    }

    // Only treat as arXiv if it matches modern (YYMM.NNNNN[vN]) or legacy (cat/YYMMNNN[vN]) format.
    let bytes = clean.as_bytes();
    let is_modern = bytes.len() >= 9
        && bytes[..4].iter().all(|b| b.is_ascii_digit())
        && bytes[4] == b'.'
        && bytes[5..9].iter().all(|b| b.is_ascii_digit());
    let is_legacy = clean.split_once('/').is_some_and(|(cat, num)| {
        !cat.is_empty()
            && cat
                .chars()
                .all(|c| c.is_ascii_alphabetic() || c == '-' || c == '.')
            && num.len() >= 7
            && num.chars().take(7).all(|c| c.is_ascii_digit())
    });

    if (is_modern || is_legacy) && !normalize_arxiv_id(clean).is_empty() {
        Some(clean.to_string())
    } else {
        None
    }
}

/// Builds a metadata-only `Document` from resolved arXiv metadata (including `.tex` source if available).
pub fn build_document_from_arxiv(meta: &ArxivMetadata) -> Document {
    let mut doc = Document::new_metadata_only(
        format!(
            "{:016x}",
            compute_path_hash(Path::new(&format!(
                "arxiv:{}",
                meta.arxiv_id.to_ascii_lowercase()
            )))
        ),
        meta.title.clone(),
    );
    doc.authors = meta.authors.clone();
    doc.year = meta.year;
    doc.publication_date = meta.publication_date.clone();
    doc.venue = meta.venue.clone();
    doc.publisher = meta.publisher.clone();
    doc.doi = meta.doi.clone();
    doc.arxiv_id = Some(meta.arxiv_id.clone());
    doc.abstract_text = meta.abstract_text.clone();
    doc.author_keywords = meta.author_keywords.clone();
    doc.references = meta.references.clone();
    if let Some(ref tex) = meta.tex_source {
        doc.tex_content = Some(tex.clone());
        doc.fulltext_content = Some(tex.clone());
        doc.fulltext_format = FulltextFormat::Tex;
    }
    doc
}

/// Builds a metadata-only `Document` from resolved DOI metadata.
pub fn build_document_from_doi(meta: &ResolvedDoiMetadata) -> Document {
    let id = format!(
        "{:016x}",
        compute_path_hash(Path::new(&format!("doi:{}", meta.doi.to_ascii_lowercase())))
    );
    let mut doc = Document::new_metadata_only(id, meta.title.clone());
    doc.authors = meta.authors.clone();
    doc.year = meta.year;
    doc.publication_date = meta.publication_date.clone();
    doc.venue = meta.venue.clone();
    doc.publisher = meta.publisher.clone();
    doc.doi = Some(meta.doi.clone());
    doc.arxiv_id = meta.arxiv_id.clone();
    doc.abstract_text = meta.abstract_text.clone();
    doc.references = meta.references.clone();
    doc
}

/// Builds a metadata-only book `Document` from resolved ISBN metadata.
pub fn build_document_from_isbn(meta: &BookMetadata) -> Document {
    let id = format!(
        "{:016x}",
        compute_path_hash(Path::new(&format!("isbn:{}", meta.isbn)))
    );
    let mut doc = Document::new_metadata_only(id, meta.title.clone());
    doc.authors = meta.authors.clone();
    doc.year = meta.year;
    doc.publication_date = meta.publication_date.clone();
    doc.publisher = meta.publisher.clone();
    doc.isbn = Some(meta.isbn.clone());
    doc.doi = meta.doi.clone();
    doc.abstract_text = meta.abstract_text.clone();
    doc.author_keywords = meta.subjects.clone();
    doc.document_type = DocumentType::Book;
    doc
}

/// Downloads an arXiv PDF into the configured managed `library_dir` using the canonical
/// filename template, updating `doc.file_path`, `doc.file_name`, `doc.file_size_bytes`,
/// and `doc.id` on success.
pub fn download_arxiv_pdf_into_library(
    raw_id: &str,
    doc: &mut Document,
    cfg: &MouseConfig,
) -> Result<u64, ArxivError> {
    cfg.ensure_dirs()
        .map_err(|e| ArxivError::Network(format!("Failed to create library directory: {e}")))?;
    let desired = format_canonical_filename(doc, &cfg.filename_template, "pdf");
    let dest = resolve_collision_safe_path(&cfg.resolved_library_dir(), &desired, None);
    let client = ArxivClient::new();
    let bytes_written = client.download_pdf(raw_id, &dest)?;
    doc.file_path = dest.clone();
    doc.file_name = dest
        .file_name()
        .map(|s| s.to_string_lossy().to_string())
        .unwrap_or_default();
    doc.file_size_bytes = bytes_written;
    doc.id = format!(
        "{:016x}",
        compute_path_hash(&std::fs::canonicalize(&dest).unwrap_or(dest))
    );
    Ok(bytes_written)
}

/// Looks up an existing library document matching any of the provided identifiers
/// (DOI, arXiv ID, or ISBN).
pub fn find_existing_by_identifiers(
    db: &Database,
    doi: Option<&str>,
    arxiv_id: Option<&str>,
    isbn: Option<&str>,
) -> Result<Option<Document>, DbError> {
    if let Some(d) = doi.map(str::trim).filter(|s| !s.is_empty()) {
        if let Some(existing) = db.get_documents_by_doi(d)?.into_iter().next() {
            return Ok(Some(existing));
        }
    }
    if let Some(a) = arxiv_id.map(str::trim).filter(|s| !s.is_empty()) {
        let clean = extract_arxiv_query(a).unwrap_or_else(|| a.to_string());
        if let Some(existing) = db.get_documents_by_arxiv(&clean)?.into_iter().next() {
            return Ok(Some(existing));
        }
    }
    if let Some(i) = isbn.map(str::trim).filter(|s| !s.is_empty()) {
        let clean = normalize_isbn(i).unwrap_or_else(|| i.to_string());
        if let Some(existing) = db.get_documents_by_isbn(&clean)?.into_iter().next() {
            return Ok(Some(existing));
        }
    }
    Ok(None)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn extract_arxiv_query_handles_urls_and_rejects_dois() {
        assert_eq!(
            extract_arxiv_query("https://arxiv.org/abs/1706.03762v7"),
            Some("1706.03762v7".to_string())
        );
        assert_eq!(
            extract_arxiv_query("https://arxiv.org/pdf/2301.00001.pdf"),
            Some("2301.00001".to_string())
        );
        assert_eq!(
            extract_arxiv_query("arXiv:hep-th/9901001v2"),
            Some("hep-th/9901001v2".to_string())
        );
        assert_eq!(extract_arxiv_query("10.1038/s41586-021-03819-2"), None);
        assert_eq!(
            extract_arxiv_query("https://doi.org/10.1145/1234567.1234568"),
            None
        );
    }
}
