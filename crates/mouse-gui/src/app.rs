use crate::theme::colors;
use arboard::Clipboard;
use eframe::egui::{self, Align, Color32, Layout, Margin, RichText, ScrollArea, Stroke, Vec2};
use mouse_core::{generate_bibtex, generate_formatted_citation, Article, CitationStyle, LibraryScanner};
use std::path::PathBuf;
use std::time::{Duration, Instant};

pub struct MouseApp {
    articles: Vec<Article>,
    filtered_indices: Vec<usize>,
    search_query: String,
    selected_article_id: Option<String>,
    library_path: PathBuf,
    is_experiment_mode: bool,
    custom_pdf_input: String,
    show_add_dialog: bool,
    status_message: String,
    notification: Option<(String, Instant)>,
    gemini_key_detected: bool,
    mathpix_key_detected: bool,
    clipboard: Option<Clipboard>,
}

impl MouseApp {
    pub fn new(_cc: &eframe::CreationContext) -> Self {
        // Start in experiment mode if sample_articles exists, else full articles dir
        let experiment_dir = LibraryScanner::default_experiment_dir();
        let is_experiment_mode = experiment_dir.exists() && experiment_dir != LibraryScanner::default_articles_dir();
        let library_path = if is_experiment_mode {
            experiment_dir
        } else {
            LibraryScanner::default_articles_dir()
        };

        let scanner = LibraryScanner::new(&library_path);

        tracing::info!("Scanning library at {:?}", library_path);
        let start = Instant::now();
        let articles = scanner.scan();
        let duration = start.elapsed();
        let count = articles.len();

        let filtered_indices = (0..count).collect();
        let selected_article_id = articles.first().map(|a| a.id.clone());

        // Check for Gemini & Mathpix API keys in env or .env
        let env_content = std::fs::read_to_string(".env").unwrap_or_default();
        let gemini_key_detected = std::env::var("GEMINI_API_KEY").is_ok()
            || env_content.contains("GEMINI_API_KEY=");
        let mathpix_key_detected = std::env::var("MATHPIX_API_KEY").is_ok()
            || env_content.contains("MATHPIX_API_KEY=");

        let clipboard = Clipboard::new().ok();

        Self {
            articles,
            filtered_indices,
            search_query: String::new(),
            selected_article_id,
            library_path,
            is_experiment_mode,
            custom_pdf_input: String::new(),
            show_add_dialog: false,
            status_message: format!(
                "Indexed {} articles in {:.1} ms",
                count,
                duration.as_secs_f64() * 1000.0
            ),
            notification: None,
            gemini_key_detected,
            mathpix_key_detected,
            clipboard,
        }
    }

    fn switch_dataset(&mut self, experiment: bool) {
        self.is_experiment_mode = experiment;
        self.library_path = if experiment {
            LibraryScanner::default_experiment_dir()
        } else {
            LibraryScanner::default_articles_dir()
        };
        self.rescan();
    }

    fn rescan(&mut self) {
        let scanner = LibraryScanner::new(&self.library_path);
        let start = Instant::now();
        self.articles = scanner.scan();
        let duration = start.elapsed();
        self.update_filter();
        let label = if self.is_experiment_mode { "experiment set" } else { "full library" };
        self.set_notification(format!(
            "Loaded {} articles from {} in {:.1} ms",
            self.articles.len(),
            label,
            duration.as_secs_f64() * 1000.0
        ));
    }

    fn add_arbitrary_pdf(&mut self, path_str: &str) {
        let path = PathBuf::from(path_str.trim().trim_matches('"'));
        if let Some(article) = LibraryScanner::scan_single_file(&path) {
            let id = article.id.clone();
            self.articles.insert(0, article);
            self.selected_article_id = Some(id);
            self.update_filter();
            self.set_notification("Added custom PDF to library!");
            self.show_add_dialog = false;
            self.custom_pdf_input.clear();
        } else {
            self.set_notification("Could not load PDF from path. Verify file exists.");
        }
    }

    fn update_filter(&mut self) {
        let q = self.search_query.trim().to_lowercase();
        if q.is_empty() {
            self.filtered_indices = (0..self.articles.len()).collect();
        } else {
            self.filtered_indices = self
                .articles
                .iter()
                .enumerate()
                .filter(|(_, a)| a.matches_query(&q))
                .map(|(i, _)| i)
                .collect();
        }

        if let Some(sel_id) = &self.selected_article_id {
            let still_visible = self
                .filtered_indices
                .iter()
                .any(|&i| &self.articles[i].id == sel_id);
            if !still_visible {
                self.selected_article_id = self
                    .filtered_indices
                    .first()
                    .map(|&i| self.articles[i].id.clone());
            }
        } else {
            self.selected_article_id = self
                .filtered_indices
                .first()
                .map(|&i| self.articles[i].id.clone());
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

    fn selected_article(&self) -> Option<&Article> {
        let sel_id = self.selected_article_id.as_ref()?;
        self.articles.iter().find(|a| &a.id == sel_id)
    }
}

impl eframe::App for MouseApp {
    fn ui(&mut self, ui: &mut egui::Ui, _frame: &mut eframe::Frame) {
        // Clear old notification after 3 seconds
        if let Some((_, time)) = &self.notification {
            if time.elapsed() > Duration::from_secs(3) {
                self.notification = None;
            }
        }

        // Top Header
        egui::Panel::top("header_panel")
            .frame(
                egui::Frame::new()
                    .fill(Color32::from_rgb(18, 21, 27))
                    .inner_margin(Margin::same(12)),
            )
            .show(ui, |ui| {
                ui.horizontal(|ui| {
                    ui.label(RichText::new("🐭 Mouse").size(20.0).strong().color(Color32::WHITE));
                    ui.label(
                        RichText::new("— Alexandria Mouseion")
                            .size(14.0)
                            .italics()
                            .color(colors::MUTED),
                    );

                    ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                        if ui.button("🔄 Rescan").clicked() {
                            self.rescan();
                        }

                        if ui.button("➕ Add PDF").clicked() {
                            self.show_add_dialog = !self.show_add_dialog;
                        }

                        // Dataset mode switch button
                        if self.is_experiment_mode {
                            if ui
                                .button(RichText::new("🧪 Mode: 100 Experiment PDFs").color(colors::ACCENT))
                                .clicked()
                            {
                                self.switch_dataset(false);
                            }
                        } else {
                            if ui
                                .button(RichText::new("📚 Mode: Full Library (1,400+)").color(Color32::WHITE))
                                .clicked()
                            {
                                self.switch_dataset(true);
                            }
                        }

                        // Mathpix API key badge
                        if self.mathpix_key_detected {
                            ui.label(
                                RichText::new("● Mathpix Active")
                                    .size(11.5)
                                    .color(Color32::from_rgb(100, 180, 255)),
                            );
                        }

                        // Gemini API key badge
                        if self.gemini_key_detected {
                            ui.label(
                                RichText::new("● Gemini Active")
                                    .size(11.5)
                                    .color(colors::SUCCESS),
                            );
                        } else {
                            ui.label(
                                RichText::new("○ Gemini Missing")
                                    .size(11.5)
                                    .color(colors::MUTED),
                            );
                        }
                    });
                });

                // Add Arbitrary PDF Row (toggleable)
                if self.show_add_dialog {
                    ui.add_space(6.0);
                    ui.horizontal(|ui| {
                        ui.label(RichText::new("Enter arbitrary PDF path:").size(12.0).color(colors::MUTED));
                        ui.add(
                            egui::TextEdit::singleline(&mut self.custom_pdf_input)
                                .hint_text("/path/to/any/paper.pdf")
                                .desired_width(400.0),
                        );
                        if ui.button("Import PDF").clicked() {
                            let input = self.custom_pdf_input.clone();
                            self.add_arbitrary_pdf(&input);
                        }
                        if ui.button("Cancel").clicked() {
                            self.show_add_dialog = false;
                        }
                    });
                }

                ui.add_space(8.0);

                // Search Bar Row
                ui.horizontal(|ui| {
                    ui.label(RichText::new("🔍").size(16.0));
                    let search_field = ui.add(
                        egui::TextEdit::singleline(&mut self.search_query)
                            .hint_text("Search title, authors, year, arXiv code, DOI, or filename...")
                            .desired_width(ui.available_width() - 170.0),
                    );

                    if search_field.changed() {
                        self.update_filter();
                    }

                    if !self.search_query.is_empty() && ui.button("✕ Clear").clicked() {
                        self.search_query.clear();
                        self.update_filter();
                    }

                    ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                        ui.label(
                            RichText::new(format!(
                                "Showing {} / {}",
                                self.filtered_indices.len(),
                                self.articles.len()
                            ))
                            .size(12.0)
                            .color(colors::MUTED),
                        );
                    });
                });
            });

        // Bottom Status Bar
        egui::Panel::bottom("status_bar")
            .frame(
                egui::Frame::new()
                    .fill(Color32::from_rgb(15, 17, 22))
                    .inner_margin(Margin::same(8)),
            )
            .show(ui, |ui| {
                ui.horizontal(|ui| {
                    if let Some((notif, _)) = &self.notification {
                        ui.label(RichText::new(format!("✓ {notif}")).color(colors::SUCCESS).strong());
                    } else {
                        ui.label(RichText::new(&self.status_message).size(12.0).color(colors::MUTED));
                    }

                    ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                        ui.label(
                            RichText::new("Double-click any paper to open in system viewer • Click 'Mode' to toggle datasets")
                                .size(11.0)
                                .italics()
                                .color(colors::MUTED),
                        );
                    });
                });
            });

        // Central Area: Split between Table List and Detail Pane
        egui::CentralPanel::default()
            .frame(
                egui::Frame::new()
                    .fill(Color32::from_rgb(20, 23, 29))
                    .inner_margin(Margin::same(8)),
            )
            .show(ui, |ui| {
                let available_width = ui.available_width();
                let list_width = (available_width * 0.52).clamp(320.0, 750.0);

                ui.horizontal(|ui| {
                    // Left Column: Articles List
                    ui.allocate_ui(Vec2::new(list_width, ui.available_height()), |ui| {
                        self.show_article_list(ui);
                    });

                    ui.separator();

                    // Right Column: Article Details
                    ui.allocate_ui(
                        Vec2::new(ui.available_width(), ui.available_height()),
                        |ui| {
                            self.show_article_details(ui);
                        },
                    );
                });
            });
    }
}

impl MouseApp {
    fn show_article_list(&mut self, ui: &mut egui::Ui) {
        ScrollArea::vertical()
            .auto_shrink([false; 2])
            .show(ui, |ui| {
                ui.spacing_mut().item_spacing = Vec2::new(0.0, 4.0);

                if self.filtered_indices.is_empty() {
                    ui.add_space(40.0);
                    ui.vertical_centered(|ui| {
                        ui.label(RichText::new("No articles match your query").color(colors::MUTED));
                    });
                    return;
                }

                // Render each article card
                let mut clicked_id = None;
                let mut double_clicked_article = None;

                for &idx in &self.filtered_indices {
                    let article = &self.articles[idx];
                    let is_selected = self.selected_article_id.as_deref() == Some(&article.id);

                    let bg_color = if is_selected {
                        colors::CARD_SELECTED
                    } else {
                        colors::CARD_BG
                    };

                    let frame = egui::Frame::new()
                        .fill(bg_color)
                        .stroke(if is_selected {
                            Stroke::new(1.0, colors::ACCENT)
                        } else {
                            Stroke::new(0.5, Color32::from_rgb(45, 52, 65))
                        })
                        .corner_radius(6.0)
                        .inner_margin(Margin::symmetric(10, 8));

                    let response = frame.show(ui, |ui| {
                        ui.set_width(ui.available_width());

                        // First row: Authors + Year
                        ui.horizontal(|ui| {
                            ui.label(
                                RichText::new(article.display_authors())
                                    .size(13.0)
                                    .strong()
                                    .color(if is_selected {
                                        Color32::WHITE
                                    } else {
                                        Color32::from_rgb(210, 220, 240)
                                    }),
                            );

                            if let Some(year) = article.year {
                                ui.label(
                                    RichText::new(format!("({year})"))
                                        .size(12.0)
                                        .color(colors::MUTED),
                                );
                            }

                            ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                                if let Some(arxiv_id) = &article.arxiv_id {
                                    render_badge(ui, &format!("arXiv:{arxiv_id}"), Color32::from_rgb(180, 70, 70));
                                } else if article.doi.is_some() {
                                    render_badge(ui, "DOI", Color32::from_rgb(50, 100, 180));
                                }
                            });
                        });

                        ui.add_space(2.0);

                        // Second row: Title
                        ui.label(
                            RichText::new(&article.title)
                                .size(13.0)
                                .color(if is_selected {
                                    colors::ACCENT_HOVER
                                } else {
                                    Color32::from_rgb(180, 190, 210)
                                }),
                        );
                    });

                    let interact = ui.interact(
                        response.response.rect,
                        egui::Id::new(&article.id),
                        egui::Sense::click(),
                    );

                    if interact.clicked() {
                        clicked_id = Some(article.id.clone());
                    }

                    if interact.double_clicked() {
                        double_clicked_article = Some(article.clone());
                    }
                }

                if let Some(id) = clicked_id {
                    self.selected_article_id = Some(id);
                }

                if let Some(article) = double_clicked_article {
                    if let Err(e) = article.open_in_system_viewer() {
                        self.set_notification(format!("Failed to open PDF: {e}"));
                    } else {
                        self.set_notification(format!("Opened {}", article.file_name));
                    }
                }
            });
    }

    fn show_article_details(&mut self, ui: &mut egui::Ui) {
        let article = match self.selected_article() {
            Some(a) => a.clone(),
            None => {
                ui.vertical_centered(|ui| {
                    ui.add_space(50.0);
                    ui.label(RichText::new("Select an article to view details").color(colors::MUTED));
                });
                return;
            }
        };

        ScrollArea::vertical()
            .auto_shrink([false; 2])
            .show(ui, |ui| {
                ui.set_width(ui.available_width());
                ui.add_space(4.0);

                // Title
                ui.label(RichText::new(&article.title).size(18.0).strong().color(Color32::WHITE));
                ui.add_space(6.0);

                // Authors
                ui.label(
                    RichText::new(format!("Authors: {}", article.authors.join(", ")))
                        .size(13.0)
                        .color(Color32::from_rgb(190, 205, 230)),
                );

                if let Some(year) = article.year {
                    ui.label(RichText::new(format!("Year: {year}")).size(12.0).color(colors::MUTED));
                }

                ui.add_space(6.0);

                // Action Buttons Row
                ui.horizontal(|ui| {
                    if ui
                        .add(egui::Button::new(
                            RichText::new("📖 Open PDF in System Viewer").strong().color(Color32::WHITE),
                        ).fill(Color32::from_rgb(40, 95, 190)))
                        .clicked()
                    {
                        if let Err(e) = article.open_in_system_viewer() {
                            self.set_notification(format!("Failed to open PDF: {e}"));
                        } else {
                            self.set_notification(format!("Opened {}", article.file_name));
                        }
                    }

                    if ui
                        .add(egui::Button::new("📋 Copy BibTeX").fill(Color32::from_rgb(35, 42, 54)))
                        .clicked()
                    {
                        let bib = generate_bibtex(&article);
                        self.copy_text(bib, "BibTeX copied to clipboard!");
                    }

                    if ui
                        .add(egui::Button::new("📋 Copy APA Citation").fill(Color32::from_rgb(35, 42, 54)))
                        .clicked()
                    {
                        let citation = generate_formatted_citation(&article, CitationStyle::Apa);
                        self.copy_text(citation, "APA Citation copied to clipboard!");
                    }
                });

                ui.add_space(12.0);
                ui.separator();
                ui.add_space(8.0);

                // Metadata Details Section
                egui::CollapsingHeader::new(RichText::new("📄 Metadata & Identifiers").strong())
                    .default_open(true)
                    .show(ui, |ui| {
                        egui::Grid::new("meta_grid")
                            .num_columns(2)
                            .spacing([12.0, 6.0])
                            .show(ui, |ui| {
                                ui.label(RichText::new("Citation Key:").color(colors::MUTED));
                                ui.label(RichText::new(article.citation_key()).strong());
                                ui.end_row();

                                if let Some(arxiv_id) = &article.arxiv_id {
                                    ui.label(RichText::new("arXiv ID:").color(colors::MUTED));
                                    ui.label(RichText::new(arxiv_id).color(Color32::from_rgb(220, 130, 130)));
                                    ui.end_row();
                                }

                                if let Some(doi) = &article.doi {
                                    ui.label(RichText::new("DOI:").color(colors::MUTED));
                                    ui.label(RichText::new(doi).color(colors::ACCENT));
                                    ui.end_row();
                                }

                                ui.label(RichText::new("File:").color(colors::MUTED));
                                ui.label(RichText::new(&article.file_name).size(11.0));
                                ui.end_row();

                                ui.label(RichText::new("File Path:").color(colors::MUTED));
                                ui.label(
                                    RichText::new(article.file_path.to_string_lossy())
                                        .size(11.0)
                                        .color(colors::MUTED),
                                );
                                ui.end_row();

                                ui.label(RichText::new("File Size:").color(colors::MUTED));
                                ui.label(
                                    RichText::new(format!(
                                        "{:.2} MB",
                                        article.file_size_bytes as f64 / (1024.0 * 1024.0)
                                    ))
                                    .size(11.0),
                                );
                                ui.end_row();
                            });
                    });

                ui.add_space(10.0);

                // BibTeX Preview Card
                egui::CollapsingHeader::new(RichText::new("📜 BibTeX Entry").strong())
                    .default_open(true)
                    .show(ui, |ui| {
                        let bib = generate_bibtex(&article);
                        egui::Frame::new()
                            .fill(Color32::from_rgb(15, 18, 24))
                            .stroke(Stroke::new(0.5, Color32::from_rgb(40, 48, 60)))
                            .corner_radius(4.0)
                            .inner_margin(Margin::same(8))
                            .show(ui, |ui| {
                                ui.set_width(ui.available_width());
                                ui.label(
                                    RichText::new(&bib)
                                        .monospace()
                                        .size(11.5)
                                        .color(Color32::from_rgb(180, 215, 180)),
                                );
                            });
                    });

                ui.add_space(10.0);

                // AI Submodules & Decompilation Status Card
                egui::CollapsingHeader::new(RichText::new("🧠 AI & Decompiler Submodules (Roadmap)").strong())
                    .default_open(true)
                    .show(ui, |ui| {
                        ui.label(
                            RichText::new(
                                "Connected submodules ready for Phase 2–5 progressive activation:",
                            )
                            .size(11.5)
                            .color(colors::MUTED),
                        );

                        ui.add_space(4.0);

                        render_submodule_status(
                            ui,
                            "Google Gemini 2.0 / 1.5",
                            if self.gemini_key_detected {
                                "Key Present in .env"
                            } else {
                                "Missing Key"
                            },
                            self.gemini_key_detected,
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
                        );

                        render_submodule_status(
                            ui,
                            "LaTeX Math Decompiler",
                            if article.arxiv_id.is_some() {
                                "arXiv Source Ready (.tex)"
                            } else if self.mathpix_key_detected {
                                "Mathpix OCR Ready"
                            } else {
                                "Gemini Vision Ready"
                            },
                            true,
                        );

                        render_submodule_status(
                            ui,
                            "Graph & Figure Decompiler",
                            "Axes & Colorbar Vision Ready",
                            self.gemini_key_detected,
                        );

                        render_submodule_status(
                            ui,
                            "Citation & Reference Map",
                            "Phase 5 Target",
                            false,
                        );
                    });
            });
    }
}

fn render_badge(ui: &mut egui::Ui, text: &str, color: Color32) {
    egui::Frame::new()
        .fill(color)
        .corner_radius(3.0)
        .inner_margin(Margin::symmetric(5, 2))
        .show(ui, |ui| {
            ui.label(RichText::new(text).size(10.0).strong().color(Color32::WHITE));
        });
}

fn render_submodule_status(ui: &mut egui::Ui, name: &str, status: &str, active: bool) {
    ui.horizontal(|ui| {
        let dot_color = if active {
            colors::SUCCESS
        } else {
            colors::MUTED
        };
        ui.label(RichText::new("●").color(dot_color).size(10.0));
        ui.label(RichText::new(name).size(12.0).strong());
        ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
            ui.label(RichText::new(status).size(11.0).color(colors::MUTED));
        });
    });
}
