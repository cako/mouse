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
fn test_prepare_document_chunks_medium_paper_fits_single_nomic_chunk() {
    let mut doc = mock_document("doc_med", "Acoustic Wavefields Note");
    doc.authors = vec![mock_author("Alice", "Smith")];
    doc.year = Some(2022);
    doc.abstract_text = Some("Short abstract.".to_string());
    doc.tex_content = Some(
        "% private tex comment that should be stripped\n\\section{Intro}\nWavefield equation 12\\%.\n"
            .to_string()
            + &"Wavefield propagation obeys hyperbolic PDEs. ".repeat(200),
    );
    doc.fulltext_format = FulltextFormat::Tex;

    let chunks = prepare_document_chunks(&doc);
    assert_eq!(chunks.len(), 1);
    assert!(chunks[0].contains("Title: Acoustic Wavefields Note"));
    assert!(chunks[0].contains("\\section{Intro}"));
    assert!(chunks[0].contains("12\\%"));
    assert!(!chunks[0].contains("private tex comment"));
}

#[test]
fn test_prepare_document_chunks_long_paper() {
    let mut doc = mock_document("doc_long", "Comprehensive Treatise on Acoustic Wavefields");
    doc.authors = vec![mock_author("Alice", "Smith"), mock_author("Bob", "Jones")];
    doc.year = Some(2022);
    doc.venue = Some("Geophysical Journal International".to_string());
    doc.abstract_text =
        Some("We explore acoustic wave propagation in heterogeneous media.".to_string());

    // Generate ~40,000 characters of body text (> 20,000 char single-chunk threshold for Nomic 8k)
    let paragraph = "Wavefield propagation in elastic and acoustic media obeys hyperbolic partial differential equations. Boundary conditions and source terms dictate the Green's function response in complex subsurface geologies.\n";
    let body_text = paragraph.repeat(200);
    doc.fulltext_content = Some(body_text);

    let chunks = prepare_document_chunks(&doc);

    // Should generate Chunk 0 (overview) + multiple body chunks (18,000 chars each with 1,500 overlap)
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
            "An image is worth 16 X 16 Words : Transformers for image recognition at scale"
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

    // Long Type-3 CMap mojibake blob with accidental 2-letter tokens ("at", "to") must still be rejected
    let long_mojibake = format!(
        "{} at {} to {}",
        "prqJsutwvZxzy\\{({)|~} {g€gtw ƒ‚„xD… ".repeat(20),
        "st†qZ{gxD‚a‡?ˆŠ‰‹€Œ {ŽZ€)‡D U}Z‚a ".repeat(20),
        "t„qZ{…xD™atŒP…} x;‚atVsuŽ ".repeat(20)
    );
    assert!(!is_usable_extracted_text(&long_mojibake));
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
    let Some(home) = std::env::var_os("HOME").map(std::path::PathBuf::from) else {
        return;
    };
    let path = home.join("Articles/Alkhalifah, Tsvankin/1995/Alkhalifah, Tsvankin - 1995 - Velocity analysis for transversely isotropic media.pdf");
    if path.exists() {
        let doc = smart_extract_local(&path);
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

#[test]
fn test_parse_djvu_metadata_and_extensions() {
    let raw = "\
title\t\"Wavefield \\\"Imaging\\\" in Anisotropic Media\\\\Part 1\"\n\
author\t\"Alice Smith, Bob Jones\"\n\
creator\t\"Ignored Creator\"\n\
keywords\t\"seismology, anisotropy; migration\"\n\
creationdate\t\"1999-05-01\"\n\
year\t\"2014\"\n";

    let (title, authors, keywords, year) = parse_djvu_metadata(raw);
    assert_eq!(
        title.as_deref(),
        Some("Wavefield \"Imaging\" in Anisotropic Media\\Part 1")
    );
    assert_eq!(authors.len(), 2);
    assert_eq!(authors[0].full_name(), "Alice Smith");
    assert_eq!(authors[1].full_name(), "Bob Jones");
    assert_eq!(keywords, vec!["seismology", "anisotropy", "migration"]);
    assert_eq!(year, Some(2014));

    assert!(!is_valid_embedded_title("scan.djvu"));
    assert!(!is_valid_embedded_title("scan.djv"));
    assert_eq!(
        extract_arxiv_id_from_context("2010.11929.djvu", ""),
        Some("2010.11929".to_string())
    );
    assert_eq!(
        extract_arxiv_id_from_context("2010.11929.DJV", ""),
        Some("2010.11929".to_string())
    );
    assert!(crate::model::is_raw_hash_filename("1805.02632.djvu"));
    assert!(crate::model::is_raw_hash_filename("book0.djv"));
}

fn djvulibre_tools_available() -> bool {
    ["c44", "djvm", "djvused", "djvutxt", "ddjvu"]
        .iter()
        .all(|bin| {
            std::process::Command::new("which")
                .arg(bin)
                .output()
                .is_ok_and(|o| o.status.success())
        })
}

fn write_test_ppm(path: &Path) {
    let mut bytes = Vec::from(b"P6\n64 64\n255\n".as_slice());
    bytes.extend(std::iter::repeat_n(240u8, 64 * 64 * 3));
    std::fs::write(path, bytes).expect("write test ppm");
}

#[test]
fn test_djvu_multipage_extraction_pipeline() {
    if !djvulibre_tools_available() {
        return;
    }

    let dir = tempfile::tempdir().expect("create tempdir");
    let ppm1 = dir.path().join("p1.ppm");
    let ppm2 = dir.path().join("p2.ppm");
    let djvu1 = dir.path().join("p1.djvu");
    let djvu2 = dir.path().join("p2.djvu");
    let bundled = dir.path().join("sample_paper.djvu");

    write_test_ppm(&ppm1);
    write_test_ppm(&ppm2);

    assert!(std::process::Command::new("c44")
        .arg(&ppm1)
        .arg(&djvu1)
        .status()
        .unwrap()
        .success());
    assert!(std::process::Command::new("c44")
        .arg(&ppm2)
        .arg(&djvu2)
        .status()
        .unwrap()
        .success());
    assert!(std::process::Command::new("djvm")
        .arg("-c")
        .arg(&bundled)
        .arg(&djvu1)
        .arg(&djvu2)
        .status()
        .unwrap()
        .success());

    let script = r#"create-shared-ant
set-meta
title	"Elastic Wave Inversion in Heterogeneous Media"
author	"Jane Doe, John Roe"
keywords	"inversion, seismic"
year	"2021"
doi	"10.1190/geo2021-0001.1"
.
select 1
set-txt
(page 0 0 64 64 "Elastic Wave Inversion in Heterogeneous Media\nPublished 2021\nAbstract: We study seismic wave propagation and inversion results in detail.\nDOI: 10.1190/geo2021-0001.1\n")
.
select 2
set-txt
(page 0 0 64 64 "Discussion and conclusions on wavefield analysis.\n\nREFERENCES\n\nTarantola, A., 1986, A strategy for nonlinear elastic inversion of seismic reflection data: Geophysics, 51, 1893-1903.\nVirieux, J., 1984, SH-wave propagation in heterogeneous media: Geophysics, 49, 1933-1942.\n")
.
"#;
    let script_path = dir.path().join("inject.dsed");
    std::fs::write(&script_path, script).unwrap();
    assert!(std::process::Command::new("djvused")
        .arg("-f")
        .arg(&script_path)
        .arg("-s")
        .arg(&bundled)
        .status()
        .unwrap()
        .success());

    assert_eq!(get_pdf_page_count(&bundled), Some(2));

    let (emb_title, emb_authors, emb_kw, emb_year, raw_info) = extract_pdf_embedded_info(&bundled);
    assert_eq!(
        emb_title.as_deref(),
        Some("Elastic Wave Inversion in Heterogeneous Media")
    );
    assert_eq!(emb_authors.len(), 2);
    assert_eq!(emb_authors[0].full_name(), "Jane Doe");
    assert_eq!(emb_authors[1].full_name(), "John Roe");
    assert_eq!(emb_kw, vec!["inversion", "seismic"]);
    assert_eq!(emb_year, Some(2021));
    assert!(raw_info.contains("10.1190/geo2021-0001.1"));

    let (header, pages) = extract_pdf_header_text(&bundled);
    assert_eq!(pages, 2);
    assert!(header.contains("Elastic Wave Inversion"));

    let (fulltext_opt, fmt) = extract_fulltext(&bundled);
    assert_eq!(fmt, FulltextFormat::Txt);
    let fulltext = fulltext_opt.expect("fulltext extracted");
    assert!(fulltext.contains("Abstract:"));
    assert!(fulltext.contains("REFERENCES"));

    let refs = locate_and_extract_references_text(&bundled, None).expect("references found");
    assert!(refs.contains("Tarantola, A., 1986"));

    let pngs = render_pdf_pages_to_png(&bundled, 1, 2);
    assert_eq!(pngs.len(), 2);
    for png in &pngs {
        assert!(png.starts_with(b"\x89PNG\r\n\x1a\n"));
    }

    let doc = smart_extract_local(&bundled);
    assert!(doc.is_djvu());
    assert_eq!(doc.title, "Elastic Wave Inversion in Heterogeneous Media");
    assert_eq!(doc.year, Some(2021));
    assert_eq!(doc.doi.as_deref(), Some("10.1190/geo2021-0001.1"));
    assert_eq!(doc.processing_status, ProcessingStatus::Parsed);
}

#[test]
fn test_djvu_single_page_textless_handles_clamping_and_empty_text() {
    if !djvulibre_tools_available() {
        return;
    }

    let dir = tempfile::tempdir().expect("create tempdir");
    let ppm = dir.path().join("blank.ppm");
    let djvu = dir.path().join("blank.djvu");
    write_test_ppm(&ppm);

    assert!(std::process::Command::new("c44")
        .arg(&ppm)
        .arg(&djvu)
        .status()
        .unwrap()
        .success());

    assert_eq!(get_pdf_page_count(&djvu), Some(1));
    assert_eq!(extract_fulltext(&djvu), (None, FulltextFormat::None));

    let (header, pages) = extract_pdf_header_text(&djvu);
    assert_eq!(pages, 1);
    assert!(header.is_empty());
}

#[test]
fn test_apply_arxiv_tex_fulltext_replaces_local_pdftotext() {
    let mut doc = crate::test_utils::mock_document("ax_replace", "Wavefield Paper");
    doc.pdftotext_content = Some("local extracted text".to_string());
    doc.fulltext_content = Some("local extracted text".to_string());
    doc.fulltext_format = FulltextFormat::Txt;
    doc.tags.push("arxiv:no_tex".to_string());

    let tex = "\\section{Intro} Exact LaTeX source".to_string();
    apply_arxiv_tex_fulltext(&mut doc, tex.clone(), Vec::new());

    assert_eq!(doc.tex_content.as_deref(), Some(tex.as_str()));
    assert_eq!(doc.fulltext_content.as_deref(), Some(tex.as_str()));
    assert_eq!(doc.fulltext_format, FulltextFormat::Tex);
    assert!(doc.pdftotext_content.is_none());
    assert!(!doc.tags.iter().any(|t| t == "arxiv:no_tex"));
}

#[test]
fn test_apply_arxiv_tex_fulltext_upgrades_sparse_refs_without_regression() {
    let mut doc = crate::test_utils::mock_document("ax_refs_upgrade", "Neural Tangents");
    doc.references = vec![
        crate::test_utils::mock_reference("llm_ref:1", "Sparse 1"),
        crate::test_utils::mock_reference("llm_ref:2", "Sparse 2"),
    ];

    let more_refs: Vec<ReferenceNode> = (0..5)
        .map(|i| crate::test_utils::mock_reference(&format!("bibitem:{i}"), &format!("Ref {i}")))
        .collect();
    apply_arxiv_tex_fulltext(&mut doc, "\\section{Intro} v1".to_string(), more_refs);
    assert_eq!(doc.references.len(), 5);
    assert_eq!(doc.references[0].id, "bibitem:0");

    let fewer_refs = vec![crate::test_utils::mock_reference(
        "bibitem:only_one",
        "Only One",
    )];
    apply_arxiv_tex_fulltext(&mut doc, "\\section{Intro} v2".to_string(), fewer_refs);
    assert_eq!(
        doc.references.len(),
        5,
        "should not regress larger reference list"
    );
}

#[test]
fn test_references_are_complete_requires_title_and_authors() {
    assert!(!references_are_complete(&[]));

    let mut authorless = crate::test_utils::mock_reference("r1", "A title");
    authorless.authors.clear();
    assert!(!references_are_complete(&[authorless]));

    let mut complete = crate::test_utils::mock_reference("r2", "A title");
    complete
        .authors
        .push(crate::test_utils::mock_author("Jane", "Doe"));
    assert!(references_are_complete(&[complete]));
}

#[test]
fn test_estimate_reference_count_brackets_and_paragraphs() {
    let bracketed = "\
References
[1] A. Author. First paper. 2015.
[2] B. Author. Second paper. 2016.
[3] C. Author. Third paper. 2017.
[4] D. Author. Fourth paper. 2018.
[5] E. Author. Fifth paper. 2019.
";
    assert_eq!(estimate_reference_count(bracketed), 5);

    let aps_body = "Intro paragraph.\n".repeat(40);
    let aps_doc = format!(
        "{aps_body}\nACKNOWLEDGMENTS\nThanks to everyone.\n\n@1# G. L. Lamb, Jr., Elements of Soliton Theory (Wiley, New York, 1980).\n@2# R. Burridge, Wave Motion 2, 305 (1980).\n@3# V. A. Marchenko, Dokl. Akad. Nauk SSSR 104, 695 (1955).\n"
    );
    let aps_snippet = extract_references_snippet_from_text(&aps_doc).expect("APS @1# snippet");
    assert!(aps_snippet.starts_with("@1#"));
    assert!(!aps_snippet.contains("Intro paragraph"));

    let author_year = "\
REFERENCES

Martin Abadi et al. TensorFlow: Large-scale machine learning on heterogeneous systems, 2015.

Francois Chollet et al. Keras. https://keras.io, 2015.

Arthur Jacot et al. Neural tangent kernel: Convergence and generalization in neural networks. In NeurIPS, 2018.

Jaehoon Lee et al. Deep neural networks as gaussian processes. In ICLR, 2018.

Roman Novak et al. Bayesian deep convolutional networks with many channels are gaussian processes. In ICLR, 2019.

Non-citation blurb 1.

Non-citation blurb 2.

Non-citation blurb 3.

Non-citation blurb 4.

Non-citation blurb 5.

Non-citation blurb 6.

Extra trailing line from 2020 that should stop after 6 non-citation paragraphs.
";
    assert_eq!(estimate_reference_count(author_year), 5);
}

#[test]
fn test_extract_references_snippet_multibyte_utf8_at_byte_100() {
    let body_prefix =
        "Introduction body text repeated so references appear after the 25 percent threshold.\n"
            .repeat(6);
    // "\nREFERENCES\n" is 12 bytes, then 86 ASCII bytes -> byte 98..101 is '”' (3 bytes), straddling byte 100
    let refs_header = "\nREFERENCES\n";
    let pad = "a".repeat(86);
    let text = format!(
        "{body_prefix}{refs_header}{pad}” rest of reference entry [1] Smith et al., 2011.\n\nAPPENDIX A\nProof details."
    );
    let ref_start = text.find("\nREFERENCES\n").unwrap();
    assert!(!text[ref_start..].is_char_boundary(100));

    let snippet = extract_references_snippet_from_text(&text)
        .expect("should extract snippet without panicking");
    assert!(snippet.contains("REFERENCES"));
    assert!(snippet.contains("Smith et al., 2011."));
    assert!(!snippet.contains("APPENDIX A"));
}

#[test]
fn test_book_filename_fallback_and_toc_index_snippets() {
    let (t1, a1) = parse_book_filename_fallback(
        "Bridges, Douglas S.; Vîţa, Luminiţa Simona - Techniques of Constructive Analysis - 9780387336466",
    );
    assert_eq!(t1.as_deref(), Some("Techniques of Constructive Analysis"));
    assert_eq!(a1.len(), 2);
    assert_eq!(a1[0].last_name, "Bridges");
    assert_eq!(a1[1].last_name, "Vîţa");

    let (t2, a2) = parse_book_filename_fallback(
        "Keisler, H. Jerome - Foundations of Infinitesimal Calculus - free",
    );
    assert_eq!(t2.as_deref(), Some("Foundations of Infinitesimal Calculus"));
    assert_eq!(a2.len(), 1);
    assert_eq!(a2[0].last_name, "Keisler");

    let (t3, a3) = parse_book_filename_fallback(
        "Bishop, Errett - Foundations of Constructive Analysis - noisbn",
    );
    assert_eq!(t3.as_deref(), Some("Foundations of Constructive Analysis"));
    assert_eq!(a3.len(), 1);
    assert_eq!(a3[0].last_name, "Bishop");

    let (t4, a4) = parse_book_filename_fallback(
        "Gasquet, Claude; Witomski, Patrick - Analyse de Fourier et applications - ",
    );
    assert_eq!(t4.as_deref(), Some("Analyse de Fourier et applications"));
    assert_eq!(a4.len(), 2);

    let (t5, a5) = parse_book_filename_fallback(
        "Sasane, Amol - 9781786343338 - A Friendly Approach to Functional Analysis",
    );
    assert_eq!(
        t5.as_deref(),
        Some("A Friendly Approach to Functional Analysis")
    );
    assert_eq!(a5.len(), 1);
    assert_eq!(a5[0].last_name, "Sasane");

    let (t6, a6) = parse_book_filename_fallback(
        "Petkovšek, Marko; Wilf, Herbert S.; Zeilberger, Doron - A=B - noisbn",
    );
    assert_eq!(t6.as_deref(), Some("A=B"));
    assert_eq!(a6.len(), 3);
    assert_eq!(a6[0].last_name, "Petkovšek");
    assert_eq!(a6[1].last_name, "Wilf");
    assert_eq!(a6[2].last_name, "Zeilberger");

    let toc_text = "Preface\nThanks to everyone.\n\nContents\n\n1. Metric Spaces ........... 1\n2. Normed Spaces ........... 45\n";
    let toc = extract_toc_snippet_from_text(toc_text).expect("toc found");
    assert!(toc.starts_with("Contents"));
    assert!(toc.contains("Metric Spaces"));

    let idx_text = "Appendix B\nProof details.\n\nIndex\n\nabsolute value, 30\ncompactly generated, 104\nnormed space, 48\n";
    let idx = extract_index_snippet_from_text(idx_text).expect("index found");
    assert!(idx.starts_with("Index"));
    assert!(idx.contains("compactly generated"));
}

#[test]
fn test_book_real_sample_extraction_if_present() {
    let Some(home) = std::env::var_os("HOME").map(std::path::PathBuf::from) else {
        return;
    };
    let sample_pdf = home.join(
        "Books/Mathematics/Analysis/Bridges, Douglas S.; Vîţa, Luminiţa Simona - Techniques of Constructive Analysis - 9780387336466.pdf",
    );
    if sample_pdf.exists() {
        let doc = smart_extract_local(&sample_pdf);
        assert_eq!(doc.isbn.as_deref(), Some("9780387336466"));
        assert_eq!(doc.doc_type(), crate::model::DocumentType::Book);
        assert_eq!(doc.title, "Techniques of Constructive Analysis");
        assert!(!doc.authors.is_empty());

        let toc_idx = extract_book_toc_and_index(&sample_pdf).expect("ToC and Index extracted");
        assert!(toc_idx.contains("=== TABLE OF CONTENTS ==="));
        assert!(toc_idx.contains("=== INDEX ==="));
        assert!(toc_idx.len() < 100_000);
    }
}

#[test]
fn test_extract_fulltext_detailed_missing_file() {
    let dir = tempfile::tempdir().expect("create tempdir");
    let missing = dir.path().join("does_not_exist.pdf");
    let res = extract_fulltext_detailed(&missing);
    assert_eq!(res, Err(FulltextExtractionError::FileMissing));
    assert_eq!(res.unwrap_err().to_string(), "file not found on disk");
}

#[test]
fn test_extract_fulltext_detailed_html_disguised_as_pdf() {
    let dir = tempfile::tempdir().expect("create tempdir");
    let html_pdf = dir.path().join("paywall.pdf");
    std::fs::write(
        &html_pdf,
        b"<!DOCTYPE html><html><head><title>Paywall</title></head><body>Access Denied</body></html>",
    )
    .expect("write html file");

    let err = extract_fulltext_detailed(&html_pdf).expect_err("HTML disguised as PDF should fail");
    match &err {
        FulltextExtractionError::InvalidFileHeader { expected, .. } => {
            assert_eq!(*expected, "PDF");
        }
        other => panic!("unexpected error variant: {other:?}"),
    }
    assert!(err.to_string().contains("HTML/XML"));
}

#[test]
fn test_extract_fulltext_detailed_small_invalid_djvu() {
    let dir = tempfile::tempdir().expect("create tempdir");
    let bad_djvu = dir.path().join("broken.djvu");
    std::fs::write(&bad_djvu, b"NOT_A_DJVU_FILE_HEADER_PADDING_OVER_32_BYTES")
        .expect("write bad djvu");

    let err = extract_fulltext_detailed(&bad_djvu).expect_err("invalid djvu header should fail");
    match &err {
        FulltextExtractionError::InvalidFileHeader { expected, detail } => {
            assert_eq!(*expected, "DjVu");
            assert!(detail.contains("AT&TFORM"));
        }
        other => panic!("unexpected error variant: {other:?}"),
    }
}

#[test]
fn test_extract_fulltext_detailed_textless_djvu_returns_no_text_layer() {
    if !djvulibre_tools_available() {
        return;
    }

    let dir = tempfile::tempdir().expect("create tempdir");
    let ppm = dir.path().join("blank_detailed.ppm");
    let djvu = dir.path().join("blank_detailed.djvu");
    write_test_ppm(&ppm);

    assert!(std::process::Command::new("c44")
        .arg(&ppm)
        .arg(&djvu)
        .status()
        .unwrap()
        .success());

    let err = extract_fulltext_detailed(&djvu).expect_err("textless djvu should fail");
    assert_eq!(err, FulltextExtractionError::NoTextLayer { format: "DjVu" });
    assert!(err.to_string().contains("no embedded text layer"));
}

#[test]
fn test_extract_pdftotext_only_tags_corrupted_and_clears_on_recovery() {
    let dir = tempfile::tempdir().expect("create tempdir");
    let pdf_path = dir.path().join("fake_article.pdf");
    std::fs::write(
        &pdf_path,
        b"<!DOCTYPE html><html><title>Paywall</title><body>Login required</body></html>",
    )
    .expect("write html-as-pdf");

    let db = Database::open_in_memory().expect("open in-memory db");
    let engine = MetadataEngine::new(db.clone());

    let mut doc = mock_document("corrupt_test_1", "Paywall Article");
    doc.file_path = pdf_path.clone();
    doc.file_name = "fake_article.pdf".to_string();
    db.upsert_document(&doc).expect("insert doc");

    let err = engine
        .extract_pdftotext_only(&doc)
        .expect_err("should fail on HTML disguised as PDF");
    let msg = err.to_string();
    assert!(msg.contains("invalid PDF header"), "msg was: {msg}");
    assert!(msg.contains("HTML/XML"), "msg was: {msg}");

    let reloaded = db
        .get_document("corrupt_test_1")
        .expect("query doc")
        .expect("doc exists");
    assert!(reloaded.is_tagged_corrupted());
    assert!(!reloaded.has_no_local_text_layer());

    // Verify apply_local_fulltext_outcome_tags transitions:
    // NoTextLayer adds fulltext:no_text_layer and removes file:corrupted;
    // None clears both tags on recovery.
    let mut tagged = reloaded.clone();
    assert!(apply_local_fulltext_outcome_tags(
        &mut tagged,
        Some(&FulltextExtractionError::NoTextLayer { format: "DjVu" }),
    ));
    assert!(!tagged.is_tagged_corrupted());
    assert!(tagged.has_no_local_text_layer());

    assert!(apply_local_fulltext_outcome_tags(&mut tagged, None));
    assert!(!tagged.is_tagged_corrupted());
    assert!(!tagged.has_no_local_text_layer());
}

#[test]
fn test_vision_fallback_page_windows() {
    assert_eq!(
        vision_fallback_page_windows(0),
        Vec::<(usize, usize)>::new()
    );
    assert_eq!(vision_fallback_page_windows(1), vec![(1, 1)]);
    assert_eq!(vision_fallback_page_windows(3), vec![(1, 3)]);
    assert_eq!(vision_fallback_page_windows(5), vec![(3, 5), (1, 2)]);
    assert_eq!(
        vision_fallback_page_windows(10),
        vec![(8, 10), (4, 7), (1, 3)]
    );
    // Trorey (1970): 23 pages, REFERENCES on page 20 before Appendices I-III (pp. 20-23)
    assert_eq!(
        vision_fallback_page_windows(23),
        vec![(21, 23), (17, 20), (13, 16)]
    );
}

#[test]
fn test_apply_openalex_s2_and_grounded_helpers() {
    use crate::llm_extractor::LlmExtractedMetadata;
    use crate::openalex::OpenAlexMetadata;
    use crate::semantic_scholar::SemanticScholarMetadata;
    use crate::test_utils::mock_reference;

    let mut doc = mock_document("doc_oa", "Untitled");
    doc.authors = vec![mock_author("", "Unknown")];
    doc.year = None;
    doc.venue = None;

    apply_openalex_metadata_to_doc(
        &mut doc,
        OpenAlexMetadata {
            title: "Linearized inversion".to_string(),
            authors: vec![mock_author("Patrick", "Lailly")],
            publication_date: Some("1989-11-01".to_string()),
            year: Some(1989),
            venue: Some("Geophysical Journal International".to_string()),
            publisher: Some("Oxford University Press (OUP)".to_string()),
            doi: Some("10.1111/j.1365-246x.1989.tb01700.x".to_string()),
            arxiv_id: None,
            author_keywords: vec!["Inversion".to_string()],
            abstract_text: Some("Abstract from OpenAlex.".to_string()),
            global_citations: Some(33),
            openalex_id: Some("https://openalex.org/W2118597633".to_string()),
            work_type: Some("article".to_string()),
        },
        false,
    );
    assert_eq!(doc.title, "Linearized inversion");
    assert_eq!(doc.authors[0].last_name, "Lailly");
    assert_eq!(doc.year, Some(1989));
    assert_eq!(
        doc.abstract_text.as_deref(),
        Some("Abstract from OpenAlex.")
    );

    let mut r = mock_reference("r_ext", "Existing Title");
    r.abstract_text = None;
    let changed = apply_openalex_metadata_to_ref(
        &mut r,
        &OpenAlexMetadata {
            title: "Other Title".to_string(),
            authors: vec![mock_author("Patrick", "Lailly")],
            publication_date: None,
            year: Some(1989),
            venue: Some("Geophysics".to_string()),
            publisher: None,
            doi: Some("10.1000/ext".to_string()),
            arxiv_id: None,
            author_keywords: vec![],
            abstract_text: Some("External ref abstract.".to_string()),
            global_citations: Some(42),
            openalex_id: None,
            work_type: None,
        },
    );
    assert!(changed);
    assert_eq!(r.title.as_deref(), Some("Existing Title"));
    assert_eq!(r.abstract_text.as_deref(), Some("External ref abstract."));
    assert_eq!(r.global_citations, Some(42));

    let mut doc_s2 = mock_document("doc_s2", "Untitled");
    doc_s2.authors = vec![];
    apply_s2_metadata_to_doc(
        &mut doc_s2,
        SemanticScholarMetadata {
            title: "Attention Is All You Need".to_string(),
            authors: vec![mock_author("Ashish", "Vaswani")],
            publication_date: Some("2017-06-12".to_string()),
            year: Some(2017),
            venue: Some("NeurIPS".to_string()),
            publisher: None,
            doi: None,
            arxiv_id: Some("1706.03762".to_string()),
            abstract_text: Some("Transformers.".to_string()),
            global_citations: Some(100000),
            references: vec![mock_reference("r1", "Sequence to Sequence")],
            paper_id: Some("s2_id".to_string()),
        },
        false,
    );
    assert_eq!(doc_s2.arxiv_id.as_deref(), Some("1706.03762"));
    assert_eq!(doc_s2.references.len(), 1);

    let mut doc_grounded = mock_document("doc_siam", "Untitled");
    doc_grounded.doi = Some("10.1137/1.9781611979312.11".to_string());
    apply_grounded_llm_metadata_to_doc(
        &mut doc_grounded,
        LlmExtractedMetadata {
            title: "The Seismic Inverse Problem as a Sequence of Before Stack Migrations"
                .to_string(),
            authors: vec![mock_author("Patrick", "Lailly")],
            publication_date: Some("1983".to_string()),
            year: Some(1983),
            venue: Some("Conference on Inverse Scattering: Theory and Application".to_string()),
            author_keywords: vec![],
            publisher: Some("Society for Industrial and Applied Mathematics (SIAM)".to_string()),
            doi: Some("10.1137/1.9781611979312.11".to_string()),
            arxiv_id: None,
            abstract_text: None,
            references: vec![],
        },
    );
    assert_eq!(
        doc_grounded.title,
        "The Seismic Inverse Problem as a Sequence of Before Stack Migrations"
    );
    assert_eq!(doc_grounded.year, Some(1983));
}

#[test]
fn test_affil_num_does_not_truncate_math_title() {
    let header = "A unified approach to scattered data\napproximation on S3 and SO(3)\nManuel Gräf*\n\nIn this paper we use the connection...";
    assert_eq!(
        extract_candidate_title_from_text(header).as_deref(),
        Some("A unified approach to scattered data approximation on S3 and SO(3)")
    );
    // Still stops on real affiliation superscripts on author surnames
    let header_affil = "Some Paper Title\nZhou1, Caron1,2, Xie1\nAbstract";
    assert_eq!(
        extract_candidate_title_from_text(header_affil).as_deref(),
        Some("Some Paper Title")
    );
}

#[test]
fn test_clean_title_and_guards_for_bad_imports() {
    assert_eq!(
        clean_title("Entropy expressions and their estimators for multivariate distributions - Information Theory, IEEE Transactions on"),
        "Entropy expressions and their estimators for multivariate distributions"
    );
    assert_eq!(
        clean_title("High performance scalable image compression with EBCOT - Image Processing, IEEE Transactions on"),
        "High performance scalable image compression with EBCOT"
    );
    assert_eq!(
        clean_title("The adjoint method in seismology-"),
        "The adjoint method in seismology"
    );
    assert!(!is_valid_embedded_title(
        "arXiv Query: search query=&id list=math.HO/0409196&start=0&max results=10"
    ));
    assert!(!is_valid_embedded_title(
        "Institute of Mathematical Statistics is collaborating with JSTOR to digitize, preserve, and extend access"
    ));
}

#[test]
fn test_general_journal_masthead_and_copyright_skipping() {
    // Generic journal mastheads across publishers/disciplines
    for header in [
        "ULTRASONIC IMAGING 12, 245-267 (1990)",
        "J. Acoust. Soc. Am. 78(2), 871-876 (1985)",
        "Phys. Rev. E 71, 016706 (2005)",
        "Nature 489, 123–128, 2012",
        "Signal Processing 24 (1991) 1-10",
        "Journal of Sound and Vibration (1998) 215(3), 451–468",
        "Petroleum Science (2020) 17:334–351",
        "J Nondestruct Eval (2010) 29: 222–232",
        "Tectonophysics 532–535 (2012) 1–26",
        "J. Geophys. Eng. 15 (2018) 461–477 (17pp)",
        "Geophysical Prospecting, 2012, 60, 681–695",
        "Geophys. J. Int. (2007) 168, 182–196 doi: 10.1111/j.1365-246X.2006.03146.x",
        "Geophys. J. Int. (2024) 238, 109–131 https://doi.org/10.1093/gji/ggae148",
        "IEEE TRANSACTIONS ON VISUALIZATION AND COMPUTER GRAPHICS, VOL. 25,",
        "Ultrasound in Med. & Biol., Vol. 14, No. 5, pp. 377–385, 1988",
        "IEEE Trans. Med. Imaging, vol. 23, no. 4, pp. 425-433, Apr. 2004",
        "864   The Leading Edge   August 2011",
        "0 1990 0161-7346/90 by Academic Press. Inc.",
        "0161-7346/90 $3.00",
        "0018-9294/81/0200-0100$00.75 © 1981 IEEE",
        "© 1990 Academic Press, Inc.",
        "Copyright 1990 by Academic Press, Inc.",
        "(c) 1998 Springer-Verlag",
    ] {
        assert!(
            is_header_or_skip_line(header),
            "expected header to be skipped: {header}"
        );
    }

    // Real titles must NOT be falsely skipped
    for title in [
        "Parametric Ultrasound Imaging from Backscatter Coefficient Measurements",
        "Multiple attenuation: Recent advances and the road ahead (2011)",
        "Copyright Law in the Digital Age",
        "Handbook of Optics, Vol. 1",
    ] {
        assert!(
            !is_header_or_skip_line(title),
            "expected title NOT to be skipped: {title}"
        );
    }

    // Full regression: scanned Ultrasonic Imaging paper with interleaved OCR'd copyright line
    let insana_text = "\
ULTRASONIC IMAGING 12, 245-267 (1990)

PARAMETRIC ULTRASOUND IMAGING FROM BACKSCATTER

0 1990 0161-7346/90 by Academic Press. Inc.

COEFFICIENT MEASUREMENTS: IMAGE FORMATION AND
INTERPRETATION

Michael F. Insana and Timothy J. Hall

Department of Diagnostic Radiology
University of Kansas Medical Center
";
    assert_eq!(
        extract_candidate_title_from_text(insana_text).as_deref(),
        Some("Parametric ultrasound imaging from backscatter coefficient measurements: Image formation and interpretation")
    );
    let authors = extract_candidate_authors_from_text(insana_text);
    assert_eq!(authors.len(), 2);
    assert_eq!(authors[0].last_name, "Insana");
    assert_eq!(authors[1].last_name, "Hall");
}

#[test]
fn test_extract_authors_seg_inline_affiliation_and_summary_header() {
    let seg_text = "\
An initial study to quantify the resolution difference between an industry leading-edge migration,
RTM, and the first migration method that is equally effective at all frequencies at the target
Qiang Fu, Yanglei Zou, and Arthur B. Weglein, M-OSRP/Physics Dept./University of Houston

SUMMARY

There is an industry-wide interest in acquiring lower-frequency seismic data.
";
    let authors = extract_candidate_authors_from_text(seg_text);
    assert_eq!(authors.len(), 3);
    assert_eq!(authors[0].first_name, "Qiang");
    assert_eq!(authors[0].last_name, "Fu");
    assert_eq!(authors[1].first_name, "Yanglei");
    assert_eq!(authors[1].last_name, "Zou");
    assert_eq!(authors[2].first_name, "Arthur B.");
    assert_eq!(authors[2].last_name, "Weglein");

    // When no author line precedes SUMMARY, SUMMARY itself must never be parsed as an author.
    let no_author_text = "\
A Short Paper Title
Department of Physics, University of Houston

SUMMARY

Body text here.
";
    assert!(extract_candidate_authors_from_text(no_author_text).is_empty());
    assert!(!Author::parse("SUMMARY").is_plausible());
    assert!(!Author::parse("Abstract").is_plausible());
}

#[test]
fn test_references_are_sparse() {
    use crate::test_utils::mock_reference;

    assert!(references_are_sparse(&[]));

    // Bare CrossRef stubs (like older IOP deposits with year/DOI only) are sparse.
    let stubs = vec![
        mock_reference("r0", ""),
        mock_reference("r1", ""),
        mock_reference("r2", ""),
    ];
    assert!(references_are_sparse(&stubs));

    // References with actual titles are rich (not sparse).
    let rich = vec![
        mock_reference(
            "r0",
            "A proposal for common-opening-angle migration/inversion",
        ),
        mock_reference("r1", "Mathematics of Multidimensional Seismic Imaging"),
    ];
    assert!(!references_are_sparse(&rich));
}

#[test]
fn test_pure_rust_pdf_info_and_page_text_fallbacks() {
    use lopdf::{
        content::{Content, Operation},
        dictionary, Document as LopdfDoc, Object, Stream, StringFormat,
    };

    let dir = tempfile::tempdir().expect("create tempdir");
    let pdf_path = dir.path().join("elsevier_style.pdf");

    let mut pdf = LopdfDoc::with_version("1.5");
    let pages_id = pdf.new_object_id();
    let font_id = pdf.add_object(dictionary! {
        "Type" => "Font",
        "Subtype" => "Type1",
        "BaseFont" => "Helvetica",
    });
    let resources_id = pdf.add_object(dictionary! {
        "Font" => dictionary! {
            "F1" => font_id,
        },
    });
    let content = Content {
        operations: vec![
            Operation::new("BT", vec![]),
            Operation::new("Tf", vec!["F1".into(), 12.into()]),
            Operation::new("Td", vec![72.into(), 720.into()]),
            Operation::new(
                "Tj",
                vec![Object::string_literal(
                    "http://dx.doi.org/10.1016/j.ecresq.2014.02.003",
                )],
            ),
            Operation::new("ET", vec![]),
        ],
    };
    let content_id = pdf.add_object(Stream::new(dictionary! {}, content.encode().unwrap()));
    let page_id = pdf.add_object(dictionary! {
        "Type" => "Page",
        "Parent" => pages_id,
        "MediaBox" => vec![0.into(), 0.into(), 612.into(), 792.into()],
        "Resources" => resources_id,
        "Contents" => content_id,
    });
    let pages = dictionary! {
        "Type" => "Pages",
        "Kids" => vec![page_id.into()],
        "Count" => 1,
    };
    pdf.objects.insert(pages_id, Object::Dictionary(pages));
    let catalog_id = pdf.add_object(dictionary! {
        "Type" => "Catalog",
        "Pages" => pages_id,
    });
    let info_id = pdf.add_object(dictionary! {
        "Title" => Object::String(
            b"The cognitive development of young dual language learners: A critical review".to_vec(),
            StringFormat::Literal,
        ),
        "Subject" => Object::String(
            b"Early Childhood Research Quarterly, 29 (2014) 699-714. doi:10.1016/j.ecresq.2014.02.003".to_vec(),
            StringFormat::Literal,
        ),
        "Author" => Object::String(b"Raluca Barac".to_vec(), StringFormat::Literal),
        "Keywords" => Object::String(
            b"Bilingualism, Dual language learner, Review".to_vec(),
            StringFormat::Literal,
        ),
        "CreationDate" => Object::String(b"D:20140919075221-07'00'".to_vec(), StringFormat::Literal),
    });
    pdf.trailer.set("Root", catalog_id);
    pdf.trailer.set("Info", info_id);
    pdf.save(&pdf_path).expect("save synthetic pdf");

    let raw_info = extract_pdf_raw_info_with_lopdf(&pdf_path).expect("lopdf info");
    assert!(raw_info.contains("doi:10.1016/j.ecresq.2014.02.003"));
    assert!(raw_info.contains("Pages: 1"));

    let (title, authors, keywords, year) = parse_pdfinfo_lines(&raw_info);
    assert_eq!(
        title.as_deref(),
        Some("The cognitive development of young dual language learners: A critical review")
    );
    assert_eq!(authors.len(), 1);
    assert_eq!(authors[0].last_name, "Barac");
    assert_eq!(
        keywords,
        vec!["Bilingualism", "Dual language learner", "Review"]
    );
    assert_eq!(year, Some(2014));

    assert_eq!(
        extract_doi_from_context("1-s2.0-S0885200614000088-main.pdf", "", Some(&raw_info)),
        Some("10.1016/j.ecresq.2014.02.003".to_string())
    );

    let oxide_text =
        extract_pages_text_with_pdf_oxide(&pdf_path, 1, 1).expect("pdf_oxide page 1 text");
    assert!(
        oxide_text.contains("10.1016/j.ecresq.2014.02.003"),
        "expected DOI in pdf_oxide text, got: {oxide_text:?}"
    );
    assert_eq!(get_pdf_page_count(&pdf_path), Some(1));
}

#[test]
fn test_lopdf_xmp_doi_fallback() {
    use lopdf::{dictionary, Document as LopdfDoc, Object, Stream};

    let dir = tempfile::tempdir().expect("create tempdir");
    let pdf_path = dir.path().join("xmp_only.pdf");

    let mut pdf = LopdfDoc::with_version("1.5");
    let pages_id = pdf.new_object_id();
    let page_id = pdf.add_object(dictionary! {
        "Type" => "Page",
        "Parent" => pages_id,
        "MediaBox" => vec![0.into(), 0.into(), 612.into(), 792.into()],
    });
    pdf.objects.insert(
        pages_id,
        Object::Dictionary(dictionary! {
            "Type" => "Pages",
            "Kids" => vec![page_id.into()],
            "Count" => 1,
        }),
    );
    let xmp = br#"<?xpacket begin="" id="W5M0MpCehiHzreSzNTczkc9d"?>
<x:xmpmeta xmlns:x="adobe:ns:meta/">
  <rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">
    <rdf:Description xmlns:prism="http://prismstandard.org/namespaces/basic/2.0/" xmlns:dc="http://purl.org/dc/elements/1.1/">
      <dc:title><rdf:Alt><rdf:li xml:lang="x-default">XMP Only Paper</rdf:li></rdf:Alt></dc:title>
      <prism:doi>10.1016/j.ecresq.2014.02.003</prism:doi>
    </rdf:Description>
  </rdf:RDF>
</x:xmpmeta>"#;
    let xmp_id = pdf.add_object(Stream::new(
        dictionary! { "Type" => "Metadata", "Subtype" => "XML" },
        xmp.to_vec(),
    ));
    let catalog_id = pdf.add_object(dictionary! {
        "Type" => "Catalog",
        "Pages" => pages_id,
        "Metadata" => xmp_id,
    });
    pdf.trailer.set("Root", catalog_id);
    pdf.save(&pdf_path).expect("save xmp pdf");

    let (title, _, _, _, raw_info) = extract_pdf_embedded_info(&pdf_path);
    assert_eq!(title.as_deref(), Some("XMP Only Paper"));
    assert_eq!(
        extract_doi_from_context("xmp_only.pdf", "", Some(&raw_info)),
        Some("10.1016/j.ecresq.2014.02.003".to_string())
    );
}
