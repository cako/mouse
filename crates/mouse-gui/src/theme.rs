use eframe::egui::{Color32, Visuals};

pub fn configure_visuals(ctx: &eframe::egui::Context) {
    let mut visuals = Visuals::dark();
    visuals.override_text_color = Some(Color32::from_rgb(230, 235, 245));
    visuals.panel_fill = Color32::from_rgb(20, 23, 29);
    visuals.window_fill = Color32::from_rgb(24, 27, 34);
    visuals.extreme_bg_color = Color32::from_rgb(14, 16, 20);
    ctx.set_visuals(visuals);
}

#[allow(dead_code)]
pub mod colors {
    use eframe::egui::Color32;

    pub const ACCENT: Color32 = Color32::from_rgb(99, 148, 255);
    pub const ACCENT_HOVER: Color32 = Color32::from_rgb(130, 172, 255);
    pub const SUCCESS: Color32 = Color32::from_rgb(72, 199, 142);
    pub const BADGE_BG: Color32 = Color32::from_rgb(38, 44, 56);
    pub const BADGE_TEXT: Color32 = Color32::from_rgb(180, 195, 220);
    pub const MUTED: Color32 = Color32::from_rgb(140, 150, 170);
    pub const CARD_BG: Color32 = Color32::from_rgb(27, 32, 40);
    pub const CARD_SELECTED: Color32 = Color32::from_rgb(38, 47, 65);
}
