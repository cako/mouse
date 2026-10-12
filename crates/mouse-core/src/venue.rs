use serde::{Deserialize, Serialize};

/// Normalized academic venue containing canonical full (long) title,
/// optional standard abbreviation (short) title, and publisher.
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq, Default)]
pub struct NormalizedVenue {
    pub name: String,
    pub short_name: Option<String>,
    pub publisher: Option<String>,
}

impl NormalizedVenue {
    pub fn new(name: impl Into<String>, short_name: Option<String>, publisher: Option<String>) -> Self {
        Self {
            name: name.into(),
            short_name,
            publisher,
        }
    }

    /// Single-string display format: "Long Name (Short)" or just "Long Name"
    pub fn display(&self) -> String {
        if let Some(short) = &self.short_name {
            if !short.is_empty() && short != &self.name {
                return format!("{} ({})", self.name, short);
            }
        }
        self.name.clone()
    }
}

struct VenueEntry {
    name: &'static str,
    short_name: &'static str,
    publisher: &'static str,
    aliases: &'static [&'static str],
}

static VENUE_REGISTRY: &[VenueEntry] = &[
    // Acoustics & Ultrasound
    VenueEntry {
        name: "The Journal of the Acoustical Society of America",
        short_name: "J. Acoust. Soc. Am.",
        publisher: "AIP / Acoustical Society of America",
        aliases: &[
            "jasa",
            "j. acoust. soc. am.",
            "the journal of the acoustical society of america",
            "journal of the acoustical society of america",
            "acoustical society of america journal",
        ],
    },
    VenueEntry {
        name: "Proceedings of Meetings on Acoustics",
        short_name: "Proc. Mtgs. Acoust.",
        publisher: "AIP / Acoustical Society of America",
        aliases: &[
            "poma",
            "proc. mtgs. acoust.",
            "proceedings of meetings on acoustics",
            "proc. mtgs. acoust. (poma)",
        ],
    },
    VenueEntry {
        name: "IEEE Transactions on Ultrasonics, Ferroelectrics, and Frequency Control",
        short_name: "IEEE Trans. Ultrason. Ferroelectr. Freq. Control",
        publisher: "IEEE",
        aliases: &[
            "tuffc",
            "ieee trans. ultrason. ferroelectr. freq. control",
            "ieee transactions on ultrasonics",
        ],
    },
    VenueEntry {
        name: "Ultrasonics",
        short_name: "Ultrasonics",
        publisher: "Elsevier",
        aliases: &["ultrasonics"],
    },
    // Geophysics & Earth Sciences
    VenueEntry {
        name: "Geophysics",
        short_name: "Geophysics",
        publisher: "Society of Exploration Geophysicists (SEG)",
        aliases: &["geophysics", "geophysics journal", "seg geophysics"],
    },
    VenueEntry {
        name: "The Leading Edge",
        short_name: "Lead. Edge",
        publisher: "Society of Exploration Geophysicists (SEG)",
        aliases: &["the leading edge", "leading edge", "lead. edge", "seg the leading edge"],
    },
    VenueEntry {
        name: "SEG Technical Program Expanded Abstracts",
        short_name: "SEG Expanded Abstracts",
        publisher: "Society of Exploration Geophysicists (SEG)",
        aliases: &[
            "seg technical program expanded abstracts",
            "seg expanded abstracts",
            "society of exploration geophysicists annual meeting",
            "seg annual meeting",
        ],
    },
    VenueEntry {
        name: "Geophysical Prospecting",
        short_name: "Geophys. Prospect.",
        publisher: "Wiley",
        aliases: &["geophysical prospecting", "geophys. prospect."],
    },
    VenueEntry {
        name: "Geophysical Journal International",
        short_name: "Geophys. J. Int.",
        publisher: "Oxford University Press",
        aliases: &["geophysical journal international", "geophys. j. int.", "gji"],
    },
    VenueEntry {
        name: "Journal of Geophysical Research: Solid Earth",
        short_name: "J. Geophys. Res. Solid Earth",
        publisher: "American Geophysical Union (AGU)",
        aliases: &[
            "journal of geophysical research",
            "jgr",
            "j. geophys. res.",
            "jgr solid earth",
            "journal of geophysical research: solid earth",
        ],
    },
    VenueEntry {
        name: "International Congress of the Brazilian Geophysical Society",
        short_name: "Proc. SBGf",
        publisher: "Sociedade Brasileira de Geofísica (SBGf)",
        aliases: &[
            "international congress of the brazilian geophysical society",
            "sbgf",
            "congresso internacional da sociedade brasileira de geofísica",
            "brazilian geophysical society",
        ],
    },
    VenueEntry {
        name: "Earth and Planetary Science Letters",
        short_name: "Earth Planet. Sci. Lett.",
        publisher: "Elsevier",
        aliases: &["earth and planetary science letters", "epsl"],
    },
    // Computer Science, AI, Signal Processing
    VenueEntry {
        name: "Advances in Neural Information Processing Systems",
        short_name: "NeurIPS",
        publisher: "Neural Information Processing Systems",
        aliases: &[
            "neurips",
            "nips",
            "neural information processing systems",
            "advances in neural information processing systems",
        ],
    },
    VenueEntry {
        name: "International Conference on Machine Learning",
        short_name: "ICML",
        publisher: "PMLR",
        aliases: &[
            "icml",
            "international conference on machine learning",
        ],
    },
    VenueEntry {
        name: "International Conference on Learning Representations",
        short_name: "ICLR",
        publisher: "ICLR",
        aliases: &[
            "iclr",
            "international conference on learning representations",
        ],
    },
    VenueEntry {
        name: "IEEE/CVF Conference on Computer Vision and Pattern Recognition",
        short_name: "CVPR",
        publisher: "IEEE",
        aliases: &[
            "cvpr",
            "conference on computer vision and pattern recognition",
            "ieee/cvf conference on computer vision and pattern recognition",
        ],
    },
    VenueEntry {
        name: "IEEE Transactions on Pattern Analysis and Machine Intelligence",
        short_name: "IEEE Trans. Pattern Anal. Mach. Intell.",
        publisher: "IEEE",
        aliases: &[
            "tpami",
            "pami",
            "ieee trans. pattern anal. mach. intell.",
            "ieee transactions on pattern analysis and machine intelligence",
        ],
    },
    VenueEntry {
        name: "IEEE Transactions on Signal Processing",
        short_name: "IEEE Trans. Signal Process.",
        publisher: "IEEE",
        aliases: &[
            "ieee transactions on signal processing",
            "ieee trans. signal process.",
        ],
    },
    VenueEntry {
        name: "IEEE Transactions on Image Processing",
        short_name: "IEEE Trans. Image Process.",
        publisher: "IEEE",
        aliases: &[
            "ieee transactions on image processing",
            "ieee trans. image process.",
        ],
    },
    VenueEntry {
        name: "arXiv",
        short_name: "arXiv",
        publisher: "arXiv",
        aliases: &["arxiv", "arxiv.org", "arxiv preprint"],
    },
    // General Science & Physics
    VenueEntry {
        name: "Physical Review Letters",
        short_name: "Phys. Rev. Lett.",
        publisher: "American Physical Society (APS)",
        aliases: &["physical review letters", "phys. rev. lett.", "prl"],
    },
    VenueEntry {
        name: "Physical Review B",
        short_name: "Phys. Rev. B",
        publisher: "American Physical Society (APS)",
        aliases: &["physical review b", "phys. rev. b", "prb"],
    },
    VenueEntry {
        name: "Physical Review E",
        short_name: "Phys. Rev. E",
        publisher: "American Physical Society (APS)",
        aliases: &["physical review e", "phys. rev. e", "pre"],
    },
    VenueEntry {
        name: "Nature",
        short_name: "Nature",
        publisher: "Springer Nature",
        aliases: &["nature"],
    },
    VenueEntry {
        name: "Science",
        short_name: "Science",
        publisher: "AAAS",
        aliases: &["science"],
    },
    VenueEntry {
        name: "Proceedings of the National Academy of Sciences",
        short_name: "PNAS",
        publisher: "PNAS",
        aliases: &["pnas", "proceedings of the national academy of sciences"],
    },
];

/// Normalizes a venue string into a long title, an optional short title, and an optional publisher.
/// If a venue cannot be resolved to a short and long pair, returns the trimmed raw string as the single title.
pub fn normalize_venue(raw: &str) -> NormalizedVenue {
    let trimmed = raw.trim();
    if trimmed.is_empty() {
        return NormalizedVenue::default();
    }

    let lower = trimmed.to_lowercase();
    let lower_clean = lower
        .replace(['.', ',', ';', ':', '-', '(', ')', '[', ']', '"'], " ")
        .split_whitespace()
        .collect::<Vec<_>>()
        .join(" ");

    // 1. Direct registry lookup via canonical names or aliases
    for entry in VENUE_REGISTRY {
        if entry.aliases.iter().any(|&alias| {
            lower == alias || lower_clean == alias || lower.contains(alias)
        }) {
            return NormalizedVenue {
                name: entry.name.to_string(),
                short_name: Some(entry.short_name.to_string()),
                publisher: Some(entry.publisher.to_string()),
            };
        }
    }

    // 2. Parenthesis heuristic: e.g. "Advances in Neural Information Processing Systems (NeurIPS)"
    if let (Some(open), Some(close)) = (trimmed.find('('), trimmed.rfind(')')) {
        if close > open + 1 {
            let outside = trimmed[..open].trim().trim_end_matches(['-', ':', ',']).trim();
            let inside = trimmed[open + 1..close].trim();
            if !outside.is_empty() && !inside.is_empty() && inside.len() <= 25 {
                let detected_pub = crate::publisher::detect_publisher_in_text(trimmed);
                return NormalizedVenue {
                    name: outside.to_string(),
                    short_name: Some(inside.to_string()),
                    publisher: detected_pub,
                };
            }
        }
    }

    // 3. Fallback: single string without paired short title
    let detected_pub = crate::publisher::detect_publisher_in_text(trimmed);
    NormalizedVenue {
        name: trimmed.to_string(),
        short_name: None,
        publisher: detected_pub,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_normalize_known_venues() {
        let v1 = normalize_venue("J. Acoust. Soc. Am.");
        assert_eq!(v1.name, "The Journal of the Acoustical Society of America");
        assert_eq!(v1.short_name.as_deref(), Some("J. Acoust. Soc. Am."));
        assert_eq!(v1.publisher.as_deref(), Some("AIP / Acoustical Society of America"));

        let v2 = normalize_venue("Proc. Mtgs. Acoust. 38, 055012");
        assert_eq!(v2.name, "Proceedings of Meetings on Acoustics");
        assert_eq!(v2.short_name.as_deref(), Some("Proc. Mtgs. Acoust."));

        let v3 = normalize_venue("NeurIPS 2017");
        assert_eq!(v3.name, "Advances in Neural Information Processing Systems");
        assert_eq!(v3.short_name.as_deref(), Some("NeurIPS"));

        let v4 = normalize_venue("13th International Congress of the Brazilian Geophysical Society");
        assert_eq!(v4.name, "International Congress of the Brazilian Geophysical Society");
        assert_eq!(v4.short_name.as_deref(), Some("Proc. SBGf"));
        assert_eq!(v4.publisher.as_deref(), Some("Sociedade Brasileira de Geofísica (SBGf)"));

        let v5 = normalize_venue("Geophysics");
        assert_eq!(v5.name, "Geophysics");
        assert_eq!(v5.short_name.as_deref(), Some("Geophysics"));
        assert_eq!(v5.publisher.as_deref(), Some("Society of Exploration Geophysicists (SEG)"));
    }

    #[test]
    fn test_parenthesis_extraction() {
        let v = normalize_venue("International Symposium on Musical Acoustics (ISMA)");
        assert_eq!(v.name, "International Symposium on Musical Acoustics");
        assert_eq!(v.short_name.as_deref(), Some("ISMA"));
    }

    #[test]
    fn test_unresolved_venue_single_string() {
        let v = normalize_venue("Some Obscure Workshop on Deep Learning");
        assert_eq!(v.name, "Some Obscure Workshop on Deep Learning");
        assert_eq!(v.short_name, None);
    }
}
