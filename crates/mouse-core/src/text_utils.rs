use regex::Regex;
use std::sync::LazyLock;

/// Unescapes HTML entities like `&amp;`, `&lt;`, `&gt;`, `&quot;`, `&#39;`,
/// numeric entities (decimal and hex), and unclosed `&amp `.
pub fn unescape_html(s: &str) -> String {
    if !s.contains('&') {
        return s.to_string();
    }

    let mut res = s.to_string();

    // Repeated pass in case of double-escaping like `&amp;amp;`
    for _ in 0..2 {
        if !res.contains('&') {
            break;
        }

        res = res
            .replace("&amp;", "&")
            .replace("&amp ", "& ")
            .replace("&lt;", "<")
            .replace("&gt;", ">")
            .replace("&quot;", "\"")
            .replace("&apos;", "'")
            .replace("&#39;", "'")
            .replace("&#34;", "\"")
            .replace("&#38;", "&")
            .replace("&#60;", "<")
            .replace("&#62;", ">")
            .replace("&nbsp;", " ")
            .replace("&ndash;", "–")
            .replace("&mdash;", "—")
            .replace("&eacute;", "é")
            .replace("&Eacute;", "É")
            .replace("&egrave;", "è")
            .replace("&Egrave;", "È")
            .replace("&agrave;", "à")
            .replace("&aacute;", "á")
            .replace("&uuml;", "ü")
            .replace("&Uuml;", "Ü")
            .replace("&ouml;", "ö")
            .replace("&Ouml;", "Ö")
            .replace("&auml;", "ä")
            .replace("&Auml;", "Ä")
            .replace("&ccedil;", "ç")
            .replace("&Ccedil;", "Ç")
            .replace("&ntilde;", "ñ")
            .replace("&Ntilde;", "Ñ");

        // Handle numeric entities: &#123; or &#x1f;
        static NUMERIC_ENTITY_RE: LazyLock<Regex> =
            LazyLock::new(|| Regex::new(r"&#(?:x([0-9a-fA-F]+)|([0-9]+));").unwrap());

        if res.contains("&#") {
            res = NUMERIC_ENTITY_RE
                .replace_all(&res, |caps: &regex::Captures| {
                    if let Some(hex_match) = caps.get(1) {
                        if let Ok(code) = u32::from_str_radix(hex_match.as_str(), 16) {
                            if let Some(ch) = char::from_u32(code) {
                                return ch.to_string();
                            }
                        }
                    } else if let Some(dec_match) = caps.get(2) {
                        if let Ok(code) = dec_match.as_str().parse::<u32>() {
                            if let Some(ch) = char::from_u32(code) {
                                return ch.to_string();
                            }
                        }
                    }
                    caps[0].to_string()
                })
                .to_string();
        }
    }

    res
}

/// Returns true if the string contains ASCII control characters (other than tab/newline/carriage return),
/// Unicode replacement character (\u{FFFD}), Private Use Area codepoints, or replacement glyph boxes.
pub fn contains_unprintable_or_control(s: &str) -> bool {
    s.chars().any(|ch| {
        (ch.is_control() && ch != '\t' && ch != '\n' && ch != '\r')
            || ch == '\u{FFFD}'
            || ('\u{E000}'..='\u{F8FF}').contains(&ch)
            || ('\u{F0000}'..='\u{FFFFD}').contains(&ch)
            || ('\u{100000}'..='\u{10FFFD}').contains(&ch)
            || matches!(ch, '▯' | '□' | '■' | '▮')
    })
}

/// Strips unprintable control characters, PUA codepoints, and replacement characters.
pub fn strip_control_and_unprintable(s: &str) -> String {
    s.chars()
        .filter(|&ch| {
            (!ch.is_control() || ch == '\t' || ch == '\n' || ch == '\r')
                && ch != '\u{FFFD}'
                && !('\u{E000}'..='\u{F8FF}').contains(&ch)
                && !('\u{F0000}'..='\u{FFFFD}').contains(&ch)
                && !('\u{100000}'..='\u{10FFFD}').contains(&ch)
                && !matches!(ch, '▯' | '□' | '■' | '▮')
        })
        .collect()
}

/// Checks whether a candidate string is plausible as a real title:
/// Must not contain unprintable/control characters, must have at least 4 characters,
/// must have at least 3 alphanumeric characters, and at least 50% of non-whitespace
/// characters must be alphanumeric.
pub fn is_plausible_title(s: &str) -> bool {
    let trimmed = s.trim();
    if trimmed.len() < 4 || contains_unprintable_or_control(trimmed) {
        return false;
    }
    let non_ws = trimmed.chars().filter(|c| !c.is_whitespace()).count();
    if non_ws == 0 {
        return false;
    }
    let alphas = trimmed.chars().filter(|c| c.is_alphanumeric()).count();
    if alphas < 3 {
        return false;
    }
    (alphas as f64) / (non_ws as f64) >= 0.50
}

/// Checks whether an author name string is plausible (not font-encoding punctuation garbage or control characters).
pub fn is_plausible_author_name(s: &str) -> bool {
    let trimmed = s.trim();
    if trimmed.is_empty() || contains_unprintable_or_control(trimmed) {
        return false;
    }
    let alphas = trimmed.chars().filter(|c| c.is_alphabetic()).count();
    if alphas < 2 {
        return false;
    }
    let non_ws = trimmed.chars().filter(|c| !c.is_whitespace()).count();
    if non_ws == 0 {
        return false;
    }
    // Reject strings dominated by symbols/punctuation
    (alphas as f64) / (non_ws as f64) >= 0.55
}

/// Cleans an author name token (e.g. `first_name` or `last_name`), stripping
/// speaker asterisks `*`, footnote markers `†`, `‡`, unescaping HTML entities,
/// unprintable control characters, and collapsing whitespace.
pub fn clean_author_token(s: &str) -> String {
    let stripped = strip_control_and_unprintable(s);
    let unescaped = unescape_html(&stripped);

    static SPEAKER_PAREN_RE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(r"(?i)\s*\(\s*(?:speaker|presenter|\*|∗|†|‡|♯|§|\d+)\s*\)").unwrap()
    });

    let without_paren = SPEAKER_PAREN_RE.replace_all(&unescaped, "");

    without_paren
        .replace(['*', '∗', '†', '‡', '♯', '§', '¶', '¹', '²', '³', '⁴'], "")
        .split_whitespace()
        .collect::<Vec<_>>()
        .join(" ")
        .trim_matches(|c: char| c.is_whitespace() || c == ',' || c == ';')
        .to_string()
}

/// Cleans a full author raw string before splitting into First/Last names,
/// stripping presentation/footnote markers while preserving structural commas.
pub fn clean_author_raw_str(s: &str) -> String {
    let stripped = strip_control_and_unprintable(s);
    let unescaped = unescape_html(&stripped);

    static SPEAKER_PAREN_RE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(r"(?i)\s*\(\s*(?:speaker|presenter|\*|∗|†|‡|♯|§|\d+)\s*\)").unwrap()
    });

    let without_paren = SPEAKER_PAREN_RE.replace_all(&unescaped, "");

    without_paren
        .replace(['*', '∗', '†', '‡', '♯', '§', '¶', '¹', '²', '³', '⁴'], "")
        .split_whitespace()
        .collect::<Vec<_>>()
        .join(" ")
        .trim_matches(|c: char| c.is_whitespace() || c == ';')
        .to_string()
}

/// Safely truncates a string to at most `max_bytes` without slicing inside a multi-byte UTF-8 character boundary.
pub fn safe_truncate_str(s: &str, max_bytes: usize) -> &str {
    if s.len() <= max_bytes {
        return s;
    }
    let mut end = max_bytes;
    while end > 0 && !s.is_char_boundary(end) {
        end -= 1;
    }
    &s[..end]
}

#[cfg(test)]
mod tests {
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
}
