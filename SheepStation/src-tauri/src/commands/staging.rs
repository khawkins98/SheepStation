#![allow(unused_imports, dead_code)]
use crate::boot_admission::LaunchQueueState;
use crate::commands::{lifecycle::*, menus::*, optical::*, rpc::*, snapshots::*, volumes::*};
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
    newclassic_snapshot, nvram_cli, nvram_ownership, nvram_reset, prefs, printer, python_runtime,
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

pub(crate) fn software_update_offers_for_state(
    state: &AppState,
) -> Vec<software_update::ScheduleOffer> {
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
pub async fn software_update_offers(app: tauri::AppHandle) -> Vec<software_update::ScheduleOffer> {
    tauri::async_runtime::spawn_blocking(move || {
        let app_state = app.state::<AppState>();
        software_update_offers_for_state(&app_state)
    })
    .await
    .unwrap_or_default()
}

pub(crate) fn apply_software_update_offer_for_state(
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
pub async fn apply_software_update_offer(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<software_update::ScheduleReceipt, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let _ = &state;
        run_blocking_state(app, "Software Update setting", move |s| {
            apply_software_update_offer_for_state(&id, s)
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn defer_software_update_offer(
    id: String,
    state: State<AppState>,
) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        state
            .su_offer_deferred
            .lock()
            .map_err(|e| e.to_string())?
            .insert(id);
        Ok(())
    })();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn decline_software_update_offer(
    id: String,
) -> Result<software_update::ScheduleReceipt, crate::error::CommandError> {
    let result: Result<_, String> = (|| software_update::decline_offer(&id))();
    result.map_err(crate::error::CommandError::from)
}

#[derive(serde::Serialize, serde::Deserialize)]
pub(crate) struct StagedMedia {
    pub(crate) path: String,
    pub(crate) volume: String,
    pub(crate) cached: bool,
    pub(crate) kind: String,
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
    pub(crate) renamed: Vec<volumes::NameChange>,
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
pub(crate) fn parse_last_json_line<T: serde::de::DeserializeOwned>(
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

pub(crate) fn run_sheep_json<T: serde::de::DeserializeOwned>(args: &[&str]) -> Result<T, String> {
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
pub(crate) struct StageOperations(pub(crate) Arc<Mutex<HashMap<String, StageOperation>>>);
pub(crate) struct StageOperation {
    pub(crate) pgid: Option<i32>,
    pub(crate) cancelled: bool,
    pub(crate) next_child_allowed: bool,
}

pub(crate) fn begin_stage_operation(
    operations: &StageOperations,
    operation_id: &str,
) -> Result<(), String> {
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
    active.insert(
        operation_id.to_string(),
        StageOperation {
            pgid: None,
            cancelled: false,
            next_child_allowed: true,
        },
    );
    Ok(())
}

pub(crate) fn finish_stage_operation(
    operations: &StageOperations,
    operation_id: &str,
) -> Result<(), String> {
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

pub(crate) fn claim_stage_child(
    operations: &StageOperations,
    operation_id: &str,
    pgid: i32,
) -> Result<bool, String> {
    let mut active = operations.0.lock().map_err(|e| e.to_string())?;
    let operation = active
        .get_mut(operation_id)
        .ok_or("software operation id is not active")?;
    if operation.cancelled {
        return Ok(false);
    }
    if !operation.next_child_allowed {
        return Err("software operation no longer accepts a staging child".to_string());
    }
    if operation.pgid.is_some() {
        return Err("software operation already owns a child".to_string());
    }
    operation.pgid = Some(pgid);
    Ok(true)
}

pub(crate) fn close_stage_cancellation(
    operations: &StageOperations,
    operation_id: &str,
) -> Result<bool, String> {
    let mut active = operations.0.lock().map_err(|e| e.to_string())?;
    let operation = active
        .get_mut(operation_id)
        .ok_or("software operation id is not active")?;
    if operation.pgid.is_some() {
        return Err("cannot close software cancellation while its child is active".to_string());
    }
    // This is the atomic prepare-complete boundary. If Cancel won the lock, the caller must not
    // begin attachment; otherwise no future child exists and pgid=None must mean non-cancellable.
    // Keeping those meanings explicit prevents reporting accepted while a copy/insert continues.
    if operation.cancelled {
        return Ok(false);
    }
    operation.next_child_allowed = false;
    Ok(true)
}

pub(crate) fn release_stage_child(
    operations: &StageOperations,
    operation_id: &str,
    pgid: i32,
) -> Result<(), String> {
    let mut active = operations.0.lock().map_err(|e| e.to_string())?;
    let operation = active
        .get_mut(operation_id)
        .ok_or("software operation ownership disappeared before child completion")?;
    if operation.pgid != Some(pgid) {
        return Err("software operation child ownership changed before reap".to_string());
    }
    operation.pgid = None;
    Ok(())
}

pub(crate) fn request_stage_cancellation<F>(
    operations: &StageOperations,
    operation_id: &str,
    signal_group: F,
) -> Result<bool, String>
where
    F: FnOnce(i32) -> Result<(), String>,
{
    let mut active = operations.0.lock().map_err(|e| e.to_string())?;
    let Some(operation) = active.get_mut(operation_id) else {
        return Ok(false);
    };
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
pub fn begin_software_operation(
    operation_id: String,
    operations: State<StageOperations>,
) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = (|| begin_stage_operation(&operations, &operation_id))();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn finish_software_operation(
    operation_id: String,
    operations: State<StageOperations>,
) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = (|| finish_stage_operation(&operations, &operation_id))();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn close_software_cancellation(
    operation_id: String,
    operations: State<StageOperations>,
) -> Result<bool, crate::error::CommandError> {
    let result: Result<_, String> = (|| close_stage_cancellation(&operations, &operation_id))();
    result.map_err(crate::error::CommandError::from)
}

#[derive(Clone, serde::Serialize, serde::Deserialize, Debug, PartialEq)]
#[serde(rename_all = "camelCase")]
pub(crate) struct StageProgress {
    pub(crate) version: u8,
    pub(crate) phase: String,
    pub(crate) completed: Option<u64>,
    pub(crate) total: Option<u64>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub(crate) item: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub(crate) item_index: Option<u64>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub(crate) item_total: Option<u64>,
}

pub(crate) fn parse_stage_progress(line: &str) -> Option<StageProgress> {
    let json = line.strip_prefix("SHEEP_PROGRESS ")?;
    let mut progress: StageProgress = serde_json::from_str(json).ok()?;
    // Unknown versions and impossible counters fail closed as indeterminate.
    // Passing them through would let a malformed producer manufacture >100% UI.
    if progress.version != 1
        || progress.total == Some(0)
        || matches!((progress.completed, progress.total), (Some(done), Some(total)) if done > total)
    {
        return None;
    }
    if progress
        .item
        .as_deref()
        .map(str::trim)
        .is_some_and(str::is_empty)
    {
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

pub(crate) fn run_sheep_operation<T: serde::de::DeserializeOwned>(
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
    command
        .args(&args)
        .stdout(Stdio::piped())
        .stderr(Stdio::piped());
    // The operation owns a fresh process group. Cancelling that exact group reaches
    // sheep and an active unar or native-hfsplus child without touching another stage or Mac.
    command.process_group(0);
    let mut child = command
        .spawn()
        .map_err(|e| format!("could not run {command_desc}: {e}"))?;
    let pgid = child.id() as i32;
    match claim_stage_child(&operations, &operation_id, pgid) {
        Ok(true) => {}
        Ok(false) => {
            unsafe {
                libc::kill(-pgid, libc::SIGTERM);
            }
            let _ = child.wait();
            return Err("__SHEEP_CANCELLED__".to_string());
        }
        Err(error) => {
            unsafe {
                libc::kill(-pgid, libc::SIGTERM);
            }
            let _ = child.wait();
            return Err(error);
        }
    }

    let stdout = child
        .stdout
        .take()
        .ok_or("could not capture sheep stdout")?;
    let stderr = child
        .stderr
        .take()
        .ok_or("could not capture sheep stderr")?;
    let event_id = operation_id.clone();
    let event_window = window.clone();
    let stderr_reader = std::thread::spawn(move || {
        let mut human = Vec::new();
        for line in BufReader::new(stderr).lines().map_while(Result::ok) {
            if let Some(progress) = parse_stage_progress(&line) {
                let event_name = format!("software-progress-{event_id}");
                let _ = event_window.emit_to(event_window.label(), &event_name, progress);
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
    let status = child
        .wait()
        .map_err(|e| format!("could not reap {command_desc}: {e}"))?;
    // Stop publishing the PGID immediately after reap. Reader joins and JSON parsing can take
    // place during a cancellation click; retaining a dead PGID there could target a later group
    // that reused the number even though this operation no longer owns a process.
    release_stage_child(&operations, &operation_id, pgid)?;
    let stderr = stderr_reader
        .join()
        .unwrap_or_else(|_| "could not read sheep stderr".into());
    let stdout = stdout_reader.join().unwrap_or_default();
    let cancelled = operations
        .0
        .lock()
        .map_err(|e| e.to_string())?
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
pub(crate) async fn run_sheep_operation_async<T: serde::de::DeserializeOwned + Send + 'static>(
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
pub fn cancel_software_operation(
    operation_id: String,
    operations: State<StageOperations>,
) -> Result<bool, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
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
                Err(format!(
                    "could not cancel software operation: {}",
                    std::io::Error::last_os_error()
                ))
            }
        })
    })();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn stage_software(
    window: tauri::WebviewWindow,
    operations: State<'_, StageOperations>,
    operation_id: String,
    path: String,
    volume_name: Option<String>,
    allow_file: Option<bool>,
) -> Result<StagedMedia, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        // `volume_name`, when given, is forwarded as `sheep stage --volume-name` so the disc
        // that lands on the guest's desktop is stamped with the same name the app displays
        // (the catalogue entry's title, or the dropped/picked file's name) instead of always
        // falling back to the content-hash cache filename -- see shared/disc-titles.ts on the
        // JS side, which is the single place that decides what name a title resolves to.
        let args = stage_software_args(
            path,
            volume_name,
            allow_file == Some(true),
            &staged_cache_dir(),
        );
        run_sheep_operation_async(window, operations.inner().clone(), operation_id, args).await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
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
pub(crate) fn stage_software_args(
    path: String,
    volume_name: Option<String>,
    allow_file: bool,
    cache_dir: &Path,
) -> Vec<String> {
    let mut args = vec![
        "stage".into(),
        path,
        "--json".into(),
        "--progress-json".into(),
        "--cache-dir".into(),
        cache_dir.to_string_lossy().into_owned(),
    ];
    if allow_file {
        args.push("--allow-file".into());
    }
    if let Some(name) = volume_name {
        args.extend(["--volume-name".into(), name]);
    }
    args
}

/// `sheep catalog resolve` arguments; same cache rule as `stage_software_args` (#3712).
pub(crate) fn catalog_resolve_args(id: String, cache_dir: &Path) -> Vec<String> {
    vec![
        "catalog".into(),
        "resolve".into(),
        id,
        "--json".into(),
        "--progress-json".into(),
        "--cache-dir".into(),
        cache_dir.to_string_lossy().into_owned(),
    ]
}

/// `sheep classic-software stage` arguments; same cache rule as `stage_software_args` (#3712).
/// Passing the verified Guest Tools template lets `sheep` copy the Classic Mac OS installer
/// directly onto the staged disc; omitting it in a dev checkout lets `sheep` fall back to
/// auto-discovering `GetClassicSoftware.bin`.
pub(crate) fn classic_software_stage_args(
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

pub(crate) fn validate_classic_software_ids(ids: &[String]) -> Result<(), String> {
    if ids.is_empty() || ids.iter().any(|id| id.trim().is_empty()) {
        return Err("Choose at least one Classic Software item to prepare.".into());
    }
    Ok(())
}

#[derive(serde::Serialize, serde::Deserialize)]
pub(crate) struct ClassicSoftwareEntry {
    pub(crate) id: String,
    pub(crate) title: String,
    pub(crate) kind: String,
    pub(crate) credit: String,
    pub(crate) description: String,
    pub(crate) default_selected: bool,
    pub(crate) license: String,
    pub(crate) size_bytes: Option<u64>,
    pub(crate) source: String,
    pub(crate) url: String,
    pub(crate) selectable: bool,
}

#[derive(serde::Serialize, serde::Deserialize)]
pub(crate) struct CatalogEntry {
    pub(crate) id: String,
    pub(crate) title: String,
    pub(crate) source: String,
    pub(crate) url: String,
    pub(crate) notes: String,
}

#[derive(serde::Serialize, serde::Deserialize)]
#[serde(tag = "kind", rename_all = "lowercase")]
pub(crate) enum CatalogResolution {
    Fetched { path: String, cached: bool },
    Linkout { url: String, reason: String },
}

#[tauri::command]
pub async fn list_catalog() -> Result<Vec<CatalogEntry>, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        tauri::async_runtime::spawn_blocking(|| run_sheep_json(&["catalog", "list", "--json"]))
            .await
            .map_err(|e| format!("could not list catalog: {e}"))?
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn list_classic_software() -> Result<Vec<ClassicSoftwareEntry>, crate::error::CommandError>
{
    let result: Result<_, String> = async move {
        tauri::async_runtime::spawn_blocking(|| {
            run_sheep_json(&["classic-software", "list", "--json"])
        })
        .await
        .map_err(|e| format!("could not list classic software: {e}"))?
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn stage_classic_software(
    window: tauri::WebviewWindow,
    operations: State<'_, StageOperations>,
    operation_id: String,
    ids: Vec<String>,
) -> Result<StagedMedia, crate::error::CommandError> {
    let result: Result<_, String> = async move {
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
    .await;
    result.map_err(crate::error::CommandError::from)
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
pub async fn list_host_runs() -> Result<serde_json::Value, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        if !get_developer_tools() {
            return Err("The Runs window needs Expert mode (App Settings).".to_string());
        }
        tauri::async_runtime::spawn_blocking(|| {
            run_sheep_json::<serde_json::Value>(&["runs", "--json"])
        })
        .await
        .map_err(|e| format!("could not list runs: {e}"))?
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn resolve_catalog_entry(
    window: tauri::WebviewWindow,
    operations: State<'_, StageOperations>,
    operation_id: String,
    id: String,
) -> Result<CatalogResolution, crate::error::CommandError> {
    let result: Result<_, String> = async move {
        let args = catalog_resolve_args(id, &staged_cache_dir());
        run_sheep_operation_async(window, operations.inner().clone(), operation_id, args).await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn take_pending_open_paths(queue: State<PendingOpenQueue>) -> Vec<String> {
    queue.drain()
}

#[tauri::command]
pub fn get_faq() -> Result<String, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        let path = find_faq_md().ok_or("FAQ content is not available in this build.")?;
        std::fs::read_to_string(&path).map_err(|e| format!("Could not read FAQ: {}", e))
    })();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn check_emulator_status() -> Result<EmulatorStatus, crate::error::CommandError> {
    let result: Result<_, String> = (|| Ok(current_emulator_status()))();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn set_emulator_binary_path(
    path: String,
) -> Result<EmulatorStatus, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        let path = emulator_locator::save(std::path::Path::new(&path))?;
        Ok(emulator_status_for(
            emulator_locator::Located {
                path,
                source: emulator_locator::EngineSource::Chosen,
            },
            emulator_locator::bundled().is_some(),
        ))
    })();
    result.map_err(crate::error::CommandError::from)
}

/// Forget a saved **Choose SheepShaver…** override and return to the engine inside the app
/// (#2529). Offered only when a bundled engine exists, so it can never strand the user.
#[tauri::command]
pub fn use_bundled_emulator() -> Result<EmulatorStatus, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        if emulator_locator::bundled().is_none() {
            return Err(
                "This copy of SheepStation has no built-in SheepShaver engine.".to_string(),
            );
        }
        emulator_locator::forget()?;
        Ok(current_emulator_status())
    })();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn clear_quarantine() -> Result<String, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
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
    })();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn check_quarantine() -> Result<bool, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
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
    })();
    result.map_err(crate::error::CommandError::from)
}

/// Whether the developer-facing surfaces are shown.
///
/// App-wide rather than per-VM, and owned by the backend rather than a window: every Tauri window
/// gets its own copy of frontend module state, so a value one window wrote would be invisible to
/// the others (the same seam that hid the Library's elapsed-time readout, #814).
pub(crate) fn developer_tools_path() -> std::path::PathBuf {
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
pub fn get_developer_tools() -> bool {
    std::fs::read_to_string(developer_tools_path())
        .map(|value| value.trim() == "1")
        .unwrap_or(false)
}

#[tauri::command]
pub fn set_developer_tools(enabled: bool) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        let path = developer_tools_path();
        let parent = path
            .parent()
            .ok_or("Cannot determine the SheepStation configuration directory")?;
        std::fs::create_dir_all(parent)
            .map_err(|e| format!("Could not create the configuration directory: {}", e))?;
        std::fs::write(&path, if enabled { "1\n" } else { "0\n" })
            .map_err(|e| format!("Could not save the developer tools setting: {}", e))?;
        Ok(())
    })();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn staged_cache_status() -> Result<StagedCacheStatus, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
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
    })();
    result.map_err(crate::error::CommandError::from)
}

/// Delete cached images, keeping any a Mac currently has in its drive.
///
/// Returns what remains, because "kept some" is a result the user needs to see rather than a
/// silent partial success.
#[tauri::command]
pub fn clear_staged_cache() -> Result<StagedCacheStatus, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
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
        staged_cache_status().map_err(|e| e.to_string())
    })();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub fn reveal_staged_cache() -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        let dir = staged_cache_dir();
        if !dir.exists() {
            return Err(
                "Nothing has been downloaded yet, so there is no folder to open.".to_string(),
            );
        }
        std::process::Command::new("open")
            .arg(&dir)
            .spawn()
            .map_err(|e| format!("Could not open that folder: {}", e))?;
        Ok(())
    })();
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn open_printed_file(path: String) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = async move {
        tauri::async_runtime::spawn_blocking(move || printer::open_recent_print(&path))
            .await
            .map_err(|e| format!("Could not open printed file: {e}"))?
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn reveal_printed_file(path: String) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = async move {
        tauri::async_runtime::spawn_blocking(move || printer::reveal_recent_print_in_finder(&path))
            .await
            .map_err(|e| format!("Could not reveal printed file in Finder: {e}"))?
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn list_host_printers() -> Vec<String> {
    tauri::async_runtime::spawn_blocking(printer::list_cups_printers)
        .await
        .unwrap_or_default()
}

#[tauri::command]
pub async fn print_printed_file(
    path: String,
    printer_name: Option<String>,
    vm_id: Option<String>,
) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = async move {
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
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn install_pdf_converter(
    app: tauri::AppHandle,
) -> Result<EmulatorStatus, crate::error::CommandError> {
    let result: Result<_, String> = async move {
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
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn remove_pdf_converter(
    app: tauri::AppHandle,
) -> Result<EmulatorStatus, crate::error::CommandError> {
    let result: Result<_, String> = async move {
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
    .await;
    result.map_err(crate::error::CommandError::from)
}
