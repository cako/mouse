use super::*;
use crate::model::{DocumentType, ProcessingStatus};
use crate::test_utils::{mock_author, mock_document};
use std::io::Write;
use std::path::PathBuf;
use tempfile::tempdir;

fn make_long_body_text(seed_prefix: &str, watermark_line: Option<&str>) -> String {
    let mut lines = Vec::new();
    if let Some(wm) = watermark_line {
        lines.push(wm.to_string());
    }
    lines.push(seed_prefix.to_string());
    for i in 0..40 {
        lines.push(format!(
            "Seismic wavefield continuation and reverse time migration iteration {i} uses adjoint state gradients to reconstruct subsurface reflectivity accurately."
        ));
    }
    if let Some(wm) = watermark_line {
        lines.push(wm.to_string());
    }
    lines.join("\n")
}

#[test]
fn test_find_duplicates_exact_bytes() {
    let dir = tempdir().unwrap();
    let p1 = dir.path().join("Paper.pdf");
    let p2 = dir.path().join("Paper (2).pdf");
    let payload = b"%PDF-1.4\n1 0 obj\n<< /Type /Catalog >>\nendobj\nstream data payload";

    let mut f1 = File::create(&p1).unwrap();
    f1.write_all(payload).unwrap();
    let mut f2 = File::create(&p2).unwrap();
    f2.write_all(payload).unwrap();

    let mut doc1 = mock_document("id_a", "Some Paper");
    doc1.file_path = p1;
    doc1.file_name = "Paper.pdf".into();
    doc1.file_size_bytes = payload.len() as u64;

    let mut doc2 = mock_document("id_b", "Completely Different Metadata Title");
    doc2.file_path = p2;
    doc2.file_name = "Paper (2).pdf".into();
    doc2.file_size_bytes = payload.len() as u64;
    doc2.authors = vec![mock_author("Other", "Person")];

    let found = find_duplicate_candidates(&[doc1, doc2]);
    assert_eq!(found.len(), 1);
    assert_eq!(found[0].kind, DuplicateKind::ExactBytes);
    assert!((found[0].confidence - 1.0).abs() < 1e-6);
}

#[test]
fn test_find_duplicates_same_doi_and_same_arxiv_versions() {
    let mut doi1 = mock_document("d1", "Full Waveform Inversion");
    doi1.doi = Some("https://doi.org/10.1190/geo2018-0001.1".into());
    doi1.venue = Some("Geophysics".into());

    let mut doi2 = mock_document("d2", "Full Waveform Inversion (Copy)");
    doi2.doi = Some("10.1190/geo2018-0001.1".into());
    doi2.venue = Some("Geophysics".into());

    let mut ax1 = mock_document("a1", "Attention Is All You Need");
    ax1.arxiv_id = Some("1706.03762v1".into());
    ax1.venue = Some("arXiv".into());

    let mut ax2 = mock_document("a2", "Attention Is All You Need");
    ax2.arxiv_id = Some("arXiv:1706.03762v7".into());
    ax2.venue = Some("arXiv".into());

    let found = find_duplicate_candidates(&[doi1, doi2, ax1, ax2]);
    assert_eq!(found.len(), 2);
    assert!(found.iter().any(|c| c.kind == DuplicateKind::SameDoi));
    assert!(found.iter().any(|c| c.kind == DuplicateKind::SameArxiv));
}

#[test]
fn test_find_duplicates_preprint_vs_published() {
    // 1. arXiv preprint + Geophysics published paper (shared arxiv_id or title/author)
    let mut arxiv_pre = mock_document("pre_arxiv", "Elastic Marchenko Focusing");
    arxiv_pre.arxiv_id = Some("2001.01234".into());
    arxiv_pre.venue = Some("arXiv".into());
    arxiv_pre.year = Some(2020);
    arxiv_pre.authors = vec![mock_author("Matteo", "Ravasi")];

    let mut pub_geo = mock_document("pub_geo", "Elastic Marchenko Focusing");
    pub_geo.doi = Some("10.1190/geo2020-0500.1".into());
    pub_geo.venue = Some("Geophysics".into());
    pub_geo.year = Some(2021);
    pub_geo.authors = vec![mock_author("Matteo", "Ravasi")];

    let res1 = find_duplicate_candidates(&[arxiv_pre, pub_geo]);
    assert_eq!(res1.len(), 1);
    assert_eq!(res1[0].kind, DuplicateKind::PreprintPublished);

    // 2. bioRxiv preprint DOI + Nature published DOI
    let mut bio_pre = mock_document("pre_bio", "Cellular Spatial Mapping");
    bio_pre.doi = Some("10.1101/2021.04.01.438000".into());
    bio_pre.venue = Some("bioRxiv".into());
    bio_pre.year = Some(2021);
    bio_pre.authors = vec![mock_author("Jane", "Doe")];

    let mut nature_pub = mock_document("pub_nature", "Cellular Spatial Mapping");
    nature_pub.doi = Some("10.1038/s41586-022-00001-1".into());
    nature_pub.venue = Some("Nature".into());
    nature_pub.year = Some(2022);
    nature_pub.authors = vec![mock_author("Jane", "Doe")];

    let res2 = find_duplicate_candidates(&[bio_pre, nature_pub]);
    assert_eq!(res2.len(), 1);
    assert_eq!(res2[0].kind, DuplicateKind::PreprintPublished);
}

#[test]
fn test_find_duplicates_watermarked_semantic_text() {
    let mut copy_a = mock_document("wm_a", "Downloaded Scan A");
    copy_a.authors = vec![mock_author("Alice", "Smith")];
    copy_a.year = Some(2015);
    copy_a.venue = Some("Venue A".into());
    copy_a.pdftotext_content = Some(make_long_body_text(
        "Section 1 Introduction",
        Some("Downloaded from library.seg.org by IP address 192.0.2.44 on 2024-01-10."),
    ));

    let mut copy_b = mock_document("wm_b", "Completely Unrelated Filename");
    copy_b.authors = vec![mock_author("Bob", "Jones")];
    copy_b.year = Some(2024);
    copy_b.venue = Some("Venue B".into());
    copy_b.pdftotext_content = Some(make_long_body_text(
        "Section 1 Introduction",
        Some("Downloaded from library.seg.org by IP address 198.51.100.99 on 2025-06-01. Copyright SEG."),
    ));

    let found = find_duplicate_candidates(&[copy_a, copy_b]);
    assert_eq!(found.len(), 1);
    assert_eq!(found[0].kind, DuplicateKind::SemanticText);
    assert!(found[0].confidence >= 0.75);
}

#[test]
fn test_find_duplicates_exclusions_conference_slides_supplementary() {
    // 1. Conference expanded abstract vs Full Journal paper
    let mut conf = mock_document("conf_1", "Least-Squares Reverse Time Migration");
    conf.venue = Some("SEG Technical Program Expanded Abstracts".into());
    conf.year = Some(2016);
    conf.authors = vec![mock_author("Carlos", "da Costa")];
    conf.document_type = DocumentType::ConferenceProceedings;
    conf.pdftotext_content = Some(make_long_body_text("Conference abstract", None));

    let mut journal = mock_document("jour_1", "Least-Squares Reverse Time Migration");
    journal.venue = Some("Geophysics".into());
    journal.year = Some(2017);
    journal.authors = vec![mock_author("Carlos", "da Costa")];
    journal.document_type = DocumentType::JournalArticle;
    journal.pdftotext_content = Some(make_long_body_text("Journal paper", None));

    assert!(find_duplicate_candidates(&[conf, journal.clone()]).is_empty());

    // 2. Presentation slides vs Main paper
    let mut slides = mock_document("slides_1", "Least-Squares Reverse Time Migration");
    slides.file_path = PathBuf::from("/tmp/lsrtm_slides.pdf");
    slides.file_name = "lsrtm_slides.pdf".into();
    slides.document_type = DocumentType::Presentation;
    slides.authors = vec![mock_author("Carlos", "da Costa")];
    slides.year = Some(2017);

    assert!(find_duplicate_candidates(&[slides, journal.clone()]).is_empty());

    // 3. Supplementary material vs Main paper
    let mut supp = mock_document("supp_1", "Least-Squares Reverse Time Migration");
    supp.file_path = PathBuf::from("/tmp/Ravasi - 2020 - Supplementary Material.pdf");
    supp.file_name = "Ravasi - 2020 - Supplementary Material.pdf".into();
    supp.authors = vec![mock_author("Carlos", "da Costa")];
    supp.year = Some(2017);
    supp.processing_status = ProcessingStatus::Parsed;

    assert!(find_duplicate_candidates(&[supp, journal]).is_empty());
}
