//! Pixel format normalization (LE XRGB8888 -> BE k32ARGBPixelFormat & RGB555 BE).

/// Convert RFB little-endian XRGB8888 (`[B, G, R, X]`) pixels into big-endian
/// Classic QuickDraw `k32ARGBPixelFormat` (`[0xFF, R, G, B]`).
pub fn le_xrgb8888_to_mac_be_argb32(src: &[u8], dst: &mut [u8]) {
    assert_eq!(src.len(), dst.len());
    assert_eq!(src.len() % 4, 0);

    #[cfg(target_arch = "aarch64")]
    {
        // SAFETY: NEON is architectural on aarch64 and we stay strictly within bounds.
        unsafe { convert_argb32_neon(src, dst) };
    }
    #[cfg(not(target_arch = "aarch64"))]
    {
        convert_argb32_scalar(src, dst);
    }
}

pub fn convert_argb32_scalar(src: &[u8], dst: &mut [u8]) {
    for (s, d) in src.chunks_exact(4).zip(dst.chunks_exact_mut(4)) {
        d[0] = 0xFF;
        d[1] = s[2];
        d[2] = s[1];
        d[3] = s[0];
    }
}

#[cfg(target_arch = "aarch64")]
#[target_feature(enable = "neon")]
unsafe fn convert_argb32_neon(src: &[u8], dst: &mut [u8]) {
    use std::arch::aarch64::{
        vdupq_n_u32, vld1q_u8, vorrq_u32, vreinterpretq_u32_u8, vreinterpretq_u8_u32, vrev32q_u8,
        vst1q_u8,
    };

    // On little-endian aarch64: memory [B, G, R, X] -> vrev32q -> [X, R, G, B],
    // which as u32 LE is 0xBBGGRRXX; setting first byte to 0xFF is low byte (0x000000FF) on LE.
    let alpha_mask = vdupq_n_u32(0x0000_00FF);
    let mut i = 0usize;
    while i + 16 <= src.len() {
        let v = vld1q_u8(src.as_ptr().add(i));
        let swapped = vreinterpretq_u32_u8(vrev32q_u8(v));
        let forced_alpha = vorrq_u32(swapped, alpha_mask);
        vst1q_u8(dst.as_mut_ptr().add(i), vreinterpretq_u8_u32(forced_alpha));
        i += 16;
    }
    if i < src.len() {
        convert_argb32_scalar(&src[i..], &mut dst[i..]);
    }
}

/// Fused RFB LE `XRGB8888` (`[B, G, R, X]`) -> Mac BE `k32ARGBPixelFormat` (`[0xFF, R, G, B]`)
/// conversion and diff against existing destination pixels. Ignores `src[3]` padding and avoids
/// writing unchanged rows. Returns `true` iff any destination pixel changed.
pub fn le_xrgb8888_to_mac_be_argb32_diff(src: &[u8], dst: &mut [u8]) -> bool {
    assert_eq!(src.len(), dst.len());
    assert_eq!(src.len() % 4, 0);

    #[cfg(target_arch = "aarch64")]
    {
        // SAFETY: NEON is architectural on aarch64 and loops stay strictly within slice bounds.
        unsafe { convert_argb32_diff_neon(src, dst) }
    }
    #[cfg(not(target_arch = "aarch64"))]
    {
        convert_argb32_diff_scalar(src, dst)
    }
}

pub fn convert_argb32_diff_scalar(src: &[u8], dst: &mut [u8]) -> bool {
    let mut changed = false;
    for (s, d) in src.chunks_exact(4).zip(dst.chunks_exact_mut(4)) {
        let px = [0xFFu8, s[2], s[1], s[0]];
        if *d != px {
            d.copy_from_slice(&px);
            changed = true;
        }
    }
    changed
}

#[cfg(target_arch = "aarch64")]
#[target_feature(enable = "neon")]
unsafe fn convert_argb32_diff_neon(src: &[u8], dst: &mut [u8]) -> bool {
    use std::arch::aarch64::{
        vdupq_n_u32, veorq_u8, vld1q_u8, vmaxvq_u32, vorrq_u32, vreinterpretq_u32_u8,
        vreinterpretq_u8_u32, vrev32q_u8, vst1q_u8,
    };

    let alpha_mask = vdupq_n_u32(0x0000_00FF);
    let mut i = 0usize;
    while i + 16 <= src.len() {
        let v = vld1q_u8(src.as_ptr().add(i));
        let swapped = vreinterpretq_u32_u8(vrev32q_u8(v));
        let converted = vreinterpretq_u8_u32(vorrq_u32(swapped, alpha_mask));
        let cur = vld1q_u8(dst.as_ptr().add(i));
        let diff = veorq_u8(converted, cur);
        if vmaxvq_u32(vreinterpretq_u32_u8(diff)) != 0 {
            vst1q_u8(dst.as_mut_ptr().add(i), converted);
            if i + 16 < src.len() {
                convert_argb32_neon(&src[i + 16..], &mut dst[i + 16..]);
            }
            return true;
        }
        i += 16;
    }
    if i < src.len() {
        return convert_argb32_diff_scalar(&src[i..], &mut dst[i..]);
    }
    false
}

/// Convert canonical Mac BE `k32ARGBPixelFormat` (`[0xFF, R, G, B]`) to big-endian
/// QuickDraw 16bpp `RGB555` (`0 | R5 | G5 | B5`).
pub fn mac_be_argb32_to_mac_be_rgb555(src: &[u8], dst: &mut [u8]) {
    assert_eq!(src.len() % 4, 0);
    assert_eq!(dst.len(), (src.len() / 4) * 2);

    #[cfg(target_arch = "aarch64")]
    {
        // SAFETY: NEON is architectural on aarch64 and loops stay strictly within slice bounds.
        unsafe { convert_be_argb32_to_rgb555_neon(src, dst) };
    }
    #[cfg(not(target_arch = "aarch64"))]
    {
        convert_be_argb32_to_rgb555_scalar(src, dst);
    }
}

pub fn convert_be_argb32_to_rgb555_scalar(src: &[u8], dst: &mut [u8]) {
    for (s, d) in src.chunks_exact(4).zip(dst.chunks_exact_mut(2)) {
        let r = (s[1] >> 3) as u16;
        let g = (s[2] >> 3) as u16;
        let b = (s[3] >> 3) as u16;
        let px = (r << 10) | (g << 5) | b;
        d[0] = (px >> 8) as u8;
        d[1] = (px & 0xFF) as u8;
    }
}

#[cfg(target_arch = "aarch64")]
#[target_feature(enable = "neon")]
unsafe fn convert_be_argb32_to_rgb555_neon(src: &[u8], dst: &mut [u8]) {
    use std::arch::aarch64::{
        vld4_u8, vmovl_u8, vorrq_u16, vreinterpretq_u8_u16, vrev16q_u8, vshlq_n_u16, vshr_n_u8,
        vst1q_u8,
    };

    let mut si = 0usize;
    let mut di = 0usize;
    while si + 32 <= src.len() {
        let argb = vld4_u8(src.as_ptr().add(si));
        let r5 = vshlq_n_u16::<10>(vmovl_u8(vshr_n_u8::<3>(argb.1)));
        let g5 = vshlq_n_u16::<5>(vmovl_u8(vshr_n_u8::<3>(argb.2)));
        let b5 = vmovl_u8(vshr_n_u8::<3>(argb.3));
        let px_le = vorrq_u16(vorrq_u16(r5, g5), b5);
        let px_be = vrev16q_u8(vreinterpretq_u8_u16(px_le));
        vst1q_u8(dst.as_mut_ptr().add(di), px_be);
        si += 32;
        di += 16;
    }
    if si < src.len() {
        convert_be_argb32_to_rgb555_scalar(&src[si..], &mut dst[di..]);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn argb32_neon_matches_scalar_exact() {
        for n_pixels in [0usize, 1, 2, 3, 4, 7, 16, 19, 64, 129] {
            let src: Vec<u8> = (0..n_pixels * 4).map(|i| ((i * 37 + 11) & 0xFF) as u8).collect();
            let mut fast = vec![0u8; src.len()];
            let mut slow = vec![0u8; src.len()];
            le_xrgb8888_to_mac_be_argb32(&src, &mut fast);
            convert_argb32_scalar(&src, &mut slow);
            assert_eq!(fast, slow, "mismatch at {n_pixels} pixels");
            for px in fast.chunks_exact(4) {
                assert_eq!(px[0], 0xFF);
            }
        }
    }

    #[test]
    fn argb32_diff_neon_matches_scalar_and_ignores_padding_byte() {
        for n_pixels in [0usize, 1, 2, 3, 4, 7, 16, 19, 64, 129] {
            let mut src: Vec<u8> = (0..n_pixels * 4).map(|i| ((i * 37 + 11) & 0xFF) as u8).collect();
            let mut dst_fast = vec![0u8; src.len()];
            let mut dst_slow = vec![0u8; src.len()];
            assert_eq!(
                le_xrgb8888_to_mac_be_argb32_diff(&src, &mut dst_fast),
                n_pixels > 0
            );
            assert_eq!(
                convert_argb32_diff_scalar(&src, &mut dst_slow),
                n_pixels > 0
            );
            assert_eq!(dst_fast, dst_slow);

            // Mutating only unused X padding bytes must report unchanged and keep dst untouched.
            for px in src.chunks_exact_mut(4) {
                px[3] ^= 0x5A;
            }
            assert!(!le_xrgb8888_to_mac_be_argb32_diff(&src, &mut dst_fast));
            assert!(!convert_argb32_diff_scalar(&src, &mut dst_slow));
            assert_eq!(dst_fast, dst_slow);

            // Mutating the last pixel's R channel must be detected and update dst cleanly.
            if n_pixels > 0 {
                let tail = (n_pixels - 1) * 4;
                src[tail + 2] ^= 0x01;
                assert!(le_xrgb8888_to_mac_be_argb32_diff(&src, &mut dst_fast));
                assert!(convert_argb32_diff_scalar(&src, &mut dst_slow));
                assert_eq!(dst_fast, dst_slow);
            }
        }
    }

    #[test]
    fn rgb555_packing() {
        let src = [0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0xFF, 0x42];
        let mut be32 = [0u8; 8];
        let mut dst = [0u8; 4];
        le_xrgb8888_to_mac_be_argb32(&src, &mut be32);
        mac_be_argb32_to_mac_be_rgb555(&be32, &mut dst);
        assert_eq!(dst, [0x7F, 0xFF, 0x7C, 0x00]);
    }

    #[test]
    fn be_argb32_to_rgb555_matches_le_xrgb8888_scalar() {
        for n_pixels in [0usize, 1, 2, 3, 7, 8, 9, 15, 16, 19, 64, 129] {
            let src: Vec<u8> = (0..n_pixels * 4).map(|i| ((i * 53 + 7) & 0xFF) as u8).collect();
            let mut be32 = vec![0u8; src.len()];
            le_xrgb8888_to_mac_be_argb32(&src, &mut be32);
            let mut fast = vec![0u8; n_pixels * 2];
            let mut slow = vec![0u8; n_pixels * 2];
            mac_be_argb32_to_mac_be_rgb555(&be32, &mut fast);
            convert_be_argb32_to_rgb555_scalar(&be32, &mut slow);
            assert_eq!(fast, slow, "be_argb32 rgb555 mismatch at {n_pixels} pixels");
            for (s, d) in src.chunks_exact(4).zip(fast.chunks_exact(2)) {
                let expected = (((s[2] >> 3) as u16) << 10)
                    | (((s[1] >> 3) as u16) << 5)
                    | ((s[0] >> 3) as u16);
                assert_eq!(u16::from_be_bytes([d[0], d[1]]), expected);
            }
        }
    }
}
