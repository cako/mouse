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

/// Cleans an author name token (e.g. `first_name` or `last_name`), stripping
/// speaker asterisks `*`, footnote markers `†`, `‡`, unescaping HTML entities,
/// and collapsing whitespace.
pub fn clean_author_token(s: &str) -> String {
    let unescaped = unescape_html(s);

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
    let unescaped = unescape_html(s);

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
        assert_eq!(clean_author_raw_str("Wang*, Ping"), "Wang, Ping");
        assert_eq!(clean_author_raw_str("Ping Wang *"), "Ping Wang");
    }
}
