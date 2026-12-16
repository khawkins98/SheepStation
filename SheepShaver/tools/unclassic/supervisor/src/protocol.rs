//! Frozen wire constants and codec helpers matching unclassic_abi_v3.h + M2 list/install extensions.

use std::fmt;

pub const UC3_MAX_SESSIONS: usize = 32;
pub const UC3_MIN_WIDTH: u16 = 64;
pub const UC3_MAX_WIDTH: u16 = 2048;
pub const UC3_MIN_HEIGHT: u16 = 64;
pub const UC3_MAX_HEIGHT: u16 = 2048;
pub const UC3_MAX_APP_ID_LEN: usize = 64;
pub const UC3_CLIP_MAX_BYTES: usize = 65536;
pub const UC3_MAX_URL_LEN: usize = 2048;
pub const UC3_MAX_INBOX_NAME: usize = 128;
pub const UC3_MAX_INBOX_CHUNK: usize = 32768;
pub const UC3_MAX_INBOX_FILE: usize = 16 * 1024 * 1024;
pub const UC3_HOST_HDR_LEN: usize = 8;
pub const UC3_HOST_MAX_FRAME: usize = 64 * 1024 * 1024;
pub const UC3_MUX_HDR_LEN: usize = 12;
pub const UC3_MUX_MAX_PAYLOAD: usize = 1024 * 1024;

// Uc3CloseReason
pub const UC3_CLOSE_ERROR: u32 = 1;
pub const UC3_CLOSE_APP_FAILED: u32 = 2;
pub const UC3_CLOSE_TRANSPORT_EOF: u32 = 3;

// Uc3HostMsgType
pub const UC3H_OPEN: u16 = 1;
pub const UC3H_FRAME: u16 = 2;
pub const UC3H_RESIZED: u16 = 3;
pub const UC3H_CLOSED: u16 = 4;
pub const UC3H_PRESENT: u16 = 5;
pub const UC3H_FOCUS: u16 = 6;
pub const UC3H_INPUT: u16 = 7;
pub const UC3H_RESIZE: u16 = 8;
pub const UC3H_CLIP_PUT: u16 = 9;
pub const UC3H_CLIP_ARM_COPY: u16 = 10;
pub const UC3H_CLIP_DATA: u16 = 11;
pub const UC3H_PAUSE: u16 = 12;
pub const UC3H_CLOSE: u16 = 13;
pub const UC3H_MENU: u16 = 14;
pub const UC3H_REFRESH: u16 = 15;
pub const UC3H_LIST: u16 = 16;
pub const UC3H_LIST_REPLY: u16 = 17;
pub const UC3H_INSTALL_REQ: u16 = 18;
pub const UC3H_INSTALL_REPLY: u16 = 19;
pub const UC3H_OPEN_URL: u16 = 20;
pub const UC3H_INBOX_PUT: u16 = 21;

pub const UC3_ACTION_OPEN_URL: u8 = 1;
pub const UC3_ACTION_INBOX_PUT: u8 = 2;

pub const UC3H_FRAME_FULL: u16 = 1 << 0;
pub const UC3H_FRAME_DEPTH16: u16 = 1 << 1;
pub const UC3H_FRAME_SHM: u16 = 1 << 2;
pub const UC3H_PRESENT_DROPPED: u16 = 1 << 0;

// Uc3InputKind
pub const UC3_INPUT_KEY_DOWN: u8 = 1;
pub const UC3_INPUT_KEY_UP: u8 = 2;
pub const UC3_INPUT_MODIFIERS: u8 = 3;
pub const UC3_INPUT_POINTER_MOVE: u8 = 4;
pub const UC3_INPUT_POINTER_BUTTON: u8 = 5;
pub const UC3_INPUT_POINTER_WHEEL: u8 = 6;
pub const UC3_INPUT_RELEASE_ALL: u8 = 7;
pub const UC3_INPUT_MENU: u8 = 8;

// Classic EventRecord.modifiers
pub const UC3_MOD_CMD: u16 = 0x0100;
pub const UC3_MOD_SHIFT: u16 = 0x0200;
pub const UC3_MOD_ALPHA_LOCK: u16 = 0x0400;
pub const UC3_MOD_OPTION: u16 = 0x0800;
pub const UC3_MOD_CONTROL: u16 = 0x1000;
pub const UC3_MOD_RIGHT_SHIFT: u16 = 0x2000;
pub const UC3_MOD_RIGHT_OPTION: u16 = 0x4000;
pub const UC3_MOD_RIGHT_CONTROL: u16 = 0x8000;

// Pointer buttons
pub const UC3_BTN_LEFT: u8 = 1 << 0;
pub const UC3_BTN_RIGHT: u8 = 1 << 1;
pub const UC3_BTN_MIDDLE: u8 = 1 << 2;

// Uc3MuxFlags
pub const UC3_MUX_DATA: u16 = 0x0001;
pub const UC3_MUX_OPEN: u16 = 0x0002;
pub const UC3_MUX_READY: u16 = 0x0004;
pub const UC3_MUX_CLOSE: u16 = 0x0008;
pub const UC3_MUX_ERROR: u16 = 0x0010;
pub const UC3_MUX_RESET_ACK: u16 = 0x0020;
pub const UC3_MUX_HELLO: u16 = 0x0040;
pub const UC3_MUX_QUARANTINED: u16 = 0x0080;
pub const UC3_MUX_ACTION: u16 = 0x0100;

pub fn valid_app_id(id: &str) -> bool {
    let bytes = id.as_bytes();
    if bytes.is_empty() || bytes.len() > UC3_MAX_APP_ID_LEN {
        return false;
    }
    let c0 = bytes[0];
    if !(c0.is_ascii_lowercase() || c0.is_ascii_digit()) {
        return false;
    }
    bytes[1..]
        .iter()
        .all(|&c| c.is_ascii_lowercase() || c.is_ascii_digit() || matches!(c, b'.' | b'_' | b'-'))
}

pub fn max_host_msg_len(msg_type: u16) -> Option<usize> {
    Some(match msg_type {
        UC3H_OPEN => 14 + UC3_MAX_APP_ID_LEN,
        UC3H_PRESENT => 4,
        UC3H_FOCUS => 1,
        UC3H_INPUT => 10,
        UC3H_RESIZE => 6,
        UC3H_CLIP_PUT => UC3_CLIP_MAX_BYTES,
        UC3H_CLIP_ARM_COPY => 0,
        UC3H_PAUSE => 1,
        UC3H_CLOSE => 0,
        UC3H_MENU => 1,
        UC3H_REFRESH => 0,
        UC3H_LIST => 64,
        UC3H_INSTALL_REQ => 512,
        UC3H_OPEN_URL => UC3_MAX_URL_LEN,
        UC3H_INBOX_PUT => 10 + UC3_MAX_INBOX_NAME + UC3_MAX_INBOX_CHUNK,
        _ => return None,
    })
}

pub fn pack_host_msg(msg_type: u16, flags: u16, payload: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(UC3_HOST_HDR_LEN + payload.len());
    out.extend_from_slice(&msg_type.to_be_bytes());
    out.extend_from_slice(&flags.to_be_bytes());
    out.extend_from_slice(&(payload.len() as u32).to_be_bytes());
    out.extend_from_slice(payload);
    out
}

pub fn pack_mux_frame(channel_id: u16, epoch: u32, flags: u16, payload: &[u8]) -> Vec<u8> {
    debug_assert!(payload.len() <= UC3_MUX_MAX_PAYLOAD);
    let mut out = Vec::with_capacity(UC3_MUX_HDR_LEN + payload.len());
    out.extend_from_slice(&channel_id.to_be_bytes());
    out.extend_from_slice(&epoch.to_be_bytes());
    out.extend_from_slice(&flags.to_be_bytes());
    out.extend_from_slice(&(payload.len() as u32).to_be_bytes());
    out.extend_from_slice(payload);
    out
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct HostMsg {
    pub msg_type: u16,
    pub flags: u16,
    pub payload: Vec<u8>,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct MuxFrame {
    pub channel_id: u16,
    pub epoch: u32,
    pub flags: u16,
    pub payload: Vec<u8>,
}

#[derive(Debug)]
pub struct ProtocolError(pub &'static str);

impl fmt::Display for ProtocolError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(self.0)
    }
}

pub fn max_reply_msg_len(msg_type: u16) -> Option<usize> {
    Some(match msg_type {
        UC3H_FRAME => UC3_HOST_MAX_FRAME,
        UC3H_RESIZED => 6,
        UC3H_CLOSED => 4,
        UC3H_CLIP_DATA => UC3_CLIP_MAX_BYTES,
        UC3H_LIST_REPLY => UC3_HOST_MAX_FRAME,
        UC3H_INSTALL_REPLY => UC3_HOST_MAX_FRAME,
        _ => return None,
    })
}

pub fn pop_host_msg(buf: &mut Vec<u8>) -> Result<Option<HostMsg>, ProtocolError> {
    pop_framed_msg(buf, max_host_msg_len)
}

pub fn pop_reply_msg(buf: &mut Vec<u8>) -> Result<Option<HostMsg>, ProtocolError> {
    pop_framed_msg(buf, max_reply_msg_len)
}

fn pop_framed_msg(
    buf: &mut Vec<u8>,
    max_for: fn(u16) -> Option<usize>,
) -> Result<Option<HostMsg>, ProtocolError> {
    if buf.len() < UC3_HOST_HDR_LEN {
        return Ok(None);
    }
    let msg_type = u16::from_be_bytes([buf[0], buf[1]]);
    let flags = u16::from_be_bytes([buf[2], buf[3]]);
    let len = u32::from_be_bytes([buf[4], buf[5], buf[6], buf[7]]) as usize;
    let max_len = max_for(msg_type).ok_or(ProtocolError("unknown uc3 host message type"))?;
    if len > max_len || len > UC3_HOST_MAX_FRAME {
        return Err(ProtocolError("uc3 host message exceeds max length"));
    }
    if buf.len() < UC3_HOST_HDR_LEN + len {
        return Ok(None);
    }
    let payload = buf[UC3_HOST_HDR_LEN..UC3_HOST_HDR_LEN + len].to_vec();
    buf.drain(..UC3_HOST_HDR_LEN + len);
    Ok(Some(HostMsg {
        msg_type,
        flags,
        payload,
    }))
}

pub struct MuxFrameRef<'a> {
    pub channel_id: u16,
    pub epoch: u32,
    pub flags: u16,
    pub payload: &'a [u8],
    pub total_len: usize,
}

pub fn peek_mux_frame(buf: &[u8]) -> Result<Option<MuxFrameRef<'_>>, ProtocolError> {
    if buf.len() < UC3_MUX_HDR_LEN {
        return Ok(None);
    }
    let channel_id = u16::from_be_bytes([buf[0], buf[1]]);
    let epoch = u32::from_be_bytes([buf[2], buf[3], buf[4], buf[5]]);
    let flags = u16::from_be_bytes([buf[6], buf[7]]);
    let len = u32::from_be_bytes([buf[8], buf[9], buf[10], buf[11]]) as usize;
    if len > UC3_MUX_MAX_PAYLOAD {
        return Err(ProtocolError("uc.mux payload exceeds 1 MiB limit"));
    }
    let total_len = UC3_MUX_HDR_LEN + len;
    if buf.len() < total_len {
        return Ok(None);
    }
    Ok(Some(MuxFrameRef {
        channel_id,
        epoch,
        flags,
        payload: &buf[UC3_MUX_HDR_LEN..total_len],
        total_len,
    }))
}

#[derive(Debug, Clone)]
pub struct OpenReq {
    pub width: u16,
    pub height: u16,
    pub depth: u8,
    pub app_id: String,
}

pub fn parse_open_payload(payload: &[u8]) -> Result<OpenReq, ProtocolError> {
    if payload.len() < 14 {
        return Err(ProtocolError("truncated UC3H_OPEN"));
    }
    let session_id = u32::from_be_bytes([payload[0], payload[1], payload[2], payload[3]]);
    let generation = u32::from_be_bytes([payload[4], payload[5], payload[6], payload[7]]);
    let width = u16::from_be_bytes([payload[8], payload[9]]);
    let height = u16::from_be_bytes([payload[10], payload[11]]);
    let depth = payload[12];
    let app_len = payload[13] as usize;
    if session_id == 0 || generation == 0 {
        return Err(ProtocolError("invalid session or generation in UC3H_OPEN"));
    }
    if !(UC3_MIN_WIDTH..=UC3_MAX_WIDTH).contains(&width)
        || !(UC3_MIN_HEIGHT..=UC3_MAX_HEIGHT).contains(&height)
    {
        return Err(ProtocolError("UC3H_OPEN dimensions out of range"));
    }
    if !matches!(depth, 16 | 32) {
        return Err(ProtocolError("unsupported UC3H_OPEN pixel depth"));
    }
    if payload.len() != 14 + app_len {
        return Err(ProtocolError("UC3H_OPEN app_id length mismatch"));
    }
    let app_id = std::str::from_utf8(&payload[14..])
        .map_err(|_| ProtocolError("non-utf8 app_id"))?
        .to_string();
    if !valid_app_id(&app_id) {
        return Err(ProtocolError("invalid app_id grammar"));
    }
    Ok(OpenReq {
        width,
        height,
        depth,
        app_id,
    })
}

/// Truncate UTF-8 cleanly on character boundary <= `max_bytes`.
pub fn truncate_utf8(input: &[u8], max_bytes: usize) -> Vec<u8> {
    if let Ok(s) = std::str::from_utf8(input) {
        if s.len() <= max_bytes {
            return input.to_vec();
        }
    }
    let lossy = String::from_utf8_lossy(input);
    let mut end = max_bytes.min(lossy.len());
    while end > 0 && !lossy.is_char_boundary(end) {
        end -= 1;
    }
    lossy.as_bytes()[..end].to_vec()
}
