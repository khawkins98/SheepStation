//! Per-Mac capability profile (`faithful` vs `enhanced`, #328).
//!
//! Technical contract:
//! - Default is `faithful` (represented as `None` in `VmProfile::machine_capability`,
//!   matching `system_architecture.rs`).
//! - `enhanced` is an explicit per-Mac opt-in available only on NewWorld Macs
//!   using Coherent Memory (`machine_target == "newworld"` and not `newclassic`),
//!   independent of `machine_type` / `machine_form_factor` (`auto`, `desktop`, `laptop`).
//! - Missing or malformed values, OldWorld Macs, and New Classic Macs always
//!   resolve to `faithful`.
//! - Enabling `enhanced` exposes NO Core99 CPU experiment and grants NO host
//!   permissions (`hybrid`, `webview`, `unclassic`, `mcp_automation`, `folder_sharing`).
//! - Changing this setting only updates configuration metadata and never removes
//!   or modifies installed guest files.

use std::collections::HashMap;

use serde::{Deserialize, Serialize};

use crate::{system_architecture, vm::VmProfile};

pub const FAITHFUL: &str = "faithful";
pub const ENHANCED: &str = "enhanced";
pub const PREF_KEY: &str = "machine_capability";
pub const ENV_KEY: &str = "NS_MACHINE_CAPABILITY";

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct MachineCapabilityStatus {
    pub configured: String,
    pub effective_next_start: String,
    pub running_as: Option<String>,
    pub supported: bool,
    pub unavailable_reason: Option<String>,
}

/// Validates and normalizes a user-supplied capability setting (`"faithful"` or `"enhanced"`).
/// `"faithful"` stores as `None` so stock Macs keep `machine_capability` omitted in manifests.
pub fn parse_setting(value: &str) -> Result<Option<String>, String> {
    match value {
        FAITHFUL => Ok(None),
        ENHANCED => Ok(Some(ENHANCED.to_string())),
        _ => Err(format!(
            "Machine capability must be '{FAITHFUL}' or '{ENHANCED}', not '{value}'."
        )),
    }
}

/// True iff this Mac profile supports opting into `enhanced` capability
/// (NewWorld Macs using Coherent Memory; not OldWorld or New Classic).
pub fn supports_enhanced_capability(profile: &VmProfile) -> bool {
    profile.machine_target == "newworld"
        && system_architecture::effective(profile) != system_architecture::NEWCLASSIC
}

/// Why this Mac cannot enable `enhanced`, or `None` when eligible.
pub fn unavailable_reason(profile: &VmProfile) -> Option<&'static str> {
    if profile.machine_target != "newworld" {
        return Some("Enhanced capability is available only for New World Macs.");
    }
    if system_architecture::effective(profile) == system_architecture::NEWCLASSIC {
        return Some(
            "Enhanced capability is unavailable under New Classic. Choose Coherent Memory first.",
        );
    }
    None
}

/// Effective per-Mac capability (`"faithful"` or `"enhanced"`).
/// Missing values, malformed values, OldWorld Macs, and New Classic Macs
/// always resolve to `"faithful"`.
pub fn effective(profile: &VmProfile) -> &'static str {
    if !supports_enhanced_capability(profile) {
        return FAITHFUL;
    }
    match profile.machine_capability.as_deref() {
        Some(ENHANCED) => ENHANCED,
        _ => FAITHFUL,
    }
}

/// The `machine_capability` pref value to write for this Mac, or `None` to remove it.
pub fn pref_value(profile: &VmProfile) -> Option<&'static str> {
    match effective(profile) {
        ENHANCED => Some(ENHANCED),
        _ => None,
    }
}

/// Keeps the Mac's prefs file aligned with its effective capability profile.
pub fn apply_pref(pf: &mut crate::prefs::PrefsFile, profile: &VmProfile) {
    pf.remove_all(PREF_KEY);
    if let Some(value) = pref_value(profile) {
        pf.set(PREF_KEY, value);
    }
}

/// Strips any ambient or caller override so the Mac's manifest-resolved capability owns launch.
pub fn scrub_env(env_vars: &mut HashMap<String, String>) {
    env_vars.remove(ENV_KEY);
}

pub fn status_for(profile: &VmProfile, running_as: Option<String>) -> MachineCapabilityStatus {
    let eff = effective(profile).to_string();
    let reason = unavailable_reason(profile).map(str::to_string);
    MachineCapabilityStatus {
        configured: eff.clone(),
        effective_next_start: eff,
        running_as,
        supported: reason.is_none(),
        unavailable_reason: reason,
    }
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
    fn parse_setting_accepts_only_exact_faithful_or_enhanced() {
        assert_eq!(parse_setting("faithful").unwrap(), None);
        assert_eq!(parse_setting("enhanced").unwrap().as_deref(), Some("enhanced"));
        for bad in ["", "Enhanced", "ENHANCED", "Faithful", "1", "true", "enhanced ", "bogus"] {
            assert!(parse_setting(bad).is_err(), "{bad:?} must be refused");
        }
    }

    #[test]
    fn missing_and_malformed_values_default_to_faithful() {
        let absent = profile(serde_json::json!({}));
        assert_eq!(absent.machine_capability, None);
        assert_eq!(effective(&absent), FAITHFUL);
        assert_eq!(pref_value(&absent), None);

        let explicit_faithful = profile(serde_json::json!({"machine_capability": "faithful"}));
        assert_eq!(effective(&explicit_faithful), FAITHFUL);
        assert_eq!(pref_value(&explicit_faithful), None);

        for bad in ["", "Enhanced", "1", "true", "enhanced ", "core99", "bogus"] {
            let malformed = profile(serde_json::json!({"machine_capability": bad}));
            assert_eq!(effective(&malformed), FAITHFUL, "{bad:?} must not opt in");
            assert_eq!(pref_value(&malformed), None);
        }
    }

    #[test]
    fn enhanced_works_on_newworld_independent_of_machine_type() {
        for mt in [serde_json::Value::Null, "auto".into(), "desktop".into(), "laptop".into()] {
            let enhanced = profile(serde_json::json!({
                "machine_type": mt,
                "machine_capability": "enhanced",
            }));
            assert!(supports_enhanced_capability(&enhanced));
            assert_eq!(unavailable_reason(&enhanced), None);
            assert_eq!(effective(&enhanced), ENHANCED);
            assert_eq!(pref_value(&enhanced), Some(ENHANCED));
        }
    }

    #[test]
    fn unsupported_machine_profiles_refuse_enhancement() {
        let ow = profile(serde_json::json!({
            "machine_target": "oldworld",
            "machine_capability": "enhanced",
        }));
        assert!(!supports_enhanced_capability(&ow));
        assert!(unavailable_reason(&ow).is_some());
        assert_eq!(effective(&ow), FAITHFUL);
        assert_eq!(pref_value(&ow), None);

        let nc = profile(serde_json::json!({
            "system_architecture": "newclassic",
            "machine_capability": "enhanced",
        }));
        assert!(!supports_enhanced_capability(&nc));
        assert!(unavailable_reason(&nc).is_some());
        assert_eq!(effective(&nc), FAITHFUL);
        assert_eq!(pref_value(&nc), None);
    }

    #[test]
    fn apply_pref_and_scrub_env_enforce_manifest_ownership() {
        let mut pf = crate::prefs::PrefsFile::parse("machine_capability enhanced\n");
        let faithful = profile(serde_json::json!({}));
        apply_pref(&mut pf, &faithful);
        assert_eq!(pf.get(PREF_KEY), None);

        let enhanced = profile(serde_json::json!({"machine_capability": "enhanced"}));
        apply_pref(&mut pf, &enhanced);
        assert_eq!(pf.get(PREF_KEY), Some(ENHANCED));

        let ow_poisoned = profile(serde_json::json!({
            "machine_target": "oldworld",
            "machine_capability": "enhanced",
        }));
        apply_pref(&mut pf, &ow_poisoned);
        assert_eq!(pf.get(PREF_KEY), None);

        let mut env = HashMap::new();
        env.insert(ENV_KEY.to_string(), ENHANCED.to_string());
        env.insert("OTHER".to_string(), "keep".to_string());
        scrub_env(&mut env);
        assert!(!env.contains_key(ENV_KEY));
        assert_eq!(env.get("OTHER").map(String::as_str), Some("keep"));
    }
}
