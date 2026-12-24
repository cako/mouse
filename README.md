<p align="center">
  <img src="./gui-qt/resources/icons/mouse-icon-dark.svg" alt="Mouse icon" width="88" height="88" />
</p>

<h1 align="center">Mouse</h1>

<p align="center">
  <strong>Local-first research paper manager, PDF/DjVu reader, and citation graph built in Rust and Qt6. From the <a href="https://en.wikipedia.org/wiki/Mouseion"><i>Mouseion of Alexandria</i></a>.</strong>
</p>

<p align="center">
  <a href="https://github.com/cdacosta/mouse/actions/workflows/ci.yml"><img src="https://github.com/cdacosta/mouse/actions/workflows/ci.yml/badge.svg" alt="CI" /></a>
  <a href="https://github.com/cdacosta/mouse/releases/latest"><img src="https://img.shields.io/github/v/release/cdacosta/mouse?include_prereleases&amp;label=release" alt="Release" /></a>
  <a href="./LICENSE"><img src="https://img.shields.io/badge/license-MIT-blue.svg" alt="License: MIT" /></a>
  <img src="https://img.shields.io/badge/rust-1.80%2B-orange?logo=rust" alt="Rust 1.80+" />
  <img src="https://img.shields.io/badge/Qt-6.8%2B-41CD52?logo=qt&amp;logoColor=white" alt="Qt 6.8+" />
  <img src="https://img.shields.io/badge/platform-Linux%20%7C%20Windows-lightgrey" alt="Platforms: Linux | Windows" />
  <img src="https://img.shields.io/badge/MCP-ready-6f42c1" alt="MCP ready" />
</p>

---

## Screenshots

| Library | Topic Map | PDF Reader |
| :---: | :---: | :---: |
| <img src="./docs/screenshots/library.png" alt="Mouse Library View" width="100%" /> | <img src="./docs/screenshots/map.png" alt="Mouse Topic Map View" width="100%" /> | <img src="./docs/screenshots/reader.png" alt="Mouse PDF Reader View" width="100%" /> |

---

## Components

| Component | Description |
| --- | --- |
| **`mouse-qt`** | Desktop GUI built with Qt6: searchable library, built-in PDF/DjVu reader, interactive topic map, citation/reference explorer, unified Preferences dialog, and live Import Activity drawer. |
| **`mouse` (`mouse-cli`)** | Command-line engine for importing files/folders, watching your Inbox, batch arXiv/CrossRef/OpenAlex/Semantic Scholar enrichment, reference extraction, LaTeX `.tex` fulltext retrieval, embeddings, and 2D projections. |
| **`mouse-mcp`** | Read-only stdio [Model Context Protocol](https://modelcontextprotocol.io) server so AI agents can search your library, read paper text, and traverse citations. |
| **`mouse-core`** | Shared Rust library containing data models, SQLite + FTS5 storage, duplicate detection, resolvers, embeddings, and projection logic. |

---

## Features

- **Fast Import & Inbox Workflow**: Drop files or folders onto the app, use **File → Import File(s)… / Import Folder…** (copies into your managed library), or save papers into `~/Mouseion/Inbox` (automatically watched while Mouse is open — moves and renames files cleanly as `{author} - {year} - {title}.pdf`).
- **Add by DOI, arXiv, or ISBN**: **File → Add by DOI / arXiv / ISBN…** fetches metadata-only entries for DOIs/ISBNs (attach a PDF later) or pulls the PDF and LaTeX `.tex` source directly from arXiv.
- **Full Rate-Limit Compliance**: Strictly follows upstream API etiquette and ToS — arXiv 3-second sequential spacing with batched `id_list` metadata lookups (50 IDs/request) and permanent local source caching, CrossRef Polite Pool headers with concurrency caps, and respectful backoff for OpenAlex and Semantic Scholar.
- **Optional Embeddings & Topic Map**: `auto_enrich` is enabled by default; `auto_embed` is **off** by default so paid embedding calls only run when you opt in.
- **Duplicate Detection & Safe Cleanup**: Exact/content duplicates left in Inbox can be sent to the OS Trash with one click (**Clean Duplicates**).
- **One-Click Citations**: Copy BibTeX, APA, or IEEE citations from any paper.
- **Built-in Reader**: In-app PDF/DjVu viewing (with Normal, Sepia, and Dark reading tones) or launch in your system viewer.

---

## Installation

### Linux (`x86_64`)
```bash
curl -fsSL https://raw.githubusercontent.com/cdacosta/mouse/main/install.sh | sh
```
Installs `mouse-qt`, `mouse`, `mouse-mcp`, icon, and `.desktop` launcher into `~/.local/` (verifies SHA-256 checksums, no `sudo` required).

### Windows (`x86_64`)
Download and run `mouse-<version>-windows-x86_64-setup.exe` from the [Releases](https://github.com/cdacosta/mouse/releases/latest) page. It installs `mouse-qt`, `mouse`, and `mouse-mcp` with optional Start Menu/Desktop shortcuts and `PATH` integration.

### Build from Source

#### Prerequisites
- **Rust** 1.80+ (stable)
- **Qt 6.8+** (with `Qt6::Pdf` / `Qt6::Network` / `Qt6::Widgets`)
- **CMake** 3.24+ and **Ninja**
- **SQLite3** development headers
- *(Optional on Linux)* `libmupdf-dev`, `libdjvulibre-dev`, `libdbus-1-dev`, `poppler-utils`

#### Build & Install CLI / MCP
```bash
cargo build --release -p mouse-cli -p mouse-mcp
cargo install --path crates/mouse-cli --locked
```

#### Build Desktop GUI (`mouse-qt`)
```bash
cmake -S gui-qt -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build --parallel
./build/mouse-qt
```

---

## Configuration

Both `mouse-qt` and `mouse` share `~/.mouse/config.json` (editable via **Settings → Preferences…** (`Ctrl+,`) or `mouse config`):

```json
{
  "library_dir": "~/Mouseion",
  "inbox_dir": "~/Mouseion/Inbox",
  "filename_template": "{author} - {year} - {title}",
  "auto_enrich": true,
  "auto_embed": false,
  "watch_inbox": true
}
```

The SQLite database lives at `~/.mouse/mouse.db` (keep it local rather than inside cloud-synced folders).

### API Keys (Optional)
Configure credentials in **Settings → Preferences → API Keys** (stored in your OS keyring) or via `.env` (see `.env.example`):
- `GEMINI_API_KEY` / `OPENROUTER_API_KEY` — optional LLM fallback, AI search, and embeddings.
- `OPENALEX_API_KEY` / `SEMANTIC_SCHOLAR_API_KEY` — higher rate limits for scholarly metadata.

---

## Common CLI Commands

```bash
# Initialize config and folders
mouse config --init

# Copy/import files or folders into ~/Mouseion
mouse import ~/Downloads/paper.pdf ~/Downloads/papers/

# Watch ~/Mouseion/Inbox (moves & renames incoming files)
mouse watch

# Look up (or add with --add) a DOI, arXiv ID/URL, or ISBN
mouse lookup 1706.03762 --add
mouse lookup 10.1117/12.2611779 --add

# Run enrichment / references / embeddings explicitly
mouse enrich --references
mouse embed
mouse project

# Show library stats
mouse status

# Start the read-only MCP server over stdio
mouse mcp
```

---

## Testing

```bash
# Rust workspace
cargo fmt --all -- --check
cargo test --workspace

# Qt GUI
ctest --test-dir build --output-on-failure
```

---

## License

[MIT License](./LICENSE)
