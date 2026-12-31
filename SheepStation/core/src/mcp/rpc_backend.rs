//! Engine RPC + SHM console-frame adapters shared by app and headless MCP backends (#161 D2).

use crate::console_frame::{self, capture_frame_to_png, Channel, Snapshot};
use crate::mcp::gestures::SessionSnapshot;
use crate::mcp::tools::{
    map_guest_agent_reply, CapturedFrame, MacStatusInfo, ToolError, MCP_ERR_AGENT,
    MCP_ERR_INTERNAL, MCP_ERR_STALE_SESSION, TEMPORARY_SNAPSHOT_REASONS,
};
use crate::rpc_client::{
    GuestAgentReply, GuestAgentRequest, RpcClient, RpcReadError, UiSnapshotOptions,
};
#[cfg(feature = "mcp-dev-tools")]
use crate::rpc_client;
#[cfg(any(test, feature = "mcp-dev-tools"))]
use serde_json::json;
use serde_json::Value;
use std::collections::HashMap;
use std::path::Path;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::Mutex;
use std::thread;
use std::time::{Duration, Instant};

static NEXT_AGENT_CORR_NONCE: AtomicU64 = AtomicU64::new(1);

/// Tracks last-observed frame generation/sequence per `vm_id` so `capture_frame` and
/// `read_session_snapshot` agree on `generation`/`sequence` and detect resize transitions.
#[derive(Default)]
pub struct RpcFrameTracker {
    entries: Mutex<HashMap<String, (u32, u64, u64)>>,
}

impl RpcFrameTracker {
    pub fn record(&self, vm_id: &str, peer_pid: u32, generation: u64, sequence: u64) {
        if let Ok(mut guard) = self.entries.lock() {
            guard.insert(vm_id.to_string(), (peer_pid, generation, sequence));
        }
    }

    pub fn get(&self, vm_id: &str, peer_pid: u32) -> (u64, u64) {
        let Ok(guard) = self.entries.lock() else {
            return (0, 0);
        };
        match guard.get(vm_id) {
            Some(&(pid, gen, seq)) if pid == peer_pid => (gen, seq),
            _ => (0, 0),
        }
    }

    pub fn clear(&self, vm_id: &str) {
        if let Ok(mut guard) = self.entries.lock() {
            guard.remove(vm_id);
        }
    }
}

fn map_rpc_read_err(err: RpcReadError) -> ToolError {
    match err {
        RpcReadError::Transport(msg) => ToolError::stale("stale-session", msg),
        RpcReadError::Unavailable { reason, .. } => ToolError::stale("stale-session", reason),
        RpcReadError::Timeout(msg) => ToolError::internal(msg),
        RpcReadError::Protocol(msg)
        | RpcReadError::InvalidPayload(msg)
        | RpcReadError::Refused(msg) => ToolError::internal(msg),
    }
}

/// The engine answered, so the session is good; it just could not read the guest this time.
pub(crate) fn map_ui_snapshot_err(err: RpcReadError) -> ToolError {
    match err {
        RpcReadError::Unavailable { reason, .. }
            if TEMPORARY_SNAPSHOT_REASONS.contains(&reason.as_str()) =>
        {
            ToolError::new(
                MCP_ERR_INTERNAL, reason, "The Mac could not report its UI just now; try again",
            )
        }
        err => map_rpc_read_err(err),
    }
}

pub fn connect_vm_rpc(vm_dir: &Path) -> Result<RpcClient, ToolError> {
    RpcClient::connect_from_vm(vm_dir).map_err(|e| ToolError::stale("stale-session", e))
}

pub fn read_session_snapshot_for_dir(
    vm_id: &str,
    vm_dir: &Path,
    session_id: u64,
    epoch: u64,
    tracker: &RpcFrameTracker,
) -> Result<(SessionSnapshot, bool), ToolError> {
    let mut rpc = connect_vm_rpc(vm_dir)?;
    let peer_pid = rpc
        .peer_pid()
        .map_err(|e| ToolError::stale("stale-session", e))?;
    let frame = rpc.read_window_frame().map_err(map_rpc_read_err)?;
    let snap_status = rpc.read_snapshot_status().map_err(map_rpc_read_err)?;
    let (generation, sequence) = tracker.get(vm_id, peer_pid);
    // `WindowFrame.display_width`/`display_height` carry the host monitor bounds
    // (`SDL_GetDisplayUsableBounds`), whereas `frame.width`/`frame.height` track
    // the emulator window/canvas bounds.
    let canvas_w = frame.width.max(1);
    let canvas_h = frame.height.max(1);
    Ok((
        SessionSnapshot {
            session_id,
            peer_pid,
            epoch,
            generation,
            sequence,
            canvas_size: (canvas_w, canvas_h),
        },
        snap_status.restoring,
    ))
}

pub fn build_ui_snapshot_options(mode: &str, processes: Option<&str>) -> UiSnapshotOptions {
    // `rpc_client::ui_snapshot` rejects setting both `processes` and `ownership`.
    if let Some(proc_mode) = processes {
        UiSnapshotOptions {
            processes: Some(proc_mode.to_string()),
            ..Default::default()
        }
    } else {
        UiSnapshotOptions {
            ownership: if mode == "foreground" {
                Some("foreground-v1".to_string())
            } else {
                None
            },
            ..Default::default()
        }
    }
}

pub fn ui_snapshot_for_dir(
    vm_dir: &Path,
    mode: &str,
    processes: Option<&str>,
) -> Result<Value, ToolError> {
    let mut rpc = connect_vm_rpc(vm_dir)?;
    let opts = build_ui_snapshot_options(mode, processes);
    let reply = rpc.ui_snapshot(opts).map_err(map_ui_snapshot_err)?;
    Ok(reply.raw)
}

pub fn volume_list_for_dir(vm_dir: &Path) -> Result<Value, ToolError> {
    let mut rpc = connect_vm_rpc(vm_dir)?;
    let listing = rpc.volume_list().map_err(map_rpc_read_err)?;
    serde_json::to_value(&listing).map_err(|e| ToolError::internal(e.to_string()))
}

pub fn extfs_list_roots_for_dir(vm_dir: &Path) -> Result<Value, ToolError> {
    let mut rpc = connect_vm_rpc(vm_dir)?;
    let roots = rpc.read_extfs_list_roots().map_err(map_rpc_read_err)?;
    serde_json::to_value(&roots).map_err(|e| ToolError::internal(e.to_string()))
}

pub fn get_vm_status_for_dir(vm_dir: &Path) -> Result<MacStatusInfo, ToolError> {
    let mut rpc = connect_vm_rpc(vm_dir)?;
    let sleeping = rpc.read_vm_sleep().map_err(map_rpc_read_err)?;
    let snap = rpc.read_snapshot_status().map_err(map_rpc_read_err)?;
    let frame = rpc.read_window_frame().map_err(map_rpc_read_err)?;
    let seamless = rpc.read_seamless().map_err(map_rpc_read_err)?;
    Ok(MacStatusInfo {
        sleeping,
        restoring: snap.restoring,
        restore_completed: snap.restore_completed,
        seamless,
        window_width: frame.width,
        window_height: frame.height,
        display_width: frame.display_width,
        display_height: frame.display_height,
        fullscreen: frame.fullscreen,
    })
}

pub fn capture_frame_for_dir(
    vm_id: &str,
    vm_dir: &Path,
    tracker: &RpcFrameTracker,
) -> Result<CapturedFrame, ToolError> {
    let rpc_initial = connect_vm_rpc(vm_dir)?;
    let peer = rpc_initial
        .peer_pid()
        .map_err(|e| ToolError::stale("stale-session", e))?;
    let mut channel = Channel::new().map_err(|e| ToolError::internal(e.to_string()))?;
    let mut rpc = Some(rpc_initial);
    let session = std::process::id();
    let deadline = Instant::now() + Duration::from_millis(1500);
    loop {
        let snapshot = channel
            .request(peer, session, |sock_path| {
                console_frame::negotiate(&mut rpc, session, sock_path)
            })
            .map_err(ToolError::internal)?;
        match snapshot {
            Snapshot::Ready(frame) => {
                let png_bytes = capture_frame_to_png(&frame).map_err(ToolError::internal)?;
                let width = frame.header.width as i32;
                let height = frame.header.height as i32;
                let generation = frame.header.generation;
                let sequence = frame.header.sequence;
                tracker.record(vm_id, peer, generation, sequence);
                return Ok(CapturedFrame {
                    width,
                    height,
                    generation,
                    sequence,
                    png_bytes,
                });
            }
            Snapshot::Pending => {
                if Instant::now() >= deadline {
                    return Err(ToolError::internal(
                        "Timed out waiting for console frame readiness",
                    ));
                }
                if rpc.is_none() {
                    rpc = Some(connect_vm_rpc(vm_dir)?);
                }
                thread::sleep(Duration::from_millis(20));
            }
            Snapshot::Unavailable => {
                return Err(ToolError::new(
                    MCP_ERR_STALE_SESSION,
                    "stale-session",
                    "Console frame stream is unavailable (display not active or another console owner)",
                ));
            }
        }
    }
}

pub fn input_pointer_for_dir(vm_dir: &Path, x: i32, y: i32) -> Result<(), ToolError> {
    let mut rpc = connect_vm_rpc(vm_dir)?;
    rpc.input_pointer(x, y).map_err(ToolError::internal)
}

pub fn input_button_for_dir(vm_dir: &Path, button: i32, down: bool) -> Result<(), ToolError> {
    let mut rpc = connect_vm_rpc(vm_dir)?;
    rpc.input_button(button, down).map_err(ToolError::internal)
}

pub fn input_key_for_dir(vm_dir: &Path, mac_keycode: i32, down: bool) -> Result<(), ToolError> {
    let mut rpc = connect_vm_rpc(vm_dir)?;
    rpc.input_key(mac_keycode, down).map_err(ToolError::internal)
}

pub fn input_gesture_for_dir(vm_dir: &Path, plan: &Value) -> Result<Value, ToolError> {
    let plan_json = serde_json::to_string(plan)
        .map_err(|e| ToolError::invalid_params(format!("Invalid gesture JSON: {e}")))?;
    let mut rpc = connect_vm_rpc(vm_dir)?;
    rpc.input_gesture(&plan_json).map_err(ToolError::internal)
}

pub fn input_cursor_point_for_dir(vm_dir: &Path) -> Result<(i32, i32), ToolError> {
    let mut rpc = connect_vm_rpc(vm_dir)?;
    rpc.input_cursor_point().map_err(map_rpc_read_err)
}

pub fn set_vm_sleep_for_dir(vm_dir: &Path, paused: bool) -> Result<bool, ToolError> {
    let mut rpc = connect_vm_rpc(vm_dir)?;
    let reason = if paused { Some("mcp-pause") } else { None };
    rpc.set_vm_sleep(paused, reason).map_err(ToolError::internal)
}

pub(crate) fn prepare_snapshot_output_dir(
    snapshots_dir: &Path,
    label: Option<&str>,
) -> Result<(String, std::path::PathBuf, Option<String>), ToolError> {
    std::fs::create_dir_all(snapshots_dir)
        .map_err(|e| ToolError::internal(format!("Cannot prepare snapshot store: {e}")))?;
    let trimmed_label = label
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .map(str::to_string);
    // Choose a unique output name without pre-creating the snapshot directory.
    let now_ms = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_millis())
        .unwrap_or(0);
    let mut snapshot_id = format!("snap-{now_ms}");
    let mut attempt = 0u32;
    while snapshots_dir.join(&snapshot_id).symlink_metadata().is_ok() {
        attempt += 1;
        snapshot_id = format!("snap-{now_ms}-{attempt}");
    }
    let output_dir = snapshots_dir.join(&snapshot_id);
    Ok((snapshot_id, output_dir, trimmed_label))
}

pub fn save_snapshot_for_dir(vm_dir: &Path, label: Option<&str>) -> Result<Value, ToolError> {
    let snapshots_dir = vm_dir.join("snapshots");
    let (_snapshot_id, output_dir, _trimmed_label) =
        prepare_snapshot_output_dir(&snapshots_dir, label)?;
    let mut rpc = connect_vm_rpc(vm_dir)?;
    let out_str = output_dir
        .to_str()
        .ok_or_else(|| ToolError::internal("Snapshot path is not valid UTF-8"))?;
    let reply = rpc.save_snapshot(out_str, 0).map_err(ToolError::internal)?;
    serde_json::to_value(&reply).map_err(|e| ToolError::internal(e.to_string()))
}

fn map_agent_rpc_err(err: RpcReadError) -> ToolError {
    match err {
        RpcReadError::Transport(msg) => {
            ToolError::stale("stale-session", msg).with_agent_outcome("stale-session", None)
        }
        RpcReadError::Unavailable { reason, .. } => {
            ToolError::stale("stale-session", reason).with_agent_outcome("stale-session", None)
        }
        RpcReadError::Timeout(msg) => {
            ToolError::new(MCP_ERR_AGENT, "timeout", msg).with_agent_outcome("timeout", None)
        }
        RpcReadError::Refused(msg) => {
            ToolError::new(MCP_ERR_AGENT, "refused", msg).with_agent_outcome("refused", None)
        }
        RpcReadError::Protocol(msg) | RpcReadError::InvalidPayload(msg) => {
            ToolError::new(MCP_ERR_AGENT, "refused", msg).with_agent_outcome("refused", None)
        }
    }
}

pub fn agent_request_for_dir(
    vm_dir: &Path,
    request: &GuestAgentRequest,
) -> Result<GuestAgentReply, ToolError> {
    let mut rpc = connect_vm_rpc(vm_dir)?;
    agent_request_with_client(&mut rpc, request)
}

pub fn agent_request_with_client(
    rpc: &mut RpcClient,
    request: &GuestAgentRequest,
) -> Result<GuestAgentReply, ToolError> {
    let mut bound_request = request.clone();
    let expected_nonce = match bound_request.nonce {
        Some(ref existing) if !existing.trim().is_empty() => existing.clone(),
        _ => {
            let seq = NEXT_AGENT_CORR_NONCE.fetch_add(1, Ordering::Relaxed);
            let corr = format!("mcp-ga-{}-{seq}", std::process::id());
            bound_request.nonce = Some(corr.clone());
            corr
        }
    };
    let reply = rpc
        .guest_agent_request(&bound_request)
        .map_err(map_agent_rpc_err)?;
    if reply.nonce != expected_nonce {
        return Err(ToolError::new(
            MCP_ERR_AGENT,
            "refused",
            format!(
                "Guest Agent RPC correlation nonce mismatch (expected {:?}, got {:?})",
                expected_nonce, reply.nonce
            ),
        )
        .with_agent_outcome("refused", reply.os_err));
    }
    if matches!(request.verb.as_str(), "read" | "run_script") {
        // File contents and AppleScript outputs/errors are the guest's own text. Scrubbing host
        // paths would corrupt them (`agent_read` and `agent_run_script` map their own replies).
        return Ok(reply);
    }
    map_guest_agent_reply(reply).map_err(explain_ejected_disk)
}

/// The agent touches no disk that is ejected but still on the desktop. Say so, as `agent_read` does.
fn explain_ejected_disk(mut err: ToolError) -> ToolError {
    let os_err = err.data.as_ref().and_then(|d| d.get("os_err")).and_then(Value::as_i64);
    if err.reason == "guest-error" && os_err == Some(-53) {
        err.reason = "disk-ejected".into();
        err.message = "That disk is ejected, although it is still on the desktop. Insert it again to use it".into();
    }
    err
}

#[cfg(feature = "mcp-dev-tools")]
pub fn dev_read_memory_for_dir(vm_dir: &Path, addr: u32, len: u32) -> Result<Vec<u8>, ToolError> {
    let mut rpc = connect_vm_rpc(vm_dir)?;
    rpc.invoke_read_memory(addr, len)
        .map_err(ToolError::internal)
}

#[cfg(feature = "mcp-dev-tools")]
pub fn dev_dump_registers_for_dir(vm_dir: &Path) -> Result<Value, ToolError> {
    let mut rpc = connect_vm_rpc(vm_dir)?;
    let raw = rpc
        .invoke_get_string(rpc_client::METHOD_DUMP_REGISTERS)
        .map_err(ToolError::internal)?;
    Ok(serde_json::from_str(&raw).unwrap_or_else(|_| json!({ "raw": raw })))
}

#[cfg(feature = "mcp-dev-tools")]
fn resolve_vm_rpc_socket_path(vm_dir: &Path) -> Result<std::path::PathBuf, ToolError> {
    let discovery = vm_dir.join("rpc_socket");
    if discovery.exists() {
        let raw = std::fs::read_to_string(&discovery)
            .map_err(|e| ToolError::stale("stale-session", e.to_string()))?;
        return Ok(std::path::PathBuf::from(raw.trim()));
    }
    Ok(vm_dir.join("rpc.sock"))
}

#[cfg(feature = "mcp-dev-tools")]
pub fn dev_mem_search_for_dir(
    vm_dir: &Path,
    value: u32,
    start: u32,
    end: u32,
) -> Result<Value, ToolError> {
    use std::io::{Read, Write};
    use std::os::unix::net::UnixStream;
    let sock_path = resolve_vm_rpc_socket_path(vm_dir)?;
    let mut stream =
        UnixStream::connect(&sock_path).map_err(|e| ToolError::stale("stale-session", e.to_string()))?;
    let _ = stream.set_read_timeout(Some(Duration::from_secs(5)));
    let _ = stream.set_write_timeout(Some(Duration::from_secs(5)));
    let words: [i32; 9] = [
        rpc_client::RPC_MESSAGE_START,
        rpc_client::METHOD_MEM_SEARCH,
        rpc_client::RPC_TYPE_UINT32,
        value as i32,
        rpc_client::RPC_TYPE_UINT32,
        start as i32,
        rpc_client::RPC_TYPE_UINT32,
        end as i32,
        rpc_client::RPC_MESSAGE_END,
    ];
    for w in words {
        stream
            .write_all(&w.to_be_bytes())
            .map_err(|e| ToolError::internal(e.to_string()))?;
    }
    let read_i32 = |s: &mut UnixStream| -> Result<i32, ToolError> {
        let mut buf = [0u8; 4];
        s.read_exact(&mut buf)
            .map_err(|e| ToolError::internal(e.to_string()))?;
        Ok(i32::from_be_bytes(buf))
    };
    let marker = read_i32(&mut stream)?;
    if marker != rpc_client::RPC_MESSAGE_REPLY {
        return Err(ToolError::internal(format!(
            "MEM_SEARCH failed with marker {marker}"
        )));
    }
    let tag = read_i32(&mut stream)?;
    if tag != rpc_client::RPC_TYPE_STRING {
        return Err(ToolError::internal(format!(
            "MEM_SEARCH unexpected reply type {tag}"
        )));
    }
    let len = read_i32(&mut stream)?;
    if len < 0 || len > 16 * 1024 * 1024 {
        return Err(ToolError::internal("MEM_SEARCH reply length invalid"));
    }
    let mut raw = vec![0u8; len as usize];
    stream
        .read_exact(&mut raw)
        .map_err(|e| ToolError::internal(e.to_string()))?;
    let s = String::from_utf8_lossy(&raw);
    Ok(serde_json::from_str(&s).unwrap_or_else(|_| json!({ "raw": s.to_string() })))
}

#[cfg(feature = "mcp-dev-tools")]
pub fn dev_set_pref_for_dir(vm_dir: &Path, key: &str, value: &str) -> Result<Value, ToolError> {
    use std::io::{Read, Write};
    use std::os::unix::net::UnixStream;
    let sock_path = resolve_vm_rpc_socket_path(vm_dir)?;
    let mut stream =
        UnixStream::connect(&sock_path).map_err(|e| ToolError::stale("stale-session", e.to_string()))?;
    let _ = stream.set_read_timeout(Some(Duration::from_secs(5)));
    let _ = stream.set_write_timeout(Some(Duration::from_secs(5)));
    let write_i32 = |s: &mut UnixStream, v: i32| -> Result<(), ToolError> {
        s.write_all(&v.to_be_bytes())
            .map_err(|e| ToolError::internal(e.to_string()))
    };
    write_i32(&mut stream, rpc_client::RPC_MESSAGE_START)?;
    write_i32(&mut stream, rpc_client::METHOD_SET_PREF)?;
    write_i32(&mut stream, rpc_client::RPC_TYPE_STRING)?;
    write_i32(&mut stream, key.len() as i32)?;
    stream
        .write_all(key.as_bytes())
        .map_err(|e| ToolError::internal(e.to_string()))?;
    write_i32(&mut stream, rpc_client::RPC_TYPE_STRING)?;
    write_i32(&mut stream, value.len() as i32)?;
    stream
        .write_all(value.as_bytes())
        .map_err(|e| ToolError::internal(e.to_string()))?;
    write_i32(&mut stream, rpc_client::RPC_MESSAGE_END)?;
    let mut buf = [0u8; 4];
    stream
        .read_exact(&mut buf)
        .map_err(|e| ToolError::internal(e.to_string()))?;
    let reply = i32::from_be_bytes(buf);
    if reply == rpc_client::RPC_MESSAGE_ACK {
        Ok(json!({ "ok": true, "key": key }))
    } else {
        Err(ToolError::internal(format!("SET_PREF returned {reply}")))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_an_ejected_disk_is_explained_as_one() {
        let err = |outcome: &str, os_err: i16| {
            let reply = serde_json::from_value(json!({
                "ok": false, "trust": "guest-cooperative", "outcome": outcome, "os_err": os_err,
                "started": true, "stopped": true,
            }))
            .unwrap();
            explain_ejected_disk(map_guest_agent_reply(reply).unwrap_err())
        };
        let ejected = err("guest-error", -53);
        assert_eq!(ejected.reason, "disk-ejected");
        assert!(ejected.message.contains("Insert it again"));
        assert_eq!(ejected.into_jsonrpc_data()["os_err"], -53);
        assert_eq!(err("guest-error", -43).reason, "guest-error");
        assert_eq!(err("timeout", -53).reason, "timeout");
    }

    #[test]
    fn ui_snapshot_options_match_ui_introspect_and_are_mutually_exclusive() {
        let plain = build_ui_snapshot_options("plain", None);
        assert_eq!(plain.ownership, None);
        assert_eq!(plain.processes, None);

        let fg = build_ui_snapshot_options("foreground", None);
        assert_eq!(fg.ownership.as_deref(), Some("foreground-v1"));
        assert_eq!(fg.processes, None);

        let census = build_ui_snapshot_options("foreground", Some("census-v1"));
        assert_eq!(census.ownership, None);
        assert_eq!(census.processes.as_deref(), Some("census-v1"));
    }

    #[test]
    fn agent_request_surfaces_all_7_outcomes_scrubs_paths_and_fails_closed() {
        use crate::rpc_client::{self, GuestAgentOutcome};
        use std::io::{Read, Write};
        use std::os::unix::net::UnixStream;

        fn read_rpc_request(stream: &mut UnixStream) -> Value {
            let mut buf = [0u8; 4];
            stream.read_exact(&mut buf).unwrap();
            assert_eq!(i32::from_be_bytes(buf), rpc_client::RPC_MESSAGE_START);
            stream.read_exact(&mut buf).unwrap();
            assert_eq!(
                i32::from_be_bytes(buf),
                rpc_client::METHOD_GUEST_AGENT_REQUEST
            );
            stream.read_exact(&mut buf).unwrap();
            assert_eq!(i32::from_be_bytes(buf), rpc_client::RPC_TYPE_STRING);
            stream.read_exact(&mut buf).unwrap();
            let len = i32::from_be_bytes(buf) as usize;
            let mut payload = vec![0u8; len];
            stream.read_exact(&mut payload).unwrap();
            stream.read_exact(&mut buf).unwrap();
            assert_eq!(i32::from_be_bytes(buf), rpc_client::RPC_MESSAGE_END);
            serde_json::from_slice(&payload).unwrap()
        }

        fn write_rpc_reply(stream: &mut UnixStream, json_body: &str) {
            for w in [
                rpc_client::RPC_MESSAGE_REPLY,
                rpc_client::RPC_TYPE_STRING,
                json_body.len() as i32,
            ] {
                stream.write_all(&w.to_be_bytes()).unwrap();
            }
            stream.write_all(json_body.as_bytes()).unwrap();
            for w in [rpc_client::RPC_MESSAGE_END, rpc_client::RPC_MESSAGE_ACK] {
                stream.write_all(&w.to_be_bytes()).unwrap();
            }
        }

        let (client_stream, mut server_stream) = UnixStream::pair().unwrap();
        let server = thread::spawn(move || {
            // 1. ok (with host path in result/detail to verify scrubbing)
            let req1 = read_rpc_request(&mut server_stream);
            assert_eq!(req1["verb"], "list_finder_windows");
            let n1 = req1["nonce"].as_str().unwrap().to_string();
            write_rpc_reply(
                &mut server_stream,
                &json!({
                    "ok": true,
                    "trust": "guest-cooperative",
                    "nonce": n1,
                    "outcome": "ok",
                    "os_err": 0,
                    "result": {
                        "windows": [{ "index": 1, "name": "Macintosh HD", "visible": true }],
                        "count": 1,
                        "truncated": false,
                        "leaked_hint": "/Users/alice/Private/Mac.dsk"
                    },
                    "detail": "ok via /tmp/slot0/rpc_socket"
                })
                .to_string(),
            );

            // 2..7: agent-absent, agent-busy, timeout, refused, guest-error, stale-session
            for (outcome, os_err, detail) in [
                ("agent-absent", Value::Null, "no guest agent poll observed"),
                ("agent-busy", Value::Null, "another request in flight"),
                ("timeout", Value::Null, "timed out after 5000ms"),
                ("refused", Value::Null, "agent-unarmed"),
                ("guest-error", json!(-1712), "guest-error(-1712)"),
                ("stale-session", Value::Null, "guest session reset"),
            ] {
                let req = read_rpc_request(&mut server_stream);
                let n = req["nonce"].as_str().unwrap().to_string();
                write_rpc_reply(
                    &mut server_stream,
                    &json!({
                        "ok": false,
                        "trust": "guest-cooperative",
                        "nonce": n,
                        "outcome": outcome,
                        "os_err": os_err,
                        "result": null,
                        "detail": detail,
                    })
                    .to_string(),
                );
            }

            // 8. Forged ok=false with outcome="ok" must NOT fabricate success
            let req8 = read_rpc_request(&mut server_stream);
            let n8 = req8["nonce"].as_str().unwrap().to_string();
            write_rpc_reply(
                &mut server_stream,
                &json!({
                    "ok": false,
                    "trust": "guest-cooperative",
                    "nonce": n8,
                    "outcome": "ok",
                    "os_err": null,
                    "result": null,
                    "detail": "contradictory reply"
                })
                .to_string(),
            );

            // 9. Correlation nonce mismatch must fail closed
            let _req9 = read_rpc_request(&mut server_stream);
            write_rpc_reply(
                &mut server_stream,
                &json!({
                    "ok": true,
                    "trust": "guest-cooperative",
                    "nonce": "wrong-nonce",
                    "outcome": "ok",
                    "os_err": 0,
                    "result": null,
                    "detail": "ok"
                })
                .to_string(),
            );

            // File contents that look like a path, then a read that failed.
            for (outcome, os_err, result) in [
                ("ok", 0, json!({ "text": "see /Users/alice/x", "data_base64": "AAAA/Users/alice/BBBB" })),
                ("guest-error", -43, Value::Null),
            ] {
                let req = read_rpc_request(&mut server_stream);
                assert_eq!(req["verb"], "read");
                write_rpc_reply(
                    &mut server_stream,
                    &json!({
                        "ok": outcome == "ok", "trust": "guest-cooperative", "nonce": req["nonce"],
                        "outcome": outcome, "os_err": os_err, "result": result, "detail": "",
                        "started": true, "stopped": true
                    })
                    .to_string(),
                );
            }

            // run_script reply with host paths in both result text and error text must stay raw.
            for (stage, error_number, text) in [
                ("ok", 0, "see /Users/alice/Desktop/notes.txt"),
                ("run", -1728, "Can't get \"/Users/alice/secret.txt\"."),
            ] {
                let req = read_rpc_request(&mut server_stream);
                assert_eq!(req["verb"], "run_script");
                write_rpc_reply(
                    &mut server_stream,
                    &json!({
                        "ok": true, "trust": "guest-cooperative", "nonce": req["nonce"],
                        "outcome": "ok", "os_err": 0,
                        "result": {
                            "stage": stage,
                            "error_number": error_number,
                            "truncated": false,
                            "blocked": false,
                            "text": text
                        },
                        "detail": "ok",
                        "started": true, "stopped": true
                    })
                    .to_string(),
                );
            }

            // An item on an ejected disk.
            let req = read_rpc_request(&mut server_stream);
            write_rpc_reply(
                &mut server_stream,
                &json!({
                    "ok": false, "trust": "guest-cooperative", "nonce": req["nonce"],
                    "outcome": "guest-error", "os_err": -53, "result": null, "detail": "",
                    "started": true, "stopped": true
                })
                .to_string(),
            );

            // 10. RPC_MESSAGE_FAILURE -> refused
            let _req10 = read_rpc_request(&mut server_stream);
            server_stream
                .write_all(&rpc_client::RPC_MESSAGE_FAILURE.to_be_bytes())
                .unwrap();
        });

        let (peer_client, _peer_unused) = UnixStream::pair().unwrap();
        drop(_peer_unused);
        let dir = std::env::temp_dir().join(format!("ss-rpc-agent-test-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        // Verify RpcClient stream works directly with agent_request_with_client.
        drop(peer_client);

        let mut client = RpcClient::connect_from_stream_for_test(client_stream);
        let ok_reply = agent_request_with_client(
            &mut client,
            &GuestAgentRequest::list_finder_windows(Some(8)),
        )
        .unwrap();
        assert!(ok_reply.ok);
        assert_eq!(ok_reply.outcome, GuestAgentOutcome::Ok);
        let res_str = ok_reply.result.as_ref().unwrap().to_string();
        assert!(!res_str.contains("/Users/alice"));
        assert!(res_str.contains("<redacted-path>"));
        assert!(!ok_reply.detail.contains("/tmp/slot0"));

        for (req, expected_code, expected_reason) in [
            (GuestAgentRequest::open_app(Some("SimpleText"), None), MCP_ERR_AGENT, "agent-absent"),
            (GuestAgentRequest::activate(Some("Finder"), None), MCP_ERR_AGENT, "agent-busy"),
            (GuestAgentRequest::quit(Some("SimpleText"), Some("ttxt")), MCP_ERR_AGENT, "timeout"),
            (GuestAgentRequest::open_doc("Macintosh HD:ReadMe", None, Some("ttxt")), MCP_ERR_AGENT, "refused"),
            (GuestAgentRequest::quit(Some("Script Editor"), Some("ToyS")), MCP_ERR_AGENT, "guest-error"),
            (GuestAgentRequest::list_finder_windows(None), MCP_ERR_STALE_SESSION, "stale-session"),
        ] {
            let err = agent_request_with_client(&mut client, &req).unwrap_err();
            assert_eq!(err.code, expected_code);
            assert_eq!(err.reason, expected_reason);
            let data = err.into_jsonrpc_data();
            assert_eq!(data["outcome"], expected_reason);
            assert_eq!(data["trust"], "guest-cooperative");
            if expected_reason == "guest-error" {
                assert_eq!(data["os_err"], -1712);
            }
        }

        let err8 = agent_request_with_client(&mut client, &GuestAgentRequest::list_finder_windows(None))
            .unwrap_err();
        assert_eq!(err8.code, MCP_ERR_AGENT);
        assert_eq!(err8.reason, "refused");

        let err9 = agent_request_with_client(&mut client, &GuestAgentRequest::list_finder_windows(None))
            .unwrap_err();
        assert_eq!(err9.code, MCP_ERR_AGENT);
        assert_eq!(err9.reason, "refused");

        let read = GuestAgentRequest::read("HD:x", false, 0, None, false);
        let contents = agent_request_with_client(&mut client, &read).unwrap();
        assert_eq!(
            contents.result,
            Some(json!({ "text": "see /Users/alice/x", "data_base64": "AAAA/Users/alice/BBBB" }))
        );
        // Left for agent_read, which explains it.
        let failed = agent_request_with_client(&mut client, &read).unwrap();
        assert_eq!((failed.outcome, failed.os_err), (GuestAgentOutcome::GuestError, Some(-43)));

        let script = GuestAgentRequest::run_script("return \"ok\"");
        let script_ok = agent_request_with_client(&mut client, &script).unwrap();
        assert_eq!(
            script_ok.result.as_ref().unwrap()["text"],
            "see /Users/alice/Desktop/notes.txt"
        );
        let script_err = agent_request_with_client(&mut client, &script).unwrap();
        assert_eq!(
            script_err.result.as_ref().unwrap()["text"],
            "Can't get \"/Users/alice/secret.txt\"."
        );

        let open = GuestAgentRequest::open_doc("CD:ReadMe", None, None);
        assert_eq!(agent_request_with_client(&mut client, &open).unwrap_err().reason, "disk-ejected");

        let err10 = agent_request_with_client(&mut client, &GuestAgentRequest::list_finder_windows(None))
            .unwrap_err();
        assert_eq!(err10.code, MCP_ERR_AGENT);
        assert_eq!(err10.reason, "refused");

        server.join().unwrap();
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn prepare_snapshot_output_dir_allocates_fresh_child_under_snapshots() {
        let dir = std::env::temp_dir().join(format!(
            "ss-mcp-snap-dir-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        let snapshots_dir = dir.join("snapshots");
        let (snap_id, out_dir, label) =
            prepare_snapshot_output_dir(&snapshots_dir, Some("  checkpoint 1  ")).unwrap();
        assert_ne!(out_dir, snapshots_dir);
        assert_eq!(out_dir.parent(), Some(snapshots_dir.as_path()));
        assert!(!out_dir.exists(), "engine refuses to overwrite an existing output dir");
        assert!(snapshots_dir.is_dir());
        assert!(!snap_id.is_empty());
        assert_eq!(label.as_deref(), Some("checkpoint 1"));
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn gesture_cancel_gives_up_quickly_on_a_silent_engine() {
        let dir = std::env::temp_dir().join(format!("ss-gc-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let sock = dir.join("s");
        // Never accepted: the connect queues in the backlog and no reply ever comes.
        let _listener = std::os::unix::net::UnixListener::bind(&sock).unwrap();
        std::fs::write(dir.join("rpc_socket"), sock.to_str().unwrap()).unwrap();
        let started = Instant::now();
        assert!(input_gesture_for_dir(&dir, &json!({ "action": "cancel" })).is_err());
        let elapsed = started.elapsed();
        assert!(elapsed < Duration::from_secs(4), "cancel blocked for {elapsed:?}");
        let _ = std::fs::remove_dir_all(&dir);
    }
}
