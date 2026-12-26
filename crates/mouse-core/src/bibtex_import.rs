use crate::metadata_engine::compute_path_hash;
use crate::model::{
    normalize_arxiv_id, normalize_doi, Author, Document, DocumentType, ProcessingStatus,
};
use biblatex::{
    Bibliography, ChunksExt, DateValue, Entry, EntryType, PermissiveType, RawBibliography,
};
use std::path::{Path, PathBuf};
use thiserror::Error;

#[derive(Debug, Error)]
pub enum BibtexImportError {
    #[error("BibTeX file not found: {0}")]
    NotFound(PathBuf),
    #[error("Failed to read BibTeX file: {0}")]
    Io(#[from] std::io::Error),
    #[error("Failed to parse BibTeX file: {0}")]
    Parse(String),
}

/// Options controlling how a `.bib` file is parsed.
#[derive(Debug, Clone, Default)]
pub struct BibtexImportOptions {
    pub include_groups_as_tags: bool,
}

/// A single parsed record from a `.bib` file.
#[derive(Debug, Clone)]
pub struct BibtexRecord {
    pub entry_type: String,
    pub cite_key: String,
    pub document: Document,
}

/// Summary statistics from scanning a BibTeX file before importing.
#[derive(Debug, Clone, Default)]
pub struct BibtexScanStats {
    pub total_in_file: usize,
    pub skipped_with_pdf: usize,
    pub missing_file_ref: usize,
    pub selected: usize,
}

/// Parses raw BibTeX content using `biblatex` and returns filtered records plus scan stats.
pub fn parse_bibtex_str(
    content: &str,
    options: &BibtexImportOptions,
) -> Result<(Vec<BibtexRecord>, BibtexScanStats), BibtexImportError> {
    let bibliography = parse_bibliography_allow_dups(content)?;

    let mut records = Vec::new();
    let mut stats = BibtexScanStats::default();

    for entry in bibliography.iter() {
        stats.total_in_file += 1;

        let local_file_paths = entry
            .get_as::<String>("file")
            .ok()
            .map(|v| parse_file_field(&v))
            .unwrap_or_default();
        if local_file_paths.iter().any(|p| p.is_file()) {
            stats.skipped_with_pdf += 1;
            continue;
        }
        if !local_file_paths.is_empty() {
            stats.missing_file_ref += 1;
        }

        let cite_key = entry.key.clone();
        let title = get_text(entry, "title").unwrap_or_else(|| {
            if !cite_key.is_empty() {
                format!("Untitled ({cite_key})")
            } else {
                format!("Untitled BibTeX Entry #{}", stats.total_in_file)
            }
        });

        let doi = entry
            .doi()
            .ok()
            .map(|d| normalize_doi(&d))
            .filter(|d| !d.is_empty());
        let arxiv_id = get_text(entry, "arxivid")
            .or_else(|| entry.eprint().ok())
            .map(|a| normalize_arxiv_id(&a))
            .filter(|a| !a.is_empty());
        let (year, publication_date) = extract_year_and_date(entry);

        let id_seed = if !cite_key.is_empty() {
            format!("bibtex:{cite_key}")
        } else if let Some(ref d) = doi {
            format!("bibtex:doi:{d}")
        } else {
            format!(
                "bibtex:title:{}:{}",
                title.to_ascii_lowercase(),
                year.unwrap_or(0)
            )
        };
        let id = format!("{:016x}", compute_path_hash(Path::new(&id_seed)));

        let mut doc = Document::new_metadata_only(id, title);
        doc.document_type = map_entry_type(&entry.entry_type);

        if let Ok(raw_authors) = entry.author() {
            let mut authors = Vec::new();
            let mut has_et_al = false;
            for person in raw_authors {
                if person.name.eq_ignore_ascii_case("others") {
                    has_et_al = true;
                    continue;
                }
                let first = person.given_name.trim().to_string();
                let last = if person.prefix.trim().is_empty() {
                    person.name.trim().to_string()
                } else {
                    format!("{} {}", person.prefix.trim(), person.name.trim())
                };
                if !first.is_empty() || !last.is_empty() {
                    authors.push(Author::new(first, last));
                }
            }
            doc.authors = authors;
            doc.has_et_al = has_et_al;
        }

        doc.year = year;
        doc.publication_date = publication_date;

        let journal = get_text(entry, "journal").or_else(|| get_text(entry, "journaltitle"));
        let venue = journal
            .clone()
            .or_else(|| get_text(entry, "booktitle"))
            .or_else(|| get_text(entry, "series"));
        if let Some(ref v) = venue {
            doc.venue = Some(v.clone());
            if matches!(doc.document_type, DocumentType::JournalArticle) {
                doc.journal = journal.or_else(|| Some(v.clone()));
            }
        }

        doc.volume = get_text(entry, "volume");
        doc.pages = get_text(entry, "pages").map(|p| p.replace("--", "-").replace('\u{2013}', "-"));
        doc.publisher = get_text(entry, "publisher")
            .or_else(|| get_text(entry, "institution"))
            .or_else(|| get_text(entry, "school"));
        doc.doi = doi;
        doc.isbn = get_text(entry, "isbn");
        doc.arxiv_id = arxiv_id;
        doc.abstract_text = get_text(entry, "abstract");

        if let Some(kw) = get_text(entry, "keywords") {
            doc.author_keywords = split_list_field(&kw);
        }

        let mut tags = Vec::new();
        for tag_field in ["mendeley-tags", "tags"] {
            if let Some(raw_tags) = get_text(entry, tag_field) {
                push_unique_ci(&mut tags, split_list_field(&raw_tags));
            }
        }
        if options.include_groups_as_tags {
            for group_field in ["groups", "mendeley-groups"] {
                if let Some(raw_groups) = get_text(entry, group_field) {
                    push_unique_ci(&mut tags, split_list_field(&raw_groups));
                }
            }
        }
        doc.tags = tags;

        // Mark Unprocessed so `enrich --references` automatically fetches references/missing fields.
        doc.processing_status = ProcessingStatus::Unprocessed;

        stats.selected += 1;
        records.push(BibtexRecord {
            entry_type: entry.entry_type.to_string(),
            cite_key,
            document: doc,
        });
    }

    Ok((records, stats))
}

/// Reads and parses a `.bib` file from disk.
pub fn read_bibtex_file(
    path: &Path,
    options: &BibtexImportOptions,
) -> Result<(Vec<BibtexRecord>, BibtexScanStats), BibtexImportError> {
    if !path.is_file() {
        return Err(BibtexImportError::NotFound(path.to_path_buf()));
    }
    let content = std::fs::read_to_string(path)?;
    parse_bibtex_str(&content, options)
}

fn parse_bibliography_allow_dups(content: &str) -> Result<Bibliography, BibtexImportError> {
    if let Ok(bib) = Bibliography::parse(content) {
        return Ok(bib);
    }
    let raw =
        RawBibliography::parse(content).map_err(|e| BibtexImportError::Parse(e.to_string()))?;
    let mut seen: std::collections::HashMap<&str, usize> = std::collections::HashMap::new();
    let mut edits: Vec<(std::ops::Range<usize>, String)> = Vec::new();
    for entry in &raw.entries {
        let count = seen.entry(entry.v.key.v).or_insert(0);
        *count += 1;
        if *count > 1 {
            edits.push((
                entry.v.key.span.clone(),
                format!("{}-dup{}", entry.v.key.v, *count),
            ));
        }
    }
    let mut patched = content.to_string();
    for (span, replacement) in edits.into_iter().rev() {
        patched.replace_range(span, &replacement);
    }
    Bibliography::parse(&patched).map_err(|e| BibtexImportError::Parse(e.to_string()))
}

fn get_text(entry: &Entry, key: &str) -> Option<String> {
    let chunks = entry.get(key)?;
    let s = chunks.format_verbatim();
    let trimmed = s.split_whitespace().collect::<Vec<_>>().join(" ");
    (!trimmed.is_empty()).then_some(trimmed)
}

fn extract_year_and_date(entry: &Entry) -> (Option<i32>, Option<String>) {
    if let Ok(PermissiveType::Typed(date)) = entry.date() {
        if let DateValue::At(dt) | DateValue::After(dt) | DateValue::Before(dt) = date.value {
            let y = dt.year;
            if (1000..=2100).contains(&y) {
                let pub_date = match dt.month {
                    Some(m) => format!("{y:04}-{:02}", m + 1),
                    None => y.to_string(),
                };
                return (Some(y), Some(pub_date));
            }
        }
    }
    let year = get_text(entry, "year")
        .and_then(|s| s.parse::<i32>().ok())
        .filter(|&y| (1000..=2100).contains(&y));
    (year, year.map(|y| y.to_string()))
}

fn map_entry_type(entry_type: &EntryType) -> DocumentType {
    match entry_type {
        EntryType::Article => DocumentType::JournalArticle,
        EntryType::InProceedings | EntryType::Proceedings => DocumentType::ConferenceProceedings,
        EntryType::Book => DocumentType::Book,
        EntryType::InBook | EntryType::InCollection => DocumentType::BookChapter,
        EntryType::Thesis | EntryType::PhdThesis | EntryType::MastersThesis => DocumentType::Thesis,
        EntryType::Report | EntryType::TechReport => DocumentType::Report,
        EntryType::Unpublished => DocumentType::Preprint,
        _ => DocumentType::Document,
    }
}

fn split_list_field(raw: &str) -> Vec<String> {
    let sep = if raw.contains(';') { ';' } else { ',' };
    let mut out = Vec::new();
    push_unique_ci(&mut out, raw.split(sep).map(|s| s.trim().to_string()));
    out
}

fn push_unique_ci(target: &mut Vec<String>, items: impl IntoIterator<Item = String>) {
    for item in items {
        if !item.is_empty()
            && !target
                .iter()
                .any(|existing| existing.eq_ignore_ascii_case(&item))
        {
            target.push(item);
        }
    }
}

/// Parses Mendeley/JabRef BibTeX `file` field entries such as:
/// `:home/user/Articles/paper.pdf:pdf;:/home/user/paper2.pdf:pdf`
fn parse_file_field(raw: &str) -> Vec<PathBuf> {
    let mut paths = Vec::new();
    for entry in raw.split(';') {
        let trimmed = entry.trim();
        if trimmed.is_empty() {
            continue;
        }
        let candidate = if trimmed.contains(':') {
            let parts: Vec<&str> = trimmed.split(':').collect();
            if parts.len() >= 3 {
                parts[1..parts.len() - 1].join(":")
            } else {
                parts[0].to_string()
            }
        } else {
            trimmed.to_string()
        };

        let unescaped = candidate
            .replace("\\_", "_")
            .replace("\\&", "&")
            .replace("\\$", "$")
            .replace("\\%", "%")
            .replace("\\#", "#")
            .replace("\\:", ":")
            .trim()
            .to_string();
        if unescaped.is_empty() {
            continue;
        }

        let mut path = PathBuf::from(&unescaped);
        if !path.is_file() && !unescaped.starts_with('/') {
            let with_root = PathBuf::from(format!("/{unescaped}"));
            if with_root.is_file() || unescaped.starts_with("home/") {
                path = with_root;
            }
        }

        if !paths.contains(&path) {
            paths.push(path);
        }
    }
    paths
}

#[cfg(test)]
mod tests {
    use super::*;
    use tempfile::NamedTempFile;

    #[test]
    fn test_parse_mendeley_bibtex_filters() {
        let pdf = NamedTempFile::new().unwrap();
        let pdf_no_leading = pdf
            .path()
            .to_string_lossy()
            .trim_start_matches('/')
            .to_string();

        let bib = format!(
            r#"Automatically generated by Mendeley Desktop 1.19.8

@article{{Zhang2005,
abstract = {{One-way wave operators are powerful tools.}},
author = {{Zhang, Yu and Zhang, Guanquan and Bleistein, Norman}},
doi = {{10.1190/1.1988182}},
file = {{:{pdf_no_leading}:pdf;:{pdf_no_leading}:pdf}},
journal = {{Geophysics}},
month = {{jul}},
pages = {{E1--E10}},
publisher = {{Society of Exploration Geophysicists}},
title = {{{{Theory of true-amplitude one-way wave equations}}}},
volume = {{70}},
year = {{2005}}
}}

@inproceedings{{Schuster1993,
author = {{Schuster, Gerard T.}},
booktitle = {{SEG Technical Program Expanded Abstracts 1993}},
doi = {{10.1190/1.1822308}},
keywords = {{migration, inversion}},
mendeley-groups = {{Seismic}},
mendeley-tags = {{classic}},
month = {{jan}},
pages = {{110--113}},
title = {{{{Equa\c{{c}}\~oes Diferenciais Ordin\'arias}}}},
year = {{1993}}
}}

@article{{Missing2020,
author = {{Doe, Jane}},
file = {{:home/nonexistent/paper.pdf:pdf}},
title = {{Moved Paper}},
year = {{2020}}
}}
"#
        );

        let (records, stats) = parse_bibtex_str(
            &bib,
            &BibtexImportOptions {
                include_groups_as_tags: true,
            },
        )
        .unwrap();
        assert_eq!(stats.total_in_file, 3);
        assert_eq!(stats.skipped_with_pdf, 1);
        assert_eq!(stats.missing_file_ref, 1);
        assert_eq!(stats.selected, 2);
        assert_eq!(records.len(), 2);

        let s = &records[0];
        assert_eq!(s.cite_key, "Schuster1993");
        assert_eq!(s.document.title, "Equações Diferenciais Ordinárias");
        assert_eq!(
            s.document.document_type,
            DocumentType::ConferenceProceedings
        );
        assert_eq!(s.document.publication_date.as_deref(), Some("1993-01"));
        assert_eq!(s.document.pages.as_deref(), Some("110-113"));
        assert_eq!(s.document.author_keywords, vec!["migration", "inversion"]);
        assert_eq!(s.document.tags, vec!["classic", "Seismic"]);
        assert!(s.document.is_metadata_only());
        assert_eq!(records[1].cite_key, "Missing2020");
    }
}
