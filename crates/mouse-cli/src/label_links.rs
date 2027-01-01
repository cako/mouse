//! `mouse label-links`: asks the text model what each later paper did with the earlier one.
//!
//! Reads `{"links": [{"earlier": {...}, "later": {...}}]}` from stdin and prints one JSON line
//! per link as soon as it is done. Only reads the database; the caller keeps the labels.

use mouse_core::link_labels::{may_be_sent, LabelSource, LabelVerdict, LinkEvidence, LinkPaper};
use mouse_core::llm_extractor::{GeminiExtractor, LlmError};
use mouse_core::{Database, Document};
use serde::Deserialize;
use serde_json::{json, Value};
use std::io::{Read, Write};
use std::path::PathBuf;

pub struct LabelLinksArgs {
    pub model: Option<String>,
    pub check: bool,
    pub db: Option<PathBuf>,
}

#[derive(Deserialize)]
struct Request {
    links: Vec<Link>,
}

#[derive(Deserialize)]
struct Link {
    earlier: LinkEnd,
    later: LinkEnd,
}

/// A paper of the library by its ID, or any other paper by what is known of it.
#[derive(Deserialize)]
struct LinkEnd {
    #[serde(default)]
    id: String,
    #[serde(flatten)]
    paper: LinkPaper,
}

/// Returns false if the work stopped early.
pub fn run(args: &LabelLinksArgs) -> bool {
    match label_links(args) {
        Ok(()) => true,
        Err(error) => {
            print_line(&json!({ "error": error }));
            false
        }
    }
}

fn label_links(args: &LabelLinksArgs) -> Result<(), Value> {
    let other = |message: String| json!({ "kind": "other", "message": message });
    let mut input = String::new();
    std::io::stdin()
        .read_to_string(&mut input)
        .map_err(|e| other(e.to_string()))?;
    let request: Request = serde_json::from_str(&input).map_err(|e| other(e.to_string()))?;
    let db_path = args.db.clone().unwrap_or_else(Database::default_path);
    let db = Database::open_read_only(db_path).map_err(|e| other(e.to_string()))?;
    let model = if args.check {
        None
    } else {
        let Some(name) = &args.model else {
            return Err(json!({ "kind": "no_model" }));
        };
        let model = GeminiExtractor::new().map_err(|e| describe(&e))?;
        Some(model.with_model(name))
    };

    for (index, link) in request.links.into_iter().enumerate() {
        let mut line = match collect(&db, link).map_err(other)? {
            Err(status) => json!({ "status": status }),
            Ok(evidence) => match &model {
                None => json!({ "status": "ready", "source": evidence.source() }),
                Some(model) => ask(&evidence, model)?,
            },
        };
        line["index"] = json!(index);
        print_line(&line);
    }
    Ok(())
}

/// The text for one link, or why there is none to send.
fn collect(db: &Database, link: Link) -> Result<Result<LinkEvidence, &'static str>, String> {
    let find = |id: &str| -> Result<Option<Document>, String> {
        if id.is_empty() {
            return Ok(None);
        }
        db.get_document(id).map_err(|e| e.to_string())
    };
    let earlier = find(&link.earlier.id)?;
    let later = find(&link.later.id)?;
    if [&earlier, &later]
        .into_iter()
        .flatten()
        .any(|doc| !may_be_sent(doc))
    {
        return Ok(Err("not_a_paper"));
    }
    let describe = |doc: &Option<Document>, given: LinkPaper| {
        doc.as_ref().map_or(given, LinkPaper::from_document)
    };
    Ok(LinkEvidence::collect(
        describe(&earlier, link.earlier.paper),
        describe(&later, link.later.paper),
        later.as_ref(),
    )
    .ok_or("no_text"))
}

fn ask(evidence: &LinkEvidence, model: &GeminiExtractor) -> Result<Value, Value> {
    let (verdict, reply) = match evidence.ask(model) {
        Ok(answer) => answer,
        Err(LlmError::CutOff) => return Ok(json!({ "status": "cut_off" })),
        Err(e) => return Err(describe(&e)),
    };
    let mut line = match verdict {
        LabelVerdict::Label {
            words,
            summary,
            sentence,
            source,
        } => {
            let mut obj = json!({
                "status": "labelled",
                "words": words,
                "sentence": sentence,
                "source": source,
            });
            if !summary.is_empty() {
                obj["summary"] = json!(summary);
            }
            obj
        }
        LabelVerdict::NoClearConnection => json!({ "status": "no_clear_connection" }),
        LabelVerdict::Rejected(reason) => json!({ "status": "rejected", "reason": reason }),
    };
    line["abstract_only"] = json!(evidence.source() == LabelSource::Abstract);
    line["provider"] = json!(model.provider_name());
    line["model"] = json!(model.model());
    line["input_tokens"] = json!(reply.input_tokens);
    line["output_tokens"] = json!(reply.output_tokens);
    line["cost_usd"] = json!(reply.cost_usd);
    Ok(line)
}

/// Names an error. Leaves out the provider's own text, which may repeat what was sent.
fn describe(error: &LlmError) -> Value {
    let kind = match error {
        LlmError::NoApiKey => "no_key",
        LlmError::Network(_) => "network",
        LlmError::Status(429, _) => "rate_limited",
        LlmError::Status(401 | 403, _) => "key_rejected",
        LlmError::Status(402, _) => "no_credit",
        LlmError::UnknownModel { .. } => "unknown_model",
        LlmError::Status(..) => "status",
        LlmError::Json(_) | LlmError::CutOff => "bad_answer",
    };
    let status = match error {
        LlmError::Status(code, _) => Some(*code),
        LlmError::UnknownModel { .. } => Some(404),
        _ => None,
    };
    json!({ "kind": kind, "status": status })
}

fn print_line(line: &Value) {
    println!("{line}");
    // The reader shows each label as it arrives.
    std::io::stdout().flush().ok();
}

#[cfg(test)]
mod tests {
    use super::*;
    use mouse_core::test_utils::mock_document;
    use mouse_core::DocumentType;

    fn end(id: &str, abstract_text: &str) -> Value {
        json!({ "id": id, "title": "T", "first_author": "A", "abstract": abstract_text })
    }

    fn collected(db: &Database, earlier: Value, later: Value) -> Option<&'static str> {
        let link = serde_json::from_value(json!({ "earlier": earlier, "later": later }));
        collect(db, link.expect("link")).expect("collect").err()
    }

    #[test]
    fn only_papers_with_text_are_sent() {
        let db = Database::open_in_memory().expect("db");
        for (id, kind) in [
            ("article", DocumentType::JournalArticle),
            ("slides", DocumentType::Presentation),
        ] {
            let mut doc = mock_document(id, id);
            doc.document_type = kind;
            doc.abstract_text = Some("An abstract.".into());
            db.upsert_document(&doc).expect("insert");
        }
        let outside = || end("", "Another abstract.");
        assert_eq!(collected(&db, outside(), end("article", "")), None);
        assert_eq!(
            collected(&db, outside(), end("slides", "")),
            Some("not_a_paper")
        );
        assert_eq!(
            collected(&db, end("", ""), end("article", "")),
            Some("no_text")
        );
    }

    #[test]
    fn errors_are_named_without_the_provider_text() {
        let named = describe(&LlmError::Status(429, "private".into()));
        assert_eq!(named, json!({ "kind": "rate_limited", "status": 429 }));
        assert_eq!(describe(&LlmError::NoApiKey)["kind"], "no_key");
    }
}
