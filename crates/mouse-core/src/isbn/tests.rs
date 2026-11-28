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
