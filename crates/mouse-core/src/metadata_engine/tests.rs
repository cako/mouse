use super::*;
use crate::test_utils::{mock_author, mock_document};

#[test]
fn test_prepare_document_chunks_short_paper() {
    let mut doc = mock_document("doc_short", "Short Note on Optimization");
    doc.authors = vec![mock_author("Jane", "Doe")];
    doc.year = Some(2023);
    doc.abstract_text = Some("This note summarizes gradient descent properties.".to_string());

    let chunks = prepare_document_chunks(&doc);
    // For a short paper without body text, only the overview chunk is generated
    assert_eq!(chunks.len(), 1);
    assert!(chunks[0].contains("Title: Short Note on Optimization"));
    assert!(chunks[0].contains("Jane Doe"));
    assert!(chunks[0].contains("Abstract: This note summarizes gradient descent properties."));
}

#[test]
fn test_prepare_document_chunks_long_paper() {
    let mut doc = mock_document("doc_long", "Comprehensive Treatise on Acoustic Wavefields");
    doc.authors = vec![mock_author("Alice", "Smith"), mock_author("Bob", "Jones")];
    doc.year = Some(2022);
    doc.venue = Some("Geophysical Journal International".to_string());
    doc.abstract_text =
        Some("We explore acoustic wave propagation in heterogeneous media.".to_string());

    // Generate ~12,000 characters of body text
    let paragraph = "Wavefield propagation in elastic and acoustic media obeys hyperbolic partial differential equations. Boundary conditions and source terms dictate the Green's function response in complex subsurface geologies.\n";
    let body_text = paragraph.repeat(60); // ~12,000 chars
    doc.fulltext_content = Some(body_text);

    let chunks = prepare_document_chunks(&doc);

    // Should generate Chunk 0 (overview) + multiple body chunks (each ~3,500 chars with overlap)
    assert!(chunks.len() >= 3);
    assert!(chunks[0].contains("Title: Comprehensive Treatise on Acoustic Wavefields"));
    assert!(chunks[0].contains("Abstract: We explore acoustic wave propagation"));

    // Check that body chunks are properly indexed and prefixed with contextual metadata
    assert!(chunks[1].contains("Passage 1"));
    assert!(chunks[1].contains("Title: Comprehensive Treatise on Acoustic Wavefields"));
    assert!(chunks[2].contains("Passage 2"));
}
