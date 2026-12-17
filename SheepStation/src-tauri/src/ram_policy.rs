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
use crate::{native_target::NativeTarget, system_architecture, vm::VmProfile};

pub const MIB: i64 = 1024 * 1024;
pub const NEW_WORLD_RAM_MB: [u32; 6] = [64, 128, 256, 512, 768, 1024];

pub fn is_qualified_size(bytes: i64) -> bool {
    NEW_WORLD_RAM_MB.iter().any(|mb| bytes == i64::from(*mb) * MIB)
}

/// The 256 MB path keeps its historical ROM/architecture policy. Every other
/// qualified size requires the guest-owned map and an authenticated system ROM.
pub fn requires_qualified_configuration(bytes: i64) -> bool {
    is_qualified_size(bytes) && bytes != 256 * MIB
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
    if bytes < i64::from(crate::unclassic_mac::MIN_UNCLASSIC_RAM_MB) * MIB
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
        p.unclassic = crate::unclassic_mac::Installation::test_stub(true);
        assert!(validate(&p, 64 * MIB, Some("v02.28")).is_err());
        assert!(validate(&p, 128 * MIB, Some("v02.28")).is_ok());
        p.unclassic = crate::unclassic_mac::Installation::test_stub(false);
        assert!(validate(&p, 64 * MIB, Some("v02.28")).is_ok());
    }
}
