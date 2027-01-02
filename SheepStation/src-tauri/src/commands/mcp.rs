//! Desktop app Tauri backend & command handlers for MCP automation (#161 D2, #162 D3).

use crate::commands::lifecycle::{
    request_guest_restart_for_state, request_guest_shutdown_for_state,
};
use crate::error::CommandError;
use crate::mcp::audit::{AuditQuery, AuditRecord};
use crate::mcp::auth::{is_valid_guest_agent_nonce, PairedClientRecord};
use crate::mcp::consent::{ConsentDecision, McpCapability, PendingConsentPrompt};
use crate::mcp::control::McpControlStatus;
use crate::mcp::gestures::SessionSnapshot;
use crate::mcp::rpc_backend;
use crate::mcp::tools::{
    require_input_observer, CapturedFrame, MacStatusInfo, MacSummary, McpBackend, ToolError,
};
use crate::rpc_client::{GuestAgentReply, GuestAgentRequest};
use crate::supervisor::{with_borrowed_rpc, AppState};
use crate::vm;
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::collections::{BTreeMap, BTreeSet, HashMap};
use std::fs::OpenOptions;
use std::io::Write;
use std::path::{Component, Path, PathBuf};
use std::sync::atomic::{AtomicU64, Ordering};
use tauri::{Emitter, Manager, State};
use tauri_plugin_dialog::DialogExt;

static AUDIT_EXPORT_TMP_SEQ: AtomicU64 = AtomicU64::new(0);

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct McpEndpointInfo {
    pub enabled: bool,
    pub listening: bool,
    pub socket_path: String,
    pub bridge_binary_hint: String,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct McpClientGrant {
    pub vm_id: String,
    pub vm_name: String,
    /// "Allow This Session": lasts until the Mac stops. Otherwise "Always Allow".
    pub session_only: bool,
    pub capabilities: Vec<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct McpPairedClientView {
    pub client_id: String,
    pub name: String,
    pub token_prefix: String,
    pub created_at_utc: String,
    pub last_used_at_utc: Option<String>,
    pub grants: Vec<McpClientGrant>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct McpPairResult {
    pub client: McpPairedClientView,
    pub token: String,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct McpAuditEntry {
    pub seq: u64,
    pub timestamp_utc: String,
    pub client_id: String,
    pub client_name: String,
    pub vm_id: String,
    pub vm_name: String,
    pub tool: String,
    pub tier: String,
    pub capability: Option<String>,
    pub args_summary: String,
    pub outcome: String,
    pub reason: Option<String>,
    pub duration_ms: u64,
}

impl From<AuditRecord> for McpAuditEntry {
    fn from(r: AuditRecord) -> Self {
        Self {
            seq: r.seq,
            timestamp_utc: r.timestamp_utc,
            client_id: r.client_id,
            client_name: r.client_name,
            vm_id: r.vm_id,
            vm_name: r.vm_name,
            tool: r.tool,
            tier: r.tier,
            capability: r.capability,
            args_summary: r.args_summary,
            outcome: r.outcome,
            reason: r.reason,
            duration_ms: r.duration_ms,
        }
    }
}

pub struct AppMcpBackend {
    app: tauri::AppHandle,
}

impl AppMcpBackend {
    pub fn new(app: tauri::AppHandle) -> Self {
        Self { app }
    }

    fn running_info(&self, vm_id: &str) -> Option<(u64, bool)> {
        let state = self.app.state::<AppState>();
        let guard = state.running.lock().ok()?;
        let vm = guard.get(vm_id)?;
        let run_id = vm.run_id.load(Ordering::Acquire);
        let armed = vm.env_vars.as_ref().is_some_and(|env| {
            env.get("NS_GUEST_AGENT_ARM").is_some_and(|v| v == "1")
                && env
                    .get("NS_GUEST_AGENT_NONCE")
                    .is_some_and(|n| is_valid_guest_agent_nonce(n))
        });
        Some((run_id, armed))
    }
}

pub(crate) fn snapshot_summary_to_mcp_value(
    summary: &crate::snapshots::SnapshotSummary,
) -> Value {
    json!({
        "snapshot_uuid": summary.snapshot_uuid,
        "snapshot_digest": summary.snapshot_digest,
        "created_unix_ms": summary.created_unix_ms,
    })
}

impl McpBackend for AppMcpBackend {
    fn list_macs(&self) -> Result<Vec<MacSummary>, ToolError> {
        let profiles = vm::list_profiles();
        let state = self.app.state::<AppState>();
        let running_guard = state
            .running
            .lock()
            .map_err(|_| ToolError::internal("Running Mac lock poisoned"))?;
        let mut out = Vec::with_capacity(profiles.len());
        for p in profiles {
            let running_entry = running_guard.get(&p.id);
            let running = running_entry.is_some();
            let guest_agent_armed = running_entry.is_some_and(|vm| {
                vm.env_vars.as_ref().is_some_and(|env| {
                    env.get("NS_GUEST_AGENT_ARM").is_some_and(|v| v == "1")
                        && env
                            .get("NS_GUEST_AGENT_NONCE")
                            .is_some_and(|n| is_valid_guest_agent_nonce(n))
                })
            });
            out.push(MacSummary {
                vm_id: p.id,
                name: p.name,
                state: if running { "Running" } else { "Stopped" }.to_string(),
                mcp_enabled: p.allow_mcp_automation,
                running,
                guest_agent_armed,
            });
        }
        Ok(out)
    }

    fn get_mac_summary(&self, vm_id: &str) -> Result<MacSummary, ToolError> {
        let profile =
            vm::get_profile(vm_id).map_err(|e| ToolError::invalid_params(format!("Mac not found: {e}")))?;
        let running_info = self.running_info(vm_id);
        Ok(MacSummary {
            vm_id: profile.id,
            name: profile.name,
            state: if running_info.is_some() {
                "Running"
            } else {
                "Stopped"
            }
            .to_string(),
            mcp_enabled: profile.allow_mcp_automation,
            running: running_info.is_some(),
            guest_agent_armed: running_info.is_some_and(|(_, armed)| armed),
        })
    }

    fn read_session_snapshot(&self, vm_id: &str) -> Result<(SessionSnapshot, bool), ToolError> {
        let Some((run_id, _)) = self.running_info(vm_id) else {
            return Err(ToolError::stale("stale-session", "Mac is not running"));
        };
        let state = self.app.state::<AppState>();
        rpc_backend::read_session_snapshot_for_dir(
            vm_id,
            &vm::vm_dir_for(vm_id),
            run_id,
            run_id,
            &state.mcp_frame_tracker,
        )
    }

    fn ui_snapshot(
        &self,
        vm_id: &str,
        mode: &str,
        processes: Option<&str>,
    ) -> Result<Value, ToolError> {
        rpc_backend::ui_snapshot_for_dir(&vm::vm_dir_for(vm_id), mode, processes)
    }

    fn volume_list(&self, vm_id: &str) -> Result<Value, ToolError> {
        rpc_backend::volume_list_for_dir(&vm::vm_dir_for(vm_id))
    }

    fn extfs_list_roots(&self, vm_id: &str) -> Result<Value, ToolError> {
        rpc_backend::extfs_list_roots_for_dir(&vm::vm_dir_for(vm_id))
    }

    fn get_vm_status(&self, vm_id: &str) -> Result<MacStatusInfo, ToolError> {
        rpc_backend::get_vm_status_for_dir(&vm::vm_dir_for(vm_id))
    }

    fn capture_frame(&self, vm_id: &str) -> Result<CapturedFrame, ToolError> {
        let state = self.app.state::<AppState>();
        rpc_backend::capture_frame_for_dir(vm_id, &vm::vm_dir_for(vm_id), &state.mcp_frame_tracker)
    }

    fn input_pointer(&self, vm_id: &str, x: i32, y: i32) -> Result<(), ToolError> {
        self.input_observer_ready(vm_id)?;
        rpc_backend::input_pointer_for_dir(&vm::vm_dir_for(vm_id), x, y)
    }

    fn input_button(&self, vm_id: &str, button: i32, down: bool) -> Result<(), ToolError> {
        // Releases always go through: they are how a held button is let go after a takeover.
        if down {
            self.input_observer_ready(vm_id)?;
        }
        rpc_backend::input_button_for_dir(&vm::vm_dir_for(vm_id), button, down)
    }

    fn input_key(&self, vm_id: &str, mac_keycode: i32, down: bool) -> Result<(), ToolError> {
        if down {
            self.input_observer_ready(vm_id)?;
        }
        rpc_backend::input_key_for_dir(&vm::vm_dir_for(vm_id), mac_keycode, down)
    }

    fn input_cursor_point(&self, vm_id: &str) -> Result<(i32, i32), ToolError> {
        rpc_backend::input_cursor_point_for_dir(&vm::vm_dir_for(vm_id))
    }

    fn input_gesture(&self, vm_id: &str, plan: &Value) -> Result<Value, ToolError> {
        if plan.get("action").and_then(Value::as_str).unwrap_or("run") == "run" {
            self.input_observer_ready(vm_id)?;
        }
        rpc_backend::input_gesture_for_dir(&vm::vm_dir_for(vm_id), plan)
    }

    fn set_vm_sleep(&self, vm_id: &str, paused: bool) -> Result<bool, ToolError> {
        rpc_backend::set_vm_sleep_for_dir(&vm::vm_dir_for(vm_id), paused)
    }

    fn save_snapshot(&self, vm_id: &str, label: Option<&str>) -> Result<Value, ToolError> {
        let state = self.app.state::<AppState>();
        let _op = crate::commands::snapshots::SnapshotOpGuard::acquire(&state, vm_id)
            .map_err(ToolError::internal)?;
        let summary = crate::commands::snapshots::save_vm_snapshot_impl_with_flags(
            vm_id,
            label.map(str::to_string),
            Some(false),
            false,
            &state,
            &self.app,
        )
        .map_err(ToolError::internal)?;
        Ok(snapshot_summary_to_mcp_value(&summary))
    }

    fn restart_vm(&self, vm_id: &str) -> Result<Value, ToolError> {
        let state = self.app.state::<AppState>();
        let run_id = request_guest_restart_for_state(vm_id, &state)
            .map_err(ToolError::internal)?;
        state.mcp_frame_tracker.clear(vm_id);
        Ok(json!({ "ok": true, "runId": run_id }))
    }

    fn shutdown_vm(&self, vm_id: &str) -> Result<Value, ToolError> {
        let state = self.app.state::<AppState>();
        request_guest_shutdown_for_state(vm_id, &state).map_err(ToolError::internal)?;
        state.mcp_frame_tracker.clear(vm_id);
        Ok(json!({ "ok": true }))
    }

    fn agent_request(
        &self,
        vm_id: &str,
        request: &GuestAgentRequest,
    ) -> Result<GuestAgentReply, ToolError> {
        if request.reaches_guest() {
            self.input_observer_ready(vm_id)?;
        }
        rpc_backend::agent_request_for_dir(&vm::vm_dir_for(vm_id), request)
    }

    fn input_observer_ready(&self, vm_id: &str) -> Result<(), ToolError> {
        let state = self.app.state::<AppState>();
        require_input_observer(&state.mcp.control, vm_id).map_err(|err| {
            // A stopped Mac has no observer either, and waiting will not bring one.
            if self.running_info(vm_id).is_none() {
                ToolError::stale("stale-session", "Mac is not running")
            } else {
                err
            }
        })
    }

    fn sync_chrome_indicator(&self, vm_id: &str) {
        let state = self.app.state::<AppState>();
        sync_mcp_chrome_for_vm(&self.app, &state, vm_id);
    }

    #[cfg(feature = "mcp-dev-tools")]
    fn dev_read_memory(&self, vm_id: &str, addr: u32, len: u32) -> Result<Vec<u8>, ToolError> {
        rpc_backend::dev_read_memory_for_dir(&vm::vm_dir_for(vm_id), addr, len)
    }

    #[cfg(feature = "mcp-dev-tools")]
    fn dev_dump_registers(&self, vm_id: &str) -> Result<Value, ToolError> {
        rpc_backend::dev_dump_registers_for_dir(&vm::vm_dir_for(vm_id))
    }

    #[cfg(feature = "mcp-dev-tools")]
    fn dev_mem_search(
        &self,
        vm_id: &str,
        value: u32,
        start: u32,
        end: u32,
    ) -> Result<Value, ToolError> {
        rpc_backend::dev_mem_search_for_dir(&vm::vm_dir_for(vm_id), value, start, end)
    }

    #[cfg(feature = "mcp-dev-tools")]
    fn dev_set_pref(&self, vm_id: &str, key: &str, value: &str) -> Result<Value, ToolError> {
        rpc_backend::dev_set_pref_for_dir(&vm::vm_dir_for(vm_id), key, value)
    }
}

pub(crate) fn mcp_window_title_for_profile(
    profile: &vm::VmProfile,
    vm_dir: &Path,
    status: Option<&McpControlStatus>,
) -> String {
    let base_title = crate::supervisor::vm_window_title_for_profile(profile, vm_dir, None);
    match status {
        // The user's pause can outlast the client that was attached.
        Some(st) if st.paused_by_user && st.client_name.is_empty() => {
            format!("{} [Remote Control Paused]", base_title)
        }
        Some(st) if st.paused_by_user => {
            format!("{} [Remote Control Paused: {}]", base_title, st.client_name)
        }
        Some(st) => format!("{} [Remote Control: {}]", base_title, st.client_name),
        None => base_title,
    }
}

pub(crate) fn sync_mcp_chrome_for_vm(app: &tauri::AppHandle, state: &AppState, vm_id: &str) {
    let status = state.mcp.control.status_for_vm(vm_id);
    let _ = app.emit(
        "mcp-control-changed",
        serde_json::json!({ "vmId": vm_id, "status": status }),
    );

    // Do NOT call `client.sync_chrome` with a partial JSON object, because `video_sdl3.cpp`
    // replaces the entire `SSManagedChromeController` state on each `SYNC_CHROME` call and would
    // wipe out Devices / Guest Tools / Window submenus. Only update the SDL window title directly;
    // the frontend `"mcp-control-changed"` listener keeps both title and full chrome state synced.
    let Ok(profile) = vm::get_profile(vm_id) else {
        return;
    };
    let title = mcp_window_title_for_profile(&profile, &vm::vm_dir_for(vm_id), status.as_ref());
    retry_unless_hung(|| {
        with_borrowed_rpc(state, vm_id, |client| client.set_window_title(&title)).is_ok()
    });
}

/// Up to three attempts, for a connection that is busy or needs replacing. A slow failure is a
/// timeout, and waiting for that again would only double it.
fn retry_unless_hung(mut call: impl FnMut() -> bool) {
    for _ in 0..3 {
        let started = std::time::Instant::now();
        if call() || started.elapsed() >= crate::mcp::tools::ENGINE_HUNG_AFTER {
            return;
        }
        std::thread::sleep(std::time::Duration::from_millis(20));
    }
}

fn resolve_bridge_binary_hint() -> String {
    if let Ok(exe) = std::env::current_exe() {
        if let Some(dir) = exe.parent() {
            let sibling = dir.join("mcp-stdio-bridge");
            if sibling.exists() {
                return sibling.to_string_lossy().to_string();
            }
        }
    }
    "/Applications/SheepStation.app/Contents/MacOS/mcp-stdio-bridge".to_string()
}

type GrantsByMac = BTreeMap<String, BTreeSet<McpCapability>>;

/// `session_grants` gives what a client may do until the Mac stops.
fn build_client_views(
    records: Vec<PairedClientRecord>,
    session_grants: impl Fn(&str) -> GrantsByMac,
) -> Vec<McpPairedClientView> {
    let vm_names: HashMap<String, String> = vm::list_profiles()
        .into_iter()
        .map(|p| (p.id, p.name))
        .collect();
    records
        .into_iter()
        .map(|c| {
            let mut session = session_grants(&c.client_id);
            for (vm_id, caps) in &mut session {
                caps.retain(|cap| !c.grants.get(vm_id).is_some_and(|saved| saved.contains(cap)));
            }
            let saved = c.grants.into_iter().map(|(vm_id, caps)| (vm_id, caps, false));
            let session = session.into_iter().map(|(vm_id, caps)| (vm_id, caps, true));
            let grants = saved
                .chain(session)
                .filter(|(_, caps, _)| !caps.is_empty())
                .map(|(vm_id, caps, session_only)| McpClientGrant {
                    vm_name: vm_names
                        .get(&vm_id)
                        .cloned()
                        .unwrap_or_else(|| vm_id.clone()),
                    vm_id,
                    session_only,
                    capabilities: caps.into_iter().map(|cap| cap.as_str().to_string()).collect(),
                })
                .collect();
            McpPairedClientView {
                client_id: c.client_id,
                name: c.name,
                token_prefix: c.token_prefix,
                created_at_utc: c.created_at_utc,
                last_used_at_utc: c.last_used_at_utc,
                grants,
            }
        })
        .collect()
}

#[tauri::command]
pub fn mcp_get_status(state: State<'_, AppState>) -> Result<McpEndpointInfo, CommandError> {
    let result: Result<_, String> = (|| {
        let enabled = vm::list_profiles()
            .iter()
            .any(|p| p.allow_mcp_automation);
        let (listening, socket_path) = state.mcp.endpoint_info()?;
        Ok(McpEndpointInfo {
            enabled,
            listening,
            socket_path,
            bridge_binary_hint: resolve_bridge_binary_hint(),
        })
    })();
    result.map_err(CommandError::from)
}

#[tauri::command]
pub fn mcp_list_clients(
    state: State<'_, AppState>,
) -> Result<Vec<McpPairedClientView>, CommandError> {
    Ok(build_client_views(state.mcp.clients.list_clients(), |id| state.mcp.clients.session_grants(id)))
}

#[tauri::command]
pub fn mcp_pair_client(
    name: String,
    state: State<'_, AppState>,
) -> Result<McpPairResult, CommandError> {
    let result: Result<_, String> = (|| {
        let (record, token) = state.mcp.clients.pair_client(&name)?;
        let client = build_client_views(vec![record], |id| state.mcp.clients.session_grants(id))
            .into_iter()
            .next()
            .ok_or_else(|| "Failed to render paired client".to_string())?;
        Ok(McpPairResult { client, token })
    })();
    result.map_err(CommandError::from)
}

#[tauri::command]
pub fn mcp_rotate_client_token(
    client_id: String,
    state: State<'_, AppState>,
) -> Result<McpPairResult, CommandError> {
    let result: Result<_, String> = (|| {
        let (record, token) = state.mcp.rotate_client_token(&client_id)?;
        let client = build_client_views(vec![record], |id| state.mcp.clients.session_grants(id))
            .into_iter()
            .next()
            .ok_or_else(|| "Failed to render rotated client".to_string())?;
        Ok(McpPairResult { client, token })
    })();
    result.map_err(CommandError::from)
}

#[tauri::command]
pub fn mcp_revoke_client(
    client_id: String,
    state: State<'_, AppState>,
) -> Result<bool, CommandError> {
    state
        .mcp
        .revoke_client(&client_id)
        .map_err(CommandError::from)
}

#[tauri::command]
pub fn mcp_revoke_all_clients(state: State<'_, AppState>) -> Result<(), CommandError> {
    state.mcp.revoke_all_clients().map_err(CommandError::from)
}

#[tauri::command]
pub fn mcp_revoke_client_grant(
    client_id: String,
    vm_id: String,
    capability: String,
    state: State<'_, AppState>,
) -> Result<(), CommandError> {
    let result: Result<_, String> = (|| {
        let cap = McpCapability::parse(&capability)
            .ok_or_else(|| format!("Unknown capability '{capability}'"))?;
        state.mcp.revoke_client_grant(&client_id, &vm_id, cap)
    })();
    result.map_err(CommandError::from)
}

#[tauri::command]
pub fn mcp_pending_consents(
    state: State<'_, AppState>,
) -> Result<Vec<PendingConsentPrompt>, CommandError> {
    Ok(state.mcp.consent.pending_prompts())
}

#[tauri::command]
pub fn mcp_respond_consent(
    request_id: String,
    decision: String,
    state: State<'_, AppState>,
) -> Result<(), CommandError> {
    let result: Result<_, String> = (|| {
        let parsed = ConsentDecision::parse(&decision)
            .ok_or_else(|| format!("Unknown consent decision '{decision}'"))?;
        state.mcp.consent.respond(&request_id, parsed)
    })();
    result.map_err(CommandError::from)
}

#[tauri::command]
pub fn mcp_list_control_statuses(
    state: State<'_, AppState>,
) -> Result<Vec<McpControlStatus>, CommandError> {
    Ok(state.mcp.control.all_statuses())
}

#[tauri::command]
pub fn mcp_stop_control(
    vm_id: String,
    state: State<'_, AppState>,
) -> Result<bool, CommandError> {
    Ok(state.mcp.stop_vm_control(&vm_id))
}

#[tauri::command]
pub fn mcp_pause_control(
    vm_id: String,
    state: State<'_, AppState>,
) -> Result<(), CommandError> {
    state.mcp.pause_vm_control(&vm_id);
    Ok(())
}

#[tauri::command]
pub fn mcp_resume_control(
    vm_id: String,
    state: State<'_, AppState>,
) -> Result<bool, CommandError> {
    Ok(state.mcp.resume_vm_control(&vm_id))
}

#[tauri::command]
pub fn mcp_query_audit(
    client_id: Option<String>,
    vm_id: Option<String>,
    limit: Option<usize>,
    state: State<'_, AppState>,
) -> Result<Vec<McpAuditEntry>, CommandError> {
    let query = AuditQuery {
        client_id,
        vm_id,
        limit,
    };
    state
        .mcp
        .audit
        .query(&query)
        .map(|list| list.into_iter().map(McpAuditEntry::from).collect())
        .map_err(CommandError::from)
}

#[tauri::command]
pub fn mcp_clear_audit(state: State<'_, AppState>) -> Result<(), CommandError> {
    state.mcp.audit.clear().map_err(CommandError::from)
}

pub(crate) fn ensure_mcp_audit_export_window(label: &str) -> Result<(), String> {
    if label != "app-settings" {
        return Err("Audit export is only available from SheepStation Settings.".to_string());
    }
    Ok(())
}

fn canonicalize_existing_prefix(path: &Path) -> PathBuf {
    if let Ok(canon) = std::fs::canonicalize(path) {
        return canon;
    }
    let mut tail = Vec::new();
    let mut cur = path;
    while let Some(parent) = cur.parent() {
        if let Some(name) = cur.file_name() {
            tail.push(name.to_os_string());
        }
        if let Ok(canon_parent) = std::fs::canonicalize(parent) {
            let mut out = canon_parent;
            for part in tail.into_iter().rev() {
                out.push(part);
            }
            return out;
        }
        cur = parent;
    }
    path.to_path_buf()
}

pub(crate) fn validate_mcp_audit_export_path(
    raw: &Path,
    library_dir: &Path,
) -> Result<PathBuf, String> {
    if raw.as_os_str().is_empty() || raw.as_os_str().as_encoded_bytes().contains(&0) {
        return Err("Invalid audit export destination path.".to_string());
    }
    if !raw.is_absolute() {
        return Err("Audit export destination must be an absolute path.".to_string());
    }
    if raw.components().any(|c| matches!(c, Component::ParentDir)) {
        return Err("Audit export destination must not contain '..'.".to_string());
    }
    let file_name = raw
        .file_name()
        .and_then(|n| n.to_str())
        .filter(|n| !n.is_empty())
        .ok_or_else(|| "Audit export destination must name a valid file.".to_string())?;
    if file_name.starts_with('.') {
        return Err("Audit export destination must not be a hidden dotfile.".to_string());
    }
    let ext = Path::new(file_name)
        .extension()
        .and_then(|e| e.to_str())
        .map(|e| e.to_ascii_lowercase());
    if !matches!(ext.as_deref(), Some("txt" | "log")) {
        return Err("Audit export destination must end with .txt or .log.".to_string());
    }
    let parent = raw
        .parent()
        .ok_or_else(|| "Audit export destination has no parent directory.".to_string())?;
    let parent_meta = std::fs::metadata(parent)
        .map_err(|e| format!("Audit export directory is not accessible: {e}"))?;
    if !parent_meta.is_dir() {
        return Err("Audit export parent path is not a directory.".to_string());
    }
    let canon_parent = std::fs::canonicalize(parent)
        .map_err(|e| format!("Could not resolve audit export directory: {e}"))?;
    let canon_library = canonicalize_existing_prefix(library_dir);
    if canon_parent.starts_with(&canon_library) {
        return Err(
            "Audit export destination must be outside the SheepStation Mac library folder."
                .to_string(),
        );
    }
    let resolved = canon_parent.join(file_name);
    for candidate in [raw, resolved.as_path()] {
        match std::fs::symlink_metadata(candidate) {
            Ok(meta) => {
                if meta.file_type().is_symlink() || meta.is_dir() || !meta.file_type().is_file() {
                    return Err(
                        "Audit export destination must not be a symlink or directory.".to_string(),
                    );
                }
            }
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => {}
            Err(e) => {
                return Err(format!("Could not inspect audit export destination: {e}"));
            }
        }
    }
    Ok(resolved)
}

pub(crate) fn write_audit_export_atomic(target: &Path, contents: &[u8]) -> Result<(), String> {
    let parent = target
        .parent()
        .ok_or_else(|| "Audit export destination has no parent directory.".to_string())?;
    let seq = AUDIT_EXPORT_TMP_SEQ.fetch_add(1, Ordering::Relaxed);
    let tmp = parent.join(format!(
        ".mcp-audit-export.{}.{}.tmp",
        std::process::id(),
        seq
    ));
    let mut opts = OpenOptions::new();
    opts.write(true).create_new(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        opts.mode(0o600);
        opts.custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC);
    }
    let mut f = opts
        .open(&tmp)
        .map_err(|e| format!("Failed to create temporary audit export: {e}"))?;
    if let Err(e) = f.write_all(contents).and_then(|_| f.sync_all()) {
        drop(f);
        let _ = std::fs::remove_file(&tmp);
        return Err(format!("Failed to write audit export: {e}"));
    }
    drop(f);

    match std::fs::symlink_metadata(target) {
        Ok(meta) if meta.file_type().is_symlink() || meta.is_dir() || !meta.file_type().is_file() => {
            let _ = std::fs::remove_file(&tmp);
            return Err("Audit export destination must not be a symlink or directory.".to_string());
        }
        Ok(_) => {}
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => {}
        Err(e) => {
            let _ = std::fs::remove_file(&tmp);
            return Err(format!("Could not verify audit export destination: {e}"));
        }
    }

    if let Err(e) = std::fs::rename(&tmp, target) {
        let _ = std::fs::remove_file(&tmp);
        return Err(format!("Failed to finalize audit export: {e}"));
    }
    #[cfg(unix)]
    {
        use std::ffi::CString;
        if let Ok(c_parent) = CString::new(parent.as_os_str().as_encoded_bytes()) {
            let fd = unsafe {
                libc::open(
                    c_parent.as_ptr(),
                    libc::O_RDONLY | libc::O_DIRECTORY | libc::O_NOFOLLOW | libc::O_CLOEXEC,
                )
            };
            if fd >= 0 {
                unsafe {
                    let _ = libc::fsync(fd);
                    libc::close(fd);
                }
            }
        }
    }
    Ok(())
}

#[tauri::command]
pub async fn mcp_export_audit(
    window: tauri::WebviewWindow,
    app: tauri::AppHandle,
    client_id: Option<String>,
    vm_id: Option<String>,
    state: State<'_, AppState>,
) -> Result<bool, CommandError> {
    let result: Result<_, String> = (|| {
        ensure_mcp_audit_export_window(window.label())?;
        // Only a native Save selection authorizes a write. Never accept a
        // destination from the WebView, even for an existing file.
        let Some(selection) = app.dialog().file()
            .set_title("Export MCP Audit Log")
            .set_file_name("sheepstation-mcp-audit.txt")
            .add_filter("Text Log", &["txt", "log"])
            .blocking_save_file()
        else {
            return Ok(false);
        };
        let raw_target = selection.into_path().map_err(|e| e.to_string())?;
        let target = validate_mcp_audit_export_path(&raw_target, &vm::vm_library_dir())?;
        let query = AuditQuery {
            client_id,
            vm_id,
            limit: None,
        };
        let text = state.mcp.audit.export_lines(&query)?.join("\n");
        write_audit_export_atomic(&target, text.as_bytes())?;
        Ok(true)
    })();
    result.map_err(CommandError::from)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::mcp::redact::sanitize_save_snapshot;
    use crate::snapshots::SnapshotSummary;

    #[test]
    fn a_client_shows_session_grants_apart_from_saved_ones() {
        use McpCapability::{AgentVerbs, ObserveUi, ReadFiles, RunScripts};
        let record = PairedClientRecord {
            client_id: "c1".into(),
            name: "Client".into(),
            token_sha256: String::new(),
            token_prefix: "p".into(),
            created_at_utc: "t".into(),
            last_used_at_utc: None,
            grants: [("mac-1".to_string(), [ObserveUi].into())].into(),
        };
        let views = build_client_views(vec![record], |id| {
            assert_eq!(id, "c1");
            [
                ("mac-1".to_string(), [ObserveUi, ReadFiles, RunScripts].into()),
                ("mac-2".to_string(), [AgentVerbs].into()),
                ("mac-3".to_string(), BTreeSet::new()),
            ]
            .into()
        });
        let got: Vec<_> = views[0].grants.iter()
            .map(|g| (g.vm_id.as_str(), g.session_only, g.capabilities.join(",")))
            .collect();
        // Listed once, as the one that lasts.
        assert_eq!(got, [
            ("mac-1", false, "observe_ui".to_string()),
            ("mac-1", true, "read_files,run_scripts".to_string()),
            ("mac-2", true, "agent_verbs".to_string()),
        ]);
    }

    #[test]
    fn title_update_is_retried_only_after_a_fast_failure() {
        let attempts = |results: &[(u64, bool)]| {
            let mut made = 0;
            retry_unless_hung(|| {
                let (secs, ok) = results[made];
                made += 1;
                std::thread::sleep(std::time::Duration::from_secs(secs));
                ok
            });
            made
        };
        assert_eq!(attempts(&[(0, false), (0, true)]), 2);
        assert_eq!(attempts(&[(0, false), (0, false), (0, false)]), 3);
        assert_eq!(attempts(&[(2, false)]), 1);
    }

    #[test]
    fn snapshot_summary_to_mcp_value_preserves_uuid_digest_and_timestamp() {
        let summary = SnapshotSummary {
            id: "snap-1".to_string(),
            name: Some("Before edit".to_string()),
            path: "/Users/alice/Library/Application Support/SheepStation/VMs/mac-1/snapshots/snap-1"
                .to_string(),
            snapshot_uuid: "uuid-real-987".to_string(),
            snapshot_digest: "sha256-real-abc".to_string(),
            created_unix_ms: 1_766_000_000_123,
            ram_size_bytes: 256 * 1024 * 1024,
            rom_version: "v02.28".to_string(),
            profile: "newworld-native-product-v0228".to_string(),
            machine_form_factor: "desktop".to_string(),
            machine_capability: None,
            clock_policy_mode: "host".to_string(),
            mac_address: "02:00:00:00:00:01".to_string(),
            disk_count: 1,
            writable_disk_count: 1,
            graphics_adapter: None,
            graphics_capability_version: None,
        };

        // Direct SnapshotSummary JSON uses camelCase via #[serde(rename_all = "camelCase")].
        let camel = serde_json::to_value(&summary).unwrap();
        assert_eq!(camel["snapshotUuid"], "uuid-real-987");
        assert_eq!(camel["snapshotDigest"], "sha256-real-abc");
        assert!(camel.get("snapshot_uuid").is_none());

        // AppMcpBackend::save_snapshot emits snake_case fields expected by MCP clients.
        let mcp_val = snapshot_summary_to_mcp_value(&summary);
        let sanitized = sanitize_save_snapshot(
            mcp_val["snapshot_uuid"].as_str().unwrap_or(""),
            mcp_val["snapshot_digest"].as_str().unwrap_or(""),
            mcp_val["created_unix_ms"].as_u64().unwrap_or(0),
        );
        assert_eq!(sanitized["snapshot_uuid"], "uuid-real-987");
        assert_eq!(sanitized["snapshot_digest"], "sha256-real-abc");
        assert_eq!(sanitized["created_unix_ms"], 1_766_000_000_123u64);
        assert!(sanitized.get("path").is_none());
    }

    #[test]
    fn mcp_audit_export_window_allows_only_app_settings() {
        assert!(ensure_mcp_audit_export_window("app-settings").is_ok());
        for other in ["main", "setup-assistant", "inspector-mac-1", "settings-mac-1", ""] {
            assert!(
                ensure_mcp_audit_export_window(other).is_err(),
                "window label {other:?} must be refused"
            );
        }
    }

    #[test]
    fn mcp_audit_export_path_validation_and_atomic_write() {
        let base = std::env::temp_dir().join(format!(
            "ss-mcp-audit-export-test-{}",
            std::process::id()
        ));
        let _ = std::fs::remove_dir_all(&base);
        let lib_dir = base.join("library");
        let out_dir = base.join("exports");
        std::fs::create_dir_all(&lib_dir).unwrap();
        std::fs::create_dir_all(&out_dir).unwrap();

        // Positive controls: new .txt and .log files outside library dir.
        let txt_path = validate_mcp_audit_export_path(&out_dir.join("audit.txt"), &lib_dir)
            .expect("valid .txt path");
        assert!(txt_path.ends_with("audit.txt"));
        let log_path = validate_mcp_audit_export_path(&out_dir.join("Audit.LOG"), &lib_dir)
            .expect("valid .LOG path");
        assert!(log_path.ends_with("Audit.LOG"));

        // Negative controls: relative, traversal, dotfile, wrong extension, inside library, dir, symlink.
        assert!(validate_mcp_audit_export_path(Path::new("relative.txt"), &lib_dir).is_err());
        assert!(
            validate_mcp_audit_export_path(&out_dir.join("..").join("exports").join("a.txt"), &lib_dir)
                .is_err()
        );
        assert!(validate_mcp_audit_export_path(&out_dir.join(".hidden.txt"), &lib_dir).is_err());
        assert!(validate_mcp_audit_export_path(&out_dir.join("audit.json"), &lib_dir).is_err());
        assert!(validate_mcp_audit_export_path(&out_dir.join("audit"), &lib_dir).is_err());
        assert!(validate_mcp_audit_export_path(&lib_dir.join("audit.txt"), &lib_dir).is_err());
        let nested_lib = lib_dir.join("vm-1");
        std::fs::create_dir_all(&nested_lib).unwrap();
        assert!(validate_mcp_audit_export_path(&nested_lib.join("audit.txt"), &lib_dir).is_err());

        let existing_dir = out_dir.join("dir.txt");
        std::fs::create_dir_all(&existing_dir).unwrap();
        assert!(validate_mcp_audit_export_path(&existing_dir, &lib_dir).is_err());

        #[cfg(unix)]
        {
            let victim = out_dir.join("victim.txt");
            std::fs::write(&victim, b"untouched").unwrap();
            let link = out_dir.join("link.txt");
            std::os::unix::fs::symlink(&victim, &link).unwrap();
            assert!(validate_mcp_audit_export_path(&link, &lib_dir).is_err());
            assert!(write_audit_export_atomic(&link, b"new").is_err());
            assert_eq!(std::fs::read(&victim).unwrap(), b"untouched");
        }

        // Atomic write creates 0600 file and leaves no stray temp files.
        write_audit_export_atomic(&txt_path, b"line1\nline2").expect("atomic write");
        assert_eq!(std::fs::read_to_string(&txt_path).unwrap(), "line1\nline2");
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            let mode = std::fs::metadata(&txt_path).unwrap().permissions().mode() & 0o777;
            assert_eq!(mode, 0o600);
        }
        // Overwriting an existing regular file atomically replaces contents.
        write_audit_export_atomic(&txt_path, b"updated").expect("atomic overwrite");
        assert_eq!(std::fs::read_to_string(&txt_path).unwrap(), "updated");
        let leftovers: Vec<_> = std::fs::read_dir(&out_dir)
            .unwrap()
            .filter_map(|e| e.ok())
            .filter(|e| e.file_name().to_string_lossy().starts_with(".mcp-audit-export."))
            .collect();
        assert!(leftovers.is_empty(), "temp files must be cleaned up");

        let _ = std::fs::remove_dir_all(&base);
    }
}
