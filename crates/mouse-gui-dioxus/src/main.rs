mod styles;

use dioxus::desktop::{Config, LogicalSize, WindowBuilder};
use dioxus::prelude::*;
use mouse_core::{
    bibtex::{generate_bibtex, generate_formatted_citation},
    model::{CitationStyle, Document},
    scanner::LibraryScanner,
};
use std::collections::{BTreeMap, HashSet};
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

fn copy_to_clipboard(text: &str) -> bool {
    if let Ok(mut cb) = arboard::Clipboard::new() {
        cb.set_text(text).is_ok()
    } else {
        false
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

    // Load initial documents
    let scanner = LibraryScanner::new(&initial_path);
    let start_scan = Instant::now();
    let initial_docs = scanner.scan();
    let scan_ms = start_scan.elapsed().as_secs_f64() * 1000.0;
    let initial_selected_id = initial_docs.first().map(|d| d.id.clone());

    // Reactive State
    let mut documents = use_signal(|| initial_docs);
    let mut selected_id = use_signal(|| initial_selected_id);
    let mut search_query = use_signal(String::new);
    let mut selected_author = use_signal(|| None::<String>);
    let mut selected_year = use_signal(|| None::<i32>);
    let mut starred_ids = use_signal(HashSet::<String>::new);
    let mut only_starred = use_signal(|| false);
    let mut view_mode = use_signal(|| ViewMode::Table);
    let mut theme = use_signal(|| Theme::Light);
    let mut library_path = use_signal(|| initial_path);
    let mut is_experiment_mode = use_signal(|| initial_is_experiment);
    let mut status_msg = use_signal(|| {
        format!(
            "Indexed {} documents in {:.1} ms",
            documents.read().len(),
            scan_ms
        )
    });
    let mut notification = use_signal(|| None::<String>);
    let mut rescan_feedback = use_signal(|| None::<String>);
    let mut import_feedback = use_signal(|| None::<String>);

    // Helper to rescan
    let mut do_rescan = move || {
        let path = library_path.read().clone();
        let sc = LibraryScanner::new(&path);
        let t0 = Instant::now();
        let new_docs = sc.scan();
        let elapsed = t0.elapsed().as_secs_f64() * 1000.0;
        let count = new_docs.len();
        *documents.write() = new_docs;
        if selected_id.read().is_none() {
            *selected_id.write() = documents.read().first().map(|d| d.id.clone());
        }
        rescan_feedback.set(Some(format!("✓ Rescanned ({count} docs)")));
        status_msg.set(format!("Rescanned {count} documents in {elapsed:.1} ms"));
    };

    // Filtered documents
    let all_docs = documents.read();
    let q = search_query.read().trim().to_lowercase();
    let sel_auth = selected_author.read().clone();
    let sel_yr = *selected_year.read();
    let is_starred_filter = *only_starred.read();
    let starred_set = starred_ids.read().clone();

    let filtered_docs: Vec<Document> = all_docs
        .iter()
        .filter(|d| {
            if is_starred_filter && !starred_set.contains(&d.id) {
                return false;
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

    // Aggregations for Sidebar
    let mut year_counts: BTreeMap<i32, usize> = BTreeMap::new();
    let mut author_counts: BTreeMap<String, usize> = BTreeMap::new();
    for d in all_docs.iter() {
        if let Some(yr) = d.year {
            *year_counts.entry(yr).or_insert(0) += 1;
        }
        for a in &d.authors {
            *author_counts.entry(a.clone()).or_insert(0) += 1;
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
                            onclick: move |_| {
                                let next_mode = !*is_experiment_mode.read();
                                is_experiment_mode.set(next_mode);
                                let p = if next_mode {
                                    LibraryScanner::default_experiment_dir()
                                } else {
                                    LibraryScanner::default_documents_dir()
                                };
                                library_path.set(p);
                                do_rescan();
                            },
                            if *is_experiment_mode.read() { "🧪 100 Experiment Set" } else { "📚 Full Library (1,400+)" }
                        }
                    }

                    div { class: "header-actions",
                        // Add PDF button
                        button {
                            class: "btn btn-primary",
                            onclick: move |_| {
                                if let Some(path) = rfd::FileDialog::new()
                                    .set_title("Select Academic Document PDF")
                                    .add_filter("PDF files", &["pdf", "PDF"])
                                    .pick_file()
                                {
                                    if let Some(doc) = LibraryScanner::scan_single_file(&path) {
                                        let title = doc.title.clone();
                                        selected_id.set(Some(doc.id.clone()));
                                        documents.write().insert(0, doc);
                                        import_feedback.set(Some("✓ Added PDF!".into()));
                                        notification.set(Some(format!("Added \"{title}\" to library!")));
                                    }
                                }
                            },
                            if let Some(ref msg) = *import_feedback.read() {
                                "{msg}"
                            } else {
                                "➕ Add PDF..."
                            }
                        }

                        // Open Folder button
                        button {
                            class: "btn",
                            onclick: move |_| {
                                if let Some(folder) = rfd::FileDialog::new()
                                    .set_title("Select Documents Directory")
                                    .pick_folder()
                                {
                                    library_path.set(folder);
                                    is_experiment_mode.set(false);
                                    do_rescan();
                                }
                            },
                            "📁 Open Folder..."
                        }

                        // Rescan button with tactile feedback
                        button {
                            class: if rescan_feedback.read().is_some() { "btn btn-success" } else { "btn" },
                            onclick: move |_| {
                                do_rescan();
                            },
                            if let Some(ref msg) = *rescan_feedback.read() {
                                "{msg}"
                            } else {
                                "🔄 Rescan"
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
                }
            }

            // Main Body: Sidebar, Content, Inspector
            div { class: "app-body",
                // Sidebar
                aside { class: "app-sidebar",
                    div {
                        div { class: "sidebar-section-title", "Library" }
                        div {
                            class: if !*only_starred.read() && selected_author.read().is_none() && selected_year.read().is_none() { "sidebar-item active" } else { "sidebar-item" },
                            onclick: move |_| {
                                only_starred.set(false);
                                selected_author.set(None);
                                selected_year.set(None);
                            },
                            span { "📚 All Documents" }
                            span { class: "sidebar-badge", "{all_docs.len()}" }
                        }
                        div {
                            class: if *only_starred.read() { "sidebar-item active" } else { "sidebar-item" },
                            onclick: move |_| {
                                only_starred.set(true);
                                selected_author.set(None);
                                selected_year.set(None);
                            },
                            span { "⭐ Starred Documents" }
                            span { class: "sidebar-badge", "{starred_ids.read().len()}" }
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
                                        th { "Identifier / Source" }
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
                                                    td { class: "doc-title-cell", "{doc.title}" }
                                                    td { class: "doc-authors-cell", "{doc.display_authors()}" }
                                                    td {
                                                        if let Some(yr) = doc.year {
                                                            span { class: "badge badge-year", "{yr}" }
                                                        }
                                                    }
                                                    td {
                                                        if let Some(ref aid) = doc.arxiv_id {
                                                            span { class: "badge badge-arxiv", "arXiv:{aid}" }
                                                        } else if doc.doi.is_some() {
                                                            span { class: "badge badge-doi", "DOI" }
                                                        } else {
                                                            span { class: "badge badge-year", "PDF" }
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
                                            div { class: "card-title", "{doc.title}" }
                                            div { class: "card-meta",
                                                span { style: "font-weight: 500;", "{doc.display_authors()}" }
                                                if let Some(yr) = doc.year {
                                                    span { class: "badge badge-year", "{yr}" }
                                                }
                                                if let Some(ref aid) = doc.arxiv_id {
                                                    span { class: "badge badge-arxiv", "arXiv:{aid}" }
                                                }
                                                span { style: "margin-left: auto; color: var(--text-muted);", "{mb:.1} MB" }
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
                        div {
                            div { class: "inspector-title", "{doc.title}" }
                            div { class: "inspector-authors", "{doc.authors.join(\", \")}" }
                            if let Some(yr) = doc.year {
                                div { style: "font-size: 12.5px; color: var(--text-muted); margin-top: 4px;", "Published: {yr}" }
                            }
                        }

                        // Big Open PDF Action
                        {
                            let doc_open = doc.clone();
                            rsx! {
                                button {
                                    class: "btn btn-primary",
                                    style: "width: 100%; padding: 9px; font-size: 13.5px;",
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
                            if let Some(ref aid) = doc.arxiv_id {
                                {
                                    let url = format!("https://arxiv.org/abs/{aid}");
                                    rsx! {
                                        button {
                                            class: "btn",
                                            onclick: move |_| {
                                                let _ = opener::open(&url);
                                            },
                                            "🌐 arXiv"
                                        }
                                    }
                                }
                            }
                            if let Some(ref doi) = doc.doi {
                                {
                                    let url = format!("https://doi.org/{doi}");
                                    rsx! {
                                        button {
                                            class: "btn",
                                            onclick: move |_| {
                                                let _ = opener::open(&url);
                                            },
                                            "🌐 DOI"
                                        }
                                    }
                                }
                            }
                        }

                        // File Path with Copy
                        div {
                            div { style: "font-size: 11.5px; font-weight: 600; text-transform: uppercase; color: var(--text-muted); margin-bottom: 4px;", "File Location" }
                            div { style: "display: flex; align-items: center; justify-content: space-between; font-size: 12px; color: var(--text-secondary); background: var(--bg-panel-alt); padding: 6px 8px; border-radius: 4px; border: 1px solid var(--border);",
                                span { style: "overflow: hidden; text-overflow: ellipsis; white-space: nowrap; max-width: 280px;", "{doc.file_path.to_string_lossy()}" }
                                {
                                    let path_str = doc.file_path.to_string_lossy().to_string();
                                    rsx! {
                                        button {
                                            class: "search-clear-btn",
                                            onclick: move |_| {
                                                copy_to_clipboard(&path_str);
                                                notification.set(Some("Path copied to clipboard!".into()));
                                            },
                                            "📋"
                                        }
                                    }
                                }
                            }
                        }

                        // BibTeX Code Block
                        div {
                            div { style: "font-size: 11.5px; font-weight: 600; text-transform: uppercase; color: var(--text-muted); margin-bottom: 4px;", "BibTeX Entry" }
                            pre { class: "bibtex-preview", "{generate_bibtex(&doc)}" }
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
                    "Click to select • Double-click to open PDF • Dioxus WebKit Desktop"
                }
            }
        }
    }
}
