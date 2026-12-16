//! RFB 003.008 terminator, uc.mux multiplexer, and $NS_UNCLASSIC_DIR/uc3 host server.

use crate::icons::{fallback_classic_suite, ClassicIconSuite};
use crate::keys::{adb_to_keysym, mac_buttons_to_rfb, InputState};
use crate::pixel::{
    le_xrgb8888_to_mac_be_argb32, le_xrgb8888_to_mac_be_argb32_diff, mac_be_argb32_to_mac_be_rgb555,
};
use crate::tight::{
    TightDecoder, RFB_ENC_COMPRESS_LEVEL_BASE, RFB_ENC_JPEG_QUALITY_BASE, RFB_ENC_TIGHT,
};
use crate::protocol::{
    pack_host_msg, pack_mux_frame, parse_open_payload, peek_mux_frame, pop_host_msg, truncate_utf8,
    valid_app_id, HostMsg, MuxFrame, OpenReq, UC3H_CLIP_ARM_COPY, UC3H_CLIP_DATA, UC3H_CLIP_PUT,
    UC3H_CLOSE, UC3H_CLOSED, UC3H_FOCUS, UC3H_FRAME, UC3H_FRAME_DEPTH16, UC3H_FRAME_FULL,
    UC3H_FRAME_SHM, UC3H_INBOX_PUT, UC3H_INPUT, UC3H_INSTALL_REPLY, UC3H_INSTALL_REQ, UC3H_LIST,
    UC3H_LIST_REPLY, UC3H_MENU, UC3H_OPEN, UC3H_OPEN_URL, UC3H_PAUSE, UC3H_PRESENT,
    UC3H_PRESENT_DROPPED, UC3H_REFRESH, UC3H_RESIZE, UC3H_RESIZED, UC3_ACTION_INBOX_PUT,
    UC3_ACTION_OPEN_URL, UC3_CLIP_MAX_BYTES, UC3_CLOSE_APP_FAILED, UC3_CLOSE_ERROR,
    UC3_CLOSE_TRANSPORT_EOF, UC3_HOST_MAX_FRAME, UC3_INPUT_KEY_DOWN, UC3_INPUT_KEY_UP,
    UC3_INPUT_MENU, UC3_INPUT_MODIFIERS, UC3_INPUT_POINTER_BUTTON, UC3_INPUT_POINTER_MOVE,
    UC3_INPUT_POINTER_WHEEL, UC3_INPUT_RELEASE_ALL, UC3_MAX_HEIGHT, UC3_MAX_INBOX_CHUNK,
    UC3_MAX_INBOX_FILE, UC3_MAX_INBOX_NAME, UC3_MAX_SESSIONS, UC3_MAX_URL_LEN, UC3_MAX_WIDTH,
    UC3_MIN_HEIGHT, UC3_MIN_WIDTH, UC3_MUX_ACTION, UC3_MUX_CLOSE, UC3_MUX_DATA, UC3_MUX_ERROR,
    UC3_MUX_MAX_PAYLOAD, UC3_MUX_OPEN, UC3_MUX_QUARANTINED, UC3_MUX_READY, UC3_MUX_RESET_ACK,
};
use crate::pkgd::{CatalogItem, CreatorRegistry, GuestManifest, InstalledFlatpak, PkgdClient};
use std::collections::{BTreeMap, HashMap, VecDeque};
use std::fs;
use std::io::{ErrorKind, Read, Write};
use std::os::unix::io::AsRawFd;
use std::os::unix::net::{UnixListener, UnixStream};
use std::path::{Path, PathBuf};
use std::sync::mpsc::{self, Receiver, Sender};
use std::time::{Duration, Instant};

const RFB_S2C_FB_UPDATE: u8 = 0;
const RFB_S2C_SET_CMAP: u8 = 1;
const RFB_S2C_BELL: u8 = 2;
const RFB_S2C_SERVER_CUT_TEXT: u8 = 3;

const RFB_C2S_SET_PIXEL_FORMAT: u8 = 0;
const RFB_C2S_SET_ENCODINGS: u8 = 2;
const RFB_C2S_FB_UPDATE_REQ: u8 = 3;
const RFB_C2S_KEY_EVENT: u8 = 4;
const RFB_C2S_POINTER_EVENT: u8 = 5;
const RFB_C2S_CLIENT_CUT_TEXT: u8 = 6;
const RFB_C2S_SET_DESKTOP_SIZE: u8 = 251;

const RFB_ENC_RAW: i32 = 0;
const RFB_ENC_COPYRECT: i32 = 1;
const RFB_ENC_DESKTOP_SIZE: i32 = -223;
const RFB_ENC_LAST_RECT: i32 = -224;
const RFB_ENC_EXTENDED_DESKTOP_SIZE: i32 = -308;

const MAX_DIRTY_RECTS: usize = 64;
const MAX_RFB_BUF_BYTES: usize = 18 * 1024 * 1024;
const MAX_RFB_RECTS_PER_UPDATE: usize = 4096;
const MAX_AGGREGATE_FB_BYTES: usize = 128 * 1024 * 1024;
const MAX_CLIENT_IN_BYTES: usize = 256 * 1024;
const MAX_CLIENT_OUT_BYTES: usize = 20 * 1024 * 1024;
const MAX_TOTAL_OUT_BYTES: usize = 64 * 1024 * 1024;
const MAX_MUX_IN_BYTES: usize = 32 * 1024 * 1024;
const MAX_MUX_OUT_BYTES: usize = 32 * 1024 * 1024;
const MAX_CONTROL_REPLY_BYTES: usize = 4 * 1024 * 1024;
const MAX_CLIENTS: usize = UC3_MAX_SESSIONS + 8;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ScreenInfo {
    pub screen_id: u32,
    pub x: u16,
    pub y: u16,
    pub width: u16,
    pub height: u16,
    pub flags: u32,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum RfbStage {
    Version,
    SecTypes,
    SecResult,
    ServerInit,
    Running,
}

struct PendingFbu {
    remaining: u16,
    pixels_seen: usize,
    changed_pixels: usize,
    resized: Option<(u16, u16)>,
}

fn idle_backoff_delay(streak: u8) -> Duration {
    match streak {
        0 => Duration::ZERO,
        1 => Duration::from_millis(33),
        2 => Duration::from_millis(66),
        3 => Duration::from_millis(125),
        _ => Duration::from_millis(200),
    }
}

fn rfb_set_pixel_format_32le() -> [u8; 20] {
    let mut b = [0u8; 20];
    b[0] = RFB_C2S_SET_PIXEL_FORMAT;
    b[4] = 32; // bpp
    b[5] = 24; // depth
    b[6] = 0; // big_endian = false
    b[7] = 1; // true_color = true
    b[8..10].copy_from_slice(&255u16.to_be_bytes());
    b[10..12].copy_from_slice(&255u16.to_be_bytes());
    b[12..14].copy_from_slice(&255u16.to_be_bytes());
    b[14] = 16; // red shift
    b[15] = 8; // green shift
    b[16] = 0; // blue shift
    b
}

fn rfb_use_tight() -> bool {
    !matches!(
        std::env::var("UC_RFB_ENCODING").as_deref(),
        Ok("raw") | Ok("RAW")
    )
}

fn rfb_env_level(name: &str, default: i32) -> i32 {
    std::env::var(name)
        .ok()
        .and_then(|s| s.trim().parse::<i32>().ok())
        .map(|v| v.clamp(0, 9))
        .unwrap_or(default)
}

fn rfb_set_encodings() -> Vec<u8> {
    let mut encs = Vec::with_capacity(8);
    if rfb_use_tight() {
        encs.push(RFB_ENC_TIGHT);
        encs.push(RFB_ENC_COPYRECT);
        encs.push(RFB_ENC_RAW);
        encs.push(RFB_ENC_COMPRESS_LEVEL_BASE + rfb_env_level("UC_TIGHT_COMPRESS", 1));
        if cfg!(target_os = "macos") {
            encs.push(RFB_ENC_JPEG_QUALITY_BASE + rfb_env_level("UC_TIGHT_QUALITY", 7));
        }
    } else {
        encs.push(RFB_ENC_RAW);
        encs.push(RFB_ENC_COPYRECT);
    }
    encs.push(RFB_ENC_EXTENDED_DESKTOP_SIZE);
    encs.push(RFB_ENC_DESKTOP_SIZE);
    encs.push(RFB_ENC_LAST_RECT);
    let mut b = Vec::with_capacity(4 + encs.len() * 4);
    b.push(RFB_C2S_SET_ENCODINGS);
    b.push(0);
    b.extend_from_slice(&(encs.len() as u16).to_be_bytes());
    for e in encs {
        b.extend_from_slice(&e.to_be_bytes());
    }
    b
}

fn rfb_fb_update_req(incremental: bool, x: u16, y: u16, w: u16, h: u16) -> [u8; 10] {
    let mut b = [0u8; 10];
    b[0] = RFB_C2S_FB_UPDATE_REQ;
    b[1] = u8::from(incremental);
    b[2..4].copy_from_slice(&x.to_be_bytes());
    b[4..6].copy_from_slice(&y.to_be_bytes());
    b[6..8].copy_from_slice(&w.to_be_bytes());
    b[8..10].copy_from_slice(&h.to_be_bytes());
    b
}

fn rfb_key_event(down: bool, keysym: u32) -> [u8; 8] {
    let mut b = [0u8; 8];
    b[0] = RFB_C2S_KEY_EVENT;
    b[1] = u8::from(down);
    b[4..8].copy_from_slice(&keysym.to_be_bytes());
    b
}

fn rfb_pointer_event(buttons: u8, x: u16, y: u16) -> [u8; 6] {
    let mut b = [0u8; 6];
    b[0] = RFB_C2S_POINTER_EVENT;
    b[1] = buttons;
    b[2..4].copy_from_slice(&x.to_be_bytes());
    b[4..6].copy_from_slice(&y.to_be_bytes());
    b
}

fn rfb_client_cut_text(data: &[u8]) -> Vec<u8> {
    let mut b = Vec::with_capacity(8 + data.len());
    b.push(RFB_C2S_CLIENT_CUT_TEXT);
    b.extend_from_slice(&[0u8; 3]);
    b.extend_from_slice(&(data.len() as u32).to_be_bytes());
    b.extend_from_slice(data);
    b
}

fn rfb_set_desktop_size(w: u16, h: u16, screens: &[ScreenInfo]) -> Vec<u8> {
    let default_scr = [ScreenInfo {
        screen_id: 0,
        x: 0,
        y: 0,
        width: w,
        height: h,
        flags: 0,
    }];
    let list = if screens.is_empty() {
        &default_scr[..]
    } else {
        screens
    };
    let mut b = Vec::with_capacity(8 + list.len() * 16);
    b.push(RFB_C2S_SET_DESKTOP_SIZE);
    b.push(0);
    b.extend_from_slice(&w.to_be_bytes());
    b.extend_from_slice(&h.to_be_bytes());
    b.push(list.len() as u8);
    b.push(0);
    for (i, scr) in list.iter().enumerate() {
        let sw = if i == 0 { w } else { scr.width };
        let sh = if i == 0 { h } else { scr.height };
        b.extend_from_slice(&scr.screen_id.to_be_bytes());
        b.extend_from_slice(&scr.x.to_be_bytes());
        b.extend_from_slice(&scr.y.to_be_bytes());
        b.extend_from_slice(&sw.to_be_bytes());
        b.extend_from_slice(&sh.to_be_bytes());
        b.extend_from_slice(&scr.flags.to_be_bytes());
    }
    b
}

fn coalesce_rects(
    rects: &[(u16, u16, u16, u16)],
    fb_w: u16,
    fb_h: u16,
) -> Vec<(u16, u16, u16, u16)> {
    let mut clipped = Vec::new();
    for &(x, y, w, h) in rects {
        let x0 = x.min(fb_w);
        let y0 = y.min(fb_h);
        let x1 = x.saturating_add(w).min(fb_w);
        let y1 = y.saturating_add(h).min(fb_h);
        if x1 > x0 && y1 > y0 {
            let r = (x0, y0, x1 - x0, y1 - y0);
            if !clipped.contains(&r) {
                clipped.push(r);
            }
        }
    }
    if clipped.is_empty() {
        return clipped;
    }
    let total_area: usize = clipped.iter().map(|r| r.2 as usize * r.3 as usize).sum();
    if clipped.len() > 32 || (clipped.len() > 1 && total_area > (fb_w as usize * fb_h as usize * 3) / 4) {
        let min_x = clipped.iter().map(|r| r.0).min().unwrap_or(0);
        let min_y = clipped.iter().map(|r| r.1).min().unwrap_or(0);
        let max_x = clipped.iter().map(|r| r.0 + r.2).max().unwrap_or(fb_w);
        let max_y = clipped.iter().map(|r| r.1 + r.3).max().unwrap_or(fb_h);
        return vec![(min_x, min_y, max_x - min_x, max_y - min_y)];
    }
    clipped
}

struct ShmFramebuffer {
    path: PathBuf,
    ptr: *mut libc::c_void,
    len: usize,
    w: u16,
    h: u16,
    depth: u8,
    name: String,
}

impl ShmFramebuffer {
    fn create(dir: &Path, name: &str, w: u16, h: u16, depth: u8) -> Result<Self, String> {
        use std::os::unix::fs::OpenOptionsExt;
        use std::os::unix::io::AsRawFd;

        let bpp = if depth == 16 { 2usize } else { 4usize };
        let len = (w as usize)
            .checked_mul(h as usize)
            .and_then(|v| v.checked_mul(bpp))
            .filter(|&v| v > 0 && v <= UC3_HOST_MAX_FRAME)
            .ok_or_else(|| format!("invalid shm geometry {w}x{h}@{depth}"))?;
        let path = dir.join(name);
        let file = fs::OpenOptions::new()
            .read(true)
            .write(true)
            .create_new(true)
            .mode(0o600)
            .open(&path)
            .map_err(|e| format!("create shm {}: {e}", path.display()))?;
        if let Err(e) = file.set_len(len as u64) {
            let _ = fs::remove_file(&path);
            return Err(format!("ftruncate shm {}: {e}", path.display()));
        }
        let ptr = unsafe {
            libc::mmap(
                std::ptr::null_mut(),
                len,
                libc::PROT_READ | libc::PROT_WRITE,
                libc::MAP_SHARED,
                file.as_raw_fd(),
                0,
            )
        };
        if ptr == libc::MAP_FAILED {
            let err = std::io::Error::last_os_error();
            let _ = fs::remove_file(&path);
            return Err(format!("mmap shm {}: {err}", path.display()));
        }
        Ok(Self {
            path,
            ptr,
            len,
            w,
            h,
            depth,
            name: name.to_string(),
        })
    }

    fn as_mut_slice(&mut self) -> &mut [u8] {
        // SAFETY: `ptr` is valid RW mmap'd storage of `len` bytes for the lifetime of `self`.
        unsafe { std::slice::from_raw_parts_mut(self.ptr as *mut u8, self.len) }
    }
}

impl Drop for ShmFramebuffer {
    fn drop(&mut self) {
        if !self.ptr.is_null() && self.len > 0 {
            unsafe {
                let _ = libc::munmap(self.ptr, self.len);
            }
            self.ptr = std::ptr::null_mut();
        }
        let _ = fs::remove_file(&self.path);
    }
}

pub struct RfbSession {
    pub channel_id: u16,
    pub epoch: u32,
    pub width: u16,
    pub height: u16,
    pub pixel_depth: u8,
    pub resize_seq: u16,

    mux_ready: bool,
    stage: RfbStage,
    rfb_buf: Vec<u8>,
    rfb_off: usize,
    fb: Vec<u8>,
    fb_w: u16,
    fb_h: u16,
    has_pixels: bool,
    dirty_full: bool,
    dirty_rects: Vec<(u16, u16, u16, u16)>,
    need_full_frame: bool,
    rfb_update_in_flight: bool,
    prefetched_while_pending: bool,
    pending_credit_rev: Option<u32>,
    idle_streak: u8,
    next_update_at: Option<Instant>,
    last_pending_prefetch_at: Option<Instant>,
    revision: u32,
    screens: Vec<ScreenInfo>,
    has_server_screens: bool,
    pending_resize: Option<(u16, u16, u16)>,
    pending_fbu: Option<PendingFbu>,

    shm_dir: Option<PathBuf>,
    shm_gen: u32,
    shm_fb: Option<ShmFramebuffer>,
    prev_shm_fb: Option<ShmFramebuffer>,

    focused: bool,
    paused: bool,
    input: InputState,
    pressed_keys: HashMap<u8, u32>,
    clip_armed_until: Option<Instant>,
    clip_req_id: u16,

    out_mux: VecDeque<Vec<u8>>,
    out_uc3: VecDeque<Vec<u8>>,
    tight: TightDecoder,
    rx_rfb_bytes: u64,
    raw_rects: u64,
    pub closed: bool,
    pub total_fb_bytes: usize,
}

impl Drop for RfbSession {
    fn drop(&mut self) {
        if self.stage == RfbStage::Running
            && std::env::var("UC_RFB_STATS").as_deref() == Ok("1")
        {
            eprintln!(
                "[RFB-STATS] mode={} ch={} wire_bytes={} rects_raw={} tight_fill={} tight_jpeg={} tight_copy={} tight_palette={} tight_gradient={}",
                if rfb_use_tight() { "tight" } else { "raw" },
                self.channel_id,
                self.rx_rfb_bytes,
                self.raw_rects,
                self.tight.stats.fill_rects,
                self.tight.stats.jpeg_rects,
                self.tight.stats.copy_rects,
                self.tight.stats.palette_rects,
                self.tight.stats.gradient_rects,
            );
        }
    }
}

impl RfbSession {
    pub fn new(channel_id: u16, epoch: u32, open: OpenReq) -> Self {
        Self {
            channel_id,
            epoch,
            width: open.width,
            height: open.height,
            pixel_depth: open.depth,
            resize_seq: 0,
            mux_ready: false,
            stage: RfbStage::Version,
            rfb_buf: Vec::new(),
            rfb_off: 0,
            fb: Vec::new(),
            fb_w: 0,
            fb_h: 0,
            has_pixels: false,
            dirty_full: true,
            dirty_rects: Vec::new(),
            need_full_frame: true,
            rfb_update_in_flight: false,
            prefetched_while_pending: false,
            pending_credit_rev: None,
            idle_streak: 0,
            next_update_at: None,
            last_pending_prefetch_at: None,
            revision: 0,
            screens: Vec::new(),
            has_server_screens: false,
            pending_resize: None,
            pending_fbu: None,
            shm_dir: None,
            shm_gen: 0,
            shm_fb: None,
            prev_shm_fb: None,
            focused: false,
            paused: false,
            input: InputState::default(),
            pressed_keys: HashMap::new(),
            clip_armed_until: None,
            clip_req_id: 0,
            out_mux: VecDeque::new(),
            out_uc3: VecDeque::new(),
            tight: TightDecoder::new(),
            rx_rfb_bytes: 0,
            raw_rects: 0,
            closed: false,
            total_fb_bytes: 0,
        }
    }

    pub fn set_shm_dir(&mut self, dir: Option<PathBuf>) {
        self.shm_dir = dir;
    }

    #[inline]
    fn rfb_slice(&self) -> &[u8] {
        &self.rfb_buf[self.rfb_off..]
    }

    #[inline]
    fn rfb_len(&self) -> usize {
        self.rfb_buf.len() - self.rfb_off
    }

    #[inline]
    fn rfb_consume(&mut self, n: usize) {
        self.rfb_off += n;
        if self.rfb_off >= self.rfb_buf.len() {
            self.rfb_buf.clear();
            self.rfb_off = 0;
        } else if self.rfb_off >= 65536 && self.rfb_off * 2 >= self.rfb_buf.len() {
            let rem = self.rfb_buf.len() - self.rfb_off;
            self.rfb_buf.copy_within(self.rfb_off.., 0);
            self.rfb_buf.truncate(rem);
            self.rfb_off = 0;
        }
    }

    pub fn feed_mux_ready(&mut self) {
        self.mux_ready = true;
    }

    pub fn feed_rfb_bytes(&mut self, data: &[u8], aggregate_fb: &mut usize) -> Result<(), String> {
        if self.closed {
            return Ok(());
        }
        if self.rfb_len() + data.len() > MAX_RFB_BUF_BYTES {
            return Err("RFB receive buffer overflow".into());
        }
        if self.rfb_off > 0 && self.rfb_buf.len() + data.len() > MAX_RFB_BUF_BYTES {
            let rem = self.rfb_buf.len() - self.rfb_off;
            self.rfb_buf.copy_within(self.rfb_off.., 0);
            self.rfb_buf.truncate(rem);
            self.rfb_off = 0;
        }
        self.rfb_buf.extend_from_slice(data);
        if self.stage == RfbStage::Running {
            self.rx_rfb_bytes += data.len() as u64;
        }
        loop {
            match self.stage {
                RfbStage::Version => {
                    if self.rfb_len() < 12 {
                        return Ok(());
                    }
                    let ver = self.rfb_slice()[..12].to_vec();
                    self.rfb_consume(12);
                    if !ver.starts_with(b"RFB ") || ver[11] != b'\n' {
                        return Err("invalid RFB banner".into());
                    }
                    self.out_mux.push_back(b"RFB 003.008\n".to_vec());
                    self.stage = RfbStage::SecTypes;
                }
                RfbStage::SecTypes => {
                    if self.rfb_len() == 0 {
                        return Ok(());
                    }
                    let s = self.rfb_slice();
                    let n = s[0] as usize;
                    if n == 0 {
                        if s.len() < 5 {
                            return Ok(());
                        }
                        let rlen = u32::from_be_bytes([s[1], s[2], s[3], s[4]]) as usize;
                        if rlen > 4096 {
                            return Err("oversized RFB security refusal".into());
                        }
                        if s.len() < 5 + rlen {
                            return Ok(());
                        }
                        let reason = String::from_utf8_lossy(&s[5..5 + rlen]).into_owned();
                        self.rfb_consume(5 + rlen);
                        return Err(format!("RFB security refused: {reason}"));
                    }
                    if s.len() < 1 + n {
                        return Ok(());
                    }
                    let has_none = s[1..1 + n].contains(&1);
                    self.rfb_consume(1 + n);
                    if !has_none {
                        return Err("RFB None security type unavailable".into());
                    }
                    self.out_mux.push_back(vec![1u8]);
                    self.stage = RfbStage::SecResult;
                }
                RfbStage::SecResult => {
                    if self.rfb_len() < 4 {
                        return Ok(());
                    }
                    let s = self.rfb_slice();
                    let res = u32::from_be_bytes([s[0], s[1], s[2], s[3]]);
                    self.rfb_consume(4);
                    if res != 0 {
                        return Err(format!("RFB security failed: {res}"));
                    }
                    self.out_mux.push_back(vec![1u8]); // ClientInit(shared=1)
                    self.stage = RfbStage::ServerInit;
                }
                RfbStage::ServerInit => {
                    if self.rfb_len() < 24 {
                        return Ok(());
                    }
                    let s = self.rfb_slice();
                    let w = u16::from_be_bytes([s[0], s[1]]);
                    let h = u16::from_be_bytes([s[2], s[3]]);
                    let name_len = u32::from_be_bytes([s[20], s[21], s[22], s[23]]) as usize;
                    if name_len > 65536 {
                        return Err("oversized RFB desktop name".into());
                    }
                    if s.len() < 24 + name_len {
                        return Ok(());
                    }
                    self.rfb_consume(24 + name_len);
                    self.init_fb(w, h, aggregate_fb)?;
                    self.stage = RfbStage::Running;
                    let mut init_cmds = Vec::with_capacity(44);
                    init_cmds.extend_from_slice(&rfb_set_pixel_format_32le());
                    init_cmds.extend_from_slice(&rfb_set_encodings());
                    self.out_mux.push_back(init_cmds);
                    if (w, h) != (self.width, self.height) {
                        self.width = w;
                        self.height = h;
                        self.emit_resized(w, h, 0);
                    }
                    self.maybe_send_resize();
                    self.maybe_request_update();
                }
                RfbStage::Running => {
                    if !self.parse_server_msg(aggregate_fb)? {
                        return Ok(());
                    }
                }
            }
        }
    }

    fn init_fb(&mut self, w: u16, h: u16, aggregate_fb: &mut usize) -> Result<(), String> {
        if !(UC3_MIN_WIDTH..=UC3_MAX_WIDTH).contains(&w)
            || !(UC3_MIN_HEIGHT..=UC3_MAX_HEIGHT).contains(&h)
        {
            return Err(format!("invalid RFB framebuffer geometry {w}x{h}"));
        }
        let need = w as usize * h as usize * 4;
        let next_total = aggregate_fb.saturating_sub(self.total_fb_bytes) + need;
        if next_total > MAX_AGGREGATE_FB_BYTES {
            return Err(format!("aggregate RFB framebuffer limit exceeded for {w}x{h}"));
        }
        *aggregate_fb = next_total;
        self.total_fb_bytes = need;
        self.fb_w = w;
        self.fb_h = h;
        self.fb.resize(need, 0);
        self.fb.fill(0);
        self.has_pixels = false;
        self.dirty_full = true;
        self.dirty_rects.clear();
        self.need_full_frame = true;
        self.prefetched_while_pending = false;
        self.pending_credit_rev = None;
        self.idle_streak = 0;
        self.next_update_at = None;
        self.last_pending_prefetch_at = None;
        Ok(())
    }

    fn emit_resized(&mut self, w: u16, h: u16, flags: u16) {
        let mut p = [0u8; 6];
        p[0..2].copy_from_slice(&w.to_be_bytes());
        p[2..4].copy_from_slice(&h.to_be_bytes());
        p[4..6].copy_from_slice(&flags.to_be_bytes());
        self.out_uc3
            .push_back(pack_host_msg(UC3H_RESIZED, 0, &p));
    }

    fn parse_server_msg(&mut self, aggregate_fb: &mut usize) -> Result<bool, String> {
        if self.pending_fbu.is_some() {
            return self.parse_fb_update(aggregate_fb);
        }
        let Some(&msg_type) = self.rfb_slice().first() else {
            return Ok(false);
        };
        match msg_type {
            RFB_S2C_FB_UPDATE => self.parse_fb_update(aggregate_fb),
            RFB_S2C_SET_CMAP => {
                let s = self.rfb_slice();
                if s.len() < 6 {
                    return Ok(false);
                }
                let count = u16::from_be_bytes([s[4], s[5]]) as usize;
                if count > 4096 {
                    return Err("oversized RFB SetColourMapEntries".into());
                }
                let total = 6 + count * 6;
                if s.len() < total {
                    return Ok(false);
                }
                self.rfb_consume(total);
                Ok(true)
            }
            RFB_S2C_BELL => {
                self.rfb_consume(1);
                Ok(true)
            }
            RFB_S2C_SERVER_CUT_TEXT => {
                let s = self.rfb_slice();
                if s.len() < 8 {
                    return Ok(false);
                }
                let len = u32::from_be_bytes([s[4], s[5], s[6], s[7]]) as usize;
                if len > 16 * 1024 * 1024 {
                    return Err("oversized RFB ServerCutText".into());
                }
                if s.len() < 8 + len {
                    return Ok(false);
                }
                let armed = self.focused
                    && self
                        .clip_armed_until
                        .is_some_and(|deadline| Instant::now() <= deadline);
                let text = if armed {
                    s[8..8 + len].to_vec()
                } else {
                    Vec::new()
                };
                self.rfb_consume(8 + len);
                if armed {
                    let req_id = self.clip_req_id;
                    self.clip_armed_until = None;
                    self.clip_req_id = 0;
                    let safe = truncate_utf8(&text, UC3_CLIP_MAX_BYTES);
                    self.out_uc3
                        .push_back(pack_host_msg(UC3H_CLIP_DATA, req_id, &safe));
                }
                Ok(true)
            }
            other => Err(format!("unknown RFB server message type {other}")),
        }
    }

    fn parse_fb_update(&mut self, aggregate_fb: &mut usize) -> Result<bool, String> {
        if self.pending_fbu.is_none() {
            if self.rfb_len() < 4 {
                return Ok(false);
            }
            let s = self.rfb_slice();
            let num_rects = u16::from_be_bytes([s[2], s[3]]);
            if num_rects as usize > MAX_RFB_RECTS_PER_UPDATE {
                return Err(format!("excessive RFB rect count {num_rects}"));
            }
            self.rfb_consume(4);
            self.pending_fbu = Some(PendingFbu {
                remaining: num_rects,
                pixels_seen: 0,
                changed_pixels: 0,
                resized: None,
            });
        }

        loop {
            let remaining = self.pending_fbu.as_ref().unwrap().remaining;
            if remaining == 0 {
                break;
            }
            if self.rfb_len() < 12 {
                return Ok(false);
            }
            let (x, y, w, h, enc) = {
                let s = self.rfb_slice();
                (
                    u16::from_be_bytes([s[0], s[1]]),
                    u16::from_be_bytes([s[2], s[3]]),
                    u16::from_be_bytes([s[4], s[5]]),
                    u16::from_be_bytes([s[6], s[7]]),
                    i32::from_be_bytes([s[8], s[9], s[10], s[11]]),
                )
            };

            if enc == RFB_ENC_LAST_RECT {
                self.rfb_consume(12);
                self.pending_fbu.as_mut().unwrap().remaining = 0;
                break;
            } else if enc == RFB_ENC_RAW {
                let sw = self.fb_w as usize;
                let sh = self.fb_h as usize;
                if x as usize + w as usize > sw || y as usize + h as usize > sh {
                    return Err("RFB Raw rect out of bounds".into());
                }
                let px_cnt = w as usize * h as usize;
                let nbytes = px_cnt * 4;
                if self.rfb_len() < 12 + nbytes {
                    return Ok(false);
                }
                let state = self.pending_fbu.as_mut().unwrap();
                if state.pixels_seen + px_cnt > 4 * sw * sh {
                    return Err("RFB Raw pixel area exceeds update limit".into());
                }
                state.pixels_seen += px_cnt;
                state.remaining -= 1;
                if w > 0 && h > 0 {
                    let base = self.rfb_off + 12;
                    let row_bytes = w as usize * 4;
                    let mut changed_px = 0usize;
                    let mut dirty_bands: Vec<(u16, u16)> = Vec::new();
                    {
                        let src = &self.rfb_buf[base..base + nbytes];
                        if !self.has_pixels || self.dirty_full {
                            if x == 0 && w as usize == sw {
                                let dst_off = y as usize * sw * 4;
                                le_xrgb8888_to_mac_be_argb32(
                                    src,
                                    &mut self.fb[dst_off..dst_off + nbytes],
                                );
                            } else {
                                for row in 0..h as usize {
                                    let dst_off = ((y as usize + row) * sw + x as usize) * 4;
                                    let src_off = row * row_bytes;
                                    le_xrgb8888_to_mac_be_argb32(
                                        &src[src_off..src_off + row_bytes],
                                        &mut self.fb[dst_off..dst_off + row_bytes],
                                    );
                                }
                            }
                            dirty_bands.push((0, h));
                            changed_px = px_cnt;
                        } else {
                            let mut band_start: Option<usize> = None;
                            for row in 0..h as usize {
                                let dst_off = ((y as usize + row) * sw + x as usize) * 4;
                                let src_off = row * row_bytes;
                                let src_row = &src[src_off..src_off + row_bytes];
                                if le_xrgb8888_to_mac_be_argb32_diff(
                                    src_row,
                                    &mut self.fb[dst_off..dst_off + row_bytes],
                                ) {
                                    band_start.get_or_insert(row);
                                } else if let Some(bs) = band_start.take() {
                                    let bh = (row - bs) as u16;
                                    dirty_bands.push((bs as u16, bh));
                                    changed_px += bh as usize * w as usize;
                                }
                            }
                            if let Some(bs) = band_start {
                                let bh = (h as usize - bs) as u16;
                                dirty_bands.push((bs as u16, bh));
                                changed_px += bh as usize * w as usize;
                            }
                        }
                    }
                    self.has_pixels = true;
                    for (bs, bh) in dirty_bands {
                        self.record_dirty(x, y + bs, w, bh);
                    }
                    self.pending_fbu.as_mut().unwrap().changed_pixels += changed_px;
                }
                self.raw_rects += 1;
                self.rfb_consume(12 + nbytes);
            } else if enc == RFB_ENC_TIGHT {
                let sw = self.fb_w as usize;
                let sh = self.fb_h as usize;
                if x as usize + w as usize > sw || y as usize + h as usize > sh {
                    return Err("RFB Tight rect out of bounds".into());
                }
                let Some(rect_len) = TightDecoder::probe_rect_len(&self.rfb_slice()[12..], w, h)? else {
                    return Ok(false);
                };
                let px_cnt = w as usize * h as usize;
                let state = self.pending_fbu.as_mut().unwrap();
                if state.pixels_seen + px_cnt > 4 * sw * sh {
                    return Err("RFB Tight pixel area exceeds update limit".into());
                }
                state.pixels_seen += px_cnt;
                state.remaining -= 1;

                let full_overwrite = !self.has_pixels || self.dirty_full;
                let base = self.rfb_off + 12;
                let mut changed_px = 0usize;
                let mut dirty_bands: Vec<(u16, u16)> = Vec::new();
                if w > 0 && h > 0 {
                    let src_be32 = self.tight.decode_rect(&self.rfb_buf[base..base + rect_len], w, h)?;
                    let row_bytes = w as usize * 4;
                    if full_overwrite {
                        if x == 0 && w as usize == sw {
                            let dst_off = y as usize * sw * 4;
                            self.fb[dst_off..dst_off + px_cnt * 4].copy_from_slice(src_be32);
                        } else {
                            for row in 0..h as usize {
                                let dst_off = ((y as usize + row) * sw + x as usize) * 4;
                                let src_off = row * row_bytes;
                                self.fb[dst_off..dst_off + row_bytes]
                                    .copy_from_slice(&src_be32[src_off..src_off + row_bytes]);
                            }
                        }
                        dirty_bands.push((0, h));
                        changed_px = px_cnt;
                    } else {
                        let mut band_start: Option<usize> = None;
                        for row in 0..h as usize {
                            let dst_off = ((y as usize + row) * sw + x as usize) * 4;
                            let src_off = row * row_bytes;
                            let srow = &src_be32[src_off..src_off + row_bytes];
                            let drow = &mut self.fb[dst_off..dst_off + row_bytes];
                            if drow != srow {
                                drow.copy_from_slice(srow);
                                band_start.get_or_insert(row);
                            } else if let Some(bs) = band_start.take() {
                                let bh = (row - bs) as u16;
                                dirty_bands.push((bs as u16, bh));
                                changed_px += bh as usize * w as usize;
                            }
                        }
                        if let Some(bs) = band_start {
                            let bh = (h as usize - bs) as u16;
                            dirty_bands.push((bs as u16, bh));
                            changed_px += bh as usize * w as usize;
                        }
                    }
                    self.has_pixels = true;
                    for (bs, bh) in dirty_bands {
                        self.record_dirty(x, y + bs, w, bh);
                    }
                    self.pending_fbu.as_mut().unwrap().changed_pixels += changed_px;
                }
                self.rfb_consume(12 + rect_len);
            } else if enc == RFB_ENC_COPYRECT {
                if self.rfb_len() < 16 {
                    return Ok(false);
                }
                let (sx, sy) = {
                    let s = self.rfb_slice();
                    (
                        u16::from_be_bytes([s[12], s[13]]),
                        u16::from_be_bytes([s[14], s[15]]),
                    )
                };
                let sw = self.fb_w as usize;
                let sh = self.fb_h as usize;
                if sx as usize + w as usize > sw
                    || sy as usize + h as usize > sh
                    || x as usize + w as usize > sw
                    || y as usize + h as usize > sh
                {
                    return Err("RFB CopyRect out of bounds".into());
                }
                let px_cnt = w as usize * h as usize;
                let state = self.pending_fbu.as_mut().unwrap();
                if state.pixels_seen + px_cnt > 4 * sw * sh {
                    return Err("RFB CopyRect pixel area exceeds limit".into());
                }
                state.pixels_seen += px_cnt;
                state.remaining -= 1;
                self.rfb_consume(16);
                if w > 0 && h > 0 {
                    let mut tmp = vec![0u8; px_cnt * 4];
                    for row in 0..h as usize {
                        let src_off = ((sy as usize + row) * sw + sx as usize) * 4;
                        tmp[row * w as usize * 4..(row + 1) * w as usize * 4]
                            .copy_from_slice(&self.fb[src_off..src_off + w as usize * 4]);
                    }
                    for row in 0..h as usize {
                        let dst_off = ((y as usize + row) * sw + x as usize) * 4;
                        self.fb[dst_off..dst_off + w as usize * 4].copy_from_slice(
                            &tmp[row * w as usize * 4..(row + 1) * w as usize * 4],
                        );
                    }
                    self.has_pixels = true;
                    self.record_dirty(x, y, w, h);
                    self.pending_fbu.as_mut().unwrap().changed_pixels += px_cnt;
                }
            } else if enc == RFB_ENC_DESKTOP_SIZE {
                self.rfb_consume(12);
                if w != self.fb_w || h != self.fb_h {
                    self.init_fb(w, h, aggregate_fb)?;
                    self.pending_fbu.as_mut().unwrap().resized = Some((w, h));
                }
                self.pending_fbu.as_mut().unwrap().remaining -= 1;
            } else if enc == RFB_ENC_EXTENDED_DESKTOP_SIZE {
                if self.rfb_len() < 16 {
                    return Ok(false);
                }
                let n_screens = self.rfb_slice()[12] as usize;
                let total_len = 16 + n_screens * 16;
                if self.rfb_len() < total_len {
                    return Ok(false);
                }
                let mut screens = Vec::with_capacity(n_screens);
                {
                    let s = self.rfb_slice();
                    for i in 0..n_screens {
                        let off = 16 + i * 16;
                        let b = &s[off..off + 16];
                        screens.push(ScreenInfo {
                            screen_id: u32::from_be_bytes([b[0], b[1], b[2], b[3]]),
                            x: u16::from_be_bytes([b[4], b[5]]),
                            y: u16::from_be_bytes([b[6], b[7]]),
                            width: u16::from_be_bytes([b[8], b[9]]),
                            height: u16::from_be_bytes([b[10], b[11]]),
                            flags: u32::from_be_bytes([b[12], b[13], b[14], b[15]]),
                        });
                    }
                }
                self.rfb_consume(total_len);
                if !screens.is_empty() {
                    self.screens = screens;
                    self.has_server_screens = true;
                }
                if x == 1 && y != 0 {
                    // Server refused client SetDesktopSize; re-sync guest geometry cleanly.
                    self.pending_fbu.as_mut().unwrap().resized = Some((self.fb_w, self.fb_h));
                } else if (x == 0 || (x == 1 && y == 0))
                    && (w != self.fb_w || h != self.fb_h || w != self.width || h != self.height)
                {
                    if w != self.fb_w || h != self.fb_h {
                        self.init_fb(w, h, aggregate_fb)?;
                    }
                    self.pending_fbu.as_mut().unwrap().resized = Some((w, h));
                }
                self.pending_fbu.as_mut().unwrap().remaining -= 1;
            } else {
                return Err(format!("unsupported RFB encoding {enc}"));
            }
        }

        let finished = self.pending_fbu.take().unwrap();
        self.rfb_update_in_flight = false;
        let now = Instant::now();
        if self.pending_credit_rev.is_some() {
            self.prefetched_while_pending = true;
            self.last_pending_prefetch_at = Some(now);
        }
        if finished.resized.is_some() || finished.changed_pixels > 0 || self.dirty_full {
            self.idle_streak = 0;
            self.next_update_at = None;
        } else {
            self.idle_streak = self.idle_streak.saturating_add(1);
            self.next_update_at = Some(now + idle_backoff_delay(self.idle_streak));
        }
        if let Some((rw, rh)) = finished.resized {
            self.width = rw;
            self.height = rh;
            self.dirty_full = true;
            self.need_full_frame = true;
            self.emit_resized(rw, rh, 0);
        }
        self.maybe_send_resize();
        self.maybe_emit_frame();
        self.maybe_request_update();
        Ok(true)
    }

    fn wake_interactive(&mut self) {
        self.idle_streak = 0;
        self.next_update_at = None;
        self.maybe_request_update();
    }

    fn record_dirty(&mut self, x: u16, y: u16, w: u16, h: u16) {
        if self.dirty_full || w == 0 || h == 0 {
            return;
        }
        self.dirty_rects.push((x, y, w, h));
        if self.dirty_rects.len() >= MAX_DIRTY_RECTS {
            self.dirty_full = true;
            self.dirty_rects.clear();
        }
    }

    fn maybe_send_resize(&mut self) {
        if self.closed || self.stage != RfbStage::Running || !self.has_server_screens {
            return;
        }
        if let Some((w, h, _seq)) = self.pending_resize.take() {
            self.out_mux
                .push_back(rfb_set_desktop_size(w, h, &self.screens));
        }
    }

    fn maybe_request_update(&mut self) {
        if self.closed
            || self.paused
            || self.rfb_update_in_flight
            || self.stage != RfbStage::Running
            || self.fb_w == 0
            || self.fb_h == 0
        {
            return;
        }
        let now = Instant::now();
        if self.next_update_at.is_some_and(|at| now < at) {
            return;
        }
        if self.pending_credit_rev.is_some() {
            if self.prefetched_while_pending {
                if let Some(last) = self.last_pending_prefetch_at {
                    let allow_at = last + Duration::from_millis(33);
                    if now < allow_at {
                        self.next_update_at = Some(allow_at);
                        return;
                    }
                }
            }
            self.last_pending_prefetch_at = Some(now);
        }
        self.next_update_at = None;
        let inc = !self.need_full_frame;
        self.need_full_frame = false;
        self.rfb_update_in_flight = true;
        self.out_mux
            .push_back(rfb_fb_update_req(inc, 0, 0, self.fb_w, self.fb_h).to_vec());
    }

    fn ensure_shm_fb(&mut self) -> Option<&mut ShmFramebuffer> {
        let dir = self.shm_dir.as_ref()?;
        let need_new = self.shm_fb.as_ref().is_none_or(|s| {
            s.w != self.fb_w || s.h != self.fb_h || s.depth != self.pixel_depth
        });
        if need_new {
            self.shm_gen = self.shm_gen.wrapping_add(1).max(1);
            let name = format!(
                "ucfb-{}-{}-{}-{}.shm",
                std::process::id(),
                self.channel_id,
                self.epoch,
                self.shm_gen
            );
            match ShmFramebuffer::create(dir, &name, self.fb_w, self.fb_h, self.pixel_depth) {
                Ok(new_fb) => {
                    self.prev_shm_fb = self.shm_fb.take();
                    self.shm_fb = Some(new_fb);
                    self.dirty_full = true;
                }
                Err(e) => {
                    eprintln!("uc-supervisor shm fb disabled for ch={}: {e}", self.channel_id);
                    return None;
                }
            }
        }
        self.shm_fb.as_mut()
    }

    fn maybe_emit_frame(&mut self) {
        if self.closed
            || self.paused
            || !self.has_pixels
            || self.pending_credit_rev.is_some()
            || self.fb_w == 0
            || self.fb_h == 0
            || (self.fb_w, self.fb_h) != (self.width, self.height)
        {
            return;
        }
        let has_shm = self.shm_dir.is_some() && self.ensure_shm_fb().is_some();
        let (rects, mut flags) = if self.dirty_full {
            (vec![(0, 0, self.fb_w, self.fb_h)], UC3H_FRAME_FULL)
        } else {
            (coalesce_rects(&self.dirty_rects, self.fb_w, self.fb_h), 0u16)
        };
        if rects.is_empty() {
            return;
        }
        if self.pixel_depth == 16 {
            flags |= UC3H_FRAME_DEPTH16;
        }
        self.dirty_rects.clear();
        self.dirty_full = false;
        self.prefetched_while_pending = false;
        self.revision += 1;
        let rev = self.revision;
        self.pending_credit_rev = Some(rev);

        let fb_w = self.fb_w;
        let fb_h = self.fb_h;
        let depth = self.pixel_depth;
        let src_stride = fb_w as usize * 4;
        let bpp_out = if depth == 16 { 2 } else { 4 };

        if has_shm {
            if let Some(mut shm) = self.shm_fb.take() {
                let dst_stride = fb_w as usize * bpp_out;
                let shm_slice = shm.as_mut_slice();
                for &(rx, ry, rw, rh) in &rects {
                    if depth == 32 && rx == 0 && rw == fb_w {
                        let total_bytes = rw as usize * rh as usize * 4;
                        let s0 = ry as usize * src_stride;
                        shm_slice[s0..s0 + total_bytes]
                            .copy_from_slice(&self.fb[s0..s0 + total_bytes]);
                    } else {
                        for row in 0..rh as usize {
                            let s0 = (ry as usize + row) * src_stride + rx as usize * 4;
                            let d0 = (ry as usize + row) * dst_stride + rx as usize * bpp_out;
                            let src_px = &self.fb[s0..s0 + rw as usize * 4];
                            let dst_px = &mut shm_slice[d0..d0 + rw as usize * bpp_out];
                            if depth == 16 {
                                mac_be_argb32_to_mac_be_rgb555(src_px, dst_px);
                            } else {
                                dst_px.copy_from_slice(src_px);
                            }
                        }
                    }
                }
                std::sync::atomic::fence(std::sync::atomic::Ordering::Release);
                flags |= UC3H_FRAME_SHM;
                let name_bytes = shm.name.as_bytes();
                let mut payload = Vec::with_capacity(13 + name_bytes.len() + rects.len() * 8);
                payload.extend_from_slice(&rev.to_be_bytes());
                payload.extend_from_slice(&fb_w.to_be_bytes());
                payload.extend_from_slice(&fb_h.to_be_bytes());
                payload.extend_from_slice(&flags.to_be_bytes());
                payload.extend_from_slice(&(rects.len() as u16).to_be_bytes());
                payload.push(name_bytes.len() as u8);
                payload.extend_from_slice(name_bytes);
                for (rx, ry, rw, rh) in rects {
                    payload.extend_from_slice(&rx.to_be_bytes());
                    payload.extend_from_slice(&ry.to_be_bytes());
                    payload.extend_from_slice(&rw.to_be_bytes());
                    payload.extend_from_slice(&rh.to_be_bytes());
                }
                self.shm_fb = Some(shm);
                self.out_uc3
                    .push_back(pack_host_msg(UC3H_FRAME, self.resize_seq, &payload));
                return;
            }
        }

        let px_payload_bytes: usize = rects
            .iter()
            .map(|&(_rx, _ry, rw, rh)| 8 + rw as usize * rh as usize * bpp_out)
            .sum();
        let mut payload = vec![0u8; 12 + px_payload_bytes];
        payload[0..4].copy_from_slice(&rev.to_be_bytes());
        payload[4..6].copy_from_slice(&fb_w.to_be_bytes());
        payload[6..8].copy_from_slice(&fb_h.to_be_bytes());
        payload[8..10].copy_from_slice(&flags.to_be_bytes());
        payload[10..12].copy_from_slice(&(rects.len() as u16).to_be_bytes());

        let mut off = 12usize;
        for (rx, ry, rw, rh) in rects {
            payload[off..off + 2].copy_from_slice(&rx.to_be_bytes());
            payload[off + 2..off + 4].copy_from_slice(&ry.to_be_bytes());
            payload[off + 4..off + 6].copy_from_slice(&rw.to_be_bytes());
            payload[off + 6..off + 8].copy_from_slice(&rh.to_be_bytes());
            off += 8;
            let row_in_bytes = rw as usize * 4;
            let row_out_bytes = rw as usize * bpp_out;
            if depth == 32 && rx == 0 && rw == fb_w {
                let total_bytes = rw as usize * rh as usize * 4;
                let s0 = ry as usize * src_stride;
                payload[off..off + total_bytes].copy_from_slice(&self.fb[s0..s0 + total_bytes]);
                off += total_bytes;
            } else {
                for row in 0..rh as usize {
                    let s0 = (ry as usize + row) * src_stride + rx as usize * 4;
                    let src_px = &self.fb[s0..s0 + row_in_bytes];
                    let dst_px = &mut payload[off..off + row_out_bytes];
                    if depth == 16 {
                        mac_be_argb32_to_mac_be_rgb555(src_px, dst_px);
                    } else {
                        dst_px.copy_from_slice(src_px);
                    }
                    off += row_out_bytes;
                }
            }
        }
        self.out_uc3
            .push_back(pack_host_msg(UC3H_FRAME, self.resize_seq, &payload));
    }

    pub fn release_all(&mut self) {
        if self.stage != RfbStage::Running {
            return;
        }
        let mut out = Vec::new();
        for (_vkey, ks) in self.pressed_keys.drain() {
            out.extend_from_slice(&rfb_key_event(false, ks));
        }
        for (_down, sym) in self.input.release_all_modifiers() {
            out.extend_from_slice(&rfb_key_event(false, sym));
        }
        if self.input.buttons != 0 {
            self.input.buttons = 0;
            out.extend_from_slice(&rfb_pointer_event(0, self.input.pointer_x, self.input.pointer_y));
        }
        if !out.is_empty() {
            self.out_mux.push_back(out);
        }
    }

    pub fn handle_uc3(&mut self, msg: HostMsg) -> Result<(), String> {
        match msg.msg_type {
            UC3H_PRESENT => {
                if msg.payload.len() != 4 {
                    return Err("invalid UC3H_PRESENT".into());
                }
                let rev = u32::from_be_bytes([
                    msg.payload[0],
                    msg.payload[1],
                    msg.payload[2],
                    msg.payload[3],
                ]);
                if self.pending_credit_rev == Some(rev) {
                    self.pending_credit_rev = None;
                    self.prefetched_while_pending = false;
                    self.last_pending_prefetch_at = None;
                    if self.idle_streak == 0 {
                        self.next_update_at = None;
                    }
                }
                if (msg.flags & UC3H_PRESENT_DROPPED) != 0 {
                    self.dirty_full = true;
                    self.need_full_frame = true;
                    self.idle_streak = 0;
                    self.next_update_at = None;
                }
                self.maybe_emit_frame();
                self.maybe_request_update();
            }
            UC3H_REFRESH => {
                self.dirty_full = true;
                self.need_full_frame = true;
                self.maybe_emit_frame();
                self.wake_interactive();
            }
            UC3H_PAUSE => {
                if msg.payload.len() != 1 {
                    return Err("invalid UC3H_PAUSE".into());
                }
                let pause = msg.payload[0] != 0;
                if pause != self.paused {
                    self.paused = pause;
                    if !self.paused {
                        self.dirty_full = true;
                        self.need_full_frame = true;
                        self.maybe_emit_frame();
                        self.wake_interactive();
                    }
                }
            }
            UC3H_FOCUS => {
                if msg.payload.len() != 1 {
                    return Err("invalid UC3H_FOCUS".into());
                }
                let foc = msg.payload[0] != 0;
                if foc != self.focused {
                    self.focused = foc;
                    if !foc {
                        self.release_all();
                        self.clip_armed_until = None;
                        self.clip_req_id = 0;
                    } else {
                        self.wake_interactive();
                    }
                }
            }
            UC3H_MENU => {
                if msg.payload.len() != 1 {
                    return Err("invalid UC3H_MENU".into());
                }
                if msg.payload[0] != 0 {
                    self.release_all();
                }
            }
            UC3H_RESIZE => {
                if msg.payload.len() != 6 {
                    return Err("invalid UC3H_RESIZE".into());
                }
                let w = u16::from_be_bytes([msg.payload[0], msg.payload[1]]);
                let h = u16::from_be_bytes([msg.payload[2], msg.payload[3]]);
                let depth = msg.payload[4];
                if !(UC3_MIN_WIDTH..=UC3_MAX_WIDTH).contains(&w)
                    || !(UC3_MIN_HEIGHT..=UC3_MAX_HEIGHT).contains(&h)
                    || !matches!(depth, 16 | 32)
                {
                    let rw = self.fb_w.max(self.width);
                    let rh = self.fb_h.max(self.height);
                    self.resize_seq = msg.flags;
                    self.emit_resized(rw, rh, 0);
                    return Ok(());
                }
                self.resize_seq = msg.flags;
                self.pixel_depth = depth;
                if (w, h) == (self.fb_w, self.fb_h) {
                    self.width = w;
                    self.height = h;
                    self.dirty_full = true;
                    self.emit_resized(w, h, 0);
                    self.maybe_emit_frame();
                } else {
                    self.pending_resize = Some((w, h, msg.flags));
                    self.maybe_send_resize();
                    self.wake_interactive();
                }
            }
            UC3H_CLIP_ARM_COPY => {
                if self.focused {
                    self.clip_req_id = msg.flags;
                    self.clip_armed_until = Some(Instant::now() + Duration::from_secs(5));
                }
            }
            UC3H_CLIP_PUT => {
                if self.focused && self.stage == RfbStage::Running {
                    let safe = truncate_utf8(&msg.payload, UC3_CLIP_MAX_BYTES);
                    self.out_mux.push_back(rfb_client_cut_text(&safe));
                    self.wake_interactive();
                }
            }
            UC3H_INPUT => self.handle_input(&msg.payload)?,
            UC3H_CLOSE => {
                self.release_all();
            }
            _ => return Err("unexpected uc3 host message on session".into()),
        }
        Ok(())
    }

    fn handle_input(&mut self, payload: &[u8]) -> Result<(), String> {
        if payload.len() < 2 || self.stage != RfbStage::Running {
            return Ok(());
        }
        let kind = payload[0];
        if kind == UC3_INPUT_RELEASE_ALL {
            self.release_all();
            return Ok(());
        }
        if kind == UC3_INPUT_MENU {
            if payload.len() >= 3 && payload[2] != 0 {
                self.release_all();
            }
            return Ok(());
        }
        if !self.focused {
            return Ok(());
        }
        match kind {
            UC3_INPUT_KEY_DOWN | UC3_INPUT_KEY_UP => {
                if payload.len() < 8 {
                    return Err("truncated key input".into());
                }
                let vkey = payload[2];
                let mods = u16::from_be_bytes([payload[4], payload[5]]);
                self.sync_mods(mods);
                if kind == UC3_INPUT_KEY_DOWN {
                    let ks = *self
                        .pressed_keys
                        .entry(vkey)
                        .or_insert_with(|| adb_to_keysym(vkey, mods).unwrap_or(0));
                    if ks != 0 {
                        self.out_mux.push_back(rfb_key_event(true, ks).to_vec());
                    } else {
                        self.pressed_keys.remove(&vkey);
                    }
                } else if let Some(ks) = self
                    .pressed_keys
                    .remove(&vkey)
                    .or_else(|| adb_to_keysym(vkey, mods))
                {
                    self.out_mux.push_back(rfb_key_event(false, ks).to_vec());
                }
            }
            UC3_INPUT_MODIFIERS => {
                if payload.len() < 4 {
                    return Err("truncated modifiers input".into());
                }
                let mods = u16::from_be_bytes([payload[2], payload[3]]);
                self.sync_mods(mods);
            }
            UC3_INPUT_POINTER_MOVE | UC3_INPUT_POINTER_BUTTON => {
                if payload.len() < 8 {
                    return Err("truncated pointer input".into());
                }
                let x = u16::from_be_bytes([payload[2], payload[3]]);
                let y = u16::from_be_bytes([payload[4], payload[5]]);
                let btns = payload[6];
                self.input.pointer_x = x.min(self.fb_w.saturating_sub(1));
                self.input.pointer_y = y.min(self.fb_h.saturating_sub(1));
                self.input.buttons = mac_buttons_to_rfb(btns);
                self.out_mux.push_back(
                    rfb_pointer_event(self.input.buttons, self.input.pointer_x, self.input.pointer_y)
                        .to_vec(),
                );
            }
            UC3_INPUT_POINTER_WHEEL => {
                if payload.len() < 10 {
                    return Err("truncated wheel input".into());
                }
                let x = u16::from_be_bytes([payload[2], payload[3]]);
                let y = u16::from_be_bytes([payload[4], payload[5]]);
                let dx = i16::from_be_bytes([payload[6], payload[7]]);
                let dy = i16::from_be_bytes([payload[8], payload[9]]);
                self.input.pointer_x = x.min(self.fb_w.saturating_sub(1));
                self.input.pointer_y = y.min(self.fb_h.saturating_sub(1));
                let mut out = Vec::new();
                for (delta, pos_bit, neg_bit) in [(dy, 1u8 << 3, 1u8 << 4), (dx, 1u8 << 6, 1u8 << 5)] {
                    if delta != 0 {
                        let bit = if delta > 0 { pos_bit } else { neg_bit };
                        let steps = delta.unsigned_abs().min(16);
                        for _ in 0..steps {
                            out.extend_from_slice(&rfb_pointer_event(
                                self.input.buttons | bit,
                                self.input.pointer_x,
                                self.input.pointer_y,
                            ));
                            out.extend_from_slice(&rfb_pointer_event(
                                self.input.buttons,
                                self.input.pointer_x,
                                self.input.pointer_y,
                            ));
                        }
                    }
                }
                if !out.is_empty() {
                    self.out_mux.push_back(out);
                }
            }
            _ => {}
        }
        self.wake_interactive();
        Ok(())
    }

    fn sync_mods(&mut self, mods: u16) {
        let mut out = Vec::new();
        for (down, sym) in self.input.modifier_events(mods) {
            out.extend_from_slice(&rfb_key_event(down, sym));
        }
        if !out.is_empty() && self.stage == RfbStage::Running {
            self.out_mux.push_back(out);
        }
    }
}

struct ClientConn {
    stream: UnixStream,
    in_buf: Vec<u8>,
    out_buf: VecDeque<Vec<u8>>,
    out_head_off: usize,
    out_bytes: usize,
    channel_id: Option<u16>,
    epoch: u32,
    rfb: Option<RfbSession>,
    close_after_flush: bool,
}

impl ClientConn {
    fn new(stream: UnixStream) -> Self {
        let _ = stream.set_nonblocking(true);
        Self {
            stream,
            in_buf: Vec::new(),
            out_buf: VecDeque::new(),
            out_head_off: 0,
            out_bytes: 0,
            channel_id: None,
            epoch: 0,
            rfb: None,
            close_after_flush: false,
        }
    }

    fn queue_msg(&mut self, pkt: Vec<u8>) {
        self.out_bytes += pkt.len();
        self.out_buf.push_back(pkt);
    }
}

pub struct ApprovalDecision {
    pub id: u64,
    pub approved: bool,
}

#[derive(Debug, Clone)]
struct PendingApproval {
    id: u64,
    cid: usize,
    op_kind: u8,
    flatpak_id: String,
    deadline: Instant,
}

pub fn valid_flatpak_id(id: &str) -> bool {
    if id.is_empty() || id.len() > 255 || id.contains("..") {
        return false;
    }
    let parts: Vec<&str> = id.split('.').collect();
    if parts.len() < 3 {
        return false;
    }
    for (idx, part) in parts.iter().enumerate() {
        let b = part.as_bytes();
        if b.is_empty() {
            return false;
        }
        let first_ok = if idx == 0 {
            b[0].is_ascii_alphabetic() || b[0] == b'_'
        } else {
            b[0].is_ascii_alphanumeric() || b[0] == b'_'
        };
        if !first_ok {
            return false;
        }
        if !b[1..]
            .iter()
            .all(|&c| c.is_ascii_alphanumeric() || c == b'_' || c == b'-')
        {
            return false;
        }
    }
    true
}

fn valid_http_url(url: &[u8]) -> bool {
    if url.len() < 8 || url.len() > UC3_MAX_URL_LEN {
        return false;
    }
    let scheme_ok = (url.len() > 7 && url[..7].eq_ignore_ascii_case(b"http://"))
        || (url.len() > 8 && url[..8].eq_ignore_ascii_case(b"https://"));
    scheme_ok && url.iter().all(|&b| (0x21..=0x7E).contains(&b))
}

fn valid_inbox_name(name: &[u8]) -> bool {
    if name.is_empty() || name.len() > UC3_MAX_INBOX_NAME || name[0] == b'.' {
        return false;
    }
    name.iter()
        .all(|&c| (0x20..=0x7E).contains(&c) && c != b'/' && c != b'\\' && c != b':')
}

fn valid_inbox_put(p: &[u8]) -> bool {
    if p.len() < 11 {
        return false;
    }
    let commit = p[0];
    if commit != 0 && commit != 1 {
        return false;
    }
    let offset = u32::from_be_bytes([p[1], p[2], p[3], p[4]]);
    let total = u32::from_be_bytes([p[5], p[6], p[7], p[8]]);
    let nlen = p[9] as usize;
    if p.len() < 10 + nlen {
        return false;
    }
    if !valid_inbox_name(&p[10..10 + nlen]) {
        return false;
    }
    let chunk_len = p.len() - (10 + nlen);
    total <= UC3_MAX_INBOX_FILE as u32
        && chunk_len <= UC3_MAX_INBOX_CHUNK
        && (offset as u64) + (chunk_len as u64) <= (total as u64)
}

pub struct SupervisorConfig {
    pub state_dir: PathBuf,
    pub auto_approve_install: bool,
    pub approval_channel: bool,
    pub manifest: GuestManifest,
}

const CURATED_FLATHUB: &[(&str, &str)] = &[
    ("org.gnome.Calculator", "Calculator"),
    ("org.gnome.TextEditor", "Text Editor"),
    ("org.gimp.GIMP", "GIMP"),
    ("io.github.celluloid_player.Celluloid", "Celluloid"),
    ("org.libreoffice.LibreOffice", "LibreOffice"),
];

fn sanitize_hfs_title(raw: &str, fallback: &str) -> String {
    let mut s: String = raw
        .chars()
        .map(|c| {
            let b = c as u32;
            if (0x20..=0x7E).contains(&b) && c != ':' {
                c
            } else {
                ' '
            }
        })
        .collect();
    let trimmed = s.trim_start_matches(['.', ' ']).trim_end();
    s = trimmed.to_string();
    if s.is_empty() {
        s = fallback.to_string();
    }
    s.chars().take(31).collect()
}

fn friendly_title_for(app_id: &str, flatpak_id: &str, explicit_name: &str) -> String {
    for &(fp, label) in CURATED_FLATHUB {
        if flatpak_id == fp || app_id == fp.to_ascii_lowercase() {
            return label.to_string();
        }
    }
    match app_id {
        "firefox" => "Firefox".into(),
        "geany" => "Geany".into(),
        "terminal" => "Terminal".into(),
        "volume" => "Volume".into(),
        "notes-1" => "Notes 1".into(),
        "notes-2" => "Notes 2".into(),
        _ => {
            if !explicit_name.is_empty() {
                sanitize_hfs_title(explicit_name, app_id)
            } else if let Some(last) = flatpak_id.rsplit('.').next() {
                if !last.is_empty() {
                    return sanitize_hfs_title(last, app_id);
                }
                sanitize_hfs_title(app_id, "App")
            } else {
                sanitize_hfs_title(app_id, "App")
            }
        }
    }
}

enum PkgJob {
    List {
        cid: usize,
    },
    Install {
        cid: usize,
        op_kind: u8,
        flatpak_id: String,
    },
}

enum PkgResult {
    List {
        cid: usize,
        installed: Vec<InstalledFlatpak>,
    },
    Install {
        cid: usize,
        op_kind: u8,
        flatpak_id: String,
        res: Result<Option<(String, Box<ClassicIconSuite>)>, String>,
    },
}

pub struct MuxSupervisor {
    listener: UnixListener,
    mux_stream: UnixStream,
    cfg: SupervisorConfig,
    creators: CreatorRegistry,

    pkg_tx: Sender<PkgJob>,
    pkg_rx: Receiver<PkgResult>,
    pkg_in_flight: usize,
    approval_rx: Option<Receiver<ApprovalDecision>>,
    pending_approval: Option<PendingApproval>,
    next_approval_id: u64,
    approval_sink: Box<dyn FnMut(&str)>,

    mux_in: Vec<u8>,
    mux_in_off: usize,
    mux_read_buf: Vec<u8>,
    mux_out: VecDeque<Vec<u8>>,
    mux_out_off: usize,
    mux_out_bytes: usize,
    mux_overflow: bool,

    clients: BTreeMap<usize, ClientConn>,
    next_cid: usize,
    chan_owner: HashMap<u16, usize>,
    next_epoch: HashMap<u16, u32>,
    quarantined: HashMap<u16, bool>,
    total_out_bytes: usize,
    aggregate_fb_bytes: usize,
}

impl MuxSupervisor {
    pub fn new(
        listener: UnixListener,
        mux_stream: UnixStream,
        pkg_sock: PathBuf,
        cfg: SupervisorConfig,
    ) -> Result<Self, String> {
        let _ = listener.set_nonblocking(true);
        let _ = mux_stream.set_nonblocking(true);
        let creators = CreatorRegistry::load_or_default(&cfg.state_dir.join("creators.json"));
        let (job_tx, job_rx) = mpsc::channel::<PkgJob>();
        let (res_tx, res_rx) = mpsc::channel::<PkgResult>();
        std::thread::Builder::new()
            .name("uc-pkgd-worker".into())
            .spawn(move || {
                while let Ok(job) = job_rx.recv() {
                    match job {
                        PkgJob::List { cid } => {
                            let mut pkg = PkgdClient::new(&pkg_sock, Duration::from_secs(10));
                            let installed = pkg.list_installed().unwrap_or_default();
                            if res_tx.send(PkgResult::List { cid, installed }).is_err() {
                                break;
                            }
                        }
                        PkgJob::Install {
                            cid,
                            op_kind,
                            flatpak_id,
                        } => {
                            let mut pkg = PkgdClient::new(&pkg_sock, Duration::from_secs(600));
                            let res = if op_kind == 1 {
                                pkg.install(&flatpak_id)
                                    .map(|(aid, ic)| Some((aid, Box::new(ic))))
                            } else {
                                pkg.uninstall(&flatpak_id).map(|()| None)
                            };
                            if res_tx
                                .send(PkgResult::Install {
                                    cid,
                                    op_kind,
                                    flatpak_id,
                                    res,
                                })
                                .is_err()
                            {
                                break;
                            }
                        }
                    }
                }
            })
            .map_err(|e| format!("spawn uc-pkgd worker: {e}"))?;
        Ok(Self {
            listener,
            mux_stream,
            cfg,
            creators,
            pkg_tx: job_tx,
            pkg_rx: res_rx,
            pkg_in_flight: 0,
            approval_rx: None,
            pending_approval: None,
            next_approval_id: 1,
            approval_sink: Box::new(|line: &str| {
                let mut out = std::io::stdout().lock();
                let _ = writeln!(out, "{line}");
                let _ = out.flush();
            }),
            mux_in: Vec::new(),
            mux_in_off: 0,
            mux_read_buf: vec![0u8; 256 * 1024],
            mux_out: VecDeque::new(),
            mux_out_off: 0,
            mux_out_bytes: 0,
            mux_overflow: false,
            clients: BTreeMap::new(),
            next_cid: 1,
            chan_owner: HashMap::new(),
            next_epoch: HashMap::new(),
            quarantined: HashMap::new(),
            total_out_bytes: 0,
            aggregate_fb_bytes: 0,
        })
    }

    fn queue_mux(&mut self, frame: MuxFrame) {
        let raw = pack_mux_frame(frame.channel_id, frame.epoch, frame.flags, &frame.payload);
        if self.mux_out_bytes.saturating_add(raw.len()) > MAX_MUX_OUT_BYTES {
            self.mux_overflow = true;
            return;
        }
        self.mux_out_bytes += raw.len();
        self.mux_out.push_back(raw);
    }

    fn queue_client_msg(&mut self, cid: usize, pkt: Vec<u8>) -> bool {
        if self.total_out_bytes.saturating_add(pkt.len()) > MAX_TOTAL_OUT_BYTES {
            return false;
        }
        let Some(c) = self.clients.get_mut(&cid) else {
            return false;
        };
        if c.out_bytes.saturating_add(pkt.len()) > MAX_CLIENT_OUT_BYTES {
            return false;
        }
        self.total_out_bytes += pkt.len();
        c.queue_msg(pkt);
        true
    }

    fn alloc_channel(&mut self) -> Option<(u16, u32)> {
        for ch in 1..=(UC3_MAX_SESSIONS as u16) {
            if !self.chan_owner.contains_key(&ch) && !self.quarantined.get(&ch).copied().unwrap_or(false)
            {
                let ep = self.next_epoch.get(&ch).copied().unwrap_or(0) + 1;
                self.next_epoch.insert(ch, ep);
                return Some((ch, ep));
            }
        }
        None
    }

    fn handle_list(&mut self, cid: usize) {
        self.pkg_in_flight += 1;
        if self.pkg_tx.send(PkgJob::List { cid }).is_err() {
            self.pkg_in_flight = self.pkg_in_flight.saturating_sub(1);
            let mut payload = vec![0u8, 0u8];
            self.queue_client_msg(cid, pack_host_msg(UC3H_LIST_REPLY, 0, &payload));
            payload.clear();
        }
    }

    pub fn set_approval_rx(&mut self, rx: Receiver<ApprovalDecision>) {
        self.approval_rx = Some(rx);
    }

    pub fn take_approval_rx(&mut self) -> Option<Receiver<ApprovalDecision>> {
        self.approval_rx.take()
    }

    /// Adopt a client stream accepted before this `MuxSupervisor` started (used by `--lazy`).
    pub fn adopt_client(&mut self, stream: UnixStream) {
        if self.clients.len() < MAX_CLIENTS {
            let cid = self.next_cid;
            self.next_cid += 1;
            self.clients.insert(cid, ClientConn::new(stream));
        }
    }

    /// True while at least one client, package job, or approval prompt is still active.
    pub fn has_activity(&self) -> bool {
        !self.clients.is_empty() || self.pkg_in_flight > 0 || self.pending_approval.is_some()
    }

    fn emit_install_notice(&mut self, cid: usize, flags: u16, msg: &[u8]) {
        let take = msg.len().min(512);
        let mut out = Vec::with_capacity(3 + take);
        out.push(0u8);
        out.extend_from_slice(&(take as u16).to_be_bytes());
        out.extend_from_slice(&msg[..take]);
        self.queue_client_msg(cid, pack_host_msg(UC3H_INSTALL_REPLY, flags, &out));
    }

    fn enqueue_install_job(&mut self, cid: usize, op_kind: u8, flatpak_id: String) {
        self.pkg_in_flight += 1;
        if self
            .pkg_tx
            .send(PkgJob::Install {
                cid,
                op_kind,
                flatpak_id,
            })
            .is_err()
        {
            self.pkg_in_flight = self.pkg_in_flight.saturating_sub(1);
            self.emit_install_notice(cid, 2, b"pkgd worker unavailable");
        }
    }

    fn handle_install_req(&mut self, cid: usize, payload: &[u8]) {
        if payload.len() < 2 {
            let mut err = vec![0u8, 0, 11];
            err.extend_from_slice(b"bad install");
            self.queue_client_msg(cid, pack_host_msg(UC3H_INSTALL_REPLY, 2, &err));
            return;
        }
        let op_kind = payload[0]; // 1 = install, 0 = uninstall
        let flen = payload[1] as usize;
        if (op_kind != 0 && op_kind != 1) || payload.len() != 2 + flen || flen == 0 {
            let mut err = vec![0u8, 0, 14];
            err.extend_from_slice(b"bad flatpak id");
            self.queue_client_msg(cid, pack_host_msg(UC3H_INSTALL_REPLY, 2, &err));
            return;
        }
        let Ok(flatpak_str) = std::str::from_utf8(&payload[2..]) else {
            self.emit_install_notice(cid, 2, b"bad flatpak id");
            return;
        };
        if !valid_flatpak_id(flatpak_str) {
            self.emit_install_notice(cid, 2, b"bad flatpak id");
            return;
        }
        let flatpak_id = flatpak_str.to_owned();
        if self.cfg.auto_approve_install {
            self.enqueue_install_job(cid, op_kind, flatpak_id);
            return;
        }
        if !self.cfg.approval_channel || self.approval_rx.is_none() {
            self.emit_install_notice(cid, 1, b"install requires host approval");
            return;
        }
        if self.pending_approval.is_some() {
            self.emit_install_notice(cid, 1, b"approval already pending");
            return;
        }
        let id = self.next_approval_id;
        self.next_approval_id = self.next_approval_id.saturating_add(1);
        let op = if op_kind == 1 { "install" } else { "remove" };
        let title = friendly_title_for(&flatpak_id.to_ascii_lowercase(), &flatpak_id, "");
        let req_json = serde_json::json!({
            "id": id,
            "op": op,
            "flatpak_id": flatpak_id,
            "title": title,
        });
        let line = format!("APPROVAL_REQ {req_json}");
        (self.approval_sink)(&line);
        self.pending_approval = Some(PendingApproval {
            id,
            cid,
            op_kind,
            flatpak_id,
            deadline: Instant::now() + Duration::from_secs(90),
        });
    }

    fn apply_pkg_result(&mut self, res: PkgResult) {
        match res {
            PkgResult::List { cid, installed } => {
                if !self.clients.contains_key(&cid) {
                    return;
                }
                let mut installed_map: HashMap<String, InstalledFlatpak> = HashMap::new();
                for a in installed {
                    let aid = if a.app_id.is_empty() {
                        a.flatpak_id.to_ascii_lowercase()
                    } else {
                        a.app_id.clone()
                    };
                    installed_map.insert(aid, a);
                }

                let mut items = Vec::new();
                for (app_id, entry) in &self.cfg.manifest.apps {
                    let creator = self.creators.allocate(app_id);
                    let fp = entry.flatpak_id.clone().unwrap_or_default();
                    let (icon, title) = if let Some(inst) = installed_map.remove(app_id) {
                        let ic = if inst.icon_png_base64.is_empty() {
                            fallback_classic_suite(app_id)
                        } else {
                            crate::pkgd::icon_suite_from_b64(app_id, &inst.icon_png_base64)
                        };
                        let t = friendly_title_for(app_id, &fp, &inst.name);
                        (ic, t)
                    } else {
                        (
                            fallback_classic_suite(app_id),
                            friendly_title_for(app_id, &fp, ""),
                        )
                    };
                    let caps = if app_id == "firefox" { 1 } else { 2 };
                    items.push(CatalogItem {
                        app_id: app_id.clone(),
                        flatpak_id: fp,
                        title,
                        caps,
                        creator,
                        installed: true,
                        icon,
                    });
                }
                for (aid, inst) in installed_map {
                    if items.iter().any(|x| x.app_id == aid || (!inst.flatpak_id.is_empty() && x.flatpak_id == inst.flatpak_id)) {
                        continue;
                    }
                    let creator = self.creators.allocate(&aid);
                    let icon = crate::pkgd::icon_suite_from_b64(&aid, &inst.icon_png_base64);
                    let title = friendly_title_for(&aid, &inst.flatpak_id, &inst.name);
                    items.push(CatalogItem {
                        app_id: aid,
                        flatpak_id: inst.flatpak_id,
                        title,
                        caps: 2,
                        creator,
                        installed: inst.in_manifest,
                        icon,
                    });
                }
                for &(fp, label) in CURATED_FLATHUB {
                    let fp_low = fp.to_ascii_lowercase();
                    if items.iter().any(|x| x.flatpak_id == fp || x.app_id == fp_low) {
                        continue;
                    }
                    let creator = self.creators.allocate(&fp_low);
                    items.push(CatalogItem {
                        app_id: fp_low.clone(),
                        flatpak_id: fp.to_string(),
                        title: label.to_string(),
                        caps: 2,
                        creator,
                        installed: false,
                        icon: fallback_classic_suite(&fp_low),
                    });
                }
                let _ = self
                    .creators
                    .save_atomic(&self.cfg.state_dir.join("creators.json"));

                let mut packed_count: u16 = 0;
                let mut payload = vec![0u8, 0u8];
                for item in items.into_iter().take(u16::MAX as usize) {
                    let wire = item.pack_wire();
                    if payload.len().saturating_add(wire.len()) > MAX_CONTROL_REPLY_BYTES {
                        break;
                    }
                    payload.extend_from_slice(&wire);
                    packed_count += 1;
                }
                payload[0..2].copy_from_slice(&packed_count.to_be_bytes());
                self.queue_client_msg(cid, pack_host_msg(UC3H_LIST_REPLY, packed_count, &payload));
            }
            PkgResult::Install {
                cid,
                op_kind,
                flatpak_id,
                res,
            } => {
                let reply = match res {
                    Ok(Some((app_id, icon))) if op_kind == 1 => {
                        let creator = self.creators.allocate(&app_id);
                        let _ = self
                            .creators
                            .save_atomic(&self.cfg.state_dir.join("creators.json"));
                        let title = friendly_title_for(&app_id, &flatpak_id, "");
                        let item = CatalogItem {
                            app_id: app_id.clone(),
                            flatpak_id: flatpak_id.clone(),
                            title,
                            caps: 2,
                            creator,
                            installed: true,
                            icon: *icon,
                        };
                        self.cfg.manifest.apps.insert(
                            app_id,
                            crate::pkgd::ManifestEntry {
                                executable: None,
                                args: None,
                                package: None,
                                flatpak_id: Some(flatpak_id),
                            },
                        );
                        let mut p = vec![1u8];
                        p.extend_from_slice(&item.pack_wire());
                        pack_host_msg(UC3H_INSTALL_REPLY, 0, &p)
                    }
                    Ok(_) => {
                        let low = flatpak_id.to_ascii_lowercase();
                        let matched_keys: Vec<String> = self
                            .cfg
                            .manifest
                            .apps
                            .iter()
                            .filter(|(k, e)| {
                                e.flatpak_id.as_deref() == Some(flatpak_id.as_str()) || *k == &low
                            })
                            .map(|(k, _)| k.clone())
                            .collect();
                        let removed_aid = matched_keys.first().cloned().unwrap_or(low);
                        for k in matched_keys {
                            self.cfg.manifest.apps.remove(&k);
                        }
                        let title = friendly_title_for(&removed_aid, &flatpak_id, "");
                        let creator = self.creators.allocate(&removed_aid);
                        let item = CatalogItem {
                            app_id: removed_aid,
                            flatpak_id,
                            title,
                            caps: 2,
                            creator,
                            installed: false,
                            icon: fallback_classic_suite("uninstalled"),
                        };
                        let mut p = vec![1u8];
                        p.extend_from_slice(&item.pack_wire());
                        pack_host_msg(UC3H_INSTALL_REPLY, 0, &p)
                    }
                    Err(e) => {
                        let eb = e.as_bytes();
                        let take = eb.len().min(512);
                        let mut p = vec![0u8];
                        p.extend_from_slice(&(take as u16).to_be_bytes());
                        p.extend_from_slice(&eb[..take]);
                        pack_host_msg(UC3H_INSTALL_REPLY, 2, &p)
                    }
                };
                self.queue_client_msg(cid, reply);
            }
        }
    }

    fn poll_approval(&mut self) {
        let mut decisions = Vec::new();
        if let Some(rx) = &self.approval_rx {
            while let Ok(dec) = rx.try_recv() {
                decisions.push(dec);
            }
        }
        for dec in decisions {
            if let Some(pa) = &self.pending_approval {
                if pa.id == dec.id {
                    let pa = self.pending_approval.take().expect("pending checked");
                    if !self.clients.contains_key(&pa.cid) {
                        continue;
                    }
                    if dec.approved {
                        self.enqueue_install_job(pa.cid, pa.op_kind, pa.flatpak_id);
                    } else {
                        self.emit_install_notice(pa.cid, 1, b"denied by host");
                    }
                }
            }
        }
        if let Some(pa) = &self.pending_approval {
            if !self.clients.contains_key(&pa.cid) {
                self.pending_approval = None;
            } else if Instant::now() >= pa.deadline {
                let pa = self.pending_approval.take().expect("pending checked");
                self.emit_install_notice(pa.cid, 1, b"install cancelled or timed out");
            }
        }
    }

    fn drain_pkg_results(&mut self) {
        let mut ready = Vec::new();
        while let Ok(res) = self.pkg_rx.try_recv() {
            self.pkg_in_flight = self.pkg_in_flight.saturating_sub(1);
            ready.push(res);
        }
        for res in ready {
            self.apply_pkg_result(res);
        }
    }

    fn process_client_msgs(&mut self, cid: usize) {
        loop {
            let parsed = {
                let Some(c) = self.clients.get_mut(&cid) else {
                    return;
                };
                if c.close_after_flush {
                    return;
                }
                match pop_host_msg(&mut c.in_buf) {
                    Ok(Some(m)) => m,
                    Ok(None) => return,
                    Err(_) => {
                        self.drop_client(cid, UC3_CLOSE_ERROR);
                        return;
                    }
                }
            };
            match parsed.msg_type {
                UC3H_LIST => {
                    self.handle_list(cid);
                }
                UC3H_INSTALL_REQ => {
                    self.handle_install_req(cid, &parsed.payload);
                }
                UC3H_OPEN => {
                    if self.clients.get(&cid).is_some_and(|c| c.rfb.is_some()) {
                        self.drop_client(cid, UC3_CLOSE_ERROR);
                        return;
                    }
                    let Ok(open) = parse_open_payload(&parsed.payload) else {
                        self.drop_client(cid, UC3_CLOSE_ERROR);
                        return;
                    };
                    if !valid_app_id(&open.app_id)
                        || !self.cfg.manifest.apps.contains_key(&open.app_id)
                    {
                        self.drop_client(cid, UC3_CLOSE_ERROR);
                        return;
                    }
                    let Some((ch, ep)) = self.alloc_channel() else {
                        self.drop_client(cid, UC3_CLOSE_ERROR);
                        return;
                    };
                    let app_id = open.app_id.clone();
                    let w = open.width;
                    let h = open.height;
                    let mut rfb = RfbSession::new(ch, ep, open);
                    rfb.set_shm_dir(Some(self.cfg.state_dir.clone()));
                    if let Some(c) = self.clients.get_mut(&cid) {
                        c.channel_id = Some(ch);
                        c.epoch = ep;
                        c.rfb = Some(rfb);
                    }
                    self.chan_owner.insert(ch, cid);
                    let open_payload = format!("{app_id}\0{w}x{h}").into_bytes();
                    self.queue_mux(MuxFrame {
                        channel_id: ch,
                        epoch: ep,
                        flags: UC3_MUX_OPEN,
                        payload: open_payload,
                    });
                }
                UC3H_OPEN_URL => {
                    let Some((ch, ep)) = self
                        .clients
                        .get(&cid)
                        .and_then(|c| c.rfb.as_ref().and_then(|_| c.channel_id.map(|ch| (ch, c.epoch))))
                    else {
                        self.drop_client(cid, UC3_CLOSE_ERROR);
                        return;
                    };
                    if !valid_http_url(&parsed.payload) {
                        self.drop_client(cid, UC3_CLOSE_ERROR);
                        return;
                    }
                    let mut action = Vec::with_capacity(1 + parsed.payload.len());
                    action.push(UC3_ACTION_OPEN_URL);
                    action.extend_from_slice(&parsed.payload);
                    self.queue_mux(MuxFrame {
                        channel_id: ch,
                        epoch: ep,
                        flags: UC3_MUX_ACTION,
                        payload: action,
                    });
                    if let Some(rfb) = self.clients.get_mut(&cid).and_then(|c| c.rfb.as_mut()) {
                        rfb.wake_interactive();
                    }
                    self.drain_rfb_queues(cid);
                }
                UC3H_INBOX_PUT => {
                    let Some((ch, ep)) = self
                        .clients
                        .get(&cid)
                        .and_then(|c| c.rfb.as_ref().and_then(|_| c.channel_id.map(|ch| (ch, c.epoch))))
                    else {
                        self.drop_client(cid, UC3_CLOSE_ERROR);
                        return;
                    };
                    if !valid_inbox_put(&parsed.payload) {
                        self.drop_client(cid, UC3_CLOSE_ERROR);
                        return;
                    }
                    let mut action = Vec::with_capacity(1 + parsed.payload.len());
                    action.push(UC3_ACTION_INBOX_PUT);
                    action.extend_from_slice(&parsed.payload);
                    self.queue_mux(MuxFrame {
                        channel_id: ch,
                        epoch: ep,
                        flags: UC3_MUX_ACTION,
                        payload: action,
                    });
                    if let Some(rfb) = self.clients.get_mut(&cid).and_then(|c| c.rfb.as_mut()) {
                        rfb.wake_interactive();
                    }
                    self.drain_rfb_queues(cid);
                }
                _ => {
                    let close_req = parsed.msg_type == UC3H_CLOSE;
                    let ok = if let Some(c) = self.clients.get_mut(&cid) {
                        if let Some(rfb) = c.rfb.as_mut() {
                            let res = rfb.handle_uc3(parsed);
                            res.is_ok()
                        } else {
                            false
                        }
                    } else {
                        false
                    };
                    if !ok {
                        self.drop_client(cid, UC3_CLOSE_ERROR);
                        return;
                    }
                    self.drain_rfb_queues(cid);
                    if close_req {
                        self.drop_client(cid, 0);
                        return;
                    }
                }
            }
        }
    }

    fn drain_rfb_queues(&mut self, cid: usize) {
        let mut to_mux = Vec::new();
        let mut to_uc3 = Vec::new();
        if let Some(c) = self.clients.get_mut(&cid) {
            if let Some(rfb) = c.rfb.as_mut() {
                while let Some(raw) = rfb.out_mux.pop_front() {
                    let mut off = 0;
                    while off < raw.len() {
                        let end = (off + UC3_MUX_MAX_PAYLOAD).min(raw.len());
                        to_mux.push(MuxFrame {
                            channel_id: rfb.channel_id,
                            epoch: rfb.epoch,
                            flags: UC3_MUX_DATA,
                            payload: raw[off..end].to_vec(),
                        });
                        off = end;
                    }
                }
                while let Some(msg) = rfb.out_uc3.pop_front() {
                    to_uc3.push(msg);
                }
            }
        }
        for f in to_mux {
            self.queue_mux(f);
        }
        for m in to_uc3 {
            if self.total_out_bytes + m.len() <= MAX_TOTAL_OUT_BYTES {
                if let Some(c) = self.clients.get_mut(&cid) {
                    if c.out_bytes + m.len() <= MAX_CLIENT_OUT_BYTES {
                        self.total_out_bytes += m.len();
                        c.queue_msg(m);
                    }
                }
            }
        }
    }

    fn drop_client(&mut self, cid: usize, close_reason: u32) {
        let Some(mut c) = self.clients.remove(&cid) else {
            return;
        };
        self.total_out_bytes = self.total_out_bytes.saturating_sub(c.out_bytes);
        if let Some(rfb) = c.rfb.take() {
            self.aggregate_fb_bytes = self.aggregate_fb_bytes.saturating_sub(rfb.total_fb_bytes);
        }
        if let Some(ch) = c.channel_id {
            self.chan_owner.remove(&ch);
            self.queue_mux(MuxFrame {
                channel_id: ch,
                epoch: c.epoch,
                flags: UC3_MUX_CLOSE,
                payload: Vec::new(),
            });
        }
        let _ = close_reason;
    }

    fn handle_mux_frame_parts(
        &mut self,
        channel_id: u16,
        epoch: u32,
        flags: u16,
        payload: &[u8],
    ) {
        if channel_id == 0 {
            return;
        }
        if (flags & UC3_MUX_QUARANTINED) != 0 {
            self.quarantined.insert(channel_id, true);
        }
        let Some(&cid) = self.chan_owner.get(&channel_id) else {
            return;
        };
        let Some(c) = self.clients.get(&cid) else {
            return;
        };
        if c.epoch != epoch {
            return;
        }
        if (flags & UC3_MUX_READY) != 0 {
            if let Some(rfb) = self.clients.get_mut(&cid).and_then(|c| c.rfb.as_mut()) {
                rfb.feed_mux_ready();
            }
        }
        if (flags & UC3_MUX_DATA) != 0 && !payload.is_empty() {
            let mut agg = self.aggregate_fb_bytes;
            let res = if let Some(rfb) = self.clients.get_mut(&cid).and_then(|c| c.rfb.as_mut()) {
                rfb.feed_rfb_bytes(payload, &mut agg)
            } else {
                Ok(())
            };
            self.aggregate_fb_bytes = agg;
            if res.is_err() {
                self.close_client_with_reason(cid, UC3_CLOSE_ERROR);
                return;
            }
            self.drain_rfb_queues(cid);
        }
        if (flags & (UC3_MUX_CLOSE | UC3_MUX_ERROR | UC3_MUX_RESET_ACK)) != 0 {
            let reason = if (flags & UC3_MUX_ERROR) != 0 {
                eprintln!(
                    "uc-mux error ch={channel_id} epoch={epoch}: {}",
                    String::from_utf8_lossy(payload)
                );
                UC3_CLOSE_ERROR
            } else if payload.len() == 4 {
                u32::from_be_bytes([payload[0], payload[1], payload[2], payload[3]])
            } else {
                UC3_CLOSE_APP_FAILED
            };
            self.close_client_with_reason(cid, reason);
        }
    }

    fn close_client_with_reason(&mut self, cid: usize, reason: u32) {
        if let Some(c) = self.clients.get_mut(&cid) {
            if let Some(ch) = c.channel_id.take() {
                self.chan_owner.remove(&ch);
            }
            if let Some(rfb) = c.rfb.take() {
                self.aggregate_fb_bytes = self.aggregate_fb_bytes.saturating_sub(rfb.total_fb_bytes);
            }
            c.close_after_flush = true;
        }
        let _ = self.queue_client_msg(cid, pack_host_msg(UC3H_CLOSED, 0, &reason.to_be_bytes()));
    }

    /// Run one bounded poll tick; returns `Err` on fatal `uc.mux` EOF/protocol failure.
    fn pump_rfb_timers(&mut self) {
        let now = Instant::now();
        let due_cids: Vec<usize> = self
            .clients
            .iter()
            .filter_map(|(&cid, c)| {
                c.rfb
                    .as_ref()
                    .filter(|r| r.next_update_at.is_some_and(|at| at <= now))
                    .map(|_| cid)
            })
            .collect();
        for cid in due_cids {
            if let Some(rfb) = self.clients.get_mut(&cid).and_then(|c| c.rfb.as_mut()) {
                rfb.maybe_request_update();
            }
            self.drain_rfb_queues(cid);
        }
    }

    pub fn step(&mut self, timeout_ms: i32) -> Result<(), String> {
        self.poll_approval();
        self.drain_pkg_results();
        self.pump_rfb_timers();
        if self.mux_overflow {
            return Err("uc.mux tx queue overflow".into());
        }
        let mut fds = Vec::with_capacity(2 + self.clients.len());
        fds.push(libc::pollfd {
            fd: self.listener.as_raw_fd(),
            events: libc::POLLIN,
            revents: 0,
        });
        let mux_events = libc::POLLIN | if self.mux_out.is_empty() { 0 } else { libc::POLLOUT };
        fds.push(libc::pollfd {
            fd: self.mux_stream.as_raw_fd(),
            events: mux_events,
            revents: 0,
        });
        let cids: Vec<usize> = self.clients.keys().copied().collect();
        for &cid in &cids {
            let c = &self.clients[&cid];
            let ev = libc::POLLIN | if c.out_buf.is_empty() { 0 } else { libc::POLLOUT };
            fds.push(libc::pollfd {
                fd: c.stream.as_raw_fd(),
                events: ev,
                revents: 0,
            });
        }

        let mut eff_timeout = if self.pkg_in_flight > 0 || self.pending_approval.is_some() {
            timeout_ms.min(50)
        } else {
            timeout_ms
        };
        let now = Instant::now();
        for c in self.clients.values() {
            if let Some(at) = c.rfb.as_ref().and_then(|r| r.next_update_at) {
                let wait_ms = at.saturating_duration_since(now).as_millis();
                let clamped = if wait_ms == 0 {
                    1
                } else {
                    wait_ms.min(i32::MAX as u128) as i32
                };
                eff_timeout = eff_timeout.min(clamped);
            }
        }
        let rc = unsafe { libc::poll(fds.as_mut_ptr(), fds.len() as libc::nfds_t, eff_timeout) };
        if rc < 0 {
            let err = std::io::Error::last_os_error();
            if err.kind() == ErrorKind::Interrupted {
                return Ok(());
            }
            return Err(format!("poll failed: {err}"));
        }

        if (fds[0].revents & libc::POLLIN) != 0 {
            loop {
                match self.listener.accept() {
                    Ok((stream, _)) => {
                        if self.clients.len() < MAX_CLIENTS {
                            let cid = self.next_cid;
                            self.next_cid += 1;
                            self.clients.insert(cid, ClientConn::new(stream));
                        }
                    }
                    Err(e) if e.kind() == ErrorKind::WouldBlock => break,
                    Err(e) => return Err(format!("accept uc3: {e}")),
                }
            }
        }

        if (fds[1].revents & (libc::POLLIN | libc::POLLHUP | libc::POLLERR)) != 0 {
            let mut mux_buf = std::mem::take(&mut self.mux_in);
            let mut read_buf = std::mem::take(&mut self.mux_read_buf);
            if read_buf.is_empty() {
                read_buf.resize(256 * 1024, 0);
            }
            let mut off = self.mux_in_off;
            let res: Result<(), String> = loop {
                match self.mux_stream.read(&mut read_buf) {
                    Ok(0) => break Err("uc.mux closed".into()),
                    Ok(n) => {
                        let unread = mux_buf.len().saturating_sub(off);
                        if unread.saturating_add(n) > MAX_MUX_IN_BYTES {
                            break Err("uc.mux rx buffer overflow".into());
                        }
                        if off >= mux_buf.len() {
                            mux_buf.clear();
                            off = 0;
                        } else if off >= 262_144 && off * 2 >= mux_buf.len() {
                            mux_buf.drain(..off);
                            off = 0;
                        }
                        mux_buf.extend_from_slice(&read_buf[..n]);
                        let mut parse_err: Option<String> = None;
                        loop {
                            match peek_mux_frame(&mux_buf[off..]) {
                                Ok(Some(frame)) => {
                                    self.handle_mux_frame_parts(
                                        frame.channel_id,
                                        frame.epoch,
                                        frame.flags,
                                        frame.payload,
                                    );
                                    off += frame.total_len;
                                }
                                Ok(None) => break,
                                Err(e) => {
                                    parse_err = Some(e.to_string());
                                    break;
                                }
                            }
                        }
                        if let Some(err) = parse_err {
                            break Err(err);
                        }
                        if off >= mux_buf.len() {
                            mux_buf.clear();
                            off = 0;
                        }
                    }
                    Err(e) if e.kind() == ErrorKind::WouldBlock => break Ok(()),
                    Err(e) if e.kind() == ErrorKind::Interrupted => continue,
                    Err(e) => break Err(format!("read uc.mux: {e}")),
                }
            };
            self.mux_in = mux_buf;
            self.mux_in_off = off;
            self.mux_read_buf = read_buf;
            res?;
        }
        if (fds[1].revents & libc::POLLOUT) != 0 {
            while let Some(front) = self.mux_out.front() {
                match self.mux_stream.write(&front[self.mux_out_off..]) {
                    Ok(0) => return Err("uc.mux short write".into()),
                    Ok(n) => {
                        self.mux_out_off += n;
                        if self.mux_out_off >= front.len() {
                            self.mux_out_bytes = self.mux_out_bytes.saturating_sub(front.len());
                            self.mux_out.pop_front();
                            self.mux_out_off = 0;
                        }
                    }
                    Err(e) if e.kind() == ErrorKind::WouldBlock => break,
                    Err(e) if e.kind() == ErrorKind::Interrupted => continue,
                    Err(e) => return Err(format!("write uc.mux: {e}")),
                }
            }
        }

        for (idx, &cid) in cids.iter().enumerate() {
            let revents = fds[2 + idx].revents;
            if (revents & libc::POLLIN) != 0 {
                let mut eof_or_err = false;
                let mut tmp = [0u8; 32768];
                if let Some(c) = self.clients.get_mut(&cid) {
                    loop {
                        match c.stream.read(&mut tmp) {
                            Ok(0) => {
                                eof_or_err = true;
                                break;
                            }
                            Ok(n) => {
                                if c.in_buf.len() + n > MAX_CLIENT_IN_BYTES {
                                    eof_or_err = true;
                                    break;
                                }
                                c.in_buf.extend_from_slice(&tmp[..n]);
                            }
                            Err(e) if e.kind() == ErrorKind::WouldBlock => break,
                            Err(e) if e.kind() == ErrorKind::Interrupted => continue,
                            Err(_) => {
                                eof_or_err = true;
                                break;
                            }
                        }
                    }
                }
                if eof_or_err {
                    self.drop_client(cid, UC3_CLOSE_TRANSPORT_EOF);
                    continue;
                }
                self.process_client_msgs(cid);
            }
            if (revents & libc::POLLOUT) != 0 {
                let mut drop_done = false;
                if let Some(c) = self.clients.get_mut(&cid) {
                    while let Some(front) = c.out_buf.front() {
                        match c.stream.write(&front[c.out_head_off..]) {
                            Ok(0) => {
                                drop_done = true;
                                break;
                            }
                            Ok(n) => {
                                c.out_head_off += n;
                                if c.out_head_off >= front.len() {
                                    c.out_bytes = c.out_bytes.saturating_sub(front.len());
                                    self.total_out_bytes =
                                        self.total_out_bytes.saturating_sub(front.len());
                                    c.out_buf.pop_front();
                                    c.out_head_off = 0;
                                }
                            }
                            Err(e) if e.kind() == ErrorKind::WouldBlock => break,
                            Err(e) if e.kind() == ErrorKind::Interrupted => continue,
                            Err(_) => {
                                drop_done = true;
                                break;
                            }
                        }
                    }
                    if c.close_after_flush && c.out_buf.is_empty() {
                        drop_done = true;
                    }
                }
                if drop_done {
                    self.drop_client(cid, UC3_CLOSE_TRANSPORT_EOF);
                }
            }
        }
        self.poll_approval();
        self.drain_pkg_results();
        if self.mux_overflow {
            return Err("uc.mux tx queue overflow".into());
        }
        Ok(())
    }
}

pub fn bind_uc3_listener(runtime_dir: &Path) -> Result<(PathBuf, UnixListener), String> {
    fs::create_dir_all(runtime_dir)
        .map_err(|e| format!("create runtime dir {}: {e}", runtime_dir.display()))?;
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        let _ = fs::set_permissions(runtime_dir, fs::Permissions::from_mode(0o700));
    }
    let sock_path = runtime_dir.join("uc3");
    let _ = fs::remove_file(&sock_path);
    let ln = UnixListener::bind(&sock_path)
        .map_err(|e| format!("bind {}: {e}", sock_path.display()))?;
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        let _ = fs::set_permissions(&sock_path, fs::Permissions::from_mode(0o600));
    }
    Ok((sock_path, ln))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::pkgd::ManifestEntry;

    #[test]
    fn rfb_handshake_frame_and_clipboard_quarantine() {
        let mut manifest = GuestManifest {
            apps: BTreeMap::new(),
        };
        manifest.apps.insert(
            "geany".into(),
            ManifestEntry {
                executable: Some("/usr/bin/geany".into()),
                args: None,
                package: Some("geany".into()),
                flatpak_id: None,
            },
        );
        let state_dir = std::env::temp_dir().join(format!("uc-rfb-test-{}", std::process::id()));
        let _ = fs::create_dir_all(&state_dir);
        let open = OpenReq {
            width: 64,
            height: 64,
            depth: 32,
            app_id: "geany".into(),
        };
        let mut sess = RfbSession::new(1, 1, open);
        let mut agg = 0usize;

        // 1. Version + SecTypes(None=1) + SecResult(0) + ServerInit(64x64)
        sess.feed_rfb_bytes(b"RFB 003.008\n", &mut agg).unwrap();
        assert_eq!(sess.out_mux.pop_front().unwrap(), b"RFB 003.008\n");
        sess.feed_rfb_bytes(&[1, 1], &mut agg).unwrap();
        assert_eq!(sess.out_mux.pop_front().unwrap(), vec![1]);
        sess.feed_rfb_bytes(&[0, 0, 0, 0], &mut agg).unwrap();
        assert_eq!(sess.out_mux.pop_front().unwrap(), vec![1]);
        let mut srv_init = vec![0u8; 24 + 4];
        srv_init[0..2].copy_from_slice(&64u16.to_be_bytes());
        srv_init[2..4].copy_from_slice(&64u16.to_be_bytes());
        srv_init[20..24].copy_from_slice(&4u32.to_be_bytes());
        srv_init[24..28].copy_from_slice(b"test");
        sess.feed_rfb_bytes(&srv_init, &mut agg).unwrap();
        assert_eq!(agg, 64 * 64 * 4);

        // 2. Unsolicited ServerCutText must be dropped.
        let mut cut = vec![RFB_S2C_SERVER_CUT_TEXT, 0, 0, 0];
        cut.extend_from_slice(&6u32.to_be_bytes());
        cut.extend_from_slice(b"secret");
        sess.feed_rfb_bytes(&cut, &mut agg).unwrap();
        assert!(sess.out_uc3.is_empty());

        // 3. Armed copy + Focus delivers UC3H_CLIP_DATA once.
        sess.handle_uc3(HostMsg {
            msg_type: UC3H_FOCUS,
            flags: 0,
            payload: vec![1],
        })
        .unwrap();
        sess.handle_uc3(HostMsg {
            msg_type: UC3H_CLIP_ARM_COPY,
            flags: 42,
            payload: Vec::new(),
        })
        .unwrap();
        sess.feed_rfb_bytes(&cut, &mut agg).unwrap();
        let clip_msg = sess.out_uc3.pop_front().unwrap();
        assert_eq!(u16::from_be_bytes([clip_msg[0], clip_msg[1]]), UC3H_CLIP_DATA);
        assert_eq!(u16::from_be_bytes([clip_msg[2], clip_msg[3]]), 42);
        assert_eq!(&clip_msg[8..], b"secret");

        // 4. Raw 1x1 pixel rect [B=1, G=2, R=3, X=0] -> [0xFF, 3, 2, 1].
        let mut fbu = vec![RFB_S2C_FB_UPDATE, 0, 0, 1];
        fbu.extend_from_slice(&0u16.to_be_bytes());
        fbu.extend_from_slice(&0u16.to_be_bytes());
        fbu.extend_from_slice(&1u16.to_be_bytes());
        fbu.extend_from_slice(&1u16.to_be_bytes());
        fbu.extend_from_slice(&RFB_ENC_RAW.to_be_bytes());
        fbu.extend_from_slice(&[1, 2, 3, 0]);
        sess.feed_rfb_bytes(&fbu, &mut agg).unwrap();
        let frame_msg = sess.out_uc3.pop_front().unwrap();
        assert_eq!(u16::from_be_bytes([frame_msg[0], frame_msg[1]]), UC3H_FRAME);
        // Header(8) + rev(4)+fbw(2)+fbh(2)+flags(2)+rects(2) + x,y,w,h(8) = 28 bytes before pixels.
        assert_eq!(&frame_msg[28..32], &[0xFF, 3, 2, 1]);

        // 5. Server-assigned ExtendedDesktopSize screen ID is echoed on SetDesktopSize.
        let mut eds = vec![RFB_S2C_FB_UPDATE, 0, 0, 1];
        eds.extend_from_slice(&0u16.to_be_bytes()); // x=0
        eds.extend_from_slice(&0u16.to_be_bytes()); // y=0
        eds.extend_from_slice(&64u16.to_be_bytes());
        eds.extend_from_slice(&64u16.to_be_bytes());
        eds.extend_from_slice(&RFB_ENC_EXTENDED_DESKTOP_SIZE.to_be_bytes());
        eds.extend_from_slice(&[1, 0, 0, 0]); // 1 screen
        eds.extend_from_slice(&0x12345678u32.to_be_bytes()); // screen_id assigned by server
        eds.extend_from_slice(&0u16.to_be_bytes());
        eds.extend_from_slice(&0u16.to_be_bytes());
        eds.extend_from_slice(&64u16.to_be_bytes());
        eds.extend_from_slice(&64u16.to_be_bytes());
        eds.extend_from_slice(&0u32.to_be_bytes());
        sess.feed_rfb_bytes(&eds, &mut agg).unwrap();
        sess.out_mux.clear();
        sess.handle_uc3(HostMsg {
            msg_type: UC3H_RESIZE,
            flags: 3,
            payload: vec![3, 0x20, 2, 0x58, 32, 0], // 800x600
        })
        .unwrap();
        let set_size = sess.out_mux.pop_front().unwrap();
        assert_eq!(set_size[0], RFB_C2S_SET_DESKTOP_SIZE);
        assert_eq!(
            u32::from_be_bytes([set_size[8], set_size[9], set_size[10], set_size[11]]),
            0x12345678
        );

        // 6. MuxSupervisor async PkgResult::List & Install/Uninstall handling.
        let sock_path = state_dir.join("uc3");
        let pkg_sock = state_dir.join("uc.pkg");
        let ln = UnixListener::bind(&sock_path).unwrap();
        let (mux_a, _mux_b) = UnixStream::pair().unwrap();
        let mut apps = BTreeMap::new();
        apps.insert(
            "firefox".to_string(),
            crate::pkgd::ManifestEntry {
                executable: Some("/usr/bin/firefox-esr".into()),
                args: None,
                package: Some("firefox-esr".into()),
                flatpak_id: None,
            },
        );
        let mut sup = MuxSupervisor::new(
            ln,
            mux_a,
            pkg_sock,
            SupervisorConfig {
                state_dir: state_dir.clone(),
                auto_approve_install: true,
                approval_channel: false,
                manifest: GuestManifest { apps },
            },
        )
        .unwrap();
        let client = UnixStream::connect(&sock_path).unwrap();
        client.set_nonblocking(true).unwrap();
        let _ = sup.step(10);
        assert_eq!(sup.clients.len(), 1);
        let cid = *sup.clients.keys().next().unwrap();

        sup.apply_pkg_result(PkgResult::List {
            cid,
            installed: Vec::new(),
        });
        let list_pkt = sup.clients.get_mut(&cid).unwrap().out_buf.pop_front().unwrap();
        assert_eq!(u16::from_be_bytes([list_pkt[0], list_pkt[1]]), UC3H_LIST_REPLY);
        let list_count = u16::from_be_bytes([list_pkt[2], list_pkt[3]]);
        assert!(list_count as usize > CURATED_FLATHUB.len());

        sup.apply_pkg_result(PkgResult::Install {
            cid,
            op_kind: 1,
            flatpak_id: "org.example.LongHashApp".into(),
            res: Ok(Some((
                "org.example.hashed_0123".into(),
                Box::new(fallback_classic_suite("hashed")),
            ))),
        });
        assert!(sup.cfg.manifest.apps.contains_key("org.example.hashed_0123"));
        sup.apply_pkg_result(PkgResult::Install {
            cid,
            op_kind: 0,
            flatpak_id: "org.example.LongHashApp".into(),
            res: Ok(None),
        });
        assert!(!sup.cfg.manifest.apps.contains_key("org.example.hashed_0123"));

        let _ = fs::remove_dir_all(&state_dir);
    }

    #[test]
    fn install_approval_channel_enforces_validation_concurrency_deny_timeout_and_approve() {
        assert!(valid_flatpak_id("org.gnome.Calculator"));
        assert!(!valid_flatpak_id("not-reverse-dns"));
        assert!(!valid_flatpak_id("org..gnome.Calc"));
        assert!(!valid_flatpak_id("-bad.gnome.Calc"));

        let state_dir = std::env::temp_dir().join(format!("uc-rfb-approve-{}", std::process::id()));
        let _ = fs::remove_dir_all(&state_dir);
        fs::create_dir_all(&state_dir).unwrap();
        let sock_path = state_dir.join("uc3");
        let pkg_sock = state_dir.join("uc.pkg");
        let ln = UnixListener::bind(&sock_path).unwrap();
        let (mux_a, _mux_b) = UnixStream::pair().unwrap();

        let mut sup = MuxSupervisor::new(
            ln,
            mux_a,
            pkg_sock,
            SupervisorConfig {
                state_dir: state_dir.clone(),
                auto_approve_install: false,
                approval_channel: true,
                manifest: GuestManifest {
                    apps: BTreeMap::new(),
                },
            },
        )
        .unwrap();
        let captured = std::sync::Arc::new(std::sync::Mutex::new(Vec::<String>::new()));
        let cap_ref = std::sync::Arc::clone(&captured);
        sup.approval_sink = Box::new(move |line| {
            cap_ref.lock().unwrap().push(line.to_string());
        });
        let (app_tx, app_rx) = mpsc::channel();
        sup.set_approval_rx(app_rx);

        let client = UnixStream::connect(&sock_path).unwrap();
        client.set_nonblocking(true).unwrap();
        let _ = sup.step(10);
        let cid = *sup.clients.keys().next().unwrap();

        // 1. Invalid Flatpak ID rejected before issuing APPROVAL_REQ.
        let mut bad_p = vec![1u8, 7u8];
        bad_p.extend_from_slice(b"bad..id");
        sup.handle_install_req(cid, &bad_p);
        let bad_rep = sup.clients.get_mut(&cid).unwrap().out_buf.pop_front().unwrap();
        assert_eq!(u16::from_be_bytes([bad_rep[2], bad_rep[3]]), 2);
        assert!(captured.lock().unwrap().is_empty());

        // 2. Valid install emits APPROVAL_REQ and rejects concurrent second request.
        let fp = b"org.gnome.Calculator";
        let mut req1 = vec![1u8, fp.len() as u8];
        req1.extend_from_slice(fp);
        sup.handle_install_req(cid, &req1);
        sup.handle_install_req(cid, &req1);
        let conc_rep = sup.clients.get_mut(&cid).unwrap().out_buf.pop_front().unwrap();
        assert_eq!(u16::from_be_bytes([conc_rep[2], conc_rep[3]]), 1);
        assert!(conc_rep[11..].starts_with(b"approval already pending"));
        assert_eq!(captured.lock().unwrap().len(), 1);
        let line0 = captured.lock().unwrap()[0].clone();
        assert!(line0.starts_with("APPROVAL_REQ "));
        let v: serde_json::Value = serde_json::from_str(line0.strip_prefix("APPROVAL_REQ ").unwrap()).unwrap();
        assert_eq!(v["op"], "install");
        assert_eq!(v["flatpak_id"], "org.gnome.Calculator");
        let id1 = v["id"].as_u64().unwrap();

        // 3. Explicit denial notifies guest and clears pending slot.
        app_tx
            .send(ApprovalDecision {
                id: id1,
                approved: false,
            })
            .unwrap();
        sup.poll_approval();
        assert!(sup.pending_approval.is_none());
        let deny_rep = sup.clients.get_mut(&cid).unwrap().out_buf.pop_front().unwrap();
        assert_eq!(u16::from_be_bytes([deny_rep[2], deny_rep[3]]), 1);
        assert!(deny_rep[11..].starts_with(b"denied by host"));

        // 4. Timeout clears pending slot cleanly.
        sup.handle_install_req(cid, &req1);
        sup.pending_approval.as_mut().unwrap().deadline = Instant::now() - Duration::from_secs(1);
        sup.poll_approval();
        assert!(sup.pending_approval.is_none());
        let to_rep = sup.clients.get_mut(&cid).unwrap().out_buf.pop_front().unwrap();
        assert_eq!(u16::from_be_bytes([to_rep[2], to_rep[3]]), 1);
        assert!(to_rep[11..].starts_with(b"install cancelled or timed out"));

        // 5. Approval enqueues PkgJob::Install (verified via pkg_in_flight == 1).
        sup.handle_install_req(cid, &req1);
        let id3 = sup.pending_approval.as_ref().unwrap().id;
        app_tx
            .send(ApprovalDecision {
                id: id3,
                approved: true,
            })
            .unwrap();
        sup.poll_approval();
        assert!(sup.pending_approval.is_none());
        assert_eq!(sup.pkg_in_flight, 1);

        let _ = fs::remove_dir_all(&state_dir);
    }

    #[test]
    fn gurl_and_inbox_actions_relay_through_mux_with_validation() {
        assert!(valid_http_url(b"https://example.org/test?x=1"));
        assert!(!valid_http_url(b"file:///etc/passwd"));
        assert!(!valid_http_url(b"https://evil\n.com"));
        assert!(valid_inbox_put(&[0u8, 0, 0, 0, 0, 0, 0, 0, 4, 3, b'a', b'.', b'c', b'x', b'y', b'z', b'w']));
        assert!(!valid_inbox_put(&[0u8, 0, 0, 0, 0, 0, 0, 0, 1, 2, b'.', b'.', b'x']));

        let state_dir = std::env::temp_dir().join(format!("uc-rfb-act-{}", std::process::id()));
        let _ = fs::remove_dir_all(&state_dir);
        fs::create_dir_all(&state_dir).unwrap();
        let ln = UnixListener::bind(state_dir.join("uc3")).unwrap();
        let (mux_a, _mux_b) = UnixStream::pair().unwrap();
        let mut apps = BTreeMap::new();
        apps.insert(
            "firefox".into(),
            ManifestEntry {
                executable: Some("/usr/bin/firefox-esr".into()),
                args: None,
                package: Some("firefox-esr".into()),
                flatpak_id: None,
            },
        );
        let mut sup = MuxSupervisor::new(
            ln,
            mux_a,
            state_dir.join("uc.pkg"),
            SupervisorConfig {
                state_dir: state_dir.clone(),
                auto_approve_install: true,
                approval_channel: false,
                manifest: GuestManifest { apps },
            },
        )
        .unwrap();
        let _cli = UnixStream::connect(state_dir.join("uc3")).unwrap();
        let _ = sup.step(10);
        let cid = *sup.clients.keys().next().unwrap();

        let mut op = vec![0u8; 14 + 7];
        op[0..4].copy_from_slice(&1u32.to_be_bytes());
        op[4..8].copy_from_slice(&1u32.to_be_bytes());
        op[8..10].copy_from_slice(&640u16.to_be_bytes());
        op[10..12].copy_from_slice(&480u16.to_be_bytes());
        op[12] = 32;
        op[13] = 7;
        op[14..].copy_from_slice(b"firefox");
        sup.clients.get_mut(&cid).unwrap().in_buf.extend_from_slice(&pack_host_msg(UC3H_OPEN, 0, &op));
        sup.process_client_msgs(cid);
        sup.mux_out.clear();

        sup.clients
            .get_mut(&cid)
            .unwrap()
            .in_buf
            .extend_from_slice(&pack_host_msg(UC3H_OPEN_URL, 0, b"https://example.org/"));
        sup.process_client_msgs(cid);
        let raw_url_frame = sup.mux_out.pop_front().unwrap();
        let url_frame = peek_mux_frame(&raw_url_frame).unwrap().unwrap();
        assert_eq!(url_frame.flags, UC3_MUX_ACTION);
        assert_eq!(url_frame.payload[0], UC3_ACTION_OPEN_URL);
        assert_eq!(&url_frame.payload[1..], b"https://example.org/");

        let mut ib = vec![1u8, 0, 0, 0, 0, 0, 0, 0, 4, 5];
        ib.extend_from_slice(b"a.pdf1234");
        sup.clients
            .get_mut(&cid)
            .unwrap()
            .in_buf
            .extend_from_slice(&pack_host_msg(UC3H_INBOX_PUT, 1, &ib));
        sup.process_client_msgs(cid);
        let raw_ib_frame = sup.mux_out.pop_front().unwrap();
        let ib_frame = peek_mux_frame(&raw_ib_frame).unwrap().unwrap();
        assert_eq!(ib_frame.flags, UC3_MUX_ACTION);
        assert_eq!(ib_frame.payload[0], UC3_ACTION_INBOX_PUT);
        assert_eq!(&ib_frame.payload[1..], ib.as_slice());

        let _ = fs::remove_dir_all(&state_dir);
    }

    #[test]
    fn adopt_client_and_has_activity_track_preaccepted_streams() {
        let state_dir = std::env::temp_dir().join(format!("uc-rfb-adopt-{}", std::process::id()));
        let _ = fs::remove_dir_all(&state_dir);
        fs::create_dir_all(&state_dir).unwrap();
        let (_uc3_path, ln) = bind_uc3_listener(&state_dir).unwrap();
        let (mux_a, _mux_b) = UnixStream::pair().unwrap();
        let (cli_a, _cli_b) = UnixStream::pair().unwrap();

        let mut sup = MuxSupervisor::new(
            ln,
            mux_a,
            state_dir.join("pkg.sock"),
            SupervisorConfig {
                state_dir: state_dir.clone(),
                auto_approve_install: false,
                approval_channel: false,
                manifest: GuestManifest {
                    apps: BTreeMap::new(),
                },
            },
        )
        .unwrap();
        assert!(!sup.has_activity());
        sup.adopt_client(cli_a);
        assert!(sup.has_activity());
        let (_tx, rx) = mpsc::channel();
        sup.set_approval_rx(rx);
        assert!(sup.take_approval_rx().is_some());
        let _ = fs::remove_dir_all(&state_dir);
    }

    #[test]
    fn pipelined_prefetch_and_shm_framebuffer_emit_and_clean_up() {
        let shm_dir = std::env::temp_dir().join(format!("uc-rfb-shm-{}", std::process::id()));
        let _ = fs::remove_dir_all(&shm_dir);
        fs::create_dir_all(&shm_dir).unwrap();
        let open = OpenReq {
            width: 64,
            height: 64,
            depth: 32,
            app_id: "geany".into(),
        };
        let mut agg = 0usize;
        let shm_file_path: PathBuf;
        {
            let mut sess = RfbSession::new(2, 7, open);
            sess.set_shm_dir(Some(shm_dir.clone()));
            sess.feed_rfb_bytes(b"RFB 003.008\n", &mut agg).unwrap();
            sess.out_mux.clear();
            sess.feed_rfb_bytes(&[1, 1], &mut agg).unwrap();
            sess.out_mux.clear();
            sess.feed_rfb_bytes(&[0, 0, 0, 0], &mut agg).unwrap();
            sess.out_mux.clear();
            let mut srv_init = vec![0u8; 24];
            srv_init[0..2].copy_from_slice(&64u16.to_be_bytes());
            srv_init[2..4].copy_from_slice(&64u16.to_be_bytes());
            sess.feed_rfb_bytes(&srv_init, &mut agg).unwrap();
            assert_eq!(sess.out_mux.len(), 2); // init cmds + initial full FBU request
            sess.out_mux.clear();

            let make_fbu = |b: u8, g: u8, r: u8| {
                let mut fbu = vec![RFB_S2C_FB_UPDATE, 0, 0, 1];
                fbu.extend_from_slice(&0u16.to_be_bytes());
                fbu.extend_from_slice(&0u16.to_be_bytes());
                fbu.extend_from_slice(&1u16.to_be_bytes());
                fbu.extend_from_slice(&1u16.to_be_bytes());
                fbu.extend_from_slice(&RFB_ENC_RAW.to_be_bytes());
                fbu.extend_from_slice(&[b, g, r, 0]);
                fbu
            };

            // Frame 1 arrives -> emitted via SHM AND immediately prefetches frame 2 while credit pending!
            sess.feed_rfb_bytes(&make_fbu(10, 20, 30), &mut agg).unwrap();
            assert_eq!(sess.out_mux.len(), 1); // pipelined FBU request sent right away!
            sess.out_mux.clear();
            let msg1 = sess.out_uc3.pop_front().unwrap();
            let flags1 = u16::from_be_bytes([msg1[16], msg1[17]]);
            assert_ne!(flags1 & UC3H_FRAME_SHM, 0);
            let nlen = msg1[20] as usize;
            let name = std::str::from_utf8(&msg1[21..21 + nlen]).unwrap();
            assert!(name.starts_with("ucfb-"));
            shm_file_path = shm_dir.join(name);
            let shm_bytes = fs::read(&shm_file_path).unwrap();
            assert_eq!(shm_bytes.len(), 64 * 64 * 4);
            assert_eq!(&shm_bytes[0..4], &[0xFF, 30, 20, 10]);

            // Prefetched frame 2 completes before PRESENT -> held cleanly, zero RFB spam.
            sess.feed_rfb_bytes(&make_fbu(40, 50, 60), &mut agg).unwrap();
            assert!(sess.out_uc3.is_empty());
            assert!(sess.out_mux.is_empty());

            // PRESENT(rev=1) -> emits frame 2 immediately AND requests frame 3.
            sess.handle_uc3(HostMsg {
                msg_type: UC3H_PRESENT,
                flags: 0,
                payload: 1u32.to_be_bytes().to_vec(),
            })
            .unwrap();
            assert_eq!(sess.out_mux.len(), 1);
            let msg2 = sess.out_uc3.pop_front().unwrap();
            assert_eq!(u32::from_be_bytes([msg2[8], msg2[9], msg2[10], msg2[11]]), 2);
            let shm_bytes2 = fs::read(&shm_file_path).unwrap();
            assert_eq!(&shm_bytes2[0..4], &[0xFF, 60, 50, 40]);
        }
        assert!(!shm_file_path.exists());
        let _ = fs::remove_dir_all(&shm_dir);
    }

    fn running_test_session(w: u16, h: u16) -> RfbSession {
        let mut agg = 0usize;
        let open = OpenReq {
            width: w,
            height: h,
            depth: 32,
            app_id: "firefox".into(),
        };
        let mut sess = RfbSession::new(3, 1, open);
        sess.feed_rfb_bytes(b"RFB 003.008\n", &mut agg).unwrap();
        sess.feed_rfb_bytes(&[1, 1], &mut agg).unwrap();
        sess.feed_rfb_bytes(&[0, 0, 0, 0], &mut agg).unwrap();
        let mut srv_init = vec![0u8; 24];
        srv_init[0..2].copy_from_slice(&w.to_be_bytes());
        srv_init[2..4].copy_from_slice(&h.to_be_bytes());
        sess.feed_rfb_bytes(&srv_init, &mut agg).unwrap();
        sess.out_mux.clear();
        sess
    }

    fn make_raw_full_fbu(w: u16, h: u16, fill_fn: impl Fn(u16, u16) -> [u8; 4]) -> Vec<u8> {
        let mut fbu = vec![RFB_S2C_FB_UPDATE, 0, 0, 1];
        fbu.extend_from_slice(&0u16.to_be_bytes());
        fbu.extend_from_slice(&0u16.to_be_bytes());
        fbu.extend_from_slice(&w.to_be_bytes());
        fbu.extend_from_slice(&h.to_be_bytes());
        fbu.extend_from_slice(&RFB_ENC_RAW.to_be_bytes());
        for row in 0..h {
            for col in 0..w {
                fbu.extend_from_slice(&fill_fn(col, row));
            }
        }
        fbu
    }

    #[test]
    fn identical_raw_frame_triggers_idle_backoff_and_emits_nothing() {
        let mut sess = running_test_session(64, 64);
        let mut agg = 0usize;
        let frame_a = make_raw_full_fbu(64, 64, |_, _| [1, 2, 3, 0]);
        sess.feed_rfb_bytes(&frame_a, &mut agg).unwrap();
        assert_eq!(sess.out_uc3.len(), 1);
        sess.out_uc3.clear();
        sess.out_mux.clear();

        // Acknowledge frame 1 so credit is free (prefetch FBU #2 is already in flight).
        sess.handle_uc3(HostMsg {
            msg_type: UC3H_PRESENT,
            flags: 0,
            payload: 1u32.to_be_bytes().to_vec(),
        })
        .unwrap();
        assert!(sess.rfb_update_in_flight);
        sess.out_mux.clear();

        sess.feed_rfb_bytes(&frame_a, &mut agg).unwrap();
        assert!(sess.out_uc3.is_empty(), "identical frame must not emit UC3H_FRAME");
        assert!(sess.next_update_at.is_some(), "identical frame must schedule idle backoff");
        assert_eq!(sess.idle_streak, 1);
        assert!(sess.out_mux.is_empty(), "must wait for backoff before next FBU request");
    }

    #[test]
    fn partial_row_change_inside_full_raw_fbu_emits_tight_dirty_rect() {
        let mut sess = running_test_session(64, 64);
        let mut agg = 0usize;
        let frame_a = make_raw_full_fbu(64, 64, |_, _| [10, 20, 30, 0]);
        sess.feed_rfb_bytes(&frame_a, &mut agg).unwrap();
        sess.out_uc3.clear();
        sess.handle_uc3(HostMsg {
            msg_type: UC3H_PRESENT,
            flags: 0,
            payload: 1u32.to_be_bytes().to_vec(),
        })
        .unwrap();
        sess.out_mux.clear();

        let frame_b = make_raw_full_fbu(64, 64, |_, y| {
            if (2..=4).contains(&y) {
                [99, 88, 77, 0]
            } else {
                [10, 20, 30, 0]
            }
        });
        sess.feed_rfb_bytes(&frame_b, &mut agg).unwrap();
        let msg = sess.out_uc3.pop_front().expect("changed rows must emit frame");
        let nrects = u16::from_be_bytes([msg[18], msg[19]]);
        assert_eq!(nrects, 1);
        let rx = u16::from_be_bytes([msg[20], msg[21]]);
        let ry = u16::from_be_bytes([msg[22], msg[23]]);
        let rw = u16::from_be_bytes([msg[24], msg[25]]);
        let rh = u16::from_be_bytes([msg[26], msg[27]]);
        assert_eq!((rx, ry, rw, rh), (0, 2, 64, 3));
        assert_eq!(sess.idle_streak, 0);
        assert!(sess.next_update_at.is_none());
    }

    #[test]
    fn input_clears_idle_backoff_and_requests_update_immediately() {
        let mut sess = running_test_session(64, 64);
        let mut agg = 0usize;
        let frame_a = make_raw_full_fbu(64, 64, |_, _| [1, 2, 3, 0]);
        sess.feed_rfb_bytes(&frame_a, &mut agg).unwrap();
        sess.out_uc3.clear();
        sess.handle_uc3(HostMsg {
            msg_type: UC3H_PRESENT,
            flags: 0,
            payload: 1u32.to_be_bytes().to_vec(),
        })
        .unwrap();
        sess.out_mux.clear();

        sess.feed_rfb_bytes(&frame_a, &mut agg).unwrap();
        assert!(sess.next_update_at.is_some());
        assert!(sess.out_mux.is_empty());

        sess.handle_uc3(HostMsg {
            msg_type: UC3H_FOCUS,
            flags: 0,
            payload: vec![1],
        })
        .unwrap();
        assert_eq!(sess.idle_streak, 0);
        assert!(sess.next_update_at.is_none());
        assert_eq!(sess.out_mux.len(), 1);
        sess.out_mux.clear();

        // Trigger idle backoff again, then wake via UC3H_INPUT pointer move.
        sess.feed_rfb_bytes(&frame_a, &mut agg).unwrap();
        assert!(sess.next_update_at.is_some());
        let mut ptr = [0u8; 8];
        ptr[0] = UC3_INPUT_POINTER_MOVE;
        ptr[2..4].copy_from_slice(&3u16.to_be_bytes());
        ptr[4..6].copy_from_slice(&4u16.to_be_bytes());
        sess.handle_uc3(HostMsg {
            msg_type: UC3H_INPUT,
            flags: 0,
            payload: ptr.to_vec(),
        })
        .unwrap();
        assert_eq!(sess.idle_streak, 0);
        assert!(sess.next_update_at.is_none());
        assert_eq!(sess.out_mux.len(), 2); // pointer event + immediate FBU request
    }

    #[test]
    fn latest_frame_wins_allows_overwrite_after_33ms_while_credit_pending() {
        let mut sess = running_test_session(64, 64);
        let mut agg = 0usize;
        let frame_1 = make_raw_full_fbu(64, 64, |_, _| [1, 1, 1, 0]);
        sess.feed_rfb_bytes(&frame_1, &mut agg).unwrap();
        assert_eq!(sess.pending_credit_rev, Some(1));
        sess.out_uc3.clear();
        sess.out_mux.clear();

        // First prefetch completes before PRESENT: throttled while < 33ms.
        let frame_2 = make_raw_full_fbu(64, 64, |_, _| [2, 2, 2, 0]);
        sess.feed_rfb_bytes(&frame_2, &mut agg).unwrap();
        assert!(sess.prefetched_while_pending);
        assert!(sess.out_mux.is_empty());
        assert!(sess.next_update_at.is_some());

        // Simulate 40ms elapsed while credit is still held -> timer wakes to overwrite stale prefetch.
        sess.last_pending_prefetch_at = Some(Instant::now() - Duration::from_millis(40));
        sess.next_update_at = Some(Instant::now() - Duration::from_millis(1));
        sess.maybe_request_update();
        assert_eq!(sess.out_mux.len(), 1);
        assert!(sess.rfb_update_in_flight);
    }

    #[test]
    fn extended_desktop_size_same_geometry_keeps_incremental_mode() {
        let mut sess = running_test_session(64, 64);
        let mut agg = 0usize;
        // Simulate wayvnc echoing ExtendedDesktopSize(x=0, w=64, h=64) alongside Raw pixels
        // in response to our initial non-incremental FramebufferUpdateRequest.
        let mut fbu = vec![RFB_S2C_FB_UPDATE, 0, 0, 2];
        // Rect 1: ExtendedDesktopSize same geometry (64x64)
        fbu.extend_from_slice(&0u16.to_be_bytes());
        fbu.extend_from_slice(&0u16.to_be_bytes());
        fbu.extend_from_slice(&64u16.to_be_bytes());
        fbu.extend_from_slice(&64u16.to_be_bytes());
        fbu.extend_from_slice(&RFB_ENC_EXTENDED_DESKTOP_SIZE.to_be_bytes());
        fbu.extend_from_slice(&[1, 0, 0, 0]); // 1 screen
        fbu.extend_from_slice(&7u32.to_be_bytes());
        fbu.extend_from_slice(&0u16.to_be_bytes());
        fbu.extend_from_slice(&0u16.to_be_bytes());
        fbu.extend_from_slice(&64u16.to_be_bytes());
        fbu.extend_from_slice(&64u16.to_be_bytes());
        fbu.extend_from_slice(&0u32.to_be_bytes());
        // Rect 2: 64x64 Raw pixels
        fbu.extend_from_slice(&0u16.to_be_bytes());
        fbu.extend_from_slice(&0u16.to_be_bytes());
        fbu.extend_from_slice(&64u16.to_be_bytes());
        fbu.extend_from_slice(&64u16.to_be_bytes());
        fbu.extend_from_slice(&RFB_ENC_RAW.to_be_bytes());
        fbu.extend(std::iter::repeat_n([5, 6, 7, 0], 64 * 64).flatten());

        sess.feed_rfb_bytes(&fbu, &mut agg).unwrap();
        assert!(!sess.dirty_full);
        assert!(!sess.need_full_frame);
        let req = sess.out_mux.pop_front().expect("next FBU request must be queued");
        assert_eq!(req[0], RFB_C2S_FB_UPDATE_REQ);
        assert_eq!(req[1], 1, "must request incremental updates, not non-incremental loop");
    }

    #[test]
    fn raw_padding_byte_noise_does_not_mark_dirty_or_emit_frame() {
        let mut sess = running_test_session(64, 64);
        let mut agg = 0usize;
        let frame_a = make_raw_full_fbu(64, 64, |x, y| [x as u8, y as u8, 42, 0x00]);
        sess.feed_rfb_bytes(&frame_a, &mut agg).unwrap();
        sess.out_uc3.clear();
        sess.handle_uc3(HostMsg {
            msg_type: UC3H_PRESENT,
            flags: 0,
            payload: 1u32.to_be_bytes().to_vec(),
        })
        .unwrap();

        // Only X padding byte[3] differs -> must be treated as unchanged.
        let frame_b = make_raw_full_fbu(64, 64, |x, y| [x as u8, y as u8, 42, 0x7F]);
        sess.feed_rfb_bytes(&frame_b, &mut agg).unwrap();
        assert!(sess.out_uc3.is_empty());
        assert!(sess.dirty_rects.is_empty());
        assert_eq!(sess.idle_streak, 1);
    }

    #[test]
    fn copyrect_and_16bpp_emit_expected_mac_be_pixels() {
        let mut sess = running_test_session(64, 64);
        sess.pixel_depth = 16;
        let mut agg = 0usize;

        // Top rows: bright red [B=0, G=0, R=255, X=13]; rows >= 4: black.
        let frame_a = make_raw_full_fbu(64, 64, |_x, y| {
            if y < 4 {
                [0x00, 0x00, 0xFF, 0x13]
            } else {
                [0x00, 0x00, 0x00, 0x00]
            }
        });
        sess.feed_rfb_bytes(&frame_a, &mut agg).unwrap();
        let msg16 = sess.out_uc3.pop_front().unwrap();
        let flags16 = u16::from_be_bytes([msg16[16], msg16[17]]);
        assert_ne!(flags16 & UC3H_FRAME_DEPTH16, 0);
        // Header (8) + rev/w/h/flags/rects (12) + rect hdr (8) -> red RGB555 BE = 0x7C00
        assert_eq!(&msg16[28..30], &[0x7C, 0x00]);
        sess.handle_uc3(HostMsg {
            msg_type: UC3H_PRESENT,
            flags: 0,
            payload: 1u32.to_be_bytes().to_vec(),
        })
        .unwrap();

        // CopyRect from (0,0) 8x4 to (8,10), switching depth to 32bpp.
        sess.pixel_depth = 32;
        let mut cp = vec![RFB_S2C_FB_UPDATE, 0, 0, 1];
        cp.extend_from_slice(&8u16.to_be_bytes());
        cp.extend_from_slice(&10u16.to_be_bytes());
        cp.extend_from_slice(&8u16.to_be_bytes());
        cp.extend_from_slice(&4u16.to_be_bytes());
        cp.extend_from_slice(&RFB_ENC_COPYRECT.to_be_bytes());
        cp.extend_from_slice(&0u16.to_be_bytes());
        cp.extend_from_slice(&0u16.to_be_bytes());
        sess.feed_rfb_bytes(&cp, &mut agg).unwrap();
        let msg32 = sess.out_uc3.pop_front().unwrap();
        let flags32 = u16::from_be_bytes([msg32[16], msg32[17]]);
        assert_eq!(flags32 & UC3H_FRAME_DEPTH16, 0);
        assert_eq!(&msg32[28..32], &[0xFF, 0xFF, 0x00, 0x00]);
    }

    #[test]
    fn tight_fill_rect_emits_mac_be_argb32_and_skips_duplicate_frame() {
        let mut sess = running_test_session(64, 64);
        let mut agg = 0usize;
        let mut fbu = vec![RFB_S2C_FB_UPDATE, 0, 0, 1];
        fbu.extend_from_slice(&0u16.to_be_bytes());
        fbu.extend_from_slice(&0u16.to_be_bytes());
        fbu.extend_from_slice(&64u16.to_be_bytes());
        fbu.extend_from_slice(&64u16.to_be_bytes());
        fbu.extend_from_slice(&RFB_ENC_TIGHT.to_be_bytes());
        // Fill subencoding (0x80) with LE TPIXEL [B=0x11, G=0x22, R=0x33]
        fbu.extend_from_slice(&[0x80, 0x11, 0x22, 0x33]);

        // Feed fragmented byte-by-byte across Tight rect boundary to verify probe_rect_len.
        for b in &fbu[..fbu.len() - 1] {
            sess.feed_rfb_bytes(&[*b], &mut agg).unwrap();
            assert!(sess.out_uc3.is_empty());
        }
        sess.feed_rfb_bytes(&fbu[fbu.len() - 1..], &mut agg).unwrap();
        let msg = sess.out_uc3.pop_front().unwrap();
        assert_eq!(&msg[28..32], &[0xFF, 0x33, 0x22, 0x11]);
        assert_eq!(sess.tight.stats.fill_rects, 1);

        sess.handle_uc3(HostMsg {
            msg_type: UC3H_PRESENT,
            flags: 0,
            payload: 1u32.to_be_bytes().to_vec(),
        })
        .unwrap();
        sess.feed_rfb_bytes(&fbu, &mut agg).unwrap();
        assert!(sess.out_uc3.is_empty());
        assert_eq!(sess.idle_streak, 1);
    }
}
