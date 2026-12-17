//! RFB 003.008 wire encoders, dirty-rect coalescing, and SHM framebuffer storage.

use crate::protocol::UC3_HOST_MAX_FRAME;
use crate::tight::{RFB_ENC_COMPRESS_LEVEL_BASE, RFB_ENC_JPEG_QUALITY_BASE, RFB_ENC_TIGHT};
use std::fs;
use std::path::{Path, PathBuf};
use std::time::Duration;

pub(crate) const RFB_S2C_FB_UPDATE: u8 = 0;
pub(crate) const RFB_S2C_SET_CMAP: u8 = 1;
pub(crate) const RFB_S2C_BELL: u8 = 2;
pub(crate) const RFB_S2C_SERVER_CUT_TEXT: u8 = 3;

pub(crate) const RFB_C2S_SET_PIXEL_FORMAT: u8 = 0;
pub(crate) const RFB_C2S_SET_ENCODINGS: u8 = 2;
pub(crate) const RFB_C2S_FB_UPDATE_REQ: u8 = 3;
pub(crate) const RFB_C2S_KEY_EVENT: u8 = 4;
pub(crate) const RFB_C2S_POINTER_EVENT: u8 = 5;
pub(crate) const RFB_C2S_CLIENT_CUT_TEXT: u8 = 6;
pub(crate) const RFB_C2S_SET_DESKTOP_SIZE: u8 = 251;

pub(crate) const RFB_ENC_RAW: i32 = 0;
pub(crate) const RFB_ENC_COPYRECT: i32 = 1;
pub(crate) const RFB_ENC_DESKTOP_SIZE: i32 = -223;
pub(crate) const RFB_ENC_LAST_RECT: i32 = -224;
pub(crate) const RFB_ENC_EXTENDED_DESKTOP_SIZE: i32 = -308;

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
pub(crate) enum RfbStage {
    Version,
    SecTypes,
    SecResult,
    ServerInit,
    Running,
}

pub(crate) struct PendingFbu {
    pub(crate) remaining: u16,
    pub(crate) pixels_seen: usize,
    pub(crate) changed_pixels: usize,
    pub(crate) resized: Option<(u16, u16)>,
}

pub(crate) fn idle_backoff_delay(streak: u8) -> Duration {
    match streak {
        0 => Duration::ZERO,
        1 => Duration::from_millis(33),
        2 => Duration::from_millis(66),
        3 => Duration::from_millis(125),
        _ => Duration::from_millis(200),
    }
}

pub(crate) fn rfb_set_pixel_format_32le() -> [u8; 20] {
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

pub(crate) fn rfb_use_tight() -> bool {
    !matches!(
        std::env::var("UC_RFB_ENCODING").as_deref(),
        Ok("raw") | Ok("RAW")
    )
}

pub(crate) fn rfb_env_level(name: &str, default: i32) -> i32 {
    std::env::var(name)
        .ok()
        .and_then(|s| s.trim().parse::<i32>().ok())
        .map(|v| v.clamp(0, 9))
        .unwrap_or(default)
}

pub(crate) fn rfb_set_encodings() -> Vec<u8> {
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

pub(crate) fn rfb_fb_update_req(incremental: bool, x: u16, y: u16, w: u16, h: u16) -> [u8; 10] {
    let mut b = [0u8; 10];
    b[0] = RFB_C2S_FB_UPDATE_REQ;
    b[1] = u8::from(incremental);
    b[2..4].copy_from_slice(&x.to_be_bytes());
    b[4..6].copy_from_slice(&y.to_be_bytes());
    b[6..8].copy_from_slice(&w.to_be_bytes());
    b[8..10].copy_from_slice(&h.to_be_bytes());
    b
}

pub(crate) fn rfb_key_event(down: bool, keysym: u32) -> [u8; 8] {
    let mut b = [0u8; 8];
    b[0] = RFB_C2S_KEY_EVENT;
    b[1] = u8::from(down);
    b[4..8].copy_from_slice(&keysym.to_be_bytes());
    b
}

pub(crate) fn rfb_pointer_event(buttons: u8, x: u16, y: u16) -> [u8; 6] {
    let mut b = [0u8; 6];
    b[0] = RFB_C2S_POINTER_EVENT;
    b[1] = buttons;
    b[2..4].copy_from_slice(&x.to_be_bytes());
    b[4..6].copy_from_slice(&y.to_be_bytes());
    b
}

pub(crate) fn rfb_client_cut_text(data: &[u8]) -> Vec<u8> {
    let mut b = Vec::with_capacity(8 + data.len());
    b.push(RFB_C2S_CLIENT_CUT_TEXT);
    b.extend_from_slice(&[0u8; 3]);
    b.extend_from_slice(&(data.len() as u32).to_be_bytes());
    b.extend_from_slice(data);
    b
}

pub(crate) fn rfb_set_desktop_size(w: u16, h: u16, screens: &[ScreenInfo]) -> Vec<u8> {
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

pub(crate) fn coalesce_rects(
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
    if clipped.len() > 32
        || (clipped.len() > 1 && total_area > (fb_w as usize * fb_h as usize * 3) / 4)
    {
        let min_x = clipped.iter().map(|r| r.0).min().unwrap_or(0);
        let min_y = clipped.iter().map(|r| r.1).min().unwrap_or(0);
        let max_x = clipped.iter().map(|r| r.0 + r.2).max().unwrap_or(fb_w);
        let max_y = clipped.iter().map(|r| r.1 + r.3).max().unwrap_or(fb_h);
        return vec![(min_x, min_y, max_x - min_x, max_y - min_y)];
    }
    clipped
}

pub(crate) struct ShmFramebuffer {
    path: PathBuf,
    ptr: *mut libc::c_void,
    len: usize,
    pub(crate) w: u16,
    pub(crate) h: u16,
    pub(crate) depth: u8,
    pub(crate) name: String,
}

impl ShmFramebuffer {
    pub(crate) fn create(dir: &Path, name: &str, w: u16, h: u16, depth: u8) -> Result<Self, String> {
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

    pub(crate) fn as_mut_slice(&mut self) -> &mut [u8] {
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
