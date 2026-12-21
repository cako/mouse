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
    use crate::model::{
        Author, DocumentFile, DocumentType, FileRole, FulltextFormat, ProcessingStatus,
    };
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
            isbn: None,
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
            document_type: DocumentType::JournalArticle,
            created_at: None,
        };

        let bib = generate_bibtex(&doc);
        assert!(bib.contains("@article{vaswani2017attention,"));
        assert!(bib.contains("title   = {Attention Is All You Need},"));
        assert!(bib.contains("author  = {Vaswani and Shazeer},"));
        assert!(bib.contains("year    = {2017},"));
        assert!(bib.contains("eprint  = {1706.03762},"));
    }

    #[test]
    fn test_bibtex_generation_document_types() {
        use crate::test_utils::mock_document;

        // Conference Proceedings
        let mut conf_doc = mock_document("conf1", "Graph Neural Networks");
        conf_doc.venue = Some("ICLR 2024".into());
        conf_doc.document_type = DocumentType::ConferenceProceedings;
        let bib_conf = generate_bibtex(&conf_doc);
        assert!(bib_conf.contains("@inproceedings{"));
        assert!(bib_conf.contains("booktitle = {ICLR 2024}"));

        // Thesis
        let mut thesis_doc = mock_document("thesis1", "Seismic Interferometry Ph.D. Thesis");
        thesis_doc.publisher = Some("Delft University of Technology".into());
        thesis_doc.document_type = DocumentType::Thesis;
        let bib_thesis = generate_bibtex(&thesis_doc);
        assert!(bib_thesis.contains("@phdthesis{"));
        assert!(bib_thesis.contains("school  = {Delft University of Technology}"));

        // Book Chapter
        let mut chapter_doc = mock_document("chap1", "Wavefield Inversion");
        chapter_doc.venue = Some("Handbook of Geophysical Exploration".into());
        chapter_doc.pages = Some("45-90".into());
        chapter_doc.document_type = DocumentType::BookChapter;
        let bib_chapter = generate_bibtex(&chapter_doc);
        assert!(bib_chapter.contains("@incollection{"));
        assert!(bib_chapter.contains("booktitle = {Handbook of Geophysical Exploration}"));
        assert!(bib_chapter.contains("pages   = {45-90}"));

        // Report
        let mut rep_doc = mock_document("rep1", "CWP Annual Project Report");
        rep_doc.publisher = Some("Center for Wave Phenomena".into());
        rep_doc.document_type = DocumentType::Report;
        let bib_rep = generate_bibtex(&rep_doc);
        assert!(bib_rep.contains("@techreport{"));
        assert!(bib_rep.contains("institution = {Center for Wave Phenomena}"));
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
            document_type: DocumentType::Document,
            created_at: None,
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
