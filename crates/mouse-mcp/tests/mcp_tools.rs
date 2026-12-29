use mouse_core::test_utils::{mock_author, mock_document, mock_reference};
use mouse_core::{compute_pseudo_embedding, Database, FulltextFormat, EMBEDDING_MODEL_ID};
use mouse_mcp::server::{
    AddPaperParams, FindSimilarPapersParams, GetCitationParams, GetCitationsParams,
    GetLandmarkReferencesParams, GetPaperParams, ReadPaperTextParams, SearchPapersParams,
    UpdatePaperMetadataParams,
};
use mouse_mcp::MouseMcpServer;

fn seed_test_db() -> (tempfile::NamedTempFile, MouseMcpServer) {
    seed_test_db_with_mode(true)
}

fn seed_test_db_rw() -> (tempfile::NamedTempFile, MouseMcpServer) {
    seed_test_db_with_mode(false)
}

fn seed_test_db_with_mode(read_only: bool) -> (tempfile::NamedTempFile, MouseMcpServer) {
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
    if read_only {
        let ro_db = Database::open_read_only(tmp.path()).expect("open read-only db");
        (tmp, MouseMcpServer::new_read_only(ro_db))
    } else {
        let rw_db = Database::open(tmp.path()).expect("open rw db");
        (tmp, MouseMcpServer::new(rw_db))
    }
}

#[tokio::test]
async fn test_mcp_tool_registry_and_read_only_tools() {
    let (_tmp, server) = seed_test_db();

    // 1. Verify all 11 tools are registered with proper read_only / destructive hints
    let tools = server.list_tools();
    assert_eq!(tools.len(), 11);
    let write_tools = ["add_paper", "update_paper_metadata"];
    for tool in &tools {
        let ann = tool
            .annotations
            .as_ref()
            .expect("tool should have annotations");
        let expected_ro = !write_tools.contains(&tool.name.as_ref());
        assert_eq!(
            ann.read_only_hint,
            Some(expected_ro),
            "tool {} read_only_hint mismatch",
            tool.name
        );
        assert_eq!(ann.destructive_hint, Some(false));
    }

    // 1b. Read-only server must reject write calls
    assert!(server.is_read_only());
    assert!(server
        .add_paper_impl(AddPaperParams {
            title: Some("Should Fail".to_string()),
            ..Default::default()
        })
        .await
        .is_err());
    assert!(server
        .update_paper_metadata_impl(UpdatePaperMetadataParams {
            document_id: "paper-1".to_string(),
            title: Some("Should Fail".to_string()),
            ..Default::default()
        })
        .await
        .is_err());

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

#[tokio::test]
async fn test_mcp_write_tools_add_update_and_serialization() {
    let (_tmp, server) = seed_test_db_rw();
    assert!(!server.is_read_only());

    // 1. Duplicate fast-path by existing DOI / arXiv ID returns already_exists without network I/O
    let dup_doi = server
        .add_paper_impl(AddPaperParams {
            doi: Some("10.1234/iclr.2023.1".to_string()),
            ..Default::default()
        })
        .await
        .unwrap();
    assert_eq!(dup_doi["status"], "already_exists");
    assert_eq!(dup_doi["document_id"], "paper-1");

    let dup_arxiv = server
        .add_paper_impl(AddPaperParams {
            arxiv_id: Some("https://arxiv.org/abs/2301.00001v2".to_string()),
            ..Default::default()
        })
        .await
        .unwrap();
    assert_eq!(dup_arxiv["status"], "already_exists");
    assert_eq!(dup_arxiv["document_id"], "paper-1");

    // 2. Manual metadata-only add_paper + FTS5 visibility + idempotency
    let added = server
        .add_paper_impl(AddPaperParams {
            title: Some("Sparse Autoencoders for Mechanistic Interpretability".to_string()),
            authors: Some(vec!["Dana Lin".to_string(), "Rivera, Marco".to_string()]),
            year: Some(2025),
            venue_short: Some("ICML".to_string()),
            document_type: Some("conference_proceedings".to_string()),
            tags: Some(vec!["mech-interp".to_string()]),
            ..Default::default()
        })
        .await
        .unwrap();
    assert_eq!(added["status"], "added");
    assert_eq!(added["is_metadata_only"], true);
    let new_id = added["document_id"].as_str().unwrap().to_string();

    let search = server
        .search_papers_impl(SearchPapersParams {
            query: Some("Sparse Autoencoders".to_string()),
            ..Default::default()
        })
        .await
        .unwrap();
    assert_eq!(search["total"], 1);
    assert_eq!(search["results"][0]["id"], new_id);

    // Adding the exact same manual paper again returns already_exists
    let added_again = server
        .add_paper_impl(AddPaperParams {
            title: Some("Sparse Autoencoders for Mechanistic Interpretability".to_string()),
            authors: Some(vec!["Dana Lin".to_string()]),
            year: Some(2025),
            ..Default::default()
        })
        .await
        .unwrap();
    assert_eq!(added_again["status"], "already_exists");
    assert_eq!(added_again["document_id"], new_id);

    // 3. update_paper_metadata edits metadata & tags while preserving fulltext and embeddings
    let updated = server
        .update_paper_metadata_impl(UpdatePaperMetadataParams {
            document_id: "paper-1".to_string(),
            venue_short: Some("ICLR 2023".to_string()),
            add_tags: Some(vec!["reading-list".to_string(), "GRAPH".to_string()]),
            remove_tags: Some(vec!["vectorized".to_string()]),
            ..Default::default()
        })
        .await
        .unwrap();
    assert_eq!(updated["document_id"], "paper-1");
    let tags: Vec<&str> = updated["paper"]["tags"]
        .as_array()
        .unwrap()
        .iter()
        .map(|v| v.as_str().unwrap())
        .collect();
    assert!(tags.contains(&"graph"));
    assert!(tags.contains(&"reading-list"));
    assert!(!tags.contains(&"vectorized"));

    // Verify fulltext and chunk embeddings were untouched
    let inspected = server
        .get_paper_impl(GetPaperParams {
            id: Some("paper-1".to_string()),
            ..Default::default()
        })
        .await
        .unwrap();
    assert_eq!(inspected["fulltext"]["has_tex"], true);
    assert_eq!(inspected["embedded_chunk_count"], 1);

    // 4. Parallel concurrent writes on the same paper are serialized without lost updates
    let s1 = server.clone();
    let s2 = server.clone();
    let id1 = new_id.clone();
    let id2 = new_id.clone();
    let (r1, r2) = tokio::join!(
        async move {
            s1.update_paper_metadata_impl(UpdatePaperMetadataParams {
                document_id: id1,
                add_tags: Some(vec!["concurrent-a".to_string()]),
                ..Default::default()
            })
            .await
            .unwrap()
        },
        async move {
            s2.update_paper_metadata_impl(UpdatePaperMetadataParams {
                document_id: id2,
                add_tags: Some(vec!["concurrent-b".to_string()]),
                ..Default::default()
            })
            .await
            .unwrap()
        }
    );
    let _ = (r1, r2);

    let after_concurrent = server
        .get_paper_impl(GetPaperParams {
            id: Some(new_id),
            ..Default::default()
        })
        .await
        .unwrap();
    let final_tags: Vec<&str> = after_concurrent["tags"]
        .as_array()
        .unwrap()
        .iter()
        .map(|v| v.as_str().unwrap())
        .collect();
    assert!(final_tags.contains(&"mech-interp"));
    assert!(final_tags.contains(&"concurrent-a"));
    assert!(final_tags.contains(&"concurrent-b"));
}
