#![allow(unused_imports, dead_code)]
use crate::boot_admission::LaunchQueueState;
use crate::commands::{
    lifecycle::*, menus::*, optical::*, rpc::*, snapshots::*, staging::*, volumes::*,
};
use crate::error::{
    CommandError, CommandErrorCode, LaunchError, RpcOpError, SnapshotOpError, StagingOpError,
    VolumeOpError,
};
use crate::supervisor::*;
use crate::vm::{CreateVmRequest, VmProfile};
use crate::PROJECT_REPO_URL;
use crate::{
    acknowledgements, app_updater, boot_admission, bug_report, console_frame, dock_emblem,
    emulator_locator, engine_identity, full_state, guest_services, guest_settings, guest_tools,
    mac_pointer, machine_type, manifest_store, media_devices, media_health, native_target,
    newclassic_snapshot, nvram_cli, nvram_ownership, nvram_reset, prefs, printer,
    ram_policy, rpc_client, sheepvm_import, shutdown_watch, snapshots, software_update,
    system_architecture, unclassic, unclassic_mac, unclassic_runtime, vde_setup, vm, volumes,
};
use std::collections::{HashMap, HashSet};
use std::io::{BufRead, BufReader, Read, Write};
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::sync::{
    atomic::{AtomicBool, AtomicU64, Ordering},
    Arc, Condvar, Mutex,
};
use tauri::{Emitter, Manager, State};

/// The process the engine authorises for console input and frame RPCs (`NS_CONSOLE_OWNER_PID`,
/// checked by `rpc_server.cpp` against the Unix-socket peer). Normally this app. A `ui-test`
/// acceptance `launch --console-owner-pid` hands it to the harness that spawned the acceptance
/// process (direct parent or grandparent when supervised via `LaunchCustody`, #29), so
/// `ui-test` harnesses can drive the guest over RPC input and SHM frames without VNC.
/// Bound: compiled only with `ui-test`, settable once, and only to this process's own parent
/// or grandparent (see `acceptance_console_owner`), so shipping builds always name this app.
/// It does not widen the engine's same-UID check, and it does not authorise PID 0/1 or any
/// unrelated process.
#[cfg(feature = "ui-test")]
pub(crate) static CONSOLE_OWNER_OVERRIDE: std::sync::OnceLock<u32> = std::sync::OnceLock::new();
pub(crate) fn console_owner_pid() -> u32 {
    #[cfg(feature = "ui-test")]
    if let Some(pid) = CONSOLE_OWNER_OVERRIDE.get() {
        return *pid;
    }
    std::process::id()
}

pub(crate) fn parent_pid_of(pid: u32) -> Option<u32> {
    if pid <= 1 {
        return None;
    }
    let output = Command::new("ps")
        .args(["-o", "ppid=", "-p", &pid.to_string()])
        .output()
        .ok()?;
    if !output.status.success() {
        return None;
    }
    let ppid = String::from_utf8_lossy(&output.stdout)
        .trim()
        .parse::<u32>()
        .ok()?;
    (ppid > 1).then_some(ppid)
}

/// Parses `--console-owner-pid PID` for acceptance `launch`. Refused outside `ui-test` builds and
/// for any PID other than this process's parent or grandparent (`LaunchCustody`).
pub(crate) fn acceptance_console_owner(args: &[String]) -> Result<Option<u32>, String> {
    let Some(text) = args
        .windows(2)
        .find(|pair| pair[0] == "--console-owner-pid")
        .map(|pair| pair[1].clone())
    else {
        if args.iter().any(|arg| arg == "--console-owner-pid") {
            return Err("--console-owner-pid requires a PID".to_string());
        }
        return Ok(None);
    };
    let pid: u32 = text
        .parse()
        .map_err(|_| format!("--console-owner-pid: not a PID: {text}"))?;
    let parent = std::os::unix::process::parent_id();
    let grandparent = if pid == parent || pid <= 1 {
        None
    } else {
        parent_pid_of(parent)
    };
    check_console_owner_pid(pid, parent, grandparent)?;
    #[cfg(feature = "ui-test")]
    {
        Ok(Some(pid))
    }
    #[cfg(not(feature = "ui-test"))]
    {
        Err("--console-owner-pid is available only in ui-test builds".to_string())
    }
}

pub(crate) fn check_console_owner_pid(
    pid: u32,
    parent: u32,
    grandparent: Option<u32>,
) -> Result<(), String> {
    let matches_parent = pid > 1 && pid == parent;
    let matches_grandparent = pid > 1 && grandparent.is_some_and(|gp| gp > 1 && pid == gp);
    if !matches_parent && !matches_grandparent {
        return Err(format!(
            "--console-owner-pid {pid} must be the acceptance process's parent ({parent}) or grandparent"
        ));
    }
    Ok(())
}

pub(crate) fn acceptance_arg(args: &[String], name: &str) -> Result<String, String> {
    args.windows(2)
        .find(|pair| pair[0] == name)
        .map(|pair| pair[1].clone())
        .ok_or_else(|| format!("missing required {}", name))
}

pub(crate) fn acceptance_env(args: &[String]) -> Result<HashMap<String, String>, String> {
    let mut vars = HashMap::new();
    for (index, arg) in args.iter().enumerate() {
        if arg != "--env" {
            continue;
        }
        let assignment = args
            .get(index + 1)
            .ok_or("--env requires KEY=VALUE".to_string())?;
        let (key, value) = assignment
            .split_once('=')
            .ok_or("--env requires KEY=VALUE".to_string())?;
        vars.insert(key.to_string(), value.to_string());
    }
    Ok(vars)
}

pub fn acceptance_emit(payload: serde_json::Value) {
    println!("{}", payload);
    std::io::stdout().flush().ok();
}

pub(crate) fn is_valid_install_claim_token(token: &str) -> bool {
    token.len() == 32 && token.bytes().all(|b| matches!(b, b'0'..=b'9' | b'a'..=b'f'))
}

pub(crate) struct InstallClaimReceiptGuard {
    path: Option<PathBuf>,
}

impl InstallClaimReceiptGuard {
    pub(crate) fn remove(&mut self) {
        if let Some(path) = self.path.take() {
            let _ = std::fs::remove_file(path);
        }
    }
}

impl Drop for InstallClaimReceiptGuard {
    fn drop(&mut self) {
        self.remove();
    }
}

fn require_regular_unlinked_file(path: &Path, label: &str) -> Result<std::fs::Metadata, String> {
    let meta = std::fs::symlink_metadata(path)
        .map_err(|e| format!("Cannot stat {label} '{}': {e}", path.display()))?;
    if meta.file_type().is_symlink() || !meta.is_file() {
        return Err(format!("{label} must be a non-symlink regular file: {}", path.display()));
    }
    #[cfg(unix)]
    {
        use std::os::unix::fs::MetadataExt;
        if meta.nlink() != 1 {
            return Err(format!("{label} must not be hard-linked: {}", path.display()));
        }
    }
    Ok(meta)
}

#[cfg(unix)]
fn fstat_fd(fd: std::os::unix::io::RawFd, label: &str) -> Result<libc::stat, String> {
    let mut st: libc::stat = unsafe { std::mem::zeroed() };
    if unsafe { libc::fstat(fd, &mut st) } != 0 {
        return Err(format!(
            "Cannot fstat {label} fd {fd}: {}",
            std::io::Error::last_os_error()
        ));
    }
    Ok(st)
}

pub(crate) fn verify_install_claim_env(
    vm_home: &Path,
    system_disk: Option<&str>,
    claim_fds: Option<&str>,
    claim_disk: Option<&str>,
) -> Result<(), String> {
    let home_meta = std::fs::symlink_metadata(vm_home)
        .map_err(|e| format!("Cannot stat Mac home '{}': {e}", vm_home.display()))?;
    if home_meta.file_type().is_symlink() || !home_meta.is_dir() {
        return Err(format!("Mac home must be a non-symlink directory: {}", vm_home.display()));
    }
    let canonical_home = std::fs::canonicalize(vm_home)
        .map_err(|e| format!("Cannot canonicalize Mac home '{}': {e}", vm_home.display()))?;

    if let Some(disk_str) = claim_disk {
        if disk_str.is_empty() {
            return Err("NS_E2E_INSTALL_CLAIM_DISK must not be empty".to_string());
        }
        let sys_disk = system_disk
            .filter(|s| !s.is_empty())
            .ok_or_else(|| "Mac profile has no system_disk for NS_E2E_INSTALL_CLAIM_DISK".to_string())?;
        let claim_path = Path::new(disk_str);
        let claim_meta = require_regular_unlinked_file(claim_path, "NS_E2E_INSTALL_CLAIM_DISK")?;
        let sys_meta = require_regular_unlinked_file(Path::new(sys_disk), "profile system_disk")?;
        #[cfg(unix)]
        {
            use std::os::unix::fs::MetadataExt;
            if (claim_meta.dev(), claim_meta.ino()) != (sys_meta.dev(), sys_meta.ino()) {
                return Err("NS_E2E_INSTALL_CLAIM_DISK does not match Mac system_disk inode".to_string());
            }
        }
        let canonical_disk = std::fs::canonicalize(claim_path)
            .map_err(|e| format!("Cannot canonicalize NS_E2E_INSTALL_CLAIM_DISK: {e}"))?;
        if !canonical_disk.starts_with(&canonical_home) {
            return Err("NS_E2E_INSTALL_CLAIM_DISK is outside Mac home".to_string());
        }
    }

    if let Some(fds_str) = claim_fds {
        let (home_fd_str, disk_fd_str) = fds_str
            .split_once(',')
            .ok_or_else(|| "NS_E2E_INSTALL_CLAIM_FDS must be '<home_fd>,<disk_fd>'".to_string())?;
        if disk_fd_str.contains(',') {
            return Err("NS_E2E_INSTALL_CLAIM_FDS must contain exactly two descriptors".to_string());
        }
        let home_fd: i32 = home_fd_str
            .trim()
            .parse()
            .map_err(|_| "Invalid home descriptor in NS_E2E_INSTALL_CLAIM_FDS".to_string())?;
        let disk_fd: i32 = disk_fd_str
            .trim()
            .parse()
            .map_err(|_| "Invalid disk descriptor in NS_E2E_INSTALL_CLAIM_FDS".to_string())?;
        if home_fd < 3 || disk_fd < 3 {
            return Err("NS_E2E_INSTALL_CLAIM_FDS descriptors must be >= 3".to_string());
        }
        let sys_disk = system_disk
            .filter(|s| !s.is_empty())
            .ok_or_else(|| "Mac profile has no system_disk for NS_E2E_INSTALL_CLAIM_FDS".to_string())?;
        let sys_meta = require_regular_unlinked_file(Path::new(sys_disk), "profile system_disk")?;

        #[cfg(unix)]
        {
            use std::os::unix::fs::MetadataExt;
            let st_home = fstat_fd(home_fd, "install claim home")?;
            if (st_home.st_mode & libc::S_IFMT) != libc::S_IFDIR {
                return Err("NS_E2E_INSTALL_CLAIM_FDS home_fd is not a directory".to_string());
            }
            if (st_home.st_dev as u64, st_home.st_ino as u64) != (home_meta.dev(), home_meta.ino()) {
                return Err("NS_E2E_INSTALL_CLAIM_FDS home_fd does not match Mac home".to_string());
            }
            let st_disk = fstat_fd(disk_fd, "install claim disk")?;
            if (st_disk.st_mode & libc::S_IFMT) != libc::S_IFREG || st_disk.st_nlink != 1 {
                return Err("NS_E2E_INSTALL_CLAIM_FDS disk_fd is not a private regular file".to_string());
            }
            if (st_disk.st_dev as u64, st_disk.st_ino as u64) != (sys_meta.dev(), sys_meta.ino()) {
                return Err("NS_E2E_INSTALL_CLAIM_FDS disk_fd does not match Mac system_disk".to_string());
            }
        }
        #[cfg(not(unix))]
        let _ = (&home_meta, &sys_meta);
    }

    Ok(())
}

fn read_install_claim_from_env(
    vm_home: &Path,
    system_disk: Option<&str>,
) -> Result<Option<String>, String> {
    let token = std::env::var("NS_E2E_INSTALL_CLAIM_TOKEN").ok();
    let fds = std::env::var("NS_E2E_INSTALL_CLAIM_FDS").ok();
    let disk = std::env::var("NS_E2E_INSTALL_CLAIM_DISK").ok();
    match token {
        None => {
            if fds.is_some() || disk.is_some() {
                return Err(
                    "NS_E2E_INSTALL_CLAIM_TOKEN is required when claim FDs or disk are set"
                        .to_string(),
                );
            }
            Ok(None)
        }
        Some(token) => {
            if !is_valid_install_claim_token(&token) {
                return Err(
                    "NS_E2E_INSTALL_CLAIM_TOKEN must be 32 lowercase hex characters".to_string()
                );
            }
            verify_install_claim_env(vm_home, system_disk, fds.as_deref(), disk.as_deref())?;
            Ok(Some(token))
        }
    }
}

pub(crate) fn write_install_claim_receipt(
    vm_home: &Path,
    token: &str,
    emulator_pid: u32,
    log_path: &Path,
) -> Result<InstallClaimReceiptGuard, String> {
    if !is_valid_install_claim_token(token) {
        return Err("NS_E2E_INSTALL_CLAIM_TOKEN must be 32 lowercase hex characters".to_string());
    }
    let logs_dir = vm_home.join("logs");
    let logs_meta = std::fs::symlink_metadata(&logs_dir)
        .map_err(|e| format!("Cannot stat Mac logs dir '{}': {e}", logs_dir.display()))?;
    if logs_meta.file_type().is_symlink() || !logs_meta.is_dir() {
        return Err(format!("Mac logs dir must be a non-symlink directory: {}", logs_dir.display()));
    }
    let canonical_logs = std::fs::canonicalize(&logs_dir)
        .map_err(|e| format!("Cannot canonicalize Mac logs dir: {e}"))?;

    let log_meta = std::fs::symlink_metadata(log_path)
        .map_err(|e| format!("Cannot stat Mac log file '{}': {e}", log_path.display()))?;
    if log_meta.file_type().is_symlink() || !log_meta.is_file() {
        return Err(format!("Mac log file must be a non-symlink regular file: {}", log_path.display()));
    }
    let parent = log_path
        .parent()
        .ok_or_else(|| "Mac log file has no parent directory".to_string())?;
    let parent_meta = std::fs::symlink_metadata(parent)
        .map_err(|e| format!("Cannot stat Mac log parent '{}': {e}", parent.display()))?;
    if parent_meta.file_type().is_symlink() || !parent_meta.is_dir() {
        return Err(format!("Mac log parent must not be a symlink: {}", parent.display()));
    }
    let canonical_parent = std::fs::canonicalize(parent)
        .map_err(|e| format!("Cannot canonicalize Mac log parent: {e}"))?;
    if canonical_parent != canonical_logs {
        return Err(format!(
            "Mac log file '{}' is outside '{}'",
            log_path.display(),
            canonical_logs.display()
        ));
    }
    let file_name = log_path
        .file_name()
        .ok_or_else(|| "Mac log file has no file name".to_string())?;
    let canonical_log = canonical_logs.join(file_name);

    let receipt_path = vm_home.join(format!(".acceptance-install-claim-{token}.json"));
    let tmp_path = vm_home.join(format!(
        ".acceptance-install-claim-{token}.json.tmp.{}",
        std::process::id()
    ));
    let payload = serde_json::to_vec(&serde_json::json!({
        "token": token,
        "supervisor_pid": std::process::id(),
        "emulator_pid": emulator_pid,
        "log_path": canonical_log,
    }))
    .map_err(|e| format!("Cannot serialize install claim receipt: {e}"))?;

    let _ = std::fs::remove_file(&tmp_path);
    let mut opts = std::fs::OpenOptions::new();
    opts.write(true).create_new(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        opts.mode(0o600).custom_flags(libc::O_NOFOLLOW);
    }
    let mut file = opts
        .open(&tmp_path)
        .map_err(|e| format!("Cannot create install claim temp file: {e}"))?;
    if let Err(e) = file.write_all(&payload).and_then(|()| file.sync_all()) {
        drop(file);
        let _ = std::fs::remove_file(&tmp_path);
        return Err(format!("Cannot write install claim temp file: {e}"));
    }
    drop(file);
    std::fs::rename(&tmp_path, &receipt_path).map_err(|e| {
        let _ = std::fs::remove_file(&tmp_path);
        format!("Cannot publish install claim receipt: {e}")
    })?;
    Ok(InstallClaimReceiptGuard {
        path: Some(receipt_path),
    })
}

// Darwin checks the last writer PID. The owner writes one bounded request
// at a time. Only this CLI reads the real engine reply, on a dedicated
// connection authenticated against the launch receipt before dispatch.
#[cfg(feature = "ui-test")]
struct OwnerDrive(rpc_client::RpcClient);

#[cfg(feature = "ui-test")]
impl OpticalDrive for OwnerDrive {
    fn stats(&mut self) -> Result<String, String> {
        acceptance_emit(serde_json::json!({"event": "opticalStats"}));
        self.0.read_owner_reply(rpc_client::METHOD_GET_STATS)
    }
    fn insert(&mut self, path: &str) -> Result<String, String> {
        acceptance_emit(serde_json::json!({"event": "opticalInsert", "path": path}));
        self.0.read_owner_reply(rpc_client::METHOD_OPTICAL_INSERT)
    }
    fn eject(&mut self) -> Result<String, String> {
        acceptance_emit(serde_json::json!({"event": "opticalEject"}));
        self.0.read_owner_reply(rpc_client::METHOD_OPTICAL_EJECT)
    }
}

#[cfg(feature = "ui-test")]
impl VolumeControlRpc for OwnerDrive {
    fn stats(&mut self) -> Result<String, String> {
        acceptance_emit(serde_json::json!({"event": "volumeStats"}));
        self.0.with_read_timeout(std::time::Duration::from_secs(2), |c| {
            c.read_owner_reply(rpc_client::METHOD_GET_STATS)
        })
    }
    fn list_volumes(&mut self) -> Result<String, String> {
        acceptance_emit(serde_json::json!({"event": "volumeList"}));
        self.0.with_read_timeout(VOLUME_LIST_TIMEOUT, |c| {
            c.read_owner_reply(rpc_client::METHOD_VOLUME_LIST)
        })
    }
    fn attach_volume(&mut self, path: &str, read_only: bool) -> Result<String, String> {
        acceptance_emit(serde_json::json!({
            "event": "volumeAttach", "path": path, "readOnly": read_only
        }));
        self.0.with_read_timeout(VOLUME_RPC_TIMEOUT, |c| {
            c.read_owner_reply(rpc_client::METHOD_VOLUME_ATTACH)
        })
    }
    fn detach_volume(&mut self, path: &str) -> Result<String, String> {
        acceptance_emit(serde_json::json!({"event": "volumeDetach", "path": path}));
        self.0.with_read_timeout(VOLUME_RPC_TIMEOUT, |c| {
            c.read_owner_reply(rpc_client::METHOD_VOLUME_DETACH)
        })
    }
}

enum DiscRpc {
    Direct(rpc_client::RpcClient),
    #[cfg(feature = "ui-test")]
    Owner(OwnerDrive),
}

impl DiscRpc {
    fn connect(args: &[String], id: &str, with_rom: bool) -> Result<(Self, Option<vm::MediaRom>), String> {
        let dir = vm::vm_dir_for(id);
        if acceptance_console_owner(args)?.is_some() {
            #[cfg(feature = "ui-test")]
            {
                use std::os::fd::AsFd;
                let fd = std::io::stdin().as_fd().try_clone_to_owned().map_err(|e| e.to_string())?;
                let stream = std::os::unix::net::UnixStream::from(fd);
                let path = std::fs::read_to_string(dir.join("rpc_socket")).map_err(|e| e.to_string())?;
                let peer = stream.peer_addr().map_err(|e| e.to_string())?;
                if peer.as_pathname() != Some(std::path::Path::new(path.trim())) {
                    return Err("SheepStation Disc socket does not belong to this Mac".into());
                }
                let client = rpc_client::RpcClient::from_console_owner(stream)?;
                let rom = if with_rom { Some(external_live_rom(id, &client)?) } else { None };
                return Ok((Self::Owner(OwnerDrive(client)), rom));
            }
        }
        let client = rpc_client::RpcClient::connect_from_vm(&dir)
            .map_err(|err| format!("{GUEST_TOOLS_NOT_RUNNING} ({err})"))?;
        let rom = if with_rom { Some(external_live_rom(id, &client)?) } else { None };
        Ok((Self::Direct(client), rom))
    }

    fn as_volume_rpc(&mut self) -> &mut dyn VolumeControlRpc {
        match self {
            Self::Direct(c) => c,
            #[cfg(feature = "ui-test")]
            Self::Owner(d) => d,
        }
    }

    fn as_optical_drive(&mut self) -> &mut dyn OpticalDrive {
        match self {
            Self::Direct(c) => c,
            #[cfg(feature = "ui-test")]
            Self::Owner(d) => d,
        }
    }
}

// Only the two optical commands can borrow a dedicated, already connected
// socket from the UI harness. Never change the running engine's owner.
// Bind the endpoint to this live launch before trusting even an eject reply.
fn optical_client(
    args: &[String], id: &str, insert: bool,
) -> Result<(Box<dyn OpticalDrive>, Option<vm::MediaRom>), String> {
    let dir = vm::vm_dir_for(id);
    if acceptance_console_owner(args)?.is_some() {
        #[cfg(feature = "ui-test")]
        {
            use std::os::fd::AsFd;
            let fd = std::io::stdin().as_fd().try_clone_to_owned().map_err(|e| e.to_string())?;
            let stream = std::os::unix::net::UnixStream::from(fd);
            let path = std::fs::read_to_string(dir.join("rpc_socket")).map_err(|e| e.to_string())?;
            let peer = stream.peer_addr().map_err(|e| e.to_string())?;
            if peer.as_pathname() != Some(std::path::Path::new(path.trim())) {
                return Err("Optical socket does not belong to this Mac".into());
            }
            let client = rpc_client::RpcClient::from_console_owner(stream)?;
            let rom = external_live_rom(id, &client)?;
            return Ok((Box::new(OwnerDrive(client)), Some(rom)));
        }
    }
    let client = rpc_client::RpcClient::connect_from_vm(&dir)?;
    let rom = if insert { Some(external_live_rom(id, &client)?) } else { None };
    Ok((Box::new(client), rom))
}

/// Explicit non-GUI surface for #475's packaged lifecycle gate. It calls the same production
/// create/launch/restart/mark-installed functions as Tauri commands, but keeps all VM state under
/// a caller-supplied isolated library. Guest interaction is authentic ADB, driven over RPC input
/// and SHM frames when a ui-test `launch` names the harness as console owner (#29).
pub fn run_acceptance_cli(args: &[String]) -> Result<i32, String> {
    let command = args.first().ok_or(
        "usage: silicon-sheep --acceptance <create|profile|set-system-architecture|revert-newclassic-snapshot|delete-newclassic-snapshot|set-graphics-adapter|set-sheepssl|set-sheepssl-simplify|mark-installed|set-shared-folder|disconnect-shared-folder|plan-import|plan-backup|backup|list-backups|restore|retain-snapshot|create-work-disk|create-exchange|plan-removable-import|import-removable|reconnect-removable|disconnect-exchange|import-exchange|export-exchange|insert-optical|insert-guest-tools|insert-sheepstation-disc|detach-sheepstation-disc|eject-optical|volume-probe|launch> ...".to_string(),
    )?;
    let library =
        vm::set_acceptance_vm_library(Path::new(&acceptance_arg(args, "--library")?).into())?;

    match command.as_str() {
        "create" => {
            let request_path = acceptance_arg(args, "--request")?;
            let request: CreateVmRequest = serde_json::from_slice(
                &std::fs::read(&request_path)
                    .map_err(|e| format!("Could not read create request: {}", e))?,
            )
            .map_err(|e| format!("Could not parse create request: {}", e))?;
            let profile = create_vm_impl(request)?;
            acceptance_emit(serde_json::json!({
                "event": "created",
                "library": library,
                "profile": profile,
            }));
            Ok(0)
        }
        // #3013 part 3: the existing-Mac offer's production seams (the WebView calls the same
        // functions through its commands). "Not Now" persists nothing, so it needs no seam.
        "su-offers" => {
            let offers = software_update::offers(&HashSet::new(), &HashSet::new());
            acceptance_emit(serde_json::json!({"event": "suOffers", "offers": offers}));
            Ok(0)
        }
        "su-apply" => {
            let receipt = software_update::apply_offer(&acceptance_arg(args, "--id")?, false)?;
            acceptance_emit(serde_json::json!({"event": "suApplied", "receipt": receipt}));
            Ok(0)
        }
        "su-decline" => {
            let receipt = software_update::decline_offer(&acceptance_arg(args, "--id")?)?;
            acceptance_emit(serde_json::json!({"event": "suDeclined", "receipt": receipt}));
            Ok(0)
        }
        "profile" => {
            let profile = vm::get_profile(&acceptance_arg(args, "--id")?)?;
            acceptance_emit(serde_json::json!({"event": "profile", "profile": profile}));
            Ok(0)
        }
        "create-spare" => {
            let id = acceptance_arg(args, "--id")?;
            let name = args
                .windows(2)
                .find(|pair| pair[0] == "--name")
                .map(|pair| pair[1].clone());
            let profile = vm::create_spare_mac_profile(&id, name.as_deref())?;
            acceptance_emit(serde_json::json!({
                "event": "spareCreated",
                "library": library,
                "profile": profile,
            }));
            Ok(0)
        }
        "spare-has-changes" => {
            let id = acceptance_arg(args, "--id")?;
            let changed = vm::spare_mac_has_changes(&id)?;
            acceptance_emit(serde_json::json!({
                "event": "spareHasChanges",
                "id": id,
                "changed": changed,
            }));
            Ok(0)
        }
        "discard-spare" => {
            let id = acceptance_arg(args, "--id")?;
            let confirmed = args.iter().any(|a| a == "--confirmed");
            let discarded = vm::discard_spare_mac_profile(&id, confirmed)?;
            acceptance_emit(serde_json::json!({
                "event": "spareDiscarded",
                "id": id,
                "confirmed": confirmed,
                "discarded": discarded,
            }));
            Ok(0)
        }
        "set-machine-capability" => {
            let id = acceptance_arg(args, "--id")?;
            let parsed = crate::machine_capability::parse_setting(&acceptance_arg(
                args,
                "--capability",
            )?)?;
            vm::set_machine_capability(&id, parsed)?;
            let profile = vm::get_profile(&id)?;
            acceptance_emit(serde_json::json!({
                "event": "machineCapabilitySet",
                "capability": crate::machine_capability::effective(&profile),
                "profile": profile,
            }));
            Ok(0)
        }
        // #2681: the Settings switch's production seam, for packaged/live acceptance.
        "set-native-nvram" => {
            let id = acceptance_arg(args, "--id")?;
            let on = match acceptance_arg(args, "--state")?.as_str() {
                "on" => true,
                "off" => false,
                _ => return Err("--state must be on or off".into()),
            };
            let profile = vm::set_native_nvram(&id, on)?;
            acceptance_emit(serde_json::json!({
                "event": "nativeNvramSet", "profile": profile,
                "status": vm::native_nvram_status(&profile),
            }));
            Ok(0)
        }
        // Same stopped reset boundary as the Configure action. This is the
        // packaged acceptance seam, not an alternate metadata/Store producer.
        "reset-native-nvram" => {
            let id = acceptance_arg(args, "--id")?;
            let result = reset_stopped_native_nvram(&id)?;
            acceptance_emit(serde_json::json!({
                "event": "nativeNvramReset", "reset": result, "profile": vm::get_profile(&id)?,
            }));
            Ok(0)
        }
        // #2871: the Settings → Advanced "System architecture" seam, for packaged acceptance.
        "set-system-architecture" => {
            let id = acceptance_arg(args, "--id")?;
            let parsed =
                system_architecture::parse_setting(&acceptance_arg(args, "--architecture")?)?;
            vm::set_system_architecture(&id, parsed)?;
            let profile = vm::get_profile(&id)?;
            acceptance_emit(serde_json::json!({
                "event": "systemArchitectureSet",
                "architecture": system_architecture::effective(&profile),
                "profile": profile,
            }));
            Ok(0)
        }
        // #2871: the Settings → Advanced snapshot actions, for packaged acceptance.
        "revert-newclassic-snapshot" => {
            let profile = vm::revert_newclassic_snapshot(&acceptance_arg(args, "--id")?)?;
            acceptance_emit(
                serde_json::json!({"event": "newClassicSnapshotReverted", "profile": profile}),
            );
            Ok(0)
        }
        "delete-newclassic-snapshot" => {
            let profile = vm::delete_newclassic_snapshot(&acceptance_arg(args, "--id")?)?;
            acceptance_emit(
                serde_json::json!({"event": "newClassicSnapshotDeleted", "profile": profile}),
            );
            Ok(0)
        }
        // #3757: app-launched e2e lanes pin SheepSSL here. NS_SHEEPSSL overlays are scrubbed
        // from every app launch, so the Mac's own prefs are the only way to pin it.
        "set-sheepssl" => {
            let id = acceptance_arg(args, "--id")?;
            let choice = acceptance_arg(args, "--choice")?;
            let profile = set_sheepssl_stopped(&id, &choice)?;
            let prefs = prefs::load_prefs(&vm::vm_dir_for(&id).join("prefs"))?;
            acceptance_emit(serde_json::json!({
                "event": "sheepsslSet",
                "choice": choice,
                "pref": prefs.get(SHEEPSSL_PREF),
                "profile": profile,
            }));
            Ok(0)
        }
        // #47: the same seam for "Simplify modern web pages" (NS_SHEEPSSL_SIMPLIFY is scrubbed
        // from app launches too).
        "set-sheepssl-simplify" => {
            let id = acceptance_arg(args, "--id")?;
            let choice = acceptance_arg(args, "--choice")?;
            let profile = set_sheepssl_simplify_stopped(&id, &choice)?;
            let prefs = prefs::load_prefs(&vm::vm_dir_for(&id).join("prefs"))?;
            acceptance_emit(serde_json::json!({
                "event": "sheepsslSimplifySet",
                "choice": choice,
                "pref": prefs.get(SHEEPSSL_SIMPLIFY_PREF),
                "profile": profile,
            }));
            Ok(0)
        }
        "set-graphics-adapter" => {
            let id = acceptance_arg(args, "--id")?;
            let adapter = acceptance_arg(args, "--adapter")?;
            let remember = match args
                .windows(2)
                .find(|p| p[0] == "--remember")
                .map(|p| p[1].as_str())
            {
                Some("true") => Some(true),
                Some("false") => Some(false),
                Some(_) => {
                    return Err("--remember must be 'true' or 'false'".to_string());
                }
                None => None,
            };
            let profile = set_graphics_adapter_stopped(&id, &adapter, remember)?;
            acceptance_emit(serde_json::json!({
                "event": "graphicsAdapterSet",
                "adapter": vm::resolve_graphics_adapter(&profile)?,
                "profile": profile
            }));
            Ok(0)
        }
        "set-rom" => {
            let id = acceptance_arg(args, "--id")?;
            let path = args
                .windows(2)
                .find(|p| p[0] == "--path")
                .map(|p| p[1].as_str());
            let profile = set_newworld_rom_override_stopped(&id, path)?;
            acceptance_emit(serde_json::json!({"event": "romSelectionSet", "profile": profile}));
            Ok(0)
        }
        "plan-import" => {
            let path = acceptance_arg(args, "--path")?;
            let plan = preflight_newworld_system_disk_sync(&path, None)?;
            acceptance_emit(serde_json::json!({"event": "importPlan", "plan": plan}));
            Ok(0)
        }
        "mark-installed" => {
            let profile = mark_vm_installed_stopped(&acceptance_arg(args, "--id")?)?;
            acceptance_emit(serde_json::json!({"event": "markedInstalled", "profile": profile}));
            Ok(0)
        }
        "set-shared-folder" => {
            let id = acceptance_arg(args, "--id")?;
            let path = acceptance_arg(args, "--path")?;
            let setting = set_shared_folder_impl(&id, Some(Path::new(&path)))?;
            acceptance_emit(serde_json::json!({
                "event": "sharedFolderSet", "setting": setting,
            }));
            Ok(0)
        }
        "disconnect-shared-folder" => {
            let id = acceptance_arg(args, "--id")?;
            let setting = set_shared_folder_impl(&id, None)?;
            acceptance_emit(serde_json::json!({
                "event": "sharedFolderDisconnected", "setting": setting,
            }));
            Ok(0)
        }
        "plan-backup" => {
            let plan = vm::backup_plan(&acceptance_arg(args, "--id")?)?;
            acceptance_emit(serde_json::json!({"event": "backupPlan", "plan": plan}));
            Ok(0)
        }
        "backup" => {
            let backup = vm::create_disk_backup(&acceptance_arg(args, "--id")?, true)?;
            acceptance_emit(serde_json::json!({"event": "backedUp", "backup": backup}));
            Ok(0)
        }
        "list-backups" => {
            let backups = vm::list_disk_backups(&acceptance_arg(args, "--id")?)?;
            acceptance_emit(serde_json::json!({"event": "backups", "backups": backups}));
            Ok(0)
        }
        "restore" => {
            let id = acceptance_arg(args, "--id")?;
            let backup_id = acceptance_arg(args, "--backup-id")?;
            let detail = vm::restore_disk_backup(&id, &backup_id)?;
            let profile = vm::get_profile(&id)?;
            acceptance_emit(serde_json::json!({
                "event": "restored", "detail": detail, "profile": profile,
            }));
            Ok(0)
        }
        "retain-snapshot" => {
            let id = acceptance_arg(args, "--id")?;
            let bundle_dir = PathBuf::from(acceptance_arg(args, "--bundle-dir")?);
            let label = args
                .windows(2)
                .find(|pair| pair[0] == "--label")
                .map(|pair| pair[1].clone());
            let _profile = vm::get_profile(&id)?;
            let mac_dir = vm::vm_dir_for(&id);
            let root = snapshots::snapshots_root(&mac_dir);
            let manifest = snapshots::load_manifest(&bundle_dir)?;
            let retained = snapshots::retain_snapshot_optical(&mac_dir, &manifest)?;
            let snapshot_id = bundle_dir
                .file_name()
                .and_then(|n| n.to_str())
                .ok_or_else(|| format!("Invalid snapshot bundle dir: {}", bundle_dir.display()))?;
            snapshots::validate_snapshot_id(snapshot_id)?;
            if let Some(ref lbl) = label {
                snapshots::set_snapshot_label(&root, snapshot_id, lbl)?;
            }
            acceptance_emit(serde_json::json!({
                "event": "snapshotRetained",
                "id": id,
                "snapshotId": snapshot_id,
                "bundleDir": bundle_dir,
                "retainedOptical": retained,
                "label": label,
            }));
            Ok(0)
        }
        // The Work Disk create, driven through the SHIPPED binary rather than a test that
        // calls `vm::create_work_disk` in-process. The size ceiling is the reason this
        // exists: a volume past the old 2000 MB cap has to be measured end to end -- made
        // by the packaged app, mounted by Mac OS, written to, and structurally checked --
        // and a gate that reached the create any other way would not be measuring the app.
        "create-work-disk" => {
            let profile = vm::create_work_disk(
                &acceptance_arg(args, "--id")?,
                &acceptance_arg(args, "--name")?,
                acceptance_arg(args, "--size-mb")?
                    .parse::<u64>()
                    .map_err(|_| "--size-mb must be a whole number of megabytes".to_string())?,
            )?;
            acceptance_emit(serde_json::json!({
                "event": "workDiskCreated", "profile": profile,
            }));
            Ok(0)
        }
        "create-exchange" => {
            let profile = vm::create_managed_exchange_disk(&acceptance_arg(args, "--id")?)?;
            acceptance_emit(serde_json::json!({
                "event": "exchangeCreated", "profile": profile,
            }));
            Ok(0)
        }
        "plan-removable-import" => {
            let id = acceptance_arg(args, "--id")?;
            let path = acceptance_arg(args, "--path")?;
            let plan = vm::removable_disk_import_plan(&id, &path)?;
            acceptance_emit(serde_json::json!({"event": "removableImportPlan", "plan": plan}));
            Ok(0)
        }
        "import-removable" => {
            let id = acceptance_arg(args, "--id")?;
            let path = acceptance_arg(args, "--path")?;
            let profile = vm::import_removable_disk_image(&id, &path, true)?;
            acceptance_emit(serde_json::json!({"event": "removableImported", "profile": profile}));
            Ok(0)
        }
        "reconnect-removable" => {
            let profile = vm::reconnect_imported_removable_disk(&acceptance_arg(args, "--id")?)?;
            acceptance_emit(
                serde_json::json!({"event": "removableReconnected", "profile": profile}),
            );
            Ok(0)
        }
        "disconnect-exchange" => {
            let profile = vm::set_managed_exchange_disk(&acceptance_arg(args, "--id")?, None)?;
            acceptance_emit(serde_json::json!({
                "event": "exchangeDisconnected", "profile": profile,
            }));
            Ok(0)
        }
        "import-exchange" => {
            let id = acceptance_arg(args, "--id")?;
            let path = acceptance_arg(args, "--path")?;
            let transfer = vm::import_exchange_file(&id, Path::new(&path))?;
            acceptance_emit(serde_json::json!({
                "event": "exchangeImported", "transfer": transfer,
            }));
            Ok(0)
        }
        "export-exchange" => {
            let id = acceptance_arg(args, "--id")?;
            let guest_name = acceptance_arg(args, "--guest-name")?;
            let destination = acceptance_arg(args, "--destination")?;
            let transfer = vm::export_exchange_file(&id, &guest_name, Path::new(&destination))?;
            acceptance_emit(serde_json::json!({
                "event": "exchangeExported", "transfer": transfer,
            }));
            Ok(0)
        }
        "insert-optical" => {
            let id = acceptance_arg(args, "--id")?;
            let path = acceptance_arg(args, "--path")?;
            let (mut client, selection) = optical_client(args, &id, true)?;
            let profile = insert_runtime_optical_impl(
                &id,
                &path,
                Some(client.as_mut()),
                selection.as_ref(),
                None,
                None,
            )?;
            acceptance_emit(serde_json::json!({"event": "opticalInserted", "profile": profile}));
            Ok(0)
        }
        // #3757 / #434: Insert SheepStation Disc (ATAPI-first, or transient read-only `.Disk`
        // fallback when slot 1 is occupied on Coherent NewWorld) against a live `--acceptance launch`.
        "insert-guest-tools" | "insert-sheepstation-disc" => {
            let id = acceptance_arg(args, "--id")?;
            let profile = vm::get_profile(&id)?;
            let (mut client, selection) = DiscRpc::connect(args, &id, true)?;
            let listing_reply = client.as_volume_rpc().list_volumes()?;
            let listing = volumes::parse_listing(&listing_reply)?;
            let existing_transient = listing
                .volumes
                .into_iter()
                .find(|v| is_guest_tools_disc(Path::new(&v.path)))
                .map(|v| v.path);
            let route = sheepstation_disc_insert_route(
                true,
                false,
                false,
                existing_transient.as_deref(),
                &profile,
            )?;
            let disc = prepare_guest_tools_disc(false)?;
            let path = disc.path.to_string_lossy().into_owned();
            match route {
                SheepStationDiscInsertRoute::Atapi => {
                    insert_runtime_optical_impl(
                        &id,
                        &path,
                        Some(client.as_optical_drive()),
                        selection.as_ref(),
                        None,
                        None,
                    )?;
                }
                SheepStationDiscInsertRoute::TransientDisk => {
                    verify_work_mount_settled_for_transient_disk(
                        &id,
                        &profile,
                        &disc.path,
                        client.as_volume_rpc(),
                    )?;
                    attach_transient_sheepstation_disc_impl(&disc.path, client.as_volume_rpc())?;
                }
            }
            let profile = vm::set_guest_tools_seen(
                &id,
                guest_tools::SeenGuestTools::from_stamp(&disc.stamp),
            )?;
            acceptance_emit(serde_json::json!({
                "event": "guestToolsInserted",
                "route": match route {
                    SheepStationDiscInsertRoute::Atapi => "atapi",
                    SheepStationDiscInsertRoute::TransientDisk => "transient-disk",
                },
                "profile": profile,
                "disc": path,
                "rebuilt": disc.rebuilt,
                "stamp": disc.stamp,
            }));
            Ok(0)
        }
        "detach-sheepstation-disc" => {
            let id = acceptance_arg(args, "--id")?;
            let explicit_path = args
                .windows(2)
                .find(|pair| pair[0] == "--path")
                .map(|pair| pair[1].clone());
            let (mut client, _) = DiscRpc::connect(args, &id, false)?;
            let target_path = if let Some(path) = explicit_path {
                path
            } else {
                let listing_reply = client.as_volume_rpc().list_volumes()?;
                let listing = volumes::parse_listing(&listing_reply)?;
                listing
                    .volumes
                    .into_iter()
                    .find(|v| is_guest_tools_disc(Path::new(&v.path)))
                    .map(|v| v.path)
                    .ok_or_else(|| {
                        "SheepStation Disc is not attached in the companion drive.".to_string()
                    })?
            };
            detach_transient_disk_with_rpc(client.as_volume_rpc(), &target_path)?;
            acceptance_emit(serde_json::json!({
                "event": "sheepstationDiscDetached",
                "disc": target_path,
            }));
            Ok(0)
        }
        "eject-optical" => {
            let id = acceptance_arg(args, "--id")?;
            let (mut client, _) = optical_client(args, &id, false)?;
            let profile = eject_runtime_optical_impl(&id, Some(client.as_mut()))?;
            acceptance_emit(serde_json::json!({"event": "opticalEjected", "profile": profile}));
            Ok(0)
        }
        // ONE real path through THIS client, against a live guest (#1012).
        //
        // Every writable-volume gate drives `sse2e/volumes.py`, so the emulator's CONTRACT
        // is measured while the client the packaged app actually uses is covered only by
        // unit tests against a socket pair. That is the exact structure by which #1003
        // shipped a feature dead in the `.app` behind 689 green tests: the gates invoked
        // `sheep` from the worktree, never the artifact a user runs.
        //
        // This walks every framing shape the feature has -- string+int32 (attach), plain
        // string (window open/close, detach) and no-argument (list) -- through
        // `rpc_client.rs` itself. A length or tag mistake desynchronises the connection
        // rather than failing one call, so a later verb reading the previous verb's bytes
        // is precisely what this is here to catch.
        "volume-probe" => {
            let id = acceptance_arg(args, "--id")?;
            let path = acceptance_arg(args, "--path")?;
            let mut client = rpc_client::RpcClient::connect_from_vm(&vm::vm_dir_for(&id))?;
            let step = |label: &str, reply: Result<String, String>| -> Result<(), String> {
                let reply = reply?;
                let status = volumes::parse_status(&reply)?;
                acceptance_emit(serde_json::json!({
                    "event": "volumeStep", "step": label,
                    "ok": status.ok, "outcome": status.outcome, "drive": status.drive,
                    "osErr": status.os_err, "volumeName": status.volume_name,
                    "elapsedMs": status.elapsed_ms, "busy": status.busy(),
                    "message": status.sentence(),
                }));
                Ok(())
            };
            step(
                "attach",
                client.with_read_timeout(VOLUME_RPC_TIMEOUT, |c| {
                    c.invoke_string_int32(rpc_client::METHOD_VOLUME_ATTACH, &path, 0)
                }),
            )?;

            // Between two framed calls, so a desynchronised stream shows up here as a
            // listing that cannot be parsed or does not contain the path just attached.
            let listing_reply = client.with_read_timeout(VOLUME_LIST_TIMEOUT, |c| {
                c.invoke_get_string(rpc_client::METHOD_VOLUME_LIST)
            })?;
            let listing = volumes::parse_listing(&listing_reply)?;
            acceptance_emit(serde_json::json!({
                "event": "volumeList", "driverOpen": listing.driver_open,
                "refnum": listing.refnum, "count": listing.count,
                "windowRefusals": listing.window_refusals,
                "found": listing.volumes.iter().any(|v| v.path == path),
                "mountState": listing.volumes.iter().find(|v| v.path == path)
                    .map(|v| v.mount_state.clone()).unwrap_or_default(),
            }));

            step(
                "window-open",
                client.with_read_timeout(VOLUME_RPC_TIMEOUT, |c| {
                    c.invoke_string(rpc_client::METHOD_VOLUME_WINDOW_OPEN, &path)
                }),
            )?;
            step(
                "window-close",
                client.with_read_timeout(VOLUME_RPC_TIMEOUT, |c| {
                    c.invoke_string(rpc_client::METHOD_VOLUME_WINDOW_CLOSE, &path)
                }),
            )?;
            step(
                "detach",
                client.with_read_timeout(VOLUME_RPC_TIMEOUT, |c| {
                    c.invoke_string(rpc_client::METHOD_VOLUME_DETACH, &path)
                }),
            )?;
            acceptance_emit(serde_json::json!({"event": "volumeProbeComplete"}));
            Ok(0)
        }
        "launch" => {
            let id = acceptance_arg(args, "--id")?;
            let env_vars = acceptance_env(args)?;
            let restore_snapshot_id = args
                .windows(2)
                .find(|pair| pair[0] == "--restore-snapshot")
                .map(|pair| pair[1].clone());
            if restore_snapshot_id.is_none()
                && args.iter().any(|arg| arg == "--restore-snapshot")
            {
                return Err("--restore-snapshot requires a snapshot ID".to_string());
            }
            let vm_home = vm::vm_dir_for(&id);
            let profile = vm::get_profile(&id)?;
            let install_claim_token =
                read_install_claim_from_env(&vm_home, profile.system_disk.as_deref())?;
            // #29: optional, ui-test only; see CONSOLE_OWNER_OVERRIDE.
            let console_owner_override = acceptance_console_owner(args)?;
            if let Some(_pid) = console_owner_override {
                #[cfg(feature = "ui-test")]
                CONSOLE_OWNER_OVERRIDE
                    .set(_pid)
                    .map_err(|_| "console owner already set".to_string())?;
            }
            let inspector = Arc::new(Mutex::new(HashMap::new()));
            let mut running = HashMap::new();
            let next_run_id = Arc::new(AtomicU64::new(1));

            struct AcceptanceRestoreState {
                snapshot_id: String,
                root: PathBuf,
                boot_log_path: Option<PathBuf>,
                restore_pid: u32,
                restore_run: Arc<AtomicU64>,
                profile: VmProfile,
                resolved_atapi0: Option<PathBuf>,
                is_suspended: bool,
                confirmed: bool,
            }

            let (mut restore_state, rv) = if let Some(snapshot_id) = restore_snapshot_id {
                let (restore_profile, mac_dir, root, bundle_dir, summary) =
                    preflight_restore_vm_snapshot(&id, &snapshot_id)?;
                let manifest = snapshots::load_manifest(&bundle_dir)?;
                let fallback_optical = restore_profile
                    .runtime_optical_media
                    .as_deref()
                    .or(restore_profile.installer_media.as_deref())
                    .map(Path::new);
                let resolved_atapi0 =
                    snapshots::resolve_snapshot_atapi0_image(&mac_dir, &manifest, fallback_optical)?;
                let is_suspended = snapshots::is_suspended_snapshot(&summary);
                let mut restore_env = env_vars;
                restore_env.extend(build_restore_snapshot_env(&bundle_dir, None, None)?);
                let swap_guard = swap_in_snapshot_disks(
                    &id,
                    &restore_profile,
                    &mac_dir,
                    &bundle_dir,
                    true,
                )?;
                if restore_profile.newworld_boot_role.as_deref() == Some(vm::NEWWORLD_BOOT_TARGET_FAILED) {
                    vm::retry_native_target_boot(&id)?;
                }
                let mut rv = match spawn_vm_with_companion_and_ids(
                    &id,
                    LaunchEnv::Restore(restore_env),
                    &inspector,
                    &[],
                    None,
                    &next_run_id,
                    None,
                    false,
                ) {
                    Ok(rv) => rv,
                    Err(detail) => {
                        drop(swap_guard);
                        return Err(sanitize_snapshot_error(detail));
                    }
                };
                let restore_run = rv.run_id.clone();
                let restore_pid = rv.child.id();
                let boot_log_path = rv.log_path.clone();
                rv.pending_restore_swap_guard = swap_guard;
                (
                    Some(AcceptanceRestoreState {
                        snapshot_id,
                        root,
                        boot_log_path,
                        restore_pid,
                        restore_run,
                        profile: restore_profile,
                        resolved_atapi0,
                        is_suspended,
                        confirmed: false,
                    }),
                    rv,
                )
            } else {
                let rv = spawn_vm(
                    &id,
                    Some(env_vars),
                    &inspector,
                    &running,
                    None,
                    &next_run_id,
                )?;
                (None, rv)
            };

            let mut claim_guard = if let Some(token) = install_claim_token.as_deref() {
                let emulator_pid = rv.child.id();
                let receipt_res = rv
                    .log_path
                    .clone()
                    .ok_or_else(|| {
                        "Acceptance launch did not open a Mac log file for install claim custody"
                            .to_string()
                    })
                    .and_then(|log_path| {
                        write_install_claim_receipt(&vm_home, token, emulator_pid, &log_path)
                    });
                match receipt_res {
                    Ok(guard) => Some(guard),
                    Err(err) => {
                        stop_uninserted_running_vm(Some(&id), rv);
                        return Err(err);
                    }
                }
            } else {
                None
            };
            running.insert(id.clone(), rv);
            acceptance_emit(serde_json::json!({
                "event": "launched", "id": id, "library": library,
            }));

            loop {
                std::thread::sleep(std::time::Duration::from_millis(100));
                if let Some(ref mut rs) = restore_state {
                    if !rs.confirmed {
                        let confirmed_now = if console_owner_override.is_none() {
                            rpc_client::RpcClient::connect_from_vm(&vm_home)
                                .ok()
                                .filter(|c| c.peer_pid().is_ok_and(|pid| pid == rs.restore_pid))
                                .and_then(|mut c| c.get_snapshot_status().ok())
                                .is_some_and(|st| restore_confirmed(&st))
                        } else {
                            rs.boot_log_path
                                .as_deref()
                                .and_then(|p| std::fs::read_to_string(p).ok())
                                .is_some_and(|text| text.contains("[SNAPSHOT-RESTORE] status=ok "))
                        };
                        if confirmed_now {
                            if let Some(vm) = running
                                .get_mut(&id)
                                .filter(|vm| std::sync::Arc::ptr_eq(&vm.run_id, &rs.restore_run))
                            {
                                if let Some(guard) = vm.pending_restore_swap_guard.take() {
                                    guard.commit();
                                }
                            }
                            if !rs.profile.boots_native_newworld_installer() {
                                let optical_str = rs
                                    .resolved_atapi0
                                    .as_ref()
                                    .map(|p| p.to_string_lossy().into_owned());
                                if rs.profile.runtime_optical_media != optical_str {
                                    if let Err(err) =
                                        vm::set_runtime_optical_media(&id, optical_str.clone())
                                    {
                                        eprintln!(
                                            "[SNAPSHOT-RESTORE] warning: failed to update runtime_optical_media for '{}': {}",
                                            id, err
                                        );
                                    }
                                }
                            }
                            if rs.is_suspended {
                                snapshots::prune_other_suspended_snapshots_preserving_optical(
                                    &rs.root,
                                    None,
                                    rs.resolved_atapi0.as_deref(),
                                );
                            }
                            rs.confirmed = true;
                            acceptance_emit(serde_json::json!({
                                "event": "snapshotRestored",
                                "id": id,
                                "snapshotId": rs.snapshot_id,
                                "runtimeOpticalMedia": rs.resolved_atapi0,
                            }));
                        }
                    }
                }
                for event in refresh_running_vms(&mut running, &inspector) {
                    match event {
                        VmLifecycleEvent::Stopped {
                            id,
                            code,
                            admission_timed_out,
                        } => {
                            if let Some(guard) = claim_guard.as_mut() {
                                guard.remove();
                            }
                            if restore_state.as_ref().is_some_and(|rs| !rs.confirmed) {
                                if let Some(reason) = inspector.lock().ok().and_then(|states| {
                                    states
                                        .get(&id)
                                        .and_then(|s| s.snapshot_restore_refusal.clone())
                                }) {
                                    return Err(sanitize_snapshot_error(format!(
                                        "Snapshot restore refused: {reason}"
                                    )));
                                }
                                return Err("Snapshot restore failed during Mac startup".to_string());
                            }
                            // #3013: the journey step already ran inside refresh_running_vms;
                            // report its receipt state so the packaged lanes can check it.
                            let schedule = software_update::load_receipt(&vm::vm_dir_for(&id))
                                .ok()
                                .flatten()
                                .map(|r| r.state);
                            acceptance_emit(serde_json::json!({
                                "event": "stopped", "id": id, "code": code,
                                "admissionTimedOut": admission_timed_out,
                                "softwareUpdateSchedule": schedule,
                            }));
                            return Ok(if code == Some(0) { 0 } else { 3 });
                        }
                    }
                }
            }
        }
        _ => Err(format!("unknown acceptance command '{}'", command)),
    }
}

pub fn parse_ui_acceptance_library(args: &[String]) -> Result<Option<&str>, String> {
    if args.get(1).is_none_or(|arg| arg != "--ui-acceptance") {
        return Ok(None);
    }
    if args.len() != 4 || args.get(2).is_none_or(|arg| arg != "--library") {
        return Err("usage: silicon-sheep --ui-acceptance --library <isolated-path>".into());
    }
    Ok(args.get(3).map(String::as_str))
}

#[cfg(feature = "ui-test")]
#[derive(serde::Serialize, Debug, PartialEq, Eq)]
#[serde(rename_all = "camelCase")]
pub struct UiAcceptanceIdentity {
    pub library: String,
    pub pid: u32,
}

/// Return this `ui-test` process's `--ui-acceptance --library` identity and PID (#3698).
///
/// Compiled only under `ui-test` so shipping builds expose zero acceptance-identity commands.
/// Fails closed when no acceptance override was set rather than falling back to the user's
/// default Mac library.
#[cfg(feature = "ui-test")]
#[tauri::command]
pub fn ui_acceptance_identity() -> Result<UiAcceptanceIdentity, crate::error::CommandError> {
    let result: Result<_, String> = (|| {
        let library = vm::acceptance_vm_library().ok_or_else(|| {
            "ui acceptance library is not configured for this process".to_string()
        })?;
        Ok(UiAcceptanceIdentity {
            library: library.to_string_lossy().into_owned(),
            pid: std::process::id(),
        })
    })();
    result.map_err(crate::error::CommandError::from)
}

#[cfg(feature = "ui-test")]
pub(crate) fn require_ui_acceptance_configured() -> Result<(), String> {
    let _ = vm::acceptance_vm_library()
        .ok_or_else(|| "ui acceptance is not configured for this process".to_string())?;
    Ok(())
}

/// Forward synthetic pointer coordinates into a running SDL3 guest during `--ui-acceptance` (#3815).
#[cfg(feature = "ui-test")]
#[tauri::command]
pub async fn ui_test_send_sdl3_pointer(
    id: String,
    x: i32,
    y: i32,
    app: tauri::AppHandle,
) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = async move {
        require_ui_acceptance_configured()?;
        if !(0..=4096).contains(&x) || !(0..=4096).contains(&y) {
            return Err(format!("Invalid pointer coordinates: ({x}, {y})"));
        }
        run_blocking_state(app, "Console input", move |state| {
            console_with_admission(state, &id, wait_for_display_rpc, |client| {
                client.input_pointer(x, y)
            })
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

/// Forward synthetic mouse button edges (`0=left, 1=right, 2=middle`) into a running SDL3 guest (#3815).
#[cfg(feature = "ui-test")]
#[tauri::command]
pub async fn ui_test_send_sdl3_button(
    id: String,
    button: i32,
    down: bool,
    app: tauri::AppHandle,
) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = async move {
        require_ui_acceptance_configured()?;
        if !(0..=2).contains(&button) {
            return Err(format!("Invalid mouse button: {button}"));
        }
        run_blocking_state(app, "Console input", move |state| {
            console_with_admission(state, &id, wait_for_display_rpc, |client| {
                client.input_button(button, down)
            })
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

/// Forward synthetic Mac ADB key edges (`0..=0x7f`) into a running SDL3 guest (#3815).
#[cfg(feature = "ui-test")]
#[tauri::command]
pub async fn ui_test_send_sdl3_key(
    id: String,
    mac_keycode: i32,
    down: bool,
    app: tauri::AppHandle,
) -> Result<(), crate::error::CommandError> {
    let result: Result<_, String> = async move {
        require_ui_acceptance_configured()?;
        if !(0..=0x7f).contains(&mac_keycode) {
            return Err(format!("Invalid Mac keycode: {mac_keycode}"));
        }
        run_blocking_state(app, "Console input", move |state| {
            console_with_admission(state, &id, wait_for_display_rpc, |client| {
                client.input_key(mac_keycode, down)
            })
        })
        .await
    }
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn install_claim_token_requires_32_lowercase_hex_chars() {
        assert!(is_valid_install_claim_token(&"0123456789abcdef".repeat(2)));
        assert!(!is_valid_install_claim_token(&"0123456789ABCDEF".repeat(2)));
        assert!(!is_valid_install_claim_token("abc"));
        assert!(!is_valid_install_claim_token(&format!("{}g", "0".repeat(31))));
    }

    #[cfg(unix)]
    #[test]
    fn install_claim_env_verifies_inodes_and_rejects_aliases() {
        use std::os::unix::io::AsRawFd;

        let root = std::env::temp_dir().join(format!(
            "ss-acceptance-claim-env-{}",
            std::process::id()
        ));
        let _ = std::fs::remove_dir_all(&root);
        let vm_home = root.join("vm.sheepvm");
        let other_home = root.join("other.sheepvm");
        std::fs::create_dir_all(&vm_home).unwrap();
        std::fs::create_dir_all(&other_home).unwrap();
        let disk = vm_home.join("system.dsk");
        let other_disk = other_home.join("other.dsk");
        std::fs::write(&disk, b"sys").unwrap();
        std::fs::write(&other_disk, b"other").unwrap();

        let home_file = std::fs::File::open(&vm_home).unwrap();
        let disk_file = std::fs::File::open(&disk).unwrap();
        let other_home_file = std::fs::File::open(&other_home).unwrap();
        let other_disk_file = std::fs::File::open(&other_disk).unwrap();

        let fds = format!("{},{}", home_file.as_raw_fd(), disk_file.as_raw_fd());
        verify_install_claim_env(
            &vm_home,
            disk.to_str(),
            Some(&fds),
            disk.to_str(),
        )
        .unwrap();

        // Wrong home_fd and wrong disk_fd are rejected.
        let bad_home_fds = format!("{},{}", other_home_file.as_raw_fd(), disk_file.as_raw_fd());
        assert!(verify_install_claim_env(
            &vm_home,
            disk.to_str(),
            Some(&bad_home_fds),
            disk.to_str()
        )
        .is_err());

        let bad_disk_fds = format!("{},{}", home_file.as_raw_fd(), other_disk_file.as_raw_fd());
        assert!(verify_install_claim_env(
            &vm_home,
            disk.to_str(),
            Some(&bad_disk_fds),
            disk.to_str()
        )
        .is_err());

        // Symlink alias disk is rejected.
        let symlink_disk = vm_home.join("alias.dsk");
        std::os::unix::fs::symlink(&disk, &symlink_disk).unwrap();
        assert!(verify_install_claim_env(
            &vm_home,
            disk.to_str(),
            Some(&fds),
            symlink_disk.to_str()
        )
        .is_err());

        // Hard-linked disk is rejected.
        let hardlink_disk = root.join("hardlink.dsk");
        std::fs::hard_link(&disk, &hardlink_disk).unwrap();
        assert!(verify_install_claim_env(
            &vm_home,
            disk.to_str(),
            Some(&fds),
            disk.to_str()
        )
        .is_err());

        let _ = std::fs::remove_dir_all(&root);
    }

    #[test]
    fn install_claim_receipt_validates_log_path_and_cleans_up_on_drop() {
        let root = std::env::temp_dir().join(format!(
            "ss-acceptance-claim-receipt-{}",
            std::process::id()
        ));
        let _ = std::fs::remove_dir_all(&root);
        let vm_home = root.join("vm.sheepvm");
        let logs_dir = vm_home.join("logs");
        let outside_dir = vm_home.join("other");
        std::fs::create_dir_all(&logs_dir).unwrap();
        std::fs::create_dir_all(&outside_dir).unwrap();

        let token = "a".repeat(32);
        let log_path = logs_dir.join("1700000000.log");
        std::fs::write(&log_path, "boot\n").unwrap();
        let outside_log = outside_dir.join("1700000001.log");
        std::fs::write(&outside_log, "outside\n").unwrap();

        assert!(write_install_claim_receipt(&vm_home, &token, 4321, &outside_log).is_err());

        #[cfg(unix)]
        {
            let link_log = logs_dir.join("link.log");
            std::os::unix::fs::symlink(&log_path, &link_log).unwrap();
            assert!(write_install_claim_receipt(&vm_home, &token, 4321, &link_log).is_err());
        }

        let receipt_path = vm_home.join(format!(".acceptance-install-claim-{token}.json"));
        {
            let _guard =
                write_install_claim_receipt(&vm_home, &token, 4321, &log_path).unwrap();
            assert!(receipt_path.is_file());
            let parsed: serde_json::Value =
                serde_json::from_slice(&std::fs::read(&receipt_path).unwrap()).unwrap();
            assert_eq!(parsed["token"], token);
            assert_eq!(parsed["supervisor_pid"], std::process::id());
            assert_eq!(parsed["emulator_pid"], 4321);
            assert_eq!(
                parsed["log_path"],
                std::fs::canonicalize(&log_path)
                    .unwrap()
                    .to_string_lossy()
                    .as_ref()
            );
        }
        assert!(!receipt_path.exists());

        let _ = std::fs::remove_dir_all(&root);
    }

    #[cfg(feature = "ui-test")]
    #[test]
    fn console_owner_override_propagates_to_launch_commands() {
        let output = std::process::Command::new(std::env::current_exe().unwrap())
            .args([
                "--ignored",
                "--exact",
                "acceptance_cli::tests::console_owner_override_propagates_to_launch_commands_child",
                "--nocapture",
            ])
            .output()
            .unwrap();
        assert!(
            output.status.success(),
            "child test failed: stdout={} stderr={}",
            String::from_utf8_lossy(&output.stdout),
            String::from_utf8_lossy(&output.stderr)
        );
    }

    #[cfg(feature = "ui-test")]
    #[test]
    #[ignore = "isolated subprocess for CONSOLE_OWNER_OVERRIDE OnceLock"]
    fn console_owner_override_propagates_to_launch_commands_child() {
        assert_eq!(console_owner_pid(), std::process::id());
        let override_pid = std::process::id().wrapping_add(1000).max(2);
        CONSOLE_OWNER_OVERRIDE.set(override_pid).unwrap();
        assert_eq!(
            CONSOLE_OWNER_OVERRIDE.set(override_pid.wrapping_add(1).max(2)),
            Err(override_pid.wrapping_add(1).max(2))
        );
        assert_eq!(console_owner_pid(), override_pid);
        let override_pid_str = override_pid.to_string();

        let dir = std::env::temp_dir().join(format!(
            "ss-console-owner-override-{}",
            std::process::id()
        ));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();

        let direct_cmd = build_direct_emulator_command(
            Path::new("/bin/SheepShaver"),
            &dir,
            vm::ConsoleTransport::Sdl3,
            "Test",
        );
        assert_eq!(
            direct_cmd
                .get_envs()
                .find(|(k, _)| *k == "NS_CONSOLE_OWNER_PID")
                .and_then(|(_, v)| v)
                .and_then(|v| v.to_str()),
            Some(override_pid_str.as_str())
        );

        let managed_cmd = crate::native_launcher::build_direct_managed_command(
            crate::acceptance_cli::console_owner_pid(),
            Path::new("/bin/SheepShaver"),
            "newworld-native-product-v0228",
            &dir,
            Some("/tmp/sys.dsk"),
            None,
            false,
            None,
            None,
            false,
            false,
            vm::ConsoleTransport::Sdl3,
            "Test",
            None,
            None,
        )
        .unwrap();
        assert_eq!(
            managed_cmd
                .get_envs()
                .find(|(k, _)| *k == "NS_CONSOLE_OWNER_PID")
                .and_then(|(_, v)| v)
                .and_then(|v| v.to_str()),
            Some(override_pid_str.as_str())
        );

        let _ = std::fs::remove_dir_all(&dir);
    }
}
