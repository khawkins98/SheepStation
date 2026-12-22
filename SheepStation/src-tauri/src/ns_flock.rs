//! Native Rust `/tmp/ns-boot-flock` slot/storage lease custody (#3021, #98 1A).
//!
//! Clean-room port of `SheepShaver/tools/ns_flock.py` and the `/tmp/ns-boot-flock`
//! protocol in `ss-slot-boot.sh`. Preserves `NS_SHEEP_BOOT_NO_TOKEN=1` uncapped
//! end-user app launches while supporting shared/exclusive `flock` leases and
//! direct FD inheritance into the spawned emulator child.

use std::fs::{File, OpenOptions};
#[cfg(unix)]
use std::os::unix::io::{AsRawFd, RawFd};
use std::path::{Path, PathBuf};
use std::process::Command;

pub const DEFAULT_FLOCK_DIR: &str = "/tmp/ns-boot-flock";
pub const DEFAULT_MAX_CONCURRENT: usize = 8;
pub const UNLOCKED_BOOT_ENV: (&str, &str) = ("NS_SHEEP_BOOT_NO_TOKEN", "1");

#[derive(Debug)]
pub struct BootFlockLease {
    pub uncapped: bool,
    pub exclusive: bool,
    pub lock_dir: PathBuf,
    files: Vec<File>,
}

impl BootFlockLease {
    /// Acquire a boot admission lease.
    ///
    /// When `no_token` is true (the `NS_SHEEP_BOOT_NO_TOKEN=1` default for end-user
    /// `SheepStation.app` GUI launches per `HOW-WE-WORK.md`) and `exclusive` is false,
    /// returns immediately as an uncapped lease without occupying a dev token slot.
    pub fn acquire(
        lock_dir: Option<&Path>,
        max_slots: usize,
        exclusive: bool,
        no_token: bool,
    ) -> Result<Self, String> {
        let dir = lock_dir
            .map(PathBuf::from)
            .or_else(|| std::env::var_os("NS_BOOT_FLOCK_DIR").map(PathBuf::from))
            .unwrap_or_else(|| PathBuf::from(DEFAULT_FLOCK_DIR));

        if no_token && !exclusive {
            return Ok(Self {
                uncapped: true,
                exclusive: false,
                lock_dir: dir,
                files: Vec::new(),
            });
        }

        std::fs::create_dir_all(&dir).map_err(|e| {
            format!(
                "Cannot create boot admission flock directory {}: {e}",
                dir.display()
            )
        })?;

        let cap = max_slots.max(1);
        if exclusive {
            let mut held = Vec::with_capacity(cap);
            for slot in 0..cap {
                let path = dir.join(format!("slot-{slot}.lock"));
                match try_open_and_flock(&path, true) {
                    Ok(Some(file)) => held.push(file),
                    Ok(None) => {
                        return Err(format!(
                            "Exclusive boot admission busy on slot {slot} ({})",
                            path.display()
                        ));
                    }
                    Err(err) => return Err(err),
                }
            }
            return Ok(Self {
                uncapped: false,
                exclusive: true,
                lock_dir: dir,
                files: held,
            });
        }

        for slot in 0..cap {
            let path = dir.join(format!("slot-{slot}.lock"));
            if let Some(file) = try_open_and_flock(&path, true)? {
                return Ok(Self {
                    uncapped: false,
                    exclusive: false,
                    lock_dir: dir,
                    files: vec![file],
                });
            }
        }

        Err(format!(
            "Boot admission limit reached ({cap}/{cap} concurrent slots active in {})",
            dir.display()
        ))
    }

    pub fn acquire_for_app(env_vars: Option<&std::collections::HashMap<String, String>>) -> Result<Self, String> {
        let env_val = env_vars
            .and_then(|m| m.get(UNLOCKED_BOOT_ENV.0))
            .cloned()
            .or_else(|| std::env::var(UNLOCKED_BOOT_ENV.0).ok());
        // SheepStation.app launches default to uncapped (NS_SHEEP_BOOT_NO_TOKEN=1) unless
        // explicitly opted into token pooling (`=0`).
        let no_token = env_val.as_deref() != Some("0");
        Self::acquire(None, DEFAULT_MAX_CONCURRENT, false, no_token)
    }

    #[cfg(unix)]
    pub fn raw_fds(&self) -> Vec<RawFd> {
        self.files.iter().map(|f| f.as_raw_fd()).collect()
    }

    /// Forward held flock file descriptors directly into `cmd`'s child process so the
    /// emulator retains the admission lock across exec (zero intermediate shell wrappers).
    pub fn inherit_for_command(&self, cmd: &mut Command) -> Result<(), String> {
        #[cfg(unix)]
        {
            use std::os::unix::process::CommandExt;
            let fds = self.raw_fds();
            if fds.is_empty() {
                return Ok(());
            }
            // SAFETY: only async-signal-safe fcntl(F_SETFD, 0) calls run in pre_exec.
            unsafe {
                cmd.pre_exec(move || {
                    for &fd in &fds {
                        let flags = libc::fcntl(fd, libc::F_GETFD);
                        if flags < 0 {
                            return Err(std::io::Error::last_os_error());
                        }
                        if libc::fcntl(fd, libc::F_SETFD, flags & !libc::FD_CLOEXEC) != 0 {
                            return Err(std::io::Error::last_os_error());
                        }
                    }
                    Ok(())
                });
            }
        }
        #[cfg(not(unix))]
        {
            let _ = cmd;
        }
        Ok(())
    }
}

fn try_open_and_flock(path: &Path, exclusive: bool) -> Result<Option<File>, String> {
    let file = OpenOptions::new()
        .read(true)
        .write(true)
        .create(true)
        .truncate(false)
        .open(path)
        .map_err(|e| format!("Cannot open boot flock file {}: {e}", path.display()))?;
    #[cfg(unix)]
    {
        // O_CLOEXEC is default on File::open; acquire non-blocking flock.
        let op = if exclusive {
            libc::LOCK_EX | libc::LOCK_NB
        } else {
            libc::LOCK_SH | libc::LOCK_NB
        };
        let rc = unsafe { libc::flock(file.as_raw_fd(), op) };
        if rc == 0 {
            return Ok(Some(file));
        }
        let err = std::io::Error::last_os_error();
        if err.raw_os_error() == Some(libc::EWOULDBLOCK)
            || err.raw_os_error() == Some(libc::EAGAIN)
        {
            return Ok(None);
        }
        Err(format!("flock failed on {}: {err}", path.display()))
    }
    #[cfg(not(unix))]
    {
        let _ = exclusive;
        Ok(Some(file))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn uncapped_app_boot_bypasses_token_pool() {
        let dir = std::env::temp_dir().join(format!("ss-flock-uncapped-{}", std::process::id()));
        let lease = BootFlockLease::acquire(Some(&dir), 1, false, true).unwrap();
        assert!(lease.uncapped);
        assert!(!dir.exists());
    }

    #[cfg(unix)]
    #[test]
    fn token_pool_enforces_concurrency_cap_and_exclusive_lock() {
        let dir = std::env::temp_dir().join(format!(
            "ss-flock-cap-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        let l1 = BootFlockLease::acquire(Some(&dir), 2, false, false).unwrap();
        let l2 = BootFlockLease::acquire(Some(&dir), 2, false, false).unwrap();
        assert!(BootFlockLease::acquire(Some(&dir), 2, false, false).is_err());
        assert!(BootFlockLease::acquire(Some(&dir), 2, true, false).is_err());

        drop(l1);
        drop(l2);
        let ex = BootFlockLease::acquire(Some(&dir), 2, true, false).unwrap();
        assert!(ex.exclusive);
        assert!(BootFlockLease::acquire(Some(&dir), 2, false, false).is_err());
        drop(ex);
        let _ = std::fs::remove_dir_all(&dir);
    }
}
