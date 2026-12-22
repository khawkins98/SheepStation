//! Engine RPC + SHM console-frame adapters shared by app and headless MCP backends (#161 D2).

use crate::console_frame::{self, capture_frame_to_png, Channel, Snapshot};
use crate::mcp::gestures::SessionSnapshot;
use crate::mcp::tools::{
    CapturedFrame, MacStatusInfo, ToolError, MCP_ERR_AGENT, MCP_ERR_STALE_SESSION,
};
use crate::rpc_client::{self, RpcClient, RpcReadError, UiSnapshotOptions};
use serde_json::{json, Value};
use std::collections::HashMap;
use std::path::Path;
use std::sync::Mutex;
use std::thread;
use std::time::{Duration, Instant};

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
    let canvas_w = frame.display_width.filter(|&w| w > 0).unwrap_or(frame.width).max(1);
    let canvas_h = frame.display_height.filter(|&h| h > 0).unwrap_or(frame.height).max(1);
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
    let reply = rpc.ui_snapshot(opts).map_err(map_rpc_read_err)?;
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

pub fn input_cursor_point_for_dir(vm_dir: &Path) -> Result<(i32, i32), ToolError> {
    let mut rpc = connect_vm_rpc(vm_dir)?;
    rpc.input_cursor_point().map_err(map_rpc_read_err)
}

pub fn set_vm_sleep_for_dir(vm_dir: &Path, paused: bool) -> Result<bool, ToolError> {
    let mut rpc = connect_vm_rpc(vm_dir)?;
    let reason = if paused { Some("mcp-pause") } else { None };
    rpc.set_vm_sleep(paused, reason).map_err(ToolError::internal)
}

pub fn save_snapshot_for_dir(vm_dir: &Path, _label: Option<&str>) -> Result<Value, ToolError> {
    let snapshots_dir = vm_dir.join("snapshots");
    std::fs::create_dir_all(&snapshots_dir)
        .map_err(|e| ToolError::internal(format!("Cannot prepare snapshot store: {e}")))?;
    let mut rpc = connect_vm_rpc(vm_dir)?;
    let out_str = snapshots_dir
        .to_str()
        .ok_or_else(|| ToolError::internal("Snapshot path is not valid UTF-8"))?;
    let reply = rpc.save_snapshot(out_str, 0).map_err(ToolError::internal)?;
    serde_json::to_value(&reply).map_err(|e| ToolError::internal(e.to_string()))
}

pub fn agent_request_for_dir(vm_dir: &Path, verb: &str, params: &Value) -> Result<Value, ToolError> {
    let mut rpc = connect_vm_rpc(vm_dir)?;
    let payload = json!({
        "verb": verb,
        "params": params,
    });
    let encoded = serde_json::to_string(&payload).map_err(|e| ToolError::internal(e.to_string()))?;
    match rpc.invoke_string(rpc_client::METHOD_GUEST_AGENT_REQUEST, &encoded) {
        Ok(raw) => {
            if raw.trim().is_empty() {
                return Ok(json!({ "ok": true }));
            }
            let parsed: Value = serde_json::from_str(&raw).unwrap_or_else(|_| json!({ "raw": raw }));
            if parsed.get("outcome").and_then(|v| v.as_str()) == Some("refused") {
                let reason = parsed
                    .get("reason")
                    .and_then(|v| v.as_str())
                    .unwrap_or("agent-refused");
                return Err(ToolError::new(
                    MCP_ERR_AGENT,
                    reason,
                    parsed
                        .get("message")
                        .and_then(|v| v.as_str())
                        .unwrap_or("Guest Agent refused the request"),
                ));
            }
            Ok(parsed)
        }
        Err(msg) => {
            let reason = if msg.contains("agent-unarmed") {
                "agent-unarmed"
            } else {
                "agent-unavailable"
            };
            Err(ToolError::new(MCP_ERR_AGENT, reason, msg))
        }
    }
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
pub fn dev_mem_search_for_dir(
    vm_dir: &Path,
    value: u32,
    start: u32,
    end: u32,
) -> Result<Value, ToolError> {
    use std::io::{Read, Write};
    use std::os::unix::net::UnixStream;
    let sock_path = vm_dir.join("rpc.sock");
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
    let sock_path = vm_dir.join("rpc.sock");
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
}
