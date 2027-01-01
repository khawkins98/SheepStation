#![allow(unused_imports, dead_code)]
use crate::boot_admission::LaunchQueueState;
use crate::commands::{lifecycle::*, menus::*, rpc::*, snapshots::*, staging::*, volumes::*};
use crate::error::{
    CommandError, CommandErrorCode, LaunchError, RpcOpError, SnapshotOpError, StagingOpError,
    VolumeOpError,
};
use crate::supervisor::*;
use crate::vm::{CreateVmRequest, VmProfile};
use crate::PROJECT_REPO_URL;
use crate::{
    acknowledgements, app_updater, boot_admission, bug_report, console_frame, dock_emblem,
    emulator_locator, engine_identity, full_state, guest_services, guest_settings, guest_tools,
    mac_pointer, machine_type, manifest_store, media_devices, media_health, native_target,
    newclassic_snapshot, nvram_cli, nvram_ownership, nvram_reset, package_install, prefs, printer,
    ram_policy, rpc_client, sheeppkg_v2, sheepvm_import, shutdown_watch, snapshots, software_update,
    system_architecture, unclassic, unclassic_mac, unclassic_runtime, vde_setup, vm, volumes,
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

pub(crate) fn optical_rpc_status(response: &str) -> Result<(), String> {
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

pub(crate) fn insert_runtime_optical_for_state(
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
            insert_runtime_optical_impl(id, path, Some(client), rom_selection.as_ref(), None, None)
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
        |vm_id| insert_runtime_optical_impl(vm_id, path, None, None, None, None),
    )
}

#[tauri::command]
pub async fn insert_runtime_optical(
    id: String,
    path: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<VmProfile, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "Insert optical disc", move |s| {
            insert_runtime_optical_for_state(&id, &path, s)
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

// Finder can report READY while it is still loading the desktop. An optical
// change raises an interrupt on the system disk's ATA channel. Use the existing
// image preflight as an observation window, without sleeping or queuing a swap.
// Quiet counters reduce exposure to startup I/O, but cannot prove the controller
// is idle or that Finder mounted or released a disc.
pub(crate) fn optical_system_reads(stats: &str) -> Result<u64, String> {
    if !stats
        .split_ascii_whitespace()
        .any(|field| field == "ready=true")
    {
        return Err(
            "Wait for the Finder desktop to finish loading, then insert the disc again.".into(),
        );
    }
    stats
        .split_ascii_whitespace()
        .find_map(|field| field.strip_prefix("system_reads="))
        .and_then(|value| value.parse().ok())
        .ok_or_else(|| "Could not check system disk activity. Try inserting the disc again.".into())
}

#[derive(Clone, Copy)]
pub(crate) enum OpticalGuard<'a> {
    Startup(&'a AtomicU64, u64),
    Private(&'a dyn Fn() -> Result<(), String>),
}

// A confirmed first start has no user waiting to click Retry. Recheck only
// advancing reads, inside the original command's tray reservation. Never retry
// the insert RPC (even a lost reply may mean the guest has received the disc).
// Limit work under the running-map lock to two extra preflights and stop
// scheduling them after two seconds. A same-process Restart can change the
// atomic run id even while this command owns the map.
pub(crate) fn live_optical_preflight(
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
                return Err(
                    "Setup changed or timed out. Use Insert SheepStation Disc in the optical drive menu."
                        .into(),
                );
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

pub(crate) struct SessionOpticalOwner<'a> {
    pub(crate) state: &'a AppState,
    pub(crate) run_id: &'a Arc<AtomicU64>,
    pub(crate) epoch: u64,
}

impl SessionOpticalOwner<'_> {
    pub(crate) fn publish(&self, id: &str, path: &str) -> Result<VmProfile, String> {
        // Serialize the final manifest write with the reaper. If the run still
        // owns the drive, a subsequent stop will see and clear the selection.
        // Never hold the running map while waiting for the optical RPC.
        let running = self.state.running.lock().map_err(|e| e.to_string())?;
        if !running.get(id).is_some_and(|vm| {
            Arc::ptr_eq(&vm.run_id, self.run_id) && vm.run_id.load(Ordering::Acquire) == self.epoch
        }) {
            return Err("Guest session changed.".into());
        }
        vm::set_runtime_optical_media(id, Some(path.to_string()))
    }
}

pub(crate) trait OpticalDrive {
    fn stats(&mut self) -> Result<String, String>;
    fn insert(&mut self, path: &str) -> Result<String, String>;
    fn eject(&mut self) -> Result<String, String>;
}

impl OpticalDrive for rpc_client::RpcClient {
    fn stats(&mut self) -> Result<String, String> {
        self.invoke_get_string(rpc_client::METHOD_GET_STATS)
    }
    fn insert(&mut self, path: &str) -> Result<String, String> {
        self.invoke_string(rpc_client::METHOD_OPTICAL_INSERT, path)
    }
    fn eject(&mut self) -> Result<String, String> {
        self.invoke_get_string(rpc_client::METHOD_OPTICAL_EJECT)
    }
}

pub(crate) fn insert_runtime_optical_impl(
    id: &str,
    path: &str,
    mut rpc: Option<&mut dyn OpticalDrive>,
    live_rom: Option<&vm::MediaRom>,
    guard: Option<OpticalGuard<'_>>,
    session_owner: Option<SessionOpticalOwner<'_>>,
) -> Result<VmProfile, String> {
    let profile = vm::get_profile(&id)?;
    if let Some(reason) = profile.optical_device_topology_reason() {
        return Err(reason);
    }
    if profile.os93_setup == Some(vm::Os93Setup::Checking) {
        return Err("Shut down this Mac to finish 9.3 setup before inserting another disc.".into());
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
        None if rpc.is_some() => {
            return Err("Live optical preflight requires this run's ROM selection.".into())
        }
        None => resolve_profile_rom(&profile, None)?,
    };
    let selected_rom = media_rom_env(&binding)?;
    let validate = || {
        run_disc_insert_preflight(path, system, &selected_rom)
            .map_err(|detail| format!("Optical image is unavailable or incompatible:\n{}", detail))
    };
    if let Some(client) = rpc.as_deref_mut() {
        live_optical_preflight(
            guard,
            || optical_system_reads(&client.stats()?),
            validate,
        )?;
        let response = client.insert(path)?;
        optical_rpc_status(&response)?;
    } else {
        validate()?;
    }
    let published = match session_owner {
        Some(owner) => owner.publish(id, path),
        None => vm::set_runtime_optical_media(id, Some(path.to_string())),
    };
    match published {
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

/// Pre-insertion host admission for signed SheepPkg v2 optical media (#330).
/// Refuses occupied ATA slot 1 (`runtime_optical_media`, `exchange_disk`, `unclassic_disk_attached`)
/// without ejecting anything, verifies ECDSA P-256 signature + admission policy + offline forks
/// + Finder metadata, pins a read-only copy to prevent path-replacement TOCTOU, and attaches
/// ONLY the verified pinned media path.
#[allow(clippy::too_many_arguments)]
pub(crate) fn insert_verified_package_optical_impl(
    id: &str,
    media_path: &Path,
    manifest_bytes: &[u8],
    sig_bytes: &[u8],
    trust_store: &sheeppkg_v2::PackageTrustStore,
    ctx: &sheeppkg_v2::PackageAdmissionContext,
    sealed_dir: &Path,
    rpc: Option<&mut dyn OpticalDrive>,
    live_rom: Option<&vm::MediaRom>,
    guard: Option<OpticalGuard<'_>>,
    session_owner: Option<SessionOpticalOwner<'_>>,
) -> Result<(VmProfile, sheeppkg_v2::VerifiedPackageMedia), String> {
    let profile = vm::get_profile(id)?;
    sheeppkg_v2::ensure_optical_slot_available(&profile, ctx.unclassic_disk_attached)?;
    let mut ctx_with_installed = ctx.clone();
    if ctx_with_installed.installed_versions.is_empty() {
        ctx_with_installed.installed_versions =
            package_install::list_installed_versions(&vm::vm_dir_for(id))?;
    }
    let verified = sheeppkg_v2::verify_and_pin_package_media(
        &profile,
        media_path,
        manifest_bytes,
        sig_bytes,
        trust_store,
        &ctx_with_installed,
        sealed_dir,
    )?;
    let pinned_str = verified.pinned_media_path.to_string_lossy().into_owned();
    let updated =
        insert_runtime_optical_impl(id, &pinned_str, rpc, live_rom, guard, session_owner)?;
    Ok((updated, verified))
}

// ------------------------------------------------------------------ Guest Tools (#3757)

/// Refusals for "Insert Guest Tools", worded for the user. src/shared/guest-tools.ts says the
/// same sentences before the click; these are the backend's own check, so a stale UI cannot
/// insert into a stopped Mac or over a disc.
pub(crate) const GUEST_TOOLS_NOT_RUNNING: &str =
    "Start this Mac first. Guest Tools goes in while Mac OS is running.";
pub(crate) const GUEST_TOOLS_TRAY_FULL: &str = "Eject the current disc first.";
pub(crate) const UNCLASSIC_OPTICAL_SLOT_BUSY: &str =
    "The UnClassic volume is using the second disk slot for this run. Shut down this Mac and \
     insert the disc while stopped so it uses that slot on the next start (shortcuts copied onto \
     your Mac startup disk still launch UnClassic).";
pub(crate) const UNCLASSIC_GUEST_TOOLS_SLOT_BUSY: &str =
    "The UnClassic volume is using the second disk slot for this run. Shut down this Mac, \
     temporarily turn off UnClassic in Mac Settings → UnClassic, start this Mac to insert Guest \
     Tools, then turn UnClassic back on (your Linux apps and files are kept).";
pub(crate) const UNCLASSIC_GUEST_SERVICES_SLOT_BUSY: &str =
    "The UnClassic volume is using the second disk slot for this run. Shut down this Mac, \
     temporarily turn off UnClassic in Mac Settings → UnClassic, start this Mac to insert this \
     disc, then turn UnClassic back on (your Linux apps and files are kept).";

pub(crate) fn guest_depot_insert_refusal(
    inserting: bool,
    unclassic_disk_attached: bool,
) -> Option<&'static str> {
    (inserting && unclassic_disk_attached).then_some(UNCLASSIC_GUEST_SERVICES_SLOT_BUSY)
}

/// Why Guest Tools cannot go in now, or None. Deliberately bounded: it never ejects anything and
/// never attaches the disc for the next start. A disc present at startup makes the ROM try to
/// boot it (docs/dev/SHEEPSSL-BRIDGE-SPIKE.md, "How the app should attach it"), so the only path
/// is the running Mac's optical-insert RPC.
pub(crate) fn guest_tools_insert_refusal_for_run(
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

pub(crate) fn guest_tools_insert_refusal(running: bool, profile: &vm::VmProfile) -> Option<String> {
    guest_tools_insert_refusal_for_run(running, false, profile)
}

/// Guest Tools discs live beside the staged-software cache, under the same library root, so a
/// `--ui-acceptance --library` run keeps them out of the real Application Support folder.
pub(crate) fn guest_tools_disc_dir() -> std::path::PathBuf {
    vm::vm_library_path()
        .parent()
        .map(|parent| parent.join("guest-tools"))
        .unwrap_or_else(|| std::path::PathBuf::from("guest-tools"))
}

/// Whether `path` is one of this app's Guest Tools discs (see `spawn_vm`).
pub(crate) fn is_guest_tools_disc(path: &Path) -> bool {
    guest_tools::is_guest_tools_disc_in(path, &guest_tools_disc_dir())
}

// Call under the Mac's storage lease before launch or after exit. A crash can
// leave a session disc recorded even after setup has switched to the installer
// role. Forget only that exact reference. The live optical setter requires an
// installed Mac, and setup may already own the drive with a different CD.
pub(crate) fn prune_session_optical_media(profile: vm::VmProfile) -> Result<vm::VmProfile, String> {
    let snapshot_optical = snapshots::snapshot_optical_dir(&vm::vm_dir_for(&profile.id));
    if profile
        .runtime_optical_media
        .as_deref()
        .map(Path::new)
        .is_some_and(|path| {
            is_guest_tools_disc(path)
                || guest_services::is_session_disc(path)
                || snapshots::is_snapshot_optical_in(path, &snapshot_optical)
        })
    {
        vm::update_metadata(&profile.id, |current| {
            if current.runtime_optical_media == profile.runtime_optical_media {
                current.runtime_optical_media = None;
            }
        })?;
        return vm::get_profile(&profile.id);
    }
    Ok(profile)
}

pub(crate) fn load_guest_tools_bundle() -> Result<guest_tools::Bundle, String> {
    let dir = guest_tools::locate_bundle_dir()
        .ok_or("This SheepStation build does not include the Guest Tools disc.")?;
    guest_tools::Bundle::load(&dir)
}

/// The per-Mac facts the components' applicability checks read. SheepSSL counts as on only
/// where the engine would run it: Internet (NAT), an engine carrying the SheepSSL capability
/// marker, and either an explicit On pref or Automatic (`unset`/`auto`) when the engine carries
/// `NewSheep-Engine-SheepSSL-Auto/on`.
pub(crate) fn guest_tools_mac_facts_for(
    pf: &prefs::PrefsFile,
    support: engine_identity::SheepSslSupport,
) -> guest_tools::MacFacts {
    guest_tools_mac_facts_with_printer(pf, support, printer_engine_built())
}

pub(crate) fn guest_tools_mac_facts_with_printer(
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

pub(crate) fn guest_tools_mac_facts(id: &str) -> guest_tools::MacFacts {
    let prefs_path = vm::vm_dir_for(id).join("prefs");
    let Ok(pf) = prefs::load_prefs(&prefs_path) else {
        return guest_tools::MacFacts::default();
    };
    guest_tools_mac_facts_for(&pf, sheepssl_engine_support())
}

pub(crate) fn guest_tools_status_for(
    id: &str,
    unclassic_disk_attached: bool,
) -> guest_tools::GuestToolsStatus {
    let bundle = load_guest_tools_bundle();
    let profile = vm::get_profile(id).ok();
    let seen = profile.as_ref().and_then(|p| p.guest_tools_seen.as_ref());
    let installed = profile
        .as_ref()
        .and_then(|p| p.guest_tools_installed.as_ref());
    let holding_older = guest_tools::holding_older_disc(
        profile
            .as_ref()
            .and_then(|p| p.runtime_optical_media.as_deref()),
        &guest_tools_disc_dir(),
        bundle.as_ref().ok(),
    );
    let mut facts = guest_tools_mac_facts(id);
    let hosted_opengl_rom_requirement = profile.as_ref().and_then(hosted_opengl_rom_requirement);
    facts.hosted_opengl_display = hosted_opengl_rom_requirement.is_none()
        && profile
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
    if let Some(reason) = hosted_opengl_rom_requirement {
        if let Some(component) = out.components.iter_mut().find(|c| c.id == "hosted-opengl") {
            component.note = Some(reason.into());
        }
    }
    out
}

#[tauri::command]
pub fn guest_tools_status(id: String, state: State<AppState>) -> guest_tools::GuestToolsStatus {
    let unclassic_disk_attached = state
        .running
        .lock()
        .ok()
        .and_then(|running| running.get(&id).map(|rv| rv.unclassic_disk_attached))
        .unwrap_or(false);
    guest_tools_status_for(&id, unclassic_disk_attached)
}

pub(crate) fn first_disc_allowed(profile: &VmProfile, expected: u64, current: u64) -> bool {
    expected == current
        && expected != 0
        && profile.is_native_separate_newworld()
        && profile.is_installed_newworld()
        && profile.os93_setup.is_none()
        && profile.system_disk_import.is_none()
        && !profile.guest_tools_prompt_dismissed
        && profile.guest_tools_seen.is_none()
        && profile.guest_tools_installed.is_none()
}

pub(crate) const TRANSIENT_SHEEPSTATION_DISC_SENTINEL: &str = "__transient_sheepstation_disc__";

pub(crate) trait VolumeControlRpc {
    fn stats(&mut self) -> Result<String, String>;
    fn list_volumes(&mut self) -> Result<String, String>;
    fn attach_volume(&mut self, path: &str, read_only: bool) -> Result<String, String>;
    fn detach_volume(&mut self, path: &str) -> Result<String, String>;
}

impl VolumeControlRpc for rpc_client::RpcClient {
    fn stats(&mut self) -> Result<String, String> {
        self.with_read_timeout(std::time::Duration::from_secs(2), |c| {
            c.invoke_get_string(rpc_client::METHOD_GET_STATS)
        })
    }

    fn list_volumes(&mut self) -> Result<String, String> {
        self.with_read_timeout(VOLUME_LIST_TIMEOUT, |c| {
            c.invoke_get_string(rpc_client::METHOD_VOLUME_LIST)
        })
    }

    fn attach_volume(&mut self, path: &str, read_only: bool) -> Result<String, String> {
        self.with_read_timeout(VOLUME_RPC_TIMEOUT, |c| {
            c.invoke_string_int32(
                rpc_client::METHOD_VOLUME_ATTACH,
                path,
                if read_only { 1 } else { 0 },
            )
        })
    }

    fn detach_volume(&mut self, path: &str) -> Result<String, String> {
        self.with_read_timeout(VOLUME_RPC_TIMEOUT, |c| {
            c.invoke_string(rpc_client::METHOD_VOLUME_DETACH, path)
        })
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) enum SheepStationDiscInsertRoute {
    Atapi,
    TransientDisk,
}

fn paths_match_or_same_inode(a: &str, b: &Path) -> bool {
    let path_a = Path::new(a);
    if path_a == b {
        return true;
    }
    if let (Ok(ca), Ok(cb)) = (std::fs::canonicalize(path_a), std::fs::canonicalize(b)) {
        if ca == cb {
            return true;
        }
        #[cfg(unix)]
        {
            use std::os::unix::fs::MetadataExt;
            if let (Ok(ma), Ok(mb)) = (std::fs::metadata(&ca), std::fs::metadata(&cb)) {
                if ma.dev() == mb.dev() && ma.ino() == mb.ino() {
                    return true;
                }
            }
        }
    }
    false
}

pub(crate) fn is_transient_sheepstation_disk_path(path: &str, profile: &vm::VmProfile) -> bool {
    path != "hle_disk_0" && !profile.writable_volumes.iter().any(|w| w.path == path)
}

/// Coherent NewWorld dual-driver insert routing:
/// - ATAPI-first (`atapi0`) when slot 1 is completely free.
/// - Transient read-only `.Disk` companion fallback when slot 1 is occupied (`runtime_optical_media`,
///   `exchange_disk`, or `unclassic_disk_attached`) on an installed Coherent NewWorld Mac.
/// - Excludes New Classic (`system_architecture::NEWCLASSIC`), non-installed / OldWorld Macs,
///   active `os93_setup`, and prevents double-attach (`NS_VOL_ALREADY`) when already attached.
pub(crate) fn sheepstation_disc_insert_route(
    running: bool,
    unclassic_disk_attached: bool,
    os93_companion_active: bool,
    transient_disk_attached: Option<&str>,
    profile: &vm::VmProfile,
) -> Result<SheepStationDiscInsertRoute, String> {
    if !running {
        return Err(GUEST_TOOLS_NOT_RUNNING.into());
    }
    if system_architecture::effective(profile) == system_architecture::NEWCLASSIC {
        return Err(
            "Insert SheepStation Disc is only available on Coherent NewWorld Macs, not New Classic."
                .into(),
        );
    }
    if !profile.is_native_separate_newworld() || !profile.is_installed_newworld() {
        return Err("Insert SheepStation Disc requires an installed Coherent NewWorld Mac.".into());
    }
    if os93_companion_active || profile.os93_setup.is_some() {
        return Err("Finish 9.3 setup before inserting the SheepStation Disc.".into());
    }
    if transient_disk_attached
        .is_some_and(|path| is_transient_sheepstation_disk_path(path, profile))
    {
        return Err(
            "SheepStation Disc is already attached in the companion drive. Detach it first."
                .into(),
        );
    }
    if profile
        .runtime_optical_media
        .as_deref()
        .is_some_and(|p| is_guest_tools_disc(Path::new(p)))
    {
        return Err(
            "SheepStation Disc is already in the optical drive. Eject it first before inserting again."
                .into(),
        );
    }
    if profile.runtime_optical_media.is_some()
        || profile.exchange_disk.is_some()
        || unclassic_disk_attached
    {
        Ok(SheepStationDiscInsertRoute::TransientDisk)
    } else {
        Ok(SheepStationDiscInsertRoute::Atapi)
    }
}

const TRANSIENT_SETTLE_MAX_ATTEMPTS: usize = 12;
const TRANSIENT_SETTLE_RETRY_DELAY: std::time::Duration = std::time::Duration::from_millis(250);

/// Spike 3 invariant: never attach a transient `.Disk` companion until `WorkDisk` (and every
/// launch-attachable writable volume) has finished mounting on the Desktop, the `.Disk` driver
/// is open, no host-window coherence pass is active, and the disc path is not already attached.
pub(crate) fn verify_work_mount_settled_for_transient_disk_with(
    vm_dir: &Path,
    profile: &vm::VmProfile,
    disc_path: &Path,
    rpc: &mut dyn VolumeControlRpc,
    max_attempts: usize,
    retry_delay: std::time::Duration,
) -> Result<(), String> {
    if profile
        .writable_volumes
        .iter()
        .any(|v| paths_match_or_same_inode(&v.path, disc_path))
    {
        return Err(
            "SheepStation Disc conflicts with a writable volume path on this Mac (`NS_VOL_ALREADY`)."
                .into(),
        );
    }
    let launch_volumes: Vec<&str> = profile
        .writable_volumes
        .iter()
        .filter(|v| volume_attachable_at_launch(vm_dir, v))
        .map(|v| v.path.as_str())
        .collect();
    let attempts = max_attempts.max(1);
    for attempt in 0..attempts {
        let stats = rpc.stats()?;
        let ready = stats
            .split_ascii_whitespace()
            .any(|field| field == "ready=true");
        if !ready {
            if attempt + 1 < attempts {
                if !retry_delay.is_zero() {
                    std::thread::sleep(retry_delay);
                }
                continue;
            }
            return Err(
                "Wait for Finder to finish starting before attaching the SheepStation Disc."
                    .into(),
            );
        }
        let listing_reply = rpc.list_volumes()?;
        let listing = volumes::parse_listing(&listing_reply)?;
        if listing
            .volumes
            .iter()
            .any(|entry| paths_match_or_same_inode(&entry.path, disc_path))
        {
            return Err(
                "SheepStation Disc is already attached (`NS_VOL_ALREADY`). Detach it first."
                    .into(),
            );
        }
        if !listing.driver_open {
            if attempt + 1 < attempts {
                if !retry_delay.is_zero() {
                    std::thread::sleep(retry_delay);
                }
                continue;
            }
            return Err(
                "The companion disk driver is not ready yet. Wait for Finder or restart this Mac."
                    .into(),
            );
        }
        if listing.volumes.iter().any(|entry| entry.host_window) {
            if attempt + 1 < attempts {
                if !retry_delay.is_zero() {
                    std::thread::sleep(retry_delay);
                }
                continue;
            }
            return Err(
                "Wait for the current Work Disk operation to finish before inserting the SheepStation Disc."
                    .into(),
            );
        }
        let work_settled = launch_volumes.iter().all(|vol_path| {
            listing.volumes.iter().any(|entry| {
                paths_match_or_same_inode(&entry.path, Path::new(vol_path))
                    && entry.installed
                    && entry.mount_state == volumes::MOUNT_STATE_MOUNTED
            })
        });
        if work_settled {
            return Ok(());
        }
        if attempt + 1 < attempts {
            if !retry_delay.is_zero() {
                std::thread::sleep(retry_delay);
            }
            continue;
        }
        return Err(
            "Wait for Work Disk to finish mounting on the Desktop before inserting the SheepStation Disc."
                .into(),
        );
    }
    unreachable!("attempts >= 1")
}

pub(crate) fn verify_work_mount_settled_for_transient_disk(
    id: &str,
    profile: &vm::VmProfile,
    disc_path: &Path,
    rpc: &mut dyn VolumeControlRpc,
) -> Result<(), String> {
    verify_work_mount_settled_for_transient_disk_with(
        &vm::vm_dir_for(id),
        profile,
        disc_path,
        rpc,
        TRANSIENT_SETTLE_MAX_ATTEMPTS,
        TRANSIENT_SETTLE_RETRY_DELAY,
    )
}

pub(crate) fn attach_transient_sheepstation_disc_impl(
    disc_path: &Path,
    rpc: &mut dyn VolumeControlRpc,
) -> Result<String, String> {
    let path_str = disc_path.to_string_lossy().into_owned();
    let reply = rpc.attach_volume(&path_str, true)?;
    let status = volumes::parse_status(&reply)?;
    if status.outcome == volumes::OUTCOME_OK {
        Ok(path_str)
    } else if status.outcome == volumes::OUTCOME_ALREADY {
        Err("SheepStation Disc is already attached (`NS_VOL_ALREADY`). Detach it first.".into())
    } else {
        Err(status.sentence())
    }
}

pub(crate) fn detach_transient_disk_with_rpc(
    rpc: &mut dyn VolumeControlRpc,
    path: &str,
) -> Result<(), String> {
    let reply = rpc.detach_volume(path)?;
    let status = volumes::parse_status(&reply)?;
    if status.outcome == volumes::OUTCOME_OK {
        Ok(())
    } else {
        Err(status.sentence())
    }
}

/// Detach any active transient `.Disk` SheepStation Disc via RPC (`PBUnmountVol`),
/// respecting `fBsyErr` (-47 / `OUTCOME_REFUSED_BUSY`) without force-ejecting.
/// Clears `RunningVm.transient_disk_attached` ONLY on confirmed detach (`Ok(())`).
pub(crate) fn detach_transient_disk_path_for_state(
    id: &str,
    state: &AppState,
) -> Result<bool, String> {
    let profile = vm::get_profile(id)?;
    let has_transient = {
        let running = state.running.lock().map_err(|e| e.to_string())?;
        running
            .get(id)
            .and_then(|rv| rv.transient_disk_attached())
            .is_some_and(|path| is_transient_sheepstation_disk_path(&path, &profile))
    };
    if !has_transient {
        return Ok(false);
    }
    let outcome = with_checked_rpc_context(
        state,
        id,
        |current| {
            if current.os93_companion.is_some() {
                return Err("9.3 setup owns the companion disc. Finish 9.3 setup first.".into());
            }
            Ok(current
                .transient_disk_attached()
                .filter(|path| is_transient_sheepstation_disk_path(path, &profile)))
        },
        |client, maybe_path| {
            let Some(path) = maybe_path else {
                return Ok(false);
            };
            detach_transient_disk_with_rpc(client, &path)?;
            Ok(true)
        },
    )?;
    if outcome == Some(true) {
        let running = state.running.lock().map_err(|e| e.to_string())?;
        if let Some(rv) = running.get(id) {
            rv.set_transient_disk_attached(None);
        }
        return Ok(true);
    }
    Ok(false)
}

pub(crate) fn insert_guest_tools_for_state(
    id: &str,
    expected_run_id: Option<u64>,
    state: &AppState,
) -> Result<VmProfile, String> {
    // Snapshot running state briefly before reading profile JSON or building the SheepStation Disc.
    let (
        is_running,
        unclassic_disk_attached,
        os93_companion_active,
        transient_disk_attached,
        current_run_id,
    ) = {
        let running = state.running.lock().map_err(|e| e.to_string())?;
        match running.get(id) {
            Some(rv) => (
                true,
                rv.unclassic_disk_attached,
                rv.os93_companion.is_some(),
                rv.transient_disk_attached(),
                Some(rv.run_id.load(Ordering::Acquire)),
            ),
            None => (false, false, false, None, None),
        }
    };
    let profile = vm::get_profile(id)?;
    let _route = sheepstation_disc_insert_route(
        is_running,
        unclassic_disk_attached,
        os93_companion_active,
        transient_disk_attached.as_deref(),
        &profile,
    )?;
    // A one-time choice made at installer ejection must never follow a
    // different launch or displace media inserted during first boot.
    if let Some(expected) = expected_run_id {
        let run_id = current_run_id.ok_or(GUEST_TOOLS_NOT_RUNNING)?;
        if !first_disc_allowed(&profile, expected, run_id) {
            return Err(
                "Setup changed. Use Insert SheepStation Disc in the optical drive menu.".into(),
            );
        }
    }
    let disc = prepare_guest_tools_disc(expected_run_id.is_some())?;
    let outcome = with_checked_rpc_context(
        state,
        id,
        |current| {
            let live_profile = vm::get_profile(id)?;
            let route = sheepstation_disc_insert_route(
                true,
                current.unclassic_disk_attached,
                current.os93_companion.is_some(),
                current.transient_disk_attached().as_deref(),
                &live_profile,
            )?;
            if let Some(expected) = expected_run_id {
                if current.run_id.load(Ordering::Acquire) != expected
                    || !first_disc_allowed(&live_profile, expected, expected)
                {
                    return Err(
                        "Setup changed. Use Insert SheepStation Disc in the optical drive menu."
                            .into(),
                    );
                }
            }
            Ok((
                route,
                live_profile,
                current.rom_selection.clone(),
                current.run_id.clone(),
                current.run_id.load(Ordering::Acquire),
            ))
        },
        |client, (route, live_profile, rom_selection, run_id, epoch)| {
            match route {
                SheepStationDiscInsertRoute::Atapi => {
                    insert_runtime_optical_impl(
                        id,
                        &disc.path.to_string_lossy(),
                        Some(client),
                        rom_selection.as_ref(),
                        expected_run_id.map(|run| OpticalGuard::Startup(run_id.as_ref(), run)),
                        Some(SessionOpticalOwner {
                            state,
                            run_id: &run_id,
                            epoch,
                        }),
                    )?;
                    Ok(None)
                }
                SheepStationDiscInsertRoute::TransientDisk => {
                    verify_work_mount_settled_for_transient_disk(
                        id,
                        &live_profile,
                        &disc.path,
                        client,
                    )?;
                    let attached_path =
                        attach_transient_sheepstation_disc_impl(&disc.path, client)?;
                    Ok(Some(attached_path))
                }
            }
        },
    )?
    .ok_or_else(|| GUEST_TOOLS_NOT_RUNNING.to_string())?;
    if let Some(attached_path) = outcome {
        let running = state.running.lock().map_err(|e| e.to_string())?;
        if let Some(rv) = running.get(id) {
            rv.set_transient_disk_attached(Some(attached_path));
        }
    }
    vm::set_guest_tools_seen(id, guest_tools::SeenGuestTools::from_stamp(&disc.stamp))
}

const STAGED_GUEST_TOOLS_MAX_ATTEMPTS: usize = 6;
const STAGED_GUEST_TOOLS_RETRY_DELAY: std::time::Duration = std::time::Duration::from_millis(350);

#[derive(Debug, Clone)]
pub(crate) enum StagedGuestToolsOutcome {
    Inserted(VmProfile),
    SlotOccupiedCleared(VmProfile),
    Skipped,
}

fn is_transient_staged_guest_tools_error(err: &str) -> bool {
    RpcOpError::classify(err).is_busy()
        || err.contains("reading the system disk")
        || err.contains("Finder desktop to finish loading")
        || err.contains("Cannot read rpc_socket")
        || err.contains("RPC connect failed")
}

pub(crate) fn insert_staged_guest_tools_once_with(
    id: &str,
    unclassic_disk_attached: bool,
    storage_lock: &vm::StorageLock,
    disc: &guest_tools::EnsuredDisc,
    rpc: &mut dyn OpticalDrive,
    guard: Option<OpticalGuard<'_>>,
    insert_fn: impl FnOnce(&str, &Path, &mut dyn OpticalDrive) -> Result<VmProfile, String>,
) -> Result<StagedGuestToolsOutcome, String> {
    if let Some(OpticalGuard::Startup(current, expected)) = guard {
        if current.load(Ordering::Acquire) != expected {
            return Ok(StagedGuestToolsOutcome::Skipped);
        }
    }
    let profile = vm::get_profile(id)?;
    if !profile.stage_guest_tools_on_next_boot {
        return Ok(StagedGuestToolsOutcome::Skipped);
    }
    if profile.runtime_optical_media.is_some()
        || profile.exchange_disk.is_some()
        || unclassic_disk_attached
    {
        let updated = vm::set_stage_guest_tools_on_next_boot_with_lock(id, false, storage_lock)?;
        return Ok(StagedGuestToolsOutcome::SlotOccupiedCleared(updated));
    }
    insert_fn(id, &disc.path, rpc)?;
    vm::set_guest_tools_seen(id, guest_tools::SeenGuestTools::from_stamp(&disc.stamp))?;
    let updated = vm::set_stage_guest_tools_on_next_boot_with_lock(id, false, storage_lock)?;
    Ok(StagedGuestToolsOutcome::Inserted(updated))
}

/// Insert Guest Tools on the next settled boot after an OS 9.3 upgrade staged it.
/// Never auto-enables Hosted OpenGL, Agent, MCP, Hybrid, or WebView (`prepare_guest_tools_disc(false)`),
/// never displaces occupied slot-1 media, and clears `stage_guest_tools_on_next_boot` only on
/// confirmed insertion or genuine slot-1 occupancy.
pub(crate) fn insert_staged_guest_tools_after_boot(
    app: &tauri::AppHandle,
    id: &str,
    expected_run_id: u64,
) -> Result<bool, String> {
    if expected_run_id == 0 {
        return Ok(false);
    }
    let state = app.state::<AppState>();
    let (storage_lock, unclassic_disk_attached, run_id_arc) = {
        let running = state.running.lock().map_err(|e| e.to_string())?;
        let Some(rv) = running.get(id) else {
            return Ok(false);
        };
        if rv.run_id.load(Ordering::Acquire) != expected_run_id {
            return Ok(false);
        }
        (
            rv._storage_lock.clone(),
            rv.unclassic_disk_attached,
            Arc::clone(&rv.run_id),
        )
    };
    let profile = vm::get_profile(id)?;
    if !profile.stage_guest_tools_on_next_boot {
        return Ok(false);
    }
    if profile.runtime_optical_media.is_some()
        || profile.exchange_disk.is_some()
        || unclassic_disk_attached
    {
        vm::set_stage_guest_tools_on_next_boot_with_lock(id, false, &storage_lock)?;
        let _ = app.emit("vm-updated", serde_json::json!({ "id": id }));
        return Ok(false);
    }
    let disc = prepare_guest_tools_disc(false)?;
    for attempt in 0..STAGED_GUEST_TOOLS_MAX_ATTEMPTS {
        if run_id_arc.load(Ordering::Acquire) != expected_run_id {
            return Ok(false);
        }
        let outcome = with_checked_rpc_context(
            &state,
            id,
            |current| {
                if current.run_id.load(Ordering::Acquire) != expected_run_id {
                    return Err("Guest session changed.".into());
                }
                Ok((
                    current.unclassic_disk_attached,
                    current.rom_selection.clone(),
                    Arc::clone(&current.run_id),
                    current._storage_lock.clone(),
                ))
            },
            |client, (unclassic_now, live_rom, run_arc, lock_now)| {
                insert_staged_guest_tools_once_with(
                    id,
                    unclassic_now,
                    &lock_now,
                    &disc,
                    client,
                    Some(OpticalGuard::Startup(&run_arc, expected_run_id)),
                    |mac_id, disc_path, drv| {
                        insert_runtime_optical_impl(
                            mac_id,
                            &disc_path.to_string_lossy(),
                            Some(drv),
                            live_rom.as_ref(),
                            Some(OpticalGuard::Startup(&run_arc, expected_run_id)),
                            Some(SessionOpticalOwner {
                                state: &state,
                                run_id: &run_arc,
                                epoch: expected_run_id,
                            }),
                        )
                    },
                )
            },
        );
        match outcome {
            Ok(None) => return Ok(false),
            Ok(Some(StagedGuestToolsOutcome::Inserted(_))) => {
                let _ = app.emit("vm-updated", serde_json::json!({ "id": id }));
                return Ok(true);
            }
            Ok(Some(StagedGuestToolsOutcome::SlotOccupiedCleared(_))) => {
                let _ = app.emit("vm-updated", serde_json::json!({ "id": id }));
                return Ok(false);
            }
            Ok(Some(StagedGuestToolsOutcome::Skipped)) => return Ok(false),
            Err(err) if err == "Guest session changed." => return Ok(false),
            Err(err)
                if attempt + 1 < STAGED_GUEST_TOOLS_MAX_ATTEMPTS
                    && is_transient_staged_guest_tools_error(&err) =>
            {
                std::thread::sleep(STAGED_GUEST_TOOLS_RETRY_DELAY);
            }
            Err(err) => return Err(err),
        }
    }
    Ok(false)
}

/// Build (or reuse) this host's SheepStation Disc and put it in the running Mac's ATAPI drive
/// (or transient read-only `.Disk` companion when ATAPI slot 1 is occupied on Coherent NewWorld).
#[tauri::command]
pub async fn insert_guest_tools(
    id: String,
    expected_run_id: Option<u64>,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<VmProfile, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let app_emit = app.clone();
        let id_emit = id.clone();
        let profile = run_blocking_state(app, "Insert SheepStation Disc", move |s| {
            insert_guest_tools_for_state(&id, expected_run_id, s)
        })
        .await?;
        let transient_path = state
            .running
            .lock()
            .ok()
            .and_then(|running| running.get(&id_emit).and_then(|rv| rv.transient_disk_attached()));
        let _ = app_emit.emit(
            "transient-disk-changed",
            serde_json::json!({
                "id": id_emit,
                "attached": transient_path.is_some(),
                "path": transient_path,
            }),
        );
        Ok(profile)
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn set_guest_tools_prompt_dismissed(
    id: String,
    dismissed: bool,
) -> Result<VmProfile, crate::error::CommandError> {
    let result: Result<_, String> = (|| vm::set_guest_tools_prompt_dismissed(&id, dismissed))();
    result.map_err(crate::error::CommandError::from)
}

/// Build or reuse this host's disc from the shipped bundle (shared by the command and the
/// `--acceptance insert-guest-tools` seam, so a live lane measures the same code).
pub(crate) fn prepare_guest_tools_disc(startup: bool) -> Result<guest_tools::EnsuredDisc, String> {
    let bundle = load_guest_tools_bundle()?;
    let inputs = guest_tools::HostInputs::read(guest_tools::sheepssl_state_dir().as_deref());
    let build = if startup && bundle.manifest.disc_version >= 9 {
        guest_tools::ensure_startup_disc
    } else {
        guest_tools::ensure_disc
    };
    build(
        &bundle,
        &guest_tools_disc_dir(),
        &inputs,
        &staged_images_in_use(),
    )
}

fn startup_disc_is_live(profile: &VmProfile, disc_dir: &Path) -> bool {
    // A Guest Tools path left over from an earlier session cannot describe
    // the Apple CD in the drive. Only session cleanup can retire that record.
    if profile.os93_setup == Some(vm::Os93Setup::Checking)
        || (profile.os93_setup.is_some() && profile.boots_native_newworld_installer())
    {
        return false;
    }
    profile
        .runtime_optical_media
        .as_deref()
        .is_some_and(|path| guest_tools::is_startup_disc(Path::new(path), disc_dir))
}

pub(crate) fn retire_startup_disc_for_state(
    state: &AppState,
    id: &str,
    run_id: u64,
    disc_dir: &Path,
    before_checked_rpc: impl FnOnce(),
) -> Result<bool, String> {
    let session_matches = {
        let running = state.running.lock().map_err(|e| e.to_string())?;
        running
            .get(id)
            .is_some_and(|current| {
                current.os93_companion.is_none() && current.run_id.load(Ordering::Acquire) == run_id
            })
    };
    if !session_matches {
        return Ok(false);
    }
    if !startup_disc_is_live(&vm::get_profile(id)?, disc_dir) {
        return Ok(false);
    }
    before_checked_rpc();
    let retired = with_checked_rpc_context(
        state,
        id,
        |current| Ok(current.os93_companion.is_none().then(|| current.run_id.clone())),
        |client, generation| {
            let Some(generation) = generation else {
                return Ok(false);
            };
            if !startup_disc_is_live(&vm::get_profile(id)?, disc_dir)
                || generation.load(Ordering::Acquire) != run_id
            {
                return Ok(false);
            }
            eject_runtime_optical_impl(id, Some(client))?;
            Ok(true)
        },
    )?;
    Ok(retired == Some(true))
}

pub(crate) fn retire_startup_disc(
    app: &tauri::AppHandle,
    id: &str,
    run_id: u64,
) -> Result<(), String> {
    let Some(state) = app.try_state::<AppState>() else {
        return Ok(());
    };
    if retire_startup_disc_for_state(&state, id, run_id, &guest_tools_disc_dir(), || {})? {
        let _ = app.emit("vm-updated", serde_json::json!({ "id": id }));
    }
    Ok(())
}

pub(crate) fn check_eject_selection(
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

pub(crate) fn eject_runtime_optical_for_state(
    id: &str,
    expected_path: Option<&str>,
    expected_run_id: Option<u64>,
    state: &AppState,
) -> Result<VmProfile, String> {
    if expected_path == Some(TRANSIENT_SHEEPSTATION_DISC_SENTINEL) {
        let (is_running, current_run_id, os93_active) = {
            let running = state.running.lock().map_err(|e| e.to_string())?;
            match running.get(id) {
                Some(rv) => (
                    true,
                    Some(rv.run_id.load(Ordering::Acquire)),
                    rv.os93_companion.is_some(),
                ),
                None => (false, None, false),
            }
        };
        if !is_running {
            return Err("This Mac is not running.".into());
        }
        if os93_active {
            return Err("9.3 setup owns the companion disc. Finish 9.3 setup first.".into());
        }
        if expected_run_id.is_some() && current_run_id != expected_run_id {
            return Err("The disc or Mac session changed. Check the drive before detaching.".into());
        }
        let detached = detach_transient_disk_path_for_state(id, state)?;
        if !detached {
            return Err("SheepStation Disc is not attached in the companion drive.".into());
        }
        return vm::get_profile(id);
    }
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
        check_eject_selection(
            expected,
            expected_run_id,
            profile.runtime_optical_media.as_deref(),
            current,
        )?;
    }
    if let Some(profile) = with_checked_rpc_context(
        state,
        id,
        |current| {
            // Setup asks Mac OS to eject the Apple CD on unit 1 after
            // Restart. Its event must never clear a saved runtime disc.
            if current.os93_companion.is_some() {
                return Err("9.3 setup ejects the Apple CD after Restart. If it stays mounted, eject it in Finder.".into());
            }
            if expected_path.is_some()
                && Some(current.run_id.load(Ordering::Acquire)) != expected_run_id
            {
                return Err(
                    "The disc or Mac session changed. Check the drive before ejecting.".into(),
                );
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
pub async fn eject_runtime_optical(
    id: String,
    expected_path: Option<String>,
    expected_run_id: Option<u64>,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<VmProfile, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        let is_transient_detach =
            expected_path.as_deref() == Some(TRANSIENT_SHEEPSTATION_DISC_SENTINEL);
        let app_emit = app.clone();
        let id_emit = id.clone();
        let profile = run_blocking_state(app, "Eject optical disc", move |s| {
            eject_runtime_optical_for_state(&id, expected_path.as_deref(), expected_run_id, s)
        })
        .await?;
        if is_transient_detach {
            let _ = app_emit.emit(
                "transient-disk-changed",
                serde_json::json!({
                    "id": id_emit,
                    "attached": false,
                    "path": serde_json::Value::Null,
                }),
            );
        }
        Ok(profile)
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn rollback_runtime_optical_guest(
    client: &mut dyn OpticalDrive,
    previous: Option<&str>,
) -> Result<String, String> {
    let response = match previous {
        Some(path) => client.insert(path)?,
        None => client.eject()?,
    };
    optical_rpc_status(&response)?;
    Ok("The live drive was restored to its previous state".to_string())
}

pub(crate) fn eject_runtime_optical_impl(
    id: &str,
    mut rpc: Option<&mut dyn OpticalDrive>,
) -> Result<VmProfile, String> {
    let profile = vm::get_profile(&id)?;
    if profile.runtime_optical_media.is_none() {
        return Ok(profile);
    }
    if let Some(client) = rpc.as_deref_mut() {
        let response = client.eject()?;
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

#[tauri::command]
pub fn set_newworld_media(
    id: String,
    path: String,
    state: State<AppState>,
) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = (|| {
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
        run_newworld_preflight(
            &path,
            Some(&media_rom_env(&resolve_profile_rom(
                &profile,
                Some(&path),
            )?)?),
        )?;
        vm::set_newworld_media_source(&id, path)
    })();
    result.map_err(crate::error::CommandError::from)
}

#[cfg(test)]
mod tests {
    use super::*;
    #[cfg(target_os = "macos")]
    use sheepstation_core::sheeppkg_v2::{
        self, test_support as pkg_test, FinderMetadata, PackageAdmissionContext,
        PackageMediaDescriptor, PackagePayloadDescriptor, PackageTrustStore, SheepPkgV2Manifest,
        SHEEPPKG_V2_SCHEMA, SHEEPPKG_V2_SIGNING_CONTEXT,
    };
    #[cfg(not(target_os = "macos"))]
    use sheepstation_core::sheeppkg_v2::{PackageAdmissionContext, PackageTrustStore};

    struct MockOpticalDrive {
        inserted: Vec<String>,
        ejected: usize,
    }

    impl OpticalDrive for MockOpticalDrive {
        fn stats(&mut self) -> Result<String, String> {
            Ok("ready=true system_reads=0".to_string())
        }
        fn insert(&mut self, path: &str) -> Result<String, String> {
            self.inserted.push(path.to_string());
            Ok(r#"{"ok":true}"#.to_string())
        }
        fn eject(&mut self) -> Result<String, String> {
            self.ejected += 1;
            Ok(r#"{"ok":true}"#.to_string())
        }
    }

    #[test]
    #[cfg(target_os = "macos")]
    fn verified_package_optical_refuses_occupied_drive_and_tampered_inputs_without_ejecting() {
        let dir = sheepstation_core::test_support::TempDir::new("ss-optical-pkg");
        vm::test_with_library_root(dir.path(), || {
            let id = "opt-pkg-mac";
            let vm_dir = vm::vm_dir_for(id);
            std::fs::create_dir_all(&vm_dir).unwrap();
            let sys_disk = vm_dir.join("system.dsk");
            std::fs::write(&sys_disk, vec![0u8; 4096]).unwrap();

            let make_profile = |runtime_opt: Option<&str>, exchange: Option<&str>, cap: Option<&str>| {
                let mut v = serde_json::json!({
                    "id": id,
                    "name": "OptPkg",
                    "rom_path": "",
                    "ram_mb": 256,
                    "disk_paths": [sys_disk.to_string_lossy()],
                    "cd_path": "",
                    "screen": "win/800/600",
                    "machine_target": "newworld",
                    "storage_topology": "native-separate-v1",
                    "system_disk": sys_disk.to_string_lossy(),
                    "newworld_boot_role": "installed",
                    "os_target": "macos922",
                    "runtime_optical_media": runtime_opt,
                    "exchange_disk": exchange,
                });
                if let Some(c) = cap {
                    v["machine_capability"] = serde_json::json!(c);
                }
                serde_json::from_value::<VmProfile>(v).unwrap()
            };

            let kp = pkg_test::EphemeralTestKeypair::generate("ephemeral-opt").unwrap();
            let mut store = PackageTrustStore::new();
            store.insert(kp.trusted_key(None)).unwrap();

            let data_fork = b"SheepCount PEF payload".to_vec();
            let rsrc_fork = b"SheepCount RSRC".to_vec();
            let pkg_img = dir.path().join("pkg.dsk");
            pkg_test::build_test_package_image(
                &pkg_img,
                "/SheepCount",
                &data_fork,
                &rsrc_fork,
                *b"APPL",
                *b"Sct1",
                0x0100,
            )
            .unwrap();
            let img_bytes = std::fs::read(&pkg_img).unwrap();
            let manifest = SheepPkgV2Manifest {
                schema: SHEEPPKG_V2_SCHEMA.into(),
                package_id: "org.sheepstation.sheepcount".into(),
                version: "1.0.0".into(),
                min_os_version: "9.2.2".into(),
                requires_profile: "enhanced".into(),
                requires_host_caps: vec![],
                restart_mode: "none".into(),
                dependencies: vec![],
                media: PackageMediaDescriptor {
                    image_sha256: sheeppkg_v2::sha256_hex(&img_bytes),
                    image_size_bytes: img_bytes.len() as u64,
                    volume_name: "MacHD".into(),
                },
                payloads: vec![PackagePayloadDescriptor {
                    source_path: "/SheepCount".into(),
                    install_path: "/Applications (Mac OS 9)/SheepCount".into(),
                    data_fork_sha256: sheeppkg_v2::sha256_hex(&data_fork),
                    data_fork_bytes: data_fork.len() as u64,
                    resource_fork_sha256: sheeppkg_v2::sha256_hex(&rsrc_fork),
                    resource_fork_bytes: rsrc_fork.len() as u64,
                    finder_metadata: FinderMetadata {
                        file_type: "APPL".into(),
                        creator: "Sct1".into(),
                        fd_flags: 0x0100,
                    },
                }],
            };
            let manifest_bytes = serde_json::to_vec_pretty(&manifest).unwrap();
            let sig_bytes = kp
                .sign_manifest(SHEEPPKG_V2_SIGNING_CONTEXT, &manifest_bytes)
                .unwrap();
            let sealed = dir.path().join("sealed");

            for (label, profile, unclassic_busy) in [
                ("optical", make_profile(Some("/tmp/existing.iso"), None, Some("enhanced")), false),
                ("exchange", make_profile(None, Some("/tmp/exchange.dsk"), Some("enhanced")), false),
                ("unclassic", make_profile(None, None, Some("enhanced")), true),
            ] {
                vm::save_test_manifest(&[profile]).unwrap();
                let mut drive = MockOpticalDrive {
                    inserted: vec![],
                    ejected: 0,
                };
                let ctx = PackageAdmissionContext {
                    unclassic_disk_attached: unclassic_busy,
                    ..Default::default()
                };
                let err = insert_verified_package_optical_impl(
                    id,
                    &pkg_img,
                    &manifest_bytes,
                    &sig_bytes,
                    &store,
                    &ctx,
                    &sealed,
                    Some(&mut drive),
                    None,
                    None,
                    None,
                )
                .unwrap_err();
                assert!(!err.is_empty(), "{label} should refuse");
                assert_eq!(drive.ejected, 0, "{label} must NEVER eject existing media");
                assert!(drive.inserted.is_empty(), "{label} must NEVER insert over busy slot");
            }

            // Unsupported profile (faithful) refuses BEFORE ROM/emulator preflight or insertion.
            vm::save_test_manifest(&[make_profile(None, None, None)]).unwrap();
            let mut drive = MockOpticalDrive {
                inserted: vec![],
                ejected: 0,
            };
            assert!(insert_verified_package_optical_impl(
                id,
                &pkg_img,
                &manifest_bytes,
                &sig_bytes,
                &store,
                &PackageAdmissionContext::default(),
                &sealed,
                Some(&mut drive),
                None,
                None,
                None,
            )
            .is_err());
            assert_eq!(drive.ejected, 0);
            assert!(drive.inserted.is_empty());
        });
    }

    #[test]
    fn verified_package_optical_refuses_occupied_drive_cross_platform() {
        let dir = sheepstation_core::test_support::TempDir::new("ss-optical-pkg-xplat");
        vm::test_with_library_root(dir.path(), || {
            let id = "opt-pkg-xplat";
            let vm_dir = vm::vm_dir_for(id);
            std::fs::create_dir_all(&vm_dir).unwrap();
            let sys_disk = vm_dir.join("system.dsk");
            std::fs::write(&sys_disk, vec![0u8; 4096]).unwrap();
            let profile: VmProfile = serde_json::from_value(serde_json::json!({
                "id": id,
                "name": "OptPkg",
                "rom_path": "",
                "ram_mb": 256,
                "disk_paths": [sys_disk.to_string_lossy()],
                "cd_path": "",
                "screen": "win/800/600",
                "machine_target": "newworld",
                "storage_topology": "native-separate-v1",
                "system_disk": sys_disk.to_string_lossy(),
                "newworld_boot_role": "installed",
                "os_target": "macos922",
                "runtime_optical_media": "/tmp/existing.iso",
                "machine_capability": "enhanced",
            }))
            .unwrap();
            vm::save_test_manifest(&[profile]).unwrap();
            let mut drive = MockOpticalDrive {
                inserted: vec![],
                ejected: 0,
            };
            let fake_pkg = dir.path().join("fake.dsk");
            std::fs::write(&fake_pkg, vec![0u8; 1024]).unwrap();
            let err = insert_verified_package_optical_impl(
                id,
                &fake_pkg,
                b"{}",
                b"{}",
                &PackageTrustStore::new(),
                &PackageAdmissionContext::default(),
                &dir.path().join("sealed"),
                Some(&mut drive),
                None,
                None,
                None,
            )
            .unwrap_err();
            assert!(!err.is_empty());
            assert_eq!(drive.ejected, 0);
            assert!(drive.inserted.is_empty());
        });
    }

    #[test]
    fn staged_guest_tools_after_boot_insertion_occupancy_transient_and_run_id_guard() {
        let dir = sheepstation_core::test_support::TempDir::new("ss-staged-gt");
        vm::test_with_library_root(dir.path(), || {
            let id = "staged-gt-mac";
            let vm_dir = vm::vm_dir_for(id);
            std::fs::create_dir_all(&vm_dir).unwrap();
            let sys_disk = vm_dir.join("system.dsk");
            std::fs::write(&sys_disk, vec![0u8; 4096]).unwrap();
            let disc_iso = dir.path().join("guest-tools-15.iso");
            std::fs::write(&disc_iso, b"iso-bytes").unwrap();
            let ensured = guest_tools::EnsuredDisc {
                path: disc_iso.clone(),
                rebuilt: true,
                stamp: guest_tools::Stamp {
                    schema: "guest-tools-stamp/1".into(),
                    disc_version: 15,
                    components: Default::default(),
                    template_sha256: "abc".into(),
                    tools_digest: None,
                    host_inputs: Default::default(),
                    image: "guest-tools-15.iso".into(),
                    image_sha256: "abc123".into(),
                },
            };

            let make_profile = |staged: bool, runtime_opt: Option<&str>, exchange: Option<&str>| {
                serde_json::from_value::<VmProfile>(serde_json::json!({
                    "id": id,
                    "name": "Staged GT Mac",
                    "rom_path": "",
                    "ram_mb": 256,
                    "disk_paths": [sys_disk.to_string_lossy()],
                    "cd_path": "",
                    "screen": "win/800/600",
                    "machine_target": "newworld",
                    "storage_topology": "native-separate-v1",
                    "system_disk": sys_disk.to_string_lossy(),
                    "newworld_boot_role": "installed",
                    "os_target": "macos922",
                    "stage_guest_tools_on_next_boot": staged,
                    "runtime_optical_media": runtime_opt,
                    "exchange_disk": exchange,
                }))
                .unwrap()
            };

            // 1. Confirmed insertion clears stage_guest_tools_on_next_boot and records seen.
            vm::save_test_manifest(&[make_profile(true, None, None)]).unwrap();
            let lock = vm::lock_storage(id).unwrap();
            let run_id = AtomicU64::new(7);
            let mut drive = MockOpticalDrive {
                inserted: vec![],
                ejected: 0,
            };
            let outcome = insert_staged_guest_tools_once_with(
                id,
                false,
                &lock,
                &ensured,
                &mut drive,
                Some(OpticalGuard::Startup(&run_id, 7)),
                |mac_id, path, drv| {
                    drv.insert(&path.to_string_lossy())?;
                    vm::set_runtime_optical_media(mac_id, Some(path.to_string_lossy().into_owned()))
                },
            )
            .unwrap();
            match outcome {
                StagedGuestToolsOutcome::Inserted(updated) => {
                    assert!(!updated.stage_guest_tools_on_next_boot);
                    assert_eq!(
                        updated.guest_tools_seen.as_ref().map(|s| s.disc_version),
                        Some(15)
                    );
                }
                other => panic!("expected Inserted, got {other:?}"),
            }
            assert_eq!(drive.inserted.len(), 1);
            drop(lock);

            // 2. Genuine slot-1 occupancy (optical, exchange, unclassic) clears flag WITHOUT inserting or ejecting.
            for (label, runtime_opt, exchange, unclassic) in [
                ("optical", Some("/tmp/user.iso"), None, false),
                ("exchange", None, Some("/tmp/user-exch.dsk"), false),
                ("unclassic", None, None, true),
            ] {
                vm::save_test_manifest(&[make_profile(true, runtime_opt, exchange)]).unwrap();
                let lock = vm::lock_storage(id).unwrap();
                let mut drive = MockOpticalDrive {
                    inserted: vec![],
                    ejected: 0,
                };
                let mut insert_called = false;
                let outcome = insert_staged_guest_tools_once_with(
                    id,
                    unclassic,
                    &lock,
                    &ensured,
                    &mut drive,
                    Some(OpticalGuard::Startup(&run_id, 7)),
                    |_mac_id, _path, _drv| {
                        insert_called = true;
                        unreachable!("slot-1 occupied must not insert")
                    },
                )
                .unwrap();
                assert!(!insert_called, "{label} must not call insert");
                assert_eq!(drive.ejected, 0, "{label} must not eject");
                assert!(drive.inserted.is_empty(), "{label} must not insert");
                assert!(matches!(
                    outcome,
                    StagedGuestToolsOutcome::SlotOccupiedCleared(ref p) if !p.stage_guest_tools_on_next_boot
                ));
                assert!(!vm::get_profile(id).unwrap().stage_guest_tools_on_next_boot);
                drop(lock);
            }

            // 3. Transient failure preserves stage_guest_tools_on_next_boot == true.
            vm::save_test_manifest(&[make_profile(true, None, None)]).unwrap();
            let lock = vm::lock_storage(id).unwrap();
            let mut drive = MockOpticalDrive {
                inserted: vec![],
                ejected: 0,
            };
            let err = insert_staged_guest_tools_once_with(
                id,
                false,
                &lock,
                &ensured,
                &mut drive,
                Some(OpticalGuard::Startup(&run_id, 7)),
                |_mac_id, _path, _drv| {
                    Err("Mac OS is reading the system disk. Wait for disk activity to stop, then insert the disc again.".into())
                },
            )
            .unwrap_err();
            assert!(is_transient_staged_guest_tools_error(&err));
            assert!(vm::get_profile(id).unwrap().stage_guest_tools_on_next_boot);

            // 4. Stale run_id returns Skipped and preserves stage_guest_tools_on_next_boot == true.
            let stale_run = AtomicU64::new(8);
            let outcome = insert_staged_guest_tools_once_with(
                id,
                false,
                &lock,
                &ensured,
                &mut drive,
                Some(OpticalGuard::Startup(&stale_run, 7)),
                |_mac_id, _path, _drv| unreachable!("stale run_id must skip"),
            )
            .unwrap();
            assert!(matches!(outcome, StagedGuestToolsOutcome::Skipped));
            assert!(vm::get_profile(id).unwrap().stage_guest_tools_on_next_boot);
            drop(lock);
        });
    }

    struct MockVolumeControlRpc {
        stats_seq: std::collections::VecDeque<String>,
        listings_seq: std::collections::VecDeque<String>,
        attach_reply: String,
        detach_reply: String,
        attached_calls: Vec<(String, bool)>,
        detached_calls: Vec<String>,
    }

    impl VolumeControlRpc for MockVolumeControlRpc {
        fn stats(&mut self) -> Result<String, String> {
            Ok(self
                .stats_seq
                .pop_front()
                .unwrap_or_else(|| "ready=true reads=10".into()))
        }

        fn list_volumes(&mut self) -> Result<String, String> {
            Ok(self
                .listings_seq
                .pop_front()
                .unwrap_or_else(|| r#"{"ok":true,"driver_open":true,"volumes":[]}"#.into()))
        }

        fn attach_volume(&mut self, path: &str, read_only: bool) -> Result<String, String> {
            self.attached_calls.push((path.to_string(), read_only));
            Ok(self.attach_reply.clone())
        }

        fn detach_volume(&mut self, path: &str) -> Result<String, String> {
            self.detached_calls.push(path.to_string());
            Ok(self.detach_reply.clone())
        }
    }

    #[test]
    fn sheepstation_disc_dual_driver_route_policy() {
        let dir = sheepstation_core::test_support::TempDir::new("ss-dual-route");
        vm::test_with_library_root(dir.path(), || {
            let sys_disk = dir.path().join("system.dsk");
            std::fs::write(&sys_disk, vec![0u8; 4096]).unwrap();
            let make_nw = |extra: serde_json::Value| -> VmProfile {
                let mut base = serde_json::json!({
                    "id": "nw-mac",
                    "name": "NW",
                    "rom_path": "",
                    "ram_mb": 256,
                    "disk_paths": [sys_disk.to_string_lossy()],
                    "cd_path": "",
                    "screen": "win/800/600",
                    "machine_target": "newworld",
                    "storage_topology": "native-separate-v1",
                    "system_disk": sys_disk.to_string_lossy(),
                    "newworld_boot_role": "installed",
                    "os_target": "macos922",
                    "machine_capability": "faithful",
                });
                if let (Some(obj), Some(ext)) = (base.as_object_mut(), extra.as_object()) {
                    for (k, v) in ext {
                        obj.insert(k.clone(), v.clone());
                    }
                }
                serde_json::from_value(base).unwrap()
            };

            let free = make_nw(serde_json::json!({}));
            assert_eq!(
                sheepstation_disc_insert_route(true, false, false, None, &free).unwrap(),
                SheepStationDiscInsertRoute::Atapi
            );
            assert_eq!(
                sheepstation_disc_insert_route(
                    true,
                    false,
                    false,
                    None,
                    &make_nw(serde_json::json!({"machine_capability": "enhanced"})),
                )
                .unwrap(),
                SheepStationDiscInsertRoute::Atapi
            );

            // Slot 1 occupied by user CD, exchange_disk, or unclassic routes to TransientDisk.
            assert_eq!(
                sheepstation_disc_insert_route(
                    true,
                    false,
                    false,
                    None,
                    &make_nw(serde_json::json!({"runtime_optical_media": "/tmp/user.iso"})),
                )
                .unwrap(),
                SheepStationDiscInsertRoute::TransientDisk
            );
            assert_eq!(
                sheepstation_disc_insert_route(
                    true,
                    false,
                    false,
                    None,
                    &make_nw(serde_json::json!({"exchange_disk": "/tmp/exch.dsk"})),
                )
                .unwrap(),
                SheepStationDiscInsertRoute::TransientDisk
            );
            assert_eq!(
                sheepstation_disc_insert_route(true, true, false, None, &free).unwrap(),
                SheepStationDiscInsertRoute::TransientDisk
            );

            // Refusals: stopped, double-attach in .Disk, SheepStation disc already in ATAPI,
            // os93_setup, New Classic, and OldWorld.
            assert_eq!(
                sheepstation_disc_insert_route(false, false, false, None, &free).unwrap_err(),
                GUEST_TOOLS_NOT_RUNNING
            );
            assert!(sheepstation_disc_insert_route(
                true,
                false,
                false,
                Some("/tmp/sheepstation-disc.img"),
                &free
            )
            .unwrap_err()
            .contains("already attached"));

            let gt_dir = guest_tools_disc_dir();
            std::fs::create_dir_all(&gt_dir).unwrap();
            let existing_ss_disc = gt_dir.join("sheepstation-guest-tools-0123456789abcdef.img");
            assert!(sheepstation_disc_insert_route(
                true,
                false,
                false,
                None,
                &make_nw(serde_json::json!({"runtime_optical_media": existing_ss_disc.to_string_lossy()})),
            )
            .unwrap_err()
            .contains("already in the optical drive"));

            assert!(sheepstation_disc_insert_route(
                true,
                false,
                true,
                None,
                &free,
            )
            .unwrap_err()
            .contains("9.3 setup"));

            let new_classic: VmProfile = serde_json::from_value(serde_json::json!({
                "id": "nc-mac",
                "name": "NC",
                "rom_path": "",
                "ram_mb": 256,
                "disk_paths": [sys_disk.to_string_lossy()],
                "cd_path": "",
                "screen": "win/800/600",
                "machine_target": "newworld",
                "system_architecture": "newclassic",
                "storage_topology": "native-separate-v1",
                "system_disk": sys_disk.to_string_lossy(),
                "newworld_boot_role": "installed",
                "os_target": "macos922",
            }))
            .unwrap();
            assert!(
                sheepstation_disc_insert_route(true, false, false, None, &new_classic)
                    .unwrap_err()
                    .contains("New Classic")
            );
        });
    }

    #[test]
    fn transient_disk_settle_check_attach_ro_and_busy_detach() {
        let dir = sheepstation_core::test_support::TempDir::new("ss-transient-disk");
        let vm_dir = dir.path().join("vm");
        std::fs::create_dir_all(&vm_dir).unwrap();
        let work_path = vm_dir.join("work.dsk");
        std::fs::write(&work_path, vec![0u8; 4096]).unwrap();
        let disc_path = dir.path().join("sheepstation-guest-tools-1.img");
        std::fs::write(&disc_path, vec![0u8; 4096]).unwrap();

        let profile: VmProfile = serde_json::from_value(serde_json::json!({
            "id": "vm",
            "name": "VM",
            "rom_path": "",
            "ram_mb": 256,
            "disk_paths": [],
            "cd_path": "",
            "screen": "win/800/600",
            "machine_target": "newworld",
            "storage_topology": "native-separate-v1",
            "newworld_boot_role": "installed",
            "os_target": "macos922",
            "writable_volumes": [{
                "path": work_path.to_string_lossy(),
                "kind": "work-disk",
                "label": "Work",
                "read_only": false,
                "attach_at_start": true
            }]
        }))
        .unwrap();

        // 1. Settle check polls past `not-mounted` Work Disk until `mounted` appears.
        let not_mounted = serde_json::json!({
            "ok": true,
            "driver_open": true,
            "volumes": [{
                "path": work_path.to_string_lossy(),
                "installed": true,
                "mount_state": "not-mounted",
                "host_window": false
            }]
        })
        .to_string();
        let mounted = serde_json::json!({
            "ok": true,
            "driver_open": true,
            "volumes": [{
                "path": work_path.to_string_lossy(),
                "installed": true,
                "mount_state": "mounted",
                "host_window": false
            }]
        })
        .to_string();
        let mut rpc = MockVolumeControlRpc {
            stats_seq: vec!["ready=true".into(), "ready=true".into()].into(),
            listings_seq: vec![not_mounted.clone(), mounted.clone()].into(),
            attach_reply: r#"{"ok":true,"outcome":"ok","drive":8}"#.into(),
            detach_reply: r#"{"ok":false,"outcome":"refused-busy","os_err":-47,"error":"File in use on SheepStation."}"#.into(),
            attached_calls: vec![],
            detached_calls: vec![],
        };
        verify_work_mount_settled_for_transient_disk_with(
            &vm_dir,
            &profile,
            &disc_path,
            &mut rpc,
            2,
            std::time::Duration::ZERO,
        )
        .unwrap();
        let attached = attach_transient_sheepstation_disc_impl(&disc_path, &mut rpc).unwrap();
        assert_eq!(attached, disc_path.to_string_lossy());
        assert_eq!(rpc.attached_calls, vec![(attached.clone(), true)]);

        // 2. Detach refuses on fBsyErr (-47 / refused-busy) without force-ejecting.
        let busy_err = detach_transient_disk_with_rpc(&mut rpc, &attached).unwrap_err();
        assert!(busy_err.contains("File in use"));
        assert_eq!(rpc.detached_calls.len(), 1);

        // 3. Confirmed ok clears cleanly.
        rpc.detach_reply = r#"{"ok":true,"outcome":"ok"}"#.into();
        detach_transient_disk_with_rpc(&mut rpc, &attached).unwrap();

        // 4. Work Disk still not-mounted at retry limit blocks .Disk attach.
        let mut stuck_rpc = MockVolumeControlRpc {
            stats_seq: vec!["ready=true".into()].into(),
            listings_seq: vec![not_mounted].into(),
            attach_reply: r#"{"ok":true,"outcome":"ok"}"#.into(),
            detach_reply: r#"{"ok":true,"outcome":"ok"}"#.into(),
            attached_calls: vec![],
            detached_calls: vec![],
        };
        assert!(verify_work_mount_settled_for_transient_disk_with(
            &vm_dir,
            &profile,
            &disc_path,
            &mut stuck_rpc,
            1,
            std::time::Duration::ZERO,
        )
        .unwrap_err()
        .contains("Work Disk"));

        // 5. Already present in VOLUME_LIST refuses NS_VOL_ALREADY immediately.
        let already_listed = serde_json::json!({
            "ok": true,
            "driver_open": true,
            "volumes": [{
                "path": disc_path.to_string_lossy(),
                "installed": true,
                "mount_state": "mounted",
                "host_window": false
            }]
        })
        .to_string();
        let mut dup_rpc = MockVolumeControlRpc {
            stats_seq: vec!["ready=true".into()].into(),
            listings_seq: vec![already_listed].into(),
            attach_reply: r#"{"ok":false,"outcome":"already"}"#.into(),
            detach_reply: r#"{"ok":true,"outcome":"ok"}"#.into(),
            attached_calls: vec![],
            detached_calls: vec![],
        };
        assert!(verify_work_mount_settled_for_transient_disk_with(
            &vm_dir,
            &profile,
            &disc_path,
            &mut dup_rpc,
            1,
            std::time::Duration::ZERO,
        )
        .unwrap_err()
        .contains("NS_VOL_ALREADY"));
    }
}
