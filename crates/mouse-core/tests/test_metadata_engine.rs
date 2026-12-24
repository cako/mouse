use mouse_core::{Database, FulltextFormat, MetadataEngine};
use std::path::PathBuf;

#[test]
fn test_metadata_engine_three_papers() {
    let db = Database::open_in_memory().expect("in-memory db");
    let engine = MetadataEngine::new(db.clone());

    let Some(sample_dir) = [
        PathBuf::from("sample_articles"),
        PathBuf::from("../../sample_articles"),
        PathBuf::from("/home/cdacosta/Coding/rust/mouse/sample_articles"),
    ]
    .into_iter()
    .find(|p| p.exists()) else {
        eprintln!("Skipping test_metadata_engine_three_papers: sample_articles/ not present");
        return;
    };

    let paper1_path = sample_dir.join("Vaswani et al. - 2017 - Attention Is All You Need.pdf");
    let paper2_path = sample_dir.join("Camacho et al. - 2019 - Phase Coherence Imaging Principles, applications and current developments.pdf");
    let paper3_path = sample_dir.join("da Costa Filho, Duarte, Tygel - 2013 - Multiple attenuation through independent component analysis a case study.pdf");

    println!("\n=== PROCESSING PAPER 1: Vaswani et al. (arXiv & LaTeX source) ===");
    let doc1 = engine
        .process_document(&paper1_path)
        .expect("process paper 1");
    assert_eq!(doc1.title, "Attention Is All You Need");
    assert_eq!(doc1.authors[0].first_name, "Ashish");
    assert_eq!(doc1.authors[0].last_name, "Vaswani");
    assert_eq!(doc1.fulltext_format, FulltextFormat::Tex);
    assert_eq!(doc1.venue_short.as_deref(), Some("arXiv"));

    println!("\n=== PROCESSING PAPER 2: Camacho et al. (CrossRef & DOI) ===");
    let doc2 = engine
        .process_document(&paper2_path)
        .expect("process paper 2");
    assert_eq!(doc2.authors.len(), 4);
    assert_eq!(doc2.authors[0].full_name(), "Jorge Camacho");
    assert_eq!(doc2.authors[1].full_name(), "Carlos Fritsch");
    assert_eq!(doc2.authors[2].full_name(), "Jorge Fernandez-Cruza");
    assert_eq!(doc2.authors[3].full_name(), "Montserrat Parrilla");
    assert!(
        doc2.venue.as_deref() == Some("Proceedings of Meetings on Acoustics")
            || doc2.venue.as_deref() == Some("178th Meeting of the Acoustical Society of America")
    );
    assert_eq!(
        doc2.publisher.as_deref(),
        Some("AIP / Acoustical Society of America")
    );

    println!(
        "\n=== PROCESSING PAPER 3: da Costa Filho et al. (SBGf / Text & Embedded Fallback) ==="
    );
    let doc3 = engine
        .process_document(&paper3_path)
        .expect("process paper 3");
    assert_eq!(doc3.authors.len(), 3);
    assert_eq!(doc3.authors[0].first_name, "Carlos A.");
    assert_eq!(doc3.authors[0].last_name, "da Costa Filho");
    assert_eq!(doc3.authors[1].full_name(), "Leonardo T. Duarte");
    assert_eq!(doc3.authors[2].full_name(), "Martin Tygel");
    assert_eq!(
        doc3.venue.as_deref(),
        Some("International Congress of the Brazilian Geophysical Society")
    );
    assert_eq!(doc3.venue_short.as_deref(), Some("Proc. SBGf"));
    assert!(
        doc3.publisher.as_deref() == Some("Society of Exploration Geophysicists (SEG)")
            || doc3.publisher.as_deref() == Some("Sociedade Brasileira de Geofísica (SBGf)")
    );

    assert_eq!(db.count_documents().unwrap(), 3);
}

#[test]
fn test_metadata_engine_ten_papers_with_simhash_graph() {
    let db = Database::open_in_memory().expect("in-memory db");
    let engine = MetadataEngine::new(db.clone());

    let Some(sample_dir) = [
        PathBuf::from("sample_articles"),
        PathBuf::from("../../sample_articles"),
        PathBuf::from("/home/cdacosta/Coding/rust/mouse/sample_articles"),
    ]
    .into_iter()
    .find(|p| p.exists()) else {
        eprintln!("Skipping test_metadata_engine_three_papers: sample_articles/ not present");
        return;
    };

    let paper_filenames = [
        "Vaswani et al. - 2017 - Attention Is All You Need.pdf",
        "Camacho et al. - 2019 - Phase Coherence Imaging Principles, applications and current developments.pdf",
        "da Costa Filho, Duarte, Tygel - 2013 - Multiple attenuation through independent component analysis a case study.pdf",
        "da Costa Filho, Meles, Curtis - 2017 - Elastic internal multiple analysis and attenuation using Marchenko and interferometric methods.pdf",
        "Wapenaar et al. - 2011 - Seismic interferometry by crosscorrelation and by multidimensional deconvolution a systematic comparison.pdf",
        "Virieux - 1984 - SH-wave propagation in heterogeneous media Velocity‐stress finite‐difference method.pdf",
        "Tarantola - 1986 - A strategy for nonlinear elastic inversion of seismic reflection data.pdf",
        "Touvron et al. - 2021 - Training data-efficient image transformers & distillation through attention.pdf",
        "Xie et al. - 2021 - SegFormer Simple and Efficient Design for Semantic Segmentation with Transformers.pdf",
        "Zhang, Curtis - 2020 - Variational full-waveform inversion.pdf",
    ];

    println!("\n==========================================================================================");
    println!("=== RUNNING METADATA ENGINE OVER 10 DIVERSE RESEARCH PAPERS ===");
    println!("==========================================================================================");

    let mut processed_docs = Vec::new();

    for (i, fname) in paper_filenames.iter().enumerate() {
        let path = sample_dir.join(fname);
        assert!(path.exists(), "File must exist: {:?}", path);

        let doc = engine.process_document(&path).unwrap_or_else(|e| {
            panic!(
                "Failed processing paper {}: {} - Error: {:?}",
                i + 1,
                fname,
                e
            );
        });

        println!("\n------------------------------------------------------------------------------------------");
        println!("[Paper {}/10] {}", i + 1, doc.title);
        println!(
            "  Authors ({}): {}",
            doc.authors.len(),
            doc.display_authors()
        );
        println!("  Pub Date: {:?}", doc.publication_date);
        println!("  Venue (Long): {:?}", doc.venue);
        println!("  Venue (Short): {:?}", doc.venue_short);
        println!("  Publisher: {:?}", doc.publisher);
        println!("  DOI: {:?}", doc.doi);
        println!("  arXiv: {:?}", doc.arxiv_id);
        println!("  Fulltext Format: {}", doc.fulltext_format);
        println!("  SimHash: {:016x}", doc.simhash.unwrap_or(0));
        println!("  References Extracted: {}", doc.references.len());
        if !doc.references.is_empty() {
            println!(
                "  Sample Reference: {}",
                doc.references[0].display_citation()
            );
        }

        processed_docs.push(doc);
    }

    // Inspect cross-document citations
    for (i, d) in processed_docs.iter().enumerate() {
        for r in &d.references {
            for (j, target) in processed_docs.iter().enumerate() {
                if i != j {
                    let doi_match = r.doi.is_some() && r.doi == target.doi;
                    let arxiv_match = r.arxiv_id.is_some() && r.arxiv_id == target.arxiv_id;
                    let target_author = target
                        .authors
                        .first()
                        .map(|a| a.last_name.to_lowercase())
                        .unwrap_or_default();
                    let raw_lower = r.raw_citation.as_deref().unwrap_or("").to_lowercase();
                    let title_lower = r.title.as_deref().unwrap_or("").to_lowercase();
                    let target_title_words: Vec<&str> = target
                        .title
                        .split_whitespace()
                        .filter(|w| w.len() > 3)
                        .collect();
                    let title_overlap = target_title_words
                        .iter()
                        .filter(|w| {
                            raw_lower.contains(&w.to_lowercase())
                                || title_lower.contains(&w.to_lowercase())
                        })
                        .count();

                    if doi_match
                        || arxiv_match
                        || (raw_lower.contains(&target_author) && title_overlap >= 3)
                    {
                        println!("  [Citation Link Candidate] Paper {} ('{}') -> Paper {} ('{}') | Ref DOI: {:?} vs Target DOI: {:?} | Ref Title: {:?}",
                            i + 1, d.title, j + 1, target.title, r.doi, target.doi, r.title);
                    }
                }
            }
        }
    }

    // Resolve citation graph edges across all 10 papers
    let resolved_edges = db.resolve_reference_edges().expect("resolve graph edges");
    println!("\n==========================================================================================");
    println!("✓ Successfully processed all 10 papers into SQLite!");
    println!(
        "✓ Resolved {} cross-document citation graph edges locally!",
        resolved_edges
    );
    println!("==========================================================================================");

    // Verify all 10 saved
    assert_eq!(db.count_documents().unwrap(), 10);
    assert_eq!(processed_docs.len(), 10);

    for doc in &processed_docs {
        assert!(!doc.title.is_empty());
        assert!(!doc.authors.is_empty());
        assert!(doc.simhash.is_some(), "Document must have computed SimHash");
        // Verify venue representation: if venue exists, display helper works
        if let Some(v_long) = &doc.venue {
            assert!(!v_long.trim().is_empty());
        }
    }
}

#[test]
fn test_process_arxiv_1805_02632() {
    let p = mouse_core::LibraryScanner::default_documents_dir().join("1805.02632.pdf");
    if !p.exists() {
        return;
    }
    let db = Database::open_in_memory().expect("in-memory db");
    let engine = MetadataEngine::new(db.clone());

    let doc = engine.process_document(&p).expect("process 1805.02632");
    println!("Processed 1805.02632 title: {}", doc.title);
    println!("Processed 1805.02632 authors: {}", doc.display_authors());
    println!("Processed 1805.02632 year: {:?}", doc.year);
    assert_eq!(
        doc.title,
        "Stochastic Quasi-Gradient Methods: Variance Reduction via Jacobian Sketching"
    );
    assert_eq!(doc.authors.len(), 3);
    assert_eq!(doc.year, Some(2018));
    assert_eq!(doc.arxiv_id, Some("1805.02632".to_string()));
}

#[test]
fn test_smart_extract_local_and_populate_identifiers() {
    let Some(sample_dir) = [
        PathBuf::from("sample_articles"),
        PathBuf::from("../../sample_articles"),
        PathBuf::from("/home/cdacosta/Coding/rust/mouse/sample_articles"),
    ]
    .into_iter()
    .find(|p| p.exists()) else {
        eprintln!("Skipping test_metadata_engine_three_papers: sample_articles/ not present");
        return;
    };

    let paper_path = sample_dir.join("Vaswani et al. - 2017 - Attention Is All You Need.pdf");

    // 1. Smart local extraction (best-guess regex/smart text only pipeline)
    let local_doc = mouse_core::smart_extract_local(&paper_path);
    assert_eq!(local_doc.title, "Attention Is All You Need");
    assert!(local_doc
        .arxiv_id
        .as_deref()
        .unwrap()
        .starts_with("1706.03762"));
    assert_eq!(
        local_doc.processing_status,
        mouse_core::ProcessingStatus::Parsed
    );

    // 2. Populate from identifiers (button 1 action)
    let db = Database::open_in_memory().expect("in-memory db");
    let engine = MetadataEngine::new(db.clone());
    let populated_doc = engine
        .populate_from_identifiers(&local_doc)
        .expect("populate from arxiv id");
    assert_eq!(populated_doc.title, "Attention Is All You Need");
    assert_eq!(populated_doc.authors[0].last_name, "Vaswani");
    assert_eq!(
        populated_doc.processing_status,
        mouse_core::ProcessingStatus::Enriched
    );
}
