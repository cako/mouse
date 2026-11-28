use super::*;
use crate::model::{Author, FileRole, FulltextFormat, ProcessingStatus, ReferenceNode};
use crate::test_utils::{mock_author, mock_document, mock_file};
use std::path::PathBuf;

#[test]
fn test_sqlite_document_roundtrip() {
    let db = Database::open_in_memory().expect("open memory db");
    let mut doc = mock_document("doc123", "Test Attention Paper");
    doc.file_path = PathBuf::from("/tmp/doc1.pdf");
    doc.file_name = "doc1.pdf".to_string();
    doc.authors = vec![
        mock_author("Ashish", "Vaswani"),
        mock_author("Noam", "Shazeer"),
    ];
    doc.publication_date = Some("2017-06-12".to_string());
    doc.year = Some(2017);
    doc.venue = Some("Advances in Neural Information Processing Systems".to_string());
    doc.venue_short = Some("NeurIPS".to_string());
    doc.author_keywords = vec!["Transformers".to_string(), "Attention".to_string()];
    doc.publisher = Some("NeurIPS Foundation".to_string());
    doc.doi = Some("10.1234/test".to_string());
    doc.arxiv_id = Some("1706.03762".to_string());
    doc.journal = Some("NeurIPS".to_string());
    doc.abstract_text = Some("We introduce the Transformer architecture...".to_string());
    doc.text_content = Some("Full content...".to_string());
    doc.fulltext_content = Some("Full content...".to_string());
    doc.fulltext_format = FulltextFormat::Tex;
    doc.references = vec![ReferenceNode {
        id: "ref1".to_string(),
        raw_citation: Some("Bahdanau et al 2014".to_string()),
        title: Some("Neural Machine Translation".to_string()),
        authors: vec![mock_author("Dzmitry", "Bahdanau")],
        year: Some(2014),
        venue: Some("International Conference on Learning Representations".to_string()),
        venue_short: Some("ICLR".to_string()),
        doi: Some("10.1234/bahdanau".to_string()),
        arxiv_id: None,
        resolved_document_id: None,
        simhash: None,
        abstract_text: None,
        global_citations: None,
    }];
    doc.files = vec![
        mock_file("/tmp/doc1.pdf", FileRole::Canonical, 5000),
        mock_file("/tmp/doc1_supp.pdf", FileRole::Supplementary, 2000),
    ];
    doc.tags = vec!["ai".to_string()];
    doc.file_size_bytes = 5000;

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
    assert_eq!(
        retrieved.references[0].title.as_deref(),
        Some("Neural Machine Translation")
    );
}

#[test]
fn test_resolve_reference_edges() {
    let db = Database::open_in_memory().expect("open memory db");

    // Target Document 1: Matching by DOI
    let mut target_doc_doi = mock_document("target_doi_doc", "Target Paper One");
    target_doc_doi.file_path = PathBuf::from("/tmp/target1.pdf");
    target_doc_doi.file_name = "target1.pdf".to_string();
    target_doc_doi.authors = vec![mock_author("First", "Author")];
    target_doc_doi.year = Some(2020);
    target_doc_doi.venue = Some("Geophysics".to_string());
    target_doc_doi.venue_short = Some("Geophysics".to_string());
    target_doc_doi.doi = Some("10.1190/target.doi.1".to_string());

    // Target Document 2: Matching by arXiv ID
    let mut target_doc_arxiv = mock_document("target_arxiv_doc", "Target Paper Two");
    target_doc_arxiv.file_path = PathBuf::from("/tmp/target2.pdf");
    target_doc_arxiv.file_name = "target2.pdf".to_string();
    target_doc_arxiv.authors = vec![mock_author("Second", "Author")];
    target_doc_arxiv.year = Some(2021);
    target_doc_arxiv.venue = Some("arXiv".to_string());
    target_doc_arxiv.venue_short = Some("arXiv".to_string());
    target_doc_arxiv.arxiv_id = Some("2101.99999".to_string());

    // Target Document 3: Matching by SimHash (no DOI, no arXiv)
    let mut target_doc_simhash = mock_document(
        "target_simhash_doc",
        "Variational Seismic Inversion Under Uncertainty",
    );
    target_doc_simhash.file_path = PathBuf::from("/tmp/target3.pdf");
    target_doc_simhash.file_name = "target3.pdf".to_string();
    target_doc_simhash.authors = vec![mock_author("Andrew", "Curtis")];
    target_doc_simhash.year = Some(2018);
    target_doc_simhash.venue = Some("Geophysical Journal International".to_string());
    target_doc_simhash.venue_short = Some("Geophys. J. Int.".to_string());
    target_doc_simhash.simhash = Some(crate::simhash::compute_paper_simhash(
        "Variational Seismic Inversion Under Uncertainty",
        Some("Curtis"),
        Some(2018),
    ));

    db.upsert_document(&target_doc_doi).unwrap();
    db.upsert_document(&target_doc_arxiv).unwrap();
    db.upsert_document(&target_doc_simhash).unwrap();

    // Source document with 3 references to the above targets
    let mut source_doc = mock_document("source_doc", "A Comprehensive Review");
    source_doc.file_path = PathBuf::from("/tmp/source.pdf");
    source_doc.file_name = "source.pdf".to_string();
    source_doc.authors = vec![mock_author("Reviewer", "One")];
    source_doc.year = Some(2023);
    source_doc.venue = None;
    source_doc.venue_short = None;
    source_doc.references = vec![
        ReferenceNode {
            id: "ref_doi".to_string(),
            raw_citation: None,
            title: Some("Target Paper One".to_string()),
            authors: vec![mock_author("First", "Author")],
            year: Some(2020),
            venue: None,
            venue_short: None,
            doi: Some("10.1190/target.doi.1".to_string()),
            arxiv_id: None,
            resolved_document_id: None,
            simhash: None,
            abstract_text: None,
            global_citations: None,
        },
        ReferenceNode {
            id: "ref_arxiv".to_string(),
            raw_citation: None,
            title: Some("Target Paper Two".to_string()),
            authors: vec![mock_author("Second", "Author")],
            year: Some(2021),
            venue: None,
            venue_short: None,
            doi: None,
            arxiv_id: Some("2101.99999".to_string()),
            resolved_document_id: None,
            simhash: None,
            abstract_text: None,
            global_citations: None,
        },
        ReferenceNode {
            id: "ref_simhash".to_string(),
            raw_citation: None,
            title: Some("Variational Seismic Inversion Under Uncertainty".to_string()),
            authors: vec![mock_author("Andrew", "Curtis")],
            year: Some(2018),
            venue: None,
            venue_short: None,
            doi: None,
            arxiv_id: None,
            resolved_document_id: None,
            simhash: Some(crate::simhash::compute_paper_simhash(
                "Variational Seismic Inversion Under Uncertainty",
                Some("Curtis"),
                Some(2018),
            )),
            abstract_text: None,
            global_citations: None,
        },
    ];

    db.upsert_document(&source_doc).unwrap();

    // Resolve edges
    let resolved_count = db.resolve_reference_edges().expect("resolve edges");
    assert_eq!(
        resolved_count, 3,
        "All three references should be resolved to targets"
    );

    // Verify in DB
    let retrieved_source = db.get_document("source_doc").unwrap().unwrap();
    assert_eq!(
        retrieved_source.references[0]
            .resolved_document_id
            .as_deref(),
        Some("target_doi_doc")
    );
    assert_eq!(
        retrieved_source.references[1]
            .resolved_document_id
            .as_deref(),
        Some("target_arxiv_doc")
    );
    assert_eq!(
        retrieved_source.references[2]
            .resolved_document_id
            .as_deref(),
        Some("target_simhash_doc")
    );
}

#[test]
fn test_sqlite_fulltext_and_cleanup() {
    let db = Database::open_in_memory().expect("open memory db");
    let mut doc = mock_document(
        "doc_fts_test",
        "Deep Residual Learning for Image Recognition",
    );
    doc.file_path = PathBuf::from("/tmp/paper.pdf");
    doc.file_name = "paper.pdf".to_string();
    doc.authors = vec![
        mock_author("Kaiming", "He"),
        mock_author("Xiangyu", "Zhang"),
    ];
    doc.publication_date = Some("2016".to_string());
    doc.year = Some(2016);
    doc.venue = Some("IEEE Conference on Computer Vision and Pattern Recognition".to_string());
    doc.venue_short = Some("CVPR".to_string());
    doc.author_keywords = vec!["Residual Networks".to_string(), "Deep Learning".to_string()];
    doc.publisher = Some("IEEE".to_string());
    doc.doi = Some("10.1109/CVPR.2016.90".to_string());
    doc.arxiv_id = Some("1512.03385".to_string());
    doc.abstract_text = Some("Deeper neural networks are more difficult to train. We present a residual learning framework...".to_string());
    doc.text_content =
        Some("We evaluate the residual nets on the ImageNet classification dataset.".to_string());
    doc.fulltext_content =
        Some("We evaluate the residual nets on the ImageNet classification dataset.".to_string());
    doc.fulltext_format = FulltextFormat::Txt;
    doc.tags = vec!["vision".to_string()];
    doc.file_size_bytes = 4096;

    db.upsert_document(&doc).unwrap();

    // 1. Search by title keyword (stemmed)
    let matches = db.search_fulltext("residual", 10).expect("fts query");
    assert_eq!(matches.len(), 1);
    assert_eq!(matches[0].id, "doc_fts_test");

    // 2. Search by author surname
    let author_matches = db.search_fulltext("Kaiming", 10).expect("author fts query");
    assert_eq!(author_matches.len(), 1);

    // 3. Search by phrase
    let phrase_matches = db
        .search_fulltext("\"ImageNet classification\"", 10)
        .expect("phrase fts query");
    assert_eq!(phrase_matches.len(), 1);

    // 4. Optimize and vacuum
    db.optimize().expect("optimize");
    db.vacuum().expect("vacuum");

    // 5. Delete document and ensure removed from FTS
    let deleted = db.delete_document("doc_fts_test").expect("delete");
    assert!(deleted);
    assert_eq!(db.count_documents().unwrap(), 0);
    let after_delete = db
        .search_fulltext("residual", 10)
        .expect("fts query after delete");
    assert_eq!(after_delete.len(), 0);
}

#[test]
fn test_processing_status_roundtrip() {
    let db = Database::open_in_memory().expect("open memory db");

    // 1. Unprocessed simple PDF
    let mut raw_doc = mock_document("doc_raw", "simple");
    raw_doc.file_path = PathBuf::from("/tmp/simple.pdf");
    raw_doc.file_name = "simple.pdf".to_string();
    raw_doc.authors = vec![Author::parse("Unknown")];
    raw_doc.venue = None;
    raw_doc.venue_short = None;
    raw_doc.year = None;
    raw_doc.publication_date = None;
    raw_doc.processing_status = ProcessingStatus::Unprocessed;
    db.upsert_document(&raw_doc).unwrap();

    // 2. Enriched document
    let mut enriched_doc = mock_document("doc_enriched", "Attention Is All You Need");
    enriched_doc.file_path = PathBuf::from("/tmp/enriched.pdf");
    enriched_doc.file_name = "enriched.pdf".to_string();
    enriched_doc.authors = vec![mock_author("Ashish", "Vaswani")];
    enriched_doc.publication_date = Some("2017".to_string());
    enriched_doc.year = Some(2017);
    enriched_doc.venue = Some("arXiv".to_string());
    enriched_doc.venue_short = Some("arXiv".to_string());
    enriched_doc.author_keywords = vec!["Transformer".to_string()];
    enriched_doc.publisher = Some("arXiv".to_string());
    enriched_doc.arxiv_id = Some("1706.03762".to_string());
    enriched_doc.abstract_text = Some(
        "The dominant sequence transduction models are based on complex recurrent...".to_string(),
    );
    enriched_doc.text_content = Some("Full text here".to_string());
    enriched_doc.fulltext_content = Some("Full text here".to_string());
    enriched_doc.fulltext_format = FulltextFormat::Tex;
    enriched_doc.file_size_bytes = 2048;
    enriched_doc.simhash = Some(123456);
    enriched_doc.processing_status = ProcessingStatus::Enriched;
    db.upsert_document(&enriched_doc).unwrap();

    let retrieved_raw = db.get_document("doc_raw").unwrap().unwrap();
    assert_eq!(
        retrieved_raw.processing_status,
        ProcessingStatus::Unprocessed
    );
    assert!(retrieved_raw.is_unprocessed());
    assert!(!retrieved_raw.is_enriched());

    let retrieved_enriched = db.get_document("doc_enriched").unwrap().unwrap();
    assert_eq!(
        retrieved_enriched.processing_status,
        ProcessingStatus::Enriched
    );
    assert!(retrieved_enriched.is_enriched());
    assert!(!retrieved_enriched.is_unprocessed());

    let all = db.get_all_documents().unwrap();
    assert_eq!(all.len(), 2);
}

#[test]
fn test_shared_reference_edges_no_collision() {
    let db = Database::open_in_memory().expect("open in-memory db");

    let mut target_doc = mock_document("target_paper", "Landmark Paper on Wave Equation");
    target_doc.doi = Some("10.1190/landmark.1234".to_string());
    target_doc.year = Some(1971);
    db.upsert_document(&target_doc).unwrap();

    let mut doc_a = mock_document("doc_a", "First Citing Paper");
    doc_a.references = vec![ReferenceNode {
        id: "doi:10.1190/landmark.1234".to_string(),
        raw_citation: None,
        title: Some("Landmark Paper on Wave Equation".to_string()),
        authors: vec![mock_author("Jon", "Claerbout")],
        year: Some(1971),
        venue: Some("Geophysics".to_string()),
        venue_short: None,
        doi: Some("10.1190/landmark.1234".to_string()),
        arxiv_id: None,
        resolved_document_id: None,
        simhash: None,
        abstract_text: None,
        global_citations: None,
    }];
    db.upsert_document(&doc_a).unwrap();

    let mut doc_b = mock_document("doc_b", "Second Citing Paper");
    doc_b.references = vec![ReferenceNode {
        id: "doi:10.1190/landmark.1234".to_string(),
        raw_citation: None,
        title: Some("Landmark Paper on Wave Equation".to_string()),
        authors: vec![mock_author("Jon", "Claerbout")],
        year: Some(1971),
        venue: Some("Geophysics".to_string()),
        venue_short: None,
        doi: Some("10.1190/landmark.1234".to_string()),
        arxiv_id: None,
        resolved_document_id: None,
        simhash: None,
        abstract_text: None,
        global_citations: None,
    }];
    db.upsert_document(&doc_b).unwrap();

    // Verify both doc_a and doc_b still retain their reference in the DB
    let retrieved_a = db.get_document("doc_a").unwrap().unwrap();
    let retrieved_b = db.get_document("doc_b").unwrap().unwrap();
    assert_eq!(
        retrieved_a.references.len(),
        1,
        "doc_a must retain its reference"
    );
    assert_eq!(
        retrieved_b.references.len(),
        1,
        "doc_b must retain its reference"
    );

    // Resolve reference edges
    let resolved = db.resolve_reference_edges().unwrap();
    assert_eq!(
        resolved, 2,
        "Both reference edges must be resolved to target"
    );

    let retrieved_a_after = db.get_document("doc_a").unwrap().unwrap();
    let retrieved_b_after = db.get_document("doc_b").unwrap().unwrap();
    assert_eq!(
        retrieved_a_after.references[0]
            .resolved_document_id
            .as_deref(),
        Some("target_paper")
    );
    assert_eq!(
        retrieved_b_after.references[0]
            .resolved_document_id
            .as_deref(),
        Some("target_paper")
    );
}

#[test]
fn test_get_external_landmark_references() {
    let db = Database::open_in_memory().unwrap();

    let mut doc_1 = mock_document("doc_1", "First Paper");
    doc_1.references = vec![
        ReferenceNode {
            id: "ref_landmark".to_string(),
            raw_citation: None,
            title: Some("Foundational Geophysics Textbook".to_string()),
            authors: vec![mock_author("Jon", "Claerbout")],
            year: Some(1985),
            venue: Some("Blackwell".to_string()),
            venue_short: None,
            doi: Some("10.1190/textbook.1985".to_string()),
            arxiv_id: None,
            resolved_document_id: None,
            simhash: None,
            abstract_text: Some("Classic textbook on imaging.".to_string()),
            global_citations: Some(1250),
        },
        ReferenceNode {
            id: "ref_single".to_string(),
            raw_citation: None,
            title: Some("Niche Single Mention".to_string()),
            authors: vec![mock_author("Jane", "Doe")],
            year: Some(2022),
            venue: None,
            venue_short: None,
            doi: None,
            arxiv_id: None,
            resolved_document_id: None,
            simhash: None,
            abstract_text: None,
            global_citations: None,
        },
    ];
    db.upsert_document(&doc_1).unwrap();

    let mut doc_2 = mock_document("doc_2", "Second Paper");
    doc_2.references = vec![ReferenceNode {
        id: "ref_landmark_alt_id".to_string(),
        raw_citation: None,
        title: Some("Foundational Geophysics Textbook".to_string()),
        authors: vec![mock_author("Jon", "Claerbout")],
        year: Some(1985),
        venue: Some("Blackwell".to_string()),
        venue_short: None,
        doi: Some("10.1190/textbook.1985".to_string()),
        arxiv_id: None,
        resolved_document_id: None,
        simhash: None,
        abstract_text: Some("Classic textbook on imaging.".to_string()),
        global_citations: Some(1250),
    }];
    db.upsert_document(&doc_2).unwrap();

    // Query landmarks cited by at least 2 library papers
    let landmarks = db.get_external_landmark_references(2).unwrap();
    assert_eq!(
        landmarks.len(),
        1,
        "Only the textbook is cited by >= 2 papers"
    );
    assert_eq!(landmarks[0].title, "Foundational Geophysics Textbook");
    assert_eq!(landmarks[0].author, "Claerbout");
    assert_eq!(landmarks[0].in_degree, 2);
    assert_eq!(landmarks[0].doi.as_deref(), Some("10.1190/textbook.1985"));
    assert_eq!(landmarks[0].global_citations, Some(1250));
    assert_eq!(
        landmarks[0].abstract_text.as_deref(),
        Some("Classic textbook on imaging.")
    );
    assert!(landmarks[0].citing_doc_ids.contains(&"doc_1".to_string()));
    assert!(landmarks[0].citing_doc_ids.contains(&"doc_2".to_string()));

    // When threshold is 3, none should be returned
    let landmarks_3 = db.get_external_landmark_references(3).unwrap();
    assert_eq!(landmarks_3.len(), 0);
}

#[test]
fn test_reparse_unstructured_references_resolves_detr() {
    let db = Database::open_in_memory().unwrap();

    // 1. Target document in local library (DETR paper)
    let mut detr = mock_document(
        "f60623a3454bb68e",
        "End-to-End Object Detection with Transformers",
    );
    detr.authors = vec![
        mock_author("Nicolas", "Carion"),
        mock_author("Francisco", "Massa"),
    ];
    detr.year = Some(2020);
    detr.simhash = Some(detr.calculate_simhash());
    db.upsert_document(&detr).unwrap();

    // 2. Citing document with raw unstructured bibitem reference
    let raw = "Nicolas Carion, Francisco Massa, Gabriel Synnaeve, Nicolas Usunier, Alexander Kirillov, and Sergey Zagoruyko.   End-to-end object detection with transformers.   In ECCV, 2020.";
    let mut citing_doc = mock_document("citing_doc_vit", "An Image is Worth 16x16 Words");
    citing_doc.references = vec![ReferenceNode {
        id: "bibitem:carion20-detr".to_string(),
        raw_citation: Some(raw.to_string()),
        title: Some(raw.to_string()), // Corrupted title previously set to entire raw citation
        authors: Vec::new(),          // Empty authors previously
        year: Some(2020),
        venue: None,
        venue_short: None,
        doi: None,
        arxiv_id: None,
        resolved_document_id: None,
        simhash: None,
        abstract_text: None,
        global_citations: None,
    }];
    db.upsert_document(&citing_doc).unwrap();

    // Initially unlinked
    let citing = db.get_document("citing_doc_vit").unwrap().unwrap();
    assert!(citing.references[0].resolved_document_id.is_none());

    // 3. Run reparse_unstructured_references
    let updated = db.reparse_unstructured_references().unwrap();
    assert_eq!(updated, 1);

    // 4. Verify reference has clean title, parsed authors, and is resolved to detr doc id
    let citing_after = db.get_document("citing_doc_vit").unwrap().unwrap();
    let ref_node = &citing_after.references[0];
    assert_eq!(
        ref_node.title.as_deref(),
        Some("End-to-end object detection with transformers")
    );
    assert_eq!(ref_node.authors.len(), 6);
    assert_eq!(ref_node.authors[0].last_name, "Carion");
    assert_eq!(
        ref_node.resolved_document_id.as_deref(),
        Some("f60623a3454bb68e"),
        "Reference should be resolved via SimHash Hamming match"
    );
}

#[test]
fn test_file_roles_preprint_and_presentation_sqlite_roundtrip() {
    let db = Database::open_in_memory().unwrap();
    let mut doc = mock_document("doc_roles", "Paper with Attachments");
    doc.files = vec![
        mock_file("/tmp/main.pdf", FileRole::Canonical, 4096),
        mock_file("/tmp/supp.pdf", FileRole::Supplementary, 1024),
        mock_file("/tmp/arxiv_v2.pdf", FileRole::Preprint, 3500),
        mock_file("/tmp/slides.pdf", FileRole::Presentation, 2048),
    ];
    db.upsert_document(&doc).unwrap();

    let loaded = db.get_document("doc_roles").unwrap().unwrap();
    assert_eq!(loaded.files.len(), 4);
    assert_eq!(loaded.preprint_files().len(), 1);
    assert_eq!(loaded.presentation_files().len(), 1);
    assert_eq!(loaded.supplementary_files().len(), 1);
}

#[test]
fn test_find_duplicates_persists_and_preserves_dismissed_status() {
    let db = Database::open_in_memory().unwrap();

    let mut d1 = mock_document("dup_a", "Marchenko Imaging");
    d1.doi = Some("10.1190/geo2020-0010.1".into());
    d1.venue = Some("Geophysics".into());

    let mut d2 = mock_document("dup_b", "Marchenko Imaging (Copy)");
    d2.doi = Some("10.1190/geo2020-0010.1".into());
    d2.venue = Some("Geophysics".into());

    db.upsert_document(&d1).unwrap();
    db.upsert_document(&d2).unwrap();

    let pending = db.find_duplicates().unwrap();
    assert_eq!(pending.len(), 1);
    assert_eq!(pending[0].kind, crate::duplicates::DuplicateKind::SameDoi);
    assert_eq!(
        pending[0].status,
        crate::duplicates::DuplicateStatus::Pending
    );

    // Dismiss the pair and verify re-running find_duplicates preserves the dismissal
    assert!(db
        .update_duplicate_candidate_status(
            "dup_b",
            "dup_a",
            crate::duplicates::DuplicateStatus::Dismissed
        )
        .unwrap());

    let pending_after = db.find_duplicates().unwrap();
    assert!(pending_after.is_empty());

    let all_candidates = db.get_duplicate_candidates(None).unwrap();
    assert_eq!(all_candidates.len(), 1);
    assert_eq!(
        all_candidates[0].status,
        crate::duplicates::DuplicateStatus::Dismissed
    );
}

#[test]
fn test_merge_preprint_into_published_preserves_arxiv_and_rewires_refs() {
    let db = Database::open_in_memory().unwrap();

    let mut preprint = mock_document("pre_1", "Elastic Wavefield Focusing");
    preprint.file_path = PathBuf::from("/tmp/2001.01234.pdf");
    preprint.file_name = "2001.01234.pdf".into();
    preprint.arxiv_id = Some("2001.01234".into());
    preprint.venue = Some("arXiv".into());
    preprint.tex_content = Some("\\section{Intro} LaTeX source".into());
    preprint.abstract_text = Some("Preprint abstract text.".into());
    preprint.file_size_bytes = 2500;
    preprint.document_type = DocumentType::Preprint;

    let mut published = mock_document("pub_1", "Elastic Wavefield Focusing");
    published.file_path = PathBuf::from("/tmp/Ravasi - 2021 - Elastic Wavefield Focusing.pdf");
    published.file_name = "Ravasi - 2021 - Elastic Wavefield Focusing.pdf".into();
    published.doi = Some("10.1190/geo2020-0500.1".into());
    published.venue = Some("Geophysics".into());
    published.year = Some(2021);
    published.file_size_bytes = 5000;
    published.document_type = DocumentType::JournalArticle;

    let mut citing = mock_document("citing_1", "Downstream Paper");
    citing.references = vec![ReferenceNode {
        id: "r1".into(),
        raw_citation: Some("Ravasi 2021".into()),
        title: Some("Elastic Wavefield Focusing".into()),
        authors: vec![mock_author("Matteo", "Ravasi")],
        year: Some(2021),
        venue: None,
        venue_short: None,
        doi: None,
        arxiv_id: Some("2001.01234".into()),
        resolved_document_id: Some("pre_1".into()),
        simhash: None,
        abstract_text: None,
        global_citations: None,
    }];

    db.upsert_document(&preprint).unwrap();
    db.upsert_document(&published).unwrap();
    db.upsert_document(&citing).unwrap();

    let merged = db.merge_preprint_into_published("pub_1", "pre_1").unwrap();
    assert_eq!(merged.arxiv_id.as_deref(), Some("2001.01234"));
    assert_eq!(
        merged.tex_content.as_deref(),
        Some("\\section{Intro} LaTeX source")
    );
    assert_eq!(merged.document_type, DocumentType::JournalArticle);
    assert_eq!(merged.preprint_files().len(), 1);
    assert_eq!(
        merged.preprint_files()[0].path,
        PathBuf::from("/tmp/2001.01234.pdf")
    );

    // Preprint row is deleted and citation graph edge is rewired to pub_1
    assert!(db.get_document("pre_1").unwrap().is_none());
    let loaded_citing = db.get_document("citing_1").unwrap().unwrap();
    assert_eq!(
        loaded_citing.references[0].resolved_document_id.as_deref(),
        Some("pub_1")
    );
}

#[test]
fn test_has_ingested_metadata_at_path_skips_stage1_and_duplicates() {
    let db = Database::open_in_memory().unwrap();

    // 1. Parsed + extracted:local doc with Unknown author & no DOI/arXiv should still be considered ingested
    let mut parsed = mock_document("parsed_id", "Local Paper");
    parsed.file_path = PathBuf::from("/tmp/local_paper.pdf");
    parsed.file_name = "local_paper.pdf".into();
    parsed.authors = vec![mock_author("", "Unknown")];
    parsed.doi = None;
    parsed.arxiv_id = None;
    parsed.processing_status = ProcessingStatus::Parsed;
    parsed.tags = vec!["extracted:local".into(), "stage1:completed".into()];
    parsed.duplicate_paths = vec![PathBuf::from("/tmp/local_paper (2).pdf")];
    db.upsert_document(&parsed).unwrap();

    assert_eq!(
        db.has_ingested_metadata_at_path("parsed_id", Path::new("/tmp/local_paper.pdf"))
            .unwrap(),
        Some(true)
    );
    // Duplicate path queried with its own distinct path hash id should also resolve via fallback
    assert_eq!(
        db.has_ingested_metadata_at_path("other_path_hash", Path::new("/tmp/local_paper (2).pdf"))
            .unwrap(),
        Some(true)
    );

    // 2. Unprocessed stub without extracted:local or pdftotext_content returns Some(false)
    let mut stub = mock_document("stub_id", "Stub Paper");
    stub.file_path = PathBuf::from("/tmp/stub_paper.pdf");
    stub.file_name = "stub_paper.pdf".into();
    stub.venue = None;
    stub.venue_short = None;
    stub.processing_status = ProcessingStatus::Unprocessed;
    stub.tags.clear();
    stub.pdftotext_content = None;
    db.upsert_document(&stub).unwrap();

    assert_eq!(
        db.has_ingested_metadata_at_path("stub_id", Path::new("/tmp/stub_paper.pdf"))
            .unwrap(),
        Some(false)
    );
}

#[test]
fn test_isbn_sqlite_roundtrip_and_lookup() {
    let db = Database::open_in_memory().unwrap();
    let mut book = mock_document("book_1", "Lie Groups, Lie Algebras, and Representations");
    book.isbn = Some("9780387401225".into());
    book.document_type = DocumentType::Book;
    db.upsert_document(&book).unwrap();

    let loaded = db.get_document("book_1").unwrap().unwrap();
    assert_eq!(loaded.isbn.as_deref(), Some("9780387401225"));

    // Lookup using ISBN-10 should normalize and match the stored ISBN-13 record
    let matches = db.get_documents_by_isbn("0-387-40122-9").unwrap();
    assert_eq!(matches.len(), 1);
    assert_eq!(matches[0].id, "book_1");
}
