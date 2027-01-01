use super::*;
use crate::test_utils::{mock_author, mock_document, mock_file};
use std::path::Path;

#[test]
fn test_author_parsing_standard() {
    let a1 = Author::parse("Ashish Vaswani");
    assert_eq!(a1.first_name, "Ashish");
    assert_eq!(a1.last_name, "Vaswani");
    assert_eq!(a1.full_name(), "Ashish Vaswani");
    assert_eq!(a1.display_name(), "Vaswani");
    assert_eq!(a1.to_bibtex_author(), "Vaswani, Ashish");

    let a2 = Author::parse("Vaswani, Ashish");
    assert_eq!(a2.first_name, "Ashish");
    assert_eq!(a2.last_name, "Vaswani");
    assert_eq!(a2.full_name(), "Ashish Vaswani");
}

#[test]
fn test_author_parsing_particles_and_suffixes() {
    // Brazilian Portuguese compound surname with particle and suffix
    let a = Author::parse("Carlos da Costa Filho");
    assert_eq!(a.first_name, "Carlos");
    assert_eq!(a.last_name, "da Costa Filho");
    assert_eq!(a.display_name(), "da Costa Filho");

    // Middle initial and surname
    let a2 = Author::parse("Leonardo T. Duarte");
    assert_eq!(a2.first_name, "Leonardo T.");
    assert_eq!(a2.last_name, "Duarte");

    // Generational suffix Jr.
    let a3 = Author::parse("Martin Luther King Jr.");
    assert_eq!(a3.first_name, "Martin Luther");
    assert_eq!(a3.last_name, "King Jr.");
}

#[test]
fn test_author_parsing_edge_cases() {
    let empty = Author::parse("");
    assert_eq!(empty.first_name, "");
    assert_eq!(empty.last_name, "");
    assert_eq!(empty.display_name(), "Unknown");

    let single = Author::parse("Plato");
    assert_eq!(single.first_name, "");
    assert_eq!(single.last_name, "Plato");
    assert_eq!(single.display_name(), "Plato");
}

#[test]
fn test_document_display_authors() {
    let mut doc = mock_document("1", "Title");

    // 0 authors
    doc.authors = vec![];
    assert_eq!(doc.display_authors(), "Unknown Author");

    // 1 author
    doc.authors = vec![mock_author("Ashish", "Vaswani")];
    assert_eq!(doc.display_authors(), "Ashish Vaswani");

    // 1 author with et al. flag
    doc.has_et_al = true;
    assert_eq!(doc.display_authors(), "Vaswani et al.");

    // 2 authors
    doc.has_et_al = false;
    doc.authors = vec![
        mock_author("Ashish", "Vaswani"),
        mock_author("Noam", "Shazeer"),
    ];
    assert_eq!(doc.display_authors(), "Ashish Vaswani & Noam Shazeer");

    // 3+ authors
    doc.authors.push(mock_author("Niki", "Parmar"));
    assert_eq!(doc.display_authors(), "Vaswani et al.");
}

#[test]
fn test_venue_display_formatting() {
    let mut doc = mock_document("1", "Title");
    doc.venue = Some("Advances in Neural Information Processing Systems".to_string());
    doc.venue_short = Some("NeurIPS".to_string());
    assert_eq!(
        doc.venue_display(),
        Some("Advances in Neural Information Processing Systems".to_string())
    );

    // Matching short and full venue returns clean title
    doc.venue = Some("Geophysics".to_string());
    doc.venue_short = Some("Geophysics".to_string());
    assert_eq!(doc.venue_display(), Some("Geophysics".to_string()));

    // Venue with HTML entity &amp; is unescaped without short venue suffix
    doc.venue = Some("International Meeting for Applied Geoscience &amp; Energy".to_string());
    doc.venue_short = Some("IMAGE".to_string());
    assert_eq!(
        doc.venue_display(),
        Some("International Meeting for Applied Geoscience & Energy".to_string())
    );

    // Venue with HTML entity &amp; without short venue
    doc.venue_short = None;
    assert_eq!(
        doc.venue_display(),
        Some("International Meeting for Applied Geoscience & Energy".to_string())
    );

    // Trailing short venue in parentheses is stripped
    doc.venue = Some("Advances in Neural Information Processing Systems (NeurIPS)".to_string());
    doc.venue_short = Some("NeurIPS".to_string());
    assert_eq!(
        doc.venue_display(),
        Some("Advances in Neural Information Processing Systems".to_string())
    );

    // Only short venue present falls back to it
    doc.venue = None;
    doc.venue_short = Some("NeurIPS".to_string());
    assert_eq!(doc.venue_display(), Some("NeurIPS".to_string()));

    // No venue
    doc.venue = None;
    doc.venue_short = None;
    assert_eq!(doc.venue_display(), None);

    // Thesis venues format to "PhD Thesis" and "MSc Thesis"
    let mut thesis_doc = mock_document("t1", "Dissertation Title");
    thesis_doc.venue = Some("Thesis for Doctor of Philosophy".to_string());
    thesis_doc.publisher = Some("Colorado School of Mines".to_string());
    assert_eq!(
        thesis_doc.venue_display(),
        Some("PhD Thesis, Colorado School of Mines".to_string())
    );

    let mut msc_doc = mock_document("t2", "Master Thesis");
    msc_doc.venue = Some("University of Calgary Master's Thesis".to_string());
    assert_eq!(
        msc_doc.venue_display(),
        Some("MSc Thesis, University of Calgary".to_string())
    );

    let mut generic_phd = mock_document("t3", "General PhD");
    generic_phd.venue = Some("Ph.D. Thesis".to_string());
    assert_eq!(generic_phd.venue_display(), Some("PhD Thesis".to_string()));
}

#[test]
fn test_author_speaker_asterisk_and_footnote_cleaning() {
    let a1 = Author::parse("Ping Wang*");
    assert_eq!(a1.first_name, "Ping");
    assert_eq!(a1.last_name, "Wang");
    assert_eq!(a1.full_name(), "Ping Wang");
    assert_eq!(a1.display_name(), "Wang");
    assert_eq!(a1.to_bibtex_author(), "Wang, Ping");

    let a2 = Author::parse("Wang*, Ping");
    assert_eq!(a2.first_name, "Ping");
    assert_eq!(a2.last_name, "Wang");

    let a3 = Author::new("Ping", "Wang*");
    assert_eq!(a3.first_name, "Ping");
    assert_eq!(a3.last_name, "Wang");

    let a4 = Author::new("Ping*", "Wang");
    assert_eq!(a4.first_name, "Ping");
    assert_eq!(a4.last_name, "Wang");

    let a5 = Author::parse("Ping Wang *");
    assert_eq!(a5.first_name, "Ping");
    assert_eq!(a5.last_name, "Wang");

    let a6 = Author::parse("Ping Wang (*)");
    assert_eq!(a6.first_name, "Ping");
    assert_eq!(a6.last_name, "Wang");

    let a7 = Author::parse("Ping Wang (speaker)");
    assert_eq!(a7.first_name, "Ping");
    assert_eq!(a7.last_name, "Wang");

    let a8 = Author::parse("Wang*");
    assert_eq!(a8.first_name, "");
    assert_eq!(a8.last_name, "Wang");
}

#[test]
fn test_metadata_health_inspection() {
    let mut doc = mock_document("doc1", "Test Health");
    doc.doi = Some("10.1234/test".into());
    doc.arxiv_id = Some("2401.00000".into());
    doc.abstract_text = Some("Abstract text here".into());
    doc.processing_status = ProcessingStatus::Enriched;

    let health = doc.metadata_health();
    assert!(health.is_enriched);
    assert!(health.has_doi);
    assert!(health.has_arxiv);
    assert!(health.has_abstract);
    assert_eq!(health.author_count, 1);
    assert_eq!(health.references_count, 0);
}

#[test]
fn test_is_locally_ingested_vs_has_metadata() {
    let mut parsed_needs_attention = mock_document("local_only", "Local Paper");
    parsed_needs_attention.authors = vec![Author::new("", "Unknown")];
    parsed_needs_attention.doi = None;
    parsed_needs_attention.arxiv_id = None;
    parsed_needs_attention.processing_status = ProcessingStatus::Parsed;
    parsed_needs_attention.tags = vec!["extracted:local".into(), "stage1:completed".into()];

    assert!(parsed_needs_attention.needs_attention());
    assert!(!parsed_needs_attention.has_metadata());
    assert!(parsed_needs_attention.is_locally_ingested());

    let mut unprocessed = mock_document("raw_stub", "Stub Paper");
    unprocessed.venue = None;
    unprocessed.venue_short = None;
    unprocessed.processing_status = ProcessingStatus::Unprocessed;
    unprocessed.tags.clear();
    unprocessed.pdftotext_content = None;
    assert!(!unprocessed.is_locally_ingested());
}

#[test]
fn test_document_type_inference() {
    // 1. Thesis
    let mut thesis = mock_document("t1", "Full Waveform Inversion");
    thesis.venue = Some("Ph.D. Thesis, Stanford University".into());
    assert_eq!(thesis.doc_type(), DocumentType::Thesis);

    let mut dissertation = mock_document("t2", "Doctoral Dissertation in Applied Geophysics");
    dissertation.venue = None;
    assert_eq!(dissertation.doc_type(), DocumentType::Thesis);

    let mut tese_portuguese = mock_document(
        "t3",
        "Tomografia Sísmica de Tempos de Percurso com e sem Vínculos",
    );
    tese_portuguese.venue = Some("Tese de Doutorado, Universidade Federal da Bahia".into());
    assert_eq!(tese_portuguese.doc_type(), DocumentType::Thesis);

    let mut dissertacao_portuguese = mock_document("t4", "Modelagem Numérica de Ondas Sísmicas");
    dissertacao_portuguese.venue = Some("Dissertação de Mestrado, UFBA".into());
    assert_eq!(dissertacao_portuguese.doc_type(), DocumentType::Thesis);

    let mut these_french = mock_document("t5", "Imagerie sismique par inversion de forme d'onde");
    these_french.venue = Some("Thèse de doctorat, Université Paris-Saclay".into());
    assert_eq!(these_french.doc_type(), DocumentType::Thesis);

    let mut doktorarbeit_german = mock_document("t6", "Numerische Wellenfeldmodellierung");
    doktorarbeit_german.venue = Some("Doktorarbeit, Georg-August-Universität Göttingen".into());
    assert_eq!(doktorarbeit_german.doc_type(), DocumentType::Thesis);

    let mut tesis_spanish = mock_document("t7", "Inversión sísmica no lineal");
    tesis_spanish.venue = Some("Tesis Doctoral, Universidad Nacional Autónoma de México".into());
    assert_eq!(tesis_spanish.doc_type(), DocumentType::Thesis);

    let mut proefschrift_dutch = mock_document("t8", "Wavefield Decomposition in Seabed Seismic");
    proefschrift_dutch.venue = Some("Proefschrift, Technische Universiteit Delft".into());
    assert_eq!(proefschrift_dutch.doc_type(), DocumentType::Thesis);

    let mut avhandling_nordic = mock_document("t9", "Seismisk interferometri");
    avhandling_nordic.venue = Some("Doktorsavhandling, Uppsala universitet".into());
    assert_eq!(avhandling_nordic.doc_type(), DocumentType::Thesis);

    // 2. Report
    let mut report = mock_document("r1", "CWP Annual Project Review");
    report.venue = Some("Technical Report 102, Colorado School of Mines".into());
    assert_eq!(report.doc_type(), DocumentType::Report);

    let mut white_paper = mock_document("r2", "Next Generation Seismic Imaging: White Paper");
    white_paper.venue = None;
    assert_eq!(white_paper.doc_type(), DocumentType::Report);

    // 3. Presentation
    let mut slides = mock_document("p1", "Keynote Talk: Machine Learning in Geophysics");
    slides.venue = None;
    assert_eq!(slides.doc_type(), DocumentType::Presentation);

    let mut poster = mock_document("p2", "Wavefield Decomposition");
    poster.file_name = "poster_seg2023.pdf".into();
    assert_eq!(poster.doc_type(), DocumentType::Presentation);

    // 4. Book vs Book Chapter
    let mut book = mock_document("b1", "Seismic Interferometry");
    book.publisher = Some("Cambridge University Press".into());
    book.venue = Some("Geophysical Monograph Series".into());
    assert_eq!(book.doc_type(), DocumentType::Book);

    let mut chapter = mock_document("c1", "Interferometric Wavefield Synthesis");
    chapter.publisher = Some("Springer Press".into());
    chapter.venue = Some("Advances in Geophysics, Vol. 4".into());
    chapter.pages = Some("120-155".into());
    assert_eq!(chapter.doc_type(), DocumentType::BookChapter);

    // Journals with "in" / "Advances in" in their venue name must stay JournalArticle
    for (id, venue, doi) in [
        (
            "j1",
            "Bulletin of the Seismological Society of America",
            "10.1785/bssa0800020395",
        ),
        (
            "j2",
            "Communications in Mathematical Sciences",
            "10.4310/cms.2016.v14.n8.a9",
        ),
        (
            "j3",
            "Advances in Applied Mathematics",
            "10.1006/aama.1994.1008",
        ),
        (
            "j4",
            "Computing in Science & Engineering",
            "10.1109/mcse.2006.49",
        ),
    ] {
        let mut j = mock_document(id, "Sample Article");
        j.venue = Some(venue.into());
        j.doi = Some(doi.into());
        assert_eq!(j.doc_type(), DocumentType::JournalArticle, "venue={venue}");
    }

    // 5. Conference Proceedings
    let mut conf = mock_document("cf1", "Deep Residual Learning");
    conf.venue = Some("CVPR Proceedings".into());
    assert_eq!(conf.doc_type(), DocumentType::ConferenceProceedings);

    let mut neurips = mock_document("cf2", "Perception Encoder");
    neurips.venue = Some("Advances in Neural Information Processing Systems".into());
    neurips.publisher =
        Some("Neural Information Processing Systems Foundation, Inc. (NeurIPS)".into());
    assert_eq!(neurips.doc_type(), DocumentType::ConferenceProceedings);

    let mut neurips_short = mock_document("cf3", "Some Paper");
    neurips_short.venue = Some("Advances in Neural Information Processing Systems".into());
    neurips_short.venue_short = Some("NeurIPS".into());
    assert_eq!(
        neurips_short.doc_type(),
        DocumentType::ConferenceProceedings
    );

    // 6. Preprints (arXiv, bioRxiv, EarthArXiv, SSRN, etc.)
    let mut biorxiv_doc = mock_document("pre1", "Genomic Architecture of Adaptation");
    biorxiv_doc.venue = Some("bioRxiv".into());
    biorxiv_doc.arxiv_id = None;
    assert_eq!(biorxiv_doc.doc_type(), DocumentType::Preprint);
    assert_eq!(biorxiv_doc.doc_type().as_str(), "Preprint");

    let mut eartharxiv_doc = mock_document(
        "pre2",
        "Fault Zone Imaging with Distributed Acoustic Sensing",
    );
    eartharxiv_doc.venue = Some("EarthArXiv".into());
    eartharxiv_doc.arxiv_id = None;
    assert_eq!(eartharxiv_doc.doc_type(), DocumentType::Preprint);

    let mut ssrn_doc = mock_document("pre3", "Economic Impacts of Global Trade");
    ssrn_doc.venue = Some("SSRN Electronic Journal (Preprint)".into());
    ssrn_doc.arxiv_id = None;
    assert_eq!(ssrn_doc.doc_type(), DocumentType::Preprint);

    // 7. Explicit override
    let mut overridden = mock_document("ov1", "Some Paper");
    overridden.venue = Some("Ph.D. Thesis".into());
    overridden.document_type = DocumentType::JournalArticle;
    assert_eq!(overridden.doc_type(), DocumentType::JournalArticle);
}

#[test]
fn test_document_type_from_str() {
    assert_eq!(
        DocumentType::from("journal_article"),
        DocumentType::JournalArticle
    );
    assert_eq!(
        DocumentType::from("Conference Proceedings"),
        DocumentType::ConferenceProceedings
    );
    assert_eq!(DocumentType::from("thesis"), DocumentType::Thesis);
    assert_eq!(DocumentType::from("report"), DocumentType::Report);
    assert_eq!(DocumentType::from("slides"), DocumentType::Presentation);
    assert_eq!(
        DocumentType::from("book chapter"),
        DocumentType::BookChapter
    );
    assert_eq!(DocumentType::from("book"), DocumentType::Book);
    assert_eq!(DocumentType::from("preprint"), DocumentType::Preprint);
    assert_eq!(DocumentType::from("unknown_type"), DocumentType::Document);
}

#[test]
fn test_file_role_preprint_and_presentation_accessors() {
    assert_eq!(FileRole::from("Preprint"), FileRole::Preprint);
    assert_eq!(FileRole::from("Presentation"), FileRole::Presentation);
    assert_eq!(FileRole::Preprint.as_str(), "Preprint");
    assert_eq!(FileRole::Presentation.as_str(), "Presentation");

    let mut doc = mock_document("roles", "Multi-File Paper");
    doc.files = vec![
        mock_file("/tmp/main.pdf", FileRole::Canonical, 1000),
        mock_file("/tmp/supp.pdf", FileRole::Supplementary, 500),
        mock_file("/tmp/arxiv.pdf", FileRole::Preprint, 900),
        mock_file("/tmp/slides.pdf", FileRole::Presentation, 800),
    ];

    assert_eq!(doc.supplementary_files().len(), 1);
    assert_eq!(doc.preprint_files().len(), 1);
    assert_eq!(doc.presentation_files().len(), 1);
    assert_eq!(
        doc.preprint_files()[0].path,
        PathBuf::from("/tmp/arxiv.pdf")
    );
    assert_eq!(
        doc.presentation_files()[0].path,
        PathBuf::from("/tmp/slides.pdf")
    );
}

#[test]
fn test_is_better_canonical_prefers_healthy_over_corrupted_mendeley_copy() {
    let dir = tempfile::tempdir().unwrap();
    let broken_path = dir.path().join("Paper.pdf");
    let healthy_path = dir.path().join("Paper (2).pdf");

    // Empty / HTML paywall broken file
    std::fs::write(&broken_path, b"<html>403 Forbidden</html>").unwrap();
    // Valid PDF header >= 32 bytes
    std::fs::write(
        &healthy_path,
        b"%PDF-1.5\n1 0 obj\n<< /Type /Catalog >>\nendobj\n",
    )
    .unwrap();

    let mut broken = mock_document("broken", "Healthy Paper");
    broken.file_path = broken_path;
    broken.file_name = "Paper.pdf".into();
    broken.file_size_bytes = 26;
    broken.processing_status = ProcessingStatus::Enriched;

    let mut healthy = mock_document("healthy", "Healthy Paper");
    healthy.file_path = healthy_path;
    healthy.file_name = "Paper (2).pdf".into();
    healthy.file_size_bytes = 47;
    healthy.processing_status = ProcessingStatus::Parsed;

    assert!(broken.is_corrupted());
    assert!(!healthy.is_corrupted());
    assert!(is_better_canonical(&healthy, &broken));
    assert!(!is_better_canonical(&broken, &healthy));
}

#[test]
fn test_is_same_article_preprint_doi_and_exclusions() {
    // 1. Preprint DOI (bioRxiv) vs Published DOI (Nature) should match
    let mut biorxiv = mock_document("bio1", "Spatial Transcriptomics Atlas");
    biorxiv.doi = Some("10.1101/2021.05.01.442000".into());
    biorxiv.venue = Some("bioRxiv".into());
    biorxiv.year = Some(2021);
    biorxiv.authors = vec![mock_author("Jane", "Doe")];

    let mut nature = mock_document("nat1", "Spatial Transcriptomics Atlas");
    nature.doi = Some("10.1038/s41586-022-00001-1".into());
    nature.venue = Some("Nature".into());
    nature.year = Some(2022);
    nature.authors = vec![mock_author("Jane", "Doe")];

    assert!(biorxiv.is_same_article(&nature));
    assert!(nature.is_same_article(&biorxiv));

    // 2. Published JournalArticle with arxiv_id still infers JournalArticle
    let mut published_with_arxiv = mock_document("pub_ax", "Elastic Marchenko Focusing");
    published_with_arxiv.venue = Some("Geophysics".into());
    published_with_arxiv.doi = Some("10.1190/geo2020-0500.1".into());
    published_with_arxiv.arxiv_id = Some("2001.01234".into());
    assert_eq!(
        published_with_arxiv.doc_type(),
        DocumentType::JournalArticle
    );
    assert!(!published_with_arxiv.is_preprint());

    // 3. Conference vs Full Journal Paper must NOT be merged
    let mut conf = mock_document("conf1", "Least-Squares Reverse Time Migration");
    conf.venue = Some("SEG Technical Program Expanded Abstracts".into());
    conf.year = Some(2016);
    conf.authors = vec![mock_author("Carlos", "da Costa")];

    let mut journal = mock_document("jour1", "Least-Squares Reverse Time Migration");
    journal.venue = Some("Geophysics".into());
    journal.year = Some(2017);
    journal.authors = vec![mock_author("Carlos", "da Costa")];

    assert_eq!(conf.doc_type(), DocumentType::ConferenceProceedings);
    assert_eq!(journal.doc_type(), DocumentType::JournalArticle);
    assert!(!conf.is_same_article(&journal));
    assert!(!journal.is_same_article(&conf));

    // 4. Presentation & Supplementary paths must NOT match main paper
    let mut slides = journal.clone();
    slides.id = "slides1".into();
    slides.file_path = PathBuf::from("/tmp/talk_slides.pdf");
    slides.file_name = "talk_slides.pdf".into();
    slides.document_type = DocumentType::Presentation;
    assert!(!slides.is_same_article(&journal));

    let mut supp = journal.clone();
    supp.id = "supp1".into();
    supp.file_path = PathBuf::from("/tmp/Paper_Supplementary_Material.pdf");
    supp.file_name = "Paper_Supplementary_Material.pdf".into();
    assert!(!supp.is_same_article(&journal));
    assert!(!is_supplementary_path(Path::new(
        "/tmp/Seismic_Inversion.pdf"
    )));
}

#[test]
fn test_book_isbn_inference_bibtex_and_same_article() {
    let mut book1 = mock_document("b1", "Techniques of Constructive Analysis");
    book1.authors = vec![
        mock_author("Douglas S.", "Bridges"),
        mock_author("Luminiţa Simona", "Vîţa"),
    ];
    book1.isbn = Some("9780387336466".into());
    book1.publisher = Some("Springer".into());
    book1.venue = None;
    book1.venue_short = None;

    assert_eq!(book1.doc_type(), DocumentType::Book);
    let bib = book1.to_bibtex();
    assert!(bib.starts_with("@book{"));
    assert!(bib.contains("isbn    = {9780387336466},"));

    let mut book2 = mock_document("b2", "Techniques of Constructive Analysis (2nd copy)");
    book2.isbn = Some("0-387-33646-X".into());
    assert!(book1.is_same_article(&book2));
    assert_eq!(book1.fingerprint(), book2.fingerprint());

    let mut lnm = mock_document(
        "b3",
        "Lecture Notes in Mathematics Editors: J.-M. Morel, Cachan",
    );
    lnm.isbn = Some("9783642040412".into());
    lnm.venue = Some("Technical Report / Lecture Notes".into());
    assert_eq!(lnm.doc_type(), DocumentType::Book);
}

#[test]
fn test_is_same_article_exact_doi() {
    let mut doc1 = mock_document("1", "Title One");
    doc1.doi = Some("https://doi.org/10.1190/1.1444684".into());

    let mut doc2 = mock_document("2", "Different Filename Title");
    doc2.doi = Some("10.1190/1.1444684".into());

    assert!(doc1.is_same_article(&doc2));
    assert!(doc2.is_same_article(&doc1));

    // Different DOIs are not the same
    doc2.doi = Some("10.1190/GEO2011-0148.1".into());
    assert!(!doc1.is_same_article(&doc2));
}

#[test]
fn test_is_same_article_arxiv_versions() {
    let mut doc1 = mock_document("1", "Paperly Download Title");
    doc1.arxiv_id = Some("1805.02632v1".into());

    let mut doc2 = mock_document("2", "Mendeley Stored Paper");
    doc2.arxiv_id = Some("arXiv:1805.02632v2".into());

    assert!(doc1.is_same_article(&doc2));
    assert!(doc2.is_same_article(&doc1));

    // Different arXiv IDs are not the same
    doc2.arxiv_id = Some("1706.03762".into());
    assert!(!doc1.is_same_article(&doc2));
}

#[test]
fn test_is_same_article_mendeley_author_permutations() {
    let mut doc1 = mock_document("1", "Antialiasing methods in Kirchhoff migration");
    doc1.authors = vec![
        mock_author("Ray", "Abma"),
        mock_author("Jacob", "Sun"),
        mock_author("Nikolas", "Bernitsas"),
    ];
    doc1.year = Some(1999);
    doc1.venue = Some("Geophysics".into());

    let mut doc2 = mock_document("2", "Anti‐aliasing in Kirchhoff migration");
    doc2.authors = vec![
        mock_author("Jacob", "Sun"),
        mock_author("Ray", "Abma"),
        mock_author("Nikolas", "Bernitsas"),
    ];
    doc2.year = Some(1999);
    doc2.venue = Some("Geophysics".into());

    assert!(doc1.is_same_article(&doc2));
}

#[test]
fn test_is_same_article_multi_parts_never_merged() {
    let mut part1 = mock_document(
        "p1",
        "Estimation of multiple scattering by iterative inversion, Part I: Theoretical considerations",
    );
    part1.authors = vec![
        mock_author("A. J.", "Berkhout"),
        mock_author("D. J.", "Verschuur"),
    ];
    part1.year = Some(1997);
    part1.venue = Some("Geophysics".into());

    let mut part2 = mock_document(
        "p2",
        "Estimation of multiple scattering by iterative inversion, Part II: Practical aspects and examples",
    );
    part2.authors = vec![
        mock_author("A. J.", "Berkhout"),
        mock_author("D. J.", "Verschuur"),
    ];
    part2.year = Some(1997);
    part2.venue = Some("Geophysics".into());

    assert!(!part1.is_same_article(&part2));
    assert!(!part2.is_same_article(&part1));
}

#[test]
fn test_is_same_article_casing_and_hyphen_differences() {
    let mut doc1 = mock_document(
        "1",
        "FREQUENCY-SELECTIVE DESIGN OF THE KIRCHHOFF MIGRATION OPERATOR",
    );
    doc1.authors = vec![mock_author("Samuel", "Gray")];
    doc1.year = Some(1992);
    doc1.venue = Some("Geophysical Prospecting".into());

    let mut doc2 = mock_document(
        "2",
        "Frequency-selective design of the Kirchhoff migration operator",
    );
    doc2.authors = vec![mock_author("Samuel", "Gray")];
    doc2.year = Some(1992);
    doc2.venue = Some("Geophysical Prospecting".into());

    assert!(doc1.is_same_article(&doc2));
}

#[test]
fn test_is_better_canonical_selection() {
    let mut enriched = mock_document("e1", "Theory of Rays");
    enriched.file_path = PathBuf::from(
        "/home/user/Papers/Chapman et al. - 1999 - On the Theory of Complex Rays.pdf",
    );
    enriched.file_name = "Chapman et al. - 1999 - On the Theory of Complex Rays.pdf".into();
    enriched.processing_status = ProcessingStatus::Enriched;
    enriched.doi = Some("10.1137/S0036144598341258".into());

    let mut raw_hash = mock_document("r1", "On the Theory of Complex Rays");
    raw_hash.file_path = PathBuf::from("/home/user/Papers/.cache/lrLw-3FZldCJjuzsvnxBVUEyGsIQ.pdf");
    raw_hash.file_name = "lrLw-3FZldCJjuzsvnxBVUEyGsIQ.pdf".into();
    raw_hash.processing_status = ProcessingStatus::Parsed;

    assert!(is_better_canonical(&enriched, &raw_hash));
    assert!(!is_better_canonical(&raw_hash, &enriched));
}

#[test]
fn test_thesis_single_author_enforcement() {
    let mut thesis = mock_document(
        "thesis_auth",
        "Tomografia Sísmica de Tempos de Percurso com e sem Vínculos",
    );
    thesis.document_type = DocumentType::Thesis;
    thesis.authors = vec![
        mock_author("Donizeti de Jesus", "Carneiro"),
        mock_author("Philip", "Carrion"), // advisor mistakenly parsed as coauthor
    ];

    // display_authors must only show the single degree candidate
    assert_eq!(thesis.display_authors(), "Donizeti de Jesus Carneiro");

    // to_bibtex must only output the single candidate as author
    let bib = thesis.to_bibtex();
    assert!(bib.contains("author  = {Carneiro, Donizeti de Jesus},"));
    assert!(!bib.contains("Carrion"));
}

#[test]
fn test_multilingual_thesis_bibtex() {
    // German Masterarbeit -> mastersthesis
    let mut de_doc = mock_document("de1", "Inversion elastischer Wellenfelder");
    de_doc.document_type = DocumentType::Thesis;
    de_doc.venue = Some("Masterarbeit, TU Bergakademie Freiberg".into());
    de_doc.authors = vec![mock_author("Hans", "Müller")];
    let de_bib = de_doc.to_bibtex();
    assert!(de_bib.starts_with("@mastersthesis{"));

    // French Thèse de doctorat -> phdthesis
    let mut fr_doc = mock_document("fr1", "Propagations d'ondes");
    fr_doc.document_type = DocumentType::Thesis;
    fr_doc.venue = Some("Thèse de doctorat, École Polytechnique".into());
    fr_doc.authors = vec![mock_author("Pierre", "Dubois")];
    let fr_bib = fr_doc.to_bibtex();
    assert!(fr_bib.starts_with("@phdthesis{"));

    // Dutch Proefschrift -> phdthesis
    let mut nl_doc = mock_document("nl1", "Seismic Interferometry");
    nl_doc.document_type = DocumentType::Thesis;
    nl_doc.venue = Some("Proefschrift, TU Delft".into());
    nl_doc.authors = vec![mock_author("Kees", "van der Werff")];
    let nl_bib = nl_doc.to_bibtex();
    assert!(nl_bib.starts_with("@phdthesis{"));
    assert!(nl_bib.contains("author  = {van der Werff, Kees},"));
}
