//! Direct Rust App Launcher & Product Boot Profiles (#98 1A).
//!
//! Replaces the `sheep -> ss-slot-boot.sh -> SheepShaver` wrapper chain inside
//! `SheepStation.app` with direct `SheepShaver` spawning, native `flock` custody
//! (`ns_flock`), direct FD inheritance, and structured launch receipts.

use serde::{Deserialize, Serialize};
use std::collections::HashMap;
use std::path::{Path, PathBuf};
use std::process::Command;

use crate::boot_admission;
use crate::hfs_classic;
use crate::media_ops;
use crate::ns_flock::BootFlockLease;
use crate::vm;

/// Built-in NewWorld product base environment (`newworld-product-base.profile`).
pub const NEWWORLD_PRODUCT_BASE_ENV: &[(&str, &str)] = &[
    ("NS_M18_TRAMPOLINE", "1"),
    ("NS_M18_NK_SUPERVISOR", "1"),
    ("NS_M18_PAGED_MMU", "1"),
    ("NS_M18_LIVE_KDP", "1"),
    ("NS_NW_PIC", "1"),
    ("NS_NW_HOST_IRQ", "1"),
    ("NS_NW_IRQ_CONSUME", "1"),
    ("NS_M18_DTBASE_PROPAGATE", "1"),
    ("NS_M18_UNIVTABLE_PROPAGATE", "1"),
    ("NS_M18_DEV_ATA", "1"),
    ("NS_M18_DISK_BOOTDEV", "1"),
    ("NS_M18_DISK_SERVE", "1"),
    ("NS_M18_KEYLARGO_ATA_PARCEL", "1"),
    ("NS_M18_DT_MIRROR_FULL", "1"),
    ("NS_M18_OFCI_AAPL_INTERRUPTS", "0"),
    ("NS_M18_OFCI_ESCC_TOPOLOGY", "1"),
    ("NS_M18_NW_DISK_AUTOMOUNT", "1"),
    ("NS_M18_HWINFO_PUBLISH", "1"),
    ("NS_M18_LOWMEM_ALIAS", "1"),
    ("NS_M18_IRP_ALIAS", "1"),
    ("NS_M18_PIC_VWIN", "1"),
    ("NS_M18_IPL_MIRROR", "1"),
    ("NS_M18_SYNTH_PIC_TICK", "0"),
    ("NS_M18_OFCI_BOOTPATH", "/pci/mac-io/ata-3/ata-disk@0:6"),
    ("NS_M18_DEV_ATI", "1"),
    ("NS_M18_ATI_APERTURES", "1"),
    ("NS_M18_ATI_AGP_TOPOLOGY", "1"),
    ("NS_M18_ATI_PM4_2D", "1"),
    ("NS_EXPERIMENTAL_ATI_RAGE128PS_IDENTITY", "1"),
    ("NS_M18_RAGE128PS_FINDER_HOSTDATA", "1"),
];

pub const NEWCLASSIC_PRODUCT_ENV: &[(&str, &str)] = &[
    ("NS_II_BOOT_DISK_HLE", "1"),
    ("NS_PK_DISK_RW", "1"),
];

pub const LAUNCH_RECEIPT_FILE: &str = "launch-receipt.json";

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
#[serde(rename_all = "camelCase")]
pub struct LaunchReceipt {
    pub schema: u32,
    pub vm_id: String,
    pub mac_name: String,
    pub profile: String,
    pub launcher_pid: u32,
    pub launcher_uid: u32,
    pub launcher_birth: u64,
    pub emulator_pid: u32,
    pub emulator_path: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub rom_sha256: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub rom_asset: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub rom_family: Option<String>,
    pub started_unix_ms: u64,
}

pub fn write_launch_receipt(vm_dir: &Path, receipt: &LaunchReceipt) -> Result<(), String> {
    let dest = vm_dir.join(LAUNCH_RECEIPT_FILE);
    let tmp = vm_dir.join(format!("{LAUNCH_RECEIPT_FILE}.tmp"));
    let json = serde_json::to_vec_pretty(receipt).map_err(|e| e.to_string())?;
    std::fs::write(&tmp, json).map_err(|e| e.to_string())?;
    std::fs::rename(&tmp, &dest).map_err(|e| {
        let _ = std::fs::remove_file(&tmp);
        e.to_string()
    })
}

pub fn read_launch_receipt(vm_dir: &Path) -> Result<LaunchReceipt, String> {
    let bytes = std::fs::read(vm_dir.join(LAUNCH_RECEIPT_FILE))
        .map_err(|e| format!("Cannot read launch receipt: {e}"))?;
    let receipt: LaunchReceipt =
        serde_json::from_slice(&bytes).map_err(|e| format!("Invalid launch receipt: {e}"))?;
    if receipt.schema != 1 {
        return Err(format!("Unsupported launch receipt schema {}", receipt.schema));
    }
    Ok(receipt)
}

pub fn remove_launch_receipt(vm_dir: &Path) {
    let _ = std::fs::remove_file(vm_dir.join(LAUNCH_RECEIPT_FILE));
}

/// Locate the bundled `ether-ndrv/ethernet-pci.pef` NDRV binary in `Contents/Resources/`
/// (with dev-tree fallback under `#[cfg(any(test, debug_assertions))]`).
pub fn find_ethernet_pci_pef() -> Option<PathBuf> {
    find_ethernet_pci_pef_in(
        std::env::current_exe().ok(),
        std::env::current_dir().ok(),
        checkout_ethernet_pci_pef_candidate(),
    )
}

fn checkout_ethernet_pci_pef_candidate() -> Option<PathBuf> {
    #[cfg(any(test, debug_assertions))]
    {
        return crate::runtime_repo_root()
            .map(|root| root.join("SheepShaver/tools/ether-ndrv/ethernet-pci.pef"));
    }
    #[cfg(not(any(test, debug_assertions)))]
    None
}

pub fn find_ethernet_pci_pef_in(
    executable: Option<PathBuf>,
    cwd: Option<PathBuf>,
    checkout: Option<PathBuf>,
) -> Option<PathBuf> {
    let mut candidates = Vec::new();
    if let Some(exe) = executable {
        if let Some(dir) = exe.parent() {
            candidates.push(dir.join("../Resources/ether-ndrv/ethernet-pci.pef"));
            candidates.push(dir.join("../../../../SheepShaver/tools/ether-ndrv/ethernet-pci.pef"));
        }
    }
    if let Some(cwd) = cwd {
        candidates.push(cwd.join("SheepShaver/tools/ether-ndrv/ethernet-pci.pef"));
        candidates.push(cwd.join("../SheepShaver/tools/ether-ndrv/ethernet-pci.pef"));
    }
    candidates.extend(checkout);
    candidates.into_iter().find(|p| p.is_file())
}

/// Compute the merged environment map for a built-in product boot profile.
pub fn profile_env_map(profile_name: &str) -> Result<HashMap<String, String>, String> {
    let mut env = HashMap::new();
    if profile_name == "newclassic-product-v0228" {
        for &(k, v) in NEWCLASSIC_PRODUCT_ENV {
            env.insert(k.to_string(), v.to_string());
        }
        return Ok(env);
    }

    let is_known_nw = matches!(
        profile_name,
        "newworld-product-base"
            | "newworld-product"
            | "newworld-native-product"
            | "newworld-native-product-v0224"
            | "newworld-native-product-v0227"
            | "newworld-native-product-v0228"
            | "newworld-legacy-product"
            | "newworld-legacy-product-v0224"
            | "newworld-legacy-product-v0227"
            | "newworld-legacy-product-v0228"
    );
    if !is_known_nw {
        return Err(format!("Unknown product boot profile {profile_name:?}"));
    }

    for &(k, v) in NEWWORLD_PRODUCT_BASE_ENV {
        env.insert(k.to_string(), v.to_string());
    }
    if matches!(
        profile_name,
        "newworld-native-product" | "newworld-native-product-v0228"
    ) {
        // #2670 B4: Apple GMAC enabled on measured v02.28 native product family only.
        env.insert("NS_NW_GMAC".to_string(), "1".to_string());
    }
    Ok(env)
}

fn check_emulator_executable(emulator: &Path) -> Result<(), String> {
    let meta = std::fs::metadata(emulator).map_err(|e| {
        format!(
            "Emulator binary is missing at {}: {e}",
            emulator.display()
        )
    })?;
    if !meta.is_file() {
        return Err(format!(
            "Emulator path is not a file: {}",
            emulator.display()
        ));
    }
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        if (meta.permissions().mode() & 0o111) == 0 {
            return Err(format!(
                "Emulator binary is not executable: {}",
                emulator.display()
            ));
        }
    }
    Ok(())
}

fn stale_driver_refusal_payload(role: &str, path: &Path) -> String {
    let quoted = path.to_string_lossy();
    let facts = serde_json::json!({
        "code": "stale-ata-driver",
        "path": quoted,
        "recovery": format!("Refresh '{quoted}' in Mac Settings"),
        "role": role,
    });
    format!(
        "unusable launch storage: {role} disk carries a stale SheepStation-generated ATA driver: {quoted}\nsheep-refusal: {facts}"
    )
}

fn check_driver_for_role(
    role: &str,
    path: &Path,
    restoring: bool,
) -> Result<bool, String> {
    let (state, digest) = media_ops::generated_driver_identity(path)?;
    if state == "stale" {
        if let Some(hash) = digest.as_deref() {
            if media_ops::overlay_eligible(path, hash) {
                return Ok(true);
            }
        }
        if restoring {
            return Ok(false);
        }
        return Err(stale_driver_refusal_payload(role, path));
    }
    Ok(false)
}

fn require_writable_aligned_disk(path: &Path, role: &str) -> Result<(), String> {
    let meta = std::fs::metadata(path)
        .map_err(|e| format!("cannot stat {role} '{}': {e}", path.display()))?;
    if !meta.is_file() {
        return Err(format!("{role} is not a regular file: {}", path.display()));
    }
    let size = meta.len();
    if size == 0 || !size.is_multiple_of(512) {
        return Err(format!(
            "{role} must be a non-empty multiple of 512 bytes: {}",
            path.display()
        ));
    }
    std::fs::OpenOptions::new()
        .read(true)
        .write(true)
        .open(path)
        .map_err(|e| format!("{role} is not writable: {} ({e})", path.display()))?;
    Ok(())
}

#[derive(Debug, Default)]
pub struct NativePreflightOutcome {
    pub needs_driver_overlay: bool,
}

/// Native Rust replacement for `sheep preflight --profile ...` (NewWorld native separate & combined).
pub fn preflight_native_newworld(
    emulator: &Path,
    optical: Option<&str>,
    target: Option<&str>,
    system: Option<&str>,
    exchange: Option<&str>,
    disc_insert: bool,
    import_source: Option<&str>,
    env_vars: Option<&HashMap<String, String>>,
) -> Result<NativePreflightOutcome, String> {
    check_emulator_executable(emulator)?;
    let restoring = env_vars
        .and_then(|v| v.get("NS_RESTORE_SNAPSHOT"))
        .map(|v| v.trim())
        .is_some_and(|v| !v.is_empty() && Path::new(v).exists());

    if let Some(src) = import_source {
        if system.is_some() || target.is_some() || exchange.is_some() || optical.is_some() {
            return Err("--import-source cannot be combined with launch storage".into());
        }
        let p = Path::new(src);
        let meta = std::fs::metadata(p)
            .map_err(|e| format!("cannot read import source '{}': {e}", p.display()))?;
        if !meta.is_file() || meta.len() == 0 || !meta.len().is_multiple_of(512) {
            return Err(format!(
                "import source must be a non-empty sector-aligned regular file: {}",
                p.display()
            ));
        }
        std::fs::File::open(p)
            .map_err(|e| format!("cannot read import source '{}': {e}", p.display()))?;
        let info = media_ops::inspect_media(p)?;
        if !info.ata_ready() {
            return Err(format!(
                "import source is {}, not an ATA hard disk: {} has no Apple_Driver_ATA partition",
                info.kind,
                info.path.display()
            ));
        }
        if info.partition_locked != Some(false) {
            return Err(format!(
                "import source must have an unlocked ATA/APM system partition: {}",
                info.path.display()
            ));
        }
        hfs_classic::validate_image_bounds(p)?;
        let _ = check_driver_for_role("import-source", p, false)?;
        return Ok(NativePreflightOutcome::default());
    }

    if disc_insert && (system.is_none() || optical.is_none() || exchange.is_some()) {
        return Err("--disc-insert requires --system and --optical, and nothing else".into());
    }
    if target.is_some() && system.is_some() {
        return Err("target and system disks cannot both be attached".into());
    }
    if target.is_some() && exchange.is_some() {
        return Err("target and exchange disks cannot both be attached".into());
    }
    if exchange.is_some() && system.is_none() {
        return Err("exchange disk requires a system disk".into());
    }
    if optical.is_some() && exchange.is_some() {
        return Err("optical media and exchange disk cannot both occupy ATA device 1".into());
    }

    let mut overlay = false;
    if let Some(opt) = optical {
        let p = Path::new(opt);
        let info = media_ops::inspect_media(p)?;
        if !(info.is_cd() || info.is_data_volume()) {
            return Err(format!(
                "optical image is {}, not CD/APM or data media: {}",
                info.kind,
                info.path.display()
            ));
        }
        let meta = std::fs::metadata(&info.path)
            .map_err(|e| format!("cannot stat optical image '{}': {e}", info.path.display()))?;
        if meta.len() == 0 || !meta.len().is_multiple_of(512) {
            return Err(format!(
                "optical image must be a non-empty multiple of 512 bytes: {}",
                info.path.display()
            ));
        }
        // Only a Mac with no system disk starts from this disc. For an installed Mac it is
        // whatever was left in the drive, often a data disc made by Insert Folder, and
        // refusing that would stop the Mac from starting at all.
        if system.is_none() && !info.is_bootable() {
            return Err(format!(
                "{} is not bootable optical installer media",
                info.path.display()
            ));
        }
    }
    if let Some(tgt) = target {
        let p = Path::new(tgt);
        require_writable_aligned_disk(p, "target disk")?;
        if let Ok(info) = media_ops::inspect_media(p) {
            if info.partition_locked == Some(true) {
                return Err(format!("target disk is locked: {}", p.display()));
            }
            if info.ata_ready() {
                overlay |= check_driver_for_role("target", p, restoring)?;
            }
        }
    }
    if let Some(sys) = system {
        let p = Path::new(sys);
        require_writable_aligned_disk(p, "system disk")?;
        let info = media_ops::inspect_media(p)?;
        if !info.ata_ready() {
            return Err(format!(
                "system disk is {}, not an ATA hard disk: {} has no Apple_Driver_ATA partition",
                info.kind,
                info.path.display()
            ));
        }
        if !info.is_bootable() {
            return Err(format!("system disk is not bootable: {}", info.path.display()));
        }
        hfs_classic::validate_image_bounds(p)?;
        if !disc_insert {
            overlay |= check_driver_for_role("system", p, restoring)?;
        }
    }
    if let Some(ex) = exchange {
        let p = Path::new(ex);
        require_writable_aligned_disk(p, "exchange disk")?;
        let info = media_ops::inspect_media(p)?;
        if !info.exchange_ready() || info.partition_locked != Some(false) {
            return Err(format!(
                "exchange disk must be a writable ATA/APM HFS volume: {}",
                info.path.display()
            ));
        }
        overlay |= check_driver_for_role("exchange", p, restoring)?;
    }

    Ok(NativePreflightOutcome {
        needs_driver_overlay: overlay,
    })
}

pub fn preflight_newworld_media(emulator: &Path, media: &str) -> Result<NativePreflightOutcome, String> {
    preflight_newworld_install(emulator, media, None)
}

pub fn preflight_newworld_install(
    emulator: &Path,
    media: &str,
    blank_target: Option<u32>,
) -> Result<NativePreflightOutcome, String> {
    check_emulator_executable(emulator)?;
    let p = Path::new(media);
    let info = media_ops::inspect_media(p)?;
    if !info.is_bootable() {
        return Err(format!(
            "{} is not bootable media: {}; use optical insertion for a data volume",
            info.kind,
            info.path.display()
        ));
    }
    hfs_classic::validate_install_bounds(p, blank_target)?;
    let overlay = if info.profile_ready() {
        check_driver_for_role("media", p, false)?
    } else {
        false
    };
    Ok(NativePreflightOutcome {
        needs_driver_overlay: overlay,
    })
}

pub fn preflight_newclassic(emulator: &Path, system: &str) -> Result<(), String> {
    check_emulator_executable(emulator)?;
    let p = Path::new(system);
    let info = media_ops::inspect_media(p)?;
    if !info.is_bootable() {
        return Err(format!(
            "system disk is not bootable for New Classic: {}",
            info.path.display()
        ));
    }
    hfs_classic::validate_image_bounds(p)?;
    Ok(())
}

/// Build a direct `Command` launching `SheepShaver` with NewWorld/NewClassic profile
/// settings, media env vars, direct FD custody, and zero intermediate shell wrappers.
#[allow(clippy::too_many_arguments)]
pub fn build_direct_managed_command(
    console_owner_pid: u32,
    emulator: &Path,
    profile_name: &str,
    vm_dir: &Path,
    ata_image: Option<&str>,
    ata_slave_image: Option<&str>,
    ata_slave_removable: bool,
    optical_image: Option<&str>,
    ofci_bootpath: Option<&str>,
    enable_atapi_slot: bool,
    needs_driver_overlay: bool,
    transport: vm::ConsoleTransport,
    window_title: &str,
    env_vars: Option<&HashMap<String, String>>,
    boot_flock: Option<&BootFlockLease>,
) -> Result<Command, String> {
    let mut cmd = Command::new(emulator);
    let prefs_path = vm_dir.join("prefs");
    cmd.arg("--config").arg(&prefs_path).current_dir(vm_dir);

    let mut merged = profile_env_map(profile_name)?;
    merged.insert("HARNESS_DIAGNOSTICS".into(), "0".into());
    merged.insert("HOME".into(), vm_dir.to_string_lossy().into_owned());
    merged.insert(
        "NS_RPC_DISCOVERY_FILE".into(),
        vm_dir.join("rpc_socket").to_string_lossy().into_owned(),
    );
    let logs_dir = vm_dir.join("logs");
    let _ = std::fs::create_dir_all(&logs_dir);
    merged.insert(
        "NS_JIT_RING_DUMP_PATH".into(),
        logs_dir.join("jit_ring.log").to_string_lossy().into_owned(),
    );
    let caller_no_token = env_vars
        .and_then(|v| v.get(boot_admission::UNLOCKED_BOOT_ENV.0))
        .map(String::as_str);
    let process_no_token = std::env::var(boot_admission::UNLOCKED_BOOT_ENV.0).ok();
    let pooled_requested = caller_no_token == Some("0")
        || (caller_no_token.is_none() && process_no_token.as_deref() == Some("0"))
        || boot_flock.is_some_and(|b| !b.uncapped);
    merged.insert(
        boot_admission::UNLOCKED_BOOT_ENV.0.into(),
        if pooled_requested {
            "0".into()
        } else {
            boot_admission::UNLOCKED_BOOT_ENV.1.into()
        },
    );

    if let Some(ata) = ata_image {
        merged.insert("NS_M18_ATA_IMAGE".into(), ata.to_string());
    }
    if let Some(slave) = ata_slave_image {
        merged.insert("NS_M18_ATA_SLAVE_IMAGE".into(), slave.to_string());
        if ata_slave_removable {
            merged.insert("NS_M18_ATA_SLAVE_REMOVABLE".into(), "1".into());
        }
        // IDE device 1 is occupied by the ATA slave (installer target or Exchange disk), so
        // the ATAPI CD-ROM must stay on device 0 (`atapi-disk@0`); placing both on device 1
        // hides the target/exchange disk from Mac OS. Clear any inherited profile value too.
        merged.remove("NS_M18_ATAPI_DEVICE");
    } else if (ata_image.is_some()
        && (profile_name != "newclassic-product-v0228" || optical_image.is_some()))
        || enable_atapi_slot
    {
        // With no ATA slave on device 1, place the ATAPI drive (attached CD or empty slot)
        // on device 1 when device 0 holds an ATA disk or the legacy launcher requests it;
        // when `ata_image` is None (optical-only boot), ATAPI remains on device 0.
        merged.insert("NS_M18_ATAPI_DEVICE".into(), "1".into());
    } else if optical_image.is_some() {
        merged.remove("NS_M18_ATAPI_DEVICE");
    }
    if let Some(opt) = optical_image {
        merged.insert("NS_M18_ATAPI_IMAGE".into(), opt.to_string());
        if ata_image.is_none()
            && ofci_bootpath.is_none()
            && !enable_atapi_slot
            && std::env::var("NS_SHEEP_OPTICAL_BOOTPATH").as_deref() != Ok("0")
        {
            if let Ok(info) = media_ops::inspect_media(Path::new(opt)) {
                if info.is_cd() && info.blessed_dir != 0 {
                    if let Some(idx) = info.partition_index {
                        merged.insert(
                            "NS_M18_OFCI_BOOTPATH".into(),
                            format!("/pci/mac-io/ata-3/atapi-disk@0:{idx}"),
                        );
                    }
                }
            }
        }
    }
    if let Some(bp) = ofci_bootpath {
        merged.insert("NS_M18_OFCI_BOOTPATH".into(), bp.to_string());
    }
    if needs_driver_overlay {
        merged.insert("NS_ATA_DRIVER_OVERLAY".into(), "1".into());
    }
    if merged
        .get("NS_M18_DISK_SERVE")
        .is_some_and(|v| !v.is_empty() && v != "0")
        && !merged.contains_key("NS_M18_DISK_ISO")
    {
        if let Some(disk_serve) = ata_image.or(optical_image) {
            merged.insert("NS_M18_DISK_ISO".into(), disk_serve.to_string());
        }
    }

    match transport {
        vm::ConsoleTransport::Sdl3 => {
            merged.insert("NS_CONSOLE_MANAGED".into(), "1".into());
            merged.insert(
                "NS_CONSOLE_OWNER_PID".into(),
                console_owner_pid.to_string(),
            );
            merged.insert("NS_SDL_HIDE_WINDOW".into(), "0".into());
            if !window_title.is_empty() {
                merged.insert("NS_WINDOW_TITLE".into(), window_title.to_string());
            }
        }
    }

    let mut explicit_empty_keys = Vec::new();
    if let Some(vars) = env_vars {
        for (k, v) in vars {
            if v.is_empty() {
                merged.remove(k);
                // Empty NS_WEBVIEW="" and NS_HYBRID*="" are treated as unset by the
                // C++ parsers; forwarding them via cmd.env(..., "") would shadow
                // ambient overrides such as NS_WEBVIEW=0, NS_HYBRID=0, or NS_HYBRID_KILL_SWITCH=1.
                if !matches!(
                    k.as_str(),
                    "NS_WEBVIEW"
                        | "NS_HYBRID"
                        | "NS_HYBRID_APPROVAL_STORE"
                        | "NS_HYBRID_KILL_SWITCH"
                ) {
                    explicit_empty_keys.push(k.clone());
                }
            } else {
                merged.insert(k.clone(), v.clone());
            }
        }
    }

    for (k, v) in merged {
        cmd.env(k, v);
    }
    for k in explicit_empty_keys {
        cmd.env(k, "");
    }
    cmd.env_remove("NS_E2E_ALLOW_STALE_ATA_DRIVER");

    if let Some(flock) = boot_flock {
        flock.inherit_for_command(&mut cmd)?;
    }
    Ok(cmd)
}

/// Prepare a disposable writable copy/wrap for legacy `--media` boots inside `vm_dir`.
pub fn prepare_disposable_legacy_media(media: &str, vm_dir: &Path) -> Result<PathBuf, String> {
    let logs_dir = vm_dir.join("logs");
    std::fs::create_dir_all(&logs_dir).map_err(|e| e.to_string())?;
    let dest = logs_dir.join("disposable-media.dsk");
    let _ = std::fs::remove_file(&dest);
    media_ops::clone_or_wrap_for_boot(Path::new(media), &dest, false)?;
    Ok(dest)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn product_profile_env_maps_preserve_gmac_and_newclassic_contracts() {
        let nw922 = profile_env_map("newworld-native-product-v0228").unwrap();
        assert_eq!(nw922.get("NS_NW_GMAC").map(String::as_str), Some("1"));
        assert_eq!(nw922.get("NS_M18_DEV_ATI").map(String::as_str), Some("1"));

        let nw921 = profile_env_map("newworld-native-product-v0224").unwrap();
        assert!(!nw921.contains_key("NS_NW_GMAC"));

        let nc = profile_env_map("newclassic-product-v0228").unwrap();
        assert_eq!(nc.get("NS_II_BOOT_DISK_HLE").map(String::as_str), Some("1"));
        assert_eq!(nc.get("NS_PK_DISK_RW").map(String::as_str), Some("1"));
        assert!(!nc.contains_key("NS_M18_TRAMPOLINE"));
    }

    #[test]
    fn ethernet_pci_pef_discovery_precedence() {
        let root = std::env::temp_dir().join(format!("ss-pef-prec-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        let exe = root.join("App/Contents/MacOS/SheepStation");
        let bundled = root.join("App/Contents/Resources/ether-ndrv/ethernet-pci.pef");
        let checkout = root.join("checkout/ether-ndrv/ethernet-pci.pef");
        std::fs::create_dir_all(exe.parent().unwrap()).unwrap();
        std::fs::create_dir_all(bundled.parent().unwrap()).unwrap();
        std::fs::create_dir_all(checkout.parent().unwrap()).unwrap();
        std::fs::write(&bundled, b"bundled").unwrap();
        std::fs::write(&checkout, b"checkout").unwrap();

        assert_eq!(
            find_ethernet_pci_pef_in(Some(exe.clone()), None, Some(checkout.clone()))
                .and_then(|p| std::fs::canonicalize(p).ok()),
            std::fs::canonicalize(&bundled).ok()
        );
        std::fs::remove_file(&bundled).unwrap();
        assert_eq!(
            find_ethernet_pci_pef_in(Some(exe), None, Some(checkout.clone()))
                .and_then(|p| std::fs::canonicalize(p).ok()),
            std::fs::canonicalize(&checkout).ok()
        );
        let _ = std::fs::remove_dir_all(&root);
    }

    #[test]
    fn pooled_no_token_zero_is_preserved_in_direct_command() {
        let dir = std::env::temp_dir().join(format!("ss-notok-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let vars = HashMap::from([("NS_SHEEP_BOOT_NO_TOKEN".to_string(), "0".to_string())]);
        let cmd = build_direct_managed_command(
            std::process::id(),
            Path::new("/bin/SheepShaver"),
            "newworld-native-product-v0228",
            &dir,
            Some("/tmp/sys.dsk"),
            None,
            false,
            None,
            None,
            false,
            false,
            vm::ConsoleTransport::Sdl3,
            "Test",
            Some(&vars),
            None,
        )
        .unwrap();
        assert!(cmd.get_envs().any(|(k, v)| {
            k == "NS_SHEEP_BOOT_NO_TOKEN" && v == Some(std::ffi::OsStr::new("0"))
        }));
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn preflight_rejects_bare_hfs_system_and_nonbootable_optical_without_disc_insert() {
        let dir = std::env::temp_dir().join(format!("ss-pf-parity-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let emu = dir.join("SheepShaver");
        std::fs::write(&emu, "#!/bin/sh\nexit 0\n").unwrap();
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            std::fs::set_permissions(&emu, std::fs::Permissions::from_mode(0o755)).unwrap();
        }
        let bare = dir.join("bare.dsk");
        let mut bytes = vec![0u8; 24 * 512];
        bytes[..2].copy_from_slice(&0x4c4bu16.to_be_bytes());
        bytes[1024..1026].copy_from_slice(b"BD");
        bytes[1024 + 18..1024 + 20].copy_from_slice(&16u16.to_be_bytes());
        bytes[1024 + 20..1024 + 24].copy_from_slice(&512u32.to_be_bytes());
        bytes[1024 + 28..1024 + 30].copy_from_slice(&4u16.to_be_bytes());
        bytes[1024 + 0x24] = 4;
        bytes[1024 + 0x25..1024 + 0x29].copy_from_slice(b"Test");
        bytes[1024 + 92..1024 + 96].copy_from_slice(&2u32.to_be_bytes());
        std::fs::write(&bare, &bytes).unwrap();

        // Bare HFS must not pass as --system even with disc_insert=true.
        assert!(preflight_native_newworld(
            &emu,
            None,
            None,
            Some(bare.to_str().unwrap()),
            None,
            false,
            None,
            None,
        )
        .is_err());

        // Data-only APM CD must pass with disc_insert=true, but fail fresh-install optical (disc_insert=false).
        let mut bare_data = bytes.clone();
        bare_data[..2].fill(0);
        let bare_data_path = dir.join("bare-data.hfs");
        let data_cd = dir.join("data.iso");
        std::fs::write(&bare_data_path, &bare_data).unwrap();
        crate::media_ops::wrap_media(&bare_data_path, &data_cd, false, true).unwrap();
        assert!(preflight_native_newworld(
            &emu,
            Some(data_cd.to_str().unwrap()),
            None,
            None,
            None,
            false,
            None,
            None,
        )
        .is_err());

        // The same data CD left in the drive of an installed Mac must not stop it starting:
        // the Mac boots its system disk, and Insert Folder discs are never bootable.
        let system = dir.join("system.dsk");
        crate::media_ops::wrap_media(&bare, &system, true, true).unwrap();
        let left_in_drive = preflight_native_newworld(
            &emu,
            Some(data_cd.to_str().unwrap()),
            None,
            Some(system.to_str().unwrap()),
            None,
            false,
            None,
            None,
        );
        assert!(left_in_drive.is_ok(), "{left_in_drive:?}");

        let _ = std::fs::remove_dir_all(&dir);
    }

    fn write_minimal_bootable_cd(path: &Path) {
        let mut bytes = vec![0u8; 32 * 512];
        // Block 0: Apple DDM signature.
        bytes[..2].copy_from_slice(&0x4552u16.to_be_bytes());
        // Helper to write an APM entry at 1-based block `idx`.
        let write_apm = |buf: &mut [u8],
                         idx: usize,
                         map_cnt: u32,
                         start: u32,
                         count: u32,
                         name: &[u8],
                         ptype: &[u8],
                         status: u32| {
            let off = idx * 512;
            buf[off..off + 2].copy_from_slice(&0x504du16.to_be_bytes());
            buf[off + 4..off + 8].copy_from_slice(&map_cnt.to_be_bytes());
            buf[off + 8..off + 12].copy_from_slice(&start.to_be_bytes());
            buf[off + 12..off + 16].copy_from_slice(&count.to_be_bytes());
            buf[off + 16..off + 16 + name.len()].copy_from_slice(name);
            buf[off + 48..off + 48 + ptype.len()].copy_from_slice(ptype);
            buf[off + 88..off + 92].copy_from_slice(&status.to_be_bytes());
        };
        write_apm(&mut bytes, 1, 3, 1, 3, b"Apple", b"Apple_partition_map", 0x33);
        write_apm(&mut bytes, 2, 3, 4, 4, b"CDDriver", b"Apple_Driver_ATAPI", 0x33);
        write_apm(&mut bytes, 3, 3, 8, 24, b"MacOS922", b"Apple_HFS", 0x33);

        let hfs_off = 8 * 512;
        bytes[hfs_off..hfs_off + 2].copy_from_slice(&0x4c4bu16.to_be_bytes());
        let mdb_off = 10 * 512;
        bytes[mdb_off..mdb_off + 2].copy_from_slice(b"BD");
        bytes[mdb_off + 0x24] = 8;
        bytes[mdb_off + 0x25..mdb_off + 0x2d].copy_from_slice(b"MacOS922");
        bytes[mdb_off + 0x5c..mdb_off + 0x60].copy_from_slice(&2u32.to_be_bytes());
        std::fs::write(path, &bytes).unwrap();
    }

    #[test]
    fn installer_launch_keeps_atapi_on_device0_and_installed_optical_uses_device1() {
        let dir = std::env::temp_dir().join(format!("ss-atapi-topo-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let iso = dir.join("install.iso");
        write_minimal_bootable_cd(&iso);
        let iso_str = iso.to_str().unwrap();

        let env_map = |cmd: &Command| -> HashMap<String, Option<String>> {
            cmd.get_envs()
                .map(|(k, v)| {
                    (
                        k.to_string_lossy().into_owned(),
                        v.map(|val| val.to_string_lossy().into_owned()),
                    )
                })
                .collect()
        };

        // Installer launch: optical on device 0 (atapi-disk@0), target disk on device 1 (slave).
        // NS_M18_ATAPI_DEVICE must NOT be set, otherwise ATAPI collides with the target on slot 1.
        let installer = build_direct_managed_command(
            std::process::id(),
            Path::new("/bin/SheepShaver"),
            "newworld-native-product-v0228",
            &dir,
            None,
            Some("/tmp/target.dsk"),
            false,
            Some(iso_str),
            None,
            false,
            false,
            vm::ConsoleTransport::Sdl3,
            "Installer",
            None,
            None,
        )
        .unwrap();
        let installer_envs = env_map(&installer);
        assert_eq!(
            installer_envs.get("NS_M18_ATA_SLAVE_IMAGE").and_then(|v| v.as_deref()),
            Some("/tmp/target.dsk")
        );
        assert_eq!(
            installer_envs.get("NS_M18_ATAPI_IMAGE").and_then(|v| v.as_deref()),
            Some(iso_str)
        );
        assert_eq!(
            installer_envs.get("NS_M18_OFCI_BOOTPATH").and_then(|v| v.as_deref()),
            Some("/pci/mac-io/ata-3/atapi-disk@0:3")
        );
        assert_eq!(installer_envs.get("NS_M18_ATAPI_DEVICE"), None);

        // Installed + optical launch: system disk on device 0, optical CD on device 1.
        let installed = build_direct_managed_command(
            std::process::id(),
            Path::new("/bin/SheepShaver"),
            "newworld-native-product-v0228",
            &dir,
            Some("/tmp/system.dsk"),
            None,
            false,
            Some(iso_str),
            None,
            false,
            false,
            vm::ConsoleTransport::Sdl3,
            "Installed",
            None,
            None,
        )
        .unwrap();
        let installed_envs = env_map(&installed);
        assert_eq!(
            installed_envs.get("NS_M18_ATA_IMAGE").and_then(|v| v.as_deref()),
            Some("/tmp/system.dsk")
        );
        assert_eq!(
            installed_envs.get("NS_M18_ATAPI_IMAGE").and_then(|v| v.as_deref()),
            Some(iso_str)
        );
        assert_eq!(
            installed_envs.get("NS_M18_ATAPI_DEVICE").and_then(|v| v.as_deref()),
            Some("1")
        );

        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn explicit_empty_webview_profile_is_forwarded_while_empty_ns_webview_is_not() {
        let dir = std::env::temp_dir().join(format!("ss-wv-empty-env-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();

        let vars = HashMap::from([
            ("NS_WEBVIEW_PROFILE_ID".to_string(), String::new()),
            ("NS_WEBVIEW".to_string(), String::new()),
            ("NS_HYBRID".to_string(), String::new()),
            ("NS_HYBRID_APPROVAL_STORE".to_string(), String::new()),
            ("NS_HYBRID_KILL_SWITCH".to_string(), String::new()),
        ]);
        let cmd = build_direct_managed_command(
            std::process::id(),
            Path::new("/bin/SheepShaver"),
            "newworld-native-product-v0228",
            &dir,
            Some("/tmp/system.dsk"),
            None,
            false,
            None,
            None,
            false,
            false,
            vm::ConsoleTransport::Sdl3,
            "WebViewEnvTest",
            Some(&vars),
            None,
        )
        .unwrap();
        let envs: HashMap<String, Option<String>> = cmd
            .get_envs()
            .map(|(k, v)| {
                (
                    k.to_string_lossy().into_owned(),
                    v.map(|val| val.to_string_lossy().into_owned()),
                )
            })
            .collect();
        assert_eq!(
            envs.get("NS_WEBVIEW_PROFILE_ID").and_then(|v| v.as_deref()),
            Some("")
        );
        assert_eq!(envs.get("NS_WEBVIEW"), None);
        assert_eq!(envs.get("NS_HYBRID"), None);
        assert_eq!(envs.get("NS_HYBRID_APPROVAL_STORE"), None);
        assert_eq!(envs.get("NS_HYBRID_KILL_SWITCH"), None);

        let _ = std::fs::remove_dir_all(&dir);
    }
}
