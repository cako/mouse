# Mouse: Citation & Reference Graph Engine

This document specifies the Reference Mapping, Citation Generation, and External Metadata Resolution engines for Mouse.

---

## 1. DOI and arXiv Resolution Flow

When an article has an identifier (detected from its filename or PDF header), Mouse automatically enhances it:

```mermaid
sequenceDiagram
    participant User/Scanner as Library Scanner
    participant Resolver as mouse-resolver
    participant CrossRef as CrossRef REST API
    participant ArXiv as arXiv Export API
    participant DB as SQLite Storage

    alt Identifier is DOI
        User/Scanner->>Resolver: resolve_doi("10.1190/geo2016-0123.1")
        Resolver->>CrossRef: GET https://api.crossref.org/works/{doi}
        CrossRef-->>Resolver: Structured JSON (Title, Authors, Journal, Year, Volume, BibTeX)
        Resolver->>DB: Upsert Article Metadata & BibTeX
    else Identifier is arXiv ID
        User/Scanner->>Resolver: resolve_arxiv("1706.03762")
        Resolver->>ArXiv: GET http://export.arxiv.org/api/query?id_list=1706.03762
        ArXiv-->>Resolver: Atom XML (Title, Authors, Summary, Published Year, DOI if linked)
        Resolver->>DB: Upsert Article Metadata & BibTeX
    end
```

### Free Keyless API Guarantees
- **CrossRef**: Rate limit is polite (50 req/sec with `User-Agent: Mouse/0.1 (mailto:...)`). No API key needed.
- **arXiv**: Public export endpoint requires no key; gentle rate limiting (1 req/3s for bulk batching).

---

## 2. Reference Mapping & Idea Graph

### 2.1 The Problem
In Mendeley, references are dead text at the end of a PDF. Researchers constantly have to search manually for papers cited in the bibliography.

### 2.2 The Mouse Solution
1. **Extraction**:
   - For arXiv papers: extracts `\cite{...}` and `\bibitem{...}` from decompiled TeX.
   - For general PDFs: extracts the bibliography section using OCR / LLM parser, parsing each reference string into `{authors, year, title, doi}`.
2. **Local Library Matching**:
   - Runs fuzzy matching across your 1,400+ articles in `~/Articles`.
   - If a cited paper exists locally in `~/Articles`, it creates a direct local edge: `[Paper A] --cites--> [Paper B (Local)]`.
   - If not in your library, it creates an unresolved remote edge: `[Paper A] --cites--> [Paper C (Remote)]`.
3. **Graph Operations**:
   - **Click-to-Traverse**: In the GUI, every reference is a clickable badge. Clicking a local reference immediately opens that paper's details. Clicking a remote reference presents a button to fetch its abstract/BibTeX from CrossRef/arXiv.
   - **Citation Breadcrumbs**: Track your research trail as you hop across citations.
   - **Bridge Discovery**: Identify "hub papers" that connect two disparate topics in your library.

```mermaid
graph LR
    subgraph LocalLibrary ["Your Library (~/Articles)"]
        Vaswani["Vaswani et al. (2017)<br/>Attention Is All You Need"]
        Bahdanau["Bahdanau et al. (2014)<br/>Neural Machine Translation"]
        Hochreiter["Hochreiter & Schmidhuber (1997)<br/>LSTM"]
    end

    subgraph External ["Remote Uncollected Papers"]
        Sutskever["Sutskever et al. (2014)<br/>Sequence to Sequence"]
    end

    Vaswani -->|cites| Bahdanau
    Vaswani -->|cites| Hochreiter
    Vaswani -.->|cites (uncollected)| Sutskever
    Bahdanau -.->|cites (uncollected)| Sutskever
```

---

## 3. BibTeX & Formatted Citation Engine

### 3.1 BibTeX Generation
Mouse standardizes BibTeX generation with deterministic keys:
```bibtex
@article{vaswani2017attention,
  title     = {Attention Is All You Need},
  author    = {Vaswani, Ashish and Shazeer, Noam and Parmar, Niki and Uszkoreit, Jakob and Jones, Llion and Gomez, Aidan N. and Kaiser, {\L}ukasz and Polosukhin, Illia},
  journal   = {Advances in Neural Information Processing Systems},
  volume    = {30},
  year      = {2017},
  doi       = {10.48550/arXiv.1706.03762},
  url       = {https://arxiv.org/abs/1706.03762}
}
```

### 3.2 Formatted Citation Clipboard Formats
Users can copy formatted citations in one click:
- **APA 7th**: Vaswani, A., et al. (2017). Attention is all you need. *Advances in Neural Information Processing Systems*, 30.
- **IEEE**: A. Vaswani et al., "Attention is all you need," *Adv. Neural Inf. Process. Syst.*, vol. 30, 2017.
- **Chicago**: Vaswani, Ashish, et al. "Attention is all you need." *Advances in Neural Information Processing Systems* 30 (2017).
- **BibTeX**: Raw `@article{...}` copied directly to clipboard with visual confirmation.
