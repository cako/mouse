//! Preservation tests for credential resolution behavior.
//!
//! These tests verify that the existing credential resolution behavior is preserved:
//! - Environment variables take priority over .env files
//! - Both GEMINI_API_KEY and GOOGLE_API_KEY are checked
//! - .env file fallback works correctly
//!
//! They never reach the real keys: `EnvGuard` hides the environment, the `.env` files and the
//! OS keyring. Assertions compare with `==` inside `assert!`, so a failure prints no value.

use mouse_core::llm_extractor::{
    find_gemini_api_key, find_llm_credential, find_openrouter_api_key, LlmCredential, LlmProvider,
};
use std::ffi::OsString;
use std::path::PathBuf;
use std::sync::Mutex;

static ENV_LOCK: Mutex<()> = Mutex::new(());

const VARIABLES: [&str; 6] = [
    "GEMINI_API_KEY",
    "GOOGLE_API_KEY",
    "OPENROUTER_API_KEY",
    "MOUSE_LLM_PROVIDER",
    "MOUSE_NO_KEYRING",
    "HOME",
];

/// Moves the test to an empty home and working directory without any key, until dropped.
struct EnvGuard {
    _lock: std::sync::MutexGuard<'static, ()>,
    originals: Vec<(&'static str, Option<OsString>)>,
    original_cwd: PathBuf,
    dir: tempfile::TempDir,
}

impl EnvGuard {
    fn lock() -> Self {
        let lock = ENV_LOCK.lock().unwrap_or_else(|e| e.into_inner());
        // Keys are also looked for in two parent directories, so the test starts below those.
        let dir = tempfile::tempdir().expect("Failed to create temp dir");
        let guard = Self {
            _lock: lock,
            originals: VARIABLES
                .iter()
                .map(|&name| (name, std::env::var_os(name)))
                .collect(),
            original_cwd: std::env::current_dir().expect("Failed to get current dir"),
            dir,
        };
        for name in VARIABLES {
            std::env::remove_var(name);
        }
        std::env::set_var("MOUSE_NO_KEYRING", "1");
        std::env::set_var("HOME", guard.path());
        std::fs::create_dir_all(guard.path()).expect("Failed to create test dir");
        std::env::set_current_dir(guard.path()).expect("Failed to change to test dir");
        guard
    }

    fn path(&self) -> PathBuf {
        self.dir.path().join("a").join("b")
    }
}

impl Drop for EnvGuard {
    fn drop(&mut self) {
        let _ = std::env::set_current_dir(&self.original_cwd);
        for (name, value) in &self.originals {
            match value {
                Some(value) => std::env::set_var(name, value),
                None => std::env::remove_var(name),
            }
        }
    }
}

fn credential(provider: LlmProvider, api_key: &str) -> Option<LlmCredential> {
    Some(LlmCredential {
        provider,
        api_key: api_key.to_string(),
    })
}

#[test]
fn test_no_key_is_found_without_env_dotenv_or_keyring() {
    let _guard = EnvGuard::lock();
    assert!(find_gemini_api_key().is_none());
    assert!(find_openrouter_api_key().is_none());
    assert!(find_llm_credential().is_none());
}

#[test]
fn test_find_gemini_api_key_from_env() {
    let _guard = EnvGuard::lock();
    std::env::set_var("GOOGLE_API_KEY", "test_google_key_from_env");
    assert!(find_gemini_api_key().as_deref() == Some("test_google_key_from_env"));
    std::env::set_var("GEMINI_API_KEY", "test_gemini_key_from_env");
    assert!(find_gemini_api_key().as_deref() == Some("test_gemini_key_from_env"));
}

#[test]
fn test_find_gemini_api_key_from_dotenv_file() {
    let guard = EnvGuard::lock();
    std::fs::write(
        guard.path().join(".env"),
        "GEMINI_API_KEY=test_gemini_key_from_dotenv\n",
    )
    .expect("Failed to write .env");
    assert!(find_gemini_api_key().as_deref() == Some("test_gemini_key_from_dotenv"));
}

#[test]
fn test_find_openrouter_and_llm_credential_precedence() {
    let guard = EnvGuard::lock();
    let mouse_dir = guard.path().join(".mouse");
    std::fs::create_dir_all(&mouse_dir).expect("Failed to create .mouse dir");

    // 1. Default priority in the same .env tier: Gemini beats OpenRouter.
    std::fs::write(
        guard.path().join(".env"),
        "OPENROUTER_API_KEY=sk-or-v1-dotenv\nGEMINI_API_KEY=AIzaDotEnv\n",
    )
    .expect("Failed to write .env");
    assert!(find_openrouter_api_key().as_deref() == Some("sk-or-v1-dotenv"));
    assert!(find_llm_credential() == credential(LlmProvider::Gemini, "AIzaDotEnv"));

    // 2. Setting llm_provider_priority="openrouter" in config.json flips same-tier precedence.
    std::fs::write(
        mouse_dir.join("config.json"),
        r#"{"llm_provider_priority":"openrouter"}"#,
    )
    .expect("Failed to write config.json");
    assert!(find_llm_credential() == credential(LlmProvider::OpenRouter, "sk-or-v1-dotenv"));

    // 3. Env GEMINI_API_KEY beats .env OPENROUTER_API_KEY (Environment > .env).
    std::env::set_var("GEMINI_API_KEY", "AIzaFromEnv");
    assert!(find_llm_credential() == credential(LlmProvider::Gemini, "AIzaFromEnv"));

    // 4. Env OPENROUTER_API_KEY beats Env GEMINI_API_KEY when config prefers OpenRouter.
    std::env::set_var("OPENROUTER_API_KEY", "sk-or-v1-env");
    assert!(find_llm_credential() == credential(LlmProvider::OpenRouter, "sk-or-v1-env"));

    // 5. MOUSE_LLM_PROVIDER=gemini forces Gemini even when config prefers OpenRouter.
    std::env::set_var("MOUSE_LLM_PROVIDER", "gemini");
    assert!(find_llm_credential() == credential(LlmProvider::Gemini, "AIzaFromEnv"));

    // 6. Back to default priority (Gemini first): Env Gemini beats Env OpenRouter.
    std::env::remove_var("MOUSE_LLM_PROVIDER");
    std::fs::write(
        mouse_dir.join("config.json"),
        r#"{"llm_provider_priority":"gemini"}"#,
    )
    .expect("Failed to write config.json");
    assert!(find_llm_credential() == credential(LlmProvider::Gemini, "AIzaFromEnv"));

    // 7. sk-or- key pasted into GEMINI_API_KEY auto-detects as OpenRouter.
    std::env::remove_var("OPENROUTER_API_KEY");
    std::env::set_var("GEMINI_API_KEY", "sk-or-v1-pasted-in-gemini");
    assert!(
        find_llm_credential() == credential(LlmProvider::OpenRouter, "sk-or-v1-pasted-in-gemini")
    );
}
