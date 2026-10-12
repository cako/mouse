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

    /// Indexes a document's abstract or primary content.
    pub async fn index_document(
        &self,
        doc: &Document,
        vector: Vec<f32>,
        chunk_text: Option<&str>,
    ) -> Result<(), VectorDbError> {
        if vector.len() != self.dim {
            return Err(VectorDbError::DimensionMismatch {
                expected: self.dim,
                actual: vector.len(),
            });
        }

        let text = chunk_text
            .or(doc.abstract_text.as_deref())
            .or(doc.text_content.as_deref())
            .unwrap_or(&doc.title);

        let record = VectorRecord {
            id: format!("doc:{}", doc.id),
            document_id: doc.id.clone(),
            title: doc.title.clone(),
            authors: doc.display_authors(),
            text: text.to_string(),
            year: doc.year,
            vector,
        };

        self.upsert_records(vec![record]).await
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
            journal: None,
            volume: None,
            pages: None,
            abstract_text: Some("The dominant sequence transduction models are based on complex recurrent or convolutional neural networks.".to_string()),
            text_content: None,
            fulltext_content: None,
            fulltext_format: crate::model::FulltextFormat::None,
            references: vec![],
            files: vec![],
            tags: vec![],
            file_size_bytes: 100,
            duplicate_paths: vec![],
            simhash: None,
            processing_status: ProcessingStatus::Unprocessed,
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
            references: vec![],
            files: vec![],
            tags: vec![],
            file_size_bytes: 100,
            duplicate_paths: vec![],
            simhash: None,
            processing_status: ProcessingStatus::Unprocessed,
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
}
