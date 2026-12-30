//! Host package admission checks for SheepPkg manifests (#328, #330).
//!
//! Enforces per-Mac capability requirements (`faithful` vs `enhanced`) and keeps
//! host service trust lanes (`hybrid`, `webview`, `unclassic`, `mcp_automation`,
//! `folder_sharing`) strictly separate from the `enhanced` opt-in.

use serde::{Deserialize, Serialize};

use crate::{machine_capability, native_target::NativeTarget, vm::VmProfile};

pub const RESTART_NONE: &str = "none";
pub const RESTART_BATCH_SINGLE: &str = "batch_single";
pub const RESTART_IMMEDIATE: &str = "immediate";

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct PackageManifest {
    pub package_id: String,
    pub version: String,
    #[serde(default)]
    pub min_os_version: Option<String>,
    pub requires_profile: String,
    #[serde(default)]
    pub requires_host_caps: Vec<String>,
    #[serde(default)]
    pub restart_mode: Option<String>,
    #[serde(default)]
    pub data_fork_sha256: Option<String>,
    #[serde(default)]
    pub resource_fork_sha256: Option<String>,
}

/// Independent host permission grants evaluated alongside package admission.
/// Enabling `enhanced` on a Mac never implies any of these grants.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct HostCapabilityGrants {
    pub hybrid_enabled: bool,
    pub webview_enabled: bool,
    pub unclassic_enabled: bool,
    pub mcp_automation_enabled: bool,
    pub folder_sharing_enabled: bool,
}

impl HostCapabilityGrants {
    pub fn from_profile_with_host_stores(
        profile: &VmProfile,
        hybrid_enabled: bool,
        webview_enabled: bool,
        folder_sharing_enabled: bool,
    ) -> Self {
        Self {
            hybrid_enabled,
            webview_enabled,
            unclassic_enabled: profile.unclassic.as_ref().is_some_and(|u| u.enabled),
            mcp_automation_enabled: profile.allow_mcp_automation,
            folder_sharing_enabled,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct PackageAdmissionDecision {
    pub package_id: String,
    pub version: String,
    pub effective_capability: String,
    pub requires_profile: String,
}

/// Validates dot-separated lowercase identifier segments (`org.sheepstation.pkg-1`).
/// Rejects empty, overly long, leading/trailing dot, and `..` segments.
pub(crate) fn is_valid_package_id(id: &str) -> bool {
    !id.is_empty()
        && id.len() <= 128
        && id.split('.').all(|seg| {
            !seg.is_empty()
                && seg
                    .bytes()
                    .all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || matches!(b, b'-' | b'_'))
        })
}

pub(crate) fn is_valid_sha256_hex(digest: &str) -> bool {
    digest.len() == 64
        && digest
            .bytes()
            .all(|b| matches!(b, b'0'..=b'9' | b'a'..=b'f'))
}

pub fn parse_manifest_json(raw: &str) -> Result<PackageManifest, String> {
    let manifest: PackageManifest = serde_json::from_str(raw)
        .map_err(|e| format!("Package manifest is unreadable: {e}"))?;
    validate_manifest(&manifest)?;
    Ok(manifest)
}

/// Validates manifest structural invariants independently of any Mac profile so
/// malformed or unsupported-format manifests fail deterministically at parse time.
pub fn validate_manifest(manifest: &PackageManifest) -> Result<(), String> {
    if !is_valid_package_id(&manifest.package_id) {
        return Err(format!(
            "Package manifest has invalid package_id {:?}.",
            manifest.package_id
        ));
    }
    if manifest.version.trim().is_empty() {
        return Err(format!(
            "Package '{}' is missing a version.",
            manifest.package_id
        ));
    }
    if !matches!(
        manifest.requires_profile.as_str(),
        machine_capability::FAITHFUL | machine_capability::ENHANCED
    ) {
        return Err(format!(
            "Package '{}' has invalid requires_profile {:?} (expected 'faithful' or 'enhanced').",
            manifest.package_id, manifest.requires_profile
        ));
    }
    if let Some(mode) = manifest.restart_mode.as_deref() {
        if !matches!(
            mode,
            RESTART_NONE | RESTART_BATCH_SINGLE | RESTART_IMMEDIATE
        ) {
            return Err(format!(
                "Package '{}' has invalid restart_mode {:?}.",
                manifest.package_id, mode
            ));
        }
    }
    if let Some(digest) = manifest.data_fork_sha256.as_deref() {
        if !is_valid_sha256_hex(digest) {
            return Err(format!(
                "Package '{}' has invalid data_fork_sha256.",
                manifest.package_id
            ));
        }
    }
    if let Some(digest) = manifest.resource_fork_sha256.as_deref() {
        if !is_valid_sha256_hex(digest) {
            return Err(format!(
                "Package '{}' has invalid resource_fork_sha256.",
                manifest.package_id
            ));
        }
    }
    Ok(())
}

/// Evaluates whether `profile` with independent `host_caps` admits `manifest`.
/// Pure and non-mutating: guest files and host settings are never modified.
pub fn admit_package(
    profile: &VmProfile,
    manifest: &PackageManifest,
    host_caps: &HostCapabilityGrants,
) -> Result<PackageAdmissionDecision, String> {
    validate_manifest(manifest)?;

    let effective_capability = machine_capability::effective(profile);
    if manifest.requires_profile == machine_capability::ENHANCED {
        if let Some(reason) = machine_capability::unavailable_reason(profile) {
            return Err(format!(
                "Package '{}' requires the enhanced capability profile, which is unavailable on this Mac: {reason}",
                manifest.package_id
            ));
        }
        if effective_capability != machine_capability::ENHANCED {
            return Err(format!(
                "Package '{}' requires the enhanced capability profile on this Mac (currently '{}'). Opt in under Mac Settings before installing.",
                manifest.package_id, effective_capability
            ));
        }
    }

    if let Some(min_os) = manifest.min_os_version.as_deref() {
        if min_os != "9.2.2" {
            return Err(format!(
                "Package '{}' requires unsupported minimum OS version '{}'.",
                manifest.package_id, min_os
            ));
        }
        let target_is_922 =
            NativeTarget::declared(profile.os_target.as_deref()) == Ok(NativeTarget::MacOs922);
        // `profile.os_version` is populated only after boot observation; when `None`
        // (freshly created/imported 9.2.2 Mac before first boot inspection), rely on
        // the validated `os_target == "macos922"` while rejecting any non-9.2.2 value.
        let observed_ok = profile
            .os_version
            .as_deref()
            .is_none_or(|ver| ver == "Mac OS 9.2.2");
        if !profile.is_installed_newworld() || !target_is_922 || !observed_ok {
            return Err(format!(
                "Package '{}' requires an installed Mac OS 9.2.2 Mac.",
                manifest.package_id
            ));
        }
    }

    for cap in &manifest.requires_host_caps {
        let granted = match cap.as_str() {
            "hybrid" => host_caps.hybrid_enabled,
            "webview" => host_caps.webview_enabled,
            "unclassic" => host_caps.unclassic_enabled,
            "mcp_automation" | "automation" => host_caps.mcp_automation_enabled,
            "folder_sharing" | "extfs" => host_caps.folder_sharing_enabled,
            other => {
                return Err(format!(
                    "Package '{}' requires unrecognized host capability '{}'.",
                    manifest.package_id, other
                ));
            }
        };
        if !granted {
            return Err(format!(
                "Package '{}' requires host permission '{}', which is off for this Mac. Enhanced capability does not grant host permissions automatically.",
                manifest.package_id, cap
            ));
        }
    }

    Ok(PackageAdmissionDecision {
        package_id: manifest.package_id.clone(),
        version: manifest.version.clone(),
        effective_capability: effective_capability.to_string(),
        requires_profile: manifest.requires_profile.clone(),
    })
}

/// Evaluates `admit_package` together with the persisted `PackageTrustStore` so
/// revoked or unauthorized signing keys fail closed even for previously cached media.
pub fn admit_package_with_trust(
    profile: &VmProfile,
    manifest: &PackageManifest,
    host_caps: &HostCapabilityGrants,
    signing_key_id: &str,
    trust_store: &crate::sheeppkg_v2::PackageTrustStore,
) -> Result<PackageAdmissionDecision, String> {
    validate_manifest(manifest)?;
    trust_store.get_active(signing_key_id, &manifest.package_id)?;
    admit_package(profile, manifest, host_caps)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn profile(extra: serde_json::Value) -> VmProfile {
        let mut base = serde_json::json!({
            "id": "mac.sheepvm",
            "name": "Mac",
            "rom_path": "",
            "ram_mb": 256,
            "disk_paths": ["/tmp/mac.sheepvm/system.dsk"],
            "cd_path": "",
            "screen": "win/800/600",
            "machine_target": "newworld",
            "storage_topology": "native-separate-v1",
            "system_disk": "/tmp/mac.sheepvm/system.dsk",
            "newworld_boot_role": "installed",
            "os_target": "macos922",
        });
        for (k, v) in extra.as_object().unwrap() {
            base[k] = v.clone();
        }
        serde_json::from_value(base).unwrap()
    }

    fn manifest(requires_profile: &str, host_caps: &[&str]) -> PackageManifest {
        PackageManifest {
            package_id: "org.sheepstation.test-upgrade".to_string(),
            version: "9.3.0".to_string(),
            min_os_version: Some("9.2.2".to_string()),
            requires_profile: requires_profile.to_string(),
            requires_host_caps: host_caps.iter().map(|s| (*s).to_string()).collect(),
            restart_mode: Some(RESTART_NONE.to_string()),
            data_fork_sha256: None,
            resource_fork_sha256: None,
        }
    }

    #[test]
    fn enhanced_manifest_requires_explicit_opt_in_and_supported_profile() {
        let enhanced_pkg = manifest("enhanced", &[]);
        let grants = HostCapabilityGrants::default();

        // Default absent, explicit faithful, and malformed values are all refused.
        for extra in [
            serde_json::json!({}),
            serde_json::json!({"machine_capability": "faithful"}),
            serde_json::json!({"machine_capability": "Enhanced"}),
            serde_json::json!({"machine_capability": "bogus"}),
            serde_json::json!({"machine_target": "oldworld", "machine_capability": "enhanced"}),
            serde_json::json!({"system_architecture": "newclassic", "machine_capability": "enhanced"}),
        ] {
            let mac = profile(extra);
            assert!(admit_package(&mac, &enhanced_pkg, &grants).is_err());
        }

        // Explicit opt-in on supported NewWorld Coherent Mac admits the package.
        let opted_in = profile(serde_json::json!({"machine_capability": "enhanced"}));
        let decision = admit_package(&opted_in, &enhanced_pkg, &grants).unwrap();
        assert_eq!(decision.effective_capability, "enhanced");
        assert_eq!(decision.requires_profile, "enhanced");
    }

    #[test]
    fn faithful_manifest_is_admitted_on_both_faithful_and_enhanced_macs() {
        let faithful_pkg = manifest("faithful", &[]);
        let grants = HostCapabilityGrants::default();

        let stock = profile(serde_json::json!({}));
        let opted_in = profile(serde_json::json!({"machine_capability": "enhanced"}));

        assert_eq!(
            admit_package(&stock, &faithful_pkg, &grants)
                .unwrap()
                .effective_capability,
            "faithful"
        );
        assert_eq!(
            admit_package(&opted_in, &faithful_pkg, &grants)
                .unwrap()
                .effective_capability,
            "enhanced"
        );
    }

    #[test]
    fn enhanced_grants_no_implicit_host_service_or_automation_permissions() {
        let opted_in = profile(serde_json::json!({"machine_capability": "enhanced"}));
        let grants = HostCapabilityGrants::from_profile_with_host_stores(
            &opted_in,
            false,
            false,
            false,
        );
        assert!(!grants.hybrid_enabled);
        assert!(!grants.webview_enabled);
        assert!(!grants.unclassic_enabled);
        assert!(!grants.mcp_automation_enabled);
        assert!(!grants.folder_sharing_enabled);

        for cap in [
            "hybrid",
            "webview",
            "unclassic",
            "mcp_automation",
            "folder_sharing",
            "unknown_cap",
        ] {
            let pkg = manifest("enhanced", &[cap]);
            assert!(
                admit_package(&opted_in, &pkg, &grants).is_err(),
                "{cap} must remain denied under enhanced without its own grant"
            );
        }

        let granted = HostCapabilityGrants {
            hybrid_enabled: true,
            ..Default::default()
        };
        assert!(admit_package(&opted_in, &manifest("enhanced", &["hybrid"]), &granted).is_ok());
    }

    #[test]
    fn malformed_manifest_profile_or_os_is_refused() {
        let opted_in = profile(serde_json::json!({"machine_capability": "enhanced"}));
        let grants = HostCapabilityGrants::default();

        let mut bad_profile = manifest("enhanced", &[]);
        bad_profile.requires_profile = "experimental".to_string();
        assert!(admit_package(&opted_in, &bad_profile, &grants).is_err());

        let os921 = profile(serde_json::json!({
            "machine_capability": "enhanced",
            "os_target": "macos921",
        }));
        assert!(admit_package(&os921, &manifest("enhanced", &[]), &grants).is_err());
    }

    #[test]
    fn manifest_rejects_unknown_fields_and_invalid_package_ids() {
        for bad_json in [
            r#"{"package_id":"org.sheepstation.p","version":"1.0","requires_profile":"enhanced","require_host_caps":["hybrid"]}"#,
            r#"{"package_id":"org.sheepstation.p","version":"1.0","requires_profile":"enhanced","min_os":"9.2.2"}"#,
        ] {
            assert!(
                parse_manifest_json(bad_json).is_err(),
                "unknown field must fail deserialization: {bad_json}"
            );
        }

        for bad_id in ["", ".", "..", ".pkg", "a..b", "pkg.", "Org.Bad"] {
            let json = format!(
                r#"{{"package_id":"{bad_id}","version":"1.0","requires_profile":"faithful"}}"#
            );
            assert!(
                parse_manifest_json(&json).is_err(),
                "invalid package_id {bad_id:?} must fail validation"
            );
        }
    }

    #[test]
    fn admit_package_with_trust_rejects_revoked_untrusted_and_unscoped_keys() {
        use crate::sheeppkg_v2::{
            PackageTrustStore, PersistedPackageTrustStore, PersistedTrustedKey,
            TrustedPackageKey, SHEEPPKG_TRUST_STORE_SCHEMA,
        };

        let opted_in = profile(serde_json::json!({"machine_capability": "enhanced"}));
        let pkg = manifest("enhanced", &[]);
        let grants = HostCapabilityGrants::default();

        let mut pub_a = [0x11u8; 65];
        pub_a[0] = 0x04;
        let pub_a_hex: String = pub_a.iter().map(|b| format!("{b:02x}")).collect();

        let persisted = PersistedPackageTrustStore {
            schema: SHEEPPKG_TRUST_STORE_SCHEMA.to_string(),
            epoch: 2,
            keys: vec![PersistedTrustedKey {
                key_id: "scoped-key".to_string(),
                pubkey_x963_hex: pub_a_hex,
                allowed_packages: Some(vec!["org.sheepstation.other".to_string()]),
                added_epoch: 1,
            }],
            revoked_key_ids: vec!["revoked-key".to_string()],
        };
        let mut store = PackageTrustStore::from_persisted(persisted).unwrap();

        assert!(admit_package_with_trust(&opted_in, &pkg, &grants, "revoked-key", &store).is_err());
        assert!(admit_package_with_trust(&opted_in, &pkg, &grants, "unknown-key", &store).is_err());
        assert!(admit_package_with_trust(&opted_in, &pkg, &grants, "scoped-key", &store).is_err());

        let mut pub_b = [0x22u8; 65];
        pub_b[0] = 0x04;
        store
            .insert(TrustedPackageKey {
                key_id: "active-key".to_string(),
                pubkey_x963: pub_b,
                allowed_packages: Some(vec![pkg.package_id.clone()]),
                revoked: false,
            })
            .unwrap();
        let decision =
            admit_package_with_trust(&opted_in, &pkg, &grants, "active-key", &store).unwrap();
        assert_eq!(decision.effective_capability, "enhanced");
    }
}
