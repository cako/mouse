use clap::Parser;
use mouse_core::expand_tilde;
use std::path::PathBuf;

#[derive(Parser)]
#[command(name = "mouse-mcp")]
#[command(about = "Read-only MCP stdio server for the Mouse research paper database")]
struct Args {
    /// Custom path to SQLite database (default: ~/.mouse/mouse.db)
    #[arg(long)]
    db: Option<PathBuf>,
}

#[tokio::main]
async fn main() -> Result<(), Box<dyn std::error::Error>> {
    mouse_mcp::init_stderr_tracing();
    let args = Args::parse();
    let expanded = args.db.as_deref().map(expand_tilde);
    mouse_mcp::serve_stdio(expanded.as_deref()).await
}
