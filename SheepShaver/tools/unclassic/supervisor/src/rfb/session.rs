//! Per-session RFB 003.008 protocol state machine and frame/input pipeline.

use super::codec::{
    coalesce_rects, idle_backoff_delay, rfb_client_cut_text, rfb_fb_update_req, rfb_key_event,
    rfb_pointer_event, rfb_set_desktop_size, rfb_set_encodings, rfb_set_pixel_format_32le,
    rfb_use_tight, PendingFbu, RfbStage, ScreenInfo, ShmFramebuffer, RFB_ENC_COPYRECT,
    RFB_ENC_DESKTOP_SIZE, RFB_ENC_EXTENDED_DESKTOP_SIZE, RFB_ENC_LAST_RECT, RFB_ENC_RAW,
    RFB_S2C_BELL, RFB_S2C_FB_UPDATE, RFB_S2C_SERVER_CUT_TEXT, RFB_S2C_SET_CMAP,
};
use super::{
    MAX_AGGREGATE_FB_BYTES, MAX_DIRTY_RECTS, MAX_RFB_BUF_BYTES, MAX_RFB_RECTS_PER_UPDATE,
};
use crate::keys::{adb_to_keysym, mac_buttons_to_rfb, InputState};
use crate::pixel::{
    le_xrgb8888_to_mac_be_argb32, le_xrgb8888_to_mac_be_argb32_diff, mac_be_argb32_to_mac_be_rgb555,
};
use crate::protocol::{
    pack_host_msg, truncate_utf8, HostMsg, OpenReq, UC3H_CLIP_ARM_COPY, UC3H_CLIP_DATA,
    UC3H_CLIP_PUT, UC3H_CLOSE, UC3H_FOCUS, UC3H_FRAME, UC3H_FRAME_DEPTH16, UC3H_FRAME_FULL,
    UC3H_FRAME_SHM, UC3H_INPUT, UC3H_MENU, UC3H_PAUSE, UC3H_PRESENT, UC3H_PRESENT_DROPPED,
    UC3H_REFRESH, UC3H_RESIZE, UC3H_RESIZED, UC3_CLIP_MAX_BYTES, UC3_INPUT_KEY_DOWN,
    UC3_INPUT_KEY_UP, UC3_INPUT_MODIFIERS, UC3_INPUT_POINTER_BUTTON, UC3_INPUT_POINTER_MOVE,
    UC3_INPUT_POINTER_WHEEL, UC3_INPUT_RELEASE_ALL, UC3_MAX_HEIGHT, UC3_MAX_WIDTH, UC3_MIN_HEIGHT,
    UC3_MIN_WIDTH,
};
use crate::tight::{TightDecoder, RFB_ENC_TIGHT};
use std::collections::{HashMap, VecDeque};
use std::path::PathBuf;
use std::time::{Duration, Instant};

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
    pub(crate) dirty_full: bool,
    pub(crate) dirty_rects: Vec<(u16, u16, u16, u16)>,
    pub(crate) need_full_frame: bool,
    pub(crate) rfb_update_in_flight: bool,
    pub(crate) prefetched_while_pending: bool,
    pub(crate) pending_credit_rev: Option<u32>,
    pub(crate) frame_backpressure_retry: bool,
    pub(crate) idle_streak: u8,
    pub(crate) next_update_at: Option<Instant>,
    pub(crate) last_pending_prefetch_at: Option<Instant>,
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

    pub(crate) out_mux: VecDeque<Vec<u8>>,
    pub(crate) out_uc3: VecDeque<Vec<u8>>,
    pub(crate) tight: TightDecoder,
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
            frame_backpressure_retry: false,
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

    /// Recover cleanly when `UC3H_FRAME` cannot be delivered due to output queue
    /// pressure: release the undelivered frame's credit and schedule a full refresh
    /// once queue space returns so the session can never deadlock waiting for PRESENT.
    pub(crate) fn on_frame_dropped_for_backpressure(&mut self, dropped_rev: Option<u32>) {
        if dropped_rev.is_none() || self.pending_credit_rev == dropped_rev {
            self.pending_credit_rev = None;
            self.prefetched_while_pending = false;
            self.last_pending_prefetch_at = None;
        }
        self.dirty_full = true;
        self.need_full_frame = true;
        self.idle_streak = 0;
        self.frame_backpressure_retry = true;
        self.next_update_at = Some(Instant::now() + Duration::from_millis(16));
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
            return Err(format!(
                "aggregate RFB framebuffer limit exceeded for {w}x{h}"
            ));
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
        self.frame_backpressure_retry = false;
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
                let Some(rect_len) = TightDecoder::probe_rect_len(&self.rfb_slice()[12..], w, h)?
                else {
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
                    let src_be32 =
                        self.tight
                            .decode_rect(&self.rfb_buf[base..base + rect_len], w, h)?;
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

    pub(crate) fn wake_interactive(&mut self) {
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

    pub(crate) fn maybe_request_update(&mut self) {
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
                    eprintln!(
                        "uc-supervisor shm fb disabled for ch={}: {e}",
                        self.channel_id
                    );
                    return None;
                }
            }
        }
        self.shm_fb.as_mut()
    }

    pub(crate) fn maybe_emit_frame(&mut self) {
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
            out.extend_from_slice(&rfb_pointer_event(
                0,
                self.input.pointer_x,
                self.input.pointer_y,
            ));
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
                for (delta, pos_bit, neg_bit) in
                    [(dy, 1u8 << 3, 1u8 << 4), (dx, 1u8 << 6, 1u8 << 5)]
                {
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
