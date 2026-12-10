//! SheepStation PDF printer host integration: prefs, Ghostscript detection,
//! and native kqueue output-folder watcher (Issue #13).

use std::collections::{HashMap, VecDeque};
use std::ffi::{OsStr, OsString};
use std::os::unix::fs::MetadataExt;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex, OnceLock};
use std::thread::{self, JoinHandle};
use std::time::Duration;

pub const PRINTER_PREF: &str = "printer";
pub const PRINTER_DIR_PREF: &str = "printer_dir";
pub const PRINTER_ENV: &str = "NS_PRINTER";
pub const PRINTER_DIR_ENV: &str = "NS_PRINTER_DIR";

const LAUNCHD_DEFAULT_PATH: &str = "/usr/bin:/bin:/usr/sbin:/sbin";

/// Parse the per-Mac `printer` pref value written by Mac Settings.
pub fn parse_printer_choice(value: &str) -> Result<bool, String> {
    match value.trim().to_ascii_lowercase().as_str() {
        "on" | "true" | "1" | "yes" => Ok(true),
        "off" | "false" | "0" | "no" => Ok(false),
        _ => Err("PDF Printer setting must be 'on' or 'off'.".into()),
    }
}

/// Validate a user-supplied `printer_dir` setting before writing to SheepShaver `prefs`.
/// Empty/whitespace clears the override (`Ok(None)`). Rejects control characters (including
/// `\n`, `\r`, `\0`) to prevent `prefs` line injection, requires an absolute path, and
/// rejects existing non-directory paths.
pub fn validate_printer_dir(value: &str) -> Result<Option<String>, String> {
    if value
        .bytes()
        .any(|b| b < 0x20 || b == 0x7f)
    {
        return Err("Prints folder path contains invalid control characters.".into());
    }
    let trimmed = value.trim();
    if trimmed.is_empty() {
        return Ok(None);
    }
    let p = Path::new(trimmed);
    if !p.is_absolute() {
        return Err("Prints folder must be an absolute path.".into());
    }
    if let Ok(meta) = std::fs::metadata(p) {
        if !meta.is_dir() {
            return Err("Prints folder path exists and is not a folder.".into());
        }
    }
    Ok(Some(trimmed.to_string()))
}

/// Whether the SheepStation PDF printer is effectively active for a Mac.
/// Unset `printer` pref defaults to ON when the engine supports it and
/// networking is Internet (NAT).
pub fn printer_effective(pref: Option<&str>, network_ok: bool, engine_built: bool) -> bool {
    if !network_ok || !engine_built {
        return false;
    }
    match pref.map(|s| s.trim().to_ascii_lowercase()).as_deref() {
        Some("off") | Some("false") | Some("0") | Some("no") => false,
        Some("on") | Some("true") | Some("1") | Some("yes") | Some("auto") | Some("") | None => {
            true
        }
        Some(_) => true,
    }
}

/// Proposed default prints folder: `~/Documents/SheepStation Prints`.
/// Fails closed (`None`) when neither Documents nor HOME can be resolved (never falls back to `/tmp`).
pub fn default_printer_dir() -> Option<PathBuf> {
    if let Some(docs) = dirs::document_dir() {
        return Some(docs.join("SheepStation Prints"));
    }
    if let Some(home) = dirs::home_dir() {
        return Some(home.join("Documents").join("SheepStation Prints"));
    }
    None
}

/// Resolve the active output folder for a Mac from its optional `printer_dir` pref.
pub fn effective_printer_dir(pref_dir: Option<&str>) -> Option<PathBuf> {
    if let Some(raw) = pref_dir {
        if let Ok(Some(valid)) = validate_printer_dir(raw) {
            return Some(PathBuf::from(valid));
        }
    }
    default_printer_dir()
}

/// Locate an executable `gs` binary in `path_env`.
/// Only falls back to standard Homebrew locations when `path_env` is launchd's
/// minimal macOS Finder PATH (`/usr/bin:/bin:/usr/sbin:/sbin`); an explicit
/// custom `PATH` that hides `gs` is respected strictly.
pub fn detect_ghostscript_in_path(path_env: Option<&OsStr>) -> Option<PathBuf> {
    let mut dirs: Vec<PathBuf> = path_env
        .into_iter()
        .flat_map(std::env::split_paths)
        .filter(|d| d.is_absolute())
        .collect();

    if path_env.and_then(OsStr::to_str) == Some(LAUNCHD_DEFAULT_PATH) {
        for extra in ["/opt/homebrew/bin", "/usr/local/bin"] {
            let p = PathBuf::from(extra);
            if !dirs.contains(&p) {
                dirs.push(p);
            }
        }
    }

    dirs.into_iter()
        .map(|d| d.join("gs"))
        .find(|p| crate::python_runtime::is_executable_file(p))
}

pub fn detect_ghostscript() -> Option<PathBuf> {
    detect_ghostscript_in_path(std::env::var_os("PATH").as_deref())
}

#[derive(Debug, Clone, serde::Serialize)]
#[serde(rename_all = "camelCase")]
pub struct PrintJobSavedEvent {
    pub vm_id: String,
    pub path: String,
    pub filename: String,
    pub format: String,
    pub opened_in_preview: bool,
}

type EventCallback = Arc<dyn Fn(PrintJobSavedEvent) + Send + Sync>;

struct Subscriber {
    token: u64,
    vm_id: String,
    open_preview: bool,
    on_event: EventCallback,
}

struct SharedDirWatcher {
    stop: Arc<AtomicBool>,
    subscribers: Arc<Mutex<Vec<Subscriber>>>,
    _handle: Option<JoinHandle<()>>,
}

/// Deduplicated pool of directory watchers keyed by path so multiple running VMs
/// sharing `~/Documents/SheepStation Prints` run one `kqueue` thread and never
/// emit duplicate toasts or open Preview twice for the same file.
#[derive(Default)]
struct DirWatcherPool {
    next_token: u64,
    dirs: HashMap<PathBuf, SharedDirWatcher>,
}

fn global_watcher_pool() -> &'static Mutex<DirWatcherPool> {
    static POOL: OnceLock<Mutex<DirWatcherPool>> = OnceLock::new();
    POOL.get_or_init(|| Mutex::new(DirWatcherPool::default()))
}

fn normalize_watch_key(dir: &Path) -> PathBuf {
    std::fs::canonicalize(dir).unwrap_or_else(|_| dir.to_path_buf())
}

/// RAII watcher guard attached to a `RunningVm`. Unregisters its VM subscription on Drop
/// without blocking callers holding `state.running`; when the last subscriber for a folder
/// drops, the watcher thread stops within one kevent timeout slice (~300 ms).
pub struct VmWatcherGuard {
    key: PathBuf,
    token: u64,
}

impl VmWatcherGuard {
    pub fn start<F>(vm_id: String, dir: PathBuf, open_preview: bool, on_event: F) -> Self
    where
        F: Fn(PrintJobSavedEvent) + Send + Sync + 'static,
    {
        let key = normalize_watch_key(&dir);
        let cb: EventCallback = Arc::new(on_event);
        let mut pool = global_watcher_pool()
            .lock()
            .unwrap_or_else(|e| e.into_inner());
        pool.next_token = pool.next_token.wrapping_add(1).max(1);
        let token = pool.next_token;

        if let Some(existing) = pool.dirs.get(&key) {
            if let Ok(mut subs) = existing.subscribers.lock() {
                subs.push(Subscriber {
                    token,
                    vm_id,
                    open_preview,
                    on_event: cb,
                });
            }
            return Self { key, token };
        }

        let stop = Arc::new(AtomicBool::new(false));
        let stop_clone = Arc::clone(&stop);
        let subscribers = Arc::new(Mutex::new(vec![Subscriber {
            token,
            vm_id: vm_id.clone(),
            open_preview,
            on_event: cb,
        }]));
        let subs_clone = Arc::clone(&subscribers);
        let dir_clone = dir;

        let handle = thread::Builder::new()
            .name(format!("printer-watch-{}", token))
            .spawn(move || {
                watch_loop(&dir_clone, &stop_clone, &subs_clone);
            })
            .ok();

        pool.dirs.insert(
            key.clone(),
            SharedDirWatcher {
                stop,
                subscribers,
                _handle: handle,
            },
        );
        Self { key, token }
    }
}

impl Drop for VmWatcherGuard {
    fn drop(&mut self) {
        let mut pool = global_watcher_pool()
            .lock()
            .unwrap_or_else(|e| e.into_inner());
        let remove_entry = if let Some(entry) = pool.dirs.get(&self.key) {
            if let Ok(mut subs) = entry.subscribers.lock() {
                subs.retain(|s| s.token != self.token);
                subs.is_empty()
            } else {
                false
            }
        } else {
            false
        };
        if remove_entry {
            if let Some(entry) = pool.dirs.remove(&self.key) {
                entry.stop.store(true, Ordering::Release);
            }
        }
    }
}

fn snapshot_dir_entries(dir: &Path) -> HashMap<OsString, (u64, u64)> {
    let mut map = HashMap::new();
    if let Ok(rd) = std::fs::read_dir(dir) {
        for entry in rd.flatten() {
            let name = entry.file_name();
            if let Ok(meta) = std::fs::symlink_metadata(dir.join(&name)) {
                if meta.file_type().is_file() && meta.len() > 0 {
                    map.insert(name, (meta.dev(), meta.ino()));
                }
            }
        }
    }
    map
}

fn classify_print_output(name: &OsStr) -> Option<&'static str> {
    let s = name.to_str()?;
    if s.starts_with('.') {
        return None;
    }
    let lower = s.to_ascii_lowercase();
    if lower.ends_with(".pdf") {
        Some("pdf")
    } else if lower.ends_with(".ps") {
        Some("ps")
    } else {
        None
    }
}

const MAX_RECENT_PRINTS: usize = 64;

fn recent_prints() -> &'static Mutex<VecDeque<PathBuf>> {
    static RECENT: OnceLock<Mutex<VecDeque<PathBuf>>> = OnceLock::new();
    RECENT.get_or_init(|| Mutex::new(VecDeque::new()))
}

fn record_recent_print(path: &Path) {
    let mut list = recent_prints()
        .lock()
        .unwrap_or_else(|e| e.into_inner());
    list.retain(|p| p != path);
    list.push_back(path.to_path_buf());
    while list.len() > MAX_RECENT_PRINTS {
        list.pop_front();
    }
}

fn verify_recent_print_path(raw: &str) -> Result<(PathBuf, &'static str), String> {
    let candidate = Path::new(raw);
    let allowed = {
        let list = recent_prints()
            .lock()
            .unwrap_or_else(|e| e.into_inner());
        list.iter().any(|p| p == candidate)
    };
    if !allowed {
        return Err("That printed file is no longer in the recent prints list.".into());
    }
    let name = candidate
        .file_name()
        .ok_or_else(|| "Invalid printed file path.".to_string())?;
    let fmt = classify_print_output(name)
        .ok_or_else(|| "Unsupported printed file type.".to_string())?;
    let meta = std::fs::symlink_metadata(candidate)
        .map_err(|_| "Printed file could not be found on disk.".to_string())?;
    if !meta.file_type().is_file() {
        return Err("Refusing to open non-regular file.".into());
    }
    Ok((candidate.to_path_buf(), fmt))
}

/// Open a recently observed print output (Preview for PDF, default app for PostScript).
/// Only paths recorded by the folder watcher are accepted; symlinks are refused.
pub fn open_recent_print(raw_path: &str) -> Result<(), String> {
    let (path, fmt) = verify_recent_print_path(raw_path)?;
    #[cfg(target_os = "macos")]
    {
        let mut cmd = std::process::Command::new("/usr/bin/open");
        if fmt == "pdf" {
            cmd.arg("-a").arg("Preview");
        }
        let ok = cmd
            .arg("--")
            .arg(&path)
            .stdin(std::process::Stdio::null())
            .stdout(std::process::Stdio::null())
            .stderr(std::process::Stdio::null())
            .status()
            .map(|s| s.success())
            .unwrap_or(false);
        if ok {
            Ok(())
        } else {
            Err("macOS could not open the printed file.".into())
        }
    }
    #[cfg(not(target_os = "macos"))]
    {
        let _ = (path, fmt);
        Err("Opening printed files is only supported on macOS.".into())
    }
}

/// Reveal and select a recently observed print output in Finder (`open -R`).
/// Only paths recorded by the folder watcher are accepted; symlinks are refused.
pub fn reveal_recent_print_in_finder(raw_path: &str) -> Result<(), String> {
    let (path, _) = verify_recent_print_path(raw_path)?;
    #[cfg(target_os = "macos")]
    {
        let ok = std::process::Command::new("/usr/bin/open")
            .arg("-R")
            .arg("--")
            .arg(&path)
            .stdin(std::process::Stdio::null())
            .stdout(std::process::Stdio::null())
            .stderr(std::process::Stdio::null())
            .status()
            .map(|s| s.success())
            .unwrap_or(false);
        if ok {
            Ok(())
        } else {
            Err("macOS could not reveal the printed file in Finder.".into())
        }
    }
    #[cfg(not(target_os = "macos"))]
    {
        let _ = path;
        Err("Revealing printed files is only supported on macOS.".into())
    }
}

#[cfg(target_os = "macos")]
fn open_file_in_preview(path: &Path) -> bool {
    std::process::Command::new("/usr/bin/open")
        .arg("-a")
        .arg("Preview")
        .arg("--")
        .arg(path)
        .stdin(std::process::Stdio::null())
        .stdout(std::process::Stdio::null())
        .stderr(std::process::Stdio::null())
        .status()
        .map(|s| s.success())
        .unwrap_or(false)
}

#[cfg(not(target_os = "macos"))]
fn open_file_in_preview(_path: &Path) -> bool {
    false
}

fn scan_for_new_files(
    dir: &Path,
    seen: &mut HashMap<OsString, (u64, u64)>,
    subscribers: &Mutex<Vec<Subscriber>>,
) {
    let Ok(rd) = std::fs::read_dir(dir) else {
        seen.clear();
        return;
    };
    let mut current: Vec<(OsString, u64, u64)> = Vec::new();
    let mut present_names = HashMap::new();
    for entry in rd.flatten() {
        let name = entry.file_name();
        let full_path = dir.join(&name);
        // Use symlink_metadata (lstat) so symlinks are never followed into Preview,
        // and ignore 0-byte placeholders so non-hardlink fallback writes settle first.
        let Ok(meta) = std::fs::symlink_metadata(&full_path) else {
            continue;
        };
        if !meta.file_type().is_file() || meta.len() == 0 {
            continue;
        }
        let identity = (meta.dev(), meta.ino());
        present_names.insert(name.clone(), identity);
        current.push((name, identity.0, identity.1));
    }
    // Prune deleted files so reprinting the same name triggers cleanly.
    seen.retain(|k, _| present_names.contains_key(k));
    current.sort_by(|a, b| a.0.cmp(&b.0));

    for (name, dev, ino) in current {
        let id = (dev, ino);
        if seen.get(&name) == Some(&id) {
            continue;
        }
        seen.insert(name.clone(), id);
        let Some(fmt) = classify_print_output(&name) else {
            continue;
        };
        let full_path = dir.join(&name);

        let (any_preview, primary_sub) = {
            let Ok(subs) = subscribers.lock() else {
                continue;
            };
            if subs.is_empty() {
                continue;
            }
            let any_p = subs.iter().any(|s| s.open_preview);
            let first = (subs[0].vm_id.clone(), Arc::clone(&subs[0].on_event));
            (any_p, first)
        };

        record_recent_print(&full_path);
        let opened = any_preview && fmt == "pdf" && open_file_in_preview(&full_path);
        (primary_sub.1)(PrintJobSavedEvent {
            vm_id: primary_sub.0,
            path: full_path.to_string_lossy().into_owned(),
            filename: name.to_string_lossy().into_owned(),
            format: fmt.to_string(),
            opened_in_preview: opened,
        });
    }
}

#[cfg(target_os = "macos")]
fn watch_loop(dir: &Path, stop: &AtomicBool, subscribers: &Mutex<Vec<Subscriber>>) {
    use std::ffi::CString;
    use std::os::unix::ffi::OsStrExt;

    let mut seen = snapshot_dir_entries(dir);

    while !stop.load(Ordering::Acquire) {
        if !dir.is_dir() {
            seen.clear();
            thread::sleep(Duration::from_millis(400));
            continue;
        }

        // Catch any file that arrived before kqueue attached (e.g. just created the folder).
        scan_for_new_files(dir, &mut seen, subscribers);

        let Ok(cpath) = CString::new(dir.as_os_str().as_bytes()) else {
            return;
        };
        // SAFETY: cpath is a NUL-terminated path; O_EVTONLY is macOS's standard
        // event-only directory descriptor flag that does not block unmount.
        let dir_fd = unsafe { libc::open(cpath.as_ptr(), libc::O_EVTONLY | libc::O_CLOEXEC) };
        if dir_fd < 0 {
            thread::sleep(Duration::from_millis(500));
            continue;
        }
        let kq = unsafe { libc::kqueue() };
        if kq < 0 {
            unsafe { libc::close(dir_fd) };
            thread::sleep(Duration::from_millis(500));
            continue;
        }
        unsafe {
            let _ = libc::fcntl(kq, libc::F_SETFD, libc::FD_CLOEXEC);
        }

        let mut changelist = libc::kevent {
            ident: dir_fd as libc::uintptr_t,
            filter: libc::EVFILT_VNODE,
            flags: libc::EV_ADD | libc::EV_ENABLE | libc::EV_CLEAR,
            fflags: libc::NOTE_WRITE | libc::NOTE_EXTEND | libc::NOTE_RENAME | libc::NOTE_DELETE,
            data: 0,
            udata: std::ptr::null_mut(),
        };
        let mut event = libc::kevent {
            ident: 0,
            filter: 0,
            flags: 0,
            fflags: 0,
            data: 0,
            udata: std::ptr::null_mut(),
        };
        let reg = unsafe {
            libc::kevent(
                kq,
                &mut changelist,
                1,
                std::ptr::null_mut(),
                0,
                std::ptr::null(),
            )
        };
        if reg < 0 {
            unsafe {
                libc::close(kq);
                libc::close(dir_fd);
            }
            thread::sleep(Duration::from_millis(500));
            continue;
        }

        // Re-scan once after registering kqueue so no file created during setup is missed.
        if !stop.load(Ordering::Acquire) {
            scan_for_new_files(dir, &mut seen, subscribers);
        }

        while !stop.load(Ordering::Acquire) {
            let timeout = libc::timespec {
                tv_sec: 0,
                tv_nsec: 300_000_000, // 300 ms wake to check stop flag
            };
            let n = unsafe { libc::kevent(kq, std::ptr::null(), 0, &mut event, 1, &timeout) };
            if stop.load(Ordering::Acquire) {
                break;
            }
            if n > 0 {
                scan_for_new_files(dir, &mut seen, subscribers);
                if (event.fflags & (libc::NOTE_DELETE | libc::NOTE_RENAME)) != 0 {
                    seen.clear();
                    break; // Re-open if directory was recreated
                }
            } else if n < 0 {
                let err = std::io::Error::last_os_error();
                if err.raw_os_error() != Some(libc::EINTR) {
                    break;
                }
            }
        }

        unsafe {
            libc::close(kq);
            libc::close(dir_fd);
        }
    }
}

#[cfg(not(target_os = "macos"))]
fn watch_loop(dir: &Path, stop: &AtomicBool, subscribers: &Mutex<Vec<Subscriber>>) {
    let mut seen = snapshot_dir_entries(dir);
    while !stop.load(Ordering::Acquire) {
        if dir.is_dir() {
            scan_for_new_files(dir, &mut seen, subscribers);
        } else {
            seen.clear();
        }
        thread::sleep(Duration::from_millis(400));
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn choice_and_effective_policy() {
        assert_eq!(parse_printer_choice("on"), Ok(true));
        assert_eq!(parse_printer_choice("off"), Ok(false));
        assert!(parse_printer_choice("maybe").is_err());

        assert!(printer_effective(None, true, true));
        assert!(printer_effective(Some("on"), true, true));
        assert!(!printer_effective(Some("off"), true, true));
        assert!(!printer_effective(Some("on"), false, true));
        assert!(!printer_effective(Some("on"), true, false));
    }

    #[test]
    fn validate_printer_dir_rejects_prefs_injection_and_relative_paths() {
        assert_eq!(validate_printer_dir(""), Ok(None));
        assert_eq!(validate_printer_dir("   "), Ok(None));
        assert!(validate_printer_dir("relative/path").is_err());
        assert!(validate_printer_dir("/tmp/evil\nextfs /").is_err());
        assert!(validate_printer_dir("/tmp/evil\rbar").is_err());
        assert!(validate_printer_dir("/tmp/evil\0bar").is_err());
        assert_eq!(
            validate_printer_dir("/tmp/nonexistent-ss-prints-dir"),
            Ok(Some("/tmp/nonexistent-ss-prints-dir".into()))
        );
    }

    #[test]
    fn ghostscript_detection_respects_explicit_path() {
        assert_eq!(
            detect_ghostscript_in_path(Some(OsStr::new("/nonexistent-gs-test-dir"))),
            None
        );

        let dir = std::env::temp_dir().join(format!("ss-gs-detect-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let fake_gs = dir.join("gs");
        std::fs::write(&fake_gs, "#!/bin/sh\nexit 0\n").unwrap();
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            std::fs::set_permissions(&fake_gs, std::fs::Permissions::from_mode(0o755)).unwrap();
        }
        assert_eq!(
            detect_ghostscript_in_path(Some(dir.as_os_str())),
            Some(fake_gs)
        );
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn output_watcher_detects_new_pdf_ignores_symlinks_zero_byte_and_deduplicates_across_vms() {
        let dir = std::env::temp_dir().join(format!("ss-printer-watch-{}", std::process::id()));
        let outside = std::env::temp_dir().join(format!("ss-printer-outside-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        let _ = std::fs::remove_file(&outside);
        std::fs::create_dir_all(&dir).unwrap();
        std::fs::write(&outside, b"%PDF-1.4 outside\n").unwrap();
        std::fs::write(dir.join("PreExisting.pdf"), b"%PDF-1.4\n").unwrap();

        let events = Arc::new(Mutex::new(Vec::<PrintJobSavedEvent>::new()));
        let ev1 = Arc::clone(&events);
        let ev2 = Arc::clone(&events);

        // Two VMs watching the same folder must share one watcher and never double-fire.
        let _g1 = VmWatcherGuard::start("vm-1".into(), dir.clone(), false, move |ev| {
            ev1.lock().unwrap().push(ev);
        });
        let _g2 = VmWatcherGuard::start("vm-2".into(), dir.clone(), false, move |ev| {
            ev2.lock().unwrap().push(ev);
        });

        thread::sleep(Duration::from_millis(150));
        // Dotfile, symlink, and 0-byte file must all be ignored.
        std::fs::write(dir.join(".sheepstation-pdf-tmp.pdf"), b"%PDF-1.4\n").unwrap();
        #[cfg(unix)]
        let _ = std::os::unix::fs::symlink(&outside, dir.join("Symlink.pdf"));
        std::fs::write(dir.join("ZeroByte.pdf"), b"").unwrap();
        std::fs::write(dir.join("Notes.pdf"), b"%PDF-1.4\n").unwrap();
        std::fs::write(dir.join("Fallback.ps"), b"%!PS\n").unwrap();

        let deadline = std::time::Instant::now() + Duration::from_secs(3);
        while std::time::Instant::now() < deadline {
            if events.lock().unwrap().len() >= 2 {
                break;
            }
            thread::sleep(Duration::from_millis(50));
        }

        // Delete and recreate Notes.pdf to verify reprint detection (inode tracking + pruning).
        std::fs::remove_file(dir.join("Notes.pdf")).unwrap();
        thread::sleep(Duration::from_millis(250));
        std::fs::write(dir.join("Notes.pdf"), b"%PDF-1.4 reprinted\n").unwrap();

        let deadline2 = std::time::Instant::now() + Duration::from_secs(3);
        while std::time::Instant::now() < deadline2 {
            if events.lock().unwrap().len() >= 3 {
                break;
            }
            thread::sleep(Duration::from_millis(50));
        }

        drop(_g1);
        drop(_g2);
        thread::sleep(Duration::from_millis(100));

        let mut got = events.lock().unwrap().clone();
        got.sort_by(|a, b| a.filename.cmp(&b.filename));
        let names: Vec<&str> = got.iter().map(|e| e.filename.as_str()).collect();
        assert_eq!(names, vec!["Fallback.ps", "Notes.pdf", "Notes.pdf"]);
        assert_eq!(got[0].format, "ps");
        assert_eq!(got[1].format, "pdf");
        assert_eq!(got[2].format, "pdf");

        let _ = std::fs::remove_dir_all(&dir);
        let _ = std::fs::remove_file(&outside);
    }

    #[test]
    fn recent_print_allowlist_refuses_untracked_and_symlink_paths() {
        let dir = std::env::temp_dir().join(format!("ss-printer-recent-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();

        let untracked = dir.join("Untracked.pdf");
        std::fs::write(&untracked, b"%PDF-1.4\n").unwrap();
        assert!(verify_recent_print_path(&untracked.to_string_lossy()).is_err());

        let tracked = dir.join("Tracked.pdf");
        std::fs::write(&tracked, b"%PDF-1.4\n").unwrap();
        record_recent_print(&tracked);
        let (verified, fmt) = verify_recent_print_path(&tracked.to_string_lossy()).unwrap();
        assert_eq!(verified, tracked);
        assert_eq!(fmt, "pdf");

        // Replacing a previously recorded file with a symlink must be refused.
        #[cfg(unix)]
        {
            std::fs::remove_file(&tracked).unwrap();
            std::os::unix::fs::symlink(&untracked, &tracked).unwrap();
            assert!(verify_recent_print_path(&tracked.to_string_lossy()).is_err());
        }

        let _ = std::fs::remove_dir_all(&dir);
    }
}
