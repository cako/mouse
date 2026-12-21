use mouse_core::{
    generate_bibtex, generate_formatted_citation, rrf_fuse, strip_tex_comments, CitationStyle,
    Database, Document, FulltextFormat, GeminiEmbeddingClient, SearchFilter,
};
use regex::RegexBuilder;
use rmcp::{
    handler::server::{router::tool::ToolRouter, wrapper::Parameters},
    model::{CallToolResult, ContentBlock, Implementation, ServerCapabilities, ServerConfig, Tool},
    schemars, tool, tool_handler, tool_router, ErrorData, ServerHandler,
};
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::collections::HashMap;

/// Input parameters for keyword/metadata paper search.
#[derive(Debug, Clone, Default, Deserialize, schemars::JsonSchema)]
pub struct SearchPapersParams {
    /// Full-text search query (title, authors, abstract, fulltext, tags). Omit to list recent papers matching filters.
    pub query: Option<String>,
    /// Case-insensitive substring filter on author name.
    pub author: Option<String>,
    /// Minimum publication year (inclusive).
    pub year_min: Option<i32>,
    /// Maximum publication year (inclusive).
    pub year_max: Option<i32>,
    /// Case-insensitive substring filter on venue, short venue, or journal.
    pub venue: Option<String>,
    /// Case-insensitive substring filter on document tags.
    pub tag: Option<String>,
    /// Minimum library addition timestamp (inclusive, ISO/SQLite format e.g. "2026-12-01" or "2026-12-01 00:00:00").
    pub added_after: Option<String>,
    /// Maximum library addition timestamp (inclusive, ISO/SQLite format e.g. "2026-12-31 23:59:59").
    pub added_before: Option<String>,
    /// Sort order: "default" (BM25 relevance or publication year desc) or "added" (most recently added to library first).
    pub sort: Option<String>,
    /// Maximum number of results (default 20, max 100).
    pub limit: Option<usize>,
}

/// Input parameters for semantic (and optional hybrid) vector search using Google `gemini-embedding-2`.
#[derive(Debug, Clone, Deserialize, schemars::JsonSchema)]
pub struct SemanticSearchParams {
    /// Natural-language search query or concept description.
    pub query: String,
    /// Search granularity: "documents" (MaxSim per paper, default) or "chunks" (individual passages).
    pub mode: Option<String>,
    /// If true, fuse semantic results with FTS5 lexical results via Reciprocal Rank Fusion (applies to "documents" mode).
    pub hybrid: Option<bool>,
    /// Optional author name substring filter.
    pub author: Option<String>,
    /// Minimum publication year (inclusive).
    pub year_min: Option<i32>,
    /// Maximum publication year (inclusive).
    pub year_max: Option<i32>,
    /// Optional venue/journal substring filter.
    pub venue: Option<String>,
    /// Optional tag substring filter.
    pub tag: Option<String>,
    /// Maximum number of results (default 10, max 50).
    pub limit: Option<usize>,
    /// Maximum characters per returned chunk excerpt (default 1200, max 6000).
    pub max_chunk_chars: Option<usize>,
}

/// Input parameters for finding papers semantically similar to an existing paper.
#[derive(Debug, Clone, Deserialize, schemars::JsonSchema)]
pub struct FindSimilarPapersParams {
    /// Document ID of the reference paper in the library.
    pub document_id: String,
    /// Maximum number of similar papers to return (default 10, max 50).
    pub limit: Option<usize>,
    /// Maximum characters per matched chunk excerpt (default 1200, max 6000).
    pub max_chunk_chars: Option<usize>,
}

/// Input parameters for inspecting a single paper's metadata without dumping raw fulltext.
#[derive(Debug, Clone, Default, Deserialize, schemars::JsonSchema)]
pub struct GetPaperParams {
    /// Document ID in Mouse SQLite database.
    pub id: Option<String>,
    /// DOI (used if `id` is omitted).
    pub doi: Option<String>,
    /// arXiv ID (used if `id` and `doi` are omitted).
    pub arxiv_id: Option<String>,
}

/// Input parameters for progressive fulltext reading or in-paper search.
#[derive(Debug, Clone, Deserialize, schemars::JsonSchema)]
pub struct ReadPaperTextParams {
    /// Document ID of the paper to read.
    pub document_id: String,
    /// Optional case-insensitive regex/substring query to search inside this paper and return matching snippets.
    pub query: Option<String>,
    /// Character offset when reading sequentially (default 0; ignored when `query` is set).
    pub offset: Option<usize>,
    /// Maximum characters to return (default 12000, max 50000).
    pub max_chars: Option<usize>,
    /// Text source preference: "auto" (tex > decompiled > pdftotext), "tex", "decompiled", or "pdftotext".
    pub format: Option<String>,
}

/// Input parameters for generating formatted citations.
#[derive(Debug, Clone, Deserialize, schemars::JsonSchema)]
pub struct GetCitationParams {
    /// Document ID of the paper to cite.
    pub document_id: String,
    /// Citation format: "bibtex" (default), "apa", "ieee", "chicago", or "mla".
    pub format: Option<String>,
}

/// Input parameters for inspecting citation graph edges for a paper.
#[derive(Debug, Clone, Deserialize, schemars::JsonSchema)]
pub struct GetCitationsParams {
    /// Document ID to inspect.
    pub document_id: String,
    /// Direction: "both" (default), "references" (outgoing), or "cited_by" (incoming library papers).
    pub direction: Option<String>,
    /// Maximum edges per direction (default 50, max 200).
    pub limit: Option<usize>,
}

/// Input parameters for querying frequently cited external landmark papers.
#[derive(Debug, Clone, Default, Deserialize, schemars::JsonSchema)]
pub struct GetLandmarkReferencesParams {
    /// Minimum number of library papers citing the external work (default 2).
    pub min_citations: Option<usize>,
    /// Maximum results to return (default 25, max 100).
    pub limit: Option<usize>,
}

/// Empty input struct for `library_stats`.
#[derive(Debug, Clone, Default, Deserialize, schemars::JsonSchema)]
pub struct LibraryStatsParams {}

#[derive(Debug, Clone, Serialize)]
struct TextSnippetMatch {
    char_offset: usize,
    snippet: String,
}

/// Read-only MCP server exposing Mouse's SQLite library, FTS5 index, Gemini chunk embeddings, and citation graph.
#[derive(Clone)]
pub struct MouseMcpServer {
    db: Database,
    tool_router: ToolRouter<Self>,
}

impl MouseMcpServer {
    /// Creates a new read-only MCP server wrapping an opened `Database`.
    pub fn new(db: Database) -> Self {
        Self {
            db,
            tool_router: Self::tool_router(),
        }
    }

    /// Returns the registered MCP tools (useful for inspection and testing).
    pub fn list_tools(&self) -> Vec<Tool> {
        self.tool_router.list_all()
    }

    async fn run_db<F, T>(&self, f: F) -> Result<T, ErrorData>
    where
        F: FnOnce(&Database) -> Result<T, mouse_core::db::DbError> + Send + 'static,
        T: Send + 'static,
    {
        let db = self.db.clone();
        tokio::task::spawn_blocking(move || f(&db))
            .await
            .map_err(|e| ErrorData::internal_error(format!("DB worker failed: {e}"), None))?
            .map_err(|e| ErrorData::internal_error(format!("Database error: {e}"), None))
    }

    pub async fn search_papers_impl(&self, params: SearchPapersParams) -> Result<Value, ErrorData> {
        let limit = params.limit.unwrap_or(20).clamp(1, 100);
        let sort_by_added = matches!(
            params
                .sort
                .as_deref()
                .map(str::trim)
                .map(str::to_ascii_lowercase)
                .as_deref(),
            Some("added" | "recent" | "added_at")
        );
        let filter = SearchFilter {
            author: params.author,
            year_min: params.year_min,
            year_max: params.year_max,
            venue: params.venue,
            tag: params.tag,
            model: None,
            added_after: params.added_after,
            added_before: params.added_before,
        };
        let query = params.query;
        let results = self
            .run_db(move |db| {
                db.search_documents_compact_sorted(query.as_deref(), &filter, sort_by_added, limit)
            })
            .await?;

        Ok(json!({
            "total": results.len(),
            "results": results,
        }))
    }

    pub async fn semantic_search_impl(
        &self,
        params: SemanticSearchParams,
    ) -> Result<Value, ErrorData> {
        let query_trimmed = params.query.trim().to_string();
        if query_trimmed.is_empty() {
            return Err(ErrorData::invalid_params("`query` must not be empty", None));
        }
        let mode = params
            .mode
            .as_deref()
            .unwrap_or("documents")
            .trim()
            .to_ascii_lowercase();
        if mode != "documents" && mode != "chunks" {
            return Err(ErrorData::invalid_params(
                "`mode` must be \"documents\" or \"chunks\"",
                None,
            ));
        }
        let limit = params.limit.unwrap_or(10).clamp(1, 50);
        let max_chunk_chars = params.max_chunk_chars.unwrap_or(1200).clamp(100, 6000);
        let hybrid = params.hybrid.unwrap_or(false);

        let q_for_embed = query_trimmed.clone();
        let query_vec = tokio::task::spawn_blocking(move || {
            let client = GeminiEmbeddingClient::new()?;
            client.embed_query(&q_for_embed)
        })
        .await
        .map_err(|e| ErrorData::internal_error(format!("Embedder join failed: {e}"), None))?
        .map_err(|e| ErrorData::internal_error(format!("Query embedding failed: {e}"), None))?;

        let filter = SearchFilter {
            author: params.author,
            year_min: params.year_min,
            year_max: params.year_max,
            venue: params.venue,
            tag: params.tag,
            model: None,
            ..Default::default()
        };

        if mode == "chunks" {
            let mut matches = self
                .run_db(move |db| db.search_chunks_by_vector(&query_vec, limit, &filter))
                .await?;
            for m in &mut matches {
                m.chunk_text = truncate_chars(&m.chunk_text, max_chunk_chars);
            }
            return Ok(json!({
                "mode": "chunks",
                "total": matches.len(),
                "results": matches,
            }));
        }

        let fetch_limit = if hybrid { (limit * 3).min(150) } else { limit };
        let filter_for_lex = filter.clone();
        let query_for_lex = query_trimmed.clone();

        let mut sem_matches = self
            .run_db(move |db| db.search_documents_by_vector(&query_vec, fetch_limit, &filter))
            .await?;

        if !hybrid {
            for m in &mut sem_matches {
                m.best_chunk_text = truncate_chars(&m.best_chunk_text, max_chunk_chars);
            }
            return Ok(json!({
                "mode": "documents",
                "hybrid": false,
                "total": sem_matches.len(),
                "results": sem_matches,
            }));
        }

        let lex_matches = self
            .run_db(move |db| {
                db.search_documents_compact(Some(&query_for_lex), &filter_for_lex, fetch_limit)
            })
            .await?;

        let lex_ids: Vec<String> = lex_matches.iter().map(|d| d.id.clone()).collect();
        let sem_ids: Vec<String> = sem_matches.iter().map(|d| d.document_id.clone()).collect();
        let fused = rrf_fuse(&lex_ids, &sem_ids, 60.0);

        let mut lex_map: HashMap<String, _> =
            lex_matches.into_iter().map(|d| (d.id.clone(), d)).collect();
        let mut sem_map: HashMap<String, _> = sem_matches
            .into_iter()
            .map(|m| (m.document_id.clone(), m))
            .collect();

        let mut results = Vec::with_capacity(limit);
        for (doc_id, rrf_score) in fused.into_iter().take(limit) {
            let sem_opt = sem_map.remove(&doc_id);
            let lex_opt = lex_map.remove(&doc_id);
            if let Some(mut sem) = sem_opt {
                sem.best_chunk_text = truncate_chars(&sem.best_chunk_text, max_chunk_chars);
                results.push(json!({
                    "document_id": sem.document_id,
                    "rrf_score": rrf_score,
                    "title": sem.title,
                    "authors": sem.authors,
                    "year": sem.year,
                    "venue": sem.venue,
                    "doi": sem.doi,
                    "arxiv_id": sem.arxiv_id,
                    "best_similarity": sem.best_similarity,
                    "best_chunk_idx": sem.best_chunk_idx,
                    "best_chunk_text": sem.best_chunk_text,
                }));
            } else if let Some(lex) = lex_opt {
                results.push(json!({
                    "document_id": lex.id,
                    "rrf_score": rrf_score,
                    "title": lex.title,
                    "authors": lex.authors.join(", "),
                    "year": lex.year,
                    "venue": lex.venue_short.or(lex.venue),
                    "doi": lex.doi,
                    "arxiv_id": lex.arxiv_id,
                    "added_at": lex.added_at,
                    "abstract_snippet": lex.abstract_snippet,
                }));
            }
        }

        Ok(json!({
            "mode": "documents",
            "hybrid": true,
            "total": results.len(),
            "results": results,
        }))
    }

    pub async fn find_similar_papers_impl(
        &self,
        params: FindSimilarPapersParams,
    ) -> Result<Value, ErrorData> {
        let doc_id = params.document_id.trim().to_string();
        if doc_id.is_empty() {
            return Err(ErrorData::invalid_params(
                "`document_id` must not be empty",
                None,
            ));
        }
        let limit = params.limit.unwrap_or(10).clamp(1, 50);
        let max_chunk_chars = params.max_chunk_chars.unwrap_or(1200).clamp(100, 6000);

        let (exists, mut matches) = self
            .run_db(move |db| {
                let exists = db.get_document(&doc_id)?.is_some();
                if !exists {
                    return Ok((false, Vec::new()));
                }
                let m = db.find_similar_documents(&doc_id, limit)?;
                Ok((true, m))
            })
            .await?;

        if !exists {
            return Err(ErrorData::invalid_params(
                format!("Document not found: {}", params.document_id),
                None,
            ));
        }

        for m in &mut matches {
            m.best_chunk_text = truncate_chars(&m.best_chunk_text, max_chunk_chars);
        }

        Ok(json!({
            "source_document_id": params.document_id,
            "total": matches.len(),
            "results": matches,
        }))
    }

    pub async fn get_paper_impl(&self, params: GetPaperParams) -> Result<Value, ErrorData> {
        if params.id.as_deref().unwrap_or("").trim().is_empty()
            && params.doi.as_deref().unwrap_or("").trim().is_empty()
            && params.arxiv_id.as_deref().unwrap_or("").trim().is_empty()
        {
            return Err(ErrorData::invalid_params(
                "Provide at least one of `id`, `doi`, or `arxiv_id`",
                None,
            ));
        }

        let (doc_opt, chunk_count) = self
            .run_db(move |db| {
                let doc = resolve_document(
                    db,
                    params.id.as_deref(),
                    params.doi.as_deref(),
                    params.arxiv_id.as_deref(),
                )?;
                let chunks = if let Some(ref d) = doc {
                    db.get_document_chunks(&d.id)?.len()
                } else {
                    0
                };
                Ok((doc, chunks))
            })
            .await?;

        let doc =
            doc_opt.ok_or_else(|| ErrorData::invalid_params("No matching document found", None))?;

        Ok(json!({
            "id": doc.id,
            "title": doc.title,
            "authors": doc.authors.iter().map(|a| a.full_name()).collect::<Vec<_>>(),
            "display_authors": doc.display_authors(),
            "year": doc.year,
            "publication_date": doc.publication_date,
            "venue": doc.venue,
            "venue_short": doc.venue_short,
            "journal": doc.journal,
            "publisher": doc.publisher,
            "volume": doc.volume,
            "pages": doc.pages,
            "doi": doc.doi,
            "arxiv_id": doc.arxiv_id,
            "isbn": doc.isbn,
            "document_type": doc.doc_type().as_str(),
            "abstract_text": doc.abstract_text,
            "author_keywords": doc.author_keywords,
            "tags": doc.tags,
            "file_path": doc.file_path,
            "file_name": doc.file_name,
            "file_size_bytes": doc.file_size_bytes,
            "duplicate_paths": doc.duplicate_paths,
            "reference_count": doc.references.len(),
            "embedded_chunk_count": chunk_count,
            "added_at": doc.created_at,
            "fulltext": {
                "active_format": format!("{:?}", doc.fulltext_format),
                "has_tex": doc.tex_content.is_some(),
                "tex_chars": doc.tex_content.as_ref().map(|s| s.chars().count()).unwrap_or(0),
                "has_decompiled": doc.decompiled_content.is_some(),
                "decompiled_chars": doc.decompiled_content.as_ref().map(|s| s.chars().count()).unwrap_or(0),
                "has_pdftotext": doc.pdftotext_content.is_some(),
                "pdftotext_chars": doc.pdftotext_content.as_ref().map(|s| s.chars().count()).unwrap_or(0),
                "has_fulltext_content": doc.fulltext_content.is_some(),
                "fulltext_content_chars": doc.fulltext_content.as_ref().map(|s| s.chars().count()).unwrap_or(0),
            }
        }))
    }

    pub async fn read_paper_text_impl(
        &self,
        params: ReadPaperTextParams,
    ) -> Result<Value, ErrorData> {
        let doc_id = params.document_id.trim().to_string();
        if doc_id.is_empty() {
            return Err(ErrorData::invalid_params(
                "`document_id` must not be empty",
                None,
            ));
        }
        let format_pref = params
            .format
            .as_deref()
            .unwrap_or("auto")
            .trim()
            .to_ascii_lowercase();
        let offset = params.offset.unwrap_or(0);
        let max_chars = params.max_chars.unwrap_or(12_000).clamp(100, 50_000);
        let search_query = params
            .query
            .map(|q| q.trim().to_string())
            .filter(|q| !q.is_empty());

        let doc = self
            .run_db(move |db| db.get_document(&doc_id))
            .await?
            .ok_or_else(|| {
                ErrorData::invalid_params(
                    format!("Document not found: {}", params.document_id),
                    None,
                )
            })?;

        let (chosen_format, text) = select_paper_text(&doc, &format_pref)?;
        let total_chars = text.chars().count();

        if let Some(q) = search_query {
            let matches = find_text_snippets(&text, &q, 10, 400)?;
            return Ok(json!({
                "document_id": doc.id,
                "title": doc.title,
                "format": chosen_format,
                "total_chars": total_chars,
                "query": q,
                "match_count": matches.len(),
                "matches": matches,
            }));
        }

        let slice = slice_chars(&text, offset, max_chars);
        let returned_chars = slice.chars().count();
        let next_offset = offset + returned_chars;
        let has_more = next_offset < total_chars;

        Ok(json!({
            "document_id": doc.id,
            "title": doc.title,
            "format": chosen_format,
            "total_chars": total_chars,
            "offset": offset,
            "returned_chars": returned_chars,
            "next_offset": if has_more { Some(next_offset) } else { None },
            "has_more": has_more,
            "content": slice,
        }))
    }

    pub async fn get_citation_impl(&self, params: GetCitationParams) -> Result<Value, ErrorData> {
        let doc_id = params.document_id.trim().to_string();
        if doc_id.is_empty() {
            return Err(ErrorData::invalid_params(
                "`document_id` must not be empty",
                None,
            ));
        }
        let format_str = params
            .format
            .as_deref()
            .unwrap_or("bibtex")
            .trim()
            .to_ascii_lowercase();

        let doc = self
            .run_db(move |db| db.get_document(&doc_id))
            .await?
            .ok_or_else(|| {
                ErrorData::invalid_params(
                    format!("Document not found: {}", params.document_id),
                    None,
                )
            })?;

        let citation = match format_str.as_str() {
            "bibtex" => generate_bibtex(&doc),
            "apa" => generate_formatted_citation(&doc, CitationStyle::Apa),
            "ieee" => generate_formatted_citation(&doc, CitationStyle::Ieee),
            "chicago" => generate_formatted_citation(&doc, CitationStyle::Chicago),
            "mla" => generate_formatted_citation(&doc, CitationStyle::Mla),
            other => {
                return Err(ErrorData::invalid_params(
                    format!("Unsupported citation format: {other}. Expected bibtex, apa, ieee, chicago, or mla."),
                    None,
                ));
            }
        };

        Ok(json!({
            "document_id": doc.id,
            "title": doc.title,
            "format": format_str,
            "citation": citation,
        }))
    }

    pub async fn get_citations_impl(&self, params: GetCitationsParams) -> Result<Value, ErrorData> {
        let doc_id = params.document_id.trim().to_string();
        if doc_id.is_empty() {
            return Err(ErrorData::invalid_params(
                "`document_id` must not be empty",
                None,
            ));
        }
        let direction = params
            .direction
            .as_deref()
            .unwrap_or("both")
            .trim()
            .to_ascii_lowercase();
        if direction != "both" && direction != "references" && direction != "cited_by" {
            return Err(ErrorData::invalid_params(
                "`direction` must be \"both\", \"references\", or \"cited_by\"",
                None,
            ));
        }
        let limit = params.limit.unwrap_or(50).clamp(1, 200);

        let include_refs = direction == "both" || direction == "references";
        let include_cited_by = direction == "both" || direction == "cited_by";

        let (doc_opt, citing_docs) = self
            .run_db(move |db| {
                let doc = db.get_document(&doc_id)?;
                let citing = if doc.is_some() && include_cited_by {
                    db.get_citing_documents_for_doc(&doc_id)?
                } else {
                    Vec::new()
                };
                Ok((doc, citing))
            })
            .await?;

        let doc = doc_opt.ok_or_else(|| {
            ErrorData::invalid_params(format!("Document not found: {}", params.document_id), None)
        })?;

        let outgoing: Vec<Value> = if include_refs {
            doc.references
                .iter()
                .take(limit)
                .map(|r| {
                    json!({
                        "id": r.id,
                        "title": r.title,
                        "authors": r.authors.iter().map(|a| a.full_name()).collect::<Vec<_>>(),
                        "year": r.year,
                        "venue": r.venue_short.as_ref().or(r.venue.as_ref()),
                        "doi": r.doi,
                        "arxiv_id": r.arxiv_id,
                        "resolved_document_id": r.resolved_document_id,
                        "raw_citation": r.raw_citation,
                    })
                })
                .collect()
        } else {
            Vec::new()
        };

        let incoming: Vec<Value> = if include_cited_by {
            citing_docs
                .iter()
                .take(limit)
                .map(|d| {
                    json!({
                        "id": d.id,
                        "title": d.title,
                        "authors": d.display_authors(),
                        "year": d.year,
                        "venue": d.venue_short.as_ref().or(d.venue.as_ref()),
                        "doi": d.doi,
                        "arxiv_id": d.arxiv_id,
                    })
                })
                .collect()
        } else {
            Vec::new()
        };

        Ok(json!({
            "document_id": doc.id,
            "title": doc.title,
            "direction": direction,
            "total_references": doc.references.len(),
            "references": outgoing,
            "total_cited_by": citing_docs.len(),
            "cited_by": incoming,
        }))
    }

    pub async fn get_landmark_references_impl(
        &self,
        params: GetLandmarkReferencesParams,
    ) -> Result<Value, ErrorData> {
        let min_citations = params.min_citations.unwrap_or(2).max(1);
        let limit = params.limit.unwrap_or(25).clamp(1, 100);

        let mut landmarks = self
            .run_db(move |db| db.get_external_landmark_references(min_citations))
            .await?;
        let total_matching = landmarks.len();
        landmarks.truncate(limit);

        Ok(json!({
            "min_citations": min_citations,
            "total_matching": total_matching,
            "returned": landmarks.len(),
            "results": landmarks,
        }))
    }

    pub async fn library_stats_impl(&self) -> Result<Value, ErrorData> {
        let stats = self.run_db(|db| db.get_library_stats()).await?;
        serde_json::to_value(stats)
            .map_err(|e| ErrorData::internal_error(format!("Serialization error: {e}"), None))
    }
}

fn json_tool_result(value: Value) -> Result<CallToolResult, ErrorData> {
    let text = serde_json::to_string_pretty(&value)
        .map_err(|e| ErrorData::internal_error(format!("JSON serialization failed: {e}"), None))?;
    Ok(CallToolResult::success(vec![ContentBlock::text(text)]))
}

fn resolve_document(
    db: &Database,
    id: Option<&str>,
    doi: Option<&str>,
    arxiv_id: Option<&str>,
) -> Result<Option<Document>, mouse_core::db::DbError> {
    if let Some(id_val) = id.map(str::trim).filter(|s| !s.is_empty()) {
        if let Some(doc) = db.get_document(id_val)? {
            return Ok(Some(doc));
        }
    }
    if let Some(doi_val) = doi.map(str::trim).filter(|s| !s.is_empty()) {
        let mut matches = db.get_documents_by_doi(doi_val)?;
        if !matches.is_empty() {
            return Ok(Some(matches.remove(0)));
        }
    }
    if let Some(arxiv_val) = arxiv_id.map(str::trim).filter(|s| !s.is_empty()) {
        let mut matches = db.get_documents_by_arxiv(arxiv_val)?;
        if !matches.is_empty() {
            return Ok(Some(matches.remove(0)));
        }
    }
    Ok(None)
}

fn select_paper_text(
    doc: &Document,
    format_pref: &str,
) -> Result<(&'static str, String), ErrorData> {
    match format_pref {
        "auto" => {
            if let Some(ref tex) = doc.tex_content {
                Ok(("tex", strip_tex_comments(tex)))
            } else if let Some(ref dec) = doc.decompiled_content {
                Ok(("decompiled", strip_tex_comments(dec)))
            } else if let Some(ref pdf) = doc.pdftotext_content {
                Ok(("pdftotext", pdf.clone()))
            } else if let Some(ref ft) = doc.fulltext_content {
                if doc.fulltext_format == FulltextFormat::Tex {
                    Ok(("tex", strip_tex_comments(ft)))
                } else if doc.fulltext_format == FulltextFormat::Decompiled {
                    Ok(("decompiled", strip_tex_comments(ft)))
                } else {
                    Ok(("fulltext", ft.clone()))
                }
            } else {
                Err(ErrorData::invalid_params(
                    format!("No extracted fulltext available for document {}", doc.id),
                    None,
                ))
            }
        }
        "tex" => doc
            .tex_content
            .as_deref()
            .or_else(|| {
                (doc.fulltext_format == FulltextFormat::Tex)
                    .then_some(doc.fulltext_content.as_deref())
                    .flatten()
            })
            .map(|t| ("tex", strip_tex_comments(t)))
            .ok_or_else(|| {
                ErrorData::invalid_params(
                    format!("No LaTeX .tex fulltext available for document {}", doc.id),
                    None,
                )
            }),
        "decompiled" => doc
            .decompiled_content
            .as_deref()
            .or_else(|| {
                (doc.fulltext_format == FulltextFormat::Decompiled)
                    .then_some(doc.fulltext_content.as_deref())
                    .flatten()
            })
            .map(|t| ("decompiled", strip_tex_comments(t)))
            .ok_or_else(|| {
                ErrorData::invalid_params(
                    format!("No decompiled fulltext available for document {}", doc.id),
                    None,
                )
            }),
        "pdftotext" => doc
            .pdftotext_content
            .as_deref()
            .or_else(|| {
                (doc.fulltext_format == FulltextFormat::Txt)
                    .then_some(doc.fulltext_content.as_deref())
                    .flatten()
            })
            .map(|t| ("pdftotext", t.to_string()))
            .ok_or_else(|| {
                ErrorData::invalid_params(
                    format!("No pdftotext fulltext available for document {}", doc.id),
                    None,
                )
            }),
        other => Err(ErrorData::invalid_params(
            format!("Invalid `format`: {other}. Expected auto, tex, decompiled, or pdftotext."),
            None,
        )),
    }
}

fn slice_chars(s: &str, offset: usize, max_chars: usize) -> String {
    s.chars().skip(offset).take(max_chars).collect()
}

fn truncate_chars(s: &str, max_chars: usize) -> String {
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

fn find_text_snippets(
    text: &str,
    pattern: &str,
    max_matches: usize,
    context_chars: usize,
) -> Result<Vec<TextSnippetMatch>, ErrorData> {
    let regex = match RegexBuilder::new(pattern).case_insensitive(true).build() {
        Ok(re) => re,
        Err(_) => RegexBuilder::new(&regex::escape(pattern))
            .case_insensitive(true)
            .build()
            .map_err(|e| ErrorData::invalid_params(format!("Invalid search query: {e}"), None))?,
    };

    let mut results = Vec::new();
    let half = context_chars / 2;
    let mut last_end = 0usize;

    for m in regex.find_iter(text) {
        if m.start() < last_end {
            continue;
        }
        let start_byte = floor_char_boundary_back(text, m.start(), half);
        let end_byte = ceil_char_boundary_fwd(text, m.end(), half);
        let char_offset = text[..m.start()].chars().count();
        results.push(TextSnippetMatch {
            char_offset,
            snippet: text[start_byte..end_byte].trim().to_string(),
        });
        last_end = end_byte;
        if results.len() >= max_matches {
            break;
        }
    }
    Ok(results)
}

fn floor_char_boundary_back(s: &str, byte_idx: usize, chars_back: usize) -> usize {
    s[..byte_idx]
        .char_indices()
        .rev()
        .nth(chars_back)
        .map(|(idx, _)| idx)
        .unwrap_or(0)
}

fn ceil_char_boundary_fwd(s: &str, byte_idx: usize, chars_fwd: usize) -> usize {
    s[byte_idx..]
        .char_indices()
        .nth(chars_fwd)
        .map(|(rel, _)| byte_idx + rel)
        .unwrap_or(s.len())
}

#[tool_router]
impl MouseMcpServer {
    #[tool(
        name = "search_papers",
        description = "Search or list research papers in the Mouse library using SQLite FTS5 BM25 keyword search and optional metadata filters (author, year range, venue, tag). Returns compact summaries without fulltext dumps.",
        annotations(
            read_only_hint = true,
            destructive_hint = false,
            idempotent_hint = true,
            open_world_hint = false
        )
    )]
    async fn search_papers(
        &self,
        Parameters(params): Parameters<SearchPapersParams>,
    ) -> Result<CallToolResult, ErrorData> {
        json_tool_result(self.search_papers_impl(params).await?)
    }

    #[tool(
        name = "semantic_search",
        description = "Semantic vector search over Mouse's Gemini (gemini-embedding-2, 768-d) chunk embeddings in SQLite. Supports paper-level MaxSim ('documents' mode) or passage-level ('chunks' mode), plus optional hybrid RRF fusion with FTS5 keyword search.",
        annotations(
            read_only_hint = true,
            destructive_hint = false,
            idempotent_hint = true,
            open_world_hint = false
        )
    )]
    async fn semantic_search(
        &self,
        Parameters(params): Parameters<SemanticSearchParams>,
    ) -> Result<CallToolResult, ErrorData> {
        json_tool_result(self.semantic_search_impl(params).await?)
    }

    #[tool(
        name = "find_similar_papers",
        description = "Find papers semantically similar to a given document ID using offline MaxSim over stored Gemini (gemini-embedding-2) chunk embeddings.",
        annotations(
            read_only_hint = true,
            destructive_hint = false,
            idempotent_hint = true,
            open_world_hint = false
        )
    )]
    async fn find_similar_papers(
        &self,
        Parameters(params): Parameters<FindSimilarPapersParams>,
    ) -> Result<CallToolResult, ErrorData> {
        json_tool_result(self.find_similar_papers_impl(params).await?)
    }

    #[tool(
        name = "get_paper",
        description = "Fetch full metadata, abstract, authors, tags, file paths, reference count, and available fulltext formats for a paper by ID, DOI, or arXiv ID.",
        annotations(
            read_only_hint = true,
            destructive_hint = false,
            idempotent_hint = true,
            open_world_hint = false
        )
    )]
    async fn get_paper(
        &self,
        Parameters(params): Parameters<GetPaperParams>,
    ) -> Result<CallToolResult, ErrorData> {
        json_tool_result(self.get_paper_impl(params).await?)
    }

    #[tool(
        name = "read_paper_text",
        description = "Read a paper's extracted fulltext (.tex preferred with comments stripped, then decompiled, then pdftotext) via paginated character slices or in-paper regex/keyword snippet search.",
        annotations(
            read_only_hint = true,
            destructive_hint = false,
            idempotent_hint = true,
            open_world_hint = false
        )
    )]
    async fn read_paper_text(
        &self,
        Parameters(params): Parameters<ReadPaperTextParams>,
    ) -> Result<CallToolResult, ErrorData> {
        json_tool_result(self.read_paper_text_impl(params).await?)
    }

    #[tool(
        name = "get_citation",
        description = "Generate a formatted citation for a paper in BibTeX, APA, IEEE, Chicago, or MLA style.",
        annotations(
            read_only_hint = true,
            destructive_hint = false,
            idempotent_hint = true,
            open_world_hint = false
        )
    )]
    async fn get_citation(
        &self,
        Parameters(params): Parameters<GetCitationParams>,
    ) -> Result<CallToolResult, ErrorData> {
        json_tool_result(self.get_citation_impl(params).await?)
    }

    #[tool(
        name = "get_citations",
        description = "Inspect the local citation graph for a paper: outgoing references (with resolved_document_id links) and incoming library papers citing it.",
        annotations(
            read_only_hint = true,
            destructive_hint = false,
            idempotent_hint = true,
            open_world_hint = false
        )
    )]
    async fn get_citations(
        &self,
        Parameters(params): Parameters<GetCitationsParams>,
    ) -> Result<CallToolResult, ErrorData> {
        json_tool_result(self.get_citations_impl(params).await?)
    }

    #[tool(
        name = "get_landmark_references",
        description = "List frequently cited external (non-library) landmark papers ranked by how many library papers cite them.",
        annotations(
            read_only_hint = true,
            destructive_hint = false,
            idempotent_hint = true,
            open_world_hint = false
        )
    )]
    async fn get_landmark_references(
        &self,
        Parameters(params): Parameters<GetLandmarkReferencesParams>,
    ) -> Result<CallToolResult, ErrorData> {
        json_tool_result(self.get_landmark_references_impl(params).await?)
    }

    #[tool(
        name = "library_stats",
        description = "Return aggregate counts and statistics for the Mouse paper library (documents, fulltext/TeX coverage, chunk embeddings, citation edges, year range, top venues).",
        annotations(
            read_only_hint = true,
            destructive_hint = false,
            idempotent_hint = true,
            open_world_hint = false
        )
    )]
    async fn library_stats(
        &self,
        Parameters(_params): Parameters<LibraryStatsParams>,
    ) -> Result<CallToolResult, ErrorData> {
        json_tool_result(self.library_stats_impl().await?)
    }
}

#[tool_handler]
impl ServerHandler for MouseMcpServer {
    fn get_info(&self) -> ServerConfig {
        ServerConfig::new(ServerCapabilities::builder().enable_tools().build())
            .with_server_info(
                Implementation::new("mouse-mcp", env!("CARGO_PKG_VERSION"))
                    .with_title("Mouse Research Library (Read-Only)"),
            )
            .with_instructions(
                "Read-only research paper library backed by SQLite FTS5, non-averaged Gemini (gemini-embedding-2, 768-d) chunk vectors, and a citation graph. Start with `library_stats`, `search_papers`, or `semantic_search` to discover paper IDs, inspect details with `get_paper` or `get_citations`, and read excerpts progressively via `read_paper_text`.",
            )
    }
}
