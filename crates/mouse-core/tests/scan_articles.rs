use mouse_core::LibraryScanner;
use std::time::Instant;

#[test]
fn test_scan_user_articles_directory() {
    let articles_dir = LibraryScanner::default_articles_dir();
    if !articles_dir.exists() {
        println!("Skipping real articles test, {:?} does not exist", articles_dir);
        return;
    }

    let scanner = LibraryScanner::new(&articles_dir);
    let start = Instant::now();
    let articles = scanner.scan();
    let duration = start.elapsed();

    println!(
        "Successfully scanned {} articles in {:.2} ms from {:?}",
        articles.len(),
        duration.as_secs_f64() * 1000.0,
        articles_dir
    );

    assert!(
        articles.len() >= 1000,
        "Expected at least 1,000 articles in ~/Articles, found {}",
        articles.len()
    );

    // Verify some articles have valid titles, authors, and BibTeX
    let sample = &articles[0];
    assert!(!sample.title.is_empty());
    assert!(!sample.authors.is_empty());

    let bib = sample.to_bibtex();
    assert!(bib.starts_with("@article{"));
    assert!(bib.contains("title   ="));
}
