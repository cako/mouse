use super::*;
use lopdf::{content::Content, content::Operation, dictionary, Object, Stream};
use tempfile::TempDir;

#[test]
fn test_parse_tesseract_tsv_extracts_dims_and_words() {
    let tsv = "\
level\tpage_num\tblock_num\tpar_num\tline_num\tword_num\tleft\ttop\twidth\theight\tconf\ttext
1\t1\t0\t0\t0\t0\t0\t0\t1200\t1600\t-1\t
2\t1\t1\t0\t0\t0\t100\t100\t400\t120\t-1\t
5\t1\t1\t1\t1\t1\t100\t100\t120\t30\t95.5\tSeismic
5\t1\t1\t1\t1\t2\t230\t100\t180\t30\t92.1\tProcessing
5\t1\t1\t1\t2\t1\t100\t150\t80\t28\t88.0\tMethod
5\t1\t1\t1\t2\t2\t190\t150\t40\t28\t-1\t
";
    let (w, h, words) = parse_tesseract_tsv(tsv);
    assert!((w - 1200.0).abs() < 1e-6);
    assert!((h - 1600.0).abs() < 1e-6);
    assert_eq!(words.len(), 3);
    assert_eq!(words[0].text, "Seismic");
    assert_eq!(words[1].text, "Processing");
    assert_eq!(words[2].text, "Method");

    let text = ocr_pages_to_plain_text(&[OcrPage {
        page_number: 1,
        image_width: w,
        image_height: h,
        words,
    }]);
    assert_eq!(text, "Seismic Processing\nMethod");
}

#[test]
fn test_escape_pdf_winansi_literal_handles_specials() {
    let escaped = escape_pdf_winansi_literal("“Goldin’s” (test) \\ ﬁeld");
    assert_eq!(escaped, "\"Goldin's\" \\(test\\) \\\\ field");
}

fn create_blank_pdf(path: &Path) {
    let mut doc = Document::with_version("1.5");
    let pages_id = doc.new_object_id();
    let content = Content {
        operations: vec![Operation::new("rg", vec![1.into(), 1.into(), 1.into()])],
    };
    let content_id = doc.add_object(Stream::new(dictionary! {}, content.encode().unwrap()));
    let page_id = doc.add_object(dictionary! {
        "Type" => "Page",
        "Parent" => pages_id,
        "Contents" => content_id,
    });
    let pages = dictionary! {
        "Type" => "Pages",
        "Kids" => vec![page_id.into()],
        "Count" => 1,
        "MediaBox" => vec![0.into(), 0.into(), 612.into(), 792.into()],
    };
    doc.objects.insert(pages_id, Object::Dictionary(pages));
    let catalog_id = doc.add_object(dictionary! {
        "Type" => "Catalog",
        "Pages" => pages_id,
    });
    doc.trailer.set("Root", catalog_id);
    doc.compress();
    doc.save(path).unwrap();
}

#[test]
fn test_inject_ocr_text_layer_makes_pdf_searchable() {
    let dir = TempDir::new().unwrap();
    let src = dir.path().join("blank.pdf");
    let dst = dir.path().join("searchable.pdf");
    create_blank_pdf(&src);

    let ocr_pages = vec![OcrPage {
        page_number: 1,
        image_width: 1200.0,
        image_height: 1600.0,
        words: vec![
            OcrWord {
                text: "Discontinuities".into(),
                x: 100.0,
                y: 120.0,
                width: 240.0,
                height: 36.0,
            },
            OcrWord {
                text: "Goldin".into(),
                x: 360.0,
                y: 120.0,
                width: 140.0,
                height: 36.0,
            },
        ],
    }];

    let injected = inject_ocr_text_layer(&src, &ocr_pages, &dst).unwrap();
    assert_eq!(injected, 2);

    let reloaded = Document::load(&dst).unwrap();
    let extracted = reloaded.extract_text(&[1]).unwrap_or_default();
    assert!(
        extracted.contains("Discontinuities") && extracted.contains("Goldin"),
        "expected injected OCR words in lopdf extract_text, got: {extracted:?}"
    );

    if let Ok(output) = std::process::Command::new("pdftotext")
        .arg(&dst)
        .arg("-")
        .output()
    {
        if output.status.success() {
            let txt = String::from_utf8_lossy(&output.stdout);
            assert!(
                txt.contains("Discontinuities") && txt.contains("Goldin"),
                "expected injected OCR words in pdftotext output, got: {txt:?}"
            );
        }
    }
}
