use serde::{Deserialize, Serialize};
use std::collections::HashSet;
use std::path::PathBuf;
use std::sync::LazyLock;

static EMBEDDED_TAXONOMIES_JSON: &str = include_str!("../assets/taxonomies.json");

/// Global singleton taxonomy instance parsed once at startup.
pub static GLOBAL_TAXONOMY: LazyLock<Taxonomy> = LazyLock::new(Taxonomy::load_default);

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
pub struct ThesisTaxonomy {
    #[serde(default)]
    pub doctorate: Vec<String>,
    #[serde(default)]
    pub master: Vec<String>,
    #[serde(default)]
    pub bachelor: Vec<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
pub struct Taxonomy {
    #[serde(default)]
    pub thesis: ThesisTaxonomy,
    #[serde(default)]
    pub presentation: Vec<String>,
    #[serde(default)]
    pub report: Vec<String>,
    #[serde(default)]
    pub institutions: Vec<String>,
    #[serde(default)]
    pub name_particles: Vec<String>,
    #[serde(default)]
    pub generational_suffixes: Vec<String>,

    #[serde(skip)]
    all_thesis_terms: HashSet<String>,
    #[serde(skip)]
    name_particles_set: HashSet<String>,
    #[serde(skip)]
    suffixes_set: HashSet<String>,
}

impl Taxonomy {
    /// Loads the embedded default asset and merges any user overrides from `~/.mouse/taxonomies.json`.
    pub fn load_default() -> Self {
        let mut tax: Taxonomy =
            serde_json::from_str(EMBEDDED_TAXONOMIES_JSON).unwrap_or_else(|e| {
                tracing::warn!("Failed to parse embedded taxonomies.json: {e}; using fallback");
                Taxonomy::default()
            });

        // Check for user-defined overrides in ~/.mouse/taxonomies.json
        if let Some(home) = std::env::var_os("HOME").or_else(|| std::env::var_os("USERPROFILE")) {
            let custom_path = PathBuf::from(home).join(".mouse").join("taxonomies.json");
            if custom_path.exists() {
                if let Ok(content) = std::fs::read_to_string(&custom_path) {
                    if let Ok(user_tax) = serde_json::from_str::<Taxonomy>(&content) {
                        tax.merge(user_tax);
                    }
                }
            }
        }

        tax.init_indexes();
        tax
    }

    /// Access the global singleton taxonomy.
    pub fn global() -> &'static Taxonomy {
        &GLOBAL_TAXONOMY
    }

    fn init_indexes(&mut self) {
        self.all_thesis_terms.clear();
        for t in &self.thesis.doctorate {
            self.all_thesis_terms.insert(t.to_lowercase());
        }
        for t in &self.thesis.master {
            self.all_thesis_terms.insert(t.to_lowercase());
        }
        for t in &self.thesis.bachelor {
            self.all_thesis_terms.insert(t.to_lowercase());
        }

        self.name_particles_set.clear();
        for p in &self.name_particles {
            self.name_particles_set.insert(p.to_lowercase());
        }

        self.suffixes_set.clear();
        for s in &self.generational_suffixes {
            self.suffixes_set.insert(s.to_lowercase());
        }
    }

    /// Merges additional terms from a user configuration.
    pub fn merge(&mut self, other: Taxonomy) {
        self.thesis.doctorate.extend(other.thesis.doctorate);
        self.thesis.master.extend(other.thesis.master);
        self.thesis.bachelor.extend(other.thesis.bachelor);
        self.presentation.extend(other.presentation);
        self.report.extend(other.report);
        self.institutions.extend(other.institutions);
        self.name_particles.extend(other.name_particles);
        self.generational_suffixes
            .extend(other.generational_suffixes);

        self.init_indexes();
    }

    /// Determines if a string contains any thesis or dissertation indicators.
    pub fn is_thesis_text(&self, text: &str) -> bool {
        let lower = text.to_lowercase();
        self.contains_any_phrase(&lower, &self.thesis.doctorate)
            || self.contains_any_phrase(&lower, &self.thesis.master)
            || self.contains_any_phrase(&lower, &self.thesis.bachelor)
    }

    /// Checks if a string specifically indicates a master's-level thesis.
    pub fn is_master_thesis_text(&self, text: &str) -> bool {
        let lower = text.to_lowercase();
        self.contains_any_phrase(&lower, &self.thesis.master)
    }

    /// Checks if a string specifically indicates a bachelor's-level thesis.
    pub fn is_bachelor_thesis_text(&self, text: &str) -> bool {
        let lower = text.to_lowercase();
        self.contains_any_phrase(&lower, &self.thesis.bachelor)
    }

    /// Resolves the standardized thesis level ("PhD Thesis", "MSc Thesis", or "BSc Thesis").
    pub fn thesis_level(&self, text: &str) -> &'static str {
        if self.is_master_thesis_text(text) {
            "MSc Thesis"
        } else if self.is_bachelor_thesis_text(text) {
            "BSc Thesis"
        } else {
            "PhD Thesis"
        }
    }

    /// Checks if a string strictly represents a pure thesis venue/indicator (e.g. "Ph.D. Thesis", "Dissertation").
    pub fn is_pure_thesis_indicator(&self, text: &str) -> bool {
        let lower = text.to_lowercase();
        let trimmed = lower.trim();
        self.all_thesis_terms.contains(trimmed)
            || self.all_thesis_terms.iter().any(|term| {
                trimmed == term.as_str()
                    || trimmed.starts_with(&format!("{term} "))
                    || trimmed.starts_with(&format!("{term},"))
            })
    }

    /// Checks if a string contains presentation/talk/poster indicators.
    pub fn is_presentation_text(&self, text: &str) -> bool {
        let lower = text.to_lowercase();
        self.contains_any_phrase(&lower, &self.presentation)
    }

    /// Checks if a string contains technical report indicators.
    pub fn is_report_text(&self, text: &str) -> bool {
        let lower = text.to_lowercase();
        self.contains_any_phrase(&lower, &self.report)
    }

    /// Checks if a string contains any known academic institution keywords.
    pub fn has_institution_keyword(&self, text: &str) -> bool {
        let lower = text.to_lowercase();
        self.contains_any_phrase(&lower, &self.institutions)
    }

    /// Extracts an institution name from a thesis venue string if present.
    pub fn extract_institution_from_thesis_str(&self, raw: &str) -> Option<String> {
        let unescaped = crate::text_utils::unescape_html(raw);
        let trimmed = unescaped.trim();
        let lower = trimmed.to_lowercase();

        // Check prefix before common suffixes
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
            "doktorarbeit",
            "proefschrift",
            "dissertatie",
            "avhandling",
        ];

        for suff in suffixes {
            if lower.ends_with(suff) && lower.len() > suff.len() {
                let prefix = trimmed[..trimmed.len() - suff.len()]
                    .trim()
                    .trim_end_matches(['-', ',', ':'])
                    .trim();
                if !prefix.is_empty() && self.has_institution_keyword(prefix) {
                    return Some(prefix.to_string());
                }
            }
        }

        // Check comma-separated format: "PhD Thesis, University of Calgary"
        if let Some((_, right)) = trimmed.split_once(',') {
            let right_trim = right.trim();
            if !right_trim.is_empty() && self.has_institution_keyword(right_trim) {
                return Some(right_trim.to_string());
            }
        }

        None
    }

    /// Checks if a token is a recognized author surname particle (e.g. "van", "de", "da", "al").
    pub fn is_name_particle(&self, token: &str) -> bool {
        self.name_particles_set.contains(&token.to_lowercase())
    }

    /// Checks if a token is a generational suffix (e.g. "Jr", "Filho", "Neto").
    pub fn is_generational_suffix(&self, token: &str) -> bool {
        let lower = token.to_lowercase();
        let clean = lower.trim_end_matches('.');
        self.suffixes_set.contains(clean)
    }

    fn contains_any_phrase(&self, haystack: &str, phrases: &[String]) -> bool {
        for phrase in phrases {
            if phrase.contains(' ') || phrase.contains('.') || phrase.contains('-') {
                if haystack.contains(phrase.as_str()) {
                    return true;
                }
            } else {
                // Word boundary matching for single words to avoid spurious substrings
                let matches_word = haystack
                    .split(|c: char| !c.is_alphanumeric() && c != '\'')
                    .any(|w| w.eq_ignore_ascii_case(phrase));
                if matches_word {
                    return true;
                }
            }
        }
        false
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_taxonomy_thesis_detection() {
        let tax = Taxonomy::global();

        // English
        assert!(tax.is_thesis_text("Ph.D. Thesis, Stanford University"));
        assert_eq!(tax.thesis_level("Master's Thesis"), "MSc Thesis");
        assert_eq!(tax.thesis_level("PhD Dissertation"), "PhD Thesis");

        // Portuguese
        assert!(tax.is_thesis_text("Tese de Doutorado em Geofísica"));
        assert_eq!(tax.thesis_level("Dissertação de Mestrado"), "MSc Thesis");

        // German
        assert!(tax.is_thesis_text("Doktorarbeit der Universität Göttingen"));
        assert_eq!(tax.thesis_level("Masterarbeit"), "MSc Thesis");

        // French
        assert!(tax.is_thesis_text("Thèse de doctorat, Sorbonne Université"));
        assert_eq!(tax.thesis_level("Mémoire de master"), "MSc Thesis");

        // Dutch
        assert!(tax.is_thesis_text("Proefschrift ter verkrijging van de graad van doctor"));
        assert_eq!(tax.thesis_level("Masterscriptie"), "MSc Thesis");

        // Scandinavian
        assert!(tax.is_thesis_text("Doktorsavhandling vid Uppsala universitet"));
        assert_eq!(tax.thesis_level("Masteroppgave"), "MSc Thesis");
    }

    #[test]
    fn test_taxonomy_institution_extraction() {
        let tax = Taxonomy::global();
        assert_eq!(
            tax.extract_institution_from_thesis_str("PhD Thesis, University of Calgary"),
            Some("University of Calgary".to_string())
        );
        assert_eq!(
            tax.extract_institution_from_thesis_str("Stanford University Ph.D. Thesis"),
            Some("Stanford University".to_string())
        );
        assert_eq!(
            tax.extract_institution_from_thesis_str(
                "Tese de Doutorado, Universidade Federal da Bahia"
            ),
            Some("Universidade Federal da Bahia".to_string())
        );
    }

    #[test]
    fn test_taxonomy_name_particles_and_suffixes() {
        let tax = Taxonomy::global();
        assert!(tax.is_name_particle("van"));
        assert!(tax.is_name_particle("da"));
        assert!(tax.is_name_particle("de"));
        assert!(tax.is_name_particle("von"));
        assert!(tax.is_name_particle("al"));
        assert!(!tax.is_name_particle("Smith"));

        assert!(tax.is_generational_suffix("Jr"));
        assert!(tax.is_generational_suffix("Jr."));
        assert!(tax.is_generational_suffix("Filho"));
        assert!(tax.is_generational_suffix("Neto"));
        assert!(!tax.is_generational_suffix("Brown"));
    }
}
