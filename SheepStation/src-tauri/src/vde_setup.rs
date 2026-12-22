//! Read-only setup hints. Only the emulator's real libvdeplug open can judge reachability.

use std::ffi::OsStr;
use std::path::Path;

const DEFAULT_SWITCH: &str = "/tmp/vde.ctl";
const OPEN_FAILURE_PREFIX: &str = "VDE-NET state=open-failed ";

#[derive(serde::Serialize)]
#[serde(rename_all = "camelCase")]
pub struct HostStatus {
    pub(crate) helper_found: bool,
    pub(crate) socket_found: Option<bool>,
}

pub fn checked_host_status(ethers: &[&str], displayed: &str) -> Option<HostStatus> {
    // The Settings cache can lag a disk edit. Duplicate singleton prefs are ambiguous
    // here because the runtime parser and managed launch transformations can differ.
    let [ether] = ethers else { return None };
    if *ether != displayed {
        return None;
    }
    host_status(ether)
}

fn host_status(ether: &str) -> Option<HostStatus> {
    let endpoint = match ether {
        "vde" => "",
        value => value.strip_prefix("vde:")?,
    };
    Some(HostStatus {
        helper_found: helper_found(std::env::var_os("PATH").as_deref()),
        socket_found: socket_hint(endpoint),
    })
}

fn helper_found(path: Option<&OsStr>) -> bool {
    path.into_iter()
        .flat_map(std::env::split_paths)
        // Finder launches may lack the user-installed binary directories on PATH.
        .chain(["/opt/homebrew/bin", "/usr/local/bin"].map(std::path::PathBuf::from))
        .filter(|dir| dir.is_absolute())
        .any(|dir| crate::python_runtime::is_executable_file(&dir.join("vde_switch")))
}

fn socket_hint(endpoint: &str) -> Option<bool> {
    let path = Path::new(if endpoint.is_empty() {
        DEFAULT_SWITCH
    } else {
        endpoint
    });
    // URL transports and relative paths are resolved by libvdeplug in the actual launcher.
    if endpoint.contains("://") || !path.is_absolute() {
        return None;
    }
    // A socket file can be stale. Connecting here would create a second client and could
    // interfere with an existing switch, so Settings only inspects the filesystem.
    Some(is_socket(path) || is_socket(&path.join("ctl")))
}

#[cfg(unix)]
fn is_socket(path: &Path) -> bool {
    use std::os::unix::fs::FileTypeExt;
    path.metadata()
        .is_ok_and(|meta| meta.file_type().is_socket())
}

#[cfg(not(unix))]
fn is_socket(_path: &Path) -> bool {
    false
}

fn open_failure(line: &str) -> Option<&str> {
    line.strip_prefix(OPEN_FAILURE_PREFIX)
        .filter(|detail| !detail.is_empty())
}

#[derive(Clone, Debug, serde::Serialize)]
#[serde(rename_all = "camelCase")]
pub struct LaunchReport {
    pub launch_id: u64,
    pub(crate) detail: Option<String>,
}

impl LaunchReport {
    pub fn new(launch_id: u64) -> Self {
        Self {
            launch_id,
            detail: None,
        }
    }

    pub fn observe(&mut self, run_id: u64, line: &str) {
        // The supervisor's guest run ID advances on same-PID Restart. The report
        // belongs to the original process launch and may outlive that process.
        if run_id == self.launch_id && self.detail.is_none() {
            self.detail = open_failure(line).map(str::to_owned);
        }
    }
}

#[cfg(all(test, unix))]
mod tests {
    use super::*;
    use std::os::unix::net::UnixListener;

    #[test]
    fn socket_hint_checks_metadata_without_connecting() {
        // Keep the address below the macOS Unix socket path limit.
        let output = std::process::Command::new("mktemp")
            .args(["-d", "/tmp/ss-vde.XXXXXX"])
            .output()
            .unwrap();
        assert!(output.status.success());
        let dir = String::from_utf8(output.stdout).unwrap();
        let dir = dir.trim();
        let path = Path::new(dir).join("ctl");
        assert_eq!(socket_hint(dir), Some(false));
        std::fs::write(&path, "").unwrap();
        assert_eq!(socket_hint(dir), Some(false));
        std::fs::remove_file(&path).unwrap();
        let socket = UnixListener::bind(&path).unwrap();
        socket.set_nonblocking(true).unwrap();
        assert_eq!(socket_hint(dir), Some(true));
        assert_eq!(socket_hint(path.to_str().unwrap()), Some(true));
        assert_eq!(
            socket.accept().unwrap_err().kind(),
            std::io::ErrorKind::WouldBlock
        );
        drop(socket);
        assert_eq!(socket_hint(path.to_str().unwrap()), Some(true));
        std::fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn custom_resolution_and_non_vde_backends_are_left_to_the_launcher() {
        assert_eq!(socket_hint("relative/switch"), None);
        assert_eq!(socket_hint("vde://elsewhere"), None);
        assert!(host_status("slirp").is_none());
        assert!(host_status("").is_none());
    }

    #[test]
    fn status_requires_the_same_unambiguous_preference_settings_displays() {
        let configured = "vde:/tmp/configured-switch";
        assert!(checked_host_status(&[configured], configured).is_some());
        assert!(checked_host_status(&[configured], "vde:/tmp/previous-switch").is_none());
        assert!(checked_host_status(&[configured, "slirp"], configured).is_none());
        assert!(checked_host_status(&["slirp", configured], configured).is_none());
        assert!(checked_host_status(&[configured, configured], configured).is_none());
    }

    #[test]
    fn only_a_real_initial_open_failure_becomes_a_launch_notice() {
        let message = "VDE Bridge could not connect to /tmp/test switch. Start the switch.";
        assert_eq!(
            open_failure(&format!("{OPEN_FAILURE_PREFIX}{message}")),
            Some(message)
        );
        assert_eq!(open_failure("VDE-NET state=connected initial=1"), None);
        assert_eq!(
            open_failure("VDE-NET state=failed reason=url-reset-restart-required"),
            None
        );
        let line = format!("{OPEN_FAILURE_PREFIX}{message}");
        let mut report = LaunchReport::new(4);
        report.observe(5, &line);
        assert!(report.detail.is_none());
        report.observe(4, &line);
        report.observe(5, "VDE-NET state=open-failed later guest generation");
        report.observe(
            4,
            "VDE-NET state=open-failed previous report already captured",
        );
        assert_eq!(report.detail.as_deref(), Some(message));
    }
}
