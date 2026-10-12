# Agent Guidelines & Repository Manual: Mouse

Welcome to **Mouse** (named after the ancient *Mouseion* of Alexandria), an AI-first research paper manager, exploration engine, and citation knowledge graph.

This document serves as the primary guidance file for AI agents (Antigravity, Gemini Code Assist, etc.) working on this repository.

---

## 1. Project Overview & Crate Architecture

Mouse is organized as a Cargo workspace with dedicated crates:

- **`mouse-core`** (`crates/mouse-core`):
  - Data models (`Document`, `Author`, `ReferenceNode`, `Venue`, `ProcessingStatus`).
  - Storage engine (`Database` using SQLite with FTS5 lexical search).
  - High-performance `LibraryScanner` for indexing 1,400+ papers in `~/Articles`.
  - BibTeX and citation formatter (APA, IEEE, Chicago, etc.).
  - Resolvers for arXiv (`ArxivClient`) and CrossRef (`CrossrefClient`).
  - SimHash and vector DB integrations.
- **`mouse-gui-dioxus`** (`crates/mouse-gui-dioxus`):
  - Modern desktop UI built with Dioxus 0.6 Desktop / WebKit.
- **`mouse-gui-eframe`** (`crates/mouse-gui-eframe`):
  - Native desktop UI built with `eframe`/egui.

---

## 2. Mandatory Rules for Agents

Specialized rules are defined in `.agents/rules/`:

1. **[Testing Standards](file:///.agents/rules/testing.md)** (`.agents/rules/testing.md`):
   - **Two-Tier Test Structure**: Unit tests test internal/private items; integration tests in `tests/` test the public contract.
   - **Large Unit Tests**: When a module's tests exceed ~100 lines or require heavy fixtures, extract them into `src/<module>/tests.rs` with `#[cfg(test)] mod tests;` in the parent module. Do not inflate source files past ~400 lines with test code.
   - **Consolidated Integration Tests**: Every `.rs` file in `tests/` creates a separate binary. Keep integration tests grouped into 1–2 test runners to prevent slow link times.
   - **Centralized Test Fixtures**: Always use `crates/mouse-core/src/test_utils.rs` (`mock_document`, `mock_author`, `mock_file`, `mock_reference`) instead of manually populating 25 struct fields.
   - Always run `cargo test -p <crate>`, `cargo fmt --all`, and `cargo check --workspace --all-targets` before concluding changes.

2. **[Formatting & IDE Parity](file:///.agents/rules/formatting.md)** (`.agents/rules/formatting.md`):
   - **Automated Formatting**: Always format code using `cargo fmt --all` (verify clean with `cargo fmt --all -- --check`).
   - **IDE (rust-analyzer) Parity**: Always use `cargo check --workspace --all-targets` to verify all crates, test targets, and benches so CLI verification matches IDE language server diagnostics.
   - **Dioxus RSX Safety**: Avoid complex expressions or nested double quotes inside `rsx!` string interpolation; pre-compute strings into variables and wrap helper components in `{ ... }`.

3. **[API Etiquette & ToS](file:///.agents/rules/api-guidelines.md)** (`.agents/rules/api-guidelines.md`):
   - **arXiv**: Maximum 1 request every 3 seconds. Required custom User-Agent. Sequential downloads only. Cache permanently in `~/.mouse/cache/arxiv_sources/`.
   - **CrossRef**: Use the Polite Pool with contact email in User-Agent (`Mouse/0.1 (mailto:...)`). Maximum 5 concurrent requests.
   - **Mathpix**: Check arXiv for free `.tex` sources before using paid OCR. Scale images to 200–300 DPI JPEG.
   - **LLM Context**: Strip TeX comments before packing into Gemini/Claude context windows. Respect user privacy.
   - **Copyright**: Treat `~/Articles` as read-only. Store all caches in `~/.mouse/`. Never redistribute copyrighted papers.

4. **[Architecture & Runtime Safety](file:///.agents/rules/architecture.md)** (`.agents/rules/architecture.md`):
   - **Async/Blocking Runtime Safety**: Never drop a Tokio runtime or block inside an async context. Use `crate::http_client::run_blocking_safe` or `std::thread::spawn` with channel notifications.
   - **User Library Integrity**: `~/Articles` is never modified or moved by default.

---

## 3. Reference Artifacts

Comprehensive design and research documents are available in `artifacts/`:
- `00_roadmap.md`: Implementation milestones and phases.
- `01_system_architecture.md`: High-level system architecture and data flows.
- `02_components_mapping.md`: Submodules, trait designs, and data structures.
- `03_ai_and_decompilation_pipeline.md`: Math OCR, figure analysis, and massive-context pipelines.
- `04_citation_and_graph_engine.md`: Reference mapping and citation graphs.
- `05_database_and_vector_storage.md`: SQLite, FTS5, and vector database trade-offs.
- `07_api_tos_and_agent_guidelines.md`: Full API legal and rate limit policies.
