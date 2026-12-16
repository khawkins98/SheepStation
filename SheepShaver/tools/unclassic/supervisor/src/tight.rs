//! RFB Tight (7) + JPEG + CopyRect decoder outputting canonical Mac BE ARGB32 (`[0xFF, R, G, B]`).

use flate2::{Decompress, FlushDecompress, Status};

pub const RFB_ENC_TIGHT: i32 = 7;
pub const RFB_ENC_COMPRESS_LEVEL_BASE: i32 = -256;
pub const RFB_ENC_JPEG_QUALITY_BASE: i32 = -32;

const TIGHT_EXPLICIT_FILTER: u8 = 0x40;
const TIGHT_SUB_FILL: u8 = 0x80;
const TIGHT_SUB_JPEG: u8 = 0x90;
const TIGHT_SUB_MASK: u8 = 0xF0;

const TIGHT_FILTER_COPY: u8 = 0;
const TIGHT_FILTER_PALETTE: u8 = 1;
const TIGHT_FILTER_GRADIENT: u8 = 2;

const TIGHT_MIN_TO_COMPRESS: usize = 12;
const MAX_TIGHT_DATA_BYTES: usize = 16 * 1024 * 1024;
const TPIXEL_LEN: usize = 3; // For LE XRGB8888 (bpp=32, depth=24, be=0, shift=16/8/0): [B, G, R].

#[derive(Default)]
pub struct TightStats {
    pub fill_rects: u64,
    pub jpeg_rects: u64,
    pub copy_rects: u64,
    pub palette_rects: u64,
    pub gradient_rects: u64,
}

pub struct TightDecoder {
    streams: [Decompress; 4],
    zbuf: Vec<u8>,
    out_be32: Vec<u8>,
    jpeg_scratch: JpegScratch,
    pub stats: TightStats,
}

impl TightDecoder {
    pub fn new() -> Self {
        Self {
            streams: [
                Decompress::new(true),
                Decompress::new(true),
                Decompress::new(true),
                Decompress::new(true),
            ],
            zbuf: Vec::new(),
            out_be32: Vec::new(),
            jpeg_scratch: JpegScratch::new(),
            stats: TightStats::default(),
        }
    }

    /// Parse Tight compact length (1..=3 bytes). Returns `Ok(None)` when truncated.
    fn parse_compact_len(buf: &[u8]) -> Result<Option<(usize, usize)>, String> {
        if buf.is_empty() {
            return Ok(None);
        }
        let b0 = buf[0] as usize;
        let mut len = b0 & 0x7F;
        let mut used = 1usize;
        if (b0 & 0x80) != 0 {
            if buf.len() < 2 {
                return Ok(None);
            }
            let b1 = buf[1] as usize;
            len |= (b1 & 0x7F) << 7;
            used = 2;
            if (b1 & 0x80) != 0 {
                if buf.len() < 3 {
                    return Ok(None);
                }
                let b2 = buf[2] as usize;
                len |= b2 << 14;
                used = 3;
            }
        }
        if len > MAX_TIGHT_DATA_BYTES {
            return Err(format!("Tight payload length {len} exceeds limit"));
        }
        Ok(Some((len, used)))
    }

    fn uncomp_byte_len(filter: u8, ncolors: usize, w: u16, h: u16) -> usize {
        let w = w as usize;
        let h = h as usize;
        match filter {
            TIGHT_FILTER_COPY | TIGHT_FILTER_GRADIENT => w * h * TPIXEL_LEN,
            TIGHT_FILTER_PALETTE => {
                if ncolors <= 2 {
                    w.div_ceil(8) * h
                } else {
                    w * h
                }
            }
            _ => 0,
        }
    }

    /// Read-only completeness check over `buf` starting right after the 12-byte rect header.
    /// Returns `Ok(None)` when more bytes are needed, or `Ok(Some(total_rect_payload_len))`.
    pub fn probe_rect_len(buf: &[u8], w: u16, h: u16) -> Result<Option<usize>, String> {
        if buf.is_empty() {
            return Ok(None);
        }
        let comp_ctl = buf[0];
        let sub = comp_ctl & TIGHT_SUB_MASK;
        if sub == TIGHT_SUB_FILL {
            if buf.len() < 1 + TPIXEL_LEN {
                return Ok(None);
            }
            return Ok(Some(1 + TPIXEL_LEN));
        }
        if sub == TIGHT_SUB_JPEG {
            let Some((jlen, used)) = Self::parse_compact_len(&buf[1..])? else {
                return Ok(None);
            };
            let total = 1 + used + jlen;
            return Ok((buf.len() >= total).then_some(total));
        }
        if (comp_ctl & 0x80) != 0 {
            return Err(format!("unsupported Tight subencoding {comp_ctl:#x}"));
        }

        let mut off = 1usize;
        let mut filter = TIGHT_FILTER_COPY;
        let mut ncolors = 0usize;
        if (comp_ctl & TIGHT_EXPLICIT_FILTER) != 0 {
            if buf.len() < off + 1 {
                return Ok(None);
            }
            filter = buf[off];
            off += 1;
            if filter == TIGHT_FILTER_PALETTE {
                if buf.len() < off + 1 {
                    return Ok(None);
                }
                ncolors = buf[off] as usize + 1;
                off += 1;
                let pal_bytes = ncolors * TPIXEL_LEN;
                if buf.len() < off + pal_bytes {
                    return Ok(None);
                }
                off += pal_bytes;
            } else if filter != TIGHT_FILTER_COPY && filter != TIGHT_FILTER_GRADIENT {
                return Err(format!("unsupported Tight filter {filter}"));
            }
        }

        let uncomp = Self::uncomp_byte_len(filter, ncolors, w, h);
        if uncomp < TIGHT_MIN_TO_COMPRESS {
            let total = off + uncomp;
            return Ok((buf.len() >= total).then_some(total));
        }
        let Some((zlen, used)) = Self::parse_compact_len(&buf[off..])? else {
            return Ok(None);
        };
        let total = off + used + zlen;
        Ok((buf.len() >= total).then_some(total))
    }

    fn inflate_exact(&mut self, stream_id: usize, src: &[u8], expected: usize) -> Result<(), String> {
        self.zbuf.clear();
        if self.zbuf.capacity() < expected {
            self.zbuf.reserve(expected - self.zbuf.capacity());
        }
        let dec = &mut self.streams[stream_id];
        let mut in_off = 0usize;
        while self.zbuf.len() < expected {
            let before_in = dec.total_in();
            let before_out = dec.total_out();
            let status = dec
                .decompress_vec(&src[in_off..], &mut self.zbuf, FlushDecompress::Sync)
                .map_err(|e| format!("Tight zlib inflate error: {e}"))?;
            let read = (dec.total_in() - before_in) as usize;
            let wrote = (dec.total_out() - before_out) as usize;
            in_off += read;
            if self.zbuf.len() > expected {
                return Err("Tight zlib stream exceeded expected uncompressed size".into());
            }
            if status == Status::StreamEnd {
                break;
            }
            if in_off >= src.len() && wrote == 0 {
                break;
            }
        }
        if self.zbuf.len() != expected {
            return Err(format!(
                "Tight zlib output size mismatch: got {}, expected {}",
                self.zbuf.len(),
                expected
            ));
        }
        Ok(())
    }

    /// Decode a complete Tight rect payload (`buf` already sized via `probe_rect_len`)
    /// into canonical Mac BE ARGB32 (`[0xFF, R, G, B]`).
    pub fn decode_rect(&mut self, buf: &[u8], w: u16, h: u16) -> Result<&[u8], String> {
        if buf.is_empty() {
            return Err("empty Tight rect".into());
        }
        let comp_ctl = buf[0];
        for i in 0..4 {
            if (comp_ctl & (1 << i)) != 0 {
                self.streams[i] = Decompress::new(true);
            }
        }

        let px_cnt = w as usize * h as usize;
        let out_bytes = px_cnt * 4;
        if px_cnt == 0 {
            self.out_be32.clear();
            return Ok(&self.out_be32);
        }

        let sub = comp_ctl & TIGHT_SUB_MASK;
        if sub == TIGHT_SUB_FILL {
            if buf.len() < 1 + TPIXEL_LEN {
                return Err("truncated Tight Fill rect".into());
            }
            self.out_be32.resize(out_bytes, 0);
            // TPIXEL for LE XRGB8888 (shift=16/8/0, be=0) is [B, G, R] -> Mac BE [0xFF, R, G, B].
            let px = [0xFFu8, buf[3], buf[2], buf[1]];
            for d in self.out_be32.chunks_exact_mut(4) {
                d.copy_from_slice(&px);
            }
            self.stats.fill_rects += 1;
            return Ok(&self.out_be32);
        }

        if sub == TIGHT_SUB_JPEG {
            let (jlen, used) = Self::parse_compact_len(&buf[1..])?
                .ok_or_else(|| "truncated Tight JPEG length".to_string())?;
            let start = 1 + used;
            if buf.len() < start + jlen {
                return Err("truncated Tight JPEG payload".into());
            }
            let decoded = self.jpeg_scratch.decode(&buf[start..start + jlen], w, h)?;
            self.stats.jpeg_rects += 1;
            return Ok(decoded);
        }

        if (comp_ctl & 0x80) != 0 {
            return Err(format!("unsupported Tight subencoding {comp_ctl:#x}"));
        }

        self.out_be32.resize(out_bytes, 0);

        let stream_id = ((comp_ctl >> 4) & 0x03) as usize;
        let mut off = 1usize;
        let mut filter = TIGHT_FILTER_COPY;
        let mut ncolors = 0usize;
        let mut pal_off = 0usize;
        if (comp_ctl & TIGHT_EXPLICIT_FILTER) != 0 {
            filter = *buf.get(off).ok_or("truncated Tight filter")?;
            off += 1;
            if filter == TIGHT_FILTER_PALETTE {
                ncolors = *buf.get(off).ok_or("truncated Tight palette count")? as usize + 1;
                off += 1;
                pal_off = off;
                let pal_bytes = ncolors * TPIXEL_LEN;
                if buf.len() < off + pal_bytes {
                    return Err("truncated Tight palette".into());
                }
                off += pal_bytes;
            } else if filter != TIGHT_FILTER_COPY && filter != TIGHT_FILTER_GRADIENT {
                return Err(format!("unsupported Tight filter {filter}"));
            }
        }

        let uncomp = Self::uncomp_byte_len(filter, ncolors, w, h);
        let raw_slice: &[u8] = if uncomp < TIGHT_MIN_TO_COMPRESS {
            if buf.len() < off + uncomp {
                return Err("truncated uncompressed Tight rect".into());
            }
            &buf[off..off + uncomp]
        } else {
            let (zlen, used) = Self::parse_compact_len(&buf[off..])?
                .ok_or_else(|| "truncated Tight zlib length".to_string())?;
            let zstart = off + used;
            if buf.len() < zstart + zlen {
                return Err("truncated Tight zlib payload".into());
            }
            self.inflate_exact(stream_id, &buf[zstart..zstart + zlen], uncomp)?;
            self.zbuf.as_slice()
        };

        match filter {
            TIGHT_FILTER_COPY => {
                for (s, d) in raw_slice.chunks_exact(TPIXEL_LEN).zip(self.out_be32.chunks_exact_mut(4)) {
                    d[0] = 0xFF;
                    d[1] = s[2];
                    d[2] = s[1];
                    d[3] = s[0];
                }
                self.stats.copy_rects += 1;
            }
            TIGHT_FILTER_PALETTE => {
                let mut pal = [[0u8; 4]; 256];
                for i in 0..ncolors {
                    let s = &buf[pal_off + i * TPIXEL_LEN..pal_off + (i + 1) * TPIXEL_LEN];
                    pal[i] = [0xFF, s[2], s[1], s[0]];
                }
                let ww = w as usize;
                let hh = h as usize;
                if ncolors <= 2 {
                    let row_bytes = ww.div_ceil(8);
                    for y in 0..hh {
                        let rsrc = &raw_slice[y * row_bytes..(y + 1) * row_bytes];
                        let rdst = &mut self.out_be32[y * ww * 4..(y + 1) * ww * 4];
                        for x in 0..ww {
                            let bit = (rsrc[x >> 3] >> (7 - (x & 7))) & 1;
                            let idx = bit as usize;
                            if idx >= ncolors {
                                return Err("Tight 1bpp palette index out of range".into());
                            }
                            rdst[x * 4..(x + 1) * 4].copy_from_slice(&pal[idx]);
                        }
                    }
                } else {
                    for (idx_b, d) in raw_slice.iter().zip(self.out_be32.chunks_exact_mut(4)) {
                        let idx = *idx_b as usize;
                        if idx >= ncolors {
                            return Err("Tight 8bpp palette index out of range".into());
                        }
                        d.copy_from_slice(&pal[idx]);
                    }
                }
                self.stats.palette_rects += 1;
            }
            TIGHT_FILTER_GRADIENT => {
                let ww = w as usize;
                let hh = h as usize;
                let row_stride = ww * TPIXEL_LEN;
                let mut prev_row = vec![0u8; row_stride];
                let mut cur_row = vec![0u8; row_stride];
                for y in 0..hh {
                    let srow = &raw_slice[y * row_stride..(y + 1) * row_stride];
                    let drow = &mut self.out_be32[y * ww * 4..(y + 1) * ww * 4];
                    for x in 0..ww {
                        let o = x * TPIXEL_LEN;
                        for c in 0..TPIXEL_LEN {
                            let left = if x > 0 { cur_row[o - TPIXEL_LEN + c] as i32 } else { 0 };
                            let above = prev_row[o + c] as i32;
                            let upper_left = if x > 0 { prev_row[o - TPIXEL_LEN + c] as i32 } else { 0 };
                            let est = (left + above - upper_left).clamp(0, 255);
                            cur_row[o + c] = ((est + srow[o + c] as i32) & 0xFF) as u8;
                        }
                        let doff = x * 4;
                        drow[doff] = 0xFF;
                        drow[doff + 1] = cur_row[o + 2];
                        drow[doff + 2] = cur_row[o + 1];
                        drow[doff + 3] = cur_row[o];
                    }
                    std::mem::swap(&mut prev_row, &mut cur_row);
                }
                self.stats.gradient_rects += 1;
            }
            _ => unreachable!(),
        }

        Ok(&self.out_be32)
    }
}

#[cfg(target_os = "macos")]
mod mac_jpeg {
    use std::ffi::c_void;

    type CFTypeRef = *const c_void;
    type CFDataRef = *const c_void;
    type CGImageSourceRef = *const c_void;
    type CGImageRef = *const c_void;
    type CGColorSpaceRef = *const c_void;
    type CGContextRef = *const c_void;

    #[repr(C)]
    #[derive(Clone, Copy)]
    struct CGPoint {
        x: f64,
        y: f64,
    }

    #[repr(C)]
    #[derive(Clone, Copy)]
    struct CGSize {
        width: f64,
        height: f64,
    }

    #[repr(C)]
    #[derive(Clone, Copy)]
    struct CGRect {
        origin: CGPoint,
        size: CGSize,
    }

    // kCGImageAlphaPremultipliedFirst (2) | kCGBitmapByteOrder32Big (4 << 12) -> [0xFF, R, G, B]
    const BITMAP_INFO_BE_ARGB32: u32 = (4 << 12) | 2;
    const CG_BLEND_MODE_COPY: i32 = 17; // kCGBlendModeCopy from CoreGraphics/CGContext.h

    #[link(name = "CoreFoundation", kind = "framework")]
    extern "C" {
        static kCFAllocatorNull: CFTypeRef;
        static kCFBooleanFalse: CFTypeRef;
        static kCFTypeDictionaryKeyCallBacks: u8;
        static kCFTypeDictionaryValueCallBacks: u8;
        fn CFDataCreateWithBytesNoCopy(
            allocator: *const c_void,
            bytes: *const u8,
            length: isize,
            bytes_deallocator: CFTypeRef,
        ) -> CFDataRef;
        fn CFDictionaryCreate(
            allocator: *const c_void,
            keys: *const CFTypeRef,
            values: *const CFTypeRef,
            num_values: isize,
            key_callbacks: *const c_void,
            value_callbacks: *const c_void,
        ) -> CFTypeRef;
        fn CFRelease(cf: CFTypeRef);
    }

    #[link(name = "ImageIO", kind = "framework")]
    extern "C" {
        static kCGImageSourceShouldCache: CFTypeRef;
        fn CGImageSourceCreateWithData(data: CFDataRef, options: *const c_void) -> CGImageSourceRef;
        fn CGImageSourceCreateImageAtIndex(
            isrc: CGImageSourceRef,
            index: usize,
            options: *const c_void,
        ) -> CGImageRef;
    }

    #[link(name = "CoreGraphics", kind = "framework")]
    extern "C" {
        fn CGColorSpaceCreateDeviceRGB() -> CGColorSpaceRef;
        fn CGColorSpaceRelease(space: CGColorSpaceRef);
        fn CGImageGetWidth(image: CGImageRef) -> usize;
        fn CGImageGetHeight(image: CGImageRef) -> usize;
        fn CGImageRelease(image: CGImageRef);
        fn CGBitmapContextCreate(
            data: *mut c_void,
            width: usize,
            height: usize,
            bits_per_component: usize,
            bytes_per_row: usize,
            space: CGColorSpaceRef,
            bitmap_info: u32,
        ) -> CGContextRef;
        fn CGContextSetBlendMode(ctx: CGContextRef, mode: i32);
        fn CGContextDrawImage(ctx: CGContextRef, rect: CGRect, image: CGImageRef);
        fn CGContextRelease(ctx: CGContextRef);
    }

    struct CfGuard(CFTypeRef);
    impl Drop for CfGuard {
        fn drop(&mut self) {
            if !self.0.is_null() {
                unsafe { CFRelease(self.0) };
            }
        }
    }

    struct ImgGuard(CGImageRef);
    impl Drop for ImgGuard {
        fn drop(&mut self) {
            if !self.0.is_null() {
                unsafe { CGImageRelease(self.0) };
            }
        }
    }

    /// Reuses a single `CGBitmapContext`, device color space, and backing buffer across Tight
    /// JPEG tiles to eliminate per-tile CoreGraphics allocations and ImageIO cache retention.
    pub struct MacJpegScratch {
        cs: CGColorSpaceRef,
        no_cache_opts: CFTypeRef,
        ctx: CGContextRef,
        ctx_w: usize,
        ctx_h: usize,
        buf: Vec<u8>,
    }

    impl MacJpegScratch {
        pub fn new() -> Self {
            Self {
                cs: std::ptr::null(),
                no_cache_opts: std::ptr::null(),
                ctx: std::ptr::null(),
                ctx_w: 0,
                ctx_h: 0,
                buf: Vec::new(),
            }
        }

        fn ensure_globals(&mut self) -> Result<(), String> {
            unsafe {
                if self.cs.is_null() {
                    self.cs = CGColorSpaceCreateDeviceRGB();
                    if self.cs.is_null() {
                        return Err("CGColorSpaceCreateDeviceRGB failed".into());
                    }
                }
                if self.no_cache_opts.is_null() {
                    let keys = [kCGImageSourceShouldCache];
                    let vals = [kCFBooleanFalse];
                    self.no_cache_opts = CFDictionaryCreate(
                        std::ptr::null(),
                        keys.as_ptr(),
                        vals.as_ptr(),
                        1,
                        &kCFTypeDictionaryKeyCallBacks as *const u8 as *const c_void,
                        &kCFTypeDictionaryValueCallBacks as *const u8 as *const c_void,
                    );
                }
            }
            Ok(())
        }

        fn ensure_ctx(&mut self, ww: usize, hh: usize) -> Result<CGContextRef, String> {
            self.ensure_globals()?;
            let need_bytes = ww * hh * 4;
            if self.ctx.is_null() || self.ctx_w != ww || self.ctx_h != hh {
                // Always release the CGBitmapContext before resizing `self.buf` so its raw
                // backing pointer never dangles across reallocation.
                if !self.ctx.is_null() {
                    unsafe { CGContextRelease(self.ctx) };
                    self.ctx = std::ptr::null();
                    self.ctx_w = 0;
                    self.ctx_h = 0;
                }
                self.buf.resize(need_bytes, 0);
                let ctx = unsafe {
                    CGBitmapContextCreate(
                        self.buf.as_mut_ptr() as *mut c_void,
                        ww,
                        hh,
                        8,
                        ww * 4,
                        self.cs,
                        BITMAP_INFO_BE_ARGB32,
                    )
                };
                if ctx.is_null() {
                    return Err("CGBitmapContextCreate failed for Tight JPEG".into());
                }
                unsafe { CGContextSetBlendMode(ctx, CG_BLEND_MODE_COPY) };
                self.ctx = ctx;
                self.ctx_w = ww;
                self.ctx_h = hh;
            }
            Ok(self.ctx)
        }

        pub fn decode(&mut self, jpeg: &[u8], w: u16, h: u16) -> Result<&[u8], String> {
            let ww = w as usize;
            let hh = h as usize;
            if ww == 0 || hh == 0 {
                self.buf.clear();
                return Ok(&self.buf);
            }
            let ctx = self.ensure_ctx(ww, hh)?;
            unsafe {
                // `data` borrows `jpeg` via kCFAllocatorNull and is released by `CfGuard`
                // before `decode` returns.
                let data = CfGuard(CFDataCreateWithBytesNoCopy(
                    std::ptr::null(),
                    jpeg.as_ptr(),
                    jpeg.len() as isize,
                    kCFAllocatorNull,
                ));
                if data.0.is_null() {
                    return Err("CFDataCreateWithBytesNoCopy failed for Tight JPEG".into());
                }
                let src = CfGuard(CGImageSourceCreateWithData(data.0, self.no_cache_opts));
                if src.0.is_null() {
                    return Err("CGImageSourceCreateWithData failed for Tight JPEG".into());
                }
                let img = ImgGuard(CGImageSourceCreateImageAtIndex(src.0, 0, self.no_cache_opts));
                if img.0.is_null() {
                    return Err("CGImageSourceCreateImageAtIndex failed for Tight JPEG".into());
                }
                let iw = CGImageGetWidth(img.0);
                let ih = CGImageGetHeight(img.0);
                if iw != ww || ih != hh {
                    return Err(format!(
                        "Tight JPEG geometry {iw}x{ih} does not match rect {ww}x{hh}"
                    ));
                }
                CGContextDrawImage(
                    ctx,
                    CGRect {
                        origin: CGPoint { x: 0.0, y: 0.0 },
                        size: CGSize {
                            width: ww as f64,
                            height: hh as f64,
                        },
                    },
                    img.0,
                );
            }
            Ok(&self.buf[..ww * hh * 4])
        }
    }

    impl Drop for MacJpegScratch {
        fn drop(&mut self) {
            unsafe {
                // Release `ctx` before `self.buf` is dropped by the compiler.
                if !self.ctx.is_null() {
                    CGContextRelease(self.ctx);
                    self.ctx = std::ptr::null();
                }
                if !self.no_cache_opts.is_null() {
                    CFRelease(self.no_cache_opts);
                    self.no_cache_opts = std::ptr::null();
                }
                if !self.cs.is_null() {
                    CGColorSpaceRelease(self.cs);
                    self.cs = std::ptr::null();
                }
            }
        }
    }
}

#[cfg(target_os = "macos")]
type JpegScratch = mac_jpeg::MacJpegScratch;

#[cfg(not(target_os = "macos"))]
struct JpegScratch;

#[cfg(not(target_os = "macos"))]
impl JpegScratch {
    fn new() -> Self {
        Self
    }

    fn decode(&mut self, _jpeg: &[u8], _w: u16, _h: u16) -> Result<&[u8], String> {
        Err("Tight JPEG decoding unavailable on this platform".into())
    }
}

#[allow(dead_code)]
pub fn decode_jpeg_to_mac_be_argb32(
    jpeg: &[u8],
    w: u16,
    h: u16,
    out_be32: &mut [u8],
) -> Result<(), String> {
    let ww = w as usize;
    let hh = h as usize;
    if out_be32.len() != ww * hh * 4 {
        return Err("invalid Tight JPEG destination buffer length".into());
    }
    let mut scratch = JpegScratch::new();
    let decoded = scratch.decode(jpeg, w, h)?;
    out_be32.copy_from_slice(decoded);
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use flate2::{Compress, Compression, FlushCompress};

    fn encode_compact_len(mut len: usize) -> Vec<u8> {
        let mut out = Vec::new();
        out.push((len & 0x7F) as u8 | if len > 0x7F { 0x80 } else { 0 });
        if len > 0x7F {
            len >>= 7;
            out.push((len & 0x7F) as u8 | if len > 0x7F { 0x80 } else { 0 });
            if len > 0x7F {
                len >>= 7;
                out.push(len as u8);
            }
        }
        out
    }

    fn zlib_sync_chunk(comp: &mut Compress, raw: &[u8]) -> Vec<u8> {
        let mut out = vec![0u8; raw.len() + 64];
        let mut in_off = 0usize;
        let mut out_off = 0usize;
        while in_off < raw.len() {
            let bi = comp.total_in();
            let bo = comp.total_out();
            comp.compress(&raw[in_off..], &mut out[out_off..], FlushCompress::Sync)
                .unwrap();
            in_off += (comp.total_in() - bi) as usize;
            out_off += (comp.total_out() - bo) as usize;
            if out_off == out.len() {
                out.resize(out.len() * 2, 0);
            }
        }
        // Drain any remaining pending Sync output.
        loop {
            let bo = comp.total_out();
            let st = comp
                .compress(&[], &mut out[out_off..], FlushCompress::Sync)
                .unwrap();
            let wrote = (comp.total_out() - bo) as usize;
            out_off += wrote;
            if wrote == 0 || st == Status::Ok && out_off < out.len() {
                break;
            }
            if out_off == out.len() {
                out.resize(out.len() * 2, 0);
            }
        }
        out.truncate(out_off);
        out
    }

    #[test]
    fn compact_len_round_trips_1_2_3_bytes() {
        for len in [0usize, 1, 127, 128, 16383, 16384, 4_194_303] {
            let enc = encode_compact_len(len);
            let got = TightDecoder::parse_compact_len(&enc).unwrap().unwrap();
            assert_eq!(got, (len, enc.len()));
            for cut in 0..enc.len() {
                assert_eq!(TightDecoder::parse_compact_len(&enc[..cut]).unwrap(), None);
            }
        }
    }

    #[test]
    fn fill_copy_palette_gradient_and_persistent_zlib_decode() {
        let mut dec = TightDecoder::new();

        // 1. Fill rect (2x2): LE TPIXEL [B=10, G=20, R=30] -> Mac BE [0xFF, 30, 20, 10]
        let fill = [TIGHT_SUB_FILL, 10, 20, 30];
        assert_eq!(TightDecoder::probe_rect_len(&fill[..3], 2, 2).unwrap(), None);
        assert_eq!(TightDecoder::probe_rect_len(&fill, 2, 2).unwrap(), Some(4));
        let out = dec.decode_rect(&fill, 2, 2).unwrap();
        assert_eq!(out, [0xFF, 30, 20, 10].repeat(4));

        // 2. Small raw CopyFilter (< 12 bytes): 3x1
        let copy_raw = [0x00, 1, 2, 3, 4, 5, 6, 7, 8, 9];
        assert_eq!(TightDecoder::probe_rect_len(&copy_raw, 3, 1).unwrap(), Some(10));
        let out = dec.decode_rect(&copy_raw, 3, 1).unwrap();
        assert_eq!(
            out,
            [0xFF, 3, 2, 1, 0xFF, 6, 5, 4, 0xFF, 9, 8, 7]
        );

        // 3. Compressed CopyFilter across two rects sharing stream 1, then resetting stream 1.
        let mut comp = Compress::new(Compression::fast(), true);
        let raw_a = [11u8, 22, 33].repeat(8); // 8 pixels = 24 bytes
        let za = zlib_sync_chunk(&mut comp, &raw_a);
        let mut pkt_a = vec![0x10]; // Basic, stream 1, no explicit filter
        pkt_a.extend_from_slice(&encode_compact_len(za.len()));
        pkt_a.extend_from_slice(&za);
        assert_eq!(TightDecoder::probe_rect_len(&pkt_a, 4, 2).unwrap(), Some(pkt_a.len()));
        let out_a = dec.decode_rect(&pkt_a, 4, 2).unwrap();
        assert_eq!(out_a, [0xFF, 33, 22, 11].repeat(8));

        let raw_b = [44u8, 55, 66].repeat(8);
        let zb = zlib_sync_chunk(&mut comp, &raw_b);
        let mut pkt_b = vec![0x10]; // continues stream 1
        pkt_b.extend_from_slice(&encode_compact_len(zb.len()));
        pkt_b.extend_from_slice(&zb);
        let out_b = dec.decode_rect(&pkt_b, 4, 2).unwrap();
        assert_eq!(out_b, [0xFF, 66, 55, 44].repeat(8));

        // Reset stream 1 with bit 0x02 before sending from a fresh compressor.
        let mut comp2 = Compress::new(Compression::fast(), true);
        let zc = zlib_sync_chunk(&mut comp2, &raw_a);
        let mut pkt_c = vec![0x12];
        pkt_c.extend_from_slice(&encode_compact_len(zc.len()));
        pkt_c.extend_from_slice(&zc);
        let out_c = dec.decode_rect(&pkt_c, 4, 2).unwrap();
        assert_eq!(out_c, [0xFF, 33, 22, 11].repeat(8));

        // 4. Palette 1bpp odd-width row-padded: 9x2 (2 bytes/row -> 4 bytes < 12 raw).
        let pal_1bpp = [
            TIGHT_EXPLICIT_FILTER,
            TIGHT_FILTER_PALETTE,
            1, // 2 colors
            0, 0, 0,       // idx 0: black
            10, 20, 250,   // idx 1: B=10, G=20, R=250
            0b1000_0000, 0b1000_0000, // row 0: px0=1, px8=1
            0b0100_0000, 0b0000_0000, // row 1: px1=1
        ];
        assert_eq!(TightDecoder::probe_rect_len(&pal_1bpp, 9, 2).unwrap(), Some(pal_1bpp.len()));
        let out_p1 = dec.decode_rect(&pal_1bpp, 9, 2).unwrap();
        assert_eq!(&out_p1[0..4], &[0xFF, 250, 20, 10]);
        assert_eq!(&out_p1[4..8], &[0xFF, 0, 0, 0]);
        assert_eq!(&out_p1[8 * 4..9 * 4], &[0xFF, 250, 20, 10]);
        assert_eq!(&out_p1[10 * 4..11 * 4], &[0xFF, 250, 20, 10]);

        // 5. Gradient filter (2x2 = 12 bytes -> zlib compressed on stream 0).
        let mut gcomp = Compress::new(Compression::fast(), true);
        // Pixels desired in [B, G, R]:
        // (0,0)=[10,20,30] -> delta=[10,20,30]
        // (1,0)=[25,35,45] -> est=[10,20,30], delta=[15,15,15]
        // (0,1)=[12,24,36] -> est=[10,20,30], delta=[2,4,6]
        // (1,1)=[27,39,51] -> est=12+25-10=27, 24+35-20=39, 36+45-30=51 -> delta=[0,0,0]
        let graw = [10, 20, 30, 15, 15, 15, 2, 4, 6, 0, 0, 0];
        let zg = zlib_sync_chunk(&mut gcomp, &graw);
        let mut pkt_g = vec![TIGHT_EXPLICIT_FILTER | 0x01, TIGHT_FILTER_GRADIENT];
        pkt_g.extend_from_slice(&encode_compact_len(zg.len()));
        pkt_g.extend_from_slice(&zg);
        let out_g = dec.decode_rect(&pkt_g, 2, 2).unwrap();
        assert_eq!(
            out_g,
            [
                0xFF, 30, 20, 10,
                0xFF, 45, 35, 25,
                0xFF, 36, 24, 12,
                0xFF, 51, 39, 27,
            ]
        );
    }

    #[cfg(target_os = "macos")]
    #[test]
    fn jpeg_decode_preserves_upright_orientation_and_rgb_order() {
        use std::ffi::c_void;

        #[link(name = "CoreFoundation", kind = "framework")]
        extern "C" {
            fn CFDataCreateMutable(allocator: *const c_void, capacity: isize) -> *mut c_void;
            fn CFDataGetBytePtr(data: *const c_void) -> *const u8;
            fn CFDataGetLength(data: *const c_void) -> isize;
            fn CFStringCreateWithCString(
                alloc: *const c_void,
                c_str: *const i8,
                encoding: u32,
            ) -> *const c_void;
            fn CFRelease(cf: *const c_void);
        }
        #[link(name = "CoreGraphics", kind = "framework")]
        extern "C" {
            fn CGColorSpaceCreateDeviceRGB() -> *const c_void;
            fn CGColorSpaceRelease(space: *const c_void);
            fn CGBitmapContextCreate(
                data: *mut c_void,
                width: usize,
                height: usize,
                bpc: usize,
                bpr: usize,
                cs: *const c_void,
                info: u32,
            ) -> *const c_void;
            fn CGBitmapContextCreateImage(ctx: *const c_void) -> *const c_void;
            fn CGImageRelease(img: *const c_void);
            fn CGContextRelease(ctx: *const c_void);
        }
        #[link(name = "ImageIO", kind = "framework")]
        extern "C" {
            fn CGImageDestinationCreateWithData(
                data: *mut c_void,
                uti: *const c_void,
                count: usize,
                opts: *const c_void,
            ) -> *const c_void;
            fn CGImageDestinationAddImage(
                idst: *const c_void,
                image: *const c_void,
                props: *const c_void,
            );
            fn CGImageDestinationFinalize(idst: *const c_void) -> bool;
        }

        // Construct 16x16 Mac BE ARGB32 image: top 8 rows pure red (#FF0000), bottom 8 rows pure blue (#0000FF).
        let mut src = vec![0u8; 16 * 16 * 4];
        for y in 0..16usize {
            let px = if y < 8 {
                [0xFFu8, 0xFF, 0x00, 0x00]
            } else {
                [0xFFu8, 0x00, 0x00, 0xFF]
            };
            for x in 0..16usize {
                let o = (y * 16 + x) * 4;
                src[o..o + 4].copy_from_slice(&px);
            }
        }

        let jpeg_bytes = unsafe {
            let cs = CGColorSpaceCreateDeviceRGB();
            let ctx = CGBitmapContextCreate(
                src.as_mut_ptr() as *mut c_void,
                16,
                16,
                8,
                16 * 4,
                cs,
                (4 << 12) | 2,
            );
            let img = CGBitmapContextCreateImage(ctx);
            let mdata = CFDataCreateMutable(std::ptr::null(), 0);
            let uti = CFStringCreateWithCString(
                std::ptr::null(),
                c"public.jpeg".as_ptr(),
                0x0800_0100, // kCFStringEncodingUTF8
            );
            let dst = CGImageDestinationCreateWithData(mdata, uti, 1, std::ptr::null());
            CGImageDestinationAddImage(dst, img, std::ptr::null());
            assert!(CGImageDestinationFinalize(dst));
            let len = CFDataGetLength(mdata) as usize;
            let bytes = std::slice::from_raw_parts(CFDataGetBytePtr(mdata), len).to_vec();
            CFRelease(dst);
            CFRelease(uti);
            CFRelease(mdata);
            CGImageRelease(img);
            CGContextRelease(ctx);
            CGColorSpaceRelease(cs);
            bytes
        };

        let mut pkt = vec![TIGHT_SUB_JPEG];
        pkt.extend_from_slice(&encode_compact_len(jpeg_bytes.len()));
        pkt.extend_from_slice(&jpeg_bytes);

        let mut dec = TightDecoder::new();
        assert_eq!(TightDecoder::probe_rect_len(&pkt, 16, 16).unwrap(), Some(pkt.len()));
        let out = dec.decode_rect(&pkt, 16, 16).unwrap();
        assert_eq!(out.len(), 16 * 16 * 4);

        // Top row (row 1, col 4): must be opaque RED ([0xFF, >=230, <=25, <=25])
        let top = &out[(16 + 4) * 4..(16 + 5) * 4];
        assert_eq!(top[0], 0xFF);
        assert!(top[1] >= 230 && top[2] <= 25 && top[3] <= 25, "expected red top, got {top:?}");

        // Bottom row (row 14, col 4): must be opaque BLUE ([0xFF, <=25, <=25, >=230])
        let bot = &out[(14 * 16 + 4) * 4..(14 * 16 + 5) * 4];
        assert_eq!(bot[0], 0xFF);
        assert!(bot[1] <= 25 && bot[2] <= 25 && bot[3] >= 230, "expected blue bottom, got {bot:?}");

        // Decode a second same-size green JPEG (tests cached CGBitmapContext reuse)
        // and then a 24x24 magenta JPEG (tests safe context resize).
        let encode_solid_jpeg = |w: usize, h: usize, px: [u8; 4]| -> Vec<u8> {
            let mut buf = vec![0u8; w * h * 4];
            for d in buf.chunks_exact_mut(4) {
                d.copy_from_slice(&px);
            }
            unsafe {
                let cs = CGColorSpaceCreateDeviceRGB();
                let ctx = CGBitmapContextCreate(
                    buf.as_mut_ptr() as *mut c_void,
                    w,
                    h,
                    8,
                    w * 4,
                    cs,
                    (4 << 12) | 2,
                );
                let img = CGBitmapContextCreateImage(ctx);
                let mdata = CFDataCreateMutable(std::ptr::null(), 0);
                let uti = CFStringCreateWithCString(
                    std::ptr::null(),
                    c"public.jpeg".as_ptr(),
                    0x0800_0100,
                );
                let dst = CGImageDestinationCreateWithData(mdata, uti, 1, std::ptr::null());
                CGImageDestinationAddImage(dst, img, std::ptr::null());
                assert!(CGImageDestinationFinalize(dst));
                let len = CFDataGetLength(mdata) as usize;
                let bytes = std::slice::from_raw_parts(CFDataGetBytePtr(mdata), len).to_vec();
                CFRelease(dst);
                CFRelease(uti);
                CFRelease(mdata);
                CGImageRelease(img);
                CGContextRelease(ctx);
                CGColorSpaceRelease(cs);
                bytes
            }
        };
        let green_jpg = encode_solid_jpeg(16, 16, [0xFF, 0x00, 0xFF, 0x00]);
        let mut gpkt = vec![TIGHT_SUB_JPEG];
        gpkt.extend_from_slice(&encode_compact_len(green_jpg.len()));
        gpkt.extend_from_slice(&green_jpg);
        let gout = dec.decode_rect(&gpkt, 16, 16).unwrap();
        assert_eq!(gout[0], 0xFF);
        assert!(gout[1] <= 25 && gout[2] >= 230 && gout[3] <= 25, "expected green reuse, got {:?}", &gout[..4]);

        let mag_jpg = encode_solid_jpeg(24, 24, [0xFF, 0xFF, 0x00, 0xFF]);
        let mut mpkt = vec![TIGHT_SUB_JPEG];
        mpkt.extend_from_slice(&encode_compact_len(mag_jpg.len()));
        mpkt.extend_from_slice(&mag_jpg);
        let mout = dec.decode_rect(&mpkt, 24, 24).unwrap();
        assert_eq!(mout.len(), 24 * 24 * 4);
        assert_eq!(mout[0], 0xFF);
        assert!(mout[1] >= 230 && mout[2] <= 25 && mout[3] >= 230, "expected magenta resize, got {:?}", &mout[..4]);
    }
}
