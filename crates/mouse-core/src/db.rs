use crate::model::{
    Author, Document, DocumentFile, DocumentType, FileRole, FulltextFormat, ProcessingStatus,
    ReferenceNode,
};
use regex::Regex;
use rusqlite::{params, Connection, OptionalExtension};
use std::path::{Path, PathBuf};
use std::sync::{Arc, LazyLock, Mutex};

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

        // Data sanitization migrations for speaker asterisks and HTML entities
        let _ = conn.execute(
            "UPDATE document_authors SET 
                last_name = TRIM(REPLACE(last_name, '*', '')),
                first_name = TRIM(REPLACE(first_name, '*', ''))
             WHERE last_name LIKE '%*%' OR first_name LIKE '%*%'",
            [],
        );
        let _ = conn.execute(
            "UPDATE documents SET 
                venue = REPLACE(REPLACE(venue, '&amp;', '&'), '&amp ', '& '),
                title = REPLACE(REPLACE(title, '&amp;', '&'), '&amp ', '& ')
             WHERE venue LIKE '%&amp%' OR title LIKE '%&amp%'",
            [],
        );
        let _ = conn.execute(
            "UPDATE references_graph SET 
                venue = REPLACE(REPLACE(venue, '&amp;', '&'), '&amp ', '& '),
                title = REPLACE(REPLACE(title, '&amp;', '&'), '&amp ', '& ')
             WHERE venue LIKE '%&amp%' OR title LIKE '%&amp%'",
            [],
        );
        let _ = conn.execute(
            "UPDATE documents SET 
                venue_short = 'IMAGE'
             WHERE (venue = 'International Meeting for Applied Geoscience & Energy' 
                    OR venue = 'International Meeting for Applied Geoscience &amp; Energy')
               AND (venue_short IS NULL OR venue_short = '')",
            [],
        );
        let _ = conn.execute(
            "UPDATE references_graph SET 
                venue_short = 'IMAGE'
             WHERE (venue = 'International Meeting for Applied Geoscience & Energy' 
                    OR venue = 'International Meeting for Applied Geoscience &amp; Energy')
               AND (venue_short IS NULL OR venue_short = '')",
            [],
        );

        // Self-healing migration for font-encoding glyph corruption / unprintable control characters
        static MENDELEY_RE: LazyLock<Regex> = LazyLock::new(|| {
            Regex::new(r"^(?P<authors>.+?)\s*-\s*(?P<year>\d{4})\s*-\s*(?P<title>.+?)(?:\.pdf)?$")
                .unwrap()
        });

        let mut repairs = Vec::new();
        {
            let mut stmt = conn.prepare("SELECT id, file_name, title FROM documents")?;
            let rows = stmt.query_map([], |row| {
                Ok((
                    row.get::<_, String>(0)?,
                    row.get::<_, String>(1)?,
                    row.get::<_, String>(2)?,
                ))
            })?;

            for row in rows.flatten() {
                let (id, file_name, title) = row;
                if crate::text_utils::contains_unprintable_or_control(&title)
                    || !crate::text_utils::is_plausible_title(&title)
                {
                    let stem = file_name.strip_suffix(".pdf").unwrap_or(&file_name);
                    if let Some(caps) = MENDELEY_RE.captures(stem) {
                        let new_title = caps.name("title").map(|m| m.as_str()).unwrap_or(&title);
                        let clean = crate::metadata_engine::clean_title(new_title);
                        let authors_raw = caps
                            .name("authors")
                            .map(|m| m.as_str())
                            .unwrap_or("Unknown");
                        let parsed_authors = crate::scanner::parse_authors_string(authors_raw);
                        repairs.push((id, clean, parsed_authors));
                    }
                }
            }
        }

        for (id, clean_title, authors) in repairs {
            let _ = conn.execute(
                "UPDATE documents SET title = ?1, updated_at = CURRENT_TIMESTAMP WHERE id = ?2",
                rusqlite::params![clean_title, id],
            );
            let _ = conn.execute(
                "DELETE FROM document_authors WHERE document_id = ?1",
                rusqlite::params![id],
            );
            for (pos, author) in authors.iter().enumerate() {
                let _ = conn.execute(
                    "INSERT INTO document_authors (document_id, position, first_name, last_name) VALUES (?1, ?2, ?3, ?4)",
                    rusqlite::params![id, pos as i32, author.first_name, author.last_name],
                );
            }
        }

        // Clean any leftover corrupted rows in document_authors
        let mut corrupted_author_ids = Vec::new();
        {
            let mut stmt_a = conn
                .prepare("SELECT id, document_id, first_name, last_name FROM document_authors")?;
            let author_rows = stmt_a.query_map([], |row| {
                Ok((
                    row.get::<_, i64>(0)?,
                    row.get::<_, String>(1)?,
                    row.get::<_, String>(2)?,
                    row.get::<_, String>(3)?,
                ))
            })?;
            for a_row in author_rows.flatten() {
                let (aid, _doc_id, first, last) = a_row;
                if crate::text_utils::contains_unprintable_or_control(&last)
                    || crate::text_utils::contains_unprintable_or_control(&first)
                    || !crate::text_utils::is_plausible_author_name(&last)
                {
                    corrupted_author_ids.push(aid);
                }
            }
        }

        for aid in corrupted_author_ids {
            let _ = conn.execute(
                "DELETE FROM document_authors WHERE id = ?1",
                rusqlite::params![aid],
            );
        }

        // If any document was left with 0 authors due to corrupt author deletion, heal from file_name
        let mut empty_author_docs = Vec::new();
        {
            let mut stmt_no_auth = conn.prepare(
                "SELECT d.id, d.file_name FROM documents d 
                 LEFT JOIN document_authors a ON d.id = a.document_id 
                 WHERE a.id IS NULL",
            )?;
            let rows = stmt_no_auth.query_map([], |row| {
                Ok((row.get::<_, String>(0)?, row.get::<_, String>(1)?))
            })?;
            for row in rows.flatten() {
                empty_author_docs.push(row);
            }
        }

        for (doc_id, file_name) in empty_author_docs {
            let stem = file_name.strip_suffix(".pdf").unwrap_or(&file_name);
            if let Some(caps) = MENDELEY_RE.captures(stem) {
                let authors_raw = caps
                    .name("authors")
                    .map(|m| m.as_str())
                    .unwrap_or("Unknown");
                let parsed_authors = crate::scanner::parse_authors_string(authors_raw);
                for (pos, author) in parsed_authors.iter().enumerate() {
                    let _ = conn.execute(
                        "INSERT INTO document_authors (document_id, position, first_name, last_name) VALUES (?1, ?2, ?3, ?4)",
                        rusqlite::params![doc_id, pos as i32, author.first_name, author.last_name],
                    );
                }
            } else {
                let _ = conn.execute(
                    "INSERT INTO document_authors (document_id, position, first_name, last_name) VALUES (?1, 0, '', 'Unknown')",
                    rusqlite::params![doc_id],
                );
            }
        }

        // --- 1. Deduplication Migration ---
        // Find duplicate documents sharing the same file_name (e.g. sample_articles symlinks vs Articles canonical paths)
        let mut dup_groups: std::collections::HashMap<
            String,
            Vec<(String, String, Option<String>)>,
        > = std::collections::HashMap::new();
        {
            let mut stmt =
                conn.prepare("SELECT id, file_path, file_name, duplicate_paths FROM documents")?;
            let rows = stmt.query_map([], |row| {
                Ok((
                    row.get::<_, String>(0)?,
                    row.get::<_, String>(1)?,
                    row.get::<_, String>(2)?,
                    row.get::<_, Option<String>>(3)?,
                ))
            })?;
            for row in rows.flatten() {
                let (id, file_path, file_name, dup_paths) = row;
                dup_groups
                    .entry(file_name)
                    .or_default()
                    .push((id, file_path, dup_paths));
            }
        }

        for (_file_name, mut group) in dup_groups {
            if group.len() > 1 {
                // Sort so canonical documents (e.g. in ~/Articles or absolute paths) come first
                group.sort_by(|a, b| {
                    let a_is_sample = a.1.contains("sample_articles") || a.1.starts_with("./");
                    let b_is_sample = b.1.contains("sample_articles") || b.1.starts_with("./");
                    a_is_sample.cmp(&b_is_sample).then_with(|| a.0.cmp(&b.0))
                });

                let (canonical_id, canonical_path, canonical_dup_json) = group.remove(0);
                let mut existing_dups: Vec<String> = canonical_dup_json
                    .as_deref()
                    .and_then(|s| serde_json::from_str(s).ok())
                    .unwrap_or_default();

                for (dup_id, dup_path, _) in group {
                    if !existing_dups.contains(&dup_path) && dup_path != canonical_path {
                        existing_dups.push(dup_path.clone());
                    }

                    // Remap citation graph edges from duplicate to canonical
                    let _ = conn.execute(
                        "UPDATE references_graph SET source_document_id = ?1 WHERE source_document_id = ?2",
                        rusqlite::params![canonical_id, dup_id],
                    );
                    let _ = conn.execute(
                        "UPDATE references_graph SET resolved_document_id = ?1 WHERE resolved_document_id = ?2",
                        rusqlite::params![canonical_id, dup_id],
                    );

                    // Delete duplicate document and associated rows
                    let _ = conn.execute(
                        "DELETE FROM document_authors WHERE document_id = ?1",
                        rusqlite::params![dup_id],
                    );
                    let _ = conn.execute(
                        "DELETE FROM document_files WHERE document_id = ?1",
                        rusqlite::params![dup_id],
                    );
                    let _ = conn.execute(
                        "DELETE FROM document_keywords WHERE document_id = ?1",
                        rusqlite::params![dup_id],
                    );
                    let _ = conn.execute(
                        "DELETE FROM documents_fts WHERE id = ?1",
                        rusqlite::params![dup_id],
                    );
                    let _ = conn.execute(
                        "DELETE FROM documents WHERE id = ?1",
                        rusqlite::params![dup_id],
                    );
                }

                if let Ok(new_dup_json) = serde_json::to_string(&existing_dups) {
                    let _ = conn.execute(
                        "UPDATE documents SET duplicate_paths = ?1, updated_at = CURRENT_TIMESTAMP WHERE id = ?2",
                        rusqlite::params![new_dup_json, canonical_id],
                    );
                }
            }
        }

        // --- 2. Venue Recovery Migration ---
        // For documents missing a venue, detect venue from text or known identifiers
        let mut venue_updates = Vec::new();
        {
            let mut stmt_ven = conn.prepare(
                "SELECT id, file_name, title, arxiv_id, publisher, pdftotext_content 
                 FROM documents 
                 WHERE venue IS NULL OR venue = ''",
            )?;
            let rows = stmt_ven.query_map([], |row| {
                Ok((
                    row.get::<_, String>(0)?,
                    row.get::<_, String>(1)?,
                    row.get::<_, String>(2)?,
                    row.get::<_, Option<String>>(3)?,
                    row.get::<_, Option<String>>(4)?,
                    row.get::<_, Option<String>>(5)?,
                ))
            })?;

            for row in rows.flatten() {
                let (id, file_name, title, arxiv_id, pub_opt, ft_opt) = row;
                let mut resolved_venue = None;

                // Priority 1: Check arXiv ID
                if arxiv_id.is_some() {
                    resolved_venue = Some((
                        "arXiv".to_string(),
                        Some("arXiv".to_string()),
                        Some("arXiv".to_string()),
                    ));
                }

                // Priority 2: Check text snippet using detect_venue_in_text
                if resolved_venue.is_none() {
                    if let Some(ref ft) = ft_opt {
                        if let Some(v) = crate::publisher::detect_venue_in_text(ft) {
                            let norm = crate::venue::normalize_venue(&v);
                            resolved_venue = Some((norm.name, norm.short_name, norm.publisher));
                        }
                    }
                }

                // Priority 3: SEG Expanded Abstracts / SEG publisher heuristics
                if resolved_venue.is_none() {
                    if let Some(ref p) = pub_opt {
                        if p.contains("SEG") || p.contains("Society of Exploration Geophysicists") {
                            let lower_title = title.to_lowercase();
                            let lower_file = file_name.to_lowercase();
                            if lower_title.contains("expanded abstracts")
                                || lower_file.contains("expanded abstracts")
                            {
                                resolved_venue = Some((
                                    "SEG Technical Program Expanded Abstracts".to_string(),
                                    Some("SEG Expanded Abstracts".to_string()),
                                    Some("Society of Exploration Geophysicists (SEG)".to_string()),
                                ));
                            }
                        }
                    }
                }

                if let Some((v_name, v_short, v_pub)) = resolved_venue {
                    venue_updates.push((id, v_name, v_short, v_pub));
                }
            }
        }

        for (id, v_name, v_short, v_pub) in venue_updates {
            let _ = conn.execute(
                "UPDATE documents SET 
                    venue = ?1,
                    venue_short = COALESCE(venue_short, ?2),
                    publisher = COALESCE(publisher, ?3),
                    updated_at = CURRENT_TIMESTAMP
                 WHERE id = ?4",
                rusqlite::params![v_name, v_short, v_pub, id],
            );
        }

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
            crate::metadata_engine::clean_title(
                doc.file_name.strip_suffix(".pdf").unwrap_or(&doc.file_name),
            )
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

        let display_authors = clean_authors
            .iter()
            .map(|a| a.full_name())
            .collect::<Vec<_>>()
            .join(", ");

        tx.execute(
            "INSERT OR REPLACE INTO documents (
                id, file_path, file_name, title, has_et_al, publication_date, year, venue, venue_short, publisher,
                doi, arxiv_id, journal, volume, pages, abstract_text, fulltext_content,
                fulltext_format, tags, file_size_bytes, duplicate_paths, simhash, processing_status,
                pdftotext_content, tex_content, decompiled_content, document_type, updated_at
            ) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15, ?16, ?17, ?18, ?19, ?20, ?21, ?22, ?23, ?24, ?25, ?26, ?27, CURRENT_TIMESTAMP)",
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
        tx.execute(
            "DELETE FROM references_graph WHERE source_document_id = ?1",
            params![doc.id],
        )?;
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
                    fulltext_format, tags, file_size_bytes, duplicate_paths, simhash, processing_status,
                    pdftotext_content, tex_content, decompiled_content, document_type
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
                    pdftotext_content, tex_content, decompiled_content, document_type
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

    fn fetch_references_for_doc(
        &self,
        conn: &Connection,
        doc_id: &str,
    ) -> Result<Vec<ReferenceNode>, DbError> {
        let mut stmt = conn.prepare(
            "SELECT id, raw_citation, title, authors_json, year, venue, venue_short, doi, arxiv_id, resolved_document_id, simhash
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
                    d.duplicate_paths, d.simhash, d.processing_status,
                    d.pdftotext_content, d.tex_content, d.decompiled_content, d.document_type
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
mod tests;
