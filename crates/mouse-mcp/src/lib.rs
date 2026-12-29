pub mod server;

pub use server::MouseMcpServer;

use mouse_core::Database;
use rmcp::ServiceExt;
use std::path::Path;
use tracing_subscriber::EnvFilter;

/// Initializes tracing to `stderr` only (never `stdout`) so MCP JSON-RPC framing stays intact.
pub fn init_stderr_tracing() {
    let filter = EnvFilter::try_from_default_env().unwrap_or_else(|_| EnvFilter::new("info"));
    let _ = tracing_subscriber::fmt()
        .with_env_filter(filter)
        .with_writer(std::io::stderr)
        .with_ansi(false)
        .try_init();
}

/// Opens the Mouse SQLite database in read-write mode (WAL + busy_timeout) and serves MCP over stdio.
pub async fn serve_stdio(db_path: Option<&Path>) -> Result<(), Box<dyn std::error::Error>> {
    let db = match db_path {
        Some(p) => Database::open(p)?,
        None => Database::open_default()?,
    };

    let server = MouseMcpServer::new(db);
    let service = server.serve(rmcp::transport::io::stdio()).await?;
    service.waiting().await?;
    Ok(())
}

/// Opens the Mouse SQLite database in strictly read-only mode and serves MCP over stdio.
pub async fn serve_stdio_read_only(
    db_path: Option<&Path>,
) -> Result<(), Box<dyn std::error::Error>> {
    let db = match db_path {
        Some(p) => Database::open_read_only(p)?,
        None => Database::open_default_read_only()?,
    };

    let server = MouseMcpServer::new_read_only(db);
    let service = server.serve(rmcp::transport::io::stdio()).await?;
    service.waiting().await?;
    Ok(())
}
