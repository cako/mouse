use crate::duplicates::{normalize_pair, DuplicateCandidate, DuplicateKind, DuplicateStatus};
use crate::embeddings::EMBEDDING_MODEL_ID;
use crate::model::{
    Author, Document, DocumentChunkProjection, DocumentFile, DocumentProjection, DocumentType,
    ExternalLandmarkNode, FileRole, FulltextFormat, ProcessingStatus, ReferenceNode,
    ReferenceProjection,
};
use crate::projection::DocumentChunkEmbedding;
use crate::vector_search::{decode_f32_le, encode_f32_le};
use rusqlite::{params, Connection, OpenFlags, OptionalExtension};
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};

#[derive(Debug)]
pub enum DbError {
    Sqlite(rusqlite::Error),
    Io(std::io::Error),
    Json(serde_json::Error),
    Projection(crate::projection::ProjectionError),
    Embedding(crate::embeddings::EmbeddingError),
}

impl std::fmt::Display for DbError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            DbError::Sqlite(e) => write!(f, "SQLite error: {e}"),
            DbError::Io(e) => write!(f, "IO error: {e}"),
            DbError::Json(e) => write!(f, "JSON serialization error: {e}"),
            DbError::Projection(e) => write!(f, "Projection error: {e}"),
            DbError::Embedding(e) => write!(f, "Embedding error: {e}"),
        }
    }
}

impl std::error::Error for DbError {}

impl From<rusqlite::Error> for DbError {
    fn from(e: rusqlite::Error) -> Self {
        DbError::Sqlite(e)
    }
}

impl From<std::io::Error> for DbError {
    fn from(e: std::io::Error) -> Self {
        DbError::Io(e)
    }
}

impl From<serde_json::Error> for DbError {
    fn from(e: serde_json::Error) -> Self {
        DbError::Json(e)
    }
}

impl From<crate::projection::ProjectionError> for DbError {
    fn from(e: crate::projection::ProjectionError) -> Self {
        DbError::Projection(e)
    }
}

impl From<crate::embeddings::EmbeddingError> for DbError {
    fn from(e: crate::embeddings::EmbeddingError) -> Self {
        DbError::Embedding(e)
    }
}

#[derive(Clone)]
pub struct Database {
    conn: Arc<Mutex<Connection>>,
    db_path: Option<PathBuf>,
}

fn canonical_arxiv_base_id(arxiv_id: Option<&str>, doi: Option<&str>) -> Option<String> {
    if let Some(raw) = arxiv_id.map(str::trim).filter(|s| !s.is_empty()) {
        let base = crate::arxiv::strip_arxiv_version(raw).to_ascii_lowercase();
        if !base.is_empty() {
            return Some(base);
        }
    }
    if let Some(raw_doi) = doi.map(str::trim).filter(|s| !s.is_empty()) {
        let lower = raw_doi.to_ascii_lowercase();
        let lower = lower
            .strip_prefix("https://doi.org/")
            .or_else(|| lower.strip_prefix("http://doi.org/"))
            .or_else(|| lower.strip_prefix("doi:"))
            .unwrap_or(&lower)
            .trim();
        if let Some(rest) = lower.strip_prefix("10.48550/arxiv.") {
            let base = crate::arxiv::strip_arxiv_version(rest).to_ascii_lowercase();
            if !base.is_empty() {
                return Some(base);
            }
        }
    }
    None
}

impl Database {
    /// Opens or creates SQLite database at specified path.
    pub fn open(path: impl AsRef<Path>) -> Result<Self, DbError> {
        let p = path.as_ref();
        if let Some(parent) = p.parent() {
            if !parent.as_os_str().is_empty() {
                std::fs::create_dir_all(parent)?;
            }
        }
        let conn = Connection::open(p)?;
        let db = Self {
            conn: Arc::new(Mutex::new(conn)),
            db_path: Some(p.to_path_buf()),
        };
        db.init_schema()?;
        Ok(db)
    }

    /// In-memory database for testing
    pub fn open_in_memory() -> Result<Self, DbError> {
        let conn = Connection::open_in_memory()?;
        let db = Self {
            conn: Arc::new(Mutex::new(conn)),
            db_path: None,
        };
        db.init_schema()?;
        Ok(db)
    }

    /// Opens the default database at `~/.mouse/mouse.db` (or `./mouse.db` fallback).
    pub fn open_default() -> Result<Self, DbError> {
        let path = Self::default_path();
        Self::open(path)
    }

    /// Returns the default database path (`~/.mouse/mouse.db` or `./mouse.db` fallback).
    pub fn default_path() -> PathBuf {
        if let Some(home) = std::env::var_os("HOME") {
            PathBuf::from(home).join(".mouse").join("mouse.db")
        } else {
            PathBuf::from("./mouse.db")
        }
    }

    /// Opens an existing SQLite database in strictly read-only mode without running schema migrations.
    pub fn open_read_only(path: impl AsRef<Path>) -> Result<Self, DbError> {
        let p = path.as_ref();
        let conn = Connection::open_with_flags(
            p,
            OpenFlags::SQLITE_OPEN_READ_ONLY | OpenFlags::SQLITE_OPEN_NO_MUTEX,
        )?;
        conn.execute_batch(
            "PRAGMA query_only = ON;
             PRAGMA busy_timeout = 5000;",
        )?;
        Ok(Self {
            conn: Arc::new(Mutex::new(conn)),
            db_path: Some(p.to_path_buf()),
        })
    }

    /// Opens the default database in strictly read-only mode.
    pub fn open_default_read_only() -> Result<Self, DbError> {
        Self::open_read_only(Self::default_path())
    }

    pub fn path(&self) -> Option<&Path> {
        self.db_path.as_deref()
    }

    /// Initializes tables and indices for papers, metadata, files, and reference graph.
    pub fn init_schema(&self) -> Result<(), DbError> {
        let conn = self.conn.lock().unwrap();

        conn.execute_batch(
            "
            PRAGMA journal_mode = WAL;
            PRAGMA synchronous = NORMAL;
            PRAGMA foreign_keys = ON;
            PRAGMA busy_timeout = 5000;
            PRAGMA cache_size = -64000;
            PRAGMA temp_store = MEMORY;
            PRAGMA mmap_size = 268435456;

            CREATE TABLE IF NOT EXISTS documents (
                id TEXT PRIMARY KEY,
                file_path TEXT NOT NULL,
                file_name TEXT NOT NULL,
                title TEXT NOT NULL,
                has_et_al INTEGER NOT NULL DEFAULT 0,
                publication_date TEXT,
                year INTEGER,
                venue TEXT,
                venue_short TEXT,
                publisher TEXT,
                doi TEXT,
                arxiv_id TEXT,
                isbn TEXT,
                journal TEXT,
                volume TEXT,
                pages TEXT,
                abstract_text TEXT,
                fulltext_content TEXT,
                fulltext_format TEXT NOT NULL DEFAULT 'None',
                pdftotext_content TEXT,
                tex_content TEXT,
                decompiled_content TEXT,
                tags TEXT,
                file_size_bytes INTEGER NOT NULL DEFAULT 0,
                duplicate_paths TEXT,
                simhash INTEGER,
                processing_status TEXT NOT NULL DEFAULT 'Unprocessed',
                document_type TEXT NOT NULL DEFAULT 'document',
                created_at DATETIME DEFAULT CURRENT_TIMESTAMP,
                updated_at DATETIME DEFAULT CURRENT_TIMESTAMP
            );

            CREATE TABLE IF NOT EXISTS document_authors (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                document_id TEXT NOT NULL,
                position INTEGER NOT NULL,
                first_name TEXT NOT NULL,
                last_name TEXT NOT NULL,
                FOREIGN KEY(document_id) REFERENCES documents(id) ON DELETE CASCADE
            );

            CREATE TABLE IF NOT EXISTS document_keywords (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                document_id TEXT NOT NULL,
                keyword TEXT NOT NULL,
                FOREIGN KEY(document_id) REFERENCES documents(id) ON DELETE CASCADE
            );

            CREATE TABLE IF NOT EXISTS document_files (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                document_id TEXT NOT NULL,
                file_path TEXT NOT NULL,
                role TEXT NOT NULL,
                file_size_bytes INTEGER NOT NULL,
                FOREIGN KEY(document_id) REFERENCES documents(id) ON DELETE CASCADE
            );

            CREATE TABLE IF NOT EXISTS references_graph (
                id TEXT NOT NULL,
                source_document_id TEXT NOT NULL,
                raw_citation TEXT,
                title TEXT,
                authors_json TEXT,
                year INTEGER,
                venue TEXT,
                venue_short TEXT,
                doi TEXT,
                arxiv_id TEXT,
                resolved_document_id TEXT,
                simhash INTEGER,
                abstract_text TEXT,
                global_citations INTEGER,
                PRIMARY KEY (source_document_id, id),
                FOREIGN KEY(source_document_id) REFERENCES documents(id) ON DELETE CASCADE
            );

            CREATE TABLE IF NOT EXISTS document_projections (
                document_id TEXT PRIMARY KEY,
                x REAL NOT NULL,
                y REAL NOT NULL,
                cluster INTEGER DEFAULT 0,
                updated_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP,
                FOREIGN KEY(document_id) REFERENCES documents(id) ON DELETE CASCADE
            );

            CREATE TABLE IF NOT EXISTS document_embeddings (
                document_id TEXT PRIMARY KEY,
                embedding BLOB NOT NULL,
                updated_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP,
                FOREIGN KEY(document_id) REFERENCES documents(id) ON DELETE CASCADE
            );

            CREATE TABLE IF NOT EXISTS document_chunks (
                document_id TEXT NOT NULL,
                chunk_idx INTEGER NOT NULL,
                chunk_text TEXT NOT NULL,
                embedding BLOB NOT NULL,
                model TEXT NOT NULL,
                updated_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP,
                PRIMARY KEY (document_id, chunk_idx),
                FOREIGN KEY(document_id) REFERENCES documents(id) ON DELETE CASCADE
            );

            CREATE TABLE IF NOT EXISTS document_chunk_projections (
                document_id TEXT NOT NULL,
                chunk_idx INTEGER NOT NULL,
                x REAL NOT NULL,
                y REAL NOT NULL,
                PRIMARY KEY (document_id, chunk_idx),
                FOREIGN KEY(document_id) REFERENCES documents(id) ON DELETE CASCADE
            );

            CREATE TABLE IF NOT EXISTS reference_projections (
                id TEXT PRIMARY KEY,
                x REAL NOT NULL,
                y REAL NOT NULL,
                cluster INTEGER DEFAULT 0,
                is_external INTEGER NOT NULL DEFAULT 0,
                updated_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP
            );

            CREATE TABLE IF NOT EXISTS reference_embeddings (
                id TEXT PRIMARY KEY,
                embedding BLOB NOT NULL,
                vector BLOB,
                dim INTEGER,
                model TEXT NOT NULL DEFAULT '',
                updated_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP
            );

            CREATE INDEX IF NOT EXISTS idx_doc_chunks_doc ON document_chunks(document_id);
            CREATE INDEX IF NOT EXISTS idx_doc_chunks_model ON document_chunks(model);
            CREATE INDEX IF NOT EXISTS idx_chunk_proj_doc ON document_chunk_projections(document_id);
            CREATE INDEX IF NOT EXISTS idx_docs_doi ON documents(doi);
            CREATE INDEX IF NOT EXISTS idx_docs_arxiv ON documents(arxiv_id);
            CREATE INDEX IF NOT EXISTS idx_docs_simhash ON documents(simhash);
            CREATE INDEX IF NOT EXISTS idx_docs_year ON documents(year);
            CREATE INDEX IF NOT EXISTS idx_docs_status ON documents(processing_status);
            CREATE INDEX IF NOT EXISTS idx_docs_type ON documents(document_type);
            CREATE INDEX IF NOT EXISTS idx_docs_title ON documents(title);
            CREATE INDEX IF NOT EXISTS idx_ref_source ON references_graph(source_document_id);
            CREATE INDEX IF NOT EXISTS idx_ref_resolved ON references_graph(resolved_document_id);
            CREATE INDEX IF NOT EXISTS idx_ref_simhash ON references_graph(simhash);
            CREATE INDEX IF NOT EXISTS idx_files_doc ON document_files(document_id);
            CREATE INDEX IF NOT EXISTS idx_authors_doc_pos ON document_authors(document_id, position);
            CREATE INDEX IF NOT EXISTS idx_keywords_doc ON document_keywords(document_id);

            CREATE VIRTUAL TABLE IF NOT EXISTS documents_fts USING fts5(
                id UNINDEXED,
                title,
                authors,
                abstract_text,
                fulltext_content,
                tags,
                tokenize = 'porter unicode61'
            );
            ",
        )?;

        // Backward compatibility migrations if existing DB has older schema
        let _ = conn.execute("ALTER TABLE documents ADD COLUMN venue_short TEXT", []);
        let _ = conn.execute("ALTER TABLE documents ADD COLUMN simhash INTEGER", []);
        let _ = conn.execute(
            "ALTER TABLE references_graph ADD COLUMN venue_short TEXT",
            [],
        );
        let _ = conn.execute(
            "ALTER TABLE references_graph ADD COLUMN simhash INTEGER",
            [],
        );
        let _ = conn.execute(
            "ALTER TABLE references_graph ADD COLUMN abstract_text TEXT",
            [],
        );
        let _ = conn.execute(
            "ALTER TABLE references_graph ADD COLUMN global_citations INTEGER",
            [],
        );
        let _ = conn.execute(
            "ALTER TABLE references_graph ADD COLUMN abstract_checked_at TEXT",
            [],
        );
        let _ = conn.execute(
            "ALTER TABLE documents ADD COLUMN graph_expanded_at TEXT",
            [],
        );
        let _ = conn.execute(
            "ALTER TABLE documents ADD COLUMN processing_status TEXT",
            [],
        );
        let _ = conn.execute(
            "ALTER TABLE documents ADD COLUMN pdftotext_content TEXT",
            [],
        );
        let _ = conn.execute("ALTER TABLE documents ADD COLUMN tex_content TEXT", []);
        let _ = conn.execute(
            "ALTER TABLE documents ADD COLUMN decompiled_content TEXT",
            [],
        );
        let _ = conn.execute(
            "ALTER TABLE documents ADD COLUMN document_type TEXT DEFAULT 'document'",
            [],
        );
        let _ = conn.execute("ALTER TABLE documents ADD COLUMN isbn TEXT", []);
        let _ = conn.execute(
            "CREATE INDEX IF NOT EXISTS idx_docs_isbn ON documents(isbn)",
            [],
        );
        let _ = conn.execute(
            "CREATE INDEX IF NOT EXISTS idx_authors_doc_pos ON document_authors(document_id, position)",
            [],
        );
        let _ = conn.execute(
            "CREATE INDEX IF NOT EXISTS idx_keywords_doc ON document_keywords(document_id)",
            [],
        );
        let _ = conn.execute(
            "CREATE INDEX IF NOT EXISTS idx_docs_year ON documents(year)",
            [],
        );
        let _ = conn.execute(
            "CREATE INDEX IF NOT EXISTS idx_docs_status ON documents(processing_status)",
            [],
        );
        let _ = conn.execute(
            "CREATE INDEX IF NOT EXISTS idx_docs_type ON documents(document_type)",
            [],
        );
        let _ = conn.execute(
            "CREATE INDEX IF NOT EXISTS idx_docs_title ON documents(title)",
            [],
        );

        // Scope reference IDs to source document to prevent cross-document edge collisions
        let _ = conn.execute(
            "UPDATE references_graph SET id = source_document_id || ':' || id WHERE id NOT LIKE source_document_id || ':%'",
            [],
        );

        // Auto-heal and sync "embedded" tag for documents that have embeddings
        let _ = conn.execute(
            "UPDATE documents 
             SET tags = json_insert(COALESCE(tags, '[]'), '$[#]', 'embedded') 
             WHERE (id IN (SELECT document_id FROM document_chunks) OR id IN (SELECT document_id FROM document_embeddings))
               AND (tags NOT LIKE '%embedded%' AND tags NOT LIKE '%vectorized%')",
            [],
        );

        let _ = conn.execute(
            "CREATE TABLE IF NOT EXISTS reference_projections (
                id TEXT PRIMARY KEY,
                x REAL NOT NULL,
                y REAL NOT NULL,
                cluster INTEGER DEFAULT 0,
                is_external INTEGER NOT NULL DEFAULT 0,
                updated_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP
            )",
            [],
        );
        let _ = conn.execute(
            "CREATE TABLE IF NOT EXISTS reference_embeddings (
                id TEXT PRIMARY KEY,
                embedding BLOB NOT NULL,
                vector BLOB,
                dim INTEGER,
                model TEXT NOT NULL DEFAULT '',
                updated_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP
            )",
            [],
        );
        let _ = conn.execute(
            "ALTER TABLE reference_embeddings ADD COLUMN vector BLOB",
            [],
        );
        let _ = conn.execute(
            "ALTER TABLE reference_embeddings ADD COLUMN dim INTEGER",
            [],
        );
        let _ = conn.execute(
            "ALTER TABLE reference_embeddings ADD COLUMN model TEXT NOT NULL DEFAULT ''",
            [],
        );

        let _ = conn.execute(
            "CREATE TABLE IF NOT EXISTS duplicate_candidates (
                doc_id_a TEXT NOT NULL,
                doc_id_b TEXT NOT NULL,
                kind TEXT NOT NULL,
                confidence REAL NOT NULL,
                reason TEXT NOT NULL,
                status TEXT NOT NULL DEFAULT 'Pending',
                created_at DATETIME DEFAULT CURRENT_TIMESTAMP,
                updated_at DATETIME DEFAULT CURRENT_TIMESTAMP,
                PRIMARY KEY (doc_id_a, doc_id_b),
                FOREIGN KEY(doc_id_a) REFERENCES documents(id) ON DELETE CASCADE,
                FOREIGN KEY(doc_id_b) REFERENCES documents(id) ON DELETE CASCADE
            )",
            [],
        );
        let _ = conn.execute(
            "CREATE INDEX IF NOT EXISTS idx_dup_candidates_status ON duplicate_candidates(status)",
            [],
        );

        Ok(())
    }

    /// Upserts a Document, its authors, files, keywords, and reference graph nodes into SQLite.
    pub fn upsert_document(&self, doc: &Document) -> Result<(), DbError> {
        let mut conn = self.conn.lock().unwrap();
        let tx = conn.transaction_with_behavior(rusqlite::TransactionBehavior::Immediate)?;

        let fulltext_fmt = match doc.fulltext_format {
            FulltextFormat::Tex => "Tex",
            FulltextFormat::Decompiled => "Decompiled",
            FulltextFormat::Txt => "Txt",
            FulltextFormat::None => "None",
        };

        let tags_json = serde_json::to_string(&doc.tags)?;
        let dup_json = serde_json::to_string(&doc.duplicate_paths)?;
        let doc_simhash = doc.simhash.unwrap_or_else(|| doc.calculate_simhash());
        let effective_ft = doc.effective_fulltext().map(|s| s.to_string());

        let raw_title = crate::text_utils::strip_control_and_unprintable(&doc.title);
        let sanitized_title = if crate::text_utils::is_plausible_title(&raw_title) {
            raw_title
        } else {
            crate::metadata_engine::clean_title(crate::scanner::strip_document_extension(
                &doc.file_name,
            ))
        };

        let mut clean_authors: Vec<Author> = doc
            .authors
            .iter()
            .map(|a| Author {
                first_name: crate::text_utils::strip_control_and_unprintable(&a.first_name),
                last_name: crate::text_utils::strip_control_and_unprintable(&a.last_name),
            })
            .filter(|a| crate::text_utils::is_plausible_author_name(&a.last_name))
            .collect();
        if clean_authors.is_empty() {
            clean_authors = vec![Author::new("", "Unknown")];
        }

        // Theses should only have a single author
        if doc.doc_type() == DocumentType::Thesis && clean_authors.len() > 1 {
            clean_authors.truncate(1);
        }

        let display_authors = clean_authors
            .iter()
            .map(|a| a.full_name())
            .collect::<Vec<_>>()
            .join(", ");

        tx.execute(
            "INSERT INTO documents (
                id, file_path, file_name, title, has_et_al, publication_date, year, venue, venue_short, publisher,
                doi, arxiv_id, journal, volume, pages, abstract_text, fulltext_content,
                fulltext_format, tags, file_size_bytes, duplicate_paths, simhash, processing_status,
                pdftotext_content, tex_content, decompiled_content, document_type, isbn, updated_at
            ) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15, ?16, ?17, ?18, ?19, ?20, ?21, ?22, ?23, ?24, ?25, ?26, ?27, ?28, CURRENT_TIMESTAMP)
            ON CONFLICT(id) DO UPDATE SET
                file_path = excluded.file_path,
                file_name = excluded.file_name,
                title = excluded.title,
                has_et_al = excluded.has_et_al,
                publication_date = excluded.publication_date,
                year = excluded.year,
                venue = excluded.venue,
                venue_short = excluded.venue_short,
                publisher = excluded.publisher,
                doi = excluded.doi,
                arxiv_id = excluded.arxiv_id,
                journal = excluded.journal,
                volume = excluded.volume,
                pages = excluded.pages,
                abstract_text = excluded.abstract_text,
                fulltext_content = excluded.fulltext_content,
                fulltext_format = excluded.fulltext_format,
                tags = excluded.tags,
                file_size_bytes = excluded.file_size_bytes,
                duplicate_paths = excluded.duplicate_paths,
                simhash = excluded.simhash,
                processing_status = excluded.processing_status,
                pdftotext_content = excluded.pdftotext_content,
                tex_content = excluded.tex_content,
                decompiled_content = excluded.decompiled_content,
                document_type = excluded.document_type,
                isbn = excluded.isbn,
                updated_at = CURRENT_TIMESTAMP",
            params![
                doc.id,
                doc.file_path.to_string_lossy(),
                doc.file_name,
                sanitized_title,
                doc.has_et_al as i32,
                doc.publication_date,
                doc.year,
                doc.venue,
                doc.venue_short,
                doc.publisher,
                doc.doi,
                doc.arxiv_id,
                doc.journal,
                doc.volume,
                doc.pages,
                doc.abstract_text,
                effective_ft,
                fulltext_fmt,
                tags_json,
                doc.file_size_bytes as i64,
                dup_json,
                doc_simhash as i64,
                doc.status().as_str(),
                doc.pdftotext_content,
                doc.tex_content,
                doc.decompiled_content,
                doc.doc_type().db_str(),
                doc.isbn,
            ],
        )?;

        // Keep SQLite FTS5 index in sync
        let _ = tx.execute("DELETE FROM documents_fts WHERE id = ?1", params![doc.id]);
        let _ = tx.execute(
            "INSERT INTO documents_fts (id, title, authors, abstract_text, fulltext_content, tags)
             VALUES (?1, ?2, ?3, ?4, ?5, ?6)",
            params![
                doc.id,
                sanitized_title,
                display_authors,
                doc.abstract_text,
                effective_ft,
                tags_json,
            ],
        );

        // Update authors
        tx.execute(
            "DELETE FROM document_authors WHERE document_id = ?1",
            params![doc.id],
        )?;
        for (pos, author) in clean_authors.iter().enumerate() {
            tx.execute(
                "INSERT INTO document_authors (document_id, position, first_name, last_name) VALUES (?1, ?2, ?3, ?4)",
                params![doc.id, pos as i32, author.first_name, author.last_name],
            )?;
        }

        // Update keywords
        tx.execute(
            "DELETE FROM document_keywords WHERE document_id = ?1",
            params![doc.id],
        )?;
        for kw in &doc.author_keywords {
            tx.execute(
                "INSERT INTO document_keywords (document_id, keyword) VALUES (?1, ?2)",
                params![doc.id, kw],
            )?;
        }

        // Update files
        tx.execute(
            "DELETE FROM document_files WHERE document_id = ?1",
            params![doc.id],
        )?;
        for file in &doc.files {
            let role_str = file.role.as_str();
            tx.execute(
                "INSERT INTO document_files (document_id, file_path, role, file_size_bytes) VALUES (?1, ?2, ?3, ?4)",
                params![doc.id, file.path.to_string_lossy(), role_str, file.file_size_bytes as i64],
            )?;
        }

        // Update references: only replace if doc.references is populated to avoid wiping on partial updates
        if !doc.references.is_empty() {
            tx.execute(
                "DELETE FROM references_graph WHERE source_document_id = ?1",
                params![doc.id],
            )?;
            for (idx, r) in doc.references.iter().enumerate() {
                let authors_json = serde_json::to_string(&r.authors)?;
                let ref_simhash = r.simhash.unwrap_or_else(|| r.calculate_simhash());
                let edge_id = if r.id.starts_with(&format!("{}:", doc.id)) {
                    r.id.clone()
                } else {
                    format!("{}:{}:{}", doc.id, idx, r.id)
                };
                tx.execute(
                    "INSERT OR REPLACE INTO references_graph (
                        id, source_document_id, raw_citation, title, authors_json, year, venue, venue_short, doi, arxiv_id, resolved_document_id, simhash, abstract_text, global_citations
                    ) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14)",
                    params![
                        edge_id,
                        doc.id,
                        r.raw_citation,
                        r.title,
                        authors_json,
                        r.year,
                        r.venue,
                        r.venue_short,
                        r.doi,
                        r.arxiv_id,
                        r.resolved_document_id,
                        ref_simhash as i64,
                        r.abstract_text,
                        r.global_citations,
                    ],
                )?;
            }
        }

        tx.commit()?;
        Ok(())
    }

    /// Fetches all documents from SQLite with their authors, files, and references.
    pub fn get_all_documents(&self) -> Result<Vec<Document>, DbError> {
        let conn = self.conn.lock().unwrap();
        let mut stmt = conn.prepare(
            "SELECT id, file_path, file_name, title, has_et_al, publication_date, year, venue, venue_short, publisher,
                    doi, arxiv_id, journal, volume, pages, abstract_text, fulltext_content,
                    fulltext_format, tags, file_size_bytes, duplicate_paths, simhash, processing_status,
                    pdftotext_content, tex_content, decompiled_content, document_type, isbn, created_at
             FROM documents
             ORDER BY title ASC",
        )?;

        let rows = stmt.query_map([], |row| {
            let fulltext_fmt_str: String = row.get(17)?;
            let tags_json: Option<String> = row.get(18)?;
            let dup_json: Option<String> = row.get(20)?;
            let simhash_raw: Option<i64> = row.get(21)?;
            let proc_status_str: Option<String> = row.get(22).ok();
            let doc_type_str: Option<String> = row.get(26).ok();

            let fulltext_format = match fulltext_fmt_str.as_str() {
                "Tex" => FulltextFormat::Tex,
                "Decompiled" => FulltextFormat::Decompiled,
                "Txt" => FulltextFormat::Txt,
                _ => FulltextFormat::None,
            };

            let tags: Vec<String> = tags_json
                .and_then(|s| serde_json::from_str(&s).ok())
                .unwrap_or_default();
            let duplicate_paths: Vec<PathBuf> = dup_json
                .and_then(|s| serde_json::from_str(&s).ok())
                .unwrap_or_default();
            let file_size: i64 = row.get(19)?;
            let processing_status = proc_status_str
                .as_deref()
                .map(ProcessingStatus::from)
                .unwrap_or(ProcessingStatus::Unprocessed);
            let document_type = doc_type_str
                .as_deref()
                .map(DocumentType::from)
                .unwrap_or(DocumentType::Document);

            Ok(Document {
                id: row.get(0)?,
                file_path: PathBuf::from(row.get::<_, String>(1)?),
                file_name: row.get(2)?,
                title: row.get(3)?,
                has_et_al: row.get::<_, i32>(4)? != 0,
                publication_date: row.get(5)?,
                year: row.get(6)?,
                venue: row.get(7)?,
                venue_short: row.get(8)?,
                publisher: row.get(9)?,
                doi: row.get(10)?,
                arxiv_id: row.get(11)?,
                isbn: row.get(27)?,
                journal: row.get(12)?,
                volume: row.get(13)?,
                pages: row.get(14)?,
                abstract_text: row.get(15)?,
                text_content: None,
                fulltext_content: row.get(16)?,
                fulltext_format,
                pdftotext_content: row.get(23)?,
                tex_content: row.get(24)?,
                decompiled_content: row.get(25)?,
                authors: Vec::new(),
                author_keywords: Vec::new(),
                references: Vec::new(),
                files: Vec::new(),
                tags,
                file_size_bytes: file_size as u64,
                duplicate_paths,
                simhash: simhash_raw.map(|h| h as u64),
                processing_status,
                document_type,
                created_at: row.get(28)?,
            })
        })?;

        let mut docs = Vec::new();
        for r in rows {
            docs.push(r?);
        }

        // Attach authors, keywords, files, references for each doc
        for doc in &mut docs {
            doc.authors = self.fetch_authors_for_doc(&conn, &doc.id)?;
            doc.author_keywords = self.fetch_keywords_for_doc(&conn, &doc.id)?;
            doc.files = self.fetch_files_for_doc(&conn, &doc.id)?;
            doc.references = self.fetch_references_for_doc(&conn, &doc.id)?;
        }

        Ok(docs)
    }

    /// Fetches a single document by ID.
    pub fn get_document(&self, id: &str) -> Result<Option<Document>, DbError> {
        let conn = self.conn.lock().unwrap();
        let mut stmt = conn.prepare(
            "SELECT id, file_path, file_name, title, has_et_al, publication_date, year, venue, venue_short, publisher,
                    doi, arxiv_id, journal, volume, pages, abstract_text, fulltext_content,
                    fulltext_format, tags, file_size_bytes, duplicate_paths, simhash, processing_status,
                    pdftotext_content, tex_content, decompiled_content, document_type, isbn, created_at
             FROM documents WHERE id = ?1",
        )?;

        let doc_opt = stmt
            .query_row(params![id], |row| {
                let fulltext_fmt_str: String = row.get(17)?;
                let tags_json: Option<String> = row.get(18)?;
                let dup_json: Option<String> = row.get(20)?;
                let simhash_raw: Option<i64> = row.get(21)?;
                let proc_status_str: Option<String> = row.get(22).ok();
                let doc_type_str: Option<String> = row.get(26).ok();

                let fulltext_format = match fulltext_fmt_str.as_str() {
                    "Tex" => FulltextFormat::Tex,
                    "Decompiled" => FulltextFormat::Decompiled,
                    "Txt" => FulltextFormat::Txt,
                    _ => FulltextFormat::None,
                };

                let tags: Vec<String> = tags_json
                    .and_then(|s| serde_json::from_str(&s).ok())
                    .unwrap_or_default();
                let duplicate_paths: Vec<PathBuf> = dup_json
                    .and_then(|s| serde_json::from_str(&s).ok())
                    .unwrap_or_default();
                let file_size: i64 = row.get(19)?;
                let processing_status = proc_status_str
                    .as_deref()
                    .map(ProcessingStatus::from)
                    .unwrap_or(ProcessingStatus::Unprocessed);
                let document_type = doc_type_str
                    .as_deref()
                    .map(DocumentType::from)
                    .unwrap_or(DocumentType::Document);

                Ok(Document {
                    id: row.get(0)?,
                    file_path: PathBuf::from(row.get::<_, String>(1)?),
                    file_name: row.get(2)?,
                    title: row.get(3)?,
                    has_et_al: row.get::<_, i32>(4)? != 0,
                    publication_date: row.get(5)?,
                    year: row.get(6)?,
                    venue: row.get(7)?,
                    venue_short: row.get(8)?,
                    publisher: row.get(9)?,
                    doi: row.get(10)?,
                    arxiv_id: row.get(11)?,
                    isbn: row.get(27)?,
                    journal: row.get(12)?,
                    volume: row.get(13)?,
                    pages: row.get(14)?,
                    abstract_text: row.get(15)?,
                    text_content: None,
                    fulltext_content: row.get(16)?,
                    fulltext_format,
                    pdftotext_content: row.get(23)?,
                    tex_content: row.get(24)?,
                    decompiled_content: row.get(25)?,
                    authors: Vec::new(),
                    author_keywords: Vec::new(),
                    references: Vec::new(),
                    files: Vec::new(),
                    tags,
                    file_size_bytes: file_size as u64,
                    duplicate_paths,
                    simhash: simhash_raw.map(|h| h as u64),
                    processing_status,
                    document_type,
                    created_at: row.get(28)?,
                })
            })
            .optional()?;

        if let Some(mut doc) = doc_opt {
            doc.authors = self.fetch_authors_for_doc(&conn, &doc.id)?;
            doc.author_keywords = self.fetch_keywords_for_doc(&conn, &doc.id)?;
            doc.files = self.fetch_files_for_doc(&conn, &doc.id)?;
            doc.references = self.fetch_references_for_doc(&conn, &doc.id)?;
            Ok(Some(doc))
        } else {
            Ok(None)
        }
    }

    /// Lightweight check for `ingest`: returns `Some(true)` if `id` (or `file_path` / `duplicate_paths` / `document_files`)
    /// already exists in `documents` and has completed Stage 1 local ingestion,
    /// avoiding loading fulltext blobs, keywords, files, and references.
    pub fn has_ingested_metadata_at_path(
        &self,
        id: &str,
        file_path: &std::path::Path,
    ) -> Result<Option<bool>, DbError> {
        fn eval_row(
            file_path: &std::path::Path,
            stored_path: String,
            tags_json: Option<String>,
            dup_json: Option<String>,
            proc_status_str: Option<String>,
            has_pdftotext: bool,
        ) -> Option<bool> {
            let duplicate_paths: Vec<PathBuf> = dup_json
                .and_then(|s| serde_json::from_str(&s).ok())
                .unwrap_or_default();
            let path_recorded = PathBuf::from(stored_path) == file_path
                || duplicate_paths.iter().any(|p| p == file_path);
            if !path_recorded {
                return Some(false);
            }

            let mut doc = Document::default();
            doc.tags = tags_json
                .and_then(|s| serde_json::from_str(&s).ok())
                .unwrap_or_default();
            doc.processing_status = proc_status_str
                .as_deref()
                .map(ProcessingStatus::from)
                .unwrap_or(ProcessingStatus::Unprocessed);
            doc.pdftotext_content = if has_pdftotext {
                Some(String::new())
            } else {
                None
            };
            Some(doc.is_locally_ingested())
        }

        let conn = self.conn.lock().unwrap();
        let row_opt = conn
            .query_row(
                "SELECT file_path, tags, duplicate_paths, processing_status,
                        pdftotext_content IS NOT NULL
                 FROM documents WHERE id = ?1",
                params![id],
                |row| {
                    Ok((
                        row.get::<_, String>(0)?,
                        row.get::<_, Option<String>>(1)?,
                        row.get::<_, Option<String>>(2)?,
                        row.get::<_, Option<String>>(3).ok().flatten(),
                        row.get::<_, bool>(4)?,
                    ))
                },
            )
            .optional()?;

        if let Some((stored_path, tags_json, dup_json, proc_status_str, has_pdftotext)) = row_opt {
            return Ok(eval_row(
                file_path,
                stored_path,
                tags_json,
                dup_json,
                proc_status_str,
                has_pdftotext,
            ));
        }

        // Fallback lookup for duplicate copies recorded in another document's duplicate_paths
        let file_path_str = file_path.to_string_lossy().to_string();
        let dup_like = format!("%{file_path_str}%");
        let mut stmt = conn.prepare(
            "SELECT file_path, tags, duplicate_paths, processing_status,
                    pdftotext_content IS NOT NULL
             FROM documents
             WHERE file_path = ?1 OR duplicate_paths LIKE ?2",
        )?;
        let rows = stmt.query_map(params![file_path_str, dup_like], |row| {
            Ok((
                row.get::<_, String>(0)?,
                row.get::<_, Option<String>>(1)?,
                row.get::<_, Option<String>>(2)?,
                row.get::<_, Option<String>>(3).ok().flatten(),
                row.get::<_, bool>(4)?,
            ))
        })?;

        let mut found_path_match = false;
        for row in rows {
            let (stored_path, tags_json, dup_json, proc_status_str, has_pdftotext) = row?;
            let duplicate_paths: Vec<PathBuf> = dup_json
                .as_deref()
                .and_then(|s| serde_json::from_str(s).ok())
                .unwrap_or_default();
            let path_recorded = PathBuf::from(&stored_path) == file_path
                || duplicate_paths.iter().any(|p| p == file_path);
            if path_recorded {
                found_path_match = true;
                if eval_row(
                    file_path,
                    stored_path,
                    tags_json,
                    dup_json,
                    proc_status_str,
                    has_pdftotext,
                ) == Some(true)
                {
                    return Ok(Some(true));
                }
            }
        }

        if found_path_match {
            return Ok(Some(false));
        }

        // Also check document_files for non-main attached versions (e.g. Journal / Preprint / Supplementary)
        let df_row = conn
            .query_row(
                "SELECT d.file_path, d.tags, d.duplicate_paths, d.processing_status,
                        d.pdftotext_content IS NOT NULL
                 FROM documents d
                 JOIN document_files df ON df.document_id = d.id
                 WHERE df.file_path = ?1
                 LIMIT 1",
                params![file_path_str],
                |row| {
                    Ok((
                        row.get::<_, String>(0)?,
                        row.get::<_, Option<String>>(1)?,
                        row.get::<_, Option<String>>(2)?,
                        row.get::<_, Option<String>>(3).ok().flatten(),
                        row.get::<_, bool>(4)?,
                    ))
                },
            )
            .optional()?;

        if let Some((_stored_path, tags_json, _dup_json, proc_status_str, has_pdftotext)) = df_row {
            let mut doc = Document::default();
            doc.tags = tags_json
                .and_then(|s| serde_json::from_str(&s).ok())
                .unwrap_or_default();
            doc.processing_status = proc_status_str
                .as_deref()
                .map(ProcessingStatus::from)
                .unwrap_or(ProcessingStatus::Unprocessed);
            doc.pdftotext_content = if has_pdftotext {
                Some(String::new())
            } else {
                None
            };
            return Ok(Some(doc.is_locally_ingested()));
        }

        Ok(None)
    }

    fn map_document_row(row: &rusqlite::Row<'_>) -> rusqlite::Result<Document> {
        let fulltext_fmt_str: String = row.get(17)?;
        let tags_json: Option<String> = row.get(18)?;
        let dup_json: Option<String> = row.get(20)?;
        let simhash_raw: Option<i64> = row.get(21)?;
        let proc_status_str: Option<String> = row.get(22).ok();
        let doc_type_str: Option<String> = row.get(26).ok();

        let fulltext_format = match fulltext_fmt_str.as_str() {
            "Tex" => FulltextFormat::Tex,
            "Decompiled" => FulltextFormat::Decompiled,
            "Txt" => FulltextFormat::Txt,
            _ => FulltextFormat::None,
        };

        let tags: Vec<String> = tags_json
            .and_then(|s| serde_json::from_str(&s).ok())
            .unwrap_or_default();
        let duplicate_paths: Vec<PathBuf> = dup_json
            .and_then(|s| serde_json::from_str(&s).ok())
            .unwrap_or_default();
        let file_size: i64 = row.get(19)?;
        let processing_status = proc_status_str
            .as_deref()
            .map(ProcessingStatus::from)
            .unwrap_or(ProcessingStatus::Unprocessed);
        let document_type = doc_type_str
            .as_deref()
            .map(DocumentType::from)
            .unwrap_or(DocumentType::Document);

        Ok(Document {
            id: row.get(0)?,
            file_path: PathBuf::from(row.get::<_, String>(1)?),
            file_name: row.get(2)?,
            title: row.get(3)?,
            has_et_al: row.get::<_, i32>(4)? != 0,
            publication_date: row.get(5)?,
            year: row.get(6)?,
            venue: row.get(7)?,
            venue_short: row.get(8)?,
            publisher: row.get(9)?,
            doi: row.get(10)?,
            arxiv_id: row.get(11)?,
            isbn: row.get(27)?,
            journal: row.get(12)?,
            volume: row.get(13)?,
            pages: row.get(14)?,
            abstract_text: row.get(15)?,
            text_content: None,
            fulltext_content: row.get(16)?,
            fulltext_format,
            pdftotext_content: row.get(23)?,
            tex_content: row.get(24)?,
            decompiled_content: row.get(25)?,
            authors: Vec::new(),
            author_keywords: Vec::new(),
            references: Vec::new(),
            files: Vec::new(),
            tags,
            file_size_bytes: file_size as u64,
            duplicate_paths,
            simhash: simhash_raw.map(|h| h as u64),
            processing_status,
            document_type,
            created_at: row.get(28)?,
        })
    }

    /// Fetches all documents with matching DOI (normalized).
    pub fn get_documents_by_doi(&self, doi: &str) -> Result<Vec<Document>, DbError> {
        let clean = crate::model::normalize_doi(doi);
        if clean.is_empty() {
            return Ok(Vec::new());
        }
        let conn = self.conn.lock().unwrap();
        let mut stmt = conn.prepare(
            "SELECT id, file_path, file_name, title, has_et_al, publication_date, year, venue, venue_short, publisher,
                    doi, arxiv_id, journal, volume, pages, abstract_text, fulltext_content,
                    fulltext_format, tags, file_size_bytes, duplicate_paths, simhash, processing_status,
                    pdftotext_content, tex_content, decompiled_content, document_type, isbn, created_at
             FROM documents
             WHERE doi IS NOT NULL AND (
                LOWER(doi) = LOWER(?1) OR
                LOWER(REPLACE(REPLACE(REPLACE(doi, 'https://doi.org/', ''), 'http://dx.doi.org/', ''), 'https://dx.doi.org/', '')) = ?1
             )",
        )?;
        let rows = stmt.query_map(params![clean], Self::map_document_row)?;
        let mut docs = Vec::new();
        for r in rows {
            docs.push(r?);
        }
        for doc in &mut docs {
            doc.authors = self.fetch_authors_for_doc(&conn, &doc.id)?;
            doc.author_keywords = self.fetch_keywords_for_doc(&conn, &doc.id)?;
            doc.files = self.fetch_files_for_doc(&conn, &doc.id)?;
            doc.references = self.fetch_references_for_doc(&conn, &doc.id)?;
        }
        Ok(docs)
    }

    /// Fetches all documents with matching arXiv ID (normalized base ID).
    pub fn get_documents_by_arxiv(&self, arxiv_id: &str) -> Result<Vec<Document>, DbError> {
        let clean = crate::model::normalize_arxiv_id(arxiv_id);
        if clean.is_empty() {
            return Ok(Vec::new());
        }
        let like_pat = format!("%{}%", clean);
        let conn = self.conn.lock().unwrap();
        let mut stmt = conn.prepare(
            "SELECT id, file_path, file_name, title, has_et_al, publication_date, year, venue, venue_short, publisher,
                    doi, arxiv_id, journal, volume, pages, abstract_text, fulltext_content,
                    fulltext_format, tags, file_size_bytes, duplicate_paths, simhash, processing_status,
                    pdftotext_content, tex_content, decompiled_content, document_type, isbn, created_at
             FROM documents
             WHERE arxiv_id IS NOT NULL AND (
                LOWER(arxiv_id) = LOWER(?1) OR
                LOWER(arxiv_id) LIKE ?2
             )",
        )?;
        let rows = stmt.query_map(params![clean, like_pat], Self::map_document_row)?;
        let mut docs = Vec::new();
        for r in rows {
            docs.push(r?);
        }
        for doc in &mut docs {
            doc.authors = self.fetch_authors_for_doc(&conn, &doc.id)?;
            doc.author_keywords = self.fetch_keywords_for_doc(&conn, &doc.id)?;
            doc.files = self.fetch_files_for_doc(&conn, &doc.id)?;
            doc.references = self.fetch_references_for_doc(&conn, &doc.id)?;
        }
        Ok(docs)
    }

    /// Fetches all documents with matching ISBN (normalized to ISBN-13).
    pub fn get_documents_by_isbn(&self, isbn: &str) -> Result<Vec<Document>, DbError> {
        let Some(clean) = crate::isbn::normalize_isbn(isbn) else {
            return Ok(Vec::new());
        };
        let conn = self.conn.lock().unwrap();
        let mut stmt = conn.prepare(
            "SELECT id, file_path, file_name, title, has_et_al, publication_date, year, venue, venue_short, publisher,
                    doi, arxiv_id, journal, volume, pages, abstract_text, fulltext_content,
                    fulltext_format, tags, file_size_bytes, duplicate_paths, simhash, processing_status,
                    pdftotext_content, tex_content, decompiled_content, document_type, isbn, created_at
             FROM documents
             WHERE isbn IS NOT NULL AND (
                isbn = ?1 OR REPLACE(REPLACE(isbn, '-', ''), ' ', '') = ?1
             )",
        )?;
        let rows = stmt.query_map(params![clean], Self::map_document_row)?;
        let mut docs = Vec::new();
        for r in rows {
            docs.push(r?);
        }
        for doc in &mut docs {
            doc.authors = self.fetch_authors_for_doc(&conn, &doc.id)?;
            doc.author_keywords = self.fetch_keywords_for_doc(&conn, &doc.id)?;
            doc.files = self.fetch_files_for_doc(&conn, &doc.id)?;
            doc.references = self.fetch_references_for_doc(&conn, &doc.id)?;
        }
        Ok(docs)
    }

    /// Fetches documents within a publication year range [start_year, end_year].
    pub fn get_documents_by_year_range(
        &self,
        start_year: i32,
        end_year: i32,
    ) -> Result<Vec<Document>, DbError> {
        let conn = self.conn.lock().unwrap();
        let mut stmt = conn.prepare(
            "SELECT id, file_path, file_name, title, has_et_al, publication_date, year, venue, venue_short, publisher,
                    doi, arxiv_id, journal, volume, pages, abstract_text, fulltext_content,
                    fulltext_format, tags, file_size_bytes, duplicate_paths, simhash, processing_status,
                    pdftotext_content, tex_content, decompiled_content, document_type, isbn, created_at
             FROM documents
             WHERE year BETWEEN ?1 AND ?2",
        )?;
        let rows = stmt.query_map(params![start_year, end_year], Self::map_document_row)?;
        let mut docs = Vec::new();
        for r in rows {
            docs.push(r?);
        }
        for doc in &mut docs {
            doc.authors = self.fetch_authors_for_doc(&conn, &doc.id)?;
            doc.author_keywords = self.fetch_keywords_for_doc(&conn, &doc.id)?;
            doc.files = self.fetch_files_for_doc(&conn, &doc.id)?;
            doc.references = self.fetch_references_for_doc(&conn, &doc.id)?;
        }
        Ok(docs)
    }

    /// Authoritatively finds if an existing document in the database represents the exact same article
    /// as the given document, relying on DOI, arXiv ID, or title + venue + year + authors equivalence,
    /// rather than brittle filesystem filenames.
    pub fn find_same_article(&self, doc: &Document) -> Result<Option<Document>, DbError> {
        // 1. Direct path/hash lookup first
        if let Ok(Some(existing)) = self.get_document(&doc.id) {
            return Ok(Some(existing));
        }

        // 2. Lookup by normalized DOI if present
        if let Some(doi) = &doc.doi {
            let clean = crate::model::normalize_doi(doi);
            if !clean.is_empty() {
                let candidates = self.get_documents_by_doi(&clean)?;
                for candidate in candidates {
                    if candidate.is_same_article(doc) {
                        return Ok(Some(candidate));
                    }
                }
            }
        }

        // 3. Lookup by arXiv ID if present
        if let Some(arxiv) = &doc.arxiv_id {
            let clean = crate::model::normalize_arxiv_id(arxiv);
            if !clean.is_empty() {
                let candidates = self.get_documents_by_arxiv(&clean)?;
                for candidate in candidates {
                    if candidate.is_same_article(doc) {
                        return Ok(Some(candidate));
                    }
                }
            }
        }

        // 3b. Lookup by normalized ISBN if present
        if let Some(isbn) = &doc.isbn {
            if let Some(clean) = crate::isbn::normalize_isbn(isbn) {
                let candidates = self.get_documents_by_isbn(&clean)?;
                for candidate in candidates {
                    if candidate.is_same_article(doc) {
                        return Ok(Some(candidate));
                    }
                }
            }
        }

        // 4. Candidate lookup by year window (y-1 ..= y+1)
        if let Some(y) = doc.year {
            let candidates = self.get_documents_by_year_range(y - 1, y + 1)?;
            for candidate in candidates {
                if candidate.is_same_article(doc) {
                    return Ok(Some(candidate));
                }
            }
        }

        // 5. Fallback scan across all documents
        let all_docs = self.get_all_documents()?;
        for candidate in all_docs {
            if candidate.is_same_article(doc) {
                return Ok(Some(candidate));
            }
        }

        Ok(None)
    }

    /// Count total documents in DB
    pub fn count_documents(&self) -> Result<usize, DbError> {
        let conn = self.conn.lock().unwrap();
        let count: i64 = conn.query_row("SELECT COUNT(*) FROM documents", [], |r| r.get(0))?;
        Ok(count as usize)
    }

    /// Resolves reference graph edges against local library documents
    /// using matching DOI, arXiv ID, and 64-bit SimHash Hamming distance.
    pub fn resolve_reference_edges(&self) -> Result<usize, DbError> {
        let mut conn = self.conn.lock().unwrap();
        let tx = conn.transaction_with_behavior(rusqlite::TransactionBehavior::Immediate)?;

        // 1. Link references by matching DOI
        let resolved_by_doi = tx.execute(
            "UPDATE references_graph
             SET resolved_document_id = (SELECT id FROM documents WHERE LOWER(documents.doi) = LOWER(references_graph.doi))
             WHERE resolved_document_id IS NULL AND doi IS NOT NULL AND EXISTS (
                 SELECT 1 FROM documents WHERE LOWER(documents.doi) = LOWER(references_graph.doi)
             )",
            [],
        )?;

        // 2. Link references by matching canonical version-stripped arXiv ID
        //    (from either `arxiv_id` or DataCite `10.48550/arxiv.<id>` DOIs).
        let mut arxiv_matches = Vec::new();
        {
            let mut doc_map = std::collections::HashMap::<String, String>::new();
            let mut doc_stmt = tx.prepare(
                "SELECT id, arxiv_id, doi FROM documents WHERE arxiv_id IS NOT NULL OR doi IS NOT NULL",
            )?;
            let doc_rows = doc_stmt.query_map([], |row| {
                let id: String = row.get(0)?;
                let arxiv_id: Option<String> = row.get(1)?;
                let doi: Option<String> = row.get(2)?;
                Ok((id, arxiv_id, doi))
            })?;
            for row in doc_rows.flatten() {
                if let Some(base) = canonical_arxiv_base_id(row.1.as_deref(), row.2.as_deref()) {
                    doc_map.entry(base).or_insert(row.0);
                }
            }
            if !doc_map.is_empty() {
                let mut ref_stmt = tx.prepare(
                    "SELECT id, source_document_id, arxiv_id, doi FROM references_graph
                     WHERE resolved_document_id IS NULL AND (arxiv_id IS NOT NULL OR doi IS NOT NULL)",
                )?;
                let ref_rows = ref_stmt.query_map([], |row| {
                    let id: String = row.get(0)?;
                    let src_id: String = row.get(1)?;
                    let arxiv_id: Option<String> = row.get(2)?;
                    let doi: Option<String> = row.get(3)?;
                    Ok((id, src_id, arxiv_id, doi))
                })?;
                for row in ref_rows.flatten() {
                    if let Some(base) = canonical_arxiv_base_id(row.2.as_deref(), row.3.as_deref())
                    {
                        if let Some(target_id) = doc_map.get(&base) {
                            if target_id != &row.1 {
                                arxiv_matches.push((row.0, target_id.clone()));
                            }
                        }
                    }
                }
            }
        }
        let mut resolved_by_arxiv = 0;
        for (ref_id, target_doc_id) in arxiv_matches {
            resolved_by_arxiv += tx.execute(
                "UPDATE references_graph SET resolved_document_id = ?1 WHERE id = ?2 AND resolved_document_id IS NULL",
                params![target_doc_id, ref_id],
            )?;
        }

        // 3. Link references by 64-bit SimHash Hamming distance <= 5
        let mut simhash_matches = Vec::new();
        {
            let mut ref_stmt = tx.prepare(
                "SELECT id, simhash FROM references_graph WHERE resolved_document_id IS NULL AND simhash IS NOT NULL"
            )?;
            let unresolved_refs: Vec<(String, u64)> = ref_stmt
                .query_map([], |row| {
                    let id: String = row.get(0)?;
                    let hash_i64: i64 = row.get(1)?;
                    Ok((id, hash_i64 as u64))
                })?
                .filter_map(|r| r.ok())
                .collect();

            let mut doc_stmt =
                tx.prepare("SELECT id, simhash FROM documents WHERE simhash IS NOT NULL")?;
            let docs: Vec<(String, u64)> = doc_stmt
                .query_map([], |row| {
                    let id: String = row.get(0)?;
                    let hash_i64: i64 = row.get(1)?;
                    Ok((id, hash_i64 as u64))
                })?
                .filter_map(|r| r.ok())
                .collect();

            const MAX_HAMMING_DISTANCE: u32 = 5;
            for (ref_id, ref_hash) in &unresolved_refs {
                let mut best_doc = None;
                let mut min_dist = MAX_HAMMING_DISTANCE + 1;
                for (doc_id, doc_hash) in &docs {
                    let dist = crate::simhash::hamming_distance(*ref_hash, *doc_hash);
                    if dist < min_dist {
                        min_dist = dist;
                        best_doc = Some(doc_id.clone());
                    }
                }
                if let Some(target_id) = best_doc {
                    simhash_matches.push((ref_id.clone(), target_id));
                }
            }
        }

        let mut resolved_by_simhash = 0;
        for (ref_id, target_doc_id) in simhash_matches {
            resolved_by_simhash += tx.execute(
                "UPDATE references_graph SET resolved_document_id = ?1 WHERE id = ?2 AND resolved_document_id IS NULL",
                params![target_doc_id, ref_id],
            )?;
        }

        tx.commit()?;
        Ok(resolved_by_doi + resolved_by_arxiv + resolved_by_simhash)
    }

    /// Resolves both outgoing and incoming reference graph edges for a single document
    /// against local library documents using matching DOI, arXiv ID, and 64-bit SimHash
    /// Hamming distance.
    pub fn resolve_reference_edges_for_doc(&self, doc_id: &str) -> Result<usize, DbError> {
        let mut conn = self.conn.lock().unwrap();
        let tx = conn.transaction_with_behavior(rusqlite::TransactionBehavior::Immediate)?;

        // --- Outgoing edges (from `doc_id` to other library documents) ---

        // 1. Link references by matching DOI
        let resolved_by_doi = tx.execute(
            "UPDATE references_graph
             SET resolved_document_id = (SELECT id FROM documents WHERE LOWER(documents.doi) = LOWER(references_graph.doi))
             WHERE source_document_id = ?1 AND resolved_document_id IS NULL AND doi IS NOT NULL AND EXISTS (
                 SELECT 1 FROM documents WHERE LOWER(documents.doi) = LOWER(references_graph.doi)
             )",
            params![doc_id],
        )?;

        // 2. Link references by matching canonical version-stripped arXiv ID
        //    (from either `arxiv_id` or DataCite `10.48550/arxiv.<id>` DOIs).
        let mut arxiv_matches = Vec::new();
        {
            let mut doc_map = std::collections::HashMap::<String, String>::new();
            let mut doc_stmt = tx.prepare(
                "SELECT id, arxiv_id, doi FROM documents WHERE arxiv_id IS NOT NULL OR doi IS NOT NULL",
            )?;
            let doc_rows = doc_stmt.query_map([], |row| {
                let id: String = row.get(0)?;
                let arxiv_id: Option<String> = row.get(1)?;
                let doi: Option<String> = row.get(2)?;
                Ok((id, arxiv_id, doi))
            })?;
            for row in doc_rows.flatten() {
                if row.0 == doc_id {
                    continue;
                }
                if let Some(base) = canonical_arxiv_base_id(row.1.as_deref(), row.2.as_deref()) {
                    doc_map.entry(base).or_insert(row.0);
                }
            }
            if !doc_map.is_empty() {
                let mut ref_stmt = tx.prepare(
                    "SELECT id, arxiv_id, doi FROM references_graph
                     WHERE source_document_id = ?1 AND resolved_document_id IS NULL
                       AND (arxiv_id IS NOT NULL OR doi IS NOT NULL)",
                )?;
                let ref_rows = ref_stmt.query_map(params![doc_id], |row| {
                    let id: String = row.get(0)?;
                    let arxiv_id: Option<String> = row.get(1)?;
                    let doi: Option<String> = row.get(2)?;
                    Ok((id, arxiv_id, doi))
                })?;
                for row in ref_rows.flatten() {
                    if let Some(base) = canonical_arxiv_base_id(row.1.as_deref(), row.2.as_deref())
                    {
                        if let Some(target_id) = doc_map.get(&base) {
                            arxiv_matches.push((row.0, target_id.clone()));
                        }
                    }
                }
            }
        }
        let mut resolved_by_arxiv = 0;
        for (ref_id, target_doc_id) in arxiv_matches {
            resolved_by_arxiv += tx.execute(
                "UPDATE references_graph SET resolved_document_id = ?1 WHERE id = ?2 AND resolved_document_id IS NULL",
                params![target_doc_id, ref_id],
            )?;
        }

        // 3. Link references by 64-bit SimHash Hamming distance <= 5
        let mut simhash_matches = Vec::new();
        {
            let mut ref_stmt = tx.prepare(
                "SELECT id, simhash FROM references_graph WHERE source_document_id = ?1 AND resolved_document_id IS NULL AND simhash IS NOT NULL"
            )?;
            let unresolved_refs: Vec<(String, u64)> = ref_stmt
                .query_map(params![doc_id], |row| {
                    let id: String = row.get(0)?;
                    let hash_i64: i64 = row.get(1)?;
                    Ok((id, hash_i64 as u64))
                })?
                .filter_map(|r| r.ok())
                .collect();

            if !unresolved_refs.is_empty() {
                let mut doc_stmt =
                    tx.prepare("SELECT id, simhash FROM documents WHERE simhash IS NOT NULL")?;
                let docs: Vec<(String, u64)> = doc_stmt
                    .query_map([], |row| {
                        let id: String = row.get(0)?;
                        let hash_i64: i64 = row.get(1)?;
                        Ok((id, hash_i64 as u64))
                    })?
                    .filter_map(|r| r.ok())
                    .collect();

                const MAX_HAMMING_DISTANCE: u32 = 5;
                for (ref_id, ref_hash) in &unresolved_refs {
                    let mut best_doc = None;
                    let mut min_dist = MAX_HAMMING_DISTANCE + 1;
                    for (target_doc_id, doc_hash) in &docs {
                        if target_doc_id == doc_id {
                            continue;
                        }
                        let dist = crate::simhash::hamming_distance(*ref_hash, *doc_hash);
                        if dist < min_dist {
                            min_dist = dist;
                            best_doc = Some(target_doc_id.clone());
                        }
                    }
                    if let Some(target_id) = best_doc {
                        simhash_matches.push((ref_id.clone(), target_id));
                    }
                }
            }
        }

        let mut resolved_by_simhash = 0;
        for (ref_id, target_doc_id) in simhash_matches {
            resolved_by_simhash += tx.execute(
                "UPDATE references_graph SET resolved_document_id = ?1 WHERE id = ?2 AND resolved_document_id IS NULL",
                params![target_doc_id, ref_id],
            )?;
        }

        // --- Incoming edges (from already-ingested papers that cite `doc_id`) ---

        let mut incoming_resolved = 0usize;
        let doc_keys: Option<(Option<String>, Option<String>, Option<i64>)> = tx
            .query_row(
                "SELECT doi, arxiv_id, simhash FROM documents WHERE id = ?1",
                params![doc_id],
                |row| Ok((row.get(0)?, row.get(1)?, row.get(2)?)),
            )
            .ok();

        if let Some((doc_doi, doc_arxiv, doc_simhash)) = doc_keys {
            if let Some(doi) = doc_doi.as_deref().map(str::trim).filter(|s| !s.is_empty()) {
                incoming_resolved += tx.execute(
                    "UPDATE references_graph
                     SET resolved_document_id = ?1
                     WHERE source_document_id != ?1
                       AND resolved_document_id IS NULL
                       AND doi IS NOT NULL
                       AND LOWER(doi) = LOWER(?2)",
                    params![doc_id, doi],
                )?;
            }
            if let Some(base) = canonical_arxiv_base_id(doc_arxiv.as_deref(), doc_doi.as_deref()) {
                let mut incoming_arxiv_ids = Vec::new();
                {
                    let mut stmt = tx.prepare(
                        "SELECT id, arxiv_id, doi FROM references_graph
                         WHERE source_document_id != ?1
                           AND resolved_document_id IS NULL
                           AND (arxiv_id IS NOT NULL OR doi IS NOT NULL)",
                    )?;
                    let rows = stmt.query_map(params![doc_id], |row| {
                        let id: String = row.get(0)?;
                        let ref_arxiv: Option<String> = row.get(1)?;
                        let ref_doi: Option<String> = row.get(2)?;
                        Ok((id, ref_arxiv, ref_doi))
                    })?;
                    for row in rows.flatten() {
                        if canonical_arxiv_base_id(row.1.as_deref(), row.2.as_deref()).as_deref()
                            == Some(base.as_str())
                        {
                            incoming_arxiv_ids.push(row.0);
                        }
                    }
                }
                for ref_id in incoming_arxiv_ids {
                    incoming_resolved += tx.execute(
                        "UPDATE references_graph SET resolved_document_id = ?1 WHERE id = ?2 AND resolved_document_id IS NULL",
                        params![doc_id, ref_id],
                    )?;
                }
            }
            if let Some(hash_i64) = doc_simhash {
                let target_hash = hash_i64 as u64;
                let mut incoming_simhash_ids = Vec::new();
                {
                    let mut stmt = tx.prepare(
                        "SELECT id, simhash FROM references_graph
                         WHERE source_document_id != ?1
                           AND resolved_document_id IS NULL
                           AND simhash IS NOT NULL",
                    )?;
                    let rows = stmt.query_map(params![doc_id], |row| {
                        let id: String = row.get(0)?;
                        let ref_hash: i64 = row.get(1)?;
                        Ok((id, ref_hash as u64))
                    })?;
                    const MAX_HAMMING_DISTANCE: u32 = 5;
                    for row in rows.flatten() {
                        if crate::simhash::hamming_distance(row.1, target_hash)
                            <= MAX_HAMMING_DISTANCE
                        {
                            incoming_simhash_ids.push(row.0);
                        }
                    }
                }
                for ref_id in incoming_simhash_ids {
                    incoming_resolved += tx.execute(
                        "UPDATE references_graph
                         SET resolved_document_id = ?1
                         WHERE id = ?2 AND resolved_document_id IS NULL",
                        params![doc_id, ref_id],
                    )?;
                }
            }
        }

        tx.commit()?;
        Ok(resolved_by_doi + resolved_by_arxiv + resolved_by_simhash + incoming_resolved)
    }

    /// Reparses references in `references_graph` that have unstructured `raw_citation`
    /// but incomplete/raw metadata (e.g. empty authors_json or title equals raw_citation),
    /// updates their structured metadata (title, authors_json, year, venue, doi, arxiv_id, simhash),
    /// and resolves newly matchable edges.
    pub fn reparse_unstructured_references(&self) -> Result<usize, DbError> {
        let mut conn = self.conn.lock().unwrap();
        let tx = conn.transaction_with_behavior(rusqlite::TransactionBehavior::Immediate)?;

        let candidates: Vec<(
            String,
            String,
            String,
            Option<String>,
            Option<String>,
            Option<i32>,
            Option<String>,
            Option<String>,
            Option<String>,
        )> = {
            let mut stmt = tx.prepare(
                "SELECT id, source_document_id, raw_citation, title, authors_json, year, venue, doi, arxiv_id
                 FROM references_graph
                 WHERE raw_citation IS NOT NULL AND TRIM(raw_citation) != ''
                   AND (authors_json IS NULL OR authors_json = '[]' OR title IS NULL OR title = '' OR title = raw_citation)",
            )?;

            let rows = stmt
                .query_map([], |row| {
                    Ok((
                        row.get(0)?,
                        row.get(1)?,
                        row.get(2)?,
                        row.get(3)?,
                        row.get(4)?,
                        row.get(5)?,
                        row.get(6)?,
                        row.get(7)?,
                        row.get(8)?,
                    ))
                })?
                .filter_map(|r| r.ok())
                .collect();
            rows
        };

        let mut updated_count = 0;
        for (
            edge_id,
            _doc_id,
            raw_cit,
            cur_title,
            cur_authors_json,
            cur_year,
            cur_venue,
            cur_doi,
            cur_arxiv,
        ) in candidates
        {
            let parsed = crate::citation_parser::parse_citation_string(&raw_cit);

            let new_title = match (cur_title, parsed.title) {
                (Some(ct), Some(pt)) if ct == raw_cit => Some(pt),
                (Some(ct), _) if ct != raw_cit && !ct.trim().is_empty() => Some(ct),
                (_, pt) => pt,
            };

            let cur_has_authors = cur_authors_json
                .as_deref()
                .map(|s| s != "[]" && !s.is_empty())
                .unwrap_or(false);
            let (new_authors, new_authors_json) = if cur_has_authors {
                let parsed_authors: Vec<crate::model::Author> =
                    serde_json::from_str(&cur_authors_json.unwrap()).unwrap_or_default();
                let json =
                    serde_json::to_string(&parsed_authors).unwrap_or_else(|_| "[]".to_string());
                (parsed_authors, json)
            } else {
                let json =
                    serde_json::to_string(&parsed.authors).unwrap_or_else(|_| "[]".to_string());
                (parsed.authors, json)
            };

            let new_year = cur_year.or(parsed.year);
            let new_venue = cur_venue.or(parsed.venue);
            let new_doi = cur_doi.or(parsed.doi);
            let new_arxiv = cur_arxiv.or(parsed.arxiv_id);

            let title_str = new_title.as_deref().unwrap_or(&raw_cit);
            let first_author = new_authors.first().map(|a| a.last_name.as_str());
            let simhash = crate::simhash::compute_paper_simhash(title_str, first_author, new_year);

            tx.execute(
                "UPDATE references_graph
                 SET title = ?1, authors_json = ?2, year = ?3, venue = ?4, doi = ?5, arxiv_id = ?6, simhash = ?7
                 WHERE id = ?8",
                params![
                    new_title,
                    new_authors_json,
                    new_year,
                    new_venue,
                    new_doi,
                    new_arxiv,
                    simhash as i64,
                    edge_id,
                ],
            )?;
            updated_count += 1;
        }

        tx.commit()?;
        drop(conn);

        // Run edge resolution
        let _ = self.resolve_reference_edges();

        Ok(updated_count)
    }

    fn fetch_authors_for_doc(
        &self,
        conn: &Connection,
        doc_id: &str,
    ) -> Result<Vec<Author>, DbError> {
        let mut stmt = conn.prepare(
            "SELECT first_name, last_name FROM document_authors WHERE document_id = ?1 ORDER BY position ASC",
        )?;
        let rows = stmt.query_map(params![doc_id], |row| {
            Ok(Author::new(
                row.get::<_, String>(0)?,
                row.get::<_, String>(1)?,
            ))
        })?;
        let mut authors = Vec::new();
        for a in rows {
            authors.push(a?);
        }
        Ok(authors)
    }

    fn fetch_keywords_for_doc(
        &self,
        conn: &Connection,
        doc_id: &str,
    ) -> Result<Vec<String>, DbError> {
        let mut stmt = conn.prepare(
            "SELECT keyword FROM document_keywords WHERE document_id = ?1 ORDER BY id ASC",
        )?;
        let rows = stmt.query_map(params![doc_id], |row| row.get(0))?;
        let mut keywords = Vec::new();
        for k in rows {
            keywords.push(k?);
        }
        Ok(keywords)
    }

    fn fetch_files_for_doc(
        &self,
        conn: &Connection,
        doc_id: &str,
    ) -> Result<Vec<DocumentFile>, DbError> {
        let mut stmt = conn.prepare(
            "SELECT file_path, role, file_size_bytes FROM document_files WHERE document_id = ?1",
        )?;
        let rows = stmt.query_map(params![doc_id], |row| {
            let role_str: String = row.get(1)?;
            let role = FileRole::from(role_str.as_str());
            let size: i64 = row.get(2)?;
            Ok(DocumentFile {
                path: PathBuf::from(row.get::<_, String>(0)?),
                role,
                file_size_bytes: size as u64,
            })
        })?;
        let mut files = Vec::new();
        for f in rows {
            files.push(f?);
        }
        Ok(files)
    }

    fn fetch_references_for_doc(
        &self,
        conn: &Connection,
        doc_id: &str,
    ) -> Result<Vec<ReferenceNode>, DbError> {
        let mut stmt = conn.prepare(
            "SELECT id, raw_citation, title, authors_json, year, venue, venue_short, doi, arxiv_id, resolved_document_id, simhash, abstract_text, global_citations
             FROM references_graph WHERE source_document_id = ?1",
        )?;
        let rows = stmt.query_map(params![doc_id], |row| {
            let authors_json: Option<String> = row.get(3)?;
            let authors: Vec<Author> = authors_json
                .and_then(|s| serde_json::from_str(&s).ok())
                .unwrap_or_default();
            let simhash_raw: Option<i64> = row.get(10)?;
            Ok(ReferenceNode {
                id: row.get(0)?,
                raw_citation: row.get(1)?,
                title: row.get(2)?,
                authors,
                year: row.get(4)?,
                venue: row.get(5)?,
                venue_short: row.get(6)?,
                doi: row.get(7)?,
                arxiv_id: row.get(8)?,
                resolved_document_id: row.get(9)?,
                simhash: simhash_raw.map(|h| h as u64),
                abstract_text: row.get(11)?,
                global_citations: row.get(12)?,
            })
        })?;
        let mut refs = Vec::new();
        for r in rows {
            refs.push(r?);
        }
        Ok(refs)
    }

    /// Returns all internal citation edges between papers in the library (source_document_id, resolved_document_id).
    pub fn get_all_internal_citation_edges(&self) -> Result<Vec<(String, String)>, DbError> {
        let conn = self.conn.lock().unwrap();
        let mut stmt = conn.prepare(
            "SELECT source_document_id, resolved_document_id
             FROM references_graph
             WHERE resolved_document_id IS NOT NULL",
        )?;
        let rows = stmt.query_map([], |row| {
            Ok((row.get::<_, String>(0)?, row.get::<_, String>(1)?))
        })?;
        let mut edges = Vec::new();
        for r in rows {
            edges.push(r?);
        }
        Ok(edges)
    }

    /// Returns a map of document_id -> in-degree citation count within the library.
    pub fn get_citation_in_degrees(
        &self,
    ) -> Result<std::collections::HashMap<String, usize>, DbError> {
        let conn = self.conn.lock().unwrap();
        let mut stmt = conn.prepare(
            "SELECT resolved_document_id, COUNT(*)
             FROM references_graph
             WHERE resolved_document_id IS NOT NULL
             GROUP BY resolved_document_id",
        )?;
        let rows = stmt.query_map([], |row| {
            Ok((row.get::<_, String>(0)?, row.get::<_, usize>(1)?))
        })?;
        let mut map = std::collections::HashMap::new();
        for r in rows {
            let (id, count) = r?;
            map.insert(id, count);
        }
        Ok(map)
    }

    /// Returns a map of document_id -> max known global citation count from `references_graph`.
    pub fn get_global_citation_counts(
        &self,
    ) -> Result<std::collections::HashMap<String, i64>, DbError> {
        let conn = self.conn.lock().unwrap();
        let mut stmt = conn.prepare(
            "SELECT resolved_document_id, MAX(global_citations)
             FROM references_graph
             WHERE resolved_document_id IS NOT NULL
               AND global_citations IS NOT NULL
             GROUP BY resolved_document_id",
        )?;
        let rows = stmt.query_map([], |row| {
            Ok((row.get::<_, String>(0)?, row.get::<_, i64>(1)?))
        })?;
        let mut map = std::collections::HashMap::new();
        for r in rows {
            let (id, count) = r?;
            map.insert(id, count);
        }
        Ok(map)
    }

    /// Returns all papers in the library that cite the given document_id.
    pub fn get_citing_documents_for_doc(&self, doc_id: &str) -> Result<Vec<Document>, DbError> {
        let citing_ids = {
            let conn = self.conn.lock().unwrap();
            let mut stmt = conn.prepare(
                "SELECT DISTINCT source_document_id
                 FROM references_graph
                 WHERE resolved_document_id = ?1",
            )?;
            let rows = stmt.query_map(params![doc_id], |row| row.get::<_, String>(0))?;
            let mut ids = Vec::new();
            for r in rows {
                ids.push(r?);
            }
            ids
        };

        let mut docs = Vec::new();
        for id in citing_ids {
            if let Ok(Some(d)) = self.get_document(&id) {
                docs.push(d);
            }
        }
        Ok(docs)
    }

    /// Extracts and formats external paper authors from authors_json or raw_citation
    fn format_external_author(
        authors_json_str: Option<&str>,
        raw_citation_str: Option<&str>,
    ) -> String {
        let mut author = String::new();
        if let Some(a_str) = authors_json_str {
            if let Ok(authors) = serde_json::from_str::<Vec<crate::model::Author>>(a_str) {
                let valid_authors: Vec<_> = authors
                    .into_iter()
                    .filter(|a| !a.last_name.trim().is_empty())
                    .collect();
                if !valid_authors.is_empty() {
                    author = match valid_authors.len() {
                        1 => valid_authors[0].last_name.clone(),
                        2 => format!(
                            "{} & {}",
                            valid_authors[0].last_name, valid_authors[1].last_name
                        ),
                        _ => format!("{} et al.", valid_authors[0].last_name),
                    };
                }
            }
        }
        if author.is_empty() {
            if let Some(raw) = raw_citation_str {
                let parsed = crate::citation_parser::parse_citation_string(raw);
                let valid_authors: Vec<_> = parsed
                    .authors
                    .into_iter()
                    .filter(|a| !a.last_name.trim().is_empty())
                    .collect();
                if !valid_authors.is_empty() {
                    author = match valid_authors.len() {
                        1 => valid_authors[0].last_name.clone(),
                        2 => format!(
                            "{} & {}",
                            valid_authors[0].last_name, valid_authors[1].last_name
                        ),
                        _ => format!("{} et al.", valid_authors[0].last_name),
                    };
                } else {
                    let clean = raw.trim().trim_start_matches(|c: char| {
                        c == '[' || c.is_ascii_digit() || c == ']' || c == '.' || c.is_whitespace()
                    });
                    if let Some(comma) = clean.find(',') {
                        let candidate = clean[..comma].trim();
                        if !candidate.is_empty() && candidate.len() < 30 {
                            author = candidate.to_string();
                        }
                    }
                }
            }
        }
        if author.is_empty() {
            author = "Unknown".to_string();
        }
        author
    }

    /// Canonicalizes by DOI or normalized lowercase title.
    pub fn get_external_landmark_references(
        &self,
        min_in_degree: usize,
    ) -> Result<Vec<ExternalLandmarkNode>, DbError> {
        let conn = self.conn.lock().unwrap();
        let mut stmt = conn.prepare(
            "SELECT 
                COALESCE(doi, LOWER(TRIM(title))) as canonical_key,
                MAX(title) as title,
                MAX(venue) as venue,
                MAX(year) as year,
                MAX(doi) as doi,
                COUNT(DISTINCT source_document_id) as in_degree,
                GROUP_CONCAT(DISTINCT source_document_id) as citing_docs,
                MAX(global_citations) as global_citations,
                MAX(abstract_text) as abstract_text,
                MAX(authors_json) as authors_json,
                MAX(raw_citation) as raw_citation
             FROM references_graph
             WHERE resolved_document_id IS NULL AND title IS NOT NULL AND TRIM(title) != ''
             GROUP BY canonical_key
             HAVING in_degree >= ?1
             ORDER BY in_degree DESC",
        )?;
        let rows = stmt.query_map(params![min_in_degree as i64], |row| {
            let key: String = row.get(0)?;
            let title: String = row.get(1)?;
            let venue: Option<String> = row.get(2)?;
            let year: Option<i32> = row.get(3)?;
            let doi: Option<String> = row.get(4)?;
            let in_degree: usize = row.get(5)?;
            let citing_str: Option<String> = row.get(6)?;
            let global_citations: Option<i64> = row.get(7)?;
            let abstract_text: Option<String> = row.get(8)?;
            let authors_json_str: Option<String> = row.get(9)?;
            let raw_citation_str: Option<String> = row.get(10)?;

            let citing_doc_ids = citing_str
                .map(|s| s.split(',').map(|id| id.trim().to_string()).collect())
                .unwrap_or_default();

            let author = Self::format_external_author(
                authors_json_str.as_deref(),
                raw_citation_str.as_deref(),
            );

            Ok(ExternalLandmarkNode {
                key,
                title,
                author,
                venue,
                year,
                doi,
                in_degree,
                citing_doc_ids,
                global_citations,
                abstract_text,
            })
        })?;

        let mut landmarks = Vec::new();
        for r in rows {
            landmarks.push(r?);
        }
        Ok(landmarks)
    }

    /// Returns a single external reference node by its canonical key (DOI or normalized title).
    pub fn get_external_reference_by_key(
        &self,
        key: &str,
    ) -> Result<Option<ExternalLandmarkNode>, DbError> {
        let conn = self.conn.lock().unwrap();
        let mut stmt = conn.prepare(
            "SELECT 
                COALESCE(doi, LOWER(TRIM(title))) as canonical_key,
                MAX(title) as title,
                MAX(venue) as venue,
                MAX(year) as year,
                MAX(doi) as doi,
                COUNT(DISTINCT source_document_id) as in_degree,
                GROUP_CONCAT(DISTINCT source_document_id) as citing_docs,
                MAX(global_citations) as global_citations,
                MAX(abstract_text) as abstract_text,
                MAX(authors_json) as authors_json,
                MAX(raw_citation) as raw_citation
             FROM references_graph
             WHERE (doi = ?1 OR LOWER(TRIM(title)) = ?1) AND title IS NOT NULL AND TRIM(title) != ''
             GROUP BY canonical_key
             LIMIT 1",
        )?;
        let mut rows = stmt.query_map(params![key], |row| {
            let canonical_key: String = row.get(0)?;
            let title: String = row.get(1)?;
            let venue: Option<String> = row.get(2)?;
            let year: Option<i32> = row.get(3)?;
            let doi: Option<String> = row.get(4)?;
            let in_degree: usize = row.get(5)?;
            let citing_str: Option<String> = row.get(6)?;
            let global_citations: Option<i64> = row.get(7)?;
            let abstract_text: Option<String> = row.get(8)?;
            let authors_json_str: Option<String> = row.get(9)?;
            let raw_citation_str: Option<String> = row.get(10)?;

            let citing_doc_ids = citing_str
                .map(|s| s.split(',').map(|id| id.trim().to_string()).collect())
                .unwrap_or_default();

            let author = Self::format_external_author(
                authors_json_str.as_deref(),
                raw_citation_str.as_deref(),
            );

            Ok(ExternalLandmarkNode {
                key: canonical_key,
                title,
                author,
                venue,
                year,
                doi,
                in_degree,
                citing_doc_ids,
                global_citations,
                abstract_text,
            })
        })?;

        if let Some(r) = rows.next() {
            Ok(Some(r?))
        } else {
            Ok(None)
        }
    }

    /// Returns all 2D document projections for the Reference Explorer semantic graph.
    pub fn get_document_projections(&self) -> Result<Vec<DocumentProjection>, DbError> {
        let conn = self.conn.lock().unwrap();
        let mut stmt = conn.prepare(
            "SELECT document_id, x, y, cluster
             FROM document_projections",
        )?;
        let rows = stmt.query_map([], |row| {
            Ok(DocumentProjection {
                document_id: row.get::<_, String>(0)?,
                x: row.get::<_, f64>(1)?,
                y: row.get::<_, f64>(2)?,
                cluster: row.get::<_, i32>(3)?,
            })
        })?;
        let mut list = Vec::new();
        for r in rows {
            list.push(r?);
        }
        Ok(list)
    }

    /// Saves a batch of 2D document projections.
    pub fn save_document_projections(
        &self,
        projections: &[DocumentProjection],
    ) -> Result<(), DbError> {
        let mut conn = self.conn.lock().unwrap();
        let tx = conn.transaction()?;
        {
            let mut stmt = tx.prepare(
                "INSERT OR REPLACE INTO document_projections (document_id, x, y, cluster, updated_at)
                 VALUES (?1, ?2, ?3, ?4, CURRENT_TIMESTAMP)",
            )?;
            for p in projections {
                stmt.execute(params![p.document_id, p.x, p.y, p.cluster])?;
            }
        }
        tx.commit()?;
        Ok(())
    }

    /// Saves or updates a single document's 384-d embedding vector as a little-endian f32 BLOB.
    pub fn save_document_embedding(&self, doc_id: &str, embedding: &[f32]) -> Result<(), DbError> {
        let conn = self.conn.lock().unwrap();
        let bytes: Vec<u8> = embedding.iter().flat_map(|v| v.to_le_bytes()).collect();
        conn.execute(
            "INSERT INTO document_embeddings (document_id, embedding, updated_at)
             VALUES (?1, ?2, CURRENT_TIMESTAMP)
             ON CONFLICT(document_id) DO UPDATE SET
                 embedding = excluded.embedding,
                 updated_at = CURRENT_TIMESTAMP",
            params![doc_id, bytes],
        )?;
        Ok(())
    }

    /// Returns the set of document IDs that currently have chunk embeddings for the active Nomic model.
    pub fn get_embedded_document_ids(&self) -> Result<std::collections::HashSet<String>, DbError> {
        self.get_embedded_document_ids_for_model(EMBEDDING_MODEL_ID)
    }

    /// Recomputes all 2D document & chunk projections using native Rust FIt-SNE.
    /// Prefers non-averaged multi-chunk embeddings in `document_chunks` for the active Nomic model,
    /// falling back to legacy `document_embeddings` only if no chunk embeddings exist yet.
    pub fn recompute_projections_fit_sne(
        &self,
        options: Option<crate::projection::ProjectionOptions>,
    ) -> Result<usize, DbError> {
        let chunk_embeddings = {
            let conn = self.conn.lock().unwrap();
            let mut stmt = conn.prepare(
                "SELECT document_id, chunk_idx, embedding, length(chunk_text)
                 FROM document_chunks
                 WHERE model = ?1
                 ORDER BY document_id, chunk_idx",
            )?;
            let rows = stmt.query_map(params![EMBEDDING_MODEL_ID], |row| {
                let id: String = row.get(0)?;
                let chunk_idx: usize = row.get::<_, i64>(1)? as usize;
                let blob: Vec<u8> = row.get(2)?;
                let char_len: usize = row.get::<_, Option<i64>>(3)?.unwrap_or(0).max(0) as usize;
                Ok((id, chunk_idx, blob, char_len))
            })?;
            let mut list = Vec::new();
            for row in rows {
                let (id, chunk_idx, blob, char_len) = row?;
                let vec = decode_f32_le(&blob);
                if !vec.is_empty() {
                    list.push(DocumentChunkEmbedding {
                        document_id: id,
                        chunk_idx,
                        is_anchor: chunk_idx == 0,
                        vector: vec,
                        char_len,
                    });
                }
            }
            list
        };

        if !chunk_embeddings.is_empty() {
            if chunk_embeddings.len() < 4 {
                return Ok(0);
            }
            let opts = options.unwrap_or_else(|| crate::projection::ProjectionOptions {
                perplexity: 30.0,
                epochs: if chunk_embeddings.len() > 5000 {
                    500
                } else {
                    750
                },
                use_spectral_init: true,
            });
            let mut results = crate::projection::project_multichunk_centroids(
                &chunk_embeddings,
                Some(opts),
                Some(8),
            )?;

            let mut min_x = f64::INFINITY;
            let mut max_x = f64::NEG_INFINITY;
            let mut min_y = f64::INFINITY;
            let mut max_y = f64::NEG_INFINITY;
            for r in &results {
                min_x = min_x.min(r.x);
                max_x = max_x.max(r.x);
                min_y = min_y.min(r.y);
                max_y = max_y.max(r.y);
                for c in &r.chunks {
                    min_x = min_x.min(c.x);
                    max_x = max_x.max(c.x);
                    min_y = min_y.min(c.y);
                    max_y = max_y.max(c.y);
                }
            }
            let range_x = (max_x - min_x).max(1e-6);
            let range_y = (max_y - min_y).max(1e-6);
            let norm_x = |x: f64| ((x - min_x) / range_x) * 2000.0 - 1000.0;
            let norm_y = |y: f64| ((y - min_y) / range_y) * 2000.0 - 1000.0;

            for r in &mut results {
                r.x = norm_x(r.x);
                r.y = norm_y(r.y);
                for c in &mut r.chunks {
                    c.x = norm_x(c.x);
                    c.y = norm_y(c.y);
                }
            }

            let count = results.len();
            self.save_multichunk_projection_results(&results)?;
            return Ok(count);
        }

        // Legacy fallback if only document_embeddings exists
        let (doc_ids, embeddings) = {
            let conn = self.conn.lock().unwrap();
            let mut stmt = conn.prepare(
                "SELECT document_id, embedding FROM document_embeddings ORDER BY document_id",
            )?;
            let mut ids = Vec::new();
            let mut embs = Vec::new();
            let rows = stmt.query_map([], |row| {
                let id: String = row.get(0)?;
                let blob: Vec<u8> = row.get(1)?;
                Ok((id, blob))
            })?;
            for row in rows {
                let (id, blob) = row?;
                let floats = decode_f32_le(&blob);
                if !floats.is_empty() {
                    ids.push(id);
                    embs.push(floats);
                }
            }
            (ids, embs)
        };

        if doc_ids.len() < 4 {
            return Ok(0);
        }

        let coords = crate::projection::fit_sne_2d(&embeddings, options)?;

        let min_x = coords.iter().map(|c| c.0).fold(f32::INFINITY, f32::min);
        let max_x = coords.iter().map(|c| c.0).fold(f32::NEG_INFINITY, f32::max);
        let min_y = coords.iter().map(|c| c.1).fold(f32::INFINITY, f32::min);
        let max_y = coords.iter().map(|c| c.1).fold(f32::NEG_INFINITY, f32::max);

        let range_x = (max_x - min_x).max(1e-6);
        let range_y = (max_y - min_y).max(1e-6);

        let norm_points: Vec<(f64, f64)> = coords
            .iter()
            .map(|&(x, y)| {
                let nx = (((x - min_x) / range_x) * 2000.0 - 1000.0) as f64;
                let ny = (((y - min_y) / range_y) * 2000.0 - 1000.0) as f64;
                (nx, ny)
            })
            .collect();

        let k = 8.min(norm_points.len()).max(1);
        let clusters = crate::projection::kmeans_2d(&norm_points, k, 30);

        let mut projections = Vec::with_capacity(doc_ids.len());
        for (i, id) in doc_ids.into_iter().enumerate() {
            let (x, y) = norm_points[i];
            projections.push(DocumentProjection {
                document_id: id,
                x,
                y,
                cluster: clusters.get(i).copied().unwrap_or(0),
            });
        }

        self.save_document_projections(&projections)?;
        Ok(projections.len())
    }

    /// Returns all 2D reference projections for the Reference Landscape.
    pub fn get_reference_projections(&self) -> Result<Vec<ReferenceProjection>, DbError> {
        let conn = self.conn.lock().unwrap();
        let mut stmt = conn.prepare(
            "SELECT id, x, y, cluster, is_external
             FROM reference_projections",
        )?;
        let rows = stmt.query_map([], |row| {
            Ok(ReferenceProjection {
                id: row.get::<_, String>(0)?,
                x: row.get::<_, f64>(1)?,
                y: row.get::<_, f64>(2)?,
                cluster: row.get::<_, i32>(3)?,
                is_external: row.get::<_, i32>(4)? != 0,
            })
        })?;
        let mut list = Vec::new();
        for r in rows {
            list.push(r?);
        }
        Ok(list)
    }

    /// Saves a batch of 2D reference projections.
    pub fn save_reference_projections(
        &self,
        projections: &[ReferenceProjection],
    ) -> Result<(), DbError> {
        let mut conn = self.conn.lock().unwrap();
        let tx = conn.transaction()?;
        {
            let mut stmt = tx.prepare(
                "INSERT OR REPLACE INTO reference_projections (id, x, y, cluster, is_external, updated_at)
                 VALUES (?1, ?2, ?3, ?4, ?5, CURRENT_TIMESTAMP)",
            )?;
            for p in projections {
                stmt.execute(params![
                    p.id,
                    p.x,
                    p.y,
                    p.cluster,
                    if p.is_external { 1 } else { 0 }
                ])?;
            }
        }
        tx.commit()?;
        Ok(())
    }

    /// Saves a batch of reference embeddings into SQLite tagged with the active Nomic model.
    pub fn save_reference_embeddings(
        &self,
        embeddings: &[(String, Vec<f32>)],
    ) -> Result<(), DbError> {
        let mut conn = self.conn.lock().unwrap();
        let tx = conn.transaction()?;
        {
            let mut stmt = tx.prepare(
                "INSERT OR REPLACE INTO reference_embeddings (id, embedding, vector, dim, model, updated_at)
                 VALUES (?1, ?2, ?2, ?3, ?4, CURRENT_TIMESTAMP)",
            )?;
            for (id, vec) in embeddings {
                let bytes = encode_f32_le(vec);
                stmt.execute(params![id, bytes, vec.len() as i64, EMBEDDING_MODEL_ID])?;
            }
        }
        tx.commit()?;
        Ok(())
    }

    /// Loads cached reference embeddings matching the active Nomic model from SQLite.
    pub fn get_reference_embeddings_map(
        &self,
    ) -> Result<std::collections::HashMap<String, Vec<f32>>, DbError> {
        let conn = self.conn.lock().unwrap();
        let mut stmt = conn.prepare(
            "SELECT id, COALESCE(vector, embedding), dim
             FROM reference_embeddings
             WHERE model = ?1",
        )?;
        let rows = stmt.query_map(params![EMBEDDING_MODEL_ID], |row| {
            let id: String = row.get(0)?;
            let bytes: Vec<u8> = row.get(1)?;
            let dim: Option<usize> = row.get(2)?;
            let vec = decode_f32_le(&bytes);
            Ok((id, vec, dim))
        })?;
        let mut map = std::collections::HashMap::new();
        for r in rows {
            let (id, vec, dim) = r?;
            if !vec.is_empty() && dim.map_or(true, |d| d == vec.len()) {
                map.insert(id, vec);
            }
        }
        Ok(map)
    }

    /// Recomputes all reference embeddings and 2D FIt-SNE projections using local FastEmbed (`nomic-embed-text-v1.5`)
    /// for both library documents and external landmark references. Caches vectors in SQLite.
    pub fn recompute_reference_landscape_fastembed(
        &self,
        min_in_degree: usize,
    ) -> Result<usize, DbError> {
        let (ids, texts, is_exts) = {
            let conn = self.conn.lock().unwrap();
            let mut ids = Vec::new();
            let mut texts = Vec::new();
            let mut is_exts = Vec::new();

            // 1. All library documents
            let mut doc_stmt = conn.prepare(
                "SELECT d.id, d.title, d.venue, d.year, d.abstract_text, da.last_name
                 FROM documents d
                 LEFT JOIN document_authors da ON da.document_id = d.id AND da.position = 0
                 WHERE d.title IS NOT NULL AND TRIM(d.title) != ''
                 ORDER BY d.id",
            )?;
            let doc_rows = doc_stmt.query_map([], |row| {
                let id: String = row.get(0)?;
                let title: String = row.get(1)?;
                let venue: Option<String> = row.get(2)?;
                let year: Option<i32> = row.get(3)?;
                let abs: Option<String> = row.get(4)?;
                let author: Option<String> = row.get(5)?;
                Ok((id, title, venue, year, abs, author))
            })?;
            for r in doc_rows {
                let (id, title, venue, year, abs, author) = r?;
                let mut parts = Vec::new();
                if let Some(a) = author {
                    if let Some(y) = year {
                        parts.push(format!("{a} ({y})."));
                    } else {
                        parts.push(format!("{a}."));
                    }
                } else if let Some(y) = year {
                    parts.push(format!("({y})."));
                }
                parts.push(title);
                if let Some(v) = venue {
                    if !v.trim().is_empty() {
                        parts.push(v);
                    }
                }
                if let Some(a_text) = abs {
                    if !a_text.trim().is_empty() {
                        let snippet: String = a_text.chars().take(200).collect();
                        parts.push(snippet);
                    }
                }
                ids.push(id);
                texts.push(parts.join(" "));
                is_exts.push(false);
            }

            // 2. External landmark references
            let mut ref_stmt = conn.prepare(
                "SELECT 
                    COALESCE(doi, LOWER(TRIM(title))) as canonical_key,
                    MAX(title) as title,
                    MAX(venue) as venue,
                    MAX(year) as year,
                    MAX(authors_json) as authors_json,
                    MAX(raw_citation) as raw_citation,
                    MAX(abstract_text) as abstract_text,
                    COUNT(DISTINCT source_document_id) as in_degree
                 FROM references_graph
                 WHERE resolved_document_id IS NULL AND title IS NOT NULL AND TRIM(title) != ''
                 GROUP BY canonical_key
                 HAVING in_degree >= ?1
                 ORDER BY in_degree DESC",
            )?;
            let ref_rows = ref_stmt.query_map(params![min_in_degree as i64], |row| {
                let key: String = row.get(0)?;
                let title: String = row.get(1)?;
                let venue: Option<String> = row.get(2)?;
                let year: Option<i32> = row.get(3)?;
                let authors_json_str: Option<String> = row.get(4)?;
                let raw_citation_str: Option<String> = row.get(5)?;
                let abs: Option<String> = row.get(6)?;
                Ok((
                    key,
                    title,
                    venue,
                    year,
                    authors_json_str,
                    raw_citation_str,
                    abs,
                ))
            })?;
            for r in ref_rows {
                let (key, title, venue, year, authors_json_str, raw_citation_str, abs) = r?;
                let author = Self::format_external_author(
                    authors_json_str.as_deref(),
                    raw_citation_str.as_deref(),
                );
                let mut parts = Vec::new();
                if author != "Unknown" {
                    if let Some(y) = year {
                        parts.push(format!("{author} ({y})."));
                    } else {
                        parts.push(format!("{author}."));
                    }
                } else if let Some(y) = year {
                    parts.push(format!("({y})."));
                }
                parts.push(title);
                if let Some(v) = venue {
                    if !v.trim().is_empty() {
                        parts.push(v);
                    }
                }
                if let Some(a_text) = abs {
                    if !a_text.trim().is_empty() {
                        let snippet: String = a_text.chars().take(200).collect();
                        parts.push(snippet);
                    }
                }
                ids.push(format!("ext:{key}"));
                texts.push(parts.join(" "));
                is_exts.push(true);
            }

            (ids, texts, is_exts)
        };

        if ids.is_empty() {
            return Ok(0);
        }

        // Check SQLite cache for already embedded items
        let mut cached_map = self.get_reference_embeddings_map()?;
        let mut uncached_indices = Vec::new();
        let mut uncached_texts = Vec::new();

        for (i, id) in ids.iter().enumerate() {
            if !cached_map.contains_key(id) {
                uncached_indices.push(i);
                uncached_texts.push(texts[i].as_str());
            }
        }

        // Generate embeddings via Google gemini-embedding-2 for any uncached texts
        if !uncached_texts.is_empty() {
            let client = crate::embeddings::GeminiEmbeddingClient::new()?;
            let new_embeddings = client.embed_documents(&uncached_texts, Some(32))?;

            let mut to_save = Vec::with_capacity(new_embeddings.len());
            for (sub_idx, &orig_idx) in uncached_indices.iter().enumerate() {
                let id = ids[orig_idx].clone();
                let vec = new_embeddings[sub_idx].clone();
                cached_map.insert(id.clone(), vec.clone());
                to_save.push((id, vec));
            }
            self.save_reference_embeddings(&to_save)?;
        }

        let embeddings: Vec<Vec<f32>> = ids
            .iter()
            .map(|id| cached_map.remove(id).unwrap_or_default())
            .collect();

        // 2D Projection with FIt-SNE
        let opts = crate::projection::ProjectionOptions {
            perplexity: 30.0,
            epochs: if ids.len() > 5000 { 500 } else { 750 },
            use_spectral_init: true,
        };
        let coords = crate::projection::fit_sne_2d(&embeddings, Some(opts))?;

        let min_x = coords.iter().map(|c| c.0).fold(f32::INFINITY, f32::min);
        let max_x = coords.iter().map(|c| c.0).fold(f32::NEG_INFINITY, f32::max);
        let min_y = coords.iter().map(|c| c.1).fold(f32::INFINITY, f32::min);
        let max_y = coords.iter().map(|c| c.1).fold(f32::NEG_INFINITY, f32::max);

        let range_x = (max_x - min_x).max(1e-6);
        let range_y = (max_y - min_y).max(1e-6);

        let norm_points: Vec<(f64, f64)> = coords
            .iter()
            .map(|&(x, y)| {
                let nx = (((x - min_x) / range_x) * 2000.0 - 1000.0) as f64;
                let ny = (((y - min_y) / range_y) * 2000.0 - 1000.0) as f64;
                (nx, ny)
            })
            .collect();

        let k = 8.min(norm_points.len()).max(1);
        let clusters = crate::projection::kmeans_2d(&norm_points, k, 30);

        let mut projections = Vec::with_capacity(ids.len());
        for (i, id) in ids.into_iter().enumerate() {
            let (x, y) = norm_points[i];
            projections.push(ReferenceProjection {
                id,
                x,
                y,
                cluster: clusters.get(i).copied().unwrap_or(0),
                is_external: is_exts[i],
            });
        }

        self.save_reference_projections(&projections)?;
        Ok(projections.len())
    }

    /// Returns 2D chunk projections, optionally filtered by a specific document ID.
    pub fn get_document_chunk_projections(
        &self,
        document_id: Option<&str>,
    ) -> Result<Vec<DocumentChunkProjection>, DbError> {
        let conn = self.conn.lock().unwrap();
        let mut list = Vec::new();
        if let Some(doc_id) = document_id {
            let mut stmt = conn.prepare(
                "SELECT document_id, chunk_idx, x, y
                 FROM document_chunk_projections
                 WHERE document_id = ?1
                 ORDER BY chunk_idx",
            )?;
            let rows = stmt.query_map(params![doc_id], |row| {
                Ok(DocumentChunkProjection {
                    document_id: row.get::<_, String>(0)?,
                    chunk_idx: row.get::<_, usize>(1)?,
                    x: row.get::<_, f64>(2)?,
                    y: row.get::<_, f64>(3)?,
                })
            })?;
            for r in rows {
                list.push(r?);
            }
        } else {
            let mut stmt = conn.prepare(
                "SELECT document_id, chunk_idx, x, y
                 FROM document_chunk_projections
                 ORDER BY document_id, chunk_idx",
            )?;
            let rows = stmt.query_map([], |row| {
                Ok(DocumentChunkProjection {
                    document_id: row.get::<_, String>(0)?,
                    chunk_idx: row.get::<_, usize>(1)?,
                    x: row.get::<_, f64>(2)?,
                    y: row.get::<_, f64>(3)?,
                })
            })?;
            for r in rows {
                list.push(r?);
            }
        }
        Ok(list)
    }

    /// Saves a batch of 2D document chunk projections.
    pub fn save_document_chunk_projections(
        &self,
        chunks: &[DocumentChunkProjection],
    ) -> Result<(), DbError> {
        let mut conn = self.conn.lock().unwrap();
        let tx = conn.transaction()?;
        {
            let mut stmt = tx.prepare(
                "INSERT OR REPLACE INTO document_chunk_projections (document_id, chunk_idx, x, y)
                 VALUES (?1, ?2, ?3, ?4)",
            )?;
            for c in chunks {
                stmt.execute(params![c.document_id, c.chunk_idx, c.x, c.y])?;
            }
        }
        tx.commit()?;
        Ok(())
    }

    /// Saves multi-chunk projection results: document centroids to `document_projections`
    /// and per-chunk coordinates to `document_chunk_projections` in a single atomic transaction.
    pub fn save_multichunk_projection_results(
        &self,
        results: &[crate::projection::CentroidProjectionResult],
    ) -> Result<(), DbError> {
        let mut conn = self.conn.lock().unwrap();
        let tx = conn.transaction()?;
        {
            let mut stmt_doc = tx.prepare(
                "INSERT OR REPLACE INTO document_projections (document_id, x, y, cluster, updated_at)
                 VALUES (?1, ?2, ?3, ?4, CURRENT_TIMESTAMP)",
            )?;
            let mut stmt_chunk = tx.prepare(
                "INSERT OR REPLACE INTO document_chunk_projections (document_id, chunk_idx, x, y)
                 VALUES (?1, ?2, ?3, ?4)",
            )?;

            for r in results {
                stmt_doc.execute(params![r.document_id, r.x, r.y, r.cluster])?;
                for c in &r.chunks {
                    stmt_chunk.execute(params![c.document_id, c.chunk_idx, c.x, c.y])?;
                }
            }
        }
        tx.commit()?;
        Ok(())
    }

    /// Full-text keyword/phrase search using SQLite FTS5 with BM25 relevance ranking.
    /// Matches against paper title, author names, abstract, full text, and tags.
    pub fn search_fulltext(&self, query: &str, limit: usize) -> Result<Vec<Document>, DbError> {
        let conn = self.conn.lock().unwrap();
        let mut stmt = conn.prepare(
            "SELECT d.id, d.file_path, d.file_name, d.title, d.has_et_al, d.publication_date, d.year,
                    d.venue, d.venue_short, d.publisher, d.doi, d.arxiv_id, d.journal, d.volume, d.pages,
                    d.abstract_text, d.fulltext_content, d.fulltext_format, d.tags, d.file_size_bytes,
                    d.duplicate_paths, d.simhash, d.processing_status,
                    d.pdftotext_content, d.tex_content, d.decompiled_content, d.document_type, d.isbn, d.created_at
             FROM documents_fts fts
             JOIN documents d ON fts.id = d.id
             WHERE documents_fts MATCH ?1
             ORDER BY bm25(documents_fts)
             LIMIT ?2",
        )?;

        let rows = stmt.query_map(params![query, limit as i64], |row| {
            let fulltext_fmt_str: String = row.get(17)?;
            let tags_json: Option<String> = row.get(18)?;
            let dup_json: Option<String> = row.get(20)?;
            let simhash_raw: Option<i64> = row.get(21)?;
            let proc_status_str: Option<String> = row.get(22).ok();
            let doc_type_str: Option<String> = row.get(26).ok();

            let fulltext_format = match fulltext_fmt_str.as_str() {
                "Tex" => FulltextFormat::Tex,
                "Decompiled" => FulltextFormat::Decompiled,
                "Txt" => FulltextFormat::Txt,
                _ => FulltextFormat::None,
            };

            let tags: Vec<String> = tags_json
                .and_then(|s| serde_json::from_str(&s).ok())
                .unwrap_or_default();
            let duplicate_paths: Vec<PathBuf> = dup_json
                .and_then(|s| serde_json::from_str(&s).ok())
                .unwrap_or_default();
            let file_size: i64 = row.get(19)?;
            let processing_status = proc_status_str
                .as_deref()
                .map(ProcessingStatus::from)
                .unwrap_or(ProcessingStatus::Unprocessed);
            let document_type = doc_type_str
                .as_deref()
                .map(DocumentType::from)
                .unwrap_or(DocumentType::Document);

            Ok(Document {
                id: row.get(0)?,
                file_path: PathBuf::from(row.get::<_, String>(1)?),
                file_name: row.get(2)?,
                title: row.get(3)?,
                has_et_al: row.get::<_, i32>(4)? != 0,
                publication_date: row.get(5)?,
                year: row.get(6)?,
                venue: row.get(7)?,
                venue_short: row.get(8)?,
                publisher: row.get(9)?,
                doi: row.get(10)?,
                arxiv_id: row.get(11)?,
                isbn: row.get(27)?,
                journal: row.get(12)?,
                volume: row.get(13)?,
                pages: row.get(14)?,
                abstract_text: row.get(15)?,
                text_content: None,
                fulltext_content: row.get(16)?,
                fulltext_format,
                pdftotext_content: row.get(23)?,
                tex_content: row.get(24)?,
                decompiled_content: row.get(25)?,
                authors: Vec::new(),
                author_keywords: Vec::new(),
                references: Vec::new(),
                files: Vec::new(),
                tags,
                file_size_bytes: file_size as u64,
                duplicate_paths,
                simhash: simhash_raw.map(|h| h as u64),
                processing_status,
                document_type,
                created_at: row.get(28)?,
            })
        })?;

        let mut docs = Vec::new();
        for r in rows {
            docs.push(r?);
        }

        for doc in &mut docs {
            doc.authors = self.fetch_authors_for_doc(&conn, &doc.id)?;
            doc.author_keywords = self.fetch_keywords_for_doc(&conn, &doc.id)?;
            doc.files = self.fetch_files_for_doc(&conn, &doc.id)?;
            doc.references = self.fetch_references_for_doc(&conn, &doc.id)?;
        }

        Ok(docs)
    }

    /// Upserts a duplicate candidate pair, preserving existing `Merged` or `Dismissed` decisions.
    pub fn upsert_duplicate_candidate(
        &self,
        candidate: &DuplicateCandidate,
    ) -> Result<(), DbError> {
        let (id_a, id_b) = normalize_pair(candidate.doc_id_a.clone(), candidate.doc_id_b.clone());
        let conn = self.conn.lock().unwrap();
        conn.execute(
            "INSERT INTO duplicate_candidates (doc_id_a, doc_id_b, kind, confidence, reason, status, updated_at)
             VALUES (?1, ?2, ?3, ?4, ?5, ?6, CURRENT_TIMESTAMP)
             ON CONFLICT(doc_id_a, doc_id_b) DO UPDATE SET
                kind = excluded.kind,
                confidence = excluded.confidence,
                reason = excluded.reason,
                updated_at = CURRENT_TIMESTAMP
             WHERE duplicate_candidates.status = 'Pending'",
            params![
                id_a,
                id_b,
                candidate.kind.as_str(),
                candidate.confidence,
                candidate.reason,
                candidate.status.as_str(),
            ],
        )?;
        Ok(())
    }

    /// Lists persisted duplicate candidates, optionally filtered by review status.
    pub fn get_duplicate_candidates(
        &self,
        status_filter: Option<DuplicateStatus>,
    ) -> Result<Vec<DuplicateCandidate>, DbError> {
        let conn = self.conn.lock().unwrap();
        let mut results = Vec::new();
        if let Some(status) = status_filter {
            let mut stmt = conn.prepare(
                "SELECT doc_id_a, doc_id_b, kind, confidence, reason, status
                 FROM duplicate_candidates
                 WHERE status = ?1
                 ORDER BY confidence DESC, doc_id_a ASC, doc_id_b ASC",
            )?;
            let rows = stmt.query_map(params![status.as_str()], |row| {
                let kind_str: String = row.get(2)?;
                let status_str: String = row.get(5)?;
                Ok(DuplicateCandidate {
                    doc_id_a: row.get(0)?,
                    doc_id_b: row.get(1)?,
                    kind: DuplicateKind::from(kind_str.as_str()),
                    confidence: row.get(3)?,
                    reason: row.get(4)?,
                    status: DuplicateStatus::from(status_str.as_str()),
                })
            })?;
            for r in rows {
                results.push(r?);
            }
        } else {
            let mut stmt = conn.prepare(
                "SELECT doc_id_a, doc_id_b, kind, confidence, reason, status
                 FROM duplicate_candidates
                 ORDER BY confidence DESC, doc_id_a ASC, doc_id_b ASC",
            )?;
            let rows = stmt.query_map([], |row| {
                let kind_str: String = row.get(2)?;
                let status_str: String = row.get(5)?;
                Ok(DuplicateCandidate {
                    doc_id_a: row.get(0)?,
                    doc_id_b: row.get(1)?,
                    kind: DuplicateKind::from(kind_str.as_str()),
                    confidence: row.get(3)?,
                    reason: row.get(4)?,
                    status: DuplicateStatus::from(status_str.as_str()),
                })
            })?;
            for r in rows {
                results.push(r?);
            }
        }
        Ok(results)
    }

    /// Updates the workflow status (`Pending`, `Merged`, `Dismissed`) for a duplicate candidate pair.
    pub fn update_duplicate_candidate_status(
        &self,
        doc_id_a: &str,
        doc_id_b: &str,
        status: DuplicateStatus,
    ) -> Result<bool, DbError> {
        let (id_a, id_b) = normalize_pair(doc_id_a.to_string(), doc_id_b.to_string());
        let conn = self.conn.lock().unwrap();
        let rows = conn.execute(
            "UPDATE duplicate_candidates
             SET status = ?3, updated_at = CURRENT_TIMESTAMP
             WHERE doc_id_a = ?1 AND doc_id_b = ?2",
            params![id_a, id_b, status.as_str()],
        )?;
        Ok(rows > 0)
    }

    /// Scans all documents in the database for potential duplicates, persists them in
    /// `duplicate_candidates` (preserving already-reviewed decisions), and returns pending candidates.
    pub fn find_duplicates(&self) -> Result<Vec<DuplicateCandidate>, DbError> {
        let docs = self.get_all_documents()?;
        let candidates = crate::duplicates::find_duplicate_candidates(&docs);
        for candidate in &candidates {
            self.upsert_duplicate_candidate(candidate)?;
        }
        self.get_duplicate_candidates(Some(DuplicateStatus::Pending))
    }

    /// Merges a preprint document into its published counterpart: preserves `arxiv_id`, `tex_content`,
    /// and `abstract_text` if missing, attaches the preprint file with `FileRole::Preprint`,
    /// rewires `references_graph`, and deletes the duplicate preprint row.
    pub fn merge_preprint_into_published(
        &self,
        published_doc_id: &str,
        preprint_doc_id: &str,
    ) -> Result<Document, DbError> {
        let mut published = self.get_document(published_doc_id)?.ok_or_else(|| {
            DbError::Io(std::io::Error::new(
                std::io::ErrorKind::NotFound,
                format!("Published document not found: {published_doc_id}"),
            ))
        })?;
        let preprint = self.get_document(preprint_doc_id)?.ok_or_else(|| {
            DbError::Io(std::io::Error::new(
                std::io::ErrorKind::NotFound,
                format!("Preprint document not found: {preprint_doc_id}"),
            ))
        })?;

        if published.arxiv_id.is_none() {
            published.arxiv_id = preprint.arxiv_id.clone();
        }
        if published.tex_content.is_none() && preprint.tex_content.is_some() {
            published.tex_content = preprint.tex_content.clone();
            if published.fulltext_format == FulltextFormat::None {
                published.fulltext_format = FulltextFormat::Tex;
                if published.fulltext_content.is_none() {
                    published.fulltext_content = preprint.tex_content.clone();
                }
            }
        }
        if published.abstract_text.is_none() && preprint.abstract_text.is_some() {
            published.abstract_text = preprint.abstract_text.clone();
        }

        // Ensure canonical file entry exists on published document
        if !published
            .files
            .iter()
            .any(|f| f.path == published.file_path)
        {
            published.files.insert(
                0,
                DocumentFile {
                    path: published.file_path.clone(),
                    role: FileRole::Canonical,
                    file_size_bytes: published.file_size_bytes,
                },
            );
        }

        // Attach preprint's main file as FileRole::Preprint
        if preprint.file_path != published.file_path
            && !published.files.iter().any(|f| f.path == preprint.file_path)
        {
            published.files.push(DocumentFile {
                path: preprint.file_path.clone(),
                role: FileRole::Preprint,
                file_size_bytes: preprint.file_size_bytes,
            });
        }

        // Carry over any non-duplicate supplementary / presentation / preprint files
        for f in &preprint.files {
            if f.path != published.file_path
                && !published.files.iter().any(|pf| pf.path == f.path)
                && matches!(
                    f.role,
                    FileRole::Supplementary | FileRole::Presentation | FileRole::Preprint
                )
            {
                published.files.push(f.clone());
            }
        }

        // Ensure published document_type is not downgraded to Preprint
        if published.document_type == DocumentType::Document {
            let inferred = published.infer_document_type();
            if inferred != DocumentType::Preprint {
                published.document_type = inferred;
            }
        } else if published.document_type == DocumentType::Preprint && !published.is_preprint() {
            published.document_type = DocumentType::Document;
            published.document_type = published.infer_document_type();
        }

        self.upsert_document(&published)?;

        {
            let conn = self.conn.lock().unwrap();
            conn.execute(
                "UPDATE references_graph
                 SET resolved_document_id = ?1
                 WHERE resolved_document_id = ?2",
                params![published_doc_id, preprint_doc_id],
            )?;
        }

        self.delete_document(preprint_doc_id)?;

        Ok(published)
    }

    /// Returns distinct normalized DOIs for external references (`resolved_document_id IS NULL`)
    /// that have a DOI but are missing `abstract_text`.
    pub fn list_external_reference_dois_missing_abstract(
        &self,
        limit: Option<usize>,
    ) -> Result<Vec<String>, DbError> {
        let conn = self.conn.lock().unwrap();
        let mut stmt = conn.prepare(
            "SELECT DISTINCT LOWER(TRIM(doi))
             FROM references_graph
             WHERE resolved_document_id IS NULL
               AND doi IS NOT NULL AND TRIM(doi) != ''
               AND (abstract_text IS NULL OR TRIM(abstract_text) = '')
               AND abstract_checked_at IS NULL
             ORDER BY LOWER(TRIM(doi))",
        )?;
        let rows = stmt.query_map([], |row| row.get::<_, String>(0))?;
        let mut out = Vec::new();
        let mut seen = std::collections::HashSet::new();
        for r in rows {
            let norm = crate::model::normalize_doi(&r?);
            if norm.starts_with("10.") && seen.insert(norm.clone()) {
                out.push(norm);
                if let Some(max) = limit {
                    if out.len() >= max {
                        break;
                    }
                }
            }
        }
        Ok(out)
    }

    /// Backfills `abstract_text` (and missing `global_citations`) on external `references_graph`
    /// rows matching the normalized DOIs in `works`. Returns the number of rows updated.
    pub fn update_external_references_from_openalex(
        &self,
        works: &std::collections::HashMap<String, crate::openalex::OpenAlexMetadata>,
    ) -> Result<usize, DbError> {
        if works.is_empty() {
            return Ok(0);
        }
        let mut conn = self.conn.lock().unwrap();
        let tx = conn.transaction()?;
        let mut updated = 0usize;
        {
            let mut stmt = tx.prepare(
                "UPDATE references_graph
                 SET abstract_text = COALESCE(NULLIF(TRIM(abstract_text), ''), ?2),
                     global_citations = COALESCE(global_citations, ?3)
                 WHERE resolved_document_id IS NULL
                   AND LOWER(TRIM(doi)) = ?1
                   AND (
                       (?2 IS NOT NULL AND (abstract_text IS NULL OR TRIM(abstract_text) = ''))
                       OR (?3 IS NOT NULL AND global_citations IS NULL)
                   )",
            )?;
            for (doi_key, meta) in works {
                let abs = meta
                    .abstract_text
                    .as_deref()
                    .map(str::trim)
                    .filter(|s| !s.is_empty());
                if abs.is_none() && meta.global_citations.is_none() {
                    continue;
                }
                let changes = stmt.execute(params![doi_key, abs, meta.global_citations])?;
                updated += changes;
            }
        }
        tx.commit()?;
        Ok(updated)
    }

    /// Backfills `abstract_text` (and missing `global_citations`) on external `references_graph`
    /// rows from Semantic Scholar batch results. Returns the number of rows updated.
    pub fn update_external_references_from_s2(
        &self,
        works: &std::collections::HashMap<String, crate::semantic_scholar::SemanticScholarMetadata>,
    ) -> Result<usize, DbError> {
        if works.is_empty() {
            return Ok(0);
        }
        let mut conn = self.conn.lock().unwrap();
        let tx = conn.transaction()?;
        let mut updated = 0usize;
        {
            let mut stmt = tx.prepare(
                "UPDATE references_graph
                 SET abstract_text = COALESCE(NULLIF(TRIM(abstract_text), ''), ?2),
                     global_citations = COALESCE(global_citations, ?3)
                 WHERE resolved_document_id IS NULL
                   AND LOWER(TRIM(doi)) = ?1
                   AND (
                       (?2 IS NOT NULL AND (abstract_text IS NULL OR TRIM(abstract_text) = ''))
                       OR (?3 IS NOT NULL AND global_citations IS NULL)
                   )",
            )?;
            for (doi_key, meta) in works {
                let abs = meta
                    .abstract_text
                    .as_deref()
                    .map(str::trim)
                    .filter(|s| !s.is_empty());
                if abs.is_none() && meta.global_citations.is_none() {
                    continue;
                }
                updated += stmt.execute(params![doi_key, abs, meta.global_citations])?;
            }
        }
        tx.commit()?;
        Ok(updated)
    }

    /// Returns distinct `(title, first_author_last_name, year)` candidates for external
    /// references without a DOI that are strong candidates for bibliographic title search.
    pub fn list_external_refs_missing_doi_for_search(
        &self,
        min_year: Option<i32>,
        limit: Option<usize>,
    ) -> Result<Vec<(String, String, Option<i32>)>, DbError> {
        let conn = self.conn.lock().unwrap();
        let mut stmt = conn.prepare(
            "SELECT title, authors_json, year
             FROM references_graph
             WHERE resolved_document_id IS NULL
               AND (doi IS NULL OR TRIM(doi) = '')
               AND title IS NOT NULL AND LENGTH(TRIM(title)) >= 20
               AND title NOT LIKE '%<%'
               AND title NOT LIKE '%http://%'
               AND title NOT LIKE '%https://%'
               AND authors_json IS NOT NULL AND TRIM(authors_json) NOT IN ('', '[]')
               AND (?1 IS NULL OR (year IS NOT NULL AND year >= ?1))
             ORDER BY COALESCE(year, 0) DESC, LOWER(TRIM(title))",
        )?;
        let rows = stmt.query_map(params![min_year], |row| {
            Ok((
                row.get::<_, String>(0)?,
                row.get::<_, String>(1)?,
                row.get::<_, Option<i32>>(2)?,
            ))
        })?;
        let mut out = Vec::new();
        let mut seen = std::collections::HashSet::new();
        for r in rows {
            let (title, authors_json, year) = r?;
            let key = title.trim().to_lowercase();
            if key.is_empty() || !seen.insert(key) {
                continue;
            }
            let first_author = serde_json::from_str::<Vec<Author>>(&authors_json)
                .ok()
                .and_then(|v| v.into_iter().next())
                .map(|a| a.last_name)
                .unwrap_or_default();
            out.push((title.trim().to_string(), first_author, year));
            if let Some(max) = limit {
                if out.len() >= max {
                    break;
                }
            }
        }
        Ok(out)
    }

    /// Marks the given normalized DOIs as checked for abstracts (`abstract_checked_at = now`)
    /// so subsequent `--hydrate-abstracts` runs skip known misses.
    pub fn mark_external_reference_dois_abstract_checked(
        &self,
        dois: &[String],
    ) -> Result<usize, DbError> {
        if dois.is_empty() {
            return Ok(0);
        }
        let mut conn = self.conn.lock().unwrap();
        let tx = conn.transaction()?;
        let mut updated = 0usize;
        {
            let mut stmt = tx.prepare(
                "UPDATE references_graph
                 SET abstract_checked_at = datetime('now')
                 WHERE resolved_document_id IS NULL
                   AND LOWER(TRIM(doi)) = ?1
                   AND abstract_checked_at IS NULL",
            )?;
            for doi in dois {
                let norm = crate::model::normalize_doi(doi);
                if !norm.is_empty() {
                    updated += stmt.execute(params![norm])?;
                }
            }
        }
        tx.commit()?;
        Ok(updated)
    }

    /// Updates `doi`, `abstract_text`, and `global_citations` (only where currently empty/NULL)
    /// for external `references_graph` rows matching `title`.
    pub fn update_external_reference_by_title(
        &self,
        title: &str,
        meta: &crate::openalex::OpenAlexMetadata,
    ) -> Result<usize, DbError> {
        let doi = meta
            .doi
            .as_deref()
            .map(crate::model::normalize_doi)
            .filter(|d| d.starts_with("10."));
        let abs = meta
            .abstract_text
            .as_deref()
            .map(str::trim)
            .filter(|s| !s.is_empty());
        if doi.is_none() && abs.is_none() && meta.global_citations.is_none() {
            return Ok(0);
        }
        let conn = self.conn.lock().unwrap();
        let changes = conn.execute(
            "UPDATE references_graph
             SET doi = COALESCE(NULLIF(TRIM(doi), ''), ?2),
                 abstract_text = COALESCE(NULLIF(TRIM(abstract_text), ''), ?3),
                 global_citations = COALESCE(global_citations, ?4)
             WHERE resolved_document_id IS NULL
               AND LOWER(TRIM(title)) = LOWER(TRIM(?1))",
            params![title, doi, abs, meta.global_citations],
        )?;
        Ok(changes)
    }

    /// Lists library documents that have a DOI and at least one external reference missing a DOI
    /// or abstract, ordered by how many such references they have (highest impact first).
    pub fn list_documents_for_graph_expansion(
        &self,
        limit: Option<usize>,
    ) -> Result<Vec<(String, String, usize)>, DbError> {
        let conn = self.conn.lock().unwrap();
        let mut stmt = conn.prepare(
            "SELECT d.id, d.doi, COUNT(r.id) AS missing_cnt
             FROM documents d
             JOIN references_graph r ON r.source_document_id = d.id
             WHERE d.doi IS NOT NULL AND TRIM(d.doi) != ''
               AND d.graph_expanded_at IS NULL
               AND r.resolved_document_id IS NULL
               AND (
                   r.doi IS NULL OR TRIM(r.doi) = ''
                   OR r.abstract_text IS NULL OR TRIM(r.abstract_text) = ''
               )
             GROUP BY d.id, d.doi
             ORDER BY missing_cnt DESC",
        )?;
        let rows = stmt.query_map([], |row| {
            Ok((
                row.get::<_, String>(0)?,
                row.get::<_, String>(1)?,
                row.get::<_, i64>(2)? as usize,
            ))
        })?;
        let mut out = Vec::new();
        for r in rows {
            out.push(r?);
            if let Some(max) = limit {
                if out.len() >= max {
                    break;
                }
            }
        }
        Ok(out)
    }

    /// Lists external references for `source_doc_id` that are missing a DOI or abstract.
    /// Returns `(ref_id, title, year)`.
    pub fn list_external_refs_needing_metadata(
        &self,
        source_doc_id: &str,
    ) -> Result<Vec<(String, String, Option<i32>)>, DbError> {
        let conn = self.conn.lock().unwrap();
        let mut stmt = conn.prepare(
            "SELECT id, COALESCE(title, ''), year
             FROM references_graph
             WHERE source_document_id = ?1
               AND resolved_document_id IS NULL
               AND title IS NOT NULL AND LENGTH(TRIM(title)) >= 8
               AND (
                   doi IS NULL OR TRIM(doi) = ''
                   OR abstract_text IS NULL OR TRIM(abstract_text) = ''
               )",
        )?;
        let rows = stmt.query_map(params![source_doc_id], |row| {
            Ok((
                row.get::<_, String>(0)?,
                row.get::<_, String>(1)?,
                row.get::<_, Option<i32>>(2)?,
            ))
        })?;
        rows.collect::<Result<Vec<_>, _>>().map_err(DbError::from)
    }

    /// Updates `doi`, `abstract_text`, and `global_citations` (only where currently empty/NULL)
    /// for a single `references_graph` row identified by `(source_doc_id, ref_id)`.
    pub fn update_external_reference_by_id(
        &self,
        source_doc_id: &str,
        ref_id: &str,
        meta: &crate::openalex::OpenAlexMetadata,
    ) -> Result<usize, DbError> {
        let doi = meta
            .doi
            .as_deref()
            .map(crate::model::normalize_doi)
            .filter(|d| d.starts_with("10."));
        let abs = meta
            .abstract_text
            .as_deref()
            .map(str::trim)
            .filter(|s| !s.is_empty());
        if doi.is_none() && abs.is_none() && meta.global_citations.is_none() {
            return Ok(0);
        }
        let conn = self.conn.lock().unwrap();
        let changes = conn.execute(
            "UPDATE references_graph
             SET doi = COALESCE(NULLIF(TRIM(doi), ''), ?3),
                 abstract_text = COALESCE(NULLIF(TRIM(abstract_text), ''), ?4),
                 global_citations = COALESCE(global_citations, ?5)
             WHERE source_document_id = ?1 AND id = ?2",
            params![source_doc_id, ref_id, doi, abs, meta.global_citations],
        )?;
        Ok(changes)
    }

    /// Marks a library document as having been expanded via OpenAlex `referenced_works`.
    pub fn mark_document_graph_expanded(&self, doc_id: &str) -> Result<(), DbError> {
        let conn = self.conn.lock().unwrap();
        conn.execute(
            "UPDATE documents SET graph_expanded_at = datetime('now') WHERE id = ?1",
            params![doc_id],
        )?;
        Ok(())
    }

    /// Updates a document's `created_at` timestamp (e.g. to preserve the original "Added" date when merging records).
    pub fn set_created_at(&self, id: &str, created_at: &str) -> Result<(), DbError> {
        let conn = self.conn.lock().unwrap();
        conn.execute(
            "UPDATE documents SET created_at = ?1 WHERE id = ?2",
            params![created_at, id],
        )?;
        Ok(())
    }

    /// Deletes a document by ID and removes its entry from the FTS5 fulltext index.
    pub fn delete_document(&self, id: &str) -> Result<bool, DbError> {
        let mut conn = self.conn.lock().unwrap();
        let tx = conn.transaction_with_behavior(rusqlite::TransactionBehavior::Immediate)?;
        let _ = tx.execute("DELETE FROM documents_fts WHERE id = ?1", params![id]);
        let rows = tx.execute("DELETE FROM documents WHERE id = ?1", params![id])?;
        tx.commit()?;
        Ok(rows > 0)
    }

    /// Runs `PRAGMA optimize;` to refresh SQLite query planner statistics.
    pub fn optimize(&self) -> Result<(), DbError> {
        let conn = self.conn.lock().unwrap();
        conn.execute_batch("PRAGMA optimize;")?;
        Ok(())
    }

    /// Vacuums the database to reclaim free pages and defragment disk storage.
    pub fn vacuum(&self) -> Result<(), DbError> {
        let conn = self.conn.lock().unwrap();
        conn.execute_batch("VACUUM;")?;
        Ok(())
    }
}

mod search;

#[cfg(test)]
mod tests;
