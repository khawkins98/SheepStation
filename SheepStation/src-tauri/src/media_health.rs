//! Lightweight pre-launch media health inspection.
//!
//! Performs only stat/open metadata checks (no disk-image header parsing or hashing)
//! so the Library detail card can surface missing, read-only, or unwritable media before Start.

use std::fs::{self, OpenOptions};
use std::io::ErrorKind;
use std::path::Path;

use serde::Serialize;

use crate::vm::{VmProfile, NEWWORLD_BOOT_INSTALLER};

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
#[serde(rename_all = "kebab-case")]
pub enum MediaHealthStatus {
    Healthy,
    Warning,
    Error,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
#[serde(rename_all = "kebab-case")]
pub enum MediaHealthIssueKind {
    Missing,
    ReadOnly,
    Unwritable,
    Shared,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct MediaHealthIssue {
    pub kind: MediaHealthIssueKind,
    pub role: String,
    pub path: String,
    pub detail: String,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct MediaHealthSummary {
    pub status: MediaHealthStatus,
    pub issues: Vec<MediaHealthIssue>,
}

fn file_label(path: &str) -> &str {
    Path::new(path)
        .file_name()
        .and_then(|name| name.to_str())
        .filter(|name| !name.is_empty())
        .unwrap_or(path)
}

fn inspect_media_path(path_str: &str, role: &str, require_writable: bool) -> Option<MediaHealthIssue> {
    let path = Path::new(path_str);
    let label = file_label(path_str);
    let meta = match fs::metadata(path) {
        Ok(meta) => meta,
        Err(err) if err.kind() == ErrorKind::NotFound => {
            return Some(MediaHealthIssue {
                kind: MediaHealthIssueKind::Missing,
                role: role.to_string(),
                path: path_str.to_string(),
                detail: format!("{role} file is missing: {label}"),
            });
        }
        Err(err) => {
            return Some(MediaHealthIssue {
                kind: MediaHealthIssueKind::Unwritable,
                role: role.to_string(),
                path: path_str.to_string(),
                detail: format!("{role} cannot be accessed ({err}): {label}"),
            });
        }
    };

    if !meta.is_file() {
        return Some(MediaHealthIssue {
            kind: MediaHealthIssueKind::Missing,
            role: role.to_string(),
            path: path_str.to_string(),
            detail: format!("{role} is not a regular file: {label}"),
        });
    }

    if require_writable {
        if meta.permissions().readonly() {
            return Some(MediaHealthIssue {
                kind: MediaHealthIssueKind::ReadOnly,
                role: role.to_string(),
                path: path_str.to_string(),
                detail: format!("{role} is read-only: {label}"),
            });
        }
        if let Err(err) = OpenOptions::new().read(true).write(true).open(path) {
            return Some(MediaHealthIssue {
                kind: MediaHealthIssueKind::Unwritable,
                role: role.to_string(),
                path: path_str.to_string(),
                detail: format!("{role} is not writable ({err}): {label}"),
            });
        }
    } else if let Err(err) = fs::File::open(path) {
        return Some(MediaHealthIssue {
            kind: MediaHealthIssueKind::Unwritable,
            role: role.to_string(),
            path: path_str.to_string(),
            detail: format!("{role} is not readable ({err}): {label}"),
        });
    }

    None
}

pub fn check_profile_media_health(profile: &VmProfile) -> MediaHealthSummary {
    let mut issues = Vec::new();

    if profile.is_native_separate_newworld() {
        match profile.system_disk.as_deref().filter(|p| !p.is_empty()) {
            Some(system) => {
                if let Some(issue) = inspect_media_path(system, "System disk", true) {
                    issues.push(issue);
                }
            }
            None => issues.push(MediaHealthIssue {
                kind: MediaHealthIssueKind::Missing,
                role: "System disk".to_string(),
                path: String::new(),
                detail: "System disk is not configured for this Mac.".to_string(),
            }),
        }

        let role = profile
            .newworld_boot_role
            .as_deref()
            .unwrap_or(NEWWORLD_BOOT_INSTALLER);
        if role == NEWWORLD_BOOT_INSTALLER {
            match profile.installer_media.as_deref().filter(|p| !p.is_empty()) {
                Some(iso) => {
                    if let Some(issue) = inspect_media_path(iso, "Installer disc", false) {
                        issues.push(issue);
                    }
                }
                None => issues.push(MediaHealthIssue {
                    kind: MediaHealthIssueKind::Missing,
                    role: "Installer disc".to_string(),
                    path: String::new(),
                    detail: "Installer disc is not selected for this Mac.".to_string(),
                }),
            }
        } else if let Some(optical) = profile.runtime_optical_media.as_deref().filter(|p| !p.is_empty()) {
            if let Some(issue) = inspect_media_path(optical, "Disc image", false) {
                issues.push(issue);
            }
        }

        if let Some(exchange) = profile.exchange_disk.as_deref().filter(|p| !p.is_empty()) {
            if let Some(issue) = inspect_media_path(exchange, "Removable disk", true) {
                issues.push(issue);
            }
        }
    } else if profile.machine_target == "newworld" {
        let primary = profile
            .system_disk
            .as_deref()
            .filter(|p| !p.is_empty())
            .or_else(|| profile.disk_paths.first().map(String::as_str).filter(|p| !p.is_empty()));
        let requires_writable = profile.has_persistent_newworld_disk() || profile.active_boot_partition.is_some();
        match primary {
            Some(path) => {
                if let Some(issue) = inspect_media_path(path, "Boot media", requires_writable) {
                    issues.push(issue);
                }
            }
            None => issues.push(MediaHealthIssue {
                kind: MediaHealthIssueKind::Missing,
                role: "Boot media".to_string(),
                path: String::new(),
                detail: "No boot media is configured for this Mac.".to_string(),
            }),
        }
        if let Some(optical) = profile.runtime_optical_media.as_deref().filter(|p| !p.is_empty()) {
            if let Some(issue) = inspect_media_path(optical, "Disc image", false) {
                issues.push(issue);
            }
        }
    } else {
        if profile.disk_paths.is_empty() {
            issues.push(MediaHealthIssue {
                kind: MediaHealthIssueKind::Missing,
                role: "System disk".to_string(),
                path: String::new(),
                detail: "No disk image is configured for this Mac.".to_string(),
            });
        } else {
            for disk in &profile.disk_paths {
                if !disk.is_empty() {
                    if let Some(issue) = inspect_media_path(disk, "Disk image", true) {
                        issues.push(issue);
                    }
                }
            }
        }
        if !profile.cd_path.is_empty() {
            if let Some(issue) = inspect_media_path(&profile.cd_path, "CD-ROM image", false) {
                issues.push(issue);
            }
        }
        if !profile.rom_path.is_empty() {
            if let Some(issue) = inspect_media_path(&profile.rom_path, "ROM file", false) {
                issues.push(issue);
            }
        }
    }

    for vol in profile.writable_volumes.iter().filter(|v| v.attach_at_start) {
        if !vol.path.is_empty() {
            let role = if vol.label.is_empty() { "Work disk" } else { &vol.label };
            if let Some(issue) = inspect_media_path(&vol.path, role, !vol.read_only) {
                issues.push(issue);
            }
        }
    }

    if let Some(shared) = profile.shared_disk_warning.as_deref().filter(|s| !s.is_empty()) {
        issues.push(MediaHealthIssue {
            kind: MediaHealthIssueKind::Shared,
            role: "Shared disk".to_string(),
            path: profile
                .system_disk
                .clone()
                .or_else(|| profile.disk_paths.first().cloned())
                .unwrap_or_default(),
            detail: shared.to_string(),
        });
    }

    let has_error = issues.iter().any(|issue| {
        matches!(
            issue.kind,
            MediaHealthIssueKind::Missing
                | MediaHealthIssueKind::ReadOnly
                | MediaHealthIssueKind::Unwritable
        )
    });
    let status = if has_error {
        MediaHealthStatus::Error
    } else if !issues.is_empty() {
        MediaHealthStatus::Warning
    } else {
        MediaHealthStatus::Healthy
    };

    MediaHealthSummary { status, issues }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs;
    #[cfg(unix)]
    use std::os::unix::fs::PermissionsExt;

    fn test_profile(system_disk: &str) -> VmProfile {
        let mut profile: VmProfile = serde_json::from_value(serde_json::json!({
            "id": "health-test.sheepvm",
            "name": "Health Test",
            "rom_path": "",
            "ram_mb": 256,
            "disk_paths": [system_disk],
            "cd_path": "",
            "screen": "win/800/600",
            "machine_target": "newworld",
            "storage_topology": "native-separate-v1",
            "system_disk": system_disk,
            "newworld_boot_role": "installed"
        }))
        .expect("valid profile json");
        profile.ati_graphics = true;
        profile
    }

    #[test]
    fn reports_missing_and_readonly_writable_media() {
        let dir = std::env::temp_dir().join(format!("ss-media-health-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir_all(&dir).unwrap();
        let disk_path = dir.join("system.dsk");
        let missing_summary = check_profile_media_health(&test_profile(disk_path.to_str().unwrap()));
        assert_eq!(missing_summary.status, MediaHealthStatus::Error);
        assert_eq!(missing_summary.issues[0].kind, MediaHealthIssueKind::Missing);

        fs::write(&disk_path, b"disk").unwrap();
        let healthy = check_profile_media_health(&test_profile(disk_path.to_str().unwrap()));
        assert_eq!(healthy.status, MediaHealthStatus::Healthy);
        assert!(healthy.issues.is_empty());

        #[cfg(unix)]
        {
            let mut perms = fs::metadata(&disk_path).unwrap().permissions();
            perms.set_mode(0o444);
            fs::set_permissions(&disk_path, perms).unwrap();
            let ro_summary = check_profile_media_health(&test_profile(disk_path.to_str().unwrap()));
            assert_eq!(ro_summary.status, MediaHealthStatus::Error);
            assert_eq!(ro_summary.issues[0].kind, MediaHealthIssueKind::ReadOnly);

            let mut rw = fs::metadata(&disk_path).unwrap().permissions();
            rw.set_mode(0o644);
            fs::set_permissions(&disk_path, rw).unwrap();
        }
        let _ = fs::remove_dir_all(&dir);
    }
}
