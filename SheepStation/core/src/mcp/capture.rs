//! Optional scaling and change detection for the capture tools (#343).

use crate::mcp::gestures::{decode_png_region, encode_rgba_png, MAX_COORDINATE};
use crate::mcp::tools::{
    encode_base64, image_tool_result, mark_guest_content, require_i32_range, text_tool_result,
    CapturedFrame, ToolError,
};
use serde_json::{json, Value};
use sha2::{Digest, Sha256};

pub(super) struct CaptureOptions {
    pub max_width: Option<i32>,
    since: Option<String>,
}

impl CaptureOptions {
    pub fn parse(arguments: &Value) -> Result<Self, ToolError> {
        let max_width = match arguments.get("max_width") {
            None => None,
            Some(_) => Some(require_i32_range(arguments, "max_width", 1, MAX_COORDINATE)?),
        };
        Ok(Self { max_width, since: parse_since(arguments)? })
    }
}

pub(super) fn parse_since(arguments: &Value) -> Result<Option<String>, ToolError> {
    match arguments.get("since") {
        None => Ok(None),
        Some(Value::String(s)) if s.len() == 64 && s.bytes().all(|b| b.is_ascii_hexdigit()) => {
            Ok(Some(s.to_ascii_lowercase()))
        }
        Some(_) => Err(ToolError::invalid_params(
            "Parameter 'since' must be a 'signature' from an earlier capture",
        )),
    }
}

/// Compare the same pixels as `capture_frame`, without encoding or sharing an image.
pub(super) fn frame_signature(frame: &CapturedFrame, crop: [i32; 4]) -> Result<String, ToolError> {
    let rgba = decode_png_region(&frame.png_bytes, crop).map_err(ToolError::internal)?;
    Ok(signature(&rgba, [frame.width, frame.height], crop))
}

/// Build the reply for `crop` of `frame`. Call this only once the capture has passed its session
/// checks, so a stale one can never be reported as unchanged. `guest_rect` is the same area as
/// `[x, y, width, height]` in guest coordinates, if known.
pub(super) fn capture_reply(
    frame: &CapturedFrame,
    crop: [i32; 4],
    options: &CaptureOptions,
    guest_rect: Option<[i32; 4]>,
    mut payload: Value,
) -> Result<Value, ToolError> {
    let rgba = decode_png_region(&frame.png_bytes, crop).map_err(ToolError::internal)?;
    let frame_size = [frame.width, frame.height];
    let signature = signature(&rgba, frame_size, crop);
    let unchanged = options.since.as_ref() == Some(&signature);
    payload["signature"] = json!(signature);
    if unchanged {
        payload["unchanged"] = json!(true);
        return Ok(text_tool_result(&mark_guest_content(payload)));
    }

    let (b64, extra) = encode_rgba_region(frame, &rgba, crop, options.max_width, guest_rect)?;
    if let (Some(dst), Some(src)) = (payload.as_object_mut(), extra.as_object()) {
        for (k, v) in src {
            dst.insert(k.clone(), v.clone());
        }
    }
    Ok(image_tool_result(&b64, &mark_guest_content(payload)))
}

/// Encode `crop` of `frame` (optionally downscaled to `max_width`) into `(base64_png, metadata)`.
/// Shared with post-action `then: "screenshot"` replies.
pub(super) fn encode_captured_frame(
    frame: &CapturedFrame,
    crop: [i32; 4],
    max_width: Option<i32>,
    guest_rect: Option<[i32; 4]>,
) -> Result<(String, Value), ToolError> {
    let rgba = decode_png_region(&frame.png_bytes, crop).map_err(ToolError::internal)?;
    let sig = signature(&rgba, [frame.width, frame.height], crop);
    let (b64, mut meta) = encode_rgba_region(frame, &rgba, crop, max_width, guest_rect)?;
    meta["signature"] = json!(sig);
    meta["width"] = json!(crop[2] - crop[0]);
    meta["height"] = json!(crop[3] - crop[1]);
    meta["generation"] = json!(frame.generation);
    meta["sequence"] = json!(frame.sequence);
    Ok((b64, meta))
}

fn encode_rgba_region(
    frame: &CapturedFrame,
    rgba: &[u8],
    crop: [i32; 4],
    max_width: Option<i32>,
    guest_rect: Option<[i32; 4]>,
) -> Result<(String, Value), ToolError> {
    let size = [(crop[2] - crop[0]) as usize, (crop[3] - crop[1]) as usize];
    let scaled = max_width.and_then(|max| scale_down(rgba, size, max as usize));
    let mut meta = serde_json::Map::new();
    if max_width.is_some() {
        let [w, h] = scaled.as_ref().map_or(size, |(_, size)| *size);
        meta.insert("image_width".to_string(), json!(w));
        meta.insert("image_height".to_string(), json!(h));
        if let Some([x, y, width, height]) = guest_rect {
            meta.insert(
                "guest_rect".to_string(),
                json!({ "x": x, "y": y, "width": width, "height": height }),
            );
        }
    }
    meta.insert("mime_type".to_string(), json!("image/png"));
    let b64 = match scaled {
        Some((pixels, size)) => {
            encode_base64(&encode_rgba_png(&pixels, size).map_err(ToolError::internal)?)
        }
        None if crop == [0, 0, frame.width, frame.height] => encode_base64(&frame.png_bytes),
        None => encode_base64(&encode_rgba_png(rgba, size).map_err(ToolError::internal)?),
    };
    Ok((b64, Value::Object(meta)))
}

/// Covers the pixels and where they are, but not the frame counters, which move even when
/// nothing on screen does.
fn signature(rgba: &[u8], frame_size: [i32; 2], crop: [i32; 4]) -> String {
    let mut hasher = Sha256::new();
    for n in frame_size.iter().chain(&crop) {
        hasher.update(n.to_le_bytes());
    }
    hasher.update(rgba);
    format!("{:x}", hasher.finalize())
}

/// Shrink to `max_width`, keeping the aspect ratio. `None` if the image already fits. Each output
/// pixel averages the area it covers, because dropping pixels makes small guest text unreadable.
fn scale_down(rgba: &[u8], [w, h]: [usize; 2], max_width: usize) -> Option<(Vec<u8>, [usize; 2])> {
    if w <= max_width {
        return None;
    }
    let out_w = max_width;
    let out_h = ((h * out_w + w / 2) / w).max(1);
    // Source pixels under output pixel `i`, with each one's share of the overlap.
    let spans = |i: usize, src: usize, out: usize| {
        let (start, end) = (i * src, (i + 1) * src);
        (start / out..end.div_ceil(out))
            .map(move |s| (s, (end.min((s + 1) * out) - start.max(s * out)) as u64))
    };
    let area = (w * h) as u64;
    let mut out = Vec::with_capacity(out_w * out_h * 4);
    for y in 0..out_h {
        for x in 0..out_w {
            let mut sum = [0u64; 4];
            for (sy, wy) in spans(y, h, out_h) {
                for (sx, wx) in spans(x, w, out_w) {
                    let at = (sy * w + sx) * 4;
                    for (total, value) in sum.iter_mut().zip(&rgba[at..at + 4]) {
                        *total += wy * wx * u64::from(*value);
                    }
                }
            }
            out.extend(sum.map(|total| ((total + area / 2) / area) as u8));
        }
    }
    Some((out, [out_w, out_h]))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn gray(values: &[u8]) -> Vec<u8> {
        values.iter().flat_map(|&v| [v, v, v, 255]).collect()
    }

    #[test]
    fn scaling_keeps_the_aspect_ratio_and_never_enlarges() {
        let size = |w: usize, h: usize, max| {
            scale_down(&vec![7; w * h * 4], [w, h], max).map(|(px, size)| {
                assert_eq!(px.len(), size[0] * size[1] * 4);
                assert!(px.iter().all(|&v| v == 7), "a flat image stays flat");
                size
            })
        };
        assert_eq!(size(640, 480, 320), Some([320, 240]));
        assert_eq!(size(800, 600, 333), Some([333, 250])); // 249.75 rounds up
        assert_eq!(size(1000, 333, 100), Some([100, 33])); // 33.3 rounds down
        assert_eq!(size(500, 1, 10), Some([10, 1])); // never empty
        assert_eq!(size(640, 480, 640), None);
        assert_eq!(size(640, 480, 641), None);
    }

    #[test]
    fn scaling_averages_the_covered_area() {
        let (halved, _) = scale_down(&gray(&[0, 100, 200, 50, 0, 100, 200, 50]), [4, 2], 2).unwrap();
        assert_eq!(halved, gray(&[50, 125]));
        // Three pixels into two: the middle one is shared equally.
        let (uneven, _) = scale_down(&gray(&[0, 90, 240]), [3, 1], 2).unwrap();
        assert_eq!(uneven, gray(&[30, 190]));
    }

    #[test]
    fn a_scaled_pixel_converts_back_to_the_guest_point_it_shows() {
        // The conversion given in the tool description, for a guest area at (100, 50).
        let (w, h, max) = (417usize, 247usize, 100usize);
        for (gx, gy) in [(0, 0), (208, 123), (416, 246), (5, 200)] {
            let mut px = gray(&vec![0; w * h]);
            px[(gy * w + gx) * 4] = 255;
            let (out, [ow, oh]) = scale_down(&px, [w, h], max).unwrap();
            let brightest = (0..ow * oh).max_by_key(|i| out[i * 4]).unwrap();
            let back = |i: usize, origin: f64, guest: usize, image: usize| {
                origin + (i as f64 + 0.5) * guest as f64 / image as f64
            };
            let (x, y) = (back(brightest % ow, 100.0, w, ow), back(brightest / ow, 50.0, h, oh));
            let near = |a: f64, b: usize| (a - b as f64 - 0.5).abs() <= w as f64 / ow as f64;
            assert!(near(x, gx + 100) && near(y, gy + 50), "{gx},{gy} -> {x},{y}");
        }
    }

    #[test]
    fn signature_covers_every_pixel_and_the_geometry() {
        let px = gray(&[1; 16]);
        let base = signature(&px, [4, 4], [0, 0, 4, 4]);
        assert_eq!(base.len(), 64);
        assert_eq!(base, signature(&px, [4, 4], [0, 0, 4, 4]));
        for at in [0, 30, 62] {
            let mut other = px.clone();
            other[at] ^= 1;
            assert_ne!(base, signature(&other, [4, 4], [0, 0, 4, 4]));
        }
        // The same pixels somewhere else, or in another shape.
        assert_ne!(base, signature(&px, [8, 8], [0, 0, 4, 4]));
        assert_ne!(base, signature(&px, [4, 4], [1, 0, 5, 4]));
        assert_ne!(base, signature(&px, [4, 4], [0, 0, 2, 8]));
    }
}
