use clap::Parser;
use mouse_core::expand_tilde;
use std::path::PathBuf;

#[derive(Parser)]
#[command(name = "mouse-mcp")]
#[command(about = "MCP stdio server for the Mouse research paper database")]
struct Args {
    /// Custom path to SQLite database (default: ~/.mouse/mouse.db)
    #[arg(long)]
    db: Option<PathBuf>,

    /// Open the database in strictly read-only mode (disables write tools)
    #[arg(long)]
    read_only: bool,
}

#[tokio::main]
async fn main() -> Result<(), Box<dyn std::error::Error>> {
    mouse_mcp::init_stderr_tracing();
    let args = Args::parse();
    let expanded = args.db.as_deref().map(expand_tilde);
    if args.read_only {
        mouse_mcp::serve_stdio_read_only(expanded.as_deref()).await
    } else {
        mouse_mcp::serve_stdio(expanded.as_deref()).await
    }
}
