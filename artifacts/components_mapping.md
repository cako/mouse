# Mouse: Comprehensive Components & Submodules Mapping

This document provides the detailed specification and component map for the **Mouse** architecture, describing each submodule, its interfaces, configuration, and dependencies.

---

## 1. Module 1: `mouse-core` (Library Foundation & Storage)

### Responsibilities
- Recursive scanner for `~/Articles` capable of indexing 1,400+ PDFs in milliseconds.
- Robust filename and path parser handling common academic conventions:
  - `[Author] et al/ [Year] / [Author] et al. - [Year] - [Title].pdf`
  - `[Author]/ [Author] - [Year] - [Title].pdf`
  - Raw arXiv identifier filenames: `1805.02632.pdf`
- Core data models: `Article`, `Author`, `Citation`, `Collection`, `Tag`, `DecompiledSource`.
- BibTeX generation engine supporting standard entry types (`@article`, `@inproceedings`, `@book`, `@misc`) with customizable citation keys (e.g. `[author][year][title_first_word]`).
- Formatted citation generator (APA 7th, MLA 9th, Chicago, IEEE, Harvard).
- SQLite persistence schema for fast indexing, search filtering, and state persistence.

### Key Data Structures
```rust
pub struct Article {
    pub id: String,                 // UUID or hash
    pub file_path: PathBuf,          // Absolute path in ~/Articles
    pub title: String,
    pub authors: Vec<String>,
    pub year: Option<i32>,
    pub doi: Option<String>,
    pub arxiv_id: Option<String>,
    pub journal: Option<String>,
    pub volume: Option<String>,
    pub pages: Option<String>,
    pub abstract_text: Option<String>,
    pub bibtex: Option<String>,
    pub decompiled_path: Option<PathBuf>,
    pub created_at: i64,
    pub updated_at: i64,
}
```

---

## 2. Module 2: `mouse-resolver` (Metadata & Citation Resolution)

### Responsibilities
- Resolves full academic metadata from a DOI or arXiv ID.
- Seamlessly falls back through free, public, keyless APIs:
  1. **CrossRef REST API** (`https://api.crossref.org/works/{doi}`):
     - Yields official BibTeX directly via content negotiation (`Accept: application/x-bibtex`), or structured JSON.
  2. **arXiv Export API** (`http://export.arxiv.org/api/query?id_list={arxiv_id}`):
     - Yields official paper title, author list, submission date, abstract, categories, and DOI link (if published).
  3. **Semantic Scholar API / OpenAlex**:
     - Keyless endpoints for citation counts, incoming/outgoing reference lists, and paper topics.
  4. **Fallback AI Resolver**:
     - If no DOI or arXiv ID is present, extracts metadata using Gemini Vision directly from page 1 of the PDF.

---

## 3. Module 3: `mouse-ai` (Massive Context & LLM Orchestrator)

### Responsibilities
- Trait-based LLM provider abstraction allowing pluggable backends.
- Current active backend: **Google Gemini** (via `GEMINI_API_KEY` in `.env`).
- Massive-context pipeline:
  - Leverages 1M–2M token context windows of Gemini (e.g. `gemini-1.5-pro` / `gemini-2.0-flash`).
  - Capable of packing entire decompiled LaTeX papers or 50+ papers into a single reasoning context for cross-paper literature synthesis, contradiction identification, and thematic mapping.
- Streaming responses for interactive Q&A and thought connection.

### Provider Trait Design
```rust
#[async_trait]
pub trait LlmProvider: Send + Sync {
    async fn complete(&self, req: LlmRequest) -> Result<String, AiError>;
    async fn chat_stream(&self, req: LlmRequest) -> Result<Pin<Box<dyn Stream<Item = Result<String, AiError>> + Send>>, AiError>;
    async fn embed(&self, texts: &[String]) -> Result<Vec<Vec<f32>>, AiError>;
}
```

### Optional Submodule Providers
- `GeminiProvider`: Active by default via `GEMINI_API_KEY`.
- `ClaudeProvider`: Optional submodule via `ANTHROPIC_API_KEY`.
- `OllamaProvider`: Optional submodule for offline, local models.

---

## 4. Module 4: `mouse-decompiler` (Math & Figure Decompilation)

### Responsibilities
Transforms static PDFs into clean, searchable, editable semantic representations:

### 4.1 Math & Text Decompiler
1. **arXiv Source Retriever**:
   - If `arxiv_id` is present, queries `https://arxiv.org/e-print/{arxiv_id}` to retrieve the raw TeX bundle (`.tar.gz`).
   - Extracts and normalizes the `.tex` files into a single unified paper source saved to `~/.mouse/cache/tex/{id}.tex`.
2. **Vision / OCR Math Decompiler**:
   - For non-arXiv papers, converts PDF pages to high-resolution images.
   - Decompiles math into LaTeX syntax using:
     - **Gemini Vision**: High accuracy for equation blocks, theorems, and proofs.
     - **Mathpix OCR API**: Optional modular adapter when `MATHPIX_APP_ID` and `MATHPIX_APP_KEY` are provided.

### 4.2 Graph & Figure Decompiler
1. **Extraction**: Crops diagrams, figures, and plots from the PDF.
2. **Multimodal Analysis**: Sends figures to Gemini Vision with specialized prompts:
   - Identify chart type (scatter, contour, seismogram, bar, line, heat map).
   - Extract axes (x-variable, y-variable, ranges, units).
   - Detect colorbar (colormaps like Viridis, Jet, grayscale; numerical bounds).
   - Parse data points and key physical/mathematical trends.
3. **Structured Output**: Saves alongside figure images as JSON + markdown descriptions for indexing and search.

---

## 5. Module 5: `mouse-graph` (Citation Network & Reference Map)

### Responsibilities
- Extracts reference lists from papers (from decompiled TeX, PDF bibliography sections, or OpenAlex / Semantic Scholar).
- Maps references to existing articles already present in `~/Articles` (local matches) and external papers (uncollected references).
- Maintains a directed graph:
  - **Nodes**: Articles (local or remote), Authors, Topics/Concepts.
  - **Edges**: `Cites`, `Extends`, `Contradicts`, `AppliesMethodFrom`.
- Graph search and traversal algorithms:
  - One-click navigation: Clicking any reference in an article displays its metadata and immediate link to open the PDF if locally owned, or fetch it if not.
  - PageRank / Centrality analysis to identify foundational papers in your library.

---

## 6. Module 6: `mouse-search` (Hybrid & Massive Context Search)

### Responsibilities
- **Multi-granularity Indexing**:
  - Paper level (Title, Abstract, Key Takeaways).
  - Chapter / Section level (Methodology, Mathematical derivations, Experiments).
  - Figure / Table level (Decompiled descriptions and data trends).
- **Hybrid Search Engine**:
  - Lexical Search (BM25 for exact terms, formula symbols like `W(x, t)`, author names).
  - Semantic Search (Dense vector embeddings of chapters/sections).
  - Massive-Context Reranking: Dynamically selects top-k full papers and submits the complete full text to Gemini for comprehensive synthesis, question answering, or comparison tables.

---

## 7. Module 7: `mouse-gui` (User Interface)

### Responsibilities
- Fast, fluid desktop experience.
- Instant search filter over 1,400+ articles (< 5 ms latency).
- Article Inspector panel:
  - Title, Authors, Year, Journal, DOI, arXiv badge.
  - One-click **Copy BibTeX** button with clipboard feedback.
  - One-click **Copy Formatted Citation** (APA/MLA/Chicago/IEEE).
  - **Open PDF in System Viewer** (via `xdg-open` / default desktop handler; no embedded PDF viewer bloat).
- Phase 1: Pure native Rust GUI using `eframe` (egui) for rapid startup, zero webview dependencies, and smooth Wayland/X11 rendering.
- Phase 2: Web / TypeScript knowledge graph visualization integration (Cytoscape / D3 canvas embedded or bridged).
