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

#[test]
fn test_extract_old_and_new_arxiv_ids() {
    let header_old = "Robust Uncertainty Principles\narXiv:math/0409186v1 [math.NA] 10 Sep 2004\nEmmanuel Candes";
    assert_eq!(
        extract_arxiv_id_from_context("Candes.pdf", header_old),
        Some("math/0409186v1".to_string())
    );

    let header_new =
        "Published as ICLR paper\narXiv:2010.11929v2 [cs.CV] 3 Jun 2021\nAlexey Dosovitskiy";
    assert_eq!(
        extract_arxiv_id_from_context("Dosovitskiy.pdf", header_new),
        Some("2010.11929v2".to_string())
    );

    let header_hep = "D-Branes and Monopoles\narXiv:hep-th/9711200\nAuthor Name";
    assert_eq!(
        extract_arxiv_id_from_context("paper.pdf", header_hep),
        Some("hep-th/9711200".to_string())
    );
}

#[test]
fn test_extract_doi_and_pii_conversion() {
    // Normal DOI with trailing dot
    let text = "Published at https://doi.org/10.1190/1.1444455. Copyright 2002.";
    assert_eq!(
        extract_doi_from_context("file.pdf", text, None),
        Some("10.1190/1.1444455".to_string())
    );

    // Elsevier PII in raw pdfinfo metadata
    let pdfinfo_raw = "Title: PII: 0165-1684(91)90079-X\nCreator: Acrobat";
    assert_eq!(
        extract_doi_from_context("jutten.pdf", "Some text", Some(pdfinfo_raw)),
        Some("10.1016/0165-1684(91)90079-X".to_string())
    );

    // Elsevier PII in body text
    let body_text = "Signal Processing\nPII: S0898-1221(00)00101-2\nPergamon";
    assert_eq!(
        extract_doi_from_context("paper.pdf", body_text, None),
        Some("10.1016/S0898-1221(00)00101-2".to_string())
    );
}

#[test]
fn test_is_valid_embedded_title_rejects_junk() {
    assert!(!is_valid_embedded_title("TLE 3008 August.indb"));
    assert!(!is_valid_embedded_title("my thesis.dvi"));
    assert!(!is_valid_embedded_title("PII: 0165-1684(91)90079-X"));
    assert!(!is_valid_embedded_title("PII: S0898-1221(00)00101-2"));
    assert!(!is_valid_embedded_title(
        "This is the title of an example SEG abstract using Microsoft Word 11-point bold type"
    ));
    assert!(!is_valid_embedded_title("Microsoft Word - Tu P9 13"));
    assert!(!is_valid_embedded_title("untitled"));

    assert!(is_valid_embedded_title("Attention Is All You Need"));
    assert!(is_valid_embedded_title(
        "Variational full-waveform inversion"
    ));
}

#[test]
fn test_extract_candidate_title_multiline_heuristics() {
    // Conference banner skipping + spaced letter collapsing + multiline joining
    let dosovitskiy_text = "\
Published as a conference paper at ICLR 2021

A N I MAGE IS W ORTH 16 X 16 W ORDS :
T RANSFORMERS FOR I MAGE R ECOGNITION AT S CALE

arXiv:2010.11929v2 [cs.CV] 3 Jun 2021

Alexey Dosovitskiy∗,† , Lucas Beyer∗
";
    let title = extract_candidate_title_from_text(dosovitskiy_text);
    assert_eq!(
        title,
        Some(
            "AN IMAGE IS WORTH 16 X 16 WORDS : TRANSFORMERS FOR IMAGE RECOGNITION AT SCALE"
                .to_string()
        )
    );

    // Multiline subtitle joining with colon
    let candes_text = "\
Robust Uncertainty Principles:
Exact Signal Reconstruction from Highly Incomplete
Frequency Information

arXiv:math/0409186v1 [math.NA] 10 Sep 2004

Emmanuel Candes† , Justin Romberg†
";
    let candes_title = extract_candidate_title_from_text(candes_text);
    assert_eq!(
        candes_title,
        Some("Robust Uncertainty Principles: Exact Signal Reconstruction from Highly Incomplete Frequency Information".to_string())
    );

    // Skip publisher name and session code
    let jutten_text = "\
Signal Processing 24 (1991) 1-10
Elsevier
1
Blind separation of sources, Part I\" An adaptive algorithm
based on neuromimetic architecture
Christian Jutten and Jeanny Herault
";
    let jutten_title = extract_candidate_title_from_text(jutten_text);
    assert_eq!(
        jutten_title,
        Some("Blind separation of sources, Part I\" An adaptive algorithm based on neuromimetic architecture".to_string())
    );
}

#[test]
fn test_author_line_detection_stops_title_absorption() {
    // 1. Initial authors with affiliation digits
    let zhou_text = "\
86th EAGE Annual Conference & Exhibition
Least-squares Kirchhoff Imaging with a Simplified PSF Formula
C. Zhou1, N. Chemingui1, Y. He1, J. Brittan1
1 TGS
Summary
";
    assert_eq!(
        extract_candidate_title_from_text(zhou_text),
        Some("Least-squares Kirchhoff Imaging with a Simplified PSF Formula".to_string())
    );

    // 2. "by <Author>" line
    let kaplan_text = "\
Principal and Independent Component Analysis for Seismic Data
by
Sam T. Kaplan
B. Sc., The University of British Columbia, 2000
";
    assert_eq!(
        extract_candidate_title_from_text(kaplan_text),
        Some("Principal and Independent Component Analysis for Seismic Data".to_string())
    );

    // 3. Short title followed by single author with middle initial
    let donoho_text = "\
Compressed Sensing
David L. Donoho
Department of Statistics, Stanford University
";
    assert_eq!(
        extract_candidate_title_from_text(donoho_text),
        Some("Compressed Sensing".to_string())
    );

    // 4. Unicode accented authors separated by and
    let candes_text = "\
Curvelets – A Surprisingly Effective Nonadaptive Representation of Objects with Edges
Emmanuel J. Candès and David L. Donoho
Department of Statistics, Stanford University
";
    assert_eq!(
        extract_candidate_title_from_text(candes_text),
        Some(
            "Curvelets – A Surprisingly Effective Nonadaptive Representation of Objects with Edges"
                .to_string()
        )
    );

    // 5. Letter-spaced running header + journal header + special section banner
    let weglein_text = "\
M u l t i p l e a t t e n u a t i o n
864      The Leading Edge      August 2011
SPECIAL SECTION: M u l t i p l e a t t e n u a t i o n
Multiple attenuation: Recent advances and the road ahead (2011)
Abstract
";
    assert_eq!(
        extract_candidate_title_from_text(weglein_text),
        Some("Multiple attenuation: Recent advances and the road ahead (2011)".to_string())
    );

    // 6. Multi-line title where line 3 is author line
    let segformer_text = "\
SegFormer: Simple and Efficient Design for Semantic
Segmentation with Transformers
Enze Xie1, Wenhai Wang2, Zhiding Yu3, Anima Anandkumar3,4, Jose M. Alvarez3, Ping Luo1
1The University of Hong Kong
";
    assert_eq!(
        extract_candidate_title_from_text(segformer_text),
        Some(
            "SegFormer: Simple and Efficient Design for Semantic Segmentation with Transformers"
                .to_string()
        )
    );

    // 7. Column banner fragments from pdftotext
    let weglein_pdftotext = "\
SPECIAL
M u
l t i p l
SECTION:
e a tMt ue lntui ap tl ie o an t t e n u a t i o n

Multiple attenuation: Recent advances and the road ahead (2011)
ARTHUR B. WEGLEIN, SHIH-YING HSU, PAOLO TERENGHI, and XU LI, University of Houston
";
    assert_eq!(
        extract_candidate_title_from_text(weglein_pdftotext),
        Some("Multiple attenuation: Recent advances and the road ahead (2011)".to_string())
    );
}

#[test]
fn test_clean_spaced_letters_full_words() {
    assert_eq!(
        clean_spaced_letters("A N I MAGE IS W ORTH 16 X 16 W ORDS :"),
        "AN IMAGE IS WORTH 16 X 16 WORDS :"
    );
    assert_eq!(
        clean_spaced_letters("Normal Unspaced Title"),
        "Normal Unspaced Title"
    );
}

#[test]
fn test_is_usable_extracted_text() {
    assert!(!is_usable_extracted_text(""));
    assert!(!is_usable_extracted_text("   \x0c\x0c  "));
    // Type 3 font garbage without valid words
    let gibberish = "F—; =DK7I3].C?LM= @\"[7I%; F--™M, #   % d 1 0\"  #a %  OYE*; =\"=d@BIBC?L";
    assert!(!is_usable_extracted_text(gibberish));

    // Valid academic text
    let valid = "Mathematics of Reflection Seismology\nWilliam W. Symes\nDepartment of Computational and Applied Mathematics, Rice University";
    assert!(is_usable_extracted_text(valid));
}

#[test]
fn test_symes_header_ocr_extraction() {
    let ocr_text = "\
Mathematics of Reflection Seismology

William W. Symes*

August 2, 1998

Contents

1 Introduction and Overview
2 The Nature of Seismic Reflection Data
3 Acoustic Model of Reflection

*The Rice Inversion Project, Department of Computational and Applied Mathematics, Rice University, Houston TX 77251-1892
";

    assert_eq!(
        extract_candidate_title_from_text(ocr_text),
        Some("Mathematics of Reflection Seismology".to_string())
    );

    let authors = extract_candidate_authors_from_text(ocr_text);
    assert_eq!(authors.len(), 1);
    assert_eq!(authors[0].first_name, "William W.");
    assert_eq!(authors[0].last_name, "Symes");

    assert_eq!(extract_year_from_header_text(ocr_text), Some(1998));

    assert_eq!(
        crate::publisher::detect_venue_in_text(ocr_text),
        Some("The Rice Inversion Project, Rice University".to_string())
    );
}

#[test]
fn test_smart_extract_local_symes_book0_file() {
    let book0_path = crate::scanner::LibraryScanner::default_documents_dir()
        .join("Unknown/Unknown/Unknown - Unknown - book0.pdf.pdf");
    if book0_path.exists() {
        let doc = smart_extract_local(&book0_path);
        assert_eq!(doc.title, "Mathematics of Reflection Seismology");
        assert_eq!(doc.authors[0].last_name, "Symes");
        assert_eq!(doc.authors[0].first_name, "William W.");
        assert_eq!(doc.year, Some(1998));
        assert_eq!(doc.document_type, DocumentType::Report);
        assert!(doc
            .venue
            .as_deref()
            .unwrap_or("")
            .contains("Rice University"));
    }
}

#[test]
fn test_extract_references_snippet_from_text() {
    let mock_text = r#"
Introduction
Here is the beginning of a research paper discussing seismic wavefields.
Table of Contents: 1. Introduction, 2. Method, 3. References ... 10

Methodology
We formulate the wave equation in an acoustic isotropic medium.
Extensive equations and derivations follow here for multiple pages...
Padding out the document body to exceed the 25% threshold length for testing...
More body text describing experiments, synthetic tests, and field data examples...

REFERENCES

Alkhalifah, T., 1994, Transformation to zero offset in transversely isotropic media: CWP-162.
Tsvankin, I., 1995, Normal moveout from dipping reflectors: Geophysics, 60, 268-284.
Wapenaar, K., 2004, Retrieving the elastodynamic Green's function of an arbitrary inhomogeneous medium: Phys. Rev. Lett., 93, 254301.

APPENDIX A
DERIVATION OF THE RAY PARAMETER
Here is appendix text that should NOT be part of the bibliography snippet.
"#;

    let snippet = extract_references_snippet_from_text(mock_text);
    assert!(snippet.is_some(), "Expected references snippet to be found");
    let text = snippet.unwrap();
    assert!(text.contains("REFERENCES"));
    assert!(text.contains("Alkhalifah, T., 1994"));
    assert!(text.contains("Tsvankin, I., 1995"));
    assert!(text.contains("Wapenaar, K., 2004"));
    assert!(!text.contains("APPENDIX A"));
    assert!(!text.contains("DERIVATION OF THE RAY PARAMETER"));
}

#[test]
fn test_alkhalifah_tsvankin_authors() {
    let path = std::path::Path::new("/home/cdacosta/Articles/Alkhalifah, Tsvankin/1995/Alkhalifah, Tsvankin - 1995 - Velocity analysis for transversely isotropic media.pdf");
    if path.exists() {
        let doc = smart_extract_local(path);
        assert_eq!(
            doc.title,
            "Velocity analysis for transversely isotropic media"
        );
        assert_eq!(doc.authors.len(), 2);
        assert_eq!(doc.authors[0].last_name, "Alkhalifah");
        assert_eq!(doc.authors[1].last_name, "Tsvankin");
        assert_eq!(doc.year, Some(1995));
        assert_eq!(doc.venue.as_deref(), Some("Geophysics"));
    }
}
