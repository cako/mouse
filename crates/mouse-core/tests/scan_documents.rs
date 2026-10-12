use mouse_core::LibraryScanner;
use std::time::Instant;

#[test]
fn test_scan_user_documents_directory() {
    let documents_dir = LibraryScanner::default_documents_dir();
    if !documents_dir.exists() {
        println!("Skipping real documents test, {:?} does not exist", documents_dir);
        return;
    }

    let scanner = LibraryScanner::new(&documents_dir);
    let start = Instant::now();
    let documents = scanner.scan();
    let duration = start.elapsed();

    println!(
        "Successfully scanned {} documents in {:.2} ms from {:?}",
        documents.len(),
        duration.as_secs_f64() * 1000.0,
        documents_dir
    );

    assert!(
        documents.len() >= 1000,
        "Expected at least 1,000 documents in ~/Articles, found {}",
        documents.len()
    );

    // Verify documents have valid titles, authors, and BibTeX
    let sample = &documents[0];
    assert!(!sample.title.is_empty());
    assert!(!sample.authors.is_empty());

    let bib = sample.to_bibtex();
    assert!(bib.starts_with("@article{"));
    assert!(bib.contains("title   ="));
}
