//! Preservation tests for credential resolution behavior.
//!
//! These tests verify that the existing credential resolution behavior is preserved:
//! - Environment variables take priority over .env files
//! - Both GEMINI_API_KEY and GOOGLE_API_KEY are checked
//! - .env file fallback works correctly
//!
//! These tests should PASS on the unfixed code (before keyring integration is added)
//! to ensure they can catch regressions after the keyring feature is implemented.

use mouse_core::llm_extractor::{
    find_gemini_api_key, find_llm_credential, find_openrouter_api_key, LlmCredential, LlmProvider,
};
use std::ffi::OsString;
use std::path::PathBuf;
use std::sync::Mutex;

static ENV_LOCK: Mutex<()> = Mutex::new(());

struct EnvGuard {
    _lock: std::sync::MutexGuard<'static, ()>,
    original_gemini: Option<OsString>,
    original_google: Option<OsString>,
    original_openrouter: Option<OsString>,
    original_provider: Option<OsString>,
    original_home: Option<OsString>,
    original_cwd: PathBuf,
}

impl EnvGuard {
    fn lock() -> Self {
        let lock = ENV_LOCK.lock().unwrap_or_else(|e| e.into_inner());
        Self {
            _lock: lock,
            original_gemini: std::env::var_os("GEMINI_API_KEY"),
            original_google: std::env::var_os("GOOGLE_API_KEY"),
            original_openrouter: std::env::var_os("OPENROUTER_API_KEY"),
            original_provider: std::env::var_os("MOUSE_LLM_PROVIDER"),
            original_home: std::env::var_os("HOME"),
            original_cwd: std::env::current_dir().expect("Failed to get current dir"),
        }
    }
}

impl Drop for EnvGuard {
    fn drop(&mut self) {
        let _ = std::env::set_current_dir(&self.original_cwd);
        match &self.original_gemini {
            Some(val) => std::env::set_var("GEMINI_API_KEY", val),
            None => std::env::remove_var("GEMINI_API_KEY"),
        }
        match &self.original_google {
            Some(val) => std::env::set_var("GOOGLE_API_KEY", val),
            None => std::env::remove_var("GOOGLE_API_KEY"),
        }
        match &self.original_openrouter {
            Some(val) => std::env::set_var("OPENROUTER_API_KEY", val),
            None => std::env::remove_var("OPENROUTER_API_KEY"),
        }
        match &self.original_provider {
            Some(val) => std::env::set_var("MOUSE_LLM_PROVIDER", val),
            None => std::env::remove_var("MOUSE_LLM_PROVIDER"),
        }
        match &self.original_home {
            Some(val) => std::env::set_var("HOME", val),
            None => std::env::remove_var("HOME"),
        }
    }
}

/// Test that GEMINI_API_KEY from environment variable is returned.
/// Validates: Requirement 3.1 - env vars take priority
#[test]
fn test_find_gemini_api_key_from_env_gemini() {
    let _guard = EnvGuard::lock();

    // Isolate from .env files by using a temp directory
    let temp_dir = tempfile::tempdir().expect("Failed to create temp dir");
    std::env::set_current_dir(temp_dir.path()).expect("Failed to change to temp dir");
    std::env::set_var("HOME", temp_dir.path());

    // Set GEMINI_API_KEY
    std::env::set_var("GEMINI_API_KEY", "test_gemini_key_from_env");

    // Ensure GOOGLE_API_KEY is not set
    std::env::remove_var("GOOGLE_API_KEY");

    // Call the function
    let result = find_gemini_api_key();

    // Assert: the function returns the GEMINI_API_KEY value
    assert_eq!(
        result,
        Some("test_gemini_key_from_env".to_string()),
        "Expected GEMINI_API_KEY value from env var, got {:?}",
        result
    );
}

/// Test that GOOGLE_API_KEY from environment variable is returned when GEMINI_API_KEY is not set.
/// Validates: Requirement 3.1 - both env var names are checked
#[test]
fn test_find_gemini_api_key_from_env_google() {
    let _guard = EnvGuard::lock();

    // Isolate from .env files by using a temp directory
    let temp_dir = tempfile::tempdir().expect("Failed to create temp dir");
    std::env::set_current_dir(temp_dir.path()).expect("Failed to change to temp dir");
    std::env::set_var("HOME", temp_dir.path());

    // Remove GEMINI_API_KEY
    std::env::remove_var("GEMINI_API_KEY");

    // Set only GOOGLE_API_KEY
    std::env::set_var("GOOGLE_API_KEY", "test_google_key_from_env");

    // Call the function
    let result = find_gemini_api_key();

    // Assert: the function returns the GOOGLE_API_KEY value
    assert_eq!(
        result,
        Some("test_google_key_from_env".to_string()),
        "Expected GOOGLE_API_KEY value from env var, got {:?}",
        result
    );
}

/// Test that .env file fallback works when no env vars are set.
/// Validates: Requirement 3.2 - .env file fallback
#[test]
fn test_find_gemini_api_key_from_dotenv_file() {
    let _guard = EnvGuard::lock();

    // Remove env vars
    std::env::remove_var("GEMINI_API_KEY");
    std::env::remove_var("GOOGLE_API_KEY");

    // Create a temporary directory for the .env file
    let temp_dir = tempfile::tempdir().expect("Failed to create temp dir");

    // Write a .env file with GEMINI_API_KEY
    let env_content = "GEMINI_API_KEY=test_gemini_key_from_dotenv\n";
    std::fs::write(temp_dir.path().join(".env"), env_content).expect("Failed to write .env file");

    // Change to the temp directory so the .env file is found
    std::env::set_current_dir(temp_dir.path()).expect("Failed to change to temp dir");

    // Also set HOME to temp dir so ~/.mouse/.env would be checked there (but our .env takes precedence)
    std::env::set_var("HOME", temp_dir.path());

    // Call the function
    let result = find_gemini_api_key();

    // Assert: OS keyring (when enabled and populated) takes priority over .env files;
    // otherwise the .env file fallback returns the key from .env.
    #[cfg(feature = "keyring")]
    if let Some(keyring_key) = mouse_core::keyring::read_keyring_gemini_key() {
        assert_eq!(
            result,
            Some(keyring_key),
            "Expected OS keyring key to take priority over .env file"
        );
        return;
    }

    assert_eq!(
        result,
        Some("test_gemini_key_from_dotenv".to_string()),
        "Expected GEMINI_API_KEY value from .env file, got {:?}",
        result
    );
}

#[test]
fn test_find_openrouter_and_llm_credential_precedence() {
    let _guard = EnvGuard::lock();
    let temp_dir = tempfile::tempdir().expect("Failed to create temp dir");
    std::env::set_current_dir(temp_dir.path()).expect("Failed to change to temp dir");
    std::env::set_var("HOME", temp_dir.path());

    std::env::remove_var("OPENROUTER_API_KEY");
    std::env::remove_var("GEMINI_API_KEY");
    std::env::remove_var("GOOGLE_API_KEY");
    std::env::remove_var("MOUSE_LLM_PROVIDER");

    // 1. .env file: OPENROUTER_API_KEY beats GEMINI_API_KEY even if GEMINI appears first
    std::fs::write(
        temp_dir.path().join(".env"),
        "GEMINI_API_KEY=AIzaDotEnv\nOPENROUTER_API_KEY=sk-or-v1-dotenv\n",
    )
    .expect("Failed to write .env");

    #[cfg(feature = "keyring")]
    let keyring_or_key = mouse_core::keyring::read_keyring_openrouter_key();
    #[cfg(not(feature = "keyring"))]
    let keyring_or_key: Option<String> = None;

    if let Some(ref kr_or) = keyring_or_key {
        assert_eq!(find_openrouter_api_key(), Some(kr_or.clone()));
    } else {
        assert_eq!(
            find_openrouter_api_key(),
            Some("sk-or-v1-dotenv".to_string())
        );
    }

    // When keyring has no OpenRouter/Gemini key, .env OpenRouter wins
    #[cfg(feature = "keyring")]
    let keyring_has_any =
        keyring_or_key.is_some() || mouse_core::keyring::read_keyring_gemini_key().is_some();
    #[cfg(not(feature = "keyring"))]
    let keyring_has_any = false;

    if !keyring_has_any {
        assert_eq!(
            find_llm_credential(),
            Some(LlmCredential {
                provider: LlmProvider::OpenRouter,
                api_key: "sk-or-v1-dotenv".to_string(),
            })
        );
    }

    // 2. Env GEMINI_API_KEY beats .env OPENROUTER_API_KEY (Environment > .env)
    std::env::set_var("GEMINI_API_KEY", "AIzaFromEnv");
    assert_eq!(
        find_llm_credential(),
        Some(LlmCredential {
            provider: LlmProvider::Gemini,
            api_key: "AIzaFromEnv".to_string(),
        })
    );

    // 3. Env OPENROUTER_API_KEY beats Env GEMINI_API_KEY (same tier)
    std::env::set_var("OPENROUTER_API_KEY", "sk-or-v1-env");
    assert_eq!(
        find_llm_credential(),
        Some(LlmCredential {
            provider: LlmProvider::OpenRouter,
            api_key: "sk-or-v1-env".to_string(),
        })
    );

    // 4. MOUSE_LLM_PROVIDER=gemini forces Gemini even when OPENROUTER_API_KEY is set
    std::env::set_var("MOUSE_LLM_PROVIDER", "gemini");
    assert_eq!(
        find_llm_credential(),
        Some(LlmCredential {
            provider: LlmProvider::Gemini,
            api_key: "AIzaFromEnv".to_string(),
        })
    );

    // 5. sk-or- key pasted into GEMINI_API_KEY auto-detects as OpenRouter
    std::env::remove_var("OPENROUTER_API_KEY");
    std::env::remove_var("MOUSE_LLM_PROVIDER");
    std::env::set_var("GEMINI_API_KEY", "sk-or-v1-pasted-in-gemini");
    assert_eq!(
        find_llm_credential(),
        Some(LlmCredential {
            provider: LlmProvider::OpenRouter,
            api_key: "sk-or-v1-pasted-in-gemini".to_string(),
        })
    );

    // 6. ~/.mouse/.env OPENROUTER_API_KEY beats ./.env GEMINI_API_KEY
    std::env::remove_var("GEMINI_API_KEY");
    std::fs::write(
        temp_dir.path().join(".env"),
        "GEMINI_API_KEY=AIzaRepoDotEnv\n",
    )
    .expect("Failed to write repo .env");
    let mouse_dir = temp_dir.path().join(".mouse");
    std::fs::create_dir_all(&mouse_dir).expect("Failed to create .mouse dir");
    std::fs::write(
        mouse_dir.join(".env"),
        "OPENROUTER_API_KEY=sk-or-v1-home-mouse-dotenv\n",
    )
    .expect("Failed to write ~/.mouse/.env");
    if !keyring_has_any {
        assert_eq!(
            find_llm_credential(),
            Some(LlmCredential {
                provider: LlmProvider::OpenRouter,
                api_key: "sk-or-v1-home-mouse-dotenv".to_string(),
            })
        );
    }
}
