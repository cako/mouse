/// 64-bit SimHash and Hamming distance engine for academic paper deduplication
/// and citation graph resolution.
///
/// Deterministic, fast (microseconds per document), and resilient to small typos,
/// punctuation differences, and varying citation formats.

/// Computes a 64-bit SimHash fingerprint for an academic paper or citation reference.
pub fn compute_paper_simhash(
    title: &str,
    first_author_last: Option<&str>,
    year: Option<i32>,
) -> u64 {
    let mut v = [0i32; 64];

    // 1. Process title tokens
    let clean_title = title.to_lowercase();
    let words: Vec<&str> = clean_title
        .split(|c: char| !c.is_alphanumeric())
        .filter(|w| !w.is_empty() && !is_stopword(w))
        .collect();

    for word in &words {
        let h = fnv1a_64(word.as_bytes());
        let weight = if word.len() > 5 { 2 } else { 1 };
        update_simhash_vector(&mut v, h, weight);
    }

    // 2. Also hash character 3-grams of the title to catch minor spelling variations
    let chars: Vec<char> = clean_title
        .chars()
        .filter(|c| c.is_alphanumeric())
        .collect();
    if chars.len() >= 3 {
        for window in chars.windows(3) {
            let s: String = window.iter().collect();
            let h = fnv1a_64(s.as_bytes());
            update_simhash_vector(&mut v, h, 1);
        }
    }

    // 3. Process first author surname with higher weight
    if let Some(author) = first_author_last {
        let clean_author = author.to_lowercase();
        let author_token = clean_author.trim();
        if !author_token.is_empty() {
            let h = fnv1a_64(author_token.as_bytes());
            update_simhash_vector(&mut v, h, 3);
        }
    }

    // 4. Process publication year
    if let Some(y) = year {
        let year_str = y.to_string();
        let h = fnv1a_64(year_str.as_bytes());
        update_simhash_vector(&mut v, h, 2);
    }

    // Convert vector to 64-bit integer
    let mut fingerprint = 0u64;
    for i in 0..64 {
        if v[i] > 0 {
            fingerprint |= 1u64 << i;
        }
    }

    fingerprint
}

/// Computes a 64-bit SimHash fingerprint for an academic venue title or abbreviation.
pub fn compute_venue_simhash(name: &str) -> u64 {
    let mut v = [0i32; 64];
    let clean = name.to_lowercase();
    let words: Vec<&str> = clean
        .split(|c: char| !c.is_alphanumeric())
        .filter(|w| !w.is_empty() && !is_stopword(w))
        .collect();

    for word in &words {
        let h = fnv1a_64(word.as_bytes());
        let weight = if word.len() > 5 { 2 } else { 1 };
        update_simhash_vector(&mut v, h, weight);
    }

    let chars: Vec<char> = clean.chars().filter(|c| c.is_alphanumeric()).collect();
    if chars.len() >= 3 {
        for window in chars.windows(3) {
            let s: String = window.iter().collect();
            let h = fnv1a_64(s.as_bytes());
            update_simhash_vector(&mut v, h, 1);
        }
    }

    let mut fingerprint = 0u64;
    for i in 0..64 {
        if v[i] > 0 {
            fingerprint |= 1u64 << i;
        }
    }
    fingerprint
}

/// Computes the Hamming distance (number of differing bits) between two 64-bit SimHashes.
#[inline]
pub fn hamming_distance(a: u64, b: u64) -> u32 {
    (a ^ b).count_ones()
}

/// Returns true if two SimHashes are within the similarity threshold (typically distance <= 6).
#[inline]
pub fn is_simhash_match(a: u64, b: u64, max_distance: u32) -> bool {
    hamming_distance(a, b) <= max_distance
}

#[inline]
fn update_simhash_vector(v: &mut [i32; 64], hash: u64, weight: i32) {
    for i in 0..64 {
        if (hash & (1u64 << i)) != 0 {
            v[i] += weight;
        } else {
            v[i] -= weight;
        }
    }
}

/// 64-bit FNV-1a hash (deterministic across all platforms)
#[inline]
fn fnv1a_64(bytes: &[u8]) -> u64 {
    let mut hash = 0xcbf29ce484222325u64;
    for &b in bytes {
        hash ^= b as u64;
        hash = hash.wrapping_mul(0x100000001b3u64);
    }
    hash
}

fn is_stopword(w: &str) -> bool {
    matches!(
        w,
        "a" | "an"
            | "the"
            | "and"
            | "or"
            | "but"
            | "of"
            | "in"
            | "on"
            | "at"
            | "to"
            | "for"
            | "with"
            | "by"
            | "from"
            | "as"
            | "is"
            | "are"
            | "was"
            | "were"
            | "be"
            | "been"
            | "through"
            | "using"
            | "based"
            | "its"
            | "their"
    )
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_simhash_identical_documents() {
        let h1 = compute_paper_simhash("Attention Is All You Need", Some("Vaswani"), Some(2017));
        let h2 = compute_paper_simhash("attention is all you need", Some("vaswani"), Some(2017));
        assert_eq!(h1, h2);
    }

    #[test]
    fn test_simhash_minor_variation() {
        let h1 = compute_paper_simhash("Attention Is All You Need", Some("Vaswani"), Some(2017));
        let h2 = compute_paper_simhash("Attention is all you need.", Some("Vaswani"), Some(2017));
        let dist = hamming_distance(h1, h2);
        assert_eq!(dist, 0); // Normalized punctuation yields exact match
    }

    #[test]
    fn test_simhash_close_citations() {
        let h1 = compute_paper_simhash(
            "Phase Coherence Imaging: Principles, applications and current developments",
            Some("Camacho"),
            Some(2019),
        );
        let h2 = compute_paper_simhash(
            "Phase Coherence Imaging Principles, applications and current developments",
            Some("Camacho"),
            Some(2020),
        );
        let dist = hamming_distance(h1, h2);
        assert!(
            dist <= 6,
            "Distance {} should be <= 6 for near-identical citations",
            dist
        );
    }

    #[test]
    fn test_simhash_orthogonal_papers() {
        let h1 = compute_paper_simhash("Attention Is All You Need", Some("Vaswani"), Some(2017));
        let h2 = compute_paper_simhash(
            "Seismic tomography, adjoint methods, time reversal",
            Some("Tromp"),
            Some(2004),
        );
        let dist = hamming_distance(h1, h2);
        assert!(
            dist > 20,
            "Distinct papers should have high hamming distance: {}",
            dist
        );
    }
}
