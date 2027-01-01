<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="./gui-qt/resources/icons/mouse-icon-dark.svg" />
    <source media="(prefers-color-scheme: light)" srcset="./gui-qt/resources/icons/mouse-icon-light.svg" />
    <img src="./gui-qt/resources/icons/mouse-icon-dark.svg" alt="Mouse icon" width="88" height="88" />
  </picture>
</p>

<h1 align="center">Mouse</h1>

<p align="center">
  <strong>Local-first research paper manager, PDF/DjVu reader, and citation graph built in Rust and Qt6. From the <a href="https://en.wikipedia.org/wiki/Mouseion"><i>Mouseion of Alexandria</i></a>.</strong>
</p>

<p align="center">
  <a href="https://github.com/cako/mouse/actions/workflows/ci.yml"><img src="https://github.com/cako/mouse/actions/workflows/ci.yml/badge.svg" alt="CI" /></a>
  <a href="https://github.com/cako/mouse/releases/latest"><img src="https://img.shields.io/github/v/release/cako/mouse?include_prereleases&amp;label=release" alt="Release" /></a>
  <a href="./LICENSE"><img src="https://img.shields.io/badge/license-AGPL--3.0--or--later-blue.svg" alt="License: AGPL-3.0-or-later" /></a>
  <img src="https://img.shields.io/badge/rust-1.80%2B-orange?logo=rust" alt="Rust 1.80+" />
  <img src="https://img.shields.io/badge/Qt-6.8%2B-41CD52?logo=qt&amp;logoColor=white" alt="Qt 6.8+" />
  <img src="https://img.shields.io/badge/platform-Linux%20%7C%20Windows-lightgrey" alt="Platforms: Linux | Windows" />
  <img src="https://img.shields.io/badge/MCP-ready-6f42c1" alt="MCP ready" />
</p>

<p align="center">
  <a href="#getting-started">Getting Started</a> &middot;
  <a href="#features">Features</a> &middot;
  <a href="#installation">Installation</a> &middot;
  <a href="#advanced--developer-guide">Advanced &amp; CLI / MCP</a> &middot;
  <a href="#build-from-source">Build from Source</a>
</p>

---

## Gallery

| Library | Topic Map | PDF Reader | Citation Family Tree |
| :---: | :---: | :---: | :---: |
| <picture><source media="(prefers-color-scheme: dark)" srcset="./docs/screenshots/library-dark.png" /><source media="(prefers-color-scheme: light)" srcset="./docs/screenshots/library-light.png" /><img src="./docs/screenshots/library-dark.png" alt="Mouse Library View" width="100%" /></picture> | <picture><source media="(prefers-color-scheme: dark)" srcset="./docs/screenshots/map-dark.png" /><source media="(prefers-color-scheme: light)" srcset="./docs/screenshots/map-light.png" /><img src="./docs/screenshots/map-dark.png" alt="Mouse Topic Map View" width="100%" /></picture> | <picture><source media="(prefers-color-scheme: dark)" srcset="./docs/screenshots/reader-dark.png" /><source media="(prefers-color-scheme: light)" srcset="./docs/screenshots/reader-light.png" /><img src="./docs/screenshots/reader-dark.png" alt="Mouse PDF Reader View" width="100%" /></picture> | <picture><source media="(prefers-color-scheme: dark)" srcset="./docs/screenshots/family-dark.png" /><source media="(prefers-color-scheme: light)" srcset="./docs/screenshots/family-light.png" /><img src="./docs/screenshots/family-dark.png" alt="Mouse Citation Family Tree View" width="100%" /></picture> |

---

## Getting Started

### Features

- **Fast Import & Inbox**: Drag-and-drop files or folders into your library, or drop into `~/Mouseion/Inbox` to auto-move and rename as `{author} - {year} - {title}.pdf`. Editing metadata or applying lookups in `mouse-qt` automatically keeps managed filenames in sync.
- **Built-in Reader**: Fast in-app PDF reader on Linux and Windows (Auto, Normal, Sepia, Dark; DjVu on Linux) with double-column reading mode (including scanned-PDF detection), interactive citation hover previews, triple-click sentence selection, `Alt+Left`/`Alt+Right` navigation history, and live auto-reload for standalone PDFs.
- **Add by Identifier**: Add DOIs/ISBNs as metadata-only entries (attach PDFs later), or pull PDFs + `.tex` sources directly from arXiv.
- **Citation Family Tree**: Trace ancestors and descendants around any paper in vertical or horizontal layout, spot cited works missing from your library, pull additional citing papers from OpenAlex, and optionally label connections with an AI model.
- **One-Click Citations & Safe Cleanup**: Copy BibTeX, APA, or IEEE citations from any paper, and move flagged Inbox duplicates to OS Trash with **Clean Duplicates**.
- **Opt-in AI & Embeddings**: Metadata enrichment (`auto_enrich`) is on by default; paid embeddings (`auto_embed`) stay off unless you enable them.

### Installation

#### Linux (`x86_64`)
```bash
curl -fsSL https://raw.githubusercontent.com/cako/mouse/main/install.sh | sh
```
Installs `mouse-qt`, `mouse`, `mouse-mcp`, icon, and `.desktop` launcher into `~/.local/` (verifies SHA-256 checksums, no `sudo` required).

For local OCR (searchable text layers on scanned PDFs) and DjVu text extraction, optionally install:
```bash
# Debian / Ubuntu
sudo apt install poppler-utils tesseract-ocr djvulibre-bin

# Fedora
sudo dnf install poppler-utils tesseract djvulibre

# Arch Linux
sudo pacman -S poppler tesseract tesseract-data-eng djvulibre
```

#### Windows (`x86_64`)
Download and run `mouse-<version>-windows-x86_64-setup.exe` from the [Releases](https://github.com/cako/mouse/releases/latest) page. It installs `mouse-qt`, `mouse`, and `mouse-mcp` with optional Start Menu/Desktop shortcuts and `PATH` integration. Local OCR uses the built-in Windows OCR API (`Windows.Media.Ocr` + `Windows.Data.Pdf`) with no extra installs.

### First-Time Setup

Open `mouse-qt` to walk through the 7-step setup wizard (Library, Reader, Map, Family Tree, Folders, API Keys, Ready), or configure anytime in **Settings → Preferences…** (`Ctrl+,`):
- **Library & Inbox**: Defaults to `~/Mouseion` and `~/Mouseion/Inbox`.
- **API Keys (Optional)**: Stored in your OS keyring — add `OPENROUTER_API_KEY` or `GEMINI_API_KEY` for LLM fallback, AI search, and embeddings, plus optional `OPENALEX_API_KEY`, `SEMANTIC_SCHOLAR_API_KEY`, or Mathpix credentials for higher metadata rate limits and math OCR.

---

## Advanced & Developer Guide

### Components

| Component | Description |
| --- | --- |
| **`mouse-qt`** | Desktop GUI built with Qt6: searchable library, built-in PDF/DjVu reader, interactive topic map, citation family tree, reference explorer, unified Preferences dialog, and live Import Activity drawer. |
| **`mouse`** | Command-line engine for importing files/folders, watching your Inbox, batch arXiv/CrossRef/OpenAlex/Semantic Scholar enrichment, reference extraction, LaTeX `.tex` fulltext retrieval, embeddings, and 2D projections. |
| **`mouse-mcp`** | Stdio [Model Context Protocol](https://modelcontextprotocol.io) server so AI agents can search your library, read paper text, traverse citations, and add/update papers (`--read-only` disables write tools). |
| **`mouse-core`** | Shared Rust library containing data models, SQLite + FTS5 storage, duplicate detection, cross-process rate-limited resolvers, embeddings, and projection logic. |

### Configuration & Storage

Both `mouse-qt` and `mouse` share `~/.mouse/config.json` (editable via `Ctrl+,` or `mouse config`):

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

- **Database**: `~/.mouse/mouse.db` (keep local rather than inside cloud-synced folders).
- **Environment keys**: API keys can also be set via `.env` (see [`.env.example`](./.env.example)) instead of the OS keyring.
- **API Rate Limits**: Enforced cross-process across `mouse`, `mouse-mcp`, and `mouse-qt` (arXiv 3s spacing with batched `id_list` calls and local source caching, CrossRef Polite Pool, and backoff for OpenAlex/Semantic Scholar).

### CLI & MCP Commands

Most everyday workflows are also available directly in `mouse-qt`:

| Task | CLI | GUI (`mouse-qt`) |
| --- | --- | --- |
| Init config & folders | `mouse config --init` | **Settings → Preferences → Library & Inbox** |
| Import files / folders | `mouse import <paths...>` | **File → Import File(s)… / Import Folder…** or drag & drop |
| Import BibTeX | `mouse import-bibtex <file.bib>` | CLI only |
| Watch / sync Inbox | `mouse watch` | Automatic while open, or **File → Sync Inbox Now** |
| Add DOI / arXiv / ISBN | `mouse lookup <id> --add` | **File → Add by DOI / arXiv / ISBN…** |
| Find citing papers | `mouse cited-by <query>` | **Family Tree → Find more papers citing this** |
| Label citation links | `mouse label-links [--model <name>]` | **Family Tree → Label connections** |
| Enrich pending | `mouse enrich --references` | **Import Activity → Enrich Pending** |
| Embed pending | `mouse embed` | **Import Activity → Embed Pending** |
| Recompute 2D map | `mouse project` | CLI only *(Map tab auto-groups on load)* |
| Library stats | `mouse status` | Status bar count *(CLI for full breakdown)* |
| Start MCP server | `mouse mcp [--read-only]` | CLI only (stdio) |

### Build from Source

#### Prerequisites
- **Rust** 1.80+ (stable)
- **Qt 6.8+** (with `Qt6::Pdf` / `Qt6::Network` / `Qt6::Widgets`)
- **CMake** 3.24+ and **Ninja**
- **SQLite3** development headers (on Windows via `vcpkg`: `sqlite3[core,fts5]:x64-windows` and `libmupdf:x64-windows`)
- *(Optional on Linux)* `libmupdf-dev`, `libdjvulibre-dev`, `libdbus-1-dev`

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

### Testing

```bash
# Rust workspace
cargo fmt --all -- --check
cargo test --workspace

# Qt GUI
ctest --test-dir build --output-on-failure
```

---

## Contributing

This project is currently **not accepting contributions**. Issues, Pull Requests, Discussions, and Projects are disabled on this repository for now.

## License

[GNU AGPL v3.0 or later](./LICENSE) (selected for compatibility with MuPDF; DjVuLibre is GPL-2.0-or-later and Qt6 is LGPL-3.0 dynamically linked).
