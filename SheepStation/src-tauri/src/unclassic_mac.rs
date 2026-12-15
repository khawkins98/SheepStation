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

pub(crate) const MAX_UNIX_SOCKET_PATH: usize = 103;

pub(crate) fn runtime_dir(vm_dir: &std::path::Path) -> std::path::PathBuf {
    let canonical = std::fs::canonicalize(vm_dir).unwrap_or_else(|_| vm_dir.to_path_buf());
    let direct = canonical.join("unclassic");
    if direct.join("uc3").as_os_str().as_encoded_bytes().len() <= MAX_UNIX_SOCKET_PATH {
        return direct;
    }
    use sha2::{Digest, Sha256};
    let digest = Sha256::digest(canonical.as_os_str().as_encoded_bytes());
    let mut hex = String::with_capacity(16);
    for b in &digest[..8] {
        use std::fmt::Write;
        let _ = write!(&mut hex, "{b:02x}");
    }
    #[cfg(unix)]
    let uid = unsafe { libc::geteuid() };
    #[cfg(not(unix))]
    let uid = 0u32;
    let tmp_root = std::fs::canonicalize("/tmp").unwrap_or_else(|_| {
        #[cfg(target_os = "macos")]
        {
            std::path::PathBuf::from("/private/tmp")
        }
        #[cfg(not(target_os = "macos"))]
        {
            std::path::PathBuf::from("/tmp")
        }
    });
    tmp_root.join(format!("uc-vm-{uid}-{hex}"))
}

pub(crate) fn ensure_runtime_dir(vm_dir: &std::path::Path) -> Result<std::path::PathBuf, String> {
    let dir = runtime_dir(vm_dir);
    let sock_len = dir.join("uc3").as_os_str().as_encoded_bytes().len();
    if sock_len > MAX_UNIX_SOCKET_PATH {
        return Err(format!(
            "UnClassic runtime directory socket path exceeds {MAX_UNIX_SOCKET_PATH} bytes: {}",
            dir.display()
        ));
    }
    match std::fs::symlink_metadata(&dir) {
        Ok(meta) => {
            if meta.file_type().is_symlink() || !meta.is_dir() {
                return Err(format!(
                    "UnClassic runtime path '{}' must be a directory, not a symlink or file",
                    dir.display()
                ));
            }
            #[cfg(unix)]
            {
                use std::os::unix::fs::MetadataExt;
                let euid = unsafe { libc::geteuid() };
                if meta.uid() != euid {
                    return Err(format!(
                        "UnClassic runtime directory '{}' is not owned by current user",
                        dir.display()
                    ));
                }
            }
        }
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => {
            if let Some(parent) = dir.parent() {
                std::fs::create_dir_all(parent).map_err(|err| {
                    format!(
                        "Failed to create UnClassic parent directory '{}': {err}",
                        parent.display()
                    )
                })?;
            }
            let mut builder = std::fs::DirBuilder::new();
            #[cfg(unix)]
            {
                use std::os::unix::fs::DirBuilderExt;
                builder.mode(0o700);
            }
            if let Err(err) = builder.create(&dir) {
                if err.kind() != std::io::ErrorKind::AlreadyExists {
                    return Err(format!(
                        "Failed to create UnClassic runtime directory '{}': {err}",
                        dir.display()
                    ));
                }
            }
        }
        Err(e) => {
            return Err(format!(
                "Failed to inspect UnClassic runtime directory '{}': {e}",
                dir.display()
            ));
        }
    }
    #[cfg(unix)]
    {
        use std::ffi::CString;
        let c_path = CString::new(dir.as_os_str().as_encoded_bytes()).map_err(|_| {
            format!(
                "UnClassic runtime directory path contains NUL byte: {}",
                dir.display()
            )
        })?;
        let fd = unsafe {
            libc::open(
                c_path.as_ptr(),
                libc::O_RDONLY | libc::O_DIRECTORY | libc::O_NOFOLLOW | libc::O_CLOEXEC,
            )
        };
        if fd < 0 {
            let err = std::io::Error::last_os_error();
            return Err(format!(
                "Failed to open UnClassic runtime directory '{}' safely: {err}",
                dir.display()
            ));
        }
        let result = (|| -> Result<(), String> {
            let mut st: libc::stat = unsafe { std::mem::zeroed() };
            if unsafe { libc::fstat(fd, &mut st) } != 0 {
                let err = std::io::Error::last_os_error();
                return Err(format!(
                    "Failed to stat UnClassic runtime directory '{}': {err}",
                    dir.display()
                ));
            }
            if (st.st_mode & libc::S_IFMT) != libc::S_IFDIR {
                return Err(format!(
                    "UnClassic runtime path '{}' is not a directory",
                    dir.display()
                ));
            }
            let euid = unsafe { libc::geteuid() };
            if st.st_uid != euid {
                return Err(format!(
                    "UnClassic runtime directory '{}' is not owned by current user",
                    dir.display()
                ));
            }
            if unsafe { libc::fchmod(fd, 0o700) } != 0 {
                let err = std::io::Error::last_os_error();
                return Err(format!(
                    "Failed to set permissions on UnClassic runtime directory '{}': {err}",
                    dir.display()
                ));
            }
            Ok(())
        })();
        unsafe { libc::close(fd) };
        result?;
    }
    let canonical = std::fs::canonicalize(&dir).map_err(|err| {
        format!(
            "Failed to canonicalize UnClassic runtime directory '{}': {err}",
            dir.display()
        )
    })?;
    if canonical != dir {
        return Err(format!(
            "UnClassic runtime directory '{}' is not canonical (resolved to '{}')",
            dir.display(),
            canonical.display()
        ));
    }
    let canonical_sock_len = canonical.join("uc3").as_os_str().as_encoded_bytes().len();
    if canonical_sock_len > MAX_UNIX_SOCKET_PATH {
        return Err(format!(
            "Canonical UnClassic runtime directory socket path exceeds {MAX_UNIX_SOCKET_PATH} bytes: {}",
            canonical.display()
        ));
    }
    Ok(canonical)
}

pub(crate) fn effective_exchange_disk<'a>(
    exchange: Option<&'a str>,
    optical: Option<&str>,
    companion: Option<&'a Session>,
) -> Option<&'a str> {
    if exchange.is_some() {
        exchange
    } else if optical.is_some() {
        None
    } else {
        companion.map(|session| session.gallery.as_str())
    }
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

pub(crate) fn prepare(
    profile: &vm::VmProfile,
    vm_dir: &std::path::Path,
) -> Result<Option<Session>, String> {
    let Some(token) = selected(profile) else {
        return Ok(None);
    };
    let dir = ensure_runtime_dir(vm_dir)?;
    #[cfg(all(feature = "unclassic-dev", target_os = "macos"))]
    if valid_token(token) {
        return dev::start(token, &dir).map(Some);
    }
    let _ = (token, dir);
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

    pub(super) fn start(token: &str, runtime_dir: &std::path::Path) -> Result<Session, String> {
        let mut child = command("serve")?
            .arg(token)
            .arg("--runtime-dir")
            .arg(runtime_dir)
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
        assert_eq!(dir, std::fs::canonicalize(&vm_dir).unwrap().join("unclassic"));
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

    #[test]
    fn effective_exchange_disk_respects_optical_and_exchange_media() {
        let session = Session {
            child: None,
            token: "a".repeat(32),
            directory: "/tmp/uc-apps-test123".into(),
            gallery: "/tmp/uc-apps-test123/gallery.dsk".into(),
        };
        assert_eq!(
            effective_exchange_disk(None, None, Some(&session)),
            Some("/tmp/uc-apps-test123/gallery.dsk")
        );
        assert_eq!(
            effective_exchange_disk(None, Some("/tmp/macos922.iso"), Some(&session)),
            None
        );
        assert_eq!(
            effective_exchange_disk(Some("/tmp/user-exchange.dsk"), None, Some(&session)),
            Some("/tmp/user-exchange.dsk")
        );
        assert_eq!(
            effective_exchange_disk(
                Some("/tmp/user-exchange.dsk"),
                Some("/tmp/macos922.iso"),
                Some(&session)
            ),
            Some("/tmp/user-exchange.dsk")
        );
        assert_eq!(effective_exchange_disk(None, None, None), None);
    }

    #[test]
    fn ensure_runtime_dir_rejects_symlink_and_handles_long_vm_dir() {
        use std::os::unix::fs::PermissionsExt;

        let base = std::env::temp_dir().join(format!("uc-mac-symlink-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&base);
        std::fs::create_dir_all(&base).unwrap();
        let target = base.join("real");
        std::fs::create_dir_all(&target).unwrap();
        std::os::unix::fs::symlink(&target, base.join("unclassic")).unwrap();
        assert!(ensure_runtime_dir(&base).is_err());
        let _ = std::fs::remove_dir_all(&base);

        let long_vm_dir = std::env::temp_dir().join(format!(
            "uc-mac-very-long-vm-directory-name-exceeding-sun-path-limit-and-日本語-utf8-{}-{}",
            std::process::id(),
            "x".repeat(70)
        ));
        let _ = std::fs::remove_dir_all(&long_vm_dir);
        std::fs::create_dir_all(&long_vm_dir).unwrap();
        let resolved = ensure_runtime_dir(&long_vm_dir).unwrap();
        let expected_prefix = std::fs::canonicalize("/tmp")
            .unwrap()
            .join("uc-vm-")
            .to_string_lossy()
            .into_owned();
        assert!(
            resolved.to_string_lossy().starts_with(&expected_prefix),
            "unexpected fallback dir: {}",
            resolved.display()
        );
        assert_eq!(std::fs::canonicalize(&resolved).unwrap(), resolved);
        assert!(resolved.join("uc3").as_os_str().as_encoded_bytes().len() <= MAX_UNIX_SOCKET_PATH);
        let mode = std::fs::metadata(&resolved).unwrap().permissions().mode() & 0o777;
        assert_eq!(mode, 0o700);
        // Verify Python's canonical absolute path check accepts the exact fallback path.
        let provision_dir = std::path::Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("../../SheepShaver/tools/unclassic/applications");
        let py_status = std::process::Command::new("python3")
            .arg("-c")
            .arg("import sys; from pathlib import Path; sys.path.insert(0, sys.argv[1]); import provision; provision._canonical(Path(sys.argv[2]))")
            .arg(&provision_dir)
            .arg(&resolved)
            .status()
            .unwrap();
        assert!(py_status.success(), "provision._canonical rejected resolved path");
        let _ = std::fs::remove_dir_all(&resolved);
        let _ = std::fs::remove_dir_all(&long_vm_dir);
    }
}
