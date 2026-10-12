# API Terms of Service & Crawling Guidelines for Mouse

Extracted from repo architecture specification `artifacts/07_api_tos_and_agent_guidelines.md`. All automated agents and engine modules must adhere to these policies.

---

## 1. arXiv API & Bulk Harvesting Rules

arXiv is an open academic repository with strictly enforced access policies:
- **Rate Limit**: Automated scripts must **not make more than 1 request every 3 seconds** (`export.arxiv.org` and `arxiv.org/e-print/`).
- **User-Agent Requirement**: Every HTTP request must identify itself with a custom User-Agent containing contact info:
  ```http
  User-Agent: MouseAcademicClient/0.1 (https://github.com/user/mouse; mailto:your_email@domain.com)
  ```
- **Sequential Downloads**: Never download multiple arXiv source packages (`.tar.gz`) or PDFs in parallel. All arXiv requests must be queued through an asynchronous rate-limiter or serial queue.
- **Local Caching**: Once an arXiv source or metadata entry is retrieved, it must be cached permanently in `~/.mouse/cache/arxiv_sources/` to avoid redundant requests.

---

## 2. CrossRef REST API Etiquette

- **Polite Pool**: CrossRef provides a dedicated "Polite Pool" with high availability for clients including an email in their headers:
  ```http
  User-Agent: Mouse/0.1 (mailto:researcher@domain.com)
  ```
- **Concurrency**: Default to maximum 5 concurrent requests with exponential backoff on HTTP 429.

---

## 3. Mathpix OCR API Guidelines

- **Cost Minimization**: Always check if an article is available on arXiv first. If arXiv LaTeX source is available, unpack the `.tex` files for free rather than consuming Mathpix OCR credits.
- **Payload Bounds**: Scale page images appropriately (200–300 DPI, JPEG) to minimize network bandwidth.
- **Concurrency**: Respect plan concurrency limits (default: 10 concurrent requests).

---

## 4. LLM API Guidelines (Google Gemini & Anthropic Claude)

- **Massive Context Budgeting**: Track token consumption before dispatching full-paper prompts.
- **TeX Cleansing**: Strip boilerplate comments (`% ...`) and heavy binary inclusions from decompiled LaTeX before sending to LLM context windows to maximize token efficiency.
- **Data Privacy**: Sensitive personal notes or unpublished drafts must remain private on the user's machine if the user configures offline/local LLMs.

---

## 5. Copyright & Fair Use

- **Local Research Use Only**: Mouse is an indexing, research assistant, and annotation tool for personal academic research.
- **No Redistribution**: Decompiled sources and cached figures must remain on the user's local filesystem (`~/.mouse/`) and should never be publicly hosted or redistributed without permission from copyright holders.
- **Never Modify Source PDFs**: Mouse treats the user's primary document repository (`~/Articles`) as read-only.
