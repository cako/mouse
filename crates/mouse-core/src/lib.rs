pub mod arxiv;
pub mod bibtex;
pub mod crossref;
pub mod db;
pub mod llm_extractor;
pub mod metadata_engine;
pub mod model;
pub mod publisher;
pub mod scanner;

pub use bibtex::{generate_bibtex, generate_formatted_citation};
pub use db::Database;
pub use metadata_engine::MetadataEngine;
pub use model::{Article, Author, CitationStyle, Document, DocumentFile, FileRole, FulltextFormat, ReferenceNode};
pub use publisher::normalize_publisher;
pub use scanner::{expand_tilde, parse_article_from_pdf_path, parse_document_from_pdf_path, LibraryScanner};
