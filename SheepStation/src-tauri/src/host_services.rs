//! Host-owned service configuration store for opt-in host capabilities.
//!
//! Persists `~/Library/Application Support/SheepStation/host-services.json` with
//! atomic temp-file writes, `0600` file permissions, `0700` parent directory
//! creation, and symlink refusal.
//!
//! Trust boundary: this file is owned strictly by the SheepStation host UI and
//! is NEVER writable from the guest.

use crate::secure_json_store;
use serde::{Deserialize, Serialize};
use std::ffi::OsStr;
use std::fs;
use std::io::Read;
use std::os::unix::fs::PermissionsExt;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
#[cfg(test)]
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Mutex, OnceLock};
use std::time::{Duration, Instant};

pub const CONFIG_VERSION: u32 = 1;
pub const MAX_CONFIG_BYTES: u64 = 64 * 1024;
pub const MAX_PROFILE_ID_LEN: usize = 64;
pub const CLEAR_PROFILE_TIMEOUT: Duration = Duration::from_secs(10);
pub const WEBVIEW_HELPER_BINARY_NAME: &str = "sheepstation-web-helper";

#[cfg(test)]
static TMP_SEQ: AtomicU64 = AtomicU64::new(0);
static CONFIG_MUTATION_LOCK: OnceLock<Mutex<()>> = OnceLock::new();

fn with_mutation_lock<T>(f: impl FnOnce() -> Result<T, String>) -> Result<T, String> {
    secure_json_store::with_lock(&CONFIG_MUTATION_LOCK, "host services config", f)
}

/// Host WebView service settings stored inside `host-services.json`.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct HostWebViewConfig {
    #[serde(default)]
    pub enabled: bool,
    #[serde(default)]
    pub profile_id: Option<String>,
}

/// Hybrid Applications settings stored inside `host-services.json`.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct HostHybridConfig {
    #[serde(default)]
    pub enabled: bool,
}

/// On-disk root schema for `host-services.json`.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct HostServicesConfig {
    pub version: u32,
    #[serde(default)]
    pub webview: HostWebViewConfig,
    #[serde(default)]
    pub hybrid: HostHybridConfig,
}

impl Default for HostServicesConfig {
    fn default() -> Self {
        Self {
            version: CONFIG_VERSION,
            webview: HostWebViewConfig::default(),
            hybrid: HostHybridConfig::default(),
        }
    }
}

/// IPC view DTO returned by `get_host_webview_settings`,
/// `set_host_webview_settings`, and `clear_host_webview_profile`.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct HostWebViewSettingsView {
    pub enabled: bool,
    pub profile_id: Option<String>,
    pub helper_found: bool,
    pub helper_path: Option<String>,
}

/// Resolve `~/Library/Application Support/SheepStation/host-services.json`.
pub fn resolve_default_path() -> Result<PathBuf, String> {
    let home = std::env::var("HOME")
        .ok()
        .filter(|h| !h.is_empty())
        .ok_or_else(|| "HOME is not set; cannot resolve host services config path".to_string())?;
    Ok(PathBuf::from(home)
        .join("Library")
        .join("Application Support")
        .join("SheepStation")
        .join("host-services.json"))
}

/// Strict profile ID validator matching C++ `wv_validate_profile_id`:
/// 1..=64 ASCII `[A-Za-z0-9._-]`, and neither `"."` nor `".."`.
pub fn validate_profile_id(id: &str) -> Result<(), String> {
    let bytes = id.as_bytes();
    if bytes.is_empty() || bytes.len() > MAX_PROFILE_ID_LEN {
        return Err(
            "profile_id must be 1 to 64 ASCII characters (A-Z, a-z, 0-9, ., _, -)".to_string(),
        );
    }
    if id == "." || id == ".." {
        return Err("profile_id must not be '.' or '..'".to_string());
    }
    if !bytes
        .iter()
        .all(|&b| b.is_ascii_alphanumeric() || matches!(b, b'.' | b'_' | b'-'))
    {
        return Err(
            "profile_id may contain only ASCII letters, digits, '.', '_', or '-'".to_string(),
        );
    }
    Ok(())
}

/// Validate an entire `HostServicesConfig`.
pub fn validate_config(cfg: &HostServicesConfig) -> Result<(), String> {
    if cfg.version != CONFIG_VERSION {
        return Err(format!(
            "unsupported host-services.json version: {} (expected {})",
            cfg.version, CONFIG_VERSION
        ));
    }
    if let Some(ref profile_id) = cfg.webview.profile_id {
        validate_profile_id(profile_id)?;
    }
    Ok(())
}

/// Read and strictly parse `host-services.json` from `path`.
/// Missing file returns `(HostServicesConfig::default(), false)`.
/// Corrupt, symlinked, or unsupported files return `Err` without overwriting.
pub fn load_config_from_path(path: &Path) -> Result<(HostServicesConfig, bool), String> {
    let Some(content) =
        secure_json_store::read_secure_json_string(path, MAX_CONFIG_BYTES, "host services config")?
    else {
        return Ok((HostServicesConfig::default(), false));
    };

    let cfg: HostServicesConfig = serde_json::from_str(&content)
        .map_err(|e| format!("host services config is corrupt or has invalid schema: {e}"))?;
    validate_config(&cfg)?;
    Ok((cfg, true))
}

/// Best-effort loader for VM launch: missing or corrupt config fails closed
/// to disabled and ephemeral.
pub fn load_config_best_effort(path: &Path) -> HostServicesConfig {
    match load_config_from_path(path) {
        Ok((cfg, _)) => cfg,
        Err(err) => {
            eprintln!("[HOST-SERVICES] Failing closed to defaults: {err}");
            HostServicesConfig::default()
        }
    }
}

/// Atomically write `cfg` to `path` with `0600` permissions, rejecting symlinks.
pub fn save_config_atomic(path: &Path, cfg: &HostServicesConfig) -> Result<(), String> {
    validate_config(cfg)?;
    let mut json = serde_json::to_vec_pretty(cfg)
        .map_err(|e| format!("failed to serialize host services config: {e}"))?;
    json.push(b'\n');
    secure_json_store::write_secure_json_atomic(
        path,
        "host-services",
        &json,
        MAX_CONFIG_BYTES,
        "host services config",
    )
}

/// Read `hybrid.enabled` from `path`. Missing file returns `Ok(false)`.
pub fn get_hybrid_enabled_from_path(path: &Path) -> Result<bool, String> {
    let (cfg, _) = load_config_from_path(path)?;
    Ok(cfg.hybrid.enabled)
}

/// Update `hybrid.enabled` atomically, preserving `webview` settings.
pub fn set_hybrid_enabled_at_path(
    path: &Path,
    enabled: bool,
) -> Result<HostServicesConfig, String> {
    with_mutation_lock(|| {
        let (mut cfg, _) = load_config_from_path(path)?;
        cfg.version = CONFIG_VERSION;
        cfg.hybrid.enabled = enabled;
        save_config_atomic(path, &cfg)?;
        Ok(cfg)
    })
}

/// Update `webview` settings atomically, preserving any future config fields.
pub fn set_webview_settings(
    path: &Path,
    enabled: bool,
    profile_id: Option<String>,
) -> Result<HostServicesConfig, String> {
    with_mutation_lock(|| {
        if let Some(ref id) = profile_id {
            validate_profile_id(id)?;
        }
        let (mut cfg, _) = load_config_from_path(path)?;
        cfg.version = CONFIG_VERSION;
        cfg.webview = HostWebViewConfig {
            enabled,
            profile_id,
        };
        save_config_atomic(path, &cfg)?;
        Ok(cfg)
    })
}

fn is_executable_file(path: &Path) -> bool {
    let Ok(meta) = fs::metadata(path) else {
        return false;
    };
    if !meta.file_type().is_file() {
        return false;
    }
    #[cfg(unix)]
    {
        meta.permissions().mode() & 0o111 != 0
    }
    #[cfg(not(unix))]
    {
        true
    }
}

/// Resolve the WebView helper path without mutating process env.
/// When `env_override` is non-empty, it is authoritative (no fallback) so a
/// broken override cannot silently run a different binary.
pub fn resolve_webview_helper_path_with_env(
    env_override: Option<&OsStr>,
    engine_path: Option<&Path>,
) -> Option<PathBuf> {
    if let Some(raw) = env_override {
        if !raw.is_empty() {
            let candidate = PathBuf::from(raw);
            return is_executable_file(&candidate).then_some(candidate);
        }
    }
    let dir = engine_path?.parent()?;
    if dir.as_os_str().is_empty() {
        return None;
    }
    let candidate = dir.join(WEBVIEW_HELPER_BINARY_NAME);
    is_executable_file(&candidate).then_some(candidate)
}

/// Resolve `sheepstation-web-helper`: checks `NS_WEBVIEW_HELPER_BIN` first,
/// then sibling `sheepstation-web-helper` next to `engine_path`.
pub fn resolve_webview_helper_path(engine_path: Option<&Path>) -> Option<PathBuf> {
    let env_override = std::env::var_os("NS_WEBVIEW_HELPER_BIN");
    resolve_webview_helper_path_with_env(env_override.as_deref(), engine_path)
}

pub fn to_webview_settings_view(
    cfg: &HostServicesConfig,
    helper_path: Option<&Path>,
) -> HostWebViewSettingsView {
    HostWebViewSettingsView {
        enabled: cfg.webview.enabled,
        profile_id: cfg.webview.profile_id.clone(),
        helper_found: helper_path.is_some(),
        helper_path: helper_path.map(|p| p.display().to_string()),
    }
}

fn sanitize_stderr_snippet(bytes: &[u8]) -> String {
    let text = String::from_utf8_lossy(bytes);
    text.chars()
        .map(|c| if c.is_control() { ' ' } else { c })
        .collect::<String>()
        .trim()
        .to_string()
}

/// Invoke `helper_path --delete-profile-id <profile_id>` directly (no shell)
/// with a bounded timeout.
pub fn clear_webview_profile_with_timeout(
    helper_path: &Path,
    profile_id: &str,
    timeout: Duration,
) -> Result<(), String> {
    validate_profile_id(profile_id)?;
    if !is_executable_file(helper_path) {
        return Err(format!(
            "WebView helper is missing or not executable: {}",
            helper_path.display()
        ));
    }

    let mut child = Command::new(helper_path)
        .arg("--delete-profile-id")
        .arg(profile_id)
        .stdin(Stdio::null())
        .stdout(Stdio::null())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("failed to launch WebView helper: {e}"))?;

    // Drain stderr completely to EOF in small chunks while retaining only the first 4096 bytes,
    // so a chatty child emitting >68 KiB can never block on a full pipe until timeout.
    let stderr_handle = child.stderr.take().map(|mut stderr| {
        std::thread::spawn(move || {
            const MAX_RETAINED: usize = 4096;
            let mut retained = Vec::new();
            let mut chunk = [0u8; 1024];
            loop {
                match stderr.read(&mut chunk) {
                    Ok(0) => break,
                    Ok(n) => {
                        if retained.len() < MAX_RETAINED {
                            let take = (MAX_RETAINED - retained.len()).min(n);
                            retained.extend_from_slice(&chunk[..take]);
                        }
                    }
                    Err(e) if e.kind() == std::io::ErrorKind::Interrupted => continue,
                    Err(_) => break,
                }
            }
            retained
        })
    });

    let deadline = Instant::now() + timeout;
    let status = loop {
        match child.try_wait() {
            Ok(Some(status)) => break status,
            Ok(None) => {
                if Instant::now() >= deadline {
                    let _ = child.kill();
                    let _ = child.wait();
                    if let Some(h) = stderr_handle {
                        let _ = h.join();
                    }
                    return Err(format!(
                        "timed out clearing browser data for profile '{profile_id}' after {}s",
                        timeout.as_secs()
                    ));
                }
                std::thread::sleep(Duration::from_millis(25));
            }
            Err(e) => {
                let _ = child.kill();
                let _ = child.wait();
                if let Some(h) = stderr_handle {
                    let _ = h.join();
                }
                return Err(format!("failed waiting for WebView helper: {e}"));
            }
        }
    };

    let stderr_bytes = stderr_handle
        .and_then(|h| h.join().ok())
        .unwrap_or_default();
    if status.success() {
        return Ok(());
    }
    let detail = sanitize_stderr_snippet(&stderr_bytes);
    if detail.is_empty() {
        Err(format!(
            "WebView helper failed to clear profile '{profile_id}' (exit status: {status})"
        ))
    } else {
        Err(format!(
            "WebView helper failed to clear profile '{profile_id}': {detail}"
        ))
    }
}

pub fn clear_webview_profile(helper_path: &Path, profile_id: &str) -> Result<(), String> {
    clear_webview_profile_with_timeout(helper_path, profile_id, CLEAR_PROFILE_TIMEOUT)
}

/// Matches `ns_host_parse_bool_env` in `host_policy.h`: only ASCII
/// case-insensitive `"1"`, `"true"`, and `"yes"` are truthy; anything else fails closed.
fn is_webview_env_truthy(val: &str) -> bool {
    matches!(val.to_ascii_lowercase().as_str(), "1" | "true" | "yes")
}

/// Append host WebView launch env vars without overriding an explicit non-empty
/// `NS_WEBVIEW` or any explicit `NS_WEBVIEW_PROFILE_ID` (including `""`).
///
/// Empty `NS_WEBVIEW=""` is treated as unset to match `ns_host_parse_bool_env`.
/// When `host-services.json` is disabled, emits `NS_WEBVIEW=0` so a stale
/// `webview true` in a VM's `prefs` file cannot silently enable the service.
/// When enabled in ephemeral mode (`profile_id: None`, or invalid `profile_id`),
/// emits `NS_WEBVIEW_PROFILE_ID=""` so it overrides any stale `webview_profile`
/// in `prefs`.
pub fn apply_webview_launch_env(settings: &HostServicesConfig, env: &mut Vec<(String, String)>) {
    let explicit_webview = env
        .iter()
        .rev()
        .find(|(k, _)| k == "NS_WEBVIEW")
        .map(|(_, v)| v.as_str())
        .filter(|v| !v.is_empty());

    if !settings.webview.enabled {
        if explicit_webview.is_none() {
            env.push(("NS_WEBVIEW".to_string(), "0".to_string()));
        }
        return;
    }

    if let Some(val) = explicit_webview {
        if !is_webview_env_truthy(val) {
            return;
        }
    } else {
        env.push(("NS_WEBVIEW".to_string(), "1".to_string()));
    }

    if !env.iter().any(|(k, _)| k == "NS_WEBVIEW_PROFILE_ID") {
        let profile_val = match settings.webview.profile_id.as_deref() {
            Some(profile_id) if validate_profile_id(profile_id).is_ok() => profile_id,
            _ => "",
        };
        env.push(("NS_WEBVIEW_PROFILE_ID".to_string(), profile_val.to_string()));
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::os::unix::fs::symlink;

    fn make_temp_dir(label: &str) -> PathBuf {
        let dir = std::env::temp_dir().join(format!(
            "sheepstation-host-services-test-{label}-{}-{}",
            std::process::id(),
            TMP_SEQ.fetch_add(1, Ordering::Relaxed)
        ));
        fs::create_dir_all(&dir).unwrap();
        dir
    }

    fn write_script(path: &Path, body: &str, executable: bool) {
        fs::write(path, body).unwrap();
        let mode = if executable { 0o755 } else { 0o644 };
        fs::set_permissions(path, fs::Permissions::from_mode(mode)).unwrap();
    }

    #[test]
    fn missing_config_loads_disabled_ephemeral_default() {
        let dir = make_temp_dir("missing");
        let path = dir.join("host-services.json");
        let (cfg, exists) = load_config_from_path(&path).unwrap();
        assert!(!exists);
        assert_eq!(cfg.version, 1);
        assert!(!cfg.webview.enabled);
        assert_eq!(cfg.webview.profile_id, None);
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn atomic_save_reload_schema_and_0600_perms() {
        let dir = make_temp_dir("roundtrip");
        let path = dir.join("nested").join("host-services.json");

        let saved = set_webview_settings(&path, true, Some("work_profile-1.0".to_string())).unwrap();
        assert!(saved.webview.enabled);
        assert_eq!(saved.webview.profile_id.as_deref(), Some("work_profile-1.0"));

        let dir_mode = fs::metadata(dir.join("nested")).unwrap().permissions().mode() & 0o777;
        assert_eq!(dir_mode, 0o700);
        let file_mode = fs::metadata(&path).unwrap().permissions().mode() & 0o777;
        assert_eq!(file_mode, 0o600);

        let raw = fs::read_to_string(&path).unwrap();
        let val: serde_json::Value = serde_json::from_str(&raw).unwrap();
        assert_eq!(val["version"], 1);
        assert_eq!(val["webview"]["enabled"], true);
        assert_eq!(val["webview"]["profile_id"], "work_profile-1.0");

        let (reloaded, exists) = load_config_from_path(&path).unwrap();
        assert!(exists);
        assert_eq!(reloaded, saved);

        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn corrupt_or_unknown_schema_fails_closed_without_overwriting() {
        let dir = make_temp_dir("corrupt");
        let path = dir.join("host-services.json");

        let bad_json = "{not json";
        fs::write(&path, bad_json).unwrap();
        assert!(load_config_from_path(&path).is_err());
        assert!(set_webview_settings(&path, true, None).is_err());
        assert_eq!(fs::read_to_string(&path).unwrap(), bad_json);
        let fallback = load_config_best_effort(&path);
        assert!(!fallback.webview.enabled);
        assert_eq!(fallback.webview.profile_id, None);

        let bad_version = r#"{"version":2,"webview":{"enabled":true,"profile_id":"default"}}"#;
        fs::write(&path, bad_version).unwrap();
        assert!(load_config_from_path(&path).is_err());
        assert!(!load_config_best_effort(&path).webview.enabled);

        let unknown_field = r#"{"version":1,"webview":{"enabled":true,"profile_id":null,"extra":1}}"#;
        fs::write(&path, unknown_field).unwrap();
        assert!(load_config_from_path(&path).is_err());
        assert!(!load_config_best_effort(&path).webview.enabled);

        let bad_profile = r#"{"version":1,"webview":{"enabled":true,"profile_id":"../escape"}}"#;
        fs::write(&path, bad_profile).unwrap();
        assert!(load_config_from_path(&path).is_err());
        assert!(!load_config_best_effort(&path).webview.enabled);

        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn refuses_symlinked_file_and_parent_dir() {
        let dir = make_temp_dir("symlink");
        let real_file = dir.join("real.json");
        fs::write(&real_file, r#"{"version":1,"webview":{"enabled":false,"profile_id":null}}"#)
            .unwrap();
        let link_file = dir.join("host-services.json");
        symlink(&real_file, &link_file).unwrap();
        assert!(load_config_from_path(&link_file).is_err());
        assert!(set_webview_settings(&link_file, true, None).is_err());

        let real_dir = dir.join("real_dir");
        fs::create_dir_all(&real_dir).unwrap();
        let link_dir = dir.join("link_dir");
        symlink(&real_dir, &link_dir).unwrap();
        let under_link_dir = link_dir.join("host-services.json");
        assert!(set_webview_settings(&under_link_dir, true, None).is_err());

        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn validate_profile_id_matches_cpp_rules() {
        assert!(validate_profile_id("a").is_ok());
        assert!(validate_profile_id("default").is_ok());
        assert!(validate_profile_id("Work.Profile_01-beta").is_ok());
        assert!(validate_profile_id(&"a".repeat(64)).is_ok());

        assert!(validate_profile_id("").is_err());
        assert!(validate_profile_id(".").is_err());
        assert!(validate_profile_id("..").is_err());
        assert!(validate_profile_id("../etc").is_err());
        assert!(validate_profile_id("bad/slash").is_err());
        assert!(validate_profile_id("bad space").is_err());
        assert!(validate_profile_id("bad$char").is_err());
        assert!(validate_profile_id(&"a".repeat(65)).is_err());
    }

    #[test]
    fn resolve_helper_path_prefers_env_then_sibling_and_requires_exec() {
        let dir = make_temp_dir("helper");
        let engine = dir.join("SheepShaver");
        let sibling = dir.join(WEBVIEW_HELPER_BINARY_NAME);
        let override_bin = dir.join("custom-helper");
        write_script(&engine, "#!/bin/sh\nexit 0\n", true);
        write_script(&sibling, "#!/bin/sh\nexit 0\n", false);

        // Non-executable sibling is rejected.
        assert_eq!(resolve_webview_helper_path_with_env(None, Some(&engine)), None);

        // Executable sibling is found.
        fs::set_permissions(&sibling, fs::Permissions::from_mode(0o755)).unwrap();
        assert_eq!(
            resolve_webview_helper_path_with_env(None, Some(&engine)),
            Some(sibling.clone())
        );

        // Broken non-empty env override fails closed (no silent fallback to sibling).
        assert_eq!(
            resolve_webview_helper_path_with_env(Some(override_bin.as_os_str()), Some(&engine)),
            None
        );

        // Valid executable env override wins over sibling.
        write_script(&override_bin, "#!/bin/sh\nexit 0\n", true);
        assert_eq!(
            resolve_webview_helper_path_with_env(Some(override_bin.as_os_str()), Some(&engine)),
            Some(override_bin)
        );

        // Empty env override falls back to sibling.
        assert_eq!(
            resolve_webview_helper_path_with_env(Some(OsStr::new("")), Some(&engine)),
            Some(sibling)
        );

        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn clear_webview_profile_execs_directly_handles_error_and_timeout() {
        let dir = make_temp_dir("clear");
        let ok_helper = dir.join("helper-ok");
        let args_file = dir.join("args.txt");
        write_script(
            &ok_helper,
            &format!("#!/bin/sh\nprintf '%s\\n' \"$@\" > \"{}\"\nexit 0\n", args_file.display()),
            true,
        );

        // Invalid profile ID refused before executing helper.
        assert!(clear_webview_profile(&ok_helper, "../bad").is_err());
        assert!(!args_file.exists());

        clear_webview_profile(&ok_helper, "default").unwrap();
        let recorded = fs::read_to_string(&args_file).unwrap();
        assert_eq!(recorded, "--delete-profile-id\ndefault\n");

        let fail_helper = dir.join("helper-fail");
        write_script(
            &fail_helper,
            "#!/bin/sh\necho 'profile busy' >&2\nexit 2\n",
            true,
        );
        let err = clear_webview_profile(&fail_helper, "default").unwrap_err();
        assert!(err.contains("profile busy"), "unexpected err: {err}");

        let slow_helper = dir.join("helper-slow");
        write_script(&slow_helper, "#!/bin/sh\nsleep 5\n", true);
        let err = clear_webview_profile_with_timeout(
            &slow_helper,
            "default",
            Duration::from_millis(120),
        )
        .unwrap_err();
        assert!(err.contains("timed out"), "unexpected err: {err}");

        // Chatty helper emitting >128 KiB to stderr must drain to EOF without blocking on pipe.
        let chatty_helper = dir.join("helper-chatty");
        write_script(
            &chatty_helper,
            "#!/bin/sh\nawk 'BEGIN { for (i = 0; i < 2000; i++) printf \"%080d\\n\", i }' >&2\nexit 0\n",
            true,
        );
        clear_webview_profile_with_timeout(&chatty_helper, "default", Duration::from_secs(2))
            .unwrap();

        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn apply_webview_launch_env_covers_all_modes_and_overrides() {
        // Default off: emits NS_WEBVIEW=0 so stale prefs cannot enable Host Web Service.
        let mut env = Vec::new();
        apply_webview_launch_env(&HostServicesConfig::default(), &mut env);
        assert_eq!(env, vec![("NS_WEBVIEW".to_string(), "0".to_string())]);

        // Disabled with empty NS_WEBVIEW="": treated as unset and emits NS_WEBVIEW=0.
        let mut env = vec![("NS_WEBVIEW".to_string(), String::new())];
        apply_webview_launch_env(&HostServicesConfig::default(), &mut env);
        assert_eq!(
            env,
            vec![
                ("NS_WEBVIEW".to_string(), String::new()),
                ("NS_WEBVIEW".to_string(), "0".to_string()),
            ]
        );

        // Disabled with explicit NS_WEBVIEW=1 override: caller override wins.
        let mut env = vec![("NS_WEBVIEW".to_string(), "1".to_string())];
        apply_webview_launch_env(&HostServicesConfig::default(), &mut env);
        assert_eq!(env, vec![("NS_WEBVIEW".to_string(), "1".to_string())]);

        // Enabled ephemeral: sets NS_WEBVIEW=1 and explicit empty NS_WEBVIEW_PROFILE_ID="".
        let ephemeral = HostServicesConfig {
            version: CONFIG_VERSION,
            webview: HostWebViewConfig {
                enabled: true,
                profile_id: None,
            },
            hybrid: HostHybridConfig::default(),
        };
        let mut env = Vec::new();
        apply_webview_launch_env(&ephemeral, &mut env);
        assert_eq!(
            env,
            vec![
                ("NS_WEBVIEW".to_string(), "1".to_string()),
                ("NS_WEBVIEW_PROFILE_ID".to_string(), String::new()),
            ]
        );

        // Enabled persistent: sets both NS_WEBVIEW and NS_WEBVIEW_PROFILE_ID.
        let persistent = HostServicesConfig {
            version: CONFIG_VERSION,
            webview: HostWebViewConfig {
                enabled: true,
                profile_id: Some("work-1".to_string()),
            },
            hybrid: HostHybridConfig::default(),
        };
        let mut env = Vec::new();
        apply_webview_launch_env(&persistent, &mut env);
        assert_eq!(
            env,
            vec![
                ("NS_WEBVIEW".to_string(), "1".to_string()),
                ("NS_WEBVIEW_PROFILE_ID".to_string(), "work-1".to_string()),
            ]
        );

        // Invalid profile ID fails closed to ephemeral (NS_WEBVIEW_PROFILE_ID="").
        let invalid = HostServicesConfig {
            version: CONFIG_VERSION,
            webview: HostWebViewConfig {
                enabled: true,
                profile_id: Some("../oops".to_string()),
            },
            hybrid: HostHybridConfig::default(),
        };
        let mut env = Vec::new();
        apply_webview_launch_env(&invalid, &mut env);
        assert_eq!(
            env,
            vec![
                ("NS_WEBVIEW".to_string(), "1".to_string()),
                ("NS_WEBVIEW_PROFILE_ID".to_string(), String::new()),
            ]
        );

        // Explicit caller env overrides are preserved (including empty NS_WEBVIEW_PROFILE_ID="").
        let mut env = vec![
            ("NS_WEBVIEW".to_string(), "0".to_string()),
            ("NS_WEBVIEW_PROFILE_ID".to_string(), "caller".to_string()),
        ];
        apply_webview_launch_env(&persistent, &mut env);
        assert_eq!(
            env,
            vec![
                ("NS_WEBVIEW".to_string(), "0".to_string()),
                ("NS_WEBVIEW_PROFILE_ID".to_string(), "caller".to_string()),
            ]
        );

        let mut env = vec![("NS_WEBVIEW_PROFILE_ID".to_string(), String::new())];
        apply_webview_launch_env(&persistent, &mut env);
        assert_eq!(
            env,
            vec![
                ("NS_WEBVIEW_PROFILE_ID".to_string(), String::new()),
                ("NS_WEBVIEW".to_string(), "1".to_string()),
            ]
        );

        // Explicit non-empty falsy NS_WEBVIEW alone must not attach NS_WEBVIEW_PROFILE_ID.
        for falsy in ["0", "false", "no", "garbage"] {
            let mut env = vec![("NS_WEBVIEW".to_string(), falsy.to_string())];
            apply_webview_launch_env(&persistent, &mut env);
            assert_eq!(
                env,
                vec![("NS_WEBVIEW".to_string(), falsy.to_string())],
                "falsy NS_WEBVIEW={falsy:?} must not attach NS_WEBVIEW_PROFILE_ID"
            );
        }

        // Empty NS_WEBVIEW="" is treated as unset, so enabled config emits NS_WEBVIEW=1 + profile.
        let mut env = vec![("NS_WEBVIEW".to_string(), String::new())];
        apply_webview_launch_env(&persistent, &mut env);
        assert_eq!(
            env,
            vec![
                ("NS_WEBVIEW".to_string(), String::new()),
                ("NS_WEBVIEW".to_string(), "1".to_string()),
                ("NS_WEBVIEW_PROFILE_ID".to_string(), "work-1".to_string()),
            ]
        );

        // Explicit truthy NS_WEBVIEW alone still attaches valid NS_WEBVIEW_PROFILE_ID.
        for truthy in ["1", "true", "YES"] {
            let mut env = vec![("NS_WEBVIEW".to_string(), truthy.to_string())];
            apply_webview_launch_env(&persistent, &mut env);
            assert_eq!(
                env,
                vec![
                    ("NS_WEBVIEW".to_string(), truthy.to_string()),
                    ("NS_WEBVIEW_PROFILE_ID".to_string(), "work-1".to_string()),
                ],
                "truthy NS_WEBVIEW={truthy:?} should attach NS_WEBVIEW_PROFILE_ID"
            );
        }
    }

    #[test]
    fn hybrid_enabled_backwards_compat_and_preserves_webview_settings() {
        let dir = make_temp_dir("hybrid-toggle");
        let path = dir.join("host-services.json");

        // Legacy file without "hybrid" key must deserialize cleanly with hybrid.enabled = false.
        fs::write(
            &path,
            r#"{"version":1,"webview":{"enabled":true,"profile_id":"legacy"}}"#,
        )
        .unwrap();
        let (loaded, exists) = load_config_from_path(&path).unwrap();
        assert!(exists);
        assert!(loaded.webview.enabled);
        assert_eq!(loaded.webview.profile_id.as_deref(), Some("legacy"));
        assert!(!loaded.hybrid.enabled);
        assert!(!get_hybrid_enabled_from_path(&path).unwrap());

        // Enabling hybrid preserves webview settings.
        let updated = set_hybrid_enabled_at_path(&path, true).unwrap();
        assert!(updated.hybrid.enabled);
        assert!(updated.webview.enabled);
        assert_eq!(updated.webview.profile_id.as_deref(), Some("legacy"));
        assert!(get_hybrid_enabled_from_path(&path).unwrap());

        // Updating webview settings preserves hybrid.enabled.
        let updated_wv = set_webview_settings(&path, false, None).unwrap();
        assert!(updated_wv.hybrid.enabled);
        assert!(!updated_wv.webview.enabled);

        // Missing file returns Ok(false).
        let absent = dir.join("absent.json");
        assert!(!get_hybrid_enabled_from_path(&absent).unwrap());

        let _ = fs::remove_dir_all(&dir);
    }
}
