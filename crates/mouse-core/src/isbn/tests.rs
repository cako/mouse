use super::*;
use serde_json::json;

#[test]
fn test_isbn_validation_and_normalization() {
    assert!(is_valid_isbn10("0387401229"));
    assert!(is_valid_isbn10("038733646X"));
    assert!(!is_valid_isbn10("0387401220")); // bad checksum
    assert!(!is_valid_isbn10("12345"));

    assert!(is_valid_isbn13("9780387336466"));
    assert!(is_valid_isbn13("9780387401225"));
    assert!(!is_valid_isbn13("9780387336460")); // bad checksum
    assert!(!is_valid_isbn13("1230387336466")); // invalid GS1 prefix

    assert_eq!(
        isbn10_to_isbn13("0-387-33646-X").as_deref(),
        Some("9780387336466")
    );
    assert_eq!(
        normalize_isbn("ISBN-13: 978-0-387-33646-6").as_deref(),
        Some("9780387336466")
    );
    assert_eq!(
        normalize_isbn("ISBN-10: 0-387-40122-9").as_deref(),
        Some("9780387401225")
    );
    assert!(normalize_isbn("ISBN: 000-0-000-00000-0").is_none());
}

#[test]
fn test_extract_isbn_from_text_prefers_print_isbn13() {
    let copyright_page = r#"
Library of Congress Control Number: 2006926441
ISBN-10: 0-387-33646-X
ISBN-13: 978-0-387-33646-6

e-ISBN-10: 0-387-38147-3
e-ISBN-13: 978-0-387-38147-3
Printed on acid-free paper.
"#;
    assert_eq!(
        extract_isbn_from_text(copyright_page).as_deref(),
        Some("9780387336466")
    );

    let eisbn_only = "e-ISBN-13: 978-0-387-38147-3\n";
    assert_eq!(
        extract_isbn_from_text(eisbn_only).as_deref(),
        Some("9780387381473")
    );
}

#[test]
fn test_extract_isbn_from_filename() {
    assert_eq!(
        extract_isbn_from_filename(
            "Hall, Brian C. - Lie Groups, Lie Algebras, and Representations - 0387401229.djvu"
        )
        .as_deref(),
        Some("9780387401225")
    );
    assert_eq!(
        extract_isbn_from_filename(
            "Bridges, Douglas S.; Vîţa, Luminiţa Simona - Techniques of Constructive Analysis - 9780387336466.pdf"
        )
        .as_deref(),
        Some("9780387336466")
    );
    assert!(
        extract_isbn_from_filename("Vaswani et al. - 2017 - Attention Is All You Need.pdf")
            .is_none()
    );
    assert!(extract_isbn_from_filename("lrLw-3FZldCJjuzsvnxBVUEyGsIQ.pdf").is_none());
}

#[test]
fn test_parse_open_library_and_google_books_responses() {
    let ol_json = json!({
        "ISBN:9780387336466": {
            "title": "Techniques of Constructive Analysis",
            "subtitle": "Universitext",
            "authors": [
                { "name": "Douglas S. Bridges" },
                { "name": "Luminiţa Simona Vîţa" }
            ],
            "publishers": [{ "name": "Springer New York" }],
            "publish_date": "2007",
            "subjects": [{ "name": "Constructive mathematics" }],
            "notes": "Introduction to constructive analysis."
        }
    });
    let ol = parse_open_library_response(&ol_json, "9780387336466").expect("open library parsed");
    assert_eq!(
        ol.title,
        "Techniques of Constructive Analysis: Universitext"
    );
    assert_eq!(ol.authors.len(), 2);
    assert_eq!(ol.authors[0].last_name, "Bridges");
    assert_eq!(ol.year, Some(2007));
    assert_eq!(ol.publisher.as_deref(), Some("Springer Nature"));
    assert_eq!(ol.source, "Open Library");
    assert_eq!(ol.subjects, vec!["Constructive mathematics"]);

    let gb_json = json!({
        "items": [{
            "volumeInfo": {
                "title": "Lie Groups, Lie Algebras, and Representations",
                "subtitle": "An Elementary Introduction",
                "authors": ["Brian C. Hall"],
                "publisher": "Springer-Verlag",
                "publishedDate": "2003-05-15",
                "description": "An accessible graduate text on Lie theory.",
                "categories": ["Mathematics"]
            }
        }]
    });
    let gb = parse_google_books_response(&gb_json, "9780387401225").expect("google books parsed");
    assert_eq!(
        gb.title,
        "Lie Groups, Lie Algebras, and Representations: An Elementary Introduction"
    );
    assert_eq!(gb.authors.len(), 1);
    assert_eq!(gb.authors[0].last_name, "Hall");
    assert_eq!(gb.year, Some(2003));
    assert_eq!(gb.publisher.as_deref(), Some("Springer Nature"));
    assert_eq!(
        gb.abstract_text.as_deref(),
        Some("An accessible graduate text on Lie theory.")
    );
    assert_eq!(gb.source, "Google Books");
}

#[test]
fn test_isbn_cache_hit_skips_network_and_rejects_invalid_isbn() {
    let dir = tempfile::tempdir().expect("tempdir");
    let client = IsbnClient::with_cache_dir(Some(dir.path().to_path_buf()));

    let cached_meta = BookMetadata {
        title: "Cached Book Title".to_string(),
        authors: vec![Author::parse("Ada Lovelace")],
        year: Some(2024),
        publication_date: Some("2024".to_string()),
        publisher: Some("MIT Press".to_string()),
        isbn: "9780387336466".to_string(),
        doi: None,
        abstract_text: Some("Cached abstract".to_string()),
        subjects: vec!["Mathematics".to_string()],
        source: "Open Library".to_string(),
    };
    client.write_cache(&cached_meta);

    // Passing ISBN-10 should normalize to ISBN-13 and hit the local cache.
    let loaded = client
        .fetch_by_isbn("0-387-33646-X")
        .expect("should resolve from cache");
    assert_eq!(loaded, cached_meta);

    // Invalid ISBN should fail immediately without hitting network.
    assert!(matches!(
        client.fetch_by_isbn("not-an-isbn"),
        Err(IsbnError::InvalidIsbn(_))
    ));
}

#[test]
fn test_parse_retry_after_header() {
    use reqwest::header::{HeaderMap, HeaderValue, RETRY_AFTER};

    let mut headers = HeaderMap::new();
    assert_eq!(crate::http_client::parse_retry_after(&headers), None);

    headers.insert(RETRY_AFTER, HeaderValue::from_static("5"));
    assert_eq!(
        crate::http_client::parse_retry_after(&headers),
        Some(Duration::from_secs(5))
    );

    headers.insert(RETRY_AFTER, HeaderValue::from_static("120"));
    assert_eq!(
        crate::http_client::parse_retry_after(&headers),
        Some(Duration::from_secs(30))
    );

    headers.insert(RETRY_AFTER, HeaderValue::from_static("invalid"));
    assert_eq!(crate::http_client::parse_retry_after(&headers), None);
}
