//! Writable volumes (#1012) -- the wire contract of RPC 33-37 and the host-side
//! HFS+ writer that goes between `VOLUME_WINDOW_OPEN` and `VOLUME_WINDOW_CLOSE`.
//!
//! Two rules from the emulator-side measurement shape everything here.
//!
//! **A host write must be surgical.** macOS mounts the case-insensitive, non-journaled
//! HFS+ image exclusively and ordinary filesystem operations edit only the requested
//! catalog records. Rebuilding the image would delete invisible Desktop DB/DF records
//! and invalidate the guest's cached catalog.
//!
//! **The coherence window is not optional even so.** The guest caches the MDB, the
//! catalog B-tree and the allocation bitmap, never sees a host write, and flushes its
//! stale bitmap back over ours: one 4 KB guest file after an unwindowed host write
//! measured 141 structural violations. `PBUnmountVol` -> host write -> re-present costs
//! 0.213 s, and every host write in this module takes it.
//!
//! `refused-busy` is the one place live host access cannot be delivered: an open file
//! makes `PBUnmountVol` answer -47, and the Finder's Desktop Manager writes to these
//! volumes at moments no user controls. It is an ordinary outcome with a plain
//! sentence, never an error state and never a retry into a forced unmount.

use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};

/// Outcome strings from the emulator. These are the contract; nothing here may
/// invent one, and `refused-busy` must stay its own case all the way to the UI.
pub const OUTCOME_OK: &str = "ok";
pub const OUTCOME_ALREADY: &str = "already";
pub const OUTCOME_REFUSED_BUSY: &str = "refused-busy";
pub const OUTCOME_DRIVER_NOT_INSTALLED: &str = "driver-not-installed";
pub const OUTCOME_TIMEOUT: &str = "timeout";
pub const OUTCOME_NAME_REFUSED: &str = "name-refused";
pub const OUTCOME_NAME_REFUSED_REPRESENT_FAILED: &str = "name-refused-represent-failed";

/// `mount_state` is three-valued on purpose: `cannot-measure` means the VCB queue
/// head could not be read and is NOT a measured `not-mounted`.
///
/// The Rust side passes these through verbatim rather than branching on them -- the
/// distinction is made where it is shown, in `src/shared/writable-volumes.ts`. They are
/// named here because they are the contract, and the parse tests assert against them.
#[allow(dead_code)]
pub const MOUNT_STATE_MOUNTED: &str = "mounted";
#[allow(dead_code)]
pub const MOUNT_STATE_NOT_MOUNTED: &str = "not-mounted";
#[allow(dead_code)]
pub const MOUNT_STATE_CANNOT_MEASURE: &str = "cannot-measure";

/// Reply shape of verbs 33-36. Field names are the emulator's, so this parses its
/// JSON directly rather than through a translation nobody can check.
#[derive(Debug, Clone, Default, Deserialize)]
pub struct VolumeStatus {
    #[serde(default)]
    pub ok: bool,
    #[serde(default)]
    pub outcome: String,
    #[serde(default)]
    pub path: String,
    #[serde(default)]
    pub drive: i32,
    #[serde(default)]
    pub os_err: i32,
    #[serde(default)]
    pub was_mounted: bool,
    #[serde(default)]
    pub blocks: u32,
    #[serde(default)]
    pub volume_name: String,
    #[serde(default)]
    pub elapsed_ms: u32,
    #[serde(default)]
    pub loss_boundary: String,
    #[serde(default)]
    pub error: Option<String>,
}

#[derive(Debug, Clone, Default, Deserialize, Serialize)]
pub struct VolumeEntry {
    #[serde(default)]
    pub path: String,
    #[serde(default)]
    pub drive: i32,
    #[serde(default)]
    pub read_only: bool,
    #[serde(default)]
    pub installed: bool,
    #[serde(default)]
    pub host_window: bool,
    #[serde(default)]
    pub blocks: u32,
    #[serde(default)]
    pub mount_state: String,
    #[serde(default)]
    pub volume_name: String,
}

#[derive(Debug, Clone, Default, Deserialize, Serialize)]
pub struct VolumeListing {
    #[serde(default)]
    pub ok: bool,
    #[serde(default)]
    pub driver_open: bool,
    #[serde(default)]
    pub refnum: i32,
    #[serde(default)]
    pub window_refusals: u64,
    #[serde(default)]
    pub count: i32,
    #[serde(default)]
    pub volumes: Vec<VolumeEntry>,
}

impl VolumeStatus {
    /// `refused-busy` -- the B1 failure boundary. Its own case, always.
    pub fn busy(&self) -> bool {
        self.outcome == OUTCOME_REFUSED_BUSY
    }

    /// A ready-made user sentence. The emulator supplies one for every non-ok
    /// outcome, so this normally prefers its wording and fills in when absent.
    /// Timeout is the compatibility exception: older engines promised unchanged
    /// media after a serviced request, which the host cannot establish.
    pub fn sentence(&self) -> String {
        if self.outcome == OUTCOME_TIMEOUT {
            // Older engines say the disk was unchanged even after the guest owned the
            // request and opened it. Only the explicit pre-service boundary proves no
            // guest action began; it still does not undo a file created by the app.
            return if self.loss_boundary == "not-serviced" {
                "Mac OS did not start this disk action before the request timed out. Try again when the Mac responds.".to_string()
            } else {
                "Mac OS did not respond in time. The disk action may still be in progress. Wait for the Mac to respond and check the disk before trying again.".to_string()
            };
        }
        if let Some(error) = self
            .error
            .as_deref()
            .map(str::trim)
            .filter(|e| !e.is_empty())
        {
            return error.to_string();
        }
        match self.outcome.as_str() {
            OUTCOME_OK | OUTCOME_ALREADY => String::new(),
            OUTCOME_REFUSED_BUSY => {
                "The Mac is using a file on this disk. Quit the application using it and try again."
                    .to_string()
            }
            OUTCOME_DRIVER_NOT_INSTALLED => {
                "Mac OS is not ready for a new disk yet. Wait for the desktop, then try again."
                    .to_string()
            }
            "" => "The Mac did not say what happened to this disk.".to_string(),
            other => format!("The Mac refused this disk ({}).", other),
        }
    }
}

pub fn parse_status(reply: &str) -> Result<VolumeStatus, String> {
    serde_json::from_str(reply)
        .map_err(|e| format!("The Mac returned an unreadable disk status: {}", e))
}

pub fn parse_listing(reply: &str) -> Result<VolumeListing, String> {
    serde_json::from_str(reply)
        .map_err(|e| format!("The Mac returned an unreadable disk list: {}", e))
}

/// What a Tauri command hands the UI. `refused-busy` comes back as a successful
/// call carrying `busy: true` and a sentence, never as an `Err` -- folding it into a
/// generic failure loses the only distinction the failure boundary is about.
#[derive(Debug, Clone, Default, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct VolumeActionResult {
    pub ok: bool,
    pub outcome: String,
    pub busy: bool,
    pub message: String,
    pub path: String,
    pub drive: i32,
    pub os_err: i32,
    pub was_mounted: bool,
    pub blocks: u32,
    pub volume_name: String,
    pub elapsed_ms: u32,
    /// Root-level guest filenames this action wrote, for a drop or a put-back.
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub files: Vec<String>,
    /// Host folder a hand-over put the volume's contents in.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub folder: Option<String>,
}

impl From<VolumeStatus> for VolumeActionResult {
    fn from(status: VolumeStatus) -> Self {
        let message = status.sentence();
        VolumeActionResult {
            ok: status.ok,
            busy: status.busy(),
            outcome: status.outcome,
            message,
            path: status.path,
            drive: status.drive,
            os_err: status.os_err,
            was_mounted: status.was_mounted,
            blocks: status.blocks,
            volume_name: status.volume_name,
            elapsed_ms: status.elapsed_ms,
            files: Vec::new(),
            folder: None,
        }
    }
}

impl VolumeActionResult {
    /// A result for an action taken with no guest present (the Mac is not running),
    /// where there is no window to open and nothing to refuse.
    pub fn offline(path: &str) -> Self {
        VolumeActionResult {
            ok: true,
            outcome: OUTCOME_OK.to_string(),
            path: path.to_string(),
            ..Default::default()
        }
    }
}

// --------------------------------------------------------------------------- native host HFS+

pub const HOST_HFS_TOOLS: &[&str] = &["hdiutil"];

/// Check the whole set BEFORE a host write starts.
///
/// Checked up front rather than tool by tool, so a missing dependency is one sentence
/// at the moment the user asks -- not a half-finished write that stops between two
/// files. #1003 shipped a feature that was dead in the packaged app because a runtime
/// dependency was never checked anywhere; this checks macOS's built-in `hdiutil`
/// boundary before a native HFS+ attach starts.
pub fn require_host_hfs_tools() -> Result<(), String> {
    let missing: Vec<&str> = HOST_HFS_TOOLS
        .iter()
        .copied()
        .filter(|tool| crate::vm::find_host_tool(tool).is_none())
        .collect();
    if missing.is_empty() {
        return Ok(());
    }
    Err(format!(
        "Writable HFS+ disks require native macOS disk-image support (missing: {}). \
                 This feature is available only on macOS.",
        missing.join(", ")
    ))
}

/// One private native mount. The exact device node is retained so cleanup can never
/// detach another process's image.
pub struct HfsHome {
    dir: PathBuf,
    retain_recovery: bool,
}

impl HfsHome {
    /// A fresh, UNSHARED home under `parent`.
    ///
    /// The state file binds one mountpoint to one exact device. Two app windows can act
    /// concurrently, so this directory is per-call rather than shared per VM.
    pub fn create(parent: PathBuf) -> Result<Self, String> {
        let nonce = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap_or_default()
            .as_nanos();
        let dir = parent.with_file_name(format!(
            "{}-{}-{}",
            parent
                .file_name()
                .map(|name| name.to_string_lossy().into_owned())
                .unwrap_or_else(|| ".volume-hfs-home".to_string()),
            std::process::id(),
            nonce
        ));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir)
            .map_err(|e| format!("Could not isolate HFS host state: {}", e))?;
        Ok(HfsHome {
            dir,
            retain_recovery: false,
        })
    }

    pub fn path(&self) -> &Path {
        &self.dir
    }

    /// Keep durable `mount.json` recovery state intact when an explicit detach already failed.
    pub fn retain_recovery(&mut self) {
        self.retain_recovery = true;
    }
}

impl Drop for HfsHome {
    fn drop(&mut self) {
        if self.retain_recovery {
            return;
        }
        // Retain the state file when detach fails: it is the recovery identity for the
        // exact device macOS may still own. Removing it would turn quarantine into an
        // unactionable leak and tempt a later caller to mount the image again.
        if hfs_unmount(&self.dir).is_ok() {
            let _ = std::fs::remove_dir_all(&self.dir);
        }
    }
}

fn tool_detail(output: &std::process::Output) -> String {
    format!(
        "{}{}",
        String::from_utf8_lossy(&output.stdout),
        String::from_utf8_lossy(&output.stderr)
    )
    .trim()
    .to_string()
}

pub fn hfs_mount(image: &Path, home: &Path) -> Result<(), String> {
    require_host_hfs_tools()?;
    let helper = native_hfsplus_script()?;
    let state = home.join("mount.json");
    let output = std::process::Command::new(crate::python_runtime::interpreter())
        .arg(helper)
        .args(["attach", "--image"])
        .arg(image)
        .arg("--state")
        .arg(&state)
        .output()
        .map_err(|e| format!("Could not start native HFS+ mounting: {}", e))?;
    if !output.status.success() {
        let detail = tool_detail(&output);
        if detail.contains("ownership is uncertain") {
            // Missing human-readable attach output is uncertainty only until the durable
            // image+mountpoint identity proves an exact detach. If that compensation works,
            // report an ordinary refused mount; if it does not, cleanup owns the result.
            match hfs_unmount(home) {
                Ok(()) => {
                    return Err(format!(
                        "This HFS+ disk could not establish a private mount identity, but its exact macOS attachment was detached safely. ({})",
                        detail
                    ));
                }
                Err(cleanup) => {
                    return Err(format!(
                        "This HFS+ disk could not establish a private mount; ownership is uncertain and the disk must not be returned to the guest. (attach: {}; cleanup: {})",
                        detail, cleanup
                    ));
                }
            }
        }
        return Err(format!("This HFS+ disk could not be mounted read-write. It was left with its prior owner. ({})", detail));
    }
    Ok(())
}

pub fn native_hfsplus_script() -> Result<PathBuf, String> {
    let script = crate::find_sheep_cli()
        .and_then(|sheep| {
            Path::new(&sheep)
                .parent()
                .map(|p| p.join("native-hfsplus.py"))
        })
        .unwrap_or_else(|| {
            Path::new(env!("CARGO_MANIFEST_DIR")).join("../../SheepShaver/tools/native-hfsplus.py")
        });
    if script.is_file() {
        Ok(script)
    } else {
        Err(format!(
            "Native HFS+ helper is missing ({}). Reinstall SheepStation.",
            script.display()
        ))
    }
}

/// Admit only the exact writable native product shape before any guest or host attach.
/// The bundled helper owns the byte-level DDM/APM/HFS+ contract, so creation, imported
/// copies, restart records, and runtime presentation cannot drift into different validators.
pub fn verify_native_hfsplus(image: &Path) -> Result<(), String> {
    let output = std::process::Command::new(crate::python_runtime::interpreter())
        .arg(native_hfsplus_script()?)
        .args(["verify", "--image"])
        .arg(image)
        .output()
        .map_err(|e| format!("Could not start native HFS+ verification: {}", e))?;
    if !output.status.success() {
        return Err(format!(
            "This disk is not safe writable HFS+ product media; nothing was attached. ({})",
            tool_detail(&output)
        ));
    }
    Ok(())
}

/// The size of a file's resource fork, or 0 when it has none.
///
/// A classic Mac application keeps its code, menus, icons and dialogs in the RESOURCE
/// fork -- the data fork is often empty. A copy that carries only the data fork produces
/// a file that exists, has a plausible size, and does nothing when double-clicked.
pub fn resource_fork_len(path: &Path) -> u64 {
    std::fs::metadata(path.join("..namedfork/rsrc"))
        .map(|meta| meta.len())
        .unwrap_or(0)
}

/// The largest single fork a host-side copy will offer to classic Mac OS.
///
/// This is not a policy preference, it is the point where `hcopy` starts LYING. Measured:
/// copying a 4,900 MB file onto a 5000 MB volume returns rc=0, writes 63,919 allocation
/// blocks of real data, and leaves the catalog's 32-bit `ioLgEOF` wrapped to exactly
/// `size mod 2^32` -- 843,055,104 bytes. `hls` then shows that plausible size, and reading
/// the file back returns a plausible short file. Nothing at any layer reports an error;
/// only a structural check of the fork's extents against its recorded EOF catches it. That
/// is the shape where a user loses data weeks later.
///
/// The wrap is at 4 GiB but the bound is 2 GiB, because classic Mac OS treats fork sizes as
/// SIGNED 32-bit in many paths. A 2-4 GiB fork was measured not to damage the volume -- a
/// 2,900 MB file mounted clean and read back byte-identical -- but what an application sees
/// when it opens a fork whose size is negative-as-signed was never measured, and is not
/// something to find out on a user's disk.
///
/// Unreachable while `WORK_DISK_MAX_MB` was 2000 (a 2000 MB volume cannot hold a 4 GiB
/// file). Raising the cap is what brings it into range, so the two move together.
pub const MAX_HOST_COPY_BYTES: u64 = 2 * 1024 * 1024 * 1024;

/// Refuse a fork whose guest-side behavior has not been established, by name and size.
///
/// A refusal, never a skip: a copy that quietly leaves one file behind is the failure the
/// design spec's section 4.4 exists to forbid, and it is indistinguishable from the silent
/// wrap it is here to prevent.
pub fn check_host_copy_size(name: &str, bytes: u64) -> Result<(), String> {
    if bytes < MAX_HOST_COPY_BYTES {
        return Ok(());
    }
    Err(format!(
        "'{}' is {:.2} GB. Classic Mac OS file APIs commonly treat fork sizes as signed \
         32-bit values, and this product has not proved a larger fork safe end to end. \
         The conservative limit is 2 GB per fork, however large the HFS+ disk is. Nothing \
         was copied. Split or compress the file and try again.",
        name,
        bytes as f64 / (1024.0 * 1024.0 * 1024.0)
    ))
}

/// Apply `check_host_copy_size` to both forks of one host file.
pub fn check_host_file_forks(source: &Path) -> Result<(), String> {
    let name = source
        .file_name()
        .map(|n| n.to_string_lossy().into_owned())
        .unwrap_or_else(|| source.display().to_string());
    let data = std::fs::metadata(source).map(|m| m.len()).unwrap_or(0);
    check_host_copy_size(&name, data)?;
    check_host_copy_size(&name, resource_fork_len(source))
}

/// Walk a staged tree and refuse it whole if any file in it is too large to record.
///
/// The check sits here, on the tree, and not only on the single-file drop path, because
/// this is the ONE place every host write goes through: a quick drop stages into a folder
/// and calls this, and a hand-over put-back hands this the user's own folder, which
/// nothing else has inspected.
pub fn check_tree_copy_sizes(dir: &Path) -> Result<(), String> {
    let entries =
        std::fs::read_dir(dir).map_err(|e| format!("Could not read '{}': {}", dir.display(), e))?;
    for entry in entries {
        let entry = entry.map_err(|e| format!("Could not read '{}': {}", dir.display(), e))?;
        let path = entry.path();
        if path.is_dir() {
            check_tree_copy_sizes(&path)?;
        } else {
            check_host_file_forks(&path)?;
        }
    }
    Ok(())
}

/// Stage one dropped file for the native HFS+ copy, WITH its resource fork.
///
/// The source is opened once with `O_NOFOLLOW`, then macOS `fcopyfile(COPYFILE_ALL)` copies
/// from that descriptor. This carries both `com.apple.ResourceFork` and
/// `com.apple.FinderInfo` without resolving the editable source path a second time; a
/// path-based hard-link/`cp` fallback could instead select a link or directory swapped in
/// after validation.
///
/// The fork length is compared afterwards regardless, so a staging step that silently lost
/// it is a refusal here rather than a broken application on the user's Mac.
pub fn stage_file_with_forks(source: &Path, destination: &Path) -> Result<(), String> {
    use std::fs::OpenOptions;
    #[cfg(unix)]
    use std::os::unix::fs::OpenOptionsExt;

    let mut source_options = OpenOptions::new();
    source_options.read(true);
    #[cfg(unix)]
    source_options.custom_flags(libc::O_NOFOLLOW);
    // Hold the accepted inode throughout the copy. Re-resolving the path for `cp -Rp`
    // let an editable source become a directory or link between validation and copy,
    // which could briefly traverse and materialize an outside tree before refusal.
    let mut source_file = source_options.open(source).map_err(|e| {
        format!(
            "Could not open '{}' safely for copying: {}",
            source.display(),
            e
        )
    })?;
    stage_open_file_with_forks(&mut source_file, source, destination)
}

fn stage_open_file_with_forks(
    source_file: &mut std::fs::File,
    source_name: &Path,
    destination: &Path,
) -> Result<(), String> {
    let source_metadata = source_file
        .metadata()
        .map_err(|e| format!("Could not inspect '{}': {}", source_name.display(), e))?;
    if !source_metadata.file_type().is_file() {
        return Err(format!(
            "'{}' is not a regular file. Put Back refuses links and other special filesystem objects.",
            source_name.display()
        ));
    }
    let name = source_name
        .file_name()
        .map(|n| n.to_string_lossy().into_owned())
        .unwrap_or_else(|| source_name.display().to_string());
    check_host_copy_size(&name, source_metadata.len())?;
    let expected = resource_fork_len_from_file(&source_file)?;
    check_host_copy_size(&name, expected)?;

    let _ = std::fs::remove_file(destination);
    let mut destination_file = std::fs::OpenOptions::new()
        .create_new(true)
        .write(true)
        .open(destination)
        .map_err(|e| {
            format!(
                "Could not prepare '{}' for copying: {}",
                source_name.display(),
                e
            )
        })?;
    copy_file_with_metadata(source_file, &mut destination_file).map_err(|e| {
        format!(
            "Could not prepare '{}' for copying: {}",
            source_name.display(),
            e
        )
    })?;
    drop(destination_file);
    let staged = resource_fork_len(destination);
    if staged != expected {
        let _ = std::fs::remove_file(destination);
        return Err(format!(
            "'{}' has a Mac resource fork of {} bytes that could not be carried across \
             (only {} arrived). Copying it would put a file on the disk that looks right \
             and does nothing. Nothing was written.",
            source_name
                .file_name()
                .map(|n| n.to_string_lossy().into_owned())
                .unwrap_or_default(),
            expected,
            staged
        ));
    }
    Ok(())
}

// HFS+ and macOS may change flags or icon placement. Only the leading
// type and creator identify how Finder opens the transferred file.
#[cfg(target_os = "macos")]
pub(crate) fn finder_type_creator(file: &std::fs::File) -> Result<[u8; 8], String> {
    use std::os::fd::AsRawFd;
    let mut info = [0u8; 32];
    let size = unsafe {
        libc::fgetxattr(
            file.as_raw_fd(),
            b"com.apple.FinderInfo\0".as_ptr().cast(),
            info.as_mut_ptr().cast(),
            info.len(),
            0,
            0,
        )
    };
    if size < 0 {
        let error = std::io::Error::last_os_error();
        if error.raw_os_error() == Some(libc::ENOATTR) {
            return Ok([0; 8]);
        }
        return Err(format!("Could not inspect Finder information: {}", error));
    }
    if size != info.len() as isize {
        return Err("Incomplete Finder information.".to_string());
    }
    Ok(info[..8].try_into().unwrap())
}

#[cfg(not(target_os = "macos"))]
pub(crate) fn finder_type_creator(_file: &std::fs::File) -> Result<[u8; 8], String> {
    Err("Finder information requires macOS.".to_string())
}

#[cfg(target_os = "macos")]
pub(crate) fn resource_fork_len_from_file(file: &std::fs::File) -> Result<u64, String> {
    use std::os::fd::AsRawFd;
    let name = b"com.apple.ResourceFork\0";
    let size = unsafe {
        libc::fgetxattr(
            file.as_raw_fd(),
            name.as_ptr().cast(),
            std::ptr::null_mut(),
            0,
            0,
            0,
        )
    };
    if size >= 0 {
        return Ok(size as u64);
    }
    let error = std::io::Error::last_os_error();
    if error.raw_os_error() == Some(libc::ENOATTR) {
        Ok(0)
    } else {
        Err(format!(
            "Could not inspect the file's Mac resource fork: {}",
            error
        ))
    }
}

#[cfg(not(target_os = "macos"))]
pub(crate) fn resource_fork_len_from_file(_file: &std::fs::File) -> Result<u64, String> {
    Ok(0)
}

#[cfg(target_os = "macos")]
fn copy_file_with_metadata(
    source: &mut std::fs::File,
    destination: &mut std::fs::File,
) -> std::io::Result<()> {
    use std::os::fd::AsRawFd;
    // COPYFILE_ALL is DATA|STAT|XATTR|ACL. Using fcopyfile binds the operation to the
    // already-open regular inode while retaining ResourceFork and FinderInfo xattrs.
    const COPYFILE_ALL: libc::copyfile_flags_t = 0x000f;
    let result = unsafe {
        libc::fcopyfile(
            source.as_raw_fd(),
            destination.as_raw_fd(),
            std::ptr::null_mut(),
            COPYFILE_ALL,
        )
    };
    if result == 0 {
        Ok(())
    } else {
        Err(std::io::Error::last_os_error())
    }
}

#[cfg(not(target_os = "macos"))]
fn copy_file_with_metadata(
    source: &mut std::fs::File,
    destination: &mut std::fs::File,
) -> std::io::Result<()> {
    std::io::copy(source, destination).map(|_| ())
}

/// Copy a staged tree onto a privately mounted HFS+ volume with macOS `ditto`.
///
/// `--rsrc --extattr` preserves resource forks and Finder information; the native
/// round-trip test measures both because a data-fork-only copy can look successful while
/// making a classic application unusable.
///
/// It mounts and unmounts the image itself, so the caller must not hold a mount over it.
/// It is already a bundled resource (`tauri.conf.json`, and
/// `SheepShaver/tools/test_bundle_resources.py` requires it), so this adds no new file to
/// the packaged app -- only a second caller for one that had to ship anyway.
pub fn install_tree_onto_volume(source_dir: &Path, image: &Path) -> Result<(), String> {
    install_tree_onto_volume_with(Path::new("/usr/bin/ditto"), source_dir, image)
}

/// Materialize exactly the filtered hand-over inventory that preview and reporting use.
///
/// The source folder is user-visible, so Finder may add `.DS_Store` at any depth after
/// preview. Copying that folder wholesale would let host bookkeeping bypass the plan and
/// reach the guest. Staging from the already-scanned entries makes the plan the copy
/// contract too, while preserving each file's classic-Mac forks and Finder information.
pub fn stage_handover_inventory(
    source_dir: &Path,
    entries: &[HandoverEntry],
    staging_dir: &Path,
) -> Result<(), String> {
    stage_handover_inventory_with(source_dir, entries, staging_dir, || {})
}

fn stage_handover_inventory_with(
    source_dir: &Path,
    entries: &[HandoverEntry],
    staging_dir: &Path,
    after_inventory_check: impl FnOnce(),
) -> Result<(), String> {
    validate_handover_entries(entries)?;
    let mut current = scan_handover_folder(source_dir)?;
    let mut expected = entries.to_vec();
    current.sort_by(|a, b| a.relative.cmp(&b.relative));
    expected.sort_by(|a, b| a.relative.cmp(&b.relative));
    if current != expected {
        return Err("The hand-over folder changed after preview. Review it and try Put Back again; nothing was written.".to_string());
    }
    after_inventory_check();
    #[cfg(unix)]
    let source_root = open_handover_root(source_dir)?;
    std::fs::create_dir_all(staging_dir)
        .map_err(|e| format!("Could not prepare put-back staging: {}", e))?;
    for entry in entries.iter().filter(|entry| entry.is_directory) {
        #[cfg(unix)]
        let _source_directory = open_handover_relative(&source_root, &entry.relative, true)?;
        #[cfg(not(unix))]
        require_handover_type(&source_dir.join(&entry.relative), &entry.relative, true)?;
        std::fs::create_dir_all(staging_dir.join(&entry.relative))
            .map_err(|e| format!("Could not prepare '{}' for put-back: {}", entry.relative, e))?;
    }
    for entry in entries.iter().filter(|entry| !entry.is_directory) {
        let source = source_dir.join(&entry.relative);
        #[cfg(unix)]
        let mut source_file = std::fs::File::from(open_handover_relative(
            &source_root,
            &entry.relative,
            false,
        )?);
        #[cfg(not(unix))]
        require_handover_type(&source, &entry.relative, false)?;
        let destination = staging_dir.join(&entry.relative);
        if let Some(parent) = destination.parent() {
            std::fs::create_dir_all(parent).map_err(|e| {
                format!("Could not prepare '{}' for put-back: {}", entry.relative, e)
            })?;
        }
        #[cfg(unix)]
        stage_open_file_with_forks(&mut source_file, &source, &destination)?;
        #[cfg(not(unix))]
        stage_file_with_forks(&source, &destination)?;
        require_handover_type(&destination, &entry.relative, false)?;
    }
    let mut staged = scan_handover_folder(staging_dir)?;
    staged.sort_by(|a, b| a.relative.cmp(&b.relative));
    if staged != expected {
        return Err("The hand-over folder changed while Put Back was preparing it. Nothing was written; review the folder and try again.".to_string());
    }
    Ok(())
}

#[cfg(unix)]
fn open_handover_root(root: &Path) -> Result<std::os::fd::OwnedFd, String> {
    use std::os::fd::{FromRawFd, OwnedFd};
    use std::os::unix::ffi::OsStrExt;
    let path = std::ffi::CString::new(root.as_os_str().as_bytes())
        .map_err(|e| format!("Could not inspect '{}': {}", root.display(), e))?;
    let fd = unsafe {
        libc::open(
            path.as_ptr(),
            libc::O_RDONLY | libc::O_DIRECTORY | libc::O_NOFOLLOW | libc::O_CLOEXEC,
        )
    };
    if fd < 0 {
        return Err(format!(
            "Could not open '{}' without following links: {}",
            root.display(),
            std::io::Error::last_os_error()
        ));
    }
    Ok(unsafe { OwnedFd::from_raw_fd(fd) })
}

#[cfg(unix)]
fn open_handover_relative(
    root: &std::os::fd::OwnedFd,
    relative: &str,
    directory: bool,
) -> Result<std::os::fd::OwnedFd, String> {
    use std::os::fd::{AsRawFd, FromRawFd, OwnedFd};
    use std::os::unix::ffi::OsStrExt;
    let duplicated = unsafe { libc::dup(root.as_raw_fd()) };
    if duplicated < 0 {
        return Err(format!(
            "Could not inspect '{}': {}",
            relative,
            std::io::Error::last_os_error()
        ));
    }
    let mut current = unsafe { OwnedFd::from_raw_fd(duplicated) };
    let components: Vec<_> = Path::new(relative).components().collect();
    for (index, component) in components.iter().enumerate() {
        let std::path::Component::Normal(name) = component else {
            return Err(format!(
                "The hand-over inventory contains an unsafe path ('{}'). Nothing was written.",
                relative
            ));
        };
        let name = std::ffi::CString::new(name.as_bytes())
            .map_err(|e| format!("Could not inspect '{}': {}", relative, e))?;
        let final_component = index + 1 == components.len();
        let mut flags = libc::O_RDONLY | libc::O_NOFOLLOW | libc::O_CLOEXEC;
        if !final_component || directory {
            flags |= libc::O_DIRECTORY;
        } else {
            // A FIFO substituted after inventory would block forever on a plain
            // O_RDONLY open, before fstat could refuse it. Nonblocking is harmless for
            // regular files and makes every special-file substitution a bounded error.
            flags |= libc::O_NONBLOCK;
        }
        let next = unsafe { libc::openat(current.as_raw_fd(), name.as_ptr(), flags) };
        if next < 0 {
            return Err(format!(
                "'{}' changed or contains a link/special object. Put Back refuses to follow it; nothing was written. ({})",
                relative,
                std::io::Error::last_os_error()
            ));
        }
        let next = unsafe { OwnedFd::from_raw_fd(next) };
        if final_component {
            let mut stat: libc::stat = unsafe { std::mem::zeroed() };
            if unsafe { libc::fstat(next.as_raw_fd(), &mut stat) } != 0 {
                return Err(format!(
                    "Could not inspect '{}': {}",
                    relative,
                    std::io::Error::last_os_error()
                ));
            }
            let expected = if directory {
                libc::S_IFDIR
            } else {
                libc::S_IFREG
            };
            if stat.st_mode & libc::S_IFMT != expected {
                return Err(format!(
                    "'{}' changed into a special filesystem object. Put Back accepts only regular files and folders; nothing was written.",
                    relative
                ));
            }
        }
        current = next;
    }
    Ok(current)
}

fn validate_handover_entries(entries: &[HandoverEntry]) -> Result<(), String> {
    for entry in entries {
        let path = Path::new(&entry.relative);
        if path.as_os_str().is_empty()
            || path
                .components()
                .any(|part| !matches!(part, std::path::Component::Normal(_)))
        {
            return Err(format!(
                "The hand-over inventory contains an unsafe path ('{}'). Nothing was written.",
                entry.relative
            ));
        }
    }
    Ok(())
}

fn require_handover_type(path: &Path, relative: &str, directory: bool) -> Result<(), String> {
    let metadata = std::fs::symlink_metadata(path)
        .map_err(|e| format!("Could not inspect '{}': {}", relative, e))?;
    let accepted = if directory {
        metadata.file_type().is_dir()
    } else {
        metadata.file_type().is_file()
    };
    if accepted {
        return Ok(());
    }
    Err(format!(
        "'{}' is not a regular {}. Put Back refuses links and other special filesystem objects; nothing was written.",
        relative,
        if directory { "folder" } else { "file" }
    ))
}

/// The same copy, against an explicitly named native copy tool.
///
/// Split out so a test can name the checkout's own copy instead of depending on
/// `NS_SHEEP_CLI`, which is process-global: two tests setting it race, and one of them
/// reads whatever the other left behind.
pub fn install_tree_onto_volume_with(
    copy_tool: &Path,
    source_dir: &Path,
    image: &Path,
) -> Result<(), String> {
    // Refuse the whole tree first: a partial copy is indistinguishable from success once
    // the guest regains the disk.
    check_tree_copy_sizes(source_dir)?;
    if !copy_tool.is_file() {
        return Err(format!(
            "The macOS metadata-preserving copy helper is missing: {}",
            copy_tool.display()
        ));
    }
    let home = HfsHome::create(
        image
            .parent()
            .unwrap_or_else(|| Path::new("."))
            .join(".volume-hfs-home"),
    )?;
    hfs_mount(image, home.path())?;
    let copied = std::process::Command::new(copy_tool)
        .args(["--rsrc", "--extattr"])
        .arg(source_dir)
        .arg(home.path().join("volume"))
        .output()
        .map_err(|e| format!("Could not run the macOS metadata-preserving copy: {}", e))
        .and_then(|output| {
            if output.status.success() {
                Ok(())
            } else {
                Err(format!(
                    "The Mac would not take these files: {}",
                    tool_detail(&output)
                ))
            }
        });
    // Cleanup owns the safety decision: if both copy and detach fail, returning only the
    // copy error would let the caller re-present a still-host-owned disk to the guest.
    let detached = hfs_unmount(home.path());
    detached.and(copied)
}

/// Detach the exact device recorded by the shared native HFS+ helper.
pub fn hfs_unmount(home: &Path) -> Result<(), String> {
    let state = home.join("mount.json");
    if !state.exists() {
        return Ok(());
    }
    let output = std::process::Command::new(crate::python_runtime::interpreter())
        .arg(native_hfsplus_script()?)
        .arg("detach")
        .arg("--state")
        .arg(&state)
        .output()
        .map_err(|e| format!("Could not start native HFS+ cleanup: {}", e))?;
    if !output.status.success() {
        return Err(format!("macOS could not detach the private HFS+ mount; ownership is uncertain and the disk must not be returned to the guest. ({})", tool_detail(&output)));
    }
    Ok(())
}

const NATIVE_RECOVERY_HOME_PREFIXES: &[&str] = &[".volume-hfs-home-", ".exchange-hfs-home-"];

fn is_native_recovery_home_name(name: &str) -> bool {
    NATIVE_RECOVERY_HOME_PREFIXES
        .iter()
        .any(|prefix| name.starts_with(prefix))
}

/// Whether a prior process left durable native ownership identity for this image.
///
/// A crash can happen after macOS attached the device but before the command path had a
/// chance to set the profile's quarantine bit. The pre-attach helper state therefore is
/// itself a restart interlock, not merely cleanup scratch.
fn native_recovery_homes(vm_dir: &Path, image: &Path) -> Vec<PathBuf> {
    let wanted = image.canonicalize().unwrap_or_else(|_| image.to_path_buf());
    fn retained_in(dir: &Path, wanted: &Path, depth: usize, found: &mut Vec<PathBuf>) {
        let Ok(entries) = std::fs::read_dir(dir) else {
            return;
        };
        for entry in entries.flatten() {
            let name = entry.file_name().to_string_lossy().into_owned();
            if entry.path().is_dir() && !is_native_recovery_home_name(&name) {
                if depth > 0 {
                    retained_in(&entry.path(), wanted, depth - 1, found);
                }
                continue;
            }
            if !is_native_recovery_home_name(&name) {
                continue;
            }
            let Ok(bytes) = std::fs::read(entry.path().join("mount.json")) else {
                continue;
            };
            let matches = serde_json::from_slice::<serde_json::Value>(&bytes)
                .ok()
                .and_then(|record| {
                    record
                        .get("image")
                        .and_then(|value| value.as_str())
                        .map(PathBuf::from)
                })
                .map(|path| path.canonicalize().unwrap_or(path) == *wanted)
                .unwrap_or(true);
            if matches {
                found.push(entry.path());
            }
        }
    }
    // Managed images live at most two directories below the VM bundle. Keep this
    // bounded: recovery discovery must not turn launch into an unbounded filesystem walk.
    let mut found = Vec::new();
    retained_in(vm_dir, &wanted, 2, &mut found);
    found
}

pub fn has_native_recovery_state(vm_dir: &Path, image: &Path) -> bool {
    !native_recovery_homes(vm_dir, image).is_empty()
}

/// Reconcile every retained exact identity for one image before it can be presented.
pub fn reconcile_native_recovery(vm_dir: &Path, image: &Path) -> Result<bool, String> {
    let homes = native_recovery_homes(vm_dir, image);
    for home in &homes {
        hfs_unmount(home)?;
        std::fs::remove_dir_all(home).map_err(|e| {
            format!(
                "Detached native HFS+ recovery device but could not retire '{}': {}",
                home.display(),
                e
            )
        })?;
    }
    Ok(!homes.is_empty())
}

/// The classic Finder display boundary used only for optional legacy rename offers.
/// Product HFS+ copies retain names through at least 63 characters; they are not shortened
/// to this boundary before the copy.
///
/// Measured here in CHARACTERS where the helper measures MacRoman BYTES. The two agree
/// for every character MacRoman can represent, which is the only kind that gets past the
/// helper at all -- a name it cannot encode is refused with a different sentence, and
/// shortening would not have helped it.
pub const HFS_NAME_MAX: usize = 31;

// Python's `mac_roman` codec is the writer's contract. Keep the non-ASCII half here so
// preview can reject before a coherence window opens; the shared JSON cases gate this
// independent Rust copy against Python and prevent a late writer refusal after removals.
const MACROMAN_NON_ASCII: &str = "ÄÅÇÉÑÖÜáàâäãåçéèêëíìîïñóòôöõúùûü†°¢£§•¶ß®©™´¨≠ÆØ∞±≤≥¥µ∂∑∏π∫ªºΩæø¿¡¬√ƒ≈∆«»… ÀÃÕŒœ–—“”‘’÷◊ÿŸ⁄€‹›ﬁﬂ‡·‚„‰ÂÊÁËÈÍÎÏÌÓÔÒÚÛÙıˆ˜¯˘˙˚¸˝˛ˇ";

pub fn macroman_offending_characters(name: &str) -> Vec<char> {
    let mut offending = Vec::new();
    for character in name.chars() {
        if character as u32 <= 0x7f || MACROMAN_NON_ASCII.contains(character) {
            continue;
        }
        if !offending.contains(&character) {
            offending.push(character);
        }
    }
    offending
}

pub fn check_macroman_name(name: &str) -> Result<(), String> {
    let offending = macroman_offending_characters(name);
    if offending.is_empty() {
        return Ok(());
    }
    let characters = offending
        .iter()
        .map(|character| format!("'{}' (U+{:04X})", character, *character as u32))
        .collect::<Vec<_>>()
        .join(", ");
    Err(format!(
        "'{}' contains {} that classic Mac OS cannot store in MacRoman: {}. Shortening cannot fix unsupported characters. Rename the file or folder using MacRoman-compatible Western letters, numbers, or punctuation, then try again. Nothing was copied.",
        name,
        if offending.len() == 1 { "a character" } else { "characters" },
        characters
    ))
}

/// Split a filename into the stem to truncate and the extension to keep.
///
/// A leading dot is not an extension -- `.profile` is a whole name -- and neither is a
/// long tail after the last dot, which is far more likely to be part of the name than a
/// type suffix.
fn split_extension(name: &str) -> (String, String) {
    match name.rfind('.') {
        Some(dot) if dot > 0 && name.len() - dot <= 8 => {
            (name[..dot].to_string(), name[dot..].to_string())
        }
        _ => (name.to_string(), String::new()),
    }
}

/// The name Mac OS would give this file, avoiding everything in `taken`.
///
/// What "avoid" has to mean here is case-INsensitive: HFS is case-insensitive, so
/// `Report.txt` and `report.txt` are one name on the volume and the second copy would
/// silently replace the first. That is the failure mode this de-duplication exists to
/// stop, and it is the reason `taken` holds lowercased names.
///
/// The suffix is counted into the budget rather than appended after truncating, so
/// de-duplicating can never push a name back over the limit -- which would refuse the
/// copy for the very reason the rename was offered.
pub fn hfs_fitted_name(
    name: &str,
    taken: &std::collections::BTreeSet<String>,
) -> Result<String, String> {
    check_macroman_name(name)?;
    let cleaned: String = name
        .chars()
        .map(|c| if c == ':' || c == '\0' { '-' } else { c })
        .collect();
    let cleaned = cleaned.trim().to_string();
    if cleaned.is_empty() || cleaned == "." || cleaned == ".." {
        return Err(format!("'{}' is not a name Mac OS can use.", name));
    }
    let (stem, ext) = split_extension(&cleaned);
    for attempt in 1..=999u32 {
        let suffix = if attempt == 1 {
            String::new()
        } else {
            format!(" {}", attempt)
        };
        let room = HFS_NAME_MAX.saturating_sub(ext.chars().count() + suffix.chars().count());
        // Truncated on CHARACTER boundaries: `chars().take()` cannot split a multi-byte
        // character the way slicing by byte index would.
        let kept: String = stem.chars().take(room).collect();
        let candidate = format!("{}{}{}", kept, suffix, ext);
        if candidate.is_empty() {
            return Err(format!("'{}' is not a name Mac OS can use.", name));
        }
        if !taken.contains(&candidate.to_lowercase()) {
            return Ok(candidate);
        }
    }
    Err(format!(
        "'{}' cannot be given a shorter name that is not already used on this disk.",
        name
    ))
}

/// One name the Mac will not take, and what it would become.
///
/// Serialized to the frontend, which shows the whole list before anything is renamed:
/// the app offers, it does not quietly rewrite what the user named.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct NameChange {
    /// Folder holding it, relative to the tree root, '/' separated. Empty at the top.
    pub folder: String,
    pub from: String,
    pub to: String,
}

/// Names for a flat set of dropped files, de-duplicated against each other.
///
/// Pure: it reads no filesystem, so the drop dialog can ask what would happen before
/// anything is staged, and the staging pass can ask the same question and get the same
/// answer.
pub fn plan_name_changes_for_names(names: &[String]) -> Result<Vec<NameChange>, String> {
    let mut taken = std::collections::BTreeSet::new();
    let mut changes = Vec::new();
    for name in names {
        let fitted = hfs_fitted_name(name, &taken)?;
        taken.insert(fitted.to_lowercase());
        if &fitted != name {
            changes.push(NameChange {
                folder: String::new(),
                from: name.clone(),
                to: fitted,
            });
        }
    }
    Ok(changes)
}

// The native HFS+ product writer retains long names; the legacy 31-character
// display-name offer is not its admission policy. Keep this separate so preview,
// selected rename and the locked preflight cannot silently disagree again.
#[derive(Clone, Copy)]
enum NamePolicy {
    Legacy,
    ProductHfsPlus,
}

impl NamePolicy {
    fn fit(self, name: &str, taken: &std::collections::BTreeSet<String>) -> Result<String, String> {
        match self {
            Self::Legacy => hfs_fitted_name(name, taken),
            Self::ProductHfsPlus => {
                check_macroman_name(name)?;
                if name.is_empty() || name == "." || name == ".." {
                    return Err(format!("'{}' is not a name Mac OS can use.", name));
                }
                if !name.contains(':') && !name.contains('\0') {
                    return Ok(name.to_string());
                }
                let cleaned: String = name.chars()
                    .map(|c| if c == ':' || c == '\0' { '-' } else { c }).collect();
                let (stem, ext) = split_extension(&cleaned);
                for attempt in 1..=999u32 {
                    let suffix = if attempt == 1 { String::new() } else { format!(" {}", attempt) };
                    let candidate = format!("{}{}{}", stem, suffix, ext);
                    if !taken.contains(&candidate.to_lowercase()) {
                        return Ok(candidate);
                    }
                }
                Err(format!("'{}' cannot be renamed without replacing another file. Nothing was renamed.", name))
            }
        }
    }
}

/// Product rename offers preserve long HFS+ names and reject unsupported encoding.
/// Existing names reserve their destinations before a colon/NUL offer is chosen.
pub fn plan_hfsplus_name_changes_for_names(names: &[String]) -> Result<Vec<NameChange>, String> {
    let mut taken: std::collections::BTreeSet<String> = names.iter().map(|n| n.to_lowercase()).collect();
    let mut changes = Vec::new();
    for name in names {
        let fitted = NamePolicy::ProductHfsPlus.fit(name, &taken)?;
        taken.insert(fitted.to_lowercase());
        if &fitted != name {
            changes.push(NameChange { folder: String::new(), from: name.clone(), to: fitted });
        }
    }
    Ok(changes)
}

/// The same HFS+ policy for preview, selected apply and the locked commit recheck.
/// Parent paths remain original host paths because selected changes apply deepest-first.
pub fn plan_hfsplus_name_changes(root: &Path) -> Result<Vec<NameChange>, String> {
    let mut changes = Vec::new();
    walk_name_changes(root, "", 0, false, NamePolicy::ProductHfsPlus, &mut changes)?;
    Ok(changes)
}

/// Every name under `root` the Mac would refuse, and what it would become.
pub fn plan_name_changes(root: &Path) -> Result<Vec<NameChange>, String> {
    let mut changes = Vec::new();
    walk_name_changes(root, "", 0, false, NamePolicy::Legacy, &mut changes)?;
    Ok(changes)
}

/// The same walk, renaming as it goes. Returns what it actually renamed.
///
/// Top-down, and each directory is re-entered under its NEW name, so a long folder name
/// and a long file inside it are both fixed in one pass.
pub fn apply_name_changes(root: &Path) -> Result<Vec<NameChange>, String> {
    let mut changes = Vec::new();
    walk_name_changes(root, "", 0, true, NamePolicy::Legacy, &mut changes)?;
    Ok(changes)
}

/// Apply an already-presented subset of rename offers, deepest paths first.
///
/// HFS+ product paths use this instead of recomputing the legacy HFS plan: recomputing
/// would also shorten valid long names that the user was never offered to change.
pub fn apply_selected_name_changes(
    root: &Path,
    changes: &[NameChange],
) -> Result<Vec<NameChange>, String> {
    let mut ordered = changes.to_vec();
    // An empty root has depth zero; a one-component parent has depth one.
    // Counting only separators ties them and can rename a parent before its child.
    ordered.sort_by_key(|change| std::cmp::Reverse(if change.folder.is_empty() {
        0
    } else {
        change.folder.matches('/').count() + 1
    }));
    for change in &ordered {
        if change.from.contains('/') || change.to.contains('/') {
            return Err(
                "A proposed Mac filename unexpectedly contains '/'. Nothing was renamed."
                    .to_string(),
            );
        }
        let parent = if change.folder.is_empty() {
            root.to_path_buf()
        } else {
            root.join(&change.folder)
        };
        std::fs::rename(parent.join(&change.from), parent.join(&change.to)).map_err(|e| {
            format!(
                "Could not rename '{}' to '{}': {}",
                change.from, change.to, e
            )
        })?;
    }
    Ok(ordered)
}

fn walk_name_changes(
    dir: &Path,
    prefix: &str,
    depth: usize,
    apply: bool,
    policy: NamePolicy,
    changes: &mut Vec<NameChange>,
) -> Result<(), String> {
    if depth > HANDOVER_MAX_DEPTH {
        return Ok(());
    }
    let read =
        std::fs::read_dir(dir).map_err(|e| format!("Could not read '{}': {}", dir.display(), e))?;
    let mut entries: Vec<(String, bool)> = Vec::new();
    for item in read {
        let item = item.map_err(|e| format!("Could not read '{}': {}", dir.display(), e))?;
        let name = item.file_name().to_string_lossy().into_owned();
        let metadata = item
            .metadata()
            .map_err(|e| format!("Could not inspect '{}': {}", name, e))?;
        if metadata.is_dir() {
            entries.push((name, true));
        } else if metadata.is_file() {
            entries.push((name, false));
        }
    }
    // Sorted, so which of two colliding names keeps the shorter form is stable across
    // runs -- a preview that disagreed with the rename that followed it would be worse
    // than no preview.
    entries.sort();

    let mut taken = match policy {
        NamePolicy::Legacy => std::collections::BTreeSet::new(),
        NamePolicy::ProductHfsPlus => entries.iter().map(|(n, _)| n.to_lowercase()).collect(),
    };
    for (name, is_directory) in entries {
        let fitted = policy.fit(&name, &taken)?;
        taken.insert(fitted.to_lowercase());
        if fitted != name {
            changes.push(NameChange {
                folder: prefix.to_string(),
                from: name.clone(),
                to: fitted.clone(),
            });
            if apply {
                std::fs::rename(dir.join(&name), dir.join(&fitted))
                    .map_err(|e| format!("Could not rename '{}' to '{}': {}", name, fitted, e))?;
            }
        }
        if is_directory {
            // The plan pass has not renamed anything, so it must descend into the name
            // that is really on disk while REPORTING the one the folder will have.
            let on_disk = if apply { fitted.clone() } else { name.clone() };
            // Selected product changes are applied deepest-first, while legacy
            // apply walks top-down. Each reports the parent that its caller will
            // actually find; using a fitted-but-unrenamed parent loses children.
            let reported_parent = match policy {
                NamePolicy::Legacy => &fitted,
                NamePolicy::ProductHfsPlus => &name,
            };
            let child_prefix = if prefix.is_empty() {
                reported_parent.clone()
            } else {
                format!("{}/{}", prefix, reported_parent)
            };
            walk_name_changes(&dir.join(on_disk), &child_prefix, depth + 1, apply, policy, changes)?;
        }
    }
    Ok(())
}

pub fn hfs_delete(guest_name: &str, home: &Path) -> Result<(), String> {
    std::fs::remove_file(mounted_path(home, &format!(":{}", guest_name))?)
        .map_err(|e| format!("Could not remove '{}' from the disk: {}", guest_name, e))
}

/// One root-level entry as `hls -l` reports it.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct HfsEntry {
    pub name: String,
    pub is_directory: bool,
}

/// List one directory. `guest_dir` is an HFS path with ':' separators; `":"` is the
/// volume root and `":Games:"` a folder inside it.
pub fn hfs_list(guest_dir: &str, home: &Path) -> Result<Vec<HfsEntry>, String> {
    let mut entries = Vec::new();
    for item in std::fs::read_dir(mounted_path(home, guest_dir)?)
        .map_err(|e| format!("Could not read the disk: {}", e))?
    {
        let item = item.map_err(|e| format!("Could not read the disk: {}", e))?;
        entries.push(HfsEntry {
            name: item.file_name().to_string_lossy().into_owned(),
            is_directory: item.file_type().map(|t| t.is_dir()).unwrap_or(false),
        });
    }
    entries.sort_by(|a, b| a.name.cmp(&b.name));
    Ok(entries)
}

/// Create a folder on the mounted volume.
///
/// A test fixture only: the native tree copy creates product folders from its host tree.
#[cfg(test)]
pub fn hfs_mkdir(guest_dir: &str, home: &Path) -> Result<(), String> {
    std::fs::create_dir(mounted_path(home, guest_dir)?).map_err(|e| {
        format!(
            "Could not create the folder '{}' on the disk: {}",
            guest_dir, e
        )
    })
}

pub fn hfs_rmdir(guest_dir: &str, home: &Path) -> Result<(), String> {
    std::fs::remove_dir(mounted_path(home, guest_dir)?).map_err(|e| {
        format!(
            "Could not remove the folder '{}' from the disk: {}",
            guest_dir, e
        )
    })
}

fn mounted_path(home: &Path, guest_path: &str) -> Result<PathBuf, String> {
    let mut out = home.join("volume");
    for component in guest_path
        .trim_matches(':')
        .split(':')
        .filter(|v| !v.is_empty())
    {
        if matches!(component, "." | "..") || component.contains('/') {
            return Err(format!("Unsafe Mac disk path '{}'", guest_path));
        }
        out.push(component);
    }
    Ok(out)
}

/// A guest HFS path, built from a parent path and a child name.
///
/// The root is `":"`, a root-level child is `":name"`, and a deeper child is
/// `":folder:name"` -- so the parent's trailing ':' is kept exactly once.
pub fn hfs_join(parent: &str, name: &str) -> String {
    if parent == ":" || parent.is_empty() {
        format!(":{}", name)
    } else if parent.ends_with(':') {
        format!("{}{}", parent, name)
    } else {
        format!("{}:{}", parent, name)
    }
}

/// Root-level names the host must never touch when it syncs a hand-over folder back.
///
/// `Desktop DB` / `Desktop DF` are the Finder's Desktop database. They are invisible on
/// the Mac, so a user editing a host folder never sees them and would "delete" them by
/// omission -- taking every custom icon and comment on the volume with them. `machfs`
/// will not even show them to a host-side walk, which is why deleting them by accident is
/// the easy mistake here rather than a hard one.
pub const GUEST_ONLY_ROOT_NAMES: &[&str] = &["Desktop DB", "Desktop DF", "Desktop", "Trash"];

pub fn is_guest_only_name(name: &str) -> bool {
    GUEST_ONLY_ROOT_NAMES
        .iter()
        .any(|reserved| reserved.eq_ignore_ascii_case(name))
}

/// Product bounds on a hand-over. HFS+ can exceed them, but a runaway recursion or a
/// pathological tree should stop with a sentence rather than grind, so both limits are
/// explicit and reported when they bite.
pub const HANDOVER_MAX_ENTRIES: usize = 4000;
pub const HANDOVER_MAX_DEPTH: usize = 12;

/// One exported entry, recorded so a put-back knows what the hand-over took out and
/// can therefore tell "the user deleted this" from "this was never here".
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct HandoverEntry {
    /// Path relative to the hand-over folder, using '/' separators.
    pub relative: String,
    pub is_directory: bool,
}

/// Copy a whole volume out to a host folder.
///
/// `Desktop DB` / `Desktop DF` are deliberately NOT exported. They are invisible on
/// the Mac, so a user editing the host folder would never see them -- and a put-back
/// that treated "not in the folder" as "deleted" would take the Finder's whole
/// Desktop database with it, along with every custom icon and comment on the volume.
/// They stay on the volume, untouched, for the entire hand-over.
pub fn hfs_export_tree(
    home: &Path,
    guest_dir: &str,
    host_dir: &Path,
    depth: usize,
    entries: &mut Vec<HandoverEntry>,
    prefix: &str,
    skipped: &mut Vec<String>,
) -> Result<(), String> {
    if depth > HANDOVER_MAX_DEPTH {
        skipped.push(format!("{} (nested too deeply)", guest_dir));
        return Ok(());
    }
    for entry in hfs_list(guest_dir, home)? {
        if depth == 0 && is_guest_only_name(&entry.name) {
            continue;
        }
        // Hand-over treats dotfiles as host/guest bookkeeping at every depth. Leaving
        // them off both the export and its manifest means put-back cannot mistake an
        // intentionally invisible guest file for a user deletion.
        if entry.name.starts_with('.') {
            continue;
        }
        if entries.len() >= HANDOVER_MAX_ENTRIES {
            skipped.push(
                "some items (this disk holds more files than one hand-over can carry)".to_string(),
            );
            return Ok(());
        }
        // '/' is legal inside an HFS name and is the host's path separator, so such a
        // name has no faithful host filename and no reversible relative path. It is
        // reported and left on the volume rather than renamed into something a
        // put-back would then write back under the wrong name.
        if entry.name.contains('/') {
            skipped.push(format!("{} (its name contains '/')", entry.name));
            continue;
        }
        let relative = if prefix.is_empty() {
            entry.name.clone()
        } else {
            format!("{}/{}", prefix, entry.name)
        };
        let guest_path = hfs_join(guest_dir, &entry.name);
        let host_path = host_dir.join(&entry.name);
        if entry.is_directory {
            std::fs::create_dir_all(&host_path)
                .map_err(|e| format!("Could not create '{}': {}", host_path.display(), e))?;
            entries.push(HandoverEntry {
                relative: relative.clone(),
                is_directory: true,
            });
            hfs_export_tree(
                home,
                &format!("{}:", guest_path),
                &host_path,
                depth + 1,
                entries,
                &relative,
                skipped,
            )?;
        } else {
            hfs_get_path(&guest_path, &host_path, home)?;
            entries.push(HandoverEntry {
                relative,
                is_directory: false,
            });
        }
    }
    Ok(())
}

/// Take one file off the volume as a native host file, resource fork and all.
///
/// macOS `ditto --rsrc --extattr` preserves the data fork, resource fork, and FinderInfo
/// representation used by the matching put-back path.
pub fn hfs_get_path(guest_path: &str, destination: &Path, home: &Path) -> Result<(), String> {
    let output = std::process::Command::new("/usr/bin/ditto")
        .args(["--rsrc", "--extattr"])
        .arg(mounted_path(home, guest_path)?)
        .arg(destination)
        .output()
        .map_err(|e| format!("Could not run the macOS metadata-preserving copy: {}", e))?;
    if output.status.success() {
        Ok(())
    } else {
        Err(format!(
            "Could not take '{}' off the disk: {}",
            guest_path,
            tool_detail(&output)
        ))
    }
}

/// The three things a classic Mac file is, once MacBinary is unwrapped.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct MacFile {
    pub data: Vec<u8>,
    pub resource: Vec<u8>,
    /// The 32-byte `com.apple.FinderInfo` value: type, creator, flags, location, folder.
    pub finder_info: [u8; 32],
}

/// Write a decoded Mac file the way macOS represents one.
///
/// Uses `..namedfork/rsrc` and the `com.apple.FinderInfo` xattr, both
/// macOS-filesystem concepts that don't exist on Linux -- `setxattr`'s
/// signature itself differs (macOS takes a trailing `position` argument
/// for resource forks; Linux does not), so this cannot even compile
/// elsewhere. Only ever called from this file's macOS-only tests (#1326).
#[cfg(target_os = "macos")]
pub fn write_native_mac_file(destination: &Path, file: &MacFile) -> Result<(), String> {
    std::fs::write(destination, &file.data)
        .map_err(|e| format!("Could not write '{}': {}", destination.display(), e))?;
    if !file.resource.is_empty() {
        let fork = destination.join("..namedfork/rsrc");
        std::fs::write(&fork, &file.resource).map_err(|e| {
            format!(
                "Could not write the Mac resource fork of '{}': {}",
                destination.display(),
                e
            )
        })?;
    }
    if file.finder_info.iter().any(|byte| *byte != 0) {
        set_finder_info(destination, &file.finder_info)?;
    }
    Ok(())
}

#[cfg(target_os = "macos")]
fn set_finder_info(path: &Path, value: &[u8; 32]) -> Result<(), String> {
    use std::os::unix::ffi::OsStrExt;
    let path_c = std::ffi::CString::new(path.as_os_str().as_bytes())
        .map_err(|e| format!("Unusable path: {}", e))?;
    let name = std::ffi::CString::new("com.apple.FinderInfo").unwrap();
    let rc = unsafe {
        libc::setxattr(
            path_c.as_ptr(),
            name.as_ptr(),
            value.as_ptr() as *const libc::c_void,
            value.len(),
            0,
            0,
        )
    };
    if rc == 0 {
        Ok(())
    } else {
        Err(format!(
            "Could not set the Mac file type of '{}': {}",
            path.display(),
            std::io::Error::last_os_error()
        ))
    }
}

/// What a put-back must do to the volume, worked out before anything is written.
#[derive(Debug, Default, PartialEq, Eq)]
pub struct PutBackPlan {
    /// Folders to create, shallowest first.
    pub create_directories: Vec<String>,
    /// Files to copy in (new or changed -- an unconditional copy is cheaper than a
    /// comparison across the guest filesystem and has the same result).
    pub copy_files: Vec<String>,
    /// Files the user removed from the host folder, so remove them from the volume.
    pub delete_files: Vec<String>,
    /// Folders the user removed, deepest first so each is empty when it is removed.
    pub delete_directories: Vec<String>,
}

/// Work out a put-back from what the hand-over took out and what is in the folder now.
///
/// Deletion is scoped to what this hand-over EXPORTED. Anything the guest kept and
/// the host never saw -- the Desktop database above all -- is not in `exported`, so it
/// can never be deleted by omission. That is the difference between a sync and a
/// silent data loss, and it is the whole reason the hand-over records a manifest.
pub fn plan_put_back(exported: &[HandoverEntry], present: &[HandoverEntry]) -> PutBackPlan {
    let mut plan = PutBackPlan::default();
    for entry in present {
        if entry.is_directory {
            plan.create_directories.push(entry.relative.clone());
        } else {
            plan.copy_files.push(entry.relative.clone());
        }
    }
    plan.create_directories
        .sort_by_key(|path| (path.matches('/').count(), path.clone()));
    plan.copy_files.sort();

    let present_paths: std::collections::HashSet<&str> = present
        .iter()
        .map(|entry| entry.relative.as_str())
        .collect();
    for entry in exported {
        if present_paths.contains(entry.relative.as_str()) {
            continue;
        }
        if entry.is_directory {
            plan.delete_directories.push(entry.relative.clone());
        } else {
            plan.delete_files.push(entry.relative.clone());
        }
    }
    plan.delete_files.sort();
    // Deepest first, so a folder is empty by the time it is removed.
    plan.delete_directories
        .sort_by_key(|path| (std::cmp::Reverse(path.matches('/').count()), path.clone()));
    plan
}

/// Walk a hand-over folder and describe what is in it now.
pub fn scan_handover_folder(root: &Path) -> Result<Vec<HandoverEntry>, String> {
    #[cfg(unix)]
    {
        let root_fd = open_handover_root(root)?;
        let mut entries = Vec::new();
        scan_handover_fd(&root_fd, "", 0, &mut entries)?;
        return Ok(entries);
    }
    #[cfg(not(unix))]
    {
        require_handover_type(root, &root.display().to_string(), true)?;
        let mut entries = Vec::new();
        scan_handover_dir(root, "", 0, &mut entries)?;
        Ok(entries)
    }
}

#[cfg(not(unix))]
fn scan_handover_dir(
    dir: &Path,
    prefix: &str,
    depth: usize,
    entries: &mut Vec<HandoverEntry>,
) -> Result<(), String> {
    if depth > HANDOVER_MAX_DEPTH || entries.len() >= HANDOVER_MAX_ENTRIES {
        return Ok(());
    }
    let read =
        std::fs::read_dir(dir).map_err(|e| format!("Could not read '{}': {}", dir.display(), e))?;
    for item in read {
        let item = item.map_err(|e| format!("Could not read '{}': {}", dir.display(), e))?;
        let name = item.file_name().to_string_lossy().into_owned();
        // macOS's own bookkeeping (.DS_Store and friends) is not the user's data, and
        // classic Mac OS has no use for it. The manifest is not in here at all.
        if name.starts_with('.') {
            continue;
        }
        let relative = if prefix.is_empty() {
            name.clone()
        } else {
            format!("{}/{}", prefix, name)
        };
        // DirEntry::metadata follows links. Classify the directory entry itself so a
        // link cannot make preview inventory (and later staging) traverse outside the
        // hand-over folder.
        let file_type = item
            .file_type()
            .map_err(|e| format!("Could not inspect '{}': {}", relative, e))?;
        if file_type.is_dir() {
            entries.push(HandoverEntry {
                relative: relative.clone(),
                is_directory: true,
            });
            scan_handover_dir(&item.path(), &relative, depth + 1, entries)?;
        } else if file_type.is_file() {
            entries.push(HandoverEntry {
                relative,
                is_directory: false,
            });
        } else {
            return Err(format!(
                "'{}' is a link or another special filesystem object. Put Back accepts only regular files and folders.",
                relative
            ));
        }
    }
    Ok(())
}

#[cfg(unix)]
fn scan_handover_fd(
    dir: &std::os::fd::OwnedFd,
    prefix: &str,
    depth: usize,
    entries: &mut Vec<HandoverEntry>,
) -> Result<(), String> {
    use std::os::fd::{AsRawFd, FromRawFd, OwnedFd};
    use std::os::unix::ffi::{OsStrExt, OsStringExt};
    if depth > HANDOVER_MAX_DEPTH || entries.len() >= HANDOVER_MAX_ENTRIES {
        return Ok(());
    }
    let duplicated = unsafe { libc::dup(dir.as_raw_fd()) };
    if duplicated < 0 {
        return Err(format!(
            "Could not read '{}': {}",
            prefix,
            std::io::Error::last_os_error()
        ));
    }
    let stream = unsafe { libc::fdopendir(duplicated) };
    if stream.is_null() {
        unsafe { libc::close(duplicated) };
        return Err(format!(
            "Could not read '{}': {}",
            prefix,
            std::io::Error::last_os_error()
        ));
    }
    struct DirStream(*mut libc::DIR);
    impl Drop for DirStream {
        fn drop(&mut self) {
            unsafe { libc::closedir(self.0) };
        }
    }
    let stream = DirStream(stream);
    loop {
        let item = unsafe { libc::readdir(stream.0) };
        if item.is_null() {
            break;
        }
        let bytes = unsafe { std::ffi::CStr::from_ptr((*item).d_name.as_ptr()) }.to_bytes();
        if bytes == b"." || bytes == b".." || bytes.starts_with(b".") {
            continue;
        }
        let name_os = std::ffi::OsString::from_vec(bytes.to_vec());
        let name = name_os.to_string_lossy().into_owned();
        let relative = if prefix.is_empty() {
            name.clone()
        } else {
            format!("{}/{}", prefix, name)
        };
        let name_c = std::ffi::CString::new(name_os.as_bytes())
            .map_err(|e| format!("Could not inspect '{}': {}", relative, e))?;
        let mut stat: libc::stat = unsafe { std::mem::zeroed() };
        if unsafe {
            libc::fstatat(
                dir.as_raw_fd(),
                name_c.as_ptr(),
                &mut stat,
                libc::AT_SYMLINK_NOFOLLOW,
            )
        } != 0
        {
            return Err(format!(
                "Could not inspect '{}': {}",
                relative,
                std::io::Error::last_os_error()
            ));
        }
        match stat.st_mode & libc::S_IFMT {
            libc::S_IFDIR => {
                entries.push(HandoverEntry {
                    relative: relative.clone(),
                    is_directory: true,
                });
                let child = unsafe {
                    libc::openat(
                        dir.as_raw_fd(),
                        name_c.as_ptr(),
                        libc::O_RDONLY | libc::O_DIRECTORY | libc::O_NOFOLLOW | libc::O_CLOEXEC,
                    )
                };
                if child < 0 {
                    return Err(format!(
                        "'{}' changed or is a link. Put Back refuses to follow it. ({})",
                        relative,
                        std::io::Error::last_os_error()
                    ));
                }
                let child = unsafe { OwnedFd::from_raw_fd(child) };
                scan_handover_fd(&child, &relative, depth + 1, entries)?;
            }
            libc::S_IFREG => entries.push(HandoverEntry {
                relative,
                is_directory: false,
            }),
            _ => {
                return Err(format!(
                    "'{}' is a link or another special filesystem object. Put Back accepts only regular files and folders.",
                    relative
                ));
            }
        }
    }
    Ok(())
}

/// The hand-over manifest lives BESIDE the folder, never inside it.
///
/// Two reasons, both load-bearing. The user opens this folder in Finder, and a stray
/// bookkeeping file in it is noise they might delete. More importantly, keeping the
/// manifest outside the editable tree prevents it from ever entering the filtered
/// inventory shared by preview, reporting, and the put-back copy.
pub fn handover_manifest_path(folder: &Path) -> PathBuf {
    let name = folder
        .file_name()
        .map(|value| value.to_string_lossy().into_owned())
        .unwrap_or_else(|| "handover".to_string());
    folder.with_file_name(format!(".{}.manifest.json", name))
}

/// A relative host path as an HFS path. '/' separates on the host and ':' on the Mac.
pub fn guest_path_for(relative: &str) -> String {
    let mut path = String::from(":");
    for (index, part) in relative.split('/').enumerate() {
        if index > 0 {
            path.push(':');
        }
        path.push_str(part);
    }
    path
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn product_hfsplus_preserves_long_names_and_reserves_existing_destinations() {
        let long = "screen_shot_ 2026-06-10 at 14.08.06.jpg".to_string();
        assert!(plan_hfsplus_name_changes_for_names(&[long.clone()]).unwrap().is_empty());
        assert!(!plan_name_changes_for_names(&[long]).unwrap().is_empty(), "legacy boundary remains distinct");
        let changes = plan_hfsplus_name_changes_for_names(&[
            "10:30 notes.txt".into(), "10-30 notes.txt".into(), "10-30 notes 2.txt".into(),
        ]).unwrap();
        assert_eq!(changes.len(), 1);
        assert_eq!(changes[0].from, "10:30 notes.txt");
        assert_eq!(changes[0].to, "10-30 notes 3.txt");
        assert!(plan_hfsplus_name_changes_for_names(&["資料🚀.txt".into()]).unwrap_err().contains("Shortening cannot fix"));
    }

    #[test]
    fn product_hfsplus_selected_changes_keep_original_nested_parent_paths() {
        let root = std::env::temp_dir().join(format!("siliconsheep-product-names-{}-{}",
            std::process::id(), std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos()));
        let long_parent = "A long parent directory retained exactly by the HFS+ writer";
        let colon_parent = "10:30 notes";
        let parent = root.join(long_parent).join(colon_parent);
        std::fs::create_dir_all(&parent).unwrap();
        std::fs::write(parent.join("child:original.txt"), b"child preserved").unwrap();
        std::fs::write(parent.join("child-original.txt"), b"existing destination").unwrap();
        let top = root.join("top:parent");
        std::fs::create_dir(&top).unwrap();
        std::fs::write(top.join("top:child.txt"), b"top child preserved").unwrap();
        let plan = plan_hfsplus_name_changes(&root).unwrap();
        assert_eq!(plan.len(), 4);
        let child = plan.iter().find(|c| c.from == "child:original.txt").unwrap();
        assert_eq!(child.folder, format!("{}/{}", long_parent, colon_parent));
        assert_eq!(child.to, "child-original 2.txt");
        assert!(root.join(long_parent).is_dir());
        assert!(parent.join("child:original.txt").exists(), "preview must not rename");
        apply_selected_name_changes(&root, &plan).unwrap();
        let repaired = root.join(long_parent).join("10-30 notes");
        assert_eq!(std::fs::read(repaired.join("child-original 2.txt")).unwrap(), b"child preserved");
        assert_eq!(std::fs::read(repaired.join("child-original.txt")).unwrap(), b"existing destination");
        assert_eq!(std::fs::read(root.join("top-parent/top-child.txt")).unwrap(), b"top child preserved");
        assert!(plan_hfsplus_name_changes(&root).unwrap().is_empty(), "same policy accepts applied tree");
        std::fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    fn product_hfsplus_preflight_rejects_a_late_unsupported_name_without_renaming() {
        let root = std::env::temp_dir().join(format!("siliconsheep-product-race-{}-{}",
            std::process::id(), std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos()));
        std::fs::create_dir_all(&root).unwrap();
        let original = root.join("before:preview.txt");
        std::fs::write(&original, b"host bytes unchanged").unwrap();
        assert_eq!(plan_hfsplus_name_changes(&root).unwrap().len(), 1);
        std::fs::write(root.join("資料🚀.txt"), b"late addition").unwrap();
        assert!(plan_hfsplus_name_changes(&root).unwrap_err().contains("Shortening cannot fix"));
        assert_eq!(std::fs::read(&original).unwrap(), b"host bytes unchanged");
        assert!(!root.join("before-preview.txt").exists());
        assert_eq!(std::fs::read(root.join("資料🚀.txt")).unwrap(), b"late addition");
        std::fs::remove_dir_all(&root).unwrap();
    }

    fn status(json: &str) -> VolumeStatus {
        parse_status(json).expect("status parses")
    }

    #[test]
    fn retained_native_state_withholds_the_same_image_after_restart() {
        let root = std::env::temp_dir().join(format!(
            "siliconsheep-native-recovery-{}-{}",
            std::process::id(),
            std::thread::current().name().unwrap_or("test")
        ));
        let home = root.join("volumes").join(".volume-hfs-home-7-9");
        std::fs::create_dir_all(&home).unwrap();
        let image = root.join("disk.img");
        std::fs::write(&image, b"image").unwrap();
        std::fs::write(
            home.join("mount.json"),
            serde_json::to_vec(&serde_json::json!({
                "version": 1,
                "image": image.canonicalize().unwrap(),
                "mountpoint": home.join("volume"),
                "device": "",
                "phase": "attaching"
            }))
            .unwrap(),
        )
        .unwrap();
        assert!(has_native_recovery_state(&root, &image));
        assert!(!has_native_recovery_state(&root, &root.join("other.img")));
        std::fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn retained_native_exchange_state_withholds_the_same_image_and_survives_detach_failure() {
        let root = std::env::temp_dir().join(format!(
            "siliconsheep-exchange-recovery-{}-{}",
            std::process::id(),
            std::thread::current().name().unwrap_or("test")
        ));
        let _ = std::fs::remove_dir_all(&root);
        std::fs::create_dir_all(&root).unwrap();
        let image = root.join("exchange.dsk");
        std::fs::write(&image, b"exchange").unwrap();

        let home_dir = {
            let home = HfsHome::create(root.join(".exchange-hfs-home")).unwrap();
            let dir = home.path().to_path_buf();
            assert!(
                dir.file_name()
                    .and_then(|n| n.to_str())
                    .is_some_and(|n| n.starts_with(".exchange-hfs-home-")),
                "unexpected home name: {:?}",
                dir
            );
            std::fs::write(
                dir.join("mount.json"),
                serde_json::to_vec(&serde_json::json!({
                    "version": 1,
                    "image": image.canonicalize().unwrap(),
                    "mountpoint": dir.join("volume"),
                    "device": "",
                    "phase": "attaching"
                }))
                .unwrap(),
            )
            .unwrap();
            dir
            // `home` drops here; `hfs_unmount` fails because no macOS device is attached,
            // so `HfsHome::Drop` must keep `.exchange-hfs-home-*` and `mount.json` intact.
        };
        assert!(home_dir.join("mount.json").is_file());
        assert!(has_native_recovery_state(&root, &image));
        assert!(!has_native_recovery_state(&root, &root.join("other.img")));

        let retained_dir = {
            let mut home = HfsHome::create(root.join(".exchange-hfs-home")).unwrap();
            let dir = home.path().to_path_buf();
            std::fs::write(
                dir.join("mount.json"),
                serde_json::to_vec(&serde_json::json!({
                    "version": 1,
                    "image": image.canonicalize().unwrap(),
                    "mountpoint": dir.join("volume"),
                    "device": "/dev/disk999",
                    "phase": "mounted"
                }))
                .unwrap(),
            )
            .unwrap();
            home.retain_recovery();
            dir
        };
        assert!(retained_dir.join("mount.json").is_file());
        assert!(has_native_recovery_state(&root, &image));
        std::fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn parses_the_emulators_status_reply_verbatim() {
        let parsed = status(
            r#"{"ok":true,"outcome":"ok","path":"/tmp/work.img","drive":3,"os_err":0,
                "was_mounted":true,"blocks":32768,"volume_name":"Work Disk","elapsed_ms":24}"#,
        );
        assert!(parsed.ok);
        assert_eq!(parsed.outcome, "ok");
        assert_eq!(parsed.drive, 3);
        assert_eq!(parsed.blocks, 32768);
        assert_eq!(parsed.volume_name, "Work Disk");
        assert_eq!(parsed.elapsed_ms, 24);
        assert!(!parsed.busy());
        assert_eq!(parsed.sentence(), "");
    }

    #[test]
    fn refused_busy_is_its_own_case_and_keeps_the_emulators_sentence() {
        let parsed = status(
            r#"{"ok":false,"outcome":"refused-busy","path":"/tmp/work.img","os_err":-47,
                "error":"Mac OS is using a file on this disk, so it cannot be handed to the host right now. Close the file or quit the application, then try again."}"#,
        );
        assert!(parsed.busy());
        assert_eq!(parsed.os_err, -47);
        assert!(parsed.sentence().contains("Close the file"));
        let result: VolumeActionResult = parsed.into();
        assert!(result.busy);
        assert!(!result.ok);
        assert_eq!(result.outcome, "refused-busy");
        assert!(!result.message.is_empty());
    }

    #[test]
    fn a_busy_refusal_with_no_sentence_still_gets_one() {
        let parsed = status(r#"{"ok":false,"outcome":"refused-busy"}"#);
        assert_eq!(
            parsed.sentence(),
            "The Mac is using a file on this disk. Quit the application using it and try again."
        );
    }

    #[test]
    fn a_timeout_blames_the_seam_not_the_volume() {
        let parsed = status(r#"{"ok":false,"outcome":"timeout"}"#);
        assert!(parsed.sentence().contains("did not respond in time"));
        assert!(!parsed.busy());
    }

    #[test]
    fn a_timeout_preserves_the_guest_service_boundary_over_old_engine_wording() {
        for boundary in [None, Some("serviced-without-framed-reply"), Some("unknown")] {
            let mut reply = serde_json::json!({
                "ok": false, "outcome": "timeout",
                "error": "Mac OS did not respond in time. The disk was left as it was."
            });
            if let Some(boundary) = boundary {
                reply["loss_boundary"] = boundary.into();
            }
            let parsed = status(&reply.to_string());
            let result: VolumeActionResult = parsed.into();
            assert!(!result.ok);
            assert!(result.message.contains("may still be in progress"));
            assert!(!result.message.contains("left as it was"));
        }
        let parsed = status(r#"{"ok":false,"outcome":"timeout","loss_boundary":"not-serviced","error":"The disk was left as it was."}"#);
        assert_eq!(parsed.loss_boundary, "not-serviced");
        assert!(parsed.sentence().contains("did not start this disk action"));
        assert!(!parsed.sentence().contains("left as it was"));
    }

    #[test]
    fn already_is_a_success() {
        let parsed = status(r#"{"ok":true,"outcome":"already","path":"/tmp/w.img"}"#);
        assert!(parsed.ok);
        assert_eq!(parsed.sentence(), "");
        let result: VolumeActionResult = parsed.into();
        assert!(result.ok && !result.busy);
    }

    #[test]
    fn an_unknown_outcome_is_reported_rather_than_swallowed() {
        let parsed = status(r#"{"ok":false,"outcome":"something-new"}"#);
        assert!(parsed.sentence().contains("something-new"));
    }

    #[test]
    fn listing_keeps_mount_state_three_valued() {
        let listing = parse_listing(
            r#"{"ok":true,"driver_open":true,"refnum":-95,"window_refusals":0,
                "volumes":[
                  {"path":"/a.img","drive":2,"read_only":false,"installed":true,
                   "host_window":false,"blocks":32768,"mount_state":"mounted","volume_name":"A"},
                  {"path":"/b.img","drive":3,"read_only":true,"installed":true,
                   "host_window":true,"blocks":8,"mount_state":"cannot-measure","volume_name":""}
                ],"count":2}"#,
        )
        .expect("listing parses");
        assert!(listing.driver_open);
        // Never hardcode the refnum: measured -96 on one profile and -95 on another.
        assert_eq!(listing.refnum, -95);
        assert_eq!(listing.count, 2);
        assert_eq!(listing.volumes[0].mount_state, MOUNT_STATE_MOUNTED);
        assert_eq!(listing.volumes[1].mount_state, MOUNT_STATE_CANNOT_MEASURE);
        assert!(listing.volumes[1].host_window);
        assert!(listing.volumes[1].read_only);
    }

    #[test]
    fn cannot_measure_is_never_folded_into_not_mounted() {
        for state in [
            MOUNT_STATE_MOUNTED,
            MOUNT_STATE_NOT_MOUNTED,
            MOUNT_STATE_CANNOT_MEASURE,
        ] {
            let listing = parse_listing(&format!(
                r#"{{"ok":true,"driver_open":true,"volumes":[{{"path":"/a","mount_state":"{}"}}],"count":1}}"#,
                state
            ))
            .unwrap();
            assert_eq!(listing.volumes[0].mount_state, state);
        }
    }

    #[test]
    fn the_desktop_database_is_never_a_host_managed_name() {
        assert!(is_guest_only_name("Desktop DB"));
        assert!(is_guest_only_name("desktop df"));
        assert!(!is_guest_only_name("Readme.txt"));
    }

    /// The one-name form the rest of these tests read against, with nothing taken.
    fn hfs_safe_name(name: &str) -> Result<String, String> {
        hfs_fitted_name(name, &std::collections::BTreeSet::new())
    }

    #[test]
    fn guest_names_are_trimmed_to_what_hfs_can_hold() {
        assert_eq!(hfs_safe_name("Readme.txt").unwrap(), "Readme.txt");
        assert_eq!(hfs_safe_name("a:b/c").unwrap(), "a-b/c");
        let long = format!("{}.txt", "x".repeat(60));
        let safe = hfs_safe_name(&long).unwrap();
        assert_eq!(safe.chars().count(), 31);
        assert!(safe.ends_with(".txt"));
        assert!(hfs_safe_name("   ").is_err());
    }

    /// The boundary itself, from both sides. Off by one here either mangles a name that
    /// was always legal or ships one the Mac then refuses.
    #[test]
    fn the_thirty_one_character_boundary_is_exact() {
        let exactly = "a".repeat(31);
        assert_eq!(hfs_safe_name(&exactly).unwrap(), exactly);
        let one_over = "a".repeat(32);
        let fitted = hfs_safe_name(&one_over).unwrap();
        assert_eq!(fitted, "a".repeat(31));
        assert_eq!(fitted.chars().count(), HFS_NAME_MAX);
    }

    /// The user's screenshot, which is the case that stranded a disk off the Mac.
    #[test]
    fn shortening_keeps_the_extension() {
        let fitted = hfs_safe_name("screen_shot_ 2026-06-10 at 14.08.06.jpg").unwrap();
        assert_eq!(fitted.chars().count(), 31);
        assert!(fitted.ends_with(".jpg"), "got {}", fitted);
        assert!(
            fitted.starts_with("screen_shot_ 2026-06-10 at"),
            "got {}",
            fitted
        );
    }

    /// A name that is nothing but a dot and a long tail has no extension to preserve --
    /// `.profile` is a whole name, not a suffix -- so the whole thing is truncated.
    #[test]
    fn a_name_that_is_all_extension_is_truncated_whole() {
        let fitted = hfs_safe_name(&format!(".{}", "z".repeat(60))).unwrap();
        assert_eq!(fitted.chars().count(), 31);
        assert!(fitted.starts_with(".zzz"), "got {}", fitted);
        // A long tail after the last dot is part of the name, not a type suffix.
        let fitted = hfs_safe_name(&format!("{}.notanextension", "y".repeat(40))).unwrap();
        assert_eq!(fitted, "y".repeat(31));
    }

    /// THE ONE THAT DESTROYS DATA IF IT REGRESSES. Two long names that truncate to the
    /// same thing are one file on the volume, and the second copy replaces the first.
    #[test]
    fn truncation_collisions_are_de_duplicated() {
        let names = vec![
            format!("{}-one.txt", "w".repeat(40)),
            format!("{}-two.txt", "w".repeat(40)),
            format!("{}-three.txt", "w".repeat(40)),
        ];
        let changes = plan_name_changes_for_names(&names).unwrap();
        assert_eq!(changes.len(), 3);
        let fitted: Vec<&str> = changes.iter().map(|c| c.to.as_str()).collect();
        assert_eq!(fitted[0].chars().count(), 31);
        assert_eq!(fitted[1], format!("{} 2.txt", "w".repeat(25)));
        assert_eq!(fitted[2], format!("{} 3.txt", "w".repeat(25)));
        let unique: std::collections::BTreeSet<String> =
            fitted.iter().map(|n| n.to_lowercase()).collect();
        assert_eq!(
            unique.len(),
            3,
            "two files would land on one name: {:?}",
            fitted
        );
        for name in fitted {
            assert!(
                name.chars().count() <= 31,
                "de-duplication overflowed: {}",
                name
            );
            assert!(name.ends_with(".txt"));
        }
    }

    /// HFS is case-insensitive, so these are one name on the volume even though the host
    /// happily holds both.
    #[test]
    fn names_differing_only_in_case_are_de_duplicated_too() {
        let names = vec!["Report.txt".to_string(), "report.txt".to_string()];
        let changes = plan_name_changes_for_names(&names).unwrap();
        assert_eq!(changes.len(), 1);
        assert_eq!(changes[0].from, "report.txt");
        assert_eq!(changes[0].to, "report 2.txt");
    }

    /// THE ANTI-DIVERGENCE GATE. `sheep stage` shortens Software Library filenames in
    /// Python (`install-hfs-tree.py::_fitted_name`) because the CLI is Python; this
    /// function does it in Rust because it also has to rename the user's own files.
    /// Two implementations of one rule that disagree would show the user one name and
    /// put another on the volume, so both read the SAME table of expected answers --
    /// see `SheepShaver/tools/testdata/hfs-fitted-names.json` for the fuller why.
    #[test]
    fn the_shared_case_table_is_answered_identically() {
        let table: serde_json::Value = serde_json::from_str(include_str!(
            "../../../SheepShaver/tools/testdata/hfs-fitted-names.json"
        ))
        .expect("the shared case table parses");

        let cases = table["fitted"].as_array().expect("fitted cases");
        assert!(cases.len() >= 10, "the table lost its cases");
        for case in cases {
            let name = case["name"].as_str().unwrap();
            let taken: std::collections::BTreeSet<String> = case["taken"]
                .as_array()
                .unwrap()
                .iter()
                .map(|v| v.as_str().unwrap().to_string())
                .collect();
            let expect = case["expect"].as_str().unwrap();
            let got =
                hfs_fitted_name(name, &taken).unwrap_or_else(|e| panic!("{}: {}", case["why"], e));
            assert_eq!(got, expect, "{}", case["why"]);
        }

        for case in table["refused"].as_array().expect("refused cases") {
            let name = case["name"].as_str().unwrap();
            assert!(
                hfs_fitted_name(name, &std::collections::BTreeSet::new()).is_err(),
                "{}",
                case["why"]
            );
        }

        for case in table["macroman"].as_array().expect("macroman cases") {
            let name = case["name"].as_str().unwrap();
            let expected: Vec<&str> = case["offending"]
                .as_array()
                .unwrap()
                .iter()
                .map(|value| value.as_str().unwrap())
                .collect();
            let got: Vec<String> = macroman_offending_characters(name)
                .iter()
                .map(char::to_string)
                .collect();
            assert_eq!(got, expected, "{}", case["why"]);
            if expected.is_empty() {
                assert!(check_macroman_name(name).is_ok(), "{}", case["why"]);
            } else {
                let message = check_macroman_name(name).expect_err("unsupported name refused");
                for character in expected {
                    assert!(message.contains(character), "{}: {}", case["why"], message);
                }
                assert!(message.contains("Shortening cannot fix unsupported characters"));
                assert!(message.contains("Rename the file or folder"));
            }
        }
    }

    #[test]
    fn root_and_nested_unencodable_names_are_refused_by_the_read_only_walk() {
        let root = scratch("macroman-tree");
        std::fs::create_dir_all(root.join("Nested")).unwrap();
        std::fs::write(root.join("資料.txt"), b"root").unwrap();
        let root_error = plan_name_changes(&root).expect_err("root CJK name refused");
        assert!(root_error.contains("資"), "{}", root_error);
        std::fs::remove_file(root.join("資料.txt")).unwrap();
        std::fs::write(root.join("Nested").join("Launch 🚀.txt"), b"nested").unwrap();
        let nested_error = plan_name_changes(&root).expect_err("nested emoji name refused");
        assert!(nested_error.contains("🚀"), "{}", nested_error);
        let _ = std::fs::remove_dir_all(root);
    }

    /// Names that already fit are left completely alone: an offer nobody needs is noise.
    #[test]
    fn names_that_fit_are_not_offered_for_renaming() {
        let names = vec!["Readme".to_string(), "Photo.jpg".to_string()];
        assert!(plan_name_changes_for_names(&names).unwrap().is_empty());
    }

    /// A colon is the classic Mac OS path separator, and a name carrying one is refused
    /// by the same helper for the same reason. It is offered the same way.
    #[test]
    fn a_colon_is_offered_the_same_way_as_a_long_name() {
        let changes = plan_name_changes_for_names(&["10:30 notes".to_string()]).unwrap();
        assert_eq!(changes[0].to, "10-30 notes");
    }

    #[test]
    fn a_tree_is_planned_and_then_renamed_to_match() {
        let root = std::env::temp_dir().join(format!("ss-names-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        let folder = format!("{} folder", "d".repeat(40));
        std::fs::create_dir_all(root.join(&folder)).unwrap();
        let inner = format!("{}.txt", "i".repeat(40));
        std::fs::write(root.join(&folder).join(&inner), b"x").unwrap();
        std::fs::write(root.join("fine.txt"), b"x").unwrap();

        let planned = plan_name_changes(&root).unwrap();
        assert_eq!(planned.len(), 2, "got {:?}", planned);
        assert_eq!(planned[0].folder, "");
        assert_eq!(planned[0].from, folder);
        // The child is REPORTED under the folder's new name, which is where it will be.
        assert_eq!(planned[1].folder, planned[0].to);
        assert_eq!(planned[1].from, inner);

        let applied = apply_name_changes(&root).unwrap();
        assert_eq!(applied, planned, "the offer must match what is then done");
        assert!(root.join(&planned[0].to).join(&planned[1].to).is_file());
        assert!(root.join("fine.txt").is_file());
        // Nothing left to do: a second pass finds nothing.
        assert!(plan_name_changes(&root).unwrap().is_empty());
        let _ = std::fs::remove_dir_all(&root);
    }

    #[test]
    fn an_offline_action_reports_success_with_no_guest_involved() {
        let result = VolumeActionResult::offline("/tmp/work.img");
        assert!(result.ok && !result.busy);
        assert_eq!(result.path, "/tmp/work.img");
        assert_eq!(result.message, "");
    }

    fn entry(relative: &str, is_directory: bool) -> HandoverEntry {
        HandoverEntry {
            relative: relative.to_string(),
            is_directory,
        }
    }

    #[test]
    fn a_put_back_writes_what_is_in_the_folder() {
        let plan = plan_put_back(
            &[entry("Notes.txt", false)],
            &[entry("Notes.txt", false), entry("New.txt", false)],
        );
        assert_eq!(plan.copy_files, vec!["New.txt", "Notes.txt"]);
        assert!(plan.delete_files.is_empty());
    }

    #[test]
    fn a_put_back_removes_what_the_user_deleted_from_the_folder() {
        let plan = plan_put_back(
            &[entry("Gone.txt", false), entry("Kept.txt", false)],
            &[entry("Kept.txt", false)],
        );
        assert_eq!(plan.delete_files, vec!["Gone.txt"]);
        assert_eq!(plan.copy_files, vec!["Kept.txt"]);
    }

    /// The trap this whole manifest exists to avoid.
    ///
    /// `Desktop DB` and `Desktop DF` are invisible on the Mac, so the hand-over never
    /// exports them and the user never sees them in the folder. If deletion were scoped to
    /// "everything on the volume that is not in the folder" rather than "everything this
    /// hand-over took out", a put-back would delete the Finder's whole Desktop database --
    /// every custom icon and comment on the volume with it.
    #[test]
    fn a_put_back_never_deletes_what_the_hand_over_did_not_take() {
        let plan = plan_put_back(&[entry("Notes.txt", false)], &[entry("Notes.txt", false)]);
        assert!(plan.delete_files.is_empty());
        assert!(plan.delete_directories.is_empty());
        // Nothing about Desktop DB can reach the plan at all: it was never exported.
        let combined = [plan.copy_files, plan.delete_files, plan.delete_directories].concat();
        assert!(!combined.iter().any(|name| name.starts_with("Desktop D")));
    }

    #[test]
    fn folders_are_created_shallowest_first_and_removed_deepest_first() {
        let plan = plan_put_back(
            &[
                entry("Old", true),
                entry("Old/Deeper", true),
                entry("Old/Deeper/f.txt", false),
            ],
            &[
                entry("Games", true),
                entry("Games/Saves", true),
                entry("Games/Saves/a", false),
            ],
        );
        assert_eq!(plan.create_directories, vec!["Games", "Games/Saves"]);
        assert_eq!(plan.copy_files, vec!["Games/Saves/a"]);
        assert_eq!(plan.delete_directories, vec!["Old/Deeper", "Old"]);
        assert_eq!(plan.delete_files, vec!["Old/Deeper/f.txt"]);
    }

    #[test]
    fn host_relative_paths_become_hfs_paths() {
        assert_eq!(guest_path_for("Notes.txt"), ":Notes.txt");
        assert_eq!(
            guest_path_for("Games/Saves/Marathon"),
            ":Games:Saves:Marathon"
        );
        assert_eq!(hfs_join(":", "Notes.txt"), ":Notes.txt");
        assert_eq!(hfs_join(":Games:", "Saves"), ":Games:Saves");
        assert_eq!(hfs_join(":Games", "Saves"), ":Games:Saves");
    }

    #[test]
    fn scanning_a_hand_over_folder_ignores_its_own_bookkeeping() {
        let root =
            std::env::temp_dir().join(format!("siliconsheep-handover-scan-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        std::fs::create_dir_all(root.join("Games/Saves")).unwrap();
        std::fs::write(root.join("Notes.txt"), b"hi").unwrap();
        std::fs::write(root.join("Games/Saves/Marathon"), b"save").unwrap();
        std::fs::write(root.join(".DS_Store"), b"junk").unwrap();
        std::fs::write(root.join("Games/.DS_Store"), b"nested junk").unwrap();

        let mut found = scan_handover_folder(&root).unwrap();
        found.sort_by(|a, b| a.relative.cmp(&b.relative));
        let names: Vec<&str> = found.iter().map(|e| e.relative.as_str()).collect();
        assert_eq!(
            names,
            vec!["Games", "Games/Saves", "Games/Saves/Marathon", "Notes.txt"]
        );
        assert!(found[0].is_directory);
        let _ = std::fs::remove_dir_all(&root);
    }

    #[test]
    fn put_back_staging_contains_exactly_the_scanned_inventory() {
        let root = scratch("handover-staging");
        let source = root.join("source");
        let staging = root.join("staging");
        std::fs::create_dir_all(source.join("Games")).unwrap();
        std::fs::write(source.join("Read Me"), b"ordinary").unwrap();
        std::fs::write(source.join("Games/Save"), b"save").unwrap();
        std::fs::write(source.join(".DS_Store"), b"root bookkeeping").unwrap();
        std::fs::write(source.join("Games/.DS_Store"), b"nested bookkeeping").unwrap();

        let mut present = scan_handover_folder(&source).unwrap();
        present.sort_by(|a, b| a.relative.cmp(&b.relative));
        let plan = plan_put_back(&[], &present);
        stage_handover_inventory(&source, &present, &staging).unwrap();

        assert_eq!(plan.create_directories, vec!["Games"]);
        assert_eq!(plan.copy_files, vec!["Games/Save", "Read Me"]);
        let mut staged = scan_handover_folder(&staging).unwrap();
        staged.sort_by(|a, b| a.relative.cmp(&b.relative));
        assert_eq!(staged, present, "preview/plan and copy inventory diverged");
        assert!(!staging.join(".DS_Store").exists());
        assert!(!staging.join("Games/.DS_Store").exists());
        let _ = std::fs::remove_dir_all(&root);
    }

    #[cfg(unix)]
    #[test]
    fn hand_over_scan_refuses_links_and_special_files_without_following_them() {
        use std::os::unix::fs::symlink;
        use std::os::unix::net::UnixListener;

        fn refusal_for(name: &str, build: impl FnOnce(&std::path::Path)) {
            let root = scratch(name);
            std::fs::create_dir_all(&root).unwrap();
            build(&root);
            let error = scan_handover_folder(&root).unwrap_err();
            assert!(
                error.contains("link or another special filesystem object"),
                "unexpected refusal: {}",
                error
            );
            let _ = std::fs::remove_dir_all(&root);
        }

        refusal_for("handover-file-symlink", |root| {
            let outside = root.join(".outside-file");
            std::fs::write(&outside, b"must not be inventoried").unwrap();
            symlink(&outside, root.join("Linked File")).unwrap();
        });
        refusal_for("handover-directory-symlink", |root| {
            let outside = root.join(".outside-folder");
            std::fs::create_dir_all(&outside).unwrap();
            std::fs::write(outside.join("Secret"), b"must not be traversed").unwrap();
            symlink(&outside, root.join("Linked Folder")).unwrap();
        });
        refusal_for("handover-broken-symlink", |root| {
            symlink(root.join("missing"), root.join("Broken Link")).unwrap();
        });
        refusal_for("handover-fifo", |root| {
            use std::os::unix::ffi::OsStrExt;
            let path = root.join("Pipe");
            let name = std::ffi::CString::new(path.as_os_str().as_bytes()).unwrap();
            assert_eq!(unsafe { libc::mkfifo(name.as_ptr(), 0o600) }, 0);
        });
        let socket_root =
            std::path::PathBuf::from(format!("/tmp/ns-handover-socket-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&socket_root);
        std::fs::create_dir_all(&socket_root).unwrap();
        let _listener = UnixListener::bind(socket_root.join("Socket")).unwrap();
        let error = scan_handover_folder(&socket_root).unwrap_err();
        assert!(error.contains("link or another special filesystem object"));
        let _ = std::fs::remove_dir_all(&socket_root);
    }

    #[test]
    fn put_back_staging_refuses_inventory_substitution_and_path_escape() {
        let root = scratch("handover-staging-refusals");
        let source = root.join("source");
        let staging = root.join("staging");
        std::fs::create_dir_all(&source).unwrap();
        std::fs::write(source.join("Document"), b"previewed").unwrap();
        let present = scan_handover_folder(&source).unwrap();

        std::fs::remove_file(source.join("Document")).unwrap();
        std::fs::create_dir(source.join("Document")).unwrap();
        let error = stage_handover_inventory(&source, &present, &staging).unwrap_err();
        assert!(error.contains("changed after preview"), "{}", error);
        assert!(
            !staging.exists(),
            "validation must precede staging creation"
        );

        let forged = vec![HandoverEntry {
            relative: "../Outside".to_string(),
            is_directory: false,
        }];
        let error = stage_handover_inventory(&source, &forged, &staging).unwrap_err();
        assert!(error.contains("unsafe path"), "{}", error);
        assert!(!staging.exists());
        let _ = std::fs::remove_dir_all(&root);
    }

    #[cfg(unix)]
    #[test]
    fn put_back_staging_refuses_file_and_directory_symlink_substitution() {
        use std::os::unix::fs::symlink;
        for directory in [false, true] {
            let root = scratch(if directory {
                "handover-directory-link-substitution"
            } else {
                "handover-file-link-substitution"
            });
            let source = root.join("source");
            let outside = root.join("outside");
            let staging = root.join("staging");
            std::fs::create_dir_all(&source).unwrap();
            if directory {
                std::fs::create_dir(source.join("Selected")).unwrap();
                std::fs::write(source.join("Selected/Inside"), b"previewed").unwrap();
            } else {
                std::fs::write(source.join("Selected"), b"previewed").unwrap();
            }
            let present = scan_handover_folder(&source).unwrap();
            if directory {
                std::fs::remove_dir_all(source.join("Selected")).unwrap();
            } else {
                std::fs::remove_file(source.join("Selected")).unwrap();
            }
            if directory {
                std::fs::create_dir_all(&outside).unwrap();
                std::fs::write(outside.join("Outside"), b"must never be staged").unwrap();
                symlink(&outside, source.join("Selected")).unwrap();
            } else {
                std::fs::write(&outside, b"must never be staged").unwrap();
                symlink(&outside, source.join("Selected")).unwrap();
            }
            let error = stage_handover_inventory(&source, &present, &staging).unwrap_err();
            assert!(
                error.contains("link or another special filesystem object"),
                "{}",
                error
            );
            assert!(
                !staging.exists(),
                "outside content was materialized before refusal"
            );
            let _ = std::fs::remove_dir_all(&root);
        }
    }

    #[cfg(unix)]
    #[test]
    fn descriptor_walk_refuses_an_ancestor_swapped_after_inventory_check() {
        use std::os::unix::fs::symlink;
        let root = scratch("handover-ancestor-race");
        let source = root.join("source");
        let outside = root.join("outside");
        std::fs::create_dir_all(source.join("Accepted/Child")).unwrap();
        std::fs::write(source.join("Accepted/Child/Inside"), b"previewed").unwrap();
        std::fs::create_dir_all(&outside).unwrap();
        std::fs::write(outside.join("Outside"), b"must never be staged").unwrap();
        let present = scan_handover_folder(&source).unwrap();
        let staging = HfsHome::create(root.join(".put-back-staging")).unwrap();
        let error = stage_handover_inventory_with(&source, &present, staging.path(), || {
            std::fs::remove_dir_all(source.join("Accepted")).unwrap();
            symlink(&outside, source.join("Accepted")).unwrap();
        })
        .unwrap_err();
        assert!(error.contains("refuses to follow"), "{}", error);
        assert!(
            !staging.path().join("Accepted/Outside").exists(),
            "ancestor substitution materialized outside-root bytes"
        );
        let staging_path = staging.path().to_path_buf();
        drop(staging);
        assert!(!staging_path.exists(), "temporary staging survived refusal");
        let _ = std::fs::remove_dir_all(&root);
    }

    #[cfg(unix)]
    #[test]
    fn final_file_special_substitution_is_bounded_and_cleans_staging() {
        use std::os::unix::ffi::OsStrExt;
        use std::os::unix::net::UnixListener;

        for socket in [false, true] {
            let kind = if socket { "socket" } else { "fifo" };
            let root =
                std::path::PathBuf::from(format!("/tmp/ns-final-{}-{}", kind, std::process::id()));
            let _ = std::fs::remove_dir_all(&root);
            std::fs::create_dir_all(&root).unwrap();
            let source = root.join("source");
            std::fs::create_dir_all(&source).unwrap();
            std::fs::write(source.join("Selected"), b"previewed").unwrap();
            let present = scan_handover_folder(&source).unwrap();
            let staging = HfsHome::create(root.join(".put-back-staging")).unwrap();
            let started = std::time::Instant::now();
            let error = stage_handover_inventory_with(&source, &present, staging.path(), || {
                std::fs::remove_file(source.join("Selected")).unwrap();
                if socket {
                    let _listener = UnixListener::bind(source.join("Selected")).unwrap();
                } else {
                    let path = source.join("Selected");
                    let name = std::ffi::CString::new(path.as_os_str().as_bytes()).unwrap();
                    assert_eq!(unsafe { libc::mkfifo(name.as_ptr(), 0o600) }, 0);
                }
            })
            .unwrap_err();
            assert!(
                started.elapsed() < std::time::Duration::from_secs(2),
                "special-file refusal blocked: {}",
                error
            );
            assert!(error.contains("special"), "{}", error);
            assert!(!staging.path().join("Selected").exists());
            let staging_path = staging.path().to_path_buf();
            drop(staging);
            assert!(!staging_path.exists(), "temporary staging survived refusal");
            let _ = std::fs::remove_dir_all(&root);
        }
    }

    #[cfg(unix)]
    #[test]
    fn a_staging_refusal_leaves_real_hfs_unchanged_and_cleans_temporary_state() {
        use std::os::unix::fs::symlink;
        if native_hfs_tools_missing() || !native_copy_tool().is_file() {
            eprintln!("skipping: hdiutil or ditto is unavailable here");
            return;
        }
        let root = scratch("handover-refusal-recovery");
        let image = root.join("work.dsk");
        format_volume(&image, "Work Disk");
        let seed = root.join("seed");
        std::fs::create_dir_all(&seed).unwrap();
        std::fs::write(seed.join("Keep"), b"guest bytes").unwrap();
        install_tree(&seed, &image).unwrap();

        let folder = root.join("handover");
        std::fs::create_dir_all(&folder).unwrap();
        std::fs::write(folder.join("Keep"), b"preview bytes").unwrap();
        let present = scan_handover_folder(&folder).unwrap();
        std::fs::remove_file(folder.join("Keep")).unwrap();
        symlink(root.join("seed/Keep"), folder.join("Keep")).unwrap();

        let staging_path;
        {
            let staging = HfsHome::create(root.join(".put-back-staging")).unwrap();
            staging_path = staging.path().to_path_buf();
            let error = stage_handover_inventory(&folder, &present, staging.path()).unwrap_err();
            assert!(
                error.contains("link or another special filesystem object"),
                "{}",
                error
            );
        }
        assert!(!staging_path.exists(), "temporary staging survived refusal");

        let home = root.join("home");
        std::fs::create_dir_all(&home).unwrap();
        hfs_mount(&image, &home).unwrap();
        let back = root.join("back");
        hfs_get_path(":Keep", &back, &home).unwrap();
        let _ = hfs_unmount(&home);
        assert_eq!(std::fs::read(back).unwrap(), b"guest bytes");
        let _ = std::fs::remove_dir_all(&root);
    }

    fn native_hfs_tools_missing() -> bool {
        HOST_HFS_TOOLS
            .iter()
            .any(|tool| crate::vm::find_host_tool(tool).is_none())
    }

    fn native_copy_tool() -> std::path::PathBuf {
        PathBuf::from("/usr/bin/ditto")
    }

    fn install_tree(source_dir: &Path, image: &Path) -> Result<(), String> {
        install_tree_onto_volume_with(&native_copy_tool(), source_dir, image)
    }

    fn scratch(name: &str) -> std::path::PathBuf {
        let root = std::env::temp_dir().join(format!(
            "siliconsheep-{}-{}-{}",
            name,
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        let _ = std::fs::remove_dir_all(&root);
        std::fs::create_dir_all(&root).unwrap();
        root
    }

    fn format_volume(image: &Path, name: &str) {
        assert!(std::process::Command::new(crate::python_runtime::interpreter())
            .arg(native_hfsplus_script().unwrap())
            .args(["create", "--image"])
            .arg(image)
            .args(["--size", "33554432", "--name", name])
            .output()
            .unwrap()
            .status
            .success());
    }

    /// A host file the way a classic Mac application is: almost nothing in the data fork,
    /// everything in the resource fork, with a type and creator that say what it is.
    #[cfg(target_os = "macos")]
    fn write_forked_file(path: &Path, data: &[u8], resource: &[u8]) {
        std::fs::write(path, data).unwrap();
        std::fs::write(path.join("..namedfork/rsrc"), resource).unwrap();
        let mut finfo = [0u8; 32];
        finfo[0..4].copy_from_slice(b"APPL");
        finfo[4..8].copy_from_slice(b"MACS");
        write_native_mac_file(
            path,
            &MacFile {
                data: data.to_vec(),
                resource: resource.to_vec(),
                finder_info: finfo,
            },
        )
        .unwrap();
    }

    #[cfg(target_os = "macos")]
    fn finder_info(path: &Path) -> [u8; 32] {
        use std::os::unix::ffi::OsStrExt;
        let path = std::ffi::CString::new(path.as_os_str().as_bytes()).unwrap();
        let name = std::ffi::CString::new("com.apple.FinderInfo").unwrap();
        let mut value = [0u8; 32];
        let size = unsafe {
            libc::getxattr(
                path.as_ptr(),
                name.as_ptr(),
                value.as_mut_ptr().cast(),
                value.len(),
                0,
                0,
            )
        };
        assert_eq!(size, value.len() as isize);
        value
    }

    #[test]
    #[cfg(target_os = "macos")]
    fn staging_a_dropped_file_carries_its_resource_fork() {
        let root = scratch("stage-forks");
        let source = root.join("Marathon");
        write_forked_file(&source, b"", b"CODE resources live here");
        assert_eq!(resource_fork_len(&source), 24);

        let staged = root.join("staged");
        stage_file_with_forks(&source, &staged).unwrap();
        assert_eq!(resource_fork_len(&staged), 24);
        assert_eq!(
            std::fs::read(staged.join("..namedfork/rsrc")).unwrap(),
            b"CODE resources live here"
        );
        let _ = std::fs::remove_dir_all(&root);
    }

    /// What actually loses a resource fork, measured rather than assumed.
    ///
    /// I expected `std::fs::copy` to be the trap and it is NOT: on macOS it goes through
    /// `fcopyfile` with `COPYFILE_ALL` and carries the fork. What loses it is any copy that
    /// reads bytes and writes bytes -- reading the file and writing a new one, which is what
    /// a naive implementation and every non-macOS mental model does. So the staging check
    /// stays: it is cheap, and it is the only thing standing between a wrong copy primitive
    /// and an application that arrives on the user's Mac looking right and doing nothing.
    #[test]
    #[cfg(target_os = "macos")]
    fn a_byte_for_byte_rewrite_loses_the_resource_fork_which_is_why_staging_checks() {
        let root = scratch("stage-control");
        let source = root.join("Marathon");
        write_forked_file(&source, b"data", b"CODE resources live here");

        let rewritten = root.join("rewritten");
        std::fs::write(&rewritten, std::fs::read(&source).unwrap()).unwrap();
        assert_eq!(resource_fork_len(&rewritten), 0);

        // And the surprise, recorded so nobody re-derives it: this one is safe on macOS.
        let copied = root.join("copied");
        std::fs::copy(&source, &copied).unwrap();
        assert_eq!(
            resource_fork_len(&copied),
            24,
            "std::fs::copy stopped carrying resource forks -- re-take this measurement"
        );

        // The check refuses the bad one rather than shipping it.
        let refused = stage_file_with_forks(Path::new("/nonexistent/Marathon"), &root.join("x"));
        assert!(refused.is_err());
        let _ = std::fs::remove_dir_all(&root);
    }

    /// A file the catalog cannot record is refused, and refused by SIZE, at the boundary.
    ///
    /// 2 GiB exactly is the first refused value, not 4 GiB where the arithmetic actually
    /// wraps: classic Mac OS reads fork sizes as signed 32-bit in enough places that the
    /// 2-4 GiB range is untested rather than known-good.
    #[test]
    fn the_per_file_ceiling_is_two_gib_exactly() {
        assert!(check_host_copy_size("ok", MAX_HOST_COPY_BYTES - 1).is_ok());
        let refused =
            check_host_copy_size("Big.bin", MAX_HOST_COPY_BYTES).expect_err("2 GiB is refused");
        // Actionable, and it names the file: a message the user cannot act on is the same
        // failure as a silent skip.
        assert!(refused.contains("Big.bin"), "{}", refused);
        assert!(refused.contains("2 GB"), "{}", refused);
        assert!(refused.contains("Nothing was copied"), "{}", refused);
        assert!(check_host_copy_size("Huge.bin", 5_138_022_400).is_err());
    }

    /// A sparse file, so this costs no disk: `set_len` reserves nothing on APFS and the
    /// guard only ever reads the length.
    fn write_sparse(path: &Path, len: u64) {
        std::fs::File::create(path).unwrap().set_len(len).unwrap();
        assert_eq!(std::fs::metadata(path).unwrap().len(), len);
    }

    /// The drop path refuses before it stages, and stages nothing.
    #[test]
    fn dropping_an_oversize_file_is_refused_not_skipped() {
        let root = scratch("oversize-drop");
        let source = root.join("Huge.bin");
        write_sparse(&source, MAX_HOST_COPY_BYTES);

        let staged = root.join("staged");
        let refused = stage_file_with_forks(&source, &staged).expect_err("refused");
        assert!(refused.contains("Huge.bin"), "{}", refused);
        assert!(refused.contains("2 GB"), "{}", refused);
        assert!(
            !staged.exists(),
            "nothing may be staged from a refused file"
        );
        let _ = std::fs::remove_dir_all(&root);
    }

    /// The put-back path refuses too, on a file nested in the user's own folder.
    ///
    /// Naming a script that does not exist proves WHERE the check runs: if it ran after
    /// the helper, the error would be about the missing helper instead.
    #[test]
    fn a_put_back_carrying_an_oversize_file_is_refused_before_the_helper_runs() {
        let root = scratch("oversize-tree");
        let folder = root.join("folder");
        std::fs::create_dir_all(folder.join("Nested")).unwrap();
        std::fs::write(folder.join("Notes"), b"fine").unwrap();
        write_sparse(&folder.join("Nested").join("Huge.bin"), MAX_HOST_COPY_BYTES);

        let refused = install_tree_onto_volume_with(
            Path::new("/nonexistent/install-hfs-tree.py"),
            &folder,
            Path::new("/nonexistent/volume.img"),
        )
        .expect_err("refused");
        assert!(refused.contains("Huge.bin"), "{}", refused);
        assert!(refused.contains("2 GB"), "{}", refused);

        // A tree of ordinary files still reaches the helper -- otherwise the test above
        // would pass with the check refusing everything.
        std::fs::remove_file(folder.join("Nested").join("Huge.bin")).unwrap();
        let reached = install_tree_onto_volume_with(
            Path::new("/nonexistent/install-hfs-tree.py"),
            &folder,
            Path::new("/nonexistent/volume.img"),
        )
        .expect_err("the missing helper still fails");
        assert!(
            reached.contains("metadata-preserving copy helper"),
            "{}",
            reached
        );
        let _ = std::fs::remove_dir_all(&root);
    }

    /// The resource fork is charged separately, so it is checked separately.
    ///
    /// Builds its fixture directly via `..namedfork/rsrc`, the same macOS-only path magic
    /// as `write_forked_file` above -- on Linux this errors at setup (`Marathon` is a plain
    /// file, not a directory), before the actual check under test ever runs (#1326).
    #[test]
    #[cfg(target_os = "macos")]
    fn an_oversize_resource_fork_is_refused_even_with_an_empty_data_fork() {
        let root = scratch("oversize-fork");
        let source = root.join("Marathon");
        std::fs::write(&source, b"").unwrap();
        std::fs::File::create(source.join("..namedfork/rsrc"))
            .unwrap()
            .set_len(MAX_HOST_COPY_BYTES)
            .unwrap();
        assert_eq!(resource_fork_len(&source), MAX_HOST_COPY_BYTES);

        let refused = check_host_file_forks(&source).expect_err("refused");
        assert!(refused.contains("Marathon"), "{}", refused);
        let _ = std::fs::remove_dir_all(&root);
    }

    /// A resource fork survives the whole trip: host -> volume -> host.
    ///
    /// This is the claim that matters for a classic Mac application. The outbound half is
    /// exactly what a quick drop does (`install-hfs-tree.py`, `hcopy -m`), and the inbound
    /// half is exactly what a hand-over does (`hcopy -m`, MacBinary decoded into a native
    /// macOS file). A `hcopy -r` on either side would leave the resource fork at zero.
    #[test]
    #[cfg(target_os = "macos")]
    fn a_resource_fork_survives_the_round_trip_to_the_volume_and_back() {
        if native_hfs_tools_missing() || !native_copy_tool().is_file() {
            eprintln!("skipping: hdiutil or ditto is unavailable here");
            return;
        }
        let root = scratch("fork-round-trip");
        let image = root.join("work.dsk");
        format_volume(&image, "Work Disk");

        let staging = root.join("staging");
        std::fs::create_dir_all(&staging).unwrap();
        let resource = b"CODE 0 -- everything an application is".to_vec();

        write_forked_file(&staging.join("Marathon"), b"data fork", &resource);

        install_tree(&staging, &image).unwrap();

        let home = root.join("home");
        std::fs::create_dir_all(&home).unwrap();
        hfs_mount(&image, &home).unwrap();
        let listing = hfs_list(":", &home).unwrap();
        let back = root.join("Marathon.back");
        hfs_get_path(":Marathon", &back, &home).unwrap();
        hfs_unmount(&home).unwrap();

        assert!(
            listing.iter().any(|entry| entry.name == "Marathon"),
            "{:?}",
            listing
        );
        assert_eq!(std::fs::read(&back).unwrap(), b"data fork");
        assert_eq!(
            std::fs::read(back.join("..namedfork/rsrc")).unwrap(),
            resource,
            "the resource fork did not survive: a Mac application would arrive broken"
        );
        let _ = std::fs::remove_dir_all(&root);
    }

    /// Hand over and put back, end to end, against a real HFS volume.
    ///
    /// Covers what a plan alone cannot: that the host tools actually move the bytes, that
    /// a file added on the host arrives, and that a file deleted on the host goes.
    #[test]
    #[cfg(target_os = "macos")]
    fn a_hand_over_round_trip_moves_the_bytes_both_ways() {
        if native_hfs_tools_missing() || !native_copy_tool().is_file() {
            eprintln!("skipping: hdiutil or ditto is unavailable here");
            return;
        }
        let root = scratch("handover-trip");
        let image = root.join("work.dsk");
        format_volume(&image, "Work Disk");
        let home = root.join("home");
        std::fs::create_dir_all(&home).unwrap();

        // Seed the volume with a file and a folder, through the shipping write path.
        let seed_tree = root.join("seed");
        std::fs::create_dir_all(seed_tree.join("Games")).unwrap();
        std::fs::write(seed_tree.join("Report.txt"), b"from the mac").unwrap();
        std::fs::write(seed_tree.join("Games/Save"), b"from the mac").unwrap();
        write_forked_file(
            &seed_tree.join("Games/Marathon"),
            b"application data",
            b"CODE resources",
        );
        // Why the Bud1 prefix (#2579): macOS removes a VOLUME-ROOT `.DS_Store` that lacks
        // the Desktop Services store magic (`00 00 00 01 'Bud1'`) from a mounted HFS+
        // image, asynchronously, within a few seconds of it appearing. Measured
        // 2026-10-21 on Darwin 27.0.0: a 22-byte text `.DS_Store` at the root was gone
        // after 3-4 s on 6/6 fresh mounts and missing after detach on 9/10 under load,
        // while the same bytes under another dotfile name, a nested `Games/.DS_Store`, and
        // a magic-prefixed root file were all kept. The test's old text fixture therefore
        // raced macOS on every read-write mount and failed as "guest bookkeeping was
        // deleted" although Put Back never touched it. The deleting process was not
        // identified, and this is not a product path: Put Back never writes or deletes a
        // dotfile on the guest. A malformed guest `.DS_Store` can still be removed by macOS
        // while SheepStation has the disk mounted; this fixture does not cover that.
        const GUEST_ROOT_DS: &[u8] = b"\x00\x00\x00\x01Bud1 guest root bookkeeping";
        const GUEST_NESTED_DS: &[u8] = b"\x00\x00\x00\x01Bud1 guest nested bookkeeping";
        std::fs::write(seed_tree.join(".DS_Store"), GUEST_ROOT_DS).unwrap();
        std::fs::write(seed_tree.join("Games/.DS_Store"), GUEST_NESTED_DS).unwrap();
        install_tree(&seed_tree, &image).unwrap();
        // `ditto` deliberately omits Finder bookkeeping. Seed these through the mounted
        // guest image so the round trip actually proves filtered host inventory leaves
        // pre-existing guest-only dotfiles untouched.
        hfs_mount(&image, &home).unwrap();
        std::fs::write(home.join("volume/.DS_Store"), GUEST_ROOT_DS).unwrap();
        std::fs::write(home.join("volume/Games/.DS_Store"), GUEST_NESTED_DS).unwrap();
        hfs_unmount(&home).unwrap();

        // Hand over.
        let folder = root.join("handover");
        std::fs::create_dir_all(&folder).unwrap();
        hfs_mount(&image, &home).unwrap();
        let mut exported = Vec::new();
        let mut skipped = Vec::new();
        hfs_export_tree(&home, ":", &folder, 0, &mut exported, "", &mut skipped).unwrap();
        hfs_unmount(&home).unwrap();
        assert!(skipped.is_empty(), "{:?}", skipped);
        assert_eq!(
            std::fs::read(folder.join("Report.txt")).unwrap(),
            b"from the mac"
        );
        assert_eq!(
            std::fs::read(folder.join("Games/Save")).unwrap(),
            b"from the mac"
        );
        assert_eq!(resource_fork_len(&folder.join("Games/Marathon")), 14);
        #[cfg(target_os = "macos")]
        assert_eq!(
            &finder_info(&folder.join("Games/Marathon"))[0..8],
            b"APPLMACS"
        );
        assert!(!folder.join(".DS_Store").exists());
        assert!(!folder.join("Games/.DS_Store").exists());

        // The user edits: one file changed, one added, one removed.
        std::fs::write(folder.join("Report.txt"), b"edited on the host").unwrap();
        std::fs::write(folder.join("Added.txt"), b"new here").unwrap();
        std::fs::write(folder.join(".DS_Store"), b"host root bookkeeping").unwrap();
        std::fs::write(folder.join("Games/.DS_Store"), b"host nested bookkeeping").unwrap();
        std::fs::create_dir(folder.join("Games/Empty Folder")).unwrap();
        std::fs::remove_file(folder.join("Games/Save")).unwrap();

        let present = scan_handover_folder(&folder).unwrap();
        let plan = plan_put_back(&exported, &present);
        assert_eq!(plan.delete_files, vec!["Games/Save"]);
        assert_eq!(
            plan.copy_files,
            vec!["Added.txt", "Games/Marathon", "Report.txt"]
        );

        hfs_mount(&image, &home).unwrap();
        for relative in &plan.delete_files {
            hfs_delete(&guest_path_for(relative)[1..], &home).unwrap();
        }
        hfs_unmount(&home).unwrap();
        let staging = root.join("put-back-staging");
        stage_handover_inventory(&folder, &present, &staging).unwrap();
        install_tree(&staging, &image).unwrap();

        hfs_mount(&image, &home).unwrap();
        let listing = hfs_list(":", &home).unwrap();
        let games = hfs_list(":Games:", &home).unwrap();
        let back = root.join("back.txt");
        hfs_get_path(":Report.txt", &back, &home).unwrap();
        let application = root.join("Marathon.back");
        hfs_get_path(":Games:Marathon", &application, &home).unwrap();
        let guest_root_ds = std::fs::read(home.join("volume/.DS_Store")).ok();
        let guest_nested_ds = std::fs::read(home.join("volume/Games/.DS_Store")).ok();
        hfs_unmount(&home).unwrap();

        let names: Vec<&str> = listing.iter().map(|e| e.name.as_str()).collect();
        assert!(names.contains(&"Added.txt"), "{:?}", names);
        assert!(names.contains(&"Games"), "{:?}", names);
        assert!(
            names.contains(&".DS_Store"),
            "guest bookkeeping was deleted: {:?}",
            names
        );
        assert!(
            games.iter().any(|entry| entry.name == ".DS_Store"),
            "nested guest bookkeeping was deleted: {:?}",
            games
        );
        // Present is not enough: the host folder held its own `.DS_Store` files, so prove
        // the guest's bytes were neither replaced nor rewritten by the put-back.
        assert_eq!(guest_root_ds.as_deref(), Some(GUEST_ROOT_DS));
        assert_eq!(guest_nested_ds.as_deref(), Some(GUEST_NESTED_DS));
        assert!(
            !games.iter().any(|entry| entry.name == "Save"),
            "{:?}",
            games
        );
        assert!(
            games
                .iter()
                .any(|entry| entry.name == "Empty Folder" && entry.is_directory),
            "empty directory was not installed: {:?}",
            games
        );
        assert_eq!(std::fs::read(&back).unwrap(), b"edited on the host");
        assert_eq!(std::fs::read(&application).unwrap(), b"application data");
        assert_eq!(
            std::fs::read(application.join("..namedfork/rsrc")).unwrap(),
            b"CODE resources"
        );
        #[cfg(target_os = "macos")]
        assert_eq!(&finder_info(&application)[0..8], b"APPLMACS");
        let _ = std::fs::remove_dir_all(&root);
    }

    #[test]
    fn two_host_writes_never_share_an_hfsutils_home() {
        // hfsutils keeps its current volume in ~/.hcwd. A shared home would let one write
        // silently redirect the other's hcopy onto the wrong volume, with both reporting
        // success -- and two windows of this app can act on the same Mac at once.
        let parent = std::env::temp_dir().join("siliconsheep-hfs-home-test");
        let first = HfsHome::create(parent.clone()).unwrap();
        let second = HfsHome::create(parent).unwrap();
        assert_ne!(first.path(), second.path());
        assert!(first.path().is_dir() && second.path().is_dir());
    }

    #[test]
    fn a_malformed_reply_is_an_error_not_a_default() {
        assert!(parse_status("not json").is_err());
        assert!(parse_listing("").is_err());
    }
}
