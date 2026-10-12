use eframe::egui::{Color32, CornerRadius, Stroke, TextStyle, Visuals};
use std::sync::Arc;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum AppTheme {
    Light,
    Dark,
}

impl Default for AppTheme {
    fn default() -> Self {
        Self::Light
    }
}

#[derive(Debug, Clone)]
#[allow(dead_code)]
pub struct ThemeColors {
    pub bg_app: Color32,
    pub bg_panel: Color32,
    pub bg_surface: Color32,
    pub bg_surface_alt: Color32,
    pub bg_hover: Color32,
    pub bg_selected: Color32,
    pub border: Color32,
    pub border_subtle: Color32,
    pub text_primary: Color32,
    pub text_secondary: Color32,
    pub text_muted: Color32,
    pub accent: Color32,
    pub accent_hover: Color32,
    pub accent_subtle: Color32,
    pub success: Color32,
    pub badge_arxiv_bg: Color32,
    pub badge_arxiv_text: Color32,
    pub badge_doi_bg: Color32,
    pub badge_doi_text: Color32,
    pub badge_year_bg: Color32,
    pub badge_year_text: Color32,
    pub badge_enriched_bg: Color32,
    pub badge_enriched_text: Color32,
    pub badge_unprocessed_bg: Color32,
    pub badge_unprocessed_text: Color32,
    pub bibtex_bg: Color32,
    pub bibtex_text: Color32,
}

impl AppTheme {
    pub fn colors(&self) -> ThemeColors {
        match self {
            AppTheme::Light => ThemeColors {
                bg_app: Color32::from_rgb(248, 250, 252),        // Slate 50
                bg_panel: Color32::from_rgb(243, 245, 248),      // Crisp panel
                bg_surface: Color32::from_rgb(255, 255, 255),    // Pure white
                bg_surface_alt: Color32::from_rgb(248, 250, 252),// Subtle zebra stripe
                bg_hover: Color32::from_rgb(238, 242, 248),      // Hover row
                bg_selected: Color32::from_rgb(228, 237, 255),   // Clear blue-tinted selection
                border: Color32::from_rgb(214, 221, 232),        // High-definition hairline
                border_subtle: Color32::from_rgb(235, 240, 246), // Subtle hairline
                text_primary: Color32::from_rgb(10, 15, 26),     // Deep obsidian black (ClearText readability)
                text_secondary: Color32::from_rgb(30, 41, 59),   // Slate 800
                text_muted: Color32::from_rgb(71, 85, 105),      // Slate 600
                accent: Color32::from_rgb(79, 70, 229),          // Linear/Stripe Indigo 600
                accent_hover: Color32::from_rgb(67, 56, 202),    // Indigo 700
                accent_subtle: Color32::from_rgb(224, 231, 255), // Indigo 100
                success: Color32::from_rgb(16, 185, 129),        // Emerald 500
                badge_arxiv_bg: Color32::from_rgb(254, 242, 242),// Rose 50
                badge_arxiv_text: Color32::from_rgb(185, 28, 28),// Rose 700
                badge_doi_bg: Color32::from_rgb(239, 246, 255),  // Blue 50
                badge_doi_text: Color32::from_rgb(29, 78, 216),  // Blue 700
                badge_year_bg: Color32::from_rgb(241, 245, 249), // Slate 100
                badge_year_text: Color32::from_rgb(51, 65, 85),  // Slate 700
                badge_enriched_bg: Color32::from_rgb(236, 253, 245), // Emerald 50
                badge_enriched_text: Color32::from_rgb(4, 120, 87),   // Emerald 700
                badge_unprocessed_bg: Color32::from_rgb(254, 243, 199), // Amber 100
                badge_unprocessed_text: Color32::from_rgb(180, 83, 9),   // Amber 700
                bibtex_bg: Color32::from_rgb(248, 250, 252),     // Slate 50
                bibtex_text: Color32::from_rgb(15, 23, 42),      // Slate 900
            },
            AppTheme::Dark => ThemeColors {
                bg_app: Color32::from_rgb(15, 17, 23),
                bg_panel: Color32::from_rgb(20, 24, 33),
                bg_surface: Color32::from_rgb(25, 29, 39),
                bg_surface_alt: Color32::from_rgb(22, 26, 35),
                bg_hover: Color32::from_rgb(32, 38, 50),
                bg_selected: Color32::from_rgb(38, 47, 68),
                border: Color32::from_rgb(45, 52, 68),
                border_subtle: Color32::from_rgb(34, 40, 52),
                text_primary: Color32::from_rgb(241, 245, 249),
                text_secondary: Color32::from_rgb(203, 213, 225),
                text_muted: Color32::from_rgb(148, 163, 184),
                accent: Color32::from_rgb(99, 102, 241),
                accent_hover: Color32::from_rgb(129, 140, 248),
                accent_subtle: Color32::from_rgb(49, 46, 129),
                success: Color32::from_rgb(52, 211, 153),
                badge_arxiv_bg: Color32::from_rgb(69, 26, 26),
                badge_arxiv_text: Color32::from_rgb(252, 165, 165),
                badge_doi_bg: Color32::from_rgb(30, 58, 110),
                badge_doi_text: Color32::from_rgb(147, 197, 253),
                badge_year_bg: Color32::from_rgb(38, 44, 56),
                badge_year_text: Color32::from_rgb(203, 213, 225),
                badge_enriched_bg: Color32::from_rgb(6, 78, 59),     // Emerald 900
                badge_enriched_text: Color32::from_rgb(110, 231, 183),// Emerald 300
                badge_unprocessed_bg: Color32::from_rgb(69, 45, 10),   // Amber 900
                badge_unprocessed_text: Color32::from_rgb(252, 211, 77), // Amber 300
                bibtex_bg: Color32::from_rgb(12, 14, 18),
                bibtex_text: Color32::from_rgb(167, 243, 208),
            },
        }
    }
}

pub fn configure_fonts(ctx: &eframe::egui::Context) {
    let mut fonts = eframe::egui::FontDefinitions::default();

    // 100% Embedded Open Fonts (SIL Open Font License & Apache 2.0)
    fonts.font_data.insert(
        "Inter-Medium".to_owned(),
        Arc::new(eframe::egui::FontData::from_static(include_bytes!(
            "../assets/fonts/Inter-Medium.ttf"
        ))),
    );
    fonts.font_data.insert(
        "Inter-SemiBold".to_owned(),
        Arc::new(eframe::egui::FontData::from_static(include_bytes!(
            "../assets/fonts/Inter-SemiBold.ttf"
        ))),
    );
    fonts.font_data.insert(
        "Inter-Regular".to_owned(),
        Arc::new(eframe::egui::FontData::from_static(include_bytes!(
            "../assets/fonts/Inter-Regular.ttf"
        ))),
    );
    fonts.font_data.insert(
        "Inter-Bold".to_owned(),
        Arc::new(eframe::egui::FontData::from_static(include_bytes!(
            "../assets/fonts/Inter-Bold.ttf"
        ))),
    );
    fonts.font_data.insert(
        "JetBrainsMono".to_owned(),
        Arc::new(eframe::egui::FontData::from_static(include_bytes!(
            "../assets/fonts/JetBrainsMono-Regular.ttf"
        ))),
    );

    // Set proportional font chain: Inter-Medium FIRST to solve the skinny/faint look
    if let Some(prop) = fonts.families.get_mut(&eframe::egui::FontFamily::Proportional) {
        prop.insert(0, "Inter-Medium".to_owned());
        prop.push("Inter-Regular".to_owned());
        prop.push("Inter-Bold".to_owned());
    }

    // Set monospace font chain: JetBrains Mono
    if let Some(mono) = fonts.families.get_mut(&eframe::egui::FontFamily::Monospace) {
        mono.insert(0, "JetBrainsMono".to_owned());
    }

    ctx.set_fonts(fonts);

    // Set high-legibility, comfortable text styles and spacing
    use eframe::egui::FontId;
    ctx.all_styles_mut(|style| {
        style.spacing.button_padding = eframe::egui::vec2(10.0, 5.5);
        style.spacing.item_spacing = eframe::egui::vec2(8.0, 6.0);
        style.text_styles = [
            (
                TextStyle::Heading,
                FontId::new(20.0, eframe::egui::FontFamily::Proportional),
            ),
            (
                TextStyle::Name("Subheading".into()),
                FontId::new(16.0, eframe::egui::FontFamily::Proportional),
            ),
            (
                TextStyle::Body,
                FontId::new(14.0, eframe::egui::FontFamily::Proportional),
            ),
            (
                TextStyle::Button,
                FontId::new(13.0, eframe::egui::FontFamily::Proportional),
            ),
            (
                TextStyle::Small,
                FontId::new(12.0, eframe::egui::FontFamily::Proportional),
            ),
            (
                TextStyle::Monospace,
                FontId::new(12.5, eframe::egui::FontFamily::Monospace),
            ),
        ]
        .into();
    });
}

pub fn configure_visuals(ctx: &eframe::egui::Context, theme: AppTheme) {
    let colors = theme.colors();
    match theme {
        AppTheme::Light => {
            ctx.set_theme(eframe::egui::Theme::Light);
            let mut visuals = Visuals::light();
            visuals.override_text_color = Some(colors.text_primary);
            visuals.panel_fill = colors.bg_panel;
            visuals.window_fill = colors.bg_surface;
            visuals.extreme_bg_color = colors.bg_surface;
            visuals.faint_bg_color = colors.bg_surface_alt;
            visuals.code_bg_color = colors.bibtex_bg;

            visuals.widgets.noninteractive.bg_fill = colors.bg_surface;
            visuals.widgets.noninteractive.bg_stroke = Stroke::new(1.0, colors.border);
            visuals.widgets.noninteractive.fg_stroke = Stroke::new(1.0, colors.text_primary);

            // Inactive (Resting) Button State: Crisp white surface, readable text
            visuals.widgets.inactive.bg_fill = colors.bg_surface;
            visuals.widgets.inactive.bg_stroke = Stroke::new(1.0, colors.border);
            visuals.widgets.inactive.fg_stroke = Stroke::new(1.0, colors.text_primary);
            visuals.widgets.inactive.corner_radius = CornerRadius::same(6);

            // Hovered State: Soft indigo tint, accent border and text
            visuals.widgets.hovered.bg_fill = Color32::from_rgb(238, 242, 255); // Indigo 50
            visuals.widgets.hovered.bg_stroke = Stroke::new(1.2, colors.accent);
            visuals.widgets.hovered.fg_stroke = Stroke::new(1.0, colors.accent);
            visuals.widgets.hovered.corner_radius = CornerRadius::same(6);

            // Active (Pressed Down) State: Punchy Indigo fill, crisp white text, physical sink
            visuals.widgets.active.bg_fill = Color32::from_rgb(79, 70, 229); // Solid Indigo 600
            visuals.widgets.active.bg_stroke = Stroke::new(1.5, Color32::from_rgb(55, 48, 163)); // Deep Indigo border
            visuals.widgets.active.fg_stroke = Stroke::new(1.0, Color32::WHITE); // Crisp White text!
            visuals.widgets.active.corner_radius = CornerRadius::same(6);
            visuals.widgets.active.expansion = -1.0; // Physically depresses by 1px on press!

            visuals.selection.bg_fill = colors.accent_subtle;
            visuals.selection.stroke = Stroke::new(1.0, colors.accent);

            visuals.window_stroke = Stroke::new(1.0, colors.border);
            ctx.set_visuals(visuals);
        }
        AppTheme::Dark => {
            ctx.set_theme(eframe::egui::Theme::Dark);
            let mut visuals = Visuals::dark();
            visuals.override_text_color = Some(colors.text_primary);
            visuals.panel_fill = colors.bg_panel;
            visuals.window_fill = colors.bg_surface;
            visuals.extreme_bg_color = colors.bg_app;
            visuals.faint_bg_color = colors.bg_hover;
            visuals.code_bg_color = colors.bibtex_bg;

            visuals.widgets.noninteractive.bg_fill = colors.bg_surface;
            visuals.widgets.noninteractive.bg_stroke = Stroke::new(1.0, colors.border);
            visuals.widgets.noninteractive.fg_stroke = Stroke::new(1.0, colors.text_primary);

            // Inactive (Resting) Button State
            visuals.widgets.inactive.bg_fill = colors.bg_surface;
            visuals.widgets.inactive.bg_stroke = Stroke::new(1.0, colors.border);
            visuals.widgets.inactive.fg_stroke = Stroke::new(1.0, colors.text_primary);
            visuals.widgets.inactive.corner_radius = CornerRadius::same(6);

            // Hovered State
            visuals.widgets.hovered.bg_fill = Color32::from_rgb(30, 27, 75); // Deep Indigo
            visuals.widgets.hovered.bg_stroke = Stroke::new(1.2, colors.accent_hover);
            visuals.widgets.hovered.fg_stroke = Stroke::new(1.0, Color32::WHITE);
            visuals.widgets.hovered.corner_radius = CornerRadius::same(6);

            // Active (Pressed Down) State
            visuals.widgets.active.bg_fill = Color32::from_rgb(99, 102, 241); // Indigo 500
            visuals.widgets.active.bg_stroke = Stroke::new(1.5, Color32::from_rgb(129, 140, 248));
            visuals.widgets.active.fg_stroke = Stroke::new(1.0, Color32::WHITE);
            visuals.widgets.active.corner_radius = CornerRadius::same(6);
            visuals.widgets.active.expansion = -1.0;

            visuals.selection.bg_fill = colors.accent_subtle;
            visuals.selection.stroke = Stroke::new(1.0, colors.accent);

            visuals.window_stroke = Stroke::new(1.0, colors.border);
            ctx.set_visuals(visuals);
        }
    }
}
