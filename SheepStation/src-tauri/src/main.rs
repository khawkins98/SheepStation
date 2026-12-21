#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

mod emulator_locator;
mod unclassic;
mod unclassic_mac;
mod unclassic_runtime;
mod engine_identity;
mod prefs;
mod rpc_client;
mod console_frame;
mod vm;
mod nvram_ownership;
mod nvram_cli;
mod nvram_reset;
mod manifest_store;
mod full_state;
mod native_target;
mod python_runtime;
mod volumes;
mod vde_setup;
mod printer;
mod system_architecture;
mod machine_type;
mod ram_policy;
mod boot_admission;
mod shutdown_watch;
mod newclassic_snapshot;
mod snapshots;
mod software_update;
mod app_updater;
mod bug_report;
mod guest_tools;
mod guest_services;
mod guest_settings;
mod mac_pointer;
mod sheepvm_import;
mod dock_emblem;
mod media_health;
mod media_devices;
mod acknowledgements;

use std::collections::{HashMap, HashSet};
use std::io::{BufRead, BufReader, Read};
use std::path::Path;
use std::process::{Child, Command, Stdio};
use std::sync::{atomic::{AtomicBool, AtomicU64, Ordering}, Arc, Condvar, Mutex};
use tauri::{Emitter, Manager, State};
use vm::{CreateVmRequest, VmProfile};
use boot_admission::LaunchQueueState;

/// The public source repository, the one place the backend names it (#3651).
///
/// WHY (technical): the frontend twin is `PROJECT_REPO_URL` in `src/shared/project-links.ts`;
/// keep the two identical. The private development repository (`khawkins98/NewSheep`) is not
/// reachable by public users, so nothing the app writes or shows may name it.
/// WHY (plain): a bug report that tells the user where to file it must name a page they can open.
///
/// Limit: the public repository is created at the cutover (#3646). Until then this URL 404s,
/// including for the maintainer.
const PROJECT_REPO_URL: &str = "https://github.com/khawkins98/SheepStation";

const NEWWORLD_PRODUCT_PROFILE: &str = "newworld-product";
const NEWWORLD_NATIVE_PRODUCT_PROFILE: &str = "newworld-native-product";
const ATI_GRAPHICS_ENV: &[&str] = &[
    "NS_M18_DEV_ATI",
    "NS_M18_ATI_APERTURES",
    "NS_M18_ATI_AGP_TOPOLOGY",
    "NS_M18_ATI_PM4_2D",
];
const ATI_PM4_TRACE_ENV: &str = "NS_M18_ATI_PM4_TRACE";
const RAGE128PS_IDENTITY_ENV: &str = "NS_EXPERIMENTAL_ATI_RAGE128PS_IDENTITY";
const RAGE128PS_FINDER_HOSTDATA_ENV: &str = "NS_M18_RAGE128PS_FINDER_HOSTDATA";
const RAGE128PS_NDRV_ENV: &str = "NS_EXPERIMENTAL_ATI_RAGE128PS_NDRV";
const RAGE128PS_LOWER_UPLOAD_ENV: &str = "NS_M18_RAGE128PS_LOWER_UPLOAD";
const RAGE128PS_LARGE_UPLOAD_ENV: &str = "NS_M18_RAGE128PS_LARGE_UPLOAD";
const RAGE128PS_GEOM_STAGES_ENV: &str = "NS_M18_RAGE128PS_GEOM_STAGES";
const RAGE128PS_HOST_3D_BACKEND_ENV: &str = "NS_M18_RAGE128PS_3D_BACKEND";
const RAGE128PS_HOST_3D_DEFER_ENV: &str = "NS_M18_RAGE128PS_3D_DEFER";
const R100_IDENTITY_ENV: &str = "NS_EXPERIMENTAL_ATI_R100_IDENTITY";
const R100_NDRV_ENV: &str = "NS_EXPERIMENTAL_ATI_R100_NDRV";
const SHEEPSTATION_DISPLAY_ENV: &str = "NS_SHEEPSTATION_DISPLAY";
const SHEEPSTATION_DISPLAY_ACCEL_ENV: &str = "NS_SHEEPSTATION_DISPLAY_ACCEL";

fn scrub_inherited_sheepstation_display_env(cmd: &mut Command) {
    cmd.env_remove(SHEEPSTATION_DISPLAY_ENV)
        .env_remove(SHEEPSTATION_DISPLAY_ACCEL_ENV);
}

fn apply_newworld_graphics_env(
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
const ETHERNET_ADAPTER_ENV: [&str; 3] =
    ["NS_2853_ETHER_NDRV", "NS_2853_GUEST_IMPORTS", "NS_2853_PCI_PEF"];
/// SheepSSL (#3725, #3757): the per-Mac emulator pref, read by `EtherInit` at start-up. The app
/// stores three choices (`vm::apply_sheepssl_choice`): Automatic = no key, so the engine's own
/// default applies; On = `sheepssl on`; Off = `sheepssl off`. The bridge runs only with slirp.
const SHEEPSSL_PREF: &str = vm::SHEEPSSL_PREF;
/// The emulator's environment override for `SHEEPSSL_PREF`. It outranks the pref, so the app
/// scrubs it from every launch: the Mac's own setting is the app's only switch, and an inherited
/// or stale debug value must not make the setting say Off while the bridge runs (or the reverse).
/// Direct and CLI launches keep the variable.
const SHEEPSSL_ENV: &str = "NS_SHEEPSSL";
const SHEEPSSL_NEEDS_NAT: &str = "SheepSSL works only with Internet (NAT) networking.";
const SHEEPSSL_NOT_BUILT: &str =
    "This SheepShaver engine was built without SheepSSL, so the setting would do nothing.";
/// "Simplify modern web pages" (#47): the per-Mac `sheepssl_simplify` pref, stored like
/// `sheepssl` (`vm::apply_sheepssl_simplify_choice`: Automatic = no key). The engine reads it at
/// start-up only while SheepSSL runs.
const SHEEPSSL_SIMPLIFY_PREF: &str = vm::SHEEPSSL_SIMPLIFY_PREF;
/// Its environment override, scrubbed from every app launch for the reason `SHEEPSSL_ENV` is:
/// the Mac's own setting must be the only switch an app-launched Mac obeys.
const SHEEPSSL_SIMPLIFY_ENV: &str = "NS_SHEEPSSL_SIMPLIFY";
const SHEEPSSL_SIMPLIFY_NOT_BUILT: &str =
    "This SheepShaver engine cannot simplify web pages, so the setting would do nothing.";

/// Whether these prefs give the emulator the slirp backend SheepSSL lives in. Mirrors the
/// engine's own decision (`sheepssl::decide_switch`: `nonet` or a non-slirp backend => off), so
/// the app never offers a switch the engine would refuse. It does NOT look at
/// `ethernet_adapter`: GMAC and host-call Ethernet both sit on the same slirp backend.
fn sheepssl_network_allowed(prefs: &prefs::PrefsFile) -> bool {
    prefs.get("ether") == Some("slirp") && prefs.get_bool("nonet") != Some(true)
}

/// SheepSSL capability and Automatic default from the engine this app would launch
/// (`engine_identity.rs`). No engine found, or an unreadable one, counts as absent/off.
fn sheepssl_engine_support() -> engine_identity::SheepSslSupport {
    emulator_locator::locate_detailed()
        .map(|located| engine_identity::scan(&located.path).1)
        .unwrap_or_default()
}

/// Whether the engine this app would launch was built with SheepSSL (`engine_identity.rs`).
/// No engine found, or an unreadable one, counts as no: the setting must not claim to work.
fn sheepssl_engine_built() -> bool {
    sheepssl_engine_support().contract.is_some()
}

/// Whether the engine this app would launch includes the in-process PDF printer (Issue #13).
fn printer_engine_built() -> bool {
    emulator_locator::locate_detailed()
        .map(|located| engine_identity::scan_with_printer(&located.path).2.is_some())
        .unwrap_or(false)
}

/// Refuse an explicit On where it would silently do nothing. Automatic and Off are always
/// accepted: Off must stay reachable (an e2e lane pins it, and a saved On must be clearable after
/// a Mac leaves Internet (NAT)), and Automatic only defers to the engine, which applies the same
/// NAT and build conditions itself at start-up.
fn check_sheepssl_enable(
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
fn check_sheepssl_simplify_enable(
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
fn sheepssl_simplify_engine_built() -> bool {
    sheepssl_engine_support().simplify
}
const ETHERNET_PCI_SHA256: &str =
    "a51e61133ccd21340e2c5bdfe4e487d3b9a4ed31599f790bbda374979be9788d";

fn host_call_supported(profile: &vm::VmProfile, family: Option<&str>, automatic: bool) -> bool {
    profile.is_native_separate_newworld()
        && system_architecture::effective(profile) == system_architecture::COHERENT
        && native_target::NativeTarget::declared(profile.os_target.as_deref()) == Ok(native_target::NativeTarget::MacOs922)
        && automatic && family == Some("v02.28")
}

const HOST_CALL_REFUSAL: &str = "Host-call Ethernet requires a Coherent Mac OS 9.2.2 Mac with separate storage and automatic ROM v02.28. Select Apple GMAC in Networking.";

// The adapter owns these three inputs as a unit. The backend (ether) is independent.
fn apply_ethernet_adapter(
    choice: Option<&str>,
    supported: bool,
    sheep: &Path,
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
    let driver = sheep.with_file_name("ether-ndrv").join("ethernet-pci.pef");
    // The PCI service and guest wrappers share an ABI. A valid PEF header alone
    // also accepts the older full-driver experiment, which uses different vectors.
    if !driver.metadata().is_ok_and(|m| m.is_file() && m.len() == 12964)
        || vm::disk_sha256(&driver).as_deref() != Ok(ETHERNET_PCI_SHA256)
    {
        return Err(format!("Host-call Ethernet driver missing, unreadable, or damaged at {}. Select Apple GMAC in Networking or reinstall SheepStation.", driver.display()));
    }
    vars.insert("NS_2853_ETHER_NDRV".into(), "1".into());
    vars.insert("NS_2853_GUEST_IMPORTS".into(), "1".into());
    vars.insert("NS_2853_PCI_PEF".into(), driver.to_string_lossy().into_owned());
    Ok(())
}

fn apply_host_3d_backend_env(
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

const ATA_DISK_DMA_ENV: &str = "NS_M18_ATA_DISK_DMA";
const ATAPI_DMA_ENV: &str = "NS_M18_ATAPI_DMA";

fn apply_disk_transfer_mode_env(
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

const ROM_SELECTION_KEYS: &[&str] = &[
    "NS_SHEEP_ROM_NEWWORLD_921", "NS_SHEEP_ROM_NEWWORLD", "NS_SHEEP_ROM_NEWWORLD_922",
];

fn selected_product_profile(native: bool, vars: Option<&HashMap<String, String>>) -> Result<&'static str, String> {
    let selected: Vec<_> = ROM_SELECTION_KEYS.iter().enumerate()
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

fn publish_rom_environment(command: &mut Command, vars: Option<&HashMap<String, String>>) {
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
const STALE_DRIVER_ALLOW_ENV: &str = "NS_E2E_ALLOW_STALE_ATA_DRIVER";

fn validate_newworld_env_vars(env_vars: Option<&HashMap<String, String>>) -> Result<(), String> {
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
    ];

    if let Some(vars) = env_vars {
        for key in vars.keys() {
            if key.is_empty() || key.contains('=') || key.chars().any(char::is_whitespace) {
                return Err(format!("Invalid environment variable name: '{}'", key));
            }
            if key.starts_with("NS_SHEEP_ROM_") && !ROM_SELECTION_KEYS.contains(&key.as_str()) {
                return Err(format!("Unsupported NewWorld ROM selection variable: {}", key));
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

fn build_newworld_preflight_command(
    sheep: &str,
    emulator: &str,
    media: &str,
    env_vars: Option<&HashMap<String, String>>,
) -> Result<Command, String> {
    validate_newworld_env_vars(env_vars)?;
    let mut command = Command::new(sheep);
    command.args(["preflight", "--profile", selected_product_profile(false, env_vars)?, "--media", media]);
    publish_rom_environment(&mut command, env_vars);
    if let Some(vars) = env_vars {
        for (key, value) in vars {
            if !value.is_empty() {
                command.env(key, value);
            }
        }
    }
    command.env_remove(STALE_DRIVER_ALLOW_ENV);
    command.env("NS_SLOT_BINARY", emulator);
    Ok(command)
}

/// The process the engine authorises for console input and frame RPCs (`NS_CONSOLE_OWNER_PID`,
/// checked by `rpc_server.cpp` against the Unix-socket peer). Normally this app. A `ui-test`
/// acceptance `launch --console-owner-pid` hands it to the harness that spawned the acceptance
/// process (direct parent or grandparent when supervised via `LaunchCustody`, #29), so
/// `ui-test` harnesses can drive the guest over RPC input and SHM frames without VNC.
/// Bound: compiled only with `ui-test`, settable once, and only to this process's own parent
/// or grandparent (see `acceptance_console_owner`), so shipping builds always name this app.
/// It does not widen the engine's same-UID check, and it does not authorise PID 0/1 or any
/// unrelated process.
#[cfg(feature = "ui-test")]
static CONSOLE_OWNER_OVERRIDE: std::sync::OnceLock<u32> = std::sync::OnceLock::new();

fn console_owner_pid() -> u32 {
    #[cfg(feature = "ui-test")]
    if let Some(pid) = CONSOLE_OWNER_OVERRIDE.get() {
        return *pid;
    }
    std::process::id()
}

fn parent_pid_of(pid: u32) -> Option<u32> {
    if pid <= 1 {
        return None;
    }
    let output = Command::new("ps")
        .args(["-o", "ppid=", "-p", &pid.to_string()])
        .output()
        .ok()?;
    if !output.status.success() {
        return None;
    }
    let ppid = String::from_utf8_lossy(&output.stdout).trim().parse::<u32>().ok()?;
    (ppid > 1).then_some(ppid)
}

/// Parses `--console-owner-pid PID` for acceptance `launch`. Refused outside `ui-test` builds and
/// for any PID other than this process's parent or grandparent (`LaunchCustody`).
fn acceptance_console_owner(args: &[String]) -> Result<Option<u32>, String> {
    let Some(text) = args
        .windows(2)
        .find(|pair| pair[0] == "--console-owner-pid")
        .map(|pair| pair[1].clone())
    else {
        if args.iter().any(|arg| arg == "--console-owner-pid") {
            return Err("--console-owner-pid requires a PID".to_string());
        }
        return Ok(None);
    };
    let pid: u32 = text
        .parse()
        .map_err(|_| format!("--console-owner-pid: not a PID: {text}"))?;
    let parent = std::os::unix::process::parent_id();
    let grandparent = if pid == parent || pid <= 1 {
        None
    } else {
        parent_pid_of(parent)
    };
    check_console_owner_pid(pid, parent, grandparent)?;
    #[cfg(feature = "ui-test")]
    {
        Ok(Some(pid))
    }
    #[cfg(not(feature = "ui-test"))]
    {
        Err("--console-owner-pid is available only in ui-test builds".to_string())
    }
}

fn check_console_owner_pid(pid: u32, parent: u32, grandparent: Option<u32>) -> Result<(), String> {
    let matches_parent = pid > 1 && pid == parent;
    let matches_grandparent = pid > 1 && grandparent.is_some_and(|gp| gp > 1 && pid == gp);
    if !matches_parent && !matches_grandparent {
        return Err(format!(
            "--console-owner-pid {pid} must be the acceptance process's parent ({parent}) or grandparent"
        ));
    }
    Ok(())
}

fn apply_console_transport_to_sheep_command(
    command: &mut Command,
    transport: vm::ConsoleTransport,
    window_title: &str,
) {
    match transport {
        vm::ConsoleTransport::Sdl3 => {
            command
                .arg("--setenv")
                .arg("NS_CONSOLE_MANAGED=1")
                .arg("--setenv")
                .arg(format!("NS_CONSOLE_OWNER_PID={}", console_owner_pid()))
                .arg("--setenv")
                .arg("NS_SDL_HIDE_WINDOW=0");
            if !window_title.is_empty() {
                command
                    .arg("--setenv")
                    .arg(format!("NS_WINDOW_TITLE={window_title}"));
            }
        }
    }
}

fn scrub_console_transport_env(command: &mut Command) {
    for key in [
        "NS_CONSOLE_OWNER_PID",
        "NS_CONSOLE_MANAGED",
        "NS_SILICONSHEEP_CONSOLE",
        "NS_SDL_HIDE_WINDOW",
        "NS_WINDOW_TITLE",
        "NS_CONSOLE_TRANSPORT",
    ] {
        command.env_remove(key);
    }
}

fn build_direct_emulator_command(
    emulator: &Path,
    vm_dir: &Path,
    transport: vm::ConsoleTransport,
    window_title: &str,
) -> Command {
    let mut c = Command::new(emulator);
    c.arg(vm_dir.to_str().unwrap_or(".")).current_dir(vm_dir);
    scrub_console_transport_env(&mut c);
    c.env("NS_CONSOLE_OWNER_PID", std::process::id().to_string());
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
fn build_newworld_boot_command(
    sheep: &str,
    emulator: &str,
    media: &str,
    vm_dir: &Path,
    env_vars: Option<&HashMap<String, String>>,
) -> Result<Command, String> {
    build_newworld_boot_command_with_transport(
        sheep,
        emulator,
        media,
        vm_dir,
        env_vars,
        vm::ConsoleTransport::Sdl3,
        "",
    )
}

fn build_newworld_boot_command_with_transport(
    sheep: &str,
    emulator: &str,
    media: &str,
    vm_dir: &Path,
    env_vars: Option<&HashMap<String, String>>,
    transport: vm::ConsoleTransport,
    window_title: &str,
) -> Result<Command, String> {
    validate_newworld_env_vars(env_vars)?;
    let mut command = Command::new(sheep);
    command
        .args(["boot", "--profile", selected_product_profile(false, env_vars)?, "--media", media])
        // #1065: legacy combined storage remains ATA device 0; this only provisions the
        // empty packet drive at device 1 so a later RPC can insert media without rebooting.
        .args(["--env", "NS_M18_ATAPI_DEVICE=1"])
        .args(["--timeout", "0"])
        .args(["--", "--setenv"])
        .arg(format!("HOME={}", vm_dir.to_string_lossy()))
        .arg("--setenv")
        .arg(format!(
            "NS_RPC_DISCOVERY_FILE={}",
            vm_dir.join("rpc_socket").to_string_lossy()
        ));
    apply_console_transport_to_sheep_command(&mut command, transport, window_title);
    command
        .arg("--prefs")
        .arg(vm_dir.join("prefs"))
        .args(["--label", "siliconsheep"])
        .current_dir(vm_dir)
        // #39: end-user SheepStation Macs run uncapped without dev-host boot tokens.
        .env(boot_admission::UNLOCKED_BOOT_ENV.0, boot_admission::UNLOCKED_BOOT_ENV.1)
        .env("NS_SLOT_BINARY", emulator)
        .env("NS_SLOT_BOOTLOG_LINK", vm_dir.join("last_run.log"))
        .env("NS_SLOT_STREAM_BOOTLOG", "1");
    if let Some(vars) = env_vars {
        for (key, value) in vars {
            if !value.is_empty() {
                command.arg("--setenv").arg(format!("{}={}", key, value));
            }
        }
    }
    publish_rom_environment(&mut command, env_vars);
    Ok(command)
}

fn build_native_newworld_command(
    action: &str,
    sheep: &str,
    emulator: &str,
    optical: Option<&str>,
    target: Option<&str>,
    system: Option<&str>,
    exchange: Option<&str>,
    vm_dir: Option<&Path>,
    env_vars: Option<&HashMap<String, String>>,
) -> Result<Command, String> {
    build_native_newworld_command_with_transport(
        action,
        sheep,
        emulator,
        optical,
        target,
        system,
        exchange,
        vm_dir,
        env_vars,
        vm::ConsoleTransport::Sdl3,
        "",
    )
}

#[allow(clippy::too_many_arguments)]
fn build_native_newworld_command_with_transport(
    action: &str,
    sheep: &str,
    emulator: &str,
    optical: Option<&str>,
    target: Option<&str>,
    system: Option<&str>,
    exchange: Option<&str>,
    vm_dir: Option<&Path>,
    env_vars: Option<&HashMap<String, String>>,
    transport: vm::ConsoleTransport,
    window_title: &str,
) -> Result<Command, String> {
    validate_newworld_env_vars(env_vars)?;
    let mut command = Command::new(sheep);
    command.args([action, "--profile", selected_product_profile(true, env_vars)?]);
    publish_rom_environment(&mut command, env_vars);
    if let Some(path) = optical {
        command.args(["--optical", path]);
    }
    if let Some(path) = target {
        command.args(["--target", path]);
    }
    if let Some(path) = system {
        command.args(["--system", path]);
    }
    if let Some(path) = exchange {
        command.args(["--exchange", path]);
    }
    command.env("NS_SLOT_BINARY", emulator);
    if action == "boot" {
        let vm_dir = vm_dir.ok_or("Native boot requires a Mac's folder")?;
        command
            .args(["--timeout", "0"])
            .args(["--", "--setenv"])
            .arg(format!("HOME={}", vm_dir.to_string_lossy()))
            .arg("--setenv")
            .arg(format!(
                "NS_RPC_DISCOVERY_FILE={}",
                vm_dir.join("rpc_socket").to_string_lossy()
            ));
        apply_console_transport_to_sheep_command(&mut command, transport, window_title);
        command
            .arg("--prefs")
            .arg(vm_dir.join("prefs"))
            .args(["--label", "siliconsheep"])
            .current_dir(vm_dir)
            // #39: end-user SheepStation Macs run uncapped without dev-host boot tokens.
            .env(boot_admission::UNLOCKED_BOOT_ENV.0, boot_admission::UNLOCKED_BOOT_ENV.1)
            .env("NS_SLOT_BOOTLOG_LINK", vm_dir.join("last_run.log"))
            .env("NS_SLOT_STREAM_BOOTLOG", "1");
        if let Some(vars) = env_vars {
            for (key, value) in vars {
                if !value.is_empty() {
                    command.arg("--setenv").arg(format!("{}={}", key, value));
                }
            }
        }
    } else if let Some(vars) = env_vars {
        for (key, value) in vars {
            if !value.is_empty() {
                command.env(key, value);
            }
        }
    }
    command.env_remove(STALE_DRIVER_ALLOW_ENV);
    Ok(command)
}

const SINGLE_DISK_OWNER_ENV: &str = "NS_EXTFS_SINGLE_DISK_OWNER";
/// Whether the app opts eligible Macs into the single-owner Shared Folder driver by default.
/// On again since #38. It was off after rc.1 testing (#29 golden): with the CD drive attached,
/// Apple's `.AppleCD` holds unit 62, and the old owner, fixed to unit 62, refused and withheld
/// the Unix volume. The engine now installs the owner at a free unit (never 62), labels Unix with
/// that unit, and falls back to the classic path (logging `[EXTFS-SINGLE-OWNER] FALLBACK
/// classic`) when it cannot install. Explicit or inherited `NS_EXTFS_SINGLE_DISK_OWNER=0` (or an
/// explicit empty value) still opts out; `=1` still opts in. Live golden verification of the
/// default-on path with the CD attached is pending.
const SINGLE_DISK_OWNER_APP_DEFAULT: bool = true;

// Test-only: lets a test pin the default on its own thread, so the eligibility rules stay covered
// whatever the shipped value is, and the off path stays covered while it ships on. Shipping
// builds read SINGLE_DISK_OWNER_APP_DEFAULT directly.
#[cfg(test)]
thread_local! {
    static SINGLE_DISK_OWNER_DEFAULT_OVERRIDE: std::cell::Cell<Option<bool>> =
        const { std::cell::Cell::new(None) };
}

fn single_disk_owner_app_default() -> bool {
    #[cfg(test)]
    if let Some(value) = SINGLE_DISK_OWNER_DEFAULT_OVERRIDE.with(|cell| cell.get()) {
        return value;
    }
    SINGLE_DISK_OWNER_APP_DEFAULT
}

/// Derive only the installed native boot's Shared Folder policy. Preflight and
/// installer commands keep their original inputs; engine admission still checks
/// the detected OS and the actual guest driver ownership before publishing Unix.
fn installed_shared_folder_boot_env(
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
fn build_installed_native_newworld_command_with_transport(
    sheep: &str,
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
    transport: vm::ConsoleTransport,
    window_title: &str,
) -> Result<Command, String> {
    let vars = installed_shared_folder_boot_env(
        profile,
        enforced_prefs,
        resolved_rom,
        explicit,
        inherited,
    );
    let mut command = build_native_newworld_command_with_transport(
        "boot",
        sheep,
        emulator,
        optical,
        None,
        Some(system),
        exchange,
        Some(vm_dir),
        Some(&vars),
        transport,
        window_title,
    )?;
    // The generic builder omits empty diagnostic values. Here an explicit empty
    // owner value must override a nonempty inherited value, so forward it once.
    if vars.get(SINGLE_DISK_OWNER_ENV).is_some_and(String::is_empty) {
        command.args(["--setenv", &format!("{SINGLE_DISK_OWNER_ENV}=")]);
    }
    Ok(command)
}

fn ofci_bootpath(partition: u32) -> String {
    format!("/pci/mac-io/ata-3/ata-disk@0:{}", partition)
}

/// Boot command for a VM created with an installer + target disk (#446/#457): points
/// NS_M18_ATA_IMAGE directly at the persistent combined disk instead of using `--media`,
/// which always makes a disposable per-run copy (see sheep media.wrap/clone_or_wrap_for_boot)
/// -- a VM the user has installed onto needs its writes to actually persist across boots.
fn build_newworld_persistent_boot_command(
    sheep: &str,
    emulator: &str,
    ata_image: &str,
    optical: Option<&str>,
    partition: u32,
    vm_dir: &Path,
    env_vars: Option<&HashMap<String, String>>,
) -> Result<Command, String> {
    build_newworld_persistent_boot_command_with_transport(
        sheep,
        emulator,
        ata_image,
        optical,
        partition,
        vm_dir,
        env_vars,
        vm::ConsoleTransport::Sdl3,
        "",
    )
}

#[allow(clippy::too_many_arguments)]
fn build_newworld_persistent_boot_command_with_transport(
    sheep: &str,
    emulator: &str,
    ata_image: &str,
    optical: Option<&str>,
    partition: u32,
    vm_dir: &Path,
    env_vars: Option<&HashMap<String, String>>,
    transport: vm::ConsoleTransport,
    window_title: &str,
) -> Result<Command, String> {
    validate_newworld_env_vars(env_vars)?;
    let mut command = Command::new(sheep);
    command
        .args(["boot", "--profile", selected_product_profile(false, env_vars)?])
        .args(["--env", &format!("NS_M18_ATA_IMAGE={}", ata_image)])
        .args([
            "--env",
            &format!("NS_M18_OFCI_BOOTPATH={}", ofci_bootpath(partition)),
        ])
        .args(["--env", "NS_M18_DEV_ATA=1"])
        // The combined image keeps its exact device-0 path and partition boot identity.
        // Device 1 is the existing packet model, shared with native-separate launches.
        .args(["--env", "NS_M18_ATAPI_DEVICE=1"]);
    if let Some(path) = optical {
        command.args(["--env", &format!("NS_M18_ATAPI_IMAGE={}", path)]);
    }
    command
        .args(["--timeout", "0"])
        .args(["--", "--setenv"])
        .arg(format!("HOME={}", vm_dir.to_string_lossy()))
        .arg("--setenv")
        .arg(format!(
            "NS_RPC_DISCOVERY_FILE={}",
            vm_dir.join("rpc_socket").to_string_lossy()
        ));
    apply_console_transport_to_sheep_command(&mut command, transport, window_title);
    command
        .arg("--prefs")
        .arg(vm_dir.join("prefs"))
        .args(["--label", "siliconsheep"])
        .current_dir(vm_dir)
        // #39: end-user SheepStation Macs run uncapped without dev-host boot tokens.
        .env(boot_admission::UNLOCKED_BOOT_ENV.0, boot_admission::UNLOCKED_BOOT_ENV.1)
        .env("NS_SLOT_BINARY", emulator)
        .env("NS_SLOT_BOOTLOG_LINK", vm_dir.join("last_run.log"))
        .env("NS_SLOT_STREAM_BOOTLOG", "1");
    if let Some(vars) = env_vars {
        for (key, value) in vars {
            if !value.is_empty() {
                command.arg("--setenv").arg(format!("{}={}", key, value));
            }
        }
    }
    publish_rom_environment(&mut command, env_vars);
    Ok(command)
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
    vde_launch: Option<vde_setup::LaunchReport>,
    /// #2979: set when the last launch stopped because its boot-admission wait ran out, with the
    /// launcher's last reason and bound. Kept here, not on the RunningVm, because the Library and
    /// Console learn of the stop only after the reap has removed that entry. Reset at launch.
    pub admission_timeout: Option<LaunchQueueState>,
    #[serde(skip)]
    pub snapshot_restore_refusal: Option<String>,
}

#[derive(Clone)]
struct ThumbnailStopSignal {
    stopped: Arc<AtomicBool>,
    wake: Arc<(Mutex<bool>, Condvar)>,
}

impl ThumbnailStopSignal {
    fn new() -> Self {
        Self {
            stopped: Arc::new(AtomicBool::new(false)),
            wake: Arc::new((Mutex::new(false), Condvar::new())),
        }
    }

    fn stop(&self) {
        self.stopped.store(true, Ordering::Release);
        let (lock, cvar) = &*self.wake;
        if let Ok(mut flag) = lock.lock() {
            *flag = true;
            cvar.notify_all();
        }
    }

    fn is_stopped(&self) -> bool {
        self.stopped.load(Ordering::Acquire)
    }

    fn wait_timeout(&self, duration: std::time::Duration) -> bool {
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

struct RunningVm {
    child: Child,
    // SheepStation owns this host-timed process alongside the emulator so stop, Restart, and
    // process-exit all cancel/reap it. Letting an independent player outlive the VM is especially
    // confusing when a failed boot returns to the Library but its chime keeps playing.
    startup_sound: Option<HostStartupSound>,
    console_transport: vm::ConsoleTransport,
    // When this Mac was started, as milliseconds since the Unix epoch.
    //
    // The supervisor owns this rather than the frontend because every window is a separate
    // WebView with its own module state: the Console's Start wrote the timestamp into the
    // Console's memory while the Library, the only place that displays elapsed time, had no
    // entry -- so the readout silently never appeared. It was also lost whenever the Library was
    // reopened for an already-running Mac. One supervisor, three windows, one answer.
    launched_at_ms: u64,
    // A supervisor generation is deliberately distinct from launched_at_ms: wall-clock values
    // can repeat within a millisecond or move backwards, while stale status replies must never
    // be accepted as evidence for a later process.
    run_id: Arc<AtomicU64>,
    rpc: Option<rpc_client::RpcClient>,
    /// The RPC client is currently lent out to a long call (#1012).
    ///
    /// `rpc: None` normally means "not connected yet", and `ensure_rpc` answers it by
    /// connecting. That is the wrong answer while the client is merely borrowed: the
    /// emulator's `rpc_unix` accepts ONE client at a time, so a second socket would sit
    /// unread in the listen backlog and every call on it would hang. This distinguishes
    /// the two, so a concurrent caller is refused immediately instead of quietly building
    /// a connection that can never work.
    rpc_borrowed: bool,
    managed_by_sheep: bool,
    rom_selection: Option<vm::MediaRom>,
    // Cross-process fail-closed ownership for VM bundle storage. UI state alone cannot stop a
    // second SheepStation/acceptance process from trying host-side exchange or backup work.
    _companion: Option<unclassic_mac::Session>,
    // `UnClassic.dsk` attaches onto device 1 at launch without persisting into `profile.exchange_disk`,
    // so live optical, Guest Tools, or future Guest Services insertions must check this flag.
    unclassic_disk_attached: bool,
    _storage_lock: vm::StorageLock,
    guest_services: Option<Arc<Mutex<guest_services::Session>>>,
    // Resolved launch environment passed to the child process, kept so `get_writable_volumes`
    // can report whether `.Disk` (`NS_M18_DISK_CLASSIC*`) was armed at launch.
    env_vars: Option<HashMap<String, String>>,
    /// Form factor pinned once at launch (`"desktop"` | `"laptop"`), invariant across host power transitions.
    resolved_machine_type: Option<String>,
    guest_vm_runtime_status: Arc<Mutex<GuestVmRuntimeStatus>>,
    launch_queue: Arc<Mutex<LaunchQueueState>>,
    /// #3013: this run's pending Shut Down and what the guest was seen running since. A new
    /// RunningVm starts with a fresh one (and same-PID Restart resets it in-place), so it never
    /// outlives the run generation it describes.
    shutdown_watch: Arc<Mutex<shutdown_watch::ShutdownWatch>>,
    thumbnail_stop: ThumbnailStopSignal,
    reader_thread: Option<std::thread::JoinHandle<()>>,
    event_thread: Option<std::thread::JoinHandle<()>>,
    thumbnail_thread: Option<std::thread::JoinHandle<()>>,
    printer_watcher: Option<printer::VmWatcherGuard>,
    pending_restore_swap_guard: Option<snapshots::RestoredDiskSwapGuard>,
}

impl Drop for RunningVm {
    fn drop(&mut self) {
        self.thumbnail_stop.stop();
    }
}

struct HostStartupSound {
    child: Option<Child>,
}

impl HostStartupSound {
    fn stop(&mut self) {
        if let Some(mut child) = self.child.take() {
            // kill may report InvalidInput when afplay ended between try_wait and kill. Waiting is
            // still required: a completed child remains a zombie until its owner reaps it.
            let _ = child.kill();
            let _ = child.wait();
        }
    }

    fn reap_if_finished(&mut self) {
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
fn start_host_startup_sound(profile: &VmProfile, vm_dir: &Path) -> Option<HostStartupSound> {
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
fn start_host_startup_sound(_profile: &VmProfile, _vm_dir: &Path) -> Option<HostStartupSound> {
    None
}

#[derive(serde::Serialize)]
#[serde(rename_all = "camelCase")]
struct VmConsoleTransport {
    console_transport: String,
}

/// Live, per-launch evidence for SheepStation's experimental Guest Virtual Memory setting.
/// `requested` is the exact launch configuration; `observed` is set only when the emulator emits
/// its existing VM-shadow publication receipt. A running process or forwarded flags alone never
/// prove that the guest completed Virtual Memory activation.
#[derive(Clone, Default, serde::Serialize)]
#[serde(rename_all = "camelCase")]
struct GuestVmRuntimeStatus {
    run_id: u64,
    requested: bool,
    observed: bool,
    observation: Option<String>,
    /// #1897: the emulator's `[VM-STATE] state=<name>` receipt for this run, verbatim name.
    /// `forced-zero` is the diagnostic stub ($B78 = 0): it looks like "VM off" but boots like a
    /// Mac whose VM failed, with extensions disabled. The UI must say so rather than "off".
    vm_state: Option<String>,
    /// #3451: the emulator's startup `[VM-STATE] policy=<name>` receipt (`guest-controlled` or
    /// `hybrid`), printed once at `ns_architecture_finalize()` before the first guest instruction.
    /// Kept across same-PID restarts so Gen-2 pre-StartVM does not revert to "Unknown".
    vm_policy: Option<String>,
}

/// True for the emulator's flush-thrash advisory (`[JIT-CACHE] warning: ...`, #2601).
/// Anchored at the start of the line so a guest string or path that merely contains the
/// text cannot raise the notice.
fn is_jit_cache_thrash_warning(line: &str) -> bool {
    line.starts_with("[JIT-CACHE] warning:")
}

fn parse_vm_state_token(line: &str, key: &str) -> Option<String> {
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
fn observe_vm_state(status: &mut GuestVmRuntimeStatus, line: &str) {
    if let Some(policy) = parse_vm_state_token(line, "policy") {
        status.vm_policy = Some(policy);
    }
    if let Some(state) = parse_vm_state_token(line, "state") {
        status.vm_state = Some(state);
    }
}

const VM_SHADOW_COHERENT_RECEIPT: &str = "[XLATE] VM-SHADOW DECLINED";

/// Return the canonical VM-shadow publication receipt carried by `line`, if any.
///
/// Technical: under Coherent Memory (#2871; Routed Memory retired in Phase C) the
/// software TLB serves the guest's own page tables directly, so the StartVM publication
/// seam declines any host shadow and prints `[XLATE] VM-SHADOW DECLINED`.
/// Plain terms: this line means Mac OS reached its Virtual Memory startup handoff.
fn vm_shadow_publication_receipt(line: &str) -> Option<&'static str> {
    if line.contains(VM_SHADOW_COHERENT_RECEIPT) {
        Some(VM_SHADOW_COHERENT_RECEIPT)
    } else {
        None
    }
}

fn observe_vm_shadow_publication(status: &mut GuestVmRuntimeStatus, line: &str) {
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
fn guest_vm_requested(env_vars: Option<&HashMap<String, String>>) -> bool {
    env_vars.is_some_and(|vars| vars.get("NS_M18_GUEST_VM_OFF").is_some_and(|value| value == "0"))
}

fn allocate_supervisor_run_id(next_run_id: &AtomicU64) -> u64 {
    next_run_id.fetch_add(1, Ordering::Relaxed)
}

const SAMEPID_RESTART_RECEIPT: &str = "[RESTART] machine reset/rebind complete";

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
fn observe_samepid_restart(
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
        let _ = app.emit("vm-samepid-restarted", serde_json::json!({ "id": vm_id, "runId": new_run_id }));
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
struct TargetSupport {
    available: bool,
    rom_path: String,
    detail: String,
}

#[cfg(target_os = "macos")]
extern "C" {
    fn ns_host_power_watch_start(
        callback: extern "C" fn(libc::c_int, *mut libc::c_void),
        ctx: *mut libc::c_void,
    ) -> libc::c_int;
}

struct AppState {
    running: Mutex<HashMap<String, RunningVm>>,
    inspector: Arc<Mutex<HashMap<String, VmInspectorState>>>,
    next_run_id: Arc<AtomicU64>,
    /// #3013: Macs whose Software Update offer got "Not Now" in THIS app process. Kept in memory
    /// on purpose: the next launch asks again; only Don't Ask Again is written to the bundle.
    su_offer_deferred: Mutex<HashSet<String>>,
    /// Running `(vm_id, run_id)` pairs whose `attach_at_start` writable disks have converged.
    writable_converged: Mutex<HashMap<String, u64>>,
    /// In-flight background writable-volume convergence probes keyed by `(vm_id, run_id)` so
    /// 2-second `get_running_vms` polls deduplicate without blocking the AppKit main thread.
    writable_converging: Arc<Mutex<HashSet<(String, u64)>>>,
    /// Most recently focused or launched SDL3-managed Mac for host menu bar fallback routing.
    last_focused_sdl3_vm_id: Arc<Mutex<Option<String>>>,
    sleeping_vm_ids: Arc<Mutex<HashSet<String>>>,
    host_sleep_paused_vm_ids: Arc<Mutex<HashSet<String>>>,
    /// Per-VM foreground focus gate and live flags for in-guest SheepStation Settings (Issue #35).
    guest_settings_state: Arc<Mutex<guest_settings::HostGuestSettingsState>>,
    snapshot_ops_in_flight: Mutex<HashSet<String>>,
    /// Per-Mac launch reservations held across async companion preparation (`unclassic_mac::prepare`)
    /// until `running.insert` completes or launch fails, preventing overlapping `uc-supervisor`
    /// spawns from unlinking an active `uc3` socket.
    launches_in_flight: Mutex<HashSet<String>>,
    /// Per-Mac reservations held across stopped-VM disk/lifecycle operations so `launch_vm` and
    /// `restore_vm_snapshot` cannot start that Mac concurrently while `state.running` stays
    /// unlocked for all other Macs. Excluded from `active_running_vm_ids_for_quit` so
    /// stopped-disk work does not trigger running-VM quit dialogs.
    stopped_ops_in_flight: Mutex<HashSet<String>>,
    /// Set when `app.quit` (`Cmd+Q`) arrives while the Library window is closed and at least one
    /// Mac is running, so the reopened Library window shows the quit confirmation on startup.
    pending_app_quit: AtomicBool,
    /// True once the `"main"` Library WebView has registered its `"menu-command"` listener and
    /// called `take_pending_app_quit`, cleared on window build/destroy so `Cmd+Q` during window
    /// creation never emits into an unready WebView.
    library_ready: AtomicBool,
    /// Set atomically before `stop_running_vms_for_quit` / `app.exit(0)` so new launches or
    /// snapshot restores cannot slip past the running check while quitting is in progress.
    app_quitting: AtomicBool,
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

    fn ensure_vm_idle<'a>(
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

fn software_update_offers_for_state(state: &AppState) -> Vec<software_update::ScheduleOffer> {
    let (running, reaped_threads): (HashSet<String>, Vec<std::thread::JoinHandle<()>>) = {
        let mut running = state.running.lock().unwrap_or_else(|e| e.into_inner());
        let (_, threads) = refresh_running_vms_collecting(&mut running, &state.inspector);
        (running.keys().cloned().collect(), threads)
    };
    join_reaped_threads(reaped_threads);
    let deferred = state
        .su_offer_deferred
        .lock()
        .map(|d| d.clone())
        .unwrap_or_default();
    software_update::offers(&running, &deferred)
}

/// #3013 part 3: the stopped library Macs to ask about turning their Software Update schedule
/// off. Read-only on each disk, under that Mac's storage lease.
#[tauri::command]
async fn software_update_offers(
    app: tauri::AppHandle,
) -> Vec<software_update::ScheduleOffer> {
    tauri::async_runtime::spawn_blocking(move || {
        let app_state = app.state::<AppState>();
        software_update_offers_for_state(&app_state)
    })
    .await
    .unwrap_or_default()
}

fn apply_software_update_offer_for_state(
    id: &str,
    state: &AppState,
) -> Result<software_update::ScheduleReceipt, String> {
    with_stopped_vm_op(
        state,
        id,
        "Shut this Mac down first; its settings can be changed only while it is stopped.",
        "Wait for startup to finish before changing this Mac's Software Update setting.",
        "Wait for the current disk operation on this Mac to finish before changing this Mac's Software Update setting.",
        |vm_id| software_update::apply_offer(vm_id, false),
    )
}

#[tauri::command]
async fn apply_software_update_offer(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<software_update::ScheduleReceipt, String> {
    let _ = &state;
    run_blocking_state(app, "Software Update setting", move |s| {
        apply_software_update_offer_for_state(&id, s)
    })
    .await
}

#[tauri::command]
fn defer_software_update_offer(id: String, state: State<AppState>) -> Result<(), String> {
    state.su_offer_deferred.lock().map_err(|e| e.to_string())?.insert(id);
    Ok(())
}

#[tauri::command]
fn decline_software_update_offer(id: String) -> Result<software_update::ScheduleReceipt, String> {
    software_update::decline_offer(&id)
}

#[tauri::command]
fn list_vms() -> Vec<VmProfile> {
    vm::list_profiles()
}

/// Why the library is empty, when it is empty for a bad reason.
///
/// `list_vms` cannot carry this: an empty Vec is the correct answer both for a new install and for
/// a library whose manifest could not be parsed, and the frontend must tell those apart. Showing
/// "No Virtual Machines" over a damaged manifest invites the user to create one, which is the
/// action that used to overwrite it.
#[tauri::command]
fn library_load_error() -> Option<String> {
    vm::manifest_unreadable_reason()
}

#[tauri::command]
fn get_vm_media_health(id: String) -> Result<media_health::MediaHealthSummary, String> {
    let profile = vm::get_profile(&id)?;
    Ok(media_health::check_profile_media_health(&profile))
}

#[tauri::command]
async fn create_vm(request: CreateVmRequest) -> Result<VmProfile, String> {
    // Provisioning verifies the full offline archives. Keep the event loop
    // responsive while the assistant holds the creation controls disabled.
    tauri::async_runtime::spawn_blocking(move || create_vm_impl(request))
        .await.map_err(|_| "Setup could not complete. Check the Mac List before retrying.")?
}

fn create_vm_impl(mut request: CreateVmRequest) -> Result<VmProfile, String> {
    if request.machine_target == "newworld" {
        let native = vm::resolved_newworld_storage_topology(&request)?
            == Some(vm::NEWWORLD_STORAGE_NATIVE_SEPARATE_V1);
        let source = if native && request.target_disk_mode == "existing" {
            &request.target_disk_path
        } else {
            &request.disk_path
        };
        let env;
        if request.rom_override.is_empty() {
            let binding = resolve_media_rom(source)?;
            env = media_rom_env(&binding)?;
            request.rom_path = binding.path.clone();
            request.media_rom = Some(binding);
        } else {
            let binding = resolve_rom_file(&request.rom_override)?;
            request.rom_path = binding.path.clone();
            env = media_rom_env(&binding)?;
        }
        if native {
            if request.target_disk_mode == "existing" {
                // Creation rechecks the same read-only original as selection;
                // writable launch admission applies only to the later owned copy.
                run_system_import_preflight(source, &env)?;
            } else {
                run_native_newworld_preflight(Some(source), None, None, None, Some(&env))?;
            }
        } else {
            run_newworld_preflight(source, Some(&env))?;
        }
    }
    vm::create_profile(&request)
}

fn delete_vm_for_state(id: &str, state: &AppState) -> Result<(), String> {
    with_stopped_vm_op(
        state,
        id,
        "Shut down this Mac before deleting it.",
        "This Mac is starting. Wait for startup to finish before deleting it.",
        "Wait for the current disk operation on this Mac to finish before deleting it.",
        vm::delete_profile,
    )
}

#[tauri::command]
async fn delete_vm(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), String> {
    let _ = &state;
    run_blocking_state(app, "Delete Mac", move |s| delete_vm_for_state(&id, s)).await
}

fn delete_vm_when_stopped(
    id: &str,
    running_vms: &Mutex<HashMap<String, RunningVm>>,
) -> Result<(), String> {
    delete_vm_when_stopped_with_inflight(id, running_vms, None)
}

fn delete_vm_when_stopped_with_inflight(
    id: &str,
    running_vms: &Mutex<HashMap<String, RunningVm>>,
    launches_in_flight: Option<&Mutex<HashSet<String>>>,
) -> Result<(), String> {
    let running = running_vms.lock().map_err(|e| e.to_string())?;
    if running.contains_key(id) {
        return Err("Shut down this Mac before deleting it.".to_string());
    }
    if launches_in_flight
        .map(|m| m.lock().map_err(|e| e.to_string()))
        .transpose()?
        .is_some_and(|set| set.contains(id))
    {
        return Err("This Mac is starting. Wait for startup to finish before deleting it.".to_string());
    }
    // Keep launch excluded while the bundle is staged, the manifest is committed, and the staged
    // files are removed. Otherwise a launch could race between the stopped check and deletion.
    let result = vm::delete_profile(id);
    drop(running);
    result
}

#[tauri::command]
async fn duplicate_vm(
    id: String,
    new_name: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<VmProfile, String> {
    let _ = &state;
    run_stopped_vm_op(
        app,
        "Duplicate Mac",
        id,
        "Shut down this Mac before duplicating it.",
        "Wait for startup to finish before duplicating this Mac.",
        "Wait for the current disk operation on this Mac to finish before duplicating it.",
        move |vm_id| vm::duplicate_profile(vm_id, &new_name),
    )
    .await
}

#[tauri::command]
async fn mark_vm_installed(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<VmProfile, String> {
    let _ = &state;
    // Defense-in-depth alongside the frontend's own isRunning check: flipping the boot
    // target while the installer is still running would make the NEXT launch boot a
    // possibly-empty/half-installed target instead of the installer (#446/#457).
    // StoppedVmOpGuard excludes concurrent launches while leaving state.running unlocked.
    run_stopped_vm_op(
        app,
        "Mark Mac installed",
        id,
        "Shut down this Mac before marking it as installed.",
        "Wait for startup to finish before marking this Mac as installed.",
        "Wait for the current disk operation on this Mac to finish before marking this Mac as installed.",
        mark_vm_installed_stopped,
    )
    .await
}

fn mark_vm_installed_stopped(id: &str) -> Result<VmProfile, String> {
    let profile = vm::get_profile(id)?;
    if profile.machine_target == "newworld" && profile.is_native_separate_newworld() {
        resolve_profile_rom(&profile, Some(profile.system_disk.as_deref().ok_or("No installation target disk")?))?;
    }
    vm::mark_vm_installed(id)
}

#[tauri::command]
fn boot_native_installer_again(id: String, state: State<AppState>) -> Result<VmProfile, String> {
    let running = state.ensure_vm_idle(
        &id,
        "Shut down this Mac before changing its startup device.",
        "Wait for startup to finish before changing this Mac's startup device.",
    )?;
    let profile = vm::get_profile(&id)?;
    let optical = profile
        .installer_media
        .as_deref()
        .ok_or("This Mac no longer has an installer ISO selected.")?;
    let selected_rom = if profile.machine_target == "newworld" {
        Some(media_rom_env(&resolve_profile_rom(&profile, Some(optical))?)?)
    } else {
        None
    };
    run_native_newworld_preflight(Some(optical), None, None, None, selected_rom.as_ref())
        .map_err(|detail| format!("Installer ISO is unavailable or incompatible:\n{}", detail))?;
    let result = vm::return_to_native_installer(&id);
    drop(running);
    result
}

#[tauri::command]
fn locate_native_installer(
    id: String,
    path: String,
    state: State<AppState>,
) -> Result<VmProfile, String> {
    let running = state.ensure_vm_idle(
        &id,
        "Shut down this Mac before changing its installer ISO.",
        "Wait for startup to finish before changing this Mac's installer ISO.",
    )?;
    let profile = vm::get_profile(&id)?;
    let selected_rom = if profile.machine_target == "newworld" {
        Some(media_rom_env(&resolve_profile_rom(&profile, Some(&path))?)?)
    } else {
        None
    };
    run_native_newworld_preflight(Some(&path), None, None, None, selected_rom.as_ref())
        .map_err(|detail| format!("Installer ISO is unavailable or incompatible:\n{}", detail))?;
    let result = vm::set_native_installer_media(&id, path);
    drop(running);
    result
}

#[tauri::command]
fn verify_rom(path: String) -> Result<vm::RomInfo, String> {
    vm::verify_rom(&path)
}

#[tauri::command]
fn set_newworld_rom_override(id: String, path: Option<String>, state: State<AppState>) -> Result<VmProfile, String> {
    let running = state.running.lock().map_err(|e| e.to_string())?;
    if running.contains_key(&id) {
        return Err("Shut down this Mac before changing its ROM selection.".into());
    }
    set_newworld_rom_override_stopped(&id, path.as_deref())
}

fn set_newworld_rom_override_stopped(id: &str, path: Option<&str>) -> Result<VmProfile, String> {
    let _storage = vm::lock_storage(id)?;
    let mut profile = vm::get_profile(id)?;
    if profile.machine_target != "newworld" {
        return Err("ROM source selection is available only for NewWorld Macs.".into());
    }
    profile.rom_override = path.filter(|p| !p.is_empty()).map(String::from);
    // Validate before committing the choice. Returning to automatic cannot strand
    // the Mac with a missing boot-volume ROM; users keep their previous selection on error.
    let binding = resolve_profile_rom(&profile, None)?;
    ram_policy::validate(&profile, i64::from(profile.ram_mb) * ram_policy::MIB, Some(&binding.family))?;
    vm::update_metadata(id, |saved| {
        saved.rom_override = profile.rom_override.clone();
        saved.rom_path = binding.path.clone();
        saved.media_rom = if saved.rom_override.is_none() { Some(binding.clone()) } else { None };
    })?;
    vm::get_profile(id)
}

#[tauri::command]
fn get_target_support(target: String) -> Result<TargetSupport, String> {
    if target == "oldworld" {
        return Ok(TargetSupport {
            available: true,
            rom_path: String::new(),
            detail: "Choose an OldWorld Power Macintosh ROM.".to_string(),
        });
    }
    if target != "newworld" {
        return Err("Unknown target system".to_string());
    }
    if let Err(detail) = find_emulator_binary() {
        return Ok(TargetSupport {
            available: false,
            rom_path: String::new(),
            detail,
        });
    }

    let sheep = find_sheep_cli().ok_or(
        "SheepStation launcher runtime not found. Reinstall SheepStation or run it from a SheepStation checkout."
            .to_string(),
    )?;
    let _ = sheep;
    Ok(TargetSupport {
        available: true,
        rom_path: String::new(),
        detail: "Choose universal Mac OS 9.2.2 media. Its own ROM will be read and checked before setup.".to_string(),
    })
}

fn resolve_rom_command(mut command: Command) -> Result<vm::MediaRom, String> {
    let output = command.output()
        .map_err(|e| format!("Could not inspect the selected ROM: {}", e))?;
    if !output.status.success() {
        return Err(String::from_utf8_lossy(&output.stderr).trim().to_string());
    }
    let binding: vm::MediaRom = serde_json::from_slice(&output.stdout)
        .map_err(|e| format!("Invalid ROM discovery result: {}", e))?;
    media_rom_env(&binding)?;
    Ok(binding)
}

fn resolve_media_rom(path: &str) -> Result<vm::MediaRom, String> {
    resolve_media_rom_partition(path, None)
}

fn resolve_media_rom_partition(path: &str, partition: Option<u32>) -> Result<vm::MediaRom, String> {
    let sheep = find_sheep_cli().ok_or("SheepStation launcher runtime not found")?;
    let mut command = Command::new(sheep);
    command.args(["rom-from-media", "--media", path, "--json"]);
    if let Some(index) = partition {
        command.args(["--partition", &index.to_string()]);
    }
    let binding = resolve_rom_command(command)?;
    validate_discovered_partition(&binding, partition)?;
    Ok(binding)
}

fn validate_discovered_partition(binding: &vm::MediaRom, requested: Option<u32>) -> Result<(), String> {
    // New discovery must publish its actual span. Optional fields exist for old
    // persisted records/manual files, not as an escape from a new selection.
    media_rom_env(binding)?;
    if binding.filesystem == "rom-file" || binding.partition_offset_bytes.is_none()
        || binding.partition_size_bytes.is_none()
        || requested.is_some_and(|index| binding.partition_index != Some(index)) {
        return Err("ROM discovery did not record the selected partition provenance.".into());
    }
    Ok(())
}

fn resolve_rom_file(path: &str) -> Result<vm::MediaRom, String> {
    let sheep = find_sheep_cli().ok_or("SheepStation launcher runtime not found")?;
    let mut command = Command::new(sheep);
    command.args(["rom-from-file", "--rom", path, "--json"]);
    resolve_rom_command(command)
}

fn media_rom_source(profile: &VmProfile) -> Result<&str, String> {
    if !profile.is_native_separate_newworld() {
        return profile.disk_paths.first().map(String::as_str)
            .filter(|path| !path.is_empty())
            .ok_or_else(|| "This Mac has no selected boot media for ROM discovery.".into());
    }
    let source = match profile.newworld_boot_role.as_deref() {
        Some(vm::NEWWORLD_BOOT_INSTALLER) => profile.installer_media.as_deref(),
        Some(vm::NEWWORLD_BOOT_TARGET_PENDING | vm::NEWWORLD_BOOT_TARGET_FAILED | vm::NEWWORLD_BOOT_INSTALLED)
            => profile.system_disk.as_deref(),
        _ => return Err("Unknown boot role; cannot select this Mac's ROM source".into()),
    };
    source.filter(|p| !p.is_empty())
        .ok_or_else(|| "This Mac has no ROM source for its selected boot role".into())
}

fn explicit_rom_override<'a>(profile: &'a VmProfile, vars: Option<&'a HashMap<String, String>>) -> Result<Option<&'a str>, String> {
    selected_product_profile(profile.is_native_separate_newworld(), vars)?;
    // A caller-supplied diagnostic override has precedence over the saved choice.
    for key in ROM_SELECTION_KEYS {
        if let Some(path) = vars.and_then(|v| v.get(*key)).filter(|p| !p.is_empty()) {
            return Ok(Some(path));
        }
    }
    Ok(profile.rom_override.as_deref().filter(|p| !p.is_empty()))
}

fn resolve_profile_rom(profile: &VmProfile, source: Option<&str>) -> Result<vm::MediaRom, String> {
    if let Some(path) = explicit_rom_override(profile, None)? {
        resolve_rom_file(path)
    } else {
        let partition = if source.is_none() && !profile.is_native_separate_newworld() {
            profile.active_boot_partition
        } else { None };
        resolve_media_rom_partition(match source { Some(path) => path, None => media_rom_source(profile)? }, partition)
    }
}

fn media_rom_env(binding: &vm::MediaRom) -> Result<HashMap<String, String>, String> {
    // Historical/manual records have no partition geometry. A newly recorded
    // span must be complete and bounded; partial provenance cannot identify the
    // extracted source bytes. These checks do not establish guest boot selection.
    match (binding.partition_index, binding.partition_offset_bytes, binding.partition_size_bytes) {
        (None, None, None) => {},
        (index, Some(offset), Some(size)) if binding.filesystem != "rom-file"
            && offset % 512 == 0 && size % 512 == 0
            && match index {
                Some(index) => (1..=4096).contains(&index) && offset > 0,
                None => offset == 0 && size == binding.source_size,
            }
            && size > 0 && offset <= binding.source_size && size <= binding.source_size - offset => {},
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

fn run_newworld_preflight(
    media: &str,
    env_vars: Option<&std::collections::HashMap<String, String>>,
) -> Result<(), String> {
    let sheep = find_sheep_cli()
        .ok_or("SheepStation launcher runtime not found. Reinstall SheepStation or run it from a SheepStation checkout.")?;
    let emulator = find_emulator_binary()?;
    let mut command = build_newworld_preflight_command(&sheep, &emulator, media, env_vars)?;
    let check = command
        .output()
        .map_err(|e| format!("Failed to run NewWorld preflight: {}", e))?;
    if check.status.success() {
        return Ok(());
    }
    let stdout = String::from_utf8_lossy(&check.stdout);
    let stderr = String::from_utf8_lossy(&check.stderr);
    Err(format!("{}{}", stdout, stderr).trim().to_string())
}

fn run_newclassic_preflight(
    sheep: &str,
    emulator: &str,
    system: &str,
    env_vars: Option<&HashMap<String, String>>,
) -> Result<(), String> {
    let mut command =
        system_architecture::build_newclassic_preflight_command(sheep, emulator, system, env_vars);
    publish_rom_environment(&mut command, env_vars);
    let check = command
        .output()
        .map_err(|e| format!("Failed to run New Classic preflight: {}", e))?;
    if check.status.success() {
        return Ok(());
    }
    let stdout = String::from_utf8_lossy(&check.stdout);
    let stderr = String::from_utf8_lossy(&check.stderr);
    Err(format!("{}{}", stdout, stderr).trim().to_string())
}

/// Stable stderr tag `sheep` prints after a machine-readable refusal (`STALE_DRIVER_MARKER`
/// in SheepShaver/tools/sheep). Matching this tag and its JSON, never the prose before it,
/// keeps the app's wording independent of CLI message edits.
const SHEEP_REFUSAL_MARKER: &str = "sheep-refusal: ";

#[derive(Debug, PartialEq)]
struct StaleDriverRefusal {
    role: String,
    path: String,
    recovery: String,
}

fn parse_stale_driver_refusal(detail: &str) -> Option<StaleDriverRefusal> {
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
fn stale_driver_gui_message(refusal: &StaleDriverRefusal) -> String {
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
fn native_preflight_error(context: &str, detail: String) -> String {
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
    fn real_sheep_refusal_output_parses_for_every_role() {
        let mut seen = Vec::new();
        for block in SHEEP_REFUSAL_GOLDEN.split("=== role: ").skip(1) {
            let (role, output) = block.split_once(" ===\n").expect("golden block header");
            let refusal = parse_stale_driver_refusal(output)
                .unwrap_or_else(|| panic!("no refusal parsed for {role}: {output}"));
            assert_eq!(refusal.role, role);
            assert!(refusal.path.starts_with("/Macs/A.sheepvm/"), "{refusal:?}");
            assert!(refusal.recovery.starts_with("/sheep media refresh-driver "), "{refusal:?}");
            assert!(refusal.recovery.contains("-refreshed.dsk"), "{refusal:?}");
            let message = native_preflight_error("Native NewWorld preflight failed", output.to_string());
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

    fn sheep_output_at(role: &str, path: &str, recovery: &str) -> String {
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

    fn sheep_output(role: &str) -> String {
        sheep_output_at(
            role,
            "/Macs/A.sheepvm/exchange.dsk",
            "/x/sheep media refresh-driver /Macs/A.sheepvm/exchange.dsk -o /Macs/A.sheepvm/exchange-refreshed.dsk",
        )
    }

    #[test]
    fn shell_quoted_recovery_and_spaced_names_pass_through_verbatim() {
        // P4: sheep shlex-quotes paths with spaces; the app must show that command unaltered.
        let path = "/Users/me/My Macs/Old Mac.sheepvm/exchange disk.dsk";
        let recovery = "'/Applications/Sheep Station.app/sheep' media refresh-driver \
                        '/Users/me/My Macs/Old Mac.sheepvm/exchange disk.dsk' -o \
                        '/Users/me/My Macs/Old Mac.sheepvm/exchange disk-refreshed.dsk'";
        let refusal = parse_stale_driver_refusal(&sheep_output_at("exchange", path, recovery)).unwrap();
        assert_eq!(refusal.path, path);
        assert_eq!(refusal.recovery, recovery);
        let message = stale_driver_gui_message(&refusal);
        assert!(message.contains("\u{201c}exchange disk.dsk\u{201d}"), "{message}");
        assert!(message.ends_with(recovery), "{message}");
    }

    #[test]
    fn disc_insert_preflight_never_rejudges_the_admitted_system_disk() {
        // B2: Insert Disc on a running New Classic Mac, or a legacy combined Mac not yet
        // started since upgrade, must not be refused over device 0's driver.
        let vars = HashMap::from([("NS_SHEEP_ROM_NEWWORLD_922".to_string(), "/admitted.rom".to_string())]);
        let command = build_disc_insert_preflight_command(
            "/sheep", "/owned-engine", "/discs/Data CD.iso", "/Macs/A.sheepvm/system.dsk", &vars,
        )
        .unwrap();
        let args: Vec<_> = command.get_args().map(|a| a.to_string_lossy().into_owned()).collect();
        assert_eq!(args[0], "preflight");
        assert!(args.windows(2).any(|p| p == ["--optical", "/discs/Data CD.iso"]), "{args:?}");
        assert!(args.windows(2).any(|p| p == ["--system", "/Macs/A.sheepvm/system.dsk"]), "{args:?}");
        assert_eq!(args.last().map(String::as_str), Some("--disc-insert"));
        assert!(!args.iter().any(|a| a == "--exchange" || a == "boot"), "{args:?}");
    }

    #[test]
    fn tagged_stale_driver_refusal_becomes_gui_wording() {
        let refusal = parse_stale_driver_refusal(&sheep_output("exchange")).unwrap();
        assert_eq!(refusal.role, "exchange");
        assert_eq!(refusal.path, "/Macs/A.sheepvm/exchange.dsk");
        let message = native_preflight_error("Native NewWorld preflight failed", sheep_output("exchange"));
        assert!(!message.contains("preflight failed"), "{message}");
        assert!(!message.contains("sheep-refusal"), "{message}");
        assert!(message.contains("Removable Disk \u{201c}exchange.dsk\u{201d}"), "{message}");
        assert!(message.contains("Disconnect the Removable Disk"), "{message}");
        assert!(message.contains("-o /Macs/A.sheepvm/exchange-refreshed.dsk"), "{message}");

        let system = native_preflight_error("Native NewWorld preflight failed", sheep_output("system"));
        assert!(system.contains("system disk \u{201c}exchange.dsk\u{201d}"), "{system}");
        assert!(system.contains("Use an existing Mac OS system disk"), "{system}");
        let import = stale_driver_gui_message(&parse_stale_driver_refusal(&sheep_output("import-source")).unwrap());
        assert!(import.contains("will not import it"), "{import}");
        // sheep's NS_M18_ATA_IMAGE refusal (#70 stage 3) has no dedicated arm: pin the fallback.
        let manual = stale_driver_gui_message(&parse_stale_driver_refusal(&sheep_output("manual-ata")).unwrap());
        assert!(manual.contains("out-of-date built-in disk driver"), "{manual}");
        assert!(manual.contains("use the copy instead"), "{manual}");
        assert!(manual.ends_with("-o /Macs/A.sheepvm/exchange-refreshed.dsk"), "{manual}");
    }

    #[test]
    fn untagged_or_other_refusals_keep_the_raw_detail() {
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

/// Preflight for Insert Disc. `--disc-insert` tells sheep not to re-judge device 0's ATA
/// driver: that disk's own launch path already did (native refusal, legacy combined
/// migration, or New Classic's HLE exemption), so a disc insert into a running New Classic
/// Mac or a not-yet-migrated combined Mac keeps working as it did before #58.
fn build_disc_insert_preflight_command(
    sheep: &str,
    emulator: &str,
    optical: &str,
    system: &str,
    env_vars: &HashMap<String, String>,
) -> Result<Command, String> {
    let mut command = build_native_newworld_command(
        "preflight", sheep, emulator, Some(optical), None, Some(system), None, None, Some(env_vars),
    )?;
    command.arg("--disc-insert");
    Ok(command)
}

fn run_disc_insert_preflight(
    optical: &str,
    system: &str,
    env_vars: &HashMap<String, String>,
) -> Result<(), String> {
    let sheep = find_sheep_cli().ok_or(
        "SheepStation launcher runtime not found. Reinstall SheepStation or run it from a SheepStation checkout.",
    )?;
    let emulator = find_emulator_binary()?;
    let check = build_disc_insert_preflight_command(&sheep, &emulator, optical, system, env_vars)?
        .output()
        .map_err(|e| format!("Failed to run native NewWorld preflight: {}", e))?;
    if check.status.success() {
        return Ok(());
    }
    Err(format!(
        "{}{}",
        String::from_utf8_lossy(&check.stdout),
        String::from_utf8_lossy(&check.stderr)
    )
    .trim()
    .to_string())
}

fn run_native_newworld_preflight(
    optical: Option<&str>,
    target: Option<&str>,
    system: Option<&str>,
    exchange: Option<&str>,
    env_vars: Option<&HashMap<String, String>>,
) -> Result<(), String> {
    let sheep = find_sheep_cli().ok_or(
        "SheepStation launcher runtime not found. Reinstall SheepStation or run it from a SheepStation checkout.",
    )?;
    let emulator = find_emulator_binary()?;
    let mut command = build_native_newworld_command(
        "preflight",
        &sheep,
        &emulator,
        optical,
        target,
        system,
        exchange,
        None,
        env_vars,
    )?;
    let check = command
        .output()
        .map_err(|e| format!("Failed to run native NewWorld preflight: {}", e))?;
    if check.status.success() {
        return Ok(());
    }
    let detail = format!(
        "{}{}",
        String::from_utf8_lossy(&check.stdout),
        String::from_utf8_lossy(&check.stderr)
    )
    .trim()
    .to_string();
    Err(detail)
}

#[tauri::command]
fn preflight_newworld_media(
    path: String,
    rom_override: Option<String>,
    system_disk_gib: Option<u32>,
) -> Result<String, String> {
    // Resolve the size first: an unoffered size is refused before any media work.
    let system_disk_bytes = vm::native_system_disk_bytes_for(system_disk_gib)?;
    let binding = match rom_override.as_deref().filter(|p| !p.is_empty()) {
        Some(rom) => resolve_rom_file(rom)?,
        None => resolve_media_rom(&path)?,
    };
    validate_fresh_installer_rom(&binding.family, rom_override.as_deref())?;
    run_native_newworld_preflight(
        Some(&path),
        None,
        None,
        None,
        Some(&media_rom_env(&binding)?),
    )?;
    let capacity = vm::native_system_capacity_summary(system_disk_bytes)?;
    Ok(format!(
        "Selected supported {} ROM. Native read-only media and emulator are ready. {}",
        binding.family, capacity
    ))
}

fn validate_fresh_installer_rom(family: &str, rom_override: Option<&str>) -> Result<(), String> {
    // The ordinary Fresh Install flow promises 9.2.2 and defaults to native PRAM,
    // which requires v02.28. General ROM discovery also admits older diagnostic
    // families; accepting those here mislabels 9.2.1 and fails later at Create.
    // Explicit advanced ROM choices and existing-disk import keep their contracts.
    // This checks the ROM family, not the identity of every file on the installer.
    if rom_override.is_none_or(|path| path.is_empty()) && family != "v02.28" {
        return Err(format!(
            "Unsupported installer ROM {family}. Choose the universal Mac OS 9.2.2 installer with its v02.28 ROM. Older media requires an explicit advanced ROM choice."
        ));
    }
    Ok(())
}

#[tauri::command]
async fn check_system_disk_preformat(path: String) -> Result<vm::SystemDiskPreformatCheck, String> {
    run_blocking("System disk preformat check", move || {
        Ok(vm::check_system_disk_preformat(&path))
    })
    .await
}

fn build_system_import_preflight_command(
    sheep: &str,
    emulator: &str,
    source: &str,
    env_vars: &HashMap<String, String>,
) -> Result<Command, String> {
    // The original is input to a copy, never a launch backend. There is deliberately
    // no action parameter: this source role must not create a boot command.
    let mut command = build_native_newworld_command(
        "preflight", sheep, emulator, None, None, None, None, None, Some(env_vars),
    )?;
    command.args(["--import-source", source]);
    Ok(command)
}

fn run_system_import_preflight(source: &str, env_vars: &HashMap<String, String>) -> Result<(), String> {
    let sheep = find_sheep_cli().ok_or("SheepStation launcher runtime not found")?;
    let emulator = find_emulator_binary()?;
    let mut command = build_system_import_preflight_command(
        &sheep,
        &emulator,
        source,
        env_vars,
    )?;
    let check = command
        .output()
        .map_err(|e| format!("Failed to run native NewWorld preflight: {}", e))?;
    if !check.status.success() {
        let detail = format!(
            "{}{}",
            String::from_utf8_lossy(&check.stdout),
            String::from_utf8_lossy(&check.stderr)
        ).trim().to_string();
        // #58: sheep can refuse an import source with a stale generated driver; say so in app
        // words instead of relaying the CLI prose.
        return Err(match parse_stale_driver_refusal(&detail) {
            Some(refusal) => stale_driver_gui_message(&refusal),
            None => detail,
        });
    }
    Ok(())
}

fn preflight_newworld_system_disk_sync(
    path: &str,
    rom_override: Option<&str>,
) -> Result<vm::ImportPlan, String> {
    let binding = match rom_override.filter(|p| !p.is_empty()) {
        Some(rom) => resolve_rom_file(rom)?,
        None => resolve_media_rom(path)?,
    };
    run_system_import_preflight(path, &media_rom_env(&binding)?)?;
    vm::import_plan(path)
}

#[tauri::command]
async fn preflight_newworld_system_disk(
    path: String,
    rom_override: Option<String>,
) -> Result<vm::ImportPlan, String> {
    run_blocking("System disk preflight", move || {
        preflight_newworld_system_disk_sync(&path, rom_override.as_deref())
    })
    .await
}

fn optical_rpc_status(response: &str) -> Result<(), String> {
    let value: serde_json::Value = serde_json::from_str(response)
        .map_err(|e| format!("Emulator returned invalid optical status: {}", e))?;
    if value.get("ok").and_then(|v| v.as_bool()) == Some(true) {
        Ok(())
    } else {
        Err(value
            .get("error")
            .and_then(|v| v.as_str())
            .unwrap_or("The emulator refused the optical-media change")
            .to_string())
    }
}

#[derive(serde::Serialize, serde::Deserialize)]
struct StagedMedia {
    path: String,
    volume: String,
    cached: bool,
    kind: String,
    /// What `sheep stage` had to shorten to fit HFS's 31-character filenames.
    ///
    /// The Library path shortens instead of offering (the user did not author the
    /// names inside a downloaded archive and cannot reach into it to change them),
    /// so this is how the shortening reaches them at all -- the frontend says it
    /// after the Get, including the caveat that a classic application finds its
    /// files by name and may not survive one being renamed.
    ///
    /// `#[serde(default)]` so an older `sheep` beside a newer app still parses:
    /// nothing renamed is the honest reading of a producer that cannot report it,
    /// and it is not worth failing an otherwise complete stage over.
    #[serde(default)]
    renamed: Vec<volumes::NameChange>,
}

/// Run a `sheep ... --json` subcommand and parse the result as `T`.
///
/// This is the one place that finds the `sheep` CLI, runs it, and parses its JSON
/// stdout -- three call sites (`stage_software`, `list_catalog`,
/// `resolve_catalog_entry`) used to each carry their own copy of this block, along
/// with their own copy of the "SheepStation launcher runtime not found" error message.
/// The parse is deliberately tolerant: it takes the last non-empty stdout line
/// rather than the whole buffer, so a producer that still emits incidental
/// human-readable progress ahead of its JSON line (today none do, on purpose --
/// `sheep stage --json` routes its progress to stderr precisely so this doesn't
/// happen -- but a future subcommand might slip) fails softly instead of every
/// caller re-inventing its own tolerance, or worse, none.
/// Parse `stdout` as `T`, taking its last non-empty line rather than the whole
/// buffer -- split out from `run_sheep_json` so the tolerant-parse behavior can be
/// unit tested against a fixture without spawning the real `sheep` CLI.
fn parse_last_json_line<T: serde::de::DeserializeOwned>(
    stdout: &str,
    command_desc: &str,
) -> Result<T, String> {
    let last_line = stdout
        .lines()
        .rev()
        .find(|line| !line.trim().is_empty())
        .ok_or_else(|| format!("{command_desc} produced no output"))?;
    serde_json::from_str(last_line)
        .map_err(|e| format!("could not read {command_desc} output: {e}"))
}

fn run_sheep_json<T: serde::de::DeserializeOwned>(args: &[&str]) -> Result<T, String> {
    let sheep = find_sheep_cli().ok_or(
        "SheepStation launcher runtime not found. Reinstall SheepStation or run it from a SheepStation checkout."
            .to_string(),
    )?;
    let command_desc = format!("sheep {}", args.join(" "));
    let output = std::process::Command::new(&sheep)
        .args(args)
        .output()
        .map_err(|e| format!("could not run {command_desc}: {e}"))?;
    if !output.status.success() {
        return Err(String::from_utf8_lossy(&output.stderr).trim().to_string());
    }
    let stdout = String::from_utf8_lossy(&output.stdout);
    parse_last_json_line(&stdout, &command_desc)
}

#[derive(Default, Clone)]
struct StageOperations(Arc<Mutex<HashMap<String, StageOperation>>>);

struct StageOperation {
    pgid: Option<i32>,
    cancelled: bool,
    next_child_allowed: bool,
}

fn begin_stage_operation(operations: &StageOperations, operation_id: &str) -> Result<(), String> {
    if operation_id.is_empty() {
        return Err("software operation id is empty".to_string());
    }
    let mut active = operations.0.lock().map_err(|e| e.to_string())?;
    if active.contains_key(operation_id) {
        return Err("software operation id is already active".to_string());
    }
    // The lease outlives either child. In particular, the cancelled tombstone remains while the
    // frontend crosses fetch -> prepare, so a click in that gap cannot be mistaken for "not found"
    // and then allow preparation to start behind a disabled Cancelling overlay.
    active.insert(operation_id.to_string(), StageOperation {
        pgid: None, cancelled: false, next_child_allowed: true,
    });
    Ok(())
}

fn finish_stage_operation(operations: &StageOperations, operation_id: &str) -> Result<(), String> {
    let mut active = operations.0.lock().map_err(|e| e.to_string())?;
    match active.get(operation_id) {
        Some(StageOperation { pgid: Some(_), .. }) => {
            return Err("cannot finish a software operation while its child is active".to_string());
        }
        Some(_) => {}
        None => return Err("software operation id is not active".to_string()),
    }
    active.remove(operation_id);
    Ok(())
}

fn claim_stage_child(operations: &StageOperations, operation_id: &str, pgid: i32) -> Result<bool, String> {
    let mut active = operations.0.lock().map_err(|e| e.to_string())?;
    let operation = active.get_mut(operation_id)
        .ok_or("software operation id is not active")?;
    if operation.cancelled { return Ok(false); }
    if !operation.next_child_allowed {
        return Err("software operation no longer accepts a staging child".to_string());
    }
    if operation.pgid.is_some() {
        return Err("software operation already owns a child".to_string());
    }
    operation.pgid = Some(pgid);
    Ok(true)
}

fn close_stage_cancellation(operations: &StageOperations, operation_id: &str) -> Result<bool, String> {
    let mut active = operations.0.lock().map_err(|e| e.to_string())?;
    let operation = active.get_mut(operation_id)
        .ok_or("software operation id is not active")?;
    if operation.pgid.is_some() {
        return Err("cannot close software cancellation while its child is active".to_string());
    }
    // This is the atomic prepare-complete boundary. If Cancel won the lock, the caller must not
    // begin attachment; otherwise no future child exists and pgid=None must mean non-cancellable.
    // Keeping those meanings explicit prevents reporting accepted while a copy/insert continues.
    if operation.cancelled { return Ok(false); }
    operation.next_child_allowed = false;
    Ok(true)
}

fn release_stage_child(operations: &StageOperations, operation_id: &str, pgid: i32) -> Result<(), String> {
    let mut active = operations.0.lock().map_err(|e| e.to_string())?;
    let operation = active.get_mut(operation_id)
        .ok_or("software operation ownership disappeared before child completion")?;
    if operation.pgid != Some(pgid) {
        return Err("software operation child ownership changed before reap".to_string());
    }
    operation.pgid = None;
    Ok(())
}

fn request_stage_cancellation<F>(
    operations: &StageOperations,
    operation_id: &str,
    signal_group: F,
) -> Result<bool, String>
where
    F: FnOnce(i32) -> Result<(), String>,
{
    let mut active = operations.0.lock().map_err(|e| e.to_string())?;
    let Some(operation) = active.get_mut(operation_id) else { return Ok(false) };
    match operation.pgid {
        Some(pgid) => signal_group(pgid).map(|()| {
            operation.cancelled = true;
            true
        }),
        // Accepted only while another staging child can still be claimed. After preparation the
        // remaining attachment/insertion has no cancellation owner, so it must return false.
        None if operation.next_child_allowed => {
            operation.cancelled = true;
            Ok(true)
        }
        None => Ok(false),
    }
}

#[tauri::command]
fn begin_software_operation(operation_id: String, operations: State<StageOperations>) -> Result<(), String> {
    begin_stage_operation(&operations, &operation_id)
}

#[tauri::command]
fn finish_software_operation(operation_id: String, operations: State<StageOperations>) -> Result<(), String> {
    finish_stage_operation(&operations, &operation_id)
}

#[tauri::command]
fn close_software_cancellation(operation_id: String, operations: State<StageOperations>) -> Result<bool, String> {
    close_stage_cancellation(&operations, &operation_id)
}

#[derive(Clone, serde::Serialize, serde::Deserialize, Debug, PartialEq)]
#[serde(rename_all = "camelCase")]
struct StageProgress {
    version: u8,
    phase: String,
    completed: Option<u64>,
    total: Option<u64>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    item: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    item_index: Option<u64>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    item_total: Option<u64>,
}

fn parse_stage_progress(line: &str) -> Option<StageProgress> {
    let json = line.strip_prefix("SHEEP_PROGRESS ")?;
    let mut progress: StageProgress = serde_json::from_str(json).ok()?;
    // Unknown versions and impossible counters fail closed as indeterminate.
    // Passing them through would let a malformed producer manufacture >100% UI.
    if progress.version != 1 || progress.total == Some(0)
        || matches!((progress.completed, progress.total), (Some(done), Some(total)) if done > total)
    {
        return None;
    }
    if progress.item.as_deref().map(str::trim).is_some_and(str::is_empty) {
        progress.item = None;
    }
    let valid_item_bounds = match (progress.item_index, progress.item_total) {
        (None, None) => true,
        (Some(index), Some(total)) => index >= 1 && total >= 1 && index <= total,
        _ => false,
    };
    if !valid_item_bounds {
        progress.item_index = None;
        progress.item_total = None;
    }
    Some(progress)
}

fn run_sheep_operation<T: serde::de::DeserializeOwned>(
    window: tauri::WebviewWindow,
    operations: StageOperations,
    operation_id: String,
    args: Vec<String>,
) -> Result<T, String> {
    use std::os::unix::process::CommandExt;

    let sheep = find_sheep_cli().ok_or(
        "SheepStation launcher runtime not found. Reinstall SheepStation or run it from a SheepStation checkout."
            .to_string(),
    )?;
    let command_desc = format!("sheep {}", args.join(" "));
    let mut command = Command::new(&sheep);
    command.args(&args).stdout(Stdio::piped()).stderr(Stdio::piped());
    // The operation owns a fresh process group. Cancelling that exact group reaches
    // sheep and an active unar or native-hfsplus child without touching another stage or Mac.
    command.process_group(0);
    let mut child = command.spawn().map_err(|e| format!("could not run {command_desc}: {e}"))?;
    let pgid = child.id() as i32;
    match claim_stage_child(&operations, &operation_id, pgid) {
        Ok(true) => {}
        Ok(false) => {
            unsafe { libc::kill(-pgid, libc::SIGTERM); }
            let _ = child.wait();
            return Err("__SHEEP_CANCELLED__".to_string());
        }
        Err(error) => {
            unsafe { libc::kill(-pgid, libc::SIGTERM); }
            let _ = child.wait();
            return Err(error);
        }
    }

    let stdout = child.stdout.take().ok_or("could not capture sheep stdout")?;
    let stderr = child.stderr.take().ok_or("could not capture sheep stderr")?;
    let event_id = operation_id.clone();
    let event_window = window.clone();
    let stderr_reader = std::thread::spawn(move || {
        let mut human = Vec::new();
        for line in BufReader::new(stderr).lines().map_while(Result::ok) {
            if let Some(progress) = parse_stage_progress(&line) {
                let event_name = format!("software-progress-{event_id}");
                let _ = event_window.emit_to(event_window.label(),
                    &event_name, progress);
            } else {
                human.push(line);
            }
        }
        human.join("\n")
    });
    let stdout_reader = std::thread::spawn(move || {
        let mut text = String::new();
        let _ = BufReader::new(stdout).read_to_string(&mut text);
        text
    });
    let status = child.wait().map_err(|e| format!("could not reap {command_desc}: {e}"))?;
    // Stop publishing the PGID immediately after reap. Reader joins and JSON parsing can take
    // place during a cancellation click; retaining a dead PGID there could target a later group
    // that reused the number even though this operation no longer owns a process.
    release_stage_child(&operations, &operation_id, pgid)?;
    let stderr = stderr_reader.join().unwrap_or_else(|_| "could not read sheep stderr".into());
    let stdout = stdout_reader.join().unwrap_or_default();
    let cancelled = operations.0.lock().map_err(|e| e.to_string())?
        .get(&operation_id)
        .ok_or("software operation ownership disappeared before result parsing")?
        .cancelled;
    if cancelled {
        return Err("__SHEEP_CANCELLED__".to_string());
    }
    if !status.success() {
        return Err(stderr.trim().to_string());
    }
    parse_last_json_line(&stdout, &command_desc)
}

/// Run a cancellable `sheep` staging/fetch subprocess on Tokio's blocking pool so the
/// Tauri/AppKit main thread never blocks (blocking on the main thread freezes WKWebView
/// painting, triggers the macOS beachball, and starves `cancel_software_operation`).
async fn run_sheep_operation_async<T: serde::de::DeserializeOwned + Send + 'static>(
    window: tauri::WebviewWindow,
    operations: StageOperations,
    operation_id: String,
    args: Vec<String>,
) -> Result<T, String> {
    tauri::async_runtime::spawn_blocking(move || {
        run_sheep_operation(window, operations, operation_id, args)
    })
    .await
    .map_err(|e| format!("software operation worker failed: {e}"))?
}

#[tauri::command]
fn cancel_software_operation(operation_id: String, operations: State<StageOperations>) -> Result<bool, String> {
    #[cfg(feature = "ui-test")]
    match operation_id.as_str() {
        "ui-false" => return Ok(false),
        "ui-error" => return Err("injected cancellation refusal".to_string()),
        _ => {}
    }
    request_stage_cancellation(&operations, &operation_id, |pgid| {
        // Negative pid targets only this operation-owned process group. The command thread
        // remains the sole waiter, guaranteeing exactly one reap.
        let result = unsafe { libc::kill(-pgid, libc::SIGTERM) };
        if result == 0 || std::io::Error::last_os_error().raw_os_error() == Some(libc::ESRCH) {
            Ok(())
        } else {
            Err(format!("could not cancel software operation: {}", std::io::Error::last_os_error()))
        }
    })
}

#[tauri::command]
async fn stage_software(window: tauri::WebviewWindow, operations: State<'_, StageOperations>,
                        operation_id: String, path: String, volume_name: Option<String>,
                        allow_file: Option<bool>) -> Result<StagedMedia, String> {
    // `volume_name`, when given, is forwarded as `sheep stage --volume-name` so the disc
    // that lands on the guest's desktop is stamped with the same name the app displays
    // (the catalogue entry's title, or the dropped/picked file's name) instead of always
    // falling back to the content-hash cache filename -- see shared/disc-titles.ts on the
    // JS side, which is the single place that decides what name a title resolves to.
    let args = stage_software_args(path, volume_name, allow_file == Some(true), &staged_cache_dir());
    run_sheep_operation_async(window, operations.inner().clone(), operation_id, args).await
}

/// `sheep stage` arguments. `allow_file` adds `--allow-file`, which only the Machine-window drop
/// fallback asks for (a Mac with no writable volume to copy onto): every other caller keeps
/// `sheep stage`'s refusal of a lone ordinary file, so a Library drop or catalogue download of
/// an unrecognised file is still reported rather than silently wrapped.
///
/// #3712: always name the cache this app reports and clears
/// (`staged_cache_dir()`). For a normal launch that is exactly `sheep`'s own default,
/// `~/Library/Application Support/SheepStation/staged`, so nothing changes for users. Under the
/// `--ui-acceptance --library` override it follows the isolated library, so a UI-test Insert no
/// longer leaves a 600 MB staged ISO in the maintainer's real Application Support folder.
fn stage_software_args(path: String, volume_name: Option<String>, allow_file: bool,
                       cache_dir: &Path) -> Vec<String> {
    let mut args = vec!["stage".into(), path, "--json".into(), "--progress-json".into(),
                        "--cache-dir".into(), cache_dir.to_string_lossy().into_owned()];
    if allow_file { args.push("--allow-file".into()); }
    if let Some(name) = volume_name { args.extend(["--volume-name".into(), name]); }
    args
}

/// `sheep catalog resolve` arguments; same cache rule as `stage_software_args` (#3712).
fn catalog_resolve_args(id: String, cache_dir: &Path) -> Vec<String> {
    vec!["catalog".into(), "resolve".into(), id, "--json".into(), "--progress-json".into(),
         "--cache-dir".into(), cache_dir.to_string_lossy().into_owned()]
}

/// `sheep classic-software stage` arguments; same cache rule as `stage_software_args` (#3712).
/// Passing the verified Guest Tools template lets `sheep` copy the Classic Mac OS installer
/// directly onto the staged disc; omitting it in a dev checkout lets `sheep` fall back to
/// auto-discovering `GetClassicSoftware.bin`.
fn classic_software_stage_args(
    ids: Vec<String>,
    cache_dir: &Path,
    template: Option<&Path>,
) -> Vec<String> {
    let mut args = vec!["classic-software".into(), "stage".into()];
    if !ids.is_empty() {
        args.push("--ids".into());
        args.extend(ids);
    }
    args.extend([
        "--cache-dir".into(),
        cache_dir.to_string_lossy().into_owned(),
    ]);
    if let Some(template_path) = template {
        args.extend([
            "--guest-tools-template".into(),
            template_path.to_string_lossy().into_owned(),
        ]);
    }
    args.extend([
        "--volume-name".into(),
        "Classic Software".into(),
        "--json".into(),
        "--progress-json".into(),
    ]);
    args
}

fn validate_classic_software_ids(ids: &[String]) -> Result<(), String> {
    if ids.is_empty() || ids.iter().any(|id| id.trim().is_empty()) {
        return Err("Choose at least one Classic Software item to prepare.".into());
    }
    Ok(())
}

#[derive(serde::Serialize, serde::Deserialize)]
struct ClassicSoftwareEntry {
    id: String,
    title: String,
    kind: String,
    credit: String,
    description: String,
    default_selected: bool,
    license: String,
    size_bytes: Option<u64>,
    source: String,
    url: String,
    selectable: bool,
}

#[derive(serde::Serialize, serde::Deserialize)]
struct CatalogEntry {
    id: String,
    title: String,
    source: String,
    url: String,
    notes: String,
}

#[derive(serde::Serialize, serde::Deserialize)]
#[serde(tag = "kind", rename_all = "lowercase")]
enum CatalogResolution {
    Fetched { path: String, cached: bool },
    Linkout { url: String, reason: String },
}

#[tauri::command]
async fn list_catalog() -> Result<Vec<CatalogEntry>, String> {
    tauri::async_runtime::spawn_blocking(|| run_sheep_json(&["catalog", "list", "--json"]))
        .await
        .map_err(|e| format!("could not list catalog: {e}"))?
}

#[tauri::command]
async fn list_classic_software() -> Result<Vec<ClassicSoftwareEntry>, String> {
    tauri::async_runtime::spawn_blocking(|| run_sheep_json(&["classic-software", "list", "--json"]))
        .await
        .map_err(|e| format!("could not list classic software: {e}"))?
}

#[tauri::command]
async fn stage_classic_software(
    window: tauri::WebviewWindow,
    operations: State<'_, StageOperations>,
    operation_id: String,
    ids: Vec<String>,
) -> Result<StagedMedia, String> {
    validate_classic_software_ids(&ids)?;
    let ops = operations.inner().clone();
    let cache_dir = staged_cache_dir();
    tauri::async_runtime::spawn_blocking(move || {
        // Fail closed if a Guest Tools bundle is present but corrupted or tampered; only proceed
        // without a template when no bundle directory exists at all (`Ok(None)`).
        let template = guest_tools::locate_template_image()?;
        let args = classic_software_stage_args(ids, &cache_dir, template.as_deref());
        run_sheep_operation(window, ops, operation_id, args)
    })
    .await
    .map_err(|e| format!("could not stage classic software: {e}"))?
}

/// #2207: the host-wide board of emulator runs (`sheep runs --json`, schema sheep-runs/1),
/// for the developer-only Runs window. Passed through as JSON rather than re-modelled here,
/// so the app shows exactly the rows and the $AF0 wording the terminal board does -- one
/// interpretation, owned by sheeplib/runs.py.
///
/// Developer tools only, enforced here and not just by hiding the button: the board lists
/// every agent's processes, command lines and paths on this host. Async + spawn_blocking
/// because a sync command runs on the main thread, and the window polls every few seconds.
#[tauri::command]
async fn list_host_runs() -> Result<serde_json::Value, String> {
    if !get_developer_tools() {
        return Err("The Runs window needs Expert mode (App Settings).".to_string());
    }
    tauri::async_runtime::spawn_blocking(|| run_sheep_json::<serde_json::Value>(&["runs", "--json"]))
        .await
        .map_err(|e| format!("could not list runs: {e}"))?
}

#[tauri::command]
async fn resolve_catalog_entry(window: tauri::WebviewWindow, operations: State<'_, StageOperations>,
                               operation_id: String, id: String) -> Result<CatalogResolution, String> {
    let args = catalog_resolve_args(id, &staged_cache_dir());
    run_sheep_operation_async(window, operations.inner().clone(), operation_id, args).await
}

fn insert_runtime_optical_for_state(
    id: &str,
    path: &str,
    state: &AppState,
) -> Result<VmProfile, String> {
    if let Some(profile) = with_checked_rpc_context(
        state,
        id,
        |current| {
            if current.unclassic_disk_attached {
                return Err(UNCLASSIC_OPTICAL_SLOT_BUSY.to_string());
            }
            Ok(current.rom_selection.clone())
        },
        |client, rom_selection| {
            insert_runtime_optical_impl(id, path, Some(client), rom_selection.as_ref(), None)
        },
    )? {
        return Ok(profile);
    }
    with_stopped_vm_op(
        state,
        id,
        "That Mac started while inserting the disc. Try inserting the disc again.",
        "Wait for startup to finish before inserting this disc.",
        "Wait for the current disk operation on this Mac to finish before inserting this disc.",
        |vm_id| insert_runtime_optical_impl(vm_id, path, None, None, None),
    )
}

#[tauri::command]
async fn insert_runtime_optical(
    id: String,
    path: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<VmProfile, String> {
    let _ = &state;
    run_blocking_state(app, "Insert optical disc", move |s| {
        insert_runtime_optical_for_state(&id, &path, s)
    })
    .await
}

// Finder can report READY while it is still loading the desktop. An optical
// change raises an interrupt on the system disk's ATA channel. Use the existing
// image preflight as an observation window, without sleeping or queuing a swap.
// Quiet counters reduce exposure to startup I/O, but cannot prove the controller
// is idle or that Finder mounted or released a disc.
fn optical_system_reads(stats: &str) -> Result<u64, String> {
    if !stats.split_ascii_whitespace().any(|field| field == "ready=true") {
        return Err("Wait for the Finder desktop to finish loading, then insert the disc again.".into());
    }
    stats.split_ascii_whitespace()
        .find_map(|field| field.strip_prefix("system_reads="))
        .and_then(|value| value.parse().ok())
        .ok_or_else(|| "Could not check system disk activity. Try inserting the disc again.".into())
}

#[derive(Clone, Copy)]
enum OpticalGuard<'a> {
    Startup(&'a AtomicU64, u64),
    Private(&'a dyn Fn() -> Result<(), String>),
}

// A confirmed first start has no user waiting to click Retry. Recheck only
// advancing reads, inside the original command's tray reservation. Never retry
// the insert RPC (even a lost reply may mean the guest has received the disc).
// Limit work under the running-map lock to two extra preflights and stop
// scheduling them after two seconds. A same-process Restart can change the
// atomic run id even while this command owns the map.
fn live_optical_preflight(
    guard: Option<OpticalGuard<'_>>,
    mut reads: impl FnMut() -> Result<u64, String>,
    mut validate: impl FnMut() -> Result<(), String>,
) -> Result<(), String> {
    let started = std::time::Instant::now();
    let mut before = reads()?;
    for attempt in 0..3 {
        validate()?;
        let after = reads()?;
        if let Some(OpticalGuard::Startup(current, expected)) = guard {
            if current.load(Ordering::Acquire) != expected || started.elapsed().as_secs() >= 2 {
                return Err("Setup changed or timed out. Use Insert Guest Tools in the optical drive menu.".into());
            }
        }
        if after == before {
            // A restart can leave both samples equal. Recheck the live grant
            // after the last blocking call, without retrying private requests.
            if let Some(OpticalGuard::Private(authorize)) = guard {
                authorize()?;
            }
            return Ok(());
        }
        if !matches!(guard, Some(OpticalGuard::Startup(..))) || after < before || attempt == 2 {
            break;
        }
        before = after;
    }
    Err("Mac OS is reading the system disk. Wait for disk activity to stop, then insert the disc again.".into())
}

fn insert_runtime_optical_impl(
    id: &str,
    path: &str,
    mut rpc: Option<&mut rpc_client::RpcClient>,
    live_rom: Option<&vm::MediaRom>,
    guard: Option<OpticalGuard<'_>>,
) -> Result<VmProfile, String> {
    let profile = vm::get_profile(&id)?;
    if let Some(reason) = profile.optical_device_topology_reason() {
        return Err(reason);
    }
    if !profile.is_installed_newworld() {
        return Err(
            "Insert Disc is available after the managed NewWorld system has been verified"
                .to_string(),
        );
    }
    // Native and combined topologies share the packet drive, but their device-0 ownership is
    // deliberately different. Validate against the existing backing image without migrating or
    // rewriting it: changing that identity would invalidate the combined partition-role record.
    let system = if profile.is_native_separate_newworld() {
        profile.system_disk.as_deref()
    } else {
        profile.disk_paths.first().map(String::as_str)
    }
    .ok_or("This Mac has no managed system disk")?;
    if profile.exchange_disk.is_some() {
        return Err(
            // Reported live as raw text: it named three implementation concepts and called
            // the disk "Exchange Disk" while the window beside it called the same disk
            // "Removable Disk". Wording matches src/shared/refusals.ts, so the status bar,
            // the Optical Drive menu and this error all say one sentence.
            "The removable disk is in the drive. Disconnect it while this Mac is stopped, and you \
             can put a disc in instead."
                .to_string(),
        );
    }
    // Inserting a data CD does not change the boot ROM. A live guest may be writing
    // its system disk, so preflight must use its launch-bound immutable cache entry.
    // Never rediscover a ROM from a live writable volume or from the inserted CD.
    let binding = match live_rom {
        Some(binding) => resolve_rom_file(&binding.path)?,
        None if rpc.is_some() => return Err("Live optical preflight requires this run's ROM selection.".into()),
        None => resolve_profile_rom(&profile, None)?,
    };
    let selected_rom = media_rom_env(&binding)?;
    let validate = || run_disc_insert_preflight(path, system, &selected_rom)
        .map_err(|detail| format!("Optical image is unavailable or incompatible:\n{}", detail));
    if let Some(client) = rpc.as_deref_mut() {
        live_optical_preflight(guard, || {
            optical_system_reads(&client.invoke_get_string(rpc_client::METHOD_GET_STATS)?)
        }, validate)?;
        let response = client.invoke_string(rpc_client::METHOD_OPTICAL_INSERT, &path)?;
        optical_rpc_status(&response)?;
    } else {
        validate()?;
    }
    match vm::set_runtime_optical_media(&id, Some(path.to_string())) {
        Ok(updated) => Ok(updated),
        Err(error) if rpc.is_some() => {
            let rollback = rollback_runtime_optical_guest(
                rpc.as_deref_mut().unwrap(),
                profile.runtime_optical_media.as_deref(),
            );
            Err(format!(
                "Could not save the inserted-disc state: {}. {}",
                error,
                rollback.unwrap_or_else(|detail| format!(
                    "Live-drive rollback also failed: {}",
                    detail
                ))
            ))
        }
        Err(error) => Err(error),
    }
}

// ------------------------------------------------------------------ Guest Tools (#3757)

/// Refusals for "Insert Guest Tools", worded for the user. src/shared/guest-tools.ts says the
/// same sentences before the click; these are the backend's own check, so a stale UI cannot
/// insert into a stopped Mac or over a disc.
const GUEST_TOOLS_NOT_RUNNING: &str =
    "Start this Mac first. Guest Tools goes in while Mac OS is running.";
const GUEST_TOOLS_TRAY_FULL: &str = "Eject the current disc first.";
const UNCLASSIC_OPTICAL_SLOT_BUSY: &str =
    "The UnClassic volume is using the second disk slot for this run. Shut down this Mac and \
     insert the disc while stopped so it uses that slot on the next start (shortcuts copied onto \
     your Mac startup disk still launch UnClassic).";
const UNCLASSIC_GUEST_TOOLS_SLOT_BUSY: &str =
    "The UnClassic volume is using the second disk slot for this run. Shut down this Mac, \
     temporarily turn off UnClassic in Mac Settings → UnClassic, start this Mac to insert Guest \
     Tools, then turn UnClassic back on (your Linux apps and files are kept).";
const UNCLASSIC_GUEST_SERVICES_SLOT_BUSY: &str =
    "The UnClassic volume is using the second disk slot for this run. Shut down this Mac, \
     temporarily turn off UnClassic in Mac Settings → UnClassic, start this Mac to insert this \
     disc, then turn UnClassic back on (your Linux apps and files are kept).";

fn guest_depot_insert_refusal(
    inserting: bool,
    unclassic_disk_attached: bool,
) -> Option<&'static str> {
    (inserting && unclassic_disk_attached).then_some(UNCLASSIC_GUEST_SERVICES_SLOT_BUSY)
}

/// Why Guest Tools cannot go in now, or None. Deliberately bounded: it never ejects anything and
/// never attaches the disc for the next start. A disc present at startup makes the ROM try to
/// boot it (docs/dev/SHEEPSSL-BRIDGE-SPIKE.md, "How the app should attach it"), so the only path
/// is the running Mac's optical-insert RPC.
fn guest_tools_insert_refusal_for_run(
    running: bool,
    unclassic_disk_attached: bool,
    profile: &vm::VmProfile,
) -> Option<String> {
    if !running {
        return Some(GUEST_TOOLS_NOT_RUNNING.into());
    }
    if profile.runtime_optical_media.is_some() {
        return Some(GUEST_TOOLS_TRAY_FULL.into());
    }
    if profile.exchange_disk.is_some() {
        return Some(
            "The removable disk is in the drive. Disconnect it while this Mac is stopped, and you \
             can put a disc in instead."
                .into(),
        );
    }
    if unclassic_disk_attached {
        return Some(UNCLASSIC_GUEST_TOOLS_SLOT_BUSY.into());
    }
    None
}

fn guest_tools_insert_refusal(running: bool, profile: &vm::VmProfile) -> Option<String> {
    guest_tools_insert_refusal_for_run(running, false, profile)
}

/// Guest Tools discs live beside the staged-software cache, under the same library root, so a
/// `--ui-acceptance --library` run keeps them out of the real Application Support folder.
fn guest_tools_disc_dir() -> std::path::PathBuf {
    vm::vm_library_path()
        .parent()
        .map(|parent| parent.join("guest-tools"))
        .unwrap_or_else(|| std::path::PathBuf::from("guest-tools"))
}

/// Whether `path` is one of this app's Guest Tools discs (see `spawn_vm`).
fn is_guest_tools_disc(path: &Path) -> bool {
    guest_tools::is_guest_tools_disc_in(path, &guest_tools_disc_dir())
}

fn load_guest_tools_bundle() -> Result<guest_tools::Bundle, String> {
    let dir = guest_tools::locate_bundle_dir()
        .ok_or("This SheepStation build does not include the Guest Tools disc.")?;
    guest_tools::Bundle::load(&dir)
}

/// The per-Mac facts the components' applicability checks read. SheepSSL counts as on only
/// where the engine would run it: Internet (NAT), an engine carrying the SheepSSL capability
/// marker, and either an explicit On pref or Automatic (`unset`/`auto`) when the engine carries
/// `NewSheep-Engine-SheepSSL-Auto/on`.
fn guest_tools_mac_facts_for(
    pf: &prefs::PrefsFile,
    support: engine_identity::SheepSslSupport,
) -> guest_tools::MacFacts {
    guest_tools_mac_facts_with_printer(pf, support, printer_engine_built())
}

fn guest_tools_mac_facts_with_printer(
    pf: &prefs::PrefsFile,
    support: engine_identity::SheepSslSupport,
    printer_built: bool,
) -> guest_tools::MacFacts {
    let network_ok = sheepssl_network_allowed(pf);
    let pref = pf.get(SHEEPSSL_PREF);
    guest_tools::MacFacts {
        sheepssl_on: guest_tools::sheepssl_effective(
            pref,
            network_ok,
            support.contract.is_some(),
            support.automatic_on,
        ),
        printer_on: printer::printer_effective(
            pf.get(printer::PRINTER_PREF),
            network_ok,
            printer_built,
        ),
        hosted_opengl_display: false,
    }
}

fn guest_tools_mac_facts(id: &str) -> guest_tools::MacFacts {
    let prefs_path = vm::vm_dir_for(id).join("prefs");
    let Ok(pf) = prefs::load_prefs(&prefs_path) else {
        return guest_tools::MacFacts::default();
    };
    guest_tools_mac_facts_for(&pf, sheepssl_engine_support())
}

fn guest_tools_status_for(id: &str, unclassic_disk_attached: bool) -> guest_tools::GuestToolsStatus {
    let bundle = load_guest_tools_bundle();
    let profile = vm::get_profile(id).ok();
    let seen = profile.as_ref().and_then(|p| p.guest_tools_seen.as_ref());
    let installed = profile.as_ref().and_then(|p| p.guest_tools_installed.as_ref());
    let holding_older = guest_tools::holding_older_disc(
        profile.as_ref().and_then(|p| p.runtime_optical_media.as_deref()),
        &guest_tools_disc_dir(),
        bundle.as_ref().ok(),
    );
    let mut facts = guest_tools_mac_facts(id);
    facts.hosted_opengl_display = profile
        .as_ref()
        .is_some_and(|p| require_hosted_opengl_profile(p).is_ok());
    let mut out = guest_tools::status(
        bundle.as_ref().map_err(String::clone),
        facts,
        seen,
        installed,
        holding_older,
    );
    out.unclassic_disk_attached = unclassic_disk_attached;
    out
}

#[tauri::command]
fn guest_tools_status(id: String, state: State<AppState>) -> guest_tools::GuestToolsStatus {
    let unclassic_disk_attached = state
        .running
        .lock()
        .ok()
        .and_then(|running| running.get(&id).map(|rv| rv.unclassic_disk_attached))
        .unwrap_or(false);
    guest_tools_status_for(&id, unclassic_disk_attached)
}

fn first_disc_allowed(profile: &VmProfile, expected: u64, current: u64) -> bool {
    expected == current && expected != 0
        && profile.is_native_separate_newworld() && profile.is_installed_newworld()
        && profile.system_disk_import.is_none() && !profile.guest_tools_prompt_dismissed
        && profile.guest_tools_seen.is_none() && profile.guest_tools_installed.is_none()
}

fn insert_guest_tools_for_state(
    id: &str,
    expected_run_id: Option<u64>,
    state: &AppState,
) -> Result<VmProfile, String> {
    // Snapshot running state briefly before reading profile JSON or building the Guest Tools ISO.
    let (is_running, unclassic_disk_attached, current_run_id) = {
        let running = state.running.lock().map_err(|e| e.to_string())?;
        match running.get(id) {
            Some(rv) => (
                true,
                rv.unclassic_disk_attached,
                Some(rv.run_id.load(Ordering::Acquire)),
            ),
            None => (false, false, None),
        }
    };
    let profile = vm::get_profile(id)?;
    if let Some(reason) =
        guest_tools_insert_refusal_for_run(is_running, unclassic_disk_attached, &profile)
    {
        return Err(reason);
    }
    // A one-time choice made at installer ejection must never follow a
    // different launch or displace media inserted during first boot.
    if let Some(expected) = expected_run_id {
        let run_id = current_run_id.ok_or(GUEST_TOOLS_NOT_RUNNING)?;
        if !first_disc_allowed(&profile, expected, run_id) {
            return Err("Setup changed. Use Insert Guest Tools in the optical drive menu.".into());
        }
    }
    let disc = prepare_guest_tools_disc(expected_run_id.is_some())?;
    with_checked_rpc_context(
        state,
        id,
        |current| {
            if current.unclassic_disk_attached {
                return Err(UNCLASSIC_GUEST_TOOLS_SLOT_BUSY.into());
            }
            if let Some(expected) = expected_run_id {
                if current.run_id.load(Ordering::Acquire) != expected {
                    return Err("Setup changed. Use Insert Guest Tools in the optical drive menu.".into());
                }
            }
            Ok((current.rom_selection.clone(), current.run_id.clone()))
        },
        |client, (rom_selection, run_id)| {
            let profile = vm::get_profile(id)?;
            if let Some(reason) = guest_tools_insert_refusal_for_run(true, false, &profile) {
                return Err(reason);
            }
            if let Some(expected) = expected_run_id {
                if !first_disc_allowed(&profile, expected, run_id.load(Ordering::Acquire)) {
                    return Err("Setup changed. Use Insert Guest Tools in the optical drive menu.".into());
                }
            }
            insert_runtime_optical_impl(
                id,
                &disc.path.to_string_lossy(),
                Some(client),
                rom_selection.as_ref(),
                expected_run_id.map(|run| OpticalGuard::Startup(run_id.as_ref(), run)),
            )?;
            vm::set_guest_tools_seen(id, guest_tools::SeenGuestTools::from_stamp(&disc.stamp))
        },
    )?
    .ok_or_else(|| GUEST_TOOLS_NOT_RUNNING.to_string())
}

/// Build (or reuse) this host's Guest Tools disc and put it in the running Mac's drive through
/// the same runtime optical-insert path the Software Library uses.
#[tauri::command]
async fn insert_guest_tools(
    id: String,
    expected_run_id: Option<u64>,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<VmProfile, String> {
    let _ = &state;
    run_blocking_state(app, "Insert Guest Tools", move |s| {
        insert_guest_tools_for_state(&id, expected_run_id, s)
    })
    .await
}

#[tauri::command]
fn set_guest_tools_prompt_dismissed(id: String, dismissed: bool) -> Result<VmProfile, String> {
    vm::set_guest_tools_prompt_dismissed(&id, dismissed)
}

/// Build or reuse this host's disc from the shipped bundle (shared by the command and the
/// `--acceptance insert-guest-tools` seam, so a live lane measures the same code).
fn prepare_guest_tools_disc(startup: bool) -> Result<guest_tools::EnsuredDisc, String> {
    let bundle = load_guest_tools_bundle()?;
    let inputs = guest_tools::HostInputs::read(guest_tools::sheepssl_state_dir().as_deref());
    let build = if startup && bundle.manifest.disc_version >= 9 {
        guest_tools::ensure_startup_disc
    } else {
        guest_tools::ensure_disc
    };
    build(&bundle, &guest_tools_disc_dir(), &inputs, &staged_images_in_use())
}

fn retire_startup_disc(app: &tauri::AppHandle, id: &str, run_id: u64) -> Result<(), String> {
    let Some(state) = app.try_state::<AppState>() else { return Ok(()); };
    let session_matches = {
        let running = state.running.lock().map_err(|e| e.to_string())?;
        running
            .get(id)
            .is_some_and(|current| current.run_id.load(Ordering::Acquire) == run_id)
    };
    if !session_matches {
        return Ok(());
    }
    let profile = vm::get_profile(id)?;
    if !profile.runtime_optical_media.as_deref().is_some_and(|path|
        guest_tools::is_startup_disc(Path::new(path), &guest_tools_disc_dir()))
    {
        return Ok(());
    }
    let retired = with_checked_rpc_context(
        &state,
        id,
        |current| Ok(current.run_id.load(Ordering::Acquire)),
        |client, actual_run_id| {
            if actual_run_id != run_id {
                return Ok(false);
            }
            let profile = vm::get_profile(id)?;
            if !profile.runtime_optical_media.as_deref().is_some_and(|path| {
                guest_tools::is_startup_disc(Path::new(path), &guest_tools_disc_dir())
            }) {
                return Ok(false);
            }
            eject_runtime_optical_impl(id, Some(client))?;
            Ok(true)
        },
    )?;
    if retired == Some(true) {
        let _ = app.emit("vm-updated", serde_json::json!({ "id": id }));
    }
    Ok(())
}

fn check_eject_selection(
    expected_path: &str,
    expected_run: Option<u64>,
    mounted_path: Option<&str>,
    current_run: Option<u64>,
) -> Result<(), String> {
    if mounted_path != Some(expected_path) || current_run != expected_run {
        return Err("The disc or Mac session changed. Check the drive before ejecting.".into());
    }
    Ok(())
}

fn eject_runtime_optical_for_state(
    id: &str,
    expected_path: Option<&str>,
    expected_run_id: Option<u64>,
    state: &AppState,
) -> Result<VmProfile, String> {
    // Manual selections carry the disc and launch shown before confirmation.
    // The guest's own ATAPI eject notification does not ask a question.
    if let Some(expected) = expected_path {
        let current = state
            .running
            .lock()
            .map_err(|e| e.to_string())?
            .get(id)
            .map(|vm| vm.run_id.load(Ordering::Acquire));
        let profile = vm::get_profile(id)?;
        check_eject_selection(expected, expected_run_id, profile.runtime_optical_media.as_deref(), current)?;
    }
    if let Some(profile) = with_checked_rpc_context(
        state,
        id,
        |current| {
            if expected_path.is_some()
                && Some(current.run_id.load(Ordering::Acquire)) != expected_run_id
            {
                return Err("The disc or Mac session changed. Check the drive before ejecting.".into());
            }
            Ok(())
        },
        |client, ()| eject_runtime_optical_impl(id, Some(client)),
    )? {
        return Ok(profile);
    }
    with_stopped_vm_op(
        state,
        id,
        "The disc or Mac session changed. Check the drive before ejecting.",
        "Wait for startup to finish before ejecting this disc.",
        "Wait for the current disk operation on this Mac to finish before ejecting this disc.",
        |vm_id| {
            if let Some(expected) = expected_path {
                let profile = vm::get_profile(vm_id)?;
                check_eject_selection(
                    expected,
                    expected_run_id,
                    profile.runtime_optical_media.as_deref(),
                    None,
                )?;
            }
            eject_runtime_optical_impl(vm_id, None)
        },
    )
}

#[tauri::command]
async fn eject_runtime_optical(
    id: String,
    expected_path: Option<String>,
    expected_run_id: Option<u64>,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<VmProfile, String> {
    let _ = &state;
    run_blocking_state(app, "Eject optical disc", move |s| {
        eject_runtime_optical_for_state(&id, expected_path.as_deref(), expected_run_id, s)
    })
    .await
}

fn rollback_runtime_optical_guest(
    client: &mut rpc_client::RpcClient,
    previous: Option<&str>,
) -> Result<String, String> {
    let response = match previous {
        Some(path) => client.invoke_string(rpc_client::METHOD_OPTICAL_INSERT, path)?,
        None => client.invoke_get_string(rpc_client::METHOD_OPTICAL_EJECT)?,
    };
    optical_rpc_status(&response)?;
    Ok("The live drive was restored to its previous state".to_string())
}

fn eject_runtime_optical_impl(
    id: &str,
    mut rpc: Option<&mut rpc_client::RpcClient>,
) -> Result<VmProfile, String> {
    let profile = vm::get_profile(&id)?;
    if profile.runtime_optical_media.is_none() {
        return Ok(profile);
    }
    if let Some(client) = rpc.as_deref_mut() {
        let response = client.invoke_get_string(rpc_client::METHOD_OPTICAL_EJECT)?;
        optical_rpc_status(&response)?;
    }
    match vm::set_runtime_optical_media(&id, None) {
        Ok(updated) => Ok(updated),
        Err(error) if rpc.is_some() => {
            let rollback = rollback_runtime_optical_guest(
                rpc.as_deref_mut().unwrap(),
                profile.runtime_optical_media.as_deref(),
            );
            Err(format!(
                "Could not save the ejected-disc state: {}. {}",
                error,
                rollback.unwrap_or_else(|detail| format!(
                    "Live-drive rollback also failed: {}",
                    detail
                ))
            ))
        }
        Err(error) => Err(error),
    }
}

// ------------------------------------------------------------------ writable volumes (#1012)

/// Read timeout for the four volume verbs that enter the guest.
///
/// Each blocks up to 15 s at the emulator's end waiting for the Process Manager idle seam
/// (the mechanism itself costs 24-67 ms there; the rest is slack for a busy guest), and
/// the emulator answers `timeout` itself when the seam does not run in time. So this must
/// OUTLAST that deadline -- cutting it shorter would abandon the reply mid-frame and turn
/// a clean `timeout` outcome into a desynchronised socket.
const VOLUME_RPC_TIMEOUT: std::time::Duration = std::time::Duration::from_secs(20);

/// Read timeout for `VOLUME_LIST`, which does NOT enter the guest.
///
/// It is a read of the emulator's own drive list plus a bounded VCB queue walk, so it
/// answers while the guest is busy and has no idle-seam deadline to wait out. This is the
/// call the Disks pane polls, so it gets a timeout proportionate to what it actually does.
const VOLUME_LIST_TIMEOUT: std::time::Duration = std::time::Duration::from_secs(5);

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
fn with_borrowed_rpc<T>(
    state: &AppState,
    id: &str,
    call: impl FnOnce(&mut rpc_client::RpcClient) -> Result<T, String>,
) -> Result<Option<T>, String> {
    with_checked_rpc(state, id, |_| Ok(()), call)
}

struct RpcBorrowGuard<'a> {
    state: &'a AppState,
    id: &'a str,
    owner: Arc<AtomicU64>,
    client: Option<rpc_client::RpcClient>,
    succeeded: bool,
}

impl Drop for RpcBorrowGuard<'_> {
    fn drop(&mut self) {
        if let Ok(mut running) = self.state.running.lock() {
            // A replacement process must never inherit the old connection.
            if let Some(vm) = running.get_mut(self.id).filter(|vm| Arc::ptr_eq(&vm.run_id, &self.owner)) {
                vm.rpc_borrowed = false;
                if self.succeeded {
                    vm.rpc = self.client.take();
                }
            }
        }
    }
}

fn with_checked_rpc<T>(
    state: &AppState,
    id: &str,
    check: impl FnOnce(&RunningVm) -> Result<(), String>,
    call: impl FnOnce(&mut rpc_client::RpcClient) -> Result<T, String>,
) -> Result<Option<T>, String> {
    with_checked_rpc_context(state, id, check, |client, ()| call(client))
}

fn with_checked_rpc_context<C, T>(
    state: &AppState,
    id: &str,
    check: impl FnOnce(&RunningVm) -> Result<C, String>,
    call: impl FnOnce(&mut rpc_client::RpcClient, C) -> Result<T, String>,
) -> Result<Option<T>, String> {
    let (client, owner, ctx) = {
        let mut running = state.running.lock().map_err(|e| e.to_string())?;
        let Some(current) = running.get(id) else { return Ok(None) };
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
    let result = call(borrow_guard.client.as_mut().expect("borrowed RPC client"), ctx);
    if result.is_ok() {
        borrow_guard.succeeded = true;
    }
    drop(borrow_guard);
    result.map(Some)
}

/// One writable volume as the UI sees it: the manifest's record joined to what the
/// running emulator reports about it. Facts only -- how a row reads, and what the host
/// may currently do with the disk, is derived in `src/shared/writable-volumes.ts`, which
/// can be unit tested without a VM.
#[derive(Debug, Clone, serde::Serialize)]
#[serde(rename_all = "camelCase")]
struct WritableVolumeView {
    path: String,
    kind: String,
    label: String,
    read_only: bool,
    attach_at_start: bool,
    handed_over: bool,
    handover_dir: Option<String>,
    retained_handover_dir: Option<String>,
    bytes: u64,
    /// True once the emulator has a drive for this image.
    present: bool,
    /// "mounted" / "not-mounted" / "cannot-measure", or "unknown" when the Mac is not
    /// running and nothing was measured at all. ATTACHING IS NOT MOUNTING: this is the
    /// guest's own answer, never an inference from a successful attach.
    mount_state: String,
    host_window: bool,
    drive: i32,
    volume_name: String,
    session_only: bool,
}

#[derive(Debug, Clone, serde::Serialize)]
#[serde(rename_all = "camelCase")]
struct WritableVolumesStatus {
    supported: bool,
    /// Why not, when `supported` is false. A sentence, ready to show.
    reason: Option<String>,
    running: bool,
    /// The emulator answered `VOLUME_LIST`. False means the Mac is not running, or its
    /// `.Disk` driver is not open yet -- not that anything failed.
    measured: bool,
    driver_open: bool,
    /// The unit the driver installed at. Reported for the Inspector only: measured -96
    /// on one profile and -95 on another, so NOTHING may key off it.
    refnum: i32,
    window_refusals: u64,
    /// This Mac was launched with its `.Disk` driver armed.
    ///
    /// A Mac that was already running when its first writable volume was created cannot
    /// take one: the driver is installed from the launch environment, so nothing can be
    /// attached until it restarts. Without this the pane would show a disk that simply
    /// never arrives, with no reason given anywhere.
    armed_at_launch: bool,
    has_work_disk: bool,
    /// The sizes the Work Disk prompt offers, so the UI and the validator that will
    /// refuse the answer cannot disagree about them.
    work_disk_default_mb: u64,
    work_disk_min_mb: u64,
    work_disk_max_mb: u64,
    volumes: Vec<WritableVolumeView>,
}

/// Ask the running emulator for its volume list, or `None` when the Mac is not running.
///
/// `VOLUME_LIST` does not enter the guest, so it still answers while the guest is busy.
fn live_volume_listing(
    state: &AppState,
    id: &str,
) -> Result<Option<volumes::VolumeListing>, String> {
    // An unavailable or borrowed socket is "not measured yet", not a failure, and the
    // caller says exactly that rather than claiming anything about the disks.
    let reply = match with_borrowed_rpc(state, id, |client| {
        client.with_read_timeout(VOLUME_LIST_TIMEOUT, |client| {
            client.invoke_get_string(rpc_client::METHOD_VOLUME_LIST)
        })
    }) {
        Ok(Some(reply)) => reply,
        Ok(None) | Err(_) => return Ok(None),
    };
    volumes::parse_listing(&reply).map(Some)
}

/// Run one volume verb against the running emulator.
///
/// Returns `None` when the Mac is not running: there is no guest to unmount, no window
/// to open, and nothing to refuse -- the caller decides what that means for its action.
fn volume_verb(
    state: &AppState,
    id: &str,
    method: i32,
    path: &str,
    read_only: Option<bool>,
) -> Result<Option<volumes::VolumeStatus>, String> {
    let reply = with_borrowed_rpc(state, id, |client| {
        client.with_read_timeout(VOLUME_RPC_TIMEOUT, |client| match read_only {
            Some(read_only) => {
                client.invoke_string_int32(method, path, if read_only { 1 } else { 0 })
            }
            None => client.invoke_string(method, path),
        })
    })?;
    match reply {
        Some(reply) => volumes::parse_status(&reply).map(Some),
        None => Ok(None),
    }
}

fn get_writable_volumes_for_state(
    id: &str,
    state: &AppState,
) -> Result<WritableVolumesStatus, String> {
    let profile = vm::get_profile(id)?;
    let reason = vm::writable_volumes_reason(&profile);
    let (running, armed_at_launch) = {
        let running = state.running.lock().map_err(|e| e.to_string())?;
        match running.get(id) {
            Some(vm) => (
                true,
                vm.env_vars.as_ref().is_some_and(|vars| {
                    // Either signal arms the driver: an image to present, or the explicit
                    // opt-in used when every volume was handed over at launch.
                    vars.contains_key("NS_M18_DISK_CLASSIC_IMAGE")
                        || vars
                            .get("NS_M18_DISK_CLASSIC")
                            .is_some_and(|value| value != "0")
                }),
            ),
            None => (false, false),
        }
    };
    let mut listing = if running {
        live_volume_listing(state, id).unwrap_or(None)
    } else {
        None
    };
    // Converge rather than run a fixed sequence. Only one volume rides in on the launch
    // env; the rest are presented here, once the emulator says its `.Disk` driver is
    // open, and this poll is what the Disks pane already runs. A volume that is refused
    // (Mac OS busy, driver not ready) is simply still missing at the next poll, so the
    // attempt repeats without anything having to remember where it got to. One per poll,
    // because each call can block on the guest's idle seam.
    if let Some(current) = listing.as_ref() {
        if current.driver_open {
            let vm_dir = vm::vm_dir_for(id);
            let mut attach_error: Option<String> = None;
            if route_pending_volume_poll(&vm_dir, &profile, current, |record| {
                attach_recorded_volume(state, id, record).map(|_| ()).map_err(|error| {
                    attach_error = Some(format!(
                        "[WARN] pending writable volume attach failed for {} ({}): {}",
                        id, record.path, error
                    ));
                    error
                })
            }) {
                listing = live_volume_listing(state, id).unwrap_or(listing);
            } else {
                let diag = attach_error.or_else(|| {
                    profile.writable_volumes.iter().find_map(|record| {
                        let installed = current.volumes.iter().any(|e| e.path == record.path && e.installed);
                        if !installed
                            && record.attach_at_start
                            && !record.session_only
                            && !record.is_handed_over()
                            && !volume_attachable_at_launch(&vm_dir, record)
                        {
                            Some(format!(
                                "[WARN] pending volume skipped for {} ({}): uncertain={} recovery={}",
                                id,
                                record.path,
                                record.host_ownership_uncertain,
                                volumes::has_native_recovery_state(&vm_dir, Path::new(&record.path)),
                            ))
                        } else {
                            None
                        }
                    })
                });
                if let Some(warning) = diag {
                    if let Ok(mut states) = state.inspector.lock() {
                        let entry = states.entry(id.into()).or_default();
                        if entry.signals.last().map(|s| s.payload.as_str()) != Some(warning.as_str()) {
                            eprintln!("{warning}");
                            entry.signals.push(VmSignal {
                                kind: "WARN".into(),
                                payload: warning,
                            });
                            if entry.signals.len() > 100 {
                                entry.signals.remove(0);
                            }
                        }
                    }
                }
            }
        }
    }
    let volumes: Vec<WritableVolumeView> = profile
        .writable_volumes
        .iter()
        .map(|record| {
            let live = listing.as_ref().and_then(|listing| {
                listing
                    .volumes
                    .iter()
                    .find(|entry| entry.path == record.path)
            });
            WritableVolumeView {
                path: record.path.clone(),
                kind: record.kind.clone(),
                label: record.label.clone(),
                read_only: record.read_only,
                attach_at_start: record.attach_at_start,
                handed_over: record.is_handed_over(),
                handover_dir: record.handover_dir.clone(),
                retained_handover_dir: record.retained_handover_dir.clone(),
                bytes: record.bytes,
                present: live.map(|entry| entry.installed).unwrap_or(false),
                mount_state: live
                    .map(|entry| entry.mount_state.clone())
                    .unwrap_or_else(|| "unknown".to_string()),
                host_window: live.map(|entry| entry.host_window).unwrap_or(false),
                drive: live.map(|entry| entry.drive).unwrap_or(0),
                volume_name: live
                    .map(|entry| entry.volume_name.clone())
                    .filter(|name| !name.is_empty())
                    .unwrap_or_else(|| record.label.clone()),
                session_only: record.session_only,
            }
        })
        .collect();
    Ok(WritableVolumesStatus {
        supported: reason.is_none(),
        reason,
        running,
        measured: listing.is_some(),
        driver_open: listing.as_ref().map(|l| l.driver_open).unwrap_or(false),
        refnum: listing.as_ref().map(|l| l.refnum).unwrap_or(0),
        window_refusals: listing.as_ref().map(|l| l.window_refusals).unwrap_or(0),
        armed_at_launch,
        has_work_disk: profile
            .writable_volumes
            .iter()
            .any(|volume| volume.kind == vm::WRITABLE_VOLUME_WORK_DISK),
        work_disk_default_mb: vm::WORK_DISK_DEFAULT_MB,
        work_disk_min_mb: vm::WORK_DISK_MIN_MB,
        work_disk_max_mb: vm::WORK_DISK_MAX_MB,
        volumes,
    })
}

#[tauri::command]
async fn get_writable_volumes(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<WritableVolumesStatus, String> {
    let _ = &state;
    run_blocking_state(app, "Writable volumes query", move |s| {
        get_writable_volumes_for_state(&id, s)
    })
    .await
}

fn vm_volume_op_mutex(id: &str) -> std::sync::Arc<Mutex<()>> {
    use std::sync::OnceLock;
    static OPS: OnceLock<Mutex<HashMap<std::path::PathBuf, Arc<Mutex<()>>>>> = OnceLock::new();
    let map = OPS.get_or_init(|| Mutex::new(HashMap::new()));
    let key = vm::vm_dir_for(id);
    let mut guard = map.lock().unwrap_or_else(|e| e.into_inner());
    Arc::clone(guard.entry(key).or_insert_with(|| Arc::new(Mutex::new(()))))
}

/// Borrow the running Mac's `.storage.lock` lease while supervised in-process, or lock it cleanly when stopped.
fn with_vm_storage_lease<T>(
    state: &AppState,
    id: &str,
    f: impl FnOnce(&vm::StorageLock) -> Result<T, String>,
) -> Result<T, String> {
    let op_mutex = vm_volume_op_mutex(id);
    let _op_guard = op_mutex.lock().unwrap_or_else(|e| e.into_inner());
    let running_lease = {
        let running = state.running.lock().map_err(|e| e.to_string())?;
        running.get(id).map(|vm| vm._storage_lock.clone())
    };
    let lease = match running_lease {
        Some(lease) => lease,
        None => vm::lock_storage(id)?,
    };
    f(&lease)
}

#[tauri::command]
async fn create_work_disk(
    id: String,
    name: String,
    size_mb: u64,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<volumes::VolumeActionResult, String> {
    let _ = &state;
    run_blocking_state(app, "Create Work Disk", move |s| {
        with_vm_storage_lease(s, &id, |storage_lock| {
            let profile = vm::create_work_disk_with_lock(&id, &name, size_mb, storage_lock)?;
            let record = profile
                .writable_volumes
                .iter()
                .find(|volume| volume.kind == vm::WRITABLE_VOLUME_WORK_DISK)
                .ok_or("The Work Disk was created but not recorded")?
                .clone();
            attach_recorded_volume(s, &id, &record)
        })
    })
    .await
}

#[tauri::command]
fn resolve_writable_volume_path(
    id: String,
    source_path: String,
    label: String,
) -> Result<String, String> {
    vm::resolve_writable_volume_destination(&id, &source_path, &label)
}

fn attach_copied_writable_image(
    state: &AppState,
    id: &str,
    source_path: &str,
    kind: &str,
    label: &str,
    read_only: bool,
    session_only: bool,
) -> Result<volumes::VolumeActionResult, String> {
    with_vm_storage_lease(state, id, |storage_lock| {
        let (_, record) = vm::materialize_writable_image_with_lock(
            id,
            source_path,
            kind,
            label,
            read_only,
            session_only,
            storage_lock,
        )?;
        let attached = attach_recorded_volume(state, id, &record);
        if session_only {
            let still_running = state
                .running
                .lock()
                .map(|running| running.contains_key(id))
                .unwrap_or(false);
            if !still_running {
                let _ = vm::prune_session_only_volumes_with_lock(id, storage_lock);
            }
        }
        attached
    })
}

#[tauri::command]
async fn attach_library_volume(
    id: String,
    source_path: String,
    label: String,
    read_only: bool,
    session_only: Option<bool>,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<volumes::VolumeActionResult, String> {
    let _ = &state;
    run_blocking_state(app, "Attach library volume", move |s| {
        attach_copied_writable_image(
            s,
            &id,
            &source_path,
            vm::WRITABLE_VOLUME_LIBRARY,
            &label,
            read_only,
            session_only.unwrap_or(false),
        )
    })
    .await
}

/// Mount a staged Classic Software HFS+ image as a read-only, session-only `#1012` `.Disk`
/// volume so it coexists directly beside SheepStation Guest Tools in the optical drive.
/// Runs off the Tauri/AppKit main thread (`spawn_blocking`) because volume detach/attach
/// RPCs can block up to `VOLUME_RPC_TIMEOUT` on the guest Process Manager idle seam.
fn attach_classic_software_volume_impl(
    state: &AppState,
    id: &str,
    source_path: &str,
    label: &str,
) -> Result<volumes::VolumeActionResult, String> {
    with_vm_storage_lease(state, id, |storage_lock| {
        let is_running = state
            .running
            .lock()
            .map(|running| running.contains_key(id))
            .unwrap_or(false);
        if !is_running {
            return Err("This Mac is not running.".to_string());
        }

        let prior_profile = vm::get_profile(id)?;
        let prior_paths: HashSet<String> = prior_profile
            .writable_volumes
            .iter()
            .map(|volume| volume.path.clone())
            .collect();
        let stale_candidates: Vec<String> = prior_profile
            .writable_volumes
            .iter()
            .filter(|volume| {
                volume.kind == vm::WRITABLE_VOLUME_LIBRARY
                    && volume.session_only
                    && volume.read_only
                    && volume.label == label
            })
            .map(|volume| volume.path.clone())
            .collect();

        let (_, record) = vm::materialize_writable_image_with_lock(
            id,
            source_path,
            vm::WRITABLE_VOLUME_LIBRARY,
            label,
            true,
            true,
            storage_lock,
        )?;
        let newly_materialized = !prior_paths.contains(&record.path);

        // Best-effort detach and prune any prior idle session-only Classic Software volume
        // with the same label so repeated runs in one session stay tidy on the desktop.
        for old_path in stale_candidates {
            if old_path == record.path {
                continue;
            }
            if let Ok(detached) = detach_writable_volume_for_state(id, &old_path, state) {
                if detached.ok {
                    let _ = vm::remove_session_only_volume_with_lock(id, &old_path, storage_lock);
                }
            }
        }

        let attached = attach_recorded_volume(state, id, &record);
        let cleanup_new = || {
            if newly_materialized {
                let _ = vm::remove_session_only_volume_with_lock(id, &record.path, storage_lock);
            }
        };
        match attached {
            Ok(res) if res.outcome == "offline" => {
                cleanup_new();
                Err("This Mac stopped before Classic Software could mount.".to_string())
            }
            Ok(res) if !res.ok => {
                cleanup_new();
                Ok(res)
            }
            Ok(res) => {
                let still_running = state
                    .running
                    .lock()
                    .map(|running| running.contains_key(id))
                    .unwrap_or(false);
                if !still_running {
                    let _ = vm::prune_session_only_volumes_with_lock(id, storage_lock);
                    return Err("This Mac stopped before Classic Software could mount.".to_string());
                }
                Ok(res)
            }
            Err(err) => {
                cleanup_new();
                Err(err)
            }
        }
    })
}

#[tauri::command]
async fn attach_classic_software_volume(
    id: String,
    source_path: String,
    label: String,
    app: tauri::AppHandle,
) -> Result<volumes::VolumeActionResult, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let state = app.state::<AppState>();
        attach_classic_software_volume_impl(&state, &id, &source_path, &label)
    })
    .await
    .map_err(|e| format!("could not attach Classic Software volume: {e}"))?
}

fn attach_local_writable_volume_for_state(
    id: &str,
    source_path: &str,
    label: &str,
    read_only: bool,
    session_only: bool,
    state: &AppState,
) -> Result<volumes::VolumeActionResult, String> {
    attach_copied_writable_image(
        state,
        id,
        source_path,
        vm::WRITABLE_VOLUME_LOCAL,
        label,
        read_only,
        session_only,
    )
}

#[tauri::command]
async fn attach_local_writable_volume(
    id: String,
    source_path: String,
    label: String,
    read_only: bool,
    session_only: bool,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<volumes::VolumeActionResult, String> {
    let _ = &state;
    run_blocking_state(app, "Attach writable volume", move |s| {
        attach_local_writable_volume_for_state(
            &id,
            &source_path,
            &label,
            read_only,
            session_only,
            s,
        )
    })
    .await
}

/// Present an already-recorded volume to the guest.
///
/// ATTACH DOES NOT MEAN MOUNTED. The reply comes back as soon as the drive exists and
/// the `diskEvt` is posted; the File Manager mounts on its own schedule, and the UI
/// learns that it did by polling `get_writable_volumes` for `mountState`.
fn attach_recorded_volume(
    state: &AppState,
    id: &str,
    record: &vm::WritableVolume,
) -> Result<volumes::VolumeActionResult, String> {
    volumes::verify_native_hfsplus(Path::new(&record.path))?;
    match volume_verb(
        state,
        id,
        rpc_client::METHOD_VOLUME_ATTACH,
        &record.path,
        Some(record.read_only),
    )? {
        Some(status) => Ok(status.into()),
        None => Ok(volumes::VolumeActionResult::offline(&record.path)),
    }
}

fn prepare_explicit_volume_attach(
    id: &str,
    mut record: vm::WritableVolume,
    reconcile: impl FnOnce(&std::path::Path) -> Result<bool, String>,
    persist: impl Fn(&str, &vm::WritableVolume) -> Result<(), String>,
) -> Result<vm::WritableVolume, String> {
    if reconcile(std::path::Path::new(&record.path))? {
        record.host_ownership_uncertain = false;
        persist(id, &record)?;
    }
    if record.host_ownership_uncertain {
        return Err("This disk is quarantined because macOS did not confirm its last detach. Quit SheepStation, detach the image in Disk Utility, then reconnect it; it will not be exposed to two writers.".to_string());
    }
    Ok(record)
}

#[tauri::command]
async fn attach_writable_volume(
    id: String,
    path: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<volumes::VolumeActionResult, String> {
    let _ = &state;
    run_blocking_state(app, "Attach writable volume", move |s| {
        let profile = vm::get_profile(&id)?;
        let record = vm::find_writable_volume(&profile, &path)?;
        let vm_dir = vm::vm_dir_for(&id);
        let mut record = prepare_explicit_volume_attach(
            &id,
            record,
            |image| volumes::reconcile_native_recovery(&vm_dir, image),
            |id, record| vm::replace_writable_volume(id, record).map(|_| ()),
        )?;
        if record.is_handed_over() {
            return Err(
                "This disk is open on this computer. Put it back before presenting it to the Mac."
                    .to_string(),
            );
        }
        if !record.session_only && !record.attach_at_start {
            record.attach_at_start = true;
            vm::replace_writable_volume(&id, &record)?;
        }
        attach_recorded_volume(s, &id, &record)
    })
    .await
}

fn detach_writable_volume_for_state(
    id: &str,
    path: &str,
    state: &AppState,
) -> Result<volumes::VolumeActionResult, String> {
    let profile = vm::get_profile(id)?;
    let mut record = vm::find_writable_volume(&profile, path)?;
    let result: volumes::VolumeActionResult =
        match volume_verb(state, id, rpc_client::METHOD_VOLUME_DETACH, path, None)? {
            Some(status) => status.into(),
            None => volumes::VolumeActionResult::offline(path),
        };
    // A busy refusal leaves the volume exactly where it was, so the manifest must not
    // record an intent the Mac declined.
    if result.ok {
        record.attach_at_start = false;
        vm::replace_writable_volume(id, &record)?;
    }
    Ok(result)
}

#[tauri::command]
async fn detach_writable_volume(
    id: String,
    path: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<volumes::VolumeActionResult, String> {
    let _ = &state;
    run_blocking_state(app, "Detach writable volume", move |s| {
        detach_writable_volume_for_state(&id, &path, s)
    })
    .await
}

#[tauri::command]
async fn forget_writable_volume(
    id: String,
    path: String,
    delete_image: bool,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<volumes::VolumeActionResult, String> {
    let _ = &state;
    run_blocking_state(app, "Forget writable volume", move |s| {
        with_vm_storage_lease(s, &id, |storage_lock| {
            let record = vm::find_writable_volume(&vm::get_profile(&id)?, &path)?;
            if record.has_retained_recovery() {
                return Err(format!(
                    "'{}' still has saved host changes. Retry them or explicitly discard them before removing this disk.",
                    record.label
                ));
            }
            let detached = detach_writable_volume_for_state(&id, &path, s)?;
            if detached.busy || !detached.ok {
                return Ok(detached);
            }
            vm::forget_writable_volume_with_lock(&id, &path, delete_image, storage_lock)?;
            Ok(detached)
        })
    })
    .await
}

#[tauri::command]
fn discard_retained_handover(id: String, path: String) -> Result<(), String> {
    vm::discard_retained_handover(&id, &path).map(|_| ())
}

/// One host write at a time per Mac.
///
/// Two native mounts against one HFS+ volume would interleave catalog and bitmap updates
/// with nothing serialising them, which is the same class of damage the coherence window
/// exists to prevent -- just between two host writers instead of host and guest.
fn with_volume_host_access_lease<T>(
    state: &AppState,
    id: &str,
    f: impl FnOnce() -> Result<T, String>,
) -> Result<T, String> {
    with_vm_storage_lease(state, id, |_| f()).map_err(|err| {
        if err.contains("Another storage transition is active") {
            "Another operation is already using this Mac's disks. Wait for it to finish and try again."
                .to_string()
        } else {
            err
        }
    })
}

fn quarantine_volume(id: &str, path: &str) -> Result<(), String> {
    let mut profile = vm::get_profile(id)?;
    let mut quarantined = vm::find_writable_volume(&profile, path)?;
    quarantined.host_ownership_uncertain = true;
    quarantined.attach_at_start = false;
    // Persist the nonrecursive safety state before attempting cleanup. A detach may keep
    // failing, but that is exactly when restart must continue withholding the image; trying
    // reconciliation first used to recurse here and lose the actionable quarantine update.
    profile = vm::replace_writable_volume(id, &quarantined)?;

    for record in &mut profile.writable_volumes {
        match volumes::reconcile_native_recovery(
            &vm::vm_dir_for(id),
            std::path::Path::new(&record.path),
        ) {
            Ok(true) => {
                record.host_ownership_uncertain = false;
                vm::replace_writable_volume(id, record)?;
            }
            Ok(false) => {}
            Err(error) => {
                return Err(format!(
                    "SheepStation withheld '{}' while reconciling interrupted native ownership: {}",
                    record.label, error
                ));
            }
        }
    }
    Ok(())
}

/// Resolve a native host operation before any caller may close its guest window.
///
/// The operation and cleanup are separate because a copy/export/delete error describes user
/// work, while a cleanup error says macOS may still own the device. Cleanup must win when both
/// fail, and callers may proceed to WINDOW_CLOSE only after this returns `Ok`. The callback is
/// also the deterministic application seam for faults that must not be induced on real disks.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
enum NativeVolumeFlow {
    QuickDrop,
    HandOver,
    PutBackDelete,
    PutBackCopy,
}

fn run_native_volume_command_phase<T>(
    flow: NativeVolumeFlow,
    id: &str,
    path: &str,
    operation: Result<T, String>,
    cleanup: Result<(), String>,
    quarantine: impl FnOnce(&str, &str) -> Result<(), String>,
    close_window: impl FnOnce() -> Result<(), String>,
) -> Result<T, String> {
    let uncertain = cleanup.err().or_else(|| {
        operation
            .as_ref()
            .err()
            .filter(|error| error.contains("ownership is uncertain"))
            .cloned()
    });
    if let Some(error) = uncertain {
        return match quarantine(id, path) {
            Ok(()) => Err(error),
            Err(save) => Err(format!(
                "{} The retained native recovery identity will withhold this image at launch, but its profile quarantine could not be recorded ({}). Detach the image in Disk Utility before reconnecting it.",
                error, save
            )),
        };
    }
    match (flow, operation) {
        // Hand Over deliberately keeps a successful window open while the host owns the
        // folder. An ordinary export failure returns the unchanged disk instead. Ownership
        // uncertainty returned above is the sole case that may not reach this callback.
        (NativeVolumeFlow::HandOver, Ok(value)) => Ok(value),
        (NativeVolumeFlow::HandOver, Err(error)) => {
            close_window()?;
            Err(error)
        }
        // Put Back's delete pass must detach before the copy pass can take a fresh native
        // mount. Closing here would expose the half-applied plan to the guest.
        (NativeVolumeFlow::PutBackDelete, result) => result,
        // Quick Drop gives the disk straight back even when the copy itself fails: confirmed
        // cleanup means macOS no longer owns it, and retaining the window would strand an
        // ordinary failed drop off the Mac. Ownership uncertainty returned above is the only
        // Quick Drop outcome that may suppress WINDOW_CLOSE.
        (NativeVolumeFlow::QuickDrop, result) => {
            close_window()?;
            result
        }
        // Put Back Copy may retain its already-handed-over window after an ordinary copy error
        // so the user can fix the host folder and retry. It closes only after the copy succeeds;
        // widening Quick Drop to this retry policy would incorrectly strand its disk.
        (NativeVolumeFlow::PutBackCopy, result) => {
            let value = result?;
            close_window()?;
            Ok(value)
        }
    }
}

/// The host write, in one place: open the coherence window, write, close it.
///
/// The window is `PBUnmountVol` -> host write -> re-present, measured at 0.213 s
/// end to end. Writing without it is not a smaller version of this: from a clean
/// volume, one 4 KB guest file after an unwindowed host write measured 141 structural
/// violations, with every guest call returning err=0 throughout.
///
/// `write` runs with the guest denied block access to the volume, and owns one private
/// native mount. The exact device must detach before the guest can regain the disk.
fn with_host_write_window<T>(
    state: &AppState,
    id: &str,
    path: &str,
    write: impl FnOnce() -> Result<T, String>,
) -> Result<Result<T, volumes::VolumeActionResult>, String> {
    let opened = volume_verb(state, id, rpc_client::METHOD_VOLUME_WINDOW_OPEN, path, None)?;
    if let Some(status) = opened.as_ref() {
        if !status.ok {
            // refused-busy above all: an open file on the volume. Ordinary and
            // expected -- the Finder's Desktop Manager writes to these volumes at
            // moments the user cannot predict. Nothing was written, and nothing is
            // retried into a forced unmount.
            return Ok(Err(status.clone().into()));
        }
    }
    // install_tree_onto_volume includes its exact-device detach. Resolve that ownership
    // result before this function reaches the only WINDOW_CLOSE call below.
    let closed_status = std::cell::RefCell::new(None);
    let outcome = run_native_volume_command_phase(
        NativeVolumeFlow::QuickDrop,
        id,
        path,
        write(),
        Ok(()),
        quarantine_volume,
        || {
            let closed = volume_verb(
                state,
                id,
                rpc_client::METHOD_VOLUME_WINDOW_CLOSE,
                path,
                None,
            )?;
            *closed_status.borrow_mut() = closed;
            Ok(())
        },
    )?;
    match closed_status.into_inner() {
        Some(status)
            if !status.ok && !matches!(status.outcome.as_str(), volumes::OUTCOME_ALREADY) =>
        {
            Ok(Err(status.into()))
        }
        _ => Ok(Ok(outcome)),
    }
}

/// Quick drop: put host files on a volume and give it straight back to the Mac.
///
/// ONE WINDOW PER DROP, not per file. A watcher that synced on every change would
/// unmount and re-present the volume every few hundred milliseconds -- visible on the
/// Mac's desktop, and colliding constantly with the busy refusal. Batching is not a
/// simplification here, it is the design.
fn ensure_drop_allowed(record: &vm::WritableVolume) -> Result<(), String> {
    if record.read_only {
        return Err(format!(
            "'{}' is presented to the Mac as a read-only disk, so nothing can be put on it. Reconnect it as writable first.",
            record.label
        ));
    }
    if record.is_handed_over() {
        return Err(format!(
            "'{}' is open on this computer. Add the files to its folder instead.",
            record.label
        ));
    }
    if record.has_retained_recovery() {
        return Err(format!(
            "'{}' has saved host changes. Retry or discard those changes before adding files; the disk was not changed.",
            record.label
        ));
    }
    Ok(())
}

#[tauri::command]
async fn drop_files_on_volume(
    id: String,
    path: String,
    files: Vec<String>,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<volumes::VolumeActionResult, String> {
    let _ = &state;
    run_blocking_state(app, "Drop files on volume", move |s| {
        drop_files_on_volume_for_state(&id, &path, &files, s)
    })
    .await
}

fn drop_files_on_volume_for_state(
    id: &str,
    path: &str,
    files: &[String],
    state: &AppState,
) -> Result<volumes::VolumeActionResult, String> {
    let profile = vm::get_profile(id)?;
    let record = vm::find_writable_volume(&profile, path)?;
    ensure_drop_allowed(&record)?;
    if files.is_empty() {
        return Err("Choose at least one file to copy.".to_string());
    }
    volumes::require_host_hfs_tools()?;
    with_volume_host_access_lease(state, id, || {
        // The manifest may have entered retained recovery while this direct command waited for
        // the storage lock. Recheck at the mutation boundary, independent of UI button state.
        ensure_drop_allowed(&vm::find_writable_volume(&vm::get_profile(id)?, path)?)?;
    // The whole drop is staged into one folder first, WITH resource forks, and then
    // handed to the native HFS+ copier in a single pass. That is what makes a classic Mac
    // application survive the trip: `ditto --rsrc --extattr` preserves
    // the resource fork plus Finder type/creator. A data-fork-only copy can look
    // successful while destroying a classic application whose code lives in that fork.
    let staging = vm::vm_dir_for(id).join(format!(
        ".volume-drop-{}-{}",
        std::process::id(),
        std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap_or_default()
            .as_nanos()
    ));
    let _ = std::fs::remove_dir_all(&staging);
    std::fs::create_dir_all(&staging)
        .map_err(|e| format!("Could not prepare the files for copying: {}", e))?;

    let stage = (|| -> Result<Vec<String>, String> {
        let mut names = Vec::new();
        // De-duplicated ACROSS the drop, not one name at a time. Two files whose long
        // names truncate to the same thing are one file on an HFS volume, and the second
        // copy silently replaces the first -- so the whole set shares one `taken` set.
        // `preview_drop_name_changes` runs the same helper over the same order, which is
        // what makes the offer the user accepted match what is then written.
        let mut taken = std::collections::BTreeSet::new();
        for file in files {
            let source = std::path::PathBuf::from(file);
            if source.is_dir() {
                return Err(format!(
                    "'{}' is a folder. Drop the files inside it, or use \u{201c}Open on This Mac\u{201d} to work with the whole disk.",
                    source.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_else(|| file.clone())
                ));
            }
            if !source.is_file() {
                return Err(format!("'{}' is not a file.", file));
            }
            let name = source
                .file_name()
                .and_then(|value| value.to_str())
                .ok_or("That file's name cannot be read.")?;
            // HFS+ retains the host identity up to its 255-code-unit limit. Mac OS 9
            // may display a derived 31-byte name (#1044), but shortening the stored
            // name here would make a host roundtrip lossy. Case collisions still
            // cannot coexist on the case-insensitive product volume.
            let guest_name = name.to_string();
            if guest_name.contains(':') || guest_name.contains('\0') {
                return Err(format!(
                    "'{}' contains a character HFS+ cannot store.",
                    name
                ));
            }
            if !taken.insert(guest_name.to_lowercase()) {
                return Err(format!(
                    "'{}' collides case-insensitively with another file in this drop.",
                    name
                ));
            }
            volumes::stage_file_with_forks(&source, &staging.join(&guest_name))?;
            names.push(guest_name);
        }
        Ok(names)
    })();
    let names = match stage {
        Ok(names) => names,
        Err(error) => {
            let _ = std::fs::remove_dir_all(&staging);
            return Err(error);
        }
    };

    let image = path.to_string();
    let staging_for_write = staging.clone();
    let written = with_host_write_window(state, id, path, move || {
        volumes::install_tree_onto_volume(&staging_for_write, std::path::Path::new(&image))?;
        Ok(names)
    });
    let _ = std::fs::remove_dir_all(&staging);
    let written = written?;
    match written {
        Err(refusal) => Ok(refusal),
        Ok(written) => {
            let mut result = volumes::VolumeActionResult::offline(path);
            result.volume_name = record.label.clone();
            result.message = match written.len() {
                1 => format!("'{}' is on {} now.", written[0], record.label),
                n => format!("{} items are on {} now.", n, record.label),
            };
            result.files = written;
            Ok(result)
        }
    }
    })
}

/// What a drop would have to rename before the Mac would take it.
///
/// Pure name arithmetic over the dropped paths, so it needs no disk, no HFS tools and no
/// coherence window: it can be asked the moment the files are chosen, which is the whole
/// point -- the answer arrives while the user is still thinking about this drop rather
/// than at put-back time, an hour later, with the disk stranded off the Mac.
#[tauri::command]
fn preview_drop_name_changes(files: Vec<String>) -> Result<Vec<volumes::NameChange>, String> {
    let names: Vec<String> = files
        .iter()
        .map(|file| {
            std::path::Path::new(file)
                .file_name()
                .map(|value| value.to_string_lossy().into_owned())
                .unwrap_or_else(|| file.clone())
        })
        .collect();
    // Long names are retained on HFS+; Mac OS 9's derived display name is #1044.
    volumes::plan_hfsplus_name_changes_for_names(&names)
}

/// What a put-back would have to rename before the Mac would take the folder.
///
/// Read-only. It does not touch the volume, the coherence window or the disk image, so a
/// user who cancels the offer is left exactly where they were, with the disk still open
/// on this computer and every file still under the name they gave it.
#[tauri::command]
fn preview_put_back_name_changes(
    id: String,
    path: String,
) -> Result<Vec<volumes::NameChange>, String> {
    let profile = vm::get_profile(&id)?;
    let record = vm::find_writable_volume(&profile, &path)?;
    let folder = match record.handover_dir.as_deref() {
        Some(folder) => std::path::PathBuf::from(folder),
        // Not an error: nothing is handed over, so nothing needs renaming.
        None => return Ok(Vec::new()),
    };
    volumes::plan_hfsplus_name_changes(&folder)
}

/// Rename the hand-over folder's contents to names classic Mac OS can hold.
///
/// Called ONLY after the user has seen the list and said yes. It renames on the HOST
/// side, before the put-back runs, so the ordinary put-back path stays exactly as it
/// was -- and so the file the user then looks for in the Finder is under the name the
/// dialog showed them, not a third one invented deeper in the pipeline.
///
/// Nothing here can collide with what the hand-over exported: every name that came off
/// the volume already fits, so only host-added files are ever renamed and the manifest
/// the put-back diffs against stays valid.
#[tauri::command]
async fn apply_put_back_name_changes(
    id: String,
    path: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<Vec<volumes::NameChange>, String> {
    let _ = &state;
    run_blocking_state(app, "Apply volume name changes", move |s| {
        let profile = vm::get_profile(&id)?;
        let record = vm::find_writable_volume(&profile, &path)?;
        let folder = match record.handover_dir.as_deref() {
            Some(folder) => std::path::PathBuf::from(folder),
            None => return Ok(Vec::new()),
        };
        with_volume_host_access_lease(s, &id, || {
            let needed = volumes::plan_hfsplus_name_changes(&folder)?;
            if needed.is_empty() {
                Ok(Vec::new())
            } else {
                volumes::apply_selected_name_changes(&folder, &needed)
            }
        })
    })
    .await
}

/// Hand the disk to this computer: take it off the Mac and open its contents in a
/// host folder.
///
/// While handed over the volume is NOT on the Mac. That is honest to the mechanism
/// rather than a limitation worked around: the coherence window is exactly "the guest
/// does not have this volume", and holding it open for as long as the user is editing
/// is the same thing a physical disk does when you carry it to the other machine.
fn ensure_volume_handover_allowed(record: &vm::WritableVolume) -> Result<(), String> {
    if record.session_only {
        return Err(
            "This disk is attached for this session only and cannot be opened on this computer."
                .to_string(),
        );
    }
    Ok(())
}

#[tauri::command]
async fn hand_over_volume(
    id: String,
    path: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<volumes::VolumeActionResult, String> {
    let _ = &state;
    run_blocking_state(app, "Hand over volume", move |s| {
        hand_over_volume_for_state(&id, &path, s)
    })
    .await
}

fn hand_over_volume_for_state(
    id: &str,
    path: &str,
    state: &AppState,
) -> Result<volumes::VolumeActionResult, String> {
    let profile = vm::get_profile(id)?;
    let mut record = vm::find_writable_volume(&profile, path)?;
    ensure_volume_handover_allowed(&record)?;
    if record.is_handed_over() {
        let mut result = volumes::VolumeActionResult::offline(path);
        result.outcome = volumes::OUTCOME_ALREADY.to_string();
        result.folder = record.handover_dir.clone();
        return Ok(result);
    }
    if let Some(folder) = record.retained_handover_dir.as_deref() {
        return Err(format!(
            "'{}' has saved host changes in '{}'. Retry or remove those saved changes before opening the disk here again.",
            record.label, folder
        ));
    }
    volumes::require_host_hfs_tools()?;
    with_volume_host_access_lease(state, id, || {
    let folder = vm::vm_dir_for(id)
        .join("handover")
        .join(vm::handover_folder_name(&record));
    let _ = std::fs::remove_dir_all(&folder);
    std::fs::create_dir_all(&folder)
        .map_err(|e| format!("Could not make a folder for this disk: {}", e))?;

    // The window OPENS here and stays open until the disk is put back.
    let opened = volume_verb(
        state,
        id,
        rpc_client::METHOD_VOLUME_WINDOW_OPEN,
        path,
        None,
    )?;
    if let Some(status) = opened.as_ref() {
        if !status.ok {
            let _ = std::fs::remove_dir_all(&folder);
            return Ok(status.clone().into());
        }
    }
    let home = volumes::HfsHome::create(vm::vm_dir_for(id).join(".volume-hfs-home"))?;
    let exported = (|| -> Result<(Vec<volumes::HandoverEntry>, Vec<String>), String> {
        volumes::hfs_mount(std::path::Path::new(path), home.path())?;
        let mut entries = Vec::new();
        let mut skipped = Vec::new();
        volumes::hfs_export_tree(home.path(), ":", &folder, 0, &mut entries, "", &mut skipped)?;
        Ok((entries, skipped))
    })();
    let detached = volumes::hfs_unmount(home.path());
    drop(home);

    let exported = run_native_volume_command_phase(
        NativeVolumeFlow::HandOver,
        id,
        path,
        exported,
        detached,
        quarantine_volume,
        || {
            let _ = volume_verb(
                state,
                id,
                rpc_client::METHOD_VOLUME_WINDOW_CLOSE,
                path,
                None,
            );
            Ok(())
        },
    );
    let (entries, skipped) = match exported {
        Ok(value) => value,
        Err(error) => {
            // An attach/cleanup uncertainty owns the coherence window. Ordinary export
            // errors may put the disk back; uncertain host ownership categorically may not.
            if error.contains("ownership is uncertain") {
                let _ = std::fs::remove_dir_all(&folder);
                return Err(error);
            }
            let _ = std::fs::remove_dir_all(&folder);
            let _ = std::fs::remove_file(volumes::handover_manifest_path(&folder));
            return Err(error);
        }
    };
    let manifest = volumes::handover_manifest_path(&folder);
    std::fs::write(
        &manifest,
        serde_json::to_vec_pretty(&entries).map_err(|e| e.to_string())?,
    )
    .map_err(|e| format!("Could not record what this disk holds: {}", e))?;

    record.handover_dir = Some(folder.to_string_lossy().into_owned());
    record.attach_at_start = false;
    persist_handover_record(id,&record,&folder,|| {
        match volume_verb(state,id,rpc_client::METHOD_VOLUME_WINDOW_CLOSE,path,None)? {
            Some(status) if !status.ok => Err(status.sentence()),
            _ => Ok(()),
        }
    })?;

    let mut result = volumes::VolumeActionResult::offline(path);
    result.volume_name = record.label.clone();
    result.folder = Some(folder.to_string_lossy().into_owned());
    result.message = if skipped.is_empty() {
        format!(
            "'{}' is on this computer now. It is not on the Mac until you put it back.",
            record.label
        )
    } else {
        format!(
            "'{}' is on this computer now. Left on the disk: {}.",
            record.label,
            skipped.join(", ")
        )
    };
    Ok(result)
    })
}

// Keep the typed publication result until cleanup policy is decided. A visible
// manifest may already name this folder: deleting it would lose referenced data.
fn persist_handover_record(
    id: &str,
    record: &vm::WritableVolume,
    folder: &Path,
    close: impl FnOnce() -> Result<(), String>,
) -> Result<(), String> {
    let cleanup = crate::nvram_ownership::PreparedPath::capture(folder);
    let sidecar = volumes::handover_manifest_path(folder);
    let sidecar_cleanup = crate::nvram_ownership::PreparedPath::capture(&sidecar);
    match vm::replace_writable_volume_checked(id,record){
        Ok(_)=>Ok(()),
        Err(error) if error.preserve_preparation()=>Err(format!("{}. Exported contents and the host ownership window are preserved at {}; settle the library publication before another transition.",error,folder.display())),
        Err(error)=>{
            if let Err(close_error)=close(){return Err(format!("Could not record the hand-over ({error}) or confirm the disk's return ({close_error}). Exported contents remain at {}.",folder.display()));}
            if !cleanup.as_ref().is_some_and(|w| w.unchanged()) || !sidecar_cleanup.as_ref().is_some_and(|w| w.unchanged()) {
                return Err(format!("Could not record the hand-over ({error}); export identity changed, so all named contents are preserved at {}.", folder.display()));
            }
            std::fs::remove_dir_all(folder).map_err(|cleanup|format!("Could not record the hand-over ({error}); disk return succeeded but exported contents remain at {}: {cleanup}",folder.display()))?;
            let manifest=volumes::handover_manifest_path(folder);
            if let Err(cleanup)=std::fs::remove_file(&manifest){if cleanup.kind()!=std::io::ErrorKind::NotFound{return Err(format!("Could not record the hand-over ({error}); the disk returned, but its export record remains at {}: {cleanup}",manifest.display()));}}
            Err(format!("Could not record the hand-over ({error}). The disk returned and the private export preparation was removed."))
        }
    }
}

/// Put the disk back on the Mac: write the host folder's contents back and close the
/// coherence window.
#[tauri::command]
async fn put_volume_back(
    id: String,
    path: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<volumes::VolumeActionResult, String> {
    let _ = &state;
    run_blocking_state(app, "Put volume back", move |s| {
        put_volume_back_for_state(&id, &path, s)
    })
    .await
}

fn put_volume_back_for_state(
    id: &str,
    path: &str,
    state: &AppState,
) -> Result<volumes::VolumeActionResult, String> {
    let profile = vm::get_profile(id)?;
    let mut record = vm::find_writable_volume(&profile, path)?;
    let folder = match record.handover_dir.as_deref() {
        Some(folder) => std::path::PathBuf::from(folder),
        None => return Err(format!("'{}' is already on the Mac.", record.label)),
    };
    volumes::require_host_hfs_tools()?;
    with_volume_host_access_lease(state, id, || {
    // Recheck under the host lock: the read-only preview and the click are separated by
    // user time, so Finder may add a name between them. This must precede even planning
    // removals; otherwise a late Python encoding refusal can follow real HFS deletions.
    let name_preflight = match volumes::plan_hfsplus_name_changes(&folder) {
        Err(error) => Some(error),
        Ok(changes) if !changes.is_empty() => Some(
            "The filenames changed after the rename preview. Check them again before putting the disk back; nothing was written."
                .to_string(),
        ),
        Ok(_) => None,
    };
    if let Some(name_error) = name_preflight {
        return recover_refused_put_back(
            &mut record,
            path,
            &folder,
            &name_error,
            &vm::disk_sha256(std::path::Path::new(path))?,
            || {
                volume_verb(
                    state,
                    id,
                    rpc_client::METHOD_VOLUME_WINDOW_CLOSE,
                    path,
                    None,
                )
            },
            |updated| vm::replace_writable_volume_checked(id, updated).map(|_| ()),
        );
    }
    let manifest = volumes::handover_manifest_path(&folder);
    let exported: Vec<volumes::HandoverEntry> = std::fs::read(&manifest)
        .ok()
        .and_then(|bytes| serde_json::from_slice(&bytes).ok())
        .unwrap_or_default();
    let present = volumes::scan_handover_folder(&folder)?;
    let plan = volumes::plan_put_back(&exported, &present);

    // Freeze the accepted inventory before touching HFS. This makes a changed link or
    // special object a clean refusal, rather than discovering it after deletions have
    // already made the guest volume only partly match the preview.
    let staging = if plan.copy_files.is_empty() && plan.create_directories.is_empty() {
        None
    } else {
        let staging = volumes::HfsHome::create(vm::vm_dir_for(id).join(".put-back-staging"))?;
        volumes::stage_handover_inventory(&folder, &present, staging.path())?;
        Some(staging)
    };

    // Two passes, and they cannot be merged. Remove absent items on one exclusive native
    // mount, detach it, then let the metadata-preserving tree copy own a fresh mount.
    let home = volumes::HfsHome::create(vm::vm_dir_for(id).join(".volume-hfs-home"))?;
    let removed = (|| -> Result<(), String> {
        volumes::hfs_mount(std::path::Path::new(path), home.path())?;
        // Removals first, so a folder replaced by a file of the same name works.
        for relative in &plan.delete_files {
            volumes::hfs_delete(&volumes::guest_path_for(relative)[1..], home.path())?;
        }
        for relative in &plan.delete_directories {
            volumes::hfs_rmdir(&volumes::guest_path_for(relative), home.path())?;
        }
        Ok(())
    })();
    let detached = volumes::hfs_unmount(home.path());
    drop(home);

    if detached.is_err() {
        return run_native_volume_command_phase(
            NativeVolumeFlow::PutBackDelete,
            id,
            path,
            removed,
            detached,
            quarantine_volume,
            || Ok(()),
        )
        .map(|_| unreachable!("uncertain cleanup became successful"));
    }

    let applied = removed.and_then(|_| {
        let Some(staging) = staging.as_ref() else {
            return Ok(Vec::new());
        };
        volumes::install_tree_onto_volume(staging.path(), std::path::Path::new(path))?;
        Ok(plan.copy_files.clone())
    });

    let closed_status = std::cell::RefCell::new(None);
    let applied = run_native_volume_command_phase(
        NativeVolumeFlow::PutBackCopy,
        id,
        path,
        applied,
        Ok(()),
        quarantine_volume,
        || {
            let closed = volume_verb(
                state,
                id,
                rpc_client::METHOD_VOLUME_WINDOW_CLOSE,
                path,
                None,
            )?;
            *closed_status.borrow_mut() = closed;
            Ok(())
        },
    )?;
    let written = applied;

    record.handover_dir = None;
    record.attach_at_start = true;
    vm::replace_writable_volume(id, &record)?;
    let _ = std::fs::remove_dir_all(&folder);
    let _ = std::fs::remove_file(&manifest);

    let mut result: volumes::VolumeActionResult = match closed_status.into_inner() {
        Some(status) => status.into(),
        None => volumes::VolumeActionResult::offline(path),
    };
    if result.ok {
        result.message = format!(
            "'{}' is back on the Mac ({} items written, {} removed).",
            record.label,
            written.len(),
            plan.delete_files.len() + plan.delete_directories.len()
        );
    }
    result.volume_name = record.label.clone();
    result.files = written;
    Ok(result)
    })
}

fn recover_refused_put_back<Close, Persist>(
    record: &mut vm::WritableVolume,
    path: &str,
    folder: &std::path::Path,
    name_error: &str,
    baseline: &str,
    close: Close,
    persist: Persist,
) -> Result<volumes::VolumeActionResult, String>
where
    Close: FnOnce() -> Result<Option<volumes::VolumeStatus>, String>,
    Persist: FnOnce(&vm::WritableVolume) -> Result<(), crate::manifest_store::CommitError>,
{
    // Commit the fail-closed, guest-owned recovery record before re-presentation. If this
    // write fails the close is never attempted, so restart still sees truthful host ownership.
    // If close is uncertain, restart attaches the unchanged image and retained state blocks
    // every destructive path until the user resolves it explicitly.
    let prior = record.clone();
    record.handover_dir = None;
    record.retained_handover_dir = Some(folder.to_string_lossy().into_owned());
    record.retained_baseline_sha256 = Some(baseline.to_string());
    record.attach_at_start = true;
    if let Err(error) = persist(record) {
        // The visible record may already be the retained-recovery generation.
        // Keep local state aligned with it and retain the host folder/window.
        if !error.is_visible(){*record = prior;}
        return Err(error.into());
    }
    let closed = match close() {
        Ok(closed) => closed,
        Err(error) => {
            let mut result = volumes::VolumeActionResult::offline(path);
            result.ok = false;
            result.outcome = volumes::OUTCOME_NAME_REFUSED_REPRESENT_FAILED.to_string();
            result.folder = Some(folder.to_string_lossy().into_owned());
            result.message = format!(
                "{} Re-presentation could not be confirmed: {} The saved changes remain retryable and the unchanged disk will be offered again at the next start.",
                name_error, error
            );
            return Ok(result);
        }
    };
    if let Some(status) = closed {
        if !status.ok && !matches!(status.outcome.as_str(), volumes::OUTCOME_ALREADY) {
            let mut result: volumes::VolumeActionResult = status.into();
            result.outcome = volumes::OUTCOME_NAME_REFUSED_REPRESENT_FAILED.to_string();
            result.folder = Some(folder.to_string_lossy().into_owned());
            result.message = format!(
                "{} Re-presentation was refused: {} The saved changes remain retryable and the unchanged disk will be offered again at the next start.",
                name_error, result.message
            );
            return Ok(result);
        }
    }
    let mut result = volumes::VolumeActionResult::offline(path);
    result.ok = false;
    result.outcome = volumes::OUTCOME_NAME_REFUSED.to_string();
    result.volume_name = record.label.clone();
    result.folder = record.retained_handover_dir.clone();
    result.message = format!(
        "{} The unchanged disk is back on the Mac. Your host changes are preserved in '{}'; rename the unsupported characters there, then choose Retry Saved Changes.",
        name_error,
        folder.display()
    );
    Ok(result)
}

/// Retry host changes retained after a name refusal safely returned the unchanged disk.
/// A fresh window is required because `retained_handover_dir` is an artifact, not an
/// ownership claim: until OPEN succeeds the disk remains wholly guest-owned.
fn verify_retained_baseline(
    record: &vm::WritableVolume,
    path: &std::path::Path,
) -> Result<(), String> {
    let expected = record.retained_baseline_sha256.as_deref().ok_or_else(|| {
        format!(
            "'{}' has saved changes from an older profile without an exact disk baseline. Discard them explicitly or preserve the folder manually; retry was refused.",
            record.label
        )
    })?;
    let current = vm::disk_sha256(path)?;
    if current != expected {
        return Err(
            "The disk changed after the saved folder was created. Retry was refused before any disk mutation; preserve or discard the saved changes explicitly."
                .to_string(),
        );
    }
    Ok(())
}

#[tauri::command]
async fn retry_retained_put_back(
    id: String,
    path: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<volumes::VolumeActionResult, String> {
    let _ = &state;
    run_blocking_state(app, "Retry retained volume changes", move |s| {
        retry_retained_put_back_for_state(&id, &path, s)
    })
    .await
}

fn retry_retained_put_back_for_state(
    id: &str,
    path: &str,
    state: &AppState,
) -> Result<volumes::VolumeActionResult, String> {
    let profile = vm::get_profile(id)?;
    let mut record = vm::find_writable_volume(&profile, path)?;
    let folder = record
        .retained_handover_dir
        .as_deref()
        .map(std::path::PathBuf::from)
        .ok_or_else(|| format!("'{}' has no saved host changes to retry.", record.label))?;
    volumes::require_host_hfs_tools()?;
    with_volume_host_access_lease(state, id, || {
    // Recovery writes the same HFS+ volume as the initial put-back. Reusing
    // the legacy 31-character offer here rejects a previously accepted long
    // name and hides later coherence refusals before they can be checked.
    let changes = volumes::plan_hfsplus_name_changes(&folder)?;
    if !changes.is_empty() {
        return Err("Some saved filenames still contain reserved characters. Open the saved folder, rename them, and retry; the disk remains unchanged on the Mac.".to_string());
    }

    if let Some(status) = volume_verb(
        state,
        id,
        rpc_client::METHOD_VOLUME_WINDOW_OPEN,
        path,
        None,
    )? {
        if !status.ok {
            return Ok(status.into());
        }
    }

    let baseline_check = verify_retained_baseline(&record, std::path::Path::new(path));
    if baseline_check.is_err() {
        let closed = volume_verb(
            state,
            id,
            rpc_client::METHOD_VOLUME_WINDOW_CLOSE,
            path,
            None,
        );
        return match (baseline_check.unwrap_err(), closed) {
            (error, Ok(_)) => Err(error),
            (error, Err(close_error)) => Err(format!(
                "{} Re-presentation also could not be confirmed: {}",
                error, close_error
            )),
        };
    }

    let manifest = volumes::handover_manifest_path(&folder);
    let exported: Vec<volumes::HandoverEntry> = std::fs::read(&manifest)
        .ok()
        .and_then(|bytes| serde_json::from_slice(&bytes).ok())
        .unwrap_or_default();
    let present = volumes::scan_handover_folder(&folder)?;
    let plan = volumes::plan_put_back(&exported, &present);
    // Retry gets a fresh coherence window, but it must keep the same immutable-inventory
    // boundary as ordinary Put Back. A host swap after the name check must be refused before
    // the first HFS deletion, not discovered by the writer against a partly changed image.
    let staging = if plan.copy_files.is_empty() && plan.create_directories.is_empty() {
        None
    } else {
        let staging = volumes::HfsHome::create(vm::vm_dir_for(id).join(".put-back-staging"))?;
        volumes::stage_handover_inventory(&folder, &present, staging.path())?;
        Some(staging)
    };
    let home = volumes::HfsHome::create(vm::vm_dir_for(id).join(".volume-hfs-home"))?;
    let removed = (|| -> Result<(), String> {
        volumes::hfs_mount(std::path::Path::new(path), home.path())?;
        for relative in &plan.delete_files {
            volumes::hfs_delete(&volumes::guest_path_for(relative)[1..], home.path())?;
        }
        for relative in &plan.delete_directories {
            volumes::hfs_rmdir(&volumes::guest_path_for(relative), home.path())?;
        }
        Ok(())
    })();
    let detached = volumes::hfs_unmount(home.path());
    drop(home);
    run_native_volume_command_phase(
        NativeVolumeFlow::PutBackDelete,
        id,
        path,
        removed,
        detached,
        quarantine_volume,
        || Ok(()),
    )?;

    let applied = (|| -> Result<Vec<String>, String> {
        if let Some(staging) = staging.as_ref() {
            volumes::install_tree_onto_volume(staging.path(), std::path::Path::new(path))?;
        }
        Ok(plan.copy_files)
    })();
    let closed_status = std::cell::RefCell::new(None);
    let written = run_native_volume_command_phase(
        NativeVolumeFlow::PutBackCopy,
        id,
        path,
        applied,
        Ok(()),
        quarantine_volume,
        || {
            *closed_status.borrow_mut() = volume_verb(
                state,
                id,
                rpc_client::METHOD_VOLUME_WINDOW_CLOSE,
                path,
                None,
            )?;
            Ok(())
        },
    )?;
    if let Some(status) = closed_status.into_inner() {
        if !status.ok && !matches!(status.outcome.as_str(), volumes::OUTCOME_ALREADY) {
            return Ok(status.into());
        }
    }
    record.retained_handover_dir = None;
    record.retained_baseline_sha256 = None;
    record.attach_at_start = true;
    vm::replace_writable_volume(id, &record)?;
    let _ = std::fs::remove_dir_all(&folder);
    let mut result = volumes::VolumeActionResult::offline(path);
    result.volume_name = record.label;
    result.files = written;
    result.message =
        "The saved changes are on the disk, and the disk is back on the Mac.".to_string();
    Ok(result)
    })
}

#[tauri::command]
fn reveal_volume_folder(folder: String) -> Result<(), String> {
    let path = std::path::PathBuf::from(&folder);
    if !path.is_dir() {
        return Err("That folder is no longer there.".to_string());
    }
    #[cfg(target_os = "macos")]
    {
        std::process::Command::new("/usr/bin/open")
            .arg(&path)
            .status()
            .map_err(|e| format!("Could not open the folder: {}", e))?;
        Ok(())
    }
    #[cfg(not(target_os = "macos"))]
    Err("Opening a folder is currently supported on macOS only.".to_string())
}

#[tauri::command]
fn set_newworld_media(id: String, path: String, state: State<AppState>) -> Result<(), String> {
    let running = state.running.lock().map_err(|e| e.to_string())?;
    if running.contains_key(&id) {
        return Err("Shut down this Mac before replacing its boot media.".into());
    }
    let profile = vm::get_profile(&id)?;
    if profile.machine_target != "newworld" {
        return Err("This command is only valid for a New World Mac".to_string());
    }

    // Fail before an expensive preflight and, more importantly, before changing any manifest
    // state. Installer/installed VMs point at their durable combined disk, not replaceable source
    // media; its partition-role fields cannot describe an arbitrary replacement file.
    if profile.has_persistent_newworld_disk() {
        return Err(
            "This Mac owns a writable install disk; replacing source media would disconnect its installed system. Use Backup Disk or create another Mac instead."
                .to_string(),
        );
    }
    run_newworld_preflight(&path, Some(&media_rom_env(&resolve_profile_rom(&profile, Some(&path))?)?))?;
    vm::set_newworld_media_source(&id, path)
}

#[tauri::command]
fn get_vm_prefs(id: String) -> Result<Vec<prefs::PrefEntry>, String> {
    let vm_dir = vm::vm_dir_for(&id);
    let prefs_path = vm_dir.join("prefs");
    let pf = prefs::load_prefs(&prefs_path)?;
    Ok(pf.entries)
}

#[tauri::command]
fn get_vde_host_status(id: String, displayed: String) -> Result<Option<vde_setup::HostStatus>, String> {
    let pf = prefs::load_prefs(&vm::vm_dir_for(&id).join("prefs"))?;
    Ok(vde_setup::checked_host_status(&pf.get_all("ether"), &displayed))
}

#[tauri::command]
fn add_vm_disk(
    id: String,
    path: String,
    is_cdrom: bool,
    state: State<AppState>,
) -> Result<(), String> {
    let running = state.running.lock().map_err(|e| e.to_string())?;
    if running.contains_key(&id) {
        return Err("Shut down this Mac before attaching disks or CDs.".into());
    }
    let _storage = vm::lock_storage(&id)?;
    if vm::get_profile(&id)?.machine_target == "newworld" {
        return Err(
            "NewWorld storage is managed as one immutable boot-media source. Use Replace Media."
                .to_string(),
        );
    }
    let vm_dir = vm::vm_dir_for(&id);
    let prefs_path = vm_dir.join("prefs");
    let mut pf = prefs::load_prefs(&prefs_path)?;
    vm::require_reference_not_foreign(&id, std::path::Path::new(&path))?;
    let key = if is_cdrom { "cdrom" } else { "disk" };
    pf.add(key, &path);
    prefs::save_prefs(&prefs_path, &pf)?;
    vm::sync_profile_from_prefs(&id)
}

#[tauri::command]
async fn resize_disk(
    id: String,
    path: String,
    size_gb: f64,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), String> {
    let _ = &state;
    run_stopped_vm_op(
        app,
        "Resize disk",
        id,
        "Shut down this Mac before resizing its disk.",
        "Wait for startup to finish before resizing this Mac's disk.",
        "Wait for the current disk operation on this Mac to finish before resizing its disk.",
        move |vm_id| vm::resize_declared_disk(vm_id, std::path::Path::new(&path), size_gb),
    )
    .await
}

/// Current size of a disk image, so the resize prompt can state what it is growing from.
#[tauri::command]
fn disk_size_gb(path: String) -> Result<f64, String> {
    let bytes = std::fs::metadata(&path)
        .map_err(|e| format!("Could not read {}: {}", path, e))?
        .len();
    Ok(bytes as f64 / (1024.0 * 1024.0 * 1024.0))
}

#[tauri::command]
fn remove_vm_disk(id: String, index: usize, state: State<AppState>) -> Result<(), String> {
    let running = state.running.lock().map_err(|e| e.to_string())?;
    if running.contains_key(&id) {
        return Err("Shut down this Mac before removing a disk.".into());
    }
    let _storage = vm::lock_storage(&id)?;
    if vm::get_profile(&id)?.machine_target == "newworld" {
        return Err(
            "NewWorld storage is managed as one immutable boot-media source. Use Replace Media."
                .to_string(),
        );
    }
    let vm_dir = vm::vm_dir_for(&id);
    let prefs_path = vm_dir.join("prefs");
    let mut pf = prefs::load_prefs(&prefs_path)?;
    let disks: Vec<_> = pf
        .entries
        .iter()
        .enumerate()
        .filter(|(_, e)| e.key == "disk")
        .map(|(i, _)| i)
        .collect();
    if index < disks.len() {
        pf.entries.remove(disks[index]);
        prefs::save_prefs(&prefs_path, &pf)?;
        vm::sync_profile_from_prefs(&id)?;
    }
    Ok(())
}

/// A user-confirmed reset or retry. The running-map reservation closes the
/// check/launch race; the reset owner independently takes the actual bundle lease.
#[tauri::command]
fn reset_native_nvram(id: String, state: State<AppState>) -> Result<nvram_reset::ResetResult, String> {
    let running = state.running.lock().map_err(|e| e.to_string())?;
    if running.contains_key(&id) {
        return Err("Shut down this Mac before resetting PRAM.".into());
    }
    reset_stopped_native_nvram(&id)
}
fn format_interrupted_nvram_reset_error(detail: &str) -> String {
    format!(
        "A PRAM reset was interrupted. This Mac's previous settings are preserved. \
        Retry Reset PRAM... in this Mac's Mac Settings -> PRAM to resume it. \
        If it still cannot finish, keep this Mac's files for inspection.\n\nDetails: {detail}"
    )
}

fn reset_stopped_native_nvram(id: &str) -> Result<nvram_reset::ResetResult, String> {
    // Validate the exact library profile before constructing a bundle path.
    vm::get_profile(id)?;
    let outcome = match nvram_reset::pending_nonce(id)? {
        Some(nonce) => nvram_reset::resume(id, &nonce),
        None => nvram_reset::start(id),
    };
    outcome.map_err(|detail| {
        if nvram_reset::pending_nonce(id).ok().flatten().is_some() {
            format_interrupted_nvram_reset_error(&detail)
        } else { detail }
    })
}

const HOSTED_OPENGL_ENV: &str = "NS_OPENGL_SPIKE";

fn require_hosted_opengl_profile_for_host(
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
        || profile.os_target.as_deref().is_some_and(|target| target != "macos922")
        || !is_hosted_opengl_display
    {
        return Err("Hosted OpenGL requires an installed Mac OS 9.2.2 Mac with Coherent Memory and Standard Display or SheepStation Display on Apple silicon.".into());
    }
    Ok(())
}

fn require_hosted_opengl_profile(profile: &VmProfile) -> Result<(), String> {
    require_hosted_opengl_profile_for_host(
        profile,
        cfg!(all(target_os = "macos", target_arch = "aarch64")),
    )
}

fn apply_hosted_opengl_env(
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

fn verify_hosted_opengl_setting(
    profile: &VmProfile,
    binding: Option<&vm::MediaRom>,
    enabled: bool,
) -> Result<(), String> {
    let rom = binding.filter(|rom| rom.family == "v02.28")
        .ok_or("Hosted OpenGL requires the universal Mac OS 9.2.2 ROM (v02.28).")?;
    let disk = media_rom_source(profile)?;
    let partition = if profile.is_native_separate_newworld() {
        rom.partition_index
    } else {
        profile.active_boot_partition
    }.ok_or("Hosted OpenGL needs a verified startup partition.")?;

    // The resolved ROM must name this exact startup partition. A standalone ROM
    // or a ROM extracted from a second System Folder cannot prove which library will load.
    let source = std::fs::canonicalize(&rom.source_path).ok();
    if rom.partition_index != Some(partition) || source.is_none() || source != std::fs::canonicalize(disk).ok() {
        return Err("Use the ROM discovered on this Mac's startup partition for Hosted OpenGL.".into());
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

fn require_no_suspended_snapshot_for_adapter_change(id: &str) -> Result<(), String> {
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

fn set_graphics_adapter_stopped_with_lock(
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

fn set_graphics_adapter_stopped(
    id: &str,
    value: &str,
    remember: Option<bool>,
) -> Result<vm::VmProfile, String> {
    let adapter = vm::GraphicsAdapter::parse(value)?;
    let storage = vm::lock_storage(id)?;
    set_graphics_adapter_stopped_with_lock(id, adapter, remember, &storage)
}

// Both Display settings and the pre-start choice use the same stopped/storage
// admission. Persist adapter and Remember together while the launch map is held;
// a choice never hot-swaps an active PCI topology or skips resolution consent.
fn apply_graphics_adapter(id: &str, value: &str, remember: Option<bool>, state: &AppState) -> Result<(), String> {
    let adapter = vm::GraphicsAdapter::parse(value)?;
    let running = state.running.lock().map_err(|e| e.to_string())?;
    if running.contains_key(id) {
        return Err("Shut down this Mac before changing its graphics adapter.".to_string());
    }
    let storage = vm::lock_storage(id)?;
    set_graphics_adapter_stopped_with_lock(id, adapter, remember, &storage)?;
    Ok(())
}

#[tauri::command]
fn choose_start_graphics(id: String, adapter: String, remember: bool, state: State<AppState>) -> Result<(), String> {
    apply_graphics_adapter(&id, &adapter, Some(remember), &state)
}

#[tauri::command]
fn update_vm_setting(
    id: String,
    key: String,
    value: String,
    state: State<AppState>,
) -> Result<(), String> {
    update_vm_setting_for_state(&id, &key, &value, &state)
}

fn update_vm_setting_for_state(
    id: &str,
    key: &str,
    value: &str,
    state: &AppState,
) -> Result<(), String> {
    if key == "extfs" {
        return Err(
            "Use the Shared Folder control so the host directory can be checked safely."
                .to_string(),
        );
    }
    if key == "name" {
        let trimmed = value.trim();
        if trimmed.is_empty() {
            return Err("Mac name cannot be empty.".to_string());
        }
        if trimmed.chars().any(|c| c.is_control()) {
            return Err("Mac name cannot contain control characters.".to_string());
        }
        let (is_running, live_title) = {
            let running = state.running.lock().map_err(|e| e.to_string())?;
            let is_running = running.contains_key(id);
            let _storage = if is_running {
                None
            } else {
                Some(vm::lock_storage(id)?)
            };
            let os_version = vm::get_profile(id).ok().and_then(|p| p.os_version);
            vm::rename_profile(id, trimmed)?;
            let live_title = if let Some(os) = os_version.as_deref() {
                format!("{} — {}", os, trimmed)
            } else {
                trimmed.to_string()
            };
            (is_running, live_title)
        };
        if is_running {
            for attempt in 0..5 {
                match with_borrowed_rpc(state, id, |client| client.set_window_title(&live_title)) {
                    Ok(_) => break,
                    Err(err) if err.contains("busy") && attempt < 4 => {
                        std::thread::sleep(std::time::Duration::from_millis(25));
                    }
                    Err(_) => break,
                }
            }
            push_guest_name_for_vm(state, id, trimmed);
        }
        return Ok(());
    }
    if key == "description" {
        return vm::update_metadata(id, |vm| vm.description = Some(value.to_string()));
    }
    if key == "graphics_adapter" {
        return apply_graphics_adapter(id, value, None, state);
    }
    if key == "hosted_opengl" {
        let enabled = match value {
            "true" => true,
            "false" => false,
            _ => return Err("Hosted OpenGL must be true or false.".into()),
        };
        let running = state.running.lock().map_err(|e| e.to_string())?;
        if running.contains_key(id) {
            return Err("Shut down this Mac before changing Hosted OpenGL.".into());
        }
        let _storage = vm::lock_storage(id)?;
        let profile = vm::get_profile(id)?;
        if profile.hosted_opengl == enabled {
            return Ok(());
        }
        if enabled {
            require_hosted_opengl_profile(&profile)?;
        }
        let other_running_ids = running.keys().cloned().collect::<Vec<_>>();
        check_disk_not_in_use_by_ids(id, &profile, &other_running_ids)?;
        let binding = resolve_profile_rom(&profile, None)?;
        verify_hosted_opengl_setting(&profile, Some(&binding), enabled)?;
        return vm::update_metadata(id, |vm| vm.hosted_opengl = enabled);
    }
    if key == "graphics_choice_remembered" {
        let remember = match value {
            "true" => true, "false" => false,
            _ => return Err("Remember graphics choice must be true or false.".into()),
        };
        let running = state.running.lock().map_err(|e| e.to_string())?;
        if running.contains_key(id) { return Err("Shut down this Mac before changing its startup graphics choice.".into()); }
        let _storage = vm::lock_storage(id)?;
        return vm::update_metadata(id, |vm| vm.graphics_choice_remembered = remember);
    }
    if key == "native_nvram" {
        let on = match value {
            "on" => true,
            "off" => false,
            _ => return Err("Remember PRAM settings must be 'on' or 'off'.".to_string()),
        };
        // Hold the running map for the whole transition so no launch can start between the
        // stopped check and the manifest/store change (lock_storage also refuses a live lease).
        let running = state.running.lock().map_err(|e| e.to_string())?;
        if running.contains_key(id) {
            return Err("Shut down this Mac before changing Remember PRAM settings.".to_string());
        }
        vm::set_native_nvram(id, on)?;
        drop(running);
        return Ok(());
    }
    if key == "machine_type" {
        let parsed = machine_type::parse_setting(value)?;
        return vm::set_machine_type(id, parsed);
    }
    if key == "system_architecture" {
        // #2871: manifest-owned like Virtual Memory; read at launch, so locked while running.
        let running = state.running.lock().map_err(|e| e.to_string())?;
        if running.contains_key(id) {
            return Err("Shut down this Mac before changing its system architecture.".to_string());
        }
        let parsed = system_architecture::parse_setting(value)?;
        if parsed.as_deref() == Some(system_architecture::NEWCLASSIC) && vm::get_profile(id)?.hosted_opengl {
            return Err("Turn off Hosted OpenGL before switching to New Classic.".into());
        }
        let result = vm::set_system_architecture(id, parsed);
        drop(running);
        return result;
    }
    if key == "unclassic" {
        let enabled = match value {
            "on" => true,
            "off" => false,
            _ => return Err("Choose On or Off for UnClassic.".into()),
        };
        let running = state.running.lock().map_err(|e| e.to_string())?;
        if running.contains_key(id) {
            return Err("Shut down this Mac before changing UnClassic.".into());
        }
        {
            let in_flight = state
                .launches_in_flight
                .lock()
                .map_err(|e| e.to_string())?;
            if in_flight.contains(id) {
                return Err(
                    "Wait for this Mac to finish starting before changing UnClassic.".into(),
                );
            }
        }
        let _storage = vm::lock_storage(id)?;
        let profile = vm::get_profile(id)?;
        if !enabled {
            if profile.unclassic.is_some() {
                return vm::update_metadata(id, |p| {
                    if let Some(installation) = &mut p.unclassic {
                        installation.enabled = false;
                    }
                });
            }
            return Ok(());
        }
        if !unclassic_mac::eligible_profile(&profile) {
            return Err(
                "UnClassic requires an installed Mac OS 9.2.2 New World Mac using Coherent Memory."
                    .into(),
            );
        }
        if profile.ram_mb < unclassic_mac::MIN_UNCLASSIC_RAM_MB {
            return Err(format!(
                "UnClassic requires at least {} MB of Mac Memory (this Mac has {} MB). Increase Mac Memory first.",
                unclassic_mac::MIN_UNCLASSIC_RAM_MB,
                profile.ram_mb
            ));
        }
        if profile.unclassic.is_some() {
            unclassic_mac::require_runtime_available()?;
            return vm::update_metadata(id, |p| {
                if let Some(installation) = &mut p.unclassic {
                    installation.enabled = true;
                }
            });
        }
        let installation = unclassic_mac::install()?;
        return vm::update_metadata(id, |p| {
            p.unclassic = Some(installation.clone());
        });
    }
    if key == "guest_virtual_memory" {
        let running = state.running.lock().map_err(|e| e.to_string())?;
        if running.contains_key(id) {
            return Err("Shut down this Mac before changing Virtual Memory.".to_string());
        }
        let result = set_guest_virtual_memory(id, value);
        drop(running);
        return result;
    }
    if key == "host_3d_backend" {
        let backend = match value {
            "auto" => None,
            "cpu" => Some("cpu".to_string()),
            _ => return Err("Host 3D renderer must be 'auto' or 'cpu'.".to_string()),
        };
        let running = state.running.lock().map_err(|e| e.to_string())?;
        if running.contains_key(id) {
            return Err("Shut down this Mac before changing its host 3D renderer.".to_string());
        }
        let _storage = vm::lock_storage(id)?;
        let profile = vm::get_profile(id)?;
        let resolved_adapter = vm::resolve_graphics_adapter(&profile)?;
        if profile.machine_target != "newworld" || resolved_adapter != vm::GraphicsAdapter::Rage128 {
            return Err(
                "Host 3D rendering is available only for the ATI Rage 128 Pro Ps adapter."
                    .to_string(),
            );
        }
        return vm::update_metadata(id, |vm| vm.host_3d_backend = backend.clone());
    }
    if key == "disk_transfer_mode" {
        let mode = match value {
            "auto" => None,
            "dma" | "cd-dma" | "pio" => Some(value.to_string()),
            _ => {
                return Err(
                    "Disk transfer mode must be 'auto', 'dma', 'cd-dma', or 'pio'.".to_string(),
                )
            }
        };
        let running = state.running.lock().map_err(|e| e.to_string())?;
        if running.contains_key(id) {
            return Err("Shut down this Mac before changing its disk transfer mode.".to_string());
        }
        let _storage = vm::lock_storage(id)?;
        let profile = vm::get_profile(id)?;
        if profile.machine_target != "newworld" {
            return Err(
                "Disk transfer mode is available only for New World Macs using the KeyLargo ATA bus."
                    .to_string(),
            );
        }
        return vm::update_metadata(id, |vm| vm.disk_transfer_mode = mode.clone());
    }
    if key == "ati_graphics" {
        let enabled = match value {
            "true" => true,
            "false" => false,
            _ => return Err("ATI graphics must be 'true' or 'false'.".to_string()),
        };
        let running = state.running.lock().map_err(|e| e.to_string())?;
        if running.contains_key(id) {
            return Err("Shut down this Mac before changing ATI graphics.".to_string());
        }
        let storage = vm::lock_storage(id)?;
        let profile = vm::get_profile(id)?;
        if profile.machine_target != "newworld" {
            return Err("ATI Rage 128 graphics is available only for NewWorld Macs.".to_string());
        }
        // Store hardware intent in the manifest through the single typed adapter transition so
        // toggling legacy `ati_graphics` clears any prior `"sheepstation"` or `"r100"` selection,
        // enforces the Hosted OpenGL and Suspended-snapshot guards, and preserves geometries.
        let target = if enabled {
            vm::GraphicsAdapter::Rage128
        } else {
            vm::GraphicsAdapter::Default
        };
        set_graphics_adapter_stopped_with_lock(id, target, None, &storage)?;
        return Ok(());
    }
    if key == "auto_confirm_repair" {
        let enabled = match value {
            "true" => true,
            "false" => false,
            _ => return Err("Auto-confirm disk repair must be 'true' or 'false'.".to_string()),
        };
        let running = state.running.lock().map_err(|e| e.to_string())?;
        if running.contains_key(id) {
            return Err("Shut down this Mac before changing disk repair confirmation.".to_string());
        }
        let _storage = vm::lock_storage(id)?;
        // Manifest-owned like ati_graphics, not a prefs key: the emulator reads this from its
        // own launch env (NS_AUTO_CONFIRM_REPAIR), not from the prefs file, and only at launch.
        return vm::update_metadata(id, |vm| vm.auto_confirm_repair = Some(enabled));
    }
    if key == "printer_open_preview" {
        let enabled = match value {
            "true" => true,
            "false" => false,
            _ => return Err("Open in Preview setting must be 'true' or 'false'.".to_string()),
        };
        // Hold `state.running` across metadata persistence so a running VM cannot exit
        // and drop its StorageLock in between (matches live `frameskip` below).
        let is_running = {
            let running = state.running.lock().map_err(|e| e.to_string())?;
            let is_running = if let Some(vm) = running.get(id) {
                if let Some(watcher) = vm.printer_watcher.as_ref() {
                    watcher.set_open_preview(enabled);
                }
                true
            } else {
                false
            };
            let _storage = if is_running {
                None
            } else {
                Some(vm::lock_storage(id)?)
            };
            vm::update_metadata(id, |vm| vm.printer_open_preview = Some(enabled))?;
            is_running
        };
        if is_running {
            push_guest_status_snapshot_for_vm(state, id);
        }
        return Ok(());
    }
    validate_vm_setting_value(key, value)?;
    let is_running = {
        let running = state.running.lock().map_err(|e| e.to_string())?;
        let is_running = running.contains_key(id);
        if key != "frameskip" && key != "ramsize" && key != "cpuspeed" && is_running {
            return Err(format!("Shut down this Mac before changing {}.", key));
        }
        // A live frameskip or next-start ramsize edit is already covered by the retained
        // running lease; every stopped prefs write acquires custody before touching its first byte.
        let _storage = if is_running {
            None
        } else {
            Some(vm::lock_storage(id)?)
        };
        let bundle = vm::vm_dir_for(id);
        crate::manifest_store::require_settled(bundle.parent().ok_or("Missing library parent")?)?;
        vm::require_no_policy_marker(&vm::vm_dir_for(id))?;
        let profile = vm::get_profile(id)?;
        if key == "ethernet_adapter" && value == "host-call"
            && !host_call_supported(
                &profile,
                profile.media_rom.as_ref().map(|rom| rom.family.as_str()),
                profile.rom_override.as_deref().unwrap_or("").is_empty(),
            )
        {
            return Err(HOST_CALL_REFUSAL.into());
        }
        let is_r100 = matches!(
            vm::resolve_graphics_adapter(&profile),
            Ok(vm::GraphicsAdapter::R100)
        ) || profile.r100_graphics;
        validate_display_setting_combination(
            key,
            value,
            is_r100,
            None,
        )?;
        if profile.machine_target == "newworld" && vm::is_newworld_profile_owned_pref(key) {
            return Err(format!(
                "'{}' is owned by the NewWorld launch profile and cannot be edited directly",
                key
            ));
        }
        let vm_dir = vm::vm_dir_for(id);
        let prefs_path = vm_dir.join("prefs");
        let mut pf = prefs::load_prefs(&prefs_path)?;
        if key == SHEEPSSL_PREF {
            check_sheepssl_enable(value, &pf, sheepssl_engine_built)?;
        }
        if key == SHEEPSSL_SIMPLIFY_PREF {
            check_sheepssl_simplify_enable(value, &pf, sheepssl_simplify_engine_built)?;
        }
        if key == "ramsize" && profile.machine_target == "newworld" {
            let mut proposed = prefs::PrefsFile::parse("");
            proposed.set("ramsize", value);
            let bytes = proposed.get_int("ramsize").ok_or("Invalid Mac memory size")?;
            ram_policy::validate_saved(&profile, bytes)?;
        }
        apply_vm_setting_policy(&mut pf, &profile.machine_target, key, value);
        prefs::save_prefs(&prefs_path, &pf)?;
        vm::sync_profile_from_prefs(id)?;
        is_running
    };
    if is_running && key == "ramsize" {
        push_guest_status_snapshot_for_vm(state, id);
    }
    Ok(())
}

#[tauri::command]
fn set_startup_sound(
    id: String,
    path: Option<String>,
    state: State<AppState>,
) -> Result<VmProfile, String> {
    let running = state.running.lock().map_err(|error| error.to_string())?;
    if running.contains_key(&id) {
        return Err("Shut down this Mac before changing its startup sound.".to_string());
    }
    drop(running);
    vm::set_startup_sound(&id, path.as_deref())
}

#[tauri::command]
fn use_default_startup_sound(id: String, state: State<AppState>) -> Result<VmProfile, String> {
    let running = state.running.lock().map_err(|error| error.to_string())?;
    if running.contains_key(&id) {
        return Err("Shut down this Mac before changing its startup sound.".to_string());
    }
    drop(running);
    vm::use_default_startup_sound(&id)
}

/// Store a SheepSSL choice (`auto`, `on` or `off`) for a shut-down Mac: the acceptance seam's
/// writer. It applies the same validation, enable check and prefs policy as Mac Settings, under
/// the Mac's storage lock (which refuses a Mac with a live launch lease).
fn set_sheepssl_stopped(id: &str, choice: &str) -> Result<VmProfile, String> {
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
fn set_sheepssl_simplify_stopped(id: &str, choice: &str) -> Result<VmProfile, String> {
    validate_vm_setting_value(SHEEPSSL_SIMPLIFY_PREF, choice)?;
    let _storage = vm::lock_storage(id)?;
    let profile = vm::get_profile(id)?;
    let prefs_path = vm::vm_dir_for(id).join("prefs");
    let mut pf = prefs::load_prefs(&prefs_path)?;
    check_sheepssl_simplify_enable(choice, &pf, sheepssl_simplify_engine_built)?;
    apply_vm_setting_policy(&mut pf, &profile.machine_target, SHEEPSSL_SIMPLIFY_PREF, choice);
    prefs::save_prefs(&prefs_path, &pf)?;
    vm::sync_profile_from_prefs(id)?;
    vm::get_profile(id)
}

fn apply_vm_setting_policy(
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
    if key == "ramsize" { pf.remove_all(key); }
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

const EXTFS_MAX_PATH_BYTES: usize = 1024;
const EXTFS_GUEST_CHILD_HEADROOM: usize = 64;

#[derive(serde::Serialize)]
#[serde(rename_all = "camelCase")]
struct SharedFolderSetting {
    connected: bool,
    path: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, serde::Serialize)]
#[serde(rename_all = "camelCase")]
struct SharedFolderRoot {
    path: String,
    label: Option<String>,
    read_only: bool,
    live_mounted: bool,
    cnid: Option<u32>,
    open_handles: i32,
}

// The engine announces its private inbox at startup, before Finder can confirm
// a fresh installation. Provision an empty session then, but do not expose its
// token or accept any actions until the installed role has been committed.
fn prepare_guest_inbox(profile: &VmProfile, prefs: &prefs::PrefsFile) -> bool {
    profile.is_native_separate_newworld()
        && (profile.is_installed_newworld()
            || (profile.newworld_boot_role.as_deref() == Some(vm::NEWWORLD_BOOT_TARGET_PENDING)
                && profile.system_disk_import.is_none()))
        && native_target::NativeTarget::declared(profile.os_target.as_deref())
            == Ok(native_target::NativeTarget::MacOs922)
        && guest_inbox_shares_disconnected(prefs)
}

fn guest_inbox_shares_disconnected(prefs: &prefs::PrefsFile) -> bool {
    // Additional roots work without a primary folder, including read-only roots.
    // Unknown specifications must not grant access to the private inbox either.
    matches!(prefs.get_all("extfs").as_slice(), ["false"] | ["/dev/null"])
        && prefs.get_all("extfs_root").is_empty()
}

fn parse_extfs_root_spec(spec: &str) -> Option<(Option<String>, String, bool)> {
    let mut rest = spec.trim();
    let read_only = if let Some(after_ro) = rest.strip_prefix("ro:") {
        rest = after_ro;
        true
    } else {
        false
    };
    if rest.starts_with('/') {
        return Some((None, rest.to_string(), read_only));
    }
    let (label, path) = rest.split_once('=')?;
    if !path.starts_with('/') {
        return None;
    }
    let clean_label = (!label.is_empty()).then(|| label.to_string());
    Some((clean_label, path.to_string(), read_only))
}

fn format_extfs_root_spec(
    path: &Path,
    label: Option<&str>,
    read_only: bool,
) -> Result<String, String> {
    let path_str = path.to_string_lossy();
    if !path_str.starts_with('/') || path_str.contains('\n') || path_str.contains('\r') || path_str.contains('\0') {
        return Err("Shared folder path must be an absolute path without control characters.".into());
    }
    let clean_label = label
        .map(|s| {
            s.trim()
                .chars()
                .map(|c| {
                    if matches!(c, ':' | '=' | '/') || c.is_control() {
                        '-'
                    } else {
                        c
                    }
                })
                .collect::<String>()
        })
        .filter(|s| !s.is_empty());
    let mut out = String::new();
    if read_only {
        out.push_str("ro:");
    }
    if let Some(lbl) = clean_label {
        out.push_str(&lbl);
        out.push('=');
    }
    out.push_str(&path_str);
    Ok(out)
}

fn preflight_shared_folder(path: &Path) -> Result<std::path::PathBuf, String> {
    preflight_shared_folder_with_mode(path, false)
}

fn preflight_shared_folder_with_mode(
    path: &Path,
    read_only: bool,
) -> Result<std::path::PathBuf, String> {
    use std::io::Write;
    use std::os::unix::ffi::OsStrExt;

    let canonical = path.canonicalize().map_err(|e| {
        format!(
            "Shared folder '{}' is missing or inaccessible: {}",
            path.display(),
            e
        )
    })?;
    if !canonical.is_dir() {
        return Err(format!(
            "Shared folder '{}' is not a directory.",
            canonical.display()
        ));
    }
    if canonical.as_os_str().as_bytes().len() + EXTFS_GUEST_CHILD_HEADROOM >= EXTFS_MAX_PATH_BYTES {
        return Err(format!(
            "Shared folder path is too long for Mac OS file exchange ({} bytes; keep at least {} bytes below the {}-byte ExtFS limit).",
            canonical.as_os_str().as_bytes().len(),
            EXTFS_GUEST_CHILD_HEADROOM,
            EXTFS_MAX_PATH_BYTES,
        ));
    }
    std::fs::read_dir(&canonical).map_err(|e| {
        format!(
            "Shared folder '{}' cannot be read: {}",
            canonical.display(),
            e
        )
    })?;

    if read_only {
        return Ok(canonical);
    }

    let probe_name = format!(
        ".siliconsheep-write-probe-{}-{}",
        std::process::id(),
        std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap_or_default()
            .as_nanos()
    );
    let probe = canonical.join(probe_name);
    let probe_result = (|| -> Result<(), String> {
        let mut file = std::fs::OpenOptions::new()
            .write(true)
            .create_new(true)
            .open(&probe)
            .map_err(|e| {
                format!(
                    "Shared folder '{}' is not writable: {}",
                    canonical.display(),
                    e
                )
            })?;
        file.write_all(b"SheepStation shared-folder preflight\n")
            .and_then(|_| file.sync_all())
            .map_err(|e| format!("Could not verify shared-folder writes: {}", e))?;
        Ok(())
    })();
    let cleanup_result = if probe.exists() {
        std::fs::remove_file(&probe).map_err(|e| {
            format!(
                "Shared-folder write probe could not be removed '{}': {}",
                probe.display(),
                e
            )
        })
    } else {
        Ok(())
    };
    probe_result?;
    cleanup_result?;
    Ok(canonical)
}

fn set_shared_folder_impl(id: &str, path: Option<&Path>) -> Result<SharedFolderSetting, String> {
    let _storage = vm::lock_storage(id)?;
    let prefs_path = vm::vm_dir_for(id).join("prefs");
    let mut pf = prefs::load_prefs(&prefs_path)?;
    let canonical = match path {
        Some(path) => Some(preflight_shared_folder(path)?),
        None => None,
    };
    pf.remove("extfs");
    if let Some(path) = canonical.as_ref() {
        pf.set("extfs", &path.to_string_lossy());
    } else {
        // SheepShaver's Unix platform default is extfs=/ when this preference is
        // absent.  Persist an explicit false so Disconnect cannot silently expose
        // the host root again on the next launch.
        pf.set("extfs", "false");
    }
    prefs::save_prefs(&prefs_path, &pf)?;
    vm::sync_profile_from_prefs(id)?;
    Ok(SharedFolderSetting {
        connected: canonical.is_some(),
        path: canonical.map(|path| path.to_string_lossy().into_owned()),
    })
}

fn ensure_shared_folder_change_allowed(running: bool) -> Result<(), String> {
    if running {
        Err("Shut down this Mac before changing its shared folder.".into())
    } else {
        Ok(())
    }
}

// The caller selects an immutable host snapshot. The existing optical path owns
// preflight, RPC and manifest rollback. A stale picker can never target a new run.
#[tauri::command]
async fn guest_depot(
    id: String, token: String, source: Option<String>, kind: guest_services::Disc,
    update_source: Option<guest_services::UpdateSource>,
    expected_run_id: Option<u64>, app: tauri::AppHandle,
) -> Result<(), String> {
    tauri::async_runtime::spawn_blocking(move || {
        let state = app.state::<AppState>();
        let (service, initial_run) = {
            let running = state.running.lock().map_err(|e| e.to_string())?;
            let current = running.get(&id).ok_or("Start this Mac first.")?;
            (current.guest_services.clone().ok_or("Start this Mac first.")?,
             current.run_id.load(Ordering::Acquire))
        };
        let disc = service.lock().map_err(|e| e.to_string())?.authorize(&token, kind)?;
        let path = disc.to_str().ok_or("Invalid service path")?;
        // Parse the immutable snapshot before reserving this Mac's drive or RPC client.
        let bytes = match (update_source, source.as_deref(), kind) {
            (Some(channel), None, guest_services::Disc::Updates) => Some(channel.read()?),
            (Some(_), _, _) => return Err("Choose one Sheep Updates source.".into()),
            (None, local, _) => local.map(|path| kind.read(Path::new(path)))
                .transpose().map_err(|e| e.to_string())?,
        };
        // Live root additions use this same per-Mac lease. Do not hold the global
        // running map or the status reader's session mutex over fsync or optical RPC.
        with_vm_storage_lease(&state, &id, |_| {
            with_borrowed_rpc(&state, &id, |client| {
                // Re-read drive occupancy after borrowing the sole live connection.
                // Another optical command could have won while the picker was open.
                let profile = vm::get_profile(&id)?;
                if !profile.is_installed_newworld() {
                    return Err("Wait for Mac OS installation to finish.".into());
                }
                if bytes.is_some() {
                    let pf = prefs::load_prefs(&vm::vm_dir_for(&id).join("prefs"))?;
                    if !guest_inbox_shares_disconnected(&pf) {
                        return Err("Disconnect Shared Folders before inserting a private disc.".into());
                    }
                    if profile.runtime_optical_media.is_some() || profile.exchange_disk.is_some() {
                        return Err("Eject the current disc or disconnect the removable disk first.".into());
                    }
                } else if profile.runtime_optical_media.as_deref() != Some(path) {
                    return Err("The selected disc is no longer in the drive.".into());
                }
                let inserting = bytes.is_some();
                let check_run = || {
                    let running = state.running.lock().map_err(|e| e.to_string())?;
                    let current = running.get(&id).ok_or("Guest session changed.")?;
                    if current.run_id.load(Ordering::Acquire) != initial_run {
                        return Err("Guest session changed.".into());
                    }
                    if !current.guest_services.as_ref().is_some_and(|s| Arc::ptr_eq(s, &service)) {
                        return Err("Guest session changed.".to_string());
                    }
                    if let Some(reason) =
                        guest_depot_insert_refusal(inserting, current.unclassic_disk_attached)
                    {
                        return Err(reason.to_string());
                    }
                    if let Some(expected) = expected_run_id {
                        if !first_disc_allowed(&profile, expected, current.run_id.load(Ordering::Acquire)) {
                            return Err("Setup changed. Choose a disc in Guest Services.".into());
                        }
                    }
                    Ok(current.rom_selection.clone())
                };
                check_run()?;
                service.lock().map_err(|e| e.to_string())?.authorize(&token, kind)?;
                if let Some(data) = bytes {
                    guest_services::stage_and_insert(&disc, &data, || {
                        let rom = check_run()?;
                        service.lock().map_err(|e| e.to_string())?.authorize(&token, kind)?;
                        let authorize = || {
                            service.lock().map_err(|e| e.to_string())?.authorize(&token, kind)?;
                            check_run().map(|_| ())
                        };
                        insert_runtime_optical_impl(&id, path, Some(client), rom.as_ref(),
                            Some(OpticalGuard::Private(&authorize))).map(|_| ())
                    })
                } else {
                    eject_runtime_optical_impl(&id, Some(client))?;
                    let _ = std::fs::remove_file(&disc);
                    Ok(())
                }
            })?.ok_or_else(|| "Guest session changed.".to_string())
        })
    }).await.map_err(|e| format!("Guest disc task failed: {e}"))?
}

#[tauri::command]
async fn guest_services_status(
    id: String,
    action: Option<String>,
    token: Option<String>,
    folder: Option<String>,
    state: State<'_, AppState>,
) -> Result<Option<guest_services::Status>, String> {
    let (service, unclassic_disk_attached) = state
        .running
        .lock()
        .map_err(|e| e.to_string())?
        .get(&id)
        .map(|vm| (vm.guest_services.clone(), vm.unclassic_disk_attached))
        .unwrap_or((None, false));
    let Some(service) = service else {
        return if action.is_none() { Ok(None) } else { Err("Guest service unavailable".into()) };
    };
    let profile = vm::get_profile(&id)?;
    if !profile.is_installed_newworld() {
        return if action.is_none() { Ok(None) } else { Err("Wait for Mac OS installation to finish.".into()) };
    }
    let mut session = service.lock().map_err(|e| e.to_string())?;
    let mut status = session.request(action.as_deref(), token.as_deref(), folder.as_deref().map(Path::new))
        .map_err(|e| e.to_string())?;
    let depot = session.disc(guest_services::Disc::Depot);
    let updates = session.disc(guest_services::Disc::Updates);
    let runtime = session.disc(guest_services::Disc::Runtime);
    drop(session);
    let mounted = profile.runtime_optical_media.as_deref().map(Path::new);
    status.depot = mounted == Some(&depot);
    status.updates = mounted == Some(&updates);
    status.runtime = mounted == Some(&runtime);
    status.unclassic_disk_attached = unclassic_disk_attached;
    Ok(Some(status))
}

#[tauri::command]
fn set_shared_folder(
    id: String,
    path: Option<String>,
    state: State<AppState>,
) -> Result<SharedFolderSetting, String> {
    let running = state.running.lock().map_err(|e| e.to_string())?;
    ensure_shared_folder_change_allowed(running.contains_key(&id))?;
    set_shared_folder_impl(&id, path.as_deref().map(Path::new))
}

fn add_shared_folder_root_prefs_impl(
    id: &str,
    path: &Path,
    label: Option<&str>,
    read_only: bool,
    _storage: &vm::StorageLock,
) -> Result<(String, String), String> {
    let canonical = preflight_shared_folder_with_mode(path, read_only)?;
    let canonical_str = canonical.to_string_lossy().into_owned();
    let spec = format_extfs_root_spec(&canonical, label, read_only)?;
    let prefs_path = vm::vm_dir_for(id).join("prefs");
    let mut pf = prefs::load_prefs(&prefs_path)?;
    if let Some(primary) = pf.get("extfs").filter(|s| !s.trim().is_empty() && *s != "false") {
        let primary_canon = Path::new(primary)
            .canonicalize()
            .unwrap_or_else(|_| Path::new(primary).to_path_buf());
        if primary_canon == canonical {
            return Err("That folder is already configured as the primary shared folder.".into());
        }
    }
    for existing in pf.get_all("extfs_root") {
        if let Some((_, existing_path, _)) = parse_extfs_root_spec(existing) {
            let existing_canon = Path::new(&existing_path)
                .canonicalize()
                .unwrap_or_else(|_| Path::new(&existing_path).to_path_buf());
            if existing_canon == canonical {
                return Err("That folder is already in Shared Folders.".into());
            }
        }
    }
    pf.add("extfs_root", &spec);
    prefs::save_prefs(&prefs_path, &pf)?;
    vm::sync_profile_from_prefs(id)?;
    Ok((canonical_str, spec))
}

fn remove_shared_folder_root_prefs_impl(
    id: &str,
    path: &str,
    _storage: &vm::StorageLock,
) -> Result<(), String> {
    let prefs_path = vm::vm_dir_for(id).join("prefs");
    let mut pf = prefs::load_prefs(&prefs_path)?;
    let target_canon = Path::new(path)
        .canonicalize()
        .unwrap_or_else(|_| Path::new(path).to_path_buf());
    pf.entries.retain(|entry| {
        if entry.key != "extfs_root" {
            return true;
        }
        let Some((_, entry_path, _)) = parse_extfs_root_spec(&entry.value) else {
            return entry.value.trim() != path.trim();
        };
        if entry_path == path {
            return false;
        }
        let entry_canon = Path::new(&entry_path)
            .canonicalize()
            .unwrap_or_else(|_| Path::new(&entry_path).to_path_buf());
        entry_canon != target_canon
    });
    prefs::save_prefs(&prefs_path, &pf)?;
    vm::sync_profile_from_prefs(id)?;
    Ok(())
}

#[tauri::command]
fn list_shared_folder_roots(
    id: String,
    state: State<AppState>,
) -> Result<Vec<SharedFolderRoot>, String> {
    let prefs_path = vm::vm_dir_for(&id).join("prefs");
    let pf = prefs::load_prefs(&prefs_path)?;
    let mut roots: Vec<SharedFolderRoot> = pf
        .get_all("extfs_root")
        .into_iter()
        .filter_map(|spec| {
            let (label, path, read_only) = parse_extfs_root_spec(spec)?;
            Some(SharedFolderRoot {
                path,
                label,
                read_only,
                live_mounted: false,
                cnid: None,
                open_handles: 0,
            })
        })
        .collect();

    if let Some(live) = with_borrowed_rpc(&state, &id, |client| client.extfs_list_roots())? {
        for lr in live.roots {
            let lr_canon = Path::new(&lr.path)
                .canonicalize()
                .unwrap_or_else(|_| Path::new(&lr.path).to_path_buf());
            if let Some(item) = roots.iter_mut().find(|r| {
                r.path == lr.path
                    || Path::new(&r.path)
                        .canonicalize()
                        .unwrap_or_else(|_| Path::new(&r.path).to_path_buf())
                        == lr_canon
            }) {
                item.live_mounted = live.mounted;
                item.cnid = Some(lr.cnid);
                item.open_handles = lr.open_handles;
            } else {
                roots.push(SharedFolderRoot {
                    path: lr.path,
                    label: (!lr.name.is_empty()).then_some(lr.name),
                    read_only: lr.read_only,
                    live_mounted: live.mounted,
                    cnid: Some(lr.cnid),
                    open_handles: lr.open_handles,
                });
            }
        }
    }
    Ok(roots)
}

#[tauri::command]
fn add_shared_folder_root(
    id: String,
    path: String,
    label: Option<String>,
    read_only: bool,
    state: State<AppState>,
) -> Result<SharedFolderRoot, String> {
    let (canonical, parsed_label, parsed_ro, reply) =
        with_vm_storage_lease(&state, &id, |storage_lock| {
            let service = state.running.lock().map_err(|e| e.to_string())?
                .get(&id).and_then(|vm| vm.guest_services.clone());
            if let Some(service) = service {
                let profile = vm::get_profile(&id)?;
                service.lock().map_err(|e| e.to_string())?
                    .allow_shared_root(profile.runtime_optical_media.as_deref())?;
            }
            let (canonical, spec) = add_shared_folder_root_prefs_impl(
                &id,
                Path::new(&path),
                label.as_deref(),
                read_only,
                storage_lock,
            )?;
            let (parsed_label, _, parsed_ro) = parse_extfs_root_spec(&spec)
                .unwrap_or((label.clone(), canonical.clone(), read_only));
            let live_res = with_borrowed_rpc(&state, &id, |client| {
                client.extfs_add_root(
                    &canonical,
                    parsed_label.as_deref().unwrap_or(""),
                    parsed_ro,
                )
            });
            match live_res {
                Ok(reply) => Ok((canonical, parsed_label, parsed_ro, reply)),
                Err(err) => {
                    // Roll back prefs so a failed live mount never leaves stale state behind.
                    let _ = remove_shared_folder_root_prefs_impl(&id, &canonical, storage_lock);
                    Err(err)
                }
            }
        })?;
    match reply {
        Some(reply) => {
            push_guest_status_snapshot_for_vm(&state, &id);
            Ok(SharedFolderRoot {
                path: canonical,
                label: (!reply.name.is_empty()).then_some(reply.name).or(parsed_label),
                read_only: reply.read_only,
                live_mounted: reply.mounted,
                cnid: Some(reply.cnid),
                open_handles: 0,
            })
        }
        None => Ok(SharedFolderRoot {
            path: canonical,
            label: parsed_label,
            read_only: parsed_ro,
            live_mounted: false,
            cnid: None,
            open_handles: 0,
        }),
    }
}

#[tauri::command]
fn remove_shared_folder_root(
    id: String,
    path: String,
    state: State<AppState>,
) -> Result<(), String> {
    // Borrow the running Mac's storage lease (or lock cleanly when stopped), remove
    // from the live engine FIRST so open handles refuse before touching persisted prefs,
    // and still allow removing a skipped/not-mounted stale prefs entry cleanly.
    let was_running = with_vm_storage_lease(&state, &id, |storage_lock| {
        let mut saw_running = false;
        match with_borrowed_rpc(&state, &id, |client| client.extfs_remove_root(&path)) {
            Ok(Some(_)) => {
                saw_running = true;
            }
            Ok(None) => {}
            Err(err) if err.contains("not mounted") => {
                saw_running = true;
            }
            Err(err) => return Err(err),
        }
        remove_shared_folder_root_prefs_impl(&id, &path, storage_lock)?;
        Ok(saw_running)
    })?;
    if was_running {
        push_guest_status_snapshot_for_vm(&state, &id);
    }
    Ok(())
}

fn validate_vm_setting_value(key: &str, value: &str) -> Result<(), String> {
    match key {
        SHEEPSSL_PREF => vm::parse_sheepssl_choice(value).map(|_| ()),
        SHEEPSSL_SIMPLIFY_PREF => vm::parse_sheepssl_simplify_choice(value).map(|_| ()),
        printer::PRINTER_PREF => printer::parse_printer_choice(value).map(|_| ()),
        printer::PRINTER_DIR_PREF => printer::validate_printer_dir(value).map(|_| ()),
        "ethernet_adapter" => match value {
            "gmac" | "host-call" => Ok(()),
            _ => Err("Unknown Ethernet adapter.".into()),
        },
        "mousegrabscale" => {
            let percent = value
                .parse::<u16>()
                .map_err(|_| "Captured mouse speed must be a whole-number percentage.".to_string())?;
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

fn validate_display_setting_combination(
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
fn apply_guest_vm_env(choice: Option<bool>, env_vars: &mut std::collections::HashMap<String, String>) {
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
fn parse_guest_virtual_memory(value: &str) -> Result<Option<bool>, String> {
    match value {
        "auto" => Ok(None),
        "on" => Ok(Some(true)),
        "off" => Ok(Some(false)),
        _ => Err("Virtual Memory must be 'auto', 'on' or 'off'.".to_string()),
    }
}

/// Persist the Virtual Memory setting. The running check lives in the command (it needs the
/// supervisor state); this half is the manifest rule, separated so it is testable.
fn set_guest_virtual_memory(id: &str, value: &str) -> Result<(), String> {
    vm::set_guest_virtual_memory(id, parse_guest_virtual_memory(value)?)
}

/// Push the manifest's `auto_confirm_repair` choice into the emulator launch environment.
///
/// `None` (unset pre-existing Mac) leaves the key absent so the emulator's `autorepair` pref /
/// default decides. Both `Some(true)` and `Some(false)` emit `NS_AUTO_CONFIRM_REPAIR` explicitly
/// (`"1"` vs `"0"`): leaving `Some(true)` unset would let an inherited `autorepair false` line in
/// `prefs` (`SheepShaver/src/disk_repair.cpp`) silently override the user's manifest choice.
fn apply_auto_confirm_repair_env(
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

/// Arm one supplementary `.Disk` instance on an eligible installed NewWorld Mac.
/// The driver starts empty when no launch volume is available, so runtime attach
/// still works. Startup Work is verified before it enters the launch environment;
/// later volumes use RPC. Shared Folder's unit-62 choice is made only after the
/// native installed boot has resolved its ROM and enforced its prefs.
fn apply_writable_volumes_env(
    id: &str,
    profile: &VmProfile,
    env_vars: &mut std::collections::HashMap<String, String>,
) -> Result<(), String> {
    apply_writable_volumes_env_with_verifier(id, profile, env_vars, |image| {
        volumes::verify_native_hfsplus(image)
    })
}

fn apply_writable_volumes_env_with_verifier(
    id: &str,
    profile: &VmProfile,
    env_vars: &mut std::collections::HashMap<String, String>,
    verify: impl FnOnce(&Path) -> Result<(), String>,
) -> Result<(), String> {
    // Only arm `.Disk` (Option 1A) on installed, persistent NewWorld Macs. Uninstalled
    // installer media (e.g. iso-922) has UT[62]==0 and aborts Shut Down if armed.
    if vm::writable_volumes_reason(profile).is_some() {
        return Ok(());
    }
    let vm_dir = vm::vm_dir_for(id);
    if let Some(volume) = first_launch_writable_volume(&vm_dir, profile) {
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

fn first_launch_writable_volume<'a>(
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

fn volume_attachable_at_launch(vm_dir: &Path, volume: &vm::WritableVolume) -> bool {
    volume.attach_at_start
        && !volume.session_only
        && !volume.is_handed_over()
        && !volume.host_ownership_uncertain
        && !volumes::has_native_recovery_state(vm_dir, Path::new(&volume.path))
}

fn require_exchange_disk_attachable_at_launch(vm_dir: &Path, exchange: &Path) -> Result<(), String> {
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
fn pending_volume_for_poll<'a>(
    vm_dir: &Path,
    profile: &'a VmProfile,
    current: &volumes::VolumeListing,
) -> Option<&'a vm::WritableVolume> {
    if !current.driver_open {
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

fn route_pending_volume_poll(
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
fn record_background_manifest_result<T>(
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
fn native_nvram_refusal_message(profile: &VmProfile, detail: &str) -> String {
    if profile.native_nvram_device.is_some() && !profile.native_nvram_disabled {
        format!("{NATIVE_NVRAM_REFUSAL_HEADLINE} {NATIVE_NVRAM_REFUSAL_REMEDY}\n\nDetails: {detail}")
    } else {
        detail.to_string()
    }
}
const NATIVE_NVRAM_REFUSAL_HEADLINE: &str =
    "This Mac's saved PRAM settings can't be used right now (they are missing, damaged or belong to another Mac).";
const NATIVE_NVRAM_REFUSAL_REMEDY: &str =
    "In Mac Settings -> PRAM, turn off Remember PRAM settings to start with standard settings and keep your saved PRAM. Or choose Reset PRAM... to archive the old settings and start fresh.";
/// Engine-side refusal marker (nvram_native_wire.cpp `refuse`). Printed whatever the
/// diagnostics switch says, so the app can name the remedy when the emulator stops early.
const NATIVE_NVRAM_ENGINE_REFUSED: &str = "[NVRAM-NATIVE-WIRE] REFUSED";

/// A native-NVRAM launch is admitted only on native separate 9.2.2 storage (#2681, #3360).
///
/// Technical: #3411 qualified native NVRAM bank checkpointing across same-process Restart
/// via `native_wire_reset_for_restart()`, and #3360 Stage 3 retired the legacy exit-75
/// relaunch path.
///
/// This does not certify the installer-boot role, which S3-S5 did not measure; the engine's
/// own admission still applies there.
fn require_native_nvram_launch_shape(
    profile: &VmProfile,
    _env_vars: Option<&HashMap<String, String>>,
) -> Result<(), String> {
    if !profile.is_native_separate_newworld() {
        return Err("Cannot start this native-NVRAM Mac: native NVRAM needs New World separate storage.".into());
    }
    Ok(())
}

/// Append the typed native-NVRAM handoff to the native `sheep boot` command.
///
/// Technical: the command is `sheep boot ... -- <ss-slot-boot.sh options>`; this appends
/// the wire switch as a slot `--setenv`, then the slot's own `--` so the `--nvram-*`
/// scalars become the emulator's argv (EXTRA_ARGS). The descriptor is a dedicated FD>=64
/// duplicate of THIS Mac's held storage lease (`inherit_for_command`), which `sheep`
/// forwards with pass_fds on every child and ss-slot-boot.sh closes in its helpers.
/// Same-PID Restart keeps that single process and its retained lease, so ownership is continuous.
/// Plain terms: the running emulator holds the Mac's storage lock itself, so no other
/// SheepStation operation can touch the NVRAM store while it is in use.
fn append_native_nvram_handoff(
    cmd: &mut Command,
    native: &nvram_ownership::NativeLaunch,
    lease: &vm::StorageLock,
) -> Result<(), String> {
    let fd = lease
        .inherit_for_command(cmd)
        .map_err(|e| format!("Cannot hand this Mac's NVRAM lock to the emulator: {e}"))?;
    cmd.arg("--setenv")
        .arg("NS_NVRAM_NATIVE_WIRE=1")
        .arg("--")
        .args(native.engine_args(fd));
    Ok(())
}

fn spawn_vm(
    id: &str,
    env_vars: Option<std::collections::HashMap<String, String>>,
    inspector: &Arc<Mutex<HashMap<String, VmInspectorState>>>,
    other_running: &HashMap<String, RunningVm>,
    app: Option<tauri::AppHandle>,
    next_run_id: &Arc<AtomicU64>,
) -> Result<RunningVm, String> {
    spawn_vm_with_companion(id, env_vars, inspector, other_running, app, next_run_id, None, false)
}

fn spawn_vm_with_companion(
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
        env_vars,
        inspector,
        &other_running_ids,
        app,
        next_run_id,
        companion,
        skip_unclassic_disk,
    )
}

fn spawn_vm_with_companion_and_ids(
    id: &str,
    env_vars: Option<std::collections::HashMap<String, String>>,
    inspector: &Arc<Mutex<HashMap<String, VmInspectorState>>>,
    other_running_ids: &[String],
    app: Option<tauri::AppHandle>,
    next_run_id: &Arc<AtomicU64>,
    companion: Option<unclassic_mac::Session>,
    skip_unclassic_disk: bool,
) -> Result<RunningVm, String> {
    let storage_lock = vm::lock_storage(id)?;
    storage_lock.owns_bundle(&vm::vm_dir_for(id)).map_err(|e| format!("Storage reservation cannot be reused: {e}"))?;
    // Resolve interrupted setting edits and scrub any stale session-only disks left by a
    // crash or Force Stop before reading launch profile state or attaching volumes.
    software_update::recover_before_start(id, &storage_lock)?;
    let mut profile = vm::prune_session_only_volumes_with_lock(id, &storage_lock)?;
    // #3757: a Guest Tools disc left in the drive at Shut Down is forgotten, not attached at the
    // next start. With a disc present at startup the ROM tries to boot it (measured on #3755, r3),
    // and Guest Tools is only ever meant to go in while Mac OS runs. Bounded to discs inside the
    // app's Guest Tools or per-run software directories. Ordinary user discs still persist.
    if profile
        .runtime_optical_media
        .as_deref()
        .is_some_and(|path| is_guest_tools_disc(Path::new(path)) || guest_services::is_session_disc(Path::new(path)))
    {
        profile = vm::set_runtime_optical_media(id, None)?;
    }
    // #2681: qualified typed admission replaces the former blanket legacy-only guard. An
    // unbound profile gets exactly that guard (any native namespace still refuses); a Mac
    // created with the native-NVRAM opt-in must present its own canonical device and
    // launches only with the typed handoff appended below. Clone/restore guards are
    // unchanged and still refuse every native Mac.
    let native_nvram = nvram_ownership::admit_profile_launch(
        &vm::vm_dir_for(id),
        profile.native_nvram_device.as_deref(),
        profile.native_nvram_disabled,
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
    let native_nvram = if newclassic { None } else { native_nvram };
    if native_nvram.is_some() {
        require_native_nvram_launch_shape(&profile, env_vars.as_ref())?;
    }
    vm::require_profile_references_local(&profile)?;
    let native_system_target = if profile.is_native_separate_newworld() {
        Some(native_target::NativeTarget::declared(profile.os_target.as_deref())?)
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
        let sheep = find_sheep_cli().ok_or("SheepStation launcher is missing")?;
        apply_ethernet_adapter(adapter, host_call_supported(&profile, Some(&binding.family), automatic), Path::new(&sheep), &mut resolved_env_vars)?;
        for key in ROM_SELECTION_KEYS { resolved_env_vars.remove(*key); }
        resolved_env_vars.extend(media_rom_env(&binding)?);
        // A historical rom_path alone was generated by the product profile, not
        // an explicit override. Migration binds automatic Macs to their boot volume.
        if automatic {
            profile = vm::update_media_rom(id, binding.clone())?;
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
        for key in ETHERNET_ADAPTER_ENV { resolved_env_vars.remove(key); }
    }
    system_architecture::scrub_env(&mut resolved_env_vars);
    machine_type::scrub_env(&mut resolved_env_vars);
    let resolved_machine_type = if profile.machine_target == "newworld" && !newclassic {
        let resolved = machine_type::resolve_for_startup(
            &profile,
            machine_type::host_has_internal_battery(),
        );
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
            (profile.machine_target == "newworld").then_some(profile.guest_virtual_memory).flatten(),
            &mut resolved_env_vars,
        );
        apply_writable_volumes_env(id, &profile, &mut resolved_env_vars)?;
    }
    check_disk_not_in_use_by_ids(id, &profile, other_running_ids)?;
    apply_hosted_opengl_env(
        &profile,
        rom_selection.as_ref().map(|(binding, _)| binding),
        &mut resolved_env_vars,
    )?;
    let env_vars = (!resolved_env_vars.is_empty()).then_some(resolved_env_vars);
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
    let initial_window_title = if let Some(os) = profile.os_version.as_deref() {
        format!("{} — {}", os, profile.name)
    } else {
        profile.name.clone()
    };

    let mut guest_services = None;
    let managed_by_sheep = profile.machine_target == "newworld";
    let mut unclassic_disk_attached = false;
    if let Some(session) = &companion {
        session.check(&profile, rom_selection.as_ref())?;
    }
    let mut cmd = if managed_by_sheep {
        let sheep = find_sheep_cli()
            .ok_or("SheepStation launcher not found. Run SheepStation from a SheepStation checkout.")?;
        let emulator = find_emulator_binary()?;
        vm::enforce_newworld_prefs_file_for_transport(id, console_transport)?;
        if let Some((binding, _)) = &rom_selection {
            let path = vm_dir.join("prefs");
            let mut pf = prefs::load_prefs(&path)?;
            pf.set("rom", &binding.path);
            prefs::save_prefs(&path, &pf)?;
        }

        if newclassic {
            let system = profile
                .system_disk
                .as_deref()
                .ok_or("This New World Mac is missing its standalone system disk")?;
            run_newclassic_preflight(&sheep, &emulator, system, env_vars.as_ref())
                .map_err(|detail| format!("New Classic preflight failed:\n{}", detail))?;
            // #2871 middle path: New Classic writes the Mac's real disk, so the session starts
            // only after an APFS clone of it exists (after the preflight, so a refused preflight
            // never replaces the previous snapshot). Coherent never reaches here.
            if newclassic_snapshot::required_for_launch(system_architecture::effective(&profile)) {
                vm::take_newclassic_snapshot(&profile)
                    .map_err(|detail| format!("Cannot start in New Classic: {detail}"))?;
            }
            let mut command = system_architecture::build_newclassic_boot_command_with_transport(
                &sheep, &emulator, system, &vm_dir, env_vars.as_ref(),
                console_transport, &initial_window_title,
            );
            publish_rom_environment(&mut command, env_vars.as_ref());
            command
        } else if profile.is_native_separate_newworld() {
            let system = profile
                .system_disk
                .as_deref()
                .ok_or("This New World Mac is missing its standalone system disk")?;
            if profile.boots_native_newworld_installer() {
                let optical = profile
                    .installer_media
                    .as_deref()
                    .ok_or("This New World Mac is missing its installer ISO")?;
                run_native_newworld_preflight(
                    Some(optical),
                    Some(system),
                    None,
                    None,
                    env_vars.as_ref(),
                )
                .map_err(|detail| native_preflight_error("Native NewWorld preflight failed", detail))?;
                build_native_newworld_command_with_transport(
                    "boot",
                    &sheep,
                    &emulator,
                    Some(optical),
                    Some(system),
                    None,
                    None,
                    Some(&vm_dir),
                    env_vars.as_ref(),
                    console_transport,
                    &initial_window_title,
                )?
            } else {
                let optical = profile.runtime_optical_media.as_deref();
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
                unclassic_disk_attached =
                    user_exchange.is_none() && optical.is_none() && !skip_unclassic_disk && exchange.is_some();
                run_native_newworld_preflight(
                    optical,
                    None,
                    Some(system),
                    exchange,
                    env_vars.as_ref(),
                )
                .map_err(|detail| native_preflight_error("Native NewWorld preflight failed", detail))?;
                let enforced_prefs = prefs::load_prefs(&vm_dir.join("prefs"))?;
                // Never share an inbox with an ExtFS guest or persist consent in a bundle.
                if prepare_guest_inbox(&profile, &enforced_prefs) {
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
                .filter_map(|key| std::env::var(key).ok().map(|value| (key.to_string(), value)))
                .collect();
                let empty_env = HashMap::new();
                build_installed_native_newworld_command_with_transport(
                    &sheep,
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
                    console_transport,
                    &initial_window_title,
                )?
            }
        } else {
            let media = profile.disk_paths.first().ok_or(
                "This New World Mac has no boot media. Choose a bootable HFS, APM, or Mac OS ISO image.",
            )?;
            // Fail synchronously with the shared launcher's actionable remedies. The GUI does
            // not duplicate media classification, asset resolution, or profile validation.
            run_newworld_preflight(media, env_vars.as_ref())
                .map_err(|detail| native_preflight_error("NewWorld preflight failed", detail))?;
            if let Some(partition) = profile.active_boot_partition {
                if let Some(optical) = profile.runtime_optical_media.as_deref() {
                    run_native_newworld_preflight(
                        Some(optical),
                        None,
                        Some(media),
                        None,
                        env_vars.as_ref(),
                    )
                    .map_err(|detail| {
                        native_preflight_error("Combined-disk runtime optical preflight failed", detail)
                    })?;
                }
                build_newworld_persistent_boot_command_with_transport(
                    &sheep,
                    &emulator,
                    media,
                    profile.runtime_optical_media.as_deref(),
                    partition,
                    &vm_dir,
                    env_vars.as_ref(),
                    console_transport,
                    &initial_window_title,
                )?
            } else {
                build_newworld_boot_command_with_transport(
                    &sheep,
                    &emulator,
                    media,
                    &vm_dir,
                    env_vars.as_ref(),
                    console_transport,
                    &initial_window_title,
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
    if managed_by_sheep {
        scrub_console_transport_env(&mut cmd);
    }
    // Slot options must precede the final -- that starts emulator arguments.
    if managed_by_sheep && companion.is_some() {
        unclassic_mac::attach_managed_runtime(&mut cmd, &vm_dir)?;
    }
    cmd.env_remove("NS_STATION_INBOX");
    cmd.env_remove(HOSTED_OPENGL_ENV);
    scrub_inherited_sheepstation_display_env(&mut cmd);
    // Managed restores are supplied by the app-owned launch arguments, never the login shell.
    cmd.env_remove("NS_RESTORE_SNAPSHOT");
    if let Some(session) = &guest_services {
        let session = session.lock().map_err(|e| e.to_string())?;
        cmd.arg("--setenv").arg(format!("NS_STATION_INBOX={}", session.path.display()));
    }
    if let Some(native) = &native_nvram {
        append_native_nvram_handoff(&mut cmd, native, &storage_lock)?;
    }
    cmd.stderr(Stdio::piped());

    // Managed launches pass the selected adapter via --setenv. Drop inherited
    // process values here for both the wrapper and direct OldWorld launches.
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
    if !managed_by_sheep {
        if let Some(ref vars) = env_vars {
            for (k, v) in vars {
                if !v.is_empty() && k != "NS_CONSOLE_OWNER_PID" {
                    cmd.env(k, v);
                }
            }
        }
        cmd.env("NS_CONSOLE_OWNER_PID", std::process::id().to_string());
    }

    cmd.env_remove("NS_UNCLASSIC_DIR")
        .env_remove("NS_UNCLASSIC_PAIR")
        .env_remove("NS_UNCLASSIC_SOCKET");
    if !managed_by_sheep && companion.is_some() {
        unclassic_mac::attach_direct_runtime(&mut cmd, &vm_dir)?;
    }

    // Isolate the spawned wrapper/emulator subtree in its own process group so Force Stop /
    // Quit can signal the entire tree (sheep, ss-slot-boot.sh, SheepShaver) without affecting
    // SheepStation itself or leaving descendants holding stderr open.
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
    // #84: drop the Command (and its F_DUPFD_CLOEXEC duplicate descriptor) immediately
    // after spawning sheep so the app retains only its own RunningVm::_storage_lock.
    drop(cmd);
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
        let _ = app.emit("vm-process-started", serde_json::json!({ "id": id, "launchId": initial_run_id }));
    }

    // Publish only after spawn: a preflight refusal must not replace the receipt
    // for a previous generation. Failure stays supervised, but external callers
    // cannot use missing/stale provenance to authorize a live media operation.
    if let Some((binding, automatic)) = &rom_selection {
        if let Err(error) = publish_rom_launch_receipt(&vm_dir, child.id(), launched_at_ms, initial_run_id, *automatic, binding) {
            eprintln!("[WARN] ROM launch provenance unavailable: {}", error);
        }
    }

    // Spawn a thread to parse stderr for boot signals, OS version, and inspector stats
    let stderr = child.stderr.take();
    let vm_id = id.to_string();
    let vm_dir_clone = vm_dir.clone();
    let wrapper_owns_last_run = managed_by_sheep;
    let validating_native_target = profile.is_native_separate_newworld()
        && matches!(
            profile.newworld_boot_role.as_deref(),
            Some(vm::NEWWORLD_BOOT_TARGET_PENDING) | Some(vm::NEWWORLD_BOOT_TARGET_FAILED)
        );
    let inspector = Arc::clone(inspector);
    let guest_vm_runtime_status_for_reader = Arc::clone(&guest_vm_runtime_status);
    let launch_queue = Arc::new(Mutex::new(LaunchQueueState::default()));
    let launch_queue_for_reader = Arc::clone(&launch_queue);
    let shutdown_watch = Arc::new(Mutex::new(shutdown_watch::ShutdownWatch::default()));
    let shutdown_watch_for_reader = Arc::clone(&shutdown_watch);
    let app_handle = app;
    let app_for_sdl3_launch = app_handle.clone();
    let app_for_printer_watcher = app_handle.clone();
    let service_reader = guest_services.as_ref().map(Arc::downgrade);
    let reader_thread = if let Some(stderr) = stderr {
        Some(std::thread::spawn(move || {
            let reader = BufReader::new(stderr);
            let mut native_target_witness = native_target::NativeTargetWitness::new(
                native_system_target.unwrap_or(native_target::NativeTarget::MacOs922));
            let mut native_target_committed = false;

            // Timestamped log: logs/<timestamp>.log, plus symlink last_run.log → latest
            let logs_dir = vm_dir_clone.join("logs");
            std::fs::create_dir_all(&logs_dir).ok();
            let ts = std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap_or_default()
                .as_secs();
            let log_name = format!("{}.log", ts);
            let log_path = logs_dir.join(&log_name);
            let mut log_file = std::fs::File::create(&log_path).ok();

            // Direct OldWorld launches own this convenience link. NewWorld's slot wrapper
            // owns `last_run.log` and points it at the authoritative slot boot.log.
            if !wrapper_owns_last_run {
                let symlink_path = vm_dir_clone.join("last_run.log");
                std::fs::remove_file(&symlink_path).ok();
                #[cfg(unix)]
                std::os::unix::fs::symlink(&log_path, &symlink_path).ok();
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
                    if line.starts_with("[STATION-DISK]") || line.starts_with(SAMEPID_RESTART_RECEIPT) {
                        if let Some(session) = service_reader.as_ref().and_then(|weak| weak.upgrade()) {
                            if let Err(e) = session.lock().unwrap_or_else(|e| e.into_inner()).observe(&line) {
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
                                record_background_manifest_result(&vm_id, "record OS version", vm::update_os_version(&vm_id, &os_name), &inspector, log_file.as_mut());
                                if let Some(app) = app_handle.as_ref() {
                                    sync_dock_emblem_from_app(app);
                                }
                            }
                        }
                    }
                    if let Some(reason) = parse_snapshot_restore_refusal(&line) {
                        if let Ok(mut states) = inspector.lock() {
                            states.entry(vm_id.clone()).or_default().snapshot_restore_refusal = Some(reason);
                        }
                    }
                    if line.starts_with(NATIVE_NVRAM_ENGINE_REFUSED) {
                        // The engine refused the device after spawn (e.g. a Store the app's
                        // cheap checks cannot judge). Surface the same remedy as admission.
                        let warning = format!("[WARN] {NATIVE_NVRAM_REFUSAL_HEADLINE} {NATIVE_NVRAM_REFUSAL_REMEDY} ({line})");
                        if let Ok(mut states) = inspector.lock() {
                            let state = states.entry(vm_id.clone()).or_default();
                            state.signals.push(VmSignal { kind: "WARN".into(), payload: warning });
                            if state.signals.len() > 100 {
                                state.signals.remove(0);
                            }
                        }
                    }
                    if validating_native_target && !native_target_committed {
                        // Observe conflicting SYSV only in the pre-commit validation
                        // window. Once Installed, this witness stops; it does not
                        // certify lifetime OS consistency or revoke an earlier commit.
                        if native_target_witness.observe(&line) {
                            if record_background_manifest_result(&vm_id, "confirm installed target", vm::confirm_native_target_boot(&vm_id), &inspector, log_file.as_mut()).is_some() {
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
                    let queue_update = launch_queue_for_reader
                        .lock()
                        .ok()
                        .and_then(|q| {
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
                        record_background_manifest_result(&vm_id, "record boot time", vm::update_last_booted(&vm_id), &inspector, log_file.as_mut());
                    }

                    observe_samepid_restart(
                        &line,
                        &run_id_for_reader,
                        &next_run_id_for_reader,
                        &guest_vm_runtime_status_for_reader,
                        &shutdown_watch_for_reader,
                        &mut native_target_witness,
                        app_handle.as_ref(),
                        &vm_id,
                    );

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
        }))
    } else {
        None
    };

    let thumbnail_stop = ThumbnailStopSignal::new();
    let (event_thread, thumbnail_thread) = if console_transport == vm::ConsoleTransport::Sdl3 {
        if let Some(app_for_sdl3) = app_for_sdl3_launch {
            let ev_thread = spawn_sdl3_event_thread(
                id.to_string(),
                vm_dir.clone(),
                thumbnail_stop.clone(),
                app_for_sdl3.clone(),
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
        unclassic_disk_attached,
        _storage_lock: storage_lock,
        guest_services,
        env_vars,
        resolved_machine_type,
        guest_vm_runtime_status,
        launch_queue,
        shutdown_watch,
        thumbnail_stop,
        reader_thread,
        event_thread,
        thumbnail_thread,
        printer_watcher,
        pending_restore_swap_guard: None,
    })
}

fn check_disk_not_in_use_by_ids(
    id: &str,
    profile: &VmProfile,
    other_running_ids: &[String],
) -> Result<(), String> {
    for other_id in other_running_ids {
        if other_id == id {
            continue;
        }
        if let Ok(other) = vm::get_profile(other_id) {
            // A NewWorld Mac with no installer/target disk (active_boot_partition unset)
            // boots from a plain source image: each `sheep boot --media` run gets its own
            // disposable wrapper/copy, so sharing the same source file is safe. Once a Mac has
            // an installer target (#446/#457), it boots the SAME persistent disk directly
            // (no copy) -- exactly as writable/shared-risk as an OldWorld disk.
            let is_disposable_newworld_source = profile.machine_target == "newworld"
                && !profile.has_persistent_newworld_disk()
                && profile.active_boot_partition.is_none();
            for disk in &profile.disk_paths {
                if !is_disposable_newworld_source && other.disk_paths.contains(disk) {
                    return Err(format!(
                        "Cannot start: disk '{}' is in use by '{}'",
                        disk.split('/').last().unwrap_or(disk),
                        other.name
                    ));
                }
            }
        }
    }
    Ok(())
}

fn stop_uninserted_running_vm(id: Option<&str>, mut rv: RunningVm) {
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
fn duplicate_launch_rejection<T>(
    running: &std::collections::HashMap<String, T>,
    id: &str,
) -> Option<String> {
    if running.contains_key(id) {
        Some(format!("'{}' is already running", id))
    } else {
        None
    }
}

struct LaunchReservationGuard<'a> {
    launches_in_flight: &'a Mutex<HashSet<String>>,
    id: String,
}

impl<'a> LaunchReservationGuard<'a> {
    fn acquire_from_maps_with_messages<T>(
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

    fn acquire_from_maps<T>(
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

    fn acquire(state: &'a AppState, id: &str) -> Result<Self, String> {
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

    fn acquire_with_messages(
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
struct StoppedVmOpGuard<'a> {
    stopped_ops_in_flight: &'a Mutex<HashSet<String>>,
    id: String,
}

impl<'a> StoppedVmOpGuard<'a> {
    fn acquire(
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

fn with_stopped_vm_op<T>(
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

async fn run_stopped_vm_op<T: Send + 'static>(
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

#[tauri::command]
async fn launch_vm(
    id: String,
    env_vars: Option<std::collections::HashMap<String, String>>,
    skip_unclassic_disk: Option<bool>,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<u64, String> {
    // A cold Linux boot or preflight subprocess spawn must not hold up the UI or other running Macs.
    // Hold a per-Mac launch reservation across `unclassic_mac::prepare` and `spawn_vm` until
    // `running.insert` completes (or any error unwinds), releasing `state.running` before blocking
    // work and re-acquiring it only briefly to insert `rv`.
    let _launch_guard = LaunchReservationGuard::acquire(&state, &id)?;
    let profile = vm::get_profile(&id)?;
    let vm_dir = vm::vm_dir_for(&id);
    let companion = if unclassic_mac::selected(&profile).is_some() {
        if state.conflicting_active_unclassic_mac(&id) {
            return Err("Another Mac is already using the UnClassic Linux Runtime. Shut down that Mac before starting a second UnClassic Mac.".into());
        }
        let app_for_unclassic = app.clone();
        let pf = prefs::load_prefs(&vm_dir.join("prefs")).ok();
        let prints_dir = printer::effective_printer_dir(
            pf.as_ref().and_then(|p| p.get(printer::PRINTER_DIR_PREF)),
        );
        tauri::async_runtime::spawn_blocking(move || {
            if !unclassic_mac::wait_for_reapers(std::time::Duration::from_secs(15)) {
                return Err("The previous UnClassic Linux session is still shutting down. Wait a moment and try again.".into());
            }
            unclassic_mac::prepare(&profile, &vm_dir, Some(app_for_unclassic), prints_dir)
        })
        .await
        .map_err(|_| "Could not prepare UnClassic.")??
    } else {
        None
    };

    let other_running_ids = {
        let running = state.running.lock().map_err(|e| e.to_string())?;
        if let Some(rejection) = duplicate_launch_rejection(&*running, &id) {
            return Err(rejection);
        }
        if companion.is_some()
            && running
                .iter()
                .any(|(other_id, rv)| other_id != &id && rv._companion.is_some())
        {
            return Err("Another Mac is already using the UnClassic Linux Runtime. Shut down that Mac before starting a second UnClassic Mac.".into());
        }
        running.keys().cloned().collect::<Vec<_>>()
    };

    let inspector = Arc::clone(&state.inspector);
    let next_run_id = Arc::clone(&state.next_run_id);
    let id_for_spawn = id.clone();
    let app_for_spawn = app.clone();
    let skip_disk = skip_unclassic_disk.unwrap_or(false);
    let companion_present = companion.is_some();
    let rv = tauri::async_runtime::spawn_blocking(move || -> Result<RunningVm, String> {
        let current = vm::get_profile(&id_for_spawn)?;
        if !companion_present && unclassic_mac::selected(&current).is_some() {
            return Err("The Mac’s UnClassic setting changed. Start the Mac again.".into());
        }
        if current.newworld_boot_role.as_deref() == Some(vm::NEWWORLD_BOOT_TARGET_FAILED) {
            vm::retry_native_target_boot(&id_for_spawn)?;
        }
        match spawn_vm_with_companion_and_ids(
            &id_for_spawn,
            env_vars,
            &inspector,
            &other_running_ids,
            Some(app_for_spawn),
            &next_run_id,
            companion,
            skip_disk,
        ) {
            Ok(rv) => Ok(rv),
            Err(detail) => {
                if let Err(save_error) = vm::fail_native_target_boot(
                    &id_for_spawn,
                    &format!("Target validation could not start: {}", detail),
                ) {
                    return Err(format!("{detail}. Target validation metadata could not be recorded: {save_error}"));
                }
                Err(detail)
            }
        }
    })
    .await
    .map_err(|_| "Could not start this Mac.".to_string())??;

    let mut running = state.running.lock().map_err(|e| e.to_string())?;
    if let Some(rejection) = duplicate_launch_rejection(&*running, &id) {
        drop(running);
        stop_uninserted_running_vm(Some(&id), rv);
        return Err(rejection);
    }
    if companion_present
        && running
            .iter()
            .any(|(other_id, existing)| other_id != &id && existing._companion.is_some())
    {
        drop(running);
        stop_uninserted_running_vm(Some(&id), rv);
        return Err("Another Mac is already using the UnClassic Linux Runtime. Shut down that Mac before starting a second UnClassic Mac.".into());
    }
    let current_running_ids: Vec<String> = running.keys().cloned().collect();
    if let Ok(current_profile) = vm::get_profile(&id) {
        if let Err(conflict) = check_disk_not_in_use_by_ids(&id, &current_profile, &current_running_ids) {
            drop(running);
            stop_uninserted_running_vm(Some(&id), rv);
            return Err(conflict);
        }
    }
    if rv.console_transport == vm::ConsoleTransport::Sdl3 {
        if let Ok(mut focused) = state.last_focused_sdl3_vm_id.lock() {
            *focused = Some(id.clone());
        }
    }
    let run_id = rv.run_id.load(Ordering::Acquire);
    running.insert(id, rv);
    drop(running);
    sync_dock_emblem_from_app(&app);
    Ok(run_id)
}

#[derive(serde::Serialize, serde::Deserialize)]
struct RomLaunchReceipt {
    supervisor_run_id: u64,
    automatic: bool,
    launcher_pid: u32,
    launcher_uid: u32,
    launcher_birth: String,
    launched_at_ms: u64,
    selection: vm::MediaRom,
}

fn process_birth_identity(pid: u32) -> Result<String, String> {
    let output = Command::new("ps").env("TZ", "UTC")
        .args(["-p", &pid.to_string(), "-o", "lstart="]).output()
        .map_err(|e| format!("Cannot inspect launch process: {}", e))?;
    let birth = String::from_utf8_lossy(&output.stdout).trim().to_string();
    if !output.status.success() || birth.is_empty() {
        return Err("The ROM selection's launch process is no longer live.".into());
    }
    Ok(birth)
}

fn publish_rom_launch_receipt(directory: &Path, launcher_pid: u32, launched_at_ms: u64,
    supervisor_run_id: u64, automatic: bool, binding: &vm::MediaRom) -> Result<(), String> {
    let receipt = RomLaunchReceipt { supervisor_run_id, automatic, launcher_pid, launcher_uid: unsafe { libc::geteuid() },
        launcher_birth: process_birth_identity(launcher_pid)?, launched_at_ms, selection: binding.clone() };
    let temporary = directory.join(format!(".rom-source-{}-{}.json", launcher_pid, supervisor_run_id));
    let result = (|| {
        std::fs::write(&temporary, serde_json::to_vec_pretty(&receipt).map_err(|e| e.to_string())?)
            .map_err(|e| e.to_string())?;
        std::fs::rename(&temporary, directory.join("rom-source.json")).map_err(|e| e.to_string())
    })();
    let _ = std::fs::remove_file(temporary);
    result
}

fn exact_rom_lease(lease: &str, home: &str, receipt: &RomLaunchReceipt, peer_pid: u32)
    -> Result<(u32, u32, String), String> {
    // Every identity field must occur exactly once; a partial or duplicate lease
    // is a harness refusal, never evidence for a guessed run or ROM generation.
    let field = |key: &str| -> Result<&str, String> {
        let prefix = format!("{}=", key);
        let values: Vec<_> = lease.lines().filter_map(|line| line.strip_prefix(&prefix)).collect();
        if values.len() != 1 || values[0].is_empty() { return Err(format!("Lease lacks exact {}", key)); }
        Ok(values[0])
    };
    let wrapper: u32 = field("wrapper_pid")?.parse().map_err(|_| "Invalid lease wrapper PID")?;
    let emulator: u32 = field("emu_pid")?.parse().map_err(|_| "Invalid lease emulator PID")?;
    let start: u64 = field("start")?.parse().map_err(|_| "Invalid lease start")?;
    let emulator_start: u64 = field("emu_start")?.parse().map_err(|_| "Invalid emulator start")?;
    let rundir = field("rundir")?;
    field("binary")?;
    if !rom_selection_matches_env(field("env")?, &receipt.selection) {
        return Err("ROM receipt does not match the launched ROM asset/path.".into());
    }
    if emulator_processes_from_lease(lease, home) != Some((wrapper, emulator))
        || emulator != peer_pid || start < receipt.launched_at_ms / 1000
        || emulator_start < start || !Path::new(rundir).is_absolute()
        || field("label")? != "siliconsheep" {
        return Err("Live lease does not match this ROM launch and RPC peer.".into());
    }
    Ok((wrapper, emulator, rundir.into()))
}

fn rom_lease_launch_matches(lease: &str, launch: &str) -> bool {
    ["dry_run", "label", "binary", "env"].iter().all(|key| {
        let prefix = format!("{}=", key);
        let left: Vec<_> = lease.lines().filter_map(|line| line.strip_prefix(&prefix)).collect();
        let right: Vec<_> = launch.lines().filter_map(|line| line.strip_prefix(&prefix)).collect();
        left.len() == 1 && left == right && (*key != "dry_run" || left[0] == "0")
    })
}

fn validate_live_rom_receipt_selection(receipt: &RomLaunchReceipt) -> Result<(), String> {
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

fn external_live_rom(id: &str, client: &rpc_client::RpcClient) -> Result<vm::MediaRom, String> {
    let directory = vm::vm_dir_for(id);
    let bytes = std::fs::read(directory.join("rom-source.json"))
        .map_err(|e| format!("Cannot read this launch's ROM selection: {}", e))?;
    let receipt: RomLaunchReceipt = serde_json::from_slice(&bytes)
        .map_err(|e| format!("Unbound ROM launch receipt: {}", e))?;
    validate_live_rom_receipt_selection(&receipt)?;
    if receipt.launcher_birth != process_birth_identity(receipt.launcher_pid)? {
        return Err("ROM selection belongs to a different launch process generation.".into());
    }
    if receipt.launcher_uid != unsafe { libc::geteuid() } || client.peer_uid()? != receipt.launcher_uid {
        return Err("ROM launch and RPC server have different process owners.".into());
    }
    let peer = client.peer_pid()?;
    let slots = std::env::var("NS_SLOTS_ROOT").unwrap_or_else(|_| "/tmp/ss-slots".into());
    let mut matches = Vec::new();
    for entry in std::fs::read_dir(slots).map_err(|e| e.to_string())?.flatten() {
        let path = entry.path().join("lease");
        let Ok(lease) = std::fs::read_to_string(&path) else { continue };
        let Ok((wrapper, emulator, rundir)) = exact_rom_lease(&lease, &directory.to_string_lossy(), &receipt, peer) else { continue };
        if !process_is_descendant_of(wrapper, receipt.launcher_pid)
            || !process_is_descendant_of(emulator, wrapper)
            || !lease_emulator_identity_matches(&lease, emulator)
            || !Path::new(&rundir).is_dir()
            || std::fs::read_to_string(&path).ok().as_deref() != Some(&lease) { continue; }
        let expected_runs = entry.path().join("runs");
        if Path::new(&rundir).parent().and_then(|parent| std::fs::canonicalize(parent).ok())
            != std::fs::canonicalize(expected_runs).ok() { continue; }
        let launch_path = Path::new(&rundir).join("launch");
        let Ok(launch) = std::fs::read_to_string(&launch_path) else { continue };
        if !rom_lease_launch_matches(&lease, &launch) { continue; }
        matches.push((lease, path, launch, launch_path));
    }
    if matches.len() != 1 { return Err("Cannot bind ROM selection to one exact live lease/RPC run.".into()); }
    let binding = resolve_rom_file(&receipt.selection.path)?;
    if binding.sha256 != receipt.selection.sha256 || binding.asset != receipt.selection.asset
        || binding.family != receipt.selection.family {
        return Err("The launch ROM cache content changed.".into());
    }
    // Recheck after cache inspection; Restart or lease replacement must refuse
    // rather than preflight a disc under another guest's ROM selection.
    if process_birth_identity(receipt.launcher_pid)? != receipt.launcher_birth
        || client.peer_pid()? != peer
        || std::fs::read_to_string(&matches[0].1).ok().as_deref() != Some(&matches[0].0)
        || std::fs::read_to_string(&matches[0].3).ok().as_deref() != Some(&matches[0].2)
        || std::fs::read(directory.join("rom-source.json")).ok().as_deref() != Some(bytes.as_slice()) {
        return Err("The live ROM launch changed during optical preflight.".into());
    }
    // Cache inspection proves ROM content, never a source partition. Preserve
    // the launch's literal selection after the exact live-generation rechecks.
    Ok(receipt.selection)
}

fn exact_env_assignments(env: &str) -> Vec<(&str, &str)> {
    // Slot values are not quoted, so spaces in HOME are part of the path.
    // Split only at NAME= assignment boundaries, matching the golden owner parser.
    let mut assignments = Vec::new();
    for (start, _) in env.char_indices().filter(|(index, _)| *index == 0 || env.as_bytes()[index - 1] == b' ') {
        let tail = &env[start..];
        let Some(equals) = tail.find('=') else { continue };
        let name = &tail[..equals];
        if name.is_empty() || !name.as_bytes()[0].is_ascii_alphabetic() && name.as_bytes()[0] != b'_'
            || !name.bytes().all(|c| c.is_ascii_alphanumeric() || c == b'_') { continue; }
        assignments.push((start, start + equals + 1, name));
    }
    assignments.iter().enumerate().map(|(index, (_, value, name))| {
        (*name, env[*value..assignments.get(index + 1).map_or(env.len(), |next| next.0)].trim())
    }).collect()
}

fn exact_env_home(env: &str) -> Option<&str> {
    let homes: Vec<_> = exact_env_assignments(env).into_iter()
        .filter_map(|(key, value)| (key == "HOME").then_some(value)).collect();
    if homes.len() == 1 && Path::new(homes[0]).is_absolute() { Some(homes[0]) } else { None }
}

fn rom_selection_matches_env(env: &str, binding: &vm::MediaRom) -> bool {
    let Ok(expected) = media_rom_env(binding) else { return false };
    let selected: Vec<_> = exact_env_assignments(env).into_iter()
        .filter(|(key, _)| key.starts_with("NS_SHEEP_ROM_")).collect();
    // The receipt must select the exact asset/path actually supplied to this
    // guest. A different supported cached ROM cannot authorize its preflight.
    selected.len() == 1 && expected.get(selected[0].0).is_some_and(|path| path == selected[0].1)
}

fn emulator_processes_from_lease(lease: &str, vm_home: &str) -> Option<(u32, u32)> {
    if !lease.lines().any(|line| line == "label=siliconsheep") { return None; }
    let envs: Vec<_> = lease.lines().filter_map(|line| line.strip_prefix("env=")).collect();
    if envs.len() != 1 || exact_env_home(envs[0]) != Some(vm_home) { return None; }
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
fn process_is_descendant_of(mut pid: u32, ancestor: u32) -> bool {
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
fn lease_emulator_identity_matches(lease: &str, pid: u32) -> bool {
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

fn managed_emulator_pid(id: &str, wrapper_pid: u32) -> Result<u32, String> {
    let vm_home = vm::vm_dir_for(id).to_string_lossy().into_owned();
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

fn hide_vm_window_for_state(id: &str, state: &AppState) -> Result<(), String> {
    // Use the existing SDL main-thread visibility request, not a window close:
    // hiding the fallback must leave the guest and Console transport running.
    match with_borrowed_rpc(state, id, |client| {
        client.invoke_int32(rpc_client::METHOD_WINDOW_VISIBLE, 0)
    })? {
        Some(()) => Ok(()),
        None => Err("This Mac is not running.".to_string()),
    }
}

#[tauri::command]
async fn hide_vm_window(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), String> {
    let _ = &state;
    run_blocking_state(app, "Hide window RPC", move |s| {
        hide_vm_window_for_state(&id, s)
    })
    .await
}

fn sync_dock_emblem_from_app(app: &tauri::AppHandle) {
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

fn activate_macos_process_pid(pid: u32) -> Result<(), String> {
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

async fn activate_macos_process_pid_on_main_thread(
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

fn raise_vm_window_for_state(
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

fn focus_running_vm_pid_for_menu(label: &str, state: &AppState) -> Option<u32> {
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
        Err(_) => state
            .running
            .lock()
            .ok()
            .and_then(|running| running.get(label).map(|vm| (vm.managed_by_sheep, vm.child.id()))),
    }?;
    let (managed_by_sheep, wrapper_pid) = info;
    Some(if managed_by_sheep {
        managed_emulator_pid(label, wrapper_pid).unwrap_or(wrapper_pid)
    } else {
        wrapper_pid
    })
}

#[tauri::command]
async fn show_vm_window(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), String> {
    let _ = &state;
    let pid = run_blocking_state(app.clone(), "Show Mac window RPC", move |s| {
        raise_vm_window_for_state(&id, None, s)
    })
    .await?;
    activate_macos_process_pid_on_main_thread(&app, pid).await
}

fn compute_guest_status_inputs_for_vm(
    state: &AppState,
    vm_id: &str,
) -> Option<guest_settings::GuestStatusInputs> {
    let profile = vm::get_profile(vm_id).ok()?;
    let prefs_map: HashMap<String, String> = prefs::load_prefs(&vm::vm_dir_for(vm_id).join("prefs"))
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
fn push_guest_status_snapshot_for_vm(state: &AppState, vm_id: &str) {
    let Some(inputs) = compute_guest_status_inputs_for_vm(state, vm_id) else {
        return;
    };
    let (word0, word1, word2) = guest_settings::pack_guest_status(&inputs);
    // Retry briefly on transient `rpc_borrowed` contention so concurrent chrome
    // sync calls do not silently drop a status refresh.
    for attempt in 0..5 {
        match with_borrowed_rpc(state, vm_id, |client| client.sync_guest_status(word0, word1, word2)) {
            Ok(Some(())) | Ok(None) => return,
            Err(err) if err.contains("busy") && attempt < 4 => {
                std::thread::sleep(std::time::Duration::from_millis(25));
            }
            Err(_) => return,
        }
    }
}

/// Push the VM's display name to a running VM via RPC_METHOD_SYNC_GUEST_NAME (62).
fn push_guest_name_for_vm(state: &AppState, vm_id: &str, name: &str) {
    for attempt in 0..5 {
        match with_borrowed_rpc(state, vm_id, |client| client.sync_guest_name(name)) {
            Ok(Some(())) | Ok(None) => return,
            Err(err) if err.contains("busy") && attempt < 4 => {
                std::thread::sleep(std::time::Duration::from_millis(25));
            }
            Err(_) => return,
        }
    }
}

fn refresh_guest_status_for_all_running_vms(app: &tauri::AppHandle) {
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

#[tauri::command]
fn activate_host_app_macos() -> Result<(), String> {
    activate_macos_process_pid(std::process::id())
}

#[tauri::command]
async fn sync_vm_sdl3_chrome(
    id: String,
    state_json: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), String> {
    let _ = &state;
    run_blocking_state(app, "Sync SDL3 chrome RPC", move |s| {
        if let Ok(mut gs) = s.guest_settings_state.lock() {
            gs.update_live_from_chrome_json(&id, &state_json);
        }
        let result = match with_borrowed_rpc(s, &id, |client| client.sync_chrome(&state_json))? {
            Some(()) => Ok(()),
            None => Err("That Mac is not running".to_string()),
        };
        if result.is_ok() {
            push_guest_status_snapshot_for_vm(s, &id);
        }
        result
    })
    .await
}

#[tauri::command]
async fn raise_vm_window(
    id: String,
    activation_token: Option<String>,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), String> {
    let _ = &state;
    let pid = run_blocking_state(app.clone(), "Raise Mac window RPC", move |s| {
        raise_vm_window_for_state(&id, activation_token.as_deref(), s)
    })
    .await?;
    activate_macos_process_pid_on_main_thread(&app, pid).await
}

fn spawn_sdl3_event_thread(
    vm_id: String,
    vm_dir: std::path::PathBuf,
    stop_signal: ThumbnailStopSignal,
    app: tauri::AppHandle,
) -> std::thread::JoinHandle<()> {
    std::thread::spawn(move || {
        use tauri::{Emitter, Manager};
        let mut client = None;
        for _ in 0..600 {
            if stop_signal.is_stopped() {
                return;
            }
            if let Ok(c) = rpc_client::RpcClient::connect_from_vm(&vm_dir) {
                client = Some(c);
                break;
            }
            if stop_signal.wait_timeout(std::time::Duration::from_millis(100)) {
                return;
            }
        }
        let Some(mut client) = client else {
            return;
        };
        if client.subscribe_events().is_err() {
            return;
        }
        // Push initial guest status snapshot and VM display name as soon as the event stream connects.
        if let Some(app_state) = app.try_state::<AppState>() {
            push_guest_status_snapshot_for_vm(&app_state, &vm_id);
            if let Ok(profile) = vm::get_profile(&vm_id) {
                push_guest_name_for_vm(&app_state, &vm_id, &profile.name);
            }
        }
        client.set_read_timeout(Some(std::time::Duration::from_millis(250)));
        while !stop_signal.is_stopped() {
            match client.read_event_or_timeout() {
                Ok(Some(event)) => {
                    match &event {
                        rpc_client::ConsoleEvent::FocusChanged { focused, .. } => {
                            if let Some(app_state) = app.try_state::<AppState>() {
                                if *focused {
                                    if let Ok(mut guard) = app_state.last_focused_sdl3_vm_id.lock() {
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
                                    if let Ok(mut host_guard) = app_state.host_sleep_paused_vm_ids.lock() {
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
                                app_state
                                    .guest_settings_state
                                    .lock()
                                    .ok()
                                    .map(|gs| {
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
                                                Err(err) if err.contains("busy") && attempt < 4 => {
                                                    std::thread::sleep(std::time::Duration::from_millis(20));
                                                }
                                                Err(_) => break,
                                            }
                                        }
                                    }
                                    let _ = activate_macos_process_pid(std::process::id());
                                }
                                Some(Ok(guest_settings::ValidatedGuestAction::SetToggle { .. })) => {}
                                Some(Ok(guest_settings::ValidatedGuestAction::SetVmName { name })) => {
                                    if let Some(app_state) = app.try_state::<AppState>() {
                                        if update_vm_setting_for_state(&vm_id, "name", &name, &app_state).is_ok() {
                                            let _ = app.emit("vm-updated", serde_json::json!({ "id": &vm_id }));
                                        }
                                    }
                                }
                                Some(Ok(guest_settings::ValidatedGuestAction::SetRamMb { ram_mb })) => {
                                    if let Some(app_state) = app.try_state::<AppState>() {
                                        let ram_val = format!("{}M", ram_mb);
                                        if update_vm_setting_for_state(&vm_id, "ramsize", &ram_val, &app_state).is_ok() {
                                            let _ = app.emit("vm-updated", serde_json::json!({ "id": &vm_id }));
                                        }
                                    }
                                }
                                _ => {
                                    // Rejected by host allowlist, capability guard, or foreground-VM focus gate.
                                    continue;
                                }
                            }
                        }
                        rpc_client::ConsoleEvent::GuestToolsInstalled { disc, cert, tz, .. } => {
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
                                    let _ = app
                                        .emit("vm-updated", serde_json::json!({ "id": &vm_id }));
                                }
                            } else {
                                continue;
                            }
                        }
                        rpc_client::ConsoleEvent::HangState { hanging, .. } => {
                            if *hanging {
                                let sleeping = app
                                    .try_state::<AppState>()
                                    .and_then(|s| {
                                        s.sleeping_vm_ids
                                            .lock()
                                            .ok()
                                            .map(|g| g.contains(&vm_id))
                                    })
                                    .unwrap_or(false);
                                if sleeping {
                                    continue;
                                }
                            }
                        }
                        _ => {}
                    }
                    let payload = serde_json::json!({ "id": &vm_id, "event": &event });
                    if let Some(main_win) = app.get_webview_window("main") {
                        let _ = main_win.emit("sdl3-console-event", payload);
                    } else {
                        let _ = app.emit("sdl3-console-event", payload);
                    }
                }
                Ok(None) => continue,
                Err(_) => break,
            }
        }
        if let Some(app_state) = app.try_state::<AppState>() {
            if let Ok(mut gs) = app_state.guest_settings_state.lock() {
                gs.remove_vm(&vm_id);
            }
        }
    })
}

fn capture_sdl3_console_screenshot_from_vm_dir(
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

fn spawn_sdl3_thumbnail_thread(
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

#[tauri::command]
fn capture_vm_console_screenshot(id: String, state: State<AppState>) -> Result<String, String> {
    let session = {
        let running = state.running.lock().map_err(|e| e.to_string())?;
        let vm = running.get(&id).ok_or("That Mac is not running")?;
        if vm.console_transport != vm::ConsoleTransport::Sdl3 {
            return Err("Native console frame capture requires SDL3 console transport.".to_string());
        }
        u32::try_from(vm.run_id.load(Ordering::Acquire))
            .unwrap_or(1)
            .max(1)
    };
    let png_bytes = capture_sdl3_console_screenshot_from_vm_dir(&vm::vm_dir_for(&id), session)?;
    Ok(format!("data:image/png;base64,{}", base64_encode(&png_bytes)))
}

#[tauri::command]
async fn set_vm_window_title(
    id: String,
    title: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), String> {
    let _ = &state;
    run_blocking_state(app, "Set window title RPC", move |s| {
        match with_borrowed_rpc(s, &id, |client| client.set_window_title(&title))? {
            Some(()) => Ok(()),
            None => Err("That Mac is not running".to_string()),
        }
    })
    .await
}

#[tauri::command]
async fn set_vm_host_audio_quiet(
    id: String,
    quiet: bool,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), String> {
    let _ = &state;
    run_blocking_state(app, "Host audio quiet RPC", move |s| {
        if let Ok(mut gs) = s.guest_settings_state.lock() {
            gs.set_host_muted(&id, quiet);
        }
        let result = match with_borrowed_rpc(s, &id, |client| client.set_host_audio_quiet(quiet))? {
            Some(()) => Ok(()),
            None => Err("That Mac is not running".to_string()),
        };
        if result.is_ok() {
            push_guest_status_snapshot_for_vm(s, &id);
        }
        result
    })
    .await
}

fn emit_vm_sleep_state(app: &tauri::AppHandle, id: &str, sleeping: bool) {
    use tauri::{Emitter, Manager};
    let payload = serde_json::json!({ "id": id, "sleeping": sleeping });
    if let Some(main_win) = app.get_webview_window("main") {
        let _ = main_win.emit("vm-sleep-state", payload);
    } else {
        let _ = app.emit("vm-sleep-state", payload);
    }
}

fn perform_vm_sleep(
    app: Option<&tauri::AppHandle>,
    state: &AppState,
    id: &str,
    sleeping: bool,
    reason: &str,
    from_host_power: bool,
) -> Result<bool, String> {
    match with_borrowed_rpc(state, id, |client| client.set_vm_sleep(sleeping, Some(reason)))? {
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

#[tauri::command]
async fn set_vm_sleep(
    id: String,
    sleeping: bool,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<bool, String> {
    let _ = &state;
    let app_for_emit = app.clone();
    run_blocking_state(app, "Set Mac sleep RPC", move |s| {
        perform_vm_sleep(
            Some(&app_for_emit),
            s,
            &id,
            sleeping,
            if sleeping { "ui-sleep" } else { "ui-wake" },
            false,
        )
    })
    .await
}

#[tauri::command]
async fn get_vm_sleep(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<bool, String> {
    let _ = &state;
    run_blocking_state(app, "Get Mac sleep RPC", move |s| {
        match with_borrowed_rpc(s, &id, |client| client.get_vm_sleep())? {
            Some(sleeping) => {
                if let Ok(mut guard) = s.sleeping_vm_ids.lock() {
                    if sleeping {
                        guard.insert(id);
                    } else {
                        guard.remove(&id);
                    }
                }
                Ok(sleeping)
            }
            None => Err("That Mac is not running".to_string()),
        }
    })
    .await
}

#[tauri::command]
fn get_sleeping_vms(state: State<AppState>) -> Vec<String> {
    state
        .sleeping_vm_ids
        .lock()
        .map(|guard| guard.iter().cloned().collect())
        .unwrap_or_default()
}

#[cfg(target_os = "macos")]
fn handle_host_power_transition(app: &tauri::AppHandle, will_sleep: bool) {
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
extern "C" fn on_host_power_event(will_sleep: libc::c_int, ctx: *mut libc::c_void) {
    if ctx.is_null() {
        return;
    }
    let app = unsafe { &*(ctx as *const tauri::AppHandle) };
    handle_host_power_transition(app, will_sleep != 0);
}

fn emit_sdl3_window_frame_changed(app: &tauri::AppHandle, id: &str) {
    let payload = serde_json::json!({ "id": id });
    if let Some(main_win) = app.get_webview_window("main") {
        let _ = main_win.emit("sdl3-window-frame-changed", payload);
    } else {
        let _ = app.emit("sdl3-window-frame-changed", payload);
    }
}

#[tauri::command]
async fn get_vm_window_frame(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<rpc_client::WindowFrame, String> {
    let _ = &state;
    run_blocking_state(app, "Get window frame RPC", move |s| {
        console_with_admission(s, &id, wait_for_display_rpc, |client| client.get_window_frame())
    })
    .await
}

#[tauri::command]
async fn set_vm_window_frame(
    id: String,
    x: i32,
    y: i32,
    width: i32,
    height: i32,
    set_pos: bool,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), String> {
    let _ = &state;
    if width <= 0 || height <= 0 {
        return Err("Invalid window dimensions".to_string());
    }
    let app_for_emit = app.clone();
    let target = id.clone();
    run_blocking_state(app, "Set window frame RPC", move |s| {
        console_with_admission(s, &target, wait_for_display_rpc, |client| {
            client.set_window_frame(x, y, width, height, set_pos)
        })
    })
    .await?;
    emit_sdl3_window_frame_changed(&app_for_emit, &id);
    Ok(())
}

#[tauri::command]
async fn set_vm_fullscreen(
    id: String,
    want: Option<bool>,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), String> {
    let _ = &state;
    let app_for_emit = app.clone();
    run_blocking_state(app, "Set fullscreen RPC", move |s| {
        match with_borrowed_rpc(s, &id, |client| client.set_fullscreen(want))? {
            Some(()) => {
                emit_sdl3_window_frame_changed(&app_for_emit, &id);
                Ok(())
            }
            None => Err("That Mac is not running".to_string()),
        }
    })
    .await
}

#[tauri::command]
async fn set_vm_seamless(
    id: String,
    want: Option<bool>,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<bool, String> {
    let _ = &state;
    let app_for_emit = app.clone();
    run_blocking_state(app, "Set seamless mode RPC", move |s| {
        match with_borrowed_rpc(s, &id, |client| client.set_seamless(want))? {
            Some(active) => {
                emit_sdl3_window_frame_changed(&app_for_emit, &id);
                Ok(active)
            }
            None => Err("That Mac is not running".to_string()),
        }
    })
    .await
}

#[tauri::command]
async fn get_vm_seamless(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<bool, String> {
    let _ = &state;
    run_blocking_state(app, "Get seamless mode RPC", move |s| {
        match with_borrowed_rpc(s, &id, |client| client.get_seamless())? {
            Some(active) => Ok(active),
            None => Err("That Mac is not running".to_string()),
        }
    })
    .await
}

#[tauri::command]
fn list_host_media_devices() -> Result<media_devices::HostMediaDevicesSnapshot, String> {
    media_devices::list_host_media_devices()
}

#[tauri::command]
async fn request_media_permission(kind: String) -> Result<String, String> {
    tauri::async_runtime::spawn_blocking(move || media_devices::request_media_permission(&kind))
        .await
        .map_err(|e| format!("Failed to wait on media permission prompt: {}", e))?
}

#[tauri::command]
async fn set_vm_media_capture(
    id: String,
    mic_enabled: bool,
    mic_device: Option<String>,
    camera_enabled: bool,
    camera_device: Option<String>,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<rpc_client::MediaCaptureStatus, String> {
    let _ = &state;
    run_blocking_state(app, "Set media capture RPC", move |s| {
        let mic_dev = mic_device.unwrap_or_default();
        let cam_dev = camera_device.unwrap_or_default();
        match with_borrowed_rpc(s, &id, |client| {
            client.set_media_capture(mic_enabled, &mic_dev, camera_enabled, &cam_dev)
        })? {
            Some(status) => Ok(status),
            None => Err("That Mac is not running".to_string()),
        }
    })
    .await
}

#[tauri::command]
async fn get_vm_media_capture(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<rpc_client::MediaCaptureStatus, String> {
    let _ = &state;
    run_blocking_state(app, "Get media capture RPC", move |s| {
        match with_borrowed_rpc(s, &id, |client| client.get_media_capture())? {
            Some(status) => Ok(status),
            None => Err("That Mac is not running".to_string()),
        }
    })
    .await
}

#[tauri::command]
fn get_vm_screenshot(id: String) -> Result<Option<String>, String> {
    let vm_dir = vm::vm_dir_for(&id);
    let screenshot_path = vm_dir.join("screenshot.png");
    if screenshot_path.exists() {
        use std::fs;
        let data = fs::read(&screenshot_path).map_err(|e| e.to_string())?;
        let b64 = base64_encode(&data);
        Ok(Some(format!("data:image/png;base64,{}", b64)))
    } else {
        Ok(None)
    }
}

#[tauri::command]
fn get_vm_console_transport(
    id: String,
    state: State<AppState>,
) -> Result<VmConsoleTransport, String> {
    let running = state.running.lock().map_err(|e| e.to_string())?;
    let vm = running.get(&id).ok_or("That Mac is not running")?;
    Ok(VmConsoleTransport {
        console_transport: vm.console_transport.as_str().to_string(),
    })
}

fn base64_encode(data: &[u8]) -> String {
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
fn ensure_rpc(running: &mut HashMap<String, RunningVm>, id: &str) -> Result<(), String> {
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

async fn run_blocking<T: Send + 'static>(
    task_name: &'static str,
    work: impl FnOnce() -> Result<T, String> + Send + 'static,
) -> Result<T, String> {
    tauri::async_runtime::spawn_blocking(work)
        .await
        .map_err(|e| format!("{task_name} failed: {e}"))?
}

async fn run_blocking_state<T: Send + 'static>(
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

fn rpc_set_input_lockout_for_state(id: &str, enabled: bool, state: &AppState) -> Result<(), String> {
    match with_borrowed_rpc(state, id, |client| {
        client.invoke_int32(rpc_client::METHOD_INPUT_LOCKOUT, if enabled { 1 } else { 0 })
    })? {
        Some(()) => Ok(()),
        None => Err("That Mac is not running".to_string()),
    }
}

#[tauri::command]
async fn rpc_set_input_lockout(
    id: String,
    enabled: bool,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), String> {
    let _ = &state;
    run_blocking_state(app, "Input lockout RPC", move |s| {
        rpc_set_input_lockout_for_state(&id, enabled, s)
    })
    .await
}

fn rpc_set_mouse_grab_for_state(id: &str, enabled: bool, state: &AppState) -> Result<(), String> {
    match with_borrowed_rpc(state, id, |client| {
        client.invoke_int32(rpc_client::METHOD_MOUSE_GRAB, if enabled { 1 } else { 0 })
    })? {
        Some(()) => Ok(()),
        None => Err("That Mac is not running".to_string()),
    }
}

#[tauri::command]
async fn rpc_set_mouse_grab(
    id: String,
    enabled: bool,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), String> {
    let _ = &state;
    run_blocking_state(app, "Mouse grab RPC", move |s| {
        rpc_set_mouse_grab_for_state(&id, enabled, s)
    })
    .await
}

fn rpc_set_frameskip_for_state(id: &str, value: i32, state: &AppState) -> Result<(), String> {
    match with_borrowed_rpc(state, id, |client| {
        client.invoke_int32(rpc_client::METHOD_FRAMESKIP, value)
    })? {
        Some(()) => Ok(()),
        None => Err("That Mac is not running".to_string()),
    }
}

#[tauri::command]
async fn rpc_set_frameskip(
    id: String,
    value: i32,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), String> {
    let _ = &state;
    run_blocking_state(app, "Frameskip RPC", move |s| {
        rpc_set_frameskip_for_state(&id, value, s)
    })
    .await
}

fn rpc_set_cpu_speed_for_state(id: &str, percent: i32, state: &AppState) -> Result<(), String> {
    if !(1..=100).contains(&percent) {
        return Err("CPU speed limit must be between 1% and 100%.".to_string());
    }
    match with_borrowed_rpc(state, id, |client| client.set_cpu_speed(percent))? {
        Some(()) => Ok(()),
        None => Err("That Mac is not running".to_string()),
    }
}

#[tauri::command]
async fn rpc_set_cpu_speed(
    id: String,
    percent: i32,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), String> {
    let _ = &state;
    run_blocking_state(app, "CPU speed RPC", move |s| {
        rpc_set_cpu_speed_for_state(&id, percent, s)
    })
    .await
}

fn rpc_get_string_for_state(id: &str, state: &AppState, method: i32) -> Result<String, String> {
    match with_borrowed_rpc(state, id, |client| client.invoke_get_string(method))? {
        Some(value) => Ok(value),
        None => Err("That Mac is not running".to_string()),
    }
}

fn rpc_get_stats_for_state(id: &str, state: &AppState) -> Result<String, String> {
    // The Console samples presentation counters on both sides of a drag.
    console_with_admission(state, id, wait_for_display_rpc, |client| {
        client.invoke_get_string(rpc_client::METHOD_GET_STATS)
    })
}

#[tauri::command]
async fn rpc_get_stats(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<String, String> {
    let _ = &state;
    run_blocking_state(app, "Stats RPC", move |s| rpc_get_stats_for_state(&id, s)).await
}

fn rpc_display_resize_for_state(
    id: &str,
    action: i32,
    ticket: u32,
    width: i32,
    height: i32,
    state: &AppState,
) -> Result<String, String> {
    if !(0..=4).contains(&action)
        || ((action == 1 || action == 4)
            && (!(320..=8192).contains(&width) || !(240..=8192).contains(&height)))
    {
        return Err("Invalid display resize request".into());
    }
    // A status poll can collide with a thumbnail or frame read while the
    // guest is building the catalogue. Losing that poll abandons Browse.
    // Wait only before dispatch, on the blocking worker, outside running.
    // A lost reply (especially Confirm) must never replay a command.
    let reply = console_with_admission(
        state,
        id,
        wait_for_display_rpc,
        |client| client.display_resize(action, ticket, width, height),
    )?;
    if reply.contains("\"complete\"") {
        if let Ok(parsed) = serde_json::from_str::<serde_json::Value>(&reply) {
            if parsed.get("phase").and_then(|v| v.as_str()) == Some("complete") {
                if let (Some(w), Some(h)) = (
                    parsed.get("currentWidth").and_then(|v| v.as_u64()),
                    parsed.get("currentHeight").and_then(|v| v.as_u64()),
                ) {
                    if let (Ok(w32), Ok(h32)) = (u32::try_from(w), u32::try_from(h)) {
                        let _ = vm::record_confirmed_adapter_geometry(id, w32, h32);
                    }
                }
            }
        }
    }
    Ok(reply)
}

fn wait_for_display_rpc() {
    std::thread::sleep(std::time::Duration::from_millis(25));
}

// UI-test input shares this connection with display reads. Waiting here
// keeps contention in measured drag time without replaying a button edge.
fn console_with_admission<T>(
    state: &AppState,
    id: &str,
    mut wait: impl FnMut(),
    mut dispatch: impl FnMut(&mut rpc_client::RpcClient) -> Result<T, String>,
) -> Result<T, String> {
    let mut owner = None;
    let mut remaining = 12;
    loop {
        let mut occupied = false;
        let result = with_checked_rpc(state, id, |vm| {
            let epoch = vm.run_id.load(Ordering::Acquire);
            let (identity, run) = owner.get_or_insert_with(|| (vm.run_id.clone(), epoch));
            if !Arc::ptr_eq(identity, &vm.run_id) || *run != epoch {
                return Err("The Mac restarted during the Console request.".into());
            }
            if vm.rpc_borrowed && remaining > 0 {
                occupied = true;
                return Err("Waiting for the display connection.".into());
            }
            Ok(())
        }, &mut dispatch);
        if !occupied {
            return result?.ok_or_else(|| "That Mac is not running".to_string());
        }
        remaining -= 1;
        wait();
    }
}

#[tauri::command]
async fn rpc_display_resize(
    id: String,
    action: i32,
    ticket: u32,
    width: i32,
    height: i32,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<String, String> {
    let _ = &state;
    run_blocking_state(app, "Display resize RPC", move |s| {
        rpc_display_resize_for_state(&id, action, ticket, width, height, s)
    })
    .await
}

fn rpc_dump_registers_for_state(id: &str, state: &AppState) -> Result<String, String> {
    rpc_get_string_for_state(id, state, rpc_client::METHOD_DUMP_REGISTERS)
}

#[tauri::command]
async fn rpc_dump_registers(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<String, String> {
    let _ = &state;
    run_blocking_state(app, "Dump registers RPC", move |s| {
        rpc_dump_registers_for_state(&id, s)
    })
    .await
}

fn rpc_read_memory_for_state(
    id: &str,
    addr: u32,
    len: u32,
    state: &AppState,
) -> Result<String, String> {
    let bytes = match with_borrowed_rpc(state, id, |client| {
        client.invoke_read_memory(addr, len.min(4096))
    })? {
        Some(bytes) => bytes,
        None => return Err("That Mac is not running".to_string()),
    };

    // Format as hex dump with ASCII sidebar (classic debugger layout)
    let mut result = String::new();
    for (i, chunk) in bytes.chunks(16).enumerate() {
        let offset = i * 16;
        result.push_str(&format!("{:08x}  ", addr as usize + offset));
        for (j, b) in chunk.iter().enumerate() {
            result.push_str(&format!("{:02x} ", b));
            if j == 7 {
                result.push(' ');
            }
        }
        for _ in chunk.len()..16 {
            result.push_str("   ");
        }
        result.push_str(" |");
        for b in chunk {
            result.push(if *b >= 0x20 && *b < 0x7f {
                *b as char
            } else {
                '.'
            });
        }
        result.push_str("|\n");
    }
    Ok(result)
}

#[tauri::command]
async fn rpc_read_memory(
    id: String,
    addr: u32,
    len: u32,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<String, String> {
    let _ = &state;
    run_blocking_state(app, "Read memory RPC", move |s| {
        rpc_read_memory_for_state(&id, addr, len, s)
    })
    .await
}

const MAX_PROFILE_SESSION_BYTES: usize = 32 * 1024 * 1024;
const MAX_READ_FILE_BYTES: u64 = 32 * 1024 * 1024;
static PROFILE_SESSION_SEQ: AtomicU64 = AtomicU64::new(0);

/// Inspector capability window labels (`inspector` or `inspector-*` in `capabilities/default.json`).
/// Prevents non-inspector windows from invoking inspector-only file commands.
fn is_inspector_window_label(label: &str) -> bool {
    label == "inspector" || label.starts_with("inspector-")
}

/// App-owned directory for saved Inspector profiling sessions, placed beside `developer-tools`
/// and `staged` so acceptance/test library overrides isolate sessions from user data.
fn profile_sessions_dir() -> Result<std::path::PathBuf, String> {
    let root = vm::vm_library_path()
        .parent()
        .map(Path::to_path_buf)
        .filter(|p| !p.as_os_str().is_empty())
        .ok_or_else(|| "Cannot determine the SheepStation configuration directory".to_string())?;
    let dir = root.join("profile-sessions");
    match std::fs::symlink_metadata(&dir) {
        Ok(meta) => {
            if meta.file_type().is_symlink() || !meta.is_dir() {
                return Err("Profile sessions directory is not a real directory".to_string());
            }
            #[cfg(unix)]
            {
                use std::os::unix::fs::PermissionsExt;
                if (meta.permissions().mode() & 0o777) != 0o700 {
                    std::fs::set_permissions(&dir, std::fs::Permissions::from_mode(0o700))
                        .map_err(|e| format!("Cannot secure profile sessions directory: {}", e))?;
                }
            }
            Ok(dir)
        }
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => {
            std::fs::create_dir_all(&root)
                .map_err(|err| format!("Cannot create SheepStation configuration directory: {}", err))?;
            let mut builder = std::fs::DirBuilder::new();
            #[cfg(unix)]
            {
                use std::os::unix::fs::DirBuilderExt;
                builder.mode(0o700);
            }
            match builder.create(&dir) {
                Ok(()) => {}
                Err(create_err) if create_err.kind() == std::io::ErrorKind::AlreadyExists => {}
                Err(create_err) => {
                    return Err(format!("Cannot create profile sessions directory: {}", create_err));
                }
            }
            let meta = std::fs::symlink_metadata(&dir)
                .map_err(|err| format!("Cannot inspect profile sessions directory: {}", err))?;
            if meta.file_type().is_symlink() || !meta.is_dir() {
                return Err("Profile sessions directory is not a real directory".to_string());
            }
            Ok(dir)
        }
        Err(e) => Err(format!("Cannot inspect profile sessions directory: {}", e)),
    }
}

/// Write a profiling session to a unique `0600` file inside `dir`, refusing symlinks and
/// oversized payloads, and removing partial output if writing or syncing fails.
fn save_profile_session_to_dir(dir: &Path, session: &str) -> Result<std::path::PathBuf, String> {
    if session.len() > MAX_PROFILE_SESSION_BYTES {
        return Err(format!(
            "Profile session exceeds maximum size of {} bytes",
            MAX_PROFILE_SESSION_BYTES
        ));
    }
    let dir_meta = std::fs::symlink_metadata(dir).map_err(|e| format!("Save failed: {}", e))?;
    if dir_meta.file_type().is_symlink() || !dir_meta.is_dir() {
        return Err("Save failed: profile sessions directory is not a real directory".to_string());
    }
    let ts = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .unwrap_or_default()
        .as_secs();
    let seq = PROFILE_SESSION_SEQ.fetch_add(1, Ordering::Relaxed);
    let filename = format!("session-{}-{}-{}.sheepshaver-profile", ts, std::process::id(), seq);
    let path = dir.join(&filename);
    let mut opts = std::fs::OpenOptions::new();
    opts.write(true).create_new(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        opts.mode(0o600);
        opts.custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC);
    }
    let mut file = opts.open(&path).map_err(|e| format!("Save failed: {}", e))?;
    use std::io::Write;
    if let Err(e) = file
        .write_all(session.as_bytes())
        .and_then(|()| file.sync_all())
    {
        let _ = std::fs::remove_file(&path);
        return Err(format!("Save failed: {}", e));
    }
    Ok(path)
}

/// Read an Inspector text/JSON artifact only if it is a regular non-symlink file inside one of
/// `allowed_roots` (canonicalized via parent directory) and within `max_bytes`.
fn read_scoped_inspector_file(
    path: &Path,
    allowed_roots: &[std::path::PathBuf],
    max_bytes: u64,
) -> Result<String, String> {
    if path.as_os_str().is_empty() {
        return Err("File path must not be empty".to_string());
    }
    if !path.is_absolute() {
        return Err("File path must be absolute".to_string());
    }
    if path
        .components()
        .any(|c| matches!(c, std::path::Component::ParentDir))
    {
        return Err("File path must not contain '..' components".to_string());
    }
    let leaf_meta = std::fs::symlink_metadata(path).map_err(|e| format!("Cannot read file: {}", e))?;
    if leaf_meta.file_type().is_symlink() {
        return Err("Refusing to read symbolic link".to_string());
    }
    if !leaf_meta.is_file() {
        return Err("Target is not a regular file".to_string());
    }
    let parent = path.parent().ok_or_else(|| "Invalid file path".to_string())?;
    let canon_parent =
        std::fs::canonicalize(parent).map_err(|e| format!("Cannot read file: {}", e))?;
    let in_allowed_root = allowed_roots.iter().any(|root| {
        std::fs::canonicalize(root)
            .map(|canon_root| canon_parent.starts_with(&canon_root))
            .unwrap_or(false)
    });
    if !in_allowed_root {
        return Err("Path is outside allowed Inspector directories".to_string());
    }
    let mut opts = std::fs::OpenOptions::new();
    opts.read(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        opts.custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK | libc::O_CLOEXEC);
    }
    let file = opts.open(path).map_err(|e| format!("Cannot read file: {}", e))?;
    let meta = file.metadata().map_err(|e| format!("Cannot read file: {}", e))?;
    if !meta.is_file() {
        return Err("Target is not a regular file".to_string());
    }
    if meta.len() > max_bytes {
        return Err(format!("File exceeds maximum size of {} bytes", max_bytes));
    }
    let mut buf = Vec::new();
    file.take(max_bytes.saturating_add(1))
        .read_to_end(&mut buf)
        .map_err(|e| format!("Cannot read file: {}", e))?;
    if (buf.len() as u64) > max_bytes {
        return Err(format!("File exceeds maximum size of {} bytes", max_bytes));
    }
    String::from_utf8(buf).map_err(|e| format!("Cannot read file: {}", e))
}

#[tauri::command]
fn read_file_contents(window: tauri::WebviewWindow, path: String) -> Result<String, String> {
    if !is_inspector_window_label(window.label()) {
        return Err("Reading Inspector files is only permitted from an Inspector window.".to_string());
    }
    if !get_developer_tools() {
        return Err("Inspector file access requires Expert mode (App Settings).".to_string());
    }
    let sessions_dir = profile_sessions_dir()?;
    let allowed_roots = vec![sessions_dir, vm::vm_library_path()];
    read_scoped_inspector_file(Path::new(&path), &allowed_roots, MAX_READ_FILE_BYTES)
}

#[tauri::command]
fn save_profile_session(window: tauri::WebviewWindow, session: String) -> Result<String, String> {
    if !is_inspector_window_label(window.label()) {
        return Err("Saving profile sessions is only permitted from an Inspector window.".to_string());
    }
    if !get_developer_tools() {
        return Err("Saving profile sessions requires Expert mode (App Settings).".to_string());
    }
    if session.len() > MAX_PROFILE_SESSION_BYTES {
        return Err(format!(
            "Profile session exceeds maximum size of {} bytes",
            MAX_PROFILE_SESSION_BYTES
        ));
    }
    let dir = profile_sessions_dir()?;
    let path = save_profile_session_to_dir(&dir, &session)?;
    Ok(path.to_string_lossy().to_string())
}

#[tauri::command]
async fn rpc_get_profile(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<String, String> {
    let _ = &state;
    run_blocking_state(app, "Profile RPC", move |s| {
        rpc_get_string_for_state(&id, s, rpc_client::METHOD_GET_PROFILE)
    })
    .await
}

#[tauri::command]
async fn rpc_get_fallbacks(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<String, String> {
    let _ = &state;
    run_blocking_state(app, "Fallbacks RPC", move |s| {
        rpc_get_string_for_state(&id, s, rpc_client::METHOD_GET_FALLBACKS)
    })
    .await
}

#[tauri::command]
async fn rpc_get_opcode_mix(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<String, String> {
    let _ = &state;
    run_blocking_state(app, "Opcode mix RPC", move |s| {
        rpc_get_string_for_state(&id, s, rpc_client::METHOD_GET_OPCODE_MIX)
    })
    .await
}

#[tauri::command]
async fn rpc_get_heatmap(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<String, String> {
    let _ = &state;
    run_blocking_state(app, "Heatmap RPC", move |s| {
        rpc_get_string_for_state(&id, s, rpc_client::METHOD_GET_HEATMAP)
    })
    .await
}

#[tauri::command]
async fn rpc_get_timing(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<String, String> {
    let _ = &state;
    run_blocking_state(app, "Timing RPC", move |s| {
        rpc_get_string_for_state(&id, s, rpc_client::METHOD_GET_TIMING)
    })
    .await
}

fn rpc_ui_snapshot_for_state(id: &str, state: &AppState) -> Result<String, String> {
    // Borrow the persistent RPC client so state.running is unlocked during the
    // blocking UDS round-trip (the emulator mailbox wait can take up to 1s).
    rpc_get_string_for_state(id, state, rpc_client::METHOD_UI_SNAPSHOT)
}

#[tauri::command]
async fn rpc_ui_snapshot(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<String, String> {
    let _ = &state;
    run_blocking_state(app, "UI snapshot RPC", move |s| {
        rpc_ui_snapshot_for_state(&id, s)
    })
    .await
}

#[tauri::command]
fn get_vm_inspector(id: String, state: State<AppState>) -> Result<VmInspectorState, String> {
    let map = state.inspector.lock().map_err(|e| e.to_string())?;
    Ok(map.get(&id).cloned().unwrap_or_default())
}

#[tauri::command]
fn get_vde_launch_report(id: String, state: State<AppState>) -> Result<Option<vde_setup::LaunchReport>, String> {
    let map = state.inspector.lock().map_err(|e| e.to_string())?;
    Ok(map.get(&id).and_then(|vm| vm.vde_launch.clone()))
}

#[tauri::command]
fn generate_bug_report(
    id: String,
    ui_screenshot_b64: Option<String>,
    state: State<AppState>,
) -> Result<String, String> {
    let vm_dir = vm::vm_dir_for(&id);
    // Capture a fresh live SDL3 console screenshot before packaging when running in SDL3 mode,
    // so the report includes the current guest screen without depending on the 10s thumbnail timer.
    let sdl3_session = state
        .running
        .lock()
        .ok()
        .and_then(|running| {
            running.get(&id).and_then(|vm| {
                (vm.console_transport == vm::ConsoleTransport::Sdl3).then(|| {
                    u32::try_from(vm.run_id.load(Ordering::Acquire))
                        .unwrap_or(1)
                        .max(1)
                })
            })
        });
    if let Some(session) = sdl3_session {
        let _ = capture_sdl3_console_screenshot_from_vm_dir(&vm_dir, session);
    }
    let profile = serde_json::to_value(vm::get_profile(&id)?).map_err(|e| e.to_string())?;
    let inspector = state.inspector.lock().ok()
        .and_then(|map| map.get(&id).map(serde_json::to_value))
        .transpose().map_err(|e| e.to_string())?;
    let ui_screenshot = ui_screenshot_b64.as_deref()
        .and_then(|value| value.strip_prefix("data:image/png;base64,"))
        .and_then(|value| base64_decode(value).ok());

    let mut env_info = String::new();
    env_info.push_str(&format!(
        "SheepStation version: {}\n",
        env!("CARGO_PKG_VERSION")
    ));
    env_info.push_str(&format!("Report issues at: {}/issues\n", PROJECT_REPO_URL));
    env_info.push_str(&format!("OS: {}\n", std::env::consts::OS));
    env_info.push_str(&format!("Arch: {}\n", std::env::consts::ARCH));
    if let Ok(output) = std::process::Command::new("sw_vers").output() {
        env_info.push_str(&format!(
            "macOS: {}",
            String::from_utf8_lossy(&output.stdout)
        ));
    }
    let emulator = find_emulator_binary().ok();
    let home = dirs::home_dir();
    let report = bug_report::Report {
        vm_dir: &vm_dir,
        home: home.as_deref(),
        profile,
        inspector,
        environment: &env_info,
        emulator: emulator.as_deref(),
        ui_screenshot: ui_screenshot.as_deref(),
    };

    let ts = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .unwrap_or_default()
        .as_nanos();
    let zip_path = vm_dir.join(format!("bug-report-{ts}.zip"));
    let zip_file = std::fs::OpenOptions::new().write(true).create_new(true)
        .open(&zip_path).map_err(|e| e.to_string())?;
    if let Err(error) = report.write_zip(zip_file) {
        let _ = std::fs::remove_file(&zip_path);
        return Err(error.to_string());
    }
    Ok(zip_path.to_string_lossy().to_string())
}

fn base64_decode(input: &str) -> Result<Vec<u8>, String> {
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
    let mut out = Vec::with_capacity(input.len() * 3 / 4);
    let bytes: Vec<u8> = input
        .bytes()
        .filter(|&b| b != b'\n' && b != b'\r' && b != b' ')
        .collect();
    for chunk in bytes.chunks(4) {
        if chunk.len() < 2 {
            break;
        }
        let a = TABLE.get(chunk[0] as usize).copied().unwrap_or(0);
        let b = TABLE.get(chunk[1] as usize).copied().unwrap_or(0);
        out.push((a << 2) | (b >> 4));
        if chunk.len() > 2 && chunk[2] != b'=' {
            let c = TABLE.get(chunk[2] as usize).copied().unwrap_or(0);
            out.push((b << 4) | (c >> 2));
            if chunk.len() > 3 && chunk[3] != b'=' {
                let d = TABLE.get(chunk[3] as usize).copied().unwrap_or(0);
                out.push((c << 6) | d);
            }
        }
    }
    Ok(out)
}

fn send_vm_signal(pid: u32, signal: i32, action: &str) -> Result<(), String> {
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

fn send_signal_to_vm_process_tree(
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

#[tauri::command]
fn request_guest_shutdown(id: String, state: State<AppState>) -> Result<(), String> {
    let was_sleeping = state
        .sleeping_vm_ids
        .lock()
        .map(|g| g.contains(&id))
        .unwrap_or(false);
    if was_sleeping {
        let _ = perform_vm_sleep(None, &state, &id, false, "shutdown", false);
    }
    let mut running = state.running.lock().map_err(|e| e.to_string())?;
    let vm = running.get_mut(&id).ok_or("That Mac is not running")?;
    let pid = if vm.managed_by_sheep {
        // WHY resolve the leased emulator instead of accepting a signal at the
        // sheep wrapper: a live wrapper may still be queued before it has
        // launched the guest. Requiring the published emulator proves there is
        // a real SIGUSR1 consumer; SheepShaver then injects the ADB Power key
        // and lets Classic Mac OS own its dialog, flushes, and final PowerOff.
        // Force stop is the separate SIGTERM-to-wrapper path below.
        managed_emulator_pid(&id, vm.child.id())?
    } else {
        vm.child.id()
    };
    if let Some(sound) = vm.startup_sound.as_mut() {
        sound.stop();
    }
    #[cfg(unix)]
    let sent = send_vm_signal(pid, libc::SIGUSR1, "request guest shutdown");
    #[cfg(not(unix))]
    let sent = send_vm_signal(pid, 0, "request guest shutdown");
    // #3013: start the wait only once the request really went out; a refused signal must not
    // later claim "Mac OS has not shut down yet" about a request that never reached it.
    if sent.is_ok() {
        if let Ok(mut watch) = vm.shutdown_watch.lock() {
            watch.request(now_unix_ms());
        }
    }
    sent
}

/// Wall-clock ms since the Unix epoch, the same clock the frontend's `Date.now()` reads.
fn now_unix_ms() -> u64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_millis() as u64)
        .unwrap_or(0)
}

/// #3013: the current run's pending Shut Down, if any. `None` when the Mac is not running or no
/// Shut Down has been requested in this run. The frontend decides from `requestedAtMs` and
/// `stallAfterMs` when to call it not finished; this never stops the Mac.
#[tauri::command]
fn get_shutdown_watch(
    id: String,
    state: State<AppState>,
) -> Result<Option<shutdown_watch::ShutdownWatchView>, String> {
    let running = state.running.lock().map_err(|e| e.to_string())?;
    let Some(vm) = running.get(&id) else {
        return Ok(None);
    };
    vm.shutdown_watch
        .lock()
        .map(|watch| watch.view())
        .map_err(|e| e.to_string())
}

/// Only managed New World Macs outside New Classic (`MachineProfileIsNewWorld()` in C++)
/// restart in-process on `SIGHUP` / `CUDA_CMD_RESET_SYSTEM`; Old World and New Classic stop
/// cleanly (`power_off_requested = true`, exit 0) instead of restarting (`main_unix.cpp`).
fn guest_restart_refusal(managed_by_sheep: bool, architecture: &str) -> Result<(), String> {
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

#[tauri::command]
fn request_guest_restart(id: String, state: State<AppState>) -> Result<u64, String> {
    request_guest_restart_for_state(&id, &state)
}

fn request_guest_restart_for_state(id: &str, state: &AppState) -> Result<u64, String> {
    let was_sleeping = state
        .sleeping_vm_ids
        .lock()
        .map(|g| g.contains(id))
        .unwrap_or(false);
    if was_sleeping {
        let _ = perform_vm_sleep(None, state, id, false, "restart", false);
    }
    let mut running = state.running.lock().map_err(|e| e.to_string())?;
    let vm = running.get_mut(id).ok_or("That Mac is not running")?;
    let profile = vm::get_profile(id)?;
    let architecture = system_architecture::effective(&profile);
    guest_restart_refusal(vm.managed_by_sheep, architecture)?;
    // Return the identity from this same supervised entry. The frontend must fence it before its
    // next status poll; relying on a separate launch-times poll would leave a stale-reply gap.
    let run_id = vm.run_id.load(Ordering::Acquire);
    // WHY use the same exact-consumer check as shutdown: accepting SIGHUP at a queued
    // wrapper would report success before any guest existed. SheepShaver turns SIGHUP into
    // an authentic CUDA RESET inside the same emulator process (#3360).
    let pid = managed_emulator_pid(id, vm.child.id())?;
    if let Some(sound) = vm.startup_sound.as_mut() {
        sound.stop();
    }
    #[cfg(unix)]
    send_vm_signal(pid, libc::SIGHUP, "request guest restart")?;
    #[cfg(not(unix))]
    send_vm_signal(pid, 0, "request guest restart")?;
    Ok(run_id)
}

fn force_stop_vm_for_state(id: &str, state: &AppState) -> Result<(), String> {
    let mut running = state.running.lock().map_err(|e| e.to_string())?;
    let vm = running.get_mut(id).ok_or("That Mac is not running")?;
    if let Some(sound) = vm.startup_sound.as_mut() {
        sound.stop();
    }
    // Managed NewWorld runs must terminate through the wrapper so its dump and
    // slot-lease cleanup still complete, while signaling the isolated process group
    // ensures descendants do not survive if the wrapper dies first.
    #[cfg(unix)]
    return send_signal_to_vm_process_tree(
        Some(id),
        vm.managed_by_sheep,
        vm.child.id(),
        libc::SIGTERM,
        "force stop this Mac",
    );
    #[cfg(not(unix))]
    send_vm_signal(vm.child.id(), 0, "force stop this Mac")
}

#[tauri::command]
fn force_stop_vm(id: String, state: State<AppState>) -> Result<(), String> {
    force_stop_vm_for_state(&id, &state)
}

#[tauri::command]
fn get_running_vms(app: tauri::AppHandle, state: State<AppState>) -> Vec<String> {
    let (candidates, reaped_threads): (Vec<(String, u64)>, Vec<std::thread::JoinHandle<()>>) = {
        let mut running = state.running.lock().unwrap_or_else(|e| e.into_inner());
        let (_, threads) = refresh_running_vms_collecting(&mut running, &state.inspector);
        (
            running
                .iter()
                .map(|(id, vm)| (id.clone(), vm.run_id.load(Ordering::Acquire)))
                .collect(),
            threads,
        )
    };
    join_reaped_threads(reaped_threads);
    let active_ids: HashSet<&str> = candidates.iter().map(|(id, _)| id.as_str()).collect();
    if let Ok(mut sleeping) = state.sleeping_vm_ids.lock() {
        sleeping.retain(|id| active_ids.contains(id.as_str()));
    }
    if let Ok(mut paused) = state.host_sleep_paused_vm_ids.lock() {
        paused.retain(|id| active_ids.contains(id.as_str()));
    }
    converge_pending_volumes_nonblocking(&app, &candidates, &state);
    sync_dock_emblem_from_app(&app);
    candidates.into_iter().map(|(id, _)| id).collect()
}

struct WritableConvergeGuard {
    in_flight: Arc<Mutex<HashSet<(String, u64)>>>,
    key: (String, u64),
}

impl Drop for WritableConvergeGuard {
    fn drop(&mut self) {
        let mut set = self.in_flight.lock().unwrap_or_else(|e| e.into_inner());
        set.remove(&self.key);
    }
}

/// Lock ordering: always acquire `writable_converged` before `writable_converging`.
fn claim_pending_volume_convergences(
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

fn converge_one_pending_volume(id: &str, run_id: u64, state: &AppState) {
    let Ok(profile) = vm::get_profile(id) else {
        return;
    };
    let vm_dir = vm::vm_dir_for(id);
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

fn converge_pending_volumes_nonblocking(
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

/// The display time and unique supervisor generation of each supervised Mac, keyed by VM id.
///
/// Separate from `get_running_vms` so its shape stays a plain list of ids: every window polls that
/// one, and only the Library displays elapsed time.
#[tauri::command]
fn get_vm_launch_times(state: State<AppState>) -> HashMap<String, VmLaunchInfo> {
    let (times, reaped_threads) = {
        let mut running = state.running.lock().unwrap_or_else(|e| e.into_inner());
        let (_, threads) = refresh_running_vms_collecting(&mut running, &state.inspector);
        let times = running
            .iter()
            .map(|(id, vm)| {
                (
                    id.clone(),
                    VmLaunchInfo {
                        launched_at_ms: vm.launched_at_ms,
                        run_id: vm.run_id.load(Ordering::Acquire),
                        unclassic_disk_attached: vm.unclassic_disk_attached,
                    },
                )
            })
            .collect();
        (times, threads)
    };
    join_reaped_threads(reaped_threads);
    times
}

#[derive(serde::Serialize)]
#[serde(rename_all = "camelCase")]
struct VmLaunchInfo {
    launched_at_ms: u64,
    run_id: u64,
    unclassic_disk_attached: bool,
}

#[derive(Debug, Clone, serde::Serialize)]
#[serde(rename_all = "camelCase")]
struct MachineTypeStatus {
    configured: String,
    effective_next_start: String,
    running_as: Option<String>,
    host_has_internal_battery: bool,
}

#[tauri::command]
fn get_machine_type_status(
    id: String,
    state: State<AppState>,
) -> Result<MachineTypeStatus, String> {
    let profile = vm::get_profile(&id)?;
    let has_battery = machine_type::host_has_internal_battery();
    let configured = machine_type::configured(&profile).to_string();
    let effective_next_start = machine_type::resolve_for_startup(&profile, has_battery).to_string();
    let running_as = {
        let running = state.running.lock().map_err(|e| e.to_string())?;
        running
            .get(&id)
            .and_then(|vm| vm.resolved_machine_type.clone())
    };
    Ok(MachineTypeStatus {
        configured,
        effective_next_start,
        running_as,
        host_has_internal_battery: has_battery,
    })
}

/// Status belongs only to the currently supervised run. A stopped run's receipt remains in its
/// log, rather than being allowed to describe a later restart.
#[tauri::command]
fn get_guest_vm_runtime_status(
    id: String,
    state: State<AppState>,
) -> Result<Option<GuestVmRuntimeStatus>, String> {
    let running = state.running.lock().map_err(|e| e.to_string())?;
    let Some(vm) = running.get(&id) else {
        return Ok(None);
    };
    vm.guest_vm_runtime_status
        .lock()
        .map(|status| Some(status.clone()))
        .map_err(|e| e.to_string())
}

/// The launch-queue state of the currently supervised run, for a Console that opened after the
/// `launch-queue` event fired. `None` when the Mac is not running.
#[tauri::command]
fn get_launch_queue_state(
    id: String,
    state: State<AppState>,
) -> Result<Option<LaunchQueueState>, String> {
    let running = state.running.lock().map_err(|e| e.to_string())?;
    let Some(vm) = running.get(&id) else {
        return Ok(None);
    };
    vm.launch_queue
        .lock()
        .map(|q| Some(q.clone()))
        .map_err(|e| e.to_string())
}

/// #2979: the launcher's last report when this Mac's last launch stopped because its
/// boot-admission wait ran out, else `None`. Read by the Library and Console when they see the
/// Mac stop, so the refusal gets its own message instead of a plain "stopped".
#[tauri::command]
fn get_launch_admission_timeout(id: String, state: State<AppState>) -> Option<LaunchQueueState> {
    state.inspector.lock().ok()?.get(&id)?.admission_timeout.clone()
}

#[derive(Debug)]
enum VmLifecycleEvent {
    Stopped { id: String, code: Option<i32>, admission_timed_out: bool },
}

/// Reap completed wrappers and publish Stopped lifecycle events (#3360: guest Restart
/// runs in-process inside the same emulator PID; the #460 exit-75 relaunch path is retired).
/// Kept state-independent so the packaged acceptance CLI can exercise this production seam
/// without macOS Accessibility permission.
fn join_reaped_threads(handles: Vec<std::thread::JoinHandle<()>>) {
    for handle in handles {
        let _ = handle.join();
    }
}

fn refresh_running_vms(
    running: &mut HashMap<String, RunningVm>,
    inspector: &Arc<Mutex<HashMap<String, VmInspectorState>>>,
) -> Vec<VmLifecycleEvent> {
    let (events, threads) = refresh_running_vms_collecting(running, inspector);
    join_reaped_threads(threads);
    events
}

fn refresh_running_vms_collecting(
    running: &mut HashMap<String, RunningVm>,
    inspector: &Arc<Mutex<HashMap<String, VmInspectorState>>>,
) -> (Vec<VmLifecycleEvent>, Vec<std::thread::JoinHandle<()>>) {
    let mut dead: Vec<String> = Vec::new();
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
                    reaped_threads.push(reader);
                }
                if let Some(ev_thread) = r.event_thread.take() {
                    reaped_threads.push(ev_thread);
                }
                if let Some(thumb) = r.thumbnail_thread.take() {
                    reaped_threads.push(thumb);
                }
                let detail = format!(
                    "Target validation stopped before {} reached a settled Finder desktop (exit {:?}).",
                    vm::get_profile(id).ok().and_then(|profile|
                        native_target::NativeTarget::declared(profile.os_target.as_deref()).ok())
                        .map(|target| target.name()).unwrap_or("the declared Mac OS target"),
                    status.code()
                );
                record_background_manifest_result(id, "record failed target", vm::fail_native_target_boot(id, &detail), inspector, None);
                // #2979 / #3512: a launch that ended before admission never started a guest, and
                // a post-admission exit 70 (`EX_SOFTWARE`) means the emulator stopped fail-closed
                // (e.g. StartRuntime failure during Restart). Record it for Library and Console.
                let log_tail = inspector
                    .lock()
                    .ok()
                    .and_then(|states| states.get(id).map(|s| s.log_tail.clone()))
                    .unwrap_or_default();
                let admission_timeout = r.launch_queue.lock().ok().and_then(|q| {
                    boot_admission::exit_report(&q, status.code(), r.managed_by_sheep, &log_tail)
                });
                let admission_timed_out = admission_timeout.as_ref().is_some_and(|q| q.timed_out);
                if let Ok(mut states) = inspector.lock() {
                    states.entry(id.clone()).or_default().admission_timeout = admission_timeout;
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
    // Prune session-only disks while still holding the reaped child's bundle storage lock,
    // before dropping RunningVm releases `.storage.lock`.
    for (id, rv) in &removed {
        record_background_manifest_result(
            id,
            "prune session-only disks",
            vm::prune_session_only_volumes_with_lock(id, &rv._storage_lock),
            inspector,
            None,
        );
    }
    drop(removed);
    // #3013: a journey Mac's Software Update schedule is turned off at a STOP, after the entry
    // (and with it the run's storage lease) is gone, so the step takes the lease itself and the
    // Mac cannot be relaunched mid-edit.
    // Failures are recorded in the Mac's receipt and here; they never block the stop itself.
    for event in &events {
        let VmLifecycleEvent::Stopped { id, .. } = event;
        match software_update::after_stop(id) {
            Ok(Some(receipt)) => eprintln!(
                "[SU-SCHEDULE] '{}': {} ({})", id, receipt.state,
                receipt.before_schedule.as_deref().or(receipt.detail.as_deref()).unwrap_or("-")),
            Ok(None) => {}
            Err(detail) => eprintln!("[SU-SCHEDULE] '{}': not applied at this stop: {}", id, detail),
        }
    }
    (events, reaped_threads)
}

fn acceptance_arg(args: &[String], name: &str) -> Result<String, String> {
    args.windows(2)
        .find(|pair| pair[0] == name)
        .map(|pair| pair[1].clone())
        .ok_or_else(|| format!("missing required {}", name))
}

fn acceptance_env(args: &[String]) -> Result<HashMap<String, String>, String> {
    let mut vars = HashMap::new();
    for (index, arg) in args.iter().enumerate() {
        if arg != "--env" {
            continue;
        }
        let assignment = args
            .get(index + 1)
            .ok_or("--env requires KEY=VALUE".to_string())?;
        let (key, value) = assignment
            .split_once('=')
            .ok_or("--env requires KEY=VALUE".to_string())?;
        vars.insert(key.to_string(), value.to_string());
    }
    Ok(vars)
}

fn acceptance_emit(payload: serde_json::Value) {
    use std::io::Write;
    println!("{}", payload);
    std::io::stdout().flush().ok();
}

/// Explicit non-GUI surface for #475's packaged lifecycle gate. It calls the same production
/// create/launch/restart/mark-installed functions as Tauri commands, but keeps all VM state under
/// a caller-supplied isolated library. Guest interaction is authentic ADB, driven over RPC input
/// and SHM frames when a ui-test `launch` names the harness as console owner (#29).
fn run_acceptance_cli(args: &[String]) -> Result<i32, String> {
    let command = args.first().ok_or(
        "usage: silicon-sheep --acceptance <create|profile|set-system-architecture|revert-newclassic-snapshot|delete-newclassic-snapshot|set-graphics-adapter|set-sheepssl|set-sheepssl-simplify|mark-installed|set-shared-folder|disconnect-shared-folder|plan-import|plan-backup|backup|list-backups|restore|create-work-disk|create-exchange|plan-removable-import|import-removable|reconnect-removable|disconnect-exchange|import-exchange|export-exchange|insert-optical|insert-guest-tools|eject-optical|volume-probe|launch> ...".to_string(),
    )?;
    let library =
        vm::set_acceptance_vm_library(Path::new(&acceptance_arg(args, "--library")?).into())?;

    match command.as_str() {
        "create" => {
            let request_path = acceptance_arg(args, "--request")?;
            let request: CreateVmRequest = serde_json::from_slice(
                &std::fs::read(&request_path)
                    .map_err(|e| format!("Could not read create request: {}", e))?,
            )
            .map_err(|e| format!("Could not parse create request: {}", e))?;
            let profile = create_vm_impl(request)?;
            acceptance_emit(serde_json::json!({
                "event": "created",
                "library": library,
                "profile": profile,
            }));
            Ok(0)
        }
        // #3013 part 3: the existing-Mac offer's production seams (the WebView calls the same
        // functions through its commands). "Not Now" persists nothing, so it needs no seam.
        "su-offers" => {
            let offers = software_update::offers(&HashSet::new(), &HashSet::new());
            acceptance_emit(serde_json::json!({"event": "suOffers", "offers": offers}));
            Ok(0)
        }
        "su-apply" => {
            let receipt = software_update::apply_offer(&acceptance_arg(args, "--id")?, false)?;
            acceptance_emit(serde_json::json!({"event": "suApplied", "receipt": receipt}));
            Ok(0)
        }
        "su-decline" => {
            let receipt = software_update::decline_offer(&acceptance_arg(args, "--id")?)?;
            acceptance_emit(serde_json::json!({"event": "suDeclined", "receipt": receipt}));
            Ok(0)
        }
        "profile" => {
            let profile = vm::get_profile(&acceptance_arg(args, "--id")?)?;
            acceptance_emit(serde_json::json!({"event": "profile", "profile": profile}));
            Ok(0)
        }
        // #2681: the Settings switch's production seam, for packaged/live acceptance.
        "set-native-nvram" => {
            let id = acceptance_arg(args, "--id")?;
            let on = match acceptance_arg(args, "--state")?.as_str() {
                "on" => true,
                "off" => false,
                _ => return Err("--state must be on or off".into()),
            };
            let profile = vm::set_native_nvram(&id, on)?;
            acceptance_emit(serde_json::json!({
                "event": "nativeNvramSet", "profile": profile,
                "status": vm::native_nvram_status(&profile),
            }));
            Ok(0)
        }
        // Same stopped reset boundary as the Configure action. This is the
        // packaged acceptance seam, not an alternate metadata/Store producer.
        "reset-native-nvram" => {
            let id = acceptance_arg(args, "--id")?;
            let result = reset_stopped_native_nvram(&id)?;
            acceptance_emit(serde_json::json!({
                "event": "nativeNvramReset", "reset": result, "profile": vm::get_profile(&id)?,
            }));
            Ok(0)
        }
        // #2871: the Settings → Advanced "System architecture" seam, for packaged acceptance.
        "set-system-architecture" => {
            let id = acceptance_arg(args, "--id")?;
            let parsed = system_architecture::parse_setting(&acceptance_arg(args, "--architecture")?)?;
            vm::set_system_architecture(&id, parsed)?;
            let profile = vm::get_profile(&id)?;
            acceptance_emit(serde_json::json!({
                "event": "systemArchitectureSet",
                "architecture": system_architecture::effective(&profile),
                "profile": profile,
            }));
            Ok(0)
        }
        // #2871: the Settings → Advanced snapshot actions, for packaged acceptance.
        "revert-newclassic-snapshot" => {
            let profile = vm::revert_newclassic_snapshot(&acceptance_arg(args, "--id")?)?;
            acceptance_emit(serde_json::json!({"event": "newClassicSnapshotReverted", "profile": profile}));
            Ok(0)
        }
        "delete-newclassic-snapshot" => {
            let profile = vm::delete_newclassic_snapshot(&acceptance_arg(args, "--id")?)?;
            acceptance_emit(serde_json::json!({"event": "newClassicSnapshotDeleted", "profile": profile}));
            Ok(0)
        }
        // #3757: app-launched e2e lanes pin SheepSSL here. NS_SHEEPSSL overlays are scrubbed
        // from every app launch, so the Mac's own prefs are the only way to pin it.
        "set-sheepssl" => {
            let id = acceptance_arg(args, "--id")?;
            let choice = acceptance_arg(args, "--choice")?;
            let profile = set_sheepssl_stopped(&id, &choice)?;
            let prefs = prefs::load_prefs(&vm::vm_dir_for(&id).join("prefs"))?;
            acceptance_emit(serde_json::json!({
                "event": "sheepsslSet",
                "choice": choice,
                "pref": prefs.get(SHEEPSSL_PREF),
                "profile": profile,
            }));
            Ok(0)
        }
        // #47: the same seam for "Simplify modern web pages" (NS_SHEEPSSL_SIMPLIFY is scrubbed
        // from app launches too).
        "set-sheepssl-simplify" => {
            let id = acceptance_arg(args, "--id")?;
            let choice = acceptance_arg(args, "--choice")?;
            let profile = set_sheepssl_simplify_stopped(&id, &choice)?;
            let prefs = prefs::load_prefs(&vm::vm_dir_for(&id).join("prefs"))?;
            acceptance_emit(serde_json::json!({
                "event": "sheepsslSimplifySet",
                "choice": choice,
                "pref": prefs.get(SHEEPSSL_SIMPLIFY_PREF),
                "profile": profile,
            }));
            Ok(0)
        }
        "set-graphics-adapter" => {
            let id = acceptance_arg(args, "--id")?;
            let adapter = acceptance_arg(args, "--adapter")?;
            let remember = match args
                .windows(2)
                .find(|p| p[0] == "--remember")
                .map(|p| p[1].as_str())
            {
                Some("true") => Some(true),
                Some("false") => Some(false),
                Some(_) => {
                    return Err("--remember must be 'true' or 'false'".to_string());
                }
                None => None,
            };
            let profile = set_graphics_adapter_stopped(&id, &adapter, remember)?;
            acceptance_emit(serde_json::json!({
                "event": "graphicsAdapterSet",
                "adapter": vm::resolve_graphics_adapter(&profile)?,
                "profile": profile
            }));
            Ok(0)
        }
        "set-rom" => {
            let id = acceptance_arg(args, "--id")?;
            let path = args.windows(2).find(|p| p[0] == "--path").map(|p| p[1].as_str());
            let profile = set_newworld_rom_override_stopped(&id, path)?;
            acceptance_emit(serde_json::json!({"event": "romSelectionSet", "profile": profile}));
            Ok(0)
        }
        "plan-import" => {
            let path = acceptance_arg(args, "--path")?;
            let plan = preflight_newworld_system_disk_sync(&path, None)?;
            acceptance_emit(serde_json::json!({"event": "importPlan", "plan": plan}));
            Ok(0)
        }
        "mark-installed" => {
            let profile = mark_vm_installed_stopped(&acceptance_arg(args, "--id")?)?;
            acceptance_emit(serde_json::json!({"event": "markedInstalled", "profile": profile}));
            Ok(0)
        }
        "set-shared-folder" => {
            let id = acceptance_arg(args, "--id")?;
            let path = acceptance_arg(args, "--path")?;
            let setting = set_shared_folder_impl(&id, Some(Path::new(&path)))?;
            acceptance_emit(serde_json::json!({
                "event": "sharedFolderSet", "setting": setting,
            }));
            Ok(0)
        }
        "disconnect-shared-folder" => {
            let id = acceptance_arg(args, "--id")?;
            let setting = set_shared_folder_impl(&id, None)?;
            acceptance_emit(serde_json::json!({
                "event": "sharedFolderDisconnected", "setting": setting,
            }));
            Ok(0)
        }
        "plan-backup" => {
            let plan = vm::backup_plan(&acceptance_arg(args, "--id")?)?;
            acceptance_emit(serde_json::json!({"event": "backupPlan", "plan": plan}));
            Ok(0)
        }
        "backup" => {
            let backup = vm::create_disk_backup(&acceptance_arg(args, "--id")?, true)?;
            acceptance_emit(serde_json::json!({"event": "backedUp", "backup": backup}));
            Ok(0)
        }
        "list-backups" => {
            let backups = vm::list_disk_backups(&acceptance_arg(args, "--id")?)?;
            acceptance_emit(serde_json::json!({"event": "backups", "backups": backups}));
            Ok(0)
        }
        "restore" => {
            let id = acceptance_arg(args, "--id")?;
            let backup_id = acceptance_arg(args, "--backup-id")?;
            let detail = vm::restore_disk_backup(&id, &backup_id)?;
            let profile = vm::get_profile(&id)?;
            acceptance_emit(serde_json::json!({
                "event": "restored", "detail": detail, "profile": profile,
            }));
            Ok(0)
        }
        // The Work Disk create, driven through the SHIPPED binary rather than a test that
        // calls `vm::create_work_disk` in-process. The size ceiling is the reason this
        // exists: a volume past the old 2000 MB cap has to be measured end to end -- made
        // by the packaged app, mounted by Mac OS, written to, and structurally checked --
        // and a gate that reached the create any other way would not be measuring the app.
        "create-work-disk" => {
            let profile = vm::create_work_disk(
                &acceptance_arg(args, "--id")?,
                &acceptance_arg(args, "--name")?,
                acceptance_arg(args, "--size-mb")?
                    .parse::<u64>()
                    .map_err(|_| "--size-mb must be a whole number of megabytes".to_string())?,
            )?;
            acceptance_emit(serde_json::json!({
                "event": "workDiskCreated", "profile": profile,
            }));
            Ok(0)
        }
        "create-exchange" => {
            let profile = vm::create_managed_exchange_disk(&acceptance_arg(args, "--id")?)?;
            acceptance_emit(serde_json::json!({
                "event": "exchangeCreated", "profile": profile,
            }));
            Ok(0)
        }
        "plan-removable-import" => {
            let id = acceptance_arg(args, "--id")?;
            let path = acceptance_arg(args, "--path")?;
            let plan = vm::removable_disk_import_plan(&id, &path)?;
            acceptance_emit(serde_json::json!({"event": "removableImportPlan", "plan": plan}));
            Ok(0)
        }
        "import-removable" => {
            let id = acceptance_arg(args, "--id")?;
            let path = acceptance_arg(args, "--path")?;
            let profile = vm::import_removable_disk_image(&id, &path, true)?;
            acceptance_emit(serde_json::json!({"event": "removableImported", "profile": profile}));
            Ok(0)
        }
        "reconnect-removable" => {
            let profile = vm::reconnect_imported_removable_disk(&acceptance_arg(args, "--id")?)?;
            acceptance_emit(
                serde_json::json!({"event": "removableReconnected", "profile": profile}),
            );
            Ok(0)
        }
        "disconnect-exchange" => {
            let profile = vm::set_managed_exchange_disk(&acceptance_arg(args, "--id")?, None)?;
            acceptance_emit(serde_json::json!({
                "event": "exchangeDisconnected", "profile": profile,
            }));
            Ok(0)
        }
        "import-exchange" => {
            let id = acceptance_arg(args, "--id")?;
            let path = acceptance_arg(args, "--path")?;
            let transfer = vm::import_exchange_file(&id, Path::new(&path))?;
            acceptance_emit(serde_json::json!({
                "event": "exchangeImported", "transfer": transfer,
            }));
            Ok(0)
        }
        "export-exchange" => {
            let id = acceptance_arg(args, "--id")?;
            let guest_name = acceptance_arg(args, "--guest-name")?;
            let destination = acceptance_arg(args, "--destination")?;
            let transfer = vm::export_exchange_file(&id, &guest_name, Path::new(&destination))?;
            acceptance_emit(serde_json::json!({
                "event": "exchangeExported", "transfer": transfer,
            }));
            Ok(0)
        }
        "insert-optical" => {
            let id = acceptance_arg(args, "--id")?;
            let path = acceptance_arg(args, "--path")?;
            let mut client = rpc_client::RpcClient::connect_from_vm(&vm::vm_dir_for(&id))?;
            let selection = external_live_rom(&id, &client)?;
            let profile = insert_runtime_optical_impl(&id, &path, Some(&mut client), Some(&selection), None)?;
            acceptance_emit(serde_json::json!({"event": "opticalInserted", "profile": profile}));
            Ok(0)
        }
        // #3757: Insert Guest Tools against a Mac another `--acceptance launch` is running. A
        // connected RPC socket is this seam's "running"; the tray check is the command's own.
        "insert-guest-tools" => {
            let id = acceptance_arg(args, "--id")?;
            let profile = vm::get_profile(&id)?;
            let client = rpc_client::RpcClient::connect_from_vm(&vm::vm_dir_for(&id));
            if let Some(reason) = guest_tools_insert_refusal(client.is_ok(), &profile) {
                return Err(reason);
            }
            let mut client = client?;
            let disc = prepare_guest_tools_disc(false)?;
            let selection = external_live_rom(&id, &client)?;
            let path = disc.path.to_string_lossy().into_owned();
            insert_runtime_optical_impl(&id, &path, Some(&mut client), Some(&selection), None)?;
            let profile = vm::set_guest_tools_seen(
                &id,
                guest_tools::SeenGuestTools::from_stamp(&disc.stamp),
            )?;
            acceptance_emit(serde_json::json!({
                "event": "guestToolsInserted", "profile": profile, "disc": path,
                "rebuilt": disc.rebuilt, "stamp": disc.stamp,
            }));
            Ok(0)
        }
        "eject-optical" => {
            let id = acceptance_arg(args, "--id")?;
            let mut client = rpc_client::RpcClient::connect_from_vm(&vm::vm_dir_for(&id))?;
            let profile = eject_runtime_optical_impl(&id, Some(&mut client))?;
            acceptance_emit(serde_json::json!({"event": "opticalEjected", "profile": profile}));
            Ok(0)
        }
        // ONE real path through THIS client, against a live guest (#1012).
        //
        // Every writable-volume gate drives `sse2e/volumes.py`, so the emulator's CONTRACT
        // is measured while the client the packaged app actually uses is covered only by
        // unit tests against a socket pair. That is the exact structure by which #1003
        // shipped a feature dead in the `.app` behind 689 green tests: the gates invoked
        // `sheep` from the worktree, never the artifact a user runs.
        //
        // This walks every framing shape the feature has -- string+int32 (attach), plain
        // string (window open/close, detach) and no-argument (list) -- through
        // `rpc_client.rs` itself. A length or tag mistake desynchronises the connection
        // rather than failing one call, so a later verb reading the previous verb's bytes
        // is precisely what this is here to catch.
        "volume-probe" => {
            let id = acceptance_arg(args, "--id")?;
            let path = acceptance_arg(args, "--path")?;
            let mut client = rpc_client::RpcClient::connect_from_vm(&vm::vm_dir_for(&id))?;
            let step = |label: &str, reply: Result<String, String>| -> Result<(), String> {
                let reply = reply?;
                let status = volumes::parse_status(&reply)?;
                acceptance_emit(serde_json::json!({
                    "event": "volumeStep", "step": label,
                    "ok": status.ok, "outcome": status.outcome, "drive": status.drive,
                    "osErr": status.os_err, "volumeName": status.volume_name,
                    "elapsedMs": status.elapsed_ms, "busy": status.busy(),
                    "message": status.sentence(),
                }));
                Ok(())
            };
            step(
                "attach",
                client.with_read_timeout(VOLUME_RPC_TIMEOUT, |c| {
                    c.invoke_string_int32(rpc_client::METHOD_VOLUME_ATTACH, &path, 0)
                }),
            )?;

            // Between two framed calls, so a desynchronised stream shows up here as a
            // listing that cannot be parsed or does not contain the path just attached.
            let listing_reply = client.with_read_timeout(VOLUME_LIST_TIMEOUT, |c| {
                c.invoke_get_string(rpc_client::METHOD_VOLUME_LIST)
            })?;
            let listing = volumes::parse_listing(&listing_reply)?;
            acceptance_emit(serde_json::json!({
                "event": "volumeList", "driverOpen": listing.driver_open,
                "refnum": listing.refnum, "count": listing.count,
                "windowRefusals": listing.window_refusals,
                "found": listing.volumes.iter().any(|v| v.path == path),
                "mountState": listing.volumes.iter().find(|v| v.path == path)
                    .map(|v| v.mount_state.clone()).unwrap_or_default(),
            }));

            step(
                "window-open",
                client.with_read_timeout(VOLUME_RPC_TIMEOUT, |c| {
                    c.invoke_string(rpc_client::METHOD_VOLUME_WINDOW_OPEN, &path)
                }),
            )?;
            step(
                "window-close",
                client.with_read_timeout(VOLUME_RPC_TIMEOUT, |c| {
                    c.invoke_string(rpc_client::METHOD_VOLUME_WINDOW_CLOSE, &path)
                }),
            )?;
            step(
                "detach",
                client.with_read_timeout(VOLUME_RPC_TIMEOUT, |c| {
                    c.invoke_string(rpc_client::METHOD_VOLUME_DETACH, &path)
                }),
            )?;
            acceptance_emit(serde_json::json!({"event": "volumeProbeComplete"}));
            Ok(0)
        }
        "launch" => {
            let id = acceptance_arg(args, "--id")?;
            let env_vars = acceptance_env(args)?;
            // #29: optional, ui-test only; see CONSOLE_OWNER_OVERRIDE.
            if let Some(_pid) = acceptance_console_owner(args)? {
                #[cfg(feature = "ui-test")]
                CONSOLE_OWNER_OVERRIDE
                    .set(_pid)
                    .map_err(|_| "console owner already set".to_string())?;
            }
            let inspector = Arc::new(Mutex::new(HashMap::new()));
            let mut running = HashMap::new();
            let next_run_id = Arc::new(AtomicU64::new(1));
            let rv = spawn_vm(&id, Some(env_vars), &inspector, &running, None, &next_run_id)?;
            running.insert(id.clone(), rv);
            acceptance_emit(serde_json::json!({
                "event": "launched", "id": id, "library": library,
            }));

            loop {
                std::thread::sleep(std::time::Duration::from_millis(100));
                for event in refresh_running_vms(&mut running, &inspector) {
                    match event {
                        VmLifecycleEvent::Stopped { id, code, admission_timed_out } => {
                            // #3013: the journey step already ran inside refresh_running_vms;
                            // report its receipt state so the packaged lanes can check it.
                            let schedule = software_update::load_receipt(&vm::vm_dir_for(&id))
                                .ok().flatten().map(|r| r.state);
                            acceptance_emit(serde_json::json!({
                                "event": "stopped", "id": id, "code": code,
                                "admissionTimedOut": admission_timed_out,
                                "softwareUpdateSchedule": schedule,
                            }));
                            return Ok(if code == Some(0) { 0 } else { 3 });
                        }
                    }
                }
            }
        }
        _ => Err(format!("unknown acceptance command '{}'", command)),
    }
}

#[tauri::command]
fn import_from_prefs(prefs_path: String, name: String) -> Result<vm::VmProfile, String> {
    vm::import_from_prefs_file(&prefs_path, &name)
}

fn running_vm_disk_paths(state: &AppState) -> Vec<(String, Vec<String>)> {
    let running_ids: Vec<String> = {
        let running = state.running.lock().unwrap_or_else(|e| e.into_inner());
        running.keys().cloned().collect()
    };
    let mut out = Vec::new();
    for vm_id in running_ids {
        if let Ok(profile) = vm::get_profile(&vm_id) {
            let mut paths = profile.disk_paths.clone();
            if let Some(sys) = profile.system_disk {
                paths.push(sys);
            }
            if let Some(ex) = profile.exchange_disk {
                paths.push(ex);
            }
            if let Some(cd) = profile.runtime_optical_media {
                paths.push(cd);
            }
            for vol in profile.writable_volumes {
                paths.push(vol.path);
            }
            out.push((profile.name, paths));
        }
    }
    out
}

#[tauri::command]
fn export_mac_pointer(id: String, path: String) -> Result<String, String> {
    mac_pointer::export_mac_pointer(&id, Path::new(&path))
        .map(|written| written.to_string_lossy().into_owned())
}

#[tauri::command]
fn open_mac_pointer(path: String) -> Result<mac_pointer::MacPointerOpenResult, String> {
    mac_pointer::open_mac_pointer(Path::new(&path))
}

#[tauri::command]
async fn inspect_sheepvm_bundle(
    path: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<sheepvm_import::SheepvmInspectResult, String> {
    let _ = &state;
    run_blocking_state(app, "Inspect sheepvm bundle", move |s| {
        let running = running_vm_disk_paths(s);
        sheepvm_import::inspect_sheepvm_bundle(Path::new(&path), &running)
    })
    .await
}

#[tauri::command]
async fn import_sheepvm_bundle(
    path: String,
    name: Option<String>,
    allow_quarantined: Option<bool>,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<sheepvm_import::SheepvmImportResult, String> {
    let _ = &state;
    run_blocking_state(app, "Import sheepvm bundle", move |s| {
        let running = running_vm_disk_paths(s);
        sheepvm_import::import_sheepvm_bundle(
            Path::new(&path),
            name.as_deref(),
            allow_quarantined == Some(true),
            &running,
        )
    })
    .await
}

#[tauri::command]
fn check_file_quarantine(path: String) -> Result<bool, String> {
    mac_pointer::has_quarantine_xattr(Path::new(&path))
}

/// Thread-safe queue of file/bundle paths opened via `--open` or macOS `RunEvent::Opened`.
///
/// Cold-start AppleEvents (`RunEvent::Opened`) and CLI `--open PATH` arrive before the
/// WebView mounts its JS event listeners. Queuing here and letting the Library window drain
/// via `take_pending_open_paths` once ready guarantees zero dropped opens without
/// auto-booting. Credits: Em Adespoton (`adespoton`, `dadanobel/ptolemy#14`) and
/// Christian Bauer (Frodo 4.5).
#[derive(Default)]
struct PendingOpenQueue(Mutex<Vec<String>>);

impl PendingOpenQueue {
    fn new(initial: Vec<String>) -> Self {
        Self(Mutex::new(initial))
    }

    fn enqueue(&self, paths: Vec<String>) {
        let mut guard = self.0.lock().unwrap_or_else(|e| e.into_inner());
        for path in paths {
            if !path.is_empty() {
                guard.push(path);
            }
        }
    }

    fn drain(&self) -> Vec<String> {
        let mut guard = self.0.lock().unwrap_or_else(|e| e.into_inner());
        std::mem::take(&mut *guard)
    }
}

#[tauri::command]
fn take_pending_open_paths(queue: State<PendingOpenQueue>) -> Vec<String> {
    queue.drain()
}

fn strip_trailing_slash(raw: String) -> String {
    if raw.len() > 1 {
        raw.trim_end_matches('/').to_string()
    } else {
        raw
    }
}

fn normalize_open_arg(raw: &str) -> Result<String, String> {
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

fn parse_open_paths_from_args(args: &[String]) -> Result<Vec<String>, String> {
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
fn opened_urls_to_paths(urls: &[tauri::Url]) -> Vec<String> {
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
fn handle_run_event_opened(app: &tauri::AppHandle, urls: Vec<tauri::Url>) {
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

fn find_emulator_binary() -> Result<String, String> {
    emulator_locator::locate().map(|path| path.to_string_lossy().to_string())
}

fn find_faq_md() -> Option<std::path::PathBuf> {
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

#[tauri::command]
fn get_faq() -> Result<String, String> {
    let path = find_faq_md().ok_or("FAQ content is not available in this build.")?;
    std::fs::read_to_string(&path).map_err(|e| format!("Could not read FAQ: {}", e))
}

fn checkout_sheep_cli_candidate() -> Option<std::path::PathBuf> {
    // Release applications must not depend on a mutable build-machine checkout. Tests and
    // development builds may use it as a last resort when launched outside the source tree.
    #[cfg(any(test, debug_assertions))]
    return Some(std::path::PathBuf::from(env!("CARGO_MANIFEST_DIR"))
        .join("../../SheepShaver/tools/sheep"));
    #[cfg(not(any(test, debug_assertions)))]
    None
}

pub(crate) fn find_sheep_cli() -> Option<String> {
    find_sheep_cli_in(
        std::env::var("NS_SHEEP_CLI").ok().map(std::path::PathBuf::from),
        std::env::current_exe().ok(),
        std::env::current_dir().ok(),
        checkout_sheep_cli_candidate(),
    )
}

fn find_sheep_cli_in(
    explicit: Option<std::path::PathBuf>,
    executable: Option<std::path::PathBuf>,
    cwd: Option<std::path::PathBuf>,
    checkout: Option<std::path::PathBuf>,
) -> Option<String> {
    let mut candidates = Vec::new();
    if let Some(explicit) = explicit {
        candidates.push(explicit);
    }
    if let Some(exe) = executable {
        if let Some(dir) = exe.parent() {
            candidates.push(dir.join("../Resources/launcher/SheepShaver/tools/sheep"));
            candidates.push(dir.join("../../../../SheepShaver/tools/sheep"));
            candidates.push(dir.join("sheep"));
        }
    }
    if let Some(cwd) = cwd {
        candidates.push(cwd.join("SheepShaver/tools/sheep"));
        candidates.push(cwd.join("../SheepShaver/tools/sheep"));
    }
    // Preserve the runtime checkout's precedence even in development builds: the build tree
    // can contain a different launcher version. This fallback only supplies a missing runtime.
    candidates.extend(checkout);
    candidates
        .into_iter()
        .find(|p| p.is_file())
        .map(|p| p.canonicalize().unwrap_or(p).to_string_lossy().to_string())
}

/// The status line for a located engine, in the user's terms: which engine is in use and why.
fn emulator_status_for(located: emulator_locator::Located, bundled_available: bool) -> EmulatorStatus {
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
    let (identity, sheepssl_support, printer_contract) = engine_identity::scan_with_printer(&located.path);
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

fn current_emulator_status() -> EmulatorStatus {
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

#[tauri::command]
fn check_emulator_status() -> Result<EmulatorStatus, String> {
    Ok(current_emulator_status())
}

#[tauri::command]
fn set_emulator_binary_path(path: String) -> Result<EmulatorStatus, String> {
    let path = emulator_locator::save(std::path::Path::new(&path))?;
    Ok(emulator_status_for(
        emulator_locator::Located { path, source: emulator_locator::EngineSource::Chosen },
        emulator_locator::bundled().is_some(),
    ))
}

/// Forget a saved **Choose SheepShaver…** override and return to the engine inside the app
/// (#2529). Offered only when a bundled engine exists, so it can never strand the user.
#[tauri::command]
fn use_bundled_emulator() -> Result<EmulatorStatus, String> {
    if emulator_locator::bundled().is_none() {
        return Err("This copy of SheepStation has no built-in SheepShaver engine.".to_string());
    }
    emulator_locator::forget()?;
    Ok(current_emulator_status())
}

#[derive(serde::Serialize)]
#[serde(rename_all = "camelCase")]
struct EmulatorStatus {
    found: bool,
    path: String,
    detail: String,
    /// `bundled`, `chosen`, `environment` or `discovered`; empty when nothing was found.
    source: String,
    /// Whether this app carries its own engine, so the UI can offer to return to it.
    bundled_available: bool,
    /// Whether the engine carries the NewSheep marker (`engine_identity.rs`).
    identified: bool,
    /// Plain-language warning when it does not; shown, never enforced.
    warning: Option<String>,
    /// Whether the engine was built with the SheepSSL bridge (`--with-sheepssl`, #3725). Mac
    /// Settings shows the per-Mac SheepSSL setting as unavailable when false.
    sheepssl: bool,
    /// Whether this engine turns SheepSSL on for a Mac left on Automatic (the engine's
    /// `NewSheep-Engine-SheepSSL-Auto/on` marker, #3757). Mac Settings says "Automatic:
    /// currently on/off" from it.
    sheepssl_automatic_on: bool,
    /// Whether the engine reads the per-Mac `sheepssl_simplify` pref (#47, the
    /// `NewSheep-Engine-Capability/sheepssl-simplify/1` marker). Mac Settings greys "Simplify
    /// modern web pages" when false.
    sheepssl_simplify: bool,
    /// Whether that engine simplifies pages for a Mac left on Automatic
    /// (`NewSheep-Engine-SheepSSL-Simplify-Auto/on`).
    sheepssl_simplify_automatic_on: bool,
    /// Whether the engine carries the in-process PDF printer capability marker (Issue #13).
    printer: bool,
    /// Whether Ghostscript (`gs`) is available to convert guest PostScript to PDF.
    ghostscript_available: bool,
    /// Where Ghostscript was found: `"system"`, `"managed"`, or `"none"`.
    ghostscript_source: String,
    /// Whether SheepStation's managed Ghostscript converter is installed on disk.
    ghostscript_managed_installed: bool,
    /// Whether the bundled PDF converter manifest has a pinned download for this host.
    ghostscript_installer_available: bool,
    /// Version of the installed or available standalone Ghostscript PDF converter.
    ghostscript_version: String,
    /// Expected download size in bytes for the standalone Ghostscript converter archive.
    ghostscript_installer_bytes: u64,
    /// Default host directory where finished PDFs/PS files are saved.
    default_printer_dir: String,
}

/// When the bundled engine sits inside `SheepStation Machine.app/Contents/MacOS/SheepShaver`,
/// return the enclosing `.app` bundle so `xattr` clears/checks the helper bundle and its
/// `Contents/Frameworks/*.dylib` closure rather than only the Mach-O executable.
fn quarantine_target(path: &Path) -> &Path {
    if let Some(macos_dir) = path.parent().filter(|p| p.file_name().is_some_and(|n| n == "MacOS")) {
        if let Some(contents_dir) = macos_dir.parent().filter(|p| p.file_name().is_some_and(|n| n == "Contents")) {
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

#[tauri::command]
fn clear_quarantine() -> Result<String, String> {
    let emu = find_emulator_binary()?;
    let target = quarantine_target(Path::new(&emu));
    let output = std::process::Command::new("xattr")
        .arg("-cr")
        .arg(target)
        .output()
        .map_err(|e| format!("Failed to run xattr: {}", e))?;
    if output.status.success() {
        Ok(format!("Cleared quarantine on {}", target.display()))
    } else {
        let stderr = String::from_utf8_lossy(&output.stderr);
        Err(format!("xattr failed: {}", stderr))
    }
}

#[tauri::command]
fn check_quarantine() -> Result<bool, String> {
    let emu = match find_emulator_binary() {
        Ok(path) => path,
        Err(_) => return Ok(false),
    };
    let target = quarantine_target(Path::new(&emu));
    let output = std::process::Command::new("xattr")
        .arg("-r")
        .arg(target)
        .output()
        .map_err(|e| format!("xattr check failed: {}", e))?;
    let attrs = String::from_utf8_lossy(&output.stdout);
    Ok(attrs.contains("com.apple.quarantine"))
}

#[tauri::command]
fn open_vm_logs_folder(id: String) -> Result<(), String> {
    let logs_dir = vm::vm_dir_for(&id).join("logs");
    std::fs::create_dir_all(&logs_dir).ok();
    std::process::Command::new("open")
        .arg(&logs_dir)
        .spawn()
        .map_err(|e| format!("Failed to open Finder: {}", e))?;
    Ok(())
}

#[tauri::command]
fn reveal_vm_in_finder(id: String) -> Result<(), String> {
    let vm_dir = vm::vm_dir_for(&id);
    if !vm_dir.exists() {
        return Err("This Mac's folder was not found".to_string());
    }
    std::process::Command::new("open")
        .arg(&vm_dir)
        .spawn()
        .map_err(|e| format!("Failed to open Finder: {}", e))?;
    Ok(())
}

/// Whether the developer-facing surfaces are shown.
///
/// App-wide rather than per-VM, and owned by the backend rather than a window: every Tauri window
/// gets its own copy of frontend module state, so a value one window wrote would be invisible to
/// the others (the same seam that hid the Library's elapsed-time readout, #814).
fn developer_tools_path() -> std::path::PathBuf {
    // Beside the VM library rather than at a fixed path, so the acceptance and ui-test lanes --
    // which are given an isolated library precisely so they cannot touch the user's -- do not
    // write app settings into the user's real configuration. In ordinary use the library is
    // <data>/SheepStation/VMs, so this resolves to the same <data>/SheepStation as before.
    vm::vm_library_path()
        .parent()
        .map(std::path::Path::to_path_buf)
        .unwrap_or_else(|| std::path::PathBuf::from("."))
        .join("developer-tools")
}

#[tauri::command]
fn get_developer_tools() -> bool {
    std::fs::read_to_string(developer_tools_path())
        .map(|value| value.trim() == "1")
        .unwrap_or(false)
}

#[tauri::command]
fn set_developer_tools(enabled: bool) -> Result<(), String> {
    let path = developer_tools_path();
    let parent = path
        .parent()
        .ok_or("Cannot determine the SheepStation configuration directory")?;
    std::fs::create_dir_all(parent)
        .map_err(|e| format!("Could not create the configuration directory: {}", e))?;
    std::fs::write(&path, if enabled { "1\n" } else { "0\n" })
        .map_err(|e| format!("Could not save the developer tools setting: {}", e))?;
    Ok(())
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
struct StagedCacheStatus {
    path: String,
    exists: bool,
    entries: usize,
    bytes: u64,
    /// Entries a Mac currently has in its drive, which clearing must not touch.
    in_use: usize,
}

/// Cache files currently named by some Mac's runtime optical media.
///
/// The load-bearing safety rule for clearing. A staged image is not merely a download -- it can
/// BE the disc a Mac has in its drive, because `runtime_optical_media` points straight into this
/// directory. Deleting one would leave that Mac holding a path to nothing, and the failure would
/// surface later as a broken disc rather than as anything to do with a cache.
fn staged_images_in_use() -> std::collections::HashSet<std::path::PathBuf> {
    vm::list_profiles()
        .into_iter()
        .filter_map(|profile| profile.runtime_optical_media)
        .map(std::path::PathBuf::from)
        .collect()
}

fn staged_cache_dir() -> std::path::PathBuf {
    vm::vm_library_path()
        .parent()
        .map(|parent| parent.join("staged"))
        .unwrap_or_else(|| std::path::PathBuf::from("staged"))
}

#[tauri::command]
fn staged_cache_status() -> Result<StagedCacheStatus, String> {
    let dir = staged_cache_dir();
    let in_use = staged_images_in_use();
    let mut entries = 0usize;
    let mut bytes = 0u64;
    let mut held = 0usize;
    if let Ok(read) = std::fs::read_dir(&dir) {
        for entry in read.flatten() {
            let Ok(meta) = entry.metadata() else { continue };
            if !meta.is_file() {
                continue;
            }
            entries += 1;
            bytes += meta.len();
            if in_use.contains(&entry.path()) {
                held += 1;
            }
        }
    }
    Ok(StagedCacheStatus {
        exists: dir.exists(),
        path: dir.to_string_lossy().to_string(),
        entries,
        bytes,
        in_use: held,
    })
}

/// Whether one cached file may be deleted, given what the Macs are currently holding.
///
/// Pure, and separated from the walk deliberately: this is the only rule in the cache work that
/// can LOSE something a user cares about. A staged image can BE the disc a Mac has in its
/// drive, so deleting the wrong one surfaces later as a broken disc with nothing pointing back
/// at a cache. A rule like that should be provable without a filesystem, and it is tested below.
fn staged_entry_is_deletable(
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

/// Delete cached images, keeping any a Mac currently has in its drive.
///
/// Returns what remains, because "kept some" is a result the user needs to see rather than a
/// silent partial success.
#[tauri::command]
fn clear_staged_cache() -> Result<StagedCacheStatus, String> {
    let dir = staged_cache_dir();
    let in_use = staged_images_in_use();
    if let Ok(read) = std::fs::read_dir(&dir) {
        for entry in read.flatten() {
            let path = entry.path();
            if !entry.metadata().map(|m| m.is_file()).unwrap_or(false) {
                continue;
            }
            if staged_entry_is_deletable(&path, &in_use) {
                let _ = std::fs::remove_file(&path);
            }
        }
    }
    staged_cache_status()
}

#[tauri::command]
fn reveal_staged_cache() -> Result<(), String> {
    let dir = staged_cache_dir();
    if !dir.exists() {
        return Err("Nothing has been downloaded yet, so there is no folder to open.".to_string());
    }
    std::process::Command::new("open")
        .arg(&dir)
        .spawn()
        .map_err(|e| format!("Could not open that folder: {}", e))?;
    Ok(())
}

/// The size of a new installation target, so the UI states it rather than restating it.
///
/// It was written into three sentences of wizard copy and four lines of the README, all of
/// which had to be found and changed together when the number moved -- the same "stated in two
/// places" problem the rest of this work has been removing.
#[tauri::command]
fn native_system_disk_bytes() -> u64 {
    vm::NATIVE_SYSTEM_DISK_BYTES
}

/// The Fresh Install sizes the wizard may offer, in GiB. Read from the backend so the menu and
/// the create-time validation cannot disagree about which sizes exist.
#[tauri::command]
fn native_system_disk_choices() -> Vec<u32> {
    vm::NATIVE_SYSTEM_DISK_GIB_CHOICES.to_vec()
}

/// Host free-space check for one chosen size, the same rule `create_vm` applies before it makes
/// the disk. Lets the wizard refuse a size the Library cannot hold before the user gets to Create.
#[tauri::command]
fn check_native_system_disk_capacity(gib: u32) -> Result<String, String> {
    vm::native_system_capacity_summary(vm::native_system_disk_bytes_for(Some(gib))?)
}

#[tauri::command]
fn library_location() -> Result<LibraryLocation, String> {
    let path = vm::vm_library_path();
    Ok(LibraryLocation {
        exists: path.exists(),
        path: path.to_string_lossy().to_string(),
    })
}

#[derive(serde::Serialize)]
#[serde(rename_all = "camelCase")]
struct LibraryLocation {
    exists: bool,
    path: String,
}

#[tauri::command]
async fn open_printed_file(path: String) -> Result<(), String> {
    tauri::async_runtime::spawn_blocking(move || printer::open_recent_print(&path))
        .await
        .map_err(|e| format!("Could not open printed file: {e}"))?
}

#[tauri::command]
async fn reveal_printed_file(path: String) -> Result<(), String> {
    tauri::async_runtime::spawn_blocking(move || printer::reveal_recent_print_in_finder(&path))
        .await
        .map_err(|e| format!("Could not reveal printed file in Finder: {e}"))?
}

fn resolve_allowed_printer_dir(vm_id: Option<&str>) -> Result<std::path::PathBuf, String> {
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

#[tauri::command]
async fn list_host_printers() -> Vec<String> {
    tauri::async_runtime::spawn_blocking(printer::list_cups_printers)
        .await
        .unwrap_or_default()
}

#[tauri::command]
async fn print_printed_file(
    path: String,
    printer_name: Option<String>,
    vm_id: Option<String>,
) -> Result<(), String> {
    let allowed_dir = resolve_allowed_printer_dir(vm_id.as_deref())?;
    let trimmed_printer = printer_name
        .as_deref()
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .map(str::to_string);
    tauri::async_runtime::spawn_blocking(move || {
        printer::print_recent_pdf_to_cups(&path, trimmed_printer.as_deref(), &allowed_dir)
    })
    .await
    .map_err(|e| format!("Could not print PDF: {e}"))?
}

#[tauri::command]
async fn install_pdf_converter(app: tauri::AppHandle) -> Result<EmulatorStatus, String> {
    let status = tauri::async_runtime::spawn_blocking(|| {
        printer::install_pdf_converter()?;
        Ok::<EmulatorStatus, String>(current_emulator_status())
    })
    .await
    .map_err(|e| format!("PDF converter install task failed: {e}"))??;
    // Emit from Rust so multi-window sync succeeds even if the initiating Settings window closed.
    let _ = app.emit("pdf-converter-changed", ());
    refresh_guest_status_for_all_running_vms(&app);
    Ok(status)
}

#[tauri::command]
async fn remove_pdf_converter(app: tauri::AppHandle) -> Result<EmulatorStatus, String> {
    let status = tauri::async_runtime::spawn_blocking(|| {
        printer::remove_pdf_converter()?;
        Ok::<EmulatorStatus, String>(current_emulator_status())
    })
    .await
    .map_err(|e| format!("PDF converter removal task failed: {e}"))??;
    let _ = app.emit("pdf-converter-changed", ());
    refresh_guest_status_for_all_running_vms(&app);
    Ok(status)
}

#[tauri::command]
fn reveal_vm_library() -> Result<(), String> {
    let library = vm::vm_library_path();
    if !library.exists() {
        return Err(format!(
            "The folder holding your Macs does not exist yet: {}",
            library.display()
        ));
    }
    std::process::Command::new("open")
        .arg(&library)
        .spawn()
        .map_err(|e| format!("Could not open the folder holding your Macs: {}", e))?;
    Ok(())
}

#[tauri::command]
fn get_exchange_disk_plan(
    id: String,
    state: State<AppState>,
) -> Result<vm::ExchangeDiskPlan, String> {
    let running = state.running.lock().map_err(|e| e.to_string())?;
    if running.contains_key(&id) {
        return Err("Shut down this Mac before changing its Exchange Disk.".into());
    }
    vm::exchange_disk_plan(&id)
}

fn create_exchange_disk_for_state(id: &str, state: &AppState) -> Result<VmProfile, String> {
    with_stopped_vm_op(
        state,
        id,
        "Shut down this Mac before creating its Exchange Disk.",
        "Wait for startup to finish before creating its Exchange Disk.",
        "Wait for the current disk operation on this Mac to finish before creating its Exchange Disk.",
        |vm_id| vm::create_managed_exchange_disk(vm_id),
    )
}

#[tauri::command]
async fn create_exchange_disk(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<VmProfile, String> {
    let _ = &state;
    run_blocking_state(app, "Create Exchange Disk", move |s| {
        create_exchange_disk_for_state(&id, s)
    })
    .await
}

#[tauri::command]
async fn get_removable_disk_import_plan(
    id: String,
    path: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<vm::ImportPlan, String> {
    let _ = &state;
    run_stopped_vm_op(
        app,
        "Removable disk import plan",
        id,
        "Shut down this Mac before importing removable media.",
        "Wait for startup to finish before importing removable media.",
        "Wait for the current disk operation on this Mac to finish before importing removable media.",
        move |vm_id| vm::removable_disk_import_plan(vm_id, &path),
    )
    .await
}

#[tauri::command]
async fn import_removable_disk(
    id: String,
    path: String,
    confirmed_full_copy: bool,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<VmProfile, String> {
    let _ = &state;
    run_stopped_vm_op(
        app,
        "Import removable disk",
        id,
        "Shut down this Mac before importing removable media.",
        "Wait for startup to finish before importing removable media.",
        "Wait for the current disk operation on this Mac to finish before importing removable media.",
        move |vm_id| vm::import_removable_disk_image(vm_id, &path, confirmed_full_copy),
    )
    .await
}

#[tauri::command]
async fn reconnect_removable_disk(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<VmProfile, String> {
    let _ = &state;
    run_stopped_vm_op(
        app,
        "Reconnect removable disk",
        id,
        "Shut down this Mac before reconnecting removable media.",
        "Wait for startup to finish before reconnecting removable media.",
        "Wait for the current disk operation on this Mac to finish before reconnecting removable media.",
        vm::reconnect_imported_removable_disk,
    )
    .await
}

#[tauri::command]
async fn disconnect_exchange_disk(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<VmProfile, String> {
    let _ = &state;
    run_stopped_vm_op(
        app,
        "Disconnect removable disk",
        id,
        "Shut down this Mac before disconnecting its removable disk.",
        "Wait for startup to finish before disconnecting its removable disk.",
        "Wait for the current disk operation on this Mac to finish before disconnecting its removable disk.",
        |vm_id| vm::set_managed_exchange_disk(vm_id, None),
    )
    .await
}

#[tauri::command]
async fn import_exchange_file(
    id: String,
    path: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<vm::ExchangeTransfer, String> {
    let _ = &state;
    run_stopped_vm_op(
        app,
        "Import Exchange file",
        id,
        "Shut down this Mac before importing to its Exchange Disk.",
        "Wait for startup to finish before importing to its Exchange Disk.",
        "Wait for the current disk operation on this Mac to finish before importing to its Exchange Disk.",
        move |vm_id| vm::import_exchange_file(vm_id, Path::new(&path)),
    )
    .await
}

#[tauri::command]
async fn export_exchange_file(
    id: String,
    guest_name: String,
    destination: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<vm::ExchangeTransfer, String> {
    let _ = &state;
    run_stopped_vm_op(
        app,
        "Export Exchange file",
        id,
        "Shut down this Mac before exporting from its Exchange Disk.",
        "Wait for startup to finish before exporting from its Exchange Disk.",
        "Wait for the current disk operation on this Mac to finish before exporting from its Exchange Disk.",
        move |vm_id| vm::export_exchange_file(vm_id, &guest_name, Path::new(&destination)),
    )
    .await
}

#[tauri::command]
async fn get_vm_backup_plan(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<vm::BackupPlan, String> {
    let _ = &state;
    run_stopped_vm_op(
        app,
        "Backup plan",
        id,
        "Shut down this Mac before backing up its disks.",
        "Wait for startup to finish before backing up this Mac's disks.",
        "Wait for the current disk operation on this Mac to finish before backing up its disks.",
        vm::backup_plan,
    )
    .await
}

#[tauri::command]
fn list_vm_backups(id: String) -> Result<Vec<vm::DiskBackup>, String> {
    vm::list_disk_backups(&id)
}

#[tauri::command]
async fn backup_vm_disk(
    id: String,
    confirmed_full_copy: bool,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<vm::DiskBackup, String> {
    let _ = &state;
    run_stopped_vm_op(
        app,
        "Backup",
        id,
        "Shut down this Mac before backing up its disk.",
        "Wait for startup to finish before backing up this Mac's disk.",
        "Wait for the current disk operation on this Mac to finish before backing up its disk.",
        move |vm_id| vm::create_disk_backup(vm_id, confirmed_full_copy),
    )
    .await
}

/// #2871: Settings → Advanced "Revert to before last New Classic session".
#[tauri::command]
async fn revert_newclassic_snapshot(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<vm::VmProfile, String> {
    let _ = &state;
    run_stopped_vm_op(
        app,
        "Revert New Classic disk",
        id,
        "Shut down this Mac before reverting its disk.",
        "Wait for startup to finish before reverting this Mac's disk.",
        "Wait for the current disk operation on this Mac to finish before reverting its disk.",
        vm::revert_newclassic_snapshot,
    )
    .await
}

/// #2871: Settings → Advanced "Delete snapshot".
#[tauri::command]
async fn delete_newclassic_snapshot(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<vm::VmProfile, String> {
    let _ = &state;
    run_stopped_vm_op(
        app,
        "Delete New Classic snapshot",
        id,
        "Shut down this Mac before deleting its snapshot.",
        "Wait for startup to finish before deleting this Mac's snapshot.",
        "Wait for the current disk operation on this Mac to finish before deleting its snapshot.",
        vm::delete_newclassic_snapshot,
    )
    .await
}

fn restore_vm_backup_for_state(
    id: &str,
    backup_id: &str,
    state: &AppState,
) -> Result<String, String> {
    with_stopped_vm_op(
        state,
        id,
        "Shut down this Mac before restoring its disk.",
        "Wait for startup to finish before restoring this Mac's disk.",
        "Wait for the current disk operation on this Mac to finish before restoring its disk.",
        |vm_id| vm::restore_disk_backup(vm_id, backup_id),
    )
}

#[tauri::command]
async fn restore_vm_backup(
    id: String,
    backup_id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<String, String> {
    let _ = &state;
    run_blocking_state(app, "Restore disk backup", move |s| {
        restore_vm_backup_for_state(&id, &backup_id, s)
    })
    .await
}

fn emit_vm_snapshots_changed(app: &tauri::AppHandle, id: &str) {
    let payload = serde_json::json!({ "id": id });
    if let Some(main_win) = app.get_webview_window("main") {
        let _ = main_win.emit("vm-snapshots-changed", payload);
    } else {
        let _ = app.emit("vm-snapshots-changed", payload);
    }
}

fn build_restore_snapshot_env(
    bundle_dir: &Path,
    resync_rtc: Option<bool>,
    mac_override: Option<&str>,
) -> Result<HashMap<String, String>, String> {
    let mut env = HashMap::new();
    env.insert(
        "NS_RESTORE_SNAPSHOT".to_string(),
        bundle_dir.to_string_lossy().to_string(),
    );
    env.insert("NS_SNAPSHOT_RAM_MMAP".to_string(), "1".to_string());
    if resync_rtc == Some(true) {
        env.insert("NS_RESTORE_RTC_RESYNC".to_string(), "1".to_string());
    }
    if let Some(mac) = snapshots::normalize_mac_override(mac_override)? {
        env.insert("NS_RESTORE_MAC".to_string(), mac);
    }
    Ok(env)
}

struct SnapshotOpGuard<'a> {
    state: &'a AppState,
    id: String,
}

impl<'a> SnapshotOpGuard<'a> {
    fn acquire(state: &'a AppState, id: &str) -> Result<Self, String> {
        let mut ops = state
            .snapshot_ops_in_flight
            .lock()
            .map_err(|_| "Snapshot operation lock unavailable".to_string())?;
        if !ops.insert(id.to_string()) {
            return Err("Another snapshot operation is already in progress for this Mac".to_string());
        }
        Ok(Self {
            state,
            id: id.to_string(),
        })
    }
}

impl Drop for SnapshotOpGuard<'_> {
    fn drop(&mut self) {
        if let Ok(mut ops) = self.state.snapshot_ops_in_flight.lock() {
            ops.remove(&self.id);
        }
    }
}

fn sanitize_snapshot_error(err: String) -> String {
    err.replace("VM ", "Mac ").replace(" VM", " Mac")
}

fn parse_snapshot_restore_refusal(line: &str) -> Option<String> {
    const PREFIX: &str = "[SNAPSHOT-RESTORE] status=refused reason=";
    let idx = line.find(PREFIX)?;
    let reason = line[idx + PREFIX.len()..].trim();
    if reason.is_empty() {
        None
    } else {
        Some(reason.to_string())
    }
}

fn save_vm_snapshot_impl_with_flags(
    id: &str,
    name: Option<String>,
    resync_rtc: Option<bool>,
    keep_quiesced: bool,
    state: &AppState,
    app: &tauri::AppHandle,
) -> Result<snapshots::SnapshotSummary, String> {
    let _profile = vm::get_profile(id)?;
    let mac_dir = vm::vm_dir_for(id);
    let root = snapshots::snapshots_root(&mac_dir);
    std::fs::create_dir_all(&root)
        .map_err(|e| format!("Could not create snapshots folder: {}", e))?;

    let trimmed_name = name
        .as_deref()
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .map(str::to_string);
    let snapshot_id = snapshots::allocate_snapshot_id(&root, trimmed_name.as_deref())?;
    let output_dir = snapshots::snapshot_dir_for(&root, &snapshot_id)?;
    let output_dir_str = output_dir.to_string_lossy().to_string();
    let mut clock_policy_mode = if resync_rtc.unwrap_or(false) { 1i32 } else { 0i32 };
    if keep_quiesced {
        clock_policy_mode |= 2i32;
    }

    // Check the exact process lending the socket. External Linux workers
    // and the UnClassic volume cannot be captured or restored with the Mac's RAM.
    let reply = match with_checked_rpc(state, id, |rv| {
        if rv._companion.is_some() {
            return Err("Shut down this Mac and turn off UnClassic before saving or suspending a session.".into());
        }
        if rv.env_vars.as_ref().and_then(|vars| vars.get(HOSTED_OPENGL_ENV)).is_some_and(|value| value == "1") {
            return Err("Shut down this Mac and turn off Hosted OpenGL before saving or suspending a session.".into());
        }
        Ok(())
    }, |client| {
        client.save_snapshot(&output_dir_str, clock_policy_mode)
    })
    .map_err(sanitize_snapshot_error)?
    {
        Some(reply) => reply,
        None => return Err("That Mac is not running".to_string()),
    };

    if let Some(ref label) = trimmed_name {
        snapshots::set_snapshot_label(&root, &snapshot_id, label)?;
    }

    let summary = match snapshots::load_snapshot_summary(&root, &snapshot_id) {
        Ok(summary) => summary,
        Err(_) => {
            // If the engine published to reply.path explicitly, try loading its manifest directly.
            let reply_path = Path::new(&reply.path);
            let manifest = snapshots::load_manifest(reply_path)?;
            snapshots::summary_from_manifest(&snapshot_id, reply_path, &manifest, trimmed_name)
        }
    };
    emit_vm_snapshots_changed(app, id);
    Ok(summary)
}

#[tauri::command]
async fn save_vm_snapshot(
    id: String,
    name: Option<String>,
    resync_rtc: Option<bool>,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<snapshots::SnapshotSummary, String> {
    let _op = SnapshotOpGuard::acquire(&state, &id)?;
    let app_for_blocking = app.clone();
    tauri::async_runtime::spawn_blocking(move || {
        let app_state = app_for_blocking.state::<AppState>();
        save_vm_snapshot_impl_with_flags(&id, name, resync_rtc, false, &app_state, &app_for_blocking)
    })
    .await
    .map_err(|e| format!("Save snapshot task failed: {e}"))?
}

fn suspend_vm_to_disk_impl(
    id: &str,
    state: &AppState,
    app: &tauri::AppHandle,
) -> Result<snapshots::SnapshotSummary, String> {
    // Keep the guest CPU parked after saving so Mac OS cannot mutate active disks before termination.
    let summary = save_vm_snapshot_impl_with_flags(
        id,
        Some(snapshots::SUSPENDED_SNAPSHOT_NAME.to_string()),
        Some(false),
        true,
        state,
        app,
    )?;
    if let Err(stop_err) = force_stop_vm_for_state(id, state) {
        let still_running = state
            .running
            .lock()
            .map(|r| r.contains_key(id))
            .unwrap_or(false);
        if still_running {
            return Err(sanitize_snapshot_error(format!(
                "Snapshot '{}' was saved, but stopping this Mac failed: {}",
                summary.id, stop_err
            )));
        }
    }
    let deadline = std::time::Instant::now() + std::time::Duration::from_secs(10);
    loop {
        let (still_present, reaped_threads) = {
            let mut running = state.running.lock().map_err(|e| e.to_string())?;
            let (_, threads) = refresh_running_vms_collecting(&mut running, &state.inspector);
            (running.contains_key(id), threads)
        };
        join_reaped_threads(reaped_threads);
        if !still_present {
            break;
        }
        if std::time::Instant::now() >= deadline {
            return Err(format!(
                "Snapshot '{}' was saved, but this Mac did not stop within 10 seconds",
                summary.id
            ));
        }
        std::thread::sleep(std::time::Duration::from_millis(50));
    }
    let root = snapshots::snapshots_root(&vm::vm_dir_for(id));
    snapshots::prune_other_suspended_snapshots(&root, Some(&summary.id));
    Ok(summary)
}

#[tauri::command]
async fn suspend_vm_to_disk(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<snapshots::SnapshotSummary, String> {
    let _op = SnapshotOpGuard::acquire(&state, &id)?;
    let app_for_blocking = app.clone();
    tauri::async_runtime::spawn_blocking(move || {
        let app_state = app_for_blocking.state::<AppState>();
        suspend_vm_to_disk_impl(&id, &app_state, &app_for_blocking)
    })
    .await
    .map_err(|e| format!("Suspend task failed: {e}"))?
}

#[tauri::command]
fn list_vm_snapshots(id: String) -> Result<Vec<snapshots::SnapshotSummary>, String> {
    let _profile = vm::get_profile(&id)?;
    let root = snapshots::snapshots_root(&vm::vm_dir_for(&id));
    snapshots::list_snapshots(&root)
}

fn snapshot_restore_unclassic_refusal(profile: &vm::VmProfile) -> Option<&'static str> {
    unclassic_mac::selected(profile).map(|_| {
        "Snapshots cannot be restored while UnClassic is enabled. Turn off UnClassic in Mac Settings → UnClassic before restoring a snapshot."
    })
}

fn snapshot_restore_ata_disks(profile: &vm::VmProfile) -> (Option<&str>, Option<&str>) {
    if profile.boots_native_newworld_installer() {
        // The installer CD boots as device 0, placing the writable system target at ata1.
        (None, profile.system_disk.as_deref())
    } else if profile.is_native_separate_newworld() {
        (profile.system_disk.as_deref(), profile.exchange_disk.as_deref())
    } else {
        (
            profile.system_disk.as_deref().or_else(|| profile.disk_paths.first().map(String::as_str)),
            profile.exchange_disk.as_deref().or_else(|| profile.disk_paths.get(1).map(String::as_str)),
        )
    }
}

fn verify_snapshot_installer_topology(
    profile: &vm::VmProfile,
    disks: &[snapshots::SnapshotDisk],
) -> Result<(), String> {
    if profile.is_native_separate_newworld() {
        // Reject an installer/installed topology change before a saved ata1 target can
        // be staged over an exchange disk. The engine verifies the optical media identity.
        let was_installer = disks.iter().any(|disk| disk.role == "atapi0" && disk.read_only)
            && disks.iter().any(|disk| disk.role == "ata1" && !disk.read_only)
            && !disks.iter().any(|disk| disk.role == "ata0");
        if was_installer != profile.boots_native_newworld_installer() {
            return Err(
                "This snapshot needs the same startup mode (installer CD or installed system disk) used when it was saved."
                    .into(),
            );
        }
    }
    Ok(())
}

fn preflight_restore_vm_snapshot(
    id: &str,
    snapshot_id: &str,
) -> Result<
    (
        vm::VmProfile,
        std::path::PathBuf,
        std::path::PathBuf,
        std::path::PathBuf,
        snapshots::SnapshotSummary,
    ),
    String,
> {
    let profile = vm::get_profile(id)?;
    if let Some(reason) = snapshot_restore_unclassic_refusal(&profile) {
        return Err(reason.into());
    }
    if profile.hosted_opengl {
        return Err("Turn off Hosted OpenGL before restoring a saved session.".into());
    }
    let active_adapter = vm::resolve_graphics_adapter(&profile)?;
    let mac_dir = vm::vm_dir_for(id);
    let root = snapshots::snapshots_root(&mac_dir);
    let bundle_dir = snapshots::snapshot_dir_for(&root, snapshot_id)?;
    let manifest = snapshots::load_manifest(&bundle_dir)?;
    // Refuse cross-adapter or capability-mismatched restores pre-launch, before
    // preparing CoW disk overlays or pruning any Suspended snapshot.
    snapshots::verify_manifest_graphics_compat(&manifest, active_adapter)?;
    verify_snapshot_installer_topology(&profile, &manifest.disks)?;
    let summary = snapshots::load_snapshot_summary(&root, snapshot_id)?;
    Ok((profile, mac_dir, root, bundle_dir, summary))
}

fn restore_vm_snapshot_impl(
    id: &str,
    snapshot_id: &str,
    resync_rtc: Option<bool>,
    mac_override: Option<&str>,
    clone_disks: Option<bool>,
    state: &AppState,
    app: &tauri::AppHandle,
) -> Result<(), String> {
    let (profile, mac_dir, root, bundle_dir, summary) =
        preflight_restore_vm_snapshot(id, snapshot_id)?;
    let is_suspended = snapshots::is_suspended_snapshot(&summary);
    let restore_env = build_restore_snapshot_env(&bundle_dir, resync_rtc, mac_override)?;

    // Clone writable snapshot disk images via CoW into independent active disk files before
    // launch so the golden snapshot bundle is never mutated or shared between sessions.
    let swap_guard = {
        let overlays_dir = snapshots::restore_overlays_dir(&mac_dir);
        let instance_id = snapshots::allocate_instance_id();
        let overlays = if clone_disks.unwrap_or(true) {
            snapshots::prepare_restore_disk_overlays(&bundle_dir, &overlays_dir, &instance_id)?
        } else {
            Vec::new()
        };
        let has_nvram_state = std::fs::symlink_metadata(mac_dir.join("nvram-state")).is_ok();
        if overlays.is_empty() && !has_nvram_state {
            None
        } else {
            let (primary_disk, secondary_disk) = snapshot_restore_ata_disks(&profile);
            let mut writable_volume_paths: Vec<String> = Vec::new();
            if let Some(first) = first_launch_writable_volume(&mac_dir, &profile) {
                writable_volume_paths.push(first.path.clone());
            }
            for vol in &profile.writable_volumes {
                if volume_attachable_at_launch(&mac_dir, vol)
                    && !writable_volume_paths.contains(&vol.path)
                {
                    writable_volume_paths.push(vol.path.clone());
                }
            }
            Some(snapshots::RestoredDiskSwapGuard::apply(
                &mac_dir,
                overlays_dir,
                &instance_id,
                overlays,
                primary_disk,
                secondary_disk,
                &profile.disk_paths,
                &writable_volume_paths,
            )?)
        }
    };

    if profile.newworld_boot_role.as_deref() == Some(vm::NEWWORLD_BOOT_TARGET_FAILED) {
        vm::retry_native_target_boot(id)?;
    }

    let other_running_ids = {
        let running = state.running.lock().map_err(|e| e.to_string())?;
        if running.contains_key(id) {
            return Err("Shut down this Mac before restoring a snapshot.".into());
        }
        running.keys().cloned().collect::<Vec<_>>()
    };

    let mut rv = match spawn_vm_with_companion_and_ids(
        id,
        Some(restore_env),
        &state.inspector,
        &other_running_ids,
        Some(app.clone()),
        &state.next_run_id,
        None,
        false,
    ) {
        Ok(rv) => rv,
        Err(detail) => {
            drop(swap_guard);
            return Err(sanitize_snapshot_error(detail));
        }
    };

    let has_swap_guard = swap_guard.is_some();
    rv.pending_restore_swap_guard = swap_guard;
    {
        let mut running = state.running.lock().map_err(|e| e.to_string())?;
        if running.contains_key(id) {
            drop(running);
            stop_uninserted_running_vm(Some(id), rv);
            return Err("Shut down this Mac before restoring a snapshot.".into());
        }
        let current_running_ids: Vec<String> = running.keys().cloned().collect();
        if let Err(conflict) = check_disk_not_in_use_by_ids(id, &profile, &current_running_ids) {
            drop(running);
            stop_uninserted_running_vm(Some(id), rv);
            return Err(sanitize_snapshot_error(conflict));
        }
        if rv.console_transport == vm::ConsoleTransport::Sdl3 {
            if let Ok(mut focused) = state.last_focused_sdl3_vm_id.lock() {
                *focused = Some(id.to_string());
            }
        }
        running.insert(id.to_string(), rv);
    }
    sync_dock_emblem_from_app(app);

    if has_swap_guard {
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(120);
        loop {
            let mut exited_during_startup = false;
            let (timed_out_vm, mut outcome, reaped_threads) = {
                let mut running = state.running.lock().map_err(|e| e.to_string())?;
                let (_, threads) =
                    refresh_running_vms_collecting(&mut running, &state.inspector);
                if !running.contains_key(id) {
                    exited_during_startup = true;
                    (
                        None,
                        Some(Err("Snapshot restore failed during Mac startup".to_string())),
                        threads,
                    )
                } else if std::time::Instant::now() >= deadline {
                    let removed = running.remove(id);
                    (
                        removed,
                        Some(Err(
                            "Snapshot restore timed out before the Mac finished restoring; pre-restore disks and NVRAM were restored."
                                .to_string(),
                        )),
                        threads,
                    )
                } else {
                    (None, None, threads)
                }
            };
            if let Some(vm) = timed_out_vm {
                stop_uninserted_running_vm(Some(id), vm);
            }
            join_reaped_threads(reaped_threads);
            if outcome.is_none() {
                if let Ok(Some(st)) = with_borrowed_rpc(state, id, |client| client.get_snapshot_status()) {
                    if !st.restoring || st.restore_completed {
                        if let Ok(mut running) = state.running.lock() {
                            if let Some(vm) = running.get_mut(id) {
                                if let Some(guard) = vm.pending_restore_swap_guard.take() {
                                    guard.commit();
                                }
                            }
                        }
                        outcome = Some(Ok(()));
                    }
                }
            }
            if exited_during_startup {
                if let Some(reason) = state
                    .inspector
                    .lock()
                    .ok()
                    .and_then(|states| states.get(id).and_then(|s| s.snapshot_restore_refusal.clone()))
                {
                    return Err(sanitize_snapshot_error(format!(
                        "Snapshot restore refused: {reason}"
                    )));
                }
            }
            if let Some(res) = outcome {
                if res.is_ok() && is_suspended {
                    snapshots::prune_other_suspended_snapshots(&root, None);
                }
                return res;
            }
            std::thread::sleep(std::time::Duration::from_millis(50));
        }
    }
    if is_suspended {
        snapshots::prune_other_suspended_snapshots(&root, None);
    }
    Ok(())
}

#[tauri::command]
async fn restore_vm_snapshot(
    id: String,
    snapshot_id: String,
    resync_rtc: Option<bool>,
    mac_override: Option<String>,
    clone_disks: Option<bool>,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), String> {
    let _op = SnapshotOpGuard::acquire(&state, &id)?;
    let _launch_guard = LaunchReservationGuard::acquire_with_messages(
        &state,
        &id,
        "Shut down this Mac before restoring a snapshot.",
        "This Mac is already starting.",
    )?;
    let app_for_blocking = app.clone();
    tauri::async_runtime::spawn_blocking(move || {
        let app_state = app_for_blocking.state::<AppState>();
        restore_vm_snapshot_impl(
            &id,
            &snapshot_id,
            resync_rtc,
            mac_override.as_deref(),
            clone_disks,
            &app_state,
            &app_for_blocking,
        )
    })
    .await
    .map_err(|e| format!("Restore task failed: {e}"))?
}

#[tauri::command]
async fn delete_vm_snapshot(
    id: String,
    snapshot_id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), String> {
    let _ = &state;
    let app_emit = app.clone();
    run_blocking_state(app, "Delete snapshot", move |s| {
        let _op = SnapshotOpGuard::acquire(s, &id)?;
        let _profile = vm::get_profile(&id)?;
        let root = snapshots::snapshots_root(&vm::vm_dir_for(&id));
        snapshots::delete_snapshot(&root, &snapshot_id)?;
        emit_vm_snapshots_changed(&app_emit, &id);
        Ok(())
    })
    .await
}

#[tauri::command]
async fn assess_update_snapshot_impact() -> Result<app_updater::UpdateSnapshotImpact, String> {
    run_blocking("Assess snapshot update impact", || {
        let library_root = vm::vm_library_path();
        app_updater::assess_snapshot_update_risk(&library_root, Some(env!("CARGO_PKG_VERSION")))
    })
    .await
}

#[cfg(test)]
mod main_tests {

    #[test]
    fn restore_snapshot_env_passes_newworld_validation_and_forwarding() {
        let bundle = std::path::Path::new("/tmp/Test Mac.sheepvm/snapshots/snap-1");
        let env = super::build_restore_snapshot_env(
            bundle,
            Some(true),
            Some("52:54:00:AB:CD:EF"),
        )
        .unwrap();
        assert_eq!(
            env.get("NS_RESTORE_SNAPSHOT").map(String::as_str),
            Some("/tmp/Test Mac.sheepvm/snapshots/snap-1")
        );
        assert_eq!(env.get("NS_SNAPSHOT_RAM_MMAP").map(String::as_str), Some("1"));
        assert_eq!(env.get("NS_RESTORE_RTC_RESYNC").map(String::as_str), Some("1"));
        assert_eq!(
            env.get("NS_RESTORE_MAC").map(String::as_str),
            Some("52:54:00:ab:cd:ef")
        );
        super::validate_newworld_env_vars(Some(&env)).unwrap();

        let cmd = super::build_native_newworld_command(
            "boot",
            "/usr/local/bin/sheep",
            "/usr/local/bin/SheepShaver",
            None,
            None,
            Some("/tmp/Test Mac.sheepvm/system.dsk"),
            None,
            Some(std::path::Path::new("/tmp/Test Mac.sheepvm")),
            Some(&env),
        )
        .unwrap();
        let args: Vec<String> = cmd
            .get_args()
            .map(|a| a.to_string_lossy().into_owned())
            .collect();
        for expected in [
            "NS_RESTORE_SNAPSHOT=/tmp/Test Mac.sheepvm/snapshots/snap-1",
            "NS_SNAPSHOT_RAM_MMAP=1",
            "NS_RESTORE_RTC_RESYNC=1",
            "NS_RESTORE_MAC=52:54:00:ab:cd:ef",
        ] {
            assert!(
                args.windows(2).any(|w| w[0] == "--setenv" && w[1] == expected),
                "missing --setenv {expected} in {args:?}"
            );
        }

        let minimal = super::build_restore_snapshot_env(bundle, Some(false), None).unwrap();
        assert!(!minimal.contains_key("NS_RESTORE_RTC_RESYNC"));
        assert!(!minimal.contains_key("NS_RESTORE_MAC"));
        assert_eq!(
            minimal.get("NS_SNAPSHOT_RAM_MMAP").map(String::as_str),
            Some("1")
        );
    }

    #[test]
    fn library_command_handoff_survives_cold_window_startup() {
        for command in ["app.settings", "file.import", "file.newmac", "help.faq", "help.acknowledgements"] {
            assert_eq!(super::library_window_url(Some(command)), format!("index.html?library-menu={command}"));
        }
        for command in [None, Some("mac.delete"), Some("app.quit"), Some("help.faq&mac.delete=1")] {
            assert_eq!(super::library_window_url(command), "index.html");
        }
    }

    #[test]
    fn frontend_menu_routes_include_view_and_devices_but_exclude_backend_and_explanations() {
        for id in ["file.newmac", "mac.start", "mac.savesnapshot", "mac.suspend", "view.emulatorwindow", "view.hideemulatorwindow", "view.fullscreen", "view.seamless", "devices.release", "help.faq", "help.acknowledgements"] {
            assert!(super::frontend_menu_command(id), "dropped frontend command: {id}");
        }
        for id in ["app.quit", "app.settings", "window.library", "window.focus.console-x", "devices.optical.reason", "unknown.action"] {
            assert!(!super::frontend_menu_command(id), "unexpected route: {id}");
        }
    }

    #[test]
    fn mac_menu_state_deserializes_snapshot_busy_with_false_default() {
        let minimal: super::MacMenuState = serde_json::from_str(
            r#"{"running":true,"canUseOptical":false,"hasDisc":false,"isConsole":true}"#,
        )
        .unwrap();
        assert!(minimal.running);
        assert!(!minimal.snapshot_busy);
        let busy: super::MacMenuState = serde_json::from_str(
            r#"{"running":true,"snapshotBusy":true,"canUseOptical":false,"hasDisc":false,"isConsole":true}"#,
        )
        .unwrap();
        assert!(busy.snapshot_busy);
    }


    /// #2601: only an emulator-printed advisory at the start of a line raises the notice.
    #[test]
    fn jit_cache_thrash_warning_is_line_anchored() {
        assert!(super::is_jit_cache_thrash_warning(
            "[JIT-CACHE] warning: 3 cache flushes in 4m 2s (cache 256 MiB, peak 100%); x"
        ));
        assert!(!super::is_jit_cache_thrash_warning("[JIT-CACHE-OCC] flush reason=legacy-capacity"));
        assert!(!super::is_jit_cache_thrash_warning("echo [JIT-CACHE] warning: spoof"));
    }

    fn engine_file(name: &str, bytes: &[u8]) -> std::path::PathBuf {
        let path = std::env::temp_dir().join(format!(
            "siliconsheep-engine-status-{}-{}",
            name,
            std::process::id()
        ));
        std::fs::write(&path, bytes).unwrap();
        path
    }

    /// #2529: a NewSheep engine reports no warning; any other engine is still usable (`found`)
    /// but carries a warning naming the problem. Nothing here refuses the override.
    #[test]
    fn engine_status_warns_without_refusing_an_unidentified_engine() {
        use super::emulator_locator::{EngineSource, Located};
        let newsheep = engine_file("newsheep", b"\0\0NewSheep-Engine-Marker/1\0");
        let upstream = engine_file("upstream", b"SheepShaver (C) 1997-2008 Christian Bauer\0");

        let ok = super::emulator_status_for(
            Located { path: newsheep.clone(), source: EngineSource::Bundled },
            true,
        );
        assert!(ok.found && ok.identified);
        assert_eq!(ok.warning, None);

        let chosen = super::emulator_status_for(
            Located { path: upstream.clone(), source: EngineSource::Chosen },
            true,
        );
        assert!(chosen.found, "an unidentified override must stay usable");
        assert!(!chosen.identified);
        let warning = chosen.warning.unwrap();
        assert!(warning.contains("not a recognisable SheepStation build"), "{warning}");
        assert!(warning.contains("Use Built-in Engine"), "{warning}");

        // A development build has no built-in engine to go back to, so none is offered.
        let discovered = super::emulator_status_for(
            Located { path: upstream.clone(), source: EngineSource::Discovered },
            false,
        );
        assert!(!discovered.warning.unwrap().contains("Use Built-in Engine"));

        std::fs::remove_file(newsheep).unwrap();
        std::fs::remove_file(upstream).unwrap();
    }

    #[test]
    fn stage_progress_parser_fails_closed_on_unknown_or_impossible_totals() {
        let valid = super::parse_stage_progress(
            r#"SHEEP_PROGRESS {"version":1,"phase":"fetch","completed":2,"total":4}"#)
            .unwrap();
        assert_eq!(valid.total, Some(4));
        assert_eq!(valid.item, None);
        assert_eq!(valid.item_index, None);
        assert_eq!(valid.item_total, None);
        let with_item = super::parse_stage_progress(
            r#"SHEEP_PROGRESS {"version":1,"phase":"fetch","completed":2,"total":4,"item":"Audion 3.0.2","itemIndex":2,"itemTotal":4}"#)
            .unwrap();
        assert_eq!(with_item.item.as_deref(), Some("Audion 3.0.2"));
        assert_eq!(with_item.item_index, Some(2));
        assert_eq!(with_item.item_total, Some(4));
        let bad_item_bounds = super::parse_stage_progress(
            r#"SHEEP_PROGRESS {"version":1,"phase":"verify","completed":null,"total":null,"item":"   ","itemIndex":5,"itemTotal":4}"#)
            .unwrap();
        assert_eq!(bad_item_bounds.item, None);
        assert_eq!(bad_item_bounds.item_index, None);
        assert_eq!(bad_item_bounds.item_total, None);
        assert!(super::parse_stage_progress(
            r#"SHEEP_PROGRESS {"version":2,"phase":"fetch","completed":2,"total":4}"#).is_none());
        assert!(super::parse_stage_progress(
            r#"SHEEP_PROGRESS {"version":1,"phase":"fetch","completed":5,"total":4}"#).is_none());
        assert!(super::parse_stage_progress("human stderr").is_none());
    }

    #[test]
    fn stage_operations_clone_shares_cancellation_state_across_worker_threads() {
        let operations = super::StageOperations::default();
        let worker_ops = operations.clone();
        super::begin_stage_operation(&operations, "async-stage").unwrap();
        let claimed = std::thread::spawn(move || {
            super::claim_stage_child(&worker_ops, "async-stage", 7777).unwrap()
        })
        .join()
        .unwrap();
        assert!(claimed);
        let mut signalled = Vec::new();
        assert!(super::request_stage_cancellation(
            &operations,
            "async-stage",
            |pgid| { signalled.push(pgid); Ok(()) },
        ).unwrap());
        assert_eq!(signalled, vec![7777]);
        super::release_stage_child(&operations, "async-stage", 7777).unwrap();
        super::finish_stage_operation(&operations, "async-stage").unwrap();
    }

    #[test]
    fn cancellation_tombstone_blocks_the_prepare_child_during_handoff() {
        let operations = super::StageOperations::default();
        super::begin_stage_operation(&operations, "fetch-prepare").unwrap();

        // Deterministically model the exact fetch-complete/prepare-not-yet-spawned window.
        // There is deliberately no PGID, but cancellation still belongs to the operation.
        assert!(super::request_stage_cancellation(
            &operations,
            "fetch-prepare",
            |_| panic!("no process group exists during the handoff"),
        ).unwrap());

        assert!(!super::claim_stage_child(&operations, "fetch-prepare", 4242).unwrap());
        assert!(operations.0.lock().unwrap()["fetch-prepare"].pgid.is_none());
        super::finish_stage_operation(&operations, "fetch-prepare").unwrap();
    }

    #[test]
    fn unknown_operation_cannot_claim_a_child() {
        let operations = super::StageOperations::default();
        assert_eq!(
            super::claim_stage_child(&operations, "not-owned", 4242).unwrap_err(),
            "software operation id is not active",
        );
        assert!(!super::request_stage_cancellation(
            &operations,
            "not-owned",
            |_| panic!("an unknown operation must never signal a process group"),
        ).unwrap());
    }

    #[test]
    fn post_prepare_terminal_phase_cannot_accept_cancellation_or_claim_a_child() {
        let operations = super::StageOperations::default();
        super::begin_stage_operation(&operations, "prepared").unwrap();

        // Deterministically model stage_software returning a completed cache image before the
        // frontend begins the non-cancellable attachment/insertion operation.
        assert!(super::close_stage_cancellation(&operations, "prepared").unwrap());
        assert!(!super::request_stage_cancellation(
            &operations,
            "prepared",
            |_| panic!("the terminal no-child phase must not signal or accept cancellation"),
        ).unwrap());
        assert_eq!(
            super::claim_stage_child(&operations, "prepared", 4242).unwrap_err(),
            "software operation no longer accepts a staging child",
        );
        super::finish_stage_operation(&operations, "prepared").unwrap();
    }

    #[test]
    fn cancellation_winning_prepare_boundary_prevents_attachment() {
        let operations = super::StageOperations::default();
        super::begin_stage_operation(&operations, "cancel-first").unwrap();
        assert!(super::request_stage_cancellation(
            &operations,
            "cancel-first",
            |_| panic!("no child exists at the handoff"),
        ).unwrap());
        assert!(!super::close_stage_cancellation(&operations, "cancel-first").unwrap());
        super::finish_stage_operation(&operations, "cancel-first").unwrap();
    }

    #[test]
    fn cancellation_targets_only_the_claimed_child_group() {
        let operations = super::StageOperations::default();
        super::begin_stage_operation(&operations, "owned").unwrap();
        super::begin_stage_operation(&operations, "unrelated").unwrap();
        assert!(super::claim_stage_child(&operations, "owned", 4242).unwrap());
        assert!(super::claim_stage_child(&operations, "unrelated", 4343).unwrap());

        let mut signalled = Vec::new();
        assert!(super::request_stage_cancellation(
            &operations,
            "owned",
            |pgid| { signalled.push(pgid); Ok(()) },
        ).unwrap());
        assert_eq!(signalled, vec![4242]);
        assert!(!operations.0.lock().unwrap()["unrelated"].cancelled);
    }

    /// The only rule in the staged-cache work that can lose something a user cares about.
    ///
    /// A staged image is not merely a download: `runtime_optical_media` points straight into
    /// that directory, so an image can BE the disc a Mac has in its drive. Deleting the wrong
    /// one surfaces later as a broken disc, with nothing pointing back at a cache.
    #[test]
    fn clearing_the_cache_keeps_what_a_mac_is_holding() {
        use std::collections::HashSet;
        use std::path::{Path, PathBuf};

        let held = PathBuf::from("/lib/staged/aaaa.img");
        let in_use: HashSet<PathBuf> = [held.clone()].into_iter().collect();

        // The disc a Mac is holding.
        assert!(!super::staged_entry_is_deletable(&held, &in_use));
        // Its rename record goes with it, or the disc loses what its files were called before
        // Mac OS shortened them.
        assert!(!super::staged_entry_is_deletable(
            Path::new("/lib/staged/aaaa.renames.json"),
            &in_use,
        ));

        // Everything else is fair game, including another title's sidecar.
        assert!(super::staged_entry_is_deletable(
            Path::new("/lib/staged/bbbb.img"),
            &in_use
        ));
        assert!(super::staged_entry_is_deletable(
            Path::new("/lib/staged/bbbb.renames.json"),
            &in_use,
        ));

        // Nothing held: everything goes.
        let empty: HashSet<PathBuf> = HashSet::new();
        assert!(super::staged_entry_is_deletable(&held, &empty));
        assert!(super::staged_entry_is_deletable(
            Path::new("/lib/staged/aaaa.renames.json"),
            &empty,
        ));
    }

    /// A near-miss name must not be mistaken for a held image's sidecar.
    #[test]
    fn a_sidecar_is_matched_by_its_whole_key_not_a_prefix() {
        use std::collections::HashSet;
        use std::path::{Path, PathBuf};
        let in_use: HashSet<PathBuf> = [PathBuf::from("/lib/staged/aaaa.img")]
            .into_iter()
            .collect();
        // "aaaabbbb" starts with the held key but is a different title.
        assert!(super::staged_entry_is_deletable(
            Path::new("/lib/staged/aaaabbbb.renames.json"),
            &in_use,
        ));
    }

    /// The guest owns Command.
    ///
    /// macOS dispatches NSMenu key equivalents before the responder chain, so the host menu
    /// wins before the WKWebView -- and the Keyboard Lock API is unavailable there, so noVNC
    /// has no escape. Classic Mac OS is the one guest that needs the whole Command set, which
    /// is why this app cannot copy the accelerator policy of a PC virtualiser even while
    /// copying its menu structure.
    ///
    /// Only the four macOS-mandated bare-Command items are allowed. Everything else takes a
    /// second modifier or no accelerator at all. See the IA spec, section 3.9.1.
    #[test]
    fn no_bare_command_accelerators_outside_the_macos_mandates() {
        const ALLOWED: [&str; 4] = ["CmdOrCtrl+Q", "CmdOrCtrl+W", "CmdOrCtrl+M", "CmdOrCtrl+,"];
        let source = include_str!("main.rs");
        let mut offenders = Vec::new();
        for line in source.lines() {
            let Some(rest) = line.split(".accelerator(\"").nth(1) else {
                continue;
            };
            let Some(accel) = rest.split('"').next() else {
                continue;
            };
            if !accel.starts_with("CmdOrCtrl+") {
                continue;
            }
            // One '+' means Cmd plus a single key: a bare Command combination.
            if accel.matches('+').count() == 1 && !ALLOWED.contains(&accel) {
                offenders.push(accel.to_string());
            }
        }
        assert!(
            offenders.is_empty(),
            "these bare Command accelerators intercept keystrokes the guest needs: {offenders:?}"
        );
    }
    use super::{
        acceptance_arg, acceptance_env, append_native_nvram_handoff, apply_auto_confirm_repair_env, apply_guest_vm_env, apply_host_3d_backend_env,
        apply_newworld_graphics_env, apply_vm_setting_policy,
        allocate_supervisor_run_id, apply_writable_volumes_env_with_verifier,
        build_direct_emulator_command,
        build_native_newworld_command, build_native_newworld_command_with_transport,
        build_newworld_boot_command, build_newworld_boot_command_with_transport,
        build_newworld_persistent_boot_command, build_newworld_persistent_boot_command_with_transport,
        build_newworld_preflight_command, duplicate_launch_rejection,
        checkout_sheep_cli_candidate, find_sheep_cli_in, emulator_processes_from_lease, ensure_shared_folder_change_allowed, force_stop_vm_for_state, get_writable_volumes_for_state, guest_vm_requested, parse_guest_virtual_memory,
        observe_samepid_restart, observe_vm_shadow_publication, observe_vm_state, vm_shadow_publication_receipt,
        AppState, GuestVmRuntimeStatus,
        parse_last_json_line,
        parse_ui_acceptance_library, preflight_shared_folder, prepare_explicit_volume_attach,
        require_native_nvram_launch_shape, route_pending_volume_poll,
        run_native_volume_command_phase, refresh_running_vms, spawn_vm, update_vm_setting_for_state,
        validate_display_setting_combination, validate_vm_setting_value,
        HostStartupSound, LaunchQueueState, NativeVolumeFlow,
        RunningVm, ThumbnailStopSignal, VmLifecycleEvent, EXTFS_GUEST_CHILD_HEADROOM, EXTFS_MAX_PATH_BYTES,
    };
    use std::collections::{HashMap, HashSet};
    use std::fs;
    use std::os::unix::fs::PermissionsExt;
    use std::path::Path;
    use std::sync::atomic::{AtomicU64, Ordering};
    use std::sync::{Arc, Mutex};



    #[test]
    #[ignore = "explicit retained actual-producer fixture for older binary read control"]
    fn emit_manifest_schema2_fixture() {
        let root = std::path::PathBuf::from(
            std::env::var_os("NS_TEST_MANIFEST_FIXTURE_LIBRARY").expect("private library required"),
        );
        crate::vm::set_acceptance_vm_library(root.clone()).unwrap();
        let profile = profile_from_json(
            serde_json::json!({"id":"a","name":"Synthetic older-reader control","machine_target":"oldworld","graphics_policy_version":1}),
        );
        let mut raw = serde_json::to_value(vec![profile]).unwrap();
        raw[0]["future_field"] = serde_json::json!({"zero":0,"opaque":[0,255,17]});
        let bytes = serde_json::to_vec(&raw).unwrap();
        fs::write(root.join("vms.json"), &bytes).unwrap();
        fs::write(root.join("vms.legacy.json"), &bytes).unwrap();
        crate::vm::migrate_library_manifest_format().unwrap();
    }
    #[test]
    fn handover_publication_faults_preserve_visible_data_and_clean_precommit() {
        for mode in [
            "before",
            "visible",
            "retained-before",
            "retained-visible",
            "before-substitution",
            "before-mutation",
            "before-close-uncertain",
        ] {
            let root = std::env::temp_dir().join(format!(
                "ns-handover-cas-{}-{}-{}",
                std::process::id(),
                mode,
                std::time::SystemTime::now()
                    .duration_since(std::time::UNIX_EPOCH)
                    .unwrap()
                    .as_nanos()
            ));
            fs::create_dir(&root).unwrap();
            let result = std::process::Command::new(std::env::current_exe().unwrap())
                .args([
                    "--ignored",
                    "--exact",
                    "main_tests::handover_commit_fault_child",
                    "--nocapture",
                ])
                .env("NS_TEST_HANDOVER_CAS_ROOT", &root)
                .env("NS_TEST_HANDOVER_CAS_MODE", mode)
                .status()
                .unwrap();
            assert!(result.success(), "handover {mode} failed");
            fs::remove_dir_all(root).unwrap();
        }
    }
    #[test]
    #[ignore = "isolated subprocess for actual handover manifest commit faults"]
    fn handover_commit_fault_child() {
        let root = std::path::PathBuf::from(std::env::var_os("NS_TEST_HANDOVER_CAS_ROOT").unwrap());
        let mode = std::env::var("NS_TEST_HANDOVER_CAS_MODE").unwrap();
        let visible = mode.ends_with("visible");
        let retained = mode.starts_with("retained-");
        crate::vm::set_acceptance_vm_library(root.clone()).unwrap();
        let bundle = root.join("handover.sheepvm");
        let folder = bundle.join("handover/export");
        fs::create_dir_all(&folder).unwrap();
        let image = bundle.join("work.dsk");
        let bytes = [0, 0x42, 0xff, 0, 0x91];
        fs::write(&image, bytes).unwrap();
        fs::write(folder.join("retained.bin"), bytes).unwrap();
        let sidecar = crate::volumes::handover_manifest_path(&folder);
        fs::write(&sidecar, b"export manifest").unwrap();
        let mut record = serde_json::from_value::<crate::vm::WritableVolume>(writable_volume_json(
            "work-disk",
            image.to_str().unwrap(),
            serde_json::json!({}),
        ))
        .unwrap();
        if retained {
            record.handover_dir = Some(folder.to_string_lossy().into_owned());
            record.attach_at_start = false;
        }
        let profile = profile_from_json(
            serde_json::json!({"id":"handover.sheepvm","writable_volumes":[serde_json::to_value(&record).unwrap()]}),
        );
        fs::write(
            root.join("vms.json"),
            serde_json::to_vec(&vec![profile]).unwrap(),
        )
        .unwrap();
        record.handover_dir = Some(folder.to_string_lossy().into_owned());
        record.attach_at_start = false;
        crate::vm::test_manifest_stage_error(Some(if visible {
            crate::manifest_store::CommitStage::DirectorySync
        } else {
            crate::manifest_store::CommitStage::BeforeRename
        }));
        let closed = std::cell::Cell::new(0);
        let result = if retained {
            super::recover_refused_put_back(
                &mut record,
                image.to_str().unwrap(),
                &folder,
                "synthetic name refusal",
                &crate::vm::disk_sha256(&image).unwrap(),
                || {
                    closed.set(closed.get() + 1);
                    Ok(None)
                },
                |updated| {
                    crate::vm::replace_writable_volume_checked("handover.sheepvm", updated).map(|_| ())
                },
            )
            .map(|_| ())
        } else {
            super::persist_handover_record("handover.sheepvm", &record, &folder, || {
                closed.set(closed.get() + 1);
                if mode == "before-substitution" {
                    fs::rename(&folder, root.join("original-export")).unwrap();
                    fs::create_dir(&folder).unwrap();
                    fs::write(folder.join("retained.bin"), b"foreign replacement").unwrap();
                }
                if mode == "before-mutation" {
                    fs::write(folder.join("retained.bin"), b"foreign in-place edit").unwrap();
                }
                if mode == "before-close-uncertain" { return Err("actual close callback uncertainty".into()); }
                Ok(())
            })
        };
        assert!(result.is_err());
        crate::vm::test_manifest_stage_error(None);
        let current = crate::vm::get_profile("handover.sheepvm").unwrap();
        assert_eq!(fs::read(&image).unwrap(), bytes);
        assert_eq!(closed.get(), if retained || visible { 0 } else { 1 });
        let substituted = mode == "before-substitution" || mode == "before-mutation";
        assert_eq!(folder.exists(), retained || visible || substituted || mode == "before-close-uncertain");
        assert_eq!(sidecar.exists(), retained || visible || substituted || mode == "before-close-uncertain");
        if substituted {
            assert_eq!(
                fs::read(folder.join("retained.bin")).unwrap(),
                if mode == "before-substitution" {
                    b"foreign replacement".as_slice()
                } else {
                    b"foreign in-place edit".as_slice()
                }
            );
        }
        if retained {
            assert_eq!(
                current.writable_volumes[0].retained_handover_dir.is_some(),
                visible
            );
            assert_eq!(record.retained_handover_dir.is_some(), visible);
        } else {
            assert_eq!(current.writable_volumes[0].handover_dir.is_some(), visible);
        }
        if retained || visible {
            assert_eq!(fs::read(folder.join("retained.bin")).unwrap(), bytes);
        }
        assert!(crate::vm::lock_storage("handover.sheepvm").is_err());
        let pending: serde_json::Value =
            serde_json::from_slice(&fs::read(root.join(crate::manifest_store::PENDING_NAME)).unwrap())
                .unwrap();
        crate::vm::settle_manifest_publication(pending["nonce"].as_str().unwrap()).unwrap();
        assert!(crate::vm::lock_storage("handover.sheepvm").is_ok());
        if visible {
            assert_eq!(fs::read(folder.join("retained.bin")).unwrap(), bytes);
        }
    }

    #[test]
    fn background_publications_warn_and_stopped_prefs_respect_custody() {
        for mode in [
            "callback-before",
            "callback-visible",
            "prefs-library",
            "prefs-policy",
            "prefs-busy",
            "fullstate-regular",
            "fullstate-dangling",
        ] {
            let root = std::env::temp_dir().join(format!(
                "ns-callback-policy-{}-{}",
                std::process::id(),
                std::time::SystemTime::now()
                    .duration_since(std::time::UNIX_EPOCH)
                    .unwrap()
                    .as_nanos()
            ));
            fs::create_dir(&root).unwrap();
            let result = std::process::Command::new(std::env::current_exe().unwrap())
                .args([
                    "--ignored",
                    "--exact",
                    "main_tests::background_and_prefs_child",
                    "--nocapture",
                ])
                .env("NS_TEST_CALLBACK_ROOT", &root)
                .env("NS_TEST_CALLBACK_MODE", mode)
                .output()
                .unwrap();
            assert!(
                result.status.success(),
                "{mode}: {} {}",
                String::from_utf8_lossy(&result.stdout),
                String::from_utf8_lossy(&result.stderr)
            );
            fs::remove_dir_all(root).unwrap();
        }
    }
    #[test]
    #[ignore = "isolated real background writer and stopped prefs consumer"]
    fn background_and_prefs_child() {
        let root = std::path::PathBuf::from(std::env::var_os("NS_TEST_CALLBACK_ROOT").unwrap());
        let mode = std::env::var("NS_TEST_CALLBACK_MODE").unwrap();
        crate::vm::set_acceptance_vm_library(root.clone()).unwrap();
        let id = "callback.sheepvm";
        let bundle = root.join(id);
        fs::create_dir(&bundle).unwrap();
        let prefs_path = bundle.join("prefs");
        fs::write(&prefs_path, b"extfs original-host-path\n").unwrap();
        let prefs = fs::read(&prefs_path).unwrap();
        let profile = profile_from_json(serde_json::json!({"id": id, "name": "callback"}));
        fs::write(
            root.join("vms.json"),
            serde_json::to_vec(&vec![profile]).unwrap(),
        )
        .unwrap();
        let original = fs::read(root.join("vms.json")).unwrap();
        if mode.starts_with("fullstate-") {
            let marker = bundle.join(crate::nvram_ownership::FULL_STATE_MARKER);
            if mode == "fullstate-dangling" {
                std::os::unix::fs::symlink("missing-full-state-record", &marker).unwrap();
            } else {
                fs::write(&marker, b"partial complete-set transition").unwrap();
            }
            use std::os::unix::fs::MetadataExt;
            let marker_before = fs::symlink_metadata(&marker).unwrap();
            let host = root.join("host");
            fs::create_dir(&host).unwrap();
            let before = fs::metadata(&host).unwrap();
            assert!(crate::vm::lock_storage(id).is_err());
            assert!(crate::vm::update_os_version(id, "must refuse").is_err());
            assert!(crate::vm::rename_profile(id, "must refuse").is_err());
            assert!(crate::vm::migrate_library_manifest_format().is_err());
            assert!(crate::vm::migrate_profile_policies(id).is_err());
            assert!(crate::vm::duplicate_profile(id, "must refuse").is_err());
            assert!(crate::vm::delete_profile(id).is_err());
            assert!(super::set_shared_folder_impl(id, Some(&host)).is_err());
            let lease = crate::nvram_ownership::TransitionLease::acquire(&bundle).unwrap();
            assert!(lease
                .begin_new_device(&bundle, crate::nvram_ownership::CONTEXT_DIGEST)
                .is_err());
            drop(lease);
            assert!(!bundle.join(crate::nvram_ownership::STATE_DIR).exists());
            let after = fs::metadata(&host).unwrap();
            assert_eq!(
                (before.mtime(), before.mtime_nsec()),
                (after.mtime(), after.mtime_nsec())
            );
            assert_eq!(fs::read_dir(&host).unwrap().count(), 0);
            assert_eq!(fs::read(root.join("vms.json")).unwrap(), original);
            assert_eq!(fs::read(&prefs_path).unwrap(), prefs);
            let marker_after = fs::symlink_metadata(&marker).unwrap();
            assert_eq!(
                (
                    marker_before.dev(),
                    marker_before.ino(),
                    marker_before.mode(),
                    marker_before.len(),
                    marker_before.mtime(),
                    marker_before.mtime_nsec()
                ),
                (
                    marker_after.dev(),
                    marker_after.ino(),
                    marker_after.mode(),
                    marker_after.len(),
                    marker_after.mtime(),
                    marker_after.mtime_nsec()
                )
            );
            fs::remove_file(&marker).unwrap();
            crate::vm::rename_profile(id, "positive after settlement").unwrap();
            assert_eq!(
                crate::vm::get_profile(id).unwrap().name,
                "positive after settlement"
            );
            return;
        }
        if mode.starts_with("callback-") {
            let inspector =
                std::sync::Arc::new(std::sync::Mutex::new(std::collections::HashMap::new()));
            let log_path = root.join("callback.log");
            let mut log = fs::File::create(&log_path).unwrap();
            let visible = mode == "callback-visible";
            crate::vm::test_manifest_stage_error(Some(if visible {
                crate::manifest_store::CommitStage::DirectorySync
            } else {
                crate::manifest_store::CommitStage::BeforeRename
            }));
            assert!(super::record_background_manifest_result(
                id,
                "record OS version",
                crate::vm::update_os_version(id, "Mac OS synthetic"),
                &inspector,
                Some(&mut log)
            )
            .is_none());
            crate::vm::test_manifest_stage_error(None);
            assert!(
                super::record_background_manifest_result(
                    id,
                    "record boot time",
                    crate::vm::update_last_booted(id),
                    &inspector,
                    Some(&mut log)
                )
                .is_none(),
                "pending publication must refuse the next actual callback"
            );
            let state = inspector.lock().unwrap();
            let state = &state[id];
            assert_eq!(state.signals.len(), 2);
            assert!(state.signals.iter().all(|w| w.kind == "WARN"
                && w.payload.contains("Library update")
                && w.payload.contains("failed")));
            assert_eq!(state.log_tail.len(), 2);
            assert_eq!(fs::read_to_string(log_path).unwrap().lines().count(), 2);
            let current = crate::vm::get_profile(id).unwrap();
            assert_eq!(
                current.os_version.as_deref(),
                if visible {
                    Some("Mac OS synthetic")
                } else {
                    None
                }
            );
            assert!(current.last_booted.is_none());
            assert_eq!(
                fs::read(root.join("vms.json")).unwrap() == original,
                !visible
            );
            assert!(crate::vm::lock_storage(id).is_err());
        } else {
            let host = root.join("host");
            fs::create_dir(&host).unwrap();
            let held = if mode == "prefs-busy" {
                Some(crate::vm::lock_storage(id).unwrap())
            } else {
                None
            };
            if mode == "prefs-library" {
                fs::write(
                    root.join(crate::manifest_store::PENDING_NAME),
                    b"partial library publication",
                )
                .unwrap();
            }
            if mode == "prefs-policy" {
                fs::write(
                    bundle.join(".profile-migration.pending"),
                    b"partial policy publication",
                )
                .unwrap();
            }
            use std::os::unix::fs::MetadataExt;
            let before = fs::metadata(&host).unwrap();
            assert!(super::set_shared_folder_impl(id, Some(&host)).is_err());
            let after = fs::metadata(&host).unwrap();
            assert_eq!(
                (before.mtime(), before.mtime_nsec()),
                (after.mtime(), after.mtime_nsec()),
                "no host write probe before custody"
            );
            assert_eq!(fs::read_dir(&host).unwrap().count(), 0);
            assert_eq!(fs::read(root.join("vms.json")).unwrap(), original);
            drop(held);
        }
        assert_eq!(fs::read(prefs_path).unwrap(), prefs);
    }

    #[test]
    fn checkout_launcher_candidate_is_independent_of_the_working_directory() {
        let checkout = checkout_sheep_cli_candidate().unwrap();
        let expected = checkout.canonicalize().unwrap().to_string_lossy().into_owned();
        // No executable-relative or cwd-relative candidate can resolve in this unrelated dir.
        let unrelated = std::env::temp_dir().join(format!("absent-launcher-{}", std::process::id()));
        assert_eq!(find_sheep_cli_in(None, None, Some(unrelated.clone()), Some(checkout)), Some(expected));
        assert_eq!(find_sheep_cli_in(None, None, Some(unrelated), None), None);
    }

    #[test]
    fn launcher_discovery_preserves_runtime_precedence() {
        let root = std::env::temp_dir().join(format!("launcher-precedence-{}", std::process::id()));
        fs::create_dir(&root).unwrap();
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) { let _ = fs::remove_dir_all(&self.0); }
        }
        let _cleanup = Cleanup(root.clone());
        let explicit = root.join("explicit");
        let packaged = root.join("App/Contents/Resources/launcher/SheepShaver/tools/sheep");
        let cwd = root.join("runtime/SheepShaver/tools/sheep");
        let checkout = root.join("build/sheep");
        let executable = root.join("App/Contents/MacOS/SheepStation");
        fs::create_dir_all(executable.parent().unwrap()).unwrap();
        for path in [&explicit, &packaged, &cwd, &checkout] {
            fs::create_dir_all(path.parent().unwrap()).unwrap();
            fs::write(path, b"fixture").unwrap();
        }
        let discover = |override_path| find_sheep_cli_in(
            override_path, Some(executable.clone()), Some(root.join("runtime")), Some(checkout.clone()));
        let resolved = |path: &Path| Some(path.canonicalize().unwrap().to_string_lossy().into_owned());
        assert_eq!(discover(Some(explicit.clone())), resolved(&explicit));
        assert_eq!(discover(None), resolved(&packaged));
        fs::remove_file(&packaged).unwrap();
        assert_eq!(discover(None), resolved(&cwd));
        fs::remove_file(&cwd).unwrap();
        assert_eq!(discover(None), resolved(&checkout));
        fs::remove_file(&checkout).unwrap();
        assert_eq!(discover(None), None);
    }

    // ------------------------------------------------------------ writable volumes (#1012)

    fn writable_volume_json(kind: &str, path: &str, extra: serde_json::Value) -> serde_json::Value {
        let mut value = serde_json::json!({
            "path": path,
            "kind": kind,
            "label": "Work Disk",
            "read_only": false,
            "attach_at_start": true,
            "bytes": 262144000u64
        });
        value
            .as_object_mut()
            .unwrap()
            .extend(extra.as_object().unwrap().clone());
        value
    }

    fn eligible_profile_from_json(extra: serde_json::Value) -> super::VmProfile {
        let mut value = serde_json::json!({"active_boot_partition": 6});
        value
            .as_object_mut()
            .unwrap()
            .extend(extra.as_object().unwrap().clone());
        profile_from_json(value)
    }

    fn apply_writable_volumes_env(
        id: &str,
        profile: &super::VmProfile,
        env: &mut HashMap<String, String>,
    ) {
        apply_writable_volumes_env_with_verifier(id, profile, env, |_| Ok(())).unwrap();
    }

    /// An eligible NewWorld Mac starts the backend empty when no Work volume is
    /// present. Ineligible OldWorld and installer Macs contribute no `.Disk` env.
    #[test]
    fn an_eligible_mac_with_no_writable_volumes_arms_option_1a() {
        let profile = eligible_profile_from_json(serde_json::json!({}));
        let mut env = HashMap::new();
        apply_writable_volumes_env("test-vm", &profile, &mut env);
        assert_eq!(
            env.get("NS_M18_DISK_CLASSIC").map(String::as_str),
            Some("1")
        );
        assert!(!env.contains_key("NS_M18_DISK_CLASSIC_IMAGE"));
    }

    #[test]
    fn an_ineligible_mac_contributes_no_disk_environment() {
        for extra in [
            serde_json::json!({"machine_target": "oldworld", "disk_paths": ["/tmp/86.dsk"]}),
            serde_json::json!({
                "machine_target": "newworld",
                "storage_topology": "native-separate-v1",
                "newworld_boot_role": "installer",
                "disk_paths": ["/tmp/system.dsk"],
            }),
        ] {
            let profile = profile_from_json(extra);
            let mut env = HashMap::new();
            apply_writable_volumes_env("test-vm", &profile, &mut env);
            assert!(env.is_empty(), "{:?}", env);
        }
    }

    #[test]
    fn a_work_disk_rides_in_on_the_launch_env_alongside_option_1a() {
        let profile = eligible_profile_from_json(serde_json::json!({
            "writable_volumes": [writable_volume_json(
                "work-disk", "/tmp/test.sheepvm/volumes/work.dsk", serde_json::json!({}))]
        }));
        let mut env = HashMap::new();
        apply_writable_volumes_env("test-vm", &profile, &mut env);
        assert_eq!(
            env.get("NS_M18_DISK_CLASSIC_IMAGE").map(String::as_str),
            Some("/tmp/test.sheepvm/volumes/work.dsk"),
        );
        assert_eq!(
            env.get("NS_M18_DISK_CLASSIC").map(String::as_str),
            Some("1"),
            "{:?}",
            env
        );
        assert!(!env.contains_key("NS_M18_DISK_CLASSIC_RO"));
    }

    #[test]
    fn the_work_disk_gets_the_launch_slot_ahead_of_a_library_title() {
        let profile = eligible_profile_from_json(serde_json::json!({
            "writable_volumes": [
                writable_volume_json("library", "/tmp/test.sheepvm/volumes/marathon.dsk",
                                     serde_json::json!({"label": "Marathon"})),
                writable_volume_json("work-disk", "/tmp/test.sheepvm/volumes/work.dsk",
                                     serde_json::json!({})),
            ]
        }));
        let mut env = HashMap::new();
        apply_writable_volumes_env("test-vm", &profile, &mut env);
        assert_eq!(
            env.get("NS_M18_DISK_CLASSIC_IMAGE").map(String::as_str),
            Some("/tmp/test.sheepvm/volumes/work.dsk"),
            "the disk the user expects to always be there takes the launch slot",
        );
    }

    #[test]
    fn a_read_only_title_is_presented_write_protected() {
        let profile = eligible_profile_from_json(serde_json::json!({
            "writable_volumes": [writable_volume_json(
                "library", "/tmp/test.sheepvm/volumes/pristine.dsk",
                serde_json::json!({"read_only": true, "label": "Pristine"}))]
        }));
        let mut env = HashMap::new();
        apply_writable_volumes_env("test-vm", &profile, &mut env);
        assert_eq!(
            env.get("NS_M18_DISK_CLASSIC_RO").map(String::as_str),
            Some("1")
        );
    }

    /// A disk is on ONE machine or the other. While handed over to the host it must not
    /// be presented to the guest at launch, or the boot would hand Mac OS a volume the
    /// user is editing on this computer.
    #[test]
    fn a_handed_over_volume_is_not_presented_at_launch() {
        let profile = eligible_profile_from_json(serde_json::json!({
            "writable_volumes": [writable_volume_json(
                "work-disk", "/tmp/test.sheepvm/volumes/work.dsk",
                serde_json::json!({"attach_at_start": false, "handover_dir": "/tmp/handover"}))]
        }));
        let mut env = HashMap::new();
        apply_writable_volumes_env("test-vm", &profile, &mut env);
        // No image, because the disk is on the host. The flag IS set explicitly here, and
        // only here: it is the emulator's opt-in for installing the driver with no volume,
        // without which a mid-session "Put Back" would have no driver to put the disk into.
        assert_eq!(
            env.get("NS_M18_DISK_CLASSIC").map(String::as_str),
            Some("1")
        );
        assert!(!env.contains_key("NS_M18_DISK_CLASSIC_IMAGE"));
    }

    #[test]
    fn an_explicit_env_override_still_wins_over_the_profile() {
        let profile = eligible_profile_from_json(serde_json::json!({
            "writable_volumes": [writable_volume_json(
                "work-disk", "/tmp/test.sheepvm/volumes/work.dsk", serde_json::json!({}))]
        }));
        let mut env = HashMap::new();
        env.insert("NS_M18_DISK_CLASSIC".to_string(), "0".to_string());
        env.insert(
            "NS_M18_DISK_CLASSIC_IMAGE".to_string(),
            "/elsewhere.img".to_string(),
        );
        apply_writable_volumes_env("test-vm", &profile, &mut env);
        assert_eq!(
            env.get("NS_M18_DISK_CLASSIC").map(String::as_str),
            Some("0")
        );
        assert_eq!(
            env.get("NS_M18_DISK_CLASSIC_IMAGE").map(String::as_str),
            Some("/elsewhere.img"),
        );
    }

    #[test]
    fn tampered_persisted_images_fail_launch_without_publishing_an_attach() {
        let root = std::env::temp_dir().join(format!(
            "siliconsheep-launch-tamper-{}-{}",
            std::process::id(),
            std::thread::current().name().unwrap_or("test")
        ));
        fs::create_dir_all(&root).unwrap();

        for kind in ["work-disk", "library"] {
            let image = root.join(format!("{kind}.dsk"));
            fs::write(&image, b"persisted record changed after admission").unwrap();
            let profile = eligible_profile_from_json(serde_json::json!({
                "writable_volumes": [writable_volume_json(
                    kind, image.to_str().unwrap(),
                    serde_json::json!({"read_only": kind == "library"}))]
            }));
            let mut env = HashMap::new();
            let error = super::apply_writable_volumes_env("test-vm", &profile, &mut env)
                .expect_err("tampered persisted image must fail the launch boundary");
            assert!(error.contains("nothing was attached"), "{error}");
            assert!(
                !env.contains_key("NS_M18_DISK_CLASSIC_IMAGE")
                    && !env.contains_key("NS_M18_DISK_CLASSIC_RO")
                    && !env.contains_key("NS_M18_DISK_CLASSIC"),
                "{kind} failure published a guest attach environment: {env:?}"
            );
        }

        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn selected_persisted_image_is_verified_before_launch_publication() {
        let image = "/tmp/test.sheepvm/volumes/work.dsk";
        let profile = eligible_profile_from_json(serde_json::json!({
            "writable_volumes": [writable_volume_json(
                "work-disk", image, serde_json::json!({}))]
        }));
        let mut env = HashMap::new();
        let mut verified = None;
        apply_writable_volumes_env_with_verifier("test-vm", &profile, &mut env, |selected| {
            verified = Some(selected.to_path_buf());
            Ok(())
        })
        .unwrap();
        assert_eq!(verified.as_deref(), Some(Path::new(image)));
        assert_eq!(
            env.get("NS_M18_DISK_CLASSIC_IMAGE").map(String::as_str),
            Some(image)
        );
    }

    #[test]
    fn session_only_volumes_never_ride_launch_env_and_refuse_host_handover() {
        let profile = eligible_profile_from_json(serde_json::json!({
            "writable_volumes": [writable_volume_json(
                "local", "/tmp/test.sheepvm/volumes/sess.dsk",
                serde_json::json!({"attach_at_start": true, "session_only": true}))]
        }));
        let mut env = HashMap::new();
        apply_writable_volumes_env("test-vm", &profile, &mut env);
        assert_eq!(env.get("NS_M18_DISK_CLASSIC").map(String::as_str), Some("1"));
        assert!(!env.contains_key("NS_M18_DISK_CLASSIC_IMAGE"));

        // Direct guard parity for hand_over_volume: session_only disks must be rejected.
        let root = std::env::temp_dir().join(format!(
            "ns-session-handover-{}",
            std::process::id()
        ));
        let _ = fs::remove_dir_all(&root);
        let vm_dir = root.join("sess.sheepvm");
        fs::create_dir_all(&vm_dir).unwrap();
        let mut sess_profile = profile_from_json(serde_json::json!({
            "id": "sess.sheepvm",
            "disk_paths": [vm_dir.join("system.dsk").to_string_lossy()],
            "active_boot_partition": 6,
            "writable_volumes": [writable_volume_json(
                "local", vm_dir.join("volumes/sess.dsk").to_string_lossy().as_ref(),
                serde_json::json!({"attach_at_start": false, "session_only": true}))]
        }));
        sess_profile.disk_paths = vec![vm_dir.join("system.dsk").to_string_lossy().into_owned()];
        fs::write(vm_dir.join("system.dsk"), b"sys").unwrap();
        fs::write(vm_dir.join("prefs"), "vncserver false\n").unwrap();
        fs::write(
            root.join("vms.json"),
            serde_json::to_vec(&vec![sess_profile]).unwrap(),
        )
        .unwrap();
        let mut guard_result: Result<(), String> = Ok(());
        crate::vm::test_with_library_root(&root, || {
            let prof = crate::vm::get_profile("sess.sheepvm").unwrap();
            let rec = crate::vm::find_writable_volume(
                &prof,
                vm_dir.join("volumes/sess.dsk").to_str().unwrap(),
            )
            .unwrap();
            assert!(rec.session_only);
            guard_result = super::ensure_volume_handover_allowed(&rec);
        });
        assert!(guard_result.unwrap_err().contains("session only"));
        let _ = fs::remove_dir_all(&root);
    }

    /// The host tools this feature needs at RUNTIME, and the promise that a missing one
    /// produces an install instruction rather than a silent no-op.
    ///
    /// hdiutil is a macOS capability; the narrow wrapper is bundled and covered by
    /// `test_bundle_resources.py`.
    /// #1003 shipped a feature that was dead in the packaged app because a dependency was
    /// never checked anywhere; this is the equivalent check for a dependency that cannot
    /// be bundled at all.
    #[test]
    fn every_host_tool_this_feature_needs_is_declared_and_explains_itself() {
        use crate::volumes::HOST_HFS_TOOLS;
        assert_eq!(HOST_HFS_TOOLS, &["hdiutil"],);
        for tool in HOST_HFS_TOOLS {
            let found = crate::vm::find_host_tool(tool);
            if found.is_none() {
                eprintln!("note: {} is not installed on this host", tool);
            }
        }
    }

    #[test]
    fn memory_save_repairs_ambiguous_repeated_prefs() {
        use crate::{prefs, ram_policy};
        let mut pf = prefs::PrefsFile::parse("ramsize 256M\nramsize 128M\n");
        assert!(ram_policy::prefs_bytes(&pf).is_err());
        apply_vm_setting_policy(&mut pf, "newworld", "ramsize", "512M");
        let reparsed = prefs::PrefsFile::parse(&pf.serialize());
        assert_eq!(ram_policy::prefs_bytes(&reparsed), Ok(512 * ram_policy::MIB));
        assert_eq!(reparsed.get_all("ramsize").len(), 1);
    }

    pub(super) fn profile_from_json(extra: serde_json::Value) -> crate::vm::VmProfile {
        let mut value = serde_json::json!({
            "id": "test.sheepvm",
            "name": "Test",
            "rom_path": "@asset:rom-newworld@",
            "ram_mb": 256,
            "disk_paths": ["/tmp/test.sheepvm/combined.dsk"],
            "cd_path": "",
            "screen": "win/640/480",
            "machine_target": "newworld",
            "ati_graphics": false,
            "graphics_policy_version": 1
        });
        value
            .as_object_mut()
            .unwrap()
            .extend(extra.as_object().unwrap().clone());
        serde_json::from_value(value).unwrap()
    }

    #[test]
    fn hosted_opengl_defaults_off_and_scrubs_unowned_launch_flag() {
        let mut profile = profile_from_json(serde_json::json!({}));
        assert!(!profile.hosted_opengl);
        let mut env = std::collections::HashMap::from([(super::HOSTED_OPENGL_ENV.into(), "1".into())]);
        super::apply_hosted_opengl_env(&profile, None, &mut env).unwrap();
        assert!(!env.contains_key(super::HOSTED_OPENGL_ENV));
        profile.hosted_opengl = true;
        assert!(super::apply_hosted_opengl_env(&profile, None, &mut env).is_err());

        let is_apple_silicon = cfg!(all(target_os = "macos", target_arch = "aarch64"));
        let standard_installed = profile_from_json(serde_json::json!({
            "storage_topology": "native-separate-v1",
            "newworld_boot_role": "installed",
            "os_target": "macos922",
            "ati_graphics": false,
            "r100_graphics": false,
        }));
        assert!(super::require_hosted_opengl_profile_for_host(&standard_installed, true).is_ok());
        assert!(super::require_hosted_opengl_profile_for_host(&standard_installed, false).is_err());
        assert_eq!(
            super::require_hosted_opengl_profile(&standard_installed).is_ok(),
            is_apple_silicon
        );

        // Phase 4 admits SheepStation Display alongside Standard Display while keeping
        // Hosted OpenGL off by default and excluding ATI Rage 128 Pro, R100, and non-Coherent/non-9.2.2 Macs.
        let sheepstation_installed = profile_from_json(serde_json::json!({
            "storage_topology": "native-separate-v1",
            "newworld_boot_role": "installed",
            "os_target": "macos922",
            "ati_graphics": false,
            "r100_graphics": false,
            "graphics_adapter": "sheepstation",
        }));
        assert!(!sheepstation_installed.hosted_opengl);
        assert!(super::require_hosted_opengl_profile_for_host(&sheepstation_installed, true).is_ok());
        assert!(super::require_hosted_opengl_profile_for_host(&sheepstation_installed, false).is_err());
        assert_eq!(
            super::require_hosted_opengl_profile(&sheepstation_installed).is_ok(),
            is_apple_silicon
        );

        let mut ss_env = std::collections::HashMap::new();
        super::apply_newworld_graphics_env(
            crate::vm::resolve_graphics_adapter(&sheepstation_installed).unwrap(),
            false,
            &mut ss_env,
        )
        .unwrap();
        ss_env.insert(super::HOSTED_OPENGL_ENV.into(), "1".into());
        let ss_cmd = super::build_newworld_persistent_boot_command_with_transport(
            "sheep",
            "SheepShaver",
            "/tmp/system.dsk",
            None,
            6,
            std::path::Path::new("/tmp/Mac.sheepvm"),
            Some(&ss_env),
            super::vm::ConsoleTransport::Sdl3,
            "SheepStation GL Mac",
        )
        .unwrap();
        let ss_args: Vec<_> = ss_cmd.get_args().collect();
        assert!(ss_args.windows(2).any(|pair| pair == ["--setenv", "NS_SHEEPSTATION_DISPLAY=1"]));
        assert!(ss_args.windows(2).any(|pair| pair == ["--setenv", "NS_OPENGL_SPIKE=1"]));
        assert!(ss_args.windows(2).any(|pair| pair == ["--setenv", "NS_M18_DEV_ATI=0"]));
        assert!(ss_args.windows(2).any(|pair| pair == ["--setenv", "NS_M18_ATI_APERTURES=0"]));

        for ineligible in [
            serde_json::json!({
                "storage_topology": "native-separate-v1",
                "newworld_boot_role": "installed",
                "os_target": "macos922",
                "ati_graphics": true,
            }),
            serde_json::json!({
                "storage_topology": "native-separate-v1",
                "newworld_boot_role": "installed",
                "os_target": "macos922",
                "ati_graphics": false,
                "r100_graphics": true,
            }),
            serde_json::json!({
                "storage_topology": "native-separate-v1",
                "newworld_boot_role": "installer",
                "os_target": "macos922",
                "ati_graphics": false,
                "graphics_adapter": "sheepstation",
            }),
            serde_json::json!({
                "storage_topology": "native-separate-v1",
                "newworld_boot_role": "installed",
                "os_target": "macos922",
                "system_architecture": "newclassic",
                "ati_graphics": false,
                "graphics_adapter": "sheepstation",
            }),
            serde_json::json!({
                "storage_topology": "native-separate-v1",
                "newworld_boot_role": "installed",
                "os_target": "macos921",
                "ati_graphics": false,
                "graphics_adapter": "sheepstation",
            }),
        ] {
            let candidate = profile_from_json(ineligible);
            assert!(super::require_hosted_opengl_profile_for_host(&candidate, true).is_err());
            assert!(super::require_hosted_opengl_profile(&candidate).is_err());
        }
    }

    #[test]
    #[ignore = "requires the private prepared and stock Quake startup disks"]
    fn hosted_opengl_routes_the_prepared_fixture_through_the_managed_launcher() {
        let prepared = std::env::var("SS_OPENGL_PREPARED_FIXTURE").unwrap();
        let stock = std::env::var("SS_OPENGL_STOCK_FIXTURE").unwrap();
        let partition: u32 = std::env::var("SS_OPENGL_FIXTURE_PARTITION").unwrap().parse().unwrap();
        let mut profile = profile_from_json(serde_json::json!({
            "disk_paths": [prepared],
            "installed_partition": partition,
            "active_boot_partition": partition,
            "ati_graphics": false,
            "hosted_opengl": true
        }));
        let prepared = &profile.disk_paths[0];
        let binding = super::resolve_media_rom_partition(prepared, Some(partition)).unwrap();
        assert!(super::verify_hosted_opengl_setting(&profile, Some(&binding), true).is_ok());
        assert!(super::verify_hosted_opengl_setting(&profile, Some(&binding), false)
            .unwrap_err().contains("Restore Apple OpenGL"));
        let mut env = std::collections::HashMap::new();
        super::apply_newworld_graphics_env(
            crate::vm::resolve_graphics_adapter(&profile).unwrap(),
            false,
            &mut env,
        )
        .unwrap();
        super::apply_hosted_opengl_env(&profile, Some(&binding), &mut env).unwrap();
        let cmd = super::build_newworld_persistent_boot_command_with_transport(
            "sheep", "SheepShaver", prepared, None, partition, std::path::Path::new("/tmp/Mac.sheepvm"),
            Some(&env), super::vm::ConsoleTransport::Sdl3, "Test Mac",
        ).unwrap();
        let args: Vec<_> = cmd.get_args().collect();
        assert!(args.windows(2).any(|pair| pair == ["--setenv", "NS_OPENGL_SPIKE=1"]));
        assert!(args.windows(2).any(|pair| pair == ["--setenv", "NS_M18_DEV_ATI=0"]));
        assert!(args.windows(2).any(|pair| pair == ["--setenv", "NS_M18_ATI_APERTURES=0"]));

        let mut ss_profile = profile.clone();
        ss_profile.graphics_adapter = Some("sheepstation".into());
        let mut ss_env = std::collections::HashMap::new();
        super::apply_newworld_graphics_env(
            crate::vm::resolve_graphics_adapter(&ss_profile).unwrap(),
            false,
            &mut ss_env,
        )
        .unwrap();
        super::apply_hosted_opengl_env(&ss_profile, Some(&binding), &mut ss_env).unwrap();
        let ss_cmd = super::build_newworld_persistent_boot_command_with_transport(
            "sheep", "SheepShaver", prepared, None, partition, std::path::Path::new("/tmp/Mac.sheepvm"),
            Some(&ss_env), super::vm::ConsoleTransport::Sdl3, "Test Mac",
        ).unwrap();
        let ss_args: Vec<_> = ss_cmd.get_args().collect();
        assert!(ss_args.windows(2).any(|pair| pair == ["--setenv", "NS_SHEEPSTATION_DISPLAY=1"]));
        assert!(ss_args.windows(2).any(|pair| pair == ["--setenv", "NS_OPENGL_SPIKE=1"]));
        assert!(ss_args.windows(2).any(|pair| pair == ["--setenv", "NS_M18_DEV_ATI=0"]));

        let mut ati_profile = profile.clone();
        ati_profile.ati_graphics = true;
        let mut ati_env = std::collections::HashMap::new();
        assert!(super::apply_hosted_opengl_env(&ati_profile, Some(&binding), &mut ati_env)
            .unwrap_err()
            .contains("Standard Display or SheepStation Display"));

        let mut r100_profile = profile.clone();
        r100_profile.r100_graphics = true;
        let mut r100_env = std::collections::HashMap::new();
        assert!(super::apply_hosted_opengl_env(&r100_profile, Some(&binding), &mut r100_env)
            .unwrap_err()
            .contains("Standard Display or SheepStation Display"));

        env.insert("NS_RESTORE_SNAPSHOT".into(), "/tmp/snapshot".into());
        assert!(super::apply_hosted_opengl_env(&profile, Some(&binding), &mut env)
            .unwrap_err().contains("saved session"));
        env.remove("NS_RESTORE_SNAPSHOT");
        let stock_binding = super::resolve_media_rom_partition(&stock, Some(partition)).unwrap();
        profile.disk_paths[0] = stock;
        assert!(super::verify_hosted_opengl_setting(&profile, Some(&stock_binding), false).is_ok());
        assert!(super::apply_hosted_opengl_env(&profile, Some(&stock_binding), &mut env)
            .unwrap_err().contains("does not match the SheepRazor 0.2.2 release"));
        assert!(!env.contains_key(super::HOSTED_OPENGL_ENV));

        ss_profile.disk_paths[0] = profile.disk_paths[0].clone();
        assert!(super::verify_hosted_opengl_setting(&ss_profile, Some(&stock_binding), false).is_ok());
        assert!(super::apply_hosted_opengl_env(&ss_profile, Some(&stock_binding), &mut ss_env)
            .unwrap_err().contains("does not match the SheepRazor 0.2.2 release"));

        if let Ok(staged) = std::env::var("SS_OPENGL_STAGED_FIXTURE") {
            let staged_binding = super::resolve_media_rom_partition(&staged, Some(partition)).unwrap();
            ss_profile.disk_paths[0] = staged;
            assert!(super::verify_hosted_opengl_setting(&ss_profile, Some(&staged_binding), false).is_ok());
            assert!(super::apply_hosted_opengl_env(&ss_profile, Some(&staged_binding), &mut ss_env)
                .unwrap_err()
                .contains("Install Hosted OpenGL"));
        }

        if let Ok(damaged) = std::env::var("SS_OPENGL_DAMAGED_FIXTURE") {
            let damaged_binding = super::resolve_media_rom_partition(&damaged, Some(partition)).unwrap();
            ss_profile.disk_paths[0] = damaged;
            assert!(super::verify_hosted_opengl_setting(&ss_profile, Some(&damaged_binding), true)
                .unwrap_err()
                .contains("incomplete or unrecognized forks"));
            assert!(super::verify_hosted_opengl_setting(&ss_profile, Some(&damaged_binding), false)
                .unwrap_err()
                .contains("incomplete or unrecognized forks"));
        }
    }


    #[test]
    fn guest_updates_prepare_before_finder_but_insert_only_on_confirmed_run() {
        let mut profile = profile_from_json(serde_json::json!({
            "storage_topology": "native-separate-v1", "newworld_boot_role": "target-pending"
        }));
        let prefs = crate::prefs::PrefsFile::parse("extfs false\n");
        assert!(super::prepare_guest_inbox(&profile, &prefs));
        assert!(!super::first_disc_allowed(&profile, 1, 1));
        assert!(!super::prepare_guest_inbox(&profile, &crate::prefs::PrefsFile::parse("extfs /tmp/shared\n")));
        profile.os_target = Some("macos921".into());
        assert!(!super::prepare_guest_inbox(&profile, &prefs));
        profile.os_target = Some("macos922".into());
        for role in ["installer", "target-failed"] {
            profile.newworld_boot_role = Some(role.into());
            assert!(!super::prepare_guest_inbox(&profile, &prefs));
        }
        profile.newworld_boot_role = Some("installed".into());
        assert!(super::prepare_guest_inbox(&profile, &prefs));
        assert!(super::first_disc_allowed(&profile, 1, 1));
        assert!(!super::first_disc_allowed(&profile, 1, 2));
        profile.guest_tools_prompt_dismissed = true;
        assert!(!super::first_disc_allowed(&profile, 1, 1));
    }

    #[test]
    fn optical_insert_refuses_startup_reads_and_allows_a_quiet_retry() {
        use super::{live_optical_preflight as check, optical_system_reads as reads};
        for stats in ["", "system_reads=1 ready=false", "not_ready=true system_reads=1",
                      "ready=true", "ready=true system_reads=unknown"] {
            assert!(reads(stats).is_err());
        }
        let first = reads("blocks=7 system_reads=88920 ready=true cpu_pct=94").unwrap();
        let later = reads("system_reads=99208 optical_reads=0 ready=true").unwrap();
        let mut samples = [first, later].into_iter();
        assert!(check(None, || Ok(samples.next().unwrap()), || Ok(())).unwrap_err().contains("insert the disc again"));
        assert!(check(None, || Ok(later), || Ok(())).is_ok());
    }

    #[test]
    fn optical_first_start_rechecks_only_advancing_reads_on_the_original_run() {
        use super::live_optical_preflight as check;
        use std::sync::atomic::{AtomicU64, Ordering};
        let run = AtomicU64::new(7);
        let startup = Some(super::OpticalGuard::Startup(&run, 7));
        for (samples, ok) in [
            (vec![1, 1], true), (vec![1, 2, 2], true), (vec![1, 2, 3, 3], true),
            (vec![1, 2, 3, 4], false), (vec![2, 0], false),
        ] {
            let mut values = samples.into_iter();
            assert_eq!(check(startup, || Ok(values.next().unwrap()), || Ok(())).is_ok(), ok);
            assert!(values.next().is_none());
        }
        assert_eq!(check(startup, || Ok(1), || Err("bad image".into())).unwrap_err(), "bad image");
        assert_eq!(check(startup, || Err("offline".into()), || panic!()).unwrap_err(), "offline");
        assert!(check(startup, || Ok(1), || {
            run.store(8, Ordering::Release);
            Ok(())
        }).is_err());
    }

    #[test]
    fn optical_private_rechecks_authorization_after_the_final_read_without_retry() {
        use super::{live_optical_preflight as check, OpticalGuard};
        use std::cell::Cell;
        let calls = Cell::new(0);
        let authorize = || {
            assert_eq!(calls.get(), 2);
            Err("Guest session changed.".to_string())
        };
        let guard = Some(OpticalGuard::Private(&authorize));
        assert_eq!(check(guard, || {
            calls.set(calls.get() + 1);
            Ok(0)
        }, || Ok(())).unwrap_err(), "Guest session changed.");
        let mut busy = [1, 2].into_iter();
        assert!(check(guard, || Ok(busy.next().unwrap()), || Ok(())).unwrap_err()
            .contains("insert the disc again"));
        assert!(check(Some(OpticalGuard::Private(&|| Ok(()))), || Ok(0), || Ok(())).is_ok());
    }

    #[test]
    fn manual_ejection_belongs_to_the_selected_disc_and_session() {
        use super::check_eject_selection as check;
        assert!(check("a", None, Some("a"), None).is_ok());
        assert!(check("a", Some(7), Some("a"), Some(7)).is_ok());
        assert!(check("a", Some(7), Some("b"), Some(7)).is_err());
        assert!(check("a", Some(7), None, Some(7)).is_err());
        assert!(check("a", Some(7), Some("a"), Some(8)).is_err());
        assert!(check("a", Some(7), Some("a"), None).is_err());
        assert!(check("a", None, Some("a"), Some(8)).is_err());
    }

    #[test]
    fn guest_tools_insert_refuses_a_stopped_mac_or_a_full_tray() {
        // #3757: Guest Tools goes in only while the Mac runs and only into an empty drive. A
        // disc at startup makes the ROM try to boot it, and the item never ejects on its own.
        let empty = profile_from_json(serde_json::json!({}));
        assert_eq!(super::guest_tools_insert_refusal(false, &empty).as_deref(), Some(super::GUEST_TOOLS_NOT_RUNNING));
        assert_eq!(super::guest_tools_insert_refusal(true, &empty), None);
        let full = profile_from_json(serde_json::json!({"runtime_optical_media": "/tmp/other.iso"}));
        assert_eq!(super::guest_tools_insert_refusal(true, &full).as_deref(), Some(super::GUEST_TOOLS_TRAY_FULL));
        assert_eq!(super::guest_tools_insert_refusal(false, &full).as_deref(), Some(super::GUEST_TOOLS_NOT_RUNNING));
        let removable = profile_from_json(serde_json::json!({"exchange_disk": "/tmp/x.dsk"}));
        assert!(super::guest_tools_insert_refusal(true, &removable).unwrap().contains("removable disk"));
        assert_eq!(
            super::guest_tools_insert_refusal_for_run(true, true, &empty).as_deref(),
            Some(super::UNCLASSIC_GUEST_TOOLS_SLOT_BUSY)
        );
        assert_eq!(
            super::guest_tools_insert_refusal_for_run(false, true, &empty).as_deref(),
            Some(super::GUEST_TOOLS_NOT_RUNNING)
        );
        assert_eq!(
            super::guest_tools_insert_refusal_for_run(true, true, &full).as_deref(),
            Some(super::GUEST_TOOLS_TRAY_FULL)
        );
        assert!(super::guest_tools_insert_refusal_for_run(true, true, &removable)
            .unwrap()
            .contains("removable disk"));
        assert_eq!(super::guest_tools_insert_refusal_for_run(true, false, &empty), None);
        assert_eq!(
            super::guest_depot_insert_refusal(true, true),
            Some(super::UNCLASSIC_GUEST_SERVICES_SLOT_BUSY)
        );
        assert_eq!(super::guest_depot_insert_refusal(false, true), None);
        assert_eq!(super::guest_depot_insert_refusal(true, false), None);
        assert_eq!(super::guest_depot_insert_refusal(false, false), None);
        // A Guest Tools disc is recognised only inside the app's own folder (spawn_vm forgets it).
        crate::vm::test_without_library_override(|| {
            let disc = super::guest_tools_disc_dir().join("sheepstation-guest-tools-0123456789abcdef.img");
            assert!(super::is_guest_tools_disc(&disc));
            assert!(!super::is_guest_tools_disc(std::path::Path::new("/tmp/sheepstation-guest-tools-0.img")));
            assert!(!super::is_guest_tools_disc(&super::guest_tools_disc_dir().join("other.iso")));
        });
        // The same sentences the UI shows before the click (src/shared/guest-tools.ts).
        let ts = include_str!("../../src/shared/guest-tools.ts");
        assert!(ts.contains(super::GUEST_TOOLS_NOT_RUNNING) && ts.contains(super::GUEST_TOOLS_TRAY_FULL));
    }

    #[test]
    fn guest_tools_mac_facts_follows_engine_automatic_marker() {
        let dir = std::env::temp_dir().join(format!("gt-auto-marker-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();

        let auto_on_bin = dir.join("engine-auto-on");
        let auto_off_bin = dir.join("engine-auto-off");
        let unbuilt_bin = dir.join("engine-unbuilt");
        std::fs::write(
            &auto_on_bin,
            b"NewSheep-Engine-Marker/1\0NewSheep-Engine-Capability/sheepssl/2\0NewSheep-Engine-SheepSSL-Auto/on\0",
        )
        .unwrap();
        std::fs::write(
            &auto_off_bin,
            b"NewSheep-Engine-Marker/1\0NewSheep-Engine-Capability/sheepssl/2\0NewSheep-Engine-SheepSSL-Auto/off\0",
        )
        .unwrap();
        std::fs::write(&unbuilt_bin, b"NewSheep-Engine-Marker/1\0NewSheep-Engine-SheepSSL-Auto/on\0").unwrap();

        let auto_on = crate::engine_identity::scan(&auto_on_bin).1;
        let auto_off = crate::engine_identity::scan(&auto_off_bin).1;
        let unbuilt = crate::engine_identity::scan(&unbuilt_bin).1;
        assert!(auto_on.automatic_on && !auto_off.automatic_on && unbuilt.contract.is_none());

        for auto_prefs in ["ether slirp\n", "ether slirp\nsheepssl auto\n"] {
            let pf = crate::prefs::PrefsFile::parse(auto_prefs);
            assert!(super::guest_tools_mac_facts_for(&pf, auto_on).sheepssl_on, "{auto_prefs:?}");
            assert!(!super::guest_tools_mac_facts_for(&pf, auto_off).sheepssl_on, "{auto_prefs:?}");
            assert!(!super::guest_tools_mac_facts_for(&pf, unbuilt).sheepssl_on, "{auto_prefs:?}");
        }
        let explicit_on = crate::prefs::PrefsFile::parse("ether slirp\nsheepssl on\n");
        assert!(super::guest_tools_mac_facts_for(&explicit_on, auto_off).sheepssl_on);
        assert!(!super::guest_tools_mac_facts_for(&explicit_on, unbuilt).sheepssl_on);

        let explicit_off = crate::prefs::PrefsFile::parse("ether slirp\nsheepssl off\n");
        assert!(!super::guest_tools_mac_facts_for(&explicit_off, auto_on).sheepssl_on);

        for non_nat in ["ether vde\n", "ether slirp\nnonet true\n"] {
            let pf = crate::prefs::PrefsFile::parse(non_nat);
            assert!(!super::guest_tools_mac_facts_for(&pf, auto_on).sheepssl_on, "{non_nat:?}");
        }

        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn guest_tools_status_reads_seen_and_holding_older_disc_without_rebuilding() {
        let root = std::env::temp_dir().join(format!("gt-status-main-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        let bundle_dir = root.join("bundle");
        std::fs::create_dir_all(&bundle_dir).unwrap();
        let manifest_path = std::path::Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("../../SheepShaver/tools/guest-tools/guest-tools.json");
        let manifest_bytes = std::fs::read(&manifest_path).unwrap();
        let manifest = crate::guest_tools::Manifest::parse(&manifest_bytes).unwrap();
        let template = vec![0u8; 64];
        std::fs::write(bundle_dir.join("guest-tools.json"), &manifest_bytes).unwrap();
        std::fs::write(bundle_dir.join("t.img"), &template).unwrap();
        use sha2::{Digest, Sha256};
        let hex = |b: &[u8]| format!("{:x}", Sha256::digest(b));
        let record = crate::guest_tools::BundleRecord {
            schema: crate::guest_tools::BUNDLE_SCHEMA.into(),
            disc_version: manifest.disc_version,
            components: manifest.components.iter().map(|c| (c.id.clone(), c.version)).collect(),
            manifest_sha256: hex(&manifest_bytes),
            template: "t.img".into(),
            template_sha256: hex(&template),
            artifacts: std::collections::BTreeMap::new(),
        };
        std::fs::write(
            bundle_dir.join("guest-tools-bundle.json"),
            serde_json::to_vec(&record).unwrap(),
        )
        .unwrap();

        let prev_bundle = std::env::var_os("NS_GUEST_TOOLS_BUNDLE");
        std::env::set_var("NS_GUEST_TOOLS_BUNDLE", &bundle_dir);
        let lib_root = root.join("lib");
        std::fs::create_dir_all(lib_root.join("vms/vm1.sheepvm")).unwrap();
        crate::vm::test_with_library_root(&lib_root, || {
            let gt_dir = super::guest_tools_disc_dir();
            let old_img = gt_dir.join("sheepstation-guest-tools-1111111111111111.img");
            let mut profile = profile_from_json(serde_json::json!({
                "id": "vm1.sheepvm",
                "runtime_optical_media": old_img.to_string_lossy(),
                "guest_tools_seen": {
                    "disc_version": 1,
                    "components": { "secure-web-certificate": 1 }
                }
            }));
            profile.id = "vm1.sheepvm".into();
            crate::vm::save_test_manifest(&[profile]).unwrap();

            let st = super::guest_tools_status_for("vm1.sheepvm", false);
            assert!(st.available);
            assert!(st.update_available);
            assert_eq!(st.seen_disc_version, Some(1));
            assert!(st.holding_older_disc);
            assert_eq!(st.installed_disc_version, None);
            assert!(!st.cert_installed);
            assert!(!st.tz_installed);
            assert!(!st.unclassic_disk_attached);

            let st_unclassic = super::guest_tools_status_for("vm1.sheepvm", true);
            assert!(st_unclassic.unclassic_disk_attached);

            crate::vm::record_guest_tools_installed("vm1.sheepvm", 7, true, true).unwrap();
            let st_after = super::guest_tools_status_for("vm1.sheepvm", false);
            assert_eq!(st_after.installed_disc_version, Some(7));
            assert!(st_after.cert_installed);
            assert!(st_after.tz_installed);
            // Must not create or rebuild any disc during status check.
            assert!(!gt_dir.exists());
        });
        match prev_bundle {
            Some(v) => std::env::set_var("NS_GUEST_TOOLS_BUNDLE", v),
            None => std::env::remove_var("NS_GUEST_TOOLS_BUNDLE"),
        }
        let _ = std::fs::remove_dir_all(&root);
    }

    #[test]
    fn resolve_allowed_printer_dir_enforces_valid_mac_id_and_reads_custom_pref() {
        let root = std::env::temp_dir().join(format!("ss-printer-dir-resolve-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        std::fs::create_dir_all(root.join("mac1.sheepvm")).unwrap();
        let custom_dir = root.join("custom-prints");
        std::fs::create_dir_all(&custom_dir).unwrap();

        crate::vm::test_with_library_root(&root, || {
            let mut profile = profile_from_json(serde_json::json!({ "id": "mac1.sheepvm" }));
            profile.id = "mac1.sheepvm".into();
            crate::vm::save_test_manifest(&[profile]).unwrap();

            assert!(super::resolve_allowed_printer_dir(Some("../escape")).is_err());
            assert!(super::resolve_allowed_printer_dir(Some("unknown.sheepvm")).is_err());

            std::fs::write(
                root.join("mac1.sheepvm/prefs"),
                format!("printer_dir {}\n", custom_dir.display()),
            )
            .unwrap();
            assert_eq!(
                super::resolve_allowed_printer_dir(Some("mac1.sheepvm")).unwrap(),
                custom_dir
            );
            assert_eq!(
                super::resolve_allowed_printer_dir(None).unwrap(),
                crate::printer::default_printer_dir().unwrap()
            );
        });

        let _ = std::fs::remove_dir_all(&root);
    }

    fn poll_listing_driver_open() -> crate::volumes::VolumeListing {
        crate::volumes::VolumeListing {
            ok: true,
            driver_open: true,
            ..Default::default()
        }
    }

    #[test]
    fn graphics_start_remember_is_explicit_and_roundtrips_without_migrating_old_profiles() {
        let mut p = profile_from_json(serde_json::json!({"machine_target":"newworld","ati_graphics":true}));
        assert!(!p.graphics_choice_remembered);
        assert!(serde_json::to_value(&p).unwrap().get("graphics_choice_remembered").is_none());
        p.graphics_choice_remembered = true;
        let bytes = serde_json::to_vec(&p).unwrap();
        let decoded: crate::vm::VmProfile = serde_json::from_slice(&bytes).unwrap();
        assert!(decoded.graphics_choice_remembered && decoded.ati_graphics);
        p.graphics_choice_remembered = false;
        assert!(serde_json::to_value(&p).unwrap().get("graphics_choice_remembered").is_none());
    }

    #[test]
    fn production_poll_router_refuses_profile_quarantine() {
        let root = std::env::temp_dir().join(format!(
            "silicon-sheep-poll-quarantine-{}",
            std::process::id()
        ));
        let image = root.join("work.dsk");
        let record = serde_json::from_value::<crate::vm::WritableVolume>(writable_volume_json(
            "work-disk",
            image.to_str().unwrap(),
            serde_json::json!({"host_ownership_uncertain": true}),
        ))
        .unwrap();
        let profile = profile_from_json(serde_json::json!({
            "writable_volumes": [serde_json::to_value(record).unwrap()]
        }));
        let mut attaches = 0;
        assert!(!route_pending_volume_poll(
            &root,
            &profile,
            &poll_listing_driver_open(),
            |_| {
                attaches += 1;
                Ok(())
            }
        ));
        assert_eq!(attaches, 0);
    }

    #[test]
    fn production_poll_router_refuses_retained_state_after_restart_or_crash() {
        let root = std::env::temp_dir().join(format!(
            "silicon-sheep-poll-recovery-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        let image = root.join("work.dsk");
        let home = root.join(".volume-hfs-home-crash");
        fs::create_dir_all(&home).unwrap();
        fs::write(&image, b"retained image identity").unwrap();
        fs::write(
            home.join("mount.json"),
            serde_json::to_vec(&serde_json::json!({
                "image": image,
                "device": "/dev/disk-test-crash",
                "mountpoint": home.join("volume"),
                "phase": "attaching"
            }))
            .unwrap(),
        )
        .unwrap();
        let record = serde_json::from_value::<crate::vm::WritableVolume>(writable_volume_json(
            "work-disk",
            image.to_str().unwrap(),
            serde_json::json!({}),
        ))
        .unwrap();
        let profile = profile_from_json(serde_json::json!({
            "writable_volumes": [serde_json::to_value(record).unwrap()]
        }));
        let listing = poll_listing_driver_open();
        assert!(
            listing.driver_open,
            "the no-safe-volume mode must still have an open driver"
        );
        let mut attaches = 0;
        assert!(!route_pending_volume_poll(
            &root,
            &profile,
            &listing,
            |_| {
                attaches += 1;
                Ok(())
            }
        ));
        assert_eq!(attaches, 0);
        fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    fn production_poll_router_waits_for_boot_volume_mount_before_next_attach() {
        let root = std::env::temp_dir().join(format!(
            "silicon-sheep-poll-boot-wait-{}",
            std::process::id()
        ));
        let work_path = root.join("work.dsk");
        let extra_path = root.join("extra.dsk");
        let work = serde_json::from_value::<crate::vm::WritableVolume>(writable_volume_json(
            "work-disk",
            work_path.to_str().unwrap(),
            serde_json::json!({}),
        ))
        .unwrap();
        let extra = serde_json::from_value::<crate::vm::WritableVolume>(writable_volume_json(
            "local",
            extra_path.to_str().unwrap(),
            serde_json::json!({}),
        ))
        .unwrap();
        let profile = profile_from_json(serde_json::json!({
            "writable_volumes": [
                serde_json::to_value(work).unwrap(),
                serde_json::to_value(extra).unwrap(),
            ]
        }));
        let mut pending_listing = poll_listing_driver_open();
        pending_listing.volumes.push(crate::volumes::VolumeEntry {
            path: work_path.to_string_lossy().into_owned(),
            drive: 1,
            installed: true,
            mount_state: crate::volumes::MOUNT_STATE_NOT_MOUNTED.to_string(),
            ..Default::default()
        });
        let mut attached_paths = Vec::new();
        assert!(!route_pending_volume_poll(
            &root,
            &profile,
            &pending_listing,
            |record| {
                attached_paths.push(record.path.clone());
                Ok(())
            }
        ));
        assert!(attached_paths.is_empty());

        pending_listing.volumes[0].mount_state = crate::volumes::MOUNT_STATE_MOUNTED.to_string();
        assert!(route_pending_volume_poll(
            &root,
            &profile,
            &pending_listing,
            |record| {
                attached_paths.push(record.path.clone());
                Ok(())
            }
        ));
        assert_eq!(attached_paths, vec![extra_path.to_string_lossy().into_owned()]);
    }

    /// Exercise the production command-phase router, including its real WINDOW_CLOSE decision.
    /// Each row combines the application's copy/export/delete/profile fault with uncertain
    /// cleanup. PutBackCopy is separate from its delete pass because each owns a distinct native
    /// mount, and either one must withhold the guest window when cleanup is unconfirmed.
    #[test]
    fn native_cleanup_uncertainty_dominates_every_volume_command_fault() {
        let cases = [
            (
                NativeVolumeFlow::QuickDrop,
                "quick-drop copy",
                "missing device token; ownership is uncertain",
                false,
            ),
            (
                NativeVolumeFlow::HandOver,
                "hand-over export",
                "state write failed; ownership is uncertain",
                false,
            ),
            (
                NativeVolumeFlow::PutBackDelete,
                "put-back delete",
                "exact-device detach failed; ownership is uncertain",
                false,
            ),
            (
                NativeVolumeFlow::PutBackCopy,
                "put-back copy",
                "copy detach failed; ownership is uncertain",
                false,
            ),
            // A failed profile write cannot erase the helper's retained exact identity.
            (
                NativeVolumeFlow::HandOver,
                "hand-over profile write",
                "exact-device detach failed; ownership is uncertain",
                true,
            ),
        ];
        for (flow, ordinary, cleanup, profile_write_fails) in cases {
            let mut quarantines = 0;
            let mut volume_window_close = 0;
            let result = run_native_volume_command_phase::<()>(
                flow,
                "test.sheepvm",
                "/vm/work.dsk",
                Err(ordinary.to_string()),
                Err(cleanup.to_string()),
                |_, _| {
                    quarantines += 1;
                    if profile_write_fails {
                        Err("profile write fault".to_string())
                    } else {
                        Ok(())
                    }
                },
                || {
                    volume_window_close += 1;
                    Ok(())
                },
            );
            let error = result.unwrap_err();
            assert!(error.contains(cleanup), "{error}");
            assert_eq!(quarantines, 1, "{ordinary}");
            assert_eq!(volume_window_close, 0, "{ordinary}");
            if profile_write_fails {
                assert!(
                    error.contains("retained native recovery identity"),
                    "{error}"
                );
            }
        }
    }

    #[test]
    fn application_command_phases_make_the_actual_clean_close_decisions() {
        for (flow, expected_closes) in [
            (NativeVolumeFlow::QuickDrop, 1),
            (NativeVolumeFlow::HandOver, 0),
            (NativeVolumeFlow::PutBackDelete, 0),
            (NativeVolumeFlow::PutBackCopy, 1),
        ] {
            let mut closes = 0;
            run_native_volume_command_phase(
                flow,
                "test.sheepvm",
                "/vm/work.dsk",
                Ok(()),
                Ok(()),
                |_, _| panic!("clean ownership must not quarantine"),
                || {
                    closes += 1;
                    Ok(())
                },
            )
            .unwrap();
            assert_eq!(closes, expected_closes, "{flow:?}");
        }
    }

    /// Ordinary operation errors are safe to distinguish only after native cleanup is confirmed.
    /// Quick Drop returns its disk immediately, Hand Over returns its unchanged disk, Put Back's
    /// delete pass stays between mounts, and Put Back Copy retains the handed-over window for retry.
    #[test]
    fn application_command_phases_make_the_actual_clean_ordinary_error_decisions() {
        for (flow, expected_closes) in [
            (NativeVolumeFlow::QuickDrop, 1),
            (NativeVolumeFlow::HandOver, 1),
            (NativeVolumeFlow::PutBackDelete, 0),
            (NativeVolumeFlow::PutBackCopy, 0),
        ] {
            let mut quarantines = 0;
            let mut closes = 0;
            let error = run_native_volume_command_phase::<()>(
                flow,
                "test.sheepvm",
                "/vm/work.dsk",
                Err(format!("{flow:?} ordinary operation fault")),
                Ok(()),
                |_, _| {
                    quarantines += 1;
                    Ok(())
                },
                || {
                    closes += 1;
                    Ok(())
                },
            )
            .unwrap_err();
            assert!(error.contains("ordinary operation fault"), "{error}");
            assert_eq!(quarantines, 0, "{flow:?}");
            assert_eq!(closes, expected_closes, "{flow:?}");
        }
    }

    /// Explicit reattach is the sole operation allowed to retire quarantine. The ordering here
    /// is the application contract: exact-device reconciliation, durable profile clear, attach.
    #[test]
    fn explicit_reattach_reconciles_exact_device_before_presenting_it() {
        use std::cell::RefCell;
        let events = RefCell::new(Vec::new());
        let mut record = serde_json::from_value::<crate::vm::WritableVolume>(writable_volume_json(
            "work-disk",
            "/vm/work.dsk",
            serde_json::json!({"host_ownership_uncertain": true}),
        ))
        .unwrap();
        record = prepare_explicit_volume_attach(
            "test.sheepvm",
            record,
            |_| {
                events.borrow_mut().push("exact-device-detach");
                Ok(true)
            },
            |_, saved| {
                assert!(!saved.host_ownership_uncertain);
                events.borrow_mut().push("profile-clear");
                Ok(())
            },
        )
        .unwrap();
        events.borrow_mut().push("volume-attach");
        assert!(!record.host_ownership_uncertain);
        assert_eq!(
            events.into_inner(),
            ["exact-device-detach", "profile-clear", "volume-attach"]
        );
    }

    #[test]
    fn retained_exact_device_withholds_the_volume_across_application_restart() {
        let root = std::env::temp_dir().join(format!(
            "silicon-sheep-app-restart-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        let vm_root = root.join("restart.sheepvm");
        let image = vm_root.join("work.dsk");
        let home = vm_root.join(".volume-hfs-home-restart");
        fs::create_dir_all(&home).unwrap();
        fs::write(&image, b"image").unwrap();
        fs::write(
            home.join("mount.json"),
            serde_json::to_vec(&serde_json::json!({
                "image": image,
                "device": "/dev/disk-test-exact",
                "mountpoint": home.join("volume")
            }))
            .unwrap(),
        )
        .unwrap();
        let record = serde_json::from_value::<crate::vm::WritableVolume>(writable_volume_json(
            "work-disk",
            image.to_str().unwrap(),
            serde_json::json!({}),
        ))
        .unwrap();
        let profile = eligible_profile_from_json(serde_json::json!({
            "id": "restart.sheepvm",
            "writable_volumes": [serde_json::to_value(&record).unwrap()]
        }));
        fs::write(
            root.join("vms.json"),
            serde_json::to_vec_pretty(&vec![profile]).unwrap(),
        )
        .unwrap();

        // Start a new test-process instance, point its acceptance library at the retained
        // on-disk profile, and let the real launch environment loader decide. This is a process
        // boundary: no record or predicate result from this parent can survive into the child.
        let status = std::process::Command::new(std::env::current_exe().unwrap())
            .args([
                "--ignored",
                "--exact",
                "main_tests::retained_exact_device_restart_child",
                "--nocapture",
            ])
            .env("NS_TEST_RESTART_LIBRARY", &root)
            .status()
            .unwrap();
        assert!(
            status.success(),
            "fresh application process rejected durable withholding"
        );
        fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    #[ignore = "spawned only by retained_exact_device_withholds_the_volume_across_application_restart"]
    fn retained_exact_device_restart_child() {
        let root = std::env::var_os("NS_TEST_RESTART_LIBRARY")
            .map(std::path::PathBuf::from)
            .expect("restart child requires isolated durable library");
        crate::vm::set_acceptance_vm_library(root.clone()).unwrap();
        let profile = crate::vm::get_profile("restart.sheepvm").unwrap();
        let mut env = HashMap::new();
        apply_writable_volumes_env("restart.sheepvm", &profile, &mut env);
        assert!(!env.contains_key("NS_M18_DISK_CLASSIC_IMAGE"), "{env:?}");
        assert_eq!(
            env.get("NS_M18_DISK_CLASSIC").map(String::as_str),
            Some("1")
        );
    }

    #[test]
    fn parse_last_json_line_skips_leading_progress_noise() {
        // The exact shape the Critical bug produced: install-hfs-tree.py's preflight
        // and per-file "copied N/M" progress lines ahead of the single JSON result
        // line. The old `serde_json::from_slice(&output.stdout)` over the whole
        // buffer failed on this fixture with "expected value at line 1 column 1";
        // the helper must instead find and parse just the JSON line.
        let stdout = "preflight: 3 directories, 68 files, 512000 data bytes, 4096 resource bytes\n\
                       # hmount\nvolume.hfs mounted\ncopied 1/68: readme.txt\n\
                       copied 68/68: last.bin\n\
                       {\"path\":\"/tmp/x.img\",\"volume\":\"Payload\",\"cached\":false,\"kind\":\"apm-hfs-data\"}\n";
        let parsed: super::StagedMedia = parse_last_json_line(stdout, "sheep stage").unwrap();
        assert_eq!(parsed.path, "/tmp/x.img");
        assert_eq!(parsed.volume, "Payload");
        assert!(!parsed.cached);
        assert_eq!(parsed.kind, "apm-hfs-data");
    }

    #[test]
    fn parse_last_json_line_tolerates_trailing_blank_lines() {
        let stdout =
            "{\"path\":\"/tmp/y.img\",\"volume\":\"Vol\",\"cached\":true,\"kind\":\"media\"}\n\n\n";
        let parsed: super::StagedMedia = parse_last_json_line(stdout, "sheep stage").unwrap();
        assert!(parsed.cached);
    }

    #[test]
    fn parse_last_json_line_errors_on_empty_output() {
        let result: Result<super::StagedMedia, String> =
            parse_last_json_line("\n  \n", "sheep stage");
        match result {
            Ok(_) => panic!("expected an error for empty output"),
            Err(message) => assert!(message.contains("produced no output")),
        }
    }

    #[test]
    fn media_rom_follows_boot_role_not_inserted_optical_media() {
        let mut profile = profile_from_json(serde_json::json!({
            "storage_topology": "native-separate-v1",
            "newworld_boot_role": "installer",
            "installer_media": "/source/install.iso",
            "system_disk": "/managed/system.dsk",
            "runtime_optical_media": "/other/data.iso"
        }));
        assert_eq!(
            super::media_rom_source(&profile).unwrap(),
            "/source/install.iso"
        );
        for role in ["target-pending", "target-failed", "installed"] {
            profile.newworld_boot_role = Some(role.to_string());
            assert_eq!(
                super::media_rom_source(&profile).unwrap(),
                "/managed/system.dsk"
            );
        }
        profile.system_disk = None;
        assert!(super::media_rom_source(&profile).is_err());
        profile.newworld_boot_role = Some("unknown".to_string());
        assert!(super::media_rom_source(&profile).is_err());
    }

    #[test]
    fn rom_override_precedence_is_explicit_and_never_uses_historical_rom_path() {
        let mut profile = profile_from_json(serde_json::json!({"rom_path": "/old/global.rom"}));
        assert_eq!(super::explicit_rom_override(&profile, None).unwrap(), None);
        profile.rom_override = Some("/chosen.rom".into());
        assert_eq!(super::explicit_rom_override(&profile, None).unwrap(), Some("/chosen.rom"));
        let vars = HashMap::from([("NS_SHEEP_ROM_NEWWORLD_922".into(), "/caller.rom".into())]);
        assert_eq!(super::explicit_rom_override(&profile, Some(&vars)).unwrap(), Some("/caller.rom"));
        let mut mixed = vars.clone();
        mixed.insert("NS_SHEEP_ROM_NEWWORLD".into(), "/other.rom".into());
        assert!(super::explicit_rom_override(&profile, Some(&mixed)).is_err());
        // The original caller input is unchanged; Restart retains it rather than generated selection.
        assert_eq!(vars.len(), 1);
    }

    #[test]
    fn legacy_rom_source_is_selected_disk_not_inserted_cd() {
        let profile = profile_from_json(serde_json::json!({
            "disk_paths": ["/combined.dsk"], "active_boot_partition": 7,
            "runtime_optical_media": "/other.iso"
        }));
        assert_eq!(super::media_rom_source(&profile).unwrap(), "/combined.dsk");
    }

    #[test]
    fn create_vm_import_uses_readable_original_and_publishes_writable_copy() {
        crate::manifest_store::test_run_isolated_fork_control(
            "main_tests::create_vm_import_uses_readable_original_and_publishes_writable_copy_isolated_worker",
        );
    }

    #[test]
    #[ignore = "isolated creation with process-wide launcher environment"]
    fn create_vm_import_uses_readable_original_and_publishes_writable_copy_isolated_worker() {
        let root = std::env::temp_dir().join(format!("ss-create-import-{}", std::process::id()));
        fs::create_dir(&root).unwrap();
        let library = root.join("library");
        fs::create_dir(&library).unwrap();
        let tools = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("../../SheepShaver/tools");
        let real_sheep = tools.join("sheep");
        let source = root.join("Installed Mac Ω with spaces.dsk");
        let bare = root.join("fixture.hfs");
        let mut bytes = vec![0u8; 24 * 512];
        bytes[..2].copy_from_slice(&0x4c4bu16.to_be_bytes());
        bytes[1024..1026].copy_from_slice(b"BD");
        bytes[1024 + 0x24] = 7;
        bytes[1024 + 0x25..1024 + 0x2c].copy_from_slice(b"Fixture");
        bytes[1024 + 0x5c..1024 + 0x60].copy_from_slice(&2u32.to_be_bytes());
        fs::write(&bare, bytes).unwrap();
        let wrapped = std::process::Command::new(&real_sheep)
            .args(["media", "wrap"]).arg(&bare).arg("--output").arg(&source)
            .arg("--writable").output().unwrap();
        assert!(wrapped.status.success(), "{}", String::from_utf8_lossy(&wrapped.stderr));
        fs::set_permissions(&source, fs::Permissions::from_mode(0o444)).unwrap();
        let original = fs::read(&source).unwrap();
        let rom = root.join("fixture.rom");
        fs::write(&rom, b"synthetic ROM identity fixture, never executed").unwrap();
        fs::write(root.join("rom.json"), serde_json::to_vec(&serde_json::json!({
            "path": rom, "family": "v02.28", "asset": "rom-newworld-922",
            "sha256": "synthetic-test", "md5": "synthetic-test", "source_path": source,
            "source_size": original.len(), "source_mtime_ns": 1, "filesystem": "hfs",
            "catalog_path": "ROM", "partition_index": 6,
            "partition_offset_bytes": 512, "partition_size_bytes": 512
        })).unwrap()).unwrap();
        // Stub only ROM identity and host asset/build readiness. Storage inspection,
        // CLI argument parsing, Tauri creation and copy publication remain production code.
        let script = format!(r#"#!{python}
import importlib.machinery, importlib.util, json, os, pathlib, sys
from unittest import mock
root = pathlib.Path(__file__).parent
tools = pathlib.Path({tools})
sys.path.insert(0, str(tools))
with (root / 'calls.jsonl').open('a') as log:
    log.write(json.dumps(sys.argv[1:]) + '\n')
if sys.argv[1] == 'rom-from-media':
    print((root / 'rom.json').read_text())
    sys.exit(0)
spec = importlib.util.spec_from_loader('import_cli', importlib.machinery.SourceFileLoader('import_cli', str(tools / 'sheep')))
cli = importlib.util.module_from_spec(spec)
spec.loader.exec_module(cli)
if sys.argv[1] == 'preflight':
    assert os.environ.get('NS_SHEEP_ROM_NEWWORLD_922') == json.loads((root / 'rom.json').read_text())['path']
    with mock.patch.object(cli, 'preflight_boot', return_value=None if (root / 'refuse').exists() else object()):
        sys.exit(cli.main(sys.argv[1:]))
sys.exit(cli.main(sys.argv[1:]))
"#, python = crate::python_runtime::interpreter().display(),
            tools = serde_json::to_string(&tools).unwrap());
        let sheep = root.join("sheep");
        fs::write(&sheep, &script).unwrap();
        fs::set_permissions(&sheep, fs::Permissions::from_mode(0o755)).unwrap();
        let engine = root.join("SheepShaver");
        crate::vm::write_test_script(&engine, "#!/bin/sh\nexit 99\n");
        std::env::set_var("NS_SHEEP_CLI", &sheep);
        std::env::set_var("NS_SLOT_BINARY", &engine);
        crate::vm::test_with_library_root(&library, || {
            let plan = super::preflight_newworld_system_disk_sync(&source.to_string_lossy(), None).unwrap();
            assert!(plan.can_complete_safely);
            let request = || serde_json::from_value::<crate::vm::CreateVmRequest>(serde_json::json!({
                "name": "Imported Mac", "romPath": "", "ramMb": 256, "osTarget": "macos922",
                "machineTarget": "newworld", "diskMode": "existing", "diskSizeGb": 0,
                "diskPath": "", "cdPath": "", "screen": "win/800/600",
                "targetDiskMode": "existing", "targetDiskPath": source,
                "confirmedFullCopy": true, "nativeNvram": false
            })).unwrap();
            fs::write(root.join("refuse"), b"refuse before creation").unwrap();
            assert!(super::create_vm_impl(request()).is_err());
            assert!(crate::vm::list_profiles().is_empty());
            assert_eq!(fs::read_dir(&library).unwrap().count(), 0, "refused preflight must not allocate a bundle or manifest");
            fs::remove_file(root.join("refuse")).unwrap();
            let profile = super::create_vm_impl(request()).expect("actual Tauri create orchestration must accept the read-only original");
            let managed = std::path::PathBuf::from(profile.system_disk.as_ref().unwrap());
            assert_ne!(managed, source);
            assert_eq!(fs::read(&managed).unwrap(), original);
            assert_eq!(fs::read(&source).unwrap(), original);
            assert_eq!(fs::metadata(&source).unwrap().permissions().mode() & 0o777, 0o444);
            std::fs::OpenOptions::new().read(true).write(true).open(&managed).unwrap();
            assert_eq!(crate::vm::list_profiles().len(), 1);
            assert!(!managed.parent().unwrap().join(".system.dsk.importing").exists());
            let calls: Vec<Vec<String>> = fs::read_to_string(root.join("calls.jsonl")).unwrap()
                .lines().map(|line| serde_json::from_str(line).unwrap()).collect();
            let preflights: Vec<_> = calls.iter().filter(|args| args[0] == "preflight").collect();
            assert_eq!(preflights.len(), 3, "selection, refused creation, successful creation");
            for args in preflights {
                assert!(args.windows(2).any(|pair| pair == ["--import-source", source.to_str().unwrap()]));
                assert!(!args.iter().any(|arg| ["boot", "--system", "--target", "--exchange"].contains(&arg.as_str())));
            }
        });
        fs::remove_dir_all(&root).unwrap();
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn system_import_preflight_preserves_source_role_and_rom_environment() {
        let source = "/readonly/Installed Mac Ω with spaces.dsk";
        let vars = HashMap::from([
            ("NS_SHEEP_ROM_NEWWORLD_922".into(), "/admitted.rom".into()),
        ]);
        let command = super::build_system_import_preflight_command(
            "/sheep", "/owned-engine", source, &vars,
        ).unwrap();
        let args: Vec<_> = command.get_args().map(|arg| arg.to_string_lossy().into_owned()).collect();
        assert_eq!(args, ["preflight", "--profile", "newworld-native-product-v0228", "--import-source", source]);
        let env: HashMap<_, _> = command.get_envs().filter_map(|(key, value)| {
            value.map(|value| (key.to_string_lossy().into_owned(), value.to_string_lossy().into_owned()))
        }).collect();
        assert_eq!(env.get("NS_SLOT_BINARY").map(String::as_str), Some("/owned-engine"));
        assert_eq!(env.get("NS_SHEEP_ROM_NEWWORLD_922").map(String::as_str), Some("/admitted.rom"));
    }

    #[test]
    fn media_rom_command_uses_matching_profile_and_preflight_environment() {
        let vars = std::collections::HashMap::from([(
            "NS_SHEEP_ROM_NEWWORLD_922".to_string(),
            "/cache with spaces/rom.rom".to_string(),
        )]);
        let command = super::build_native_newworld_command(
            "preflight",
            "/tools/sheep",
            "/tools/SheepShaver",
            Some("/install.iso"),
            None,
            None,
            None,
            None,
            Some(&vars),
        )
        .unwrap();
        let args: Vec<_> = command
            .get_args()
            .map(|a| a.to_string_lossy().into_owned())
            .collect();
        assert_eq!(
            &args[..3],
            &["preflight", "--profile", "newworld-native-product-v0228"]
        );
        assert!(command
            .get_envs()
            .any(|(key, value)| key == "NS_SHEEP_ROM_NEWWORLD_922"
                && value == Some(std::ffi::OsStr::new("/cache with spaces/rom.rom"))));
    }

    #[test]
    fn hosted_startup_sound_is_stopped_and_reaped_with_its_vm_owner() {
        let child = std::process::Command::new("/bin/sleep")
            .arg("30")
            .spawn()
            .unwrap();
        let pid = child.id();
        let mut sound = HostStartupSound { child: Some(child) };
        sound.stop();
        assert!(sound.child.is_none());
        #[cfg(unix)]
        assert_eq!(unsafe { libc::kill(pid as libc::pid_t, 0) }, -1);
    }

    #[test]
    fn supported_rom_contract_is_independent_of_storage_topology() {
        for (key, family) in [("NS_SHEEP_ROM_NEWWORLD_921", "v0224"),
                              ("NS_SHEEP_ROM_NEWWORLD", "v0227"),
                              ("NS_SHEEP_ROM_NEWWORLD_922", "v0228")] {
            let vars = HashMap::from([(key.to_string(), "/chosen ROM.rom".to_string())]);
            let native = build_native_newworld_command("preflight", "/sheep", "/emu", Some("/disc.iso"), None, None, None, None, Some(&vars)).unwrap();
            let legacy = build_newworld_preflight_command("/sheep", "/emu", "/disc.iso", Some(&vars)).unwrap();
            let persistent = build_newworld_persistent_boot_command("/sheep", "/emu", "/disk.dsk", None, 7, Path::new("/vm"), Some(&vars)).unwrap();
            for (command, prefix) in [(&native, "newworld-native-product-"), (&legacy, "newworld-legacy-product-"), (&persistent, "newworld-legacy-product-")] {
                let args: Vec<_> = command.get_args().map(|x| x.to_string_lossy().into_owned()).collect();
                assert_eq!(args[2], format!("{}{}", prefix, family));
                assert!(command.get_envs().any(|(k,v)| k == key && v == Some(std::ffi::OsStr::new("/chosen ROM.rom"))));
            }
        }
    }

    #[test]
    fn a_second_launch_is_refused_for_the_vm_that_is_already_supervised() {
        // The library never offers Start for a running VM, so this guard is the
        // only thing standing between a double-invoke and a second emulator
        // holding the same disk. It had no test of any kind (#570).
        let mut running: HashMap<String, ()> = HashMap::new();
        running.insert("my-mac-bfc793c8.sheepvm".to_string(), ());

        assert_eq!(
            duplicate_launch_rejection(&running, "my-mac-bfc793c8.sheepvm"),
            Some("'my-mac-bfc793c8.sheepvm' is already running".to_string()),
        );
        // A different VM must still start while the first one runs -- refusing
        // by anything coarser than the exact id would break two-VM operation,
        // which the Console explicitly supports.
        assert_eq!(
            duplicate_launch_rejection(&running, "my-mac-other.sheepvm"),
            None
        );
        // Substring or prefix matching would reject these too.
        assert_eq!(duplicate_launch_rejection(&running, "my-mac"), None);
        assert_eq!(
            duplicate_launch_rejection(&running, "my-mac-bfc793c8.sheepvm.backup"),
            None,
        );
        assert_eq!(
            duplicate_launch_rejection(&HashMap::<String, ()>::new(), "anything"),
            None
        );
    }

    #[test]
    fn ati_product_choice_owns_the_complete_optional_topology_and_legacy_ps_migration() {
        let mut vars = HashMap::from([
            ("NS_JIT_VERIFY".to_string(), "1".to_string()),
            ("NS_M18_DEV_ATI".to_string(), "stale".to_string()),
            ("NS_M18_ATI_APERTURES".to_string(), "stale".to_string()),
            ("NS_M18_ATI_AGP_TOPOLOGY".to_string(), "stale".to_string()),
            ("NS_M18_ATI_PM4_TRACE".to_string(), "stale".to_string()),
            ("NS_M18_ATI_PM4_2D".to_string(), "stale".to_string()),
            (super::RAGE128PS_NDRV_ENV.to_string(), "stale".to_string()),
            (
                super::RAGE128PS_LOWER_UPLOAD_ENV.to_string(),
                "stale".to_string(),
            ),
            (
                super::RAGE128PS_LARGE_UPLOAD_ENV.to_string(),
                "stale".to_string(),
            ),
            (
                super::RAGE128PS_GEOM_STAGES_ENV.to_string(),
                "stale".to_string(),
            ),
            (
                super::RAGE128PS_IDENTITY_ENV.to_string(),
                "stale".to_string(),
            ),
            (super::R100_IDENTITY_ENV.to_string(), "stale".to_string()),
        ]);

        apply_newworld_graphics_env(crate::vm::GraphicsAdapter::Default, false, &mut vars).unwrap();
        assert_eq!(vars.get("NS_JIT_VERIFY").map(String::as_str), Some("1"));
        assert!(!vars.contains_key(super::ATI_PM4_TRACE_ENV));
        for key in super::ATI_GRAPHICS_ENV {
            assert_eq!(vars.get(*key).map(String::as_str), Some("0"));
        }
        assert_eq!(
            vars.get(super::RAGE128PS_IDENTITY_ENV).map(String::as_str),
            Some("0")
        );
        assert_eq!(
            vars.get(super::RAGE128PS_FINDER_HOSTDATA_ENV)
                .map(String::as_str),
            Some("0")
        );
        assert_eq!(
            vars.get(super::R100_IDENTITY_ENV).map(String::as_str),
            Some("0")
        );

        apply_newworld_graphics_env(crate::vm::GraphicsAdapter::Rage128, false, &mut vars).unwrap();
        assert!(!vars.contains_key(super::ATI_PM4_TRACE_ENV));
        for key in super::ATI_GRAPHICS_ENV {
            assert_eq!(vars.get(*key).map(String::as_str), Some("1"));
        }
        assert_eq!(
            vars.get(super::RAGE128PS_IDENTITY_ENV).map(String::as_str),
            Some("1")
        );
        assert_eq!(
            vars.get(super::RAGE128PS_FINDER_HOSTDATA_ENV)
                .map(String::as_str),
            Some("1")
        );
        // `ati_graphics=true` predates adapter names and still maps to exact Ps. Upload behavior
        // belongs to that machine identity now; stale experiment flags must not redefine it.
        assert!(!vars.contains_key(super::RAGE128PS_LOWER_UPLOAD_ENV));
        assert!(!vars.contains_key(super::RAGE128PS_LARGE_UPLOAD_ENV));
        assert!(!vars.contains_key(super::RAGE128PS_NDRV_ENV));
        assert!(!vars.contains_key(super::RAGE128PS_GEOM_STAGES_ENV));
        assert_eq!(
            vars.get(super::R100_IDENTITY_ENV).map(String::as_str),
            Some("0")
        );
        assert_eq!(vars.get("NS_JIT_VERIFY").map(String::as_str), Some("1"));

        let ndrv = std::env::current_exe().unwrap();
        vars.insert(super::R100_NDRV_ENV.to_string(), ndrv.display().to_string());
        apply_newworld_graphics_env(crate::vm::GraphicsAdapter::R100, false, &mut vars).unwrap();
        assert!(!vars.contains_key(super::ATI_PM4_TRACE_ENV));
        for key in super::ATI_GRAPHICS_ENV {
            assert_eq!(vars.get(*key).map(String::as_str), Some("1"));
        }
        assert_eq!(
            vars.get(super::R100_IDENTITY_ENV).map(String::as_str),
            Some("1")
        );
        assert_eq!(
            vars.get(super::RAGE128PS_IDENTITY_ENV).map(String::as_str),
            Some("0")
        );
        assert_eq!(
            vars.get(super::RAGE128PS_FINDER_HOSTDATA_ENV)
                .map(String::as_str),
            Some("0")
        );
        assert!(!vars.contains_key(super::RAGE128PS_LOWER_UPLOAD_ENV));
        assert!(!vars.contains_key(super::RAGE128PS_LARGE_UPLOAD_ENV));
        assert!(!vars.contains_key(super::RAGE128PS_NDRV_ENV));
        assert!(!vars.contains_key(super::RAGE128PS_GEOM_STAGES_ENV));
        assert_eq!(
            vars.get(super::R100_NDRV_ENV).map(String::as_str),
            Some(ndrv.to_string_lossy().as_ref())
        );

        vars.remove(super::R100_NDRV_ENV);
        let error =
            apply_newworld_graphics_env(crate::vm::GraphicsAdapter::R100, false, &mut vars).unwrap_err();
        assert!(error.contains("ATY,Rage6ag"));
    }

    #[test]
    fn host_3d_product_choice_defaults_to_auto_and_owns_the_cpu_override() {
        let key = super::RAGE128PS_HOST_3D_BACKEND_ENV;
        let defer_key = super::RAGE128PS_HOST_3D_DEFER_ENV;
        let mut vars = HashMap::from([
            (key.to_string(), "metal".to_string()),
            (defer_key.to_string(), "0".to_string()),
        ]);

        apply_host_3d_backend_env(true, None, &mut vars).unwrap();
        assert!(
            !vars.contains_key(key),
            "Automatic is represented by emulator defaulting"
        );
        assert!(
            !vars.contains_key(defer_key),
            "Automatic owns the graduated queue default"
        );

        apply_host_3d_backend_env(true, Some("cpu"), &mut vars).unwrap();
        assert_eq!(vars.get(key).map(String::as_str), Some("cpu"));

        apply_host_3d_backend_env(false, Some("cpu"), &mut vars).unwrap();
        assert!(
            !vars.contains_key(key),
            "non-Ps adapters cannot inherit the renderer override"
        );

        assert!(apply_host_3d_backend_env(true, Some("opengl"), &mut vars).is_err());
    }

    #[test]
    fn graphics_route_report_preserves_policy_and_liveness_evidence() {
        use crate::bug_report::graphics_route_report;
        let log = concat!(
            "noise\n",
            "CONFIG-FP: gates=x timescale=1 host3d=auto/metal/metal\n",
            "[ATI-HOST-3D] requested=auto platform=metal resolved=metal; fallback\n",
            "[ATI-PRIM-SINK] host={requested:auto,resolved:metal,handled:7}\n",
        );
        let report = graphics_route_report(log);
        assert!(report.contains("host3d=auto/metal/metal"));
        assert!(report.contains("requested=auto platform=metal resolved=metal"));
        assert!(report.contains("handled:7"));
        assert!(!report.contains("UNMEASURED"));
        assert!(graphics_route_report("old log\n")
            .contains("UNMEASURED: last_run.log has no CONFIG-FP"));
    }

    #[test]
    fn auto_confirm_repair_emits_explicit_override_for_manifest_choices() {
        // Unset (every pre-existing Mac) leaves the key absent so the emulator's own
        // `autorepair` pref / default decides.
        let mut vars = HashMap::new();
        apply_auto_confirm_repair_env(None, &mut vars);
        assert!(vars.is_empty());

        // Explicit Some(true) pushes NS_AUTO_CONFIRM_REPAIR=1 even on a fresh map so an
        // inherited `autorepair false` pref line cannot silently override manifest intent.
        apply_auto_confirm_repair_env(Some(true), &mut vars);
        assert_eq!(
            vars.get("NS_AUTO_CONFIRM_REPAIR").map(String::as_str),
            Some("1")
        );

        // Explicit Some(false) pushes NS_AUTO_CONFIRM_REPAIR=0.
        apply_auto_confirm_repair_env(Some(false), &mut vars);
        assert_eq!(
            vars.get("NS_AUTO_CONFIRM_REPAIR").map(String::as_str),
            Some("0")
        );

        // Switching back to Some(true) overwrites an earlier 0 value with 1.
        apply_auto_confirm_repair_env(Some(true), &mut vars);
        assert_eq!(
            vars.get("NS_AUTO_CONFIRM_REPAIR").map(String::as_str),
            Some("1")
        );
    }

    #[test]
    fn update_vm_setting_acquires_storage_lock_for_host_3d_and_auto_confirm_repair() {
        crate::manifest_store::test_run_isolated_fork_control(
            "main_tests::update_vm_setting_acquires_storage_lock_for_host_3d_and_auto_confirm_repair_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn update_vm_setting_acquires_storage_lock_for_host_3d_and_auto_confirm_repair_isolated_worker() {
        let root = std::env::temp_dir().join(format!(
            "ns-update-setting-custody-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        let id = "custody.sheepvm";
        let bundle = root.join(id);
        fs::create_dir_all(&bundle).unwrap();
        crate::vm::set_acceptance_vm_library(root.clone()).unwrap();
        let profile = profile_from_json(serde_json::json!({
            "id": id,
            "name": "Custody",
            "machine_target": "newworld",
            "ati_graphics": true,
        }));
        fs::write(
            root.join("vms.json"),
            serde_json::to_vec(&vec![profile]).unwrap(),
        )
        .unwrap();

        let state = AppState {
            running: Mutex::new(HashMap::new()),
            inspector: Arc::new(Mutex::new(HashMap::new())),
            next_run_id: Arc::new(AtomicU64::new(1)),
            su_offer_deferred: Mutex::new(HashSet::new()),
            writable_converged: Mutex::new(HashMap::new()),
            writable_converging: Arc::new(Mutex::new(HashSet::new())),
            last_focused_sdl3_vm_id: Arc::new(Mutex::new(None)),
            sleeping_vm_ids: Arc::new(Mutex::new(HashSet::new())),
            host_sleep_paused_vm_ids: Arc::new(Mutex::new(HashSet::new())),
            guest_settings_state: Arc::new(Mutex::new(crate::guest_settings::HostGuestSettingsState::default())),
            snapshot_ops_in_flight: Mutex::new(HashSet::new()),
            launches_in_flight: Mutex::new(HashSet::new()),
            stopped_ops_in_flight: Mutex::new(HashSet::new()),
            pending_app_quit: std::sync::atomic::AtomicBool::new(false),
            library_ready: std::sync::atomic::AtomicBool::new(false),
            app_quitting: std::sync::atomic::AtomicBool::new(false),
        };

        // External storage lock (e.g. running emulator or concurrent transition) rejects both
        // manifest-backed settings before mutating vms.json.
        let held = crate::vm::lock_storage(id).unwrap();
        assert!(update_vm_setting_for_state(id, "host_3d_backend", "cpu", &state).is_err());
        assert!(update_vm_setting_for_state(id, "auto_confirm_repair", "false", &state).is_err());
        let after_busy = crate::vm::get_profile(id).unwrap();
        assert_eq!(after_busy.host_3d_backend, None);
        assert_eq!(after_busy.auto_confirm_repair, None);
        drop(held);

        // Once released, stopped updates succeed.
        update_vm_setting_for_state(id, "host_3d_backend", "cpu", &state).unwrap();
        update_vm_setting_for_state(id, "auto_confirm_repair", "false", &state).unwrap();
        let after_update = crate::vm::get_profile(id).unwrap();
        assert_eq!(after_update.host_3d_backend.as_deref(), Some("cpu"));
        assert_eq!(after_update.auto_confirm_repair, Some(false));
        update_vm_setting_for_state(id, "auto_confirm_repair", "true", &state).unwrap();
        assert_eq!(crate::vm::get_profile(id).unwrap().auto_confirm_repair, Some(true));

        // Running VM map + StorageLock custody also rejects both updates.
        let child = std::process::Command::new("/bin/sh")
            .args(["-c", "exit 0"])
            .spawn()
            .unwrap();
        let lease = crate::vm::lock_storage(id).unwrap();
        state.running.lock().unwrap().insert(
            id.to_string(),
            RunningVm {
                child,
                startup_sound: None,
                console_transport: crate::vm::ConsoleTransport::Sdl3,
                launched_at_ms: 0,
                run_id: Arc::new(AtomicU64::new(1)),
                rpc: None,
                rpc_borrowed: false,
                managed_by_sheep: false,
                rom_selection: None,
                _companion: None,
                unclassic_disk_attached: false,
                guest_services: None,
                _storage_lock: lease,
                env_vars: None,
                resolved_machine_type: None,
                guest_vm_runtime_status: Arc::new(Mutex::new(GuestVmRuntimeStatus::default())),
                launch_queue: Arc::new(Mutex::new(LaunchQueueState::default())),
                shutdown_watch: Arc::new(Mutex::new(crate::shutdown_watch::ShutdownWatch::default())),
                thumbnail_stop: ThumbnailStopSignal::new(),
                reader_thread: None,
                event_thread: None,
                thumbnail_thread: None,
                printer_watcher: None,
                pending_restore_swap_guard: None,
            },
        );
        assert!(update_vm_setting_for_state(id, "host_3d_backend", "auto", &state)
            .unwrap_err()
            .contains("Shut down this Mac"));
        assert!(update_vm_setting_for_state(id, "auto_confirm_repair", "false", &state)
            .unwrap_err()
            .contains("Shut down this Mac"));
        let still_unchanged = crate::vm::get_profile(id).unwrap();
        assert_eq!(still_unchanged.host_3d_backend.as_deref(), Some("cpu"));
        assert_eq!(still_unchanged.auto_confirm_repair, Some(true));

        // Machine type can be updated while running without mutating the running identity,
        // and any caller-supplied NS_MACHINE_FORM_FACTOR override is scrubbed before launch.
        let mut scrubbed = HashMap::from([(
            "NS_MACHINE_FORM_FACTOR".to_string(),
            "laptop".to_string(),
        )]);
        crate::machine_type::scrub_env(&mut scrubbed);
        assert!(scrubbed.is_empty());
        update_vm_setting_for_state(id, "machine_type", "laptop", &state).unwrap();
        assert_eq!(crate::vm::get_profile(id).unwrap().machine_type.as_deref(), Some("laptop"));
        {
            let mut rv_map = state.running.lock().unwrap();
            let rv = rv_map.get_mut(id).unwrap();
            rv.resolved_machine_type = Some("desktop".to_string());
        }
        update_vm_setting_for_state(id, "machine_type", "auto", &state).unwrap();
        assert_eq!(crate::vm::get_profile(id).unwrap().machine_type.as_deref(), Some("auto"));
        assert_eq!(
            state.running.lock().unwrap().get(id).unwrap().resolved_machine_type.as_deref(),
            Some("desktop")
        );

        let mut rv = state.running.lock().unwrap().remove(id).unwrap();
        let _ = rv.child.wait();
        drop(rv);
        let _ = fs::remove_dir_all(&root);
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn rage128_can_follow_but_r100_stays_fixed() {
        assert!(
            validate_display_setting_combination("ati_graphics", "true", false, Some("true"),)
                .is_ok()
        );
        assert!(
            validate_display_setting_combination("dynamic_resize", "true", true, None,).is_err()
        );
        assert!(
            validate_display_setting_combination("ati_graphics", "true", false, Some("false"),)
                .is_ok()
        );
        assert!(
            validate_display_setting_combination("dynamic_resize", "true", false, None,).is_ok()
        );
    }

    #[test]
    fn sheepssl_setting_stores_three_choices_and_automatic_is_no_key() {
        for value in ["auto", "on", "off"] {
            assert!(super::validate_vm_setting_value("sheepssl", value).is_ok(), "{value}");
        }
        for value in ["", "true", "false", "ON", "on\nnonet true", "off extra", "default"] {
            assert!(super::validate_vm_setting_value("sheepssl", value).is_err(), "{value:?}");
        }
        let mut prefs = crate::prefs::PrefsFile::parse(
            "ether slirp\nethernet_adapter host-call\nnoclipboard true\nsheepssl on\nsheepssl off\n",
        );
        for (value, stored) in [("on", Some("on")), ("auto", None), ("off", Some("off")), ("auto", None), ("on", Some("on"))] {
            apply_vm_setting_policy(&mut prefs, "newworld", "sheepssl", value);
            let saved = crate::prefs::PrefsFile::parse(&prefs.serialize());
            assert_eq!(saved.get_all("sheepssl"), stored.into_iter().collect::<Vec<_>>(), "{value}");
            assert!(!prefs.serialize().contains("sheepssl auto"));
            assert_eq!(saved.get("noclipboard"), Some("true"));
            assert_eq!(saved.get("ether"), Some("slirp"));
            assert_eq!(saved.get("ethernet_adapter"), Some("host-call"));
        }
    }

    #[test]
    fn sheepssl_simplify_setting_is_its_own_tri_state_and_needs_nat_and_a_simplifier_engine() {
        // #47: stored like `sheepssl` (Automatic = no key) and independent of it.
        for value in ["auto", "on", "off"] {
            assert!(super::validate_vm_setting_value("sheepssl_simplify", value).is_ok(), "{value}");
        }
        for value in ["", "true", "false", "ON", "on\nnonet true", "simplified"] {
            assert!(super::validate_vm_setting_value("sheepssl_simplify", value).is_err(), "{value:?}");
        }
        let mut prefs = crate::prefs::PrefsFile::parse("ether slirp\nsheepssl off\nsheepssl_simplify on\n");
        for (value, stored) in [("off", Some("off")), ("auto", None), ("on", Some("on"))] {
            apply_vm_setting_policy(&mut prefs, "newworld", "sheepssl_simplify", value);
            let saved = crate::prefs::PrefsFile::parse(&prefs.serialize());
            assert_eq!(saved.get_all("sheepssl_simplify"), stored.into_iter().collect::<Vec<_>>(), "{value}");
            assert_eq!(saved.get_all("sheepssl"), vec!["off"], "the SheepSSL choice is untouched");
        }
        let check = |text: &str, value: &str, built: bool| {
            super::check_sheepssl_simplify_enable(value, &crate::prefs::PrefsFile::parse(text), || built)
        };
        assert!(check("ether slirp\n", "on", true).is_ok());
        // A saved SheepSSL Off does not block it: the choice waits for SheepSSL to return.
        assert!(check("ether slirp\nsheepssl off\n", "on", true).is_ok());
        for text in ["ether vde\n", "", "ether slirp\nnonet true\n"] {
            assert_eq!(check(text, "on", true), Err(super::SHEEPSSL_NEEDS_NAT.into()), "{text:?}");
            assert!(check(text, "off", false).is_ok(), "{text:?}");
            assert!(check(text, "auto", false).is_ok(), "{text:?}");
        }
        assert_eq!(check("ether slirp\n", "on", false), Err(super::SHEEPSSL_SIMPLIFY_NOT_BUILT.into()));
        assert_eq!(super::SHEEPSSL_SIMPLIFY_ENV, "NS_SHEEPSSL_SIMPLIFY");
    }

    #[test]
    fn sheepssl_explicit_on_needs_internet_nat_and_a_sheepssl_engine() {
        let check = |text: &str, value: &str, built: bool| {
            super::check_sheepssl_enable(value, &crate::prefs::PrefsFile::parse(text), || built)
        };
        assert!(check("ether slirp\n", "on", true).is_ok());
        for adapter in ["gmac", "host-call"] {
            assert!(check(&format!("ether slirp\nethernet_adapter {adapter}\n"), "on", true).is_ok());
        }
        // None (explicit empty), VDE, absent networking, and networking disabled with `nonet`.
        for text in ["ether \n", "ether vde\n", "ether vde:/tmp/switch\n", "", "ether slirp\nnonet true\n"] {
            assert_eq!(check(text, "on", true), Err(super::SHEEPSSL_NEEDS_NAT.into()), "{text:?}");
            // Off (the e2e pin) and Automatic stay possible, so a saved On is never stranded.
            assert!(check(text, "off", false).is_ok(), "{text:?}");
            assert!(check(text, "auto", false).is_ok(), "{text:?}");
        }
        assert_eq!(check("ether slirp\n", "on", false), Err(super::SHEEPSSL_NOT_BUILT.into()));
        // The engine is only scanned when the answer matters.
        let probed = std::cell::Cell::new(false);
        let pf = crate::prefs::PrefsFile::parse("ether vde\n");
        assert!(super::check_sheepssl_enable("off", &pf, || { probed.set(true); true }).is_ok());
        assert!(super::check_sheepssl_enable("on", &pf, || { probed.set(true); true }).is_err());
        assert!(!probed.get());
    }

    #[test]
    fn leaving_internet_nat_keeps_a_saved_sheepssl_and_the_adapter() {
        for choice in ["on", "off"] {
            let mut prefs = crate::prefs::PrefsFile::parse(&format!(
                "ether slirp\nethernet_adapter host-call\nfastappletalk true\nsheepssl {choice}\n"
            ));
            for ether in ["vde", "", "vde:/tmp/switch", "slirp"] {
                apply_vm_setting_policy(&mut prefs, "newworld", "ether", ether);
                prefs = crate::prefs::PrefsFile::parse(&prefs.serialize());
                assert_eq!(prefs.get("sheepssl"), Some(choice), "ether {ether:?}");
                assert_eq!(prefs.get("ethernet_adapter"), Some("host-call"), "ether {ether:?}");
                assert_eq!(super::sheepssl_network_allowed(&prefs), ether == "slirp", "ether {ether:?}");
            }
        }
    }

    #[test]
    fn ethernet_adapter_roundtrip_preserves_the_connection() {
        let sheep = std::path::Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("../../SheepShaver/tools/sheep");
        let mut prefs = crate::prefs::PrefsFile::parse("ether vde:/private/switch\nfastappletalk false\n");
        let mut vars = std::collections::HashMap::new();
        super::apply_ethernet_adapter(prefs.get("ethernet_adapter"), true, &sheep, &mut vars).unwrap();
        assert!(vars.is_empty());
        apply_vm_setting_policy(&mut prefs, "newworld", "ethernet_adapter", "host-call");
        super::apply_ethernet_adapter(prefs.get("ethernet_adapter"), true, &sheep, &mut vars).unwrap();
        assert_eq!(vars["NS_2853_ETHER_NDRV"], "1");
        assert_eq!(vars["NS_2853_GUEST_IMPORTS"], "1");
        assert!(std::path::Path::new(&vars["NS_2853_PCI_PEF"]).is_file());
        apply_vm_setting_policy(&mut prefs, "newworld", "ethernet_adapter", "gmac");
        super::apply_ethernet_adapter(prefs.get("ethernet_adapter"), true, &sheep, &mut vars).unwrap();
        assert!(vars.is_empty());
        assert_eq!(prefs.get("ether"), Some("vde:/private/switch"));
        assert_eq!(prefs.get("fastappletalk"), Some("false"));
    }

    #[test]
    fn ethernet_adapter_admission_checks_profile_and_resolved_rom() {
        let mut profile = profile_from_json(serde_json::json!({"storage_topology":"native-separate-v1"}));
        assert!(super::host_call_supported(&profile, Some("v02.28"), true));
        assert!(!super::host_call_supported(&profile, Some("v02.27"), true));
        assert!(!super::host_call_supported(&profile, None, true));
        assert!(!super::host_call_supported(&profile, Some("v02.28"), false));
        profile.os_target = Some("macos921".into());
        assert!(!super::host_call_supported(&profile, Some("v02.28"), true));
        profile.os_target = None;
        profile.system_architecture = Some("newclassic".into());
        assert!(!super::host_call_supported(&profile, Some("v02.28"), true));
        profile.system_architecture = None;
        profile.storage_topology = None;
        assert!(!super::host_call_supported(&profile, Some("v02.28"), true));
    }

    #[test]
    fn ethernet_adapter_refuses_incomplete_launch_without_setting_driver_flags() {
        let root = std::env::temp_dir().join(format!("ethernet-adapter-{}", std::process::id()));
        let sheep = root.join("sheep");
        let dir = root.join("ether-ndrv");
        std::fs::create_dir_all(&dir).unwrap();
        let mut vars = super::ETHERNET_ADAPTER_ENV.map(|k| (k.to_string(), "stale".into())).into();
        let choose = |supported, vars: &mut _| super::apply_ethernet_adapter(Some("host-call"), supported, &sheep, vars);
        assert!(choose(false, &mut vars).unwrap_err().contains("Coherent"));
        assert!(vars.is_empty());
        vars.insert("NS_NW_GMAC".into(), "0".into());
        assert!(choose(true, &mut vars).unwrap_err().contains("PCI device"));
        vars.clear();
        assert!(choose(true, &mut vars).unwrap_err().contains("reinstall"));
        let mut damaged = vec![0; 12964];
        damaged[..12].copy_from_slice(b"Joy!peffpwpc");
        std::fs::write(dir.join("ethernet-pci.pef"), damaged).unwrap();
        assert!(choose(true, &mut vars).unwrap_err().contains("reinstall"));
        assert!(vars.is_empty());
        std::fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn quarantine_target_resolves_helper_app_bundle_and_keeps_plain_binaries() {
        let helper_bin = Path::new(
            "/Applications/SheepStation.app/Contents/Helpers/SheepStation Machine.app/Contents/MacOS/SheepShaver",
        );
        assert_eq!(
            super::quarantine_target(helper_bin),
            Path::new("/Applications/SheepStation.app/Contents/Helpers/SheepStation Machine.app"),
        );

        let plain_bin = Path::new("/Users/dev/macemu/SheepShaver/src/Unix/SheepShaver");
        assert_eq!(super::quarantine_target(plain_bin), plain_bin);

        let legacy_bundled = Path::new("/Applications/SheepStation.app/Contents/MacOS/SheepShaver");
        assert_eq!(super::quarantine_target(legacy_bundled), legacy_bundled);
    }

    #[test]
    fn newworld_vde_selection_restores_compatible_appletalk_discovery() {
        let mut pf =
            crate::prefs::PrefsFile::parse("machine newworld\nether slirp\nfastappletalk true\n");

        apply_vm_setting_policy(&mut pf, "newworld", "ether", "vde");

        assert_eq!(pf.get("ether"), Some("vde"));
        assert_eq!(pf.get("fastappletalk"), Some("false"));

        apply_vm_setting_policy(&mut pf, "newworld", "fastappletalk", "true");
        assert_eq!(pf.get("fastappletalk"), Some("true"));
    }

    #[test]
    fn acceptance_cli_requires_explicit_values_and_parses_repeated_env() {
        let args = vec![
            "launch".to_string(),
            "--library".to_string(),
            "/tmp/isolated".to_string(),
            "--env".to_string(),
            "NS_UI_DUMP_DIR=/tmp/ui".to_string(),
            "--env".to_string(),
            "NS_INPUT_LOCKOUT=1".to_string(),
        ];
        assert_eq!(acceptance_arg(&args, "--library").unwrap(), "/tmp/isolated");
        assert!(acceptance_arg(&args, "--id").is_err());
        let env = acceptance_env(&args).unwrap();
        assert_eq!(
            env.get("NS_UI_DUMP_DIR").map(String::as_str),
            Some("/tmp/ui")
        );
        assert_eq!(env.get("NS_INPUT_LOCKOUT").map(String::as_str), Some("1"));
    }

    #[test]
    fn newworld_commands_pin_the_product_launch_contract() {
        let mut overlays = HashMap::new();
        overlays.insert("NS_JIT_VERIFY".to_string(), "1".to_string());

        let preflight = build_newworld_preflight_command(
            "/bundle/sheep",
            "/bin/SheepShaver",
            "/tmp/source.iso",
            Some(&overlays),
        )
        .unwrap();
        let preflight_args: Vec<_> = preflight
            .get_args()
            .map(|arg| arg.to_string_lossy().into_owned())
            .collect();
        assert_eq!(
            preflight_args,
            [
                "preflight",
                "--profile",
                "newworld-product",
                "--media",
                "/tmp/source.iso"
            ]
        );
        assert!(preflight.get_envs().any(|(key, value)| {
            key == "NS_SLOT_BINARY" && value == Some(std::ffi::OsStr::new("/bin/SheepShaver"))
        }));

        let boot = build_newworld_boot_command(
            "/bundle/sheep",
            "/bin/SheepShaver",
            "/tmp/source.iso",
            Path::new("/tmp/Test Mac.sheepvm"),
            Some(&overlays),
        )
        .unwrap();
        let boot_args: Vec<_> = boot
            .get_args()
            .map(|arg| arg.to_string_lossy().into_owned())
            .collect();
        assert_eq!(
            boot_args,
            [
                "boot",
                "--profile",
                "newworld-product",
                "--media",
                "/tmp/source.iso",
                "--env",
                "NS_M18_ATAPI_DEVICE=1",
                "--timeout",
                "0",
                "--",
                "--setenv",
                "HOME=/tmp/Test Mac.sheepvm",
                "--setenv",
                "NS_RPC_DISCOVERY_FILE=/tmp/Test Mac.sheepvm/rpc_socket",
                "--setenv",
                "NS_CONSOLE_MANAGED=1",
                "--setenv",
                &format!("NS_CONSOLE_OWNER_PID={}", std::process::id()),
                "--setenv",
                "NS_SDL_HIDE_WINDOW=0",
                "--prefs",
                "/tmp/Test Mac.sheepvm/prefs",
                "--label",
                "siliconsheep",
                "--setenv",
                "NS_JIT_VERIFY=1",
            ]
        );
        assert_eq!(
            boot.get_current_dir(),
            Some(Path::new("/tmp/Test Mac.sheepvm"))
        );
        for (key, expected) in [
            ("NS_SHEEP_BOOT_NO_TOKEN", "1"),
            ("NS_SLOT_BINARY", "/bin/SheepShaver"),
            ("NS_SLOT_STREAM_BOOTLOG", "1"),
        ] {
            assert!(boot.get_envs().any(|(actual, value)| {
                actual == key && value == Some(std::ffi::OsStr::new(expected))
            }));
        }
    }

    #[test]
    fn newworld_persistent_boot_points_directly_at_the_combined_disk_no_media_copy() {
        // #446/#457: an installed VM must NOT go through --media (which always makes a
        // disposable per-run copy) -- it needs NS_M18_ATA_IMAGE set directly so guest
        // writes persist across boots.
        let mut overlays = HashMap::new();
        overlays.insert("NS_JIT_VERIFY".to_string(), "1".to_string());

        let boot = build_newworld_persistent_boot_command(
            "/bundle/sheep",
            "/bin/SheepShaver",
            "/tmp/Test Mac.sheepvm/combined.dsk",
            Some("/tmp/runtime.iso"),
            7,
            Path::new("/tmp/Test Mac.sheepvm"),
            Some(&overlays),
        )
        .unwrap();
        let boot_args: Vec<_> = boot
            .get_args()
            .map(|arg| arg.to_string_lossy().into_owned())
            .collect();
        assert_eq!(
            boot_args,
            [
                "boot",
                "--profile",
                "newworld-product",
                "--env",
                "NS_M18_ATA_IMAGE=/tmp/Test Mac.sheepvm/combined.dsk",
                "--env",
                "NS_M18_OFCI_BOOTPATH=/pci/mac-io/ata-3/ata-disk@0:7",
                "--env",
                "NS_M18_DEV_ATA=1",
                "--env",
                "NS_M18_ATAPI_DEVICE=1",
                "--env",
                "NS_M18_ATAPI_IMAGE=/tmp/runtime.iso",
                "--timeout",
                "0",
                "--",
                "--setenv",
                "HOME=/tmp/Test Mac.sheepvm",
                "--setenv",
                "NS_RPC_DISCOVERY_FILE=/tmp/Test Mac.sheepvm/rpc_socket",
                "--setenv",
                "NS_CONSOLE_MANAGED=1",
                "--setenv",
                &format!("NS_CONSOLE_OWNER_PID={}", std::process::id()),
                "--setenv",
                "NS_SDL_HIDE_WINDOW=0",
                "--prefs",
                "/tmp/Test Mac.sheepvm/prefs",
                "--label",
                "siliconsheep",
                "--setenv",
                "NS_JIT_VERIFY=1",
            ]
        );
        assert!(!boot_args.iter().any(|a| a == "--media"));
        assert!(boot_args.windows(2).any(|pair| {
            pair == ["--env", "NS_M18_ATA_IMAGE=/tmp/Test Mac.sheepvm/combined.dsk"]
        }));
    }

    #[test]
    fn native_newworld_commands_use_first_class_storage_arguments() {
        let dir = Path::new("/tmp/Test Native Mac.sheepvm");
        let install = build_native_newworld_command(
            "boot",
            "/bundle/sheep",
            "/bin/SheepShaver",
            Some("/tmp/Mac OS 9.2.2.iso"),
            Some("/tmp/Test Native Mac.sheepvm/system.dsk"),
            None,
            None,
            Some(dir),
            None,
        )
        .unwrap();
        let args: Vec<_> = install
            .get_args()
            .map(|arg| arg.to_string_lossy().into_owned())
            .collect();
        assert_eq!(
            &args[..7],
            [
                "boot",
                "--profile",
                "newworld-native-product",
                "--optical",
                "/tmp/Mac OS 9.2.2.iso",
                "--target",
                "/tmp/Test Native Mac.sheepvm/system.dsk",
            ]
        );
        assert!(!args
            .iter()
            .any(|arg| arg.starts_with("NS_M18_ATAPI_IMAGE=")));
        assert!(!args
            .iter()
            .any(|arg| arg.starts_with("NS_M18_ATA_SLAVE_IMAGE=")));
        assert!(args
            .iter()
            .any(|arg| { arg == "NS_RPC_DISCOVERY_FILE=/tmp/Test Native Mac.sheepvm/rpc_socket" }));
        assert!(args.iter().any(|arg| arg == "NS_CONSOLE_MANAGED=1"));

        let target = build_native_newworld_command(
            "boot",
            "/bundle/sheep",
            "/bin/SheepShaver",
            None,
            None,
            Some("/tmp/Test Native Mac.sheepvm/system.dsk"),
            None,
            Some(dir),
            None,
        )
        .unwrap();
        let args: Vec<_> = target
            .get_args()
            .map(|arg| arg.to_string_lossy().into_owned())
            .collect();
        assert_eq!(
            &args[..5],
            [
                "boot",
                "--profile",
                "newworld-native-product",
                "--system",
                "/tmp/Test Native Mac.sheepvm/system.dsk",
            ]
        );
        assert!(!args.iter().any(|arg| arg == "--optical"));
        assert!(args
            .iter()
            .any(|arg| { arg == "NS_RPC_DISCOVERY_FILE=/tmp/Test Native Mac.sheepvm/rpc_socket" }));

        let exchange = build_native_newworld_command(
            "boot",
            "/bundle/sheep",
            "/bin/SheepShaver",
            None,
            None,
            Some("/tmp/Test Native Mac.sheepvm/system.dsk"),
            Some("/tmp/Test Native Mac.sheepvm/exchange.dsk"),
            Some(dir),
            None,
        )
        .unwrap();
        let args: Vec<_> = exchange
            .get_args()
            .map(|arg| arg.to_string_lossy().into_owned())
            .collect();
        assert!(args
            .windows(2)
            .any(|pair| { pair == ["--exchange", "/tmp/Test Native Mac.sheepvm/exchange.dsk"] }));
    }

    fn shared_owner_app_profile(extra: serde_json::Value) -> super::VmProfile {
        let mut fields = serde_json::json!({
            "storage_topology": "native-separate-v1",
            "system_disk": "/tmp/test.sheepvm/system.dsk",
            "disk_paths": ["/tmp/test.sheepvm/system.dsk"],
            "newworld_boot_role": "installed",
            "os_target": "macos922"
        });
        fields
            .as_object_mut()
            .unwrap()
            .extend(extra.as_object().unwrap().clone());
        profile_from_json(fields)
    }

    /// Pins the app's single-owner default for this test thread, so the eligibility rules do
    /// not depend on the shipped value (on since #38; it was off after #29 golden).
    struct OwnerDefault;
    impl OwnerDefault {
        fn pinned(value: bool) -> Self {
            super::SINGLE_DISK_OWNER_DEFAULT_OVERRIDE.with(|cell| cell.set(Some(value)));
            Self
        }
    }
    impl Drop for OwnerDefault {
        fn drop(&mut self) {
            super::SINGLE_DISK_OWNER_DEFAULT_OVERRIDE.with(|cell| cell.set(None));
        }
    }

    fn shared_owner_app_env(rom: &super::vm::MediaRom) -> HashMap<String, String> {
        let mut vars = super::media_rom_env(rom).unwrap();
        vars.insert("NS_M18_DISK_CLASSIC".into(), "1".into());
        vars
    }

    fn shared_owner_app_command(
        profile: &super::VmProfile,
        pf: &crate::prefs::PrefsFile,
        rom: Option<&super::vm::MediaRom>,
        explicit: &HashMap<String, String>,
        inherited: &HashMap<String, String>,
    ) -> std::process::Command {
        super::build_installed_native_newworld_command_with_transport(
            "/bundle/sheep",
            "/bin/SheepShaver",
            Some("/tmp/runtime.iso"),
            "/tmp/test.sheepvm/system.dsk",
            Some("/tmp/test.sheepvm/exchange.dsk"),
            Path::new("/tmp/test.sheepvm"),
            profile,
            pf,
            rom,
            explicit,
            inherited,
            crate::vm::ConsoleTransport::Sdl3,
            "Test Mac",
        )
        .unwrap()
    }

    fn shared_owner_app_values(command: &std::process::Command) -> Vec<String> {
        let args: Vec<String> = command
            .get_args()
            .map(|arg| arg.to_string_lossy().into_owned())
            .collect();
        let prefix = format!("{}=", super::SINGLE_DISK_OWNER_ENV);
        args.iter()
            .enumerate()
            .filter_map(|(index, arg)| {
                arg.strip_prefix(&prefix).map(|value| {
                    let separator = args.iter().position(|a| a == "--").expect("wrapper separator");
                    assert!(index > separator);
                    assert_eq!(args[index - 1], "--setenv");
                    value.to_string()
                })
            })
            .collect()
    }

    #[test]
    fn single_owner_default_is_on_and_explicit_values_are_honoured() {
        // #38: the owner no longer needs unit 62 (it takes a free unit and the engine falls back
        // to the classic path if it cannot), so the shipped default is on again. The override
        // must not be set here: this test reads the real shipped value.
        assert!(super::SINGLE_DISK_OWNER_APP_DEFAULT);
        assert!(super::single_disk_owner_app_default());
        let rom = rom_receipt_fixture().selection;
        let profile = shared_owner_app_profile(serde_json::json!({}));
        let pf = crate::prefs::PrefsFile::parse("extfs /tmp/owned-shared\n");
        let vars = shared_owner_app_env(&rom);
        let none: Vec<String> = Vec::new();
        // Eligible Mac, nothing supplied: the shipped default opts in once.
        assert_eq!(
            shared_owner_app_values(&shared_owner_app_command(&profile, &pf, Some(&rom), &vars, &HashMap::new())),
            ["1"]
        );
        // Explicit 0 still opts out; explicit 1 still opts in.
        for value in ["0", "1"] {
            let mut explicit = vars.clone();
            explicit.insert(super::SINGLE_DISK_OWNER_ENV.into(), value.into());
            assert_eq!(
                shared_owner_app_values(&shared_owner_app_command(&profile, &pf, Some(&rom), &explicit, &HashMap::new())),
                [value]
            );
        }
        // An inherited parent 0 also beats the default.
        let inherited = HashMap::from([(super::SINGLE_DISK_OWNER_ENV.to_string(), "0".to_string())]);
        assert_eq!(
            shared_owner_app_values(&shared_owner_app_command(&profile, &pf, Some(&rom), &vars, &inherited)),
            ["0"]
        );
        // With the default pinned off (the #29 rc.1 policy), nothing is generated, but an
        // explicit opt-in is still honoured.
        let _default_off = OwnerDefault::pinned(false);
        assert_eq!(
            shared_owner_app_values(&shared_owner_app_command(&profile, &pf, Some(&rom), &vars, &HashMap::new())),
            none
        );
        let mut explicit = vars.clone();
        explicit.insert(super::SINGLE_DISK_OWNER_ENV.into(), "1".into());
        assert_eq!(
            shared_owner_app_values(&shared_owner_app_command(&profile, &pf, Some(&rom), &explicit, &HashMap::new())),
            ["1"]
        );
    }

    #[test]
    fn shared_owner_app_connected_empty_and_startup_work_emit_one_wrapper_optin() {
        let _default_on = OwnerDefault::pinned(true);
        let rom = rom_receipt_fixture().selection;
        let inherited = HashMap::new();
        for work in [false, true] {
            let profile = shared_owner_app_profile(if work {
                serde_json::json!({
                    "writable_volumes": [writable_volume_json("work-disk", "/tmp/owned-work.dsk", serde_json::json!({}))]
                })
            } else {
                serde_json::json!({})
            });
            // Start from only the resolved ROM env so this also verifies apply_writable_volumes_env
            // arms NS_M18_DISK_CLASSIC=1 for both empty and startup Work launches.
            let mut vars = super::media_rom_env(&rom).unwrap();
            apply_writable_volumes_env("test.sheepvm", &profile, &mut vars);
            let command = shared_owner_app_command(
                &profile,
                &crate::prefs::PrefsFile::parse("extfs /tmp/owned-shared\n"),
                Some(&rom),
                &vars,
                &inherited,
            );
            assert_eq!(shared_owner_app_values(&command), ["1"]);
            let args: Vec<_> = command
                .get_args()
                .map(|a| a.to_string_lossy().into_owned())
                .collect();
            assert_eq!(
                &args[..5],
                [
                    "boot",
                    "--profile",
                    "newworld-native-product-v0228",
                    "--optical",
                    "/tmp/runtime.iso"
                ]
            );
            assert!(args
                .windows(2)
                .any(|p| p == ["--system", "/tmp/test.sheepvm/system.dsk"]));
            assert!(args
                .windows(2)
                .any(|p| p == ["--prefs", "/tmp/test.sheepvm/prefs"]));
            assert!(args
                .windows(2)
                .any(|p| p == ["--exchange", "/tmp/test.sheepvm/exchange.dsk"]));
            assert!(args.iter().any(|a| a == "NS_M18_DISK_CLASSIC=1"));
            assert_eq!(
                args.iter()
                    .any(|a| a == "NS_M18_DISK_CLASSIC_IMAGE=/tmp/owned-work.dsk"),
                work
            );
            assert!(command.get_envs().any(|(key, value)| {
                key == "NS_SHEEP_ROM_NEWWORLD_922"
                    && value == Some(std::ffi::OsStr::new("/cache/rom"))
            }));
        }
    }

    #[test]
    fn shared_owner_app_disconnect_and_reconnect_use_current_enforced_prefs() {
        let _default_on = OwnerDefault::pinned(true);
        let profile = shared_owner_app_profile(serde_json::json!({}));
        let rom = rom_receipt_fixture().selection;
        let vars = shared_owner_app_env(&rom);
        let inherited = HashMap::new();
        for (text, expected) in [
            ("extfs /tmp/owned-shared\n", vec!["1"]),
            ("extfs false\n", vec![]),
            ("", vec![]),
            ("extfs\n", vec![]),
            ("extfs /tmp/owned-shared\n", vec!["1"]),
            ("extfs /tmp/a\nextfs /tmp/b\n", vec![]),
        ] {
            let command = shared_owner_app_command(
                &profile,
                &crate::prefs::PrefsFile::parse(text),
                Some(&rom),
                &vars,
                &inherited,
            );
            assert_eq!(shared_owner_app_values(&command), expected, "prefs={text:?}");
        }
    }

    #[test]
    fn shared_owner_app_explicit_then_parent_then_default_precedence_preserves_optouts() {
        let _default_on = OwnerDefault::pinned(true);
        let profile = shared_owner_app_profile(serde_json::json!({}));
        let pf = crate::prefs::PrefsFile::parse("extfs /tmp/owned-shared\n");
        let rom = rom_receipt_fixture().selection;
        for (explicit_value, inherited_value, expected) in [
            (None, None, "1"),
            (Some("0"), None, "0"),
            (None, Some("0"), "0"),
            (None, Some(""), ""),
            (Some("0"), Some("1"), "0"),
            (Some("1"), Some("0"), "1"),
            (None, Some("1"), "1"),
            (Some(""), Some("1"), ""),
        ] {
            let mut vars = shared_owner_app_env(&rom);
            let mut inherited = HashMap::new();
            if let Some(value) = explicit_value {
                vars.insert(super::SINGLE_DISK_OWNER_ENV.into(), value.into());
            }
            if let Some(value) = inherited_value {
                inherited.insert(super::SINGLE_DISK_OWNER_ENV.into(), value.into());
            }
            let command = shared_owner_app_command(&profile, &pf, Some(&rom), &vars, &inherited);
            assert_eq!(shared_owner_app_values(&command), [expected]);
        }
        for key in ["NS_M18_DISK_CLASSIC", "NS_EXTFS_DISK_UNIT62"] {
            let mut vars = shared_owner_app_env(&rom);
            vars.insert(key.into(), "0".into());
            assert!(shared_owner_app_values(&shared_owner_app_command(
                &profile,
                &pf,
                Some(&rom),
                &vars,
                &HashMap::new()
            ))
            .is_empty());
            // An explicit owner=1 is retained, but cannot override the engine's policy guard.
            vars.insert(super::SINGLE_DISK_OWNER_ENV.into(), "1".into());
            assert_eq!(
                shared_owner_app_values(&shared_owner_app_command(
                    &profile,
                    &pf,
                    Some(&rom),
                    &vars,
                    &HashMap::new()
                )),
                ["1"]
            );
            let inherited = HashMap::from([(key.into(), "0".into())]);
            let mut vars = shared_owner_app_env(&rom);
            vars.remove(key); // no per-launch winner: the inherited policy must control
            assert!(shared_owner_app_values(&shared_owner_app_command(
                &profile,
                &pf,
                Some(&rom),
                &vars,
                &inherited
            ))
            .is_empty());
            // An empty per-launch entry is omitted by the generic command builder, so the
            // child still inherits the parent's opt-out; do not generate an opt-in.
            vars.insert(key.into(), String::new());
            if key == "NS_M18_DISK_CLASSIC" {
                vars.insert("NS_M18_DISK_CLASSIC_IMAGE".into(), "/tmp/owned-work.dsk".into());
            }
            assert!(shared_owner_app_values(&shared_owner_app_command(
                &profile,
                &pf,
                Some(&rom),
                &vars,
                &inherited
            ))
            .is_empty());
        }
        for off in ["off", "FALSE", "No"] {
            let mut vars = shared_owner_app_env(&rom);
            vars.insert("NS_EXTFS_DISK_UNIT62".into(), off.into());
            assert!(shared_owner_app_values(&shared_owner_app_command(
                &profile,
                &pf,
                Some(&rom),
                &vars,
                &HashMap::new()
            ))
            .is_empty());
        }
    }

    #[test]
    fn shared_owner_app_does_not_generate_optin_outside_the_exact_installed_contract() {
        let _default_on = OwnerDefault::pinned(true);
        let rom = rom_receipt_fixture().selection;
        let pf = crate::prefs::PrefsFile::parse("extfs /tmp/owned-shared\n");
        let vars = shared_owner_app_env(&rom);
        for extra in [
            serde_json::json!({"newworld_boot_role": "installer"}),
            serde_json::json!({"newworld_boot_role": "target-pending"}),
            serde_json::json!({"newworld_boot_role": null}),
            serde_json::json!({"storage_topology": null}),
            serde_json::json!({"machine_target": "oldworld"}),
            serde_json::json!({"system_architecture": "newclassic"}),
            serde_json::json!({"os_target": "macos921"}),
            serde_json::json!({"os_target": "not-a-supported-target"}),
            serde_json::json!({"system_disk": ""}),
        ] {
            let profile = shared_owner_app_profile(extra.clone());
            assert!(
                shared_owner_app_values(&shared_owner_app_command(
                    &profile,
                    &pf,
                    Some(&rom),
                    &vars,
                    &HashMap::new()
                ))
                .is_empty(),
                "{extra}"
            );
        }
        let profile = shared_owner_app_profile(serde_json::json!({}));
        let unarmed = super::media_rom_env(&rom).unwrap();
        assert!(shared_owner_app_values(&shared_owner_app_command(
            &profile,
            &pf,
            Some(&rom),
            &unarmed,
            &HashMap::new()
        ))
        .is_empty());
        let mut old_rom = rom.clone();
        old_rom.family = "v02.27".into();
        old_rom.asset = "rom-newworld".into();
        let old_vars = shared_owner_app_env(&old_rom);
        assert!(shared_owner_app_values(&shared_owner_app_command(
            &profile,
            &pf,
            Some(&old_rom),
            &old_vars,
            &HashMap::new()
        ))
        .is_empty());
        // A contradictory launch path/family cannot use cached v02.28 metadata to opt in.
        assert!(shared_owner_app_values(&shared_owner_app_command(
            &profile,
            &pf,
            Some(&rom),
            &old_vars,
            &HashMap::new()
        ))
        .is_empty());
        assert!(shared_owner_app_values(&shared_owner_app_command(
            &profile,
            &pf,
            None,
            &vars,
            &HashMap::new()
        ))
        .is_empty());
    }

    #[test]
    fn shared_owner_app_historical_missing_target_keeps_the_qualified_922_contract() {
        let _default_on = OwnerDefault::pinned(true);
        let rom = rom_receipt_fixture().selection;
        let vars = shared_owner_app_env(&rom);
        let connected = crate::prefs::PrefsFile::parse("extfs /tmp/owned-shared\n");
        let disconnected = crate::prefs::PrefsFile::parse("extfs false\n");
        let mut old_rom = rom.clone();
        old_rom.family = "v02.27".into();
        old_rom.asset = "rom-newworld".into();
        let old_vars = shared_owner_app_env(&old_rom);
        for target in [serde_json::Value::Null, serde_json::json!("")] {
            let profile = shared_owner_app_profile(serde_json::json!({"os_target": target.clone()}));
            assert_eq!(
                shared_owner_app_values(&shared_owner_app_command(
                    &profile,
                    &connected,
                    Some(&rom),
                    &vars,
                    &HashMap::new()
                )),
                ["1"]
            );
            assert!(shared_owner_app_values(&shared_owner_app_command(
                &profile,
                &disconnected,
                Some(&rom),
                &vars,
                &HashMap::new()
            ))
            .is_empty());
            assert!(shared_owner_app_values(&shared_owner_app_command(
                &profile,
                &connected,
                Some(&old_rom),
                &old_vars,
                &HashMap::new()
            ))
            .is_empty());
            for extra in [
                serde_json::json!({"newworld_boot_role": "target-pending"}),
                serde_json::json!({"system_architecture": "newclassic"}),
                serde_json::json!({"storage_topology": null}),
            ] {
                let mut fields = extra;
                fields["os_target"] = target.clone();
                let excluded = shared_owner_app_profile(fields);
                assert!(shared_owner_app_values(&shared_owner_app_command(
                    &excluded,
                    &connected,
                    Some(&rom),
                    &vars,
                    &HashMap::new()
                ))
                .is_empty());
            }
            for key in ["NS_M18_DISK_CLASSIC", "NS_EXTFS_DISK_UNIT62"] {
                let mut disabled = vars.clone();
                disabled.insert(key.into(), "0".into());
                assert!(shared_owner_app_values(&shared_owner_app_command(
                    &profile,
                    &connected,
                    Some(&rom),
                    &disabled,
                    &HashMap::new()
                ))
                .is_empty());
            }
        }
    }

    #[test]
    fn shared_owner_app_conflicting_rom_inputs_cannot_generate_an_optin() {
        let _default_on = OwnerDefault::pinned(true);
        let profile = shared_owner_app_profile(serde_json::json!({}));
        let pf = crate::prefs::PrefsFile::parse("extfs /tmp/owned-shared\n");
        let rom = rom_receipt_fixture().selection;
        let mut vars = shared_owner_app_env(&rom);
        vars.insert("NS_SHEEP_ROM_NEWWORLD".into(), "/tmp/other-rom".into());
        let result = super::build_installed_native_newworld_command_with_transport(
            "/bundle/sheep",
            "/bin/SheepShaver",
            None,
            "/tmp/test.sheepvm/system.dsk",
            None,
            Path::new("/tmp/test.sheepvm"),
            &profile,
            &pf,
            Some(&rom),
            &vars,
            &HashMap::new(),
            crate::vm::ConsoleTransport::Sdl3,
            "Test",
        );
        assert!(result
            .unwrap_err()
            .contains("only one NewWorld ROM override"));
        let mut vars = shared_owner_app_env(&rom);
        vars.insert(
            "NS_SHEEP_ROM_NEWWORLD_922".into(),
            "/tmp/unresolved-rom".into(),
        );
        assert!(shared_owner_app_values(&shared_owner_app_command(
            &profile,
            &pf,
            Some(&rom),
            &vars,
            &HashMap::new()
        ))
        .is_empty());
    }

    #[test]
    fn shared_owner_app_does_not_change_preflight_installer_legacy_or_newclassic_builders() {
        let _default_on = OwnerDefault::pinned(true);
        let dir = Path::new("/tmp/test.sheepvm");
        let vars = shared_owner_app_env(&rom_receipt_fixture().selection);
        let commands = [
            build_native_newworld_command(
                "preflight",
                "/bundle/sheep",
                "/bin/SheepShaver",
                None,
                None,
                Some("/tmp/system.dsk"),
                None,
                None,
                Some(&vars),
            )
            .unwrap(),
            build_native_newworld_command(
                "boot",
                "/bundle/sheep",
                "/bin/SheepShaver",
                Some("/tmp/install.iso"),
                Some("/tmp/target.dsk"),
                None,
                None,
                Some(dir),
                Some(&vars),
            )
            .unwrap(),
            build_newworld_boot_command(
                "/bundle/sheep",
                "/bin/SheepShaver",
                "/tmp/source.iso",
                dir,
                Some(&vars),
            )
            .unwrap(),
            build_newworld_persistent_boot_command(
                "/bundle/sheep",
                "/bin/SheepShaver",
                "/tmp/combined.dsk",
                None,
                6,
                dir,
                Some(&vars),
            )
            .unwrap(),
            crate::system_architecture::build_newclassic_boot_command(
                "/bundle/sheep",
                "/bin/SheepShaver",
                "/tmp/system.dsk",
                dir,
                Some(&vars),
            ),
            build_direct_emulator_command(
                Path::new("/bin/SheepShaver"),
                dir,
                crate::vm::ConsoleTransport::Sdl3,
                "OldWorld",
            ),
        ];
        for command in commands {
            assert!(shared_owner_app_values(&command).is_empty());
            assert!(!command
                .get_envs()
                .any(|(key, _)| key == super::SINGLE_DISK_OWNER_ENV));
        }
    }

    /// #39: every app boot runs uncapped via NS_SHEEP_BOOT_NO_TOKEN=1 (no dev-host boot token
    /// cap or --admission-wait flag); preflights set neither.
    #[test]
    fn every_app_boot_runs_uncapped_without_dev_host_tokens_and_preflights_do_not() {
        fn argv(command: &std::process::Command) -> Vec<String> {
            command.get_args().map(|a| a.to_string_lossy().into_owned()).collect()
        }
        fn has_no_token_env(command: &std::process::Command) -> bool {
            command.get_envs().any(|(k, v)| {
                k == crate::boot_admission::UNLOCKED_BOOT_ENV.0
                    && v == Some(std::ffi::OsStr::new(crate::boot_admission::UNLOCKED_BOOT_ENV.1))
            })
        }
        let dir = Path::new("/tmp/Test Native Mac.sheepvm");
        let boots = [
            build_native_newworld_command("boot", "/bundle/sheep", "/bin/SheepShaver", Some("/tmp/i.iso"),
                Some("/tmp/t.dsk"), None, None, Some(dir), None).unwrap(),
            build_native_newworld_command("boot", "/bundle/sheep", "/bin/SheepShaver", None, None,
                Some("/tmp/s.dsk"), None, Some(dir), None).unwrap(),
            build_newworld_boot_command("/bundle/sheep", "/bin/SheepShaver", "/tmp/m.iso", dir, None).unwrap(),
            build_newworld_persistent_boot_command("/bundle/sheep", "/bin/SheepShaver", "/tmp/c.dsk", None, 1, dir, None).unwrap(),
            crate::system_architecture::build_newclassic_boot_command("/bundle/sheep", "/bin/SheepShaver", "/tmp/s.dsk", dir, None),
        ];
        for boot in &boots {
            assert!(has_no_token_env(boot), "app boot missing NS_SHEEP_BOOT_NO_TOKEN=1: {:?}", argv(boot));
            assert!(!argv(boot).iter().any(|a| a == "--admission-wait"), "unexpected --admission-wait: {:?}", argv(boot));
        }
        let preflight = build_native_newworld_command("preflight", "/bundle/sheep", "/bin/SheepShaver",
            Some("/tmp/i.iso"), None, None, None, None, None).unwrap();
        assert!(!has_no_token_env(&preflight));
        assert!(!argv(&preflight).iter().any(|a| a == "--admission-wait"));
    }

    #[test]
    fn newworld_commands_reject_launcher_owned_environment_overrides() {
        for key in [
            "HOME",
            "NS_SLOT_BINARY",
            "NS_M18_ATA_IMAGE",
            "NS_M18_ATA_SLAVE_IMAGE",
            "NS_M18_ATA_SECONDARY_IMAGE",
            "NS_M18_ATAPI_IMAGE",
            "NS_SILICONSHEEP_CONSOLE",
            "NS_CONSOLE_MANAGED",
            "NS_SDL_HIDE_WINDOW",
            "NS_VNC_MACOS_MODIFIERS",
            "NS_CONSOLE_TRANSPORT",
            "NS_CONSOLE_OWNER_PID",
            "NS_M18_ASSET",
            "NS_M18_OFCI_BOOTPATH",
            "NS_NVRAM_NATIVE_WIRE",
            "NS_NVRAM_NATIVE_WIRE_GENESIS",
        ] {
            let overlays = HashMap::from([(key.to_string(), "override".to_string())]);
            let error = build_newworld_preflight_command(
                "/bundle/sheep",
                "/bin/SheepShaver",
                "/tmp/source.iso",
                Some(&overlays),
            )
            .unwrap_err();
            assert!(error.contains("owned by the NewWorld launcher"));
        }
    }

    #[test]
    fn sdl3_transport_commands_set_managed_env_and_omit_siliconsheep_console_and_preserve_vnc() {
        let dir = Path::new("/tmp/Test Sdl3 Mac.sheepvm");
        let commands = [
            build_native_newworld_command_with_transport(
                "boot",
                "/bundle/sheep",
                "/bin/SheepShaver",
                None,
                None,
                Some("/tmp/s.dsk"),
                None,
                Some(dir),
                None,
                crate::vm::ConsoleTransport::Sdl3,
                "Mac OS 9.2.2 — Test Mac",
            )
            .unwrap(),
            build_newworld_boot_command_with_transport(
                "/bundle/sheep",
                "/bin/SheepShaver",
                "/tmp/m.iso",
                dir,
                None,
                crate::vm::ConsoleTransport::Sdl3,
                "Mac OS 9.2.2 — Test Mac",
            )
            .unwrap(),
            build_newworld_persistent_boot_command_with_transport(
                "/bundle/sheep",
                "/bin/SheepShaver",
                "/tmp/c.dsk",
                None,
                1,
                dir,
                None,
                crate::vm::ConsoleTransport::Sdl3,
                "Mac OS 9.2.2 — Test Mac",
            )
            .unwrap(),
            crate::system_architecture::build_newclassic_boot_command_with_transport(
                "/bundle/sheep",
                "/bin/SheepShaver",
                "/tmp/s.dsk",
                dir,
                None,
                crate::vm::ConsoleTransport::Sdl3,
                "Mac OS 9.2.2 — Test Mac",
            ),
        ];
        for command in &commands {
            let args: Vec<_> = command
                .get_args()
                .map(|arg| arg.to_string_lossy().into_owned())
                .collect();
            assert!(args.iter().any(|a| a == "NS_CONSOLE_MANAGED=1"), "{args:?}");
            assert!(
                args.iter()
                    .any(|a| a == &format!("NS_CONSOLE_OWNER_PID={}", std::process::id())),
                "{args:?}"
            );
            assert!(args.iter().any(|a| a == "NS_SDL_HIDE_WINDOW=0"), "{args:?}");
            assert!(
                args.iter()
                    .any(|a| a == "NS_WINDOW_TITLE=Mac OS 9.2.2 — Test Mac"),
                "{args:?}"
            );
            assert!(
                !args.iter().any(|a| a == "NS_SILICONSHEEP_CONSOLE=1"),
                "{args:?}"
            );
            assert!(
                !command
                    .get_envs()
                    .any(|(k, _)| k == "NS_SLOT_PRESERVE_VNC_PORT"),
                "SDL3 command must not set NS_SLOT_PRESERVE_VNC_PORT"
            );
        }
    }

    #[test]
    fn direct_emulator_command_preserves_transport_env_vars_after_scrub() {
        let dir = Path::new("/tmp/Direct OldWorld Mac.sheepvm");
        let sdl3_cmd = build_direct_emulator_command(
            Path::new("/bin/SheepShaver"),
            dir,
            crate::vm::ConsoleTransport::Sdl3,
            "Mac OS 8.6 — OldWorld",
        );
        let sdl3_envs: HashMap<String, Option<String>> = sdl3_cmd
            .get_envs()
            .map(|(k, v)| (k.to_string_lossy().into_owned(), v.map(|s| s.to_string_lossy().into_owned())))
            .collect();
        assert_eq!(sdl3_envs.get("NS_CONSOLE_MANAGED").and_then(|v| v.as_deref()), Some("1"));
        assert_eq!(sdl3_envs.get("NS_SDL_HIDE_WINDOW").and_then(|v| v.as_deref()), Some("0"));
        assert_eq!(
            sdl3_envs.get("NS_CONSOLE_OWNER_PID").and_then(|v| v.as_deref()),
            Some(std::process::id().to_string().as_str())
        );
        assert_eq!(
            sdl3_envs.get("NS_WINDOW_TITLE").and_then(|v| v.as_deref()),
            Some("Mac OS 8.6 — OldWorld")
        );
        assert_eq!(sdl3_envs.get("NS_SILICONSHEEP_CONSOLE").and_then(|v| v.as_deref()), None);
    }

    /// #2681 / #3360: native-NVRAM launch requires native separate storage.
    #[test]
    fn native_nvram_launch_shape_refuses_unmeasured_combinations() {
        let native = profile_from_json(serde_json::json!({
            "storage_topology": crate::vm::NEWWORLD_STORAGE_NATIVE_SEPARATE_V1,
            "native_nvram_device": "0123456789abcdef0123456789abcdef",
        }));
        assert_eq!(native.native_nvram_device.as_deref(), Some("0123456789abcdef0123456789abcdef"));
        require_native_nvram_launch_shape(&native, None).unwrap();
        let combined = profile_from_json(serde_json::json!({
            "native_nvram_device": "0123456789abcdef0123456789abcdef",
            "active_boot_partition": 7,
        }));
        assert!(require_native_nvram_launch_shape(&combined, None).is_err());
    }

    /// #2681: a refused native-On launch names both preserved-settings choices;
    /// Off and unbound Macs retain their original diagnostic.
    #[test]
    fn native_nvram_refusal_names_both_remedies_only_where_they_help() {
        let on = profile_from_json(serde_json::json!({
            "storage_topology": crate::vm::NEWWORLD_STORAGE_NATIVE_SEPARATE_V1,
            "native_nvram_device": "0123456789abcdef0123456789abcdef",
        }));
        let message = super::native_nvram_refusal_message(&on, "its NVRAM store is missing.");
        assert!(message.starts_with("This Mac's saved PRAM settings can't be used right now"), "{message}");
        assert!(message.contains("Mac Settings -> PRAM, turn off Remember PRAM settings"));
        assert!(message.contains("Settings -> PRAM, turn off Remember PRAM settings"));
        assert!(message.contains("keep your saved PRAM"));
        assert!(message.contains("Or choose Reset PRAM... to archive the old settings and start fresh."));
        assert!(message.ends_with("Details: its NVRAM store is missing."));
        let mut off = on.clone();
        off.native_nvram_disabled = true;
        assert_eq!(super::native_nvram_refusal_message(&off, "marker"), "marker");
        let unbound = profile_from_json(serde_json::json!({}));
        assert_eq!(super::native_nvram_refusal_message(&unbound, "legacy guard"), "legacy guard");
    }

    #[test]
    fn interrupted_nvram_reset_error_points_to_mac_settings_pram() {
        let message = super::format_interrupted_nvram_reset_error("archive move failed");
        assert!(message.contains("Retry Reset PRAM... in this Mac's Mac Settings -> PRAM to resume it."));
        assert!(!message.contains("Configure"));
        assert!(!message.contains("Overview"));
        assert!(message.ends_with("Details: archive move failed"));
    }

    /// #2681: the handoff lands after every ss-slot-boot.sh option, behind the slot's own
    /// `--`, so the scalars reach the emulator argv and `sheep` sees the FD it must forward.
    #[test]
    // #2681: this scenario acquires a close-only TransitionLease (or storage lock) and
    // may reacquire it; an unrelated parallel test's fork can retain the OFD before exec
    // (#2735/#2739). Run its unchanged body in a fresh process, as the audited scenarios do.
    fn native_nvram_handoff_appends_wire_and_inherited_lock_after_slot_options() {
        crate::manifest_store::test_run_isolated_fork_control(
            "main_tests::native_nvram_handoff_appends_wire_and_inherited_lock_after_slot_options_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn native_nvram_handoff_appends_wire_and_inherited_lock_after_slot_options_isolated_worker() {
        let bundle = std::env::temp_dir().join(format!("ns-nvram-handoff-{}.sheepvm", std::process::id()));
        let _ = std::fs::remove_dir_all(&bundle);
        std::fs::create_dir(&bundle).unwrap();
        let lease = crate::vm::StorageLock::acquire(&bundle).unwrap();
        let pending = lease
            .begin_new_device(&bundle, crate::nvram_ownership::CONTEXT_DIGEST)
            .unwrap();
        let native = crate::nvram_ownership::admit_launch(&bundle, Some(pending.identity.id.as_str()))
            .unwrap()
            .unwrap();
        let mut cmd = build_native_newworld_command(
            "boot",
            "/bundle/sheep",
            "/bin/SheepShaver",
            None,
            None,
            Some("/tmp/system.dsk"),
            None,
            Some(&bundle),
            None,
        )
        .unwrap();
        let before = cmd.get_args().count();
        append_native_nvram_handoff(&mut cmd, &native, &lease).unwrap();
        let args: Vec<String> = cmd
            .get_args()
            .map(|arg| arg.to_string_lossy().into_owned())
            .collect();
        let tail = &args[before..];
        assert_eq!(&tail[..3], ["--setenv", "NS_NVRAM_NATIVE_WIRE=1", "--"]);
        assert_eq!(tail[3..tail.len() - 2], native.engine_args(0)[..native.engine_args(0).len() - 2]);
        assert_eq!(tail[tail.len() - 2], "--nvram-transition-fd");
        let fd: i32 = tail[tail.len() - 1].parse().unwrap();
        assert!(fd >= 64, "dedicated descriptor away from stdio and shell scratch FDs");
        // The slot separators: one ends sheep's options, one ends ss-slot-boot.sh's.
        assert_eq!(args.iter().filter(|a| *a == "--").count(), 2);
        drop(cmd);
        drop(lease);
        let _ = std::fs::remove_dir_all(&bundle);
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn app_nvram_launch_chain_closes_helpers_and_frees_lock_on_engine_exit() {
        crate::manifest_store::test_run_isolated_fork_control(
            "main_tests::app_nvram_launch_chain_closes_helpers_and_frees_lock_on_engine_exit_isolated_worker",
        );
    }

    #[test]
    #[ignore = "isolated real-spawn app launch FD custody check; invoked by its owning wrapper"]
    fn app_nvram_launch_chain_closes_helpers_and_frees_lock_on_engine_exit_isolated_worker() {
        use std::os::unix::fs::MetadataExt;
        use std::process::Stdio;
        let root = std::env::temp_dir().join(format!("ss-app-fd-custody-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        let bundle = root.join("Mac.sheepvm");
        let ctrl = root.join("ctrl");
        let slots = root.join("slots");
        std::fs::create_dir_all(&bundle).unwrap();
        std::fs::create_dir_all(&ctrl).unwrap();
        let system = bundle.join("system.dsk");
        let rom = root.join("Mac OS ROM");
        let elf = root.join("MacOS.elf");
        std::fs::write(&system, vec![0u8; 4096]).unwrap();
        std::fs::write(&rom, b"synthetic rom").unwrap();
        std::fs::write(&elf, b"synthetic elf").unwrap();
        std::fs::write(bundle.join("prefs"), "machine newworld\n").unwrap();

        let lease = crate::vm::StorageLock::acquire(&bundle).unwrap();
        let pending = lease
            .begin_new_device(&bundle, crate::nvram_ownership::CONTEXT_DIGEST)
            .unwrap();
        let native = crate::nvram_ownership::admit_launch(&bundle, Some(pending.identity.id.as_str()))
            .unwrap()
            .unwrap();

        let tools = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("../../SheepShaver/tools");
        let stub_engine = root.join("stub_engine.py");
        let python = crate::python_runtime::interpreter();
        let engine_script = format!(
            "#!{}\n\
import fcntl, os, pathlib, sys, time\n\
ctrl = pathlib.Path(os.environ['NS_APP_FD_TEST_CTRL'])\n\
fd = int(sys.argv[sys.argv.index('--nvram-transition-fd') + 1])\n\
fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)\n\
print('PowerPC CPU emulator by app-fd-custody-stub', flush=True)\n\
tmp = ctrl / 'engine.pid.tmp'\n\
tmp.write_text(str(os.getpid()))\n\
tmp.replace(ctrl / 'engine.pid')\n\
while not (ctrl / 'release').exists():\n    time.sleep(0.02)\n",
            python.display()
        );
        std::fs::write(&stub_engine, engine_script).unwrap();
        #[cfg(unix)]
        std::fs::set_permissions(&stub_engine, std::fs::Permissions::from_mode(0o755)).unwrap();

        // Delegate to the real `sheep` CLI while stubbing only asset/driver preflight
        // so the test runs offline without proprietary ROMs or host disks.
        let sheep_wrapper = root.join("sheep");
        let wrapper_script = format!(
            "#!{}\n\
import importlib.machinery, importlib.util, pathlib, sys, types\n\
from unittest import mock\n\
tools = pathlib.Path({tools})\n\
sys.path.insert(0, str(tools))\n\
spec = importlib.util.spec_from_loader('sheep_app_fd_cli', importlib.machinery.SourceFileLoader('sheep_app_fd_cli', str(tools / 'sheep')))\n\
cli = importlib.util.module_from_spec(spec)\n\
spec.loader.exec_module(cli)\n\
rom = pathlib.Path({rom})\n\
elf = pathlib.Path({elf})\n\
pf = types.SimpleNamespace(resolved={{'rom-newworld': rom, 'trampoline-elf': elf}})\n\
with mock.patch.object(cli, 'system_path', return_value=(pathlib.Path({system}), None)), \\\n\
     mock.patch.object(cli, 'select_boot_profile', side_effect=lambda _a, p, *_r: p), \\\n\
     mock.patch.object(cli, 'preflight_boot', return_value=pf), \\\n\
     mock.patch.object(cli, 'judge_launch_disks', return_value=None):\n    \
    sys.exit(cli.main(sys.argv[1:]))\n",
            python.display(),
            tools = serde_json::to_string(&tools).unwrap(),
            rom = serde_json::to_string(&rom).unwrap(),
            elf = serde_json::to_string(&elf).unwrap(),
            system = serde_json::to_string(&system).unwrap(),
        );
        std::fs::write(&sheep_wrapper, wrapper_script).unwrap();
        #[cfg(unix)]
        std::fs::set_permissions(&sheep_wrapper, std::fs::Permissions::from_mode(0o755)).unwrap();

        let mut cmd = build_native_newworld_command_with_transport(
            "boot",
            sheep_wrapper.to_str().unwrap(),
            stub_engine.to_str().unwrap(),
            None,
            None,
            Some(system.to_str().unwrap()),
            None,
            Some(&bundle),
            None,
            crate::vm::ConsoleTransport::Sdl3,
            "App FD Custody Test",
        )
        .unwrap();
        append_native_nvram_handoff(&mut cmd, &native, &lease).unwrap();
        cmd.env("NS_SLOTS_ROOT", &slots)
            .env("NS_BOOT_FLOCK_ROOT", root.join("boot-flock"))
            .env("NS_HOST_EXCLUSIVE_ROOT", root.join("host-ex"))
            .env("NS_SLOT_ALLOW_NO_DISK", "1")
            .env("NS_SLOT_CRASH_REPORT_WAIT", "0")
            .env("NS_APP_FD_TEST_CTRL", &ctrl)
            .stdout(Stdio::piped())
            .stderr(Stdio::piped());
        let expected_fd: i32 = cmd
            .get_args()
            .last()
            .unwrap()
            .to_string_lossy()
            .parse()
            .unwrap();

        let mut child = cmd.spawn().unwrap();
        drop(cmd);
        drop(lease);

        let root_pid = child.id();
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(15);
        while std::time::Instant::now() < deadline && !ctrl.join("engine.pid").exists() {
            if let Ok(Some(_)) = child.try_wait() {
                break;
            }
            std::thread::sleep(std::time::Duration::from_millis(20));
        }
        if !ctrl.join("engine.pid").exists() {
            let _ = child.kill();
            let out = child.wait_with_output().unwrap();
            panic!(
                "app stub engine did not start: status={:?}\nstdout:\n{}\nstderr:\n{}",
                out.status,
                String::from_utf8_lossy(&out.stdout),
                String::from_utf8_lossy(&out.stderr)
            );
        }
        let engine_pid: u32 = std::fs::read_to_string(ctrl.join("engine.pid"))
            .unwrap()
            .trim()
            .parse()
            .unwrap();

        // Collect all descendant PIDs of `root_pid` via `ps` + find `follow_bootlog`.
        let collect_tree = |root: u32| -> Vec<(u32, String)> {
            let out = std::process::Command::new("ps")
                .args(["-axo", "pid=,ppid=,stat="])
                .output()
                .unwrap();
            let mut by_ppid: std::collections::HashMap<u32, Vec<u32>> = std::collections::HashMap::new();
            let mut live: std::collections::HashSet<u32> = std::collections::HashSet::new();
            for line in String::from_utf8_lossy(&out.stdout).lines() {
                let mut parts = line.split_whitespace();
                let (Some(p), Some(pp), Some(st)) = (parts.next(), parts.next(), parts.next()) else {
                    continue;
                };
                if let (Ok(pid), Ok(ppid)) = (p.parse::<u32>(), pp.parse::<u32>()) {
                    if !st.starts_with('Z') {
                        live.insert(pid);
                        by_ppid.entry(ppid).or_default().push(pid);
                    }
                }
            }
            let mut pids = Vec::new();
            let mut queue = std::collections::VecDeque::from([root]);
            while let Some(cur) = queue.pop_front() {
                if live.contains(&cur) && !pids.contains(&cur) {
                    pids.push(cur);
                    if let Some(children) = by_ppid.get(&cur) {
                        queue.extend(children);
                    }
                }
            }
            pids.into_iter()
                .filter_map(|pid| {
                    let c = std::process::Command::new("ps")
                        .args(["-ww", "-p", &pid.to_string(), "-o", "command="])
                        .output()
                        .ok()?;
                    c.status
                        .success()
                        .then(|| (pid, String::from_utf8_lossy(&c.stdout).trim().to_string()))
                })
                .collect()
        };

        let mut follower_pid = None;
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(15);
        while std::time::Instant::now() < deadline {
            let tree = collect_tree(root_pid);
            if let Some((pid, _)) = tree
                .iter()
                .find(|(_, cmdline)| cmdline.contains(".follow-until") && cmdline.to_lowercase().contains("python"))
            {
                follower_pid = Some(*pid);
                break;
            }
            std::thread::sleep(std::time::Duration::from_millis(20));
        }
        let follower_pid = follower_pid.expect("app launch did not start follow_bootlog helper");

        // Positive & negative FD probe on every live PID in the app's launch tree.
        let tree = collect_tree(root_pid);
        let lock_meta = std::fs::metadata(bundle.join(".storage.lock")).unwrap();
        let mut holders: std::collections::BTreeMap<u32, Vec<i32>> = std::collections::BTreeMap::new();
        let pid_arg = tree
            .iter()
            .map(|(p, _)| p.to_string())
            .collect::<Vec<_>>()
            .join(",");
        let lsof_out = std::process::Command::new("lsof")
            .args(["-nP", "-p", &pid_arg, "-F", "pfn"])
            .output()
            .unwrap();
        let mut cur_pid = None;
        let mut cur_fd = None;
        for line in String::from_utf8_lossy(&lsof_out.stdout).lines() {
            if let Some(rest) = line.strip_prefix('p') {
                cur_pid = rest.parse::<u32>().ok();
                cur_fd = None;
            } else if let Some(rest) = line.strip_prefix('f') {
                cur_fd = rest.parse::<i32>().ok();
            } else if let Some(path) = line.strip_prefix('n') {
                if let (Some(pid), Some(fd)) = (cur_pid, cur_fd) {
                    if let Ok(m) = std::fs::metadata(path) {
                        if (m.dev(), m.ino()) == (lock_meta.dev(), lock_meta.ino()) {
                            holders.entry(pid).or_default().push(fd);
                        }
                    }
                }
            }
        }
        assert_eq!(holders.get(&engine_pid), Some(&vec![expected_fd]), "holders={holders:?} tree={tree:?}");
        assert_eq!(holders.len(), 1, "helpers/wrappers inherited .storage.lock FD: holders={holders:?} tree={tree:?}");
        assert!(crate::vm::StorageLock::acquire(&bundle).is_err(), "lock must be busy while engine runs");

        // Freeze follow_bootlog, let engine exit, prove lock is FREE while helper + wrappers stay alive.
        unsafe { libc::kill(follower_pid as libc::pid_t, libc::SIGSTOP) };
        std::fs::write(ctrl.join("release"), b"").unwrap();
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(15);
        while std::time::Instant::now() < deadline {
            let st = std::process::Command::new("ps")
                .args(["-o", "stat=", "-p", &engine_pid.to_string()])
                .output()
                .unwrap();
            let s = String::from_utf8_lossy(&st.stdout).trim().to_string();
            if s.is_empty() || s.starts_with('Z') {
                break;
            }
            std::thread::sleep(std::time::Duration::from_millis(20));
        }
        let live_after = collect_tree(root_pid);
        let follower_alive = live_after.iter().any(|(p, _)| *p == follower_pid);
        let lock_after_exit = crate::vm::StorageLock::acquire(&bundle);
        unsafe { libc::kill(follower_pid as libc::pid_t, libc::SIGCONT) };
        assert!(follower_alive, "paused follower exited prematurely: {live_after:?}");
        assert!(
            lock_after_exit.is_ok(),
            ".storage.lock stayed held after engine exit while helpers alive: {:?}; tree={live_after:?}",
            lock_after_exit.err()
        );
        drop(lock_after_exit);

        let status = child.wait().unwrap();
        assert!(status.success(), "app sheep wrapper failed with {status:?}");
        let _ = std::fs::remove_dir_all(&root);
        crate::manifest_store::test_fork_control_complete();
    }

    /// #2503/#3451: the manifest, not the caller's launch variables, decides the Virtual Memory
    /// variable, and what it decides reaches the emulator's command line.
    #[test]
    fn manifest_guest_virtual_memory_owns_the_forwarded_launch_variable() {
        // Absent in the manifest (every pre-#3451 Mac, including one whose user picked the old
        // Off, which was stored as absence) is Follow Mac OS: nothing is written, even when a
        // stale overlay from the old webview store still carries a value, so the emulator's own
        // scoped default applies.
        let follow = profile_from_json(serde_json::json!({}));
        assert_eq!(follow.guest_virtual_memory, None);
        for stale in ["0", "1"] {
            let mut vars = HashMap::from([
                ("NS_M18_GUEST_VM_OFF".to_string(), stale.to_string()),
                ("NS_M18_VECTOR_LANE".to_string(), "0".to_string()),
                ("NS_JIT_VERIFY".to_string(), "1".to_string()),
            ]);
            apply_guest_vm_env(follow.guest_virtual_memory, &mut vars);
            assert!(!vars.contains_key("NS_M18_GUEST_VM_OFF"), "stale {stale} survived");
            assert!(!vars.contains_key("NS_M18_VECTOR_LANE"));
            assert_eq!(vars.get("NS_JIT_VERIFY").map(String::as_str), Some("1"));
            assert!(!guest_vm_requested(Some(&vars)));
        }

        // An explicit Off writes NS_M18_GUEST_VM_OFF=1 (hybrid opt-out), overriding a stale On.
        let off = profile_from_json(serde_json::json!({ "guest_virtual_memory": false }));
        assert_eq!(off.guest_virtual_memory, Some(false));
        let mut vars = HashMap::from([("NS_M18_GUEST_VM_OFF".to_string(), "0".to_string())]);
        apply_guest_vm_env(off.guest_virtual_memory, &mut vars);
        assert_eq!(vars.get("NS_M18_GUEST_VM_OFF").map(String::as_str), Some("1"));
        assert!(!guest_vm_requested(Some(&vars)));
        let off_command = build_native_newworld_command(
            "boot",
            "/bundle/sheep",
            "/bin/SheepShaver",
            None,
            None,
            Some("/tmp/Test Mac.sheepvm/system.dsk"),
            None,
            Some(Path::new("/tmp/Test Mac.sheepvm")),
            Some(&vars),
        )
        .unwrap();
        let off_args: Vec<_> = off_command
            .get_args()
            .map(|arg| arg.to_string_lossy().into_owned())
            .collect();
        assert!(off_args.windows(2).any(|pair| pair == ["--setenv", "NS_M18_GUEST_VM_OFF=1"]));
        assert!(!off_args.iter().any(|arg| arg == "NS_M18_GUEST_VM_OFF=0"));

        // On writes NS_M18_GUEST_VM_OFF=0 (no longer the retired lane key, #2210), and the
        // NewWorld command forwards it to SheepShaver.
        let on = profile_from_json(serde_json::json!({ "guest_virtual_memory": true }));
        let mut vars = HashMap::new();
        apply_guest_vm_env(on.guest_virtual_memory, &mut vars);
        let command = build_native_newworld_command(
            "boot",
            "/bundle/sheep",
            "/bin/SheepShaver",
            None,
            None,
            Some("/tmp/Test Mac.sheepvm/system.dsk"),
            None,
            Some(Path::new("/tmp/Test Mac.sheepvm")),
            Some(&vars),
        )
        .unwrap();
        let args: Vec<_> = command
            .get_args()
            .map(|arg| arg.to_string_lossy().into_owned())
            .collect();
        assert!(args.windows(2).any(|pair| pair == ["--setenv", "NS_M18_GUEST_VM_OFF=0"]));
        assert!(!args.iter().any(|arg| arg.starts_with("NS_M18_VECTOR_LANE")));
        assert!(guest_vm_requested(Some(&vars)));

        // Follow Mac OS is serialised as absence, so writing a manifest never invents the key;
        // an explicit Off and On round-trip as booleans.
        let json = serde_json::to_value(&follow).unwrap();
        assert!(json.get("guest_virtual_memory").is_none());
        assert_eq!(serde_json::to_value(&off).unwrap()["guest_virtual_memory"], serde_json::json!(false));
        assert_eq!(serde_json::to_value(&on).unwrap()["guest_virtual_memory"], serde_json::json!(true));
    }

    /// #3451: the Settings/CLI values map to the three stored meanings; anything else is refused.
    #[test]
    fn guest_virtual_memory_values_parse_to_three_meanings() {
        assert_eq!(parse_guest_virtual_memory("auto"), Ok(None));
        assert_eq!(parse_guest_virtual_memory("on"), Ok(Some(true)));
        assert_eq!(parse_guest_virtual_memory("off"), Ok(Some(false)));
        for bad in ["", "true", "false", "On", "follow", "1", "0"] {
            assert!(parse_guest_virtual_memory(bad).is_err(), "{bad:?} must be refused");
        }
    }

    #[test]
    fn newworld_commands_forward_the_guest_vm_variable() {
        // (#2210: the old pair's NS_M18_VECTOR_LANE=0 half is retired.)
        let overlays = HashMap::from([
            ("NS_M18_GUEST_VM_OFF".to_string(), "0".to_string()),
        ]);
        let command = build_native_newworld_command(
            "boot",
            "/bundle/sheep",
            "/bin/SheepShaver",
            None,
            None,
            Some("/tmp/Test Mac.sheepvm/system.dsk"),
            None,
            Some(Path::new("/tmp/Test Mac.sheepvm")),
            Some(&overlays),
        )
        .unwrap();
        let args: Vec<_> = command
            .get_args()
            .map(|arg| arg.to_string_lossy().into_owned())
            .collect();
        assert!(args.windows(2).any(|pair| {
            pair == ["--setenv", "NS_M18_GUEST_VM_OFF=0"]
        }));
    }

    #[test]
    fn guest_vm_runtime_status_follows_the_guest_vm_variable() {
        // #2210: NS_M18_VECTOR_LANE is retired and no longer part of the request.
        assert!(!guest_vm_requested(None));
        assert!(!guest_vm_requested(Some(&HashMap::new())));
        assert!(!guest_vm_requested(Some(&HashMap::from([(
            "NS_M18_GUEST_VM_OFF".to_string(),
            "1".to_string(),
        )]))));
        assert!(guest_vm_requested(Some(&HashMap::from([(
            "NS_M18_GUEST_VM_OFF".to_string(),
            "0".to_string(),
        )]))));
        assert!(guest_vm_requested(Some(&HashMap::from([
            ("NS_M18_GUEST_VM_OFF".to_string(), "0".to_string()),
            ("NS_M18_VECTOR_LANE".to_string(), "1".to_string()),
        ]))));
    }

    #[test]
    fn shadow_publication_is_not_vm_activation_or_completion() {
        let mut status = GuestVmRuntimeStatus {
            run_id: 42,
            requested: true,
            ..GuestVmRuntimeStatus::default()
        };
        observe_vm_shadow_publication(&mut status, "[XLATE] VM-SHADOW DECLINED ea=003bb000");
        assert!(status.observed);
        assert_eq!(status.observation.as_deref(), Some("[XLATE] VM-SHADOW DECLINED"));
        observe_vm_shadow_publication(&mut status, "[NW-VM-PROVIDER] REFUSED after install");
        assert!(status.observed);
        assert_eq!(status.observation.as_deref(), Some("[XLATE] VM-SHADOW DECLINED"));
        assert_eq!(status.run_id, 42);
    }

    #[test]
    fn coherent_vmon_shadow_declined_is_observed_and_distinguished() {
        let mut status = GuestVmRuntimeStatus {
            run_id: 99,
            requested: true,
            ..GuestVmRuntimeStatus::default()
        };
        observe_vm_state(
            &mut status,
            "[VM-STATE] state=guest-controlled source=NS_M18_GUEST_VM_OFF=0 (#1897)",
        );
        assert!(!status.observed);
        assert_eq!(status.observation, None);

        // Non-matching, partial, retired Routed, and interlock lines must NOT mark VM publication observed.
        for non_match in [
            "",
            "[XLATE] ARMED lanes=interp,ijit,jit,hle",
            "[XLATE] VM-SHADOW",
            "[XLATE] VM-SHADOW DECLINE",
            "[XLATE] INTERLOCK VM-shadow publish attempted ea=003bb000",
            "[NW-VM-SHADOW] INSTALLED selector=56",
            "[NW-VM-SHADOW] REFUSED selector=56",
            "[NW-VM-SHADOW] INSTALL",
        ] {
            assert_eq!(
                vm_shadow_publication_receipt(non_match),
                None,
                "must reject non-matching line: {non_match:?}"
            );
            observe_vm_shadow_publication(&mut status, non_match);
            assert!(!status.observed, "must stay unobserved for {non_match:?}");
            assert_eq!(status.observation, None);
        }

        let coherent_line = "[XLATE] VM-SHADOW DECLINED ea=003bb000 pa=003bf000 pages=00000100 \
            -- guest map serves the VM heap; no host alias, no tail copy, provider seam skipped \
            (RAM at physical zero) (#2847 B-prime E2)";
        assert_eq!(
            vm_shadow_publication_receipt(coherent_line),
            Some("[XLATE] VM-SHADOW DECLINED")
        );
        observe_vm_shadow_publication(&mut status, coherent_line);
        assert!(status.observed);
        assert_eq!(
            status.observation.as_deref(),
            Some("[XLATE] VM-SHADOW DECLINED")
        );
        assert_eq!(status.vm_state.as_deref(), Some("guest-controlled"));
        assert_eq!(status.run_id, 99);

        // Subsequent unrelated or refusal lines must not erase the observation.
        observe_vm_shadow_publication(&mut status, "[XLATE] UPPER-RAM-VM-FAULT #1");
        assert!(status.observed);
        assert_eq!(
            status.observation.as_deref(),
            Some("[XLATE] VM-SHADOW DECLINED")
        );
    }

    #[test]
    fn vm_state_receipt_names_the_state_and_ignores_the_warning_block() {
        let mut status = GuestVmRuntimeStatus::default();
        observe_vm_state(&mut status, "[VM-STATE] ************************************");
        assert_eq!(status.vm_state, None);
        observe_vm_state(
            &mut status,
            "[VM-STATE] state=forced-zero source=default (NS_M18_GUEST_VM_OFF unset) (#1897)",
        );
        assert_eq!(status.vm_state.as_deref(), Some("forced-zero"));
        observe_vm_state(&mut status, "[VM-STATE] state=switched-off source=NS_M18_VM_OFF_VMOFFERR=1 (#1897)");
        assert_eq!(status.vm_state.as_deref(), Some("switched-off"));
    }

    /// #3451: the emulator's scoped default names its source as `default(...)`. Old and new
    /// receipt forms must yield the same state name, and the bracketed source text (which may
    /// itself contain `=`, `:` or spaces) must never leak into the state.
    #[test]
    fn vm_state_receipt_accepts_old_and_scoped_default_source_forms() {
        for (line, want) in [
            // Pre-#3451 forms.
            ("[VM-STATE] state=guest-controlled source=NS_M18_GUEST_VM_OFF=0 (#1897)", "guest-controlled"),
            ("[VM-STATE] state=hybrid source=default (NS_M18_GUEST_VM_OFF unset) (#1897)", "hybrid"),
            ("[VM-STATE] state=hybrid source=NS_M18_GUEST_VM_OFF=1 (#1897)", "hybrid"),
            // #3451 scoped-default forms.
            (
                "[VM-STATE] state=guest-controlled source=default(newworld v02.28 coherent ram=128MiB) (#1897)",
                "guest-controlled",
            ),
            ("[VM-STATE] state=guest-controlled source=default(...) (#1897)", "guest-controlled"),
            ("[VM-STATE] state=hybrid source=default(out-of-scope: ram=64MiB) (#1897)", "hybrid"),
            ("[VM-STATE] state=hybrid source=default(out-of-scope: rom=v02.27 state=routed) (#1897)", "hybrid"),
            ("[VM-STATE] state=hybrid source=default(out-of-scope: ...)", "hybrid"),
            // Prefixed by a slot or log timestamp.
            ("12:00:01 [VM-STATE] state=guest-controlled source=default(...)", "guest-controlled"),
        ] {
            let mut status = GuestVmRuntimeStatus::default();
            observe_vm_state(&mut status, line);
            assert_eq!(status.vm_state.as_deref(), Some(want), "{line}");
        }
        // The decline receipt and a line without `state=` leave the state as it was.
        let mut status = GuestVmRuntimeStatus::default();
        observe_vm_state(&mut status, "[VM-STATE] state=hybrid source=default(out-of-scope: ram=64MiB) (#1897)");
        observe_vm_state(&mut status, "[VM-STATE] decision=declined disk-asked-for-VM (#1897)");
        assert_eq!(status.vm_state.as_deref(), Some("hybrid"));
        observe_vm_state(&mut status, "[VM-STATE] state= source=default(...)");
        assert_eq!(status.vm_state.as_deref(), Some("hybrid"));
    }

    #[test]
    fn vm_state_policy_receipt_populates_pre_startvm_status_and_persists_across_state_and_restart() {
        for (line, want) in [
            (
                "[VM-STATE] policy=guest-controlled source=default(scope=exact-v02.28/coherent/256MiB) (#1897, #3451)",
                "guest-controlled",
            ),
            (
                "[VM-STATE] policy=hybrid source=default(out-of-scope: 64MiB) (#1897, #3451)",
                "hybrid",
            ),
            (
                "[VM-STATE] policy=guest-controlled source=NS_M18_GUEST_VM_OFF=0 default_here=guest-controlled (#1897, #3451)",
                "guest-controlled",
            ),
            (
                "[VM-STATE] policy=hybrid source=NS_M18_GUEST_VM_OFF=1 default_here=hybrid(out-of-scope: 64MiB) (#1897, #3451)",
                "hybrid",
            ),
            (
                "12:00:01 [VM-STATE] policy=guest-controlled source=default(...) (#1897, #3451)",
                "guest-controlled",
            ),
        ] {
            let mut status = GuestVmRuntimeStatus::default();
            observe_vm_state(&mut status, line);
            assert_eq!(status.vm_policy.as_deref(), Some(want), "{line}");
            assert_eq!(status.vm_state, None, "{line}");
        }

        // Empty or non-policy lines must not clear or populate vm_policy, and StartVM `state=`
        // later updates `vm_state` without discarding `vm_policy`.
        let mut status = GuestVmRuntimeStatus {
            run_id: 7,
            ..GuestVmRuntimeStatus::default()
        };
        observe_vm_state(
            &mut status,
            "[VM-STATE] policy=hybrid source=default(out-of-scope: 64MiB) (#1897, #3451)",
        );
        observe_vm_state(&mut status, "[VM-STATE] policy= source=default(...)");
        observe_vm_state(&mut status, "[VM-STATE] decision=declined disk-asked-for-VM (#1897)");
        observe_vm_state(&mut status, "[VM-STATE] ************************************");
        assert_eq!(status.vm_policy.as_deref(), Some("hybrid"));
        assert_eq!(status.vm_state, None);

        let serialized = serde_json::to_value(&status).unwrap();
        assert_eq!(serialized["vmPolicy"], "hybrid");
        assert_eq!(serialized["vmState"], serde_json::Value::Null);

        observe_vm_state(
            &mut status,
            "[VM-STATE] state=forced-zero source=NS_M18_VM_FORCED_ZERO=1 (#1897)",
        );
        assert_eq!(status.vm_policy.as_deref(), Some("hybrid"));
        assert_eq!(status.vm_state.as_deref(), Some("forced-zero"));
    }

    #[test]
    fn supervisor_run_ids_do_not_depend_on_the_wall_clock() {
        // A restart may occur in the same clock millisecond. The counter, rather than a display
        // timestamp, is what distinguishes its status replies from the previous process.
        let next = std::sync::atomic::AtomicU64::new(41);
        assert_eq!(allocate_supervisor_run_id(&next), 41);
        assert_eq!(allocate_supervisor_run_id(&next), 42);
    }

    #[test]
    fn observe_samepid_restart_allocates_from_next_run_id_and_resets_runtime_status() {
        let run_id = AtomicU64::new(10);
        let next_run_id = AtomicU64::new(25);
        let status = Mutex::new(GuestVmRuntimeStatus {
            run_id: 10,
            requested: true,
            observed: true,
            observation: Some("[XLATE] VM-SHADOW DECLINED".to_string()),
            vm_state: Some("guest-controlled".to_string()),
            vm_policy: Some("guest-controlled".to_string()),
        });
        let mut active_watch = super::shutdown_watch::ShutdownWatch::default();
        active_watch.requested_at_ms = Some(100_000);
        active_watch.power_key_sent = true;
        active_watch.dialog_cleared = true;
        active_watch.engine_after_request = 2;
        let watch = Mutex::new(active_watch);
        let mut witness = super::native_target::NativeTargetWitness::new(
            super::native_target::NativeTarget::MacOs922,
        );
        assert!(!witness.observe("[SYSV] osVersion=0x0922"));

        // Unrelated lines do not advance run_id or touch status, watch, or target witness
        assert!(!observe_samepid_restart(
            "[CUDA] authentic guest RESET acknowledged",
            &run_id,
            &next_run_id,
            &status,
            &watch,
            &mut witness,
            None,
            "test-mac",
        ));
        assert_eq!(run_id.load(Ordering::Acquire), 10);
        assert_eq!(next_run_id.load(Ordering::Relaxed), 25);
        assert!(status.lock().unwrap().observed);
        assert_ne!(*watch.lock().unwrap(), super::shutdown_watch::ShutdownWatch::default());

        // Authentic reset/rebind complete allocates from supervisor next_run_id
        assert!(observe_samepid_restart(
            "[RESTART] machine reset/rebind complete; host resources preserved",
            &run_id,
            &next_run_id,
            &status,
            &watch,
            &mut witness,
            None,
            "test-mac",
        ));
        assert_eq!(run_id.load(Ordering::Acquire), 25);
        assert_eq!(next_run_id.load(Ordering::Relaxed), 26);

        // Subsequent allocate_supervisor_run_id is strictly greater
        assert_eq!(allocate_supervisor_run_id(&next_run_id), 26);
        assert_eq!(next_run_id.load(Ordering::Relaxed), 27);

        let st = status.lock().unwrap();
        assert_eq!(st.run_id, 25);
        assert!(!st.observed);
        assert_eq!(st.observation, None);
        assert_eq!(st.vm_state, None);
        assert_eq!(st.vm_policy.as_deref(), Some("guest-controlled"));

        // Watch reset to clean default, and prior-gen SYSV does not satisfy fresh READY alone
        assert_eq!(*watch.lock().unwrap(), super::shutdown_watch::ShutdownWatch::default());
        assert!(!witness.observe("[READY] desktop settled"));
        assert!(witness.observe("[SYSV] osVersion=0x0922"));
    }

    #[test]
    fn observe_samepid_restart_resets_native_target_witness_partial_state() {
        let run_id = AtomicU64::new(1);
        let next_run_id = AtomicU64::new(2);
        let status = Mutex::new(GuestVmRuntimeStatus::default());
        let watch = Mutex::new(super::shutdown_watch::ShutdownWatch::default());
        let mut witness = super::native_target::NativeTargetWitness::new(
            super::native_target::NativeTarget::MacOs922,
        );
        // Pre-restart generation observed a matching SYSV then a wrong SYSV before restarting.
        assert!(!witness.observe("[SYSV] osVersion=0x0922"));
        assert!(!witness.observe("[SYSV] osVersion=0x0904"));

        assert!(observe_samepid_restart(
            "[RESTART] machine reset/rebind complete",
            &run_id,
            &next_run_id,
            &status,
            &watch,
            &mut witness,
            None,
            "test-mac",
        ));
        // Neither pre-restart 0922 nor wrong-version poison survives the restart boundary.
        assert!(!witness.observe("[READY] desktop settled"));
        assert!(witness.observe("[SYSV] osVersion=0x0922"));
    }

    #[test]
    fn guest_restart_refusal_rejects_oldworld_and_newclassic() {
        assert!(super::guest_restart_refusal(true, crate::system_architecture::COHERENT).is_ok());
        let oldworld = super::guest_restart_refusal(false, crate::system_architecture::COHERENT)
            .unwrap_err();
        assert!(oldworld.contains("Old World"), "{oldworld}");
        let newclassic = super::guest_restart_refusal(true, crate::system_architecture::NEWCLASSIC)
            .unwrap_err();
        assert!(newclassic.contains("New Classic"), "{newclassic}");
    }

    #[test]
    fn request_guest_restart_and_refresh_running_vms_handle_unsupported_and_exit70() {
        crate::manifest_store::test_run_isolated_fork_control(
            "main_tests::request_guest_restart_and_refresh_running_vms_handle_unsupported_and_exit70_isolated_worker",
        );
    }

    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn request_guest_restart_and_refresh_running_vms_handle_unsupported_and_exit70_isolated_worker() {
        let root = std::env::temp_dir().join(format!(
            "ns-restart-hardening-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        fs::create_dir_all(&root).unwrap();
        crate::vm::set_acceptance_vm_library(root.clone()).unwrap();

        let old_id = "old.sheepvm";
        let nc_id = "newclassic.sheepvm";
        let coh_id = "coherent.sheepvm";
        for id in [old_id, nc_id, coh_id, "missing-profile.sheepvm"] {
            fs::create_dir_all(root.join(id)).unwrap();
        }
        let profiles = vec![
            profile_from_json(serde_json::json!({
                "id": old_id, "name": "Old", "machine_target": "oldworld",
            })),
            profile_from_json(serde_json::json!({
                "id": nc_id, "name": "NC", "machine_target": "newworld",
                "system_architecture": "newclassic",
            })),
            profile_from_json(serde_json::json!({
                "id": coh_id, "name": "Coh", "machine_target": "newworld",
            })),
        ];
        fs::write(root.join("vms.json"), serde_json::to_vec(&profiles).unwrap()).unwrap();

        let state = AppState {
            running: Mutex::new(HashMap::new()),
            inspector: Arc::new(Mutex::new(HashMap::new())),
            next_run_id: Arc::new(AtomicU64::new(1)),
            su_offer_deferred: Mutex::new(HashSet::new()),
            writable_converged: Mutex::new(HashMap::new()),
            writable_converging: Arc::new(Mutex::new(HashSet::new())),
            last_focused_sdl3_vm_id: Arc::new(Mutex::new(None)),
            sleeping_vm_ids: Arc::new(Mutex::new(HashSet::new())),
            host_sleep_paused_vm_ids: Arc::new(Mutex::new(HashSet::new())),
            guest_settings_state: Arc::new(Mutex::new(crate::guest_settings::HostGuestSettingsState::default())),
            snapshot_ops_in_flight: Mutex::new(HashSet::new()),
            launches_in_flight: Mutex::new(HashSet::new()),
            stopped_ops_in_flight: Mutex::new(HashSet::new()),
            pending_app_quit: std::sync::atomic::AtomicBool::new(false),
            library_ready: std::sync::atomic::AtomicBool::new(false),
            app_quitting: std::sync::atomic::AtomicBool::new(false),
        };

        let make_running = |id: &str, managed_by_sheep: bool, cmd: &str, admitted: bool| {
            let mut child = std::process::Command::new("/bin/sh")
                .args(["-c", cmd])
                .spawn()
                .unwrap();
            if cmd.contains("exit 70") {
                let _ = child.wait();
            }
            let lease = crate::vm::lock_storage(id).unwrap();
            let mut queue = LaunchQueueState::default();
            if admitted {
                queue = crate::boot_admission::next_launch_queue(
                    &queue,
                    "[BOOT-ADMISSION] state=admitted waited_s=0",
                    0,
                )
                .unwrap();
            }
            RunningVm {
                child,
                startup_sound: None,
                console_transport: crate::vm::ConsoleTransport::Sdl3,
                launched_at_ms: 0,
                run_id: Arc::new(AtomicU64::new(1)),
                rpc: None,
                rpc_borrowed: false,
                managed_by_sheep,
                rom_selection: None,
                _companion: None,
                unclassic_disk_attached: false,
                guest_services: None,
                _storage_lock: lease,
                env_vars: None,
                resolved_machine_type: None,
                guest_vm_runtime_status: Arc::new(Mutex::new(GuestVmRuntimeStatus::default())),
                launch_queue: Arc::new(Mutex::new(queue)),
                shutdown_watch: Arc::new(Mutex::new(crate::shutdown_watch::ShutdownWatch::default())),
                thumbnail_stop: ThumbnailStopSignal::new(),
                reader_thread: None,
                event_thread: None,
                thumbnail_thread: None,
                printer_watcher: None,
                pending_restore_swap_guard: None,
            }
        };

        {
            let mut running = state.running.lock().unwrap();
            running.insert(old_id.into(), make_running(old_id, false, "sleep 5", true));
            running.insert(nc_id.into(), make_running(nc_id, true, "sleep 5", true));
            running.insert(coh_id.into(), make_running(coh_id, true, "exit 70", true));
            running.insert("missing-profile.sheepvm".into(), make_running("missing-profile.sheepvm", true, "sleep 5", true));
        }
        {
            let mut insp = state.inspector.lock().unwrap();
            let entry = insp.entry(coh_id.into()).or_default();
            entry.log_tail.push("[RESTART] FATAL: NewWorld producers failed to restart".into());
            entry.log_tail.push("[DUMP-DONE] exit=70".into());
        }

        let err_old = super::request_guest_restart_for_state(old_id, &state).unwrap_err();
        assert!(err_old.contains("Old World"), "{err_old}");
        let err_nc = super::request_guest_restart_for_state(nc_id, &state).unwrap_err();
        assert!(err_nc.contains("New Classic"), "{err_nc}");
        let err_missing = super::request_guest_restart_for_state("missing-profile.sheepvm", &state).unwrap_err();
        assert!(err_missing.contains("not found"), "{err_missing}");

        // Sleep helper exits immediately when waited? Reap coherent exit-70 and verify report,
        // then kill the sleeping stand-ins before drop/cleanup.
        let events = {
            let mut running = state.running.lock().unwrap();
            // Wait until coherent's already-exited child is observed by try_wait().
            let events = refresh_running_vms(&mut running, &state.inspector);
            assert!(!running.contains_key(coh_id));
            for id in [old_id, nc_id, "missing-profile.sheepvm"] {
                if let Some(mut rv) = running.remove(id) {
                    let _ = rv.child.kill();
                    let _ = rv.child.wait();
                }
            }
            events
        };

        assert_eq!(events.len(), 1);
        match &events[0] {
            VmLifecycleEvent::Stopped { id, code, admission_timed_out } => {
                assert_eq!(id, coh_id);
                assert_eq!(*code, Some(70));
                assert!(!admission_timed_out);
            }
        }
        let report = state
            .inspector
            .lock()
            .unwrap()
            .get(coh_id)
            .and_then(|s| s.admission_timeout.clone())
            .expect("post-admission exit 70 must populate inspector report");
        assert!(report.runtime_failed);
        assert!(report.restart_failed);
        assert!(!report.failed);
        assert_eq!(report.exit_code, Some(70));

        let _ = fs::remove_dir_all(&root);
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn fresh_installer_requires_922_unless_rom_is_explicit() {
        assert!(super::validate_fresh_installer_rom("v02.28", None).is_ok());
        for family in ["v02.24", "v02.27"] {
            for automatic in [None, Some("")] {
                let error = super::validate_fresh_installer_rom(family, automatic).unwrap_err();
                assert!(error.contains("Unsupported installer ROM"));
                assert!(error.contains(family));
            }
            assert!(super::validate_fresh_installer_rom(family, Some("/chosen/ROM")).is_ok());
        }
    }

    fn rom_receipt_fixture() -> super::RomLaunchReceipt {
        super::RomLaunchReceipt {
            supervisor_run_id: 7, automatic: true, launcher_pid: 10, launcher_uid: 1,
            launcher_birth: "fixture".into(), launched_at_ms: 100_000,
            selection: super::vm::MediaRom { path: "/cache/rom".into(), family: "v02.28".into(),
                asset: "rom-newworld-922".into(), sha256: "fixture".into(), md5: "fixture".into(),
                source_path: "/boot".into(), source_size: 8192, source_mtime_ns: 1,
                filesystem: "hfs".into(), catalog_path: "ROM".into(),
                partition_index: Some(6), partition_offset_bytes: Some(1024), partition_size_bytes: Some(4096) },
        }
    }

    #[test]
    fn media_rom_environment_rejects_partial_or_out_of_source_partition_geometry() {
        let original = rom_receipt_fixture().selection;
        assert!(super::media_rom_env(&original).is_ok());
        for field in 0..5 {
            let mut malformed = original.clone();
            match field {
                0 => malformed.partition_size_bytes = None,
                1 => malformed.partition_offset_bytes = None,
                2 => malformed.partition_index = Some(0),
                3 => malformed.partition_size_bytes = Some(original.source_size),
                _ => malformed.filesystem = "rom-file".into(),
            }
            assert!(super::media_rom_env(&malformed).is_err());
        }
        let mut historical = original;
        historical.partition_index = None;
        historical.partition_offset_bytes = None;
        historical.partition_size_bytes = None;
        assert!(super::media_rom_env(&historical).is_ok());
        let mut bare = historical.clone();
        bare.partition_offset_bytes = Some(0);
        bare.partition_size_bytes = Some(bare.source_size);
        assert!(super::media_rom_env(&bare).is_ok());
        historical.filesystem = "rom-file".into();
        assert!(super::media_rom_env(&historical).is_ok());
    }

    #[test]
    fn partition_provenance_requires_sector_geometry_and_literal_index_contract() {
        let original = rom_receipt_fixture().selection;
        for field in 0..6 {
            let mut invalid = original.clone();
            match field {
                0 => invalid.partition_offset_bytes = Some(1025),
                1 => invalid.partition_size_bytes = Some(4097),
                2 => invalid.partition_index = Some(4097),
                3 => invalid.partition_offset_bytes = Some(0),
                4 => { invalid.partition_index = None; invalid.partition_offset_bytes = Some(0); },
                _ => { invalid.partition_index = None; },
            }
            assert!(super::media_rom_env(&invalid).is_err());
        }
    }

    #[test]
    fn historical_live_automatic_receipt_needs_rediscovery_but_manual_stays_eligible() {
        let mut receipt = rom_receipt_fixture();
        assert!(super::validate_live_rom_receipt_selection(&receipt).is_ok());
        receipt.selection.partition_index = None;
        receipt.selection.partition_offset_bytes = None;
        receipt.selection.partition_size_bytes = None;
        assert!(super::validate_live_rom_receipt_selection(&receipt).unwrap_err().contains("Restart"));
        receipt.automatic = false;
        receipt.selection.filesystem = "rom-file".into();
        assert!(super::validate_live_rom_receipt_selection(&receipt).is_ok());
        receipt.selection.partition_size_bytes = Some(4096);
        assert!(super::validate_live_rom_receipt_selection(&receipt).is_err());
    }

    #[test]
    fn new_media_discovery_requires_geometry_and_matches_requested_apm_index() {
        let mut binding = rom_receipt_fixture().selection;
        assert!(super::validate_discovered_partition(&binding, Some(6)).is_ok());
        assert!(super::validate_discovered_partition(&binding, Some(7)).is_err());
        binding.partition_index = None;
        binding.partition_offset_bytes = Some(0);
        binding.partition_size_bytes = Some(binding.source_size);
        assert!(super::validate_discovered_partition(&binding, None).is_ok());
        assert!(super::validate_discovered_partition(&binding, Some(6)).is_err());
        binding.partition_offset_bytes = None;
        binding.partition_size_bytes = None;
        assert!(super::media_rom_env(&binding).is_ok());
        assert!(super::validate_discovered_partition(&binding, None).is_err());
    }

    #[test]
    fn launch_receipt_preserves_partition_provenance_and_loads_historical_records() {
        let receipt = rom_receipt_fixture();
        let mut encoded = serde_json::to_value(&receipt).unwrap();
        assert_eq!(encoded["selection"]["partition_index"], 6);
        assert_eq!(encoded["selection"]["partition_offset_bytes"], 1024);
        assert_eq!(encoded["selection"]["partition_size_bytes"], 4096);
        let decoded: super::RomLaunchReceipt = serde_json::from_value(encoded.clone()).unwrap();
        assert_eq!(decoded.selection.partition_index, Some(6));
        for field in ["partition_index", "partition_offset_bytes", "partition_size_bytes"] {
            encoded["selection"].as_object_mut().unwrap().remove(field);
        }
        let historical: super::RomLaunchReceipt = serde_json::from_value(encoded).unwrap();
        assert_eq!(historical.selection.partition_index, None);
        assert_eq!(historical.selection.partition_offset_bytes, None);
        assert_eq!(historical.selection.partition_size_bytes, None);
    }

    #[test]
    fn exact_rom_lease_refuses_wrong_peer_stale_partial_and_duplicate_runs() {
        let receipt = rom_receipt_fixture();
        let lease = "dry_run=0\nlabel=siliconsheep\nwrapper_pid=11\nemu_pid=12\nstart=100\nemu_start=101\nrundir=/tmp/run-current\nbinary=/emu\nenv=HOME=/exact/home NS_X=1 NS_SHEEP_ROM_NEWWORLD_922=/cache/rom\n";
        assert_eq!(super::exact_rom_lease(lease, "/exact/home", &receipt, 12).unwrap(),
            (11, 12, "/tmp/run-current".into()));
        assert!(super::exact_rom_lease(lease, "/exact/home", &receipt, 13).is_err());
        assert!(super::exact_rom_lease(lease, "/exact", &receipt, 12).is_err());
        for bad in [lease.replace("start=100\n", "start=99\n"),
                    lease.replace("emu_start=101\n", ""),
                    format!("{}emu_pid=12\n", lease),
                    lease.replace("rundir=/tmp/run-current", "rundir=relative"),
                    lease.replace("HOME=/exact/home", "OTHER_HOME=/exact/home"),
                    lease.replace("HOME=/exact/home", "HOME=/exact/home HOME=/exact/home")] {
            assert!(super::exact_rom_lease(&bad, "/exact/home", &receipt, 12).is_err(), "accepted {bad}");
        }
    }

    #[test]
    fn rom_lease_launch_refuses_wrong_rundir_record_and_duplicate_fields() {
        let lease = "dry_run=0\nlabel=siliconsheep\nbinary=/emu\nenv=HOME=/exact/home\n";
        assert!(super::rom_lease_launch_matches(lease, lease));
        for wrong in [lease.replace("/emu", "/other"), lease.replace("/exact/home", "/other/home"),
            lease.replace("dry_run=0", "dry_run=1"), format!("{}env=HOME=/exact/home\n", lease)] {
            assert!(!super::rom_lease_launch_matches(lease, &wrong));
        }
    }

    #[test]
    fn discovered_exact_candidate_families_keep_matching_product_contracts() {
        // HOST discovery-command output exercises the same parser used by automatic
        // media selection. It does not qualify a natural ROM/System pairing.
        for (asset, family, key, suffix) in [
            ("rom-newworld-921", "v02.24", "NS_SHEEP_ROM_NEWWORLD_921", "v0224"),
            ("rom-newworld", "v02.27", "NS_SHEEP_ROM_NEWWORLD", "v0227"),
            ("rom-newworld-881", "v02.27", "NS_SHEEP_ROM_NEWWORLD", "v0227"),
            ("rom-newworld-922", "v02.28", "NS_SHEEP_ROM_NEWWORLD_922", "v0228"),
            ("rom-newworld-922-1021", "v02.28", "NS_SHEEP_ROM_NEWWORLD_922", "v0228"),
        ] {
            let mut binding = rom_receipt_fixture().selection;
            binding.asset = asset.into(); binding.family = family.into();
            let mut command = super::Command::new("/bin/sh");
            command.args(["-c", "printf '%s' \"$1\"", "HOST-discovery", &serde_json::to_string(&binding).unwrap()]);
            let discovered = super::resolve_rom_command(command).unwrap();
            super::validate_discovered_partition(&discovered, Some(6)).unwrap();
            let vars = super::media_rom_env(&discovered).unwrap();
            assert_eq!(vars, HashMap::from([(key.into(), discovered.path.clone())]));
            for native in [true, false] {
                assert_eq!(super::selected_product_profile(native, Some(&vars)).unwrap(),
                           format!("newworld-{}-product-{}", if native { "native" } else { "legacy" }, suffix));
            }
            let mut wrong = discovered.clone(); wrong.family = "v02.13".into();
            assert!(super::media_rom_env(&wrong).is_err());
        }
    }

    #[test]
    fn rom_selection_env_refuses_other_supported_family_path_and_duplicate_keys() {
        let binding = rom_receipt_fixture().selection;
        let env = "HOME=/home with spaces NS_SHEEP_ROM_NEWWORLD_922=/cache/rom";
        assert!(super::rom_selection_matches_env(env, &binding));
        for bad in [env.replace("_922", ""), env.replace("/cache/rom", "/cache/another"),
            format!("{} NS_SHEEP_ROM_NEWWORLD_922=/cache/rom", env),
            format!("{} NS_SHEEP_ROM_UNKNOWN=/cache/rom", env),
            env.replace("NS_SHEEP_ROM", "FOONS_SHEEP_ROM")] {
            assert!(!super::rom_selection_matches_env(&bad, &binding), "accepted {bad}");
        }
        let mut wrong = binding.clone();
        wrong.family = "v02.27".into();
        assert!(!super::rom_selection_matches_env(env, &wrong));
    }

    #[test]
    fn rom_launch_receipt_refused_publication_preserves_previous_generation() {
        let path = std::env::temp_dir().join(format!("rom-receipt-{}-{}", std::process::id(),
            std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos()));
        fs::create_dir(&path).unwrap();
        fs::write(path.join("rom-source.json"), b"previous successful launch").unwrap();
        // An impossible PID cannot certify spawn success or overwrite a live receipt.
        assert!(super::publish_rom_launch_receipt(&path, u32::MAX, 100_000, 8, true,
            &rom_receipt_fixture().selection).is_err());
        assert_eq!(fs::read(path.join("rom-source.json")).unwrap(), b"previous successful launch");
        fs::remove_dir_all(path).unwrap();
    }

    #[test]
    fn managed_lease_matches_the_exact_vm_home() {
        let lease = "label=siliconsheep\nwrapper_pid=3131\nenv=FOO=1 HOME=/Users/Test/Application Support/SheepStation/VMs/Mac.sheepvm NS_X=1\nemu_pid=4242\n";
        assert_eq!(
            emulator_processes_from_lease(
                lease,
                "/Users/Test/Application Support/SheepStation/VMs/Mac.sheepvm",
            ),
            Some((3131, 4242))
        );
        assert_eq!(
            emulator_processes_from_lease(
                lease,
                "/Users/Test/Application Support/SheepStation/VMs/Mac",
            ),
            None
        );
    }

    // macOS ps comm reports the executable path; other Unix platforms may only
    // report a basename, so these controls do not claim cross-platform support.
    // Use a real native child: a shell script reports its interpreter through
    // ps, so it cannot certify matching a renamed executable's actual path.
    #[cfg(target_os = "macos")]
    struct ManagedIdentityFixture {
        dir: std::path::PathBuf,
        binary: std::path::PathBuf,
        child: std::process::Child,
    }

    #[cfg(target_os = "macos")]
    impl ManagedIdentityFixture {
        fn new(name: &str) -> Self {
            let nonce = std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos();
            let dir = std::env::temp_dir().join(format!(
                "managed identity {} {nonce}", std::process::id()));
            fs::create_dir(&dir).unwrap();
            let src = dir.join("stub.c");
            // Build a single-slice native Mach-O stub instead of copying /bin/sleep.
            // On macOS 27.0 (M5), /bin/sleep is a fat x86_64/arm64e/arm64e.x1 system
            // binary: executing an unsigned copy fails AMFI (SIGKILL Code Signature
            // Invalid) and triggers a NULL+8 SIGSEGV in syspolicyd
            // (Security::Universal::architecture), causing launchd to throttle
            // syspolicyd and deadlock WindowServer via tccd.
            fs::write(&src, "#include <unistd.h>\nint main(void) { sleep(60); return 0; }\n")
                .unwrap();
            let binary = dir.join(name);
            let cc = std::process::Command::new("cc")
                .arg(&src)
                .arg("-o")
                .arg(&binary)
                .output()
                .expect("failed to invoke cc for ManagedIdentityFixture stub");
            assert!(
                cc.status.success(),
                "cc failed building ManagedIdentityFixture stub: {}",
                String::from_utf8_lossy(&cc.stderr)
            );
            let _ = fs::remove_file(&src);
            let child = std::process::Command::new(&binary).spawn().unwrap();
            Self { dir, binary, child }
        }

        fn matches(&self, expected: &Path) -> bool {
            super::lease_emulator_identity_matches(
                &format!("binary={}\n", expected.display()), self.child.id())
        }
    }

    #[cfg(target_os = "macos")]
    impl Drop for ManagedIdentityFixture {
        fn drop(&mut self) {
            // Reap only this test's owned child, even when an assertion fails.
            let _ = self.child.kill();
            let _ = self.child.wait();
            let _ = fs::remove_dir_all(&self.dir);
        }
    }

    #[cfg(target_os = "macos")]
    #[test]
    fn managed_executable_identity_accepts_standard_and_renamed_builds() {
        for name in ["SheepShaver", "SheepShaver-qualified-e8cd", "Custom Emulator"] {
            let fixture = ManagedIdentityFixture::new(name);
            assert!(fixture.matches(&fixture.binary), "rejected {name}");
        }
    }

    #[cfg(target_os = "macos")]
    #[test]
    fn managed_executable_identity_rejects_another_path_with_same_basename() {
        let fixture = ManagedIdentityFixture::new("SheepShaver");
        let other_dir = fixture.dir.join("other");
        fs::create_dir(&other_dir).unwrap();
        let other = other_dir.join("SheepShaver");
        fs::copy(&fixture.binary, &other).unwrap();
        assert!(!fixture.matches(&other));
    }

    #[cfg(target_os = "macos")]
    #[test]
    fn managed_executable_identity_resolves_configured_symlinks() {
        let fixture = ManagedIdentityFixture::new("Custom Emulator");
        let alias = fixture.dir.join("configured alias");
        std::os::unix::fs::symlink(&fixture.binary, &alias).unwrap();
        assert!(fixture.matches(&alias));
    }

    #[cfg(target_os = "macos")]
    #[test]
    fn managed_executable_identity_refuses_missing_or_relative_paths() {
        let fixture = ManagedIdentityFixture::new("SheepShaver");
        assert!(!fixture.matches(&fixture.dir.join("missing")));
        assert!(!fixture.matches(Path::new("SheepShaver")));
        assert!(!fixture.matches(Path::new("")));
        assert!(!super::lease_emulator_identity_matches("", fixture.child.id()));
    }

    #[cfg(target_os = "macos")]
    #[test]
    fn managed_executable_identity_refuses_an_exited_process() {
        let mut fixture = ManagedIdentityFixture::new("SheepShaver-qualified-e8cd");
        fixture.child.kill().unwrap();
        fixture.child.wait().unwrap();
        assert!(!fixture.matches(&fixture.binary));
    }

    #[cfg(unix)]
    #[test]
    fn managed_process_lineage_accepts_descendants_not_unrelated_pids() {
        use super::process_is_descendant_of;

        let current = std::process::id();
        let parent = unsafe { libc::getppid() as u32 };
        assert!(process_is_descendant_of(current, current));
        assert!(process_is_descendant_of(current, parent));
        assert!(!process_is_descendant_of(parent, current));
    }

    #[test]
    fn mouse_grab_scale_validation_matches_emulator_range() {
        assert!(validate_vm_setting_value("mousegrabscale", "25").is_ok());
        assert!(validate_vm_setting_value("mousegrabscale", "150").is_ok());
        assert!(validate_vm_setting_value("mousegrabscale", "400").is_ok());
        assert!(validate_vm_setting_value("mousegrabscale", "24").is_err());
        assert!(validate_vm_setting_value("mousegrabscale", "401").is_err());
        assert!(validate_vm_setting_value("mousegrabscale", "fast").is_err());
        assert!(validate_vm_setting_value("frameskip", "anything").is_ok());
    }

    #[test]
    fn altivec_validation_accepts_true_or_false_only() {
        assert!(validate_vm_setting_value("altivec", "true").is_ok());
        assert!(validate_vm_setting_value("altivec", "false").is_ok());
        for bad in ["", "1", "0", "yes", "TRUE", "False", "auto"] {
            let err = validate_vm_setting_value("altivec", bad)
                .expect_err(&format!("altivec={bad:?} must be refused"));
            assert!(
                err.contains("'true'") && err.contains("'false'"),
                "unexpected error for {bad:?}: {err}"
            );
        }
        assert!(!crate::vm::is_newworld_profile_owned_pref("altivec"));
    }

    #[test]
    fn cpuclock_validation_and_policy_match_emulator_range() {
        assert!(validate_vm_setting_value("cpuclock", "").is_ok());
        assert!(validate_vm_setting_value("cpuclock", "0").is_ok());
        assert!(validate_vm_setting_value("cpuclock", "100").is_ok());
        assert!(validate_vm_setting_value("cpuclock", "400").is_ok());
        assert!(validate_vm_setting_value("cpuclock", "900").is_ok());
        assert!(validate_vm_setting_value("cpuclock", "2000").is_ok());
        for bad in ["99", "2001", "-100", "fast", "900M"] {
            assert!(
                validate_vm_setting_value("cpuclock", bad).is_err(),
                "cpuclock={bad:?} must be refused"
            );
        }
        assert!(!crate::vm::is_newworld_profile_owned_pref("cpuclock"));

        let mut pf = crate::prefs::PrefsFile::parse("cpuclock 400\ncpuclock 500\n");
        apply_vm_setting_policy(&mut pf, "newworld", "cpuclock", "733");
        let reparsed = crate::prefs::PrefsFile::parse(&pf.serialize());
        assert_eq!(reparsed.get_all("cpuclock"), vec!["733"]);

        apply_vm_setting_policy(&mut pf, "newworld", "cpuclock", "");
        let cleared = crate::prefs::PrefsFile::parse(&pf.serialize());
        assert!(cleared.get_all("cpuclock").is_empty());

        apply_vm_setting_policy(&mut pf, "newworld", "cpuclock", "400");
        apply_vm_setting_policy(&mut pf, "newworld", "cpuclock", "0");
        assert!(crate::prefs::PrefsFile::parse(&pf.serialize()).get_all("cpuclock").is_empty());
    }

    #[test]
    fn cpuspeed_validation_and_policy_match_pacer_range() {
        assert!(validate_vm_setting_value("cpuspeed", "").is_ok());
        assert!(validate_vm_setting_value("cpuspeed", "1").is_ok());
        assert!(validate_vm_setting_value("cpuspeed", "25").is_ok());
        assert!(validate_vm_setting_value("cpuspeed", "100").is_ok());
        for bad in ["0", "101", "-5", "fast", "50%"] {
            assert!(
                validate_vm_setting_value("cpuspeed", bad).is_err(),
                "cpuspeed={bad:?} must be refused"
            );
        }
        assert!(!crate::vm::is_newworld_profile_owned_pref("cpuspeed"));

        let mut pf = crate::prefs::PrefsFile::parse("cpuspeed 50\ncpuspeed 25\n");
        apply_vm_setting_policy(&mut pf, "newworld", "cpuspeed", "40");
        let reparsed = crate::prefs::PrefsFile::parse(&pf.serialize());
        assert_eq!(reparsed.get_all("cpuspeed"), vec!["40"]);

        apply_vm_setting_policy(&mut pf, "newworld", "cpuspeed", "100");
        assert!(crate::prefs::PrefsFile::parse(&pf.serialize()).get_all("cpuspeed").is_empty());

        apply_vm_setting_policy(&mut pf, "newworld", "cpuspeed", "25");
        apply_vm_setting_policy(&mut pf, "newworld", "cpuspeed", "");
        assert!(crate::prefs::PrefsFile::parse(&pf.serialize()).get_all("cpuspeed").is_empty());
    }

    #[test]
    fn disk_transfer_mode_env_maps_all_modes_and_scrubs_stale_overlays() {
        let mut vars = HashMap::new();
        vars.insert(super::ATA_DISK_DMA_ENV.to_string(), "1".to_string());
        vars.insert(super::ATAPI_DMA_ENV.to_string(), "0".to_string());
        vars.insert("NS_JIT_VERIFY".to_string(), "1".to_string());

        // Automatic (None / Some("auto")) scrubs both keys so emulator defaults apply.
        super::apply_disk_transfer_mode_env(true, None, &mut vars).unwrap();
        assert!(!vars.contains_key(super::ATA_DISK_DMA_ENV));
        assert!(!vars.contains_key(super::ATAPI_DMA_ENV));
        assert_eq!(vars.get("NS_JIT_VERIFY").map(String::as_str), Some("1"));

        // Full DMA sets both fixed-disk MWDMA and ATAPI CD-ROM DMA to 1.
        super::apply_disk_transfer_mode_env(true, Some("dma"), &mut vars).unwrap();
        assert_eq!(vars.get(super::ATA_DISK_DMA_ENV).map(String::as_str), Some("1"));
        assert_eq!(vars.get(super::ATAPI_DMA_ENV).map(String::as_str), Some("1"));

        // Mixed CD-ROM DMA sets disk PIO (0) and CD-ROM DMA (1).
        super::apply_disk_transfer_mode_env(true, Some("cd-dma"), &mut vars).unwrap();
        assert_eq!(vars.get(super::ATA_DISK_DMA_ENV).map(String::as_str), Some("0"));
        assert_eq!(vars.get(super::ATAPI_DMA_ENV).map(String::as_str), Some("1"));

        // Compatibility PIO forces both to 0.
        super::apply_disk_transfer_mode_env(true, Some("pio"), &mut vars).unwrap();
        assert_eq!(vars.get(super::ATA_DISK_DMA_ENV).map(String::as_str), Some("0"));
        assert_eq!(vars.get(super::ATAPI_DMA_ENV).map(String::as_str), Some("0"));

        // Old World / New Classic scrubs both keys regardless of stored mode.
        super::apply_disk_transfer_mode_env(false, Some("dma"), &mut vars).unwrap();
        assert!(!vars.contains_key(super::ATA_DISK_DMA_ENV));
        assert!(!vars.contains_key(super::ATAPI_DMA_ENV));

        // Unknown values fail closed.
        assert!(super::apply_disk_transfer_mode_env(true, Some("udma66"), &mut vars).is_err());
    }

    #[test]
    fn update_vm_setting_validates_and_persists_altivec_for_newworld_and_newclassic() {
        crate::manifest_store::test_run_isolated_fork_control(
            "main_tests::update_vm_setting_validates_and_persists_altivec_for_newworld_and_newclassic_isolated_worker",
        );
    }

    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn update_vm_setting_validates_and_persists_altivec_for_newworld_and_newclassic_isolated_worker() {
        let root = std::env::temp_dir().join(format!(
            "ns-altivec-setting-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        let nw_id = "newworld.sheepvm";
        let nc_id = "newclassic.sheepvm";
        for id in [nw_id, nc_id] {
            let bundle = root.join(id);
            fs::create_dir_all(&bundle).unwrap();
            fs::write(bundle.join("prefs"), "machine newworld\nramsize 256M\n").unwrap();
        }
        crate::vm::set_acceptance_vm_library(root.clone()).unwrap();
        let profiles = vec![
            profile_from_json(serde_json::json!({
                "id": nw_id,
                "name": "Coherent NewWorld",
                "machine_target": "newworld",
            })),
            profile_from_json(serde_json::json!({
                "id": nc_id,
                "name": "New Classic",
                "machine_target": "newworld",
                "system_architecture": "newclassic",
            })),
        ];
        fs::write(
            root.join("vms.json"),
            serde_json::to_vec(&profiles).unwrap(),
        )
        .unwrap();

        let state = AppState {
            running: Mutex::new(HashMap::new()),
            inspector: Arc::new(Mutex::new(HashMap::new())),
            next_run_id: Arc::new(AtomicU64::new(1)),
            su_offer_deferred: Mutex::new(HashSet::new()),
            writable_converged: Mutex::new(HashMap::new()),
            writable_converging: Arc::new(Mutex::new(HashSet::new())),
            last_focused_sdl3_vm_id: Arc::new(Mutex::new(None)),
            sleeping_vm_ids: Arc::new(Mutex::new(HashSet::new())),
            host_sleep_paused_vm_ids: Arc::new(Mutex::new(HashSet::new())),
            guest_settings_state: Arc::new(Mutex::new(crate::guest_settings::HostGuestSettingsState::default())),
            snapshot_ops_in_flight: Mutex::new(HashSet::new()),
            launches_in_flight: Mutex::new(HashSet::new()),
            stopped_ops_in_flight: Mutex::new(HashSet::new()),
            pending_app_quit: std::sync::atomic::AtomicBool::new(false),
            library_ready: std::sync::atomic::AtomicBool::new(false),
            app_quitting: std::sync::atomic::AtomicBool::new(false),
        };

        for id in [nw_id, nc_id] {
            let err = update_vm_setting_for_state(id, "altivec", "bogus", &state).unwrap_err();
            assert!(err.contains("'true'") && err.contains("'false'"), "{err}");
            assert_eq!(
                crate::prefs::load_prefs(&root.join(id).join("prefs"))
                    .unwrap()
                    .get("altivec"),
                None
            );

            update_vm_setting_for_state(id, "altivec", "false", &state).unwrap();
            crate::vm::enforce_newworld_prefs_file(id).unwrap();
            assert_eq!(
                crate::prefs::load_prefs(&root.join(id).join("prefs"))
                    .unwrap()
                    .get("altivec"),
                Some("false"),
                "launch normalization must preserve altivec=false for {id}"
            );

            update_vm_setting_for_state(id, "altivec", "true", &state).unwrap();
            crate::vm::enforce_newworld_prefs_file(id).unwrap();
            assert_eq!(
                crate::prefs::load_prefs(&root.join(id).join("prefs"))
                    .unwrap()
                    .get("altivec"),
                Some("true"),
                "launch normalization must preserve altivec=true for {id}"
            );
        }

        // Running Mac refuses altivec edits cleanly without changing prefs.
        let child = std::process::Command::new("/bin/sh")
            .args(["-c", "exit 0"])
            .spawn()
            .unwrap();
        let lease = crate::vm::lock_storage(nw_id).unwrap();
        state.running.lock().unwrap().insert(
            nw_id.to_string(),
            RunningVm {
                child,
                startup_sound: None,
                console_transport: crate::vm::ConsoleTransport::Sdl3,
                launched_at_ms: 0,
                run_id: Arc::new(AtomicU64::new(1)),
                rpc: None,
                rpc_borrowed: false,
                managed_by_sheep: false,
                rom_selection: None,
                _companion: None,
                unclassic_disk_attached: false,
                guest_services: None,
                _storage_lock: lease,
                env_vars: None,
                resolved_machine_type: None,
                guest_vm_runtime_status: Arc::new(Mutex::new(GuestVmRuntimeStatus::default())),
                launch_queue: Arc::new(Mutex::new(LaunchQueueState::default())),
                shutdown_watch: Arc::new(Mutex::new(crate::shutdown_watch::ShutdownWatch::default())),
                thumbnail_stop: ThumbnailStopSignal::new(),
                reader_thread: None,
                event_thread: None,
                thumbnail_thread: None,
                printer_watcher: None,
                pending_restore_swap_guard: None,
            },
        );
        let running_err = update_vm_setting_for_state(nw_id, "altivec", "false", &state).unwrap_err();
        assert!(running_err.contains("Shut down this Mac"), "{running_err}");
        assert_eq!(
            crate::prefs::load_prefs(&root.join(nw_id).join("prefs"))
                .unwrap()
                .get("altivec"),
            Some("true")
        );

        let mut rv = state.running.lock().unwrap().remove(nw_id).unwrap();
        let _ = rv.child.wait();
        drop(rv);
        let _ = fs::remove_dir_all(&root);
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn shared_folder_preflight_requires_a_writable_directory_and_cleans_its_probe() {
        let root = std::env::temp_dir().join(format!(
            "siliconsheep-shared-folder-test-{}",
            std::process::id()
        ));
        let _ = std::fs::remove_dir_all(&root);
        std::fs::create_dir_all(&root).unwrap();
        let canonical = preflight_shared_folder(&root).unwrap();
        assert_eq!(canonical, root.canonicalize().unwrap());
        assert_eq!(std::fs::read_dir(&root).unwrap().count(), 0);

        let file = root.join("not-a-directory");
        std::fs::write(&file, b"x").unwrap();
        assert!(preflight_shared_folder(&file)
            .unwrap_err()
            .contains("is not a directory"));
        assert!(preflight_shared_folder(&root.join("missing"))
            .unwrap_err()
            .contains("missing or inaccessible"));
        std::fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    fn shared_folder_path_limit_reserves_guest_child_headroom() {
        assert_eq!(EXTFS_MAX_PATH_BYTES, 1024);
        assert!(EXTFS_GUEST_CHILD_HEADROOM >= 32);
    }

    #[test]
    fn shared_folder_changes_are_rejected_while_the_vm_is_running() {
        assert!(ensure_shared_folder_change_allowed(false).is_ok());
        assert_eq!(
            ensure_shared_folder_change_allowed(true).unwrap_err(),
            "Shut down this Mac before changing its shared folder."
        );
    }

    #[test]
    fn guest_inbox_requires_all_shared_folders_disconnected() {
        use super::guest_inbox_shares_disconnected as allowed;
        use crate::prefs::PrefsFile;
        for primary in ["false", "/dev/null"] {
            let base = format!("extfs {primary}\n");
            assert!(allowed(&PrefsFile::parse(&base)));
            for root in ["/tmp/shared", "ro:Docs=/tmp/docs", "invalid"] {
                assert!(!allowed(&PrefsFile::parse(&format!("{base}extfs_root {root}\n"))));
            }
        }
        assert!(!allowed(&PrefsFile::parse("extfs /tmp/shared\n")));
        assert!(!allowed(&PrefsFile::parse("")));
    }

    #[test]
    fn extfs_root_spec_parses_formats_and_allows_readonly_preflight() {
        assert_eq!(
            super::parse_extfs_root_spec("/Users/example/Docs"),
            Some((None, "/Users/example/Docs".to_string(), false))
        );
        assert_eq!(
            super::parse_extfs_root_spec("ro:/Users/example/Music"),
            Some((None, "/Users/example/Music".to_string(), true))
        );
        assert_eq!(
            super::parse_extfs_root_spec("ro:Archive=/Users/example/Old"),
            Some((Some("Archive".to_string()), "/Users/example/Old".to_string(), true))
        );
        assert_eq!(super::parse_extfs_root_spec("relative/path"), None);
        assert_eq!(
            super::format_extfs_root_spec(Path::new("/tmp/a"), Some("Work:Dir=1"), true).unwrap(),
            "ro:Work-Dir-1=/tmp/a"
        );

        let dir = std::env::temp_dir().join(format!(
            "siliconsheep-extfs-ro-test-{}",
            std::process::id()
        ));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let canonical = super::preflight_shared_folder_with_mode(&dir, true).unwrap();
        assert_eq!(canonical, dir.canonicalize().unwrap());

        // Borrowed StorageLock path (matching with_vm_storage_lease while running):
        let vm_id = format!("extfs-root-lease-test-{}", std::process::id());
        let vm_dir = crate::vm::vm_dir_for(&vm_id);
        let _ = std::fs::remove_dir_all(&vm_dir);
        std::fs::create_dir_all(&vm_dir).unwrap();
        std::fs::write(vm_dir.join("prefs"), "").unwrap();
        let lock = crate::vm::lock_storage(&vm_id).unwrap();
        let (added_canon, added_spec) = super::add_shared_folder_root_prefs_impl(
            &vm_id,
            &dir,
            Some("Archive"),
            true,
            &lock,
        )
        .unwrap();
        assert_eq!(added_canon, canonical.to_string_lossy());
        assert!(added_spec.starts_with("ro:Archive="));
        let pf = crate::prefs::load_prefs(&vm_dir.join("prefs")).unwrap();
        assert_eq!(pf.get_all("extfs_root"), vec![added_spec.as_str()]);
        super::remove_shared_folder_root_prefs_impl(&vm_id, &added_canon, &lock).unwrap();
        let pf_after = crate::prefs::load_prefs(&vm_dir.join("prefs")).unwrap();
        assert!(pf_after.get_all("extfs_root").is_empty());
        drop(lock);
        let _ = std::fs::remove_dir_all(&vm_dir);
        std::fs::remove_dir_all(&dir).unwrap();
    }

    fn handed_over_test_volume() -> crate::vm::WritableVolume {
        crate::vm::WritableVolume {
            path: "/tmp/work.dsk".to_string(),
            kind: crate::vm::WRITABLE_VOLUME_WORK_DISK.to_string(),
            label: "Work Disk".to_string(),
            read_only: false,
            attach_at_start: false,
            handover_dir: Some("/tmp/handover".to_string()),
            retained_handover_dir: None,
            retained_baseline_sha256: None,
            host_ownership_uncertain: false,
            source_path: None,
            source_sha256: None,
            bytes: 1024,
            session_only: false,
        }
    }

    #[test]
    fn name_refusal_closes_before_restoring_guest_ownership_and_preserves_the_folder() {
        let events = std::rc::Rc::new(std::cell::RefCell::new(Vec::new()));
        let mut record = handed_over_test_volume();
        let close_events = events.clone();
        let persist_events = events.clone();
        let result = crate::recover_refused_put_back(
            &mut record,
            "/tmp/work.dsk",
            std::path::Path::new("/tmp/handover"),
            "bad character",
            "baseline-sha256",
            move || {
                close_events.borrow_mut().push("close");
                Ok(None)
            },
            move |updated: &crate::vm::WritableVolume| {
                assert!(!updated.is_handed_over());
                assert_eq!(
                    updated.retained_handover_dir.as_deref(),
                    Some("/tmp/handover")
                );
                persist_events.borrow_mut().push("persist");
                Ok(())
            },
        )
        .unwrap();
        assert_eq!(&*events.borrow(), &["persist", "close"]);
        assert_eq!(result.outcome, crate::volumes::OUTCOME_NAME_REFUSED);
        assert_eq!(result.folder.as_deref(), Some("/tmp/handover"));
    }

    #[test]
    fn failed_re_presentation_remains_durably_retryable_without_active_host_ownership() {
        let mut record = handed_over_test_volume();
        let result = crate::recover_refused_put_back(
            &mut record,
            "/tmp/work.dsk",
            std::path::Path::new("/tmp/handover"),
            "bad character",
            "baseline-sha256",
            || {
                Ok(Some(crate::volumes::VolumeStatus {
                    outcome: crate::volumes::OUTCOME_TIMEOUT.to_string(),
                    error: Some("timed out".to_string()),
                    ..Default::default()
                }))
            },
            |_| Ok(()),
        )
        .unwrap();
        assert!(!record.is_handed_over());
        assert_eq!(
            record.retained_handover_dir.as_deref(),
            Some("/tmp/handover")
        );
        assert_eq!(
            result.outcome,
            crate::volumes::OUTCOME_NAME_REFUSED_REPRESENT_FAILED
        );
        assert!(result.message.contains("will be offered again"));
    }

    #[test]
    fn re_presentation_transport_failure_is_a_distinct_fail_closed_result() {
        let mut record = handed_over_test_volume();
        let result = crate::recover_refused_put_back(
            &mut record,
            "/tmp/work.dsk",
            std::path::Path::new("/tmp/handover"),
            "bad character",
            "baseline-sha256",
            || Err("RPC connection lost".to_string()),
            |_| Ok(()),
        )
        .unwrap();
        assert!(!record.is_handed_over());
        assert_eq!(
            record.retained_handover_dir.as_deref(),
            Some("/tmp/handover")
        );
        assert_eq!(
            result.outcome,
            crate::volumes::OUTCOME_NAME_REFUSED_REPRESENT_FAILED
        );
        assert!(result.message.contains("RPC connection lost"));
    }

    #[test]
    fn persistence_failure_prevents_re_presentation_and_keeps_durable_host_ownership() {
        let mut record = handed_over_test_volume();
        let close_called = std::cell::Cell::new(false);
        let error = crate::recover_refused_put_back(
            &mut record,
            "/tmp/work.dsk",
            std::path::Path::new("/tmp/handover"),
            "bad character",
            "baseline-sha256",
            || {
                close_called.set(true);
                Ok(None)
            },
            |_| Err(crate::manifest_store::CommitError::BeforePublish("injected manifest persistence failure".into())),
        )
        .unwrap_err();
        assert!(error.contains("injected manifest persistence failure"));
        assert!(
            !close_called.get(),
            "the guest must not receive a disk whose durable ownership transition failed"
        );
        assert!(record.is_handed_over());
        assert!(record.retained_handover_dir.is_none());
    }

    #[test]
    fn retained_recovery_blocks_direct_add_files_and_baseline_drift_before_mutation() {
        let root = std::env::temp_dir().join(format!(
            "siliconsheep-retained-baseline-{}",
            std::process::id()
        ));
        let _ = std::fs::remove_dir_all(&root);
        std::fs::create_dir_all(&root).unwrap();
        let disk = root.join("work.dsk");
        std::fs::write(&disk, b"guest baseline").unwrap();
        let mut record = handed_over_test_volume();
        record.path = disk.to_string_lossy().into_owned();
        record.handover_dir = None;
        record.retained_handover_dir = Some(root.join("saved").to_string_lossy().into_owned());
        record.retained_baseline_sha256 = Some(crate::vm::disk_sha256(&disk).unwrap());

        assert!(crate::ensure_drop_allowed(&record)
            .unwrap_err()
            .contains("saved host changes"));
        assert!(crate::verify_retained_baseline(&record, &disk).is_ok());
        std::fs::write(&disk, b"guest changed after re-presentation").unwrap();
        let before_retry = std::fs::read(&disk).unwrap();
        assert!(crate::verify_retained_baseline(&record, &disk)
            .unwrap_err()
            .contains("refused before any disk mutation"));
        assert_eq!(std::fs::read(&disk).unwrap(), before_retry);
        let _ = std::fs::remove_dir_all(&root);
    }

    #[test]
    fn ui_acceptance_requires_the_exact_isolated_library_shape() {
        let normal = vec!["silicon-sheep".to_string()];
        assert_eq!(parse_ui_acceptance_library(&normal).unwrap(), None);

        let valid = [
            "silicon-sheep",
            "--ui-acceptance",
            "--library",
            "/tmp/ui-vms",
        ]
        .map(str::to_string);
        assert_eq!(
            parse_ui_acceptance_library(&valid).unwrap(),
            Some("/tmp/ui-vms")
        );

        for invalid in [
            vec!["silicon-sheep", "--ui-acceptance"],
            vec!["silicon-sheep", "--ui-acceptance", "/tmp/ui-vms"],
            vec![
                "silicon-sheep",
                "--ui-acceptance",
                "--library",
                "/tmp/ui-vms",
                "extra",
            ],
        ] {
            let invalid = invalid.into_iter().map(str::to_string).collect::<Vec<_>>();
            assert!(parse_ui_acceptance_library(&invalid).is_err());
        }
    }

    fn write_minimal_native_hfsplus_image(path: &Path) {
        let mut image = vec![0u8; 6 * 512];
        // Block 0: Driver Descriptor Map ("ER", 512-byte blocks, 6 total blocks).
        image[0..2].copy_from_slice(b"ER");
        image[2..4].copy_from_slice(&512u16.to_be_bytes());
        image[4..8].copy_from_slice(&6u32.to_be_bytes());
        // Block 1: APM partition 1 (Apple_partition_map self-entry).
        let p1 = 512;
        image[p1..p1 + 2].copy_from_slice(b"PM");
        image[p1 + 4..p1 + 8].copy_from_slice(&2u32.to_be_bytes());
        image[p1 + 8..p1 + 12].copy_from_slice(&1u32.to_be_bytes());
        image[p1 + 12..p1 + 16].copy_from_slice(&2u32.to_be_bytes());
        image[p1 + 48..p1 + 48 + b"Apple_partition_map".len()]
            .copy_from_slice(b"Apple_partition_map");
        // Block 2: APM partition 2 (writable Apple_HFS at blocks 3..6).
        let p2 = 2 * 512;
        image[p2..p2 + 2].copy_from_slice(b"PM");
        image[p2 + 4..p2 + 8].copy_from_slice(&2u32.to_be_bytes());
        image[p2 + 8..p2 + 12].copy_from_slice(&3u32.to_be_bytes());
        image[p2 + 12..p2 + 16].copy_from_slice(&3u32.to_be_bytes());
        image[p2 + 48..p2 + 48 + b"Apple_HFS".len()].copy_from_slice(b"Apple_HFS");
        image[p2 + 0x58..p2 + 0x5c].copy_from_slice(&0x20u32.to_be_bytes());
        // Block 5 (start + 2): minimal non-journaled HFS+ volume header ("H+").
        let vh = (3 + 2) * 512;
        image[vh..vh + 2].copy_from_slice(b"H+");
        fs::write(path, image).unwrap();
    }

    #[test]
    fn gui_launch_arms_writable_volumes_for_get_writable_volumes() {
        let raw_root = std::env::temp_dir().join(format!(
            "siliconsheep-armed-volumes-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        fs::create_dir_all(&raw_root).unwrap();
        let root = raw_root.canonicalize().unwrap();
        let lib_dir = root.join("library");
        let tools_dir = root.join("tools");
        fs::create_dir_all(&lib_dir).unwrap();
        fs::create_dir_all(&tools_dir).unwrap();

        let helper_src = Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("../../SheepShaver/tools/native-hfsplus.py");
        fs::copy(&helper_src, tools_dir.join("native-hfsplus.py")).unwrap();

        let armed_dir = lib_dir.join("armed-work.sheepvm");
        let armed_vols = armed_dir.join("volumes");
        let armed_combined = armed_dir.join("combined.dsk");
        let armed_work = armed_vols.join("work.dsk");
        fs::create_dir_all(&armed_vols).unwrap();
        fs::write(&armed_combined, b"combined").unwrap();
        write_minimal_native_hfsplus_image(&armed_work);
        fs::write(
            armed_dir.join("prefs"),
            "vncserver false\nnosound true\nramsize 268435456\n",
        )
        .unwrap();

        let handed_dir = lib_dir.join("handed-over.sheepvm");
        let handed_vols = handed_dir.join("volumes");
        let handed_combined = handed_dir.join("combined.dsk");
        let handed_work = handed_vols.join("work.dsk");
        fs::create_dir_all(&handed_vols).unwrap();
        fs::write(&handed_combined, b"combined").unwrap();
        write_minimal_native_hfsplus_image(&handed_work);
        fs::write(
            handed_dir.join("prefs"),
            "vncserver false\nnosound true\nramsize 268435456\n",
        )
        .unwrap();

        let unarmed_dir = lib_dir.join("unarmed.sheepvm");
        let unarmed_combined = unarmed_dir.join("combined.dsk");
        fs::create_dir_all(&unarmed_dir).unwrap();
        fs::write(&unarmed_combined, b"combined").unwrap();
        fs::write(
            unarmed_dir.join("prefs"),
            "vncserver false\nnosound true\nramsize 268435456\n",
        )
        .unwrap();

        let profiles = vec![
            profile_from_json(serde_json::json!({
                "id": "armed-work.sheepvm",
                "disk_paths": [armed_combined.to_string_lossy()],
                "active_boot_partition": 6,
                "writable_volumes": [writable_volume_json(
                    "work-disk",
                    armed_work.to_str().unwrap(),
                    serde_json::json!({}),
                )],
            })),
            profile_from_json(serde_json::json!({
                "id": "handed-over.sheepvm",
                "disk_paths": [handed_combined.to_string_lossy()],
                "active_boot_partition": 6,
                "writable_volumes": [writable_volume_json(
                    "work-disk",
                    handed_work.to_str().unwrap(),
                    serde_json::json!({
                        "attach_at_start": false,
                        "handover_dir": handed_dir.join("handover").to_string_lossy(),
                    }),
                )],
            })),
            profile_from_json(serde_json::json!({
                "id": "unarmed.sheepvm",
                "disk_paths": [unarmed_combined.to_string_lossy()],
                "active_boot_partition": 6,
            })),
        ];
        fs::write(
            lib_dir.join("vms.json"),
            serde_json::to_vec_pretty(&profiles).unwrap(),
        )
        .unwrap();

        let rom_path = tools_dir.join("MacOS.rom");
        fs::write(&rom_path, b"rom").unwrap();
        let rom_json_path = tools_dir.join("rom.json");
        let rom_payload = serde_json::to_string(&crate::vm::MediaRom {
            path: rom_path.to_string_lossy().into_owned(),
            family: "v02.28".into(),
            asset: "rom-newworld-922".into(),
            sha256: "test-sha256".into(),
            md5: "test-md5".into(),
            source_path: armed_combined.to_string_lossy().into_owned(),
            source_size: 4096,
            source_mtime_ns: 1,
            filesystem: "hfs".into(),
            catalog_path: "ROM".into(),
            partition_index: Some(6),
            partition_offset_bytes: Some(512),
            partition_size_bytes: Some(512),
        })
        .unwrap();
        fs::write(&rom_json_path, rom_payload).unwrap();

        let sheep_stub = tools_dir.join("sheep");
        let sheep_body = format!(
            "#!/bin/sh\ncase \"$1\" in\n  rom-from-media) cat '{}' ;;\n  media) printf '{{\"changed\":false}}\\n' ;;\n  preflight) exit 0 ;;\n  boot) exec sleep 30 ;;\n  *) exit 2 ;;\nesac\n",
            rom_json_path.display()
        );
        fs::write(&sheep_stub, sheep_body).unwrap();
        fs::set_permissions(&sheep_stub, fs::Permissions::from_mode(0o755)).unwrap();

        let emu_stub = tools_dir.join("SheepShaver");
        fs::write(&emu_stub, "#!/bin/sh\nexit 0\n").unwrap();
        fs::set_permissions(&emu_stub, fs::Permissions::from_mode(0o755)).unwrap();

        let status = std::process::Command::new(std::env::current_exe().unwrap())
            .args([
                "--ignored",
                "--exact",
                "main_tests::gui_launch_arms_writable_volumes_child",
                "--nocapture",
            ])
            .env("NS_TEST_ARMED_VOLUMES_ROOT", &lib_dir)
            .env("NS_SHEEP_CLI", &sheep_stub)
            .env("NS_SLOT_BINARY", &emu_stub)
            .status()
            .unwrap();
        assert!(
            status.success(),
            "GUI launch must populate RunningVm.env_vars so get_writable_volumes sees armed_at_launch=true"
        );
        let _ = fs::remove_dir_all(&raw_root);
    }

    #[test]
    #[ignore = "spawned only by gui_launch_arms_writable_volumes_for_get_writable_volumes"]
    fn gui_launch_arms_writable_volumes_child() {
        let root = std::path::PathBuf::from(
            std::env::var_os("NS_TEST_ARMED_VOLUMES_ROOT")
                .expect("isolated library root required"),
        );
        crate::vm::set_acceptance_vm_library(root.clone()).unwrap();
        let state = AppState {
            running: Mutex::new(HashMap::new()),
            inspector: Arc::new(Mutex::new(HashMap::new())),
            next_run_id: Arc::new(AtomicU64::new(1)),
            su_offer_deferred: Mutex::new(HashSet::new()),
            writable_converged: Mutex::new(HashMap::new()),
            writable_converging: Arc::new(Mutex::new(HashSet::new())),
            last_focused_sdl3_vm_id: Arc::new(Mutex::new(None)),
            sleeping_vm_ids: Arc::new(Mutex::new(HashSet::new())),
            host_sleep_paused_vm_ids: Arc::new(Mutex::new(HashSet::new())),
            guest_settings_state: Arc::new(Mutex::new(crate::guest_settings::HostGuestSettingsState::default())),
            snapshot_ops_in_flight: Mutex::new(HashSet::new()),
            launches_in_flight: Mutex::new(HashSet::new()),
            stopped_ops_in_flight: Mutex::new(HashSet::new()),
            pending_app_quit: std::sync::atomic::AtomicBool::new(false),
            library_ready: std::sync::atomic::AtomicBool::new(false),
            app_quitting: std::sync::atomic::AtomicBool::new(false),
        };

        let stop_child = |id: &str| {
            force_stop_vm_for_state(id, &state).unwrap();
            let mut rv = state.running.lock().unwrap().remove(id).unwrap();
            let status = rv.child.wait().unwrap();
            #[cfg(unix)]
            {
                use std::os::unix::process::ExitStatusExt;
                assert_eq!(status.signal(), Some(libc::SIGTERM));
            }
            #[cfg(not(unix))]
            let _ = status;
            if let Some(reader) = rv.reader_thread.take() {
                let _ = reader.join();
            }
        };

        // Case 1: GUI launch (env_vars = None) with a Work Disk arms NS_M18_DISK_CLASSIC_IMAGE.
        let stopped_status = get_writable_volumes_for_state("armed-work.sheepvm", &state).unwrap();
        assert!(!stopped_status.running && !stopped_status.armed_at_launch);
        let rv = {
            let running = state.running.lock().unwrap();
            spawn_vm(
                "armed-work.sheepvm",
                None,
                &state.inspector,
                &running,
                None,
                &state.next_run_id,
            )
            .unwrap()
        };
        state
            .running
            .lock()
            .unwrap()
            .insert("armed-work.sheepvm".into(), rv);
        let armed_status = get_writable_volumes_for_state("armed-work.sheepvm", &state).unwrap();
        assert!(armed_status.supported, "{:?}", armed_status.reason);
        assert!(armed_status.running);
        assert!(
            armed_status.armed_at_launch,
            "GUI launch with Work Disk must report armed_at_launch=true"
        );
        stop_child("armed-work.sheepvm");

        // Case 2: GUI launch with all volumes handed over arms NS_M18_DISK_CLASSIC=1.
        let rv = {
            let running = state.running.lock().unwrap();
            spawn_vm(
                "handed-over.sheepvm",
                None,
                &state.inspector,
                &running,
                None,
                &state.next_run_id,
            )
            .unwrap()
        };
        state
            .running
            .lock()
            .unwrap()
            .insert("handed-over.sheepvm".into(), rv);
        let handed_status = get_writable_volumes_for_state("handed-over.sheepvm", &state).unwrap();
        assert!(handed_status.supported, "{:?}", handed_status.reason);
        assert!(handed_status.running);
        assert!(
            handed_status.armed_at_launch,
            "GUI launch with handed-over Work Disk must report armed_at_launch=true"
        );
        stop_child("handed-over.sheepvm");

        // Case 3: GUI launch with no writable volumes still arms Option 1A on eligible NewWorld VMs,
        // while explicit NS_M18_DISK_CLASSIC=0 leaves an empty Mac unarmed.
        let rv = {
            let running = state.running.lock().unwrap();
            spawn_vm(
                "unarmed.sheepvm",
                None,
                &state.inspector,
                &running,
                None,
                &state.next_run_id,
            )
            .unwrap()
        };
        state
            .running
            .lock()
            .unwrap()
            .insert("unarmed.sheepvm".into(), rv);
        let unarmed_status = get_writable_volumes_for_state("unarmed.sheepvm", &state).unwrap();
        assert!(unarmed_status.running);
        assert!(
            unarmed_status.armed_at_launch,
            "Option 1A must arm `.Disk` on empty eligible NewWorld VMs"
        );
        stop_child("unarmed.sheepvm");

        // Case 4: Explicit NS_M18_DISK_CLASSIC=0 override with no attachable image stays unarmed.
        let override_env = HashMap::from([("NS_M18_DISK_CLASSIC".into(), "0".into())]);
        let rv = {
            let running = state.running.lock().unwrap();
            spawn_vm(
                "handed-over.sheepvm",
                Some(override_env),
                &state.inspector,
                &running,
                None,
                &state.next_run_id,
            )
            .unwrap()
        };
        state
            .running
            .lock()
            .unwrap()
            .insert("handed-over.sheepvm".into(), rv);
        let opted_out = get_writable_volumes_for_state("handed-over.sheepvm", &state).unwrap();
        assert!(opted_out.running);
        assert!(!opted_out.armed_at_launch);
        stop_child("handed-over.sheepvm");

        // Case 5: session_only disks are scrubbed on pre-launch spawn_vm (crash recovery) AND
        // on child reap inside refresh_running_vms.
        let session_src = root.join("session-source.dsk");
        write_minimal_native_hfsplus_image(&session_src);
        let (_, stale_vol) = crate::vm::materialize_writable_image(
            "unarmed.sheepvm",
            session_src.to_str().unwrap(),
            crate::vm::WRITABLE_VOLUME_LOCAL,
            "CrashSession",
            false,
            true,
        )
        .unwrap();
        assert!(Path::new(&stale_vol.path).exists());
        let rv = {
            let running = state.running.lock().unwrap();
            spawn_vm(
                "unarmed.sheepvm",
                None,
                &state.inspector,
                &running,
                None,
                &state.next_run_id,
            )
            .unwrap()
        };
        assert!(
            !Path::new(&stale_vol.path).exists(),
            "pre-launch spawn_vm must remove stale session-only disk image"
        );
        assert!(
            crate::vm::get_profile("unarmed.sheepvm")
                .unwrap()
                .writable_volumes
                .is_empty(),
            "pre-launch spawn_vm must remove stale session-only manifest entries"
        );
        state
            .running
            .lock()
            .unwrap()
            .insert("unarmed.sheepvm".into(), rv);

        let err = super::attach_local_writable_volume_for_state(
            "unarmed.sheepvm",
            session_src.to_str().unwrap(),
            "LiveSession",
            false,
            true,
            &state,
        )
        .expect_err("stub boot without rpc_socket reaches RPC after taking running storage lease");
        assert!(err.contains("RPC not available yet"), "{err}");
        let live_vol = crate::vm::get_profile("unarmed.sheepvm")
            .unwrap()
            .writable_volumes
            .into_iter()
            .next()
            .expect("session_only volume attached while RunningVm holds storage lock");
        assert!(live_vol.session_only);
        assert!(Path::new(&live_vol.path).exists());
        force_stop_vm_for_state("unarmed.sheepvm", &state).unwrap();
        let mut reaped = false;
        for _ in 0..100 {
            let events = {
                let mut running = state.running.lock().unwrap();
                refresh_running_vms(&mut running, &state.inspector)
            };
            if events
                .iter()
                .any(|e| matches!(e, VmLifecycleEvent::Stopped { id, .. } if id == "unarmed.sheepvm"))
            {
                reaped = true;
                break;
            }
            std::thread::sleep(std::time::Duration::from_millis(20));
        }
        assert!(reaped, "refresh_running_vms did not reap stopped child");
        assert!(
            !Path::new(&live_vol.path).exists(),
            "refresh_running_vms must delete session-only image after child exit"
        );
        assert!(
            crate::vm::get_profile("unarmed.sheepvm")
                .unwrap()
                .writable_volumes
                .is_empty(),
            "refresh_running_vms must prune session-only manifest entries after child exit"
        );
    }

    #[test]
    fn exchange_recovery_state_blocks_native_launch_before_preflight() {
        let raw_root = std::env::temp_dir().join(format!(
            "siliconsheep-exchange-launch-guard-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        fs::create_dir_all(&raw_root).unwrap();
        let root = raw_root.canonicalize().unwrap();
        let lib_dir = root.join("library");
        let tools_dir = root.join("tools");
        fs::create_dir_all(&lib_dir).unwrap();
        fs::create_dir_all(&tools_dir).unwrap();

        let vm_dir = lib_dir.join("exchange-guard.sheepvm");
        fs::create_dir_all(&vm_dir).unwrap();
        let system = vm_dir.join("system.dsk");
        let exchange = vm_dir.join("exchange.dsk");
        fs::write(&system, vec![0u8; 4096]).unwrap();
        fs::write(&exchange, b"exchange").unwrap();
        fs::write(
            vm_dir.join("prefs"),
            "vncserver false\nnosound true\nramsize 268435456\n",
        )
        .unwrap();

        let home = vm_dir.join(".exchange-hfs-home-crash");
        fs::create_dir_all(&home).unwrap();
        fs::write(
            home.join("mount.json"),
            serde_json::to_vec(&serde_json::json!({
                "version": 1,
                "image": exchange,
                "mountpoint": home.join("volume"),
                "device": "/dev/disk-exchange-crash",
                "phase": "mounted"
            }))
            .unwrap(),
        )
        .unwrap();

        let rom_path = tools_dir.join("MacOS.rom");
        fs::write(&rom_path, b"rom").unwrap();
        let rom_json_path = tools_dir.join("rom.json");
        let rom_payload = serde_json::to_string(&crate::vm::MediaRom {
            path: rom_path.to_string_lossy().into_owned(),
            family: "v02.28".into(),
            asset: "rom-newworld-922".into(),
            sha256: "test-sha256".into(),
            md5: "test-md5".into(),
            source_path: system.to_string_lossy().into_owned(),
            source_size: 4096,
            source_mtime_ns: 1,
            filesystem: "hfs".into(),
            catalog_path: "ROM".into(),
            partition_index: Some(6),
            partition_offset_bytes: Some(512),
            partition_size_bytes: Some(512),
        })
        .unwrap();
        fs::write(&rom_json_path, rom_payload).unwrap();

        let marker = root.join("sheep-invoked");
        let sheep_stub = tools_dir.join("sheep");
        let sheep_body = format!(
            "#!/bin/sh\ncase \"$1\" in\n  rom-from-media) cat '{}' ;;\n  media) printf '{{\"changed\":false}}\\n' ;;\n  preflight|boot) : > '{}' ; exit 2 ;;\n  *) exit 2 ;;\nesac\n",
            rom_json_path.display(),
            marker.display(),
        );
        fs::write(&sheep_stub, sheep_body).unwrap();
        fs::set_permissions(&sheep_stub, fs::Permissions::from_mode(0o755)).unwrap();

        let emu_stub = tools_dir.join("SheepShaver");
        fs::write(&emu_stub, "#!/bin/sh\nexit 0\n").unwrap();
        fs::set_permissions(&emu_stub, fs::Permissions::from_mode(0o755)).unwrap();

        let profile = profile_from_json(serde_json::json!({
            "id": "exchange-guard.sheepvm",
            "storage_topology": "native-separate-v1",
            "newworld_boot_role": "installed",
            "system_disk": system.to_string_lossy(),
            "exchange_disk": exchange.to_string_lossy(),
        }));
        fs::write(
            lib_dir.join("vms.json"),
            serde_json::to_vec_pretty(&vec![profile]).unwrap(),
        )
        .unwrap();

        let status = std::process::Command::new(std::env::current_exe().unwrap())
            .args([
                "--ignored",
                "--exact",
                "main_tests::exchange_recovery_state_blocks_native_launch_child",
                "--nocapture",
            ])
            .env("NS_TEST_EXCHANGE_GUARD_ROOT", &lib_dir)
            .env("NS_TEST_EXCHANGE_MARKER", &marker)
            .env("NS_SHEEP_CLI", &sheep_stub)
            .env("NS_SLOT_BINARY", &emu_stub)
            .status()
            .unwrap();
        assert!(
            status.success(),
            "retained Exchange recovery state must fail launch closed before preflight"
        );
        let _ = fs::remove_dir_all(&raw_root);
    }

    #[test]
    #[ignore = "spawned only by exchange_recovery_state_blocks_native_launch_before_preflight"]
    fn exchange_recovery_state_blocks_native_launch_child() {
        let root = std::path::PathBuf::from(
            std::env::var_os("NS_TEST_EXCHANGE_GUARD_ROOT")
                .expect("isolated library root required"),
        );
        let marker = std::path::PathBuf::from(
            std::env::var_os("NS_TEST_EXCHANGE_MARKER").expect("marker path required"),
        );
        crate::vm::set_acceptance_vm_library(root.clone()).unwrap();
        let inspector = Arc::new(Mutex::new(HashMap::new()));
        let running = HashMap::new();
        let next_run_id = Arc::new(AtomicU64::new(1));
        let err = spawn_vm(
            "exchange-guard.sheepvm",
            None,
            &inspector,
            &running,
            None,
            &next_run_id,
        )
        .err()
        .expect("spawn_vm must refuse launch while .exchange-hfs-home-* exists");
        assert!(
            err.contains("Exchange Disk") && err.contains("quarantined"),
            "unexpected launch refusal: {err}"
        );
        assert!(
            !marker.exists(),
            "launch guard must fire before invoking sheep preflight/boot"
        );

        let vm_dir = root.join("exchange-guard.sheepvm");
        let exchange = vm_dir.join("exchange.dsk");
        fs::remove_dir_all(vm_dir.join(".exchange-hfs-home-crash")).unwrap();
        super::require_exchange_disk_attachable_at_launch(&vm_dir, &exchange).unwrap();

        // Interrupted import state (`.exchange.dsk.importing`) also blocks launch.
        let staged = vm_dir.join(".exchange.dsk.importing");
        fs::write(&staged, b"importing").unwrap();
        let import_home = vm_dir.join(".exchange-hfs-home-importing");
        fs::create_dir_all(&import_home).unwrap();
        fs::write(
            import_home.join("mount.json"),
            serde_json::to_vec(&serde_json::json!({
                "version": 1,
                "image": staged,
                "mountpoint": import_home.join("volume"),
                "device": "/dev/disk-exchange-import",
                "phase": "mounted"
            }))
            .unwrap(),
        )
        .unwrap();
        assert!(super::require_exchange_disk_attachable_at_launch(&vm_dir, &exchange).is_err());
    }
}

fn parse_ui_acceptance_library(args: &[String]) -> Result<Option<&str>, String> {
    if args.get(1).is_none_or(|arg| arg != "--ui-acceptance") {
        return Ok(None);
    }
    if args.len() != 4 || args.get(2).is_none_or(|arg| arg != "--library") {
        return Err("usage: silicon-sheep --ui-acceptance --library <isolated-path>".into());
    }
    Ok(args.get(3).map(String::as_str))
}

#[cfg(feature = "ui-test")]
#[derive(serde::Serialize, Debug, PartialEq, Eq)]
#[serde(rename_all = "camelCase")]
struct UiAcceptanceIdentity {
    library: String,
    pid: u32,
}

/// Return this `ui-test` process's `--ui-acceptance --library` identity and PID (#3698).
///
/// Compiled only under `ui-test` so shipping builds expose zero acceptance-identity commands.
/// Fails closed when no acceptance override was set rather than falling back to the user's
/// default Mac library.
#[cfg(feature = "ui-test")]
#[tauri::command]
fn ui_acceptance_identity() -> Result<UiAcceptanceIdentity, String> {
    let library = vm::acceptance_vm_library()
        .ok_or_else(|| "ui acceptance library is not configured for this process".to_string())?;
    Ok(UiAcceptanceIdentity {
        library: library.to_string_lossy().into_owned(),
        pid: std::process::id(),
    })
}

#[cfg(feature = "ui-test")]
fn require_ui_acceptance_configured() -> Result<(), String> {
    let _ = vm::acceptance_vm_library()
        .ok_or_else(|| "ui acceptance is not configured for this process".to_string())?;
    Ok(())
}

/// Forward synthetic pointer coordinates into a running SDL3 guest during `--ui-acceptance` (#3815).
#[cfg(feature = "ui-test")]
#[tauri::command]
async fn ui_test_send_sdl3_pointer(
    id: String,
    x: i32,
    y: i32,
    app: tauri::AppHandle,
) -> Result<(), String> {
    require_ui_acceptance_configured()?;
    if !(0..=4096).contains(&x) || !(0..=4096).contains(&y) {
        return Err(format!("Invalid pointer coordinates: ({x}, {y})"));
    }
    run_blocking_state(app, "Console input", move |state| {
        console_with_admission(state, &id, wait_for_display_rpc, |client| {
            client.input_pointer(x, y)
        })
    }).await
}

/// Forward synthetic mouse button edges (`0=left, 1=right, 2=middle`) into a running SDL3 guest (#3815).
#[cfg(feature = "ui-test")]
#[tauri::command]
async fn ui_test_send_sdl3_button(
    id: String,
    button: i32,
    down: bool,
    app: tauri::AppHandle,
) -> Result<(), String> {
    require_ui_acceptance_configured()?;
    if !(0..=2).contains(&button) {
        return Err(format!("Invalid mouse button: {button}"));
    }
    run_blocking_state(app, "Console input", move |state| {
        console_with_admission(state, &id, wait_for_display_rpc, |client| {
            client.input_button(button, down)
        })
    }).await
}

/// Forward synthetic Mac ADB key edges (`0..=0x7f`) into a running SDL3 guest (#3815).
#[cfg(feature = "ui-test")]
#[tauri::command]
async fn ui_test_send_sdl3_key(
    id: String,
    mac_keycode: i32,
    down: bool,
    app: tauri::AppHandle,
) -> Result<(), String> {
    require_ui_acceptance_configured()?;
    if !(0..=0x7f).contains(&mac_keycode) {
        return Err(format!("Invalid Mac keycode: {mac_keycode}"));
    }
    run_blocking_state(app, "Console input", move |state| {
        console_with_admission(state, &id, wait_for_display_rpc, |client| {
            client.input_key(mac_keycode, down)
        })
    }).await
}

/// Bring the Mac Library back, recreating it if its window is gone.
///
/// Closing the Library used to leave the app running with no window and no way back: Tauri does not
/// reopen a closed window, and every other window belongs to a specific Mac. The process stayed
/// alive, unreachable, until it was killed from Activity Monitor -- which is also the state the
/// quit guard warns about, reached by the ordinary red close button rather than by quitting.
fn show_library_window(app: &tauri::AppHandle) {
    show_library_window_for_command(app, None);
}

fn library_window_url(command: Option<&str>) -> String {
    // Only these non-destructive, Library-level commands may run after startup.
    // Carrying the first command in the URL survives a newly created WebView
    // not having registered its event listener yet.
    match command {
        Some(command @ ("app.settings" | "file.import" | "file.newmac" | "help.faq" | "help.acknowledgements")) =>
            format!("index.html?library-menu={command}"),
        _ => "index.html".into(),
    }
}

fn active_running_vm_ids_for_quit(state: &AppState) -> Vec<String> {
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

fn send_quit_signal_to_vm(id: Option<&str>, vm: &mut RunningVm, kill: bool) {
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

fn try_begin_app_quit_if_idle(state: &AppState) -> Result<(), Vec<String>> {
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

fn try_begin_app_quit_confirmed(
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

fn stop_running_vms_for_quit(state: &AppState, timeout: std::time::Duration) -> Result<(), String> {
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

#[tauri::command]
fn get_quit_blocking_vm_ids(state: State<AppState>) -> Vec<String> {
    active_running_vm_ids_for_quit(&state)
}

#[tauri::command]
fn take_pending_app_quit(state: State<AppState>) -> bool {
    state.library_ready.store(true, Ordering::Release);
    state.pending_app_quit.swap(false, Ordering::AcqRel)
}

#[tauri::command]
async fn confirm_app_quit(
    confirmed_running_ids: Vec<String>,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), String> {
    try_begin_app_quit_confirmed(&state, &confirmed_running_ids)?;
    let app_for_blocking = app.clone();
    let stop_result = tauri::async_runtime::spawn_blocking(move || {
        let app_state = app_for_blocking.state::<AppState>();
        stop_running_vms_for_quit(&app_state, std::time::Duration::from_secs(3))
    })
    .await
    .map_err(|e| format!("Quit cleanup failed: {e}"))
    .and_then(|res| res);
    if let Err(err) = stop_result {
        state.app_quitting.store(false, Ordering::Release);
        return Err(err);
    }
    app.exit(0);
    Ok(())
}

/// Decide whether `show_library_window_for_command` can emit `"menu-command"` immediately or
/// must latch `pending_app_quit` until the `"main"` WebView finishes listener registration.
fn plan_library_quit_handoff(main_exists: bool, state: &AppState, command: Option<&str>) -> bool {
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

fn handle_library_window_build_result(state: &AppState, command: Option<&str>, built_ok: bool) {
    if !built_ok {
        state.library_ready.store(false, Ordering::Release);
        if command == Some("app.quit") {
            state.pending_app_quit.store(false, Ordering::Release);
        }
    }
}

fn show_library_window_for_command(app: &tauri::AppHandle, command: Option<&str>) {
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
    let built_ok =
        tauri::WebviewWindowBuilder::new(app, "main", tauri::WebviewUrl::App(library_window_url(command).into()))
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

/// The Mac menu's items, kept so their enabled state can follow the front window.
///
/// Tauri rebuilds nothing for us: a menu is constructed once and mutated afterwards, so the handles
/// have to outlive `setup`. They live in app state alongside the running map.
struct MacMenuItems {
    start: tauri::menu::MenuItem<tauri::Wry>,
    shut_down: tauri::menu::MenuItem<tauri::Wry>,
    restart: tauri::menu::MenuItem<tauri::Wry>,
    save_snapshot: tauri::menu::MenuItem<tauri::Wry>,
    suspend: tauri::menu::MenuItem<tauri::Wry>,
    force_stop: tauri::menu::MenuItem<tauri::Wry>,
    configure: tauri::menu::MenuItem<tauri::Wry>,
    insert_disc: tauri::menu::MenuItem<tauri::Wry>,
    software_library: tauri::menu::MenuItem<tauri::Wry>,
    insert_folder: tauri::menu::MenuItem<tauri::Wry>,
    attach_work_disk: tauri::menu::MenuItem<tauri::Wry>,
    attach_writable_disk_image: tauri::menu::MenuItem<tauri::Wry>,
    detach_work_disk: tauri::menu::MenuItem<tauri::Wry>,
    eject_disc: tauri::menu::MenuItem<tauri::Wry>,
    lock_input: tauri::menu::MenuItem<tauri::Wry>,
    release_input: tauri::menu::MenuItem<tauri::Wry>,
    full_screen: tauri::menu::MenuItem<tauri::Wry>,
    seamless: tauri::menu::MenuItem<tauri::Wry>,
    open_mac: tauri::menu::MenuItem<tauri::Wry>,
    rename: tauri::menu::MenuItem<tauri::Wry>,
    duplicate: tauri::menu::MenuItem<tauri::Wry>,
    show_files: tauri::menu::MenuItem<tauri::Wry>,
    mark_installed: tauri::menu::MenuItem<tauri::Wry>,
    boot_installer: tauri::menu::MenuItem<tauri::Wry>,
    delete_mac: tauri::menu::MenuItem<tauri::Wry>,
    emulator_window: tauri::menu::MenuItem<tauri::Wry>,
    hide_emulator_window: tauri::menu::MenuItem<tauri::Wry>,
    inspector: tauri::menu::MenuItem<tauri::Wry>,
    shared_folder: tauri::menu::MenuItem<tauri::Wry>,
    bug_report: tauri::menu::MenuItem<tauri::Wry>,
    /// Per-device submenus, and the disabled leading row each uses to say why it is grey.
    ///
    /// The PARENT stays enabled and its ITEMS are disabled, never the reverse: a disabled
    /// parent submenu cannot be opened on macOS, so an explanation inside one is unreachable
    /// by construction. Apple's own menus use this shape -- "No Recent Items".
    optical_menu: tauri::menu::Submenu<tauri::Wry>,
    optical_reason_item: tauri::menu::MenuItem<tauri::Wry>,
    work_disk_menu: tauri::menu::Submenu<tauri::Wry>,
    work_disk_reason_item: tauri::menu::MenuItem<tauri::Wry>,
    shared_folder_menu: tauri::menu::Submenu<tauri::Wry>,
    shared_folder_reason_item: tauri::menu::MenuItem<tauri::Wry>,
    /// The Window menu, and the Mac-window entries currently listed in it.
    ///
    /// macOS normally fills this itself through `NSApp.windowsMenu`, and Tauri exposes no way
    /// to claim that role -- so the list is maintained by hand and can drift if this is not
    /// kept in step with the windows that actually exist.
    window_menu: tauri::menu::Submenu<tauri::Wry>,
    window_items: std::sync::Mutex<Vec<tauri::menu::MenuItem<tauri::Wry>>>,
    /// Held so it can be disabled while a Mac window is key.
    ///
    /// Its six items are `PredefinedMenuItem`s, which expose no `set_enabled` -- only the
    /// submenu itself can be disabled, so it is the submenu that is held. See `sync_mac_menu`.
    edit_menu: tauri::menu::Submenu<tauri::Wry>,
}

const WEBVIEW_ZOOM_MIN: f64 = 0.75;
const WEBVIEW_ZOOM_MAX: f64 = 2.0;
const WEBVIEW_ZOOM_DEFAULT: f64 = 1.0;
const WEBVIEW_ZOOM_STEP: f64 = 0.125;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum WebviewZoomAction {
    In,
    Out,
    Reset,
}

#[derive(Default)]
struct WebviewZoomState(Mutex<HashMap<String, f64>>);

impl WebviewZoomState {
    fn apply(&self, label: &str, action: WebviewZoomAction) -> f64 {
        let mut guard = self.0.lock().unwrap_or_else(|e| e.into_inner());
        let current = guard.get(label).copied().unwrap_or(WEBVIEW_ZOOM_DEFAULT);
        let next = next_webview_zoom(current, action);
        if (next - WEBVIEW_ZOOM_DEFAULT).abs() < f64::EPSILON {
            guard.remove(label);
        } else {
            guard.insert(label.to_string(), next);
        }
        next
    }

    fn remove(&self, label: &str) {
        if let Ok(mut guard) = self.0.lock() {
            guard.remove(label);
        }
    }
}

// Clamp WebView zoom to safe bounds so repeated CmdOrCtrl+Shift+= / CmdOrCtrl+Shift+-
// steps remain legible and recoverable via Actual Size (CmdOrCtrl+Shift+0).
// Two-modifier shortcuts preserve IA spec 3.9.1 (the guest owns bare Command keys).
// Design reference: utmapp/UTM (VMWizardView.swift, Apache-2.0) and
// insidegui/VirtualBuddy (VirtualBuddyGuest/GuestAppDelegate.swift, BSD-2-Clause),
// with original Rust implementation in SheepStation.
fn next_webview_zoom(current: f64, action: WebviewZoomAction) -> f64 {
    let raw = match action {
        WebviewZoomAction::In => current + WEBVIEW_ZOOM_STEP,
        WebviewZoomAction::Out => current - WEBVIEW_ZOOM_STEP,
        WebviewZoomAction::Reset => WEBVIEW_ZOOM_DEFAULT,
    };
    raw.clamp(WEBVIEW_ZOOM_MIN, WEBVIEW_ZOOM_MAX)
}

fn webview_zoom_action_for_menu_id(id: &str) -> Option<WebviewZoomAction> {
    match id {
        "view.zoom_in" => Some(WebviewZoomAction::In),
        "view.zoom_out" => Some(WebviewZoomAction::Out),
        "view.zoom_reset" => Some(WebviewZoomAction::Reset),
        _ => None,
    }
}

// The frontend's closed command table remains authoritative for individual ids.
// Admit each routed namespace here: a mac-only filter silently drops View and
// Devices before their existing JavaScript actions can run.
const FRONTEND_MENU_NAMESPACES: &[&str] = &["file.", "mac.", "view.", "devices.", "help."];

fn frontend_menu_command(id: &str) -> bool {
    !id.ends_with(".reason")
        && webview_zoom_action_for_menu_id(id).is_none()
        && FRONTEND_MENU_NAMESPACES.iter().any(|prefix| id.starts_with(prefix))
}

/// What the front window can currently do, as the frontend sees it.
#[derive(serde::Deserialize, Default)]
#[serde(rename_all = "camelCase")]
struct MacMenuState {
    vm_name: Option<String>,
    running: bool,
    #[serde(default)]
    snapshot_busy: bool,
    #[serde(default)]
    can_restart: bool,
    can_use_optical: bool,
    has_disc: bool,
    is_console: bool,
    #[serde(default)]
    pointer_locked: bool,
    /// Whether the window reporting this is a Mac window.
    ///
    /// Distinct from `is_console` in intent even though they agree today: `is_console` says
    /// "there is a guest surface here to act on", this says "the guest owns the keyboard
    /// here". They diverge once settings move into the Mac window.
    #[serde(default)]
    is_mac_window: bool,
    /// This Mac can have writable volumes at all (#1012). Independent of the optical
    /// flags beside it: the HLE `.Disk` driver needs no ATA device and no CD tray, which
    /// is the point -- a Work Disk and an inserted disc coexist.
    #[serde(default)]
    can_use_writable_volumes: bool,
    #[serde(default)]
    has_work_disk: bool,
    #[serde(default)]
    work_disk_on_the_mac: bool,
    #[serde(default)]
    can_mark_installed: bool,
    #[serde(default)]
    can_boot_installer: bool,
    #[serde(default)]
    expert_mode: bool,
    /// Why each device cannot be used, or absent when it can.
    ///
    /// Supplied by the frontend rather than restated here, so the wording has ONE source
    /// (`src/shared/refusals.ts`). The Rust backend already had its own copy of the optical
    /// reason once, and the two drifted -- see `optical_device_topology_reason` in vm.rs.
    #[serde(default)]
    optical_reason: Option<String>,
    #[serde(default)]
    work_disk_reason: Option<String>,
    #[serde(default)]
    shared_folder_reason: Option<String>,
    /// Mac windows currently open, newest last. Reported by the frontend, which is the only
    /// participant that knows which window belongs to which Mac.
    #[serde(default)]
    open_macs: Vec<OpenMacWindow>,
}

#[derive(serde::Deserialize, Default, Clone)]
#[serde(rename_all = "camelCase")]
struct OpenMacWindow {
    label: String,
    title: String,
}

/// Tell the menu what the front window is looking at.
///
/// The frontend owns this knowledge -- which Mac is selected, whether it is running, whether its
/// optical controls apply -- and each window has its own copy of it, so the menu is only ever as
/// correct as the window that last reported. That is the right trade: a menu item that acts on the
/// front Mac must be enabled by the front window, not by a global guess.
#[tauri::command]
fn sync_mac_menu(
    app: tauri::AppHandle,
    state: MacMenuState,
    items: State<MacMenuItems>,
) -> Result<(), String> {
    let named = |verb: &str| match state.vm_name.as_deref() {
        Some(name) if !name.is_empty() => format!("{} \u{201c}{}\u{201d}", verb, name),
        _ => verb.to_string(),
    };
    let set = |item: &tauri::menu::MenuItem<tauri::Wry>, enabled: bool| {
        let _ = item.set_enabled(enabled);
    };

    let _ = items.start.set_text(named("Start"));
    let _ = items.shut_down.set_text(named("Shut Down"));
    let _ = items.force_stop.set_text(named("Force Stop"));

    let has_vm = state.vm_name.is_some();
    set(&items.start, has_vm && !state.running);
    set(&items.shut_down, state.running);
    set(&items.restart, state.running && state.can_restart);
    set(&items.save_snapshot, state.running && !state.snapshot_busy);
    set(&items.suspend, state.running && !state.snapshot_busy);
    set(&items.force_stop, state.running);
    set(&items.configure, has_vm);
    // Optical controls exist only for a Mac whose topology has a runtime optical device. The
    // Software Library is driven the same way as Insert Disc, which sits beside it in the
    // toolbar and shares its eligibility: both need a running, managed NewWorld Mac with no
    // conflicting removable disk.
    set(&items.insert_disc, state.running && state.can_use_optical);
    set(
        &items.software_library,
        state.running && state.can_use_optical,
    );
    set(&items.insert_folder, state.running && state.can_use_optical);
    set(
        &items.eject_disc,
        state.running && state.can_use_optical && state.has_disc,
    );
    // The Work Disk deliberately does NOT share the optical eligibility above: it takes
    // no ATA device and no CD tray, so "a disc is in the drive" is not a reason to
    // disable it. Creating one is offered while the Mac is stopped as well as running.
    let _ = items.attach_work_disk.set_text(if state.has_work_disk {
        "Attach Work Disk"
    } else {
        "Create Work Disk\u{2026}"
    });
    set(
        &items.attach_work_disk,
        state.can_use_writable_volumes && !state.work_disk_on_the_mac,
    );
    set(
        &items.attach_writable_disk_image,
        state.can_use_writable_volumes,
    );
    set(
        &items.detach_work_disk,
        state.can_use_writable_volumes && state.work_disk_on_the_mac,
    );
    // Cut/Copy/Paste/Select All/Undo/Redo have no host text field to serve in a Mac window,
    // while their accelerators intercept the guest's five most-used keystrokes: macOS
    // dispatches menu key equivalents before the responder chain, so the host wins before the
    // webview ever sees them. The items are PredefinedMenuItems and expose no set_enabled, so
    // the whole submenu is disabled instead.
    //
    // NOT YET MEASURED: whether AppKit declines to fire a key equivalent belonging to a
    // disabled submenu. That needs a physical keyboard against a running guest -- WebDriver
    // synthesises into web content and never traverses AppKit, so no harness here can answer
    // it. See the IA spec, section 3.9.1.
    let _ = items.edit_menu.set_enabled(!state.is_mac_window);
    // Input and view act on the guest surface, which only the Console has.
    set(&items.lock_input, state.running && state.is_console);
    let _ = items.lock_input.set_text(if state.pointer_locked { "Release Input" } else { "Lock Input to Window" });
    set(&items.release_input, state.running && state.is_console);
    set(&items.full_screen, state.is_console);
    set(&items.seamless, state.running && state.is_console);
    set(&items.emulator_window, state.running && state.is_console);
    set(&items.hide_emulator_window, state.running && state.is_console);
    set(&items.open_mac, has_vm && state.running);

    // Per-Mac management. Duplicate and Show Files need a Mac but not a running one.
    set(&items.rename, has_vm);
    set(&items.duplicate, has_vm);
    set(&items.show_files, has_vm);
    set(&items.mark_installed, has_vm && state.can_mark_installed);
    set(&items.boot_installer, has_vm && state.can_boot_installer);
    // Deleting a Mac deletes its disks. Offered only from the Library, never from a window
    // showing the Mac it would destroy, and never while it is running.
    set(
        &items.delete_mac,
        has_vm && !state.is_mac_window && !state.running,
    );
    // A stopped-only setting: the backend refuses a shared-folder change while running.
    set(&items.shared_folder, has_vm && !state.running);
    set(&items.bug_report, has_vm);
    // Expert-only, matching where it is offered in the actions menu.
    set(&items.inspector, has_vm && state.expert_mode);

    // A device that cannot be used says so INSIDE its own menu, which stays openable. The row
    // is removed rather than blanked when there is nothing to explain, because an empty
    // disabled row reads as a broken menu rather than a healthy one.
    let explain = |menu: &tauri::menu::Submenu<tauri::Wry>,
                   item: &tauri::menu::MenuItem<tauri::Wry>,
                   reason: &Option<String>| {
        let _ = menu.remove(item);
        if let Some(text) = reason.as_deref().filter(|t| !t.trim().is_empty()) {
            let _ = item.set_text(text);
            let _ = menu.prepend(item);
        }
    };
    explain(
        &items.optical_menu,
        &items.optical_reason_item,
        &state.optical_reason,
    );
    explain(
        &items.work_disk_menu,
        &items.work_disk_reason_item,
        &state.work_disk_reason,
    );
    explain(
        &items.shared_folder_menu,
        &items.shared_folder_reason_item,
        &state.shared_folder_reason,
    );

    // Rebuild the Window menu's list of open Macs. Cheap because `sync_mac_menu` is already
    // deduped on a state key upstream, so this runs when the set of windows changes rather
    // than on every render.
    if let Ok(mut listed) = items.window_items.lock() {
        for item in listed.iter() {
            let _ = items.window_menu.remove(item);
        }
        listed.clear();
        for open in &state.open_macs {
            let id = format!("window.focus.{}", open.label);
            if let Ok(item) = tauri::menu::MenuItemBuilder::with_id(id, &open.title).build(&app) {
                if items.window_menu.append(&item).is_ok() {
                    listed.push(item);
                }
            }
        }
    }

    // Every item above names its target where one exists, so that with several Mac windows
    // open what a menu item will do is never ambiguous.
    let _ = items.duplicate.set_text(named("Duplicate"));
    let _ = items.rename.set_text(match state.vm_name.as_deref() {
        Some(name) if !name.is_empty() => format!("Rename \u{201c}{}\u{201d}\u{2026}", name),
        _ => "Rename\u{2026}".to_string(),
    });
    let _ = items.delete_mac.set_text(match state.vm_name.as_deref() {
        Some(name) if !name.is_empty() => format!("Delete \u{201c}{}\u{201d}\u{2026}", name),
        _ => "Delete\u{2026}".to_string(),
    });
    Ok(())
}

macro_rules! silicon_sheep_invoke_handler {
    ($($extra:path),* $(,)?) => {
        tauri::generate_handler![
            list_vms,
            get_vm_media_health,
            software_update_offers,
            apply_software_update_offer,
            defer_software_update_offer,
            decline_software_update_offer,
            get_vm_launch_times,
            get_machine_type_status,
            get_guest_vm_runtime_status,
            get_launch_queue_state,
            get_shutdown_watch,
            get_launch_admission_timeout,
            library_load_error,
            open_printed_file,
            reveal_printed_file,
            list_host_printers,
            print_printed_file,
            install_pdf_converter,
            remove_pdf_converter,
            reveal_vm_library,
            library_location,
            native_system_disk_bytes,
            staged_cache_status,
            unclassic::unclassic_runtime_status,
            unclassic::install_unclassic_runtime,
            unclassic::remove_unclassic_runtime,
            unclassic_mac::unclassic_availability,
            clear_staged_cache,
            reveal_staged_cache,
            get_developer_tools,
            sync_mac_menu,
            set_developer_tools,
            take_pending_app_quit,
            get_quit_blocking_vm_ids,
            confirm_app_quit,
            disk_size_gb,
            create_vm,
            delete_vm,
            duplicate_vm,
            mark_vm_installed,
            boot_native_installer_again,
            locate_native_installer,
            verify_rom,
            set_newworld_rom_override,
            get_target_support,
            get_faq,
            acknowledgements::get_third_party_acknowledgements,
            preflight_newworld_media,
            check_system_disk_preformat,
            native_system_disk_choices,
            check_native_system_disk_capacity,
            preflight_newworld_system_disk,
            stage_software,
            begin_software_operation,
            cancel_software_operation,
            close_software_cancellation,
            finish_software_operation,
            list_catalog,
            list_classic_software,
            stage_classic_software,
            list_host_runs,
            resolve_catalog_entry,
            insert_runtime_optical,
            eject_runtime_optical,
            guest_tools_status,
            insert_guest_tools,
            set_guest_tools_prompt_dismissed,
            get_writable_volumes,
            resolve_writable_volume_path,
            create_work_disk,
            attach_library_volume,
            attach_classic_software_volume,
            attach_local_writable_volume,
            attach_writable_volume,
            detach_writable_volume,
            forget_writable_volume,
            discard_retained_handover,
            drop_files_on_volume,
            preview_drop_name_changes,
            preview_put_back_name_changes,
            apply_put_back_name_changes,
            hand_over_volume,
            put_volume_back,
            retry_retained_put_back,
            reveal_volume_folder,
            get_exchange_disk_plan,
            create_exchange_disk,
            get_removable_disk_import_plan,
            import_removable_disk,
            reconnect_removable_disk,
            disconnect_exchange_disk,
            import_exchange_file,
            export_exchange_file,
            set_newworld_media,
            get_vm_prefs,
            get_vde_host_status,
            get_vde_launch_report,
            update_vm_setting,
            choose_start_graphics,
            reset_native_nvram,
            set_startup_sound,
            use_default_startup_sound,
            guest_depot,
            guest_services_status,
            set_shared_folder,
            list_shared_folder_roots,
            add_shared_folder_root,
            remove_shared_folder_root,
            add_vm_disk,
            resize_disk,
            remove_vm_disk,
            launch_vm,
            show_vm_window,
            hide_vm_window,
            request_guest_shutdown,
            request_guest_restart,
            force_stop_vm,
            get_running_vms,
            check_emulator_status,
            set_emulator_binary_path,
            use_bundled_emulator,
            import_from_prefs,
            get_vm_screenshot,
            capture_vm_console_screenshot,
            get_vm_console_transport,
            set_vm_window_title,
            set_vm_host_audio_quiet,
            set_vm_sleep,
            get_vm_sleep,
            get_sleeping_vms,
            save_vm_snapshot,
            suspend_vm_to_disk,
            list_vm_snapshots,
            restore_vm_snapshot,
            delete_vm_snapshot,
            assess_update_snapshot_impact,
            get_vm_window_frame,
            set_vm_window_frame,
            set_vm_fullscreen,
            set_vm_seamless,
            get_vm_seamless,
            list_host_media_devices,
            request_media_permission,
            set_vm_media_capture,
            get_vm_media_capture,
            sync_vm_sdl3_chrome,
            activate_host_app_macos,
            raise_vm_window,
            get_vm_inspector,
            rpc_set_input_lockout,
            rpc_set_mouse_grab,
            rpc_set_frameskip,
            rpc_set_cpu_speed,
            rpc_display_resize,
            rpc_get_stats,
            rpc_dump_registers,
            rpc_read_memory,
            rpc_ui_snapshot,
            rpc_get_profile,
            rpc_get_fallbacks,
            rpc_get_timing,
            rpc_get_opcode_mix,
            rpc_get_heatmap,
            read_file_contents,
            save_profile_session,
            generate_bug_report,
            open_vm_logs_folder,
            reveal_vm_in_finder,
            get_vm_backup_plan,
            list_vm_backups,
            backup_vm_disk,
            restore_vm_backup,
            revert_newclassic_snapshot,
            delete_newclassic_snapshot,
            clear_quarantine,
            check_quarantine,
            export_mac_pointer,
            open_mac_pointer,
            inspect_sheepvm_bundle,
            import_sheepvm_bundle,
            check_file_quarantine,
            take_pending_open_paths
            $(, $extra)*
        ]
    };
}

fn main() {
    // First, before any thread: a release app runs its launcher scripts on the Python it
    // carries, not launchd's /usr/bin/python3 (3.9, no tomllib). No-op in a development build.
    python_runtime::install();
    let args: Vec<String> = std::env::args().collect();
    if args.get(1).is_some_and(|arg| arg == "--nvram-exec") {
        std::process::exit(nvram_cli::run(&args[2..]).unwrap_or_else(|detail| {
            eprintln!("NVRAM-EXEC: REFUSED {detail}");
            2
        }));
    }
    if args.get(1).is_some_and(|arg| arg == "--acceptance") {
        let code = match run_acceptance_cli(&args[2..]) {
            Ok(code) => code,
            Err(detail) => {
                acceptance_emit(serde_json::json!({"event": "error", "detail": detail}));
                2
            }
        };
        std::process::exit(code);
    }

    let initial_open_paths = match parse_open_paths_from_args(&args) {
        Ok(paths) => paths,
        Err(detail) => {
            eprintln!("{}", detail);
            std::process::exit(2);
        }
    };

    let ui_acceptance = match parse_ui_acceptance_library(&args) {
        Err(detail) => {
            eprintln!("{}", detail);
            std::process::exit(2);
        }
        Ok(None) => false,
        Ok(Some(library)) => {
            #[cfg(feature = "ui-test")]
            {
                if let Err(detail) = vm::set_acceptance_vm_library(Path::new(library).into()) {
                    eprintln!("ui acceptance refused: {}", detail);
                    std::process::exit(2);
                }
                // #3712: say where this test process keeps its data, so a log shows at once
                // whether WebKit storage was redirected (CFFIXED_USER_HOME, set by the WebDriver
                // harness) or would land in the real app's ~/Library folders.
                eprintln!(
                    "[ui-test] library={} staged={} webkit-home={}",
                    library,
                    staged_cache_dir().display(),
                    std::env::var("CFFIXED_USER_HOME").unwrap_or_else(|_| "UNSET (real ~/Library)".into())
                );
                true
            }
            #[cfg(not(feature = "ui-test"))]
            {
                let _ = library;
                eprintln!("ui acceptance is unavailable in this build");
                std::process::exit(2);
            }
        }
    };

    let builder = tauri::Builder::default()
        .plugin(tauri_plugin_shell::init())
        .plugin(tauri_plugin_dialog::init());
    #[cfg(feature = "ui-test")]
    let builder = if ui_acceptance {
        builder
            .plugin(tauri_plugin_wdio::init())
            .plugin(tauri_plugin_wdio_webdriver::init())
    } else {
        builder
    };
    #[cfg(not(feature = "ui-test"))]
    let builder = {
        debug_assert!(!ui_acceptance);
        builder
    };

    let builder = builder
        .manage(StageOperations::default())
        .manage(PendingOpenQueue::new(initial_open_paths))
        .manage(WebviewZoomState::default())
        .manage(AppState {
            running: Mutex::new(HashMap::new()),
            inspector: Arc::new(Mutex::new(HashMap::new())),
            next_run_id: Arc::new(AtomicU64::new(1)),
            su_offer_deferred: Mutex::new(HashSet::new()),
            writable_converged: Mutex::new(HashMap::new()),
            writable_converging: Arc::new(Mutex::new(HashSet::new())),
            last_focused_sdl3_vm_id: Arc::new(Mutex::new(None)),
            sleeping_vm_ids: Arc::new(Mutex::new(HashSet::new())),
            host_sleep_paused_vm_ids: Arc::new(Mutex::new(HashSet::new())),
            guest_settings_state: Arc::new(Mutex::new(crate::guest_settings::HostGuestSettingsState::default())),
            snapshot_ops_in_flight: Mutex::new(HashSet::new()),
            launches_in_flight: Mutex::new(HashSet::new()),
            stopped_ops_in_flight: Mutex::new(HashSet::new()),
            pending_app_quit: AtomicBool::new(false),
            library_ready: AtomicBool::new(false),
            app_quitting: AtomicBool::new(false),
        })
        .setup(|app| {
            use tauri::menu::{MenuBuilder, MenuItemBuilder, PredefinedMenuItem, SubmenuBuilder};

            // Accelerators are assigned only where they are unambiguous. Force Stop deliberately
            // has none: it is host termination of a running guest, and a destructive verb should
            // not be one keystroke away from a verb beside it in the same menu.
            let start = MenuItemBuilder::with_id("mac.start", "Start")
                .accelerator("CmdOrCtrl+Shift+R")
                .build(app)?;
            let shut_down = MenuItemBuilder::with_id("mac.shutdown", "Shut Down")
                .accelerator("CmdOrCtrl+Shift+D")
                .build(app)?;
            let restart = MenuItemBuilder::with_id("mac.restart", "Restart").build(app)?;
            let save_snapshot =
                MenuItemBuilder::with_id("mac.savesnapshot", "Save Snapshot").build(app)?;
            let suspend = MenuItemBuilder::with_id("mac.suspend", "Suspend & Close").build(app)?;
            let force_stop = MenuItemBuilder::with_id("mac.forcestop", "Force Stop").build(app)?;
            // No accelerator. Cmd-comma is the macOS shortcut for APP settings, and it used to
            // open a per-Mac document window instead -- see the IA spec, section 3.1.
            let configure = MenuItemBuilder::with_id("mac.configure", "Mac Settings…").build(app)?;
            let insert_disc =
                MenuItemBuilder::with_id("devices.insertdisc", "Insert Disc…").build(app)?;
            // No accelerator, matching insert_disc/eject_disc beside it -- none of the three
            // optical-drive items claims a keystroke.
            let software_library =
                MenuItemBuilder::with_id("devices.softwarelibrary", "Software Library…")
                    .build(app)?;
            let eject_disc =
                MenuItemBuilder::with_id("devices.ejectdisc", "Eject Disc").build(app)?;
            let attach_work_disk =
                MenuItemBuilder::with_id("devices.workdisk.attach", "Create Work Disk\u{2026}")
                    .build(app)?;
            let attach_writable_disk_image = MenuItemBuilder::with_id(
                "devices.workdisk.attachimage",
                "Attach Writable Disk Image\u{2026}",
            )
            .build(app)?;
            let detach_work_disk =
                MenuItemBuilder::with_id("devices.workdisk.detach", "Detach Work Disk")
                    .build(app)?;
            // No accelerator here on purpose. The release chord is owned by the `hotkey`
            // pref (a bitmask, default Ctrl), which the in-guest overlay already derives its
            // text from. Hardcoding Cmd-Shift-F5 gave the one verb three different spellings
            // -- this item, the toolbar tooltip, and the overlay -- and put it one modifier
            // from the system VoiceOver toggle, needing `fn` on every Mac shipped this decade.
            let lock_input =
                MenuItemBuilder::with_id("devices.lockinput", "Lock Input to Window").build(app)?;
            let release_input =
                MenuItemBuilder::with_id("devices.release", "Release Input").build(app)?;
            let full_screen = MenuItemBuilder::with_id("view.fullscreen", "Full Screen")
                .accelerator("CmdOrCtrl+Ctrl+F")
                .build(app)?;
            let seamless = MenuItemBuilder::with_id("view.seamless", "Seamless Mode")
                .build(app)?;
            let zoom_in = MenuItemBuilder::with_id("view.zoom_in", "Zoom In")
                .accelerator("CmdOrCtrl+Shift+=")
                .build(app)?;
            let zoom_out = MenuItemBuilder::with_id("view.zoom_out", "Zoom Out")
                .accelerator("CmdOrCtrl+Shift+-")
                .build(app)?;
            let zoom_reset = MenuItemBuilder::with_id("view.zoom_reset", "Actual Size")
                .accelerator("CmdOrCtrl+Shift+0")
                .build(app)?;

            // Additional per-Mac and library verbs that previously existed only as buttons.
            // The whole management layer was unreachable by keyboard or menu -- New Mac,
            // Import, Duplicate, Show Files, Bug Report and Delete were Library buttons only.
            let new_mac = MenuItemBuilder::with_id("file.newmac", "New Mac\u{2026}")
                .accelerator("CmdOrCtrl+Shift+N")
                .build(app)?;
            let import_settings =
                MenuItemBuilder::with_id("file.import", "Import SheepShaver Settings\u{2026}").build(app)?;
            let open_mac = MenuItemBuilder::with_id("file.openmac", "Open Mac").build(app)?;
            let rename = MenuItemBuilder::with_id("mac.rename", "Rename\u{2026}").build(app)?;
            let duplicate = MenuItemBuilder::with_id("mac.duplicate", "Duplicate").build(app)?;
            let show_files =
                MenuItemBuilder::with_id("mac.showfiles", "Show Files in Finder").build(app)?;
            let mark_installed =
                MenuItemBuilder::with_id("mac.markinstalled", "Finish Installation\u{2026}")
                    .build(app)?;
            let boot_installer =
                MenuItemBuilder::with_id("mac.bootinstaller", "Boot Installer Again").build(app)?;
            // No accelerator, ever. It is the one verb that destroys a Mac and its disks, and
            // it sits next to harmless neighbours.
            let delete_mac = MenuItemBuilder::with_id("mac.delete", "Delete\u{2026}").build(app)?;
            let emulator_window =
                MenuItemBuilder::with_id("view.emulatorwindow", "Show Emulator Window")
                    .build(app)?;
            let hide_emulator_window =
                MenuItemBuilder::with_id("view.hideemulatorwindow", "Hide Emulator Window")
                    .build(app)?;
            let inspector = MenuItemBuilder::with_id("view.inspector", "Inspector").build(app)?;
            let shared_folder =
                MenuItemBuilder::with_id("devices.sharedfolder", "Shared Folder\u{2026}")
                    .build(app)?;
            let bug_report =
                MenuItemBuilder::with_id("help.bugreport", "Create Bug Report\u{2026}")
                    .build(app)?;
            // Feedback lives in Help on macOS -- Safari's Report an Issue, Xcode's Report an
            // Issue -- not in File.
            let help_faq = MenuItemBuilder::with_id("help.faq", "SheepStation Help").build(app)?;
            let help_acknowledgements =
                MenuItemBuilder::with_id("help.acknowledgements", "Third-Party Acknowledgements\u{2026}")
                    .build(app)?;

            // File is library-global; every Machine item acts on one Mac. Splitting on that
            // line is what makes the target rule uniform.
            let file_menu = SubmenuBuilder::new(app, "File")
                .item(&new_mac)
                .item(&import_settings)
                .separator()
                .item(&open_mac)
                .item(&PredefinedMenuItem::close_window(app, None)?)
                .build()?;

            let machine_menu = SubmenuBuilder::new(app, "Machine")
                .item(&start)
                .item(&shut_down)
                .item(&restart)
                .separator()
                .item(&save_snapshot)
                .item(&suspend)
                .separator()
                .item(&force_stop)
                .separator()
                .item(&configure)
                .item(&rename)
                .item(&duplicate)
                .item(&show_files)
                .separator()
                .item(&mark_installed)
                .item(&boot_installer)
                .separator()
                .item(&delete_mac)
                .build()?;

            let view_menu = SubmenuBuilder::new(app, "View")
                .item(&full_screen)
                .item(&seamless)
                .separator()
                .item(&zoom_in)
                .item(&zoom_out)
                .item(&zoom_reset)
                .separator()
                .item(&emulator_window)
                .item(&hide_emulator_window)
                .item(&inspector)
                .build()?;

            // One submenu per device, each owning that device's whole lifecycle -- and, when
            // the device cannot be used, saying why at the point the user asks rather than in
            // a paragraph elsewhere. See the IA spec, section 3.9.3.
            //
            // The reason rows are built disabled and are added and removed by `sync_mac_menu`,
            // because a permanently present empty row reads as a broken menu.
            let optical_reason_item = MenuItemBuilder::with_id("devices.optical.reason", " ")
                .enabled(false)
                .build(app)?;
            let work_disk_reason_item = MenuItemBuilder::with_id("devices.workdisk.reason", " ")
                .enabled(false)
                .build(app)?;
            let shared_folder_reason_item =
                MenuItemBuilder::with_id("devices.sharedfolder.reason", " ")
                    .enabled(false)
                    .build(app)?;

            let insert_folder =
                MenuItemBuilder::with_id("devices.insertfolder", "Insert Folder\u{2026}")
                    .build(app)?;
            let optical_menu = SubmenuBuilder::new(app, "Optical Drive")
                .item(&insert_disc)
                .item(&software_library)
                .item(&insert_folder)
                .item(&eject_disc)
                .build()?;
            let work_disk_menu = SubmenuBuilder::new(app, "Work Disk")
                .item(&attach_work_disk)
                .item(&attach_writable_disk_image)
                .item(&detach_work_disk)
                .build()?;
            let shared_folder_menu = SubmenuBuilder::new(app, "Shared Folder")
                .item(&shared_folder)
                .build()?;

            let devices_menu = SubmenuBuilder::new(app, "Devices")
                .item(&optical_menu)
                .item(&work_disk_menu)
                .item(&shared_folder_menu)
                .separator()
                .item(&lock_input)
                .item(&release_input)
                .build()?;

            let help_menu = SubmenuBuilder::new(app, "Help")
                .item(&help_faq)
                .item(&help_acknowledgements)
                .separator()
                .item(&bug_report)
                .build()?;

            let app_settings = MenuItemBuilder::with_id("app.settings", "Settings\u{2026}")
                .accelerator("CmdOrCtrl+,")
                .build(app)?;
            let app_menu = SubmenuBuilder::new(app, "SheepStation")
                .item(&PredefinedMenuItem::about(app, None, None)?)
                .separator()
                .item(&app_settings)
                .separator()
                .item(&PredefinedMenuItem::services(app, None)?)
                .separator()
                .item(&PredefinedMenuItem::hide(app, None)?)
                .item(&PredefinedMenuItem::hide_others(app, None)?)
                .item(&PredefinedMenuItem::show_all(app, None)?)
                .separator()
                .item(
                    &MenuItemBuilder::with_id("app.quit", "Quit SheepStation")
                        .accelerator("CmdOrCtrl+Q")
                        .build(app)?,
                )
                .build()?;
            let edit_menu = SubmenuBuilder::new(app, "Edit")
                .item(&PredefinedMenuItem::undo(app, None)?)
                .item(&PredefinedMenuItem::redo(app, None)?)
                .separator()
                .item(&PredefinedMenuItem::cut(app, None)?)
                .item(&PredefinedMenuItem::copy(app, None)?)
                .item(&PredefinedMenuItem::paste(app, None)?)
                .item(&PredefinedMenuItem::select_all(app, None)?)
                .build()?;
            // No accelerator. Cmd-0 is a keystroke Classic Mac OS may want, and the host menu
            // bar would take it before the guest ever saw it -- macOS dispatches menu key
            // equivalents ahead of the responder chain. Reaching the Library is one click in
            // the Window menu, which is a far smaller cost than silently eating a guest key.
            let library = MenuItemBuilder::with_id("window.library", "Mac List").build(app)?;
            let window_menu = SubmenuBuilder::new(app, "Window")
                .item(&PredefinedMenuItem::minimize(app, None)?)
                .item(&PredefinedMenuItem::close_window(app, None)?)
                .separator()
                .item(&PredefinedMenuItem::bring_all_to_front(app, None)?)
                .separator()
                .item(&library)
                .build()?;

            let menu = MenuBuilder::new(app)
                .item(&app_menu)
                .item(&file_menu)
                .item(&edit_menu)
                .item(&machine_menu)
                .item(&view_menu)
                .item(&devices_menu)
                .item(&window_menu)
                .item(&help_menu)
                .build()?;
            app.set_menu(menu)?;

            app.manage(MacMenuItems {
                start,
                shut_down,
                restart,
                save_snapshot,
                suspend,
                force_stop,
                configure,
                insert_disc,
                software_library,
                insert_folder,
                eject_disc,
                attach_work_disk,
                attach_writable_disk_image,
                detach_work_disk,
                lock_input,
                release_input,
                full_screen,
                seamless,
                edit_menu,
                open_mac,
                rename,
                duplicate,
                show_files,
                mark_installed,
                boot_installer,
                delete_mac,
                emulator_window,
                hide_emulator_window,
                inspector,
                shared_folder,
                bug_report,
                optical_menu,
                optical_reason_item,
                work_disk_menu,
                work_disk_reason_item,
                shared_folder_menu,
                shared_folder_reason_item,
                window_menu: window_menu.clone(),
                window_items: std::sync::Mutex::new(Vec::new()),
            });

            // The menu acts on the front window, so the command goes to the focused window and is
            // dispatched by the same handler its buttons use -- the menu adds a route, not a
            // second implementation.
            app.on_menu_event(|app, event| {
                let id = event.id().0.clone();
                if id == "window.library" {
                    show_library_window(app);
                    return;
                }
                if let Some(label) = id.strip_prefix("window.focus.") {
                    // Offload RPC + process-tree inspection so the AppKit menu callback returns
                    // immediately, then activate on the main thread once the target PID is known.
                    let app_handle = app.clone();
                    let label = label.to_string();
                    tauri::async_runtime::spawn(async move {
                        let app_for_blocking = app_handle.clone();
                        let label_for_blocking = label.clone();
                        let pid = tauri::async_runtime::spawn_blocking(move || {
                            let app_state = app_for_blocking.state::<AppState>();
                            focus_running_vm_pid_for_menu(&label_for_blocking, &app_state)
                        })
                        .await
                        .ok()
                        .flatten();
                        let app_for_main = app_handle.clone();
                        let _ = app_handle.run_on_main_thread(move || {
                            if let Some(pid) = pid {
                                let _ = activate_macos_process_pid(pid);
                            } else if let Some(window) = app_for_main.get_webview_window(&label) {
                                let _ = window.show();
                                let _ = window.unminimize();
                                let _ = window.set_focus();
                            }
                        });
                    });
                    return;
                }
                if matches!(id.as_str(), "app.settings" | "file.import" | "file.newmac" | "help.faq" | "help.acknowledgements") {
                    // App-global: it must work with every window minimised and the app
                    // activated from the Dock, which is exactly when no window is focused.
                    //
                    // Import also belongs to the Library, even while Help is focused.
                    // Emit to the Library alone: every window listens for menu-command,
                    // so an app-wide broadcast had the Library
                    // and every open Console each racing to create the same single window, and
                    // whichever lost got "a window with label `app-settings` already exists".
                    show_library_window_for_command(app, Some(&id));
                    return;
                }
                if id == "app.quit" {
                    let idle = {
                        let app_state = app.state::<AppState>();
                        try_begin_app_quit_if_idle(&app_state).is_ok()
                    };
                    if idle {
                        // Programmatic exit, so ExitRequested carries a code and the keep-alive
                        // below stands aside. app_quitting is already true so no new launch can race.
                        app.exit(0);
                    } else {
                        // Do not orphan running Macs: raise/open Library to confirm stopping them.
                        show_library_window_for_command(app, Some("app.quit"));
                    }
                    return;
                }
                if let Some(action) = webview_zoom_action_for_menu_id(&id) {
                    if let Some((_, window)) = app
                        .webview_windows()
                        .into_iter()
                        .find(|(_, window)| window.is_focused().unwrap_or(false))
                    {
                        let zoom = app.state::<WebviewZoomState>().apply(window.label(), action);
                        let _ = window.set_zoom(zoom);
                    }
                    return;
                }
                if !frontend_menu_command(&id) {
                    return;
                }
                let target = app
                    .webview_windows()
                    .into_iter()
                    .find(|(_, window)| window.is_focused().unwrap_or(false))
                    .map(|(_, window)| window);
                if let Some(window) = target {
                    let _ = window.emit("menu-command", id);
                } else {
                    let (sdl3_vm_id, reaped_threads) = {
                        let app_state = app.state::<AppState>();
                        let preferred = app_state
                            .last_focused_sdl3_vm_id
                            .lock()
                            .ok()
                            .and_then(|guard| guard.clone());
                        let mut running = app_state
                            .running
                            .lock()
                            .unwrap_or_else(|e| e.into_inner());
                        let (_, threads) = refresh_running_vms_collecting(&mut running, &app_state.inspector);
                        let found = preferred
                            .filter(|vm_id| {
                                running.get(vm_id).is_some_and(|vm| {
                                    vm.console_transport == vm::ConsoleTransport::Sdl3
                                })
                            })
                            .or_else(|| {
                                let mut ids: Vec<_> = running
                                    .iter()
                                    .filter(|(_, vm)| {
                                        vm.console_transport == vm::ConsoleTransport::Sdl3
                                    })
                                    .map(|(vm_id, _)| vm_id.clone())
                                    .collect();
                                ids.sort();
                                ids.into_iter().next()
                            });
                        (found, threads)
                    };
                    join_reaped_threads(reaped_threads);
                    if let Some(vm_id) = sdl3_vm_id {
                        if let Some(main_win) = app.get_webview_window("main") {
                            let _ = main_win.emit(
                                "sdl3-menu-command",
                                serde_json::json!({ "id": vm_id, "menuId": id }),
                            );
                        }
                    }
                }
            });
            #[cfg(target_os = "macos")]
            {
                let app_handle_ptr =
                    Box::into_raw(Box::new(app.handle().clone())) as *mut libc::c_void;
                unsafe {
                    let _ = ns_host_power_watch_start(on_host_power_event, app_handle_ptr);
                }
            }
            Ok(())
        });

    #[cfg(feature = "ui-test")]
    let builder = builder.invoke_handler(silicon_sheep_invoke_handler![
        ui_acceptance_identity,
        ui_test_send_sdl3_pointer,
        ui_test_send_sdl3_button,
        ui_test_send_sdl3_key
    ]);
    #[cfg(not(feature = "ui-test"))]
    let builder = builder.invoke_handler(silicon_sheep_invoke_handler![]);

    let context = tauri::generate_context!();
    #[cfg(all(feature = "unclassic-dev", target_os = "macos"))]
    let context = {
        let mut context = context;
        // The dedicated launcher opens Settings or New Mac via the same
        // cold-window handoff as the File menu. No installation or guest
        // launch happens until the user selects the corresponding button.
        if std::env::var_os("NS_UNCLASSIC_KIT").is_some() && !ui_acceptance {
            if let Some(main) = context.config_mut().app.windows.iter_mut().find(|w| w.label == "main") {
                let command = if std::env::args_os().any(|arg| arg == "--new-mac") { "file.newmac" } else { "app.settings" };
                main.url = tauri::WebviewUrl::App(library_window_url(Some(command)).into());
            }
        }
        context
    };
    builder
        .build(context)
        .expect("error while building SheepStation")
        .run(|app, event| {
            if let tauri::RunEvent::WindowEvent {
                label,
                event: tauri::WindowEvent::Destroyed,
                ..
            } = &event
            {
                app.state::<WebviewZoomState>().remove(label);
                if label == "main" {
                    app.state::<AppState>()
                        .library_ready
                        .store(false, Ordering::Release);
                }
            }
            #[cfg(target_os = "macos")]
            match event {
                // Clicking the Dock icon is the first thing a Mac user tries after closing a
                // window, and until now it did nothing.
                tauri::RunEvent::Reopen { .. } => show_library_window(app),
                tauri::RunEvent::Opened { urls } => handle_run_event_opened(app, urls),
                // Closing the last window must not end the session. tao exits when the window
                // count reaches zero, which on macOS is wrong twice over: the app vanishes from
                // the Dock, and with it the menu bar that is the only remaining way back.
                //
                // `code` is None only for a user-driven exit -- closing windows -- and Some for a
                // programmatic one. Quit is explicit (app.quit calls app.exit(0)), so this cannot
                // make the app unquittable: that path always carries a code.
                tauri::RunEvent::ExitRequested {
                    code: None, api, ..
                } => api.prevent_exit(),
                tauri::RunEvent::ExitRequested {
                    code: Some(_), ..
                } => dock_emblem::apply_dock_emblem(app, None),
                _ => {}
            }
            #[cfg(not(target_os = "macos"))]
            {
                let _ = (app, event);
            }
        });
}

#[cfg(test)]
mod tests {
    #[test]
    fn console_owner_pid_must_be_the_parent_or_grandparent_process() {
        assert!(check_console_owner_pid(4242, 4242, None).is_ok());
        assert!(check_console_owner_pid(4200, 4242, Some(4200)).is_ok());
        assert!(check_console_owner_pid(4241, 4242, Some(4200)).is_err());
        assert!(check_console_owner_pid(0, 0, Some(0)).is_err());
        assert!(check_console_owner_pid(1, 1, Some(1)).is_err());
    }

    #[test]
    fn acceptance_console_owner_is_optional_and_validated() {
        let args = |v: &[&str]| v.iter().map(|s| s.to_string()).collect::<Vec<_>>();
        assert_eq!(acceptance_console_owner(&args(&["--id", "x"])).unwrap(), None);
        assert!(acceptance_console_owner(&args(&["--id", "x", "--console-owner-pid"])).is_err());
        assert!(acceptance_console_owner(&args(&["--console-owner-pid", "abc"])).is_err());
        // Any PID other than this test process's parent or grandparent is refused in every build.
        let not_parent = (std::os::unix::process::parent_id() + 1).to_string();
        assert!(acceptance_console_owner(&args(&["--console-owner-pid", &not_parent])).is_err());
    }

    #[test]
    fn acceptance_console_owner_parent_is_accepted_only_in_ui_test_builds() {
        let parent = std::os::unix::process::parent_id().to_string();
        let args = vec!["--console-owner-pid".to_string(), parent.clone()];
        let result = acceptance_console_owner(&args);
        #[cfg(feature = "ui-test")]
        assert_eq!(result.unwrap(), Some(parent.parse::<u32>().unwrap()));
        #[cfg(not(feature = "ui-test"))]
        assert!(result.unwrap_err().contains("only in ui-test builds"));
    }

    #[test]
    fn console_owner_defaults_to_this_app() {
        // The override is never set in unit tests, so the engine is told to trust this process.
        assert_eq!(console_owner_pid(), std::process::id());
    }

    use super::*;

    #[test]
    fn test_observe_samepid_restart_cli_acceptance() {
        let run_id = AtomicU64::new(1);
        let next_run_id = AtomicU64::new(2);
        let status = Mutex::new(GuestVmRuntimeStatus {
            run_id: 1,
            requested: false,
            observed: true,
            observation: Some("gen1".into()),
            vm_state: Some("vm-on".into()),
            vm_policy: Some("guest-controlled".into()),
        });
        let watch = Mutex::new(shutdown_watch::ShutdownWatch::default());
        let mut witness = native_target::NativeTargetWitness::new(
            native_target::NativeTarget::MacOs922,
        );

        assert!(!observe_samepid_restart(
            "unrelated line",
            &run_id,
            &next_run_id,
            &status,
            &watch,
            &mut witness,
            None,
            "vm-test",
        ));
        assert_eq!(run_id.load(Ordering::Acquire), 1);

        assert!(observe_samepid_restart(
            "[RESTART] machine reset/rebind complete",
            &run_id,
            &next_run_id,
            &status,
            &watch,
            &mut witness,
            None,
            "vm-test",
        ));
        assert_eq!(run_id.load(Ordering::Acquire), 2);
        let st = status.lock().unwrap();
        assert_eq!(st.run_id, 2);
        assert!(!st.observed);
        assert!(st.observation.is_none());
        assert!(st.vm_state.is_none());
        assert_eq!(st.vm_policy.as_deref(), Some("guest-controlled"));
    }

    #[cfg(feature = "ui-test")]
    #[test]
    fn ui_acceptance_identity_fails_when_acceptance_library_is_unset() {
        let err = ui_acceptance_identity().unwrap_err();
        assert!(
            err.contains("not configured"),
            "expected fail-closed error when acceptance library is unset, got: {err}"
        );
        assert!(require_ui_acceptance_configured().is_err());
    }

    #[cfg(feature = "ui-test")]
    #[test]
    fn ui_acceptance_identity_reports_canonical_library_and_pid() {
        let root = std::env::temp_dir().join(format!(
            "ns-ui-identity-test-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        std::fs::create_dir_all(&root).unwrap();
        let output = std::process::Command::new(std::env::current_exe().unwrap())
            .args([
                "--ignored",
                "--exact",
                "tests::ui_acceptance_identity_reports_canonical_library_and_pid_worker",
                "--nocapture",
            ])
            .env("NS_TEST_UI_ACCEPTANCE_IDENTITY_ROOT", &root)
            .output()
            .unwrap();
        let _ = std::fs::remove_dir_all(&root);
        assert!(
            output.status.success(),
            "identity worker failed: status={} stdout={} stderr={}",
            output.status,
            String::from_utf8_lossy(&output.stdout),
            String::from_utf8_lossy(&output.stderr)
        );
    }

    #[cfg(feature = "ui-test")]
    #[test]
    #[ignore = "isolated process so ACCEPTANCE_DIR_OVERRIDE does not leak across tests"]
    fn ui_acceptance_identity_reports_canonical_library_and_pid_worker() {
        let root = std::path::PathBuf::from(
            std::env::var_os("NS_TEST_UI_ACCEPTANCE_IDENTITY_ROOT").unwrap(),
        );
        let real_target = root.join("real-vms");
        let symlink_path = root.join("link-vms");
        std::fs::create_dir_all(&real_target).unwrap();
        #[cfg(unix)]
        std::os::unix::fs::symlink(&real_target, &symlink_path).unwrap();
        #[cfg(not(unix))]
        std::fs::create_dir_all(&symlink_path).unwrap();

        let expected = vm::set_acceptance_vm_library(symlink_path).unwrap();
        let identity = ui_acceptance_identity().unwrap();
        assert_eq!(identity.library, expected.to_string_lossy());
        assert_eq!(identity.pid, std::process::id());
        let json = serde_json::to_value(&identity).unwrap();
        assert_eq!(
            json,
            serde_json::json!({
                "library": expected.to_string_lossy(),
                "pid": std::process::id(),
            })
        );
    }

    // #3712: staging always names the cache this app reports and clears, which follows the
    // (isolated) library rather than the user's real Application Support folder.
    #[test]
    fn test_staging_names_the_library_staged_cache() {
        let root_dir = std::env::temp_dir().join(format!("ns-staged-cache-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root_dir);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup { fn drop(&mut self) { let _ = std::fs::remove_dir_all(&self.0); } }
        let _cleanup = Cleanup(root_dir.clone());
        let library = root_dir.join("VMs");
        std::fs::create_dir_all(&library).expect("library");
        vm::test_with_library_root(&library, || {
            let cache = staged_cache_dir();
            assert_eq!(cache, root_dir.join("staged"));
            let stage = stage_software_args("/media/disc.iso".into(), Some("Disc".into()), false, &cache);
            assert!(!stage.iter().any(|a| a == "--allow-file"),
                    "an ordinary stage must keep refusing lone files");
            let lone = stage_software_args("/host/Marathon".into(), None, true, &cache);
            assert!(lone.iter().any(|a| a == "--allow-file"));
            let at = stage.iter().position(|a| a == "--cache-dir").expect("--cache-dir");
            assert_eq!(stage[at + 1], cache.to_string_lossy());
            assert_eq!(&stage[..2], &["stage".to_string(), "/media/disc.iso".to_string()]);
            assert!(stage.ends_with(&["--volume-name".to_string(), "Disc".to_string()]));
            let resolve = catalog_resolve_args("entry".into(), &cache);
            let at = resolve.iter().position(|a| a == "--cache-dir").expect("--cache-dir");
            assert_eq!(resolve[at + 1], cache.to_string_lossy());
        });
    }

    #[test]
    fn test_classic_software_stage_args_and_validation() {
        let cache = Path::new("/tmp/staged-cache");
        let template = Path::new("/tmp/guest-tools/sheepstation-guest-tools-template.img");

        let with_template = classic_software_stage_args(
            vec!["graphicconverter".into(), "stuffit".into()],
            cache,
            Some(template),
        );
        assert_eq!(
            with_template,
            vec![
                "classic-software",
                "stage",
                "--ids",
                "graphicconverter",
                "stuffit",
                "--cache-dir",
                "/tmp/staged-cache",
                "--guest-tools-template",
                "/tmp/guest-tools/sheepstation-guest-tools-template.img",
                "--volume-name",
                "Classic Software",
                "--json",
                "--progress-json",
            ]
        );

        let without_template = classic_software_stage_args(
            vec!["graphicconverter".into()],
            cache,
            None,
        );
        assert_eq!(
            without_template,
            vec![
                "classic-software",
                "stage",
                "--ids",
                "graphicconverter",
                "--cache-dir",
                "/tmp/staged-cache",
                "--volume-name",
                "Classic Software",
                "--json",
                "--progress-json",
            ]
        );
        assert!(!without_template.iter().any(|a| a == "--guest-tools-template"));

        let empty_ids = classic_software_stage_args(vec![], cache, None);
        assert!(!empty_ids.iter().any(|a| a == "--ids"));
        assert!(validate_classic_software_ids(&[]).is_err());
        assert!(validate_classic_software_ids(&["   ".into()]).is_err());
        assert!(validate_classic_software_ids(&["graphicconverter".into()]).is_ok());
    }

    // #3712: for a normal launch the cache is unchanged -- the same folder `sheep stage` used by
    // default (DEFAULT_STAGE_CACHE in SheepShaver/tools/sheep), so real users see no difference.
    // macOS only: the equivalence is a property of macOS's data dir (~/Library/Application
    // Support), which is where `sheep` hard-codes its default. SheepStation ships for macOS; on
    // Linux CI the app's data dir is ~/.local/share, and there passing --cache-dir simply makes
    // staging use the same folder the app already reports and clears.
    #[cfg(target_os = "macos")]
    #[test]
    fn test_default_staged_cache_is_sheeps_own_default() {
        // The real function with no library override in force, against `sheep`'s own default
        // (DEFAULT_STAGE_CACHE = Path.home() / "Library" / "Application Support" / "SheepStation"
        // / "staged"), so a normal launch stages exactly where it always did.
        let sheep = include_str!("../../../SheepShaver/tools/sheep");
        let parts = ["Library", "Application Support", "SheepStation", "staged"];
        let python = format!("DEFAULT_STAGE_CACHE = Path.home() / {}",
            parts.iter().map(|p| format!("\"{p}\"")).collect::<Vec<_>>().join(" / "));
        assert!(sheep.contains(&python), "sheep's DEFAULT_STAGE_CACHE changed: {python}");
        let mut sheep_default = dirs::home_dir().expect("home dir");
        for part in parts { sheep_default.push(part); }
        crate::vm::test_without_library_override(|| {
            assert_eq!(staged_cache_dir(), sheep_default);
        });
    }

    #[test]
    fn test_rpc_ui_snapshot_releases_running_lock_during_io() {
        use std::fs;
        use std::io::{Read, Write};
        use std::os::unix::net::UnixListener;

        let root_dir = std::env::temp_dir().join(format!(
            "ns-ui-snapshot-lock-{}",
            std::process::id()
        ));
        let socket_path = std::path::PathBuf::from(format!(
            "/tmp/ns-ui-snap-{}.sock",
            std::process::id()
        ));
        let _ = fs::remove_dir_all(&root_dir);
        let _ = fs::remove_file(&socket_path);
        struct Cleanup(std::path::PathBuf, std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = fs::remove_dir_all(&self.0);
                let _ = fs::remove_file(&self.1);
            }
        }
        let _cleanup = Cleanup(root_dir.clone(), socket_path.clone());

        let library = root_dir.join("VMs");
        let vm_id = "snapshot-lock-test.sheepvm";
        let vm_dir = library.join(vm_id);
        fs::create_dir_all(&vm_dir).expect("vm dir");
        let listener = UnixListener::bind(&socket_path).expect("bind rpc socket");
        fs::write(vm_dir.join("rpc_socket"), socket_path.to_string_lossy().as_bytes())
            .expect("write rpc_socket");

        vm::test_with_library_root(&library, || {
            let state = Arc::new(AppState {
                running: Mutex::new(HashMap::new()),
                inspector: Arc::new(Mutex::new(HashMap::new())),
                next_run_id: Arc::new(AtomicU64::new(1)),
                su_offer_deferred: Mutex::new(HashSet::new()),
            writable_converged: Mutex::new(HashMap::new()),
            writable_converging: Arc::new(Mutex::new(HashSet::new())),
                last_focused_sdl3_vm_id: Arc::new(Mutex::new(None)),
            sleeping_vm_ids: Arc::new(Mutex::new(HashSet::new())),
            host_sleep_paused_vm_ids: Arc::new(Mutex::new(HashSet::new())),
            guest_settings_state: Arc::new(Mutex::new(crate::guest_settings::HostGuestSettingsState::default())),
            snapshot_ops_in_flight: Mutex::new(HashSet::new()),
            launches_in_flight: Mutex::new(HashSet::new()),
            stopped_ops_in_flight: Mutex::new(HashSet::new()),
            pending_app_quit: AtomicBool::new(false),
            library_ready: AtomicBool::new(false),
            app_quitting: AtomicBool::new(false),
            });

            assert_eq!(
                rpc_ui_snapshot_for_state(vm_id, &state).unwrap_err(),
                "That Mac is not running"
            );

            let child = std::process::Command::new("/bin/sh")
                .args(["-c", "exit 0"])
                .spawn()
                .expect("dummy child");
            let lease = vm::lock_storage(vm_id).expect("storage lock");
            state.running.lock().unwrap().insert(
                vm_id.to_string(),
                RunningVm {
                    child,
                    startup_sound: None,
                    console_transport: crate::vm::ConsoleTransport::Sdl3,
                    launched_at_ms: 0,
                    run_id: Arc::new(AtomicU64::new(1)),
                    rpc: None,
                    rpc_borrowed: false,
                    managed_by_sheep: false,
                    rom_selection: None,
                    _companion: None,
                    unclassic_disk_attached: false,
                    guest_services: None,
                    _storage_lock: lease,
                    env_vars: None,
                    resolved_machine_type: None,
                    guest_vm_runtime_status: Arc::new(Mutex::new(GuestVmRuntimeStatus::default())),
                    launch_queue: Arc::new(Mutex::new(LaunchQueueState::default())),
                    shutdown_watch: Arc::new(Mutex::new(crate::shutdown_watch::ShutdownWatch::default())),
                    thumbnail_stop: ThumbnailStopSignal::new(),
                    reader_thread: None,
                    event_thread: None,
                    thumbnail_thread: None,
                    printer_watcher: None,
                    pending_restore_swap_guard: None,
                },
            );

            let state_srv = Arc::clone(&state);
            let payload = br#"{"schemaVersion":1,"frontApp":"Finder"}"#;
            let server = std::thread::spawn(move || {
                let (mut stream, _) = listener.accept().expect("accept");
                let mut req = [0u8; 12];
                stream.read_exact(&mut req).expect("read rpc frame");
                let method = i32::from_be_bytes(req[4..8].try_into().unwrap());
                assert_eq!(method, rpc_client::METHOD_UI_SNAPSHOT);

                // While the client is blocked awaiting our reply, state.running must NOT be locked.
                let lock_free = state_srv.running.try_lock().is_ok();

                for word in [-3003i32, -2004i32, payload.len() as i32] {
                    stream.write_all(&word.to_be_bytes()).expect("write header");
                }
                stream.write_all(payload).expect("write payload");
                stream.write_all(&(-3002i32).to_be_bytes()).expect("write ack");
                lock_free
            });

            let result = rpc_ui_snapshot_for_state(vm_id, &state).expect("snapshot");
            let lock_free_during_io = server.join().expect("server join");
            assert!(
                lock_free_during_io,
                "state.running.lock() must not be held across blocking UDS I/O"
            );
            assert_eq!(result, std::str::from_utf8(payload).unwrap());

            let mut running = state.running.lock().unwrap();
            let mut rv = running.remove(vm_id).unwrap();
            assert!(!rv.rpc_borrowed);
            assert!(rv.rpc.is_some());
            let _ = rv.child.wait();
        });
    }

    #[test]
    fn parse_snapshot_restore_refusal_extracts_reason_only_for_refused_lines() {
        assert_eq!(
            parse_snapshot_restore_refusal(
                "[SNAPSHOT-RESTORE] status=refused reason=disk 'ata0' sha256 mismatch (modified disk refused): snapshot=aa runtime=bb"
            ),
            Some("disk 'ata0' sha256 mismatch (modified disk refused): snapshot=aa runtime=bb".to_string())
        );
        assert_eq!(
            parse_snapshot_restore_refusal(
                "2026-12-11T12:00:00Z [SNAPSHOT-RESTORE] status=refused reason=RAM size mismatch   "
            ),
            Some("RAM size mismatch".to_string())
        );
        assert_eq!(
            parse_snapshot_restore_refusal("[SNAPSHOT-RESTORE] status=refused reason=   "),
            None
        );
        assert_eq!(
            parse_snapshot_restore_refusal("[SNAPSHOT-RESTORE] status=ok path=/tmp/bundle ms=758"),
            None
        );
    }

    #[test]
    fn parse_open_paths_handles_flags_urls_and_refuses_missing_values() {
        let s = |v: &[&str]| v.iter().map(|x| (*x).to_string()).collect::<Vec<_>>();
        assert_eq!(parse_open_paths_from_args(&s(&["SheepStation"])).unwrap(), Vec::<String>::new());
        assert_eq!(
            parse_open_paths_from_args(&s(&[
                "SheepStation",
                "--open",
                "/Users/test/My Mac.sheepstation",
                "--open=/Users/test/Old.sheepvm",
                "--open",
                "file:///Users/test/Disk%201.dsk",
            ]))
            .unwrap(),
            vec![
                "/Users/test/My Mac.sheepstation",
                "/Users/test/Old.sheepvm",
                "/Users/test/Disk 1.dsk",
            ]
        );
        assert!(parse_open_paths_from_args(&s(&["SheepStation", "--open"])).is_err());
        assert!(parse_open_paths_from_args(&s(&["SheepStation", "--open="])).is_err());
        assert!(parse_open_paths_from_args(&s(&["SheepStation", "--open", "--other"])).is_err());
    }

    #[test]
    fn pending_open_queue_preserves_cold_start_and_drains_atomically() {
        let queue = PendingOpenQueue::new(vec!["/a.sheepstation".into()]);
        queue.enqueue(vec!["".into(), "/b.sheepvm".into()]);
        assert_eq!(queue.drain(), vec!["/a.sheepstation", "/b.sheepvm"]);
        assert!(queue.drain().is_empty());
    }

    #[cfg(target_os = "macos")]
    #[test]
    fn opened_urls_to_paths_decodes_file_urls_and_skips_non_file_schemes() {
        let urls = vec![
            tauri::Url::parse("file:///Users/test/My%20Mac.sheepstation").unwrap(),
            tauri::Url::parse("file:///Users/test/Legacy.sheepvm/").unwrap(),
            tauri::Url::parse("https://example.com/ignored").unwrap(),
        ];
        assert_eq!(
            opened_urls_to_paths(&urls),
            vec!["/Users/test/My Mac.sheepstation", "/Users/test/Legacy.sheepvm"]
        );
    }

    #[test]
    fn view_menu_declares_zoom_items_with_accelerators_and_clamped_bounds() {
        assert!((WEBVIEW_ZOOM_MIN - 0.75).abs() < f64::EPSILON);
        assert!((WEBVIEW_ZOOM_MAX - 2.0).abs() < f64::EPSILON);
        assert!((WEBVIEW_ZOOM_DEFAULT - 1.0).abs() < f64::EPSILON);

        assert_eq!(webview_zoom_action_for_menu_id("view.zoom_in"), Some(WebviewZoomAction::In));
        assert_eq!(webview_zoom_action_for_menu_id("view.zoom_out"), Some(WebviewZoomAction::Out));
        assert_eq!(webview_zoom_action_for_menu_id("view.zoom_reset"), Some(WebviewZoomAction::Reset));
        assert_eq!(webview_zoom_action_for_menu_id("view.fullscreen"), None);

        assert!(!frontend_menu_command("view.zoom_in"));
        assert!(!frontend_menu_command("view.zoom_out"));
        assert!(!frontend_menu_command("view.zoom_reset"));

        let up = next_webview_zoom(WEBVIEW_ZOOM_DEFAULT, WebviewZoomAction::In);
        assert!(up > WEBVIEW_ZOOM_DEFAULT && up <= WEBVIEW_ZOOM_MAX);
        assert!((next_webview_zoom(WEBVIEW_ZOOM_MAX, WebviewZoomAction::In) - WEBVIEW_ZOOM_MAX).abs() < f64::EPSILON);

        let down = next_webview_zoom(WEBVIEW_ZOOM_DEFAULT, WebviewZoomAction::Out);
        assert!(down < WEBVIEW_ZOOM_DEFAULT && down >= WEBVIEW_ZOOM_MIN);
        assert!((next_webview_zoom(WEBVIEW_ZOOM_MIN, WebviewZoomAction::Out) - WEBVIEW_ZOOM_MIN).abs() < f64::EPSILON);
        assert!((next_webview_zoom(1.5, WebviewZoomAction::Reset) - WEBVIEW_ZOOM_DEFAULT).abs() < f64::EPSILON);

        let state = WebviewZoomState::default();
        let z1 = state.apply("main", WebviewZoomAction::In);
        assert!(z1 > 1.0);
        assert!((state.apply("help", WebviewZoomAction::Reset) - 1.0).abs() < f64::EPSILON);
        assert!((state.apply("main", WebviewZoomAction::Reset) - 1.0).abs() < f64::EPSILON);
        state.remove("main");

        let src = include_str!("main.rs");
        assert!(src.contains("MenuItemBuilder::with_id(\"view.zoom_in\", \"Zoom In\")"));
        assert!(src.contains("MenuItemBuilder::with_id(\"view.zoom_out\", \"Zoom Out\")"));
        assert!(src.contains("MenuItemBuilder::with_id(\"view.zoom_reset\", \"Actual Size\")"));
        assert!(src.contains(".accelerator(\"CmdOrCtrl+Shift+=\")"));
        assert!(src.contains(".accelerator(\"CmdOrCtrl+Shift+-\")"));
        assert!(src.contains(".accelerator(\"CmdOrCtrl+Shift+0\")"));
    }


    fn test_app_state() -> AppState {
        AppState {
            running: Mutex::new(HashMap::new()),
            inspector: Arc::new(Mutex::new(HashMap::new())),
            next_run_id: Arc::new(AtomicU64::new(1)),
            su_offer_deferred: Mutex::new(HashSet::new()),
            writable_converged: Mutex::new(HashMap::new()),
            writable_converging: Arc::new(Mutex::new(HashSet::new())),
            last_focused_sdl3_vm_id: Arc::new(Mutex::new(None)),
            sleeping_vm_ids: Arc::new(Mutex::new(HashSet::new())),
            host_sleep_paused_vm_ids: Arc::new(Mutex::new(HashSet::new())),
            guest_settings_state: Arc::new(Mutex::new(
                crate::guest_settings::HostGuestSettingsState::default(),
            )),
            snapshot_ops_in_flight: Mutex::new(HashSet::new()),
            launches_in_flight: Mutex::new(HashSet::new()),
            stopped_ops_in_flight: Mutex::new(HashSet::new()),
            pending_app_quit: AtomicBool::new(false),
            library_ready: AtomicBool::new(false),
            app_quitting: AtomicBool::new(false),
        }
    }

    #[test]
    fn unclassic_duplicate_launch_reservation_blocks_overlap_and_releases_on_drop() {
        let running: Mutex<HashMap<String, ()>> = Mutex::new(HashMap::new());
        let launches_in_flight: Mutex<HashSet<String>> = Mutex::new(HashSet::new());

        let first = LaunchReservationGuard::acquire_from_maps(&running, &launches_in_flight, "mac-a")
            .expect("first launch reservation should succeed");
        let overlap = LaunchReservationGuard::acquire_from_maps(&running, &launches_in_flight, "mac-a")
            .err()
            .expect("overlapping launch of same Mac must be refused");
        assert!(overlap.contains("already starting"), "{overlap}");

        // A different Mac can still launch concurrently.
        let other = LaunchReservationGuard::acquire_from_maps(&running, &launches_in_flight, "mac-b")
            .expect("distinct Mac reservation should succeed");
        drop(other);

        // Dropping the first guard (e.g. on prepare failure) releases the reservation for retry.
        drop(first);
        let retry = LaunchReservationGuard::acquire_from_maps(&running, &launches_in_flight, "mac-a")
            .expect("retry after guard drop should succeed");
        drop(retry);

        // Once inserted into running, reservation fails with already running.
        running.lock().unwrap().insert("mac-a".into(), ());
        let already_running =
            LaunchReservationGuard::acquire_from_maps(&running, &launches_in_flight, "mac-a")
                .err()
                .expect("already-running Mac must be refused");
        assert!(already_running.contains("already running"), "{already_running}");
    }

    #[cfg(target_os = "macos")]
    #[test]
    fn unclassic_toggle_validates_eligibility_ram_and_runtime_on_reenable() {
        let root_dir = std::env::temp_dir().join(format!(
            "ns-unclassic-toggle-validation-{}",
            std::process::id()
        ));
        let _ = std::fs::remove_dir_all(&root_dir);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = std::fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root_dir.clone());

        let library = root_dir.join("VMs");
        let vm_id = "uc-toggle.sheepvm";
        let vm_dir = library.join(vm_id);
        std::fs::create_dir_all(&vm_dir).unwrap();

        let original_token = "a".repeat(32);
        let profile: vm::VmProfile = serde_json::from_value(serde_json::json!({
            "id": vm_id,
            "name": "UC Toggle Test",
            "rom_path": "",
            "ram_mb": 256,
            "disk_paths": [],
            "cd_path": "",
            "screen": "win/800/600",
            "machine_target": "newworld",
            "os_target": "macos922",
            "storage_topology": "native-separate-v1",
            "newworld_boot_role": "installed",
            "ati_graphics": true,
            "graphics_policy_version": 1,
            "unclassic": { "enabled": true, "token": original_token }
        }))
        .unwrap();
        std::fs::write(
            library.join("vms.json"),
            serde_json::to_vec(&vec![profile]).unwrap(),
        )
        .unwrap();

        let valid_kit = root_dir.join("valid-kit");
        unclassic_runtime::tests::write_valid_runtime_kit(&valid_kit);
        let missing_kit = root_dir.join("missing-kit");

        let state = test_app_state();
        vm::test_with_library_root(&library, || {
            // 1. Turning off always succeeds, even when runtime is missing and RAM is low.
            unclassic_runtime::tests::test_with_managed_runtime_dir(
                Some(missing_kit.clone()),
                || {
                    update_vm_setting_for_state(vm_id, "unclassic", "off", &state)
                        .expect("turning UnClassic off must always succeed");
                },
            );
            let after_off = vm::get_profile(vm_id).unwrap();
            assert!(!after_off.unclassic.as_ref().unwrap().enabled);

            // 2. Re-enabling fails when runtime is missing, even though profile.unclassic is Some.
            unclassic_runtime::tests::test_with_managed_runtime_dir(
                Some(missing_kit.clone()),
                || {
                    let err = update_vm_setting_for_state(vm_id, "unclassic", "on", &state)
                        .unwrap_err();
                    assert!(err.contains("Linux runtime"), "{err}");
                },
            );
            assert!(!vm::get_profile(vm_id).unwrap().unclassic.unwrap().enabled);

            // 3. Re-enabling fails when RAM was lowered below 128 MB, even with a valid runtime.
            vm::update_metadata(vm_id, |p| p.ram_mb = 64).unwrap();
            unclassic_runtime::tests::test_with_managed_runtime_dir(
                Some(valid_kit.clone()),
                || {
                    let err = update_vm_setting_for_state(vm_id, "unclassic", "on", &state)
                        .unwrap_err();
                    assert!(err.contains("at least 128 MB"), "{err}");
                },
            );
            assert!(!vm::get_profile(vm_id).unwrap().unclassic.unwrap().enabled);

            // 4. Re-enabling fails when profile is ineligible (e.g. New Classic), even with valid RAM/runtime.
            vm::update_metadata(vm_id, |p| {
                p.ram_mb = 256;
                p.system_architecture = Some("newclassic".into());
            })
            .unwrap();
            unclassic_runtime::tests::test_with_managed_runtime_dir(
                Some(valid_kit.clone()),
                || {
                    let err = update_vm_setting_for_state(vm_id, "unclassic", "on", &state)
                        .unwrap_err();
                    assert!(err.contains("Coherent Memory"), "{err}");
                },
            );
            assert!(!vm::get_profile(vm_id).unwrap().unclassic.unwrap().enabled);

            // 5. Restoring eligibility + valid runtime allows re-enabling and preserves original token.
            vm::update_metadata(vm_id, |p| {
                p.system_architecture = None;
            })
            .unwrap();
            unclassic_runtime::tests::test_with_managed_runtime_dir(
                Some(valid_kit.clone()),
                || {
                    update_vm_setting_for_state(vm_id, "unclassic", "on", &state)
                        .expect("valid re-enable must succeed");
                },
            );
            let after_on = vm::get_profile(vm_id).unwrap();
            let uc_json = serde_json::to_value(after_on.unclassic.unwrap()).unwrap();
            assert_eq!(uc_json["enabled"], serde_json::json!(true));
            assert_eq!(uc_json["token"], serde_json::json!("a".repeat(32)));
        });
    }

    #[test]
    fn unclassic_has_active_mac_blocks_runtime_removal() {
        let root_dir = std::env::temp_dir().join(format!(
            "ns-unclassic-active-guard-{}",
            std::process::id()
        ));
        let _ = std::fs::remove_dir_all(&root_dir);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = std::fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root_dir.clone());

        let library = root_dir.join("VMs");
        let vm_id = "uc-active.sheepvm";
        let vm_dir = library.join(vm_id);
        std::fs::create_dir_all(&vm_dir).unwrap();
        let profile: vm::VmProfile = serde_json::from_value(serde_json::json!({
            "id": vm_id,
            "name": "UC Active Test",
            "rom_path": "",
            "ram_mb": 256,
            "disk_paths": [],
            "cd_path": "",
            "screen": "win/800/600",
            "machine_target": "newworld",
            "os_target": "macos922",
            "storage_topology": "native-separate-v1",
            "newworld_boot_role": "installed",
            "ati_graphics": true,
            "graphics_policy_version": 1,
            "unclassic": { "enabled": true, "token": "b".repeat(32) }
        }))
        .unwrap();
        std::fs::write(
            library.join("vms.json"),
            serde_json::to_vec(&vec![profile]).unwrap(),
        )
        .unwrap();

        let kit = root_dir.join("runtime");
        unclassic_runtime::tests::write_valid_runtime_kit(&kit);

        vm::test_with_library_root(&library, || {
            let state = test_app_state();
            assert!(!state.has_active_unclassic_mac());

            // In-flight launch of an UnClassic-enabled Mac blocks runtime removal, duplicate/delete guards, and a second concurrent UnClassic Mac.
            let guard = LaunchReservationGuard::acquire(&state, vm_id).unwrap();
            assert!(state.has_active_unclassic_mac());
            assert!(!state.conflicting_active_unclassic_mac(vm_id));
            assert!(state.conflicting_active_unclassic_mac("other-vm.sheepvm"));
            assert!(delete_vm_when_stopped_with_inflight(
                vm_id,
                &state.running,
                Some(&state.launches_in_flight),
            )
            .is_err());
            assert!(state
                .ensure_vm_idle(vm_id, "running", "launching")
                .is_err());
            assert!(
                unclassic_runtime::remove_unclassic_runtime_in_checked(&kit, || {
                    state.has_active_unclassic_mac()
                })
                .is_err()
            );
            assert!(kit.exists());
            drop(guard);
            assert!(!state.has_active_unclassic_mac());
            assert!(!state.conflicting_active_unclassic_mac("other-vm.sheepvm"));
            assert!(snapshot_restore_unclassic_refusal(&vm::get_profile(vm_id).unwrap()).is_some());

            // Active running Mac with an UnClassic companion session blocks runtime removal.
            let child = std::process::Command::new("/bin/sh")
                .args(["-c", "exit 0"])
                .spawn()
                .unwrap();
            let lease = vm::lock_storage(vm_id).unwrap();
            state.running.lock().unwrap().insert(
                vm_id.to_string(),
                RunningVm {
                    child,
                    startup_sound: None,
                    console_transport: crate::vm::ConsoleTransport::Sdl3,
                    launched_at_ms: 0,
                    run_id: Arc::new(AtomicU64::new(1)),
                    rpc: None,
                    rpc_borrowed: false,
                    managed_by_sheep: true,
                    rom_selection: None,
                    _companion: Some(unclassic_mac::Session::test_stub()),
                    unclassic_disk_attached: false,
                    guest_services: None,
                    _storage_lock: lease,
                    env_vars: None,
                    resolved_machine_type: None,
                    guest_vm_runtime_status: Arc::new(Mutex::new(GuestVmRuntimeStatus::default())),
                    launch_queue: Arc::new(Mutex::new(LaunchQueueState::default())),
                    shutdown_watch: Arc::new(Mutex::new(
                        crate::shutdown_watch::ShutdownWatch::default(),
                    )),
                    thumbnail_stop: ThumbnailStopSignal::new(),
                    reader_thread: None,
                    event_thread: None,
                    thumbnail_thread: None,
                    printer_watcher: None,
                    pending_restore_swap_guard: None,
                },
            );
            assert!(state.has_active_unclassic_mac());
            assert!(
                unclassic_runtime::remove_unclassic_runtime_in_checked(&kit, || {
                    state.has_active_unclassic_mac()
                })
                .is_err()
            );

            let mut rv = state.running.lock().unwrap().remove(vm_id).unwrap();
            let _ = rv.child.wait();
            assert!(!state.has_active_unclassic_mac());
            unclassic_runtime::remove_unclassic_runtime_in_checked(&kit, || {
                state.has_active_unclassic_mac()
            })
            .unwrap();
            assert!(!kit.exists());
        });
    }

    #[test]
    fn inspector_window_label_allows_only_inspector_windows() {
        assert!(is_inspector_window_label("inspector"));
        assert!(is_inspector_window_label("inspector-1"));
        assert!(!is_inspector_window_label("main"));
        assert!(!is_inspector_window_label("settings"));
        assert!(!is_inspector_window_label("inspector_foo"));
    }

    #[test]
    fn profile_sessions_dir_creates_private_directory_and_rejects_symlink() {
        let root_dir = std::env::temp_dir().join(format!("ns-profile-dir-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root_dir);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = std::fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root_dir.clone());
        let library = root_dir.join("VMs");
        std::fs::create_dir_all(&library).expect("library");

        vm::test_with_library_root(&library, || {
            let dir = profile_sessions_dir().expect("create profile_sessions_dir");
            assert_eq!(dir, root_dir.join("profile-sessions"));
            let meta = std::fs::symlink_metadata(&dir).expect("metadata");
            assert!(meta.is_dir());
            assert!(!meta.file_type().is_symlink());
            #[cfg(unix)]
            {
                use std::os::unix::fs::PermissionsExt;
                assert_eq!(meta.permissions().mode() & 0o777, 0o700);
            }

            std::fs::remove_dir_all(&dir).expect("remove dir");
            let decoy = root_dir.join("decoy-dir");
            std::fs::create_dir_all(&decoy).expect("decoy");
            #[cfg(unix)]
            {
                std::os::unix::fs::symlink(&decoy, &dir).expect("symlink");
                assert!(profile_sessions_dir().is_err());
            }
        });
    }

    #[test]
    fn save_profile_session_to_dir_hardens_permissions_uniqueness_size_and_symlinks() {
        let root_dir = std::env::temp_dir().join(format!("ns-save-prof-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root_dir);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = std::fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root_dir.clone());
        let sessions_dir = root_dir.join("sessions");
        std::fs::create_dir_all(&sessions_dir).expect("sessions dir");

        let p1 = save_profile_session_to_dir(&sessions_dir, r#"{"a":1}"#).expect("save 1");
        let p2 = save_profile_session_to_dir(&sessions_dir, r#"{"a":2}"#).expect("save 2");
        assert_ne!(p1, p2);
        assert_eq!(std::fs::read_to_string(&p1).unwrap(), r#"{"a":1}"#);
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            let mode = std::fs::symlink_metadata(&p1).unwrap().permissions().mode() & 0o777;
            assert_eq!(mode, 0o600);
        }

        let oversized = "x".repeat(MAX_PROFILE_SESSION_BYTES + 1);
        assert!(save_profile_session_to_dir(&sessions_dir, &oversized).is_err());

        let symlink_dir = root_dir.join("symlink-sessions");
        #[cfg(unix)]
        {
            std::os::unix::fs::symlink(&sessions_dir, &symlink_dir).expect("symlink dir");
            assert!(save_profile_session_to_dir(&symlink_dir, "{}").is_err());
        }
    }

    #[test]
    fn read_scoped_inspector_file_enforces_roots_traversal_symlinks_and_cap() {
        let root_dir = std::env::temp_dir().join(format!("ns-read-scoped-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root_dir);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = std::fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root_dir.clone());

        let allowed_sessions = root_dir.join("profile-sessions");
        let allowed_vms = root_dir.join("VMs");
        let vm_logs = allowed_vms.join("Mac.sheepvm").join("logs");
        let outside_dir = root_dir.join("outside");
        std::fs::create_dir_all(&allowed_sessions).expect("sessions");
        std::fs::create_dir_all(&vm_logs).expect("vm logs");
        std::fs::create_dir_all(&outside_dir).expect("outside");

        let ok_session = allowed_sessions.join("s1.sheepshaver-profile");
        let ok_log = vm_logs.join("run.log");
        let outside_file = outside_dir.join("secret.txt");
        std::fs::write(&ok_session, "session-ok").expect("write session");
        std::fs::write(&ok_log, "log-ok").expect("write log");
        std::fs::write(&outside_file, "secret").expect("write outside");

        let roots = vec![allowed_sessions.clone(), allowed_vms.clone()];

        assert_eq!(
            read_scoped_inspector_file(&ok_session, &roots, 1024).unwrap(),
            "session-ok"
        );
        assert_eq!(
            read_scoped_inspector_file(&ok_log, &roots, 1024).unwrap(),
            "log-ok"
        );
        assert!(read_scoped_inspector_file(Path::new(""), &roots, 1024).is_err());
        assert!(read_scoped_inspector_file(Path::new("relative.log"), &roots, 1024).is_err());
        assert!(read_scoped_inspector_file(&outside_file, &roots, 1024).is_err());

        let traversal = allowed_sessions.join("..").join("outside").join("secret.txt");
        assert!(read_scoped_inspector_file(&traversal, &roots, 1024).is_err());

        let sub_dir = allowed_sessions.join("sub");
        std::fs::create_dir_all(&sub_dir).expect("sub");
        let in_root_parent_dir = sub_dir.join("..").join("s1.sheepshaver-profile");
        assert!(read_scoped_inspector_file(&in_root_parent_dir, &roots, 1024).is_err());

        let big_file = allowed_sessions.join("big.json");
        std::fs::write(&big_file, "0123456789").expect("write big");
        assert!(read_scoped_inspector_file(&big_file, &roots, 5).is_err());
        assert_eq!(
            read_scoped_inspector_file(&big_file, &roots, 10).unwrap(),
            "0123456789"
        );

        #[cfg(unix)]
        {
            let link_out = allowed_sessions.join("escape.log");
            std::os::unix::fs::symlink(&outside_file, &link_out).expect("symlink leaf");
            assert!(read_scoped_inspector_file(&link_out, &roots, 1024).is_err());

            let link_dir = allowed_sessions.join("link-out-dir");
            std::os::unix::fs::symlink(&outside_dir, &link_dir).expect("symlink ancestor");
            assert!(read_scoped_inspector_file(&link_dir.join("secret.txt"), &roots, 1024).is_err());
        }
    }

    #[test]
    fn vm_launch_info_serializes_unclassic_disk_attached() {
        let info = VmLaunchInfo {
            launched_at_ms: 1234,
            run_id: 7,
            unclassic_disk_attached: true,
        };
        let value = serde_json::to_value(&info).unwrap();
        assert_eq!(value["launchedAtMs"], 1234);
        assert_eq!(value["runId"], 7);
        assert_eq!(value["unclassicDiskAttached"], true);
    }

    #[test]
    fn launch_reservation_releases_on_panic_and_keeps_running_unlocked() {
        let state = Arc::new(test_app_state());
        let state_panic = Arc::clone(&state);
        let panicked = std::panic::catch_unwind(std::panic::AssertUnwindSafe(move || {
            let _guard = LaunchReservationGuard::acquire_with_messages(
                &state_panic,
                "mac-panic",
                "running",
                "starting",
            )
            .unwrap();
            assert!(
                state_panic.running.try_lock().is_ok(),
                "state.running must be released while launch reservation is held"
            );
            panic!("simulated spawn failure");
        }));
        assert!(panicked.is_err());

        // Panic unwind must drop the guard so the reservation can be re-acquired.
        let barrier = Arc::new(std::sync::Barrier::new(2));
        let mut handles = Vec::new();
        for _ in 0..2 {
            let s = Arc::clone(&state);
            let b = Arc::clone(&barrier);
            handles.push(std::thread::spawn(move || {
                b.wait();
                let res = LaunchReservationGuard::acquire_with_messages(
                    &s,
                    "mac-panic",
                    "running",
                    "starting",
                );
                let ok = res.is_ok();
                if let Ok(_g) = res {
                    std::thread::sleep(std::time::Duration::from_millis(25));
                }
                ok
            }));
        }
        let successes: usize = handles
            .into_iter()
            .map(|h| h.join().unwrap())
            .filter(|ok| *ok)
            .count();
        assert_eq!(successes, 1, "exactly one concurrent launcher must win reservation");

        let reacquired = LaunchReservationGuard::acquire_with_messages(
            &state,
            "mac-panic",
            "running",
            "starting",
        );
        assert!(reacquired.is_ok());
    }

    #[cfg(unix)]
    #[test]
    fn app_quit_gates_on_live_running_vms_and_reaps_exited_children() {
        use std::fs;
        use std::time::Duration;

        let root_dir = std::env::temp_dir().join(format!("ns-app-quit-gate-{}", std::process::id()));
        let _ = fs::remove_dir_all(&root_dir);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root_dir.clone());
        let library = root_dir.join("VMs");
        let vm_id = "quit-gate.sheepvm";
        let vm_dir = library.join(vm_id);
        fs::create_dir_all(&vm_dir).unwrap();
        let profile: vm::VmProfile = serde_json::from_value(serde_json::json!({
            "id": vm_id,
            "name": "Quit Gate Test",
            "rom_path": "",
            "ram_mb": 256,
            "disk_paths": [],
            "cd_path": "",
            "screen": "win/800/600",
            "machine_target": "newworld",
            "os_target": "macos922",
            "storage_topology": "native-separate-v1",
            "newworld_boot_role": "installed",
            "ati_graphics": true,
            "graphics_policy_version": 1,
        }))
        .unwrap();
        fs::write(library.join("vms.json"), serde_json::to_vec(&vec![profile]).unwrap()).unwrap();

        vm::test_with_library_root(&library, || {
            let state = test_app_state();
            assert!(active_running_vm_ids_for_quit(&state).is_empty());

            // pending_app_quit swap returns true once then clears.
            state.pending_app_quit.store(true, Ordering::Release);
            assert!(state.pending_app_quit.swap(false, Ordering::AcqRel));
            assert!(!state.pending_app_quit.swap(false, Ordering::AcqRel));

            let make_rv = |cmd: &str| {
                let child = std::process::Command::new("/bin/sh")
                    .args(["-c", cmd])
                    .spawn()
                    .unwrap();
                let lease = vm::lock_storage(vm_id).unwrap();
                RunningVm {
                    child,
                    startup_sound: None,
                    console_transport: crate::vm::ConsoleTransport::Sdl3,
                    launched_at_ms: 0,
                    run_id: Arc::new(AtomicU64::new(1)),
                    rpc: None,
                    rpc_borrowed: false,
                    managed_by_sheep: false,
                    rom_selection: None,
                    _companion: None,
                    unclassic_disk_attached: false,
                    guest_services: None,
                    _storage_lock: lease,
                    env_vars: None,
                    resolved_machine_type: None,
                    guest_vm_runtime_status: Arc::new(Mutex::new(GuestVmRuntimeStatus::default())),
                    launch_queue: Arc::new(Mutex::new(LaunchQueueState::default())),
                    shutdown_watch: Arc::new(Mutex::new(crate::shutdown_watch::ShutdownWatch::default())),
                    thumbnail_stop: ThumbnailStopSignal::new(),
                    reader_thread: None,
                    event_thread: None,
                    thumbnail_thread: None,
                    printer_watcher: None,
                    pending_restore_swap_guard: None,
                }
            };

            // Exited child must be reaped before deciding whether app.quit needs confirmation.
            state.running.lock().unwrap().insert(vm_id.to_string(), make_rv("exit 0"));
            std::thread::sleep(Duration::from_millis(80));
            assert!(
                active_running_vm_ids_for_quit(&state).is_empty(),
                "exited child must not block app.quit"
            );

            // Live child must gate app.quit, and stop_running_vms_for_quit drains it cleanly.
            state.running.lock().unwrap().insert(vm_id.to_string(), make_rv("sleep 30"));
            assert_eq!(active_running_vm_ids_for_quit(&state), vec![vm_id.to_string()]);
            assert!(stop_running_vms_for_quit(&state, Duration::from_secs(3)).is_ok());
            assert!(state.running.lock().unwrap().is_empty());

            // In-flight launch reservation must gate app.quit and late-inserted children must be signaled.
            let state = Arc::new(state);
            let guard = LaunchReservationGuard::acquire(&state, vm_id).unwrap();
            assert_eq!(active_running_vm_ids_for_quit(&state), vec![vm_id.to_string()]);
            std::thread::scope(|scope| {
                let state_late = Arc::clone(&state);
                let late_thread = scope.spawn(move || {
                    let _g = guard;
                    std::thread::sleep(Duration::from_millis(120));
                    let child = std::process::Command::new("/bin/sh")
                        .args(["-c", "sleep 30"])
                        .spawn()
                        .unwrap();
                    let lease = vm::lock_storage(vm_id).unwrap();
                    state_late.running.lock().unwrap().insert(
                        vm_id.to_string(),
                        RunningVm {
                            child,
                            startup_sound: None,
                            console_transport: crate::vm::ConsoleTransport::Sdl3,
                            launched_at_ms: 0,
                            run_id: Arc::new(AtomicU64::new(2)),
                            rpc: None,
                            rpc_borrowed: false,
                            managed_by_sheep: false,
                            rom_selection: None,
                            _companion: None,
                            unclassic_disk_attached: false,
                            guest_services: None,
                            _storage_lock: lease,
                            env_vars: None,
                            resolved_machine_type: None,
                            guest_vm_runtime_status: Arc::new(Mutex::new(GuestVmRuntimeStatus::default())),
                            launch_queue: Arc::new(Mutex::new(LaunchQueueState::default())),
                            shutdown_watch: Arc::new(Mutex::new(crate::shutdown_watch::ShutdownWatch::default())),
                            thumbnail_stop: ThumbnailStopSignal::new(),
                            reader_thread: None,
                            event_thread: None,
                            thumbnail_thread: None,
                            printer_watcher: None,
                            pending_restore_swap_guard: None,
                        },
                    );
                });
                assert!(stop_running_vms_for_quit(&state, Duration::from_secs(3)).is_ok());
                late_thread.join().unwrap();
            });
            assert!(state.running.lock().unwrap().is_empty());
            assert!(state.launches_in_flight.lock().unwrap().is_empty());

            // Stubborn SIGTERM-ignoring child must escalate to SIGKILL and be reaped.
            state
                .running
                .lock()
                .unwrap()
                .insert(vm_id.to_string(), make_rv("trap '' TERM; sleep 30"));
            assert!(stop_running_vms_for_quit(&state, Duration::from_millis(120)).is_ok());
            assert!(state.running.lock().unwrap().is_empty());

            // Unstoppable in-flight reservation must fail closed rather than allowing app.exit(0).
            let stuck_guard = LaunchReservationGuard::acquire(&state, vm_id).unwrap();
            let err = stop_running_vms_for_quit(&state, Duration::from_millis(60)).unwrap_err();
            assert!(err.contains("aborting quit"), "{err}");
            drop(stuck_guard);
        });
    }

    #[test]
    fn library_quit_handoff_survives_mid_creation_race_and_resets_on_build_error() {
        let state = test_app_state();

        // Scenario 1: Dock Reopen creates main (!library_ready), then Cmd+Q arrives before init().
        assert!(!plan_library_quit_handoff(false, &state, None));
        assert!(!state.library_ready.load(Ordering::Acquire));
        assert!(!state.pending_app_quit.load(Ordering::Acquire));

        assert!(!plan_library_quit_handoff(true, &state, Some("app.quit")));
        assert!(
            state.pending_app_quit.load(Ordering::Acquire),
            "Cmd+Q before library_ready must latch pending_app_quit instead of emitting early"
        );

        // Scenario 2: Double Cmd+Q while main is still initializing must NOT clear pending_app_quit.
        assert!(!plan_library_quit_handoff(true, &state, Some("app.quit")));
        assert!(state.pending_app_quit.load(Ordering::Acquire));

        // Once JS calls take_pending_app_quit, library_ready flips true and pending_app_quit drains once.
        state.library_ready.store(true, Ordering::Release);
        assert!(state.pending_app_quit.swap(false, Ordering::AcqRel));
        assert!(!state.pending_app_quit.swap(false, Ordering::AcqRel));

        // Scenario 3: Once library_ready is true, Cmd+Q emits immediately without latching.
        assert!(plan_library_quit_handoff(true, &state, Some("app.quit")));
        assert!(!state.pending_app_quit.load(Ordering::Acquire));

        // Scenario 4: Closing main clears library_ready; failed rebuild resets pending_app_quit.
        state.library_ready.store(false, Ordering::Release);
        assert!(!plan_library_quit_handoff(false, &state, Some("app.quit")));
        assert!(state.pending_app_quit.load(Ordering::Acquire));
        handle_library_window_build_result(&state, Some("app.quit"), false);
        assert!(!state.pending_app_quit.load(Ordering::Acquire));
        assert!(!state.library_ready.load(Ordering::Acquire));
    }

    #[cfg(unix)]
    #[test]
    fn rpc_get_stats_and_display_resize_release_running_lock_across_uds_io() {
        use std::fs;
        use std::io::{Read, Write};
        use std::os::unix::net::UnixListener;

        let root_dir = std::env::temp_dir().join(format!("ns-rpc-borrow-{}", std::process::id()));
        let _ = fs::remove_dir_all(&root_dir);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root_dir.clone());
        let library = root_dir.join("VMs");
        let vm_id = "rpc-borrow.sheepvm";
        let vm_dir = library.join(vm_id);
        fs::create_dir_all(&vm_dir).unwrap();
        fs::write(library.join("vms.json"), b"[]").unwrap();

        let socket_path = root_dir.join("rpc.sock");
        let listener = UnixListener::bind(&socket_path).unwrap();
        fs::write(vm_dir.join("rpc_socket"), socket_path.to_string_lossy().as_bytes()).unwrap();

        vm::test_with_library_root(&library, || {
            let state = Arc::new(test_app_state());
            assert_eq!(rpc_get_stats_for_state(vm_id, &state).unwrap_err(), "That Mac is not running");
            assert_eq!(
                rpc_set_cpu_speed_for_state(vm_id, 0, &state).unwrap_err(),
                "CPU speed limit must be between 1% and 100%."
            );
            assert_eq!(
                rpc_display_resize_for_state(vm_id, 1, 1, 100, 100, &state).unwrap_err(),
                "Invalid display resize request"
            );

            let child = std::process::Command::new("/bin/sh")
                .args(["-c", "exit 0"])
                .spawn()
                .unwrap();
            let lease = vm::lock_storage(vm_id).unwrap();
            state.running.lock().unwrap().insert(
                vm_id.to_string(),
                RunningVm {
                    child,
                    startup_sound: None,
                    console_transport: crate::vm::ConsoleTransport::Sdl3,
                    launched_at_ms: 0,
                    run_id: Arc::new(AtomicU64::new(1)),
                    rpc: None,
                    rpc_borrowed: false,
                    managed_by_sheep: false,
                    rom_selection: None,
                    _companion: None,
                    unclassic_disk_attached: false,
                    guest_services: None,
                    _storage_lock: lease,
                    env_vars: None,
                    resolved_machine_type: None,
                    guest_vm_runtime_status: Arc::new(Mutex::new(GuestVmRuntimeStatus::default())),
                    launch_queue: Arc::new(Mutex::new(LaunchQueueState::default())),
                    shutdown_watch: Arc::new(Mutex::new(crate::shutdown_watch::ShutdownWatch::default())),
                    thumbnail_stop: ThumbnailStopSignal::new(),
                    reader_thread: None,
                    event_thread: None,
                    thumbnail_thread: None,
                    printer_watcher: None,
                    pending_restore_swap_guard: None,
                },
            );

            let state_srv = Arc::clone(&state);
            let payload = b"blocks=42";
            let server = std::thread::spawn(move || {
                let (mut stream, _) = listener.accept().unwrap();
                let mut req = [0u8; 12];
                stream.read_exact(&mut req).unwrap();
                let lock_free = state_srv.running.try_lock().is_ok();
                for word in [-3003i32, -2004i32, payload.len() as i32] {
                    stream.write_all(&word.to_be_bytes()).unwrap();
                }
                stream.write_all(payload).unwrap();
                stream.write_all(&(-3002i32).to_be_bytes()).unwrap();
                lock_free
            });

            let result = rpc_get_stats_for_state(vm_id, &state).unwrap();
            assert!(server.join().unwrap(), "state.running must not be locked during UDS I/O");
            assert_eq!(result, "blocks=42");

            // Simulate the single connection being checked out while Browse
            // polls. Release it during the wait, as the real borrow guard does.
            let occupy = || {
                let mut running = state.running.lock().unwrap();
                let vm = running.get_mut(vm_id).unwrap();
                vm.rpc_borrowed = true;
                vm.rpc.take().unwrap()
            };
            let mut held = Some(occupy());
            let mut dispatches = 0;
            let response = console_with_admission(&state, vm_id, || {
                let mut running = state.running.try_lock().unwrap();
                let vm = running.get_mut(vm_id).unwrap();
                vm.rpc = Some(held.take().unwrap());
                vm.rpc_borrowed = false;
            }, |_| { dispatches += 1; Ok("ready".to_string()) });
            assert_eq!(response.unwrap(), "ready");
            assert_eq!(dispatches, 1);

            let held = occupy();
            let mut waits = 0;
            let busy = console_with_admission::<()>(&state, vm_id, || waits += 1, |_| panic!("still borrowed"));
            assert!(busy.unwrap_err().contains("busy"));
            assert_eq!(waits, 12);
            let stale = console_with_admission::<()>(&state, vm_id, || {
                state.running.lock().unwrap()[vm_id].run_id.fetch_add(1, Ordering::Release);
            }, |_| panic!("new guest"));
            assert!(stale.unwrap_err().contains("restarted"));
            {
                let mut running = state.running.lock().unwrap();
                let vm = running.get_mut(vm_id).unwrap();
                vm.rpc_borrowed = false;
                vm.rpc = Some(held);
            }
            let lost = console_with_admission::<()>(&state, vm_id, || panic!("already sent"), |_| {
                dispatches += 1;
                Err("lost confirmation reply".into())
            });
            assert_eq!(lost.unwrap_err(), "lost confirmation reply");
            assert_eq!(dispatches, 2);
            let mut rv = state.running.lock().unwrap().remove(vm_id).unwrap();
            assert!(!rv.rpc_borrowed);
            assert!(rv.rpc.is_none());
            let _ = rv.child.wait();
        });
    }

    #[cfg(unix)]
    #[test]
    fn inspector_rpc_commands_release_running_lock_across_uds_io() {
        use std::fs;
        use std::io::{Read, Write};
        use std::os::unix::net::UnixListener;

        let root_dir = std::env::temp_dir().join(format!("ns-insp-rpc-borrow-{}", std::process::id()));
        let _ = fs::remove_dir_all(&root_dir);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root_dir.clone());
        let library = root_dir.join("VMs");
        let vm_id = "insp-rpc-borrow.sheepvm";
        let vm_dir = library.join(vm_id);
        fs::create_dir_all(&vm_dir).unwrap();
        fs::write(library.join("vms.json"), b"[]").unwrap();

        let socket_path = root_dir.join("rpc.sock");
        let listener = UnixListener::bind(&socket_path).unwrap();
        fs::write(vm_dir.join("rpc_socket"), socket_path.to_string_lossy().as_bytes()).unwrap();

        vm::test_with_library_root(&library, || {
            let state = Arc::new(test_app_state());
            assert_eq!(
                rpc_dump_registers_for_state(vm_id, &state).unwrap_err(),
                "That Mac is not running"
            );
            assert_eq!(
                rpc_read_memory_for_state(vm_id, 0, 16, &state).unwrap_err(),
                "That Mac is not running"
            );
            assert_eq!(
                rpc_get_string_for_state(vm_id, &state, rpc_client::METHOD_GET_PROFILE).unwrap_err(),
                "That Mac is not running"
            );

            let child = std::process::Command::new("/bin/sh")
                .args(["-c", "exit 0"])
                .spawn()
                .unwrap();
            let lease = vm::lock_storage(vm_id).unwrap();
            state.running.lock().unwrap().insert(
                vm_id.to_string(),
                RunningVm {
                    child,
                    startup_sound: None,
                    console_transport: crate::vm::ConsoleTransport::Sdl3,
                    launched_at_ms: 0,
                    run_id: Arc::new(AtomicU64::new(1)),
                    rpc: None,
                    rpc_borrowed: false,
                    managed_by_sheep: false,
                    rom_selection: None,
                    _companion: None,
                    unclassic_disk_attached: false,
                    guest_services: None,
                    _storage_lock: lease,
                    env_vars: None,
                    resolved_machine_type: None,
                    guest_vm_runtime_status: Arc::new(Mutex::new(GuestVmRuntimeStatus::default())),
                    launch_queue: Arc::new(Mutex::new(LaunchQueueState::default())),
                    shutdown_watch: Arc::new(Mutex::new(crate::shutdown_watch::ShutdownWatch::default())),
                    thumbnail_stop: ThumbnailStopSignal::new(),
                    reader_thread: None,
                    event_thread: None,
                    thumbnail_thread: None,
                    printer_watcher: None,
                    pending_restore_swap_guard: None,
                },
            );

            let state_srv = Arc::clone(&state);
            let server = std::thread::spawn(move || {
                let (mut stream, _) = listener.accept().unwrap();
                let mut all_lock_free = true;
                for expected_method in [
                    rpc_client::METHOD_DUMP_REGISTERS,
                    rpc_client::METHOD_GET_PROFILE,
                    rpc_client::METHOD_READ_MEMORY,
                ] {
                    let mut hdr = [0u8; 12];
                    stream.read_exact(&mut hdr).unwrap();
                    let method = i32::from_be_bytes(hdr[4..8].try_into().unwrap());
                    assert_eq!(method, expected_method);
                    all_lock_free &= state_srv.running.try_lock().is_ok();
                    if expected_method == rpc_client::METHOD_READ_MEMORY {
                        let mut args = [0u8; 16];
                        stream.read_exact(&mut args).unwrap();
                        let bytes = [0x41u8; 4];
                        for word in [-3003i32, -2005i32, -2000i32, bytes.len() as i32] {
                            stream.write_all(&word.to_be_bytes()).unwrap();
                        }
                        stream.write_all(&bytes).unwrap();
                    } else {
                        let payload = b"ok";
                        for word in [-3003i32, -2004i32, payload.len() as i32] {
                            stream.write_all(&word.to_be_bytes()).unwrap();
                        }
                        stream.write_all(payload).unwrap();
                    }
                    stream.write_all(&(-3002i32).to_be_bytes()).unwrap();
                }
                all_lock_free
            });

            assert_eq!(rpc_dump_registers_for_state(vm_id, &state).unwrap(), "ok");
            assert_eq!(
                rpc_get_string_for_state(vm_id, &state, rpc_client::METHOD_GET_PROFILE).unwrap(),
                "ok"
            );
            let hex = rpc_read_memory_for_state(vm_id, 0x100, 4, &state).unwrap();
            assert!(hex.contains("00000100  41 41 41 41"), "{hex}");
            assert!(server.join().unwrap(), "state.running must stay unlocked during inspector RPC");

            let mut rv = state.running.lock().unwrap().remove(vm_id).unwrap();
            let _ = rv.child.wait();
        });
    }

    #[cfg(unix)]
    #[test]
    fn process_group_kills_descendants_holding_stderr_and_prevents_reader_hang() {
        use std::fs;
        use std::io::Read;
        use std::os::unix::process::CommandExt;
        use std::time::Duration;

        let root_dir = std::env::temp_dir().join(format!("ns-pgrp-descendant-{}", std::process::id()));
        let _ = fs::remove_dir_all(&root_dir);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root_dir.clone());
        let library = root_dir.join("VMs");
        let vm_id = "pgrp-desc.sheepvm";
        fs::create_dir_all(library.join(vm_id)).unwrap();
        fs::write(library.join("vms.json"), b"[]").unwrap();

        let spawn_tree = |pid_file: &Path| -> RunningVm {
            let script = format!(
                "sh -c 'trap \"\" TERM; sleep 30' &\necho $! > \"{}\"\nwait\n",
                pid_file.display()
            );
            let mut cmd = std::process::Command::new("/bin/sh");
            cmd.args(["-c", &script])
                .stderr(Stdio::piped())
                .process_group(0);
            let mut child = cmd.spawn().unwrap();
            let mut stderr = child.stderr.take().unwrap();
            let reader_thread = Some(std::thread::spawn(move || {
                let mut buf = Vec::new();
                let _ = stderr.read_to_end(&mut buf);
            }));
            let deadline = std::time::Instant::now() + Duration::from_secs(3);
            while !pid_file.exists() && std::time::Instant::now() < deadline {
                std::thread::sleep(Duration::from_millis(10));
            }
            assert!(pid_file.exists(), "descendant pid file was not written");
            let lease = vm::lock_storage(vm_id).unwrap();
            RunningVm {
                child,
                startup_sound: None,
                console_transport: crate::vm::ConsoleTransport::Sdl3,
                launched_at_ms: 0,
                run_id: Arc::new(AtomicU64::new(1)),
                rpc: None,
                rpc_borrowed: false,
                managed_by_sheep: false,
                rom_selection: None,
                _companion: None,
                unclassic_disk_attached: false,
                guest_services: None,
                _storage_lock: lease,
                env_vars: None,
                resolved_machine_type: None,
                guest_vm_runtime_status: Arc::new(Mutex::new(GuestVmRuntimeStatus::default())),
                launch_queue: Arc::new(Mutex::new(LaunchQueueState::default())),
                shutdown_watch: Arc::new(Mutex::new(crate::shutdown_watch::ShutdownWatch::default())),
                thumbnail_stop: ThumbnailStopSignal::new(),
                reader_thread,
                event_thread: None,
                thumbnail_thread: None,
                printer_watcher: None,
                pending_restore_swap_guard: None,
            }
        };

        vm::test_with_library_root(&library, || {
            let state = test_app_state();

            // 1. stop_running_vms_for_quit kills descendant trapping SIGTERM and closes stderr.
            let pid_file_1 = root_dir.join("desc1.pid");
            let rv1 = spawn_tree(&pid_file_1);
            let desc1_pid: i32 = fs::read_to_string(&pid_file_1).unwrap().trim().parse().unwrap();
            state.running.lock().unwrap().insert(vm_id.to_string(), rv1);
            assert!(stop_running_vms_for_quit(&state, Duration::from_millis(120)).is_ok());
            assert!(state.running.lock().unwrap().is_empty());
            std::thread::sleep(Duration::from_millis(50));
            assert_eq!(unsafe { libc::kill(desc1_pid, 0) }, -1);
            assert_eq!(
                std::io::Error::last_os_error().raw_os_error(),
                Some(libc::ESRCH),
                "descendant process must not survive quit"
            );

            // 2. stop_uninserted_running_vm kills descendant and joins reader_thread cleanly.
            let pid_file_2 = root_dir.join("desc2.pid");
            let rv2 = spawn_tree(&pid_file_2);
            let desc2_pid: i32 = fs::read_to_string(&pid_file_2).unwrap().trim().parse().unwrap();
            stop_uninserted_running_vm(Some(vm_id), rv2);
            std::thread::sleep(Duration::from_millis(50));
            assert_eq!(unsafe { libc::kill(desc2_pid, 0) }, -1);
            assert_eq!(
                std::io::Error::last_os_error().raw_os_error(),
                Some(libc::ESRCH),
                "descendant process must not survive stop_uninserted_running_vm"
            );
        });
    }

    #[cfg(unix)]
    #[test]
    fn stop_running_vms_for_quit_gives_late_vm_sigterm_grace_even_after_first_vm_escalates() {
        use std::fs;
        use std::os::unix::process::CommandExt;
        use std::time::Duration;

        let root_dir = std::env::temp_dir().join(format!("ns-loop2-grace-{}", std::process::id()));
        let _ = fs::remove_dir_all(&root_dir);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root_dir.clone());
        let library = root_dir.join("VMs");
        let vm_a = "vm-a.sheepvm";
        let vm_b = "vm-b.sheepvm";
        fs::create_dir_all(library.join(vm_a)).unwrap();
        fs::create_dir_all(library.join(vm_b)).unwrap();
        fs::write(library.join("vms.json"), b"[]").unwrap();

        let term_marker = root_dir.join("vm-b-got-sigterm");
        let ready_b = root_dir.join("vm-b-ready");

        vm::test_with_library_root(&library, || {
            let state = Arc::new(test_app_state());
            let mut cmd_a = std::process::Command::new("/bin/sh");
            cmd_a.args(["-c", "trap '' TERM; sleep 30"]).process_group(0);
            let child_a = cmd_a.spawn().unwrap();
            let lease_a = vm::lock_storage(vm_a).unwrap();
            state.running.lock().unwrap().insert(
                vm_a.to_string(),
                RunningVm {
                    child: child_a,
                    startup_sound: None,
                    console_transport: crate::vm::ConsoleTransport::Sdl3,
                    launched_at_ms: 0,
                    run_id: Arc::new(AtomicU64::new(1)),
                    rpc: None,
                    rpc_borrowed: false,
                    managed_by_sheep: false,
                    rom_selection: None,
                    _companion: None,
                    unclassic_disk_attached: false,
                    guest_services: None,
                    _storage_lock: lease_a,
                    env_vars: None,
                    resolved_machine_type: None,
                    guest_vm_runtime_status: Arc::new(Mutex::new(GuestVmRuntimeStatus::default())),
                    launch_queue: Arc::new(Mutex::new(LaunchQueueState::default())),
                    shutdown_watch: Arc::new(Mutex::new(crate::shutdown_watch::ShutdownWatch::default())),
                    thumbnail_stop: ThumbnailStopSignal::new(),
                    reader_thread: None,
                    event_thread: None,
                    thumbnail_thread: None,
                    printer_watcher: None,
                    pending_restore_swap_guard: None,
                },
            );

            let guard_b = LaunchReservationGuard::acquire(&state, vm_b).unwrap();
            std::thread::scope(|scope| {
                let s = Arc::clone(&state);
                let marker = term_marker.clone();
                let ready = ready_b.clone();
                let late_b = scope.spawn(move || {
                    let _g = guard_b;
                    // Sleep past VM A's 120ms SIGTERM deadline so VM A has already escalated to SIGKILL.
                    std::thread::sleep(Duration::from_millis(160));
                    let script = format!(
                        "trap 'touch \"{}\"; exit 0' TERM; touch \"{}\"; while :; do sleep 0.05; done",
                        marker.display(),
                        ready.display()
                    );
                    let mut cmd_b = std::process::Command::new("/bin/sh");
                    cmd_b.args(["-c", &script]).process_group(0);
                    let child_b = cmd_b.spawn().unwrap();
                    let deadline = std::time::Instant::now() + Duration::from_secs(3);
                    while !ready.exists() && std::time::Instant::now() < deadline {
                        std::thread::sleep(Duration::from_millis(10));
                    }
                    let lease_b = vm::lock_storage(vm_b).unwrap();
                    s.running.lock().unwrap().insert(
                        vm_b.to_string(),
                        RunningVm {
                            child: child_b,
                            startup_sound: None,
                            console_transport: crate::vm::ConsoleTransport::Sdl3,
                            launched_at_ms: 0,
                            run_id: Arc::new(AtomicU64::new(2)),
                            rpc: None,
                            rpc_borrowed: false,
                            managed_by_sheep: false,
                            rom_selection: None,
                            _companion: None,
                            unclassic_disk_attached: false,
                            guest_services: None,
                            _storage_lock: lease_b,
                            env_vars: None,
                            resolved_machine_type: None,
                            guest_vm_runtime_status: Arc::new(Mutex::new(GuestVmRuntimeStatus::default())),
                            launch_queue: Arc::new(Mutex::new(LaunchQueueState::default())),
                            shutdown_watch: Arc::new(Mutex::new(crate::shutdown_watch::ShutdownWatch::default())),
                            thumbnail_stop: ThumbnailStopSignal::new(),
                            reader_thread: None,
                            event_thread: None,
                            thumbnail_thread: None,
                            printer_watcher: None,
                            pending_restore_swap_guard: None,
                        },
                    );
                });
                assert!(stop_running_vms_for_quit(&state, Duration::from_millis(120)).is_ok());
                late_b.join().unwrap();
            });
            assert!(
                term_marker.exists(),
                "late-inserted VM B must receive SIGTERM before any SIGKILL escalation"
            );
            assert!(state.running.lock().unwrap().is_empty());
        });
    }

    #[test]
    fn app_quitting_gates_launches_and_rejects_unconfirmed_mid_dialog_vm() {
        let state = test_app_state();

        // While idle, try_begin_app_quit_if_idle latches app_quitting and blocks new launches.
        assert!(try_begin_app_quit_if_idle(&state).is_ok());
        assert!(state.app_quitting.load(Ordering::Acquire));
        let err = LaunchReservationGuard::acquire(&state, "mac-new")
            .err()
            .expect("launch during app_quitting must fail");
        assert!(err.contains("quitting"), "{err}");

        // Resetting app_quitting allows launches again.
        state.app_quitting.store(false, Ordering::Release);
        let guard = LaunchReservationGuard::acquire(&state, "mac-a").unwrap();
        assert_eq!(try_begin_app_quit_if_idle(&state).unwrap_err(), vec!["mac-a".to_string()]);
        assert!(!state.app_quitting.load(Ordering::Acquire));

        // Confirmed with empty list must refuse when mac-a is active.
        assert!(try_begin_app_quit_confirmed(&state, &[]).is_err());
        assert!(!state.app_quitting.load(Ordering::Acquire));

        // Confirmed only for mac-b must refuse when mac-a is also active.
        assert!(try_begin_app_quit_confirmed(&state, &["mac-b".to_string()]).is_err());
        assert!(!state.app_quitting.load(Ordering::Acquire));

        // Confirmed for mac-a succeeds and sets app_quitting = true.
        assert!(try_begin_app_quit_confirmed(&state, &["mac-a".to_string()]).is_ok());
        assert!(state.app_quitting.load(Ordering::Acquire));
        drop(guard);
    }

    #[cfg(unix)]
    #[test]
    fn with_borrowed_rpc_resets_rpc_borrowed_on_panic_unwind() {
        use std::fs;
        use std::os::unix::net::UnixListener;

        let root_dir = std::env::temp_dir().join(format!("ns-rpc-unwind-{}", std::process::id()));
        let _ = fs::remove_dir_all(&root_dir);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root_dir.clone());
        let library = root_dir.join("VMs");
        let vm_id = "rpc-unwind.sheepvm";
        let vm_dir = library.join(vm_id);
        fs::create_dir_all(&vm_dir).unwrap();
        fs::write(library.join("vms.json"), b"[]").unwrap();

        let socket_path = root_dir.join("rpc.sock");
        let listener = UnixListener::bind(&socket_path).unwrap();
        fs::write(vm_dir.join("rpc_socket"), socket_path.to_string_lossy().as_bytes()).unwrap();

        vm::test_with_library_root(&library, || {
            let state = test_app_state();
            let child = std::process::Command::new("/bin/sh")
                .args(["-c", "exit 0"])
                .spawn()
                .unwrap();
            let lease = vm::lock_storage(vm_id).unwrap();
            state.running.lock().unwrap().insert(
                vm_id.to_string(),
                RunningVm {
                    child,
                    startup_sound: None,
                    console_transport: crate::vm::ConsoleTransport::Sdl3,
                    launched_at_ms: 0,
                    run_id: Arc::new(AtomicU64::new(1)),
                    rpc: None,
                    rpc_borrowed: false,
                    managed_by_sheep: false,
                    rom_selection: None,
                    _companion: None,
                    unclassic_disk_attached: false,
                    guest_services: None,
                    _storage_lock: lease,
                    env_vars: None,
                    resolved_machine_type: None,
                    guest_vm_runtime_status: Arc::new(Mutex::new(GuestVmRuntimeStatus::default())),
                    launch_queue: Arc::new(Mutex::new(LaunchQueueState::default())),
                    shutdown_watch: Arc::new(Mutex::new(crate::shutdown_watch::ShutdownWatch::default())),
                    thumbnail_stop: ThumbnailStopSignal::new(),
                    reader_thread: None,
                    event_thread: None,
                    thumbnail_thread: None,
                    printer_watcher: None,
                    pending_restore_swap_guard: None,
                },
            );
            let _accept = std::thread::spawn(move || listener.accept());
            let panicked = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
                let _ = with_borrowed_rpc(&state, vm_id, |_client| -> Result<(), String> {
                    panic!("simulated RPC closure panic");
                });
            }));
            assert!(panicked.is_err());

            let mut rv = state.running.lock().unwrap().remove(vm_id).unwrap();
            assert!(!rv.rpc_borrowed, "rpc_borrowed must be cleared on panic unwind");
            assert!(rv.rpc.is_none(), "client from panicked RPC call must be dropped");
            let _ = rv.child.wait();
        });
    }

    #[cfg(unix)]
    #[test]
    fn test_eject_runtime_optical_releases_running_lock_during_io() {
        use std::fs;
        use std::io::{Read, Write};
        use std::os::unix::net::UnixListener;

        let root_dir = std::env::temp_dir().join(format!(
            "ns-optical-lock-{}",
            std::process::id()
        ));
        let socket_path = std::path::PathBuf::from(format!(
            "/tmp/ns-opt-lock-{}.sock",
            std::process::id()
        ));
        let _ = fs::remove_dir_all(&root_dir);
        let _ = fs::remove_file(&socket_path);
        struct Cleanup(std::path::PathBuf, std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = fs::remove_dir_all(&self.0);
                let _ = fs::remove_file(&self.1);
            }
        }
        let _cleanup = Cleanup(root_dir.clone(), socket_path.clone());

        let library = root_dir.join("VMs");
        let vm_id = "optical-lock-test.sheepvm";
        let vm_dir = library.join(vm_id);
        fs::create_dir_all(&vm_dir).expect("vm dir");
        let profile = super::main_tests::profile_from_json(serde_json::json!({
            "id": vm_id,
            "name": "Optical Lock Test",
            "machine_target": "newworld",
            "installed_partition": 9,
            "active_boot_partition": 9,
            "runtime_optical_media": "/tmp/fake-disc.iso",
        }));
        fs::write(library.join("vms.json"), serde_json::to_vec(&vec![profile]).unwrap()).unwrap();

        let listener = UnixListener::bind(&socket_path).expect("bind rpc socket");
        fs::write(vm_dir.join("rpc_socket"), socket_path.to_string_lossy().as_bytes())
            .expect("write rpc_socket");

        vm::test_with_library_root(&library, || {
            let state = Arc::new(test_app_state());
            let child = std::process::Command::new("/bin/sh")
                .args(["-c", "exit 0"])
                .spawn()
                .expect("dummy child");
            let lease = vm::lock_storage(vm_id).expect("storage lock");
            state.running.lock().unwrap().insert(
                vm_id.to_string(),
                RunningVm {
                    child,
                    startup_sound: None,
                    console_transport: crate::vm::ConsoleTransport::Sdl3,
                    launched_at_ms: 0,
                    run_id: Arc::new(AtomicU64::new(1)),
                    rpc: None,
                    rpc_borrowed: false,
                    managed_by_sheep: false,
                    rom_selection: None,
                    _companion: None,
                    unclassic_disk_attached: false,
                    guest_services: None,
                    _storage_lock: lease,
                    env_vars: None,
                    resolved_machine_type: None,
                    guest_vm_runtime_status: Arc::new(Mutex::new(GuestVmRuntimeStatus::default())),
                    launch_queue: Arc::new(Mutex::new(LaunchQueueState::default())),
                    shutdown_watch: Arc::new(Mutex::new(crate::shutdown_watch::ShutdownWatch::default())),
                    thumbnail_stop: ThumbnailStopSignal::new(),
                    reader_thread: None,
                    event_thread: None,
                    thumbnail_thread: None,
                    printer_watcher: None,
                    pending_restore_swap_guard: None,
                },
            );

            let state_srv = Arc::clone(&state);
            let payload = br#"{"ok":true}"#;
            let server = std::thread::spawn(move || {
                let (mut stream, _) = listener.accept().expect("accept");
                let mut req = [0u8; 12];
                stream.read_exact(&mut req).expect("read eject frame");
                let method = i32::from_be_bytes(req[4..8].try_into().unwrap());
                assert_eq!(method, rpc_client::METHOD_OPTICAL_EJECT);

                // While the optical RPC is blocked awaiting reply, state.running must NOT be locked.
                let lock_free = state_srv.running.try_lock().is_ok();

                for word in [-3003i32, -2004i32, payload.len() as i32] {
                    stream.write_all(&word.to_be_bytes()).expect("write header");
                }
                stream.write_all(payload).expect("write payload");
                stream.write_all(&(-3002i32).to_be_bytes()).expect("write ack");
                lock_free
            });

            let updated = eject_runtime_optical_for_state(
                vm_id,
                Some("/tmp/fake-disc.iso"),
                Some(1),
                &state,
            )
            .expect("eject optical");
            let lock_free_during_io = server.join().expect("server join");
            assert!(
                lock_free_during_io,
                "state.running.lock() must not be held during eject_runtime_optical RPC"
            );
            assert!(updated.runtime_optical_media.is_none());

            let mut running = state.running.lock().unwrap();
            let rv = running.get_mut(vm_id).unwrap();
            assert!(!rv.rpc_borrowed);
            assert!(rv.rpc.is_some());
            rv.unclassic_disk_attached = true;
            drop(running);

            let busy_err = insert_runtime_optical_for_state(vm_id, "/tmp/other.iso", &state)
                .expect_err("unclassic slot busy must refuse");
            assert_eq!(busy_err, UNCLASSIC_OPTICAL_SLOT_BUSY);
            assert!(state.running.try_lock().is_ok());

            let mut rv = state.running.lock().unwrap().remove(vm_id).unwrap();
            let _ = rv.child.wait();
        });
    }

    #[cfg(unix)]
    #[test]
    fn test_window_control_and_menu_focus_release_running_lock_during_io() {
        use std::fs;
        use std::io::{Read, Write};
        use std::os::unix::net::UnixListener;

        let root_dir = std::env::temp_dir().join(format!(
            "ns-window-lock-{}",
            std::process::id()
        ));
        let socket_path = std::path::PathBuf::from(format!(
            "/tmp/ns-win-lock-{}.sock",
            std::process::id()
        ));
        let _ = fs::remove_dir_all(&root_dir);
        let _ = fs::remove_file(&socket_path);
        struct Cleanup(std::path::PathBuf, std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = fs::remove_dir_all(&self.0);
                let _ = fs::remove_file(&self.1);
            }
        }
        let _cleanup = Cleanup(root_dir.clone(), socket_path.clone());

        let library = root_dir.join("VMs");
        let vm_id = "window-lock-test.sheepvm";
        let vm_dir = library.join(vm_id);
        fs::create_dir_all(&vm_dir).expect("vm dir");
        fs::write(library.join("vms.json"), b"[]").unwrap();

        let listener = UnixListener::bind(&socket_path).expect("bind rpc socket");
        fs::write(vm_dir.join("rpc_socket"), socket_path.to_string_lossy().as_bytes())
            .expect("write rpc_socket");

        vm::test_with_library_root(&library, || {
            let state = Arc::new(test_app_state());
            let child = std::process::Command::new("/bin/sh")
                .args(["-c", "exit 0"])
                .spawn()
                .expect("dummy child");
            let expected_pid = child.id();
            let lease = vm::lock_storage(vm_id).expect("storage lock");
            state.running.lock().unwrap().insert(
                vm_id.to_string(),
                RunningVm {
                    child,
                    startup_sound: None,
                    console_transport: crate::vm::ConsoleTransport::Sdl3,
                    launched_at_ms: 0,
                    run_id: Arc::new(AtomicU64::new(1)),
                    rpc: None,
                    rpc_borrowed: false,
                    managed_by_sheep: false,
                    rom_selection: None,
                    _companion: None,
                    unclassic_disk_attached: false,
                    guest_services: None,
                    _storage_lock: lease,
                    env_vars: None,
                    resolved_machine_type: None,
                    guest_vm_runtime_status: Arc::new(Mutex::new(GuestVmRuntimeStatus::default())),
                    launch_queue: Arc::new(Mutex::new(LaunchQueueState::default())),
                    shutdown_watch: Arc::new(Mutex::new(crate::shutdown_watch::ShutdownWatch::default())),
                    thumbnail_stop: ThumbnailStopSignal::new(),
                    reader_thread: None,
                    event_thread: None,
                    thumbnail_thread: None,
                    printer_watcher: None,
                    pending_restore_swap_guard: None,
                },
            );

            let state_srv = Arc::clone(&state);
            let server = std::thread::spawn(move || {
                let (mut stream, _) = listener.accept().expect("accept");
                let read_raise = |stream: &mut std::os::unix::net::UnixStream, expected: &[u8]| {
                    let mut hdr = [0u8; 16];
                    stream.read_exact(&mut hdr).expect("read raise hdr");
                    let words: Vec<i32> = hdr
                        .chunks_exact(4)
                        .map(|w| i32::from_be_bytes(w.try_into().unwrap()))
                        .collect();
                    assert_eq!(words[..3], [-3000, rpc_client::METHOD_RAISE_WINDOW, -2004]);
                    let len = words[3] as usize;
                    let mut body = vec![0u8; len];
                    stream.read_exact(&mut body).expect("read raise body");
                    assert_eq!(body, expected);
                    let mut tail = [0u8; 4];
                    stream.read_exact(&mut tail).expect("read raise end");
                    assert_eq!(i32::from_be_bytes(tail), -3001);
                    let lock_free = state_srv.running.try_lock().is_ok();
                    stream.write_all(&(-3002i32).to_be_bytes()).expect("write ack");
                    lock_free
                };

                let raise_free = read_raise(&mut stream, b"tok");

                let mut hide_req = [0u8; 20];
                stream.read_exact(&mut hide_req).expect("read hide frame");
                let hide_words: Vec<i32> = hide_req
                    .chunks_exact(4)
                    .map(|w| i32::from_be_bytes(w.try_into().unwrap()))
                    .collect();
                assert_eq!(hide_words, [-3000, rpc_client::METHOD_WINDOW_VISIBLE, -2002, 0, -3001]);
                let hide_free = state_srv.running.try_lock().is_ok();
                stream.write_all(&(-3002i32).to_be_bytes()).expect("write hide ack");

                let focus_free = read_raise(&mut stream, b"");
                (raise_free, hide_free, focus_free)
            });

            let raised_pid = raise_vm_window_for_state(vm_id, Some("tok"), &state).expect("raise");
            assert_eq!(raised_pid, expected_pid);
            hide_vm_window_for_state(vm_id, &state).expect("hide");
            let menu_pid = focus_running_vm_pid_for_menu(vm_id, &state);
            assert_eq!(menu_pid, Some(expected_pid));

            let (raise_free, hide_free, focus_free) = server.join().expect("server join");
            assert!(raise_free, "state.running.lock() held during raise_vm_window");
            assert!(hide_free, "state.running.lock() held during hide_vm_window");
            assert!(focus_free, "state.running.lock() held during window.focus menu RPC");

            let mut rv = state.running.lock().unwrap().remove(vm_id).unwrap();
            assert!(!rv.rpc_borrowed);
            assert!(rv.rpc.is_some());
            let _ = rv.child.wait();
        });
    }

    #[test]
    fn test_stopped_vm_op_guard_excludes_launch_without_locking_running_or_blocking_quit() {
        let state = test_app_state();

        let op_guard = StoppedVmOpGuard::acquire(
            &state,
            "mac-a",
            "running",
            "launching",
            "busy",
        )
        .expect("stopped op guard should acquire when idle");

        // state.running must remain completely unlocked while the stopped op runs.
        assert!(
            state.running.try_lock().is_ok(),
            "StoppedVmOpGuard must not hold state.running.lock()"
        );

        // Concurrent launch or restore on the same VM must be refused.
        let launch_err = LaunchReservationGuard::acquire(&state, "mac-a")
            .err()
            .expect("launch during stopped disk op must be refused");
        assert!(launch_err.contains("disk operation"), "{launch_err}");

        // Concurrent stopped op on the same VM must be refused.
        let overlap_err = StoppedVmOpGuard::acquire(&state, "mac-a", "running", "launching", "busy")
            .err()
            .expect("overlapping stopped disk op on same VM must be refused");
        assert_eq!(overlap_err, "busy");

        // Unrelated VMs can launch concurrently.
        let other_launch = LaunchReservationGuard::acquire(&state, "mac-b")
            .expect("launch on distinct VM must not be blocked");
        drop(other_launch);

        // Stopped disk operations must NOT trigger Cmd+Q running-VM quit prompts or block idle quit.
        assert!(active_running_vm_ids_for_quit(&state).is_empty());
        assert!(try_begin_app_quit_if_idle(&state).is_ok());
        state.app_quitting.store(false, Ordering::Release);

        drop(op_guard);

        // Once the stopped op completes, launch reservation succeeds and blocks stopped ops.
        let launch_guard = LaunchReservationGuard::acquire(&state, "mac-a")
            .expect("launch after stopped op drop should succeed");
        let stopped_during_launch =
            StoppedVmOpGuard::acquire(&state, "mac-a", "running", "launching", "busy")
                .err()
                .expect("stopped op during launch must be refused");
        assert_eq!(stopped_during_launch, "launching");
        assert!(state
            .ensure_vm_idle("mac-a", "running", "launching")
            .is_err());
        drop(launch_guard);
    }

    #[test]
    fn test_stopped_vm_disk_ops_release_running_lock_and_exclude_launch() {
        let root = std::env::temp_dir().join(format!(
            "ns-stopped-ops-{}",
            std::process::id()
        ));
        let _ = std::fs::remove_dir_all(&root);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = std::fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root.clone());

        let vm_id = "stopped-op.sheepvm";
        let vm_dir = root.join(vm_id);
        std::fs::create_dir_all(&vm_dir).unwrap();
        let profile = super::main_tests::profile_from_json(serde_json::json!({
            "id": vm_id,
            "name": "Stopped Op",
            "machine_target": "newworld",
        }));
        std::fs::write(root.join("vms.json"), serde_json::to_vec(&vec![profile]).unwrap()).unwrap();

        vm::test_with_library_root(&root, || {
            let state = test_app_state();

            with_stopped_vm_op(&state, vm_id, "running", "launching", "busy", |_| {
                assert!(
                    state.running.try_lock().is_ok(),
                    "state.running must remain unlocked during stopped-VM disk op"
                );
                assert!(LaunchReservationGuard::acquire(&state, vm_id).is_err());
                let other = LaunchReservationGuard::acquire(&state, "other.sheepvm")
                    .expect("distinct VM launch must succeed");
                drop(other);
                Ok(())
            })
            .unwrap();

            // Launch in-flight blocks both restore_vm_backup_for_state and delete_vm_for_state.
            let launch_guard = LaunchReservationGuard::acquire(&state, vm_id).unwrap();
            assert!(restore_vm_backup_for_state(vm_id, "b1", &state)
                .unwrap_err()
                .contains("startup"));
            assert!(delete_vm_for_state(vm_id, &state)
                .unwrap_err()
                .contains("startup"));
            drop(launch_guard);

            // delete_vm_for_state deletes the stopped profile cleanly without holding running.
            delete_vm_for_state(vm_id, &state).expect("delete stopped profile");
            assert!(state.running.try_lock().is_ok());
            assert!(vm::get_profile(vm_id).is_err());
        });
    }

    #[test]
    fn test_writable_converge_claim_deduplicates_and_releases_on_drop() {
        let state = test_app_state();
        let candidates = vec![("mac-a".to_string(), 7), ("mac-b".to_string(), 3)];

        let first = claim_pending_volume_convergences(&candidates, &state);
        assert_eq!(first.len(), 2);

        // Concurrent 2-second polls must not spawn duplicate RPC tasks while guards are alive.
        assert!(claim_pending_volume_convergences(&candidates, &state).is_empty());

        // Panic/unwind while holding a guard must release the slot cleanly via Drop.
        let mut iter = first.into_iter();
        let (_, _, guard_a) = iter.next().unwrap();
        let (_, _, guard_b) = iter.next().unwrap();
        let _ = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
            let _held = guard_a;
            panic!("simulated probe failure");
        }));

        // mac-a is re-claimable once its guard dropped; mac-b remains deduplicated until dropped.
        let second = claim_pending_volume_convergences(&candidates, &state);
        assert_eq!(second.len(), 1);
        assert_eq!(second[0].0, "mac-a");
        drop(second);
        drop(guard_b);

        // Marking (mac-a, 7) converged skips it while leaving a newer run_id=8 eligible.
        state
            .writable_converged
            .lock()
            .unwrap()
            .insert("mac-a".to_string(), 7);
        let third = claim_pending_volume_convergences(
            &[("mac-a".to_string(), 7), ("mac-a".to_string(), 8)],
            &state,
        );
        assert_eq!(third.len(), 1);
        assert_eq!(third[0].1, 8);
    }

    #[test]
    fn test_create_exchange_disk_for_state_respects_stopped_vm_guard() {
        let root = std::env::temp_dir().join(format!(
            "ns-exchange-op-{}",
            std::process::id()
        ));
        let _ = std::fs::remove_dir_all(&root);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = std::fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root.clone());

        let vm_id = "exchange-op.sheepvm";
        let vm_dir = root.join(vm_id);
        std::fs::create_dir_all(&vm_dir).unwrap();
        let profile = super::main_tests::profile_from_json(serde_json::json!({
            "id": vm_id,
            "name": "Exchange Op",
            "machine_target": "newworld",
            "storage_topology": crate::vm::NEWWORLD_STORAGE_NATIVE_SEPARATE_V1,
        }));
        std::fs::write(root.join("vms.json"), serde_json::to_vec(&vec![profile]).unwrap()).unwrap();

        vm::test_with_library_root(&root, || {
            let state = test_app_state();

            let launch_guard = LaunchReservationGuard::acquire(&state, vm_id).unwrap();
            let err = create_exchange_disk_for_state(vm_id, &state).unwrap_err();
            assert!(err.contains("startup"), "unexpected error: {err}");
            assert!(state.running.try_lock().is_ok());
            drop(launch_guard);

            let op_guard = StoppedVmOpGuard::acquire(&state, vm_id, "r", "l", "other").unwrap();
            let busy_err = create_exchange_disk_for_state(vm_id, &state).unwrap_err();
            assert!(
                busy_err.contains("current disk operation"),
                "unexpected error: {busy_err}"
            );
            drop(op_guard);

            let topology_err = create_exchange_disk_for_state(vm_id, &state).unwrap_err();
            assert!(
                topology_err.contains("Exchange Disk"),
                "expected inner create_managed_exchange_disk result, got: {topology_err}"
            );
            assert!(state.running.try_lock().is_ok());
        });
    }

    #[test]
    fn test_sheepstation_graphics_env_defaults_accel_on_and_allows_dev_override() {
        let mut vars = std::collections::HashMap::from([
            ("NS_JIT_VERIFY".to_string(), "1".to_string()),
            (SHEEPSTATION_DISPLAY_ACCEL_ENV.to_string(), "off".to_string()),
            (ATI_PM4_TRACE_ENV.to_string(), "1".to_string()),
        ]);

        // Without developer_tools, NS_SHEEPSTATION_DISPLAY=1 and ACCEL=on are enforced
        // regardless of caller override ("off", "0", "probe").
        for caller_override in ["off", "0", "probe"] {
            vars.insert(
                SHEEPSTATION_DISPLAY_ACCEL_ENV.to_string(),
                caller_override.to_string(),
            );
            apply_newworld_graphics_env(crate::vm::GraphicsAdapter::Sheepstation, false, &mut vars)
                .unwrap();
            assert_eq!(
                vars.get(SHEEPSTATION_DISPLAY_ENV).map(String::as_str),
                Some("1")
            );
            assert_eq!(
                vars.get(SHEEPSTATION_DISPLAY_ACCEL_ENV).map(String::as_str),
                Some("on")
            );
        }
        assert!(!vars.contains_key(ATI_PM4_TRACE_ENV));
        for key in ATI_GRAPHICS_ENV {
            assert_eq!(vars.get(*key).map(String::as_str), Some("0"));
        }
        assert_eq!(vars.get("NS_JIT_VERIFY").map(String::as_str), Some("1"));

        // With developer_tools=true and no override, ACCEL defaults to "on".
        vars.remove(SHEEPSTATION_DISPLAY_ACCEL_ENV);
        apply_newworld_graphics_env(crate::vm::GraphicsAdapter::Sheepstation, true, &mut vars)
            .unwrap();
        assert_eq!(
            vars.get(SHEEPSTATION_DISPLAY_ACCEL_ENV).map(String::as_str),
            Some("on")
        );

        // With developer_tools=true, explicit ACCEL aliases normalize cleanly.
        for on_val in ["1", "true", "on", "yes", "unknown"] {
            vars.insert(
                SHEEPSTATION_DISPLAY_ACCEL_ENV.to_string(),
                on_val.to_string(),
            );
            apply_newworld_graphics_env(crate::vm::GraphicsAdapter::Sheepstation, true, &mut vars)
                .unwrap();
            assert_eq!(
                vars.get(SHEEPSTATION_DISPLAY_ENV).map(String::as_str),
                Some("1")
            );
            assert_eq!(
                vars.get(SHEEPSTATION_DISPLAY_ACCEL_ENV).map(String::as_str),
                Some("on")
            );
        }

        vars.insert(SHEEPSTATION_DISPLAY_ACCEL_ENV.to_string(), "probe".to_string());
        apply_newworld_graphics_env(crate::vm::GraphicsAdapter::Sheepstation, true, &mut vars)
            .unwrap();
        assert_eq!(
            vars.get(SHEEPSTATION_DISPLAY_ACCEL_ENV).map(String::as_str),
            Some("probe")
        );

        for off_val in ["off", "0"] {
            vars.insert(
                SHEEPSTATION_DISPLAY_ACCEL_ENV.to_string(),
                off_val.to_string(),
            );
            apply_newworld_graphics_env(crate::vm::GraphicsAdapter::Sheepstation, true, &mut vars)
                .unwrap();
            assert_eq!(
                vars.get(SHEEPSTATION_DISPLAY_ACCEL_ENV).map(String::as_str),
                Some("off")
            );
        }

        // Switching to Default or Rage128 scrubs both NS_SHEEPSTATION_DISPLAY and ACCEL.
        for other in [
            crate::vm::GraphicsAdapter::Default,
            crate::vm::GraphicsAdapter::Rage128,
        ] {
            vars.insert(SHEEPSTATION_DISPLAY_ENV.to_string(), "1".to_string());
            vars.insert(SHEEPSTATION_DISPLAY_ACCEL_ENV.to_string(), "1".to_string());
            apply_newworld_graphics_env(other, true, &mut vars).unwrap();
            assert!(!vars.contains_key(SHEEPSTATION_DISPLAY_ENV));
            assert!(!vars.contains_key(SHEEPSTATION_DISPLAY_ACCEL_ENV));
        }
    }

    #[test]
    fn test_graphics_adapter_atomic_save_remember_legacy_toggle_repair_and_suspended_block() {
        let root = std::env::temp_dir().join(format!(
            "ns-gfx-adapter-{}",
            std::process::id()
        ));
        let _ = std::fs::remove_dir_all(&root);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = std::fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root.clone());

        let vm_id = "gfx-mac.sheepvm";
        let vm_dir = root.join(vm_id);
        std::fs::create_dir_all(&vm_dir).unwrap();
        std::fs::write(
            vm_dir.join("prefs"),
            "machine newworld\nscreen win/1280/800\ndynamic_resize true\n",
        )
        .unwrap();
        let profile = super::main_tests::profile_from_json(serde_json::json!({
            "id": vm_id,
            "name": "Graphics Mac",
            "machine_target": "newworld",
            "screen": "win/1280/800",
            "ati_graphics": false,
            "r100_graphics": false,
            "graphics_policy_version": 1,
        }));
        std::fs::write(
            root.join("vms.json"),
            serde_json::to_vec(&vec![profile]).unwrap(),
        )
        .unwrap();

        vm::test_with_library_root(&root, || {
            let state = test_app_state();

            // Atomic stopped-only save + Remember via apply_graphics_adapter.
            apply_graphics_adapter(vm_id, "sheepstation", Some(true), &state).unwrap();
            let saved = vm::get_profile(vm_id).unwrap();
            assert_eq!(
                vm::resolve_graphics_adapter(&saved).unwrap(),
                vm::GraphicsAdapter::Sheepstation
            );
            assert_eq!(saved.graphics_adapter.as_deref(), Some("sheepstation"));
            assert!(!saved.ati_graphics);
            assert!(!saved.r100_graphics);
            assert_eq!(saved.graphics_policy_version, 1);
            assert!(saved.graphics_choice_remembered);
            assert_eq!(saved.screen, "win/1280/800");

            // Change SheepStation Display geometry, then toggle legacy `ati_graphics`:
            // clears `"sheepstation"` and switches cleanly to Rage 128, then back to Default.
            update_vm_setting_for_state(vm_id, "screen", "win/1024/768", &state).unwrap();
            update_vm_setting_for_state(vm_id, "ati_graphics", "true", &state).unwrap();
            let after_ati = vm::get_profile(vm_id).unwrap();
            assert_eq!(after_ati.graphics_adapter, None);
            assert!(after_ati.ati_graphics);
            assert!(!after_ati.r100_graphics);
            assert_eq!(
                vm::resolve_graphics_adapter(&after_ati).unwrap(),
                vm::GraphicsAdapter::Rage128
            );

            // Returning to Default restores Default's remembered 1280x800 geometry;
            // returning to SheepStation restores SheepStation's remembered 1024x768 geometry.
            set_graphics_adapter_stopped(vm_id, "default", None).unwrap();
            assert_eq!(vm::get_profile(vm_id).unwrap().screen, "win/1280/800");
            assert_eq!(
                prefs::load_prefs(&vm_dir.join("prefs")).unwrap().get("screen"),
                Some("win/1280/800")
            );
            let returned_ss = set_graphics_adapter_stopped(vm_id, "sheepstation", None).unwrap();
            assert_eq!(returned_ss.screen, "win/1024/768");
            assert_eq!(
                prefs::load_prefs(&vm_dir.join("prefs")).unwrap().get("screen"),
                Some("win/1024/768")
            );

            // Live confirmed display resize updates both `vm_dir/prefs` and `vms.json`
            // (preserving `win/` vs `dga/` prefix), survives `sync_profile_from_prefs`,
            // and round-trips across adapter switches and return.
            let recorded = vm::record_confirmed_adapter_geometry(vm_id, 1440, 900).unwrap();
            assert_eq!(recorded, "win/1440/900");
            assert_eq!(
                prefs::load_prefs(&vm_dir.join("prefs")).unwrap().get("screen"),
                Some("win/1440/900")
            );
            vm::sync_profile_from_prefs(vm_id).unwrap();
            assert_eq!(vm::get_profile(vm_id).unwrap().screen, "win/1440/900");

            // Also verify `dga/` fullscreen prefix preservation across confirmed resize + switch + return.
            let mut pf = prefs::load_prefs(&vm_dir.join("prefs")).unwrap();
            pf.set("screen", "dga/1440/900");
            prefs::save_prefs(&vm_dir.join("prefs"), &pf).unwrap();
            let dga_recorded = vm::record_confirmed_adapter_geometry(vm_id, 1366, 768).unwrap();
            assert_eq!(dga_recorded, "dga/1366/768");
            assert_eq!(
                prefs::load_prefs(&vm_dir.join("prefs")).unwrap().get("screen"),
                Some("dga/1366/768")
            );

            set_graphics_adapter_stopped(vm_id, "rage128", None).unwrap();
            set_graphics_adapter_stopped(vm_id, "default", None).unwrap();
            assert_eq!(vm::get_profile(vm_id).unwrap().screen, "win/1280/800");
            assert_eq!(
                prefs::load_prefs(&vm_dir.join("prefs")).unwrap().get("screen"),
                Some("win/1280/800")
            );
            let roundtripped_ss =
                set_graphics_adapter_stopped(vm_id, "sheepstation", None).unwrap();
            assert_eq!(roundtripped_ss.screen, "dga/1366/768");
            assert_eq!(
                prefs::load_prefs(&vm_dir.join("prefs")).unwrap().get("screen"),
                Some("dga/1366/768")
            );

            // Inherited parent-shell SheepStation Display env vars are explicitly removed on child Command.
            let mut spawn_cmd = Command::new("true");
            scrub_inherited_sheepstation_display_env(&mut spawn_cmd);
            let removed: Vec<_> = spawn_cmd
                .get_envs()
                .filter_map(|(k, v)| v.is_none().then(|| k.to_string_lossy().into_owned()))
                .collect();
            assert!(removed.iter().any(|k| k == SHEEPSTATION_DISPLAY_ENV));
            assert!(removed.iter().any(|k| k == SHEEPSTATION_DISPLAY_ACCEL_ENV));

            // Repairing a conflicting downgraded record works through the same stopped setter.
            vm::update_metadata(vm_id, |mac| {
                mac.ati_graphics = true;
                mac.graphics_adapter = Some("sheepstation".to_string());
            })
            .unwrap();
            assert!(vm::resolve_graphics_adapter(&vm::get_profile(vm_id).unwrap()).is_err());
            let repaired = set_graphics_adapter_stopped(vm_id, "default", Some(false)).unwrap();
            assert_eq!(
                vm::resolve_graphics_adapter(&repaired).unwrap(),
                vm::GraphicsAdapter::Default
            );
            assert!(!repaired.graphics_choice_remembered);

            // Suspended snapshot blocks adapter changes across every entry point.
            let snaps_root = snapshots::snapshots_root(&vm_dir);
            let susp_dir = snaps_root.join("snap-1-suspended");
            std::fs::create_dir_all(&susp_dir).unwrap();
            snapshots::set_snapshot_label(
                &snaps_root,
                "snap-1-suspended",
                snapshots::SUSPENDED_SNAPSHOT_NAME,
            )
            .unwrap();

            for attempt in [
                apply_graphics_adapter(vm_id, "sheepstation", Some(true), &state),
                update_vm_setting_for_state(vm_id, "graphics_adapter", "rage128", &state),
                update_vm_setting_for_state(vm_id, "ati_graphics", "true", &state),
                set_graphics_adapter_stopped(vm_id, "sheepstation", None).map(|_| ()),
            ] {
                let err = attempt.unwrap_err();
                assert!(err.contains("suspended"), "unexpected error: {err}");
            }
            assert_eq!(
                vm::resolve_graphics_adapter(&vm::get_profile(vm_id).unwrap()).unwrap(),
                vm::GraphicsAdapter::Default
            );
        });
    }

    #[test]
    fn installer_snapshot_restores_ata1_to_its_system_target() {
        let root = std::env::temp_dir().join(format!(
            "ns-installer-snapshot-disks-{}",
            std::process::id()
        ));
        let _ = std::fs::remove_dir_all(&root);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = std::fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root.clone());
        let overlays = snapshots::restore_overlays_dir(&root);
        std::fs::create_dir_all(&overlays).unwrap();
        let system_disk = root.join("system.dsk");
        let exchange_disk = root.join("exchange.dsk");
        std::fs::write(&system_disk, b"before").unwrap();
        std::fs::write(&exchange_disk, b"exchange").unwrap();
        let disk = |role: &str, read_only| snapshots::SnapshotDisk {
            role: role.to_string(),
            path: format!("{role}.img"),
            size_bytes: 0,
            sha256: String::new(),
            read_only,
            mounted: true,
        };
        let installer_disks = [disk("atapi0", true), disk("ata1", false)];
        let profile = super::main_tests::profile_from_json(serde_json::json!({
            "storage_topology": vm::NEWWORLD_STORAGE_NATIVE_SEPARATE_V1,
            "system_disk": system_disk,
            "exchange_disk": exchange_disk,
            "disk_paths": [system_disk],
            "newworld_boot_role": vm::NEWWORLD_BOOT_INSTALLER
        }));
        let system = system_disk.to_str();
        let exchange = exchange_disk.to_str();
        assert!(verify_snapshot_installer_topology(&profile, &installer_disks).is_ok());
        let (primary, secondary) = snapshot_restore_ata_disks(&profile);
        assert_eq!((primary, secondary), (None, system));
        let overlay = overlays.join("installer-ata1.img");
        std::fs::write(&overlay, b"saved").unwrap();
        let guard = snapshots::RestoredDiskSwapGuard::apply(
            &root,
            overlays,
            "installer",
            vec![("ata1".to_string(), overlay)],
            primary,
            secondary,
            &profile.disk_paths,
            &[],
        ).unwrap();
        assert_eq!(std::fs::read(&system_disk).unwrap(), b"saved");
        assert_eq!(std::fs::read(&exchange_disk).unwrap(), b"exchange");
        drop(guard);
        assert_eq!(std::fs::read(&system_disk).unwrap(), b"before");

        let installed_disks = [disk("ata0", false), disk("ata1", false)];
        let mut installed = profile;
        installed.newworld_boot_role = Some(vm::NEWWORLD_BOOT_INSTALLED.to_string());
        assert_eq!(snapshot_restore_ata_disks(&installed), (system, exchange));
        assert!(verify_snapshot_installer_topology(&installed, &installed_disks).is_ok());
        assert!(verify_snapshot_installer_topology(&installed, &installer_disks).is_err());
        installed.exchange_disk = None;
        assert_eq!(snapshot_restore_ata_disks(&installed), (system, None));
        installed.newworld_boot_role = None;
        assert_eq!(snapshot_restore_ata_disks(&installed), (None, system));
        assert!(verify_snapshot_installer_topology(&installed, &installed_disks).is_err());
        assert!(verify_snapshot_installer_topology(&installed, &[disk("hd0", false)]).is_err());

        let legacy = super::main_tests::profile_from_json(serde_json::json!({
            "disk_paths": [system_disk, exchange_disk],
        }));
        assert_eq!(snapshot_restore_ata_disks(&legacy), (system, exchange));
        assert!(verify_snapshot_installer_topology(&legacy, &[disk("hd0", false)]).is_ok());
    }

    #[test]
    fn test_prelaunch_snapshot_compat_refuses_without_deleting_snapshot_or_creating_overlays() {
        let root = std::env::temp_dir().join(format!(
            "ns-snap-gfx-refusal-{}",
            std::process::id()
        ));
        let _ = std::fs::remove_dir_all(&root);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = std::fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root.clone());

        let vm_id = "snap-mac.sheepvm";
        let vm_dir = root.join(vm_id);
        let active_disk = vm_dir.join("system.dsk");
        std::fs::create_dir_all(&vm_dir).unwrap();
        std::fs::write(&active_disk, b"live-active-disk-bytes").unwrap();
        std::fs::write(vm_dir.join("prefs"), "machine newworld\nnocdrom true\n").unwrap();

        let profile = super::main_tests::profile_from_json(serde_json::json!({
            "id": vm_id,
            "name": "Snapshot Mac",
            "machine_target": "newworld",
            "storage_topology": crate::vm::NEWWORLD_STORAGE_NATIVE_SEPARATE_V1,
            "system_disk": active_disk,
            "disk_paths": [active_disk],
            "newworld_boot_role": crate::vm::NEWWORLD_BOOT_INSTALLED,
            "ati_graphics": false,
            "r100_graphics": false,
            "graphics_policy_version": 1,
        }));
        std::fs::write(
            root.join("vms.json"),
            serde_json::to_vec(&vec![profile]).unwrap(),
        )
        .unwrap();

        let fixture_path = std::path::PathBuf::from(env!("CARGO_MANIFEST_DIR"))
            .join("../../SheepShaver/tools/fixtures/formats/snapshot-manifest-v1.json");
        let base_manifest =
            snapshots::parse_manifest_json(&std::fs::read_to_string(&fixture_path).unwrap())
                .unwrap();

        let snaps_root = snapshots::snapshots_root(&vm_dir);
        let ss_snap_id = "snap-100-sheepstation";
        let ss_snap_dir = snaps_root.join(ss_snap_id);
        std::fs::create_dir_all(ss_snap_dir.join("disks")).unwrap();
        std::fs::write(ss_snap_dir.join("disks/hd0.img"), b"golden-snap-disk").unwrap();
        let mut ss_manifest = base_manifest.clone();
        ss_manifest.graphics_adapter = Some("sheepstation".to_string());
        ss_manifest.graphics_capability_version =
            Some(snapshots::SHEEPSTATION_DISPLAY_CAPABILITY_VERSION);
        std::fs::write(
            ss_snap_dir.join(snapshots::MANIFEST_FILENAME),
            serde_json::to_vec_pretty(&ss_manifest).unwrap(),
        )
        .unwrap();
        snapshots::set_snapshot_label(
            &snaps_root,
            ss_snap_id,
            snapshots::SUSPENDED_SNAPSHOT_NAME,
        )
        .unwrap();

        vm::test_with_library_root(&root, || {
            // Exercise restore_vm_snapshot_impl's exact pre-overlay admission barrier on a
            // Default Mac: must refuse cross-adapter restore before prepare_restore_disk_overlays
            // and without deleting the Suspended snapshot bundle or its label.
            let err = preflight_restore_vm_snapshot(vm_id, ss_snap_id).unwrap_err();
            assert!(err.contains("Graphics adapter mismatch"), "{err}");

            assert!(!snapshots::restore_overlays_dir(&vm_dir).exists());
            assert_eq!(std::fs::read(&active_disk).unwrap(), b"live-active-disk-bytes");
            assert!(ss_snap_dir.join(snapshots::MANIFEST_FILENAME).is_file());
            assert!(ss_snap_dir.join("disks/hd0.img").is_file());
            assert!(snapshots::has_suspended_snapshot(&snaps_root).unwrap());

            // Also verify legacy v1 snapshot is refused when Mac is switched (after clearing
            // Suspended label) to SheepStation Display, without deleting the legacy snapshot.
            let legacy_snap_id = "snap-200-legacy";
            let legacy_snap_dir = snaps_root.join(legacy_snap_id);
            std::fs::create_dir_all(legacy_snap_dir.join("disks")).unwrap();
            std::fs::write(legacy_snap_dir.join("disks/hd0.img"), b"legacy-disk").unwrap();
            std::fs::write(
                legacy_snap_dir.join(snapshots::MANIFEST_FILENAME),
                serde_json::to_vec_pretty(&base_manifest).unwrap(),
            )
            .unwrap();
            snapshots::delete_snapshot(&snaps_root, ss_snap_id).unwrap();
            set_graphics_adapter_stopped(vm_id, "sheepstation", Some(true)).unwrap();

            let legacy_err = preflight_restore_vm_snapshot(vm_id, legacy_snap_id).unwrap_err();
            assert!(legacy_err.contains("Graphics adapter mismatch"), "{legacy_err}");
            assert!(!snapshots::restore_overlays_dir(&vm_dir).exists());
            assert!(legacy_snap_dir.join(snapshots::MANIFEST_FILENAME).is_file());
            assert!(legacy_snap_dir.join("disks/hd0.img").is_file());
        });
    }
}
