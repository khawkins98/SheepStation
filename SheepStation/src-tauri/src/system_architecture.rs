//! The per-Mac "System architecture" setting (#2871, #2851).
//!
//! Technical: the emulator reads one `architecture` pref (`coherent`, `newclassic`;
//! `NS_ARCHITECTURE` overrides it) and prints an `[ARCHITECTURE]` receipt at launch
//! (SheepShaver/src/include/ns_architecture.h). This module owns the SheepStation side: the
//! manifest value (`VmProfile::system_architecture`), the pref it writes into the Mac's prefs
//! file at launch, which Macs may use New Classic, and the launch command New Classic needs.
//!
//! Plain terms: Coherent Memory is the default and stays the default. A Mac with nothing saved
//! (every Mac created before this setting, or a legacy manifest that saved `"routed"` before
//! #2871 Phase C retired Routed Memory) launches under Coherent Memory with no `architecture`
//! line in its prefs.
//!
//! Deliberate limits, so a later change does not widen them by accident:
//! - Coherent is stored as absence (`None`) and written as NO pref, so the emulator's own
//!   default (Coherent Memory for Mac OS 9.2.2 on exact v02.28, including guest Virtual Memory
//!   at 128, 256 or 512 MB, #2871 Phase B) applies. Legacy saved `"routed"` manifests migrate
//!   on read to Coherent Memory (`None`), while new `"routed"` writes are refused (#2871 Phase C).
//! - New Classic is offered only for an installed, native-separate Mac OS 9.2.2 Mac. It boots
//!   that Mac's real system disk read-write (the launcher's `--system`), so changes persist.
//!   Because the disk driver is experimental, every New Classic session starts only after an
//!   APFS snapshot of the disk succeeds (newclassic_snapshot.rs; Ken 2026-11-07, "middle
//!   path"), and Settings offers a revert to it. Until 2026-11-07 it booted a disposable
//!   per-run copy (`--media`) and kept nothing.

use std::collections::HashMap;
use std::path::Path;
use std::process::Command;

use serde::{Deserialize, Serialize};

use crate::{ram_policy, vm::VmProfile};

pub const COHERENT: &str = "coherent";
pub const NEWCLASSIC: &str = "newclassic";

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct ArchitectureChoiceDto {
    pub value: String,
    pub title: String,
    pub badge: String,
    pub option_label: String,
    pub description: String,
    pub available: bool,
    pub disabled_reason: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct NewClassicSnapshotDto {
    pub visible: bool,
    pub can_revert: bool,
    pub can_delete: bool,
    pub taken_at: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct SystemArchitecturePolicyDto {
    pub visible: bool,
    pub effective: String,
    pub choices: Vec<ArchitectureChoiceDto>,
    pub newclassic_unavailable_reason: Option<String>,
    pub requires_256_mb_for_change: bool,
    pub snapshot: NewClassicSnapshotDto,
}

/// The launcher profile for a SheepStation New Classic launch
/// (SheepShaver/tools/boot-profiles/newclassic-product-v0228.profile).
pub const NEWCLASSIC_PROFILE: &str = "newclassic-product-v0228";

/// The only ROM family New Classic runs (the retail Mac OS 9.2.2 ROM, #2851).
pub const NEWCLASSIC_ROM_FAMILY: &str = "v02.28";

/// Parse a value from the Settings UI or the acceptance CLI into its stored form.
/// `coherent` is stored as `None` (see the module comment); anything else unknown (including
/// retired `routed`, #2871 Phase C) is refused.
pub fn parse_setting(value: &str) -> Result<Option<String>, String> {
    match value {
        COHERENT => Ok(None),
        NEWCLASSIC => Ok(Some(value.to_string())),
        _ => Err(format!(
            "System architecture must be '{COHERENT}' or '{NEWCLASSIC}', not '{value}'."
        )),
    }
}

/// What this Mac will ask the emulator for. Legacy saved `"routed"` values (#2871 Phase C)
/// and any other unrecognised stored value migrate on read to Coherent Memory (the default)
/// rather than reaching the emulator; Old World Macs never carry the setting.
pub fn effective(profile: &VmProfile) -> &'static str {
    if profile.machine_target != "newworld" {
        return COHERENT;
    }
    match profile.system_architecture.as_deref() {
        Some(NEWCLASSIC) => NEWCLASSIC,
        _ => COHERENT,
    }
}

/// The `architecture` pref line for this Mac's prefs file, or `None` to remove it.
pub fn pref_value(profile: &VmProfile) -> Option<&'static str> {
    match effective(profile) {
        COHERENT => None,
        other => Some(other),
    }
}

/// Make the Mac's prefs file say what the manifest says. Called on every launch-time prefs
/// normalisation, so a stale or hand-written `architecture` line cannot override the setting.
pub fn apply_pref(pf: &mut crate::prefs::PrefsFile, profile: &VmProfile) {
    pf.remove_all("architecture");
    if let Some(value) = pref_value(profile) {
        pf.set("architecture", value);
    }
}

/// The manifest owns the choice, so a launch variable left in a debug overlay cannot silently
/// run another architecture than Settings shows (the same rule as the Virtual Memory pair).
pub fn scrub_env(env_vars: &mut HashMap<String, String>) {
    env_vars.remove("NS_ARCHITECTURE");
}

/// Why this Mac cannot use New Classic, in words for the Settings UI, or `None` when it can.
/// Mirrored by `newClassicUnavailableReason` in src/settings/system-architecture.ts; the launch
/// re-checks it, so a stale UI cannot start an ineligible Mac.
pub fn newclassic_unavailable_reason(profile: &VmProfile) -> Option<&'static str> {
    if profile.machine_target != "newworld" {
        return Some("New Classic runs Mac OS 9.2.2 only, on a New World Mac.");
    }
    if !profile.is_native_separate_newworld() {
        return Some("New Classic needs a Mac with its own Mac OS 9.2.2 system disk. Create one with Fresh Install or by importing a disk.");
    }
    if !profile.is_installed_newworld() {
        return Some("Finish installing Mac OS 9.2.2 and start this Mac once first. New Classic has no CD drive, so it cannot run the installer.");
    }
    if profile.guest_virtual_memory == Some(true) {
        // #3451: only an explicit On blocks. Follow Mac OS resolves to hybrid under New Classic.
        return Some("Set Virtual Memory to Follow Mac OS or Off first. New Classic does not support Mac OS virtual memory.");
    }
    None
}

/// New Classic runs only the v02.28 ROM. Checked at launch, after the Mac's ROM is resolved.
pub fn newclassic_rom_refusal(family: &str) -> Option<String> {
    (family != NEWCLASSIC_ROM_FAMILY).then(|| format!(
        "Cannot start in New Classic: it needs the Mac OS 9.2.2 ROM ({NEWCLASSIC_ROM_FAMILY}), but this Mac uses {family}. Choose Coherent Memory in Settings → Advanced."
    ))
}

pub fn evaluate_policy(profile: &VmProfile, is_running: bool) -> SystemArchitecturePolicyDto {
    let is_newworld = profile.machine_target == "newworld";
    let current = effective(profile);
    let nc_reason = newclassic_unavailable_reason(profile);
    let requires_256 = ram_policy::requires_qualified_configuration_for_profile(profile);
    let nc_locked = (nc_reason.is_some() && current != NEWCLASSIC) || requires_256;

    let nc_disabled_reason = if requires_256 {
        Some("Choose 256 MB in Mac Memory before changing the architecture.".to_string())
    } else if current != NEWCLASSIC {
        nc_reason.map(str::to_string)
    } else {
        None
    };

    let choices = vec![
        ArchitectureChoiceDto {
            value: COHERENT.to_string(),
            title: "Coherent Memory".to_string(),
            badge: "Default · recommended".to_string(),
            option_label: "Coherent Memory (default)".to_string(),
            description: "The real Mac OS kernel, with one consistent memory map that Mac OS and the emulator always agree on. The supported way to run Mac OS 9.2.2, including Virtual Memory (128, 256, 512 or 768 MB; and 64 or 1024 MB with Virtual Memory off).".to_string(),
            available: true,
            disabled_reason: None,
        },
        ArchitectureChoiceDto {
            value: NEWCLASSIC.to_string(),
            title: "New Classic".to_string(),
            badge: "Experimental".to_string(),
            option_label: "New Classic (experimental)".to_string(),
            description: "A lightweight kernel rebuilt by the host, in the spirit of Apple's Classic environment. It starts quickly, but much is missing or unverified: no ATI 3D acceleration, USB, CD drive or Mac OS virtual memory, and only the first partition of the system disk; shared folder and Internet (NAT) networking are experimental (VDE/AppleTalk and app-launched sessions are unverified); some apps still crash (including Photoshop 7.0.1); the clock can jitter; and it stops if Mac OS asks for something it does not provide yet. Changes you make while using it are kept on this Mac's disk. Before each New Classic session SheepStation takes an instant snapshot of the disk, so you can revert to how it was before the last New Classic session.".to_string(),
            available: !nc_locked,
            disabled_reason: nc_disabled_reason,
        },
    ];

    let snap = if is_newworld {
        profile.newclassic_snapshot.as_ref()
    } else {
        None
    };
    let snapshot = match snap {
        Some(s) => NewClassicSnapshotDto {
            visible: true,
            can_revert: !is_running,
            can_delete: !is_running,
            taken_at: Some(s.taken_at.clone()),
        },
        None => NewClassicSnapshotDto {
            visible: is_newworld && current == NEWCLASSIC,
            can_revert: false,
            can_delete: false,
            taken_at: None,
        },
    };

    SystemArchitecturePolicyDto {
        visible: is_newworld,
        effective: current.to_string(),
        choices,
        newclassic_unavailable_reason: nc_reason.map(str::to_string),
        requires_256_mb_for_change: requires_256,
        snapshot,
    }
}

/// `sheep preflight` for a New Classic launch: the same profile and medium the boot uses.
pub fn build_newclassic_preflight_command(
    sheep: &str,
    emulator: &str,
    system_disk: &str,
    env_vars: Option<&HashMap<String, String>>,
) -> Command {
    let mut command = Command::new(sheep);
    command.args(["preflight", "--profile", NEWCLASSIC_PROFILE, "--system", system_disk]);
    if let Some(vars) = env_vars {
        for (key, value) in vars {
            if !value.is_empty() {
                command.env(key, value);
            }
        }
    }
    command.env("NS_SLOT_BINARY", emulator);
    command
}

/// `sheep boot` for a New Classic launch.
///
/// Technical: `--system <system disk>` makes the launcher set NS_M18_ATA_IMAGE to the Mac's own
/// disk file, with no copy (sheep `build_boot_command`, system branch), which the profile's
/// NS_II_BOOT_DISK_HLE=1 hands to the boot-time `.Disk` driver and its NS_PK_DISK_RW=1 attaches
/// read-write. The caller must have taken the pre-session snapshot first
/// (vm::take_newclassic_snapshot); this builder does not. sheep's `--system` also asks for an
/// empty ATAPI packet drive (NS_M18_ATAPI_DEVICE=1); New Classic registers no ATA/ATAPI device
/// model (#2851 PK-1), so that request has nothing to configure. No exchange disk, work disks or
/// native NVRAM handoff is attached: New Classic has no device models to serve them (PK-14).
/// Plain terms: New Classic runs on this Mac's own disk; the snapshot is the way back.
pub fn build_newclassic_boot_command(
    sheep: &str,
    emulator: &str,
    system_disk: &str,
    vm_dir: &Path,
    env_vars: Option<&HashMap<String, String>>,
) -> Command {
    build_newclassic_boot_command_with_transport(
        sheep,
        emulator,
        system_disk,
        vm_dir,
        env_vars,
        crate::vm::ConsoleTransport::Sdl3,
        "",
    )
}

pub fn build_newclassic_boot_command_with_transport(
    sheep: &str,
    emulator: &str,
    system_disk: &str,
    vm_dir: &Path,
    env_vars: Option<&HashMap<String, String>>,
    transport: crate::vm::ConsoleTransport,
    window_title: &str,
) -> Command {
    let mut command = Command::new(sheep);
    command
        .args(["boot", "--profile", NEWCLASSIC_PROFILE, "--system", system_disk])
        .args(["--timeout", "0"])
        .args(["--", "--setenv"])
        .arg(format!("HOME={}", vm_dir.to_string_lossy()))
        .arg("--setenv")
        .arg(format!(
            "NS_RPC_DISCOVERY_FILE={}",
            vm_dir.join("rpc_socket").to_string_lossy()
        ));
    match transport {
        crate::vm::ConsoleTransport::Sdl3 => {
            command
                .arg("--setenv")
                .arg("NS_CONSOLE_MANAGED=1")
                .arg("--setenv")
                .arg(format!("NS_CONSOLE_OWNER_PID={}", std::process::id()))
                .arg("--setenv")
                .arg("NS_SDL_HIDE_WINDOW=0");
            if !window_title.is_empty() {
                command
                    .arg("--setenv")
                    .arg(format!("NS_WINDOW_TITLE={window_title}"));
            }
        }
    }
    command
        .arg("--prefs")
        .arg(vm_dir.join("prefs"))
        .args(["--label", "siliconsheep"])
        .current_dir(vm_dir)
        // #39: end-user SheepStation Macs run uncapped without dev-host boot tokens.
        .env(
            crate::boot_admission::UNLOCKED_BOOT_ENV.0,
            crate::boot_admission::UNLOCKED_BOOT_ENV.1,
        )
        .env("NS_SLOT_BINARY", emulator)
        .env("NS_SLOT_BOOTLOG_LINK", vm_dir.join("last_run.log"))
        .env("NS_SLOT_STREAM_BOOTLOG", "1");
    if let Some(vars) = env_vars {
        let mut keys: Vec<_> = vars.keys().collect();
        keys.sort();
        for key in keys {
            let value = &vars[key];
            if !value.is_empty() {
                command.arg("--setenv").arg(format!("{}={}", key, value));
            }
        }
    }
    command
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
        for (key, value) in extra.as_object().unwrap() {
            base[key] = value.clone();
        }
        serde_json::from_value(base).unwrap()
    }

    fn args(command: &Command) -> Vec<String> {
        command.get_args().map(|a| a.to_string_lossy().to_string()).collect()
    }

    #[test]
    fn coherent_is_stored_as_absence_and_unknown_or_retired_values_are_refused() {
        assert_eq!(parse_setting("coherent").unwrap(), None);
        assert_eq!(parse_setting("newclassic").unwrap().as_deref(), Some("newclassic"));
        for bad in ["", "routed", "Coherent", "classic", "newclassic "] {
            assert!(parse_setting(bad).is_err(), "{bad:?} must be refused");
        }
    }

    #[test]
    fn an_existing_mac_with_no_setting_stays_coherent_and_writes_no_pref() {
        let mac = profile(serde_json::json!({}));
        assert_eq!(mac.system_architecture, None);
        assert_eq!(effective(&mac), COHERENT);
        assert_eq!(pref_value(&mac), None);
        let json = serde_json::to_value(&mac).unwrap();
        assert!(json.get("system_architecture").is_none(), "absence must serialise away");
    }

    #[test]
    fn the_pref_follows_the_manifest_and_migrates_legacy_routed_to_coherent() {
        let mut pf = crate::prefs::PrefsFile::parse("");
        pf.set("architecture", "newclassic");
        apply_pref(&mut pf, &profile(serde_json::json!({})));
        assert_eq!(pf.get("architecture"), None, "coherent removes a stale line");
        pf.set("architecture", "routed");
        let legacy_routed = profile(serde_json::json!({"system_architecture": "routed"}));
        assert_eq!(effective(&legacy_routed), COHERENT);
        assert_eq!(pref_value(&legacy_routed), None);
        apply_pref(&mut pf, &legacy_routed);
        assert_eq!(pf.get("architecture"), None, "legacy routed migrates on read to coherent");
        apply_pref(&mut pf, &profile(serde_json::json!({"system_architecture": "newclassic"})));
        assert_eq!(pf.get("architecture"), Some("newclassic"));
        apply_pref(&mut pf, &profile(serde_json::json!({"system_architecture": "bogus"})));
        assert_eq!(pf.get("architecture"), None, "an unknown stored value is not forwarded");
    }

    #[test]
    fn old_world_macs_never_carry_an_architecture() {
        let mac = profile(serde_json::json!({"machine_target": "oldworld", "system_architecture": "newclassic"}));
        assert_eq!(effective(&mac), COHERENT);
        assert_eq!(pref_value(&mac), None);
    }

    #[test]
    fn new_classic_needs_an_installed_native_mac_without_virtual_memory() {
        assert_eq!(newclassic_unavailable_reason(&profile(serde_json::json!({}))), None);
        for (extra, needle) in [
            (serde_json::json!({"machine_target": "oldworld"}), "New World"),
            (serde_json::json!({"storage_topology": null}), "own Mac OS 9.2.2 system disk"),
            (serde_json::json!({"newworld_boot_role": "installer"}), "Finish installing"),
            (serde_json::json!({"newworld_boot_role": "target-pending"}), "Finish installing"),
            (serde_json::json!({"guest_virtual_memory": true}), "Virtual Memory"),
        ] {
            let reason = newclassic_unavailable_reason(&profile(extra.clone()))
                .unwrap_or_else(|| panic!("{extra} must be refused"));
            assert!(reason.contains(needle), "{reason}");
        }
    }

    #[test]
    fn new_classic_refuses_any_rom_but_v0228() {
        assert_eq!(newclassic_rom_refusal("v02.28"), None);
        assert!(newclassic_rom_refusal("v02.27").unwrap().contains("v02.27"));
    }

    #[test]
    fn launch_variables_cannot_override_the_manifest() {
        let mut vars = HashMap::from([
            ("NS_ARCHITECTURE".to_string(), "routed".to_string()),
            ("NS_JIT_NO_HEARTBEAT".to_string(), "1".to_string()),
        ]);
        scrub_env(&mut vars);
        assert!(!vars.contains_key("NS_ARCHITECTURE"));
        assert!(vars.contains_key("NS_JIT_NO_HEARTBEAT"));
    }

    #[test]
    fn new_classic_boots_the_macs_own_system_disk() {
        let vm_dir = Path::new("/tmp/Test Mac.sheepvm");
        let vars = HashMap::from([("NS_SHEEP_ROM_NEWWORLD_922".to_string(), "/tmp/rom".to_string())]);
        let boot = build_newclassic_boot_command(
            "sheep", "/bin/SheepShaver", "/tmp/Test Mac.sheepvm/system.dsk", vm_dir, Some(&vars));
        let argv = args(&boot);
        assert_eq!(&argv[..5], ["boot", "--profile", NEWCLASSIC_PROFILE, "--system", "/tmp/Test Mac.sheepvm/system.dsk"]);
        // The real disk, not a per-run copy: the read-write switch lives in the profile, and the
        // launch path takes the APFS snapshot before building this command.
        assert!(!argv.iter().any(|a| a == "--media" || a.starts_with("NS_M18_ATA_IMAGE=")));
        assert!(!argv.iter().any(|a| a.contains("NS_PK_DISK_RW")), "the profile owns it");
        assert!(!argv.iter().any(|a| a.contains("ATAPI") || a == "--exchange" || a == "--optical"));
        assert!(argv.windows(2).any(|w| w[0] == "--prefs" && w[1].ends_with("Test Mac.sheepvm/prefs")));
        assert!(!argv.iter().any(|a| a == "--no-relaunch-on-restart"));
        assert!(argv.iter().any(|a| a == "NS_SHEEP_ROM_NEWWORLD_922=/tmp/rom"));
        let preflight = build_newclassic_preflight_command(
            "sheep", "/bin/SheepShaver", "/tmp/Test Mac.sheepvm/system.dsk", Some(&vars));
        assert_eq!(args(&preflight), ["preflight", "--profile", NEWCLASSIC_PROFILE, "--system", "/tmp/Test Mac.sheepvm/system.dsk"]);
    }
}
