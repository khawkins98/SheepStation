//! Per-Mac Machine type setting (`auto`, `laptop`, `desktop`).
//!
//! Technical contract:
//! - Emulator reads `NS_MACHINE_FORM_FACTOR` (`desktop` | `laptop`) or pref
//!   `machine_form_factor` at startup (`machine_profile.cpp`) and emits
//!   `[MACHINE-FORM]` on launch.
//! - New NewWorld Macs store `Some("auto")`, resolving at startup to `"laptop"`
//!   when `host_has_internal_battery()` is true, else `"desktop"`.
//! - Legacy saved Macs without `machine_type` (`None`) ALWAYS stay `"desktop"`
//!   to avoid silently switching existing Desktop Power Mac G4 installs to a
//!   PowerBook profile.
//! - Old World Macs always resolve to `"desktop"`.

use std::collections::HashMap;

use crate::vm::VmProfile;

pub const AUTO: &str = "auto";
pub const LAPTOP: &str = "laptop";
pub const DESKTOP: &str = "desktop";

#[cfg(target_os = "macos")]
extern "C" {
    fn ns_host_has_internal_battery() -> libc::c_int;
}

/// Returns true iff macOS IOPS reports a built-in internal battery (excluding UPS).
pub fn host_has_internal_battery() -> bool {
    #[cfg(target_os = "macos")]
    unsafe {
        ns_host_has_internal_battery() != 0
    }
    #[cfg(not(target_os = "macos"))]
    {
        false
    }
}

/// Validates and normalizes the saved setting value (`"auto"`, `"laptop"`, `"desktop"`).
pub fn parse_setting(value: &str) -> Result<Option<String>, String> {
    match value {
        AUTO | LAPTOP | DESKTOP => Ok(Some(value.to_string())),
        _ => Err(format!(
            "Machine type must be '{AUTO}', '{LAPTOP}', or '{DESKTOP}', not '{value}'."
        )),
    }
}

/// True iff this Mac profile supports selectable PowerBook / via-pmu hardware
/// (New World Macs using Coherent Memory — not Old World or New Classic).
pub fn supports_powerbook_profile(profile: &VmProfile) -> bool {
    profile.machine_target == "newworld"
        && profile.system_architecture.as_deref() != Some("newclassic")
}

/// Stored configuration label (`"auto"`, `"laptop"`, `"desktop"`).
/// Legacy absent (`None`), Old World, and New Classic report `"desktop"` cleanly.
pub fn configured(profile: &VmProfile) -> &'static str {
    if !supports_powerbook_profile(profile) {
        return DESKTOP;
    }
    match profile.machine_type.as_deref() {
        Some(AUTO) => AUTO,
        Some(LAPTOP) => LAPTOP,
        Some(DESKTOP) | None => DESKTOP,
        Some(_) => DESKTOP,
    }
}

/// Resolves the concrete form factor (`"desktop"` or `"laptop"`) used for startup.
pub fn resolve_for_startup(profile: &VmProfile, has_internal_battery: bool) -> &'static str {
    if !supports_powerbook_profile(profile) {
        return DESKTOP;
    }
    match profile.machine_type.as_deref() {
        Some(LAPTOP) => LAPTOP,
        Some(AUTO) => {
            if has_internal_battery {
                LAPTOP
            } else {
                DESKTOP
            }
        }
        Some(DESKTOP) | None | Some(_) => DESKTOP,
    }
}

/// Keeps the Mac's prefs file aligned with its configured / resolved form factor.
/// Passing the resolved concrete form factor (`"desktop"` or `"laptop"`) lets
/// both manifest normalization and startup keep `machine_form_factor` explicit.
pub fn apply_pref(pf: &mut crate::prefs::PrefsFile, form_factor: &str) {
    pf.remove_all("machine_form_factor");
    if form_factor == LAPTOP || form_factor == DESKTOP {
        pf.set("machine_form_factor", form_factor);
    }
}

/// Strips any debug env override so the Mac's launcher-resolved Machine type owns startup.
pub fn scrub_env(env_vars: &mut HashMap<String, String>) {
    env_vars.remove("NS_MACHINE_FORM_FACTOR");
}

#[cfg(test)]
mod tests {
    use super::*;

    fn profile(extra: serde_json::Value) -> VmProfile {
        let mut base = serde_json::json!({
            "id": "t.sheepvm", "name": "T", "rom_path": "", "ram_mb": 256,
            "disk_paths": ["/tmp/t.sheepvm/system.dsk"], "cd_path": "", "screen": "win/800/600",
            "machine_target": "newworld",
            "storage_topology": "native-separate-v1",
            "system_disk": "/tmp/t.sheepvm/system.dsk",
            "newworld_boot_role": "installed",
        });
        for (k, v) in extra.as_object().unwrap() {
            base[k] = v.clone();
        }
        serde_json::from_value(base).unwrap()
    }

    #[test]
    fn parse_setting_accepts_only_valid_values() {
        assert_eq!(parse_setting("auto").unwrap().as_deref(), Some("auto"));
        assert_eq!(parse_setting("laptop").unwrap().as_deref(), Some("laptop"));
        assert_eq!(parse_setting("desktop").unwrap().as_deref(), Some("desktop"));
        for bad in ["", "powerbook", "Auto", "macbook", "laptop "] {
            assert!(parse_setting(bad).is_err(), "{bad:?} must be refused");
        }
    }

    #[test]
    fn legacy_absent_machine_type_resolves_to_desktop_even_on_macbook() {
        let legacy = profile(serde_json::json!({}));
        assert_eq!(legacy.machine_type, None);
        assert_eq!(configured(&legacy), DESKTOP);
        assert_eq!(resolve_for_startup(&legacy, true), DESKTOP);
        assert_eq!(resolve_for_startup(&legacy, false), DESKTOP);
    }

    #[test]
    fn auto_resolves_to_laptop_on_battery_mac_and_desktop_without_battery() {
        let auto_mac = profile(serde_json::json!({"machine_type": "auto"}));
        assert_eq!(configured(&auto_mac), AUTO);
        assert_eq!(resolve_for_startup(&auto_mac, true), LAPTOP);
        assert_eq!(resolve_for_startup(&auto_mac, false), DESKTOP);
    }

    #[test]
    fn explicit_laptop_or_desktop_overrides_host_hardware_detection() {
        let forced_laptop = profile(serde_json::json!({"machine_type": "laptop"}));
        assert_eq!(resolve_for_startup(&forced_laptop, false), LAPTOP);
        assert_eq!(resolve_for_startup(&forced_laptop, true), LAPTOP);

        let forced_desktop = profile(serde_json::json!({"machine_type": "desktop"}));
        assert_eq!(resolve_for_startup(&forced_desktop, true), DESKTOP);
        assert_eq!(resolve_for_startup(&forced_desktop, false), DESKTOP);
    }

    #[test]
    fn oldworld_always_resolves_to_desktop() {
        let ow = profile(serde_json::json!({"machine_target": "oldworld", "machine_type": "laptop"}));
        assert_eq!(configured(&ow), DESKTOP);
        assert_eq!(resolve_for_startup(&ow, true), DESKTOP);
        assert_eq!(resolve_for_startup(&ow, false), DESKTOP);
    }

    #[test]
    fn newclassic_always_resolves_to_desktop() {
        for mt in ["auto", "laptop", "desktop"] {
            let nc = profile(serde_json::json!({
                "system_architecture": "newclassic",
                "machine_type": mt,
            }));
            assert_eq!(configured(&nc), DESKTOP);
            assert_eq!(resolve_for_startup(&nc, true), DESKTOP);
            assert_eq!(resolve_for_startup(&nc, false), DESKTOP);
        }
    }

    #[test]
    fn unknown_stored_value_migrates_safely_to_desktop() {
        let weird = profile(serde_json::json!({"machine_type": "clamshell"}));
        assert_eq!(configured(&weird), DESKTOP);
        assert_eq!(resolve_for_startup(&weird, true), DESKTOP);
    }

    #[test]
    fn apply_pref_writes_explicit_form_factor_and_scrub_env_strips_override() {
        let mut pf = crate::prefs::PrefsFile::parse("");
        pf.set("machine_form_factor", "desktop");
        apply_pref(&mut pf, LAPTOP);
        assert_eq!(pf.get("machine_form_factor"), Some("laptop"));
        apply_pref(&mut pf, DESKTOP);
        assert_eq!(pf.get("machine_form_factor"), Some("desktop"));

        let mut env = HashMap::new();
        env.insert("NS_MACHINE_FORM_FACTOR".to_string(), "laptop".to_string());
        env.insert("OTHER".to_string(), "keep".to_string());
        scrub_env(&mut env);
        assert!(!env.contains_key("NS_MACHINE_FORM_FACTOR"));
        assert_eq!(env.get("OTHER").map(String::as_str), Some("keep"));
    }

    #[test]
    fn host_battery_query_is_safe_and_consistent() {
        // Ensures the C FFI links and runs without panicking or leaking under repeated calls.
        let first = host_has_internal_battery();
        let second = host_has_internal_battery();
        assert_eq!(first, second);
    }
}
