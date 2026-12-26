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
use crate::mcp::tools::{CapturedFrame, MacStatusInfo, MacSummary, McpBackend, ToolError};
use crate::rpc_client::{GuestAgentReply, GuestAgentRequest};
use crate::supervisor::{with_borrowed_rpc, AppState};
use crate::vm;
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::collections::HashMap;
use std::fs::OpenOptions;
use std::io::Write;
use tauri_plugin_dialog::DialogExt;
use std::sync::atomic::Ordering;
use tauri::{Emitter, Manager, State};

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

pub(crate) struct AppMcpBackend {
    app: tauri::AppHandle,
}

impl AppMcpBackend {
    pub(crate) fn new(app: tauri::AppHandle) -> Self {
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
        rpc_backend::input_pointer_for_dir(&vm::vm_dir_for(vm_id), x, y)
    }

    fn input_button(&self, vm_id: &str, button: i32, down: bool) -> Result<(), ToolError> {
        rpc_backend::input_button_for_dir(&vm::vm_dir_for(vm_id), button, down)
    }

    fn input_key(&self, vm_id: &str, mac_keycode: i32, down: bool) -> Result<(), ToolError> {
        rpc_backend::input_key_for_dir(&vm::vm_dir_for(vm_id), mac_keycode, down)
    }

    fn input_cursor_point(&self, vm_id: &str) -> Result<(i32, i32), ToolError> {
        rpc_backend::input_cursor_point_for_dir(&vm::vm_dir_for(vm_id))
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
        rpc_backend::agent_request_for_dir(&vm::vm_dir_for(vm_id), request)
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
    let base_title = if let Some(os) = profile.os_version.as_deref() {
        format!("{} — {}", os, profile.name)
    } else {
        profile.name.clone()
    };
    let title = match status {
        Some(ref st) if st.paused_by_user => {
            format!("{} [Remote Control Paused: {}]", base_title, st.client_name)
        }
        Some(ref st) => format!("{} [Remote Control: {}]", base_title, st.client_name),
        None => base_title,
    };
    for attempt in 0..3 {
        let res = with_borrowed_rpc(state, vm_id, |client| client.set_window_title(&title));
        match res {
            Ok(_) => break,
            Err(_) if attempt < 2 => std::thread::sleep(std::time::Duration::from_millis(20)),
            Err(_) => break,
        }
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

fn build_client_views(records: Vec<PairedClientRecord>) -> Vec<McpPairedClientView> {
    let vm_names: HashMap<String, String> = vm::list_profiles()
        .into_iter()
        .map(|p| (p.id, p.name))
        .collect();
    records
        .into_iter()
        .map(|c| {
            let grants = c
                .grants
                .into_iter()
                .map(|(vm_id, caps)| McpClientGrant {
                    vm_name: vm_names
                        .get(&vm_id)
                        .cloned()
                        .unwrap_or_else(|| vm_id.clone()),
                    vm_id,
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
    Ok(build_client_views(state.mcp.clients.list_clients()))
}

#[tauri::command]
pub fn mcp_pair_client(
    name: String,
    state: State<'_, AppState>,
) -> Result<McpPairResult, CommandError> {
    let result: Result<_, String> = (|| {
        let (record, token) = state.mcp.clients.pair_client(&name)?;
        let client = build_client_views(vec![record])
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
        let client = build_client_views(vec![record])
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
        state
            .mcp
            .clients
            .revoke_client_grant(&client_id, &vm_id, cap)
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
    app: tauri::AppHandle,
) -> Result<(), CommandError> {
    let pressed = state.mcp.control.manual_pause(&vm_id);
    if !pressed.buttons.is_empty() || !pressed.keys.is_empty() {
        let vm_dir = vm::vm_dir_for(&vm_id);
        for button in pressed.buttons {
            let _ = rpc_backend::input_button_for_dir(&vm_dir, button, false);
        }
        for keycode in pressed.keys {
            let _ = rpc_backend::input_key_for_dir(&vm_dir, keycode, false);
        }
    }
    sync_mcp_chrome_for_vm(&app, &state, &vm_id);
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

#[tauri::command]
pub async fn mcp_export_audit(
    app: tauri::AppHandle,
    client_id: Option<String>,
    vm_id: Option<String>,
    state: State<'_, AppState>,
) -> Result<bool, CommandError> {
    let result: Result<_, String> = (|| {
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
        let target = selection.into_path().map_err(|e| e.to_string())?;
        let query = AuditQuery {
            client_id,
            vm_id,
            limit: None,
        };
        let text = state.mcp.audit.export_lines(&query)?.join("\n");
        let mut opts = OpenOptions::new();
        opts.write(true).create(true).truncate(true);
        #[cfg(unix)]
        {
            use std::os::unix::fs::OpenOptionsExt;
            opts.mode(0o600);
            opts.custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC);
        }
        let mut f = opts
            .open(&target)
            .map_err(|e| format!("Failed to write audit export: {e}"))?;
        f.write_all(text.as_bytes())
            .map_err(|e| format!("Failed to flush audit export: {e}"))?;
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
}
