/// Academic publisher normalization engine
/// Normalizes varied naming variants, abbreviations, and imprint strings into standard publisher names.
pub fn normalize_publisher(raw: &str) -> String {
    let clean = raw.trim();
    if clean.is_empty() {
        return "Unknown".to_string();
    }
    let lower = clean.to_lowercase();

    if lower.contains("ieee") || lower.contains("institute of electrical and electronics") {
        "IEEE".to_string()
    } else if lower.contains("elsevier") {
        "Elsevier".to_string()
    } else if lower.contains("springer")
        || lower.contains("nature publishing")
        || lower.contains("springer nature")
        || lower.contains("springer science")
    {
        "Springer Nature".to_string()
    } else if lower.contains("acoustical society of america")
        || lower.eq("asa")
        || lower.contains("american institute of physics")
        || lower.contains("aip")
    {
        "AIP / Acoustical Society of America".to_string()
    } else if lower.contains("society of exploration geophysicists") || lower.eq("seg") {
        "Society of Exploration Geophysicists (SEG)".to_string()
    } else if lower.contains("sociedade brasileira de geofísica")
        || lower.contains("sbgf")
        || lower.contains("brazilian geophysical society")
    {
        "Sociedade Brasileira de Geofísica (SBGf)".to_string()
    } else if lower.contains("american geophysical union") || lower.eq("agu") {
        "American Geophysical Union (AGU)".to_string()
    } else if lower.contains("association for computing machinery") || lower.eq("acm") {
        "ACM".to_string()
    } else if lower.contains("wiley") || lower.contains("john wiley") {
        "Wiley".to_string()
    } else if lower.contains("arxiv") {
        "arXiv".to_string()
    } else if lower.contains("oxford university press") || lower.eq("oup") {
        "Oxford University Press".to_string()
    } else if lower.contains("cambridge university press") || lower.eq("cup") {
        "Cambridge University Press".to_string()
    } else if lower.contains("plos") || lower.contains("public library of science") {
        "PLOS".to_string()
    } else if lower.contains("cell press") {
        "Cell Press".to_string()
    } else if lower.contains("iop") || lower.contains("institute of physics") {
        "IOP Publishing".to_string()
    } else if lower.contains("aaas") || lower.contains("science") && lower.contains("advancement") {
        "AAAS".to_string()
    } else if lower.contains("pnas") || lower.contains("national academy of sciences") {
        "PNAS".to_string()
    } else {
        clean.to_string()
    }
}

/// Returns `true` if `needle` appears in `haystack` as a standalone word
/// (not preceded or followed by an alphanumeric character).
fn contains_word(haystack: &str, needle: &str) -> bool {
    let mut start = 0;
    while let Some(rel_idx) = haystack[start..].find(needle) {
        let idx = start + rel_idx;
        let end = idx + needle.len();
        let prev_ok = haystack[..idx]
            .chars()
            .next_back()
            .is_none_or(|c| !c.is_alphanumeric());
        let next_ok = haystack[end..]
            .chars()
            .next()
            .is_none_or(|c| !c.is_alphanumeric());
        if prev_ok && next_ok {
            return true;
        }
        let step = haystack[idx..].chars().next().map_or(1, char::len_utf8);
        start = idx + step;
    }
    false
}

/// Scans document text (e.g. copyright notices or front matter) for recognized publisher authorities.
pub fn detect_publisher_in_text(text: &str) -> Option<String> {
    let lower = text.to_lowercase();
    if lower.contains("sociedade brasileira de geofísica") || contains_word(&lower, "sbgf") {
        Some("Sociedade Brasileira de Geofísica (SBGf)".to_string())
    } else if lower.contains("society of exploration geophysicists") || contains_word(text, "SEG") {
        Some("Society of Exploration Geophysicists (SEG)".to_string())
    } else if lower.contains("acoustical society of america")
        || lower.contains("american institute of physics")
    {
        Some("AIP / Acoustical Society of America".to_string())
    } else if lower.contains("institute of electrical and electronics")
        || contains_word(&lower, "ieee")
    {
        Some("IEEE".to_string())
    } else if lower.contains("elsevier") {
        Some("Elsevier".to_string())
    } else if lower.contains("springer") {
        Some("Springer Nature".to_string())
    } else if lower.contains("american geophysical union") || contains_word(text, "AGU") {
        Some("American Geophysical Union (AGU)".to_string())
    } else if lower.contains("association for computing machinery") || contains_word(text, "ACM") {
        Some("ACM".to_string())
    } else if lower.contains("wiley") {
        Some("Wiley".to_string())
    } else {
        None
    }
}

/// Structured metadata extracted from a known academic consortium / technical report header.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ConsortiumReportInfo {
    pub venue: String,
    pub venue_short: Option<String>,
    pub publisher: String,
    pub year: Option<i32>,
}

fn extract_year_from_line(line: &str) -> Option<i32> {
    for tok in line.split(|c: char| !c.is_ascii_digit()) {
        if tok.len() == 4 {
            if let Ok(y) = tok.parse::<i32>() {
                if (1950..=2035).contains(&y) {
                    return Some(y);
                }
            }
        }
    }
    None
}

/// Detects known geophysical/scientific consortium annual reports from header or body text.
///
/// To avoid false positives when a journal or conference paper merely cites a report in its
/// References section, this checks only the front matter (first 150 lines) or repeated running
/// headers (≥2 occurrences outside a standalone "References" section).
pub fn detect_consortium_report(text: &str) -> Option<ConsortiumReportInfo> {
    struct Spec {
        needle: &'static str,
        venue: &'static str,
        venue_short: Option<&'static str>,
        publisher: &'static str,
    }

    const SPECS: &[Spec] = &[
        Spec {
            needle: "annual wit report",
            venue: "Annual WIT Report",
            venue_short: Some("WIT Report"),
            publisher: "Wave Inversion Technology (WIT) Consortium",
        },
        Spec {
            needle: "crewes research report",
            venue: "CREWES Research Report",
            venue_short: Some("CREWES"),
            publisher: "Consortium for Research in Elastic Wave Exploration Seismology (CREWES)",
        },
        Spec {
            needle: "sep report",
            venue: "SEP Report",
            venue_short: Some("SEP"),
            publisher: "Stanford Exploration Project",
        },
        Spec {
            needle: "the rice inversion project",
            venue: "The Rice Inversion Project, Rice University",
            venue_short: Some("TRIP"),
            publisher: "The Rice Inversion Project, Rice University",
        },
        Spec {
            needle: "trip annual report",
            venue: "The Rice Inversion Project, Rice University",
            venue_short: Some("TRIP"),
            publisher: "The Rice Inversion Project, Rice University",
        },
        Spec {
            needle: "center for wave phenomena",
            venue: "Center for Wave Phenomena, Colorado School of Mines",
            venue_short: Some("CWP"),
            publisher: "Center for Wave Phenomena, Colorado School of Mines",
        },
    ];

    let mut counts = [0usize; SPECS.len()];
    let mut years: [Option<i32>; SPECS.len()] = [None; SPECS.len()];
    let mut in_refs = false;

    for (idx, line) in text.lines().enumerate() {
        let trimmed = line.trim();
        if trimmed.is_empty() {
            continue;
        }
        let lower = trimmed.to_lowercase();
        if idx > 150 && (lower == "references" || lower == "bibliography" || lower == "works cited")
        {
            in_refs = true;
            continue;
        }
        if in_refs {
            continue;
        }

        for (si, spec) in SPECS.iter().enumerate() {
            if lower.contains(spec.needle) {
                counts[si] += 1;
                if years[si].is_none() {
                    years[si] = extract_year_from_line(trimmed);
                }
                // Running headers in pages 1-2 (first 150 lines) are strong enough immediately.
                if idx < 150 {
                    return Some(ConsortiumReportInfo {
                        venue: spec.venue.to_string(),
                        venue_short: spec.venue_short.map(str::to_string),
                        publisher: spec.publisher.to_string(),
                        year: years[si],
                    });
                }
            }
        }
    }

    for (si, spec) in SPECS.iter().enumerate() {
        if counts[si] >= 2 {
            return Some(ConsortiumReportInfo {
                venue: spec.venue.to_string(),
                venue_short: spec.venue_short.map(str::to_string),
                publisher: spec.publisher.to_string(),
                year: years[si],
            });
        }
    }

    None
}

/// Heuristically extracts academic venue / conference from header text if present
pub fn detect_venue_in_text(text: &str) -> Option<String> {
    for line in text.lines().take(60) {
        let trimmed = line.trim();
        if trimmed.is_empty() {
            continue;
        }
        let lower = trimmed.to_lowercase();

        // Annual WIT Report
        if lower.contains("annual wit report") {
            return Some("Annual WIT Report".to_string());
        }

        // The Rice Inversion Project (TRIP) / Rice University
        if lower.contains("the rice inversion project")
            || lower.contains("rice inversion project")
            || lower.contains("trip annual report")
        {
            return Some("The Rice Inversion Project, Rice University".to_string());
        }

        // Center for Wave Phenomena (CWP)
        if lower.contains("center for wave phenomena") || lower.contains("cwp-") {
            return Some("Center for Wave Phenomena, Colorado School of Mines".to_string());
        }

        // Skip affiliation lines to prevent false matches (e.g. "Department of Geophysics")
        if lower.contains("department of")
            || lower.contains("dept.")
            || lower.contains("university")
            || lower.contains("institute")
            || lower.contains("faculty of")
        {
            continue;
        }

        // SEG Geophysics
        if lower.starts_with("geophysics,")
            || lower.starts_with("geophysics vol")
            || lower.contains("geophysics, vol")
            || lower.starts_with("geophysics p.")
            || lower == "geophysics"
        {
            return Some("Geophysics".to_string());
        }

        // SEG Expanded Abstracts & Annual Meetings
        if lower.contains("seg technical program")
            || lower.contains("expanded abstracts")
                && (lower.contains("seg") || lower.contains("society of exploration"))
            || lower.contains("international exposition and annual meeting")
            || lower.contains("annual meeting, seg")
            || lower.contains("seg international exposition")
        {
            return Some("SEG Technical Program Expanded Abstracts".to_string());
        }

        // IMAGE (SEG / AAPG)
        if lower.contains("international meeting for applied geoscience & energy")
            || lower.contains("international meeting for applied geoscience and energy")
            || lower.starts_with("image '2")
            || lower.starts_with("image 20")
        {
            return Some("International Meeting for Applied Geoscience & Energy".to_string());
        }

        // The Leading Edge
        if lower.starts_with("the leading edge") || lower.contains("the leading edge,") {
            return Some("The Leading Edge".to_string());
        }

        // Geophysical Prospecting
        if lower.contains("geophysical prospecting") {
            return Some("Geophysical Prospecting".to_string());
        }

        // Geophysical Journal International
        if lower.contains("geophysical journal international") || lower.contains("geophys. j. int.")
        {
            return Some("Geophysical Journal International".to_string());
        }

        // EAGE Conference & Exhibition
        if lower.contains("eage conference")
            || lower.contains("eage annual conference")
            || lower.contains("european association of geoscientists & engineers")
            || lower.contains("eage extended abstracts")
        {
            return Some("EAGE Conference and Exhibition".to_string());
        }

        // First Break
        if lower.starts_with("first break,") || lower.starts_with("first break vol") {
            return Some("First Break".to_string());
        }

        // SBGf
        if lower.contains("international congress of the brazilian geophysical society")
            || lower.contains("congresso internacional da sociedade brasileira de geofísica")
        {
            return Some("International Congress of the Brazilian Geophysical Society".to_string());
        }

        // ICU
        if lower.contains("international congress on ultrasonics") {
            return Some("International Congress on Ultrasonics".to_string());
        }

        // NeurIPS / NIPS
        if lower.contains("neural information processing systems") || lower.contains("neurips") {
            return Some("Advances in Neural Information Processing Systems (NeurIPS)".to_string());
        }

        // IEEE Transactions
        if lower.contains("ieee transactions on ultrasonics")
            || lower.contains("ieee trans. ultrason")
        {
            return Some(
                "IEEE Transactions on Ultrasonics, Ferroelectrics, and Frequency Control"
                    .to_string(),
            );
        }
        if lower.contains("ieee transactions on signal processing")
            || lower.contains("ieee trans. signal process")
        {
            return Some("IEEE Transactions on Signal Processing".to_string());
        }
        if lower.contains("ieee transactions on image processing")
            || lower.contains("ieee trans. image process")
        {
            return Some("IEEE Transactions on Image Processing".to_string());
        }

        // JASA
        if lower.contains("journal of the acoustical society of america")
            || lower.contains("j. acoust. soc. am.")
        {
            return Some("The Journal of the Acoustical Society of America".to_string());
        }

        // Physical Review
        if lower.contains("physical review letters") || lower.contains("phys. rev. lett.") {
            return Some("Physical Review Letters".to_string());
        }

        // Journal of Applied Geophysics
        if lower.contains("journal of applied geophysics") || lower.contains("j. appl. geophys.") {
            return Some("Journal of Applied Geophysics".to_string());
        }

        // SIAM
        if lower.contains("siam journal on imaging sciences")
            || lower.contains("siam j. imaging sci.")
        {
            return Some("SIAM Journal on Imaging Sciences".to_string());
        }
        if lower.contains("siam journal on applied mathematics")
            || lower.contains("siam j. appl. math.")
        {
            return Some("SIAM Journal on Applied Mathematics".to_string());
        }

        // Inverse Problems
        if lower.starts_with("inverse problems,")
            || lower.starts_with("inverse problems vol")
            || lower == "inverse problems"
        {
            return Some("Inverse Problems".to_string());
        }

        // TechRxiv
        if lower.contains("techrxiv") {
            return Some("TechRxiv".to_string());
        }
    }
    None
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_publisher_normalization() {
        assert_eq!(
            normalize_publisher("ASA"),
            "AIP / Acoustical Society of America"
        );
        assert_eq!(
            normalize_publisher("Acoustical Society of America"),
            "AIP / Acoustical Society of America"
        );
        assert_eq!(normalize_publisher("Elsevier BV"), "Elsevier");
        assert_eq!(
            normalize_publisher("Springer Science and Business Media LLC"),
            "Springer Nature"
        );
        assert_eq!(
            normalize_publisher("Society of Exploration Geophysicists"),
            "Society of Exploration Geophysicists (SEG)"
        );
        assert_eq!(
            normalize_publisher("Sociedade Brasileira de Geofísica"),
            "Sociedade Brasileira de Geofísica (SBGf)"
        );
        assert_eq!(normalize_publisher("arXiv"), "arXiv");
    }

    #[test]
    fn test_detect_publisher_word_boundaries() {
        // Substrings containing "agu", "seg", "acm" must NOT false-match.
        assert_eq!(
            detect_publisher_in_text("The Prague Bulletin of Mathematical Linguistics"),
            None
        );
        assert_eq!(
            detect_publisher_in_text("Montague grammar and compositional semantics"),
            None
        );
        assert_eq!(detect_publisher_in_text("Meeting held in The Hague."), None);
        assert_eq!(detect_publisher_in_text("A vague image of bulk"), None);
        assert_eq!(detect_publisher_in_text("plagued with scattered"), None);
        assert_eq!(detect_publisher_in_text("Pablo Laguna (Penn State)"), None);
        assert_eq!(
            detect_publisher_in_text("Chia Laguna Resort, Sardinia, Italy"),
            None
        );
        assert_eq!(
            detect_publisher_in_text("lowercase agu should not match"),
            None
        );
        assert_eq!(detect_publisher_in_text("a segment of the waveform"), None);
        assert_eq!(detect_publisher_in_text("the dracma coin"), None);

        // Actual publisher names and standalone uppercase acronyms must still match.
        assert_eq!(
            detect_publisher_in_text("Eos Trans. AGU"),
            Some("American Geophysical Union (AGU)".to_string())
        );
        assert_eq!(
            detect_publisher_in_text("Published by the American Geophysical Union"),
            Some("American Geophysical Union (AGU)".to_string())
        );
        assert_eq!(
            detect_publisher_in_text("© AGU, 2020"),
            Some("American Geophysical Union (AGU)".to_string())
        );
        assert_eq!(
            detect_publisher_in_text("SEG Technical Program Expanded Abstracts"),
            Some("Society of Exploration Geophysicists (SEG)".to_string())
        );
        assert_eq!(
            detect_publisher_in_text("ACM Computing Surveys"),
            Some("ACM".to_string())
        );
        assert_eq!(
            detect_publisher_in_text("IEEE Transactions on Signal Processing"),
            Some("IEEE".to_string())
        );
        assert_eq!(
            detect_publisher_in_text("17th International Congress of the SBGf"),
            Some("Sociedade Brasileira de Geofísica (SBGf)".to_string())
        );
    }

    #[test]
    fn test_detect_consortium_report_wit_and_references_guard() {
        let wit_header =
            "247\nSCATTERING-BASED DECOMPOSITION\n\n248 Annual WIT report 2011\nBody text";
        let info = detect_consortium_report(wit_header).expect("should detect WIT 2011 report");
        assert_eq!(info.venue, "Annual WIT Report");
        assert_eq!(info.venue_short.as_deref(), Some("WIT Report"));
        assert_eq!(info.publisher, "Wave Inversion Technology (WIT) Consortium");
        assert_eq!(info.year, Some(2011));
        assert_eq!(
            detect_venue_in_text(wit_header),
            Some("Annual WIT Report".to_string())
        );

        let wit_2010 = "42\nDIFFRACTION IMAGING\n\nAnnual WIT report 2010 43\nBody text";
        let info_2010 = detect_consortium_report(wit_2010).expect("should detect WIT 2010 report");
        assert_eq!(info_2010.year, Some(2010));

        // A journal paper citing a WIT report once in References must NOT be flagged.
        let mut citing_paper = String::new();
        for i in 0..200 {
            citing_paper.push_str(&format!("Paragraph line {i}\n"));
        }
        citing_paper.push_str("REFERENCES\n");
        citing_paper.push_str("Macedo et al., 2011, Annual WIT report 2011, 247-260.\n");
        assert_eq!(detect_consortium_report(&citing_paper), None);
    }
}
