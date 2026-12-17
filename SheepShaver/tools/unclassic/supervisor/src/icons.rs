//! Classic 8-bit system CLUT quantization into 1600-byte icon suites (ICN#/ics#/icl8/ics8).

use std::io::Cursor;

#[path = "catalog_art.rs"]
mod catalog_art;

pub const ICON_SUITE_BYTES: usize = 256 + 64 + 1024 + 256; // 1600 bytes

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ClassicIconSuite {
    pub icn_sharp: [u8; 256], // 32x32 1-bit icon + 1-bit mask (128 + 128)
    pub ics_sharp: [u8; 64],  // 16x16 1-bit icon + 1-bit mask (32 + 32)
    pub icl8: [u8; 1024],     // 32x32 8-bit CLUT indices
    pub ics8: [u8; 256],      // 16x16 8-bit CLUT indices
}

impl ClassicIconSuite {
    /// Fixed wire serialization matching FE67 UC3H_LIST / UC3H_INSTALL_REPLY:
    /// [icn#(256)][ics#(64)][icl8(1024)][ics8(256)] = 1600 bytes.
    pub fn to_wire(&self) -> Vec<u8> {
        let mut out = Vec::with_capacity(ICON_SUITE_BYTES);
        out.extend_from_slice(&self.icn_sharp);
        out.extend_from_slice(&self.ics_sharp);
        out.extend_from_slice(&self.icl8);
        out.extend_from_slice(&self.ics8);
        out
    }
}

/// Build the 256-entry Classic Mac 8-bit system CLUT matching `icons/resources.py`.
fn build_classic_clut() -> [[u8; 3]; 256] {
    let mut clut = [[0u8; 3]; 256];
    let cube = [255u8, 204, 153, 102, 51, 0];
    let mut idx = 0usize;
    for &r in &cube {
        for &g in &cube {
            for &b in &cube {
                if idx < 215 {
                    clut[idx] = [r, g, b];
                    idx += 1;
                }
            }
        }
    }
    let ramps = [238u8, 221, 187, 170, 136, 119, 85, 68, 34, 17];
    for &r in &ramps {
        clut[idx] = [r, 0, 0];
        idx += 1;
    }
    for &g in &ramps {
        clut[idx] = [0, g, 0];
        idx += 1;
    }
    for &b in &ramps {
        clut[idx] = [0, 0, b];
        idx += 1;
    }
    for &v in &ramps {
        clut[idx] = [v, v, v];
        idx += 1;
    }
    clut[255] = [0, 0, 0];
    clut
}

fn nearest_clut_index(clut: &[[u8; 3]; 256], r: u8, g: u8, b: u8) -> u8 {
    let mut best = 0u8;
    let mut best_dist = u32::MAX;
    for (idx, &[cr, cg, cb]) in clut.iter().enumerate() {
        let dr = r as i32 - cr as i32;
        let dg = g as i32 - cg as i32;
        let db = b as i32 - cb as i32;
        let dist = (dr * dr + dg * dg + db * db) as u32;
        if dist == 0 {
            return idx as u8;
        }
        if dist < best_dist {
            best_dist = dist;
            best = idx as u8;
        }
    }
    best
}

fn decode_png_rgba(png_bytes: &[u8]) -> Option<(usize, usize, Vec<u8>)> {
    let mut dec = png::Decoder::new(Cursor::new(png_bytes));
    dec.set_transformations(png::Transformations::EXPAND | png::Transformations::STRIP_16);
    let mut reader = dec.read_info().ok()?;
    let info = reader.info();
    let w = info.width as usize;
    let h = info.height as usize;
    if w == 0 || h == 0 || w > 512 || h > 512 {
        return None;
    }
    let mut buf = vec![0u8; reader.output_buffer_size()];
    let out_info = reader.next_frame(&mut buf).ok()?;
    let raw = &buf[..out_info.buffer_size()];
    let rgba = match out_info.color_type {
        png::ColorType::Rgba => raw.to_vec(),
        png::ColorType::Rgb => raw
            .chunks_exact(3)
            .flat_map(|p| [p[0], p[1], p[2], 255])
            .collect(),
        png::ColorType::GrayscaleAlpha => raw
            .chunks_exact(2)
            .flat_map(|p| [p[0], p[0], p[0], p[1]])
            .collect(),
        png::ColorType::Grayscale => raw.iter().flat_map(|&v| [v, v, v, 255]).collect(),
        png::ColorType::Indexed => return None,
    };
    Some((w, h, rgba))
}

fn resample_bilinear_rgba(src: &[u8], sw: usize, sh: usize, dw: usize, dh: usize) -> Vec<u8> {
    let mut dst = vec![0u8; dw * dh * 4];
    for dy in 0..dh {
        let sy_f = (dy as f32 + 0.5) * (sh as f32 / dh as f32) - 0.5;
        let y0 = sy_f.floor().clamp(0.0, (sh - 1) as f32) as usize;
        let y1 = (y0 + 1).min(sh - 1);
        let fy = (sy_f - y0 as f32).clamp(0.0, 1.0);
        for dx in 0..dw {
            let sx_f = (dx as f32 + 0.5) * (sw as f32 / dw as f32) - 0.5;
            let x0 = sx_f.floor().clamp(0.0, (sw - 1) as f32) as usize;
            let x1 = (x0 + 1).min(sw - 1);
            let fx = (sx_f - x0 as f32).clamp(0.0, 1.0);

            let idx = |x: usize, y: usize| -> [f32; 4] {
                let off = (y * sw + x) * 4;
                [
                    src[off] as f32,
                    src[off + 1] as f32,
                    src[off + 2] as f32,
                    src[off + 3] as f32,
                ]
            };
            let p00 = idx(x0, y0);
            let p10 = idx(x1, y0);
            let p01 = idx(x0, y1);
            let p11 = idx(x1, y1);
            let out_off = (dy * dw + dx) * 4;
            for c in 0..4 {
                let top = p00[c] * (1.0 - fx) + p10[c] * fx;
                let bot = p01[c] * (1.0 - fx) + p11[c] * fx;
                dst[out_off + c] = (top * (1.0 - fy) + bot * fy).round().clamp(0.0, 255.0) as u8;
            }
        }
    }
    dst
}

fn quantize_rgba_n(clut: &[[u8; 3]; 256], rgba: &[u8], n: usize) -> (Vec<u8>, Vec<u8>) {
    let plane_bytes = (n * n) / 8;
    let mut mono = vec![0u8; plane_bytes * 2];
    let mut clut8 = vec![0u8; n * n];
    for y in 0..n {
        for x in 0..n {
            let off = (y * n + x) * 4;
            let a = rgba[off + 3];
            let (r, g, b) = if a >= 128 {
                (rgba[off], rgba[off + 1], rgba[off + 2])
            } else {
                (255, 255, 255)
            };
            let luma = (299u32 * r as u32 + 587u32 * g as u32 + 114u32 * b as u32) / 1000;
            let bit_idx = y * n + x;
            let byte_pos = bit_idx / 8;
            let bit_mask = 0x80u8 >> (bit_idx % 8);
            if luma < 160 {
                mono[byte_pos] |= bit_mask;
            }
            if a >= 128 {
                mono[plane_bytes + byte_pos] |= bit_mask;
            }
            clut8[bit_idx] = nearest_clut_index(clut, r, g, b);
        }
    }
    (mono, clut8)
}

pub fn quantize_png_to_classic_suite(png_bytes: &[u8]) -> Option<ClassicIconSuite> {
    let (w, h, rgba) = decode_png_rgba(png_bytes)?;
    let rgba32 = if (w, h) == (32, 32) {
        rgba.clone()
    } else {
        resample_bilinear_rgba(&rgba, w, h, 32, 32)
    };
    let rgba16 = if (w, h) == (16, 16) {
        rgba
    } else {
        resample_bilinear_rgba(&rgba32, 32, 32, 16, 16)
    };

    from_sizes(&rgba32, &rgba16)
}

fn from_sizes(rgba32: &[u8], rgba16: &[u8]) -> Option<ClassicIconSuite> {
    let clut = build_classic_clut();
    let (m32, c32) = quantize_rgba_n(&clut, rgba32, 32);
    let (m16, c16) = quantize_rgba_n(&clut, rgba16, 16);
    if m32[128..].iter().all(|&b| b == 0) || m16[32..].iter().all(|&b| b == 0) {
        return None;
    }

    let mut suite = ClassicIconSuite {
        icn_sharp: [0u8; 256],
        ics_sharp: [0u8; 64],
        icl8: [0u8; 1024],
        ics8: [0u8; 256],
    };
    suite.icn_sharp.copy_from_slice(&m32);
    suite.ics_sharp.copy_from_slice(&m16);
    suite.icl8.copy_from_slice(&c32);
    suite.ics8.copy_from_slice(&c16);
    Some(suite)
}

pub fn catalog_suite(id: &str) -> Option<ClassicIconSuite> {
    let glyph = catalog_art::glyph(id)?;
    from_sizes(
        &catalog_art::pixels(glyph, true),
        &catalog_art::pixels(glyph, false),
    )
}

/// Deterministic rasterized Classic icon suite for SVG-only / iconless Flatpaks
/// (draws a clean rounded-tile emblem tinted from a hash of `app_id`).
pub fn fallback_classic_suite(app_id: &str) -> ClassicIconSuite {
    if let Some(suite) = catalog_suite(app_id) {
        return suite;
    }
    use sha2::{Digest, Sha256};
    let hash = Sha256::digest(app_id.as_bytes());
    let accent_r = 64u8.saturating_add(hash[0] & 0x7F);
    let accent_g = 64u8.saturating_add(hash[1] & 0x7F);
    let accent_b = 96u8.saturating_add(hash[2] & 0x7F);

    let mut rgba32 = vec![0u8; 32 * 32 * 4];
    for y in 0..32usize {
        for x in 0..32usize {
            let off = (y * 32 + x) * 4;
            let in_box = (3..=28).contains(&x) && (3..=28).contains(&y);
            let corner = (x == 3 || x == 28) && (y == 3 || y == 28);
            if !in_box || corner {
                continue;
            }
            let border = x == 3 || x == 28 || y == 3 || y == 28;
            let inner = (8..=23).contains(&x) && (8..=23).contains(&y);
            let (r, g, b) = if border {
                (34, 34, 51)
            } else if inner {
                (238, 238, 238)
            } else {
                (accent_r, accent_g, accent_b)
            };
            rgba32[off] = r;
            rgba32[off + 1] = g;
            rgba32[off + 2] = b;
            rgba32[off + 3] = 255;
        }
    }
    let rgba16 = resample_bilinear_rgba(&rgba32, 32, 32, 16, 16);
    from_sizes(&rgba32, &rgba16).expect("fallback has an opaque center")
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn quantizes_png_and_fallback_to_1600_byte_suite() {
        let mut png_data = Vec::new();
        {
            let mut enc = png::Encoder::new(&mut png_data, 32, 32);
            enc.set_color(png::ColorType::Rgba);
            enc.set_depth(png::BitDepth::Eight);
            let mut writer = enc.write_header().unwrap();
            let mut pixels = vec![0u8; 32 * 32 * 4];
            for y in 4..28 {
                for x in 4..28 {
                    let o = (y * 32 + x) * 4;
                    pixels[o] = 51;
                    pixels[o + 1] = 102;
                    pixels[o + 2] = 204;
                    pixels[o + 3] = 255;
                }
            }
            writer.write_image_data(&pixels).unwrap();
        }
        let suite = quantize_png_to_classic_suite(&png_data).expect("valid png quantization");
        use base64::Engine;
        let encoded = base64::engine::general_purpose::STANDARD.encode(&png_data);
        assert_eq!(
            crate::pkgd::icon_suite_from_b64("org.example.app", &encoded),
            suite
        );
        assert_eq!(
            crate::pkgd::icon_suite_from_b64("org.gimp.gimp", &encoded),
            catalog_suite("org.gimp.gimp").unwrap()
        );
        assert_eq!(suite.to_wire().len(), ICON_SUITE_BYTES);
        assert!(suite.icn_sharp[128..].iter().any(|&b| b != 0));
        assert!(suite.ics_sharp[32..].iter().any(|&b| b != 0));

        let fb = fallback_classic_suite("org.gnome.calculator");
        assert_eq!(fb.to_wire().len(), ICON_SUITE_BYTES);
        assert!(fb.icn_sharp[128..].iter().any(|&b| b != 0));
    }
}
