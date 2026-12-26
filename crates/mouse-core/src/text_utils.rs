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

/// Lowercases `s` and folds common Latin diacritics (e.g. `ö` -> `o`, `è` -> `e`, `ß` -> `ss`)
/// so OCR text without accents matches canonical API metadata.
pub fn fold_diacritics_lowercase(s: &str) -> String {
    let mut out = String::with_capacity(s.len());
    for ch in s.chars().flat_map(|c| c.to_lowercase()) {
        match ch {
            'à' | 'á' | 'â' | 'ã' | 'ä' | 'å' | 'ā' | 'ă' | 'ą' => out.push('a'),
            'æ' => out.push_str("ae"),
            'ç' | 'ć' | 'ĉ' | 'ċ' | 'č' => out.push('c'),
            'ď' | 'đ' => out.push('d'),
            'è' | 'é' | 'ê' | 'ë' | 'ē' | 'ĕ' | 'ė' | 'ę' | 'ě' => out.push('e'),
            'ĝ' | 'ğ' | 'ġ' | 'ģ' => out.push('g'),
            'ĥ' | 'ħ' => out.push('h'),
            'ì' | 'í' | 'î' | 'ï' | 'ĩ' | 'ī' | 'ĭ' | 'į' | 'ı' => out.push('i'),
            'ĵ' => out.push('j'),
            'ķ' => out.push('k'),
            'ĺ' | 'ļ' | 'ľ' | 'ŀ' | 'ł' => out.push('l'),
            'ñ' | 'ń' | 'ņ' | 'ň' => out.push('n'),
            'ò' | 'ó' | 'ô' | 'õ' | 'ö' | 'ø' | 'ō' | 'ŏ' | 'ő' => out.push('o'),
            'œ' => out.push_str("oe"),
            'ŕ' | 'ŗ' | 'ř' => out.push('r'),
            'ś' | 'ŝ' | 'ş' | 'š' => out.push('s'),
            'ß' => out.push_str("ss"),
            'ţ' | 'ť' | 'ŧ' => out.push('t'),
            'ù' | 'ú' | 'û' | 'ü' | 'ũ' | 'ū' | 'ŭ' | 'ů' | 'ű' | 'ų' => out.push('u'),
            'ŵ' => out.push('w'),
            'ý' | 'ÿ' | 'ŷ' => out.push('y'),
            'ź' | 'ż' | 'ž' => out.push('z'),
            // Skip combining diacritical marks (e.g. from decomposed NFD text)
            '\u{0300}'..='\u{036F}' => {}
            other => out.push(other),
        }
    }
    out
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

/// Checks whether an author surname string is plausible (not font-encoding punctuation garbage,
/// control characters, mathematical equations, or sentence clauses).
pub fn is_plausible_author_name(s: &str) -> bool {
    let trimmed = s.trim();
    if trimmed.is_empty() || contains_unprintable_or_control(trimmed) {
        return false;
    }
    // Reject sentence-ending punctuation or clause delimiters in surnames
    if trimmed.contains([
        ';', '?', '!', ':', '"', '(', ')', '[', ']', '{', '}', '→', '=', '+', '$', '<', '>', '/',
        '\\',
    ]) {
        return false;
    }
    // A surname must not contain a period unless it is a recognized generational suffix/abbrev (e.g. "Jr.", "Sr.", "St.")
    if trimmed.contains('.')
        && !trimmed.ends_with("Jr.")
        && !trimmed.ends_with("Sr.")
        && !trimmed.starts_with("St.")
    {
        return false;
    }
    // Surnames in academic literature must contain at least one uppercase letter
    // (e.g. "Smith", "Tsvankin", "da Costa Filho", "van der Werff")
    if !trimmed.chars().any(|c| c.is_uppercase()) {
        return false;
    }
    // Surnames in academic literature have at most 3 words (e.g. "da Costa Filho", "van der Werff")
    let words: Vec<&str> = trimmed.split_whitespace().collect();
    if words.is_empty() || words.len() > 3 {
        return false;
    }
    // Reject if any word contains digits
    if words.iter().any(|w| w.chars().any(|c| c.is_ascii_digit())) {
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
    (alphas as f64) / (non_ws as f64) >= 0.70
}

/// Checks whether an author given/first name string is plausible.
pub fn is_plausible_first_name(s: &str) -> bool {
    let trimmed = s.trim();
    if trimmed.is_empty() {
        return true;
    }
    // A non-empty given name must contain at least one uppercase letter or initial
    if !trimmed.chars().any(|c| c.is_uppercase()) {
        return false;
    }
    if contains_unprintable_or_control(trimmed) {
        return false;
    }
    // Reject clause delimiters and math symbols
    if trimmed.contains([
        ';', '?', '!', ':', '"', '(', ')', '[', ']', '{', '}', '→', '=', '+', '$', '<', '>', '/',
        '\\',
    ]) {
        return false;
    }
    // Given names can have initials ending in '.' (e.g. "A." or "Wm."),
    // but a period after a word of length > 2 (e.g. "methods.", "valid.") is sentence punctuation!
    for word in trimmed.split_whitespace() {
        if let Some(stem) = word.strip_suffix('.') {
            if stem.len() > 2 {
                return false;
            }
        }
    }
    // Given names have at most 4 words (e.g. "Carlos Alberto da Costa")
    let words: Vec<&str> = trimmed.split_whitespace().collect();
    if words.len() > 4 {
        return false;
    }
    // Reject if any word contains digits
    if words.iter().any(|w| w.chars().any(|c| c.is_ascii_digit())) {
        return false;
    }
    let alphas = trimmed.chars().filter(|c| c.is_alphabetic()).count();
    let non_ws = trimmed.chars().filter(|c| !c.is_whitespace()).count();
    if non_ws > 0 && (alphas as f64) / (non_ws as f64) < 0.60 {
        return false;
    }
    true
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

    let cleaned = without_paren
        .replace(['*', '∗', '†', '‡', '♯', '§', '¶', '¹', '²', '³', '⁴'], "")
        .split_whitespace()
        .collect::<Vec<_>>()
        .join(" ")
        .trim_matches(|c: char| c.is_whitespace() || c == ',' || c == ';')
        .to_string();

    normalize_all_caps_author(&cleaned)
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

/// Tokens parsed from a formatted title string for rich UI presentation.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum TitleToken {
    Text(String),
    Italic(String),
    Bold(String),
    Superscript(String),
    Subscript(String),
}

/// Strips bare trailing footnote markers (e.g. `*`, `∗`, `†`, `‡`, `§`, `#`) from the end of a title.
/// Mid-title symbols (e.g. in formulas like `C*`) are preserved.
pub fn strip_trailing_title_footnote(s: &str) -> &str {
    s.trim_end()
        .trim_end_matches(['*', '∗', '†', '‡', '§', '#'])
        .trim_end()
}

fn is_roman_numeral(word: &str) -> bool {
    matches!(
        word,
        "I" | "II" | "III" | "IV" | "V" | "VI" | "VII" | "VIII" | "IX" | "X" | "XI" | "XII"
    )
}

fn title_case_author_word(word: &str) -> String {
    // Never alter dotted initials (e.g. "A.P.E.", "J.P.M.", "G.J.A.")
    if word.contains('.') {
        return word.to_string();
    }
    let alpha_count = word.chars().filter(|c| c.is_alphabetic()).count();
    if alpha_count < 3
        || !word
            .chars()
            .filter(|c| c.is_alphabetic())
            .all(|c| c.is_uppercase())
    {
        return word.to_string();
    }
    let clean_alpha: String = word.chars().filter(|c| c.is_alphabetic()).collect();
    if is_roman_numeral(&clean_alpha) {
        return word.to_string();
    }
    let mut out = String::with_capacity(word.len());
    let mut capitalize_next = true;
    for ch in word.chars() {
        if ch.is_alphabetic() {
            if capitalize_next {
                out.extend(ch.to_uppercase());
                capitalize_next = false;
            } else {
                out.extend(ch.to_lowercase());
            }
        } else {
            out.push(ch);
            if ch == '-' || ch == '\'' || ch == '’' {
                capitalize_next = true;
            }
        }
    }
    out
}

/// Normalizes ALL-CAPS words in an author name token (e.g. `LANDA` -> `Landa`,
/// `SHTIVELMAN` -> `Shtivelman`, `O'BRIEN` -> `O'Brien`) while preserving initials,
/// 2-letter abbreviations, Roman numerals, and mixed-case names (`McDonald`, `da Costa Filho`).
pub fn normalize_all_caps_author(s: &str) -> String {
    let has_all_caps_word = s.split_whitespace().any(|w| {
        let alphas: Vec<char> = w.chars().filter(|c| c.is_alphabetic()).collect();
        alphas.len() >= 3 && alphas.iter().all(|c| c.is_uppercase())
    });
    if !has_all_caps_word {
        return s.to_string();
    }
    s.split_whitespace()
        .map(title_case_author_word)
        .collect::<Vec<_>>()
        .join(" ")
}

/// Normalizes an ALL-CAPS paper title into sentence case while preserving:
/// - Capitalization at the start of the title and after `: `, `. `, `? `, `! `
/// - HTML tags verbatim (and single-letter italic/math variables like `<i>P</i>`)
/// - Letters attached to digits (e.g. `2D`, `3D`, `2-D`, `3-D`)
/// - Roman numerals following `Part ` (e.g. `Part I`, `Part II`)
///
/// Mixed-case titles, single-word titles, and very short titles (< 10 letters) are returned unchanged.
pub fn normalize_all_caps_title(s: &str) -> String {
    let mut alpha_count = 0usize;
    let mut has_lower = false;
    let mut in_tag = false;
    let mut word_count = 0usize;
    let mut in_word = false;

    for ch in s.chars() {
        if ch == '<' {
            in_tag = true;
            continue;
        }
        if in_tag {
            if ch == '>' {
                in_tag = false;
            }
            continue;
        }
        if ch.is_whitespace() {
            in_word = false;
        } else if !in_word {
            in_word = true;
            word_count += 1;
        }
        if ch.is_alphabetic() {
            alpha_count += 1;
            if ch.is_lowercase() {
                has_lower = true;
                break;
            }
        }
    }

    if has_lower || alpha_count < 10 || word_count < 2 {
        return s.to_string();
    }

    // Walk segments: HTML tags kept verbatim; text segments lowercased to sentence case.
    let mut out = String::with_capacity(s.len());
    let mut capitalize_next = true;
    let mut prev_was_part = false;
    let mut prev_was_digit_or_digit_dash = false;
    let chars: Vec<char> = s.chars().collect();
    let mut i = 0;

    while i < chars.len() {
        if chars[i] == '<' {
            let start = i;
            while i < chars.len() && chars[i] != '>' {
                i += 1;
            }
            if i < chars.len() {
                i += 1;
            }
            let tag: String = chars[start..i].iter().collect();
            out.push_str(&tag);
            continue;
        }

        if chars[i].is_whitespace() {
            out.push(chars[i]);
            i += 1;
            continue;
        }

        // Collect a contiguous non-whitespace, non-tag run (a word with attached punctuation)
        let start = i;
        while i < chars.len() && !chars[i].is_whitespace() && chars[i] != '<' {
            i += 1;
        }
        let token: String = chars[start..i].iter().collect();
        let trimmed_alpha: String = token.trim_matches(|c: char| !c.is_alphabetic()).to_string();

        let keep_roman = prev_was_part && is_roman_numeral(&trimmed_alpha);
        let word_has_digit = token.chars().any(|c| c.is_ascii_digit());
        let mut saw_alpha = false;

        for ch in token.chars() {
            if ch.is_alphabetic() {
                saw_alpha = true;
                if capitalize_next || keep_roman || word_has_digit || prev_was_digit_or_digit_dash {
                    out.extend(ch.to_uppercase());
                    if !keep_roman && !word_has_digit {
                        capitalize_next = false;
                    }
                } else {
                    out.extend(ch.to_lowercase());
                }
                prev_was_digit_or_digit_dash = false;
            } else {
                out.push(ch);
                if matches!(ch, '.' | ':' | '?' | '!') {
                    capitalize_next = true;
                }
                prev_was_digit_or_digit_dash = ch.is_ascii_digit();
            }
        }

        if (keep_roman || (word_has_digit && saw_alpha)) && !token.ends_with(['.', ':', '?', '!']) {
            capitalize_next = false;
        }
        prev_was_part = trimmed_alpha.eq_ignore_ascii_case("PART");
    }

    out
}

/// Normalizes and cleans HTML formatting in a paper title:
/// - Unescapes HTML entities
/// - Strips unprintable control characters
/// - Normalizes formula tags: `<formula><tex>(.*?)</tex></formula>` -> `$1`
/// - Strips end-of-title or punctuation-adjacent footnote markers (e.g. `<sup>1</sup>`)
/// - Normalizes spacing around inline formatting tags (e.g. `<i>P</i> -wave` -> `<i>P</i>-wave`, `<i>C</i> <sup>2</sup>` -> `<i>C</i><sup>2</sup>`)
/// - Collapses redundant whitespace
pub fn clean_title_html(s: &str) -> String {
    let unescaped = unescape_html(s);
    let stripped_ctrl = strip_control_and_unprintable(&unescaped);

    static FORMULA_RE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(r"(?i)<\s*formula\b[^>]*>\s*<\s*tex\b[^>]*>(.*?)</\s*tex\s*>\s*</\s*formula\s*>")
            .unwrap()
    });

    let with_formula = FORMULA_RE.replace_all(&stripped_ctrl, "$1");

    // Remove footnote markers in superscript:
    // 1. Footnote symbols (*, †, ‡, §, #) anywhere in <sup>...</sup>
    static FOOTNOTE_SYMBOL_RE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(r"(?i)<\s*sup[^>]*>\s*(?:\*|†|‡|§|#)\s*<\s*/\s*sup\s*>").unwrap()
    });

    // 2. Footnote digits (e.g. <sup>1</sup>) attached to multi-letter words or Part I
    static FOOTNOTE_WORD_RE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(
            r"(?i)(\b[A-Za-z]{3,}|\bPart\s+[IVXLCDM\d]+)<\s*sup[^>]*>\s*\d+\s*<\s*/\s*sup\s*>",
        )
        .unwrap()
    });

    // 3. Footnote digits at end of title or before colon/semicolon
    static FOOTNOTE_END_RE: LazyLock<Regex> =
        LazyLock::new(|| Regex::new(r"(?i)<\s*sup[^>]*>\s*\d+\s*<\s*/\s*sup\s*>\s*$").unwrap());
    static FOOTNOTE_COLON_RE: LazyLock<Regex> =
        LazyLock::new(|| Regex::new(r"(?i)<\s*sup[^>]*>\s*\d+\s*<\s*/\s*sup\s*(?::|;)").unwrap());

    let without_sym = FOOTNOTE_SYMBOL_RE.replace_all(&with_formula, "");
    let without_fn_word = FOOTNOTE_WORD_RE.replace_all(&without_sym, "$1");
    let without_fn_end = FOOTNOTE_END_RE.replace_all(&without_fn_word, "");
    let without_fn = FOOTNOTE_COLON_RE.replace_all(&without_fn_end, ":");

    // Remove space between closing tag and hyphen/dash/punctuation:
    // e.g. `<i>P</i> -wave` -> `<i>P</i>-wave`
    static TAG_SPACE_HYPHEN_RE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(r"(?i)(<\s*/\s*(?:i|em|b|strong|sup|sub)\s*>)\s+([-\u2013\u2014])").unwrap()
    });
    let fixed_hyphen = TAG_SPACE_HYPHEN_RE.replace_all(&without_fn, "$1$2");

    // Remove space between tag and superscript tag:
    // e.g. `<i>C</i> <sup>2</sup>` -> `<i>C</i><sup>2</sup>`
    static TAG_SPACE_SUP_RE: LazyLock<Regex> =
        LazyLock::new(|| Regex::new(r"(?i)(<\s*/\s*(?:i|em|b|strong)\s*>)\s+(<\s*sup\b)").unwrap());
    let fixed_sup = TAG_SPACE_SUP_RE.replace_all(&fixed_hyphen, "$1$2");

    // Remove inner boundary whitespace: `<i> P </i>` -> `<i>P</i>`
    static INNER_OPEN_WS_RE: LazyLock<Regex> =
        LazyLock::new(|| Regex::new(r"(?i)(<\s*(?:i|em|b|strong|sup|sub)\s*>)\s+").unwrap());
    static INNER_CLOSE_WS_RE: LazyLock<Regex> =
        LazyLock::new(|| Regex::new(r"(?i)\s+(<\s*/\s*(?:i|em|b|strong|sup|sub)\s*>)").unwrap());
    let fixed_inner_open = INNER_OPEN_WS_RE.replace_all(&fixed_sup, "$1");
    let fixed_inner = INNER_CLOSE_WS_RE.replace_all(&fixed_inner_open, "$1");

    // Collapse multiple whitespace and strip bare trailing footnote markers
    let collapsed = fixed_inner.split_whitespace().collect::<Vec<_>>().join(" ");
    strip_trailing_title_footnote(&collapsed).to_string()
}

/// Strips all HTML/XML tags from a title string, returning clean plain text.
/// Footnote markers in superscripts (like `<sup>1</sup>`) are stripped completely,
/// and spaces before hyphens (`P -wave` -> `P-wave`) are normalized.
pub fn strip_html_tags(s: &str) -> String {
    let cleaned = clean_title_html(s);
    if !cleaned.contains('<') {
        return cleaned;
    }

    static ALL_TAGS_RE: LazyLock<Regex> = LazyLock::new(|| Regex::new(r"<[^>]+>").unwrap());
    let stripped = ALL_TAGS_RE.replace_all(&cleaned, "");

    // Fix remaining space before hyphen if single-letter variable was stripped,
    // e.g. `P -wave` -> `P-wave`
    static LETTER_SPACE_HYPHEN_RE: LazyLock<Regex> =
        LazyLock::new(|| Regex::new(r"(?:\b([A-Za-z]))\s+([-\u2013\u2014])").unwrap());
    let fixed = LETTER_SPACE_HYPHEN_RE.replace_all(&stripped, "$1$2");

    fixed.split_whitespace().collect::<Vec<_>>().join(" ")
}

/// Converts HTML formatting tags in a title into clean, valid LaTeX/BibTeX commands:
/// - `<i>...</i>` / `<em>...</em>` -> `\textit{...}`
/// - `<b>...</b>` / `<strong>...</strong>` -> `\textbf{...}`
/// - `<sup>...</sup>` -> `\textsuperscript{...}`
/// - `<sub>...</sub>` -> `\textsubscript{...}`
/// - Literal `&` -> `\&`
/// - Strips publisher footnote markers and unsupported HTML tags
pub fn html_to_bibtex(s: &str) -> String {
    let cleaned = clean_title_html(s);

    static ITALIC_RE: LazyLock<Regex> =
        LazyLock::new(|| Regex::new(r"(?i)<\s*(?:i|em)\s*>(.*?)</\s*(?:i|em)\s*>").unwrap());
    static BOLD_RE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(r"(?i)<\s*(?:b|strong)\s*>(.*?)</\s*(?:b|strong)\s*>").unwrap()
    });
    static SUP_RE: LazyLock<Regex> =
        LazyLock::new(|| Regex::new(r"(?i)<\s*sup\s*>(.*?)</\s*sup\s*>").unwrap());
    static SUB_RE: LazyLock<Regex> =
        LazyLock::new(|| Regex::new(r"(?i)<\s*sub\s*>(.*?)</\s*sub\s*>").unwrap());
    static REMAINING_TAGS_RE: LazyLock<Regex> = LazyLock::new(|| Regex::new(r"<[^>]+>").unwrap());

    let with_italic = ITALIC_RE.replace_all(&cleaned, r"\textit{$1}");
    let with_bold = BOLD_RE.replace_all(&with_italic, r"\textbf{$1}");
    let with_sup = SUP_RE.replace_all(&with_bold, r"\textsuperscript{$1}");
    let with_sub = SUB_RE.replace_all(&with_sup, r"\textsubscript{$1}");
    let stripped = REMAINING_TAGS_RE.replace_all(&with_sub, "");

    // Escape unescaped ampersands for BibTeX/LaTeX
    let mut escaped_amp = String::with_capacity(stripped.len() + 10);
    let mut prev = ' ';
    for ch in stripped.chars() {
        if ch == '&' && prev != '\\' {
            escaped_amp.push_str(r"\&");
        } else {
            escaped_amp.push(ch);
        }
        prev = ch;
    }

    escaped_amp.split_whitespace().collect::<Vec<_>>().join(" ")
}

/// Parses a title string into structured tokens (`TitleToken`) for rich formatting in UI frontends.
/// Supported tags (`<i>`, `<em>`, `<b>`, `<strong>`, `<sup>`, `<sub>`) are parsed into their respective
/// tokens, while plain text runs and unsupported tags are converted to `TitleToken::Text`.
pub fn parse_title_tokens(title: &str) -> Vec<TitleToken> {
    let cleaned = clean_title_html(title);
    if !cleaned.contains('<') {
        return vec![TitleToken::Text(cleaned)];
    }

    static INLINE_TAG_RE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(r"(?i)<\s*(?:i|em)\s*>(.*?)</\s*(?:i|em)\s*>|<\s*(?:b|strong)\s*>(.*?)</\s*(?:b|strong)\s*>|<\s*sup\s*>(.*?)</\s*sup\s*>|<\s*sub\s*>(.*?)</\s*sub\s*>").unwrap()
    });
    static STRIP_TAGS_RE: LazyLock<Regex> = LazyLock::new(|| Regex::new(r"<[^>]+>").unwrap());

    let mut tokens = Vec::new();
    let mut last_idx = 0;

    for caps in INLINE_TAG_RE.captures_iter(&cleaned) {
        let whole_match = caps.get(0).unwrap();
        if whole_match.start() > last_idx {
            let text_slice = &cleaned[last_idx..whole_match.start()];
            let plain_slice = STRIP_TAGS_RE.replace_all(text_slice, "");
            if !plain_slice.is_empty() {
                tokens.push(TitleToken::Text(plain_slice.to_string()));
            }
        }

        if let Some(inner) = caps.get(1) {
            let inner_plain = STRIP_TAGS_RE.replace_all(inner.as_str(), "").to_string();
            tokens.push(TitleToken::Italic(inner_plain));
        } else if let Some(inner) = caps.get(2) {
            let inner_plain = STRIP_TAGS_RE.replace_all(inner.as_str(), "").to_string();
            tokens.push(TitleToken::Bold(inner_plain));
        } else if let Some(inner) = caps.get(3) {
            let inner_plain = STRIP_TAGS_RE.replace_all(inner.as_str(), "").to_string();
            tokens.push(TitleToken::Superscript(inner_plain));
        } else if let Some(inner) = caps.get(4) {
            let inner_plain = STRIP_TAGS_RE.replace_all(inner.as_str(), "").to_string();
            tokens.push(TitleToken::Subscript(inner_plain));
        }

        last_idx = whole_match.end();
    }

    if last_idx < cleaned.len() {
        let text_slice = &cleaned[last_idx..];
        let plain_slice = STRIP_TAGS_RE.replace_all(text_slice, "");
        if !plain_slice.is_empty() {
            tokens.push(TitleToken::Text(plain_slice.to_string()));
        }
    }

    if tokens.is_empty() {
        vec![TitleToken::Text(strip_html_tags(title))]
    } else {
        tokens
    }
}

#[cfg(test)]
mod tests;
