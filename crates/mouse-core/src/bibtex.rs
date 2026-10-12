use crate::model::{CitationStyle, Document};

/// Formats a document into BibTeX string.
pub fn generate_bibtex(doc: &Document) -> String {
    doc.to_bibtex()
}

/// Formats a document into human-readable citation (APA, IEEE, Chicago, MLA).
pub fn generate_formatted_citation(doc: &Document, style: CitationStyle) -> String {
    doc.to_formatted_citation(style)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::model::{Author, DocumentFile, FileRole, FulltextFormat, ProcessingStatus};
    use std::path::PathBuf;

    #[test]
    fn test_bibtex_generation() {
        let p = PathBuf::from("/tmp/paper.pdf");
        let doc = Document {
            id: "test1".to_string(),
            file_path: p.clone(),
            file_name: "paper.pdf".to_string(),
            title: "Attention Is All You Need".to_string(),
            authors: vec![Author::parse("Vaswani"), Author::parse("Shazeer")],
            has_et_al: false,
            publication_date: Some("2017".to_string()),
            year: Some(2017),
            venue: Some("NeurIPS".to_string()),
            venue_short: Some("NeurIPS".to_string()),
            author_keywords: vec![],
            publisher: None,
            doi: Some("10.1234/test".to_string()),
            arxiv_id: Some("1706.03762".to_string()),
            journal: Some("NeurIPS".to_string()),
            volume: Some("30".to_string()),
            pages: None,
            abstract_text: None,
            text_content: None,
            fulltext_content: None,
            fulltext_format: FulltextFormat::None,
            pdftotext_content: None,
            tex_content: None,
            decompiled_content: None,
            references: vec![],
            files: vec![DocumentFile {
                path: p,
                role: FileRole::Canonical,
                file_size_bytes: 1024,
            }],
            tags: vec![],
            file_size_bytes: 1024,
            duplicate_paths: vec![],
            simhash: None,
            processing_status: ProcessingStatus::Unprocessed,
        };

        let bib = generate_bibtex(&doc);
        assert!(bib.contains("@article{vaswani2017attention,"));
        assert!(bib.contains("title   = {Attention Is All You Need},"));
        assert!(bib.contains("author  = {Vaswani and Shazeer},"));
        assert!(bib.contains("year    = {2017},"));
        assert!(bib.contains("eprint  = {1706.03762},"));
    }

    #[test]
    fn test_citation_styles() {
        let p = PathBuf::from("/tmp/paper.pdf");
        let doc = Document {
            id: "test2".to_string(),
            file_path: p.clone(),
            file_name: "paper.pdf".to_string(),
            title: "Attention Is All You Need".to_string(),
            authors: vec![Author::parse("Vaswani"), Author::parse("Shazeer")],
            has_et_al: false,
            publication_date: Some("2017".to_string()),
            year: Some(2017),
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
            pdftotext_content: None,
            tex_content: None,
            decompiled_content: None,
            references: vec![],
            files: vec![DocumentFile {
                path: p,
                role: FileRole::Canonical,
                file_size_bytes: 1024,
            }],
            tags: vec![],
            file_size_bytes: 1024,
            duplicate_paths: vec![],
            simhash: None,
            processing_status: ProcessingStatus::Unprocessed,
        };

        let apa = generate_formatted_citation(&doc, CitationStyle::Apa);
        assert_eq!(apa, "Vaswani & Shazeer (2017). Attention Is All You Need.");

        let ieee = generate_formatted_citation(&doc, CitationStyle::Ieee);
        assert_eq!(
            ieee,
            "Vaswani & Shazeer, \"Attention Is All You Need,\" 2017."
        );
    }
}
