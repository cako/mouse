# 05: Database & Vector Storage Architecture

This document evaluates database options for Mouse, specifically addressing embedded relational storage, vector extensions, and multimodal retrieval.

---

## 1. Does SQLite Have a Vector DB Extension?

**Yes! SQLite has two prominent vector extensions:**

### 1.1 `sqlite-vec` (Recommended for SQLite)
- **Author**: Alex Garcia (former author of `sqlite-vss`).
- **Design**: Written in pure C99 with **zero external dependencies** (unlike `sqlite-vss`, which required Faiss and C++ toolchains).
- **Performance**: High-speed SIMD vector distance calculations (AVX-512, AVX2, NEON) for Cosine, L2 (Euclidean), and Dot Product distances.
- **Rust Integration**: Direct official crate `sqlite-vec` loads seamlessly into `rusqlite` connections via `rusqlite::Connection::load_extension()`.
- **Query Syntax**:
  ```sql
  CREATE VIRTUAL TABLE vec_sections USING vec0(
      section_id TEXT PRIMARY KEY,
      embedding float[768] distance_metric=cosine
  );

  SELECT section_id, distance
  FROM vec_sections
  WHERE embedding MATCH ?
  ORDER BY distance
  LIMIT 10;
  ```

---

## 2. Comparing Database Candidates

| Dimension | **SQLite + `sqlite-vec`** | **LanceDB** | **Embedded Qdrant** | **DuckDB + `duckdb-vss`** |
| :--- | :--- | :--- | :--- | :--- |
| **Primary Strength** | Single unified `.db` file for both relational metadata and embeddings. Zero extra servers. | Fast columnar storage (Apache Arrow), zero-copy multi-modal embeddings, versioned datasets. | Dedicated vector search engine with rich payload filtering and HNSW indices. | Phenomenal analytical OLAP queries over large CSV/Parquet files. |
| **Rust Support** | Native `rusqlite` + `sqlite-vec` crate. | Official `lancedb` native Rust crate. | Native `qdrant-client` embedded in Rust. | Official `duckdb` crate. |
| **Disk Footprint** | Extremely compact single file (`~/.mouse/mouse.db`). | Directory with Lance dataset fragments (`~/.mouse/lancedb/`). | Embedded storage directory. | Single `.duckdb` file. |
| **Relational Queries** | Industry standard SQL (joins across articles, authors, references, collections). | Limited relational SQL (relies on Arrow record batches and DataFusion). | Non-relational (KV payload filtering only). | Full SQL, excellent vectorized execution. |
| **Vector Scale** | Best for up to ~1M vectors (sufficient for tens of thousands of paper sections). | Scales to tens of millions of vectors effortlessly with IVF-PQ indexing. | Scales to millions of vectors with HNSW. | Best for analytical scans, slower for point inserts. |

---

## 3. Recommended Hybrid Architecture

Mouse handles three distinct types of data:
1. **Relational Metadata & Reference Graph**: Articles, Authors, Citations, Tags, Collections.
2. **Dense Embeddings**: Chapter/section text embeddings (768-dim from Gemini `text-embedding-004`).
3. **Decompiled Multimodal Figures**: Extracted images, bounding boxes, JSON schema.

### Recommended Design: SQLite + `sqlite-vec` (with optional LanceDB bridge)
1. **Primary Store**: A single SQLite database at `~/.mouse/mouse.db`:
   - Tables: `articles`, `authors`, `article_authors`, `references` (graph edges), `decompiled_sources`.
   - Virtual Table: `vec_sections` using `sqlite-vec` for dense section-level retrieval.
   - Virtual Table: `fts_articles` using SQLite FTS5 for instant lexical BM25 full-text search.
2. **Advantages**:
   - Zero background daemons.
   - ACID transactions ensure that an article and its section embeddings are inserted or deleted atomically.
   - Hybrid search (BM25 lexical + `sqlite-vec` semantic) can be executed in a single SQLite query combining FTS5 and `vec0`.
   - If multimodal figure vector scaling demands it in Phase 4, LanceDB can be added in `crates/mouse-search` without disrupting the core relational engine.
