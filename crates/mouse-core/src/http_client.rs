use std::fs::OpenOptions;
use std::io::{Read, Seek, SeekFrom, Write};
use std::path::PathBuf;
use std::sync::Mutex;
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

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

fn dotenv_candidates() -> Vec<std::path::PathBuf> {
    let mut candidates = vec![
        std::path::PathBuf::from(".env"),
        std::path::PathBuf::from("../.env"),
        std::path::PathBuf::from("../../.env"),
    ];
    if let Some(home) = std::env::var_os("HOME") {
        candidates.push(std::path::PathBuf::from(home).join(".mouse").join(".env"));
    }
    candidates
}

/// Searches `.env`, `../.env`, `../../.env`, and `~/.mouse/.env` for the highest-priority
/// non-empty variable among `var_names`, returning `(matched_name, value)`.
///
/// Within each file, `var_names` order takes precedence over file line order.
pub fn find_first_env_var_in_dotenv(var_names: &[&str]) -> Option<(String, String)> {
    for path in dotenv_candidates() {
        let Ok(content) = std::fs::read_to_string(&path) else {
            continue;
        };
        for &var_name in var_names {
            let prefix = format!("{var_name}=");
            for raw_line in content.lines() {
                let line = raw_line.trim();
                if line.is_empty() || line.starts_with('#') {
                    continue;
                }
                let line = line.strip_prefix("export ").map(str::trim).unwrap_or(line);
                if let Some(val) = line.strip_prefix(&prefix) {
                    let cleaned = val.trim().trim_matches('"').trim_matches('\'').trim();
                    if !cleaned.is_empty() {
                        return Some((var_name.to_string(), cleaned.to_string()));
                    }
                }
            }
        }
    }
    None
}

/// Searches `.env`, `../.env`, `../../.env`, and `~/.mouse/.env` for the first non-empty
/// value among `var_names`.
pub fn find_env_var_in_dotenv(var_names: &[&str]) -> Option<String> {
    find_first_env_var_in_dotenv(var_names).map(|(_, val)| val)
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

    find_env_var_in_dotenv(var_names)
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

/// Enforces a minimum spacing between consecutive requests sharing `last_req`.
pub fn wait_for_rate_limit(last_req: &Mutex<Option<Instant>>, min_spacing: Duration) {
    let mut last = last_req.lock().unwrap_or_else(|e| e.into_inner());
    if let Some(t) = *last {
        let elapsed = t.elapsed();
        if elapsed < min_spacing {
            std::thread::sleep(min_spacing - elapsed);
        }
    }
    *last = Some(Instant::now());
}

fn rate_limit_lock_dir() -> PathBuf {
    if let Some(dir) = std::env::var_os("MOUSE_RATE_LIMIT_DIR") {
        if !dir.is_empty() {
            return PathBuf::from(dir);
        }
    }
    if let Some(home) = std::env::var_os("HOME").or_else(|| std::env::var_os("USERPROFILE")) {
        if !home.is_empty() {
            return PathBuf::from(home).join(".mouse").join("locks");
        }
    }
    std::env::temp_dir().join("mouse-locks")
}

fn now_unix_ms() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or_default()
        .as_millis() as u64
}

fn wait_for_global_rate_limit_in_dir(
    lock_dir: &std::path::Path,
    provider: &str,
    last_req: &Mutex<Option<Instant>>,
    min_spacing: Duration,
) {
    let mut last = last_req.lock().unwrap_or_else(|e| e.into_inner());
    let sanitized: String = provider
        .chars()
        .filter(|c| c.is_ascii_alphanumeric() || *c == '_' || *c == '-')
        .collect();
    let provider_name = if sanitized.is_empty() {
        "default"
    } else {
        sanitized.as_str()
    };

    let lock_file = std::fs::create_dir_all(lock_dir).ok().and_then(|()| {
        let path = lock_dir.join(format!("{provider_name}.lock"));
        let file = OpenOptions::new()
            .read(true)
            .write(true)
            .create(true)
            .truncate(false)
            .open(path)
            .ok()?;
        file.lock().ok()?;
        Some(file)
    });

    if let Some(mut file) = lock_file {
        let mut buf = String::new();
        let _ = file.seek(SeekFrom::Start(0));
        let _ = file.read_to_string(&mut buf);
        let file_last_ms = buf.trim().parse::<u64>().ok();

        let in_proc_wait = last
            .map(|t| min_spacing.saturating_sub(t.elapsed()))
            .unwrap_or(Duration::ZERO);
        let spacing_ms = min_spacing.as_millis() as u64;
        let cross_proc_wait = file_last_ms
            .and_then(|prev_ms| {
                let now = now_unix_ms();
                if now >= prev_ms {
                    let elapsed_ms = now - prev_ms;
                    if elapsed_ms < spacing_ms {
                        Some(Duration::from_millis(spacing_ms - elapsed_ms))
                    } else {
                        None
                    }
                } else {
                    None
                }
            })
            .unwrap_or(Duration::ZERO);

        let wait = in_proc_wait.max(cross_proc_wait).min(min_spacing);
        if !wait.is_zero() {
            std::thread::sleep(wait);
        }

        let stamped_ms = now_unix_ms();
        let _ = file.seek(SeekFrom::Start(0));
        let _ = file.set_len(0);
        let _ = file.write_all(stamped_ms.to_string().as_bytes());
        let _ = file.flush();
        *last = Some(Instant::now());
        let _ = file.unlock();
        return;
    }

    // Fallback to in-process rate limiting if lockfile directory is unavailable.
    if let Some(t) = *last {
        let elapsed = t.elapsed();
        if elapsed < min_spacing {
            std::thread::sleep(min_spacing - elapsed);
        }
    }
    *last = Some(Instant::now());
}

/// Enforces a minimum spacing between consecutive requests to `provider` both within
/// this process (via `last_req`) and across all Mouse processes on this machine
/// (via an exclusive OS lockfile in `~/.mouse/locks/<provider>.lock`).
pub fn wait_for_global_rate_limit(
    provider: &str,
    last_req: &Mutex<Option<Instant>>,
    min_spacing: Duration,
) {
    let dir = rate_limit_lock_dir();
    wait_for_global_rate_limit_in_dir(&dir, provider, last_req, min_spacing);
}

/// Parses an integer-seconds `Retry-After` HTTP header, capped at 30 seconds.
pub fn parse_retry_after(headers: &reqwest::header::HeaderMap) -> Option<Duration> {
    let raw = headers.get(reqwest::header::RETRY_AFTER)?.to_str().ok()?;
    let secs = raw.trim().parse::<u64>().ok()?;
    Some(Duration::from_secs(secs.min(30)))
}

/// Executes a blocking HTTP request with per-API minimum spacing and exponential
/// backoff on HTTP 429 (Too Many Requests) and 503 (Service Unavailable).
pub fn send_with_backoff<F>(
    last_req: &Mutex<Option<Instant>>,
    min_spacing: Duration,
    max_retries: usize,
    mut build_req: F,
) -> Result<reqwest::blocking::Response, reqwest::Error>
where
    F: FnMut() -> reqwest::blocking::RequestBuilder,
{
    let mut attempt = 0usize;
    loop {
        wait_for_rate_limit(last_req, min_spacing);
        let resp = build_req().send()?;
        let status = resp.status().as_u16();
        if (status == 429 || status == 503) && attempt < max_retries {
            let wait = parse_retry_after(resp.headers())
                .unwrap_or_else(|| Duration::from_millis(1000 * (1u64 << attempt)))
                .min(Duration::from_secs(30));
            tracing::warn!(
                "HTTP {status} rate limit/unavailable; retrying in {}ms (attempt {}/{})",
                wait.as_millis(),
                attempt + 1,
                max_retries
            );
            std::thread::sleep(wait);
            attempt += 1;
            continue;
        }
        return Ok(resp);
    }
}

/// Executes a blocking HTTP request with global cross-process per-provider spacing
/// and exponential backoff on HTTP 429 and 503.
pub fn send_with_global_backoff<F>(
    provider: &str,
    last_req: &Mutex<Option<Instant>>,
    min_spacing: Duration,
    max_retries: usize,
    mut build_req: F,
) -> Result<reqwest::blocking::Response, reqwest::Error>
where
    F: FnMut() -> reqwest::blocking::RequestBuilder,
{
    let mut attempt = 0usize;
    loop {
        wait_for_global_rate_limit(provider, last_req, min_spacing);
        let resp = build_req().send()?;
        let status = resp.status().as_u16();
        if (status == 429 || status == 503) && attempt < max_retries {
            let wait = parse_retry_after(resp.headers())
                .unwrap_or_else(|| Duration::from_millis(1000 * (1u64 << attempt)))
                .min(Duration::from_secs(30));
            tracing::warn!(
                "HTTP {status} rate limit/unavailable for {provider}; retrying in {}ms (attempt {}/{})",
                wait.as_millis(),
                attempt + 1,
                max_retries
            );
            std::thread::sleep(wait);
            attempt += 1;
            continue;
        }
        return Ok(resp);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn global_rate_limit_enforces_spacing_across_separate_mutexes() {
        let dir = tempfile::tempdir().expect("tempdir");
        let spacing = Duration::from_millis(80);
        let m1: Mutex<Option<Instant>> = Mutex::new(None);
        let m2: Mutex<Option<Instant>> = Mutex::new(None);

        wait_for_global_rate_limit_in_dir(dir.path(), "test_api", &m1, spacing);
        let t0 = Instant::now();
        // Separate mutex simulates a second process reading the shared lockfile.
        wait_for_global_rate_limit_in_dir(dir.path(), "test_api", &m2, spacing);
        let elapsed = t0.elapsed();
        assert!(
            elapsed >= Duration::from_millis(60),
            "expected cross-process spacing >= 60ms, got {:?}",
            elapsed
        );
    }
}
