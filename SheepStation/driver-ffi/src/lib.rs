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

#[cfg(test)]
mod tests {
    use super::*;

    fn ask(req: &str) -> Value {
        let req = CString::new(req).unwrap();
        unsafe {
            let reply = ns_driver_call(req.as_ptr());
            let value = serde_json::from_slice(CStr::from_ptr(reply).to_bytes()).unwrap();
            ns_driver_free(reply);
            value
        }
    }

    #[test]
    fn contract_cases_give_the_same_answers_through_the_c_interface() {
        let dir = std::path::Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("../../SheepShaver/e2e/tests/fixtures/menu-locator-contract-v1");
        let cases: Value =
            serde_json::from_slice(&std::fs::read(dir.join("cases.json")).unwrap()).unwrap();
        for case in cases["cases"].as_array().unwrap() {
            let mut req = case.clone();
            req["op"] = json!("locate_menu_row");
            req["bar_height"] = json!(20);
            req["png"] = json!(dir.join(case["png"].as_str().unwrap()));
            let got = ask(&req.to_string());
            assert_eq!(got["bounds"], case["bounds"], "{}", case["name"]);
            assert_eq!(got["refused"], case["refused"], "{}", case["name"]);
        }
    }

    #[test]
    fn a_callers_mistake_is_an_error_and_a_broken_capture_is_a_refusal() {
        for req in ["not json", "{}", r#"{"op":"locate_menu_row","mode":"menubar"}"#] {
            assert!(ask(req)["error"].is_string(), "{req}");
        }
        let broken = json!({
            "op": "locate_menu_row", "mode": "menubar", "bar_height": 20, "separators": [false],
            "target": 0, "png": concat!(env!("CARGO_MANIFEST_DIR"), "/Cargo.toml"),
        });
        assert_eq!(ask(&broken.to_string())["refused"], "bad-image");
    }
}
