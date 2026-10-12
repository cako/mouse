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
