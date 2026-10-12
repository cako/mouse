use crate::model::{Author, Document, DocumentFile, FileRole, FulltextFormat, ProcessingStatus, ReferenceNode};
use rusqlite::{params, Connection, OptionalExtension};
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};

#[derive(Debug)]
pub enum DbError {
    Sqlite(rusqlite::Error),
    Io(std::io::Error),
    Json(serde_json::Error),
}

impl std::fmt::Display for DbError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            DbError::Sqlite(e) => write!(f, "SQLite error: {e}"),
            DbError::Io(e) => write!(f, "IO error: {e}"),
            DbError::Json(e) => write!(f, "JSON serialization error: {e}"),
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

#[derive(Clone)]
pub struct Database {
    conn: Arc<Mutex<Connection>>,
    db_path: Option<PathBuf>,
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
        let path = if let Some(home) = std::env::var_os("HOME") {
            let p = PathBuf::from(home).join(".mouse").join("mouse.db");
            p
        } else {
            PathBuf::from("./mouse.db")
        };
        Self::open(path)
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
                journal TEXT,
                volume TEXT,
                pages TEXT,
                abstract_text TEXT,
                fulltext_content TEXT,
                fulltext_format TEXT NOT NULL DEFAULT 'None',
                tags TEXT,
                file_size_bytes INTEGER NOT NULL DEFAULT 0,
                duplicate_paths TEXT,
                simhash INTEGER,
                processing_status TEXT NOT NULL DEFAULT 'Unprocessed',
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
                id TEXT PRIMARY KEY,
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
                FOREIGN KEY(source_document_id) REFERENCES documents(id) ON DELETE CASCADE
            );

            CREATE INDEX IF NOT EXISTS idx_docs_doi ON documents(doi);
            CREATE INDEX IF NOT EXISTS idx_docs_arxiv ON documents(arxiv_id);
            CREATE INDEX IF NOT EXISTS idx_docs_simhash ON documents(simhash);
            CREATE INDEX IF NOT EXISTS idx_ref_source ON references_graph(source_document_id);
            CREATE INDEX IF NOT EXISTS idx_ref_resolved ON references_graph(resolved_document_id);
            CREATE INDEX IF NOT EXISTS idx_ref_simhash ON references_graph(simhash);
            CREATE INDEX IF NOT EXISTS idx_files_doc ON document_files(document_id);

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
        let _ = conn.execute("ALTER TABLE references_graph ADD COLUMN venue_short TEXT", []);
        let _ = conn.execute("ALTER TABLE references_graph ADD COLUMN simhash INTEGER", []);
        let _ = conn.execute("ALTER TABLE documents ADD COLUMN processing_status TEXT", []);

        Ok(())
    }

    /// Upserts a Document, its authors, files, keywords, and reference graph nodes into SQLite.
    pub fn upsert_document(&self, doc: &Document) -> Result<(), DbError> {
        let mut conn = self.conn.lock().unwrap();
        let tx = conn.transaction_with_behavior(rusqlite::TransactionBehavior::Immediate)?;

        let fulltext_fmt = match doc.fulltext_format {
            FulltextFormat::Tex => "Tex",
            FulltextFormat::Txt => "Txt",
            FulltextFormat::None => "None",
        };

        let tags_json = serde_json::to_string(&doc.tags)?;
        let dup_json = serde_json::to_string(&doc.duplicate_paths)?;
        let doc_simhash = doc.simhash.unwrap_or_else(|| doc.calculate_simhash());

        tx.execute(
            "INSERT OR REPLACE INTO documents (
                id, file_path, file_name, title, has_et_al, publication_date, year, venue, venue_short, publisher,
                doi, arxiv_id, journal, volume, pages, abstract_text, fulltext_content,
                fulltext_format, tags, file_size_bytes, duplicate_paths, simhash, processing_status, updated_at
            ) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15, ?16, ?17, ?18, ?19, ?20, ?21, ?22, ?23, CURRENT_TIMESTAMP)",
            params![
                doc.id,
                doc.file_path.to_string_lossy(),
                doc.file_name,
                doc.title,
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
                doc.fulltext_content,
                fulltext_fmt,
                tags_json,
                doc.file_size_bytes as i64,
                dup_json,
                doc_simhash as i64,
                doc.status().as_str(),
            ],
        )?;

        // Keep SQLite FTS5 index in sync
        let _ = tx.execute("DELETE FROM documents_fts WHERE id = ?1", params![doc.id]);
        let _ = tx.execute(
            "INSERT INTO documents_fts (id, title, authors, abstract_text, fulltext_content, tags)
             VALUES (?1, ?2, ?3, ?4, ?5, ?6)",
            params![
                doc.id,
                doc.title,
                doc.display_authors(),
                doc.abstract_text,
                doc.fulltext_content,
                tags_json,
            ],
        );

        // Update authors
        tx.execute("DELETE FROM document_authors WHERE document_id = ?1", params![doc.id])?;
        for (pos, author) in doc.authors.iter().enumerate() {
            tx.execute(
                "INSERT INTO document_authors (document_id, position, first_name, last_name) VALUES (?1, ?2, ?3, ?4)",
                params![doc.id, pos as i32, author.first_name, author.last_name],
            )?;
        }

        // Update keywords
        tx.execute("DELETE FROM document_keywords WHERE document_id = ?1", params![doc.id])?;
        for kw in &doc.author_keywords {
            tx.execute(
                "INSERT INTO document_keywords (document_id, keyword) VALUES (?1, ?2)",
                params![doc.id, kw],
            )?;
        }

        // Update files
        tx.execute("DELETE FROM document_files WHERE document_id = ?1", params![doc.id])?;
        for file in &doc.files {
            let role_str = match file.role {
                FileRole::Canonical => "Canonical",
                FileRole::Supplementary => "Supplementary",
                FileRole::DecompiledTex => "DecompiledTex",
                FileRole::ExtractedTxt => "ExtractedTxt",
                FileRole::Duplicate => "Duplicate",
            };
            tx.execute(
                "INSERT INTO document_files (document_id, file_path, role, file_size_bytes) VALUES (?1, ?2, ?3, ?4)",
                params![doc.id, file.path.to_string_lossy(), role_str, file.file_size_bytes as i64],
            )?;
        }

        // Update references
        tx.execute("DELETE FROM references_graph WHERE source_document_id = ?1", params![doc.id])?;
        for r in &doc.references {
            let authors_json = serde_json::to_string(&r.authors)?;
            let ref_simhash = r.simhash.unwrap_or_else(|| r.calculate_simhash());
            tx.execute(
                "INSERT OR REPLACE INTO references_graph (
                    id, source_document_id, raw_citation, title, authors_json, year, venue, venue_short, doi, arxiv_id, resolved_document_id, simhash
                ) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12)",
                params![
                    r.id,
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
                ],
            )?;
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
                    fulltext_format, tags, file_size_bytes, duplicate_paths, simhash, processing_status
             FROM documents
             ORDER BY title ASC",
        )?;

        let rows = stmt.query_map([], |row| {
            let fulltext_fmt_str: String = row.get(17)?;
            let tags_json: Option<String> = row.get(18)?;
            let dup_json: Option<String> = row.get(20)?;
            let simhash_raw: Option<i64> = row.get(21)?;
            let proc_status_str: Option<String> = row.get(22).ok();

            let fulltext_format = match fulltext_fmt_str.as_str() {
                "Tex" => FulltextFormat::Tex,
                "Txt" => FulltextFormat::Txt,
                _ => FulltextFormat::None,
            };

            let tags: Vec<String> = tags_json.and_then(|s| serde_json::from_str(&s).ok()).unwrap_or_default();
            let duplicate_paths: Vec<PathBuf> = dup_json.and_then(|s| serde_json::from_str(&s).ok()).unwrap_or_default();
            let file_size: i64 = row.get(19)?;
            let processing_status = proc_status_str.as_deref().map(ProcessingStatus::from).unwrap_or(ProcessingStatus::Unprocessed);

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
                journal: row.get(12)?,
                volume: row.get(13)?,
                pages: row.get(14)?,
                abstract_text: row.get(15)?,
                text_content: row.get(16)?,
                fulltext_content: row.get(16)?,
                fulltext_format,
                authors: Vec::new(),
                author_keywords: Vec::new(),
                references: Vec::new(),
                files: Vec::new(),
                tags,
                file_size_bytes: file_size as u64,
                duplicate_paths,
                simhash: simhash_raw.map(|h| h as u64),
                processing_status,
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
                    fulltext_format, tags, file_size_bytes, duplicate_paths, simhash, processing_status
             FROM documents WHERE id = ?1",
        )?;

        let doc_opt = stmt.query_row(params![id], |row| {
            let fulltext_fmt_str: String = row.get(17)?;
            let tags_json: Option<String> = row.get(18)?;
            let dup_json: Option<String> = row.get(20)?;
            let simhash_raw: Option<i64> = row.get(21)?;
            let proc_status_str: Option<String> = row.get(22).ok();

            let fulltext_format = match fulltext_fmt_str.as_str() {
                "Tex" => FulltextFormat::Tex,
                "Txt" => FulltextFormat::Txt,
                _ => FulltextFormat::None,
            };

            let tags: Vec<String> = tags_json.and_then(|s| serde_json::from_str(&s).ok()).unwrap_or_default();
            let duplicate_paths: Vec<PathBuf> = dup_json.and_then(|s| serde_json::from_str(&s).ok()).unwrap_or_default();
            let file_size: i64 = row.get(19)?;
            let processing_status = proc_status_str.as_deref().map(ProcessingStatus::from).unwrap_or(ProcessingStatus::Unprocessed);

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
                journal: row.get(12)?,
                volume: row.get(13)?,
                pages: row.get(14)?,
                abstract_text: row.get(15)?,
                text_content: row.get(16)?,
                fulltext_content: row.get(16)?,
                fulltext_format,
                authors: Vec::new(),
                author_keywords: Vec::new(),
                references: Vec::new(),
                files: Vec::new(),
                tags,
                file_size_bytes: file_size as u64,
                duplicate_paths,
                simhash: simhash_raw.map(|h| h as u64),
                processing_status,
            })
        }).optional()?;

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

        // 2. Link references by matching arXiv ID
        let resolved_by_arxiv = tx.execute(
            "UPDATE references_graph
             SET resolved_document_id = (SELECT id FROM documents WHERE LOWER(documents.arxiv_id) = LOWER(references_graph.arxiv_id))
             WHERE resolved_document_id IS NULL AND arxiv_id IS NOT NULL AND EXISTS (
                 SELECT 1 FROM documents WHERE LOWER(documents.arxiv_id) = LOWER(references_graph.arxiv_id)
             )",
            [],
        )?;

        // 3. Link references by 64-bit SimHash Hamming distance <= 5
        let mut simhash_matches = Vec::new();
        {
            let mut ref_stmt = tx.prepare(
                "SELECT id, simhash FROM references_graph WHERE resolved_document_id IS NULL AND simhash IS NOT NULL"
            )?;
            let unresolved_refs: Vec<(String, u64)> = ref_stmt.query_map([], |row| {
                let id: String = row.get(0)?;
                let hash_i64: i64 = row.get(1)?;
                Ok((id, hash_i64 as u64))
            })?.filter_map(|r| r.ok()).collect();

            let mut doc_stmt = tx.prepare(
                "SELECT id, simhash FROM documents WHERE simhash IS NOT NULL"
            )?;
            let docs: Vec<(String, u64)> = doc_stmt.query_map([], |row| {
                let id: String = row.get(0)?;
                let hash_i64: i64 = row.get(1)?;
                Ok((id, hash_i64 as u64))
            })?.filter_map(|r| r.ok()).collect();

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

    fn fetch_authors_for_doc(&self, conn: &Connection, doc_id: &str) -> Result<Vec<Author>, DbError> {
        let mut stmt = conn.prepare(
            "SELECT first_name, last_name FROM document_authors WHERE document_id = ?1 ORDER BY position ASC",
        )?;
        let rows = stmt.query_map(params![doc_id], |row| {
            Ok(Author::new(row.get::<_, String>(0)?, row.get::<_, String>(1)?))
        })?;
        let mut authors = Vec::new();
        for a in rows {
            authors.push(a?);
        }
        Ok(authors)
    }

    fn fetch_keywords_for_doc(&self, conn: &Connection, doc_id: &str) -> Result<Vec<String>, DbError> {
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

    fn fetch_files_for_doc(&self, conn: &Connection, doc_id: &str) -> Result<Vec<DocumentFile>, DbError> {
        let mut stmt = conn.prepare(
            "SELECT file_path, role, file_size_bytes FROM document_files WHERE document_id = ?1",
        )?;
        let rows = stmt.query_map(params![doc_id], |row| {
            let role_str: String = row.get(1)?;
            let role = match role_str.as_str() {
                "Canonical" => FileRole::Canonical,
                "Supplementary" => FileRole::Supplementary,
                "DecompiledTex" => FileRole::DecompiledTex,
                "ExtractedTxt" => FileRole::ExtractedTxt,
                _ => FileRole::Duplicate,
            };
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

    fn fetch_references_for_doc(&self, conn: &Connection, doc_id: &str) -> Result<Vec<ReferenceNode>, DbError> {
        let mut stmt = conn.prepare(
            "SELECT id, raw_citation, title, authors_json, year, venue, venue_short, doi, arxiv_id, resolved_document_id, simhash
             FROM references_graph WHERE source_document_id = ?1",
        )?;
        let rows = stmt.query_map(params![doc_id], |row| {
            let authors_json: Option<String> = row.get(3)?;
            let authors: Vec<Author> = authors_json.and_then(|s| serde_json::from_str(&s).ok()).unwrap_or_default();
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
            })
        })?;
        let mut refs = Vec::new();
        for r in rows {
            refs.push(r?);
        }
        Ok(refs)
    }

    /// Full-text keyword/phrase search using SQLite FTS5 with BM25 relevance ranking.
    /// Matches against paper title, author names, abstract, full text, and tags.
    pub fn search_fulltext(&self, query: &str, limit: usize) -> Result<Vec<Document>, DbError> {
        let conn = self.conn.lock().unwrap();
        let mut stmt = conn.prepare(
            "SELECT d.id, d.file_path, d.file_name, d.title, d.has_et_al, d.publication_date, d.year,
                    d.venue, d.venue_short, d.publisher, d.doi, d.arxiv_id, d.journal, d.volume, d.pages,
                    d.abstract_text, d.fulltext_content, d.fulltext_format, d.tags, d.file_size_bytes,
                    d.duplicate_paths, d.simhash, d.processing_status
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

            let fulltext_format = match fulltext_fmt_str.as_str() {
                "Tex" => FulltextFormat::Tex,
                "Txt" => FulltextFormat::Txt,
                _ => FulltextFormat::None,
            };

            let tags: Vec<String> = tags_json.and_then(|s| serde_json::from_str(&s).ok()).unwrap_or_default();
            let duplicate_paths: Vec<PathBuf> = dup_json.and_then(|s| serde_json::from_str(&s).ok()).unwrap_or_default();
            let file_size: i64 = row.get(19)?;
            let processing_status = proc_status_str.as_deref().map(ProcessingStatus::from).unwrap_or(ProcessingStatus::Unprocessed);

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
                journal: row.get(12)?,
                volume: row.get(13)?,
                pages: row.get(14)?,
                abstract_text: row.get(15)?,
                text_content: row.get(16)?,
                fulltext_content: row.get(16)?,
                fulltext_format,
                authors: Vec::new(),
                author_keywords: Vec::new(),
                references: Vec::new(),
                files: Vec::new(),
                tags,
                file_size_bytes: file_size as u64,
                duplicate_paths,
                simhash: simhash_raw.map(|h| h as u64),
                processing_status,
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

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_sqlite_document_roundtrip() {
        let db = Database::open_in_memory().expect("open memory db");
        let doc = Document {
            id: "doc123".to_string(),
            file_path: PathBuf::from("/tmp/doc1.pdf"),
            file_name: "doc1.pdf".to_string(),
            title: "Test Attention Paper".to_string(),
            authors: vec![Author::new("Ashish", "Vaswani"), Author::new("Noam", "Shazeer")],
            has_et_al: false,
            publication_date: Some("2017-06-12".to_string()),
            year: Some(2017),
            venue: Some("Advances in Neural Information Processing Systems".to_string()),
            venue_short: Some("NeurIPS".to_string()),
            author_keywords: vec!["Transformers".to_string(), "Attention".to_string()],
            publisher: Some("NeurIPS Foundation".to_string()),
            doi: Some("10.1234/test".to_string()),
            arxiv_id: Some("1706.03762".to_string()),
            journal: Some("NeurIPS".to_string()),
            volume: None,
            pages: None,
            abstract_text: Some("We introduce the Transformer architecture...".to_string()),
            text_content: Some("Full content...".to_string()),
            fulltext_content: Some("Full content...".to_string()),
            fulltext_format: FulltextFormat::Tex,
            references: vec![ReferenceNode {
                id: "ref1".to_string(),
                raw_citation: Some("Bahdanau et al 2014".to_string()),
                title: Some("Neural Machine Translation".to_string()),
                authors: vec![Author::new("Dzmitry", "Bahdanau")],
                year: Some(2014),
                venue: Some("International Conference on Learning Representations".to_string()),
                venue_short: Some("ICLR".to_string()),
                doi: Some("10.1234/bahdanau".to_string()),
                arxiv_id: None,
                resolved_document_id: None,
                simhash: None,
            }],
            files: vec![
                DocumentFile {
                    path: PathBuf::from("/tmp/doc1.pdf"),
                    role: FileRole::Canonical,
                    file_size_bytes: 5000,
                },
                DocumentFile {
                    path: PathBuf::from("/tmp/doc1_supp.pdf"),
                    role: FileRole::Supplementary,
                    file_size_bytes: 2000,
                },
            ],
            tags: vec!["ai".to_string()],
            file_size_bytes: 5000,
            duplicate_paths: vec![],
            simhash: None,
            processing_status: ProcessingStatus::Unprocessed,
        };

        db.upsert_document(&doc).expect("upsert doc");
        assert_eq!(db.count_documents().unwrap(), 1);

        let retrieved = db.get_document("doc123").expect("get doc").expect("exists");
        assert_eq!(retrieved.title, "Test Attention Paper");
        assert_eq!(retrieved.venue_short.as_deref(), Some("NeurIPS"));
        assert!(retrieved.simhash.is_some());
        assert_eq!(retrieved.authors.len(), 2);
        assert_eq!(retrieved.authors[0].first_name, "Ashish");
        assert_eq!(retrieved.authors[0].last_name, "Vaswani");
        assert_eq!(retrieved.files.len(), 2);
        assert_eq!(retrieved.references.len(), 1);
        assert_eq!(retrieved.references[0].venue_short.as_deref(), Some("ICLR"));
        assert_eq!(retrieved.references[0].title.as_deref(), Some("Neural Machine Translation"));
    }

    #[test]
    fn test_resolve_reference_edges() {
        let db = Database::open_in_memory().expect("open memory db");

        // Target Document 1: Matching by DOI
        let target_doc_doi = Document {
            id: "target_doi_doc".to_string(),
            file_path: PathBuf::from("/tmp/target1.pdf"),
            file_name: "target1.pdf".to_string(),
            title: "Target Paper One".to_string(),
            authors: vec![Author::new("First", "Author")],
            has_et_al: false,
            publication_date: Some("2020".to_string()),
            year: Some(2020),
            venue: Some("Geophysics".to_string()),
            venue_short: Some("Geophysics".to_string()),
            author_keywords: vec![],
            publisher: None,
            doi: Some("10.1190/target.doi.1".to_string()),
            arxiv_id: None,
            journal: None,
            volume: None,
            pages: None,
            abstract_text: None,
            text_content: None,
            fulltext_content: None,
            fulltext_format: FulltextFormat::None,
            references: vec![],
            files: vec![],
            tags: vec![],
            file_size_bytes: 100,
            duplicate_paths: vec![],
            simhash: None,
            processing_status: ProcessingStatus::Unprocessed,
        };

        // Target Document 2: Matching by arXiv ID
        let target_doc_arxiv = Document {
            id: "target_arxiv_doc".to_string(),
            file_path: PathBuf::from("/tmp/target2.pdf"),
            file_name: "target2.pdf".to_string(),
            title: "Target Paper Two".to_string(),
            authors: vec![Author::new("Second", "Author")],
            has_et_al: false,
            publication_date: Some("2021".to_string()),
            year: Some(2021),
            venue: Some("arXiv".to_string()),
            venue_short: Some("arXiv".to_string()),
            author_keywords: vec![],
            publisher: None,
            doi: None,
            arxiv_id: Some("2101.99999".to_string()),
            journal: None,
            volume: None,
            pages: None,
            abstract_text: None,
            text_content: None,
            fulltext_content: None,
            fulltext_format: FulltextFormat::None,
            references: vec![],
            files: vec![],
            tags: vec![],
            file_size_bytes: 100,
            duplicate_paths: vec![],
            simhash: None,
            processing_status: ProcessingStatus::Unprocessed,
        };

        // Target Document 3: Matching by SimHash (no DOI, no arXiv)
        let target_doc_simhash = Document {
            id: "target_simhash_doc".to_string(),
            file_path: PathBuf::from("/tmp/target3.pdf"),
            file_name: "target3.pdf".to_string(),
            title: "Variational Seismic Inversion Under Uncertainty".to_string(),
            authors: vec![Author::new("Andrew", "Curtis")],
            has_et_al: false,
            publication_date: Some("2018".to_string()),
            year: Some(2018),
            venue: Some("Geophysical Journal International".to_string()),
            venue_short: Some("Geophys. J. Int.".to_string()),
            author_keywords: vec![],
            publisher: None,
            doi: None,
            arxiv_id: None,
            journal: None,
            volume: None,
            pages: None,
            abstract_text: None,
            text_content: None,
            fulltext_content: None,
            fulltext_format: FulltextFormat::None,
            references: vec![],
            files: vec![],
            tags: vec![],
            file_size_bytes: 100,
            duplicate_paths: vec![],
            simhash: Some(crate::simhash::compute_paper_simhash("Variational Seismic Inversion Under Uncertainty", Some("Curtis"), Some(2018))),
            processing_status: ProcessingStatus::Unprocessed,
        };

        db.upsert_document(&target_doc_doi).unwrap();
        db.upsert_document(&target_doc_arxiv).unwrap();
        db.upsert_document(&target_doc_simhash).unwrap();

        // Source document with 3 references to the above targets
        let source_doc = Document {
            id: "source_doc".to_string(),
            file_path: PathBuf::from("/tmp/source.pdf"),
            file_name: "source.pdf".to_string(),
            title: "A Comprehensive Review".to_string(),
            authors: vec![Author::new("Reviewer", "One")],
            has_et_al: false,
            publication_date: Some("2023".to_string()),
            year: Some(2023),
            venue: None,
            venue_short: None,
            author_keywords: vec![],
            publisher: None,
            doi: None,
            arxiv_id: None,
            journal: None,
            volume: None,
            pages: None,
            abstract_text: None,
            text_content: None,
            fulltext_content: None,
            fulltext_format: FulltextFormat::None,
            references: vec![
                ReferenceNode {
                    id: "ref_doi".to_string(),
                    raw_citation: None,
                    title: Some("Target Paper One".to_string()),
                    authors: vec![Author::new("First", "Author")],
                    year: Some(2020),
                    venue: None,
                    venue_short: None,
                    doi: Some("10.1190/target.doi.1".to_string()),
                    arxiv_id: None,
                    resolved_document_id: None,
                    simhash: None,
                },
                ReferenceNode {
                    id: "ref_arxiv".to_string(),
                    raw_citation: None,
                    title: Some("Target Paper Two".to_string()),
                    authors: vec![Author::new("Second", "Author")],
                    year: Some(2021),
                    venue: None,
                    venue_short: None,
                    doi: None,
                    arxiv_id: Some("2101.99999".to_string()),
                    resolved_document_id: None,
                    simhash: None,
                },
                ReferenceNode {
                    id: "ref_simhash".to_string(),
                    raw_citation: None,
                    title: Some("Variational Seismic Inversion Under Uncertainty".to_string()),
                    authors: vec![Author::new("Andrew", "Curtis")],
                    year: Some(2018),
                    venue: None,
                    venue_short: None,
                    doi: None,
                    arxiv_id: None,
                    resolved_document_id: None,
                    simhash: Some(crate::simhash::compute_paper_simhash("Variational Seismic Inversion Under Uncertainty", Some("Curtis"), Some(2018))),
                },
            ],
            files: vec![],
            tags: vec![],
            file_size_bytes: 100,
            duplicate_paths: vec![],
            simhash: None,
            processing_status: ProcessingStatus::Unprocessed,
        };

        db.upsert_document(&source_doc).unwrap();

        // Resolve edges
        let resolved_count = db.resolve_reference_edges().expect("resolve edges");
        assert_eq!(resolved_count, 3, "All three references should be resolved to targets");

        // Verify in DB
        let retrieved_source = db.get_document("source_doc").unwrap().unwrap();
        assert_eq!(retrieved_source.references[0].resolved_document_id.as_deref(), Some("target_doi_doc"));
        assert_eq!(retrieved_source.references[1].resolved_document_id.as_deref(), Some("target_arxiv_doc"));
        assert_eq!(retrieved_source.references[2].resolved_document_id.as_deref(), Some("target_simhash_doc"));
    }

    #[test]
    fn test_sqlite_fulltext_and_cleanup() {
        let db = Database::open_in_memory().expect("open memory db");
        let doc = Document {
            id: "doc_fts_test".to_string(),
            file_path: PathBuf::from("/tmp/paper.pdf"),
            file_name: "paper.pdf".to_string(),
            title: "Deep Residual Learning for Image Recognition".to_string(),
            authors: vec![Author::new("Kaiming", "He"), Author::new("Xiangyu", "Zhang")],
            has_et_al: false,
            publication_date: Some("2016".to_string()),
            year: Some(2016),
            venue: Some("IEEE Conference on Computer Vision and Pattern Recognition".to_string()),
            venue_short: Some("CVPR".to_string()),
            author_keywords: vec!["Residual Networks".to_string(), "Deep Learning".to_string()],
            publisher: Some("IEEE".to_string()),
            doi: Some("10.1109/CVPR.2016.90".to_string()),
            arxiv_id: Some("1512.03385".to_string()),
            journal: None,
            volume: None,
            pages: None,
            abstract_text: Some("Deeper neural networks are more difficult to train. We present a residual learning framework...".to_string()),
            text_content: Some("We evaluate the residual nets on the ImageNet classification dataset.".to_string()),
            fulltext_content: Some("We evaluate the residual nets on the ImageNet classification dataset.".to_string()),
            fulltext_format: FulltextFormat::Txt,
            references: vec![],
            files: vec![],
            tags: vec!["vision".to_string()],
            file_size_bytes: 4096,
            duplicate_paths: vec![],
            simhash: None,
            processing_status: ProcessingStatus::Unprocessed,
        };

        db.upsert_document(&doc).unwrap();

        // 1. Search by title keyword (stemmed)
        let matches = db.search_fulltext("residual", 10).expect("fts query");
        assert_eq!(matches.len(), 1);
        assert_eq!(matches[0].id, "doc_fts_test");

        // 2. Search by author surname
        let author_matches = db.search_fulltext("Kaiming", 10).expect("author fts query");
        assert_eq!(author_matches.len(), 1);

        // 3. Search by phrase
        let phrase_matches = db.search_fulltext("\"ImageNet classification\"", 10).expect("phrase fts query");
        assert_eq!(phrase_matches.len(), 1);

        // 4. Optimize and vacuum
        db.optimize().expect("optimize");
        db.vacuum().expect("vacuum");

        // 5. Delete document and ensure removed from FTS
        let deleted = db.delete_document("doc_fts_test").expect("delete");
        assert!(deleted);
        assert_eq!(db.count_documents().unwrap(), 0);
        let after_delete = db.search_fulltext("residual", 10).expect("fts query after delete");
        assert_eq!(after_delete.len(), 0);
    }

    #[test]
    fn test_processing_status_roundtrip() {
        let db = Database::open_in_memory().expect("open memory db");

        // 1. Unprocessed simple PDF
        let raw_doc = Document {
            id: "doc_raw".to_string(),
            file_path: PathBuf::from("/tmp/simple.pdf"),
            file_name: "simple.pdf".to_string(),
            title: "simple".to_string(),
            authors: vec![Author::parse("Unknown")],
            has_et_al: false,
            publication_date: None,
            year: None,
            venue: None,
            venue_short: None,
            author_keywords: vec![],
            publisher: None,
            doi: None,
            arxiv_id: None,
            journal: None,
            volume: None,
            pages: None,
            abstract_text: None,
            text_content: None,
            fulltext_content: None,
            fulltext_format: FulltextFormat::None,
            references: vec![],
            files: vec![],
            tags: vec![],
            file_size_bytes: 1024,
            duplicate_paths: vec![],
            simhash: None,
            processing_status: ProcessingStatus::Unprocessed,
        };
        db.upsert_document(&raw_doc).unwrap();

        // 2. Enriched document
        let enriched_doc = Document {
            id: "doc_enriched".to_string(),
            file_path: PathBuf::from("/tmp/enriched.pdf"),
            file_name: "enriched.pdf".to_string(),
            title: "Attention Is All You Need".to_string(),
            authors: vec![Author::new("Ashish", "Vaswani")],
            has_et_al: false,
            publication_date: Some("2017".to_string()),
            year: Some(2017),
            venue: Some("arXiv".to_string()),
            venue_short: Some("arXiv".to_string()),
            author_keywords: vec!["Transformer".to_string()],
            publisher: Some("arXiv".to_string()),
            doi: None,
            arxiv_id: Some("1706.03762".to_string()),
            journal: None,
            volume: None,
            pages: None,
            abstract_text: Some("The dominant sequence transduction models are based on complex recurrent...".to_string()),
            text_content: Some("Full text here".to_string()),
            fulltext_content: Some("Full text here".to_string()),
            fulltext_format: FulltextFormat::Tex,
            references: vec![],
            files: vec![],
            tags: vec![],
            file_size_bytes: 2048,
            duplicate_paths: vec![],
            simhash: Some(123456),
            processing_status: ProcessingStatus::Enriched,
        };
        db.upsert_document(&enriched_doc).unwrap();

        let retrieved_raw = db.get_document("doc_raw").unwrap().unwrap();
        assert_eq!(retrieved_raw.processing_status, ProcessingStatus::Unprocessed);
        assert!(retrieved_raw.is_unprocessed());
        assert!(!retrieved_raw.is_enriched());

        let retrieved_enriched = db.get_document("doc_enriched").unwrap().unwrap();
        assert_eq!(retrieved_enriched.processing_status, ProcessingStatus::Enriched);
        assert!(retrieved_enriched.is_enriched());
        assert!(!retrieved_enriched.is_unprocessed());

        let all = db.get_all_documents().unwrap();
        assert_eq!(all.len(), 2);
    }
}
