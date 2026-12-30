//! C ABI over the shared guest-driving logic, for the Python harness (#343).
//!
//! JSON in, JSON out, so Python needs only `ctypes`. It exposes decisions and nothing that
//! sends input or opens a socket. Developer tooling: never bundled in SheepStation.app.

use serde_json::{json, Value};
use sheepstation_core::driver::menu::{locate_row, Bounds, GuestImage, LocateError, MenuPlace};
use std::ffi::{c_char, CStr, CString};

fn int(v: &Value, what: &str) -> Result<i32, String> {
    v.as_i64().and_then(|n| i32::try_from(n).ok()).ok_or_else(|| format!("{what} must be an integer"))
}

fn rect(v: &Value, what: &str) -> Result<Bounds, String> {
    Ok([int(&v[0], what)?, int(&v[1], what)?, int(&v[2], what)?, int(&v[3], what)?])
}

fn optional(v: &Value, what: &str) -> Result<Option<i32>, String> {
    if v.is_null() { Ok(None) } else { int(v, what).map(Some) }
}

fn call(req: &Value) -> Result<Value, String> {
    match req["op"].as_str() {
        Some("locate_menu_row") => {}
        other => return Err(format!("unknown op {other:?}")),
    }
    let place = match req["mode"].as_str() {
        Some("menubar") => MenuPlace::MenuBar {
            left: optional(&req["left"], "left")?,
            bar_height: int(&req["bar_height"], "bar_height")?,
        },
        Some("submenu") => MenuPlace::Submenu { parent: rect(&req["anchor"], "anchor")? },
        Some("popup") => MenuPlace::Popup {
            left: int(&req["left"], "left")?,
            control: rect(&req["anchor"], "anchor")?,
        },
        other => return Err(format!("unknown mode {other:?}")),
    };
    let separators = req["separators"]
        .as_array()
        .and_then(|a| a.iter().map(Value::as_bool).collect::<Option<Vec<_>>>())
        .ok_or("separators must be a list of booleans")?;
    let target = req["target"].as_u64().ok_or("target must be an index")? as usize;
    let size = if req["guest"].is_null() {
        None
    } else {
        Some((int(&req["guest"][0], "guest")?, int(&req["guest"][1], "guest")?))
    };
    let path = req["png"].as_str().ok_or("png must be a path")?;
    let png = std::fs::read(path).map_err(|e| format!("{path}: {e}"))?;
    let (width, height) = (optional(&req["width"], "width")?, optional(&req["height"], "height")?);
    let found = GuestImage::from_png(&png, size)
        .and_then(|im| locate_row(&im, &place, width, height, &separators, target));
    // A refusal is an answer about the frame, separate from a caller's mistake above.
    Ok(match found {
        Ok(bounds) => json!({ "bounds": bounds }),
        Err(e) => json!({ "refused": match e {
            LocateError::FrameNotFound => "frame-not-found",
            LocateError::RowsMismatch { .. } => "rows-mismatch",
            LocateError::BadImage(_) => "bad-image",
        }, "message": e.to_string() }),
    })
}

/// # Safety
/// `req` must be a NUL-terminated string. Free the result once with `ns_driver_free`.
#[no_mangle]
pub unsafe extern "C" fn ns_driver_call(req: *const c_char) -> *mut c_char {
    let raw = CStr::from_ptr(req).to_bytes().to_vec();
    // Unwinding into Python would be undefined behaviour.
    let out = std::panic::catch_unwind(move || {
        serde_json::from_slice(&raw).map_err(|e| e.to_string()).and_then(|v| call(&v))
    })
    .unwrap_or_else(|_| Err("shared driver panicked".into()))
    .unwrap_or_else(|e| json!({ "error": e }));
    // serde_json escapes NUL, so this cannot fail.
    CString::new(out.to_string()).unwrap_or_default().into_raw()
}

/// # Safety
/// `p` must come from `ns_driver_call` and must not be used again.
#[no_mangle]
pub unsafe extern "C" fn ns_driver_free(p: *mut c_char) {
    if !p.is_null() {
        drop(CString::from_raw(p));
    }
}
