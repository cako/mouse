# System Architecture & Code Conventions for Mouse

Extracted from repo architecture specifications in `artifacts/`.

---

## 1. Core Principles

1. **AI-First & Massive Context**: Exploit large context windows (1M+ tokens in Gemini) to ingest complete papers and cross-paper corpora without lossy chunking.
2. **Decompiled Representations**: Decompile PDFs into semantic first-class assets:
   - LaTeX source (`.tex`) and Markdown.
   - Decompiled figures (JSON schema with plot types, axis ranges, units, and colorbars).
3. **Graph-Centric Navigation**: References are directed knowledge graph edges connecting papers across local library (`~/Articles`) and external registries (CrossRef, arXiv).

---

## 2. Filesystem Layout & User Data

- **Primary Library (`~/Articles`) is Read-Only**: Never mutate, delete, or rename files in `~/Articles` without explicit user confirmation.
- **Application Directory (`~/.mouse/`)**:
  - `~/.mouse/mouse.db`: SQLite database for metadata, FTS5 fulltext search, and citation graphs.
  - `~/.mouse/cache/tex/`: Decompiled `.tex` / markdown paper sources.
  - `~/.mouse/cache/figures/`: Extracted figures and JSON decompiler analysis.
  - `~/.mouse/cache/arxiv_sources/`: Unpacked arXiv `.tar.gz` trees.
  - `~/.mouse/lancedb/`: Vector database for LanceDB embeddings.

---

## 3. Async & Blocking Safety Rule

- **Do Not Drop Tokio Runtime inside Blocking Context**: Calling synchronous network or database operations that spin up or tear down a Tokio runtime from inside an async runtime context causes panic:
  ```text
  Cannot drop a runtime in a context where blocking is not allowed.
  ```
- **Pattern**:
  - In library functions: Use `crate::http_client::run_blocking_safe` or pass blocking calls through dedicated thread pools.
  - In GUI components (Dioxus/eframe): Offload CPU-heavy or blocking tasks to `std::thread::spawn` with `futures_channel::oneshot::channel()` or async spawn, never blocking the main UI event loop.
