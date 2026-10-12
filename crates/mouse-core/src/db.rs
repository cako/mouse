use crate::model::{Author, Document, DocumentFile, FileRole, FulltextFormat, ReferenceNode};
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
            PRAGMA foreign_keys = ON;

            CREATE TABLE IF NOT EXISTS documents (
                id TEXT PRIMARY KEY,
                file_path TEXT NOT NULL,
                file_name TEXT NOT NULL,
                title TEXT NOT NULL,
                has_et_al INTEGER NOT NULL DEFAULT 0,
                publication_date TEXT,
                year INTEGER,
                venue TEXT,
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
                doi TEXT,
                arxiv_id TEXT,
                resolved_document_id TEXT,
                FOREIGN KEY(source_document_id) REFERENCES documents(id) ON DELETE CASCADE
            );

            CREATE INDEX IF NOT EXISTS idx_docs_doi ON documents(doi);
            CREATE INDEX IF NOT EXISTS idx_docs_arxiv ON documents(arxiv_id);
            CREATE INDEX IF NOT EXISTS idx_ref_source ON references_graph(source_document_id);
            CREATE INDEX IF NOT EXISTS idx_ref_resolved ON references_graph(resolved_document_id);
            CREATE INDEX IF NOT EXISTS idx_files_doc ON document_files(document_id);
            ",
        )?;

        Ok(())
    }

    /// Upserts a Document, its authors, files, keywords, and reference graph nodes into SQLite.
    pub fn upsert_document(&self, doc: &Document) -> Result<(), DbError> {
        let mut conn = self.conn.lock().unwrap();
        let tx = conn.transaction()?;

        let fulltext_fmt = match doc.fulltext_format {
            FulltextFormat::Tex => "Tex",
            FulltextFormat::Txt => "Txt",
            FulltextFormat::None => "None",
        };

        let tags_json = serde_json::to_string(&doc.tags)?;
        let dup_json = serde_json::to_string(&doc.duplicate_paths)?;

        tx.execute(
            "INSERT OR REPLACE INTO documents (
                id, file_path, file_name, title, has_et_al, publication_date, year, venue, publisher,
                doi, arxiv_id, journal, volume, pages, abstract_text, fulltext_content,
                fulltext_format, tags, file_size_bytes, duplicate_paths, updated_at
            ) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15, ?16, ?17, ?18, ?19, ?20, CURRENT_TIMESTAMP)",
            params![
                doc.id,
                doc.file_path.to_string_lossy(),
                doc.file_name,
                doc.title,
                doc.has_et_al as i32,
                doc.publication_date,
                doc.year,
                doc.venue,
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
            ],
        )?;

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
            tx.execute(
                "INSERT OR REPLACE INTO references_graph (
                    id, source_document_id, raw_citation, title, authors_json, year, venue, doi, arxiv_id, resolved_document_id
                ) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10)",
                params![
                    r.id,
                    doc.id,
                    r.raw_citation,
                    r.title,
                    authors_json,
                    r.year,
                    r.venue,
                    r.doi,
                    r.arxiv_id,
                    r.resolved_document_id,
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
            "SELECT id, file_path, file_name, title, has_et_al, publication_date, year, venue, publisher,
                    doi, arxiv_id, journal, volume, pages, abstract_text, fulltext_content,
                    fulltext_format, tags, file_size_bytes, duplicate_paths
             FROM documents
             ORDER BY title ASC",
        )?;

        let rows = stmt.query_map([], |row| {
            let fulltext_fmt_str: String = row.get(16)?;
            let tags_json: Option<String> = row.get(17)?;
            let dup_json: Option<String> = row.get(19)?;

            let fulltext_format = match fulltext_fmt_str.as_str() {
                "Tex" => FulltextFormat::Tex,
                "Txt" => FulltextFormat::Txt,
                _ => FulltextFormat::None,
            };

            let tags: Vec<String> = tags_json.and_then(|s| serde_json::from_str(&s).ok()).unwrap_or_default();
            let duplicate_paths: Vec<PathBuf> = dup_json.and_then(|s| serde_json::from_str(&s).ok()).unwrap_or_default();
            let file_size: i64 = row.get(18)?;

            Ok(Document {
                id: row.get(0)?,
                file_path: PathBuf::from(row.get::<_, String>(1)?),
                file_name: row.get(2)?,
                title: row.get(3)?,
                has_et_al: row.get::<_, i32>(4)? != 0,
                publication_date: row.get(5)?,
                year: row.get(6)?,
                venue: row.get(7)?,
                publisher: row.get(8)?,
                doi: row.get(9)?,
                arxiv_id: row.get(10)?,
                journal: row.get(11)?,
                volume: row.get(12)?,
                pages: row.get(13)?,
                abstract_text: row.get(14)?,
                text_content: row.get(15)?,
                fulltext_content: row.get(15)?,
                fulltext_format,
                authors: Vec::new(),
                author_keywords: Vec::new(),
                references: Vec::new(),
                files: Vec::new(),
                tags,
                file_size_bytes: file_size as u64,
                duplicate_paths,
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
            "SELECT id, file_path, file_name, title, has_et_al, publication_date, year, venue, publisher,
                    doi, arxiv_id, journal, volume, pages, abstract_text, fulltext_content,
                    fulltext_format, tags, file_size_bytes, duplicate_paths
             FROM documents WHERE id = ?1",
        )?;

        let doc_opt = stmt.query_row(params![id], |row| {
            let fulltext_fmt_str: String = row.get(16)?;
            let tags_json: Option<String> = row.get(17)?;
            let dup_json: Option<String> = row.get(19)?;

            let fulltext_format = match fulltext_fmt_str.as_str() {
                "Tex" => FulltextFormat::Tex,
                "Txt" => FulltextFormat::Txt,
                _ => FulltextFormat::None,
            };

            let tags: Vec<String> = tags_json.and_then(|s| serde_json::from_str(&s).ok()).unwrap_or_default();
            let duplicate_paths: Vec<PathBuf> = dup_json.and_then(|s| serde_json::from_str(&s).ok()).unwrap_or_default();
            let file_size: i64 = row.get(18)?;

            Ok(Document {
                id: row.get(0)?,
                file_path: PathBuf::from(row.get::<_, String>(1)?),
                file_name: row.get(2)?,
                title: row.get(3)?,
                has_et_al: row.get::<_, i32>(4)? != 0,
                publication_date: row.get(5)?,
                year: row.get(6)?,
                venue: row.get(7)?,
                publisher: row.get(8)?,
                doi: row.get(9)?,
                arxiv_id: row.get(10)?,
                journal: row.get(11)?,
                volume: row.get(12)?,
                pages: row.get(13)?,
                abstract_text: row.get(14)?,
                text_content: row.get(15)?,
                fulltext_content: row.get(15)?,
                fulltext_format,
                authors: Vec::new(),
                author_keywords: Vec::new(),
                references: Vec::new(),
                files: Vec::new(),
                tags,
                file_size_bytes: file_size as u64,
                duplicate_paths,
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
    pub fn resolve_reference_edges(&self) -> Result<usize, DbError> {
        let mut conn = self.conn.lock().unwrap();
        let tx = conn.transaction()?;

        // Link references by matching DOI
        let resolved_by_doi = tx.execute(
            "UPDATE references_graph
             SET resolved_document_id = (SELECT id FROM documents WHERE LOWER(documents.doi) = LOWER(references_graph.doi))
             WHERE resolved_document_id IS NULL AND doi IS NOT NULL AND EXISTS (
                 SELECT 1 FROM documents WHERE LOWER(documents.doi) = LOWER(references_graph.doi)
             )",
            [],
        )?;

        // Link references by matching arXiv ID
        let resolved_by_arxiv = tx.execute(
            "UPDATE references_graph
             SET resolved_document_id = (SELECT id FROM documents WHERE LOWER(documents.arxiv_id) = LOWER(references_graph.arxiv_id))
             WHERE resolved_document_id IS NULL AND arxiv_id IS NOT NULL AND EXISTS (
                 SELECT 1 FROM documents WHERE LOWER(documents.arxiv_id) = LOWER(references_graph.arxiv_id)
             )",
            [],
        )?;

        tx.commit()?;
        Ok(resolved_by_doi + resolved_by_arxiv)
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
            "SELECT id, raw_citation, title, authors_json, year, venue, doi, arxiv_id, resolved_document_id
             FROM references_graph WHERE source_document_id = ?1",
        )?;
        let rows = stmt.query_map(params![doc_id], |row| {
            let authors_json: Option<String> = row.get(3)?;
            let authors: Vec<Author> = authors_json.and_then(|s| serde_json::from_str(&s).ok()).unwrap_or_default();
            Ok(ReferenceNode {
                id: row.get(0)?,
                raw_citation: row.get(1)?,
                title: row.get(2)?,
                authors,
                year: row.get(4)?,
                venue: row.get(5)?,
                doi: row.get(6)?,
                arxiv_id: row.get(7)?,
                resolved_document_id: row.get(8)?,
            })
        })?;
        let mut refs = Vec::new();
        for r in rows {
            refs.push(r?);
        }
        Ok(refs)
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
            venue: Some("NeurIPS".to_string()),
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
                venue: Some("ICLR".to_string()),
                doi: Some("10.1234/bahdanau".to_string()),
                arxiv_id: None,
                resolved_document_id: None,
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
        };

        db.upsert_document(&doc).expect("upsert doc");
        assert_eq!(db.count_documents().unwrap(), 1);

        let retrieved = db.get_document("doc123").expect("get doc").expect("exists");
        assert_eq!(retrieved.title, "Test Attention Paper");
        assert_eq!(retrieved.authors.len(), 2);
        assert_eq!(retrieved.authors[0].first_name, "Ashish");
        assert_eq!(retrieved.authors[0].last_name, "Vaswani");
        assert_eq!(retrieved.files.len(), 2);
        assert_eq!(retrieved.references.len(), 1);
        assert_eq!(retrieved.references[0].title.as_deref(), Some("Neural Machine Translation"));
    }
}
