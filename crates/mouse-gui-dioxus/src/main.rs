mod styles;

use dioxus::desktop::{Config, LogicalSize, WindowBuilder};
use dioxus::prelude::*;
use mouse_core::{
    bibtex::{generate_bibtex, generate_formatted_citation},
    db::Database,
    metadata_engine::MetadataEngine,
    model::{CitationStyle, Document, FulltextFormat},
    scanner::LibraryScanner,
};
use std::collections::{BTreeMap, HashSet};
use std::sync::Arc;
use std::time::Instant;

fn main() {
    tracing_subscriber::fmt::init();

    let cfg = Config::default().with_window(
        WindowBuilder::new()
            .with_title("Mouse — Alexandria Mouseion (Dioxus Desktop)")
            .with_inner_size(LogicalSize::new(1440.0, 920.0)),
    );

    dioxus::LaunchBuilder::desktop().with_cfg(cfg).launch(App);
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum ViewMode {
    Table,
    Stacked,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Theme {
    Light,
    Dark,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum LibraryFilter {
    All,
    Enriched,
    Unprocessed,
    Starred,
    Duplicates,
}

fn copy_to_clipboard(text: &str) -> bool {
    if let Ok(mut cb) = arboard::Clipboard::new() {
        cb.set_text(text).is_ok()
    } else {
        false
    }
}

/// Helper: Rescan folder from disk, upsert each document into SQLite DB, then reload UI strictly from DB
fn sync_library_with_db(
    db: &Database,
    path: &std::path::Path,
    mut documents: Signal<Vec<Document>>,
    mut selected_id: Signal<Option<String>>,
    mut rescan_feedback: Signal<Option<String>>,
    mut status_msg: Signal<String>,
) {
    let sc = LibraryScanner::new(path);
    let t0 = Instant::now();
    let scanned = sc.scan();
    for doc in &scanned {
        let _ = db.upsert_document(doc);
    }
    let elapsed = t0.elapsed().as_secs_f64() * 1000.0;
    let docs = db.get_all_documents().unwrap_or_default();
    let count = docs.len();
    documents.set(docs);
    if selected_id.read().is_none() {
        selected_id.set(documents.read().first().map(|d| d.id.clone()));
    }
    rescan_feedback.set(Some(format!("✓ Synced ({count} in DB)")));
    status_msg.set(format!("Database synced {count} documents in {elapsed:.1} ms"));
}

/// Helper: Deep-parse and enrich document metadata in background thread, write to SQLite DB, then reload UI from DB
fn enrich_document_and_sync(
    db: Database,
    engine: Arc<MetadataEngine>,
    path: std::path::PathBuf,
    mut documents: Signal<Vec<Document>>,
    mut selected_id: Signal<Option<String>>,
    mut notification: Signal<Option<String>>,
    mut status_msg: Signal<String>,
) {
    let file_name = path
        .file_name()
        .map(|f| f.to_string_lossy().to_string())
        .unwrap_or_else(|| "document".to_string());
    status_msg.set(format!("Enriching metadata for \"{file_name}\"..."));
    notification.set(Some(format!("⏳ Parsing & enriching \"{file_name}\"...")));

    spawn(async move {
        let (tx, rx) = futures_channel::oneshot::channel();
        let path_clone = path.clone();
        let engine_clone = engine.clone();

        std::thread::spawn(move || {
            let res = engine_clone.process_document(&path_clone);
            let _ = tx.send(res);
        });

        match rx.await {
            Ok(Ok(enriched)) => {
                let title = enriched.title.clone();
                let enriched_id = enriched.id.clone();
                let _ = db.upsert_document(&enriched);
                let docs = db.get_all_documents().unwrap_or_default();
                documents.set(docs);
                selected_id.set(Some(enriched_id));
                notification.set(Some(format!("✓ Enriched metadata for \"{title}\"!")));
                status_msg.set(format!("Updated and saved \"{title}\" in database"));
            }
            Ok(Err(e)) => {
                notification.set(Some(format!("Enrichment error: {e}")));
                status_msg.set(format!("Enrichment error: {e}"));
            }
            Err(_) => {
                notification.set(Some("Enrichment task interrupted".into()));
                status_msg.set("Enrichment task interrupted".into());
            }
        }
    });
}

/// Helper: Find first unprocessed paper in SQLite DB, enrich it, and sync DB
fn enrich_next_unprocessed_document(
    db: Database,
    engine: Arc<MetadataEngine>,
    documents: Signal<Vec<Document>>,
    selected_id: Signal<Option<String>>,
    mut notification: Signal<Option<String>>,
    status_msg: Signal<String>,
) {
    let all = db.get_all_documents().unwrap_or_default();
    if let Some(target) = all.iter().find(|d| d.is_unprocessed()) {
        enrich_document_and_sync(
            db,
            engine,
            target.file_path.clone(),
            documents,
            selected_id,
            notification,
            status_msg,
        );
    } else {
        notification.set(Some("All papers in the database are fully enriched!".into()));
    }
}

#[component]
fn App() -> Element {
    // Determine initial directory: experiment dataset if exists, else default documents
    let experiment_dir = LibraryScanner::default_experiment_dir();
    let initial_is_experiment =
        experiment_dir.exists() && experiment_dir != LibraryScanner::default_documents_dir();
    let initial_path = if initial_is_experiment {
        experiment_dir
    } else {
        LibraryScanner::default_documents_dir()
    };

    // Open or initialize SQLite database (~/.mouse/mouse.db)
    // The UI ONLY reads documents from the database.
    let db = use_hook(|| {
        Database::open_default().unwrap_or_else(|_| {
            Database::open_in_memory().expect("in-memory database fallback")
        })
    });
    let metadata_engine = use_hook(|| Arc::new(MetadataEngine::new(db.clone())));


    // Seed database if currently empty (e.g. first app launch)
    let start_load = Instant::now();
    let mut db_docs = db.get_all_documents().unwrap_or_default();
    if db_docs.is_empty() {
        let scanner = LibraryScanner::new(&initial_path);
        let scanned = scanner.scan();
        for doc in &scanned {
            let _ = db.upsert_document(doc);
        }
        db_docs = db.get_all_documents().unwrap_or_default();
    }
    let load_ms = start_load.elapsed().as_secs_f64() * 1000.0;
    let initial_selected_id = db_docs.first().map(|d| d.id.clone());

    // Reactive State
    let mut documents = use_signal(|| db_docs);
    let mut selected_id = use_signal(|| initial_selected_id);
    let mut search_query = use_signal(String::new);
    let mut selected_author = use_signal(|| None::<String>);
    let mut selected_year = use_signal(|| None::<i32>);
    let mut starred_ids = use_signal(HashSet::<String>::new);
    let mut library_filter = use_signal(|| LibraryFilter::All);
    let mut view_mode = use_signal(|| ViewMode::Table);
    let mut theme = use_signal(|| Theme::Light);
    let mut library_path = use_signal(|| initial_path);
    let mut is_experiment_mode = use_signal(|| initial_is_experiment);
    let status_msg = use_signal(|| {
        format!(
            "Loaded {} documents from SQLite database in {:.1} ms",
            documents.read().len(),
            load_ms
        )
    });
    let mut notification = use_signal(|| None::<String>);
    let rescan_feedback = use_signal(|| None::<String>);
    let mut import_feedback = use_signal(|| None::<String>);

    // Document counts & aggregations from DB
    let all_docs = documents.read();
    let enriched_count = all_docs.iter().filter(|d| d.is_enriched()).count();
    let unprocessed_count = all_docs.iter().filter(|d| d.is_unprocessed()).count();
    let total_duplicates: usize = all_docs.iter().map(|d| d.duplicate_count()).sum();
    let total_duplicate_bytes: u64 = all_docs.iter().map(|d| d.duplicate_size_bytes()).sum();
    let docs_with_duplicates: usize = all_docs.iter().filter(|d| d.has_duplicates()).count();

    // Query & Filtering
    let q = search_query.read().trim().to_lowercase();
    let sel_auth = selected_author.read().clone();
    let sel_yr = *selected_year.read();
    let cur_filter = *library_filter.read();
    let starred_set = starred_ids.read().clone();

    let filtered_docs: Vec<Document> = all_docs
        .iter()
        .filter(|d| {
            match cur_filter {
                LibraryFilter::All => {}
                LibraryFilter::Enriched => {
                    if !d.is_enriched() {
                        return false;
                    }
                }
                LibraryFilter::Unprocessed => {
                    if !d.is_unprocessed() {
                        return false;
                    }
                }
                LibraryFilter::Starred => {
                    if !starred_set.contains(&d.id) {
                        return false;
                    }
                }
                LibraryFilter::Duplicates => {
                    if !d.has_duplicates() {
                        return false;
                    }
                }
            }
            if let Some(yr) = sel_yr {
                if d.year != Some(yr) {
                    return false;
                }
            }
            if let Some(ref auth) = sel_auth {
                if !d.authors.iter().any(|a| a.contains(auth)) {
                    return false;
                }
            }
            if !q.is_empty() && !d.matches_query(&q) {
                return false;
            }
            true
        })
        .cloned()
        .collect();

    // Sidebar facet counts
    let mut year_counts: BTreeMap<i32, usize> = BTreeMap::new();
    let mut author_counts: BTreeMap<String, usize> = BTreeMap::new();
    for d in all_docs.iter() {
        if let Some(yr) = d.year {
            *year_counts.entry(yr).or_insert(0) += 1;
        }
        for a in &d.authors {
            *author_counts.entry(a.to_string()).or_insert(0) += 1;
        }
    }

    let mut top_authors: Vec<(String, usize)> = author_counts.into_iter().collect();
    top_authors.sort_by(|a, b| b.1.cmp(&a.1).then_with(|| a.0.cmp(&b.0)));
    let top_authors = top_authors.into_iter().take(12).collect::<Vec<_>>();

    let selected_doc = selected_id
        .read()
        .as_ref()
        .and_then(|id| all_docs.iter().find(|d| &d.id == id).cloned());

    let theme_attr = match *theme.read() {
        Theme::Light => "light",
        Theme::Dark => "dark",
    };

    rsx! {
        style { {styles::APP_CSS} }
        div {
            class: "app-shell",
            "data-theme": "{theme_attr}",

            // Top Header
            header { class: "app-header",
                div { class: "header-row-1",
                    div { class: "brand-section",
                        span { class: "brand-title", "🐭 Mouse" }
                        span { class: "brand-subtitle", "— Alexandria Mouseion" }
                        button {
                            class: "dataset-pill",
                            onclick: {
                                let db = db.clone();
                                move |_| {
                                    let next_mode = !*is_experiment_mode.read();
                                    is_experiment_mode.set(next_mode);
                                    let p = if next_mode {
                                        LibraryScanner::default_experiment_dir()
                                    } else {
                                        LibraryScanner::default_documents_dir()
                                    };
                                    library_path.set(p.clone());
                                    sync_library_with_db(&db, &p, documents, selected_id, rescan_feedback, status_msg);
                                }
                            },
                            if *is_experiment_mode.read() { "🧪 100 Experiment Set" } else { "📚 Full Library (1,400+)" }
                        }
                    }

                    div { class: "header-actions",
                        // Add PDF button: writes info directly to DB, reloads from DB
                        button {
                            class: "btn btn-primary",
                            onclick: {
                                let db = db.clone();
                                move |_| {
                                    if let Some(path) = rfd::FileDialog::new()
                                        .set_title("Select Academic Document PDF")
                                        .add_filter("PDF files", &["pdf", "PDF"])
                                        .pick_file()
                                    {
                                        if let Some(doc) = LibraryScanner::scan_single_file(&path) {
                                            let title = doc.title.clone();
                                            let doc_id = doc.id.clone();
                                            let _ = db.upsert_document(&doc);
                                            documents.set(db.get_all_documents().unwrap_or_default());
                                            selected_id.set(Some(doc_id));
                                            import_feedback.set(Some("✓ Added to DB!".into()));
                                            notification.set(Some(format!("Added \"{title}\" to database!")));
                                        }
                                    }
                                }
                            },
                            if let Some(ref msg) = *import_feedback.read() {
                                "{msg}"
                            } else {
                                "➕ Add PDF..."
                            }
                        }

                        // Open Folder button: scans folder into DB, reloads from DB
                        button {
                            class: "btn",
                            onclick: {
                                let db = db.clone();
                                move |_| {
                                    if let Some(folder) = rfd::FileDialog::new()
                                        .set_title("Select Documents Directory")
                                        .pick_folder()
                                    {
                                        library_path.set(folder.clone());
                                        is_experiment_mode.set(false);
                                        sync_library_with_db(&db, &folder, documents, selected_id, rescan_feedback, status_msg);
                                    }
                                }
                            },
                            "📁 Open Folder..."
                        }

                        // Rescan button: syncs disk folder to SQLite DB, reloads UI from DB
                        button {
                            class: if rescan_feedback.read().is_some() { "btn btn-success" } else { "btn" },
                            onclick: {
                                let db = db.clone();
                                move |_| {
                                    let p = library_path.read().clone();
                                    sync_library_with_db(&db, &p, documents, selected_id, rescan_feedback, status_msg);
                                }
                            },
                            if let Some(ref msg) = *rescan_feedback.read() {
                                "{msg}"
                            } else {
                                "🔄 Sync with DB"
                            }
                        }

                        // Batch action: Enrich Next Unprocessed Document
                        if unprocessed_count > 0 {
                            button {
                                class: "btn",
                                style: "color: var(--badge-enriched-text); background: var(--badge-enriched-bg); border-color: var(--badge-enriched-border); font-weight: 600;",
                                onclick: {
                                    let db = db.clone();
                                    let engine = metadata_engine.clone();
                                    move |_| {
                                        enrich_next_unprocessed_document(db.clone(), engine.clone(), documents, selected_id, notification, status_msg);
                                    }
                                },
                                "⚡ Enrich Next ({unprocessed_count} raw)"
                            }
                        }

                        // View Mode Switcher
                        button {
                            class: if *view_mode.read() == ViewMode::Table { "btn btn-primary" } else { "btn" },
                            onclick: move |_| view_mode.set(ViewMode::Table),
                            "☰ Table"
                        }
                        button {
                            class: if *view_mode.read() == ViewMode::Stacked { "btn btn-primary" } else { "btn" },
                            onclick: move |_| view_mode.set(ViewMode::Stacked),
                            "☷ Stacked"
                        }

                        // Theme toggle
                        button {
                            class: "btn",
                            onclick: move |_| {
                                let next_t = match *theme.read() {
                                    Theme::Light => Theme::Dark,
                                    Theme::Dark => Theme::Light,
                                };
                                theme.set(next_t);
                            },
                            match *theme.read() {
                                Theme::Light => "☀️ Light",
                                Theme::Dark => "🌙 Dark",
                            }
                        }
                    }
                }

                // Header Row 2: Search Bar
                div { class: "header-row-2",
                    div { class: "search-container",
                        span { "🔍" }
                        input {
                            class: "search-input",
                            r#type: "text",
                            placeholder: "Search documents by title, authors, year, journal, arXiv, DOI, citation key, or full text...",
                            value: "{search_query.read()}",
                            oninput: move |evt| search_query.set(evt.value()),
                        }
                        if !search_query.read().is_empty() {
                            button {
                                class: "search-clear-btn",
                                onclick: move |_| search_query.set(String::new()),
                                "✕ Clear"
                            }
                        }
                    }

                    span { class: "results-count",
                        "Showing {filtered_docs.len()} / {all_docs.len()} documents"
                    }
                    if total_duplicates > 0 {
                        button {
                            class: if cur_filter == LibraryFilter::Duplicates { "btn btn-danger" } else { "btn" },
                            style: "padding: 3px 9px; font-size: 11.5px; border-radius: 12px; display: flex; align-items: center; gap: 4px;",
                            onclick: move |_| {
                                if cur_filter == LibraryFilter::Duplicates {
                                    library_filter.set(LibraryFilter::All);
                                } else {
                                    library_filter.set(LibraryFilter::Duplicates);
                                    selected_author.set(None);
                                    selected_year.set(None);
                                }
                            },
                            "⚠️ {total_duplicates} Duplicates ({total_duplicate_bytes as f64 / (1024.0 * 1024.0):.1} MB)"
                        }
                    }
                }
            }

            // Main Body: Sidebar, Content, Inspector
            div { class: "app-body",
                // Sidebar
                aside { class: "app-sidebar",
                    div {
                        div { class: "sidebar-section-title", "Library (SQLite DB)" }
                        // All Documents
                        div {
                            class: if cur_filter == LibraryFilter::All && selected_author.read().is_none() && selected_year.read().is_none() { "sidebar-item active" } else { "sidebar-item" },
                            onclick: move |_| {
                                library_filter.set(LibraryFilter::All);
                                selected_author.set(None);
                                selected_year.set(None);
                            },
                            span { "📚 All Documents" }
                            span { class: "sidebar-badge", "{all_docs.len()}" }
                        }
                        // Enriched & Parsed Documents Filter
                        div {
                            class: if cur_filter == LibraryFilter::Enriched { "sidebar-item active" } else { "sidebar-item" },
                            onclick: move |_| {
                                library_filter.set(LibraryFilter::Enriched);
                                selected_author.set(None);
                                selected_year.set(None);
                            },
                            span { "⚡ Enriched & Parsed" }
                            span {
                                class: "sidebar-badge",
                                style: "background: var(--badge-enriched-bg); color: var(--badge-enriched-text); border: 1px solid var(--badge-enriched-border); font-weight: 600;",
                                "{enriched_count}"
                            }
                        }
                        // Simple / Raw PDFs Filter
                        div {
                            class: if cur_filter == LibraryFilter::Unprocessed { "sidebar-item active" } else { "sidebar-item" },
                            onclick: move |_| {
                                library_filter.set(LibraryFilter::Unprocessed);
                                selected_author.set(None);
                                selected_year.set(None);
                            },
                            span { "📄 Raw / Simple PDFs" }
                            span {
                                class: "sidebar-badge",
                                style: "background: var(--badge-unprocessed-bg); color: var(--badge-unprocessed-text); border: 1px solid var(--badge-unprocessed-border); font-weight: 600;",
                                "{unprocessed_count}"
                            }
                        }
                        // Starred Documents
                        div {
                            class: if cur_filter == LibraryFilter::Starred { "sidebar-item active" } else { "sidebar-item" },
                            onclick: move |_| {
                                library_filter.set(LibraryFilter::Starred);
                                selected_author.set(None);
                                selected_year.set(None);
                            },
                            span { "⭐ Starred Documents" }
                            span { class: "sidebar-badge", "{starred_ids.read().len()}" }
                        }
                        // Duplicates
                        if docs_with_duplicates > 0 {
                            div {
                                class: if cur_filter == LibraryFilter::Duplicates { "sidebar-item active" } else { "sidebar-item" },
                                onclick: move |_| {
                                    library_filter.set(LibraryFilter::Duplicates);
                                    selected_author.set(None);
                                    selected_year.set(None);
                                },
                                span { "⚠️ With Duplicates" }
                                span { class: "sidebar-badge", style: "background: #FEE2E2; color: #B91C1C;", "{docs_with_duplicates}" }
                            }
                        }
                    }

                    // Years Section
                    div {
                        div { class: "sidebar-section-title", "Published Year" }
                        for (&yr, &cnt) in year_counts.iter().rev().take(8) {
                            div {
                                class: if *selected_year.read() == Some(yr) { "sidebar-item active" } else { "sidebar-item" },
                                onclick: move |_| {
                                    if *selected_year.read() == Some(yr) {
                                        selected_year.set(None);
                                    } else {
                                        selected_year.set(Some(yr));
                                    }
                                },
                                span { "{yr}" }
                                span { class: "sidebar-badge", "{cnt}" }
                            }
                        }
                    }

                    // Authors Section
                    div {
                        div { class: "sidebar-section-title", "Top Authors" }
                        for (auth, cnt) in top_authors {
                            {
                                let auth_clone = auth.clone();
                                let is_active = selected_author.read().as_ref() == Some(&auth);
                                rsx! {
                                    div {
                                        class: if is_active { "sidebar-item active" } else { "sidebar-item" },
                                        onclick: move |_| {
                                            if selected_author.read().as_ref() == Some(&auth_clone) {
                                                selected_author.set(None);
                                            } else {
                                                selected_author.set(Some(auth_clone.clone()));
                                            }
                                        },
                                        span { style: "max-width: 170px; overflow: hidden; text-overflow: ellipsis; white-space: nowrap;", "{auth}" }
                                        span { class: "sidebar-badge", "{cnt}" }
                                    }
                                }
                            }
                        }
                    }
                }

                // Central Main Documents Content
                main { class: "app-content",
                    if *view_mode.read() == ViewMode::Table {
                        div { class: "table-container",
                            table { class: "doc-table",
                                thead {
                                    tr {
                                        th { style: "width: 36px;", "★" }
                                        th { "Document Title" }
                                        th { "Authors" }
                                        th { style: "width: 60px;", "Year" }
                                        th { style: "width: 170px;", "Status / Source" }
                                        th { style: "width: 80px;", "Size" }
                                    }
                                }
                                tbody {
                                    for doc in filtered_docs.iter() {
                                        {
                                            let doc_id = doc.id.clone();
                                            let is_sel = selected_id.read().as_ref() == Some(&doc_id);
                                            let is_star = starred_ids.read().contains(&doc_id);
                                            let doc_clone = doc.clone();
                                            let doc_open = doc.clone();
                                            let mb = doc.file_size_bytes as f64 / (1024.0 * 1024.0);

                                            rsx! {
                                                tr {
                                                    key: "{doc_id}",
                                                    class: if is_sel { "selected" } else { "" },
                                                    onclick: move |_| {
                                                        selected_id.set(Some(doc_id.clone()));
                                                    },
                                                    ondoubleclick: move |_| {
                                                        if let Err(e) = doc_open.open_in_system_viewer() {
                                                            notification.set(Some(format!("Error opening PDF: {e}")));
                                                        } else {
                                                            notification.set(Some(format!("Opened {}", doc_open.file_name)));
                                                        }
                                                    },
                                                    td {
                                                        onclick: move |e| {
                                                            e.stop_propagation();
                                                            let mut stars = starred_ids.write();
                                                            if stars.contains(&doc_clone.id) {
                                                                stars.remove(&doc_clone.id);
                                                            } else {
                                                                stars.insert(doc_clone.id.clone());
                                                            }
                                                        },
                                                        if is_star { "⭐" } else { "☆" }
                                                    }
                                                    td { class: "doc-title-cell",
                                                        span { "{doc.title}" }
                                                        if doc.has_duplicates() {
                                                            span { class: "badge badge-duplicate", style: "margin-left: 6px; font-size: 10.5px;",
                                                                "{doc.duplicate_count()} dupes"
                                                            }
                                                        }
                                                    }
                                                    td { class: "doc-authors-cell", "{doc.display_authors()}" }
                                                    td {
                                                        if let Some(yr) = doc.year {
                                                            span { class: "badge badge-year", "{yr}" }
                                                        }
                                                    }
                                                    td {
                                                        div { style: "display: flex; gap: 4px; align-items: center; flex-wrap: wrap;",
                                                            if doc.is_enriched() {
                                                                span { class: "badge badge-enriched", "⚡ Enriched" }
                                                            } else {
                                                                span { class: "badge badge-unprocessed", "📄 Raw PDF" }
                                                            }
                                                            if let Some(ref aid) = doc.arxiv_id {
                                                                span { class: "badge badge-arxiv", "arXiv:{aid}" }
                                                            } else if doc.doi.is_some() {
                                                                span { class: "badge badge-doi", "DOI" }
                                                            }
                                                            if !doc.references.is_empty() {
                                                                span { class: "badge badge-year", "{doc.references.len()} refs" }
                                                            }
                                                        }
                                                    }
                                                    td { style: "color: var(--text-muted); font-size: 12px;", "{mb:.1} MB" }
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    } else {
                        // Stacked Cards View
                        div { class: "stacked-list",
                            for doc in filtered_docs.iter() {
                                {
                                    let doc_id = doc.id.clone();
                                    let is_sel = selected_id.read().as_ref() == Some(&doc_id);
                                    let doc_open = doc.clone();
                                    let mb = doc.file_size_bytes as f64 / (1024.0 * 1024.0);

                                    rsx! {
                                        div {
                                            key: "{doc_id}",
                                            class: if is_sel { "stacked-card selected" } else { "stacked-card" },
                                            onclick: move |_| selected_id.set(Some(doc_id.clone())),
                                            ondoubleclick: move |_| {
                                                if let Err(e) = doc_open.open_in_system_viewer() {
                                                    notification.set(Some(format!("Error opening PDF: {e}")));
                                                } else {
                                                    notification.set(Some(format!("Opened {}", doc_open.file_name)));
                                                }
                                            },
                                            div { class: "card-title",
                                                span { "{doc.title}" }
                                                if doc.has_duplicates() {
                                                    span { class: "badge badge-duplicate", style: "margin-left: 6px; font-size: 10.5px;",
                                                        "{doc.duplicate_count()} dupes"
                                                    }
                                                }
                                                div { style: "margin-left: auto; display: flex; gap: 4px; align-items: center;",
                                                    if doc.is_enriched() {
                                                        span { class: "badge badge-enriched", "⚡ Enriched" }
                                                    } else {
                                                        span { class: "badge badge-unprocessed", "📄 Raw PDF" }
                                                    }
                                                    if let Some(ref aid) = doc.arxiv_id {
                                                        span { class: "badge badge-arxiv", "arXiv:{aid}" }
                                                    } else if doc.doi.is_some() {
                                                        span { class: "badge badge-doi", "DOI" }
                                                    }
                                                    if let Some(yr) = doc.year {
                                                        span { class: "badge badge-year", "{yr}" }
                                                    }
                                                }
                                            }
                                            div { class: "card-meta",
                                                span { style: "font-weight: 500;", "{doc.display_authors()}" }
                                                span { "•" }
                                                span { "{doc.file_name} ({mb:.1} MB)" }
                                                if let Some(ref v) = doc.venue {
                                                    span { "•" }
                                                    span { style: "color: var(--text-muted);", "{v}" }
                                                }
                                                if !doc.references.is_empty() {
                                                    span { "•" }
                                                    span { style: "color: var(--accent); font-weight: 500;", "{doc.references.len()} refs" }
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                // Inspector Panel (Right)
                aside { class: "app-inspector",
                    if let Some(doc) = selected_doc {
                        div { class: "inspector-header-section",
                            div { class: "inspector-title", "{doc.title}" }
                            div { class: "inspector-authors",
                                span { "{doc.display_authors()}" }
                                if doc.has_et_al {
                                    span { class: "badge badge-year", style: "margin-left: 6px;", "et al." }
                                }
                            }
                        }

                        // Processing Status & Metadata Health Card
                        {
                            if doc.is_enriched() {
                                let path = doc.file_path.clone();
                                let format_label = match doc.fulltext_format {
                                    FulltextFormat::None => "Plain text".to_string(),
                                    other => other.to_string(),
                                };
                                rsx! {
                                    div { class: "status-card-enriched",
                                        div { class: "status-card-title",
                                            span { "⚡ Fully Enriched & Parsed" }
                                            button {
                                                class: "btn",
                                                style: "padding: 2px 8px; font-size: 11px; font-weight: 600;",
                                                onclick: {
                                                    let db = db.clone();
                                                    let engine = metadata_engine.clone();
                                                    let p = path.clone();
                                                    move |_| {
                                                        enrich_document_and_sync(db.clone(), engine.clone(), p.clone(), documents, selected_id, notification, status_msg);
                                                    }
                                                },
                                                "🔄 Re-enrich"
                                            }
                                        }
                                        div { class: "status-card-desc",
                                            "Deep fulltext extracted, venue normalized, identifiers verified, and bibliography linked."
                                        }
                                        div { class: "status-chips-row",
                                            span { class: "status-chip",
                                                "📄 {doc.abstract_text.as_ref().map(|a| a.split_whitespace().count()).unwrap_or(0)} words abstract"
                                            }
                                            span { class: "status-chip",
                                                "🔗 {doc.references.len()} references parsed"
                                            }
                                            span { class: "status-chip",
                                                "Format: {format_label}"
                                            }
                                            if let Some(ref v) = doc.venue {
                                                span { class: "status-chip", "Venue: {v}" }
                                            }
                                            if let Some(ref p) = doc.publisher {
                                                span { class: "status-chip", "Publisher: {p}" }
                                            }
                                        }
                                    }
                                }
                            } else {
                                let path = doc.file_path.clone();
                                rsx! {
                                    div { class: "status-card-unprocessed",
                                        div { class: "status-card-title",
                                            span { "📄 Raw / Unprocessed PDF" }
                                            span { class: "badge badge-unprocessed", "Basic Heuristics Only" }
                                        }
                                        div { class: "status-card-desc",
                                            "This paper only has filename heuristics. Deep fulltext extraction, CrossRef/arXiv lookup, and citation graph extraction have not been run."
                                        }
                                        div { style: "margin-top: 8px;",
                                            button {
                                                class: "btn btn-primary",
                                                style: "width: 100%; font-size: 12px; font-weight: 600; padding: 6px 10px;",
                                                onclick: {
                                                    let db = db.clone();
                                                    let engine = metadata_engine.clone();
                                                    let p = path.clone();
                                                    move |_| {
                                                        enrich_document_and_sync(db.clone(), engine.clone(), p.clone(), documents, selected_id, notification, status_msg);
                                                    }
                                                },
                                                "⚡ Enrich Metadata Now (Deep Parse & Resolve)"
                                            }
                                        }
                                    }
                                }
                            }
                        }

                        // Duplicate alert card if duplicate files exist on disk
                        {
                            if doc.has_duplicates() {
                                let doc_id = doc.id.clone();
                                let dup_count = doc.duplicate_count();
                                let dup_size_mb = doc.duplicate_size_bytes() as f64 / (1024.0 * 1024.0);
                                let dup_paths = doc.duplicate_paths.clone();
                                let db_dup = db.clone();
                                rsx! {
                                    div { class: "duplicate-alert-box",
                                        div { style: "display: flex; align-items: center; justify-content: space-between; margin-bottom: 6px;",
                                            div { style: "font-weight: 600; color: #DC2626; font-size: 12.5px; display: flex; align-items: center; gap: 5px;",
                                                span { "⚠️" }
                                                span { "{dup_count} Duplicate File(s) on Disk" }
                                            }
                                            span { class: "badge badge-duplicate", "{dup_size_mb:.1} MB" }
                                        }
                                        div { style: "font-size: 11.5px; color: var(--text-secondary); margin-bottom: 8px;",
                                            "Duplicate copies on disk were merged by fingerprint. Delete extra files from disk and update the database:"
                                        }
                                        div { style: "display: flex; flex-direction: column; gap: 4px; margin-bottom: 10px;",
                                            for p in dup_paths {
                                                div {
                                                    style: "font-size: 11px; padding: 4px 6px; background: var(--bg-panel); border: 1px solid var(--border); border-radius: 4px; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; color: var(--text-muted);",
                                                    title: "{p.to_string_lossy()}",
                                                    "📄 {p.file_name().map(|n| n.to_string_lossy().to_string()).unwrap_or_else(|| p.to_string_lossy().to_string())}"
                                                }
                                            }
                                        }
                                        button {
                                            class: "btn btn-danger",
                                            style: "width: 100%; padding: 7px 10px; font-size: 12px; cursor: pointer;",
                                            onclick: move |_| {
                                                if let Some(mut target) = db_dup.get_document(&doc_id).ok().flatten() {
                                                    match target.remove_duplicate_files_from_disk() {
                                                        Ok((cnt, freed)) => {
                                                            let freed_mb = freed as f64 / (1024.0 * 1024.0);
                                                            let _ = db_dup.upsert_document(&target);
                                                            documents.set(db_dup.get_all_documents().unwrap_or_default());
                                                            notification.set(Some(format!("✓ Deleted {cnt} duplicates (freed {freed_mb:.1} MB)!")));
                                                        }
                                                        Err(e) => {
                                                            notification.set(Some(format!("Error deleting duplicates: {e}")));
                                                        }
                                                    }
                                                }
                                            },
                                            "🗑 Delete {dup_count} Duplicate File(s) from Disk"
                                        }
                                    }
                                }
                            } else {
                                rsx! {}
                            }
                        }

                        // Primary Action Button: Open PDF
                        {
                            let doc_open = doc.clone();
                            rsx! {
                                button {
                                    class: "btn btn-primary",
                                    style: "width: 100%; padding: 8px 12px; font-size: 13px;",
                                    onclick: move |_| {
                                        if let Err(e) = doc_open.open_in_system_viewer() {
                                            notification.set(Some(format!("Failed to open PDF: {e}")));
                                        } else {
                                            notification.set(Some(format!("Opened {}", doc_open.file_name)));
                                        }
                                    },
                                    "📖 Open PDF in System Viewer"
                                }
                            }
                        }

                        // Citations Quick Copy Row
                        div { class: "inspector-actions-row",
                            {
                                let bib = generate_bibtex(&doc);
                                rsx! {
                                    button {
                                        class: "btn",
                                        onclick: move |_| {
                                            copy_to_clipboard(&bib);
                                            notification.set(Some("BibTeX copied to clipboard!".into()));
                                        },
                                        "📋 BibTeX"
                                    }
                                }
                            }
                            {
                                let apa = generate_formatted_citation(&doc, CitationStyle::Apa);
                                rsx! {
                                    button {
                                        class: "btn",
                                        onclick: move |_| {
                                            copy_to_clipboard(&apa);
                                            notification.set(Some("APA citation copied!".into()));
                                        },
                                        "📋 APA"
                                    }
                                }
                            }
                            {
                                let ieee = generate_formatted_citation(&doc, CitationStyle::Ieee);
                                rsx! {
                                    button {
                                        class: "btn",
                                        onclick: move |_| {
                                            copy_to_clipboard(&ieee);
                                            notification.set(Some("IEEE citation copied!".into()));
                                        },
                                        "📋 IEEE"
                                    }
                                }
                            }
                            {
                                let path = doc.file_path.clone();
                                let db = db.clone();
                                let engine = metadata_engine.clone();
                                rsx! {
                                    button {
                                        class: "btn",
                                        style: "color: var(--accent); font-weight: 600;",
                                        onclick: move |_| {
                                            enrich_document_and_sync(db.clone(), engine.clone(), path.clone(), documents, selected_id, notification, status_msg);
                                        },
                                        "⚡ Enrich"
                                    }
                                }
                            }
                        }

                        // Full Metadata Section
                        div {
                            div { class: "sidebar-section-title", "Document Metadata" }
                            table { class: "meta-table",
                                tbody {
                                    tr {
                                        td { class: "meta-label", "Key" }
                                        td { class: "meta-value",
                                            span { class: "meta-code-val", "{doc.citation_key()}" }
                                            {
                                                let key_str = doc.citation_key();
                                                rsx! {
                                                    button {
                                                        class: "search-clear-btn",
                                                        style: "margin-left: 6px;",
                                                        onclick: move |_| {
                                                            copy_to_clipboard(&key_str);
                                                            notification.set(Some("Citation key copied!".into()));
                                                        },
                                                        "📋"
                                                    }
                                                }
                                            }
                                        }
                                    }
                                    tr {
                                        td { class: "meta-label", "Authors" }
                                        td { class: "meta-value",
                                            "{doc.author_names().join(\", \")}"
                                            if doc.has_et_al {
                                                span { style: "color: var(--text-muted); font-style: italic; margin-left: 4px;", "and others" }
                                            }
                                        }
                                    }
                                    if let Some(yr) = doc.year {
                                        tr {
                                            td { class: "meta-label", "Year" }
                                            td { class: "meta-value", "{yr}" }
                                        }
                                    }
                                    if let Some(ref v) = doc.venue {
                                        tr {
                                            td { class: "meta-label", "Venue" }
                                            td { class: "meta-value", "{v}" }
                                        }
                                    }
                                    if let Some(ref publ) = doc.publisher {
                                        tr {
                                            td { class: "meta-label", "Publisher" }
                                            td { class: "meta-value", "{publ}" }
                                        }
                                    }
                                    if let Some(ref j) = doc.journal {
                                        tr {
                                            td { class: "meta-label", "Journal" }
                                            td { class: "meta-value", "{j}" }
                                        }
                                    }
                                    if let Some(ref aid) = doc.arxiv_id {
                                        {
                                            let aid_clone = aid.clone();
                                            rsx! {
                                                tr {
                                                    td { class: "meta-label", "arXiv" }
                                                    td { class: "meta-value",
                                                        button {
                                                            class: "btn",
                                                            style: "padding: 2px 7px; font-size: 11px;",
                                                            onclick: move |_| {
                                                                let _ = opener::open(&format!("https://arxiv.org/abs/{aid_clone}"));
                                                            },
                                                            "arXiv:{aid} ↗"
                                                        }
                                                    }
                                                }
                                            }
                                        }
                                    }
                                    if let Some(ref doi) = doc.doi {
                                        {
                                            let doi_clone = doi.clone();
                                            rsx! {
                                                tr {
                                                    td { class: "meta-label", "DOI" }
                                                    td { class: "meta-value",
                                                        button {
                                                            class: "btn",
                                                            style: "padding: 2px 7px; font-size: 11px;",
                                                            onclick: move |_| {
                                                                let _ = opener::open(&format!("https://doi.org/{doi_clone}"));
                                                            },
                                                            "{doi} ↗"
                                                        }
                                                    }
                                                }
                                            }
                                        }
                                    }
                                    tr {
                                        td { class: "meta-label", "File" }
                                        td { class: "meta-value", "{doc.file_name}" }
                                    }
                                    tr {
                                        td { class: "meta-label", "Size" }
                                        td { class: "meta-value",
                                            "{doc.file_size_bytes as f64 / (1024.0 * 1024.0):.2} MB ({doc.file_size_bytes} bytes)"
                                        }
                                    }
                                    tr {
                                        td { class: "meta-label", "Location" }
                                        td { class: "meta-value",
                                            div { style: "display: flex; align-items: center; justify-content: space-between;",
                                                span { style: "overflow: hidden; text-overflow: ellipsis; white-space: nowrap; max-width: 220px; font-size: 11.5px; color: var(--text-muted);",
                                                    "{doc.file_path.to_string_lossy()}"
                                                }
                                                {
                                                    let p = doc.file_path.to_string_lossy().to_string();
                                                    rsx! {
                                                        button {
                                                            class: "search-clear-btn",
                                                            onclick: move |_| {
                                                                copy_to_clipboard(&p);
                                                                notification.set(Some("Path copied to clipboard!".into()));
                                                            },
                                                            "📋"
                                                        }
                                                    }
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }

                        // Parsed References Graph Section
                        if !doc.references.is_empty() {
                            div {
                                div { class: "sidebar-section-title", "Parsed References ({doc.references.len()})" }
                                div { style: "max-height: 220px; overflow-y: auto; display: flex; flex-direction: column; gap: 6px; padding: 2px 0;",
                                    for (i, r) in doc.references.iter().enumerate() {
                                        div {
                                            key: "{i}",
                                            style: "font-size: 11.5px; padding: 6px 8px; background: var(--bg-app); border: 1px solid var(--border); border-radius: 4px; line-height: 1.35;",
                                            div { style: "font-weight: 500; color: var(--text-primary);", "{r.display_citation()}" }
                                            if r.doi.is_some() || r.arxiv_id.is_some() {
                                                div { style: "margin-top: 4px; display: flex; gap: 4px;",
                                                    if let Some(ref r_doi) = r.doi {
                                                        span { class: "badge badge-doi", style: "font-size: 10px;", "DOI: {r_doi}" }
                                                    }
                                                    if let Some(ref r_aid) = r.arxiv_id {
                                                        span { class: "badge badge-arxiv", style: "font-size: 10px;", "arXiv: {r_aid}" }
                                                    }
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }

                        // Text Content / Abstract Snippet Box
                        div {
                            div { class: "sidebar-section-title", "Document Text / Abstract Snippet" }
                            if let Some(ref txt) = doc.text_content {
                                div { class: "text-preview-box", "{txt}" }
                            } else {
                                {
                                    let path = doc.file_path.clone();
                                    let db = db.clone();
                                    let engine = metadata_engine.clone();
                                    rsx! {
                                        button {
                                            class: "btn",
                                            style: "width: 100%; font-size: 12px;",
                                            onclick: move |_| {
                                                enrich_document_and_sync(db.clone(), engine.clone(), path.clone(), documents, selected_id, notification, status_msg);
                                            },
                                            "⚡ Extract Fulltext & Abstract"
                                        }
                                    }
                                }
                            }
                        }
                    } else {
                        div { style: "margin: auto; text-align: center; color: var(--text-muted); font-size: 14px;",
                            "Select a document to inspect metadata and citations"
                        }
                    }
                }
            }

            // Footer / Status Bar
            footer { class: "app-footer",
                div {
                    if let Some(ref notif) = *notification.read() {
                        span { class: "footer-notification", "✓ {notif}" }
                    } else {
                        span { "{status_msg.read()}" }
                    }
                }
                div {
                    "SQLite Database: ~/.mouse/mouse.db • Dioxus WebKit Desktop"
                }
            }
        }
    }
}
