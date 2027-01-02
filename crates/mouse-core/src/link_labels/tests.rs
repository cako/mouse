use super::*;

const TEXT: &str = "Ray methods are old. They were reviewed by Vidale (1988) and Vinje et al.\n\
(1993). We extend the wave-\nfront construction of Vinje et al. (1993) to 3-D models. It is fast. \
Nothing more is said here. Later, Vinjeson (1993) did something else.\n\
REFERENCES\nVidale, J., 1988, Finite-difference calculation of travel times: BSSA.\n\
Vinje, V., Iversen, E., and Gjoystdal, H., 1993, Traveltime and amplitude estimation.\n";

fn paper(title: &str, abstract_text: &str) -> LinkPaper {
    LinkPaper {
        title: title.into(),
        first_author: "Vinje".into(),
        year: Some(1993),
        abstract_text: abstract_text.into(),
    }
}

fn evidence() -> LinkEvidence {
    LinkEvidence {
        earlier: paper("Old", "We trace a whole wavefront through the model."),
        later: paper("New", "A 3-D method is given."),
        passages: citing_passages(TEXT, "Vinje", Some(1993)),
    }
}

fn answer(label: &str, sentence: &str) -> String {
    json!({"label": label, "sentence": sentence}).to_string()
}

#[test]
fn passages_hold_the_citing_sentences_and_not_the_reference_list() {
    let passages = citing_passages(TEXT, "Vinje", Some(1993));
    assert_eq!(
        passages,
        [
            "Ray methods are old. They were reviewed by Vidale (1988) and Vinje et al. (1993). \
          We extend the wavefront construction of Vinje et al. (1993) to 3-D models. It is fast."
        ]
    );
    assert!(citing_passages(TEXT, "Vinje", Some(1994)).is_empty());
    assert!(citing_passages(TEXT, "Vinje", None).is_empty());
}

#[test]
fn numbered_citations_are_found_through_the_reference_list() {
    let text = "Much is known [1, 2]. We solve it with a network [2-4]. The rest is new [1].\n\
        Filler text makes this paper long enough to have a body. So it goes on for a while.\n\
        References\n[1] A. Alpha. First things, 1990.\n[2] B. Beta. Second things, 1991.\n\
        [3] C. Gamma and B. Beta. Third things, 1992.\n[4] D. Delta. Fourth things, 1993.\n";
    let passages = citing_passages(text, "Gamma", Some(1992));
    assert_eq!(passages.len(), 1);
    assert!(passages[0].contains("with a network [2-4]"));
    assert!(citing_passages(text, "Omega", Some(1992)).is_empty());
}

#[test]
fn a_label_needs_a_sentence_from_the_text() {
    let e = evidence();
    let quoted = "We extend the wavefront construction of Vinje et al. (1993) to 3-D models.";
    assert_eq!(
        e.judge(&answer("extends it to 3-D", quoted)),
        LabelVerdict::Label {
            words: "extends it to 3-D".into(),
            summary: String::new(),
            sentence: quoted.into(),
            source: LabelSource::Text
        }
    );
    assert_eq!(
        e.judge(&answer(
            "extends it to 3-D",
            "We extend Vinje et al. to three dimensions."
        )),
        LabelVerdict::Rejected("sentence is not in the text")
    );
    assert_eq!(
        e.judge(&answer("extends it to 3-D", "")),
        LabelVerdict::Rejected("no sentence given")
    );
}

#[test]
fn labels_from_the_abstract_say_so() {
    let verdict = evidence().judge(&answer(
        "traces a whole wavefront",
        "We trace a whole wavefront through the model.",
    ));
    assert!(matches!(
        verdict,
        LabelVerdict::Label {
            source: LabelSource::Abstract,
            ..
        }
    ));
}

#[test]
fn bad_answers_give_no_label() {
    let e = evidence();
    let long = "extends the older method to 3-D models everywhere across every possible dataset";
    assert!(matches!(
        e.judge(&answer(long, "x")),
        LabelVerdict::Rejected(_)
    ));
    assert!(matches!(e.judge("sorry"), LabelVerdict::Rejected(_)));
    assert_eq!(
        e.judge(r#"{"label": null, "sentence": ""}"#),
        LabelVerdict::NoClearConnection
    );
}

#[test]
fn titles_alone_are_not_enough() {
    assert!(LinkEvidence::collect(paper("Old", ""), paper("New", "An abstract."), None).is_none());
    let both = LinkEvidence::collect(paper("Old", "One."), paper("New", "Two."), None)
        .expect("both abstracts");
    assert_eq!(both.source(), LabelSource::Abstract);
}

#[test]
fn only_papers_may_be_sent() {
    let mut doc = crate::test_utils::mock_document("a", "A");
    let mut allowed = |kind: DocumentType, doi: &str, venue: &str| {
        doc.document_type = kind;
        doc.doi = Some(doi.into());
        doc.venue = Some(venue.into());
        doc.journal = None;
        doc.isbn = None;
        may_be_sent(&doc)
    };
    assert!(allowed(DocumentType::JournalArticle, "", ""));
    assert!(allowed(DocumentType::Thesis, "", ""));
    for kind in [
        DocumentType::Presentation,
        DocumentType::Report,
        DocumentType::Document,
    ] {
        assert!(!allowed(kind, "10.1000/x", "Geophysics"));
    }
    // Some articles are filed as books.
    let article = "10.1111/j.1365-246x.1996.tb00021.x";
    assert!(allowed(DocumentType::Book, article, "Geophysics"));
    assert!(!allowed(DocumentType::Book, article, ""));
    assert!(!allowed(
        DocumentType::Book,
        "10.1007/978-1-4613-0001-4",
        "A Series"
    ));
}

#[test]
fn accents_set_apart_by_the_pdf_still_match() {
    let text = "Some words first. The rays of Lambar´ e et al. (1996) are even. Some words last.";
    let passages = citing_passages(text, "Lambaré", Some(1996));
    assert!(passages[0].contains("Lambare et al. (1996)"));
}

#[test]
fn a_missing_abstract_is_read_from_the_paper() {
    let mut doc = crate::test_utils::mock_document("a", "A");
    doc.abstract_text = None;
    doc.pdftotext_content = Some(format!(
        "A title\nABSTRACT\n{}",
        "We trace rays. ".repeat(20)
    ));
    assert!(LinkPaper::from_document(&doc)
        .abstract_text
        .starts_with("We trace rays."));
}

#[test]
fn body_text_prefers_decompiled_over_pdftotext() {
    let mut doc = crate::test_utils::mock_document("a", "A");
    doc.pdftotext_content = Some("garbledpdftotext".into());
    doc.decompiled_content = Some("clean decompiled text".into());
    assert_eq!(body_text(&doc), Some("clean decompiled text"));

    doc.decompiled_content = None;
    doc.fulltext_format = FulltextFormat::Decompiled;
    doc.fulltext_content = Some("clean fulltext".into());
    assert_eq!(body_text(&doc), Some("clean fulltext"));

    doc.fulltext_format = FulltextFormat::Tex;
    doc.fulltext_content = Some(r"\section{Intro}".into());
    assert_eq!(body_text(&doc), Some("garbledpdftotext"));
}

#[test]
fn citing_passages_for_paper_falls_back_to_year_in_reference_list() {
    let text = "Intro paragraph. We reparameterize the velocity model with a neural network \
        (Ulyanov et al., 2018). This acts as implicit regularization.\n\
        References\n\
        Ulyanov, D., Vedaldi, A., & Lempitsky, V. (2018). Deep image prior. In CVPR (pp. 9446-9454).\n";
    let earlier = LinkPaper {
        title: "Deep Image Prior".into(),
        first_author: "Ulyanov".into(),
        year: Some(2020),
        abstract_text: String::new(),
    };
    let passages = citing_passages_for_paper(text, &earlier);
    assert_eq!(passages.len(), 1);
    assert!(passages[0].contains("Ulyanov et al., 2018"));

    // A far-off year should not match.
    let too_far = LinkPaper {
        year: Some(2026),
        ..earlier
    };
    assert!(citing_passages_for_paper(text, &too_far).is_empty());
}

#[test]
fn stray_reference_entries_are_not_passages() {
    let text =
        "We thank everyone. Billette, F., and Vinje, V., 1993, A title of a paper: Geophysics.";
    assert!(citing_passages(text, "Vinje", Some(1993)).is_empty());
}

#[test]
fn a_sentence_about_the_earlier_work_gives_no_label() {
    let answer = json!({"label": "traces a whole wavefront", "who": "earlier",
        "sentence": "We trace a whole wavefront through the model."});
    assert_eq!(
        evidence().judge(&answer.to_string()),
        LabelVerdict::NoClearConnection
    );
}

/// Answers one request per entry, and returns what was asked.
fn serve(answers: Vec<(u16, String)>) -> (String, std::thread::JoinHandle<Vec<String>>) {
    use std::io::{Read, Write};
    let listener = std::net::TcpListener::bind("127.0.0.1:0").expect("bind");
    let url = format!("http://{}", listener.local_addr().expect("addr"));
    let asked = std::thread::spawn(move || {
        let mut requests = Vec::new();
        for (status, body) in answers {
            let (mut stream, _) = listener.accept().expect("accept");
            let mut request = Vec::new();
            let mut chunk = [0u8; 4096];
            loop {
                let n = stream.read(&mut chunk).expect("read");
                request.extend_from_slice(&chunk[..n]);
                let text = String::from_utf8_lossy(&request).to_string();
                let Some((head, sent)) = text.split_once("\r\n\r\n") else {
                    continue;
                };
                let length = head
                    .lines()
                    .find_map(|l| {
                        l.to_lowercase()
                            .strip_prefix("content-length: ")?
                            .parse()
                            .ok()
                    })
                    .unwrap_or(0);
                if n == 0 || sent.len() >= length {
                    requests.push(text);
                    break;
                }
            }
            write!(
                stream,
                "HTTP/1.1 {status} X\r\nRetry-After: 0\r\nConnection: close\r\n\
                 Content-Length: {}\r\n\r\n{body}",
                body.len()
            )
            .expect("write");
        }
        requests
    });
    (url, asked)
}

#[test]
fn the_chosen_model_is_asked_again_after_a_rate_limit() {
    use crate::llm_extractor::{LlmCredential, LlmProvider};
    let quoted = "We extend the wavefront construction of Vinje et al. (1993) to 3-D models.";
    let reply = json!({
        "choices": [{"message": {"content": answer("extends it to 3-D", quoted)}}],
        "usage": {"prompt_tokens": 900, "completion_tokens": 40, "cost": 0.0001}
    });
    let (url, asked) = serve(vec![(429, "{}".into()), (200, reply.to_string())]);
    let model = GeminiExtractor::with_credential(LlmCredential {
        provider: LlmProvider::OpenRouter,
        api_key: "test-key".into(),
    })
    .with_base_url(url)
    .with_model("test/model");
    let (verdict, reply) = evidence().ask(&model).expect("answer");
    assert!(matches!(verdict, LabelVerdict::Label { .. }));
    assert_eq!((reply.input_tokens, reply.output_tokens), (900, 40));
    assert_eq!(reply.cost_usd, Some(0.0001));
    let requests = asked.join().expect("server");
    assert_eq!(requests.len(), 2);
    assert!(requests[1].contains("test/model"));
}
