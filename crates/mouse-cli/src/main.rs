mod cited_by;
mod import_pipeline;
mod label_links;

use clap::{Parser, Subcommand, ValueEnum};
use colored::*;
use indicatif::{ProgressBar, ProgressState, ProgressStyle};
use mouse_core::{
    estimate_reference_count, expand_tilde, extract_references_snippet_from_text, is_djvu_path,
    is_supported_document_path, locate_bibliography_for_doc, smart_extract_local, Database,
    Document, DocumentType, FileRole, FulltextFormat, MetadataEngine,
};
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::time::Instant;
use walkdir::WalkDir;

#[derive(Parser)]
#[command(name = "mouse")]
#[command(author = "Mouse Contributors")]
#[command(version)]
#[command(
    about = "🐭 Mouse: AI-first research paper manager & ingestion pipeline",
    long_about = "High-performance CLI for ingesting paper folders or files (PDF and DjVu), extracting metadata directly from document contents, querying CrossRef/arXiv APIs, extracting fulltext, and generating vector embeddings."
)]
struct Cli {
    /// OpenRouter API key to use for LLM extraction, web search, and embeddings (overrides env/.env)
    #[arg(long, global = true, value_name = "KEY")]
    openrouter_key: Option<String>,

    /// Force LLM/embedding provider ("openrouter", "gemini", or "auto")
    #[arg(long, global = true, value_name = "PROVIDER")]
    provider: Option<String>,

    #[command(subcommand)]
    command: Commands,
}

#[derive(Subcommand)]
enum Commands {
    /// Ingest a folder or file of PDF/DjVu papers into the database
    Ingest {
        /// Path to directory or PDF/DjVu file (supports ~ expansion)
        path: PathBuf,

        /// Run the complete downstream pipeline (local fulltext, online + Gemini enrichment, arXiv .tex, references, embeddings, and 2D projections)
        #[arg(short, long)]
        all: bool,

        /// Force re-ingesting even if document already exists in DB
        #[arg(short, long)]
        force: bool,

        /// Maximum number of documents to ingest
        #[arg(short, long)]
        limit: Option<usize>,

        /// Custom path to SQLite database (default: ~/.mouse/mouse.db)
        #[arg(long)]
        db: Option<PathBuf>,
    },

    /// Query CrossRef, OpenAlex, Semantic Scholar, and arXiv APIs for authoritative metadata, venues, and references
    Enrich {
        /// Also run Gemini LLM extraction on documents without resolved identifiers
        #[arg(long)]
        gemini: bool,

        /// Also run Smart Reference Extraction on documents missing references
        #[arg(long)]
        references: bool,

        /// Force re-enrichment even if already enriched
        #[arg(short, long)]
        force: bool,

        /// Maximum number of documents to process
        #[arg(short, long)]
        limit: Option<usize>,

        /// Optional specific document ID or search substring to enrich
        #[arg(short, long)]
        id: Option<String>,

        /// Custom path to SQLite database (default: ~/.mouse/mouse.db)
        #[arg(long)]
        db: Option<PathBuf>,
    },

    /// Extract, audit, and repair references using arXiv .bbl/.bib, Smart Reference Locator, and Gemini LLM/Vision OCR
    References {
        /// Force replacing existing references even if new extraction has fewer items
        #[arg(short, long)]
        force: bool,

        /// Reparse existing unstructured citations to recover missing structured titles, authors, and resolve edges
        #[arg(long)]
        reparse: bool,

        /// Target a specific document by exact ID or case-insensitive title/filename/DOI/arXiv substring
        #[arg(short, long)]
        id: Option<String>,

        /// Target publications whose current reference count is <= N
        #[arg(long)]
        max_refs: Option<usize>,

        /// Audit and target publications likely missing references (0 refs with bibliography, <50% of estimated refs, or unparsed arXiv source)
        #[arg(long)]
        under_extracted: bool,

        /// Only use free arXiv .bbl/.bib/.tex extraction (no Gemini API calls)
        #[arg(long)]
        arxiv_only: bool,

        /// Backfill missing `abstract_text` (and `global_citations`) on external DOI references via OpenAlex batch lookups
        #[arg(long)]
        hydrate_abstracts: bool,

        /// With `--hydrate-abstracts`, use Semantic Scholar `/paper/batch` (500 DOIs/POST) instead of OpenAlex
        #[arg(long)]
        s2_only: bool,

        /// Resumable OpenAlex `title.search` pass to resolve missing DOIs (and abstracts) on external references
        #[arg(long)]
        resolve_dois: bool,

        /// Minimum publication year filter for `--resolve-dois`
        #[arg(long)]
        min_year: Option<i32>,

        /// Free single-record OpenAlex `referenced_works` expansion from library papers with DOIs
        #[arg(long)]
        expand_graph: bool,

        /// Include books and presentations in batch sweeps (skipped by default)
        #[arg(long)]
        include_books: bool,

        /// Retry publications currently tagged `no_references_found`
        #[arg(long)]
        retry_no_refs: bool,

        /// Preview matching publications without modifying the database or making API calls
        #[arg(long)]
        dry_run: bool,

        /// Maximum number of documents to process
        #[arg(short, long)]
        limit: Option<usize>,

        /// Custom path to SQLite database (default: ~/.mouse/mouse.db)
        #[arg(long)]
        db: Option<PathBuf>,
    },

    /// Extract metadata & references using Gemini Flash LLM (and resolve any discovered DOIs/arXiv IDs)
    Gemini {
        /// Force re-extracting with Gemini even if already enriched
        #[arg(short, long)]
        force: bool,

        /// Maximum number of documents to process
        #[arg(short, long)]
        limit: Option<usize>,

        /// Optional specific document ID or search substring to extract with Gemini
        #[arg(short, long)]
        id: Option<String>,

        /// Custom path to SQLite database (default: ~/.mouse/mouse.db)
        #[arg(long)]
        db: Option<PathBuf>,
    },

    /// Extract fulltext content (local pdftotext/djvutxt, arXiv .tex source, and/or Mathpix OCR)
    Fulltext {
        /// Run only local fulltext extraction (pdftotext / djvutxt)
        #[arg(long)]
        local: bool,

        /// Run only arXiv LaTeX (.tex) source download & replacement
        #[arg(long)]
        arxiv: bool,

        /// Run Mathpix OCR API v3 (.mmd decompilation) for non-arXiv journal/conference PDFs, prioritized by citations
        #[arg(long)]
        mathpix: bool,

        /// Preview Mathpix backfill queue and estimated page counts without uploading
        #[arg(long)]
        dry_run: bool,

        /// Maximum Mathpix pages to spend in this run (in addition to monthly quota)
        #[arg(long)]
        max_pages: Option<u64>,

        /// Include non-journal/conference PDFs (books, theses, reports) in Mathpix backfill
        #[arg(long)]
        include_all: bool,

        /// Target a specific document ID or title substring (Mathpix)
        #[arg(short, long)]
        id: Option<String>,

        /// Force re-extraction even if fulltext already exists
        #[arg(short, long)]
        force: bool,

        /// Maximum number of documents to process
        #[arg(short, long)]
        limit: Option<usize>,

        /// Custom path to SQLite database (default: ~/.mouse/mouse.db)
        #[arg(long)]
        db: Option<PathBuf>,
    },

    /// Generate 768-dimensional Google gemini-embedding-2 embeddings (8k context, multi-chunk, non-averaged) in SQLite
    Embed {
        /// Concurrent document workers (default: 4)
        #[arg(long, default_value_t = 4)]
        concurrency: usize,

        /// Chunks per batchEmbedContents API call (default: 16)
        #[arg(long)]
        batch_size: Option<usize>,

        /// Force re-generating embeddings even if already generated
        #[arg(short, long)]
        force: bool,

        /// Maximum number of documents to process
        #[arg(short, long)]
        limit: Option<usize>,

        /// Optional specific document ID or title substring to embed
        #[arg(short, long)]
        id: Option<String>,

        /// Custom path to SQLite database (default: ~/.mouse/mouse.db)
        #[arg(long)]
        db: Option<PathBuf>,
    },

    /// Recompute 2D FIt-SNE projections and semantic clusters using pure Rust (gemini-embedding-2, 768-d)
    Project {
        /// Minimum in-degree for external reference citations (default: 1 for ALL references)
        #[arg(long, default_value_t = 1)]
        min_citations: usize,

        /// Custom path to SQLite database (default: ~/.mouse/mouse.db)
        #[arg(long)]
        db: Option<PathBuf>,
    },

    /// Display library statistics and pipeline progress
    Status {
        /// Custom path to SQLite database (default: ~/.mouse/mouse.db)
        #[arg(long)]
        db: Option<PathBuf>,
    },

    /// Start the MCP server over stdio for AI agents
    Mcp {
        /// Custom path to SQLite database (default: ~/.mouse/mouse.db)
        #[arg(long)]
        db: Option<PathBuf>,

        /// Open the database in strictly read-only mode (disables `add_paper` and `update_paper_metadata`)
        #[arg(long)]
        read_only: bool,
    },

    /// Look up metadata for a single DOI or ISBN (CrossRef, OpenAlex, Semantic Scholar, Open Library, Google Books)
    Lookup {
        /// DOI, https://doi.org/... URL, or ISBN-10/ISBN-13 to look up
        query: String,

        /// Force ISBN lookup mode (auto-detected when omitted)
        #[arg(long)]
        isbn: bool,

        /// Fall back to Gemini with Google Search Grounding when scholarly APIs return 404 (DOI mode)
        #[arg(long)]
        gemini: bool,

        /// Output resolved metadata as JSON
        #[arg(long)]
        json: bool,

        /// Save the resolved record into the database as a metadata-only entry (no PDF required)
        #[arg(long)]
        add: bool,

        /// Emit JSON-lines progress events (used by the desktop Activity drawer)
        #[arg(long)]
        progress_json: bool,

        /// Custom path to SQLite database (default: ~/.mouse/mouse.db)
        #[arg(long)]
        db: Option<PathBuf>,
    },

    /// List papers citing one paper, from OpenAlex (does not touch the database)
    CitedBy {
        /// DOI, OpenAlex ID (W...) or title of the cited paper
        query: String,

        /// Title to search for when OpenAlex does not know the DOI
        #[arg(long, default_value = "")]
        title: String,

        /// Last name of the first author, to confirm a title match
        #[arg(long, default_value = "")]
        author: String,

        /// Maximum number of papers, most cited first (at most 200)
        #[arg(short, long, default_value_t = 200)]
        limit: usize,

        /// Output the papers as JSON
        #[arg(long)]
        json: bool,
    },

    /// Label citation links with a text model: what the later paper did with the earlier one.
    /// Reads the links as JSON from stdin, prints one JSON line per link, never writes the database
    LabelLinks {
        /// Text model to ask, by the provider's name for it (see also --provider)
        #[arg(long)]
        model: Option<String>,

        /// Only tell which links have text to read; sends nothing
        #[arg(long)]
        check: bool,

        /// Path to SQLite database (default: ~/.mouse/mouse.db)
        #[arg(long)]
        db: Option<PathBuf>,
    },

    /// Import one or more PDF/DjVu files or folders into the managed library (copies by default)
    Import {
        /// One or more files or folders to import (supports ~ expansion)
        #[arg(required = true)]
        paths: Vec<PathBuf>,

        /// Transfer mode: copy (default for explicit imports) or move
        #[arg(long, value_enum, default_value_t = CliImportMode::Copy)]
        mode: CliImportMode,

        /// Rename imported files using the configured filename template
        #[arg(long, default_value_t = true)]
        rename: bool,

        /// Skip automatic online enrichment
        #[arg(long)]
        no_enrich: bool,

        /// Skip automatic embedding generation and topic map projection
        #[arg(long)]
        no_embed: bool,

        /// Emit JSON-lines progress events (queued, added, enriched, embedded, duplicate, needs_review)
        #[arg(long)]
        progress_json: bool,

        /// Custom path to SQLite database (default: ~/.mouse/mouse.db)
        #[arg(long)]
        db: Option<PathBuf>,
    },

    /// Import metadata-only documents (without existing PDFs) from a BibTeX (.bib) file
    #[command(name = "import-bibtex")]
    ImportBibtex {
        /// Path to the .bib file
        bib_file: PathBuf,

        /// Import BibTeX groups as tags on each document
        #[arg(long)]
        groups_as_tags: bool,

        /// Preview what would be imported without modifying the Mouse database
        #[arg(long)]
        dry_run: bool,

        /// Emit JSON-lines progress events (used by the desktop Activity drawer)
        #[arg(long)]
        progress_json: bool,

        /// Custom path to SQLite database (default: ~/.mouse/mouse.db)
        #[arg(long)]
        db: Option<PathBuf>,
    },

    /// Download arXiv PDF and LaTeX (.tex) source for an existing library document
    #[command(name = "fetch-arxiv")]
    FetchArxiv {
        /// Document ID in the library database
        id: String,

        /// Skip downloading the PDF (fetch only .tex source)
        #[arg(long)]
        tex_only: bool,

        /// Re-download even if a local PDF or .tex source already exists
        #[arg(short, long)]
        force: bool,

        /// Emit JSON-lines progress events (used by the desktop Activity drawer)
        #[arg(long)]
        progress_json: bool,

        /// Custom path to SQLite database (default: ~/.mouse/mouse.db)
        #[arg(long)]
        db: Option<PathBuf>,
    },

    /// Watch the configured Inbox folder and move/rename incoming papers into the library
    Watch {
        /// Run a single sweep of the Inbox folder and exit
        #[arg(long)]
        once: bool,

        /// Polling interval in seconds (default: 2)
        #[arg(long, default_value_t = 2)]
        interval_secs: u64,

        /// Emit JSON-lines progress events
        #[arg(long)]
        progress_json: bool,

        /// Custom path to SQLite database (default: ~/.mouse/mouse.db)
        #[arg(long)]
        db: Option<PathBuf>,
    },

    /// View or update ~/.mouse/config.json (library folder, Inbox folder, naming template)
    Config {
        /// Create ~/.mouse/config.json with defaults and ensure folders exist
        #[arg(long)]
        init: bool,

        /// Set library directory (e.g. ~/Mouseion)
        #[arg(long)]
        library_dir: Option<String>,

        /// Set watched Inbox directory (e.g. ~/Mouseion/Inbox)
        #[arg(long)]
        inbox_dir: Option<String>,

        /// Set filename template (supports {author}, {year}, {title})
        #[arg(long)]
        template: Option<String>,

        /// Enable or disable automatic enrichment on import/watch
        #[arg(long)]
        auto_enrich: Option<bool>,

        /// Enable or disable automatic embeddings and topic map projection on import/watch
        #[arg(long)]
        auto_embed: Option<bool>,

        /// Enable or disable automatic Inbox watching while the desktop app is open
        #[arg(long)]
        watch_inbox: Option<bool>,
    },
}

#[derive(Debug, Clone, Copy, ValueEnum)]
enum CliImportMode {
    Copy,
    Move,
}

fn open_db(custom_path: Option<&Path>) -> Result<Database, Box<dyn std::error::Error>> {
    if let Some(p) = custom_path {
        let expanded = expand_tilde(p);
        Ok(Database::open(expanded)?)
    } else {
        Ok(Database::open_default()?)
    }
}

fn progress_bar_style() -> ProgressStyle {
    ProgressStyle::default_bar()
        .template("{spinner:.green} [{elapsed_precise}] [{bar:38.cyan/blue}] {pos}/{len} ({percent}%) {rate} ETA: {eta}\n  {wide_msg:.dim}")
        .unwrap()
        .with_key("rate", |state: &ProgressState, w: &mut dyn std::fmt::Write| {
            let _ = write!(w, "{:.1}/s", state.per_sec());
        })
        .progress_chars("━╸─")
}

fn truncate_msg(s: &str, max_len: usize) -> String {
    if s.chars().count() <= max_len {
        s.to_string()
    } else {
        let truncated: String = s.chars().take(max_len.saturating_sub(1)).collect();
        format!("{truncated}…")
    }
}

#[tokio::main]
async fn main() -> Result<(), Box<dyn std::error::Error>> {
    let cli = Cli::parse();

    if let Some(ref raw_key) = cli.openrouter_key {
        let key = raw_key.trim();
        if !key.is_empty() {
            std::env::set_var("OPENROUTER_API_KEY", key);
            if cli.provider.is_none() {
                std::env::set_var("MOUSE_LLM_PROVIDER", "openrouter");
            }
        }
    }

    if let Some(ref raw_prov) = cli.provider {
        let lower = raw_prov.trim().to_ascii_lowercase();
        match lower.as_str() {
            "auto" => std::env::remove_var("MOUSE_LLM_PROVIDER"),
            "openrouter" | "gemini" => std::env::set_var("MOUSE_LLM_PROVIDER", lower),
            _ => {
                eprintln!(
                    "{} Invalid --provider '{}': expected 'openrouter', 'gemini', or 'auto'",
                    "Error:".red().bold(),
                    raw_prov
                );
                std::process::exit(2);
            }
        }
    }

    match cli.command {
        Commands::Ingest {
            path,
            all,
            force,
            limit,
            db,
        } => {
            let expanded_path = expand_tilde(&path);
            if !expanded_path.exists() {
                eprintln!(
                    "{} Path does not exist: {}",
                    "Error:".red().bold(),
                    expanded_path.display()
                );
                std::process::exit(1);
            }

            println!(
                "{} Ingesting documents from: {}",
                "🐭 Mouse:".cyan().bold(),
                expanded_path.display().to_string().bold()
            );

            let database = open_db(db.as_deref())?;
            let engine = Arc::new(MetadataEngine::new(database.clone()));

            // Step 1: Discover supported document files (PDF & DjVu)
            print!("{} Scanning for PDF/DjVu files...", "→".blue().bold());
            let mut doc_files = Vec::new();
            if expanded_path.is_file() {
                if is_supported_document_path(&expanded_path) {
                    doc_files.push(expanded_path.clone());
                }
            } else {
                for entry in WalkDir::new(&expanded_path)
                    .follow_links(true)
                    .into_iter()
                    .flatten()
                {
                    let p = entry.path();
                    if p.is_file() && is_supported_document_path(p) {
                        doc_files.push(p.to_path_buf());
                    }
                }
            }
            let djvu_count = doc_files.iter().filter(|p| is_djvu_path(p)).count();
            let pdf_count = doc_files.len() - djvu_count;
            if djvu_count > 0 {
                println!(
                    " found {} documents ({} PDF, {} DjVu).",
                    doc_files.len().to_string().green().bold(),
                    pdf_count,
                    djvu_count
                );
            } else {
                println!(
                    " found {} documents.",
                    doc_files.len().to_string().green().bold()
                );
            }

            if doc_files.is_empty() {
                println!(
                    "{}",
                    "No supported document files (PDF/DjVu) found to ingest.".yellow()
                );
                return Ok(());
            }

            if let Some(lim) = limit {
                doc_files.truncate(lim);
                println!(
                    "Limiting ingestion to {} documents.",
                    lim.to_string().cyan()
                );
            }

            // Step 2: Check which documents need ingestion (Progress Bar 1)
            let start = Instant::now();
            let total = doc_files.len();
            let check_pb = ProgressBar::new(total as u64);
            check_pb.set_style(progress_bar_style());

            let mut skipped_count = 0;
            let mut pending_files: Vec<(PathBuf, String)> = Vec::new();

            for file in doc_files {
                let stem = file
                    .file_stem()
                    .map(|s| s.to_string_lossy().to_string())
                    .unwrap_or_default();
                check_pb.set_message(format!("Checking: {stem}"));

                let canonical_file = std::fs::canonicalize(&file).unwrap_or_else(|_| file.clone());
                let path_hash = mouse_core::compute_path_hash(&canonical_file);
                let doc_id = format!("{:016x}", path_hash);

                if !force
                    && matches!(
                        database.has_ingested_metadata_at_path(&doc_id, &file),
                        Ok(Some(true))
                    )
                {
                    skipped_count += 1;
                } else {
                    pending_files.push((file, doc_id));
                }
                check_pb.inc(1);
            }

            check_pb.finish_and_clear();
            println!(
                "{} Checked {} documents ({} already in DB, {} to ingest)",
                "✓".green().bold(),
                total,
                skipped_count.to_string().dimmed(),
                pending_files.len().to_string().cyan().bold()
            );

            // Step 3: Ingest new/incomplete documents (Progress Bar 2)
            let mut ingested_count = 0;
            let mut corrupted_count = 0;
            if !pending_files.is_empty() {
                let pb = ProgressBar::new(pending_files.len() as u64);
                pb.set_style(progress_bar_style());

                for (file, doc_id) in pending_files {
                    let stem = file
                        .file_stem()
                        .map(|s| s.to_string_lossy().to_string())
                        .unwrap_or_default();
                    pb.set_message(stem);

                    let mut existing = database.get_document(&doc_id).ok().flatten();
                    let parsed = if existing
                        .as_ref()
                        .is_some_and(|doc| !force && doc.is_locally_ingested())
                    {
                        None
                    } else {
                        let candidate = smart_extract_local(&file);
                        if existing.is_none() {
                            existing = database.find_same_article(&candidate).ok().flatten();
                        }
                        Some(candidate)
                    };

                    if let Some(mut existing_doc) = existing {
                        if existing_doc.file_path != file {
                            if !force
                                && (existing_doc.files.iter().any(|f| f.path == file)
                                    || existing_doc.duplicate_paths.iter().any(|p| p == &file))
                            {
                                skipped_count += 1;
                                pb.inc(1);
                                continue;
                            }

                            let incoming_bytes = std::fs::read(&file).ok();
                            let is_byte_dup = incoming_bytes.as_ref().is_some_and(|bytes| {
                                std::iter::once(&existing_doc.file_path)
                                    .chain(existing_doc.files.iter().map(|f| &f.path))
                                    .any(|p| std::fs::read(p).ok().as_ref() == Some(bytes))
                            });

                            let is_text_dup = if is_byte_dup {
                                true
                            } else if let Some(existing_text) = existing_doc
                                .pdftotext_content
                                .as_deref()
                                .or(existing_doc.fulltext_content.as_deref())
                            {
                                mouse_core::metadata_engine::extract_fulltext(&file)
                                    .0
                                    .as_deref()
                                    .is_some_and(|t| {
                                        mouse_core::model::is_near_identical_text(existing_text, t)
                                    })
                            } else {
                                false
                            };

                            if is_byte_dup || is_text_dup {
                                if !existing_doc.duplicate_paths.iter().any(|p| p == &file) {
                                    existing_doc.duplicate_paths.push(file.clone());
                                    let _ = database.upsert_document(&existing_doc);
                                }
                                println!(
                                    "{} Skipped duplicate copy {} of \"{}\"",
                                    "≡".dimmed(),
                                    file.display(),
                                    existing_doc.title
                                );
                                skipped_count += 1;
                                pb.inc(1);
                                continue;
                            }

                            // Genuinely distinct version: determine role and attach visibly.
                            let (header_text, _) =
                                mouse_core::metadata_engine::extract_pdf_header_text(&file);
                            let header_low = header_text.to_lowercase();
                            let is_supp = header_low.contains("supporting information")
                                || header_low.contains("supplementary material")
                                || header_low.contains("supplementary information");
                            let is_preprint = !is_supp
                                && (parsed.as_ref().is_some_and(|p| p.is_preprint())
                                    || mouse_core::model::is_preprint_path(&file)
                                    || header_low.contains("arxiv:"));
                            let role = if is_supp {
                                FileRole::Supplementary
                            } else if is_preprint {
                                FileRole::Preprint
                            } else {
                                FileRole::Journal
                            };

                            if existing_doc.attach_file_copy(&file, role) {
                                let _ = database.upsert_document(&existing_doc);
                                println!(
                                    "{} Attached {} ({}) to existing record \"{}\"",
                                    "↳".blue().bold(),
                                    file.display(),
                                    role,
                                    existing_doc.title
                                );
                            }
                            ingested_count += 1;
                            pb.inc(1);
                            continue;
                        }
                        if !force && existing_doc.is_locally_ingested() {
                            skipped_count += 1;
                            pb.inc(1);
                            continue;
                        }
                    }

                    let parsed = parsed.unwrap_or_else(|| smart_extract_local(&file));
                    if parsed.is_corrupted() {
                        corrupted_count += 1;
                        pb.println(format!(
                            "  {} Corrupted/non-document file: {}",
                            "⚠️".yellow(),
                            file.display()
                        ));
                    }
                    match engine.extract_local_info_and_fulltext(&parsed) {
                        Ok(_) => {
                            ingested_count += 1;
                        }
                        Err(e) => {
                            // Fallback save parsed
                            let _ = database.upsert_document(&parsed);
                            tracing::warn!("Local fulltext extract warning for {:?}: {e}", file);
                        }
                    }
                    pb.inc(1);
                }

                pb.finish_and_clear();
            }

            println!(
                "\n{} Ingestion Finished in {:.2}s:",
                "✓".green().bold(),
                start.elapsed().as_secs_f64()
            );
            println!(
                "  • Ingested/Updated: {}",
                ingested_count.to_string().green().bold()
            );
            println!(
                "  • Already in DB:   {}",
                skipped_count.to_string().dimmed()
            );
            if corrupted_count > 0 {
                println!(
                    "  • Corrupted/invalid files: {} (tagged file:corrupted)",
                    corrupted_count.to_string().yellow()
                );
            }
            println!(
                "  • Total In DB:      {}",
                database
                    .count_documents()
                    .unwrap_or(0)
                    .to_string()
                    .cyan()
                    .bold()
            );

            if all {
                let llm_prov = engine.llm_provider_name().unwrap_or("None");
                let emb_prov = engine.embedding_provider_name().unwrap_or("None");
                println!(
                    "\n{} Running complete downstream pipeline (--all) [LLM: {}, Embeddings: {}]...",
                    "→".cyan().bold(),
                    llm_prov.cyan().bold(),
                    emb_prov.cyan().bold()
                );
                run_local_fulltext_step(&database, &engine, force, limit).await?;
                run_enrich_step(&database, &engine, true, force, limit, None).await?;
                run_arxiv_fulltext_step(&database, &engine, force, limit).await?;
                run_references_step(
                    &database,
                    &engine,
                    ReferencesOptions {
                        force,
                        reparse: true,
                        limit,
                        ..Default::default()
                    },
                )
                .await?;
                let semantic_projected =
                    run_embed_step(&database, &engine, 4, None, force, limit, None).await?;
                run_project_step(&database, 1, semantic_projected).await?;
                print_status(&database)?;
            }
        }

        Commands::Enrich {
            gemini,
            references,
            force,
            limit,
            id,
            db,
        } => {
            let database = open_db(db.as_deref())?;
            let engine = Arc::new(MetadataEngine::new(database.clone()));
            run_enrich_step(&database, &engine, gemini, force, limit, id.as_deref()).await?;
            if references {
                run_references_step(
                    &database,
                    &engine,
                    ReferencesOptions {
                        force,
                        limit,
                        id,
                        ..Default::default()
                    },
                )
                .await?;
            }
        }

        Commands::References {
            force,
            reparse,
            id,
            max_refs,
            under_extracted,
            arxiv_only,
            hydrate_abstracts,
            s2_only,
            resolve_dois,
            min_year,
            expand_graph,
            include_books,
            retry_no_refs,
            dry_run,
            limit,
            db,
        } => {
            let database = open_db(db.as_deref())?;
            let engine = Arc::new(MetadataEngine::new(database.clone()));
            if hydrate_abstracts {
                run_hydrate_ref_abstracts_step(&database, &engine, limit, dry_run, s2_only)?;
            } else if resolve_dois {
                run_resolve_external_dois_step(&database, &engine, min_year, limit, dry_run)?;
            } else if expand_graph {
                run_expand_graph_step(&database, &engine, limit, dry_run)?;
            } else {
                run_references_step(
                    &database,
                    &engine,
                    ReferencesOptions {
                        force,
                        reparse,
                        limit,
                        id,
                        max_refs,
                        under_extracted,
                        arxiv_only,
                        include_books,
                        retry_no_refs,
                        dry_run,
                    },
                )
                .await?;
            }
        }

        Commands::Gemini {
            force,
            limit,
            id,
            db,
        } => {
            let database = open_db(db.as_deref())?;
            let engine = Arc::new(MetadataEngine::new(database.clone()));
            run_gemini_step(&database, &engine, force, limit, id.as_deref()).await?;
        }

        Commands::Fulltext {
            local,
            arxiv,
            mathpix,
            dry_run,
            max_pages,
            include_all,
            id,
            force,
            limit,
            db,
        } => {
            let database = open_db(db.as_deref())?;
            let engine = Arc::new(MetadataEngine::new(database.clone()));
            let any_selected = local || arxiv || mathpix;
            let run_local = local || (!any_selected && id.is_none());
            let run_arxiv = arxiv || (!any_selected && id.is_none());
            let has_mathpix_quota = mouse_core::find_mathpix_credentials().is_some()
                && mouse_core::current_mathpix_usage().remaining_pages() > 0;
            let run_mathpix = mathpix || (!any_selected && (id.is_some() || has_mathpix_quota));
            if run_local {
                run_local_fulltext_step(&database, &engine, force, limit).await?;
            }
            if run_arxiv {
                run_arxiv_fulltext_step(&database, &engine, force, limit).await?;
            }
            if run_mathpix {
                run_mathpix_fulltext_step(
                    &database,
                    &engine,
                    force,
                    limit,
                    dry_run,
                    max_pages,
                    include_all,
                    id.as_deref(),
                )
                .await?;
            }
        }

        Commands::Embed {
            concurrency,
            batch_size,
            force,
            limit,
            id,
            db,
        } => {
            let database = open_db(db.as_deref())?;
            let engine = Arc::new(MetadataEngine::new(database.clone()));
            let _ = run_embed_step(
                &database,
                &engine,
                concurrency,
                batch_size,
                force,
                limit,
                id.as_deref(),
            )
            .await?;
        }

        Commands::Project { min_citations, db } => {
            let database = open_db(db.as_deref())?;
            run_project_step(&database, min_citations, false).await?;
        }

        Commands::Status { db } => {
            let database = open_db(db.as_deref())?;
            print_status(&database)?;
        }

        Commands::Mcp { db, read_only } => {
            mouse_mcp::init_stderr_tracing();
            let expanded = db.as_deref().map(expand_tilde);
            if read_only {
                mouse_mcp::serve_stdio_read_only(expanded.as_deref()).await?;
            } else {
                mouse_mcp::serve_stdio(expanded.as_deref()).await?;
            }
        }

        Commands::CitedBy {
            query,
            title,
            author,
            limit,
            json,
        } => {
            let args = cited_by::CitedByArgs {
                query,
                title,
                author,
                limit,
                json,
            };
            if !tokio::task::spawn_blocking(move || cited_by::run(&args)).await? {
                std::process::exit(1);
            }
        }
        Commands::LabelLinks { model, check, db } => {
            let args = label_links::LabelLinksArgs { model, check, db };
            if !tokio::task::spawn_blocking(move || label_links::run(&args)).await? {
                std::process::exit(1);
            }
        }
        Commands::Lookup {
            query,
            isbn,
            gemini,
            json,
            add,
            progress_json,
            db: db_path,
        } => {
            if progress_json {
                import_pipeline::emit_event(
                    true,
                    &import_pipeline::ProgressEvent {
                        stage: "queued".into(),
                        file: Some(query.clone()),
                        dest: None,
                        doc_id: None,
                        title: Some(query.clone()),
                        message: Some("Resolving identifier…".into()),
                    },
                );
            }
            let db = Database::open_in_memory()?;
            let engine = MetadataEngine::new(db);
            let is_isbn = isbn || mouse_core::normalize_isbn(&query).is_some();
            let arxiv_query = if !is_isbn {
                mouse_core::extract_arxiv_query(&query)
            } else {
                None
            };

            if let Some(arxiv_id) = arxiv_query {
                let res = tokio::task::spawn_blocking(move || {
                    let client = mouse_core::arxiv::ArxivClient::new();
                    let meta = client.fetch(&arxiv_id)?;
                    Ok::<_, mouse_core::arxiv::ArxivError>((arxiv_id, meta))
                })
                .await
                .unwrap_or_else(|e| Err(mouse_core::arxiv::ArxivError::Network(e.to_string())));

                match res {
                    Ok((raw_id, meta)) => {
                        let cfg = mouse_core::load_config();
                        let mut doc = mouse_core::build_document_from_arxiv(&meta);

                        if add {
                            let dl_id = raw_id.clone();
                            let dl_cfg = cfg.clone();
                            let mut dl_doc = doc.clone();
                            let dl_res = tokio::task::spawn_blocking(move || {
                                let res = mouse_core::download_arxiv_pdf_into_library(
                                    &dl_id,
                                    &mut dl_doc,
                                    &dl_cfg,
                                );
                                (res, dl_doc)
                            })
                            .await;

                            if let Ok((Ok(_), updated_doc)) = dl_res {
                                doc = updated_doc;
                            }

                            let target_db = open_db(db_path.as_deref())?;
                            target_db.upsert_document(&doc)?;
                            if progress_json {
                                import_pipeline::emit_event(
                                    true,
                                    &import_pipeline::ProgressEvent {
                                        stage: "enriched".into(),
                                        file: Some(query.clone()),
                                        dest: if doc.is_metadata_only() {
                                            None
                                        } else {
                                            Some(doc.file_path.display().to_string())
                                        },
                                        doc_id: Some(doc.id.clone()),
                                        title: Some(doc.title.clone()),
                                        message: Some(if doc.is_metadata_only() {
                                            "arXiv metadata + .tex added (PDF download failed)"
                                                .into()
                                        } else if doc.tex_content.is_some() {
                                            "Downloaded arXiv PDF + .tex".into()
                                        } else {
                                            "Downloaded arXiv PDF".into()
                                        }),
                                    },
                                );
                            } else if json {
                                println!(
                                    "{}",
                                    serde_json::to_string_pretty(&serde_json::json!({
                                        "id": doc.id,
                                        "title": doc.title,
                                        "arxiv_id": doc.arxiv_id,
                                        "file_path": doc.file_path,
                                        "has_tex": doc.tex_content.is_some(),
                                        "refs": doc.references.len(),
                                    }))?
                                );
                            } else {
                                let pdf_status = if doc.is_metadata_only() {
                                    "metadata + .tex only (PDF download failed)".to_string()
                                } else {
                                    doc.file_path.display().to_string()
                                };
                                println!(
                                    "{} Added arXiv {} → {}",
                                    "✓".green().bold(),
                                    meta.arxiv_id.cyan().bold(),
                                    pdf_status
                                );
                                println!("  Title:     {}", doc.title.bold());
                                println!(
                                    "  .tex:      {}",
                                    if doc.tex_content.is_some() {
                                        "yes"
                                    } else {
                                        "no"
                                    }
                                );
                                println!("  Refs:      {}", doc.references.len());
                            }
                        } else if json {
                            println!(
                                "{}",
                                serde_json::to_string_pretty(&serde_json::json!({
                                    "title": meta.title,
                                    "arxiv_id": meta.arxiv_id,
                                    "year": meta.year,
                                    "doi": meta.doi,
                                    "has_tex": meta.tex_source.is_some(),
                                    "refs": meta.references.len(),
                                }))?
                            );
                        } else {
                            println!(
                                "{} Resolved arXiv {}",
                                "✓".green().bold(),
                                meta.arxiv_id.cyan().bold()
                            );
                            println!("  Title:     {}", meta.title.bold());
                            if let Some(y) = meta.year {
                                println!("  Year:      {y}");
                            }
                            if let Some(ref doi) = meta.doi {
                                println!("  DOI:       {doi}");
                            }
                            println!(
                                "  .tex:      {}",
                                if meta.tex_source.is_some() {
                                    "available"
                                } else {
                                    "none"
                                }
                            );
                            println!("  Refs:      {}", meta.references.len());
                        }
                    }
                    Err(e) => {
                        if progress_json {
                            import_pipeline::emit_event(
                                true,
                                &import_pipeline::ProgressEvent {
                                    stage: "needs_review".into(),
                                    file: Some(query.clone()),
                                    dest: None,
                                    doc_id: None,
                                    title: Some(query.clone()),
                                    message: Some(e.to_string()),
                                },
                            );
                        } else {
                            eprintln!("{} {e}", "Error:".red().bold());
                        }
                        std::process::exit(1);
                    }
                }
            } else if is_isbn {
                let isbn_query = query.clone();
                let res = tokio::task::spawn_blocking(move || engine.resolve_isbn(&isbn_query))
                    .await
                    .unwrap_or_else(|e| Err(mouse_core::EngineError::Extractor(e.to_string())));

                match res {
                    Ok(meta) => {
                        if add {
                            let target_db = open_db(db_path.as_deref())?;
                            let doc = mouse_core::build_document_from_isbn(&meta);
                            target_db.upsert_document(&doc)?;
                            if progress_json {
                                import_pipeline::emit_event(
                                    true,
                                    &import_pipeline::ProgressEvent {
                                        stage: "enriched".into(),
                                        file: Some(query.clone()),
                                        dest: None,
                                        doc_id: Some(doc.id.clone()),
                                        title: Some(doc.title.clone()),
                                        message: Some("Added metadata-only book (no PDF)".into()),
                                    },
                                );
                            } else if !json {
                                println!(
                                    "{} Added metadata-only book (no PDF) to library: {} [id: {}]",
                                    "✓".green().bold(),
                                    doc.title.bold(),
                                    doc.id
                                );
                            }
                        }
                        if !progress_json && json {
                            println!("{}", serde_json::to_string_pretty(&meta)?);
                        } else if !add {
                            println!(
                                "{} Resolved ISBN {} via {}",
                                "✓".green().bold(),
                                meta.isbn.cyan().bold(),
                                meta.source.green()
                            );
                            println!("  Title:     {}", meta.title.bold());
                            if !meta.authors.is_empty() {
                                let authors_str = meta
                                    .authors
                                    .iter()
                                    .map(|a| a.display_name())
                                    .collect::<Vec<_>>()
                                    .join(", ");
                                println!("  Authors:   {authors_str}");
                            }
                            if let Some(ref date) = meta.publication_date {
                                println!("  Date:      {date}");
                            } else if let Some(y) = meta.year {
                                println!("  Year:      {y}");
                            }
                            if let Some(ref publisher) = meta.publisher {
                                println!("  Publisher: {publisher}");
                            }
                            if let Some(ref doi) = meta.doi {
                                println!("  DOI:       {doi}");
                            }
                            if !meta.subjects.is_empty() {
                                println!("  Subjects:  {}", meta.subjects.join(", "));
                            }
                            if let Some(ref abs) = meta.abstract_text {
                                println!("  Abstract:  {}", truncate_msg(abs, 280));
                            }
                        }
                    }
                    Err(e) => {
                        eprintln!("{} {e}", "Error:".red().bold());
                        std::process::exit(1);
                    }
                }
            } else {
                let doi_query = query.clone();
                let res =
                    tokio::task::spawn_blocking(move || engine.resolve_doi(&doi_query, gemini))
                        .await
                        .unwrap_or_else(|e| Err(mouse_core::EngineError::Extractor(e.to_string())));

                match res {
                    Ok(meta) => {
                        if add {
                            let target_db = open_db(db_path.as_deref())?;
                            let doc = mouse_core::build_document_from_doi(&meta);
                            target_db.upsert_document(&doc)?;
                            if progress_json {
                                import_pipeline::emit_event(
                                    true,
                                    &import_pipeline::ProgressEvent {
                                        stage: "enriched".into(),
                                        file: Some(query.clone()),
                                        dest: None,
                                        doc_id: Some(doc.id.clone()),
                                        title: Some(doc.title.clone()),
                                        message: Some("Added metadata-only paper (no PDF)".into()),
                                    },
                                );
                            } else if !json {
                                println!(
                                    "{} Added metadata-only paper (no PDF) to library: {} [id: {}]",
                                    "✓".green().bold(),
                                    doc.title.bold(),
                                    doc.id
                                );
                            }
                        }
                        if !progress_json && json {
                            println!("{}", serde_json::to_string_pretty(&meta)?);
                        } else if !add {
                            println!(
                                "{} Resolved DOI {} via {}",
                                "✓".green().bold(),
                                meta.doi.cyan().bold(),
                                meta.source.green()
                            );
                            println!("  Title:     {}", meta.title.bold());
                            if !meta.authors.is_empty() {
                                let authors_str = meta
                                    .authors
                                    .iter()
                                    .map(|a| a.display_name())
                                    .collect::<Vec<_>>()
                                    .join(", ");
                                println!("  Authors:   {authors_str}");
                            }
                            if let Some(ref date) = meta.publication_date {
                                println!("  Date:      {date}");
                            } else if let Some(y) = meta.year {
                                println!("  Year:      {y}");
                            }
                            if let Some(ref venue) = meta.venue {
                                println!("  Venue:     {venue}");
                            }
                            if let Some(ref publisher) = meta.publisher {
                                println!("  Publisher: {publisher}");
                            }
                            if let Some(ref aid) = meta.arxiv_id {
                                println!("  arXiv:     {aid}");
                            }
                            if let Some(cites) = meta.global_citations {
                                println!("  Citations: {cites}");
                            }
                            if !meta.references.is_empty() {
                                println!("  Refs:      {}", meta.references.len());
                            }
                            if let Some(ref abs) = meta.abstract_text {
                                println!("  Abstract:  {}", truncate_msg(abs, 280));
                            }
                        }
                    }
                    Err(e) => {
                        eprintln!("{} {e}", "Error:".red().bold());
                        std::process::exit(1);
                    }
                }
            }
        }

        Commands::Import {
            paths,
            mode,
            rename,
            no_enrich,
            no_embed,
            progress_json,
            db,
        } => {
            let cfg = mouse_core::load_config();
            cfg.ensure_dirs()?;
            let database = open_db(db.as_deref())?;
            let engine = Arc::new(MetadataEngine::new(database.clone()));
            let files = import_pipeline::discover_document_files(&paths, false);
            let import_mode = match mode {
                CliImportMode::Copy => mouse_core::ImportMode::Copy,
                CliImportMode::Move => mouse_core::ImportMode::Move,
            };
            let opts = import_pipeline::ImportOptions {
                mode: import_mode,
                rename,
                enrich: !no_enrich && cfg.auto_enrich,
                embed: !no_embed && cfg.auto_embed,
                json_mode: progress_json,
                from_inbox: false,
            };
            let summary =
                import_pipeline::import_files(&files, &cfg, &database, &engine, &opts).await?;
            if !progress_json {
                println!(
                    "\n{} Import complete: {} added, {} enriched, {} embedded, {} duplicate, {} needs review.",
                    "✓".green().bold(),
                    summary.added,
                    summary.enriched,
                    summary.embedded,
                    summary.duplicates,
                    summary.needs_review
                );
            }
        }

        Commands::ImportBibtex {
            bib_file,
            groups_as_tags,
            dry_run,
            progress_json,
            db,
        } => {
            if !dry_run {
                mouse_core::load_config().ensure_dirs()?;
            }
            let database = open_db(db.as_deref())?;
            let opts = import_pipeline::BibtexPipelineOptions {
                groups_as_tags,
                dry_run,
                json_mode: progress_json,
            };
            let summary = import_pipeline::import_bibtex_file(&bib_file, &database, &opts)?;
            if !progress_json {
                let prefix = if dry_run { "Dry run" } else { "BibTeX import" };
                println!(
                    "\n{} {prefix} complete: {} scanned ({} skipped with PDF, {} missing file ref) → {} {}, {} duplicate, {} failed.",
                    "✓".green().bold(),
                    summary.scan_stats.total_in_file,
                    summary.scan_stats.skipped_with_pdf,
                    summary.scan_stats.missing_file_ref,
                    summary.added,
                    if dry_run { "would add" } else { "added" },
                    summary.duplicates,
                    summary.failed
                );
            }
        }

        Commands::FetchArxiv {
            id,
            tex_only,
            force,
            progress_json,
            db,
        } => {
            let database = open_db(db.as_deref())?;
            let Some(mut doc) = database.get_document(&id)? else {
                let msg = format!("Document not found: {id}");
                if progress_json {
                    import_pipeline::emit_event(
                        true,
                        &import_pipeline::ProgressEvent {
                            stage: "needs_review".into(),
                            file: None,
                            dest: None,
                            doc_id: Some(id.clone()),
                            title: None,
                            message: Some(msg.clone()),
                        },
                    );
                }
                return Err(msg.into());
            };

            let raw_arxiv = doc
                .arxiv_id
                .clone()
                .map(|s| {
                    s.trim()
                        .trim_start_matches("arXiv:")
                        .trim_start_matches("arxiv:")
                        .trim()
                        .to_string()
                })
                .filter(|s| !s.is_empty());

            let Some(arxiv_id) = raw_arxiv else {
                let msg = format!("Document has no arXiv ID: {}", doc.title);
                if progress_json {
                    import_pipeline::emit_event(
                        true,
                        &import_pipeline::ProgressEvent {
                            stage: "needs_review".into(),
                            file: None,
                            dest: None,
                            doc_id: Some(doc.id.clone()),
                            title: Some(doc.title.clone()),
                            message: Some(msg.clone()),
                        },
                    );
                }
                return Err(msg.into());
            };

            if progress_json {
                import_pipeline::emit_event(
                    true,
                    &import_pipeline::ProgressEvent {
                        stage: "queued".into(),
                        file: Some(arxiv_id.clone()),
                        dest: None,
                        doc_id: Some(doc.id.clone()),
                        title: Some(doc.title.clone()),
                        message: Some(format!("Downloading arXiv {arxiv_id}…")),
                    },
                );
            } else {
                println!(
                    "{} Downloading arXiv {} for '{}'...",
                    "🐭 Mouse:".cyan().bold(),
                    arxiv_id.cyan(),
                    doc.title
                );
            }

            let cfg = mouse_core::load_config();
            cfg.ensure_dirs()?;

            let has_local_pdf = !doc.file_path.as_os_str().is_empty() && doc.file_path.exists();
            let need_pdf = !tex_only && (!has_local_pdf || force);
            let need_tex = doc.tex_content.is_none() || force;

            let mut pdf_downloaded = false;
            let mut pdf_err: Option<String> = None;
            let mut dest_path: Option<PathBuf> = None;

            if need_pdf {
                let desired =
                    mouse_core::format_canonical_filename(&doc, &cfg.filename_template, "pdf");
                let dest = mouse_core::resolve_collision_safe_path(
                    &cfg.resolved_library_dir(),
                    &desired,
                    None,
                );
                let dl_id = arxiv_id.clone();
                let dl_dest = dest.clone();
                let dl_res = tokio::task::spawn_blocking(move || {
                    let client = mouse_core::arxiv::ArxivClient::new();
                    client.download_pdf(&dl_id, &dl_dest)
                })
                .await
                .unwrap_or_else(|e| Err(mouse_core::arxiv::ArxivError::Network(e.to_string())));

                match dl_res {
                    Ok(bytes_written) => {
                        doc.file_path = dest.clone();
                        doc.file_name = dest
                            .file_name()
                            .map(|s| s.to_string_lossy().to_string())
                            .unwrap_or_default();
                        doc.file_size_bytes = bytes_written;
                        pdf_downloaded = true;
                        dest_path = Some(dest);
                    }
                    Err(e) => {
                        pdf_err = Some(e.to_string());
                    }
                }
            }

            let mut tex_downloaded = false;
            if need_tex {
                let tex_id = arxiv_id.clone();
                let (tex_opt, refs) = tokio::task::spawn_blocking(move || {
                    let client = mouse_core::arxiv::ArxivClient::new();
                    client.download_latex_source(&tex_id)
                })
                .await
                .unwrap_or((None, Vec::new()));

                if let Some(tex) = tex_opt {
                    doc.tex_content = Some(tex.clone());
                    doc.fulltext_content = Some(tex);
                    doc.fulltext_format = FulltextFormat::Tex;
                    tex_downloaded = true;
                }
                if doc.references.is_empty() && !refs.is_empty() {
                    doc.references = refs;
                }
            }

            if pdf_downloaded || tex_downloaded {
                database.upsert_document(&doc)?;
            }

            if !pdf_downloaded && !tex_downloaded && !has_local_pdf {
                let msg = match pdf_err {
                    Some(e) => format!("Failed to download arXiv PDF/TeX for {arxiv_id}: {e}"),
                    None => format!("No arXiv PDF or .tex available for {arxiv_id}"),
                };
                if progress_json {
                    import_pipeline::emit_event(
                        true,
                        &import_pipeline::ProgressEvent {
                            stage: "needs_review".into(),
                            file: Some(arxiv_id),
                            dest: None,
                            doc_id: Some(doc.id.clone()),
                            title: Some(doc.title.clone()),
                            message: Some(msg.clone()),
                        },
                    );
                }
                return Err(msg.into());
            }

            let summary_msg = match (pdf_downloaded, tex_downloaded) {
                (true, true) => "Downloaded arXiv PDF + .tex".to_string(),
                (true, false) => match &pdf_err {
                    Some(e) => format!("Downloaded arXiv PDF ({e})"),
                    None => "Downloaded arXiv PDF".to_string(),
                },
                (false, true) => {
                    if let Some(ref e) = pdf_err {
                        format!("Downloaded arXiv .tex (PDF failed: {e})")
                    } else {
                        "Downloaded arXiv .tex".to_string()
                    }
                }
                (false, false) => "arXiv PDF already present".to_string(),
            };

            if progress_json {
                import_pipeline::emit_event(
                    true,
                    &import_pipeline::ProgressEvent {
                        stage: "enriched".into(),
                        file: Some(arxiv_id),
                        dest: dest_path.as_ref().map(|p| p.display().to_string()),
                        doc_id: Some(doc.id.clone()),
                        title: Some(doc.title.clone()),
                        message: Some(summary_msg),
                    },
                );
            } else {
                println!("{} {summary_msg}", "✓".green().bold());
                if let Some(p) = dest_path {
                    println!("  • Saved PDF: {}", p.display());
                }
            }
        }

        Commands::Watch {
            once,
            interval_secs,
            progress_json,
            db,
        } => {
            let cfg = mouse_core::load_config();
            let database = open_db(db.as_deref())?;
            let engine = Arc::new(MetadataEngine::new(database.clone()));
            if !progress_json {
                println!(
                    "{} Watching Inbox: {} → {}",
                    "🐭 Mouse:".cyan().bold(),
                    cfg.resolved_inbox_dir().display(),
                    cfg.resolved_library_dir().display()
                );
            }
            if mouse_core::find_mathpix_credentials().is_some()
                && mouse_core::current_mathpix_usage().remaining_pages() > 0
            {
                let has_pending_mathpix = database
                    .get_all_documents()
                    .unwrap_or_default()
                    .iter()
                    .any(|d| d.tags.iter().any(|t| t == "fulltext:mathpix_pending"));
                if has_pending_mathpix && !progress_json {
                    let _ = run_mathpix_fulltext_step(
                        &database, &engine, false, None, false, None, false, None,
                    )
                    .await;
                }
            }
            import_pipeline::watch_inbox(
                &cfg,
                &database,
                &engine,
                once,
                interval_secs,
                progress_json,
            )
            .await?;
        }

        Commands::Config {
            init,
            library_dir,
            inbox_dir,
            template,
            auto_enrich,
            auto_embed,
            watch_inbox,
        } => {
            let mut cfg = mouse_core::load_config();
            let mut dirty = init;
            if let Some(dir) = library_dir {
                cfg.library_dir = dir;
                dirty = true;
            }
            if let Some(dir) = inbox_dir {
                cfg.inbox_dir = dir;
                dirty = true;
            }
            if let Some(tpl) = template {
                cfg.filename_template = tpl;
                dirty = true;
            }
            if let Some(flag) = auto_enrich {
                cfg.auto_enrich = flag;
                dirty = true;
            }
            if let Some(flag) = auto_embed {
                cfg.auto_embed = flag;
                dirty = true;
            }
            if let Some(flag) = watch_inbox {
                cfg.watch_inbox = flag;
                dirty = true;
            }
            if dirty {
                mouse_core::save_config(&cfg)?;
                cfg.ensure_dirs()?;
            }
            println!(
                "# {}\n{}",
                mouse_core::default_config_path().display(),
                serde_json::to_string_pretty(&cfg)?
            );
        }
    }

    Ok(())
}

fn is_doc_enriched(doc: &Document) -> bool {
    doc.is_enriched()
        || doc.tags.iter().any(|t| {
            matches!(
                t.as_str(),
                "enriched_by:api" | "enriched_by:gemini" | "stage2:api" | "stage2:gemini"
            )
        })
}

fn format_document_changes(before: &Document, after: &Document) -> Vec<String> {
    let mut changes = Vec::new();

    if before.title != after.title {
        changes.push(format!("title (\"{}\")", truncate_msg(&after.title, 45)));
    }
    if before.authors != after.authors {
        let after_disp = if after.authors.len() > 2 {
            format!("{} ({})", after.display_authors(), after.authors.len())
        } else {
            after.display_authors()
        };
        changes.push(format!(
            "authors ({} → {})",
            before.display_authors(),
            after_disp
        ));
    }
    if before.year != after.year {
        let b_y = before
            .year
            .map(|y| y.to_string())
            .unwrap_or_else(|| "?".to_string());
        let a_y = after
            .year
            .map(|y| y.to_string())
            .unwrap_or_else(|| "?".to_string());
        changes.push(format!("year ({b_y} → {a_y})"));
    }
    if before.venue != after.venue || before.venue_short != after.venue_short {
        let b_v = before
            .venue_short
            .as_deref()
            .or(before.venue.as_deref())
            .unwrap_or("?");
        let a_v = after
            .venue_short
            .as_deref()
            .or(after.venue.as_deref())
            .unwrap_or("?");
        changes.push(format!(
            "venue ({} → {})",
            truncate_msg(b_v, 24),
            truncate_msg(a_v, 32)
        ));
    }
    if before.publisher != after.publisher {
        let b_p = before.publisher.as_deref().unwrap_or("?");
        let a_p = after.publisher.as_deref().unwrap_or("?");
        changes.push(format!(
            "publisher ({} → {})",
            truncate_msg(b_p, 20),
            truncate_msg(a_p, 24)
        ));
    }
    if before.doi != after.doi {
        if let Some(ref d) = after.doi {
            changes.push(format!("doi (+{d})"));
        }
    }
    if before.arxiv_id != after.arxiv_id {
        if let Some(ref aid) = after.arxiv_id {
            changes.push(format!("arxiv (+{aid})"));
        }
    }
    if before.isbn != after.isbn {
        if let Some(ref isbn) = after.isbn {
            changes.push(format!("isbn (+{isbn})"));
        }
    }
    if before.abstract_text != after.abstract_text {
        if let Some(ref abs) = after.abstract_text {
            changes.push(format!("abstract (+{} chars)", abs.chars().count()));
        }
    }
    if before.references.len() != after.references.len() {
        changes.push(format!(
            "refs ({} → {})",
            before.references.len(),
            after.references.len()
        ));
    }
    if before.tex_content.is_none() && after.tex_content.is_some() {
        changes.push("fulltext (+LaTeX .tex)".to_string());
    }
    if before.doc_type() != after.doc_type() {
        changes.push(format!(
            "type ({} → {})",
            before.doc_type(),
            after.doc_type()
        ));
    }

    changes
}

fn print_enrich_outcome(pb: &ProgressBar, file_name: &str, sources: &[String], changes: &[String]) {
    let source_label = if sources.is_empty() {
        "API".to_string()
    } else {
        sources.join(" + ")
    };
    let change_line = if changes.is_empty() {
        "status → Enriched (no metadata changes)".to_string()
    } else {
        changes.join(", ")
    };
    pb.println(format!(
        "  {} [{}] {}",
        "✓".green().bold(),
        source_label.cyan(),
        file_name.bold()
    ));
    pb.println(format!("      {}: {}", "changed".dimmed(), change_line));
}

async fn run_enrich_step(
    database: &Database,
    engine: &Arc<MetadataEngine>,
    allow_llm: bool,
    force: bool,
    limit: Option<usize>,
    specific_id: Option<&str>,
) -> Result<(), Box<dyn std::error::Error>> {
    let llm_provider = engine.llm_provider_name().unwrap_or("Gemini");
    let mode_label = if allow_llm {
        format!("CrossRef, arXiv & {llm_provider} LLM Fallback")
    } else {
        "CrossRef DOI & arXiv API".to_string()
    };
    println!("\n{} Step: Online Enrichment ({mode_label})", "🌐".cyan());

    let all = database.get_all_documents().unwrap_or_default();
    let total_in_db = all.len();
    let mut targets: Vec<Document> = if let Some(target_id) = specific_id {
        all.into_iter()
            .filter(|d| {
                d.id == target_id
                    || d.file_name.contains(target_id)
                    || d.file_path.to_string_lossy().contains(target_id)
            })
            .collect()
    } else {
        all.into_iter()
            .filter(|d| {
                if force {
                    return true;
                }
                if is_doc_enriched(d) {
                    return false;
                }
                if allow_llm {
                    !d.tags.iter().any(|t| t == "enrich:gemini_attempted")
                } else {
                    !d.tags.iter().any(|t| t == "enrich:api_attempted")
                }
            })
            .collect()
    };

    let skipped_count = total_in_db.saturating_sub(targets.len());
    if let Some(lim) = limit {
        targets.truncate(lim);
    }

    let total = targets.len();
    if specific_id.is_none() {
        println!(
            "{} Checked {} documents ({} already enriched/attempted, {} to enrich)",
            "✓".green().bold(),
            total_in_db,
            skipped_count.to_string().dimmed(),
            total.to_string().cyan().bold()
        );
    }
    if total == 0 {
        println!(
            "{}",
            "✓ All eligible documents are already enriched.".green()
        );
        return Ok(());
    }

    // Fast batch pre-pass: resolve metadata for all pending arXiv IDs in batches of 50
    // (one 3-second arXiv API call per batch instead of 3s+ tarball download per paper).
    let arxiv_ids: Vec<String> = targets
        .iter()
        .filter(|d| !is_doc_enriched(d))
        .filter_map(|d| d.arxiv_id.clone())
        .filter(|id| !id.trim().is_empty())
        .collect();
    if arxiv_ids.len() >= 2 {
        let batch_ids = arxiv_ids.clone();
        let batch_res = tokio::task::spawn_blocking(move || {
            mouse_core::arxiv::ArxivClient::new().fetch_metadata_batch(&batch_ids)
        })
        .await
        .ok()
        .and_then(Result::ok);

        if let Some(meta_map) = batch_res {
            let mut applied = 0usize;
            for doc in &mut targets {
                let Some(ref aid) = doc.arxiv_id else {
                    continue;
                };
                let key = mouse_core::arxiv::strip_arxiv_version(aid).to_ascii_lowercase();
                let Some(meta) = meta_map.get(&key) else {
                    continue;
                };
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
                if doc.doi.is_none() {
                    doc.processing_status = mouse_core::ProcessingStatus::Enriched;
                }
                if database.upsert_document(doc).is_ok() {
                    applied += 1;
                }
            }
            if applied > 0 {
                println!(
                    "{} Batch-resolved metadata for {} arXiv papers via id_list",
                    "✓".green().bold(),
                    applied.to_string().cyan().bold()
                );
            }
        }
    }

    let cfg = mouse_core::load_config();
    let start = Instant::now();
    let pb = ProgressBar::new(total as u64);
    pb.set_style(progress_bar_style());

    let mut success_count = 0;
    let mut fail_count = 0;

    for doc in targets {
        pb.set_message(truncate_msg(&doc.file_name, 65));

        let engine_clone = engine.clone();
        let doc_clone = doc.clone();
        let res = tokio::task::spawn_blocking(move || {
            engine_clone.enrich_from_online_sources(&doc_clone, allow_llm)
        })
        .await
        .unwrap_or_else(|e| Err(mouse_core::EngineError::Extractor(e.to_string())));

        let final_res = match res {
            Ok(report) => Ok(report),
            Err(e) => {
                let err_str = e.to_string();
                if err_str.contains("429")
                    || err_str.contains("ResourceExhausted")
                    || err_str.contains("503")
                {
                    tokio::time::sleep(tokio::time::Duration::from_secs(10)).await;
                    let engine_retry = engine.clone();
                    let doc_retry = doc.clone();
                    tokio::task::spawn_blocking(move || {
                        engine_retry.enrich_from_online_sources(&doc_retry, allow_llm)
                    })
                    .await
                    .unwrap_or_else(|e| Err(mouse_core::EngineError::Extractor(e.to_string())))
                } else {
                    Err(e)
                }
            }
        };

        match final_res {
            Ok(report) => {
                success_count += 1;
                let used_llm = report
                    .sources
                    .iter()
                    .any(|s| s.contains("Gemini") || s.contains("OpenRouter"));
                let changes = format_document_changes(&doc, &report.document);
                let mut enriched_doc = report.document;
                let renamed_to = import_pipeline::rename_doc_to_canonical_if_managed(
                    &mut enriched_doc,
                    &cfg,
                    database,
                );
                let merged_meta =
                    import_pipeline::merge_matching_metadata_only(database, &enriched_doc.id);
                print_enrich_outcome(&pb, &doc.file_name, &report.sources, &changes);
                if let Some(new_path) = renamed_to {
                    if let Some(new_name) = new_path.file_name().and_then(|s| s.to_str()) {
                        pb.println(format!("    {} renamed → {}", "↳".dimmed(), new_name));
                    }
                }
                if merged_meta > 0 {
                    pb.println(format!(
                        "    {} merged {} matching metadata-only record(s)",
                        "↳".dimmed(),
                        merged_meta
                    ));
                }
                if used_llm {
                    tokio::time::sleep(tokio::time::Duration::from_millis(1200)).await;
                }
            }
            Err(e) => {
                fail_count += 1;
                pb.println(format!(
                    "  {} [{}] {} — {}",
                    "○".yellow(),
                    "unresolved".yellow(),
                    doc.file_name,
                    truncate_msg(&e.to_string(), 80).dimmed()
                ));
            }
        }
        pb.inc(1);
    }

    pb.finish_and_clear();
    let _ = database.resolve_reference_edges();
    println!(
        "{} Online Enrichment Finished in {:.2}s:",
        "✓".green().bold(),
        start.elapsed().as_secs_f64()
    );
    println!(
        "  • Successfully enriched: {}",
        success_count.to_string().green().bold()
    );
    if fail_count > 0 {
        println!(
            "  • Unresolved identifiers: {}",
            fail_count.to_string().yellow()
        );
    }

    Ok(())
}

async fn run_gemini_step(
    database: &Database,
    engine: &Arc<MetadataEngine>,
    force: bool,
    limit: Option<usize>,
    specific_id: Option<&str>,
) -> Result<(), Box<dyn std::error::Error>> {
    let provider_name = engine.llm_provider_name().unwrap_or("Gemini");
    println!(
        "\n{} Step: {} LLM Extraction (Front Matter, Abstract, References)",
        "✨".magenta(),
        provider_name
    );
    let all = database.get_all_documents().unwrap_or_default();
    let total_in_db = all.len();
    let mut targets: Vec<Document> = if let Some(target_id) = specific_id {
        all.into_iter()
            .filter(|d| {
                d.id == target_id
                    || d.file_name.contains(target_id)
                    || d.file_path.to_string_lossy().contains(target_id)
            })
            .collect()
    } else {
        all.into_iter()
            .filter(|d| {
                force
                    || (!is_doc_enriched(d)
                        && !d.tags.iter().any(|t| t == "enrich:gemini_attempted"))
            })
            .collect()
    };

    let skipped_count = total_in_db.saturating_sub(targets.len());
    if let Some(lim) = limit {
        targets.truncate(lim);
    }

    let total = targets.len();
    if specific_id.is_none() {
        println!(
            "{} Checked {} documents ({} already enriched/attempted, {} to extract)",
            "✓".green().bold(),
            total_in_db,
            skipped_count.to_string().dimmed(),
            total.to_string().magenta().bold()
        );
    }
    if total == 0 {
        println!(
            "{}",
            "✓ All eligible documents are already enriched.".green()
        );
        return Ok(());
    }

    let start = Instant::now();
    let pb = ProgressBar::new(total as u64);
    pb.set_style(progress_bar_style());

    let mut success_count = 0;
    let mut fail_count = 0;

    for doc in targets {
        pb.set_message(truncate_msg(&doc.file_name, 65));

        // Sleep 1.5 seconds between requests to politely respect Gemini API limits
        tokio::time::sleep(tokio::time::Duration::from_millis(1500)).await;

        let engine_clone = engine.clone();
        let doc_clone = doc.clone();
        let res = tokio::task::spawn_blocking(move || engine_clone.extract_with_llm(&doc_clone))
            .await
            .unwrap_or_else(|e| Err(mouse_core::EngineError::Extractor(e.to_string())));

        let final_res = match res {
            Ok(updated) => Ok(updated),
            Err(e) => {
                let err_str = e.to_string();
                if err_str.contains("429") || err_str.contains("ResourceExhausted") {
                    tokio::time::sleep(tokio::time::Duration::from_secs(5)).await;
                    let engine_retry = engine.clone();
                    let doc_retry = doc.clone();
                    tokio::task::spawn_blocking(move || engine_retry.extract_with_llm(&doc_retry))
                        .await
                        .unwrap_or_else(|e| Err(mouse_core::EngineError::Extractor(e.to_string())))
                } else {
                    Err(e)
                }
            }
        };

        match final_res {
            Ok(updated) => {
                success_count += 1;
                let changes = format_document_changes(&doc, &updated);
                let src_label = format!("{provider_name} LLM");
                print_enrich_outcome(&pb, &doc.file_name, &[src_label], &changes);
            }
            Err(e) => {
                fail_count += 1;
                let mut attempted = doc.clone();
                if !attempted
                    .tags
                    .iter()
                    .any(|t| t == "enrich:gemini_attempted")
                {
                    attempted.tags.push("enrich:gemini_attempted".to_string());
                    let _ = database.upsert_document(&attempted);
                }
                pb.println(format!(
                    "  {} [{}] {} — {}",
                    "○".yellow(),
                    "unresolved".yellow(),
                    doc.file_name,
                    truncate_msg(&e.to_string(), 80).dimmed()
                ));
            }
        }
        pb.inc(1);
    }

    pb.finish_and_clear();
    println!(
        "{} {} LLM Extraction Finished in {:.2}s:",
        "✓".green().bold(),
        provider_name,
        start.elapsed().as_secs_f64()
    );
    println!(
        "  • Successfully enriched: {}",
        success_count.to_string().green().bold()
    );
    if fail_count > 0 {
        println!(
            "  • Unresolved or error:   {}",
            fail_count.to_string().yellow()
        );
    }

    Ok(())
}

#[derive(Default)]
struct ReferencesOptions {
    force: bool,
    reparse: bool,
    limit: Option<usize>,
    id: Option<String>,
    max_refs: Option<usize>,
    under_extracted: bool,
    arxiv_only: bool,
    include_books: bool,
    retry_no_refs: bool,
    dry_run: bool,
}

fn estimate_doc_refs_for_audit(doc: &Document) -> usize {
    let snippet = if let Some(ref pdft) = doc.pdftotext_content {
        extract_references_snippet_from_text(pdft)
    } else if doc.fulltext_format != FulltextFormat::Tex {
        doc.fulltext_content
            .as_deref()
            .and_then(extract_references_snippet_from_text)
    } else {
        locate_bibliography_for_doc(doc)
    };
    snippet
        .as_deref()
        .map(estimate_reference_count)
        .unwrap_or(0)
}

fn run_hydrate_ref_abstracts_step(
    database: &Database,
    engine: &MetadataEngine,
    limit: Option<usize>,
    dry_run: bool,
    s2_only: bool,
) -> Result<(), Box<dyn std::error::Error>> {
    let dois = database.list_external_reference_dois_missing_abstract(limit)?;
    if dois.is_empty() {
        println!(
            "{} No external DOI references are missing abstracts.",
            "✓".green().bold()
        );
        return Ok(());
    }

    if s2_only {
        const S2_BATCH_SIZE: usize = 500;
        let total_batches = dois.len().div_ceil(S2_BATCH_SIZE);
        println!(
            "{} Found {} distinct external DOI(s) missing abstracts ({} Semantic Scholar batch POST(s)).",
            "→".cyan().bold(),
            dois.len(),
            total_batches
        );
        if dry_run {
            println!(
                "{} Dry run — no API calls or database updates made.",
                "ℹ".cyan()
            );
            return Ok(());
        }

        let mut total_resolved = 0usize;
        let mut total_with_abstract = 0usize;
        let mut total_rows_updated = 0usize;
        for (idx, chunk) in dois.chunks(S2_BATCH_SIZE).enumerate() {
            let works = engine.fetch_s2_works_by_dois(chunk);
            let batch_with_abs = works
                .values()
                .filter(|m| {
                    m.abstract_text
                        .as_deref()
                        .map(|s| !s.trim().is_empty())
                        .unwrap_or(false)
                })
                .count();
            let updated = database.update_external_references_from_s2(&works)?;
            let _ = database.mark_external_reference_dois_abstract_checked(chunk);
            total_resolved += works.len();
            total_with_abstract += batch_with_abs;
            total_rows_updated += updated;
            println!(
                "  [S2 {}/{}] resolved={} with_abstract={} rows_updated={}",
                idx + 1,
                total_batches,
                total_resolved,
                total_with_abstract,
                total_rows_updated
            );
        }
        println!(
            "\n{} S2 backfill complete: {} works resolved, {} with abstracts, {} references_graph rows updated.",
            "✓".green().bold(),
            total_resolved,
            total_with_abstract,
            total_rows_updated
        );
        return Ok(());
    }

    const BATCH_SIZE: usize = 50;
    let total_batches = dois.len().div_ceil(BATCH_SIZE);
    println!(
        "{} Found {} distinct external DOI(s) missing abstracts ({} OpenAlex batch request(s)).",
        "→".cyan().bold(),
        dois.len(),
        total_batches
    );
    if dry_run {
        println!(
            "{} Dry run — no API calls or database updates made.",
            "ℹ".cyan()
        );
        return Ok(());
    }

    let mut total_resolved = 0usize;
    let mut total_with_abstract = 0usize;
    let mut total_rows_updated = 0usize;

    for (idx, chunk) in dois.chunks(BATCH_SIZE).enumerate() {
        let works = engine.fetch_openalex_works_by_dois(chunk);
        let batch_with_abs = works
            .values()
            .filter(|m| {
                m.abstract_text
                    .as_deref()
                    .map(|s| !s.trim().is_empty())
                    .unwrap_or(false)
            })
            .count();
        let updated = database.update_external_references_from_openalex(&works)?;
        let _ = database.mark_external_reference_dois_abstract_checked(chunk);

        total_resolved += works.len();
        total_with_abstract += batch_with_abs;
        total_rows_updated += updated;

        if (idx + 1) % 10 == 0 || idx + 1 == total_batches {
            println!(
                "  [{}/{}] resolved={} with_abstract={} rows_updated={}",
                idx + 1,
                total_batches,
                total_resolved,
                total_with_abstract,
                total_rows_updated
            );
        }
    }

    println!(
        "\n{} Backfill complete: {} OpenAlex works resolved, {} with abstracts, {} references_graph rows updated.",
        "✓".green().bold(),
        total_resolved,
        total_with_abstract,
        total_rows_updated
    );
    Ok(())
}

fn run_resolve_external_dois_step(
    database: &Database,
    engine: &MetadataEngine,
    min_year: Option<i32>,
    limit: Option<usize>,
    dry_run: bool,
) -> Result<(), Box<dyn std::error::Error>> {
    let candidates = database.list_external_refs_missing_doi_for_search(min_year, limit)?;
    if candidates.is_empty() {
        println!(
            "{} No external references without DOIs matched the search criteria.",
            "✓".green().bold()
        );
        return Ok(());
    }

    println!(
        "{} Found {} distinct external title(s) missing DOIs for OpenAlex title search.",
        "→".cyan().bold(),
        candidates.len()
    );
    if dry_run {
        println!(
            "{} Dry run — no API calls or database updates made.",
            "ℹ".cyan()
        );
        return Ok(());
    }

    let total = candidates.len();
    let mut matched = 0usize;
    let mut with_doi = 0usize;
    let mut with_abs = 0usize;
    let mut rows_updated = 0usize;
    let mut errors = 0usize;

    for (idx, (title, author, _year)) in candidates.iter().enumerate() {
        let mut final_res = None;
        for attempt in 0..3 {
            let res = engine.search_openalex_bibliographic(title, author);
            match &res {
                Err(mouse_core::openalex::OpenAlexError::Status(429, _)) if attempt < 2 => {
                    let backoff_ms = 1200u64 * (1u64 << attempt);
                    std::thread::sleep(std::time::Duration::from_millis(backoff_ms));
                    continue;
                }
                _ => {
                    final_res = Some(res);
                    break;
                }
            }
        }
        match final_res.unwrap_or_else(|| engine.search_openalex_bibliographic(title, author)) {
            Ok(Some(meta)) => {
                matched += 1;
                if meta
                    .doi
                    .as_deref()
                    .map(|d| !d.trim().is_empty())
                    .unwrap_or(false)
                {
                    with_doi += 1;
                }
                if meta
                    .abstract_text
                    .as_deref()
                    .map(|a| !a.trim().is_empty())
                    .unwrap_or(false)
                {
                    with_abs += 1;
                }
                rows_updated += database.update_external_reference_by_title(title, &meta)?;
            }
            Ok(None) => {}
            Err(e) => {
                errors += 1;
                tracing::warn!("OpenAlex title search failed for \"{title}\": {e}");
            }
        }
        std::thread::sleep(std::time::Duration::from_millis(250));
        if (idx + 1) % 25 == 0 || idx + 1 == total {
            println!(
                "  [{}/{}] matched={} with_doi={} with_abstract={} rows_updated={} errors={}",
                idx + 1,
                total,
                matched,
                with_doi,
                with_abs,
                rows_updated,
                errors
            );
        }
    }

    println!(
        "\n{} Title-search DOI resolution complete: {}/{} matched, {} DOIs, {} abstracts, {} rows updated ({} errors).",
        "✓".green().bold(),
        matched,
        total,
        with_doi,
        with_abs,
        rows_updated,
        errors
    );
    Ok(())
}

fn normalize_title_for_match(s: &str) -> String {
    s.chars()
        .map(|c| {
            if c.is_alphanumeric() {
                c.to_ascii_lowercase()
            } else {
                ' '
            }
        })
        .collect::<String>()
        .split_whitespace()
        .collect::<Vec<_>>()
        .join(" ")
}

fn run_expand_graph_step(
    database: &Database,
    engine: &MetadataEngine,
    limit: Option<usize>,
    dry_run: bool,
) -> Result<(), Box<dyn std::error::Error>> {
    let docs = database.list_documents_for_graph_expansion(limit)?;
    if docs.is_empty() {
        println!(
            "{} No library documents with DOIs have external references needing metadata.",
            "✓".green().bold()
        );
        return Ok(());
    }

    println!(
        "{} Expanding {} library paper(s) via free OpenAlex single-record referenced_works lookups.",
        "→".cyan().bold(),
        docs.len()
    );
    if dry_run {
        println!(
            "{} Dry run — no API calls or database updates made.",
            "ℹ".cyan()
        );
        return Ok(());
    }

    let mut work_cache: std::collections::HashMap<
        String,
        Option<mouse_core::openalex::OpenAlexMetadata>,
    > = std::collections::HashMap::new();
    let mut total_matched = 0usize;
    let mut total_updated = 0usize;
    let mut total_fetched = 0usize;

    for (idx, (doc_id, doc_doi, _missing_cnt)) in docs.iter().enumerate() {
        let local_refs = database.list_external_refs_needing_metadata(doc_id)?;
        if local_refs.is_empty() {
            continue;
        }
        let ref_ids = match engine.fetch_openalex_referenced_work_ids(doc_doi) {
            Ok(ids) => ids,
            Err(e) => {
                tracing::debug!("referenced_works failed for {doc_doi}: {e}");
                let _ = database.mark_document_graph_expanded(doc_id);
                continue;
            }
        };
        if ref_ids.is_empty() {
            let _ = database.mark_document_graph_expanded(doc_id);
            continue;
        }

        // Build normalized title -> metadata map for this paper's OpenAlex references
        let mut by_norm_title: std::collections::HashMap<
            String,
            &mouse_core::openalex::OpenAlexMetadata,
        > = std::collections::HashMap::new();
        for wid in &ref_ids {
            if !work_cache.contains_key(wid) {
                let fetched = engine.fetch_openalex_work_by_id(wid).ok();
                total_fetched += 1;
                work_cache.insert(wid.clone(), fetched);
                std::thread::sleep(std::time::Duration::from_millis(60));
            }
        }
        for wid in &ref_ids {
            if let Some(Some(meta)) = work_cache.get(wid) {
                let norm = normalize_title_for_match(&meta.title);
                if norm.len() >= 8 {
                    by_norm_title.entry(norm).or_insert(meta);
                }
            }
        }

        for (ref_id, title, _year) in &local_refs {
            let norm = normalize_title_for_match(title);
            if let Some(meta) = by_norm_title.get(&norm) {
                total_matched += 1;
                total_updated += database.update_external_reference_by_id(doc_id, ref_id, meta)?;
            }
        }
        let _ = database.mark_document_graph_expanded(doc_id);

        if (idx + 1) % 10 == 0 || idx + 1 == docs.len() {
            println!(
                "  [{}/{}] works_fetched={} matched={} rows_updated={}",
                idx + 1,
                docs.len(),
                total_fetched,
                total_matched,
                total_updated
            );
        }
    }

    println!(
        "\n{} Graph expansion complete: {} unique OpenAlex works fetched (free), {} local refs matched, {} rows updated.",
        "✓".green().bold(),
        total_fetched,
        total_matched,
        total_updated
    );
    Ok(())
}

async fn run_references_step(
    database: &Database,
    engine: &Arc<MetadataEngine>,
    opts: ReferencesOptions,
) -> Result<(), Box<dyn std::error::Error>> {
    if opts.reparse && !opts.dry_run {
        println!(
            "\n{} Step: Reparsing Unstructured Citations & Re-resolving Graph",
            "🔄".cyan()
        );
        let updated = database.reparse_unstructured_references()?;
        println!(
            "{} Reparsed and updated {} citation references in reference graph.",
            "✓".green().bold(),
            updated.to_string().cyan().bold()
        );
    }

    let ref_provider = engine.llm_provider_name().unwrap_or("Gemini");
    println!(
        "\n{} Step: Smart Reference Extraction (arXiv .bbl/.bib, Text Locator & {} OCR)",
        "📚".cyan(),
        ref_provider
    );
    let all = database.get_all_documents().unwrap_or_default();
    let need_estimate = opts.under_extracted || opts.dry_run;
    let query_low = opts.id.as_deref().map(|s| s.to_lowercase());

    let mut targets_with_est: Vec<(Document, usize)> = Vec::new();
    for doc in all {
        if let Some(ref q) = query_low {
            let matched = doc.id == *q
                || doc.title.to_lowercase().contains(q)
                || doc.file_name.to_lowercase().contains(q)
                || doc
                    .arxiv_id
                    .as_deref()
                    .map(|a| a.to_lowercase().contains(q))
                    .unwrap_or(false)
                || doc
                    .doi
                    .as_deref()
                    .map(|d| d.to_lowercase().contains(q))
                    .unwrap_or(false);
            if !matched {
                continue;
            }
            if opts.arxiv_only
                && !doc
                    .arxiv_id
                    .as_deref()
                    .map(|s| !s.trim().is_empty())
                    .unwrap_or(false)
            {
                continue;
            }
            let est = if need_estimate {
                estimate_doc_refs_for_audit(&doc)
            } else {
                0
            };
            targets_with_est.push((doc, est));
            continue;
        }

        if !opts.include_books
            && matches!(
                doc.document_type,
                DocumentType::Book | DocumentType::Presentation
            )
        {
            continue;
        }

        let has_arxiv = doc
            .arxiv_id
            .as_deref()
            .map(|s| !s.trim().is_empty())
            .unwrap_or(false);
        if opts.arxiv_only && !has_arxiv {
            continue;
        }

        if let Some(max_r) = opts.max_refs {
            if doc.references.len() > max_r {
                continue;
            }
        }

        let est = if need_estimate {
            estimate_doc_refs_for_audit(&doc)
        } else {
            0
        };

        let no_refs_tagged = doc.tags.iter().any(|t| t == "no_references_found");
        let include = if opts.retry_no_refs {
            no_refs_tagged
        } else if opts.under_extracted {
            let unparsed_arxiv = has_arxiv
                && !doc.tags.iter().any(|t| t == "arxiv:no_tex")
                && (doc.tex_content.is_none() || doc.references.len() <= 5);
            let zero_with_bib =
                doc.references.is_empty() && !no_refs_tagged && (est >= 2 || has_arxiv);
            let sparse_vs_est = est >= 6 && doc.references.len() * 2 < est;
            let sparse_stubs = !doc.references.is_empty()
                && mouse_core::metadata_engine::references_are_sparse(&doc.references);
            zero_with_bib || sparse_vs_est || unparsed_arxiv || sparse_stubs
        } else if opts.max_refs.is_some() {
            opts.force || !no_refs_tagged
        } else if opts.force {
            true
        } else {
            doc.references.is_empty() && !no_refs_tagged
        };

        if include {
            targets_with_est.push((doc, est));
        }
    }

    if opts.under_extracted {
        targets_with_est.sort_by(|(da, ea), (db, eb)| {
            let ga = ea.saturating_sub(da.references.len());
            let gb = eb.saturating_sub(db.references.len());
            gb.cmp(&ga)
        });
    }

    if let Some(lim) = opts.limit {
        targets_with_est.truncate(lim);
    }

    let total = targets_with_est.len();
    if total == 0 {
        println!(
            "{}",
            "✓ No matching publications require reference extraction.".green()
        );
        return Ok(());
    }

    if opts.dry_run {
        println!(
            "Dry run: {} matching publications (no DB or API changes):",
            total.to_string().cyan().bold()
        );
        println!(
            "  {:<16} {:>4} {:>5}  {:<22} {}",
            "ID", "Cur", "Est", "arXiv / DOI", "Title"
        );
        println!("  {}", "-".repeat(90));
        for (doc, est) in &targets_with_est {
            let ident = doc
                .arxiv_id
                .as_deref()
                .filter(|s| !s.is_empty())
                .map(|a| format!("arXiv:{a}"))
                .or_else(|| {
                    doc.doi
                        .as_deref()
                        .filter(|s| !s.is_empty())
                        .map(String::from)
                })
                .unwrap_or_else(|| "-".to_string());
            println!(
                "  {:<16} {:>4} {:>5}  {:<22} {}",
                doc.id,
                doc.references.len(),
                if *est > 0 {
                    format!("~{est}")
                } else {
                    "-".to_string()
                },
                truncate_msg(&ident, 22),
                truncate_msg(&doc.title, 48)
            );
        }
        return Ok(());
    }

    println!(
        "Extracting references for {} publications...",
        total.to_string().cyan().bold()
    );
    let start = Instant::now();
    let pb = ProgressBar::new(total as u64);
    pb.set_style(progress_bar_style());

    let mut success_count = 0;
    let mut fail_count = 0;
    let mut total_refs_extracted = 0;
    let mut consecutive_rate_limits = 0usize;

    let is_rate_limit = |s: &str| {
        let low = s.to_lowercase();
        s.contains("429")
            || low.contains("resourceexhausted")
            || low.contains("resource_exhausted")
            || low.contains("quota")
    };

    for (doc, _) in targets_with_est {
        pb.set_message(doc.title.clone());
        let before_refs = doc.references.len();

        let engine_clone = engine.clone();
        let doc_clone = doc.clone();
        let arxiv_only = opts.arxiv_only;
        let force_replace = opts.force;
        let res = tokio::task::spawn_blocking(move || {
            engine_clone.enrich_document_references_with_options(
                &doc_clone,
                arxiv_only,
                force_replace,
            )
        })
        .await
        .unwrap_or_else(|e| Err(mouse_core::EngineError::Extractor(e.to_string())));

        let final_res = match res {
            Ok(ok) => Ok(ok),
            Err(e) => {
                let err_str = e.to_string();
                if is_rate_limit(&err_str) {
                    tokio::time::sleep(tokio::time::Duration::from_secs(5)).await;
                    let engine_retry = engine.clone();
                    let doc_retry = doc.clone();
                    tokio::task::spawn_blocking(move || {
                        engine_retry.enrich_document_references_with_options(
                            &doc_retry,
                            arxiv_only,
                            force_replace,
                        )
                    })
                    .await
                    .unwrap_or_else(|e| Err(mouse_core::EngineError::Extractor(e.to_string())))
                } else {
                    Err(e)
                }
            }
        };

        match final_res {
            Ok((enriched, source_label)) => {
                consecutive_rate_limits = 0;
                success_count += 1;
                let after_refs = enriched.references.len();
                total_refs_extracted += after_refs;
                pb.println(format!(
                    "  {} [{}] {} ({} -> {} refs)",
                    "✓".green(),
                    source_label.cyan(),
                    truncate_msg(&enriched.title, 48),
                    before_refs,
                    after_refs
                ));
                if source_label.starts_with("Gemini") || source_label.starts_with("OpenRouter") {
                    // Respect LLM API rate limits
                    tokio::time::sleep(tokio::time::Duration::from_millis(1000)).await;
                }
            }
            Err(e) => {
                fail_count += 1;
                let err_str = e.to_string();
                pb.println(format!(
                    "  {} {}: {}",
                    "⚠️".yellow(),
                    truncate_msg(&doc.title, 35),
                    err_str
                ));
                if is_rate_limit(&err_str) {
                    consecutive_rate_limits += 1;
                    if consecutive_rate_limits >= 5 {
                        pb.println(format!(
                            "  {} {}",
                            "🛑".red(),
                            format!("Stopping early after 5 consecutive {ref_provider} rate-limit/quota errors; re-run later to resume.")
                                .red()
                                .bold()
                        ));
                        break;
                    }
                } else {
                    consecutive_rate_limits = 0;
                }
            }
        }
        pb.inc(1);
    }

    pb.finish_with_message("Reference extraction completed");

    println!(
        "{} Smart Reference Extraction Finished in {:.2}s:",
        "✓".green().bold(),
        start.elapsed().as_secs_f64()
    );
    println!(
        "  • Processed publications:   {}",
        success_count.to_string().green().bold()
    );
    println!(
        "  • Total citations in graph: {}",
        total_refs_extracted.to_string().cyan().bold()
    );
    if fail_count > 0 {
        println!(
            "  • Unresolved or skipped:    {}",
            fail_count.to_string().yellow()
        );
    }

    Ok(())
}

async fn run_local_fulltext_step(
    database: &Database,
    engine: &Arc<MetadataEngine>,
    force: bool,
    limit: Option<usize>,
) -> Result<(), Box<dyn std::error::Error>> {
    println!(
        "\n{} Step: Local Fulltext Extraction (pdftotext & djvutxt)",
        "📄".cyan()
    );
    let all = database.get_all_documents().unwrap_or_default();
    let mut corrupted_skipped = 0usize;
    let mut no_text_layer_skipped = 0usize;
    let mut targets: Vec<Document> = Vec::new();
    for d in all {
        if !force && d.has_fulltext() {
            continue;
        }
        if !force && d.is_tagged_corrupted() {
            corrupted_skipped += 1;
            continue;
        }
        if !force && d.has_no_local_text_layer() {
            no_text_layer_skipped += 1;
            continue;
        }
        targets.push(d);
    }

    if let Some(lim) = limit {
        targets.truncate(lim);
    }

    let total = targets.len();
    if total == 0 {
        if corrupted_skipped > 0 || no_text_layer_skipped > 0 {
            println!(
                "{}",
                "✓ No remaining extractable documents pending.".green()
            );
            println!(
                "  • Skipped previously flagged: {} corrupted, {} image-only (use --force to re-check)",
                corrupted_skipped.to_string().yellow(),
                no_text_layer_skipped.to_string().yellow()
            );
        } else {
            println!(
                "{}",
                "✓ All documents already have local or LaTeX fulltext extracted.".green()
            );
        }
        return Ok(());
    }

    println!(
        "Extracting local fulltext for {} documents...",
        total.to_string().cyan().bold()
    );
    let start = Instant::now();
    let pb = ProgressBar::new(total as u64);
    pb.set_style(progress_bar_style());

    let mut txt_count = 0;
    let mut fail_count = 0;

    for doc in targets {
        pb.set_message(doc.title.clone());

        match engine.extract_pdftotext_only(&doc) {
            Ok(updated) => {
                if updated.pdftotext_content.is_some() {
                    txt_count += 1;
                }
            }
            Err(e) => {
                fail_count += 1;
                let msg = match &e {
                    mouse_core::EngineError::Extractor(s) => s.as_str(),
                    _ => "",
                };
                let display_msg = if msg.is_empty() {
                    e.to_string()
                } else {
                    msg.to_string()
                };
                pb.println(format!("  {} {}", "⚠️".yellow(), display_msg));
            }
        }
        pb.inc(1);
    }

    pb.finish_with_message("Local fulltext extraction completed");
    println!(
        "{} Local Fulltext Extraction Finished in {:.2}s:",
        "✓".green().bold(),
        start.elapsed().as_secs_f64()
    );
    println!(
        "  • Local text extractions (pdftotext/djvutxt): {}",
        txt_count.to_string().green().bold()
    );
    if fail_count > 0 {
        println!(
            "  • Extraction failures:   {}",
            fail_count.to_string().yellow()
        );
    }
    if corrupted_skipped > 0 || no_text_layer_skipped > 0 {
        println!(
            "  • Skipped previously flagged: {} corrupted, {} image-only (use --force to re-check)",
            corrupted_skipped.to_string().yellow(),
            no_text_layer_skipped.to_string().yellow()
        );
    }

    Ok(())
}

async fn run_arxiv_fulltext_step(
    database: &Database,
    engine: &Arc<MetadataEngine>,
    force: bool,
    limit: Option<usize>,
) -> Result<(), Box<dyn std::error::Error>> {
    println!(
        "\n{} Step: arXiv LaTeX Fulltext (.tex replaces local fulltext)",
        "📦".cyan()
    );
    let all = database.get_all_documents().unwrap_or_default();
    let mut targets: Vec<Document> = all
        .into_iter()
        .filter(|d| {
            d.arxiv_id.is_some()
                && ((d.tex_content.is_none() && !d.tags.iter().any(|t| t == "arxiv:no_tex"))
                    || force)
        })
        .collect();

    if let Some(lim) = limit {
        targets.truncate(lim);
    }

    let total = targets.len();
    if total == 0 {
        println!(
            "{}",
            "✓ All arXiv documents already checked for LaTeX (.tex) source.".green()
        );
        return Ok(());
    }

    println!(
        "Fetching arXiv LaTeX (.tex) source for {} documents...",
        total.to_string().cyan().bold()
    );
    let start = Instant::now();
    let pb = ProgressBar::new(total as u64);
    pb.set_style(progress_bar_style());

    let mut tex_count = 0;
    let mut unavailable_count = 0;

    for doc in targets {
        pb.set_message(doc.title.clone());

        match engine.fetch_arxiv_source_tex(&doc) {
            Ok(updated) => {
                if updated.tex_content.is_some() {
                    tex_count += 1;
                }
            }
            Err(_) => {
                unavailable_count += 1;
            }
        }
        pb.inc(1);
    }

    pb.finish_with_message("arXiv LaTeX extraction completed");
    println!(
        "{} arXiv LaTeX Fulltext Finished in {:.2}s:",
        "✓".green().bold(),
        start.elapsed().as_secs_f64()
    );
    println!(
        "  • LaTeX (.tex) sources fetched/replaced: {}",
        tex_count.to_string().green().bold()
    );
    if unavailable_count > 0 {
        println!(
            "  • PDF-only / no .tex available:        {}",
            unavailable_count.to_string().yellow()
        );
    }

    Ok(())
}

async fn run_mathpix_fulltext_step(
    database: &Database,
    engine: &Arc<MetadataEngine>,
    force: bool,
    limit: Option<usize>,
    dry_run: bool,
    max_pages: Option<u64>,
    include_all: bool,
    target_id: Option<&str>,
) -> Result<(), Box<dyn std::error::Error>> {
    println!(
        "\n{} Step: Mathpix OCR Fulltext (.mmd decompilation, citation-prioritized)",
        "∑".cyan()
    );

    if !dry_run && mouse_core::find_mathpix_credentials().is_none() {
        return Err(
            "Missing Mathpix credentials. Set MATHPIX_APP_ID and MATHPIX_APP_KEY in environment, OS keyring, or ~/.mouse/.env."
                .into(),
        );
    }

    let usage = mouse_core::current_mathpix_usage();
    println!(
        "  • Monthly quota ({}): {} / {} pages used ({} remaining)",
        usage.month,
        usage.pages_used.to_string().cyan(),
        usage.page_limit,
        usage.remaining_pages().to_string().green()
    );

    let in_lib_cites = database.get_citation_in_degrees().unwrap_or_default();
    let global_cites = database.get_global_citation_counts().unwrap_or_default();
    let target_needle = target_id.map(|s| s.to_lowercase());

    let all = database.get_all_documents().unwrap_or_default();
    let mut ranked: Vec<(usize, i64, bool, i32, Document)> = all
        .into_iter()
        .filter(|d| {
            if !mouse_core::is_pdf_path(&d.file_path) {
                return false;
            }
            if let Some(ref needle) = target_needle {
                let matches = d.id.to_lowercase() == *needle
                    || d.id.to_lowercase().starts_with(needle)
                    || d.title.to_lowercase().contains(needle);
                if !matches {
                    return false;
                }
            }
            if !force && (d.tex_content.is_some() || d.decompiled_content.is_some()) {
                return false;
            }
            if !force && d.is_tagged_corrupted() {
                return false;
            }
            if !include_all && target_needle.is_none() {
                if d.arxiv_id.is_some() {
                    return false;
                }
                if !matches!(
                    d.document_type,
                    DocumentType::JournalArticle | DocumentType::ConferenceProceedings
                ) {
                    return false;
                }
            }
            true
        })
        .map(|d| {
            let lib_c = *in_lib_cites.get(&d.id).unwrap_or(&0);
            let glob_c = *global_cites.get(&d.id).unwrap_or(&0);
            let no_text = !d.has_fulltext();
            let year = d.year.unwrap_or(0);
            (lib_c, glob_c, no_text, year, d)
        })
        .collect();

    // Sort: most in-library citations -> most global citations -> missing text -> newest year.
    ranked.sort_by(|a, b| {
        b.0.cmp(&a.0)
            .then_with(|| b.1.cmp(&a.1))
            .then_with(|| b.2.cmp(&a.2))
            .then_with(|| b.3.cmp(&a.3))
    });

    if let Some(lim) = limit {
        ranked.truncate(lim);
    }

    let total = ranked.len();
    if total == 0 {
        println!(
            "{}",
            "✓ No eligible PDF documents pending Mathpix OCR.".green()
        );
        return Ok(());
    }

    if dry_run {
        println!(
            "Dry run: {} eligible {} (ordered by citations):",
            total.to_string().cyan().bold(),
            if include_all {
                "PDFs"
            } else {
                "non-arXiv journal/conference PDFs"
            }
        );
        let mut total_pages_est = 0u64;
        for (idx, (lib_c, glob_c, no_text, _year, doc)) in ranked.iter().enumerate() {
            let pages = mouse_core::mathpix::estimate_pdf_pages(&doc.file_path);
            total_pages_est += pages;
            if idx < 25 {
                let flag = if *no_text { " [no-text]" } else { "" };
                println!(
                    "  {:>3}. [lib:{:>2} glob:{:>5}] {:>4}p  {}{}",
                    idx + 1,
                    lib_c,
                    glob_c,
                    pages,
                    doc.title,
                    flag.yellow()
                );
            }
        }
        if total > 25 {
            println!("  ... and {} more", total - 25);
        }
        println!(
            "  • Estimated total pages: {} (remaining this month: {})",
            total_pages_est.to_string().cyan().bold(),
            usage.remaining_pages().to_string().green()
        );
        return Ok(());
    }

    println!(
        "Decompiling {} {} with Mathpix (most-cited first)...",
        total.to_string().cyan().bold(),
        if include_all {
            "PDFs"
        } else {
            "non-arXiv journal/conference PDFs"
        }
    );
    let start = Instant::now();
    let pb = ProgressBar::new(total as u64);
    pb.set_style(progress_bar_style());

    let mut ok_count = 0usize;
    let mut cached_count = 0usize;
    let mut fail_count = 0usize;
    let mut pages_consumed = 0u64;

    for (_lib_c, _glob_c, _no_text, _year, doc) in ranked {
        if let Some(cap) = max_pages {
            let est = mouse_core::mathpix::estimate_pdf_pages(&doc.file_path);
            if pages_consumed.saturating_add(est) > cap {
                pb.println(format!(
                    "  {} Stopped: --max-pages cap ({cap}) reached ({pages_consumed} used, next doc ~{est} pages).",
                    "⚠".yellow()
                ));
                break;
            }
        }

        pb.set_message(doc.title.clone());
        match engine.mathpix_decompile_pdf(&doc, force) {
            Ok((_, res)) => {
                ok_count += 1;
                if res.cached {
                    cached_count += 1;
                } else {
                    pages_consumed += res.num_pages;
                }
            }
            Err(mouse_core::MathpixError::MonthlyQuotaExceeded {
                month,
                used,
                limit,
                needed,
            }) => {
                pb.println(format!(
                    "  {} Stopped: Mathpix monthly quota exceeded for {month} ({used}/{limit} used, next doc needs {needed} pages).",
                    "⚠".yellow()
                ));
                break;
            }
            Err(e) => {
                fail_count += 1;
                pb.println(format!("  {} {}: {}", "⚠".yellow(), doc.file_name, e));
            }
        }
        pb.inc(1);
    }

    pb.finish_with_message("Mathpix OCR completed");
    let updated_usage = mouse_core::current_mathpix_usage();
    println!(
        "{} Mathpix OCR Finished in {:.2}s:",
        "✓".green().bold(),
        start.elapsed().as_secs_f64()
    );
    println!(
        "  • Decompiled (.mmd):   {} ({} cached, {} pages billed this run)",
        ok_count.to_string().green().bold(),
        cached_count,
        pages_consumed
    );
    println!(
        "  • Monthly quota ({}): {} / {} pages used ({} remaining)",
        updated_usage.month,
        updated_usage.pages_used,
        updated_usage.page_limit,
        updated_usage.remaining_pages()
    );
    if fail_count > 0 {
        println!(
            "  • Failures:            {}",
            fail_count.to_string().yellow()
        );
    }

    Ok(())
}

async fn run_embed_step(
    database: &Database,
    engine: &Arc<MetadataEngine>,
    concurrency: usize,
    batch_size: Option<usize>,
    force: bool,
    limit: Option<usize>,
    target_id: Option<&str>,
) -> Result<bool, Box<dyn std::error::Error>> {
    if !engine.has_embedding_client() {
        return Err(
            "No OPENROUTER_API_KEY, GEMINI_API_KEY, or GOOGLE_API_KEY found in environment, keyring, .env, or ~/.mouse/.env."
                .into(),
        );
    }

    let workers = concurrency.max(1);
    let eff_batch_size = batch_size
        .unwrap_or(mouse_core::DEFAULT_EMBED_BATCH_SIZE)
        .max(1);
    let provider_label = engine.embedding_provider_name().unwrap_or("Gemini");

    println!(
        "\n{} Step: {} Vector Embeddings ({}, {}-d, {}k ctx, {} concurrent workers)",
        "🌐".cyan(),
        provider_label,
        mouse_core::EMBEDDING_MODEL_ID,
        mouse_core::EMBEDDING_DIM,
        mouse_core::MAX_CONTEXT_TOKENS / 1024,
        workers
    );

    let embedded_ids = database.get_embedded_document_ids()?;
    let all = database.get_all_documents().unwrap_or_default();
    let needle = target_id.map(|s| s.trim().to_ascii_lowercase());
    let mut targets: Vec<Document> = all
        .into_iter()
        .filter(|d| {
            if let Some(ref q) = needle {
                if d.id.to_ascii_lowercase() != *q && !d.title.to_ascii_lowercase().contains(q) {
                    return false;
                }
            }
            force || !embedded_ids.contains(&d.id)
        })
        .collect();

    if let Some(lim) = limit {
        targets.truncate(lim);
    }

    let total = targets.len();
    if total == 0 {
        println!(
            "{}",
            "✓ All documents already have gemini-embedding-2 chunks in SQLite.".green()
        );
        return Ok(false);
    }

    println!(
        "Generating non-averaged chunk embeddings for {} documents...",
        total.to_string().cyan().bold()
    );
    let start = Instant::now();
    let pb = ProgressBar::new(total as u64);
    pb.set_style(progress_bar_style());

    let mut success_count = 0usize;
    let mut fail_count = 0usize;

    let sem = Arc::new(tokio::sync::Semaphore::new(workers));
    let mut join_set = tokio::task::JoinSet::new();

    for doc in targets {
        let permit = sem.clone().acquire_owned().await?;
        let engine_clone = engine.clone();
        join_set.spawn(async move {
            let _permit = permit;
            let title = doc.title.clone();
            let res = tokio::task::spawn_blocking(move || {
                engine_clone.generate_and_store_embedding_with_batch_size(&doc, eff_batch_size)
            })
            .await
            .unwrap_or_else(|e| Err(mouse_core::EngineError::Extractor(e.to_string())));
            (title, res)
        });
    }

    while let Some(joined) = join_set.join_next().await {
        match joined {
            Ok((title, Ok(_))) => {
                success_count += 1;
                pb.set_message(truncate_msg(&title, 60));
            }
            Ok((title, Err(e))) => {
                tracing::warn!("Failed to generate Gemini embedding for {}: {e}", title);
                pb.println(format!(
                    "  {} {}: {}",
                    "⚠️".yellow(),
                    truncate_msg(&title, 45),
                    e
                ));
                fail_count += 1;
            }
            Err(e) => {
                tracing::warn!("Embedding worker panicked: {e}");
                fail_count += 1;
            }
        }
        pb.inc(1);
    }

    pb.finish_with_message("Embeddings generation completed");
    let total_chunks = database
        .count_document_chunks(Some(mouse_core::EMBEDDING_MODEL_ID))
        .unwrap_or(0);
    println!(
        "{} Vector Embeddings Finished in {:.2}s:",
        "✓".green().bold(),
        start.elapsed().as_secs_f64()
    );
    println!(
        "  • Stored in SQLite ({}, {}-d, {} total chunks): {}",
        mouse_core::EMBEDDING_MODEL_ID,
        mouse_core::EMBEDDING_DIM,
        total_chunks,
        success_count.to_string().green().bold()
    );
    if fail_count > 0 {
        println!(
            "  • Failed embeddings:  {}",
            fail_count.to_string().yellow()
        );
    }

    println!(
        "\n{} Recomputing 2D FIt-SNE Projections in Pure Rust...",
        "🗺️".cyan()
    );
    let projected = match database.recompute_projections_fit_sne(None) {
        Ok(count) => {
            println!(
                "{} Recomputed 2D projections & KMeans clusters for {} documents",
                "✓".green().bold(),
                count.to_string().green().bold()
            );
            true
        }
        Err(e) => {
            eprintln!("Warning: Failed to recompute projections: {e}");
            false
        }
    };

    Ok(projected)
}

async fn run_project_step(
    database: &Database,
    min_citations: usize,
    skip_semantic: bool,
) -> Result<(), Box<dyn std::error::Error>> {
    if !skip_semantic {
        println!(
            "\n{} Step: Recomputing 2D FIt-SNE Semantic Projections in Pure Rust (gemini-embedding-2, 768-d)...",
            "🗺️".cyan()
        );
        let db_sem = database.clone();
        let count_sem =
            tokio::task::spawn_blocking(move || db_sem.recompute_projections_fit_sne(None))
                .await
                .map_err(|e| format!("Semantic projection task failed: {e}"))??;
        println!(
            "{} Successfully projected and clustered {} semantic library documents in SQLite",
            "✓".green().bold(),
            count_sem.to_string().cyan().bold()
        );
    }

    let emb_provider = mouse_core::find_llm_credential()
        .map(|c| c.provider.display_name())
        .unwrap_or("Gemini");
    println!(
        "\n{} Step: Computing Reference Landscape Embeddings with {} gemini-embedding-2 768-d (min citations: {})...",
        "🧠".cyan(),
        emb_provider,
        min_citations
    );
    let db_ref = database.clone();
    let count_ref = tokio::task::spawn_blocking(move || {
        mouse_core::run_blocking_safe(move || {
            db_ref.recompute_reference_landscape_fastembed(min_citations)
        })
    })
    .await
    .map_err(|e| format!("Reference landscape projection task failed: {e}"))??;
    println!(
        "{} Successfully projected and clustered {} reference landscape items in SQLite",
        "✓".green().bold(),
        count_ref.to_string().cyan().bold()
    );

    Ok(())
}

fn print_status(database: &Database) -> Result<(), Box<dyn std::error::Error>> {
    let stats = database.get_library_stats()?;
    let total = stats.total_documents;

    println!(
        "\n{}",
        "══════════════════════════════════════════════════════════".cyan()
    );
    println!(
        "              {} {}",
        "🐭 MOUSE LIBRARY STATUS".cyan().bold(),
        "(SQLite)".dimmed()
    );
    println!(
        "{}\n",
        "══════════════════════════════════════════════════════════".cyan()
    );

    println!(
        "  {} {}",
        "Total Documents in DB:".bold(),
        total.to_string().green().bold()
    );
    println!();

    let pct = |c: usize| -> String {
        if total == 0 {
            "0.0%".to_string()
        } else {
            format!("{:.1}%", (c as f64 / total as f64) * 100.0)
        }
    };

    let all = database.get_all_documents()?;
    let metadata_ready = all.iter().filter(|d| d.has_metadata()).count();

    println!(
        "  • {} {:>6} ({})",
        "Metadata Extracted:   ".cyan(),
        metadata_ready,
        pct(metadata_ready)
    );
    println!(
        "  • {} {:>6} ({})",
        "Authoritative Enriched:".blue(),
        stats.enriched_documents,
        pct(stats.enriched_documents)
    );
    println!(
        "  • {} {:>6} ({})  [LaTeX .tex: {}]",
        "Fulltext Ready:       ".yellow(),
        stats.fulltext_documents,
        pct(stats.fulltext_documents),
        stats.tex_documents
    );
    println!(
        "  • {} {:>6} ({})  [{} chunks, {}]",
        "Vector Embeddings:    ".magenta(),
        stats.embedded_documents,
        pct(stats.embedded_documents),
        stats.total_chunks,
        stats.embedding_model
    );
    if mouse_core::find_mathpix_credentials().is_some() {
        let usage = mouse_core::current_mathpix_usage();
        println!(
            "  • {} {} / {} pages used in {} ({} rpm limit)",
            "Mathpix OCR Quota:    ".cyan(),
            usage.pages_used,
            usage.page_limit,
            usage.month,
            mouse_core::configured_rate_limit_per_min()
        );
    }
    println!(
        "\n{}",
        "══════════════════════════════════════════════════════════".cyan()
    );

    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use mouse_core::extract_arxiv_query;
    use mouse_core::test_utils::{mock_author, mock_document, mock_reference};

    #[test]
    fn test_extract_arxiv_query_rejects_dois() {
        assert_eq!(extract_arxiv_query("10.1117/12.2611779"), None);
        assert_eq!(
            extract_arxiv_query("https://doi.org/10.1117/12.2611779"),
            None
        );
        assert_eq!(extract_arxiv_query("doi:10.1038/nature12373"), None);
        assert_eq!(
            extract_arxiv_query("1706.03762"),
            Some("1706.03762".to_string())
        );
        assert_eq!(
            extract_arxiv_query("https://arxiv.org/abs/1706.03762v7"),
            Some("1706.03762v7".to_string())
        );
        assert_eq!(
            extract_arxiv_query("hep-th/9901001"),
            Some("hep-th/9901001".to_string())
        );
    }

    #[test]
    fn test_format_document_changes_reports_enriched_fields() {
        let mut before = mock_document("doc1", "Untitled");
        before.authors = vec![mock_author("", "Unknown")];
        before.year = None;
        before.venue = None;
        before.venue_short = None;
        before.doi = None;
        before.arxiv_id = None;
        before.abstract_text = None;
        before.tex_content = None;
        before.references.clear();

        let mut after = before.clone();
        after.title = "Attention Is All You Need".to_string();
        after.authors = vec![
            mock_author("Ashish", "Vaswani"),
            mock_author("Noam", "Shazeer"),
            mock_author("Niki", "Parmar"),
        ];
        after.year = Some(2017);
        after.venue = Some("Advances in Neural Information Processing Systems".to_string());
        after.venue_short = Some("NeurIPS".to_string());
        after.doi = Some("10.5555/3295222.3295349".to_string());
        after.arxiv_id = Some("1706.03762".to_string());
        after.abstract_text = Some("The dominant sequence transduction models.".to_string());
        after.tex_content = Some("\\section{Introduction}".to_string());
        after.references = vec![mock_reference("r1", "Sequence to Sequence")];

        let changes = format_document_changes(&before, &after);
        let joined = changes.join(", ");
        assert!(joined.contains("title (\"Attention Is All You Need\")"));
        assert!(joined.contains("authors (Unknown → Vaswani et al. (3))"));
        assert!(joined.contains("year (? → 2017)"));
        assert!(joined.contains("venue (? → NeurIPS)"));
        assert!(joined.contains("doi (+10.5555/3295222.3295349)"));
        assert!(joined.contains("arxiv (+1706.03762)"));
        assert!(joined.contains("abstract (+42 chars)"));
        assert!(joined.contains("refs (0 → 1)"));
        assert!(joined.contains("fulltext (+LaTeX .tex)"));
    }
}
