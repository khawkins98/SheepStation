//! Which Python runs the app's own launcher scripts (#2543).
//!
//! The `sheep` launcher and its helpers need Python 3.11+ (`tomllib`). An app opened from
//! Finder inherits launchd's `PATH=/usr/bin:/bin:/usr/sbin:/sbin`, where `python3` is Apple's
//! 3.9 (or, without the Command Line Tools, a stub that offers to install them), so a release
//! app on a Mac without Homebrew could not create a Mac. The maintainer decision on #2543 is to
//! ship a relocatable CPython inside the release app at `Contents/Resources/python/`
//! (`tools/package-release.py` stages it).
//!
//! How it is used: before anything else runs, [`install`] puts that interpreter's `bin/` first
//! on this process's `PATH`. Every script the app starts is either `sheep` itself
//! (`#!/usr/bin/env python3`) or something `sheep` starts (`ss-slot-boot.sh` calls plain
//! `python3`, `sheep` uses `sys.executable`), so one `PATH` entry reaches the whole tree
//! without touching each of the many `Command::new(sheep)` call sites. The few places that
//! name an interpreter directly use [`interpreter`].
//!
//! What it deliberately does NOT do: a development or test build has no
//! `Contents/Resources/python` beside its executable, so it changes nothing there and keeps
//! using whatever `python3` the developer's `PATH` (checkout, Homebrew) provides. It does not
//! check the bundled interpreter's version at runtime; the packaging step pins and verifies it.

use std::ffi::OsString;
use std::path::{Path, PathBuf};

/// Where the packaged app keeps its interpreter, relative to `Contents/MacOS/<exe>`.
const BUNDLED_HOME: &str = "../Resources/python";

/// Fallback interpreter when `bundled_home()` is absent and `PATH` contains no executable
/// `python3` (e.g., stripped test or launchd environments).
const SYSTEM_PYTHON: &str = "/usr/bin/python3";

pub(crate) fn is_executable_file(path: &Path) -> bool {
    let Ok(meta) = std::fs::metadata(path) else {
        return false;
    };
    if !meta.is_file() {
        return false;
    }
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        meta.permissions().mode() & 0o111 != 0
    }
    #[cfg(not(unix))]
    {
        true
    }
}

fn find_python3_on_path(current_path: Option<&std::ffi::OsStr>) -> Option<PathBuf> {
    let path = current_path?;
    std::env::split_paths(path)
        .filter(|dir| !dir.as_os_str().is_empty())
        .map(|dir| dir.join("python3"))
        .find(|candidate| is_executable_file(candidate))
}

/// The bundled interpreter's home (`.../Contents/Resources/python`), if this executable is
/// inside an app that carries one. Requires `bin/python3` to be a file, so a half-copied
/// bundle falls back instead of pointing `PATH` at an empty directory.
pub fn bundled_home_for(executable: Option<&Path>) -> Option<PathBuf> {
    let home = executable?.parent()?.join(BUNDLED_HOME);
    if home.join("bin").join("python3").is_file() {
        Some(home.canonicalize().unwrap_or(home))
    } else {
        None
    }
}

pub fn bundled_home() -> Option<PathBuf> {
    bundled_home_for(std::env::current_exe().ok().as_deref())
}

/// The interpreter for a script the app runs directly (e.g. `native-hfsplus.py`): strictly the
/// bundled interpreter in packaged release apps, or the developer's `python3` from `current_path`
/// (with `/usr/bin/python3` fallback) in dev/test builds so direct invocations match `sheep`.
///
/// WHY parity matters safely: helper scripts run directly (`native-hfsplus.py`,
/// `guest_software_update.py`) are stdlib-only, so Homebrew's PEP 668 marker or an active
/// developer venv cannot inject third-party dependency conflicts; release bundles still bypass
/// `PATH` completely here and isolate `PYTHON*` via [`install`].
pub fn interpreter_for_path(
    bundled: Option<&Path>,
    current_path: Option<&std::ffi::OsStr>,
) -> PathBuf {
    match bundled {
        Some(home) => home.join("bin").join("python3"),
        None => find_python3_on_path(current_path).unwrap_or_else(|| PathBuf::from(SYSTEM_PYTHON)),
    }
}

pub fn interpreter_for(bundled: Option<&Path>) -> PathBuf {
    interpreter_for_path(bundled, std::env::var_os("PATH").as_deref())
}

pub fn interpreter() -> PathBuf {
    interpreter_for(bundled_home().as_deref())
}

/// `PATH` with the bundled `bin/` first. An existing entry for the same directory is dropped so
/// the result has it exactly once, wherever it was before.
pub fn path_with_bundled_first(bundled_bin: &Path, current: Option<OsString>) -> OsString {
    let mut entries = vec![bundled_bin.to_path_buf()];
    if let Some(current) = current {
        entries.extend(std::env::split_paths(&current).filter(|entry| entry != bundled_bin));
    }
    std::env::join_paths(entries).unwrap_or_else(|_| bundled_bin.as_os_str().to_owned())
}

/// The environment changes [`install`] applies, as data so they can be tested without
/// mutating the test process's environment. `None` means "remove".
pub fn environment_for(
    bundled: Option<&Path>,
    current_path: Option<OsString>,
) -> Vec<(&'static str, Option<OsString>)> {
    let Some(home) = bundled else {
        return Vec::new();
    };
    vec![
        ("PATH", Some(path_with_bundled_first(&home.join("bin"), current_path))),
        // The interpreter must find its own stdlib from its location, not a user's override.
        ("PYTHONHOME", None),
        ("PYTHONPATH", None),
        // No user site-packages: the launcher is stdlib-only, and a stray package in ~/.local
        // must not shadow it.
        ("PYTHONNOUSERSITE", Some("1".into())),
        // Never write __pycache__ into the signed bundle: a new file under Contents/ breaks
        // `codesign --verify` for every later launch.
        ("PYTHONDONTWRITEBYTECODE", Some("1".into())),
    ]
}

/// Prefer the bundled interpreter for every script this process starts. Call once, first
/// thing in `main`, before any thread exists (environment mutation is not thread-safe).
pub fn install() -> Option<PathBuf> {
    let home = bundled_home()?;
    for (key, value) in environment_for(Some(&home), std::env::var_os("PATH")) {
        match value {
            Some(value) => std::env::set_var(key, value),
            None => std::env::remove_var(key),
        }
    }
    Some(home)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs;

    struct Scratch(PathBuf);
    impl Scratch {
        fn new(name: &str) -> Self {
            let dir = std::env::temp_dir().join(format!(
                "siliconsheep-python-{}-{}-{}",
                name,
                std::process::id(),
                std::time::SystemTime::now()
                    .duration_since(std::time::UNIX_EPOCH)
                    .unwrap_or_default()
                    .as_nanos()
            ));
            fs::create_dir_all(&dir).unwrap();
            Scratch(dir)
        }
        fn path(&self) -> &Path {
            &self.0
        }
    }
    impl Drop for Scratch {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.0);
        }
    }

    fn fake_app(root: &Path, with_python: bool) -> PathBuf {
        let macos = root.join("SheepStation.app/Contents/MacOS");
        fs::create_dir_all(&macos).unwrap();
        let exe = macos.join("SheepStation");
        fs::write(&exe, b"").unwrap();
        if with_python {
            let bin = root.join("SheepStation.app/Contents/Resources/python/bin");
            fs::create_dir_all(&bin).unwrap();
            fs::write(bin.join("python3"), b"").unwrap();
        }
        exe
    }

    #[test]
    fn release_app_with_bundled_python_prefers_it_ignoring_path() {
        let dir = Scratch::new("bundled");
        let exe = fake_app(dir.path(), true);
        let dev_bin = dir.path().join("dev-bin");
        fs::create_dir_all(&dev_bin).unwrap();
        let dev_python = dev_bin.join("python3");
        fs::write(&dev_python, b"#!/bin/sh\n").unwrap();
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            fs::set_permissions(&dev_python, fs::Permissions::from_mode(0o755)).unwrap();
        }
        let home = bundled_home_for(Some(&exe)).expect("bundled python found");
        assert!(home.ends_with("Contents/Resources/python"));
        assert_eq!(
            interpreter_for_path(Some(&home), Some(dev_bin.as_os_str())),
            home.join("bin/python3")
        );
    }

    #[test]
    fn dev_build_without_bundled_python_uses_path_and_falls_back_to_system() {
        let dir = Scratch::new("plain");
        let exe = fake_app(dir.path(), false);
        assert_eq!(bundled_home_for(Some(&exe)), None);
        assert!(environment_for(None, Some("/usr/bin:/bin".into())).is_empty());

        let empty_dir = dir.path().join("empty");
        let non_exec_dir = dir.path().join("nonexec");
        let venv_dir = dir.path().join("venv/bin");
        let brew_dir = dir.path().join("brew/bin");
        fs::create_dir_all(&empty_dir).unwrap();
        fs::create_dir_all(&non_exec_dir).unwrap();
        fs::create_dir_all(&venv_dir).unwrap();
        fs::create_dir_all(&brew_dir).unwrap();

        // A non-executable file or directory named python3 on PATH is skipped.
        fs::create_dir_all(empty_dir.join("python3")).unwrap();
        fs::write(non_exec_dir.join("python3"), b"").unwrap();
        let venv_python = venv_dir.join("python3");
        let brew_python = brew_dir.join("python3");
        fs::write(&venv_python, b"").unwrap();
        fs::write(&brew_python, b"").unwrap();
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            fs::set_permissions(non_exec_dir.join("python3"), fs::Permissions::from_mode(0o644)).unwrap();
            fs::set_permissions(&venv_python, fs::Permissions::from_mode(0o755)).unwrap();
            fs::set_permissions(&brew_python, fs::Permissions::from_mode(0o755)).unwrap();
        }

        let joined = std::env::join_paths([&empty_dir, &non_exec_dir, &venv_dir, &brew_dir]).unwrap();
        assert_eq!(interpreter_for_path(None, Some(joined.as_os_str())), venv_python);
        assert_eq!(
            interpreter_for_path(None, Some(non_exec_dir.as_os_str())),
            PathBuf::from(SYSTEM_PYTHON)
        );
        assert_eq!(interpreter_for_path(None, None), PathBuf::from(SYSTEM_PYTHON));
    }

    #[test]
    fn empty_bin_directory_is_not_an_interpreter() {
        let dir = Scratch::new("emptybin");
        let exe = fake_app(dir.path(), false);
        fs::create_dir_all(dir.path().join("SheepStation.app/Contents/Resources/python/bin")).unwrap();
        assert_eq!(bundled_home_for(Some(&exe)), None);
        assert_eq!(bundled_home_for(None), None);
    }

    #[test]
    fn launchd_path_gets_bundled_bin_first() {
        let bin = Path::new("/Apps/S.app/Contents/Resources/python/bin");
        let path = path_with_bundled_first(bin, Some("/usr/bin:/bin:/usr/sbin:/sbin".into()));
        assert_eq!(path, OsString::from(
            "/Apps/S.app/Contents/Resources/python/bin:/usr/bin:/bin:/usr/sbin:/sbin"));
    }

    #[test]
    fn missing_or_duplicate_path_entries() {
        let bin = Path::new("/A/python/bin");
        assert_eq!(path_with_bundled_first(bin, None), OsString::from("/A/python/bin"));
        assert_eq!(
            path_with_bundled_first(bin, Some("/opt/homebrew/bin:/A/python/bin:/usr/bin".into())),
            OsString::from("/A/python/bin:/opt/homebrew/bin:/usr/bin"));
    }

    #[test]
    fn environment_isolates_the_bundled_interpreter() {
        let home = Path::new("/A/python");
        let env = environment_for(Some(home), Some("/usr/bin".into()));
        let get = |key: &str| env.iter().find(|(k, _)| *k == key).map(|(_, v)| v.clone());
        assert_eq!(get("PATH"), Some(Some(OsString::from("/A/python/bin:/usr/bin"))));
        assert_eq!(get("PYTHONHOME"), Some(None));
        assert_eq!(get("PYTHONPATH"), Some(None));
        assert_eq!(get("PYTHONNOUSERSITE"), Some(Some(OsString::from("1"))));
        assert_eq!(get("PYTHONDONTWRITEBYTECODE"), Some(Some(OsString::from("1"))));
    }
}
