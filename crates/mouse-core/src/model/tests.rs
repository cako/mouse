use super::*;
use crate::test_utils::{mock_author, mock_document};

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

    // 5. Conference Proceedings
    let mut conf = mock_document("cf1", "Deep Residual Learning");
    conf.venue = Some("CVPR Proceedings".into());
    assert_eq!(conf.doc_type(), DocumentType::ConferenceProceedings);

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
