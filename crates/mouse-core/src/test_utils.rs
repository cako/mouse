use crate::model::{
    Author, Document, DocumentFile, DocumentType, FileRole, FulltextFormat, ProcessingStatus,
    ReferenceNode,
};
use std::path::PathBuf;

/// Creates a mock `Author` for unit tests and fixtures.
pub fn mock_author(first: impl Into<String>, last: impl Into<String>) -> Author {
    Author::new(first, last)
}

/// Creates a mock `DocumentFile` for testing.
pub fn mock_file(path: impl Into<PathBuf>, role: FileRole, file_size_bytes: u64) -> DocumentFile {
    DocumentFile {
        path: path.into(),
        role,
        file_size_bytes,
    }
}

/// Creates a mock `ReferenceNode` for testing citation resolution and graph edges.
pub fn mock_reference(id: impl Into<String>, title: impl Into<String>) -> ReferenceNode {
    ReferenceNode {
        id: id.into(),
        raw_citation: None,
        title: Some(title.into()),
        authors: vec![Author::new("RefFirst", "RefLast")],
        year: Some(2020),
        venue: None,
        venue_short: None,
        doi: None,
        arxiv_id: None,
        resolved_document_id: None,
        simhash: None,
        abstract_text: None,
        global_citations: None,
    }
}

/// Creates a base `Document` populated with minimal valid defaults for testing.
/// Tests can override specific fields as needed.
pub fn mock_document(id: impl Into<String>, title: impl Into<String>) -> Document {
    let id_str = id.into();
    let title_str = title.into();
    Document {
        id: id_str.clone(),
        file_path: PathBuf::from(format!("/tmp/{id_str}.pdf")),
        file_name: format!("{id_str}.pdf"),
        title: title_str,
        authors: vec![Author::new("Test", "Author")],
        has_et_al: false,
        publication_date: Some("2024".to_string()),
        year: Some(2024),
        venue: Some("Test Conference".to_string()),
        venue_short: Some("TC".to_string()),
        author_keywords: vec![],
        publisher: None,
        doi: None,
        arxiv_id: None,
        isbn: None,
        journal: None,
        volume: None,
        pages: None,
        abstract_text: None,
        text_content: None,
        fulltext_content: None,
        fulltext_format: FulltextFormat::None,
        pdftotext_content: None,
        tex_content: None,
        decompiled_content: None,
        references: vec![],
        files: vec![],
        tags: vec![],
        file_size_bytes: 1024,
        duplicate_paths: vec![],
        simhash: None,
        processing_status: ProcessingStatus::Unprocessed,
        document_type: DocumentType::Document,
        created_at: None,
    }
}
