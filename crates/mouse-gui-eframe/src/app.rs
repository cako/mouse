use crate::theme::{AppTheme, ThemeColors};
use arboard::Clipboard;
use eframe::egui::{
    self, Align, Color32, CornerRadius, Id, Key, Layout, Margin, Panel, RichText, ScrollArea,
    Stroke, Vec2,
};
use egui_extras::{Column, TableBuilder};
use mouse_core::{
    generate_bibtex, generate_formatted_citation, CitationStyle, Database, Document, FileRole,
    FulltextFormat, LibraryScanner, MetadataEngine,
};
use std::collections::BTreeMap;
use std::path::PathBuf;
use std::time::{Duration, Instant};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ViewMode {
    Table,       // Mendeley Classic Table View
    StackedList, // Linear / Stripe Stacked Rows
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum LibraryTab {
    All,
    Enriched,
    Unprocessed,
    Starred,
}

pub struct MouseApp {
    documents: Vec<Document>,
    filtered_indices: Vec<usize>,
    search_query: String,
    selected_document_id: Option<String>,
    library_path: PathBuf,
    is_experiment_mode: bool,
    show_sidebar: bool,
    theme: AppTheme,
    view_mode: ViewMode,
    library_tab: LibraryTab,
    selected_author: Option<String>,
    selected_year: Option<i32>,
    author_filter_query: String,
    status_message: String,
    notification: Option<(String, Instant)>,
    last_rescan_time: Option<Instant>,
    last_import_time: Option<(String, Instant)>,
    gemini_key_detected: bool,
    llm_provider_label: Option<&'static str>,
    mathpix_key_detected: bool,
    clipboard: Option<Clipboard>,
    starred_ids: Vec<String>,
    db: Database,
    metadata_engine: MetadataEngine,
}

impl MouseApp {
    pub fn new(cc: &eframe::CreationContext) -> Self {
        // Light theme by default
        egui_extras::install_image_loaders(&cc.egui_ctx);
        crate::theme::configure_fonts(&cc.egui_ctx);
        crate::theme::configure_visuals(&cc.egui_ctx, AppTheme::Light);

        // Connect directly to SQLite Database
        let db = Database::open_default()
            .unwrap_or_else(|_| Database::open("./mouse.db").expect("create local db"));
        let metadata_engine = MetadataEngine::new(db.clone());

        // Default to the standard documents directory
        let library_path = LibraryScanner::default_documents_dir();
        let is_experiment_mode = false;

        // Load documents from SQLite if available, else scan directory and cache into DB
        let start = Instant::now();
        let mut documents = db.get_all_documents().unwrap_or_default();
        if documents.is_empty() {
            let scanner = LibraryScanner::new(&library_path);
            documents = scanner.scan();
            for d in &documents {
                let _ = db.upsert_document(d);
            }
        }
        let duration = start.elapsed();
        let count = documents.len();

        let filtered_indices = (0..count).collect();
        let selected_document_id = documents.first().map(|a| a.id.clone());

        // Check for OpenRouter / Gemini & Mathpix API keys
        let env_content = std::fs::read_to_string(".env").unwrap_or_default();
        let llm_cred = mouse_core::find_llm_credential();
        let gemini_key_detected = llm_cred.is_some();
        let llm_provider_label = llm_cred.map(|c| c.provider.display_name());
        let mathpix_key_detected =
            std::env::var("MATHPIX_API_KEY").is_ok() || env_content.contains("MATHPIX_API_KEY=");

        let clipboard = Clipboard::new().ok();

        Self {
            documents,
            filtered_indices,
            search_query: String::new(),
            selected_document_id,
            library_path,
            is_experiment_mode,
            show_sidebar: true,
            theme: AppTheme::Light,
            view_mode: ViewMode::Table,
            library_tab: LibraryTab::All,
            selected_author: None,
            selected_year: None,
            author_filter_query: String::new(),
            status_message: format!(
                "Indexed {} documents in {:.1} ms",
                count,
                duration.as_secs_f64() * 1000.0
            ),
            notification: None,
            last_rescan_time: None,
            last_import_time: None,
            gemini_key_detected,
            llm_provider_label,
            mathpix_key_detected,
            clipboard,
            starred_ids: Vec::new(),
            db,
            metadata_engine,
        }
    }

    fn switch_dataset(&mut self, experiment: bool) {
        self.is_experiment_mode = experiment;
        self.library_path = if experiment {
            LibraryScanner::default_experiment_dir()
        } else {
            LibraryScanner::default_documents_dir()
        };
        self.rescan();
    }

    fn rescan(&mut self) {
        let scanner = LibraryScanner::new(&self.library_path);
        let start = Instant::now();
        let scanned = scanner.scan();
        for doc in &scanned {
            let _ = self.db.upsert_document(doc);
        }
        self.documents = self.db.get_all_documents().unwrap_or(scanned);
        let duration = start.elapsed();
        self.update_filter();
        self.last_rescan_time = Some(Instant::now());
        let label = if self.is_experiment_mode {
            "experiment set"
        } else {
            "full library"
        };
        self.set_notification(format!(
            "Loaded {} documents from {} in {:.1} ms",
            self.documents.len(),
            label,
            duration.as_secs_f64() * 1000.0
        ));
    }

    fn import_document(&mut self, path_str: &str) {
        let path = PathBuf::from(path_str.trim().trim_matches('"'));
        if let Some(doc) = LibraryScanner::scan_single_file(&path) {
            let id = doc.id.clone();
            let title = doc.title.clone();
            self.documents.insert(0, doc);
            self.selected_document_id = Some(id);
            self.update_filter();
            self.last_import_time = Some(("Added PDF!".to_string(), Instant::now()));
            self.set_notification(format!("Added \"{}\" to library!", title));
        } else {
            self.set_notification("Could not load PDF from path. Verify file exists.");
        }
    }

    fn update_filter(&mut self) {
        let q = self.search_query.trim().to_lowercase();
        let tab = self.library_tab;
        let auth = self.selected_author.as_deref();
        let yr = self.selected_year;

        self.filtered_indices = self
            .documents
            .iter()
            .enumerate()
            .filter(|(_, doc)| {
                // Library tab filter
                match tab {
                    LibraryTab::All => {}
                    LibraryTab::Enriched => {
                        if !doc.is_enriched() {
                            return false;
                        }
                    }
                    LibraryTab::Unprocessed => {
                        if !doc.is_unprocessed() {
                            return false;
                        }
                    }
                    LibraryTab::Starred => {
                        if !self.starred_ids.contains(&doc.id) {
                            return false;
                        }
                    }
                }

                // Author filter
                if let Some(target_author) = auth {
                    if !doc
                        .authors
                        .iter()
                        .any(|name| name.eq_ignore_ascii_case(target_author))
                    {
                        return false;
                    }
                }

                // Year filter
                if let Some(y) = yr {
                    if doc.year != Some(y) {
                        return false;
                    }
                }

                // Metadata + Text content search
                if !q.is_empty() && !doc.matches_query(&q) {
                    return false;
                }

                true
            })
            .map(|(i, _)| i)
            .collect();

        // Keep or update selection
        if let Some(sel_id) = &self.selected_document_id {
            let still_visible = self
                .filtered_indices
                .iter()
                .any(|&i| &self.documents[i].id == sel_id);
            if !still_visible {
                self.selected_document_id = self
                    .filtered_indices
                    .first()
                    .map(|&i| self.documents[i].id.clone());
            }
        } else {
            self.selected_document_id = self
                .filtered_indices
                .first()
                .map(|&i| self.documents[i].id.clone());
        }
    }

    fn set_notification(&mut self, msg: impl Into<String>) {
        self.notification = Some((msg.into(), Instant::now()));
    }

    fn copy_text(&mut self, text: String, success_msg: &str) {
        if let Some(cb) = &mut self.clipboard {
            if let Err(e) = cb.set_text(text) {
                self.set_notification(format!("Clipboard error: {e}"));
            } else {
                self.set_notification(success_msg.to_string());
            }
        } else {
            self.set_notification("Clipboard unavailable on system".to_string());
        }
    }

    fn selected_document(&self) -> Option<&Document> {
        let sel_id = self.selected_document_id.as_ref()?;
        self.documents.iter().find(|d| &d.id == sel_id)
    }

    fn toggle_star(&mut self, id: &str) {
        if let Some(pos) = self.starred_ids.iter().position(|x| x == id) {
            self.starred_ids.remove(pos);
        } else {
            self.starred_ids.push(id.to_string());
        }
    }

    fn is_starred(&self, id: &str) -> bool {
        self.starred_ids.iter().any(|x| x == id)
    }

    fn year_counts(&self) -> BTreeMap<i32, usize> {
        let mut map = BTreeMap::new();
        for d in &self.documents {
            if let Some(y) = d.year {
                *map.entry(y).or_insert(0) += 1;
            }
        }
        map
    }

    fn author_counts(&self) -> Vec<(String, usize)> {
        let mut map = std::collections::HashMap::new();
        for d in &self.documents {
            for author in &d.authors {
                let trimmed = author.trim();
                if !trimmed.is_empty() && trimmed != "Unknown" && trimmed != "arXiv pre-print" {
                    *map.entry(trimmed.to_string()).or_insert(0) += 1;
                }
            }
        }
        let mut list: Vec<(String, usize)> = map.into_iter().collect();
        list.sort_by(|a, b| b.1.cmp(&a.1).then_with(|| a.0.cmp(&b.0)));
        list
    }
}

impl eframe::App for MouseApp {
    fn ui(&mut self, ui: &mut egui::Ui, _frame: &mut eframe::Frame) {
        let colors = self.theme.colors();

        // Expire notifications
        if let Some((_, time)) = &self.notification {
            if time.elapsed() > Duration::from_secs(3) {
                self.notification = None;
            }
        }

        // Global Keyboard Navigation
        let (key_up, key_down, key_enter) = ui.input(|i| {
            (
                i.key_pressed(Key::ArrowUp),
                i.key_pressed(Key::ArrowDown),
                i.key_pressed(Key::Enter),
            )
        });

        if key_down {
            if let Some(curr_id) = &self.selected_document_id {
                if let Some(pos) = self
                    .filtered_indices
                    .iter()
                    .position(|&i| &self.documents[i].id == curr_id)
                {
                    if pos + 1 < self.filtered_indices.len() {
                        self.selected_document_id =
                            Some(self.documents[self.filtered_indices[pos + 1]].id.clone());
                    }
                }
            }
        } else if key_up {
            if let Some(curr_id) = &self.selected_document_id {
                if let Some(pos) = self
                    .filtered_indices
                    .iter()
                    .position(|&i| &self.documents[i].id == curr_id)
                {
                    if pos > 0 {
                        self.selected_document_id =
                            Some(self.documents[self.filtered_indices[pos - 1]].id.clone());
                    }
                }
            }
        } else if key_enter {
            if let Some(doc) = self.selected_document() {
                if let Err(e) = doc.open_in_system_viewer() {
                    self.set_notification(format!("Failed to open PDF: {e}"));
                } else {
                    self.set_notification(format!("Opened {}", doc.file_name));
                }
            }
        }

        // 1. TOP HEADER PANEL
        Panel::top("header_panel")
            .frame(
                egui::Frame::new()
                    .fill(colors.bg_surface)
                    .stroke(Stroke::new(1.0, colors.border))
                    .inner_margin(Margin::symmetric(14, 10)),
            )
            .show(ui, |ui| {
                self.render_header(ui, &colors);
            });

        // 2. BOTTOM STATUS BAR
        Panel::bottom("status_bar")
            .frame(
                egui::Frame::new()
                    .fill(colors.bg_panel)
                    .stroke(Stroke::new(1.0, colors.border))
                    .inner_margin(Margin::symmetric(14, 7)),
            )
            .show(ui, |ui| {
                self.render_status_bar(ui, &colors);
            });

        // 3. LEFT SIDEBAR (Mendeley Classic Navigation Tree)
        if self.show_sidebar {
            Panel::left("left_sidebar")
                .resizable(true)
                .default_size(210.0)
                .min_size(160.0)
                .max_size(320.0)
                .frame(
                    egui::Frame::new()
                        .fill(colors.bg_panel)
                        .stroke(Stroke::new(1.0, colors.border))
                        .inner_margin(Margin::symmetric(12, 10)),
                )
                .show(ui, |ui| {
                    self.render_sidebar(ui, &colors);
                });
        }

        // 4. RIGHT DETAIL INSPECTOR (Linear / Mendeley Classic)
        Panel::right("inspector_panel")
            .resizable(true)
            .default_size(430.0)
            .min_size(320.0)
            .max_size(700.0)
            .frame(
                egui::Frame::new()
                    .fill(colors.bg_surface)
                    .stroke(Stroke::new(1.0, colors.border))
                    .inner_margin(Margin::symmetric(16, 12)),
            )
            .show(ui, |ui| {
                self.render_inspector(ui, &colors);
            });

        // 5. CENTRAL PANEL: PAPERS LIST / TABLE (Clean stacked view)
        egui::CentralPanel::default()
            .frame(
                egui::Frame::new()
                    .fill(colors.bg_surface)
                    .inner_margin(Margin::ZERO),
            )
            .show(ui, |ui| match self.view_mode {
                ViewMode::Table => self.render_table_view(ui, &colors),
                ViewMode::StackedList => self.render_stacked_list_view(ui, &colors),
            });
    }
}

impl MouseApp {
    fn render_header(&mut self, ui: &mut egui::Ui, colors: &ThemeColors) {
        // Row 1: Brand, Mode Switcher, Tactile Action Buttons, View & Theme Toggles
        ui.horizontal(|ui| {
            // Sidebar toggle button
            if ui
                .button(RichText::new("☰").size(15.0).color(colors.text_muted))
                .on_hover_text("Toggle collections sidebar")
                .clicked()
            {
                self.show_sidebar = !self.show_sidebar;
            }

            ui.add_space(4.0);

            // Logo & Title
            ui.label(
                RichText::new("🐭 Mouse")
                    .size(18.0)
                    .strong()
                    .color(colors.text_primary),
            );
            ui.label(
                RichText::new("— Alexandria Mouseion")
                    .size(13.0)
                    .color(colors.text_muted),
            );

            ui.add_space(8.0);

            // Dataset Mode Switcher
            let (dataset_label, next_experiment) = if self.is_experiment_mode {
                ("🧪 100 Experiment Set", false)
            } else {
                ("📚 Full Library (1,400+)", true)
            };

            let mode_btn = ui.add(
                egui::Button::new(
                    RichText::new(dataset_label)
                        .size(12.0)
                        .strong()
                        .color(colors.accent),
                )
                .corner_radius(CornerRadius::same(12)),
            );
            if mode_btn.on_hover_text("Click to switch dataset").clicked() {
                self.switch_dataset(next_experiment);
            }

            // Right-aligned global actions (Tactile buttons without hardcoded background overrides)
            ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                // Theme Toggle
                let (theme_icon, next_theme) = match self.theme {
                    AppTheme::Light => ("☀️ Light", AppTheme::Dark),
                    AppTheme::Dark => ("🌙 Dark", AppTheme::Light),
                };
                if ui
                    .button(RichText::new(theme_icon).size(12.5))
                    .on_hover_text("Toggle Light / Dark mode")
                    .clicked()
                {
                    self.theme = next_theme;
                    crate::theme::configure_visuals(ui.ctx(), self.theme);
                }

                // View Mode Toggle (Table vs Stacked List)
                ui.horizontal(|ui| {
                    let is_table = self.view_mode == ViewMode::Table;
                    let table_btn = ui.add(
                        egui::Button::new(RichText::new("☰ Table").size(12.0).color(if is_table {
                            colors.accent
                        } else {
                            colors.text_secondary
                        }))
                        .fill(if is_table {
                            colors.accent_subtle
                        } else {
                            colors.bg_surface
                        })
                        .stroke(Stroke::new(
                            1.0,
                            if is_table {
                                colors.accent
                            } else {
                                colors.border
                            },
                        )),
                    );
                    if table_btn.clicked() {
                        self.view_mode = ViewMode::Table;
                    }

                    let list_btn = ui.add(
                        egui::Button::new(RichText::new("☷ Stacked").size(12.0).color(
                            if !is_table {
                                colors.accent
                            } else {
                                colors.text_secondary
                            },
                        ))
                        .fill(if !is_table {
                            colors.accent_subtle
                        } else {
                            colors.bg_surface
                        })
                        .stroke(Stroke::new(
                            1.0,
                            if !is_table {
                                colors.accent
                            } else {
                                colors.border
                            },
                        )),
                    );
                    if list_btn.clicked() {
                        self.view_mode = ViewMode::StackedList;
                    }
                });

                ui.separator();

                // Native File Dialog: Add PDF Document
                let is_import_fresh = self
                    .last_import_time
                    .as_ref()
                    .map(|(_, t)| t.elapsed().as_secs_f64() < 2.5)
                    .unwrap_or(false);

                if is_import_fresh {
                    ui.ctx()
                        .request_repaint_after(std::time::Duration::from_millis(150));
                }

                let import_text = if let Some((msg, t)) = &self.last_import_time {
                    if t.elapsed().as_secs_f64() < 2.5 {
                        RichText::new(format!("✓ {msg}"))
                            .size(12.5)
                            .color(Color32::from_rgb(16, 185, 129))
                            .strong()
                    } else {
                        RichText::new("➕ Add PDF...").size(12.5)
                    }
                } else {
                    RichText::new("➕ Add PDF...").size(12.5)
                };

                if ui
                    .button(import_text)
                    .on_hover_text("Browse and add any PDF document to the library")
                    .clicked()
                {
                    if let Some(path) = rfd::FileDialog::new()
                        .set_title("Select Academic Document PDF")
                        .add_filter("PDF files", &["pdf", "PDF"])
                        .pick_file()
                    {
                        self.import_document(&path.to_string_lossy());
                    }
                }

                // Native File Dialog: Open Document Folder
                if ui
                    .button(RichText::new("📁 Open Folder...").size(12.5))
                    .on_hover_text("Open and scan any directory of documents")
                    .clicked()
                {
                    if let Some(folder) = rfd::FileDialog::new()
                        .set_title("Select Documents Directory")
                        .pick_folder()
                    {
                        self.library_path = folder;
                        self.is_experiment_mode = false;
                        self.rescan();
                    }
                }

                // Rescan Button (with clear tactile feedback and live badge)
                let is_rescan_fresh = self
                    .last_rescan_time
                    .map(|t| t.elapsed().as_secs_f64() < 2.5)
                    .unwrap_or(false);

                if is_rescan_fresh {
                    ui.ctx()
                        .request_repaint_after(std::time::Duration::from_millis(150));
                }

                let rescan_text = if is_rescan_fresh {
                    RichText::new(format!("✓ Rescanned ({} docs)", self.documents.len()))
                        .size(12.5)
                        .color(Color32::from_rgb(16, 185, 129))
                        .strong()
                } else {
                    RichText::new("🔄 Rescan").size(12.5)
                };

                if ui
                    .button(rescan_text)
                    .on_hover_text("Rescan current directory for new/modified PDFs")
                    .clicked()
                {
                    self.rescan();
                }

                // LLM & Mathpix API key status pills
                if self.gemini_key_detected {
                    let pill_label = match self.llm_provider_label {
                        Some("OpenRouter") => "● OpenRouter Active",
                        _ => "● Gemini Active",
                    };
                    render_pill(
                        ui,
                        pill_label,
                        colors.success,
                        colors.bg_surface,
                        colors.border,
                    );
                }
                if self.mathpix_key_detected {
                    render_pill(
                        ui,
                        "● Mathpix Active",
                        Color32::from_rgb(2, 132, 199),
                        colors.bg_surface,
                        colors.border,
                    );
                }
            });
        });

        ui.add_space(8.0);

        // Row 2: Comprehensive Search Bar (Metadata + Text Content)
        ui.horizontal(|ui| {
            ui.label(RichText::new("🔍").size(16.0).color(colors.text_muted));

            let search_edit = ui.add(
                egui::TextEdit::singleline(&mut self.search_query)
                    .hint_text("Search title, authors, year, journal, arXiv, DOI, citation key, or full text...")
                    .desired_width(ui.available_width() - 180.0),
            );
            if search_edit.changed() {
                self.update_filter();
            }

            if !self.search_query.is_empty()
                && ui
                    .button(RichText::new("✕ Clear").size(12.0))
                    .clicked()
            {
                self.search_query.clear();
                self.update_filter();
            }

            // Results count
            ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                ui.label(
                    RichText::new(format!(
                        "Showing {} / {} documents",
                        self.filtered_indices.len(),
                        self.documents.len()
                    ))
                    .size(12.5)
                    .color(colors.text_muted),
                );
            });
        });
    }

    fn render_sidebar(&mut self, ui: &mut egui::Ui, colors: &ThemeColors) {
        ScrollArea::vertical()
            .auto_shrink([false; 2])
            .show(ui, |ui| {
                ui.add_space(4.0);

                // Section: MY LIBRARY
                ui.label(
                    RichText::new("MY LIBRARY")
                        .size(11.0)
                        .strong()
                        .color(colors.text_muted),
                );
                ui.add_space(4.0);

                let is_all = self.library_tab == LibraryTab::All
                    && self.selected_author.is_none()
                    && self.selected_year.is_none();
                if ui
                    .selectable_label(
                        is_all,
                        format!("📚 All Documents ({})", self.documents.len()),
                    )
                    .clicked()
                {
                    self.library_tab = LibraryTab::All;
                    self.selected_author = None;
                    self.selected_year = None;
                    self.update_filter();
                }

                let enriched_count = self.documents.iter().filter(|d| d.is_enriched()).count();
                let is_enriched = self.library_tab == LibraryTab::Enriched;
                if ui
                    .selectable_label(
                        is_enriched,
                        format!("⚡ Enriched & Parsed ({enriched_count})"),
                    )
                    .clicked()
                {
                    self.library_tab = if is_enriched {
                        LibraryTab::All
                    } else {
                        LibraryTab::Enriched
                    };
                    self.selected_author = None;
                    self.selected_year = None;
                    self.update_filter();
                }

                let unprocessed_count =
                    self.documents.iter().filter(|d| d.is_unprocessed()).count();
                let is_unprocessed = self.library_tab == LibraryTab::Unprocessed;
                if ui
                    .selectable_label(
                        is_unprocessed,
                        format!("📄 Simple / Raw PDFs ({unprocessed_count})"),
                    )
                    .clicked()
                {
                    self.library_tab = if is_unprocessed {
                        LibraryTab::All
                    } else {
                        LibraryTab::Unprocessed
                    };
                    self.selected_author = None;
                    self.selected_year = None;
                    self.update_filter();
                }

                let starred_count = self.starred_ids.len();
                let is_starred = self.library_tab == LibraryTab::Starred;
                if ui
                    .selectable_label(
                        is_starred,
                        format!("⭐️ Starred / Favorites ({starred_count})"),
                    )
                    .clicked()
                {
                    self.library_tab = if is_starred {
                        LibraryTab::All
                    } else {
                        LibraryTab::Starred
                    };
                    self.update_filter();
                }

                ui.add_space(14.0);
                ui.separator();
                ui.add_space(8.0);

                // Section: FILTER BY AUTHOR (Mendeley Classic)
                ui.horizontal(|ui| {
                    ui.label(
                        RichText::new("FILTER BY AUTHOR")
                            .size(11.0)
                            .strong()
                            .color(colors.text_muted),
                    );
                    if self.selected_author.is_some() {
                        ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                            if ui.small_button("Clear").clicked() {
                                self.selected_author = None;
                                self.update_filter();
                            }
                        });
                    }
                });

                ui.add_space(3.0);
                ui.add(
                    egui::TextEdit::singleline(&mut self.author_filter_query)
                        .hint_text("Find author...")
                        .desired_width(ui.available_width()),
                );

                ui.add_space(4.0);

                let author_q = self.author_filter_query.trim().to_lowercase();
                let authors = self.author_counts();
                let filtered_authors: Vec<_> = authors
                    .into_iter()
                    .filter(|(name, _)| {
                        author_q.is_empty() || name.to_lowercase().contains(&author_q)
                    })
                    .take(25)
                    .collect();

                for (name, count) in filtered_authors {
                    let is_active = self.selected_author.as_deref() == Some(&name);
                    if ui
                        .selectable_label(is_active, format!("{name} ({count})"))
                        .clicked()
                    {
                        if is_active {
                            self.selected_author = None;
                        } else {
                            self.selected_author = Some(name);
                        }
                        self.update_filter();
                    }
                }

                ui.add_space(14.0);
                ui.separator();
                ui.add_space(8.0);

                // Section: FILTER BY YEAR
                ui.horizontal(|ui| {
                    ui.label(
                        RichText::new("FILTER BY YEAR")
                            .size(11.0)
                            .strong()
                            .color(colors.text_muted),
                    );
                    if self.selected_year.is_some() {
                        ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                            if ui.small_button("Clear").clicked() {
                                self.selected_year = None;
                                self.update_filter();
                            }
                        });
                    }
                });
                ui.add_space(4.0);

                let years = self.year_counts();
                for (&year, &count) in years.iter().rev() {
                    let is_active = self.selected_year == Some(year);
                    if ui
                        .selectable_label(is_active, format!("{year} ({count})"))
                        .clicked()
                    {
                        if is_active {
                            self.selected_year = None;
                        } else {
                            self.selected_year = Some(year);
                        }
                        self.update_filter();
                    }
                }
            });
    }

    fn render_table_view(&mut self, ui: &mut egui::Ui, colors: &ThemeColors) {
        if self.filtered_indices.is_empty() {
            ui.vertical_centered(|ui| {
                ui.add_space(80.0);
                ui.label(
                    RichText::new("No documents match your query")
                        .size(16.0)
                        .color(colors.text_muted),
                );
            });
            return;
        }

        let mut clicked_id = None;
        let mut double_clicked_doc = None;
        let mut toggled_star = None;

        // Table with resizable columns and virtualized scrolling
        TableBuilder::new(ui)
            .striped(true)
            .resizable(true)
            .cell_layout(Layout::left_to_right(Align::Center))
            .column(Column::exact(32.0)) // Star
            .column(Column::initial(180.0).at_least(110.0).resizable(true)) // Authors
            .column(Column::remainder().at_least(200.0).resizable(true)) // Title
            .column(Column::exact(65.0)) // Year
            .column(Column::initial(180.0).at_least(130.0).resizable(true)) // Status / Source
            .column(Column::exact(70.0)) // Size
            .header(32.0, |mut header| {
                header.col(|ui| {
                    ui.label(RichText::new("★").size(13.0).color(colors.text_muted));
                });
                header.col(|ui| {
                    ui.label(
                        RichText::new("Authors")
                            .size(13.0)
                            .strong()
                            .color(colors.text_primary),
                    );
                });
                header.col(|ui| {
                    ui.label(
                        RichText::new("Title")
                            .size(13.0)
                            .strong()
                            .color(colors.text_primary),
                    );
                });
                header.col(|ui| {
                    ui.label(
                        RichText::new("Year")
                            .size(13.0)
                            .strong()
                            .color(colors.text_primary),
                    );
                });
                header.col(|ui| {
                    ui.label(
                        RichText::new("Status / Source")
                            .size(13.0)
                            .strong()
                            .color(colors.text_primary),
                    );
                });
                header.col(|ui| {
                    ui.label(
                        RichText::new("Size")
                            .size(13.0)
                            .strong()
                            .color(colors.text_primary),
                    );
                });
            })
            .body(|body| {
                let count = self.filtered_indices.len();
                body.rows(38.0, count, |mut row| {
                    let row_idx = row.index();
                    let doc_idx = self.filtered_indices[row_idx];
                    let doc = &self.documents[doc_idx];
                    let is_selected = self.selected_document_id.as_deref() == Some(&doc.id);
                    let is_star = self.is_starred(&doc.id);

                    row.set_selected(is_selected);

                    let row_id = Id::new("table_row_click").with(&doc.id);

                    // 1. Star Col
                    row.col(|col_ui| {
                        let interact = col_ui.interact(
                            col_ui.max_rect(),
                            row_id.with(1),
                            egui::Sense::click(),
                        );
                        if interact.clicked() {
                            toggled_star = Some(doc.id.clone());
                        }
                        let star_str = if is_star { "★" } else { "☆" };
                        let star_color = if is_star {
                            Color32::from_rgb(234, 179, 8)
                        } else {
                            colors.text_muted
                        };
                        col_ui.label(RichText::new(star_str).size(16.0).color(star_color));
                    });

                    // 2. Authors Col
                    row.col(|col_ui| {
                        let interact = col_ui.interact(
                            col_ui.max_rect(),
                            row_id.with(2),
                            egui::Sense::click(),
                        );
                        if interact.clicked() {
                            clicked_id = Some(doc.id.clone());
                        }
                        if interact.double_clicked() {
                            double_clicked_doc = Some(doc.clone());
                        }
                        col_ui.label(RichText::new(doc.display_authors()).size(13.5).color(
                            if is_selected {
                                colors.accent
                            } else {
                                colors.text_primary
                            },
                        ));
                    });

                    // 3. Title Col
                    row.col(|col_ui| {
                        let interact = col_ui.interact(
                            col_ui.max_rect(),
                            row_id.with(3),
                            egui::Sense::click(),
                        );
                        if interact.clicked() {
                            clicked_id = Some(doc.id.clone());
                        }
                        if interact.double_clicked() {
                            double_clicked_doc = Some(doc.clone());
                        }
                        let plain_t = doc.plain_title();
                        col_ui.label(RichText::new(&plain_t).size(13.5).color(if is_selected {
                            colors.accent
                        } else {
                            colors.text_secondary
                        }));
                    });

                    // 4. Year Col
                    row.col(|col_ui| {
                        let interact = col_ui.interact(
                            col_ui.max_rect(),
                            row_id.with(4),
                            egui::Sense::click(),
                        );
                        if interact.clicked() {
                            clicked_id = Some(doc.id.clone());
                        }
                        if interact.double_clicked() {
                            double_clicked_doc = Some(doc.clone());
                        }
                        let yr_str = doc
                            .year
                            .map(|y| y.to_string())
                            .unwrap_or_else(|| "—".to_string());
                        col_ui.label(RichText::new(yr_str).size(13.0).color(colors.text_muted));
                    });

                    // 5. Status / Source Col
                    row.col(|col_ui| {
                        let interact = col_ui.interact(
                            col_ui.max_rect(),
                            row_id.with(5),
                            egui::Sense::click(),
                        );
                        if interact.clicked() {
                            clicked_id = Some(doc.id.clone());
                        }
                        if interact.double_clicked() {
                            double_clicked_doc = Some(doc.clone());
                        }
                        col_ui.horizontal(|ui| {
                            ui.spacing_mut().item_spacing.x = 4.0;
                            if doc.is_enriched() {
                                render_badge(
                                    ui,
                                    "⚡ Enriched",
                                    colors.badge_enriched_bg,
                                    colors.badge_enriched_text,
                                );
                            } else {
                                render_badge(
                                    ui,
                                    "📄 Raw PDF",
                                    colors.badge_unprocessed_bg,
                                    colors.badge_unprocessed_text,
                                );
                            }

                            if let Some(arxiv_id) = &doc.arxiv_id {
                                render_badge(
                                    ui,
                                    &format!("arXiv:{arxiv_id}"),
                                    colors.badge_arxiv_bg,
                                    colors.badge_arxiv_text,
                                );
                            } else if doc.doi.is_some() {
                                render_badge(ui, "DOI", colors.badge_doi_bg, colors.badge_doi_text);
                            }
                        });
                    });

                    // 6. Size Col
                    row.col(|col_ui| {
                        let interact = col_ui.interact(
                            col_ui.max_rect(),
                            row_id.with(6),
                            egui::Sense::click(),
                        );
                        if interact.clicked() {
                            clicked_id = Some(doc.id.clone());
                        }
                        if interact.double_clicked() {
                            double_clicked_doc = Some(doc.clone());
                        }
                        let mb = doc.file_size_bytes as f64 / (1024.0 * 1024.0);
                        col_ui.label(
                            RichText::new(format!("{mb:.1} MB"))
                                .size(12.0)
                                .color(colors.text_muted),
                        );
                    });
                });
            });

        if let Some(id) = clicked_id {
            self.selected_document_id = Some(id);
        }
        if let Some(id) = toggled_star {
            self.toggle_star(&id);
        }
        if let Some(doc) = double_clicked_doc {
            if let Err(e) = doc.open_in_system_viewer() {
                self.set_notification(format!("Failed to open PDF: {e}"));
            } else {
                self.set_notification(format!("Opened {}", doc.file_name));
            }
        }
    }

    fn render_stacked_list_view(&mut self, ui: &mut egui::Ui, colors: &ThemeColors) {
        if self.filtered_indices.is_empty() {
            ui.vertical_centered(|ui| {
                ui.add_space(80.0);
                ui.label(
                    RichText::new("No documents match your query")
                        .size(16.0)
                        .color(colors.text_muted),
                );
            });
            return;
        }

        ScrollArea::vertical()
            .auto_shrink([false; 2])
            .show(ui, |ui| {
                ui.spacing_mut().item_spacing = Vec2::new(0.0, 0.0);

                let mut clicked_id = None;
                let mut double_clicked_doc = None;

                for &idx in &self.filtered_indices {
                    let doc = &self.documents[idx];
                    let is_selected = self.selected_document_id.as_deref() == Some(&doc.id);

                    let bg = if is_selected {
                        colors.bg_selected
                    } else {
                        colors.bg_surface
                    };

                    let row_frame = egui::Frame::new()
                        .fill(bg)
                        .stroke(Stroke::new(
                            if is_selected { 1.0 } else { 0.5 },
                            if is_selected {
                                colors.accent
                            } else {
                                colors.border_subtle
                            },
                        ))
                        .inner_margin(Margin::symmetric(14, 10));

                    let resp = row_frame.show(ui, |ui| {
                        ui.set_width(ui.available_width());

                        // Line 1: Title and Badges
                        ui.horizontal(|ui| {
                            if is_selected {
                                // Linear-style accent indicator
                                ui.label(
                                    RichText::new("▎").size(14.0).color(colors.accent).strong(),
                                );
                            }

                            let plain_t = doc.plain_title();
                            ui.label(RichText::new(&plain_t).size(14.0).strong().color(
                                if is_selected {
                                    colors.accent
                                } else {
                                    colors.text_primary
                                },
                            ));

                            ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                                if let Some(year) = doc.year {
                                    render_badge(
                                        ui,
                                        &format!("{year}"),
                                        colors.badge_year_bg,
                                        colors.badge_year_text,
                                    );
                                }
                                if let Some(arxiv_id) = &doc.arxiv_id {
                                    render_badge(
                                        ui,
                                        &format!("arXiv:{arxiv_id}"),
                                        colors.badge_arxiv_bg,
                                        colors.badge_arxiv_text,
                                    );
                                } else if doc.doi.is_some() {
                                    render_badge(
                                        ui,
                                        "DOI",
                                        colors.badge_doi_bg,
                                        colors.badge_doi_text,
                                    );
                                }
                                if doc.is_enriched() {
                                    render_badge(
                                        ui,
                                        "⚡ Enriched",
                                        colors.badge_enriched_bg,
                                        colors.badge_enriched_text,
                                    );
                                } else {
                                    render_badge(
                                        ui,
                                        "📄 Raw PDF",
                                        colors.badge_unprocessed_bg,
                                        colors.badge_unprocessed_text,
                                    );
                                }
                            });
                        });

                        ui.add_space(3.0);

                        // Line 2: Authors & File Info
                        ui.horizontal(|ui| {
                            ui.label(
                                RichText::new(doc.display_authors())
                                    .size(13.0)
                                    .color(colors.text_secondary),
                            );

                            ui.label(RichText::new("•").size(10.0).color(colors.text_muted));

                            let mb = doc.file_size_bytes as f64 / (1024.0 * 1024.0);
                            ui.label(
                                RichText::new(format!("{} ({mb:.1} MB)", doc.file_name))
                                    .size(12.0)
                                    .color(colors.text_muted),
                            );

                            if let Some(venue) = &doc.venue {
                                ui.label(RichText::new("•").size(10.0).color(colors.text_muted));
                                ui.label(RichText::new(venue).size(12.0).color(colors.text_muted));
                            }

                            if !doc.references.is_empty() {
                                ui.label(RichText::new("•").size(10.0).color(colors.text_muted));
                                ui.label(
                                    RichText::new(format!("{} refs", doc.references.len()))
                                        .size(11.5)
                                        .color(colors.accent),
                                );
                            }
                        });
                    });

                    let interact =
                        ui.interact(resp.response.rect, Id::new(&doc.id), egui::Sense::click());
                    if interact.clicked() {
                        clicked_id = Some(doc.id.clone());
                    }
                    if interact.double_clicked() {
                        double_clicked_doc = Some(doc.clone());
                    }
                }

                if let Some(id) = clicked_id {
                    self.selected_document_id = Some(id);
                }
                if let Some(doc) = double_clicked_doc {
                    if let Err(e) = doc.open_in_system_viewer() {
                        self.set_notification(format!("Failed to open PDF: {e}"));
                    } else {
                        self.set_notification(format!("Opened {}", doc.file_name));
                    }
                }
            });
    }

    fn render_inspector(&mut self, ui: &mut egui::Ui, colors: &ThemeColors) {
        let mut doc = match self.selected_document() {
            Some(d) => d.clone(),
            None => {
                ui.vertical_centered(|ui| {
                    ui.add_space(80.0);
                    ui.label(
                        RichText::new("Select a document to view details")
                            .size(15.0)
                            .color(colors.text_muted),
                    );
                });
                return;
            }
        };
        let mut open_file_path: Option<std::path::PathBuf> = None;

        ScrollArea::vertical()
            .auto_shrink([false; 2])
            .show(ui, |ui| {
                ui.set_width(ui.available_width());

                // Title
                let plain_t = doc.plain_title();
                ui.label(
                    RichText::new(&plain_t)
                        .size(17.0)
                        .strong()
                        .color(colors.text_primary),
                );
                ui.add_space(5.0);

                // Authors
                ui.label(
                    RichText::new(doc.author_names().join(", "))
                        .size(13.5)
                        .color(colors.text_secondary),
                );

                if let Some(year) = doc.year {
                    ui.label(
                        RichText::new(format!("Published: {year}"))
                            .size(12.5)
                            .color(colors.text_muted),
                    );
                }

                if doc.has_duplicates() {
                    ui.add_space(8.0);
                    let dup_count = doc.duplicate_count();
                    let dup_mb = doc.duplicate_size_bytes() as f64 / (1024.0 * 1024.0);
                    egui::Frame::new()
                        .fill(Color32::from_rgb(254, 242, 242))
                        .stroke(Stroke::new(1.0, Color32::from_rgb(239, 68, 68)))
                        .corner_radius(CornerRadius::same(6))
                        .inner_margin(Margin::same(10))
                        .show(ui, |ui| {
                            ui.horizontal(|ui| {
                                ui.label(
                                    RichText::new(format!("⚠️ {dup_count} Duplicate File(s) Detected"))
                                        .strong()
                                        .color(Color32::from_rgb(185, 28, 28)),
                                );
                                ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                                    render_badge(
                                        ui,
                                        &format!("{dup_mb:.1} MB"),
                                        Color32::from_rgb(254, 226, 226),
                                        Color32::from_rgb(185, 28, 28),
                                    );
                                });
                            });
                            ui.add_space(4.0);
                            ui.label(
                                RichText::new("Merged with canonical document. Redundant files on disk:")
                                    .size(11.5)
                                    .color(Color32::from_rgb(127, 29, 29)),
                            );
                            for p in &doc.duplicate_paths {
                                ui.label(
                                    RichText::new(format!(
                                        "📄 {}",
                                        p.file_name().map(|n| n.to_string_lossy()).unwrap_or_default()
                                    ))
                                    .size(11.0)
                                    .monospace()
                                    .color(colors.text_muted),
                                );
                            }
                            ui.add_space(6.0);
                            if ui
                                .button(
                                    RichText::new(format!("🗑 Delete {dup_count} Duplicates from Disk"))
                                        .color(Color32::WHITE),
                                )
                                .clicked()
                            {
                                if let Some(target) = self.documents.iter_mut().find(|d| d.id == doc.id) {
                                    match target.remove_duplicate_files_from_disk() {
                                        Ok((cnt, freed)) => {
                                            let freed_mb = freed as f64 / (1024.0 * 1024.0);
                                            self.set_notification(format!(
                                                "✓ Deleted {cnt} duplicate files (freed {freed_mb:.1} MB)!"
                                            ));
                                        }
                                        Err(e) => {
                                            self.set_notification(format!("Error deleting duplicates: {e}"));
                                        }
                                    }
                                }
                            }
                        });
                    ui.add_space(8.0);
                }

                ui.add_space(10.0);

                // Primary Action Button: Open PDF (with tactile reactive feedback)
                let open_btn = ui.scope(|ui| {
                    let visuals = ui.visuals_mut();
                    visuals.widgets.inactive.bg_fill = colors.accent;
                    visuals.widgets.inactive.fg_stroke = Stroke::new(1.0, Color32::WHITE);
                    visuals.widgets.hovered.bg_fill = colors.accent_hover;
                    visuals.widgets.hovered.fg_stroke = Stroke::new(1.0, Color32::WHITE);
                    visuals.widgets.active.bg_fill = Color32::from_rgb(49, 46, 129); // Deep Indigo
                    visuals.widgets.active.fg_stroke = Stroke::new(1.0, Color32::WHITE);
                    visuals.widgets.active.expansion = -1.0;
                    ui.add(
                        egui::Button::new(
                            RichText::new("📖 Open PDF in System Viewer")
                                .size(13.5)
                                .strong(),
                        )
                        .corner_radius(CornerRadius::same(6))
                        .min_size(Vec2::new(ui.available_width(), 34.0)),
                    )
                }).inner;
                if open_btn.clicked() {
                    if let Err(e) = doc.open_in_system_viewer() {
                        self.set_notification(format!("Failed to open PDF: {e}"));
                    } else {
                        self.set_notification(format!("Opened {}", doc.file_name));
                    }
                }

                ui.add_space(6.0);

                // Quick Copy Buttons Row
                ui.horizontal(|ui| {
                    if ui.button("📋 BibTeX").clicked() {
                        let bib = generate_bibtex(&doc);
                        self.copy_text(bib, "BibTeX copied to clipboard!");
                    }

                    if ui.button("📋 APA").clicked() {
                        let citation = generate_formatted_citation(&doc, CitationStyle::Apa);
                        self.copy_text(citation, "APA citation copied!");
                    }

                    if ui.button("📋 IEEE").clicked() {
                        let citation = generate_formatted_citation(&doc, CitationStyle::Ieee);
                        self.copy_text(citation, "IEEE citation copied!");
                    }

                    if let Some(arxiv_id) = &doc.arxiv_id {
                        let url = format!("https://arxiv.org/abs/{arxiv_id}");
                        if ui
                            .button("🌐 arXiv")
                            .on_hover_text(&url)
                            .clicked()
                        {
                            let _ = opener::open(&url);
                        }
                    }

                    if let Some(doi) = &doc.doi {
                        let url = format!("https://doi.org/{doi}");
                        if ui
                            .button("🌐 DOI")
                            .on_hover_text(&url)
                            .clicked()
                        {
                            let _ = opener::open(&url);
                        }
                    }

                    if ui
                        .button(RichText::new("⚡ Enrich Metadata").strong().color(colors.accent))
                        .on_hover_text("Run Metadata Engine: resolve CrossRef/arXiv or invoke Gemini agent fallback")
                        .clicked()
                    {
                        let path = doc.file_path.clone();
                        match self.metadata_engine.process_document(&path) {
                            Ok(enriched) => {
                                if let Some(pos) = self.documents.iter().position(|d| d.id == enriched.id || d.file_path == enriched.file_path) {
                                    self.documents[pos] = enriched;
                                    self.set_notification("✓ Enriched metadata, fulltext, and references via Metadata Engine!".to_string());
                                }
                            }
                            Err(e) => {
                                self.set_notification(format!("Metadata extraction error: {e}"));
                            }
                        }
                    }
                });

                ui.add_space(12.0);
                ui.separator();
                ui.add_space(8.0);

                // Section: Document Metadata Details
                egui::CollapsingHeader::new(
                    RichText::new("📄 Document Metadata & Identifiers")
                        .size(13.5)
                        .strong()
                        .color(colors.text_primary),
                )
                .default_open(true)
                .show(ui, |ui| {
                    egui::Grid::new("meta_grid")
                        .num_columns(2)
                        .spacing([12.0, 7.0])
                        .show(ui, |ui| {
                            ui.label(RichText::new("Citation Key:").color(colors.text_muted));
                            ui.horizontal(|ui| {
                                ui.label(
                                    RichText::new(doc.citation_key())
                                        .strong()
                                        .color(colors.text_primary),
                                );
                                if ui.small_button("📋").clicked() {
                                    let key = doc.citation_key();
                                    self.copy_text(key, "Citation key copied!");
                                }
                            });
                            ui.end_row();

                            ui.label(RichText::new("Document Type:").color(colors.text_muted));
                            ui.label(
                                RichText::new(doc.doc_type().as_str())
                                    .strong()
                                    .color(colors.accent),
                            );
                            ui.end_row();

                            if !doc.authors.is_empty() {
                                ui.label(RichText::new("Authors (First & Last):").color(colors.text_muted));
                                ui.vertical(|ui| {
                                    for a in &doc.authors {
                                        ui.label(RichText::new(format!("• {} ({}, {})", a.full_name(), a.last_name, a.first_name)).size(12.0).color(colors.text_secondary));
                                    }
                                });
                                ui.end_row();
                            }

                            if let Some(pub_date) = &doc.publication_date {
                                ui.label(RichText::new("Publication Date:").color(colors.text_muted));
                                ui.label(RichText::new(pub_date).strong().color(colors.text_primary));
                                ui.end_row();
                            }

                            if let Some(venue_disp) = doc.venue_display() {
                                ui.label(RichText::new("Venue / Journal:").color(colors.text_muted));
                                ui.label(RichText::new(venue_disp).color(colors.text_secondary));
                                ui.end_row();
                            } else if let Some(journal) = &doc.journal {
                                ui.label(RichText::new("Journal:").color(colors.text_muted));
                                ui.label(RichText::new(journal).color(colors.text_secondary));
                                ui.end_row();
                            }

                            if let Some(publisher) = &doc.publisher {
                                ui.label(RichText::new("Publisher (Norm):").color(colors.text_muted));
                                ui.label(RichText::new(publisher).strong().color(colors.accent));
                                ui.end_row();
                            }

                            if !doc.author_keywords.is_empty() {
                                ui.label(RichText::new("Keywords:").color(colors.text_muted));
                                ui.horizontal_wrapped(|ui| {
                                    for kw in &doc.author_keywords {
                                        render_badge(ui, kw, Color32::from_rgb(241, 245, 249), Color32::from_rgb(71, 85, 105));
                                    }
                                });
                                ui.end_row();
                            }

                            ui.label(RichText::new("Fulltext Format:").color(colors.text_muted));
                            ui.label(
                                RichText::new(format!("{}", doc.fulltext_format))
                                    .strong()
                                    .color(match doc.fulltext_format {
                                        FulltextFormat::Tex => Color32::from_rgb(16, 185, 129),
                                        FulltextFormat::Decompiled => Color32::from_rgb(139, 92, 246),
                                        FulltextFormat::Txt => colors.text_secondary,
                                        FulltextFormat::None => colors.text_muted,
                                    }),
                            );
                            ui.end_row();

                            if let Some(arxiv_id) = &doc.arxiv_id {
                                ui.label(RichText::new("arXiv ID:").color(colors.text_muted));
                                ui.label(
                                    RichText::new(arxiv_id)
                                        .strong()
                                        .color(colors.badge_arxiv_text),
                                );
                                ui.end_row();
                            }

                            if let Some(doi) = &doc.doi {
                                ui.label(RichText::new("DOI:").color(colors.text_muted));
                                ui.label(
                                    RichText::new(doi)
                                        .strong()
                                        .color(colors.badge_doi_text),
                                );
                                ui.end_row();
                            }

                            ui.label(RichText::new("File:").color(colors.text_muted));
                            ui.label(
                                RichText::new(&doc.file_name)
                                    .size(12.0)
                                    .color(colors.text_secondary),
                            );
                            ui.end_row();

                            ui.label(RichText::new("File Size:").color(colors.text_muted));
                            ui.label(
                                RichText::new(format!(
                                    "{:.2} MB",
                                    doc.file_size_bytes as f64 / (1024.0 * 1024.0)
                                ))
                                .size(12.0)
                                .color(colors.text_muted),
                            );
                            ui.end_row();

                            ui.label(RichText::new("Full Path:").color(colors.text_muted));
                            ui.horizontal(|ui| {
                                ui.label(
                                    RichText::new(doc.file_path.to_string_lossy())
                                        .size(11.5)
                                        .color(colors.text_muted),
                                );
                                if ui.small_button("📋").clicked() {
                                    let path = doc.file_path.to_string_lossy().to_string();
                                    self.copy_text(path, "File path copied!");
                                }
                            });
                            ui.end_row();
                        });
                });

                // Section: Associated Files (Canonical + Supplementary)
                if !doc.files.is_empty() {
                    ui.add_space(8.0);
                    egui::CollapsingHeader::new(
                        RichText::new(format!("📁 Associated Files ({})", doc.files.len()))
                            .size(13.5)
                            .strong()
                            .color(colors.text_primary),
                    )
                    .default_open(true)
                    .show(ui, |ui| {
                        for f in &doc.files {
                            ui.horizontal(|ui| {
                                let badge_text = match f.role {
                                    FileRole::Canonical => "Main PDF",
                                    FileRole::Supplementary => "Supplementary",
                                    FileRole::Preprint => "Preprint",
                                    FileRole::Presentation => "Presentation",
                                    FileRole::DecompiledTex => "LaTeX Source",
                                    FileRole::ExtractedTxt => "Text",
                                    FileRole::Journal => "Journal",
                                    FileRole::Duplicate => "Duplicate",
                                };
                                render_badge(ui, badge_text, colors.badge_arxiv_bg, colors.badge_arxiv_text);
                                let name = f.path.file_name().map(|n| n.to_string_lossy()).unwrap_or_default();
                                ui.label(RichText::new(name).size(12.0).color(colors.text_primary));
                                let sz_kb = f.file_size_bytes as f64 / 1024.0;
                                ui.label(RichText::new(format!("({sz_kb:.0} KB)")).size(11.0).color(colors.text_muted));
                            });
                        }

                        // Thumbnails of every PDF copy (journal, arXiv, ...), clickable to open
                        let pdf_files: Vec<_> = doc
                            .files
                            .iter()
                            .filter(|f| {
                                f.path.extension().and_then(|e| e.to_str()).map(|e| e.eq_ignore_ascii_case("pdf")) == Some(true)
                            })
                            .collect();
                        if pdf_files.len() > 1 {
                            ui.add_space(6.0);
                            ui.horizontal_wrapped(|ui| {
                                for f in pdf_files {
                                    ui.vertical(|ui| {
                                        let name = f.path.file_name().map(|n| n.to_string_lossy().to_string()).unwrap_or_default();
                                        if let Some(thumb) = mouse_core::thumbnails::ensure_thumbnail(&f.path) {
                                            let img = egui::Image::new(format!("file://{}", thumb.display()))
                                                .max_width(150.0)
                                                .sense(egui::Sense::click());
                                            let resp = ui.add(img).on_hover_text(format!("Open {name}")).on_hover_cursor(egui::CursorIcon::PointingHand);
                                            if resp.clicked() {
                                                open_file_path = Some(f.path.clone());
                                            }
                                        } else if ui.button("📄 Open").clicked() {
                                            open_file_path = Some(f.path.clone());
                                        }
                                        ui.label(RichText::new(format!("{}", f.role)).size(11.0).color(colors.text_muted));
                                        ui.label(RichText::new(name).size(10.5).color(colors.text_muted));
                                    });
                                }
                            });
                        }
                    });
                }

                // Section: Reference Graph Nodes
                ui.add_space(8.0);
                let ref_count = doc.references.len();
                egui::CollapsingHeader::new(
                    RichText::new(format!("🔗 Reference Graph ({ref_count} citations)"))
                        .size(13.5)
                        .strong()
                        .color(colors.text_primary),
                )
                .default_open(ref_count > 0 && ref_count <= 15)
                .show(ui, |ui| {
                    if doc.references.is_empty() {
                        ui.label(RichText::new("No references extracted yet. Click '⚡ Enrich Metadata' to extract citations.").size(12.0).color(colors.text_muted));
                    } else {
                        ScrollArea::vertical()
                            .max_height(220.0)
                            .show(ui, |ui| {
                                for (idx, r) in doc.references.iter().enumerate() {
                                    ui.horizontal(|ui| {
                                        ui.label(RichText::new(format!("{}.", idx + 1)).size(11.0).color(colors.text_muted));
                                        if let Some(target_id) = &r.resolved_document_id {
                                            render_badge(ui, "Library Match", Color32::from_rgb(220, 252, 231), Color32::from_rgb(22, 101, 52));
                                            if ui.link(r.display_citation()).clicked() {
                                                self.selected_document_id = Some(target_id.clone());
                                            }
                                        } else {
                                            ui.label(RichText::new(r.display_citation()).size(11.5).color(colors.text_secondary));
                                        }
                                    });
                                    ui.add_space(2.0);
                                }
                            });
                    }
                });

                ui.add_space(10.0);

                // Section: PDF Text Content Preview
                egui::CollapsingHeader::new(
                    RichText::new("📖 Text Content / First Pages")
                        .size(13.5)
                        .strong()
                        .color(colors.text_primary),
                )
                .default_open(true)
                .show(ui, |ui| {
                    if doc.text_content.is_none() {
                        if ui.button("⚡ Extract First Pages Text").clicked() {
                            doc.extract_text_snippet();
                            // Update stored document
                            if let Some(pos) = self.documents.iter().position(|d| d.id == doc.id) {
                                self.documents[pos].text_content = doc.text_content.clone();
                            }
                        }
                    }

                    if let Some(text) = &doc.text_content {
                        let preview: String = text.chars().take(800).collect();
                        egui::Frame::new()
                            .fill(colors.bg_panel)
                            .stroke(Stroke::new(1.0, colors.border))
                            .corner_radius(CornerRadius::same(5))
                            .inner_margin(Margin::same(10))
                            .show(ui, |ui| {
                                ui.label(
                                    RichText::new(preview)
                                        .size(12.0)
                                        .color(colors.text_secondary),
                                );
                            });
                    }
                });

                ui.add_space(10.0);

                // Section: BibTeX Entry
                egui::CollapsingHeader::new(
                    RichText::new("📜 BibTeX Entry")
                        .size(13.5)
                        .strong()
                        .color(colors.text_primary),
                )
                .default_open(true)
                .show(ui, |ui| {
                    let bib = generate_bibtex(&doc);
                    egui::Frame::new()
                        .fill(colors.bibtex_bg)
                        .stroke(Stroke::new(1.0, colors.border))
                        .corner_radius(CornerRadius::same(5))
                        .inner_margin(Margin::same(10))
                        .show(ui, |ui| {
                            ui.set_width(ui.available_width());
                            ui.label(
                                RichText::new(&bib)
                                    .monospace()
                                    .size(12.0)
                                    .color(colors.bibtex_text),
                            );
                        });
                });

                ui.add_space(10.0);

                // Section: AI & Decompiler Pipeline
                egui::CollapsingHeader::new(
                    RichText::new("🧠 AI & Decompiler Pipeline")
                        .size(13.5)
                        .strong()
                        .color(colors.text_primary),
                )
                .default_open(false)
                .show(ui, |ui| {
                    render_submodule_status(
                        ui,
                        match self.llm_provider_label {
                            Some("OpenRouter") => "OpenRouter (Gemini 2.5)",
                            _ => "Google Gemini 2.0 / 1.5",
                        },
                        if self.gemini_key_detected {
                            "Key Configured"
                        } else {
                            "Missing Key"
                        },
                        self.gemini_key_detected,
                        colors,
                    );

                    render_submodule_status(
                        ui,
                        "Mathpix OCR Engine",
                        if self.mathpix_key_detected {
                            "Key Present in .env"
                        } else {
                            "Missing Key"
                        },
                        self.mathpix_key_detected,
                        colors,
                    );

                    render_submodule_status(
                        ui,
                        "LaTeX Math Decompiler",
                        if doc.arxiv_id.is_some() {
                            "arXiv Source Ready (.tex)"
                        } else if self.mathpix_key_detected {
                            "Mathpix OCR Ready"
                        } else {
                            "Gemini Vision Ready"
                        },
                        true,
                        colors,
                    );

                    render_submodule_status(
                        ui,
                        "Graph & Figure Decompiler",
                        "Axes & Colorbar Vision Ready",
                        self.gemini_key_detected,
                        colors,
                    );

                    render_submodule_status(
                        ui,
                        "Citation & Reference Graph",
                        "Phase 5 Target",
                        false,
                        colors,
                    );
                });
            });

        if let Some(p) = open_file_path {
            match opener::open(&p) {
                Ok(()) => self.set_notification(format!("Opened {}", p.display())),
                Err(e) => self.set_notification(format!("Failed to open PDF: {e}")),
            }
        }
    }

    fn render_status_bar(&self, ui: &mut egui::Ui, colors: &ThemeColors) {
        ui.horizontal(|ui| {
            if let Some((notif, _)) = &self.notification {
                ui.label(
                    RichText::new(format!("✓ {notif}"))
                        .size(12.5)
                        .strong()
                        .color(colors.success),
                );
            } else {
                ui.label(
                    RichText::new(&self.status_message)
                        .size(12.5)
                        .color(colors.text_muted),
                );
            }

            ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                ui.label(
                    RichText::new(
                        "Click to select • Double-click to open PDF • [↑/↓] Navigate • [Enter] Open PDF",
                    )
                    .size(11.5)
                    .italics()
                    .color(colors.text_muted),
                );
            });
        });
    }
}

fn render_badge(ui: &mut egui::Ui, text: &str, bg: Color32, text_color: Color32) {
    egui::Frame::new()
        .fill(bg)
        .corner_radius(CornerRadius::same(3))
        .inner_margin(Margin::symmetric(6, 2))
        .show(ui, |ui| {
            ui.label(RichText::new(text).size(11.0).strong().color(text_color));
        });
}

fn render_pill(ui: &mut egui::Ui, text: &str, text_color: Color32, bg: Color32, border: Color32) {
    egui::Frame::new()
        .fill(bg)
        .stroke(Stroke::new(1.0, border))
        .corner_radius(CornerRadius::same(10))
        .inner_margin(Margin::symmetric(8, 3))
        .show(ui, |ui| {
            ui.label(RichText::new(text).size(11.5).strong().color(text_color));
        });
}

fn render_submodule_status(
    ui: &mut egui::Ui,
    name: &str,
    status: &str,
    active: bool,
    colors: &ThemeColors,
) {
    ui.horizontal(|ui| {
        let dot_color = if active {
            colors.success
        } else {
            colors.text_muted
        };
        ui.label(RichText::new("●").color(dot_color).size(10.0));
        ui.label(
            RichText::new(name)
                .size(12.5)
                .strong()
                .color(colors.text_primary),
        );
        ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
            ui.label(RichText::new(status).size(11.5).color(colors.text_muted));
        });
    });
}
