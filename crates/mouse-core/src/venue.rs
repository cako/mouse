use serde::{Deserialize, Serialize};
use std::collections::HashMap;
use std::sync::LazyLock;

static JABREF_TSV: &str = include_str!("../assets/venues_jabref.tsv");

#[derive(Debug, Clone)]
pub struct VenueRecord {
    pub name: String,
    pub short_name: String,
    pub publisher: Option<String>,
    pub simhash: u64,
}

struct VenueIndex {
    records: Vec<VenueRecord>,
    exact_map: HashMap<String, usize>,
}

static VENUE_INDEX: LazyLock<VenueIndex> = LazyLock::new(|| {
    let mut records = Vec::new();
    let mut exact_map = HashMap::new();

    for line in JABREF_TSV.lines() {
        let parts: Vec<&str> = line.split('\t').collect();
        if parts.len() >= 2 {
            let name = parts[0].trim().to_string();
            let short_name = parts[1].trim().to_string();
            if !name.is_empty() && !short_name.is_empty() {
                let publisher = crate::publisher::detect_publisher_in_text(&name);
                let simhash = crate::simhash::compute_venue_simhash(&name);
                let idx = records.len();
                records.push(VenueRecord {
                    name: name.clone(),
                    short_name: short_name.clone(),
                    publisher,
                    simhash,
                });

                let norm_full = clean_venue_str(&name);
                exact_map.insert(norm_full, idx);

                let norm_abbr = clean_venue_str(&short_name);
                if !norm_abbr.is_empty() {
                    exact_map.entry(norm_abbr).or_insert(idx);
                }
            }
        }
    }

    VenueIndex { records, exact_map }
});

pub fn clean_venue_str(s: &str) -> String {
    let unescaped = crate::text_utils::unescape_html(s);
    unescaped
        .to_lowercase()
        .replace(
            [
                '.', ',', ';', ':', '-', '(', ')', '[', ']', '"', '\'', '&', '/',
            ],
            " ",
        )
        .split_whitespace()
        .collect::<Vec<_>>()
        .join(" ")
}

/// Normalized academic venue containing canonical full (long) title,
/// optional standard abbreviation (short) title, and publisher.
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq, Default)]
pub struct NormalizedVenue {
    pub name: String,
    pub short_name: Option<String>,
    pub publisher: Option<String>,
}

impl NormalizedVenue {
    pub fn new(
        name: impl Into<String>,
        short_name: Option<String>,
        publisher: Option<String>,
    ) -> Self {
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
        aliases: &[
            "the leading edge",
            "leading edge",
            "lead. edge",
            "seg the leading edge",
        ],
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
        name: "International Meeting for Applied Geoscience & Energy",
        short_name: "IMAGE",
        publisher: "Society of Exploration Geophysicists (SEG) / AAPG",
        aliases: &[
            "international meeting for applied geoscience & energy",
            "international meeting for applied geoscience &amp; energy",
            "international meeting for applied geoscience and energy",
            "image",
            "image expanded abstracts",
            "seg/aapg image",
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
        aliases: &[
            "geophysical journal international",
            "geophys. j. int.",
            "gji",
        ],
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
        aliases: &["icml", "international conference on machine learning"],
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

fn is_likely_venue_short_name(inside: &str, outside: &str) -> bool {
    let lower_out = outside.to_lowercase();
    // 1. Theses, dissertations, and academic degrees never have venue acronyms in parentheses
    if lower_out.contains("thesis")
        || lower_out.contains("dissertation")
        || lower_out.contains("ph.d.")
        || lower_out.contains("phd")
        || lower_out.contains("doctoral")
        || lower_out.contains("doctor of")
        || lower_out.contains("master")
        || lower_out.contains("bachelor")
    {
        return false;
    }

    let trimmed_in = inside.trim();
    if trimmed_in.is_empty() || trimmed_in.len() > 25 {
        return false;
    }

    // 2. Reject non-acronym qualifiers and journal sections
    let lower_in = trimmed_in.to_lowercase();
    let blacklisted = [
        "general",
        "atmospheres",
        "oceans",
        "solid earth",
        "planets",
        "space physics",
        "biogeosciences",
        "special issue",
        "draft",
        "preprint",
        "under review",
        "supplement",
        "supplementary",
        "part a",
        "part b",
        "part c",
        "series a",
        "series b",
        "series c",
        "extended abstract",
    ];
    if blacklisted
        .iter()
        .any(|&b| lower_in == b || lower_in.starts_with(b))
    {
        return false;
    }

    // 3. Must be an acronym or formatted abbreviation:
    // - Mixed-case acronym with >= 2 uppercase letters (e.g. "NeurIPS", "Siggraph", "AISTATS")
    // - Abbreviation containing dots (e.g. "Proc. IEEE", "Conf.", "Trans.")
    // - All uppercase letters/digits/symbols with length between 2 and 12 (e.g. "ISMA", "CVPR", "IEEE", "PPIM 2025")
    let upper_count = trimmed_in
        .chars()
        .filter(|c| c.is_ascii_uppercase())
        .count();
    let has_abbrev_dot = trimmed_in.contains('.');

    if upper_count >= 2 || has_abbrev_dot {
        return true;
    }

    if trimmed_in.len() >= 2
        && trimmed_in.len() <= 12
        && trimmed_in.chars().all(|c| {
            c.is_ascii_uppercase()
                || c.is_ascii_digit()
                || c == ' '
                || c == '-'
                || c == '\''
                || c == '&'
        })
    {
        return true;
    }

    false
}

/// Determines if a string represents a thesis or dissertation degree/venue.
pub fn is_thesis_venue(s: &str) -> bool {
    let lower = s.to_lowercase();
    // English
    lower.contains("thesis")
        || lower.contains("dissertation")
        || lower.contains("doctor of philosophy")
        || lower.contains("ph.d.")
        || lower.contains("phd")
        || lower.contains("doctoral")
        || lower.contains("master's")
        || lower.contains("masters")
        || lower.contains("master of")
        || lower.contains("m.sc.")
        || lower.contains("msc")
        // Portuguese & Spanish
        || lower.contains("tese")
        || lower.contains("tesis")
        || lower.contains("dissertação")
        || lower.contains("dissertacao")
        || lower.contains("disertación")
        || lower.contains("disertacion")
        || lower.contains("doutorado")
        || lower.contains("doctorado")
        || lower.contains("mestrado")
        || lower.contains("maestría")
        || lower.contains("maestria")
        || lower.contains("tesina")
        // French
        || lower.contains("thèse")
        || lower.contains("these de doctorat")
        || lower.contains("mémoire")
        || lower.contains("memoire")
        // German
        || lower.contains("doktorarbeit")
        || lower.contains("dissertation")
        || lower.contains("habilitation")
        || lower.contains("masterarbeit")
        || lower.contains("diplomarbeit")
        || lower.contains("magisterarbeit")
        || lower.contains("bachelorarbeit")
        // Dutch
        || lower.contains("proefschrift")
        || lower.contains("dissertatie")
        || lower.contains("afstudeerscriptie")
        || lower.contains("masterscriptie")
        // Italian
        || lower.contains("dottorato")
        || lower.contains("tesi di laurea")
        || lower.contains("tesi magistrale")
        // Scandinavian
        || lower.contains("avhandling")
        || lower.contains("doktorsavhandling")
        || lower.contains("doktoravhandling")
        || lower.contains("masteroppgave")
        || lower.contains("hovedoppgave")
}

fn is_pure_thesis_indicator(s: &str) -> bool {
    let lower = s.to_lowercase();
    let lower_trim = lower.trim();
    if lower_trim == "thesis"
        || lower_trim == "dissertation"
        || lower_trim == "doctoral dissertation"
        || lower_trim == "doctoral thesis"
        || lower_trim == "ph.d. thesis"
        || lower_trim == "phd thesis"
        || lower_trim == "ph.d. dissertation"
        || lower_trim == "phd dissertation"
        || lower_trim == "ph.d."
        || lower_trim == "phd"
        || lower_trim == "doctor of philosophy"
        || lower_trim == "thesis for doctor of philosophy"
        || lower_trim == "master's thesis"
        || lower_trim == "masters thesis"
        || lower_trim == "master thesis"
        || lower_trim == "master of science thesis"
        || lower_trim == "master of science"
        || lower_trim == "m.sc. thesis"
        || lower_trim == "msc thesis"
        || lower_trim == "tese"
        || lower_trim == "tese de doutorado"
        || lower_trim == "tesis"
        || lower_trim == "tesis doctoral"
        || lower_trim == "dissertação"
        || lower_trim == "dissertacao"
        || lower_trim == "dissertação de mestrado"
        || lower_trim == "dissertacao de mestrado"
        || lower_trim == "disertación"
        || lower_trim == "disertacion"
        || lower_trim == "thèse"
        || lower_trim == "these"
        || lower_trim == "thèse de doctorat"
        || lower_trim == "mémoire"
        || lower_trim == "memoire"
        || lower_trim == "doktorarbeit"
        || lower_trim == "proefschrift"
        || lower_trim == "dissertatie"
        || lower_trim == "avhandling"
        || lower_trim == "doktorsavhandling"
        || lower_trim == "doktoravhandling"
        || lower_trim == "masterarbeit"
        || lower_trim == "diplomarbeit"
        || lower_trim == "masteroppgave"
        || lower_trim == "hovedoppgave"
    {
        return true;
    }
    if lower_trim.starts_with("thesis for doctor of philosophy")
        || lower_trim.starts_with("ph.d. thesis")
        || lower_trim.starts_with("phd thesis")
        || lower_trim.starts_with("master's thesis")
        || lower_trim.starts_with("master of science thesis")
    {
        let inst_keywords = [
            "university",
            "institute",
            "college",
            "school",
            "universidade",
            "universität",
            "école",
        ];
        if !inst_keywords.iter().any(|k| lower_trim.contains(k)) {
            return true;
        }
    }
    false
}

fn extract_institution_from_thesis_str(s: &str) -> Option<String> {
    let trimmed = s.trim();
    let lower = trimmed.to_lowercase();

    // 1. Try comma separation: e.g. "Ph.D. Thesis, California Institute of Technology"
    if trimmed.contains(',') {
        let parts: Vec<&str> = trimmed
            .split(',')
            .map(|p| p.trim())
            .filter(|p| !p.is_empty())
            .collect();

        let non_thesis: Vec<&str> = parts
            .iter()
            .copied()
            .filter(|p| !is_pure_thesis_indicator(p))
            .collect();

        if !non_thesis.is_empty() {
            let non_thesis_joined = non_thesis.join(", ");
            let inst_part = non_thesis
                .iter()
                .find(|p| {
                    let l = p.to_lowercase();
                    l.contains("university")
                        || l.contains("institute")
                        || l.contains("college")
                        || l.contains("school")
                        || l.contains("universidade")
                        || l.contains("universität")
                })
                .copied()
                .unwrap_or(non_thesis_joined.as_str());

            let clean_inst =
                if inst_part.to_lowercase().contains("department of") && inst_part.contains(',') {
                    inst_part.split(',').last().unwrap_or(inst_part).trim()
                } else {
                    inst_part
                };

            if !clean_inst.is_empty() {
                return Some(clean_inst.to_string());
            }
        }
    }

    // 2. Try prefix before thesis suffix: e.g. "University of Calgary Master's Thesis"
    let suffixes = [
        "master's thesis",
        "masters thesis",
        "master of science thesis",
        "master thesis",
        "ph.d. thesis",
        "phd thesis",
        "doctoral thesis",
        "doctoral dissertation",
        "dissertation",
        "thesis",
    ];

    for suff in suffixes {
        if lower.ends_with(suff) && lower.len() > suff.len() {
            let prefix = trimmed[..trimmed.len() - suff.len()]
                .trim()
                .trim_end_matches(['-', ',', ':'])
                .trim();
            if !prefix.is_empty() {
                let l_pref = prefix.to_lowercase();
                let inst_keywords = [
                    "university",
                    "institute",
                    "college",
                    "school",
                    "universidade",
                    "universidad",
                    "universiteit",
                    "universität",
                    "universite",
                    "université",
                    "università",
                    "universita",
                    "universitet",
                    "école",
                    "ecole",
                    "instituto",
                    "institut",
                    "instituut",
                    "institutt",
                    "politecnico",
                    "politechnika",
                    "polytechnique",
                    "hochschule",
                    "högskola",
                    "høgskole",
                    "faculdade",
                    "facultad",
                    "faculté",
                    "fakultät",
                ];
                if inst_keywords.iter().any(|k| l_pref.contains(k)) {
                    return Some(prefix.to_string());
                }
            }
        }
    }

    None
}

/// Normalizes a thesis or dissertation venue into concise "PhD Thesis" or "MSc Thesis" form,
/// optionally appending the university or research institution if present.
pub fn normalize_thesis_venue(raw: &str, institution: Option<&str>) -> String {
    let unescaped = crate::text_utils::unescape_html(raw);
    let trimmed = unescaped.trim();
    let lower = trimmed.to_lowercase();

    let level = if lower.contains("master")
        || lower.contains("m.sc.")
        || lower.contains("msc")
        || lower.contains("mestrado")
        || lower.contains("maestría")
        || lower.contains("maestria")
        || lower.contains("mémoire")
        || lower.contains("memoire")
        || lower.contains("masterarbeit")
        || lower.contains("diplomarbeit")
        || lower.contains("magisterarbeit")
        || lower.contains("masterscriptie")
        || lower.contains("afstudeerscriptie")
        || lower.contains("tesi magistrale")
        || lower.contains("masteroppgave")
        || lower.contains("hovedoppgave")
    {
        "MSc Thesis"
    } else if lower.contains("bachelor")
        || lower.contains("b.sc.")
        || lower.contains("bsc")
        || lower.contains("bachelorarbeit")
        || lower.contains("tesi triennale")
        || lower.contains("graduação")
        || lower.contains("licenciatura")
    {
        "BSc Thesis"
    } else {
        "PhD Thesis"
    };

    let school = extract_institution_from_thesis_str(trimmed).or_else(|| {
        institution.and_then(|inst| {
            let inst_trim = inst.trim();
            if !inst_trim.is_empty() && !is_thesis_venue(inst_trim) {
                Some(inst_trim.to_string())
            } else {
                None
            }
        })
    });

    if let Some(s) = school {
        if !s.is_empty() {
            return format!("{level}, {s}");
        }
    }
    level.to_string()
}

/// Normalizes a venue string into a long title, an optional short title, and an optional publisher.
/// If a venue cannot be resolved to a short and long pair, returns the trimmed raw string as the single title.
pub fn normalize_venue(raw: &str) -> NormalizedVenue {
    let unescaped = crate::text_utils::unescape_html(raw);
    let trimmed = unescaped.trim();
    if trimmed.is_empty() {
        return NormalizedVenue::default();
    }

    let lower = trimmed.to_lowercase();
    let lower_clean = clean_venue_str(trimmed);
    if lower_clean.starts_with("arxiv") {
        return NormalizedVenue {
            name: "arXiv".to_string(),
            short_name: Some("arXiv".to_string()),
            publisher: Some("arXiv".to_string()),
        };
    }

    // Direct normalization for Thesis / Dissertation to concise "PhD Thesis" / "MSc Thesis"
    if is_thesis_venue(trimmed) {
        let detected_pub = crate::publisher::detect_publisher_in_text(trimmed);
        let norm_thesis = normalize_thesis_venue(trimmed, detected_pub.as_deref());
        return NormalizedVenue {
            name: norm_thesis,
            short_name: None,
            publisher: detected_pub,
        };
    }

    let without_year = lower_clean
        .split_whitespace()
        .filter(|w| !w.chars().all(|c| c.is_ascii_digit()) && !w.starts_with('\''))
        .collect::<Vec<_>>()
        .join(" ");

    // 1. Direct registry lookup via canonical names or aliases
    for entry in VENUE_REGISTRY {
        if entry.aliases.iter().any(|&alias| {
            let alias_clean = clean_venue_str(alias);
            lower == alias
                || lower_clean == alias_clean
                || without_year == alias_clean
                || (alias_clean.contains(' ')
                    && (lower_clean.contains(&alias_clean) || without_year.contains(&alias_clean)))
        }) {
            return NormalizedVenue {
                name: entry.name.to_string(),
                short_name: Some(entry.short_name.to_string()),
                publisher: Some(entry.publisher.to_string()),
            };
        }
    }

    // 2. Direct lookup in comprehensive JabRef dataset (exact title or ISO abbreviation)
    if let Some(&idx) = VENUE_INDEX.exact_map.get(&lower_clean) {
        let rec = &VENUE_INDEX.records[idx];
        return NormalizedVenue {
            name: rec.name.clone(),
            short_name: Some(rec.short_name.clone()),
            publisher: rec.publisher.clone(),
        };
    }

    // 3. Parenthesis heuristic: e.g. "Advances in Neural Information Processing Systems (NeurIPS)"
    if let (Some(open), Some(close)) = (trimmed.find('('), trimmed.rfind(')')) {
        if close > open + 1 {
            let outside = trimmed[..open]
                .trim()
                .trim_end_matches(['-', ':', ','])
                .trim();
            let inside = trimmed[open + 1..close].trim();
            if !outside.is_empty() && !inside.is_empty() {
                if is_likely_venue_short_name(inside, outside) {
                    let detected_pub = crate::publisher::detect_publisher_in_text(trimmed);
                    return NormalizedVenue {
                        name: outside.to_string(),
                        short_name: Some(inside.to_string()),
                        publisher: detected_pub,
                    };
                } else {
                    let is_thesis = is_thesis_venue(outside);
                    if is_thesis {
                        let detected_pub = crate::publisher::detect_publisher_in_text(trimmed);
                        return NormalizedVenue {
                            name: outside.to_string(),
                            short_name: None,
                            publisher: detected_pub,
                        };
                    }
                }
            }
        }
    }

    // 4. Fuzzy SimHash Hamming distance lookup over the canonical venues
    let raw_simhash = crate::simhash::compute_venue_simhash(&lower_clean);
    let mut best_match: Option<&VenueRecord> = None;
    let mut min_dist = 4; // Max 3 differing bits
    for rec in &VENUE_INDEX.records {
        let dist = crate::simhash::hamming_distance(raw_simhash, rec.simhash);
        if dist < min_dist {
            let len_diff = (rec.name.len() as isize - trimmed.len() as isize).abs();
            if len_diff < 15 {
                min_dist = dist;
                best_match = Some(rec);
            }
        }
    }
    if let Some(rec) = best_match {
        return NormalizedVenue {
            name: rec.name.clone(),
            short_name: Some(rec.short_name.clone()),
            publisher: rec.publisher.clone(),
        };
    }

    // 5. Fallback: single string without paired short title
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
        assert_eq!(
            v1.publisher.as_deref(),
            Some("AIP / Acoustical Society of America")
        );

        let v2 = normalize_venue("Proc. Mtgs. Acoust. 38, 055012");
        assert_eq!(v2.name, "Proceedings of Meetings on Acoustics");
        assert_eq!(v2.short_name.as_deref(), Some("Proc. Mtgs. Acoust."));

        let v3 = normalize_venue("NeurIPS 2017");
        assert_eq!(v3.name, "Advances in Neural Information Processing Systems");
        assert_eq!(v3.short_name.as_deref(), Some("NeurIPS"));

        let v4 =
            normalize_venue("13th International Congress of the Brazilian Geophysical Society");
        assert_eq!(
            v4.name,
            "International Congress of the Brazilian Geophysical Society"
        );
        assert_eq!(v4.short_name.as_deref(), Some("Proc. SBGf"));
        assert_eq!(
            v4.publisher.as_deref(),
            Some("Sociedade Brasileira de Geofísica (SBGf)")
        );

        let v5 = normalize_venue("Geophysics");
        assert_eq!(v5.name, "Geophysics");
        assert_eq!(v5.short_name.as_deref(), Some("Geophysics"));
        assert_eq!(
            v5.publisher.as_deref(),
            Some("Society of Exploration Geophysicists (SEG)")
        );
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

    #[test]
    fn test_jabref_dataset_resolution() {
        // Full title from JabRef general list
        let v1 = normalize_venue("Canadian Journal of Electrical and Computer Engineering");
        assert_eq!(
            v1.name,
            "Canadian Journal of Electrical and Computer Engineering"
        );
        assert_eq!(
            v1.short_name.as_deref(),
            Some("Canadian J. Elect. Comput. Eng.")
        );

        // Abbreviation lookup from JabRef
        let v2 = normalize_venue("China Commun.");
        assert_eq!(v2.name, "China Communications");
        assert_eq!(v2.short_name.as_deref(), Some("China Commun."));

        // Trigram / SimHash match
        let v3 = normalize_venue("Journal of Applied Geophysics");
        assert_eq!(v3.name, "Journal of Applied Geophysics");
        assert_eq!(v3.short_name.as_deref(), Some("J. Appl. Geophys."));
    }

    #[test]
    fn test_image_and_ampersand_unescaping() {
        let v1 = normalize_venue("International Meeting for Applied Geoscience &amp; Energy");
        assert_eq!(
            v1.name,
            "International Meeting for Applied Geoscience & Energy"
        );
        assert_eq!(v1.short_name.as_deref(), Some("IMAGE"));
        assert_eq!(
            v1.publisher.as_deref(),
            Some("Society of Exploration Geophysicists (SEG) / AAPG")
        );
        assert_eq!(
            v1.display(),
            "International Meeting for Applied Geoscience & Energy (IMAGE)"
        );

        let v2 = normalize_venue("International Meeting for Applied Geoscience & Energy");
        assert_eq!(
            v2.name,
            "International Meeting for Applied Geoscience & Energy"
        );
        assert_eq!(v2.short_name.as_deref(), Some("IMAGE"));

        let v3 = normalize_venue("IMAGE");
        assert_eq!(
            v3.name,
            "International Meeting for Applied Geoscience & Energy"
        );
        assert_eq!(v3.short_name.as_deref(), Some("IMAGE"));

        let v4 = normalize_venue("Workshop on Systems &amp; Control");
        assert_eq!(v4.name, "Workshop on Systems & Control");
    }

    #[test]
    fn test_parenthesis_extraction_thesis_and_qualifiers() {
        // Doctoral thesis with academic discipline in parens normalizes to "PhD Thesis"
        let v1 = normalize_venue("Thesis for Doctor of Philosophy (Geophysics)");
        assert_eq!(v1.name, "PhD Thesis");
        assert_eq!(v1.short_name, None);

        // PhD dissertation with major
        let v2 = normalize_venue("Ph.D. Dissertation (Computer Science)");
        assert_eq!(v2.name, "PhD Thesis");
        assert_eq!(v2.short_name, None);

        // Master's thesis
        let v3 = normalize_venue("Master's Thesis (Applied Mathematics)");
        assert_eq!(v3.name, "MSc Thesis");
        assert_eq!(v3.short_name, None);

        // Thesis with university institution
        let v_caltech = normalize_venue("Ph.D. Thesis, California Institute of Technology");
        assert_eq!(
            v_caltech.name,
            "PhD Thesis, California Institute of Technology"
        );
        assert_eq!(v_caltech.short_name, None);

        let v_eth = normalize_venue("Dissertation, Swiss Federal Institute of Technology Zurich");
        assert_eq!(
            v_eth.name,
            "PhD Thesis, Swiss Federal Institute of Technology Zurich"
        );

        let v_alberta = normalize_venue(
            "Master of Science thesis, Department of Physics, University of Alberta",
        );
        assert_eq!(v_alberta.name, "MSc Thesis, University of Alberta");

        let v_calgary = normalize_venue("University of Calgary Master's Thesis");
        assert_eq!(v_calgary.name, "MSc Thesis, University of Calgary");

        let v_ubc = normalize_venue("Master's thesis, The University of British Columbia");
        assert_eq!(v_ubc.name, "MSc Thesis, The University of British Columbia");

        // Journal with section qualifier in parentheses
        let v4 = normalize_venue("Journal of the Royal Statistical Society. Series A (General)");
        assert_eq!(v4.short_name, None);

        // Valid mixed-case acronym not in registry
        let v5 = normalize_venue("International Workshop on Neural Audio (NeurAudio)");
        assert_eq!(v5.name, "International Workshop on Neural Audio");
        assert_eq!(v5.short_name.as_deref(), Some("NeurAudio"));
    }
}
