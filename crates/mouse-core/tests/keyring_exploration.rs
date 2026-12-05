//! Exploration test for keyring functionality bug
//!
//! This test documents the current defect: when no env vars or .env files are present,
//! `find_gemini_api_key()` returns `None` even when a key may be stored in the OS keyring
//! by mouse-gui-qt.
//!
//! **Expected behavior (after fix):** Should check keyring when env vars and .env files are absent
//! **Current behavior (defect):** Only checks env vars and .env files, returns None

use mouse_core::llm_extractor::find_gemini_api_key;

/// Tests that `find_gemini_api_key()` returns `None` when:
/// - `GEMINI_API_KEY` env var is unset
/// - `GOOGLE_API_KEY` env var is unset
/// - No `.env` files are reachable in the search path
///
/// This documents the current defect state before the keyring integration is added.
#[test]
fn test_find_gemini_api_key_returns_none_without_env_or_dotenv() {
    // Save original environment to restore after test
    let original_gemini = std::env::var("GEMINI_API_KEY");
    let original_google = std::env::var("GOOGLE_API_KEY");

    // Remove the env vars for this test
    std::env::remove_var("GEMINI_API_KEY");
    std::env::remove_var("GOOGLE_API_KEY");

    // Ensure no .env files exist in the search paths by using a temporary directory
    // that is not a parent of any .env file
    let temp_dir = tempfile::tempdir().expect("Failed to create temp dir");
    let original_cwd = std::env::current_dir().expect("Failed to get current dir");

    // Change to the temp directory - this ensures .env, ../.env, and ../../.env won't be found
    std::env::set_current_dir(temp_dir.path()).expect("Failed to change to temp dir");

    // Also ensure HOME is not set or doesn't have ~/.mouse/.env
    // (the function checks HOME/.mouse/.env, so we need to handle that)
    let original_home = std::env::var_os("HOME");

    // Set HOME to a temp directory that definitely doesn't have .mouse/.env
    let new_home = temp_dir.path();
    std::env::set_var("HOME", new_home);

    // Now call the function - it should return None because no env vars or .env files are present
    let result = find_gemini_api_key();

    // Assert: the function returns None when no keys are available in env or .env files
    assert!(
        result.is_none(),
        "Expected None when GEMINI_API_KEY and GOOGLE_API_KEY are unset and no .env files exist, got {:?}",
        result
    );

    // Restore original environment
    std::env::set_current_dir(original_cwd).expect("Failed to restore cwd");

    if let Ok(val) = original_gemini {
        std::env::set_var("GEMINI_API_KEY", val);
    }
    if let Ok(val) = original_google {
        std::env::set_var("GOOGLE_API_KEY", val);
    }
    if let Some(home) = original_home {
        std::env::set_var("HOME", home);
    } else {
        std::env::remove_var("HOME");
    }
}
