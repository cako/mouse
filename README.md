# 🐭 Mouse (Alexandria Mouseion)

**Mouse** is an AI-first research paper manager, exploration engine, and knowledge graph designed to supersede traditional tools like Mendeley.

---

## Key Features

- **Blazing Fast Scanning**: Crawls and indexes thousands of academic PDFs in ~100 ms.
- **Arbitrary PDF Ingestion**: Load entire library folders or import single arbitrary PDF files on the fly.
- **One-Click Citations**: Instant copying of standard BibTeX (`@article{...}`) and formatted APA citations to your clipboard.
- **Native System PDF Viewer**: Directly launches your favorite desktop reader (`xdg-open` / Evince / Zathura / Okular). No embedded PDF viewer bloat.
- **AI & Massive Context (In Progress)**: Orchestration engine for Gemini 2.0 / 1.5 to pack complete papers into 1M+ token context windows.
- **Math & Figure Decompilation (In Progress)**: LaTeX source extraction from arXiv plus multimodal math and graph decompilation (axes, colorbars, data trends) via Mathpix and Gemini Vision.
- **Knowledge Graph (In Progress)**: Interactive citation and idea network to traverse connections across papers.

---

## Architecture Specifications

Detailed technical specifications are registered under [`artifacts/`](./artifacts/):
- [`00_roadmap.md`](./artifacts/00_roadmap.md) — Phased development roadmap.
- [`01_system_architecture.md`](./artifacts/01_system_architecture.md) — System design & storage layout.
- [`02_components_mapping.md`](./artifacts/02_components_mapping.md) — Detailed crate & module responsibilities.
- [`03_ai_and_decompilation_pipeline.md`](./artifacts/03_ai_and_decompilation_pipeline.md) — Math & figure decompilation specs.
- [`04_citation_and_graph_engine.md`](./artifacts/04_citation_and_graph_engine.md) — Citation resolvers & reference graph.
- [`05_database_and_vector_storage.md`](./artifacts/05_database_and_vector_storage.md) — SQLite + `sqlite-vec` & LanceDB evaluation.
- [`06_gui_framework_evaluation.md`](./artifacts/06_gui_framework_evaluation.md) — GUI framework comparison.
- [`07_api_tos_and_agent_guidelines.md`](./artifacts/07_api_tos_and_agent_guidelines.md) — API ToS & crawler etiquette.
- [`08_langchain_langgraph_analysis.md`](./artifacts/08_langchain_langgraph_analysis.md) — Architectural analysis on agent graphs.

---

## Getting Started

### Prerequisites
- Rust 1.80+ (tested on Rust 1.96).

### Configuration
Copy the template and add your API keys:
```bash
cp .env.example .env
```
Supported keys:
- `GEMINI_API_KEY`: Google Gemini API key.
- `MATHPIX_API_KEY`: Mathpix OCR API key.

### Run the Desktop GUI
```bash
cargo run --bin mouse-gui
```

### Run Tests
```bash
cargo test --workspace
```

---

## License

[MIT License](./LICENSE)
