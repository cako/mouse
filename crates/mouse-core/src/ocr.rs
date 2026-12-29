//! Cross-platform OCR recognition and invisible PDF text-layer injection.
//!
//! - On **Linux** (and when `tesseract` + `pdftoppm`/`ddjvu` are available on `PATH`),
//!   renders pages and pipes them into `tesseract stdin stdout tsv` to collect exact
//!   word bounding boxes.
//! - On **Windows**, falls back to the built-in WinRT APIs (`Windows.Data.Pdf.PdfDocument`
//!   and `Windows.Media.Ocr.OcrEngine`) with zero external dependencies.
//! - Injects recognized words into PDFs as an invisible (`3 Tr`) overlay stream using
//!   `lopdf`, preserving original vector graphics, math, and images.

use std::path::Path;
use std::process::{ChildStdout, Command, Stdio};

use lopdf::{dictionary, Document, Object, ObjectId, Stream};

/// A single OCR-recognized word with pixel bounding box (top-left origin).
#[derive(Debug, Clone, PartialEq)]
pub struct OcrWord {
    pub text: String,
    pub x: f64,
    pub y: f64,
    pub width: f64,
    pub height: f64,
}

/// OCR result for a single page (1-based `page_number`).
#[derive(Debug, Clone, PartialEq)]
pub struct OcrPage {
    pub page_number: usize,
    pub image_width: f64,
    pub image_height: f64,
    pub words: Vec<OcrWord>,
}

/// Summary returned by [`ocr_pdf_in_place_atomic`].
#[derive(Debug, Clone)]
pub struct OcrRunResult {
    pub pages_processed: usize,
    pub words_injected: usize,
    pub text: String,
    pub injected_into_pdf: bool,
}

/// Reconstruct readable plain text from OCR word boxes (grouping lines by vertical proximity).
pub fn ocr_pages_to_plain_text(pages: &[OcrPage]) -> String {
    let mut out = String::new();
    for (p_idx, page) in pages.iter().enumerate() {
        if page.words.is_empty() {
            continue;
        }
        if p_idx > 0 && !out.is_empty() {
            out.push_str("\n\n");
        }
        let mut prev_center_y: Option<f64> = None;
        let mut prev_height: f64 = 12.0;
        let mut first_on_line = true;

        for word in &page.words {
            let center_y = word.y + word.height * 0.5;
            if let Some(py) = prev_center_y {
                let line_threshold = (prev_height.max(word.height) * 0.6).max(6.0);
                if (center_y - py).abs() > line_threshold {
                    out.push('\n');
                    first_on_line = true;
                }
            }
            if !first_on_line {
                out.push(' ');
            }
            out.push_str(&word.text);
            first_on_line = false;
            prev_center_y = Some(center_y);
            prev_height = word.height;
        }
    }
    out
}

/// Parse Tesseract TSV output (`tesseract stdin stdout tsv`) into `(image_width, image_height, words)`.
pub fn parse_tesseract_tsv(tsv: &str) -> (f64, f64, Vec<OcrWord>) {
    let mut image_width = 0.0_f64;
    let mut image_height = 0.0_f64;
    let mut words = Vec::new();

    for line in tsv.lines() {
        let mut cols = line.split('\t');
        let Some(level_str) = cols.next() else {
            continue;
        };
        if level_str == "level" {
            continue;
        }
        let Ok(level) = level_str.trim().parse::<u32>() else {
            continue;
        };
        // Skip page_num, block_num, par_num, line_num, word_num
        let (Some(_), Some(_), Some(_), Some(_), Some(_)) = (
            cols.next(),
            cols.next(),
            cols.next(),
            cols.next(),
            cols.next(),
        ) else {
            continue;
        };
        let (Some(left_s), Some(top_s), Some(width_s), Some(height_s), Some(conf_s)) = (
            cols.next(),
            cols.next(),
            cols.next(),
            cols.next(),
            cols.next(),
        ) else {
            continue;
        };
        let Ok(x) = left_s.trim().parse::<f64>() else {
            continue;
        };
        let Ok(y) = top_s.trim().parse::<f64>() else {
            continue;
        };
        let Ok(width) = width_s.trim().parse::<f64>() else {
            continue;
        };
        let Ok(height) = height_s.trim().parse::<f64>() else {
            continue;
        };

        if level == 1 {
            if width > 0.0 {
                image_width = width;
            }
            if height > 0.0 {
                image_height = height;
            }
            continue;
        }
        if level != 5 {
            continue;
        }
        let conf = conf_s.trim().parse::<f64>().unwrap_or(-1.0);
        if conf < 0.0 {
            continue;
        }
        let text = cols.collect::<Vec<_>>().join(" ").trim().to_string();
        if text.is_empty() || width <= 0.0 || height <= 0.0 {
            continue;
        }
        if x + width > image_width {
            image_width = x + width;
        }
        if y + height > image_height {
            image_height = y + height;
        }
        words.push(OcrWord {
            text,
            x,
            y,
            width,
            height,
        });
    }

    (image_width, image_height, words)
}

/// Convert UTF-8 text into a PDF literal string safe for Type1 Helvetica with WinAnsiEncoding.
fn escape_pdf_winansi_literal(s: &str) -> String {
    let mut out = String::with_capacity(s.len() + 2);
    for ch in s.chars() {
        let mapped = match ch {
            '\u{2018}' | '\u{2019}' | '\u{201A}' | '\u{2032}' => Some('\''),
            '\u{201C}' | '\u{201D}' | '\u{201E}' | '\u{2033}' => Some('"'),
            '\u{2010}'..='\u{2015}' | '\u{2212}' => Some('-'),
            '\u{00A0}' => Some(' '),
            '\u{2026}' => {
                out.push_str("...");
                continue;
            }
            '\u{FB01}' => {
                out.push_str("fi");
                continue;
            }
            '\u{FB02}' => {
                out.push_str("fl");
                continue;
            }
            c if ('\x20'..='\x7E').contains(&c) => Some(c),
            c if ('\u{00A1}'..='\u{00FF}').contains(&c) => Some(c),
            _ => None,
        };
        if let Some(c) = mapped {
            match c {
                '\\' => out.push_str("\\\\"),
                '(' => out.push_str("\\("),
                ')' => out.push_str("\\)"),
                other => out.push(other),
            }
        }
    }
    out
}

/// Build an invisible (`3 Tr`) PDF content stream positioning every word in `page` over `media_box`.
fn build_ocr_overlay_stream(page: &OcrPage, media_box: [f64; 4]) -> Vec<u8> {
    let [llx, lly, urx, ury] = media_box;
    let pw = (urx - llx).abs();
    let ph = (ury - lly).abs();
    if pw <= 0.0 || ph <= 0.0 || page.image_width <= 0.0 || page.image_height <= 0.0 {
        return Vec::new();
    }

    let sx = pw / page.image_width;
    let sy = ph / page.image_height;

    let mut s = String::with_capacity(page.words.len() * 64 + 32);
    s.push_str("q\nBT\n3 Tr\n");

    for word in &page.words {
        let escaped = escape_pdf_winansi_literal(&word.text);
        if escaped.is_empty() {
            continue;
        }
        let x_pt = llx + word.x * sx;
        let h_pt = (word.height * sy).clamp(1.0, 200.0);
        let w_pt = (word.width * sx).max(1.0);
        let y_pt = ury - (word.y + word.height) * sy;
        // Approximate Helvetica glyph width (~0.52em avg) to match selection highlight boxes.
        let est_chars = word.text.chars().count().max(1) as f64;
        let tz = ((w_pt / (est_chars * 0.52 * h_pt)) * 100.0).clamp(25.0, 400.0);

        s.push_str(&format!(
            "/MouseOcrF1 {h_pt:.2} Tf {tz:.1} Tz 1 0 0 1 {x_pt:.2} {y_pt:.2} Tm ({escaped}) Tj\n"
        ));
    }

    s.push_str("ET\nQ\n");
    s.into_bytes()
}

fn object_to_f64(obj: &Object) -> Option<f64> {
    match obj {
        Object::Real(v) => Some(*v as f64),
        Object::Integer(v) => Some(*v as f64),
        _ => None,
    }
}

/// Resolve a page's effective MediaBox (walking `/Parent` nodes if inherited).
fn resolve_page_media_box(doc: &Document, page_id: ObjectId) -> [f64; 4] {
    let mut current = Some(page_id);
    for _ in 0..16 {
        let Some(id) = current else { break };
        let Ok(dict) = doc.get_dictionary(id) else {
            break;
        };
        if let Ok(arr_obj) = dict.get(b"MediaBox") {
            let resolved = doc
                .dereference(arr_obj)
                .ok()
                .map(|(_, o)| o)
                .unwrap_or(arr_obj);
            if let Ok(arr) = resolved.as_array() {
                if arr.len() == 4 {
                    if let (Some(a), Some(b), Some(c), Some(d)) = (
                        object_to_f64(&arr[0]),
                        object_to_f64(&arr[1]),
                        object_to_f64(&arr[2]),
                        object_to_f64(&arr[3]),
                    ) {
                        return [a, b, c, d];
                    }
                }
            }
        }
        current = dict.get(b"Parent").ok().and_then(|o| o.as_reference().ok());
    }
    [0.0, 0.0, 612.0, 792.0]
}

/// Ensure the given page dictionary has its own `/Resources` -> `/Font` entry mapping `MouseOcrF1`.
fn attach_ocr_font_to_page(
    doc: &mut Document,
    page_id: ObjectId,
    font_id: ObjectId,
) -> Result<(), String> {
    let resources_val = doc
        .get_dictionary(page_id)
        .map_err(|e| format!("Failed to read page dict: {e}"))?
        .get(b"Resources")
        .ok()
        .cloned();

    let mut resources_dict = match resources_val {
        Some(Object::Dictionary(d)) => d,
        Some(Object::Reference(r)) => doc
            .get_dictionary(r)
            .cloned()
            .unwrap_or_else(|_| lopdf::Dictionary::new()),
        _ => lopdf::Dictionary::new(),
    };

    let font_val = resources_dict.get(b"Font").ok().cloned();
    let mut font_dict = match font_val {
        Some(Object::Dictionary(d)) => d,
        Some(Object::Reference(r)) => doc
            .get_dictionary(r)
            .cloned()
            .unwrap_or_else(|_| lopdf::Dictionary::new()),
        _ => lopdf::Dictionary::new(),
    };

    font_dict.set("MouseOcrF1", Object::Reference(font_id));
    let new_font_id = doc.add_object(Object::Dictionary(font_dict));
    resources_dict.set("Font", Object::Reference(new_font_id));
    let new_res_id = doc.add_object(Object::Dictionary(resources_dict));

    let page_dict = doc
        .get_dictionary_mut(page_id)
        .map_err(|e| format!("Failed to mutate page dict: {e}"))?;
    page_dict.set("Resources", Object::Reference(new_res_id));
    Ok(())
}

/// Inject invisible (`3 Tr`) OCR word layers into `input_pdf` and save the result to `output_pdf`.
/// Returns the total number of words injected.
pub fn inject_ocr_text_layer(
    input_pdf: &Path,
    ocr_pages: &[OcrPage],
    output_pdf: &Path,
) -> Result<usize, String> {
    let mut doc = Document::load(input_pdf)
        .map_err(|e| format!("Failed to open PDF '{}': {e}", input_pdf.display()))?;
    let page_map = doc.get_pages();

    let font_id = doc.add_object(dictionary! {
        "Type" => "Font",
        "Subtype" => "Type1",
        "BaseFont" => "Helvetica",
        "Encoding" => "WinAnsiEncoding",
    });

    let save_stream_id = doc.add_object(Stream::new(dictionary! {}, b"q\n".to_vec()));
    let mut total_words = 0usize;

    for ocr_page in ocr_pages {
        if ocr_page.words.is_empty() {
            continue;
        }
        let Some(&page_id) = page_map.get(&(ocr_page.page_number as u32)) else {
            continue;
        };

        let media_box = resolve_page_media_box(&doc, page_id);
        let overlay_bytes = build_ocr_overlay_stream(ocr_page, media_box);
        if overlay_bytes.is_empty() {
            continue;
        }

        let mut trailer_bytes = b"Q\n".to_vec();
        trailer_bytes.extend_from_slice(&overlay_bytes);
        let overlay_stream_id = doc.add_object(Stream::new(dictionary! {}, trailer_bytes));

        attach_ocr_font_to_page(&mut doc, page_id, font_id)?;

        let existing_contents = doc
            .get_dictionary(page_id)
            .ok()
            .and_then(|d| d.get(b"Contents").ok())
            .cloned();

        let mut new_contents = Vec::new();
        new_contents.push(Object::Reference(save_stream_id));
        match existing_contents {
            Some(Object::Reference(r)) => new_contents.push(Object::Reference(r)),
            Some(Object::Array(arr)) => new_contents.extend(arr),
            Some(other) => {
                let id = doc.add_object(other);
                new_contents.push(Object::Reference(id));
            }
            None => {}
        }
        new_contents.push(Object::Reference(overlay_stream_id));

        if let Ok(page_dict) = doc.get_dictionary_mut(page_id) {
            page_dict.set("Contents", Object::Array(new_contents));
        }

        total_words += ocr_page.words.len();
    }

    if total_words > 0 {
        doc.save(output_pdf)
            .map_err(|e| format!("Failed to save OCR PDF '{}': {e}", output_pdf.display()))?;
    }

    Ok(total_words)
}

/// Pipe an image stdout stream into `tesseract stdin stdout tsv` and parse word bounding boxes.
fn run_tesseract_tsv_on_stream(image_stdout: ChildStdout) -> Option<(f64, f64, Vec<OcrWord>)> {
    let tess_child = Command::new("tesseract")
        .arg("stdin")
        .arg("stdout")
        .arg("tsv")
        .stdin(image_stdout)
        .stdout(Stdio::piped())
        .stderr(Stdio::null())
        .spawn()
        .ok()?;

    let tess_out = tess_child.wait_with_output().ok()?;
    if !tess_out.status.success() {
        return None;
    }
    let tsv = String::from_utf8_lossy(&tess_out.stdout);
    let (w, h, words) = parse_tesseract_tsv(&tsv);
    (!words.is_empty()).then_some((w, h, words))
}

/// Recognize words on an inclusive 1-based page range using `pdftoppm`/`ddjvu` + `tesseract tsv`.
fn recognize_pdf_pages_tesseract(
    path: &Path,
    start_page: usize,
    end_page: usize,
) -> Option<Vec<OcrPage>> {
    let start = start_page.max(1);
    if end_page < start {
        return None;
    }

    let mut pages = Vec::new();
    for page in start..=end_page {
        let mut img_child = if crate::scanner::is_djvu_path(path) {
            Command::new("ddjvu")
                .arg("-format=ppm")
                .arg("-scale=150")
                .arg(format!("-page={page}"))
                .arg(path)
                .stdout(Stdio::piped())
                .stderr(Stdio::null())
                .spawn()
                .ok()?
        } else {
            Command::new("pdftoppm")
                .arg("-png")
                .arg("-r")
                .arg("150")
                .arg("-f")
                .arg(page.to_string())
                .arg("-l")
                .arg(page.to_string())
                .arg(path)
                .stdout(Stdio::piped())
                .stderr(Stdio::null())
                .spawn()
                .ok()?
        };

        let img_out = img_child.stdout.take()?;
        let parsed = run_tesseract_tsv_on_stream(img_out);
        let _ = img_child.wait();
        if let Some((image_width, image_height, words)) = parsed {
            pages.push(OcrPage {
                page_number: page,
                image_width,
                image_height,
                words,
            });
        }
    }

    (!pages.is_empty()).then_some(pages)
}

#[cfg(target_os = "windows")]
mod winrt_ocr {
    use super::{OcrPage, OcrWord};
    use std::path::Path;
    use windows::core::HSTRING;
    use windows::Data::Pdf::{PdfDocument, PdfPageRenderOptions};
    use windows::Globalization::Language;
    use windows::Graphics::Imaging::BitmapDecoder;
    use windows::Media::Ocr::OcrEngine;
    use windows::Storage::StorageFile;
    use windows::Storage::Streams::InMemoryRandomAccessStream;
    use windows::Win32::System::WinRT::{RoInitialize, RoUninitialize, RO_INIT_MULTITHREADED};

    struct WinRtApartment;

    impl WinRtApartment {
        fn init_mta() -> Option<Self> {
            unsafe {
                let hr = RoInitialize(RO_INIT_MULTITHREADED);
                if hr.is_ok() {
                    Some(Self)
                } else {
                    None
                }
            }
        }
    }

    impl Drop for WinRtApartment {
        fn drop(&mut self) {
            unsafe {
                RoUninitialize();
            }
        }
    }

    fn create_ocr_engine() -> windows::core::Result<OcrEngine> {
        if let Ok(engine) = OcrEngine::TryCreateFromUserProfileLanguages() {
            return Ok(engine);
        }
        let en = Language::CreateLanguage(&HSTRING::from("en-US"))?;
        OcrEngine::TryCreateFromLanguage(&en)
    }

    pub fn recognize_pdf_pages_windows(
        path: &Path,
        start_page: usize,
        end_page: usize,
    ) -> Option<Vec<OcrPage>> {
        if crate::scanner::is_djvu_path(path) {
            return None;
        }
        let path_owned = path.to_path_buf();
        let start = start_page.max(1);
        if end_page < start {
            return None;
        }

        // Run WinRT calls on a dedicated MTA thread so we never block a Tokio worker or fight STA apartments.
        std::thread::spawn(move || {
            let _apt = WinRtApartment::init_mta();
            let engine = create_ocr_engine().ok()?;
            let abs = std::fs::canonicalize(&path_owned).unwrap_or(path_owned);
            let hpath = HSTRING::from(abs.to_string_lossy().as_ref());
            let file = StorageFile::GetFileFromPathAsync(&hpath).ok()?.get().ok()?;
            let pdf = PdfDocument::LoadFromFileAsync(&file).ok()?.get().ok()?;
            let page_count = pdf.PageCount().ok()? as usize;
            let last = end_page.min(page_count);
            if last < start {
                return None;
            }

            let mut pages = Vec::new();
            for page_num in start..=last {
                let page_idx = (page_num - 1) as u32;
                let Ok(pdf_page) = pdf.GetPage(page_idx) else {
                    continue;
                };
                let Ok(size) = pdf_page.Size() else {
                    continue;
                };
                let target_w = ((size.Width as f64) * 150.0 / 96.0)
                    .round()
                    .clamp(400.0, 3200.0) as u32;
                let Ok(stream) = InMemoryRandomAccessStream::new() else {
                    continue;
                };
                let Ok(opts) = PdfPageRenderOptions::new() else {
                    continue;
                };
                let _ = opts.SetDestinationWidth(target_w);
                if pdf_page
                    .RenderWithOptionsToStreamAsync(&stream, &opts)
                    .and_then(|op| op.get())
                    .is_err()
                {
                    continue;
                }
                let Ok(decoder) = BitmapDecoder::CreateAsync(&stream).and_then(|op| op.get())
                else {
                    continue;
                };
                let Ok(bitmap) = decoder.GetSoftwareBitmapAsync().and_then(|op| op.get()) else {
                    continue;
                };
                let img_w = bitmap.PixelWidth().ok().unwrap_or(target_w as i32) as f64;
                let img_h = bitmap.PixelHeight().ok().unwrap_or(0) as f64;
                let Ok(ocr_result) = engine.RecognizeAsync(&bitmap).and_then(|op| op.get()) else {
                    continue;
                };
                let Ok(lines) = ocr_result.Lines() else {
                    continue;
                };
                let mut words = Vec::new();
                for line_idx in 0..lines.Size().unwrap_or(0) {
                    let Ok(line) = lines.GetAt(line_idx) else {
                        continue;
                    };
                    let Ok(line_words) = line.Words() else {
                        continue;
                    };
                    for w_idx in 0..line_words.Size().unwrap_or(0) {
                        let Ok(w) = line_words.GetAt(w_idx) else {
                            continue;
                        };
                        let Ok(text_h) = w.Text() else {
                            continue;
                        };
                        let text = text_h.to_string();
                        if text.trim().is_empty() {
                            continue;
                        }
                        let Ok(rect) = w.BoundingRect() else {
                            continue;
                        };
                        if rect.Width <= 0.0 || rect.Height <= 0.0 {
                            continue;
                        }
                        words.push(OcrWord {
                            text,
                            x: rect.X as f64,
                            y: rect.Y as f64,
                            width: rect.Width as f64,
                            height: rect.Height as f64,
                        });
                    }
                }
                if !words.is_empty() && img_w > 0.0 && img_h > 0.0 {
                    pages.push(OcrPage {
                        page_number: page_num,
                        image_width: img_w,
                        image_height: img_h,
                        words,
                    });
                }
            }

            (!pages.is_empty()).then_some(pages)
        })
        .join()
        .ok()
        .flatten()
    }
}

/// Recognize words on an inclusive 1-based page range.
/// Uses `tesseract` TSV if available; on Windows falls back to native WinRT OCR.
pub fn recognize_pdf_pages(
    path: &Path,
    start_page: usize,
    end_page: usize,
) -> Option<Vec<OcrPage>> {
    if let Some(pages) = recognize_pdf_pages_tesseract(path, start_page, end_page) {
        return Some(pages);
    }
    #[cfg(target_os = "windows")]
    {
        return winrt_ocr::recognize_pdf_pages_windows(path, start_page, end_page);
    }
    #[cfg(not(target_os = "windows"))]
    {
        None
    }
}

/// Run OCR on `start_page..=end_page`, inject an invisible searchable text layer into a sibling
/// temp PDF, verify readability, and atomically replace `path` (PDFs only; DjVu returns text only).
pub fn ocr_pdf_in_place_atomic(
    path: &Path,
    start_page: usize,
    end_page: usize,
) -> Result<OcrRunResult, String> {
    let pages = recognize_pdf_pages(path, start_page, end_page)
        .ok_or_else(|| format!("OCR produced no recognizable text for '{}'", path.display()))?;
    let text = ocr_pages_to_plain_text(&pages);
    let pages_processed = pages.len();

    if crate::scanner::is_djvu_path(path) {
        return Ok(OcrRunResult {
            pages_processed,
            words_injected: 0,
            text,
            injected_into_pdf: false,
        });
    }

    let parent = path
        .parent()
        .ok_or_else(|| format!("Path has no parent directory: '{}'", path.display()))?;
    let stem = path
        .file_stem()
        .and_then(|s| s.to_str())
        .unwrap_or("document");
    let tmp_path = parent.join(format!(".{stem}.ocr.{}.tmp.pdf", std::process::id()));

    let inject_res = inject_ocr_text_layer(path, &pages, &tmp_path);
    let words_injected = match inject_res {
        Ok(n) => n,
        Err(e) => {
            let _ = std::fs::remove_file(&tmp_path);
            return Err(e);
        }
    };

    if words_injected == 0 {
        let _ = std::fs::remove_file(&tmp_path);
        return Ok(OcrRunResult {
            pages_processed,
            words_injected: 0,
            text,
            injected_into_pdf: false,
        });
    }

    // Sanity-check that the rewritten PDF opens cleanly before replacing the managed file.
    if let Err(e) = Document::load(&tmp_path) {
        let _ = std::fs::remove_file(&tmp_path);
        return Err(format!("OCR output PDF failed validation: {e}"));
    }

    if let Err(e) = std::fs::rename(&tmp_path, path) {
        let _ = std::fs::remove_file(&tmp_path);
        return Err(format!("Failed to replace PDF with OCR output: {e}"));
    }

    Ok(OcrRunResult {
        pages_processed,
        words_injected,
        text,
        injected_into_pdf: true,
    })
}

#[cfg(test)]
mod tests;
