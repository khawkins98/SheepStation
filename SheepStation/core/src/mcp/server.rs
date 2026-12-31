//! Synchronous `0600` Unix-socket MCP JSON-RPC 2.0 server and runtime coordinator (#161 D2).

use crate::mcp::audit::{ensure_private_dir, summarize_args, AuditSink};
use crate::mcp::auth::{AuthenticatedClient, ClientStore};
use crate::mcp::consent::{ConsentBroker, McpCapability};
use crate::mcp::control::{ControlCoordinator, PendingCleanup, PressedInputState};
use crate::mcp::redact::{scrub_host_paths, scrub_host_paths_bounded};
use crate::mcp::tools::{
    dispatch_tool_call, list_tools_payload, clean_up_input, ClientSessionState, McpBackend,
    ToolServices, JSONRPC_INVALID_PARAMS, JSONRPC_METHOD_NOT_FOUND, MAX_ERROR_MESSAGE_BYTES,
    MCP_ERR_INTERNAL,
    MCP_ERR_UNAUTHORIZED,
};
use serde_json::{json, Value};
use sha2::{Digest, Sha256};
use crate::mcp::bridge::{peer_uid_of, ENDPOINT_FILE_NAME, SOCKET_FILE_NAME};
use std::collections::{HashMap, HashSet};
use std::fs::{self, OpenOptions};
use std::io::{self, BufRead, BufReader, Write};
use std::net::Shutdown;
use std::os::unix::fs::PermissionsExt;
use std::os::unix::net::{UnixListener, UnixStream};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicU64, AtomicUsize, Ordering};
use std::sync::{Arc, Mutex};
use std::thread::{self, JoinHandle};
use std::time::{Duration, Instant};

/// The synchronous reader cannot observe disconnects during a long tool call.
/// Probe for hangup without consuming the next frame. The bridge half-closes
/// its socket on stdin EOF, which also ends permission to keep typing.
pub fn input_disconnected(input: &impl std::os::fd::AsFd) -> bool {
    use std::os::fd::AsRawFd;

    // Darwin reports POLLHUP on peer write shutdown. Linux requires POLLRDHUP.
    #[cfg(target_os = "linux")]
    let events = libc::POLLIN | libc::POLLRDHUP;
    #[cfg(not(target_os = "linux"))]
    let events = libc::POLLIN;
    let mut fd = libc::pollfd {
        fd: input.as_fd().as_raw_fd(),
        events,
        revents: 0,
    };
    loop {
        // SAFETY: fd is one initialized entry borrowing the live input for this call.
        let rc = unsafe { libc::poll(&mut fd, 1, 0) };
        if rc >= 0 {
            // Ordinary readability may be a pipelined request. All other returned
            // flags here indicate a hangup, invalid descriptor or transport error.
            return fd.revents & !libc::POLLIN != 0;
        }
        if io::Error::last_os_error().kind() != io::ErrorKind::Interrupted {
            return true;
        }
    }
}

pub const MAX_SUN_PATH_BYTES: usize = 100;
const MAX_RPC_LINE_BYTES: usize = 4 * 1024 * 1024;
/// The only frame accepted before authentication is `mcp/authenticate` with a pairing token,
/// a few hundred bytes. The 4 MiB request limit must not apply to a peer that has proved
/// nothing yet.
const MAX_AUTH_LINE_BYTES: usize = 16 * 1024;
/// Total time a peer gets to complete the handshake. A per-read timeout alone lets a peer
/// hold a thread forever by sending one byte every few seconds.
const AUTH_HANDSHAKE_TIMEOUT: Duration = Duration::from_secs(10);
/// How often a blocked handshake read wakes to check the deadline.
const AUTH_READ_SLICE: Duration = Duration::from_millis(500);
/// Connections allowed to sit in the handshake at once. Each holds a thread; real clients
/// authenticate in milliseconds, so this only bounds a same-user process that opens
/// connections and never authenticates. Authenticated connections are not counted.
const MAX_UNAUTHENTICATED_CONNECTIONS: usize = 16;

/// How long stopping the listener waits for connection threads. Each one polls the stop flag
/// between backend calls, but a call into a wedged engine can block for many seconds and
/// `stop` runs on the Quit path. A thread that overruns is detached: its socket is closed and
/// the stop flag refuses any further tool step, so it can only finish the call it is in.
const WORKER_STOP_TIMEOUT: Duration = Duration::from_secs(3);

/// How long Stop, Pause and the like wait for the engine to release input. A healthy engine
/// answers well within this, so the buttons normally return with the keys already up.
const CLEANUP_GRACE: Duration = Duration::from_millis(200);

/// Join `handle` if it finishes by `deadline`; otherwise detach it.
fn join_by(handle: JoinHandle<()>, deadline: Instant) {
    while !handle.is_finished() {
        if Instant::now() >= deadline {
            return;
        }
        thread::sleep(Duration::from_millis(10));
    }
    let _ = handle.join();
}

/// Clean up each Mac on its own thread, so that one with a hung engine does not delay the rest.
fn start_clean_ups(
    backend: &Arc<dyn McpBackend>,
    cancel: bool,
    released: Vec<(PendingCleanup, PressedInputState)>,
) -> Vec<JoinHandle<()>> {
    released
        .into_iter()
        .filter_map(|(pending, pressed)| {
            let backend = Arc::clone(backend);
            // A thread that cannot start drops `pending`, which ends the clean-up.
            thread::Builder::new()
                .spawn(move || clean_up_input(&*backend, pending.vm_id(), cancel, pressed))
                .map_err(|e| eprintln!("[MCP] Could not release client input: {e}"))
                .ok()
        })
        .collect()
}

/// One handshake slot, released when the connection authenticates or closes.
struct PreAuthSlot(Arc<AtomicUsize>);

impl PreAuthSlot {
    fn try_acquire(counter: &Arc<AtomicUsize>, limit: usize) -> Option<Self> {
        counter
            .fetch_update(Ordering::AcqRel, Ordering::Acquire, |n| {
                (n < limit).then_some(n + 1)
            })
            .ok()
            .map(|_| Self(Arc::clone(counter)))
    }
}

impl Drop for PreAuthSlot {
    fn drop(&mut self) {
        self.0.fetch_sub(1, Ordering::AcqRel);
    }
}

#[derive(Debug, Clone)]
pub struct ResolvedSocketPaths {
    pub mcp_dir: PathBuf,
    pub socket_path: PathBuf,
    pub endpoint_file: PathBuf,
    pub temp_dir: Option<PathBuf>,
}

/// Choose `<mcp_dir>/mcp.sock` when within Darwin's `sun_path` limit, or fall back to a private
/// `0700` directory under `$TMPDIR` / `/tmp` while recording the socket path in `<mcp_dir>/endpoint`.
pub fn resolve_socket_paths(mcp_dir: &Path) -> Result<ResolvedSocketPaths, String> {
    ensure_private_dir(mcp_dir)?;
    let candidate = mcp_dir.join(SOCKET_FILE_NAME);
    let candidate_str = candidate.to_string_lossy();
    let endpoint_file = mcp_dir.join(ENDPOINT_FILE_NAME);
    if candidate_str.len() <= MAX_SUN_PATH_BYTES {
        return Ok(ResolvedSocketPaths {
            mcp_dir: mcp_dir.to_path_buf(),
            socket_path: candidate,
            endpoint_file,
            temp_dir: None,
        });
    }

    let uid = unsafe { libc::geteuid() };
    let mut hasher = Sha256::new();
    hasher.update(mcp_dir.to_string_lossy().as_bytes());
    let digest = hasher.finalize();
    let tag: String = digest.iter().take(4).map(|b| format!("{b:02x}")).collect();
    let base_tmp = std::env::var_os("TMPDIR")
        .map(PathBuf::from)
        .filter(|p| p.to_string_lossy().len() <= 60)
        .unwrap_or_else(|| PathBuf::from("/tmp"));
    let temp_dir = base_tmp.join(format!("ss-mcp-{uid}-{tag}"));
    ensure_private_dir(&temp_dir)?;
    let short_sock = temp_dir.join(SOCKET_FILE_NAME);
    if short_sock.to_string_lossy().len() > MAX_SUN_PATH_BYTES {
        let fallback_dir = PathBuf::from(format!("/tmp/ss-mcp-{uid}-{tag}"));
        ensure_private_dir(&fallback_dir)?;
        let fallback_sock = fallback_dir.join(SOCKET_FILE_NAME);
        return Ok(ResolvedSocketPaths {
            mcp_dir: mcp_dir.to_path_buf(),
            socket_path: fallback_sock,
            endpoint_file,
            temp_dir: Some(fallback_dir),
        });
    }
    Ok(ResolvedSocketPaths {
        mcp_dir: mcp_dir.to_path_buf(),
        socket_path: short_sock,
        endpoint_file,
        temp_dir: Some(temp_dir),
    })
}

fn write_endpoint_file(endpoint_file: &Path, socket_path: &Path) -> Result<(), String> {
    let parent = endpoint_file
        .parent()
        .ok_or_else(|| "Endpoint path has no parent".to_string())?;
    ensure_private_dir(parent)?;
    let tmp = parent.join(format!(".endpoint.tmp.{}", std::process::id()));
    let mut opts = OpenOptions::new();
    opts.write(true).create(true).truncate(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        opts.mode(0o600);
        opts.custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC);
    }
    let mut file = opts
        .open(&tmp)
        .map_err(|e| format!("Failed to stage endpoint file: {e}"))?;
    let sock_str = socket_path
        .to_str()
        .ok_or_else(|| "Socket path is not valid UTF-8".to_string())?;
    file.write_all(sock_str.as_bytes())
        .map_err(|e| format!("Failed to write endpoint file: {e}"))?;
    file.write_all(b"\n")
        .map_err(|e| format!("Failed to write endpoint newline: {e}"))?;
    file.sync_all()
        .map_err(|e| format!("Failed to flush endpoint file: {e}"))?;
    drop(file);
    fs::set_permissions(&tmp, fs::Permissions::from_mode(0o600))
        .map_err(|e| format!("Failed to set endpoint permissions: {e}"))?;
    fs::rename(&tmp, endpoint_file).map_err(|e| format!("Failed to install endpoint file: {e}"))?;
    Ok(())
}

fn remove_socket_artifacts(paths: &ResolvedSocketPaths) {
    let _ = fs::remove_file(&paths.endpoint_file);
    let _ = fs::remove_file(&paths.socket_path);
    let default_sock = paths.mcp_dir.join(SOCKET_FILE_NAME);
    if default_sock != paths.socket_path {
        let _ = fs::remove_file(&default_sock);
    }
    if let Some(ref tmp) = paths.temp_dir {
        let _ = fs::remove_dir(tmp);
    }
}

struct ActiveConnection {
    client_id: String,
    stream: UnixStream,
    bound_vms: Mutex<HashSet<String>>,
}

#[derive(Default)]
struct ConnectionRegistry {
    next_id: AtomicU64,
    conns: Mutex<HashMap<u64, Arc<ActiveConnection>>>,
}

struct RegisteredConnectionGuard {
    registry: Arc<ConnectionRegistry>,
    id: u64,
}

impl Drop for RegisteredConnectionGuard {
    fn drop(&mut self) {
        self.registry.unregister(self.id);
    }
}

impl ConnectionRegistry {
    fn register(&self, client_id: &str, stream: &UnixStream) -> Option<(u64, Arc<ActiveConnection>)> {
        let cloned = stream.try_clone().ok()?;
        let id = self.next_id.fetch_add(1, Ordering::Relaxed) + 1;
        let conn = Arc::new(ActiveConnection {
            client_id: client_id.to_string(),
            stream: cloned,
            bound_vms: Mutex::new(HashSet::new()),
        });
        if let Ok(mut guard) = self.conns.lock() {
            guard.insert(id, Arc::clone(&conn));
        }
        Some((id, conn))
    }

    fn unregister(&self, id: u64) {
        if let Ok(mut guard) = self.conns.lock() {
            guard.remove(&id);
        }
    }

    fn unregister_and_release_if_last(
        &self,
        id: u64,
        client_id: &str,
        control: &Arc<ControlCoordinator>,
    ) -> Vec<(PendingCleanup, PressedInputState)> {
        let Ok(mut guard) = self.conns.lock() else {
            return Vec::new();
        };
        guard.remove(&id);
        // A connection already shut down does not count: its worker can stay registered while a
        // call into a hung engine finishes, and must not keep a departed client's lease alive.
        let still_connected = guard
            .values()
            .any(|c| c.client_id == client_id && !input_disconnected(&c.stream));
        if still_connected {
            return Vec::new();
        }
        // Release while holding `conns` so a concurrent reconnect cannot acquire a
        // fresh lease in between unregistering and releasing (lock order: conns -> state).
        control.release_client_silent(client_id)
    }

    fn close_client(&self, client_id: &str) {
        let targets: Vec<Arc<ActiveConnection>> = self
            .conns
            .lock()
            .map(|guard| {
                guard
                    .values()
                    .filter(|c| c.client_id == client_id)
                    .cloned()
                    .collect()
            })
            .unwrap_or_default();
        for conn in targets {
            let _ = conn.stream.shutdown(Shutdown::Both);
        }
    }

    fn close_vm(&self, vm_id: &str) {
        let targets: Vec<Arc<ActiveConnection>> = self
            .conns
            .lock()
            .map(|guard| {
                guard
                    .values()
                    .filter(|c| {
                        c.bound_vms
                            .lock()
                            .is_ok_and(|vms| vms.contains(vm_id))
                    })
                    .cloned()
                    .collect()
            })
            .unwrap_or_default();
        for conn in targets {
            let _ = conn.stream.shutdown(Shutdown::Both);
        }
    }

    fn close_all(&self) {
        let targets: Vec<Arc<ActiveConnection>> = self
            .conns
            .lock()
            .map(|guard| guard.values().cloned().collect())
            .unwrap_or_default();
        for conn in targets {
            let _ = conn.stream.shutdown(Shutdown::Both);
        }
    }
}

pub struct McpServerHandle {
    paths: ResolvedSocketPaths,
    stop: Arc<AtomicBool>,
    registry: Arc<ConnectionRegistry>,
    thread: Option<JoinHandle<()>>,
}

impl McpServerHandle {
    pub fn socket_path(&self) -> &Path {
        &self.paths.socket_path
    }

    pub fn endpoint_file(&self) -> &Path {
        &self.paths.endpoint_file
    }

    /// `registry` outlives the listener. A worker detached by an earlier `stop` unregisters
    /// late, and has to see that its client has since reconnected before releasing the lease.
    fn start(
        mcp_dir: &Path,
        services: Arc<ToolServices>,
        registry: Arc<ConnectionRegistry>,
    ) -> Result<Self, String> {
        let paths = resolve_socket_paths(mcp_dir)?;
        let _ = fs::remove_file(&paths.endpoint_file);
        let _ = fs::remove_file(&paths.socket_path);
        let listener = UnixListener::bind(&paths.socket_path)
            .map_err(|e| format!("Failed to bind MCP socket: {}", scrub_host_paths(&e.to_string())))?;
        fs::set_permissions(&paths.socket_path, fs::Permissions::from_mode(0o600))
            .map_err(|e| format!("Failed to set MCP socket mode 0600: {e}"))?;
        listener
            .set_nonblocking(true)
            .map_err(|e| format!("Failed to configure nonblocking MCP listener: {e}"))?;
        write_endpoint_file(&paths.endpoint_file, &paths.socket_path)?;

        let stop = Arc::new(AtomicBool::new(false));
        let stop_bg = Arc::clone(&stop);
        let reg_bg = Arc::clone(&registry);
        let sock_for_wake = paths.socket_path.clone();
        let handle = thread::Builder::new()
            .name("ss-mcp-listener".to_string())
            .spawn(move || {
                let mut workers: Vec<JoinHandle<()>> = Vec::new();
                let pre_auth = Arc::new(AtomicUsize::new(0));
                while !stop_bg.load(Ordering::Relaxed) {
                    match listener.accept() {
                        Ok((stream, _addr)) => {
                            if stop_bg.load(Ordering::Relaxed) {
                                let _ = stream.shutdown(Shutdown::Both);
                                break;
                            }
                            let Some(slot) = PreAuthSlot::try_acquire(
                                &pre_auth,
                                MAX_UNAUTHENTICATED_CONNECTIONS,
                            ) else {
                                let _ = stream.shutdown(Shutdown::Both);
                                continue;
                            };
                            let svc = Arc::clone(&services);
                            let reg = Arc::clone(&reg_bg);
                            let stop_conn = Arc::clone(&stop_bg);
                            if let Ok(worker) = thread::Builder::new()
                                .name("ss-mcp-conn".to_string())
                                .spawn(move || handle_connection(stream, svc, reg, stop_conn, slot))
                            {
                                workers.retain(|w| !w.is_finished());
                                workers.push(worker);
                            }
                        }
                        Err(ref e) if e.kind() == io::ErrorKind::WouldBlock => {
                            thread::sleep(Duration::from_millis(50));
                        }
                        Err(_) => {
                            if stop_bg.load(Ordering::Relaxed) {
                                break;
                            }
                            thread::sleep(Duration::from_millis(50));
                        }
                    }
                }
                // `stop` has closed every registered connection, and a handshake that finishes
                // later sees the stop flag. Closing again here could hit the next listener's.
                let deadline = Instant::now() + WORKER_STOP_TIMEOUT;
                for w in workers {
                    join_by(w, deadline);
                }
                let _ = sock_for_wake;
            })
            .map_err(|e| format!("Failed to spawn MCP listener thread: {e}"))?;

        Ok(Self {
            paths,
            stop,
            registry,
            thread: Some(handle),
        })
    }

    pub fn close_client(&self, client_id: &str) {
        self.registry.close_client(client_id);
    }

    pub fn close_vm(&self, vm_id: &str) {
        self.registry.close_vm(vm_id);
    }

    pub fn stop(&mut self) {
        self.stop.store(true, Ordering::SeqCst);
        self.registry.close_all();
        if let Some(handle) = self.thread.take() {
            // The listener needs its own margin past the workers' deadline to return.
            join_by(handle, Instant::now() + WORKER_STOP_TIMEOUT + Duration::from_secs(1));
        }
        remove_socket_artifacts(&self.paths);
    }
}

impl Drop for McpServerHandle {
    fn drop(&mut self) {
        self.stop();
    }
}

fn write_jsonrpc_line(stream: &mut UnixStream, payload: &Value) -> io::Result<()> {
    let encoded = serde_json::to_string(payload).unwrap_or_else(|_| "{}".to_string());
    stream.write_all(encoded.as_bytes())?;
    stream.write_all(b"\n")?;
    stream.flush()
}

fn send_jsonrpc_error_data(
    stream: &mut UnixStream,
    id: Value,
    code: i64,
    message: &str,
    scrub: bool,
    data: Option<Value>,
) -> io::Result<()> {
    let safe_msg = if scrub {
        scrub_host_paths_bounded(message, MAX_ERROR_MESSAGE_BYTES)
    } else {
        crate::mcp::redact::truncate_utf8(message, 32_768).to_string()
    };
    let mut err_obj = json!({
        "code": code,
        "message": safe_msg,
    });
    if let Some(d) = data {
        err_obj["data"] = d;
    }
    write_jsonrpc_line(
        stream,
        &json!({
            "jsonrpc": "2.0",
            "id": id,
            "error": err_obj,
        }),
    )
}

fn send_jsonrpc_error(
    stream: &mut UnixStream,
    id: Value,
    code: i64,
    message: &str,
    reason: Option<&str>,
) -> io::Result<()> {
    send_jsonrpc_error_data(
        stream,
        id,
        code,
        message,
        true,
        reason.map(|r| json!({ "reason": r })),
    )
}

fn read_limited_line<R: BufRead>(reader: &mut R, buf: &mut String) -> io::Result<usize> {
    read_bounded_line(reader, buf, MAX_RPC_LINE_BYTES, None)
}

/// Read one newline-terminated frame of at most `max_bytes`. With a `deadline`, a read that
/// times out is retried until the deadline passes, so the limit covers the whole frame and
/// not each read; without one, a read timeout is returned to the caller as before.
fn read_bounded_line<R: BufRead>(
    reader: &mut R,
    buf: &mut String,
    max_bytes: usize,
    deadline: Option<Instant>,
) -> io::Result<usize> {
    buf.clear();
    let mut raw = Vec::new();
    loop {
        if deadline.is_some_and(|d| Instant::now() >= d) {
            return Err(io::Error::new(
                io::ErrorKind::TimedOut,
                "JSON-RPC frame not completed before the deadline",
            ));
        }
        let available = match reader.fill_buf() {
            Ok(available) => available,
            Err(err)
                if deadline.is_some()
                    && matches!(
                        err.kind(),
                        io::ErrorKind::WouldBlock
                            | io::ErrorKind::TimedOut
                            | io::ErrorKind::Interrupted
                    ) =>
            {
                continue;
            }
            Err(err) => return Err(err),
        };
        if available.is_empty() {
            break;
        }
        if let Some(pos) = available.iter().position(|&b| b == b'\n') {
            let take = pos + 1;
            if raw.len() + take > max_bytes {
                return Err(io::Error::new(
                    io::ErrorKind::InvalidData,
                    "JSON-RPC frame exceeds its size limit",
                ));
            }
            raw.extend_from_slice(&available[..take]);
            reader.consume(take);
            break;
        }
        let len = available.len();
        if raw.len() + len > max_bytes {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                "JSON-RPC frame exceeds its size limit",
            ));
        }
        raw.extend_from_slice(available);
        reader.consume(len);
    }
    if raw.is_empty() {
        return Ok(0);
    }
    // Decode UTF-8 only after assembling the full line so multi-byte characters
    // split across socket read boundaries never fail spuriously.
    let decoded = String::from_utf8(raw)
        .map_err(|_| io::Error::new(io::ErrorKind::InvalidData, "Invalid UTF-8 frame"))?;
    let total = decoded.len();
    *buf = decoded;
    Ok(total)
}

#[cfg(test)]
pub(crate) fn read_auth_line_for_test<R: BufRead>(
    reader: &mut R,
    buf: &mut String,
    deadline: Instant,
) -> io::Result<usize> {
    read_bounded_line(reader, buf, MAX_AUTH_LINE_BYTES, Some(deadline))
}

#[cfg(test)]
pub(crate) fn pre_auth_slots_for_test(limit: usize, attempts: usize) -> usize {
    let counter = Arc::new(AtomicUsize::new(0));
    let held: Vec<_> = (0..attempts)
        .filter_map(|_| PreAuthSlot::try_acquire(&counter, limit))
        .collect();
    let granted = held.len();
    drop(held);
    assert_eq!(counter.load(Ordering::Acquire), 0);
    granted
}

#[cfg(test)]
pub(crate) fn read_limited_line_for_test<R: BufRead>(
    reader: &mut R,
    buf: &mut String,
) -> io::Result<usize> {
    read_limited_line(reader, buf)
}

fn handle_connection(
    mut stream: UnixStream,
    services: Arc<ToolServices>,
    registry: Arc<ConnectionRegistry>,
    stop: Arc<AtomicBool>,
    pre_auth_slot: PreAuthSlot,
) {
    let expected_uid = unsafe { libc::geteuid() };
    let Ok(peer_uid) = peer_uid_of(&stream) else {
        let _ = stream.shutdown(Shutdown::Both);
        return;
    };
    if peer_uid != expected_uid {
        let _ = services.audit.record(
            "-",
            "-",
            "-",
            "-",
            "session.authenticate",
            "host-observed",
            None,
            summarize_args(&json!({ "reason": "peer-uid-mismatch" })),
            "refused",
            Some("unauthorized"),
            0,
        );
        let _ = stream.shutdown(Shutdown::Both);
        return;
    }

    let _ = stream.set_nonblocking(false);
    // Short read slices so the handshake deadline below is checked even when the peer
    // sends nothing; the deadline, not the slice, is the limit.
    let _ = stream.set_read_timeout(Some(AUTH_READ_SLICE));
    let _ = stream.set_write_timeout(Some(Duration::from_secs(10)));
    let auth_deadline = Instant::now() + AUTH_HANDSHAKE_TIMEOUT;

    let read_stream = match stream.try_clone() {
        Ok(s) => s,
        Err(_) => return,
    };
    let mut reader = BufReader::new(read_stream);
    let mut line = String::new();

    // First message MUST be `mcp/authenticate` before exposing any MCP surface.
    let (auth_client, _reg_guard, active_conn): (
        AuthenticatedClient,
        RegisteredConnectionGuard,
        Arc<ActiveConnection>,
    ) = match read_bounded_line(
        &mut reader,
        &mut line,
        MAX_AUTH_LINE_BYTES,
        Some(auth_deadline),
    ) {
        Ok(0) | Err(_) => {
            let _ = stream.shutdown(Shutdown::Both);
            return;
        }
        Ok(_) => {
            let parsed: Value = match serde_json::from_str(line.trim()) {
                Ok(v) => v,
                Err(_) => {
                    let _ = send_jsonrpc_error(
                        &mut stream,
                        Value::Null,
                        -32700,
                        "Malformed JSON auth frame",
                        Some("unauthorized"),
                    );
                    let _ = stream.shutdown(Shutdown::Both);
                    return;
                }
            };
            let id = parsed.get("id").cloned().unwrap_or(Value::Null);
            let method = parsed.get("method").and_then(|v| v.as_str()).unwrap_or("");
            if method != "mcp/authenticate" {
                let _ = services.audit.record(
                    "-",
                    "-",
                    "-",
                    "-",
                    "session.authenticate",
                    "host-observed",
                    None,
                    summarize_args(&json!({ "method": method })),
                    "refused",
                    Some("unauthorized"),
                    0,
                );
                let _ = send_jsonrpc_error(
                    &mut stream,
                    id,
                    MCP_ERR_UNAUTHORIZED,
                    "Authentication handshake required before MCP requests",
                    Some("unauthorized"),
                );
                let _ = stream.shutdown(Shutdown::Both);
                return;
            }
            let token = parsed
                .get("params")
                .and_then(|p| p.get("token"))
                .and_then(|v| v.as_str())
                .unwrap_or("");
            let Some(auth) = services.clients.authenticate(token) else {
                let _ = services.audit.record(
                    "-",
                    "-",
                    "-",
                    "-",
                    "session.authenticate",
                    "host-observed",
                    None,
                    summarize_args(&json!({ "reason": "bad-token" })),
                    "refused",
                    Some("unauthorized"),
                    0,
                );
                let _ = send_jsonrpc_error(
                    &mut stream,
                    id,
                    MCP_ERR_UNAUTHORIZED,
                    "Invalid or revoked pairing token",
                    Some("unauthorized"),
                );
                let _ = stream.shutdown(Shutdown::Both);
                return;
            };
            // Register BEFORE sending `authenticated: true` so any immediate
            // revoke_client() / close_client() / close_all() after the peer
            // observes the auth reply cannot miss this connection.
            let Some((conn_id, active_conn)) = registry.register(&auth.client_id, &stream) else {
                let _ = stream.shutdown(Shutdown::Both);
                return;
            };
            let reg_guard = RegisteredConnectionGuard {
                registry: Arc::clone(&registry),
                id: conn_id,
            };
            if stop.load(Ordering::Relaxed)
                || !services
                    .clients
                    .is_client_token_current(&auth.client_id, &auth.token_sha256)
            {
                let _ = send_jsonrpc_error(
                    &mut stream,
                    id,
                    MCP_ERR_UNAUTHORIZED,
                    "Invalid or revoked pairing token",
                    Some("unauthorized"),
                );
                let _ = stream.shutdown(Shutdown::Both);
                return;
            }
            if write_jsonrpc_line(
                &mut stream,
                &json!({
                    "jsonrpc": "2.0",
                    "id": id,
                    "result": {
                        "authenticated": true,
                        "client_id": auth.client_id,
                        "client_name": auth.name,
                    }
                }),
            )
            .is_err()
            {
                let _ = stream.shutdown(Shutdown::Both);
                return;
            }
            (auth, reg_guard, active_conn)
        }
    };

    if stop.load(Ordering::Relaxed)
        || !services
            .clients
            .is_client_token_current(&auth_client.client_id, &auth_client.token_sha256)
    {
        let _ = stream.shutdown(Shutdown::Both);
        return;
    }

    // Authenticated: this connection no longer counts against the handshake limit.
    drop(pre_auth_slot);

    // Switch back to blocking reads without short idle timeout once authenticated.
    let _ = stream.set_read_timeout(None);
    let _ = reader.get_ref().set_read_timeout(None);
    let _ = stream.set_write_timeout(Some(Duration::from_secs(30)));

    let session = ClientSessionState::default();

    while !stop.load(Ordering::Relaxed) {
        match read_limited_line(&mut reader, &mut line) {
            Ok(0) | Err(_) => break,
            Ok(_) => {
                let trimmed = line.trim();
                if trimmed.is_empty() {
                    continue;
                }
                if stop.load(Ordering::Relaxed) {
                    break;
                }
                if !services
                    .clients
                    .is_client_token_current(&auth_client.client_id, &auth_client.token_sha256)
                {
                    if let Ok(parsed) = serde_json::from_str::<Value>(trimmed) {
                        if let Some(id) = parsed.get("id").cloned() {
                            let _ = send_jsonrpc_error(
                                &mut stream,
                                id,
                                MCP_ERR_UNAUTHORIZED,
                                "Client pairing has been revoked",
                                Some("unauthorized"),
                            );
                        }
                    }
                    break;
                }
                let parsed: Value = match serde_json::from_str(trimmed) {
                    Ok(v) => v,
                    Err(_) => {
                        let _ = send_jsonrpc_error(
                            &mut stream,
                            Value::Null,
                            -32700,
                            "Malformed JSON-RPC request",
                            Some("parse-error"),
                        );
                        continue;
                    }
                };
                let id_opt = parsed.get("id").cloned();
                let method = parsed.get("method").and_then(|v| v.as_str()).unwrap_or("");
                let params = parsed.get("params").cloned().unwrap_or_else(|| json!({}));

                // Notifications omit `id` and expect no reply.
                if id_opt.is_none() || id_opt == Some(Value::Null) && method.starts_with("notifications/") {
                    continue;
                }
                let id = id_opt.unwrap_or(Value::Null);

                match method {
                    "initialize" => {
                        let requested_proto = params
                            .get("protocolVersion")
                            .and_then(|v| v.as_str())
                            .unwrap_or("2024-11-05");
                        let reply = json!({
                            "jsonrpc": "2.0",
                            "id": id,
                            "result": {
                                "protocolVersion": requested_proto,
                                "capabilities": {
                                    "tools": { "listChanged": false }
                                },
                                "serverInfo": {
                                    "name": "SheepStation",
                                    "version": env!("CARGO_PKG_VERSION"),
                                }
                            }
                        });
                        if write_jsonrpc_line(&mut stream, &reply).is_err() {
                            break;
                        }
                    }
                    "ping" => {
                        if write_jsonrpc_line(
                            &mut stream,
                            &json!({ "jsonrpc": "2.0", "id": id, "result": {} }),
                        )
                        .is_err()
                        {
                            break;
                        }
                    }
                    "tools/list" => {
                        if write_jsonrpc_line(
                            &mut stream,
                            &json!({ "jsonrpc": "2.0", "id": id, "result": list_tools_payload() }),
                        )
                        .is_err()
                        {
                            break;
                        }
                    }
                    "tools/call" => {
                        let tool_name = params
                            .get("name")
                            .and_then(|v| v.as_str())
                            .unwrap_or("");
                        let arguments = params
                            .get("arguments")
                            .cloned()
                            .unwrap_or_else(|| json!({}));
                        if tool_name.is_empty() {
                            let _ = send_jsonrpc_error(
                                &mut stream,
                                id,
                                JSONRPC_INVALID_PARAMS,
                                "tools/call requires 'name'",
                                Some("invalid-params"),
                            );
                            continue;
                        }
                        if let Some(vm_id) = arguments
                            .get("vm_id")
                            .and_then(|v| v.as_str())
                            .map(str::trim)
                            .filter(|s| !s.is_empty())
                        {
                            if let Ok(mut bv) = active_conn.bound_vms.lock() {
                                bv.insert(vm_id.to_string());
                            }
                        }
                        match dispatch_tool_call(
                            &services,
                            &auth_client,
                            &session,
                            tool_name,
                            &arguments,
                            &|| stop.load(Ordering::Relaxed) || input_disconnected(&stream),
                        ) {
                            Ok(result) => {
                                if write_jsonrpc_line(
                                    &mut stream,
                                    &json!({ "jsonrpc": "2.0", "id": id, "result": result }),
                                )
                                .is_err()
                                {
                                    break;
                                }
                            }
                            Err(err) => {
                                let data = err.into_jsonrpc_data();
                                if send_jsonrpc_error_data(
                                    &mut stream,
                                    id,
                                    err.code,
                                    &err.message,
                                    !err.preserve_message,
                                    Some(data),
                                )
                                .is_err()
                                {
                                    break;
                                }
                            }
                        }
                    }
                    other => {
                        let _ = send_jsonrpc_error(
                            &mut stream,
                            id,
                            JSONRPC_METHOD_NOT_FOUND,
                            &format!("Unsupported JSON-RPC method '{other}'"),
                            Some("method-not-found"),
                        );
                    }
                }
            }
        }
    }

    let reg_id = _reg_guard.id;
    std::mem::forget(_reg_guard);
    let released = registry.unregister_and_release_if_last(
        reg_id,
        &auth_client.client_id,
        &services.control,
    );
    if !released.is_empty() {
        services.control.notify_change();
        for worker in start_clean_ups(&services.backend, true, released) {
            let _ = worker.join();
        }
    }
    let _ = stream.shutdown(Shutdown::Both);
}

/// Coordinates MCP state across the desktop app and headless runner: store, consent, leases,
/// audit log, and dynamic socket listener lifecycle (`#161`, `#162`).
pub struct McpRuntime {
    pub mcp_dir: PathBuf,
    pub clients: Arc<ClientStore>,
    pub consent: Arc<ConsentBroker>,
    pub control: Arc<ControlCoordinator>,
    pub audit: Arc<AuditSink>,
    backend: Mutex<Option<Arc<dyn McpBackend>>>,
    // Serialize socket removal/rebind without holding server across worker joins.
    listener_transition: Mutex<()>,
    server: Mutex<Option<McpServerHandle>>,
    registry: Arc<ConnectionRegistry>,
    cleanup_grace: Duration,
}

impl McpRuntime {
    #[cfg(any(test, feature = "test-support"))]
    pub fn open_ephemeral() -> Arc<Self> {
        static SEQ: AtomicU64 = AtomicU64::new(1);
        let id = SEQ.fetch_add(1, Ordering::Relaxed);
        let dir = PathBuf::from(format!(
            "/tmp/ss-mcp-app-test-{}-{id}",
            std::process::id()
        ));
        Arc::new(Self::open(&dir).expect("ephemeral MCP runtime"))
    }

    pub fn open(mcp_dir: &Path) -> Result<Self, String> {
        let clients = Arc::new(ClientStore::open(mcp_dir)?);
        let consent = Arc::new(ConsentBroker::default());
        let control = Arc::new(ControlCoordinator::default());
        let audit = Arc::new(AuditSink::open(mcp_dir)?);
        Ok(Self {
            mcp_dir: mcp_dir.to_path_buf(),
            clients,
            consent,
            control,
            audit,
            backend: Mutex::new(None),
            listener_transition: Mutex::new(()),
            server: Mutex::new(None),
            registry: Arc::default(),
            // Core's tests look at the engine right afterwards, however busy the machine is.
            cleanup_grace: if cfg!(test) { Duration::from_secs(10) } else { CLEANUP_GRACE },
        })
    }

    #[cfg(test)]
    pub(crate) fn use_production_cleanup_grace(&mut self) {
        self.cleanup_grace = CLEANUP_GRACE;
    }

    pub fn set_backend(&self, backend: Arc<dyn McpBackend>) {
        if let Ok(mut guard) = self.backend.lock() {
            *guard = Some(backend);
        }
    }

    pub fn is_listening(&self) -> bool {
        self.server
            .lock()
            .map(|g| g.is_some())
            .unwrap_or(false)
    }

    pub fn endpoint_info(&self) -> Result<(bool, String), String> {
        let guard = self
            .server
            .lock()
            .map_err(|_| "MCP server lock poisoned".to_string())?;
        if let Some(ref handle) = *guard {
            Ok((true, handle.socket_path().to_string_lossy().to_string()))
        } else {
            let paths = resolve_socket_paths(&self.mcp_dir)?;
            Ok((false, paths.socket_path.to_string_lossy().to_string()))
        }
    }

    pub fn sync_listener(&self, enabled: bool) -> Result<(), String> {
        let _transition = self.listener_transition.lock()
            .map_err(|_| "MCP listener transition lock poisoned".to_string())?;
        let mut srv_guard = self
            .server
            .lock()
            .map_err(|_| "MCP server lock poisoned".to_string())?;
        if !enabled {
            let handle = srv_guard.take();
            drop(srv_guard);
            self.consent.cancel_all();
            if let Some(mut handle) = handle {
                handle.stop();
            }
            let paths = resolve_socket_paths(&self.mcp_dir)?;
            remove_socket_artifacts(&paths);
            return Ok(());
        }
        if srv_guard.is_some() {
            return Ok(());
        }
        let backend = self
            .backend
            .lock()
            .map_err(|_| "MCP backend lock poisoned".to_string())?
            .clone()
            .ok_or_else(|| "MCP backend is not initialized".to_string())?;
        let services = Arc::new(ToolServices {
            backend,
            clients: Arc::clone(&self.clients),
            consent: Arc::clone(&self.consent),
            control: Arc::clone(&self.control),
            audit: Arc::clone(&self.audit),
        });
        let handle = McpServerHandle::start(&self.mcp_dir, services, Arc::clone(&self.registry))?;
        *srv_guard = Some(handle);
        Ok(())
    }

    pub fn revoke_client(&self, client_id: &str) -> Result<bool, String> {
        let client_name = self
            .clients
            .list_clients()
            .into_iter()
            .find(|c| c.client_id == client_id)
            .map(|c| c.name)
            .unwrap_or_else(|| "-".to_string());
        let removed = self.clients.revoke_client(client_id)?;
        self.consent.cancel_for_client(client_id);
        let released = self.control.release_client(client_id);
        self.clean_up(true, released, self.cleanup_grace);
        if let Ok(guard) = self.server.lock() {
            if let Some(ref handle) = *guard {
                handle.close_client(client_id);
            }
        }
        if removed {
            let _ = self.audit.record(
                client_id,
                &client_name,
                "-",
                "-",
                "session.revoked",
                "host-observed",
                None,
                summarize_args(&json!({ "scope": "single-client" })),
                "ok",
                None,
                0,
            );
        }
        Ok(removed)
    }

    /// Take back one capability on one Mac. The client stays paired and connected; work in
    /// progress that relies on the grant stops at its next step.
    pub fn revoke_client_grant(
        &self,
        client_id: &str,
        vm_id: &str,
        capability: McpCapability,
    ) -> Result<(), String> {
        // Saving can fail after the grant is already gone from memory, so clean up first.
        let saved = self.clients.revoke_client_grant(client_id, vm_id, capability);
        // Only input leaves something behind, such as a held button. The other capabilities
        // share the lease, so taking it for them would stop typing the client may still do.
        if capability == McpCapability::ControlInput {
            let pending = self.control.begin_cleanup(vm_id);
            let (had_lease, pressed) = self.control.stop_client_control(vm_id, client_id);
            if had_lease {
                self.clean_up(true, vec![(pending, pressed)], self.cleanup_grace);
            }
        }
        saved
    }

    pub fn rotate_client_token(
        &self,
        client_id: &str,
    ) -> Result<(crate::mcp::auth::PairedClientRecord, String), String> {
        let res = self.clients.rotate_token(client_id)?;
        if let Ok(guard) = self.server.lock() {
            if let Some(ref handle) = *guard {
                handle.close_client(client_id);
            }
        }
        let _ = self.audit.record(
            client_id,
            &res.0.name,
            "-",
            "-",
            "session.token_rotated",
            "host-observed",
            None,
            summarize_args(&json!({})),
            "ok",
            None,
            0,
        );
        Ok(res)
    }

    pub fn revoke_all_clients(&self) -> Result<(), String> {
        self.clients.revoke_all()?;
        self.consent.cancel_all();
        for status in self.control.all_statuses() {
            self.halt_vm_control(&status.vm_id, self.cleanup_grace, ControlCoordinator::stop_vm_control);
        }
        self.control.clear_all();
        if let Ok(guard) = self.server.lock() {
            if let Some(ref handle) = *guard {
                handle.registry.close_all();
            }
        }
        let _ = self.audit.record(
            "*",
            "all-clients",
            "-",
            "-",
            "session.revoked_all",
            "host-observed",
            None,
            summarize_args(&json!({ "scope": "all-clients" })),
            "ok",
            None,
            0,
        );
        Ok(())
    }

    pub fn on_vm_disabled(&self, vm_id: &str, any_other_enabled: bool) {
        self.consent.cancel_for_vm(vm_id);
        self.clients.clear_session_grants_for_vm(vm_id);
        self.halt_vm_control(vm_id, self.cleanup_grace, ControlCoordinator::stop_vm_control);
        if let Ok(guard) = self.server.lock() {
            if let Some(ref handle) = *guard {
                handle.close_vm(vm_id);
            }
        }
        if !any_other_enabled {
            let _ = self.sync_listener(false);
        }
    }

    /// Leaves a manual pause in force: a client with the Lifecycle grant can cause a restart, and
    /// must not be able to lift the user's pause that way. The owner of the run calls
    /// `ControlCoordinator::resume` once the engine is gone.
    pub fn on_vm_stopped_or_restarted(&self, vm_id: &str) {
        self.consent.cancel_for_vm(vm_id);
        self.clients.clear_session_grants_for_vm(vm_id);
        self.halt_vm_control(vm_id, self.cleanup_grace, ControlCoordinator::stop_vm_control);
        // The app lists session grants, and these are gone.
        self.control.notify_change();
    }

    /// Cancel, release and redraw on another thread, waiting at most `grace`. Callers include the
    /// app's own buttons, which must not freeze because the Mac did.
    fn clean_up(
        &self,
        cancel: bool,
        released: Vec<(PendingCleanup, PressedInputState)>,
        grace: Duration,
    ) {
        if released.is_empty() {
            return;
        }
        let Some(backend) = self.backend.lock().ok().and_then(|g| g.clone()) else {
            return;
        };
        // The redraw may be skipped or late, so tell the app's own windows now.
        self.control.notify_change();
        let deadline = Instant::now() + grace;
        for worker in start_clean_ups(&backend, cancel, released) {
            join_by(worker, deadline);
        }
    }

    /// Take control with `halt`, which holds from here on, then clean up in the engine.
    fn halt_vm_control(
        &self,
        vm_id: &str,
        grace: Duration,
        halt: impl FnOnce(&ControlCoordinator, &str) -> (bool, PressedInputState),
    ) -> bool {
        let pending = self.control.begin_cleanup(vm_id);
        // Asked before the lease goes. With nothing to cancel, skip an engine round trip.
        let may_have_input = self.control.may_have_input_in_progress(vm_id);
        let (had_lease, pressed) = halt(&self.control, vm_id);
        self.clean_up(may_have_input, vec![(pending, pressed)], grace);
        had_lease
    }

    /// The user's Stop Control. Leaves the Mac paused until `resume_vm_control` or the end of
    /// the run, so a client that still holds a grant cannot resume by reconnecting. Permission to
    /// read files or run AppleScript ends here and must be given again: stopping withdraws them,
    /// unlike the others.
    pub fn stop_vm_control(&self, vm_id: &str) -> bool {
        self.clients.end_session_capability(vm_id, McpCapability::ReadFiles);
        self.clients.end_session_capability(vm_id, McpCapability::RunScripts);
        let stopped = self.halt_vm_control(vm_id, self.cleanup_grace, ControlCoordinator::stop_and_pause);
        if let Ok(guard) = self.server.lock() {
            if let Some(ref handle) = *guard {
                handle.close_vm(vm_id);
            }
        }
        stopped
    }

    pub fn on_user_input(&self, vm_id: &str, reason: Option<&str>) {
        let pending = self.control.begin_cleanup(vm_id);
        let pressed: PressedInputState = self.control.on_user_input(vm_id, reason);
        let has_pressed = !pressed.buttons.is_empty() || !pressed.keys.is_empty();
        if has_pressed || self.control.may_have_input_in_progress(vm_id) {
            self.clean_up(true, vec![(pending, pressed)], self.cleanup_grace);
        }
    }

    /// The user's Pause. Holds until `resume_vm_control` or the end of the run.
    pub fn pause_vm_control(&self, vm_id: &str) {
        self.halt_vm_control(vm_id, self.cleanup_grace, |control, id| (false, control.manual_pause(id)));
    }

    pub fn resume_vm_control(&self, vm_id: &str) -> bool {
        let resumed = self.control.resume(vm_id);
        if resumed {
            let pending = self.control.begin_cleanup(vm_id);
            let nothing = PressedInputState::default();
            self.clean_up(false, vec![(pending, nothing)], self.cleanup_grace);
        }
        resumed
    }

    pub fn shutdown(&self) {
        let _ = self.sync_listener(false);
        // Socket workers release on unregister. Drain any remaining leases
        // (including headless stdio) before discarding pressed input state.
        for status in self.control.all_statuses() {
            // The app is about to exit, so give the releases time to arrive.
            self.halt_vm_control(&status.vm_id, WORKER_STOP_TIMEOUT, ControlCoordinator::stop_vm_control);
        }
        self.control.clear_all();
    }
}

#[allow(dead_code)]
fn _mcp_internal_marker() -> i64 {
    MCP_ERR_INTERNAL
}
