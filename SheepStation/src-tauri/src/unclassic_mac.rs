//! Per-Mac Linux runtime. Only SheepStation owns the Mac process, console,
//! startup disk and boot transitions. The companion supplies disposable
//! UnClassic volume media and sockets, never a path to the Mac's writable disk.
use crate::vm;
pub(crate) use crate::unclassic_model::MIN_UNCLASSIC_RAM_MB;
use crate::unclassic_model::{
    format_approval_reply, parse_approval_request, valid_token, ApprovalRequest, Installation,
};
use std::process::Child;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Condvar, Mutex, OnceLock};
use std::time::{Duration, Instant};

static LIVE_COMPANIONS: OnceLock<(Mutex<usize>, Condvar)> = OnceLock::new();

fn live_companions_sync() -> &'static (Mutex<usize>, Condvar) {
    LIVE_COMPANIONS.get_or_init(|| (Mutex::new(0), Condvar::new()))
}

struct LiveCompanionToken;

impl LiveCompanionToken {
    fn acquire() -> Self {
        let (lock, _) = live_companions_sync();
        let mut count = lock.lock().unwrap_or_else(|e| e.into_inner());
        *count += 1;
        Self
    }
}

impl Drop for LiveCompanionToken {
    fn drop(&mut self) {
        let (lock, cvar) = live_companions_sync();
        let mut count = lock.lock().unwrap_or_else(|e| e.into_inner());
        *count = count.saturating_sub(1);
        cvar.notify_all();
    }
}

pub(crate) fn has_live_companions() -> bool {
    let (lock, _) = live_companions_sync();
    *lock.lock().unwrap_or_else(|e| e.into_inner()) > 0
}

pub(crate) fn wait_for_reapers(timeout: Duration) -> bool {
    let (lock, cvar) = live_companions_sync();
    let deadline = Instant::now() + timeout;
    let mut count = lock.lock().unwrap_or_else(|e| e.into_inner());
    while *count > 0 {
        let Some(remaining) = deadline.checked_duration_since(Instant::now()) else {
            return false;
        };
        let (next, res) = cvar
            .wait_timeout(count, remaining)
            .unwrap_or_else(|e| e.into_inner());
        count = next;
        if *count > 0 && res.timed_out() && Instant::now() >= deadline {
            return false;
        }
    }
    true
}

#[tauri::command]
pub(crate) async fn unclassic_availability(window: tauri::WebviewWindow) -> &'static str {
    if window.label() != "setup-assistant" {
        return "absent";
    }
    #[cfg(target_os = "macos")]
    {
        if crate::unclassic_runtime::resolved_runtime_dir().is_some() {
            return "ready";
        }
        if crate::unclassic_runtime::managed_runtime_dir().is_some_and(|dir| dir.exists()) {
            return "unavailable";
        }
        #[cfg(feature = "unclassic-dev")]
        if std::env::var_os(crate::unclassic_runtime::UNCLASSIC_KIT_ENV).is_some() {
            return "unavailable";
        }
    }
    "absent"
}

pub(crate) fn require_runtime_available() -> Result<(), String> {
    #[cfg(target_os = "macos")]
    if crate::unclassic_runtime::resolved_runtime_dir().is_some() {
        return Ok(());
    }
    Err("UnClassic could not verify the installed Linux runtime. Install the UnClassic Linux Runtime in SheepStation Settings or turn off UnClassic.".into())
}

pub(crate) fn install() -> Result<Installation, String> {
    #[cfg(target_os = "macos")]
    if let Ok(token) = runtime::install_token() {
        if valid_token(&token) {
            return Ok(Installation {
                enabled: true,
                token,
            });
        }
    }
    Err("UnClassic could not verify the installed Linux runtime. Install the UnClassic Linux Runtime in SheepStation Settings or clear Install UnClassic.".into())
}

pub(crate) fn approval_dialog_copy(req: &ApprovalRequest) -> (String, String, &'static str) {
    let name: String = if req.title.trim().is_empty() {
        req.flatpak_id.clone()
    } else {
        req.title
            .chars()
            .filter(|c| !c.is_control())
            .take(48)
            .collect()
    };
    if req.op == "remove" {
        (
            format!("Remove {name}?"),
            format!(
                "UnClassic wants to uninstall Flathub package \"{}\" ({}) from your Linux runtime and remove its Classic Mac shortcut.",
                name, req.flatpak_id
            ),
            "Remove",
        )
    } else {
        (
            format!("Install {name} from Flathub?"),
            format!(
                "UnClassic wants to download and install Flathub package \"{}\" ({}) inside your isolated Linux runtime and add a Classic Mac shortcut.",
                name, req.flatpak_id
            ),
            "Install",
        )
    }
}

pub(crate) struct Session {
    child: Option<Child>,
    stdin: Arc<Mutex<Option<std::process::ChildStdin>>>,
    alive: Arc<AtomicBool>,
    token: String,
    apps_disk: Option<String>,
    live_token: Option<LiveCompanionToken>,
}

const REAP_GRACEFUL_TIMEOUT: Duration = Duration::from_secs(3);
const REAP_SIGTERM_TIMEOUT: Duration = Duration::from_secs(3);

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) enum ReapOutcome {
    Graceful,
    Terminated,
    Killed,
}

#[cfg(unix)]
fn signal_child_group(pid: u32, sig: libc::c_int) {
    let Ok(raw_pid) = libc::pid_t::try_from(pid) else {
        return;
    };
    // Guard strictly against 0 / -1 so we can never signal our own process group or all processes.
    if raw_pid <= 1 {
        return;
    }
    let rc = unsafe { libc::kill(-raw_pid, sig) };
    if rc != 0 {
        let err = std::io::Error::last_os_error();
        if err.raw_os_error() == Some(libc::ESRCH) {
            let _ = unsafe { libc::kill(raw_pid, sig) };
        }
    }
}

fn poll_child_exit(child: &mut Child, timeout: Duration) -> bool {
    let deadline = Instant::now() + timeout;
    loop {
        match child.try_wait() {
            Ok(Some(_)) => return true,
            Ok(None) => {
                let Some(remaining) = deadline.checked_duration_since(Instant::now()) else {
                    return false;
                };
                if remaining.is_zero() {
                    return false;
                }
                std::thread::sleep(remaining.min(Duration::from_millis(25)));
            }
            Err(_) => return true,
        }
    }
}

/// Reap a companion supervisor process with bounded escalation:
/// wait up to `graceful_timeout` after stdin EOF, escalate to SIGTERM on its
/// process group for up to `sigterm_timeout`, then SIGKILL and `wait()`.
pub(crate) fn reap_child_with_escalation(
    mut child: Child,
    graceful_timeout: Duration,
    sigterm_timeout: Duration,
) -> ReapOutcome {
    if poll_child_exit(&mut child, graceful_timeout) {
        return ReapOutcome::Graceful;
    }
    #[cfg(unix)]
    signal_child_group(child.id(), libc::SIGTERM);
    if poll_child_exit(&mut child, sigterm_timeout) {
        return ReapOutcome::Terminated;
    }
    #[cfg(unix)]
    signal_child_group(child.id(), libc::SIGKILL);
    let _ = child.kill();
    let _ = child.wait();
    ReapOutcome::Killed
}

impl Drop for Session {
    fn drop(&mut self) {
        self.alive.store(false, Ordering::SeqCst);
        if let Ok(mut guard) = self.stdin.lock() {
            // EOF retires this exact companion even if SheepStation crashes.
            // Never wait for Linux shutdown under the running-Mac mutex.
            drop(guard.take());
        }
        let live_token = self.live_token.take();
        if let Some(child) = self.child.take() {
            let _ = std::thread::Builder::new()
                .name("unclassic-reap".into())
                .spawn(move || {
                    let _ = reap_child_with_escalation(
                        child,
                        REAP_GRACEFUL_TIMEOUT,
                        REAP_SIGTERM_TIMEOUT,
                    );
                    drop(live_token);
                });
        }
    }
}

pub(crate) fn eligible_profile(profile: &vm::VmProfile) -> bool {
    profile.machine_target == "newworld"
        && profile.is_native_separate_newworld()
        && profile.os_target.as_deref() == Some("macos922")
        && profile.newworld_boot_role.as_deref() == Some(vm::NEWWORLD_BOOT_INSTALLED)
        && crate::system_architecture::effective(profile) != crate::system_architecture::NEWCLASSIC
}

pub(crate) fn selected(profile: &vm::VmProfile) -> Option<&str> {
    let installation = profile.unclassic.as_ref()?;
    (installation.enabled && eligible_profile(profile)).then_some(&installation.token)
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

/// Seed a per-VM writable copy of `<kit>/UnClassic.dsk` if present and not yet copied.
pub(crate) fn stage_apps_disk(
    kit_path: &std::path::Path,
    vm_dir: &std::path::Path,
) -> Result<Option<String>, String> {
    use std::io::{Read, Write};

    const MAX_UNCLASSIC_DISK_BYTES: u64 = 64 * 1024 * 1024;
    let src = kit_path.join("UnClassic.dsk");
    let src_meta = match std::fs::symlink_metadata(&src) {
        Ok(m) => m,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(None),
        Err(e) => return Err(format!("Could not inspect {}: {e}", src.display())),
    };
    if src_meta.file_type().is_symlink() || !src_meta.file_type().is_file() {
        return Err(format!("Refusing non-regular UnClassic.dsk at {}", src.display()));
    }
    if src_meta.len() > MAX_UNCLASSIC_DISK_BYTES {
        return Err(format!("Refusing oversized UnClassic.dsk at {}", src.display()));
    }
    let dest = vm_dir.join("unclassic-apps.dsk");
    match std::fs::symlink_metadata(&dest) {
        Ok(m) => {
            if m.file_type().is_symlink() || !m.file_type().is_file() {
                return Err(format!("Refusing non-regular {}", dest.display()));
            }
            return Ok(Some(dest.display().to_string()));
        }
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => {}
        Err(e) => return Err(format!("Could not inspect {}: {e}", dest.display())),
    }
    let mut opts = std::fs::OpenOptions::new();
    opts.read(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        opts.custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK);
    }
    let file = opts
        .open(&src)
        .map_err(|e| format!("Could not open UnClassic.dsk: {e}"))?;
    let mut bytes = Vec::new();
    file.take(MAX_UNCLASSIC_DISK_BYTES + 1)
        .read_to_end(&mut bytes)
        .map_err(|e| format!("Could not read UnClassic.dsk: {e}"))?;
    if bytes.len() as u64 > MAX_UNCLASSIC_DISK_BYTES {
        return Err(format!("Refusing oversized UnClassic.dsk at {}", src.display()));
    }
    crate::guest_tools::check_unclassic_disc(&bytes)?;

    let tmp = vm_dir.join(format!("unclassic-apps.{}.tmp", std::process::id()));
    let _ = std::fs::remove_file(&tmp);
    let mut out_opts = std::fs::OpenOptions::new();
    out_opts.write(true).create_new(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        out_opts.mode(0o644);
    }
    let mut out_file = out_opts
        .open(&tmp)
        .map_err(|e| format!("Could not stage {}: {e}", tmp.display()))?;
    if let Err(e) = out_file.write_all(&bytes).and_then(|_| out_file.sync_all()) {
        let _ = std::fs::remove_file(&tmp);
        return Err(format!("Could not write {}: {e}", tmp.display()));
    }
    if let Err(e) = std::fs::rename(&tmp, &dest) {
        let _ = std::fs::remove_file(&tmp);
        return Err(format!("Could not stage {}: {e}", dest.display()));
    }
    Ok(Some(dest.display().to_string()))
}

pub(crate) fn effective_exchange_disk<'a>(
    exchange: Option<&'a str>,
    optical: Option<&str>,
    companion: Option<&'a Session>,
    skip_unclassic_disk: bool,
) -> Option<&'a str> {
    if exchange.is_some() {
        return exchange;
    }
    if optical.is_some() || skip_unclassic_disk {
        return None;
    }
    companion.and_then(|s| s.apps_disk.as_deref())
}

pub(crate) fn attach_managed_runtime(
    command: &mut std::process::Command,
    vm_dir: &std::path::Path,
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

pub(crate) fn open_supervisor_stderr_log(
    runtime_dir: &std::path::Path,
) -> Result<std::fs::File, String> {
    let log_path = runtime_dir.join("uc-supervisor.log");
    if let Ok(meta) = std::fs::symlink_metadata(&log_path) {
        if meta.file_type().is_symlink() || !meta.file_type().is_file() {
            return Err(format!(
                "Refusing non-regular UnClassic supervisor log path '{}'",
                log_path.display()
            ));
        }
    }
    let mut opts = std::fs::OpenOptions::new();
    opts.write(true).create(true).truncate(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        opts.mode(0o600).custom_flags(libc::O_NOFOLLOW);
    }
    let file = opts.open(&log_path).map_err(|e| {
        format!(
            "Failed to open UnClassic supervisor log '{}': {e}",
            log_path.display()
        )
    })?;
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        file.set_permissions(std::fs::Permissions::from_mode(0o600))
            .map_err(|e| {
                format!(
                    "Failed to set permissions on UnClassic supervisor log '{}': {e}",
                    log_path.display()
                )
            })?;
    }
    Ok(file)
}

pub(crate) fn prepare(
    profile: &vm::VmProfile,
    vm_dir: &std::path::Path,
    app: Option<tauri::AppHandle>,
    prints_dir: Option<std::path::PathBuf>,
) -> Result<Option<Session>, String> {
    let Some(token) = selected(profile) else {
        return Ok(None);
    };
    let dir = ensure_runtime_dir(vm_dir)?;
    #[cfg(target_os = "macos")]
    if valid_token(token) {
        return runtime::start(token, vm_dir, &dir, app, prints_dir).map(Some);
    }
    let _ = (token, dir, app, prints_dir);
    Err("UnClassic is unavailable. Turn it off in Mac Settings → UnClassic to start without Linux apps.".into())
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
}

#[cfg(target_os = "macos")]
mod runtime {
    use super::*;
    use std::io::{BufRead, BufReader, Read};
    use std::path::PathBuf;
    use std::process::{Command, Stdio};
    use std::time::Duration;

    const FAILURE: &str = "UnClassic could not start. Check the installed UnClassic Linux Runtime in SheepStation Settings or turn off UnClassic in Mac Settings → UnClassic.";

    fn kit_paths() -> Result<(PathBuf, PathBuf, PathBuf), String> {
        let kit_path = crate::unclassic_runtime::resolved_runtime_dir().ok_or(FAILURE)?;
        let supervisor = kit_path.join("uc-supervisor");
        let appliance = kit_path.join("debian");
        if !supervisor.is_file() || !appliance.join("appliance.qcow2").is_file() {
            return Err(FAILURE.into());
        }
        Ok((kit_path, supervisor, appliance))
    }

    pub(super) fn install_token() -> Result<String, String> {
        let _ = kit_paths()?;
        let mut raw = [0u8; 16];
        std::fs::File::open("/dev/urandom")
            .and_then(|mut f| f.read_exact(&mut raw))
            .map_err(|_| FAILURE)?;
        let mut hex = String::with_capacity(32);
        for b in raw {
            use std::fmt::Write;
            let _ = write!(&mut hex, "{b:02x}");
        }
        Ok(hex)
    }

    pub(super) fn start(
        token: &str,
        vm_dir: &std::path::Path,
        runtime_dir: &std::path::Path,
        app: Option<tauri::AppHandle>,
        prints_dir: Option<std::path::PathBuf>,
    ) -> Result<Session, String> {
        let (kit_path, supervisor, appliance) = kit_paths()?;
        let apps_disk = stage_apps_disk(&kit_path, vm_dir)?;
        let mut cmd = Command::new(&supervisor);
        cmd.arg("--appliance")
            .arg(&appliance)
            .arg("--build")
            .arg(&kit_path)
            .arg("--runtime-dir")
            .arg(runtime_dir)
            .arg("--audio")
            .arg("--lazy")
            .arg("--idle-timeout")
            .arg("300")
            .arg("--approval-channel=stdio");
        if let Some(ref pd) = prints_dir {
            cmd.arg("--prints-dir").arg(pd);
        }
        let qemu_bin = kit_path.join("qemu").join("bin");
        let path_env = if qemu_bin.is_dir() {
            format!(
                "{}:/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin",
                qemu_bin.display()
            )
        } else {
            "/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin".to_string()
        };
        cmd.env_clear().env("PATH", path_env);
        for name in ["HOME", "USER", "TMPDIR", "LANG"] {
            if let Some(value) = std::env::var_os(name) {
                cmd.env(name, value);
            }
        }
        let stderr_log = open_supervisor_stderr_log(runtime_dir).map_err(|_| FAILURE)?;
        #[cfg(unix)]
        {
            use std::os::unix::process::CommandExt;
            // Place uc-supervisor in its own process group so Session::drop can
            // escalate SIGTERM/SIGKILL across the companion and its descendants.
            cmd.process_group(0);
        }
        let mut child = cmd
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::from(stderr_log))
            .spawn()
            .map_err(|_| FAILURE)?;
        let stdout = child.stdout.take().expect("piped supervisor output");
        let stdin = Arc::new(Mutex::new(child.stdin.take()));
        let alive = Arc::new(AtomicBool::new(true));
        let live_token = LiveCompanionToken::acquire();
        let session = Session {
            child: Some(child),
            stdin: Arc::clone(&stdin),
            alive: Arc::clone(&alive),
            token: token.to_string(),
            apps_disk,
            live_token: Some(live_token),
        };
        let (sender, receiver) = std::sync::mpsc::channel();
        std::thread::Builder::new()
            .name("unclassic-ready-and-approval".into())
            .spawn(move || {
                use std::io::Write;
                let mut reader = BufReader::new(stdout);
                let mut line = String::new();
                if reader.read_line(&mut line).is_err() {
                    return;
                }
                if sender.send(line.clone()).is_err() {
                    return;
                }
                while alive.load(Ordering::SeqCst) {
                    line.clear();
                    match reader.read_line(&mut line) {
                        Ok(0) | Err(_) => break,
                        Ok(_) => {
                            let Some(req) = parse_approval_request(&line) else {
                                continue;
                            };
                            let approved = if let Some(ref handle) = app {
                                if alive.load(Ordering::SeqCst) {
                                    use tauri_plugin_dialog::{
                                        DialogExt, MessageDialogButtons, MessageDialogKind,
                                    };
                                    let (title, msg, ok_label) = approval_dialog_copy(&req);
                                    handle
                                        .dialog()
                                        .message(msg)
                                        .title(title)
                                        .kind(MessageDialogKind::Warning)
                                        .buttons(MessageDialogButtons::OkCancelCustom(
                                            ok_label.to_string(),
                                            "Cancel".to_string(),
                                        ))
                                        .blocking_show()
                                } else {
                                    false
                                }
                            } else {
                                false
                            };
                            let reply = format_approval_reply(req.id, approved);
                            if let Ok(mut guard) = stdin.lock() {
                                if let Some(ref mut pipe) = *guard {
                                    let _ = pipe.write_all(reply.as_bytes());
                                    let _ = pipe.flush();
                                }
                            }
                        }
                    }
                }
            })
            .map_err(|_| FAILURE)?;
        let line = receiver
            .recv_timeout(Duration::from_secs(15))
            .map_err(|_| FAILURE)?;
        let ready = line.strip_suffix('\n').ok_or(FAILURE)?;
        let announced = ready.strip_prefix("READY ").ok_or(FAILURE)?;
        if announced.is_empty() {
            return Err(FAILURE.into());
        }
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

    impl Session {
        pub(crate) fn test_stub() -> Self {
            Self {
                child: None,
                stdin: Arc::new(Mutex::new(None)),
                alive: Arc::new(AtomicBool::new(false)),
                token: "a".repeat(32),
                apps_disk: None,
                live_token: None,
            }
        }
    }

    #[test]
    fn only_a_selected_installed_mac_is_eligible_for_unclassic() {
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
        assert!(eligible_profile(&mac));

        let mut old = profile();
        old.machine_target = "oldworld".into();
        assert!(!eligible_profile(&old));

        let mut wrong_os = profile();
        wrong_os.os_target = Some("macos921".into());
        assert!(!eligible_profile(&wrong_os));

        let mut installer = profile();
        installer.newworld_boot_role = Some("installer".into());
        assert!(!eligible_profile(&installer));

        let mut newclassic = profile();
        newclassic.system_architecture = Some("newclassic".into());
        assert!(!eligible_profile(&newclassic));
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
    fn deterministic_runtime_dir_is_attached_to_managed_launch() {
        use std::os::unix::fs::PermissionsExt;

        let vm_dir = std::env::temp_dir().join(format!("uc-mac-dir-test-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&vm_dir);
        std::fs::create_dir_all(&vm_dir).unwrap();

        let mut cmd = std::process::Command::new("/bin/echo");
        let dir = attach_managed_runtime(&mut cmd, &vm_dir).unwrap();
        assert_eq!(dir, std::fs::canonicalize(&vm_dir).unwrap().join("unclassic"));
        let mode = std::fs::metadata(&dir).unwrap().permissions().mode() & 0o777;
        assert_eq!(mode, 0o700);
        let args: Vec<String> = cmd
            .get_args()
            .map(|a| a.to_string_lossy().into_owned())
            .collect();
        let expected_dir_arg = format!("NS_UNCLASSIC_DIR={}", dir.display());
        assert_eq!(args, vec!["--setenv", expected_dir_arg.as_str()]);

        let _ = std::fs::remove_dir_all(&vm_dir);
    }

    #[test]
    fn effective_exchange_disk_respects_user_exchange_and_optical_and_uses_session_apps_disk() {
        let session_without = Session {
            child: None,
            stdin: Arc::new(Mutex::new(None)),
            alive: Arc::new(AtomicBool::new(false)),
            token: "a".repeat(32),
            apps_disk: None,
            live_token: None,
        };
        assert_eq!(effective_exchange_disk(None, None, Some(&session_without), false), None);

        let session_with = Session {
            child: None,
            stdin: Arc::new(Mutex::new(None)),
            alive: Arc::new(AtomicBool::new(false)),
            token: "a".repeat(32),
            apps_disk: Some("/tmp/vm/unclassic-apps.dsk".into()),
            live_token: None,
        };
        assert_eq!(
            effective_exchange_disk(None, None, Some(&session_with), false),
            Some("/tmp/vm/unclassic-apps.dsk")
        );
        assert_eq!(
            effective_exchange_disk(None, None, Some(&session_with), true),
            None
        );
        assert_eq!(
            effective_exchange_disk(None, Some("/tmp/macos922.iso"), Some(&session_with), false),
            None
        );
        assert_eq!(
            effective_exchange_disk(Some("/tmp/user-exchange.dsk"), None, Some(&session_with), false),
            Some("/tmp/user-exchange.dsk")
        );
        assert_eq!(
            effective_exchange_disk(Some("/tmp/user-exchange.dsk"), None, Some(&session_with), true),
            Some("/tmp/user-exchange.dsk")
        );
        assert_eq!(
            effective_exchange_disk(
                Some("/tmp/user-exchange.dsk"),
                Some("/tmp/macos922.iso"),
                Some(&session_with),
                false
            ),
            Some("/tmp/user-exchange.dsk")
        );
        assert_eq!(effective_exchange_disk(None, None, None, false), None);
    }

    #[test]
    fn stage_apps_disk_copies_once_and_preserves_existing_per_vm_disk() {
        let base = std::env::temp_dir().join(format!("uc-apps-disk-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&base);
        let kit = base.join("kit");
        let vm = base.join("vm");
        std::fs::create_dir_all(&kit).unwrap();
        std::fs::create_dir_all(&vm).unwrap();

        assert_eq!(stage_apps_disk(&kit, &vm).unwrap(), None);

        std::fs::write(kit.join("UnClassic.dsk"), b"INVALID-DSK").unwrap();
        assert!(stage_apps_disk(&kit, &vm).is_err());
        assert!(!vm.join("unclassic-apps.dsk").exists());

        let valid_disk = crate::guest_tools::synthetic_unclassic_disc();
        std::fs::write(kit.join("UnClassic.dsk"), &valid_disk).unwrap();
        let staged = stage_apps_disk(&kit, &vm).unwrap().unwrap();
        let staged_path = std::path::Path::new(&staged);
        assert_eq!(staged_path, vm.join("unclassic-apps.dsk"));
        assert_eq!(std::fs::read(staged_path).unwrap(), valid_disk);

        // Mutate the per-VM disk and re-stage; existing shortcuts must be preserved.
        std::fs::write(staged_path, b"USER-MODIFIED").unwrap();
        let restaged = stage_apps_disk(&kit, &vm).unwrap().unwrap();
        assert_eq!(restaged, staged);
        assert_eq!(std::fs::read(staged_path).unwrap(), b"USER-MODIFIED");

        let _ = std::fs::remove_dir_all(&base);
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
        assert!(resolved.is_absolute());
        let _ = std::fs::remove_dir_all(&resolved);
        let _ = std::fs::remove_dir_all(&long_vm_dir);
    }

    #[test]
    fn approval_request_parsing_and_formatting_fail_closed() {
        let req = parse_approval_request(
            "APPROVAL_REQ {\"id\":7,\"op\":\"install\",\"flatpak_id\":\"org.gnome.Calculator\",\"title\":\"Calculator\"}\n",
        )
        .unwrap();
        assert_eq!(req.id, 7);
        assert_eq!(req.op, "install");
        assert_eq!(req.flatpak_id, "org.gnome.Calculator");
        let (title, msg, ok_label) = approval_dialog_copy(&req);
        assert_eq!(title, "Install Calculator from Flathub?");
        assert!(msg.contains("org.gnome.Calculator"));
        assert_eq!(ok_label, "Install");
        assert_eq!(
            format_approval_reply(7, true),
            "APPROVAL_RES {\"approved\":true,\"id\":7}\n"
        );

        for bad in [
            "READY /tmp/rt\n",
            "APPROVAL_REQ {\"id\":0,\"op\":\"install\",\"flatpak_id\":\"org.gnome.Calculator\"}\n",
            "APPROVAL_REQ {\"id\":2,\"op\":\"exec\",\"flatpak_id\":\"org.gnome.Calculator\"}\n",
            "APPROVAL_REQ {\"id\":3,\"op\":\"install\",\"flatpak_id\":\"../evil\"}\n",
            "APPROVAL_REQ not-json\n",
        ] {
            assert!(parse_approval_request(bad).is_none(), "{bad}");
        }
    }

    #[test]
    fn supervisor_stderr_log_creates_truncated_0600_file_and_rejects_symlink() {
        use std::io::Write;
        #[cfg(unix)]
        use std::os::unix::fs::PermissionsExt;

        let base = std::env::temp_dir().join(format!("uc-stderr-log-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&base);
        std::fs::create_dir_all(&base).unwrap();

        let log_path = base.join("uc-supervisor.log");
        std::fs::write(&log_path, b"stale diagnostic content").unwrap();
        #[cfg(unix)]
        std::fs::set_permissions(&log_path, std::fs::Permissions::from_mode(0o644)).unwrap();

        let mut f = open_supervisor_stderr_log(&base).unwrap();
        writeln!(f, "fresh line").unwrap();
        drop(f);

        assert_eq!(std::fs::read_to_string(&log_path).unwrap(), "fresh line\n");
        #[cfg(unix)]
        {
            let mode = std::fs::metadata(&log_path).unwrap().permissions().mode() & 0o777;
            assert_eq!(mode, 0o600);

            std::fs::remove_file(&log_path).unwrap();
            let target = base.join("target.log");
            std::fs::write(&target, b"do not touch").unwrap();
            std::os::unix::fs::symlink(&target, &log_path).unwrap();
            assert!(open_supervisor_stderr_log(&base).is_err());
            assert_eq!(std::fs::read_to_string(&target).unwrap(), "do not touch");
        }

        let _ = std::fs::remove_dir_all(&base);
    }

    #[test]
    fn live_companion_token_tracks_reap_lifecycle_and_unblocks_waiters() {
        crate::vm::test_without_library_override(|| {
            let token = LiveCompanionToken::acquire();
            assert!(has_live_companions());
            assert!(!wait_for_reapers(Duration::from_millis(20)));
            let releaser = std::thread::spawn(move || {
                std::thread::sleep(Duration::from_millis(30));
                drop(token);
            });
            assert!(wait_for_reapers(Duration::from_secs(2)));
            releaser.join().unwrap();
            assert!(!has_live_companions());
        });
    }

    #[cfg(unix)]
    #[test]
    fn reap_child_with_escalation_handles_graceful_sigterm_and_sigkill() {
        use std::io::{BufRead, BufReader};
        use std::os::unix::process::CommandExt;
        use std::process::Stdio;

        // 1. Graceful exit within graceful_timeout requires no signals.
        let mut cmd = std::process::Command::new("/bin/sh");
        cmd.args(["-c", "exit 0"]).process_group(0);
        let child = cmd.spawn().unwrap();
        assert_eq!(
            reap_child_with_escalation(child, Duration::from_secs(2), Duration::from_secs(1)),
            ReapOutcome::Graceful
        );

        // 2. Process that blocks until SIGTERM exits cleanly during SIGTERM window.
        let mut cmd = std::process::Command::new("/bin/sh");
        cmd.args([
            "-c",
            "trap 'exit 0' TERM; echo ready; while true; do sleep 1; done",
        ])
        .stdout(Stdio::piped())
        .process_group(0);
        let mut child = cmd.spawn().unwrap();
        let mut ready = String::new();
        BufReader::new(child.stdout.take().unwrap())
            .read_line(&mut ready)
            .unwrap();
        assert_eq!(ready.trim(), "ready");
        assert_eq!(
            reap_child_with_escalation(child, Duration::from_millis(60), Duration::from_secs(2)),
            ReapOutcome::Terminated
        );

        // 3. Process that ignores SIGTERM is escalated to SIGKILL and reaped cleanly.
        let mut cmd = std::process::Command::new("/bin/sh");
        cmd.args([
            "-c",
            "trap '' TERM; echo ready; while true; do sleep 1; done",
        ])
        .stdout(Stdio::piped())
        .process_group(0);
        let mut child = cmd.spawn().unwrap();
        let mut ready = String::new();
        BufReader::new(child.stdout.take().unwrap())
            .read_line(&mut ready)
            .unwrap();
        assert_eq!(ready.trim(), "ready");
        let pid = child.id() as libc::pid_t;
        assert_eq!(
            reap_child_with_escalation(
                child,
                Duration::from_millis(60),
                Duration::from_millis(120)
            ),
            ReapOutcome::Killed
        );
        // After SIGKILL + wait(), PID must no longer exist in our process table.
        assert_eq!(unsafe { libc::kill(pid, 0) }, -1);
    }
}
