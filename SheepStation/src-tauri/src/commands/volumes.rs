#![allow(unused_imports, dead_code)]
use crate::boot_admission::LaunchQueueState;
use crate::commands::{lifecycle::*, menus::*, optical::*, rpc::*, snapshots::*, staging::*};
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
    newclassic_snapshot, nvram_cli, nvram_ownership, nvram_reset, prefs, printer,
    ram_policy, rpc_client, sheepvm_import, shutdown_watch, snapshots, software_update,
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

/// One writable volume as the UI sees it: the manifest's record joined to what the
/// running emulator reports about it. Facts only -- how a row reads, and what the host
/// may currently do with the disk, is derived in `src/shared/writable-volumes.ts`, which
/// can be unit tested without a VM.
#[derive(Debug, Clone, serde::Serialize)]
#[serde(rename_all = "camelCase")]
pub(crate) struct WritableVolumeView {
    pub(crate) path: String,
    pub(crate) kind: String,
    pub(crate) label: String,
    pub(crate) read_only: bool,
    pub(crate) attach_at_start: bool,
    pub(crate) handed_over: bool,
    pub(crate) handover_dir: Option<String>,
    pub(crate) retained_handover_dir: Option<String>,
    pub(crate) bytes: u64,
    /// True once the emulator has a drive for this image.
    pub(crate) present: bool,
    /// "mounted" / "not-mounted" / "cannot-measure", or "unknown" when the Mac is not
    /// running and nothing was measured at all. ATTACHING IS NOT MOUNTING: this is the
    /// guest's own answer, never an inference from a successful attach.
    pub(crate) mount_state: String,
    pub(crate) host_window: bool,
    pub(crate) drive: i32,
    pub(crate) volume_name: String,
    pub(crate) session_only: bool,
}

#[derive(Debug, Clone, serde::Serialize)]
#[serde(rename_all = "camelCase")]
pub struct WritableVolumesStatus {
    pub(crate) supported: bool,
    /// Why not, when `supported` is false. A sentence, ready to show.
    pub(crate) reason: Option<String>,
    pub(crate) running: bool,
    /// The emulator answered `VOLUME_LIST`. False means the Mac is not running, or its
    /// `.Disk` driver is not open yet -- not that anything failed.
    pub(crate) measured: bool,
    pub(crate) driver_open: bool,
    /// The unit the driver installed at. Reported for the Inspector only: measured -96
    /// on one profile and -95 on another, so NOTHING may key off it.
    pub(crate) refnum: i32,
    pub(crate) window_refusals: u64,
    /// This Mac was launched with its `.Disk` driver armed.
    ///
    /// A Mac that was already running when its first writable volume was created cannot
    /// take one: the driver is installed from the launch environment, so nothing can be
    /// attached until it is shut down and started again. Without this the pane would show a disk that simply
    /// never arrives, with no reason given anywhere.
    pub(crate) armed_at_launch: bool,
    pub(crate) has_work_disk: bool,
    /// The sizes the Work Disk prompt offers, so the UI and the validator that will
    /// refuse the answer cannot disagree about them.
    pub(crate) work_disk_default_mb: u64,
    pub(crate) work_disk_min_mb: u64,
    pub(crate) work_disk_max_mb: u64,
    pub(crate) volumes: Vec<WritableVolumeView>,
}

/// Ask the running emulator for its volume list, or `None` when the Mac is not running.
///
/// `VOLUME_LIST` does not enter the guest, so it still answers while the guest is busy.
pub(crate) fn live_volume_listing(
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
pub(crate) fn volume_verb(
    state: &AppState,
    id: &str,
    method: i32,
    path: &str,
    read_only: Option<bool>,
) -> Result<Option<volumes::VolumeStatus>, String> {
    let reply = with_checked_rpc(state, id, |rv| {
        if method == rpc_client::METHOD_VOLUME_ATTACH && rv.os93_companion.is_some() {
            return Err("Finish 9.3 setup before attaching another disk.".into());
        }
        Ok(())
    }, |client| {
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

/// Whether a launch environment installs the guest's `.Disk` driver.
fn disk_driver_armed(vars: &std::collections::HashMap<String, String>) -> bool {
    // Either signal arms the driver: an image to present, or the explicit
    // opt-in used when every volume was handed over at launch.
    vars.contains_key("NS_M18_DISK_CLASSIC_IMAGE")
        || vars
            .get("NS_M18_DISK_CLASSIC")
            .is_some_and(|value| value != "0")
}

/// Replace the engine's "wait for the desktop" advice when waiting cannot help.
///
/// The engine reports `driver-not-installed` both before the desktop and for a Mac launched
/// without the driver, typically the first start after installing Mac OS. A guest Restart
/// keeps the same process and environment, so only Shut Down then Start Up installs it.
/// An unknown launch environment (`None`) keeps the engine's sentence. `session_reason` is
/// set when no start of this Mac would help, and then replaces that advice.
pub(crate) fn explain_unarmed_driver(
    mut result: volumes::VolumeActionResult,
    launch_env: Option<&std::collections::HashMap<String, String>>,
    session_reason: Option<String>,
) -> volumes::VolumeActionResult {
    if result.outcome == volumes::OUTCOME_DRIVER_NOT_INSTALLED
        && launch_env.is_some_and(|vars| !disk_driver_armed(vars))
    {
        result.message = session_reason.unwrap_or_else(|| {
            "This Mac was started without support for extra disks. Shut it down, then start it up again to use this disk. Restart is not enough.".to_string()
        });
    }
    result
}

pub(crate) fn get_writable_volumes_for_state(
    id: &str,
    state: &AppState,
) -> Result<WritableVolumesStatus, String> {
    let profile = vm::get_profile(id)?;
    let reason = vm::writable_volumes_session_reason(&profile);
    let (running, armed_at_launch) = {
        let running = state.running.lock().map_err(|e| e.to_string())?;
        match running.get(id) {
            Some(vm) => (
                true,
                vm.env_vars.as_ref().is_some_and(disk_driver_armed),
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
                attach_recorded_volume(state, id, record)
                    .map(|_| ())
                    .map_err(|error| {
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
                        if entry.signals.last().map(|s| s.payload.as_str())
                            != Some(warning.as_str())
                        {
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
pub async fn get_writable_volumes(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<WritableVolumesStatus, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "Writable volumes query", move |s| {
            get_writable_volumes_for_state(&id, s)
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn vm_volume_op_mutex(id: &str) -> std::sync::Arc<Mutex<()>> {
    use std::sync::OnceLock;
    static OPS: OnceLock<Mutex<HashMap<std::path::PathBuf, Arc<Mutex<()>>>>> = OnceLock::new();
    let map = OPS.get_or_init(|| Mutex::new(HashMap::new()));
    let key = vm::vm_dir_for(id);
    let mut guard = map.lock().unwrap_or_else(|e| e.into_inner());
    Arc::clone(guard.entry(key).or_insert_with(|| Arc::new(Mutex::new(()))))
}

/// Borrow the running Mac's `.storage.lock` lease while supervised in-process, or lock it cleanly when stopped.
pub(crate) fn with_vm_storage_lease<T>(
    state: &AppState,
    id: &str,
    f: impl FnOnce(&vm::StorageLock) -> Result<T, String>,
) -> Result<T, String> {
    vm::require_plain_vm_id(id)?;
    let op_mutex = vm_volume_op_mutex(id);
    let _op_guard = op_mutex.lock().unwrap_or_else(|e| e.into_inner());
    let running_lease = {
        let running = state.running.lock().map_err(|e| e.to_string())?;
        // Refuse before creating a Work Disk or persisting attach_at_start.
        // The installer keeps its drive topology through the guest Restart.
        if running.get(id).is_some_and(|vm| vm.os93_companion.is_some()) {
            return Err("Finish 9.3 setup before changing Work Disks.".into());
        }
        running.get(id).map(|vm| vm._storage_lock.clone())
    };
    let lease = match running_lease {
        Some(lease) => lease,
        None => vm::lock_storage(id)?,
    };
    f(&lease)
}

#[tauri::command]
pub async fn create_work_disk(
    id: String,
    name: String,
    size_mb: u64,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<volumes::VolumeActionResult, crate::error::CommandError> {
    let result: Result<_, String> = async move {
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
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn resolve_writable_volume_path(
    id: String,
    source_path: String,
    label: String,
) -> Result<String, crate::error::CommandError> {
    let result: Result<_, String> =
        (|| vm::resolve_writable_volume_destination(&id, &source_path, &label))();
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn attach_copied_writable_image(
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
pub async fn attach_library_volume(
    id: String,
    source_path: String,
    label: String,
    read_only: bool,
    session_only: Option<bool>,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<volumes::VolumeActionResult, crate::error::CommandError> {
    let result: Result<_, String> = async move {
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
    .await;
    result.map_err(crate::error::CommandError::from)
}

/// Mount a staged Classic Software HFS+ image as a read-only, session-only `#1012` `.Disk`
/// volume so it coexists directly beside SheepStation Guest Tools in the optical drive.
/// Runs off the Tauri/AppKit main thread (`spawn_blocking`) because volume detach/attach
/// RPCs can block up to `VOLUME_RPC_TIMEOUT` on the guest Process Manager idle seam.
pub(crate) fn attach_classic_software_volume_impl(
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
pub async fn attach_classic_software_volume(
    id: String,
    source_path: String,
    label: String,
    app: tauri::AppHandle,
) -> Result<volumes::VolumeActionResult, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        tauri::async_runtime::spawn_blocking(move || {
            let state = app.state::<AppState>();
            attach_classic_software_volume_impl(&state, &id, &source_path, &label)
        })
        .await
        .map_err(|e| format!("could not attach Classic Software volume: {e}"))?
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn attach_local_writable_volume_for_state(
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
pub async fn attach_local_writable_volume(
    id: String,
    source_path: String,
    label: String,
    read_only: bool,
    session_only: bool,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<volumes::VolumeActionResult, crate::error::CommandError> {
    let result: Result<_, String> = async move {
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
    .await;
    result.map_err(crate::error::CommandError::from)
}

/// Present an already-recorded volume to the guest.
///
/// ATTACH DOES NOT MEAN MOUNTED. The reply comes back as soon as the drive exists and
/// the `diskEvt` is posted; the File Manager mounts on its own schedule, and the UI
/// learns that it did by polling `get_writable_volumes` for `mountState`.
pub(crate) fn attach_recorded_volume(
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
        Some(status) => {
            let session_reason = vm::get_profile(id)
                .ok()
                .and_then(|profile| vm::writable_volumes_session_reason(&profile));
            let running = state.running.lock().map_err(|e| e.to_string())?;
            let launch_env = running.get(id).and_then(|vm| vm.env_vars.as_ref());
            Ok(explain_unarmed_driver(status.into(), launch_env, session_reason))
        }
        None => Ok(volumes::VolumeActionResult::offline(&record.path)),
    }
}

pub(crate) fn prepare_explicit_volume_attach(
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

pub(crate) fn attach_writable_volume_for_state(
    id: &str,
    path: &str,
    state: &AppState,
) -> Result<volumes::VolumeActionResult, String> {
    with_vm_storage_lease(state, id, |_| {
        let profile = vm::get_profile(id)?;
        if profile.disposable {
            return Err("A disposable Spare Mac cannot attach or share host volumes.".into());
        }
        let record = vm::find_writable_volume(&profile, path)?;
        let vm_dir = vm::vm_dir_for(id);
        let mut record = prepare_explicit_volume_attach(
            id,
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
            vm::replace_writable_volume(id, &record)?;
        }
        attach_recorded_volume(state, id, &record)
    })
}

#[tauri::command]
pub async fn attach_writable_volume(
    id: String,
    path: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<volumes::VolumeActionResult, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "Attach writable volume", move |s| {
            attach_writable_volume_for_state(&id, &path, s)
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn detach_writable_volume_for_state(
    id: &str,
    path: &str,
    state: &AppState,
) -> Result<volumes::VolumeActionResult, String> {
    let profile = vm::get_profile(id)?;
    if profile.disposable {
        return Err("A disposable Spare Mac cannot share volumes with the host computer.".into());
    }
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

pub(crate) fn detach_writable_volume_leased_for_state(
    id: &str,
    path: &str,
    state: &AppState,
) -> Result<volumes::VolumeActionResult, String> {
    with_vm_storage_lease(state, id, |_| detach_writable_volume_for_state(id, path, state))
}

#[tauri::command]
pub async fn detach_writable_volume(
    id: String,
    path: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<volumes::VolumeActionResult, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "Detach writable volume", move |s| {
            detach_writable_volume_leased_for_state(&id, &path, s)
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn forget_writable_volume(
    id: String,
    path: String,
    delete_image: bool,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<volumes::VolumeActionResult, crate::error::CommandError> {
    let result: Result<_, String> = async move {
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
    }.await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn discard_retained_handover(
    id: String,
    path: String,
) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = (|| vm::discard_retained_handover(&id, &path).map(|_| ()))();
    result.map_err(crate::error::CommandError::from)
}

/// One host write at a time per Mac.
///
/// Two native mounts against one HFS+ volume would interleave catalog and bitmap updates
/// with nothing serialising them, which is the same class of damage the coherence window
/// exists to prevent -- just between two host writers instead of host and guest.
pub(crate) fn with_volume_host_access_lease<T>(
    state: &AppState,
    id: &str,
    f: impl FnOnce() -> Result<T, String>,
) -> Result<T, String> {
    with_vm_storage_lease(state, id, |_| f()).map_err(|err| {
        if VolumeOpError::classify(err.clone()).is_storage_transition_active() {
            "Another operation is already using this Mac's disks. Wait for it to finish and try again."
                .to_string()
        } else {
            err
        }
    })
}

pub(crate) fn quarantine_volume(id: &str, path: &str) -> Result<(), String> {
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
pub(crate) enum NativeVolumeFlow {
    QuickDrop,
    HandOver,
    PutBackDelete,
    PutBackCopy,
}

pub(crate) fn run_native_volume_command_phase<T>(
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
            .filter(|error| VolumeOpError::classify(error.as_str()).is_ownership_uncertain())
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
pub(crate) fn with_host_write_window<T>(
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
pub(crate) fn ensure_drop_allowed(record: &vm::WritableVolume) -> Result<(), String> {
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
pub async fn drop_files_on_volume(
    id: String,
    path: String,
    files: Vec<String>,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<volumes::VolumeActionResult, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "Drop files on volume", move |s| {
            drop_files_on_volume_for_state(&id, &path, &files, s)
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

/// `suspended_disk_refusal` as a volume action's answer. A running Mac can still have an old
/// suspended session on file (it was started from another snapshot); that must not block its disks.
pub(crate) fn suspended_refusal(
    state: &AppState,
    id: &str,
    path: &str,
) -> Result<Option<volumes::VolumeActionResult>, String> {
    if state.running.lock().map_err(|e| e.to_string())?.contains_key(id) {
        return Ok(None);
    }
    let refusal = suspended_disk_refusal(id, std::path::Path::new(path))?;
    Ok(refusal.map(|message| volumes::VolumeActionResult {
        ok: false,
        // Not a failure: the message says what to do, like any other "in use" answer.
        busy: true,
        outcome: volumes::OUTCOME_REFUSED_BUSY.to_string(),
        path: path.to_string(),
        message,
        ..Default::default()
    }))
}

pub(crate) fn drop_files_on_volume_for_state(
    id: &str,
    path: &str,
    files: &[String],
    state: &AppState,
) -> Result<volumes::VolumeActionResult, String> {
    let profile = vm::get_profile(id)?;
    if profile.disposable {
        return Err("A disposable Spare Mac cannot receive files from the host computer.".into());
    }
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
        if let Some(refusal) = suspended_refusal(state, id, path)? {
            return Ok(refusal);
        }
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
                    "'{}' is a folder. Drop the files inside it, or use \u{201c}Open on This Computer\u{201d} to work with the whole disk.",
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
pub fn preview_drop_name_changes(
    files: Vec<String>,
) -> Result<Vec<volumes::NameChange>, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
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
    })();
    result.map_err(crate::error::CommandError::from)
}

/// What a put-back would have to rename before the Mac would take the folder.
///
/// Read-only. It does not touch the volume, the coherence window or the disk image, so a
/// user who cancels the offer is left exactly where they were, with the disk still open
/// on this computer and every file still under the name they gave it.
#[tauri::command]
pub fn preview_put_back_name_changes(
    id: String,
    path: String,
) -> Result<Vec<volumes::NameChange>, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        let profile = vm::get_profile(&id)?;
        let record = vm::find_writable_volume(&profile, &path)?;
        let folder = match record.handover_dir.as_deref() {
            Some(folder) => std::path::PathBuf::from(folder),
            // Not an error: nothing is handed over, so nothing needs renaming.
            None => return Ok(Vec::new()),
        };
        volumes::plan_hfsplus_name_changes(&folder)
    })();
    result.map_err(crate::error::CommandError::from)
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
pub async fn apply_put_back_name_changes(
    id: String,
    path: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<Vec<volumes::NameChange>, crate::error::CommandError> {
    let result: Result<_, String> = async move {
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
    .await;
    result.map_err(crate::error::CommandError::from)
}

/// Hand the disk to this computer: take it off the Mac and open its contents in a
/// host folder.
///
/// While handed over the volume is NOT on the Mac. That is honest to the mechanism
/// rather than a limitation worked around: the coherence window is exactly "the guest
/// does not have this volume", and holding it open for as long as the user is editing
/// is the same thing a physical disk does when you carry it to the other machine.
pub(crate) fn ensure_volume_handover_allowed(record: &vm::WritableVolume) -> Result<(), String> {
    if record.session_only {
        return Err(
            "This disk is attached for this session only and cannot be opened on this computer."
                .to_string(),
        );
    }
    Ok(())
}

#[tauri::command]
pub async fn hand_over_volume(
    id: String,
    path: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<volumes::VolumeActionResult, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "Hand over volume", move |s| {
            hand_over_volume_for_state(&id, &path, s)
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn hand_over_volume_for_state(
    id: &str,
    path: &str,
    state: &AppState,
) -> Result<volumes::VolumeActionResult, String> {
    let profile = vm::get_profile(id)?;
    if profile.disposable {
        return Err("A disposable Spare Mac cannot share volumes with the host computer.".into());
    }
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
        if let Some(refusal) = suspended_refusal(state, id, path)? {
            return Ok(refusal);
        }
        let folder = vm::vm_dir_for(id)
            .join("handover")
            .join(vm::handover_folder_name(&record));
        let _ = std::fs::remove_dir_all(&folder);
        std::fs::create_dir_all(&folder)
            .map_err(|e| format!("Could not make a folder for this disk: {}", e))?;

        // The window OPENS here and stays open until the disk is put back.
        let opened = volume_verb(state, id, rpc_client::METHOD_VOLUME_WINDOW_OPEN, path, None)?;
        if let Some(status) = opened.as_ref() {
            if !status.ok {
                let _ = std::fs::remove_dir_all(&folder);
                return Ok(status.clone().into());
            }
        }
        let (exported, detached) = {
            let _build_lock = volumes::NativeBuildLock::acquire()?;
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
            (exported, detached)
        };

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
                if VolumeOpError::classify(error.as_str()).is_ownership_uncertain() {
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
        persist_handover_record(id, &record, &folder, || {
            match volume_verb(
                state,
                id,
                rpc_client::METHOD_VOLUME_WINDOW_CLOSE,
                path,
                None,
            )? {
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
pub(crate) fn persist_handover_record(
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
pub async fn put_volume_back(
    id: String,
    path: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<volumes::VolumeActionResult, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "Put volume back", move |s| {
            put_volume_back_for_state(&id, &path, s)
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn put_volume_back_for_state(
    id: &str,
    path: &str,
    state: &AppState,
) -> Result<volumes::VolumeActionResult, String> {
    let profile = vm::get_profile(id)?;
    if profile.disposable {
        return Err("A disposable Spare Mac cannot share volumes with the host computer.".into());
    }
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
        let (removed, detached) = {
            let _build_lock = volumes::NativeBuildLock::acquire()?;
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
            (removed, detached)
        };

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
            // No counts: they include folders and files the Finder hides, so they never match what
            // the user sees.
            result.message = format!("'{}' is back on the Mac.", record.label);
        }
        result.volume_name = record.label.clone();
        result.files = written;
        Ok(result)
    })
}

pub(crate) fn recover_refused_put_back<Close, Persist>(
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
        if !error.is_visible() {
            *record = prior;
        }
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
pub(crate) fn verify_retained_baseline(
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
pub async fn retry_retained_put_back(
    id: String,
    path: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<volumes::VolumeActionResult, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "Retry retained volume changes", move |s| {
            retry_retained_put_back_for_state(&id, &path, s)
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

/// Ensures a freshly opened coherence window is closed on any ordinary failure path,
/// while remaining disarmable on explicit close or when host ownership becomes uncertain
/// (quarantined) and closing would expose the image to dual writers.
pub(crate) struct CoherenceWindowCloseGuard<F: FnOnce()> {
    close: Option<F>,
}

impl<F: FnOnce()> CoherenceWindowCloseGuard<F> {
    pub(crate) fn arm(close: F) -> Self {
        Self { close: Some(close) }
    }

    pub(crate) fn disarm(&mut self) {
        self.close = None;
    }
}

impl<F: FnOnce()> Drop for CoherenceWindowCloseGuard<F> {
    fn drop(&mut self) {
        if let Some(close) = self.close.take() {
            close();
        }
    }
}

pub(crate) fn retry_retained_put_back_for_state(
    id: &str,
    path: &str,
    state: &AppState,
) -> Result<volumes::VolumeActionResult, String> {
    let profile = vm::get_profile(id)?;
    if profile.disposable {
        return Err("A disposable Spare Mac cannot share volumes with the host computer.".into());
    }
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

        if let Some(status) =
            volume_verb(state, id, rpc_client::METHOD_VOLUME_WINDOW_OPEN, path, None)?
        {
            if !status.ok {
                return Ok(status.into());
            }
        }

        // Because `retained_handover_dir` is an artifact rather than an ownership claim,
        // every ordinary error after WINDOW_OPEN must close the window back to the guest.
        // Only an explicit close or ownership uncertainty (quarantine) disarms this guard.
        let mut window_guard = CoherenceWindowCloseGuard::arm(|| {
            let _ = volume_verb(
                state,
                id,
                rpc_client::METHOD_VOLUME_WINDOW_CLOSE,
                path,
                None,
            );
        });

        let baseline_check = verify_retained_baseline(&record, std::path::Path::new(path));
        if let Err(error) = baseline_check {
            window_guard.disarm();
            let closed = volume_verb(
                state,
                id,
                rpc_client::METHOD_VOLUME_WINDOW_CLOSE,
                path,
                None,
            );
            return match closed {
                Ok(_) => Err(error),
                Err(close_error) => Err(format!(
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
        let (removed, detached) = {
            let _build_lock = volumes::NativeBuildLock::acquire()?;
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
            (removed, detached)
        };
        let mut delete_quarantined = false;
        let delete_outcome = run_native_volume_command_phase(
            NativeVolumeFlow::PutBackDelete,
            id,
            path,
            removed,
            detached,
            |qid, qpath| {
                delete_quarantined = true;
                quarantine_volume(qid, qpath)
            },
            || Ok(()),
        );
        if delete_quarantined {
            window_guard.disarm();
        }
        delete_outcome?;

        let applied = (|| -> Result<Vec<String>, String> {
            if let Some(staging) = staging.as_ref() {
                volumes::install_tree_onto_volume(staging.path(), std::path::Path::new(path))?;
            }
            Ok(plan.copy_files)
        })();
        let closed_status = std::cell::RefCell::new(None);
        let mut copy_quarantined = false;
        let mut copy_closed = false;
        let copy_outcome = run_native_volume_command_phase(
            NativeVolumeFlow::PutBackCopy,
            id,
            path,
            applied,
            Ok(()),
            |qid, qpath| {
                copy_quarantined = true;
                quarantine_volume(qid, qpath)
            },
            || {
                copy_closed = true;
                *closed_status.borrow_mut() = volume_verb(
                    state,
                    id,
                    rpc_client::METHOD_VOLUME_WINDOW_CLOSE,
                    path,
                    None,
                )?;
                Ok(())
            },
        );
        if copy_quarantined || copy_closed {
            window_guard.disarm();
        }
        let written = copy_outcome?;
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

const FORBIDDEN_REVEAL_BUNDLE_EXTENSIONS: &[&str] = &[
    ".app",
    ".bundle",
    ".pkg",
    ".action",
    ".workflow",
    ".scptd",
];

fn has_forbidden_reveal_bundle_component(path: &Path) -> bool {
    path.components().any(|component| {
        let std::path::Component::Normal(os) = component else {
            return false;
        };
        let lower = os.to_string_lossy().to_ascii_lowercase();
        FORBIDDEN_REVEAL_BUNDLE_EXTENSIONS
            .iter()
            .any(|ext| lower.ends_with(ext))
    })
}

pub(crate) fn validate_revealable_volume_folder(
    folder: &str,
    allowed_folders: &[String],
    library_root: &Path,
) -> Result<std::path::PathBuf, String> {
    if folder.is_empty() || folder.contains('\0') {
        return Err("That folder is no longer there.".to_string());
    }
    // Strip trailing slashes before lstat so a symlink with a trailing '/' cannot be followed.
    let trimmed = folder.trim_end_matches('/');
    if trimmed.is_empty() || trimmed.split('/').any(|s| s == ".") {
        return Err("That folder cannot be revealed.".to_string());
    }
    let path = Path::new(trimmed);
    if !path.is_absolute()
        || path
            .components()
            .any(|c| matches!(c, std::path::Component::ParentDir))
    {
        return Err("That folder cannot be revealed.".to_string());
    }
    if has_forbidden_reveal_bundle_component(path) {
        return Err("Executable or package bundles cannot be revealed here.".to_string());
    }

    let meta = std::fs::symlink_metadata(path)
        .map_err(|_| "That folder is no longer there.".to_string())?;
    if meta.file_type().is_symlink() || !meta.is_dir() {
        return Err("That folder cannot be revealed.".to_string());
    }

    let canonical_library_root = std::fs::canonicalize(library_root)
        .map_err(|_| "That folder is no longer there.".to_string())?;

    // Require exact <library_root>/<vm_dir>/handover/<child> structure with no symlink
    // components anywhere in the three library-relative directories.
    let handover_parent = path
        .parent()
        .ok_or_else(|| "That folder cannot be revealed.".to_string())?;
    if handover_parent.file_name().and_then(|n| n.to_str()) != Some("handover") {
        return Err("Only an active or saved volume folder can be revealed.".to_string());
    }
    let handover_meta = std::fs::symlink_metadata(handover_parent)
        .map_err(|_| "That folder cannot be revealed.".to_string())?;
    if handover_meta.file_type().is_symlink() || !handover_meta.is_dir() {
        return Err("That folder cannot be revealed.".to_string());
    }

    let vm_parent = handover_parent
        .parent()
        .ok_or_else(|| "That folder cannot be revealed.".to_string())?;
    let vm_id_name = vm_parent
        .file_name()
        .and_then(|n| n.to_str())
        .ok_or_else(|| "That folder cannot be revealed.".to_string())?;
    vm::require_plain_vm_id(vm_id_name)?;
    let vm_meta = std::fs::symlink_metadata(vm_parent)
        .map_err(|_| "That folder cannot be revealed.".to_string())?;
    if vm_meta.file_type().is_symlink() || !vm_meta.is_dir() {
        return Err("That folder cannot be revealed.".to_string());
    }

    let lib_parent = vm_parent
        .parent()
        .ok_or_else(|| "That folder cannot be revealed.".to_string())?;
    let canonical_lib_parent = std::fs::canonicalize(lib_parent)
        .map_err(|_| "That folder cannot be revealed.".to_string())?;
    if canonical_lib_parent != canonical_library_root {
        return Err("Only an active or saved volume folder can be revealed.".to_string());
    }

    let canonical = std::fs::canonicalize(path)
        .map_err(|_| "That folder is no longer there.".to_string())?;
    if has_forbidden_reveal_bundle_component(&canonical) {
        return Err("Executable or package bundles cannot be revealed here.".to_string());
    }
    let rel = canonical
        .strip_prefix(&canonical_library_root)
        .map_err(|_| "Only an active or saved volume folder can be revealed.".to_string())?;
    let rel_parts: Vec<&std::ffi::OsStr> = rel
        .components()
        .filter_map(|c| match c {
            std::path::Component::Normal(s) => Some(s),
            _ => None,
        })
        .collect();
    if rel_parts.len() != 3 || rel_parts[1] != std::ffi::OsStr::new("handover") {
        return Err("Only an active or saved volume folder can be revealed.".to_string());
    }
    let mut walk = canonical_library_root.clone();
    for part in &rel_parts {
        walk.push(part);
        let step_meta = std::fs::symlink_metadata(&walk)
            .map_err(|_| "That folder cannot be revealed.".to_string())?;
        if step_meta.file_type().is_symlink() || !step_meta.is_dir() {
            return Err("That folder cannot be revealed.".to_string());
        }
    }

    let registered = allowed_folders.iter().any(|allowed| {
        if allowed.is_empty() || allowed.contains('\0') {
            return false;
        }
        let allowed_path = Path::new(allowed.trim_end_matches('/'));
        if !allowed_path.is_absolute()
            || allowed_path
                .components()
                .any(|c| matches!(c, std::path::Component::ParentDir))
        {
            return false;
        }
        std::fs::canonicalize(allowed_path).ok().as_ref() == Some(&canonical)
    });
    if !registered {
        return Err("Only an active or saved volume folder can be revealed.".to_string());
    }

    Ok(canonical)
}

#[tauri::command]
pub fn reveal_volume_folder(folder: String) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        let allowed_folders: Vec<String> = vm::list_profiles()
            .into_iter()
            .flat_map(|profile| profile.writable_volumes)
            .flat_map(|vol| {
                vol.handover_dir
                    .into_iter()
                    .chain(vol.retained_handover_dir.into_iter())
            })
            .collect();
        let canonical =
            validate_revealable_volume_folder(&folder, &allowed_folders, &vm::vm_library_dir())?;
        #[cfg(target_os = "macos")]
        {
            let status = std::process::Command::new("/usr/bin/open")
                .args(["-a", "Finder", "--"])
                .arg(&canonical)
                .status()
                .map_err(|e| format!("Could not open the folder: {}", e))?;
            if !status.success() {
                return Err(format!("Could not open the folder (Finder exited with {status})."));
            }
            Ok(())
        }
        #[cfg(not(target_os = "macos"))]
        {
            let _ = canonical;
            Err("Opening a folder is currently supported on macOS only.".to_string())
        }
    })();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn get_vm_prefs(id: String) -> Result<Vec<prefs::PrefEntry>, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        vm::require_plain_vm_id(&id)?;
        let vm_dir = vm::vm_dir_for(&id);
        let prefs_path = vm_dir.join("prefs");
        let pf = prefs::load_prefs(&prefs_path)?;
        Ok(pf.entries)
    })();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn get_vde_host_status(
    id: String,
    displayed: String,
) -> Result<Option<vde_setup::HostStatus>, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        vm::require_plain_vm_id(&id)?;
        let pf = prefs::load_prefs(&vm::vm_dir_for(&id).join("prefs"))?;
        Ok(vde_setup::checked_host_status(
            &pf.get_all("ether"),
            &displayed,
        ))
    })();
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn add_vm_disk_for_state(
    id: &str,
    path: &str,
    is_cdrom: bool,
    state: &AppState,
) -> Result<(), String> {
    vm::require_plain_vm_id(id)?;
    let _running = state.ensure_vm_idle(
        id,
        "Shut down this Mac before attaching disks or CDs.",
        "Wait for startup to finish before attaching disks or CDs.",
    )?;
    let _storage = vm::lock_storage(id)?;
    let current = vm::get_profile(id)?;
    if current.disposable {
        return Err("A disposable Spare Mac cannot attach external disks.".into());
    }
    if current.machine_target == "newworld" {
        return Err(
            "NewWorld storage is managed as one immutable boot-media source. Use Replace Media."
                .to_string(),
        );
    }
    let vm_dir = vm::vm_dir_for(id);
    let prefs_path = vm_dir.join("prefs");
    let mut pf = prefs::load_prefs(&prefs_path)?;
    vm::require_reference_not_foreign(id, std::path::Path::new(path))?;
    let key = if is_cdrom { "cdrom" } else { "disk" };
    pf.add(key, path);
    prefs::save_prefs(&prefs_path, &pf)?;
    vm::sync_profile_from_prefs(id)
}

#[tauri::command]
pub fn add_vm_disk(
    id: String,
    path: String,
    is_cdrom: bool,
    state: State<AppState>,
) -> Result<(), crate::error::CommandError> {
    add_vm_disk_for_state(&id, &path, is_cdrom, &state).map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn resize_disk(
    id: String,
    path: String,
    size_gb: f64,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = async move {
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
    .await;
    result.map_err(crate::error::CommandError::from)
}

/// Current size of a disk image, so the resize prompt can state what it is growing from.
#[tauri::command]
pub fn disk_size_gb(path: String) -> Result<f64, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        let bytes = std::fs::metadata(&path)
            .map_err(|e| format!("Could not read {}: {}", path, e))?
            .len();
        Ok(bytes as f64 / (1024.0 * 1024.0 * 1024.0))
    })();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn remove_vm_disk(
    id: String,
    index: usize,
    state: State<AppState>,
) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        vm::require_plain_vm_id(&id)?;
        let _running = state.ensure_vm_idle(
            &id,
            "Shut down this Mac before removing a disk.",
            "Wait for startup to finish before removing a disk.",
        )?;
        let _storage = vm::lock_storage(&id)?;
        let current = vm::get_profile(&id)?;
        if current.disposable {
            return Err("A disposable Spare Mac cannot attach external disks.".into());
        }
        if current.machine_target == "newworld" {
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
    })();
    result.map_err(crate::error::CommandError::from)
}

/// A user-confirmed reset or retry. The running-map reservation closes the
/// check/launch race; the reset owner independently takes the actual bundle lease.
#[tauri::command]
pub fn reset_native_nvram(
    id: String,
    state: State<AppState>,
) -> Result<nvram_reset::ResetResult, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        let _running = state.ensure_vm_idle(
            &id,
            "Shut down this Mac before resetting PRAM.",
            "Wait for startup to finish before resetting PRAM.",
        )?;
        reset_stopped_native_nvram(&id)
    })();
    result.map_err(crate::error::CommandError::from)
}
pub(crate) fn format_interrupted_nvram_reset_error(detail: &str) -> String {
    format!(
        "A PRAM reset was interrupted. This Mac's previous settings are preserved. \
        Retry Reset PRAM... in this Mac's Mac Settings -> PRAM to resume it. \
        If it still cannot finish, keep this Mac's files for inspection.\n\nDetails: {detail}"
    )
}

pub(crate) fn reset_stopped_native_nvram(id: &str) -> Result<nvram_reset::ResetResult, String> {
    // Validate the exact library profile before constructing a bundle path.
    vm::get_profile(id)?;
    let outcome = match nvram_reset::pending_nonce(id)? {
        Some(nonce) => nvram_reset::resume(id, &nonce),
        None => nvram_reset::start(id),
    };
    outcome.map_err(|detail| {
        if nvram_reset::pending_nonce(id).ok().flatten().is_some() {
            format_interrupted_nvram_reset_error(&detail)
        } else {
            detail
        }
    })
}

pub(crate) const EXTFS_MAX_PATH_BYTES: usize = 1024;
pub(crate) const EXTFS_GUEST_CHILD_HEADROOM: usize = 64;
#[derive(serde::Serialize)]
#[serde(rename_all = "camelCase")]
pub struct SharedFolderSetting {
    pub(crate) connected: bool,
    pub(crate) path: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, serde::Serialize)]
#[serde(rename_all = "camelCase")]
pub struct SharedFolderRoot {
    pub path: String,
    pub label: Option<String>,
    pub read_only: bool,
    pub live_mounted: bool,
    pub cnid: Option<u32>,
    pub open_handles: i32,
}

// The engine announces its private inbox at startup, before Finder can confirm
// a fresh installation. Provision an empty session then, but do not expose its
// token or accept any actions until the installed role has been committed.
pub(crate) fn prepare_guest_inbox(profile: &VmProfile, prefs: &prefs::PrefsFile) -> bool {
    profile.is_native_separate_newworld()
        && (profile.is_installed_newworld()
            || (profile.newworld_boot_role.as_deref() == Some(vm::NEWWORLD_BOOT_TARGET_PENDING)
                && profile.system_disk_import.is_none()))
        && native_target::NativeTarget::declared(profile.os_target.as_deref())
            == Ok(native_target::NativeTarget::MacOs922)
        && guest_inbox_shares_disconnected(prefs)
}

pub(crate) fn guest_inbox_shares_disconnected(prefs: &prefs::PrefsFile) -> bool {
    // Additional roots work without a primary folder, including read-only roots.
    // Unknown specifications must not grant access to the private inbox either.
    matches!(prefs.get_all("extfs").as_slice(), ["false"] | ["/dev/null"])
        && prefs.get_all("extfs_root").is_empty()
}

pub(crate) fn parse_extfs_root_spec(spec: &str) -> Option<(Option<String>, String, bool)> {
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

pub(crate) fn format_extfs_root_spec(
    path: &Path,
    label: Option<&str>,
    read_only: bool,
) -> Result<String, String> {
    let path_str = path.to_string_lossy();
    if !path_str.starts_with('/')
        || path_str.contains('\n')
        || path_str.contains('\r')
        || path_str.contains('\0')
    {
        return Err(
            "Shared folder path must be an absolute path without control characters.".into(),
        );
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

pub(crate) fn preflight_shared_folder(path: &Path) -> Result<std::path::PathBuf, String> {
    preflight_shared_folder_with_mode(path, false)
}

pub(crate) fn preflight_shared_folder_with_mode(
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

pub(crate) fn set_shared_folder_impl(
    id: &str,
    path: Option<&Path>,
) -> Result<SharedFolderSetting, String> {
    vm::require_plain_vm_id(id)?;
    let _storage = vm::lock_storage(id)?;
    if path.is_some() && vm::get_profile(id).is_ok_and(|p| p.disposable) {
        return Err("Shared folders are disabled on a disposable Spare Mac.".into());
    }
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

pub(crate) fn ensure_shared_folder_change_allowed(running: bool) -> Result<(), String> {
    if running {
        Err("Shut down this Mac before changing its shared folder.".into())
    } else {
        Ok(())
    }
}

// The caller selects an immutable host snapshot. The existing optical path owns
// preflight, RPC and manifest rollback. A stale picker can never target a new run.
#[tauri::command]
pub async fn guest_depot(
    id: String,
    token: String,
    source: Option<String>,
    kind: guest_services::Disc,
    update_source: Option<guest_services::UpdateSource>,
    expected_run_id: Option<u64>,
    app: tauri::AppHandle,
) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = async move {
        tauri::async_runtime::spawn_blocking(move || {
            let state = app.state::<AppState>();
            let (service, run_id, initial_run) = {
                let running = state.running.lock().map_err(|e| e.to_string())?;
                let current = running.get(&id).ok_or("Start this Mac first.")?;
                (
                    current
                        .guest_services
                        .clone()
                        .ok_or("Start this Mac first.")?,
                    current.run_id.clone(),
                    current.run_id.load(Ordering::Acquire),
                )
            };
            let disc = service
                .lock()
                .map_err(|e| e.to_string())?
                .authorize(&token, kind)?;
            let path = disc.to_str().ok_or("Invalid service path")?;
            // Parse the immutable snapshot before reserving this Mac's drive or RPC client.
            let bytes = match (update_source, source.as_deref(), kind) {
                (Some(channel), None, guest_services::Disc::Updates) => Some(channel.read()?),
                (Some(_), _, _) => return Err("Choose one Sheep Updates source.".into()),
                (None, local, _) => local
                    .map(|path| kind.read(Path::new(path)))
                    .transpose()
                    .map_err(|e| e.to_string())?,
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
                            return Err(
                                "Disconnect Shared Folders before inserting a private disc.".into(),
                            );
                        }
                        if profile.runtime_optical_media.is_some()
                            || profile.exchange_disk.is_some()
                        {
                            return Err(
                                "Eject the current disc or disconnect the removable disk first."
                                    .into(),
                            );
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
                        if !current
                            .guest_services
                            .as_ref()
                            .is_some_and(|s| Arc::ptr_eq(s, &service))
                        {
                            return Err("Guest session changed.".to_string());
                        }
                        if let Some(reason) =
                            guest_depot_insert_refusal(inserting, current.unclassic_disk_attached)
                        {
                            return Err(reason.to_string());
                        }
                        if let Some(expected) = expected_run_id {
                            if !first_disc_allowed(
                                &profile,
                                expected,
                                current.run_id.load(Ordering::Acquire),
                            ) {
                                return Err(
                                    "Setup changed. Choose a disc in Guest Services.".into()
                                );
                            }
                        }
                        Ok(current.rom_selection.clone())
                    };
                    check_run()?;
                    service
                        .lock()
                        .map_err(|e| e.to_string())?
                        .authorize(&token, kind)?;
                    if let Some(data) = bytes {
                        guest_services::stage_and_insert(&disc, &data, || {
                            let rom = check_run()?;
                            service
                                .lock()
                                .map_err(|e| e.to_string())?
                                .authorize(&token, kind)?;
                            let authorize = || {
                                service
                                    .lock()
                                    .map_err(|e| e.to_string())?
                                    .authorize(&token, kind)?;
                                check_run().map(|_| ())
                            };
                            insert_runtime_optical_impl(
                                &id,
                                path,
                                Some(client),
                                rom.as_ref(),
                                Some(OpticalGuard::Private(&authorize)),
                                Some(SessionOpticalOwner {
                                    state: &state,
                                    run_id: &run_id,
                                    epoch: initial_run,
                                }),
                            )
                            .map(|_| ())
                        })
                    } else {
                        eject_runtime_optical_impl(&id, Some(client))?;
                        let _ = std::fs::remove_file(&disc);
                        Ok(())
                    }
                })?
                .ok_or_else(|| "Guest session changed.".to_string())
            })
        })
        .await
        .map_err(|e| format!("Guest disc task failed: {e}"))?
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn guest_services_status(
    id: String,
    action: Option<String>,
    token: Option<String>,
    folder: Option<String>,
    state: State<'_, AppState>,
) -> Result<Option<guest_services::Status>, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let (service, unclassic_disk_attached) = state
            .running
            .lock()
            .map_err(|e| e.to_string())?
            .get(&id)
            .map(|vm| (vm.guest_services.clone(), vm.unclassic_disk_attached))
            .unwrap_or((None, false));
        let Some(service) = service else {
            return if action.is_none() {
                Ok(None)
            } else {
                Err("Guest service unavailable".into())
            };
        };
        let profile = vm::get_profile(&id)?;
        if !profile.is_installed_newworld() {
            return if action.is_none() {
                Ok(None)
            } else {
                Err("Wait for Mac OS installation to finish.".into())
            };
        }
        let mut session = service.lock().map_err(|e| e.to_string())?;
        let mut status = session
            .request(
                action.as_deref(),
                token.as_deref(),
                folder.as_deref().map(Path::new),
            )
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
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn set_shared_folder(
    id: String,
    path: Option<String>,
    state: State<AppState>,
) -> Result<SharedFolderSetting, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        vm::require_plain_vm_id(&id)?;
        let _running = state.ensure_vm_idle(
            &id,
            "Shut down this Mac before changing its shared folder.",
            "Wait for startup to finish before changing its shared folder.",
        )?;
        set_shared_folder_impl(&id, path.as_deref().map(Path::new))
    })();
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn add_shared_folder_root_prefs_impl(
    id: &str,
    path: &Path,
    label: Option<&str>,
    read_only: bool,
    _storage: &vm::StorageLock,
) -> Result<(String, String), String> {
    vm::require_plain_vm_id(id)?;
    if vm::get_profile(id).is_ok_and(|p| p.disposable) {
        return Err("Shared folders are disabled on a disposable Spare Mac.".into());
    }
    let canonical = preflight_shared_folder_with_mode(path, read_only)?;
    let canonical_str = canonical.to_string_lossy().into_owned();
    let spec = format_extfs_root_spec(&canonical, label, read_only)?;
    let prefs_path = vm::vm_dir_for(id).join("prefs");
    let mut pf = prefs::load_prefs(&prefs_path)?;
    if let Some(primary) = pf
        .get("extfs")
        .filter(|s| !s.trim().is_empty() && *s != "false")
    {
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

pub(crate) fn remove_shared_folder_root_prefs_impl(
    id: &str,
    path: &str,
    _storage: &vm::StorageLock,
) -> Result<(), String> {
    vm::require_plain_vm_id(id)?;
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

pub fn list_shared_folder_roots_impl(
    id: String,
    state: State<AppState>,
) -> Result<Vec<SharedFolderRoot>, String> {
    vm::require_plain_vm_id(&id)?;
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

pub fn add_shared_folder_root_impl(
    id: String,
    path: String,
    label: Option<String>,
    read_only: bool,
    state: State<AppState>,
) -> Result<SharedFolderRoot, String> {
    vm::require_plain_vm_id(&id)?;
    let (canonical, parsed_label, parsed_ro, reply) =
        with_vm_storage_lease(&state, &id, |storage_lock| {
            let service = state
                .running
                .lock()
                .map_err(|e| e.to_string())?
                .get(&id)
                .and_then(|vm| vm.guest_services.clone());
            if let Some(service) = service {
                let profile = vm::get_profile(&id)?;
                service
                    .lock()
                    .map_err(|e| e.to_string())?
                    .allow_shared_root(profile.runtime_optical_media.as_deref())?;
            }
            let (canonical, spec) = add_shared_folder_root_prefs_impl(
                &id,
                Path::new(&path),
                label.as_deref(),
                read_only,
                storage_lock,
            )?;
            let (parsed_label, _, parsed_ro) = parse_extfs_root_spec(&spec).unwrap_or((
                label.clone(),
                canonical.clone(),
                read_only,
            ));
            let live_res = with_borrowed_rpc(&state, &id, |client| {
                client.extfs_add_root(&canonical, parsed_label.as_deref().unwrap_or(""), parsed_ro)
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
                label: (!reply.name.is_empty())
                    .then_some(reply.name)
                    .or(parsed_label),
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

pub fn remove_shared_folder_root_impl(
    id: String,
    path: String,
    state: State<AppState>,
) -> Result<(), String> {
    vm::require_plain_vm_id(&id)?;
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
            Err(err) if RpcOpError::classify(err.as_str()).is_not_mounted() => {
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

#[tauri::command]
pub fn list_host_media_devices(
) -> Result<media_devices::HostMediaDevicesSnapshot, crate::error::CommandError> {
    let result: Result<_, String> = (|| media_devices::list_host_media_devices())();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn request_media_permission(kind: String) -> Result<String, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        tauri::async_runtime::spawn_blocking(move || media_devices::request_media_permission(&kind))
            .await
            .map_err(|e| format!("Failed to wait on media permission prompt: {}", e))?
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn set_vm_media_capture_for_state(
    id: &str,
    mic_enabled: bool,
    mic_device: Option<String>,
    camera_enabled: bool,
    camera_device: Option<String>,
    state: &AppState,
) -> Result<rpc_client::MediaCaptureStatus, String> {
    if vm::get_profile(id)?.disposable {
        return Err("Camera and microphone capture stay disabled on a disposable Spare Mac.".into());
    }
    let mic_dev = mic_device.unwrap_or_default();
    let cam_dev = camera_device.unwrap_or_default();
    match with_borrowed_rpc(state, id, |client| {
        client.set_media_capture(mic_enabled, &mic_dev, camera_enabled, &cam_dev)
    })? {
        Some(status) => Ok(status),
        None => Err("That Mac is not running".to_string()),
    }
}

#[tauri::command]
pub async fn set_vm_media_capture(
    id: String,
    mic_enabled: bool,
    mic_device: Option<String>,
    camera_enabled: bool,
    camera_device: Option<String>,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<rpc_client::MediaCaptureStatus, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "Set media capture RPC", move |s| {
            set_vm_media_capture_for_state(
                &id,
                mic_enabled,
                mic_device,
                camera_enabled,
                camera_device,
                s,
            )
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn get_vm_media_capture(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<rpc_client::MediaCaptureStatus, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(
            app,
            "Get media capture RPC",
            move |s| match with_borrowed_rpc(s, &id, |client| client.get_media_capture())? {
                Some(status) => Ok(status),
                None => Err("That Mac is not running".to_string()),
            },
        )
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn import_from_prefs(
    prefs_path: String,
    name: String,
) -> Result<vm::VmProfile, crate::error::CommandError> {
    let result: Result<_, String> = (|| vm::import_from_prefs_file(&prefs_path, &name))();
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn running_vm_disk_paths(state: &AppState) -> Vec<(String, Vec<String>)> {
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
pub fn export_mac_pointer(id: String, path: String) -> Result<String, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        mac_pointer::export_mac_pointer(&id, Path::new(&path))
            .map(|written| written.to_string_lossy().into_owned())
    })();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn open_mac_pointer(
    path: String,
) -> Result<mac_pointer::MacPointerOpenResult, crate::error::CommandError> {
    let result: Result<_, String> = (|| mac_pointer::open_mac_pointer(Path::new(&path)))();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn inspect_sheepvm_bundle(
    path: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<sheepvm_import::SheepvmInspectResult, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "Inspect sheepvm bundle", move |s| {
            let running = running_vm_disk_paths(s);
            sheepvm_import::inspect_sheepvm_bundle(Path::new(&path), &running)
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn import_sheepvm_bundle(
    path: String,
    name: Option<String>,
    allow_quarantined: Option<bool>,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<sheepvm_import::SheepvmImportResult, crate::error::CommandError> {
    let result: Result<_, String> = async move {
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
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn check_file_quarantine(path: String) -> Result<bool, crate::error::CommandError> {
    let result: Result<_, String> = (|| mac_pointer::has_quarantine_xattr(Path::new(&path)))();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn open_vm_logs_folder(id: String) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        vm::require_plain_vm_id(&id)?;
        let logs_dir = vm::vm_dir_for(&id).join("logs");
        std::fs::create_dir_all(&logs_dir).ok();
        std::process::Command::new("/usr/bin/open")
            .arg(&logs_dir)
            .spawn()
            .map_err(|e| format!("Failed to open Finder: {}", e))?;
        Ok(())
    })();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn reveal_vm_in_finder(id: String) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        vm::require_plain_vm_id(&id)?;
        let vm_dir = vm::vm_dir_for(&id);
        if !vm_dir.exists() {
            return Err("This Mac's folder was not found".to_string());
        }
        std::process::Command::new("/usr/bin/open")
            .arg(&vm_dir)
            .spawn()
            .map_err(|e| format!("Failed to open Finder: {}", e))?;
        Ok(())
    })();
    result.map_err(crate::error::CommandError::from)
}

/// The size of a new installation target, so the UI states it rather than restating it.
///
/// It was written into three sentences of wizard copy and four lines of the README, all of
/// which had to be found and changed together when the number moved -- the same "stated in two
/// places" problem the rest of this work has been removing.
#[tauri::command]
pub fn native_system_disk_bytes() -> u64 {
    vm::NATIVE_SYSTEM_DISK_BYTES
}

/// The Fresh Install sizes the wizard may offer, in GiB. Read from the backend so the menu and
/// the create-time validation cannot disagree about which sizes exist.
#[tauri::command]
pub fn native_system_disk_choices() -> Vec<u32> {
    vm::NATIVE_SYSTEM_DISK_GIB_CHOICES.to_vec()
}

/// Host free-space check for one chosen size, the same rule `create_vm` applies before it makes
/// the disk. Lets the wizard refuse a size the Library cannot hold before the user gets to Create.
#[tauri::command]
pub fn check_native_system_disk_capacity(gib: u32) -> Result<String, crate::error::CommandError> {
    let result: Result<_, String> =
        (|| vm::native_system_capacity_summary(vm::native_system_disk_bytes_for(Some(gib))?))();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn library_location() -> Result<LibraryLocation, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        let path = vm::vm_library_path();
        Ok(LibraryLocation {
            exists: path.exists(),
            path: path.to_string_lossy().to_string(),
        })
    })();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn reveal_vm_library() -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = (|| {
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
    })();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn get_exchange_disk_plan(
    id: String,
    state: State<AppState>,
) -> Result<vm::ExchangeDiskPlan, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        let _running = state.ensure_vm_idle(
            &id,
            "Shut down this Mac before changing its Exchange Disk.",
            "Wait for startup to finish before changing its Exchange Disk.",
        )?;
        vm::exchange_disk_plan(&id)
    })();
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn create_exchange_disk_for_state(
    id: &str,
    state: &AppState,
) -> Result<VmProfile, String> {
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
pub async fn create_exchange_disk(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<VmProfile, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "Create Exchange Disk", move |s| {
            create_exchange_disk_for_state(&id, s)
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn get_removable_disk_import_plan(
    id: String,
    path: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<vm::ImportPlan, crate::error::CommandError> {
    let result: Result<_, String> = async move {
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
    }.await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn import_removable_disk(
    id: String,
    path: String,
    confirmed_full_copy: bool,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<VmProfile, crate::error::CommandError> {
    let result: Result<_, String> = async move {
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
    }.await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn reconnect_removable_disk(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<VmProfile, crate::error::CommandError> {
    let result: Result<_, String> = async move {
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
    }.await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn disconnect_exchange_disk(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<VmProfile, crate::error::CommandError> {
    let result: Result<_, String> = async move {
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
    }.await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn import_exchange_file(
    id: String,
    path: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<vm::ExchangeTransfer, crate::error::CommandError> {
    let result: Result<_, String> = async move {
    let _ = &state;
    run_stopped_vm_op(
        app,
        "Import Exchange file",
        id,
        "Shut down this Mac before importing to its Exchange Disk.",
        "Wait for startup to finish before importing to its Exchange Disk.",
        "Wait for the current disk operation on this Mac to finish before importing to its Exchange Disk.",
        move |vm_id| {
            let profile = vm::get_profile(vm_id)?;
            if profile.disposable {
                return Err(
                    "Exchange Disk host transfers are disabled on a disposable Spare Mac.".into(),
                );
            }
            if let Some(disk) = profile.exchange_disk {
                if let Some(refusal) = suspended_disk_refusal(vm_id, Path::new(&disk))? {
                    return Err(refusal);
                }
            }
            vm::import_exchange_file(vm_id, Path::new(&path))
        },
    )
    .await
    }.await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn export_exchange_file(
    id: String,
    guest_name: String,
    destination: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<vm::ExchangeTransfer, crate::error::CommandError> {
    let result: Result<_, String> = async move {
    let _ = &state;
    run_stopped_vm_op(
        app,
        "Export Exchange file",
        id,
        "Shut down this Mac before exporting from its Exchange Disk.",
        "Wait for startup to finish before exporting from its Exchange Disk.",
        "Wait for the current disk operation on this Mac to finish before exporting from its Exchange Disk.",
        move |vm_id| {
            if vm::get_profile(vm_id)?.disposable {
                return Err(
                    "Exchange Disk host transfers are disabled on a disposable Spare Mac.".into(),
                );
            }
            vm::export_exchange_file(vm_id, &guest_name, Path::new(&destination))
        },
    )
    .await
    }.await;
    result.map_err(crate::error::CommandError::from)
}
