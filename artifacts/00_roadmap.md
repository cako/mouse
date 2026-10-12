# 00: Mouse Development Roadmap & Milestones

This document defines the progressive implementation roadmap for **Mouse** (Alexandria Mouseion).

---

## 1. Roadmap Architecture Diagram

```mermaid
flowchart TD
    subgraph P1 ["Phase 1: Foundation (Complete)"]
        A1["Cargo Workspace & Core Models"] --> A2["Library Scanner (~/Articles)"]
        A2 --> A3["High-Performance Indexing (109 ms)"]
        A3 --> A4["Native Desktop GUI with Search & BibTeX Copy"]
        A4 --> A5["System PDF Viewer Launch (xdg-open)"]
    end

    subgraph P2 ["Phase 2: Sources, Resolvers & Caching"]
        B1["Arbitrary PDF Source Ingestion"] --> B2["~100 PDF Sample Experiment Dataset"]
        B2 --> B3["CrossRef REST & arXiv Export Resolvers"]
        B3 --> B4["Local Database Storage (SQLite + sqlite-vec / LanceDB)"]
    end

    subgraph P3 ["Phase 3: AI & Massive-Context Orchestration"]
        C1["Gemini 2.0 / 1.5 Provider Integration"] --> C2["Mathpix OCR Client Verification"]
        C2 --> C3["Full-Paper Massive Context Pipeline"]
        C3 --> C4["Cross-Paper Synthesis & Chat Engine"]
    end

    subgraph P4 ["Phase 4: Math & Graph Decompilation"]
        D1["arXiv Source (.tar.gz) TeX Extractor"] --> D2["Gemini / Mathpix Math OCR (.tex)"]
        D2 --> D3["Figure & Graph Decompiler (Axes, Labels, Colorbars)"]
        D3 --> D4["Structured Figure Data Storage (JSON)"]
    end

    subgraph P5 ["Phase 5: Knowledge Graph & Exploration UI"]
        E1["Reference Extraction & Local Matching"] --> E2["Citation Network Graph (petgraph)"]
        E2 --> E3["Interactive Graph Navigation Canvas"]
    end

    P1 --> P2 --> P3 --> P4 --> P5
```

---

## 2. Milestone Details

### Phase 1: Foundation (Completed)
- [x] Initial Cargo workspace created (`mouse-core`, `mouse-gui`).
- [x] High-performance `LibraryScanner` indexing 1,400+ PDFs in ~100 ms with static regexes.
- [x] Fast filename and Mendeley convention heuristics.
- [x] Native `eframe`/egui desktop GUI with real-time substring filtering.
- [x] One-click BibTeX and APA citation copying to system clipboard.
- [x] System PDF viewer invocation via `opener` (`xdg-open`).

### Phase 2: Arbitrary Sources, Experiment Set & Resolvers (In Progress)
- [ ] Support arbitrary PDF sources: single file drag/select, custom directories, folder crawling.
- [ ] Curate a ~100 PDF experiment dataset (`sample_articles/`):
  - 50 arXiv papers with available source `.tex` bundles.
  - 50 non-arXiv journal/scanned papers without `.tex` for OCR testing.
- [ ] Implement `mouse-resolver` for DOI (CrossRef) and arXiv IDs.
- [ ] Setup embedded database: SQLite metadata storage + `sqlite-vec` or LanceDB for embeddings.

### Phase 3: AI & Massive Context
- [x] Verify Mathpix API key authentication.
- [ ] Integrate Google Gemini API (`GEMINI_API_KEY`) for text, embedding, and multimodal vision.
- [ ] Implement multi-paper massive context assembler (packing up to 50 complete papers into Gemini's 1M+ token window).
- [ ] Build interactive research inquiry panel.

### Phase 4: Math & Figure Decompilation
- [ ] arXiv source downloader (`https://arxiv.org/e-print/{arxiv_id}`) extracting LaTeX files.
- [ ] Mathpix and Gemini Vision decompilation fallback for non-arXiv PDFs.
- [ ] Figure extraction and graph decompilation: parse plot type, axes bounds, units, colorbar range, and data trends into JSON.

### Phase 5: Knowledge Graph & Navigation
- [ ] Parse bibliographies and build directed citation graph.
- [ ] Match references with local library files.
- [ ] Interactive graph canvas enabling cross-paper hopping.
