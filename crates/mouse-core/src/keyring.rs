//! OS keyring credential resolution via FreeDesktop Secret Service.
//!
//! Reads API key pools stored by `mouse-gui-qt` (or `mouse-cli`)
//! under service `"mouse"` and usernames `"gemini_api_key"` / `"openrouter_api_key"`.

use std::collections::{HashMap, HashSet};

use secret_service::blocking::SecretService;
use secret_service::EncryptionType;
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

/// Parses a keyring payload stored by `mouse-gui-qt`'s `SecretStore`.
///
/// Supports both:
/// - Multi-key JSON pool: `{"keys":[{"label":"...","key":"..."},...],"active":N}`
/// - Legacy plain-text single key (any non-empty string not starting with `{`)
///
/// Deduplicates keys in order and adjusts `active` to match the deduplicated list,
/// returning `None` if empty or malformed.
pub(crate) fn parse_keyring_pool(raw: &str) -> Option<String> {
    let trimmed = raw.trim();
    if trimmed.is_empty() {
        return None;
    }

    if trimmed.starts_with('{') {
        let pool: KeyringPool = serde_json::from_str(trimmed).ok()?;
        let entries = pool.keys?;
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
            return None;
        }
        let idx = resolved_active.min(deduped.len() - 1);
        return deduped.into_iter().nth(idx);
    }

    Some(trimmed.to_string())
}

/// Reads the active API key for `username` from the OS keyring (FreeDesktop Secret Service).
///
/// Queries the default collection for attributes matching `mouse-gui-qt`'s `SecretStore`:
/// `application = "mouse"`, `service = "mouse"`, `username = <username>`.
///
/// Returns `None` and logs at `tracing::debug!` on any error (D-Bus unavailable,
/// collection locked, item missing, or invalid payload).
pub fn read_keyring_key(username: &str) -> Option<String> {
    let uname = username.to_string();
    crate::http_client::run_blocking_safe(move || read_keyring_key_blocking(&uname))
}

/// Reads the active Gemini API key from the OS keyring (`username = "gemini_api_key"`).
pub fn read_keyring_gemini_key() -> Option<String> {
    read_keyring_key("gemini_api_key")
}

/// Reads the active OpenRouter API key from the OS keyring (`username = "openrouter_api_key"`).
pub fn read_keyring_openrouter_key() -> Option<String> {
    read_keyring_key("openrouter_api_key")
}

fn read_keyring_key_blocking(username: &str) -> Option<String> {
    let ss = match SecretService::connect(EncryptionType::Dh) {
        Ok(ss) => ss,
        Err(e) => {
            tracing::debug!("OS keyring unavailable (SecretService::connect): {e}");
            return None;
        }
    };

    let collection = match ss.get_default_collection() {
        Ok(c) => c,
        Err(e) => {
            tracing::debug!("OS keyring default collection unavailable: {e}");
            return None;
        }
    };

    match collection.is_locked() {
        Ok(true) => {
            if let Err(e) = collection.unlock() {
                tracing::debug!("OS keyring default collection unlock failed: {e}");
                return None;
            }
        }
        Ok(false) => {}
        Err(e) => {
            tracing::debug!("OS keyring collection lock check failed: {e}");
            return None;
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
            return None;
        }
    };

    let Some(item) = items.into_iter().next() else {
        tracing::debug!("OS keyring has no entry for mouse/{username}");
        return None;
    };

    if matches!(item.is_locked(), Ok(true)) {
        if let Err(e) = item.unlock() {
            tracing::debug!("OS keyring item unlock failed: {e}");
            return None;
        }
    }

    let secret_bytes = match item.get_secret() {
        Ok(bytes) => bytes,
        Err(e) => {
            tracing::debug!("OS keyring get_secret failed: {e}");
            return None;
        }
    };

    let raw = match String::from_utf8(secret_bytes) {
        Ok(s) => s,
        Err(e) => {
            tracing::debug!("OS keyring secret is not valid UTF-8: {e}");
            return None;
        }
    };

    parse_keyring_pool(&raw)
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
}
