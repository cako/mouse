# Agent Guidelines & Repository Manual: Mouse

Welcome to **Mouse** (Mouseion), a local-first research paper manager, PDF/DjVu reader, and citation graph licensed under **AGPL-3.0-or-later**.

This document serves as the primary guidance file for AI agents working on this repository.

---

## 1. Project Overview & Architecture

- **`mouse-core`** (`crates/mouse-core`):
  - Data models (`Document`, `Author`, `ReferenceNode`, `Venue`, `ProcessingStatus`, metadata-only support).
  - Shared config (`~/.mouse/config.json`: `library_dir`, `inbox_dir`, `filename_template`, `auto_enrich`, `auto_embed`, `watch_inbox`), canonical filename formatting, and safe copy/move helpers.
  - Storage engine (`Database` using SQLite with FTS5 lexical search).
  - Resolvers for arXiv (`ArxivClient` with batched `id_list` metadata and `download_pdf`), CrossRef, OpenAlex, Semantic Scholar, and ISBN.
  - Duplicate detection, SimHash, embeddings (`gemini-embedding-2`, 768-d), and 2D FIt-SNE projection (body chunks weighted proportionally by `char_len`).
- **`mouse-cli`** (`crates/mouse-cli`, binary: **`mouse`**):
  - `import`, `watch` (`--once`, `--progress-json`), `ingest`, `enrich`, `references`, `fulltext`, `embed`, `project`, `lookup` (`--add` for DOI/arXiv/ISBN), `config`, `status`, `mcp`.
- **`mouse-mcp`** (`crates/mouse-mcp`):
  - Stdio MCP server for AI agents (with serialized write tools `add_paper` / `update_paper_metadata`, and `--read-only` to disable writes).
- **`mouse-qt`** (`gui-qt/`):
  - Desktop GUI built with Qt6 (C++23, CMake/Ninja, CTest): Library, built-in PDF/DjVu viewer (`Qt6::Pdf` on Windows, MuPDF/DjVuLibre on Linux), Topic Map, Import Activity drawer (with built-in `QFileSystemWatcher` Inbox watcher and **Clean Duplicates**), and unified sidebar Preferences dialog (`Ctrl+,`).
- *Archived*: `mouse-gui-dioxus` and `mouse-gui-eframe` live on branches `archive/gui-dioxus` and `archive/gui-eframe` (no longer on `main`).

---

## 2. Mandatory Rules for Agents

Specialized rules are defined in `.agents/rules/`:

1. **[Testing Standards](file:///.agents/rules/testing.md)** (`.agents/rules/testing.md`):
   - **Two-Tier Test Structure**: Unit tests test internal/private items; integration tests in `tests/` test the public contract.
   - **Large Unit Tests**: When a module's tests exceed ~100 lines or require heavy fixtures, extract them into `src/<module>/tests.rs` with `#[cfg(test)] mod tests;` in the parent module. Do not inflate source files past ~400 lines with test code.
   - **Consolidated Integration Tests**: Every `.rs` file in `tests/` creates a separate binary. Keep integration tests grouped into 1–2 test runners to prevent slow link times.
   - **Centralized Test Fixtures**: Always use `crates/mouse-core/src/test_utils.rs` (`mock_document`, `mock_author`, `mock_file`, `mock_reference`) instead of manually populating 25 struct fields.
   - Always run `cargo test -p <crate>`, `cargo fmt --all`, `cargo check --workspace --all-targets`, and (when touching `gui-qt/`) `cmake --build build -j && ctest --test-dir build --output-on-failure`.
   - Integration tests depending on local `sample_articles/` PDFs must skip gracefully when the folder is absent (never commit copyrighted PDFs).

2. **[Formatting & IDE Parity](file:///.agents/rules/formatting.md)** (`.agents/rules/formatting.md`):
   - **Automated Formatting**: Always format Rust code using `cargo fmt --all` (verify clean with `cargo fmt --all -- --check`).
   - **IDE (rust-analyzer) Parity**: Always use `cargo check --workspace --all-targets`.
   - **Windows MSVC Portability**: In `gui-qt/tests/`, pass `path.string().c_str()` to `sqlite3_open*` (not `path.c_str()`, which is `wchar_t*` on Windows), use `qputenv`/`qunsetenv` instead of POSIX `setenv`/`unsetenv`, and build `sqlite3[core,fts5]:x64-windows` via `vcpkg`.

3. **[API Etiquette & ToS](file:///.agents/rules/api-guidelines.md)** (`.agents/rules/api-guidelines.md`):
   - **arXiv**: Maximum 1 request every 3 seconds. Required custom User-Agent. Batch metadata with `id_list` (50 IDs/request) and download `.tex`/PDFs sequentially. Cache permanently in `~/.mouse/cache/arxiv_sources/`.
   - **CrossRef**: Use the Polite Pool with contact email in User-Agent (`Mouse/0.1 (mailto:...)`). Maximum 5 concurrent requests.
   - **Mathpix**: Check arXiv for free `.tex` sources before using paid OCR. Scale images to 200–300 DPI JPEG.
   - **LLM Context**: Strip TeX comments before packing into Gemini/Claude context windows. Respect user privacy.
   - **Copyright**: Never redistribute copyrighted papers. Keep user libraries and `~/.mouse/` local; never commit `sample_articles/`.

4. **[Architecture & Runtime Safety](file:///.agents/rules/architecture.md)** (`.agents/rules/architecture.md`):
   - **Async/Blocking Runtime Safety**: Never drop a Tokio runtime or block inside an async context. Use `crate::http_client::run_blocking_safe` or `std::thread::spawn` with channel notifications.
   - **Managed Library Layout**: Explicit imports **copy** into `library_dir` (`~/Mouseion` default); Inbox watching **moves** and renames files; existing files in `~/Articles` are never modified by default.
   - **CLI Installation**: Remember to reinstall `~/.cargo/bin/mouse` (`cargo install --path crates/mouse-cli --force --locked`) when testing `mouse-cli` changes from `mouse-qt`.

5. **[C++ / Qt6 Memory Management & Performance](file:///.agents/rules/cpp-memory-and-performance.md)** (`.agents/rules/cpp-memory-and-performance.md`):
   - **RAII & Pointer Discipline**: Wrap all C-library handles (`fz_*`, `ddjvu_*`, `sqlite3*`, `CFTypeRef`, `PCREDENTIALW`) in RAII; use `QPointer<T>` for nullable/transient/cross-widget `QObject*`s; avoid defensive `nullptr` checks on unconditionally constructed children; delete dead pointers immediately.
   - **Lifetime Safety**: Snapshot data by value before any nested modal (`QMenu::exec()`, `QDialog::exec()`, `QFileDialog`, `QMessageBox`) or `reload_database()`; never use `QPointer` as a cross-thread keep-alive (dispatch via `QCoreApplication::instance()`); always pass `this` as `connect()` context when capturing `[this]`; drain `QThreadPool`s on `aboutToQuit`.
   - **C-FFI Safety**: Never run MuPDF operations on shared `base_ctx_` after `open()` (clone per-call `FzContextPtr`); keep C++ allocations/exceptions out of `fz_try` and C callbacks; evaluate `sqlite3_column_blob()` before `sqlite3_column_bytes()`.
   - **Latency & Memory Footprint**: Keep GUI-thread work under ~8–16 ms (no blocking I/O or per-cell `QObject`/font allocations in `paint()`); bound every `QPixmap`/`QImage`/elide cache with explicit eviction; separate `doc_epoch_` from `render_epoch_`; verify ownership/threading changes with `-DMOUSE_ENABLE_SANITIZERS=ON` (ASan + UBSan).

6. **[Release Procedure](file:///.agents/rules/releasing.md)** (`.agents/rules/releasing.md`):
   - **Versioning & Tagging**: Verify CI is green, bump `[workspace.package].version` in `Cargo.toml`, refresh `Cargo.lock` (`cargo check --workspace --all-targets`), update `CHANGELOG.md`, commit `Bump version to X.Y.Z`, and push an annotated `vX.Y.Z` tag to trigger `.github/workflows/release.yml`.

---

## 3. Historical Design Artifacts

Early design documents live in `artifacts/` (historical reference; current architecture is documented above and in [README.md](./README.md)):
- `00_roadmap.md`: Implementation milestones and phases.
- `01_system_architecture.md`: High-level system architecture and data flows.
- `02_components_mapping.md`: Submodules, trait designs, and data structures.
- `03_ai_and_decompilation_pipeline.md`: Math OCR, figure analysis, and massive-context pipelines.
- `04_citation_and_graph_engine.md`: Reference mapping and citation graphs.
- `05_database_and_vector_storage.md`: SQLite, FTS5, and vector database trade-offs.
- `07_api_tos_and_agent_guidelines.md`: Full API legal and rate limit policies.
