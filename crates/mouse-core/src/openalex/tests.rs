use super::*;
use serde_json::json;
use std::io::{Read, Write};
use std::net::TcpListener;
use std::sync::mpsc;

#[test]
fn test_reconstruct_abstract() {
    let idx = json!({
        "Linearized": [0],
        "inversion": [1],
        "beyond": [2],
        "migration.": [3]
    });
    assert_eq!(
        reconstruct_abstract(&idx).as_deref(),
        Some("Linearized inversion beyond migration.")
    );
    assert_eq!(reconstruct_abstract(&json!({})), None);
}

#[test]
fn test_sanitize_openalex_filter_value() {
    assert_eq!(
        sanitize_openalex_filter_value("Linearized inversion: a step, (beyond) 'migration'"),
        "Linearized inversion a step beyond migration"
    );
}

#[test]
fn test_parse_openalex_work() {
    let work = json!({
        "id": "https://openalex.org/W2118597633",
        "doi": "https://doi.org/10.1111/j.1365-246x.1989.tb01700.x",
        "title": "Linearized inversion: a significant step<sup>*</sup> beyond pre-stack &amp; post-stack migration",
        "publication_year": 1989,
        "publication_date": "1989-11-01",
        "type": "article",
        "cited_by_count": 42,
        "ids": {
            "arxiv": "https://arxiv.org/abs/1706.03762"
        },
        "authorships": [
            {
                "author": { "display_name": "A. Bourgeois" },
                "raw_author_name": "A. Bourgeois"
            },
            {
                "author": { "display_name": "Patrick Lailly" }
            }
        ],
        "primary_location": {
            "source": {
                "display_name": "Geophysical Journal International",
                "host_organization_name": "Oxford University Press"
            }
        },
        "keywords": [
            { "display_name": "Seismic inversion" }
        ],
        "abstract_inverted_index": {
            "We": [0],
            "study": [1],
            "inversion.": [2]
        }
    });

    let meta = parse_openalex_work(&work).expect("parse openalex work");
    assert_eq!(
        meta.title,
        "Linearized inversion: a significant step beyond pre-stack & post-stack migration"
    );
    assert_eq!(meta.authors.len(), 2);
    assert_eq!(meta.authors[1].last_name, "Lailly");
    assert_eq!(meta.year, Some(1989));
    assert_eq!(meta.publication_date.as_deref(), Some("1989-11-01"));
    assert_eq!(
        meta.venue.as_deref(),
        Some("Geophysical Journal International")
    );
    assert_eq!(meta.publisher.as_deref(), Some("Oxford University Press"));
    assert_eq!(
        meta.doi.as_deref(),
        Some("10.1111/j.1365-246x.1989.tb01700.x")
    );
    assert_eq!(meta.arxiv_id.as_deref(), Some("1706.03762"));
    assert_eq!(meta.author_keywords, vec!["Seismic inversion"]);
    assert_eq!(meta.abstract_text.as_deref(), Some("We study inversion."));
    assert_eq!(meta.global_citations, Some(42));
}

#[test]
fn test_select_best_openalex_candidate_accepts_match_and_rejects_unrelated() {
    let items = vec![
        json!({
            "title": "How Real are the Real Numbers in Physics",
            "cited_by_count": 100,
            "authorships": [{ "author": { "display_name": "Someone Else" } }]
        }),
        json!({
            "title": "Linearized inversion: a significant step beyond pre-stack migration",
            "cited_by_count": 33,
            "authorships": [{ "author": { "display_name": "Patrick Lailly" } }]
        }),
    ];

    let matched = select_best_openalex_candidate(
        &items,
        "Linearized inversion: a significant step beyond pre-stack migration",
        "Lailly",
    );
    assert!(matched.is_some());
    assert_eq!(
        matched
            .unwrap()
            .get("cited_by_count")
            .and_then(|v| v.as_i64()),
        Some(33)
    );

    let rejected = select_best_openalex_candidate(&items, "How Real are the Real Numbers", "Sher");
    assert!(rejected.is_none());
}

/// Serves one canned `(status, body)` per request, then reports the request lines it saw.
fn serve(answers: Vec<(u16, String)>) -> (String, mpsc::Receiver<String>) {
    let listener = TcpListener::bind("127.0.0.1:0").expect("bind");
    let url = format!("http://{}/works", listener.local_addr().expect("addr"));
    let (tx, rx) = mpsc::channel();
    std::thread::spawn(move || {
        for (status, body) in answers {
            let (mut stream, _) = listener.accept().expect("accept");
            let mut buf = [0u8; 8192];
            let n = stream.read(&mut buf).expect("read");
            let head = String::from_utf8_lossy(&buf[..n]).to_string();
            tx.send(head.lines().next().unwrap_or("").to_string()).ok();
            write!(
                stream,
                "HTTP/1.1 {status} X\r\nConnection: close\r\nContent-Length: {}\r\n\r\n{body}",
                body.len()
            )
            .expect("write");
        }
    });
    (url, rx)
}

fn subject_body() -> String {
    json!({"id": "https://openalex.org/W9", "title": "Root", "doi": "https://doi.org/10.1000/root"})
        .to_string()
}

fn citing_body() -> String {
    json!({"meta": {"count": 321}, "results": [
        {"id": "https://openalex.org/W2", "title": "Child", "publication_year": 2001}
    ]})
    .to_string()
}

#[test]
fn citing_works_are_fetched_most_cited_first_with_the_key() {
    let (url, seen) = serve(vec![(200, subject_body()), (200, citing_body())]);
    let client = OpenAlexClient::with_api_key(Some("test-key".into())).with_works_url(url);
    let found = client
        .fetch_citing_works("10.1000/root", "Root", "", 500)
        .expect("citing works");
    assert_eq!(found.openalex_id, "W9");
    assert_eq!(found.total, 321);
    assert_eq!(found.works[0].title, "Child");

    let requests: Vec<String> = seen.iter().collect();
    assert!(requests[0].contains("/works/https://doi.org/10.1000/root"));
    assert!(requests[1].contains("filter=cites%3AW9"));
    assert!(requests[1].contains("sort=cited_by_count%3Adesc"));
    assert!(requests[1].contains("per-page=200"));
    assert!(requests.iter().all(|r| r.contains("api_key=test-key")));
}

#[test]
fn citing_works_without_a_key_or_a_known_doi() {
    let by_title = json!({"results": [{
        "id": "https://openalex.org/W9",
        "title": "Traveltime estimation using wavefront construction",
        "authorships": [{"author": {"display_name": "Vetle Vinje"}}]
    }]})
    .to_string();
    let (url, seen) = serve(vec![
        (404, String::new()),
        (200, by_title),
        (200, citing_body()),
    ]);
    let client = OpenAlexClient::with_api_key(None).with_works_url(url);
    let found = client
        .fetch_citing_works(
            "10.1000/unknown",
            "Traveltime estimation using wavefront construction",
            "Vinje",
            200,
        )
        .expect("citing works");
    assert_eq!(found.works.len(), 1);
    let requests: Vec<String> = seen.iter().collect();
    assert!(requests[1].contains("title.search"));
    assert!(requests.iter().all(|r| !r.contains("api_key")));
}

#[test]
fn daily_limit_is_told_apart_from_other_refusals() {
    let used_up = json!({"error": "Rate limit exceeded", "reason": "daily_budget",
        "retryAfter": 71939})
    .to_string();
    let (url, _seen) = serve(vec![(429, used_up)]);
    let error = OpenAlexClient::with_api_key(None)
        .with_works_url(url)
        .fetch_citing_works("W9", "", "", 200)
        .expect_err("limit");
    assert_eq!(error.daily_limit_reset_secs(), Some(71939));
    assert_eq!(
        OpenAlexError::Status(429, "slow down".into()).daily_limit_reset_secs(),
        None
    );
    assert_eq!(OpenAlexError::NotFound.daily_limit_reset_secs(), None);
}

#[test]
fn network_errors_do_not_show_the_key() {
    let port = {
        let listener = TcpListener::bind("127.0.0.1:0").expect("bind");
        listener.local_addr().expect("addr").port()
    };
    let error = OpenAlexClient::with_api_key(Some("secret-key".into()))
        .with_works_url(format!("http://127.0.0.1:{port}/works"))
        .fetch_citing_works("W9", "", "", 200)
        .expect_err("nothing listens there");
    assert!(matches!(error, OpenAlexError::Network(_)));
    assert!(!format!("{error} {error:?}").contains("secret-key"));
}
