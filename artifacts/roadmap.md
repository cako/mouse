# Mouse: Development Roadmap & Milestones

This document defines the progressive implementation roadmap for Mouse.

---

## Milestone Overview

```mermaid
gantt
    title Mouse Development Roadmap
    dateFormat  X
    axisFormat  Day %d

    section Phase 1: Foundation
    Rust Project Workspace & Core Models        :active, p1_1, 0, 1
    Library Scanner (~/Articles)                :active, p1_2, 0, 1
    Native GUI (List, Filter, Details, BibTeX)  :active, p1_3, 0, 1
    System PDF Viewer Launcher                  :active, p1_4, 0, 1

    section Phase 2: Metadata & Resolvers
    CrossRef & arXiv Network Resolvers          :p2_1, 1, 2
    SQLite Persistence & Local Caching          :p2_2, 1, 2
    BibTeX & Citation Copy Modes (APA, IEEE)    :p2_3, 1, 2

    section Phase 3: AI & Massive Context
    Gemini API Integration (.env)               :p3_1, 2, 3
    Massive Context Pipeline (Full Paper RAG)   :p3_2, 2, 3
    Interactive Scholar Q&A                     :p3_3, 2, 3

    section Phase 4: Math & Graph Decompilation
    arXiv Source .tar.gz Extraction             :p4_1, 3, 4
    Gemini / Mathpix Math Decompiler to .tex    :p4_2, 3, 4
    Figure & Graph Decompiler (Axes, Colorbars) :p4_3, 3, 4

    section Phase 5: Knowledge Graph
    Reference Extraction & Local Matching       :p5_1, 4, 5
    Citation Graph Explorer & Navigation        :p5_2, 4, 5
```

---

## Phase 1: Foundation (Current Target)
- [x] Architecture specifications and component mappings registered in `artifacts/`.
- [ ] Initialize Cargo workspace for `mouse` (`mouse-core`, `mouse-gui`).
- [ ] Implement `LibraryScanner` pointing to `~/Articles`:
  - Recursively index all 1,400+ PDFs.
  - Parse `[Author] - [Year] - [Title].pdf` filenames and identify arXiv IDs.
- [ ] Build the Phase 1 Desktop GUI (using `eframe` / `egui`):
  - Fast searchable list of papers with live search filtering.
  - Selected paper detail pane showing Title, Authors, Year, File Path.
  - **Copy BibTeX** button with clipboard feedback.
  - **Open PDF** button invoking the system PDF viewer (`xdg-open`).
  - Dark mode aesthetic inspired by research workstations.
- [ ] Verification: Test scanning and GUI launch with user's actual `~/Articles` library.

---

## Phase 2: Metadata & Resolvers
- [ ] Implement `mouse-resolver` with async CrossRef and arXiv clients.
- [ ] Add SQLite database (`~/.mouse/mouse.db`) to cache resolved metadata.
- [ ] Add DOI / arXiv search input to resolve papers on-demand.
- [ ] Support formatted citation copying (APA, Chicago, IEEE, MLA).

---

## Phase 3: Gemini AI & Massive Context
- [ ] Integrate `GEMINI_API_KEY` from `.env`.
- [ ] Build multi-paper context assembler (pack complete papers into 1M token window).
- [ ] Chat panel: Ask questions across papers in your library.

---

## Phase 4: Math & Graph Decompilation
- [ ] Download raw arXiv `.tar.gz` and extract `.tex` source for arXiv papers.
- [ ] Gemini Vision math transcription pipeline for non-arXiv PDFs.
- [ ] Graph/Figure decompilation: extract axes, labels, colorbars, data trends into JSON.

---

## Phase 5: Reference Map & Knowledge Graph
- [ ] Extract bibliography from papers and match with local files in `~/Articles`.
- [ ] Interactive citation map: click references to jump between papers.
- [ ] Hub discovery: find most influential papers in your collection.
