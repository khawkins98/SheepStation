//! Headless dev/CI MCP binary linking the shared Tauri-free `src/mcp/` core (#161 D2 §11).
//!
//! Excluded from shipping `.app` bundles by `package-release.py --verify`.
//! Obtains console ownership for slot sessions directly by either launching the engine child
//! with `NS_CONSOLE_OWNER_PID=<self_pid>` or attaching to a caller-launched `--vm-dir` whose
//! `NS_CONSOLE_OWNER_PID` already matches this process.

#[allow(dead_code)]
#[path = "../console_frame.rs"]
mod console_frame;

#[allow(dead_code)]
#[path = "../rpc_client.rs"]
mod rpc_client;

#[allow(dead_code)]
mod volumes {
    use serde::ser::SerializeStruct;
    use serde::{Serialize, Serializer};

    #[derive(Debug, Clone, Default)]
    pub struct VolumeEntry {
        pub path: String,
        pub drive: i32,
        pub read_only: bool,
        pub installed: bool,
        pub host_window: bool,
        pub blocks: u32,
        pub mount_state: String,
        pub volume_name: String,
    }

    impl Serialize for VolumeEntry {
        fn serialize<S: Serializer>(&self, serializer: S) -> Result<S::Ok, S::Error> {
            let mut s = serializer.serialize_struct("VolumeEntry", 8)?;
            s.serialize_field("path", &self.path)?;
            s.serialize_field("drive", &self.drive)?;
            s.serialize_field("read_only", &self.read_only)?;
            s.serialize_field("installed", &self.installed)?;
            s.serialize_field("host_window", &self.host_window)?;
            s.serialize_field("blocks", &self.blocks)?;
            s.serialize_field("mount_state", &self.mount_state)?;
            s.serialize_field("volume_name", &self.volume_name)?;
            s.end()
        }
    }

    #[derive(Debug, Clone, Default)]
    pub struct VolumeListing {
        pub driver_open: bool,
        pub refnum: i32,
        pub volumes: Vec<VolumeEntry>,
    }

    impl Serialize for VolumeListing {
        fn serialize<S: Serializer>(&self, serializer: S) -> Result<S::Ok, S::Error> {
            let mut s = serializer.serialize_struct("VolumeListing", 3)?;
            s.serialize_field("driver_open", &self.driver_open)?;
            s.serialize_field("refnum", &self.refnum)?;
            s.serialize_field("volumes", &self.volumes)?;
            s.end()
        }
    }

    pub fn parse_listing(raw: &str) -> Result<VolumeListing, String> {
        let v: serde_json::Value =
            serde_json::from_str(raw).map_err(|e| format!("Invalid volume listing JSON: {e}"))?;
        let driver_open = v.get("driver_open").and_then(|x| x.as_bool()).unwrap_or(false);
        let refnum = v.get("refnum").and_then(|x| x.as_i64()).unwrap_or(0) as i32;
        let volumes = v
            .get("volumes")
            .and_then(|x| x.as_array())
            .map(|arr| {
                arr.iter()
                    .map(|item| VolumeEntry {
                        path: item.get("path").and_then(|x| x.as_str()).unwrap_or("").to_string(),
                        drive: item.get("drive").and_then(|x| x.as_i64()).unwrap_or(0) as i32,
                        read_only: item.get("read_only").and_then(|x| x.as_bool()).unwrap_or(false),
                        installed: item.get("installed").and_then(|x| x.as_bool()).unwrap_or(false),
                        host_window: item.get("host_window").and_then(|x| x.as_bool()).unwrap_or(false),
                        blocks: item.get("blocks").and_then(|x| x.as_u64()).unwrap_or(0) as u32,
                        mount_state: item
                            .get("mount_state")
                            .and_then(|x| x.as_str())
                            .unwrap_or("")
                            .to_string(),
                        volume_name: item
                            .get("volume_name")
                            .and_then(|x| x.as_str())
                            .unwrap_or("")
                            .to_string(),
                    })
                    .collect()
            })
            .unwrap_or_default();
        Ok(VolumeListing {
            driver_open,
            refnum,
            volumes,
        })
    }
}

#[allow(dead_code)]
#[path = "../mcp/mod.rs"]
mod mcp;

use crate::mcp::auth::{generate_guest_agent_nonce, is_valid_guest_agent_nonce};
use crate::mcp::consent::{ConsentDecision, McpCapability};
use crate::mcp::gestures::SessionSnapshot;
use crate::mcp::rpc_backend::{
    agent_request_for_dir, capture_frame_for_dir, connect_vm_rpc, extfs_list_roots_for_dir,
    get_vm_status_for_dir, input_button_for_dir, input_cursor_point_for_dir, input_key_for_dir,
    input_pointer_for_dir, read_session_snapshot_for_dir, save_snapshot_for_dir,
    set_vm_sleep_for_dir, ui_snapshot_for_dir, volume_list_for_dir, RpcFrameTracker,
};
use crate::mcp::tools::{
    dispatch_tool_call, list_tools_payload, CapturedFrame, ClientSessionState, MacStatusInfo,
    MacSummary, McpBackend, ToolError, ToolServices, JSONRPC_INVALID_PARAMS,
    JSONRPC_METHOD_NOT_FOUND, MCP_ERR_INTERNAL,
};
use crate::mcp::McpRuntime;
use crate::rpc_client::{GuestAgentReply, GuestAgentRequest};
use serde_json::{json, Value};
use std::env;
use std::io::{self, BufRead, BufReader, Write};
use std::path::{Path, PathBuf};
use std::process::{self, Child, Command};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant};

struct HeadlessBackend {
    vm_id: String,
    vm_name: String,
    vm_dir: PathBuf,
    guest_agent_armed: bool,
    session_id: u64,
    epoch: AtomicU64,
    frame_tracker: RpcFrameTracker,
    child: Mutex<Option<Child>>,
}

impl HeadlessBackend {
    fn child_alive(&self) -> bool {
        let Ok(mut guard) = self.child.lock() else {
            return true;
        };
        if let Some(ref mut ch) = *guard {
            return ch.try_wait().ok().flatten().is_none();
        }
        true
    }
}

impl Drop for HeadlessBackend {
    fn drop(&mut self) {
        if let Ok(mut guard) = self.child.lock() {
            if let Some(ref mut ch) = *guard {
                let _ = ch.kill();
                let _ = ch.wait();
            }
        }
    }
}

impl McpBackend for HeadlessBackend {
    fn list_macs(&self) -> Result<Vec<MacSummary>, ToolError> {
        Ok(vec![self.get_mac_summary(&self.vm_id)?])
    }

    fn get_mac_summary(&self, vm_id: &str) -> Result<MacSummary, ToolError> {
        if vm_id != self.vm_id {
            return Err(ToolError::invalid_params(format!("Unknown Mac '{vm_id}'")));
        }
        let running = self.child_alive()
            && (self.vm_dir.join("rpc_socket").exists() || self.vm_dir.join("rpc.sock").exists());
        Ok(MacSummary {
            vm_id: self.vm_id.clone(),
            name: self.vm_name.clone(),
            state: if running { "Running" } else { "Stopped" }.to_string(),
            mcp_enabled: true,
            running,
            guest_agent_armed: self.guest_agent_armed,
        })
    }

    fn read_session_snapshot(&self, vm_id: &str) -> Result<(SessionSnapshot, bool), ToolError> {
        if vm_id != self.vm_id {
            return Err(ToolError::invalid_params("Unknown Mac"));
        }
        read_session_snapshot_for_dir(
            vm_id,
            &self.vm_dir,
            self.session_id,
            self.epoch.load(Ordering::Relaxed),
            &self.frame_tracker,
        )
    }

    fn ui_snapshot(
        &self,
        vm_id: &str,
        mode: &str,
        processes: Option<&str>,
    ) -> Result<Value, ToolError> {
        if vm_id != self.vm_id {
            return Err(ToolError::invalid_params("Unknown Mac"));
        }
        ui_snapshot_for_dir(&self.vm_dir, mode, processes)
    }

    fn volume_list(&self, vm_id: &str) -> Result<Value, ToolError> {
        if vm_id != self.vm_id {
            return Err(ToolError::invalid_params("Unknown Mac"));
        }
        volume_list_for_dir(&self.vm_dir)
    }

    fn extfs_list_roots(&self, vm_id: &str) -> Result<Value, ToolError> {
        if vm_id != self.vm_id {
            return Err(ToolError::invalid_params("Unknown Mac"));
        }
        extfs_list_roots_for_dir(&self.vm_dir)
    }

    fn get_vm_status(&self, vm_id: &str) -> Result<MacStatusInfo, ToolError> {
        if vm_id != self.vm_id {
            return Err(ToolError::invalid_params("Unknown Mac"));
        }
        get_vm_status_for_dir(&self.vm_dir)
    }

    fn capture_frame(&self, vm_id: &str) -> Result<CapturedFrame, ToolError> {
        if vm_id != self.vm_id {
            return Err(ToolError::invalid_params("Unknown Mac"));
        }
        capture_frame_for_dir(vm_id, &self.vm_dir, &self.frame_tracker)
    }

    fn input_pointer(&self, vm_id: &str, x: i32, y: i32) -> Result<(), ToolError> {
        if vm_id != self.vm_id {
            return Err(ToolError::invalid_params("Unknown Mac"));
        }
        input_pointer_for_dir(&self.vm_dir, x, y)
    }

    fn input_button(&self, vm_id: &str, button: i32, down: bool) -> Result<(), ToolError> {
        if vm_id != self.vm_id {
            return Err(ToolError::invalid_params("Unknown Mac"));
        }
        input_button_for_dir(&self.vm_dir, button, down)
    }

    fn input_key(&self, vm_id: &str, mac_keycode: i32, down: bool) -> Result<(), ToolError> {
        if vm_id != self.vm_id {
            return Err(ToolError::invalid_params("Unknown Mac"));
        }
        input_key_for_dir(&self.vm_dir, mac_keycode, down)
    }

    fn input_cursor_point(&self, vm_id: &str) -> Result<(i32, i32), ToolError> {
        if vm_id != self.vm_id {
            return Err(ToolError::invalid_params("Unknown Mac"));
        }
        input_cursor_point_for_dir(&self.vm_dir)
    }

    fn set_vm_sleep(&self, vm_id: &str, paused: bool) -> Result<bool, ToolError> {
        if vm_id != self.vm_id {
            return Err(ToolError::invalid_params("Unknown Mac"));
        }
        set_vm_sleep_for_dir(&self.vm_dir, paused)
    }

    fn save_snapshot(&self, vm_id: &str, label: Option<&str>) -> Result<Value, ToolError> {
        if vm_id != self.vm_id {
            return Err(ToolError::invalid_params("Unknown Mac"));
        }
        save_snapshot_for_dir(&self.vm_dir, label)
    }

    fn restart_vm(&self, vm_id: &str) -> Result<Value, ToolError> {
        if vm_id != self.vm_id {
            return Err(ToolError::invalid_params("Unknown Mac"));
        }
        self.epoch.fetch_add(1, Ordering::Relaxed);
        self.frame_tracker.clear(vm_id);
        let rpc = connect_vm_rpc(&self.vm_dir)?;
        let peer = rpc
            .peer_pid()
            .map_err(|e| ToolError::stale("stale-session", e))?;
        #[cfg(unix)]
        {
            if peer <= 0 || unsafe { libc::kill(peer as libc::pid_t, libc::SIGHUP) } != 0 {
                return Err(ToolError::stale(
                    "stale-session",
                    "Failed to signal Mac process for restart",
                ));
            }
        }
        Ok(json!({ "ok": true, "mode": "sighup-restart" }))
    }

    fn shutdown_vm(&self, vm_id: &str) -> Result<Value, ToolError> {
        if vm_id != self.vm_id {
            return Err(ToolError::invalid_params("Unknown Mac"));
        }
        let rpc = connect_vm_rpc(&self.vm_dir)?;
        let peer = rpc
            .peer_pid()
            .map_err(|e| ToolError::stale("stale-session", e))?;
        #[cfg(unix)]
        {
            if peer <= 0 || unsafe { libc::kill(peer as libc::pid_t, libc::SIGUSR1) } != 0 {
                return Err(ToolError::stale(
                    "stale-session",
                    "Failed to signal Mac process for clean shutdown",
                ));
            }
        }
        self.epoch.fetch_add(1, Ordering::Relaxed);
        self.frame_tracker.clear(vm_id);
        Ok(json!({ "ok": true, "mode": "sigusr1-shutdown" }))
    }

    fn agent_request(
        &self,
        vm_id: &str,
        request: &GuestAgentRequest,
    ) -> Result<GuestAgentReply, ToolError> {
        if vm_id != self.vm_id {
            return Err(ToolError::invalid_params("Unknown Mac"));
        }
        if !self.guest_agent_armed {
            return Err(ToolError::new(
                mcp::tools::MCP_ERR_AGENT,
                "refused",
                "agent-unarmed: Guest Agent is not armed for this headless session",
            )
            .with_agent_outcome("refused", None));
        }
        agent_request_for_dir(&self.vm_dir, request)
    }

    fn sync_chrome_indicator(&self, _vm_id: &str) {}

    #[cfg(feature = "mcp-dev-tools")]
    fn dev_read_memory(&self, vm_id: &str, addr: u32, len: u32) -> Result<Vec<u8>, ToolError> {
        if vm_id != self.vm_id {
            return Err(ToolError::invalid_params("Unknown Mac"));
        }
        mcp::rpc_backend::dev_read_memory_for_dir(&self.vm_dir, addr, len)
    }

    #[cfg(feature = "mcp-dev-tools")]
    fn dev_dump_registers(&self, vm_id: &str) -> Result<Value, ToolError> {
        if vm_id != self.vm_id {
            return Err(ToolError::invalid_params("Unknown Mac"));
        }
        mcp::rpc_backend::dev_dump_registers_for_dir(&self.vm_dir)
    }

    #[cfg(feature = "mcp-dev-tools")]
    fn dev_mem_search(
        &self,
        vm_id: &str,
        value: u32,
        start: u32,
        end: u32,
    ) -> Result<Value, ToolError> {
        if vm_id != self.vm_id {
            return Err(ToolError::invalid_params("Unknown Mac"));
        }
        mcp::rpc_backend::dev_mem_search_for_dir(&self.vm_dir, value, start, end)
    }

    #[cfg(feature = "mcp-dev-tools")]
    fn dev_set_pref(&self, vm_id: &str, key: &str, value: &str) -> Result<Value, ToolError> {
        if vm_id != self.vm_id {
            return Err(ToolError::invalid_params("Unknown Mac"));
        }
        mcp::rpc_backend::dev_set_pref_for_dir(&self.vm_dir, key, value)
    }
}

fn print_usage() {
    eprintln!(
        "Usage: mcp-headless --vm-dir <path> [options]\n\
         Options:\n\
           --vm-id <id>            Mac ID exposed by list_macs (default: headless-mac)\n\
           --vm-name <name>        Mac display name (default: Headless Mac)\n\
           --mcp-dir <dir>         MCP state/audit dir (default: /tmp/ss-mcp-headless-<pid>)\n\
           --launch <exe>          Optional child executable spawned with NS_CONSOLE_OWNER_PID=<self>\n\
           --launch-arg <arg>      Repeatable argument passed to --launch child\n\
           --arm-agent             Pass NS_GUEST_AGENT_ARM=1 and fresh 32-hex nonce to --launch child\n\
           --socket                Listen on <mcp-dir>/mcp.sock instead of stdio JSON-RPC\n\
           --allow-all             Pre-grant all v1 capabilities for headless CI session\n"
    );
}

fn run() -> Result<(), String> {
    let mut vm_dir: Option<PathBuf> = None;
    let mut vm_id = "headless-mac".to_string();
    let mut vm_name = "Headless Mac".to_string();
    let mut mcp_dir: Option<PathBuf> = None;
    let mut launch_exe: Option<String> = None;
    let mut launch_args: Vec<String> = Vec::new();
    let mut arm_agent = false;
    let mut socket_mode = false;
    let mut allow_all = false;

    let mut args = env::args().skip(1);
    while let Some(arg) = args.next() {
        match arg.as_str() {
            "--help" | "-h" => {
                print_usage();
                return Ok(());
            }
            "--vm-dir" => {
                let v = args
                    .next()
                    .ok_or_else(|| "--vm-dir requires a path".to_string())?;
                vm_dir = Some(PathBuf::from(v));
            }
            "--vm-id" => {
                vm_id = args
                    .next()
                    .ok_or_else(|| "--vm-id requires a value".to_string())?;
            }
            "--vm-name" => {
                vm_name = args
                    .next()
                    .ok_or_else(|| "--vm-name requires a value".to_string())?;
            }
            "--mcp-dir" => {
                let v = args
                    .next()
                    .ok_or_else(|| "--mcp-dir requires a path".to_string())?;
                mcp_dir = Some(PathBuf::from(v));
            }
            "--launch" => {
                launch_exe = Some(
                    args.next()
                        .ok_or_else(|| "--launch requires an executable path".to_string())?,
                );
            }
            "--launch-arg" => {
                launch_args.push(
                    args.next()
                        .ok_or_else(|| "--launch-arg requires a value".to_string())?,
                );
            }
            "--arm-agent" => arm_agent = true,
            "--socket" => socket_mode = true,
            "--allow-all" => allow_all = true,
            other => return Err(format!("Unknown argument: {other}")),
        }
    }

    let vm_dir = vm_dir.ok_or_else(|| "--vm-dir is required".to_string())?;
    let owned_tmp = mcp_dir.is_none();
    let state_dir = mcp_dir.unwrap_or_else(|| {
        PathBuf::from(format!("/tmp/ss-mcp-headless-{}", process::id()))
    });

    let mut child: Option<Child> = None;
    let mut guest_agent_armed = env::var("NS_GUEST_AGENT_ARM").is_ok_and(|v| v == "1")
        && env::var("NS_GUEST_AGENT_NONCE").is_ok_and(|n| is_valid_guest_agent_nonce(&n));
    if let Some(exe) = launch_exe {
        let (mut cmd, armed_by_launch) =
            build_launch_command(&exe, &launch_args, &vm_dir, arm_agent)?;
        if armed_by_launch {
            guest_agent_armed = true;
        }
        let spawned = cmd
            .spawn()
            .map_err(|e| format!("Failed to spawn '{exe}': {e}"))?;
        child = Some(spawned);

        let deadline = Instant::now() + Duration::from_secs(15);
        while !vm_dir.join("rpc_socket").exists()
            && !vm_dir.join("rpc.sock").exists()
            && Instant::now() < deadline
        {
            thread::sleep(Duration::from_millis(50));
        }
    }

    let runtime = McpRuntime::open(&state_dir)?;
    let backend = Arc::new(HeadlessBackend {
        vm_id: vm_id.clone(),
        vm_name,
        vm_dir,
        guest_agent_armed,
        session_id: u64::from(process::id()),
        epoch: AtomicU64::new(1),
        frame_tracker: RpcFrameTracker::default(),
        child: Mutex::new(child),
    });
    runtime.set_backend(Arc::clone(&backend) as Arc<dyn McpBackend>);

    let (client_rec, token) = runtime.clients.pair_client("mcp-headless")?;
    if allow_all {
        for cap in McpCapability::ALL {
            runtime.clients.record_decision(
                &client_rec.client_id,
                &vm_id,
                cap,
                ConsentDecision::AllowSession,
            )?;
        }
    }

    if socket_mode {
        runtime.sync_listener(true)?;
        let (_, sock_path) = runtime.endpoint_info()?;
        eprintln!("mcp-headless listening on {sock_path} (token prefix {})", client_rec.token_prefix);
        println!(
            "{}",
            json!({
                "socket": sock_path,
                "token": token,
                "client_id": client_rec.client_id,
                "vm_id": vm_id,
            })
        );
        let mut line = String::new();
        let _ = io::stdin().read_line(&mut line);
        runtime.shutdown();
    } else {
        let auth_client = runtime
            .clients
            .authenticate(&token)
            .ok_or_else(|| "Internal headless auth failed".to_string())?;
        let services = Arc::new(ToolServices {
            backend: Arc::clone(&backend) as Arc<dyn McpBackend>,
            clients: Arc::clone(&runtime.clients),
            consent: Arc::clone(&runtime.consent),
            control: Arc::clone(&runtime.control),
            audit: Arc::clone(&runtime.audit),
        });
        let session = ClientSessionState::default();
        let stdin = io::stdin();
        let stdout = io::stdout();
        let mut reader = BufReader::new(stdin.lock());
        let mut out = stdout.lock();
        let mut line = String::new();

        loop {
            line.clear();
            let n = reader
                .read_line(&mut line)
                .map_err(|e| format!("stdin read error: {e}"))?;
            if n == 0 {
                break;
            }
            let trimmed = line.trim();
            if trimmed.is_empty() {
                continue;
            }
            let parsed: Value = match serde_json::from_str(trimmed) {
                Ok(v) => v,
                Err(_) => {
                    let _ = writeln!(
                        out,
                        "{}",
                        json!({
                            "jsonrpc": "2.0",
                            "id": Value::Null,
                            "error": { "code": -32700, "message": "Malformed JSON" }
                        })
                    );
                    let _ = out.flush();
                    continue;
                }
            };
            let id_opt = parsed.get("id").cloned();
            let method = parsed.get("method").and_then(|v| v.as_str()).unwrap_or("");
            let params = parsed.get("params").cloned().unwrap_or_else(|| json!({}));
            if id_opt.is_none() {
                continue;
            }
            let id = id_opt.unwrap_or(Value::Null);
            let response = match method {
                "initialize" => json!({
                    "jsonrpc": "2.0",
                    "id": id,
                    "result": {
                        "protocolVersion": params.get("protocolVersion").and_then(|v| v.as_str()).unwrap_or("2024-11-05"),
                        "capabilities": { "tools": { "listChanged": false } },
                        "serverInfo": { "name": "SheepStation Headless MCP", "version": env!("CARGO_PKG_VERSION") }
                    }
                }),
                "ping" => json!({ "jsonrpc": "2.0", "id": id, "result": {} }),
                "tools/list" => json!({ "jsonrpc": "2.0", "id": id, "result": list_tools_payload() }),
                "tools/call" => {
                    let tool_name = params.get("name").and_then(|v| v.as_str()).unwrap_or("");
                    let arguments = params.get("arguments").cloned().unwrap_or_else(|| json!({}));
                    if tool_name.is_empty() {
                        json!({
                            "jsonrpc": "2.0",
                            "id": id,
                            "error": { "code": JSONRPC_INVALID_PARAMS, "message": "Missing tool name" }
                        })
                    } else {
                        match dispatch_tool_call(&services, &auth_client, &session, tool_name, &arguments) {
                            Ok(result) => json!({ "jsonrpc": "2.0", "id": id, "result": result }),
                            Err(err) => {
                                let data = err.into_jsonrpc_data();
                                json!({
                                    "jsonrpc": "2.0",
                                    "id": id,
                                    "error": {
                                        "code": err.code,
                                        "message": err.message,
                                        "data": data
                                    }
                                })
                            }
                        }
                    }
                }
                other => json!({
                    "jsonrpc": "2.0",
                    "id": id,
                    "error": {
                        "code": JSONRPC_METHOD_NOT_FOUND,
                        "message": format!("Unsupported method '{other}'"),
                        "data": { "reason": "method-not-found" }
                    }
                }),
            };
            if writeln!(out, "{response}").is_err() || out.flush().is_err() {
                break;
            }
        }
    }

    if owned_tmp {
        let _ = std::fs::remove_dir_all(&state_dir);
    }
    Ok(())
}

fn build_launch_command(
    exe: &str,
    launch_args: &[String],
    vm_dir: &Path,
    arm_agent: bool,
) -> Result<(Command, bool), String> {
    let mut cmd = Command::new(exe);
    cmd.args(launch_args);
    cmd.env("NS_CONSOLE_OWNER_PID", process::id().to_string());
    if env::var_os("NS_RPC_DISCOVERY_FILE").is_none() {
        cmd.env("NS_RPC_DISCOVERY_FILE", vm_dir.join("rpc_socket"));
    }
    cmd.env("NS_UI_FOREGROUND_SNAPSHOT", "1");
    cmd.env("NS_UI_PROCESS_CENSUS", "1");
    cmd.env("NS_UI_PROCESS_CENSUS_GUEST_FULL", "1");
    let mut armed = false;
    if arm_agent {
        let nonce = generate_guest_agent_nonce()?;
        cmd.env("NS_GUEST_AGENT_ARM", "1");
        cmd.env("NS_GUEST_AGENT_NONCE", nonce);
        armed = true;
    }
    Ok((cmd, armed))
}
fn main() {
    if let Err(err) = run() {
        eprintln!("mcp-headless: {err}");
        let _ = MCP_ERR_INTERNAL;
        process::exit(1);
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::HashMap;

    #[test]
    fn launch_command_arms_ui_introspection_env_vars() {
        let vm_dir = PathBuf::from("/tmp/ss-headless-test");
        let (cmd_plain, armed_plain) =
            build_launch_command("/usr/bin/true", &[], &vm_dir, false).unwrap();
        assert!(!armed_plain);
        let envs_plain: HashMap<_, _> = cmd_plain
            .get_envs()
            .filter_map(|(k, v)| {
                Some((
                    k.to_string_lossy().into_owned(),
                    v?.to_string_lossy().into_owned(),
                ))
            })
            .collect();
        assert_eq!(envs_plain.get("NS_UI_FOREGROUND_SNAPSHOT").map(String::as_str), Some("1"));
        assert_eq!(envs_plain.get("NS_UI_PROCESS_CENSUS").map(String::as_str), Some("1"));
        assert_eq!(
            envs_plain.get("NS_UI_PROCESS_CENSUS_GUEST_FULL").map(String::as_str),
            Some("1")
        );
        assert!(!envs_plain.contains_key("NS_GUEST_AGENT_ARM"));

        let (cmd_armed, armed) =
            build_launch_command("/usr/bin/true", &[], &vm_dir, true).unwrap();
        assert!(armed);
        let envs_armed: HashMap<_, _> = cmd_armed
            .get_envs()
            .filter_map(|(k, v)| {
                Some((
                    k.to_string_lossy().into_owned(),
                    v?.to_string_lossy().into_owned(),
                ))
            })
            .collect();
        assert_eq!(envs_armed.get("NS_UI_FOREGROUND_SNAPSHOT").map(String::as_str), Some("1"));
        assert_eq!(envs_armed.get("NS_UI_PROCESS_CENSUS").map(String::as_str), Some("1"));
        assert_eq!(
            envs_armed.get("NS_UI_PROCESS_CENSUS_GUEST_FULL").map(String::as_str),
            Some("1")
        );
        assert_eq!(envs_armed.get("NS_GUEST_AGENT_ARM").map(String::as_str), Some("1"));
        assert!(envs_armed
            .get("NS_GUEST_AGENT_NONCE")
            .is_some_and(|n| is_valid_guest_agent_nonce(n)));
    }
}
