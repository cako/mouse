//! OS keyring credential resolution.
//!
//! Reads API key pools stored by `mouse-gui-qt` (or `mouse-cli`)
//! under service `"mouse"` and usernames `"gemini_api_key"` / `"openrouter_api_key"`.
//! - Linux: FreeDesktop Secret Service (`application = "mouse"`, `service = "mouse"`, `username = <username>`).
//! - Windows: Windows Credential Manager generic credential (`target = "mouse/<username>"`, UTF-8 blob).

use std::collections::HashSet;

use serde::Deserialize;

#[derive(Debug, Deserialize)]
struct KeyringPool {
    keys: Option<Vec<KeyringEntry>>,
    active: Option<i64>,
}

#[derive(Debug, Deserialize)]
struct KeyringEntry {
    #[allow(dead_code)]
    label: Option<String>,
    key: Option<String>,
}

/// Parses a keyring payload stored by `mouse-gui-qt`'s `SecretStore` and returns all
/// deduplicated keys with the `active` key placed first.
///
/// Supports both:
/// - Multi-key JSON pool: `{"keys":[{"label":"...","key":"..."},...],"active":N}`
/// - Legacy plain-text single key (any non-empty string not starting with `{`)
pub(crate) fn parse_keyring_pool_all(raw: &str) -> Vec<String> {
    let trimmed = raw.trim();
    if trimmed.is_empty() {
        return Vec::new();
    }

    if trimmed.starts_with('{') {
        let Ok(pool) = serde_json::from_str::<KeyringPool>(trimmed) else {
            return Vec::new();
        };
        let Some(entries) = pool.keys else {
            return Vec::new();
        };
        let raw_active = pool.active.unwrap_or(0);

        let mut deduped: Vec<String> = Vec::new();
        let mut seen: HashSet<String> = HashSet::new();
        let mut resolved_active: usize = 0;

        for (i, entry) in entries.into_iter().enumerate() {
            let Some(val) = entry.key else {
                continue;
            };
            let val_trimmed = val.trim();
            if val_trimmed.is_empty() {
                continue;
            }
            if !seen.insert(val_trimmed.to_string()) {
                continue;
            }
            if i as i64 == raw_active {
                resolved_active = deduped.len();
            }
            deduped.push(val_trimmed.to_string());
        }

        if deduped.is_empty() {
            return Vec::new();
        }
        let idx = resolved_active.min(deduped.len() - 1);
        deduped.rotate_left(idx);
        return deduped;
    }

    vec![trimmed.to_string()]
}

/// Parses a keyring payload stored by `mouse-gui-qt`'s `SecretStore`.
///
/// Returns only the active key (see [`parse_keyring_pool_all`] for the full ordered pool).
#[cfg(test)]
pub(crate) fn parse_keyring_pool(raw: &str) -> Option<String> {
    parse_keyring_pool_all(raw).into_iter().next()
}

/// Reads the full ordered API key pool for `username` from the OS keyring (active key first).
///
/// Setting the environment variable `MOUSE_NO_KEYRING` skips the keyring, so that tests
/// cannot reach the user's real keys.
pub fn read_keyring_keys(username: &str) -> Vec<String> {
    if std::env::var_os("MOUSE_NO_KEYRING").is_some() {
        return Vec::new();
    }
    let uname = username.to_string();
    crate::http_client::run_blocking_safe(move || read_keyring_keys_blocking(&uname))
}

/// Reads the active API key for `username` from the OS keyring.
///
/// Queries the platform credential store matching `mouse-gui-qt`'s `SecretStore`:
/// - Linux (FreeDesktop Secret Service): `application = "mouse"`, `service = "mouse"`, `username = <username>`.
/// - Windows (Credential Manager): generic credential with target `"mouse/<username>"` and UTF-8 blob.
///
/// Returns `None` and logs at `tracing::debug!` on any error (keyring unavailable,
/// collection locked, item missing, or invalid payload).
///
/// Setting the environment variable `MOUSE_NO_KEYRING` skips the keyring, so that tests
/// cannot reach the user's real keys.
pub fn read_keyring_key(username: &str) -> Option<String> {
    read_keyring_keys(username).into_iter().next()
}

/// Reads the active Gemini API key from the OS keyring (`username = "gemini_api_key"`).
pub fn read_keyring_gemini_key() -> Option<String> {
    read_keyring_key("gemini_api_key")
}

/// Reads all Gemini API keys from the OS keyring (active key first).
pub fn read_keyring_gemini_keys() -> Vec<String> {
    read_keyring_keys("gemini_api_key")
}

/// Reads the active OpenRouter API key from the OS keyring (`username = "openrouter_api_key"`).
pub fn read_keyring_openrouter_key() -> Option<String> {
    read_keyring_key("openrouter_api_key")
}

/// Reads all OpenRouter API keys from the OS keyring (active key first).
pub fn read_keyring_openrouter_keys() -> Vec<String> {
    read_keyring_keys("openrouter_api_key")
}

/// Reads the Mathpix App ID from the OS keyring (`username = "mathpix_app_id"`).
pub fn read_keyring_mathpix_app_id() -> Option<String> {
    read_keyring_key("mathpix_app_id")
}

/// Reads the Mathpix App Key from the OS keyring (`username = "mathpix_app_key"`).
pub fn read_keyring_mathpix_app_key() -> Option<String> {
    read_keyring_key("mathpix_app_key")
}

/// Reads the active OpenAlex API key from the OS keyring (`username = "openalex_api_key"`).
pub fn read_keyring_openalex_key() -> Option<String> {
    read_keyring_key("openalex_api_key")
}

/// Reads the active Semantic Scholar API key from the OS keyring (`username = "semantic_scholar_api_key"`).
pub fn read_keyring_s2_key() -> Option<String> {
    read_keyring_key("semantic_scholar_api_key")
}

#[cfg(target_os = "linux")]
fn read_keyring_keys_blocking(username: &str) -> Vec<String> {
    use std::collections::HashMap;

    use secret_service::blocking::SecretService;
    use secret_service::EncryptionType;

    let ss = match SecretService::connect(EncryptionType::Dh) {
        Ok(ss) => ss,
        Err(e) => {
            tracing::debug!("OS keyring unavailable (SecretService::connect): {e}");
            return Vec::new();
        }
    };

    let collection = match ss.get_default_collection() {
        Ok(c) => c,
        Err(e) => {
            tracing::debug!("OS keyring default collection unavailable: {e}");
            return Vec::new();
        }
    };

    match collection.is_locked() {
        Ok(true) => {
            if let Err(e) = collection.unlock() {
                tracing::debug!("OS keyring default collection unlock failed: {e}");
                return Vec::new();
            }
        }
        Ok(false) => {}
        Err(e) => {
            tracing::debug!("OS keyring collection lock check failed: {e}");
            return Vec::new();
        }
    }

    let mut attrs = HashMap::new();
    attrs.insert("application", "mouse");
    attrs.insert("service", "mouse");
    attrs.insert("username", username);

    let items = match collection.search_items(attrs) {
        Ok(items) => items,
        Err(e) => {
            tracing::debug!("OS keyring search_items failed: {e}");
            return Vec::new();
        }
    };

    let Some(item) = items.into_iter().next() else {
        tracing::debug!("OS keyring has no entry for mouse/{username}");
        return Vec::new();
    };

    if matches!(item.is_locked(), Ok(true)) {
        if let Err(e) = item.unlock() {
            tracing::debug!("OS keyring item unlock failed: {e}");
            return Vec::new();
        }
    }

    let secret_bytes = match item.get_secret() {
        Ok(bytes) => bytes,
        Err(e) => {
            tracing::debug!("OS keyring get_secret failed: {e}");
            return Vec::new();
        }
    };

    let raw = match String::from_utf8(secret_bytes) {
        Ok(s) => s,
        Err(e) => {
            tracing::debug!("OS keyring secret is not valid UTF-8: {e}");
            return Vec::new();
        }
    };

    parse_keyring_pool_all(&raw)
}

#[cfg(target_os = "windows")]
fn read_keyring_keys_blocking(username: &str) -> Vec<String> {
    use std::ffi::OsStr;
    use std::os::windows::ffi::OsStrExt;

    use windows_sys::Win32::Foundation::{GetLastError, ERROR_NOT_FOUND};
    use windows_sys::Win32::Security::Credentials::{
        CredFree, CredReadW, CREDENTIALW, CRED_TYPE_GENERIC,
    };

    let target: Vec<u16> = OsStr::new(&format!("mouse/{username}"))
        .encode_wide()
        .chain(std::iter::once(0))
        .collect();

    let mut cred: *mut CREDENTIALW = std::ptr::null_mut();
    let ok = unsafe { CredReadW(target.as_ptr(), CRED_TYPE_GENERIC, 0, &mut cred) };
    if ok == 0 {
        let err = unsafe { GetLastError() };
        if err == ERROR_NOT_FOUND {
            tracing::debug!("OS keyring has no entry for mouse/{username}");
        } else {
            tracing::debug!("Windows Credential Manager read error: {err}");
        }
        return Vec::new();
    }

    let raw = if !cred.is_null() {
        let bytes = unsafe {
            let c = &*cred;
            if !c.CredentialBlob.is_null() && c.CredentialBlobSize > 0 {
                std::slice::from_raw_parts(c.CredentialBlob, c.CredentialBlobSize as usize).to_vec()
            } else {
                Vec::new()
            }
        };
        unsafe { CredFree(cred.cast()) };
        match String::from_utf8(bytes) {
            Ok(s) => s,
            Err(e) => {
                tracing::debug!("OS keyring secret is not valid UTF-8: {e}");
                return Vec::new();
            }
        }
    } else {
        return Vec::new();
    };

    parse_keyring_pool_all(&raw)
}

#[cfg(not(any(target_os = "linux", target_os = "windows")))]
fn read_keyring_keys_blocking(username: &str) -> Vec<String> {
    tracing::debug!("OS keyring reading is not implemented on this platform for mouse/{username}");
    Vec::new()
}

#[cfg(test)]
mod tests {
    use super::parse_keyring_pool;

    #[test]
    fn empty_string_returns_none() {
        assert_eq!(parse_keyring_pool(""), None);
        assert_eq!(parse_keyring_pool("   \n\t "), None);
    }

    #[test]
    fn legacy_plain_key_returns_trimmed_key() {
        assert_eq!(
            parse_keyring_pool("AIzaPlain"),
            Some("AIzaPlain".to_string())
        );
        assert_eq!(
            parse_keyring_pool("  AIzaPlain \n"),
            Some("AIzaPlain".to_string())
        );
    }

    #[test]
    fn malformed_json_returns_none() {
        assert_eq!(parse_keyring_pool("{malformed json"), None);
        assert_eq!(parse_keyring_pool("{}"), None);
        assert_eq!(parse_keyring_pool(r#"{"keys": []}"#), None);
    }

    #[test]
    fn multi_key_json_active_zero() {
        let payload = r#"{"keys":[{"label":"Default","key":"AIzaFirst"},{"label":"Backup","key":"AIzaSecond"}],"active":0}"#;
        assert_eq!(parse_keyring_pool(payload), Some("AIzaFirst".to_string()));
    }

    #[test]
    fn multi_key_json_active_one() {
        let payload = r#"{"keys":[{"label":"Default","key":"AIzaFirst"},{"label":"Backup","key":"AIzaSecond"}],"active":1}"#;
        assert_eq!(parse_keyring_pool(payload), Some("AIzaSecond".to_string()));
    }

    #[test]
    fn duplicate_keys_are_deduplicated_and_active_adjusted() {
        let payload = r#"{"keys":[{"label":"A","key":"AIzaDup"},{"label":"B","key":"AIzaDup"},{"label":"C","key":"AIzaUnique"}],"active":2}"#;
        assert_eq!(parse_keyring_pool(payload), Some("AIzaUnique".to_string()));
    }

    #[test]
    fn out_of_bounds_active_clamps_to_first_or_last() {
        let payload = r#"{"keys":[{"label":"A","key":"AIzaFirst"},{"label":"B","key":"AIzaSecond"}],"active":99}"#;
        assert_eq!(parse_keyring_pool(payload), Some("AIzaFirst".to_string()));
    }

    #[test]
    fn pool_all_returns_active_key_first_then_remaining() {
        let payload = r#"{"keys":[{"label":"A","key":"AIzaFirst"},{"label":"B","key":"AIzaSecond"},{"label":"C","key":"AIzaThird"}],"active":1}"#;
        assert_eq!(
            super::parse_keyring_pool_all(payload),
            vec![
                "AIzaSecond".to_string(),
                "AIzaThird".to_string(),
                "AIzaFirst".to_string(),
            ]
        );
    }
}
