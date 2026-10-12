# Mouse: AI, Decompilation & Massive-Context Pipelines

This document specifies the technical design for the AI pipelines: Math Decompilation, Figure/Graph Decompilation, and Massive-Context Search.

---

## 1. Math Decompilation Pipeline

### 1.1 Goals
- Store a high-fidelity `.tex` or LaTeX-annotated Markdown version of each paper.
- Enable direct search for mathematical formulas (e.g. `\int_{-\infty}^\infty`, `\nabla \times B`, Green's functions, objective loss formulations).
- Provide clean mathematical context to the LLM instead of noisy PDF text extraction.

### 1.2 Ingestion Flowchart

```mermaid
flowchart TD
    A[New PDF Added] --> B{Has arXiv ID?}
    B -- Yes --> C[Download arXiv Source .tar.gz]
    C --> D[Extract .tex files]
    D --> E[Normalize & Concatenate TeX Source]
    E --> F[Save to ~/.mouse/cache/tex/{id}.tex]
    
    B -- No --> G{Mathpix Key Available?}
    G -- Yes --> H[Submit PDF to Mathpix OCR API]
    H --> F
    
    G -- No --> I[Page Render & Vision OCR via Gemini 2.0 Flash]
    I --> J[Multimodal Math Transcription Prompt]
    J --> F
```

### 1.3 Gemini Vision Math Decompilation Prompt Template
When processing non-arXiv PDFs without Mathpix:
```text
System: You are an expert scientific document transcriber and LaTeX specialist.
Task: Transcribe the scientific text and equations from the provided paper page images into clean, structured LaTeX/Markdown format.
Rules:
1. Preserve all mathematical notation accurately using standard LaTeX delimiters ($...$ for inline, $$...$$ for display equations).
2. Transcribe section headers with \section{}, \subsection{}.
3. Retain theorem, lemma, and definition environments.
4. Replace rasterized figures with a marker: [FIGURE: <caption text>].
```

---

## 2. Graph & Figure Decompilation Pipeline

### 2.1 Goals
- Scientific papers convey their most crucial empirical findings through plots, seismograms, heatmaps, and schematics.
- Decompiling graphs extracts the implicit data points, color mappings, and visual relationships into structured JSON.
- Allows semantic search queries such as:
  - *"Show me plots where synthetic vs observed traveltimes diverge at 3 seconds"*
  - *"Find heatmaps using inverted velocity models with depth down to 5 km"*

### 2.2 Extraction & Decompilation Flow

```mermaid
flowchart LR
    PDF[PDF Document] --> Extractor[Extract Images & Bounding Boxes]
    Extractor --> CroppedFigs[Cropped Figure Files]
    CroppedFigs --> GeminiVision[Gemini Multimodal Vision Model]
    GeminiVision --> StructuredJSON[Decompiled JSON Schema]
    StructuredJSON --> Store[Indexed into SQLite & Vector Store]
```

### 2.3 Decompiled Graph JSON Schema
```json
{
  "figure_id": "fig_3",
  "caption": "Comparison of true velocity model (a) and reconstructed model (b) with PML boundaries.",
  "plot_type": "2D Contour / Colormap",
  "axes": {
    "x_axis": { "label": "Offset (km)", "min": 0.0, "max": 12.5, "unit": "km" },
    "y_axis": { "label": "Depth (km)", "min": 0.0, "max": 4.0, "unit": "km", "inverted": true }
  },
  "colorbar": {
    "label": "P-wave velocity",
    "unit": "km/s",
    "range": [1.5, 4.5],
    "colormap_name": "Jet / Rainbow"
  },
  "key_findings": [
    "Salt dome boundary clearly resolved between x=4km and x=8km at depth 2.2km",
    "Sub-salt velocity inversion visible with low-velocity zone around 3.1 km/s"
  ]
}
```

---

## 3. Massive-Context Search & RAG Architecture

### 3.1 Exploiting Large Context Windows
Rather than naive small-chunk RAG (which cuts off equations from their definitions and splits proofs across chunk boundaries), Mouse employs a three-tier context strategy:

| Tier | Scope | Mechanism | Latency | Use Case |
| :--- | :--- | :--- | :--- | :--- |
| **Tier 1: Filter** | 1,400+ papers | BM25 + Metadata Filter (Authors, Year, Topics) | < 5 ms | Instant UI filtering and candidate retrieval |
| **Tier 2: Semantic Chunks** | Sections & Chapters | Vector Embeddings (Gemini `text-embedding-004`) | ~50 ms | Locating specific theorem derivations, experimental setups, or figure mentions |
| **Tier 3: Massive Context** | 10 to 50 Full Papers | Full Decompiled LaTeX / Markdown injected into Gemini Context (up to 1M+ tokens) | ~1.5 s | Cross-paper synthesis, state-of-the-art comparisons, deep literature review synthesis |

### 3.2 Massive Context Orchestration Pattern
When a user asks a high-level question across papers:
1. Mouse queries the Tier 1 & Tier 2 index to identify the top relevant paper IDs.
2. The orchestrator loads the full decompiled `.tex` documents from `~/.mouse/cache/tex/` for those papers.
3. The prompt is assembled:
   ```text
   System: You are Mouse, an expert research scholar with access to the Alexandria Mouseion.
   Context: The user has selected the following complete papers for analysis:
   --- PAPER 1: [Title] by [Authors] (Year) ---
   [Full Decompiled TeX/Markdown]
   --- PAPER 2: [Title] by [Authors] (Year) ---
   [Full Decompiled TeX/Markdown]
   ...
   Question: [User Search / Inquiry]
   Task: Provide an in-depth answer with exact mathematical citations, comparing methodologies and results directly.
   ```
4. Gemini's massive context processes all papers simultaneously with zero loss of cross-document relationships.
