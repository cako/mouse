//! `mouse cited-by`: papers citing one paper, from OpenAlex. Never opens the database.

use colored::*;
use mouse_core::openalex::{CitingWorks, OpenAlexClient, OpenAlexError};
use serde_json::{json, Value};
use std::time::Duration;

const MAX_ATTEMPTS: u32 = 3;

pub struct CitedByArgs {
    pub query: String,
    pub title: String,
    pub author: String,
    pub limit: usize,
    pub json: bool,
}

/// Runs the lookup and prints its result. Returns false if it failed.
pub fn run(args: &CitedByArgs) -> bool {
    let result = fetch(&OpenAlexClient::new(), args);
    match (&result, args.json) {
        (Ok(found), true) => println!("{}", works_to_json(found)),
        (Err(e), true) => println!("{}", error_to_json(e)),
        (Ok(found), false) => {
            println!(
                "{} {} citing papers, showing {}",
                "✓".green().bold(),
                found.total,
                found.works.len()
            );
            for work in &found.works {
                let year = work.year.map(|y| y.to_string()).unwrap_or_default();
                println!("  {year:>4}  {}", work.title);
            }
        }
        (Err(e), false) => eprintln!("{} {e}", "Error:".red().bold()),
    }
    result.is_ok()
}

fn fetch(client: &OpenAlexClient, args: &CitedByArgs) -> Result<CitingWorks, OpenAlexError> {
    let mut attempt = 0;
    loop {
        let result = client.fetch_citing_works(&args.query, &args.title, &args.author, args.limit);
        attempt += 1;
        match &result {
            // Waiting helps against a burst limit, not against a used-up daily budget.
            Err(e @ OpenAlexError::Status(429 | 503, _))
                if attempt < MAX_ATTEMPTS && e.daily_limit_reset_secs().is_none() =>
            {
                std::thread::sleep(Duration::from_millis(1200 << (attempt - 1)));
            }
            _ => return result,
        }
    }
}

fn works_to_json(found: &CitingWorks) -> Value {
    let works: Vec<Value> = found
        .works
        .iter()
        .map(|w| {
            json!({
                "openalex_id": w.openalex_id,
                "doi": w.doi,
                "title": w.title,
                "authors": w.authors.iter().map(|a| &a.last_name).collect::<Vec<_>>(),
                "year": w.year,
                "cited_by_count": w.global_citations,
                "abstract": w.abstract_text,
            })
        })
        .collect();
    json!({ "openalex_id": found.openalex_id, "total": found.total, "works": works })
}

fn error_to_json(error: &OpenAlexError) -> Value {
    let reset = error.daily_limit_reset_secs();
    let kind = match error {
        _ if reset.is_some() => "daily_limit",
        OpenAlexError::Status(429, _) => "rate_limited",
        OpenAlexError::Status(401 | 403, _) => "key_rejected",
        OpenAlexError::Status(..) => "status",
        OpenAlexError::Network(_) => "network",
        OpenAlexError::Json(_) => "bad_answer",
        OpenAlexError::NotFound => "not_found",
    };
    let status = match error {
        OpenAlexError::Status(code, _) => Some(code),
        _ => None,
    };
    json!({ "error": { "kind": kind, "status": status, "retry_after_secs": reset } })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn errors_are_named_and_leave_out_the_server_text() {
        let limit = OpenAlexError::Status(
            429,
            r#"{"reason":"daily_budget","retryAfter":60}"#.to_string(),
        );
        assert_eq!(
            error_to_json(&limit),
            json!({"error": {"kind": "daily_limit", "status": 429, "retry_after_secs": 60}})
        );
        let kind = |e: OpenAlexError| error_to_json(&e)["error"]["kind"].clone();
        assert_eq!(kind(OpenAlexError::Status(429, "x".into())), "rate_limited");
        assert_eq!(kind(OpenAlexError::Status(401, "x".into())), "key_rejected");
        assert_eq!(kind(OpenAlexError::Network("x".into())), "network");
        assert_eq!(kind(OpenAlexError::NotFound), "not_found");
    }
}
