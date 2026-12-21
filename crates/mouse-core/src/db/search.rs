use super::{Database, DbError};
use crate::embeddings::EMBEDDING_MODEL_ID;
use crate::model::{DocumentType, FulltextFormat};
use crate::vector_search::{
    cosine_similarity, decode_f32_le, encode_f32_le, ChunkEmbeddingRecord, ChunkSearchMatch,
    DocumentSearchMatch, DocumentSummary, LibraryStats, SearchFilter,
};
use rusqlite::{params, params_from_iter, types::Value as SqlValue, Connection};
use std::collections::{HashMap, HashSet};

/// Appends parameterized SQL filter clauses for `documents` aliased as `d` and optional `document_chunks` as `dc`.
fn append_document_filters(
    filter: &SearchFilter,
    conditions: &mut Vec<String>,
    bind_params: &mut Vec<SqlValue>,
    include_model_filter: bool,
) {
    if include_model_filter {
        let model = filter
            .model
            .as_deref()
            .filter(|s| !s.trim().is_empty())
            .unwrap_or(EMBEDDING_MODEL_ID);
        conditions.push("dc.model = ?".to_string());
        bind_params.push(SqlValue::Text(model.to_string()));
    }

    if let Some(y_min) = filter.year_min {
        conditions.push("d.year >= ?".to_string());
        bind_params.push(SqlValue::Integer(y_min as i64));
    }

    if let Some(y_max) = filter.year_max {
        conditions.push("d.year <= ?".to_string());
        bind_params.push(SqlValue::Integer(y_max as i64));
    }

    if let Some(ref venue) = filter.venue {
        let trimmed = venue.trim();
        if !trimmed.is_empty() {
            conditions.push(
                "(LOWER(COALESCE(d.venue_short, '')) LIKE ? OR LOWER(COALESCE(d.venue, '')) LIKE ? OR LOWER(COALESCE(d.journal, '')) LIKE ?)"
                    .to_string(),
            );
            let pat = format!("%{}%", trimmed.to_lowercase());
            bind_params.push(SqlValue::Text(pat.clone()));
            bind_params.push(SqlValue::Text(pat.clone()));
            bind_params.push(SqlValue::Text(pat));
        }
    }

    if let Some(ref tag) = filter.tag {
        let trimmed = tag.trim();
        if !trimmed.is_empty() {
            conditions.push("LOWER(COALESCE(d.tags, '')) LIKE ?".to_string());
            bind_params.push(SqlValue::Text(format!("%{}%", trimmed.to_lowercase())));
        }
    }

    if let Some(ref author) = filter.author {
        let trimmed = author.trim();
        if !trimmed.is_empty() {
            conditions.push(
                "EXISTS (SELECT 1 FROM document_authors da WHERE da.document_id = d.id AND LOWER(TRIM(da.first_name || ' ' || da.last_name)) LIKE ?)"
                    .to_string(),
            );
            bind_params.push(SqlValue::Text(format!("%{}%", trimmed.to_lowercase())));
        }
    }

    if let Some(ref after) = filter.added_after {
        let trimmed = after.trim();
        if !trimmed.is_empty() {
            conditions.push("d.created_at >= ?".to_string());
            bind_params.push(SqlValue::Text(trimmed.to_string()));
        }
    }

    if let Some(ref before) = filter.added_before {
        let trimmed = before.trim();
        if !trimmed.is_empty() {
            conditions.push("d.created_at <= ?".to_string());
            bind_params.push(SqlValue::Text(trimmed.to_string()));
        }
    }
}

/// Sanitizes an arbitrary search string (containing hyphens, colons, slashes, DOIs, or stray quotes)
/// into safe double-quoted FTS5 terms joined by spaces.
pub(crate) fn sanitize_fts5_query(raw: &str) -> String {
    let tokens: Vec<String> = raw
        .split_whitespace()
        .filter_map(|tok| {
            let cleaned = tok.replace('"', " ").trim().to_string();
            if cleaned.is_empty() {
                None
            } else {
                Some(format!("\"{cleaned}\""))
            }
        })
        .collect();
    tokens.join(" ")
}

fn truncate_snippet(s: &str, max_chars: usize) -> String {
    let mut count = 0usize;
    let mut byte_end = s.len();
    for (idx, _) in s.char_indices() {
        if count == max_chars {
            byte_end = idx;
            break;
        }
        count += 1;
    }
    if byte_end < s.len() {
        format!("{}…", s[..byte_end].trim_end())
    } else {
        s.to_string()
    }
}

fn format_display_authors(authors: &[crate::model::Author]) -> String {
    let valid: Vec<_> = authors
        .iter()
        .filter(|a| !a.last_name.trim().is_empty())
        .collect();
    match valid.len() {
        0 => "Unknown".to_string(),
        1 => valid[0].full_name(),
        2 => format!("{} & {}", valid[0].last_name, valid[1].last_name),
        _ => format!("{} et al.", valid[0].last_name),
    }
}

fn fetch_authors_display_map(
    conn: &Connection,
    doc_ids: &[&str],
) -> Result<HashMap<String, String>, DbError> {
    if doc_ids.is_empty() {
        return Ok(HashMap::new());
    }
    let mut result = HashMap::with_capacity(doc_ids.len());
    let mut stmt = conn.prepare(
        "SELECT first_name, last_name FROM document_authors WHERE document_id = ?1 ORDER BY position",
    )?;
    for &doc_id in doc_ids {
        let rows = stmt.query_map(params![doc_id], |row| {
            Ok(crate::model::Author {
                first_name: row.get(0)?,
                last_name: row.get(1)?,
            })
        })?;
        let mut authors = Vec::new();
        for r in rows {
            authors.push(r?);
        }
        result.insert(doc_id.to_string(), format_display_authors(&authors));
    }
    Ok(result)
}

impl Database {
    /// Atomically replaces all stored chunk embeddings for `doc_id` with `chunks` tagged by `model`.
    /// Chunks are stored individually and never averaged.
    pub fn save_document_chunks(
        &self,
        doc_id: &str,
        model: &str,
        chunks: &[(String, Vec<f32>)],
    ) -> Result<(), DbError> {
        let mut conn = self.conn.lock().unwrap();
        let tx = conn.transaction_with_behavior(rusqlite::TransactionBehavior::Immediate)?;
        tx.execute(
            "DELETE FROM document_chunks WHERE document_id = ?1",
            params![doc_id],
        )?;
        {
            let mut stmt = tx.prepare(
                "INSERT INTO document_chunks (document_id, chunk_idx, chunk_text, embedding, model, updated_at)
                 VALUES (?1, ?2, ?3, ?4, ?5, CURRENT_TIMESTAMP)",
            )?;
            for (idx, (chunk_text, vec)) in chunks.iter().enumerate() {
                let bytes = encode_f32_le(vec);
                stmt.execute(params![doc_id, idx as i64, chunk_text, bytes, model])?;
            }
        }
        tx.commit()?;
        Ok(())
    }

    /// Loads all stored chunk embeddings for `doc_id` ordered by `chunk_idx`.
    pub fn get_document_chunks(&self, doc_id: &str) -> Result<Vec<ChunkEmbeddingRecord>, DbError> {
        let conn = self.conn.lock().unwrap();
        let mut stmt = conn.prepare(
            "SELECT document_id, chunk_idx, chunk_text, embedding, model
             FROM document_chunks
             WHERE document_id = ?1
             ORDER BY chunk_idx",
        )?;
        let rows = stmt.query_map(params![doc_id], |row| {
            let blob: Vec<u8> = row.get(3)?;
            Ok(ChunkEmbeddingRecord {
                document_id: row.get(0)?,
                chunk_idx: row.get::<_, i64>(1)? as usize,
                chunk_text: row.get(2)?,
                embedding: decode_f32_le(&blob),
                model: row.get(4)?,
            })
        })?;
        let mut out = Vec::new();
        for r in rows {
            out.push(r?);
        }
        Ok(out)
    }

    /// Counts stored chunk rows, optionally filtered to a specific embedding model.
    pub fn count_document_chunks(&self, model: Option<&str>) -> Result<usize, DbError> {
        let conn = self.conn.lock().unwrap();
        let count: i64 = if let Some(m) = model {
            conn.query_row(
                "SELECT COUNT(*) FROM document_chunks WHERE model = ?1",
                params![m],
                |row| row.get(0),
            )?
        } else {
            conn.query_row("SELECT COUNT(*) FROM document_chunks", [], |row| row.get(0))?
        };
        Ok(count.max(0) as usize)
    }

    /// Returns the set of document IDs that have at least one chunk embedding for `model`.
    pub fn get_embedded_document_ids_for_model(
        &self,
        model: &str,
    ) -> Result<HashSet<String>, DbError> {
        let conn = self.conn.lock().unwrap();
        let mut stmt =
            conn.prepare("SELECT DISTINCT document_id FROM document_chunks WHERE model = ?1")?;
        let rows = stmt.query_map(params![model], |row| row.get::<_, String>(0))?;
        let mut ids = HashSet::new();
        for r in rows {
            ids.insert(r?);
        }
        Ok(ids)
    }

    /// Searches individual document chunks by cosine similarity against `query_vec` with optional SQL filters.
    pub fn search_chunks_by_vector(
        &self,
        query_vec: &[f32],
        limit: usize,
        filter: &SearchFilter,
    ) -> Result<Vec<ChunkSearchMatch>, DbError> {
        if query_vec.is_empty() || limit == 0 {
            return Ok(Vec::new());
        }

        let conn = self.conn.lock().unwrap();
        let mut conditions = Vec::new();
        let mut bind_params = Vec::new();
        append_document_filters(filter, &mut conditions, &mut bind_params, true);

        let where_sql = if conditions.is_empty() {
            String::new()
        } else {
            format!("WHERE {}", conditions.join(" AND "))
        };

        let sql = format!(
            "SELECT dc.document_id, dc.chunk_idx, dc.chunk_text, dc.embedding,
                    d.title, d.year, COALESCE(d.venue_short, d.venue), d.doi, d.arxiv_id
             FROM document_chunks dc
             JOIN documents d ON dc.document_id = d.id
             {where_sql}"
        );

        let mut stmt = conn.prepare(&sql)?;
        let rows = stmt.query_map(params_from_iter(bind_params.iter()), |row| {
            Ok((
                row.get::<_, String>(0)?,
                row.get::<_, i64>(1)? as usize,
                row.get::<_, String>(2)?,
                row.get::<_, Vec<u8>>(3)?,
                row.get::<_, String>(4)?,
                row.get::<_, Option<i32>>(5)?,
                row.get::<_, Option<String>>(6)?,
                row.get::<_, Option<String>>(7)?,
                row.get::<_, Option<String>>(8)?,
            ))
        })?;

        let mut scored = Vec::new();
        for r in rows {
            let (doc_id, chunk_idx, chunk_text, blob, title, year, venue, doi, arxiv_id) = r?;
            let vec = decode_f32_le(&blob);
            if vec.len() != query_vec.len() {
                continue;
            }
            let sim = cosine_similarity(query_vec, &vec);
            scored.push((
                sim, doc_id, chunk_idx, chunk_text, title, year, venue, doi, arxiv_id,
            ));
        }

        scored.sort_by(|a, b| b.0.partial_cmp(&a.0).unwrap_or(std::cmp::Ordering::Equal));
        scored.truncate(limit);

        let doc_id_refs: Vec<&str> = scored.iter().map(|s| s.1.as_str()).collect();
        let authors_map = fetch_authors_display_map(&conn, &doc_id_refs)?;

        let matches = scored
            .into_iter()
            .map(
                |(sim, doc_id, chunk_idx, chunk_text, title, year, venue, doi, arxiv_id)| {
                    let authors = authors_map
                        .get(&doc_id)
                        .cloned()
                        .unwrap_or_else(|| "Unknown".to_string());
                    ChunkSearchMatch {
                        document_id: doc_id,
                        chunk_idx,
                        chunk_text,
                        title,
                        authors,
                        year,
                        venue,
                        doi,
                        arxiv_id,
                        similarity: sim,
                        distance: 1.0 - sim,
                    }
                },
            )
            .collect();

        Ok(matches)
    }

    /// Searches documents by aggregating chunk similarity via MaxSim (highest-scoring chunk per paper).
    pub fn search_documents_by_vector(
        &self,
        query_vec: &[f32],
        limit: usize,
        filter: &SearchFilter,
    ) -> Result<Vec<DocumentSearchMatch>, DbError> {
        if query_vec.is_empty() || limit == 0 {
            return Ok(Vec::new());
        }

        let conn = self.conn.lock().unwrap();
        let mut conditions = Vec::new();
        let mut bind_params = Vec::new();
        append_document_filters(filter, &mut conditions, &mut bind_params, true);

        let where_sql = if conditions.is_empty() {
            String::new()
        } else {
            format!("WHERE {}", conditions.join(" AND "))
        };

        let sql = format!(
            "SELECT dc.document_id, dc.chunk_idx, dc.chunk_text, dc.embedding,
                    d.title, d.year, COALESCE(d.venue_short, d.venue), d.doi, d.arxiv_id
             FROM document_chunks dc
             JOIN documents d ON dc.document_id = d.id
             {where_sql}"
        );

        struct DocAcc {
            title: String,
            year: Option<i32>,
            venue: Option<String>,
            doi: Option<String>,
            arxiv_id: Option<String>,
            best_sim: f32,
            best_chunk_idx: usize,
            best_chunk_text: String,
            chunk_count: usize,
        }

        let mut stmt = conn.prepare(&sql)?;
        let rows = stmt.query_map(params_from_iter(bind_params.iter()), |row| {
            Ok((
                row.get::<_, String>(0)?,
                row.get::<_, i64>(1)? as usize,
                row.get::<_, String>(2)?,
                row.get::<_, Vec<u8>>(3)?,
                row.get::<_, String>(4)?,
                row.get::<_, Option<i32>>(5)?,
                row.get::<_, Option<String>>(6)?,
                row.get::<_, Option<String>>(7)?,
                row.get::<_, Option<String>>(8)?,
            ))
        })?;

        let mut by_doc: HashMap<String, DocAcc> = HashMap::new();
        for r in rows {
            let (doc_id, chunk_idx, chunk_text, blob, title, year, venue, doi, arxiv_id) = r?;
            let vec = decode_f32_le(&blob);
            if vec.len() != query_vec.len() {
                continue;
            }
            let sim = cosine_similarity(query_vec, &vec);
            match by_doc.get_mut(&doc_id) {
                Some(acc) => {
                    acc.chunk_count += 1;
                    if sim > acc.best_sim {
                        acc.best_sim = sim;
                        acc.best_chunk_idx = chunk_idx;
                        acc.best_chunk_text = chunk_text;
                    }
                }
                None => {
                    by_doc.insert(
                        doc_id,
                        DocAcc {
                            title,
                            year,
                            venue,
                            doi,
                            arxiv_id,
                            best_sim: sim,
                            best_chunk_idx: chunk_idx,
                            best_chunk_text: chunk_text,
                            chunk_count: 1,
                        },
                    );
                }
            }
        }

        let mut ranked: Vec<(String, DocAcc)> = by_doc.into_iter().collect();
        ranked.sort_by(|a, b| {
            b.1.best_sim
                .partial_cmp(&a.1.best_sim)
                .unwrap_or(std::cmp::Ordering::Equal)
        });
        ranked.truncate(limit);

        let doc_id_refs: Vec<&str> = ranked.iter().map(|(id, _)| id.as_str()).collect();
        let authors_map = fetch_authors_display_map(&conn, &doc_id_refs)?;

        let matches = ranked
            .into_iter()
            .map(|(doc_id, acc)| {
                let authors = authors_map
                    .get(&doc_id)
                    .cloned()
                    .unwrap_or_else(|| "Unknown".to_string());
                DocumentSearchMatch {
                    document_id: doc_id,
                    title: acc.title,
                    authors,
                    year: acc.year,
                    venue: acc.venue,
                    doi: acc.doi,
                    arxiv_id: acc.arxiv_id,
                    best_similarity: acc.best_sim,
                    best_distance: 1.0 - acc.best_sim,
                    best_chunk_idx: acc.best_chunk_idx,
                    best_chunk_text: acc.best_chunk_text,
                    matching_chunks_count: acc.chunk_count,
                }
            })
            .collect();

        Ok(matches)
    }

    /// Finds semantically similar documents to `doc_id` using MaxSim across stored chunk embeddings
    /// (offline, no embedding model load required, and never averages chunks).
    pub fn find_similar_documents(
        &self,
        doc_id: &str,
        limit: usize,
    ) -> Result<Vec<DocumentSearchMatch>, DbError> {
        if limit == 0 {
            return Ok(Vec::new());
        }

        let source_chunks = self.get_document_chunks(doc_id)?;
        let source_vecs: Vec<&[f32]> = source_chunks
            .iter()
            .filter(|c| !c.embedding.is_empty())
            .map(|c| c.embedding.as_slice())
            .collect();
        if source_vecs.is_empty() {
            return Ok(Vec::new());
        }
        let model = source_chunks[0].model.clone();
        let dim = source_vecs[0].len();

        let conn = self.conn.lock().unwrap();
        let mut stmt = conn.prepare(
            "SELECT dc.document_id, dc.chunk_idx, dc.chunk_text, dc.embedding,
                    d.title, d.year, COALESCE(d.venue_short, d.venue), d.doi, d.arxiv_id
             FROM document_chunks dc
             JOIN documents d ON dc.document_id = d.id
             WHERE dc.document_id != ?1 AND dc.model = ?2",
        )?;

        struct DocAcc {
            title: String,
            year: Option<i32>,
            venue: Option<String>,
            doi: Option<String>,
            arxiv_id: Option<String>,
            best_sim: f32,
            best_chunk_idx: usize,
            best_chunk_text: String,
            chunk_count: usize,
        }

        let rows = stmt.query_map(params![doc_id, model], |row| {
            Ok((
                row.get::<_, String>(0)?,
                row.get::<_, i64>(1)? as usize,
                row.get::<_, String>(2)?,
                row.get::<_, Vec<u8>>(3)?,
                row.get::<_, String>(4)?,
                row.get::<_, Option<i32>>(5)?,
                row.get::<_, Option<String>>(6)?,
                row.get::<_, Option<String>>(7)?,
                row.get::<_, Option<String>>(8)?,
            ))
        })?;

        let mut by_doc: HashMap<String, DocAcc> = HashMap::new();
        for r in rows {
            let (cand_id, chunk_idx, chunk_text, blob, title, year, venue, doi, arxiv_id) = r?;
            let cand_vec = decode_f32_le(&blob);
            if cand_vec.len() != dim {
                continue;
            }
            let mut max_sim = f32::NEG_INFINITY;
            for src in &source_vecs {
                let s = cosine_similarity(src, &cand_vec);
                if s > max_sim {
                    max_sim = s;
                }
            }
            if !max_sim.is_finite() {
                continue;
            }

            match by_doc.get_mut(&cand_id) {
                Some(acc) => {
                    acc.chunk_count += 1;
                    if max_sim > acc.best_sim {
                        acc.best_sim = max_sim;
                        acc.best_chunk_idx = chunk_idx;
                        acc.best_chunk_text = chunk_text;
                    }
                }
                None => {
                    by_doc.insert(
                        cand_id,
                        DocAcc {
                            title,
                            year,
                            venue,
                            doi,
                            arxiv_id,
                            best_sim: max_sim,
                            best_chunk_idx: chunk_idx,
                            best_chunk_text: chunk_text,
                            chunk_count: 1,
                        },
                    );
                }
            }
        }

        let mut ranked: Vec<(String, DocAcc)> = by_doc.into_iter().collect();
        ranked.sort_by(|a, b| {
            b.1.best_sim
                .partial_cmp(&a.1.best_sim)
                .unwrap_or(std::cmp::Ordering::Equal)
        });
        ranked.truncate(limit);

        let doc_id_refs: Vec<&str> = ranked.iter().map(|(id, _)| id.as_str()).collect();
        let authors_map = fetch_authors_display_map(&conn, &doc_id_refs)?;

        let matches = ranked
            .into_iter()
            .map(|(cand_id, acc)| {
                let authors = authors_map
                    .get(&cand_id)
                    .cloned()
                    .unwrap_or_else(|| "Unknown".to_string());
                DocumentSearchMatch {
                    document_id: cand_id,
                    title: acc.title,
                    authors,
                    year: acc.year,
                    venue: acc.venue,
                    doi: acc.doi,
                    arxiv_id: acc.arxiv_id,
                    best_similarity: acc.best_sim,
                    best_distance: 1.0 - acc.best_sim,
                    best_chunk_idx: acc.best_chunk_idx,
                    best_chunk_text: acc.best_chunk_text,
                    matching_chunks_count: acc.chunk_count,
                }
            })
            .collect();

        Ok(matches)
    }

    /// Searches or lists documents returning compact summaries without loading fulltext blobs.
    /// Automatically sanitizes raw FTS5 queries containing hyphens, colons, or DOIs if needed.
    pub fn search_documents_compact(
        &self,
        query: Option<&str>,
        filter: &SearchFilter,
        limit: usize,
    ) -> Result<Vec<DocumentSummary>, DbError> {
        self.search_documents_compact_sorted(query, filter, false, limit)
    }

    /// Searches or lists documents returning compact summaries, optionally sorted by most recently added.
    pub fn search_documents_compact_sorted(
        &self,
        query: Option<&str>,
        filter: &SearchFilter,
        sort_by_added: bool,
        limit: usize,
    ) -> Result<Vec<DocumentSummary>, DbError> {
        if limit == 0 {
            return Ok(Vec::new());
        }

        let trimmed_query = query.map(str::trim).filter(|s| !s.is_empty());
        let conn = self.conn.lock().unwrap();

        let run_query = |fts_expr: Option<&str>| -> Result<Vec<DocumentSummary>, DbError> {
            let mut conditions = Vec::new();
            let mut bind_params = Vec::new();

            let (from_clause, default_order) = if let Some(q) = fts_expr {
                conditions.push("documents_fts MATCH ?".to_string());
                bind_params.push(SqlValue::Text(q.to_string()));
                (
                    "FROM documents_fts fts JOIN documents d ON fts.id = d.id",
                    "ORDER BY bm25(documents_fts)",
                )
            } else {
                (
                    "FROM documents d",
                    "ORDER BY (d.year IS NULL) ASC, d.year DESC, d.title ASC",
                )
            };
            let order_clause = if sort_by_added {
                "ORDER BY (d.created_at IS NULL) ASC, d.created_at DESC, d.rowid DESC"
            } else {
                default_order
            };

            append_document_filters(filter, &mut conditions, &mut bind_params, false);
            bind_params.push(SqlValue::Integer(limit as i64));

            let where_sql = if conditions.is_empty() {
                String::new()
            } else {
                format!("WHERE {}", conditions.join(" AND "))
            };

            let sql = format!(
                "SELECT d.id, d.title, d.year, d.venue, d.venue_short, d.doi, d.arxiv_id, d.isbn,
                        d.document_type, d.tags, d.abstract_text, d.fulltext_format,
                        (COALESCE(d.tex_content, d.decompiled_content, d.pdftotext_content, d.fulltext_content) IS NOT NULL) AS has_ft,
                        (SELECT COUNT(*) FROM references_graph rg WHERE rg.source_document_id = d.id) AS ref_count,
                        d.created_at
                 {from_clause}
                 {where_sql}
                 {order_clause}
                 LIMIT ?"
            );

            let mut stmt = conn.prepare(&sql)?;
            let rows = stmt.query_map(params_from_iter(bind_params.iter()), |row| {
                let doc_type_str: Option<String> = row.get(8).ok();
                let tags_json: Option<String> = row.get(9)?;
                let abs_raw: Option<String> = row.get(10)?;
                let ft_fmt_str: String = row.get(11)?;
                let has_ft: bool = row.get::<_, i64>(12)? != 0;
                let ref_count: usize = row.get::<_, i64>(13)? as usize;

                let tags: Vec<String> = tags_json
                    .and_then(|s| serde_json::from_str(&s).ok())
                    .unwrap_or_default();
                let doc_type = doc_type_str
                    .as_deref()
                    .map(DocumentType::from)
                    .unwrap_or(DocumentType::Document);
                let fulltext_format = match ft_fmt_str.as_str() {
                    "Tex" => FulltextFormat::Tex,
                    "Decompiled" => FulltextFormat::Decompiled,
                    "Txt" => FulltextFormat::Txt,
                    _ => FulltextFormat::None,
                };
                let abstract_snippet = abs_raw
                    .map(|s| s.trim().to_string())
                    .filter(|s| !s.is_empty())
                    .map(|s| truncate_snippet(&s, 350));

                Ok(DocumentSummary {
                    id: row.get(0)?,
                    title: row.get(1)?,
                    authors: Vec::new(),
                    year: row.get(2)?,
                    venue: row.get(3)?,
                    venue_short: row.get(4)?,
                    doi: row.get(5)?,
                    arxiv_id: row.get(6)?,
                    isbn: row.get(7)?,
                    document_type: doc_type.as_str().to_string(),
                    tags,
                    abstract_snippet,
                    has_fulltext: has_ft,
                    fulltext_format: format!("{fulltext_format:?}"),
                    reference_count: ref_count,
                    added_at: row.get(14)?,
                })
            })?;

            let mut list = Vec::new();
            for r in rows {
                list.push(r?);
            }
            Ok(list)
        };

        let mut summaries = if let Some(raw_q) = trimmed_query {
            match run_query(Some(raw_q)) {
                Ok(res) => res,
                Err(DbError::Sqlite(_)) => {
                    let sanitized = sanitize_fts5_query(raw_q);
                    if sanitized.is_empty() {
                        Vec::new()
                    } else {
                        run_query(Some(&sanitized))?
                    }
                }
                Err(e) => return Err(e),
            }
        } else {
            run_query(None)?
        };

        for summary in &mut summaries {
            let authors = self.fetch_authors_for_doc(&conn, &summary.id)?;
            summary.authors = authors.into_iter().map(|a| a.full_name()).collect();
        }

        Ok(summaries)
    }

    /// Computes aggregate library statistics directly in SQL for fast status & MCP reporting.
    pub fn get_library_stats(&self) -> Result<LibraryStats, DbError> {
        let conn = self.conn.lock().unwrap();

        let total_documents: usize =
            conn.query_row("SELECT COUNT(*) FROM documents", [], |r| r.get::<_, i64>(0))? as usize;

        let enriched_documents: usize = conn.query_row(
            "SELECT COUNT(*) FROM documents
             WHERE doi IS NOT NULL OR arxiv_id IS NOT NULL
                OR tags LIKE '%enriched_by:%' OR tags LIKE '%stage2:%'
                OR processing_status IN ('Enriched', 'Complete')",
            [],
            |r| r.get::<_, i64>(0),
        )? as usize;

        let fulltext_documents: usize = conn.query_row(
            "SELECT COUNT(*) FROM documents
             WHERE tex_content IS NOT NULL OR decompiled_content IS NOT NULL
                OR pdftotext_content IS NOT NULL OR fulltext_content IS NOT NULL",
            [],
            |r| r.get::<_, i64>(0),
        )? as usize;

        let tex_documents: usize = conn.query_row(
            "SELECT COUNT(*) FROM documents
             WHERE tex_content IS NOT NULL OR fulltext_format = 'Tex'",
            [],
            |r| r.get::<_, i64>(0),
        )? as usize;

        let embedded_documents: usize = conn.query_row(
            "SELECT COUNT(DISTINCT document_id) FROM document_chunks WHERE model = ?1",
            params![EMBEDDING_MODEL_ID],
            |r| r.get::<_, i64>(0),
        )? as usize;

        let total_chunks: usize = conn.query_row(
            "SELECT COUNT(*) FROM document_chunks WHERE model = ?1",
            params![EMBEDDING_MODEL_ID],
            |r| r.get::<_, i64>(0),
        )? as usize;

        let total_references: usize =
            conn.query_row("SELECT COUNT(*) FROM references_graph", [], |r| {
                r.get::<_, i64>(0)
            })? as usize;

        let resolved_references: usize = conn.query_row(
            "SELECT COUNT(*) FROM references_graph WHERE resolved_document_id IS NOT NULL",
            [],
            |r| r.get::<_, i64>(0),
        )? as usize;

        let (min_year, max_year): (Option<i32>, Option<i32>) = conn.query_row(
            "SELECT MIN(year), MAX(year) FROM documents WHERE year IS NOT NULL AND year > 0",
            [],
            |r| Ok((r.get(0)?, r.get(1)?)),
        )?;

        let mut venue_stmt = conn.prepare(
            "SELECT COALESCE(venue_short, venue) AS v, COUNT(*) AS cnt
             FROM documents
             WHERE COALESCE(venue_short, venue) IS NOT NULL AND TRIM(COALESCE(venue_short, venue)) != ''
             GROUP BY v
             ORDER BY cnt DESC
             LIMIT 15",
        )?;
        let venue_rows = venue_stmt.query_map([], |r| {
            Ok((r.get::<_, String>(0)?, r.get::<_, i64>(1)? as usize))
        })?;
        let mut top_venues = Vec::new();
        for vr in venue_rows {
            top_venues.push(vr?);
        }

        Ok(LibraryStats {
            total_documents,
            enriched_documents,
            fulltext_documents,
            tex_documents,
            embedded_documents,
            total_chunks,
            embedding_model: EMBEDDING_MODEL_ID.to_string(),
            total_references,
            resolved_references,
            min_year,
            max_year,
            top_venues,
        })
    }
}
