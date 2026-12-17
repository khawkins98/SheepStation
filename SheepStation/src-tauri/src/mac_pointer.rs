//! `.sheepstation` Mac pointer document support.
//!
//! A `.sheepstation` file is a small JSON pointer document identifying a Mac in
//! the user's SheepStation Library by profile ID. Opening it selects/focuses
//! that Mac in the Library window without auto-booting, and warns cleanly if
//! the file carries macOS `com.apple.quarantine` or names an unknown Mac ID.
//!
//! Credits:
//! - Em Adespoton (`adespoton`, `dadanobel/ptolemy#14`): selecting and focusing a
//!   library Mac by external document/URI reference without auto-booting.
//! - Christian Bauer (Frodo 4.5): classic settings/document file-open dispatch.

use serde::{Deserialize, Serialize};
use std::fs;
use std::io::Write;
use std::path::{Path, PathBuf};

/// Schema identifier for `.sheepstation` JSON pointer documents.
/// Registered in `docs/dev/PERSISTENT-FORMATS.md` and `SheepShaver/tools/check_format_versions.py`.
pub const MAC_POINTER_SCHEMA: &str = "sheepstation-mac-pointer/1";

const MAX_POINTER_BYTES: u64 = 64 * 1024;
const QUARANTINE_XATTR: &str = "com.apple.quarantine";

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
#[serde(deny_unknown_fields)]
pub struct MacPointer {
    pub schema: String,
    pub id: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub name: Option<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
#[serde(rename_all = "camelCase")]
pub struct MacPointerOpenResult {
    pub found: bool,
    pub id: String,
    pub name: String,
    pub quarantined: bool,
    pub warning: Option<String>,
    pub pointer_name: Option<String>,
}

pub(crate) fn validate_pointer_id(id: &str) -> Result<(), String> {
    if id.is_empty()
        || id.len() > 255
        || id.contains('/')
        || id.contains('\\')
        || id.contains('\0')
        || id == "."
        || id == ".."
    {
        return Err("This .sheepstation shortcut contains an invalid Mac identifier.".into());
    }
    Ok(())
}

/// Check whether `path` carries macOS's `com.apple.quarantine` extended attribute.
#[cfg(target_os = "macos")]
pub(crate) fn has_quarantine_xattr(path: &Path) -> Result<bool, String> {
    use std::ffi::CString;
    use std::os::unix::ffi::OsStrExt;

    let c_path = CString::new(path.as_os_str().as_bytes())
        .map_err(|_| format!("Invalid path for quarantine check: {}", path.display()))?;
    let c_attr = CString::new(QUARANTINE_XATTR).expect("static attr name has no NUL");
    let size = unsafe {
        libc::getxattr(
            c_path.as_ptr(),
            c_attr.as_ptr(),
            std::ptr::null_mut(),
            0,
            0,
            libc::XATTR_NOFOLLOW,
        )
    };
    if size >= 0 {
        return Ok(true);
    }
    let err = std::io::Error::last_os_error();
    match err.raw_os_error() {
        Some(libc::ENOATTR) | Some(libc::ENOTSUP) => Ok(false),
        _ => Err(format!(
            "Could not check quarantine attribute on {}: {}",
            path.display(),
            err
        )),
    }
}

#[cfg(not(target_os = "macos"))]
pub(crate) fn has_quarantine_xattr(_path: &Path) -> Result<bool, String> {
    Ok(false)
}

pub fn ensure_sheepstation_extension(path: &Path) -> PathBuf {
    if path
        .extension()
        .and_then(|e| e.to_str())
        .is_some_and(|e| e.eq_ignore_ascii_case("sheepstation"))
    {
        path.to_path_buf()
    } else {
        let mut os = path.as_os_str().to_os_string();
        os.push(".sheepstation");
        PathBuf::from(os)
    }
}

pub fn export_mac_pointer(id: &str, dest_path: &Path) -> Result<PathBuf, String> {
    validate_pointer_id(id)?;
    let profile = crate::vm::get_profile(id)?;
    let target = ensure_sheepstation_extension(dest_path);
    let parent = target
        .parent()
        .filter(|p| !p.as_os_str().is_empty())
        .ok_or_else(|| "Choose a folder to save the .sheepstation shortcut into.".to_string())?;
    fs::create_dir_all(parent)
        .map_err(|e| format!("Could not create {}: {}", parent.display(), e))?;

    let pointer = MacPointer {
        schema: MAC_POINTER_SCHEMA.to_string(),
        id: profile.id.clone(),
        name: Some(profile.name.clone()),
    };
    let json = serde_json::to_string_pretty(&pointer)
        .map_err(|e| format!("Could not encode Mac shortcut: {e}"))?;

    let tmp_name = format!(
        ".{}.tmp-{}",
        target
            .file_name()
            .and_then(|n| n.to_str())
            .unwrap_or("pointer"),
        std::process::id()
    );
    let tmp_path = parent.join(tmp_name);
    {
        let mut file = fs::OpenOptions::new()
            .write(true)
            .create(true)
            .truncate(true)
            .open(&tmp_path)
            .map_err(|e| format!("Could not write {}: {}", target.display(), e))?;
        file.write_all(json.as_bytes())
            .and_then(|_| file.write_all(b"\n"))
            .and_then(|_| file.sync_all())
            .map_err(|e| format!("Could not write {}: {}", target.display(), e))?;
    }
    fs::rename(&tmp_path, &target)
        .map_err(|e| {
            let _ = fs::remove_file(&tmp_path);
            format!("Could not save {}: {}", target.display(), e)
        })?;
    Ok(target)
}

pub fn open_mac_pointer(path: &Path) -> Result<MacPointerOpenResult, String> {
    let meta = fs::symlink_metadata(path)
        .map_err(|e| format!("Could not open {}: {}", path.display(), e))?;
    if meta.file_type().is_symlink() {
        return Err(format!(
            "Refusing symlink {}: .sheepstation shortcuts must be regular files.",
            path.display()
        ));
    }
    if meta.is_dir() {
        return Err(format!(
            "{} is a folder, not a .sheepstation shortcut file.",
            path.display()
        ));
    }
    if !meta.is_file() {
        return Err(format!("{} is not a regular file.", path.display()));
    }
    if meta.len() > MAX_POINTER_BYTES {
        return Err(format!(
            "{} is too large to be a .sheepstation shortcut.",
            path.display()
        ));
    }

    let quarantined = has_quarantine_xattr(path)?;
    let bytes = fs::read(path)
        .map_err(|e| format!("Could not read {}: {}", path.display(), e))?;
    let pointer: MacPointer = serde_json::from_slice(&bytes)
        .map_err(|e| format!("Invalid .sheepstation shortcut ({}): {}", path.display(), e))?;
    if pointer.schema != MAC_POINTER_SCHEMA {
        return Err(format!(
            "Unsupported .sheepstation format {:?}; expected {:?}.",
            pointer.schema, MAC_POINTER_SCHEMA
        ));
    }
    validate_pointer_id(&pointer.id)?;

    let file_label = path
        .file_name()
        .and_then(|n| n.to_str())
        .unwrap_or("Mac shortcut");
    let vms = crate::vm::load_manifest();
    if let Some(profile) = vms.iter().find(|vm| vm.id == pointer.id) {
        let warning = if quarantined {
            Some(format!(
                "“{}” was marked by macOS as downloaded from the internet (com.apple.quarantine). Selected “{}” without starting it.",
                file_label, profile.name
            ))
        } else {
            None
        };
        Ok(MacPointerOpenResult {
            found: true,
            id: profile.id.clone(),
            name: profile.name.clone(),
            quarantined,
            warning,
            pointer_name: pointer.name,
        })
    } else {
        let display_name = pointer
            .name
            .clone()
            .filter(|s| !s.trim().is_empty())
            .unwrap_or_else(|| pointer.id.clone());
        let warning = if quarantined {
            format!(
                "“{}” carries a macOS download quarantine flag and points to “{}” (ID {}), which is not in your Mac Library.",
                file_label, display_name, pointer.id
            )
        } else {
            format!(
                "Cannot open “{}”: Mac “{}” (ID {}) is not in your Mac Library.",
                file_label, display_name, pointer.id
            )
        };
        Ok(MacPointerOpenResult {
            found: false,
            id: pointer.id,
            name: display_name,
            quarantined,
            warning: Some(warning),
            pointer_name: pointer.name,
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    struct TempDir(PathBuf);
    impl TempDir {
        fn new(prefix: &str) -> Self {
            let dir = std::env::temp_dir().join(format!(
                "{}-{}-{}",
                prefix,
                std::process::id(),
                std::time::SystemTime::now()
                    .duration_since(std::time::UNIX_EPOCH)
                    .unwrap()
                    .as_nanos()
            ));
            fs::create_dir_all(&dir).unwrap();
            Self(dir)
        }
    }
    impl Drop for TempDir {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.0);
        }
    }

    fn with_temp_lib(f: impl FnOnce(&Path)) {
        let tmp = TempDir::new("ss-mac-pointer");
        let lib = tmp.0.join("library");
        fs::create_dir_all(&lib).unwrap();
        crate::vm::test_with_library_root(&lib, || f(&tmp.0));
    }

    fn sample_request() -> crate::vm::CreateVmRequest {
        crate::vm::CreateVmRequest {
            name: "Pointer Test Mac".to_string(),
            rom_path: "/tmp/rom".to_string(),
            ram_mb: 256,
            os_target: "8.6".to_string(),
            machine_target: "oldworld".to_string(),
            rom_override: String::new(),
            media_rom: None,
            disk_mode: "existing".to_string(),
            disk_size_gb: 2.0,
            disk_path: "/tmp/test.dsk".to_string(),
            cd_path: String::new(),
            screen: "win/800/600".to_string(),
            target_disk_mode: String::new(),
            target_disk_size_gb: 0.0,
            target_disk_path: String::new(),
            storage_topology: String::new(),
            confirmed_full_copy: false,
            install_unclassic: false,
            system_disk_gib: None,
            native_nvram: None,
            sheepssl: None,
            machine_type: None,
        }
    }

    #[test]
    fn export_and_open_mac_pointer_round_trip() {
        with_temp_lib(|root| {
            let profile = crate::vm::create_profile(&sample_request()).unwrap();
            let raw_dest = root.join("My Shortcut");
            let saved = export_mac_pointer(&profile.id, &raw_dest).unwrap();
            assert_eq!(saved, root.join("My Shortcut.sheepstation"));

            let opened = open_mac_pointer(&saved).unwrap();
            assert!(opened.found);
            assert_eq!(opened.id, profile.id);
            assert_eq!(opened.name, "Pointer Test Mac");
            assert!(!opened.quarantined);
            assert_eq!(opened.warning, None);
        });
    }

    #[test]
    fn open_mac_pointer_warns_cleanly_on_unknown_id() {
        with_temp_lib(|root| {
            let pointer_path = root.join("missing.sheepstation");
            let payload = serde_json::json!({
                "schema": MAC_POINTER_SCHEMA,
                "id": "nonexistent-mac.sheepvm",
                "name": "Missing Mac"
            });
            fs::write(&pointer_path, serde_json::to_vec(&payload).unwrap()).unwrap();

            let opened = open_mac_pointer(&pointer_path).unwrap();
            assert!(!opened.found);
            assert_eq!(opened.id, "nonexistent-mac.sheepvm");
            assert_eq!(opened.name, "Missing Mac");
            assert!(!opened.quarantined);
            let warn = opened.warning.expect("missing ID must produce a warning");
            assert!(warn.contains("not in your Mac Library"), "{warn}");
        });
    }

    #[cfg(target_os = "macos")]
    #[test]
    fn open_mac_pointer_detects_quarantine_xattr() {
        use std::ffi::CString;
        use std::os::unix::ffi::OsStrExt;

        with_temp_lib(|root| {
            let profile = crate::vm::create_profile(&sample_request()).unwrap();
            let saved = export_mac_pointer(&profile.id, &root.join("q.sheepstation")).unwrap();

            let c_path = CString::new(saved.as_os_str().as_bytes()).unwrap();
            let c_attr = CString::new(QUARANTINE_XATTR).unwrap();
            let val = b"0081;67500000;Safari;00000000-0000-0000-0000-000000000000";
            let rc = unsafe {
                libc::setxattr(
                    c_path.as_ptr(),
                    c_attr.as_ptr(),
                    val.as_ptr() as *const libc::c_void,
                    val.len(),
                    0,
                    0,
                )
            };
            assert_eq!(rc, 0, "setxattr failed: {}", std::io::Error::last_os_error());

            let opened = open_mac_pointer(&saved).unwrap();
            assert!(opened.found);
            assert!(opened.quarantined);
            let warn = opened.warning.expect("quarantined pointer must warn");
            assert!(warn.contains("com.apple.quarantine"), "{warn}");
            assert!(warn.contains("without starting it"), "{warn}");
        });
    }

    #[test]
    fn open_mac_pointer_rejects_bad_schema_unknown_fields_dirs_and_symlinks() {
        with_temp_lib(|root| {
            let wrong_schema = root.join("wrong-schema.sheepstation");
            fs::write(
                &wrong_schema,
                r#"{"schema":"sheepstation-mac-pointer/99","id":"abc"}"#,
            )
            .unwrap();
            assert!(open_mac_pointer(&wrong_schema)
                .unwrap_err()
                .contains("Unsupported .sheepstation format"));

            let extra_field = root.join("extra-field.sheepstation");
            fs::write(
                &extra_field,
                format!(r#"{{"schema":"{}","id":"abc","bogus":1}}"#, MAC_POINTER_SCHEMA),
            )
            .unwrap();
            assert!(open_mac_pointer(&extra_field).is_err());

            let bad_id = root.join("bad-id.sheepstation");
            fs::write(
                &bad_id,
                format!(r#"{{"schema":"{}","id":"../escape"}}"#, MAC_POINTER_SCHEMA),
            )
            .unwrap();
            assert!(open_mac_pointer(&bad_id)
                .unwrap_err()
                .contains("invalid Mac identifier"));

            let dir_path = root.join("dir.sheepstation");
            fs::create_dir_all(&dir_path).unwrap();
            assert!(open_mac_pointer(&dir_path)
                .unwrap_err()
                .contains("folder"));

            let real_file = root.join("real.sheepstation");
            fs::write(
                &real_file,
                format!(r#"{{"schema":"{}","id":"abc"}}"#, MAC_POINTER_SCHEMA),
            )
            .unwrap();
            let link_path = root.join("link.sheepstation");
            std::os::unix::fs::symlink(&real_file, &link_path).unwrap();
            assert!(open_mac_pointer(&link_path)
                .unwrap_err()
                .contains("symlink"));
        });
    }
}
