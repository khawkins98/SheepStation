//! Bounded NewWorld RAM choices. Cached ROM metadata can offer Settings choices;
//! the launch path checks the freshly resolved ROM, and the engine authenticates
//! its bytes. Coherent Memory on exact v02.28 admits 64/128/256/512/768/1024 MB
//! with Virtual Memory off and 128/256/512/768 MB with Virtual Memory on (#2871 Phase B);
//! 64 MB and 1024 MB stay Virtual-Memory-off only (Mac OS 9 disables Virtual Memory
//! at 1 GB or more), >= 1280 MB stays blocked below ROM_BASE (0x50000000), and
//! New Classic / custom ROMs keep 256 MB.
//!
//! Behavioral oracle only (zero code imported): Ptolemy v1.0-gold
//! (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
//! product/InstallCore.swift:1190-1195) confirms retail Mac OS 9.2.2 runs
//! >= 1024 MB and disables guest Virtual Memory automatically at >= 1 GB.
use serde::{Deserialize, Serialize};

use crate::{native_target::NativeTarget, system_architecture, vm::VmProfile};

pub const MIB: i64 = 1024 * 1024;
pub const NEW_WORLD_RAM_MB: [u32; 6] = [64, 128, 256, 512, 768, 1024];
pub const OLD_WORLD_RAM_MB: [u32; 4] = [64, 128, 256, 512];

pub const GUEST_VM_HELP_BASE: &str = "Virtual Memory is a supported Mac OS 9.2.2 feature. Follow Mac OS (the default) uses the setting in this Mac's own Memory control panel, and On does the same even outside the default setup. Off starts Mac OS without Virtual Memory even if its Memory control panel asks for it. Virtual Memory uses some extra host CPU (about 11% more host instructions, measured).";

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct RamSizeEligibilityDto {
    pub mb: u32,
    pub available: bool,
    pub unavailable_reason: Option<String>,
    pub requires_qualified_config: bool,
    pub supports_vm_on: bool,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct GuestVmPolicyDto {
    pub choice: String,
    pub on_available: bool,
    pub on_unavailable_reason: Option<String>,
    pub help_text: String,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct RamPolicyDto {
    pub sizes: Vec<RamSizeEligibilityDto>,
    pub base_unavailable_reason: Option<String>,
    pub help_text: String,
    pub requires_256_mb_for_arch_change: bool,
    pub guest_vm: GuestVmPolicyDto,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct VmPoliciesDto {
    pub ram: RamPolicyDto,
    pub architecture: system_architecture::SystemArchitecturePolicyDto,
}

pub fn is_qualified_size(bytes: i64) -> bool {
    NEW_WORLD_RAM_MB.iter().any(|mb| bytes == i64::from(*mb) * MIB)
}

/// Coherent Virtual Memory on exact v02.28 admits 128, 256, 512, and 768 MiB;
/// 64 MiB and 1024 MiB stay Virtual-Memory-off only (mirrors `NewWorldRamCoherentVmOnCapacity`).
pub fn supports_coherent_vm_on(bytes: i64) -> bool {
    bytes == 128 * MIB || bytes == 256 * MIB || bytes == 512 * MIB || bytes == 768 * MIB
}

/// The 256 MB path keeps its historical ROM/architecture policy. Every other
/// qualified size requires the guest-owned map and an authenticated system ROM.
pub fn requires_qualified_configuration(bytes: i64) -> bool {
    is_qualified_size(bytes) && bytes != 256 * MIB
}

pub fn requires_qualified_configuration_for_profile(profile: &VmProfile) -> bool {
    profile.machine_target == "newworld"
        && requires_qualified_configuration(i64::from(profile.ram_mb) * MIB)
}

pub fn unavailable_reason(profile: &VmProfile, rom_family: Option<&str>) -> Option<&'static str> {
    if !profile.is_native_separate_newworld()
        || !profile.is_installed_newworld()
        || profile.system_disk.as_deref().map_or(true, str::is_empty)
        || NativeTarget::declared(profile.os_target.as_deref()) != Ok(NativeTarget::MacOs922)
    {
        return Some("Memory sizes other than 256 MB require an installed Mac OS 9.2.2 Mac with its own system disk.");
    }
    if profile
        .rom_override
        .as_deref()
        .is_some_and(|p| !p.is_empty())
        || rom_family != Some("v02.28")
    {
        return Some("Memory sizes other than 256 MB require the Mac OS 9.2.2 ROM from the system disk. Use 256 MB for a custom ROM.");
    }
    if system_architecture::effective(profile) != system_architecture::COHERENT {
        return Some("Memory sizes other than 256 MB require Coherent Memory. Choose 256 MB before changing the architecture.");
    }
    None
}

/// Per-size qualification check (#2871 Phase B): 128, 256, 512 and 768 MB are admitted
/// under Coherent Memory with Virtual Memory on; 64 MB and 1024 MB stay Virtual-Memory-off only.
pub fn size_unavailable_reason(
    profile: &VmProfile,
    bytes: i64,
    rom_family: Option<&str>,
) -> Option<&'static str> {
    if bytes == 256 * MIB {
        return None;
    }
    if let Some(reason) = unavailable_reason(profile, rom_family) {
        return Some(reason);
    }
    if bytes == 64 * MIB && profile.guest_virtual_memory == Some(true) {
        // #3451: keyed on an explicit On only. Follow Mac OS (None) and Off (Some(false)) are
        // both admitted at 64 MB, because the emulator's default resolves Follow to hybrid
        // there (VM declined), so neither can start Virtual Memory at 64 MB.
        return Some("64 MB does not support Virtual Memory. Set Virtual Memory to Follow Mac OS or Off, or choose 128, 256, 512 or 768 MB.");
    }
    if bytes == 1024 * MIB && profile.guest_virtual_memory == Some(true) {
        // Mac OS 9 disables Virtual Memory automatically at >= 1 GB, so Follow Mac OS stays
        // on hybrid VM-off there and explicit On is refused.
        return Some("1024 MB does not support Virtual Memory (Mac OS 9 disables Virtual Memory at 1 GB). Set Virtual Memory to Follow Mac OS or Off, or choose 128, 256, 512 or 768 MB.");
    }
    if bytes < i64::from(crate::unclassic_model::MIN_UNCLASSIC_RAM_MB) * MIB
        && profile.unclassic.as_ref().is_some_and(|u| u.enabled)
    {
        return Some("64 MB is not enough memory for UnClassic. Turn off UnClassic, or choose 128, 256, 512, 768 or 1024 MB.");
    }
    None
}

pub fn validate(profile: &VmProfile, bytes: i64, rom_family: Option<&str>) -> Result<(), String> {
    if profile.machine_target != "newworld" {
        return Ok(());
    }
    match bytes {
        n if n == 256 * MIB => Ok(()),
        n if requires_qualified_configuration(n) => {
            size_unavailable_reason(profile, n, rom_family).map_or(Ok(()), |s| Err(s.into()))
        }
        _ => Err("New World Macs support 64, 128, 256, 512, 768 or 1024 MB. 256 MB is the default.".into()),
    }
}

/// Match SheepStation's 256 MiB fallback (`NEWWORLD_USER_PREF_DEFAULTS` backfills
/// `"ramsize" = "268435456"` when absent; C++ `SheepShaver/src/prefs_items.cpp`
/// defaults a missing key to 16 MiB); never infer executable RAM from stale manifest
/// metadata. Invalid or repeated keys are an ambiguous request.
pub fn prefs_bytes(pf: &crate::prefs::PrefsFile) -> Result<i64, String> {
    match pf.get_all("ramsize").len() {
        0 => Ok(256 * MIB),
        1 => pf
            .get_int("ramsize")
            .ok_or_else(|| "Invalid Mac memory size in prefs.".into()),
        _ => Err("Repeated Mac memory size in prefs. Save Mac Memory again.".into()),
    }
}

pub fn validate_launch(
    profile: &VmProfile,
    pf: &crate::prefs::PrefsFile,
    rom_family: Option<&str>,
    automatic_rom: bool,
) -> Result<(), String> {
    let bytes = prefs_bytes(pf)?;
    // Caller overlays can override the ROM without changing the saved profile.
    // Admit the actual selection provenance, not only cached Settings metadata.
    if profile.machine_target == "newworld"
        && !automatic_rom
        && (requires_qualified_configuration(bytes)
            || requires_qualified_configuration(i64::from(profile.ram_mb) * MIB))
    {
        return Err("Memory sizes other than 256 MB require the ROM from the system disk. Remove the caller ROM override or choose 256 MB.".into());
    }
    validate(profile, bytes, rom_family)?;
    validate(profile, i64::from(profile.ram_mb) * MIB, rom_family)?;
    if bytes != i64::from(profile.ram_mb) * MIB {
        return Err(
            "Mac memory differs between Settings and prefs. Save Mac Memory again before starting."
                .into(),
        );
    }
    Ok(())
}

pub fn validate_saved(profile: &VmProfile, bytes: i64) -> Result<(), String> {
    validate(
        profile,
        bytes,
        profile.media_rom.as_ref().map(|rom| rom.family.as_str()),
    )
}

pub fn guest_vm_ram_unavailable_reason(
    profile: &VmProfile,
    rom_family: Option<&str>,
) -> Option<&'static str> {
    if profile.machine_target != "newworld" {
        return None;
    }
    if system_architecture::effective(profile) == system_architecture::NEWCLASSIC {
        return Some("New Classic does not support Mac OS virtual memory.");
    }
    let mut with_vm_on = profile.clone();
    with_vm_on.guest_virtual_memory = Some(true);
    size_unavailable_reason(&with_vm_on, i64::from(profile.ram_mb) * MIB, rom_family)
}

pub fn guest_vm_choice_str(profile: &VmProfile) -> &'static str {
    match profile.guest_virtual_memory {
        Some(true) => "on",
        Some(false) => "off",
        None => "auto",
    }
}

pub fn guest_vm_help_text(profile: &VmProfile, rom_family: Option<&str>) -> String {
    let architecture = system_architecture::effective(profile);
    let unavailable = guest_vm_ram_unavailable_reason(profile, rom_family);
    let has_non_v0228_rom = profile
        .rom_override
        .as_deref()
        .is_some_and(|p| !p.is_empty())
        || rom_family.is_some_and(|f| f != "v02.28");
    let note = if profile.ram_mb == 64 {
        "It is not available at 64 MB, so Mac OS starts without it. Choose 128, 256, 512 or 768 MB to use it.".to_string()
    } else if architecture == system_architecture::NEWCLASSIC {
        "New Classic does not support Mac OS virtual memory, so it stays off.".to_string()
    } else if let Some(reason) = unavailable {
        format!("On is not available for this Mac: {reason}")
    } else if has_non_v0228_rom {
        "Follow Mac OS turns it on only with Mac OS 9.2.2's own ROM. With this Mac's ROM, Mac OS starts without it unless you choose On.".to_string()
    } else {
        String::new()
    };
    if note.is_empty() {
        GUEST_VM_HELP_BASE.to_string()
    } else {
        format!("{GUEST_VM_HELP_BASE} {note}")
    }
}

pub fn ram_help_text(profile: &VmProfile, rom_family: Option<&str>) -> String {
    if profile.machine_target != "newworld" {
        return String::new();
    }
    if let Some(base) = unavailable_reason(profile, rom_family) {
        return base.to_string();
    }
    if profile.unclassic.as_ref().is_some_and(|u| u.enabled) {
        "UnClassic requires at least 128 MB (128, 256, 512, 768 or 1024 MB). Turn off UnClassic to run with 64 MB.".to_string()
    } else if profile.guest_virtual_memory == Some(true) {
        "With Virtual Memory set to On, Coherent Memory supports 128, 256, 512 or 768 MB. 64 MB and 1024 MB do not support Virtual Memory.".to_string()
    } else {
        "256 MB is the default. 128, 256, 512 and 768 MB support Virtual Memory on Coherent Memory; at 64 MB and 1024 MB Mac OS runs without Virtual Memory.".to_string()
    }
}

pub fn evaluate_ram_policy(profile: &VmProfile, rom_family: Option<&str>) -> RamPolicyDto {
    let is_newworld = profile.machine_target == "newworld";
    let sizes_list: &[u32] = if is_newworld {
        &NEW_WORLD_RAM_MB
    } else {
        &OLD_WORLD_RAM_MB
    };
    let sizes = sizes_list
        .iter()
        .map(|&mb| {
            let bytes = i64::from(mb) * MIB;
            let reason = if is_newworld {
                size_unavailable_reason(profile, bytes, rom_family).map(str::to_string)
            } else {
                None
            };
            RamSizeEligibilityDto {
                mb,
                available: reason.is_none(),
                unavailable_reason: reason,
                requires_qualified_config: is_newworld && requires_qualified_configuration(bytes),
                supports_vm_on: !is_newworld || supports_coherent_vm_on(bytes),
            }
        })
        .collect();
    let base_unavailable_reason = if is_newworld {
        unavailable_reason(profile, rom_family).map(str::to_string)
    } else {
        None
    };
    let vm_on_reason = guest_vm_ram_unavailable_reason(profile, rom_family).map(str::to_string);
    RamPolicyDto {
        sizes,
        base_unavailable_reason,
        help_text: ram_help_text(profile, rom_family),
        requires_256_mb_for_arch_change: requires_qualified_configuration_for_profile(profile),
        guest_vm: GuestVmPolicyDto {
            choice: guest_vm_choice_str(profile).to_string(),
            on_available: vm_on_reason.is_none(),
            on_unavailable_reason: vm_on_reason,
            help_text: guest_vm_help_text(profile, rom_family),
        },
    }
}

pub fn evaluate_vm_policies(profile: &VmProfile, is_running: bool) -> VmPoliciesDto {
    let rom_family = profile.media_rom.as_ref().map(|rom| rom.family.as_str());
    VmPoliciesDto {
        ram: evaluate_ram_policy(profile, rom_family),
        architecture: system_architecture::evaluate_policy(profile, is_running),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    fn profile() -> VmProfile {
        serde_json::from_value(serde_json::json!({
            "id":"ram.sheepvm", "name":"RAM", "rom_path":"", "ram_mb":512,
            "disk_paths":[], "cd_path":"", "screen":"win/800/600", "machine_target":"newworld",
            "storage_topology":"native-separate-v1", "newworld_boot_role":"installed", "system_disk":"system.dsk"
        })).unwrap()
    }
    #[test]
    fn executable_size_is_not_inferred_from_manifest() {
        use crate::prefs::PrefsFile;
        assert_eq!(prefs_bytes(&PrefsFile::parse("")), Ok(256 * MIB));
        assert_eq!(
            prefs_bytes(&PrefsFile::parse("ramsize 512M\n")),
            Ok(512 * MIB)
        );
        for value in [
            "ramsize garbage\n",
            "ramsize 9223372036854775807G\n",
            "ramsize 256M\nramsize 512M\n",
        ] {
            assert!(prefs_bytes(&PrefsFile::parse(value)).is_err());
        }
    }
    #[test]
    fn launch_rejects_manifest_prefs_disagreement() {
        let mut p = profile();
        for ram in NEW_WORLD_RAM_MB {
            p.ram_mb = ram;
            let missing = crate::prefs::PrefsFile::parse("");
            assert_eq!(
                validate_launch(&p, &missing, Some("v02.28"), true).is_ok(),
                ram == 256
            );
            for text in ["ramsize invalid\n", "ramsize 999999999999999999999G\n"] {
                assert!(validate_launch(
                    &p,
                    &crate::prefs::PrefsFile::parse(text),
                    Some("v02.28"),
                    true
                )
                .is_err());
            }
        }
    }
    #[test]
    fn caller_rom_override_cannot_use_saved_automatic_binding() {
        for ram in [64, 128, 512, 768, 1024] {
            let mut p = profile();
            p.ram_mb = ram;
            assert!(p.rom_override.is_none());
            let pf = crate::prefs::PrefsFile::parse(&format!("ramsize {ram}M\n"));
            assert!(validate_launch(&p, &pf, Some("v02.28"), false).is_err());
            assert!(validate_launch(&p, &pf, Some("v02.28"), true).is_ok());
            // Fresh launch identity must override cached eligible metadata.
            assert!(validate_launch(&p, &pf, Some("v02.27"), true).is_err());
            assert!(validate_launch(&p, &pf, None, true).is_err());
        }
        let mut p = profile();
        p.ram_mb = 256;
        assert!(validate_launch(
            &p,
            &crate::prefs::PrefsFile::parse("ramsize 256M\n"),
            Some("v02.28"),
            false
        )
        .is_ok());
    }
    #[test]
    fn every_qualified_size_matches_manifest_and_executable_prefs() {
        for ram in NEW_WORLD_RAM_MB {
            let mut p = profile();
            p.ram_mb = ram;
            let matching = crate::prefs::PrefsFile::parse(&format!("ramsize {ram}M\n"));
            assert!(validate_launch(&p, &matching, Some("v02.28"), true).is_ok());
            for other in NEW_WORLD_RAM_MB {
                if other != ram {
                    let mismatching = crate::prefs::PrefsFile::parse(&format!("ramsize {other}M\n"));
                    assert!(validate_launch(&p, &mismatching, Some("v02.28"), true).is_err());
                }
            }
        }
    }
    #[test]
    fn bounds_and_incompatible_transitions() {
        let p = profile();
        for bytes in [0, 32 * MIB, 64 * MIB + 1, 65 * MIB, 384 * MIB, 1280 * MIB, 1536 * MIB] {
            assert!(validate(&p, bytes, Some("v02.28")).is_err());
        }
        for ram in [64, 128, 512, 768, 1024] {
            let bytes = ram * MIB;
            let mut p = profile();
            p.ram_mb = ram as u32;
            assert!(validate(&p, bytes, Some("v02.28")).is_ok());
            for family in [None, Some("v02.27")] {
                assert!(validate(&p, bytes, family).is_err());
            }
            p.guest_virtual_memory = Some(true);
            if ram == 64 || ram == 1024 {
                assert!(validate_saved(&p, bytes).is_err());
                assert!(validate(&p, bytes, Some("v02.28")).is_err());
            } else {
                // #2871 Phase B/C: Coherent Memory on exact v02.28 admits 128, 512 and 768 MB with VM on,
                // while still refusing cached-ROM-less saved validation, non-v02.28, or New Classic.
                // Legacy saved "routed" manifests migrate on read to Coherent Memory.
                assert!(validate_saved(&p, bytes).is_err());
                assert!(validate(&p, bytes, Some("v02.28")).is_ok());
                assert!(validate(&p, bytes, Some("v02.27")).is_err());
                p.system_architecture = Some("routed".into());
                assert!(validate(&p, bytes, Some("v02.28")).is_ok());
                p.system_architecture = Some("newclassic".into());
                assert!(validate(&p, bytes, Some("v02.28")).is_err());
                p.system_architecture = None;
            }
            assert!(validate(&p, 256 * MIB, None).is_ok());
            p.guest_virtual_memory = None;
            p.system_architecture = Some("newclassic".into());
            assert!(validate(&p, bytes, Some("v02.28")).is_err());
            p.system_architecture = None;
            p.rom_override = Some("custom.rom".into());
            assert!(validate(&p, bytes, Some("v02.28")).is_err());
            p.rom_override = None;
            p.newworld_boot_role = Some("installer".into());
            assert!(validate(&p, bytes, Some("v02.28")).is_err());
            p.newworld_boot_role = Some("installed".into());
            p.system_disk = None;
            assert!(validate(&p, bytes, Some("v02.28")).is_err());
            p.system_disk = Some("system.dsk".into());
            p.storage_topology = None;
            assert!(validate(&p, bytes, Some("v02.28")).is_err());
            p.machine_target = "oldworld".into();
            assert!(validate(&p, bytes, None).is_ok());
        }
    }
    #[test]
    fn coherent_vmon_admits_128_to_768_and_rejects_64_1024_or_newclassic() {
        for ram in NEW_WORLD_RAM_MB {
            let mut p = profile();
            p.ram_mb = ram;
            p.guest_virtual_memory = Some(true);
            let pf = crate::prefs::PrefsFile::parse(&format!("ramsize {ram}M\n"));
            // Coherent on exact v02.28 admits 128, 256, 512, 768; rejects 64 and 1024.
            assert_eq!(
                validate_launch(&p, &pf, Some("v02.28"), true).is_ok(),
                ram != 64 && ram != 1024,
                "coherent VM-on ram={ram}"
            );
            // Non-v02.28 admits only 256.
            assert_eq!(
                validate_launch(&p, &pf, Some("v02.27"), true).is_ok(),
                ram == 256,
                "v02.27 VM-on ram={ram}"
            );
            // New Classic admits only 256.
            p.system_architecture = Some("newclassic".into());
            assert_eq!(
                validate_launch(&p, &pf, Some("v02.28"), true).is_ok(),
                ram == 256,
                "newclassic ram={ram}"
            );
            // Legacy saved "routed" migrates on read to Coherent Memory (#2871 Phase C).
            p.system_architecture = Some("routed".into());
            assert_eq!(
                validate_launch(&p, &pf, Some("v02.28"), true).is_ok(),
                ram != 64 && ram != 1024,
                "legacy routed migrated to coherent ram={ram}"
            );
        }
        // Follow Mac OS (None) and Off (Some(false)) both admit 1024 MB.
        for vm_setting in [None, Some(false)] {
            let mut p = profile();
            p.ram_mb = 1024;
            p.guest_virtual_memory = vm_setting;
            let pf = crate::prefs::PrefsFile::parse("ramsize 1024M\n");
            assert!(validate_launch(&p, &pf, Some("v02.28"), true).is_ok());
        }
    }
    #[test]
    fn unclassic_requires_at_least_128_mb_ram() {
        let mut p = profile();
        p.unclassic = Some(crate::unclassic_model::Installation {
            enabled: true,
            token: "a".repeat(32),
        });
        assert!(validate(&p, 64 * MIB, Some("v02.28")).is_err());
        assert!(validate(&p, 128 * MIB, Some("v02.28")).is_ok());
        p.unclassic.as_mut().unwrap().enabled = false;
        assert!(validate(&p, 64 * MIB, Some("v02.28")).is_ok());
    }

    #[test]
    fn evaluate_ram_policy_matches_validation_rules() {
        let mut p = profile();
        p.media_rom = Some(crate::vm::MediaRom {
            path: "/tmp/rom".into(),
            family: "v02.28".into(),
            asset: "rom-newworld-922".into(),
            sha256: "0".into(),
            md5: "0".into(),
            source_path: "/tmp/src".into(),
            source_size: 1,
            source_mtime_ns: 1,
            filesystem: "hfsplus".into(),
            catalog_path: "System Folder:Mac OS ROM".into(),
            partition_index: None,
            partition_offset_bytes: None,
            partition_size_bytes: None,
        });
        let dto = evaluate_ram_policy(&p, Some("v02.28"));
        assert_eq!(dto.sizes.len(), NEW_WORLD_RAM_MB.len());
        assert!(dto.sizes.iter().all(|s| s.available));
        assert!(dto.requires_256_mb_for_arch_change);
        assert!(dto.guest_vm.on_available);
        assert_eq!(dto.guest_vm.choice, "auto");

        p.ram_mb = 64;
        let dto64 = evaluate_ram_policy(&p, Some("v02.28"));
        assert!(!dto64.guest_vm.on_available);
        assert!(dto64
            .guest_vm
            .on_unavailable_reason
            .as_deref()
            .unwrap()
            .contains("64 MB"));
    }
}

#[cfg(test)]
mod cpp_parity_tests {
    use super::*;
    use std::path::Path;
    use std::process::Command;

    #[test]
    fn rust_ram_vm_and_architecture_policies_match_cpp_headers() {
        let include_dir = Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("..")
            .join("..")
            .join("SheepShaver")
            .join("src")
            .join("include");
        assert!(
            include_dir.join("ns_guest_vm.h").is_file()
                && include_dir.join("ns_architecture.h").is_file(),
            "missing C++ policy headers under {}",
            include_dir.display()
        );

        let work_dir = std::env::temp_dir().join(format!(
            "ss_policy_parity_{}_{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap_or_default()
                .as_nanos()
        ));
        std::fs::create_dir_all(&work_dir).unwrap();
        let cpp_path = work_dir.join("parity.cpp");
        let bin_path = work_dir.join("parity");

        let cpp_source = r#"
#include <cstdio>
#include <cstdint>
#include "ns_guest_vm.h"
#include "ns_architecture.h"
#include "newworld_ram_capacity.h"

int main() {
    const uint32_t sizes_mb[] = {32, 64, 128, 256, 384, 512, 768, 1024, 1280, 1536};
    for (uint32_t mb : sizes_mb) {
        uint32_t bytes = mb * 1024u * 1024u;
        std::printf("CAP %u %d %d %d\n",
            mb,
            NewWorldRamQualifiedCapacity(bytes) ? 1 : 0,
            NewWorldRamRequiresGuestPageMap(bytes) ? 1 : 0,
            NewWorldRamCoherentVmOnCapacity(bytes) ? 1 : 0);
    }

    const char* arch_vals[] = {"coherent", "newclassic", "routed", "unknown"};
    for (const char* v : arch_vals) {
        ns_architecture_env env{nullptr, v, nullptr, nullptr};
        ns_architecture_choice c = ns_architecture_choose(env);
        std::printf("ARCH %s %s %d\n", v, ns_architecture_name(c.arch), c.refused_value ? 1 : 0);
    }

    const uint32_t q_mb[] = {64, 128, 256, 512, 768, 1024};
    for (int nw = 0; nw <= 1; ++nw) {
        for (int nc = 0; nc <= 1; ++nc) {
            for (int v28 = 0; v28 <= 1; ++v28) {
                for (uint32_t mb : q_mb) {
                    ns_guest_vm_scope_inputs in{};
                    in.newworld = (nw == 1);
                    in.coherent_lane = true;
                    in.arch = nc ? NS_ARCHITECTURE_NEWCLASSIC : NS_ARCHITECTURE_COHERENT;
                    in.xlate = true;
                    in.exact_v0228 = (v28 == 1);
                    in.ram_base = 0;
                    in.ram_size = mb * 1024u * 1024u;
                    in.producer_only = false;
                    in.trampoline = true;
                    in.nk_supervisor = true;
                    in.edp_redirect = false;
                    char scratch[64] = {};
                    ns_guest_vm_decision d = ns_guest_vm_decide(nullptr, in, scratch, sizeof(scratch));

                    ns_architecture_ram_scope scope{};
                    scope.base = 0;
                    scope.size = mb * 1024u * 1024u;
                    scope.architecture = in.arch;
                    scope.exact_rom = (v28 == 1);
                    scope.xlate = true;
                    scope.vm_off = true;
                    scope.consistent_top = true;
                    scope.carve = true;
                    scope.default_parcel = true;
                    scope.default_staging = true;
                    scope.trampoline = true;
                    scope.nk_supervisor = true;
                    bool ram_vmoff_ok = (ns_architecture_ram_refusal(scope, false) == nullptr);
                    scope.vm_off = false;
                    bool ram_vmon_ok = (ns_architecture_ram_refusal(scope, false) == nullptr);
                    std::printf("MATRIX %d %d %d %u %d %d %d\n",
                        nw, nc, v28, mb, d.guest_controlled ? 1 : 0,
                        ram_vmoff_ok ? 1 : 0, ram_vmon_ok ? 1 : 0);
                }
            }
        }
    }
    return 0;
}
"#;
        std::fs::write(&cpp_path, cpp_source).unwrap();
        let compile = Command::new("c++")
            .arg("-std=c++17")
            .arg("-I")
            .arg(&include_dir)
            .arg(&cpp_path)
            .arg("-o")
            .arg(&bin_path)
            .output()
            .expect("failed to invoke c++ for policy parity test");
        assert!(
            compile.status.success(),
            "C++ policy parity harness compile failed: {}",
            String::from_utf8_lossy(&compile.stderr)
        );
        let run = Command::new(&bin_path)
            .output()
            .expect("failed to run C++ policy parity harness");
        let _ = std::fs::remove_dir_all(&work_dir);
        assert!(
            run.status.success(),
            "C++ policy parity harness exited with error: {}",
            String::from_utf8_lossy(&run.stderr)
        );

        let stdout = String::from_utf8(run.stdout).unwrap();
        let mut cap_checked = 0;
        let mut arch_checked = 0;
        let mut matrix_checked = 0;

        for line in stdout.lines() {
            let parts: Vec<&str> = line.split_whitespace().collect();
            match parts.as_slice() {
                ["CAP", mb_s, qual, pgmap, vmon] => {
                    cap_checked += 1;
                    let mb: i64 = mb_s.parse().unwrap();
                    let bytes = mb * MIB;
                    assert_eq!(*qual == "1", is_qualified_size(bytes), "CAP qual {mb}");
                    assert_eq!(
                        *pgmap == "1",
                        requires_qualified_configuration(bytes),
                        "CAP pgmap {mb}"
                    );
                    assert_eq!(
                        *vmon == "1",
                        supports_coherent_vm_on(bytes),
                        "CAP vmon {mb}"
                    );
                }
                ["ARCH", input, cpp_name, cpp_refused] => {
                    arch_checked += 1;
                    let parsed = crate::system_architecture::parse_setting(input);
                    let p = VmProfile {
                        machine_target: "newworld".into(),
                        system_architecture: Some((*input).to_string()),
                        ..serde_json::from_value(serde_json::json!({
                            "id": "p.sheepvm", "name": "P", "rom_path": "", "ram_mb": 256,
                            "disk_paths": [], "cd_path": "", "screen": "win/800/600",
                            "machine_target": "newworld"
                        }))
                        .unwrap()
                    };
                    assert_eq!(crate::system_architecture::effective(&p), *cpp_name);
                    assert_eq!(parsed.is_err(), *cpp_refused == "1", "ARCH refused {input}");
                }
                ["MATRIX", nw, nc, v28, mb_s, cpp_vm_default, cpp_ram_vmoff, cpp_ram_vmon] => {
                    matrix_checked += 1;
                    let mb: u32 = mb_s.parse().unwrap();
                    let bytes = i64::from(mb) * MIB;
                    let is_nw = *nw == "1";
                    let is_nc = *nc == "1";
                    let is_v28 = *v28 == "1";
                    let rom_family = if is_v28 { Some("v02.28") } else { Some("v02.27") };
                    let mut p: VmProfile = serde_json::from_value(serde_json::json!({
                        "id": "p.sheepvm", "name": "P", "rom_path": "", "ram_mb": mb,
                        "disk_paths": [], "cd_path": "", "screen": "win/800/600",
                        "machine_target": if is_nw { "newworld" } else { "oldworld" },
                        "storage_topology": "native-separate-v1",
                        "newworld_boot_role": "installed",
                        "system_disk": "system.dsk",
                        "system_architecture": if is_nc { serde_json::Value::String("newclassic".into()) } else { serde_json::Value::Null }
                    }))
                    .unwrap();

                    // Scoped default VM-on in C++ matches Rust VM-on eligibility under NewWorld
                    if is_nw {
                        let rust_vm_on_ok = guest_vm_ram_unavailable_reason(&p, rom_family).is_none();
                        if is_v28 && !is_nc {
                            assert_eq!(
                                *cpp_vm_default == "1",
                                rust_vm_on_ok,
                                "VM-on parity nw={nw} nc={nc} v28={v28} mb={mb}"
                            );
                        } else {
                            assert_eq!(*cpp_vm_default, "0");
                        }
                    }

                    // For non-256 MiB sizes (which require guest PageMap in C++), C++ ram refusal
                    // matches Rust ram_policy::validate.
                    if is_nw && mb != 256 {
                        p.guest_virtual_memory = Some(false);
                        assert_eq!(
                            *cpp_ram_vmoff == "1",
                            validate(&p, bytes, rom_family).is_ok(),
                            "RAM VM-off parity nc={nc} v28={v28} mb={mb}"
                        );
                        p.guest_virtual_memory = Some(true);
                        assert_eq!(
                            *cpp_ram_vmon == "1",
                            validate(&p, bytes, rom_family).is_ok(),
                            "RAM VM-on parity nc={nc} v28={v28} mb={mb}"
                        );
                    }
                }
                _ => panic!("unexpected line from C++ parity probe: {line}"),
            }
        }
        assert_eq!(cap_checked, 10);
        assert_eq!(arch_checked, 4);
        assert_eq!(matrix_checked, 2 * 2 * 2 * 6);
    }
}
