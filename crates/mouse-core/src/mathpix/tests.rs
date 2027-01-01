use super::*;
use std::io::{Read, Write};
use std::net::TcpListener;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::Arc;

#[test]
fn min_spacing_for_free_tier_is_300ms() {
    assert_eq!(
        min_spacing_for_rpm(DEFAULT_MATHPIX_RATE_LIMIT_PER_MIN),
        Duration::from_millis(300)
    );
    assert_eq!(min_spacing_for_rpm(0), Duration::from_millis(60_000));
}

#[test]
fn usage_tracker_persists_resets_and_enforces_quota() {
    let dir = tempfile::tempdir().expect("tempdir");
    let usage_path = dir.path().join("mathpix_usage.json");

    let mut usage = MathpixUsage::load_from(&usage_path, 20_000);
    assert_eq!(usage.pages_used, 0);
    assert_eq!(usage.remaining_pages(), 20_000);
    assert!(usage.check_quota(20_000).is_ok());
    assert!(matches!(
        usage.check_quota(20_001),
        Err(MathpixError::MonthlyQuotaExceeded { .. })
    ));

    usage.record_pages(12);
    usage.save_to(&usage_path).expect("save usage");

    let reloaded = MathpixUsage::load_from(&usage_path, 20_000);
    assert_eq!(reloaded.pages_used, 12);
    assert_eq!(reloaded.remaining_pages(), 19_988);

    // Simulate a previous month rolled over to the current month.
    let stale = MathpixUsage {
        month: "1999-01".to_string(),
        pages_used: 19_999,
        page_limit: 20_000,
    };
    stale.save_to(&usage_path).expect("save stale");
    let reset = MathpixUsage::load_from(&usage_path, 20_000);
    assert_eq!(reset.month, MathpixUsage::current_month());
    assert_eq!(reset.pages_used, 0);
}

#[test]
fn convert_pdf_uploads_polls_caches_and_records_pages() {
    let dir = tempfile::tempdir().expect("tempdir");
    let pdf_path = dir.path().join("paper.pdf");
    std::fs::write(&pdf_path, b"%PDF-1.4\n%%EOF\n").expect("write dummy pdf");
    let usage_path = dir.path().join("usage.json");
    let cache_dir = dir.path().join("cache");

    let listener = TcpListener::bind("127.0.0.1:0").expect("bind");
    let addr = listener.local_addr().expect("addr");
    let requests = Arc::new(AtomicUsize::new(0));
    let req_counter = Arc::clone(&requests);

    let server = std::thread::spawn(move || {
        // Expect exactly 3 requests: POST /v3/pdf, GET /v3/pdf/p1, GET /v3/pdf/p1.mmd
        for i in 0..3 {
            let (mut stream, _) = listener.accept().expect("accept");
            let mut buf = vec![0u8; 8192];
            let n = stream.read(&mut buf).expect("read");
            let req = String::from_utf8_lossy(&buf[..n]).to_lowercase();
            assert!(req.contains("app_id: test-id"), "missing app_id header");
            assert!(req.contains("app_key: test-key"), "missing app_key header");
            req_counter.fetch_add(1, Ordering::SeqCst);

            let (content_type, body) = match i {
                0 => ("application/json", r#"{"pdf_id":"p1","status":"loaded"}"#),
                1 => (
                    "application/json",
                    r#"{"pdf_id":"p1","status":"completed","num_pages":3}"#,
                ),
                _ => ("text/plain", "# Title\n\n$$E = mc^2$$\n"),
            };
            let resp = format!(
                "HTTP/1.1 200 OK\r\nContent-Type: {content_type}\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{body}",
                body.len()
            );
            stream.write_all(resp.as_bytes()).expect("write");
            stream.flush().expect("flush");
        }
    });

    let client = MathpixClient::new(MathpixCredentials {
        app_id: "test-id".to_string(),
        app_key: "test-key".to_string(),
    })
    .with_base_url(format!("http://{addr}"))
    .with_limits(6_000, 10)
    .with_paths(usage_path.clone(), cache_dir.clone())
    .with_polling(Duration::ZERO, 5);

    let res = client
        .convert_pdf(&pdf_path, Some("doc-1"), false)
        .expect("convert pdf");
    assert_eq!(res.pdf_id, "p1");
    assert_eq!(res.num_pages, 3);
    assert!(!res.cached);
    assert!(res.mmd.contains("E = mc^2"));

    server.join().expect("server thread");
    assert_eq!(requests.load(Ordering::SeqCst), 3);

    let usage = client.usage();
    assert_eq!(usage.pages_used, 3);
    assert_eq!(usage.remaining_pages(), 7);

    // Second call with the same cache key hits local cache without hitting the server.
    let cached = client
        .convert_pdf(&pdf_path, Some("doc-1"), false)
        .expect("cached convert");
    assert!(cached.cached);
    assert_eq!(cached.mmd, res.mmd);
    assert_eq!(client.usage().pages_used, 3);
}

#[test]
fn convert_pdf_blocks_when_monthly_quota_exceeded() {
    let dir = tempfile::tempdir().expect("tempdir");
    let pdf_path = dir.path().join("paper.pdf");
    std::fs::write(&pdf_path, b"%PDF-1.4\n%%EOF\n").expect("write dummy pdf");
    let usage_path = dir.path().join("usage.json");
    let cache_dir = dir.path().join("cache");

    let mut usage = MathpixUsage::new(5);
    usage.record_pages(5);
    usage.save_to(&usage_path).expect("save usage");

    let client = MathpixClient::new(MathpixCredentials {
        app_id: "test-id".to_string(),
        app_key: "test-key".to_string(),
    })
    .with_limits(200, 5)
    .with_paths(usage_path, cache_dir);

    let err = client
        .convert_pdf(&pdf_path, Some("doc-2"), false)
        .expect_err("expected quota error");
    assert!(matches!(err, MathpixError::MonthlyQuotaExceeded { .. }));
}

#[test]
fn format_page_ranges_collapses_and_dedups() {
    assert_eq!(format_page_ranges(&[]), None);
    assert_eq!(
        format_page_ranges(&[5, 2, 1, 2, 3, 7, 8, 10]),
        Some("1-3,5,7-8,10".to_string())
    );
}

#[test]
fn page_has_math_signals_distinguishes_prose_and_equations() {
    assert!(!page_has_math_signals(
        "Dual language exposure is common for children (M = 4.2 ± 1.1). See Barac et al. (2014).",
        &["TimesNewRomanPSMT".to_string()]
    ));
    assert!(page_has_math_signals(
        "We minimize ∑ ∫ ∇f(x) dx over x ∈ Ω.",
        &[]
    ));
    assert!(page_has_math_signals(
        "Simple text with math font.",
        &["ABCDEF+CMMI10".to_string()]
    ));
    assert!(page_has_math_signals(
        "Here a = b and c = d.\nE = mc^2   (1)",
        &[]
    ));
    assert!(page_has_math_signals("glyphs \u{E001} and \u{E002}", &[]));
}

#[test]
fn splice_mathpix_pages_replaces_matching_chunks_and_falls_back() {
    let local = vec![
        "Page 1 prose".to_string(),
        "Page 2 raw".to_string(),
        "Page 3 prose".to_string(),
        "Page 4 raw".to_string(),
    ];
    let spliced = splice_mathpix_pages(&local, &[2, 4], "$$x^2$$\u{000C}$$y^2$$");
    assert_eq!(
        spliced,
        "Page 1 prose\n\n$$x^2$$\n\nPage 3 prose\n\n$$y^2$$"
    );

    let fallback = splice_mathpix_pages(&local, &[2, 4], "$$x^2$$ and $$y^2$$");
    assert_eq!(
        fallback,
        "Page 1 prose\n\nPage 3 prose\n\n$$x^2$$ and $$y^2$$"
    );
}

#[test]
fn detect_math_pages_flags_only_equation_pages() {
    use lopdf::{
        content::{Content, Operation},
        dictionary, Document as LopdfDoc, Object, Stream,
    };

    let dir = tempfile::tempdir().expect("tempdir");
    let pdf_path = dir.path().join("mixed.pdf");

    let mut pdf = LopdfDoc::with_version("1.5");
    let pages_id = pdf.new_object_id();
    let prose_font_id = pdf.add_object(dictionary! {
        "Type" => "Font",
        "Subtype" => "Type1",
        "BaseFont" => "Helvetica",
    });
    let math_font_id = pdf.add_object(dictionary! {
        "Type" => "Font",
        "Subtype" => "Type1",
        "BaseFont" => "ABCDEF+CMMI10",
    });
    let p1_content = Content {
        operations: vec![
            Operation::new("BT", vec![]),
            Operation::new("Tf", vec!["F1".into(), 12.into()]),
            Operation::new(
                "Tj",
                vec![Object::string_literal(
                    "Introduction: this review summarizes preschool cognitive development.",
                )],
            ),
            Operation::new("ET", vec![]),
        ],
    };
    let p1_cid = pdf.add_object(Stream::new(dictionary! {}, p1_content.encode().unwrap()));
    let p1_id = pdf.add_object(dictionary! {
        "Type" => "Page",
        "Parent" => pages_id,
        "MediaBox" => vec![0.into(), 0.into(), 612.into(), 792.into()],
        "Resources" => dictionary! { "Font" => dictionary! { "F1" => prose_font_id } },
        "Contents" => p1_cid,
    });

    let p2_content = Content {
        operations: vec![
            Operation::new("BT", vec![]),
            Operation::new("Tf", vec!["F2".into(), 12.into()]),
            Operation::new("Tj", vec![Object::string_literal("L = sum x_i")]),
            Operation::new("ET", vec![]),
        ],
    };
    let p2_cid = pdf.add_object(Stream::new(dictionary! {}, p2_content.encode().unwrap()));
    let p2_id = pdf.add_object(dictionary! {
        "Type" => "Page",
        "Parent" => pages_id,
        "MediaBox" => vec![0.into(), 0.into(), 612.into(), 792.into()],
        "Resources" => dictionary! { "Font" => dictionary! { "F2" => math_font_id } },
        "Contents" => p2_cid,
    });

    pdf.objects.insert(
        pages_id,
        Object::Dictionary(dictionary! {
            "Type" => "Pages",
            "Kids" => vec![p1_id.into(), p2_id.into()],
            "Count" => 2,
        }),
    );
    let catalog_id = pdf.add_object(dictionary! {
        "Type" => "Catalog",
        "Pages" => pages_id,
    });
    pdf.trailer.set("Root", catalog_id);
    pdf.save(&pdf_path).expect("save pdf");

    let scan = detect_math_pages(&pdf_path).expect("scan result");
    assert_eq!(scan.total_pages, 2);
    assert_eq!(scan.math_pages, vec![2]);
    assert_eq!(scan.format_page_ranges(), Some("2".to_string()));
}
