#![allow(unused_imports, dead_code)]
use crate::boot_admission::LaunchQueueState;
use crate::commands::{lifecycle::*, menus::*, optical::*, snapshots::*, staging::*, volumes::*};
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

pub(crate) fn rpc_set_input_lockout_for_state(
    id: &str,
    enabled: bool,
    state: &AppState,
) -> Result<(), String> {
    match with_borrowed_rpc(state, id, |client| {
        client.invoke_int32(
            rpc_client::METHOD_INPUT_LOCKOUT,
            if enabled { 1 } else { 0 },
        )
    })? {
        Some(()) => Ok(()),
        None => Err("That Mac is not running".to_string()),
    }
}

#[tauri::command]
pub async fn rpc_set_input_lockout(
    id: String,
    enabled: bool,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "Input lockout RPC", move |s| {
            rpc_set_input_lockout_for_state(&id, enabled, s)
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn rpc_set_mouse_grab_for_state(
    id: &str,
    enabled: bool,
    state: &AppState,
) -> Result<(), String> {
    // Wait out brief background RPC borrows (such as sync_vm_sdl3_chrome fired right after
    // toggling grab, or periodic front-app polls) instead of rejecting Release Input as busy.
    // console_with_admission caps waiting at 12 x 25 ms (300 ms).
    console_with_admission(state, id, wait_for_display_rpc, |client| {
        client.invoke_int32(rpc_client::METHOD_MOUSE_GRAB, if enabled { 1 } else { 0 })
    })
}

#[tauri::command]
pub async fn rpc_set_mouse_grab(
    id: String,
    enabled: bool,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "Mouse grab RPC", move |s| {
            rpc_set_mouse_grab_for_state(&id, enabled, s)
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn rpc_set_frameskip_for_state(
    id: &str,
    value: i32,
    state: &AppState,
) -> Result<(), String> {
    match with_borrowed_rpc(state, id, |client| {
        client.invoke_int32(rpc_client::METHOD_FRAMESKIP, value)
    })? {
        Some(()) => Ok(()),
        None => Err("That Mac is not running".to_string()),
    }
}

#[tauri::command]
pub async fn rpc_set_frameskip(
    id: String,
    value: i32,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "Frameskip RPC", move |s| {
            rpc_set_frameskip_for_state(&id, value, s)
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn rpc_set_cpu_speed_for_state(
    id: &str,
    percent: i32,
    state: &AppState,
) -> Result<(), String> {
    if !(1..=100).contains(&percent) {
        return Err("CPU speed limit must be between 1% and 100%.".to_string());
    }
    match with_borrowed_rpc(state, id, |client| client.set_cpu_speed(percent))? {
        Some(()) => Ok(()),
        None => Err("That Mac is not running".to_string()),
    }
}

#[tauri::command]
pub async fn rpc_set_cpu_speed(
    id: String,
    percent: i32,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "CPU speed RPC", move |s| {
            rpc_set_cpu_speed_for_state(&id, percent, s)
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn rpc_get_string_for_state(
    id: &str,
    state: &AppState,
    method: i32,
) -> Result<String, String> {
    match with_borrowed_rpc(state, id, |client| client.invoke_get_string(method))? {
        Some(value) => Ok(value),
        None => Err("That Mac is not running".to_string()),
    }
}

pub(crate) fn rpc_get_stats_for_state(id: &str, state: &AppState) -> Result<String, String> {
    // The Console samples presentation counters on both sides of a drag.
    console_with_admission(state, id, wait_for_display_rpc, |client| {
        client.invoke_get_string(rpc_client::METHOD_GET_STATS)
    })
}

#[tauri::command]
pub async fn rpc_get_stats(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<String, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "Stats RPC", move |s| rpc_get_stats_for_state(&id, s)).await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn rpc_display_resize_for_state(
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
    let reply = console_with_admission(state, id, wait_for_display_rpc, |client| {
        client.display_resize(action, ticket, width, height)
    })?;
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

pub(crate) fn wait_for_display_rpc() {
    std::thread::sleep(std::time::Duration::from_millis(25));
}

// UI-test input shares this connection with display reads. Waiting here
// keeps contention in measured drag time without replaying a button edge.
pub(crate) fn console_with_admission<T>(
    state: &AppState,
    id: &str,
    mut wait: impl FnMut(),
    mut dispatch: impl FnMut(&mut rpc_client::RpcClient) -> Result<T, String>,
) -> Result<T, String> {
    let mut owner = None;
    let mut remaining = 12;
    loop {
        let mut occupied = false;
        let result = with_checked_rpc(
            state,
            id,
            |vm| {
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
            },
            &mut dispatch,
        );
        if !occupied {
            return result?.ok_or_else(|| "That Mac is not running".to_string());
        }
        remaining -= 1;
        wait();
    }
}

#[tauri::command]
pub async fn rpc_display_resize(
    id: String,
    action: i32,
    ticket: u32,
    width: i32,
    height: i32,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<String, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "Display resize RPC", move |s| {
            rpc_display_resize_for_state(&id, action, ticket, width, height, s)
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn rpc_dump_registers_for_state(id: &str, state: &AppState) -> Result<String, String> {
    rpc_get_string_for_state(id, state, rpc_client::METHOD_DUMP_REGISTERS)
}

#[tauri::command]
pub async fn rpc_dump_registers(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<String, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "Dump registers RPC", move |s| {
            rpc_dump_registers_for_state(&id, s)
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn rpc_read_memory_for_state(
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
pub async fn rpc_read_memory(
    id: String,
    addr: u32,
    len: u32,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<String, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "Read memory RPC", move |s| {
            rpc_read_memory_for_state(&id, addr, len, s)
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

pub(crate) const MAX_PROFILE_SESSION_BYTES: usize = 32 * 1024 * 1024;
pub(crate) const MAX_READ_FILE_BYTES: u64 = 32 * 1024 * 1024;
pub(crate) static PROFILE_SESSION_SEQ: AtomicU64 = AtomicU64::new(0);
/// Inspector capability window labels (`inspector` or `inspector-*` in `capabilities/inspector.json`).
/// Prevents non-inspector windows from invoking inspector-only file commands.
pub(crate) fn is_inspector_window_label(label: &str) -> bool {
    label == "inspector" || label.starts_with("inspector-")
}

/// App-owned directory for saved Inspector profiling sessions, placed beside `developer-tools`
/// and `staged` so acceptance/test library overrides isolate sessions from user data.
pub(crate) fn profile_sessions_dir() -> Result<std::path::PathBuf, String> {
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
            std::fs::create_dir_all(&root).map_err(|err| {
                format!(
                    "Cannot create SheepStation configuration directory: {}",
                    err
                )
            })?;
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
                    return Err(format!(
                        "Cannot create profile sessions directory: {}",
                        create_err
                    ));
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
pub(crate) fn save_profile_session_to_dir(
    dir: &Path,
    session: &str,
) -> Result<std::path::PathBuf, String> {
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
    let filename = format!(
        "session-{}-{}-{}.sheepshaver-profile",
        ts,
        std::process::id(),
        seq
    );
    let path = dir.join(&filename);
    let mut opts = std::fs::OpenOptions::new();
    opts.write(true).create_new(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        opts.mode(0o600);
        opts.custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC);
    }
    let mut file = opts
        .open(&path)
        .map_err(|e| format!("Save failed: {}", e))?;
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
pub(crate) fn read_scoped_inspector_file(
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
    let leaf_meta =
        std::fs::symlink_metadata(path).map_err(|e| format!("Cannot read file: {}", e))?;
    if leaf_meta.file_type().is_symlink() {
        return Err("Refusing to read symbolic link".to_string());
    }
    if !leaf_meta.is_file() {
        return Err("Target is not a regular file".to_string());
    }
    let parent = path
        .parent()
        .ok_or_else(|| "Invalid file path".to_string())?;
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
    let file = opts
        .open(path)
        .map_err(|e| format!("Cannot read file: {}", e))?;
    let meta = file
        .metadata()
        .map_err(|e| format!("Cannot read file: {}", e))?;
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
pub fn read_file_contents(
    window: tauri::WebviewWindow,
    path: String,
) -> Result<String, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        if !is_inspector_window_label(window.label()) {
            return Err(
                "Reading Inspector files is only permitted from an Inspector window.".to_string(),
            );
        }
        if !get_developer_tools() {
            return Err("Inspector file access requires Expert mode (App Settings).".to_string());
        }
        let sessions_dir = profile_sessions_dir()?;
        let allowed_roots = vec![sessions_dir, vm::vm_library_path()];
        read_scoped_inspector_file(Path::new(&path), &allowed_roots, MAX_READ_FILE_BYTES)
    })();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn save_profile_session(
    window: tauri::WebviewWindow,
    session: String,
) -> Result<String, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        if !is_inspector_window_label(window.label()) {
            return Err(
                "Saving profile sessions is only permitted from an Inspector window.".to_string(),
            );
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
    })();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn rpc_get_profile(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<String, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "Profile RPC", move |s| {
            rpc_get_string_for_state(&id, s, rpc_client::METHOD_GET_PROFILE)
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn rpc_get_fallbacks(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<String, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "Fallbacks RPC", move |s| {
            rpc_get_string_for_state(&id, s, rpc_client::METHOD_GET_FALLBACKS)
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn rpc_get_opcode_mix(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<String, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "Opcode mix RPC", move |s| {
            rpc_get_string_for_state(&id, s, rpc_client::METHOD_GET_OPCODE_MIX)
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn rpc_get_heatmap(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<String, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "Heatmap RPC", move |s| {
            rpc_get_string_for_state(&id, s, rpc_client::METHOD_GET_HEATMAP)
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn rpc_get_timing(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<String, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "Timing RPC", move |s| {
            rpc_get_string_for_state(&id, s, rpc_client::METHOD_GET_TIMING)
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

pub(crate) fn rpc_ui_snapshot_for_state(id: &str, state: &AppState) -> Result<String, String> {
    // Borrow the persistent RPC client so state.running is unlocked during the
    // blocking UDS round-trip (the emulator mailbox wait can take up to 1s).
    rpc_get_string_for_state(id, state, rpc_client::METHOD_UI_SNAPSHOT)
}

#[tauri::command]
pub async fn rpc_ui_snapshot(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<String, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "UI snapshot RPC", move |s| {
            rpc_ui_snapshot_for_state(&id, s)
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn get_vm_inspector(
    id: String,
    state: State<AppState>,
) -> Result<VmInspectorState, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        let map = state.inspector.lock().map_err(|e| e.to_string())?;
        Ok(map.get(&id).cloned().unwrap_or_default())
    })();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn get_vde_launch_report(
    id: String,
    state: State<AppState>,
) -> Result<Option<vde_setup::LaunchReport>, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        let map = state.inspector.lock().map_err(|e| e.to_string())?;
        Ok(map.get(&id).and_then(|vm| vm.vde_launch.clone()))
    })();
    result.map_err(crate::error::CommandError::from)
}

/// Host and app facts shared by the bug-report ZIP and the copied summary.
fn bug_report_environment() -> String {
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
    env_info
}

/// The text **Copy Summary** puts on the clipboard. Reads the saved profile only: no logs,
/// screenshots or files are touched.
#[tauri::command]
pub fn bug_report_summary(id: String) -> Result<String, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        vm::require_plain_vm_id(&id)?;
        Ok(bug_report::summary(
            &bug_report_environment(),
            dirs::home_dir().as_deref(),
            &vm::get_profile(&id)?,
        ))
    })();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn generate_bug_report(
    id: String,
    ui_screenshot_b64: Option<String>,
    state: State<AppState>,
) -> Result<String, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        vm::require_plain_vm_id(&id)?;
        let vm_dir = vm::vm_dir_for(&id);
        // Capture a fresh live SDL3 console screenshot before packaging when running in SDL3 mode,
        // so the report includes the current guest screen without depending on the 10s thumbnail timer.
        let sdl3_session = state.running.lock().ok().and_then(|running| {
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
        let inspector = state
            .inspector
            .lock()
            .ok()
            .and_then(|map| map.get(&id).map(serde_json::to_value))
            .transpose()
            .map_err(|e| e.to_string())?;
        let ui_screenshot = ui_screenshot_b64
            .as_deref()
            .and_then(|value| value.strip_prefix("data:image/png;base64,"))
            .and_then(|value| base64_decode(value).ok());

        let env_info = bug_report_environment();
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
        let zip_file = std::fs::OpenOptions::new()
            .write(true)
            .create_new(true)
            .open(&zip_path)
            .map_err(|e| e.to_string())?;
        if let Err(error) = report.write_zip(zip_file) {
            let _ = std::fs::remove_file(&zip_path);
            return Err(error.to_string());
        }
        Ok(zip_path.to_string_lossy().to_string())
    })();
    result.map_err(crate::error::CommandError::from)
}
