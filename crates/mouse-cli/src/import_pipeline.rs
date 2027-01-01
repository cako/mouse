use colored::*;
use mouse_core::{
    copy_or_move_file, expand_tilde, format_canonical_filename, is_ready_for_inbox_ingest,
    is_supported_document_path, resolve_collision_safe_path, smart_extract_local, Database,
    ImportMode, MetadataEngine, MouseConfig,
};
use serde::Serialize;
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::time::Duration;
use walkdir::WalkDir;

/// Machine-readable progress event emitted as JSON-lines when `--progress-json` is enabled.
///
/// Stages:
/// - `queued`
/// - `added`
/// - `enriched`
/// - `embedded`
/// - `duplicate`
/// - `needs_review`
/// - `map_updated`
#[derive(Debug, Clone, Serialize)]
pub struct ProgressEvent {
    pub stage: String,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub file: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub dest: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub doc_id: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub title: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub message: Option<String>,
}

pub fn emit_event(json_mode: bool, event: &ProgressEvent) {
    if json_mode {
        if let Ok(line) = serde_json::to_string(event) {
            println!("{line}");
        }
        return;
    }

    let badge = match event.stage.as_str() {
        "queued" => "Queued".dimmed(),
        "added" => "Added".cyan().bold(),
        "enriched" => "Enriched".green().bold(),
        "embedded" => "Embedded".magenta().bold(),
        "duplicate" => "Duplicate".yellow(),
        "needs_review" => "Needs Review".red().bold(),
        "map_updated" => "Map Updated".blue().bold(),
        other => other.normal(),
    };
    let label = event
        .title
        .as_deref()
        .or(event.dest.as_deref())
        .or(event.file.as_deref())
        .unwrap_or("");
    if let Some(ref msg) = event.message {
        println!("[{badge}] {label} — {msg}");
    } else if label.is_empty() {
        println!("[{badge}]");
    } else {
        println!("[{badge}] {label}");
    }
}

/// Discovers supported document files (PDF/DjVu) from one or more file/folder inputs.
/// When `for_inbox` is true, skips temporary partial downloads (`.part`, `.crdownload`, `.tmp`).
pub fn discover_document_files(paths: &[PathBuf], for_inbox: bool) -> Vec<PathBuf> {
    let mut files = Vec::new();
    for raw in paths {
        let expanded = expand_tilde(raw);
        if expanded.is_file() {
            let ok = if for_inbox {
                is_ready_for_inbox_ingest(&expanded)
            } else {
                is_supported_document_path(&expanded)
            };
            if ok {
                files.push(expanded);
            }
        } else if expanded.is_dir() {
            for entry in WalkDir::new(&expanded)
                .follow_links(true)
                .into_iter()
                .filter_entry(|e| {
                    let name = e.file_name().to_string_lossy();
                    !name.starts_with('.') && !name.ends_with(".paperly")
                })
                .flatten()
            {
                let p = entry.path();
                if !p.is_file() {
                    continue;
                }
                let ok = if for_inbox {
                    is_ready_for_inbox_ingest(p)
                } else {
                    is_supported_document_path(p)
                };
                if ok {
                    files.push(p.to_path_buf());
                }
            }
        }
    }
    files.sort();
    files.dedup();
    files
}

/// Summary returned from a single import sweep.
#[derive(Debug, Default)]
pub struct ImportSummary {
    pub added: usize,
    pub enriched: usize,
    pub embedded: usize,
    pub duplicates: usize,
    pub needs_review: usize,
}

fn find_duplicate_in_db(
    database: &Database,
    doc: &mouse_core::Document,
    src_path: &Path,
) -> Option<mouse_core::Document> {
    let existing_docs = database.get_all_documents().ok()?;
    let incoming_bytes = std::fs::read(src_path).ok();

    for existing in existing_docs {
        if existing.file_path == src_path {
            return Some(existing);
        }
        if let Some(ref bytes) = incoming_bytes {
            let matches_bytes = std::iter::once(&existing.file_path)
                .chain(existing.files.iter().map(|f| &f.path))
                .any(|p| std::fs::read(p).ok().as_ref() == Some(bytes));
            if matches_bytes {
                return Some(existing);
            }
        }
        if existing.is_same_article(doc) {
            return Some(existing);
        }
    }
    None
}

fn build_dest_path(
    library_dir: &Path,
    src: &Path,
    doc: &mouse_core::Document,
    template: &str,
    rename: bool,
) -> PathBuf {
    let desired_name = if rename && !doc.title.trim().is_empty() {
        let ext = src.extension().and_then(|s| s.to_str()).unwrap_or("pdf");
        format_canonical_filename(doc, template, ext)
    } else {
        src.file_name()
            .and_then(|s| s.to_str())
            .unwrap_or("document.pdf")
            .to_string()
    };
    resolve_collision_safe_path(library_dir, &desired_name, Some(src))
}

/// After online enrichment resolves DOI/ISBN/arXiv on a newly imported PDF,
/// merge and remove any matching metadata-only record (preserving its tags/keywords/abstract/refs
/// and its earlier `created_at` "Added" date).
pub(crate) fn merge_matching_metadata_only(database: &Database, doc_id: &str) -> usize {
    let Ok(Some(mut doc)) = database.get_document(doc_id) else {
        return 0;
    };
    if doc.is_metadata_only() {
        return 0;
    }
    let Ok(all_docs) = database.get_all_documents() else {
        return 0;
    };
    let doc_isbn = doc
        .isbn
        .as_deref()
        .map(|s| s.replace('-', "").trim().to_ascii_lowercase())
        .filter(|s| !s.is_empty());

    let mut merged_count = 0usize;
    let mut earliest_created_at = doc.created_at.clone();
    for other in all_docs {
        if other.id == doc.id || !other.is_metadata_only() {
            continue;
        }
        let isbn_match = doc_isbn.is_some()
            && doc_isbn
                == other
                    .isbn
                    .as_deref()
                    .map(|s| s.replace('-', "").trim().to_ascii_lowercase())
                    .filter(|s| !s.is_empty());
        if !isbn_match && !doc.is_same_article(&other) {
            continue;
        }

        if let Some(ref other_created) = other.created_at {
            if !other_created.trim().is_empty() {
                let is_earlier = match &earliest_created_at {
                    Some(cur) if !cur.trim().is_empty() => other_created < cur,
                    _ => true,
                };
                if is_earlier {
                    earliest_created_at = Some(other_created.clone());
                }
            }
        }

        if doc.abstract_text.is_none() && other.abstract_text.is_some() {
            doc.abstract_text = other.abstract_text;
        }
        if doc.journal.is_none() && other.journal.is_some() {
            doc.journal = other.journal;
        }
        if doc.venue.is_none() && other.venue.is_some() {
            doc.venue = other.venue;
        }
        if doc.volume.is_none() && other.volume.is_some() {
            doc.volume = other.volume;
        }
        if doc.pages.is_none() && other.pages.is_some() {
            doc.pages = other.pages;
        }
        if doc.publisher.is_none() && other.publisher.is_some() {
            doc.publisher = other.publisher;
        }
        if doc.document_type == mouse_core::DocumentType::Book
            && other.document_type == mouse_core::DocumentType::JournalArticle
        {
            doc.document_type = mouse_core::DocumentType::JournalArticle;
        }
        for tag in other.tags {
            if !doc.tags.iter().any(|t| t.eq_ignore_ascii_case(&tag)) {
                doc.tags.push(tag);
            }
        }
        for kw in other.author_keywords {
            if !doc
                .author_keywords
                .iter()
                .any(|k| k.eq_ignore_ascii_case(&kw))
            {
                doc.author_keywords.push(kw);
            }
        }
        if doc.references.is_empty() && !other.references.is_empty() {
            doc.references = other.references;
        }
        let _ = database.delete_document(&other.id);
        merged_count += 1;
    }
    if merged_count > 0 {
        let _ = database.upsert_document(&doc);
        if let Some(ref ts) = earliest_created_at {
            if earliest_created_at != doc.created_at {
                let _ = database.set_created_at(&doc.id, ts);
            }
        }
    }
    merged_count
}

/// Options controlling `import_files`.
pub struct ImportOptions {
    pub mode: ImportMode,
    pub rename: bool,
    pub enrich: bool,
    pub embed: bool,
    pub json_mode: bool,
    pub from_inbox: bool,
}

/// Runs the 4-stage import flow (`queued` → `added` → `enriched` → `embedded`) for a batch of files.
///
/// Projection (`map_updated`) is intentionally run once after the batch finishes rather than per file.
pub async fn import_files(
    files: &[PathBuf],
    cfg: &MouseConfig,
    database: &Database,
    engine: &Arc<MetadataEngine>,
    opts: &ImportOptions,
) -> Result<ImportSummary, Box<dyn std::error::Error>> {
    let mut summary = ImportSummary::default();
    if files.is_empty() {
        return Ok(summary);
    }

    let library_dir = cfg.resolved_library_dir();
    std::fs::create_dir_all(&library_dir)?;

    let mut newly_added_ids: Vec<String> = Vec::new();

    // Emit all `queued` events upfront so the UI knows the full batch total immediately
    // instead of watching the denominator grow one file at a time.
    for src in files {
        emit_event(
            opts.json_mode,
            &ProgressEvent {
                stage: "queued".into(),
                file: Some(src.display().to_string()),
                dest: None,
                doc_id: None,
                title: src
                    .file_name()
                    .and_then(|s| s.to_str())
                    .map(|s| s.to_string()),
                message: None,
            },
        );
    }

    for src in files {
        let src_str = src.display().to_string();

        let parsed = smart_extract_local(src);
        if parsed.is_corrupted() {
            summary.needs_review += 1;
            emit_event(
                opts.json_mode,
                &ProgressEvent {
                    stage: "needs_review".into(),
                    file: Some(src_str),
                    dest: None,
                    doc_id: None,
                    title: Some(parsed.title),
                    message: Some("File appears corrupted or unreadable; left in place".into()),
                },
            );
            continue;
        }

        if let Some(mut existing) = find_duplicate_in_db(database, &parsed, src) {
            if existing.is_metadata_only() {
                // Attach the incoming PDF to the existing metadata-only record instead of skipping.
                let dest = build_dest_path(
                    &library_dir,
                    src,
                    &existing,
                    &cfg.filename_template,
                    opts.rename,
                );
                if let Err(e) = copy_or_move_file(src, &dest, opts.mode) {
                    summary.needs_review += 1;
                    emit_event(
                        opts.json_mode,
                        &ProgressEvent {
                            stage: "needs_review".into(),
                            file: Some(src_str),
                            dest: Some(dest.display().to_string()),
                            doc_id: Some(existing.id),
                            title: Some(existing.title),
                            message: Some(format!("Failed to attach file: {e}")),
                        },
                    );
                    continue;
                }
                let file_size = std::fs::metadata(&dest).map(|m| m.len()).unwrap_or(0);
                existing.file_path = dest.clone();
                existing.file_name = dest
                    .file_name()
                    .and_then(|s| s.to_str())
                    .unwrap_or_default()
                    .to_string();
                existing.file_size_bytes = file_size;
                existing.files = vec![mouse_core::DocumentFile {
                    path: dest.clone(),
                    role: mouse_core::FileRole::Canonical,
                    file_size_bytes: file_size,
                }];
                let _ = database.upsert_document(&existing);
                let _ = engine.extract_local_info_and_fulltext(&existing);

                summary.added += 1;
                newly_added_ids.push(existing.id.clone());
                emit_event(
                    opts.json_mode,
                    &ProgressEvent {
                        stage: "added".into(),
                        file: Some(src_str),
                        dest: Some(dest.display().to_string()),
                        doc_id: Some(existing.id),
                        title: Some(existing.title),
                        message: Some("Attached PDF to existing metadata-only record".into()),
                    },
                );
                continue;
            }
            summary.duplicates += 1;
            emit_event(
                opts.json_mode,
                &ProgressEvent {
                    stage: "duplicate".into(),
                    file: Some(src_str),
                    dest: Some(existing.file_path.display().to_string()),
                    doc_id: Some(existing.id),
                    title: Some(existing.title),
                    message: Some(if opts.from_inbox {
                        "Already in library (left in Inbox for review)".into()
                    } else {
                        "Already in library".into()
                    }),
                },
            );
            continue;
        }

        // If the filename looks generic or we're renaming from metadata, build a clean destination name.
        let dest = build_dest_path(
            &library_dir,
            src,
            &parsed,
            &cfg.filename_template,
            opts.rename,
        );
        if let Err(e) = copy_or_move_file(src, &dest, opts.mode) {
            summary.needs_review += 1;
            emit_event(
                opts.json_mode,
                &ProgressEvent {
                    stage: "needs_review".into(),
                    file: Some(src_str),
                    dest: Some(dest.display().to_string()),
                    doc_id: None,
                    title: Some(parsed.title),
                    message: Some(format!("Failed to transfer file: {e}")),
                },
            );
            continue;
        }

        // Re-extract at final destination so doc_id and file_path match the library location.
        let final_parsed = smart_extract_local(&dest);
        let doc_id = final_parsed.id.clone();
        match engine.extract_local_info_and_fulltext(&final_parsed) {
            Ok(_) => {}
            Err(e) => {
                let _ = database.upsert_document(&final_parsed);
                tracing::warn!("Local fulltext warning for {:?}: {e}", dest);
            }
        }

        summary.added += 1;
        newly_added_ids.push(doc_id.clone());
        emit_event(
            opts.json_mode,
            &ProgressEvent {
                stage: "added".into(),
                file: Some(src_str),
                dest: Some(dest.display().to_string()),
                doc_id: Some(doc_id),
                title: Some(final_parsed.title),
                message: Some(
                    match opts.mode {
                        ImportMode::Copy => "Copied into library",
                        ImportMode::Move => "Moved from Inbox",
                    }
                    .into(),
                ),
            },
        );
    }

    if opts.enrich && !newly_added_ids.is_empty() {
        let mut batch_enriched_ids: std::collections::HashSet<String> =
            std::collections::HashSet::new();

        // Fast batch pre-pass: resolve metadata for all newly added arXiv papers in one
        // comma-separated id_list call (50 IDs per request) before the per-paper loop.
        let batch_arxiv_ids: Vec<String> = newly_added_ids
            .iter()
            .filter_map(|id| database.get_document(id).ok().flatten())
            .filter_map(|d| d.arxiv_id)
            .filter(|aid| !aid.trim().is_empty())
            .collect();
        if batch_arxiv_ids.len() >= 2 {
            let batch_res = tokio::task::spawn_blocking(move || {
                mouse_core::arxiv::ArxivClient::new().fetch_metadata_batch(&batch_arxiv_ids)
            })
            .await
            .ok()
            .and_then(Result::ok);
            if let Some(meta_map) = batch_res {
                for doc_id in &newly_added_ids {
                    if let Ok(Some(mut doc)) = database.get_document(doc_id) {
                        if let Some(ref aid) = doc.arxiv_id {
                            let key =
                                mouse_core::arxiv::strip_arxiv_version(aid).to_ascii_lowercase();
                            if let Some(meta) = meta_map.get(&key) {
                                if !meta.title.trim().is_empty() {
                                    doc.title = meta.title.clone();
                                }
                                if !meta.authors.is_empty() {
                                    doc.authors = meta.authors.clone();
                                }
                                doc.year = meta.year.or(doc.year);
                                doc.publication_date = meta
                                    .publication_date
                                    .clone()
                                    .or_else(|| doc.publication_date.clone());
                                if doc.abstract_text.is_none() {
                                    doc.abstract_text = meta.abstract_text.clone();
                                }
                                if doc.doi.is_none() {
                                    doc.doi = meta.doi.clone();
                                }
                                if doc.venue.is_none() {
                                    doc.venue = meta.venue.clone();
                                }
                                if doc.publisher.is_none() {
                                    doc.publisher = meta.publisher.clone();
                                }
                                for kw in &meta.author_keywords {
                                    if !doc.author_keywords.contains(kw) {
                                        doc.author_keywords.push(kw.clone());
                                    }
                                }
                                let current = doc.file_path.clone();
                                if opts.rename && current.exists() {
                                    let ext = current
                                        .extension()
                                        .and_then(|s| s.to_str())
                                        .unwrap_or("pdf");
                                    let desired = format_canonical_filename(
                                        &doc,
                                        &cfg.filename_template,
                                        ext,
                                    );
                                    let refined = resolve_collision_safe_path(
                                        &library_dir,
                                        &desired,
                                        Some(&current),
                                    );
                                    if refined != current
                                        && copy_or_move_file(&current, &refined, ImportMode::Move)
                                            .is_ok()
                                    {
                                        for f in &mut doc.files {
                                            if f.path == current {
                                                f.path = refined.clone();
                                            }
                                        }
                                        doc.file_path = refined.clone();
                                        if let Some(name) =
                                            refined.file_name().and_then(|s| s.to_str())
                                        {
                                            doc.file_name = name.to_string();
                                        }
                                    }
                                }
                                if doc.doi.is_none() {
                                    doc.processing_status = mouse_core::ProcessingStatus::Enriched;
                                    batch_enriched_ids.insert(doc_id.clone());
                                    summary.enriched += 1;
                                    emit_event(
                                        opts.json_mode,
                                        &ProgressEvent {
                                            stage: "enriched".into(),
                                            file: Some(current.display().to_string()),
                                            dest: Some(doc.file_path.display().to_string()),
                                            doc_id: Some(doc_id.clone()),
                                            title: Some(doc.title.clone()),
                                            message: Some("Batch-resolved via arXiv".into()),
                                        },
                                    );
                                }
                                let _ = database.upsert_document(&doc);
                            }
                        }
                    }
                }
            }
        }

        for doc_id in &newly_added_ids {
            if batch_enriched_ids.contains(doc_id) {
                continue;
            }
            let _ =
                crate::run_enrich_step(database, engine, true, false, Some(1), Some(doc_id)).await;
            merge_matching_metadata_only(database, doc_id);

            // Refine filename in place if enrichment recovered better metadata (preserving doc_id).
            if opts.rename {
                if let Ok(Some(mut doc)) = database.get_document(doc_id) {
                    let current = doc.file_path.clone();
                    let ext = current
                        .extension()
                        .and_then(|s| s.to_str())
                        .unwrap_or("pdf");
                    let desired = format_canonical_filename(&doc, &cfg.filename_template, ext);
                    let refined =
                        resolve_collision_safe_path(&library_dir, &desired, Some(&current));
                    if refined != current
                        && current.exists()
                        && copy_or_move_file(&current, &refined, ImportMode::Move).is_ok()
                    {
                        for f in &mut doc.files {
                            if f.path == current {
                                f.path = refined.clone();
                            }
                        }
                        doc.file_path = refined.clone();
                        if let Some(name) = refined.file_name().and_then(|s| s.to_str()) {
                            doc.file_name = name.to_string();
                        }
                        let _ = database.upsert_document(&doc);
                    }

                    summary.enriched += 1;
                    emit_event(
                        opts.json_mode,
                        &ProgressEvent {
                            stage: "enriched".into(),
                            file: Some(current.display().to_string()),
                            dest: Some(doc.file_path.display().to_string()),
                            doc_id: Some(doc_id.clone()),
                            title: Some(doc.title),
                            message: None,
                        },
                    );
                }
            } else if let Ok(Some(doc)) = database.get_document(doc_id) {
                summary.enriched += 1;
                emit_event(
                    opts.json_mode,
                    &ProgressEvent {
                        stage: "enriched".into(),
                        file: Some(doc.file_path.display().to_string()),
                        dest: Some(doc.file_path.display().to_string()),
                        doc_id: Some(doc_id.clone()),
                        title: Some(doc.title),
                        message: None,
                    },
                );
            }
        }

        // Run embeddings for newly added docs (only when enabled and an embedding provider is configured).
        if opts.embed && engine.embedding_provider_name().is_some() {
            let embedded_any = crate::run_embed_step(
                database,
                engine,
                2,
                None,
                false,
                Some(newly_added_ids.len()),
                None,
            )
            .await
            .unwrap_or(false);

            if embedded_any {
                for doc_id in &newly_added_ids {
                    if let Ok(Some(doc)) = database.get_document(doc_id) {
                        summary.embedded += 1;
                        emit_event(
                            opts.json_mode,
                            &ProgressEvent {
                                stage: "embedded".into(),
                                file: None,
                                dest: Some(doc.file_path.display().to_string()),
                                doc_id: Some(doc_id.clone()),
                                title: Some(doc.title),
                                message: None,
                            },
                        );
                    }
                }

                // Debounced: re-project the 2D topic map once for the whole batch.
                if crate::run_project_step(database, 1, false).await.is_ok() {
                    emit_event(
                        opts.json_mode,
                        &ProgressEvent {
                            stage: "map_updated".into(),
                            file: None,
                            dest: None,
                            doc_id: None,
                            title: None,
                            message: Some("Topic map updated for batch".into()),
                        },
                    );
                }
            }
        }
    }

    Ok(summary)
}

/// Renames a managed document file on disk to match its canonical metadata filename.
///
/// Only touches files located inside `cfg.resolved_library_dir()` so external folders
/// (e.g. `~/Articles`) are never modified. Updates `doc.file_path`, `doc.file_name`,
/// matching `doc.files` entries, and persists the change to `database`.
pub fn rename_doc_to_canonical_if_managed(
    doc: &mut mouse_core::Document,
    cfg: &MouseConfig,
    database: &Database,
) -> Option<PathBuf> {
    let current = doc.file_path.clone();
    if !current.exists() {
        return None;
    }

    let library_dir = cfg.resolved_library_dir();
    let in_library = match (
        std::fs::canonicalize(&current),
        std::fs::canonicalize(&library_dir),
    ) {
        (Ok(cur_c), Ok(lib_c)) => cur_c.starts_with(&lib_c),
        _ => current.starts_with(&library_dir),
    };
    if !in_library {
        return None;
    }

    let ext = current
        .extension()
        .and_then(|s| s.to_str())
        .unwrap_or("pdf");
    let desired = format_canonical_filename(doc, &cfg.filename_template, ext);
    let target_dir = current.parent().unwrap_or(&library_dir);
    let refined = resolve_collision_safe_path(target_dir, &desired, Some(&current));
    if refined == current {
        return None;
    }

    if copy_or_move_file(&current, &refined, ImportMode::Move).is_err() {
        return None;
    }

    for f in &mut doc.files {
        if f.path == current {
            f.path = refined.clone();
        }
    }
    doc.file_path = refined.clone();
    if let Some(name) = refined.file_name().and_then(|s| s.to_str()) {
        doc.file_name = name.to_string();
    }
    if let Err(e) = database.upsert_document(doc) {
        tracing::warn!(
            "Failed to persist renamed path {:?} for doc {}: {e}",
            refined,
            doc.id
        );
    }
    Some(refined)
}

/// Watches `cfg.inbox_dir` for new PDF/DjVu files, moving and renaming them into `cfg.library_dir`.
pub async fn watch_inbox(
    cfg: &MouseConfig,
    database: &Database,
    engine: &Arc<MetadataEngine>,
    once: bool,
    interval_secs: u64,
    json_mode: bool,
) -> Result<(), Box<dyn std::error::Error>> {
    cfg.ensure_dirs()?;
    let inbox_dir = cfg.resolved_inbox_dir();
    let opts = ImportOptions {
        mode: ImportMode::Move,
        rename: true,
        enrich: cfg.auto_enrich,
        embed: cfg.auto_embed,
        json_mode,
        from_inbox: true,
    };

    // Track files already seen and left in Inbox (e.g. duplicates / needs_review)
    // so we don't spam events every poll tick.
    let mut skipped_seen: std::collections::HashSet<PathBuf> = std::collections::HashSet::new();

    loop {
        let candidates: Vec<PathBuf> =
            discover_document_files(std::slice::from_ref(&inbox_dir), true)
                .into_iter()
                .filter(|p| !skipped_seen.contains(p))
                .collect();

        if !candidates.is_empty() {
            let before = candidates.clone();
            let _ = import_files(&candidates, cfg, database, engine, &opts).await?;
            for p in before {
                if p.exists() {
                    skipped_seen.insert(p);
                }
            }
        }

        if once {
            break;
        }
        tokio::time::sleep(Duration::from_secs(interval_secs.max(1))).await;
    }

    Ok(())
}

/// Options controlling `import_bibtex_file`.
pub struct BibtexPipelineOptions {
    pub groups_as_tags: bool,
    pub dry_run: bool,
    pub json_mode: bool,
}

/// Summary returned from importing metadata-only entries from a BibTeX `.bib` file.
#[derive(Debug, Default)]
pub struct BibtexImportSummary {
    pub scan_stats: mouse_core::bibtex_import::BibtexScanStats,
    pub added: usize,
    pub duplicates: usize,
    pub failed: usize,
}

/// Imports metadata-only entries (those without an existing local PDF) from a `.bib` file into Mouse.
pub fn import_bibtex_file(
    bib_path: &Path,
    database: &Database,
    opts: &BibtexPipelineOptions,
) -> Result<BibtexImportSummary, Box<dyn std::error::Error>> {
    let expanded = expand_tilde(bib_path);
    let read_opts = mouse_core::bibtex_import::BibtexImportOptions {
        include_groups_as_tags: opts.groups_as_tags,
    };
    let (records, scan_stats) = mouse_core::bibtex_import::read_bibtex_file(&expanded, &read_opts)?;

    let mut summary = BibtexImportSummary {
        scan_stats,
        ..Default::default()
    };

    if records.is_empty() {
        return Ok(summary);
    }

    let existing_docs = database.get_all_documents().unwrap_or_default();

    for rec in &records {
        emit_event(
            opts.json_mode,
            &ProgressEvent {
                stage: "queued".into(),
                file: None,
                dest: None,
                doc_id: Some(rec.document.id.clone()),
                title: Some(rec.document.title.clone()),
                message: None,
            },
        );
    }

    for rec in records {
        let doc = rec.document;
        let is_dup = existing_docs
            .iter()
            .any(|existing| existing.id == doc.id || existing.is_same_article(&doc));

        if is_dup {
            summary.duplicates += 1;
            emit_event(
                opts.json_mode,
                &ProgressEvent {
                    stage: "duplicate".into(),
                    file: None,
                    dest: None,
                    doc_id: Some(doc.id),
                    title: Some(doc.title),
                    message: Some("Already in Mouse library".into()),
                },
            );
            continue;
        }

        if !opts.dry_run {
            if let Err(e) = database.upsert_document(&doc) {
                summary.failed += 1;
                emit_event(
                    opts.json_mode,
                    &ProgressEvent {
                        stage: "needs_review".into(),
                        file: None,
                        dest: None,
                        doc_id: Some(doc.id),
                        title: Some(doc.title),
                        message: Some(format!("Failed to save document: {e}")),
                    },
                );
                continue;
            }
        }

        summary.added += 1;
        emit_event(
            opts.json_mode,
            &ProgressEvent {
                stage: "enriched".into(),
                file: None,
                dest: None,
                doc_id: Some(doc.id),
                title: Some(doc.title),
                message: Some(if opts.dry_run {
                    "Would import metadata-only entry".into()
                } else {
                    "Imported metadata-only entry".into()
                }),
            },
        );
    }

    Ok(summary)
}

#[cfg(test)]
mod tests {
    use super::*;
    use mouse_core::test_utils::{mock_author, mock_document, mock_file};

    #[test]
    fn test_rename_doc_to_canonical_only_inside_library_dir() {
        let base =
            std::env::temp_dir().join(format!("mouse_cli_rename_test_{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&base);
        let lib_dir = base.join("Mouseion");
        let ext_dir = base.join("Articles");
        std::fs::create_dir_all(&lib_dir).unwrap();
        std::fs::create_dir_all(&ext_dir).unwrap();

        let cfg = MouseConfig {
            library_dir: lib_dir.to_string_lossy().to_string(),
            inbox_dir: lib_dir.join("Inbox").to_string_lossy().to_string(),
            filename_template: "{author} - {year} - {title}".to_string(),
            auto_enrich: true,
            auto_embed: false,
            watch_inbox: true,
            ..MouseConfig::default()
        };
        let db = Database::open_in_memory().unwrap();

        // Managed file inside library_dir gets renamed and DB updated.
        let managed_src = lib_dir.join("VOL - 2001 - A SIMPLE THEORY.pdf");
        std::fs::write(&managed_src, b"pdf-a").unwrap();
        let mut managed_doc = mock_document("doc_in", "A simple theory for seismic diffractions");
        managed_doc.file_path = managed_src.clone();
        managed_doc.file_name = "VOL - 2001 - A SIMPLE THEORY.pdf".to_string();
        managed_doc.files = vec![mock_file(
            managed_src.clone(),
            mouse_core::FileRole::Canonical,
            5,
        )];
        managed_doc.year = Some(1970);
        managed_doc.authors = vec![mock_author("A. W.", "Trorey")];
        db.upsert_document(&managed_doc).unwrap();

        let renamed = rename_doc_to_canonical_if_managed(&mut managed_doc, &cfg, &db);
        let expected_name = "Trorey - 1970 - A simple theory for seismic diffractions.pdf";
        assert_eq!(
            renamed
                .as_deref()
                .and_then(|p| p.file_name())
                .and_then(|s| s.to_str()),
            Some(expected_name)
        );
        assert!(!managed_src.exists());
        assert!(lib_dir.join(expected_name).exists());
        let saved = db.get_document("doc_in").unwrap().unwrap();
        assert_eq!(saved.file_name, expected_name);
        assert_eq!(saved.file_path, lib_dir.join(expected_name));
        assert_eq!(saved.files[0].path, lib_dir.join(expected_name));

        // External file outside library_dir is never touched.
        let ext_src = ext_dir.join("Untouched.pdf");
        std::fs::write(&ext_src, b"pdf-b").unwrap();
        let mut ext_doc = mock_document("doc_out", "Clean Title");
        ext_doc.file_path = ext_src.clone();
        ext_doc.file_name = "Untouched.pdf".to_string();
        ext_doc.year = Some(2020);
        ext_doc.authors = vec![mock_author("Jane", "Doe")];
        db.upsert_document(&ext_doc).unwrap();

        assert!(rename_doc_to_canonical_if_managed(&mut ext_doc, &cfg, &db).is_none());
        assert!(ext_src.exists());

        let _ = std::fs::remove_dir_all(&base);
    }

    #[test]
    fn test_merge_matching_metadata_only_preserves_earliest_created_at() {
        let db = Database::open_in_memory().unwrap();

        let mut meta = mock_document(
            "meta_1",
            "Linearized inversion: a significant step beyond pre-stack migration",
        );
        meta.file_path = PathBuf::new();
        meta.file_name.clear();
        meta.files.clear();
        meta.doi = Some("10.1111/j.1365-246x.1989.tb01700.x".to_string());
        meta.year = Some(1989);
        meta.journal = Some("Geophysical Journal International".to_string());
        meta.volume = Some("99".to_string());
        meta.pages = Some("435-445".to_string());
        meta.document_type = mouse_core::DocumentType::JournalArticle;
        meta.tags = vec!["kept-tag".to_string()];
        db.upsert_document(&meta).unwrap();
        db.set_created_at("meta_1", "2026-12-26 02:21:30").unwrap();

        let mut pdf = mock_document(
            "pdf_1",
            "Linearized inversion: a significant step beyond pre-stack migration",
        );
        pdf.file_path = PathBuf::from("/tmp/bourgeois_1989.pdf");
        pdf.file_name = "bourgeois_1989.pdf".to_string();
        pdf.files = vec![mock_file(
            pdf.file_path.clone(),
            mouse_core::FileRole::Canonical,
            4057939,
        )];
        pdf.doi = Some("10.1111/j.1365-246x.1989.tb01700.x".to_string());
        pdf.year = Some(1989);
        pdf.journal = None;
        pdf.volume = None;
        pdf.pages = None;
        pdf.document_type = mouse_core::DocumentType::Book;
        db.upsert_document(&pdf).unwrap();
        db.set_created_at("pdf_1", "2026-12-26 08:02:03").unwrap();

        let merged = merge_matching_metadata_only(&db, "pdf_1");
        assert_eq!(merged, 1);
        assert!(db.get_document("meta_1").unwrap().is_none());

        let saved = db.get_document("pdf_1").unwrap().unwrap();
        assert_eq!(saved.created_at.as_deref(), Some("2026-12-26 02:21:30"));
        assert_eq!(
            saved.journal.as_deref(),
            Some("Geophysical Journal International")
        );
        assert_eq!(saved.volume.as_deref(), Some("99"));
        assert_eq!(saved.pages.as_deref(), Some("435-445"));
        assert_eq!(
            saved.document_type,
            mouse_core::DocumentType::JournalArticle
        );
        assert!(saved.tags.iter().any(|t| t == "kept-tag"));
    }
}
