use mouse_core::test_utils::{mock_author, mock_document, mock_reference};
use mouse_core::{compute_pseudo_embedding, Database, FulltextFormat, EMBEDDING_MODEL_ID};
use mouse_mcp::server::{
    FindSimilarPapersParams, GetCitationParams, GetCitationsParams, GetLandmarkReferencesParams,
    GetPaperParams, ReadPaperTextParams, SearchPapersParams,
};
use mouse_mcp::MouseMcpServer;

fn seed_test_db() -> (tempfile::NamedTempFile, MouseMcpServer) {
    let tmp = tempfile::NamedTempFile::new().expect("create temp db");
    let db = Database::open(tmp.path()).expect("open db");

    let mut d1 = mock_document("paper-1", "Semi-Supervised Graph Attention");
    d1.authors = vec![mock_author("Alice", "Chen"), mock_author("Bob", "Smith")];
    d1.year = Some(2023);
    d1.venue = Some("International Conference on Learning Representations".to_string());
    d1.venue_short = Some("ICLR".to_string());
    d1.doi = Some("10.1234/iclr.2023.1".to_string());
    d1.arxiv_id = Some("2301.00001".to_string());
    d1.abstract_text = Some("Graph attention for semi-supervised classification.".to_string());
    d1.tex_content = Some(
        "% Secret comment not to leak\n\\section{Introduction}\nGraph attention achieves 94\\% accuracy.\n\\section{Method}\nWe optimize cross-entropy over graph edges."
            .to_string(),
    );
    d1.fulltext_format = FulltextFormat::Tex;
    d1.tags = vec!["graph".to_string(), "vectorized".to_string()];

    let mut r_ext_1 = mock_reference("ref-ext-1", "Attention Is All You Need");
    r_ext_1.doi = Some("10.5555/3295222.3295349".to_string());
    r_ext_1.year = Some(2017);
    d1.references = vec![r_ext_1.clone()];

    let mut d2 = mock_document("paper-2", "Seismic Inversion with Transformers");
    d2.authors = vec![mock_author("Carol", "Jones")];
    d2.year = Some(2024);
    d2.venue_short = Some("NeurIPS".to_string());
    d2.doi = Some("10.5555/neurips.2024.2".to_string());
    d2.abstract_text = Some("Applying transformer layers to seismic wavefields.".to_string());
    d2.pdftotext_content =
        Some("Seismic wavefield modeling requires boundary conditions.".to_string());
    d2.fulltext_format = FulltextFormat::Txt;
    d2.tags = vec!["seismic".to_string(), "vectorized".to_string()];

    let mut r_internal = mock_reference("ref-int-1", "Semi-Supervised Graph Attention");
    r_internal.doi = Some("10.1234/iclr.2023.1".to_string());
    r_internal.year = Some(2023);
    r_internal.resolved_document_id = Some("paper-1".to_string());
    d2.references = vec![r_internal, r_ext_1];

    db.upsert_document(&d1).unwrap();
    db.upsert_document(&d2).unwrap();

    let v_graph = compute_pseudo_embedding("graph attention semi supervised", 64);
    let v_seismic = compute_pseudo_embedding("seismic wavefield inversion", 64);
    db.save_document_chunks(
        "paper-1",
        EMBEDDING_MODEL_ID,
        &[("Graph attention overview".to_string(), v_graph.clone())],
    )
    .unwrap();
    db.save_document_chunks(
        "paper-2",
        EMBEDDING_MODEL_ID,
        &[
            ("Transformer attention block".to_string(), v_graph),
            ("Seismic inversion passage".to_string(), v_seismic),
        ],
    )
    .unwrap();

    drop(db);
    let ro_db = Database::open_read_only(tmp.path()).expect("open read-only db");
    (tmp, MouseMcpServer::new(ro_db))
}

#[tokio::test]
async fn test_mcp_tool_registry_and_read_only_tools() {
    let (_tmp, server) = seed_test_db();

    // 1. Verify all 9 tools are registered with read_only_hint = true
    let tools = server.list_tools();
    assert_eq!(tools.len(), 9);
    for tool in &tools {
        let ann = tool
            .annotations
            .as_ref()
            .expect("tool should have annotations");
        assert_eq!(
            ann.read_only_hint,
            Some(true),
            "tool {} must be read-only",
            tool.name
        );
        assert_eq!(ann.destructive_hint, Some(false));
    }

    // 2. library_stats
    let stats = server.library_stats_impl().await.unwrap();
    assert_eq!(stats["total_documents"], 2);
    assert_eq!(stats["embedded_documents"], 2);
    assert_eq!(stats["total_chunks"], 3);
    assert_eq!(stats["tex_documents"], 1);
    assert_eq!(stats["resolved_references"], 1);

    // 3. search_papers (FTS5 hyphenated query + author/year filters)
    let search = server
        .search_papers_impl(SearchPapersParams {
            query: Some("semi-supervised".to_string()),
            author: Some("Chen".to_string()),
            year_min: Some(2022),
            ..Default::default()
        })
        .await
        .unwrap();
    assert_eq!(search["total"], 1);
    assert_eq!(search["results"][0]["id"], "paper-1");
    assert!(search["results"][0]["added_at"]
        .as_str()
        .is_some_and(|s| !s.is_empty()));

    // 3b. search_papers sorted by addition time (paper-2 was inserted after paper-1)
    let recent = server
        .search_papers_impl(SearchPapersParams {
            sort: Some("added".to_string()),
            ..Default::default()
        })
        .await
        .unwrap();
    assert_eq!(recent["total"], 2);
    assert_eq!(recent["results"][0]["id"], "paper-2");
    assert_eq!(recent["results"][1]["id"], "paper-1");

    // 3c. search_papers with added_after / added_before bounds
    let future_only = server
        .search_papers_impl(SearchPapersParams {
            added_after: Some("2999-01-01".to_string()),
            ..Default::default()
        })
        .await
        .unwrap();
    assert_eq!(future_only["total"], 0);

    let past_all = server
        .search_papers_impl(SearchPapersParams {
            added_after: Some("2000-01-01".to_string()),
            added_before: Some("2999-01-01".to_string()),
            ..Default::default()
        })
        .await
        .unwrap();
    assert_eq!(past_all["total"], 2);

    // 4. find_similar_papers (MaxSim offline without ONNX)
    let sim = server
        .find_similar_papers_impl(FindSimilarPapersParams {
            document_id: "paper-1".to_string(),
            limit: Some(5),
            max_chunk_chars: None,
        })
        .await
        .unwrap();
    assert_eq!(sim["total"], 1);
    assert_eq!(sim["results"][0]["document_id"], "paper-2");
    assert!(sim["results"][0]["best_similarity"].as_f64().unwrap() > 0.99);

    // 5. get_paper (by DOI and arXiv ID)
    let by_doi = server
        .get_paper_impl(GetPaperParams {
            doi: Some("10.1234/iclr.2023.1".to_string()),
            ..Default::default()
        })
        .await
        .unwrap();
    assert_eq!(by_doi["id"], "paper-1");
    assert_eq!(by_doi["embedded_chunk_count"], 1);
    assert_eq!(by_doi["fulltext"]["has_tex"], true);

    let by_arxiv = server
        .get_paper_impl(GetPaperParams {
            arxiv_id: Some("2301.00001".to_string()),
            ..Default::default()
        })
        .await
        .unwrap();
    assert_eq!(by_arxiv["id"], "paper-1");

    // 6. read_paper_text (TeX comment stripping, pagination, and in-paper search)
    let full = server
        .read_paper_text_impl(ReadPaperTextParams {
            document_id: "paper-1".to_string(),
            query: None,
            offset: Some(0),
            max_chars: Some(100),
            format: Some("auto".to_string()),
        })
        .await
        .unwrap();
    assert_eq!(full["format"], "tex");
    let content = full["content"].as_str().unwrap();
    assert!(!content.contains("Secret comment"));
    assert!(content.contains("94\\% accuracy"));

    let snippet = server
        .read_paper_text_impl(ReadPaperTextParams {
            document_id: "paper-1".to_string(),
            query: Some("cross-entropy".to_string()),
            offset: None,
            max_chars: None,
            format: None,
        })
        .await
        .unwrap();
    assert_eq!(snippet["match_count"], 1);
    assert!(snippet["matches"][0]["snippet"]
        .as_str()
        .unwrap()
        .contains("cross-entropy"));

    // 7. get_citation (BibTeX & APA)
    let bib = server
        .get_citation_impl(GetCitationParams {
            document_id: "paper-1".to_string(),
            format: Some("bibtex".to_string()),
        })
        .await
        .unwrap();
    assert!(bib["citation"].as_str().unwrap().contains("@inproceedings"));

    let apa = server
        .get_citation_impl(GetCitationParams {
            document_id: "paper-1".to_string(),
            format: Some("apa".to_string()),
        })
        .await
        .unwrap();
    assert!(apa["citation"]
        .as_str()
        .unwrap()
        .contains("Semi-Supervised Graph Attention"));

    // 8. get_citations (references & cited_by)
    let graph = server
        .get_citations_impl(GetCitationsParams {
            document_id: "paper-1".to_string(),
            direction: Some("both".to_string()),
            limit: None,
        })
        .await
        .unwrap();
    assert_eq!(graph["total_references"], 1);
    assert_eq!(graph["total_cited_by"], 1);
    assert_eq!(graph["cited_by"][0]["id"], "paper-2");

    // 9. get_landmark_references (external paper cited by both paper-1 and paper-2)
    let landmarks = server
        .get_landmark_references_impl(GetLandmarkReferencesParams {
            min_citations: Some(2),
            limit: Some(10),
        })
        .await
        .unwrap();
    assert_eq!(landmarks["returned"], 1);
    assert_eq!(
        landmarks["results"][0]["title"],
        "Attention Is All You Need"
    );

    // 10. get_paper includes added_at timestamp
    let paper = server
        .get_paper_impl(GetPaperParams {
            id: Some("paper-1".to_string()),
            ..Default::default()
        })
        .await
        .unwrap();
    assert!(paper["added_at"].as_str().is_some_and(|s| !s.is_empty()));
}
