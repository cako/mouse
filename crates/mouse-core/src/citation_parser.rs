use crate::model::Author;
use regex::Regex;
use std::sync::LazyLock;

#[derive(Debug, Clone, PartialEq, Default)]
pub struct ParsedCitation {
    pub title: Option<String>,
    pub authors: Vec<Author>,
    pub year: Option<i32>,
    pub venue: Option<String>,
    pub doi: Option<String>,
    pub arxiv_id: Option<String>,
}

static DOI_RE: LazyLock<Regex> = LazyLock::new(|| {
    Regex::new(r"(?i)(?:\b|\\doi\s*\{?)(10\.\d{4,9}/[-._;()/:A-Za-z0-9]+)").unwrap()
});

static ARXIV_RE: LazyLock<Regex> = LazyLock::new(|| {
    Regex::new(
        r"(?i)(?:arxiv\s*:?\s*|arxiv\.org/(?:abs|pdf)/)(\d{4}\.\d{4,5}(?:v\d+)?|[a-z\-]+(?:\.[a-z\-]+)?/\d{7}(?:v\d+)?)",
    )
    .unwrap()
});

static PURE_DOI_BLOCK_RE: LazyLock<Regex> = LazyLock::new(|| {
    Regex::new(
        r"(?i)^\s*(?:\\doi\s*\{?|doi:\s*|https?://(?:dx\.)?doi\.org/)10\.\d{4,9}/\S+\s*\}?\.?\s*$",
    )
    .unwrap()
});

static YEAR_PAREN_RE: LazyLock<Regex> =
    LazyLock::new(|| Regex::new(r"\((19\d{2}|20\d{2})[a-z]?\)").unwrap());

static YEAR_STANDALONE_RE: LazyLock<Regex> =
    LazyLock::new(|| Regex::new(r"\b(19\d{2}|20\d{2})\b").unwrap());

static LATEX_SYMBOL_ACCENT_RE: LazyLock<Regex> =
    LazyLock::new(|| Regex::new(r#"\\['`^"~=.]\s*\{?([a-zA-Z])\}?"#).unwrap());

static LATEX_LETTER_ACCENT_RE: LazyLock<Regex> = LazyLock::new(|| {
    Regex::new(r"\\(?:v|u|c|H|r|k)(?:\s+\{?([a-zA-Z])\}?|\{([a-zA-Z])\})").unwrap()
});

static LATEX_MACRO_RE: LazyLock<Regex> =
    LazyLock::new(|| Regex::new(r"\\[a-zA-Z]+(?:\*|\b)").unwrap());

/// Cleans LaTeX commands, braces, tildes, and unescapes entities in citation text.
pub fn clean_latex_citation_text(raw: &str) -> String {
    let unescaped = crate::text_utils::unescape_html(raw);

    // Replace LaTeX accents: e.g. \'e -> e, \"a -> a, \v{s} -> s, \u a -> a
    let sym_cleaned = LATEX_SYMBOL_ACCENT_RE.replace_all(&unescaped, "$1");
    let accents_cleaned =
        LATEX_LETTER_ACCENT_RE.replace_all(&sym_cleaned, |caps: &regex::Captures| {
            caps.get(1)
                .or_else(|| caps.get(2))
                .map(|m| m.as_str())
                .unwrap_or("")
                .to_string()
        });

    // Replace common LaTeX characters & commands
    let s = accents_cleaned
        .replace("\\&", "&")
        .replace("\\$", "$")
        .replace("\\%", "%")
        .replace("\\_", "_")
        .replace("\\#", "#")
        .replace("~", " ")
        .replace("``", "\"")
        .replace("''", "\"")
        .replace('`', "'")
        .replace('\u{2013}', "-") // en-dash
        .replace('\u{2014}', "-") // em-dash
        .replace("--", "-");

    // Remove remaining single-word LaTeX commands like \emph, \textbf, \textit, \em, \bf, \url, \doi, etc.
    let macros_cleaned = LATEX_MACRO_RE.replace_all(&s, "");

    // Remove curly braces
    let without_braces = macros_cleaned.replace('{', "").replace('}', "");

    // Collapse whitespace
    without_braces
        .split_whitespace()
        .collect::<Vec<_>>()
        .join(" ")
}

/// Strips optional `\bibitem[label]{key}` or `\bibitem{key}` prefix.
pub fn strip_bibitem_prefix(s: &str) -> &str {
    let mut rest = s.trim();
    if let Some(pos) = rest.find("\\bibitem") {
        rest = rest[pos + 8..].trim();
        if rest.starts_with('[') {
            if let Some(bracket_end) = rest.find(']') {
                rest = rest[bracket_end + 1..].trim();
            }
        }
        if rest.starts_with('{') {
            if let Some(brace_end) = rest.find('}') {
                rest = rest[brace_end + 1..].trim();
            }
        }
    }
    rest
}

/// Extracts a clean DOI from unstructured text if present.
pub fn extract_doi(text: &str) -> Option<String> {
    DOI_RE.captures(text).map(|caps| {
        let mut d = caps[1].to_string();
        // Strip trailing punctuation often attached to DOIs in citations
        while d.ends_with('.')
            || d.ends_with(',')
            || d.ends_with(';')
            || d.ends_with(')')
            || d.ends_with('}')
        {
            d.pop();
        }
        d
    })
}

/// Extracts an arXiv ID from unstructured text if present.
pub fn extract_arxiv_id(text: &str) -> Option<String> {
    ARXIV_RE.captures(text).map(|caps| caps[1].to_string())
}

/// Checks if a string chunk looks like author initials (e.g. "S.", "T.P.", "J. D.")
fn is_initial_token(s: &str) -> bool {
    let t = s.trim().trim_end_matches('.');
    if t.is_empty() || t.len() > 8 {
        return false;
    }
    t.chars()
        .all(|c| c.is_ascii_uppercase() || c == '.' || c == '-' || c.is_whitespace())
}

/// Smart author string parser that handles both "First Last" and "Last, Initials, Last, Initials" styles.
pub fn parse_citation_authors(raw: &str) -> Vec<Author> {
    let unescaped = crate::text_utils::unescape_html(raw);
    let mut trimmed = unescaped.trim();

    if let Some(rest) = trimmed.strip_suffix("et al.") {
        trimmed = rest.trim();
    } else if let Some(rest) = trimmed.strip_suffix("et al") {
        trimmed = rest.trim();
    }
    trimmed = trimmed.trim_end_matches([',', ';', '.']).trim();

    let normalized = trimmed.replace(", and ", ", ").replace(", & ", ", ");

    if normalized.contains(';') {
        return normalized
            .split(';')
            .map(|s| Author::parse(s.trim()))
            .filter(|a| !a.last_name.is_empty())
            .collect();
    }

    let raw_chunks: Vec<&str> = normalized
        .split(',')
        .map(|s| s.trim())
        .filter(|s| !s.is_empty())
        .collect();
    if raw_chunks.len() >= 2 {
        // Check if pattern is alternating Last, Initials
        let mut paired = Vec::new();
        let mut i = 0;
        let mut looks_like_initial_pairs = false;

        while i < raw_chunks.len() {
            if i + 1 < raw_chunks.len() && is_initial_token(raw_chunks[i + 1]) {
                looks_like_initial_pairs = true;
                paired.push(format!("{}, {}", raw_chunks[i], raw_chunks[i + 1]));
                i += 2;
            } else {
                paired.push(raw_chunks[i].to_string());
                i += 1;
            }
        }

        if looks_like_initial_pairs {
            return paired
                .into_iter()
                .flat_map(|chunk| {
                    if chunk.contains(" and ") {
                        chunk
                            .split(" and ")
                            .map(|s| Author::parse(s.trim()))
                            .collect::<Vec<_>>()
                    } else if chunk.contains(" & ") {
                        chunk
                            .split(" & ")
                            .map(|s| Author::parse(s.trim()))
                            .collect::<Vec<_>>()
                    } else {
                        vec![Author::parse(&chunk)]
                    }
                })
                .filter(|a| !a.last_name.is_empty())
                .collect();
        }
    }

    crate::scanner::parse_authors_string(raw)
}

/// Parses unstructured citation text (plain text or LaTeX bibitem body)
/// into structured citation fields: Title, Authors, Year, Venue, DOI, and arXiv ID.
pub fn parse_citation_string(raw: &str) -> ParsedCitation {
    let trimmed = raw.trim();
    if trimmed.is_empty() {
        return ParsedCitation::default();
    }

    let doi = extract_doi(trimmed);
    let arxiv_id = extract_arxiv_id(trimmed);

    // Check if the citation has LaTeX \newblock separators
    if trimmed.contains("\\newblock") {
        return parse_newblock_citation(trimmed, doi, arxiv_id);
    }

    // Strip bibitem prefix if present even without newblock
    let stripped = strip_bibitem_prefix(trimmed);

    // Clean LaTeX markup for plain text parsing
    let clean = clean_latex_citation_text(stripped);

    // Try parsing Author (Year) pattern: "Author A & Author B (2020) Title. Venue"
    if let Some(parsed) = try_parse_author_year_citation(&clean, doi.clone(), arxiv_id.clone()) {
        return parsed;
    }

    // Try parsing Springer colon pattern: "Author1, Author2: Title. In: Venue"
    if let Some(parsed) = try_parse_colon_citation(&clean, doi.clone(), arxiv_id.clone()) {
        return parsed;
    }

    // Try parsing standard period-delimited pattern: "Authors. Title. Venue, Year."
    if let Some(parsed) = try_parse_period_citation(&clean, doi.clone(), arxiv_id.clone()) {
        return parsed;
    }

    // Fallback: year extraction and raw text as title
    let year = extract_standalone_year(&clean);

    ParsedCitation {
        title: Some(clean),
        authors: Vec::new(),
        year,
        venue: None,
        doi,
        arxiv_id,
    }
}

/// Parses standard LaTeX BibTeX / BBL entries that use \newblock to delimit fields:
/// Authors \newblock Title \newblock Venue, Year.
fn parse_newblock_citation(
    raw: &str,
    doi: Option<String>,
    arxiv_id: Option<String>,
) -> ParsedCitation {
    let blocks: Vec<&str> = raw
        .split("\\newblock")
        .map(str::trim)
        .filter(|b| !b.is_empty() && !PURE_DOI_BLOCK_RE.is_match(b))
        .collect();

    if blocks.is_empty() {
        return ParsedCitation {
            doi,
            arxiv_id,
            ..Default::default()
        };
    }

    if blocks.len() == 1 {
        let stripped = strip_bibitem_prefix(blocks[0]);
        let clean = clean_latex_citation_text(stripped);
        if let Some(parsed) = try_parse_author_year_citation(&clean, doi.clone(), arxiv_id.clone())
        {
            return parsed;
        }
        if let Some(parsed) = try_parse_colon_citation(&clean, doi.clone(), arxiv_id.clone()) {
            return parsed;
        }
        if let Some(parsed) = try_parse_period_citation(&clean, doi.clone(), arxiv_id.clone()) {
            return parsed;
        }
    }

    let authors_block = strip_bibitem_prefix(blocks[0]);
    let authors_raw = clean_latex_citation_text(authors_block);
    let authors = if !authors_raw.is_empty() {
        parse_citation_authors(&authors_raw)
    } else {
        Vec::new()
    };

    let title_raw = if blocks.len() > 1 {
        clean_latex_citation_text(blocks[1])
            .trim_end_matches(['.', ',', ';', ':'])
            .trim()
            .to_string()
    } else {
        String::new()
    };

    let venue_and_year_raw = if blocks.len() > 2 {
        blocks[2..]
            .iter()
            .map(|b| clean_latex_citation_text(b))
            .collect::<Vec<_>>()
            .join(" ")
    } else {
        String::new()
    };

    let year =
        extract_standalone_year(&venue_and_year_raw).or_else(|| extract_standalone_year(raw));

    let venue = clean_venue_string(&venue_and_year_raw);

    ParsedCitation {
        title: if !title_raw.is_empty() {
            Some(title_raw)
        } else {
            None
        },
        authors,
        year,
        venue,
        doi,
        arxiv_id,
    }
}

/// Parses "Author A & Author B (2020) Title. Venue" or "Author A (2020). Title. Venue"
fn try_parse_author_year_citation(
    clean: &str,
    doi: Option<String>,
    arxiv_id: Option<String>,
) -> Option<ParsedCitation> {
    let caps = YEAR_PAREN_RE.captures(clean)?;
    let full_match = caps.get(0)?;
    let year_str = &caps[1];
    let year = year_str.parse::<i32>().ok();

    let authors_part = clean[..full_match.start()].trim();
    if authors_part.len() < 2 || authors_part.len() > 250 {
        return None;
    }

    let authors = parse_citation_authors(authors_part);
    if authors.is_empty() {
        return None;
    }

    let after_year = clean[full_match.end()..]
        .trim_start_matches(|c: char| c == '.' || c == ':' || c == ',' || c.is_whitespace());

    // Split after_year into title and venue by the first strong sentence break
    let (title, venue) = split_title_and_venue(after_year);

    Some(ParsedCitation {
        title: Some(title),
        authors,
        year,
        venue,
        doi,
        arxiv_id,
    })
}

/// Parses Springer-style colon format: "Author1, Author2, Author3: Title. In: Venue, Year"
fn try_parse_colon_citation(
    clean: &str,
    doi: Option<String>,
    arxiv_id: Option<String>,
) -> Option<ParsedCitation> {
    let colon_pos = clean.find(": ")?;
    if colon_pos > 250 || colon_pos < 3 {
        return None;
    }

    let authors_part = clean[..colon_pos].trim();
    // Verify authors part looks like names (has at least one comma or initial or short word count)
    if !authors_part.contains(',') && !authors_part.contains('&') && !authors_part.contains(" and ")
    {
        return None;
    }

    let authors = parse_citation_authors(authors_part);
    if authors.is_empty() {
        return None;
    }

    let after_colon = clean[colon_pos + 2..].trim();
    let (title, venue) = split_title_and_venue(after_colon);

    let year = extract_standalone_year(clean);

    Some(ParsedCitation {
        title: Some(title),
        authors,
        year,
        venue,
        doi,
        arxiv_id,
    })
}

/// Parses standard period-delimited format: "Author1, Author2, Author3. Title of paper. In Venue, Year."
fn try_parse_period_citation(
    clean: &str,
    doi: Option<String>,
    arxiv_id: Option<String>,
) -> Option<ParsedCitation> {
    // Split on sentence-ending periods (periods followed by space and capital letter or quotes)
    // while ignoring abbreviations like "et al.", "e.g.", "i.e.", "J.", "A.", etc.
    let sentence_breaks = find_sentence_breaks(clean);
    if sentence_breaks.len() < 2 {
        return None;
    }

    let authors_part = clean[..sentence_breaks[0]].trim();
    if authors_part.len() < 3 || authors_part.len() > 300 {
        return None;
    }

    // Authors should not contain common title indicator words
    let authors_lower = authors_part.to_lowercase();
    if authors_lower.starts_with("in ")
        || authors_lower.starts_with("proceedings")
        || authors_lower.starts_with("journal")
        || authors_lower.starts_with("advances in")
    {
        return None;
    }

    let authors = parse_citation_authors(authors_part);
    if authors.is_empty() {
        return None;
    }

    let title_start = sentence_breaks[0] + 1;
    let title_end = sentence_breaks[1];
    let title_part = clean[title_start..title_end]
        .trim()
        .trim_matches(['"', '\'', '“', '”', '‘', '’'])
        .trim();

    if title_part.len() < 3 {
        return None;
    }

    let venue_part = if sentence_breaks.len() >= 2 && title_end < clean.len() {
        clean[title_end + 1..].trim()
    } else {
        ""
    };

    let year = extract_standalone_year(clean);

    let venue = clean_venue_string(venue_part);

    Some(ParsedCitation {
        title: Some(title_part.to_string()),
        authors,
        year,
        venue,
        doi,
        arxiv_id,
    })
}

/// Extracts a 4-digit publication year while ignoring arXiv IDs like `arXiv:1906.00771`.
fn extract_standalone_year(text: &str) -> Option<i32> {
    let without_arxiv = ARXIV_RE.replace_all(text, " ");
    let without_dois = DOI_RE.replace_all(&without_arxiv, " ");
    YEAR_STANDALONE_RE
        .captures_iter(&without_dois)
        .filter_map(|c| c[1].parse::<i32>().ok())
        .find(|y| (1450..=2027).contains(y))
}

/// Finds sentence-ending periods that are not initials or abbreviations.
fn find_sentence_breaks(s: &str) -> Vec<usize> {
    let mut breaks = Vec::new();
    let indices: Vec<(usize, char)> = s.char_indices().collect();
    let len = indices.len();

    let mut i = 0;
    while i < len {
        let (byte_pos, ch) = indices[i];
        if ch == '.' && i + 1 < len && indices[i + 1].1.is_whitespace() {
            // Check if this period is an author initial (e.g. " A. " or " J. ")
            let mut is_initial = false;
            if i > 0 && indices[i - 1].1.is_ascii_uppercase() {
                if i == 1
                    || indices[i - 2].1.is_whitespace()
                    || indices[i - 2].1 == '.'
                    || indices[i - 2].1 == '-'
                {
                    is_initial = true;
                }
            }

            // Check if preceded by known abbreviations: "et al.", "Jr.", "Sr.", "vol.", "no.", "pp.", "eds."
            let prefix = s[..byte_pos].to_lowercase();
            let is_abbrev = prefix.ends_with("et al")
                || prefix.ends_with("jr")
                || prefix.ends_with("sr")
                || prefix.ends_with("vol")
                || prefix.ends_with("no")
                || prefix.ends_with("pp")
                || prefix.ends_with("eds")
                || (prefix.ends_with("ed")
                    && (prefix.len() == 2
                        || prefix[..prefix.len() - 2].ends_with(|c: char| !c.is_alphabetic())));

            // Look ahead for capital letter, quote, or bracket AFTER the whitespace
            let next_char = indices[i + 1..]
                .iter()
                .find(|(_, c)| !c.is_whitespace())
                .map(|(_, c)| *c);
            let is_sentence_start = next_char
                .map(|c| {
                    c.is_uppercase()
                        || c == '"'
                        || c == '“'
                        || c == '\''
                        || c == '‘'
                        || c == '['
                        || c == '('
                })
                .unwrap_or(false);

            if !is_initial && !is_abbrev && is_sentence_start {
                breaks.push(byte_pos);
            }
        }
        i += 1;
    }

    breaks
}

/// Splits a combined Title and Venue string by sentence break or "In:" prefix.
fn split_title_and_venue(s: &str) -> (String, Option<String>) {
    // Check for "In: " or "In "
    if let Some(pos) = s.find(". In: ").or_else(|| s.find(". In ")) {
        let title = s[..pos].trim().trim_end_matches('.').trim().to_string();
        let venue = clean_venue_string(&s[pos + 2..]);
        return (title, venue);
    }

    let breaks = find_sentence_breaks(s);
    if let Some(&first_break) = breaks.first() {
        let title = s[..first_break]
            .trim()
            .trim_end_matches('.')
            .trim()
            .to_string();
        let venue = clean_venue_string(&s[first_break + 1..]);
        (title, venue)
    } else {
        (s.trim().trim_end_matches('.').trim().to_string(), None)
    }
}

/// Cleans a raw venue string: removes leading "In: ", "In ", pages, and year numbers.
fn clean_venue_string(raw: &str) -> Option<String> {
    let mut v = raw
        .trim()
        .trim_start_matches(|c: char| c == '.' || c == ',' || c == ';' || c.is_whitespace())
        .trim();

    if v.starts_with("In: ") {
        v = v[4..].trim();
    } else if v.starts_with("In ") {
        v = v[3..].trim();
    }

    let cleaned = v.trim_end_matches(['.', ',', ';', ':']).trim().to_string();

    if cleaned.is_empty() {
        None
    } else {
        Some(cleaned)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_parse_carion_citation() {
        let raw = "Nicolas Carion, Francisco Massa, Gabriel Synnaeve, Nicolas Usunier, Alexander Kirillov, and Sergey Zagoruyko.   End-to-end object detection with transformers.   In ECCV, 2020.";
        let parsed = parse_citation_string(raw);
        assert_eq!(
            parsed.title.as_deref(),
            Some("End-to-end object detection with transformers")
        );
        assert_eq!(parsed.year, Some(2020));
        assert_eq!(parsed.authors.len(), 6);
        assert_eq!(parsed.authors[0].last_name, "Carion");
        assert_eq!(parsed.authors[0].first_name, "Nicolas");
        assert_eq!(parsed.authors[5].last_name, "Zagoruyko");
        assert!(
            parsed.venue.as_deref().unwrap_or("").contains("ECCV"),
            "Expected venue to contain ECCV, got {:?}",
            parsed.venue
        );
    }

    #[test]
    fn test_parse_latex_bbl_citation() {
        let raw = r"\bibitem[Carion et~al.(2020)Carion, Massa, Synnaeve, Usunier, Kirillov, and Zagoruyko]{carion20-detr}
Nicolas Carion, Francisco Massa, Gabriel Synnaeve, Nicolas Usunier, Alexander
  Kirillov, and Sergey Zagoruyko.
\newblock End-to-end object detection with transformers.
\newblock In \emph{ECCV}, 2020.";

        let parsed = parse_citation_string(raw);
        assert_eq!(
            parsed.title.as_deref(),
            Some("End-to-end object detection with transformers")
        );
        assert_eq!(parsed.year, Some(2020));
        assert_eq!(parsed.authors.len(), 6);
        assert_eq!(parsed.authors[0].last_name, "Carion");
        assert!(
            parsed.venue.as_deref().unwrap_or("").contains("ECCV"),
            "Expected venue to contain ECCV, got {:?}",
            parsed.venue
        );
    }

    #[test]
    fn test_parse_author_year_citation() {
        let raw = "Bellman RE & Dreyfus SE (2015) Applied dynamic programming (Vol. 2050). Princeton university press";
        let parsed = parse_citation_string(raw);
        assert_eq!(
            parsed.title.as_deref(),
            Some("Applied dynamic programming (Vol. 2050)")
        );
        assert_eq!(parsed.year, Some(2015));
        assert_eq!(parsed.authors.len(), 2);
        assert_eq!(parsed.authors[0].last_name, "Bellman");
        assert_eq!(parsed.authors[1].last_name, "Dreyfus");
        assert_eq!(parsed.venue.as_deref(), Some("Princeton university press"));
    }

    #[test]
    fn test_parse_springer_colon_citation() {
        let raw = "Akcay, S., Atapour-Abarghouei, A., Breckon, T.P.: Ganomaly: Semi-supervised anomaly detection via adversarial training. In: Asia Conference on Computer Vision. pp. 622--637. Springer, 2018.";
        let parsed = parse_citation_string(raw);
        assert_eq!(
            parsed.title.as_deref(),
            Some("Ganomaly: Semi-supervised anomaly detection via adversarial training")
        );
        assert_eq!(parsed.year, Some(2018));
        assert_eq!(parsed.authors.len(), 3);
        assert_eq!(parsed.authors[0].last_name, "Akcay");
        assert!(
            parsed
                .venue
                .as_deref()
                .unwrap_or("")
                .contains("Asia Conference on Computer Vision"),
            "Expected Asia Conference, got {:?}",
            parsed.venue
        );
    }

    #[test]
    fn test_clean_latex_preserves_url_and_cleans_accents() {
        let raw = r"A modular library. \url{https://github.com/facebookresearch/xformers}, 2022.";
        assert_eq!(
            clean_latex_citation_text(raw),
            "A modular library. https://github.com/facebookresearch/xformers, 2022."
        );

        let cite_raw = r"See \cite{vaswani2017} for details.";
        assert_eq!(
            clean_latex_citation_text(cite_raw),
            "See vaswani2017 for details."
        );

        let accents = r#"Jos\'e, M\"uller, \v{s}kola, \c{c}a, \u a, \H{o}"#;
        assert_eq!(
            clean_latex_citation_text(accents),
            "Jose, Muller, skola, ca, a, o"
        );
    }

    #[test]
    fn test_extract_year_ignores_arxiv_id_prefix() {
        let raw = r"\bibitem[Blumenfeld et~al.(2019)]{blumenfeld2019mean}
Yaniv Blumenfeld, Dar Gilboa, and Daniel Soudry.
\newblock A mean field theory of quantized deep networks: The quantization-depth trade-off.
\newblock {\em arXiv preprint arXiv:1906.00771}, 2019.";
        let parsed = parse_citation_string(raw);
        assert_eq!(parsed.arxiv_id.as_deref(), Some("1906.00771"));
        assert_eq!(parsed.year, Some(2019));
    }

    #[test]
    fn test_extract_doi_handles_latex_doi_macro_and_newblock() {
        let raw = r"Akcay, S., Atapour-Abarghouei, A., Breckon, T.P.: Ganomaly: Semi-supervised anomaly detection via adversarial training. In: ACCV, 2018. \newblock \doi10.1007/978-3-030-20893-6_39";
        let parsed = parse_citation_string(raw);
        assert_eq!(parsed.doi.as_deref(), Some("10.1007/978-3-030-20893-6_39"));
        assert_eq!(
            parsed.title.as_deref(),
            Some("Ganomaly: Semi-supervised anomaly detection via adversarial training")
        );
        assert_eq!(parsed.year, Some(2018));

        assert_eq!(
            extract_doi(r"See \doi{10.1000/abc.123}."),
            Some("10.1000/abc.123".to_string())
        );
        assert_eq!(
            extract_arxiv_id("See arXiv:hep-th/9901001v2 for proof."),
            Some("hep-th/9901001v2".to_string())
        );
        assert_eq!(
            extract_standalone_year("Applied Dynamic Programming, volume 2050. Princeton, 1962."),
            Some(1962)
        );
    }
}
