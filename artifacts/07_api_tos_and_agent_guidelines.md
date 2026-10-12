# 07: API Terms of Service & Agent Crawling Guidelines

This document establishes mandatory guidelines for **Mouse** submodules and autonomous agents to ensure full compliance with third-party API Terms of Service (ToS), rate limits, and academic copyright etiquette.

---

## 1. arXiv API & Bulk Harvesting Rules

### Official Policy
arXiv is an open academic repository funded by Cornell University and partner institutions. It strictly enforces harvesting limits:
- **Rate Limit**: Automated scripts must **not make more than 1 request every 3 seconds** (`export.arxiv.org` and `arxiv.org/e-print/`).
- **User-Agent Requirement**: Every HTTP request must identify itself with a custom User-Agent containing contact info:
  ```http
  User-Agent: MouseAcademicClient/0.1 (https://github.com/user/mouse; mailto:your_email@domain.com)
  ```
- **Sequential Downloads**: Never download multiple arXiv source packages (`.tar.gz`) or PDFs in parallel. All arXiv requests must be queued through an asynchronous rate-limiter (e.g. `governor` or `tokio::time::sleep`).
- **Local Caching**: Once an arXiv source or metadata entry is retrieved, it must be cached in `~/.mouse/cache/arxiv_sources/` permanently to avoid redundant requests.

---

## 2. CrossRef REST API Etiquette

### Official Policy
CrossRef provides free metadata for millions of academic publications through its REST API:
- **Polite Pool**: CrossRef provides a dedicated, faster "Polite Pool" with high availability for clients that include a valid email in their headers:
  ```http
  User-Agent: Mouse/0.1 (mailto:researcher@domain.com)
  ```
- **Rate Limit**: Maximum 50 requests per second. Mouse defaults to max 5 concurrent requests with exponential backoff on HTTP 429.

---

## 3. Mathpix OCR API Guidelines

### Official Policy
- **Authentication**: Uses `app_key` header (verified active).
- **Concurrency**: Respect plan concurrency limits (default: 10 concurrent image requests).
- **Payload Bounds**: Scale page images appropriately (recommended: 200–300 DPI, JPEG format) to minimize bandwidth.
- **Cost Minimization**: Always check if an article is from arXiv first! If arXiv source is available, extract raw `.tex` for free rather than spending Mathpix credits.

---

## 4. Google Gemini & Claude API Guidelines

- **Rate Limits**:
  - Gemini Flash: 15 RPM / 1M TPM on free tier; higher on pay-as-you-go.
  - Gemini Pro: 2–5 RPM on free tier.
- **Massive Context Budgeting**:
  - Track token consumption before dispatching full-paper prompts.
  - Decompiled LaTeX (`.tex`) should strip boilerplate comments (`% ...`) and heavy binary inclusions to maximize token efficiency.
- **Data Privacy**:
  - Ensure sensitive personal notes or unpublished drafts are marked private if the user configures offline/local LLMs.

---

## 5. Copyright & Fair Use

- **Local Research Use Only**: Mouse is an indexing, research assistant, and annotation tool for personal academic research.
- **No Redistribution**: Decompiled sources and cached figures must remain on the user's local filesystem (`~/.mouse/`) and should never be publicly hosted or redistributed without permission from copyright holders.
