//! Per-Mac Linux runtime. Only SheepStation owns the Mac process, console,
//! startup disk and boot transitions. The companion supplies disposable
//! Gallery media and sockets, never a path to the Mac's writable disk.
use crate::vm;
use serde::{Deserialize, Serialize};
use std::process::Child;

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct Installation {
    pub enabled: bool,
    token: String,
}

#[tauri::command]
pub(crate) async fn unclassic_availability(window: tauri::WebviewWindow) -> &'static str {
    if window.label() != "setup-assistant" {
        return "absent";
    }
    #[cfg(all(feature = "unclassic-dev", target_os = "macos"))]
    if std::env::var_os("NS_UNCLASSIC_KIT").is_some() {
        return match tauri::async_runtime::spawn_blocking(|| dev::request("probe")).await {
            Ok(Ok(reply)) if reply == "ready" => "ready",
            _ => "unavailable",
        };
    }
    "absent"
}

pub(crate) fn install() -> Result<Installation, String> {
    #[cfg(all(feature = "unclassic-dev", target_os = "macos"))]
    if let Ok(token) = dev::request("install") {
        if valid_token(&token) {
            return Ok(Installation {
                enabled: true,
                token,
            });
        }
    }
    Err("UnClassic could not verify or install its offline files. Check available space or go back and clear Install UnClassic.".into())
}

#[cfg(any(test, all(feature = "unclassic-dev", target_os = "macos")))]
fn valid_token(token: &str) -> bool {
    token.len() == 32
        && token
            .bytes()
            .all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
}

pub(crate) struct Session {
    child: Option<Child>,
    token: String,
    directory: String,
    pub gallery: String,
}

impl Drop for Session {
    fn drop(&mut self) {
        if let Some(mut child) = self.child.take() {
            // EOF retires this exact companion even if SheepStation crashes.
            // Never wait for Linux shutdown under the running-Mac mutex.
            drop(child.stdin.take());
            let _ = std::thread::Builder::new()
                .name("unclassic-reap".into())
                .spawn(move || {
                    let _ = child.wait();
                });
        }
    }
}

pub(crate) fn selected(profile: &vm::VmProfile) -> Option<&str> {
    let installation = profile.unclassic.as_ref()?;
    (installation.enabled
        && profile.machine_target == "newworld"
        && profile.is_native_separate_newworld()
        && profile.os_target.as_deref() == Some("macos922")
        && profile.newworld_boot_role.as_deref() == Some(vm::NEWWORLD_BOOT_INSTALLED)
        && crate::system_architecture::effective(profile) != crate::system_architecture::NEWCLASSIC)
        .then_some(&installation.token)
}

pub(crate) fn runtime_dir(vm_dir: &std::path::Path) -> std::path::PathBuf {
    vm_dir.join("unclassic")
}

pub(crate) fn ensure_runtime_dir(vm_dir: &std::path::Path) -> Result<std::path::PathBuf, String> {
    let dir = runtime_dir(vm_dir);
    std::fs::create_dir_all(&dir).map_err(|e| {
        format!(
            "Failed to create UnClassic runtime directory '{}': {e}",
            dir.display()
        )
    })?;
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        std::fs::set_permissions(&dir, std::fs::Permissions::from_mode(0o700)).map_err(|e| {
            format!(
                "Failed to set permissions on UnClassic runtime directory '{}': {e}",
                dir.display()
            )
        })?;
    }
    Ok(dir)
}

pub(crate) fn attach_managed_runtime(
    command: &mut std::process::Command,
    vm_dir: &std::path::Path,
    companion: Option<&Session>,
) -> Result<std::path::PathBuf, String> {
    let dir = ensure_runtime_dir(vm_dir)?;
    let dir_str = dir.to_str().ok_or_else(|| {
        format!(
            "UnClassic runtime directory path is not valid UTF-8: {}",
            dir.display()
        )
    })?;
    command
        .arg("--setenv")
        .arg(format!("NS_UNCLASSIC_DIR={dir_str}"));
    if let Some(session) = companion {
        session.attach(command);
    }
    Ok(dir)
}

pub(crate) fn attach_direct_runtime(
    command: &mut std::process::Command,
    vm_dir: &std::path::Path,
) -> Result<std::path::PathBuf, String> {
    let dir = ensure_runtime_dir(vm_dir)?;
    command.env("NS_UNCLASSIC_DIR", &dir);
    Ok(dir)
}

pub(crate) fn prepare(profile: &vm::VmProfile) -> Result<Option<Session>, String> {
    let Some(token) = selected(profile) else {
        return Ok(None);
    };
    #[cfg(all(feature = "unclassic-dev", target_os = "macos"))]
    if valid_token(token) {
        return dev::start(token).map(Some);
    }
    let _ = token;
    Err("UnClassic is unavailable. Turn it off in Mac Settings → General to start without Linux apps.".into())
}

impl Session {
    // A settings change, disk attachment or different ROM can overtake
    // startup while Linux boots outside the global running-Mac lock.
    pub fn check(
        &self,
        profile: &vm::VmProfile,
        rom: Option<&(vm::MediaRom, bool)>,
    ) -> Result<(), String> {
        if selected(profile) != Some(&self.token)
            || !rom.is_some_and(|(binding, auto)| *auto && binding.family == "v02.28")
        {
            return Err("The Mac configuration changed or uses a different ROM. Check Mac Settings and try again.".into());
        }
        Ok(())
    }

    pub fn attach(&self, command: &mut std::process::Command) {
        command
            .arg("--setenv")
            .arg(format!("NS_UNCLASSIC_PAIR={}", self.directory));
    }
}

#[cfg(all(feature = "unclassic-dev", target_os = "macos"))]
mod dev {
    use super::*;
    use std::io::{BufRead, BufReader, Read};
    use std::path::Path;
    use std::process::{Command, Stdio};
    use std::time::Duration;

    const FAILURE: &str = "UnClassic could not start. Check the offline kit or turn off UnClassic in Mac Settings → General.";
    fn command(verb: &str) -> Result<Command, String> {
        let kit = std::env::var_os("NS_UNCLASSIC_KIT").ok_or(FAILURE)?;
        if !Path::new(&kit).is_absolute() {
            return Err(FAILURE.into());
        }
        let controller = Path::new(env!("UNCLASSIC_DEV_COMPANION"));
        let python = "/opt/homebrew/bin/python3";
        let mut cmd = if verb == "serve" {
            let tools = controller.ancestors().nth(3).ok_or(FAILURE)?;
            let mut lease = Command::new(tools.join("ns-host-lease"));
            lease.args([
                "shared",
                "--wait",
                "5",
                "--purpose",
                "UnClassic apps",
                "--",
                python,
            ]);
            lease
        } else {
            Command::new(python)
        };
        cmd.env_clear()
            .env("PATH", "/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin");
        for name in ["HOME", "USER", "TMPDIR", "LANG"] {
            if let Some(value) = std::env::var_os(name) {
                cmd.env(name, value);
            }
        }
        cmd.arg("-I").arg(controller).arg(kit).arg(verb);
        Ok(cmd)
    }

    pub(super) fn request(verb: &str) -> Result<String, String> {
        let output = command(verb)?.output().map_err(|_| FAILURE)?;
        if !output.status.success() {
            return Err(FAILURE.into());
        }
        Ok(String::from_utf8(output.stdout)
            .map_err(|_| FAILURE)?
            .trim()
            .to_owned())
    }

    pub(super) fn start(token: &str) -> Result<Session, String> {
        let mut child = command("serve")?
            .arg(token)
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::null())
            .spawn()
            .map_err(|_| FAILURE)?;
        let stdout = child.stdout.take().expect("piped companion output");
        let mut session = Session {
            child: Some(child),
            token: token.to_string(),
            directory: String::new(),
            gallery: String::new(),
        };
        let (sender, receiver) = std::sync::mpsc::channel();
        std::thread::Builder::new()
            .name("unclassic-ready".into())
            .spawn(move || {
                let mut line = String::new();
                if BufReader::new(stdout.take(128))
                    .read_line(&mut line)
                    .is_ok()
                {
                    let _ = sender.send(line);
                }
            })
            .map_err(|_| FAILURE)?;
        let line = receiver
            .recv_timeout(Duration::from_secs(145))
            .map_err(|_| FAILURE)?;
        let dir = line.strip_suffix('\n').ok_or(FAILURE)?;
        let suffix = dir.strip_prefix("/tmp/uc-apps-").ok_or(FAILURE)?;
        if suffix.is_empty()
            || !suffix
                .bytes()
                .all(|b| b.is_ascii_alphanumeric() || b == b'_')
        {
            return Err(FAILURE.into());
        }
        session.directory = dir.to_string();
        session.gallery = format!("{dir}/gallery.dsk");
        Ok(session)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    fn profile() -> vm::VmProfile {
        serde_json::from_value(json!({
            "id": "test.sheepvm", "name": "Test", "rom_path": "", "ram_mb": 256,
            "disk_paths": [], "cd_path": "", "screen": "win/800/600",
            "machine_target": "newworld", "os_target": "macos922",
            "storage_topology": "native-separate-v1", "newworld_boot_role": "installed",
            "ati_graphics": true, "graphics_policy_version": 1
        }))
        .unwrap()
    }

    #[test]
    fn only_a_selected_installed_mac_with_a_free_drive_gets_gallery() {
        let mut mac = profile();
        assert_eq!(selected(&mac), None);
        let token = "b".repeat(32);
        mac.unclassic = Some(Installation {
            enabled: true,
            token: token.clone(),
        });
        assert_eq!(selected(&mac), Some(token.as_str()));
        for role in ["installer", "target-pending", "target-failed"] {
            let mut other = mac.clone();
            other.newworld_boot_role = Some(role.into());
            assert!(selected(&other).is_none());
        }
        // Optical media and exchange disks must NOT block UnClassic selection.
        mac.runtime_optical_media = Some("/tmp/example.iso".into());
        assert_eq!(selected(&mac), Some(token.as_str()));
        mac.exchange_disk = Some("/tmp/exchange.dsk".into());
        assert_eq!(selected(&mac), Some(token.as_str()));
        mac.runtime_optical_media = None;
        mac.exchange_disk = None;
        mac.unclassic.as_mut().unwrap().enabled = false;
        assert!(selected(&mac).is_none());
    }

    #[test]
    fn helper_identifiers_are_never_paths_or_free_form_arguments() {
        assert!(valid_token(&"a".repeat(32)));
        for name in ["..", "/tmp/kit", "--help", &"f".repeat(31), &"F".repeat(32)] {
            assert!(!valid_token(name));
        }
    }

    #[test]
    fn caller_environment_cannot_redirect_a_companion() {
        for key in ["NS_UNCLASSIC_DIR", "NS_UNCLASSIC_PAIR", "NS_UNCLASSIC_SOCKET"] {
            let env = std::collections::HashMap::from([(key.to_owned(), "/tmp/wrong".to_owned())]);
            assert!(crate::validate_newworld_env_vars(Some(&env)).is_err());
        }
    }

    #[test]
    fn deterministic_runtime_dir_is_attached_with_and_without_companion() {
        use std::os::unix::fs::PermissionsExt;

        let vm_dir = std::env::temp_dir().join(format!("uc-mac-dir-test-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&vm_dir);
        std::fs::create_dir_all(&vm_dir).unwrap();

        let mut cmd_no_companion = std::process::Command::new("/bin/echo");
        let dir = attach_managed_runtime(&mut cmd_no_companion, &vm_dir, None).unwrap();
        assert_eq!(dir, vm_dir.join("unclassic"));
        let mode = std::fs::metadata(&dir).unwrap().permissions().mode() & 0o777;
        assert_eq!(mode, 0o700);
        let args: Vec<String> = cmd_no_companion
            .get_args()
            .map(|a| a.to_string_lossy().into_owned())
            .collect();
        let expected_dir_arg = format!("NS_UNCLASSIC_DIR={}", dir.display());
        assert_eq!(args, vec!["--setenv", expected_dir_arg.as_str()]);

        let session = Session {
            child: None,
            token: "a".repeat(32),
            directory: "/tmp/uc-apps-test123".into(),
            gallery: "/tmp/uc-apps-test123/gallery.dsk".into(),
        };
        let mut cmd_with_companion = std::process::Command::new("/bin/echo");
        attach_managed_runtime(&mut cmd_with_companion, &vm_dir, Some(&session)).unwrap();
        let args_both: Vec<String> = cmd_with_companion
            .get_args()
            .map(|a| a.to_string_lossy().into_owned())
            .collect();
        assert_eq!(
            args_both,
            vec![
                "--setenv",
                expected_dir_arg.as_str(),
                "--setenv",
                "NS_UNCLASSIC_PAIR=/tmp/uc-apps-test123",
            ]
        );

        let _ = std::fs::remove_dir_all(&vm_dir);
    }
}
