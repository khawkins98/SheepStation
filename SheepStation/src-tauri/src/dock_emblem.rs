//! Booted-OS Dock emblem selection, PNG badge compositing, and macOS AppKit icon update.
//!
//! Design reference: `dadanobel/ptolemy#29` (Em Adespoton, `GPL-2.0`; original Rust/AppKit
//! implementation in SheepStation, distinct from Ptolemy's Objective-C launcher and without
//! copying code).

use std::io::Cursor;
use std::sync::{Mutex, OnceLock};

const BASE_ICON_PNG: &[u8] = include_bytes!("../icons/128x128@2x.png");
static OS9_ICON_PNG: OnceLock<Vec<u8>> = OnceLock::new();
static OS8_ICON_PNG: OnceLock<Vec<u8>> = OnceLock::new();
static LAST_APPLIED_EMBLEM: Mutex<Option<Option<DockEmblem>>> = Mutex::new(None);

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum DockEmblem {
    MacOs9,
    MacOs8,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct RunningMacDescriptor<'a> {
    pub id: &'a str,
    pub machine_target: &'a str,
    pub os_version: Option<&'a str>,
}

fn classify_emblem(machine_target: &str, os_version: Option<&str>) -> DockEmblem {
    if let Some(version) = os_version.map(str::trim).filter(|s| !s.is_empty()) {
        let lower = version.to_ascii_lowercase();
        if lower.contains("mac os 8")
            || lower.contains("mac os 7")
            || lower.contains("system 7")
            || lower.starts_with("8.")
            || lower.starts_with("7.")
        {
            return DockEmblem::MacOs8;
        }
        if lower.contains("mac os 9") || lower.starts_with("9.") {
            return DockEmblem::MacOs9;
        }
    }
    if machine_target == "oldworld" {
        DockEmblem::MacOs8
    } else {
        DockEmblem::MacOs9
    }
}

/// Choose the Dock emblem for the currently running Macs, or `None` when 0 Macs are running.
/// Prefers `active_id` if it is running, otherwise falls back deterministically by Mac ID.
pub fn select_dock_emblem(
    running: &[RunningMacDescriptor<'_>],
    active_id: Option<&str>,
) -> Option<DockEmblem> {
    if running.is_empty() {
        return None;
    }
    let chosen = active_id
        .and_then(|aid| running.iter().find(|entry| entry.id == aid))
        .or_else(|| running.iter().min_by(|a, b| a.id.cmp(b.id)))?;
    Some(classify_emblem(chosen.machine_target, chosen.os_version))
}

fn blend_pixel(dst: &mut [u8], sr: f32, sg: f32, sb: f32, sa: f32) {
    let sa = sa.clamp(0.0, 1.0);
    if sa <= 0.0 {
        return;
    }
    let dr = dst[0] as f32 / 255.0;
    let dg = dst[1] as f32 / 255.0;
    let db = dst[2] as f32 / 255.0;
    let da = dst[3] as f32 / 255.0;
    let out_a = sa + da * (1.0 - sa);
    if out_a <= 1e-5 {
        dst[0] = 0;
        dst[1] = 0;
        dst[2] = 0;
        dst[3] = 0;
        return;
    }
    let out_r = (sr * sa + dr * da * (1.0 - sa)) / out_a;
    let out_g = (sg * sa + dg * da * (1.0 - sa)) / out_a;
    let out_b = (sb * sa + db * da * (1.0 - sa)) / out_a;
    dst[0] = (out_r.clamp(0.0, 1.0) * 255.0).round() as u8;
    dst[1] = (out_g.clamp(0.0, 1.0) * 255.0).round() as u8;
    dst[2] = (out_b.clamp(0.0, 1.0) * 255.0).round() as u8;
    dst[3] = (out_a.clamp(0.0, 1.0) * 255.0).round() as u8;
}

fn dist_segment(px: f32, py: f32, ax: f32, ay: f32, bx: f32, by: f32) -> f32 {
    let vx = bx - ax;
    let vy = by - ay;
    let wx = px - ax;
    let wy = py - ay;
    let len_sq = vx * vx + vy * vy;
    let t = if len_sq > 0.0 {
        ((wx * vx + wy * vy) / len_sq).clamp(0.0, 1.0)
    } else {
        0.0
    };
    let dx = px - (ax + t * vx);
    let dy = py - (ay + t * vy);
    (dx * dx + dy * dy).sqrt()
}

fn glyph_coverage(emblem: DockEmblem, nx: f32, ny: f32) -> f32 {
    // Normalized badge coordinates in [-1, 1] inside the badge disc.
    let stroke = 0.135;
    let d = match emblem {
        DockEmblem::MacOs8 => {
            let top_ring = (((nx * nx) + (ny + 0.22).powi(2)).sqrt() - 0.22).abs() - stroke;
            let bot_ring = (((nx * nx) + (ny - 0.23).powi(2)).sqrt() - 0.25).abs() - stroke;
            top_ring.min(bot_ring)
        }
        DockEmblem::MacOs9 => {
            let top_ring = (((nx * nx) + (ny + 0.20).powi(2)).sqrt() - 0.23).abs() - stroke;
            // Curved descender on the right side of the "9".
            let stem_a = dist_segment(nx, ny, 0.23, -0.20, 0.23, 0.12) - stroke;
            let stem_b = dist_segment(nx, ny, 0.23, 0.12, 0.10, 0.38) - stroke;
            let stem_c = dist_segment(nx, ny, 0.10, 0.38, -0.14, 0.44) - stroke;
            top_ring.min(stem_a).min(stem_b).min(stem_c)
        }
    };
    (0.06 - d) / 0.12
}

fn build_dock_icon_png(emblem: DockEmblem) -> Result<Vec<u8>, String> {
    let decoder = png::Decoder::new(Cursor::new(BASE_ICON_PNG));
    let mut reader = decoder
        .read_info()
        .map_err(|e| format!("Failed to read base app icon PNG: {e}"))?;
    let mut rgba = vec![0u8; reader.output_buffer_size()];
    let info = reader
        .next_frame(&mut rgba)
        .map_err(|e| format!("Failed to decode base app icon PNG: {e}"))?;
    if info.color_type != png::ColorType::Rgba || info.bit_depth != png::BitDepth::Eight {
        return Err("Base app icon PNG must be 8-bit RGBA".into());
    }
    rgba.truncate(info.buffer_size());

    let w = info.width as f32;
    let h = info.height as f32;
    let scale = w.min(h) / 256.0;
    let cx = 196.0 * scale;
    let cy = 196.0 * scale;
    let radius = 46.0 * scale;
    let border = 3.5 * scale;

    for py in 0..info.height {
        for px in 0..info.width {
            let fx = px as f32 + 0.5;
            let fy = py as f32 + 0.5;
            let idx = ((py * info.width + px) * 4) as usize;

            // Soft drop shadow underneath the badge.
            let shadow_dist = ((fx - cx).powi(2) + (fy - (cy + 3.0 * scale)).powi(2)).sqrt();
            if shadow_dist < radius + border + 5.0 * scale {
                let s_alpha = (1.0 - (shadow_dist - radius) / (border + 5.0 * scale)).clamp(0.0, 1.0) * 0.35;
                blend_pixel(&mut rgba[idx..idx + 4], 0.0, 0.0, 0.0, s_alpha);
            }

            let dist = ((fx - cx).powi(2) + (fy - cy).powi(2)).sqrt();
            if dist <= radius + border + 1.0 {
                // Crisp outer white ring.
                let outer_cov = (radius + border + 0.5 - dist).clamp(0.0, 1.0);
                blend_pixel(&mut rgba[idx..idx + 4], 1.0, 1.0, 1.0, outer_cov);

                // Inner colored badge disc.
                let inner_cov = (radius + 0.5 - dist).clamp(0.0, 1.0);
                if inner_cov > 0.0 {
                    let grad = ((fy - (cy - radius)) / (2.0 * radius)).clamp(0.0, 1.0);
                    let (r, g, b) = match emblem {
                        DockEmblem::MacOs9 => (
                            0.94 - 0.08 * grad,
                            0.44 - 0.10 * grad,
                            0.11 - 0.04 * grad,
                        ),
                        DockEmblem::MacOs8 => (
                            0.16 - 0.04 * grad,
                            0.44 - 0.09 * grad,
                            0.84 - 0.10 * grad,
                        ),
                    };
                    blend_pixel(&mut rgba[idx..idx + 4], r, g, b, inner_cov);

                    let nx = (fx - cx) / radius;
                    let ny = (fy - cy) / radius;
                    let g_cov = glyph_coverage(emblem, nx, ny).clamp(0.0, 1.0) * inner_cov;
                    if g_cov > 0.0 {
                        blend_pixel(&mut rgba[idx..idx + 4], 1.0, 1.0, 1.0, g_cov);
                    }
                }
            }
        }
    }

    let mut out = Vec::new();
    {
        let mut encoder = png::Encoder::new(&mut out, info.width, info.height);
        encoder.set_color(png::ColorType::Rgba);
        encoder.set_depth(png::BitDepth::Eight);
        let mut writer = encoder
            .write_header()
            .map_err(|e| format!("Failed to encode Dock icon PNG header: {e}"))?;
        writer
            .write_image_data(&rgba)
            .map_err(|e| format!("Failed to write Dock icon PNG pixels: {e}"))?;
    }
    Ok(out)
}

/// Return cached PNG bytes for the given booted-OS Dock emblem.
pub fn render_dock_icon_png(emblem: DockEmblem) -> Result<Vec<u8>, String> {
    let slot = match emblem {
        DockEmblem::MacOs9 => &OS9_ICON_PNG,
        DockEmblem::MacOs8 => &OS8_ICON_PNG,
    };
    if let Some(cached) = slot.get() {
        return Ok(cached.clone());
    }
    let rendered = build_dock_icon_png(emblem)?;
    let _ = slot.set(rendered.clone());
    Ok(rendered)
}

/// Update the macOS Dock icon on the AppKit main thread when the desired emblem changes.
pub fn apply_dock_emblem(app: &tauri::AppHandle, emblem: Option<DockEmblem>) {
    {
        let guard = LAST_APPLIED_EMBLEM.lock().unwrap_or_else(|e| e.into_inner());
        if *guard == Some(emblem) {
            return;
        }
    }

    #[cfg(target_os = "macos")]
    {
        // Pre-render/cache PNG bytes before committing state or dispatching onto AppKit main thread.
        let pre_rendered = match emblem {
            Some(kind) => match render_dock_icon_png(kind) {
                Ok(bytes) => Some(bytes),
                Err(err) => {
                    eprintln!("[dock-emblem] PNG composite failed: {err}");
                    return;
                }
            },
            None => None,
        };
        if let Err(err) = app.run_on_main_thread(move || {
            let Some(mtm) = objc2::MainThreadMarker::new() else {
                return;
            };
            let ns_app = objc2_app_kit::NSApplication::sharedApplication(mtm);
            match pre_rendered {
                Some(bytes) => {
                    let data = objc2_foundation::NSData::with_bytes(&bytes);
                    let image = objc2_app_kit::NSImage::initWithData(
                        <objc2_app_kit::NSImage as objc2::AnyThread>::alloc(),
                        &data,
                    );
                    unsafe {
                        ns_app.setApplicationIconImage(image.as_deref());
                    }
                }
                None => unsafe {
                    // Passing nil resets NSApplication's Dock icon to the bundle's icon.icns.
                    ns_app.setApplicationIconImage(None);
                },
            }
        }) {
            eprintln!("[dock-emblem] run_on_main_thread failed: {err}");
            return;
        }
    }

    let mut guard = LAST_APPLIED_EMBLEM.lock().unwrap_or_else(|e| e.into_inner());
    *guard = Some(emblem);

    #[cfg(not(target_os = "macos"))]
    {
        let _ = app;
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const BASE_ICON_PNG: &[u8] = include_bytes!("../icons/128x128@2x.png");

    fn decode_rgba(bytes: &[u8]) -> (u32, u32, Vec<u8>) {
        let decoder = png::Decoder::new(std::io::Cursor::new(bytes));
        let mut reader = decoder.read_info().expect("valid PNG");
        let mut buf = vec![0u8; reader.output_buffer_size()];
        let info = reader.next_frame(&mut buf).expect("PNG frame");
        assert_eq!(info.color_type, png::ColorType::Rgba);
        buf.truncate(info.buffer_size());
        (info.width, info.height, buf)
    }

    #[test]
    fn maps_running_targets_and_guest_os_to_expected_emblem() {
        assert_eq!(select_dock_emblem(&[], None), None);
        assert_eq!(
            select_dock_emblem(
                &[RunningMacDescriptor {
                    id: "nw.sheepvm",
                    machine_target: "newworld",
                    os_version: None,
                }],
                None,
            ),
            Some(DockEmblem::MacOs9)
        );
        assert_eq!(
            select_dock_emblem(
                &[RunningMacDescriptor {
                    id: "ow8.sheepvm",
                    machine_target: "oldworld",
                    os_version: Some("Mac OS 8.6.0"),
                }],
                None,
            ),
            Some(DockEmblem::MacOs8)
        );
        assert_eq!(
            select_dock_emblem(
                &[RunningMacDescriptor {
                    id: "ow9.sheepvm",
                    machine_target: "oldworld",
                    os_version: Some("Mac OS 9.0.4"),
                }],
                None,
            ),
            Some(DockEmblem::MacOs9)
        );
        assert_eq!(
            select_dock_emblem(
                &[
                    RunningMacDescriptor {
                        id: "nw.sheepvm",
                        machine_target: "newworld",
                        os_version: Some("Mac OS 9.2.2"),
                    },
                    RunningMacDescriptor {
                        id: "ow8.sheepvm",
                        machine_target: "oldworld",
                        os_version: Some("Mac OS 8.6.0"),
                    },
                ],
                Some("ow8.sheepvm"),
            ),
            Some(DockEmblem::MacOs8)
        );
    }

    #[test]
    fn composites_distinct_emblem_badges_over_base_app_icon() {
        let (base_w, base_h, base_rgba) = decode_rgba(BASE_ICON_PNG);
        let os9_bytes = render_dock_icon_png(DockEmblem::MacOs9).expect("MacOs9 icon PNG");
        let os8_bytes = render_dock_icon_png(DockEmblem::MacOs8).expect("MacOs8 icon PNG");
        let (w9, h9, rgba9) = decode_rgba(&os9_bytes);
        let (w8, h8, rgba8) = decode_rgba(&os8_bytes);
        assert_eq!((w9, h9), (base_w, base_h));
        assert_eq!((w8, h8), (base_w, base_h));
        assert_ne!(rgba9, base_rgba);
        assert_ne!(rgba8, base_rgba);
        assert_ne!(rgba9, rgba8);
    }
}
