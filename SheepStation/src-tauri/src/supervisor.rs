#![allow(unused_imports, dead_code)]
use crate::acceptance_cli::*;
use crate::boot_admission::LaunchQueueState;
use crate::commands::{
    lifecycle::*, menus::*, optical::*, rpc::*, snapshots::*, staging::*, volumes::*,
};
use crate::error::{
    CommandError, CommandErrorCode, LaunchError, RpcOpError, SnapshotOpError, StagingOpError,
    VolumeOpError,
};
use crate::vm::{CreateVmRequest, VmProfile};
use crate::PROJECT_REPO_URL;
use crate::{
    acknowledgements, app_updater, boot_admission, bug_report, console_frame, dock_emblem,
    emulator_locator, engine_identity, full_state, guest_services, guest_settings, guest_tools,
    mac_pointer, machine_capability, machine_type, manifest_store, media_devices, media_health, media_ops,
    native_launcher, native_target, newclassic_snapshot, ns_flock, nvram_cli, nvram_ownership,
    nvram_reset, package_install, prefs, printer, ram_policy, rpc_client, sheeppkg_v2, sheepvm_import, shutdown_watch,
    snapshot_state, snapshots, software_update, system_architecture, unclassic, unclassic_mac, unclassic_runtime,
    vde_setup, vm, volumes,
};
use std::collections::{HashMap, HashSet};
use std::io::{BufRead, BufReader, Read};
use std::path::Path;
use std::process::{Child, Command, Stdio};
use std::sync::{
    atomic::{AtomicBool, AtomicU64, Ordering},
    Arc, Condvar, Mutex,
};
use tauri::{Emitter, Manager, State};

pub(crate) const NEWWORLD_PRODUCT_PROFILE: &str = "newworld-product";
pub(crate) const NEWWORLD_NATIVE_PRODUCT_PROFILE: &str = "newworld-native-product";
pub(crate) const ATI_GRAPHICS_ENV: &[&str] = &[
    "NS_M18_DEV_ATI",
    "NS_M18_ATI_APERTURES",
    "NS_M18_ATI_AGP_TOPOLOGY",
    "NS_M18_ATI_PM4_2D",
];
pub(crate) const ATI_PM4_TRACE_ENV: &str = "NS_M18_ATI_PM4_TRACE";
pub(crate) const RAGE128PS_IDENTITY_ENV: &str = "NS_EXPERIMENTAL_ATI_RAGE128PS_IDENTITY";
pub(crate) const RAGE128PS_FINDER_HOSTDATA_ENV: &str = "NS_M18_RAGE128PS_FINDER_HOSTDATA";
pub(crate) const RAGE128PS_NDRV_ENV: &str = "NS_EXPERIMENTAL_ATI_RAGE128PS_NDRV";
pub(crate) const RAGE128PS_LOWER_UPLOAD_ENV: &str = "NS_M18_RAGE128PS_LOWER_UPLOAD";
pub(crate) const RAGE128PS_LARGE_UPLOAD_ENV: &str = "NS_M18_RAGE128PS_LARGE_UPLOAD";
pub(crate) const RAGE128PS_GEOM_STAGES_ENV: &str = "NS_M18_RAGE128PS_GEOM_STAGES";
pub(crate) const RAGE128PS_HOST_3D_BACKEND_ENV: &str = "NS_M18_RAGE128PS_3D_BACKEND";
pub(crate) const RAGE128PS_HOST_3D_DEFER_ENV: &str = "NS_M18_RAGE128PS_3D_DEFER";
pub(crate) const R100_IDENTITY_ENV: &str = "NS_EXPERIMENTAL_ATI_R100_IDENTITY";
pub(crate) const R100_NDRV_ENV: &str = "NS_EXPERIMENTAL_ATI_R100_NDRV";
pub(crate) const SHEEPSTATION_DISPLAY_ENV: &str = "NS_SHEEPSTATION_DISPLAY";
pub(crate) const SHEEPSTATION_DISPLAY_ACCEL_ENV: &str = "NS_SHEEPSTATION_DISPLAY_ACCEL";
pub(crate) fn set_child_session_env(
    cmd: &mut Command,
    resolved: Option<&HashMap<String, String>>,
) {
    // Managed commands already carry the saved adapter. Scrubbing it unconditionally
    // boots a different device and leaves the snapshot incompatible with its own VM.
    // Dropping the explicit snapshot path silently turns Resume into a cold boot.
    // None of these settings may fall back to the login shell.
    for key in [
        SHEEPSTATION_DISPLAY_ENV,
        SHEEPSTATION_DISPLAY_ACCEL_ENV,
        machine_capability::ENV_KEY,
        "NS_OS93_STARTUP",
        "NS_RESTORE_SNAPSHOT",
    ] {
        if let Some(value) = resolved.and_then(|vars| vars.get(key)) {
            cmd.env(key, value);
        } else {
            cmd.env_remove(key);
        }
    }
}

pub(crate) fn apply_newworld_graphics_env(
    adapter: vm::GraphicsAdapter,
    developer_tools: bool,
    env_vars: &mut HashMap<String, String>,
) -> Result<(), String> {
    // Preserve caller-supplied experimental inputs only before scrubbing stale adapter state.
    // R100 must fail explicitly, not boot a Rage 128 while the product still labels it R100.
    let r100_ndrv = env_vars.get(R100_NDRV_ENV).cloned();
    let dev_accel = env_vars.get(SHEEPSTATION_DISPLAY_ACCEL_ENV).cloned();
    // The saved product choice owns the complete device and 2D command path verified by the ATI
    // gate. Removing every flag when disabled prevents a stale debug overlay from making the UI
    // say "compatible" while booting a partial ATI machine that the gate never exercised.
    for key in ATI_GRAPHICS_ENV {
        env_vars.remove(*key);
    }
    // PM4 execution already binds the parser it needs. The separate TRACE flag
    // is a read-only investigation observer and must not hitchhike on a normal
    // adapter choice; focused gates can still add it after product resolution.
    env_vars.remove(ATI_PM4_TRACE_ENV);
    env_vars.remove(RAGE128PS_IDENTITY_ENV);
    env_vars.remove(RAGE128PS_FINDER_HOSTDATA_ENV);
    // Product launches use guest-installed ATI software. The host NDRV and geometry ledger are
    // oracle-only inputs; scrubbing them prevents a stale diagnostic from changing a normal run.
    env_vars.remove(RAGE128PS_NDRV_ENV);
    env_vars.remove(RAGE128PS_LOWER_UPLOAD_ENV);
    env_vars.remove(RAGE128PS_LARGE_UPLOAD_ENV);
    env_vars.remove(RAGE128PS_GEOM_STAGES_ENV);
    env_vars.remove(R100_IDENTITY_ENV);
    env_vars.remove(R100_NDRV_ENV);
    env_vars.remove(SHEEPSTATION_DISPLAY_ENV);
    env_vars.remove(SHEEPSTATION_DISPLAY_ACCEL_ENV);

    match adapter {
        vm::GraphicsAdapter::Default => {
            // Product profiles now default to exact Ps. Explicit Default Display
            // must therefore publish 0 overlays; merely removing stale caller
            // values would let the profile default win behind the saved UI choice.
            for key in ATI_GRAPHICS_ENV {
                env_vars.insert((*key).to_string(), "0".to_string());
            }
            env_vars.insert(RAGE128PS_IDENTITY_ENV.to_string(), "0".to_string());
            env_vars.insert(RAGE128PS_FINDER_HOSTDATA_ENV.to_string(), "0".to_string());
            env_vars.insert(R100_IDENTITY_ENV.to_string(), "0".to_string());
        }
        vm::GraphicsAdapter::Sheepstation => {
            for key in ATI_GRAPHICS_ENV {
                env_vars.insert((*key).to_string(), "0".to_string());
            }
            env_vars.insert(RAGE128PS_IDENTITY_ENV.to_string(), "0".to_string());
            env_vars.insert(RAGE128PS_FINDER_HOSTDATA_ENV.to_string(), "0".to_string());
            env_vars.insert(R100_IDENTITY_ENV.to_string(), "0".to_string());
            env_vars.insert(SHEEPSTATION_DISPLAY_ENV.to_string(), "1".to_string());
            let accel_value = if developer_tools {
                match dev_accel
                    .as_deref()
                    .map(|val| val.trim().to_ascii_lowercase())
                    .as_deref()
                {
                    Some("off" | "0") => "off",
                    Some("probe") => "probe",
                    Some("1" | "true" | "on" | "yes") => "on",
                    _ => "on",
                }
            } else {
                "on"
            };
            env_vars.insert(
                SHEEPSTATION_DISPLAY_ACCEL_ENV.to_string(),
                accel_value.to_string(),
            );
        }
        vm::GraphicsAdapter::Rage128 => {
            for key in ATI_GRAPHICS_ENV {
                env_vars.insert((*key).to_string(), "1".to_string());
            }
            env_vars.insert(RAGE128PS_IDENTITY_ENV.to_string(), "1".to_string());
            env_vars.insert(RAGE128PS_FINDER_HOSTDATA_ENV.to_string(), "1".to_string());
            env_vars.insert(R100_IDENTITY_ENV.to_string(), "0".to_string());
        }
        vm::GraphicsAdapter::R100 => {
            for key in ATI_GRAPHICS_ENV {
                env_vars.insert((*key).to_string(), "1".to_string());
            }
            env_vars.insert(RAGE128PS_IDENTITY_ENV.to_string(), "0".to_string());
            env_vars.insert(RAGE128PS_FINDER_HOSTDATA_ENV.to_string(), "0".to_string());
            env_vars.insert(R100_IDENTITY_ENV.to_string(), "1".to_string());
            let path = r100_ndrv.ok_or_else(|| {
                "Radeon R100 requires an extracted ATY,Rage6ag NDRV. Set NS_EXPERIMENTAL_ATI_R100_NDRV in Diagnostics before launch.".to_string()
            })?;
            if !Path::new(&path).is_file() {
                return Err(format!(
                    "Radeon R100 NDRV was not found at {path}. Set NS_EXPERIMENTAL_ATI_R100_NDRV to an extracted ATY,Rage6ag PEF."
                ));
            }
            env_vars.insert(R100_NDRV_ENV.to_string(), path);
        }
    }
    Ok(())
}
pub(crate) const ETHERNET_ADAPTER_ENV: [&str; 3] = [
    "NS_2853_ETHER_NDRV",
    "NS_2853_GUEST_IMPORTS",
    "NS_2853_PCI_PEF",
];
/// SheepSSL (#3725, #3757): the per-Mac emulator pref, read by `EtherInit` at start-up. The app
/// stores three choices (`vm::apply_sheepssl_choice`): Automatic = no key, so the engine's own
/// default applies; On = `sheepssl on`; Off = `sheepssl off`. The bridge runs only with slirp.
pub(crate) const SHEEPSSL_PREF: &str = vm::SHEEPSSL_PREF;
/// The emulator's environment override for `SHEEPSSL_PREF`. It outranks the pref, so the app
/// scrubs it from every launch: the Mac's own setting is the app's only switch, and an inherited
/// or stale debug value must not make the setting say Off while the bridge runs (or the reverse).
/// Direct and CLI launches keep the variable.
pub(crate) const SHEEPSSL_ENV: &str = "NS_SHEEPSSL";
pub(crate) const SHEEPSSL_NEEDS_NAT: &str = "SheepSSL works only with Internet (NAT) networking.";
pub(crate) const SHEEPSSL_NOT_BUILT: &str =
    "This SheepShaver engine was built without SheepSSL, so the setting would do nothing.";
/// "Simplify modern web pages" (#47): the per-Mac `sheepssl_simplify` pref, stored like
/// `sheepssl` (`vm::apply_sheepssl_simplify_choice`: Automatic = no key). The engine reads it at
/// start-up only while SheepSSL runs.
pub(crate) const SHEEPSSL_SIMPLIFY_PREF: &str = vm::SHEEPSSL_SIMPLIFY_PREF;
/// Its environment override, scrubbed from every app launch for the reason `SHEEPSSL_ENV` is:
/// the Mac's own setting must be the only switch an app-launched Mac obeys.
pub(crate) const SHEEPSSL_SIMPLIFY_ENV: &str = "NS_SHEEPSSL_SIMPLIFY";
pub(crate) const SHEEPSSL_SIMPLIFY_NOT_BUILT: &str =
    "This SheepShaver engine cannot simplify web pages, so the setting would do nothing.";

/// Whether these prefs give the emulator the slirp backend SheepSSL lives in. Mirrors the
/// engine's own decision (`sheepssl::decide_switch`: `nonet` or a non-slirp backend => off), so
/// the app never offers a switch the engine would refuse. It does NOT look at
/// `ethernet_adapter`: GMAC and host-call Ethernet both sit on the same slirp backend.
pub(crate) fn sheepssl_network_allowed(prefs: &prefs::PrefsFile) -> bool {
    prefs.get("ether") == Some("slirp") && prefs.get_bool("nonet") != Some(true)
}

/// SheepSSL capability and Automatic default from the engine this app would launch
/// (`engine_identity.rs`). No engine found, or an unreadable one, counts as absent/off.
pub(crate) fn sheepssl_engine_support() -> engine_identity::SheepSslSupport {
    emulator_locator::locate_detailed()
        .map(|located| engine_identity::scan(&located.path).1)
        .unwrap_or_default()
}

/// Whether the engine this app would launch was built with SheepSSL (`engine_identity.rs`).
/// No engine found, or an unreadable one, counts as no: the setting must not claim to work.
pub(crate) fn sheepssl_engine_built() -> bool {
    sheepssl_engine_support().contract.is_some()
}

/// Whether the engine this app would launch includes the in-process PDF printer (Issue #13).
pub(crate) fn printer_engine_built() -> bool {
    emulator_locator::locate_detailed()
        .map(|located| {
            engine_identity::scan_with_printer(&located.path)
                .2
                .is_some()
        })
        .unwrap_or(false)
}

/// Refuse an explicit On where it would silently do nothing. Automatic and Off are always
/// accepted: Off must stay reachable (an e2e lane pins it, and a saved On must be clearable after
/// a Mac leaves Internet (NAT)), and Automatic only defers to the engine, which applies the same
/// NAT and build conditions itself at start-up.
pub(crate) fn check_sheepssl_enable(
    value: &str,
    prefs: &prefs::PrefsFile,
    engine_built: impl FnOnce() -> bool,
) -> Result<(), String> {
    if value != "on" {
        return Ok(());
    }
    if !sheepssl_network_allowed(prefs) {
        return Err(SHEEPSSL_NEEDS_NAT.into());
    }
    if !engine_built() {
        return Err(SHEEPSSL_NOT_BUILT.into());
    }
    Ok(())
}

/// The simplifier's counterpart of `check_sheepssl_enable` (#47). An explicit On is refused
/// where it would do nothing: without Internet (NAT), SheepSSL cannot run, and an engine without
/// the `sheepssl-simplify` capability ignores the pref. It does NOT look at the `sheepssl` choice:
/// a Mac with SheepSSL Off keeps its saved simplifier choice for when SheepSSL is turned back on,
/// exactly as a saved SheepSSL choice survives leaving NAT. Automatic and Off are always accepted.
pub(crate) fn check_sheepssl_simplify_enable(
    value: &str,
    prefs: &prefs::PrefsFile,
    engine_has_simplifier: impl FnOnce() -> bool,
) -> Result<(), String> {
    if value != "on" {
        return Ok(());
    }
    if !sheepssl_network_allowed(prefs) {
        return Err(SHEEPSSL_NEEDS_NAT.into());
    }
    if !engine_has_simplifier() {
        return Err(SHEEPSSL_SIMPLIFY_NOT_BUILT.into());
    }
    Ok(())
}

/// Whether the engine this app would launch reads the `sheepssl_simplify` pref.
pub(crate) fn sheepssl_simplify_engine_built() -> bool {
    sheepssl_engine_support().simplify
}
pub(crate) const ETHERNET_PCI_SHA256: &str =
    "a51e61133ccd21340e2c5bdfe4e487d3b9a4ed31599f790bbda374979be9788d";

pub(crate) fn host_call_supported(
    profile: &vm::VmProfile,
    family: Option<&str>,
    automatic: bool,
) -> bool {
    profile.is_native_separate_newworld()
        && system_architecture::effective(profile) == system_architecture::COHERENT
        && native_target::NativeTarget::declared(profile.os_target.as_deref())
            == Ok(native_target::NativeTarget::MacOs922)
        && automatic
        && family == Some("v02.28")
}

pub(crate) const HOST_CALL_REFUSAL: &str = "Host-call Ethernet requires a Coherent Mac OS 9.2.2 Mac with separate storage and automatic ROM v02.28. Select Apple GMAC in Networking.";
// The adapter owns these three inputs as a unit. The backend (ether) is independent.
pub(crate) fn apply_ethernet_adapter(
    choice: Option<&str>,
    supported: bool,
    driver_path: Option<&Path>,
    vars: &mut HashMap<String, String>,
) -> Result<(), String> {
    for key in ETHERNET_ADAPTER_ENV {
        vars.remove(key);
    }
    if choice != Some("host-call") {
        return Ok(());
    }
    if !supported {
        return Err(HOST_CALL_REFUSAL.into());
    }
    if vars.get("NS_NW_GMAC").is_some_and(|value| value == "0") {
        return Err("Host-call Ethernet requires the GMAC PCI device. Remove the NS_NW_GMAC override or select Apple GMAC in Networking.".into());
    }
    let driver = driver_path.ok_or_else(|| {
        "Host-call Ethernet driver missing, unreadable, or damaged. Select Apple GMAC in Networking or reinstall SheepStation.".to_string()
    })?;
    // The PCI service and guest wrappers share an ABI. A valid PEF header alone
    // also accepts the older full-driver experiment, which uses different vectors.
    if !driver
        .metadata()
        .is_ok_and(|m| m.is_file() && m.len() == 12964)
        || vm::disk_sha256(driver).as_deref() != Ok(ETHERNET_PCI_SHA256)
    {
        return Err(format!("Host-call Ethernet driver missing, unreadable, or damaged at {}. Select Apple GMAC in Networking or reinstall SheepStation.", driver.display()));
    }
    vars.insert("NS_2853_ETHER_NDRV".into(), "1".into());
    vars.insert("NS_2853_GUEST_IMPORTS".into(), "1".into());
    vars.insert(
        "NS_2853_PCI_PEF".into(),
        driver.to_string_lossy().into_owned(),
    );
    Ok(())
}

pub(crate) fn apply_host_3d_backend_env(
    rage128_enabled: bool,
    backend: Option<&str>,
    env_vars: &mut HashMap<String, String>,
) -> Result<(), String> {
    // The persisted product choice owns this selector. Scrubbing an incoming diagnostic value
    // prevents the Configuration UI from saying Automatic while a stale launch overlay forces CPU.
    env_vars.remove(RAGE128PS_HOST_3D_BACKEND_ENV);
    // Automatic also owns the graduated queue default. A stale diagnostic
    // rollback must not leave the UI claiming automatic acceleration while
    // silently selecting synchronous Metal.
    env_vars.remove(RAGE128PS_HOST_3D_DEFER_ENV);
    if !rage128_enabled {
        return Ok(());
    }
    match backend {
        None | Some("auto") => Ok(()),
        Some("cpu") => {
            env_vars.insert(RAGE128PS_HOST_3D_BACKEND_ENV.to_string(), "cpu".to_string());
            Ok(())
        }
        Some(value) => Err(format!(
            "Invalid host 3D renderer '{value}'; expected 'auto' or 'cpu'."
        )),
    }
}

pub(crate) const ATA_DISK_DMA_ENV: &str = "NS_M18_ATA_DISK_DMA";
pub(crate) const ATAPI_DMA_ENV: &str = "NS_M18_ATAPI_DMA";
pub(crate) fn apply_disk_transfer_mode_env(
    newworld_ata: bool,
    mode: Option<&str>,
    env_vars: &mut HashMap<String, String>,
) -> Result<(), String> {
    // Manifest choice owns both ATA/ATAPI DMA switches so stale overlays cannot diverge
    // from Mac Settings. Old World and New Classic launches scrub both keys cleanly.
    env_vars.remove(ATA_DISK_DMA_ENV);
    env_vars.remove(ATAPI_DMA_ENV);
    if !newworld_ata {
        return Ok(());
    }
    match mode {
        None | Some("auto") => Ok(()),
        Some("dma") => {
            env_vars.insert(ATA_DISK_DMA_ENV.to_string(), "1".to_string());
            env_vars.insert(ATAPI_DMA_ENV.to_string(), "1".to_string());
            Ok(())
        }
        Some("cd-dma") => {
            env_vars.insert(ATA_DISK_DMA_ENV.to_string(), "0".to_string());
            env_vars.insert(ATAPI_DMA_ENV.to_string(), "1".to_string());
            Ok(())
        }
        Some("pio") => {
            env_vars.insert(ATA_DISK_DMA_ENV.to_string(), "0".to_string());
            env_vars.insert(ATAPI_DMA_ENV.to_string(), "0".to_string());
            Ok(())
        }
        Some(value) => Err(format!(
            "Invalid disk transfer mode '{value}'; expected 'auto', 'dma', 'cd-dma', or 'pio'."
        )),
    }
}

pub(crate) const ROM_SELECTION_KEYS: &[&str] = &[
    "NS_SHEEP_ROM_NEWWORLD_921",
    "NS_SHEEP_ROM_NEWWORLD",
    "NS_SHEEP_ROM_NEWWORLD_922",
];

pub(crate) fn selected_product_profile(
    native: bool,
    vars: Option<&HashMap<String, String>>,
) -> Result<&'static str, String> {
    let selected: Vec<_> = ROM_SELECTION_KEYS
        .iter()
        .enumerate()
        .filter(|(_, key)| vars.is_some_and(|v| v.get(**key).is_some_and(|p| !p.is_empty())))
        .collect();
    if selected.len() > 1 {
        return Err("Specify only one NewWorld ROM override.".into());
    }
    // Unselected contracts remain available to old explicit diagnostic helpers;
    // ordinary product launch always resolves one identity before building a command.
    Ok(match (native, selected.first().map(|(index, _)| *index)) {
        (true, Some(0)) => "newworld-native-product-v0224",
        (true, Some(1)) => "newworld-native-product-v0227",
        (true, Some(2)) => "newworld-native-product-v0228",
        (false, Some(0)) => "newworld-legacy-product-v0224",
        (false, Some(1)) => "newworld-legacy-product-v0227",
        (false, Some(2)) => "newworld-legacy-product-v0228",
        (true, _) => NEWWORLD_NATIVE_PRODUCT_PROFILE,
        (false, _) => NEWWORLD_PRODUCT_PROFILE,
    })
}

pub(crate) fn publish_rom_environment(
    command: &mut Command,
    vars: Option<&HashMap<String, String>>,
) {
    // Preflight/slot asset resolution happens before emulator --setenv processing.
    // Both must read the same validated ROM rather than a global registry fallback.
    for key in ROM_SELECTION_KEYS {
        if let Some(path) = vars.and_then(|v| v.get(*key)) {
            command.env(key, path);
        } else {
            command.env_remove(key);
        }
    }
}

/// sheep's override for a stale driver outside the automatic overlay (#70). It is read only
/// from sheep's process environment and is meant for e2e measurements, so every app launch and
/// preflight strips it: a shell export (or a per-Mac env entry relayed as process env to a
/// preflight) must never weaken a user's Mac.
pub(crate) const STALE_DRIVER_ALLOW_ENV: &str = "NS_E2E_ALLOW_STALE_ATA_DRIVER";
pub(crate) fn validate_newworld_env_vars(
    env_vars: Option<&HashMap<String, String>>,
) -> Result<(), String> {
    const LAUNCHER_OWNED: &[&str] = &[
        "HOME",
        "NS_UNCLASSIC_DIR",
        "NS_UNCLASSIC_PAIR",
        "NS_UNCLASSIC_SOCKET",
        "NS_SLOT_BINARY",
        "NS_SLOT_PRESERVE_VNC_PORT",
        "NS_SLOT_BOOTLOG_LINK",
        "NS_SLOT_STREAM_BOOTLOG",
        "NS_SLOT_ROM",
        "NS_SLOT_CDROM",
        "NS_SLOT_MEDIA_CDROM",
        "NS_SLOT_NO_CDROM",
        "NS_M18_ATA_IMAGE",
        "NS_M18_ATA_SLAVE_IMAGE",
        "NS_M18_ATA_SLAVE_REMOVABLE",
        "NS_M18_ATA_SECONDARY_IMAGE",
        "NS_M18_ATAPI_IMAGE",
        "NS_M18_ATAPI_DEVICE",
        "NS_RPC_DISCOVERY_FILE",
        "NS_SILICONSHEEP_CONSOLE",
        "NS_CONSOLE_MANAGED",
        "NS_SDL_HIDE_WINDOW",
        "NS_DOCK_NAME",
        "NS_DOCK_OS",
        "NS_VNC_MACOS_MODIFIERS",
        "NS_CONSOLE_TRANSPORT",
        "NS_CONSOLE_OWNER_PID",
        "NS_M18_ASSET",
        // Owned only in the persistent (installer/target) boot path (#446/#457), but
        // reserved universally to avoid ambiguity with a --setenv passthrough override.
        "NS_M18_OFCI_BOOTPATH",
        // #2681: the native NVRAM switch is the launcher's typed policy, set only for a
        // Mac created with the opt-in. A debug env value could otherwise turn the wire on
        // for a legacy Mac (the engine would refuse for missing options) or select the
        // unqualified erased-genesis diagnostic for a native one.
        "NS_NVRAM_NATIVE_WIRE",
        "NS_NVRAM_NATIVE_WIRE_GENESIS",
        "NS_GUEST_AGENT_ARM",
        "NS_GUEST_AGENT_NONCE",
    ];

    // Keys the launcher computes while building the engine command but that carry no typed
    // argument of their own. A caller value replaces the computed one after the profile's
    // media passed the disk-in-use check, so `NS_M18_DISK_ISO` could point a guest at an
    // image another Mac has open for writing, and the other three redirect or re-enable
    // launcher-controlled diagnostics. Deliberately not listed: the remaining
    // `profile_env_map` keys, which dev and diagnostic launches may still override.
    const LAUNCHER_COMPUTED: &[&str] = &[
        "NS_M18_DISK_ISO",
        "NS_ATA_DRIVER_OVERLAY",
        "NS_JIT_RING_DUMP_PATH",
        "HARNESS_DIAGNOSTICS",
    ];

    if let Some(vars) = env_vars {
        reject_loader_env_vars(vars)?;
        for key in vars.keys() {
            if key.is_empty() || key.contains('=') || key.chars().any(char::is_whitespace) {
                return Err(format!("Invalid environment variable name: '{}'", key));
            }
            if LAUNCHER_COMPUTED.contains(&key.as_str()) {
                return Err(format!(
                    "Environment variable '{}' is owned by the NewWorld launcher",
                    key
                ));
            }
            if key.starts_with("NS_SHEEP_ROM_") && !ROM_SELECTION_KEYS.contains(&key.as_str()) {
                return Err(format!(
                    "Unsupported NewWorld ROM selection variable: {}",
                    key
                ));
            }
            if LAUNCHER_OWNED.contains(&key.as_str()) {
                return Err(format!(
                    "Environment variable '{}' is owned by the NewWorld launcher",
                    key
                ));
            }
        }
    }
    Ok(())
}

/// Refuse caller-supplied variables that change which code the engine process loads or which
/// programs it finds. This backstop also covers trusted launches such as restore and
/// acceptance runs. The webview has a narrower allowlist in commands/launch_env.rs.
pub(crate) fn reject_loader_env_vars(vars: &HashMap<String, String>) -> Result<(), String> {
    for key in vars.keys() {
        let upper = key.to_ascii_uppercase();
        if upper.starts_with("DYLD_") || upper.starts_with("LD_") || upper == "PATH" {
            return Err(format!(
                "Environment variable '{}' cannot be set for a Mac",
                key
            ));
        }
    }
    Ok(())
}

pub(crate) fn scrub_console_transport_env(command: &mut Command) {
    for key in [
        "NS_CONSOLE_OWNER_PID",
        "NS_CONSOLE_MANAGED",
        "NS_SILICONSHEEP_CONSOLE",
        "NS_SDL_HIDE_WINDOW",
        "NS_WINDOW_TITLE",
        "NS_DOCK_NAME",
        "NS_DOCK_OS",
        "NS_CONSOLE_TRANSPORT",
        "NS_GUEST_AGENT_ARM",
        "NS_GUEST_AGENT_NONCE",
        "NS_UI_FOREGROUND_SNAPSHOT",
        "NS_UI_PROCESS_CENSUS",
        "NS_UI_PROCESS_CENSUS_GUEST_FULL",
    ] {
        command.env_remove(key);
    }
}

/// Effective OS label for UI surfaces (SDL3 window title and Dock icon): prefers
/// an installed SheepStation OS upgrade (e.g. `SheepStation OS 9.3 Beta 1`) over
/// `profile.os_version` (which stays `Mac OS 9.2.2` from Gestalt so admission and
/// upgrade baseline checks remain intact).
pub(crate) fn installed_os_label_for_profile(profile: &VmProfile, vm_dir: &Path) -> Option<String> {
    if let Some(ver) = crate::commands::os93::installed_version_in(profile, vm_dir) {
        return Some(format!("SheepStation OS {ver}"));
    }
    profile
        .os_version
        .as_deref()
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .map(str::to_string)
}

pub(crate) fn format_vm_window_title(os_label: Option<&str>, name: &str) -> String {
    if let Some(os) = os_label.map(str::trim).filter(|s| !s.is_empty()) {
        format!("{os} — {name}")
    } else {
        name.to_string()
    }
}

pub(crate) fn vm_window_title_for_profile(
    profile: &VmProfile,
    vm_dir: &Path,
    name_override: Option<&str>,
) -> String {
    let os_label = installed_os_label_for_profile(profile, vm_dir);
    format_vm_window_title(os_label.as_deref(), name_override.unwrap_or(&profile.name))
}

/// Effective OS label for the guest process's macOS Dock icon: prefers an installed
/// SheepStation OS upgrade (e.g. `SheepStation OS 9.3 Beta 1`) over `profile.os_version`
/// (which still reads `Mac OS 9.2.2` from Gestalt under OS 9.3), falling back to the
/// machine target before first boot.
pub(crate) fn dock_os_version_for_profile(profile: &VmProfile, vm_dir: &Path) -> String {
    if let Some(label) = installed_os_label_for_profile(profile, vm_dir) {
        return label;
    }
    if profile.machine_target == "oldworld" {
        "Mac OS 8".to_string()
    } else {
        "Mac OS 9".to_string()
    }
}

pub(crate) fn apply_guest_dock_identity_env(
    profile: &VmProfile,
    vm_dir: &Path,
    transport: vm::ConsoleTransport,
    cmd: &mut Command,
) {
    cmd.env_remove("NS_DOCK_NAME").env_remove("NS_DOCK_OS");
    match transport {
        vm::ConsoleTransport::Sdl3 => {
            let name = profile.name.trim();
            if !name.is_empty() {
                cmd.env("NS_DOCK_NAME", name);
            }
            cmd.env("NS_DOCK_OS", dock_os_version_for_profile(profile, vm_dir));
        }
    }
}

pub(crate) fn build_direct_emulator_command(
    emulator: &Path,
    vm_dir: &Path,
    transport: vm::ConsoleTransport,
    window_title: &str,
) -> Command {
    let mut c = Command::new(emulator);
    c.arg(vm_dir.to_str().unwrap_or(".")).current_dir(vm_dir);
    scrub_console_transport_env(&mut c);
    c.env(
        "NS_CONSOLE_OWNER_PID",
        crate::acceptance_cli::console_owner_pid().to_string(),
    );
    match transport {
        vm::ConsoleTransport::Sdl3 => {
            c.env("NS_CONSOLE_MANAGED", "1")
                .env("NS_SDL_HIDE_WINDOW", "0");
            if !window_title.is_empty() {
                c.env("NS_WINDOW_TITLE", window_title);
            }
        }
    }
    c
}

#[cfg(test)]
pub(crate) fn build_newworld_boot_command(
    emulator: &str,
    ata_image: &str,
    vm_dir: &Path,
    env_vars: Option<&HashMap<String, String>>,
) -> Result<Command, String> {
    build_newworld_boot_command_with_transport(
        emulator,
        ata_image,
        None,
        vm_dir,
        false,
        env_vars,
        vm::ConsoleTransport::Sdl3,
        "",
        None,
    )
}

#[allow(clippy::too_many_arguments)]
pub(crate) fn build_newworld_boot_command_with_transport(
    emulator: &str,
    ata_image: &str,
    optical: Option<&str>,
    vm_dir: &Path,
    needs_driver_overlay: bool,
    env_vars: Option<&HashMap<String, String>>,
    transport: vm::ConsoleTransport,
    window_title: &str,
    boot_flock: Option<&ns_flock::BootFlockLease>,
) -> Result<Command, String> {
    validate_newworld_env_vars(env_vars)?;
    let profile_name = selected_product_profile(false, env_vars)?;
    native_launcher::build_direct_managed_command(
        crate::acceptance_cli::console_owner_pid(),
        Path::new(emulator),
        profile_name,
        vm_dir,
        Some(ata_image),
        None,
        false,
        optical,
        None,
        true,
        needs_driver_overlay,
        transport,
        window_title,
        env_vars,
        boot_flock,
    )
}

#[cfg(test)]
#[allow(clippy::too_many_arguments)]
pub(crate) fn build_native_newworld_command(
    emulator: &str,
    optical: Option<&str>,
    target: Option<&str>,
    system: Option<&str>,
    exchange: Option<&str>,
    vm_dir: &Path,
    env_vars: Option<&HashMap<String, String>>,
) -> Result<Command, String> {
    build_native_newworld_command_with_transport(
        emulator,
        optical,
        target,
        system,
        exchange,
        None,
        vm_dir,
        false,
        env_vars,
        vm::ConsoleTransport::Sdl3,
        "",
        None,
    )
}

pub(crate) enum NativeBootPath {
    Os93Installer(usize),
    System(u32),
}

#[allow(clippy::too_many_arguments)]
pub(crate) fn build_native_newworld_command_with_transport(
    emulator: &str,
    optical: Option<&str>,
    target: Option<&str>,
    system: Option<&str>,
    exchange: Option<&str>,
    bootpath: Option<NativeBootPath>,
    vm_dir: &Path,
    needs_driver_overlay: bool,
    env_vars: Option<&HashMap<String, String>>,
    transport: vm::ConsoleTransport,
    window_title: &str,
    boot_flock: Option<&ns_flock::BootFlockLease>,
) -> Result<Command, String> {
    validate_newworld_env_vars(env_vars)?;
    let profile_name = selected_product_profile(true, env_vars)?;
    // Keep the 9.3 target at its permanent ATA address so StartLib's
    // kindless choice survives the next cold launch. Preflight still
    // treats a blank disk as an installer target.
    let (master, slave, path) = match bootpath {
        Some(NativeBootPath::Os93Installer(p)) => {
            if optical.is_none() || target.is_none() || system.is_some() || exchange.is_some() {
                return Err("OS 9.3 setup needs an install CD and one destination disk.".into());
            }
            (target, None, Some(format!("/pci/mac-io/ata-3/atapi-disk@1:{p}")))
        }
        Some(NativeBootPath::System(p)) => {
            (system, exchange, Some(format!("/pci/mac-io/ata-3/ata-disk@0:{p}")))
        }
        None => (system, target.or(exchange), None),
    };
    let slave_removable = exchange.is_some();
    native_launcher::build_direct_managed_command(
        crate::acceptance_cli::console_owner_pid(),
        Path::new(emulator),
        profile_name,
        vm_dir,
        master,
        slave,
        slave_removable,
        optical,
        path.as_deref(),
        false,
        needs_driver_overlay,
        transport,
        window_title,
        env_vars,
        boot_flock,
    )
}

pub(crate) const SINGLE_DISK_OWNER_ENV: &str = "NS_EXTFS_SINGLE_DISK_OWNER";
/// Whether the app opts eligible Macs into the single-owner Shared Folder driver by default.
/// On again since #38. It was off after rc.1 testing (#29 golden): with the CD drive attached,
/// Apple's `.AppleCD` holds unit 62, and the old owner, fixed to unit 62, refused and withheld
/// the Unix volume. The engine now installs the owner at a free unit (never 62), labels Unix with
/// that unit, and falls back to the classic path (logging `[EXTFS-SINGLE-OWNER] FALLBACK
/// classic`) when it cannot install. Explicit or inherited `NS_EXTFS_SINGLE_DISK_OWNER=0` (or an
/// explicit empty value) still opts out; `=1` still opts in. Live golden verification of the
/// default-on path with the CD attached is pending.
pub(crate) const SINGLE_DISK_OWNER_APP_DEFAULT: bool = true;
// Test-only: lets a test pin the default on its own thread, so the eligibility rules stay covered
// whatever the shipped value is, and the off path stays covered while it ships on. Shipping
// builds read SINGLE_DISK_OWNER_APP_DEFAULT directly.
#[cfg(test)]
thread_local! {
    pub(crate) static SINGLE_DISK_OWNER_DEFAULT_OVERRIDE: std::cell::Cell<Option<bool>> =
        const { std::cell::Cell::new(None) };
}

pub(crate) fn single_disk_owner_app_default() -> bool {
    #[cfg(test)]
    if let Some(value) = SINGLE_DISK_OWNER_DEFAULT_OVERRIDE.with(|cell| cell.get()) {
        return value;
    }
    SINGLE_DISK_OWNER_APP_DEFAULT
}

/// Derive only the installed native boot's Shared Folder policy. Preflight and
/// installer commands keep their original inputs; engine admission still checks
/// the detected OS and the actual guest driver ownership before publishing Unix.
pub(crate) fn installed_shared_folder_boot_env(
    profile: &VmProfile,
    enforced_prefs: &prefs::PrefsFile,
    resolved_rom: Option<&vm::MediaRom>,
    explicit: &HashMap<String, String>,
    inherited: &HashMap<String, String>,
) -> HashMap<String, String> {
    let mut vars = explicit.clone();
    // Materialize the winner in the final wrapper arguments. This also makes an
    // inherited opt-out visible and prevents the app default from replacing it.
    if let Some(value) = explicit
        .get(SINGLE_DISK_OWNER_ENV)
        .or_else(|| inherited.get(SINGLE_DISK_OWNER_ENV))
    {
        vars.insert(SINGLE_DISK_OWNER_ENV.into(), value.clone());
        return vars;
    }
    // The generic command builder omits empty diagnostic values, so an empty
    // per-launch entry does not override an inherited parent value in the child.
    let effective = |key: &str| {
        explicit
            .get(key)
            .filter(|value| !value.is_empty())
            .or_else(|| inherited.get(key))
            .map(String::as_str)
    };
    // The classic installer uses atoi: accept ordinary numeric on values; an
    // unrecognised spelling does not justify silently opting this app boot in.
    let classic_enabled = effective("NS_M18_DISK_CLASSIC")
        .is_none_or(|value| value.is_empty() || value.parse::<i32>().is_ok_and(|n| n != 0));
    let classic_armed = classic_enabled
        && (effective("NS_M18_DISK_CLASSIC").is_some_and(|value| !value.is_empty())
            || effective("NS_M18_DISK_CLASSIC_IMAGE").is_some_and(|value| !value.is_empty()));
    // MachineFrontierGate's documented NewWorld opt-outs; absent/empty is on.
    let unit62_enabled = effective("NS_EXTFS_DISK_UNIT62").is_none_or(|value| {
        !["0", "off", "false", "no"]
            .iter()
            .any(|off| value.eq_ignore_ascii_case(off))
    });
    let resolved_v0228 = resolved_rom.is_some_and(|binding| {
        binding.family == "v02.28"
            && media_rom_env(binding).is_ok_and(|expected| {
                explicit
                    .keys()
                    .filter(|key| key.starts_with("NS_SHEEP_ROM_"))
                    .count()
                    == 1
                    && expected
                        .iter()
                        .all(|(key, value)| explicit.get(key) == Some(value))
            })
    });
    let shared = enforced_prefs.get_all("extfs");
    let extra_roots = enforced_prefs.get_all("extfs_root");
    let connected = matches!(shared.as_slice(), [path] if !path.is_empty() && *path != "false")
        || extra_roots.iter().any(|spec| !spec.trim().is_empty());
    if profile.is_native_separate_newworld()
        && profile.is_installed_newworld()
        && profile
            .system_disk
            .as_deref()
            .is_some_and(|path| !path.is_empty())
        && system_architecture::effective(profile) == system_architecture::COHERENT
        // NativeTarget preserves the 9.2.2-only contract of historical Macs
        // whose optional target is missing/empty; this is not ROM/name OS inference.
        && native_target::NativeTarget::declared(profile.os_target.as_deref())
            == Ok(native_target::NativeTarget::MacOs922)
        && resolved_v0228
        && connected
        && classic_armed
        && unit62_enabled
        && single_disk_owner_app_default()
    {
        vars.insert(SINGLE_DISK_OWNER_ENV.into(), "1".into());
    }
    vars
}

/// Actual Command seam shared by spawn_vm and launch-policy tests. The caller
/// has resolved the ROM and enforced this Mac's prefs before reaching --system.
#[allow(clippy::too_many_arguments)]
pub(crate) fn build_installed_native_newworld_command_with_transport(
    emulator: &str,
    optical: Option<&str>,
    system: &str,
    exchange: Option<&str>,
    vm_dir: &Path,
    profile: &VmProfile,
    enforced_prefs: &prefs::PrefsFile,
    resolved_rom: Option<&vm::MediaRom>,
    explicit: &HashMap<String, String>,
    inherited: &HashMap<String, String>,
    needs_driver_overlay: bool,
    transport: vm::ConsoleTransport,
    window_title: &str,
    boot_flock: Option<&ns_flock::BootFlockLease>,
) -> Result<Command, String> {
    let vars = installed_shared_folder_boot_env(
        profile,
        enforced_prefs,
        resolved_rom,
        explicit,
        inherited,
    );
    // When PRAM is empty, the normal profile defaults to partition 6.
    // Use the partition we actually resolved from this Enhanced system disk.
    let bootpath = resolved_rom
        .filter(|binding| {
            machine_capability::effective(profile) == machine_capability::ENHANCED
                && binding.source_path == system
        })
        .and_then(|binding| binding.partition_index)
        .map(NativeBootPath::System);
    build_native_newworld_command_with_transport(
        emulator,
        optical,
        None,
        Some(system),
        exchange,
        bootpath,
        vm_dir,
        needs_driver_overlay,
        Some(&vars),
        transport,
        window_title,
        boot_flock,
    )
}

pub(crate) fn ofci_bootpath(partition: u32) -> String {
    format!("/pci/mac-io/ata-3/ata-disk@0:{}", partition)
}

/// Boot command for a VM created with an installer + target disk (#446/#457): points
/// NS_M18_ATA_IMAGE directly at the persistent combined disk instead of using `--media`,
/// which always makes a disposable per-run copy -- a VM the user has installed onto needs
/// its writes to persist across boots.
#[cfg(test)]
pub(crate) fn build_newworld_persistent_boot_command(
    emulator: &str,
    ata_image: &str,
    optical: Option<&str>,
    partition: u32,
    vm_dir: &Path,
    env_vars: Option<&HashMap<String, String>>,
) -> Result<Command, String> {
    build_newworld_persistent_boot_command_with_transport(
        emulator,
        ata_image,
        optical,
        partition,
        vm_dir,
        false,
        env_vars,
        vm::ConsoleTransport::Sdl3,
        "",
        None,
    )
}

#[allow(clippy::too_many_arguments)]
pub(crate) fn build_newworld_persistent_boot_command_with_transport(
    emulator: &str,
    ata_image: &str,
    optical: Option<&str>,
    partition: u32,
    vm_dir: &Path,
    needs_driver_overlay: bool,
    env_vars: Option<&HashMap<String, String>>,
    transport: vm::ConsoleTransport,
    window_title: &str,
    boot_flock: Option<&ns_flock::BootFlockLease>,
) -> Result<Command, String> {
    validate_newworld_env_vars(env_vars)?;
    let profile_name = selected_product_profile(false, env_vars)?;
    let bootpath = ofci_bootpath(partition);
    native_launcher::build_direct_managed_command(
        crate::acceptance_cli::console_owner_pid(),
        Path::new(emulator),
        profile_name,
        vm_dir,
        Some(ata_image),
        None,
        false,
        optical,
        Some(&bootpath),
        true,
        needs_driver_overlay,
        transport,
        window_title,
        env_vars,
        boot_flock,
    )
}

#[derive(Default, Clone, serde::Serialize)]
pub struct VmLiveStats {
    pub timestamp: String,
    pub blocks: String,
    pub rate: String,
    pub compiled: String,
    pub jnk: String,
    pub jdr: String,
    pub jram: String,
    pub j2i: String,
    pub rss: String,
    pub cpu: String,
    pub warnings: String,
}

#[derive(Default, Clone, serde::Serialize)]
pub struct VmSignal {
    pub kind: String,
    pub payload: String,
}

#[derive(Default, Clone, serde::Serialize)]
pub struct VmInspectorState {
    pub stats: VmLiveStats,
    pub signals: Vec<VmSignal>,
    pub log_tail: Vec<String>,
    pub(crate) vde_launch: Option<vde_setup::LaunchReport>,
    /// #2979: set when the last launch stopped because its boot-admission wait ran out, with the
    /// launcher's last reason and bound. Kept here, not on the RunningVm, because the Library and
    /// Console learn of the stop only after the reap has removed that entry. Reset at launch.
    pub admission_timeout: Option<LaunchQueueState>,
    #[serde(skip)]
    pub snapshot_restore_refusal: Option<String>,
    /// The child the user last asked to Force Stop, as its `RunningVm::run_id` allocation. It keeps
    /// repeated requests from stacking SIGKILL escalations. Compare it with `Arc::ptr_eq`: a new
    /// launch has a new allocation, so a stale value never applies to it, while a same-PID Restart
    /// keeps the allocation and changes only the number.
    #[serde(skip)]
    pub(crate) force_stopped_child: Option<Arc<AtomicU64>>,
}

#[derive(Clone)]
pub(crate) struct ThumbnailStopSignal {
    pub(crate) stopped: Arc<AtomicBool>,
    pub(crate) wake: Arc<(Mutex<bool>, Condvar)>,
    pub(crate) transient_disk_attached: Arc<Mutex<Option<String>>>,
}

impl ThumbnailStopSignal {
    pub(crate) fn new() -> Self {
        Self {
            stopped: Arc::new(AtomicBool::new(false)),
            wake: Arc::new((Mutex::new(false), Condvar::new())),
            transient_disk_attached: Arc::new(Mutex::new(None)),
        }
    }

    pub(crate) fn stop(&self) {
        self.stopped.store(true, Ordering::Release);
        let (lock, cvar) = &*self.wake;
        if let Ok(mut flag) = lock.lock() {
            *flag = true;
            cvar.notify_all();
        }
    }

    pub(crate) fn is_stopped(&self) -> bool {
        self.stopped.load(Ordering::Acquire)
    }

    pub(crate) fn wait_timeout(&self, duration: std::time::Duration) -> bool {
        if self.is_stopped() {
            return true;
        }
        let (lock, cvar) = &*self.wake;
        let Ok(guard) = lock.lock() else {
            return self.is_stopped();
        };
        if *guard {
            return true;
        }
        let _ = cvar.wait_timeout(guard, duration);
        self.is_stopped()
    }
}

pub struct RunningVm {
    pub(crate) child: Child, // SheepStation owns this host-timed process alongside the emulator so stop, Restart, and
    // process-exit all cancel/reap it. Letting an independent player outlive the VM is especially
    // confusing when a failed boot returns to the Library but its chime keeps playing.
    pub(crate) startup_sound: Option<HostStartupSound>,
    pub console_transport: vm::ConsoleTransport, // When this Mac was started, as milliseconds since the Unix epoch.
    //
    // The supervisor owns this rather than the frontend because every window is a separate
    // WebView with its own module state: the Console's Start wrote the timestamp into the
    // Console's memory while the Library, the only place that displays elapsed time, had no
    // entry -- so the readout silently never appeared. It was also lost whenever the Library was
    // reopened for an already-running Mac. One supervisor, three windows, one answer.
    pub(crate) launched_at_ms: u64, // A supervisor generation is deliberately distinct from launched_at_ms: wall-clock values
    // can repeat within a millisecond or move backwards, while stale status replies must never
    // be accepted as evidence for a later process.
    pub(crate) run_id: Arc<AtomicU64>,
    pub(crate) rpc: Option<rpc_client::RpcClient>,
    /// The RPC client is currently lent out to a long call (#1012).
    ///
    /// `rpc: None` normally means "not connected yet", and `ensure_rpc` answers it by
    /// connecting. That is the wrong answer while the client is merely borrowed: the
    /// emulator's `rpc_unix` accepts ONE client at a time, so a second socket would sit
    /// unread in the listen backlog and every call on it would hang. This distinguishes
    /// the two, so a concurrent caller is refused immediately instead of quietly building
    /// a connection that can never work.
    pub(crate) rpc_borrowed: bool,
    pub(crate) managed_by_sheep: bool,
    pub(crate) rom_selection: Option<vm::MediaRom>,
    // Cross-process fail-closed ownership for VM bundle storage. UI state alone cannot stop a
    // second SheepStation/acceptance process from trying host-side exchange or backup work.
    pub(crate) _companion: Option<unclassic_mac::Session>,
    pub(crate) os93_companion: Option<crate::commands::os93::Companion>,
    // `UnClassic.dsk` attaches onto device 1 at launch without persisting into `profile.exchange_disk`,
    // so live optical, Guest Tools, or future Guest Services insertions must check this flag.
    pub(crate) unclassic_disk_attached: bool,
    pub(crate) _storage_lock: vm::StorageLock,
    pub(crate) guest_services: Option<Arc<Mutex<guest_services::Session>>>,
    // Resolved launch environment passed to the child process, kept so `get_writable_volumes`
    // can report whether `.Disk` (`NS_M18_DISK_CLASSIC*`) was armed at launch.
    pub(crate) env_vars: Option<HashMap<String, String>>,
    /// Form factor pinned once at launch (`"desktop"` | `"laptop"`), invariant across host power transitions.
    pub(crate) resolved_machine_type: Option<String>,
    /// Capability profile pinned once at launch (`"faithful"` | `"enhanced"`).
    pub(crate) resolved_machine_capability: Option<String>,
    pub(crate) guest_vm_runtime_status: Arc<Mutex<GuestVmRuntimeStatus>>,
    pub(crate) launch_queue: Arc<Mutex<LaunchQueueState>>,
    /// #3013: this run's pending Shut Down and what the guest was seen running since. A new
    /// RunningVm starts with a fresh one (and same-PID Restart resets it in-place), so it never
    /// outlives the run generation it describes.
    pub(crate) shutdown_watch: Arc<Mutex<shutdown_watch::ShutdownWatch>>,
    pub(crate) thumbnail_stop: ThumbnailStopSignal,
    pub(crate) log_path: Option<std::path::PathBuf>,
    pub(crate) reader_thread: Option<std::thread::JoinHandle<()>>,
    pub(crate) event_thread: Option<std::thread::JoinHandle<()>>,
    pub(crate) thumbnail_thread: Option<std::thread::JoinHandle<()>>,
    pub(crate) printer_watcher: Option<printer::VmWatcherGuard>,
    pub(crate) pending_restore_swap_guard: Option<snapshots::RestoredDiskSwapGuard>,
}

impl RunningVm {
    pub(crate) fn set_transient_disk_attached(&self, path: Option<String>) {
        if let Ok(mut guard) = self.thumbnail_stop.transient_disk_attached.lock() {
            *guard = path;
        }
    }

    pub(crate) fn transient_disk_attached(&self) -> Option<String> {
        self.thumbnail_stop
            .transient_disk_attached
            .lock()
            .ok()
            .and_then(|guard| guard.clone())
    }

    pub(crate) fn has_transient_disk_attached(&self) -> bool {
        self.os93_companion.is_some() || self.transient_disk_attached().is_some()
    }
}

impl Drop for RunningVm {
    fn drop(&mut self) {
        self.thumbnail_stop.stop();
    }
}

pub(crate) struct HostStartupSound {
    pub(crate) child: Option<Child>,
}

impl HostStartupSound {
    pub(crate) fn stop(&mut self) {
        if let Some(mut child) = self.child.take() {
            // kill may report InvalidInput when afplay ended between try_wait and kill. Waiting is
            // still required: a completed child remains a zombie until its owner reaps it.
            let _ = child.kill();
            let _ = child.wait();
        }
    }

    pub(crate) fn reap_if_finished(&mut self) {
        let finished = self
            .child
            .as_mut()
            .and_then(|child| child.try_wait().ok())
            .flatten()
            .is_some();
        if finished {
            self.child = None;
        }
    }
}

impl Drop for HostStartupSound {
    fn drop(&mut self) {
        self.stop();
    }
}

#[cfg(target_os = "macos")]
pub(crate) fn start_host_startup_sound(
    profile: &VmProfile,
    vm_dir: &Path,
) -> Option<HostStartupSound> {
    let sound_path = vm::startup_sound_path(profile)?;
    let sound_enabled = prefs::load_prefs(&vm_dir.join("prefs"))
        .ok()
        .and_then(|file| file.get_bool("nosound"))
        != Some(true);
    if !sound_enabled {
        return None;
    }

    // afplay is part of macOS and accepts both RIFF/WAVE and AIFF/AIFC. Using it here keeps this
    // explicitly launcher-owned and independent of SheepShaver's SDL device: the direct-boot
    // emulator has no hardware BootROM execution point from which an authentic bong could arise.
    match Command::new("/usr/bin/afplay")
        .arg(&sound_path)
        .stdin(Stdio::null())
        .stdout(Stdio::null())
        .stderr(Stdio::null())
        .spawn()
    {
        Ok(child) => Some(HostStartupSound { child: Some(child) }),
        Err(error) => {
            eprintln!(
                "[STARTUP-SOUND] could not play '{}': {}",
                sound_path.display(),
                error
            );
            None
        }
    }
}

#[cfg(not(target_os = "macos"))]
pub(crate) fn start_host_startup_sound(
    _profile: &VmProfile,
    _vm_dir: &Path,
) -> Option<HostStartupSound> {
    None
}

#[derive(serde::Serialize)]
#[serde(rename_all = "camelCase")]
pub struct VmConsoleTransport {
    pub console_transport: String,
}

/// Live, per-launch evidence for SheepStation's experimental Guest Virtual Memory setting.
/// `requested` is the exact launch configuration; `observed` is set only when the emulator emits
/// its existing VM-shadow publication receipt. A running process or forwarded flags alone never
/// prove that the guest completed Virtual Memory activation.
#[derive(Clone, Default, serde::Serialize)]
#[serde(rename_all = "camelCase")]
pub struct GuestVmRuntimeStatus {
    pub(crate) run_id: u64,
    pub(crate) requested: bool,
    pub(crate) observed: bool,
    pub(crate) observation: Option<String>,
    /// #1897: the emulator's `[VM-STATE] state=<name>` receipt for this run, verbatim name.
    /// `forced-zero` is the diagnostic stub ($B78 = 0): it looks like "VM off" but boots like a
    /// Mac whose VM failed, with extensions disabled. The UI must say so rather than "off".
    pub(crate) vm_state: Option<String>,
    /// #3451: the emulator's startup `[VM-STATE] policy=<name>` receipt (`guest-controlled` or
    /// `hybrid`), printed once at `ns_architecture_finalize()` before the first guest instruction.
    /// Kept across same-PID restarts so Gen-2 pre-StartVM does not revert to "Unknown".
    pub(crate) vm_policy: Option<String>,
}

/// True for the emulator's flush-thrash advisory (`[JIT-CACHE] warning: ...`, #2601).
/// Anchored at the start of the line so a guest string or path that merely contains the
/// text cannot raise the notice.
pub(crate) fn is_jit_cache_thrash_warning(line: &str) -> bool {
    line.starts_with("[JIT-CACHE] warning:")
}

pub(crate) fn parse_vm_state_token(line: &str, key: &str) -> Option<String> {
    let prefix = format!("[VM-STATE] {key}=");
    let rest = line.split(&prefix).nth(1)?;
    let name: String = rest
        .chars()
        .take_while(|c| c.is_ascii_alphanumeric() || *c == '-')
        .collect();
    (!name.is_empty()).then_some(name)
}

/// #1897 / #3451: record which Virtual Memory policy and state the emulator reports for this run.
/// Takes only the token right after `policy=` or `state=`, so bracketed or trailing `source=` /
/// `default_here=` text (which may contain `=`, `:` or spaces) cannot leak into the UI name.
pub(crate) fn observe_vm_state(status: &mut GuestVmRuntimeStatus, line: &str) {
    if let Some(policy) = parse_vm_state_token(line, "policy") {
        status.vm_policy = Some(policy);
    }
    if let Some(state) = parse_vm_state_token(line, "state") {
        status.vm_state = Some(state);
    }
}

pub(crate) const VM_SHADOW_COHERENT_RECEIPT: &str = "[XLATE] VM-SHADOW DECLINED";
/// Return the canonical VM-shadow publication receipt carried by `line`, if any.
///
/// Technical: under Coherent Memory (#2871; Routed Memory retired in Phase C) the
/// software TLB serves the guest's own page tables directly, so the StartVM publication
/// seam declines any host shadow and prints `[XLATE] VM-SHADOW DECLINED`.
/// Plain terms: this line means Mac OS reached its Virtual Memory startup handoff.
pub(crate) fn vm_shadow_publication_receipt(line: &str) -> Option<&'static str> {
    if line.contains(VM_SHADOW_COHERENT_RECEIPT) {
        Some(VM_SHADOW_COHERENT_RECEIPT)
    } else {
        None
    }
}

pub(crate) fn observe_vm_shadow_publication(status: &mut GuestVmRuntimeStatus, line: &str) {
    // This receipt proves publication only. A later provider failure/refusal must not be recast
    // as activation/completion, but it cannot erase the fact that publication was observed.
    if let Some(receipt) = vm_shadow_publication_receipt(line) {
        status.observed = true;
        status.observation = Some(receipt.to_string());
    }
}

/// #2210: Virtual Memory is explicitly requested by `NS_M18_GUEST_VM_OFF=0` alone. #3451: false
/// does not mean "VM off" -- under Follow Mac OS nothing is forwarded and the emulator's default
/// may still be guest-controlled; the `[VM-STATE]` receipt is the authority. The second key of the
/// old pair, `NS_M18_VECTOR_LANE=0`, disabled a research lane that was already default-off and
/// has since been deleted from the emulator, so it no longer carries any meaning.
/// Known display difference: on a New Classic launch apply_guest_vm_env does not run, so a
/// stale webview overlay carrying only `NS_M18_GUEST_VM_OFF=0` now reports `requested=true`
/// (before #2210 a half pair reported false). This affects the runtime status display only;
/// left as is (red-team note on #3378) rather than special-casing New Classic here.
pub(crate) fn guest_vm_requested(env_vars: Option<&HashMap<String, String>>) -> bool {
    env_vars.is_some_and(|vars| {
        vars.get("NS_M18_GUEST_VM_OFF")
            .is_some_and(|value| value == "0")
    })
}

pub(crate) fn allocate_supervisor_run_id(next_run_id: &AtomicU64) -> u64 {
    next_run_id.fetch_add(1, Ordering::Relaxed)
}

pub(crate) use sheepstation_core::SAMEPID_RESTART_RECEIPT;
/// Technical: #3360 / #3411 / #3507: on an authentic same-PID NewWorld guest Restart,
/// the emulator process preserves its PID, host leases (`StorageLock`), and `VncReservation`, resetting
/// memory and device registers in-process and logging `[RESTART] machine reset/rebind complete`.
/// Advancing `run_id` here mirrors supervisor process relaunch without dropping process custody:
/// - allocates a new monotonic supervisor `run_id` from the supervisor-wide `next_run_id`,
/// - stores into per-VM `run_id` with `Release` ordering paired with caller `Acquire`,
/// - leaves process `launched_at_ms` intact to reflect unbroken supervisor process custody/lifetime,
/// - resets `GuestVmRuntimeStatus` (`observed = false`) for the incoming generation,
/// - clears pending `ShutdownWatch`,
/// - emits dedicated `vm-samepid-restarted` so frontend listeners update launch-times and un-fence
///   `restartPending` without tearing down or reconnecting the running Mac session.
/// Plain terms: lets SheepStation track a guest restart that happened inside the same emulator process,
/// allowing status, activity, and target validation to refresh for the new generation without
/// getting stuck on the prior boot.
///
/// Limits: resets pre-commit `NativeTargetWitness` state (`native_target_witness`) cleanly for
/// the new generation, without revoking an already-committed Installed manifest transition.
pub(crate) fn observe_samepid_restart(
    line: &str,
    run_id: &AtomicU64,
    next_run_id: &AtomicU64,
    status: &Mutex<GuestVmRuntimeStatus>,
    watch: &Mutex<shutdown_watch::ShutdownWatch>,
    native_target_witness: &mut native_target::NativeTargetWitness,
    app: Option<&tauri::AppHandle>,
    vm_id: &str,
) -> bool {
    if !line.starts_with(SAMEPID_RESTART_RECEIPT) {
        return false;
    }
    native_target_witness.reset();
    let new_run_id = allocate_supervisor_run_id(next_run_id);
    run_id.store(new_run_id, Ordering::Release);
    if let Ok(mut st) = status.lock() {
        st.run_id = new_run_id;
        st.observed = false;
        st.observation = None;
        st.vm_state = None;
        // Keep `st.vm_policy`: `ns_architecture_finalize()` resolves the process policy once at
        // startup and `ns_s1_restart_reset()` preserves it without re-printing `[VM-STATE] policy=`.
    }
    if let Ok(mut w) = watch.lock() {
        *w = shutdown_watch::ShutdownWatch::default();
    }
    if let Some(app) = app {
        if let Some(app_state) = app.try_state::<AppState>() {
            app_state.mcp.on_vm_stopped_or_restarted(vm_id);
            app_state.mcp_frame_tracker.clear(vm_id);
        }
        // The guest retains optical media across a warm reset. Retire only
        // the one-shot wizard disc before QuickTime can launch it a second time.
        // Never block the supervisor's log drain on a drive RPC.
        let owner = app.clone();
        let id = vm_id.to_owned();
        tauri::async_runtime::spawn_blocking(move || {
            if let Err(error) = retire_startup_disc(&owner, &id, new_run_id) {
                eprintln!("Guest Tools startup disc could not be ejected: {error}");
            }
        });
        let _ = app.emit(
            "vm-samepid-restarted",
            serde_json::json!({ "id": vm_id, "runId": new_run_id }),
        );
    } else {
        // #3360 Stage 2 Item 2: in --acceptance launch CLI mode (where app is None),
        // emit the matching event to stdout so packaged E2E runners observe the in-process restart.
        acceptance_emit(serde_json::json!({
            "event": "vm-samepid-restarted",
            "id": vm_id,
            "runId": new_run_id,
        }));
    }
    true
}

#[derive(serde::Serialize)]
#[serde(rename_all = "camelCase")]
pub struct TargetSupport {
    pub available: bool,
    pub rom_path: String,
    pub detail: String,
}

#[cfg(target_os = "macos")]
pub use sheepstation_core::host_power::start_watch as ns_host_power_watch_start;

pub struct AppState {
    pub running: Mutex<HashMap<String, RunningVm>>,
    pub inspector: Arc<Mutex<HashMap<String, VmInspectorState>>>,
    pub next_run_id: Arc<AtomicU64>,
    /// #3013: Macs whose Software Update offer got "Not Now" in THIS app process. Kept in memory
    /// on purpose: the next launch asks again; only Don't Ask Again is written to the bundle.
    pub su_offer_deferred: Mutex<HashSet<String>>,
    /// Running `(vm_id, run_id)` pairs whose `attach_at_start` writable disks have converged.
    pub writable_converged: Mutex<HashMap<String, u64>>,
    /// In-flight background writable-volume convergence probes keyed by `(vm_id, run_id)` so
    /// 2-second `get_running_vms` polls deduplicate without blocking the AppKit main thread.
    pub writable_converging: Arc<Mutex<HashSet<(String, u64)>>>,
    /// Most recently focused or launched SDL3-managed Mac for host menu bar fallback routing.
    pub last_focused_sdl3_vm_id: Arc<Mutex<Option<String>>>,
    pub sleeping_vm_ids: Arc<Mutex<HashSet<String>>>,
    pub host_sleep_paused_vm_ids: Arc<Mutex<HashSet<String>>>,
    /// Per-VM foreground focus gate and live flags for in-guest SheepStation Settings (Issue #35).
    pub guest_settings_state: Arc<Mutex<guest_settings::HostGuestSettingsState>>,
    pub snapshot_ops_in_flight: Mutex<HashSet<String>>,
    /// Per-Mac launch reservations held across async companion preparation (`unclassic_mac::prepare`)
    /// until `running.insert` completes or launch fails, preventing overlapping `uc-supervisor`
    /// spawns from unlinking an active `uc3` socket.
    pub launches_in_flight: Mutex<HashSet<String>>,
    /// Per-Mac reservations held across stopped-VM disk/lifecycle operations so `launch_vm` and
    /// `restore_vm_snapshot` cannot start that Mac concurrently while `state.running` stays
    /// unlocked for all other Macs. Excluded from `active_running_vm_ids_for_quit` so
    /// stopped-disk work does not trigger running-VM quit dialogs.
    pub stopped_ops_in_flight: Mutex<HashSet<String>>,
    /// Set when `app.quit` (`Cmd+Q`) arrives while the Library window is closed and at least one
    /// Mac is running, so the reopened Library window shows the quit confirmation on startup.
    pub pending_app_quit: AtomicBool,
    /// True once the `"main"` Library WebView has registered its `"menu-command"` listener and
    /// called `take_pending_app_quit`, cleared on window build/destroy so `Cmd+Q` during window
    /// creation never emits into an unready WebView.
    pub library_ready: AtomicBool,
    /// Set atomically before `stop_running_vms_for_quit` / `app.exit(0)` so new launches or
    /// snapshot restores cannot slip past the running check while quitting is in progress.
    pub app_quitting: AtomicBool,
    pub mcp: Arc<crate::mcp::McpRuntime>,
    pub mcp_frame_tracker: Arc<crate::mcp::rpc_backend::RpcFrameTracker>,
}

impl AppState {
    pub(crate) fn has_active_unclassic_mac(&self) -> bool {
        if unclassic_mac::has_live_companions() {
            return true;
        }
        // Lock ordering: always acquire `running` before `launches_in_flight`.
        let running = self.running.lock().unwrap_or_else(|e| e.into_inner());
        if running.values().any(|rv| rv._companion.is_some()) {
            return true;
        }
        let in_flight = self
            .launches_in_flight
            .lock()
            .unwrap_or_else(|e| e.into_inner());
        in_flight.iter().any(|id| {
            vm::get_profile(id)
                .ok()
                .is_some_and(|profile| unclassic_mac::selected(&profile).is_some())
        })
    }

    pub(crate) fn conflicting_active_unclassic_mac(&self, target_id: &str) -> bool {
        let running = self.running.lock().unwrap_or_else(|e| e.into_inner());
        if running
            .iter()
            .any(|(id, rv)| id != target_id && rv._companion.is_some())
        {
            return true;
        }
        let in_flight = self
            .launches_in_flight
            .lock()
            .unwrap_or_else(|e| e.into_inner());
        in_flight.iter().any(|id| {
            id != target_id
                && vm::get_profile(id)
                    .ok()
                    .is_some_and(|profile| unclassic_mac::selected(&profile).is_some())
        })
    }

    pub(crate) fn ensure_vm_idle<'a>(
        &'a self,
        id: &str,
        running_msg: &str,
        launching_msg: &str,
    ) -> Result<std::sync::MutexGuard<'a, HashMap<String, RunningVm>>, String> {
        // Lock ordering: always acquire `running` -> `launches_in_flight` -> `stopped_ops_in_flight`.
        let running = self.running.lock().map_err(|e| e.to_string())?;
        if running.contains_key(id) {
            return Err(running_msg.to_string());
        }
        if self
            .launches_in_flight
            .lock()
            .map_err(|e| e.to_string())?
            .contains(id)
        {
            return Err(launching_msg.to_string());
        }
        if self
            .stopped_ops_in_flight
            .lock()
            .map_err(|e| e.to_string())?
            .contains(id)
        {
            return Err("Wait for the current disk operation on this Mac to finish.".to_string());
        }
        Ok(running)
    }
}

fn media_rom_from_resolved(resolved: media_ops::ResolvedRom) -> vm::MediaRom {
    vm::MediaRom {
        path: resolved.path,
        family: resolved.family,
        asset: resolved.asset,
        sha256: resolved.sha256,
        md5: resolved.md5,
        source_path: resolved.source_path,
        source_size: resolved.source_size,
        source_mtime_ns: resolved.source_mtime_ns.max(0) as u64,
        filesystem: resolved.filesystem,
        catalog_path: resolved.catalog_path,
        partition_index: resolved.partition_index,
        partition_offset_bytes: resolved.partition_offset_bytes,
        partition_size_bytes: resolved.partition_size_bytes,
    }
}

pub(crate) fn resolve_media_rom(path: &str) -> Result<vm::MediaRom, String> {
    resolve_media_rom_partition(path, None)
}

pub(crate) fn resolve_media_rom_partition(
    path: &str,
    partition: Option<u32>,
) -> Result<vm::MediaRom, String> {
    #[cfg(test)]
    if let Some(hook_dir) = std::env::var_os("NS_TEST_LAUNCH_HOOK_DIR") {
        let rom_json = Path::new(&hook_dir).join("rom.json");
        if rom_json.is_file() {
            let raw = std::fs::read_to_string(&rom_json)
                .map_err(|e| format!("Failed to read test hook rom.json: {e}"))?;
            let binding: vm::MediaRom = serde_json::from_str(&raw)
                .map_err(|e| format!("Failed to parse test hook rom.json: {e}"))?;
            return Ok(binding);
        }
    }
    let resolved = media_ops::resolve_rom_from_media(Path::new(path), partition, None, None)?;
    let binding = media_rom_from_resolved(resolved);
    validate_discovered_partition(&binding, partition)?;
    Ok(binding)
}

pub(crate) fn validate_discovered_partition(
    binding: &vm::MediaRom,
    requested: Option<u32>,
) -> Result<(), String> {
    // New discovery must publish its actual span. Optional fields exist for old
    // persisted records/manual files, not as an escape from a new selection.
    media_rom_env(binding)?;
    if binding.filesystem == "rom-file"
        || binding.partition_offset_bytes.is_none()
        || binding.partition_size_bytes.is_none()
        || requested.is_some_and(|index| binding.partition_index != Some(index))
    {
        return Err("ROM discovery did not record the selected partition provenance.".into());
    }
    Ok(())
}

pub(crate) fn resolve_rom_file(path: &str) -> Result<vm::MediaRom, String> {
    let resolved = media_ops::resolve_rom_from_file(Path::new(path), None)?;
    let binding = media_rom_from_resolved(resolved);
    media_rom_env(&binding)?;
    Ok(binding)
}

pub(crate) fn media_rom_source(profile: &VmProfile) -> Result<&str, String> {
    if !profile.is_native_separate_newworld() {
        return profile
            .disk_paths
            .first()
            .map(String::as_str)
            .filter(|path| !path.is_empty())
            .ok_or_else(|| "This Mac has no selected boot media for ROM discovery.".into());
    }
    let source = match profile.newworld_boot_role.as_deref() {
        Some(vm::NEWWORLD_BOOT_INSTALLER) => profile.installer_media.as_deref(),
        Some(
            vm::NEWWORLD_BOOT_TARGET_PENDING
            | vm::NEWWORLD_BOOT_TARGET_FAILED
            | vm::NEWWORLD_BOOT_INSTALLED,
        ) => profile.system_disk.as_deref(),
        _ => return Err("Unknown boot role; cannot select this Mac's ROM source".into()),
    };
    source
        .filter(|p| !p.is_empty())
        .ok_or_else(|| "This Mac has no ROM source for its selected boot role".into())
}

pub(crate) fn explicit_rom_override<'a>(
    profile: &'a VmProfile,
    vars: Option<&'a HashMap<String, String>>,
) -> Result<Option<&'a str>, String> {
    selected_product_profile(profile.is_native_separate_newworld(), vars)?;
    // A caller-supplied diagnostic override has precedence over the saved choice.
    for key in ROM_SELECTION_KEYS {
        if let Some(path) = vars.and_then(|v| v.get(*key)).filter(|p| !p.is_empty()) {
            return Ok(Some(path));
        }
    }
    Ok(profile.rom_override.as_deref().filter(|p| !p.is_empty()))
}

pub(crate) fn resolve_profile_rom(
    profile: &VmProfile,
    source: Option<&str>,
) -> Result<vm::MediaRom, String> {
    if let Some(path) = explicit_rom_override(profile, None)? {
        resolve_rom_file(path)
    } else {
        let partition = if source.is_none() && !profile.is_native_separate_newworld() {
            profile.active_boot_partition
        } else {
            None
        };
        resolve_media_rom_partition(
            match source {
                Some(path) => path,
                None => media_rom_source(profile)?,
            },
            partition,
        )
    }
}

pub(crate) fn media_rom_env(binding: &vm::MediaRom) -> Result<HashMap<String, String>, String> {
    // Historical/manual records have no partition geometry. A newly recorded
    // span must be complete and bounded; partial provenance cannot identify the
    // extracted source bytes. These checks do not establish guest boot selection.
    match (
        binding.partition_index,
        binding.partition_offset_bytes,
        binding.partition_size_bytes,
    ) {
        (None, None, None) => {}
        (index, Some(offset), Some(size))
            if binding.filesystem != "rom-file"
                && offset % 512 == 0
                && size % 512 == 0
                && match index {
                    Some(index) => (1..=4096).contains(&index) && offset > 0,
                    None => offset == 0 && size == binding.source_size,
                }
                && size > 0
                && offset <= binding.source_size
                && size <= binding.source_size - offset => {}
        _ => return Err("The selected ROM has incomplete or invalid partition provenance.".into()),
    }

    let key = match (binding.asset.as_str(), binding.family.as_str()) {
        ("rom-newworld-921", "v02.24") => ROM_SELECTION_KEYS[0],
        ("rom-newworld" | "rom-newworld-881", "v02.27") => ROM_SELECTION_KEYS[1],
        ("rom-newworld-922" | "rom-newworld-922-1021", "v02.28") => ROM_SELECTION_KEYS[2],
        _ => return Err("The selected ROM has no supported product identity contract.".into()),
    };
    Ok(HashMap::from([(key.to_string(), binding.path.clone())]))
}

pub(crate) fn run_newworld_preflight(
    media: &str,
    env_vars: Option<&std::collections::HashMap<String, String>>,
) -> Result<native_launcher::NativePreflightOutcome, String> {
    run_newworld_install_preflight(media, env_vars, None)
}

fn run_newworld_install_preflight(
    media: &str,
    env_vars: Option<&std::collections::HashMap<String, String>>,
    blank_target: Option<u32>,
) -> Result<native_launcher::NativePreflightOutcome, String> {
    validate_newworld_env_vars(env_vars)?;
    let _ = selected_product_profile(false, env_vars)?;
    let emulator = find_emulator_binary()?;
    #[cfg(test)]
    if let Some(hook_dir) = std::env::var_os("NS_TEST_LAUNCH_HOOK_DIR") {
        let _ = std::fs::write(Path::new(&hook_dir).join("preflight-invoked"), b"1");
        return Ok(native_launcher::NativePreflightOutcome::default());
    }
    native_launcher::preflight_newworld_install(Path::new(&emulator), media, blank_target)
}

pub(crate) fn run_newclassic_preflight(
    emulator: &str,
    system: &str,
) -> Result<(), String> {
    system_architecture::preflight_newclassic(emulator, system)
}

/// Stable stderr tag `sheep` prints after a machine-readable refusal (`STALE_DRIVER_MARKER`
/// in SheepShaver/tools/sheep). Matching this tag and its JSON, never the prose before it,
/// keeps the app's wording independent of CLI message edits.
pub(crate) const SHEEP_REFUSAL_MARKER: &str = "sheep-refusal: ";
#[derive(Debug, PartialEq)]
pub(crate) struct StaleDriverRefusal {
    pub(crate) role: String,
    pub(crate) path: String,
    pub(crate) recovery: String,
}

pub(crate) fn parse_stale_driver_refusal(detail: &str) -> Option<StaleDriverRefusal> {
    detail
        .lines()
        .filter_map(|line| line.trim().strip_prefix(SHEEP_REFUSAL_MARKER))
        .filter_map(|json| serde_json::from_str::<serde_json::Value>(json).ok())
        .find(|facts| facts.get("code").and_then(|c| c.as_str()) == Some("stale-ata-driver"))
        .and_then(|facts| {
            let field = |key: &str| facts.get(key)?.as_str().map(str::to_string);
            Some(StaleDriverRefusal {
                role: field("role")?,
                path: field("path")?,
                recovery: field("recovery")?,
            })
        })
}

/// Eligible disks get the current driver in memory at ATA attach (#70). Keep the
/// copy-only recovery command from sheep for disks it cannot safely attach (#58).
pub(crate) fn stale_driver_gui_message(refusal: &StaleDriverRefusal) -> String {
    let name = Path::new(&refusal.path)
        .file_name()
        .map(|n| n.to_string_lossy().into_owned())
        .unwrap_or_else(|| refusal.path.clone());
    let recovery = &refusal.recovery;
    match refusal.role.as_str() {
        "exchange" => format!(
            "The Removable Disk \u{201c}{name}\u{201d} has an out-of-date built-in disk driver from \
             an earlier SheepStation build, and Mac OS may not mount it. SheepStation did not \
             start this Mac and left the disk unchanged.\n\nDisconnect the Removable Disk to start \
             this Mac without it, or reconnect a refreshed copy. To make a refreshed copy, run \
             this in Terminal (the original is not changed):\n{recovery}"
        ),
        "system" => format!(
            "This Mac\u{2019}s system disk \u{201c}{name}\u{201d} has an out-of-date built-in disk \
             driver from an earlier SheepStation build, and Mac OS may not start from it. \
             SheepStation did not start this Mac and left the disk unchanged.\n\nTo keep using it, make a refreshed copy by running this \
             in Terminal (the copy keeps every file; the original is not changed):\n{recovery}\n\
             Then import the copy as a new Mac with \u{201c}Use an existing Mac OS system disk\u{201d}."
        ),
        "media" => format!(
            "This Mac\u{2019}s boot disk image \u{201c}{name}\u{201d} has an out-of-date built-in \
             disk driver from an earlier SheepStation build, and Mac OS may not start from it. \
             SheepStation did not start this Mac and left the image unchanged.\n\nMake a \
             refreshed copy by running this in Terminal (the original is not changed), then \
             choose the copy as this Mac\u{2019}s boot media:\n{recovery}"
        ),
        "import-source" => format!(
            "The disk \u{201c}{name}\u{201d} has an out-of-date built-in disk driver from an \
             earlier SheepStation build, so SheepStation will not import it. The disk was not \
             changed.\n\nMake a refreshed copy by running this in Terminal, then import the \
             copy:\n{recovery}"
        ),
        _ => format!(
            "The disk \u{201c}{name}\u{201d} has an out-of-date built-in disk driver from an \
             earlier SheepStation build. It was not changed. Make a refreshed copy by running \
             this in Terminal and use the copy instead:\n{recovery}"
        ),
    }
}

/// Launch-time preflight failure text: the GUI stale-driver message when sheep tagged one,
/// otherwise the established `context:` plus the raw sheep detail.
pub(crate) fn native_preflight_error(context: &str, detail: String) -> String {
    match parse_stale_driver_refusal(&detail) {
        Some(refusal) => stale_driver_gui_message(&refusal),
        None => format!("{}:\n{}", context, detail),
    }
}

#[cfg(test)]
mod stale_driver_refusal_tests {
    use super::*;

    /// Real `sheep` refusal output, captured by SheepShaver/tools/test_sheep_boot_argv.py
    /// (`SheepRefusalGolden`), which fails if sheep's output drifts from this file. Pins the
    /// marker, JSON keys and role strings across the two languages.
    const SHEEP_REFUSAL_GOLDEN: &str = include_str!("../testdata/sheep-stale-driver-refusals.txt");

    #[test]
    pub(crate) fn real_sheep_refusal_output_parses_for_every_role() {
        let mut seen = Vec::new();
        for block in SHEEP_REFUSAL_GOLDEN.split("=== role: ").skip(1) {
            let (role, output) = block.split_once(" ===\n").expect("golden block header");
            let refusal = parse_stale_driver_refusal(output)
                .unwrap_or_else(|| panic!("no refusal parsed for {role}: {output}"));
            assert_eq!(refusal.role, role);
            assert!(refusal.path.starts_with("/Macs/A.sheepvm/"), "{refusal:?}");
            assert!(
                refusal.recovery.starts_with("/sheep media refresh-driver "),
                "{refusal:?}"
            );
            assert!(refusal.recovery.contains("-refreshed.dsk"), "{refusal:?}");
            let message =
                native_preflight_error("Native NewWorld preflight failed", output.to_string());
            assert!(!message.contains("sheep-refusal"), "{message}");
            assert!(message.contains(&refusal.recovery), "{message}");
            let expected = match role {
                "exchange" => "Removable Disk",
                "system" => "system disk",
                "media" => "boot disk image",
                _ => "out-of-date built-in disk driver",
            };
            assert!(message.contains(expected), "{role}: {message}");
            seen.push(role.to_string());
        }
        assert_eq!(seen, ["exchange", "system", "media", "manual-ata"]);
    }

    pub(crate) fn sheep_output_at(role: &str, path: &str, recovery: &str) -> String {
        // Shape of real `sheep preflight` output: prose first, then the tagged JSON line
        // (sheep writes it with json.dumps(sort_keys=True)).
        let facts = serde_json::json!({
            "code": "stale-ata-driver", "path": path, "recovery": recovery, "role": role,
        });
        format!(
            "sheep: unusable launch storage: exchange disk carries a stale ...\n  Refresh a copy\n\
             sheep-refusal: {facts}"
        )
    }

    pub(crate) fn sheep_output(role: &str) -> String {
        sheep_output_at(
            role,
            "/Macs/A.sheepvm/exchange.dsk",
            "/x/sheep media refresh-driver /Macs/A.sheepvm/exchange.dsk -o /Macs/A.sheepvm/exchange-refreshed.dsk",
        )
    }

    #[test]
    pub(crate) fn shell_quoted_recovery_and_spaced_names_pass_through_verbatim() {
        // P4: sheep shlex-quotes paths with spaces; the app must show that command unaltered.
        let path = "/Users/me/My Macs/Old Mac.sheepvm/exchange disk.dsk";
        let recovery = "'/Applications/Sheep Station.app/sheep' media refresh-driver \
                        '/Users/me/My Macs/Old Mac.sheepvm/exchange disk.dsk' -o \
                        '/Users/me/My Macs/Old Mac.sheepvm/exchange disk-refreshed.dsk'";
        let refusal =
            parse_stale_driver_refusal(&sheep_output_at("exchange", path, recovery)).unwrap();
        assert_eq!(refusal.path, path);
        assert_eq!(refusal.recovery, recovery);
        let message = stale_driver_gui_message(&refusal);
        assert!(
            message.contains("\u{201c}exchange disk.dsk\u{201d}"),
            "{message}"
        );
        assert!(message.ends_with(recovery), "{message}");
    }

    #[test]
    pub(crate) fn disc_insert_preflight_never_rejudges_the_admitted_system_disk() {
        // B2: Insert Disc on a running New Classic Mac, or a legacy combined Mac not yet
        // started since upgrade, must not be refused over device 0's driver.
        let dir = std::env::temp_dir().join(format!("disc-insert-preflight-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let emu = dir.join("SheepShaver");
        std::fs::write(&emu, b"#!/bin/sh\nexit 0\n").unwrap();
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            std::fs::set_permissions(&emu, std::fs::Permissions::from_mode(0o755)).unwrap();
        }
        // Build an ATA-ready system disk; disc_insert=true must skip device-0 driver re-judgement.
        let bare_sys = dir.join("bare-sys.hfs");
        let sys = dir.join("system.dsk");
        let bare_opt = dir.join("bare-data.hfs");
        let opt = dir.join("data.iso");
        let mut sys_bytes = vec![0u8; 24 * 512];
        sys_bytes[..2].copy_from_slice(&0x4c4bu16.to_be_bytes());
        sys_bytes[1024..1026].copy_from_slice(b"BD");
        sys_bytes[1024 + 18..1024 + 20].copy_from_slice(&16u16.to_be_bytes());
        sys_bytes[1024 + 20..1024 + 24].copy_from_slice(&512u32.to_be_bytes());
        sys_bytes[1024 + 28..1024 + 30].copy_from_slice(&4u16.to_be_bytes());
        sys_bytes[1024 + 0x24] = 10;
        sys_bytes[1024 + 0x25..1024 + 0x2f].copy_from_slice(b"SystemDisk");
        sys_bytes[1024 + 92..1024 + 96].copy_from_slice(&2u32.to_be_bytes());
        std::fs::write(&bare_sys, &sys_bytes).unwrap();
        crate::media_ops::wrap_media(&bare_sys, &sys, true, true).unwrap();
        let mut opt_bytes = sys_bytes.clone();
        opt_bytes[..2].fill(0);
        std::fs::write(&bare_opt, &opt_bytes).unwrap();
        crate::media_ops::wrap_media(&bare_opt, &opt, false, true).unwrap();

        let vars = HashMap::from([(
            "NS_SHEEP_ROM_NEWWORLD_922".to_string(),
            "/admitted.rom".to_string(),
        )]);
        let res = crate::native_launcher::preflight_native_newworld(
            &emu,
            Some(opt.to_str().unwrap()),
            None,
            Some(sys.to_str().unwrap()),
            None,
            true,
            None,
            Some(&vars),
        );
        let _ = std::fs::remove_dir_all(&dir);
        assert!(res.is_ok(), "disc-insert preflight unexpectedly failed: {res:?}");
    }

    #[test]
    pub(crate) fn tagged_stale_driver_refusal_becomes_gui_wording() {
        let refusal = parse_stale_driver_refusal(&sheep_output("exchange")).unwrap();
        assert_eq!(refusal.role, "exchange");
        assert_eq!(refusal.path, "/Macs/A.sheepvm/exchange.dsk");
        let message =
            native_preflight_error("Native NewWorld preflight failed", sheep_output("exchange"));
        assert!(!message.contains("preflight failed"), "{message}");
        assert!(!message.contains("sheep-refusal"), "{message}");
        assert!(
            message.contains("Removable Disk \u{201c}exchange.dsk\u{201d}"),
            "{message}"
        );
        assert!(
            message.contains("Disconnect the Removable Disk"),
            "{message}"
        );
        assert!(
            message.contains("-o /Macs/A.sheepvm/exchange-refreshed.dsk"),
            "{message}"
        );

        let system =
            native_preflight_error("Native NewWorld preflight failed", sheep_output("system"));
        assert!(
            system.contains("system disk \u{201c}exchange.dsk\u{201d}"),
            "{system}"
        );
        assert!(
            system.contains("Use an existing Mac OS system disk"),
            "{system}"
        );
        let import = stale_driver_gui_message(
            &parse_stale_driver_refusal(&sheep_output("import-source")).unwrap(),
        );
        assert!(import.contains("will not import it"), "{import}");
        // sheep's NS_M18_ATA_IMAGE refusal (#70 stage 3) has no dedicated arm: pin the fallback.
        let manual = stale_driver_gui_message(
            &parse_stale_driver_refusal(&sheep_output("manual-ata")).unwrap(),
        );
        assert!(
            manual.contains("out-of-date built-in disk driver"),
            "{manual}"
        );
        assert!(manual.contains("use the copy instead"), "{manual}");
        assert!(
            manual.ends_with("-o /Macs/A.sheepvm/exchange-refreshed.dsk"),
            "{manual}"
        );
    }

    #[test]
    pub(crate) fn untagged_or_other_refusals_keep_the_raw_detail() {
        let plain = "sheep: unusable launch storage: exchange disk must be writable".to_string();
        assert_eq!(parse_stale_driver_refusal(&plain), None);
        assert_eq!(
            native_preflight_error("Native NewWorld preflight failed", plain.clone()),
            format!("Native NewWorld preflight failed:\n{plain}")
        );
        // The prose alone, or another tagged code, must never be mistaken for this refusal.
        let other = "stale SheepStation-generated ATA driver\nsheep-refusal: {\"code\": \"other\"}";
        assert_eq!(parse_stale_driver_refusal(other), None);
        assert_eq!(parse_stale_driver_refusal("sheep-refusal: not json"), None);
    }
}

pub(crate) fn run_disc_insert_preflight(
    optical: &str,
    system: &str,
    env_vars: &HashMap<String, String>,
) -> Result<(), String> {
    validate_newworld_env_vars(Some(env_vars))?;
    let _ = selected_product_profile(true, Some(env_vars))?;
    let emulator = find_emulator_binary()?;
    native_launcher::preflight_native_newworld(
        Path::new(&emulator),
        Some(optical),
        None,
        Some(system),
        None,
        true,
        None,
        Some(env_vars),
    )
    .map(|_| ())
}

pub(crate) fn run_native_newworld_preflight(
    optical: Option<&str>,
    target: Option<&str>,
    system: Option<&str>,
    exchange: Option<&str>,
    env_vars: Option<&HashMap<String, String>>,
) -> Result<native_launcher::NativePreflightOutcome, String> {
    validate_newworld_env_vars(env_vars)?;
    let _ = selected_product_profile(true, env_vars)?;
    let emulator = find_emulator_binary()?;
    #[cfg(test)]
    if let Some(hook_dir) = std::env::var_os("NS_TEST_LAUNCH_HOOK_DIR") {
        let _ = std::fs::write(Path::new(&hook_dir).join("preflight-invoked"), b"1");
        return Ok(native_launcher::NativePreflightOutcome::default());
    }
    native_launcher::preflight_native_newworld(
        Path::new(&emulator),
        optical,
        target,
        system,
        exchange,
        false,
        None,
        env_vars,
    )
}

// ------------------------------------------------------------------ writable volumes (#1012)

/// Read timeout for the four volume verbs that enter the guest.
///
/// Each blocks up to 15 s at the emulator's end waiting for the Process Manager idle seam
/// (the mechanism itself costs 24-67 ms there; the rest is slack for a busy guest), and
/// the emulator answers `timeout` itself when the seam does not run in time. So this must
/// OUTLAST that deadline -- cutting it shorter would abandon the reply mid-frame and turn
/// a clean `timeout` outcome into a desynchronised socket.
pub(crate) const VOLUME_RPC_TIMEOUT: std::time::Duration = std::time::Duration::from_secs(20);
/// Read timeout for `VOLUME_LIST`, which does NOT enter the guest.
///
/// It is a read of the emulator's own drive list plus a bounded VCB queue walk, so it
/// answers while the guest is busy and has no idle-seam deadline to wait out. This is the
/// call the Disks pane polls, so it gets a timeout proportionate to what it actually does.
pub(crate) const VOLUME_LIST_TIMEOUT: std::time::Duration = std::time::Duration::from_secs(5);
/// Run one call on this Mac's RPC client WITHOUT holding the supervisor's state lock.
///
/// The lock is taken twice, briefly: once to lend the client out and once to give it back.
/// Holding it across the call itself would freeze every other window's VM-state call for
/// as long as the guest took to answer -- up to twenty seconds for a volume verb, which is
/// a bug in its own right and ten times what the optical path ever holds.
///
/// A call that fails does NOT return the client: the reply may have been abandoned
/// mid-frame, and this socket is the supervisor's single persistent connection, shared
/// with the Console's live-stats channel. Dropping it makes the next `ensure_rpc`
/// reconnect cleanly rather than reading one call's leftovers as the next call's answer.
pub(crate) fn with_borrowed_rpc<T>(
    state: &AppState,
    id: &str,
    call: impl FnOnce(&mut rpc_client::RpcClient) -> Result<T, String>,
) -> Result<Option<T>, String> {
    with_checked_rpc(state, id, |_| Ok(()), call)
}

pub(crate) struct RpcBorrowGuard<'a> {
    pub(crate) state: &'a AppState,
    pub(crate) id: &'a str,
    pub(crate) owner: Arc<AtomicU64>,
    pub(crate) client: Option<rpc_client::RpcClient>,
    pub(crate) succeeded: bool,
}

impl Drop for RpcBorrowGuard<'_> {
    fn drop(&mut self) {
        if let Ok(mut running) = self.state.running.lock() {
            // A replacement process must never inherit the old connection.
            if let Some(vm) = running
                .get_mut(self.id)
                .filter(|vm| Arc::ptr_eq(&vm.run_id, &self.owner))
            {
                vm.rpc_borrowed = false;
                if self.succeeded {
                    vm.rpc = self.client.take();
                }
            }
        }
    }
}

pub(crate) fn with_checked_rpc<T>(
    state: &AppState,
    id: &str,
    check: impl FnOnce(&RunningVm) -> Result<(), String>,
    call: impl FnOnce(&mut rpc_client::RpcClient) -> Result<T, String>,
) -> Result<Option<T>, String> {
    with_checked_rpc_context(state, id, check, |client, ()| call(client))
}

pub(crate) fn with_checked_rpc_context<C, T>(
    state: &AppState,
    id: &str,
    check: impl FnOnce(&RunningVm) -> Result<C, String>,
    call: impl FnOnce(&mut rpc_client::RpcClient, C) -> Result<T, String>,
) -> Result<Option<T>, String> {
    let (client, owner, ctx) = {
        let mut running = state.running.lock().map_err(|e| e.to_string())?;
        let Some(current) = running.get(id) else {
            return Ok(None);
        };
        let ctx = check(current)?;
        ensure_rpc(&mut running, id)?;
        let vm = running.get_mut(id).unwrap();
        vm.rpc_borrowed = true;
        match vm.rpc.take() {
            Some(client) => (client, vm.run_id.clone(), ctx),
            None => {
                vm.rpc_borrowed = false;
                return Ok(None);
            }
        }
    };

    let mut borrow_guard = RpcBorrowGuard {
        state,
        id,
        owner,
        client: Some(client),
        succeeded: false,
    };
    let result = call(
        borrow_guard.client.as_mut().expect("borrowed RPC client"),
        ctx,
    );
    if result.is_ok() {
        borrow_guard.succeeded = true;
    }
    drop(borrow_guard);
    result.map(Some)
}

pub(crate) const HOSTED_OPENGL_ENV: &str = "NS_OPENGL_SPIKE";
pub(crate) const HOSTED_OPENGL_BOOT_MEDIA_ROM: &str = "Hosted OpenGL needs the ROM from this Mac's startup partition. In Mac Settings → ROM & Compatibility, choose Use Boot Media ROM. If SheepStation cannot identify the startup partition, use a disk image with one bootable Mac OS 9.2.2 partition. If you already ran Install Hosted OpenGL, run Restore Apple OpenGL from Guest Tools or the Hosted OpenGL Setup disc.";
pub(crate) fn hosted_opengl_rom_requirement(profile: &VmProfile) -> Option<&'static str> {
    // An override has no partition provenance even if its ROM bytes match v02.28.
    profile
        .rom_override
        .as_deref()
        .filter(|path| !path.is_empty())
        .map(|_| HOSTED_OPENGL_BOOT_MEDIA_ROM)
}

pub(crate) fn require_hosted_opengl_profile_for_host(
    profile: &VmProfile,
    supported_host: bool,
) -> Result<(), String> {
    // Phase 4 qualifies Hosted OpenGL Preview on both native framebuffer
    // routes (Standard Display and SheepStation Display); ATI Rage 128 Pro
    // and Radeon R100 remain excluded.
    let is_hosted_opengl_display = matches!(
        vm::resolve_graphics_adapter(profile)?,
        vm::GraphicsAdapter::Default | vm::GraphicsAdapter::Sheepstation
    );
    if !supported_host
        || !profile.is_installed_newworld()
        || system_architecture::effective(profile) != system_architecture::COHERENT
        || profile
            .os_target
            .as_deref()
            .is_some_and(|target| target != "macos922")
        || !is_hosted_opengl_display
    {
        return Err("Hosted OpenGL requires an installed Mac OS 9.2.2 Mac with Coherent Memory and Standard Display or SheepStation Display on Apple silicon.".into());
    }
    Ok(())
}

pub(crate) fn require_hosted_opengl_profile(profile: &VmProfile) -> Result<(), String> {
    require_hosted_opengl_profile_for_host(
        profile,
        cfg!(all(target_os = "macos", target_arch = "aarch64")),
    )
}

pub(crate) fn apply_hosted_opengl_env(
    profile: &VmProfile,
    binding: Option<&vm::MediaRom>,
    vars: &mut HashMap<String, String>,
) -> Result<(), String> {
    vars.remove(HOSTED_OPENGL_ENV);
    if !profile.hosted_opengl {
        return Ok(());
    }
    require_hosted_opengl_profile(profile)?;
    if vars.contains_key("NS_RESTORE_SNAPSHOT") {
        return Err("Turn off Hosted OpenGL before restoring a saved session.".into());
    }
    verify_hosted_opengl_setting(profile, binding, true)?;
    vars.insert(HOSTED_OPENGL_ENV.into(), "1".into());
    Ok(())
}

pub(crate) fn apply_mcp_guest_agent_env(
    arm_agent: bool,
    vars: &mut HashMap<String, String>,
) -> Result<(), String> {
    vars.remove("NS_GUEST_AGENT_ARM");
    vars.remove("NS_GUEST_AGENT_NONCE");
    if arm_agent {
        let nonce = crate::mcp::auth::generate_guest_agent_nonce()?;
        vars.insert("NS_GUEST_AGENT_ARM".to_string(), "1".to_string());
        vars.insert("NS_GUEST_AGENT_NONCE".to_string(), nonce);
    }
    Ok(())
}

pub(crate) const MCP_UI_INTROSPECTION_ENV: [&str; 3] = [
    "NS_UI_FOREGROUND_SNAPSHOT",
    "NS_UI_PROCESS_CENSUS",
    "NS_UI_PROCESS_CENSUS_GUEST_FULL",
];

pub(crate) fn apply_mcp_ui_introspection_env(
    mcp_enabled: bool,
    vars: &mut HashMap<String, String>,
) {
    if mcp_enabled {
        for key in MCP_UI_INTROSPECTION_ENV {
            vars.insert(key.to_string(), "1".to_string());
        }
    } else {
        // Keep an explicit per-VM debug override of NS_UI_FOREGROUND_SNAPSHOT
        // (DEBUG_ENV_KEYS) when MCP is off, while clearing MCP-only census gates.
        vars.remove("NS_UI_PROCESS_CENSUS");
        vars.remove("NS_UI_PROCESS_CENSUS_GUEST_FULL");
    }
}

pub(crate) fn apply_mcp_launch_env_to_command(
    arm_agent: bool,
    mcp_enabled: bool,
    vars: &mut HashMap<String, String>,
    cmd: &mut Command,
) -> Result<(), String> {
    apply_mcp_guest_agent_env(arm_agent, vars)?;
    apply_mcp_ui_introspection_env(mcp_enabled, vars);
    for key in [
        "NS_GUEST_AGENT_ARM",
        "NS_GUEST_AGENT_NONCE",
        "NS_UI_FOREGROUND_SNAPSHOT",
        "NS_UI_PROCESS_CENSUS",
        "NS_UI_PROCESS_CENSUS_GUEST_FULL",
    ] {
        cmd.env_remove(key);
        if let Some(val) = vars.get(key).filter(|v| !v.is_empty()) {
            cmd.env(key, val);
        }
    }
    Ok(())
}

fn apply_host_webview_launch_env_to_command_with_ambient(
    settings: &crate::host_services::HostServicesConfig,
    vars: &mut HashMap<String, String>,
    cmd: &mut Command,
    ambient_env: impl Fn(&str) -> Option<String>,
) {
    let mut env: Vec<(String, String)> = vars.iter().map(|(k, v)| (k.clone(), v.clone())).collect();
    // Empty NS_WEBVIEW="" is treated as unset (matching ns_host_parse_bool_env),
    // while explicit empty NS_WEBVIEW_PROFILE_ID="" is a meaningful ephemeral override.
    let caller_empty_webview = vars.get("NS_WEBVIEW").is_some_and(String::is_empty);
    if !vars.get("NS_WEBVIEW").is_some_and(|v| !v.is_empty()) {
        if let Some(val) = ambient_env("NS_WEBVIEW").filter(|v| !v.is_empty()) {
            if caller_empty_webview {
                // Ensure an empty caller entry never shadows a non-empty ambient override.
                vars.remove("NS_WEBVIEW");
                cmd.env("NS_WEBVIEW", &val);
            }
            env.push(("NS_WEBVIEW".to_string(), val));
        }
    }
    if !vars.contains_key("NS_WEBVIEW_PROFILE_ID") {
        if let Some(val) = ambient_env("NS_WEBVIEW_PROFILE_ID") {
            env.push(("NS_WEBVIEW_PROFILE_ID".to_string(), val));
        }
    }
    let before_len = env.len();
    crate::host_services::apply_webview_launch_env(settings, &mut env);
    for (k, v) in env.into_iter().skip(before_len) {
        cmd.env(&k, &v);
        vars.insert(k, v);
    }
}

pub(crate) fn apply_host_webview_launch_env_to_command(
    settings: &crate::host_services::HostServicesConfig,
    vars: &mut HashMap<String, String>,
    cmd: &mut Command,
) {
    apply_host_webview_launch_env_to_command_with_ambient(settings, vars, cmd, |k| {
        std::env::var(k).ok()
    });
}

fn apply_hybrid_launch_env_to_command_with_ambient(
    settings: &crate::host_services::HostServicesConfig,
    vars: &mut HashMap<String, String>,
    cmd: &mut Command,
    ambient_env: impl Fn(&str) -> Option<String>,
) {
    // Empty NS_HYBRID="" is treated as unset (matching ns_host_parse_bool_env);
    // never let an empty caller value shadow an ambient override or host config.
    let caller_empty_hybrid = vars.get("NS_HYBRID").is_some_and(String::is_empty);
    if !vars.get("NS_HYBRID").is_some_and(|v| !v.is_empty()) {
        if let Some(val) = ambient_env("NS_HYBRID").filter(|v| !v.is_empty()) {
            if caller_empty_hybrid {
                vars.remove("NS_HYBRID");
                cmd.env("NS_HYBRID", &val);
            }
        } else {
            // Host toggle enables or fails closed to NS_HYBRID=0 against stale `hybrid true` prefs.
            let val = if settings.hybrid.enabled { "1" } else { "0" };
            vars.insert("NS_HYBRID".to_string(), val.to_string());
            cmd.env("NS_HYBRID", val);
        }
    }
    for key in ["NS_HYBRID_APPROVAL_STORE", "NS_HYBRID_KILL_SWITCH"] {
        let caller_empty = vars.get(key).is_some_and(String::is_empty);
        if !vars.get(key).is_some_and(|v| !v.is_empty()) {
            if let Some(val) = ambient_env(key).filter(|v| !v.is_empty()) {
                if caller_empty {
                    vars.remove(key);
                }
                cmd.env(key, &val);
                vars.insert(key.to_string(), val);
            } else if caller_empty {
                vars.remove(key);
                cmd.env_remove(key);
            }
        }
    }
}

pub(crate) fn apply_hybrid_launch_env_to_command(
    settings: &crate::host_services::HostServicesConfig,
    vars: &mut HashMap<String, String>,
    cmd: &mut Command,
) {
    apply_hybrid_launch_env_to_command_with_ambient(settings, vars, cmd, |k| {
        std::env::var(k).ok()
    });
}

/// Fail-closed launch-time environment isolation for disposable Spare Macs (#331).
/// Overrides any ambient, host-global (`host-services.json`), or diagnostic grants so
/// camera, microphone, networking, redirects, automation, clipboard, host shares, and
/// inherited service bridges cannot reach the disposable guest.
pub(crate) fn apply_spare_mac_launch_isolation(
    profile: &VmProfile,
    vars: &mut HashMap<String, String>,
    cmd: &mut Command,
) {
    if !profile.disposable {
        return;
    }
    const FORCED_VALUES: &[(&str, &str)] = &[
        ("NS_WEBCAM", "0"),
        ("NS_SOUND_INPUT", "0"),
        ("NS_SHEEPSSL", "off"),
        ("NS_PRINTER", "off"),
        ("NS_SLIRP_ALLOW_HOST_LOOPBACK", "0"),
        ("NS_WEBVIEW", "0"),
        ("NS_WEBVIEW_ALLOW_LOOPBACK", "0"),
        ("NS_HYBRID", "0"),
        ("NS_SEAMLESS", "0"),
    ];
    for &(key, val) in FORCED_VALUES {
        vars.insert(key.to_string(), val.to_string());
        cmd.env(key, val);
    }
    vars.insert("NS_WEBVIEW_PROFILE_ID".to_string(), String::new());
    cmd.env("NS_WEBVIEW_PROFILE_ID", "");

    const REMOVED_KEYS: &[&str] = &[
        "NS_WEBCAM_TEST_PATTERN",
        "NS_SOUNDIN_TEST_TONE",
        "NS_SHEEPSSL_SIMPLIFY",
        "NS_SHEEPSSL_DIR",
        "NS_PRINTER_DIR",
        "NS_PRINTER_GS_DIR",
        "NS_HYBRID_APPROVAL_STORE",
        "NS_HYBRID_KILL_SWITCH",
        "NS_GUEST_AGENT_ARM",
        "NS_GUEST_AGENT_NONCE",
        "NS_UI_FOREGROUND_SNAPSHOT",
        "NS_UI_PROCESS_CENSUS",
        "NS_UI_PROCESS_CENSUS_GUEST_FULL",
        "NS_STATION_INBOX",
        "NS_EXTFS_SINGLE_DISK_OWNER",
        "NS_EXTFS_DISK_UNIT62",
        "NS_2853_ETHER_NDRV",
        "NS_2853_GUEST_IMPORTS",
        "NS_2853_PCI_PEF",
        "NS_PK_ETHER",
        "NS_UNCLASSIC_DIR",
        "NS_UNCLASSIC_PAIR",
        "NS_UNCLASSIC_SOCKET",
        "NS_CLIPBOARD_PASTEBOARD_NAME",
    ];
    for &key in REMOVED_KEYS {
        vars.remove(key);
        cmd.env_remove(key);
    }
}

pub(crate) fn verify_hosted_opengl_setting(
    profile: &VmProfile,
    binding: Option<&vm::MediaRom>,
    enabled: bool,
) -> Result<(), String> {
    if let Some(reason) = hosted_opengl_rom_requirement(profile) {
        return Err(reason.into());
    }
    let rom = binding
        .filter(|rom| rom.family == "v02.28")
        .ok_or("Hosted OpenGL requires the universal Mac OS 9.2.2 ROM (v02.28).")?;
    let disk = media_rom_source(profile)?;
    let partition = if profile.is_native_separate_newworld() {
        rom.partition_index
    } else {
        profile.active_boot_partition
    }
    .ok_or("Hosted OpenGL needs a verified startup partition.")?;

    // The resolved ROM must name this exact startup partition. A standalone ROM
    // or a ROM extracted from a second System Folder cannot prove which library will load.
    let source = std::fs::canonicalize(&rom.source_path).ok();
    if rom.partition_index != Some(partition)
        || source.is_none()
        || source != std::fs::canonicalize(disk).ok()
    {
        return Err(
            "Use the ROM discovered on this Mac's startup partition for Hosted OpenGL.".into(),
        );
    }
    let library = guest_tools::open_gl_startup_library(Path::new(disk), partition)
        .map_err(|detail| format!("Hosted OpenGL could not verify the startup disk. {detail}"))?;
    match (enabled, library) {
        (true, guest_tools::OpenGlStartupLibrary::Hosted)
        | (false, guest_tools::OpenGlStartupLibrary::Apple) => Ok(()),
        (true, _) => Err(
            "The active OpenGLLibrary does not match the SheepRazor 0.2.2 release. Run Install Hosted OpenGL in this Mac and shut it down, or switch the preview off to use Apple OpenGL.".into()
        ),
        (false, _) => Err(
            "Restore Apple OpenGL in this Mac, then shut it down before switching the preview off.".into()
        ),
    }
}

pub(crate) fn require_no_suspended_snapshot_for_adapter_change(id: &str) -> Result<(), String> {
    let root = snapshots::snapshots_root(&vm::vm_dir_for(id));
    if snapshots::has_suspended_snapshot(&root)? {
        return Err(
            "Cannot change the graphics adapter while this Mac is suspended. \
             Resume and shut down this Mac, or delete its Suspended snapshot first."
                .to_string(),
        );
    }
    Ok(())
}

pub(crate) fn set_graphics_adapter_stopped_with_lock(
    id: &str,
    adapter: vm::GraphicsAdapter,
    remember: Option<bool>,
    _storage: &vm::StorageLock,
) -> Result<vm::VmProfile, String> {
    require_no_suspended_snapshot_for_adapter_change(id)?;
    let profile = vm::get_profile(id)?;
    if adapter.requires_newworld() && profile.machine_target != "newworld" {
        return Err(match adapter {
            vm::GraphicsAdapter::Sheepstation => {
                "SheepStation Display is available only for NewWorld Macs.".to_string()
            }
            _ => "Native ATI graphics is available only for NewWorld Macs.".to_string(),
        });
    }
    let outgoing = vm::resolve_graphics_adapter(&profile).ok();
    if profile.hosted_opengl && outgoing != Some(adapter) {
        return Err("Turn off Hosted OpenGL before changing the display adapter.".into());
    }
    let prefs_path = vm::vm_dir_for(id).join("prefs");
    let mut pf = prefs::load_prefs(&prefs_path)?;
    let current_screen = pf.get("screen").unwrap_or(&profile.screen).to_string();
    let mut next_adapter_screens = profile.graphics_adapter_screens.clone();
    let next_screen = vm::transition_adapter_geometries(
        outgoing,
        adapter,
        &current_screen,
        &mut next_adapter_screens,
    );
    let mut prefs_dirty = false;
    if let Some(ref resolved_screen) = next_screen {
        if pf.get("screen") != Some(resolved_screen.as_str()) {
            pf.set("screen", resolved_screen);
            prefs_dirty = true;
        }
    }
    // R100 has no qualified live mode contract. Rage128Ps and SheepStation Display
    // support Follow Window Size and preserve the user's Follow preference.
    if adapter == vm::GraphicsAdapter::R100 && pf.get("dynamic_resize") == Some("true") {
        pf.set("dynamic_resize", "false");
        prefs_dirty = true;
    }
    if prefs_dirty {
        prefs::save_prefs(&prefs_path, &pf)?;
    }
    vm::update_metadata(id, |mac| {
        adapter.apply_to_profile(mac);
        mac.graphics_adapter_screens = next_adapter_screens.clone();
        if let Some(ref resolved_screen) = next_screen {
            mac.screen = resolved_screen.clone();
        }
        if let Some(remember) = remember {
            mac.graphics_choice_remembered = remember;
        }
    })?;
    vm::get_profile(id)
}

/// Store a SheepSSL choice (`auto`, `on` or `off`) for a shut-down Mac: the acceptance seam's
/// writer. It applies the same validation, enable check and prefs policy as Mac Settings, under
/// the Mac's storage lock (which refuses a Mac with a live launch lease).
pub(crate) fn set_sheepssl_stopped(id: &str, choice: &str) -> Result<VmProfile, String> {
    validate_vm_setting_value(SHEEPSSL_PREF, choice)?;
    let _storage = vm::lock_storage(id)?;
    let profile = vm::get_profile(id)?;
    let prefs_path = vm::vm_dir_for(id).join("prefs");
    let mut pf = prefs::load_prefs(&prefs_path)?;
    check_sheepssl_enable(choice, &pf, sheepssl_engine_built)?;
    apply_vm_setting_policy(&mut pf, &profile.machine_target, SHEEPSSL_PREF, choice);
    prefs::save_prefs(&prefs_path, &pf)?;
    vm::sync_profile_from_prefs(id)?;
    vm::get_profile(id)
}

/// Store a "Simplify modern web pages" choice for a shut-down Mac: the acceptance seam's writer
/// (#47), with the same validation, enable check and prefs policy as Mac Settings.
pub(crate) fn set_sheepssl_simplify_stopped(id: &str, choice: &str) -> Result<VmProfile, String> {
    validate_vm_setting_value(SHEEPSSL_SIMPLIFY_PREF, choice)?;
    let _storage = vm::lock_storage(id)?;
    let profile = vm::get_profile(id)?;
    let prefs_path = vm::vm_dir_for(id).join("prefs");
    let mut pf = prefs::load_prefs(&prefs_path)?;
    check_sheepssl_simplify_enable(choice, &pf, sheepssl_simplify_engine_built)?;
    apply_vm_setting_policy(
        &mut pf,
        &profile.machine_target,
        SHEEPSSL_SIMPLIFY_PREF,
        choice,
    );
    prefs::save_prefs(&prefs_path, &pf)?;
    vm::sync_profile_from_prefs(id)?;
    vm::get_profile(id)
}

pub(crate) fn apply_vm_setting_policy(
    pf: &mut prefs::PrefsFile,
    machine_target: &str,
    key: &str,
    value: &str,
) {
    if key == SHEEPSSL_PREF {
        vm::apply_sheepssl_choice(pf, value);
        return;
    }
    if key == SHEEPSSL_SIMPLIFY_PREF {
        vm::apply_sheepssl_simplify_choice(pf, value);
        return;
    }
    if key == printer::PRINTER_PREF {
        pf.remove_all(printer::PRINTER_PREF);
        if let Ok(on) = printer::parse_printer_choice(value) {
            pf.set(printer::PRINTER_PREF, if on { "on" } else { "off" });
        }
        return;
    }
    if key == printer::PRINTER_DIR_PREF {
        pf.remove_all(printer::PRINTER_DIR_PREF);
        if let Ok(Some(valid)) = printer::validate_printer_dir(value) {
            pf.set(printer::PRINTER_DIR_PREF, &valid);
        }
        return;
    }
    if matches!(key, "ramsize" | "mousebus" | "usbmouse16bit") {
        pf.remove_all(key);
    }
    if key == "cpuclock" {
        // Absent key lets the emulator's default 900 MHz apply cleanly;
        // deduplicate any prior manual entries before writing an explicit MHz.
        pf.remove_all(key);
        if !value.is_empty() && value != "0" {
            pf.set(key, value);
        }
        return;
    }
    if key == "cpuspeed" {
        pf.remove_all(key);
        if !value.is_empty() && value != "100" {
            pf.set(key, value);
        }
        return;
    }
    if key == "seamless" {
        // Persist `seamless true` only when explicitly enabled; keep default-off
        // prefs unchanged otherwise so legacy snapshots/profiles stay untouched.
        pf.remove_all("seamless");
        if value == "true" {
            pf.set("seamless", "true");
        }
        return;
    }
    if key == "soundin" {
        pf.remove_all("soundin");
        if value == "true" {
            pf.set("soundin", "true");
        }
        return;
    }
    if key == "soundindevice" {
        pf.remove_all("soundindevice");
        if !value.is_empty() {
            pf.set("soundindevice", value);
        }
        return;
    }
    if key == "camera_enabled" {
        pf.remove_all("camera");
        if value == "true" {
            pf.set("camera", "true");
        }
        return;
    }
    if key == "camera_device" {
        pf.remove_all("cameradevice");
        if !value.is_empty() {
            pf.set("cameradevice", value);
        }
        return;
    }
    pf.set(key, value);
    if machine_target == "newworld"
        && key == "ether"
        && (value == "vde" || value.starts_with("vde:"))
    {
        // A new NAT profile starts in Fast mode because NAT cannot expose an
        // AppleTalk router. VDE can, so changing backends must also restore
        // Apple's discovery window; otherwise one innocent network change
        // would leave AppleTalk silently unreliable. The user may explicitly
        // choose Fast again afterwards if that VDE network does not use it.
        pf.set("fastappletalk", "false");
    }
}

pub(crate) fn validate_vm_setting_value(key: &str, value: &str) -> Result<(), String> {
    match key {
        SHEEPSSL_PREF => vm::parse_sheepssl_choice(value).map(|_| ()),
        SHEEPSSL_SIMPLIFY_PREF => vm::parse_sheepssl_simplify_choice(value).map(|_| ()),
        printer::PRINTER_PREF => printer::parse_printer_choice(value).map(|_| ()),
        printer::PRINTER_DIR_PREF => printer::validate_printer_dir(value).map(|_| ()),
        "ethernet_adapter" => match value {
            "gmac" | "host-call" => Ok(()),
            _ => Err("Unknown Ethernet adapter.".into()),
        },
        "mousebus" => match value {
            "auto" | "usb" | "adb" => Ok(()),
            _ => Err("Unknown mouse connection.".into()),
        },
        "usbmouse16bit" => match value {
            "true" | "false" => Ok(()),
            _ => Err("Choose 16-bit or 8-bit USB mouse movement.".into()),
        },
        "mousegrabscale" => {
            let percent = value.parse::<u16>().map_err(|_| {
                "Captured mouse speed must be a whole-number percentage.".to_string()
            })?;
            if !(25..=400).contains(&percent) {
                return Err("Captured mouse speed must be between 25% and 400%.".to_string());
            }
            Ok(())
        }
        "altivec" => match value {
            "true" | "false" => Ok(()),
            _ => Err("AltiVec setting must be 'true' or 'false'.".to_string()),
        },
        "seamless" => match value {
            "true" | "false" => Ok(()),
            _ => Err("Seamless mode setting must be 'true' or 'false'.".to_string()),
        },
        "soundin" => match value {
            "true" | "false" => Ok(()),
            _ => Err("Microphone setting must be 'true' or 'false'.".to_string()),
        },
        "camera_enabled" => match value {
            "true" | "false" => Ok(()),
            _ => Err("Camera setting must be 'true' or 'false'.".to_string()),
        },
        "soundindevice" | "camera_device" => {
            if value.contains('\n') || value.contains('\r') {
                return Err("Media device name cannot contain line breaks.".to_string());
            }
            Ok(())
        }
        "cpuclock" => {
            if value.is_empty() || value == "0" {
                return Ok(());
            }
            let mhz = value
                .parse::<u16>()
                .map_err(|_| "Reported CPU speed must be a whole number in MHz.".to_string())?;
            if !(100..=2000).contains(&mhz) {
                return Err("Reported CPU speed must be between 100 MHz and 2000 MHz.".to_string());
            }
            Ok(())
        }
        "cpuspeed" => {
            if value.is_empty() {
                return Ok(());
            }
            let pct = value
                .parse::<i32>()
                .map_err(|_| "CPU speed limit must be a whole-number percentage.".to_string())?;
            if !(1..=100).contains(&pct) {
                return Err("CPU speed limit must be between 1% and 100%.".to_string());
            }
            Ok(())
        }
        _ => Ok(()),
    }
}

pub(crate) fn validate_display_setting_combination(
    key: &str,
    value: &str,
    r100_graphics: bool,
    _current_dynamic_resize: Option<&str>,
) -> Result<(), String> {
    if key == "dynamic_resize" && value == "true" && r100_graphics {
        return Err("Follow Window Size is unavailable with the experimental Radeon R100 adapter; select ATI Rage 128 Pro or Standard Display.".to_string());
    }
    Ok(())
}

/// The Virtual Memory launch variable, taken from the manifest (#2503, #3451).
///
/// The manifest's `guest_virtual_memory` owns it, so any value arriving in the caller's launch
/// variables is scrubbed first -- the same rule as the graphics and host-3D selectors above.
/// Without the scrub a stale overlay from the old webview store could boot Virtual Memory On
/// while Mac Settings says Off, and vice versa. The three stored meanings map to the emulator's
/// `NS_M18_GUEST_VM_OFF` contract (SheepShaver reads it; #3451 item A owns the default):
/// - `None`, Follow Mac OS: write nothing, so the emulator's scoped default applies
///   (guest-controlled on exact v02.28 NewWorld + Coherent at 128/256/512 MiB, hybrid elsewhere).
/// - `Some(true)`, On: `NS_M18_GUEST_VM_OFF=0` (guest-controlled, explicit).
/// - `Some(false)`, Off: `NS_M18_GUEST_VM_OFF=1` (hybrid, explicit opt-out). The emulator treats
///   every value other than `0` as off, before and after #3451, so `1` cannot be misread.
/// Callers pass `None` for an Old World or New Classic launch so neither ever carries a value.
/// `NS_M18_VECTOR_LANE` was the second key of the old pair; #2210 deleted that lane, so the key
/// is no longer written but IS still scrubbed, so a stale overlay cannot carry it into a launch.
pub(crate) fn apply_guest_vm_env(
    choice: Option<bool>,
    env_vars: &mut std::collections::HashMap<String, String>,
) {
    env_vars.remove("NS_M18_GUEST_VM_OFF");
    env_vars.remove("NS_M18_VECTOR_LANE"); // retired #2210; scrub stale overlays only
    match choice {
        Some(true) => {
            env_vars.insert("NS_M18_GUEST_VM_OFF".to_string(), "0".to_string());
        }
        Some(false) => {
            env_vars.insert("NS_M18_GUEST_VM_OFF".to_string(), "1".to_string());
        }
        None => {}
    }
}

/// Parse a Virtual Memory value from the Settings UI or the acceptance CLI into its stored form
/// (#3451): `auto` is Follow Mac OS (absence), `on` is `Some(true)`, `off` is `Some(false)`.
pub(crate) fn parse_guest_virtual_memory(value: &str) -> Result<Option<bool>, String> {
    match value {
        "auto" => Ok(None),
        "on" => Ok(Some(true)),
        "off" => Ok(Some(false)),
        _ => Err("Virtual Memory must be 'auto', 'on' or 'off'.".to_string()),
    }
}

/// Persist the Virtual Memory setting. The running check lives in the command (it needs the
/// supervisor state); this half is the manifest rule, separated so it is testable.
pub(crate) fn set_guest_virtual_memory(id: &str, value: &str) -> Result<(), String> {
    vm::set_guest_virtual_memory(id, parse_guest_virtual_memory(value)?)
}

/// Push the manifest's `auto_confirm_repair` choice into the emulator launch environment.
///
/// `None` (unset pre-existing Mac) leaves the key absent so the emulator's `autorepair` pref /
/// default decides. Both `Some(true)` and `Some(false)` emit `NS_AUTO_CONFIRM_REPAIR` explicitly
/// (`"1"` vs `"0"`): leaving `Some(true)` unset would let an inherited `autorepair false` line in
/// `prefs` (`SheepShaver/src/disk_repair.cpp`) silently override the user's manifest choice.
pub(crate) fn apply_auto_confirm_repair_env(
    auto_confirm_repair: Option<bool>,
    env_vars: &mut std::collections::HashMap<String, String>,
) {
    match auto_confirm_repair {
        Some(true) => {
            env_vars.insert("NS_AUTO_CONFIRM_REPAIR".to_string(), "1".to_string());
        }
        Some(false) => {
            env_vars.insert("NS_AUTO_CONFIRM_REPAIR".to_string(), "0".to_string());
        }
        None => {}
    }
}

/// Arm the supplementary `.Disk` driver for an installed Mac or a preflighted import.
/// The driver starts empty when no launch volume is available, so runtime attach
/// still works. Startup Work is verified before it enters the launch environment;
/// later volumes use RPC. Shared Folder's unit-62 choice is made only after the
/// native installed boot has resolved its ROM and enforced its prefs.
pub(crate) fn apply_writable_volumes_env(
    id: &str,
    profile: &VmProfile,
    resolved_rom_family: Option<&str>,
    env_vars: &mut std::collections::HashMap<String, String>,
) -> Result<(), String> {
    apply_writable_volumes_env_with_verifier(id, profile, resolved_rom_family, env_vars, |image| {
        volumes::verify_native_hfsplus(image)
    })
}

pub(crate) fn apply_writable_volumes_env_with_verifier(
    id: &str,
    profile: &VmProfile,
    resolved_rom_family: Option<&str>,
    env_vars: &mut std::collections::HashMap<String, String>,
    verify: impl FnOnce(&Path) -> Result<(), String>,
) -> Result<(), String> {
    let can_use_writable_volumes = vm::writable_volumes_reason(profile).is_none();
    // An imported system already passed media preflight. Its first boot changes
    // target-pending to installed at Finder, after the driver must have been armed.
    // Arm only the empty driver on this exact product path. The installer and any
    // persisted launch volumes still require the existing installed-state checks.
    let first_supported_import_boot = profile.is_native_separate_newworld()
        && profile.newworld_boot_role.as_deref() == Some(vm::NEWWORLD_BOOT_TARGET_PENDING)
        && profile.system_disk_import.is_some()
        && profile
            .system_disk
            .as_deref()
            .is_some_and(|path| !path.is_empty())
        && native_target::NativeTarget::declared(profile.os_target.as_deref())
            == Ok(native_target::NativeTarget::MacOs922)
        && resolved_rom_family == Some("v02.28");
    if !can_use_writable_volumes && !first_supported_import_boot {
        return Ok(());
    }
    let startup_volume = can_use_writable_volumes
        .then(|| first_launch_writable_volume(&vm::vm_dir_for(id), profile))
        .flatten();
    if let Some(volume) = startup_volume {
        // A persisted record names mutable host bytes, not an admission receipt. Recheck the
        // exact selected image before publishing any launch variable so post-record tampering
        // cannot reach the guest and a failed check leaves no partial image/RO environment.
        if !env_vars.contains_key("NS_M18_DISK_CLASSIC_IMAGE") {
            verify(Path::new(&volume.path))?;
        }
        env_vars
            .entry("NS_M18_DISK_CLASSIC_IMAGE".to_string())
            .or_insert_with(|| volume.path.clone());
        if volume.read_only {
            env_vars
                .entry("NS_M18_DISK_CLASSIC_RO".to_string())
                .or_insert_with(|| "1".to_string());
        }
    }
    // Keep the backend available for later Work attach even when it starts empty.
    // The installed native boot's Shared Folder policy chooses the single unit-62
    // owner when eligible; other paths retain the engine's existing slot policy.
    env_vars
        .entry("NS_M18_DISK_CLASSIC".to_string())
        .or_insert_with(|| "1".to_string());
    Ok(())
}

pub(crate) fn first_launch_writable_volume<'a>(
    vm_dir: &Path,
    profile: &'a VmProfile,
) -> Option<&'a vm::WritableVolume> {
    let attachable: Vec<&vm::WritableVolume> = profile
        .writable_volumes
        .iter()
        .filter(|volume| volume_attachable_at_launch(vm_dir, volume))
        .collect();
    // Prefer the Work Disk: it is the volume the user expects to always be there.
    attachable
        .iter()
        .copied()
        .find(|volume| volume.kind == vm::WRITABLE_VOLUME_WORK_DISK)
        .or_else(|| attachable.first().copied())
}

pub(crate) fn volume_attachable_at_launch(vm_dir: &Path, volume: &vm::WritableVolume) -> bool {
    volume.attach_at_start
        && !volume.session_only
        && !volume.is_handed_over()
        && !volume.host_ownership_uncertain
        && !volumes::has_native_recovery_state(vm_dir, Path::new(&volume.path))
}

pub(crate) fn require_exchange_disk_attachable_at_launch(
    vm_dir: &Path,
    exchange: &Path,
) -> Result<(), String> {
    if volumes::has_native_recovery_state(vm_dir, exchange)
        || volumes::has_native_recovery_state(vm_dir, &vm_dir.join(".exchange.dsk.importing"))
    {
        return Err(
            "This Mac's Exchange Disk is quarantined because an interrupted host transfer did not confirm its last detach. Retry an Exchange file import or export while this Mac is stopped (or quit SheepStation and detach the image in Disk Utility) before starting this Mac."
                .to_string(),
        );
    }
    Ok(())
}

/// Select one missing volume through the same ownership interlock used at launch.
/// Polling is a second presentation route, so a quarantine bit or crash-retained native
/// state must make the record ineligible even when the driver is open and no safe disk exists.
pub(crate) fn pending_volume_for_poll<'a>(
    vm_dir: &Path,
    profile: &'a VmProfile,
    current: &volumes::VolumeListing,
) -> Option<&'a vm::WritableVolume> {
    if !current.driver_open || profile.os93_setup.is_some() {
        return None;
    }
    // Wait for the launch-env volume (NS_M18_DISK_CLASSIC_IMAGE) to finish its asynchronous
    // Control(65)/PostEvent guest mount before runtime RPC PBMountVol attaches a 2nd drive.
    if let Some(first) = first_launch_writable_volume(vm_dir, profile) {
        if current.volumes.iter().any(|entry| {
            entry.path == first.path
                && entry.installed
                && entry.mount_state != volumes::MOUNT_STATE_MOUNTED
        }) {
            return None;
        }
    }
    profile.writable_volumes.iter().find(|record| {
        volume_attachable_at_launch(vm_dir, record)
            && !current
                .volumes
                .iter()
                .any(|entry| entry.path == record.path && entry.installed)
    })
}

pub(crate) fn route_pending_volume_poll(
    vm_dir: &Path,
    profile: &VmProfile,
    current: &volumes::VolumeListing,
    mut attach: impl FnMut(&vm::WritableVolume) -> Result<(), String>,
) -> bool {
    pending_volume_for_poll(vm_dir, profile, current).is_some_and(|record| attach(record).is_ok())
}

// Optional metadata callbacks cannot return their failure to the invoking UI.
// Keep the actual failed publication visible in the existing Inspector warning
// lane and log instead of silently treating a callback's save as completed.
pub(crate) fn record_background_manifest_result<T>(
    id: &str,
    operation: &str,
    result: Result<T, String>,
    inspector: &Arc<Mutex<HashMap<String, VmInspectorState>>>,
    log: Option<&mut std::fs::File>,
) -> Option<T> {
    match result {
        Ok(value) => Some(value),
        Err(error) => {
            let warning = format!("[WARN] Library update for {id} ({operation}) failed: {error}");
            eprintln!("{warning}");
            if let Some(file) = log {
                use std::io::Write;
                let _ = writeln!(file, "{warning}");
            }
            if let Ok(mut states) = inspector.lock() {
                let state = states.entry(id.into()).or_default();
                state.signals.push(VmSignal {
                    kind: "WARN".into(),
                    payload: warning.clone(),
                });
                if state.signals.len() > 100 {
                    state.signals.remove(0);
                }
                state.log_tail.push(warning);
                if state.log_tail.len() > 200 {
                    state.log_tail.remove(0);
                }
            }
            None
        }
    }
}

/// The user-facing sentence for a launch the native-NVRAM admission refused (#2681).
///
/// A bound, enabled Mac can retain its current PRAM by turning Remember PRAM settings off,
/// or archive it and select a fresh device with Reset PRAM. Each action still applies its
/// own custody guards: naming the choices does not promise every refusal can be repaired.
/// Keep the internal detail for support. Off and unbound Macs retain the original text,
/// because these native-On remedies do not apply to them.
pub(crate) fn native_nvram_refusal_message(profile: &VmProfile, detail: &str) -> String {
    if profile.native_nvram_device.is_some() && !profile.native_nvram_disabled {
        format!(
            "{NATIVE_NVRAM_REFUSAL_HEADLINE} {NATIVE_NVRAM_REFUSAL_REMEDY}\n\nDetails: {detail}"
        )
    } else {
        detail.to_string()
    }
}
pub(crate) const NATIVE_NVRAM_REFUSAL_HEADLINE: &str =    "This Mac's PRAM can't be used right now (it was not created completely, is missing or damaged, or belongs to another Mac).";
pub(crate) const NATIVE_NVRAM_REFUSAL_REMEDY: &str =    "In Mac Settings -> PRAM, turn off Remember PRAM settings to start with standard settings and keep your saved PRAM. Or choose Reset PRAM... to archive the old settings and start fresh.";
/// Engine-side refusal marker (nvram_native_wire.cpp `refuse`). Printed whatever the
/// diagnostics switch says, so the app can name the remedy when the emulator stops early.
pub(crate) const NATIVE_NVRAM_ENGINE_REFUSED: &str = "[NVRAM-NATIVE-WIRE] REFUSED";
/// Whether this launch restores a session that was saved without an NVRAM device.
///
/// Technical: the engine refuses such a state while the device is attached, so a Mac that got
/// its device later could restore nothing it saved before. That one session therefore runs as
/// with Remember PRAM settings off: the store is neither read nor written, and saving the
/// session again gives another state without NVRAM banks. The next cold start attaches the
/// device again. A state that cannot be read for certain keeps the device, so the engine
/// refuses it exactly as before.
/// Not covered: a state saved WITH the device on a Mac that is now Off. The engine refuses it,
/// and turning the setting on again is the remedy.
fn restores_without_nvram(env_vars: Option<&HashMap<String, String>>, restoring: bool) -> bool {
    restoring
        && env_vars
            .and_then(|vars| vars.get("NS_RESTORE_SNAPSHOT"))
            .is_some_and(|dir| snapshot_state::saved_with_native_nvram(Path::new(dir)) == Ok(false))
}

/// Tell the user, once per event, that a start turned Remember PRAM settings on or could not.
/// The Library turns this into words (`nativeNvramStartNotice`); without an app (acceptance
/// CLI) it is one more JSON line for the caller.
pub(crate) fn report_nvram_at_start(
    app: Option<&tauri::AppHandle>,
    profile: &VmProfile,
    outcome: &vm::NvramAtStart,
) {
    let reason = match outcome {
        vm::NvramAtStart::Unchanged => return,
        vm::NvramAtStart::TurnedOn => None,
        vm::NvramAtStart::Failed(reason) => {
            eprintln!("[WARN] Remember PRAM settings stays off for '{}': {reason}", profile.id);
            Some(reason.as_str())
        }
    };
    let payload = serde_json::json!({
        "id": profile.id, "name": profile.name, "error": reason, "setup": profile.os93_setup.is_some(),
    });
    match app {
        Some(app) => {
            let _ = app.emit(NATIVE_NVRAM_AT_START_EVENT, payload);
        }
        None => acceptance_emit(serde_json::json!({
            "event": "nativeNvramAtStart", "profile": profile, "error": reason,
        })),
    }
}
pub(crate) const NATIVE_NVRAM_AT_START_EVENT: &str = "native-nvram-at-start";

/// A native-NVRAM launch is admitted only on native separate 9.2.2 storage (#2681, #3360).
///
/// Technical: #3411 qualified native NVRAM bank checkpointing across same-process Restart
/// via `native_wire_reset_for_restart()`, and #3360 Stage 3 retired the legacy exit-75
/// relaunch path.
///
/// This does not certify the installer-boot role, which S3-S5 did not measure; the engine's
/// own admission still applies there.
pub(crate) fn require_native_nvram_launch_shape(
    profile: &VmProfile,
    _env_vars: Option<&HashMap<String, String>>,
) -> Result<(), String> {
    if !profile.is_native_separate_newworld() {
        return Err(
            "Cannot start this native-NVRAM Mac: native NVRAM needs New World separate storage."
                .into(),
        );
    }
    Ok(())
}

/// Append the typed native-NVRAM handoff directly to the emulator command.
///
/// The descriptor is a dedicated FD>=64 duplicate of THIS Mac's held storage lease
/// (`inherit_for_command`), passed directly to the spawned `SheepShaver` child.
/// Same-PID Restart keeps that single process and its retained lease, so ownership is continuous.
pub(crate) fn append_native_nvram_handoff(
    cmd: &mut Command,
    native: &nvram_ownership::NativeLaunch,
    lease: &vm::StorageLock,
) -> Result<(), String> {
    let fd = lease
        .inherit_for_command(cmd)
        .map_err(|e| format!("Cannot hand this Mac's NVRAM lock to the emulator: {e}"))?;
    cmd.env("NS_NVRAM_NATIVE_WIRE", "1")
        .args(native.engine_args(fd));
    Ok(())
}

pub(crate) fn spawn_vm(
    id: &str,
    env_vars: Option<std::collections::HashMap<String, String>>,
    inspector: &Arc<Mutex<HashMap<String, VmInspectorState>>>,
    other_running: &HashMap<String, RunningVm>,
    app: Option<tauri::AppHandle>,
    next_run_id: &Arc<AtomicU64>,
) -> Result<RunningVm, String> {
    spawn_vm_with_companion(
        id,
        env_vars,
        inspector,
        other_running,
        app,
        next_run_id,
        None,
        false,
    )
}

pub(crate) fn spawn_vm_with_companion(
    id: &str,
    env_vars: Option<std::collections::HashMap<String, String>>,
    inspector: &Arc<Mutex<HashMap<String, VmInspectorState>>>,
    other_running: &HashMap<String, RunningVm>,
    app: Option<tauri::AppHandle>,
    next_run_id: &Arc<AtomicU64>,
    companion: Option<unclassic_mac::Session>,
    skip_unclassic_disk: bool,
) -> Result<RunningVm, String> {
    let other_running_ids: Vec<String> = other_running.keys().cloned().collect();
    spawn_vm_with_companion_and_ids(
        id,
        LaunchEnv::Boot(env_vars),
        inspector,
        &other_running_ids,
        app,
        next_run_id,
        companion,
        skip_unclassic_disk,
    )
}

// Only the snapshot command has validated the bundle and staged disk swaps.
// Generic launch IPC and developer settings must never opt into that path.
pub(crate) enum LaunchEnv {
    Boot(Option<HashMap<String, String>>),
    Restore(HashMap<String, String>),
}

impl LaunchEnv {
    pub(crate) fn checked(self) -> Result<Option<HashMap<String, String>>, String> {
        match self {
            Self::Boot(Some(vars)) if vars.contains_key("NS_RESTORE_SNAPSHOT") => {
                Err("Use Restore or Resume to open a saved session.".into())
            }
            Self::Boot(vars) => Ok(vars),
            Self::Restore(vars) => Ok(Some(vars)),
        }
    }
}

pub(crate) fn spawn_vm_with_companion_and_ids(
    id: &str,
    launch: LaunchEnv,
    inspector: &Arc<Mutex<HashMap<String, VmInspectorState>>>,
    other_running_ids: &[String],
    app: Option<tauri::AppHandle>,
    next_run_id: &Arc<AtomicU64>,
    companion: Option<unclassic_mac::Session>,
    skip_unclassic_disk: bool,
) -> Result<RunningVm, String> {
    let restoring = matches!(&launch, LaunchEnv::Restore(_));
    let env_vars = launch.checked()?;
    let storage_lock = vm::lock_storage(id)?;
    storage_lock
        .owns_bundle(&vm::vm_dir_for(id))
        .map_err(|e| format!("Storage reservation cannot be reused: {e}"))?;
    // Resolve interrupted setting edits and SheepPkg v2 transactions, and scrub any stale
    // session-only disks left by a crash or Force Stop before reading launch profile state
    // or attaching volumes.
    software_update::recover_before_start(id, &storage_lock)?;
    package_install::recover_before_start(id, &storage_lock)?;
    // #3757: clear leftovers from interrupted teardown before the ROM can try to boot them.
    // On snapshot Restore, skip pruning optical media so pre-launch retained `atapi0`
    // state is resolved from the snapshot manifest rather than cleared here.
    let pruned_volumes = vm::prune_session_only_volumes_with_lock(id, &storage_lock)?;
    let mut profile = if restoring {
        pruned_volumes
    } else {
        prune_session_optical_media(pruned_volumes)?
    };
    if restoring && profile.os93_setup.is_some() {
        return Err("Finish 9.3 setup before restoring a saved session.".into());
    }
    vm::clear_unfinished_native_nvram(&profile, &storage_lock);
    // #2681: qualified typed admission replaces the former blanket legacy-only guard. An
    // unbound profile gets exactly that guard (any native namespace still refuses); a Mac
    // with a device must present its own canonical device and launches only with the typed
    // handoff appended below. Clone/restore guards are unchanged.
    let mut native_nvram = nvram_ownership::admit_profile_launch(
        &vm::vm_dir_for(id),
        profile.native_nvram_device.as_deref(),
        profile.native_nvram_disabled || restores_without_nvram(env_vars.as_ref(), restoring),
    )
    .map_err(|detail| native_nvram_refusal_message(&profile, &detail))?;
    // #2871/#2851: the per-Mac system architecture. New Classic is re-checked here (not only in
    // Settings) so a stale window or a hand-edited manifest cannot start an ineligible Mac.
    let newclassic = system_architecture::effective(&profile) == system_architecture::NEWCLASSIC;
    if newclassic {
        if let Some(reason) = system_architecture::newclassic_unavailable_reason(&profile) {
            return Err(format!("Cannot start in New Classic: {reason}"));
        }
    }
    // New Classic has no Open Firmware, so there is no NVRAM device to hand the PRAM store to;
    // its host PseudoKernel answers PRAM itself (#2851). The admission above still ran, so a
    // damaged store refuses exactly as before; the store is simply not attached and stays
    // byte-for-byte as it was for the next Coherent launch.
    if newclassic {
        native_nvram = None;
    }
    if native_nvram.is_some() {
        require_native_nvram_launch_shape(&profile, env_vars.as_ref())?;
    }
    vm::require_profile_references_local(&profile)?;
    if profile.disposable {
        if companion.is_some() {
            return Err("A disposable Spare Mac cannot start with UnClassic.".into());
        }
        let spare_prefs = prefs::load_prefs(&vm::vm_dir_for(id).join("prefs"))?;
        vm::recheck_spare_mac_at_launch(&profile, &vm::vm_dir_for(id), &spare_prefs)?;
    }
    let native_system_target = if profile.is_native_separate_newworld() {
        Some(native_target::NativeTarget::declared(
            profile.os_target.as_deref(),
        )?)
    } else {
        None
    };
    let mut resolved_env_vars = env_vars.unwrap_or_default();
    // SheepSSL and PDF printer are controlled by per-Mac prefs (and host converter state) only.
    resolved_env_vars.remove("NS_STATION_INBOX");
    resolved_env_vars.remove(SHEEPSSL_ENV);
    resolved_env_vars.remove(SHEEPSSL_SIMPLIFY_ENV);
    resolved_env_vars.remove(printer::PRINTER_ENV);
    resolved_env_vars.remove(printer::PRINTER_DIR_ENV);
    resolved_env_vars.remove(printer::PRINTER_GS_DIR_ENV);
    // Applies to every machine target; the NewWorld validator below repeats it for its
    // other entry points.
    reject_loader_env_vars(&resolved_env_vars)?;
    let restore_atapi0_optical: Option<String> = if restoring {
        let bundle_dir = resolved_env_vars
            .get("NS_RESTORE_SNAPSHOT")
            .ok_or("Missing NS_RESTORE_SNAPSHOT during restore")?;
        let manifest = snapshots::load_manifest(Path::new(bundle_dir))?;
        let fallback = profile
            .runtime_optical_media
            .as_deref()
            .or(profile.installer_media.as_deref())
            .map(Path::new);
        snapshots::resolve_snapshot_atapi0_image(&vm::vm_dir_for(id), &manifest, fallback)?
            .map(|p| p.to_string_lossy().into_owned())
    } else {
        None
    };
    let mut rom_selection = None;
    if profile.machine_target == "newworld" {
        validate_newworld_env_vars(Some(&resolved_env_vars))?;
        let explicit = explicit_rom_override(&profile, Some(&resolved_env_vars))?;
        let automatic = explicit.is_none();
        let binding = if let Some(path) = explicit {
            resolve_rom_file(path)?
        } else {
            resolve_profile_rom(&profile, None)?
        };
        // Resolve the actual boot ROM before accepting a nondefault RAM size: cached Settings
        // metadata cannot certify a changed disk. Also refuse disagreeing prefs.
        let pf = prefs::load_prefs(&vm::vm_dir_for(id).join("prefs"))?;
        ram_policy::validate_launch(&profile, &pf, Some(&binding.family), automatic)?;
        let adapter = pf.get("ethernet_adapter");
        let driver_pef = native_launcher::find_ethernet_pci_pef();
        apply_ethernet_adapter(
            adapter,
            host_call_supported(&profile, Some(&binding.family), automatic),
            driver_pef.as_deref(),
            &mut resolved_env_vars,
        )?;
        for key in ROM_SELECTION_KEYS {
            resolved_env_vars.remove(*key);
        }
        resolved_env_vars.extend(media_rom_env(&binding)?);
        // A historical rom_path alone was generated by the product profile, not
        // an explicit override. Migration binds automatic Macs to their boot volume.
        if automatic {
            profile = vm::update_media_rom(id, binding.clone())?;
        }
        // Every eligible Mac has NVRAM: a cold start gives a device to a Mac that has neither one
        // nor a recorded Off, under this launch's lease. Only here is it known that this launch
        // runs the Mac's own v02.28 ROM; with another one the device would refuse a start that
        // worked before. A failure only tells the user, and the Mac starts as before.
        if !restoring && automatic {
            let outcome = vm::turn_on_native_nvram_at_start(id, &storage_lock);
            if outcome == vm::NvramAtStart::TurnedOn {
                profile = vm::get_profile(id)?;
                native_nvram = nvram_ownership::admit_profile_launch(
                    &vm::vm_dir_for(id),
                    profile.native_nvram_device.as_deref(),
                    profile.native_nvram_disabled,
                )
                .map_err(|detail| native_nvram_refusal_message(&profile, &detail))?;
                require_native_nvram_launch_shape(&profile, Some(&resolved_env_vars))?;
            }
            report_nvram_at_start(app.as_ref(), &profile, &outcome);
        }
        if native_nvram.is_some() && binding.family != "v02.28" {
            return Err(format!(
                "Cannot start this native-NVRAM Mac: native NVRAM requires the universal Mac OS 9.2.2 ROM (v02.28), but this launch selected {}.",
                binding.family
            ));
        }
        if newclassic {
            if let Some(refusal) = system_architecture::newclassic_rom_refusal(&binding.family) {
                return Err(refusal);
            }
        }
        rom_selection = Some((binding, automatic));
    } else {
        for key in ETHERNET_ADAPTER_ENV {
            resolved_env_vars.remove(key);
        }
    }
    system_architecture::scrub_env(&mut resolved_env_vars);
    machine_type::scrub_env(&mut resolved_env_vars);
    machine_capability::scrub_env(&mut resolved_env_vars);
    let resolved_machine_capability = (profile.machine_target == "newworld")
        .then(|| machine_capability::effective(&profile).to_string());
    if resolved_machine_capability.as_deref() == Some(machine_capability::ENHANCED) {
        resolved_env_vars.insert(
            machine_capability::ENV_KEY.to_string(),
            machine_capability::ENHANCED.to_string(),
        );
    }
    let resolved_machine_type = if profile.machine_target == "newworld" && !newclassic {
        let resolved =
            machine_type::resolve_for_startup(&profile, machine_type::host_has_internal_battery());
        resolved_env_vars.insert("NS_MACHINE_FORM_FACTOR".to_string(), resolved.to_string());
        Some(resolved.to_string())
    } else if profile.machine_target == "newworld" {
        Some(machine_type::DESKTOP.to_string())
    } else {
        None
    };
    // New Classic has no ATI card, guest Virtual Memory or extra ATA/.Disk volumes (#2851
    // PK-14), so the launch inputs for them are not forwarded: an ATI or VM switch would ask a
    // machine without those device models to configure them.
    apply_auto_confirm_repair_env(profile.auto_confirm_repair, &mut resolved_env_vars);
    apply_disk_transfer_mode_env(
        profile.machine_target == "newworld" && !newclassic,
        profile.disk_transfer_mode.as_deref(),
        &mut resolved_env_vars,
    )?;
    // Resolve the persisted graphics adapter unconditionally before launch so an unknown or
    // conflicting record refuses startup cleanly with a repair message on every target.
    let resolved_graphics_adapter = vm::resolve_graphics_adapter(&profile)?;
    if newclassic {
        resolved_env_vars.remove(SHEEPSTATION_DISPLAY_ENV);
        resolved_env_vars.remove(SHEEPSTATION_DISPLAY_ACCEL_ENV);
    }
    if !newclassic {
        let launch_adapter = if profile.machine_target == "newworld" {
            resolved_graphics_adapter
        } else {
            vm::GraphicsAdapter::Default
        };
        apply_newworld_graphics_env(
            launch_adapter,
            get_developer_tools(),
            &mut resolved_env_vars,
        )?;
        apply_host_3d_backend_env(
            launch_adapter == vm::GraphicsAdapter::Rage128,
            profile.host_3d_backend.as_deref(),
            &mut resolved_env_vars,
        )?;
        apply_guest_vm_env(
            (profile.machine_target == "newworld")
                .then_some(profile.guest_virtual_memory)
                .flatten(),
            &mut resolved_env_vars,
        );
        apply_writable_volumes_env(
            id,
            &profile,
            rom_selection
                .as_ref()
                .map(|(binding, _)| binding.family.as_str()),
            &mut resolved_env_vars,
        )?;
    }
    check_disk_not_in_use_by_ids(id, &profile, other_running_ids)?;
    let os93_companion = crate::commands::os93::launch(
        &profile,
        rom_selection.as_ref().map(|(binding, _)| binding.family.as_str()),
        &mut resolved_env_vars,
    )?;
    apply_hosted_opengl_env(
        &profile,
        rom_selection.as_ref().map(|(binding, _)| binding),
        &mut resolved_env_vars,
    )?;
    let env_vars = (!resolved_env_vars.is_empty()).then_some(resolved_env_vars.clone());
    let launched_at_ms = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|since| since.as_millis() as u64)
        .unwrap_or(0);
    // `fetch_add` is supervisor-local and monotonic for its lifetime. It is an identity, not
    // display time: each successful launch attempt receives a new generation even when two
    // processes start in one clock tick.
    let initial_run_id = allocate_supervisor_run_id(next_run_id);
    let run_id = Arc::new(AtomicU64::new(initial_run_id));
    let run_id_for_reader = Arc::clone(&run_id);
    let next_run_id_for_reader = Arc::clone(next_run_id);
    let guest_vm_runtime_status = Arc::new(Mutex::new(GuestVmRuntimeStatus {
        run_id: initial_run_id,
        requested: guest_vm_requested(env_vars.as_ref()),
        ..GuestVmRuntimeStatus::default()
    }));
    vm::sync_profile_display_title(&profile)?;
    let vm_dir = vm::vm_dir_for(id);
    let console_transport = vm::effective_console_transport(&profile);
    let initial_window_title = vm_window_title_for_profile(&profile, &vm_dir, None);

    let mut guest_services = None;
    let managed_by_sheep = profile.machine_target == "newworld";
    let mut unclassic_disk_attached = false;
    if let Some(session) = &companion {
        session.check(&profile, rom_selection.as_ref())?;
    }
    let mut boot_flock: Option<ns_flock::BootFlockLease> = None;
    let mut launched_emulator_path = String::new();
    let mut launched_profile_name = String::new();
    let mut cmd = if managed_by_sheep {
        let emulator = find_emulator_binary()?;
        launched_emulator_path = emulator.clone();
        boot_flock = Some(ns_flock::BootFlockLease::acquire_for_app(env_vars.as_ref())?);
        vm::enforce_newworld_prefs_file_for_transport(id, console_transport)?;
        if let Some((binding, _)) = &rom_selection {
            let path = vm_dir.join("prefs");
            let mut pf = prefs::load_prefs(&path)?;
            pf.set("rom", &binding.path);
            prefs::save_prefs(&path, &pf)?;
        }

        if newclassic {
            launched_profile_name = system_architecture::NEWCLASSIC_PROFILE.to_string();
            let system = profile
                .system_disk
                .as_deref()
                .ok_or("This New World Mac is missing its standalone system disk")?;
            run_newclassic_preflight(&emulator, system)
                .map_err(|detail| format!("New Classic preflight failed:\n{}", detail))?;
            // #2871 middle path: New Classic writes the Mac's real disk, so the session starts
            // only after an APFS clone of it exists (after the preflight, so a refused preflight
            // never replaces the previous snapshot). Coherent never reaches here.
            if newclassic_snapshot::required_for_launch(system_architecture::effective(&profile)) {
                vm::take_newclassic_snapshot(&profile)
                    .map_err(|detail| format!("Cannot start in New Classic: {detail}"))?;
            }
            system_architecture::build_newclassic_boot_command_with_transport(
                crate::acceptance_cli::console_owner_pid(),
                &emulator,
                system,
                &vm_dir,
                env_vars.as_ref(),
                console_transport,
                &initial_window_title,
                boot_flock.as_ref(),
            )?
        } else if profile.is_native_separate_newworld() {
            launched_profile_name = selected_product_profile(true, env_vars.as_ref())?.to_string();
            let system = profile
                .system_disk
                .as_deref()
                .ok_or("This New World Mac is missing its standalone system disk")?;
            if profile.boots_native_newworld_installer() {
                let optical = if restoring {
                    restore_atapi0_optical.as_deref()
                } else {
                    profile.installer_media.as_deref()
                }
                .ok_or("This New World Mac is missing its installer ISO")?;
                let preflight = run_native_newworld_preflight(
                    Some(optical),
                    Some(system),
                    None,
                    None,
                    env_vars.as_ref(),
                )
                .map_err(|detail| {
                    native_preflight_error("Native NewWorld preflight failed", detail)
                })?;
                build_native_newworld_command_with_transport(
                    &emulator,
                    Some(optical),
                    Some(system),
                    None,
                    None,
                    os93_companion.as_ref().map(|d| NativeBootPath::Os93Installer(d.cd_partition)),
                    &vm_dir,
                    preflight.needs_driver_overlay,
                    env_vars.as_ref(),
                    console_transport,
                    &initial_window_title,
                    boot_flock.as_ref(),
                )?
            } else {
                // Checking can survive an app quit just after target Finder.
                // Keep the user's normal CD parked until setup releases the drive.
                let optical = if restoring {
                    restore_atapi0_optical.as_deref()
                } else {
                    profile
                        .runtime_optical_media
                        .as_deref()
                        .filter(|_| profile.os93_setup != Some(vm::Os93Setup::Checking))
                };
                let user_exchange = profile.exchange_disk.as_deref();
                if let Some(exchange_path) = user_exchange {
                    require_exchange_disk_attachable_at_launch(&vm_dir, Path::new(exchange_path))?;
                }
                // Never replace an existing Exchange disk or attach the UnClassic volume over optical media (device 1),
                // and leave slot 1 open when this first boot is reserved for a Finish Installation disc.
                let exchange = unclassic_mac::effective_exchange_disk(
                    user_exchange,
                    optical,
                    companion.as_ref(),
                    skip_unclassic_disk,
                );
                unclassic_disk_attached = user_exchange.is_none()
                    && optical.is_none()
                    && !skip_unclassic_disk
                    && exchange.is_some();
                let preflight = run_native_newworld_preflight(
                    optical,
                    None,
                    Some(system),
                    exchange,
                    env_vars.as_ref(),
                )
                .map_err(|detail| {
                    native_preflight_error("Native NewWorld preflight failed", detail)
                })?;
                let enforced_prefs = prefs::load_prefs(&vm_dir.join("prefs"))?;
                // Never share an inbox with an ExtFS guest or persist consent in a bundle.
                if !profile.disposable && prepare_guest_inbox(&profile, &enforced_prefs) {
                    match guest_services::Session::new() {
                        Ok(session) => guest_services = Some(Arc::new(Mutex::new(session))),
                        Err(e) => eprintln!("Guest disk service unavailable: {e}"),
                    }
                }
                let inherited_policy: HashMap<String, String> = [
                    SINGLE_DISK_OWNER_ENV,
                    "NS_M18_DISK_CLASSIC",
                    "NS_M18_DISK_CLASSIC_IMAGE",
                    "NS_EXTFS_DISK_UNIT62",
                ]
                .into_iter()
                .filter_map(|key| {
                    std::env::var(key)
                        .ok()
                        .map(|value| (key.to_string(), value))
                })
                .collect();
                let empty_env = HashMap::new();
                build_installed_native_newworld_command_with_transport(
                    &emulator,
                    optical,
                    system,
                    exchange,
                    &vm_dir,
                    &profile,
                    &enforced_prefs,
                    rom_selection.as_ref().map(|(binding, _)| binding),
                    env_vars.as_ref().unwrap_or(&empty_env),
                    &inherited_policy,
                    preflight.needs_driver_overlay,
                    console_transport,
                    &initial_window_title,
                    boot_flock.as_ref(),
                )?
            }
        } else {
            launched_profile_name = selected_product_profile(false, env_vars.as_ref())?.to_string();
            let media = profile.disk_paths.first().ok_or(
                "This New World Mac has no boot media. Choose a bootable HFS, APM, or Mac OS ISO image.",
            )?;
            let blank_target = profile.installed_partition.filter(|target| {
                profile.storage_topology.as_deref() == Some(vm::NEWWORLD_STORAGE_LEGACY_COMBINED_V1)
                    && profile.active_boot_partition == profile.installer_partition
                    && profile.installer_partition.is_some_and(|src| src > 0 && src < *target)
                    && Path::new(media) == vm_dir.join("combined.dsk")
            });
            let preflight = run_newworld_install_preflight(media, env_vars.as_ref(), blank_target)
                .map_err(|detail| native_preflight_error("NewWorld preflight failed", detail))?;
            if let Some(partition) = profile.active_boot_partition {
                let mut overlay = preflight.needs_driver_overlay;
                let persistent_optical = if restoring {
                    restore_atapi0_optical.as_deref()
                } else {
                    profile.runtime_optical_media.as_deref()
                };
                if let Some(optical) = persistent_optical {
                    let opt_preflight = run_native_newworld_preflight(
                        Some(optical),
                        None,
                        Some(media),
                        None,
                        env_vars.as_ref(),
                    )
                    .map_err(|detail| {
                        native_preflight_error(
                            "Combined-disk runtime optical preflight failed",
                            detail,
                        )
                    })?;
                    overlay |= opt_preflight.needs_driver_overlay;
                }
                build_newworld_persistent_boot_command_with_transport(
                    &emulator,
                    media,
                    persistent_optical,
                    partition,
                    &vm_dir,
                    overlay,
                    env_vars.as_ref(),
                    console_transport,
                    &initial_window_title,
                    boot_flock.as_ref(),
                )?
            } else {
                let is_cd = media_ops::inspect_media(Path::new(media))
                    .ok()
                    .is_some_and(|info| info.is_cd());
                let disposable = native_launcher::prepare_disposable_legacy_media(media, &vm_dir)
                    .map_err(|detail| native_preflight_error("NewWorld media staging failed", detail))?;
                let prefs_path = vm_dir.join("prefs");
                if let Ok(mut pf) = prefs::load_prefs(&prefs_path) {
                    if is_cd {
                        if pf.get("cdrom").is_none() {
                            pf.set("cdrom", media);
                        }
                    } else {
                        pf.set("nocdrom", "true");
                    }
                    prefs::save_prefs(&prefs_path, &pf)?;
                }
                build_newworld_boot_command_with_transport(
                    &emulator,
                    &disposable.to_string_lossy(),
                    is_cd.then_some(media),
                    &vm_dir,
                    preflight.needs_driver_overlay,
                    env_vars.as_ref(),
                    console_transport,
                    &initial_window_title,
                    boot_flock.as_ref(),
                )?
            }
        }
    } else {
        let prefs_path = vm_dir.join("prefs");
        if let Ok(mut pf) = prefs::load_prefs(&prefs_path) {
            vm::apply_console_transport_prefs(&mut pf, console_transport);
            vm::apply_camera_prefs_from_profile(&mut pf, &profile);
            prefs::save_prefs(&prefs_path, &pf)?;
        }
        let emu_path = find_emulator_binary()?;
        build_direct_emulator_command(
            Path::new(&emu_path),
            &vm_dir,
            console_transport,
            &initial_window_title,
        )
    };
    cmd.env_remove("NS_STATION_INBOX");
    cmd.env_remove(HOSTED_OPENGL_ENV);
    set_child_session_env(&mut cmd, env_vars.as_ref());
    if let Some(session) = &guest_services {
        let session = session.lock().map_err(|e| e.to_string())?;
        cmd.env("NS_STATION_INBOX", session.path.display().to_string());
    }
    if let Some(native) = &native_nvram {
        append_native_nvram_handoff(&mut cmd, native, &storage_lock)?;
    }
    cmd.stderr(Stdio::piped());

    if !managed_by_sheep {
        for key in ETHERNET_ADAPTER_ENV {
            cmd.env_remove(key);
        }
        cmd.env_remove(SHEEPSSL_ENV);
        cmd.env_remove(SHEEPSSL_SIMPLIFY_ENV);
        cmd.env_remove(STALE_DRIVER_ALLOW_ENV);
        // Raw-driver comparisons must be explicit, never inherited from the shell.
        cmd.env_remove("NS_ATA_DRIVER_OVERLAY");
        cmd.env_remove("NS_MACHINE_FORM_FACTOR");
        cmd.env_remove(printer::PRINTER_ENV);
        cmd.env_remove(printer::PRINTER_DIR_ENV);
        if let Some(ref vars) = env_vars {
            for (k, v) in vars {
                if (!v.is_empty() || k == "NS_WEBVIEW_PROFILE_ID") && k != "NS_CONSOLE_OWNER_PID" {
                    cmd.env(k, v);
                }
            }
        }
        cmd.env(
            "NS_CONSOLE_OWNER_PID",
            crate::acceptance_cli::console_owner_pid().to_string(),
        );
    } else {
        // Explicit per-launch policy/media keys already won in `build_direct_managed_command`,
        // but scrub ambient printer/SheepSSL overrides if not explicitly attached by `env_vars`.
        if env_vars.as_ref().is_none_or(|v| !v.contains_key(SHEEPSSL_ENV)) {
            cmd.env_remove(SHEEPSSL_ENV);
        }
        if env_vars
            .as_ref()
            .is_none_or(|v| !v.contains_key(SHEEPSSL_SIMPLIFY_ENV))
        {
            cmd.env_remove(SHEEPSSL_SIMPLIFY_ENV);
        }
        if env_vars
            .as_ref()
            .is_none_or(|v| !v.contains_key(printer::PRINTER_ENV))
        {
            cmd.env_remove(printer::PRINTER_ENV);
        }
        if env_vars
            .as_ref()
            .is_none_or(|v| !v.contains_key(printer::PRINTER_DIR_ENV))
        {
            cmd.env_remove(printer::PRINTER_DIR_ENV);
        }
    }
    apply_mcp_launch_env_to_command(
        profile.allow_mcp_automation && !newclassic && !profile.disposable,
        profile.allow_mcp_automation && !profile.disposable,
        &mut resolved_env_vars,
        &mut cmd,
    )?;
    let host_services_cfg = crate::host_services::resolve_default_path()
        .map(|p| crate::host_services::load_config_best_effort(&p))
        .unwrap_or_default();
    apply_host_webview_launch_env_to_command(
        &host_services_cfg,
        &mut resolved_env_vars,
        &mut cmd,
    );
    apply_hybrid_launch_env_to_command(
        &host_services_cfg,
        &mut resolved_env_vars,
        &mut cmd,
    );
    apply_spare_mac_launch_isolation(&profile, &mut resolved_env_vars, &mut cmd);
    apply_guest_dock_identity_env(&profile, &vm_dir, console_transport, &mut cmd);
    let env_vars = (!resolved_env_vars.is_empty()).then_some(resolved_env_vars);

    cmd.env_remove("NS_UNCLASSIC_DIR")
        .env_remove("NS_UNCLASSIC_PAIR")
        .env_remove("NS_UNCLASSIC_SOCKET");
    if companion.is_some() {
        unclassic_mac::attach_direct_runtime(&mut cmd, &vm_dir)?;
    }

    // Isolate the spawned emulator in its own process group so Force Stop / Quit can signal it
    // without affecting SheepStation itself or leaving descendants holding stderr open.
    #[cfg(unix)]
    {
        use std::os::unix::process::CommandExt;
        cmd.process_group(0);
    }

    // All fallible validation precedes spawn. After success this function must
    // return a supervised RunningVm; any future post-spawn error path must first
    // stop/wait its exact child, so a failed restart never drops a live reservation.
    let mut child = cmd
        .spawn()
        .map_err(|e| format!("Failed to launch SheepShaver: {}", e))?;
    if let Some(ref flock) = boot_flock {
        flock.commit_inherited();
    }
    // #84: drop Command and BootFlockLease duplicates immediately after spawning so only the
    // running emulator retains the inherited flock/NVRAM file descriptors across exec.
    drop(cmd);
    drop(boot_flock);
    if managed_by_sheep {
        #[cfg(unix)]
        let launcher_uid = unsafe { libc::geteuid() };
        #[cfg(not(unix))]
        let launcher_uid = 0;
        let launch_receipt = native_launcher::LaunchReceipt {
            schema: 1,
            vm_id: id.to_string(),
            mac_name: profile.name.clone(),
            profile: launched_profile_name,
            launcher_pid: std::process::id(),
            launcher_uid,
            launcher_birth: launched_at_ms,
            emulator_pid: child.id(),
            emulator_path: launched_emulator_path,
            rom_sha256: rom_selection.as_ref().map(|(b, _)| b.sha256.clone()),
            rom_asset: rom_selection.as_ref().map(|(b, _)| b.asset.clone()),
            rom_family: rom_selection.as_ref().map(|(b, _)| b.family.clone()),
            started_unix_ms: launched_at_ms,
        };
        if let Err(error) = native_launcher::write_launch_receipt(&vm_dir, &launch_receipt) {
            eprintln!("[WARN] Launch receipt unavailable: {}", error);
        }
    }
    // A fresh run owns both notices. Clear them before its stderr reader starts.
    if let Ok(mut states) = inspector.lock() {
        let state = states.entry(id.to_string()).or_default();
        state.admission_timeout = None;
        state.snapshot_restore_refusal = None;
        state.vde_launch = Some(vde_setup::LaunchReport::new(initial_run_id));
    }
    if let Some(app) = &app {
        // An open Console must invalidate older IPC replies even when its running
        // poll sees this Mac continuously running across two distinct launches.
        let _ = app.emit(
            "vm-process-started",
            serde_json::json!({ "id": id, "launchId": initial_run_id }),
        );
    }

    // Publish only after spawn: a preflight refusal must not replace the receipt
    // for a previous generation. Failure stays supervised, but external callers
    // cannot use missing/stale provenance to authorize a live media operation.
    if let Some((binding, automatic)) = &rom_selection {
        if let Err(error) = publish_rom_launch_receipt(
            &vm_dir,
            child.id(),
            launched_at_ms,
            initial_run_id,
            *automatic,
            binding,
        ) {
            eprintln!("[WARN] ROM launch provenance unavailable: {}", error);
        }
    }

    // Spawn a thread to parse stderr for boot signals, OS version, and inspector stats
    let stderr = child.stderr.take();
    let vm_id = id.to_string();
    let vm_dir_clone = vm_dir.clone();
    let wrapper_owns_last_run = false;
    let validating_native_target = profile.is_native_separate_newworld()
        && matches!(
            profile.newworld_boot_role.as_deref(),
            Some(vm::NEWWORLD_BOOT_TARGET_PENDING) | Some(vm::NEWWORLD_BOOT_TARGET_FAILED)
        );
    let installer_native_target_watch = profile.is_native_separate_newworld()
        && matches!(
            profile.newworld_boot_role.as_deref(),
            None | Some(vm::NEWWORLD_BOOT_INSTALLER)
        );
    let inspector = Arc::clone(inspector);
    let guest_vm_runtime_status_for_reader = Arc::clone(&guest_vm_runtime_status);
    let launch_queue = Arc::new(Mutex::new(LaunchQueueState::default()));
    let launch_queue_for_reader = Arc::clone(&launch_queue);
    let shutdown_watch = Arc::new(Mutex::new(shutdown_watch::ShutdownWatch::default()));
    let shutdown_watch_for_reader = Arc::clone(&shutdown_watch);
    let os93_partition = os93_companion.as_ref().map(|d| Arc::clone(&d.target_partition));
    let has_os93_disc = os93_partition.is_some();
    let stage_guest_tools_at_launch = profile.stage_guest_tools_on_next_boot && !has_os93_disc;
    let staged_gt_attempted_run = Arc::new(AtomicU64::new(0));
    let staged_gt_attempted_for_reader = Arc::clone(&staged_gt_attempted_run);
    let app_handle = app;
    let app_for_sdl3_launch = app_handle.clone();
    let app_for_printer_watcher = app_handle.clone();
    let service_reader = guest_services.as_ref().map(Arc::downgrade);
    let (log_path, reader_thread) = if let Some(stderr) = stderr {
        // Timestamped log: logs/<timestamp>.log, plus symlink last_run.log → latest.
        // Determine and create the log file before spawning reader_thread so RunningVm
        // carries the exact path immediately upon spawn_vm returning.
        let logs_dir = vm_dir.join("logs");
        std::fs::create_dir_all(&logs_dir).ok();
        let ts = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap_or_default()
            .as_secs();
        let primary = logs_dir.join(format!("{ts}.log"));
        let fallback = logs_dir.join(format!("{ts}-{initial_run_id}.log"));
        let (chosen_path, opened_file) = match std::fs::OpenOptions::new()
            .write(true)
            .create_new(true)
            .open(&primary)
        {
            Ok(file) => (primary, Some(file)),
            Err(_) => match std::fs::OpenOptions::new()
                .write(true)
                .create_new(true)
                .open(&fallback)
            {
                Ok(file) => (fallback, Some(file)),
                Err(_) => (primary.clone(), std::fs::File::create(&primary).ok()),
            },
        };
        let log_path_for_vm = opened_file.as_ref().map(|_| chosen_path.clone());
        let log_path_for_reader = chosen_path;
        let mut log_file = opened_file;
        let thread = std::thread::spawn(move || {
            let reader = BufReader::new(stderr);
            let mut native_target_witness = native_target::NativeTargetWitness::new(
                native_system_target.unwrap_or(native_target::NativeTarget::MacOs922),
            );
            let mut native_target_committed = false;
            let mut os93_boot = os93_partition.map(native_target::Os93BootWitness::new);
            let mut installer_booted_target_disk = false;

            // Direct OldWorld launches own this convenience link. NewWorld's slot wrapper
            // owns `last_run.log` and points it at the authoritative slot boot.log.
            if !wrapper_owns_last_run {
                let symlink_path = vm_dir_clone.join("last_run.log");
                std::fs::remove_file(&symlink_path).ok();
                #[cfg(unix)]
                std::os::unix::fs::symlink(&log_path_for_reader, &symlink_path).ok();
            }

            // Prune old logs (keep last 10)
            if let Ok(entries) = std::fs::read_dir(&logs_dir) {
                let mut logs: Vec<_> = entries.filter_map(|e| e.ok()).collect();
                logs.sort_by_key(|e| std::cmp::Reverse(e.file_name()));
                for old in logs.into_iter().skip(10) {
                    std::fs::remove_file(old.path()).ok();
                }
            }
            for line in reader.lines() {
                if let Ok(line) = line {
                    if line.starts_with("[STATION-DISK]")
                        || line.starts_with(SAMEPID_RESTART_RECEIPT)
                    {
                        if let Some(session) =
                            service_reader.as_ref().and_then(|weak| weak.upgrade())
                        {
                            if let Err(e) = session
                                .lock()
                                .unwrap_or_else(|e| e.into_inner())
                                .observe(&line)
                            {
                                eprintln!("Guest disk service error: {e}");
                            }
                        }
                    }
                    // Write to log file in the .sheepvm bundle
                    if let Some(ref mut f) = log_file {
                        use std::io::Write;
                        writeln!(f, "{}", line).ok();
                    }
                    // Detect OS version from guest Gestalt read
                    // Format: [SYSV] osVersion=0x0860 (8.6.0)
                    if line.contains("[SYSV] osVersion=") {
                        if let Some(ver_str) = line.split('(').nth(1) {
                            let ver = ver_str.trim_end_matches(')').trim();
                            if !ver.is_empty() {
                                let os_name = format!("Mac OS {}", ver);
                                record_background_manifest_result(
                                    &vm_id,
                                    "record OS version",
                                    vm::update_os_version(&vm_id, &os_name),
                                    &inspector,
                                    log_file.as_mut(),
                                );
                                if let Some(app) = app_handle.as_ref() {
                                    sync_dock_emblem_from_app(app);
                                }
                            }
                        }
                    }
                    if let Some(reason) = parse_snapshot_restore_refusal(&line) {
                        if let Ok(mut states) = inspector.lock() {
                            states
                                .entry(vm_id.clone())
                                .or_default()
                                .snapshot_restore_refusal = Some(reason);
                        }
                    }
                    if line.starts_with(NATIVE_NVRAM_ENGINE_REFUSED) {
                        // The engine refused the device after spawn (e.g. a Store the app's
                        // cheap checks cannot judge). Surface the same remedy as admission.
                        let warning = format!("[WARN] {NATIVE_NVRAM_REFUSAL_HEADLINE} {NATIVE_NVRAM_REFUSAL_REMEDY} ({line})");
                        if let Ok(mut states) = inspector.lock() {
                            let state = states.entry(vm_id.clone()).or_default();
                            state.signals.push(VmSignal {
                                kind: "WARN".into(),
                                payload: warning,
                            });
                            if state.signals.len() > 100 {
                                state.signals.remove(0);
                            }
                        }
                    }
                    if let Some(pending) =
                        crate::hybrid_approvals::parse_pending_approval_line(&vm_id, &line)
                    {
                        if let Ok(mut states) = inspector.lock() {
                            let state = states.entry(vm_id.clone()).or_default();
                            state.signals.push(VmSignal {
                                kind: "HYBRID".into(),
                                payload: format!(
                                    "Pending approval: {} ({})",
                                    pending.package_id,
                                    &pending.package_digest[..12]
                                ),
                            });
                            if state.signals.len() > 100 {
                                state.signals.remove(0);
                            }
                        }
                        if let Some(app) = app_handle.as_ref() {
                            let _ = app.emit("hybrid-pending-approval", &pending);
                        }
                    }
                    if validating_native_target && !native_target_committed {
                        // Observe conflicting SYSV only in the pre-commit validation
                        // window. Once Installed, this witness stops; it does not
                        // certify lifetime OS consistency or revoke an earlier commit.
                        if native_target_witness.observe(&line) {
                            if record_background_manifest_result(
                                &vm_id,
                                "confirm installed target",
                                vm::confirm_native_target_boot(&vm_id),
                                &inspector,
                                log_file.as_mut(),
                            )
                            .is_some()
                            {
                                native_target_committed = true;
                                // Library and Settings still refresh from the manifest. The
                                // running Console can update readiness without detaching its display.
                                if let Some(app) = app_handle.as_ref() {
                                    let _ = app.emit(
                                        "vm-updated",
                                        serde_json::json!({ "id": vm_id.clone(), "reason": "native-target-confirmed", "runId": initial_run_id }),
                                    );
                                }
                            }
                        }
                    } else if installer_native_target_watch && !native_target_committed {
                        let confirmed = if let Some(boot) = &mut os93_boot {
                            boot.observe(&line)
                        } else if native_target::is_nvram_bootpath_to_installer_target_disk(&line) {
                            installer_booted_target_disk = true;
                            native_target_witness.reset();
                            false
                        } else {
                            installer_booted_target_disk && native_target_witness.observe(&line)
                        };
                        if confirmed {
                            if record_background_manifest_result(
                                &vm_id,
                                "confirm installed target via Startup Disk",
                                vm::confirm_native_target_boot_from_installer(&vm_id),
                                &inspector,
                                log_file.as_mut(),
                            )
                            .is_some()
                            {
                                native_target_committed = true;
                                if let Some(app) = app_handle.as_ref() {
                                    let generation = run_id_for_reader.load(Ordering::Relaxed);
                                    if has_os93_disc {
                                        crate::commands::os93::detach_after_restart(
                                            app.clone(), vm_id.clone(), generation,
                                        );
                                    }
                                    let _ = app.emit(
                                        "vm-updated",
                                        serde_json::json!({ "id": vm_id.clone(), "reason": "native-target-confirmed", "runId": generation }),
                                    );
                                }
                            }
                        }
                    }
                    // #3013: existing emulator lines (request, dialog cleared, [APP] and
                    // [POWER-RECEIPT] samples) feed the Shut Down watch. It ignores samples until a
                    // Shut Down is pending, so a run nobody asks to stop pays one substring scan.
                    if let Ok(mut watch) = shutdown_watch_for_reader.lock() {
                        watch.observe(&line, now_unix_ms());
                    }
                    // Queued behind another emulator run (dogfood item 5) and, since #2979, the
                    // launcher's [BOOT-ADMISSION] reports: why it waits, for how long at most, and
                    // whether the wait ran out. boot_admission::next_launch_queue owns the rules.
                    let queue_update = launch_queue_for_reader.lock().ok().and_then(|q| {
                        let now_ms = std::time::SystemTime::now()
                            .duration_since(std::time::UNIX_EPOCH)
                            .map(|d| d.as_millis() as u64)
                            .unwrap_or(0);
                        boot_admission::next_launch_queue(&q, &line, now_ms)
                    });
                    if let Some(update) = queue_update {
                        if let Ok(mut q) = launch_queue_for_reader.lock() {
                            *q = update.clone();
                        }
                        if let Some(app) = app_handle.as_ref() {
                            let _ = app.emit(
                                "launch-queue",
                                serde_json::json!({
                                    "id": vm_id.clone(),
                                    "waiting": update.waiting,
                                    "purpose": update.purpose,
                                    "reason": update.reason,
                                    "boundS": update.bound_s,
                                    "max": update.max,
                                    "timedOut": update.timed_out,
                                    "waitingSinceMs": update.waiting_since_ms,
                                }),
                            );
                        }
                    }
                    // #2601: the emulator prints this once when code-cache flushes repeat. The
                    // app only relays it as a plain-language notice (the wording lives in the
                    // frontend); it neither changes the setting nor claims a bigger cache helps.
                    if is_jit_cache_thrash_warning(&line) {
                        if let Some(app) = app_handle.as_ref() {
                            let _ = app.emit(
                                "jit-cache-warning",
                                serde_json::json!({ "id": vm_id.clone() }),
                            );
                        }
                    }
                    // Detect boot-ready signal
                    if line.contains("[BOOT]") && line.contains("frontApp='Finder'") {
                        record_background_manifest_result(
                            &vm_id,
                            "record boot time",
                            vm::update_last_booted(&vm_id),
                            &inspector,
                            log_file.as_mut(),
                        );
                    }
                    if line.contains("[READY]") && line.contains("desktop settled") {
                        if let Some(app) = app_handle.as_ref() {
                            maybe_spawn_staged_guest_tools_after_boot(
                                app,
                                &vm_id,
                                stage_guest_tools_at_launch,
                                &run_id_for_reader,
                                &staged_gt_attempted_for_reader,
                            );
                        }
                    }

                    if observe_samepid_restart(
                        &line,
                        &run_id_for_reader,
                        &next_run_id_for_reader,
                        &guest_vm_runtime_status_for_reader,
                        &shutdown_watch_for_reader,
                        &mut native_target_witness,
                        app_handle.as_ref(),
                        &vm_id,
                    ) {
                        installer_booted_target_disk = false;
                        // Startup images are mounted again on every in-process
                        // Restart. Require fresh HD and desktop evidence before
                        // detaching this generation's disc. The role setter
                        // leaves an already installed profile unchanged.
                        if let Some(boot) = &mut os93_boot {
                            boot.restart();
                            native_target_committed = false;
                        }
                    }

                    // Existing emulator receipt, not an app inference: this is printed only
                    // when the guest's StartVM path reaches the VM shadow publication seam
                    // (`[XLATE] VM-SHADOW DECLINED` on Coherent Memory, #2871). Keep the full
                    // line in the log; the UI gets a fixed name so publication is not misread
                    // as VM activation/completion or a promise of a later healthy desktop.
                    if vm_shadow_publication_receipt(&line).is_some() {
                        if let Ok(mut status) = guest_vm_runtime_status_for_reader.lock() {
                            observe_vm_shadow_publication(&mut status, &line);
                        }
                    }
                    if line.contains("[VM-STATE] state=") || line.contains("[VM-STATE] policy=") {
                        if let Ok(mut status) = guest_vm_runtime_status_for_reader.lock() {
                            observe_vm_state(&mut status, &line);
                        }
                    }

                    // Inspector: parse heartbeat + signals into live state
                    if let Ok(mut map) = inspector.lock() {
                        let state = map.entry(vm_id.clone()).or_default();

                        if let Some(report) = &mut state.vde_launch {
                            if report.launch_id == initial_run_id {
                                report.observe(run_id_for_reader.load(Ordering::Relaxed), &line);
                            }
                        }

                        // Keep last 200 log lines
                        state.log_tail.push(line.clone());
                        if state.log_tail.len() > 200 {
                            state.log_tail.remove(0);
                        }

                        // Parse [HB] heartbeat
                        if line.starts_with("[HB ") {
                            let mut stats = VmLiveStats::default();
                            // [HB 10.0s] blocks=1.2M (0.5M/s) comp=847 | jNK=... | rss=... cpu=...
                            if let Some(ts) = line.get(4..line.find(']').unwrap_or(4)) {
                                stats.timestamp = ts.trim().to_string();
                            }
                            for part in line.split_whitespace() {
                                if let Some(v) = part.strip_prefix("blocks=") {
                                    stats.blocks = v.to_string();
                                }
                                if let Some(v) = part.strip_prefix("comp=") {
                                    stats.compiled = v.to_string();
                                }
                                if let Some(v) = part.strip_prefix("jNK=") {
                                    stats.jnk = v.to_string();
                                }
                                if let Some(v) = part.strip_prefix("jDR=") {
                                    stats.jdr = v.to_string();
                                }
                                if let Some(v) = part.strip_prefix("jRAM=") {
                                    stats.jram = v.to_string();
                                }
                                if let Some(v) = part.strip_prefix("j2i=") {
                                    stats.j2i = v.to_string();
                                }
                                if let Some(v) = part.strip_prefix("rss=") {
                                    stats.rss = v.to_string();
                                }
                                if let Some(v) = part.strip_prefix("cpu=") {
                                    stats.cpu = v.to_string();
                                }
                            }
                            if let Some(r) = line.find("M/s)") {
                                if let Some(s) = line[..r].rfind('(') {
                                    stats.rate = line[s + 1..r].to_string() + "M/s";
                                }
                            }
                            if let Some(w) = line.find("[WARN:").or(line.find("[SUSPECT:")) {
                                stats.warnings = line[w..].to_string();
                            }
                            state.stats = stats;
                        }

                        // Parse signals: [BOOT], [SYSV], [APP], [READY], [STALL], [WARN]
                        // [WARN] carries user-actionable notices the guest cannot show us
                        // itself -- e.g. #574's "USB mouse requested but the guest never
                        // configured it", where the pointer is simply dead and the only
                        // other evidence is a counter printed at exit. It was named in this
                        // comment but missing from the list, so it never reached the UI.
                        for tag in &[
                            "[BOOT]", "[SYSV]", "[APP]", "[READY]", "[STALL]", "[WARN]", "[JIT",
                        ] {
                            if line.contains(tag) {
                                state.signals.push(VmSignal {
                                    kind: tag.trim_matches(&['[', ']'] as &[char]).to_string(),
                                    payload: line.clone(),
                                });
                                if state.signals.len() > 100 {
                                    state.signals.remove(0);
                                }
                                break;
                            }
                        }
                    }
                }
            }
        });
        (log_path_for_vm, Some(thread))
    } else {
        (None, None)
    };

    let thumbnail_stop = ThumbnailStopSignal::new();
    if env_vars
        .as_ref()
        .is_some_and(|v| v.get("NS_M18_DISK_CLASSIC_RO").is_some_and(|r| r == "1"))
    {
        if let Ok(mut guard) = thumbnail_stop.transient_disk_attached.lock() {
            *guard = env_vars
                .as_ref()
                .and_then(|v| v.get("NS_M18_DISK_CLASSIC_IMAGE"))
                .cloned()
                .or_else(|| Some("hle_disk_0".to_string()));
        }
    }
    let (event_thread, thumbnail_thread) = if console_transport == vm::ConsoleTransport::Sdl3 {
        if let Some(app_for_sdl3) = app_for_sdl3_launch {
            let ev_thread = spawn_sdl3_event_thread(
                id.to_string(),
                vm_dir.clone(),
                thumbnail_stop.clone(),
                app_for_sdl3.clone(),
                stage_guest_tools_at_launch,
                Arc::clone(&run_id),
                Arc::clone(&staged_gt_attempted_run),
            );
            let thumb_thread = spawn_sdl3_thumbnail_thread(
                id.to_string(),
                vm_dir.clone(),
                Arc::clone(&run_id),
                thumbnail_stop.clone(),
                app_for_sdl3,
            );
            (Some(ev_thread), Some(thumb_thread))
        } else {
            (None, None)
        }
    } else {
        (None, None)
    };

    let startup_sound = start_host_startup_sound(&profile, &vm_dir);
    let printer_watcher = {
        let pf = prefs::load_prefs(&vm_dir.join("prefs")).ok();
        let active = pf.as_ref().is_some_and(|p| {
            printer::printer_effective(
                p.get(printer::PRINTER_PREF),
                sheepssl_network_allowed(p),
                printer_engine_built(),
            )
        });
        if active {
            if let Some(out_dir) = printer::effective_printer_dir(
                pf.as_ref().and_then(|p| p.get(printer::PRINTER_DIR_PREF)),
            ) {
                let open_preview = profile.printer_open_preview.unwrap_or(false);
                let app_clone = app_for_printer_watcher;
                Some(printer::VmWatcherGuard::start(
                    id.to_string(),
                    out_dir,
                    open_preview,
                    move |ev| {
                        if let Some(ref handle) = app_clone {
                            let _ = handle.emit("printer-job-saved", &ev);
                        }
                    },
                ))
            } else {
                None
            }
        } else {
            None
        }
    };
    Ok(RunningVm {
        child,
        startup_sound,
        console_transport,
        launched_at_ms,
        run_id,
        rpc: None,
        rpc_borrowed: false,
        managed_by_sheep,
        rom_selection: rom_selection.map(|(binding, _)| binding),
        _companion: companion,
        os93_companion,
        unclassic_disk_attached,
        _storage_lock: storage_lock,
        guest_services,
        env_vars,
        resolved_machine_type,
        resolved_machine_capability,
        guest_vm_runtime_status,
        launch_queue,
        shutdown_watch,
        thumbnail_stop,
        log_path,
        reader_thread,
        event_thread,
        thumbnail_thread,
        printer_watcher,
        pending_restore_swap_guard: None,
    })
}

#[derive(Debug, Clone, PartialEq, Eq, Hash)]
enum DiskIdentity {
    #[cfg(unix)]
    DevIno(u64, u64),
    Path(std::path::PathBuf),
}

fn disk_identity(path: &str) -> DiskIdentity {
    let p = Path::new(path);
    #[cfg(unix)]
    {
        use std::os::unix::fs::MetadataExt;
        // `fs::metadata` follows symlinks and maps hardlinks to the same (dev, ino).
        if let Ok(meta) = std::fs::metadata(p) {
            return DiskIdentity::DevIno(meta.dev(), meta.ino());
        }
    }
    DiskIdentity::Path(std::fs::canonicalize(p).unwrap_or_else(|_| p.to_path_buf()))
}

fn writable_disk_entries(profile: &VmProfile) -> Vec<(String, DiskIdentity)> {
    let mut entries = Vec::new();
    // A NewWorld Mac with no installer/target disk (active_boot_partition unset)
    // boots from a plain source image: each `sheep boot --media` run gets its own
    // disposable wrapper/copy, so sharing the same source file is safe. Once a Mac has
    // an installer target (#446/#457), it boots the SAME persistent disk directly
    // (no copy) -- exactly as writable/shared-risk as an OldWorld disk.
    let is_disposable_newworld_source = profile.machine_target == "newworld"
        && !profile.has_persistent_newworld_disk()
        && profile.active_boot_partition.is_none();
    if !is_disposable_newworld_source {
        for disk in &profile.disk_paths {
            if !disk.is_empty() {
                entries.push((disk.clone(), disk_identity(disk)));
            }
        }
    }
    if let Some(sys) = profile.system_disk.as_deref().filter(|s| !s.is_empty()) {
        entries.push((sys.to_string(), disk_identity(sys)));
    }
    if let Some(ex) = profile.exchange_disk.as_deref().filter(|s| !s.is_empty()) {
        entries.push((ex.to_string(), disk_identity(ex)));
    }
    for vol in &profile.writable_volumes {
        if !vol.read_only && !vol.is_handed_over() && !vol.path.is_empty() {
            entries.push((vol.path.clone(), disk_identity(&vol.path)));
        }
    }
    entries
}

/// Collect all VM IDs that are currently running or have a launch in flight,
/// excluding `exclude_id`.
///
/// Lock ordering: caller MUST already hold `running` before calling this;
/// this acquires `launches_in_flight` (`running` -> `launches_in_flight`).
pub(crate) fn collect_active_vm_ids<T>(
    running: &HashMap<String, T>,
    launches_in_flight: &Mutex<HashSet<String>>,
    exclude_id: &str,
) -> Result<Vec<String>, String> {
    let in_flight = launches_in_flight
        .lock()
        .map_err(|_| "Launch reservation lock unavailable".to_string())?;
    let mut active: HashSet<String> = running
        .keys()
        .filter(|id| id.as_str() != exclude_id)
        .cloned()
        .collect();
    for id in in_flight.iter() {
        if id.as_str() != exclude_id {
            active.insert(id.clone());
        }
    }
    Ok(active.into_iter().collect())
}

/// Whether a start was refused only because something else is using this Mac now. Its first start
/// was then not tried, so it must not be recorded as failed.
pub(crate) fn refused_because_busy(detail: &str) -> bool {
    vm::storage_is_busy(detail)
        || (detail.starts_with(DISK_USED_BY_ANOTHER_MAC) && detail.contains("' is in use by '"))
}

const DISK_USED_BY_ANOTHER_MAC: &str = "Cannot start: disk '";

pub(crate) fn check_disk_not_in_use_by_ids(
    id: &str,
    profile: &VmProfile,
    other_running_ids: &[String],
) -> Result<(), String> {
    let mine = writable_disk_entries(profile);
    if mine.is_empty() {
        return Ok(());
    }
    for other_id in other_running_ids {
        if other_id == id {
            continue;
        }
        if let Ok(other) = vm::get_profile(other_id) {
            let other_ids: HashSet<DiskIdentity> = writable_disk_entries(&other)
                .into_iter()
                .map(|(_, ident)| ident)
                .collect();
            for (disk, ident) in &mine {
                if other_ids.contains(ident) {
                    return Err(format!(
                        "{DISK_USED_BY_ANOTHER_MAC}{}' is in use by '{}'",
                        disk.rsplit('/').next().unwrap_or(disk),
                        other.name
                    ));
                }
            }
        }
    }
    Ok(())
}

pub(crate) fn stop_uninserted_running_vm(id: Option<&str>, mut rv: RunningVm) {
    rv.thumbnail_stop.stop();
    #[cfg(unix)]
    let _ = send_signal_to_vm_process_tree(
        id,
        rv.managed_by_sheep,
        rv.child.id(),
        libc::SIGKILL,
        "stop Mac process tree",
    );
    let _ = rv.child.kill();
    let _ = rv.child.wait();
    if let Some(vm_id) = id {
        native_launcher::remove_launch_receipt(&vm::vm_dir_for(vm_id));
    }
    for th in [
        rv.reader_thread.take(),
        rv.event_thread.take(),
        rv.thumbnail_thread.take(),
    ]
    .into_iter()
    .flatten()
    {
        let _ = th.join();
    }
}

/// Refuse a second launch for a VM that already has a supervised process.
///
/// Extracted from `launch_vm` so the decision is reachable from a test: a
/// `RunningVm` owns a `Child` and a `StorageLock`, so the real map cannot be
/// built in a unit test without spawning an emulator. Generic over the value
/// type for that reason -- only the presence of the key decides.
pub(crate) fn duplicate_launch_rejection<T>(
    running: &std::collections::HashMap<String, T>,
    id: &str,
) -> Option<String> {
    if running.contains_key(id) {
        Some(format!("'{}' is already running", id))
    } else {
        None
    }
}

pub(crate) struct LaunchReservationGuard<'a> {
    pub(crate) launches_in_flight: &'a Mutex<HashSet<String>>,
    pub(crate) id: String,
}

impl<'a> LaunchReservationGuard<'a> {
    pub(crate) fn acquire_from_maps_with_messages<T>(
        running: &Mutex<HashMap<String, T>>,
        launches_in_flight: &'a Mutex<HashSet<String>>,
        stopped_ops_in_flight: Option<&Mutex<HashSet<String>>>,
        app_quitting: Option<&AtomicBool>,
        id: &str,
        running_msg: Option<&str>,
        launching_msg: Option<&str>,
    ) -> Result<Self, String> {
        // Lock ordering: always acquire `running` -> `launches_in_flight` -> `stopped_ops_in_flight`.
        let running_guard = running.lock().map_err(|e| e.to_string())?;
        let mut in_flight = launches_in_flight
            .lock()
            .map_err(|_| "Launch reservation lock unavailable".to_string())?;
        let stopped_ops = stopped_ops_in_flight
            .map(|m| {
                m.lock()
                    .map_err(|_| "Stopped disk operation lock unavailable".to_string())
            })
            .transpose()?;
        if app_quitting.is_some_and(|q| q.load(Ordering::Acquire)) {
            return Err("SheepStation is quitting.".to_string());
        }
        if let Some(reason) = duplicate_launch_rejection(&running_guard, id) {
            return Err(running_msg.map(str::to_string).unwrap_or(reason));
        }
        if stopped_ops.as_ref().is_some_and(|ops| ops.contains(id)) {
            return Err(
                "Wait for the current disk operation on this Mac to finish before starting it."
                    .to_string(),
            );
        }
        if !in_flight.insert(id.to_string()) {
            return Err(launching_msg
                .map(str::to_string)
                .unwrap_or_else(|| format!("'{}' is already starting", id)));
        }
        Ok(Self {
            launches_in_flight,
            id: id.to_string(),
        })
    }

    pub(crate) fn acquire_from_maps<T>(
        running: &Mutex<HashMap<String, T>>,
        launches_in_flight: &'a Mutex<HashSet<String>>,
        id: &str,
    ) -> Result<Self, String> {
        Self::acquire_from_maps_with_messages(
            running,
            launches_in_flight,
            None,
            None,
            id,
            None,
            None,
        )
    }

    pub(crate) fn acquire(state: &'a AppState, id: &str) -> Result<Self, String> {
        Self::acquire_from_maps_with_messages(
            &state.running,
            &state.launches_in_flight,
            Some(&state.stopped_ops_in_flight),
            Some(&state.app_quitting),
            id,
            None,
            None,
        )
    }

    pub(crate) fn acquire_with_messages(
        state: &'a AppState,
        id: &str,
        running_msg: &str,
        launching_msg: &str,
    ) -> Result<Self, String> {
        Self::acquire_from_maps_with_messages(
            &state.running,
            &state.launches_in_flight,
            Some(&state.stopped_ops_in_flight),
            Some(&state.app_quitting),
            id,
            Some(running_msg),
            Some(launching_msg),
        )
    }
}

impl Drop for LaunchReservationGuard<'_> {
    fn drop(&mut self) {
        if let Ok(mut in_flight) = self.launches_in_flight.lock() {
            in_flight.remove(&self.id);
        }
    }
}

/// Per-Mac mutual exclusion for stopped-VM disk and lifecycle operations.
///
/// Reserves `id` in `stopped_ops_in_flight` after verifying `!running.contains_key(id)` and
/// `!launches_in_flight.contains(id)`, then drops all mutexes immediately so `state.running`
/// stays unlocked for all other Macs while `launch_vm` / `restore_vm_snapshot` refuse `id`.
pub(crate) struct StoppedVmOpGuard<'a> {
    pub(crate) stopped_ops_in_flight: &'a Mutex<HashSet<String>>,
    pub(crate) id: String,
}

impl<'a> StoppedVmOpGuard<'a> {
    pub(crate) fn acquire(
        state: &'a AppState,
        id: &str,
        running_msg: &str,
        launching_msg: &str,
        busy_msg: &str,
    ) -> Result<Self, String> {
        // Lock ordering: always acquire `running` -> `launches_in_flight` -> `stopped_ops_in_flight`.
        let running = state.running.lock().map_err(|e| e.to_string())?;
        let in_flight = state
            .launches_in_flight
            .lock()
            .map_err(|_| "Launch reservation lock unavailable".to_string())?;
        let mut stopped_ops = state
            .stopped_ops_in_flight
            .lock()
            .map_err(|_| "Stopped disk operation lock unavailable".to_string())?;
        if state.app_quitting.load(Ordering::Acquire) {
            return Err("SheepStation is quitting.".to_string());
        }
        if running.contains_key(id) {
            return Err(running_msg.to_string());
        }
        if in_flight.contains(id) {
            return Err(launching_msg.to_string());
        }
        if !stopped_ops.insert(id.to_string()) {
            return Err(busy_msg.to_string());
        }
        Ok(Self {
            stopped_ops_in_flight: &state.stopped_ops_in_flight,
            id: id.to_string(),
        })
    }
}

impl Drop for StoppedVmOpGuard<'_> {
    fn drop(&mut self) {
        if let Ok(mut ops) = self.stopped_ops_in_flight.lock() {
            ops.remove(&self.id);
        }
    }
}

pub(crate) fn with_stopped_vm_op<T>(
    state: &AppState,
    id: &str,
    running_msg: &str,
    launching_msg: &str,
    busy_msg: &str,
    work: impl FnOnce(&str) -> Result<T, String>,
) -> Result<T, String> {
    let _guard = StoppedVmOpGuard::acquire(state, id, running_msg, launching_msg, busy_msg)?;
    work(id)
}

pub(crate) async fn run_stopped_vm_op<T: Send + 'static>(
    app: tauri::AppHandle,
    task_name: &'static str,
    id: String,
    running_msg: &'static str,
    launching_msg: &'static str,
    busy_msg: &'static str,
    work: impl FnOnce(&str) -> Result<T, String> + Send + 'static,
) -> Result<T, String> {
    run_blocking_state(app, task_name, move |s| {
        with_stopped_vm_op(s, &id, running_msg, launching_msg, busy_msg, work)
    })
    .await
}

#[derive(serde::Serialize, serde::Deserialize)]
pub(crate) struct RomLaunchReceipt {
    pub(crate) supervisor_run_id: u64,
    pub(crate) automatic: bool,
    pub(crate) launcher_pid: u32,
    pub(crate) launcher_uid: u32,
    pub(crate) launcher_birth: String,
    pub(crate) launched_at_ms: u64,
    pub(crate) selection: vm::MediaRom,
}

pub(crate) fn process_birth_identity(pid: u32) -> Result<String, String> {
    let output = Command::new("ps")
        .env("TZ", "UTC")
        .args(["-p", &pid.to_string(), "-o", "lstart="])
        .output()
        .map_err(|e| format!("Cannot inspect launch process: {}", e))?;
    let birth = String::from_utf8_lossy(&output.stdout).trim().to_string();
    if !output.status.success() || birth.is_empty() {
        return Err("The ROM selection's launch process is no longer live.".into());
    }
    Ok(birth)
}

pub(crate) fn publish_rom_launch_receipt(
    directory: &Path,
    launcher_pid: u32,
    launched_at_ms: u64,
    supervisor_run_id: u64,
    automatic: bool,
    binding: &vm::MediaRom,
) -> Result<(), String> {
    let receipt = RomLaunchReceipt {
        supervisor_run_id,
        automatic,
        launcher_pid,
        launcher_uid: unsafe { libc::geteuid() },
        launcher_birth: process_birth_identity(launcher_pid)?,
        launched_at_ms,
        selection: binding.clone(),
    };
    let temporary = directory.join(format!(
        ".rom-source-{}-{}.json",
        launcher_pid, supervisor_run_id
    ));
    let result = (|| {
        std::fs::write(
            &temporary,
            serde_json::to_vec_pretty(&receipt).map_err(|e| e.to_string())?,
        )
        .map_err(|e| e.to_string())?;
        std::fs::rename(&temporary, directory.join("rom-source.json")).map_err(|e| e.to_string())
    })();
    let _ = std::fs::remove_file(temporary);
    result
}

pub(crate) fn exact_rom_lease(
    lease: &str,
    home: &str,
    receipt: &RomLaunchReceipt,
    peer_pid: u32,
) -> Result<(u32, u32, String), String> {
    // Every identity field must occur exactly once; a partial or duplicate lease
    // is a harness refusal, never evidence for a guessed run or ROM generation.
    let field = |key: &str| -> Result<&str, String> {
        let prefix = format!("{}=", key);
        let values: Vec<_> = lease
            .lines()
            .filter_map(|line| line.strip_prefix(&prefix))
            .collect();
        if values.len() != 1 || values[0].is_empty() {
            return Err(format!("Lease lacks exact {}", key));
        }
        Ok(values[0])
    };
    let wrapper: u32 = field("wrapper_pid")?
        .parse()
        .map_err(|_| "Invalid lease wrapper PID")?;
    let emulator: u32 = field("emu_pid")?
        .parse()
        .map_err(|_| "Invalid lease emulator PID")?;
    let start: u64 = field("start")?.parse().map_err(|_| "Invalid lease start")?;
    let emulator_start: u64 = field("emu_start")?
        .parse()
        .map_err(|_| "Invalid emulator start")?;
    let rundir = field("rundir")?;
    field("binary")?;
    if !rom_selection_matches_env(field("env")?, &receipt.selection) {
        return Err("ROM receipt does not match the launched ROM asset/path.".into());
    }
    if emulator_processes_from_lease(lease, home) != Some((wrapper, emulator))
        || emulator != peer_pid
        || start < receipt.launched_at_ms / 1000
        || emulator_start < start
        || !Path::new(rundir).is_absolute()
        || field("label")? != "siliconsheep"
    {
        return Err("Live lease does not match this ROM launch and RPC peer.".into());
    }
    Ok((wrapper, emulator, rundir.into()))
}

pub(crate) fn rom_lease_launch_matches(lease: &str, launch: &str) -> bool {
    ["dry_run", "label", "binary", "env"].iter().all(|key| {
        let prefix = format!("{}=", key);
        let left: Vec<_> = lease
            .lines()
            .filter_map(|line| line.strip_prefix(&prefix))
            .collect();
        let right: Vec<_> = launch
            .lines()
            .filter_map(|line| line.strip_prefix(&prefix))
            .collect();
        left.len() == 1 && left == right && (*key != "dry_run" || left[0] == "0")
    })
}

pub(crate) fn validate_live_rom_receipt_selection(
    receipt: &RomLaunchReceipt,
) -> Result<(), String> {
    media_rom_env(&receipt.selection)?;
    if receipt.automatic {
        validate_discovered_partition(&receipt.selection, None).map_err(|_| {
            "This automatic launch has no complete partition provenance. Restart this Mac to rediscover its boot media before inserting a disc.".to_string()
        })?;
    }
    // Manual launches remain bound by exact ROM/cache/lease identity. Historical
    // manual receipts have no media geometry; never derive it from their ROM hash.
    Ok(())
}

#[cfg(unix)]
fn process_matches_executable_path(pid: u32, expected_path: &str) -> bool {
    let expected = std::path::Path::new(expected_path);
    if !expected.is_absolute() {
        return false;
    }
    let Ok(output) = std::process::Command::new("ps")
        .args(["-p", &pid.to_string(), "-o", "comm="])
        .output()
    else {
        return false;
    };
    let actual = String::from_utf8_lossy(&output.stdout);
    let actual = std::path::Path::new(actual.trim());
    if !output.status.success() || !actual.is_absolute() {
        return false;
    }
    match (
        std::fs::canonicalize(actual),
        std::fs::canonicalize(expected),
    ) {
        (Ok(actual), Ok(expected)) => actual == expected,
        _ => false,
    }
}

pub(crate) fn external_live_rom(
    id: &str,
    client: &rpc_client::RpcClient,
) -> Result<vm::MediaRom, String> {
    let directory = vm::vm_dir_for(id);
    let bytes = std::fs::read(directory.join("rom-source.json"))
        .map_err(|e| format!("Cannot read this launch's ROM selection: {}", e))?;
    let receipt: RomLaunchReceipt =
        serde_json::from_slice(&bytes).map_err(|e| format!("Unbound ROM launch receipt: {}", e))?;
    validate_live_rom_receipt_selection(&receipt)?;
    if receipt.launcher_birth != process_birth_identity(receipt.launcher_pid)? {
        return Err("ROM selection belongs to a different launch process generation.".into());
    }
    #[cfg(unix)]
    let current_uid = unsafe { libc::geteuid() };
    #[cfg(not(unix))]
    let current_uid = 0;
    if receipt.launcher_uid != current_uid || client.peer_uid()? != receipt.launcher_uid {
        return Err("ROM launch and RPC server have different process owners.".into());
    }
    let peer = client.peer_pid()?;

    // Direct Rust launch path (#98 1A): verify against <vm_dir>/launch-receipt.json
    // and live process ancestry/executable identity without `/tmp/ss-slots`.
    let launch_receipt_path = directory.join(native_launcher::LAUNCH_RECEIPT_FILE);
    if let Ok(launch_bytes) = std::fs::read(&launch_receipt_path) {
        let launch_receipt: native_launcher::LaunchReceipt = serde_json::from_slice(&launch_bytes)
            .map_err(|e| format!("Invalid launch receipt: {}", e))?;
        #[cfg(unix)]
        let identity_ok = peer == receipt.launcher_pid
            && peer == launch_receipt.emulator_pid
            && launch_receipt.vm_id == id
            && launch_receipt.launcher_uid == receipt.launcher_uid
            && launch_receipt.rom_sha256.as_deref() == Some(receipt.selection.sha256.as_str())
            && process_is_descendant_of(peer, launch_receipt.launcher_pid)
            && process_matches_executable_path(peer, &launch_receipt.emulator_path);
        #[cfg(not(unix))]
        let identity_ok = peer == receipt.launcher_pid
            && peer == launch_receipt.emulator_pid
            && launch_receipt.vm_id == id;
        if !identity_ok {
            return Err("Live launch receipt does not match this ROM launch and RPC peer.".into());
        }
        let binding = resolve_rom_file(&receipt.selection.path)?;
        if binding.sha256 != receipt.selection.sha256
            || binding.asset != receipt.selection.asset
            || binding.family != receipt.selection.family
        {
            return Err("The launch ROM cache content changed.".into());
        }
        if process_birth_identity(receipt.launcher_pid)? != receipt.launcher_birth
            || client.peer_pid()? != peer
            || std::fs::read(&launch_receipt_path).ok().as_deref()
                != Some(launch_bytes.as_slice())
            || std::fs::read(directory.join("rom-source.json"))
                .ok()
                .as_deref()
                != Some(bytes.as_slice())
        {
            return Err("The live ROM launch changed during optical preflight.".into());
        }
        return Ok(receipt.selection);
    }

    let slots = std::env::var("NS_SLOTS_ROOT").unwrap_or_else(|_| "/tmp/ss-slots".into());
    let mut matches = Vec::new();
    for entry in std::fs::read_dir(slots)
        .map_err(|e| e.to_string())?
        .flatten()
    {
        let path = entry.path().join("lease");
        let Ok(lease) = std::fs::read_to_string(&path) else {
            continue;
        };
        let Ok((wrapper, emulator, rundir)) =
            exact_rom_lease(&lease, &directory.to_string_lossy(), &receipt, peer)
        else {
            continue;
        };
        if !process_is_descendant_of(wrapper, receipt.launcher_pid)
            || !process_is_descendant_of(emulator, wrapper)
            || !lease_emulator_identity_matches(&lease, emulator)
            || !Path::new(&rundir).is_dir()
            || std::fs::read_to_string(&path).ok().as_deref() != Some(&lease)
        {
            continue;
        }
        let expected_runs = entry.path().join("runs");
        if Path::new(&rundir)
            .parent()
            .and_then(|parent| std::fs::canonicalize(parent).ok())
            != std::fs::canonicalize(expected_runs).ok()
        {
            continue;
        }
        let launch_path = Path::new(&rundir).join("launch");
        let Ok(launch) = std::fs::read_to_string(&launch_path) else {
            continue;
        };
        if !rom_lease_launch_matches(&lease, &launch) {
            continue;
        }
        matches.push((lease, path, launch, launch_path));
    }
    if matches.len() != 1 {
        return Err("Cannot bind ROM selection to one exact live lease/RPC run.".into());
    }
    let binding = resolve_rom_file(&receipt.selection.path)?;
    if binding.sha256 != receipt.selection.sha256
        || binding.asset != receipt.selection.asset
        || binding.family != receipt.selection.family
    {
        return Err("The launch ROM cache content changed.".into());
    }
    // Recheck after cache inspection; Restart or lease replacement must refuse
    // rather than preflight a disc under another guest's ROM selection.
    if process_birth_identity(receipt.launcher_pid)? != receipt.launcher_birth
        || client.peer_pid()? != peer
        || std::fs::read_to_string(&matches[0].1).ok().as_deref() != Some(&matches[0].0)
        || std::fs::read_to_string(&matches[0].3).ok().as_deref() != Some(&matches[0].2)
        || std::fs::read(directory.join("rom-source.json"))
            .ok()
            .as_deref()
            != Some(bytes.as_slice())
    {
        return Err("The live ROM launch changed during optical preflight.".into());
    }
    // Cache inspection proves ROM content, never a source partition. Preserve
    // the launch's literal selection after the exact live-generation rechecks.
    Ok(receipt.selection)
}

pub(crate) fn exact_env_assignments(env: &str) -> Vec<(&str, &str)> {
    // Slot values are not quoted, so spaces in HOME are part of the path.
    // Split only at NAME= assignment boundaries, matching the golden owner parser.
    let mut assignments = Vec::new();
    for (start, _) in env
        .char_indices()
        .filter(|(index, _)| *index == 0 || env.as_bytes()[index - 1] == b' ')
    {
        let tail = &env[start..];
        let Some(equals) = tail.find('=') else {
            continue;
        };
        let name = &tail[..equals];
        if name.is_empty()
            || !name.as_bytes()[0].is_ascii_alphabetic() && name.as_bytes()[0] != b'_'
            || !name.bytes().all(|c| c.is_ascii_alphanumeric() || c == b'_')
        {
            continue;
        }
        assignments.push((start, start + equals + 1, name));
    }
    assignments
        .iter()
        .enumerate()
        .map(|(index, (_, value, name))| {
            (
                *name,
                env[*value..assignments.get(index + 1).map_or(env.len(), |next| next.0)].trim(),
            )
        })
        .collect()
}

pub(crate) fn exact_env_home(env: &str) -> Option<&str> {
    let homes: Vec<_> = exact_env_assignments(env)
        .into_iter()
        .filter_map(|(key, value)| (key == "HOME").then_some(value))
        .collect();
    if homes.len() == 1 && Path::new(homes[0]).is_absolute() {
        Some(homes[0])
    } else {
        None
    }
}

pub(crate) fn rom_selection_matches_env(env: &str, binding: &vm::MediaRom) -> bool {
    let Ok(expected) = media_rom_env(binding) else {
        return false;
    };
    let selected: Vec<_> = exact_env_assignments(env)
        .into_iter()
        .filter(|(key, _)| key.starts_with("NS_SHEEP_ROM_"))
        .collect();
    // The receipt must select the exact asset/path actually supplied to this
    // guest. A different supported cached ROM cannot authorize its preflight.
    selected.len() == 1
        && expected
            .get(selected[0].0)
            .is_some_and(|path| path == selected[0].1)
}

pub(crate) fn emulator_processes_from_lease(lease: &str, vm_home: &str) -> Option<(u32, u32)> {
    if !lease.lines().any(|line| line == "label=siliconsheep") {
        return None;
    }
    let envs: Vec<_> = lease
        .lines()
        .filter_map(|line| line.strip_prefix("env="))
        .collect();
    if envs.len() != 1 || exact_env_home(envs[0]) != Some(vm_home) {
        return None;
    }
    let wrapper_pid = lease
        .lines()
        .find_map(|line| line.strip_prefix("wrapper_pid="))
        .and_then(|value| value.parse::<u32>().ok())?;
    let emulator_pid = lease
        .lines()
        .find_map(|line| line.strip_prefix("emu_pid="))
        .and_then(|value| value.parse::<u32>().ok())?;
    Some((wrapper_pid, emulator_pid))
}

#[cfg(unix)]
pub(crate) fn process_is_descendant_of(mut pid: u32, ancestor: u32) -> bool {
    // WHY walk the live process tree instead of equating PIDs: SheepStation
    // owns the `sheep` CLI child, which intentionally remains between the app
    // and ss-slot-boot so it can preflight, forward signals, and apply launch/runtime
    // policy. The slot lease therefore publishes the wrapper grandchild, not
    // RunningVm.child itself. Requiring ancestry retains the stale/PID-reuse
    // safety boundary without rejecting every valid managed product launch.
    for _ in 0..32 {
        if pid == ancestor {
            return true;
        }
        let Ok(output) = std::process::Command::new("ps")
            .args(["-p", &pid.to_string(), "-o", "ppid="])
            .output()
        else {
            return false;
        };
        let Ok(parent) = String::from_utf8_lossy(&output.stdout)
            .trim()
            .parse::<u32>()
        else {
            return false;
        };
        if parent == 0 || parent == pid {
            return false;
        }
        pid = parent;
    }
    false
}

#[cfg(unix)]
pub(crate) fn lease_emulator_identity_matches(lease: &str, pid: u32) -> bool {
    let Some(expected) = lease.lines().find_map(|line| line.strip_prefix("binary=")) else {
        return false;
    };
    let Ok(output) = std::process::Command::new("ps")
        .args(["-p", &pid.to_string(), "-o", "comm="])
        .output()
    else {
        return false;
    };
    let actual = String::from_utf8_lossy(&output.stdout);
    let actual = std::path::Path::new(actual.trim());
    let expected = std::path::Path::new(expected);
    // WHY bind to the lease's canonical executable path, not a fixed basename:
    // managed launches can use renamed builds. A matching name cannot establish
    // identity, and requiring "SheepShaver" rejects an otherwise exact launch.
    // Refuse failed ps lookups and non-absolute paths so an empty/stale result
    // cannot resolve to this app's working directory. This is a path check, not
    // a binary-content or PID-birth attestation; the caller also checks liveness
    // and both links of the supervised process ancestry before sending signals.
    if !output.status.success() || !actual.is_absolute() || !expected.is_absolute() {
        return false;
    }
    match (
        std::fs::canonicalize(actual),
        std::fs::canonicalize(expected),
    ) {
        (Ok(actual), Ok(expected)) => actual == expected,
        _ => false,
    }
}

pub(crate) fn managed_emulator_pid(id: &str, wrapper_pid: u32) -> Result<u32, String> {
    let vm_dir = vm::vm_dir_for(id);
    if let Ok(receipt) = native_launcher::read_launch_receipt(&vm_dir) {
        if receipt.emulator_pid == wrapper_pid {
            #[cfg(unix)]
            {
                let alive = unsafe { libc::kill(wrapper_pid as libc::pid_t, 0) } == 0
                    || std::io::Error::last_os_error().raw_os_error() == Some(libc::EPERM);
                if alive && process_matches_executable_path(wrapper_pid, &receipt.emulator_path) {
                    return Ok(wrapper_pid);
                }
            }
            #[cfg(not(unix))]
            return Ok(wrapper_pid);
        }
    }
    let vm_home = vm_dir.to_string_lossy().into_owned();
    let slots_root = std::env::var("NS_SLOTS_ROOT").unwrap_or_else(|_| "/tmp/ss-slots".into());
    let entries = std::fs::read_dir(&slots_root)
        .map_err(|e| format!("Could not inspect the New World launch slots: {}", e))?;
    for entry in entries.flatten() {
        let lease_path = entry.path().join("lease");
        let Ok(lease) = std::fs::read_to_string(lease_path) else {
            continue;
        };
        if let Some((lease_wrapper_pid, pid)) = emulator_processes_from_lease(&lease, &vm_home) {
            #[cfg(unix)]
            {
                let alive = unsafe { libc::kill(pid as libc::pid_t, 0) } == 0
                    || std::io::Error::last_os_error().raw_os_error() == Some(libc::EPERM);
                if !alive
                    || !process_is_descendant_of(lease_wrapper_pid, wrapper_pid)
                    || !process_is_descendant_of(pid, lease_wrapper_pid)
                    || !lease_emulator_identity_matches(&lease, pid)
                {
                    continue;
                }
            }
            return Ok(pid);
        }
    }
    Err("The New World Mac is running, but its guest window is not ready yet.".into())
}

pub(crate) fn hide_vm_window_for_state(id: &str, state: &AppState) -> Result<(), String> {
    // Use the existing SDL main-thread visibility request, not a window close:
    // hiding the fallback must leave the guest and Console transport running.
    match with_borrowed_rpc(state, id, |client| {
        client.invoke_int32(rpc_client::METHOD_WINDOW_VISIBLE, 0)
    })? {
        Some(()) => Ok(()),
        None => Err("This Mac is not running.".to_string()),
    }
}

pub(crate) fn sync_dock_emblem_from_app(app: &tauri::AppHandle) {
    let app_state = app.state::<AppState>();
    let running_ids: Vec<String> = {
        let running = app_state.running.lock().unwrap_or_else(|e| e.into_inner());
        running.keys().cloned().collect()
    };
    let active_id = app_state
        .last_focused_sdl3_vm_id
        .lock()
        .ok()
        .and_then(|guard| guard.clone());
    let profiles: Vec<VmProfile> = running_ids
        .iter()
        .filter_map(|id| vm::get_profile(id).ok())
        .collect();
    let descriptors: Vec<dock_emblem::RunningMacDescriptor<'_>> = profiles
        .iter()
        .map(|profile| dock_emblem::RunningMacDescriptor {
            id: &profile.id,
            machine_target: &profile.machine_target,
            os_version: profile.os_version.as_deref(),
        })
        .collect();
    let emblem = dock_emblem::select_dock_emblem(&descriptors, active_id.as_deref());
    dock_emblem::apply_dock_emblem(app, emblem);
}

pub fn activate_macos_process_pid(pid: u32) -> Result<(), String> {
    #[cfg(target_os = "macos")]
    {
        use objc2_app_kit::{NSApplicationActivationOptions, NSRunningApplication};
        let app = NSRunningApplication::runningApplicationWithProcessIdentifier(pid as libc::pid_t)
            .ok_or("The Mac window is still opening. Try again in a moment.")?;
        // ActivateAllWindows alone can still be silently declined by macOS's
        // focus-stealing prevention pre-14 (the call "succeeds" but nothing visibly
        // happens -- exactly the "it says running but there's no way to raise it"
        // symptom). ActivateIgnoringOtherApps addresses that on macOS <14; Apple made
        // it a no-op on 14+ (activation there is unconditional by default), so this is
        // a harmless, deprecated-but-still-meaningful flag on older systems, not dead
        // weight.
        #[allow(deprecated)]
        let options = NSApplicationActivationOptions::ActivateAllWindows
            | NSApplicationActivationOptions::ActivateIgnoringOtherApps;
        if app.activateWithOptions(options) {
            Ok(())
        } else {
            Err("macOS could not bring this Mac's window forward.".into())
        }
    }

    #[cfg(not(target_os = "macos"))]
    {
        let _ = pid;
        Ok(())
    }
}

pub(crate) async fn activate_macos_process_pid_on_main_thread(
    app: &tauri::AppHandle,
    pid: u32,
) -> Result<(), String> {
    #[cfg(target_os = "macos")]
    {
        let (tx, rx) = std::sync::mpsc::sync_channel(1);
        app.run_on_main_thread(move || {
            let _ = tx.send(activate_macos_process_pid(pid));
        })
        .map_err(|e| format!("Failed to schedule Mac window activation: {e}"))?;
        tauri::async_runtime::spawn_blocking(move || {
            rx.recv()
                .map_err(|_| "Mac window activation did not complete.".to_string())?
        })
        .await
        .map_err(|e| format!("Mac window activation task failed: {e}"))?
    }

    #[cfg(not(target_os = "macos"))]
    {
        let _ = (app, pid);
        Ok(())
    }
}

pub(crate) fn raise_vm_window_for_state(
    id: &str,
    activation_token: Option<&str>,
    state: &AppState,
) -> Result<u32, String> {
    // SDL3 console mode uses METHOD_RAISE_WINDOW so Wayland activation tokens
    // and AppKit key focus both route through one path.
    let (managed_by_sheep, wrapper_pid) = with_checked_rpc_context(
        state,
        id,
        |vm| Ok((vm.managed_by_sheep, vm.child.id())),
        |client, info| {
            client.raise_window(activation_token)?;
            Ok(info)
        },
    )?
    .ok_or_else(|| "This Mac is not running.".to_string())?;
    if managed_by_sheep {
        managed_emulator_pid(id, wrapper_pid)
    } else {
        Ok(wrapper_pid)
    }
}

pub fn focus_running_vm_pid_for_menu(label: &str, state: &AppState) -> Option<u32> {
    let info = match with_checked_rpc_context(
        state,
        label,
        |vm| Ok((vm.managed_by_sheep, vm.child.id())),
        |client, info| {
            client.raise_window(None)?;
            Ok(info)
        },
    ) {
        Ok(Some(info)) => Some(info),
        Ok(None) => None,
        Err(_) => state.running.lock().ok().and_then(|running| {
            running
                .get(label)
                .map(|vm| (vm.managed_by_sheep, vm.child.id()))
        }),
    }?;
    let (managed_by_sheep, wrapper_pid) = info;
    Some(if managed_by_sheep {
        managed_emulator_pid(label, wrapper_pid).unwrap_or(wrapper_pid)
    } else {
        wrapper_pid
    })
}

pub(crate) fn compute_guest_status_inputs_for_vm(
    state: &AppState,
    vm_id: &str,
) -> Option<guest_settings::GuestStatusInputs> {
    let profile = vm::get_profile(vm_id).ok()?;
    let prefs_map: HashMap<String, String> =
        prefs::load_prefs(&vm::vm_dir_for(vm_id).join("prefs"))
            .map(|pf| {
                let mut map = HashMap::new();
                for entry in pf.entries {
                    if entry.key == "extfs_root"
                        && entry.value.trim().is_empty()
                        && map.contains_key("extfs_root")
                    {
                        continue;
                    }
                    map.insert(entry.key, entry.value);
                }
                map
            })
            .unwrap_or_default();
    let emu_status = current_emulator_status();
    let live = state
        .guest_settings_state
        .lock()
        .ok()
        .map(|guard| guard.live_flags(vm_id))
        .unwrap_or_default();
    Some(guest_settings::build_guest_status_inputs(
        &profile,
        &prefs_map,
        emu_status.sheepssl,
        emu_status.sheepssl_automatic_on,
        emu_status.printer,
        &emu_status.ghostscript_source,
        live.resolution_locked,
        live.host_muted,
        live.mouse_grabbed,
        live.fullscreen,
    ))
}

/// Compute and push the packed 3-word non-sensitive guest status snapshot to a
/// running VM via RPC_METHOD_SYNC_GUEST_STATUS (60). Never encodes host paths.
pub(crate) fn push_guest_status_snapshot_for_vm(state: &AppState, vm_id: &str) {
    let Some(inputs) = compute_guest_status_inputs_for_vm(state, vm_id) else {
        return;
    };
    let (word0, word1, word2) = guest_settings::pack_guest_status(&inputs);
    // Retry briefly on transient `rpc_borrowed` contention so concurrent chrome
    // sync calls do not silently drop a status refresh.
    for attempt in 0..5 {
        match with_borrowed_rpc(state, vm_id, |client| {
            client.sync_guest_status(word0, word1, word2)
        }) {
            Ok(Some(())) | Ok(None) => return,
            Err(err) if RpcOpError::classify(err.as_str()).is_busy() && attempt < 4 => {
                std::thread::sleep(std::time::Duration::from_millis(25));
            }
            Err(_) => return,
        }
    }
}

/// Push the VM's display name to a running VM via RPC_METHOD_SYNC_GUEST_NAME (62).
pub(crate) fn push_guest_name_for_vm(state: &AppState, vm_id: &str, name: &str) {
    for attempt in 0..5 {
        match with_borrowed_rpc(state, vm_id, |client| client.sync_guest_name(name)) {
            Ok(Some(())) | Ok(None) => return,
            Err(err) if RpcOpError::classify(err.as_str()).is_busy() && attempt < 4 => {
                std::thread::sleep(std::time::Duration::from_millis(25));
            }
            Err(_) => return,
        }
    }
}

pub(crate) fn refresh_guest_status_for_all_running_vms(app: &tauri::AppHandle) {
    let Some(app_state) = app.try_state::<AppState>() else {
        return;
    };
    let ids: Vec<String> = app_state
        .running
        .lock()
        .ok()
        .map(|running| running.keys().cloned().collect())
        .unwrap_or_default();
    for vm_id in ids {
        push_guest_status_snapshot_for_vm(&app_state, &vm_id);
    }
}

#[derive(Debug)]
pub(crate) enum Sdl3StreamItem {
    /// Subscribed: every event from here until `Lost` will be delivered.
    Connected,
    /// The subscription ended. The next call starts trying to replace it.
    Lost,
    Event(rpc_client::ConsoleEvent),
    /// Nothing arrived within one short wait.
    Idle,
}

const SDL3_EVENT_RETRY_MIN: std::time::Duration = std::time::Duration::from_millis(100);
const SDL3_EVENT_RETRY_MAX: std::time::Duration = std::time::Duration::from_secs(1);

/// The SDL3 console's event subscription, re-established for as long as the run lasts.
///
/// It must never give up: this is the only way SheepStation learns of physical input, so
/// without it MCP automation could not yield to the user.
pub(crate) struct Sdl3EventStream {
    vm_dir: std::path::PathBuf,
    stop: ThumbnailStopSignal,
    client: Option<rpc_client::RpcClient>,
    retry_after: std::time::Duration,
    /// Wait before the next attempt. Set on loss, so that `Lost` itself is reported at once.
    wait_first: bool,
}

impl Sdl3EventStream {
    pub(crate) fn new(vm_dir: std::path::PathBuf, stop: ThumbnailStopSignal) -> Self {
        Self {
            vm_dir,
            stop,
            client: None,
            retry_after: SDL3_EVENT_RETRY_MIN,
            wait_first: false,
        }
    }

    fn subscribe(&self) -> Result<rpc_client::RpcClient, String> {
        let mut client = rpc_client::RpcClient::connect_from_vm(&self.vm_dir)?;
        client.subscribe_events()?;
        client.set_read_timeout(Some(std::time::Duration::from_millis(250)));
        Ok(client)
    }

    /// Waits at most about one retry delay or read timeout, so the caller can check for stop.
    pub(crate) fn next(&mut self) -> Sdl3StreamItem {
        let Some(client) = self.client.as_mut() else {
            if std::mem::take(&mut self.wait_first) {
                self.back_off();
                return Sdl3StreamItem::Idle;
            }
            if let Ok(client) = self.subscribe() {
                self.client = Some(client);
                return Sdl3StreamItem::Connected;
            }
            self.back_off();
            return Sdl3StreamItem::Idle;
        };
        match client.read_event_or_timeout() {
            Ok(event) => {
                // Only a subscription that has proved usable resets the delay; an engine that
                // accepts and then drops us must not be retried in a tight loop.
                self.retry_after = SDL3_EVENT_RETRY_MIN;
                event.map_or(Sdl3StreamItem::Idle, Sdl3StreamItem::Event)
            }
            Err(_) => {
                self.client = None;
                self.wait_first = true;
                Sdl3StreamItem::Lost
            }
        }
    }

    fn back_off(&mut self) {
        self.stop.wait_timeout(self.retry_after);
        self.retry_after = (self.retry_after * 2).min(SDL3_EVENT_RETRY_MAX);
    }
}

/// Reads the console's events until the run stops, and keeps MCP automation informed of whether
/// physical input is visible. Returns whether the console was ever reached.
///
/// `on_connected` may block, so it runs before input counts as observed.
fn drive_sdl3_events(
    stream: &mut Sdl3EventStream,
    mcp: &crate::mcp::McpRuntime,
    vm_id: &str,
    mut on_connected: impl FnMut(),
    mut on_event: impl FnMut(&rpc_client::ConsoleEvent),
) -> bool {
    let mut observing = None;
    let mut ever_connected = false;
    while !stream.stop.is_stopped() {
        match stream.next() {
            Sdl3StreamItem::Connected => {
                ever_connected = true;
                on_connected();
                observing = Some(mcp.control.begin_observing(vm_id));
            }
            Sdl3StreamItem::Lost => {
                if let Some(token) = observing.take() {
                    mcp.control.end_observing(vm_id, token);
                }
                // Physical input is invisible from here on, so stop anything in progress.
                if !stream.stop.is_stopped() {
                    mcp.on_user_input(
                        vm_id,
                        Some("Lost sight of keyboard and mouse input; automation paused"),
                    );
                }
            }
            Sdl3StreamItem::Event(event) => {
                if matches!(
                    event,
                    rpc_client::ConsoleEvent::MenuAction { .. }
                        | rpc_client::ConsoleEvent::UserInputObserved { .. }
                ) {
                    mcp.on_user_input(
                        vm_id,
                        Some("User is interacting with the Mac; automation paused"),
                    );
                }
                on_event(&event);
            }
            Sdl3StreamItem::Idle => {}
        }
    }
    if let Some(token) = observing.take() {
        mcp.control.end_observing(vm_id, token);
    }
    // The run is over, so the user's Pause or Stop Control ends with it.
    mcp.control.resume(vm_id);
    ever_connected
}

pub(crate) fn claim_staged_guest_tools_attempt(
    stage_guest_tools_at_launch: bool,
    run_id: &Arc<AtomicU64>,
    attempted_run_id: &Arc<AtomicU64>,
) -> Option<u64> {
    if !stage_guest_tools_at_launch {
        return None;
    }
    let expected = run_id.load(Ordering::Acquire);
    if expected == 0 {
        return None;
    }
    let prev = attempted_run_id.load(Ordering::Acquire);
    if prev == expected {
        return None;
    }
    attempted_run_id
        .compare_exchange(prev, expected, Ordering::AcqRel, Ordering::Acquire)
        .ok()
        .map(|_| expected)
}

fn maybe_spawn_staged_guest_tools_after_boot(
    app: &tauri::AppHandle,
    mac_id: &str,
    stage_guest_tools_at_launch: bool,
    run_id: &Arc<AtomicU64>,
    attempted_run_id: &Arc<AtomicU64>,
) {
    let Some(expected) = claim_staged_guest_tools_attempt(
        stage_guest_tools_at_launch,
        run_id,
        attempted_run_id,
    ) else {
        return;
    };
    let app_cloned = app.clone();
    let id_cloned = mac_id.to_string();
    let _ = std::thread::Builder::new()
        .name(format!("staged-gt-{}", mac_id))
        .spawn(move || {
            if let Err(err) = crate::commands::optical::insert_staged_guest_tools_after_boot(
                &app_cloned,
                &id_cloned,
                expected,
            ) {
                eprintln!(
                    "Deferred Guest Tools insertion for {} (run {}): {}",
                    id_cloned, expected, err
                );
            }
        });
}

pub(crate) fn spawn_sdl3_event_thread(
    vm_id: String,
    vm_dir: std::path::PathBuf,
    stop_signal: ThumbnailStopSignal,
    app: tauri::AppHandle,
    stage_guest_tools_at_launch: bool,
    run_id: Arc<AtomicU64>,
    staged_gt_attempted_run: Arc<AtomicU64>,
) -> std::thread::JoinHandle<()> {
    std::thread::spawn(move || {
        use tauri::{Emitter, Manager};
        let mcp = app.state::<AppState>().mcp.clone();
        let mut stream = Sdl3EventStream::new(vm_dir, stop_signal);
        let ever_connected = drive_sdl3_events(
            &mut stream,
            &mcp,
            &vm_id,
            || {
                // Push initial guest status snapshot and VM display name as soon as the event stream connects.
                if let Some(app_state) = app.try_state::<AppState>() {
                    push_guest_status_snapshot_for_vm(&app_state, &vm_id);
                    if let Ok(profile) = vm::get_profile(&vm_id) {
                        push_guest_name_for_vm(&app_state, &vm_id, &profile.name);
                    }
                }
            },
            |event| {
                match event {
                    rpc_client::ConsoleEvent::FocusChanged { focused, .. } => {
                        if let Some(app_state) = app.try_state::<AppState>() {
                            if *focused {
                                if let Ok(mut guard) = app_state.last_focused_sdl3_vm_id.lock()
                                {
                                    *guard = Some(vm_id.clone());
                                }
                                sync_dock_emblem_from_app(&app);
                            }
                            if let Ok(mut gs) = app_state.guest_settings_state.lock() {
                                gs.focus_gate.record_focus(
                                    &vm_id,
                                    *focused,
                                    std::time::Instant::now(),
                                );
                            }
                        }
                    }
                    rpc_client::ConsoleEvent::SleepState { sleeping, .. } => {
                        if let Some(app_state) = app.try_state::<AppState>() {
                            if let Ok(mut guard) = app_state.sleeping_vm_ids.lock() {
                                if *sleeping {
                                    guard.insert(vm_id.clone());
                                } else {
                                    guard.remove(&vm_id);
                                }
                            }
                            if !sleeping {
                                if let Ok(mut host_guard) =
                                    app_state.host_sleep_paused_vm_ids.lock()
                                {
                                    host_guard.remove(&vm_id);
                                }
                            }
                        }
                        let sleep_payload =
                            serde_json::json!({ "id": &vm_id, "sleeping": sleeping });
                        if let Some(main_win) = app.get_webview_window("main") {
                            let _ = main_win.emit("vm-sleep-state", sleep_payload);
                        } else {
                            let _ = app.emit("vm-sleep-state", sleep_payload);
                        }
                    }
                    rpc_client::ConsoleEvent::GuestSettingsAction {
                        kind,
                        target,
                        value,
                        value_str,
                        ..
                    } => {
                        let decision = if let Some(app_state) = app.try_state::<AppState>() {
                            let caps = compute_guest_status_inputs_for_vm(&app_state, &vm_id)
                                .map(|inputs| guest_settings::GuestToggleCapabilities {
                                    can_toggle_resolution_lock: inputs.dynamic_resize_enabled,
                                    can_toggle_open_preview: inputs.printer_effective,
                                    ram_allowed_mask: inputs.ram_allowed_mask,
                                })
                                .unwrap_or_default();
                            app_state.guest_settings_state.lock().ok().map(|gs| {
                                guest_settings::validate_guest_action(
                                    &vm_id,
                                    kind,
                                    target,
                                    *value,
                                    value_str.as_deref(),
                                    &gs.focus_gate,
                                    caps,
                                    std::time::Instant::now(),
                                )
                            })
                        } else {
                            None
                        };
                        match decision {
                            Some(Ok(guest_settings::ValidatedGuestAction::OpenSection(_))) => {
                                // Cooperative macOS handoff before surfacing Mac Settings:
                                // ungrab mouse synchronously and yield activation to Tauri.
                                if let Some(app_state) = app.try_state::<AppState>() {
                                    let host_pid = std::process::id();
                                    for attempt in 0..5 {
                                        match with_borrowed_rpc(&app_state, &vm_id, |c| {
                                            c.yield_activation(host_pid)
                                        }) {
                                            Ok(_) => break,
                                            Err(err)
                                                if RpcOpError::classify(err.as_str())
                                                    .is_busy()
                                                    && attempt < 4 =>
                                            {
                                                std::thread::sleep(
                                                    std::time::Duration::from_millis(20),
                                                );
                                            }
                                            Err(_) => break,
                                        }
                                    }
                                }
                                let _ = activate_macos_process_pid(std::process::id());
                            }
                            Some(Ok(guest_settings::ValidatedGuestAction::SetToggle {
                                ..
                            })) => {}
                            Some(Ok(guest_settings::ValidatedGuestAction::SetVmName {
                                name,
                            })) => {
                                if let Some(app_state) = app.try_state::<AppState>() {
                                    if update_vm_setting_for_state(
                                        &vm_id, "name", &name, &app_state,
                                    )
                                    .is_ok()
                                    {
                                        let _ = app.emit(
                                            "vm-updated",
                                            serde_json::json!({ "id": &vm_id }),
                                        );
                                    }
                                }
                            }
                            Some(Ok(guest_settings::ValidatedGuestAction::SetRamMb {
                                ram_mb,
                            })) => {
                                if let Some(app_state) = app.try_state::<AppState>() {
                                    let ram_val = format!("{}M", ram_mb);
                                    if update_vm_setting_for_state(
                                        &vm_id, "ramsize", &ram_val, &app_state,
                                    )
                                    .is_ok()
                                    {
                                        let _ = app.emit(
                                            "vm-updated",
                                            serde_json::json!({ "id": &vm_id }),
                                        );
                                    }
                                }
                            }
                            _ => {
                                // Rejected by host allowlist, capability guard, or foreground-VM focus gate.
                                return;
                            }
                        }
                    }
                    rpc_client::ConsoleEvent::GuestToolsInstalled {
                        disc, cert, tz, ..
                    } => {
                        if let Some(validated) =
                            guest_tools::validate_installed_report(*disc, *cert, *tz)
                        {
                            if vm::record_guest_tools_installed(
                                &vm_id,
                                validated.disc_version.unwrap_or(0),
                                validated.cert_installed,
                                validated.tz_installed,
                            )
                            .is_ok()
                            {
                                let _ =
                                    app.emit("vm-updated", serde_json::json!({ "id": &vm_id }));
                            }
                        } else {
                            return;
                        }
                    }
                    rpc_client::ConsoleEvent::GuestReady { .. } => {
                        maybe_spawn_staged_guest_tools_after_boot(
                            &app,
                            &vm_id,
                            stage_guest_tools_at_launch,
                            &run_id,
                            &staged_gt_attempted_run,
                        );
                    }
                    // The pause is handled in `drive_sdl3_events`; skip forwarding these
                    // high-rate events to the WebView.
                    rpc_client::ConsoleEvent::UserInputObserved { .. } => return,
                    rpc_client::ConsoleEvent::ResizeRequested { .. } => {
                        if let Some(app_state) = app.try_state::<AppState>() {
                            app_state.mcp_frame_tracker.clear(&vm_id);
                        }
                    }
                    rpc_client::ConsoleEvent::HangState { hanging, .. } => {
                        if *hanging {
                            let sleeping = app
                                .try_state::<AppState>()
                                .and_then(|s| {
                                    s.sleeping_vm_ids.lock().ok().map(|g| g.contains(&vm_id))
                                })
                                .unwrap_or(false);
                            if sleeping {
                                return;
                            }
                        }
                    }
                    _ => {}
                }
                let payload = serde_json::json!({ "id": &vm_id, "event": event });
                if let Some(main_win) = app.get_webview_window("main") {
                    let _ = main_win.emit("sdl3-console-event", payload);
                } else {
                    let _ = app.emit("sdl3-console-event", payload);
                }
            },
        );
        // Nothing else was set up for a run that never connected, and the chrome sync below
        // takes `state.running`, which a failed launch may hold while joining this thread.
        if !ever_connected {
            // Permission given while it was starting must not wait for the next run. Takes no other lock.
            if let Some(app_state) = app.try_state::<AppState>() {
                app_state.mcp.clients.clear_session_grants_for_vm(&vm_id);
            }
            return;
        }
        if let Some(app_state) = app.try_state::<AppState>() {
            if let Ok(mut gs) = app_state.guest_settings_state.lock() {
                gs.remove_vm(&vm_id);
            }
            app_state.mcp.on_vm_stopped_or_restarted(&vm_id);
            app_state.mcp_frame_tracker.clear(&vm_id);
        }
    })
}

pub(crate) fn capture_sdl3_console_screenshot_from_vm_dir(
    vm_dir: &Path,
    session: u32,
) -> Result<Vec<u8>, String> {
    let mut rpc = Some(rpc_client::RpcClient::connect_from_vm(vm_dir)?);
    let peer = rpc
        .as_ref()
        .ok_or_else(|| "RPC connection missing".to_string())?
        .peer_pid()?;
    let mut channel = console_frame::Channel::new().map_err(|e| e.to_string())?;
    let snapshot = match channel.request(peer, session, |path| {
        console_frame::negotiate(&mut rpc, session, path)
    })? {
        console_frame::Snapshot::Pending => {
            std::thread::sleep(std::time::Duration::from_millis(50));
            channel.request(peer, session, |path| {
                console_frame::negotiate(&mut rpc, session, path)
            })?
        }
        other => other,
    };
    let frame = match snapshot {
        console_frame::Snapshot::Ready(frame) => frame,
        console_frame::Snapshot::Pending => {
            return Err("This Mac's display frame is still initializing.".to_string());
        }
        console_frame::Snapshot::Unavailable => {
            return Err("This Mac's display frame is not available yet.".to_string());
        }
    };
    let png_bytes = console_frame::capture_frame_to_png(&frame)?;
    console_frame::write_screenshot_atomic(vm_dir, &png_bytes)?;
    Ok(png_bytes)
}

pub(crate) fn spawn_sdl3_thumbnail_thread(
    vm_id: String,
    vm_dir: std::path::PathBuf,
    run_id: Arc<AtomicU64>,
    stop_signal: ThumbnailStopSignal,
    app: tauri::AppHandle,
) -> std::thread::JoinHandle<()> {
    std::thread::spawn(move || {
        use tauri::{Emitter, Manager};
        if stop_signal.wait_timeout(std::time::Duration::from_secs(2)) {
            return;
        }
        while !stop_signal.is_stopped() {
            let session = u32::try_from(run_id.load(Ordering::Acquire))
                .unwrap_or(1)
                .max(1);
            if capture_sdl3_console_screenshot_from_vm_dir(&vm_dir, session).is_ok() {
                let payload = serde_json::json!({ "id": &vm_id });
                if let Some(main_win) = app.get_webview_window("main") {
                    let _ = main_win.emit("vm-screenshot-updated", payload);
                } else {
                    let _ = app.emit("vm-screenshot-updated", payload);
                }
            }
            if stop_signal.wait_timeout(std::time::Duration::from_secs(10)) {
                break;
            }
        }
    })
}

pub(crate) fn emit_vm_sleep_state(app: &tauri::AppHandle, id: &str, sleeping: bool) {
    use tauri::{Emitter, Manager};
    let payload = serde_json::json!({ "id": id, "sleeping": sleeping });
    if let Some(main_win) = app.get_webview_window("main") {
        let _ = main_win.emit("vm-sleep-state", payload);
    } else {
        let _ = app.emit("vm-sleep-state", payload);
    }
}

pub(crate) fn perform_vm_sleep(
    app: Option<&tauri::AppHandle>,
    state: &AppState,
    id: &str,
    sleeping: bool,
    reason: &str,
    from_host_power: bool,
) -> Result<bool, String> {
    match with_borrowed_rpc(state, id, |client| {
        client.set_vm_sleep(sleeping, Some(reason))
    })? {
        Some(actual) => {
            if let Ok(mut guard) = state.sleeping_vm_ids.lock() {
                if actual {
                    guard.insert(id.to_string());
                } else {
                    guard.remove(id);
                }
            }
            if !from_host_power {
                if let Ok(mut host_guard) = state.host_sleep_paused_vm_ids.lock() {
                    host_guard.remove(id);
                }
            }
            if let Some(app) = app {
                emit_vm_sleep_state(app, id, actual);
            }
            Ok(actual)
        }
        None => Err("That Mac is not running".to_string()),
    }
}

#[cfg(target_os = "macos")]
pub(crate) fn handle_host_power_transition(app: &tauri::AppHandle, will_sleep: bool) {
    use tauri::Manager;
    let Some(app_state) = app.try_state::<AppState>() else {
        return;
    };
    if will_sleep {
        let already_sleeping = app_state
            .sleeping_vm_ids
            .lock()
            .map(|g| g.clone())
            .unwrap_or_default();
        let to_pause: Vec<String> = app_state
            .running
            .lock()
            .map(|r| {
                r.keys()
                    .filter(|id| !already_sleeping.contains(*id))
                    .cloned()
                    .collect()
            })
            .unwrap_or_default();
        for id in to_pause {
            if matches!(
                perform_vm_sleep(Some(app), &app_state, &id, true, "host-sleep", true),
                Ok(true)
            ) {
                if let Ok(mut host_guard) = app_state.host_sleep_paused_vm_ids.lock() {
                    host_guard.insert(id);
                }
            }
        }
    } else {
        let to_resume: Vec<String> = app_state
            .host_sleep_paused_vm_ids
            .lock()
            .map(|mut guard| guard.drain().collect())
            .unwrap_or_default();
        for id in to_resume {
            let _ = perform_vm_sleep(Some(app), &app_state, &id, false, "host-wake", true);
        }
    }
}

#[cfg(target_os = "macos")]
pub extern "C" fn on_host_power_event(will_sleep: libc::c_int, ctx: *mut libc::c_void) {
    if ctx.is_null() {
        return;
    }
    let app = unsafe { &*(ctx as *const tauri::AppHandle) };
    handle_host_power_transition(app, will_sleep != 0);
}

pub(crate) fn emit_sdl3_window_frame_changed(app: &tauri::AppHandle, id: &str) {
    let payload = serde_json::json!({ "id": id });
    if let Some(main_win) = app.get_webview_window("main") {
        let _ = main_win.emit("sdl3-window-frame-changed", payload);
    } else {
        let _ = app.emit("sdl3-window-frame-changed", payload);
    }
}

pub(crate) fn base64_encode(data: &[u8]) -> String {
    const CHARS: &[u8] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let mut result = String::with_capacity((data.len() + 2) / 3 * 4);
    for chunk in data.chunks(3) {
        let b0 = chunk[0] as u32;
        let b1 = if chunk.len() > 1 { chunk[1] as u32 } else { 0 };
        let b2 = if chunk.len() > 2 { chunk[2] as u32 } else { 0 };
        let n = (b0 << 16) | (b1 << 8) | b2;
        result.push(CHARS[((n >> 18) & 63) as usize] as char);
        result.push(CHARS[((n >> 12) & 63) as usize] as char);
        if chunk.len() > 1 {
            result.push(CHARS[((n >> 6) & 63) as usize] as char);
        } else {
            result.push('=');
        }
        if chunk.len() > 2 {
            result.push(CHARS[(n & 63) as usize] as char);
        } else {
            result.push('=');
        }
    }
    result
}

/// Ensure the RPC client is connected for a running VM (lazy connect)
pub(crate) fn ensure_rpc(running: &mut HashMap<String, RunningVm>, id: &str) -> Result<(), String> {
    let vm = running.get_mut(id).ok_or("That Mac is not running")?;
    if vm.rpc.is_some() {
        return Ok(());
    }
    if vm.rpc_borrowed {
        // Borrowed, not absent. Connecting a second socket here would produce a client
        // the emulator never reads from -- see RunningVm::rpc_borrowed.
        return Err("This Mac is busy with a disk operation. Try again in a moment.".to_string());
    }
    let vm_dir = vm::vm_dir_for(id);
    match rpc_client::RpcClient::connect_from_vm(&vm_dir) {
        Ok(client) => {
            vm.rpc = Some(client);
            Ok(())
        }
        Err(e) => Err(format!("RPC not available yet: {}", e)),
    }
}

pub(crate) async fn run_blocking<T: Send + 'static>(
    task_name: &'static str,
    work: impl FnOnce() -> Result<T, String> + Send + 'static,
) -> Result<T, String> {
    tauri::async_runtime::spawn_blocking(work)
        .await
        .map_err(|e| format!("{task_name} failed: {e}"))?
}

pub(crate) async fn run_blocking_state<T: Send + 'static>(
    app: tauri::AppHandle,
    task_name: &'static str,
    work: impl FnOnce(&AppState) -> Result<T, String> + Send + 'static,
) -> Result<T, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let state = app.state::<AppState>();
        work(&state)
    })
    .await
    .map_err(|e| format!("{task_name} failed: {e}"))?
}

pub(crate) fn base64_decode(input: &str) -> Result<Vec<u8>, String> {
    const TABLE: [u8; 128] = {
        let mut t = [255u8; 128];
        let chars = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        let mut i = 0;
        while i < 64 {
            t[chars[i] as usize] = i as u8;
            i += 1;
        }
        t
    };
    // Invalid characters used to decode as 0 or 255 with an Ok result, so a malformed payload
    // became garbage bytes instead of an error the caller could act on. Whitespace and a
    // missing trailing padding are still accepted, as before.
    let sextet = |byte: u8| -> Result<u8, String> {
        match TABLE.get(byte as usize).copied() {
            Some(value) if value != 255 => Ok(value),
            _ => Err("invalid base64 character".to_string()),
        }
    };
    let mut out = Vec::with_capacity(input.len() * 3 / 4);
    let bytes: Vec<u8> = input
        .bytes()
        .filter(|&b| b != b'\n' && b != b'\r' && b != b' ')
        .collect();
    for chunk in bytes.chunks(4) {
        if chunk.len() < 2 {
            // One leftover character carries six bits and cannot encode a byte.
            return Err("truncated base64 input".to_string());
        }
        let a = sextet(chunk[0])?;
        let b = sextet(chunk[1])?;
        out.push((a << 2) | (b >> 4));
        if chunk.len() > 2 && chunk[2] != b'=' {
            let c = sextet(chunk[2])?;
            out.push((b << 4) | (c >> 2));
            if chunk.len() > 3 && chunk[3] != b'=' {
                let d = sextet(chunk[3])?;
                out.push((c << 6) | d);
            }
        }
    }
    Ok(out)
}

pub(crate) fn send_vm_signal(pid: u32, signal: i32, action: &str) -> Result<(), String> {
    #[cfg(unix)]
    {
        let result = unsafe { libc::kill(pid as libc::pid_t, signal) };
        if result == 0 {
            Ok(())
        } else {
            Err(format!(
                "Could not {}: {}",
                action,
                std::io::Error::last_os_error()
            ))
        }
    }
    #[cfg(not(unix))]
    {
        let _ = (pid, signal);
        Err(format!("Cannot {} on this platform", action))
    }
}

pub(crate) fn send_signal_to_vm_process_tree(
    id: Option<&str>,
    managed_by_sheep: bool,
    wrapper_pid: u32,
    signal: i32,
    action: &str,
) -> Result<(), String> {
    #[cfg(unix)]
    {
        // Also signal any leased SheepShaver descendant explicitly in case it created its own
        // session/group, then signal the entire `-pgid` group when wrapper_pid is a pgrp leader
        // (`process_group(0)`). Avoid `-pgid` when a test child shares the test runner's pgrp.
        if managed_by_sheep {
            if let Some(vm_id) = id {
                if let Ok(emu_pid) = managed_emulator_pid(vm_id, wrapper_pid) {
                    if emu_pid != wrapper_pid {
                        let _ = unsafe { libc::kill(emu_pid as libc::pid_t, signal) };
                    }
                }
            }
        }
        let pgid = unsafe { libc::getpgid(wrapper_pid as libc::pid_t) };
        if pgid == wrapper_pid as libc::pid_t && pgid > 1 {
            let group_res = unsafe { libc::kill(-pgid, signal) };
            if group_res == 0 {
                return Ok(());
            }
        }
        send_vm_signal(wrapper_pid, signal, action)
    }
    #[cfg(not(unix))]
    {
        let _ = (id, managed_by_sheep);
        send_vm_signal(wrapper_pid, signal, action)
    }
}

/// Wall-clock ms since the Unix epoch, the same clock the frontend's `Date.now()` reads.
pub(crate) fn now_unix_ms() -> u64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_millis() as u64)
        .unwrap_or(0)
}

/// Only managed New World Macs outside New Classic (`MachineProfileIsNewWorld()` in C++)
/// restart in-process on `SIGHUP` / `CUDA_CMD_RESET_SYSTEM`; Old World and New Classic stop
/// cleanly (`power_off_requested = true`, exit 0) instead of restarting (`main_unix.cpp`).
pub(crate) fn guest_restart_refusal(
    managed_by_sheep: bool,
    architecture: &str,
) -> Result<(), String> {
    if !managed_by_sheep {
        return Err(
            "Restart is only supported for New World Macs. Use Shut Down on an Old World Mac."
                .into(),
        );
    }
    if architecture == system_architecture::NEWCLASSIC {
        return Err("Restart is not supported in New Classic mode. Use Shut Down instead.".into());
    }
    Ok(())
}

pub(crate) struct WritableConvergeGuard {
    pub(crate) in_flight: Arc<Mutex<HashSet<(String, u64)>>>,
    pub(crate) key: (String, u64),
}

impl Drop for WritableConvergeGuard {
    fn drop(&mut self) {
        let mut set = self.in_flight.lock().unwrap_or_else(|e| e.into_inner());
        set.remove(&self.key);
    }
}

/// Lock ordering: always acquire `writable_converged` before `writable_converging`.
pub(crate) fn claim_pending_volume_convergences(
    candidates: &[(String, u64)],
    state: &AppState,
) -> Vec<(String, u64, WritableConvergeGuard)> {
    let done = state
        .writable_converged
        .lock()
        .unwrap_or_else(|e| e.into_inner());
    let mut in_flight = state
        .writable_converging
        .lock()
        .unwrap_or_else(|e| e.into_inner());
    let mut claimed = Vec::new();
    for (id, run_id) in candidates {
        if done.get(id).copied() == Some(*run_id) {
            continue;
        }
        let key = (id.clone(), *run_id);
        if in_flight.insert(key.clone()) {
            claimed.push((
                id.clone(),
                *run_id,
                WritableConvergeGuard {
                    in_flight: Arc::clone(&state.writable_converging),
                    key,
                },
            ));
        }
    }
    claimed
}

pub(crate) fn converge_one_pending_volume(id: &str, run_id: u64, state: &AppState) {
    let Ok(profile) = vm::get_profile(id) else {
        return;
    };
    let vm_dir = vm::vm_dir_for(id);
    if profile.os93_setup.is_some() {
        return;
    }
    let attachable_paths: Vec<String> = profile
        .writable_volumes
        .iter()
        .filter(|volume| volume_attachable_at_launch(&vm_dir, volume))
        .map(|volume| volume.path.clone())
        .collect();
    if attachable_paths.is_empty() {
        let mut done = state
            .writable_converged
            .lock()
            .unwrap_or_else(|e| e.into_inner());
        if done.get(id).copied().unwrap_or(0) < run_id {
            done.insert(id.to_string(), run_id);
        }
        return;
    }
    if let Ok(status) = get_writable_volumes_for_state(id, state) {
        if status.running
            && status.driver_open
            && attachable_paths.iter().all(|path| {
                status
                    .volumes
                    .iter()
                    .any(|volume| &volume.path == path && volume.present)
            })
        {
            let mut done = state
                .writable_converged
                .lock()
                .unwrap_or_else(|e| e.into_inner());
            if done.get(id).copied().unwrap_or(0) < run_id {
                done.insert(id.to_string(), run_id);
            }
        }
    }
}

pub(crate) fn converge_pending_volumes_nonblocking(
    app: &tauri::AppHandle,
    candidates: &[(String, u64)],
    state: &AppState,
) {
    for (id, run_id, guard) in claim_pending_volume_convergences(candidates, state) {
        let app_clone = app.clone();
        tauri::async_runtime::spawn_blocking(move || {
            let _guard = guard;
            let state = app_clone.state::<AppState>();
            converge_one_pending_volume(&id, run_id, &state);
        });
    }
}

#[derive(serde::Serialize)]
#[serde(rename_all = "camelCase")]
pub struct VmLaunchInfo {
    pub(crate) launched_at_ms: u64,
    pub(crate) run_id: u64,
    pub(crate) unclassic_disk_attached: bool,
}

#[derive(Debug, Clone, serde::Serialize)]
#[serde(rename_all = "camelCase")]
pub struct MachineTypeStatus {
    pub(crate) configured: String,
    pub(crate) effective_next_start: String,
    pub(crate) running_as: Option<String>,
    pub(crate) host_has_internal_battery: bool,
}

#[derive(Debug)]
pub enum VmLifecycleEvent {
    Stopped {
        id: String,
        code: Option<i32>,
        admission_timed_out: bool,
    },
}

/// Reap completed wrappers and publish Stopped lifecycle events (#3360: guest Restart
/// runs in-process inside the same emulator PID; the #460 exit-75 relaunch path is retired).
/// Kept state-independent so the packaged acceptance CLI can exercise this production seam
/// without macOS Accessibility permission.
pub fn join_reaped_threads(handles: Vec<std::thread::JoinHandle<()>>) {
    for handle in handles {
        let _ = handle.join();
    }
}

pub(crate) fn refresh_running_vms(
    running: &mut HashMap<String, RunningVm>,
    inspector: &Arc<Mutex<HashMap<String, VmInspectorState>>>,
) -> Vec<VmLifecycleEvent> {
    let (events, threads) = refresh_running_vms_collecting(running, inspector);
    join_reaped_threads(threads);
    events
}

/// Give the log reader a moment to deliver the last lines of an engine that has just ended.
///
/// The engine names the reason for exit 70 only in its log, so judging the exit first can lose the
/// reason. The bound matters because the caller holds the lock that every window reads the running
/// Macs through, and a helper program that inherited the log can keep it open after the engine is
/// gone. When the bound runs out the stop is judged on what was read, as it always was.
fn wait_for_last_log_lines(reader: &std::thread::JoinHandle<()>) {
    let deadline = std::time::Instant::now() + std::time::Duration::from_secs(1);
    while !reader.is_finished() && std::time::Instant::now() < deadline {
        std::thread::sleep(std::time::Duration::from_millis(5));
    }
}

pub fn refresh_running_vms_collecting(
    running: &mut HashMap<String, RunningVm>,
    inspector: &Arc<Mutex<HashMap<String, VmInspectorState>>>,
) -> (Vec<VmLifecycleEvent>, Vec<std::thread::JoinHandle<()>>) {
    let mut dead: Vec<String> = Vec::new();
    let mut disk_was_busy: HashSet<String> = HashSet::new();
    let mut events = Vec::new();
    let mut reaped_threads = Vec::new();
    for (id, r) in running.iter_mut() {
        if let Some(sound) = r.startup_sound.as_mut() {
            sound.reap_if_finished();
        }
        match r.child.try_wait() {
            Ok(Some(status)) => {
                r.thumbnail_stop.stop();
                if let Some(reader) = r.reader_thread.take() {
                    if r.os93_companion.is_some()
                        || status.code() == Some(boot_admission::SOFTWARE_FAILURE_EXIT_CODE)
                    {
                        wait_for_last_log_lines(&reader);
                    }
                    reaped_threads.push(reader);
                }
                if let Some(ev_thread) = r.event_thread.take() {
                    reaped_threads.push(ev_thread);
                }
                if let Some(thumb) = r.thumbnail_thread.take() {
                    reaped_threads.push(thumb);
                }
                #[cfg(unix)]
                let signal = std::os::unix::process::ExitStatusExt::signal(&status);
                #[cfg(not(unix))]
                let signal: Option<i32> = None;
                let detail = format!(
                    "Target validation stopped before {} reached a settled Finder desktop ({}).",
                    vm::get_profile(id).ok().and_then(|profile|
                        native_target::NativeTarget::declared(profile.os_target.as_deref()).ok())
                        .map(|target| target.name()).unwrap_or("the declared Mac OS target"),
                    match (status.code(), signal) {
                        (Some(code), _) => format!("exit {code}"),
                        (None, Some(signal)) => boot_admission::describe_signal(signal),
                        (None, None) => "unknown exit status".into(),
                    }
                );
                // #2979 / #3512: a launch that ended before admission never started a guest, and
                // a post-admission exit 70 (`EX_SOFTWARE`) means the emulator stopped fail-closed
                // (e.g. StartRuntime failure during Restart). Record it for Library and Console.
                let (log_tail, force_stopped_child) = inspector
                    .lock()
                    .ok()
                    .and_then(|states| {
                        states.get(id).map(|s| (s.log_tail.clone(), s.force_stopped_child.clone()))
                    })
                    .unwrap_or_default();
                let force_stopped =
                    force_stopped_child.is_some_and(|child| Arc::ptr_eq(&child, &r.run_id));
                let admission_timeout = r.launch_queue.lock().ok().and_then(|q| {
                    boot_admission::exit_report(&q, status.code(), r.managed_by_sheep, &log_tail)
                        .or_else(|| {
                            // A signal leaves no exit code, so `exit_report` cannot judge it.
                            boot_admission::signal_exit_report(
                                &q,
                                signal?,
                                r.managed_by_sheep,
                                force_stopped,
                                &log_tail,
                            )
                        })
                });
                let admission_timed_out = admission_timeout.as_ref().is_some_and(|q| q.timed_out);
                // A busy disk ends the engine before the guest runs. That says nothing about the
                // installed system, so a new Mac's first start stays pending, not failed.
                if admission_timeout.as_ref().is_some_and(|q| q.disk_in_use.is_some()) {
                    disk_was_busy.insert(id.clone());
                } else {
                    record_background_manifest_result(
                        id,
                        "record failed target",
                        vm::fail_native_target_boot(id, &detail),
                        inspector,
                        None,
                    );
                }
                if let Ok(mut states) = inspector.lock() {
                    states.entry(id.clone()).or_default().admission_timeout = admission_timeout;
                }
                // The storage reservation is still held here. No relaunch or
                // stopped-disk operation can compete with guest verification.
                if !disk_was_busy.contains(id) {
                    if let Err(detail) = crate::commands::os93::finish(
                        id, &r._storage_lock, r.os93_companion.as_ref(),
                        status.success() && !force_stopped && !admission_timed_out,
                    ) {
                        eprintln!("[OS93] {id}: could not confirm installation: {detail}");
                    }
                }
                events.push(VmLifecycleEvent::Stopped {
                    id: id.clone(),
                    code: status.code(),
                    admission_timed_out,
                });
                dead.push(id.clone());
            }
            Err(error) => {
                // Failed inspection is unknown ownership, not process exit.
                // Preserve the entry and its lease; never publish Stopped here.
                eprintln!("[LIFECYCLE] ownership unknown for '{}': {}", id, error);
            }
            Ok(None) => {}
        }
    }
    let mut removed = Vec::new();
    for id in &dead {
        if let Some(rv) = running.remove(id) {
            removed.push((id.clone(), rv));
        }
    }
    // Clear session media before dropping RunningVm releases the storage lock and deletes
    // the staged Guest Services disc. Stopped observers then see an empty optical drive.
    for (id, rv) in &removed {
        native_launcher::remove_launch_receipt(&vm::vm_dir_for(id));
        let mac_dir = vm::vm_dir_for(id);
        let pruned_res = vm::prune_session_only_volumes_with_lock(id, &rv._storage_lock)
            .and_then(prune_session_optical_media);
        if pruned_res.is_ok() {
            let active_optical = vm::get_profile(id)
                .ok()
                .and_then(|p| p.runtime_optical_media)
                .map(std::path::PathBuf::from);
            snapshots::gc_snapshot_optical(
                &snapshots::snapshots_root(&mac_dir),
                active_optical.as_deref(),
            );
        }
        record_background_manifest_result(
            id,
            "prune session media",
            pruned_res,
            inspector,
            None,
        );
    }
    drop(removed);
    // #3013: a journey Mac's Software Update schedule is turned off at a STOP, after the entry
    // (and with it the run's storage lease) is gone, so the step takes the lease itself and the
    // Mac cannot be relaunched mid-edit.
    // Failures are recorded in the Mac's receipt and here; they never block the stop itself.
    // A start refused for a busy disk is not a stop: no guest ran, and the disk is somebody else's
    // to write. The step stays due for the next real stop.
    for event in &events {
        let VmLifecycleEvent::Stopped { id, .. } = event;
        if disk_was_busy.contains(id) {
            continue;
        }
        match software_update::after_stop(id) {
            Ok(Some(receipt)) => eprintln!(
                "[SU-SCHEDULE] '{}': {} ({})",
                id,
                receipt.state,
                receipt
                    .before_schedule
                    .as_deref()
                    .or(receipt.detail.as_deref())
                    .unwrap_or("-")
            ),
            Ok(None) => {}
            Err(detail) => eprintln!(
                "[SU-SCHEDULE] '{}': not applied at this stop: {}",
                id, detail
            ),
        }
    }
    (events, reaped_threads)
}

/// Thread-safe queue of file/bundle paths opened via `--open` or macOS `RunEvent::Opened`.
///
/// Cold-start AppleEvents (`RunEvent::Opened`) and CLI `--open PATH` arrive before the
/// WebView mounts its JS event listeners. Queuing here and letting the Library window drain
/// via `take_pending_open_paths` once ready guarantees zero dropped opens without
/// auto-booting. Credits: Em Adespoton (`adespoton`, `dadanobel/ptolemy#14`) and
/// Christian Bauer (Frodo 4.5).
#[derive(Default)]
pub struct PendingOpenQueue(Mutex<Vec<String>>);
impl PendingOpenQueue {
    pub fn new(initial: Vec<String>) -> Self {
        Self(Mutex::new(initial))
    }

    pub(crate) fn enqueue(&self, paths: Vec<String>) {
        let mut guard = self.0.lock().unwrap_or_else(|e| e.into_inner());
        for path in paths {
            if !path.is_empty() {
                guard.push(path);
            }
        }
    }

    pub(crate) fn drain(&self) -> Vec<String> {
        let mut guard = self.0.lock().unwrap_or_else(|e| e.into_inner());
        std::mem::take(&mut *guard)
    }
}

pub(crate) fn strip_trailing_slash(raw: String) -> String {
    if raw.len() > 1 {
        raw.trim_end_matches('/').to_string()
    } else {
        raw
    }
}

pub(crate) fn normalize_open_arg(raw: &str) -> Result<String, String> {
    let trimmed = raw.trim();
    if trimmed.is_empty() {
        return Err("--open requires a non-empty file or bundle path.".into());
    }
    if trimmed.starts_with("file://") {
        let url = tauri::Url::parse(trimmed)
            .map_err(|e| format!("Invalid --open file URL {trimmed:?}: {e}"))?;
        let path = url
            .to_file_path()
            .map_err(|()| format!("Invalid --open file URL {trimmed:?}: not a local path"))?;
        return Ok(strip_trailing_slash(path.to_string_lossy().into_owned()));
    }
    Ok(strip_trailing_slash(trimmed.to_string()))
}

pub fn parse_open_paths_from_args(args: &[String]) -> Result<Vec<String>, String> {
    let mut paths = Vec::new();
    let mut i = 1usize;
    while i < args.len() {
        let arg = &args[i];
        if arg == "--open" {
            let next = args
                .get(i + 1)
                .ok_or_else(|| "usage: SheepStation --open <path>".to_string())?;
            if next.starts_with("--") {
                return Err("usage: SheepStation --open <path>".to_string());
            }
            paths.push(normalize_open_arg(next)?);
            i += 2;
            continue;
        }
        if let Some(rest) = arg.strip_prefix("--open=") {
            paths.push(normalize_open_arg(rest)?);
        }
        i += 1;
    }
    Ok(paths)
}

#[cfg(target_os = "macos")]
pub(crate) fn opened_urls_to_paths(urls: &[tauri::Url]) -> Vec<String> {
    urls.iter()
        .filter_map(|url| {
            if url.scheme() == "file" {
                url.to_file_path()
                    .ok()
                    .map(|p| strip_trailing_slash(p.to_string_lossy().into_owned()))
            } else {
                None
            }
        })
        .collect()
}

#[cfg(target_os = "macos")]
pub fn handle_run_event_opened(app: &tauri::AppHandle, urls: Vec<tauri::Url>) {
    let paths = opened_urls_to_paths(&urls);
    if paths.is_empty() {
        return;
    }
    app.state::<PendingOpenQueue>().enqueue(paths);
    show_library_window(app);
    if let Some(window) = app.get_webview_window("main") {
        let _ = window.emit("open-paths-available", ());
    }
}

pub(crate) fn find_emulator_binary() -> Result<String, String> {
    emulator_locator::locate().map(|path| path.to_string_lossy().to_string())
}

pub(crate) fn find_faq_md() -> Option<std::path::PathBuf> {
    use std::path::PathBuf;
    let mut candidates = Vec::new();
    if let Ok(exe) = std::env::current_exe() {
        if let Some(dir) = exe.parent() {
            candidates.push(dir.join("../Resources/docs/FAQ.md"));
            candidates.push(dir.join("../../../../docs/FAQ.md"));
        }
    }
    candidates.push(PathBuf::from("docs/FAQ.md"));
    candidates.push(PathBuf::from("../docs/FAQ.md"));
    candidates.into_iter().find(|p| p.is_file())
}

/// The status line for a located engine, in the user's terms: which engine is in use and why.
pub(crate) fn emulator_status_for(
    located: emulator_locator::Located,
    bundled_available: bool,
) -> EmulatorStatus {
    use emulator_locator::EngineSource;
    let detail = match located.source {
        EngineSource::Bundled => "Using the SheepShaver engine built into SheepStation.",
        EngineSource::Chosen if bundled_available => {
            "Using the SheepShaver you chose instead of the built-in engine."
        }
        EngineSource::Chosen => "Using the SheepShaver you chose.",
        EngineSource::Environment => "Using the SheepShaver named by $NS_SLOT_BINARY.",
        EngineSource::Discovered => "SheepShaver is ready.",
    };
    // Identify on every status read rather than caching: the user can rebuild or replace the
    // file between reads, and the read is one pass over an ~8 MB file. Only status reporting
    // pays for it; `find_emulator_binary` (every launch) does not. A warning never blocks: the
    // #2529 decision allows another NewSheep build, including one older than the marker.
    let (identity, sheepssl_support, printer_contract) =
        engine_identity::scan_with_printer(&located.path);
    let identified = matches!(identity, engine_identity::EngineIdentity::NewSheep { .. });
    let offer_back = bundled_available && located.source == EngineSource::Chosen;
    let gs = printer::ghostscript_status();
    EmulatorStatus {
        found: true,
        path: located.path.to_string_lossy().to_string(),
        detail: detail.to_string(),
        source: located.source.as_str().to_string(),
        bundled_available,
        identified,
        warning: engine_identity::warning_for(&identity, offer_back),
        sheepssl: sheepssl_support.contract.is_some(),
        sheepssl_automatic_on: sheepssl_support.automatic_on,
        sheepssl_simplify: sheepssl_support.simplify,
        sheepssl_simplify_automatic_on: sheepssl_support.simplify_automatic_on,
        printer: printer_contract.is_some(),
        ghostscript_available: gs.available,
        ghostscript_source: gs.source.to_string(),
        ghostscript_managed_installed: gs.managed_installed,
        ghostscript_installer_available: gs.installer_available,
        ghostscript_version: gs.version,
        ghostscript_installer_bytes: gs.installer_bytes,
        default_printer_dir: printer::default_printer_dir()
            .map(|p| p.to_string_lossy().into_owned())
            .unwrap_or_default(),
    }
}

pub(crate) fn current_emulator_status() -> EmulatorStatus {
    let bundled_available = emulator_locator::bundled().is_some();
    match emulator_locator::locate_detailed() {
        Ok(located) => emulator_status_for(located, bundled_available),
        Err(detail) => {
            let gs = printer::ghostscript_status();
            EmulatorStatus {
                found: false,
                path: String::new(),
                detail,
                source: String::new(),
                bundled_available,
                identified: false,
                warning: None,
                sheepssl: false,
                sheepssl_automatic_on: false,
                sheepssl_simplify: false,
                sheepssl_simplify_automatic_on: false,
                printer: false,
                ghostscript_available: gs.available,
                ghostscript_source: gs.source.to_string(),
                ghostscript_managed_installed: gs.managed_installed,
                ghostscript_installer_available: gs.installer_available,
                ghostscript_version: gs.version,
                ghostscript_installer_bytes: gs.installer_bytes,
                default_printer_dir: printer::default_printer_dir()
                    .map(|p| p.to_string_lossy().into_owned())
                    .unwrap_or_default(),
            }
        }
    }
}

#[derive(serde::Serialize)]
#[serde(rename_all = "camelCase")]
pub struct EmulatorStatus {
    pub(crate) found: bool,
    pub(crate) path: String,
    pub(crate) detail: String,
    /// `bundled`, `chosen`, `environment` or `discovered`; empty when nothing was found.
    pub(crate) source: String,
    /// Whether this app carries its own engine, so the UI can offer to return to it.
    pub(crate) bundled_available: bool,
    /// Whether the engine carries the NewSheep marker (`engine_identity.rs`).
    pub(crate) identified: bool,
    /// Plain-language warning when it does not; shown, never enforced.
    pub(crate) warning: Option<String>,
    /// Whether the engine was built with the SheepSSL bridge (`--with-sheepssl`, #3725). Mac
    /// Settings shows the per-Mac SheepSSL setting as unavailable when false.
    pub(crate) sheepssl: bool,
    /// Whether this engine turns SheepSSL on for a Mac left on Automatic (the engine's
    /// `NewSheep-Engine-SheepSSL-Auto/on` marker, #3757). Mac Settings says "Automatic:
    /// currently on/off" from it.
    pub(crate) sheepssl_automatic_on: bool,
    /// Whether the engine reads the per-Mac `sheepssl_simplify` pref (#47, the
    /// `NewSheep-Engine-Capability/sheepssl-simplify/1` marker). Mac Settings greys "Simplify
    /// modern web pages" when false.
    pub(crate) sheepssl_simplify: bool,
    /// Whether that engine simplifies pages for a Mac left on Automatic
    /// (`NewSheep-Engine-SheepSSL-Simplify-Auto/on`).
    pub(crate) sheepssl_simplify_automatic_on: bool,
    /// Whether the engine carries the in-process PDF printer capability marker (Issue #13).
    pub(crate) printer: bool,
    /// Whether Ghostscript (`gs`) is available to convert guest PostScript to PDF.
    pub(crate) ghostscript_available: bool,
    /// Where Ghostscript was found: `"system"`, `"managed"`, or `"none"`.
    pub(crate) ghostscript_source: String,
    /// Whether SheepStation's managed Ghostscript converter is installed on disk.
    pub(crate) ghostscript_managed_installed: bool,
    /// Whether the bundled PDF converter manifest has a pinned download for this host.
    pub(crate) ghostscript_installer_available: bool,
    /// Version of the installed or available standalone Ghostscript PDF converter.
    pub(crate) ghostscript_version: String,
    /// Expected download size in bytes for the standalone Ghostscript converter archive.
    pub(crate) ghostscript_installer_bytes: u64,
    /// Default host directory where finished PDFs/PS files are saved.
    pub(crate) default_printer_dir: String,
}

/// When the bundled engine sits inside `SheepStation Machine.app/Contents/MacOS/SheepShaver`,
/// return the enclosing `.app` bundle so `xattr` clears/checks the helper bundle and its
/// `Contents/Frameworks/*.dylib` closure rather than only the Mach-O executable.
pub(crate) fn quarantine_target(path: &Path) -> &Path {
    if let Some(macos_dir) = path
        .parent()
        .filter(|p| p.file_name().is_some_and(|n| n == "MacOS"))
    {
        if let Some(contents_dir) = macos_dir
            .parent()
            .filter(|p| p.file_name().is_some_and(|n| n == "Contents"))
        {
            if let Some(bundle_dir) = contents_dir.parent().filter(|p| {
                p.file_name()
                    .and_then(|n| n.to_str())
                    .is_some_and(|n| n == "SheepStation Machine.app")
            }) {
                return bundle_dir;
            }
        }
    }
    path
}

/// Open the VM library folder itself, for a user whose library cannot be read.
/// Where this app keeps its Macs, so App Settings can show it without an error first.
///
/// The path was previously only reachable through `reveal_vm_library`, which opens Finder --
/// there was no way to simply LOOK at it. Returns the path whether or not it exists yet; a
/// library that has not been created is a fact worth showing, not an error.
/// Where staged software images accumulate, and how much room they take.
///
/// The cache is content-addressed and had no UI of any kind: no way to see it, no way to clear
/// it, and no eviction. Reported at 12 GB on a maintainer's machine (#1007 item 3).
#[derive(serde::Serialize)]
#[serde(rename_all = "camelCase")]
pub struct StagedCacheStatus {
    pub(crate) path: String,
    pub(crate) exists: bool,
    pub(crate) entries: usize,
    pub(crate) bytes: u64,
    /// Entries a Mac currently has in its drive, which clearing must not touch.
    pub(crate) in_use: usize,
}

/// Cache files currently named by some Mac's runtime optical media.
///
/// The load-bearing safety rule for clearing. A staged image is not merely a download -- it can
/// BE the disc a Mac has in its drive, because `runtime_optical_media` points straight into this
/// directory. Deleting one would leave that Mac holding a path to nothing, and the failure would
/// surface later as a broken disc rather than as anything to do with a cache.
pub(crate) fn staged_images_in_use() -> std::collections::HashSet<std::path::PathBuf> {
    vm::list_profiles()
        .into_iter()
        .filter_map(|profile| profile.runtime_optical_media)
        .map(std::path::PathBuf::from)
        .collect()
}

pub fn staged_cache_dir() -> std::path::PathBuf {
    vm::vm_library_path()
        .parent()
        .map(|parent| parent.join("staged"))
        .unwrap_or_else(|| std::path::PathBuf::from("staged"))
}

/// Whether one cached file may be deleted, given what the Macs are currently holding.
///
/// Pure, and separated from the walk deliberately: this is the only rule in the cache work that
/// can LOSE something a user cares about. A staged image can BE the disc a Mac has in its
/// drive, so deleting the wrong one surfaces later as a broken disc with nothing pointing back
/// at a cache. A rule like that should be provable without a filesystem, and it is tested below.
pub(crate) fn staged_entry_is_deletable(
    path: &std::path::Path,
    in_use: &std::collections::HashSet<std::path::PathBuf>,
) -> bool {
    if in_use.contains(path) {
        return false;
    }
    // A rename sidecar shares its image's key, so it goes when the image goes and STAYS when
    // the image stays -- otherwise a held disc loses the record of what its files were called
    // before Mac OS shortened them, and nothing would report that it had gone.
    if let Some(stem) = path
        .file_name()
        .and_then(|name| name.to_str())
        .and_then(|name| name.strip_suffix(".renames.json"))
    {
        return !in_use
            .iter()
            .any(|used| used.file_stem().and_then(|s| s.to_str()) == Some(stem));
    }
    true
}

#[derive(serde::Serialize)]
#[serde(rename_all = "camelCase")]
pub struct LibraryLocation {
    pub(crate) exists: bool,
    pub(crate) path: String,
}

pub(crate) fn resolve_allowed_printer_dir(
    vm_id: Option<&str>,
) -> Result<std::path::PathBuf, String> {
    if let Some(id) = vm_id.map(str::trim).filter(|s| !s.is_empty()) {
        if id.contains('/') || id.contains('\\') || id.contains("..") {
            return Err("Invalid Mac identifier.".into());
        }
        vm::get_profile(id)?;
        let pf = prefs::load_prefs(&vm::vm_dir_for(id).join("prefs")).ok();
        return printer::effective_printer_dir(
            pf.as_ref().and_then(|p| p.get(printer::PRINTER_DIR_PREF)),
        )
        .ok_or_else(|| "Could not determine the active prints folder.".to_string());
    }
    printer::default_printer_dir()
        .ok_or_else(|| "Could not determine the active prints folder.".to_string())
}

/// Bring the Mac Library back, recreating it if its window is gone.
///
/// Closing the Library used to leave the app running with no window and no way back: Tauri does not
/// reopen a closed window, and every other window belongs to a specific Mac. The process stayed
/// alive, unreachable, until it was killed from Activity Monitor -- which is also the state the
/// quit guard warns about, reached by the ordinary red close button rather than by quitting.
pub fn show_library_window(app: &tauri::AppHandle) {
    show_library_window_for_command(app, None);
}

pub fn library_window_url(command: Option<&str>) -> String {
    // Only these non-destructive, Library-level commands may run after startup.
    // Carrying the first command in the URL survives a newly created WebView
    // not having registered its event listener yet.
    match command {
        Some(
            command @ ("app.settings"
            | "file.import"
            | "file.newmac"
            | "help.faq"
            | "help.acknowledgements"),
        ) => format!("index.html?library-menu={command}"),
        _ => "index.html".into(),
    }
}

pub(crate) fn active_running_vm_ids_for_quit(state: &AppState) -> Vec<String> {
    let (ids, reaped_threads) = {
        // Lock ordering: always acquire `running` before `launches_in_flight`.
        let mut running = state.running.lock().unwrap_or_else(|e| e.into_inner());
        let (_, threads) = refresh_running_vms_collecting(&mut running, &state.inspector);
        let in_flight = state
            .launches_in_flight
            .lock()
            .unwrap_or_else(|e| e.into_inner());
        let mut combined: std::collections::BTreeSet<String> = running.keys().cloned().collect();
        combined.extend(in_flight.iter().cloned());
        (combined.into_iter().collect::<Vec<String>>(), threads)
    };
    join_reaped_threads(reaped_threads);
    ids
}

pub(crate) fn send_quit_signal_to_vm(id: Option<&str>, vm: &mut RunningVm, kill: bool) {
    if let Some(sound) = vm.startup_sound.as_mut() {
        sound.stop();
    }
    if kill {
        #[cfg(unix)]
        let _ = send_signal_to_vm_process_tree(
            id,
            vm.managed_by_sheep,
            vm.child.id(),
            libc::SIGKILL,
            "kill this Mac",
        );
        let _ = vm.child.kill();
    } else {
        #[cfg(unix)]
        let _ = send_signal_to_vm_process_tree(
            id,
            vm.managed_by_sheep,
            vm.child.id(),
            libc::SIGTERM,
            "force stop this Mac",
        );
        #[cfg(not(unix))]
        let _ = send_vm_signal(vm.child.id(), 0, "force stop this Mac");
    }
}

pub fn try_begin_app_quit_if_idle(state: &AppState) -> Result<(), Vec<String>> {
    let (ids, reaped_threads) = {
        // Lock ordering: always acquire `running` before `launches_in_flight`.
        let mut running = state.running.lock().unwrap_or_else(|e| e.into_inner());
        let (_, threads) = refresh_running_vms_collecting(&mut running, &state.inspector);
        let in_flight = state
            .launches_in_flight
            .lock()
            .unwrap_or_else(|e| e.into_inner());
        let mut combined: std::collections::BTreeSet<String> = running.keys().cloned().collect();
        combined.extend(in_flight.iter().cloned());
        if combined.is_empty() {
            state.app_quitting.store(true, Ordering::Release);
            (Vec::new(), threads)
        } else {
            (combined.into_iter().collect(), threads)
        }
    };
    join_reaped_threads(reaped_threads);
    if ids.is_empty() {
        Ok(())
    } else {
        Err(ids)
    }
}

pub(crate) fn try_begin_app_quit_confirmed(
    state: &AppState,
    confirmed_running_ids: &[String],
) -> Result<(), String> {
    if confirmed_running_ids.is_empty() {
        return try_begin_app_quit_if_idle(state)
            .map_err(|_| "A Mac started while quitting. Try quitting again.".to_string());
    }
    let confirmed: HashSet<&str> = confirmed_running_ids.iter().map(String::as_str).collect();
    let (unconfirmed, reaped_threads) = {
        // Lock ordering: always acquire `running` before `launches_in_flight`.
        let mut running = state.running.lock().unwrap_or_else(|e| e.into_inner());
        let (_, threads) = refresh_running_vms_collecting(&mut running, &state.inspector);
        let in_flight = state
            .launches_in_flight
            .lock()
            .unwrap_or_else(|e| e.into_inner());
        let extra = running
            .keys()
            .chain(in_flight.iter())
            .any(|id| !confirmed.contains(id.as_str()));
        if !extra {
            state.app_quitting.store(true, Ordering::Release);
        }
        (extra, threads)
    };
    join_reaped_threads(reaped_threads);
    if unconfirmed {
        return Err(
            "Another Mac started while confirming quit. Review running Macs and try again."
                .to_string(),
        );
    }
    Ok(())
}

pub(crate) fn stop_running_vms_for_quit(
    state: &AppState,
    timeout: std::time::Duration,
) -> Result<(), String> {
    let mut sigterm_sent_at: HashMap<(String, u64), std::time::Instant> = HashMap::new();
    let mut sigkill_sent_at: HashMap<(String, u64), std::time::Instant> = HashMap::new();
    let in_flight_deadline =
        std::time::Instant::now() + timeout + std::time::Duration::from_millis(500);
    loop {
        let now = std::time::Instant::now();
        let (done, stuck_count, threads) = {
            // Lock ordering: always acquire `running` before `launches_in_flight`.
            let mut running = state.running.lock().unwrap_or_else(|e| e.into_inner());
            let (_, mut threads) = refresh_running_vms_collecting(&mut running, &state.inspector);
            let mut escalated_any = false;
            let mut kill_timed_out = false;
            for (id, vm) in running.iter_mut() {
                let key = (id.clone(), vm.run_id.load(Ordering::Acquire));
                match sigterm_sent_at.get(&key).copied() {
                    None => {
                        // Every VM (including one inserted late from launches_in_flight) always
                        // receives SIGTERM + its own graceful window before any SIGKILL.
                        send_quit_signal_to_vm(Some(id), vm, false);
                        sigterm_sent_at.insert(key, now);
                    }
                    Some(term_at) if now.duration_since(term_at) >= timeout => {
                        match sigkill_sent_at.get(&key).copied() {
                            None => {
                                send_quit_signal_to_vm(Some(id), vm, true);
                                sigkill_sent_at.insert(key, now);
                                escalated_any = true;
                            }
                            Some(kill_at)
                                if now.duration_since(kill_at)
                                    >= std::time::Duration::from_millis(500) =>
                            {
                                kill_timed_out = true;
                            }
                            Some(_) => {
                                send_quit_signal_to_vm(Some(id), vm, true);
                                escalated_any = true;
                            }
                        }
                    }
                    Some(_) => {}
                }
            }
            if escalated_any {
                let (_, post_kill_threads) =
                    refresh_running_vms_collecting(&mut running, &state.inspector);
                threads.extend(post_kill_threads);
            }
            let in_flight = state
                .launches_in_flight
                .lock()
                .unwrap_or_else(|e| e.into_inner());
            let done = running.is_empty() && in_flight.is_empty();
            let mut active: HashSet<&str> = running.keys().map(String::as_str).collect();
            active.extend(in_flight.iter().map(String::as_str));
            let in_flight_stuck =
                running.is_empty() && !in_flight.is_empty() && now >= in_flight_deadline;
            let stuck_count = if kill_timed_out || in_flight_stuck {
                active.len()
            } else {
                0
            };
            (done, stuck_count, threads)
        };
        join_reaped_threads(threads);
        if done {
            return Ok(());
        }
        if stuck_count > 0 {
            return Err(format!(
                "Could not stop {stuck_count} active Mac(s); aborting quit so no process is left orphaned."
            ));
        }
        std::thread::sleep(std::time::Duration::from_millis(50));
    }
}

/// Decide whether `show_library_window_for_command` can emit `"menu-command"` immediately or
/// must latch `pending_app_quit` until the `"main"` WebView finishes listener registration.
pub(crate) fn plan_library_quit_handoff(
    main_exists: bool,
    state: &AppState,
    command: Option<&str>,
) -> bool {
    if main_exists {
        if command == Some("app.quit") {
            if state.library_ready.load(Ordering::Acquire) {
                state.pending_app_quit.store(false, Ordering::Release);
                return true;
            }
            state.pending_app_quit.store(true, Ordering::Release);
            return false;
        }
        return command.is_some();
    }
    state.library_ready.store(false, Ordering::Release);
    if command == Some("app.quit") {
        state.pending_app_quit.store(true, Ordering::Release);
    }
    false
}

pub(crate) fn handle_library_window_build_result(
    state: &AppState,
    command: Option<&str>,
    built_ok: bool,
) {
    if !built_ok {
        state.library_ready.store(false, Ordering::Release);
        if command == Some("app.quit") {
            state.pending_app_quit.store(false, Ordering::Release);
        }
    }
}

pub fn show_library_window_for_command(app: &tauri::AppHandle, command: Option<&str>) {
    let state = app.state::<AppState>();
    if let Some(window) = app.get_webview_window("main") {
        let _ = window.show();
        let _ = window.unminimize();
        let _ = window.set_focus();
        if plan_library_quit_handoff(true, &state, command) {
            if let Some(command) = command {
                let _ = window.emit("menu-command", command);
            }
        }
        return;
    }
    let _ = plan_library_quit_handoff(false, &state, command);
    let built_ok = tauri::WebviewWindowBuilder::new(
        app,
        "main",
        tauri::WebviewUrl::App(library_window_url(command).into()),
    )
    .title("SheepStation")
    // The Mac List is a compact chooser; setup and per-Mac settings have their
    // own windows and sizing. Keep reopen geometry equal to tauri.conf.json.
    .inner_size(560.0, 440.0)
    .min_inner_size(520.0, 320.0)
    .resizable(true)
    .build()
    .is_ok();
    handle_library_window_build_result(&state, command, built_ok);
}

#[cfg(test)]
mod mcp_launch_env_tests {
    use super::*;

    #[test]
    fn guest_agent_env_arms_32_hex_when_enabled_and_scrubs_when_disabled() {
        let mut vars = HashMap::new();
        vars.insert("NS_GUEST_AGENT_ARM".to_string(), "1".to_string());
        vars.insert("NS_GUEST_AGENT_NONCE".to_string(), "stale".to_string());

        apply_mcp_guest_agent_env(false, &mut vars).unwrap();
        assert!(!vars.contains_key("NS_GUEST_AGENT_ARM"));
        assert!(!vars.contains_key("NS_GUEST_AGENT_NONCE"));

        apply_mcp_guest_agent_env(true, &mut vars).unwrap();
        assert_eq!(vars.get("NS_GUEST_AGENT_ARM").map(String::as_str), Some("1"));
        let nonce = vars.get("NS_GUEST_AGENT_NONCE").unwrap();
        assert_eq!(nonce.len(), 32);
        assert!(nonce.bytes().all(|b| matches!(b, b'0'..=b'9' | b'a'..=b'f')));

        let mut env_override = HashMap::new();
        env_override.insert("NS_GUEST_AGENT_ARM".to_string(), "1".to_string());
        assert!(validate_newworld_env_vars(Some(&env_override)).is_err());

        let mut nonce_override = HashMap::new();
        nonce_override.insert("NS_GUEST_AGENT_NONCE".to_string(), "abcd".to_string());
        assert!(validate_newworld_env_vars(Some(&nonce_override)).is_err());
    }

    #[test]
    fn launch_env_refuses_loader_and_launcher_computed_keys() {
        for key in [
            "DYLD_INSERT_LIBRARIES",
            "DYLD_LIBRARY_PATH",
            "LD_PRELOAD",
            "PATH",
            "NS_M18_DISK_ISO",
            "NS_ATA_DRIVER_OVERLAY",
            "NS_JIT_RING_DUMP_PATH",
            "HARNESS_DIAGNOSTICS",
        ] {
            // An empty value deletes a launcher-set key, so it is refused as well.
            for value in ["/tmp/x", ""] {
                let mut vars = HashMap::new();
                vars.insert(key.to_string(), value.to_string());
                assert!(validate_newworld_env_vars(Some(&vars)).is_err(), "{key}={value}");
            }
        }
        // The Debug settings page and snapshot restore keep working.
        let mut vars = HashMap::new();
        vars.insert("NS_USE_JIT".to_string(), "0".to_string());
        vars.insert("NS_JIT_DIAG_LOG".to_string(), "/tmp/jit_diag.log".to_string());
        vars.insert("NS_SNAPSHOT_RAM_MMAP".to_string(), "1".to_string());
        assert!(validate_newworld_env_vars(Some(&vars)).is_ok());
    }

    #[test]
    fn base64_decode_rejects_invalid_input() {
        assert_eq!(base64_decode("aGVsbG8=").unwrap(), b"hello");
        assert_eq!(base64_decode("aGVs\nbG8=").unwrap(), b"hello");
        assert_eq!(base64_decode("aGVsbG8").unwrap(), b"hello");
        assert_eq!(base64_decode(&base64_encode(&[0, 255, 7, 9])).unwrap(), [0, 255, 7, 9]);
        assert!(base64_decode("aGV$bG8=").is_err());
        assert!(base64_decode("aGVsbG\u{e9}=").is_err());
        assert!(base64_decode("=GVsbG8=").is_err());
        assert!(base64_decode("aGVsb").is_err());
    }

    #[test]
    fn mcp_launch_arms_ui_introspection_and_scrubs_disabled_ambient_env() {
        let mut vars = HashMap::new();
        let mut cmd_on = Command::new("/usr/bin/true");
        apply_mcp_launch_env_to_command(true, true, &mut vars, &mut cmd_on).unwrap();
        for key in [
            "NS_GUEST_AGENT_ARM",
            "NS_UI_FOREGROUND_SNAPSHOT",
            "NS_UI_PROCESS_CENSUS",
            "NS_UI_PROCESS_CENSUS_GUEST_FULL",
        ] {
            assert_eq!(vars.get(key).map(String::as_str), Some("1"), "missing {key} in vars");
        }
        let envs_on: HashMap<_, _> = cmd_on
            .get_envs()
            .filter_map(|(k, v)| Some((k.to_string_lossy().into_owned(), v?.to_string_lossy().into_owned())))
            .collect();
        for key in [
            "NS_GUEST_AGENT_ARM",
            "NS_UI_FOREGROUND_SNAPSHOT",
            "NS_UI_PROCESS_CENSUS",
            "NS_UI_PROCESS_CENSUS_GUEST_FULL",
        ] {
            assert_eq!(envs_on.get(key).map(String::as_str), Some("1"), "missing {key} in cmd");
        }
        assert!(envs_on.get("NS_GUEST_AGENT_NONCE").is_some_and(|n| n.len() == 32));

        // Disabled MCP clears MCP-only census and agent vars, while preserving an explicit
        // debug override of NS_UI_FOREGROUND_SNAPSHOT if present.
        let mut off_vars = HashMap::from([
            ("NS_GUEST_AGENT_ARM".to_string(), "1".to_string()),
            ("NS_GUEST_AGENT_NONCE".to_string(), "stale".to_string()),
            ("NS_UI_PROCESS_CENSUS".to_string(), "1".to_string()),
            ("NS_UI_PROCESS_CENSUS_GUEST_FULL".to_string(), "1".to_string()),
        ]);
        let mut cmd_off = Command::new("/usr/bin/true");
        apply_mcp_launch_env_to_command(false, false, &mut off_vars, &mut cmd_off).unwrap();
        assert!(!off_vars.contains_key("NS_GUEST_AGENT_ARM"));
        assert!(!off_vars.contains_key("NS_GUEST_AGENT_NONCE"));
        assert!(!off_vars.contains_key("NS_UI_PROCESS_CENSUS"));
        assert!(!off_vars.contains_key("NS_UI_PROCESS_CENSUS_GUEST_FULL"));
        assert!(!off_vars.contains_key("NS_UI_FOREGROUND_SNAPSHOT"));

        let removed_off: Vec<_> = cmd_off
            .get_envs()
            .filter(|(_, v)| v.is_none())
            .map(|(k, _)| k.to_string_lossy().into_owned())
            .collect();
        for key in [
            "NS_GUEST_AGENT_ARM",
            "NS_GUEST_AGENT_NONCE",
            "NS_UI_FOREGROUND_SNAPSHOT",
            "NS_UI_PROCESS_CENSUS",
            "NS_UI_PROCESS_CENSUS_GUEST_FULL",
        ] {
            assert!(removed_off.contains(&key.to_string()), "{key} should be removed when disabled");
        }

        // Explicit NS_UI_FOREGROUND_SNAPSHOT debug override survives MCP disabled.
        let mut debug_fg = HashMap::from([("NS_UI_FOREGROUND_SNAPSHOT".to_string(), "1".to_string())]);
        let mut cmd_debug = Command::new("/usr/bin/true");
        apply_mcp_launch_env_to_command(false, false, &mut debug_fg, &mut cmd_debug).unwrap();
        let envs_debug: HashMap<_, _> = cmd_debug
            .get_envs()
            .filter_map(|(k, v)| Some((k.to_string_lossy().into_owned(), v?.to_string_lossy().into_owned())))
            .collect();
        assert_eq!(envs_debug.get("NS_UI_FOREGROUND_SNAPSHOT").map(String::as_str), Some("1"));
        assert!(!envs_debug.contains_key("NS_UI_PROCESS_CENSUS"));
        assert!(!envs_debug.contains_key("NS_UI_PROCESS_CENSUS_GUEST_FULL"));
    }

    #[test]
    fn apply_host_webview_launch_env_respects_defaults_and_explicit_overrides() {
        use crate::host_services::{HostServicesConfig, HostWebViewConfig, CONFIG_VERSION};

        let env_map = |cmd: &Command| -> HashMap<String, String> {
            cmd.get_envs()
                .filter_map(|(k, v)| {
                    Some((
                        k.to_string_lossy().into_owned(),
                        v?.to_string_lossy().into_owned(),
                    ))
                })
                .collect()
        };

        // Disabled config explicitly emits NS_WEBVIEW=0 to override stale prefs.
        let disabled = HostServicesConfig::default();
        let mut vars = HashMap::new();
        let mut cmd = Command::new("/usr/bin/true");
        apply_host_webview_launch_env_to_command_with_ambient(&disabled, &mut vars, &mut cmd, |_| None);
        assert_eq!(vars.get("NS_WEBVIEW").map(String::as_str), Some("0"));
        assert!(!vars.contains_key("NS_WEBVIEW_PROFILE_ID"));
        let envs_off = env_map(&cmd);
        assert_eq!(envs_off.get("NS_WEBVIEW").map(String::as_str), Some("0"));
        assert!(!envs_off.contains_key("NS_WEBVIEW_PROFILE_ID"));

        // Enabled ephemeral emits NS_WEBVIEW=1 and explicit empty NS_WEBVIEW_PROFILE_ID="".
        let ephemeral = HostServicesConfig {
            version: CONFIG_VERSION,
            webview: HostWebViewConfig {
                enabled: true,
                profile_id: None,
            },
            ..Default::default()
        };
        let mut vars_eph = HashMap::new();
        let mut cmd_eph = Command::new("/usr/bin/true");
        apply_host_webview_launch_env_to_command_with_ambient(&ephemeral, &mut vars_eph, &mut cmd_eph, |_| None);
        let envs_eph = env_map(&cmd_eph);
        assert_eq!(envs_eph.get("NS_WEBVIEW").map(String::as_str), Some("1"));
        assert_eq!(envs_eph.get("NS_WEBVIEW_PROFILE_ID").map(String::as_str), Some(""));

        let persistent = HostServicesConfig {
            version: CONFIG_VERSION,
            webview: HostWebViewConfig {
                enabled: true,
                profile_id: Some("browser-main".to_string()),
            },
            ..Default::default()
        };
        let mut vars_on = HashMap::new();
        let mut cmd_on = Command::new("/usr/bin/true");
        apply_host_webview_launch_env_to_command_with_ambient(&persistent, &mut vars_on, &mut cmd_on, |_| None);
        let envs_on = env_map(&cmd_on);
        assert_eq!(envs_on.get("NS_WEBVIEW").map(String::as_str), Some("1"));
        assert_eq!(envs_on.get("NS_WEBVIEW_PROFILE_ID").map(String::as_str), Some("browser-main"));

        // Explicit caller var and ambient env override must not be overwritten.
        let mut vars_ovr = HashMap::from([("NS_WEBVIEW_PROFILE_ID".to_string(), "caller".to_string())]);
        let mut cmd_ovr = Command::new("/usr/bin/true");
        apply_host_webview_launch_env_to_command_with_ambient(
            &persistent,
            &mut vars_ovr,
            &mut cmd_ovr,
            |k| (k == "NS_WEBVIEW").then(|| "0".to_string()),
        );
        assert_eq!(cmd_ovr.get_envs().count(), 0);
        assert_eq!(vars_ovr.get("NS_WEBVIEW_PROFILE_ID").map(String::as_str), Some("caller"));
        assert!(!vars_ovr.contains_key("NS_WEBVIEW"));

        // Explicit empty NS_WEBVIEW_PROFILE_ID="" from caller or ambient is preserved as ephemeral.
        let mut vars_empty_prof = HashMap::new();
        let mut cmd_empty_prof = Command::new("/usr/bin/true");
        apply_host_webview_launch_env_to_command_with_ambient(
            &persistent,
            &mut vars_empty_prof,
            &mut cmd_empty_prof,
            |k| (k == "NS_WEBVIEW_PROFILE_ID").then(String::new),
        );
        let envs_empty_prof = env_map(&cmd_empty_prof);
        assert_eq!(envs_empty_prof.get("NS_WEBVIEW").map(String::as_str), Some("1"));
        assert!(!envs_empty_prof.contains_key("NS_WEBVIEW_PROFILE_ID"));

        // Empty caller NS_WEBVIEW="" is treated as unset so enabled config emits NS_WEBVIEW=1.
        let mut vars_empty_wv = HashMap::from([("NS_WEBVIEW".to_string(), String::new())]);
        let mut cmd_empty_wv = Command::new("/usr/bin/true");
        apply_host_webview_launch_env_to_command_with_ambient(
            &persistent,
            &mut vars_empty_wv,
            &mut cmd_empty_wv,
            |_| None,
        );
        let envs_empty_wv = env_map(&cmd_empty_wv);
        assert_eq!(envs_empty_wv.get("NS_WEBVIEW").map(String::as_str), Some("1"));
        assert_eq!(envs_empty_wv.get("NS_WEBVIEW_PROFILE_ID").map(String::as_str), Some("browser-main"));

        // Empty caller NS_WEBVIEW="" must never shadow ambient NS_WEBVIEW="0".
        let mut vars_shadow = HashMap::from([("NS_WEBVIEW".to_string(), String::new())]);
        let mut cmd_shadow = Command::new("/usr/bin/true");
        apply_host_webview_launch_env_to_command_with_ambient(
            &persistent,
            &mut vars_shadow,
            &mut cmd_shadow,
            |k| (k == "NS_WEBVIEW").then(|| "0".to_string()),
        );
        let envs_shadow = env_map(&cmd_shadow);
        assert_eq!(envs_shadow.get("NS_WEBVIEW").map(String::as_str), Some("0"));
        assert!(!envs_shadow.contains_key("NS_WEBVIEW_PROFILE_ID"));
        assert!(!vars_shadow.contains_key("NS_WEBVIEW"));
    }

    #[test]
    fn apply_hybrid_launch_env_respects_fail_closed_defaults_and_precedence() {
        use crate::host_services::{HostHybridConfig, HostServicesConfig};

        let env_map = |cmd: &Command| -> HashMap<String, String> {
            cmd.get_envs()
                .filter_map(|(k, v)| {
                    Some((k.to_str()?.to_string(), v?.to_str()?.to_string()))
                })
                .collect()
        };

        let disabled = HostServicesConfig::default();
        let enabled = HostServicesConfig {
            hybrid: HostHybridConfig { enabled: true },
            ..Default::default()
        };

        // enabled=false with unset caller and ambient fails closed to NS_HYBRID=0 against stale prefs.
        let mut vars_off = HashMap::new();
        let mut cmd_off = Command::new("/usr/bin/true");
        apply_hybrid_launch_env_to_command_with_ambient(&disabled, &mut vars_off, &mut cmd_off, |_| None);
        let envs_off = env_map(&cmd_off);
        assert_eq!(envs_off.get("NS_HYBRID").map(String::as_str), Some("0"));
        assert_eq!(vars_off.get("NS_HYBRID").map(String::as_str), Some("0"));
        assert!(!envs_off.contains_key("NS_HYBRID_APPROVAL_STORE"));
        assert!(!envs_off.contains_key("NS_HYBRID_KILL_SWITCH"));

        // enabled=true with unset caller and ambient emits NS_HYBRID=1.
        let mut vars_cfg_on = HashMap::new();
        let mut cmd_cfg_on = Command::new("/usr/bin/true");
        apply_hybrid_launch_env_to_command_with_ambient(&enabled, &mut vars_cfg_on, &mut cmd_cfg_on, |_| None);
        let envs_cfg_on = env_map(&cmd_cfg_on);
        assert_eq!(envs_cfg_on.get("NS_HYBRID").map(String::as_str), Some("1"));
        assert_eq!(vars_cfg_on.get("NS_HYBRID").map(String::as_str), Some("1"));

        // Explicit caller NS_HYBRID=0 overrides enabled=true and ambient NS_HYBRID=1.
        let mut vars_caller_off = HashMap::from([("NS_HYBRID".to_string(), "0".to_string())]);
        let mut cmd_caller_off = Command::new("/usr/bin/true");
        apply_hybrid_launch_env_to_command_with_ambient(
            &enabled,
            &mut vars_caller_off,
            &mut cmd_caller_off,
            |k| (k == "NS_HYBRID").then(|| "1".to_string()),
        );
        let envs_caller_off = env_map(&cmd_caller_off);
        assert!(!envs_caller_off.contains_key("NS_HYBRID"));
        assert_eq!(vars_caller_off.get("NS_HYBRID").map(String::as_str), Some("0"));

        // Explicit ambient NS_HYBRID=1 overrides enabled=false.
        let mut vars_amb_on = HashMap::new();
        let mut cmd_amb_on = Command::new("/usr/bin/true");
        apply_hybrid_launch_env_to_command_with_ambient(
            &disabled,
            &mut vars_amb_on,
            &mut cmd_amb_on,
            |k| (k == "NS_HYBRID").then(|| "1".to_string()),
        );
        assert!(!env_map(&cmd_amb_on).contains_key("NS_HYBRID"));
        assert!(!vars_amb_on.contains_key("NS_HYBRID"));

        // Explicit caller NS_HYBRID=1 wins over ambient NS_HYBRID=0; ambient store/kill-switch forward.
        let mut vars_on = HashMap::from([("NS_HYBRID".to_string(), "1".to_string())]);
        let mut cmd_on = Command::new("/usr/bin/true");
        apply_hybrid_launch_env_to_command_with_ambient(&disabled, &mut vars_on, &mut cmd_on, |k| match k {
            "NS_HYBRID" => Some("0".to_string()),
            "NS_HYBRID_APPROVAL_STORE" => Some("/tmp/store.json".to_string()),
            "NS_HYBRID_KILL_SWITCH" => Some("1".to_string()),
            _ => None,
        });
        let envs_on = env_map(&cmd_on);
        assert!(!envs_on.contains_key("NS_HYBRID"));
        assert_eq!(vars_on.get("NS_HYBRID").map(String::as_str), Some("1"));
        assert_eq!(
            envs_on.get("NS_HYBRID_APPROVAL_STORE").map(String::as_str),
            Some("/tmp/store.json")
        );
        assert_eq!(
            envs_on.get("NS_HYBRID_KILL_SWITCH").map(String::as_str),
            Some("1")
        );

        // Empty caller values must never shadow ambient NS_HYBRID=0 or NS_HYBRID_KILL_SWITCH=1.
        let mut vars_empty = HashMap::from([
            ("NS_HYBRID".to_string(), String::new()),
            ("NS_HYBRID_APPROVAL_STORE".to_string(), String::new()),
            ("NS_HYBRID_KILL_SWITCH".to_string(), String::new()),
        ]);
        let mut cmd_empty = Command::new("/usr/bin/true");
        apply_hybrid_launch_env_to_command_with_ambient(&enabled, &mut vars_empty, &mut cmd_empty, |k| {
            match k {
                "NS_HYBRID" => Some("0".to_string()),
                "NS_HYBRID_KILL_SWITCH" => Some("1".to_string()),
                _ => None,
            }
        });
        let envs_empty = env_map(&cmd_empty);
        assert_eq!(envs_empty.get("NS_HYBRID").map(String::as_str), Some("0"));
        assert!(!vars_empty.contains_key("NS_HYBRID"));
        assert!(!vars_empty.contains_key("NS_HYBRID_APPROVAL_STORE"));
        assert_eq!(
            envs_empty.get("NS_HYBRID_KILL_SWITCH").map(String::as_str),
            Some("1")
        );

        // Empty caller NS_HYBRID="" with no ambient must not shadow enabled=true.
        let mut vars_empty_cfg = HashMap::from([("NS_HYBRID".to_string(), String::new())]);
        let mut cmd_empty_cfg = Command::new("/usr/bin/true");
        apply_hybrid_launch_env_to_command_with_ambient(
            &enabled,
            &mut vars_empty_cfg,
            &mut cmd_empty_cfg,
            |_| None,
        );
        let envs_empty_cfg = env_map(&cmd_empty_cfg);
        assert_eq!(envs_empty_cfg.get("NS_HYBRID").map(String::as_str), Some("1"));
        assert_eq!(vars_empty_cfg.get("NS_HYBRID").map(String::as_str), Some("1"));
    }

    #[test]
    fn collect_active_vm_ids_merges_running_and_launches_in_flight_excluding_self() {
        let mut running: HashMap<String, ()> = HashMap::new();
        running.insert("mac-a".to_string(), ());
        running.insert("mac-b".to_string(), ());
        let launches_in_flight = Mutex::new(HashSet::from([
            "mac-b".to_string(),
            "mac-c".to_string(),
            "mac-self".to_string(),
        ]));
        let active: HashSet<String> =
            collect_active_vm_ids(&running, &launches_in_flight, "mac-self")
                .unwrap()
                .into_iter()
                .collect();
        assert_eq!(
            active,
            HashSet::from(["mac-a".to_string(), "mac-b".to_string(), "mac-c".to_string()])
        );
    }

    #[test]
    fn check_disk_not_in_use_resolves_inodes_and_all_writable_surfaces() {
        let base = std::env::temp_dir().join(format!("ss-disk-inuse-test-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&base);
        let lib = base.join("library");
        let shared = base.join("shared");
        std::fs::create_dir_all(&lib).unwrap();
        std::fs::create_dir_all(&shared).unwrap();

        let disk_real = shared.join("system.dsk");
        let disk_hardlink = shared.join("system-hardlink.dsk");
        let disk_symlink = shared.join("system-symlink.dsk");
        let ex_disk = shared.join("exchange.dsk");
        let vol_disk = shared.join("work.dsk");
        std::fs::write(&disk_real, b"disk").unwrap();
        std::fs::hard_link(&disk_real, &disk_hardlink).unwrap();
        #[cfg(unix)]
        std::os::unix::fs::symlink(&disk_real, &disk_symlink).unwrap();
        std::fs::write(&ex_disk, b"ex").unwrap();
        std::fs::write(&vol_disk, b"vol").unwrap();

        let make_profile = |val: serde_json::Value| -> VmProfile {
            serde_json::from_value(val).unwrap()
        };

        let other_sys = make_profile(serde_json::json!({
            "id": "other-sys",
            "name": "Other Sys",
            "rom_path": "",
            "ram_mb": 256,
            "disk_paths": [],
            "cd_path": "",
            "screen": "win/800/600",
            "machine_target": "newworld",
            "system_disk": disk_real.to_string_lossy(),
            "exchange_disk": ex_disk.to_string_lossy(),
            "writable_volumes": [{
                "path": vol_disk.to_string_lossy(),
                "kind": "work-disk",
                "label": "Work",
                "read_only": false,
                "attach_at_start": true,
                "bytes": 4
            }]
        }));
        let other_ro_handover = make_profile(serde_json::json!({
            "id": "other-ro",
            "name": "Other RO",
            "rom_path": "",
            "ram_mb": 256,
            "disk_paths": [],
            "cd_path": "",
            "screen": "win/800/600",
            "machine_target": "newworld",
            "writable_volumes": [
                {
                    "path": vol_disk.to_string_lossy(),
                    "kind": "library",
                    "label": "ROVol",
                    "read_only": true,
                    "attach_at_start": true,
                    "bytes": 4
                },
                {
                    "path": disk_real.to_string_lossy(),
                    "kind": "work-disk",
                    "label": "HandedOver",
                    "read_only": false,
                    "attach_at_start": false,
                    "handover_dir": "/tmp/handover-dir",
                    "bytes": 4
                }
            ]
        }));
        let other_disposable = make_profile(serde_json::json!({
            "id": "other-disp",
            "name": "Other Disposable",
            "rom_path": "",
            "ram_mb": 256,
            "disk_paths": ["/nonexistent/installer.iso"],
            "cd_path": "",
            "screen": "win/800/600",
            "machine_target": "newworld"
        }));

        std::fs::write(
            lib.join("vms.json"),
            serde_json::to_vec(&vec![&other_sys, &other_ro_handover, &other_disposable]).unwrap(),
        )
        .unwrap();

        vm::test_with_library_root(&lib, || {
            // 1. Hardlink to other's system_disk conflicts.
            let candidate_hardlink = make_profile(serde_json::json!({
                "id": "cand-1",
                "name": "Cand 1",
                "rom_path": "",
                "ram_mb": 256,
                "disk_paths": [disk_hardlink.to_string_lossy()],
                "cd_path": "",
                "screen": "win/800/600",
                "machine_target": "oldworld"
            }));
            let refusal = check_disk_not_in_use_by_ids(
                "cand-1",
                &candidate_hardlink,
                &["other-sys".to_string()],
            )
            .unwrap_err();
            assert!(refused_because_busy(&refusal), "{refusal}");
            for other in ["Cannot start: disk 'a.dsk' is missing", "No ROM is in use by 'x'"] {
                assert!(!refused_because_busy(other), "{other}");
            }

            // 2. Symlink to other's system_disk conflicts.
            #[cfg(unix)]
            {
                let candidate_symlink = make_profile(serde_json::json!({
                    "id": "cand-2",
                    "name": "Cand 2",
                    "rom_path": "",
                    "ram_mb": 256,
                    "disk_paths": [],
                    "cd_path": "",
                    "screen": "win/800/600",
                    "machine_target": "newworld",
                    "system_disk": disk_symlink.to_string_lossy()
                }));
                assert!(check_disk_not_in_use_by_ids(
                    "cand-2",
                    &candidate_symlink,
                    &["other-sys".to_string()]
                )
                .is_err());
            }

            // 3. Shared exchange_disk conflicts.
            let candidate_ex = make_profile(serde_json::json!({
                "id": "cand-3",
                "name": "Cand 3",
                "rom_path": "",
                "ram_mb": 256,
                "disk_paths": [],
                "cd_path": "",
                "screen": "win/800/600",
                "machine_target": "newworld",
                "exchange_disk": ex_disk.to_string_lossy()
            }));
            assert!(check_disk_not_in_use_by_ids(
                "cand-3",
                &candidate_ex,
                &["other-sys".to_string()]
            )
            .is_err());

            // 4. Shared writable volume conflicts when writable, but NOT when read_only or handed over.
            let candidate_vol = make_profile(serde_json::json!({
                "id": "cand-4",
                "name": "Cand 4",
                "rom_path": "",
                "ram_mb": 256,
                "disk_paths": [],
                "cd_path": "",
                "screen": "win/800/600",
                "machine_target": "newworld",
                "writable_volumes": [{
                    "path": vol_disk.to_string_lossy(),
                    "kind": "work-disk",
                    "label": "Work",
                    "read_only": false,
                    "attach_at_start": true,
                    "bytes": 4
                }]
            }));
            assert!(check_disk_not_in_use_by_ids(
                "cand-4",
                &candidate_vol,
                &["other-sys".to_string()]
            )
            .is_err());
            assert!(check_disk_not_in_use_by_ids(
                "cand-4",
                &candidate_vol,
                &["other-ro".to_string()]
            )
            .is_ok());

            // 5. Disposable NewWorld source image does not conflict.
            let candidate_disp = make_profile(serde_json::json!({
                "id": "cand-5",
                "name": "Cand 5",
                "rom_path": "",
                "ram_mb": 256,
                "disk_paths": ["/nonexistent/installer.iso"],
                "cd_path": "",
                "screen": "win/800/600",
                "machine_target": "newworld"
            }));
            assert!(check_disk_not_in_use_by_ids(
                "cand-5",
                &candidate_disp,
                &["other-disp".to_string()]
            )
            .is_ok());
        });

        let _ = std::fs::remove_dir_all(&base);
    }
}

#[cfg(test)]
mod sdl3_event_stream_tests {
    use super::*;
    use std::io::{Read, Write};
    use std::os::unix::net::{UnixListener, UnixStream};
    use std::time::{Duration, Instant};

    // START, SUBSCRIBE_EVENTS, END; then ACK. Values from `rpc_client`.
    fn accept_subscribe(listener: &UnixListener, ack: bool) -> UnixStream {
        let (mut peer, _) = listener.accept().unwrap();
        peer.read_exact(&mut [0u8; 12]).unwrap();
        if ack {
            peer.write_all(&rpc_client::RPC_MESSAGE_ACK.to_be_bytes()).unwrap();
        }
        peer
    }

    fn next_change(stream: &mut Sdl3EventStream) -> Sdl3StreamItem {
        let deadline = Instant::now() + Duration::from_secs(10);
        while Instant::now() < deadline {
            match stream.next() {
                Sdl3StreamItem::Idle => {}
                item => return item,
            }
        }
        panic!("event stream gave up");
    }

    #[test]
    fn event_stream_resubscribes_after_every_kind_of_failure() {
        let dir = std::env::temp_dir().join(format!("ss-evs-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let sock = dir.join("s");
        let mut stream = Sdl3EventStream::new(dir.clone(), ThumbnailStopSignal::new());
        // No socket yet, as during startup.
        assert!(matches!(stream.next(), Sdl3StreamItem::Idle));
        let listener = UnixListener::bind(&sock).unwrap();
        std::fs::write(dir.join("rpc_socket"), sock.to_str().unwrap()).unwrap();
        let (done, finished) = std::sync::mpsc::channel::<()>();
        let engine = std::thread::spawn(move || {
            drop(accept_subscribe(&listener, false)); // failed subscribe
            drop(accept_subscribe(&listener, true)); // read error
            let _held = accept_subscribe(&listener, true);
            let _ = finished.recv_timeout(Duration::from_secs(20));
        });
        assert!(matches!(next_change(&mut stream), Sdl3StreamItem::Connected));
        assert!(matches!(next_change(&mut stream), Sdl3StreamItem::Lost));
        assert!(matches!(stream.next(), Sdl3StreamItem::Idle), "must back off before retrying");
        assert!(matches!(next_change(&mut stream), Sdl3StreamItem::Connected));
        done.send(()).unwrap();
        engine.join().unwrap();
        let _ = std::fs::remove_dir_all(&dir);
    }

    fn send_event(peer: &mut UnixStream, json: &str) {
        let mut frame = Vec::new();
        for word in [
            rpc_client::RPC_MESSAGE_REPLY,
            rpc_client::RPC_TYPE_STRING,
            json.len() as i32,
        ] {
            frame.extend(word.to_be_bytes());
        }
        frame.extend(json.as_bytes());
        for word in [rpc_client::RPC_MESSAGE_END, rpc_client::RPC_MESSAGE_ACK] {
            frame.extend(word.to_be_bytes());
        }
        peer.write_all(&frame).unwrap();
    }

    #[test]
    fn event_stream_tells_automation_what_it_can_see() {
        let dir = std::env::temp_dir().join(format!("ss-evd-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let sock = dir.join("s");
        let listener = UnixListener::bind(&sock).unwrap();
        std::fs::write(dir.join("rpc_socket"), sock.to_str().unwrap()).unwrap();

        let rt = crate::mcp::McpRuntime::open_ephemeral();
        let stop = ThumbnailStopSignal::new();
        let (seen_tx, seen) = std::sync::mpsc::channel();
        let driver = {
            let (rt, stop, dir) = (rt.clone(), stop.clone(), dir.clone());
            std::thread::spawn(move || {
                let mut stream = Sdl3EventStream::new(dir, stop);
                let connected_tx = seen_tx.clone();
                drive_sdl3_events(
                    &mut stream,
                    &rt,
                    "mac-1",
                    || connected_tx.send(("connected", rt.control.is_observed("mac-1"))).unwrap(),
                    |_| seen_tx.send(("event", rt.control.is_observed("mac-1"))).unwrap(),
                )
            })
        };
        let next_seen = || seen.recv_timeout(Duration::from_secs(10)).unwrap();
        let paused_because = |what: &str| {
            rt.control.pause_reason("mac-1").is_some_and(|reason| reason.contains(what))
        };

        for event in [
            r#"{"event":"user_input_observed","seq":1}"#,
            r#"{"event":"menu_action","seq":2,"action":"toggle_fullscreen"}"#,
        ] {
            let mut peer = accept_subscribe(&listener, true);
            assert_eq!(next_seen(), ("connected", false), "the pushes block, so nothing is read");
            rt.control.resume("mac-1");
            send_event(&mut peer, event);
            assert_eq!(next_seen(), ("event", true));
            assert!(paused_because("interacting"), "{event}");
            drop(peer);
            let deadline = Instant::now() + Duration::from_secs(10);
            while !paused_because("Lost sight") {
                assert!(Instant::now() < deadline, "losing the stream must pause");
                std::thread::sleep(Duration::from_millis(5));
            }
            assert!(!rt.control.is_observed("mac-1"));
        }

        let _peer = accept_subscribe(&listener, true);
        assert_eq!(next_seen().0, "connected");
        rt.control.stop_and_pause("mac-1");
        stop.stop();
        assert!(driver.join().unwrap(), "the console was reached");
        assert!(!rt.control.is_observed("mac-1"), "the run is over");
        assert!(rt.control.pause_reason("mac-1").is_none(), "the pause ends with the run");
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn event_stream_backs_off_and_wakes_on_stop() {
        let stop = ThumbnailStopSignal::new();
        let mut stream = Sdl3EventStream::new("/nonexistent".into(), stop.clone());
        for _ in 0..5 {
            assert!(matches!(stream.next(), Sdl3StreamItem::Idle));
        }
        assert_eq!(stream.retry_after, SDL3_EVENT_RETRY_MAX);
        stop.stop();
        let started = Instant::now();
        let _ = stream.next();
        assert!(started.elapsed() < Duration::from_millis(500));
    }
    #[test]
    fn claim_staged_guest_tools_attempt_deduplicates_per_run_id() {
        let run_id = Arc::new(AtomicU64::new(0));
        let attempted = Arc::new(AtomicU64::new(0));
        assert_eq!(claim_staged_guest_tools_attempt(false, &run_id, &attempted), None);
        assert_eq!(claim_staged_guest_tools_attempt(true, &run_id, &attempted), None);

        run_id.store(1, Ordering::Release);
        assert_eq!(claim_staged_guest_tools_attempt(false, &run_id, &attempted), None);
        assert_eq!(claim_staged_guest_tools_attempt(true, &run_id, &attempted), Some(1));
        assert_eq!(claim_staged_guest_tools_attempt(true, &run_id, &attempted), None);

        // Same-PID restart bumps run_id and allows one new attempt.
        run_id.store(2, Ordering::Release);
        assert_eq!(claim_staged_guest_tools_attempt(true, &run_id, &attempted), Some(2));
        assert_eq!(claim_staged_guest_tools_attempt(true, &run_id, &attempted), None);
    }

    #[test]
    fn guest_dock_identity_env_carries_vm_name_and_os_version() {
        let dir = std::env::temp_dir().join(format!("ss-dock-env-{}", std::process::id()));
        let _ = std::fs::create_dir_all(&dir);
        let mut profile: VmProfile = serde_json::from_value(serde_json::json!({
            "id": "mac-dock",
            "name": "Workstation 9.2.2",
            "rom_path": "",
            "ram_mb": 256,
            "disk_paths": [],
            "cd_path": "",
            "screen": "win/800/600",
            "machine_target": "newworld",
            "os_version": "Mac OS 9.2.2"
        }))
        .unwrap();

        let mut cmd = Command::new("/usr/bin/true");
        apply_guest_dock_identity_env(&profile, &dir, vm::ConsoleTransport::Sdl3, &mut cmd);
        let envs: HashMap<String, Option<String>> = cmd
            .get_envs()
            .map(|(k, v)| (k.to_string_lossy().into_owned(), v.map(|val| val.to_string_lossy().into_owned())))
            .collect();
        assert_eq!(envs.get("NS_DOCK_NAME").and_then(|v| v.as_deref()), Some("Workstation 9.2.2"));
        assert_eq!(envs.get("NS_DOCK_OS").and_then(|v| v.as_deref()), Some("Mac OS 9.2.2"));

        // Before first boot, fall back to machine target family.
        profile.os_version = None;
        profile.machine_target = "oldworld".into();
        assert_eq!(dock_os_version_for_profile(&profile, &dir), "Mac OS 8");
        profile.machine_target = "newworld".into();
        assert_eq!(dock_os_version_for_profile(&profile, &dir), "Mac OS 9");

        // Launcher-owned guard rejects caller-forged NS_DOCK_NAME / NS_DOCK_OS.
        for key in ["NS_DOCK_NAME", "NS_DOCK_OS"] {
            let mut vars = HashMap::new();
            vars.insert(key.to_string(), "forged".to_string());
            assert!(
                validate_newworld_env_vars(Some(&vars)).is_err(),
                "{key} must be reserved in LAUNCHER_OWNED"
            );
        }
        let _ = std::fs::remove_dir_all(&dir);
    }
}
