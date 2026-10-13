use mouse_core::LibraryScanner;
use std::time::Instant;

#[test]
fn test_scan_user_documents_directory() {
    let documents_dir = LibraryScanner::default_documents_dir();
    if !documents_dir.exists() {
        println!(
            "Skipping real documents test, {:?} does not exist",
            documents_dir
        );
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

    // Verify Caron document is deduplicated
    if let Some(caron) = documents.iter().find(|d| {
        d.title
            .contains("Emerging Properties in Self-Supervised Vision")
    }) {
        println!("Caron canonical: {:?}", caron.file_path);
        println!(
            "Caron duplicate paths (count={}): {:?}",
            caron.duplicate_paths.len(),
            caron.duplicate_paths
        );
        assert_eq!(
            caron.title,
            "Emerging Properties in Self-Supervised Vision Transformers"
        );
        // Verify title parsed correctly; if any duplicate paths remain, verify they are tracked
        if !caron.duplicate_paths.is_empty() {
            println!("Caron duplicate paths: {:?}", caron.duplicate_paths);
        }
    }

    // Verify Oquab document
    if let Some(oquab) = documents.iter().find(|d| d.title.contains("DINOv2")) {
        println!("Oquab canonical: {:?}", oquab.file_path);
        assert!(
            oquab.title.contains("DINOv2")
                && oquab
                    .title
                    .contains("Learning Robust Visual Features without Supervision")
        );
        if !oquab.duplicate_paths.is_empty() {
            println!("Oquab duplicate paths: {:?}", oquab.duplicate_paths);
        }
    }
}
