use super::*;

#[test]
fn test_unescape_html_basic() {
    assert_eq!(
        unescape_html("International Meeting for Applied Geoscience &amp; Energy"),
        "International Meeting for Applied Geoscience & Energy"
    );
    assert_eq!(
        unescape_html("Prestack 1 &amp 2D acoustic"),
        "Prestack 1 & 2D acoustic"
    );
    assert_eq!(unescape_html("Smith &amp;amp; Jones"), "Smith & Jones");
    assert_eq!(unescape_html("A &lt; B &gt; C"), "A < B > C");
    assert_eq!(unescape_html("Rock &#38; Roll"), "Rock & Roll");
    assert_eq!(unescape_html("Caf&#233;"), "Café");
}

#[test]
fn test_clean_author_markers() {
    assert_eq!(clean_author_token("Wang*"), "Wang");
    assert_eq!(clean_author_token("Wang**"), "Wang");
    assert_eq!(clean_author_token("Ping*"), "Ping");
    assert_eq!(clean_author_token("Wang (speaker)"), "Wang");
    assert_eq!(clean_author_token("Wang (*)"), "Wang");
    assert_eq!(clean_author_token("Wang†"), "Wang");

    assert_eq!(
        clean_author_raw_str("Ping Wang*, Suryadeep Ray, Kawin Nimsaila"),
        "Ping Wang, Suryadeep Ray, Kawin Nimsaila"
    );
    assert_eq!(clean_author_raw_str("Ping Wang *"), "Ping Wang");
}

#[test]
fn test_unprintable_and_tofu_detection() {
    assert!(contains_unprintable_or_control("\x01\x02 \x03\x04"));
    assert!(contains_unprintable_or_control("▯▯ ▯ ▯▯▯"));
    assert!(contains_unprintable_or_control("Normal title \u{FFFD}"));
    assert!(!contains_unprintable_or_control(
        "2-D deconvolution imaging condition for shot-profile migration"
    ));
    assert!(!contains_unprintable_or_control(
        "The study of Ultrasonic Pulse-Echo Subwavelength Defect Detection Mechanism"
    ));
}

#[test]
fn test_is_plausible_title() {
    assert!(is_plausible_title(
        "2-D deconvolution imaging condition for shot-profile migration"
    ));
    assert!(is_plausible_title(
        "2D and 3D High Frame Rate Imaging with Limited Diffraction Beams"
    ));
    assert!(!is_plausible_title("\x01\x02 \x03\x04 \x05\x06 \x07\x08"));
    assert!(!is_plausible_title("▯▯ ▯ ▯▯▯ ▯▯ ▯ ▯▯"));
    assert!(!is_plausible_title("..."));
    assert!(!is_plausible_title("ab"));
}

#[test]
fn test_is_plausible_author_name() {
    assert!(is_plausible_author_name("Valenciano"));
    assert!(is_plausible_author_name("Jian-yu Lu"));
    assert!(is_plausible_author_name("Bleistein"));
    assert!(is_plausible_author_name("Norman"));

    // Corrupted font-encoding glyph names from Ghostscript Type 3
    assert!(!is_plausible_author_name("&(')+"));
    assert!(!is_plausible_author_name(":E▯3(F<G2&▯9'!4"));
    assert!(!is_plausible_author_name("'"));
    assert!(!is_plausible_author_name(""));
}

#[test]
fn test_clean_title_html_and_spacing() {
    let raw =
        "<i>P</i> -wave signatures and notation for transversely isotropic media: An overview";
    assert_eq!(
        clean_title_html(raw),
        "<i>P</i>-wave signatures and notation for transversely isotropic media: An overview"
    );

    let curvelets = "piecewise <i>C</i> <sup>2</sup> singularities";
    assert_eq!(
        clean_title_html(curvelets),
        "piecewise <i>C</i><sup>2</sup> singularities"
    );
}

#[test]
fn test_clean_title_html_strips_footnotes() {
    let bayesian = "BAYESIAN ESTIMATION IN SEISMIC INVERSION. PART I: PRINCIPLES<sup>1</sup>";
    assert_eq!(
        clean_title_html(bayesian),
        "BAYESIAN ESTIMATION IN SEISMIC INVERSION. PART I: PRINCIPLES"
    );

    let multivalued = "Estimation of multivalued arrivals in 3D models using wavefront construction-Part I<sup>1</sup>";
    assert_eq!(
        clean_title_html(multivalued),
        "Estimation of multivalued arrivals in 3D models using wavefront construction-Part I"
    );
}

#[test]
fn test_strip_html_tags() {
    let pwave =
        "<i>P</i> -wave signatures and notation for transversely isotropic media: An overview";
    assert_eq!(
        strip_html_tags(pwave),
        "P-wave signatures and notation for transversely isotropic media: An overview"
    );

    let bayesian = "BAYESIAN ESTIMATION IN SEISMIC INVERSION. PART I: PRINCIPLES<sup>1</sup>";
    assert_eq!(
        strip_html_tags(bayesian),
        "BAYESIAN ESTIMATION IN SEISMIC INVERSION. PART I: PRINCIPLES"
    );

    let volume = "Response to: “Comments” [J. Acoust. Soc. Am. <b>103</b>, 2723–2725 (1998)]";
    assert_eq!(
        strip_html_tags(volume),
        "Response to: “Comments” [J. Acoust. Soc. Am. 103, 2723–2725 (1998)]"
    );
}

#[test]
fn test_html_to_bibtex() {
    let pwave =
        "<i>P</i> -wave signatures and notation for transversely isotropic media: An overview";
    assert_eq!(
        html_to_bibtex(pwave),
        r"\textit{P}-wave signatures and notation for transversely isotropic media: An overview"
    );

    let bayesian =
        "BAYESIAN ESTIMATION IN SEISMIC INVERSION. PART I: PRINCIPLES<sup>1</sup> & Methods";
    assert_eq!(
        html_to_bibtex(bayesian),
        r"BAYESIAN ESTIMATION IN SEISMIC INVERSION. PART I: PRINCIPLES \& Methods"
    );

    let curvelets = "piecewise <i>C</i> <sup>2</sup> singularities";
    assert_eq!(
        html_to_bibtex(curvelets),
        r"piecewise \textit{C}\textsuperscript{2} singularities"
    );
}

#[test]
fn test_parse_title_tokens() {
    let pwave = "<i>P</i> -wave signatures";
    let tokens = parse_title_tokens(pwave);
    assert_eq!(
        tokens,
        vec![
            TitleToken::Italic("P".into()),
            TitleToken::Text("-wave signatures".into()),
        ]
    );

    let plain = "Attention Is All You Need";
    let plain_tokens = parse_title_tokens(plain);
    assert_eq!(plain_tokens, vec![TitleToken::Text(plain.into())]);

    let curvelets = "piecewise <i>C</i> <sup>2</sup> singularities";
    let c_tokens = parse_title_tokens(curvelets);
    assert_eq!(
        c_tokens,
        vec![
            TitleToken::Text("piecewise ".into()),
            TitleToken::Italic("C".into()),
            TitleToken::Superscript("2".into()),
            TitleToken::Text(" singularities".into()),
        ]
    );
}

#[test]
fn test_strip_trailing_title_footnote_bare() {
    assert_eq!(
        strip_trailing_title_footnote(
            "A METHOD FOR DETECTION OF DIFFRACTED WAVES ON COMMON-OFFSET SECTIONS*"
        ),
        "A METHOD FOR DETECTION OF DIFFRACTED WAVES ON COMMON-OFFSET SECTIONS"
    );
    assert_eq!(
        strip_trailing_title_footnote("Some paper title *†"),
        "Some paper title"
    );
    assert_eq!(clean_title_html("Some paper title**"), "Some paper title");
    // Mid-title symbol is preserved
    assert_eq!(
        strip_trailing_title_footnote("Properties of C* algebras"),
        "Properties of C* algebras"
    );
}

#[test]
fn test_normalize_all_caps_title() {
    assert_eq!(
        normalize_all_caps_title(
            "A METHOD FOR DETECTION OF DIFFRACTED WAVES ON COMMON-OFFSET SECTIONS"
        ),
        "A method for detection of diffracted waves on common-offset sections"
    );
    assert_eq!(
        normalize_all_caps_title("BAYESIAN ESTIMATION IN SEISMIC INVERSION. PART I: PRINCIPLES"),
        "Bayesian estimation in seismic inversion. Part I: Principles"
    );
    assert_eq!(
        normalize_all_caps_title("ESTIMATION OF MULTIVALUED ARRIVALS IN 3D MODELS"),
        "Estimation of multivalued arrivals in 3D models"
    );
    assert_eq!(
        normalize_all_caps_title("2-D DECONVOLUTION IMAGING CONDITION FOR SHOT-PROFILE MIGRATION"),
        "2-D deconvolution imaging condition for shot-profile migration"
    );
    assert_eq!(
        normalize_all_caps_title("<i>P</i>-WAVE SIGNATURES AND NOTATION"),
        "<i>P</i>-wave signatures and notation"
    );
    // Mixed-case, short, and single-word titles are untouched
    assert_eq!(
        normalize_all_caps_title("DINOv2 Learning Robust Visual Features"),
        "DINOv2 Learning Robust Visual Features"
    );
    assert_eq!(normalize_all_caps_title("FWI 2025"), "FWI 2025");
    assert_eq!(normalize_all_caps_title("SEISMIC"), "SEISMIC");
}

#[test]
fn test_normalize_all_caps_author() {
    assert_eq!(clean_author_token("LANDA"), "Landa");
    assert_eq!(clean_author_token("SHTIVELMAN"), "Shtivelman");
    assert_eq!(clean_author_token("GELCHINSKY"), "Gelchinsky");
    assert_eq!(clean_author_token("E. LANDA"), "E. Landa");
    assert_eq!(clean_author_token("O'BRIEN"), "O'Brien");
    assert_eq!(clean_author_token("JEAN-PIERRE"), "Jean-Pierre");
    // Initials, Roman numerals, and mixed-case names are untouched
    assert_eq!(clean_author_token("E."), "E.");
    assert_eq!(clean_author_token("E. R."), "E. R.");
    assert_eq!(clean_author_token("A.P.E."), "A.P.E.");
    assert_eq!(clean_author_token("Tim J.P.M."), "Tim J.P.M.");
    assert_eq!(clean_author_token("III"), "III");
    assert_eq!(clean_author_token("McDonald"), "McDonald");
    assert_eq!(clean_author_token("da Costa Filho"), "da Costa Filho");
}
