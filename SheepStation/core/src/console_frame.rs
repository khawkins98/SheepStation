// Retained read-only SHM frame snapshot helpers (#3811); wired into Library thumbnails and bug reports in #3814.
#![allow(dead_code)]

use crate::rpc_client::{ConsoleFrameStatus, RpcClient};
use std::ffi::CStr;
use std::fs;
use std::io;
use std::os::fd::{AsRawFd, FromRawFd, OwnedFd};
use std::os::unix::net::UnixListener;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU64, Ordering};

pub struct Channel {
    directory: PathBuf,
    listener: UnixListener,
    pub bound_peer: Option<u32>,
    last_frame: Option<Header>,
}

// BEGIN GENERATED SHM SCHEMA (tools/rpc_schema_gen.py)
pub const CONSOLE_FRAME_VERSION: u64 = 1;
pub const CONSOLE_FRAME_MAX_DIMENSION: u32 = 4096;
pub const CONSOLE_FRAME_MAX_PIXELS: u64 = 8847360;
pub const CONSOLE_FRAME_MAX_BYTES: usize = 268435456;

#[derive(Clone, Copy, Default)]
#[repr(C)]
pub struct Header {
    pub version: u64,
    pub session: u64,
    pub generation: u64,
    pub sequence: u64,
    pub width: u64,
    pub height: u64,
    pub stride: u64,
    pub size: u64,
}
// END GENERATED SHM SCHEMA (tools/rpc_schema_gen.py)

pub struct Frame {
    pub header: Header,
    pub fd: OwnedFd,
    pub peer: u32,
}

pub enum Snapshot {
    Pending,
    Unavailable,
    Ready(Frame),
}

extern "C" {
    fn ss_console_receive(socket: libc::c_int, peer: u32, header: *mut Header) -> libc::c_int;
}

impl Channel {
    pub fn new() -> io::Result<Self> {
        // Darwin's sockaddr_un has a 104-byte path. mkdtemp in /tmp keeps
        // long VM bundle paths out of the endpoint and supplies mode 0700.
        let mut template = *b"/tmp/ss-frame.XXXXXX\0";
        if unsafe { libc::mkdtemp(template.as_mut_ptr().cast()) }.is_null() {
            return Err(io::Error::last_os_error());
        }
        let directory = PathBuf::from(
            CStr::from_bytes_until_nul(&template)
                .unwrap()
                .to_str()
                .unwrap(),
        );
        let socket = directory.join("frame");
        let listener = UnixListener::bind(&socket).and_then(|listener| {
            listener.set_nonblocking(true)?;
            Ok(listener)
        });
        match listener {
            Ok(listener) => Ok(Self {
                directory,
                listener,
                bound_peer: None,
                last_frame: None,
            }),
            Err(error) => {
                let _ = fs::remove_file(socket);
                let _ = fs::remove_dir(&directory);
                Err(error)
            }
        }
    }

    pub fn request(
        &mut self,
        peer: u32,
        session: u32,
        negotiate: impl FnOnce(&str) -> Result<Option<ConsoleFrameStatus>, String>,
    ) -> Result<Snapshot, String> {
        // A sender that disconnected mid-transfer may have left an unopened
        // connection queued. Only the next negotiated connection can answer.
        for _ in 0..4 {
            if self.listener.accept().is_err() {
                break;
            }
        }
        match negotiate(self.directory.join("frame").to_str().unwrap())? {
            None | Some(ConsoleFrameStatus::Pending) => return Ok(Snapshot::Pending),
            Some(ConsoleFrameStatus::Unavailable) => return Ok(Snapshot::Unavailable),
            Some(ConsoleFrameStatus::Ready) => {}
        }
        let Ok((stream, _)) = self.listener.accept() else {
            return Ok(Snapshot::Unavailable);
        };
        let mut header = Header::default();
        let fd = unsafe { ss_console_receive(stream.as_raw_fd(), peer, &mut header) };
        if fd < 0 {
            return Ok(Snapshot::Unavailable);
        }
        let fd = unsafe { OwnedFd::from_raw_fd(fd) };
        if header.session != u64::from(session) {
            return Ok(Snapshot::Unavailable);
        }
        if let Some(last) = self.last_frame {
            if header.generation < last.generation
                || header.sequence <= last.sequence
                || (header.generation == last.generation
                    && (header.width, header.height) != (last.width, last.height))
            {
                return Ok(Snapshot::Unavailable);
            }
        }
        if self.last_frame.is_none_or(|last| {
            (last.session, last.generation) != (header.session, header.generation)
        }) {
            eprintln!("[CONSOLE-FRAME] received=readonly-shm peer={peer} session={} generation={} sequence={} bytes={}",
                header.session, header.generation, header.sequence, header.size);
        }
        self.last_frame = Some(header);
        Ok(Snapshot::Ready(Frame { header, fd, peer }))
    }
}

pub fn negotiate(
    rpc: &mut Option<RpcClient>,
    session: u32,
    path: &str,
) -> Result<Option<ConsoleFrameStatus>, String> {
    exchange(rpc, |client| client.console_frame(session, path))
}

pub fn exchange<T>(
    rpc: &mut Option<RpcClient>,
    invoke: impl FnOnce(&mut RpcClient) -> Result<T, String>,
) -> Result<Option<T>, String> {
    let Some(client) = rpc.as_mut() else {
        return Ok(None);
    };
    let result = invoke(client);
    if result.is_err() {
        // A partial status or un-restored timeout cannot be inherited by a control.
        *rpc = None;
    }
    result.map(Some)
}

fn validate_frame_dimensions(width: u32, height: u32) -> Result<usize, String> {
    if width == 0
        || height == 0
        || width > CONSOLE_FRAME_MAX_DIMENSION
        || height > CONSOLE_FRAME_MAX_DIMENSION
    {
        return Err(format!("Invalid console frame dimensions: {width}x{height}"));
    }
    let pixel_count_u64 = (width as u64)
        .checked_mul(height as u64)
        .ok_or_else(|| "Console frame pixel count overflow".to_string())?;
    if pixel_count_u64 > CONSOLE_FRAME_MAX_PIXELS {
        return Err(format!(
            "Console frame pixel count {pixel_count_u64} exceeds cap {CONSOLE_FRAME_MAX_PIXELS}"
        ));
    }
    usize::try_from(pixel_count_u64)
        .map_err(|_| "Console frame pixel count overflow".to_string())
}

pub fn encode_bgra_png(width: u32, height: u32, bgra: &[u8]) -> Result<Vec<u8>, String> {
    let pixel_count = validate_frame_dimensions(width, height)?;
    let expected_len = pixel_count
        .checked_mul(4)
        .ok_or_else(|| "Console frame byte length overflow".to_string())?;
    if bgra.len() != expected_len {
        return Err(format!(
            "Console frame buffer size mismatch: expected {expected_len} bytes for {width}x{height}, got {}",
            bgra.len()
        ));
    }
    let mut rgba = Vec::with_capacity(expected_len);
    for px in bgra.chunks_exact(4) {
        rgba.extend_from_slice(&[px[2], px[1], px[0], 0xff]);
    }
    let mut png_bytes = Vec::new();
    {
        let mut encoder = png::Encoder::new(&mut png_bytes, width, height);
        encoder.set_color(png::ColorType::Rgba);
        encoder.set_depth(png::BitDepth::Eight);
        let mut writer = encoder
            .write_header()
            .map_err(|e| format!("PNG header encode error: {e}"))?;
        writer
            .write_image_data(&rgba)
            .map_err(|e| format!("PNG pixel encode error: {e}"))?;
    }
    Ok(png_bytes)
}

struct MappedShm {
    ptr: *mut libc::c_void,
    len: usize,
}

impl Drop for MappedShm {
    fn drop(&mut self) {
        unsafe {
            libc::munmap(self.ptr, self.len);
        }
    }
}

pub fn capture_frame_to_png(frame: &Frame) -> Result<Vec<u8>, String> {
    let width = u32::try_from(frame.header.width)
        .map_err(|_| "Console frame width out of range".to_string())?;
    let height = u32::try_from(frame.header.height)
        .map_err(|_| "Console frame height out of range".to_string())?;
    let _ = validate_frame_dimensions(width, height)?;
    let stride = usize::try_from(frame.header.stride)
        .map_err(|_| "Console frame stride out of range".to_string())?;
    let size = usize::try_from(frame.header.size)
        .map_err(|_| "Console frame size out of range".to_string())?;
    let row_bytes = (width as usize)
        .checked_mul(4)
        .ok_or_else(|| "Console frame row size overflow".to_string())?;
    if stride < row_bytes {
        return Err(format!(
            "Console frame stride {stride} smaller than row width {row_bytes}"
        ));
    }
    let required_bytes = stride
        .checked_mul(height as usize)
        .ok_or_else(|| "Console frame mapped span overflow".to_string())?;
    if size == 0 || size < required_bytes || size > CONSOLE_FRAME_MAX_BYTES {
        return Err(format!(
            "Console frame SHM size {size} invalid for {width}x{height} stride {stride}"
        ));
    }

    let ptr = unsafe {
        libc::mmap(
            std::ptr::null_mut(),
            size,
            libc::PROT_READ,
            libc::MAP_SHARED,
            frame.fd.as_raw_fd(),
            0,
        )
    };
    if ptr == libc::MAP_FAILED {
        return Err(format!(
            "Failed to mmap console frame SHM: {}",
            io::Error::last_os_error()
        ));
    }
    let _guard = MappedShm { ptr, len: size };
    let mapped = unsafe { std::slice::from_raw_parts(ptr.cast::<u8>(), size) };

    if stride == row_bytes {
        encode_bgra_png(width, height, &mapped[..row_bytes * height as usize])
    } else {
        let mut packed = Vec::with_capacity(row_bytes * height as usize);
        for row in 0..height as usize {
            let start = row * stride;
            packed.extend_from_slice(&mapped[start..start + row_bytes]);
        }
        encode_bgra_png(width, height, &packed)
    }
}

static SCREENSHOT_TMP_SEQ: AtomicU64 = AtomicU64::new(1);

pub fn write_screenshot_atomic(vm_dir: &Path, png_bytes: &[u8]) -> Result<(), String> {
    let seq = SCREENSHOT_TMP_SEQ.fetch_add(1, Ordering::Relaxed);
    let tmp_path = vm_dir.join(format!(".screenshot.{}.{}.tmp", std::process::id(), seq));
    let dest_path = vm_dir.join("screenshot.png");
    if let Err(e) = fs::write(&tmp_path, png_bytes) {
        let _ = fs::remove_file(&tmp_path);
        return Err(format!("Failed to write screenshot temp file: {e}"));
    }
    if let Err(e) = fs::rename(&tmp_path, &dest_path) {
        let _ = fs::remove_file(&tmp_path);
        return Err(format!("Failed to install screenshot.png: {e}"));
    }
    Ok(())
}

impl Drop for Channel {
    fn drop(&mut self) {
        let _ = fs::remove_file(self.directory.join("frame"));
        let _ = fs::remove_dir(&self.directory);
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::os::unix::fs::PermissionsExt;

    #[test]
    fn header_layout_and_schema_constants_match_c_abi() {
        assert_eq!(std::mem::size_of::<Header>(), 64);
        assert_eq!(std::mem::align_of::<Header>(), 8);
        assert_eq!(CONSOLE_FRAME_VERSION, 1);
        assert_eq!(CONSOLE_FRAME_MAX_DIMENSION, 4096);
        assert_eq!(CONSOLE_FRAME_MAX_PIXELS, 4096 * 2160);
        assert_eq!(CONSOLE_FRAME_MAX_BYTES, 256 * 1024 * 1024);
    }

    #[test]
    fn channel_creates_private_socket_dir_and_cleans_up_on_drop() {
        let channel = Channel::new().unwrap();
        let dir = channel.directory.clone();
        let mode = fs::metadata(&dir).unwrap().permissions().mode() & 0o777;
        assert_eq!(mode, 0o700);
        assert!(dir.join("frame").exists());
        drop(channel);
        assert!(!dir.exists());
    }

    #[test]
    fn encode_bgra_png_produces_valid_png_with_expected_dimensions() {
        // 2x2 BGRA pixels with varying alpha (forced opaque in output).
        let bgra = vec![
            0xff, 0x00, 0x00, 0x00, // blue
            0x00, 0xff, 0x00, 0x80, // green
            0x00, 0x00, 0xff, 0xff, // red
            0xff, 0xff, 0xff, 0x40, // white
        ];
        let encoded = encode_bgra_png(2, 2, &bgra).unwrap();
        assert!(encoded.starts_with(b"\x89PNG\r\n\x1a\n"));

        let decoder = png::Decoder::new(std::io::Cursor::new(&encoded));
        let mut reader = decoder.read_info().unwrap();
        let mut out = vec![0; reader.output_buffer_size()];
        let info = reader.next_frame(&mut out).unwrap();
        assert_eq!((info.width, info.height), (2, 2));
        assert_eq!(
            &out[..info.buffer_size()],
            &[
                0x00, 0x00, 0xff, 0xff,
                0x00, 0xff, 0x00, 0xff,
                0xff, 0x00, 0x00, 0xff,
                0xff, 0xff, 0xff, 0xff,
            ]
        );
    }

    #[test]
    fn encode_bgra_png_rejects_zero_oversized_and_mismatched_buffers() {
        assert!(encode_bgra_png(0, 10, &[]).is_err());
        assert!(encode_bgra_png(4097, 1, &[]).is_err());
        assert!(encode_bgra_png(1, 4097, &[]).is_err());
        assert!(encode_bgra_png(4096, 2161, &[]).is_err());
        assert!(encode_bgra_png(4096, 4096, &[]).is_err());
        assert!(encode_bgra_png(20000, 10, &[]).is_err());
        assert!(encode_bgra_png(2, 2, &[0u8; 12]).is_err());
    }

    #[test]
    fn validate_frame_dimensions_and_capture_enforce_4k_and_pixel_caps() {
        assert!(validate_frame_dimensions(4096, 2160).is_ok());
        assert!(validate_frame_dimensions(4097, 1).is_err());
        assert!(validate_frame_dimensions(4096, 2161).is_err());

        for (w, h) in [(4097u64, 1u64), (1, 4097), (4096, 2161), (4096, 4096)] {
            let file = fs::File::open("/dev/null").unwrap();
            let frame = Frame {
                header: Header {
                    version: 1,
                    session: 1,
                    generation: 1,
                    sequence: 1,
                    width: w,
                    height: h,
                    stride: w * 4,
                    size: w * h * 4,
                },
                fd: file.into(),
                peer: 1,
            };
            assert!(capture_frame_to_png(&frame).is_err(), "{w}x{h} must be rejected");
        }
    }

    #[test]
    fn capture_frame_to_png_reads_memfd_or_shm_with_padding_stride() {
        use std::io::Write;
        // Create a temporary regular file via tempfile/path in /tmp for mmap portability in test.
        let dir = std::env::temp_dir().join(format!("ss-png-test-{}", std::process::id()));
        fs::create_dir_all(&dir).unwrap();
        let backing = dir.join("frame.bin");
        // 2x2 image with stride 16 (8 bytes pixels + 8 bytes padding per row).
        let mut data = vec![0u8; 32];
        // Row 0: red, green
        data[0..8].copy_from_slice(&[0x00, 0x00, 0xff, 0x00, 0x00, 0xff, 0x00, 0x00]);
        // Row 1: blue, white
        data[16..24].copy_from_slice(&[0xff, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0x00]);
        {
            let mut f = fs::File::create(&backing).unwrap();
            f.write_all(&data).unwrap();
        }
        let file = fs::File::open(&backing).unwrap();
        let frame = Frame {
            header: Header {
                version: 1,
                session: 1,
                generation: 1,
                sequence: 1,
                width: 2,
                height: 2,
                stride: 16,
                size: 32,
            },
            fd: file.into(),
            peer: 1,
        };
        let encoded = capture_frame_to_png(&frame).unwrap();
        assert!(encoded.starts_with(b"\x89PNG\r\n\x1a\n"));

        write_screenshot_atomic(&dir, &encoded).unwrap();
        assert_eq!(fs::read(dir.join("screenshot.png")).unwrap(), encoded);
        let _ = fs::remove_dir_all(&dir);
    }
}
