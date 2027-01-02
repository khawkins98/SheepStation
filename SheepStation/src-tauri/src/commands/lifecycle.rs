#![allow(unused_imports, dead_code)]
use crate::boot_admission::LaunchQueueState;
use crate::commands::{menus::*, optical::*, rpc::*, snapshots::*, staging::*, volumes::*};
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

#[tauri::command]
pub fn list_vms() -> Vec<VmProfile> {
    vm::list_profiles()
}

/// Why the library is empty, when it is empty for a bad reason.
///
/// `list_vms` cannot carry this: an empty Vec is the correct answer both for a new install and for
/// a library whose manifest could not be parsed, and the frontend must tell those apart. Showing
/// "No Virtual Machines" over a damaged manifest invites the user to create one, which is the
/// action that used to overwrite it.
#[tauri::command]
pub fn library_load_error() -> Option<String> {
    vm::manifest_unreadable_reason()
}

#[tauri::command]
pub fn get_vm_media_health(
    id: String,
) -> Result<media_health::MediaHealthSummary, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        let profile = vm::get_profile(&id)?;
        Ok(media_health::check_profile_media_health(&profile))
    })();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn create_vm(request: CreateVmRequest) -> Result<VmProfile, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        // Provisioning verifies the full offline archives. Keep the event loop
        // responsive while the assistant holds the creation controls disabled.
        tauri::async_runtime::spawn_blocking(move || create_vm_impl(request))
            .await
            .map_err(|_| "Setup could not complete. Check the Mac List before retrying.")?
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn create_vm_impl(mut request: CreateVmRequest) -> Result<VmProfile, String> {
    if let Some(cd) = request.os93_installer.as_deref() {
        // Reject an unavailable or mismatched companion before creating a Mac
        // or copying an import. Launch rechecks the exact staged bytes.
        crate::commands::os93::preflight(cd)?;
    }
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
                if request.os93_installer.is_some() {
                    crate::upgrade_disc::verify_guest_target(std::path::Path::new(source))?;
                }
            } else {
                run_native_newworld_preflight(Some(source), None, None, None, Some(&env))?;
            }
        } else {
            run_newworld_preflight(source, Some(&env))?;
        }
    }
    vm::create_profile_with_installer(&request, unclassic_mac::install)
}

pub(crate) fn delete_vm_for_state(id: &str, state: &AppState) -> Result<(), String> {
    with_stopped_vm_op(
        state,
        id,
        "Shut down this Mac before deleting it.",
        "This Mac is starting. Wait for startup to finish before deleting it.",
        "Wait for the current disk operation on this Mac to finish before deleting it.",
        |id| {
            if let Ok(profile) = vm::get_profile(id) {
                if profile.disposable && vm::spare_mac_has_changes(id)? {
                    return Err(
                        "This Spare Mac has changes. Confirm discard before removing it."
                            .into(),
                    );
                }
            }
            let deletion = vm::delete_profile(id);
            // Staged file cleanup can fail after manifest removal. Revoke
            // access in that case too, preserving the original cleanup error.
            let profiles = vm::list_profiles();
            if profiles.iter().any(|p| p.id == id) {
                return deletion;
            }
            state.mcp.on_vm_disabled(id, profiles.iter().any(|p| p.allow_mcp_automation));
            if let Err(err) = state.mcp.clients.prune_vm_grants(id) {
                let detail = deletion.err().unwrap_or_else(|| "Mac deleted.".into());
                return Err(format!("{detail} Could not save MCP grant removal: {err}"));
            }
            deletion
        },
    )
}

#[tauri::command]
pub async fn delete_vm(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "Delete Mac", move |s| delete_vm_for_state(&id, s)).await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn delete_vm_when_stopped(
    id: &str,
    running_vms: &Mutex<HashMap<String, RunningVm>>,
) -> Result<(), String> {
    delete_vm_when_stopped_with_inflight(id, running_vms, None)
}

pub(crate) fn delete_vm_when_stopped_with_inflight(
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
        return Err(
            "This Mac is starting. Wait for startup to finish before deleting it.".to_string(),
        );
    }
    // Keep launch excluded while the bundle is staged, the manifest is committed, and the staged
    // files are removed. Otherwise a launch could race between the stopped check and deletion.
    let result = vm::delete_profile(id);
    drop(running);
    result
}

#[tauri::command]
pub async fn duplicate_vm(
    id: String,
    new_name: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<VmProfile, crate::error::CommandError> {
    let result: Result<_, String> = async move {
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
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn clone_and_upgrade_vm(
    id: String,
    new_name: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<VmProfile, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_stopped_vm_op(
            app,
            "Clone & Upgrade Mac",
            id,
            "Shut down this Mac before cloning and upgrading it.",
            "Wait for startup to finish before cloning and upgrading this Mac.",
            "Wait for the current disk operation on this Mac to finish before cloning and upgrading it.",
            move |vm_id| vm::clone_and_upgrade_profile(vm_id, &new_name),
        )
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn create_spare_mac(
    id: String,
    new_name: Option<String>,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<VmProfile, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_stopped_vm_op(
            app,
            "Create Spare Mac",
            id,
            "Shut down this Mac before creating a Spare Mac.",
            "Wait for startup to finish before creating a Spare Mac.",
            "Wait for the current disk operation on this Mac to finish before creating a Spare Mac.",
            move |vm_id| vm::create_spare_mac_profile(vm_id, new_name.as_deref()),
        )
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn spare_mac_has_changes(id: String) -> Result<bool, crate::error::CommandError> {
    vm::spare_mac_has_changes(&id).map_err(crate::error::CommandError::from)
}

pub(crate) fn discard_spare_mac_for_state(
    id: &str,
    confirmed: bool,
    state: &AppState,
) -> Result<bool, String> {
    with_stopped_vm_op(
        state,
        id,
        "Shut down this Spare Mac before discarding it.",
        "Wait for startup to finish before discarding this Spare Mac.",
        "Wait for the current disk operation on this Spare Mac to finish before discarding it.",
        |vm_id| {
            let profile = vm::get_profile(vm_id)?;
            if !profile.disposable {
                return Err("Only a disposable Spare Mac can be discarded here.".into());
            }
            if !confirmed && vm::spare_mac_has_changes(vm_id)? {
                return Ok(false);
            }
            let deletion = vm::delete_profile(vm_id);
            let profiles = vm::list_profiles();
            if profiles.iter().any(|p| p.id == vm_id) {
                return deletion.map(|()| false);
            }
            state
                .mcp
                .on_vm_disabled(vm_id, profiles.iter().any(|p| p.allow_mcp_automation));
            if let Err(err) = state.mcp.clients.prune_vm_grants(vm_id) {
                let detail = deletion.err().unwrap_or_else(|| "Spare Mac discarded.".into());
                return Err(format!("{detail} Could not save MCP grant removal: {err}"));
            }
            deletion.map(|()| true)
        },
    )
}

#[tauri::command]
pub async fn discard_spare_mac(
    id: String,
    confirmed: bool,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<bool, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "Discard Spare Mac", move |s| {
            discard_spare_mac_for_state(&id, confirmed, s)
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn mark_vm_installed(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<VmProfile, crate::error::CommandError> {
    let result: Result<_, String> = async move {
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
    }.await;
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn mark_vm_installed_stopped(id: &str) -> Result<VmProfile, String> {
    let profile = vm::get_profile(id)?;
    if profile.machine_target == "newworld" && profile.is_native_separate_newworld() {
        resolve_profile_rom(
            &profile,
            Some(
                profile
                    .system_disk
                    .as_deref()
                    .ok_or("No installation target disk")?,
            ),
        )?;
    }
    vm::mark_vm_installed(id)
}

#[tauri::command]
pub fn boot_native_installer_again(
    id: String,
    state: State<AppState>,
) -> Result<VmProfile, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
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
            Some(media_rom_env(&resolve_profile_rom(
                &profile,
                Some(optical),
            )?)?)
        } else {
            None
        };
        run_native_newworld_preflight(Some(optical), None, None, None, selected_rom.as_ref())
            .map_err(|detail| {
                format!("Installer ISO is unavailable or incompatible:\n{}", detail)
            })?;
        let result = vm::return_to_native_installer(&id);
        drop(running);
        result
    })();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn locate_native_installer(
    id: String,
    path: String,
    state: State<AppState>,
) -> Result<VmProfile, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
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
            .map_err(|detail| {
                format!("Installer ISO is unavailable or incompatible:\n{}", detail)
            })?;
        let result = vm::set_native_installer_media(&id, path);
        drop(running);
        result
    })();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn verify_rom(path: String) -> Result<vm::RomInfo, crate::error::CommandError> {
    let result: Result<_, String> = (|| vm::verify_rom(&path))();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn set_newworld_rom_override(
    id: String,
    path: Option<String>,
    state: State<AppState>,
) -> Result<VmProfile, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        let _running = state.ensure_vm_idle(
            &id,
            "Shut down this Mac before changing its ROM selection.",
            "Wait for startup to finish before changing this Mac's ROM selection.",
        )?;
        set_newworld_rom_override_stopped(&id, path.as_deref())
    })();
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn set_newworld_rom_override_stopped(
    id: &str,
    path: Option<&str>,
) -> Result<VmProfile, String> {
    let _storage = vm::lock_storage(id)?;
    let mut profile = vm::get_profile(id)?;
    if profile.machine_target != "newworld" {
        return Err("ROM source selection is available only for NewWorld Macs.".into());
    }
    profile.rom_override = path.filter(|p| !p.is_empty()).map(String::from);
    // Validate before committing the choice. Returning to automatic cannot strand
    // the Mac with a missing boot-volume ROM; users keep their previous selection on error.
    let binding = resolve_profile_rom(&profile, None)?;
    ram_policy::validate(
        &profile,
        i64::from(profile.ram_mb) * ram_policy::MIB,
        Some(&binding.family),
    )?;
    vm::update_metadata(id, |saved| {
        saved.rom_override = profile.rom_override.clone();
        saved.rom_path = binding.path.clone();
        saved.media_rom = if saved.rom_override.is_none() {
            Some(binding.clone())
        } else {
            None
        };
    })?;
    vm::get_profile(id)
}

#[tauri::command]
pub fn get_target_support(target: String) -> Result<TargetSupport, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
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

        Ok(TargetSupport {
            available: true,
            rom_path: String::new(),
            detail: "Choose universal Mac OS 9.2.2 media. Its own ROM will be read and checked before setup.".to_string(),
        })
    })();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn preflight_newworld_media(
    path: String,
    rom_override: Option<String>,
    system_disk_gib: Option<u32>,
) -> Result<String, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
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
        let rom_source = if rom_override.as_deref().is_some_and(|rom| !rom.is_empty()) {
            "your own ROM file"
        } else {
            "the ROM on this disc"
        };
        Ok(format!(
            "SheepStation will use {} ({}). {}",
            rom_source, binding.family, capacity
        ))
    })();
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn validate_fresh_installer_rom(
    family: &str,
    rom_override: Option<&str>,
) -> Result<(), String> {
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
pub async fn check_system_disk_preformat(
    path: String,
) -> Result<vm::SystemDiskPreformatCheck, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        run_blocking("System disk preformat check", move || {
            Ok(vm::check_system_disk_preformat(&path))
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn run_system_import_preflight(
    source: &str,
    env_vars: &HashMap<String, String>,
) -> Result<(), String> {
    let emulator = find_emulator_binary()?;
    crate::native_launcher::preflight_native_newworld(
        Path::new(&emulator),
        None,
        None,
        None,
        None,
        false,
        Some(source),
        Some(env_vars),
    )
    .map(|_| ())
    .map_err(|detail| match parse_stale_driver_refusal(&detail) {
        Some(refusal) => stale_driver_gui_message(&refusal),
        None => detail,
    })
}

pub(crate) fn preflight_newworld_system_disk_sync(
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
pub async fn preflight_newworld_system_disk(
    path: String,
    rom_override: Option<String>,
) -> Result<vm::ImportPlan, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        run_blocking("System disk preflight", move || {
            preflight_newworld_system_disk_sync(&path, rom_override.as_deref())
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn set_graphics_adapter_stopped(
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
pub(crate) fn apply_graphics_adapter(
    id: &str,
    value: &str,
    remember: Option<bool>,
    state: &AppState,
) -> Result<(), String> {
    let adapter = vm::GraphicsAdapter::parse(value)?;
    let _running = state.ensure_vm_idle(
        id,
        "Shut down this Mac before changing its graphics adapter.",
        "Wait for startup to finish before changing this Mac's graphics adapter.",
    )?;
    let storage = vm::lock_storage(id)?;
    set_graphics_adapter_stopped_with_lock(id, adapter, remember, &storage)?;
    Ok(())
}

#[tauri::command]
pub fn choose_start_graphics(
    id: String,
    adapter: String,
    remember: bool,
    state: State<AppState>,
) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> =
        (|| apply_graphics_adapter(&id, &adapter, Some(remember), &state))();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn update_vm_setting(
    id: String,
    key: String,
    value: String,
    state: State<AppState>,
) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = (|| update_vm_setting_for_state(&id, &key, &value, &state))();
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn reject_spare_mac_capability_setting(key: &str, value: &str) -> Result<(), String> {
    let lower = value.trim().to_ascii_lowercase();
    let refused = match key {
        "allow_mcp_automation"
        | "camera_enabled"
        | "camera"
        | "microphone_enabled"
        | "soundin"
        | "unclassic"
        | "seamless"
        | "extfs" => {
            matches!(lower.as_str(), "true" | "on" | "1" | "yes")
        }
        "camera_device"
        | "cameradevice"
        | "microphone_device"
        | "soundindevice"
        | "soundingain"
        | "ether"
        | "ethernet_adapter"
        | "extfs_root"
        | "printer_dir"
        | "redir"
        | "webview"
        | "webview_profile"
        | "hybrid" => {
            !lower.is_empty() && !matches!(lower.as_str(), "false" | "off" | "0")
        }
        "printer_open_preview" => lower == "true",
        "printer" => lower != "off",
        "sheepssl" | "sheepssl_simplify" => lower != "off",
        "nonet" => lower != "true",
        "noclipboard" => lower != "true",
        "seriala" | "serialb" => {
            let trimmed = value.trim();
            !trimmed.is_empty() && trimmed != "/dev/null"
        }
        _ => false,
    };
    if refused {
        return Err(
            "A disposable Spare Mac keeps host capabilities, networking, clipboard, redirects, and automation disabled."
                .into(),
        );
    }
    Ok(())
}

pub(crate) fn update_vm_setting_for_state(
    id: &str,
    key: &str,
    value: &str,
    state: &AppState,
) -> Result<(), String> {
    if vm::get_profile(id).is_ok_and(|p| p.disposable) {
        reject_spare_mac_capability_setting(key, value)?;
    }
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
            let profile = vm::get_profile(id);
            vm::rename_profile(id, trimmed)?;
            let live_title = match profile {
                Ok(p) => crate::supervisor::vm_window_title_for_profile(
                    &p,
                    &vm::vm_dir_for(id),
                    Some(trimmed),
                ),
                Err(_) => trimmed.to_string(),
            };
            (is_running, live_title)
        };
        if is_running {
            for attempt in 0..5 {
                match with_borrowed_rpc(state, id, |client| client.set_window_title(&live_title)) {
                    Ok(_) => break,
                    Err(err) if RpcOpError::classify(err.as_str()).is_busy() && attempt < 4 => {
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
    if key == "allow_mcp_automation" {
        let enabled = match value {
            "true" => true,
            "false" => false,
            _ => return Err("Allow automation (MCP) must be true or false.".into()),
        };
        vm::update_metadata(id, |vm| vm.allow_mcp_automation = enabled)?;
        if enabled {
            state.mcp.sync_listener(true)?;
        } else {
            let any_other_enabled = vm::list_profiles()
                .iter()
                .any(|p| p.id != id && p.allow_mcp_automation);
            state.mcp.on_vm_disabled(id, any_other_enabled);
        }
        return Ok(());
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
        let running = state.ensure_vm_idle(
            id,
            "Shut down this Mac before changing Hosted OpenGL.",
            "Wait for startup to finish before changing Hosted OpenGL.",
        )?;
        let _storage = vm::lock_storage(id)?;
        let profile = vm::get_profile(id)?;
        if profile.hosted_opengl == enabled {
            return Ok(());
        }
        if enabled {
            require_hosted_opengl_profile(&profile)?;
        }
        let other_running_ids = collect_active_vm_ids(&*running, &state.launches_in_flight, id)?;
        check_disk_not_in_use_by_ids(id, &profile, &other_running_ids)?;
        let binding = resolve_profile_rom(&profile, None)?;
        verify_hosted_opengl_setting(&profile, Some(&binding), enabled)?;
        return vm::update_metadata(id, |vm| vm.hosted_opengl = enabled);
    }
    if key == "graphics_choice_remembered" {
        let remember = match value {
            "true" => true,
            "false" => false,
            _ => return Err("Remember graphics choice must be true or false.".into()),
        };
        let _running = state.ensure_vm_idle(
            id,
            "Shut down this Mac before changing its startup graphics choice.",
            "Wait for startup to finish before changing its startup graphics choice.",
        )?;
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
        let running = state.ensure_vm_idle(
            id,
            "Shut down this Mac before changing Remember PRAM settings.",
            "Wait for startup to finish before changing Remember PRAM settings.",
        )?;
        vm::set_native_nvram(id, on)?;
        drop(running);
        return Ok(());
    }
    if key == "machine_type" {
        let parsed = machine_type::parse_setting(value)?;
        return vm::set_machine_type(id, parsed);
    }
    if key == "machine_capability" {
        let _running = state.ensure_vm_idle(
            id,
            "Shut down this Mac before changing its capability profile.",
            "Wait for startup to finish before changing its capability profile.",
        )?;
        let parsed = machine_capability::parse_setting(value)?;
        return vm::set_machine_capability(id, parsed);
    }
    if key == "system_architecture" {
        // #2871: manifest-owned like Virtual Memory; read at launch, so locked while running.
        let running = state.ensure_vm_idle(
            id,
            "Shut down this Mac before changing its system architecture.",
            "Wait for startup to finish before changing its system architecture.",
        )?;
        let parsed = system_architecture::parse_setting(value)?;
        if parsed.as_deref() == Some(system_architecture::NEWCLASSIC)
            && vm::get_profile(id)?.hosted_opengl
        {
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
        let _running = state.ensure_vm_idle(
            id,
            "Shut down this Mac before changing UnClassic.",
            "Wait for this Mac to finish starting before changing UnClassic.",
        )?;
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
        let running = state.ensure_vm_idle(
            id,
            "Shut down this Mac before changing Virtual Memory.",
            "Wait for startup to finish before changing Virtual Memory.",
        )?;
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
        let _running = state.ensure_vm_idle(
            id,
            "Shut down this Mac before changing its host 3D renderer.",
            "Wait for startup to finish before changing its host 3D renderer.",
        )?;
        let _storage = vm::lock_storage(id)?;
        let profile = vm::get_profile(id)?;
        let resolved_adapter = vm::resolve_graphics_adapter(&profile)?;
        if profile.machine_target != "newworld" || resolved_adapter != vm::GraphicsAdapter::Rage128
        {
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
        let _running = state.ensure_vm_idle(
            id,
            "Shut down this Mac before changing its disk transfer mode.",
            "Wait for startup to finish before changing its disk transfer mode.",
        )?;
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
        let _running = state.ensure_vm_idle(
            id,
            "Shut down this Mac before changing ATI graphics.",
            "Wait for startup to finish before changing ATI graphics.",
        )?;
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
        let _running = state.ensure_vm_idle(
            id,
            "Shut down this Mac before changing disk repair confirmation.",
            "Wait for startup to finish before changing disk repair confirmation.",
        )?;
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
        if !is_running {
            if state
                .launches_in_flight
                .lock()
                .map_err(|e| e.to_string())?
                .contains(id)
            {
                return Err(format!(
                    "Wait for startup to finish before changing {}.",
                    key
                ));
            }
            if state
                .stopped_ops_in_flight
                .lock()
                .map_err(|e| e.to_string())?
                .contains(id)
            {
                return Err(
                    "Wait for the current disk operation on this Mac to finish.".to_string(),
                );
            }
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
        if key == "ethernet_adapter"
            && value == "host-call"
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
        validate_display_setting_combination(key, value, is_r100, None)?;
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
            let bytes = proposed
                .get_int("ramsize")
                .ok_or("Invalid Mac memory size")?;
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
pub fn set_startup_sound(
    id: String,
    path: Option<String>,
    state: State<AppState>,
) -> Result<VmProfile, crate::error::CommandError> {
    let result: Result<_, String> = with_stopped_vm_op(
        &state,
        &id,
        "Shut down this Mac before changing its startup sound.",
        "Wait for startup to finish before changing its startup sound.",
        "Wait for the current disk operation on this Mac to finish before changing its startup sound.",
        |vm_id| vm::set_startup_sound(vm_id, path.as_deref()),
    );
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn use_default_startup_sound(
    id: String,
    state: State<AppState>,
) -> Result<VmProfile, crate::error::CommandError> {
    let result: Result<_, String> = with_stopped_vm_op(
        &state,
        &id,
        "Shut down this Mac before changing its startup sound.",
        "Wait for startup to finish before changing its startup sound.",
        "Wait for the current disk operation on this Mac to finish before changing its startup sound.",
        vm::use_default_startup_sound,
    );
    result.map_err(crate::error::CommandError::from)
}

/// Start the engine, and record it on a new Mac when the engine could not be started. A Mac that is
/// only busy keeps its first start pending, as it does when the engine itself finds the disk busy.
#[allow(clippy::too_many_arguments)]
pub(crate) fn spawn_and_record_refusal(
    id: &str,
    env_vars: Option<HashMap<String, String>>,
    inspector: &Arc<Mutex<HashMap<String, VmInspectorState>>>,
    other_running_ids: &[String],
    app: Option<tauri::AppHandle>,
    next_run_id: &Arc<AtomicU64>,
    companion: Option<unclassic_mac::Session>,
    skip_unclassic_disk: bool,
) -> Result<RunningVm, String> {
    if vm::get_profile(id)?.newworld_boot_role.as_deref() == Some(vm::NEWWORLD_BOOT_TARGET_FAILED) {
        vm::retry_native_target_boot(id)?;
    }
    spawn_vm_with_companion_and_ids(
        id,
        LaunchEnv::Boot(env_vars),
        inspector,
        other_running_ids,
        app,
        next_run_id,
        companion,
        skip_unclassic_disk,
    )
    .map_err(|detail| {
        if refused_because_busy(&detail) {
            return detail;
        }
        match vm::fail_native_target_boot(id, &format!("Target validation could not start: {detail}")) {
            Ok(_) => detail,
            Err(save_error) => format!("{detail}. Target validation metadata could not be recorded: {save_error}"),
        }
    })
}

#[tauri::command]
pub async fn launch_vm(
    id: String,
    env_vars: Option<std::collections::HashMap<String, String>>,
    skip_unclassic_disk: Option<bool>,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<u64, crate::error::CommandError> {
    let result: Result<_, String> = async move {
    // A cold Linux boot or preflight subprocess spawn must not hold up the UI or other running Macs.
    // Hold a per-Mac launch reservation across `unclassic_mac::prepare` and `spawn_vm` until
    // `running.insert` completes (or any error unwinds), releasing `state.running` before blocking
    // work and re-acquiring it only briefly to insert `rv`.
    let _launch_guard = LaunchReservationGuard::acquire(&state, &id)?;
    let profile = vm::get_profile(&id)?;
    if profile.disposable && unclassic_mac::selected(&profile).is_some() {
        return Err("A disposable Spare Mac cannot start with UnClassic.".into());
    }
    if let Some(vars) = &env_vars {
        super::launch_env::validate(vars, &profile.machine_target)?;
    }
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
        collect_active_vm_ids(&*running, &state.launches_in_flight, &id)?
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
        spawn_and_record_refusal(
            &id_for_spawn,
            env_vars,
            &inspector,
            &other_running_ids,
            Some(app_for_spawn),
            &next_run_id,
            companion,
            skip_disk,
        )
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
    let current_running_ids = match collect_active_vm_ids(&*running, &state.launches_in_flight, &id) {
        Ok(ids) => ids,
        Err(err) => {
            drop(running);
            stop_uninserted_running_vm(Some(&id), rv);
            return Err(err);
        }
    };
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
    }.await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn hide_vm_window(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "Hide window RPC", move |s| {
            hide_vm_window_for_state(&id, s)
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn show_vm_window(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        let pid = run_blocking_state(app.clone(), "Show Mac window RPC", move |s| {
            raise_vm_window_for_state(&id, None, s)
        })
        .await?;
        activate_macos_process_pid_on_main_thread(&app, pid).await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn activate_host_app_macos() -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = (|| activate_macos_process_pid(std::process::id()))();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn sync_vm_sdl3_chrome(
    id: String,
    state_json: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "Sync SDL3 chrome RPC", move |s| {
            if let Ok(mut gs) = s.guest_settings_state.lock() {
                gs.update_live_from_chrome_json(&id, &state_json);
            }
            let result = match with_borrowed_rpc(s, &id, |client| client.sync_chrome(&state_json))?
            {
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
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn raise_vm_window(
    id: String,
    activation_token: Option<String>,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        let pid = run_blocking_state(app.clone(), "Raise Mac window RPC", move |s| {
            raise_vm_window_for_state(&id, activation_token.as_deref(), s)
        })
        .await?;
        activate_macos_process_pid_on_main_thread(&app, pid).await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn capture_vm_console_screenshot(
    id: String,
    state: State<AppState>,
) -> Result<String, crate::error::CommandError> {
    capture_png(&id, &state)
        .map(|png| png_data_url(&png))
        .map_err(crate::error::CommandError::from)
}

/// Save a picture of this Mac's screen in the Pictures folder and return it for the Mac list.
#[tauri::command]
pub async fn save_vm_screenshot(
    id: String,
    app: tauri::AppHandle,
) -> Result<String, crate::error::CommandError> {
    run_blocking_state(app, "Screenshot", move |state| {
        let name = vm::get_profile(&id)?.name;
        let png = capture_png(&id, state)?;
        let dir = sheepstation_core::screenshot::default_dir()
            .ok_or("This computer has no Pictures folder to save in.")?;
        sheepstation_core::screenshot::save(
            &dir,
            &name,
            &sheepstation_core::screenshot::local_stamp(),
            &png,
        )?;
        Ok(png_data_url(&png))
    })
    .await
    .map_err(crate::error::CommandError::from)
}

fn png_data_url(png: &[u8]) -> String {
    format!("data:image/png;base64,{}", base64_encode(png))
}

fn capture_png(id: &str, state: &AppState) -> Result<Vec<u8>, String> {
    let session = {
        let running = state.running.lock().map_err(|e| e.to_string())?;
        let vm = running.get(id).ok_or("That Mac is not running")?;
        if vm.console_transport != vm::ConsoleTransport::Sdl3 {
            return Err(
                "Native console frame capture requires SDL3 console transport.".to_string(),
            );
        }
        u32::try_from(vm.run_id.load(Ordering::Acquire))
            .unwrap_or(1)
            .max(1)
    };
    capture_sdl3_console_screenshot_from_vm_dir(&vm::vm_dir_for(id), session)
}

#[tauri::command]
pub async fn set_vm_window_title(
    id: String,
    title: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(
            app,
            "Set window title RPC",
            move |s| match with_borrowed_rpc(s, &id, |client| client.set_window_title(&title))? {
                Some(()) => Ok(()),
                None => Err("That Mac is not running".to_string()),
            },
        )
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn set_vm_host_audio_quiet(
    id: String,
    quiet: bool,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "Host audio quiet RPC", move |s| {
            if let Ok(mut gs) = s.guest_settings_state.lock() {
                gs.set_host_muted(&id, quiet);
            }
            let result =
                match with_borrowed_rpc(s, &id, |client| client.set_host_audio_quiet(quiet))? {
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
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn set_vm_sleep(
    id: String,
    sleeping: bool,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<bool, crate::error::CommandError> {
    let result: Result<_, String> = async move {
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
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn get_vm_sleep(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<bool, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "Get Mac sleep RPC", move |s| match with_borrowed_rpc(
            s,
            &id,
            |client| client.get_vm_sleep(),
        )? {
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
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn get_sleeping_vms(state: State<AppState>) -> Vec<String> {
    state
        .sleeping_vm_ids
        .lock()
        .map(|guard| guard.iter().cloned().collect())
        .unwrap_or_default()
}

#[tauri::command]
pub async fn get_vm_window_frame(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<rpc_client::WindowFrame, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "Get window frame RPC", move |s| {
            console_with_admission(s, &id, wait_for_display_rpc, |client| {
                client.get_window_frame()
            })
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn set_vm_window_frame(
    id: String,
    x: i32,
    y: i32,
    width: i32,
    height: i32,
    set_pos: bool,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = async move {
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
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn set_vm_fullscreen(
    id: String,
    want: Option<bool>,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        let app_for_emit = app.clone();
        run_blocking_state(app, "Set fullscreen RPC", move |s| match with_borrowed_rpc(
            s,
            &id,
            |client| client.set_fullscreen(want),
        )? {
            Some(()) => {
                emit_sdl3_window_frame_changed(&app_for_emit, &id);
                Ok(())
            }
            None => Err("That Mac is not running".to_string()),
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn set_vm_seamless_for_state(
    id: &str,
    want: Option<bool>,
    state: &AppState,
) -> Result<bool, String> {
    if vm::get_profile(id)?.disposable {
        return Err("Seamless mode stays disabled on a disposable Spare Mac.".into());
    }
    match with_borrowed_rpc(state, id, |client| client.set_seamless(want))? {
        Some(active) => Ok(active),
        None => Err("That Mac is not running".to_string()),
    }
}

pub async fn set_vm_seamless_impl(
    id: String,
    want: Option<bool>,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<bool, crate::error::CommandError> {
    let _ = &state;
    let app_for_emit = app.clone();
    let result: Result<bool, String> = run_blocking_state(
        app,
        "Set seamless mode RPC",
        move |s| {
            let active = set_vm_seamless_for_state(&id, want, s)?;
            emit_sdl3_window_frame_changed(&app_for_emit, &id);
            Ok(active)
        },
    )
    .await;
    result.map_err(crate::error::CommandError::from)
}

pub async fn get_vm_seamless_impl(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<bool, crate::error::CommandError> {
    let _ = &state;
    let result: Result<bool, String> =
        run_blocking_state(
            app,
            "Get seamless mode RPC",
            move |s| match with_borrowed_rpc(s, &id, |client| client.get_seamless())? {
                Some(active) => Ok(active),
                None => Err("That Mac is not running".to_string()),
            },
        )
        .await;
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn read_vm_screenshot_for_id(id: &str) -> Result<Option<String>, String> {
    vm::require_plain_vm_id(id)?;
    let vm_dir = vm::vm_dir_for(id);
    let screenshot_path = vm_dir.join("screenshot.png");
    let meta = match std::fs::symlink_metadata(&screenshot_path) {
        Ok(meta) => meta,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(None),
        Err(e) => return Err(e.to_string()),
    };
    if meta.file_type().is_symlink() || !meta.file_type().is_file() {
        return Err("Refusing non-regular screenshot file.".to_string());
    }
    let mut opts = std::fs::OpenOptions::new();
    opts.read(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        opts.custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC);
    }
    let mut file = opts.open(&screenshot_path).map_err(|e| e.to_string())?;
    let mut data = Vec::new();
    file.read_to_end(&mut data).map_err(|e| e.to_string())?;
    let b64 = base64_encode(&data);
    Ok(Some(format!("data:image/png;base64,{}", b64)))
}

#[tauri::command]
pub fn get_vm_screenshot(id: String) -> Result<Option<String>, crate::error::CommandError> {
    read_vm_screenshot_for_id(&id).map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn get_vm_console_transport(
    id: String,
    state: State<AppState>,
) -> Result<VmConsoleTransport, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        let running = state.running.lock().map_err(|e| e.to_string())?;
        let vm = running.get(&id).ok_or("That Mac is not running")?;
        Ok(VmConsoleTransport {
            console_transport: vm.console_transport.as_str().to_string(),
        })
    })();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn request_guest_shutdown(
    id: String,
    state: State<AppState>,
) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = (|| request_guest_shutdown_for_state(&id, &state))();
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn request_guest_shutdown_for_state(id: &str, state: &AppState) -> Result<(), String> {
    let was_sleeping = state
        .sleeping_vm_ids
        .lock()
        .map(|g| g.contains(id))
        .unwrap_or(false);
    if was_sleeping {
        let _ = perform_vm_sleep(None, state, id, false, "shutdown", false);
    }
    let mut running = state.running.lock().map_err(|e| e.to_string())?;
    let vm = running.get_mut(id).ok_or("That Mac is not running")?;
    let pid = if vm.managed_by_sheep {
        // WHY resolve the leased emulator instead of accepting a signal at the
        // sheep wrapper: a live wrapper may still be queued before it has
        // launched the guest. Requiring the published emulator proves there is
        // a real SIGUSR1 consumer; SheepShaver then injects the ADB Power key
        // and lets Classic Mac OS own its dialog, flushes, and final PowerOff.
        // Force stop is the separate SIGTERM path below.
        managed_emulator_pid(id, vm.child.id())?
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
        // Pair this with the emulator's ADB Power and PMU receipts to locate a stalled request.
        eprintln!(
            "[SHUTDOWN] host request sent: emulator_pid={pid} run_id={}",
            vm.run_id.load(Ordering::Acquire)
        );
        if let Ok(mut watch) = vm.shutdown_watch.lock() {
            watch.request(now_unix_ms());
        }
    }
    sent
}

/// #3013: the current run's pending Shut Down, if any. `None` when the Mac is not running or no
/// Shut Down has been requested in this run. The frontend decides from `requestedAtMs` and
/// `stallAfterMs` when to call it not finished; this never stops the Mac.
#[tauri::command]
pub fn get_shutdown_watch(
    id: String,
    state: State<AppState>,
) -> Result<Option<shutdown_watch::ShutdownWatchView>, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        let running = state.running.lock().map_err(|e| e.to_string())?;
        let Some(vm) = running.get(&id) else {
            return Ok(None);
        };
        vm.shutdown_watch
            .lock()
            .map(|watch| watch.view())
            .map_err(|e| e.to_string())
    })();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn request_guest_restart(
    id: String,
    state: State<AppState>,
    app: tauri::AppHandle,
) -> Result<u64, crate::error::CommandError> {
    let had_transient = state
        .running
        .lock()
        .ok()
        .and_then(|running| {
            let rv = running.get(&id)?;
            if rv.os93_companion.is_some() {
                return Some(false);
            }
            let profile = vm::get_profile(&id).ok()?;
            Some(
                rv.transient_disk_attached()
                    .is_some_and(|p| is_transient_sheepstation_disk_path(&p, &profile)),
            )
        })
        .unwrap_or(false);
    let result = request_guest_restart_for_state(&id, &state);
    if result.is_ok() && had_transient {
        let still_attached = state
            .running
            .lock()
            .ok()
            .and_then(|running| running.get(&id).and_then(|rv| rv.transient_disk_attached()));
        let _ = app.emit(
            "transient-disk-changed",
            serde_json::json!({
                "id": id,
                "attached": still_attached.is_some(),
                "path": still_attached,
            }),
        );
    }
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn request_guest_restart_for_state(id: &str, state: &AppState) -> Result<u64, String> {
    let was_sleeping = state
        .sleeping_vm_ids
        .lock()
        .map(|g| g.contains(id))
        .unwrap_or(false);
    if was_sleeping {
        let _ = perform_vm_sleep(None, state, id, false, "restart", false);
    }
    let should_detach_transient = {
        let running = state.running.lock().map_err(|e| e.to_string())?;
        let vm = running.get(id).ok_or("That Mac is not running")?;
        let profile = vm::get_profile(id)?;
        let architecture = system_architecture::effective(&profile);
        guest_restart_refusal(vm.managed_by_sheep, architecture)?;
        vm.os93_companion.is_none()
            && vm
                .transient_disk_attached()
                .is_some_and(|path| is_transient_sheepstation_disk_path(&path, &profile))
    };
    if should_detach_transient {
        // Planned-Restart detach: DiskResetGuestDriverState clears guest driver state across
        // same-PID Restart without detaching host .Disk descriptors. Refuse Restart on fBsyErr
        // (-47) rather than force-ejecting or orphaning the descriptor.
        let _ = detach_transient_disk_path_for_state(id, state)?;
    }
    let mut running = state.running.lock().map_err(|e| e.to_string())?;
    let vm = running.get_mut(id).ok_or("That Mac is not running")?;
    let profile = vm::get_profile(id)?;
    let architecture = system_architecture::effective(&profile);
    guest_restart_refusal(vm.managed_by_sheep, architecture)?;
    if vm.os93_companion.is_none()
        && vm
            .transient_disk_attached()
            .is_some_and(|path| is_transient_sheepstation_disk_path(&path, &profile))
    {
        return Err(
            "Detach the SheepStation Disc before restarting this Mac.".into(),
        );
    }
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

/// How long a Force Stop waits after SIGTERM before it sends SIGKILL.
///
/// WHY a bound at all: the engine treats every SIGTERM as a request to unwind and run its normal
/// teardown (`nvram_native_wire.cpp`), so an engine that cannot unwind never exits by itself.
/// WHY 15 s: it is the window RC3's `ss-slot-boot.sh` gave the same teardown (`DUMP_GRACE`) before
/// its own KILL. Shorter would cut off the NVRAM drain of an engine that is still stopping.
pub(crate) const FORCE_STOP_KILL_GRACE: std::time::Duration = std::time::Duration::from_secs(15);

/// The one child a Force Stop may still have to kill.
///
/// `child` is the `RunningVm::run_id` allocation, compared by address. Each launch makes a new one
/// and an in-place Restart only changes the number inside it, so it names the supervised child: a
/// Restart does not cancel the kill, and a Mac started again is never hit, even if macOS gave the
/// new process the old PID.
#[derive(Debug)]
pub(crate) struct ForceStopEscalation {
    id: String,
    child: Arc<AtomicU64>,
}

impl ForceStopEscalation {
    /// Wait out `grace`, then kill the child if it is still the supervised one. Blocks the calling
    /// thread, but holds `state.running` only for the final check and signal.
    pub(crate) fn run(self, state: &AppState, grace: std::time::Duration) {
        std::thread::sleep(grace);
        let reaped_threads = {
            let mut running = state.running.lock().unwrap_or_else(|e| e.into_inner());
            // Retire exited children first, as the quit escalation does. An entry that is still
            // here holds a child nobody has reaped, so its PID cannot have been reused.
            let (_, threads) = refresh_running_vms_collecting(&mut running, &state.inspector);
            if let Some(vm) = running.get_mut(&self.id) {
                if Arc::ptr_eq(&vm.run_id, &self.child) {
                    eprintln!(
                        "[LIFECYCLE] '{}' ignored Force Stop for {}s; sending SIGKILL to run {}",
                        self.id,
                        grace.as_secs(),
                        self.child.load(Ordering::Acquire)
                    );
                    send_quit_signal_to_vm(Some(&self.id), vm, true);
                }
            }
            threads
        };
        join_reaped_threads(reaped_threads);
    }
}

/// Send SIGTERM and hand `start` the escalation to run in the background, unless an earlier Force
/// Stop of this same child already has one pending.
pub(crate) fn force_stop_vm_for_state(
    id: &str,
    state: &AppState,
    start: impl FnOnce(ForceStopEscalation),
) -> Result<(), String> {
    let signal_result = {
        let mut running = state.running.lock().map_err(|e| e.to_string())?;
        let vm = running.get_mut(id).ok_or("That Mac is not running")?;
        if let Some(sound) = vm.startup_sound.as_mut() {
            sound.stop();
        }
        // The app launches the emulator directly in its own process group, so no wrapper outlives
        // this signal to escalate it: `ForceStopEscalation` does that. Signaling the whole group
        // keeps descendants from surviving if the emulator dies first.
        #[cfg(unix)]
        let sent = send_signal_to_vm_process_tree(
            Some(id),
            vm.managed_by_sheep,
            vm.child.id(),
            libc::SIGTERM,
            "force stop this Mac",
        );
        #[cfg(not(unix))]
        let sent = send_vm_signal(vm.child.id(), 0, "force stop this Mac");
        sent.map(|()| {
            // Lock ordering: `running` before `inspector`, as in `refresh_running_vms_collecting`.
            let mut states = state.inspector.lock().unwrap_or_else(|e| e.into_inner());
            let already_pending = states
                .entry(id.to_string())
                .or_default()
                .force_stopped_child
                .replace(Arc::clone(&vm.run_id))
                .is_some_and(|earlier| Arc::ptr_eq(&earlier, &vm.run_id));
            (!already_pending).then(|| ForceStopEscalation {
                id: id.to_string(),
                child: Arc::clone(&vm.run_id),
            })
        })
    };
    // WHY before the MCP cleanup: that can block for seconds on a hung engine, which is exactly the
    // engine that needs the kill, so the grace period must already be running.
    let signal_result = signal_result.map(|escalation| {
        if let Some(escalation) = escalation {
            start(escalation);
        }
    });
    // WHY: drop `state.running` before notifying MCP. Its cleanup thread re-locks `state.running`
    // (`backend.sync_chrome_indicator` -> `with_borrowed_rpc`), so holding it here would make this
    // call sit out the cleanup's bounded wait. Signaling before dropping keeps `vm.child` pinned
    // against PID reuse.
    state.mcp.on_vm_stopped_or_restarted(id);
    state.mcp_frame_tracker.clear(id);
    signal_result
}

/// Force Stop as every product path must use it: SIGTERM now, SIGKILL later from a background
/// thread if the run ignored it. Returns as soon as SIGTERM is sent.
pub(crate) fn force_stop_vm_escalating(
    id: &str,
    app: &tauri::AppHandle,
    state: &AppState,
) -> Result<(), String> {
    force_stop_vm_for_state(id, state, |escalation| {
        let app = app.clone();
        if let Err(error) = std::thread::Builder::new()
            .name("force-stop-escalation".into())
            .spawn(move || escalation.run(&app.state::<AppState>(), FORCE_STOP_KILL_GRACE))
        {
            // SIGTERM did go out. Forget the pending mark so another Force Stop can try again.
            eprintln!("[LIFECYCLE] no force-stop escalation for '{id}': {error}");
            let mut states = state.inspector.lock().unwrap_or_else(|e| e.into_inner());
            states.entry(id.to_string()).or_default().force_stopped_child = None;
        }
    })
}

#[tauri::command]
pub fn force_stop_vm(
    id: String,
    app: tauri::AppHandle,
    state: State<AppState>,
) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = (|| force_stop_vm_escalating(&id, &app, &state))();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn get_running_vms(app: tauri::AppHandle, state: State<AppState>) -> Vec<String> {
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

/// The display time and unique supervisor generation of each supervised Mac, keyed by VM id.
///
/// Separate from `get_running_vms` so its shape stays a plain list of ids: every window polls that
/// one, and only the Library displays elapsed time.
#[tauri::command]
pub fn get_vm_launch_times(state: State<AppState>) -> HashMap<String, VmLaunchInfo> {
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

#[tauri::command]
pub fn get_machine_type_status(
    id: String,
    state: State<AppState>,
) -> Result<MachineTypeStatus, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        let profile = vm::get_profile(&id)?;
        let has_battery = machine_type::host_has_internal_battery();
        let configured = machine_type::configured(&profile).to_string();
        let effective_next_start =
            machine_type::resolve_for_startup(&profile, has_battery).to_string();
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
    })();
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn get_machine_capability_status_for_state(
    id: &str,
    state: &AppState,
) -> Result<machine_capability::MachineCapabilityStatus, String> {
    let profile = vm::get_profile(id)?;
    let running_as = {
        let running = state.running.lock().map_err(|e| e.to_string())?;
        running
            .get(id)
            .and_then(|vm| vm.resolved_machine_capability.clone())
    };
    Ok(machine_capability::status_for(&profile, running_as))
}

#[tauri::command]
pub fn get_machine_capability_status(
    id: String,
    state: State<AppState>,
) -> Result<machine_capability::MachineCapabilityStatus, crate::error::CommandError> {
    get_machine_capability_status_for_state(&id, &state).map_err(crate::error::CommandError::from)
}

/// Status belongs only to the currently supervised run. A stopped run's receipt remains in its
/// log, rather than being allowed to describe a later restart.
#[tauri::command]
pub fn get_guest_vm_runtime_status(
    id: String,
    state: State<AppState>,
) -> Result<Option<GuestVmRuntimeStatus>, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        let running = state.running.lock().map_err(|e| e.to_string())?;
        let Some(vm) = running.get(&id) else {
            return Ok(None);
        };
        vm.guest_vm_runtime_status
            .lock()
            .map(|status| Some(status.clone()))
            .map_err(|e| e.to_string())
    })();
    result.map_err(crate::error::CommandError::from)
}

/// The launch-queue state of the currently supervised run, for a Console that opened after the
/// `launch-queue` event fired. `None` when the Mac is not running.
#[tauri::command]
pub fn get_launch_queue_state(
    id: String,
    state: State<AppState>,
) -> Result<Option<LaunchQueueState>, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        let running = state.running.lock().map_err(|e| e.to_string())?;
        let Some(vm) = running.get(&id) else {
            return Ok(None);
        };
        vm.launch_queue
            .lock()
            .map(|q| Some(q.clone()))
            .map_err(|e| e.to_string())
    })();
    result.map_err(crate::error::CommandError::from)
}

/// #2979: the launcher's last report when this Mac's last launch stopped because its
/// boot-admission wait ran out, else `None`. Read by the Library and Console when they see the
/// Mac stop, so the refusal gets its own message instead of a plain "stopped".
#[tauri::command]
pub fn get_launch_admission_timeout(
    id: String,
    state: State<AppState>,
) -> Option<LaunchQueueState> {
    state
        .inspector
        .lock()
        .ok()?
        .get(&id)?
        .admission_timeout
        .clone()
}

#[tauri::command]
pub fn get_quit_blocking_vm_ids(state: State<AppState>) -> Vec<String> {
    active_running_vm_ids_for_quit(&state)
}

#[tauri::command]
pub fn take_pending_app_quit(state: State<AppState>) -> bool {
    state.library_ready.store(true, Ordering::Release);
    state.pending_app_quit.swap(false, Ordering::AcqRel)
}

#[tauri::command]
pub async fn confirm_app_quit(
    confirmed_running_ids: Vec<String>,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = async move {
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
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn get_ram_policy(id: String) -> Result<ram_policy::RamPolicyDto, CommandError> {
    let profile = vm::get_profile(&id).map_err(CommandError::from)?;
    let rom_family = profile.media_rom.as_ref().map(|rom| rom.family.as_str());
    Ok(ram_policy::evaluate_ram_policy(&profile, rom_family))
}

#[tauri::command]
pub fn get_system_architecture_policy(
    id: String,
    is_running: Option<bool>,
    state: State<AppState>,
) -> Result<system_architecture::SystemArchitecturePolicyDto, CommandError> {
    let profile = vm::get_profile(&id).map_err(CommandError::from)?;
    let running = match is_running {
        Some(flag) => flag,
        None => state
            .running
            .lock()
            .map(|r| r.contains_key(&id))
            .unwrap_or(false),
    };
    Ok(system_architecture::evaluate_policy(&profile, running))
}

#[tauri::command]
pub fn get_vm_policies(
    id: String,
    is_running: Option<bool>,
    state: State<AppState>,
) -> Result<ram_policy::VmPoliciesDto, CommandError> {
    let profile = vm::get_profile(&id).map_err(CommandError::from)?;
    let running = match is_running {
        Some(flag) => flag,
        None => state
            .running
            .lock()
            .map(|r| r.contains_key(&id))
            .unwrap_or(false),
    };
    Ok(ram_policy::evaluate_vm_policies(&profile, running))
}
