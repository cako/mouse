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

/// Scans document text (e.g. copyright notices or front matter) for recognized publisher authorities.
pub fn detect_publisher_in_text(text: &str) -> Option<String> {
    let lower = text.to_lowercase();
    if lower.contains("sociedade brasileira de geofísica") || lower.contains("sbgf") {
        Some("Sociedade Brasileira de Geofísica (SBGf)".to_string())
    } else if lower.contains("society of exploration geophysicists") || lower.contains("seg ") {
        Some("Society of Exploration Geophysicists (SEG)".to_string())
    } else if lower.contains("acoustical society of america")
        || lower.contains("american institute of physics")
    {
        Some("AIP / Acoustical Society of America".to_string())
    } else if lower.contains("institute of electrical and electronics") || lower.contains("ieee") {
        Some("IEEE".to_string())
    } else if lower.contains("elsevier") {
        Some("Elsevier".to_string())
    } else if lower.contains("springer") {
        Some("Springer Nature".to_string())
    } else if lower.contains("american geophysical union") || lower.contains("agu") {
        Some("American Geophysical Union (AGU)".to_string())
    } else if lower.contains("association for computing machinery") || lower.contains("acm") {
        Some("ACM".to_string())
    } else if lower.contains("wiley") {
        Some("Wiley".to_string())
    } else {
        None
    }
}

/// Heuristically extracts academic venue / conference from header text if present
pub fn detect_venue_in_text(text: &str) -> Option<String> {
    for line in text.lines().take(60) {
        let trimmed = line.trim();
        if trimmed.is_empty() {
            continue;
        }
        let lower = trimmed.to_lowercase();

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
}
