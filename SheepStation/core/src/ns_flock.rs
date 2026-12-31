//! Native Rust `/tmp/ns-boot-flock` slot/storage lease custody (#3021, #98 1A).
//!
//! Clean-room port of `SheepShaver/tools/ns_flock.py` and the `/tmp/ns-boot-flock`
//! slot-lease protocol. Preserves `NS_SHEEP_BOOT_NO_TOKEN=1` uncapped end-user
//! app launches while supporting full `FlockPool` interoperability (`lock`,
//! `shared/slot.K`, `queue/`, `holders/`, `owner`) and `#3021` symlink/FIFO/hard-link
//! path hardening when pooling (`NS_SHEEP_BOOT_NO_TOKEN=0`) or exclusive mode is active.

use std::collections::HashMap;
#[cfg(unix)]
use std::ffi::CString;
#[cfg(unix)]
use std::os::unix::ffi::OsStrExt;
#[cfg(unix)]
use std::os::unix::io::RawFd;
use std::path::{Component, Path, PathBuf};
use std::process::Command;
use std::sync::atomic::{AtomicBool, Ordering};
#[cfg(unix)]
use std::sync::{Arc, Mutex, OnceLock};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

pub const DEFAULT_FLOCK_DIR: &str = "/tmp/ns-boot-flock";
pub const DEFAULT_MAX_CONCURRENT: usize = 6;
pub const DEFAULT_POOL_WAIT_SECS: u64 = 60;
pub const UNLOCKED_BOOT_ENV: (&str, &str) = ("NS_SHEEP_BOOT_NO_TOKEN", "1");

fn parse_wait_secs(raw: &str) -> Option<Duration> {
    let secs = raw.trim().parse::<f64>().ok()?;
    if secs.is_finite() && secs >= 0.0 {
        Duration::try_from_secs_f64(secs).ok()
    } else {
        None
    }
}

pub(crate) fn app_pool_wait_duration(env_vars: Option<&HashMap<String, String>>) -> Duration {
    env_vars
        .and_then(|m| m.get("NS_BOOT_LOCK_WAIT_S"))
        .and_then(|v| parse_wait_secs(v))
        .or_else(|| {
            std::env::var("NS_BOOT_LOCK_WAIT_S")
                .ok()
                .and_then(|v| parse_wait_secs(&v))
        })
        .unwrap_or(Duration::from_secs(DEFAULT_POOL_WAIT_SECS))
}

#[cfg(unix)]
const MAX_TEXT_BYTES: usize = 4096;
/// How long `Drop` waits for a lock that no started child should hold. On a busy Mac the first
/// probe sometimes finds the lock still held after a child kept the descriptor across exec and
/// that exec failed, although the child was reaped. The longest delay measured was 4.3 ms. No
/// process was found holding the file, so late cleanup by macOS is suspected. One probe took this
/// for a running emulator and left `holders/<pid>` and `owner` behind. If the lock is still held
/// at the end, another child of this process may own it, and the files stay. A failed launch next
/// to a running one therefore always waits this long; it runs on a worker thread.
#[cfg(unix)]
const UNCOMMITTED_RELEASE_WAIT: Duration = Duration::from_millis(500);
#[cfg(unix)]
const MAX_SYMLINKS: usize = 40;

#[cfg(unix)]
#[derive(Debug)]
struct OwnedFd(RawFd);

#[cfg(unix)]
impl OwnedFd {
    fn as_raw_fd(&self) -> RawFd {
        self.0
    }
}

#[cfg(unix)]
impl Drop for OwnedFd {
    fn drop(&mut self) {
        if self.0 >= 0 {
            unsafe {
                libc::close(self.0);
            }
            self.0 = -1;
        }
    }
}

#[derive(Debug)]
pub struct BootFlockLease {
    pub uncapped: bool,
    pub exclusive: bool,
    pub lock_dir: PathBuf,
    pub slot_index: Option<usize>,
    owner_pid: u32,
    /// Set once a child has been started with this lease. See `commit_inherited`.
    handed_to_child: AtomicBool,
    #[cfg(unix)]
    root_inode: Option<(u64, u64)>,
    #[cfg(unix)]
    root_fd: Option<OwnedFd>,
    #[cfg(unix)]
    holders_fd: Option<OwnedFd>,
    #[cfg(unix)]
    main_fd: Option<OwnedFd>,
    #[cfg(unix)]
    slot_fd: Option<OwnedFd>,
    #[cfg(unix)]
    holder_fd: Option<Arc<OwnedFd>>,
}

#[cfg(unix)]
struct ActiveHolderState {
    active_in_process: usize,
    holder_fd: Option<Arc<OwnedFd>>,
}

/// Process-local refcount per pool root `(st_dev, st_ino)`.
///
/// Invariant: `SheepShaver/tools/core/ns_flock.py` (`describe_holders`, `probe_status`,
/// `live_ancestor_holders`, `cmd_describe`) requires `holders/<pid>` entries to have
/// all-digit `<pid>` filenames, and detects liveness via `flock(LOCK_EX | LOCK_NB)` on
/// `holders/<pid>`. We hold `LOCK_SH` on `holders/<pid>`: `LOCK_SH` still blocks
/// `holder_entry_live`'s `LOCK_EX | LOCK_NB` probe while letting consecutive leases and
/// inherited children share the exact same `holders/<pid>` inode rather than overwriting
/// it via `renameat`. `Drop` probes `flock(LOCK_EX | LOCK_NB)` after releasing the
/// parent's `holder_fd` and unlinks `holders/<pid>` and `owner` only when zero live
/// holders (in-process or inherited children) remain.
#[cfg(unix)]
fn active_holders() -> &'static Mutex<HashMap<(u64, u64), ActiveHolderState>> {
    static ACTIVE_HOLDERS: OnceLock<Mutex<HashMap<(u64, u64), ActiveHolderState>>> =
        OnceLock::new();
    ACTIVE_HOLDERS.get_or_init(|| Mutex::new(HashMap::new()))
}

/// Resolve the shared `/tmp/ns-boot-flock` root identically to `ns_flock.py::boot_flock_root`:
/// `NS_BOOT_FLOCK_ROOT`, then `NS_BOOT_SHARED_ROOT`, then `NS_HOST_EXCLUSIVE_ROOT`, else default.
pub fn boot_flock_root(env_vars: Option<&HashMap<String, String>>) -> PathBuf {
    for key in [
        "NS_BOOT_FLOCK_ROOT",
        "NS_BOOT_SHARED_ROOT",
        "NS_HOST_EXCLUSIVE_ROOT",
    ] {
        if let Some(val) = env_vars
            .and_then(|m| m.get(key))
            .map(|s| s.trim())
            .filter(|s| !s.is_empty())
        {
            return PathBuf::from(val);
        }
        if let Ok(val) = std::env::var(key) {
            let trimmed = val.trim();
            if !trimmed.is_empty() {
                return PathBuf::from(trimmed);
            }
        }
    }
    PathBuf::from(DEFAULT_FLOCK_DIR)
}

#[cfg(unix)]
fn clean_text(raw: &[u8], limit: usize) -> String {
    let slice = &raw[..raw.len().min(limit)];
    let decoded = String::from_utf8_lossy(slice);
    decoded
        .chars()
        .take(limit)
        .map(|ch| {
            let cp = ch as u32;
            if (32..127).contains(&cp) || ch == '\t' || ch == '\n' {
                ch
            } else {
                '?'
            }
        })
        .collect()
}

#[cfg(unix)]
fn cstr(name: &str) -> Result<CString, String> {
    CString::new(name.as_bytes())
        .map_err(|_| format!("invalid path component containing NUL: {name:?}"))
}

#[cfg(unix)]
fn cpath(path: &Path) -> Result<CString, String> {
    CString::new(path.as_os_str().as_bytes())
        .map_err(|_| format!("invalid path containing NUL: {}", path.display()))
}

#[cfg(unix)]
fn dir_open_flags() -> libc::c_int {
    libc::O_RDONLY | libc::O_NOFOLLOW | libc::O_NONBLOCK | libc::O_CLOEXEC | libc::O_DIRECTORY
}

#[cfg(unix)]
fn fstat_fd(fd: RawFd) -> Result<libc::stat, std::io::Error> {
    let mut st: libc::stat = unsafe { std::mem::zeroed() };
    if unsafe { libc::fstat(fd, &mut st) } != 0 {
        return Err(std::io::Error::last_os_error());
    }
    Ok(st)
}

#[cfg(unix)]
fn is_mode_dir(mode: libc::mode_t) -> bool {
    (mode & libc::S_IFMT) == libc::S_IFDIR
}

#[cfg(unix)]
fn is_mode_reg(mode: libc::mode_t) -> bool {
    (mode & libc::S_IFMT) == libc::S_IFREG
}

#[cfg(unix)]
fn is_mode_lnk(mode: libc::mode_t) -> bool {
    (mode & libc::S_IFMT) == libc::S_IFLNK
}

#[cfg(unix)]
fn is_trusted_ancestor(st: &libc::stat) -> bool {
    let euid = unsafe { libc::geteuid() };
    if st.st_uid != 0 && st.st_uid != euid {
        return false;
    }
    // Group/other writable is trusted only when protected by the sticky bit (e.g. /tmp).
    if (st.st_mode & 0o022) != 0 && (st.st_mode & libc::S_ISVTX) == 0 {
        return false;
    }
    true
}

#[cfg(unix)]
fn open_ancestors(path: &Path, create_missing: bool) -> Result<OwnedFd, String> {
    if path.as_os_str().is_empty()
        || path
            .components()
            .any(|c| matches!(c, Component::ParentDir))
    {
        return Err(format!(
            "parent traversal is not supported in lock path: {}",
            path.display()
        ));
    }
    let abs = if path.is_absolute() {
        path.to_path_buf()
    } else {
        std::env::current_dir()
            .map_err(|e| format!("cannot resolve current directory: {e}"))?
            .join(path)
    };
    let mut parts: Vec<String> = abs
        .components()
        .filter_map(|c| match c {
            Component::Normal(s) => Some(s.to_string_lossy().into_owned()),
            _ => None,
        })
        .collect();

    let root_c = cstr("/")?;
    let raw_root = unsafe { libc::open(root_c.as_ptr(), dir_open_flags()) };
    if raw_root < 0 {
        return Err(format!(
            "cannot open '/': {}",
            std::io::Error::last_os_error()
        ));
    }
    let mut fd = OwnedFd(raw_root);
    let mut links = 0usize;
    let euid = unsafe { libc::geteuid() };

    while !parts.is_empty() {
        let name = parts.remove(0);
        if name.is_empty() || name == "." {
            continue;
        }
        if name == ".." {
            return Err("parent traversal is not supported in lock path".into());
        }
        let cname = cstr(&name)?;
        let mut st: libc::stat = unsafe { std::mem::zeroed() };
        if unsafe {
            libc::fstatat(
                fd.as_raw_fd(),
                cname.as_ptr(),
                &mut st,
                libc::AT_SYMLINK_NOFOLLOW,
            )
        } != 0
        {
            let err = std::io::Error::last_os_error();
            if err.raw_os_error() != Some(libc::ENOENT) || !create_missing {
                return Err(format!("cannot stat ancestor {name:?}: {err}"));
            }
            if unsafe { libc::mkdirat(fd.as_raw_fd(), cname.as_ptr(), 0o755) } != 0 {
                let mk_err = std::io::Error::last_os_error();
                if mk_err.raw_os_error() != Some(libc::EEXIST) {
                    return Err(format!("cannot create ancestor {name:?}: {mk_err}"));
                }
            }
            if unsafe {
                libc::fstatat(
                    fd.as_raw_fd(),
                    cname.as_ptr(),
                    &mut st,
                    libc::AT_SYMLINK_NOFOLLOW,
                )
            } != 0
            {
                return Err(format!(
                    "cannot stat created ancestor {name:?}: {}",
                    std::io::Error::last_os_error()
                ));
            }
        }

        if is_mode_lnk(st.st_mode) {
            links += 1;
            if (st.st_uid != 0 && st.st_uid != euid) || links > MAX_SYMLINKS {
                return Err(format!(
                    "untrusted directory alias at component {name:?}"
                ));
            }
            let mut buf = vec![0u8; 4096];
            let len = unsafe {
                libc::readlinkat(
                    fd.as_raw_fd(),
                    cname.as_ptr(),
                    buf.as_mut_ptr() as *mut libc::c_char,
                    buf.len(),
                )
            };
            if len < 0 {
                return Err(format!(
                    "cannot read symlink ancestor {name:?}: {}",
                    std::io::Error::last_os_error()
                ));
            }
            let target = String::from_utf8_lossy(&buf[..len as usize]).into_owned();
            if target.starts_with('/') {
                let new_root = unsafe { libc::open(root_c.as_ptr(), dir_open_flags()) };
                if new_root < 0 {
                    return Err(format!(
                        "cannot reopen '/': {}",
                        std::io::Error::last_os_error()
                    ));
                }
                fd = OwnedFd(new_root);
            }
            let mut replacement: Vec<String> = target
                .split('/')
                .filter(|s| !s.is_empty())
                .map(str::to_string)
                .collect();
            replacement.extend(parts);
            parts = replacement;
            continue;
        }

        let raw_child = unsafe { libc::openat(fd.as_raw_fd(), cname.as_ptr(), dir_open_flags()) };
        if raw_child < 0 {
            return Err(format!(
                "unsafe ancestor {name:?}: {}",
                std::io::Error::last_os_error()
            ));
        }
        let child = OwnedFd(raw_child);
        let cst = fstat_fd(child.as_raw_fd()).map_err(|e| e.to_string())?;
        if !is_mode_dir(cst.st_mode) || !is_trusted_ancestor(&cst) {
            return Err(format!(
                "unsafe ancestor {name:?}; choose a root under trusted directories"
            ));
        }
        fd = child;
    }

    Ok(fd)
}

#[cfg(unix)]
fn open_trusted_root(
    root: &Path,
    create: bool,
    shared_sticky: bool,
) -> Result<OwnedFd, String> {
    if root
        .components()
        .any(|c| matches!(c, Component::ParentDir))
    {
        return Err(format!(
            "parent traversal is not supported in lock root: {}",
            root.display()
        ));
    }
    let name = root
        .file_name()
        .and_then(|s| s.to_str())
        .filter(|s| !s.is_empty())
        .ok_or_else(|| format!("empty lock root not supported: {}", root.display()))?;
    let parent = root
        .parent()
        .filter(|p| !p.as_os_str().is_empty())
        .unwrap_or_else(|| Path::new("/"));
    let parent_fd = open_ancestors(parent, create)?;
    let cname = cstr(name)?;
    let mut raw_root = unsafe { libc::openat(parent_fd.as_raw_fd(), cname.as_ptr(), dir_open_flags()) };
    if raw_root < 0 {
        let err = std::io::Error::last_os_error();
        if err.raw_os_error() != Some(libc::ENOENT) || !create {
            return Err(format!("cannot open lock root {}: {err}", root.display()));
        }
        if unsafe { libc::mkdirat(parent_fd.as_raw_fd(), cname.as_ptr(), 0o755) } != 0 {
            let mk_err = std::io::Error::last_os_error();
            if mk_err.raw_os_error() != Some(libc::EEXIST) {
                return Err(format!("cannot create lock root {}: {mk_err}", root.display()));
            }
        }
        raw_root = unsafe { libc::openat(parent_fd.as_raw_fd(), cname.as_ptr(), dir_open_flags()) };
        if raw_root < 0 {
            return Err(format!(
                "cannot open lock root {}: {}",
                root.display(),
                std::io::Error::last_os_error()
            ));
        }
    }
    let root_fd = OwnedFd(raw_root);
    let st = fstat_fd(root_fd.as_raw_fd()).map_err(|e| e.to_string())?;
    if !is_mode_dir(st.st_mode) {
        return Err(format!("{}: not a directory", root.display()));
    }
    let euid = unsafe { libc::geteuid() };
    if shared_sticky {
        if st.st_uid == euid {
            if create && (st.st_mode & 0o7777) != 0o1777 {
                if unsafe { libc::fchmod(root_fd.as_raw_fd(), 0o1777) } != 0 {
                    return Err(format!(
                        "cannot set 1777 on {}: {}",
                        root.display(),
                        std::io::Error::last_os_error()
                    ));
                }
            } else if !create && (st.st_mode & 0o022) != 0 && (st.st_mode & libc::S_ISVTX) == 0 {
                return Err(format!(
                    "{}: writable lock root lacks sticky bit",
                    root.display()
                ));
            }
        } else if (st.st_mode & 0o1777) != 0o1777 {
            return Err(format!(
                "{}: foreign lock root must be shared sticky (1777)",
                root.display()
            ));
        }
    } else if st.st_uid != euid || (st.st_mode & 0o022) != 0 {
        return Err(format!(
            "{}: private root must be owned by current user without group/other write",
            root.display()
        ));
    }
    Ok(root_fd)
}

#[cfg(unix)]
fn open_sub_dir(
    root_fd: RawFd,
    name: &str,
    create: bool,
    shared_sticky: bool,
) -> Result<OwnedFd, String> {
    if name.contains('/') || name.is_empty() || name == "." || name == ".." {
        return Err(format!("invalid subdirectory name: {name:?}"));
    }
    let cname = cstr(name)?;
    let mut raw_fd = unsafe { libc::openat(root_fd, cname.as_ptr(), dir_open_flags()) };
    if raw_fd < 0 {
        let err = std::io::Error::last_os_error();
        if err.raw_os_error() != Some(libc::ENOENT) || !create {
            return Err(format!("cannot open lock subdir {name:?}: {err}"));
        }
        if unsafe { libc::mkdirat(root_fd, cname.as_ptr(), 0o755) } != 0 {
            let mk_err = std::io::Error::last_os_error();
            if mk_err.raw_os_error() != Some(libc::EEXIST) {
                return Err(format!("cannot create lock subdir {name:?}: {mk_err}"));
            }
        }
        raw_fd = unsafe { libc::openat(root_fd, cname.as_ptr(), dir_open_flags()) };
        if raw_fd < 0 {
            return Err(format!(
                "cannot open lock subdir {name:?}: {}",
                std::io::Error::last_os_error()
            ));
        }
    }
    let fd = OwnedFd(raw_fd);
    let st = fstat_fd(fd.as_raw_fd()).map_err(|e| e.to_string())?;
    if !is_mode_dir(st.st_mode) {
        return Err(format!("{name}: not a directory"));
    }
    let euid = unsafe { libc::geteuid() };
    if shared_sticky {
        if st.st_uid == euid {
            if create && (st.st_mode & 0o7777) != 0o1777 {
                let _ = unsafe { libc::fchmod(fd.as_raw_fd(), 0o1777) };
            } else if !create && (st.st_mode & 0o022) != 0 && (st.st_mode & libc::S_ISVTX) == 0 {
                return Err(format!("{name}: writable subdir lacks sticky bit"));
            }
        } else if (st.st_mode & 0o1777) != 0o1777 {
            return Err(format!("{name}: foreign subdir is not sticky (1777)"));
        }
    }
    Ok(fd)
}

#[cfg(unix)]
fn open_safe_regular(
    dir_fd: RawFd,
    name: &str,
    flags: libc::c_int,
    mode: libc::mode_t,
    single_link: bool,
) -> Result<OwnedFd, std::io::Error> {
    if name.contains('/') || name.is_empty() || name == "." || name == ".." {
        return Err(std::io::Error::new(
            std::io::ErrorKind::InvalidInput,
            format!("invalid entry name: {name:?}"),
        ));
    }
    let cname = CString::new(name.as_bytes()).map_err(|_| {
        std::io::Error::new(std::io::ErrorKind::InvalidInput, "entry name contains NUL")
    })?;
    let all_flags = flags | libc::O_NOFOLLOW | libc::O_NONBLOCK | libc::O_CLOEXEC;
    let raw = unsafe { libc::openat(dir_fd, cname.as_ptr(), all_flags, mode as libc::c_uint) };
    if raw < 0 {
        return Err(std::io::Error::last_os_error());
    }
    let fd = OwnedFd(raw);
    let st = fstat_fd(fd.as_raw_fd())?;
    if !is_mode_reg(st.st_mode) {
        return Err(std::io::Error::new(
            std::io::ErrorKind::InvalidData,
            format!("{name}: not a regular file"),
        ));
    }
    if single_link && st.st_nlink != 1 {
        return Err(std::io::Error::new(
            std::io::ErrorKind::InvalidData,
            format!("{name}: hard-linked file refused (nlink={})", st.st_nlink),
        ));
    }
    Ok(fd)
}

#[cfg(unix)]
fn open_flock_file(
    dir_fd: RawFd,
    name: &str,
    mode: libc::mode_t,
) -> Result<(OwnedFd, bool), String> {
    let euid = unsafe { libc::geteuid() };
    for attempt in 0..4 {
        match open_safe_regular(
            dir_fd,
            name,
            libc::O_RDWR | libc::O_CREAT | libc::O_EXCL,
            mode,
            true,
        ) {
            Ok(fd) => {
                let _ = unsafe { libc::fchmod(fd.as_raw_fd(), mode) };
                return Ok((fd, true));
            }
            Err(err) if err.raw_os_error() == Some(libc::EEXIST) => {}
            Err(err) => return Err(format!("cannot create lock file {name}: {err}")),
        }

        match open_safe_regular(dir_fd, name, libc::O_RDWR, mode, true) {
            Ok(fd) => {
                if let Ok(st) = fstat_fd(fd.as_raw_fd()) {
                    if st.st_uid == euid && (st.st_mode & 0o777) != mode {
                        let _ = unsafe { libc::fchmod(fd.as_raw_fd(), mode) };
                    }
                }
                return Ok((fd, true));
            }
            Err(err) if err.raw_os_error() == Some(libc::ENOENT) && attempt < 3 => continue,
            Err(err)
                if err.raw_os_error() == Some(libc::EACCES)
                    || err.raw_os_error() == Some(libc::EPERM) =>
            {
                let fd = open_safe_regular(dir_fd, name, libc::O_RDONLY, 0, false)
                    .map_err(|e| format!("cannot open lock file {name} read-only: {e}"))?;
                return Ok((fd, false));
            }
            Err(err) => return Err(format!("cannot open lock file {name}: {err}")),
        }
    }
    Err(format!("lock file {name} vanished concurrently"))
}

#[cfg(unix)]
fn flock_nb(fd: RawFd, op: libc::c_int) -> Result<bool, String> {
    let rc = unsafe { libc::flock(fd, op | libc::LOCK_NB) };
    if rc == 0 {
        return Ok(true);
    }
    let err = std::io::Error::last_os_error();
    if err.raw_os_error() == Some(libc::EWOULDBLOCK) || err.raw_os_error() == Some(libc::EAGAIN) {
        return Ok(false);
    }
    Err(format!("flock failed: {err}"))
}

#[cfg(unix)]
fn read_safe_entry(dir_fd: RawFd, name: &str, limit: usize) -> Result<String, std::io::Error> {
    let fd = open_safe_regular(dir_fd, name, libc::O_RDONLY, 0, false)?;
    let mut buf = vec![0u8; limit];
    let n = unsafe { libc::read(fd.as_raw_fd(), buf.as_mut_ptr() as *mut libc::c_void, limit) };
    if n < 0 {
        return Err(std::io::Error::last_os_error());
    }
    Ok(clean_text(&buf[..n as usize], limit))
}

#[cfg(unix)]
fn write_all_fd(fd: RawFd, data: &[u8]) -> Result<(), std::io::Error> {
    let mut off = 0usize;
    while off < data.len() {
        let n = unsafe {
            libc::write(
                fd,
                data[off..].as_ptr() as *const libc::c_void,
                data.len() - off,
            )
        };
        if n < 0 {
            let err = std::io::Error::last_os_error();
            if err.kind() == std::io::ErrorKind::Interrupted {
                continue;
            }
            return Err(err);
        }
        off += n as usize;
    }
    Ok(())
}

#[cfg(unix)]
fn write_atomic_entry(
    dir_fd: RawFd,
    name: &str,
    text: &str,
    mode: libc::mode_t,
) -> Result<(), String> {
    let nonce = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_nanos())
        .unwrap_or(0);
    let tmp = format!(".{name}.{}.{nonce:x}.tmp", std::process::id());
    let ctmp = cstr(&tmp)?;
    let cname = cstr(name)?;
    let raw = unsafe {
        libc::openat(
            dir_fd,
            ctmp.as_ptr(),
            libc::O_WRONLY | libc::O_CREAT | libc::O_EXCL | libc::O_NOFOLLOW | libc::O_CLOEXEC,
            mode as libc::c_uint,
        )
    };
    if raw < 0 {
        return Err(format!(
            "cannot write atomic entry {name}: {}",
            std::io::Error::last_os_error()
        ));
    }
    let fd = OwnedFd(raw);
    let _ = unsafe { libc::fchmod(fd.as_raw_fd(), mode) };
    if let Err(err) = write_all_fd(fd.as_raw_fd(), text.as_bytes()) {
        unsafe { libc::unlinkat(dir_fd, ctmp.as_ptr(), 0) };
        return Err(format!("cannot write {name}: {err}"));
    }
    drop(fd);
    if unsafe { libc::renameat(dir_fd, ctmp.as_ptr(), dir_fd, cname.as_ptr()) } != 0 {
        let err = std::io::Error::last_os_error();
        unsafe { libc::unlinkat(dir_fd, ctmp.as_ptr(), 0) };
        return Err(format!("cannot rename {name}: {err}"));
    }
    Ok(())
}

#[cfg(unix)]
fn list_dir_fd(dir_fd: RawFd) -> Result<Vec<String>, String> {
    let cname = cstr(".")?;
    let raw = unsafe { libc::openat(dir_fd, cname.as_ptr(), dir_open_flags()) };
    if raw < 0 {
        return Err(format!(
            "cannot open directory for listing: {}",
            std::io::Error::last_os_error()
        ));
    }
    let dir_ptr = unsafe { libc::fdopendir(raw) };
    if dir_ptr.is_null() {
        unsafe { libc::close(raw) };
        return Err(format!(
            "fdopendir failed: {}",
            std::io::Error::last_os_error()
        ));
    }
    let mut names = Vec::new();
    loop {
        let ent = unsafe { libc::readdir(dir_ptr) };
        if ent.is_null() {
            break;
        }
        let name_c = unsafe { std::ffi::CStr::from_ptr((*ent).d_name.as_ptr()) };
        let name = name_c.to_string_lossy().into_owned();
        if name != "." && name != ".." {
            names.push(name);
        }
    }
    unsafe {
        libc::closedir(dir_ptr);
    }
    names.sort();
    Ok(names)
}

#[cfg(unix)]
struct QueueTicket {
    queue_fd: OwnedFd,
    fd: Option<OwnedFd>,
    name: Option<String>,
}

#[cfg(unix)]
impl QueueTicket {
    fn create(queue_fd: OwnedFd, exclusive: bool) -> Result<Self, String> {
        let suffix = if exclusive { "ex" } else { "sh" };
        let pid = std::process::id();
        for attempt in 0..8u64 {
            let ns = SystemTime::now()
                .duration_since(UNIX_EPOCH)
                .map(|d| d.as_nanos())
                .unwrap_or(0)
                + attempt as u128;
            let name = format!("{ns:020}.{pid}.{suffix}");
            let tmp = format!(".{name}.{attempt:x}.tmp");
            let ctmp = cstr(&tmp)?;
            let cname = cstr(&name)?;
            let raw = unsafe {
                libc::openat(
                    queue_fd.as_raw_fd(),
                    ctmp.as_ptr(),
                    libc::O_RDWR
                        | libc::O_CREAT
                        | libc::O_EXCL
                        | libc::O_NOFOLLOW
                        | libc::O_CLOEXEC,
                    0o666 as libc::c_uint,
                )
            };
            if raw < 0 {
                let err = std::io::Error::last_os_error();
                if err.raw_os_error() == Some(libc::EEXIST) {
                    continue;
                }
                return Err(format!("cannot create queue ticket: {err}"));
            }
            let fd = OwnedFd(raw);
            let _ = unsafe { libc::fchmod(fd.as_raw_fd(), 0o666) };
            if unsafe { libc::flock(fd.as_raw_fd(), libc::LOCK_EX) } != 0 {
                let err = std::io::Error::last_os_error();
                unsafe { libc::unlinkat(queue_fd.as_raw_fd(), ctmp.as_ptr(), 0) };
                return Err(format!("cannot lock queue ticket: {err}"));
            }
            if unsafe {
                libc::renameat(
                    queue_fd.as_raw_fd(),
                    ctmp.as_ptr(),
                    queue_fd.as_raw_fd(),
                    cname.as_ptr(),
                )
            } != 0
            {
                let err = std::io::Error::last_os_error();
                unsafe { libc::unlinkat(queue_fd.as_raw_fd(), ctmp.as_ptr(), 0) };
                if err.raw_os_error() == Some(libc::EEXIST) {
                    continue;
                }
                return Err(format!("cannot publish queue ticket: {err}"));
            }
            return Ok(Self {
                queue_fd,
                fd: Some(fd),
                name: Some(name),
            });
        }
        Err("could not allocate unique FIFO queue ticket".into())
    }

    fn ticket_live(&self, name: &str) -> bool {
        let Ok(pfd) = open_safe_regular(self.queue_fd.as_raw_fd(), name, libc::O_RDONLY, 0, false)
        else {
            return false;
        };
        match flock_nb(pfd.as_raw_fd(), libc::LOCK_EX) {
            Ok(false) => true,
            Ok(true) => {
                if let Ok(cname) = cstr(name) {
                    unsafe { libc::unlinkat(self.queue_fd.as_raw_fd(), cname.as_ptr(), 0) };
                }
                false
            }
            Err(_) => false,
        }
    }

    fn can_attempt_now(&self) -> bool {
        let Some(my_name) = self.name.as_deref() else {
            return true;
        };
        let Ok(names) = list_dir_fd(self.queue_fd.as_raw_fd()) else {
            return true;
        };
        for name in names {
            if name.starts_with('.') {
                continue;
            }
            if name.as_str() >= my_name {
                return true;
            }
            if self.ticket_live(&name) {
                return false;
            }
        }
        true
    }
}

#[cfg(unix)]
impl Drop for QueueTicket {
    fn drop(&mut self) {
        if let Some(name) = self.name.take() {
            if let Ok(cname) = cstr(&name) {
                unsafe { libc::unlinkat(self.queue_fd.as_raw_fd(), cname.as_ptr(), 0) };
            }
        }
        self.fd.take();
    }
}

#[cfg(unix)]
fn check_legacy_boot_lock_live(legacy_root: &Path) -> Option<String> {
    if legacy_root
        .components()
        .any(|c| matches!(c, Component::ParentDir))
    {
        return None;
    }
    let name = legacy_root.file_name()?.to_str()?;
    let parent = legacy_root.parent()?;
    let parent_fd = open_ancestors(parent, false).ok()?;
    let cname = cstr(name).ok()?;
    let raw = unsafe { libc::openat(parent_fd.as_raw_fd(), cname.as_ptr(), dir_open_flags()) };
    if raw < 0 {
        return None;
    }
    let dir_fd = OwnedFd(raw);
    let st = fstat_fd(dir_fd.as_raw_fd()).ok()?;
    if !is_mode_dir(st.st_mode) {
        return None;
    }
    let text = read_safe_entry(dir_fd.as_raw_fd(), "owner", MAX_TEXT_BYTES).ok()?;
    let mut mode = "";
    let mut pid_s = "";
    let mut purpose = "?";
    for line in text.lines() {
        if let Some((k, v)) = line.split_once('=') {
            match k.trim() {
                "mode" => mode = v.trim(),
                "pid" => pid_s = v.trim(),
                "purpose" => purpose = v.trim(),
                _ => {}
            }
        }
    }
    if mode != "exclusive" {
        return None;
    }
    let pid: libc::pid_t = pid_s.parse().ok()?;
    if pid <= 0 {
        return None;
    }
    let alive = unsafe { libc::kill(pid, 0) } == 0
        || std::io::Error::last_os_error().raw_os_error() == Some(libc::EPERM);
    if alive && pid as u32 != std::process::id() {
        return Some(format!(
            "legacy {} pid={pid} purpose={purpose}",
            legacy_root.display()
        ));
    }
    None
}

/// Validate a file path via `#3021` `O_NOFOLLOW | O_NONBLOCK` regular-file check.
#[cfg(all(unix, test))]
pub fn open_hardened_regular_file(path: &Path) -> Result<std::fs::File, String> {
    use std::os::unix::io::FromRawFd;
    let abs = if path.is_absolute() {
        path.to_path_buf()
    } else {
        std::env::current_dir()
            .map_err(|e| e.to_string())?
            .join(path)
    };
    let c = cpath(&abs)?;
    let raw = unsafe {
        libc::open(
            c.as_ptr(),
            libc::O_RDONLY | libc::O_NOFOLLOW | libc::O_NONBLOCK | libc::O_CLOEXEC,
        )
    };
    if raw < 0 {
        return Err(format!(
            "cannot safely open {}: {}",
            path.display(),
            std::io::Error::last_os_error()
        ));
    }
    let st = match fstat_fd(raw) {
        Ok(s) => s,
        Err(e) => {
            unsafe { libc::close(raw) };
            return Err(e.to_string());
        }
    };
    if !is_mode_reg(st.st_mode) {
        unsafe { libc::close(raw) };
        return Err(format!("{}: not a regular file", path.display()));
    }
    Ok(unsafe { std::fs::File::from_raw_fd(raw) })
}

impl BootFlockLease {
    /// Acquire a boot admission lease matching `SheepShaver/tools/ns_flock.py`'s `FlockPool`.
    ///
    /// When `no_token` is true (`NS_SHEEP_BOOT_NO_TOKEN=1` default for end-user
    /// `SheepStation.app` GUI launches) and `exclusive` is false, returns an uncapped
    /// lease immediately without occupying a `/tmp/ns-boot-flock` slot.
    pub fn acquire(
        lock_dir: Option<&Path>,
        max_slots: usize,
        exclusive: bool,
        no_token: bool,
    ) -> Result<Self, String> {
        Self::acquire_with_wait(lock_dir, max_slots, exclusive, no_token, Duration::ZERO)
    }

    pub fn acquire_with_wait(
        lock_dir: Option<&Path>,
        max_slots: usize,
        exclusive: bool,
        no_token: bool,
        wait: Duration,
    ) -> Result<Self, String> {
        let dir = lock_dir
            .map(PathBuf::from)
            .unwrap_or_else(|| boot_flock_root(None));

        if no_token && !exclusive {
            return Ok(Self {
                uncapped: true,
                exclusive: false,
                lock_dir: dir,
                slot_index: None,
                owner_pid: std::process::id(),
                handed_to_child: AtomicBool::new(false),
                #[cfg(unix)]
                root_inode: None,
                #[cfg(unix)]
                root_fd: None,
                #[cfg(unix)]
                holders_fd: None,
                #[cfg(unix)]
                main_fd: None,
                #[cfg(unix)]
                slot_fd: None,
                #[cfg(unix)]
                holder_fd: None,
            });
        }

        #[cfg(not(unix))]
        {
            let _ = (max_slots, wait);
            return Ok(Self {
                uncapped: false,
                exclusive,
                lock_dir: dir,
                slot_index: (!exclusive).then_some(0),
                owner_pid: std::process::id(),
                handed_to_child: AtomicBool::new(false),
            });
        }

        #[cfg(unix)]
        {
            let cap = if exclusive { 1 } else { max_slots.max(1) };
            let root_fd = open_trusted_root(&dir, true, true)?;
            let root_st = fstat_fd(root_fd.as_raw_fd()).map_err(|e| e.to_string())?;
            let root_inode = (root_st.st_dev as u64, root_st.st_ino as u64);
            let queue_fd = open_sub_dir(root_fd.as_raw_fd(), "queue", true, true)?;
            let holders_fd = open_sub_dir(root_fd.as_raw_fd(), "holders", true, true)?;
            let shared_fd = open_sub_dir(root_fd.as_raw_fd(), "shared", true, true)?;
            let (main_fd, _) = open_flock_file(root_fd.as_raw_fd(), "lock", 0o666)?;

            let ticket = QueueTicket::create(queue_fd, exclusive)?;
            let deadline = std::time::Instant::now().checked_add(wait);
            let legacy_root = Path::new("/tmp/ns-boot-lock");

            loop {
                let legacy_held = check_legacy_boot_lock_live(legacy_root);
                if legacy_held.is_none() && ticket.can_attempt_now() {
                    if exclusive {
                        if flock_nb(main_fd.as_raw_fd(), libc::LOCK_EX)? {
                            drop(ticket);
                            let owner_pid = std::process::id();
                            let holder_fd = acquire_shared_holder(
                                root_inode,
                                root_fd.as_raw_fd(),
                                holders_fd.as_raw_fd(),
                                owner_pid,
                                true,
                                cap,
                                None,
                            )?;
                            return Ok(Self {
                                uncapped: false,
                                exclusive: true,
                                lock_dir: dir,
                                slot_index: None,
                                owner_pid,
                                handed_to_child: AtomicBool::new(false),
                                root_inode: Some(root_inode),
                                root_fd: Some(root_fd),
                                holders_fd: Some(holders_fd),
                                main_fd: Some(main_fd),
                                slot_fd: None,
                                holder_fd,
                            });
                        }
                    } else {
                        for k in 0..cap {
                            let Ok((sfd, _)) = open_flock_file(
                                shared_fd.as_raw_fd(),
                                &format!("slot.{k}"),
                                0o666,
                            ) else {
                                continue;
                            };
                            if !flock_nb(sfd.as_raw_fd(), libc::LOCK_EX)? {
                                continue;
                            }
                            if flock_nb(main_fd.as_raw_fd(), libc::LOCK_SH)? {
                                drop(ticket);
                                let owner_pid = std::process::id();
                                let holder_fd = acquire_shared_holder(
                                    root_inode,
                                    root_fd.as_raw_fd(),
                                    holders_fd.as_raw_fd(),
                                    owner_pid,
                                    false,
                                    cap,
                                    Some(k),
                                )?;
                                return Ok(Self {
                                    uncapped: false,
                                    exclusive: false,
                                    lock_dir: dir,
                                    slot_index: Some(k),
                                    owner_pid,
                                    handed_to_child: AtomicBool::new(false),
                                    root_inode: Some(root_inode),
                                    root_fd: Some(root_fd),
                                    holders_fd: Some(holders_fd),
                                    main_fd: Some(main_fd),
                                    slot_fd: Some(sfd),
                                    holder_fd,
                                });
                            }
                            // Exclusive lock owns main_fd right now; release slot.k and stop trying slots.
                            drop(sfd);
                            break;
                        }
                    }
                }

                let now = std::time::Instant::now();
                let remaining = match deadline {
                    Some(d) if now >= d => {
                        drop(ticket);
                        if let Some(leg) = legacy_held {
                            return Err(format!(
                                "Boot admission busy in {}: {leg}",
                                dir.display()
                            ));
                        }
                        return Err(format!(
                            "Boot admission limit reached ({cap} concurrent slots / exclusive busy in {})",
                            dir.display()
                        ));
                    }
                    Some(d) => d.saturating_duration_since(now),
                    None => Duration::from_millis(50),
                };
                std::thread::sleep(remaining.min(Duration::from_millis(50)));
            }
        }
    }

    pub fn acquire_for_app(
        env_vars: Option<&HashMap<String, String>>,
    ) -> Result<Self, String> {
        let env_val = env_vars
            .and_then(|m| m.get(UNLOCKED_BOOT_ENV.0))
            .cloned()
            .or_else(|| std::env::var(UNLOCKED_BOOT_ENV.0).ok());
        // SheepStation.app launches default to uncapped (NS_SHEEP_BOOT_NO_TOKEN=1) unless
        // explicitly opted into token pooling (`=0`).
        let no_token = env_val.as_deref() != Some("0");
        let root = boot_flock_root(env_vars);
        let max_slots = env_vars
            .and_then(|m| m.get("NS_BOOT_MAX_CONCURRENT"))
            .and_then(|v| v.parse::<usize>().ok())
            .or_else(|| {
                std::env::var("NS_BOOT_MAX_CONCURRENT")
                    .ok()
                    .and_then(|v| v.parse::<usize>().ok())
            })
            .unwrap_or(DEFAULT_MAX_CONCURRENT);
        let wait = if no_token {
            Duration::ZERO
        } else {
            app_pool_wait_duration(env_vars)
        };
        Self::acquire_with_wait(Some(&root), max_slots, false, no_token, wait)
    }

    #[cfg(unix)]
    pub fn raw_fds(&self) -> Vec<RawFd> {
        let mut fds = Vec::new();
        if let Some(ref fd) = self.main_fd {
            fds.push(fd.as_raw_fd());
        }
        if let Some(ref fd) = self.slot_fd {
            fds.push(fd.as_raw_fd());
        }
        if let Some(ref fd) = self.holder_fd {
            fds.push(fd.as_raw_fd());
        }
        fds
    }

    /// Forward held flock file descriptors directly into `cmd`'s child process so the
    /// emulator retains the admission lock across exec (zero intermediate shell wrappers).
    ///
    /// Note: callers MUST invoke `commit_inherited()` only after `cmd.spawn()` succeeds so
    /// that a failed spawn (or pre-spawn error) still cleans up `holders/<pid>` and `owner`.
    pub fn inherit_for_command(&self, cmd: &mut Command) -> Result<(), String> {
        #[cfg(unix)]
        {
            use std::os::unix::process::CommandExt;
            let fds = self.raw_fds();
            if fds.is_empty() {
                return Ok(());
            }
            // SAFETY: only async-signal-safe fcntl(F_GETFD/F_SETFD) calls run in pre_exec.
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

    /// Record that `Command::spawn()` succeeded and the child process now owns the
    /// inherited lock descriptors. `Drop` still decides from live kernel `LOCK_SH` custody on
    /// `holders/<pid>`, never from this marker. The marker only tells `Drop` that a shared
    /// lock it finds is expected, so a normal launch does not wait `UNCOMMITTED_RELEASE_WAIT`.
    pub fn commit_inherited(&self) {
        self.handed_to_child.store(true, Ordering::Relaxed);
    }
}

#[cfg(unix)]
fn build_holder_record(
    owner_pid: u32,
    exclusive: bool,
    cap: usize,
    slot_index: Option<usize>,
) -> String {
    let now_s = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_secs())
        .unwrap_or(0);
    let cwd = std::env::current_dir()
        .map(|p| p.to_string_lossy().into_owned())
        .unwrap_or_default();
    let cwd_clean = clean_text(cwd.as_bytes(), 500).replace('\n', " ");
    let mode_str = if exclusive { "exclusive" } else { "shared" };
    let mut lines = vec![
        format!("pid={owner_pid}"),
        format!("holder_pid={owner_pid}"),
        "tier=app".to_string(),
        "reason=SheepStation launch".to_string(),
        "purpose=SheepStation launch".to_string(),
        format!("cwd={cwd_clean}"),
        format!("started_epoch={now_s}"),
        format!("mode={mode_str}"),
        format!("cap={cap}"),
    ];
    if let Some(slot) = slot_index {
        lines.push(format!("slot={slot}"));
    }
    lines.join("\n") + "\n"
}

#[cfg(unix)]
fn acquire_shared_holder(
    root_inode: (u64, u64),
    root_fd: RawFd,
    holders_fd: RawFd,
    owner_pid: u32,
    exclusive: bool,
    cap: usize,
    slot_index: Option<usize>,
) -> Result<Option<Arc<OwnedFd>>, String> {
    let mut map = active_holders().lock().unwrap_or_else(|e| e.into_inner());
    if let Some(entry) = map.get_mut(&root_inode) {
        if entry.active_in_process > 0 {
            entry.active_in_process += 1;
            return Ok(entry.holder_fd.clone());
        }
    }

    let pid_name = owner_pid.to_string();
    let mut existing_holder_fd: Option<OwnedFd> = None;
    let mut external_locked = false;
    for retry in 0..2 {
        match open_safe_regular(holders_fd, &pid_name, libc::O_RDONLY, 0, true) {
            Ok(fd) => match flock_nb(fd.as_raw_fd(), libc::LOCK_EX) {
                Ok(true) => {
                    // Unlocked dead-holder residue: drop probe and replace cleanly below.
                    drop(fd);
                    break;
                }
                Ok(false) => {
                    // Live flock exists on holders/<pid>. Re-lock with LOCK_SH on the same
                    // inode so any inherited child's holder_fd stays attached to holders/<pid>.
                    if matches!(flock_nb(fd.as_raw_fd(), libc::LOCK_SH), Ok(true)) {
                        existing_holder_fd = Some(fd);
                        break;
                    }
                    // LOCK_EX is held externally (or transiently by holder_entry_live).
                    drop(fd);
                    if retry == 0 {
                        std::thread::sleep(Duration::from_millis(1));
                        continue;
                    }
                    external_locked = true;
                    break;
                }
                Err(_) => {
                    drop(fd);
                    break;
                }
            },
            Err(_) => break,
        }
    }

    let holder_fd = if let Some(fd) = existing_holder_fd {
        let record = build_holder_record(owner_pid, exclusive, cap, slot_index);
        let _ = write_atomic_entry(root_fd, "owner", &record, 0o644);
        Some(Arc::new(fd))
    } else if external_locked {
        None
    } else {
        publish_holder(
            root_fd,
            holders_fd,
            owner_pid,
            exclusive,
            cap,
            slot_index,
        )?
        .map(Arc::new)
    };

    map.insert(
        root_inode,
        ActiveHolderState {
            active_in_process: 1,
            holder_fd: holder_fd.clone(),
        },
    );
    Ok(holder_fd)
}

#[cfg(unix)]
fn publish_holder(
    root_fd: RawFd,
    holders_fd: RawFd,
    owner_pid: u32,
    exclusive: bool,
    cap: usize,
    slot_index: Option<usize>,
) -> Result<Option<OwnedFd>, String> {
    let record = build_holder_record(owner_pid, exclusive, cap, slot_index);

    let nonce = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_nanos())
        .unwrap_or(0);
    let tmp = format!(".{owner_pid}.{nonce:x}.tmp");
    let pid_name = owner_pid.to_string();
    let ctmp = cstr(&tmp)?;
    let cpid = cstr(&pid_name)?;

    let raw = unsafe {
        libc::openat(
            holders_fd,
            ctmp.as_ptr(),
            libc::O_RDWR | libc::O_CREAT | libc::O_EXCL | libc::O_NOFOLLOW | libc::O_CLOEXEC,
            0o644 as libc::c_uint,
        )
    };
    let mut holder_fd = None;
    if raw >= 0 {
        let fd = OwnedFd(raw);
        let _ = unsafe { libc::fchmod(fd.as_raw_fd(), 0o644) };
        if write_all_fd(fd.as_raw_fd(), record.as_bytes()).is_ok()
            && unsafe { libc::flock(fd.as_raw_fd(), libc::LOCK_SH) } == 0
            && unsafe { libc::renameat(holders_fd, ctmp.as_ptr(), holders_fd, cpid.as_ptr()) } == 0
        {
            holder_fd = Some(fd);
        } else {
            unsafe { libc::unlinkat(holders_fd, ctmp.as_ptr(), 0) };
        }
    }
    let _ = write_atomic_entry(root_fd, "owner", &record, 0o644);
    Ok(holder_fd)
}

impl Drop for BootFlockLease {
    fn drop(&mut self) {
        #[cfg(unix)]
        {
            if !self.uncapped {
                let mut map = active_holders().lock().unwrap_or_else(|e| e.into_inner());
                let check_unlink = if let Some(key) = self.root_inode {
                    if let Some(entry) = map.get_mut(&key) {
                        entry.active_in_process = entry.active_in_process.saturating_sub(1);
                        if entry.active_in_process == 0 {
                            map.remove(&key);
                            true
                        } else {
                            false
                        }
                    } else {
                        true
                    }
                } else {
                    true
                };

                // Release this lease's holder_fd before probing under `active_holders()` so
                // inherited child FDs (and only those) keep `holders/<pid>` locked.
                self.holder_fd.take();

                if check_unlink {
                    let pid_name = self.owner_pid.to_string();
                    let mut should_unlink = true;
                    if let Some(ref hfd) = self.holders_fd {
                        let release_deadline = Instant::now()
                            + if self.handed_to_child.load(Ordering::Relaxed) {
                                Duration::ZERO
                            } else {
                                UNCOMMITTED_RELEASE_WAIT
                            };
                        let mut probe_retried = false;
                        loop {
                            match open_safe_regular(
                                hfd.as_raw_fd(),
                                &pid_name,
                                libc::O_RDONLY,
                                0,
                                false,
                            ) {
                                Ok(probe_fd) => {
                                    match flock_nb(probe_fd.as_raw_fd(), libc::LOCK_EX) {
                                        Ok(true) => {
                                            should_unlink = true;
                                            break;
                                        }
                                        Ok(false) => {
                                            if matches!(
                                                flock_nb(probe_fd.as_raw_fd(), libc::LOCK_SH),
                                                Ok(true)
                                            ) {
                                                drop(probe_fd);
                                                if Instant::now() < release_deadline {
                                                    std::thread::sleep(Duration::from_millis(1));
                                                    continue;
                                                }
                                                should_unlink = false;
                                                break;
                                            }
                                            drop(probe_fd);
                                            if !probe_retried {
                                                probe_retried = true;
                                                std::thread::sleep(Duration::from_millis(1));
                                                continue;
                                            }
                                            should_unlink = false;
                                            break;
                                        }
                                        Err(_) => {
                                            should_unlink = false;
                                            break;
                                        }
                                    }
                                }
                                Err(err) if err.raw_os_error() == Some(libc::ENOENT) => {
                                    should_unlink = true;
                                    break;
                                }
                                Err(_) => {
                                    should_unlink = false;
                                    break;
                                }
                            }
                        }
                    }

                    if should_unlink {
                        if let Some(ref hfd) = self.holders_fd {
                            if let Ok(cname) = cstr(&pid_name) {
                                unsafe { libc::unlinkat(hfd.as_raw_fd(), cname.as_ptr(), 0) };
                            }
                        }
                        if let Some(ref rfd) = self.root_fd {
                            if let Ok(text) =
                                read_safe_entry(rfd.as_raw_fd(), "owner", MAX_TEXT_BYTES)
                            {
                                if text.contains(&format!("pid={}\n", self.owner_pid)) {
                                    if let Ok(cowner) = cstr("owner") {
                                        unsafe {
                                            libc::unlinkat(rfd.as_raw_fd(), cowner.as_ptr(), 0)
                                        };
                                    }
                                }
                            }
                        }
                    }
                }
                drop(map);
            }
            // Drop FDs cleanly if not already handed across exec.
            self.holder_fd.take();
            self.slot_fd.take();
            self.main_fd.take();
            self.holders_fd.take();
            self.root_fd.take();
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[cfg(unix)]
    fn flock_test_lock() -> &'static std::sync::RwLock<()> {
        static LOCK: OnceLock<std::sync::RwLock<()>> = OnceLock::new();
        LOCK.get_or_init(|| std::sync::RwLock::new(()))
    }

    #[cfg(unix)]
    fn flock_read_guard() -> std::sync::RwLockReadGuard<'static, ()> {
        flock_test_lock().read().unwrap_or_else(|e| e.into_inner())
    }

    #[cfg(unix)]
    fn flock_write_guard() -> std::sync::RwLockWriteGuard<'static, ()> {
        flock_test_lock().write().unwrap_or_else(|e| e.into_inner())
    }

    #[test]
    fn uncapped_app_boot_bypasses_token_pool() {
        let dir = std::env::temp_dir().join(format!("ss-flock-uncapped-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        let lease = BootFlockLease::acquire(Some(&dir), 1, false, true).unwrap();
        assert!(lease.uncapped);
        assert!(!dir.exists());
    }

    #[test]
    fn default_max_concurrent_and_root_resolution_match_python_contract() {
        assert_eq!(DEFAULT_MAX_CONCURRENT, 6);
        let env = HashMap::from([
            ("NS_BOOT_SHARED_ROOT".to_string(), "/tmp/shared-fallback".to_string()),
            ("NS_HOST_EXCLUSIVE_ROOT".to_string(), "/tmp/excl-fallback".to_string()),
        ]);
        assert_eq!(boot_flock_root(Some(&env)), PathBuf::from("/tmp/shared-fallback"));
        let mut with_primary = env.clone();
        with_primary.insert("NS_BOOT_FLOCK_ROOT".into(), "/tmp/primary-flock".into());
        assert_eq!(
            boot_flock_root(Some(&with_primary)),
            PathBuf::from("/tmp/primary-flock")
        );
    }

    #[cfg(unix)]
    #[test]
    fn token_pool_enforces_concurrency_cap_and_exclusive_lock() {
        let _guard = flock_read_guard();
        let dir = std::env::temp_dir().join(format!(
            "ss-flock-cap-{}-{}",
            std::process::id(),
            SystemTime::now()
                .duration_since(UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        let _ = std::fs::remove_dir_all(&dir);
        let l1 = BootFlockLease::acquire(Some(&dir), 2, false, false).unwrap();
        let l2 = BootFlockLease::acquire(Some(&dir), 2, false, false).unwrap();
        assert_eq!(l1.slot_index, Some(0));
        assert_eq!(l2.slot_index, Some(1));
        assert!(dir.join("lock").is_file());
        assert!(dir.join("shared/slot.0").is_file());
        assert!(dir.join("shared/slot.1").is_file());
        assert!(BootFlockLease::acquire(Some(&dir), 2, false, false).is_err());
        assert!(BootFlockLease::acquire(Some(&dir), 2, true, false).is_err());

        drop(l1);
        drop(l2);
        // Another test may fork while l1 and l2 are open. Its child keeps copies of the
        // lock descriptors until exec, so the locks can outlive the drops for a moment.
        let ex = BootFlockLease::acquire_with_wait(Some(&dir), 2, true, false, Duration::from_secs(10))
            .unwrap();
        assert!(ex.exclusive);
        assert!(BootFlockLease::acquire(Some(&dir), 2, false, false).is_err());
        drop(ex);
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[cfg(unix)]
    #[test]
    fn hardens_against_symlinks_and_fifos_per_3021() {
        let _guard = flock_read_guard();
        let dir = std::env::temp_dir().join(format!("ss-flock-3021-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        {
            use std::os::unix::fs::PermissionsExt;
            std::fs::set_permissions(&dir, std::fs::Permissions::from_mode(0o1777)).unwrap();
        }
        // Symlink as `lock` file must be rejected by O_NOFOLLOW.
        let target = dir.join("decoy");
        std::fs::write(&target, b"decoy").unwrap();
        std::os::unix::fs::symlink(&target, dir.join("lock")).unwrap();
        let err = BootFlockLease::acquire(Some(&dir), 2, false, false).unwrap_err();
        assert!(
            err.contains("lock") || err.contains("symlink") || err.contains("Too many levels"),
            "unexpected error for symlink lock file: {err}"
        );

        // FIFO as `lock` file must be rejected (S_ISREG check with O_NONBLOCK).
        let _ = std::fs::remove_file(dir.join("lock"));
        let c_fifo = cpath(&dir.join("lock")).unwrap();
        assert_eq!(unsafe { libc::mkfifo(c_fifo.as_ptr(), 0o600) }, 0);
        let err = BootFlockLease::acquire(Some(&dir), 2, false, false).unwrap_err();
        assert!(
            err.contains("not a regular file") || err.contains("lock"),
            "unexpected error for FIFO lock file: {err}"
        );
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[cfg(unix)]
    #[test]
    fn interoperates_with_python_ns_flock_pool() {
        let _guard = flock_write_guard();
        let ns_flock_py = crate::test_support::repo_root()
            .join("SheepShaver/tools/core/ns_flock.py");
        assert!(
            ns_flock_py.is_file(),
            "ns_flock.py missing at {}",
            ns_flock_py.display()
        );
        let dir = std::env::temp_dir().join(format!(
            "ss-flock-py-interop-{}-{}",
            std::process::id(),
            SystemTime::now()
                .duration_since(UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        let _ = std::fs::remove_dir_all(&dir);
        let status_file = dir.join("py-ready");
        let hold_code = r#"
import sys, time
from pathlib import Path
sys.path.insert(0, sys.argv[1])
import ns_flock
pool = ns_flock.FlockPool(Path(sys.argv[2]), mode="shared", cap=2, owner_pid=999991, purpose="py-interop")
assert pool.acquire(wait_s=2.0)
Path(sys.argv[3]).write_text("ready\n")
time.sleep(2.0)
pool.release()
"#;
        let mut child = Command::new("python3")
            .args([
                "-c",
                hold_code,
                ns_flock_py.parent().unwrap().to_str().unwrap(),
                dir.to_str().unwrap(),
                status_file.to_str().unwrap(),
            ])
            .spawn()
            .unwrap();

        let deadline = std::time::Instant::now() + Duration::from_secs(5);
        while !status_file.exists() && std::time::Instant::now() < deadline {
            std::thread::sleep(Duration::from_millis(20));
        }
        if !status_file.exists() {
            let _ = child.kill();
            let _ = child.wait();
            panic!("python ns_flock helper did not become ready");
        }

        // Python holds slot.0 (shared); Rust takes slot.1 (shared cap=2), and a 2nd Rust slot fails!
        let r_shared = BootFlockLease::acquire(Some(&dir), 2, false, false).unwrap();
        assert_eq!(r_shared.slot_index, Some(1));
        assert!(BootFlockLease::acquire(Some(&dir), 2, false, false).is_err());
        assert!(BootFlockLease::acquire(Some(&dir), 2, true, false).is_err());

        drop(r_shared);
        let py_status = child.wait().unwrap();
        assert!(py_status.success());

        // Now Python released slot.0 and LOCK_SH on `lock`: Rust can acquire exclusive!
        let r_ex = BootFlockLease::acquire(Some(&dir), 2, true, false).unwrap();
        assert!(r_ex.exclusive);
        drop(r_ex);
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[cfg(unix)]
    #[test]
    fn concurrent_max_6_overflow_and_sigkill_reclamation() {
        let _guard = flock_write_guard();
        let root = crate::test_support::repo_root();
        let core_py = root.join("SheepShaver/tools/core/ns_flock.py");
        let legacy_py = root.join("SheepShaver/tools/ns_flock.py");
        let ns_flock_py = if core_py.is_file() { core_py } else { legacy_py };
        assert!(ns_flock_py.is_file(), "ns_flock.py missing");

        let dir = std::env::temp_dir().join(format!(
            "ss-flock-6-stress-{}-{}",
            std::process::id(),
            SystemTime::now().duration_since(UNIX_EPOCH).unwrap().as_nanos()
        ));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();

        let mut children = Vec::new();
        let stop = dir.join("stop.flag");
        for i in 0..5 {
            let ready = dir.join(format!("ready.{i}"));
            let code = r#"
import sys, time
from pathlib import Path
sys.path.insert(0, sys.argv[1])
import ns_flock
pool = ns_flock.FlockPool(Path(sys.argv[2]), mode="shared", cap=6, owner_pid=int(sys.argv[5]), purpose=f"stress-{sys.argv[5]}")
assert pool.acquire(wait_s=5.0)
Path(sys.argv[3]).write_text("1")
while not Path(sys.argv[4]).exists():
    time.sleep(0.02)
pool.release()
"#;
            let child = Command::new("python3")
                .args([
                    "-c",
                    code,
                    ns_flock_py.parent().unwrap().to_str().unwrap(),
                    dir.to_str().unwrap(),
                    ready.to_str().unwrap(),
                    stop.to_str().unwrap(),
                    &(910000 + i).to_string(),
                ])
                .spawn()
                .unwrap();
            children.push((child, ready));
        }

        for (_, ready) in &children {
            let deadline = std::time::Instant::now() + Duration::from_secs(5);
            while !ready.exists() && std::time::Instant::now() < deadline {
                std::thread::sleep(Duration::from_millis(15));
            }
            assert!(ready.exists(), "python helper did not acquire slot");
        }

        let sixth = BootFlockLease::acquire(Some(&dir), DEFAULT_MAX_CONCURRENT, false, false)
            .expect("6th concurrent slot must succeed");
        assert!(BootFlockLease::acquire(Some(&dir), DEFAULT_MAX_CONCURRENT, false, false).is_err());
        assert!(BootFlockLease::acquire(Some(&dir), DEFAULT_MAX_CONCURRENT, true, false).is_err());

        drop(sixth);
        let mut victim = children.remove(0).0;
        let _ = victim.kill();
        let _ = victim.wait();

        let r1 = BootFlockLease::acquire(Some(&dir), DEFAULT_MAX_CONCURRENT, false, false)
            .expect("must reclaim SIGKILL'd dead-PID slot");
        let r2 = BootFlockLease::acquire(Some(&dir), DEFAULT_MAX_CONCURRENT, false, false)
            .expect("must fill 6th slot");
        assert!(BootFlockLease::acquire(Some(&dir), DEFAULT_MAX_CONCURRENT, false, false).is_err());

        drop(r1);
        drop(r2);
        std::fs::write(&stop, "1").unwrap();
        for (mut ch, _) in children {
            let _ = ch.wait();
        }
        let ex = BootFlockLease::acquire(Some(&dir), DEFAULT_MAX_CONCURRENT, true, false).unwrap();
        drop(ex);
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[cfg(unix)]
    #[test]
    fn concurrent_same_pid_leases_do_not_clobber_holder_metadata() {
        let _guard = flock_read_guard();
        let dir = std::env::temp_dir().join(format!(
            "ss-flock-samepid-{}-{}",
            std::process::id(),
            SystemTime::now().duration_since(UNIX_EPOCH).unwrap().as_nanos()
        ));
        let _ = std::fs::remove_dir_all(&dir);
        let l1 = BootFlockLease::acquire(Some(&dir), DEFAULT_MAX_CONCURRENT, false, false).unwrap();
        let l2 = BootFlockLease::acquire(Some(&dir), DEFAULT_MAX_CONCURRENT, false, false).unwrap();
        let pid_file = dir.join("holders").join(std::process::id().to_string());
        assert!(pid_file.exists());
        drop(l1);
        let holder_kept = pid_file.exists();
        let owner_kept = dir.join("owner").exists();
        drop(l2);
        let _ = std::fs::remove_dir_all(&dir);
        assert!(
            holder_kept && owner_kept,
            "dropping one BootFlockLease must not unlink holders/<pid> or owner while a second lease in the same process is active"
        );
    }

    #[cfg(unix)]
    #[test]
    fn failed_spawn_after_inherit_cleans_up_holder_metadata() {
        let _guard = flock_write_guard();
        let dir = std::env::temp_dir().join(format!(
            "ss-flock-failspawn-{}-{}",
            std::process::id(),
            SystemTime::now().duration_since(UNIX_EPOCH).unwrap().as_nanos()
        ));
        let _ = std::fs::remove_dir_all(&dir);
        let lease = BootFlockLease::acquire(Some(&dir), DEFAULT_MAX_CONCURRENT, false, false).unwrap();
        let mut cmd = Command::new("/nonexistent/binary/SheepShaver_missing");
        lease.inherit_for_command(&mut cmd).unwrap();
        assert!(cmd.spawn().is_err());
        drop(lease);
        let pid_file = dir.join("holders").join(std::process::id().to_string());
        let leaked = pid_file.exists() || dir.join("owner").exists();
        let _ = std::fs::remove_dir_all(&dir);
        assert!(
            !leaked,
            "failed spawn after inherit_for_command must not leave stale holders/<pid> or owner files"
        );
    }

    /// The same state without luck: a child that nobody marked as started keeps the lock for a
    /// moment after `Drop` begins. The cleanup must wait for it instead of leaving the files.
    #[cfg(unix)]
    #[test]
    fn uncommitted_drop_waits_for_a_lock_that_is_about_to_be_released() {
        let _guard = flock_write_guard();
        let dir = std::env::temp_dir().join(format!(
            "ss-flock-lingering-{}-{}",
            std::process::id(),
            SystemTime::now().duration_since(UNIX_EPOCH).unwrap().as_nanos()
        ));
        let lease = BootFlockLease::acquire(Some(&dir), DEFAULT_MAX_CONCURRENT, false, false).unwrap();
        let mut cmd = Command::new("/bin/cat");
        cmd.stdin(std::process::Stdio::piped()).stdout(std::process::Stdio::null());
        lease.inherit_for_command(&mut cmd).unwrap();
        let mut child = cmd.spawn().unwrap();
        let stdin = child.stdin.take().unwrap();
        let release = std::thread::spawn(move || {
            std::thread::sleep(Duration::from_millis(50));
            drop(stdin); // cat sees end of file, exits and lets go of the lock
        });
        drop(lease);
        let left_behind = dir.join("holders").join(std::process::id().to_string()).exists()
            || dir.join("owner").exists();
        release.join().unwrap();
        child.wait().unwrap();
        let _ = std::fs::remove_dir_all(&dir);
        assert!(!left_behind, "the lock was released within the wait, but its files were left behind");
    }

    #[cfg(unix)]
    fn holder_entry_is_live_flock(holders_dir: &Path, name: &str) -> bool {
        let Ok(hfd) = open_trusted_root(holders_dir, false, true) else {
            return false;
        };
        let Ok(fd) = open_safe_regular(hfd.as_raw_fd(), name, libc::O_RDONLY, 0, false) else {
            return false;
        };
        matches!(flock_nb(fd.as_raw_fd(), libc::LOCK_EX), Ok(false))
    }

    #[cfg(unix)]
    #[test]
    fn inherited_lease_survives_second_acquire_and_uncommitted_drop() {
        let _guard = flock_write_guard();
        let dir = std::env::temp_dir().join(format!(
            "ss-flock-inherit-survive-{}-{}",
            std::process::id(),
            SystemTime::now()
                .duration_since(UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        let _ = std::fs::remove_dir_all(&dir);
        let pid_name = std::process::id().to_string();
        let holders_dir = dir.join("holders");
        let holder_file = holders_dir.join(&pid_name);

        // 1. Parent acquires Lease A, spawns Child A inheriting holder_fd, commits, and drops Lease A.
        let lease_a = BootFlockLease::acquire(Some(&dir), 2, false, false).unwrap();
        assert_eq!(lease_a.slot_index, Some(0));
        let mut cmd_a = Command::new("python3");
        cmd_a
            .args(["-c", "import sys; sys.stdin.read()"])
            .stdin(std::process::Stdio::piped())
            .stdout(std::process::Stdio::null())
            .stderr(std::process::Stdio::null());
        lease_a.inherit_for_command(&mut cmd_a).unwrap();
        let mut child_a = cmd_a.spawn().unwrap();
        lease_a.commit_inherited();
        // Without the marker every normal launch would wait UNCOMMITTED_RELEASE_WAIT in `Drop`.
        assert!(lease_a.handed_to_child.load(Ordering::Relaxed));
        drop(lease_a);

        assert!(child_a.try_wait().unwrap().is_none());
        assert!(holder_file.exists());
        assert!(
            holder_entry_is_live_flock(&holders_dir, &pid_name),
            "holders/<pid> must stay live via Child A after parent drops Lease A"
        );

        // 2. Parent acquires Lease B in the same pool and drops it WITHOUT commit_inherited().
        let lease_b = BootFlockLease::acquire(Some(&dir), 2, false, false).unwrap();
        assert_eq!(lease_b.slot_index, Some(1));
        drop(lease_b);

        // 3. Child A's holders/<pid> and owner must still exist AND report live LOCK_EX contention.
        assert!(
            holder_file.exists(),
            "uncommitted drop of Lease B must not unlink Child A's holders/<pid>"
        );
        assert!(
            dir.join("owner").exists(),
            "uncommitted drop of Lease B must not unlink owner while Child A lives"
        );
        assert!(
            holder_entry_is_live_flock(&holders_dir, &pid_name),
            "holders/<pid> must still hold live flock for Child A after uncommitted Lease B drop"
        );
        assert!(
            BootFlockLease::acquire(Some(&dir), 2, true, false).is_err(),
            "exclusive acquire must still fail while Child A holds shared slot"
        );

        // 4. Lease B2 inherited by Child B; Child B exits before Child A -> holders/<pid> stays live.
        let lease_b2 = BootFlockLease::acquire(Some(&dir), 2, false, false).unwrap();
        assert_eq!(lease_b2.slot_index, Some(1));
        let mut cmd_b = Command::new("python3");
        cmd_b
            .args(["-c", "import sys; sys.stdin.read()"])
            .stdin(std::process::Stdio::piped())
            .stdout(std::process::Stdio::null())
            .stderr(std::process::Stdio::null());
        lease_b2.inherit_for_command(&mut cmd_b).unwrap();
        let mut child_b = cmd_b.spawn().unwrap();
        lease_b2.commit_inherited();
        drop(lease_b2);

        assert!(child_b.try_wait().unwrap().is_none());
        assert!(
            BootFlockLease::acquire(Some(&dir), 2, false, false).is_err(),
            "cap=2 must be saturated with Child A and Child B running"
        );

        // Stop Child B while Child A keeps running.
        drop(child_b.stdin.take());
        let status_b = child_b.wait().unwrap();
        assert!(status_b.success());

        assert!(
            holder_file.exists(),
            "holders/<pid> must remain after Child B exits while Child A still runs"
        );
        assert!(
            holder_entry_is_live_flock(&holders_dir, &pid_name),
            "holders/<pid> must still report live flock for Child A after Child B exits"
        );
        assert!(
            BootFlockLease::acquire(Some(&dir), 2, true, false).is_err(),
            "exclusive acquire must still fail while Child A runs"
        );

        // Stop Child A and verify the pool drains and cleans up cleanly.
        drop(child_a.stdin.take());
        let status_a = child_a.wait().unwrap();
        assert!(status_a.success());

        assert!(
            !holder_entry_is_live_flock(&holders_dir, &pid_name),
            "holders/<pid> must no longer report live once both children exit"
        );
        let ex = BootFlockLease::acquire(Some(&dir), 2, true, false).unwrap();
        assert!(ex.exclusive);
        drop(ex);
        assert!(!holder_file.exists());
        assert!(!dir.join("owner").exists());
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn pool_wait_duration_honors_ns_boot_lock_wait_s_and_defaults_to_60s() {
        let empty: HashMap<String, String> = HashMap::new();
        // Only check default when process env isn't overriding NS_BOOT_LOCK_WAIT_S.
        if std::env::var_os("NS_BOOT_LOCK_WAIT_S").is_none() {
            assert_eq!(app_pool_wait_duration(None), Duration::from_secs(60));
            assert_eq!(app_pool_wait_duration(Some(&empty)), Duration::from_secs(60));
        }
        let five = HashMap::from([("NS_BOOT_LOCK_WAIT_S".into(), "5".into())]);
        assert_eq!(app_pool_wait_duration(Some(&five)), Duration::from_secs(5));

        let zero = HashMap::from([("NS_BOOT_LOCK_WAIT_S".into(), "0".into())]);
        assert_eq!(app_pool_wait_duration(Some(&zero)), Duration::ZERO);

        let frac = HashMap::from([("NS_BOOT_LOCK_WAIT_S".into(), "0.25".into())]);
        assert_eq!(app_pool_wait_duration(Some(&frac)), Duration::from_millis(250));

        let invalid = HashMap::from([("NS_BOOT_LOCK_WAIT_S".into(), "-3".into())]);
        if std::env::var_os("NS_BOOT_LOCK_WAIT_S").is_none() {
            assert_eq!(app_pool_wait_duration(Some(&invalid)), Duration::from_secs(60));
        }

        for huge in ["1e20", "1e308", "inf", "NaN"] {
            let env = HashMap::from([("NS_BOOT_LOCK_WAIT_S".into(), huge.into())]);
            if std::env::var_os("NS_BOOT_LOCK_WAIT_S").is_none() {
                assert_eq!(app_pool_wait_duration(Some(&env)), Duration::from_secs(60));
            } else {
                assert!(parse_wait_secs(huge).is_none());
            }
        }
    }

    #[cfg(unix)]
    #[test]
    fn acquire_with_wait_handles_duration_max_without_instant_overflow_panic() {
        let _guard = flock_write_guard();
        let dir = std::env::temp_dir().join(format!(
            "ss-flock-maxwait-{}-{}",
            std::process::id(),
            SystemTime::now().duration_since(UNIX_EPOCH).unwrap().as_nanos()
        ));
        let _ = std::fs::remove_dir_all(&dir);
        let lease = BootFlockLease::acquire_with_wait(Some(&dir), 1, false, false, Duration::MAX)
            .expect("Duration::MAX must not panic on Instant::now() + wait");
        drop(lease);
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[cfg(unix)]
    #[test]
    fn acquire_for_app_waits_for_ns_boot_lock_wait_s_in_pooled_mode() {
        let _guard = flock_write_guard();
        let dir = std::env::temp_dir().join(format!(
            "ss-flock-wait-{}-{}",
            std::process::id(),
            SystemTime::now().duration_since(UNIX_EPOCH).unwrap().as_nanos()
        ));
        let _ = std::fs::remove_dir_all(&dir);

        // Hold the sole pooled slot in a background thread briefly.
        let held = BootFlockLease::acquire(Some(&dir), 1, false, false).unwrap();

        let immediate_fail_env = HashMap::from([
            ("NS_SHEEP_BOOT_NO_TOKEN".into(), "0".into()),
            ("NS_BOOT_FLOCK_ROOT".into(), dir.to_string_lossy().into_owned()),
            ("NS_BOOT_MAX_CONCURRENT".into(), "1".into()),
            ("NS_BOOT_LOCK_WAIT_S".into(), "0".into()),
        ]);
        assert!(BootFlockLease::acquire_for_app(Some(&immediate_fail_env)).is_err());

        let release_thread = std::thread::spawn(move || {
            std::thread::sleep(Duration::from_millis(120));
            drop(held);
        });

        let wait_env = HashMap::from([
            ("NS_SHEEP_BOOT_NO_TOKEN".into(), "0".into()),
            ("NS_BOOT_FLOCK_ROOT".into(), dir.to_string_lossy().into_owned()),
            ("NS_BOOT_MAX_CONCURRENT".into(), "1".into()),
            ("NS_BOOT_LOCK_WAIT_S".into(), "2".into()),
        ]);
        let acquired = BootFlockLease::acquire_for_app(Some(&wait_env))
            .expect("pooled acquire_for_app must wait up to NS_BOOT_LOCK_WAIT_S and succeed once slot frees");
        assert!(!acquired.uncapped);
        assert_eq!(acquired.slot_index, Some(0));
        drop(acquired);
        release_thread.join().unwrap();
        let _ = std::fs::remove_dir_all(&dir);
    }
}
