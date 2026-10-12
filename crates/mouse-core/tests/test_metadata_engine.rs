use mouse_core::{Database, FulltextFormat, MetadataEngine};
use std::path::PathBuf;

#[test]
fn test_metadata_engine_three_papers() {
    // Create isolated test database
    let db = Database::open_in_memory().expect("in-memory db");
    let engine = MetadataEngine::new(db.clone());

    let sample_dir = [
        PathBuf::from("sample_articles"),
        PathBuf::from("../../sample_articles"),
        PathBuf::from("/home/cdacosta/Coding/rust/mouse/sample_articles"),
    ]
    .into_iter()
    .find(|p| p.exists())
    .expect("Find sample_articles directory");

    let paper1_path = sample_dir.join("Vaswani et al. - 2017 - Attention Is All You Need.pdf");
    let paper2_path = sample_dir.join("Camacho et al. - 2019 - Phase Coherence Imaging Principles, applications and current developments.pdf");
    let paper3_path = sample_dir.join("da Costa Filho, Duarte, Tygel - 2013 - Multiple attenuation through independent component analysis a case study.pdf");

    println!("\n=== PROCESSING PAPER 1: Vaswani et al. (arXiv & LaTeX source) ===");
    let doc1 = engine.process_document(&paper1_path).expect("process paper 1");
    println!("Paper 1 Title: {}", doc1.title);
    println!("Paper 1 Authors: {:?}", doc1.author_names());
    println!("Paper 1 Pub Date: {:?}", doc1.publication_date);
    println!("Paper 1 Venue: {:?}", doc1.venue);
    println!("Paper 1 Publisher: {:?}", doc1.publisher);
    println!("Paper 1 DOI: {:?}", doc1.doi);
    println!("Paper 1 arXiv: {:?}", doc1.arxiv_id);
    println!("Paper 1 Fulltext Format: {}", doc1.fulltext_format);
    println!("Paper 1 Fulltext Length: {} chars", doc1.fulltext_content.as_deref().unwrap_or("").len());
    println!("Paper 1 References Count: {}", doc1.references.len());
    println!("Paper 1 Files: {:?}", doc1.files);

    assert_eq!(doc1.title, "Attention Is All You Need");
    assert!(!doc1.authors.is_empty());
    assert_eq!(doc1.authors[0].first_name, "Ashish");
    assert_eq!(doc1.authors[0].last_name, "Vaswani");
    assert!(doc1.arxiv_id.as_deref().unwrap().starts_with("1706.03762"));
    assert_eq!(doc1.fulltext_format, FulltextFormat::Tex);
    assert!(doc1.fulltext_content.as_ref().unwrap().contains("\\documentclass") || doc1.fulltext_content.as_ref().unwrap().contains("Attention"));

    println!("\n=== PROCESSING PAPER 2: Camacho et al. (CrossRef & DOI) ===");
    let doc2 = engine.process_document(&paper2_path).expect("process paper 2");
    println!("Paper 2 Title: {}", doc2.title);
    println!("Paper 2 Authors: {:?}", doc2.author_names());
    println!("Paper 2 Pub Date: {:?}", doc2.publication_date);
    println!("Paper 2 Venue: {:?}", doc2.venue);
    println!("Paper 2 Publisher: {:?}", doc2.publisher);
    println!("Paper 2 DOI: {:?}", doc2.doi);
    println!("Paper 2 arXiv: {:?}", doc2.arxiv_id);
    println!("Paper 2 Fulltext Format: {}", doc2.fulltext_format);
    println!("Paper 2 References Count: {}", doc2.references.len());

    assert!(doc2.title.contains("Phase Coherence Imaging"));
    assert_eq!(doc2.authors.len(), 4);
    assert_eq!(doc2.authors[0].full_name(), "Jorge Camacho");
    assert_eq!(doc2.authors[1].full_name(), "Carlos Fritsch");
    assert_eq!(doc2.authors[2].full_name(), "Jorge Fernandez-Cruza");
    assert_eq!(doc2.authors[3].full_name(), "Montserrat Parrilla");
    assert_eq!(doc2.doi.as_deref(), Some("10.1121/2.0001201"));
    assert_eq!(doc2.publisher.as_deref(), Some("AIP / Acoustical Society of America"));

    println!("\n=== PROCESSING PAPER 3: da Costa Filho et al. (SBGf / Text & Embedded Fallback) ===");
    let doc3 = engine.process_document(&paper3_path).expect("process paper 3");
    println!("Paper 3 Title: {}", doc3.title);
    println!("Paper 3 Authors: {:?}", doc3.author_names());
    println!("Paper 3 Pub Date: {:?}", doc3.publication_date);
    println!("Paper 3 Venue: {:?}", doc3.venue);
    println!("Paper 3 Publisher: {:?}", doc3.publisher);
    println!("Paper 3 DOI: {:?}", doc3.doi);
    println!("Paper 3 Fulltext Format: {}", doc3.fulltext_format);
    println!("Paper 3 References Count: {}", doc3.references.len());
    if !doc3.references.is_empty() {
        println!("Sample Reference: {}", doc3.references[0].display_citation());
    }

    assert!(doc3.title.contains("Multiple attenuation"));
    assert_eq!(doc3.authors.len(), 3);
    assert_eq!(doc3.authors[0].first_name, "Carlos A.");
    assert_eq!(doc3.authors[0].last_name, "da Costa Filho");
    assert_eq!(doc3.authors[1].full_name(), "Leonardo T. Duarte");
    assert_eq!(doc3.authors[2].full_name(), "Martin Tygel");
    assert_eq!(doc3.publisher.as_deref(), Some("Sociedade Brasileira de Geofísica (SBGf)"));

    // Verify all 3 saved into database
    assert_eq!(db.count_documents().unwrap(), 3);
    println!("\n✓ Database contains 3 documents!");
}
