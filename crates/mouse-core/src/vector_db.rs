use std::path::Path;
use std::sync::Arc;

use arrow_array::{
    Array, ArrayRef, FixedSizeListArray, Float32Array, Int32Array, RecordBatch, StringArray,
};
use arrow_schema::{DataType, Field, Schema};
use futures::TryStreamExt;
use lancedb::query::{ExecutableQuery, QueryBase};

use crate::model::Document;

pub use lancedb::index::Index;
pub use lancedb::table::OptimizeAction;
pub use lancedb::DistanceType;

pub const DEFAULT_VECTOR_DIM: usize = 384;
pub const TABLE_NAME: &str = "paper_embeddings";

#[derive(Debug, thiserror::Error)]
pub enum VectorDbError {
    #[error("LanceDB error: {0}")]
    Lance(#[from] lancedb::Error),
    #[error("Arrow error: {0}")]
    Arrow(#[from] arrow_schema::ArrowError),
    #[error("Dimension mismatch: expected {expected}, got {actual}")]
    DimensionMismatch { expected: usize, actual: usize },
    #[error("Table not found: {0}")]
    TableNotFound(String),
}

/// A record stored in LanceDB containing vector embeddings and paper metadata.
#[derive(Debug, Clone, PartialEq)]
pub struct VectorRecord {
    pub id: String,
    pub document_id: String,
    pub title: String,
    pub authors: String,
    pub text: String,
    pub year: Option<i32>,
    pub vector: Vec<f32>,
}

/// Search result returned from vector similarity queries.
#[derive(Debug, Clone, PartialEq)]
pub struct VectorMatch {
    pub id: String,
    pub document_id: String,
    pub title: String,
    pub authors: String,
    pub text: String,
    pub year: Option<i32>,
    /// Distance metric (e.g. L2 distance or cosine distance depending on query)
    pub distance: f32,
}

/// Aggregated search result representing a matched document across its chunk embeddings.
#[derive(Debug, Clone, PartialEq)]
pub struct DocumentVectorMatch {
    pub document_id: String,
    pub title: String,
    pub authors: String,
    pub year: Option<i32>,
    /// Minimum distance across all matching chunks of this document (lower is more similar for cosine distance)
    pub best_distance: f32,
    /// The specific chunk text that had the highest similarity
    pub best_chunk_text: String,
    /// Total number of chunks in this document that matched the search query
    pub matching_chunks_count: usize,
    /// Distances of each matching chunk
    pub chunk_distances: Vec<f32>,
}

/// LanceDB-backed vector database for semantic search, text chunk embeddings, and RAG.
pub struct VectorDatabase {
    connection: lancedb::Connection,
    dim: usize,
    schema: Arc<Schema>,
}

impl VectorDatabase {
    /// Connects to a LanceDB database directory.
    pub async fn connect(path: impl AsRef<Path>, dim: usize) -> Result<Self, VectorDbError> {
        let path_str = path.as_ref().to_string_lossy().to_string();
        let connection = lancedb::connect(&path_str).execute().await?;

        let schema = Arc::new(Schema::new(vec![
            Field::new("id", DataType::Utf8, false),
            Field::new("document_id", DataType::Utf8, false),
            Field::new("title", DataType::Utf8, false),
            Field::new("authors", DataType::Utf8, false),
            Field::new("text", DataType::Utf8, false),
            Field::new("year", DataType::Int32, true),
            Field::new(
                "vector",
                DataType::FixedSizeList(
                    Arc::new(Field::new("item", DataType::Float32, true)),
                    dim as i32,
                ),
                false,
            ),
        ]));

        let table_names = connection.table_names().execute().await?;
        if !table_names.contains(&TABLE_NAME.to_string()) {
            // Initialize empty table with schema
            let empty_batch = Self::create_record_batch(&schema, &[], dim)?;
            connection
                .create_table(TABLE_NAME, empty_batch)
                .execute()
                .await?;
        }

        Ok(Self {
            connection,
            dim,
            schema,
        })
    }

    /// Default location for LanceDB vector storage at `~/.mouse/lancedb` (or `./lancedb`).
    pub fn default_path() -> std::path::PathBuf {
        if let Some(home) = std::env::var_os("HOME") {
            std::path::PathBuf::from(home)
                .join(".mouse")
                .join("lancedb")
        } else {
            std::path::PathBuf::from("./lancedb")
        }
    }

    /// Synchronous helper to index multiple chunks for a document into LanceDB in an isolated thread.
    pub fn index_document_chunks_sync(
        doc: &Document,
        chunks: Vec<(String, Vec<f32>)>,
    ) -> Result<(), VectorDbError> {
        let path = Self::default_path();
        if let Some(parent) = path.parent() {
            let _ = std::fs::create_dir_all(parent);
        }
        let _ = std::fs::create_dir_all(&path);

        if chunks.is_empty() {
            return Ok(());
        }

        let dim = chunks[0].1.len();
        let doc_clone = doc.clone();

        std::thread::spawn(move || {
            let rt = tokio::runtime::Builder::new_current_thread()
                .enable_all()
                .build()
                .map_err(|e| {
                    VectorDbError::Lance(lancedb::Error::Runtime {
                        message: e.to_string(),
                    })
                })?;
            rt.block_on(async {
                let vdb = Self::connect(&path, dim).await?;
                vdb.index_document_chunks(&doc_clone, &chunks).await?;
                Ok::<(), VectorDbError>(())
            })
        })
        .join()
        .map_err(|_| {
            VectorDbError::Lance(lancedb::Error::Runtime {
                message: "Vector DB thread panicked".into(),
            })
        })?
    }

    /// Synchronous helper to index a single document vector into LanceDB in an isolated thread.
    pub fn index_document_sync(
        doc: &Document,
        vector: Vec<f32>,
        chunk_text: Option<&str>,
    ) -> Result<(), VectorDbError> {
        let text = chunk_text
            .or(doc.abstract_text.as_deref())
            .or(doc.text_content.as_deref())
            .unwrap_or(&doc.title)
            .to_string();
        Self::index_document_chunks_sync(doc, vec![(text, vector)])
    }

    /// Indexes multiple chunk vectors for a document into LanceDB.
    /// Deletes prior chunks for this document to guarantee idempotency.
    pub async fn index_document_chunks(
        &self,
        doc: &Document,
        chunks: &[(String, Vec<f32>)],
    ) -> Result<(), VectorDbError> {
        if chunks.is_empty() {
            return Ok(());
        }

        for (_, vec) in chunks {
            if vec.len() != self.dim {
                return Err(VectorDbError::DimensionMismatch {
                    expected: self.dim,
                    actual: vec.len(),
                });
            }
        }

        // Delete any prior chunks for this document
        let _ = self.delete_document(&doc.id).await;

        let records: Vec<VectorRecord> = chunks
            .iter()
            .enumerate()
            .map(|(idx, (chunk_text, vec))| VectorRecord {
                id: format!("doc:{}:chunk:{}", doc.id, idx),
                document_id: doc.id.clone(),
                title: doc.title.clone(),
                authors: doc.display_authors(),
                text: chunk_text.clone(),
                year: doc.year,
                vector: vec.clone(),
            })
            .collect();

        self.upsert_records(records).await
    }

    /// Indexes a single document vector's abstract or primary content.
    pub async fn index_document(
        &self,
        doc: &Document,
        vector: Vec<f32>,
        chunk_text: Option<&str>,
    ) -> Result<(), VectorDbError> {
        let text = chunk_text
            .or(doc.abstract_text.as_deref())
            .or(doc.text_content.as_deref())
            .unwrap_or(&doc.title);

        self.index_document_chunks(doc, &[(text.to_string(), vector)])
            .await
    }

    /// Upserts a batch of vector records into LanceDB.
    pub async fn upsert_records(&self, records: Vec<VectorRecord>) -> Result<(), VectorDbError> {
        if records.is_empty() {
            return Ok(());
        }

        for r in &records {
            if r.vector.len() != self.dim {
                return Err(VectorDbError::DimensionMismatch {
                    expected: self.dim,
                    actual: r.vector.len(),
                });
            }
        }

        let table = self.connection.open_table(TABLE_NAME).execute().await?;

        // Delete existing IDs in batch to ensure idempotency
        let id_conditions: Vec<String> =
            records.iter().map(|r| format!("id = '{}'", r.id)).collect();
        let delete_predicate = id_conditions.join(" OR ");
        let _ = table.delete(&delete_predicate).await;

        // Ingest in chunks of up to 2,000 records for optimal arrow batching
        for chunk in records.chunks(2000) {
            let batch = Self::create_record_batch(&self.schema, chunk, self.dim)?;
            table.add(vec![batch]).execute().await?;
        }

        Ok(())
    }

    /// Searches for the top-k nearest vector records using Cosine distance.
    pub async fn search_nearest(
        &self,
        query_vector: &[f32],
        limit: usize,
    ) -> Result<Vec<VectorMatch>, VectorDbError> {
        self.search_nearest_with_options(
            query_vector,
            limit,
            None,
            Some(DistanceType::Cosine),
            None,
            None,
        )
        .await
    }

    /// Searches for nearest vector records with advanced options:
    /// - `filter`: SQL filter expression applied during vector scan (e.g. "year >= 2020")
    /// - `distance_type`: metric to calculate distance (Cosine, L2, Dot)
    /// - `refine_factor`: optional refinement factor for ANN index
    /// - `nprobes`: number of partitions to scan for IVF index
    pub async fn search_nearest_with_options(
        &self,
        query_vector: &[f32],
        limit: usize,
        filter: Option<&str>,
        distance_type: Option<DistanceType>,
        refine_factor: Option<u32>,
        nprobes: Option<usize>,
    ) -> Result<Vec<VectorMatch>, VectorDbError> {
        if query_vector.len() != self.dim {
            return Err(VectorDbError::DimensionMismatch {
                expected: self.dim,
                actual: query_vector.len(),
            });
        }

        let table = self.connection.open_table(TABLE_NAME).execute().await?;
        let mut query = table.query().nearest_to(query_vector)?;
        if let Some(dt) = distance_type {
            query = query.distance_type(dt);
        }
        if let Some(rf) = refine_factor {
            query = query.refine_factor(rf);
        }
        if let Some(np) = nprobes {
            query = query.nprobes(np);
        }
        if let Some(f) = filter {
            query = query.only_if(f);
        }

        let results = query
            .limit(limit)
            .execute()
            .await?
            .try_collect::<Vec<RecordBatch>>()
            .await?;

        let mut matches = Vec::new();
        for batch in results {
            let row_count = batch.num_rows();
            let id_col = batch
                .column_by_name("id")
                .and_then(|c| c.as_any().downcast_ref::<StringArray>());
            let doc_id_col = batch
                .column_by_name("document_id")
                .and_then(|c| c.as_any().downcast_ref::<StringArray>());
            let title_col = batch
                .column_by_name("title")
                .and_then(|c| c.as_any().downcast_ref::<StringArray>());
            let authors_col = batch
                .column_by_name("authors")
                .and_then(|c| c.as_any().downcast_ref::<StringArray>());
            let text_col = batch
                .column_by_name("text")
                .and_then(|c| c.as_any().downcast_ref::<StringArray>());
            let year_col = batch
                .column_by_name("year")
                .and_then(|c| c.as_any().downcast_ref::<Int32Array>());
            let dist_col = batch
                .column_by_name("_distance")
                .and_then(|c| c.as_any().downcast_ref::<Float32Array>());

            for i in 0..row_count {
                let id = id_col.map(|c| c.value(i).to_string()).unwrap_or_default();
                let document_id = doc_id_col
                    .map(|c| c.value(i).to_string())
                    .unwrap_or_default();
                let title = title_col
                    .map(|c| c.value(i).to_string())
                    .unwrap_or_default();
                let authors = authors_col
                    .map(|c| c.value(i).to_string())
                    .unwrap_or_default();
                let text = text_col.map(|c| c.value(i).to_string()).unwrap_or_default();
                let year = year_col.and_then(|c| {
                    if c.is_valid(i) {
                        Some(c.value(i))
                    } else {
                        None
                    }
                });
                let distance = dist_col.map(|c| c.value(i)).unwrap_or(0.0);

                matches.push(VectorMatch {
                    id,
                    document_id,
                    title,
                    authors,
                    text,
                    year,
                    distance,
                });
            }
        }

        Ok(matches)
    }

    /// Fetches all vector chunk records associated with a document_id.
    pub async fn get_document_vectors(
        &self,
        doc_id: &str,
    ) -> Result<Vec<VectorRecord>, VectorDbError> {
        let table = self.connection.open_table(TABLE_NAME).execute().await?;
        let batches = table
            .query()
            .only_if(&format!("document_id = '{doc_id}'"))
            .execute()
            .await?
            .try_collect::<Vec<RecordBatch>>()
            .await?;

        let mut records = Vec::new();
        for batch in batches {
            let row_count = batch.num_rows();
            let id_col = batch
                .column_by_name("id")
                .and_then(|c| c.as_any().downcast_ref::<StringArray>());
            let doc_id_col = batch
                .column_by_name("document_id")
                .and_then(|c| c.as_any().downcast_ref::<StringArray>());
            let title_col = batch
                .column_by_name("title")
                .and_then(|c| c.as_any().downcast_ref::<StringArray>());
            let authors_col = batch
                .column_by_name("authors")
                .and_then(|c| c.as_any().downcast_ref::<StringArray>());
            let text_col = batch
                .column_by_name("text")
                .and_then(|c| c.as_any().downcast_ref::<StringArray>());
            let year_col = batch
                .column_by_name("year")
                .and_then(|c| c.as_any().downcast_ref::<Int32Array>());
            let vector_col = batch
                .column_by_name("vector")
                .and_then(|c| c.as_any().downcast_ref::<FixedSizeListArray>());

            for i in 0..row_count {
                let id = id_col.map(|c| c.value(i).to_string()).unwrap_or_default();
                let document_id = doc_id_col
                    .map(|c| c.value(i).to_string())
                    .unwrap_or_default();
                let title = title_col
                    .map(|c| c.value(i).to_string())
                    .unwrap_or_default();
                let authors = authors_col
                    .map(|c| c.value(i).to_string())
                    .unwrap_or_default();
                let text = text_col.map(|c| c.value(i).to_string()).unwrap_or_default();
                let year = year_col.and_then(|c| {
                    if c.is_valid(i) {
                        Some(c.value(i))
                    } else {
                        None
                    }
                });

                let mut vector = Vec::with_capacity(self.dim);
                if let Some(v_col) = vector_col {
                    let item_array = v_col.value(i);
                    if let Some(float_arr) = item_array.as_any().downcast_ref::<Float32Array>() {
                        vector.extend_from_slice(float_arr.values());
                    }
                }

                records.push(VectorRecord {
                    id,
                    document_id,
                    title,
                    authors,
                    text,
                    year,
                    vector,
                });
            }
        }

        Ok(records)
    }

    /// Searches across all chunk embeddings in the database and aggregates matches at the document level.
    /// When multiple chunks of the same document match, the closest chunk distance (minimum distance /
    /// maximum similarity) is recorded, while aggregating the matching chunk count and best chunk excerpt.
    pub async fn search_similar_documents(
        &self,
        query_vector: &[f32],
        limit: usize,
    ) -> Result<Vec<DocumentVectorMatch>, VectorDbError> {
        let raw_chunk_limit = (limit * 8).max(64);
        let raw_matches = self.search_nearest(query_vector, raw_chunk_limit).await?;

        let mut doc_map: std::collections::HashMap<String, DocumentVectorMatch> =
            std::collections::HashMap::new();

        for m in raw_matches {
            doc_map
                .entry(m.document_id.clone())
                .and_modify(|existing| {
                    existing.matching_chunks_count += 1;
                    existing.chunk_distances.push(m.distance);
                    if m.distance < existing.best_distance {
                        existing.best_distance = m.distance;
                        existing.best_chunk_text = m.text.clone();
                    }
                })
                .or_insert_with(|| DocumentVectorMatch {
                    document_id: m.document_id,
                    title: m.title,
                    authors: m.authors,
                    year: m.year,
                    best_distance: m.distance,
                    best_chunk_text: m.text,
                    matching_chunks_count: 1,
                    chunk_distances: vec![m.distance],
                });
        }

        let mut doc_matches: Vec<DocumentVectorMatch> = doc_map.into_values().collect();
        doc_matches.sort_by(|a, b| {
            a.best_distance
                .partial_cmp(&b.best_distance)
                .unwrap_or(std::cmp::Ordering::Equal)
        });

        if doc_matches.len() > limit {
            doc_matches.truncate(limit);
        }

        Ok(doc_matches)
    }

    /// Synchronous helper to search similar documents in an isolated background thread.
    pub fn search_similar_documents_sync(
        query_vector: &[f32],
        limit: usize,
    ) -> Result<Vec<DocumentVectorMatch>, VectorDbError> {
        let path = Self::default_path();
        let dim = query_vector.len();
        let q_vec = query_vector.to_vec();

        std::thread::spawn(move || {
            let rt = tokio::runtime::Builder::new_current_thread()
                .enable_all()
                .build()
                .map_err(|e| {
                    VectorDbError::Lance(lancedb::Error::Runtime {
                        message: e.to_string(),
                    })
                })?;
            rt.block_on(async {
                let vdb = Self::connect(&path, dim).await?;
                vdb.search_similar_documents(&q_vec, limit).await
            })
        })
        .join()
        .map_err(|_| {
            VectorDbError::Lance(lancedb::Error::Runtime {
                message: "Vector DB thread panicked".into(),
            })
        })?
    }

    /// Finds similar documents to a given document by checking across ALL of the target document's
    /// chunk embeddings against all chunk embeddings of all other documents in the database.
    pub async fn find_similar_to_document(
        &self,
        target_doc_id: &str,
        limit: usize,
    ) -> Result<Vec<DocumentVectorMatch>, VectorDbError> {
        let target_chunks = self.get_document_vectors(target_doc_id).await?;
        if target_chunks.is_empty() {
            return Ok(Vec::new());
        }

        let filter = format!("document_id != '{target_doc_id}'");
        let raw_chunk_limit = (limit * 5).max(30);

        let mut doc_map: std::collections::HashMap<String, DocumentVectorMatch> =
            std::collections::HashMap::new();

        for chunk_rec in &target_chunks {
            let matches = self
                .search_nearest_with_options(
                    &chunk_rec.vector,
                    raw_chunk_limit,
                    Some(&filter),
                    Some(DistanceType::Cosine),
                    None,
                    None,
                )
                .await?;

            for m in matches {
                doc_map
                    .entry(m.document_id.clone())
                    .and_modify(|existing| {
                        existing.matching_chunks_count += 1;
                        existing.chunk_distances.push(m.distance);
                        if m.distance < existing.best_distance {
                            existing.best_distance = m.distance;
                            existing.best_chunk_text = m.text.clone();
                        }
                    })
                    .or_insert_with(|| DocumentVectorMatch {
                        document_id: m.document_id,
                        title: m.title,
                        authors: m.authors,
                        year: m.year,
                        best_distance: m.distance,
                        best_chunk_text: m.text,
                        matching_chunks_count: 1,
                        chunk_distances: vec![m.distance],
                    });
            }
        }

        let mut doc_matches: Vec<DocumentVectorMatch> = doc_map.into_values().collect();
        doc_matches.sort_by(|a, b| {
            a.best_distance
                .partial_cmp(&b.best_distance)
                .unwrap_or(std::cmp::Ordering::Equal)
        });

        if doc_matches.len() > limit {
            doc_matches.truncate(limit);
        }

        Ok(doc_matches)
    }

    /// Synchronous helper to find similar documents for a target document across all chunks in an isolated thread.
    pub fn find_similar_to_document_sync(
        target_doc_id: &str,
        dim: usize,
        limit: usize,
    ) -> Result<Vec<DocumentVectorMatch>, VectorDbError> {
        let path = Self::default_path();
        let doc_id = target_doc_id.to_string();

        std::thread::spawn(move || {
            let rt = tokio::runtime::Builder::new_current_thread()
                .enable_all()
                .build()
                .map_err(|e| {
                    VectorDbError::Lance(lancedb::Error::Runtime {
                        message: e.to_string(),
                    })
                })?;
            rt.block_on(async {
                let vdb = Self::connect(&path, dim).await?;
                vdb.find_similar_to_document(&doc_id, limit).await
            })
        })
        .join()
        .map_err(|_| {
            VectorDbError::Lance(lancedb::Error::Runtime {
                message: "Vector DB thread panicked".into(),
            })
        })?
    }

    /// Performs table compaction and maintenance:
    /// - Merges small fragment files into optimal sized parquet files
    /// - Prunes stale historical versions
    /// - Incrementally updates vector and scalar indices
    pub async fn optimize(&self) -> Result<(), VectorDbError> {
        let table = self.connection.open_table(TABLE_NAME).execute().await?;
        let _ = table.optimize(OptimizeAction::All).await?;
        Ok(())
    }

    /// Builds an approximate nearest neighbor (ANN) vector index on the "vector" column.
    pub async fn create_vector_index(&self) -> Result<(), VectorDbError> {
        let table = self.connection.open_table(TABLE_NAME).execute().await?;
        table
            .create_index(&["vector"], Index::Auto)
            .execute()
            .await?;
        Ok(())
    }

    /// Builds a scalar index (BTree / Bitmap) on a metadata column (e.g. "document_id", "year").
    pub async fn create_scalar_index(&self, column: &str) -> Result<(), VectorDbError> {
        let table = self.connection.open_table(TABLE_NAME).execute().await?;
        table.create_index(&[column], Index::Auto).execute().await?;
        Ok(())
    }

    /// Deletes all vectors associated with a document_id.
    pub async fn delete_document(&self, doc_id: &str) -> Result<(), VectorDbError> {
        let table = self.connection.open_table(TABLE_NAME).execute().await?;
        table.delete(&format!("document_id = '{doc_id}'")).await?;
        Ok(())
    }

    /// Returns the total count of vector records in the table.
    pub async fn count(&self) -> Result<usize, VectorDbError> {
        let table = self.connection.open_table(TABLE_NAME).execute().await?;
        Ok(table.count_rows(None).await?)
    }

    fn create_record_batch(
        schema: &Arc<Schema>,
        records: &[VectorRecord],
        dim: usize,
    ) -> Result<RecordBatch, arrow_schema::ArrowError> {
        let ids: Vec<&str> = records.iter().map(|r| r.id.as_str()).collect();
        let doc_ids: Vec<&str> = records.iter().map(|r| r.document_id.as_str()).collect();
        let titles: Vec<&str> = records.iter().map(|r| r.title.as_str()).collect();
        let authors: Vec<&str> = records.iter().map(|r| r.authors.as_str()).collect();
        let texts: Vec<&str> = records.iter().map(|r| r.text.as_str()).collect();
        let years: Vec<Option<i32>> = records.iter().map(|r| r.year).collect();

        let mut all_vectors = Vec::with_capacity(records.len() * dim);
        for r in records {
            all_vectors.extend_from_slice(&r.vector);
        }

        let values_array = Arc::new(Float32Array::from(all_vectors));
        let vector_array = Arc::new(FixedSizeListArray::new(
            Arc::new(Field::new("item", DataType::Float32, true)),
            dim as i32,
            values_array,
            None,
        ));

        let columns: Vec<ArrayRef> = vec![
            Arc::new(StringArray::from(ids)),
            Arc::new(StringArray::from(doc_ids)),
            Arc::new(StringArray::from(titles)),
            Arc::new(StringArray::from(authors)),
            Arc::new(StringArray::from(texts)),
            Arc::new(Int32Array::from(years)),
            vector_array,
        ];

        RecordBatch::try_new(schema.clone(), columns)
    }
}

/// Helper that computes a deterministic unit pseudo-embedding vector for text
/// (useful for offline semantic search testing and local hashing without external API calls).
pub fn compute_pseudo_embedding(text: &str, dim: usize) -> Vec<f32> {
    let mut vec = vec![0.0f32; dim];
    let lower = text.to_lowercase();
    let words: Vec<&str> = lower
        .split(|c: char| !c.is_alphanumeric())
        .filter(|w| !w.is_empty())
        .collect();

    if words.is_empty() {
        if dim > 0 {
            vec[0] = 1.0;
        }
        return vec;
    }

    for (word_idx, word) in words.iter().enumerate() {
        let mut h = 0xcbf29ce484222325u64;
        for &b in word.as_bytes() {
            h ^= b as u64;
            h = h.wrapping_mul(0x100000001b3u64);
        }

        let bucket = (h as usize) % dim;
        let sign = if (h >> 32) % 2 == 0 { 1.0 } else { -1.0 };
        let pos_weight = 1.0 / ((word_idx + 1) as f32).sqrt();
        vec[bucket] += sign * pos_weight;
    }

    // Normalize to unit length (L2 norm)
    let norm_sq: f32 = vec.iter().map(|x| x * x).sum();
    if norm_sq > 0.0 {
        let norm = norm_sq.sqrt();
        for x in &mut vec {
            *x /= norm;
        }
    }

    vec
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::model::{Author, ProcessingStatus};

    #[tokio::test]
    async fn test_lancedb_vector_roundtrip() {
        let temp_dir = tempfile::tempdir().expect("tempdir");
        let vdb = VectorDatabase::connect(temp_dir.path(), 128)
            .await
            .expect("connect");

        let doc1 = Document {
            id: "doc1".to_string(),
            file_path: std::path::PathBuf::from("/tmp/doc1.pdf"),
            file_name: "doc1.pdf".to_string(),
            title: "Attention Is All You Need".to_string(),
            authors: vec![Author::new("Ashish", "Vaswani")],
            has_et_al: false,
            publication_date: Some("2017".to_string()),
            year: Some(2017),
            venue: Some("NeurIPS".to_string()),
            venue_short: Some("NeurIPS".to_string()),
            author_keywords: vec!["Transformers".to_string()],
            publisher: None,
            doi: None,
            arxiv_id: Some("1706.03762".to_string()),
            isbn: None,
            journal: None,
            volume: None,
            pages: None,
            abstract_text: Some("The dominant sequence transduction models are based on complex recurrent or convolutional neural networks.".to_string()),
            text_content: None,
            fulltext_content: None,
            fulltext_format: crate::model::FulltextFormat::None,
            pdftotext_content: None,
            tex_content: None,
            decompiled_content: None,
            references: vec![],
            files: vec![],
            tags: vec![],
            file_size_bytes: 100,
            duplicate_paths: vec![],
            simhash: None,
            processing_status: ProcessingStatus::Unprocessed,
            document_type: crate::model::DocumentType::Document,
        };

        let vec1 = compute_pseudo_embedding(&doc1.title, 128);
        vdb.index_document(&doc1, vec1.clone(), None)
            .await
            .expect("index doc1");

        let doc2 = Document {
            id: "doc2".to_string(),
            file_path: std::path::PathBuf::from("/tmp/doc2.pdf"),
            file_name: "doc2.pdf".to_string(),
            title: "Seismic Interferometry by Multidimensional Deconvolution".to_string(),
            authors: vec![Author::new("Kees", "Wapenaar")],
            has_et_al: false,
            publication_date: Some("2011".to_string()),
            year: Some(2011),
            venue: Some("GJI".to_string()),
            venue_short: Some("GJI".to_string()),
            author_keywords: vec![],
            publisher: None,
            doi: None,
            arxiv_id: None,
            isbn: None,
            journal: None,
            volume: None,
            pages: None,
            abstract_text: Some(
                "We systematically compare crosscorrelation and multidimensional deconvolution."
                    .to_string(),
            ),
            text_content: None,
            fulltext_content: None,
            fulltext_format: crate::model::FulltextFormat::None,
            pdftotext_content: None,
            tex_content: None,
            decompiled_content: None,
            references: vec![],
            files: vec![],
            tags: vec![],
            file_size_bytes: 100,
            duplicate_paths: vec![],
            simhash: None,
            processing_status: ProcessingStatus::Unprocessed,
            document_type: crate::model::DocumentType::Document,
        };

        let vec2 = compute_pseudo_embedding(&doc2.title, 128);
        vdb.index_document(&doc2, vec2, None)
            .await
            .expect("index doc2");

        assert_eq!(vdb.count().await.unwrap(), 2);

        // Search nearest to doc1
        let results = vdb.search_nearest(&vec1, 1).await.expect("search");
        assert_eq!(results.len(), 1);
        assert_eq!(results[0].document_id, "doc1");
        assert_eq!(results[0].title, "Attention Is All You Need");

        // Filtered search (e.g. filter by year < 2015 should only return doc2)
        let filtered_results = vdb
            .search_nearest_with_options(
                &vec1,
                5,
                Some("year < 2015"),
                Some(DistanceType::Cosine),
                None,
                None,
            )
            .await
            .expect("filtered search");
        assert_eq!(filtered_results.len(), 1);
        assert_eq!(filtered_results[0].document_id, "doc2");

        // Table maintenance: optimization and compaction
        vdb.optimize().await.expect("optimize and compact table");

        // Scalar index creation on year
        vdb.create_scalar_index("year")
            .await
            .expect("create scalar index");

        // Delete doc1
        vdb.delete_document("doc1").await.expect("delete");
        assert_eq!(vdb.count().await.unwrap(), 1);
    }

    #[tokio::test]
    async fn test_lancedb_multi_chunk_search_and_similarity() {
        let temp_dir = tempfile::tempdir().expect("tempdir");
        let vdb = VectorDatabase::connect(temp_dir.path(), 64)
            .await
            .expect("connect");

        let mut doc1 = crate::test_utils::mock_document("doc1", "Attention Is All You Need");
        doc1.authors = vec![crate::test_utils::mock_author("Ashish", "Vaswani")];
        doc1.year = Some(2017);

        let chunks1 = vec![
            (
                "Chunk 0: Overview - Attention Is All You Need. We propose the Transformer model."
                    .to_string(),
                compute_pseudo_embedding(
                    "Transformer attention sequence transduction neural network",
                    64,
                ),
            ),
            (
                "Chunk 1: Multi-head attention mechanisms and self-attention layers in transformer encoder."
                    .to_string(),
                compute_pseudo_embedding(
                    "Multi-head self-attention mechanisms transformer encoder",
                    64,
                ),
            ),
            (
                "Chunk 2: Positional encodings and sinusoidal frequencies for sequence order."
                    .to_string(),
                compute_pseudo_embedding(
                    "Positional encodings sinusoidal frequencies sequence order",
                    64,
                ),
            ),
        ];
        vdb.index_document_chunks(&doc1, &chunks1)
            .await
            .expect("index doc1 chunks");

        let mut doc2 = crate::test_utils::mock_document(
            "doc2",
            "BERT: Pre-training of Deep Bidirectional Transformers",
        );
        doc2.authors = vec![crate::test_utils::mock_author("Jacob", "Devlin")];
        doc2.year = Some(2018);

        let chunks2 = vec![
            (
                "Chunk 0: Overview - BERT uses bidirectional transformer representations for language."
                    .to_string(),
                compute_pseudo_embedding(
                    "BERT bidirectional transformer representations language models",
                    64,
                ),
            ),
            (
                "Chunk 1: Masked language modeling and fine-tuning transformer attention heads."
                    .to_string(),
                compute_pseudo_embedding(
                    "Masked language modeling transformer attention heads fine tuning",
                    64,
                ),
            ),
        ];
        vdb.index_document_chunks(&doc2, &chunks2)
            .await
            .expect("index doc2 chunks");

        let mut doc3 = crate::test_utils::mock_document(
            "doc3",
            "Seismic Interferometry by Multidimensional Deconvolution",
        );
        doc3.authors = vec![crate::test_utils::mock_author("Kees", "Wapenaar")];
        doc3.year = Some(2011);

        let chunks3 = vec![
            (
                "Chunk 0: Overview - Seismic interferometry redatuming and Green's function retrieval."
                    .to_string(),
                compute_pseudo_embedding(
                    "Seismic interferometry redatuming Greens function geophysics acoustic wavefields",
                    64,
                ),
            ),
            (
                "Chunk 1: Multidimensional deconvolution with point-spread functions and ill-posed inversions."
                    .to_string(),
                compute_pseudo_embedding(
                    "Multidimensional deconvolution point spread functions seismic inversion",
                    64,
                ),
            ),
        ];
        vdb.index_document_chunks(&doc3, &chunks3)
            .await
            .expect("index doc3 chunks");

        // Verify total chunk count: 3 + 2 + 2 = 7 chunks in LanceDB
        assert_eq!(vdb.count().await.unwrap(), 7);

        // Verify get_document_vectors returns all 3 chunks for doc1
        let doc1_vecs = vdb
            .get_document_vectors("doc1")
            .await
            .expect("get doc1 vectors");
        assert_eq!(doc1_vecs.len(), 3);
        assert_eq!(doc1_vecs[0].vector.len(), 64);

        // Search similar documents across all chunk embeddings with a query vector for self-attention
        let query_vec = compute_pseudo_embedding("self-attention multi-head transformer", 64);
        let matches = vdb
            .search_similar_documents(&query_vec, 3)
            .await
            .expect("search similar docs");

        // Documents should be aggregated at the document level
        assert_eq!(matches.len(), 3);
        // doc1 and doc2 (Transformer/BERT) should have lower distance than doc3 (seismic interferometry)
        assert!(matches[0].document_id == "doc1" || matches[0].document_id == "doc2");
        assert!(matches[0].best_distance <= matches[2].best_distance);

        // Find documents similar to doc1 (Attention Is All You Need) across all chunks:
        // doc2 (BERT) must be more similar than doc3 (geophysics)
        let similar_to_doc1 = vdb
            .find_similar_to_document("doc1", 2)
            .await
            .expect("find similar to doc1");

        assert_eq!(similar_to_doc1.len(), 2);
        assert_eq!(similar_to_doc1[0].document_id, "doc2");
        assert_eq!(similar_to_doc1[1].document_id, "doc3");
        assert!(similar_to_doc1[0].best_distance < similar_to_doc1[1].best_distance);
        assert!(similar_to_doc1[0].matching_chunks_count >= 1);
        assert!(!similar_to_doc1[0].best_chunk_text.is_empty());

        // Test idempotency: re-indexing doc1 with 2 chunks replaces the previous 3 chunks
        let chunks1_updated = vec![
            (
                "Chunk 0: Updated overview of transformers.".to_string(),
                compute_pseudo_embedding("Transformers neural networks", 64),
            ),
            (
                "Chunk 1: Updated attention layers.".to_string(),
                compute_pseudo_embedding("Attention layers", 64),
            ),
        ];
        vdb.index_document_chunks(&doc1, &chunks1_updated)
            .await
            .expect("reindex doc1");
        assert_eq!(vdb.count().await.unwrap(), 6); // 2 + 2 + 2 = 6
    }
}
