use clap::{Parser, Subcommand};
use colored::*;
use indicatif::{ProgressBar, ProgressStyle};
use mouse_core::{
    expand_tilde, smart_extract_local, Database, Document, FulltextFormat, MetadataEngine,
};
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::time::Instant;
use walkdir::WalkDir;

#[derive(Parser)]
#[command(name = "mouse")]
#[command(author = "Mouse Contributors")]
#[command(version = "0.1.0")]
#[command(
    about = "🐭 Mouse: AI-first research paper manager & ingestion pipeline",
    long_about = "High-performance CLI for ingesting paper folders, extracting metadata directly from PDF contents, querying CrossRef/arXiv APIs, extracting fulltext, and generating vector embeddings."
)]
struct Cli {
    #[command(subcommand)]
    command: Commands,
}

#[derive(Subcommand)]
enum Commands {
    /// Ingest a folder of PDF papers into the database
    Ingest {
        /// Path to directory containing PDF files (supports ~ expansion)
        path: PathBuf,

        /// Also run all downstream pipeline steps (enrich, fulltext, embed) on ingested documents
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

    /// Query CrossRef and arXiv APIs for authoritative metadata, venues, and references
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

        /// Custom path to SQLite database (default: ~/.mouse/mouse.db)
        #[arg(long)]
        db: Option<PathBuf>,
    },

    /// Extract and resolve missing references using the Smart Reference Locator and Gemini LLM/Vision OCR
    References {
        /// Force re-extracting references even if document already has references
        #[arg(short, long)]
        force: bool,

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

        /// Custom path to SQLite database (default: ~/.mouse/mouse.db)
        #[arg(long)]
        db: Option<PathBuf>,
    },

    /// Extract fulltext content (pdftotext or arXiv .tex source)
    Fulltext {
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

    /// Generate 384-dimensional vector embeddings and index in LanceDB
    Embed {
        /// Force re-generating embeddings even if already generated
        #[arg(short, long)]
        force: bool,

        /// Maximum number of documents to process
        #[arg(short, long)]
        limit: Option<usize>,

        /// Custom path to SQLite database (default: ~/.mouse/mouse.db)
        #[arg(long)]
        db: Option<PathBuf>,
    },

    /// Recompute 2D FIt-SNE projections and semantic clusters using pure Rust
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
        .template("{spinner:.green} [{elapsed_precise}] [{bar:38.cyan/blue}] {pos}/{len} ({percent}%) {per_sec} ETA: {eta} | {msg}")
        .unwrap()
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
                "{} Ingesting PDFs from: {}",
                "🐭 Mouse:".cyan().bold(),
                expanded_path.display().to_string().bold()
            );

            let database = open_db(db.as_deref())?;
            let engine = Arc::new(MetadataEngine::new(database.clone()));

            // Step 1: Discover PDF files
            print!("{} Scanning directory for PDF files...", "→".blue().bold());
            let mut pdf_files = Vec::new();
            if expanded_path.is_file() {
                if expanded_path
                    .extension()
                    .map(|e| e.to_string_lossy().to_lowercase() == "pdf")
                    .unwrap_or(false)
                {
                    pdf_files.push(expanded_path.clone());
                }
            } else {
                for entry in WalkDir::new(&expanded_path)
                    .follow_links(true)
                    .into_iter()
                    .flatten()
                {
                    let p = entry.path();
                    if p.is_file()
                        && p.extension()
                            .map(|e| e.to_string_lossy().to_lowercase() == "pdf")
                            .unwrap_or(false)
                    {
                        pdf_files.push(p.to_path_buf());
                    }
                }
            }
            println!(
                " found {} PDFs.",
                pdf_files.len().to_string().green().bold()
            );

            if pdf_files.is_empty() {
                println!("{}", "No PDF files found to ingest.".yellow());
                return Ok(());
            }

            if let Some(lim) = limit {
                pdf_files.truncate(lim);
                println!(
                    "Limiting ingestion to {} documents.",
                    lim.to_string().cyan()
                );
            }

            // Step 2: Ingestion & local metadata extraction
            let start = Instant::now();
            let total = pdf_files.len();
            let pb = ProgressBar::new(total as u64);
            pb.set_style(progress_bar_style());

            let mut ingested_count = 0;
            let mut skipped_count = 0;
            let mut newly_extracted_docs: Vec<Document> = Vec::new();

            for file in pdf_files {
                let stem = file
                    .file_stem()
                    .map(|s| s.to_string_lossy().to_string())
                    .unwrap_or_default();
                pb.set_message(truncate_msg(&stem, 40));

                let canonical_file = std::fs::canonicalize(&file).unwrap_or_else(|_| file.clone());
                let path_hash = mouse_core::compute_path_hash(&canonical_file);
                let doc_id = format!("{:016x}", path_hash);

                // Extract metadata candidate from PDF
                let parsed = smart_extract_local(&file);

                // Authoritatively check existing in DB by canonical doc_id or same article equivalence
                let existing = database
                    .get_document(&doc_id)
                    .ok()
                    .flatten()
                    .or_else(|| database.find_same_article(&parsed).ok().flatten());
                if let Some(mut existing_doc) = existing {
                    if existing_doc.file_path != file
                        && !existing_doc.duplicate_paths.iter().any(|p| p == &file)
                    {
                        existing_doc.duplicate_paths.push(file.clone());
                        let _ = database.upsert_document(&existing_doc);
                    }
                    if !force && existing_doc.has_metadata() {
                        skipped_count += 1;
                        pb.inc(1);
                        newly_extracted_docs.push(existing_doc);
                        continue;
                    }
                }
                match engine.extract_local_info_and_fulltext(&parsed) {
                    Ok(extracted) => {
                        ingested_count += 1;
                        newly_extracted_docs.push(extracted);
                    }
                    Err(e) => {
                        // Fallback save parsed
                        let _ = database.upsert_document(&parsed);
                        newly_extracted_docs.push(parsed);
                        tracing::warn!("Local fulltext extract warning for {:?}: {e}", file);
                    }
                }
                pb.inc(1);
            }

            pb.finish_with_message("Ingestion completed");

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
                println!(
                    "\n{} Running complete downstream pipeline (--all)...",
                    "→".cyan().bold()
                );
                run_enrich_step(&database, &engine, force, limit).await?;
                run_references_step(&database, &engine, force, limit).await?;
                run_fulltext_step(&database, &engine, force, limit).await?;
                run_embed_step(&database, &engine, force, limit).await?;
            }
        }

        Commands::Enrich {
            gemini,
            references,
            force,
            limit,
            db,
        } => {
            let database = open_db(db.as_deref())?;
            let engine = Arc::new(MetadataEngine::new(database.clone()));
            run_enrich_step(&database, &engine, force, limit).await?;
            if gemini {
                run_gemini_step(&database, &engine, force, limit).await?;
            }
            if references {
                run_references_step(&database, &engine, force, limit).await?;
            }
        }

        Commands::References { force, limit, db } => {
            let database = open_db(db.as_deref())?;
            let engine = Arc::new(MetadataEngine::new(database.clone()));
            run_references_step(&database, &engine, force, limit).await?;
        }

        Commands::Gemini { force, limit, db } => {
            let database = open_db(db.as_deref())?;
            let engine = Arc::new(MetadataEngine::new(database.clone()));
            run_gemini_step(&database, &engine, force, limit).await?;
        }

        Commands::Fulltext { force, limit, db } => {
            let database = open_db(db.as_deref())?;
            let engine = Arc::new(MetadataEngine::new(database.clone()));
            run_fulltext_step(&database, &engine, force, limit).await?;
        }

        Commands::Embed { force, limit, db } => {
            let database = open_db(db.as_deref())?;
            let engine = Arc::new(MetadataEngine::new(database.clone()));
            run_embed_step(&database, &engine, force, limit).await?;
        }

        Commands::Project { min_citations, db } => {
            let database = open_db(db.as_deref())?;
            println!(
                "\n{} Step: Recomputing 2D FIt-SNE Semantic Projections in Pure Rust...",
                "🗺️".cyan()
            );
            let count_sem = database.recompute_projections_fit_sne(None)?;
            println!(
                "{} Successfully projected and clustered {} semantic library documents in SQLite",
                "✓".green().bold(),
                count_sem.to_string().cyan().bold()
            );

            println!(
                "\n{} Step: Computing Reference Landscape Embeddings with local FastEmbed (min citations: {})...",
                "🧠".cyan(),
                min_citations
            );
            let count_ref = database.recompute_reference_landscape_fastembed(min_citations)?;
            println!(
                "{} Successfully projected and clustered {} reference landscape items in SQLite",
                "✓".green().bold(),
                count_ref.to_string().cyan().bold()
            );
        }

        Commands::Status { db } => {
            let database = open_db(db.as_deref())?;
            print_status(&database)?;
        }
    }

    Ok(())
}

async fn run_enrich_step(
    database: &Database,
    engine: &Arc<MetadataEngine>,
    force: bool,
    limit: Option<usize>,
) -> Result<(), Box<dyn std::error::Error>> {
    println!(
        "\n{} Step: Online Enrichment (CrossRef DOI & arXiv API)",
        "🌐".cyan()
    );
    let all = database.get_all_documents().unwrap_or_default();
    let mut targets: Vec<Document> = all
        .into_iter()
        .filter(|d| {
            let needs_venue = d.venue.is_none() || d.venue.as_deref() == Some("");
            let needs_id = (d.doi.is_none() || d.doi.as_deref() == Some(""))
                && (d.arxiv_id.is_none() || d.arxiv_id.as_deref() == Some(""))
                && !d.title.is_empty()
                && d.title != "Untitled";
            let needs_enrich = (d.arxiv_id.is_some() || d.doi.is_some()) && !d.is_enriched();
            let needs_refs = (d.doi.is_some() || d.arxiv_id.is_some()) && d.references.is_empty();
            force || needs_enrich || needs_venue || needs_id || needs_refs
        })
        .collect();

    if let Some(lim) = limit {
        targets.truncate(lim);
    }

    let total = targets.len();
    if total == 0 {
        println!(
            "{}",
            "✓ All eligible documents are already enriched.".green()
        );
        return Ok(());
    }

    println!(
        "Querying APIs for {} eligible documents...",
        total.to_string().cyan().bold()
    );
    let start = Instant::now();
    let pb = ProgressBar::new(total as u64);
    pb.set_style(progress_bar_style());

    let mut success_count = 0;
    let mut fail_count = 0;

    for doc in targets {
        let label = doc
            .doi
            .as_deref()
            .or(doc.arxiv_id.as_deref())
            .unwrap_or(&doc.title);
        pb.set_message(truncate_msg(label, 40));

        match engine.populate_from_identifiers(&doc) {
            Ok(_) => {
                success_count += 1;
            }
            Err(_) => {
                fail_count += 1;
            }
        }
        pb.inc(1);
    }

    pb.finish_with_message("Enrichment completed");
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
) -> Result<(), Box<dyn std::error::Error>> {
    println!(
        "\n{} Step: Gemini LLM Extraction (Front Matter, Abstract, References)",
        "✨".magenta()
    );
    let all = database.get_all_documents().unwrap_or_default();
    let mut targets: Vec<Document> = all
        .into_iter()
        .filter(|d| !d.is_enriched() || force)
        .collect();

    if let Some(lim) = limit {
        targets.truncate(lim);
    }

    let total = targets.len();
    if total == 0 {
        println!(
            "{}",
            "✓ All eligible documents are already enriched.".green()
        );
        return Ok(());
    }

    println!(
        "Querying Gemini LLM for {} documents...",
        total.to_string().magenta().bold()
    );
    let start = Instant::now();
    let pb = ProgressBar::new(total as u64);
    pb.set_style(progress_bar_style());

    let mut success_count = 0;
    let mut fail_count = 0;

    for doc in targets {
        pb.set_message(truncate_msg(&doc.title, 40));

        // Sleep 1.5 seconds between requests to politely respect Gemini API limits
        tokio::time::sleep(tokio::time::Duration::from_millis(1500)).await;

        let engine_clone = engine.clone();
        let doc_clone = doc.clone();
        let res = tokio::task::spawn_blocking(move || engine_clone.extract_with_llm(&doc_clone))
            .await
            .unwrap_or_else(|e| Err(mouse_core::EngineError::Extractor(e.to_string())));

        match res {
            Ok(_) => {
                success_count += 1;
            }
            Err(e) => {
                let err_str = e.to_string();
                if err_str.contains("429") || err_str.contains("ResourceExhausted") {
                    // Backoff on rate limit
                    tokio::time::sleep(tokio::time::Duration::from_secs(5)).await;
                    let engine_retry = engine.clone();
                    let doc_retry = doc.clone();
                    let retry_res = tokio::task::spawn_blocking(move || {
                        engine_retry.extract_with_llm(&doc_retry)
                    })
                    .await
                    .unwrap_or_else(|e| Err(mouse_core::EngineError::Extractor(e.to_string())));

                    if retry_res.is_ok() {
                        success_count += 1;
                    } else {
                        fail_count += 1;
                    }
                } else {
                    fail_count += 1;
                }
            }
        }
        pb.inc(1);
    }

    pb.finish_with_message("Gemini extraction completed");
    println!(
        "{} Gemini LLM Extraction Finished in {:.2}s:",
        "✓".green().bold(),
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

async fn run_references_step(
    database: &Database,
    engine: &Arc<MetadataEngine>,
    force: bool,
    limit: Option<usize>,
) -> Result<(), Box<dyn std::error::Error>> {
    println!(
        "\n{} Step: Smart Reference Extraction (Text Locator & Gemini OCR)",
        "📚".cyan()
    );
    let all = database.get_all_documents().unwrap_or_default();
    let mut targets: Vec<Document> = all
        .into_iter()
        .filter(|d| {
            force || (d.references.is_empty() && !d.tags.iter().any(|t| t == "no_references_found"))
        })
        .collect();

    if let Some(lim) = limit {
        targets.truncate(lim);
    }

    let total = targets.len();
    if total == 0 {
        println!(
            "{}",
            "✓ All eligible documents already have references in the citation graph.".green()
        );
        return Ok(());
    }

    println!(
        "Extracting references for {} documents missing citations...",
        total.to_string().cyan().bold()
    );
    let start = Instant::now();
    let pb = ProgressBar::new(total as u64);
    pb.set_style(progress_bar_style());

    let mut success_count = 0;
    let mut fail_count = 0;
    let mut total_refs_extracted = 0;

    for doc in targets {
        pb.set_message(truncate_msg(&doc.title, 40));

        // Sleep 1.0 second between LLM requests to politely respect Gemini API limits
        tokio::time::sleep(tokio::time::Duration::from_millis(1000)).await;

        let engine_clone = engine.clone();
        let doc_clone = doc.clone();
        let res = tokio::task::spawn_blocking(move || {
            engine_clone.enrich_document_references(&doc_clone)
        })
        .await
        .unwrap_or_else(|e| Err(mouse_core::EngineError::Extractor(e.to_string())));

        match res {
            Ok(enriched) => {
                success_count += 1;
                total_refs_extracted += enriched.references.len();
            }
            Err(e) => {
                let err_str = e.to_string();
                if err_str.contains("429") || err_str.contains("ResourceExhausted") {
                    // Backoff on rate limit
                    tokio::time::sleep(tokio::time::Duration::from_secs(5)).await;
                    let engine_retry = engine.clone();
                    let doc_retry = doc.clone();
                    let retry_res = tokio::task::spawn_blocking(move || {
                        engine_retry.enrich_document_references(&doc_retry)
                    })
                    .await
                    .unwrap_or_else(|e| Err(mouse_core::EngineError::Extractor(e.to_string())));

                    if let Ok(enriched) = retry_res {
                        success_count += 1;
                        total_refs_extracted += enriched.references.len();
                    } else {
                        fail_count += 1;
                        pb.println(format!(
                            "  {} {}: {}",
                            "⚠️".yellow(),
                            truncate_msg(&doc.title, 35),
                            err_str
                        ));
                    }
                } else {
                    fail_count += 1;
                    pb.println(format!(
                        "  {} {}: {}",
                        "⚠️".yellow(),
                        truncate_msg(&doc.title, 35),
                        err_str
                    ));
                }
            }
        }
        pb.inc(1);
    }

    pb.finish_with_message("Reference extraction completed");
    let _ = database.resolve_reference_edges();

    println!(
        "{} Smart Reference Extraction Finished in {:.2}s:",
        "✓".green().bold(),
        start.elapsed().as_secs_f64()
    );
    println!(
        "  • Successfully extracted references for: {}",
        success_count.to_string().green().bold()
    );
    println!(
        "  • Total citations parsed: {}",
        total_refs_extracted.to_string().cyan().bold()
    );
    if fail_count > 0 {
        println!(
            "  • Unresolved or no references section:   {}",
            fail_count.to_string().yellow()
        );
    }

    Ok(())
}

async fn run_fulltext_step(
    database: &Database,
    engine: &Arc<MetadataEngine>,
    force: bool,
    limit: Option<usize>,
) -> Result<(), Box<dyn std::error::Error>> {
    println!(
        "\n{} Step: Fulltext Extraction (pdftotext & arXiv .tex source)",
        "📄".cyan()
    );
    let all = database.get_all_documents().unwrap_or_default();
    let mut targets: Vec<Document> = all
        .into_iter()
        .filter(|d| !d.has_fulltext() || force)
        .collect();

    if let Some(lim) = limit {
        targets.truncate(lim);
    }

    let total = targets.len();
    if total == 0 {
        println!(
            "{}",
            "✓ All documents already have fulltext extracted.".green()
        );
        return Ok(());
    }

    println!(
        "Extracting fulltext for {} documents...",
        total.to_string().cyan().bold()
    );
    let start = Instant::now();
    let pb = ProgressBar::new(total as u64);
    pb.set_style(progress_bar_style());

    let mut tex_count = 0;
    let mut txt_count = 0;
    let mut fail_count = 0;

    for doc in targets {
        pb.set_message(truncate_msg(&doc.title, 40));

        // For arXiv papers, try to fetch LaTeX source
        if doc.is_arxiv() {
            if let Ok(updated) = engine.fetch_arxiv_source_tex(&doc) {
                if updated.tex_content.is_some() {
                    tex_count += 1;
                    pb.inc(1);
                    continue;
                }
            }
        }

        // Fallback to pdftotext
        match engine.extract_pdftotext_only(&doc) {
            Ok(updated) => {
                if updated.pdftotext_content.is_some() {
                    txt_count += 1;
                }
            }
            Err(_) => {
                fail_count += 1;
            }
        }
        pb.inc(1);
    }

    pb.finish_with_message("Fulltext extraction completed");
    println!(
        "{} Fulltext Extraction Finished in {:.2}s:",
        "✓".green().bold(),
        start.elapsed().as_secs_f64()
    );
    println!(
        "  • LaTeX (.tex) sources: {}",
        tex_count.to_string().green().bold()
    );
    println!(
        "  • pdftotext extractions: {}",
        txt_count.to_string().green().bold()
    );
    if fail_count > 0 {
        println!(
            "  • Extraction failures:   {}",
            fail_count.to_string().yellow()
        );
    }

    Ok(())
}

async fn run_embed_step(
    database: &Database,
    engine: &Arc<MetadataEngine>,
    force: bool,
    limit: Option<usize>,
) -> Result<(), Box<dyn std::error::Error>> {
    println!("\n{} Step: LanceDB Vector Embeddings", "🧠".cyan());
    let all = database.get_all_documents().unwrap_or_default();
    let mut targets: Vec<Document> = all
        .into_iter()
        .filter(|d| d.has_fulltext() && (!d.has_embeddings() || force))
        .collect();

    if let Some(lim) = limit {
        targets.truncate(lim);
    }

    let total = targets.len();
    if total == 0 {
        println!(
            "{}",
            "✓ All eligible documents with fulltext already have vector embeddings.".green()
        );
        return Ok(());
    }

    println!(
        "Generating embeddings for {} documents...",
        total.to_string().cyan().bold()
    );
    let start = Instant::now();
    let pb = ProgressBar::new(total as u64);
    pb.set_style(progress_bar_style());

    let mut success_count = 0;
    let mut fail_count = 0;

    for doc in targets {
        pb.set_message(truncate_msg(&doc.title, 40));

        match engine.generate_and_store_embedding(&doc) {
            Ok(_) => {
                success_count += 1;
            }
            Err(e) => {
                tracing::warn!("Failed to generate embedding for {}: {e}", doc.title);
                fail_count += 1;
            }
        }
        pb.inc(1);
    }

    pb.finish_with_message("Embeddings generation completed");
    println!(
        "{} Vector Embeddings Finished in {:.2}s:",
        "✓".green().bold(),
        start.elapsed().as_secs_f64()
    );
    println!(
        "  • Indexed in LanceDB: {}",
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
    match database.recompute_projections_fit_sne(None) {
        Ok(count) => {
            println!(
                "{} Recomputed 2D projections & KMeans clusters for {} documents",
                "✓".green().bold(),
                count.to_string().green().bold()
            );
        }
        Err(e) => {
            eprintln!("Warning: Failed to recompute projections: {e}");
        }
    }

    Ok(())
}

fn print_status(database: &Database) -> Result<(), Box<dyn std::error::Error>> {
    let all = database.get_all_documents()?;
    let total = all.len();

    let metadata_ready = all.iter().filter(|d| d.has_metadata()).count();
    let enriched = all.iter().filter(|d| d.is_enriched()).count();
    let fulltext_ready = all.iter().filter(|d| d.has_fulltext()).count();
    let tex_ready = all
        .iter()
        .filter(|d| d.tex_content.is_some() || d.fulltext_format == FulltextFormat::Tex)
        .count();
    let embeddings_ready = all.iter().filter(|d| d.has_embeddings()).count();

    println!(
        "\n{}",
        "══════════════════════════════════════════════════════════".cyan()
    );
    println!(
        "              {} {}",
        "🐭 MOUSE LIBRARY STATUS".cyan().bold(),
        "(SQLite & LanceDB)".dimmed()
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

    println!(
        "  • {} {:>6} ({})",
        "Metadata Extracted:   ".cyan(),
        metadata_ready,
        pct(metadata_ready)
    );
    println!(
        "  • {} {:>6} ({})",
        "Authoritative Enriched:".blue(),
        enriched,
        pct(enriched)
    );
    println!(
        "  • {} {:>6} ({})  [LaTeX .tex: {}]",
        "Fulltext Ready:       ".yellow(),
        fulltext_ready,
        pct(fulltext_ready),
        tex_ready
    );
    println!(
        "  • {} {:>6} ({})",
        "Vector Embeddings:    ".magenta(),
        embeddings_ready,
        pct(embeddings_ready)
    );
    println!(
        "\n{}",
        "══════════════════════════════════════════════════════════".cyan()
    );

    Ok(())
}
