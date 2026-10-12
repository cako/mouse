mod app;
mod theme;

use app::MouseApp;
use eframe::egui::Vec2;

fn main() -> eframe::Result<()> {
    // Initialize tracing
    tracing_subscriber::fmt()
        .with_env_filter(
            tracing_subscriber::EnvFilter::try_from_default_env()
                .unwrap_or_else(|_| tracing_subscriber::EnvFilter::new("info")),
        )
        .init();

    // Load .env if present
    if let Ok(env_path) = std::fs::canonicalize(".env") {
        tracing::info!("Found .env at {:?}", env_path);
    }

    let native_options = eframe::NativeOptions {
        viewport: eframe::egui::ViewportBuilder::default()
            .with_title("Mouse — Alexandria Mouseion")
            .with_inner_size(Vec2::new(1250.0, 820.0))
            .with_min_inner_size(Vec2::new(800.0, 500.0)),
        ..Default::default()
    };

    eframe::run_native(
        "Mouse — Alexandria Mouseion",
        native_options,
        Box::new(|cc| {
            theme::configure_fonts(&cc.egui_ctx);
            theme::configure_visuals(&cc.egui_ctx, theme::AppTheme::Light);
            Ok(Box::new(MouseApp::new(cc)))
        }),
    )
}
