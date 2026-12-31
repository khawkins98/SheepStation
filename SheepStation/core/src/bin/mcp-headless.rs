//! Headless dev/CI MCP binary linking the shared Tauri-free `src/mcp/` core (#161 D2 §11).
//!
//! Excluded from shipping `.app` bundles by `package-release.py --verify`.
//! Obtains console ownership for slot sessions directly by either launching the engine child
//! with `NS_CONSOLE_OWNER_PID=<self_pid>` or attaching to a caller-launched `--vm-dir` whose
//! `NS_CONSOLE_OWNER_PID` already matches this process.

use sheepstation_core::mcp;
use sheepstation_core::mcp::auth::{generate_guest_agent_nonce, is_valid_guest_agent_nonce};
use sheepstation_core::mcp::consent::{ConsentDecision, McpCapability};
use sheepstation_core::mcp::gestures::SessionSnapshot;
use sheepstation_core::mcp::rpc_backend::{
    agent_request_for_dir, capture_frame_for_dir, connect_vm_rpc, extfs_list_roots_for_dir,
    get_vm_status_for_dir, input_button_for_dir, input_cursor_point_for_dir, input_key_for_dir,
    input_pointer_for_dir, read_session_snapshot_for_dir, save_snapshot_for_dir,
    set_vm_sleep_for_dir, ui_snapshot_for_dir, volume_list_for_dir, RpcFrameTracker,
};
use sheepstation_core::mcp::tools::{
    dispatch_tool_call, list_tools_payload, CapturedFrame, ClientSessionState, MacStatusInfo,
    MacSummary, McpBackend, ToolError, ToolServices, JSONRPC_INVALID_PARAMS,
    JSONRPC_METHOD_NOT_FOUND, MCP_ERR_INTERNAL,
};
use sheepstation_core::mcp::McpRuntime;
use sheepstation_core::nvram_ownership::{self, TransitionLease, CONTEXT_DIGEST};
use sheepstation_core::rpc_client::{ConsoleEvent, GuestAgentReply, GuestAgentRequest};
use serde_json::{json, Value};
use std::env;
use std::io::{self, BufRead, BufReader, Write};
use std::path::{Path, PathBuf};
use std::os::unix::process::CommandExt;
use std::process::{self, Child, Command};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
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
    child: Mutex<Option<LaunchGroup>>,
    observing: AtomicBool,
    /// Tests only: how long a stand-in for `agent_read` works in the guest.
    slow_reads_ms: Option<u32>,
}

/// A real read is over in milliseconds, too fast to interrupt. This sends the test build's
/// `test_work` in its place, which takes as long as asked. All else is the same: permission checks,
/// nonce, cancel, engine and agent. The result is never passed on, as it is no file.
fn slow_stand_in(request: &GuestAgentRequest, work_ms: u32) -> GuestAgentRequest {
    GuestAgentRequest {
        verb: "test_work".into(),
        args: Some(json!({ "work_ms": work_ms })),
        ..request.clone()
    }
}

/// What the user does, by the contents of the file given with `--user-input-file`.
fn act_as_user(rt: &McpRuntime, vm_id: &str, action: &str) {
    match action.trim() {
        "pause" => rt.pause_vm_control(vm_id),
        "stop" => drop(rt.stop_vm_control(vm_id)),
        "resume" => drop(rt.resume_vm_control(vm_id)),
        _ => rt.on_user_input(vm_id, Some("User input simulated")),
    }
}

// Only --launch creates an owned group. Keep its leader unreaped until
// teardown so the numeric group ID cannot be recycled under us.
struct LaunchGroup(Child);

impl LaunchGroup {
    fn alive(&self) -> bool {
        unsafe {
            let mut info: libc::siginfo_t = std::mem::zeroed();
            libc::waitid(
                libc::P_PID, self.0.id(), &mut info,
                libc::WEXITED | libc::WNOHANG | libc::WNOWAIT,
            ) == 0 && info.si_pid() == 0
        }
    }
}

impl Drop for LaunchGroup {
    fn drop(&mut self) {
        let pgid = self.0.id() as libc::pid_t;
        if pgid > 1 {
            unsafe { libc::kill(-pgid, libc::SIGKILL); }
        }
        let _ = self.0.wait();
    }
}

/// Ends the launched group when `run` returns. A detached thread, such as a cancel that the engine
/// has not answered, may still hold the backend then, and the process exits without dropping it.
struct EndsChild(Arc<HeadlessBackend>);

impl Drop for EndsChild {
    fn drop(&mut self) {
        drop(self.0.child.lock().unwrap_or_else(|e| e.into_inner()).take());
    }
}

impl HeadlessBackend {
    fn require_observer(&self) -> Result<(), ToolError> {
        if self.observing.load(Ordering::Acquire) {
            Ok(())
        } else {
            Err(ToolError::stale("stale-session", "User input observer unavailable"))
        }
    }
}

struct InputObserver {
    stop: Arc<AtomicBool>,
    worker: Option<thread::JoinHandle<()>>,
    runtime: Arc<McpRuntime>,
}

impl InputObserver {
    /// `simulate`: creating this file has the same effect as the engine reporting physical input,
    /// so a test can interrupt MCP without touching the host's mouse. It is removed when seen. With
    /// `pause`, `stop` or `resume` in it, it acts as that button.
    fn start(
        runtime: Arc<McpRuntime>,
        backend: Arc<HeadlessBackend>,
        simulate: Option<PathBuf>,
    ) -> Self {
        let stop = Arc::new(AtomicBool::new(false));
        let stopping = stop.clone();
        let rt = runtime.clone();
        // A caller-owned VM may publish its discovery file after we start.
        let worker = thread::spawn(move || {
            while !stopping.load(Ordering::Acquire) {
                if let Ok(mut rpc) = connect_vm_rpc(&backend.vm_dir) {
                    if rpc.subscribe_events().is_ok() {
                        rpc.set_read_timeout(Some(Duration::from_millis(200)));
                        backend.observing.store(true, Ordering::Release);
                        while !stopping.load(Ordering::Acquire) {
                            let action = simulate.as_ref().and_then(|f| {
                                let action = std::fs::read_to_string(f).ok()?;
                                std::fs::remove_file(f).ok().map(|()| action)
                            });
                            if let Some(action) = action {
                                act_as_user(&rt, &backend.vm_id, &action);
                            }
                            match rpc.read_event_or_timeout() {
                                Ok(Some(ConsoleEvent::UserInputObserved { .. })) => {
                                    rt.on_user_input(&backend.vm_id, Some("User input observed"));
                                }
                                Ok(_) => {}
                                Err(_) => break,
                            }
                        }
                        backend.observing.store(false, Ordering::Release);
                        rt.on_user_input(&backend.vm_id, Some("User input observer stopped"));
                    }
                }
                if !stopping.load(Ordering::Acquire) {
                    thread::sleep(Duration::from_millis(200));
                }
            }
        });
        Self { stop, worker: Some(worker), runtime }
    }
}

impl Drop for InputObserver {
    fn drop(&mut self) {
        self.runtime.shutdown();
        self.stop.store(true, Ordering::Release);
        if let Some(worker) = self.worker.take() {
            let _ = worker.join();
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
        let running = self.child.lock().unwrap().as_ref().is_none_or(LaunchGroup::alive)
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
        self.require_observer()?;
        input_pointer_for_dir(&self.vm_dir, x, y)
    }

    fn input_button(&self, vm_id: &str, button: i32, down: bool) -> Result<(), ToolError> {
        if vm_id != self.vm_id {
            return Err(ToolError::invalid_params("Unknown Mac"));
        }
        if down {
            self.require_observer()?;
        }
        input_button_for_dir(&self.vm_dir, button, down)
    }

    fn input_key(&self, vm_id: &str, mac_keycode: i32, down: bool) -> Result<(), ToolError> {
        if vm_id != self.vm_id {
            return Err(ToolError::invalid_params("Unknown Mac"));
        }
        if down {
            self.require_observer()?;
        }
        input_key_for_dir(&self.vm_dir, mac_keycode, down)
    }

    fn input_cursor_point(&self, vm_id: &str) -> Result<(i32, i32), ToolError> {
        if vm_id != self.vm_id {
            return Err(ToolError::invalid_params("Unknown Mac"));
        }
        input_cursor_point_for_dir(&self.vm_dir)
    }

    fn input_gesture(&self, vm_id: &str, plan: &Value) -> Result<Value, ToolError> {
        if vm_id != self.vm_id {
            return Err(ToolError::invalid_params("Unknown Mac"));
        }
        if plan.get("action").and_then(|v| v.as_str()).unwrap_or("run") == "run" {
            self.require_observer()?;
        }
        sheepstation_core::mcp::rpc_backend::input_gesture_for_dir(&self.vm_dir, plan)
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
        match self.slow_reads_ms {
            // Raw, as the reply to a read is.
            Some(ms) if request.verb == "read" => connect_vm_rpc(&self.vm_dir)?
                .guest_agent_request(&slow_stand_in(request, ms))
                .map_err(|e| ToolError::stale("stale-session", format!("{e:?}"))),
            _ => agent_request_for_dir(&self.vm_dir, request),
        }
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
           --nvram-bundle <dir>    Create a private NVRAM device in this empty directory and add its\n\
                                   engine arguments after the --launch-arg ones\n\
           --arm-agent             Pass NS_GUEST_AGENT_ARM=1 and fresh 32-hex nonce to --launch child\n\
           --user-input-file <path> Creating this file acts as physical user input, or as the\n\
         \x20                        button named in it: pause, stop or resume (tests)\n\
           --slow-reads <ms>       agent_read runs the test agent's test_work this long instead (tests)\n\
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
    let mut user_input_file: Option<PathBuf> = None;
    let mut slow_reads_ms: Option<u32> = None;
    let mut nvram_bundle: Option<PathBuf> = None;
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
            "--user-input-file" => {
                let v = args
                    .next()
                    .ok_or_else(|| "--user-input-file requires a path".to_string())?;
                user_input_file = Some(PathBuf::from(v));
            }
            "--slow-reads" => {
                let ms = args.next().and_then(|v| v.parse().ok());
                slow_reads_ms = Some(ms.ok_or_else(|| "--slow-reads requires milliseconds".to_string())?);
            }
            "--nvram-bundle" => {
                let v = args.next().ok_or_else(|| "--nvram-bundle requires a path".to_string())?;
                nvram_bundle = Some(PathBuf::from(v));
            }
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

    if nvram_bundle.is_some() && launch_exe.is_none() {
        return Err("--nvram-bundle needs --launch".into());
    }
    // Declared before the child, so that it is let go only after the engine has ended.
    let mut _nvram_lease = None;
    let mut child = None;
    let mut guest_agent_armed = env::var("NS_GUEST_AGENT_ARM").is_ok_and(|v| v == "1")
        && env::var("NS_GUEST_AGENT_NONCE").is_ok_and(|n| is_valid_guest_agent_nonce(&n));
    if let Some(exe) = launch_exe {
        let (mut cmd, armed_by_launch) =
            build_launch_command(&exe, &launch_args, &vm_dir, arm_agent)?;
        if armed_by_launch {
            guest_agent_armed = true;
        }
        if let Some(bundle) = &nvram_bundle {
            _nvram_lease = Some(add_nvram(&mut cmd, bundle)?);
        }
        let spawned = cmd
            .spawn()
            .map_err(|e| format!("Failed to spawn '{exe}': {e}"))?;
        child = Some(LaunchGroup(spawned));

        let deadline = Instant::now() + Duration::from_secs(15);
        while !vm_dir.join("rpc_socket").exists()
            && !vm_dir.join("rpc.sock").exists()
            && Instant::now() < deadline
        {
            thread::sleep(Duration::from_millis(50));
        }
    }

    let runtime = Arc::new(McpRuntime::open(&state_dir)?);
    let backend = Arc::new(HeadlessBackend {
        vm_id: vm_id.clone(),
        vm_name,
        vm_dir,
        guest_agent_armed,
        session_id: u64::from(process::id()),
        epoch: AtomicU64::new(1),
        frame_tracker: RpcFrameTracker::default(),
        child: Mutex::new(child),
        observing: AtomicBool::new(false),
        slow_reads_ms,
    });
    let _ends_child = EndsChild(backend.clone());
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

    let observer = InputObserver::start(runtime.clone(), backend.clone(), user_input_file);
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
                        match dispatch_tool_call(
                            &services,
                            &auth_client,
                            &session,
                            tool_name,
                            &arguments,
                            &|| mcp::server::input_disconnected(&stdin),
                        ) {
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

    drop(observer);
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
    cmd.process_group(0).args(launch_args);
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

/// Give the launch a new NVRAM device of its own, as SheepStation does for a new Mac. The caller
/// keeps the lease for as long as the engine runs.
fn add_nvram(cmd: &mut Command, bundle: &Path) -> Result<TransitionLease, String> {
    let fail = |e: io::Error| format!("--nvram-bundle: {e}");
    let lease = TransitionLease::acquire(bundle).map_err(fail)?;
    let device = lease.begin_new_device(bundle, CONTEXT_DIGEST).map_err(fail)?.identity.id;
    let native = nvram_ownership::admit_launch(bundle, Some(device.as_str()))?
        .ok_or("--nvram-bundle: no device was admitted")?;
    let fd = lease.inherit_for_command(cmd).map_err(fail)?;
    cmd.args(native.engine_args(fd));
    Ok(lease)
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
    fn a_slow_stand_in_keeps_the_nonce_and_time_limit() {
        let read = GuestAgentRequest { nonce: Some("n".into()), ..GuestAgentRequest::read("HD:", false, 0, None, false) }
            .with_timeout_ms(9);
        let slow = slow_stand_in(&read, 700);
        assert_eq!((slow.verb.as_str(), slow.args), ("test_work", Some(json!({ "work_ms": 700 }))));
        assert_eq!((slow.nonce, slow.timeout_ms), (Some("n".into()), Some(9)));
    }

    #[test]
    fn the_input_file_can_press_the_users_buttons() {
        let dir = PathBuf::from(format!("/tmp/ss-act-{}", process::id()));
        let rt = McpRuntime::open(&dir).unwrap();
        for (action, manual) in [("pause\n", true), ("resume", false), ("stop", true), ("resume", false)] {
            act_as_user(&rt, "vm", action);
            assert_eq!(rt.control.status_for_vm("vm").is_some_and(|s| s.manually_paused), manual, "{action}");
        }
        act_as_user(&rt, "vm", "");
        assert!(rt.control.is_paused_by_user("vm"));
        rt.shutdown();
        let _ = std::fs::remove_dir_all(dir);
    }

    #[test]
    fn the_child_ends_even_if_a_thread_still_holds_the_backend() {
        let (mut cmd, _) = build_launch_command(
            "/bin/sleep", &["30".into()], Path::new("/tmp"), false,
        ).unwrap();
        let group = LaunchGroup(cmd.spawn().unwrap());
        let pid = group.0.id() as libc::pid_t;
        let backend = Arc::new(HeadlessBackend {
            vm_id: "vm".into(), vm_name: "Mac".into(), vm_dir: "/tmp".into(),
            guest_agent_armed: false, session_id: 1, epoch: AtomicU64::new(1),
            frame_tracker: RpcFrameTracker::default(), child: Mutex::new(Some(group)),
            observing: AtomicBool::new(false), slow_reads_ms: None,
        });
        let ends = EndsChild(backend.clone());
        assert_eq!(unsafe { libc::getpgid(pid) }, pid);
        drop(ends);
        assert_eq!(unsafe { libc::getpgid(pid) }, -1);
        drop(backend);
    }

    #[test]
    fn launch_group_owns_and_reaps_only_its_child() {
        let (mut cmd, _) = build_launch_command(
            "/bin/sleep", &["30".into()], Path::new("/tmp"), false,
        ).unwrap();
        let group = LaunchGroup(cmd.spawn().unwrap());
        let pid = group.0.id() as libc::pid_t;
        assert!(group.alive());
        assert_eq!(unsafe { libc::getpgid(pid) }, pid);
        drop(group);
        assert_eq!(unsafe { libc::getpgid(pid) }, -1);
    }

    #[test]
    fn a_private_nvram_device_reaches_the_launched_command() {
        let dir = env::temp_dir().join(format!("mcp-headless-nvram-{}", process::id()));
        std::fs::create_dir(&dir).unwrap();
        let bundle = std::fs::canonicalize(&dir).unwrap();
        // The last argument is the descriptor of the lease, which must be open in the child.
        let script = r#"for fd; do :; done; : <&"$fd" || exit 1; printf '%s\n' "$0" "$@""#;
        let (mut cmd, _) = build_launch_command(
            "/bin/bash", &["-c".into(), script.into(), "name".into()], &bundle, false,
        ).unwrap();
        let lease = add_nvram(&mut cmd, &bundle).unwrap();
        let out = cmd.output().unwrap();
        assert!(out.status.success(), "{out:?}");
        let text = String::from_utf8(out.stdout).unwrap();
        let args: Vec<_> = text.lines().collect();
        assert_eq!([args[0], args[1]], ["name", "--nvram-id"], "{args:?}");
        let store = args.iter().position(|a| *a == "--nvram-store-dir").unwrap();
        assert!(Path::new(args[store + 1]).starts_with(&bundle), "{args:?}");
        assert_eq!(args[args.len() - 2], "--nvram-transition-fd");
        drop(lease);
        std::fs::remove_dir_all(bundle).unwrap();
    }

    #[test]
    fn observer_subscribes_and_pauses_on_physical_input() {
        use sheepstation_core::rpc_client::{
            METHOD_SUBSCRIBE_EVENTS, RPC_MESSAGE_ACK, RPC_MESSAGE_END,
            RPC_MESSAGE_REPLY, RPC_MESSAGE_START, RPC_TYPE_STRING,
        };
        use std::io::Read;
        use std::os::unix::net::UnixListener;
        let dir = PathBuf::from(format!("/tmp/ss-observer-{}", process::id()));
        std::fs::create_dir(&dir).unwrap();
        let sock = dir.join("rpc.sock");
        let listener = UnixListener::bind(&sock).unwrap();
        std::fs::write(dir.join("rpc_socket"), sock.to_str().unwrap()).unwrap();
        let runtime = Arc::new(McpRuntime::open(&dir.join("mcp")).unwrap());
        runtime.control.acquire_for_tool("vm", "c", "Client", true).unwrap();
        let backend = Arc::new(HeadlessBackend {
            vm_id: "vm".into(), vm_name: "Mac".into(), vm_dir: dir.clone(),
            guest_agent_armed: false, session_id: 1, epoch: AtomicU64::new(1),
            frame_tracker: RpcFrameTracker::default(), child: Mutex::new(None),
            observing: AtomicBool::new(false), slow_reads_ms: None,
        });
        assert!(backend.require_observer().is_err());
        let observer = InputObserver::start(runtime.clone(), backend.clone(), None);
        listener.set_nonblocking(true).unwrap();
        let deadline = Instant::now() + Duration::from_secs(3);
        let mut peer = loop {
            match listener.accept() {
                Ok((peer, _)) => break peer,
                Err(err) if err.kind() == io::ErrorKind::WouldBlock && Instant::now() < deadline => {
                    thread::sleep(Duration::from_millis(10));
                }
                Err(err) => panic!("No event subscriber: {err}"),
            }
        };
        peer.set_nonblocking(false).unwrap();
        peer.set_read_timeout(Some(Duration::from_secs(2))).unwrap();
        for word in [RPC_MESSAGE_START, METHOD_SUBSCRIBE_EVENTS, RPC_MESSAGE_END] {
            let mut buf = [0; 4];
            peer.read_exact(&mut buf).unwrap();
            assert_eq!(i32::from_be_bytes(buf), word);
        }
        let event = br#"{"event":"user_input_observed","seq":1,"kind":"mouse"}"#;
        for word in [RPC_MESSAGE_ACK, RPC_MESSAGE_REPLY, RPC_TYPE_STRING, event.len() as i32] {
            peer.write_all(&word.to_be_bytes()).unwrap();
        }
        peer.write_all(event).unwrap();
        for word in [RPC_MESSAGE_END, RPC_MESSAGE_ACK] {
            peer.write_all(&word.to_be_bytes()).unwrap();
        }
        for _ in 0..200 {
            if runtime.control.is_paused_by_user("vm") { break; }
            thread::sleep(Duration::from_millis(10));
        }
        assert!(runtime.control.is_paused_by_user("vm"));
        backend.require_observer().unwrap();
        drop(observer);
        assert!(backend.require_observer().is_err());
        std::fs::remove_dir_all(dir).unwrap();
    }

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
