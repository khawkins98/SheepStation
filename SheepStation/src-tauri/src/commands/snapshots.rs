#![allow(unused_imports, dead_code)]
use crate::boot_admission::LaunchQueueState;
use crate::commands::{lifecycle::*, menus::*, optical::*, rpc::*, staging::*, volumes::*};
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
    mac_pointer, machine_capability, machine_type, manifest_store, media_devices, media_health, native_target,
    newclassic_snapshot, nvram_cli, nvram_ownership, nvram_reset, package_install, prefs, printer,
    ram_policy, rpc_client, sheepvm_import, shutdown_watch, snapshots, software_update,
    system_architecture, unclassic, unclassic_mac, unclassic_runtime, vde_setup, vm, volumes,
};
use std::collections::{HashMap, HashSet};
use std::io::{BufRead, BufReader, Read};
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::sync::{
    atomic::{AtomicBool, AtomicU64, Ordering},
    Arc, Condvar, Mutex,
};
use tauri::{Emitter, Manager, State};

#[tauri::command]
pub async fn get_vm_backup_plan(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<vm::BackupPlan, crate::error::CommandError> {
    let result: Result<_, String> = async move {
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
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn list_vm_backups(id: String) -> Result<Vec<vm::DiskBackup>, crate::error::CommandError> {
    let result: Result<_, String> = (|| vm::list_disk_backups(&id))();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn backup_vm_disk(
    id: String,
    confirmed_full_copy: bool,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<vm::DiskBackup, crate::error::CommandError> {
    let result: Result<_, String> = async move {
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
    .await;
    result.map_err(crate::error::CommandError::from)
}

/// #2871: Settings → Advanced "Revert to before last New Classic session".
#[tauri::command]
pub async fn revert_newclassic_snapshot(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<vm::VmProfile, crate::error::CommandError> {
    let result: Result<_, String> = async move {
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
    .await;
    result.map_err(crate::error::CommandError::from)
}

/// #2871: Settings → Advanced "Delete snapshot".
#[tauri::command]
pub async fn delete_newclassic_snapshot(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<vm::VmProfile, crate::error::CommandError> {
    let result: Result<_, String> = async move {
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
    .await;
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn restore_vm_backup_for_state(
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
pub async fn restore_vm_backup(
    id: String,
    backup_id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<String, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "Restore disk backup", move |s| {
            restore_vm_backup_for_state(&id, &backup_id, s)
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn emit_vm_snapshots_changed(app: &tauri::AppHandle, id: &str) {
    let payload = serde_json::json!({ "id": id });
    if let Some(main_win) = app.get_webview_window("main") {
        let _ = main_win.emit("vm-snapshots-changed", payload);
    } else {
        let _ = app.emit("vm-snapshots-changed", payload);
    }
}

pub(crate) fn restore_confirmed(status: &crate::rpc_client::SnapshotStatusReply) -> bool {
    status.restore_completed
}

pub(crate) fn build_restore_snapshot_env(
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

pub(crate) struct SnapshotOpGuard<'a> {
    pub(crate) state: &'a AppState,
    pub(crate) id: String,
}

impl<'a> SnapshotOpGuard<'a> {
    pub(crate) fn acquire(state: &'a AppState, id: &str) -> Result<Self, String> {
        let mut ops = state
            .snapshot_ops_in_flight
            .lock()
            .map_err(|_| "Snapshot operation lock unavailable".to_string())?;
        if !ops.insert(id.to_string()) {
            return Err(
                "Another snapshot operation is already in progress for this Mac".to_string(),
            );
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

pub(crate) fn sanitize_snapshot_error(err: String) -> String {
    err.replace("VM ", "Mac ").replace(" VM", " Mac")
}

pub(crate) fn parse_snapshot_restore_refusal(line: &str) -> Option<String> {
    const PREFIX: &str = "[SNAPSHOT-RESTORE] status=refused reason=";
    let idx = line.find(PREFIX)?;
    let reason = line[idx + PREFIX.len()..].trim();
    if reason.is_empty() {
        None
    } else {
        Some(reason.to_string())
    }
}

fn abort_quiesced_snapshot_save(id: &str, state: &AppState) {
    // First attempt to wake the parked CPU so a failed suspend keeps the Mac running cleanly.
    let woken = with_borrowed_rpc(state, id, |client| {
        client.set_vm_sleep(false, Some("snapshot-save-abort"))
    })
    .is_ok_and(|opt| opt == Some(false));
    if woken {
        if let Ok(mut guard) = state.sleeping_vm_ids.lock() {
            guard.remove(id);
        }
        return;
    }
    // If waking fails or the RPC link is lost, stop and reap the child rather than leaving
    // a parked zombie VM frozen in place.
    let removed = state.running.lock().ok().and_then(|mut r| r.remove(id));
    if let Some(rv) = removed {
        state.mcp.on_vm_stopped_or_restarted(id);
        state.mcp_frame_tracker.clear(id);
        stop_uninserted_running_vm(Some(id), rv);
    }
}

pub(crate) fn save_vm_snapshot_for_state(
    id: &str,
    name: Option<String>,
    resync_rtc: Option<bool>,
    keep_quiesced: bool,
    state: &AppState,
) -> Result<snapshots::SnapshotSummary, String> {
    vm::require_plain_vm_id(id)?;
    let mac_dir = vm::vm_dir_for(id);
    let root = snapshots::snapshots_root(&mac_dir);
    let trimmed_name = name
        .as_deref()
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .map(str::to_string);
    let snapshot_id = snapshots::allocate_snapshot_id(&root, trimmed_name.as_deref())?;
    let output_dir = snapshots::snapshot_dir_for(&root, &snapshot_id)?;
    let output_dir_str = output_dir.to_string_lossy().to_string();
    let mut clock_policy_mode = if resync_rtc.unwrap_or(false) {
        1i32
    } else {
        0i32
    };
    if keep_quiesced {
        clock_policy_mode |= 2i32;
    }

    // Check the exact process lending the socket. External Linux workers,
    // UnClassic, 9.3 setup, and transient .Disk companions cannot be captured
    // or restored with the Mac's RAM.
    let (reply, active_optical) = match with_checked_rpc_context(state, id, |rv| {
        // Check the profile while this exact session still owns the disk, before
        // asking the guest to quiesce for Save, Suspend or the in-app MCP.
        let profile = vm::get_profile(id)?;
        vm::require_os93_snapshot_save(&profile)?;
        if rv._companion.is_some() {
            return Err("Shut down this Mac and turn off UnClassic before saving or suspending a session.".into());
        }
        if rv.os93_companion.is_some() {
            return Err("Finish 9.3 setup before saving or suspending a session.".into());
        }
        if rv.has_transient_disk_attached() {
            return Err("Eject or detach the temporary disc attached via the .Disk driver before saving or suspending a session.".into());
        }
        if rv.env_vars.as_ref().and_then(|vars| vars.get(HOSTED_OPENGL_ENV)).is_some_and(|value| value == "1") {
            return Err("Shut down this Mac and turn off Hosted OpenGL before saving or suspending a session.".into());
        }
        let active_optical = (!profile.boots_native_newworld_installer())
            .then(|| {
                profile
                    .runtime_optical_media
                    .as_deref()
                    .filter(|s| !s.is_empty())
                    .map(PathBuf::from)
            })
            .flatten();
        Ok(active_optical)
    }, |client, active_optical| {
        // Verify writable snapshot storage and pre-retain any active read-only optical disc
        // BEFORE asking the engine to quiesce/park the guest CPU.
        snapshots::ensure_snapshots_dir_writable(&root)?;
        if let Some(ref optical_path) = active_optical {
            snapshots::retain_snapshot_optical_path(&mac_dir, optical_path)?;
        }
        match client.save_snapshot(&output_dir_str, clock_policy_mode) {
            Ok(reply) => Ok((reply, active_optical)),
            Err(err) => {
                snapshots::gc_snapshot_optical(&root, active_optical.as_deref());
                Err(err)
            }
        }
    })
    .map_err(sanitize_snapshot_error)?
    {
        Some(res) => res,
        None => return Err("That Mac is not running".to_string()),
    };

    let bundle_dir = if output_dir.join(snapshots::MANIFEST_FILENAME).is_file() {
        output_dir.clone()
    } else {
        PathBuf::from(&reply.path)
    };
    let fail_post_save = |err: String| {
        let _ = snapshots::delete_snapshot(&root, &snapshot_id);
        snapshots::gc_snapshot_optical(&root, active_optical.as_deref());
        if keep_quiesced {
            abort_quiesced_snapshot_save(id, state);
        }
        Err(err)
    };
    let manifest = match snapshots::load_manifest(&bundle_dir) {
        Ok(m) => m,
        Err(e) => return fail_post_save(e),
    };
    if let Err(e) = snapshots::retain_snapshot_optical(&mac_dir, &manifest) {
        return fail_post_save(e);
    }

    if let Some(ref label) = trimmed_name {
        if let Err(e) = snapshots::set_snapshot_label(&root, &snapshot_id, label) {
            return fail_post_save(e);
        }
    }

    Ok(snapshots::summary_from_manifest(
        &snapshot_id,
        &bundle_dir,
        &manifest,
        trimmed_name,
    ))
}

pub(crate) fn save_vm_snapshot_impl_with_flags(
    id: &str,
    name: Option<String>,
    resync_rtc: Option<bool>,
    keep_quiesced: bool,
    state: &AppState,
    app: &tauri::AppHandle,
) -> Result<snapshots::SnapshotSummary, String> {
    let summary = save_vm_snapshot_for_state(id, name, resync_rtc, keep_quiesced, state)?;
    emit_vm_snapshots_changed(app, id);
    Ok(summary)
}

#[tauri::command]
pub async fn save_vm_snapshot(
    id: String,
    name: Option<String>,
    resync_rtc: Option<bool>,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<snapshots::SnapshotSummary, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _op = SnapshotOpGuard::acquire(&state, &id)?;
        let app_for_blocking = app.clone();
        tauri::async_runtime::spawn_blocking(move || {
            let app_state = app_for_blocking.state::<AppState>();
            save_vm_snapshot_impl_with_flags(
                &id,
                name,
                resync_rtc,
                false,
                &app_state,
                &app_for_blocking,
            )
        })
        .await
        .map_err(|e| format!("Save snapshot task failed: {e}"))?
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

/// How long Suspend waits for the Mac to stop. It must outlast the Force Stop SIGKILL: giving up
/// earlier reported a failure for a Mac that then stopped anyway, and skipped the snapshot pruning.
/// The margin covers the kill, the reap and the stop bookkeeping on a busy host.
const SUSPEND_STOP_TIMEOUT: std::time::Duration =
    FORCE_STOP_KILL_GRACE.saturating_add(std::time::Duration::from_secs(5));

#[cfg(test)]
#[test]
fn suspend_outlasts_the_force_stop_escalation() {
    assert!(SUSPEND_STOP_TIMEOUT > FORCE_STOP_KILL_GRACE);
}

pub(crate) fn suspend_vm_to_disk_impl(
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
    if let Err(stop_err) = force_stop_vm_escalating(id, app, state) {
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
    let deadline = std::time::Instant::now() + SUSPEND_STOP_TIMEOUT;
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
                "Snapshot '{}' was saved, but this Mac did not stop within {} seconds",
                summary.id,
                SUSPEND_STOP_TIMEOUT.as_secs()
            ));
        }
        std::thread::sleep(std::time::Duration::from_millis(50));
    }
    let root = snapshots::snapshots_root(&vm::vm_dir_for(id));
    snapshots::prune_other_suspended_snapshots(&root, Some(&summary.id));
    Ok(summary)
}

#[tauri::command]
pub async fn suspend_vm_to_disk(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<snapshots::SnapshotSummary, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _op = SnapshotOpGuard::acquire(&state, &id)?;
        let app_for_blocking = app.clone();
        tauri::async_runtime::spawn_blocking(move || {
            let app_state = app_for_blocking.state::<AppState>();
            suspend_vm_to_disk_impl(&id, &app_state, &app_for_blocking)
        })
        .await
        .map_err(|e| format!("Suspend task failed: {e}"))?
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn list_vm_snapshots(
    id: String,
) -> Result<Vec<snapshots::SnapshotSummary>, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        let _profile = vm::get_profile(&id)?;
        let root = snapshots::snapshots_root(&vm::vm_dir_for(&id));
        snapshots::list_snapshots(&root)
    })();
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn snapshot_restore_unclassic_refusal(profile: &vm::VmProfile) -> Option<&'static str> {
    unclassic_mac::selected(profile).map(|_| {
        "Snapshots cannot be restored while UnClassic is enabled. Turn off UnClassic in Mac Settings → UnClassic before restoring a snapshot."
    })
}

pub(crate) fn snapshot_restore_ata_disks(profile: &vm::VmProfile) -> (Option<&str>, Option<&str>) {
    if profile.boots_native_newworld_installer() {
        // The installer CD boots as device 0, placing the writable system target at ata1.
        (None, profile.system_disk.as_deref())
    } else if profile.is_native_separate_newworld() {
        (
            profile.system_disk.as_deref(),
            profile.exchange_disk.as_deref(),
        )
    } else {
        (
            profile
                .system_disk
                .as_deref()
                .or_else(|| profile.disk_paths.first().map(String::as_str)),
            profile
                .exchange_disk
                .as_deref()
                .or_else(|| profile.disk_paths.get(1).map(String::as_str)),
        )
    }
}

/// Writable volumes in the order a restore numbers them: the launch disk is `hle_disk_0`.
fn snapshot_restore_volume_paths(mac_dir: &Path, profile: &vm::VmProfile) -> Vec<String> {
    let mut paths: Vec<String> = first_launch_writable_volume(mac_dir, profile)
        .map(|first| first.path.clone())
        .into_iter()
        .collect();
    for volume in &profile.writable_volumes {
        if volume_attachable_at_launch(mac_dir, volume) && !paths.contains(&volume.path) {
            paths.push(volume.path.clone());
        }
    }
    paths
}

/// The live file that restoring `disk` would replace, if this Mac still has it.
///
/// A Work Disk or Library disk is matched by file name, not position: another disk may have been
/// added since, and comparing or blocking that one would be wrong.
fn snapshot_live_disk(
    mac_dir: &Path,
    profile: &vm::VmProfile,
    disk: &snapshots::SnapshotDisk,
) -> Option<PathBuf> {
    if disk.path.starts_with("disks/hle_disk_0-") {
        return profile
            .writable_volumes
            .iter()
            .map(|volume| PathBuf::from(&volume.path))
            .find(|path| disk.is_copy_of_volume(path));
    }
    let (primary, secondary) = snapshot_restore_ata_disks(profile);
    snapshots::resolve_active_disk_target(
        mac_dir,
        primary,
        secondary,
        &profile.disk_paths,
        &snapshot_restore_volume_paths(mac_dir, profile),
        &disk.role,
    )
}

/// What to say instead of changing `path` while this Mac is suspended, or None to go ahead.
///
/// Resume puts the suspended session's disks back, so anything written to them in between would
/// be thrown away. Stop it here, where nothing has been lost yet; the question Resume asks comes
/// too late to keep both. Disks that are not part of the session may change freely. A session
/// that cannot be read may include any disk. The caller checks that the Mac is not running.
pub(crate) fn suspended_disk_refusal(id: &str, path: &Path) -> Result<Option<String>, String> {
    let profile = vm::get_profile(id)?;
    let mac_dir = vm::vm_dir_for(id);
    let replaced = snapshots::suspended_snapshot_dirs(&snapshots::snapshots_root(&mac_dir))
        .iter()
        .any(|bundle| match snapshots::load_manifest(bundle) {
            Ok(manifest) => manifest
                .disks
                .iter()
                .filter(|disk| disk.mounted && !disk.read_only)
                .any(|disk| snapshot_live_disk(&mac_dir, &profile, disk).as_deref() == Some(path)),
            Err(_) => true,
        });
    Ok(replaced.then(|| {
        "This Mac is suspended, and Resume would undo changes made to this disk now. Resume it first, then try again. To start fresh instead, delete its Suspended snapshot.".to_string()
    }))
}

/// Whether restoring this snapshot would undo changes made to the Mac's disks since it was saved.
/// Resuming a suspended Mac is lossless only while this is false.
#[tauri::command]
pub fn snapshot_disks_changed(
    id: String,
    snapshot_id: String,
) -> Result<bool, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        let profile = vm::get_profile(&id)?;
        let mac_dir = vm::vm_dir_for(&id);
        let bundle = snapshots::snapshot_dir_for(&snapshots::snapshots_root(&mac_dir), &snapshot_id)?;
        snapshots::disks_changed_since(&bundle, |disk| snapshot_live_disk(&mac_dir, &profile, disk))
    })();
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn verify_snapshot_installer_topology(
    profile: &vm::VmProfile,
    disks: &[snapshots::SnapshotDisk],
) -> Result<(), String> {
    if profile.is_native_separate_newworld() {
        // Reject an installer/installed topology change before a saved ata1 target can
        // be staged over an exchange disk. The engine verifies the optical media identity.
        let was_installer = disks
            .iter()
            .any(|disk| disk.role == "atapi0" && disk.read_only)
            && disks
                .iter()
                .any(|disk| disk.role == "ata1" && !disk.read_only)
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

pub(crate) fn preflight_restore_vm_snapshot(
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
    if profile.os93_setup.is_some() {
        return Err("Finish 9.3 setup before restoring a saved session.".into());
    }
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
    snapshots::verify_manifest_capability_compat(&manifest, machine_capability::effective(&profile))?;
    verify_snapshot_installer_topology(&profile, &manifest.disks)?;
    let fallback_optical = profile
        .runtime_optical_media
        .as_deref()
        .or(profile.installer_media.as_deref())
        .map(Path::new);
    let _resolved_atapi0 =
        snapshots::resolve_snapshot_atapi0_image(&mac_dir, &manifest, fallback_optical)?;
    let summary = snapshots::load_snapshot_summary(&root, snapshot_id)?;
    Ok((profile, mac_dir, root, bundle_dir, summary))
}

/// Put the snapshot's disks where this Mac's disks are. Dropping the guard puts them back.
pub(crate) fn swap_in_snapshot_disks(
    id: &str,
    profile: &vm::VmProfile,
    mac_dir: &Path,
    bundle_dir: &Path,
    clone_disks: bool,
) -> Result<Option<snapshots::RestoredDiskSwapGuard>, String> {
    let lease = vm::lock_storage(id)?;
    // An interrupted package install can be finished only on the disk it was working on. After
    // the swap its journal would match neither disk, and this Mac could never start again.
    package_install::recover_before_start(id, &lease)?;

    // Clone writable snapshot disk images via CoW into independent active disk files before
    // launch so the golden snapshot bundle is never mutated or shared between sessions.
    let overlays_dir = snapshots::restore_overlays_dir(mac_dir);
    let instance_id = snapshots::allocate_instance_id();
    // Pin the same launch selection for validation and the eventual swap.
    let first = first_launch_writable_volume(mac_dir, profile);
    let overlays = if clone_disks {
        let classic =
            (profile.machine_target == "newworld").then(|| snapshots::ClassicRestoreTarget {
                mac_dir,
                launch_disk: first
                    .filter(|v| !v.read_only && vm::writable_volumes_reason(profile).is_none())
                    .map(|v| Path::new(&v.path)),
            });
        snapshots::prepare_restore_disk_overlays(bundle_dir, &overlays_dir, &instance_id, classic)?
    } else {
        Vec::new()
    };
    let has_nvram_state = std::fs::symlink_metadata(mac_dir.join("nvram-state")).is_ok();
    if overlays.is_empty() && !has_nvram_state {
        return Ok(None);
    }
    let (primary_disk, secondary_disk) = snapshot_restore_ata_disks(profile);
    let writable_volume_paths = snapshot_restore_volume_paths(mac_dir, profile);
    snapshots::RestoredDiskSwapGuard::apply(
        mac_dir,
        overlays_dir,
        &instance_id,
        overlays,
        primary_disk,
        secondary_disk,
        &profile.disk_paths,
        &writable_volume_paths,
    )
    .map(Some)
}

pub(crate) fn restore_vm_snapshot_impl(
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
    let manifest = snapshots::load_manifest(&bundle_dir)?;
    let fallback_optical = profile
        .runtime_optical_media
        .as_deref()
        .or(profile.installer_media.as_deref())
        .map(Path::new);
    let resolved_atapi0 =
        snapshots::resolve_snapshot_atapi0_image(&mac_dir, &manifest, fallback_optical)?;
    let is_suspended = snapshots::is_suspended_snapshot(&summary);
    let restore_env = build_restore_snapshot_env(&bundle_dir, resync_rtc, mac_override)?;

    let swap_guard =
        swap_in_snapshot_disks(id, &profile, &mac_dir, &bundle_dir, clone_disks.unwrap_or(true))?;

    if profile.newworld_boot_role.as_deref() == Some(vm::NEWWORLD_BOOT_TARGET_FAILED) {
        vm::retry_native_target_boot(id)?;
    }

    let other_running_ids = {
        let running = state.running.lock().map_err(|e| e.to_string())?;
        if running.contains_key(id) {
            return Err("Shut down this Mac before restoring a snapshot.".into());
        }
        collect_active_vm_ids(&*running, &state.launches_in_flight, id)?
    };

    let mut rv = match spawn_vm_with_companion_and_ids(
        id,
        LaunchEnv::Restore(restore_env),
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

    let restore_run = rv.run_id.clone();
    let restore_pid = rv.child.id();
    rv.pending_restore_swap_guard = swap_guard;
    {
        let mut running = state.running.lock().map_err(|e| e.to_string())?;
        if running.contains_key(id) {
            drop(running);
            stop_uninserted_running_vm(Some(id), rv);
            return Err("Shut down this Mac before restoring a snapshot.".into());
        }
        let current_running_ids = match collect_active_vm_ids(&*running, &state.launches_in_flight, id) {
            Ok(ids) => ids,
            Err(err) => {
                drop(running);
                stop_uninserted_running_vm(Some(id), rv);
                return Err(err);
            }
        };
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

    {
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(120);
        loop {
            let mut exited_during_startup = false;
            let (timed_out_vm, mut outcome, reaped_threads) = {
                let mut running = state.running.lock().map_err(|e| e.to_string())?;
                let (_, threads) = refresh_running_vms_collecting(&mut running, &state.inspector);
                if !running
                    .get(id)
                    .is_some_and(|vm| std::sync::Arc::ptr_eq(&vm.run_id, &restore_run))
                {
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
                            "The Mac did not confirm the restore in time. SheepStation stopped it and kept the snapshot."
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
                if let Ok(Some(st)) = with_borrowed_rpc(state, id, |client| {
                    // A stale discovery file can still point at another running Mac.
                    // An error drops that connection so the next poll discovers ours.
                    if client.peer_pid()? != restore_pid {
                        return Err("Snapshot status belongs to another Mac".into());
                    }
                    client.get_snapshot_status()
                }) {
                    // A cold boot also reports restoring=false. Only the engine's positive
                    // acknowledgement for this launch can commit disks or consume a suspension.
                    if restore_confirmed(&st) {
                        let mut running = state.running.lock().map_err(|e| e.to_string())?;
                        let vm = running
                            .get_mut(id)
                            .filter(|vm| std::sync::Arc::ptr_eq(&vm.run_id, &restore_run))
                            .ok_or("Mac stopped during snapshot restore")?;
                        if let Some(guard) = vm.pending_restore_swap_guard.take() {
                            guard.commit();
                        }
                        drop(running);
                        if !profile.boots_native_newworld_installer() {
                            let optical_str = resolved_atapi0
                                .as_ref()
                                .map(|p| p.to_string_lossy().into_owned());
                            if profile.runtime_optical_media != optical_str {
                                if let Err(err) = vm::set_runtime_optical_media(id, optical_str) {
                                    eprintln!(
                                        "[SNAPSHOT-RESTORE] warning: failed to update runtime_optical_media for '{}': {}",
                                        id, err
                                    );
                                }
                            }
                            let _ = app.emit("vm-updated", serde_json::json!({ "id": id }));
                        }
                        outcome = Some(Ok(()));
                    }
                }
            }
            if exited_during_startup {
                if let Some(reason) = state.inspector.lock().ok().and_then(|states| {
                    states
                        .get(id)
                        .and_then(|s| s.snapshot_restore_refusal.clone())
                }) {
                    return Err(sanitize_snapshot_error(format!(
                        "Snapshot restore refused: {reason}"
                    )));
                }
            }
            if let Some(res) = outcome {
                if res.is_ok() && is_suspended {
                    snapshots::prune_other_suspended_snapshots_preserving_optical(
                        &root,
                        None,
                        resolved_atapi0.as_deref(),
                    );
                }
                return res;
            }
            std::thread::sleep(std::time::Duration::from_millis(50));
        }
    }
}

#[tauri::command]
pub async fn restore_vm_snapshot(
    id: String,
    snapshot_id: String,
    resync_rtc: Option<bool>,
    mac_override: Option<String>,
    clone_disks: Option<bool>,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = async move {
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
    .await;
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn delete_vm_snapshot_for_state(
    id: &str,
    snapshot_id: &str,
    state: &AppState,
) -> Result<(), String> {
    let _op = SnapshotOpGuard::acquire(state, id)?;
    let profile = vm::get_profile(id)?;
    let is_running = state
        .running
        .lock()
        .map_err(|e| e.to_string())?
        .contains_key(id);
    let active_optical = is_running
        .then(|| profile.runtime_optical_media.as_deref().map(Path::new))
        .flatten();
    let root = snapshots::snapshots_root(&vm::vm_dir_for(id));
    snapshots::delete_snapshot_preserving_optical(&root, snapshot_id, active_optical)
}

#[tauri::command]
pub async fn delete_vm_snapshot(
    id: String,
    snapshot_id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        let app_emit = app.clone();
        run_blocking_state(app, "Delete snapshot", move |s| {
            delete_vm_snapshot_for_state(&id, &snapshot_id, s)?;
            emit_vm_snapshots_changed(&app_emit, &id);
            Ok(())
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn assess_update_snapshot_impact(
) -> Result<app_updater::UpdateSnapshotImpact, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        run_blocking("Assess snapshot update impact", || {
            let library_root = vm::vm_library_path();
            app_updater::assess_snapshot_update_risk(&library_root, Some(env!("CARGO_PKG_VERSION")))
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}
