use std::time::Duration;

/// Safely construct a `reqwest::blocking::Client`.
///
/// If called from within an active Tokio asynchronous runtime context,
/// building `reqwest::blocking::Client` directly can panic because Tokio disallows
/// dropping or starting blocking runtimes in async contexts.
/// Spawning an isolated OS thread guarantees clean initialization.
pub fn create_blocking_http_client(
    timeout_secs: u64,
    user_agent: Option<&str>,
) -> reqwest::blocking::Client {
    let ua = user_agent.map(|s| s.to_string());
    if tokio::runtime::Handle::try_current().is_ok() {
        std::thread::spawn(move || {
            let mut builder =
                reqwest::blocking::Client::builder().timeout(Duration::from_secs(timeout_secs));
            if let Some(ref agent) = ua {
                builder = builder.user_agent(agent);
            }
            builder
                .build()
                .unwrap_or_else(|_| reqwest::blocking::Client::new())
        })
        .join()
        .unwrap_or_else(|_| reqwest::blocking::Client::new())
    } else {
        let mut builder =
            reqwest::blocking::Client::builder().timeout(Duration::from_secs(timeout_secs));
        if let Some(agent) = user_agent {
            builder = builder.user_agent(agent);
        }
        builder
            .build()
            .unwrap_or_else(|_| reqwest::blocking::Client::new())
    }
}

/// Searches for the first non-empty value among `var_names` in process environment,
/// `.env`, `../.env`, `../../.env`, and `~/.mouse/.env`.
pub fn find_env_var(var_names: &[&str]) -> Option<String> {
    for &var_name in var_names {
        if let Ok(val) = std::env::var(var_name) {
            let trimmed = val.trim();
            if !trimmed.is_empty() {
                return Some(trimmed.to_string());
            }
        }
    }

    let mut candidates = vec![
        std::path::PathBuf::from(".env"),
        std::path::PathBuf::from("../.env"),
        std::path::PathBuf::from("../../.env"),
    ];
    if let Some(home) = std::env::var_os("HOME") {
        candidates.push(std::path::PathBuf::from(home).join(".mouse").join(".env"));
    }

    for path in candidates {
        if let Ok(content) = std::fs::read_to_string(&path) {
            for raw_line in content.lines() {
                let line = raw_line.trim();
                if line.is_empty() || line.starts_with('#') {
                    continue;
                }
                let line = line.strip_prefix("export ").map(str::trim).unwrap_or(line);
                for &var_name in var_names {
                    let prefix = format!("{var_name}=");
                    if let Some(val) = line.strip_prefix(&prefix) {
                        let cleaned = val.trim().trim_matches('"').trim_matches('\'').trim();
                        if !cleaned.is_empty() {
                            return Some(cleaned.to_string());
                        }
                    }
                }
            }
        }
    }

    None
}

/// Safely execute a blocking closure that may use `reqwest::blocking`.
///
/// If the current thread is currently executing inside a Tokio runtime context,
/// invoking `send()` on a `reqwest::blocking::Client` will panic with
/// "Cannot drop a runtime in a context where blocking is not allowed".
/// This wrapper runs the closure on a separate OS thread without Tokio when needed.
pub fn run_blocking_safe<F, R>(f: F) -> R
where
    F: FnOnce() -> R + Send + 'static,
    R: Send + 'static,
{
    if tokio::runtime::Handle::try_current().is_ok() {
        std::thread::spawn(f)
            .join()
            .unwrap_or_else(|_| panic!("run_blocking_safe thread panicked"))
    } else {
        f()
    }
}
