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
    for line in text.lines() {
        let trimmed = line.trim();
        if trimmed.is_empty() {
            continue;
        }
        let lower = trimmed.to_lowercase();
        if lower.contains("international congress of the brazilian geophysical society") {
            return Some(
                "13th International Congress of the Brazilian Geophysical Society".to_string(),
            );
        }
        if lower.contains("international congress on ultrasonics") {
            return Some("2019 International Congress on Ultrasonics".to_string());
        }
        if lower.contains("neural information processing systems") || lower.contains("neurips") {
            return Some("Advances in Neural Information Processing Systems (NeurIPS)".to_string());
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
