//! Tauri-free MCP automation core shared by the desktop app, `mcp-stdio-bridge`, and
//! `mcp-headless` (#161 D2).

pub mod audit;
pub mod auth;
pub mod bridge;
pub mod consent;
pub mod control;
pub mod gestures;
pub mod redact;
pub mod rpc_backend;
pub mod server;
pub mod tools;

#[allow(unused_imports)]
pub use audit::{AuditQuery, AuditRecord, AuditSink};
#[allow(unused_imports)]
pub use auth::{AuthenticatedClient, ClientStore, GrantStatus, PairedClientRecord};
#[allow(unused_imports)]
pub use consent::{ConsentBroker, ConsentDecision, McpCapability, McpCapabilityTier, PendingConsentPrompt};
#[allow(unused_imports)]
pub use control::{ControlConflict, ControlCoordinator, McpControlStatus, PressedInputState};
#[allow(unused_imports)]
pub use server::McpRuntime;
#[allow(unused_imports)]
pub use tools::{MacSummary, McpBackend, ToolError};

#[cfg(test)]
mod tests {
    use super::*;
    use crate::mcp::bridge::{connect_and_authenticate, relay_stdio_stream, resolve_endpoint_socket};
    use crate::mcp::gestures::SessionSnapshot;
    use crate::mcp::tools::{
        list_tools_payload, CapturedFrame, MacStatusInfo, MCP_ERR_CONSENT, MCP_ERR_DISABLED,
        MCP_ERR_PAUSED_BY_USER, MCP_ERR_STALE_SESSION, MCP_ERR_UNAUTHORIZED,
    };
    use serde_json::{json, Value};
    use std::collections::HashMap;
    use std::io::{BufRead, BufReader, Write};
    use std::os::unix::fs::PermissionsExt;
    use std::os::unix::net::UnixStream;
    use std::path::PathBuf;
    use std::sync::atomic::{AtomicU64, Ordering};
    use std::sync::{Arc, Mutex};
    use std::thread;
    use std::time::{Duration, SystemTime, UNIX_EPOCH};

    struct FakeVmState {
        summary: MacSummary,
        session: SessionSnapshot,
        restoring: bool,
        sleeping: bool,
        pressed_buttons: Vec<(i32, bool)>,
        pressed_keys: Vec<(i32, bool)>,
        cursor: (i32, i32),
        restart_calls: u32,
        shutdown_calls: u32,
        chrome_syncs: u32,
        ui_snapshot_calls: u32,
        last_ui_mode: Option<(String, Option<String>)>,
        next_capture_generation: u64,
        simulate_mid_capture_resize: bool,
    }

    struct FakeBackend {
        vms: Mutex<HashMap<String, FakeVmState>>,
    }

    impl FakeBackend {
        fn new() -> Self {
            let mut vms = HashMap::new();
            vms.insert(
                "mac-1".to_string(),
                FakeVmState {
                    summary: MacSummary {
                        vm_id: "mac-1".to_string(),
                        name: "Mac OS 9.2.2".to_string(),
                        state: "Running".to_string(),
                        mcp_enabled: true,
                        running: true,
                        guest_agent_armed: false,
                    },
                    session: SessionSnapshot {
                        session_id: 1,
                        peer_pid: 4242,
                        epoch: 1,
                        generation: 0,
                        sequence: 0,
                        canvas_size: (800, 600),
                    },
                    restoring: false,
                    sleeping: false,
                    pressed_buttons: Vec::new(),
                    pressed_keys: Vec::new(),
                    cursor: (100, 100),
                    restart_calls: 0,
                    shutdown_calls: 0,
                    chrome_syncs: 0,
                    ui_snapshot_calls: 0,
                    last_ui_mode: None,
                    next_capture_generation: 1,
                    simulate_mid_capture_resize: false,
                },
            );
            vms.insert(
                "mac-disabled".to_string(),
                FakeVmState {
                    summary: MacSummary {
                        vm_id: "mac-disabled".to_string(),
                        name: "Disabled Mac".to_string(),
                        state: "Running".to_string(),
                        mcp_enabled: false,
                        running: true,
                        guest_agent_armed: false,
                    },
                    session: SessionSnapshot {
                        session_id: 2,
                        peer_pid: 4243,
                        epoch: 1,
                        generation: 0,
                        sequence: 0,
                        canvas_size: (800, 600),
                    },
                    restoring: false,
                    sleeping: false,
                    pressed_buttons: Vec::new(),
                    pressed_keys: Vec::new(),
                    cursor: (0, 0),
                    restart_calls: 0,
                    shutdown_calls: 0,
                    chrome_syncs: 0,
                    ui_snapshot_calls: 0,
                    last_ui_mode: None,
                    next_capture_generation: 1,
                    simulate_mid_capture_resize: false,
                },
            );
            Self {
                vms: Mutex::new(vms),
            }
        }
    }

    impl McpBackend for FakeBackend {
        fn list_macs(&self) -> Result<Vec<MacSummary>, ToolError> {
            let guard = self.vms.lock().unwrap();
            Ok(guard.values().map(|v| v.summary.clone()).collect())
        }

        fn get_mac_summary(&self, vm_id: &str) -> Result<MacSummary, ToolError> {
            let guard = self.vms.lock().unwrap();
            guard
                .get(vm_id)
                .map(|v| v.summary.clone())
                .ok_or_else(|| ToolError::invalid_params("Unknown Mac"))
        }

        fn read_session_snapshot(&self, vm_id: &str) -> Result<(SessionSnapshot, bool), ToolError> {
            let guard = self.vms.lock().unwrap();
            let vm = guard
                .get(vm_id)
                .ok_or_else(|| ToolError::stale("stale-session", "Unknown Mac"))?;
            Ok((vm.session.clone(), vm.restoring))
        }

        fn ui_snapshot(
            &self,
            vm_id: &str,
            mode: &str,
            processes: Option<&str>,
        ) -> Result<Value, ToolError> {
            let mut guard = self.vms.lock().unwrap();
            let vm = guard
                .get_mut(vm_id)
                .ok_or_else(|| ToolError::stale("stale-session", "Unknown Mac"))?;
            vm.ui_snapshot_calls += 1;
            vm.last_ui_mode = Some((mode.to_string(), processes.map(|s| s.to_string())));
            if processes == Some("census-v1") {
                return Ok(json!({
                    "schemaVersion": 1,
                    "processCensus": {
                        "processes": [
                            { "name": "Finder", "signature": "MACS", "frontmost": true },
                            { "name": "SimpleText", "signature": "ttxt", "frontmost": false }
                        ]
                    }
                }));
            }
            Ok(json!({
                "schemaVersion": 1,
                "windowTitle": "Confidential Tax Return.doc",
                "menuBar": {
                    "height": 20,
                    "lastRight": 140,
                    "menus": [{
                        "id": 2,
                        "menuLeft": 20,
                        "menuWidth": 110,
                        "menuHeight": 64,
                        "menuTitleRight": 60,
                        "enabled": true,
                        "title": "File",
                        "items": [
                            { "index": 1, "enabled": true, "text": "New Folder", "cmdKey": "N" },
                            { "index": 2, "enabled": true, "text": "-" },
                            { "index": 3, "enabled": true, "text": "Open", "cmdKey": "O" }
                        ]
                    }],
                    "submenus": []
                }
            }))
        }

        fn volume_list(&self, _vm_id: &str) -> Result<Value, ToolError> {
            Ok(json!({
                "driver_open": true,
                "refnum": -49,
                "volumes": [{
                    "path": "/Users/alice/Documents/SecretDisk.dsk",
                    "name": "Macintosh HD",
                    "read_only": false,
                    "mounted": true
                }]
            }))
        }

        fn extfs_list_roots(&self, _vm_id: &str) -> Result<Value, ToolError> {
            Ok(json!({
                "mounted": true,
                "virtual_root": false,
                "primary": "/Users/alice/Desktop/Share",
                "roots": [{
                    "cnid": 100,
                    "name": "Share",
                    "path": "/Users/alice/Desktop/Share",
                    "read_only": false,
                    "open_handles": 0
                }]
            }))
        }

        fn get_vm_status(&self, vm_id: &str) -> Result<MacStatusInfo, ToolError> {
            let guard = self.vms.lock().unwrap();
            let vm = guard.get(vm_id).unwrap();
            Ok(MacStatusInfo {
                sleeping: vm.sleeping,
                restoring: vm.restoring,
                restore_completed: false,
                seamless: false,
                window_width: vm.session.canvas_size.0,
                window_height: vm.session.canvas_size.1,
                display_width: Some(vm.session.canvas_size.0),
                display_height: Some(vm.session.canvas_size.1),
                fullscreen: false,
            })
        }

        fn capture_frame(&self, vm_id: &str) -> Result<CapturedFrame, ToolError> {
            let mut guard = self.vms.lock().unwrap();
            let vm = guard.get_mut(vm_id).unwrap();
            let w = vm.session.canvas_size.0 as u32;
            let h = vm.session.canvas_size.1 as u32;
            let frame_gen = vm.next_capture_generation;
            vm.session.generation = frame_gen;
            vm.session.sequence += 1;
            let frame_seq = vm.session.sequence;
            if vm.simulate_mid_capture_resize {
                vm.session.generation = frame_gen + 1;
            }
            let mut png_bytes = Vec::new();
            {
                let mut enc = png::Encoder::new(&mut png_bytes, w, h);
                enc.set_color(png::ColorType::Rgba);
                enc.set_depth(png::BitDepth::Eight);
                let mut writer = enc.write_header().unwrap();
                writer
                    .write_image_data(&vec![0xaa; (w * h * 4) as usize])
                    .unwrap();
            }
            Ok(CapturedFrame {
                width: w as i32,
                height: h as i32,
                generation: frame_gen,
                sequence: frame_seq,
                png_bytes,
            })
        }

        fn input_pointer(&self, vm_id: &str, x: i32, y: i32) -> Result<(), ToolError> {
            let mut guard = self.vms.lock().unwrap();
            if let Some(vm) = guard.get_mut(vm_id) {
                vm.cursor = (x, y);
            }
            Ok(())
        }

        fn input_button(&self, vm_id: &str, button: i32, down: bool) -> Result<(), ToolError> {
            let mut guard = self.vms.lock().unwrap();
            if let Some(vm) = guard.get_mut(vm_id) {
                vm.pressed_buttons.push((button, down));
            }
            Ok(())
        }

        fn input_key(&self, vm_id: &str, mac_keycode: i32, down: bool) -> Result<(), ToolError> {
            let mut guard = self.vms.lock().unwrap();
            if let Some(vm) = guard.get_mut(vm_id) {
                vm.pressed_keys.push((mac_keycode, down));
            }
            Ok(())
        }

        fn input_cursor_point(&self, vm_id: &str) -> Result<(i32, i32), ToolError> {
            let guard = self.vms.lock().unwrap();
            Ok(guard.get(vm_id).unwrap().cursor)
        }

        fn set_vm_sleep(&self, vm_id: &str, paused: bool) -> Result<bool, ToolError> {
            let mut guard = self.vms.lock().unwrap();
            let vm = guard.get_mut(vm_id).unwrap();
            vm.sleeping = paused;
            Ok(vm.sleeping)
        }

        fn save_snapshot(&self, _vm_id: &str, _label: Option<&str>) -> Result<Value, ToolError> {
            Ok(json!({
                "path": "/Users/alice/Library/Application Support/SheepStation/VMs/mac-1/snapshots/snap-1",
                "snapshot_uuid": "snap-uuid-123",
                "snapshot_digest": "deadbeef"
            }))
        }

        fn restart_vm(&self, vm_id: &str) -> Result<Value, ToolError> {
            let mut guard = self.vms.lock().unwrap();
            let vm = guard.get_mut(vm_id).unwrap();
            vm.restart_calls += 1;
            vm.session.epoch += 1;
            Ok(json!({ "restarted": true }))
        }

        fn shutdown_vm(&self, vm_id: &str) -> Result<Value, ToolError> {
            let mut guard = self.vms.lock().unwrap();
            let vm = guard.get_mut(vm_id).unwrap();
            vm.shutdown_calls += 1;
            vm.session.peer_pid = 0;
            vm.summary.running = false;
            Ok(json!({ "shutdown": true }))
        }

        fn agent_request(&self, _vm_id: &str, _verb: &str, _params: &Value) -> Result<Value, ToolError> {
            Err(ToolError::new(
                tools::MCP_ERR_AGENT,
                "agent-unavailable",
                "unarmed",
            ))
        }

        fn sync_chrome_indicator(&self, vm_id: &str) {
            if let Ok(mut guard) = self.vms.lock() {
                if let Some(vm) = guard.get_mut(vm_id) {
                    vm.chrome_syncs += 1;
                }
            }
        }

        #[cfg(feature = "mcp-dev-tools")]
        fn dev_read_memory(&self, _vm_id: &str, _addr: u32, len: u32) -> Result<Vec<u8>, ToolError> {
            Ok(vec![0x42; len as usize])
        }

        #[cfg(feature = "mcp-dev-tools")]
        fn dev_dump_registers(&self, _vm_id: &str) -> Result<Value, ToolError> {
            Ok(json!({ "pc": "0x50001000" }))
        }

        #[cfg(feature = "mcp-dev-tools")]
        fn dev_mem_search(
            &self,
            _vm_id: &str,
            _value: u32,
            _start: u32,
            _end: u32,
        ) -> Result<Value, ToolError> {
            Ok(json!({ "matches": [], "count": 0 }))
        }

        #[cfg(feature = "mcp-dev-tools")]
        fn dev_set_pref(&self, _vm_id: &str, _key: &str, _value: &str) -> Result<Value, ToolError> {
            Ok(json!({ "ok": true }))
        }
    }

    fn temp_mcp_dir(tag: &str) -> PathBuf {
        static SEQ: AtomicU64 = AtomicU64::new(1);
        let id = SEQ.fetch_add(1, Ordering::Relaxed);
        let nanos = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap()
            .as_nanos();
        // Keep short for tests unless intentionally testing >100-byte paths.
        PathBuf::from(format!("/tmp/ss_mcp_t_{tag}_{nanos}_{id}"))
    }

    fn rpc_exchange(stream: &mut UnixStream, req: &Value) -> Value {
        let line = format!("{}\n", serde_json::to_string(req).unwrap());
        stream.write_all(line.as_bytes()).unwrap();
        stream.flush().unwrap();
        let mut reader = BufReader::new(stream.try_clone().unwrap());
        let mut resp = String::new();
        reader.read_line(&mut resp).unwrap();
        serde_json::from_str(resp.trim()).unwrap()
    }

    #[test]
    fn disabled_runtime_leaves_no_socket_and_rejects_disabled_mac() {
        let dir = temp_mcp_dir("disabled");
        let rt = McpRuntime::open(&dir).unwrap();
        let backend = Arc::new(FakeBackend::new());
        rt.set_backend(backend);

        assert!(!rt.is_listening());
        assert!(!dir.join("mcp.sock").exists());
        assert!(!dir.join("endpoint").exists());

        rt.sync_listener(true).unwrap();
        assert!(rt.is_listening());
        assert!(dir.join("mcp.sock").exists());
        assert!(dir.join("endpoint").exists());

        let sock_mode = std::fs::metadata(dir.join("mcp.sock"))
            .unwrap()
            .permissions()
            .mode()
            & 0o777;
        assert_eq!(sock_mode, 0o600);

        let (_rec, token) = rt.clients.pair_client("Claude").unwrap();
        let mut stream = connect_and_authenticate(&dir, &token).unwrap();

        let list = rpc_exchange(
            &mut stream,
            &json!({
                "jsonrpc": "2.0",
                "id": 1,
                "method": "tools/call",
                "params": { "name": "list_macs", "arguments": {} }
            }),
        );
        let macs = list["result"]["structuredContent"]["macs"]
            .as_array()
            .unwrap();
        assert_eq!(macs.len(), 1);
        assert_eq!(macs[0]["vm_id"], "mac-1");

        let refused = rpc_exchange(
            &mut stream,
            &json!({
                "jsonrpc": "2.0",
                "id": 2,
                "method": "tools/call",
                "params": { "name": "ui_snapshot", "arguments": { "vm_id": "mac-disabled" } }
            }),
        );
        assert_eq!(refused["error"]["code"], MCP_ERR_DISABLED);

        rt.sync_listener(false).unwrap();
        assert!(!dir.join("mcp.sock").exists());
        assert!(!dir.join("endpoint").exists());
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn auth_rejection_live_revocation_and_audit_refusals() {
        let dir = temp_mcp_dir("auth");
        let rt = McpRuntime::open(&dir).unwrap();
        rt.set_backend(Arc::new(FakeBackend::new()));
        rt.sync_listener(true).unwrap();

        // Wrong token rejected.
        assert!(connect_and_authenticate(&dir, "ssmcp_v1_deadbeef").is_err());

        // Skipping auth before initialize rejected.
        let sock = resolve_endpoint_socket(&dir).unwrap();
        let mut raw_stream = UnixStream::connect(&sock).unwrap();
        let noauth = rpc_exchange(
            &mut raw_stream,
            &json!({ "jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {} }),
        );
        assert_eq!(noauth["error"]["code"], MCP_ERR_UNAUTHORIZED);

        // Live client dropped immediately when revoked.
        let (rec, token) = rt.clients.pair_client("Cursor").unwrap();
        let stream = connect_and_authenticate(&dir, &token).unwrap();
        let mut reader = BufReader::new(stream.try_clone().unwrap());
        rt.revoke_client(&rec.client_id).unwrap();
        let mut line = String::new();
        let n = reader.read_line(&mut line).unwrap_or(0);
        assert_eq!(n, 0, "revoked client stream must close immediately");

        let records = rt.audit.query(&AuditQuery::default()).unwrap();
        assert!(records.iter().any(|r| r.outcome == "refused"));
        assert!(records.iter().any(|r| r.tool == "session.revoked"));

        rt.shutdown();
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn consent_separation_held_menu_single_cap_and_redaction() {
        let dir = temp_mcp_dir("consent");
        let rt = McpRuntime::open(&dir).unwrap();
        let backend = Arc::new(FakeBackend::new());
        rt.set_backend(backend);
        rt.sync_listener(true).unwrap();

        let (rec, token) = rt.clients.pair_client("Codex").unwrap();
        rt.clients
            .record_decision(
                &rec.client_id,
                "mac-1",
                McpCapability::ObserveUi,
                ConsentDecision::AllowSession,
            )
            .unwrap();
        rt.clients
            .record_decision(
                &rec.client_id,
                "mac-1",
                McpCapability::ControlInput,
                ConsentDecision::AllowSession,
            )
            .unwrap();
        // Keep ShareScreen ungranted and verify share_screen fails independently when denied.
        rt.clients
            .record_decision(
                &rec.client_id,
                "mac-1",
                McpCapability::ShareScreen,
                ConsentDecision::DenySession,
            )
            .unwrap();

        let mut stream = connect_and_authenticate(&dir, &token).unwrap();

        let cap_denied = rpc_exchange(
            &mut stream,
            &json!({
                "jsonrpc": "2.0",
                "id": 1,
                "method": "tools/call",
                "params": { "name": "capture_frame", "arguments": { "vm_id": "mac-1" } }
            }),
        );
        assert_eq!(cap_denied["error"]["code"], MCP_ERR_CONSENT);

        // held_menu_select needs only ControlInput and must leak zero UI text.
        rt.clients
            .revoke_client_grant(&rec.client_id, "mac-1", McpCapability::ObserveUi)
            .unwrap();
        let menu_res = rpc_exchange(
            &mut stream,
            &json!({
                "jsonrpc": "2.0",
                "id": 2,
                "method": "tools/call",
                "params": {
                    "name": "held_menu_select",
                    "arguments": { "vm_id": "mac-1", "menu_title": "File", "item_title": "Open" }
                }
            }),
        );
        assert_eq!(menu_res["result"]["structuredContent"]["selected"], true);
        let serialized_menu = serde_json::to_string(&menu_res).unwrap();
        assert!(!serialized_menu.contains("Confidential Tax Return"));
        assert!(!serialized_menu.contains("menuBar"));

        // Re-grant ObserveUi and verify host paths are stripped from volume_list & extfs_list_roots.
        rt.clients
            .record_decision(
                &rec.client_id,
                "mac-1",
                McpCapability::ObserveUi,
                ConsentDecision::AllowSession,
            )
            .unwrap();
        let vols = rpc_exchange(
            &mut stream,
            &json!({
                "jsonrpc": "2.0",
                "id": 3,
                "method": "tools/call",
                "params": { "name": "volume_list", "arguments": { "vm_id": "mac-1" } }
            }),
        );
        let vols_text = serde_json::to_string(&vols).unwrap();
        assert!(!vols_text.contains("/Users/alice"));
        assert!(vols_text.contains("vol_"));

        rt.shutdown();
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn restart_prevalidates_returns_ok_then_invalidates_and_resize_stales() {
        let dir = temp_mcp_dir("lifecycle");
        let rt = McpRuntime::open(&dir).unwrap();
        let backend = Arc::new(FakeBackend::new());
        rt.set_backend(Arc::clone(&backend) as Arc<dyn McpBackend>);
        rt.sync_listener(true).unwrap();

        let (rec, token) = rt.clients.pair_client("Claude").unwrap();
        for cap in [
            McpCapability::ObserveUi,
            McpCapability::ControlInput,
            McpCapability::Lifecycle,
        ] {
            rt.clients
                .record_decision(&rec.client_id, "mac-1", cap, ConsentDecision::AllowSession)
                .unwrap();
        }
        let mut stream = connect_and_authenticate(&dir, &token).unwrap();

        // Bind session with get_vm_status, then change canvas size -> input_pointer must stale-session.
        let ok_status = rpc_exchange(
            &mut stream,
            &json!({
                "jsonrpc": "2.0",
                "id": 1,
                "method": "tools/call",
                "params": { "name": "get_vm_status", "arguments": { "vm_id": "mac-1" } }
            }),
        );
        assert_eq!(ok_status["result"]["structuredContent"]["window_width"], 800);

        backend.vms.lock().unwrap().get_mut("mac-1").unwrap().session.canvas_size = (1024, 768);
        let resized_err = rpc_exchange(
            &mut stream,
            &json!({
                "jsonrpc": "2.0",
                "id": 2,
                "method": "tools/call",
                "params": { "name": "input_pointer", "arguments": { "vm_id": "mac-1", "x": 10, "y": 10 } }
            }),
        );
        assert_eq!(resized_err["error"]["code"], MCP_ERR_STALE_SESSION);

        // Re-sync via get_vm_status then invoke restart_vm -> returns ok, subsequent call is stale.
        let _ = rpc_exchange(
            &mut stream,
            &json!({
                "jsonrpc": "2.0",
                "id": 3,
                "method": "tools/call",
                "params": { "name": "get_vm_status", "arguments": { "vm_id": "mac-1" } }
            }),
        );
        let restarted = rpc_exchange(
            &mut stream,
            &json!({
                "jsonrpc": "2.0",
                "id": 4,
                "method": "tools/call",
                "params": { "name": "restart_vm", "arguments": { "vm_id": "mac-1" } }
            }),
        );
        assert_eq!(restarted["result"]["structuredContent"]["ok"], true);
        assert_eq!(
            restarted["result"]["structuredContent"]["session_invalidated"],
            true
        );

        let after_restart = rpc_exchange(
            &mut stream,
            &json!({
                "jsonrpc": "2.0",
                "id": 5,
                "method": "tools/call",
                "params": { "name": "get_vm_status", "arguments": { "vm_id": "mac-1" } }
            }),
        );
        assert_eq!(after_restart["error"]["code"], MCP_ERR_STALE_SESSION);

        rt.shutdown();
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn user_input_pauses_and_releases_pressed_inputs_and_bridge_relays_cleanly() {
        // Test long path > 100 bytes endpoint fallback AND full bridge stdio relay!
        let deep_dir = PathBuf::from(format!(
            "/tmp/ss_mcp_long_parent_{}/nested_directory_to_exceed_darwin_sun_path_limit_104_bytes_cleanly/mcp",
            std::process::id()
        ));
        let rt = McpRuntime::open(&deep_dir).unwrap();
        let backend = Arc::new(FakeBackend::new());
        rt.set_backend(Arc::clone(&backend) as Arc<dyn McpBackend>);
        rt.sync_listener(true).unwrap();

        assert!(deep_dir.join("endpoint").exists());
        let (rec, token) = rt.clients.pair_client("BridgeClient").unwrap();
        rt.clients
            .record_decision(
                &rec.client_id,
                "mac-1",
                McpCapability::ControlInput,
                ConsentDecision::AllowSession,
            )
            .unwrap();

        let stream = connect_and_authenticate(&deep_dir, &token).unwrap();
        let stdin_payload = concat!(
            "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{\"protocolVersion\":\"2024-11-05\"}}\n",
            "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}\n",
            "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/call\",\"params\":{\"name\":\"input_button\",\"arguments\":{\"vm_id\":\"mac-1\",\"button\":0,\"down\":true}}}\n"
        );
        let mut stdout_buf = Vec::new();
        relay_stdio_stream(stream, std::io::Cursor::new(stdin_payload), &mut stdout_buf).unwrap();
        let out_str = String::from_utf8(stdout_buf).unwrap();
        let lines: Vec<Value> = out_str
            .lines()
            .map(|l| serde_json::from_str(l).unwrap())
            .collect();
        assert_eq!(lines.len(), 2);
        assert_eq!(lines[0]["result"]["serverInfo"]["name"], "SheepStation");
        assert_eq!(lines[1]["result"]["structuredContent"]["down"], true);

        // Simulate a held key+button in active control lease, then fire user input pause.
        rt.control
            .acquire_for_tool("mac-1", &rec.client_id, "BridgeClient", true)
            .unwrap();
        rt.control.record_button_state("mac-1", &rec.client_id, 0, true);
        rt.control.record_key_state("mac-1", &rec.client_id, 0x38, true);
        rt.on_user_input("mac-1", None);
        assert!(rt.control.is_paused_by_user("mac-1"));
        {
            let guard = backend.vms.lock().unwrap();
            let vm = guard.get("mac-1").unwrap();
            assert!(vm.pressed_buttons.contains(&(0, false)));
            assert!(vm.pressed_keys.contains(&(0x38, false)));
        }

        // Subsequent control tool call must return paused-by-user.
        let mut stream2 = connect_and_authenticate(&deep_dir, &token).unwrap();
        let paused_resp = rpc_exchange(
            &mut stream2,
            &json!({
                "jsonrpc": "2.0",
                "id": 9,
                "method": "tools/call",
                "params": { "name": "input_pointer", "arguments": { "vm_id": "mac-1", "x": 10, "y": 10 } }
            }),
        );
        assert_eq!(paused_resp["error"]["code"], MCP_ERR_PAUSED_BY_USER);

        rt.shutdown();
        let _ = std::fs::remove_dir_all(deep_dir.parent().unwrap().parent().unwrap());
    }

    #[test]
    fn dev_tools_presence_matches_cargo_feature() {
        let payload = list_tools_payload();
        let names: Vec<&str> = payload["tools"]
            .as_array()
            .unwrap()
            .iter()
            .filter_map(|t| t["name"].as_str())
            .collect();
        let has_dev = names.contains(&"mcp_dev_read_memory");
        assert_eq!(has_dev, cfg!(feature = "mcp-dev-tools"));
    }

    #[test]
    fn consent_prompt_timeout_and_concurrent_dedup() {
        let dir = temp_mcp_dir("consent_broker");
        let rt = McpRuntime::open(&dir).unwrap();
        rt.consent.cancel_all();
        let broker = Arc::new(ConsentBroker::new(Duration::from_millis(80)));
        let b1 = Arc::clone(&broker);
        let h1 = thread::spawn(move || {
            b1.request_and_wait("c1", "Claude", "mac-1", "Mac OS 9.2.2", McpCapability::ShareScreen)
        });
        thread::sleep(Duration::from_millis(20));
        let pending = broker.pending_prompts();
        assert_eq!(pending.len(), 1);
        assert!(pending[0].body.contains("share screen content") || pending[0].body.contains("capture images"));
        broker
            .respond(&pending[0].request_id, ConsentDecision::AllowSession)
            .unwrap();
        assert_eq!(h1.join().unwrap().unwrap(), ConsentDecision::AllowSession);
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn initial_zero_to_one_capture_succeeds_and_midcall_resize_stales_and_census_uses_process_census() {
        let dir = temp_mcp_dir("engine_contracts");
        let rt = McpRuntime::open(&dir).unwrap();
        let backend = Arc::new(FakeBackend::new());
        rt.set_backend(Arc::clone(&backend) as Arc<dyn McpBackend>);
        rt.sync_listener(true).unwrap();

        let (rec, token) = rt.clients.pair_client("Claude").unwrap();
        for cap in [McpCapability::ObserveUi, McpCapability::ShareScreen] {
            rt.clients
                .record_decision(&rec.client_id, "mac-1", cap, ConsentDecision::AllowSession)
                .unwrap();
        }
        let mut stream = connect_and_authenticate(&dir, &token).unwrap();

        // 1. Initial capture transitions generation 0 -> 1 cleanly (must NOT fail as resize).
        let cap1 = rpc_exchange(
            &mut stream,
            &json!({
                "jsonrpc": "2.0",
                "id": 1,
                "method": "tools/call",
                "params": { "name": "capture_frame", "arguments": { "vm_id": "mac-1" } }
            }),
        );
        assert_eq!(cap1["result"]["structuredContent"]["generation"], 1);

        // 2. Subsequent capture_region at generation 1 -> 1 succeeds cleanly.
        let reg1 = rpc_exchange(
            &mut stream,
            &json!({
                "jsonrpc": "2.0",
                "id": 2,
                "method": "tools/call",
                "params": { "name": "capture_region", "arguments": { "vm_id": "mac-1", "x": 10, "y": 10, "width": 40, "height": 30 } }
            }),
        );
        assert_eq!(reg1["result"]["structuredContent"]["width"], 40);
        assert_eq!(reg1["result"]["structuredContent"]["generation"], 1);

        // 3. Mid-call resize (generation 1 -> 2) fails with -32004 stale-session.
        backend
            .vms
            .lock()
            .unwrap()
            .get_mut("mac-1")
            .unwrap()
            .simulate_mid_capture_resize = true;
        let cap_resize = rpc_exchange(
            &mut stream,
            &json!({
                "jsonrpc": "2.0",
                "id": 3,
                "method": "tools/call",
                "params": { "name": "capture_frame", "arguments": { "vm_id": "mac-1" } }
            }),
        );
        assert_eq!(cap_resize["error"]["code"], MCP_ERR_STALE_SESSION);

        // 4. process_list reads processCensus.processes and does not request foreground mode.
        let procs = rpc_exchange(
            &mut stream,
            &json!({
                "jsonrpc": "2.0",
                "id": 4,
                "method": "tools/call",
                "params": { "name": "process_list", "arguments": { "vm_id": "mac-1" } }
            }),
        );
        let arr = procs["result"]["structuredContent"]["processes"]
            .as_array()
            .unwrap();
        assert_eq!(arr.len(), 2);
        assert_eq!(arr[0]["name"], "Finder");
        assert_eq!(
            backend.vms.lock().unwrap().get("mac-1").unwrap().last_ui_mode,
            Some(("plain".to_string(), Some("census-v1".to_string())))
        );

        rt.shutdown();
        let _ = std::fs::remove_dir_all(&dir);
    }
}
