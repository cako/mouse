# Mouse: High-Level System Architecture

> **Mouse** (named after the ancient *Mouseion* of Alexandria) is an AI-first research paper manager, exploration engine, and knowledge graph designed to supersede traditional tools like Mendeley.

---

## 1. Architectural Philosophy

Traditional reference managers are static relational databases with attached PDF viewers. Mouse is built on three foundational principles:

1. **AI-First & Massive Context**: Modern LLMs (like Gemini 1.5/2.0 with 1M–2M token context windows) eliminate the arbitrary trade-off between lossy summarization and unsearchable full text. Mouse uses massive-context orchestration to feed entire papers, chapters, or cross-paper corpora directly to the reasoning engine when synthesizing or connecting concepts.
2. **Decompiled Representations**: A PDF is a lossy display format. Mouse decompiles papers into first-class semantic assets:
   - **Math & Text**: Extracted into clean LaTeX (`.tex`) and Markdown from arXiv sources or multimodal vision decompilation (Gemini Vision / Mathpix).
   - **Figures & Graphs**: Parsed into extracted data points, axis labels, colorbars, and qualitative trend descriptions.
3. **Graph-Centric Navigation**: References are not static text strings in a bibliography; they form a directed knowledge graph connecting papers, ideas, and citations across your entire local library (`~/Articles`) and global academic registries (arXiv, CrossRef).

---

## 2. System Architecture Diagram

```mermaid
flowchart TB
    subgraph UI ["User Interface Layer"]
        GUI["Mouse GUI (eframe/egui / Tauri TS)"]
        CLI["Mouse CLI (Inspection & Bulk Ops)"]
    end

    subgraph Core ["Core Engine (mouse-core)"]
        Scanner["Library Scanner (~/Articles)"]
        Parser["Filename & PDF Metadata Parser"]
        BibEngine["BibTeX & Citation Formatter"]
        Storage["Storage Engine (SQLite + Local Cache)"]
    end

    subgraph Resolvers ["External Resolvers (mouse-resolver)"]
        CrossRef["CrossRef API (DOI)"]
        ArxivAPI["arXiv API (arXiv ID)"]
        SemanticScholar["Semantic Scholar / OpenAlex"]
    end

    subgraph AIDecompiler ["AI & Decompiler Engine (mouse-ai & mouse-decompiler)"]
        GeminiAdapter["Gemini Adapter (GEMINI_API_KEY)"]
        ClaudeAdapter["Claude Adapter (Optional)"]
        ArxivSrc["arXiv Source (.tar.gz) Downloader"]
        MathOCR["Math Decompiler (Gemini / Mathpix)"]
        FigureAnalyzer["Graph & Figure Decompiler"]
    end

    subgraph GraphSearch ["Search & Knowledge Graph (mouse-graph & mouse-search)"]
        RefGraph["Reference Network & Idea Graph"]
        VectorDB["Chapter/Section Vector Store"]
        ContextOrchestrator["Massive-Context Search Engine"]
    end

    %% Connections
    GUI --> Scanner
    GUI --> BibEngine
    GUI --> RefGraph
    GUI --> ContextOrchestrator

    Scanner --> Storage
    Storage --> RefGraph
    Storage --> VectorDB

    Parser --> Resolvers
    Resolvers --> Storage

    Storage --> AIDecompiler
    AIDecompiler --> VectorDB
    AIDecompiler --> Storage
```

---

## 3. Data Storage & Local Directory Layout

Mouse respects the user's existing filesystem layout (`~/Articles`) and never alters or renames source PDFs unless explicitly requested. All metadata, caches, decompiled `.tex` files, and vector indices reside in a dedicated local application directory:

```
~/.mouse/
├── config.toml               # User configuration, active providers, UI preferences
├── mouse.db                  # SQLite database (articles, metadata, references, tags)
├── vectors/                  # Vector index for chapter/section embeddings
├── cache/
│   ├── tex/                  # Decompiled .tex / markdown versions of papers
│   │   └── {paper_id}.tex
│   ├── figures/              # Extracted figures and JSON decompiler analysis
│   │   └── {paper_id}/
│   │       ├── fig_1.png
│   │       └── fig_1_decompiled.json
│   └── arxiv_sources/        # Raw arXiv .tar.gz unpacked trees
│       └── {arxiv_id}/
```

---

## 4. Key Submodule Boundaries

The application is structured as a Rust workspace with clean modular crate boundaries:

| Crate / Module | Responsibility | External Dependencies |
| :--- | :--- | :--- |
| `mouse-core` | Data models (`Article`, `Author`, `Citation`), library scanner (`~/Articles`), BibTeX generator, SQLite persistence. | `rusqlite`, `serde`, `walkdir`, `regex` |
| `mouse-resolver` | Network metadata resolvers for DOI and arXiv IDs. | `reqwest`, `quick-xml`, `serde_json` |
| `mouse-ai` | LLM abstraction layer with streaming and massive-context support. Currently integrates Gemini API via `GEMINI_API_KEY`. | `reqwest`, `tokio`, `futures` |
| `mouse-decompiler` | Math decompilation to LaTeX, arXiv source retrieval, and figure/graph decompilation. | `mouse-ai`, `flate2`, `tar`, `image` |
| `mouse-graph` | Reference graph extraction, citation network traversal, and relationship discovery. | `petgraph`, `rusqlite` |
| `mouse-search` | Hybrid search engine: lexical BM25 + section/chapter semantic search + massive-context RAG. | `mouse-ai`, `sqlite-vec` / local embeddings |
| `mouse-gui` | Interactive desktop application displaying the library, search, citation copying, and graph views. | `eframe` / `egui`, `rfd` (file dialogs) |
