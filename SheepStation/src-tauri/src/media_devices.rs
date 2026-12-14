#[derive(Debug, Clone, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
pub struct HostMediaDevice {
    pub id: String,
    pub name: String,
    pub is_default: bool,
}

#[derive(Debug, Clone, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
pub struct HostMediaDevicesSnapshot {
    pub mic_permission: String,
    pub camera_permission: String,
    pub microphones: Vec<HostMediaDevice>,
    pub cameras: Vec<HostMediaDevice>,
}

fn permission_label(code: i32) -> &'static str {
    match code {
        1 => "restricted",
        2 => "denied",
        3 => "authorized",
        0 => "not_determined",
        _ => "unsupported",
    }
}

#[cfg(target_os = "macos")]
mod imp {
    use super::{permission_label, HostMediaDevice};
    use std::ffi::{CStr, c_char, c_int};

    unsafe extern "C" {
        fn ns_media_permission_status(kind: c_int) -> c_int;
        fn ns_media_request_permission(kind: c_int) -> c_int;
        fn ns_media_list_devices_json(kind: c_int) -> *mut c_char;
        fn ns_media_free_string(ptr: *mut c_char);
    }

    pub fn permission_status(kind: i32) -> String {
        let code = unsafe { ns_media_permission_status(kind as c_int) };
        permission_label(code).to_string()
    }

    pub fn request_permission(kind: i32) -> String {
        let code = unsafe { ns_media_request_permission(kind as c_int) };
        permission_label(code).to_string()
    }

    pub fn list_devices(kind: i32) -> Result<Vec<HostMediaDevice>, String> {
        let ptr = unsafe { ns_media_list_devices_json(kind as c_int) };
        if ptr.is_null() {
            return Ok(Vec::new());
        }
        let raw = unsafe {
            let s = CStr::from_ptr(ptr).to_string_lossy().into_owned();
            ns_media_free_string(ptr);
            s
        };
        serde_json::from_str(&raw)
            .map_err(|e| format!("Invalid host media device JSON: {}", e))
    }
}

#[cfg(not(target_os = "macos"))]
mod imp {
    use super::HostMediaDevice;

    pub fn permission_status(_kind: i32) -> String {
        "unsupported".to_string()
    }

    pub fn request_permission(_kind: i32) -> String {
        "unsupported".to_string()
    }

    pub fn list_devices(_kind: i32) -> Result<Vec<HostMediaDevice>, String> {
        Ok(Vec::new())
    }
}

pub fn normalize_media_kind(kind: &str) -> Result<i32, String> {
    match kind {
        "microphone" | "audio" => Ok(0),
        "camera" | "video" => Ok(1),
        other => Err(format!("Unsupported media kind: {}", other)),
    }
}

pub fn list_host_media_devices() -> Result<HostMediaDevicesSnapshot, String> {
    Ok(HostMediaDevicesSnapshot {
        mic_permission: imp::permission_status(0),
        camera_permission: imp::permission_status(1),
        microphones: imp::list_devices(0)?,
        cameras: imp::list_devices(1)?,
    })
}

pub fn request_media_permission(kind: &str) -> Result<String, String> {
    let code = normalize_media_kind(kind)?;
    Ok(imp::request_permission(code))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn permission_codes_and_kinds_map_deterministically() {
        assert_eq!(permission_label(0), "not_determined");
        assert_eq!(permission_label(1), "restricted");
        assert_eq!(permission_label(2), "denied");
        assert_eq!(permission_label(3), "authorized");
        assert_eq!(permission_label(99), "unsupported");
        assert_eq!(normalize_media_kind("microphone").unwrap(), 0);
        assert_eq!(normalize_media_kind("audio").unwrap(), 0);
        assert_eq!(normalize_media_kind("camera").unwrap(), 1);
        assert_eq!(normalize_media_kind("video").unwrap(), 1);
        assert!(normalize_media_kind("midi").is_err());
    }

    #[test]
    fn parses_device_json_array() {
        let parsed: Vec<HostMediaDevice> = serde_json::from_str(
            r#"[{"id":"mic-1","name":"Built-in Mic","is_default":true}]"#,
        )
        .unwrap();
        assert_eq!(
            parsed,
            vec![HostMediaDevice {
                id: "mic-1".to_string(),
                name: "Built-in Mic".to_string(),
                is_default: true,
            }]
        );
    }
}
