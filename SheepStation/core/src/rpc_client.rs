// C2.0 RPC client — connects to SheepShaver's UDS server for sub-16ms IPC.
// Wire protocol matches rpc_unix.cpp: network-byte-order int32 framing.

use std::io::{Read, Write};
use std::os::unix::net::UnixStream;
use std::path::Path;
use std::sync::atomic::{AtomicI32, Ordering};
use std::time::Duration;

// BEGIN GENERATED RPC SCHEMA (tools/rpc_schema_gen.py)
#[allow(dead_code)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum RpcCapabilityTier {
    HostObservedReadonly,
    HostInitiatedGuestQuery,
    GuestCooperative,
    HostControl,
    DevOnly,
}

#[allow(dead_code)]
pub const RPC_MESSAGE_START: i32 = -3000;
#[allow(dead_code)]
pub const RPC_MESSAGE_END: i32 = -3001;
#[allow(dead_code)]
pub const RPC_MESSAGE_ACK: i32 = -3002;
#[allow(dead_code)]
pub const RPC_MESSAGE_REPLY: i32 = -3003;
#[allow(dead_code)]
pub const RPC_MESSAGE_FAILURE: i32 = -3004;
#[allow(dead_code)]
pub const RPC_TYPE_INVALID: i32 = 0;
#[allow(dead_code)]
pub const RPC_TYPE_CHAR: i32 = -2000;
#[allow(dead_code)]
pub const RPC_TYPE_BOOLEAN: i32 = -2001;
#[allow(dead_code)]
pub const RPC_TYPE_INT32: i32 = -2002;
#[allow(dead_code)]
pub const RPC_TYPE_UINT32: i32 = -2003;
#[allow(dead_code)]
pub const RPC_TYPE_STRING: i32 = -2004;
#[allow(dead_code)]
pub const RPC_TYPE_ARRAY: i32 = -2005;
#[allow(dead_code)]
pub const RPC_ERROR_NO_ERROR: i32 = 0;
#[allow(dead_code)]
pub const RPC_ERROR_GENERIC: i32 = -1000;
#[allow(dead_code)]
pub const RPC_ERROR_ERRNO_SET: i32 = -1001;
#[allow(dead_code)]
pub const RPC_ERROR_NO_MEMORY: i32 = -1002;
#[allow(dead_code)]
pub const RPC_ERROR_CONNECTION_NULL: i32 = -1003;
#[allow(dead_code)]
pub const RPC_ERROR_CONNECTION_TYPE_MISMATCH: i32 = -1004;
#[allow(dead_code)]
pub const RPC_ERROR_MESSAGE_TRUNCATED: i32 = -1005;
#[allow(dead_code)]
pub const RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH: i32 = -1006;
#[allow(dead_code)]
pub const RPC_ERROR_MESSAGE_ARGUMENT_UNKNOWN: i32 = -1007;
pub(crate) const MAX_RPC_STRING_BYTES: usize = 67108864;
pub(crate) const MAX_RPC_ARRAY_BYTES: usize = 16777216;

// Method IDs matching shared/Unix/rpc.h (47 retired)
/// [host_control] legacy emulator -> GUI error alert
#[allow(dead_code)]
pub const METHOD_ERROR_ALERT: i32 = 1;
/// [host_control] legacy emulator -> GUI warning alert
#[allow(dead_code)]
pub const METHOD_WARNING_ALERT: i32 = 2;
/// [host_control] legacy emulator -> GUI exit
#[allow(dead_code)]
pub const METHOD_EXIT: i32 = 3;
/// [dev_only] (string key, string value) -> ACK
#[allow(dead_code)]
pub const METHOD_SET_PREF: i32 = 10;
/// [host_control] (int32 on_off) -> ACK — immediate toggle
#[allow(dead_code)]
pub const METHOD_INPUT_LOCKOUT: i32 = 11;
/// [host_control] (int32 value) -> ACK — immediate change
#[allow(dead_code)]
pub const METHOD_FRAMESKIP: i32 = 12;
/// [host_control] (int32 on_off) -> ACK — immediate toggle
#[allow(dead_code)]
pub const METHOD_MOUSE_GRAB: i32 = 13;
/// [host_observed_readonly] () -> reply with stats string
#[allow(dead_code)]
pub const METHOD_GET_STATS: i32 = 14;
/// [dev_only] (uint32 addr, uint32 len) -> reply with bytes
#[allow(dead_code)]
pub const METHOD_READ_MEMORY: i32 = 15;
/// [dev_only] () -> register state JSON (dev-only)
#[allow(dead_code)]
pub const METHOD_DUMP_REGISTERS: i32 = 16;
/// [host_observed_readonly] ([optional string nonce or JSON options]) -> reply with guest UI state JSON
#[allow(dead_code)]
pub const METHOD_UI_SNAPSHOT: i32 = 17;
/// [dev_only] () -> reply with B1 profiler hot blocks JSON
#[allow(dead_code)]
pub const METHOD_GET_PROFILE: i32 = 18;
/// [dev_only] () -> reply with B1 fallback trace JSON
#[allow(dead_code)]
pub const METHOD_GET_FALLBACKS: i32 = 19;
/// [dev_only] () -> reply with P3 per-block timing JSON
#[allow(dead_code)]
pub const METHOD_GET_TIMING: i32 = 20;
/// [dev_only] () -> reply with instruction mix JSON
#[allow(dead_code)]
pub const METHOD_GET_OPCODE_MIX: i32 = 21;
/// [dev_only] () -> reply with region heat map JSON
#[allow(dead_code)]
pub const METHOD_GET_HEATMAP: i32 = 22;
/// [dev_only] (uint32 value, uint32 start, uint32 end) -> reply with JSON {matches,count,truncated}
#[allow(dead_code)]
pub const METHOD_MEM_SEARCH: i32 = 23;
/// [dev_only] (uint32 addr, uint32 count) -> reply with JSON {addr,hex}
#[allow(dead_code)]
pub const METHOD_MEM_READ_JSON: i32 = 24;
/// [dev_only] (int32 START=1|STOP=2) -> ACK when queued
#[allow(dead_code)]
pub const METHOD_PROFILE_PHASE: i32 = 25;
/// [dev_only] () -> frozen chain-entry profile JSON
#[allow(dead_code)]
pub const METHOD_GET_PHASE_PROFILE: i32 = 26;
/// [host_control] (string read-only image path) -> status string
#[allow(dead_code)]
pub const METHOD_OPTICAL_INSERT: i32 = 27;
/// [host_control] () -> status string
#[allow(dead_code)]
pub const METHOD_OPTICAL_EJECT: i32 = 28;
/// [host_control] (int32 visible) -> ACK — native SDL fallback
#[allow(dead_code)]
pub const METHOD_WINDOW_VISIBLE: i32 = 29;
/// [host_control] (int32 width, int32 height) -> ACK — settled host viewport
#[allow(dead_code)]
pub const METHOD_DISPLAY_SIZE: i32 = 30;
/// [dev_only] (int32 ARM=1|FREEZE=2) -> ACK when queued
#[allow(dead_code)]
pub const METHOD_SFX_CAPSULE_CONTROL: i32 = 31;
/// [dev_only] () -> frozen Deus Ex SFX postmortem JSON
#[allow(dead_code)]
pub const METHOD_GET_SFX_CAPSULE: i32 = 32;
/// [host_control] (string path, int32 read_only, int32 request_id) -> status JSON
#[allow(dead_code)]
pub const METHOD_VOLUME_ATTACH: i32 = 33;
/// [host_control] (string path, int32 request_id) -> status JSON
#[allow(dead_code)]
pub const METHOD_VOLUME_DETACH: i32 = 34;
/// [host_control] (string path, int32 request_id) -> unmount, deny guest I/O
#[allow(dead_code)]
pub const METHOD_VOLUME_WINDOW_OPEN: i32 = 35;
/// [host_control] (string path, int32 request_id) -> re-present
#[allow(dead_code)]
pub const METHOD_VOLUME_WINDOW_CLOSE: i32 = 36;
/// [host_observed_readonly] () -> JSON {driver_open,refnum,volumes:[...]}
#[allow(dead_code)]
pub const METHOD_VOLUME_LIST: i32 = 37;
/// [host_control] (int32 dx, int32 dy) -> ACK
#[allow(dead_code)]
pub const METHOD_MOUSE_MOTION_REL: i32 = 38;
/// [host_control] (int32 on_off) -> ACK
#[allow(dead_code)]
pub const METHOD_MOUSE_REL_MODE: i32 = 39;
/// [dev_only] (int32 phase) -> ACK
#[allow(dead_code)]
pub const METHOD_INPUT_TRACE_PHASE: i32 = 40;
/// [host_observed_readonly] () -> "x,y" string
#[allow(dead_code)]
pub const METHOD_INPUT_CURSOR_POINT: i32 = 41;
/// [dev_only] (int32 on_off) -> ACK
#[allow(dead_code)]
pub const METHOD_AUDIO_MUTE: i32 = 42;
/// [dev_only] (uint32 pc, uint32 nonce) -> JSON status
#[allow(dead_code)]
pub const METHOD_RUNTIME_PC_PROBE: i32 = 43;
/// [dev_only] () -> snapshot or explicit non-measurement JSON
#[allow(dead_code)]
pub const METHOD_CPU_STATE_SNAPSHOT: i32 = 44;
/// [host_control] (action, ticket, width, height) -> host preview/confirmation/status JSON
#[allow(dead_code)]
pub const METHOD_DISPLAY_RESIZE: i32 = 45;
/// [host_observed_readonly] (session, socket path) -> status; frame and FD use separate socket
#[allow(dead_code)]
pub const METHOD_CONSOLE_FRAME: i32 = 46;
/// [host_observed_readonly] () -> ACK, then streams ConsoleEvent JSON replies
#[allow(dead_code)]
pub const METHOD_SUBSCRIBE_EVENTS: i32 = 48;
/// [host_control] (string title) -> ACK
#[allow(dead_code)]
pub const METHOD_SET_WINDOW_TITLE: i32 = 49;
/// [host_control] (int32 quiet) -> ACK
#[allow(dead_code)]
pub const METHOD_HOST_AUDIO_QUIET: i32 = 50;
/// [host_observed_readonly] () -> JSON {x,y,width,height,position_valid,fullscreen}
#[allow(dead_code)]
pub const METHOD_GET_WINDOW_FRAME: i32 = 51;
/// [host_control] (int32 x, int32 y, int32 w, int32 h, int32 set_pos) -> ACK
#[allow(dead_code)]
pub const METHOD_SET_WINDOW_FRAME: i32 = 52;
/// [host_control] (int32 want: 1=enter, 0=exit, -1=toggle) -> ACK
#[allow(dead_code)]
pub const METHOD_SET_FULLSCREEN: i32 = 53;
/// [host_control] (string json) -> ACK
#[allow(dead_code)]
pub const METHOD_SYNC_CHROME: i32 = 54;
/// [host_control] (string activation_token) -> ACK
#[allow(dead_code)]
pub const METHOD_RAISE_WINDOW: i32 = 55;
/// [host_control] (int32 x, int32 y) -> ACK
#[allow(dead_code)]
pub const METHOD_INPUT_POINTER: i32 = 56;
/// [host_control] (int32 button [0=left,1=right,2=middle], int32 down [0|1]) -> ACK
#[allow(dead_code)]
pub const METHOD_INPUT_BUTTON: i32 = 57;
/// [host_control] (int32 mac_keycode [0..0x7f], int32 down [0|1]) -> ACK
#[allow(dead_code)]
pub const METHOD_INPUT_KEY: i32 = 58;
/// [dev_only] (string arm:<nonce>:<leaf>|status:<nonce>|stop:<nonce>) -> JSON + ACK
#[allow(dead_code)]
pub const METHOD_EXTFS_SAVE_TRACE: i32 = 59;
/// [host_control] (int32 sleeping, string reason) -> JSON {"ok":bool,"sleeping":bool}
#[allow(dead_code)]
pub const METHOD_SET_VM_SLEEP: i32 = 60;
/// [host_observed_readonly] () -> JSON {"sleeping":bool}
#[allow(dead_code)]
pub const METHOD_GET_VM_SLEEP: i32 = 61;
/// [host_control] (int32 word0_flags, int32 word1_details, int32 word2_extra) -> ACK
#[allow(dead_code)]
pub const METHOD_SYNC_GUEST_STATUS: i32 = 62;
/// [host_control] (int32 target_pid) -> ACK
#[allow(dead_code)]
pub const METHOD_YIELD_ACTIVATION: i32 = 63;
/// [host_control] (string vm_name_utf8) -> ACK
#[allow(dead_code)]
pub const METHOD_SYNC_GUEST_NAME: i32 = 64;
/// [host_control] (string output_dir, int32 clock_policy_mode) -> JSON {"ok":bool,...}
#[allow(dead_code)]
pub const METHOD_SAVE_SNAPSHOT: i32 = 65;
/// [host_observed_readonly] () -> JSON {"restoring":bool,"restore_completed":bool}
#[allow(dead_code)]
pub const METHOD_GET_SNAPSHOT_STATUS: i32 = 66;
/// [host_control] (int32 want: 1=enter, 0=exit, -1=toggle) -> JSON {"ok":bool,"seamless":bool}
#[allow(dead_code)]
pub const METHOD_SET_SEAMLESS: i32 = 67;
/// [host_observed_readonly] () -> JSON {"seamless":bool}
#[allow(dead_code)]
pub const METHOD_GET_SEAMLESS: i32 = 68;
/// [host_control] (int32 mic_enabled, string mic_device, int32 cam_enabled, string cam_device) -> JSON
#[allow(dead_code)]
pub const METHOD_SET_MEDIA_CAPTURE: i32 = 69;
/// [host_observed_readonly] () -> JSON {"mic_enabled":bool,"mic_active":bool,"mic_device":str,"camera_enabled":bool,"camera_active":bool,"camera_device":str,"restart_required":bool}
#[allow(dead_code)]
pub const METHOD_GET_MEDIA_CAPTURE: i32 = 70;
/// [host_observed_readonly] () -> JSON {"mounted":bool,"virtual_root":bool,"primary":str,"roots":[...]}
#[allow(dead_code)]
pub const METHOD_EXTFS_LIST_ROOTS: i32 = 71;
/// [host_control] (string path, string label, int32 read_only) -> JSON {"ok":bool,...}
#[allow(dead_code)]
pub const METHOD_EXTFS_ADD_ROOT: i32 = 72;
/// [host_control] (string path) -> JSON {"ok":bool,...}
#[allow(dead_code)]
pub const METHOD_EXTFS_REMOVE_ROOT: i32 = 73;
/// [host_control] (int32 percent [1..100]) -> ACK
#[allow(dead_code)]
pub const METHOD_SET_CPU_SPEED: i32 = 74;
/// [guest_cooperative] Reserved for #159 C2 guest agent verbs (cooperative; never a gate verdict)
#[allow(dead_code)]
pub const METHOD_GUEST_AGENT_REQUEST: i32 = 75;
/// [host_control] (string plan_json) -> result JSON; bounded guest-timed native pointer gesture (#228)
#[allow(dead_code)]
pub const METHOD_INPUT_GESTURE: i32 = 76;

#[allow(dead_code)]
pub const fn method_capability_tier(method: i32) -> Option<RpcCapabilityTier> {
    match method {
        METHOD_ERROR_ALERT => Some(RpcCapabilityTier::HostControl),
        METHOD_WARNING_ALERT => Some(RpcCapabilityTier::HostControl),
        METHOD_EXIT => Some(RpcCapabilityTier::HostControl),
        METHOD_SET_PREF => Some(RpcCapabilityTier::DevOnly),
        METHOD_INPUT_LOCKOUT => Some(RpcCapabilityTier::HostControl),
        METHOD_FRAMESKIP => Some(RpcCapabilityTier::HostControl),
        METHOD_MOUSE_GRAB => Some(RpcCapabilityTier::HostControl),
        METHOD_GET_STATS => Some(RpcCapabilityTier::HostObservedReadonly),
        METHOD_READ_MEMORY => Some(RpcCapabilityTier::DevOnly),
        METHOD_DUMP_REGISTERS => Some(RpcCapabilityTier::DevOnly),
        METHOD_UI_SNAPSHOT => Some(RpcCapabilityTier::HostObservedReadonly),
        METHOD_GET_PROFILE => Some(RpcCapabilityTier::DevOnly),
        METHOD_GET_FALLBACKS => Some(RpcCapabilityTier::DevOnly),
        METHOD_GET_TIMING => Some(RpcCapabilityTier::DevOnly),
        METHOD_GET_OPCODE_MIX => Some(RpcCapabilityTier::DevOnly),
        METHOD_GET_HEATMAP => Some(RpcCapabilityTier::DevOnly),
        METHOD_MEM_SEARCH => Some(RpcCapabilityTier::DevOnly),
        METHOD_MEM_READ_JSON => Some(RpcCapabilityTier::DevOnly),
        METHOD_PROFILE_PHASE => Some(RpcCapabilityTier::DevOnly),
        METHOD_GET_PHASE_PROFILE => Some(RpcCapabilityTier::DevOnly),
        METHOD_OPTICAL_INSERT => Some(RpcCapabilityTier::HostControl),
        METHOD_OPTICAL_EJECT => Some(RpcCapabilityTier::HostControl),
        METHOD_WINDOW_VISIBLE => Some(RpcCapabilityTier::HostControl),
        METHOD_DISPLAY_SIZE => Some(RpcCapabilityTier::HostControl),
        METHOD_SFX_CAPSULE_CONTROL => Some(RpcCapabilityTier::DevOnly),
        METHOD_GET_SFX_CAPSULE => Some(RpcCapabilityTier::DevOnly),
        METHOD_VOLUME_ATTACH => Some(RpcCapabilityTier::HostControl),
        METHOD_VOLUME_DETACH => Some(RpcCapabilityTier::HostControl),
        METHOD_VOLUME_WINDOW_OPEN => Some(RpcCapabilityTier::HostControl),
        METHOD_VOLUME_WINDOW_CLOSE => Some(RpcCapabilityTier::HostControl),
        METHOD_VOLUME_LIST => Some(RpcCapabilityTier::HostObservedReadonly),
        METHOD_MOUSE_MOTION_REL => Some(RpcCapabilityTier::HostControl),
        METHOD_MOUSE_REL_MODE => Some(RpcCapabilityTier::HostControl),
        METHOD_INPUT_TRACE_PHASE => Some(RpcCapabilityTier::DevOnly),
        METHOD_INPUT_CURSOR_POINT => Some(RpcCapabilityTier::HostObservedReadonly),
        METHOD_AUDIO_MUTE => Some(RpcCapabilityTier::DevOnly),
        METHOD_RUNTIME_PC_PROBE => Some(RpcCapabilityTier::DevOnly),
        METHOD_CPU_STATE_SNAPSHOT => Some(RpcCapabilityTier::DevOnly),
        METHOD_DISPLAY_RESIZE => Some(RpcCapabilityTier::HostControl),
        METHOD_CONSOLE_FRAME => Some(RpcCapabilityTier::HostObservedReadonly),
        METHOD_SUBSCRIBE_EVENTS => Some(RpcCapabilityTier::HostObservedReadonly),
        METHOD_SET_WINDOW_TITLE => Some(RpcCapabilityTier::HostControl),
        METHOD_HOST_AUDIO_QUIET => Some(RpcCapabilityTier::HostControl),
        METHOD_GET_WINDOW_FRAME => Some(RpcCapabilityTier::HostObservedReadonly),
        METHOD_SET_WINDOW_FRAME => Some(RpcCapabilityTier::HostControl),
        METHOD_SET_FULLSCREEN => Some(RpcCapabilityTier::HostControl),
        METHOD_SYNC_CHROME => Some(RpcCapabilityTier::HostControl),
        METHOD_RAISE_WINDOW => Some(RpcCapabilityTier::HostControl),
        METHOD_INPUT_POINTER => Some(RpcCapabilityTier::HostControl),
        METHOD_INPUT_BUTTON => Some(RpcCapabilityTier::HostControl),
        METHOD_INPUT_KEY => Some(RpcCapabilityTier::HostControl),
        METHOD_EXTFS_SAVE_TRACE => Some(RpcCapabilityTier::DevOnly),
        METHOD_SET_VM_SLEEP => Some(RpcCapabilityTier::HostControl),
        METHOD_GET_VM_SLEEP => Some(RpcCapabilityTier::HostObservedReadonly),
        METHOD_SYNC_GUEST_STATUS => Some(RpcCapabilityTier::HostControl),
        METHOD_YIELD_ACTIVATION => Some(RpcCapabilityTier::HostControl),
        METHOD_SYNC_GUEST_NAME => Some(RpcCapabilityTier::HostControl),
        METHOD_SAVE_SNAPSHOT => Some(RpcCapabilityTier::HostControl),
        METHOD_GET_SNAPSHOT_STATUS => Some(RpcCapabilityTier::HostObservedReadonly),
        METHOD_SET_SEAMLESS => Some(RpcCapabilityTier::HostControl),
        METHOD_GET_SEAMLESS => Some(RpcCapabilityTier::HostObservedReadonly),
        METHOD_SET_MEDIA_CAPTURE => Some(RpcCapabilityTier::HostControl),
        METHOD_GET_MEDIA_CAPTURE => Some(RpcCapabilityTier::HostObservedReadonly),
        METHOD_EXTFS_LIST_ROOTS => Some(RpcCapabilityTier::HostObservedReadonly),
        METHOD_EXTFS_ADD_ROOT => Some(RpcCapabilityTier::HostControl),
        METHOD_EXTFS_REMOVE_ROOT => Some(RpcCapabilityTier::HostControl),
        METHOD_SET_CPU_SPEED => Some(RpcCapabilityTier::HostControl),
        METHOD_GUEST_AGENT_REQUEST => Some(RpcCapabilityTier::GuestCooperative),
        METHOD_INPUT_GESTURE => Some(RpcCapabilityTier::HostControl),
        _ => None,
    }
}
// END GENERATED RPC SCHEMA (tools/rpc_schema_gen.py)

const CONSOLE_RPC_BUDGET_MS: u64 = 150;
// Writable volumes (#1012). A volume's identity across all five verbs is its HOST
// PATH -- never its refnum, which is not stable across configurations (measured -96
// on one profile and -95 on another), and never its drive number, which the guest
// assigns. Every one of these replies is a single JSON object in the legacy
// RPC_TYPE_STRING frame, the same shape as OPTICAL_INSERT.

static NEXT_VOLUME_REQUEST_ID: AtomicI32 = AtomicI32::new(1);

pub struct RpcClient {
    stream: UnixStream,
}

#[derive(Debug, Clone, PartialEq, Eq)]
#[allow(dead_code)]
pub enum RpcReadError {
    Timeout(String),
    Unavailable { reason: String, raw: String },
    Refused(String),
    InvalidPayload(String),
    Protocol(String),
    Transport(String),
}

impl std::fmt::Display for RpcReadError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            RpcReadError::Timeout(msg) => write!(f, "RPC timeout: {msg}"),
            RpcReadError::Unavailable { reason, .. } => write!(f, "RPC unavailable: {reason}"),
            RpcReadError::Refused(msg) => write!(f, "RPC refused: {msg}"),
            RpcReadError::InvalidPayload(msg) => write!(f, "RPC invalid payload: {msg}"),
            RpcReadError::Protocol(msg) => write!(f, "RPC protocol error: {msg}"),
            RpcReadError::Transport(msg) => write!(f, "RPC transport error: {msg}"),
        }
    }
}

impl std::error::Error for RpcReadError {}

impl From<RpcReadError> for String {
    fn from(err: RpcReadError) -> Self {
        err.to_string()
    }
}

#[derive(Debug, Clone, Default, PartialEq, Eq)]
#[allow(dead_code)]
pub struct UiSnapshotOptions {
    pub nonce: Option<String>,
    pub ownership: Option<String>,
    pub processes: Option<String>,
    pub dialog_text: Option<String>,
    pub contract_phase: Option<String>,
    pub backends: Option<Vec<String>>,
    pub screenshot: Option<bool>,
}

#[derive(Debug, Clone, PartialEq, Eq)]
#[allow(dead_code)]
pub struct UiSnapshotReply {
    pub schema_version: Option<u64>,
    pub nonce: Option<String>,
    pub raw: serde_json::Value,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ConsoleFrameStatus {
    Pending,
    Ready,
    Unavailable,
}

#[derive(Debug, Clone, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
#[allow(dead_code)]
pub struct WindowFrame {
    pub x: i32,
    pub y: i32,
    pub width: i32,
    pub height: i32,
    pub position_valid: bool,
    pub fullscreen: bool,
    #[serde(default)]
    pub display_width: Option<i32>,
    #[serde(default)]
    pub display_height: Option<i32>,
}

#[derive(Debug, Clone, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
pub struct SaveSnapshotReply {
    pub path: String,
    pub snapshot_uuid: String,
    pub snapshot_digest: String,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
#[allow(dead_code)]
pub enum GuestAgentOutcome {
    #[serde(rename = "ok")]
    Ok,
    #[serde(rename = "agent-absent")]
    AgentAbsent,
    #[serde(rename = "agent-busy")]
    AgentBusy,
    #[serde(rename = "timeout")]
    Timeout,
    #[serde(rename = "refused")]
    Refused,
    #[serde(rename = "guest-error")]
    GuestError,
    #[serde(rename = "stale-session")]
    StaleSession,
    /// The request ended early, but this is still the same session of the Mac.
    #[serde(rename = "interrupted")]
    Interrupted,
    #[serde(rename = "cancelled")]
    Cancelled,
}

#[derive(Debug, Clone, PartialEq, Eq, serde::Serialize)]
#[allow(dead_code)]
pub struct GuestAgentRequest {
    pub verb: String,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub nonce: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub timeout_ms: Option<u32>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub args: Option<serde_json::Value>,
}

#[allow(dead_code)]
impl GuestAgentRequest {
    pub fn open_app(name: Option<&str>, creator: Option<&str>) -> Self {
        let mut args = serde_json::Map::new();
        args.insert("kind".to_string(), serde_json::Value::String("app".to_string()));
        if let Some(n) = name {
            args.insert("name".to_string(), serde_json::Value::String(n.to_string()));
        }
        if let Some(c) = creator {
            args.insert("creator".to_string(), serde_json::Value::String(c.to_string()));
        }
        Self {
            verb: "open".to_string(),
            nonce: None,
            timeout_ms: None,
            args: Some(serde_json::Value::Object(args)),
        }
    }

    pub fn open_doc(hfs_path: &str, app_name: Option<&str>, app_creator: Option<&str>) -> Self {
        let mut args = serde_json::Map::new();
        args.insert("kind".to_string(), serde_json::Value::String("doc".to_string()));
        args.insert(
            "hfs_path".to_string(),
            serde_json::Value::String(hfs_path.to_string()),
        );
        if let Some(n) = app_name {
            args.insert("app_name".to_string(), serde_json::Value::String(n.to_string()));
        }
        if let Some(c) = app_creator {
            args.insert(
                "app_creator".to_string(),
                serde_json::Value::String(c.to_string()),
            );
        }
        Self {
            verb: "open".to_string(),
            nonce: None,
            timeout_ms: None,
            args: Some(serde_json::Value::Object(args)),
        }
    }

    pub fn quit(name: Option<&str>, creator: Option<&str>) -> Self {
        Self::target_verb("quit", name, creator)
    }

    pub fn activate(name: Option<&str>, creator: Option<&str>) -> Self {
        Self::target_verb("activate", name, creator)
    }

    pub fn get_finder_selection(nonce: &str) -> Self {
        Self {
            verb: "get_finder_selection".to_string(),
            nonce: Some(nonce.to_string()),
            timeout_ms: None,
            args: None,
        }
    }

    /// Which verbs the Guest Agent says it supports. The engine answers from the agent's last
    /// poll, so nothing is sent into the guest and no rate limit applies.
    pub fn agent_info() -> Self {
        Self { verb: "agent_info".to_string(), nonce: None, timeout_ms: None, args: None }
    }

    /// List a folder or read part of a file. `limit` is bytes or folder entries. With `base64`,
    /// text comes as bytes too, with its own line breaks.
    pub fn read(path: &str, resource_fork: bool, offset: u32, limit: Option<u32>, base64: bool) -> Self {
        let mut args = serde_json::json!({
            "path": path,
            "fork": if resource_fork { "resource" } else { "data" },
            "offset": offset,
        });
        if let Some(limit) = limit {
            args["limit"] = limit.into();
        }
        if base64 {
            args["encoding"] = "base64".into();
        }
        Self { verb: "read".to_string(), nonce: None, timeout_ms: None, args: Some(args) }
    }

    /// Run an AppleScript inside the cooperative Guest Agent. Default timeout is 10 s (max 30 s).
    pub fn run_script(script: &str) -> Self {
        Self {
            verb: "run_script".to_string(),
            nonce: None,
            timeout_ms: Some(10_000),
            args: Some(serde_json::json!({ "script": script })),
        }
    }

    /// Stop the running request with this nonce. Send it on another connection: the first one is
    /// waiting for its reply. The engine answers at once, and the first request then ends within
    /// its stop grace.
    pub fn cancel(request_nonce: &str) -> Self {
        Self {
            verb: "cancel".to_string(),
            nonce: None,
            timeout_ms: None,
            args: Some(serde_json::json!({ "request": request_nonce })),
        }
    }

    /// Whether this asks the guest to do something new.
    pub fn reaches_guest(&self) -> bool {
        !matches!(self.verb.as_str(), "agent_info" | "cancel")
    }

    pub fn list_finder_windows(max_windows: Option<u8>) -> Self {
        let args = max_windows.map(|m| {
            let mut map = serde_json::Map::new();
            map.insert("max_windows".to_string(), serde_json::Value::from(m));
            serde_json::Value::Object(map)
        });
        Self {
            verb: "list_finder_windows".to_string(),
            nonce: None,
            timeout_ms: None,
            args,
        }
    }

    fn target_verb(verb: &str, name: Option<&str>, creator: Option<&str>) -> Self {
        let mut args = serde_json::Map::new();
        if let Some(n) = name {
            args.insert("name".to_string(), serde_json::Value::String(n.to_string()));
        }
        if let Some(c) = creator {
            args.insert("creator".to_string(), serde_json::Value::String(c.to_string()));
        }
        Self {
            verb: verb.to_string(),
            nonce: None,
            timeout_ms: None,
            args: Some(serde_json::Value::Object(args)),
        }
    }

    pub fn with_nonce(mut self, nonce: &str) -> Self {
        self.nonce = Some(nonce.to_string());
        self
    }

    pub fn with_timeout_ms(mut self, timeout_ms: u32) -> Self {
        self.timeout_ms = Some(timeout_ms);
        self
    }
}

#[derive(Debug, Clone, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
#[allow(dead_code)]
pub struct GuestAgentReply {
    pub ok: bool,
    pub trust: String,
    #[serde(default)]
    pub nonce: String,
    pub outcome: GuestAgentOutcome,
    #[serde(default)]
    pub os_err: Option<i16>,
    #[serde(default)]
    pub result: Option<serde_json::Value>,
    #[serde(default)]
    pub detail: String,
    /// The guest took the request, so it may have had an effect.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub started: Option<bool>,
    /// Nothing of the request is still running in the guest.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub stopped: Option<bool>,
}

/// Cooperative diagnostics scoped to a single mounted volume and sample.
#[derive(Debug, Clone, PartialEq, Eq, serde::Deserialize)]
#[serde(deny_unknown_fields)]
pub struct FinderSelectionItem {
    #[serde(rename = "vRefNum")]
    pub v_ref_num: i16,
    #[serde(rename = "parID")]
    pub parent_id: i32,
    pub name: String,
}

#[derive(Debug, PartialEq, Eq)]
pub enum CooperativeSelection {
    Complete(Vec<FinderSelectionItem>),
    Empty,
    Partial(Vec<FinderSelectionItem>),
    Unavailable,
    Error,
}

#[allow(dead_code)]
impl GuestAgentReply {
    /// Keep the envelope for outcome, detail and raw OS error. Never a gate witness.
    pub fn finder_selection(&self, nonce: &str) -> Result<CooperativeSelection, RpcReadError> {
        #[derive(serde::Deserialize)]
        #[serde(deny_unknown_fields)]
        struct Payload {
            selection: Vec<FinderSelectionItem>,
            count: u8,
            truncated: bool,
        }

        let invalid = || RpcReadError::InvalidPayload("invalid Finder selection".into());
        if !self.is_cooperative_only() || nonce.is_empty() || self.nonce != nonce
            || self.ok != (self.outcome == GuestAgentOutcome::Ok)
        {
            return Err(invalid());
        }
        if !self.ok {
            return Ok(if self.outcome == GuestAgentOutcome::GuestError {
                CooperativeSelection::Error
            } else {
                CooperativeSelection::Unavailable
            });
        }
        let data: Payload = serde_json::from_value(self.result.clone().ok_or_else(invalid)?)
            .map_err(|_| invalid())?;
        if self.os_err != Some(0) || data.count > 32 || data.count as usize != data.selection.len()
            || data.selection.iter().any(|item| !(1..=63).contains(&item.name.chars().count()))
            || 8 + data.selection.iter().map(|item| 7 + item.name.chars().count()).sum::<usize>() > 2048
        {
            return Err(invalid());
        }
        Ok(if data.truncated {
            CooperativeSelection::Partial(data.selection)
        } else if data.count == 0 {
            CooperativeSelection::Empty
        } else {
            CooperativeSelection::Complete(data.selection)
        })
    }


    pub fn is_cooperative_only(&self) -> bool {
        self.trust == "guest-cooperative"
    }
}

#[derive(Debug, Clone, serde::Deserialize)]
pub struct SnapshotStatusReply {
    pub restoring: bool,
    pub restore_completed: bool,
}

#[derive(Debug, Clone, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
pub struct ExtfsLiveRoot {
    pub cnid: u32,
    pub name: String,
    pub path: String,
    pub read_only: bool,
    #[serde(default)]
    pub open_handles: i32,
}

#[derive(Debug, Clone, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
pub struct ExtfsRootsStatus {
    pub mounted: bool,
    pub virtual_root: bool,
    #[serde(default)]
    pub primary: String,
    #[serde(default)]
    pub roots: Vec<ExtfsLiveRoot>,
}

#[derive(Debug, Clone, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
pub struct ExtfsAddRootReply {
    pub ok: bool,
    #[serde(default)]
    pub cnid: u32,
    #[serde(default)]
    pub name: String,
    #[serde(default)]
    pub path: String,
    #[serde(default)]
    pub read_only: bool,
    #[serde(default)]
    pub mounted: bool,
    #[serde(default)]
    pub error: String,
}

#[derive(Debug, Clone, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
pub struct ExtfsRemoveRootReply {
    pub ok: bool,
    #[serde(default)]
    pub cnid: u32,
    #[serde(default)]
    pub error: String,
}

#[derive(Debug, Clone, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
pub struct MediaCaptureStatus {
    pub mic_enabled: bool,
    pub mic_active: bool,
    pub mic_device: String,
    pub camera_enabled: bool,
    #[serde(default)]
    pub camera_active: bool,
    pub camera_device: String,
    #[serde(default)]
    pub restart_required: bool,
}

#[derive(Debug, serde::Deserialize)]
struct MediaCaptureRpcReply {
    pub ok: bool,
    pub mic_enabled: bool,
    pub mic_active: bool,
    pub mic_device: String,
    pub camera_enabled: bool,
    #[serde(default)]
    pub camera_active: bool,
    pub camera_device: String,
    #[serde(default)]
    pub restart_required: bool,
}

impl MediaCaptureRpcReply {
    fn into_status(self) -> MediaCaptureStatus {
        MediaCaptureStatus {
            mic_enabled: self.mic_enabled,
            mic_active: self.mic_active,
            mic_device: self.mic_device,
            camera_enabled: self.camera_enabled,
            camera_active: self.camera_active,
            camera_device: self.camera_device,
            restart_required: self.restart_required,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
#[serde(tag = "event", rename_all = "snake_case")]
#[allow(dead_code)]
pub enum ConsoleEvent {
    CloseRequested { seq: u64 },
    ResizeRequested { seq: u64, width: i32, height: i32 },
    FilesDropped { seq: u64, paths: Vec<String> },
    FocusChanged { seq: u64, focused: bool },
    MenuAction { seq: u64, action: String },
    SleepState { seq: u64, sleeping: bool },
    GuestSettingsAction {
        seq: u64,
        kind: String,
        target: String,
        #[serde(default)]
        value: Option<bool>,
        #[serde(default)]
        value_str: Option<String>,
    },
    HibernateRequested { seq: u64 },
    GuestReady {
        seq: u64,
        #[serde(default)]
        ticks: u32,
    },
    GuestToolsInstalled {
        seq: u64,
        #[serde(default)]
        disc: u32,
        #[serde(default)]
        cert: bool,
        #[serde(default)]
        tz: bool,
    },
    HangState {
        seq: u64,
        hanging: bool,
        #[serde(default)]
        reason: String,
    },
    UserInputObserved {
        seq: u64,
        #[serde(default)]
        kind: Option<String>,
    },
}

/// The engine's own 3.5 s limit (`ns_ui_snapshot_rpc`) plus time for the reply.
const UI_SNAPSHOT_IDLE_TIMEOUT: Duration = Duration::from_secs(5);

impl RpcClient {
    #[cfg(test)]
    pub fn connect_from_stream_for_test(stream: UnixStream) -> Self {
        stream.set_read_timeout(Some(Duration::from_secs(2))).ok();
        stream.set_write_timeout(Some(Duration::from_secs(2))).ok();
        RpcClient { stream }
    }

    /// The test harness owns the managed console. Reopening its connection
    /// in an acceptance subprocess would present a different peer PID.
    #[cfg(feature = "ui-test")]
    pub fn from_console_owner(stream: UnixStream) -> Result<Self, String> {
        stream.set_read_timeout(Some(Duration::from_secs(2))).map_err(|e| e.to_string())?;
        stream.set_write_timeout(Some(Duration::from_secs(2))).map_err(|e| e.to_string())?;
        Ok(Self { stream })
    }

    #[cfg(feature = "ui-test")]
    pub fn read_owner_reply(&mut self, method: i32) -> Result<String, String> {
        self.read_string_reply_typed(method).map_err(|e| e.to_string())
    }

    pub fn connect(socket_path: &str) -> Result<Self, String> {
        let path = Path::new(socket_path);
        let stream = UnixStream::connect(path).map_err(|e| format!("RPC connect failed: {}", e))?;
        stream.set_read_timeout(Some(Duration::from_secs(2))).ok();
        stream.set_write_timeout(Some(Duration::from_secs(2))).ok();
        Ok(RpcClient { stream })
    }

    pub fn set_read_timeout(&self, timeout: Option<Duration>) {
        let _ = self.stream.set_read_timeout(timeout);
    }

    pub fn connect_from_vm(vm_dir: &Path) -> Result<Self, String> {
        let socket_file = vm_dir.join("rpc_socket");
        let path = std::fs::read_to_string(&socket_file)
            .map_err(|e| format!("Cannot read rpc_socket: {}", e))?;
        Self::connect(path.trim())
    }

    pub fn peer_uid(&self) -> Result<u32, String> {
        #[cfg(target_os = "macos")]
        {
            use std::os::fd::AsRawFd;
            let mut uid: libc::uid_t = 0;
            let mut gid: libc::gid_t = 0;
            if unsafe { libc::getpeereid(self.stream.as_raw_fd(), &mut uid, &mut gid) } == 0 {
                return Ok(uid);
            }
            Err(format!("Cannot bind RPC server owner: {}", std::io::Error::last_os_error()))
        }
        #[cfg(target_os = "linux")]
        {
            use std::os::fd::AsRawFd;
            let mut cred: libc::ucred = unsafe { std::mem::zeroed() };
            let mut size = std::mem::size_of_val(&cred) as libc::socklen_t;
            let result = unsafe {
                libc::getsockopt(
                    self.stream.as_raw_fd(),
                    libc::SOL_SOCKET,
                    libc::SO_PEERCRED,
                    (&mut cred as *mut libc::ucred).cast(),
                    &mut size,
                )
            };
            if result == 0 && size as usize == std::mem::size_of_val(&cred) {
                return Ok(cred.uid);
            }
            Err(format!("Cannot bind RPC server owner: {}", std::io::Error::last_os_error()))
        }
        #[cfg(not(any(target_os = "macos", target_os = "linux")))]
        { Err("External live ROM binding requires a supported RPC peer owner API.".into()) }
    }

    /// Kernel identity of the connected server, not the discovery file's guess.
    pub fn peer_pid(&self) -> Result<u32, String> {
        #[cfg(target_os = "macos")]
        {
            use std::os::fd::AsRawFd;
            let mut pid: libc::pid_t = 0;
            let mut size = std::mem::size_of_val(&pid) as libc::socklen_t;
            let result = unsafe { libc::getsockopt(self.stream.as_raw_fd(), libc::SOL_LOCAL,
                libc::LOCAL_PEERPID, (&mut pid as *mut libc::pid_t).cast(), &mut size) };
            if result == 0 && size as usize == std::mem::size_of_val(&pid) && pid > 0 {
                return Ok(pid as u32);
            }
            Err(format!("Cannot bind RPC server PID: {}", std::io::Error::last_os_error()))
        }
        #[cfg(target_os = "linux")]
        {
            use std::os::fd::AsRawFd;
            let mut cred: libc::ucred = unsafe { std::mem::zeroed() };
            let mut size = std::mem::size_of_val(&cred) as libc::socklen_t;
            let result = unsafe {
                libc::getsockopt(
                    self.stream.as_raw_fd(),
                    libc::SOL_SOCKET,
                    libc::SO_PEERCRED,
                    (&mut cred as *mut libc::ucred).cast(),
                    &mut size,
                )
            };
            if result == 0 && size as usize == std::mem::size_of_val(&cred) && cred.pid > 0 {
                return Ok(cred.pid as u32);
            }
            Err(format!("Cannot bind RPC server PID: {}", std::io::Error::last_os_error()))
        }
        #[cfg(not(any(target_os = "macos", target_os = "linux")))]
        { Err("External live ROM binding requires a supported RPC peer identity API.".into()) }
    }

    /// Run one call with a longer read timeout, then restore the default.
    ///
    /// The volume verbs block up to 15 s waiting for the Process Manager idle seam, and
    /// the default 2 s read timeout would abandon the reply mid-frame. That matters more
    /// than it looks: this socket is the supervisor's single persistent connection, shared
    /// with the Console's live-stats channel, so a half-read reply desynchronises every
    /// later call on it rather than just failing this one.
    pub fn with_read_timeout<T>(
        &mut self,
        timeout: Duration,
        call: impl FnOnce(&mut Self) -> Result<T, String>,
    ) -> Result<T, String> {
        let previous = self.stream.read_timeout().ok().flatten();
        self.stream.set_read_timeout(Some(timeout)).ok();
        let result = call(self);
        self.stream
            .set_read_timeout(previous.or(Some(Duration::from_secs(2))))
            .ok();
        result
    }

    fn write_i32(&mut self, val: i32) -> Result<(), String> {
        self.stream
            .write_all(&val.to_be_bytes())
            .map_err(|e| format!("RPC write: {}", e))
    }

    fn read_i32(&mut self) -> Result<i32, String> {
        let mut buf = [0u8; 4];
        self.stream
            .read_exact(&mut buf)
            .map_err(|e| format!("RPC read: {}", e))?;
        Ok(i32::from_be_bytes(buf))
    }

    fn read_string(&mut self) -> Result<String, String> {
        let raw_len = self.read_i32()?;
        if raw_len < 0 || (raw_len as usize) > MAX_RPC_STRING_BYTES {
            return Err(format!("RPC string length out of bounds: {}", raw_len));
        }
        let len = raw_len as usize;
        if len == 0 {
            return Ok(String::new());
        }
        let mut buf = vec![0u8; len];
        self.stream
            .read_exact(&mut buf)
            .map_err(|e| format!("RPC read string: {}", e))?;
        Ok(String::from_utf8_lossy(&buf).to_string())
    }

    fn read_ack(&mut self) -> Result<(), String> {
        // Void handlers may either let rpc_dispatch send ACK directly or send
        // the legacy empty REPLY + END before that ACK. Accept both forms.
        let first = self.read_i32()?;
        let ack = if first == RPC_MESSAGE_REPLY {
            let end = self.read_i32()?;
            if end != RPC_MESSAGE_END {
                return Err(format!("Expected empty reply END, got {}", end));
            }
            self.read_i32()?
        } else {
            first
        };
        if ack != RPC_MESSAGE_ACK {
            return Err(format!("Expected ACK, got {}", ack));
        }
        Ok(())
    }

    /// Send a method with an int32 argument, wait for ACK
    pub fn invoke_int32(&mut self, method: i32, val: i32) -> Result<(), String> {
        self.write_i32(RPC_MESSAGE_START)?;
        self.write_i32(method)?;
        self.write_i32(RPC_TYPE_INT32)?;
        self.write_i32(val)?;
        self.write_i32(RPC_MESSAGE_END)?;
        self.read_ack()
    }

    /// Send a method with two int32 arguments, wait for ACK
    #[allow(dead_code)]
    pub fn invoke_int32_pair(&mut self, method: i32, first: i32, second: i32) -> Result<(), String> {
        self.write_i32(RPC_MESSAGE_START)?;
        self.write_i32(method)?;
        self.write_i32(RPC_TYPE_INT32)?;
        self.write_i32(first)?;
        self.write_i32(RPC_TYPE_INT32)?;
        self.write_i32(second)?;
        self.write_i32(RPC_MESSAGE_END)?;
        self.read_ack()
    }

    #[allow(dead_code)]
    pub fn input_pointer(&mut self, x: i32, y: i32) -> Result<(), String> {
        if !(0..=4096).contains(&x) || !(0..=4096).contains(&y) {
            return Err(format!("Invalid pointer coordinates: ({x}, {y})"));
        }
        self.invoke_int32_pair(METHOD_INPUT_POINTER, x, y)
    }

    #[allow(dead_code)]
    pub fn input_button(&mut self, button: i32, down: bool) -> Result<(), String> {
        if !(0..=2).contains(&button) {
            return Err(format!("Invalid mouse button: {button}"));
        }
        self.invoke_int32_pair(METHOD_INPUT_BUTTON, button, if down { 1 } else { 0 })
    }

    #[allow(dead_code)]
    pub fn input_key(&mut self, mac_keycode: i32, down: bool) -> Result<(), String> {
        if !(0..=0x7f).contains(&mac_keycode) {
            return Err(format!("Invalid Mac keycode: {mac_keycode}"));
        }
        self.invoke_int32_pair(METHOD_INPUT_KEY, mac_keycode, if down { 1 } else { 0 })
    }

    /// Execute or query a bounded guest-timed native pointer gesture (`RPC_METHOD_INPUT_GESTURE`, id=76).
    ///
    /// Tier: `host_control`. Invalid or oversized plans are rejected before pressing.
    #[allow(dead_code)]
    pub fn input_gesture(&mut self, plan_json: &str) -> Result<serde_json::Value, String> {
        if plan_json.trim().is_empty() {
            return Err("INPUT_GESTURE JSON must not be empty".to_string());
        }
        let plan = serde_json::from_str::<serde_json::Value>(plan_json).ok();
        // The engine answers a cancel at once, and callers send it from the user's Stop and
        // Pause, so it keeps the connection's short timeout instead of a gesture's.
        let is_cancel = plan
            .as_ref()
            .is_some_and(|v| v.get("action").and_then(|a| a.as_str()) == Some("cancel"));
        let wall_ms = plan
            .and_then(|v| v.get("wall_timeout_ms").and_then(|t| t.as_u64()))
            .unwrap_or(15_000)
            .clamp(100, 30_000);
        let needed_timeout = Duration::from_millis(wall_ms + 3000);
        let previous_timeout = self.stream.read_timeout().ok().flatten();
        let raised_timeout = !is_cancel
            && previous_timeout
                .is_some_and(|prev| prev >= Duration::from_millis(500) && prev < needed_timeout);
        if raised_timeout {
            let _ = self.stream.set_read_timeout(Some(needed_timeout));
        }
        let raw_result = self.invoke_optional_string_typed(METHOD_INPUT_GESTURE, Some(plan_json));
        if raised_timeout {
            let _ = self.stream.set_read_timeout(previous_timeout);
        }
        let raw_payload = raw_result.map_err(|e| e.to_string())?;
        let val: serde_json::Value = serde_json::from_str(&raw_payload)
            .map_err(|e| format!("INPUT_GESTURE invalid JSON reply: {e}"))?;
        if !val.is_object() {
            return Err("INPUT_GESTURE reply must be a JSON object".to_string());
        }
        Ok(val)
    }

    #[allow(dead_code)]
    pub fn sync_guest_status(&mut self, word0: u32, word1: u32, word2: u32) -> Result<(), String> {
        self.write_i32(RPC_MESSAGE_START)?;
        self.write_i32(METHOD_SYNC_GUEST_STATUS)?;
        for v in [word0 as i32, word1 as i32, word2 as i32] {
            self.write_i32(RPC_TYPE_INT32)?;
            self.write_i32(v)?;
        }
        self.write_i32(RPC_MESSAGE_END)?;
        self.stream
            .flush()
            .map_err(|e| format!("RPC flush failed: {}", e))?;
        let resp = self.read_i32()?;
        if resp == RPC_MESSAGE_ACK {
            Ok(())
        } else {
            Err(format!("RPC sync_guest_status failed with code {}", resp))
        }
    }

    #[allow(dead_code)]
    pub fn sync_guest_name(&mut self, name: &str) -> Result<(), String> {
        self.invoke_string_ack(METHOD_SYNC_GUEST_NAME, name)
    }

    #[allow(dead_code)]
    pub fn yield_activation(&mut self, target_pid: u32) -> Result<(), String> {
        self.invoke_int32(METHOD_YIELD_ACTIVATION, target_pid as i32)
    }

    /// Send a method with one string argument, wait for ACK
    #[allow(dead_code)]
    pub fn invoke_string_ack(&mut self, method: i32, value: &str) -> Result<(), String> {
        self.write_i32(RPC_MESSAGE_START)?;
        self.write_i32(method)?;
        self.write_i32(RPC_TYPE_STRING)?;
        self.write_i32(value.len() as i32)?;
        self.stream
            .write_all(value.as_bytes())
            .map_err(|e| format!("RPC write string: {}", e))?;
        self.write_i32(RPC_MESSAGE_END)?;
        self.read_ack()
    }

    #[allow(dead_code)]
    pub fn set_window_title(&mut self, title: &str) -> Result<(), String> {
        self.invoke_string_ack(METHOD_SET_WINDOW_TITLE, title)
    }

    #[allow(dead_code)]
    pub fn set_host_audio_quiet(&mut self, quiet: bool) -> Result<(), String> {
        self.invoke_int32(METHOD_HOST_AUDIO_QUIET, if quiet { 1 } else { 0 })
    }

    #[allow(dead_code)]
    pub fn set_vm_sleep(&mut self, sleeping: bool, reason: Option<&str>) -> Result<bool, String> {
        let reason = reason.unwrap_or("rpc");
        self.with_read_timeout(Duration::from_secs(7), |client| {
            client.write_i32(RPC_MESSAGE_START)?;
            client.write_i32(METHOD_SET_VM_SLEEP)?;
            client.write_i32(RPC_TYPE_INT32)?;
            client.write_i32(if sleeping { 1 } else { 0 })?;
            client.write_i32(RPC_TYPE_STRING)?;
            client.write_i32(reason.len() as i32)?;
            client
                .stream
                .write_all(reason.as_bytes())
                .map_err(|e| format!("RPC write string: {}", e))?;
            client.write_i32(RPC_MESSAGE_END)?;
            let raw = client.read_string_reply()?;
            let v: serde_json::Value = serde_json::from_str(&raw)
                .map_err(|e| format!("Invalid set_vm_sleep JSON: {}", e))?;
            let ok = v.get("ok").and_then(|x| x.as_bool()).unwrap_or(false);
            let actual = v.get("sleeping").and_then(|x| x.as_bool()).unwrap_or(false);
            if !ok {
                return Err(format!("Mac sleep transition failed (sleeping={actual})"));
            }
            Ok(actual)
        })
    }

    #[allow(dead_code)]
    pub fn get_vm_sleep(&mut self) -> Result<bool, String> {
        self.read_vm_sleep().map_err(String::from)
    }

    pub fn save_snapshot(
        &mut self,
        output_dir: &str,
        clock_policy_mode: i32,
    ) -> Result<SaveSnapshotReply, String> {
        // Snapshot save writes RAM, device state, CoW disk copies (or multi-GB byte-copy
        // fallback), and SHA-256 digests, so extend the read timeout well beyond 2 s.
        self.with_read_timeout(Duration::from_secs(300), |client| {
            client.write_i32(RPC_MESSAGE_START)?;
            client.write_i32(METHOD_SAVE_SNAPSHOT)?;
            client.write_i32(RPC_TYPE_STRING)?;
            client.write_i32(output_dir.len() as i32)?;
            client
                .stream
                .write_all(output_dir.as_bytes())
                .map_err(|e| format!("RPC write string: {}", e))?;
            client.write_i32(RPC_TYPE_INT32)?;
            client.write_i32(clock_policy_mode)?;
            client.write_i32(RPC_MESSAGE_END)?;

            let raw = client.read_string_reply()?;
            parse_save_snapshot_reply(&raw)
        })
    }

    pub fn get_snapshot_status(&mut self) -> Result<SnapshotStatusReply, String> {
        let raw = self.invoke_get_string(METHOD_GET_SNAPSHOT_STATUS)?;
        serde_json::from_str::<SnapshotStatusReply>(&raw)
            .map_err(|e| format!("Invalid snapshot status JSON: {}", e))
    }

    #[allow(dead_code)]
    pub fn get_window_frame(&mut self) -> Result<WindowFrame, String> {
        let raw = self.invoke_get_string(METHOD_GET_WINDOW_FRAME)?;
        serde_json::from_str::<WindowFrame>(&raw)
            .map_err(|e| format!("Invalid window frame JSON: {}", e))
    }

    #[allow(dead_code)]
    pub fn set_window_frame(
        &mut self,
        x: i32,
        y: i32,
        width: i32,
        height: i32,
        set_pos: bool,
    ) -> Result<(), String> {
        self.write_i32(RPC_MESSAGE_START)?;
        self.write_i32(METHOD_SET_WINDOW_FRAME)?;
        for value in [x, y, width, height, if set_pos { 1 } else { 0 }] {
            self.write_i32(RPC_TYPE_INT32)?;
            self.write_i32(value)?;
        }
        self.write_i32(RPC_MESSAGE_END)?;
        self.read_ack()
    }

    #[allow(dead_code)]
    pub fn set_fullscreen(&mut self, want: Option<bool>) -> Result<(), String> {
        let arg = match want {
            Some(true) => 1,
            Some(false) => 0,
            None => -1,
        };
        self.invoke_int32(METHOD_SET_FULLSCREEN, arg)
    }

    #[allow(dead_code)]
    pub fn set_seamless(&mut self, want: Option<bool>) -> Result<bool, String> {
        let arg = match want {
            Some(true) => 1,
            Some(false) => 0,
            None => -1,
        };
        self.write_i32(RPC_MESSAGE_START)?;
        self.write_i32(METHOD_SET_SEAMLESS)?;
        self.write_i32(RPC_TYPE_INT32)?;
        self.write_i32(arg)?;
        self.write_i32(RPC_MESSAGE_END)?;
        let raw = self.read_string_reply()?;
        let v: serde_json::Value = serde_json::from_str(&raw)
            .map_err(|e| format!("Invalid set_seamless JSON: {}", e))?;
        let ok = v.get("ok").and_then(|x| x.as_bool()).unwrap_or(false);
        let actual = v.get("seamless").and_then(|x| x.as_bool()).unwrap_or(false);
        if !ok {
            return Err(format!("Seamless mode transition failed (seamless={actual})"));
        }
        Ok(actual)
    }

    #[allow(dead_code)]
    pub fn get_seamless(&mut self) -> Result<bool, String> {
        self.write_i32(RPC_MESSAGE_START)?;
        self.write_i32(METHOD_GET_SEAMLESS)?;
        self.write_i32(RPC_MESSAGE_END)?;
        let raw = self.read_string_reply()?;
        let v: serde_json::Value = serde_json::from_str(&raw)
            .map_err(|e| format!("Invalid get_seamless JSON: {}", e))?;
        v.get("seamless")
            .and_then(|x| x.as_bool())
            .ok_or_else(|| format!("Invalid get_seamless payload (missing 'seamless' bool): {raw}"))
    }

    fn write_string_arg(&mut self, value: &str) -> Result<(), String> {
        self.write_i32(RPC_TYPE_STRING)?;
        self.write_i32(value.len() as i32)?;
        self.stream
            .write_all(value.as_bytes())
            .map_err(|e| format!("RPC write string: {}", e))
    }

    pub fn set_media_capture(
        &mut self,
        mic_enabled: bool,
        mic_device: &str,
        camera_enabled: bool,
        camera_device: &str,
    ) -> Result<MediaCaptureStatus, String> {
        self.write_i32(RPC_MESSAGE_START)?;
        self.write_i32(METHOD_SET_MEDIA_CAPTURE)?;
        self.write_i32(RPC_TYPE_INT32)?;
        self.write_i32(if mic_enabled { 1 } else { 0 })?;
        self.write_string_arg(mic_device)?;
        self.write_i32(RPC_TYPE_INT32)?;
        self.write_i32(if camera_enabled { 1 } else { 0 })?;
        self.write_string_arg(camera_device)?;
        self.write_i32(RPC_MESSAGE_END)?;
        let raw = self.read_string_reply()?;
        let parsed: MediaCaptureRpcReply = serde_json::from_str(&raw)
            .map_err(|e| format!("Invalid set_media_capture JSON: {}", e))?;
        if !parsed.ok {
            return Err(format!("Media capture update rejected: {raw}"));
        }
        Ok(parsed.into_status())
    }

    pub fn get_media_capture(&mut self) -> Result<MediaCaptureStatus, String> {
        self.write_i32(RPC_MESSAGE_START)?;
        self.write_i32(METHOD_GET_MEDIA_CAPTURE)?;
        self.write_i32(RPC_MESSAGE_END)?;
        let raw = self.read_string_reply()?;
        let parsed: MediaCaptureStatus = serde_json::from_str(&raw)
            .map_err(|e| format!("Invalid get_media_capture JSON: {}", e))?;
        Ok(parsed)
    }

    pub fn set_cpu_speed(&mut self, percent: i32) -> Result<(), String> {
        if !(1..=100).contains(&percent) {
            return Err("CPU speed limit must be between 1% and 100%.".to_string());
        }
        self.invoke_int32(METHOD_SET_CPU_SPEED, percent)
    }

    pub fn extfs_list_roots(&mut self) -> Result<ExtfsRootsStatus, String> {
        let raw = self.invoke_get_string(METHOD_EXTFS_LIST_ROOTS)?;
        serde_json::from_str::<ExtfsRootsStatus>(&raw)
            .map_err(|e| format!("Invalid extfs_list_roots JSON: {}", e))
    }

    pub fn extfs_add_root(
        &mut self,
        path: &str,
        label: &str,
        read_only: bool,
    ) -> Result<ExtfsAddRootReply, String> {
        self.write_i32(RPC_MESSAGE_START)?;
        self.write_i32(METHOD_EXTFS_ADD_ROOT)?;
        self.write_string_arg(path)?;
        self.write_string_arg(label)?;
        self.write_i32(RPC_TYPE_INT32)?;
        self.write_i32(if read_only { 1 } else { 0 })?;
        self.write_i32(RPC_MESSAGE_END)?;
        let raw = self.read_string_reply()?;
        let parsed: ExtfsAddRootReply = serde_json::from_str(&raw)
            .map_err(|e| format!("Invalid extfs_add_root JSON: {}", e))?;
        if !parsed.ok {
            return Err(if parsed.error.is_empty() {
                "Could not add live shared folder".to_string()
            } else {
                parsed.error
            });
        }
        Ok(parsed)
    }

    pub fn extfs_remove_root(&mut self, path: &str) -> Result<ExtfsRemoveRootReply, String> {
        let raw = self.invoke_string(METHOD_EXTFS_REMOVE_ROOT, path)?;
        let parsed: ExtfsRemoveRootReply = serde_json::from_str(&raw)
            .map_err(|e| format!("Invalid extfs_remove_root JSON: {}", e))?;
        if !parsed.ok {
            return Err(if parsed.error.is_empty() {
                "Could not remove live shared folder".to_string()
            } else {
                parsed.error
            });
        }
        Ok(parsed)
    }

    #[allow(dead_code)]
    pub fn sync_chrome(&mut self, json: &str) -> Result<(), String> {
        self.invoke_string_ack(METHOD_SYNC_CHROME, json)
    }

    #[allow(dead_code)]
    pub fn raise_window(&mut self, activation_token: Option<&str>) -> Result<(), String> {
        self.invoke_string_ack(METHOD_RAISE_WINDOW, activation_token.unwrap_or(""))
    }

    /// Publish confirmation intent or read cached status; never wait for guest work.
    pub fn display_resize(&mut self, action: i32, ticket: u32, width: i32, height: i32) -> Result<String, String> {
        self.write_i32(RPC_MESSAGE_START)?;
        self.write_i32(METHOD_DISPLAY_RESIZE)?;
        for (kind, value) in [(RPC_TYPE_INT32, action), (RPC_TYPE_UINT32, ticket as i32),
                              (RPC_TYPE_INT32, width), (RPC_TYPE_INT32, height)] {
            self.write_i32(kind)?;
            self.write_i32(value)?;
        }
        self.write_i32(RPC_MESSAGE_END)?;
        self.read_string_reply_correlated(None)
    }

    /// Send a method with no arguments, receive a string reply
    pub fn invoke_get_string(&mut self, method: i32) -> Result<String, String> {
        self.write_i32(RPC_MESSAGE_START)?;
        self.write_i32(method)?;
        self.write_i32(RPC_MESSAGE_END)?;

        // Read reply: RPC_MESSAGE_REPLY, type=STRING, data, RPC_MESSAGE_END, RPC_MESSAGE_ACK
        let reply_marker = self.read_i32()?;
        if reply_marker == RPC_MESSAGE_ACK {
            return Ok(String::new()); // no reply data, just ACK
        }
        // reply_marker should be RPC_MESSAGE_REPLY (-3003)
        let type_tag = self.read_i32()?;
        let result = if type_tag == RPC_TYPE_STRING {
            self.read_string()?
        } else {
            String::new()
        };
        // Read through to MESSAGE_END + ACK
        loop {
            let v = self.read_i32()?;
            if v == RPC_MESSAGE_ACK {
                break;
            }
        }
        Ok(result)
    }

    fn classify_io_err(context: &str, err: std::io::Error) -> RpcReadError {
        if matches!(
            err.kind(),
            std::io::ErrorKind::TimedOut | std::io::ErrorKind::WouldBlock
        ) {
            RpcReadError::Timeout(format!("{context}: {err}"))
        } else {
            RpcReadError::Transport(format!("{context}: {err}"))
        }
    }

    fn write_i32_typed(&mut self, val: i32) -> Result<(), RpcReadError> {
        self.stream
            .write_all(&val.to_be_bytes())
            .map_err(|e| Self::classify_io_err("RPC write", e))
    }

    fn read_i32_typed(&mut self) -> Result<i32, RpcReadError> {
        let mut buf = [0u8; 4];
        self.stream
            .read_exact(&mut buf)
            .map_err(|e| Self::classify_io_err("RPC read", e))?;
        Ok(i32::from_be_bytes(buf))
    }

    fn read_string_typed(&mut self) -> Result<String, RpcReadError> {
        let raw_len = self.read_i32_typed()?;
        if raw_len < 0 || (raw_len as usize) > MAX_RPC_STRING_BYTES {
            return Err(RpcReadError::Protocol(format!(
                "RPC string length out of bounds: {raw_len}"
            )));
        }
        let len = raw_len as usize;
        if len == 0 {
            return Ok(String::new());
        }
        let mut buf = vec![0u8; len];
        self.stream
            .read_exact(&mut buf)
            .map_err(|e| Self::classify_io_err("RPC read string", e))?;
        Ok(String::from_utf8_lossy(&buf).to_string())
    }

    fn finish_string_reply_typed(&mut self, method: i32, marker: i32) -> Result<String, RpcReadError> {
        if marker == RPC_MESSAGE_FAILURE {
            return Err(RpcReadError::Refused(format!(
                "RPC method {method} returned RPC_MESSAGE_FAILURE"
            )));
        }
        if marker == RPC_MESSAGE_ACK {
            return Err(RpcReadError::InvalidPayload(format!(
                "RPC method {method} returned empty ACK instead of string reply"
            )));
        }
        if marker != RPC_MESSAGE_REPLY {
            return Err(RpcReadError::Protocol(format!(
                "RPC method {method} expected REPLY, got {marker}"
            )));
        }
        let type_tag = self.read_i32_typed()?;
        if type_tag != RPC_TYPE_STRING {
            return Err(RpcReadError::Protocol(format!(
                "RPC method {method} expected STRING reply, got type {type_tag}"
            )));
        }
        let payload = self.read_string_typed()?;
        let end_marker = self.read_i32_typed()?;
        if end_marker != RPC_MESSAGE_END {
            return Err(RpcReadError::Protocol(format!(
                "RPC method {method} reply omitted END (got {end_marker})"
            )));
        }
        let ack_marker = self.read_i32_typed()?;
        if ack_marker != RPC_MESSAGE_ACK {
            return Err(RpcReadError::Protocol(format!(
                "RPC method {method} reply omitted ACK (got {ack_marker})"
            )));
        }
        Ok(payload)
    }

    fn read_string_reply_typed(&mut self, method: i32) -> Result<String, RpcReadError> {
        let marker = self.read_i32_typed()?;
        self.finish_string_reply_typed(method, marker)
    }

    fn read_ack_typed(&mut self, method: i32) -> Result<(), RpcReadError> {
        let first = self.read_i32_typed()?;
        if first == RPC_MESSAGE_FAILURE {
            return Err(RpcReadError::Refused(format!(
                "RPC method {method} refused with RPC_MESSAGE_FAILURE"
            )));
        }
        let ack = if first == RPC_MESSAGE_REPLY {
            let end = self.read_i32_typed()?;
            if end != RPC_MESSAGE_END {
                return Err(RpcReadError::Protocol(format!(
                    "RPC method {method} expected empty reply END, got {end}"
                )));
            }
            let next = self.read_i32_typed()?;
            if next == RPC_MESSAGE_FAILURE {
                return Err(RpcReadError::Refused(format!(
                    "RPC method {method} refused with RPC_MESSAGE_FAILURE"
                )));
            }
            next
        } else {
            first
        };
        if ack != RPC_MESSAGE_ACK {
            return Err(RpcReadError::Protocol(format!(
                "RPC method {method} expected ACK, got {ack}"
            )));
        }
        Ok(())
    }

    fn invoke_no_args_string_typed(&mut self, method: i32) -> Result<String, RpcReadError> {
        self.write_i32_typed(RPC_MESSAGE_START)?;
        self.write_i32_typed(method)?;
        self.write_i32_typed(RPC_MESSAGE_END)?;
        self.read_string_reply_typed(method)
    }

    fn invoke_optional_string_typed(
        &mut self,
        method: i32,
        arg: Option<&str>,
    ) -> Result<String, RpcReadError> {
        self.write_i32_typed(RPC_MESSAGE_START)?;
        self.write_i32_typed(method)?;
        if let Some(text) = arg {
            let bytes = text.as_bytes();
            if bytes.len() > MAX_RPC_STRING_BYTES {
                return Err(RpcReadError::InvalidPayload(format!(
                    "RPC method {method} argument exceeds MAX_RPC_STRING_BYTES"
                )));
            }
            self.write_i32_typed(RPC_TYPE_STRING)?;
            self.write_i32_typed(bytes.len() as i32)?;
            self.stream
                .write_all(bytes)
                .map_err(|e| Self::classify_io_err("RPC write string", e))?;
        }
        self.write_i32_typed(RPC_MESSAGE_END)?;
        self.read_string_reply_typed(method)
    }

    /// Read UI snapshot (`RPC_METHOD_UI_SNAPSHOT`, id=17).
    ///
    /// Tier: `host_observed_readonly` for plain reads; `host_initiated_guest_query` when
    /// `ownership: Some("foreground-v1")` or `processes: Some("census-v1")` is set.
    /// Explicit refusal/timeout: never turns `snapshotStatus: "UNAVAILABLE"`, nonce mismatch,
    /// or timeout into an empty snapshot.
    #[allow(dead_code)]
    pub fn ui_snapshot(&mut self, options: UiSnapshotOptions) -> Result<UiSnapshotReply, RpcReadError> {
        let has_options = options.ownership.is_some()
            || options.processes.is_some()
            || options.dialog_text.is_some()
            || options.contract_phase.is_some()
            || options.backends.is_some()
            || options.screenshot.is_some();

        let arg: Option<String> = if has_options {
            if options.processes.is_some() && options.ownership.is_some() {
                return Err(RpcReadError::InvalidPayload(
                    "processes and ownership cannot be requested in the same ui_snapshot call"
                        .to_string(),
                ));
            }
            if (options.dialog_text.is_some() || options.contract_phase.is_some())
                && options.ownership.is_none()
            {
                return Err(RpcReadError::InvalidPayload(
                    "dialog_text and contract_phase require ownership".to_string(),
                ));
            }
            let mut req = serde_json::Map::new();
            if let Some(ref nonce) = options.nonce {
                if !nonce.is_empty() {
                    let valid = nonce.len() <= 64
                        && nonce
                            .bytes()
                            .all(|b| b.is_ascii_alphanumeric() || b == b'_' || b == b'-');
                    if !valid {
                        return Err(RpcReadError::InvalidPayload(format!(
                            "invalid optioned ui_snapshot nonce {nonce:?}"
                        )));
                    }
                    req.insert(
                        "nonce".to_string(),
                        serde_json::Value::String(nonce.clone()),
                    );
                }
            }
            if let Some(ref processes) = options.processes {
                req.insert(
                    "processes".to_string(),
                    serde_json::Value::String(processes.clone()),
                );
            }
            if let Some(ref ownership) = options.ownership {
                req.insert(
                    "ownership".to_string(),
                    serde_json::Value::String(ownership.clone()),
                );
            }
            if let Some(ref dialog_text) = options.dialog_text {
                req.insert(
                    "dialogText".to_string(),
                    serde_json::Value::String(dialog_text.clone()),
                );
            }
            if let Some(ref contract_phase) = options.contract_phase {
                req.insert(
                    "contractPhase".to_string(),
                    serde_json::Value::String(contract_phase.clone()),
                );
            }
            if let Some(ref backends) = options.backends {
                req.insert(
                    "backends".to_string(),
                    serde_json::Value::Array(
                        backends
                            .iter()
                            .cloned()
                            .map(serde_json::Value::String)
                            .collect(),
                    ),
                );
            }
            if let Some(screenshot) = options.screenshot {
                req.insert("screenshot".to_string(), serde_json::Value::Bool(screenshot));
            }
            Some(serde_json::Value::Object(req).to_string())
        } else {
            options.nonce.clone()
        };

        // These two wait for the guest to go idle, for up to 3.5 s in the engine. Giving up first
        // would report a busy guest as a dead connection.
        let waits_for_idle = options.ownership.is_some() || options.processes.is_some();
        let previous_timeout = self.stream.read_timeout().ok().flatten();
        let raised_timeout = waits_for_idle
            && previous_timeout.is_some_and(|prev| {
                prev >= Duration::from_millis(500) && prev < UI_SNAPSHOT_IDLE_TIMEOUT
            });
        if raised_timeout {
            let _ = self.stream.set_read_timeout(Some(UI_SNAPSHOT_IDLE_TIMEOUT));
        }
        let raw_result = self.invoke_optional_string_typed(METHOD_UI_SNAPSHOT, arg.as_deref());
        if raised_timeout {
            let _ = self.stream.set_read_timeout(previous_timeout);
        }
        let raw_payload = raw_result?;
        if raw_payload.trim().is_empty() {
            return Err(RpcReadError::InvalidPayload(
                "UI_SNAPSHOT returned empty payload".to_string(),
            ));
        }
        let parsed: serde_json::Value = serde_json::from_str(&raw_payload).map_err(|e| {
            RpcReadError::InvalidPayload(format!("UI_SNAPSHOT returned invalid JSON: {e}"))
        })?;
        let obj = parsed.as_object().ok_or_else(|| {
            RpcReadError::InvalidPayload("UI_SNAPSHOT reply must be a JSON object".to_string())
        })?;

        if let Some(ref expected_raw) = options.nonce {
            if !expected_raw.is_empty() {
                let mut truncated = expected_raw.as_bytes();
                if truncated.len() > 64 {
                    truncated = &truncated[..64];
                }
                let expected_nonce = String::from_utf8_lossy(truncated);
                let actual_nonce = obj.get("nonce").and_then(|v| v.as_str());
                if actual_nonce != Some(expected_nonce.as_ref()) {
                    return Err(RpcReadError::Refused(format!(
                        "UI_SNAPSHOT nonce mismatch: expected {:?}, got {:?}",
                        expected_nonce, actual_nonce
                    )));
                }
            }
        }

        if obj.get("snapshotStatus").and_then(|v| v.as_str()) == Some("UNAVAILABLE") {
            let reason = obj
                .get("snapshotReason")
                .and_then(|v| v.as_str())
                .filter(|s| !s.is_empty())
                .unwrap_or("read-refused")
                .to_string();
            return Err(RpcReadError::Unavailable {
                reason,
                raw: raw_payload,
            });
        }

        let schema_version = obj.get("schemaVersion").and_then(|v| v.as_u64());
        let nonce = obj
            .get("nonce")
            .and_then(|v| v.as_str())
            .map(str::to_string);
        Ok(UiSnapshotReply {
            schema_version,
            nonce,
            raw: parsed,
        })
    }

    /// Forward one cooperative guest-agent action (`RPC_METHOD_GUEST_AGENT_REQUEST`, id=75).
    ///
    /// Tier: `guest_cooperative` (requires `NS_GUEST_AGENT_ARM=1` + 32-hex nonce on the host
    /// and opt-in `SheepStation Agent` running in the guest). Never valid as a gate verdict.
    #[allow(dead_code)]
    pub fn guest_agent_request(
        &mut self,
        request: &GuestAgentRequest,
    ) -> Result<GuestAgentReply, RpcReadError> {
        let json = serde_json::to_string(request).map_err(|e| {
            RpcReadError::InvalidPayload(format!("failed to serialize GuestAgentRequest: {e}"))
        })?;
        self.guest_agent_request_json(&json)
    }

    /// Forward a raw JSON request to `RPC_METHOD_GUEST_AGENT_REQUEST` (id=75).
    ///
    /// Tier: `guest_cooperative`. Fails closed unless `trust == "guest-cooperative"`.
    #[allow(dead_code)]
    pub fn guest_agent_request_json(
        &mut self,
        request_json: &str,
    ) -> Result<GuestAgentReply, RpcReadError> {
        if request_json.trim().is_empty() {
            return Err(RpcReadError::InvalidPayload(
                "GUEST_AGENT_REQUEST JSON must not be empty".to_string(),
            ));
        }
        // Host guest_agent_bridge can wait up to `timeout_ms` (default 5000 ms or 10000 ms for
        // run_script, max 30000 ms) and then 3 s (NS_GA_STOP_GRACE_MS) for the cooperative agent
        // to say it stopped; extend the default 2 s stream read timeout for this call so
        // slow/timed-out guest operations return structured JSON instead of desyncing the socket.
        let parsed_req = serde_json::from_str::<serde_json::Value>(request_json).ok();
        let default_ms = if parsed_req
            .as_ref()
            .and_then(|v| v.get("verb"))
            .and_then(|v| v.as_str())
            == Some("run_script")
        {
            10_000
        } else {
            5_000
        };
        let effective_ms = parsed_req
            .as_ref()
            .and_then(|v| v.get("timeout_ms").and_then(|t| t.as_u64()))
            .unwrap_or(default_ms)
            .clamp(100, 30_000);
        let needed_timeout = Duration::from_millis(effective_ms + 5000);
        let previous_timeout = self.stream.read_timeout().ok().flatten();
        let raised_timeout = previous_timeout
            .is_some_and(|prev| prev >= Duration::from_millis(500) && prev < needed_timeout);
        if raised_timeout {
            let _ = self.stream.set_read_timeout(Some(needed_timeout));
        }
        let raw_result =
            self.invoke_optional_string_typed(METHOD_GUEST_AGENT_REQUEST, Some(request_json));
        if raised_timeout {
            let _ = self.stream.set_read_timeout(previous_timeout);
        }
        let raw_payload = raw_result?;
        let reply: GuestAgentReply = serde_json::from_str(&raw_payload).map_err(|e| {
            RpcReadError::InvalidPayload(format!("GUEST_AGENT_REQUEST invalid JSON: {e}"))
        })?;
        if reply.trust != "guest-cooperative" {
            return Err(RpcReadError::InvalidPayload(format!(
                "GUEST_AGENT_REQUEST unexpected trust tier {:?}",
                reply.trust
            )));
        }
        Ok(reply)
    }

    /// Read writable volume listing (`RPC_METHOD_VOLUME_LIST`, id=37).
    ///
    /// Tier: `host_observed_readonly`. Preserves `"cannot-measure"` distinct from `"not-mounted"`.
    #[allow(dead_code)]
    pub fn volume_list(&mut self) -> Result<crate::volumes::VolumeListing, RpcReadError> {
        let raw_payload = self.invoke_no_args_string_typed(METHOD_VOLUME_LIST)?;
        let value: serde_json::Value = serde_json::from_str(&raw_payload).map_err(|e| {
            RpcReadError::InvalidPayload(format!("VOLUME_LIST returned invalid JSON: {e}"))
        })?;
        let obj = value.as_object().ok_or_else(|| {
            RpcReadError::InvalidPayload("VOLUME_LIST reply must be a JSON object".to_string())
        })?;
        if !obj.get("driver_open").is_some_and(|v| v.is_boolean())
            || !obj.get("volumes").is_some_and(|v| v.is_array())
        {
            return Err(RpcReadError::InvalidPayload(
                "VOLUME_LIST reply missing driver_open bool or volumes array".to_string(),
            ));
        }
        if let Some(items) = obj.get("volumes").and_then(|v| v.as_array()) {
            for item in items {
                let state = item.get("mount_state").and_then(|v| v.as_str());
                if !matches!(
                    state,
                    Some("mounted" | "not-mounted" | "cannot-measure")
                ) {
                    return Err(RpcReadError::InvalidPayload(format!(
                        "VOLUME_LIST carries unknown mount_state {state:?}"
                    )));
                }
            }
        }
        crate::volumes::parse_listing(&raw_payload).map_err(RpcReadError::InvalidPayload)
    }

    /// Read current guest cursor point (`RPC_METHOD_INPUT_CURSOR_POINT`, id=41).
    ///
    /// Tier: `host_observed_readonly`. Returns `Err(RpcReadError::Unavailable)` on `"unreadable"`.
    #[allow(dead_code)]
    pub fn input_cursor_point(&mut self) -> Result<(i32, i32), RpcReadError> {
        let raw = self.invoke_no_args_string_typed(METHOD_INPUT_CURSOR_POINT)?;
        let trimmed = raw.trim();
        if trimmed == "unreadable" {
            return Err(RpcReadError::Unavailable {
                reason: "unreadable".to_string(),
                raw,
            });
        }
        let (x_str, y_str) = trimmed.split_once(',').ok_or_else(|| {
            RpcReadError::InvalidPayload(format!("INPUT_CURSOR_POINT invalid reply: {trimmed:?}"))
        })?;
        let x = x_str.parse::<i32>().map_err(|_| {
            RpcReadError::InvalidPayload(format!("INPUT_CURSOR_POINT invalid x: {trimmed:?}"))
        })?;
        let y = y_str.parse::<i32>().map_err(|_| {
            RpcReadError::InvalidPayload(format!("INPUT_CURSOR_POINT invalid y: {trimmed:?}"))
        })?;
        Ok((x, y))
    }

    /// Read emulator runtime stats string (`RPC_METHOD_GET_STATS`, id=14).
    ///
    /// Tier: `host_observed_readonly`. Refuses empty or timed-out replies explicitly.
    #[allow(dead_code)]
    pub fn read_stats(&mut self) -> Result<String, RpcReadError> {
        let raw = self.invoke_no_args_string_typed(METHOD_GET_STATS)?;
        if raw.trim().is_empty() {
            return Err(RpcReadError::InvalidPayload(
                "GET_STATS returned empty stats string".to_string(),
            ));
        }
        Ok(raw)
    }

    /// Read SDL3 window frame (`RPC_METHOD_GET_WINDOW_FRAME`, id=51). Tier: `host_observed_readonly`.
    #[allow(dead_code)]
    pub fn read_window_frame(&mut self) -> Result<WindowFrame, RpcReadError> {
        let raw = self.invoke_no_args_string_typed(METHOD_GET_WINDOW_FRAME)?;
        serde_json::from_str::<WindowFrame>(&raw).map_err(|e| {
            RpcReadError::InvalidPayload(format!("GET_WINDOW_FRAME invalid JSON: {e}"))
        })
    }

    /// Read VM sleep state (`RPC_METHOD_GET_VM_SLEEP`, id=61). Tier: `host_observed_readonly`.
    #[allow(dead_code)]
    pub fn read_vm_sleep(&mut self) -> Result<bool, RpcReadError> {
        let raw = self.invoke_no_args_string_typed(METHOD_GET_VM_SLEEP)?;
        let value: serde_json::Value = serde_json::from_str(&raw).map_err(|e| {
            RpcReadError::InvalidPayload(format!("GET_VM_SLEEP invalid JSON: {e}"))
        })?;
        value
            .get("sleeping")
            .and_then(|v| v.as_bool())
            .ok_or_else(|| {
                RpcReadError::InvalidPayload(format!(
                    "GET_VM_SLEEP missing 'sleeping' bool: {raw}"
                ))
            })
    }

    /// Read snapshot restore status (`RPC_METHOD_GET_SNAPSHOT_STATUS`, id=66). Tier: `host_observed_readonly`.
    #[allow(dead_code)]
    pub fn read_snapshot_status(&mut self) -> Result<SnapshotStatusReply, RpcReadError> {
        let raw = self.invoke_no_args_string_typed(METHOD_GET_SNAPSHOT_STATUS)?;
        serde_json::from_str::<SnapshotStatusReply>(&raw).map_err(|e| {
            RpcReadError::InvalidPayload(format!("GET_SNAPSHOT_STATUS invalid JSON: {e}"))
        })
    }

    /// Read seamless mode state (`RPC_METHOD_GET_SEAMLESS`, id=68). Tier: `host_observed_readonly`.
    #[allow(dead_code)]
    pub fn read_seamless(&mut self) -> Result<bool, RpcReadError> {
        let raw = self.invoke_no_args_string_typed(METHOD_GET_SEAMLESS)?;
        let value: serde_json::Value = serde_json::from_str(&raw).map_err(|e| {
            RpcReadError::InvalidPayload(format!("GET_SEAMLESS invalid JSON: {e}"))
        })?;
        value
            .get("seamless")
            .and_then(|v| v.as_bool())
            .ok_or_else(|| {
                RpcReadError::InvalidPayload(format!(
                    "GET_SEAMLESS missing 'seamless' bool: {raw}"
                ))
            })
    }

    /// Read media capture status (`RPC_METHOD_GET_MEDIA_CAPTURE`, id=70). Tier: `host_observed_readonly`.
    #[allow(dead_code)]
    pub fn read_media_capture(&mut self) -> Result<MediaCaptureStatus, RpcReadError> {
        let raw = self.invoke_no_args_string_typed(METHOD_GET_MEDIA_CAPTURE)?;
        serde_json::from_str::<MediaCaptureStatus>(&raw).map_err(|e| {
            RpcReadError::InvalidPayload(format!("GET_MEDIA_CAPTURE invalid JSON: {e}"))
        })
    }

    /// Read mounted ExtFS roots (`RPC_METHOD_EXTFS_LIST_ROOTS`, id=71). Tier: `host_observed_readonly`.
    #[allow(dead_code)]
    pub fn read_extfs_list_roots(&mut self) -> Result<ExtfsRootsStatus, RpcReadError> {
        let raw = self.invoke_no_args_string_typed(METHOD_EXTFS_LIST_ROOTS)?;
        let value: serde_json::Value = serde_json::from_str(&raw).map_err(|e| {
            RpcReadError::InvalidPayload(format!("EXTFS_LIST_ROOTS invalid JSON: {e}"))
        })?;
        let obj = value.as_object().ok_or_else(|| {
            RpcReadError::InvalidPayload("EXTFS_LIST_ROOTS reply must be a JSON object".to_string())
        })?;
        if !obj.get("mounted").is_some_and(|v| v.is_boolean())
            || !obj.get("virtual_root").is_some_and(|v| v.is_boolean())
            || !obj.get("roots").is_some_and(|v| v.is_array())
        {
            return Err(RpcReadError::InvalidPayload(format!(
                "EXTFS_LIST_ROOTS missing 'mounted', 'virtual_root', or 'roots' array: {raw}"
            )));
        }
        serde_json::from_value::<ExtfsRootsStatus>(value).map_err(|e| {
            RpcReadError::InvalidPayload(format!("EXTFS_LIST_ROOTS invalid schema: {e}"))
        })
    }

    /// Negotiate one SHM console frame status (`RPC_METHOD_CONSOLE_FRAME`, id=46).
    ///
    /// Tier: `host_observed_readonly`. Maps socket timeout to `RpcReadError::Timeout`
    /// and 4-byte `RPC_MESSAGE_FAILURE` to `RpcReadError::Refused`.
    #[allow(dead_code)]
    pub fn read_console_frame_status(
        &mut self,
        session: u32,
        path: &str,
    ) -> Result<ConsoleFrameStatus, RpcReadError> {
        let mut request = Vec::with_capacity(28 + path.len());
        for word in [
            RPC_MESSAGE_START,
            METHOD_CONSOLE_FRAME,
            RPC_TYPE_UINT32,
            session as i32,
            RPC_TYPE_STRING,
            path.len() as i32,
        ] {
            request.extend(word.to_be_bytes());
        }
        request.extend(path.as_bytes());
        request.extend(RPC_MESSAGE_END.to_be_bytes());

        let deadline = std::time::Instant::now() + Duration::from_millis(CONSOLE_RPC_BUDGET_MS);
        let words = self.exchange_console_status_checked(&request, deadline)?;
        match words {
            [RPC_MESSAGE_REPLY, RPC_TYPE_INT32, 0, RPC_MESSAGE_END, RPC_MESSAGE_ACK] => {
                Ok(ConsoleFrameStatus::Pending)
            }
            [RPC_MESSAGE_REPLY, RPC_TYPE_INT32, 1, RPC_MESSAGE_END, RPC_MESSAGE_ACK] => {
                Ok(ConsoleFrameStatus::Ready)
            }
            [RPC_MESSAGE_REPLY, RPC_TYPE_INT32, -1, RPC_MESSAGE_END, RPC_MESSAGE_ACK] => {
                Ok(ConsoleFrameStatus::Unavailable)
            }
            _ => Err(RpcReadError::Protocol(format!(
                "Invalid CONSOLE_FRAME status reply: {words:?}"
            ))),
        }
    }

    #[allow(dead_code)]
    pub fn console_frame(&mut self, session: u32, path: &str) -> Result<ConsoleFrameStatus, String> {
        self.read_console_frame_status(session, path)
            .map_err(String::from)
    }

    #[allow(dead_code)]
    fn exchange_console_status_checked(
        &mut self,
        request: &[u8],
        deadline: std::time::Instant,
    ) -> Result<[i32; 5], RpcReadError> {
        use std::{io, time::Instant};

        let previous_write = self
            .stream
            .write_timeout()
            .map_err(|e| Self::classify_io_err("CONSOLE_FRAME write_timeout", e))?;
        let previous_read = self
            .stream
            .read_timeout()
            .map_err(|e| Self::classify_io_err("CONSOLE_FRAME read_timeout", e))?;
        let remaining = || -> Result<Option<Duration>, RpcReadError> {
            deadline
                .checked_duration_since(Instant::now())
                .filter(|duration| !duration.is_zero())
                .map(|d| Ok(Some(d)))
                .unwrap_or_else(|| Err(RpcReadError::Timeout("CONSOLE_FRAME budget exceeded".to_string())))
        };
        let read_exact_deadline =
            |stream: &mut UnixStream, mut buf: &mut [u8]| -> Result<(), RpcReadError> {
                while !buf.is_empty() {
                    let rem = remaining()?;
                    stream
                        .set_read_timeout(rem)
                        .map_err(|e| Self::classify_io_err("CONSOLE_FRAME set_read_timeout", e))?;
                    match stream.read(buf) {
                        Ok(0) => {
                            return Err(RpcReadError::Transport(
                                io::Error::from(io::ErrorKind::UnexpectedEof).to_string(),
                            ));
                        }
                        Ok(count) => buf = &mut buf[count..],
                        Err(e) => return Err(Self::classify_io_err("CONSOLE_FRAME read", e)),
                    }
                }
                Ok(())
            };
        let result = (|| -> Result<[i32; 5], RpcReadError> {
            let mut pending = request;
            while !pending.is_empty() {
                let rem = remaining()?;
                self.stream
                    .set_write_timeout(rem)
                    .map_err(|e| Self::classify_io_err("CONSOLE_FRAME set_write_timeout", e))?;
                match self.stream.write(pending) {
                    Ok(0) => {
                        return Err(RpcReadError::Transport(
                            io::Error::from(io::ErrorKind::WriteZero).to_string(),
                        ));
                    }
                    Ok(count) => pending = &pending[count..],
                    Err(e) => return Err(Self::classify_io_err("CONSOLE_FRAME write", e)),
                }
            }
            let mut first_buf = [0u8; 4];
            read_exact_deadline(&mut self.stream, &mut first_buf)?;
            let first_word = i32::from_be_bytes(first_buf);
            if first_word == RPC_MESSAGE_FAILURE {
                return Err(RpcReadError::Refused(
                    "CONSOLE_FRAME refused with RPC_MESSAGE_FAILURE".to_string(),
                ));
            }
            if first_word != RPC_MESSAGE_REPLY {
                return Err(RpcReadError::Protocol(format!(
                    "CONSOLE_FRAME expected REPLY, got {first_word}"
                )));
            }
            let mut tail_buf = [0u8; 16];
            read_exact_deadline(&mut self.stream, &mut tail_buf)?;
            Ok([
                first_word,
                i32::from_be_bytes(tail_buf[0..4].try_into().unwrap()),
                i32::from_be_bytes(tail_buf[4..8].try_into().unwrap()),
                i32::from_be_bytes(tail_buf[8..12].try_into().unwrap()),
                i32::from_be_bytes(tail_buf[12..16].try_into().unwrap()),
            ])
        })();
        let write_restored = self.stream.set_write_timeout(previous_write);
        let read_restored = self.stream.set_read_timeout(previous_read);
        let reply = result?;
        write_restored.map_err(|e| Self::classify_io_err("CONSOLE_FRAME restore write_timeout", e))?;
        read_restored.map_err(|e| Self::classify_io_err("CONSOLE_FRAME restore read_timeout", e))?;
        Ok(reply)
    }

    /// Send a method with one string argument and receive a string reply.
    pub fn invoke_string(&mut self, method: i32, value: &str) -> Result<String, String> {
        let request_id = if (METHOD_VOLUME_DETACH..=METHOD_VOLUME_WINDOW_CLOSE).contains(&method) {
            Some(next_volume_request_id()?)
        } else { None };
        self.write_i32(RPC_MESSAGE_START)?;
        self.write_i32(method)?;
        self.write_i32(RPC_TYPE_STRING)?;
        self.write_i32(value.len() as i32)?;
        self.stream
            .write_all(value.as_bytes())
            .map_err(|e| format!("RPC write string: {}", e))?;
        if let Some(id) = request_id {
            self.write_i32(RPC_TYPE_INT32)?;
            self.write_i32(id)?;
        }
        self.write_i32(RPC_MESSAGE_END)?;
        self.read_string_reply_correlated(request_id)
    }

    /// Send a method with one string and one int32 argument, receive a string reply.
    ///
    /// The string is framed as `type tag, byte length, bytes` with NO trailing NUL
    /// counted -- counting one desynchronises the connection for every later call on
    /// the same socket, which the supervisor keeps open for the life of the VM.
    pub fn invoke_string_int32(
        &mut self,
        method: i32,
        value: &str,
        second: i32,
    ) -> Result<String, String> {
        let request_id = if method == METHOD_VOLUME_ATTACH {
            Some(next_volume_request_id()?)
        } else { None };
        self.write_i32(RPC_MESSAGE_START)?;
        self.write_i32(method)?;
        self.write_i32(RPC_TYPE_STRING)?;
        self.write_i32(value.len() as i32)?;
        self.stream
            .write_all(value.as_bytes())
            .map_err(|e| format!("RPC write string: {}", e))?;
        self.write_i32(RPC_TYPE_INT32)?;
        self.write_i32(second)?;
        if let Some(id) = request_id {
            self.write_i32(RPC_TYPE_INT32)?;
            self.write_i32(id)?;
        }
        self.write_i32(RPC_MESSAGE_END)?;
        self.read_string_reply_correlated(request_id)
    }

    fn read_string_reply_correlated(&mut self, expected: Option<i32>) -> Result<String, String> {
        loop {
            let reply = self.read_string_reply()?;
            let Some(expected_id) = expected else { return Ok(reply); };
            let received = serde_json::from_str::<serde_json::Value>(&reply)
                .ok().and_then(|v| v.get("request_id").and_then(|id| id.as_i64()));
            if received == Some(expected_id as i64) {
                return Ok(reply);
            }
            // Keep reading so a stale duplicate cannot consume the valid later reply.
            if received.is_none() {
                return Err("Volume reply has no correlatable request_id".to_string());
            }
        }
    }

    fn finish_string_reply(&mut self, reply_marker: i32) -> Result<String, String> {
        if reply_marker == RPC_MESSAGE_ACK {
            return Ok(String::new());
        }
        if reply_marker != RPC_MESSAGE_REPLY {
            return Err(format!("Expected reply, got {}", reply_marker));
        }
        let type_tag = self.read_i32()?;
        if type_tag != RPC_TYPE_STRING {
            return Err(format!("Expected string reply, got type {}", type_tag));
        }
        let result = self.read_string()?;
        loop {
            if self.read_i32()? == RPC_MESSAGE_ACK {
                break;
            }
        }
        Ok(result)
    }

    fn read_string_reply(&mut self) -> Result<String, String> {
        let reply_marker = self.read_i32()?;
        self.finish_string_reply(reply_marker)
    }

    /// Subscribe this connection to reverse SDL3 -> Tauri ConsoleEvent push frames
    /// (`RPC_METHOD_SUBSCRIBE_EVENTS`, id=48). Tier: `host_observed_readonly`.
    #[allow(dead_code)]
    pub fn subscribe_events_checked(&mut self) -> Result<(), RpcReadError> {
        self.write_i32_typed(RPC_MESSAGE_START)?;
        self.write_i32_typed(METHOD_SUBSCRIBE_EVENTS)?;
        self.write_i32_typed(RPC_MESSAGE_END)?;
        self.read_ack_typed(METHOD_SUBSCRIBE_EVENTS)
    }

    /// Read one reverse-pushed ConsoleEvent frame (`RpcReadError`-typed).
    #[allow(dead_code)]
    pub fn read_event_checked(&mut self) -> Result<ConsoleEvent, RpcReadError> {
        let raw = self.read_string_reply_typed(METHOD_SUBSCRIBE_EVENTS)?;
        if raw.trim().is_empty() {
            return Err(RpcReadError::InvalidPayload(
                "Unexpected empty event frame".to_string(),
            ));
        }
        serde_json::from_str::<ConsoleEvent>(&raw)
            .map_err(|e| RpcReadError::InvalidPayload(format!("Invalid console event JSON: {e}")))
    }

    /// Wait up to the configured socket read timeout for one ConsoleEvent frame (`RpcReadError`-typed).
    /// Returns `Ok(None)` cleanly on read timeout without consuming partial frame bytes.
    #[allow(dead_code)]
    pub fn read_event_or_timeout_checked(&mut self) -> Result<Option<ConsoleEvent>, RpcReadError> {
        let mut buf = [0u8; 4];
        match self.stream.read_exact(&mut buf) {
            Ok(()) => {}
            Err(e)
                if matches!(
                    e.kind(),
                    std::io::ErrorKind::TimedOut | std::io::ErrorKind::WouldBlock
                ) =>
            {
                return Ok(None);
            }
            Err(e) => return Err(Self::classify_io_err("RPC read", e)),
        }
        let reply_marker = i32::from_be_bytes(buf);
        let previous_timeout = self.stream.read_timeout().ok().flatten();
        let _ = self.stream.set_read_timeout(Some(Duration::from_secs(2)));
        let raw_res = self.finish_string_reply_typed(METHOD_SUBSCRIBE_EVENTS, reply_marker);
        let _ = self.stream.set_read_timeout(previous_timeout);
        let raw = raw_res?;
        if raw.trim().is_empty() {
            return Err(RpcReadError::InvalidPayload(
                "Unexpected empty event frame".to_string(),
            ));
        }
        serde_json::from_str::<ConsoleEvent>(&raw)
            .map(Some)
            .map_err(|e| RpcReadError::InvalidPayload(format!("Invalid console event JSON: {e}")))
    }

    /// Subscribe this connection to reverse SDL3 -> Tauri ConsoleEvent push frames.
    #[allow(dead_code)]
    pub fn subscribe_events(&mut self) -> Result<(), String> {
        self.subscribe_events_checked().map_err(String::from)
    }

    /// Read one reverse-pushed ConsoleEvent frame from a subscribed connection.
    #[allow(dead_code)]
    pub fn read_event(&mut self) -> Result<ConsoleEvent, String> {
        self.read_event_checked().map_err(String::from)
    }

    /// Wait up to the configured socket read timeout for one ConsoleEvent frame.
    /// Returns Ok(None) cleanly on read timeout without consuming partial frame bytes.
    #[allow(dead_code)]
    pub fn read_event_or_timeout(&mut self) -> Result<Option<ConsoleEvent>, String> {
        self.read_event_or_timeout_checked().map_err(String::from)
    }

    /// Send READ_MEMORY(addr, len) and receive bytes back as hex string
    pub fn invoke_read_memory(&mut self, addr: u32, len: u32) -> Result<Vec<u8>, String> {
        self.write_i32(RPC_MESSAGE_START)?;
        self.write_i32(METHOD_READ_MEMORY)?;
        self.write_i32(RPC_TYPE_UINT32)?;
        self.write_i32(addr as i32)?;
        self.write_i32(RPC_TYPE_UINT32)?;
        self.write_i32(len as i32)?;
        self.write_i32(RPC_MESSAGE_END)?;

        let reply_marker = self.read_i32()?;
        if reply_marker == RPC_MESSAGE_ACK {
            return Ok(Vec::new());
        }
        let type_tag = self.read_i32()?;
        if type_tag == RPC_TYPE_ARRAY {
            let _elem_type = self.read_i32()?;
            let raw_count = self.read_i32()?;
            if raw_count < 0 || (raw_count as usize) > MAX_RPC_ARRAY_BYTES {
                return Err(format!("RPC array length out of bounds: {}", raw_count));
            }
            let count = raw_count as usize;
            let mut bytes = vec![0u8; count];
            self.stream
                .read_exact(&mut bytes)
                .map_err(|e| format!("read bytes: {}", e))?;
            loop {
                let v = self.read_i32()?;
                if v == RPC_MESSAGE_ACK {
                    break;
                }
            }
            Ok(bytes)
        } else {
            loop {
                let v = self.read_i32()?;
                if v == RPC_MESSAGE_ACK {
                    break;
                }
            }
            Err("Unexpected reply type".to_string())
        }
    }
}

fn parse_save_snapshot_reply(raw: &str) -> Result<SaveSnapshotReply, String> {
    let value: serde_json::Value = serde_json::from_str(raw)
        .map_err(|e| format!("Invalid save_snapshot JSON: {}", e))?;
    let ok = value.get("ok").and_then(|v| v.as_bool()).unwrap_or(false);
    if !ok {
        let error = value
            .get("error")
            .and_then(|v| v.as_str())
            .filter(|s| !s.is_empty())
            .unwrap_or("Snapshot save failed");
        return Err(error.to_string());
    }
    let path = value
        .get("path")
        .and_then(|v| v.as_str())
        .filter(|s| !s.is_empty())
        .ok_or_else(|| "save_snapshot reply missing path".to_string())?
        .to_string();
    let snapshot_uuid = value
        .get("snapshot_uuid")
        .and_then(|v| v.as_str())
        .filter(|s| !s.is_empty())
        .ok_or_else(|| "save_snapshot reply missing snapshot_uuid".to_string())?
        .to_string();
    let snapshot_digest = value
        .get("snapshot_digest")
        .and_then(|v| v.as_str())
        .filter(|s| !s.is_empty())
        .ok_or_else(|| "save_snapshot reply missing snapshot_digest".to_string())?
        .to_string();
    Ok(SaveSnapshotReply {
        path,
        snapshot_uuid,
        snapshot_digest,
    })
}

fn next_volume_request_id() -> Result<i32, String> {
    NEXT_VOLUME_REQUEST_ID.fetch_update(Ordering::Relaxed, Ordering::Relaxed, |id| {
        id.checked_add(1)
    }).map_err(|_| "Volume request ID space exhausted".to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::thread;

    #[cfg(feature = "ui-test")]
    #[test]
    fn optical_owner_rejects_empty_or_refused_replies() {
        for marker in [RPC_MESSAGE_ACK, RPC_MESSAGE_FAILURE] {
            let (mut engine, owner) = UnixStream::pair().unwrap();
            let mut client = RpcClient::from_console_owner(owner).unwrap();
            engine.write_all(&marker.to_be_bytes()).unwrap();
            assert!(client.read_owner_reply(METHOD_OPTICAL_EJECT).is_err());
        }
    }

    fn invoke_with_response(response: Vec<i32>) -> Vec<i32> {
        let (client_stream, mut server_stream) = UnixStream::pair().unwrap();
        let server = thread::spawn(move || {
            let mut frame = [0u8; 20];
            server_stream.read_exact(&mut frame).unwrap();
            for value in response {
                server_stream.write_all(&value.to_be_bytes()).unwrap();
            }
            frame
                .chunks_exact(4)
                .map(|word| i32::from_be_bytes(word.try_into().unwrap()))
                .collect::<Vec<_>>()
        });

        let mut client = RpcClient {
            stream: client_stream,
        };
        client.invoke_int32(METHOD_MOUSE_GRAB, 1).unwrap();
        server.join().unwrap()
    }

    #[cfg(any(target_os = "macos", target_os = "linux"))]
    #[test]
    fn rpc_peer_pid_binds_connected_kernel_server() {
        let path = std::env::temp_dir().join(format!("rpc-peer-{}-{}", std::process::id(),
            std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos()));
        let listener = std::os::unix::net::UnixListener::bind(&path).unwrap();
        let client = RpcClient::connect(path.to_str().unwrap()).unwrap();
        let (_server, _) = listener.accept().unwrap();
        assert_eq!(client.peer_pid().unwrap(), std::process::id());
        assert_eq!(client.peer_uid().unwrap(), unsafe { libc::geteuid() });
        std::fs::remove_file(path).unwrap();
    }

    #[test]
    fn frame_status_is_bounded_and_leaves_control_rpc_synchronized() {
        let (client_stream, mut server) = UnixStream::pair().unwrap();
        let worker = thread::spawn(move || {
            const PATH: &[u8] = b"/tmp/frame";
            let mut request = vec![0; 28 + PATH.len()];
            for status in [-1, 0, 1] {
                server.read_exact(&mut request).unwrap();
                let expected: Vec<u8> = [
                    RPC_MESSAGE_START, METHOD_CONSOLE_FRAME, RPC_TYPE_UINT32,
                    7, RPC_TYPE_STRING, PATH.len() as i32,
                ].into_iter().flat_map(i32::to_be_bytes)
                    .chain(PATH.iter().copied()).chain(RPC_MESSAGE_END.to_be_bytes()).collect();
                assert_eq!(request, expected);
                for word in [RPC_MESSAGE_REPLY, RPC_TYPE_INT32, status,
                    RPC_MESSAGE_END, RPC_MESSAGE_ACK] {
                    server.write_all(&word.to_be_bytes()).unwrap();
                }
            }
            let mut control = [0; 12];
            server.read_exact(&mut control).unwrap();
            server.write_all(&RPC_MESSAGE_ACK.to_be_bytes()).unwrap();
        });
        let mut rpc = RpcClient { stream: client_stream };
        assert!(matches!(rpc.console_frame(7, "/tmp/frame").unwrap(), ConsoleFrameStatus::Unavailable));
        assert!(matches!(rpc.console_frame(7, "/tmp/frame").unwrap(), ConsoleFrameStatus::Pending));
        assert!(matches!(rpc.console_frame(7, "/tmp/frame").unwrap(), ConsoleFrameStatus::Ready));
        assert_eq!(rpc.invoke_get_string(METHOD_GET_STATS).unwrap(), "");
        worker.join().unwrap();
    }

    #[test]
    fn mouse_release_during_frame_exchange_waits_and_reaches_the_peer() {
        use std::sync::{mpsc, Arc, Mutex};
        const PATH: &str = "/tmp/frame";
        let (stream, mut peer) = UnixStream::pair().unwrap();
        peer.set_read_timeout(Some(Duration::from_secs(2))).unwrap();
        let control = Arc::new(Mutex::new(Some(RpcClient { stream })));
        let frame_control = Arc::clone(&control);
        let frame = thread::spawn(move || {
            crate::console_frame::negotiate(&mut frame_control.lock().unwrap(), 7, PATH)
        });
        let mut request = vec![0; 28 + PATH.len()];
        peer.read_exact(&mut request).unwrap();
        assert!(control.try_lock().is_err());
        let (waiting, arrived) = mpsc::channel();
        let release = thread::spawn(move || {
            assert!(control.try_lock().is_err());
            waiting.send(()).unwrap();
            control.lock().unwrap().as_mut().unwrap().invoke_int32(METHOD_MOUSE_GRAB, 0)
        });
        arrived.recv_timeout(Duration::from_secs(1)).unwrap();
        for word in [RPC_MESSAGE_REPLY, RPC_TYPE_INT32, 0, RPC_MESSAGE_END, RPC_MESSAGE_ACK] {
            peer.write_all(&word.to_be_bytes()).unwrap();
        }
        let mut verb = [0; 20];
        peer.read_exact(&mut verb).unwrap();
        let words: Vec<i32> = verb.chunks_exact(4).map(|w| i32::from_be_bytes(w.try_into().unwrap())).collect();
        assert_eq!(words, [RPC_MESSAGE_START, METHOD_MOUSE_GRAB, RPC_TYPE_INT32, 0, RPC_MESSAGE_END]);
        peer.write_all(&RPC_MESSAGE_ACK.to_be_bytes()).unwrap();
        assert!(matches!(frame.join().unwrap().unwrap(), Some(ConsoleFrameStatus::Pending)));
        release.join().unwrap().unwrap();
    }

    #[test]
    fn incomplete_frame_reply_retires_the_control_socket() {
        let (stream, mut peer) = UnixStream::pair().unwrap();
        let worker = thread::spawn(move || {
            let mut request = [0; 38];
            peer.read_exact(&mut request).unwrap();
            peer.write_all(&RPC_MESSAGE_REPLY.to_be_bytes()).unwrap();
        });
        let mut rpc = Some(RpcClient { stream });
        assert!(crate::console_frame::negotiate(&mut rpc, 7, "/tmp/frame").is_err());
        assert!(rpc.is_none());
        worker.join().unwrap();
    }

    #[test]
    fn int32_frame_omits_varargs_terminator_and_accepts_direct_ack() {
        assert_eq!(
            invoke_with_response(vec![RPC_MESSAGE_ACK]),
            vec![
                RPC_MESSAGE_START,
                METHOD_MOUSE_GRAB,
                RPC_TYPE_INT32,
                1,
                RPC_MESSAGE_END,
            ]
        );
    }

    #[test]
    fn int32_void_call_accepts_legacy_empty_reply_before_ack() {
        let frame = invoke_with_response(vec![RPC_MESSAGE_REPLY, RPC_MESSAGE_END, RPC_MESSAGE_ACK]);
        assert_eq!(frame.last(), Some(&RPC_MESSAGE_END));
    }

    #[test]
    fn display_resize_preserves_unsigned_ticket_and_consumes_complete_reply() {
        let (client_stream, mut server_stream) = UnixStream::pair().unwrap();
        let server = thread::spawn(move || {
            let mut frame = [0u8; 44];
            server_stream.read_exact(&mut frame).unwrap();
            let words = frame.chunks_exact(4).map(|w| i32::from_be_bytes(w.try_into().unwrap())).collect::<Vec<_>>();
            assert_eq!(words, vec![RPC_MESSAGE_START, METHOD_DISPLAY_RESIZE,
                RPC_TYPE_INT32, 2, RPC_TYPE_UINT32, -2, RPC_TYPE_INT32, 900,
                RPC_TYPE_INT32, 700, RPC_MESSAGE_END]);
            let reply = br#"{"sequence":4294967294,"phase":"queued"}"#;
            for word in [RPC_MESSAGE_REPLY, RPC_TYPE_STRING, reply.len() as i32] {
                server_stream.write_all(&word.to_be_bytes()).unwrap();
            }
            server_stream.write_all(reply).unwrap();
            for word in [RPC_MESSAGE_END, RPC_MESSAGE_ACK] {
                server_stream.write_all(&word.to_be_bytes()).unwrap();
            }
            let mut next = [0u8; 12]; server_stream.read_exact(&mut next).unwrap();
            server_stream.write_all(&RPC_MESSAGE_ACK.to_be_bytes()).unwrap();
        });
        let mut client = RpcClient { stream: client_stream };
        assert_eq!(client.display_resize(2, u32::MAX - 1, 900, 700).unwrap(),
            r#"{"sequence":4294967294,"phase":"queued"}"#);
        assert_eq!(client.invoke_get_string(METHOD_GET_STATS).unwrap(), "");
        server.join().unwrap();
    }

    #[test]
    fn string_call_frames_argument_and_decodes_string_reply() {
        let (client_stream, mut server_stream) = UnixStream::pair().unwrap();
        let server = thread::spawn(move || {
            fn read_word(stream: &mut UnixStream) -> i32 {
                let mut word = [0u8; 4];
                stream.read_exact(&mut word).unwrap();
                i32::from_be_bytes(word)
            }
            assert_eq!(read_word(&mut server_stream), RPC_MESSAGE_START);
            assert_eq!(read_word(&mut server_stream), METHOD_OPTICAL_INSERT);
            assert_eq!(read_word(&mut server_stream), RPC_TYPE_STRING);
            let len = read_word(&mut server_stream) as usize;
            let mut value = vec![0u8; len];
            server_stream.read_exact(&mut value).unwrap();
            assert_eq!(read_word(&mut server_stream), RPC_MESSAGE_END);

            let reply = br#"{"ok":true}"#;
            for value in [RPC_MESSAGE_REPLY, RPC_TYPE_STRING, reply.len() as i32] {
                server_stream.write_all(&value.to_be_bytes()).unwrap();
            }
            server_stream.write_all(reply).unwrap();
            for value in [RPC_MESSAGE_END, RPC_MESSAGE_ACK] {
                server_stream.write_all(&value.to_be_bytes()).unwrap();
            }
            String::from_utf8(value).unwrap()
        });

        let mut client = RpcClient {
            stream: client_stream,
        };
        let reply = client
            .invoke_string(METHOD_OPTICAL_INSERT, "/tmp/Mac OS Install.iso")
            .unwrap();
        assert_eq!(reply, r#"{"ok":true}"#);
        assert_eq!(server.join().unwrap(), "/tmp/Mac OS Install.iso");
    }

    #[test]
    fn volume_call_rejects_wrong_id_without_consuming_its_valid_reply() {
        let (client_stream, mut server_stream) = UnixStream::pair().unwrap();
        let server = thread::spawn(move || {
            fn read_word(stream: &mut UnixStream) -> i32 {
                let mut word = [0u8; 4];
                stream.read_exact(&mut word).unwrap();
                i32::from_be_bytes(word)
            }
            fn send_reply(stream: &mut UnixStream, request_id: i32) {
                let reply = format!(r#"{{"ok":true,"request_id":{}}}"#, request_id);
                for value in [RPC_MESSAGE_REPLY, RPC_TYPE_STRING, reply.len() as i32] {
                    stream.write_all(&value.to_be_bytes()).unwrap();
                }
                stream.write_all(reply.as_bytes()).unwrap();
                for value in [RPC_MESSAGE_END, RPC_MESSAGE_ACK] {
                    stream.write_all(&value.to_be_bytes()).unwrap();
                }
            }
            assert_eq!(read_word(&mut server_stream), RPC_MESSAGE_START);
            assert_eq!(read_word(&mut server_stream), METHOD_VOLUME_ATTACH);
            assert_eq!(read_word(&mut server_stream), RPC_TYPE_STRING);
            let len = read_word(&mut server_stream) as usize;
            let mut path = vec![0; len];
            server_stream.read_exact(&mut path).unwrap();
            assert_eq!((read_word(&mut server_stream), read_word(&mut server_stream)),
                       (RPC_TYPE_INT32, 0));
            assert_eq!(read_word(&mut server_stream), RPC_TYPE_INT32);
            let request_id = read_word(&mut server_stream);
            assert_eq!(read_word(&mut server_stream), RPC_MESSAGE_END);
            send_reply(&mut server_stream, request_id + 1);
            send_reply(&mut server_stream, request_id);
        });
        let mut client = RpcClient { stream: client_stream };
        let reply = client.invoke_string_int32(METHOD_VOLUME_ATTACH, "/tmp/a.img", 0).unwrap();
        assert!(serde_json::from_str::<serde_json::Value>(&reply).unwrap()["request_id"]
            .as_i64().unwrap() > 0);
        server.join().unwrap();
    }

    #[test]
    fn volume_call_rejects_non_integer_request_id_types() {
        for malformed in [
            r#"{"request_id":true}"#,
            r#"{"request_id":1.0}"#,
            r#"{"request_id":"1"}"#,
            r#"{"request_id":null}"#,
            r#"{}"#,
        ] {
            let (client_stream, mut server_stream) = UnixStream::pair().unwrap();
            let reply = malformed.as_bytes().to_vec();
            let server = thread::spawn(move || {
                for value in [RPC_MESSAGE_REPLY, RPC_TYPE_STRING, reply.len() as i32] {
                    server_stream.write_all(&value.to_be_bytes()).unwrap();
                }
                server_stream.write_all(&reply).unwrap();
                for value in [RPC_MESSAGE_END, RPC_MESSAGE_ACK] {
                    server_stream.write_all(&value.to_be_bytes()).unwrap();
                }
            });
            let mut client = RpcClient {
                stream: client_stream,
            };
            assert_eq!(
                client.read_string_reply_correlated(Some(1)).unwrap_err(),
                "Volume reply has no correlatable request_id"
            );
            server.join().unwrap();
        }
    }

    #[test]
    fn volume_call_skips_non_positive_ids_before_exact_positive_control() {
        let (client_stream, mut server_stream) = UnixStream::pair().unwrap();
        let server = thread::spawn(move || {
            for request_id in [-1, 0, 1] {
                let reply = format!(r#"{{"request_id":{}}}"#, request_id);
                for value in [RPC_MESSAGE_REPLY, RPC_TYPE_STRING, reply.len() as i32] {
                    server_stream.write_all(&value.to_be_bytes()).unwrap();
                }
                server_stream.write_all(reply.as_bytes()).unwrap();
                for value in [RPC_MESSAGE_END, RPC_MESSAGE_ACK] {
                    server_stream.write_all(&value.to_be_bytes()).unwrap();
                }
            }
        });
        let mut client = RpcClient {
            stream: client_stream,
        };
        let reply = client.read_string_reply_correlated(Some(1)).unwrap();
        assert_eq!(
            serde_json::from_str::<serde_json::Value>(&reply).unwrap()["request_id"],
            1
        );
        server.join().unwrap();
    }

    #[test]
    fn subscribe_events_receives_and_decodes_all_five_console_events() {
        let (client_stream, mut server_stream) = UnixStream::pair().unwrap();
        let payloads = [
            r#"{"event":"close_requested","seq":1}"#,
            r#"{"event":"resize_requested","seq":2,"width":1024,"height":768}"#,
            r#"{"event":"files_dropped","seq":3,"paths":["/tmp/a.dsk","/tmp/b.iso"]}"#,
            r#"{"event":"focus_changed","seq":4,"focused":true}"#,
            r#"{"event":"menu_action","seq":5,"action":"toggle_fullscreen"}"#,
            r#"{"event":"guest_settings_action","seq":6,"kind":"open_section","target":"network"}"#,
            r#"{"event":"guest_settings_action","seq":7,"kind":"set_toggle","target":"audio_mute","value":true}"#,
        ];

        let server = thread::spawn(move || {
            let mut req = [0u8; 12];
            server_stream.read_exact(&mut req).unwrap();
            let words: Vec<i32> = req
                .chunks_exact(4)
                .map(|w| i32::from_be_bytes(w.try_into().unwrap()))
                .collect();
            assert_eq!(
                words,
                vec![RPC_MESSAGE_START, METHOD_SUBSCRIBE_EVENTS, RPC_MESSAGE_END]
            );
            server_stream
                .write_all(&RPC_MESSAGE_ACK.to_be_bytes())
                .unwrap();

            for json in payloads {
                for word in [RPC_MESSAGE_REPLY, RPC_TYPE_STRING, json.len() as i32] {
                    server_stream.write_all(&word.to_be_bytes()).unwrap();
                }
                server_stream.write_all(json.as_bytes()).unwrap();
                for word in [RPC_MESSAGE_END, RPC_MESSAGE_ACK] {
                    server_stream.write_all(&word.to_be_bytes()).unwrap();
                }
            }
        });

        let mut client = RpcClient {
            stream: client_stream,
        };
        client.subscribe_events().unwrap();
        assert_eq!(
            client.read_event().unwrap(),
            ConsoleEvent::CloseRequested { seq: 1 }
        );
        assert_eq!(
            client.read_event().unwrap(),
            ConsoleEvent::ResizeRequested {
                seq: 2,
                width: 1024,
                height: 768
            }
        );
        assert_eq!(
            client.read_event().unwrap(),
            ConsoleEvent::FilesDropped {
                seq: 3,
                paths: vec!["/tmp/a.dsk".to_string(), "/tmp/b.iso".to_string()],
            }
        );
        assert_eq!(
            client.read_event().unwrap(),
            ConsoleEvent::FocusChanged {
                seq: 4,
                focused: true
            }
        );
        assert_eq!(
            client.read_event().unwrap(),
            ConsoleEvent::MenuAction {
                seq: 5,
                action: "toggle_fullscreen".to_string(),
            }
        );
        assert_eq!(
            client.read_event().unwrap(),
            ConsoleEvent::GuestSettingsAction {
                seq: 6,
                kind: "open_section".to_string(),
                target: "network".to_string(),
                value: None,
                value_str: None,
            }
        );
        assert_eq!(
            client.read_event().unwrap(),
            ConsoleEvent::GuestSettingsAction {
                seq: 7,
                kind: "set_toggle".to_string(),
                target: "audio_mute".to_string(),
                value: Some(true),
                value_str: None,
            }
        );
        server.join().unwrap();
    }

    #[test]
    fn sdl3_window_and_audio_control_rpcs_encode_and_parse_wire_frames() {
        let (client_stream, mut server_stream) = UnixStream::pair().unwrap();
        let server = thread::spawn(move || {
            // 1) SET_WINDOW_TITLE
            let mut hdr = [0u8; 16];
            server_stream.read_exact(&mut hdr).unwrap();
            let words: Vec<i32> = hdr.chunks_exact(4).map(|w| i32::from_be_bytes(w.try_into().unwrap())).collect();
            assert_eq!(words[..3], [RPC_MESSAGE_START, METHOD_SET_WINDOW_TITLE, RPC_TYPE_STRING]);
            let len = words[3] as usize;
            let mut title_buf = vec![0u8; len];
            server_stream.read_exact(&mut title_buf).unwrap();
            assert_eq!(title_buf, b"Mac OS 9.2.2 - Finder");
            let mut tail = [0u8; 4];
            server_stream.read_exact(&mut tail).unwrap();
            assert_eq!(i32::from_be_bytes(tail), RPC_MESSAGE_END);
            server_stream.write_all(&RPC_MESSAGE_ACK.to_be_bytes()).unwrap();

            // 2) HOST_AUDIO_QUIET
            let mut q_req = [0u8; 20];
            server_stream.read_exact(&mut q_req).unwrap();
            let q_words: Vec<i32> = q_req.chunks_exact(4).map(|w| i32::from_be_bytes(w.try_into().unwrap())).collect();
            assert_eq!(q_words, [RPC_MESSAGE_START, METHOD_HOST_AUDIO_QUIET, RPC_TYPE_INT32, 1, RPC_MESSAGE_END]);
            server_stream.write_all(&RPC_MESSAGE_ACK.to_be_bytes()).unwrap();

            // 3) GET_WINDOW_FRAME
            let mut g_req = [0u8; 12];
            server_stream.read_exact(&mut g_req).unwrap();
            let g_words: Vec<i32> = g_req.chunks_exact(4).map(|w| i32::from_be_bytes(w.try_into().unwrap())).collect();
            assert_eq!(g_words, [RPC_MESSAGE_START, METHOD_GET_WINDOW_FRAME, RPC_MESSAGE_END]);
            let frame_json = r#"{"x":120,"y":80,"width":1024,"height":768,"position_valid":true,"fullscreen":false}"#;
            for w in [RPC_MESSAGE_REPLY, RPC_TYPE_STRING, frame_json.len() as i32] {
                server_stream.write_all(&w.to_be_bytes()).unwrap();
            }
            server_stream.write_all(frame_json.as_bytes()).unwrap();
            for w in [RPC_MESSAGE_END, RPC_MESSAGE_ACK] {
                server_stream.write_all(&w.to_be_bytes()).unwrap();
            }

            // 4) SET_WINDOW_FRAME
            let mut sf_req = [0u8; 52];
            server_stream.read_exact(&mut sf_req).unwrap();
            let sf_words: Vec<i32> = sf_req.chunks_exact(4).map(|w| i32::from_be_bytes(w.try_into().unwrap())).collect();
            assert_eq!(
                sf_words,
                [
                    RPC_MESSAGE_START,
                    METHOD_SET_WINDOW_FRAME,
                    RPC_TYPE_INT32, 120,
                    RPC_TYPE_INT32, 80,
                    RPC_TYPE_INT32, 1024,
                    RPC_TYPE_INT32, 768,
                    RPC_TYPE_INT32, 1,
                    RPC_MESSAGE_END,
                ]
            );
            server_stream.write_all(&RPC_MESSAGE_ACK.to_be_bytes()).unwrap();

            // 5) SET_FULLSCREEN(None -> -1)
            let mut fs_req = [0u8; 20];
            server_stream.read_exact(&mut fs_req).unwrap();
            let fs_words: Vec<i32> = fs_req.chunks_exact(4).map(|w| i32::from_be_bytes(w.try_into().unwrap())).collect();
            assert_eq!(fs_words, [RPC_MESSAGE_START, METHOD_SET_FULLSCREEN, RPC_TYPE_INT32, -1, RPC_MESSAGE_END]);
            server_stream.write_all(&RPC_MESSAGE_ACK.to_be_bytes()).unwrap();
        });

        let mut client = RpcClient {
            stream: client_stream,
        };
        client.set_window_title("Mac OS 9.2.2 - Finder").unwrap();
        client.set_host_audio_quiet(true).unwrap();
        assert_eq!(
            client.get_window_frame().unwrap(),
            WindowFrame {
                x: 120,
                y: 80,
                width: 1024,
                height: 768,
                position_valid: true,
                fullscreen: false,
                display_width: None,
                display_height: None,
            }
        );
        client.set_window_frame(120, 80, 1024, 768, true).unwrap();
        client.set_fullscreen(None).unwrap();
        server.join().unwrap();
    }

    #[test]
    fn window_frame_deserializes_optional_display_bounds() {
        let with_display: WindowFrame = serde_json::from_str(
            r#"{"x":0,"y":78,"width":1710,"height":1034,"position_valid":true,"fullscreen":true,"display_width":1710,"display_height":1034}"#,
        )
        .unwrap();
        assert_eq!(with_display.display_width, Some(1710));
        assert_eq!(with_display.display_height, Some(1034));

        let legacy: WindowFrame = serde_json::from_str(
            r#"{"x":0,"y":0,"width":800,"height":600,"position_valid":false,"fullscreen":false}"#,
        )
        .unwrap();
        assert_eq!(legacy.display_width, None);
        assert_eq!(legacy.display_height, None);
    }

    #[test]
    fn read_event_or_timeout_yields_none_on_idle_timeout_then_reads_next_event() {
        let (client_stream, mut server_stream) = UnixStream::pair().unwrap();
        let mut client = RpcClient {
            stream: client_stream,
        };
        client.set_read_timeout(Some(Duration::from_millis(25)));
        assert_eq!(client.read_event_or_timeout().unwrap(), None);

        let json = r#"{"event":"close_requested","seq":9}"#;
        for w in [RPC_MESSAGE_REPLY, RPC_TYPE_STRING, json.len() as i32] {
            server_stream.write_all(&w.to_be_bytes()).unwrap();
        }
        server_stream.write_all(json.as_bytes()).unwrap();
        for w in [RPC_MESSAGE_END, RPC_MESSAGE_ACK] {
            server_stream.write_all(&w.to_be_bytes()).unwrap();
        }

        assert_eq!(
            client.read_event_or_timeout().unwrap(),
            Some(ConsoleEvent::CloseRequested { seq: 9 })
        );
    }

    #[test]
    fn sync_chrome_and_raise_window_encode_methods_54_and_55() {
        let (client_stream, mut server_stream) = UnixStream::pair().unwrap();
        let server = thread::spawn(move || {
            let mut read_str_req = |expected_method: i32, expected_payload: &[u8]| {
                let mut hdr = [0u8; 16];
                server_stream.read_exact(&mut hdr).unwrap();
                let words: Vec<i32> = hdr
                    .chunks_exact(4)
                    .map(|w| i32::from_be_bytes(w.try_into().unwrap()))
                    .collect();
                assert_eq!(words[..3], [RPC_MESSAGE_START, expected_method, RPC_TYPE_STRING]);
                let len = words[3] as usize;
                let mut body = vec![0u8; len];
                server_stream.read_exact(&mut body).unwrap();
                assert_eq!(body, expected_payload);
                let mut tail = [0u8; 4];
                server_stream.read_exact(&mut tail).unwrap();
                assert_eq!(i32::from_be_bytes(tail), RPC_MESSAGE_END);
                server_stream.write_all(&RPC_MESSAGE_ACK.to_be_bytes()).unwrap();
            };

            read_str_req(METHOD_SYNC_CHROME, br#"{"resolution_locked":true}"#);
            read_str_req(METHOD_RAISE_WINDOW, b"xdg-token-42");
            read_str_req(METHOD_RAISE_WINDOW, b"");
        });

        let mut client = RpcClient {
            stream: client_stream,
        };
        client.sync_chrome(r#"{"resolution_locked":true}"#).unwrap();
        client.raise_window(Some("xdg-token-42")).unwrap();
        client.raise_window(None).unwrap();
        server.join().unwrap();
    }

    #[test]
    fn sdl3_input_rpcs_encode_methods_56_to_58_and_validate_bounds() {
        let (client_stream, mut server_stream) = UnixStream::pair().unwrap();
        let server = thread::spawn(move || {
            let mut read_pair = |expected_method: i32, expected_first: i32, expected_second: i32| {
                let mut req = [0u8; 28];
                server_stream.read_exact(&mut req).unwrap();
                let words: Vec<i32> = req
                    .chunks_exact(4)
                    .map(|w| i32::from_be_bytes(w.try_into().unwrap()))
                    .collect();
                assert_eq!(
                    words,
                    [
                        RPC_MESSAGE_START,
                        expected_method,
                        RPC_TYPE_INT32,
                        expected_first,
                        RPC_TYPE_INT32,
                        expected_second,
                        RPC_MESSAGE_END,
                    ]
                );
                server_stream.write_all(&RPC_MESSAGE_ACK.to_be_bytes()).unwrap();
            };

            read_pair(METHOD_INPUT_POINTER, 320, 240);
            read_pair(METHOD_INPUT_BUTTON, 0, 1);
            read_pair(METHOD_INPUT_BUTTON, 2, 0);
            read_pair(METHOD_INPUT_KEY, 0x37, 1);
            read_pair(METHOD_INPUT_KEY, 0x00, 0);
        });

        let mut client = RpcClient {
            stream: client_stream,
        };
        assert!(client.input_pointer(-1, 0).is_err());
        assert!(client.input_pointer(0, -1).is_err());
        assert!(client.input_pointer(4097, 0).is_err());
        assert!(client.input_pointer(0, 4097).is_err());
        assert!(client.input_button(-1, true).is_err());
        assert!(client.input_button(3, false).is_err());
        assert!(client.input_key(-1, true).is_err());
        assert!(client.input_key(0x80, false).is_err());
        client.input_pointer(320, 240).unwrap();
        client.input_button(0, true).unwrap();
        client.input_button(2, false).unwrap();
        client.input_key(0x37, true).unwrap();
        client.input_key(0x00, false).unwrap();
        server.join().unwrap();
    }

    #[test]
    fn sleep_state_event_and_rpcs_encode_and_parse() {
        let parsed: ConsoleEvent =
            serde_json::from_str(r#"{"event":"sleep_state","seq":7,"sleeping":true}"#).unwrap();
        assert_eq!(parsed, ConsoleEvent::SleepState { seq: 7, sleeping: true });
        let parsed_hibernate: ConsoleEvent =
            serde_json::from_str(r#"{"event":"hibernate_requested","seq":8}"#).unwrap();
        assert_eq!(parsed_hibernate, ConsoleEvent::HibernateRequested { seq: 8 });
        let parsed_ready: ConsoleEvent =
            serde_json::from_str(r#"{"event":"guest_ready","seq":9,"ticks":2400}"#).unwrap();
        assert_eq!(parsed_ready, ConsoleEvent::GuestReady { seq: 9, ticks: 2400 });
        let parsed_gt: ConsoleEvent = serde_json::from_str(
            r#"{"event":"guest_tools_installed","seq":10,"disc":7,"cert":true,"tz":false}"#,
        )
        .unwrap();
        assert_eq!(
            parsed_gt,
            ConsoleEvent::GuestToolsInstalled {
                seq: 10,
                disc: 7,
                cert: true,
                tz: false,
            }
        );

        let (client_stream, mut server_stream) = UnixStream::pair().unwrap();
        let server = thread::spawn(move || {
            let mut head = [0u8; 24];
            server_stream.read_exact(&mut head).unwrap();
            let words: Vec<i32> = head
                .chunks_exact(4)
                .map(|w| i32::from_be_bytes(w.try_into().unwrap()))
                .collect();
            assert_eq!(
                words[..5],
                [RPC_MESSAGE_START, METHOD_SET_VM_SLEEP, RPC_TYPE_INT32, 1, RPC_TYPE_STRING]
            );
            let len = words[5] as usize;
            let mut reason = vec![0u8; len];
            server_stream.read_exact(&mut reason).unwrap();
            assert_eq!(reason, b"ui-sleep");
            let mut tail = [0u8; 4];
            server_stream.read_exact(&mut tail).unwrap();
            assert_eq!(i32::from_be_bytes(tail), RPC_MESSAGE_END);

            let reply = br#"{"ok":true,"sleeping":true}"#;
            for w in [
                RPC_MESSAGE_REPLY,
                RPC_TYPE_STRING,
                reply.len() as i32,
            ] {
                server_stream.write_all(&w.to_be_bytes()).unwrap();
            }
            server_stream.write_all(reply).unwrap();
            for w in [RPC_MESSAGE_END, RPC_MESSAGE_ACK] {
                server_stream.write_all(&w.to_be_bytes()).unwrap();
            }

            let mut get_req = [0u8; 12];
            server_stream.read_exact(&mut get_req).unwrap();
            let get_words: Vec<i32> = get_req
                .chunks_exact(4)
                .map(|w| i32::from_be_bytes(w.try_into().unwrap()))
                .collect();
            assert_eq!(
                get_words,
                [RPC_MESSAGE_START, METHOD_GET_VM_SLEEP, RPC_MESSAGE_END]
            );
            let get_reply = br#"{"sleeping":false}"#;
            for w in [
                RPC_MESSAGE_REPLY,
                RPC_TYPE_STRING,
                get_reply.len() as i32,
            ] {
                server_stream.write_all(&w.to_be_bytes()).unwrap();
            }
            server_stream.write_all(get_reply).unwrap();
            for w in [RPC_MESSAGE_END, RPC_MESSAGE_ACK] {
                server_stream.write_all(&w.to_be_bytes()).unwrap();
            }
        });

        let mut client = RpcClient {
            stream: client_stream,
        };
        assert_eq!(client.set_vm_sleep(true, Some("ui-sleep")).unwrap(), true);
        assert_eq!(client.get_vm_sleep().unwrap(), false);
        server.join().unwrap();
    }

    #[test]
    fn set_and_get_seamless_encode_methods_67_and_68() {
        let (client_stream, mut server_stream) = UnixStream::pair().unwrap();
        let server = thread::spawn(move || {
            let send_str_reply = |s: &mut UnixStream, reply: &[u8]| {
                for w in [RPC_MESSAGE_REPLY, RPC_TYPE_STRING, reply.len() as i32] {
                    s.write_all(&w.to_be_bytes()).unwrap();
                }
                s.write_all(reply).unwrap();
                for w in [RPC_MESSAGE_END, RPC_MESSAGE_ACK] {
                    s.write_all(&w.to_be_bytes()).unwrap();
                }
            };

            let mut set_req = [0u8; 20];
            server_stream.read_exact(&mut set_req).unwrap();
            let set_words: Vec<i32> = set_req
                .chunks_exact(4)
                .map(|w| i32::from_be_bytes(w.try_into().unwrap()))
                .collect();
            assert_eq!(
                set_words,
                [RPC_MESSAGE_START, METHOD_SET_SEAMLESS, RPC_TYPE_INT32, 1, RPC_MESSAGE_END]
            );
            send_str_reply(&mut server_stream, br#"{"ok":true,"seamless":true}"#);

            let mut get_req = [0u8; 12];
            server_stream.read_exact(&mut get_req).unwrap();
            let get_words: Vec<i32> = get_req
                .chunks_exact(4)
                .map(|w| i32::from_be_bytes(w.try_into().unwrap()))
                .collect();
            assert_eq!(get_words, [RPC_MESSAGE_START, METHOD_GET_SEAMLESS, RPC_MESSAGE_END]);
            send_str_reply(&mut server_stream, br#"{"seamless":true}"#);

            let mut fail_req = [0u8; 20];
            server_stream.read_exact(&mut fail_req).unwrap();
            let fail_words: Vec<i32> = fail_req
                .chunks_exact(4)
                .map(|w| i32::from_be_bytes(w.try_into().unwrap()))
                .collect();
            assert_eq!(
                fail_words,
                [RPC_MESSAGE_START, METHOD_SET_SEAMLESS, RPC_TYPE_INT32, 0, RPC_MESSAGE_END]
            );
            send_str_reply(&mut server_stream, br#"{"ok":false,"seamless":true}"#);
        });

        let mut client = RpcClient {
            stream: client_stream,
        };
        assert_eq!(client.set_seamless(Some(true)).unwrap(), true);
        assert_eq!(client.get_seamless().unwrap(), true);
        let err = client.set_seamless(Some(false)).unwrap_err();
        assert!(err.contains("Seamless mode transition failed"), "got: {err}");
        server.join().unwrap();

        let (client_stream2, mut server_stream2) = UnixStream::pair().unwrap();
        let server2 = thread::spawn(move || {
            let mut get_req = [0u8; 12];
            server_stream2.read_exact(&mut get_req).unwrap();
            for w in [RPC_MESSAGE_REPLY, RPC_TYPE_STRING, 2] {
                server_stream2.write_all(&w.to_be_bytes()).unwrap();
            }
            server_stream2.write_all(b"{}").unwrap();
            for w in [RPC_MESSAGE_END, RPC_MESSAGE_ACK] {
                server_stream2.write_all(&w.to_be_bytes()).unwrap();
            }
        });
        let mut client2 = RpcClient {
            stream: client_stream2,
        };
        let schema_err = client2.get_seamless().unwrap_err();
        assert!(schema_err.contains("missing 'seamless' bool"), "got: {schema_err}");
        server2.join().unwrap();
    }

    #[test]
    fn set_and_get_media_capture_encode_methods_69_and_70() {
        let (client_stream, mut server_stream) = UnixStream::pair().unwrap();
        let server = thread::spawn(move || {
            let read_i32 = |s: &mut UnixStream| -> i32 {
                let mut buf = [0u8; 4];
                s.read_exact(&mut buf).unwrap();
                i32::from_be_bytes(buf)
            };
            let read_str = |s: &mut UnixStream| -> String {
                assert_eq!(read_i32(s), RPC_TYPE_STRING);
                let len = read_i32(s) as usize;
                let mut bytes = vec![0u8; len];
                s.read_exact(&mut bytes).unwrap();
                String::from_utf8(bytes).unwrap()
            };
            let send_str_reply = |s: &mut UnixStream, reply: &[u8]| {
                for w in [RPC_MESSAGE_REPLY, RPC_TYPE_STRING, reply.len() as i32] {
                    s.write_all(&w.to_be_bytes()).unwrap();
                }
                s.write_all(reply).unwrap();
                for w in [RPC_MESSAGE_END, RPC_MESSAGE_ACK] {
                    s.write_all(&w.to_be_bytes()).unwrap();
                }
            };

            assert_eq!(read_i32(&mut server_stream), RPC_MESSAGE_START);
            assert_eq!(read_i32(&mut server_stream), METHOD_SET_MEDIA_CAPTURE);
            assert_eq!(read_i32(&mut server_stream), RPC_TYPE_INT32);
            assert_eq!(read_i32(&mut server_stream), 1);
            assert_eq!(read_str(&mut server_stream), "USB Mic");
            assert_eq!(read_i32(&mut server_stream), RPC_TYPE_INT32);
            assert_eq!(read_i32(&mut server_stream), 0);
            assert_eq!(read_str(&mut server_stream), "");
            assert_eq!(read_i32(&mut server_stream), RPC_MESSAGE_END);
            send_str_reply(
                &mut server_stream,
                br#"{"ok":true,"mic_enabled":true,"mic_active":false,"mic_device":"USB Mic","camera_enabled":true,"camera_active":false,"camera_device":"__test_pattern__","restart_required":false}"#,
            );

            assert_eq!(read_i32(&mut server_stream), RPC_MESSAGE_START);
            assert_eq!(read_i32(&mut server_stream), METHOD_GET_MEDIA_CAPTURE);
            assert_eq!(read_i32(&mut server_stream), RPC_MESSAGE_END);
            send_str_reply(
                &mut server_stream,
                br#"{"mic_enabled":true,"mic_active":true,"mic_device":"USB Mic","camera_enabled":true,"camera_active":true,"camera_device":"__test_pattern__","restart_required":false}"#,
            );
        });

        let mut client = RpcClient {
            stream: client_stream,
        };
        let set_status = client.set_media_capture(true, "USB Mic", false, "").unwrap();
        assert_eq!(
            set_status,
            MediaCaptureStatus {
                mic_enabled: true,
                mic_active: false,
                mic_device: "USB Mic".to_string(),
                camera_enabled: true,
                camera_active: false,
                camera_device: "__test_pattern__".to_string(),
                restart_required: false,
            }
        );
        let get_status = client.get_media_capture().unwrap();
        assert!(get_status.mic_active);
        assert!(get_status.camera_active);
        assert_eq!(get_status.mic_device, "USB Mic");
        assert_eq!(get_status.camera_device, "__test_pattern__");
        server.join().unwrap();

        let omitted: MediaCaptureStatus = serde_json::from_str(
            r#"{"mic_enabled":false,"mic_active":false,"mic_device":"","camera_enabled":true,"camera_device":"FaceTime"}"#,
        )
        .unwrap();
        assert!(!omitted.camera_active);
        assert!(!omitted.restart_required);
    }

    #[test]
    fn save_snapshot_rpc_frames_method_62_and_parses_ok_and_error_replies() {
        let (client_stream, mut server_stream) = UnixStream::pair().unwrap();
        let server = thread::spawn(move || {
            let mut expect_call = |expected_dir: &[u8], expected_mode: i32, reply: &[u8]| {
                let mut hdr = [0u8; 16];
                server_stream.read_exact(&mut hdr).unwrap();
                let words: Vec<i32> = hdr
                    .chunks_exact(4)
                    .map(|w| i32::from_be_bytes(w.try_into().unwrap()))
                    .collect();
                assert_eq!(
                    words[..3],
                    [RPC_MESSAGE_START, METHOD_SAVE_SNAPSHOT, RPC_TYPE_STRING]
                );
                let len = words[3] as usize;
                let mut dir = vec![0u8; len];
                server_stream.read_exact(&mut dir).unwrap();
                assert_eq!(dir, expected_dir);

                let mut tail = [0u8; 12];
                server_stream.read_exact(&mut tail).unwrap();
                let tail_words: Vec<i32> = tail
                    .chunks_exact(4)
                    .map(|w| i32::from_be_bytes(w.try_into().unwrap()))
                    .collect();
                assert_eq!(
                    tail_words,
                    [RPC_TYPE_INT32, expected_mode, RPC_MESSAGE_END]
                );

                for w in [RPC_MESSAGE_REPLY, RPC_TYPE_STRING, reply.len() as i32] {
                    server_stream.write_all(&w.to_be_bytes()).unwrap();
                }
                server_stream.write_all(reply).unwrap();
                for w in [RPC_MESSAGE_END, RPC_MESSAGE_ACK] {
                    server_stream.write_all(&w.to_be_bytes()).unwrap();
                }
            };

            expect_call(
                b"/tmp/mac/snapshots/snap-1",
                0,
                br#"{"ok":true,"path":"/tmp/mac/snapshots/snap-1","snapshot_uuid":"11111111-2222-4333-8444-555555555555","snapshot_digest":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}"#,
            );
            expect_call(
                b"/tmp/mac/snapshots/snap-2",
                1,
                br#"{"ok":false,"error":"cannot park guest CPU"}"#,
            );
            // Confirm connection stays synchronized after an error reply.
            let mut ping = [0u8; 12];
            server_stream.read_exact(&mut ping).unwrap();
            let ping_words: Vec<i32> = ping
                .chunks_exact(4)
                .map(|w| i32::from_be_bytes(w.try_into().unwrap()))
                .collect();
            assert_eq!(ping_words, [RPC_MESSAGE_START, METHOD_GET_STATS, RPC_MESSAGE_END]);
            server_stream.write_all(&RPC_MESSAGE_ACK.to_be_bytes()).unwrap();
        });

        let mut client = RpcClient {
            stream: client_stream,
        };
        let reply = client.save_snapshot("/tmp/mac/snapshots/snap-1", 0).unwrap();
        assert_eq!(
            reply,
            SaveSnapshotReply {
                path: "/tmp/mac/snapshots/snap-1".to_string(),
                snapshot_uuid: "11111111-2222-4333-8444-555555555555".to_string(),
                snapshot_digest: "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
                    .to_string(),
            }
        );
        let err = client
            .save_snapshot("/tmp/mac/snapshots/snap-2", 1)
            .unwrap_err();
        assert_eq!(err, "cannot park guest CPU");
        assert_eq!(client.invoke_get_string(METHOD_GET_STATS).unwrap(), "");
        server.join().unwrap();
    }

    #[test]
    fn extfs_live_root_rpc_methods_roundtrip_and_surface_busy_errors() {
        let (client_stream, mut server_stream) = UnixStream::pair().unwrap();
        let server = thread::spawn(move || {
            let read_i32 = |s: &mut UnixStream| {
                let mut b = [0u8; 4];
                s.read_exact(&mut b).unwrap();
                i32::from_be_bytes(b)
            };
            let read_str = |s: &mut UnixStream| {
                assert_eq!(read_i32(s), RPC_TYPE_STRING);
                let len = read_i32(s) as usize;
                let mut buf = vec![0u8; len];
                s.read_exact(&mut buf).unwrap();
                String::from_utf8(buf).unwrap()
            };
            let send_str_reply = |s: &mut UnixStream, reply: &[u8]| {
                for w in [RPC_MESSAGE_REPLY, RPC_TYPE_STRING, reply.len() as i32] {
                    s.write_all(&w.to_be_bytes()).unwrap();
                }
                s.write_all(reply).unwrap();
                for w in [RPC_MESSAGE_END, RPC_MESSAGE_ACK] {
                    s.write_all(&w.to_be_bytes()).unwrap();
                }
            };

            assert_eq!(read_i32(&mut server_stream), RPC_MESSAGE_START);
            assert_eq!(read_i32(&mut server_stream), METHOD_EXTFS_ADD_ROOT);
            assert_eq!(read_str(&mut server_stream), "/tmp/docs");
            assert_eq!(read_str(&mut server_stream), "Docs");
            assert_eq!(read_i32(&mut server_stream), RPC_TYPE_INT32);
            assert_eq!(read_i32(&mut server_stream), 1);
            assert_eq!(read_i32(&mut server_stream), RPC_MESSAGE_END);
            send_str_reply(
                &mut server_stream,
                br#"{"ok":true,"cnid":21,"name":"Docs","path":"/tmp/docs","read_only":true,"mounted":true,"error":""}"#,
            );

            assert_eq!(read_i32(&mut server_stream), RPC_MESSAGE_START);
            assert_eq!(read_i32(&mut server_stream), METHOD_EXTFS_LIST_ROOTS);
            assert_eq!(read_i32(&mut server_stream), RPC_MESSAGE_END);
            send_str_reply(
                &mut server_stream,
                br#"{"mounted":true,"virtual_root":true,"primary":"","roots":[{"cnid":21,"name":"Docs","path":"/tmp/docs","read_only":true,"open_handles":0}]}"#,
            );

            assert_eq!(read_i32(&mut server_stream), RPC_MESSAGE_START);
            assert_eq!(read_i32(&mut server_stream), METHOD_EXTFS_REMOVE_ROOT);
            assert_eq!(read_str(&mut server_stream), "/tmp/docs");
            assert_eq!(read_i32(&mut server_stream), RPC_MESSAGE_END);
            send_str_reply(
                &mut server_stream,
                br#"{"ok":false,"cnid":0,"error":"Close open files in this shared folder before removing it."}"#,
            );
        });

        let mut client = RpcClient {
            stream: client_stream,
        };
        let added = client.extfs_add_root("/tmp/docs", "Docs", true).unwrap();
        assert_eq!(added.cnid, 21);
        assert!(added.read_only);
        assert!(added.mounted);
        let listed = client.extfs_list_roots().unwrap();
        assert!(listed.mounted && listed.virtual_root);
        assert_eq!(listed.roots.len(), 1);
        let remove_err = client.extfs_remove_root("/tmp/docs").unwrap_err();
        assert!(remove_err.contains("open files"));
        server.join().unwrap();
    }

    #[test]
    fn read_string_rejects_negative_and_oversized_lengths() {
        let (client_stream, mut server_stream) = UnixStream::pair().unwrap();
        let mut client = RpcClient {
            stream: client_stream,
        };

        for bad_len in [-1i32, i32::MIN, (super::MAX_RPC_STRING_BYTES + 1) as i32] {
            server_stream.write_all(&bad_len.to_be_bytes()).unwrap();
            let err = client.read_string().unwrap_err();
            assert!(
                err.contains("out of bounds") || err.contains("too large") || err.contains("negative"),
                "unexpected error for bad_len={bad_len}: {err}"
            );
        }

        // Zero-length and valid UTF-8 strings still decode cleanly.
        server_stream.write_all(&0i32.to_be_bytes()).unwrap();
        assert_eq!(client.read_string().unwrap(), "");

        let payload = b"hello-rpc";
        server_stream
            .write_all(&(payload.len() as i32).to_be_bytes())
            .unwrap();
        server_stream.write_all(payload).unwrap();
        assert_eq!(client.read_string().unwrap(), "hello-rpc");
    }

    #[test]
    fn invoke_read_memory_rejects_negative_and_oversized_counts() {
        for bad_count in [-1i32, i32::MIN, (super::MAX_RPC_ARRAY_BYTES + 1) as i32] {
            let (client_stream, mut server_stream) = UnixStream::pair().unwrap();
            let server = thread::spawn(move || {
                let mut req = [0u8; 28];
                server_stream.read_exact(&mut req).unwrap();
                for word in [
                    RPC_MESSAGE_REPLY,
                    RPC_TYPE_ARRAY,
                    -2000, // RPC_TYPE_CHAR
                    bad_count,
                ] {
                    server_stream.write_all(&word.to_be_bytes()).unwrap();
                }
            });

            let mut client = RpcClient {
                stream: client_stream,
            };
            let err = client.invoke_read_memory(0x1000, 16).unwrap_err();
            assert!(
                err.contains("out of bounds") || err.contains("too large") || err.contains("negative"),
                "unexpected error for bad_count={bad_count}: {err}"
            );
            server.join().unwrap();
        }
    }

    #[test]
    fn hang_state_console_event_roundtrips_and_set_cpu_speed_validates_bounds() {
        let json = r#"{"event":"hang_state","seq":42,"hanging":true,"reason":"masked_dec_10s"}"#;
        let parsed: ConsoleEvent = serde_json::from_str(json).unwrap();
        assert_eq!(
            parsed,
            ConsoleEvent::HangState {
                seq: 42,
                hanging: true,
                reason: "masked_dec_10s".to_string(),
            }
        );
        let back = serde_json::to_string(&parsed).unwrap();
        let reparsed: ConsoleEvent = serde_json::from_str(&back).unwrap();
        assert_eq!(reparsed, parsed);

        let cleared: ConsoleEvent =
            serde_json::from_str(r#"{"event":"hang_state","seq":43,"hanging":false}"#).unwrap();
        assert_eq!(
            cleared,
            ConsoleEvent::HangState {
                seq: 43,
                hanging: false,
                reason: String::new(),
            }
        );

        let user_mouse: ConsoleEvent =
            serde_json::from_str(r#"{"event":"user_input_observed","seq":44,"kind":"mouse"}"#)
                .unwrap();
        assert_eq!(
            user_mouse,
            ConsoleEvent::UserInputObserved {
                seq: 44,
                kind: Some("mouse".to_string()),
            }
        );
        let user_mouse_back = serde_json::to_string(&user_mouse).unwrap();
        assert_eq!(
            serde_json::from_str::<ConsoleEvent>(&user_mouse_back).unwrap(),
            user_mouse
        );

        let user_default_kind: ConsoleEvent =
            serde_json::from_str(r#"{"event":"user_input_observed","seq":45}"#).unwrap();
        assert_eq!(
            user_default_kind,
            ConsoleEvent::UserInputObserved { seq: 45, kind: None }
        );
        let user_default_back = serde_json::to_string(&user_default_kind).unwrap();
        assert_eq!(
            serde_json::from_str::<ConsoleEvent>(&user_default_back).unwrap(),
            user_default_kind
        );

        let (client_stream, mut server_stream) = UnixStream::pair().unwrap();
        let server = thread::spawn(move || {
            let read_i32 = |s: &mut UnixStream| {
                let mut b = [0u8; 4];
                s.read_exact(&mut b).unwrap();
                i32::from_be_bytes(b)
            };
            assert_eq!(read_i32(&mut server_stream), RPC_MESSAGE_START);
            assert_eq!(read_i32(&mut server_stream), METHOD_SET_CPU_SPEED);
            assert_eq!(read_i32(&mut server_stream), RPC_TYPE_INT32);
            assert_eq!(read_i32(&mut server_stream), 25);
            assert_eq!(read_i32(&mut server_stream), RPC_MESSAGE_END);
            server_stream.write_all(&RPC_MESSAGE_ACK.to_be_bytes()).unwrap();
        });
        let mut client = RpcClient {
            stream: client_stream,
        };
        assert!(client.set_cpu_speed(0).is_err());
        assert!(client.set_cpu_speed(101).is_err());
        assert!(client.set_cpu_speed(-5).is_err());
        client.set_cpu_speed(25).unwrap();
        server.join().unwrap();
    }

    #[test]
    fn ui_snapshot_typed_wrapper_handles_options_nonce_unavailable_and_timeout() {
        let (client_stream, mut server_stream) = UnixStream::pair().unwrap();
        let server = thread::spawn(move || {
            let read_i32 = |s: &mut UnixStream| -> i32 {
                let mut b = [0u8; 4];
                s.read_exact(&mut b).unwrap();
                i32::from_be_bytes(b)
            };
            let send_str_reply = |s: &mut UnixStream, reply: &[u8]| {
                for w in [RPC_MESSAGE_REPLY, RPC_TYPE_STRING, reply.len() as i32] {
                    s.write_all(&w.to_be_bytes()).unwrap();
                }
                s.write_all(reply).unwrap();
                for w in [RPC_MESSAGE_END, RPC_MESSAGE_ACK] {
                    s.write_all(&w.to_be_bytes()).unwrap();
                }
            };

            // 1. Zero-arg plain ui_snapshot
            assert_eq!(read_i32(&mut server_stream), RPC_MESSAGE_START);
            assert_eq!(read_i32(&mut server_stream), METHOD_UI_SNAPSHOT);
            assert_eq!(read_i32(&mut server_stream), RPC_MESSAGE_END);
            send_str_reply(
                &mut server_stream,
                br#"{"schemaVersion":1,"nonce":"rpc-1","windows":[]}"#,
            );

            // 2. Optioned foreground-v1 with nonce
            assert_eq!(read_i32(&mut server_stream), RPC_MESSAGE_START);
            assert_eq!(read_i32(&mut server_stream), METHOD_UI_SNAPSHOT);
            assert_eq!(read_i32(&mut server_stream), RPC_TYPE_STRING);
            let len = read_i32(&mut server_stream) as usize;
            let mut arg = vec![0u8; len];
            server_stream.read_exact(&mut arg).unwrap();
            assert_eq!(read_i32(&mut server_stream), RPC_MESSAGE_END);
            let req_json: serde_json::Value = serde_json::from_slice(&arg).unwrap();
            assert_eq!(req_json["nonce"], "fg-9");
            assert_eq!(req_json["ownership"], "foreground-v1");
            assert_eq!(req_json["dialogText"], "static-v1");
            send_str_reply(
                &mut server_stream,
                br#"{"schemaVersion":1,"nonce":"fg-9","uiOwnership":{"status":"QUALIFIED"}}"#,
            );

            // 3. Nonce mismatch refusal
            assert_eq!(read_i32(&mut server_stream), RPC_MESSAGE_START);
            assert_eq!(read_i32(&mut server_stream), METHOD_UI_SNAPSHOT);
            assert_eq!(read_i32(&mut server_stream), RPC_TYPE_STRING);
            let len2 = read_i32(&mut server_stream) as usize;
            let mut arg2 = vec![0u8; len2];
            server_stream.read_exact(&mut arg2).unwrap();
            assert_eq!(read_i32(&mut server_stream), RPC_MESSAGE_END);
            send_str_reply(&mut server_stream, br#"{"schemaVersion":1,"nonce":"stale"}"#);

            // 4. snapshotStatus: UNAVAILABLE refusal
            assert_eq!(read_i32(&mut server_stream), RPC_MESSAGE_START);
            assert_eq!(read_i32(&mut server_stream), METHOD_UI_SNAPSHOT);
            assert_eq!(read_i32(&mut server_stream), RPC_TYPE_STRING);
            let len3 = read_i32(&mut server_stream) as usize;
            let mut arg3 = vec![0u8; len3];
            server_stream.read_exact(&mut arg3).unwrap();
            assert_eq!(read_i32(&mut server_stream), RPC_MESSAGE_END);
            send_str_reply(
                &mut server_stream,
                br#"{"schemaVersion":1,"nonce":"cen-1","snapshotStatus":"UNAVAILABLE","snapshotReason":"guest-read-refused"}"#,
            );
        });

        let mut client = RpcClient {
            stream: client_stream,
        };
        assert!(client
            .ui_snapshot(UiSnapshotOptions {
                processes: Some("census-v1".to_string()),
                ownership: Some("foreground-v1".to_string()),
                ..Default::default()
            })
            .is_err());
        assert!(client
            .ui_snapshot(UiSnapshotOptions {
                dialog_text: Some("static-v1".to_string()),
                ..Default::default()
            })
            .is_err());

        let plain = client.ui_snapshot(UiSnapshotOptions::default()).unwrap();
        assert_eq!(plain.schema_version, Some(1));
        assert_eq!(plain.nonce.as_deref(), Some("rpc-1"));

        let fg = client
            .ui_snapshot(UiSnapshotOptions {
                nonce: Some("fg-9".to_string()),
                ownership: Some("foreground-v1".to_string()),
                dialog_text: Some("static-v1".to_string()),
                ..Default::default()
            })
            .unwrap();
        assert_eq!(fg.nonce.as_deref(), Some("fg-9"));

        let mismatch = client
            .ui_snapshot(UiSnapshotOptions {
                nonce: Some("fresh-1".to_string()),
                ..Default::default()
            })
            .unwrap_err();
        assert!(matches!(mismatch, RpcReadError::Refused(_)));

        let unavail = client
            .ui_snapshot(UiSnapshotOptions {
                nonce: Some("cen-1".to_string()),
                processes: Some("census-v1".to_string()),
                ..Default::default()
            })
            .unwrap_err();
        assert!(matches!(
            unavail,
            RpcReadError::Unavailable { ref reason, .. } if reason == "guest-read-refused"
        ));
        server.join().unwrap();

        // 5. Timeout maps to RpcReadError::Timeout, never empty success.
        let (timeout_client, _timeout_server) = UnixStream::pair().unwrap();
        timeout_client
            .set_read_timeout(Some(Duration::from_millis(20)))
            .unwrap();
        let mut timed = RpcClient {
            stream: timeout_client,
        };
        let timeout_err = timed.ui_snapshot(UiSnapshotOptions::default()).unwrap_err();
        assert!(matches!(timeout_err, RpcReadError::Timeout(_)));
    }

    /// The engine holds a foreground or census request for up to 3.5 s.
    #[test]
    fn ui_snapshot_outwaits_an_engine_that_is_waiting_for_the_guest() {
        for options in [
            UiSnapshotOptions { ownership: Some("foreground-v1".into()), ..Default::default() },
            UiSnapshotOptions { processes: Some("census-v1".into()), ..Default::default() },
        ] {
            let (client_stream, mut server) = UnixStream::pair().unwrap();
            let mut client = RpcClient::connect_from_stream_for_test(client_stream);
            let engine = thread::spawn(move || {
                thread::sleep(Duration::from_millis(2300));
                let json = br#"{"schemaVersion":1}"#;
                for w in [RPC_MESSAGE_REPLY, RPC_TYPE_STRING, json.len() as i32] {
                    server.write_all(&w.to_be_bytes()).unwrap();
                }
                server.write_all(json).unwrap();
                for w in [RPC_MESSAGE_END, RPC_MESSAGE_ACK] {
                    server.write_all(&w.to_be_bytes()).unwrap();
                }
                server
            });
            client.ui_snapshot(options).unwrap();
            assert_eq!(client.stream.read_timeout().unwrap(), Some(Duration::from_secs(2)));
            drop(engine.join().unwrap());
        }
    }

    #[test]
    fn typed_read_wrappers_decode_and_refuse_explicitly() {
        let (client_stream, mut server_stream) = UnixStream::pair().unwrap();
        let server = thread::spawn(move || {
            let read_i32 = |s: &mut UnixStream| -> i32 {
                let mut b = [0u8; 4];
                s.read_exact(&mut b).unwrap();
                i32::from_be_bytes(b)
            };
            let send_str_reply = |s: &mut UnixStream, reply: &[u8]| {
                for w in [RPC_MESSAGE_REPLY, RPC_TYPE_STRING, reply.len() as i32] {
                    s.write_all(&w.to_be_bytes()).unwrap();
                }
                s.write_all(reply).unwrap();
                for w in [RPC_MESSAGE_END, RPC_MESSAGE_ACK] {
                    s.write_all(&w.to_be_bytes()).unwrap();
                }
            };

            // VOLUME_LIST
            assert_eq!(read_i32(&mut server_stream), RPC_MESSAGE_START);
            assert_eq!(read_i32(&mut server_stream), METHOD_VOLUME_LIST);
            assert_eq!(read_i32(&mut server_stream), RPC_MESSAGE_END);
            send_str_reply(
                &mut server_stream,
                br#"{"ok":true,"driver_open":true,"refnum":-96,"window_refusals":0,"count":1,"volumes":[{"path":"/tmp/a.img","drive":3,"read_only":false,"installed":true,"host_window":false,"blocks":2048,"mount_state":"cannot-measure","volume_name":""}]}"#,
            );

            // INPUT_CURSOR_POINT valid, then unreadable
            assert_eq!(read_i32(&mut server_stream), RPC_MESSAGE_START);
            assert_eq!(read_i32(&mut server_stream), METHOD_INPUT_CURSOR_POINT);
            assert_eq!(read_i32(&mut server_stream), RPC_MESSAGE_END);
            send_str_reply(&mut server_stream, b"120,340");

            assert_eq!(read_i32(&mut server_stream), RPC_MESSAGE_START);
            assert_eq!(read_i32(&mut server_stream), METHOD_INPUT_CURSOR_POINT);
            assert_eq!(read_i32(&mut server_stream), RPC_MESSAGE_END);
            send_str_reply(&mut server_stream, b"unreadable");

            // GET_STATS
            assert_eq!(read_i32(&mut server_stream), RPC_MESSAGE_START);
            assert_eq!(read_i32(&mut server_stream), METHOD_GET_STATS);
            assert_eq!(read_i32(&mut server_stream), RPC_MESSAGE_END);
            send_str_reply(&mut server_stream, b"blocks=10 ready=true cpu_pct=3");

            // GET_VM_SLEEP missing field -> refusal
            assert_eq!(read_i32(&mut server_stream), RPC_MESSAGE_START);
            assert_eq!(read_i32(&mut server_stream), METHOD_GET_VM_SLEEP);
            assert_eq!(read_i32(&mut server_stream), RPC_MESSAGE_END);
            send_str_reply(&mut server_stream, b"{}");

            // GET_SNAPSHOT_STATUS
            assert_eq!(read_i32(&mut server_stream), RPC_MESSAGE_START);
            assert_eq!(read_i32(&mut server_stream), METHOD_GET_SNAPSHOT_STATUS);
            assert_eq!(read_i32(&mut server_stream), RPC_MESSAGE_END);
            send_str_reply(&mut server_stream, br#"{"restoring":false,"restore_completed":true}"#);
        });

        let mut client = RpcClient {
            stream: client_stream,
        };
        let listing = client.volume_list().unwrap();
        assert!(listing.driver_open);
        assert_eq!(listing.volumes.len(), 1);
        assert_eq!(listing.volumes[0].mount_state, "cannot-measure");

        assert_eq!(client.input_cursor_point().unwrap(), (120, 340));
        assert!(matches!(
            client.input_cursor_point().unwrap_err(),
            RpcReadError::Unavailable { ref reason, .. } if reason == "unreadable"
        ));
        assert_eq!(client.read_stats().unwrap(), "blocks=10 ready=true cpu_pct=3");
        assert!(matches!(
            client.read_vm_sleep().unwrap_err(),
            RpcReadError::InvalidPayload(_)
        ));
        let snap_status = client.read_snapshot_status().unwrap();
        assert!(!snap_status.restoring && snap_status.restore_completed);
        assert_eq!(
            method_capability_tier(METHOD_GUEST_AGENT_REQUEST),
            Some(RpcCapabilityTier::GuestCooperative)
        );
        assert_eq!(
            method_capability_tier(METHOD_VOLUME_LIST),
            Some(RpcCapabilityTier::HostObservedReadonly)
        );
        assert_eq!(
            method_capability_tier(METHOD_READ_MEMORY),
            Some(RpcCapabilityTier::DevOnly)
        );
        server.join().unwrap();
    }

    #[test]
    fn red_team_regressions_subscribe_events_console_failure_and_extfs_roots() {
        // 1. 4-byte RPC_MESSAGE_FAILURE followed by immediate EOF on read_console_frame_status -> Refused
        {
            let (client_stream, mut server_stream) = UnixStream::pair().unwrap();
            let server = thread::spawn(move || {
                let mut req = [0u8; 38];
                server_stream.read_exact(&mut req).unwrap();
                server_stream
                    .write_all(&RPC_MESSAGE_FAILURE.to_be_bytes())
                    .unwrap();
                drop(server_stream);
            });
            let mut client = RpcClient {
                stream: client_stream,
            };
            let err = client
                .read_console_frame_status(7, "/tmp/frame")
                .unwrap_err();
            assert!(
                matches!(err, RpcReadError::Refused(_)),
                "expected RpcReadError::Refused, got {err:?}"
            );
            server.join().unwrap();
        }

        // 2. subscribe_events_checked maps RPC_MESSAGE_FAILURE -> Refused and timeout -> Timeout;
        //    read_event_checked & read_event_or_timeout_checked preserve typed errors
        {
            let (client_stream, mut server_stream) = UnixStream::pair().unwrap();
            let (done_tx, done_rx) = std::sync::mpsc::channel();
            let server = thread::spawn(move || {
                let mut req = [0u8; 12];
                server_stream.read_exact(&mut req).unwrap();
                server_stream
                    .write_all(&RPC_MESSAGE_FAILURE.to_be_bytes())
                    .unwrap();

                server_stream.read_exact(&mut req).unwrap();
                server_stream
                    .write_all(&RPC_MESSAGE_ACK.to_be_bytes())
                    .unwrap();

                let json = br#"{"event":"close_requested","seq":11}"#;
                for w in [RPC_MESSAGE_REPLY, RPC_TYPE_STRING, json.len() as i32] {
                    server_stream.write_all(&w.to_be_bytes()).unwrap();
                }
                server_stream.write_all(json).unwrap();
                for w in [RPC_MESSAGE_END, RPC_MESSAGE_ACK] {
                    server_stream.write_all(&w.to_be_bytes()).unwrap();
                }
                let _ = done_rx.recv();
            });
            let mut client = RpcClient {
                stream: client_stream,
            };
            assert!(matches!(
                client.subscribe_events_checked().unwrap_err(),
                RpcReadError::Refused(_)
            ));
            client.subscribe_events_checked().unwrap();
            assert_eq!(
                client.read_event_checked().unwrap(),
                ConsoleEvent::CloseRequested { seq: 11 }
            );
            client.set_read_timeout(Some(Duration::from_millis(20)));
            assert_eq!(client.read_event_or_timeout_checked().unwrap(), None);
            assert!(matches!(
                client.read_event_checked().unwrap_err(),
                RpcReadError::Timeout(_)
            ));
            let _ = done_tx.send(());
            server.join().unwrap();
        }

        // 3. read_extfs_list_roots fails closed when 'roots' is omitted or null
        for bad_json in [
            r#"{"mounted":true,"virtual_root":true}"#,
            r#"{"mounted":true,"virtual_root":true,"roots":null}"#,
        ] {
            let (client_stream, mut server_stream) = UnixStream::pair().unwrap();
            let payload = bad_json.as_bytes().to_vec();
            let server = thread::spawn(move || {
                let mut req = [0u8; 12];
                server_stream.read_exact(&mut req).unwrap();
                for w in [RPC_MESSAGE_REPLY, RPC_TYPE_STRING, payload.len() as i32] {
                    server_stream.write_all(&w.to_be_bytes()).unwrap();
                }
                server_stream.write_all(&payload).unwrap();
                for w in [RPC_MESSAGE_END, RPC_MESSAGE_ACK] {
                    server_stream.write_all(&w.to_be_bytes()).unwrap();
                }
            });
            let mut client = RpcClient {
                stream: client_stream,
            };
            assert!(
                matches!(
                    client.read_extfs_list_roots().unwrap_err(),
                    RpcReadError::InvalidPayload(_)
                ),
                "expected InvalidPayload for {bad_json}"
            );
            server.join().unwrap();
        }

        // 4. Legacy get_vm_sleep fails closed when 'sleeping' is missing
        {
            let (client_stream, mut server_stream) = UnixStream::pair().unwrap();
            let server = thread::spawn(move || {
                let mut req = [0u8; 12];
                server_stream.read_exact(&mut req).unwrap();
                let payload = b"{}";
                for w in [RPC_MESSAGE_REPLY, RPC_TYPE_STRING, payload.len() as i32] {
                    server_stream.write_all(&w.to_be_bytes()).unwrap();
                }
                server_stream.write_all(payload).unwrap();
                for w in [RPC_MESSAGE_END, RPC_MESSAGE_ACK] {
                    server_stream.write_all(&w.to_be_bytes()).unwrap();
                }
            });
            let mut client = RpcClient {
                stream: client_stream,
            };
            assert!(client.get_vm_sleep().is_err());
            server.join().unwrap();
        }
    }

    #[test]
    fn guest_agent_selection_requires_a_complete_matching_reply() {
        let request = GuestAgentRequest::get_finder_selection("trial");
        assert_eq!(request.verb, "get_finder_selection");
        assert!(request.args.is_none());
        let mut reply: GuestAgentReply = serde_json::from_str(
            r#"{"trust":"guest-cooperative","nonce":"trial","outcome":"ok","ok":true,"os_err":0,"result":{"count":0,"truncated":false,"selection":[]}}"#
        ).unwrap();
        assert_eq!(reply.finder_selection("trial").unwrap(), CooperativeSelection::Empty);
        assert!(reply.finder_selection("old").is_err());
        let result = reply.result.as_mut().unwrap();
        result["truncated"] = true.into();
        assert_eq!(reply.finder_selection("trial").unwrap(), CooperativeSelection::Partial(vec![]));
        reply.result.as_mut().unwrap()["count"] = 1.into();
        assert!(reply.finder_selection("trial").is_err());
    }

    #[test]
    fn guest_agent_request_parses_cooperative_outcomes_and_fails_closed() {
        // 1. Typed list_finder_windows reply + guest-error(-1712) + invalid trust rejection
        let (client_stream, mut server_stream) = UnixStream::pair().unwrap();
        let server = thread::spawn(move || {
            let mut hdr = [0u8; 16];
            // Request 1: list_finder_windows
            server_stream.read_exact(&mut hdr).unwrap();
            let method = i32::from_be_bytes(hdr[4..8].try_into().unwrap());
            assert_eq!(method, METHOD_GUEST_AGENT_REQUEST);
            let len1 = i32::from_be_bytes(hdr[12..16].try_into().unwrap()) as usize;
            let mut body1 = vec![0u8; len1 + 4];
            server_stream.read_exact(&mut body1).unwrap();
            let p1 = br#"{"ok":true,"trust":"guest-cooperative","nonce":"0123456789abcdef0123456789abcdef","outcome":"ok","os_err":null,"result":{"windows":[{"index":1,"visible":true,"bounds":{"top":40,"left":20,"bottom":240,"right":320},"name":"Macintosh HD"}],"count":1,"truncated":false},"detail":"ok"}"#;
            for w in [RPC_MESSAGE_REPLY, RPC_TYPE_STRING, p1.len() as i32] {
                server_stream.write_all(&w.to_be_bytes()).unwrap();
            }
            server_stream.write_all(p1).unwrap();
            for w in [RPC_MESSAGE_END, RPC_MESSAGE_ACK] {
                server_stream.write_all(&w.to_be_bytes()).unwrap();
            }

            // Request 2: quit returning guest-error (-1712)
            server_stream.read_exact(&mut hdr).unwrap();
            let len2 = i32::from_be_bytes(hdr[12..16].try_into().unwrap()) as usize;
            let mut body2 = vec![0u8; len2 + 4];
            server_stream.read_exact(&mut body2).unwrap();
            let p2 = br#"{"ok":false,"trust":"guest-cooperative","nonce":"","outcome":"guest-error","os_err":-1712,"result":null,"detail":"guest-error(-1712)"}"#;
            for w in [RPC_MESSAGE_REPLY, RPC_TYPE_STRING, p2.len() as i32] {
                server_stream.write_all(&w.to_be_bytes()).unwrap();
            }
            server_stream.write_all(p2).unwrap();
            for w in [RPC_MESSAGE_END, RPC_MESSAGE_ACK] {
                server_stream.write_all(&w.to_be_bytes()).unwrap();
            }

            // Request 3: forged trust tier must fail closed
            server_stream.read_exact(&mut hdr).unwrap();
            let len3 = i32::from_be_bytes(hdr[12..16].try_into().unwrap()) as usize;
            let mut body3 = vec![0u8; len3 + 4];
            server_stream.read_exact(&mut body3).unwrap();
            let p3 = br#"{"ok":true,"trust":"host-verdict","nonce":"","outcome":"ok","os_err":null,"result":null,"detail":"forged"}"#;
            for w in [RPC_MESSAGE_REPLY, RPC_TYPE_STRING, p3.len() as i32] {
                server_stream.write_all(&w.to_be_bytes()).unwrap();
            }
            server_stream.write_all(p3).unwrap();
            for w in [RPC_MESSAGE_END, RPC_MESSAGE_ACK] {
                server_stream.write_all(&w.to_be_bytes()).unwrap();
            }

            // Request 4: stale-session across Restart/snapshot-restore
            server_stream.read_exact(&mut hdr).unwrap();
            let len4 = i32::from_be_bytes(hdr[12..16].try_into().unwrap()) as usize;
            let mut body4 = vec![0u8; len4 + 4];
            server_stream.read_exact(&mut body4).unwrap();
            let p4 = br#"{"ok":false,"trust":"guest-cooperative","nonce":"","outcome":"stale-session","os_err":null,"result":null,"detail":"session reset across guest restart or snapshot restore"}"#;
            for w in [RPC_MESSAGE_REPLY, RPC_TYPE_STRING, p4.len() as i32] {
                server_stream.write_all(&w.to_be_bytes()).unwrap();
            }
            server_stream.write_all(p4).unwrap();
            for w in [RPC_MESSAGE_END, RPC_MESSAGE_ACK] {
                server_stream.write_all(&w.to_be_bytes()).unwrap();
            }

            // Request 5: wire RPC_MESSAGE_FAILURE -> Refused
            server_stream.read_exact(&mut hdr).unwrap();
            let len5 = i32::from_be_bytes(hdr[12..16].try_into().unwrap()) as usize;
            let mut body5 = vec![0u8; len5 + 4];
            server_stream.read_exact(&mut body5).unwrap();
            server_stream
                .write_all(&RPC_MESSAGE_FAILURE.to_be_bytes())
                .unwrap();
        });

        let mut client = RpcClient {
            stream: client_stream,
        };
        let r1 = client
            .guest_agent_request(&GuestAgentRequest::list_finder_windows(Some(8)).with_timeout_ms(2000))
            .unwrap();
        assert!(r1.ok);
        assert!(r1.is_cooperative_only());
        assert_eq!(r1.outcome, GuestAgentOutcome::Ok);
        assert_eq!(r1.result.as_ref().unwrap()["count"], 1);

        let r2 = client
            .guest_agent_request(&GuestAgentRequest::quit(Some("SimpleText"), Some("ttxt")))
            .unwrap();
        assert!(!r2.ok);
        assert_eq!(r2.outcome, GuestAgentOutcome::GuestError);
        assert_eq!(r2.os_err, Some(-1712));

        assert!(matches!(
            client
                .guest_agent_request(&GuestAgentRequest::activate(Some("Finder"), None))
                .unwrap_err(),
            RpcReadError::InvalidPayload(_)
        ));
        let r4 = client
            .guest_agent_request(&GuestAgentRequest::list_finder_windows(None))
            .unwrap();
        assert!(!r4.ok);
        assert_eq!(r4.outcome, GuestAgentOutcome::StaleSession);
        assert!(matches!(
            client
                .guest_agent_request(&GuestAgentRequest::open_app(Some("SimpleText"), None))
                .unwrap_err(),
            RpcReadError::Refused(_)
        ));
        server.join().unwrap();
    }

    #[test]
    fn input_gesture_rpc_frames_method_76_and_parses_structured_reply() {
        assert_eq!(METHOD_INPUT_GESTURE, 76);
        assert_eq!(
            method_capability_tier(METHOD_INPUT_GESTURE),
            Some(RpcCapabilityTier::HostControl)
        );

        let (mut server_stream, client_stream) = UnixStream::pair().unwrap();
        let server = std::thread::spawn(move || {
            let mut hdr = [0u8; 16];
            server_stream.read_exact(&mut hdr).unwrap();
            let start = i32::from_be_bytes(hdr[0..4].try_into().unwrap());
            let method = i32::from_be_bytes(hdr[4..8].try_into().unwrap());
            let tag = i32::from_be_bytes(hdr[8..12].try_into().unwrap());
            let len = i32::from_be_bytes(hdr[12..16].try_into().unwrap()) as usize;
            assert_eq!(start, RPC_MESSAGE_START);
            assert_eq!(method, METHOD_INPUT_GESTURE);
            assert_eq!(tag, RPC_TYPE_STRING);
            let mut body = vec![0u8; len + 4];
            server_stream.read_exact(&mut body).unwrap();
            let end = i32::from_be_bytes(body[len..len + 4].try_into().unwrap());
            assert_eq!(end, RPC_MESSAGE_END);
            let req: serde_json::Value = serde_json::from_slice(&body[..len]).unwrap();
            assert_eq!(req["action"], "run");
            let reply = br#"{"ok":true,"status":"completed","reason":"ok","steps_requested":2,"steps_completed":2,"release_confirmed":true,"unconfirmed_release":false}"#;
            for w in [RPC_MESSAGE_REPLY, RPC_TYPE_STRING, reply.len() as i32] {
                server_stream.write_all(&w.to_be_bytes()).unwrap();
            }
            server_stream.write_all(reply).unwrap();
            for w in [RPC_MESSAGE_END, RPC_MESSAGE_ACK] {
                server_stream.write_all(&w.to_be_bytes()).unwrap();
            }
        });

        let mut client = RpcClient {
            stream: client_stream,
        };
        assert!(client.input_gesture("   ").is_err());
        let res = client
            .input_gesture(
                r#"{"action":"run","steps":[{"x":150,"y":210,"buttons":1},{"x":450,"y":210,"buttons":0}]}"#,
            )
            .unwrap();
        assert_eq!(res["ok"], true);
        assert_eq!(res["status"], "completed");
        assert_eq!(res["release_confirmed"], true);
        server.join().unwrap();
    }
}
