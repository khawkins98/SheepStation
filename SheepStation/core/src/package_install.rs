//! Write-ahead journaled SheepPkg v2 install, removal, and idempotent crash recovery (#330).
//!
//! Safety and isolation contract:
//! - Operates ONLY on a stopped, clean private clone with `StorageLock` held and an
//!   independently retained unmodified original disk.
//! - Stages beside destination, mutates the staged clone offline, validates both forks
//!   and Finder metadata offline without mounting, write-ahead journals every transition
//!   across rename boundaries (`fsync` file -> `rename` -> `fsync` dir), then publishes.
//! - Never modifies Apple system files (`System`, `Finder`, `Mac OS ROM`) in place,
//!   never reads or modifies personal CA (`sheepssl-ca.der`) or time-zone files, and
//!   never accepts guest-side receipts inside `Preferences:SheepStation Receipts:` as
//!   authorization for host writes or recovery.
//! - Repeated recovery converges idempotently to either the complete old state or the
//!   complete new state, refusing ambiguous ownership, stale evidence, path collisions,
//!   and modified destinations.

use serde::{Deserialize, Serialize};
#[cfg(not(target_os = "macos"))]
use sha2::{Digest, Sha256};
use std::collections::BTreeMap;
use std::fs::{File, OpenOptions};
#[cfg(not(target_os = "macos"))]
use std::io::Read;
use std::io::Write;
#[cfg(unix)]
use std::os::unix::fs::OpenOptionsExt;
#[cfg(target_os = "macos")]
use std::os::unix::io::AsRawFd;
use std::path::{Path, PathBuf};

#[cfg(target_os = "macos")]
extern "C" {
    fn sheeppkg_sha256_fd(fd: libc::c_int, out32: *mut u8) -> libc::c_int;
}

use crate::hfsplus_pkg_fs::{self, HfsPlusExpectedRemoval, HfsPlusFileSpec};
use crate::installed_state;
use crate::sheeppkg_v2::{
    self, FinderMetadata, VerifiedPackageMedia, VerifiedPayload, VerifiedUpgradeDisc,
    SHEEPSTATION_OS_PACKAGE_ID, UPGRADE_KIND_OS,
};
use crate::upgrade_plan;
use crate::vm::{self, StorageLock, VmProfile};

pub const SHEEPPKG_V2_JOURNAL_SCHEMA: u32 = 1;
pub const SHEEPPKG_V2_RECEIPT_SCHEMA: u32 = 1;
pub const JOURNAL_FILE: &str = "sheeppkg-v2-journal.json";
pub const INSTALLED_RECEIPTS_DIR: &str = "sheeppkg-v2-installed";

pub const OP_INSTALL: &str = "install";
pub const OP_REMOVE: &str = "remove";

pub const PHASE_PREPARED: &str = "prepared";
pub const PHASE_COMMITTING: &str = "committing";
pub const PHASE_COMMITTED: &str = "committed";
pub const PHASE_ABORTED: &str = "aborted";
pub const PHASE_UNRESOLVED: &str = "unresolved";

/// The largest journal or receipt that is read back, and so the largest that may be written. Do
/// not raise it for writing: SheepStation 1.0 has the same limit and does not start a Mac whose
/// journal is over it, and a settled journal stays in the Mac's folder.
const MAX_RECORD_BYTES: usize = 128 * 1024;

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
#[serde(rename_all = "camelCase")]
pub struct InstalledPayloadRecord {
    pub install_path: String,
    pub data_fork_sha256: String,
    pub data_fork_bytes: u64,
    pub resource_fork_sha256: String,
    pub resource_fork_bytes: u64,
    pub file_type: String,
    pub creator: String,
    pub fd_flags: u16,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
#[serde(rename_all = "camelCase")]
pub struct PackageInstalledReceipt {
    pub schema: u32,
    pub vm_id: String,
    pub disk_name: String,
    pub package_id: String,
    pub version: String,
    pub key_id: String,
    pub image_sha256: String,
    pub installed_at: String,
    pub payloads: Vec<InstalledPayloadRecord>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
#[serde(rename_all = "camelCase")]
pub struct JournalPackageReceipt {
    pub package_id: String,
    pub version: String,
    pub payloads: Vec<InstalledPayloadRecord>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
#[serde(rename_all = "camelCase")]
pub struct PackageJournal {
    pub schema: u32,
    pub operation_id: String,
    pub vm_id: String,
    pub disk_name: String,
    pub operation: String,
    pub phase: String,
    pub package_id: String,
    pub version: String,
    pub key_id: String,
    pub image_sha256: String,
    pub before_disk_sha256: String,
    pub after_disk_sha256: String,
    pub staged_disk_name: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub retained_original_sha256: Option<String>,
    pub payloads: Vec<InstalledPayloadRecord>,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub batch_receipts: Vec<JournalPackageReceipt>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub detail: Option<String>,
    pub updated_at: String,
}

#[cfg(any(test, feature = "test-support"))]
thread_local! {
    static INSTALL_FAULT: std::cell::RefCell<Option<&'static str>> = const { std::cell::RefCell::new(None) };
}

#[cfg(any(test, feature = "test-support"))]
pub fn set_install_fault(stage: Option<&'static str>) {
    INSTALL_FAULT.with(|f| *f.borrow_mut() = stage);
}

fn check_fault(stage: &str) -> Result<(), String> {
    #[cfg(any(test, feature = "test-support"))]
    {
        if INSTALL_FAULT.with(|f| *f.borrow() == Some(stage)) {
            return Err(format!("injected fault at {stage}"));
        }
    }
    #[cfg(not(any(test, feature = "test-support")))]
    let _ = stage;
    Ok(())
}

pub fn journal_path(vm_dir: &Path) -> PathBuf {
    vm_dir.join(JOURNAL_FILE)
}

pub fn installed_receipts_dir(vm_dir: &Path) -> PathBuf {
    vm_dir.join(INSTALLED_RECEIPTS_DIR)
}

pub fn installed_receipt_path(vm_dir: &Path, package_id: &str) -> Result<PathBuf, String> {
    if !crate::package_admission::is_valid_package_id(package_id) {
        return Err(format!("invalid package_id {package_id:?}"));
    }
    Ok(installed_receipts_dir(vm_dir).join(format!("{package_id}.json")))
}

pub fn sha256_file_stream(path: &Path) -> Result<String, String> {
    let mut opts = OpenOptions::new();
    opts.read(true);
    #[cfg(unix)]
    opts.custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK);
    #[cfg(not(target_os = "macos"))]
    let mut f = opts
        .open(path)
        .map_err(|e| format!("cannot open {} for digest: {e}", path.display()))?;
    #[cfg(target_os = "macos")]
    let f = opts
        .open(path)
        .map_err(|e| format!("cannot open {} for digest: {e}", path.display()))?;
    let meta = f.metadata().map_err(|e| e.to_string())?;
    if !meta.is_file() {
        return Err(format!("{} is not a regular file", path.display()));
    }
    #[cfg(target_os = "macos")]
    {
        let mut out = [0u8; 32];
        let ok = unsafe { sheeppkg_sha256_fd(f.as_raw_fd(), out.as_mut_ptr()) };
        if ok != 1 {
            return Err(format!("cannot hash {}: I/O read failure", path.display()));
        }
        Ok(out.iter().map(|b| format!("{b:02x}")).collect())
    }
    #[cfg(not(target_os = "macos"))]
    {
        let mut hasher = Sha256::new();
        let mut buf = vec![0u8; 256 * 1024];
        loop {
            let n = f.read(&mut buf).map_err(|e| e.to_string())?;
            if n == 0 {
                break;
            }
            hasher.update(&buf[..n]);
        }
        Ok(format!("{:x}", hasher.finalize()))
    }
}

pub(crate) fn sync_dir(dir: &Path) -> Result<(), String> {
    let d = File::open(dir).map_err(|e| format!("open dir {} failed: {e}", dir.display()))?;
    d.sync_all()
        .map_err(|e| format!("sync dir {} failed: {e}", dir.display()))
}

/// The staged disk is made beside the bundle's files, but a restored disk lives in `disks/`, so
/// the rename changes two folders.
fn sync_after_disk_rename(vm_dir: &Path, disk_path: &Path) -> Result<(), String> {
    if let Some(parent) = disk_path.parent().filter(|parent| *parent != vm_dir) {
        sync_dir(parent)?;
    }
    sync_dir(vm_dir)
}

fn record_bytes<T: Serialize>(value: &T) -> Result<Vec<u8>, String> {
    let mut body = serde_json::to_vec_pretty(value).map_err(|e| e.to_string())?;
    body.push(b'\n');
    Ok(body)
}

/// Write-ahead durable JSON publication: write temp -> `fsync` file -> `rename` -> `fsync` dir.
pub(crate) fn publish_json_atomic<T: Serialize>(
    dir: &Path,
    target_path: &Path,
    value: &T,
    fault_prefix: &str,
) -> Result<(), String> {
    std::fs::create_dir_all(dir).map_err(|e| e.to_string())?;
    let nonce = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_nanos())
        .unwrap_or(0);
    let fname = target_path
        .file_name()
        .and_then(|s| s.to_str())
        .unwrap_or("file");
    let tmp = dir.join(format!(".{fname}.{}.{nonce}.tmp", std::process::id()));
    let body = record_bytes(value)?;

    let mut created = false;
    let res = (|| -> Result<(), String> {
        check_fault(&format!("{fault_prefix}-write"))?;
        let mut opts = OpenOptions::new();
        opts.write(true).create_new(true);
        #[cfg(unix)]
        opts.mode(0o600);
        let mut file = opts.open(&tmp).map_err(|e| e.to_string())?;
        created = true;
        file.write_all(&body).map_err(|e| e.to_string())?;
        check_fault(&format!("{fault_prefix}-sync"))?;
        file.sync_all().map_err(|e| e.to_string())?;
        check_fault(&format!("{fault_prefix}-rename"))?;
        std::fs::rename(&tmp, target_path).map_err(|e| e.to_string())?;
        check_fault(&format!("{fault_prefix}-dir-sync"))?;
        sync_dir(dir)
    })();
    if res.is_err() && created {
        let _ = std::fs::remove_file(&tmp);
    }
    res
}

/// Held from before the disk is read until its replacement is in place. A program that has the disk
/// open for writing would otherwise be copied halfway through a change, and would then go on writing
/// to a deleted file. The storage lease does not cover such programs: see [`ImageLock`].
///
/// [`ImageLock`]: crate::software_update::ImageLock
fn hold_disk_for_swap(disk: &Path) -> Result<Option<crate::software_update::ImageLock>, String> {
    crate::software_update::ImageLock::acquire(disk)
}

fn clone_beside_synced(src: &Path, dst: &Path) -> Result<(), String> {
    check_fault("stage-create")?;
    #[cfg(target_os = "macos")]
    {
        use std::ffi::CString;
        use std::os::unix::ffi::OsStrExt;
        let c_src = CString::new(src.as_os_str().as_bytes())
            .map_err(|_| "invalid source disk path".to_string())?;
        let c_dst = CString::new(dst.as_os_str().as_bytes())
            .map_err(|_| "invalid staged disk path".to_string())?;
        let rc = unsafe { libc::clonefile(c_src.as_ptr(), c_dst.as_ptr(), 0) };
        if rc != 0 {
            // Fall back to byte copy only if clonefile unsupported on filesystem (ENOTSUP/EXDEV).
            let err = std::io::Error::last_os_error();
            if !matches!(err.raw_os_error(), Some(libc::ENOTSUP) | Some(libc::EXDEV)) {
                return Err(format!("clonefile staged disk failed: {err}"));
            }
            std::fs::copy(src, dst).map_err(|e| format!("copy staged disk failed: {e}"))?;
        }
    }
    #[cfg(not(target_os = "macos"))]
    {
        std::fs::copy(src, dst).map_err(|e| format!("copy staged disk failed: {e}"))?;
    }
    let f = OpenOptions::new()
        .read(true)
        .write(true)
        .open(dst)
        .map_err(|e| e.to_string())?;
    f.sync_all().map_err(|e| e.to_string())
}

pub fn load_journal(vm_dir: &Path) -> Result<Option<PackageJournal>, String> {
    let path = journal_path(vm_dir);
    match std::fs::read(&path) {
        Ok(bytes) if bytes.len() <= MAX_RECORD_BYTES => {
            let j: PackageJournal = serde_json::from_slice(&bytes)
                .map_err(|e| format!("SheepPkg v2 journal is unreadable: {e}"))?;
            if j.schema != SHEEPPKG_V2_JOURNAL_SCHEMA
                || !matches!(j.operation.as_str(), OP_INSTALL | OP_REMOVE)
                || !matches!(
                    j.phase.as_str(),
                    PHASE_PREPARED
                        | PHASE_COMMITTING
                        | PHASE_COMMITTED
                        | PHASE_ABORTED
                        | PHASE_UNRESOLVED
                )
            {
                return Err("SheepPkg v2 journal has unsupported schema, operation, or phase".into());
            }
            Ok(Some(j))
        }
        Ok(_) => Err("SheepPkg v2 journal exceeds size limit".into()),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(None),
        Err(e) => Err(format!("SheepPkg v2 journal could not be read: {e}")),
    }
}

pub fn load_installed_receipt(
    vm_dir: &Path,
    package_id: &str,
) -> Result<Option<PackageInstalledReceipt>, String> {
    let path = installed_receipt_path(vm_dir, package_id)?;
    match std::fs::read(&path) {
        Ok(bytes) if bytes.len() <= MAX_RECORD_BYTES => {
            let r: PackageInstalledReceipt = serde_json::from_slice(&bytes)
                .map_err(|e| format!("Installed package receipt is unreadable: {e}"))?;
            if r.schema != SHEEPPKG_V2_RECEIPT_SCHEMA || r.package_id != package_id {
                return Err("Installed package receipt has mismatched schema or package_id".into());
            }
            Ok(Some(r))
        }
        Ok(_) => Err("Installed package receipt exceeds size limit".into()),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(None),
        Err(e) => Err(format!("Installed package receipt could not be read: {e}")),
    }
}

pub(crate) fn publish_receipt(
    vm_dir: &Path,
    receipt: &PackageInstalledReceipt,
    fault_prefix: &str,
) -> Result<(), String> {
    let path = installed_receipt_path(vm_dir, &receipt.package_id)?;
    publish_json_atomic(&installed_receipts_dir(vm_dir), &path, receipt, fault_prefix)
}

pub(crate) fn delete_receipt(vm_dir: &Path, package_id: &str) -> Result<(), String> {
    match std::fs::remove_file(installed_receipt_path(vm_dir, package_id)?) {
        Ok(()) => sync_dir(&installed_receipts_dir(vm_dir)),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(()),
        Err(e) => Err(e.to_string()),
    }
}

/// Versions as the receipts record them. This does not look at the disk; use
/// [`installed_state`] to decide anything about what is installed.
pub fn list_installed_versions(vm_dir: &Path) -> Result<BTreeMap<String, String>, String> {
    let dir = installed_receipts_dir(vm_dir);
    let mut out = BTreeMap::new();
    let entries = match std::fs::read_dir(&dir) {
        Ok(e) => e,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(out),
        Err(e) => return Err(format!("cannot read installed receipts dir: {e}")),
    };
    for entry in entries {
        let entry = entry.map_err(|e| e.to_string())?;
        let path = entry.path();
        if path.extension().and_then(|s| s.to_str()) != Some("json") {
            continue;
        }
        let stem = path
            .file_stem()
            .and_then(|s| s.to_str())
            .ok_or_else(|| "invalid receipt filename".to_string())?;
        if let Some(r) = load_installed_receipt(vm_dir, stem)? {
            let version = installed_state::comparable_version(&r)?;
            out.insert(r.package_id, version);
        }
    }
    Ok(out)
}

fn verify_retained_original_distinct(
    disk_path: &Path,
    retained_original: Option<(&Path, &str)>,
) -> Result<Option<String>, String> {
    let Some((orig_path, expected_orig_sha)) = retained_original else {
        return Ok(None);
    };
    let canon_disk = disk_path
        .canonicalize()
        .map_err(|e| format!("cannot resolve clone disk: {e}"))?;
    let canon_orig = orig_path
        .canonicalize()
        .map_err(|e| format!("cannot resolve retained original disk: {e}"))?;
    if canon_disk == canon_orig {
        return Err("refusing operation directly on the retained original disk".into());
    }
    let actual_orig = sha256_file_stream(&canon_orig)?;
    if actual_orig != expected_orig_sha {
        return Err(format!(
            "retained original disk digest changed (expected {expected_orig_sha}, got {actual_orig})"
        ));
    }
    Ok(Some(expected_orig_sha.to_string()))
}

fn ensure_stopped_clean_clone(
    profile: &VmProfile,
    vm_dir: &Path,
    lease: &StorageLock,
) -> Result<(PathBuf, String), String> {
    lease.owns_bundle(vm_dir).map_err(|e| e.to_string())?;
    if !profile.is_installed_newworld() {
        return Err("SheepPkg v2 requires an installed NewWorld Mac".into());
    }
    if crate::snapshots::has_suspended_snapshot(&crate::snapshots::snapshots_root(vm_dir))? {
        return Err("This Mac is suspended. Resume and shut it down before package operations.".into());
    }
    let disk_path = vm::owned_newworld_disk(profile)?;
    let disk_name = disk_path
        .file_name()
        .and_then(|s| s.to_str())
        .ok_or_else(|| "managed disk has invalid filename".to_string())?
        .to_string();
    Ok((disk_path, disk_name))
}

pub(crate) fn payload_records<'a>(
    payloads: impl IntoIterator<Item = &'a VerifiedPayload>,
) -> Vec<InstalledPayloadRecord> {
    payloads
        .into_iter()
        .map(|p| InstalledPayloadRecord {
            install_path: p.descriptor.install_path.clone(),
            data_fork_sha256: p.descriptor.data_fork_sha256.clone(),
            data_fork_bytes: p.descriptor.data_fork_bytes,
            resource_fork_sha256: p.descriptor.resource_fork_sha256.clone(),
            resource_fork_bytes: p.descriptor.resource_fork_bytes,
            file_type: p.descriptor.finder_metadata.file_type.clone(),
            creator: p.descriptor.finder_metadata.creator.clone(),
            fd_flags: p.fd_flags,
        })
        .collect()
}

/// What a journal is about: the package or disc, and the files its receipts list.
struct JournalSubject<'a> {
    operation: &'a str,
    package_id: &'a str,
    version: &'a str,
    key_id: &'a str,
    image_sha256: &'a str,
    payloads: Vec<InstalledPayloadRecord>,
    batch_receipts: Vec<JournalPackageReceipt>,
}

/// The journal of a change that has not started. The caller fills in the two disk digests when
/// it knows them. Refuses a journal that recovery could not read back, before anything is
/// written. Every receipt it leads to is smaller, because the journal holds the same files.
fn new_journal(
    profile: &VmProfile,
    disk_name: &str,
    retained_original_sha256: Option<String>,
    subject: JournalSubject<'_>,
) -> Result<PackageJournal, String> {
    let nonce = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_nanos())
        .unwrap_or(0);
    let operation_id = format!("{}-{nonce}", std::process::id());
    let digest_to_come = "0".repeat(64);
    let mut journal = PackageJournal {
        schema: SHEEPPKG_V2_JOURNAL_SCHEMA,
        vm_id: profile.id.clone(),
        disk_name: disk_name.into(),
        operation: subject.operation.into(),
        // The longest phase and detail, so that the size is checked at its largest.
        phase: PHASE_UNRESOLVED.into(),
        package_id: subject.package_id.into(),
        version: subject.version.into(),
        key_id: subject.key_id.into(),
        image_sha256: subject.image_sha256.into(),
        before_disk_sha256: digest_to_come.clone(),
        after_disk_sha256: digest_to_come,
        staged_disk_name: format!(".{disk_name}.pkg-stage.{operation_id}"),
        operation_id,
        retained_original_sha256,
        payloads: subject.payloads,
        batch_receipts: subject.batch_receipts,
        detail: Some(UNKNOWN_DISK_STATE.into()),
        updated_at: vm::now_timestamp(),
    };
    let size = record_bytes(&journal)?.len();
    if size > MAX_RECORD_BYTES {
        return Err(format!(
            "These are too many files for SheepStation to install or remove in one step, so \
             nothing was changed. If you can, choose fewer apps. (Details: the journal would be \
             {size} bytes, and the limit is {MAX_RECORD_BYTES}.)"
        ));
    }
    journal.phase = PHASE_PREPARED.into();
    journal.detail = None;
    Ok(journal)
}

fn payload_records_from_verified(verified: &VerifiedPackageMedia) -> Vec<InstalledPayloadRecord> {
    payload_records(&verified.payloads)
}

fn validate_staged_install_offline(
    staged_disk: &Path,
    payloads: &[InstalledPayloadRecord],
) -> Result<(), String> {
    for p in payloads {
        let inspected = sheeppkg_v2::inspect_offline_payload_file(staged_disk, &p.install_path)?;
        if inspected.data_fork.len() as u64 != p.data_fork_bytes
            || sheeppkg_v2::sha256_hex(&inspected.data_fork) != p.data_fork_sha256
        {
            return Err(format!(
                "staged data fork verification failed for {:?}",
                p.install_path
            ));
        }
        if inspected.resource_fork.len() as u64 != p.resource_fork_bytes
            || sheeppkg_v2::sha256_hex(&inspected.resource_fork) != p.resource_fork_sha256
        {
            return Err(format!(
                "staged resource fork verification failed for {:?}",
                p.install_path
            ));
        }
        let exp_type = sheeppkg_v2::FinderMetadata::parse_fourcc(&p.file_type, "type")?;
        let exp_creator = sheeppkg_v2::FinderMetadata::parse_fourcc(&p.creator, "creator")?;
        if inspected.file_type != exp_type
            || inspected.creator != exp_creator
            || inspected.fd_flags != p.fd_flags
        {
            return Err(format!(
                "staged Finder metadata verification failed for {:?}",
                p.install_path
            ));
        }
    }
    Ok(())
}

fn validate_staged_removal_offline(
    staged_disk: &Path,
    payloads: &[InstalledPayloadRecord],
) -> Result<(), String> {
    for p in payloads {
        if sheeppkg_v2::inspect_offline_payload_file(staged_disk, &p.install_path).is_ok() {
            return Err(format!(
                "staged removal verification found {:?} still present",
                p.install_path
            ));
        }
    }
    Ok(())
}

/// Install a verified SheepPkg v2 package onto a stopped private clone using a write-ahead
/// journal and staged atomic rename boundaries.
pub fn install_verified_package(
    profile: &VmProfile,
    vm_dir: &Path,
    lease: &StorageLock,
    verified: &VerifiedPackageMedia,
    retained_original: Option<(&Path, &str)>,
) -> Result<PackageInstalledReceipt, String> {
    if verified.manifest.package_id == SHEEPSTATION_OS_PACKAGE_ID {
        return Err(format!(
            "package '{}' is reserved for signed forward-only Upgrade Discs",
            SHEEPSTATION_OS_PACKAGE_ID
        ));
    }
    recover_in_bundle(profile, vm_dir, lease)?;
    installed_state::reconcile_installed_packages(profile, vm_dir, lease)?;
    let (disk_path, disk_name) = ensure_stopped_clean_clone(profile, vm_dir, lease)?;
    let retained_sha = verify_retained_original_distinct(&disk_path, retained_original)?;

    if let Some(existing) = load_installed_receipt(vm_dir, &verified.manifest.package_id)? {
        return Err(format!(
            "package '{}' version {} is already installed (refusing collision)",
            existing.package_id, existing.version
        ));
    }

    let payload_records = payload_records_from_verified(verified);
    let mut journal = new_journal(
        profile,
        &disk_name,
        retained_sha,
        JournalSubject {
            operation: OP_INSTALL,
            package_id: &verified.manifest.package_id,
            version: &verified.manifest.version,
            key_id: &verified.key_id,
            image_sha256: &verified.image_sha256,
            payloads: payload_records.clone(),
            batch_receipts: Vec::new(),
        },
    )?;
    let _image = hold_disk_for_swap(&disk_path)?;
    journal.before_disk_sha256 = sha256_file_stream(&disk_path)?;
    let op_id = journal.operation_id.clone();
    let staged_path = vm_dir.join(&journal.staged_disk_name);

    let result = (|| -> Result<PackageInstalledReceipt, String> {
        clone_beside_synced(&disk_path, &staged_path)?;
        check_fault("stage-mutate")?;
        for p in &verified.payloads {
            hfsplus_pkg_fs::install_file(
                &staged_path,
                &HfsPlusFileSpec {
                    install_path: &p.descriptor.install_path,
                    data_fork: &p.data_fork,
                    resource_fork: &p.resource_fork,
                    file_type: p.file_type,
                    file_creator: p.creator,
                    fd_flags: p.fd_flags,
                },
            )?;
        }
        validate_staged_install_offline(&staged_path, &payload_records)?;
        check_fault("stage-sync")?;
        File::open(&staged_path)
            .and_then(|f| f.sync_all())
            .map_err(|e| e.to_string())?;
        journal.after_disk_sha256 = sha256_file_stream(&staged_path)?;
        publish_json_atomic(vm_dir, &journal_path(vm_dir), &journal, "journal-prepared")?;

        journal.phase = PHASE_COMMITTING.into();
        journal.updated_at = vm::now_timestamp();
        publish_json_atomic(vm_dir, &journal_path(vm_dir), &journal, "journal-committing")?;

        check_fault("commit-rename")?;
        std::fs::rename(&staged_path, &disk_path).map_err(|e| e.to_string())?;
        check_fault("commit-dir-sync")?;
        sync_after_disk_rename(vm_dir, &disk_path)?;

        let receipt = PackageInstalledReceipt {
            schema: SHEEPPKG_V2_RECEIPT_SCHEMA,
            vm_id: profile.id.clone(),
            disk_name,
            package_id: verified.manifest.package_id.clone(),
            version: verified.manifest.version.clone(),
            key_id: verified.key_id.clone(),
            image_sha256: verified.image_sha256.clone(),
            installed_at: vm::now_timestamp(),
            payloads: payload_records,
        };
        let rdir = installed_receipts_dir(vm_dir);
        let rpath = installed_receipt_path(vm_dir, &verified.manifest.package_id)?;
        publish_json_atomic(&rdir, &rpath, &receipt, "receipt")?;

        journal.phase = PHASE_COMMITTED.into();
        journal.updated_at = vm::now_timestamp();
        publish_json_atomic(vm_dir, &journal_path(vm_dir), &journal, "journal-final")?;
        Ok(receipt)
    })();

    if result.is_err() {
        // Only remove staged_path if we haven't entered PHASE_PREPARED/PHASE_COMMITTING yet.
        let keep_stage = load_journal(vm_dir)
            .ok()
            .flatten()
            .is_some_and(|j| {
                j.operation_id == op_id
                    && matches!(j.phase.as_str(), PHASE_PREPARED | PHASE_COMMITTING)
            });
        if !keep_stage {
            let _ = std::fs::remove_file(&staged_path);
        }
    }
    result
}

/// What an Upgrade Disc install did.
#[derive(Debug)]
pub struct UpgradeOutcome {
    /// The OS and every app that was installed or replaced. Apps that stayed are not here.
    pub receipts: Vec<PackageInstalledReceipt>,
    /// What was left as it was and why, one sentence each, for the user.
    pub notes: Vec<String>,
}

impl UpgradeOutcome {
    /// Whether the Mac shows the new release's picture at startup, or keeps the one it had.
    pub fn has_startup_picture(&self) -> bool {
        self.receipts.iter().flat_map(|r| &r.payloads).any(|p| {
            crate::mac_roman::hfsplus_fold_name(&p.install_path) == installed_state::STARTUP_PICTURE
        })
    }
}

/// An upgrade that passed every check that needs no changed disk.
struct PreparedUpgrade<'a> {
    disk_path: PathBuf,
    disk_name: String,
    installed: BTreeMap<String, PackageInstalledReceipt>,
    plan: upgrade_plan::UpgradePlan<'a>,
    batch_receipts: Vec<JournalPackageReceipt>,
    journal: PackageJournal,
}

/// Decide what an Upgrade Disc install will do, or refuse. Settles an interrupted earlier install
/// and corrects the receipts; otherwise it only reads.
fn prepare_upgrade<'a>(
    profile: &VmProfile,
    vm_dir: &Path,
    lease: &StorageLock,
    verified: &'a VerifiedUpgradeDisc,
    selected_package_ids: Option<&[&str]>,
    retained_original: Option<(&Path, &str)>,
) -> Result<PreparedUpgrade<'a>, String> {
    recover_in_bundle(profile, vm_dir, lease)?;
    let installed = installed_state::reconcile_installed_packages(profile, vm_dir, lease)?;
    let (disk_path, disk_name) = ensure_stopped_clean_clone(profile, vm_dir, lease)?;
    let retained_sha = verify_retained_original_distinct(&disk_path, retained_original)?;

    // Re-check current OS version and strict forward-only ordering right before staging.
    sheeppkg_v2::require_upgrade_baseline(profile)?;
    let current_os = sheeppkg_v2::os_version_of(&installed)?;
    sheeppkg_v2::validate_upgrade_disc_for(current_os, &verified.catalog)?;

    if let Some(ids) = selected_package_ids {
        let mut seen = std::collections::HashSet::new();
        for &req_id in ids {
            if !seen.insert(req_id) {
                return Err(format!("duplicate package selection {req_id:?}"));
            }
            if !verified
                .packages
                .iter()
                .any(|pkg| pkg.entry.package_id == req_id)
            {
                return Err(format!(
                    "selected package {req_id:?} is not present in Upgrade Disc catalog"
                ));
            }
        }
    }
    let mut selected_pkgs = Vec::new();
    for pkg in &verified.packages {
        let include = match selected_package_ids {
            Some(ids) => {
                pkg.entry.kind == UPGRADE_KIND_OS || ids.contains(&pkg.entry.package_id.as_str())
            }
            None => true,
        };
        if include {
            selected_pkgs.push(pkg);
        }
    }
    if selected_pkgs.is_empty() {
        return Err("Upgrade Disc selection contains no packages to install".into());
    }

    // The selection itself must be complete. What the plan then leaves out is checked there.
    let mut available_versions = installed_state::versions_of(&installed)?;
    for pkg in &selected_pkgs {
        let entry = &pkg.entry;
        let newer = match available_versions.get(&entry.package_id) {
            Some(have) => crate::app_updater::compare_semver(have, &entry.version)?.is_lt(),
            None => true,
        };
        if newer {
            available_versions.insert(entry.package_id.clone(), entry.version.clone());
        }
    }
    for pkg in &selected_pkgs {
        for dep in &pkg.entry.dependencies {
            let Some(have) = available_versions.get(&dep.package_id) else {
                return Err(format!(
                    "missing required dependency '{}' (>= {}) for '{}'",
                    dep.package_id, dep.min_version, pkg.entry.package_id
                ));
            };
            if crate::app_updater::compare_semver(have, &dep.min_version)?
                == std::cmp::Ordering::Less
            {
                return Err(format!(
                    "dependency '{}' version {} is below required {} for '{}'",
                    dep.package_id, have, dep.min_version, pkg.entry.package_id
                ));
            }
        }
    }

    let plan = upgrade_plan::plan_upgrade(&disk_path, &installed, &selected_pkgs)?;
    let batch_receipts: Vec<_> = plan
        .packages
        .iter()
        .map(|pkg| JournalPackageReceipt {
            package_id: pkg.entry.package_id.clone(),
            version: if pkg.entry.package_id == SHEEPSTATION_OS_PACKAGE_ID {
                verified.target_os_version.receipt_version()
            } else {
                pkg.entry.version.clone()
            },
            payloads: pkg.records.clone(),
        })
        .collect();
    let journal = new_journal(
        profile,
        &disk_name,
        retained_sha,
        JournalSubject {
            operation: OP_INSTALL,
            package_id: &verified.catalog.disc_id,
            version: &verified.catalog.disc_version,
            key_id: &verified.key_id,
            image_sha256: &verified.image_sha256,
            payloads: batch_receipts.iter().flat_map(|r| r.payloads.clone()).collect(),
            batch_receipts: batch_receipts.clone(),
        },
    )?;
    Ok(PreparedUpgrade { disk_path, disk_name, installed, plan, batch_receipts, journal })
}

/// What an Upgrade Disc install would leave as it is and why, one sentence each, or why it would
/// refuse. The disk is not changed.
pub fn preview_verified_upgrade_disc(
    profile: &VmProfile,
    vm_dir: &Path,
    lease: &StorageLock,
    verified: &VerifiedUpgradeDisc,
    selected_package_ids: Option<&[&str]>,
) -> Result<Vec<String>, String> {
    prepare_upgrade(profile, vm_dir, lease, verified, selected_package_ids, None)
        .map(|prepared| prepared.plan.notes)
}

/// Install a verified unified Upgrade Disc onto a stopped private clone using a write-ahead
/// journal and staged atomic rename boundaries. Enforces forward-only OS upgrades and records
/// host-owned receipts for the upgraded OS version and every installed package. Newer versions of
/// installed apps replace them; `upgrade_plan` has the rules for files that someone changed.
pub fn install_verified_upgrade_disc(
    profile: &VmProfile,
    vm_dir: &Path,
    lease: &StorageLock,
    verified: &VerifiedUpgradeDisc,
    selected_package_ids: Option<&[&str]>,
    retained_original: Option<(&Path, &str)>,
) -> Result<UpgradeOutcome, String> {
    let PreparedUpgrade { disk_path, disk_name, installed, plan, batch_receipts, mut journal } =
        prepare_upgrade(profile, vm_dir, lease, verified, selected_package_ids, retained_original)?;
    let first_os_upgrade = !installed.contains_key(SHEEPSTATION_OS_PACKAGE_ID);
    let _image = hold_disk_for_swap(&disk_path)?;
    journal.before_disk_sha256 = sha256_file_stream(&disk_path)?;
    let op_id = journal.operation_id.clone();
    let staged_path = vm_dir.join(&journal.staged_disk_name);

    let result = (|| -> Result<UpgradeOutcome, String> {
        clone_beside_synced(&disk_path, &staged_path)?;
        check_fault("stage-mutate")?;

        for p in &plan.remove {
            hfsplus_pkg_fs::remove_file(
                &staged_path,
                &HfsPlusExpectedRemoval {
                    install_path: p.install_path.clone(),
                    expected_data_sha256: p.data_fork_sha256.clone(),
                    expected_resource_sha256: p.resource_fork_sha256.clone(),
                    expected_file_type: FinderMetadata::parse_fourcc(&p.file_type, "type")?,
                    expected_file_creator: FinderMetadata::parse_fourcc(&p.creator, "creator")?,
                    expected_fd_flags: p.fd_flags,
                },
            )?;
        }

        for pkg in &plan.packages {
            for p in &pkg.write {
                if !hfsplus_pkg_fs::is_allowlisted_system_folder_payload_path(
                    &p.descriptor.install_path,
                ) {
                    if let Some(slash) = p.descriptor.install_path.rfind('/') {
                        if slash > 0 {
                            hfsplus_pkg_fs::ensure_folder(
                                &staged_path,
                                &p.descriptor.install_path[..slash],
                            )?;
                        }
                    }
                }
                hfsplus_pkg_fs::install_file(
                    &staged_path,
                    &HfsPlusFileSpec {
                        install_path: &p.descriptor.install_path,
                        data_fork: &p.data_fork,
                        resource_fork: &p.resource_fork,
                        file_type: p.file_type,
                        file_creator: p.creator,
                        fd_flags: p.fd_flags,
                    },
                )?;
            }
        }
        for pkg in &plan.packages {
            let written = payload_records(pkg.write.iter().copied());
            validate_staged_install_offline(&staged_path, &written)?;
        }
        // Later upgrades leave the desktop alone: by then it is what the user settled on.
        let wallpaper = batch_receipts.iter().flat_map(|r| &r.payloads).find(|p| {
            crate::mac_roman::hfsplus_fold_name(&p.install_path)
                == "/system folder/appearance/desktop pictures/sheepstation 9.3"
        });
        if let (true, Some(wallpaper)) = (first_os_upgrade, wallpaper) {
            hfsplus_pkg_fs::apply_default_desktop_wallpaper_if_untouched(
                &staged_path,
                &wallpaper.install_path,
            )?;
        }
        check_fault("stage-sync")?;
        File::open(&staged_path)
            .and_then(|f| f.sync_all())
            .map_err(|e| e.to_string())?;
        journal.after_disk_sha256 = sha256_file_stream(&staged_path)?;
        // Restoring a backup from before this upgrade needs the receipts it replaces.
        for entry in &batch_receipts {
            if let Some(old) = installed.get(&entry.package_id) {
                installed_state::keep_retired_copy(vm_dir, old)?;
            }
        }
        publish_json_atomic(vm_dir, &journal_path(vm_dir), &journal, "journal-prepared")?;

        journal.phase = PHASE_COMMITTING.into();
        journal.updated_at = vm::now_timestamp();
        publish_json_atomic(vm_dir, &journal_path(vm_dir), &journal, "journal-committing")?;

        check_fault("commit-rename")?;
        std::fs::rename(&staged_path, &disk_path).map_err(|e| e.to_string())?;
        check_fault("commit-dir-sync")?;
        sync_after_disk_rename(vm_dir, &disk_path)?;

        let rdir = installed_receipts_dir(vm_dir);
        let mut published = Vec::with_capacity(batch_receipts.len());
        for entry in &batch_receipts {
            let receipt = PackageInstalledReceipt {
                schema: SHEEPPKG_V2_RECEIPT_SCHEMA,
                vm_id: profile.id.clone(),
                disk_name: disk_name.clone(),
                package_id: entry.package_id.clone(),
                version: entry.version.clone(),
                key_id: verified.key_id.clone(),
                image_sha256: verified.image_sha256.clone(),
                installed_at: vm::now_timestamp(),
                payloads: entry.payloads.clone(),
            };
            let rpath = installed_receipt_path(vm_dir, &entry.package_id)?;
            publish_json_atomic(&rdir, &rpath, &receipt, "receipt")?;
            published.push(receipt);
        }

        journal.phase = PHASE_COMMITTED.into();
        journal.updated_at = vm::now_timestamp();
        publish_json_atomic(vm_dir, &journal_path(vm_dir), &journal, "journal-final")?;
        Ok(UpgradeOutcome { receipts: published, notes: plan.notes.clone() })
    })();

    if result.is_err() {
        let keep_stage = load_journal(vm_dir)
            .ok()
            .flatten()
            .is_some_and(|j| {
                j.operation_id == op_id
                    && matches!(j.phase.as_str(), PHASE_PREPARED | PHASE_COMMITTING)
            });
        if !keep_stage {
            let _ = std::fs::remove_file(&staged_path);
        }
    }
    result
}

/// Remove a previously installed SheepPkg v2 package on a stopped private clone using the
/// host-owned receipt (never trusting guest receipts) while preserving user files and
/// refusing to remove modified destinations.
pub fn remove_installed_package(
    profile: &VmProfile,
    vm_dir: &Path,
    lease: &StorageLock,
    package_id: &str,
    retained_original: Option<(&Path, &str)>,
) -> Result<(), String> {
    if package_id == SHEEPSTATION_OS_PACKAGE_ID {
        return Err(
            sheeppkg_v2::OS_PACKAGE_STAYS.into(),
        );
    }
    recover_in_bundle(profile, vm_dir, lease)?;
    installed_state::reconcile_installed_packages(profile, vm_dir, lease)?;
    let (disk_path, disk_name) = ensure_stopped_clean_clone(profile, vm_dir, lease)?;
    let retained_sha = verify_retained_original_distinct(&disk_path, retained_original)?;

    let receipt = load_installed_receipt(vm_dir, package_id)?.ok_or_else(|| {
        format!(
            "SheepStation has no host-verified install receipt for {package_id:?} that matches \
             this Mac's disk, so it removed nothing. If you changed or moved the app, put its \
             files in the Trash in the Finder instead."
        )
    })?;
    if receipt.vm_id != profile.id || receipt.disk_name != disk_name {
        return Err(format!(
            "ambiguous ownership in package receipt for {package_id:?} (receipt vm={} disk={})",
            receipt.vm_id, receipt.disk_name
        ));
    }

    let mut journal = new_journal(
        profile,
        &disk_name,
        retained_sha,
        JournalSubject {
            operation: OP_REMOVE,
            package_id: &receipt.package_id,
            version: &receipt.version,
            key_id: &receipt.key_id,
            image_sha256: &receipt.image_sha256,
            payloads: receipt.payloads.clone(),
            batch_receipts: Vec::new(),
        },
    )?;
    let _image = hold_disk_for_swap(&disk_path)?;
    journal.before_disk_sha256 = sha256_file_stream(&disk_path)?;
    let op_id = journal.operation_id.clone();
    let staged_path = vm_dir.join(&journal.staged_disk_name);

    let result = (|| -> Result<(), String> {
        clone_beside_synced(&disk_path, &staged_path)?;
        check_fault("stage-mutate")?;
        for p in &receipt.payloads {
            let exp_type = sheeppkg_v2::FinderMetadata::parse_fourcc(&p.file_type, "type")?;
            let exp_creator = sheeppkg_v2::FinderMetadata::parse_fourcc(&p.creator, "creator")?;
            hfsplus_pkg_fs::remove_file(
                &staged_path,
                &HfsPlusExpectedRemoval {
                    install_path: p.install_path.clone(),
                    expected_data_sha256: p.data_fork_sha256.clone(),
                    expected_resource_sha256: p.resource_fork_sha256.clone(),
                    expected_file_type: exp_type,
                    expected_file_creator: exp_creator,
                    expected_fd_flags: p.fd_flags,
                },
            )?;
        }
        validate_staged_removal_offline(&staged_path, &receipt.payloads)?;
        check_fault("stage-sync")?;
        File::open(&staged_path)
            .and_then(|f| f.sync_all())
            .map_err(|e| e.to_string())?;
        journal.after_disk_sha256 = sha256_file_stream(&staged_path)?;
        installed_state::keep_retired_copy(vm_dir, &receipt)?;
        publish_json_atomic(vm_dir, &journal_path(vm_dir), &journal, "journal-prepared")?;

        journal.phase = PHASE_COMMITTING.into();
        journal.updated_at = vm::now_timestamp();
        publish_json_atomic(vm_dir, &journal_path(vm_dir), &journal, "journal-committing")?;

        check_fault("commit-rename")?;
        std::fs::rename(&staged_path, &disk_path).map_err(|e| e.to_string())?;
        check_fault("commit-dir-sync")?;
        sync_after_disk_rename(vm_dir, &disk_path)?;

        check_fault("receipt-retire")?;
        delete_receipt(vm_dir, package_id)?;

        journal.phase = PHASE_COMMITTED.into();
        journal.updated_at = vm::now_timestamp();
        publish_json_atomic(vm_dir, &journal_path(vm_dir), &journal, "journal-final")?;
        Ok(())
    })();

    if result.is_err() {
        let keep_stage = load_journal(vm_dir)
            .ok()
            .flatten()
            .is_some_and(|j| {
                j.operation_id == op_id
                    && matches!(j.phase.as_str(), PHASE_PREPARED | PHASE_COMMITTING)
            });
        if !keep_stage {
            let _ = std::fs::remove_file(&staged_path);
        }
    }
    result
}

/// The receipts an install journal leads to.
fn receipts_of_journal(journal: &PackageJournal) -> Vec<PackageInstalledReceipt> {
    let entries = if journal.batch_receipts.is_empty() {
        vec![JournalPackageReceipt {
            package_id: journal.package_id.clone(),
            version: journal.version.clone(),
            payloads: journal.payloads.clone(),
        }]
    } else {
        journal.batch_receipts.clone()
    };
    entries
        .into_iter()
        .map(|entry| PackageInstalledReceipt {
            schema: SHEEPPKG_V2_RECEIPT_SCHEMA,
            vm_id: journal.vm_id.clone(),
            disk_name: journal.disk_name.clone(),
            package_id: entry.package_id,
            version: entry.version,
            key_id: journal.key_id.clone(),
            image_sha256: journal.image_sha256.clone(),
            installed_at: vm::now_timestamp(),
            payloads: entry.payloads,
        })
        .collect()
}

fn finalize_receipt_for_committed_journal(
    vm_dir: &Path,
    journal: &PackageJournal,
) -> Result<(), String> {
    for receipt in receipts_of_journal(journal) {
        if journal.operation == OP_INSTALL {
            publish_receipt(vm_dir, &receipt, "recover-receipt")?;
        } else {
            delete_receipt(vm_dir, &receipt.package_id)?;
        }
    }
    Ok(())
}

/// Give a copied Mac its own package receipts. The copy holds the same disk bytes, so the same
/// packages are installed on it; only the owner's id differs. The journal is the source Mac's
/// history and is dropped, so callers must settle the source with `recover_in_bundle` before
/// copying: an unfinished journal dropped here would lose the only record of a half-done install.
pub(crate) fn rebind_copied_bundle(
    copy_dir: &Path,
    source_id: &str,
    copy_id: &str,
) -> Result<(), String> {
    match std::fs::remove_file(journal_path(copy_dir)) {
        Ok(()) => {}
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => {}
        Err(e) => return Err(format!("Could not drop the copied package journal: {e}")),
    }
    for package_id in list_installed_versions(copy_dir)?.into_keys() {
        let Some(mut receipt) = load_installed_receipt(copy_dir, &package_id)? else {
            continue;
        };
        if receipt.vm_id != source_id {
            continue;
        }
        receipt.vm_id = copy_id.to_string();
        let path = installed_receipt_path(copy_dir, &package_id)?;
        publish_json_atomic(&installed_receipts_dir(copy_dir), &path, &receipt, "copy-receipt")?;
    }
    Ok(())
}

/// This Mac's system disk, for a change by anything other than a package install or removal.
/// An interrupted one is finished or undone first. Its journal knows the disk only by digest, so
/// after another change it could do neither, and the Mac would not start again.
pub(crate) fn settled_system_disk(
    profile: &VmProfile,
    vm_dir: &Path,
    lease: &StorageLock,
) -> Result<PathBuf, String> {
    recover_in_bundle(profile, vm_dir, lease)?;
    vm::owned_newworld_disk(profile)
}

/// Idempotent crash recovery for SheepPkg v2 install and removal transitions.
/// Must run under `StorageLock` before any guest start or further package mutation.
pub fn recover_in_bundle(
    profile: &VmProfile,
    vm_dir: &Path,
    lease: &StorageLock,
) -> Result<(), String> {
    lease.owns_bundle(vm_dir).map_err(|e| e.to_string())?;
    recover_owned(profile, vm_dir)
}

const UNKNOWN_DISK_STATE: &str = "An OS upgrade or app change on this Mac was interrupted, and \
    its disk is not one SheepStation recognises, so it cannot tell whether the disk is complete. \
    Nothing was changed. Restore a disk backup to use this Mac again. If you have none, make a \
    backup now and restore that one. This keeps the disk as it is, complete or not.";

fn settle_journal(
    vm_dir: &Path,
    journal: &mut PackageJournal,
    phase: &str,
    detail: &str,
    fault_prefix: &str,
) -> Result<(), String> {
    journal.phase = phase.into();
    journal.detail = Some(detail.into());
    journal.updated_at = vm::now_timestamp();
    publish_json_atomic(vm_dir, &journal_path(vm_dir), journal, fault_prefix)
}

/// [`recover_in_bundle`] for a caller that already holds the bundle's storage lock.
///
/// Every outcome below follows from the disk's digest. The disk is written only to finish a
/// commit whose staged result is still exactly what the journal recorded.
pub(crate) fn recover_owned(profile: &VmProfile, vm_dir: &Path) -> Result<(), String> {
    let Some(mut journal) = load_journal(vm_dir)? else {
        return Ok(());
    };
    let disk_path = vm::owned_newworld_disk(profile)?;
    let disk_name = disk_path
        .file_name()
        .and_then(|s| s.to_str())
        .ok_or_else(|| "managed disk has invalid filename".to_string())?;
    let same_disk = journal.disk_name == disk_name;
    let staged_path = vm_dir.join(&journal.staged_disk_name);
    if matches!(journal.phase.as_str(), PHASE_COMMITTED | PHASE_ABORTED) {
        // A settled journal has nothing left to do. `committed` is written only after every
        // receipt was published or retired, and `aborted` only after the disk was left as it
        // was. A disk backup restore renames the disk, and older copies still carry the source
        // Mac's journal; neither may block a start. Whether the receipts still describe the disk
        // is checked by `installed_state`.
        if journal.vm_id == profile.id && same_disk && staged_path.exists() {
            let _ = std::fs::remove_file(&staged_path);
            sync_dir(vm_dir)?;
        }
        return Ok(());
    }
    if journal.vm_id != profile.id {
        return Err(format!(
            "SheepPkg v2 journal ownership mismatch (journal vm={} disk={}, expected vm={} disk={})",
            journal.vm_id, journal.disk_name, profile.id, disk_name
        ));
    }

    let current_sha = sha256_file_stream(&disk_path)?;
    let is_before = current_sha == journal.before_disk_sha256;
    let is_after = current_sha == journal.after_disk_sha256;
    let is_restored_backup = !is_before
        && !is_after
        && vm::restored_from_sha256(&profile.id, &disk_path).as_deref() == Some(&current_sha);

    if is_restored_backup || (!same_disk && (is_before || is_after)) {
        // Builds before this one could restore a disk backup over an unfinished install. The
        // disk is byte for byte that backup, or one of the journal's two complete states, so
        // the journal's own disk is gone and there is nothing to finish or undo.
        return drop_unfinished_journal(vm_dir);
    }
    if !same_disk {
        return Err(UNKNOWN_DISK_STATE.into());
    }

    let remove_staged = || -> Result<(), String> {
        if staged_path.exists() {
            std::fs::remove_file(&staged_path).map_err(|e| e.to_string())?;
            sync_dir(vm_dir)?;
        }
        Ok(())
    };
    // `unresolved` was saved by a check that saw some other disk. A snapshot restore that failed
    // to start did that and then put this disk back, so judge the disk that is here now.
    let committing = journal.phase == PHASE_COMMITTING;
    if is_before {
        if committing
            && staged_path.exists()
            && sha256_file_stream(&staged_path).ok().as_deref()
                == Some(journal.after_disk_sha256.as_str())
        {
            let _image = hold_disk_for_swap(&disk_path)?;
            check_fault("recover-before-rename")?;
            std::fs::rename(&staged_path, &disk_path).map_err(|e| e.to_string())?;
            check_fault("recover-after-rename")?;
            sync_after_disk_rename(vm_dir, &disk_path)?;
            finalize_receipt_for_committed_journal(vm_dir, &journal)?;
            return settle_journal(
                vm_dir,
                &mut journal,
                PHASE_COMMITTED,
                "Completed interrupted commit rename to complete new state.",
                "recover-commit",
            );
        }
        remove_staged()?;
        return settle_journal(
            vm_dir,
            &mut journal,
            PHASE_ABORTED,
            "Rolled back an interrupted change to the complete old state.",
            "recover-abort",
        );
    }
    if is_after {
        File::open(&disk_path).and_then(|f| f.sync_all()).map_err(|e| e.to_string())?;
        sync_after_disk_rename(vm_dir, &disk_path)?;
        remove_staged()?;
        finalize_receipt_for_committed_journal(vm_dir, &journal)?;
        return settle_journal(
            vm_dir,
            &mut journal,
            PHASE_COMMITTED,
            "Recovered post-rename commit to complete new state.",
            "recover-commit",
        );
    }
    if journal.phase != PHASE_UNRESOLVED {
        settle_journal(
            vm_dir,
            &mut journal,
            PHASE_UNRESOLVED,
            UNKNOWN_DISK_STATE,
            "recover-unresolved",
        )?;
    }
    Err(UNKNOWN_DISK_STATE.into())
}

/// Drop an unfinished journal, with its staged disk, once this Mac has a different complete disk.
/// What the journal was installing is kept as a retired receipt: a backup taken after the disk
/// changed holds those files, and only this journal says which install they came from.
pub(crate) fn drop_unfinished_journal(vm_dir: &Path) -> Result<(), String> {
    if let Ok(Some(journal)) = load_journal(vm_dir) {
        if journal.operation == OP_INSTALL {
            for receipt in receipts_of_journal(&journal) {
                installed_state::keep_retired_copy(vm_dir, &receipt)?;
            }
        }
        let staged = &journal.staged_disk_name;
        if staged.starts_with('.') && staged.contains(".pkg-stage.") && !staged.contains('/') {
            let _ = std::fs::remove_file(vm_dir.join(staged));
        }
    }
    match std::fs::remove_file(journal_path(vm_dir)) {
        Ok(()) => sync_dir(vm_dir),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(()),
        Err(e) => Err(format!("Could not drop the replaced disk's package journal: {e}")),
    }
}

/// Call after another complete disk took the place of this Mac's disk, with the result of the
/// [`recover_owned`] that ran before. A journal that could not be settled described the replaced
/// disk, so it is dropped, and the receipts are then checked against the new one.
pub(crate) fn follow_replaced_disk(
    profile: &VmProfile,
    vm_dir: &Path,
    settled: &Result<(), String>,
) -> Result<(), String> {
    if settled.is_err() {
        drop_unfinished_journal(vm_dir)?;
    }
    installed_state::reconcile(profile, vm_dir).map(|_| ())
}

/// Supervisor pre-launch hook: recover any interrupted SheepPkg v2 transaction under the
/// bundle's storage lease before guest launch, then make the receipts match the disk that is
/// about to start. A disk whose files cannot be checked still starts: the receipts stay as they
/// were, and every package change checks the disk again and refuses.
pub fn recover_before_start(id: &str, lease: &StorageLock) -> Result<(), String> {
    let vm_dir = vm::vm_dir_for(id);
    if !journal_path(&vm_dir).exists()
        && !installed_receipts_dir(&vm_dir).exists()
        && !installed_state::retired_receipts_dir(&vm_dir).exists()
    {
        return Ok(());
    }
    let profile = vm::get_profile(id)?;
    recover_in_bundle(&profile, &vm_dir, lease)?;
    if let Err(detail) = installed_state::reconcile_installed_packages(&profile, &vm_dir, lease) {
        eprintln!("[siliconsheep] package receipts not checked before start: {detail}");
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[cfg(target_os = "macos")]
    use crate::package_admission::HostCapabilityGrants;
    #[cfg(target_os = "macos")]
    use crate::sheeppkg_v2::{
        test_support as pkg_test, FinderMetadata, PackageAdmissionContext, PackageMediaDescriptor,
        PackagePayloadDescriptor, PackageTrustStore, SheepPkgV2Manifest, SHEEPPKG_V2_SCHEMA,
        SHEEPPKG_V2_SIGNING_CONTEXT,
    };

    fn make_profile(id: &str, disk: &Path) -> VmProfile {
        serde_json::from_value(serde_json::json!({
            "id": id,
            "name": "Pkg VM",
            "rom_path": "",
            "ram_mb": 256,
            "disk_paths": [disk.to_string_lossy()],
            "cd_path": "",
            "screen": "win/800/600",
            "machine_target": "newworld",
            "storage_topology": "native-separate-v1",
            "system_disk": disk.to_string_lossy(),
            "newworld_boot_role": "installed",
            "os_target": "macos922",
            "machine_capability": "enhanced",
        }))
        .unwrap()
    }

    #[cfg(target_os = "macos")]
    fn build_verified_sheepcount(
        work_dir: &Path,
        profile: &VmProfile,
    ) -> VerifiedPackageMedia {
        std::fs::create_dir_all(work_dir).unwrap();
        let kp = pkg_test::EphemeralTestKeypair::generate("test-pkg-key").unwrap();
        let mut store = PackageTrustStore::new();
        store.insert(kp.trusted_key(None)).unwrap();
        let data_fork = b"SheepCount binary data fork payload".to_vec();
        let rsrc_fork = b"SheepCount resource fork payload".to_vec();
        let pkg_img = work_dir.join("SheepCount-pkg.dsk");
        pkg_test::build_test_package_image(
            &pkg_img,
            "/SheepCount",
            &data_fork,
            &rsrc_fork,
            *b"APPL",
            *b"Sct1",
            0x0100,
        )
        .unwrap();
        let img_bytes = std::fs::read(&pkg_img).unwrap();
        let manifest = SheepPkgV2Manifest {
            schema: SHEEPPKG_V2_SCHEMA.into(),
            package_id: "org.sheepstation.sheepcount".into(),
            version: "1.0.0".into(),
            min_os_version: "9.2.2".into(),
            requires_profile: "enhanced".into(),
            requires_host_caps: vec![],
            restart_mode: crate::package_admission::RESTART_NONE.into(),
            dependencies: vec![],
            media: PackageMediaDescriptor {
                image_sha256: sheeppkg_v2::sha256_hex(&img_bytes),
                image_size_bytes: img_bytes.len() as u64,
                volume_name: "MacHD".into(),
            },
            payloads: vec![PackagePayloadDescriptor {
                source_path: "/SheepCount".into(),
                install_path: "/Applications (Mac OS 9)/SheepCount".into(),
                data_fork_sha256: sheeppkg_v2::sha256_hex(&data_fork),
                data_fork_bytes: data_fork.len() as u64,
                resource_fork_sha256: sheeppkg_v2::sha256_hex(&rsrc_fork),
                resource_fork_bytes: rsrc_fork.len() as u64,
                finder_metadata: FinderMetadata {
                    file_type: "APPL".into(),
                    creator: "Sct1".into(),
                    fd_flags: 0x0100,
                },
            }],
        };
        let manifest_bytes = serde_json::to_vec_pretty(&manifest).unwrap();
        let sig_bytes = kp.sign_manifest(SHEEPPKG_V2_SIGNING_CONTEXT, &manifest_bytes).unwrap();
        let ctx = PackageAdmissionContext {
            host_caps: HostCapabilityGrants::default(),
            ..Default::default()
        };
        sheeppkg_v2::verify_and_pin_package_media(
            profile,
            &pkg_img,
            &manifest_bytes,
            &sig_bytes,
            &store,
            &ctx,
            &work_dir.join("sealed"),
        )
        .unwrap()
    }

    #[test]
    #[cfg(target_os = "macos")]
    fn fault_injection_install_and_removal_converge_idempotently() {
        crate::manifest_store::test_run_isolated_fork_control(
            "package_install::tests::fault_injection_install_and_removal_isolated_worker",
        );
    }

    #[test]
    #[cfg(target_os = "macos")]
    #[ignore = "isolated storage-lease recovery matrix"]
    fn fault_injection_install_and_removal_isolated_worker() {
        let root = crate::test_support::TempDir::new("ss-pkg-install-faults");
        crate::vm::test_with_library_root(root.path(), || {
            let orig_dir = root.path().join("original");
            std::fs::create_dir_all(&orig_dir).unwrap();
            let orig_disk = orig_dir.join("original.dsk");
            crate::hfsplus_pkg_fs::test_support::write_synthetic_hfsplus_system_image(&orig_disk);
            // Seed a user file and a fake guest receipt on the original baseline.
            crate::hfsplus_pkg_fs::install_file(
                &orig_disk,
                &HfsPlusFileSpec {
                    install_path: "/Applications (Mac OS 9)/UserDoc",
                    data_fork: b"important user file",
                    resource_fork: b"",
                    file_type: *b"TEXT",
                    file_creator: *b"ttxt",
                    fd_flags: 0,
                },
            )
            .unwrap();
            let orig_sha = sha256_file_stream(&orig_disk).unwrap();

            let vm_id = "pkg-fault-vm";
            let vm_dir = vm::vm_dir_for(vm_id);
            std::fs::create_dir_all(&vm_dir).unwrap();
            let clone_disk = vm_dir.join("system.dsk");
            let profile = make_profile(vm_id, &clone_disk);
            vm::save_test_manifest(&[profile.clone()]).unwrap();
            let verified = build_verified_sheepcount(&root.path().join("pkg-src"), &profile);
            let lease = vm::lock_storage(vm_id).unwrap();

            // 1. Interrupt at every commit boundary during INSTALL and verify idempotent recovery.
            for (fault, expect_installed) in [
                ("stage-create", false),
                ("stage-mutate", false),
                ("stage-sync", false),
                ("journal-prepared-write", false),
                ("journal-prepared-rename", false),
                ("journal-prepared-dir-sync", false),
                ("journal-committing-write", false),
                ("journal-committing-rename", false),
                ("journal-committing-dir-sync", true),
                ("commit-rename", true),
                ("commit-dir-sync", true),
                ("receipt-write", true),
                ("journal-final-write", true),
            ] {
                std::fs::copy(&orig_disk, &clone_disk).unwrap();
                let _ = std::fs::remove_file(journal_path(&vm_dir));
                let _ = std::fs::remove_dir_all(installed_receipts_dir(&vm_dir));

                set_install_fault(Some(fault));
                let res = install_verified_package(
                    &profile,
                    &vm_dir,
                    &lease,
                    &verified,
                    Some((&orig_disk, &orig_sha)),
                );
                set_install_fault(None);
                assert!(res.is_err(), "fault {fault} should have aborted install");

                // Repeated recovery converges idempotently.
                recover_in_bundle(&profile, &vm_dir, &lease).unwrap();
                recover_in_bundle(&profile, &vm_dir, &lease).unwrap();

                let disk_bytes = std::fs::read(&clone_disk).unwrap();
                let app_present = sheeppkg_v2::inspect_offline_payload_bytes(
                    &disk_bytes,
                    "/Applications (Mac OS 9)/SheepCount",
                )
                .is_ok();
                assert_eq!(app_present, expect_installed, "fault={fault}");
                assert_eq!(
                    load_installed_receipt(&vm_dir, "org.sheepstation.sheepcount")
                        .unwrap()
                        .is_some(),
                    expect_installed,
                    "receipt mismatch for fault={fault}"
                );
                // User file and original disk always preserved.
                assert!(sheeppkg_v2::inspect_offline_payload_bytes(
                    &disk_bytes,
                    "/Applications (Mac OS 9)/UserDoc",
                )
                .is_ok());
                assert_eq!(sha256_file_stream(&orig_disk).unwrap(), orig_sha);
            }

            // 2. Clean install, then interrupt at every commit boundary during REMOVAL.
            std::fs::copy(&orig_disk, &clone_disk).unwrap();
            let _ = std::fs::remove_file(journal_path(&vm_dir));
            let _ = std::fs::remove_dir_all(installed_receipts_dir(&vm_dir));
            install_verified_package(
                &profile,
                &vm_dir,
                &lease,
                &verified,
                Some((&orig_disk, &orig_sha)),
            )
            .unwrap();
            let installed_sha = sha256_file_stream(&clone_disk).unwrap();

            for (fault, expect_removed) in [
                ("stage-create", false),
                ("stage-mutate", false),
                ("journal-prepared-rename", false),
                ("journal-committing-write", false),
                ("journal-committing-dir-sync", true),
                ("commit-rename", true),
                ("commit-dir-sync", true),
                ("receipt-retire", true),
                ("journal-final-write", true),
            ] {
                // Re-seed clean installed state for each removal fault.
                if sha256_file_stream(&clone_disk).unwrap() != installed_sha {
                    std::fs::copy(&orig_disk, &clone_disk).unwrap();
                    let _ = std::fs::remove_file(journal_path(&vm_dir));
                    let _ = std::fs::remove_dir_all(installed_receipts_dir(&vm_dir));
                    install_verified_package(
                        &profile,
                        &vm_dir,
                        &lease,
                        &verified,
                        Some((&orig_disk, &orig_sha)),
                    )
                    .unwrap();
                }

                set_install_fault(Some(fault));
                let res = remove_installed_package(
                    &profile,
                    &vm_dir,
                    &lease,
                    "org.sheepstation.sheepcount",
                    Some((&orig_disk, &orig_sha)),
                );
                set_install_fault(None);
                assert!(res.is_err(), "fault {fault} should have aborted remove");

                recover_in_bundle(&profile, &vm_dir, &lease).unwrap();
                recover_in_bundle(&profile, &vm_dir, &lease).unwrap();

                let disk_bytes = std::fs::read(&clone_disk).unwrap();
                let app_present = sheeppkg_v2::inspect_offline_payload_bytes(
                    &disk_bytes,
                    "/Applications (Mac OS 9)/SheepCount",
                )
                .is_ok();
                assert_eq!(!app_present, expect_removed, "remove fault={fault}");
                assert_eq!(
                    load_installed_receipt(&vm_dir, "org.sheepstation.sheepcount")
                        .unwrap()
                        .is_none(),
                    expect_removed,
                    "remove receipt mismatch for fault={fault}"
                );
                assert!(sheeppkg_v2::inspect_offline_payload_bytes(
                    &disk_bytes,
                    "/Applications (Mac OS 9)/UserDoc",
                )
                .is_ok());
                assert_eq!(sha256_file_stream(&orig_disk).unwrap(), orig_sha);
            }

            // 3. Refuse ambiguous ownership, stale receipt, and guest-only receipt authorization.
            std::fs::copy(&orig_disk, &clone_disk).unwrap();
            let _ = std::fs::remove_file(journal_path(&vm_dir));
            let _ = std::fs::remove_dir_all(installed_receipts_dir(&vm_dir));
            // Writing a guest-side receipt inside the disk image grants ZERO host removal authority.
            hfsplus_pkg_fs::install_file(
                &clone_disk,
                &HfsPlusFileSpec {
                    install_path: "/Applications (Mac OS 9)/SheepCount",
                    data_fork: b"guest-placed",
                    resource_fork: b"",
                    file_type: *b"APPL",
                    file_creator: *b"Sct1",
                    fd_flags: 0x0100,
                },
            )
            .unwrap();
            assert!(remove_installed_package(
                &profile,
                &vm_dir,
                &lease,
                "org.sheepstation.sheepcount",
                Some((&orig_disk, &orig_sha)),
            )
            .is_err());

            // Wrong vm_id in journal must refuse recovery.
            let bad_journal = PackageJournal {
                schema: SHEEPPKG_V2_JOURNAL_SCHEMA,
                operation_id: "bogus".into(),
                vm_id: "other-vm".into(),
                disk_name: "system.dsk".into(),
                operation: OP_INSTALL.into(),
                phase: PHASE_PREPARED.into(),
                package_id: "org.sheepstation.sheepcount".into(),
                version: "1.0.0".into(),
                key_id: "k".into(),
                image_sha256: "0".repeat(64),
                before_disk_sha256: orig_sha.clone(),
                after_disk_sha256: orig_sha.clone(),
                staged_disk_name: ".missing".into(),
                retained_original_sha256: None,
                payloads: vec![],
                batch_receipts: vec![],
                detail: None,
                updated_at: "0".into(),
            };
            publish_json_atomic(&vm_dir, &journal_path(&vm_dir), &bad_journal, "test").unwrap();
            assert!(recover_in_bundle(&profile, &vm_dir, &lease).is_err());
        });
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    #[cfg(target_os = "macos")]
    fn upgrade_disc_install_fault_injection_forward_only_and_app_removal() {
        crate::manifest_store::test_run_isolated_fork_control(
            "package_install::tests::upgrade_disc_install_isolated_worker",
        );
    }

    #[test]
    #[cfg(target_os = "macos")]
    #[ignore = "isolated storage-lease upgrade-disc recovery matrix"]
    fn upgrade_disc_install_isolated_worker() {
        let root = crate::test_support::TempDir::new("ss-upgrade-disc-faults");
        crate::vm::test_with_library_root(root.path(), || {
            let orig_dir = root.path().join("original");
            std::fs::create_dir_all(&orig_dir).unwrap();
            let orig_disk = orig_dir.join("original.dsk");
            crate::hfsplus_pkg_fs::test_support::write_synthetic_hfsplus_system_image(&orig_disk);
            crate::hfsplus_pkg_fs::install_file(
                &orig_disk,
                &HfsPlusFileSpec {
                    install_path: "/Applications (Mac OS 9)/UserDoc",
                    data_fork: b"important user file",
                    resource_fork: b"",
                    file_type: *b"TEXT",
                    file_creator: *b"ttxt",
                    fd_flags: 0,
                },
            )
            .unwrap();
            let orig_sha = sha256_file_stream(&orig_disk).unwrap();

            let vm_id = "upgrade-fault-vm";
            let vm_dir = vm::vm_dir_for(vm_id);
            std::fs::create_dir_all(&vm_dir).unwrap();
            let clone_disk = vm_dir.join("system.dsk");
            let profile = make_profile(vm_id, &clone_disk);
            vm::save_test_manifest(&[profile.clone()]).unwrap();
            let lease = vm::lock_storage(vm_id).unwrap();

            let kp = pkg_test::EphemeralTestKeypair::generate("upgrade-fault-key").unwrap();
            let mut store = PackageTrustStore::new();
            store.insert(kp.trusted_key(None)).unwrap();

            let readme_93 = b"OS 9.3 Beta 1\r".to_vec();
            let app_df = b"SampleTool PEF".to_vec();
            let app_rf = b"SampleTool RSRC".to_vec();
            let disc_dir = root.path().join("disc-93");
            std::fs::create_dir_all(&disc_dir).unwrap();
            let disc_img = disc_dir.join("UpgradeDisc-9.3.dsk");
            pkg_test::build_test_upgrade_disc_image(
                &disc_img,
                &[
                    HfsPlusFileSpec {
                        install_path: "/Read Me (OS 9.3)",
                        data_fork: &readme_93,
                        resource_fork: b"",
                        file_type: *b"TEXT",
                        file_creator: *b"ttxt",
                        fd_flags: 0,
                    },
                    HfsPlusFileSpec {
                        install_path: "/Applications/SampleTool",
                        data_fork: &app_df,
                        resource_fork: &app_rf,
                        file_type: *b"APPL",
                        file_creator: *b"SmT1",
                        fd_flags: 0,
                    },
                ],
            )
            .unwrap();
            let img_bytes = std::fs::read(&disc_img).unwrap();
            let cat = sheeppkg_v2::UpgradeDiscCatalog {
                schema: sheeppkg_v2::UPGRADE_DISC_SCHEMA.into(),
                disc_id: "org.sheepstation.upgrade-disc".into(),
                disc_version: "9.3.0".into(),
                target_os_version: "9.3".into(),
                min_os_version: "9.2.2".into(),
                requires_profile: "enhanced".into(),
                requires_host_caps: vec![],
                media: PackageMediaDescriptor {
                    image_sha256: sheeppkg_v2::sha256_hex(&img_bytes),
                    image_size_bytes: img_bytes.len() as u64,
                    volume_name: "SheepStation Upgrade Disc".into(),
                },
                guest_tools: Some(sheeppkg_v2::UpgradeDiscGuestToolsHook {
                    disc_version: 14,
                    disc_path: None,
                    guest_apps_lock_commit: sheeppkg_v2::GUEST_TOOLS_V14_LOCK_COMMIT.into(),
                    optional: true,
                }),
                packages: vec![
                    sheeppkg_v2::UpgradeDiscEntry {
                        package_id: sheeppkg_v2::SHEEPSTATION_OS_PACKAGE_ID.into(),
                        version: "9.3.0".into(),
                        kind: sheeppkg_v2::UPGRADE_KIND_OS.into(),
                        requires_profile: "enhanced".into(),
                        requires_host_caps: vec![],
                        restart_mode: crate::package_admission::RESTART_NONE.into(),
                        dependencies: vec![],
                        payloads: vec![PackagePayloadDescriptor {
                            source_path: "/Read Me (OS 9.3)".into(),
                            install_path: "/Applications (Mac OS 9)/SheepStation OS 9.3 Read Me"
                                .into(),
                            data_fork_sha256: sheeppkg_v2::sha256_hex(&readme_93),
                            data_fork_bytes: readme_93.len() as u64,
                            resource_fork_sha256: sheeppkg_v2::sha256_hex(b""),
                            resource_fork_bytes: 0,
                            finder_metadata: FinderMetadata {
                                file_type: "TEXT".into(),
                                creator: "ttxt".into(),
                                fd_flags: 0,
                            },
                        }],
                    },
                    sheeppkg_v2::UpgradeDiscEntry {
                        package_id: "org.sheepstation.sample-tool".into(),
                        version: "1.0.0".into(),
                        kind: sheeppkg_v2::UPGRADE_KIND_APP.into(),
                        requires_profile: "enhanced".into(),
                        requires_host_caps: vec![],
                        restart_mode: crate::package_admission::RESTART_NONE.into(),
                        dependencies: vec![],
                        payloads: vec![PackagePayloadDescriptor {
                            source_path: "/Applications/SampleTool".into(),
                            install_path: "/Applications (Mac OS 9)/SampleTool".into(),
                            data_fork_sha256: sheeppkg_v2::sha256_hex(&app_df),
                            data_fork_bytes: app_df.len() as u64,
                            resource_fork_sha256: sheeppkg_v2::sha256_hex(&app_rf),
                            resource_fork_bytes: app_rf.len() as u64,
                            finder_metadata: FinderMetadata {
                                file_type: "APPL".into(),
                                creator: "SmT1".into(),
                                fd_flags: 0,
                            },
                        }],
                    },
                ],
            };
            let cat_bytes = serde_json::to_vec_pretty(&cat).unwrap();
            let sig_bytes = kp
                .sign_manifest(sheeppkg_v2::UPGRADE_DISC_SIGNING_CONTEXT, &cat_bytes)
                .unwrap();

            // 1. Fault-inject Upgrade Disc install across commit boundaries.
            for (fault, expect_installed) in [
                ("journal-prepared-rename", false),
                ("journal-committing-write", false),
                ("journal-committing-rename", false),
                ("journal-committing-dir-sync", true),
                ("commit-rename", true),
                ("receipt-write", true),
            ] {
                std::fs::copy(&orig_disk, &clone_disk).unwrap();
                let _ = std::fs::remove_file(journal_path(&vm_dir));
                let _ = std::fs::remove_dir_all(installed_receipts_dir(&vm_dir));

                let verified = sheeppkg_v2::verify_and_pin_upgrade_disc(
                    &profile,
                    &vm_dir,
                    &disc_img,
                    &cat_bytes,
                    &sig_bytes,
                    &store,
                    &PackageAdmissionContext::default(),
                    &disc_dir.join("sealed"),
                )
                .unwrap();

                set_install_fault(Some(fault));
                let res = install_verified_upgrade_disc(
                    &profile,
                    &vm_dir,
                    &lease,
                    &verified,
                    None,
                    Some((&orig_disk, &orig_sha)),
                );
                set_install_fault(None);
                assert!(res.is_err(), "fault {fault} must abort");

                recover_in_bundle(&profile, &vm_dir, &lease).unwrap();
                recover_in_bundle(&profile, &vm_dir, &lease).unwrap();

                let disk_bytes = std::fs::read(&clone_disk).unwrap();
                let app_present = sheeppkg_v2::inspect_offline_payload_bytes(
                    &disk_bytes,
                    "/Applications (Mac OS 9)/SampleTool",
                )
                .is_ok();
                assert_eq!(app_present, expect_installed, "fault={fault}");
                let expected_os = if expect_installed {
                    sheeppkg_v2::SheepStationOsVersion::V9_3
                } else {
                    sheeppkg_v2::SheepStationOsVersion::V9_2_2
                };
                assert_eq!(
                    sheeppkg_v2::detect_installed_os_version(&profile, &vm_dir).unwrap(),
                    expected_os
                );
                assert_eq!(sha256_file_stream(&orig_disk).unwrap(), orig_sha);
            }

            // 2. Ensure clean 9.3 installed state, refuse OS package removal, and cleanly remove app.
            std::fs::copy(&orig_disk, &clone_disk).unwrap();
            let _ = std::fs::remove_file(journal_path(&vm_dir));
            let _ = std::fs::remove_dir_all(installed_receipts_dir(&vm_dir));
            let verified = sheeppkg_v2::verify_and_pin_upgrade_disc(
                &profile,
                &vm_dir,
                &disc_img,
                &cat_bytes,
                &sig_bytes,
                &store,
                &PackageAdmissionContext::default(),
                &disc_dir.join("sealed"),
            )
            .unwrap();
            install_verified_upgrade_disc(
                &profile,
                &vm_dir,
                &lease,
                &verified,
                None,
                Some((&orig_disk, &orig_sha)),
            )
            .unwrap();
            assert_eq!(
                sheeppkg_v2::detect_installed_os_version(&profile, &vm_dir).unwrap(),
                sheeppkg_v2::SheepStationOsVersion::V9_3
            );

            // In-place OS removal (downgrade) must fail closed.
            assert!(remove_installed_package(
                &profile,
                &vm_dir,
                &lease,
                sheeppkg_v2::SHEEPSTATION_OS_PACKAGE_ID,
                Some((&orig_disk, &orig_sha)),
            )
            .is_err());

            // Removing SampleTool succeeds, preserving UserDoc, OS 9.3 receipt, and original.
            remove_installed_package(
                &profile,
                &vm_dir,
                &lease,
                "org.sheepstation.sample-tool",
                Some((&orig_disk, &orig_sha)),
            )
            .unwrap();
            let disk_bytes = std::fs::read(&clone_disk).unwrap();
            assert!(sheeppkg_v2::inspect_offline_payload_bytes(
                &disk_bytes,
                "/Applications (Mac OS 9)/SampleTool",
            )
            .is_err());
            assert!(sheeppkg_v2::inspect_offline_payload_bytes(
                &disk_bytes,
                "/Applications (Mac OS 9)/UserDoc",
            )
            .is_ok());
            assert_eq!(
                sheeppkg_v2::detect_installed_os_version(&profile, &vm_dir).unwrap(),
                sheeppkg_v2::SheepStationOsVersion::V9_3
            );
            assert_eq!(sha256_file_stream(&orig_disk).unwrap(), orig_sha);
        });
        crate::manifest_store::test_fork_control_complete();
    }

    /// Only what the source Mac owns becomes the copy's. A receipt that some third Mac left in
    /// the bundle says nothing about either disk.
    /// The size is checked with the longest phase and detail, so nothing that recovery writes
    /// later makes an accepted journal too large to read.
    #[test]
    fn largest_accepted_journal_can_be_read_back_in_every_phase() {
        let dir = crate::test_support::TempDir::new("ss-pkg-journal-limit");
        let profile = make_profile("limit-mac", &dir.path().join("system.dsk"));
        let digest = "0".repeat(64);
        let journal_with = |path_length: usize| {
            let payloads = vec![InstalledPayloadRecord {
                install_path: "x".repeat(path_length),
                data_fork_sha256: digest.clone(),
                data_fork_bytes: 1,
                resource_fork_sha256: digest.clone(),
                resource_fork_bytes: 1,
                file_type: "APPL".into(),
                creator: "TEST".into(),
                fd_flags: 0,
            }];
            let subject = JournalSubject {
                operation: OP_INSTALL,
                package_id: "org.sheepstation.paint",
                version: "1.0.0",
                key_id: "key",
                image_sha256: &digest,
                payloads,
                batch_receipts: vec![],
            };
            new_journal(&profile, "system.dsk", Some(digest.clone()), subject)
        };
        let (mut fits, mut too_long) = (0, MAX_RECORD_BYTES);
        while too_long - fits > 1 {
            let middle = (fits + too_long) / 2;
            match journal_with(middle) {
                Ok(_) => fits = middle,
                Err(_) => too_long = middle,
            }
        }
        let mut journal = journal_with(fits).unwrap();
        for phase in
            [PHASE_PREPARED, PHASE_COMMITTING, PHASE_COMMITTED, PHASE_ABORTED, PHASE_UNRESOLVED]
        {
            settle_journal(dir.path(), &mut journal, phase, UNKNOWN_DISK_STATE, "test").unwrap();
            assert_eq!(load_journal(dir.path()).unwrap().unwrap().phase, phase);
        }
        let size = std::fs::metadata(journal_path(dir.path())).unwrap().len();
        assert_eq!(size, MAX_RECORD_BYTES as u64, "the limit was not reached");
        for receipt in receipts_of_journal(&journal) {
            publish_receipt(dir.path(), &receipt, "test").unwrap();
            let read = load_installed_receipt(dir.path(), &receipt.package_id).unwrap();
            assert_eq!(read, Some(receipt));
        }
    }

    #[test]
    fn copied_bundle_takes_over_only_the_source_macs_receipts() {
        let dir = crate::test_support::TempDir::new("ss-pkg-rebind");
        for (package_id, owner) in [("org.test.mine", "source"), ("org.test.other", "third")] {
            let receipt = PackageInstalledReceipt {
                schema: SHEEPPKG_V2_RECEIPT_SCHEMA,
                vm_id: owner.into(),
                disk_name: "system.dsk".into(),
                package_id: package_id.into(),
                version: "1.0.0".into(),
                key_id: "k".into(),
                image_sha256: "0".repeat(64),
                installed_at: "0".into(),
                payloads: vec![],
            };
            publish_receipt(dir.path(), &receipt, "test").unwrap();
        }
        rebind_copied_bundle(dir.path(), "source", "copy").unwrap();
        let owner = |id: &str| load_installed_receipt(dir.path(), id).unwrap().unwrap().vm_id;
        assert_eq!(owner("org.test.mine"), "copy");
        assert_eq!(owner("org.test.other"), "third");
    }

    #[test]
    fn cross_platform_rejects_mismatched_journal_and_missing_receipt() {
        let root = crate::test_support::TempDir::new("ss-pkg-install-xplat");
        crate::vm::test_with_library_root(root.path(), || {
            let id = "pkg-xplat-vm";
            let vm_dir = vm::vm_dir_for(id);
            std::fs::create_dir_all(&vm_dir).unwrap();
            let disk = vm_dir.join("system.dsk");
            crate::hfsplus_pkg_fs::test_support::write_synthetic_hfsplus_system_image(&disk);
            let profile = make_profile(id, &disk);
            vm::save_test_manifest(&[profile.clone()]).unwrap();
            let lease = vm::lock_storage(id).unwrap();

            assert!(remove_installed_package(
                &profile,
                &vm_dir,
                &lease,
                "org.sheepstation.sheepcount",
                None,
            )
            .is_err());

            let bad_journal = PackageJournal {
                schema: SHEEPPKG_V2_JOURNAL_SCHEMA,
                operation_id: "bogus".into(),
                vm_id: "other-vm".into(),
                disk_name: "system.dsk".into(),
                operation: OP_INSTALL.into(),
                phase: PHASE_PREPARED.into(),
                package_id: "org.sheepstation.sheepcount".into(),
                version: "1.0.0".into(),
                key_id: "k".into(),
                image_sha256: "0".repeat(64),
                before_disk_sha256: "0".repeat(64),
                after_disk_sha256: "0".repeat(64),
                staged_disk_name: ".missing".into(),
                retained_original_sha256: None,
                payloads: vec![],
                batch_receipts: vec![],
                detail: None,
                updated_at: "0".into(),
            };
            publish_json_atomic(&vm_dir, &journal_path(&vm_dir), &bad_journal, "test").unwrap();
            assert!(recover_in_bundle(&profile, &vm_dir, &lease).is_err());
        });
    }

    #[test]
    #[cfg(target_os = "macos")]
    fn install_verified_package_refuses_reserved_os_package_id() {
        let root = crate::test_support::TempDir::new("ss-pkg-reserved-os-id");
        crate::vm::test_with_library_root(root.path(), || {
            let id = "pkg-reserved-os-vm";
            let vm_dir = vm::vm_dir_for(id);
            std::fs::create_dir_all(&vm_dir).unwrap();
            let disk = vm_dir.join("system.dsk");
            crate::hfsplus_pkg_fs::test_support::write_synthetic_hfsplus_system_image(&disk);
            let profile = make_profile(id, &disk);
            vm::save_test_manifest(&[profile.clone()]).unwrap();
            let lease = vm::lock_storage(id).unwrap();

            let kp = pkg_test::EphemeralTestKeypair::generate("reserved-os-key").unwrap();
            let mut store = PackageTrustStore::new();
            store.insert(kp.trusted_key(None)).unwrap();

            let payload = b"spoofed os".to_vec();
            let pkg_dir = root.path().join("pkg");
            std::fs::create_dir_all(&pkg_dir).unwrap();
            let pkg_img = pkg_dir.join("SpoofOS.dsk");
            pkg_test::build_test_package_image(
                &pkg_img,
                "/SpoofOS",
                &payload,
                b"",
                *b"TEXT",
                *b"ttxt",
                0,
            )
            .unwrap();
            let img_bytes = std::fs::read(&pkg_img).unwrap();
            let manifest = sheeppkg_v2::SheepPkgV2Manifest {
                schema: sheeppkg_v2::SHEEPPKG_V2_SCHEMA.into(),
                package_id: sheeppkg_v2::SHEEPSTATION_OS_PACKAGE_ID.into(),
                version: "9.3.0".into(),
                min_os_version: "9.2.2".into(),
                requires_profile: "enhanced".into(),
                requires_host_caps: vec![],
                restart_mode: crate::package_admission::RESTART_NONE.into(),
                dependencies: vec![],
                media: PackageMediaDescriptor {
                    image_sha256: sheeppkg_v2::sha256_hex(&img_bytes),
                    image_size_bytes: img_bytes.len() as u64,
                    volume_name: "MacHD".into(),
                },
                payloads: vec![PackagePayloadDescriptor {
                    source_path: "/SpoofOS".into(),
                    install_path: "/Applications (Mac OS 9)/SpoofOS".into(),
                    data_fork_sha256: sheeppkg_v2::sha256_hex(&payload),
                    data_fork_bytes: payload.len() as u64,
                    resource_fork_sha256: sheeppkg_v2::sha256_hex(b""),
                    resource_fork_bytes: 0,
                    finder_metadata: FinderMetadata {
                        file_type: "TEXT".into(),
                        creator: "ttxt".into(),
                        fd_flags: 0,
                    },
                }],
            };
            let m_bytes = serde_json::to_vec_pretty(&manifest).unwrap();
            let s_bytes = kp
                .sign_manifest(sheeppkg_v2::SHEEPPKG_V2_SIGNING_CONTEXT, &m_bytes)
                .unwrap();
            let verified = sheeppkg_v2::verify_and_pin_package_media(
                &profile,
                &pkg_img,
                &m_bytes,
                &s_bytes,
                &store,
                &PackageAdmissionContext::default(),
                &pkg_dir.join("sealed"),
            )
            .unwrap();

            let err = install_verified_package(&profile, &vm_dir, &lease, &verified, None)
                .unwrap_err();
            assert!(err.contains("reserved for signed forward-only Upgrade Discs"));
        });
    }

    #[test]
    #[cfg(target_os = "macos")]
    fn upgrade_disc_selected_package_ids_and_missing_prior_readme_retirement() {
        let root = crate::test_support::TempDir::new("ss-upgrade-deps-retire");
        crate::vm::test_with_library_root(root.path(), || {
            let id = "upgrade-deps-vm";
            let vm_dir = vm::vm_dir_for(id);
            std::fs::create_dir_all(&vm_dir).unwrap();
            let disk = vm_dir.join("system.dsk");
            crate::hfsplus_pkg_fs::test_support::write_synthetic_hfsplus_system_image(&disk);
            let profile = make_profile(id, &disk);
            vm::save_test_manifest(&[profile.clone()]).unwrap();
            let lease = vm::lock_storage(id).unwrap();

            let kp = pkg_test::EphemeralTestKeypair::generate("upgrade-deps-key").unwrap();
            let mut store = PackageTrustStore::new();
            store.insert(kp.trusted_key(None)).unwrap();

            // Disc 9.3: OS (with Read Me) + ToolA + ToolB (depends on ToolA >= 1.0.0)
            let readme_93 = b"OS 9.3 Read Me\r".to_vec();
            let tool_a = b"ToolA bytes".to_vec();
            let tool_b = b"ToolB bytes".to_vec();
            let disc93_dir = root.path().join("disc-93");
            std::fs::create_dir_all(&disc93_dir).unwrap();
            let disc93_img = disc93_dir.join("Upgrade-9.3.dsk");
            pkg_test::build_test_upgrade_disc_image(
                &disc93_img,
                &[
                    HfsPlusFileSpec {
                        install_path: "/Read Me 9.3",
                        data_fork: &readme_93,
                        resource_fork: b"",
                        file_type: *b"TEXT",
                        file_creator: *b"ttxt",
                        fd_flags: 0,
                    },
                    HfsPlusFileSpec {
                        install_path: "/Applications/ToolA",
                        data_fork: &tool_a,
                        resource_fork: b"",
                        file_type: *b"APPL",
                        file_creator: *b"TlA1",
                        fd_flags: 0,
                    },
                    HfsPlusFileSpec {
                        install_path: "/Applications/ToolB",
                        data_fork: &tool_b,
                        resource_fork: b"",
                        file_type: *b"APPL",
                        file_creator: *b"TlB1",
                        fd_flags: 0,
                    },
                ],
            )
            .unwrap();
            let img93_bytes = std::fs::read(&disc93_img).unwrap();
            let cat93 = sheeppkg_v2::UpgradeDiscCatalog {
                schema: sheeppkg_v2::UPGRADE_DISC_SCHEMA.into(),
                disc_id: "org.sheepstation.upgrade-disc".into(),
                disc_version: "9.3.0".into(),
                target_os_version: "9.3".into(),
                min_os_version: "9.2.2".into(),
                requires_profile: "enhanced".into(),
                requires_host_caps: vec![],
                media: PackageMediaDescriptor {
                    image_sha256: sheeppkg_v2::sha256_hex(&img93_bytes),
                    image_size_bytes: img93_bytes.len() as u64,
                    volume_name: "SheepStation Upgrade 9.3".into(),
                },
                guest_tools: None,
                packages: vec![
                    sheeppkg_v2::UpgradeDiscEntry {
                        package_id: sheeppkg_v2::SHEEPSTATION_OS_PACKAGE_ID.into(),
                        version: "9.3.0".into(),
                        kind: sheeppkg_v2::UPGRADE_KIND_OS.into(),
                        requires_profile: "enhanced".into(),
                        requires_host_caps: vec![],
                        restart_mode: crate::package_admission::RESTART_NONE.into(),
                        dependencies: vec![],
                        payloads: vec![PackagePayloadDescriptor {
                            source_path: "/Read Me 9.3".into(),
                            install_path: "/Applications (Mac OS 9)/OS 9.3 Read Me".into(),
                            data_fork_sha256: sheeppkg_v2::sha256_hex(&readme_93),
                            data_fork_bytes: readme_93.len() as u64,
                            resource_fork_sha256: sheeppkg_v2::sha256_hex(b""),
                            resource_fork_bytes: 0,
                            finder_metadata: FinderMetadata {
                                file_type: "TEXT".into(),
                                creator: "ttxt".into(),
                                fd_flags: 0,
                            },
                        }],
                    },
                    sheeppkg_v2::UpgradeDiscEntry {
                        package_id: "org.sheepstation.tool-a".into(),
                        version: "1.0.0".into(),
                        kind: sheeppkg_v2::UPGRADE_KIND_APP.into(),
                        requires_profile: "enhanced".into(),
                        requires_host_caps: vec![],
                        restart_mode: crate::package_admission::RESTART_NONE.into(),
                        dependencies: vec![],
                        payloads: vec![PackagePayloadDescriptor {
                            source_path: "/Applications/ToolA".into(),
                            install_path: "/Applications (Mac OS 9)/ToolA".into(),
                            data_fork_sha256: sheeppkg_v2::sha256_hex(&tool_a),
                            data_fork_bytes: tool_a.len() as u64,
                            resource_fork_sha256: sheeppkg_v2::sha256_hex(b""),
                            resource_fork_bytes: 0,
                            finder_metadata: FinderMetadata {
                                file_type: "APPL".into(),
                                creator: "TlA1".into(),
                                fd_flags: 0,
                            },
                        }],
                    },
                    sheeppkg_v2::UpgradeDiscEntry {
                        package_id: "org.sheepstation.tool-b".into(),
                        version: "1.0.0".into(),
                        kind: sheeppkg_v2::UPGRADE_KIND_APP.into(),
                        requires_profile: "enhanced".into(),
                        requires_host_caps: vec![],
                        restart_mode: crate::package_admission::RESTART_NONE.into(),
                        dependencies: vec![sheeppkg_v2::PackageDependency {
                            package_id: "org.sheepstation.tool-a".into(),
                            min_version: "1.0.0".into(),
                        }],
                        payloads: vec![PackagePayloadDescriptor {
                            source_path: "/Applications/ToolB".into(),
                            install_path: "/Applications (Mac OS 9)/ToolB".into(),
                            data_fork_sha256: sheeppkg_v2::sha256_hex(&tool_b),
                            data_fork_bytes: tool_b.len() as u64,
                            resource_fork_sha256: sheeppkg_v2::sha256_hex(b""),
                            resource_fork_bytes: 0,
                            finder_metadata: FinderMetadata {
                                file_type: "APPL".into(),
                                creator: "TlB1".into(),
                                fd_flags: 0,
                            },
                        }],
                    },
                ],
            };
            let cat93_bytes = serde_json::to_vec_pretty(&cat93).unwrap();
            let sig93_bytes = kp
                .sign_manifest(sheeppkg_v2::UPGRADE_DISC_SIGNING_CONTEXT, &cat93_bytes)
                .unwrap();

            // Verify with tool-a seeded in admission context so verification succeeds; then
            // attempt selective install omitting tool-a -> install_verified_upgrade_disc must refuse.
            let mut admit_ctx = PackageAdmissionContext::default();
            admit_ctx
                .installed_versions
                .insert("org.sheepstation.tool-a".into(), "1.0.0".into());
            let verified93 = sheeppkg_v2::verify_and_pin_upgrade_disc(
                &profile,
                &vm_dir,
                &disc93_img,
                &cat93_bytes,
                &sig93_bytes,
                &store,
                &admit_ctx,
                &disc93_dir.join("sealed"),
            )
            .unwrap();
            let dep_err = install_verified_upgrade_disc(
                &profile,
                &vm_dir,
                &lease,
                &verified93,
                Some(&["org.sheepstation.tool-b"]),
                None,
            )
            .unwrap_err();
            assert!(dep_err.contains("missing required dependency 'org.sheepstation.tool-a'"));

            // Installing both tool-a and tool-b succeeds.
            install_verified_upgrade_disc(
                &profile,
                &vm_dir,
                &lease,
                &verified93,
                Some(&["org.sheepstation.tool-a", "org.sheepstation.tool-b"]),
                None,
            )
            .unwrap();

            // Simulate user deleting the optional OS 9.3 Read Me, then upgrading 9.3 -> 9.5.
            hfsplus_pkg_fs::remove_file(
                &disk,
                &HfsPlusExpectedRemoval {
                    install_path: "/Applications (Mac OS 9)/OS 9.3 Read Me".into(),
                    expected_data_sha256: sheeppkg_v2::sha256_hex(&readme_93),
                    expected_resource_sha256: sheeppkg_v2::sha256_hex(b""),
                    expected_file_type: *b"TEXT",
                    expected_file_creator: *b"ttxt",
                    expected_fd_flags: 0,
                },
            )
            .unwrap();

            let readme_95 = b"OS 9.5 Read Me\r".to_vec();
            let disc95_dir = root.path().join("disc-95");
            std::fs::create_dir_all(&disc95_dir).unwrap();
            let disc95_img = disc95_dir.join("Upgrade-9.5.dsk");
            pkg_test::build_test_upgrade_disc_image(
                &disc95_img,
                &[HfsPlusFileSpec {
                    install_path: "/Read Me 9.5",
                    data_fork: &readme_95,
                    resource_fork: b"",
                    file_type: *b"TEXT",
                    file_creator: *b"ttxt",
                    fd_flags: 0,
                }],
            )
            .unwrap();
            let img95_bytes = std::fs::read(&disc95_img).unwrap();
            let cat95 = sheeppkg_v2::UpgradeDiscCatalog {
                schema: sheeppkg_v2::UPGRADE_DISC_SCHEMA.into(),
                disc_id: "org.sheepstation.upgrade-disc".into(),
                disc_version: "9.5.0".into(),
                target_os_version: "9.5".into(),
                min_os_version: "9.3".into(),
                requires_profile: "enhanced".into(),
                requires_host_caps: vec![],
                media: PackageMediaDescriptor {
                    image_sha256: sheeppkg_v2::sha256_hex(&img95_bytes),
                    image_size_bytes: img95_bytes.len() as u64,
                    volume_name: "SheepStation Upgrade 9.5".into(),
                },
                guest_tools: None,
                packages: vec![sheeppkg_v2::UpgradeDiscEntry {
                    package_id: sheeppkg_v2::SHEEPSTATION_OS_PACKAGE_ID.into(),
                    version: "9.5.0".into(),
                    kind: sheeppkg_v2::UPGRADE_KIND_OS.into(),
                    requires_profile: "enhanced".into(),
                    requires_host_caps: vec![],
                    restart_mode: crate::package_admission::RESTART_NONE.into(),
                    dependencies: vec![],
                    payloads: vec![PackagePayloadDescriptor {
                        source_path: "/Read Me 9.5".into(),
                        install_path: "/Applications (Mac OS 9)/OS 9.5 Read Me".into(),
                        data_fork_sha256: sheeppkg_v2::sha256_hex(&readme_95),
                        data_fork_bytes: readme_95.len() as u64,
                        resource_fork_sha256: sheeppkg_v2::sha256_hex(b""),
                        resource_fork_bytes: 0,
                        finder_metadata: FinderMetadata {
                            file_type: "TEXT".into(),
                            creator: "ttxt".into(),
                            fd_flags: 0,
                        },
                    }],
                }],
            };
            let cat95_bytes = serde_json::to_vec_pretty(&cat95).unwrap();
            let sig95_bytes = kp
                .sign_manifest(sheeppkg_v2::UPGRADE_DISC_SIGNING_CONTEXT, &cat95_bytes)
                .unwrap();
            let verified95 = sheeppkg_v2::verify_and_pin_upgrade_disc(
                &profile,
                &vm_dir,
                &disc95_img,
                &cat95_bytes,
                &sig95_bytes,
                &store,
                &PackageAdmissionContext::default(),
                &disc95_dir.join("sealed"),
            )
            .unwrap();
            install_verified_upgrade_disc(&profile, &vm_dir, &lease, &verified95, None, None)
                .unwrap();
            assert_eq!(
                sheeppkg_v2::detect_installed_os_version(&profile, &vm_dir).unwrap(),
                sheeppkg_v2::SheepStationOsVersion::V9_5
            );
        });
    }

    #[test]
    fn upgrade_disc_install_creates_missing_apps_folder_and_installs_startup_screen_cross_platform() {
        let root = crate::test_support::TempDir::new("ss-upgrade-startup-and-apps");
        crate::vm::test_with_library_root(root.path(), || {
            let id = "upgrade-apps-folder-vm";
            let vm_dir = vm::vm_dir_for(id);
            std::fs::create_dir_all(&vm_dir).unwrap();
            let disk = vm_dir.join("system.dsk");

            // Build a synthetic HFS+ disk that has ONLY "System folder" (mixed case, blessed
            // CNID 10) and intentionally lacks "/Applications (Mac OS 9)".
            let bs = 4096usize;
            let apm_sectors = 64u64;
            let total_blocks = 256u32;
            let mut raw =
                vec![0u8; (apm_sectors as usize + total_blocks as usize * 8) * crate::hfs_receipt::SECTOR as usize];
            raw[0..2].copy_from_slice(&crate::apm::DDM_SIG.to_be_bytes());
            raw[2..4].copy_from_slice(&(crate::hfs_receipt::SECTOR as u16).to_be_bytes());
            raw[4..8].copy_from_slice(&(apm_sectors as u32 + total_blocks * 8).to_be_bytes());
            crate::apm::set_pm_entry(&mut raw, 1, 2, 1, 2, b"Apple", "Apple_partition_map", 0x3F, 0, None);
            crate::apm::set_pm_entry(
                &mut raw,
                2,
                2,
                apm_sectors as u32,
                total_blocks * 8,
                b"MacHD",
                "Apple_HFS",
                crate::apm::STATUS_WRITABLE,
                0,
                None,
            );
            let base = apm_sectors as usize * crate::hfs_receipt::SECTOR as usize;
            let vh = base + 1024;
            raw[vh..vh + 2].copy_from_slice(&0x482Bu16.to_be_bytes());
            raw[vh + 2..vh + 4].copy_from_slice(&4u16.to_be_bytes());
            raw[vh + 4..vh + 8].copy_from_slice(&(1u32 << 8).to_be_bytes());
            raw[vh + 36..vh + 40].copy_from_slice(&1u32.to_be_bytes());
            raw[vh + 40..vh + 44].copy_from_slice(&(bs as u32).to_be_bytes());
            raw[vh + 44..vh + 48].copy_from_slice(&total_blocks.to_be_bytes());
            raw[vh + 48..vh + 52].copy_from_slice(&(total_blocks - 16).to_be_bytes());
            raw[vh + 52..vh + 56].copy_from_slice(&16u32.to_be_bytes());
            raw[vh + 64..vh + 68].copy_from_slice(&100u32.to_be_bytes());
            raw[vh + 80..vh + 84].copy_from_slice(&10u32.to_be_bytes());
            raw[vh + 112..vh + 120].copy_from_slice(&(bs as u64).to_be_bytes());
            raw[vh + 124..vh + 128].copy_from_slice(&1u32.to_be_bytes());
            raw[vh + 128..vh + 132].copy_from_slice(&1u32.to_be_bytes());
            raw[vh + 132..vh + 136].copy_from_slice(&1u32.to_be_bytes());
            raw[base + bs] = 0xFF;
            raw[base + bs + 1] = 0xFF;
            raw[vh + 192..vh + 200].copy_from_slice(&512u64.to_be_bytes());
            raw[vh + 204..vh + 208].copy_from_slice(&1u32.to_be_bytes());
            raw[vh + 208..vh + 212].copy_from_slice(&2u32.to_be_bytes());
            raw[vh + 212..vh + 216].copy_from_slice(&1u32.to_be_bytes());
            let mut ext_hdr = vec![0u8; 106];
            ext_hdr[18..20].copy_from_slice(&512u16.to_be_bytes());
            ext_hdr[22..26].copy_from_slice(&1u32.to_be_bytes());
            let mut ext_map = vec![0u8; 512 - 256];
            ext_map[0] = 0x80;
            let build_node = |ns: usize, kind: i8, height: u8, recs: &[Vec<u8>]| -> Vec<u8> {
                let mut n = vec![0u8; ns];
                n[8] = kind as u8;
                n[9] = height;
                n[10..12].copy_from_slice(&(recs.len() as u16).to_be_bytes());
                let mut p = 14usize;
                let mut o = vec![p];
                for r in recs {
                    n[p..p + r.len()].copy_from_slice(r);
                    p += r.len();
                    o.push(p);
                }
                for (i, off) in o.into_iter().enumerate() {
                    let at = ns - 2 * (i + 1);
                    n[at..at + 2].copy_from_slice(&(off as u16).to_be_bytes());
                }
                n
            };
            let ext_n0 = build_node(512, 1, 0, &[ext_hdr, vec![0u8; 128], ext_map]);
            raw[base + 2 * bs..base + 2 * bs + 512].copy_from_slice(&ext_n0);

            let cat_node_size = 1024usize;
            let cat_blocks = 8u32;
            let total_cat_nodes = (cat_blocks as usize * bs / cat_node_size) as u32;
            raw[vh + 272..vh + 280].copy_from_slice(&(cat_blocks as u64 * bs as u64).to_be_bytes());
            raw[vh + 284..vh + 288].copy_from_slice(&cat_blocks.to_be_bytes());
            raw[vh + 288..vh + 292].copy_from_slice(&4u32.to_be_bytes());
            raw[vh + 292..vh + 296].copy_from_slice(&cat_blocks.to_be_bytes());
            let mut cat_hdr = vec![0u8; 106];
            cat_hdr[0..2].copy_from_slice(&1u16.to_be_bytes());
            cat_hdr[2..6].copy_from_slice(&1u32.to_be_bytes());
            cat_hdr[6..10].copy_from_slice(&2u32.to_be_bytes());
            cat_hdr[10..14].copy_from_slice(&1u32.to_be_bytes());
            cat_hdr[14..18].copy_from_slice(&1u32.to_be_bytes());
            cat_hdr[18..20].copy_from_slice(&(cat_node_size as u16).to_be_bytes());
            cat_hdr[20..22].copy_from_slice(&516u16.to_be_bytes());
            cat_hdr[22..26].copy_from_slice(&total_cat_nodes.to_be_bytes());
            cat_hdr[26..30].copy_from_slice(&(total_cat_nodes - 2).to_be_bytes());
            cat_hdr[38..42].copy_from_slice(&6u32.to_be_bytes());
            let mut cat_map = vec![0u8; cat_node_size - 256];
            cat_map[0] = 0xC0;
            let cat_n0 = build_node(cat_node_size, 1, 0, &[cat_hdr, vec![0u8; 128], cat_map]);
            let r_root = crate::hfsplus_pkg_fs::test_support::cat_folder_rec(2, 1, "MacHD", 1);
            let r_sys = crate::hfsplus_pkg_fs::test_support::cat_folder_rec(10, 2, "System folder", 0);
            let cat_n1 = build_node(cat_node_size, -1, 1, &[r_root, r_sys]);
            let cat_base = base + 4 * bs;
            raw[cat_base..cat_base + cat_node_size].copy_from_slice(&cat_n0);
            raw[cat_base + cat_node_size..cat_base + 2 * cat_node_size].copy_from_slice(&cat_n1);
            let alt_vh = raw.len() - 1024;
            let vh_copy = raw[vh..vh + 512].to_vec();
            raw[alt_vh..alt_vh + 512].copy_from_slice(&vh_copy);
            std::fs::write(&disk, &raw).unwrap();

            let profile = make_profile(id, &disk);
            vm::save_test_manifest(&[profile.clone()]).unwrap();
            let lease = vm::lock_storage(id).unwrap();

            // Verify /Applications (Mac OS 9) does NOT exist yet.
            assert!(sheeppkg_v2::inspect_offline_payload_file(&disk, "/Applications (Mac OS 9)/SampleTool").is_err());

            let startup_rsrc = b"synthetic-startup-pict-rsrc".to_vec();
            let app_df = b"synthetic-app-pef".to_vec();
            let app_rf = b"synthetic-app-rsrc".to_vec();
            let disc_dir = root.path().join("disc-93-pinned");
            std::fs::create_dir_all(&disc_dir).unwrap();
            let disc_img = disc_dir.join("Upgrade-9.3.dsk");
            sheeppkg_v2::test_support::build_test_upgrade_disc_image(
                &disc_img,
                &[
                    HfsPlusFileSpec {
                        install_path: "/StartupScreen",
                        data_fork: b"",
                        resource_fork: &startup_rsrc,
                        file_type: *b"PICT",
                        file_creator: *b"ttxt",
                        fd_flags: 0,
                    },
                    HfsPlusFileSpec {
                        install_path: "/Applications/SampleTool",
                        data_fork: &app_df,
                        resource_fork: &app_rf,
                        file_type: *b"APPL",
                        file_creator: *b"SmT1",
                        fd_flags: 0,
                    },
                ],
            )
            .unwrap();
            let img_bytes = std::fs::read(&disc_img).unwrap();
            let cat = sheeppkg_v2::UpgradeDiscCatalog {
                schema: sheeppkg_v2::UPGRADE_DISC_SCHEMA.into(),
                disc_id: "org.sheepstation.upgrade-disc".into(),
                disc_version: "9.3.0-beta.1".into(),
                target_os_version: "9.3".into(),
                min_os_version: "9.2.2".into(),
                requires_profile: "enhanced".into(),
                requires_host_caps: vec![],
                media: sheeppkg_v2::PackageMediaDescriptor {
                    image_sha256: sheeppkg_v2::sha256_hex(&img_bytes),
                    image_size_bytes: img_bytes.len() as u64,
                    volume_name: "SheepStation Upgrade Disc".into(),
                },
                guest_tools: None,
                packages: vec![
                    sheeppkg_v2::UpgradeDiscEntry {
                        package_id: sheeppkg_v2::SHEEPSTATION_OS_PACKAGE_ID.into(),
                        version: "9.3.0-beta.1".into(),
                        kind: sheeppkg_v2::UPGRADE_KIND_OS.into(),
                        requires_profile: "enhanced".into(),
                        requires_host_caps: vec![],
                        restart_mode: crate::package_admission::RESTART_NONE.into(),
                        dependencies: vec![],
                        payloads: vec![sheeppkg_v2::PackagePayloadDescriptor {
                            source_path: "/StartupScreen".into(),
                            install_path: "/System Folder/StartupScreen".into(),
                            data_fork_sha256: sheeppkg_v2::sha256_hex(b""),
                            data_fork_bytes: 0,
                            resource_fork_sha256: sheeppkg_v2::sha256_hex(&startup_rsrc),
                            resource_fork_bytes: startup_rsrc.len() as u64,
                            finder_metadata: sheeppkg_v2::FinderMetadata {
                                file_type: "PICT".into(),
                                creator: "ttxt".into(),
                                fd_flags: 0,
                            },
                        }],
                    },
                    sheeppkg_v2::UpgradeDiscEntry {
                        package_id: "org.sheepstation.sample-tool".into(),
                        version: "1.0.0".into(),
                        kind: sheeppkg_v2::UPGRADE_KIND_APP.into(),
                        requires_profile: "enhanced".into(),
                        requires_host_caps: vec![],
                        restart_mode: crate::package_admission::RESTART_NONE.into(),
                        dependencies: vec![],
                        payloads: vec![sheeppkg_v2::PackagePayloadDescriptor {
                            source_path: "/Applications/SampleTool".into(),
                            install_path: "/Applications (Mac OS 9)/SampleTool".into(),
                            data_fork_sha256: sheeppkg_v2::sha256_hex(&app_df),
                            data_fork_bytes: app_df.len() as u64,
                            resource_fork_sha256: sheeppkg_v2::sha256_hex(&app_rf),
                            resource_fork_bytes: app_rf.len() as u64,
                            finder_metadata: sheeppkg_v2::FinderMetadata {
                                file_type: "APPL".into(),
                                creator: "SmT1".into(),
                                fd_flags: 0,
                            },
                        }],
                    },
                ],
            };
            let cat_bytes = serde_json::to_vec_pretty(&cat).unwrap();
            let cat_sha = sheeppkg_v2::sha256_hex(&cat_bytes);
            let verified = sheeppkg_v2::verify_and_pin_pinned_upgrade_disc(
                &profile,
                &vm_dir,
                &disc_img,
                &cat_bytes,
                &cat_sha,
                &sheeppkg_v2::PackageAdmissionContext::default(),
                &disc_dir.join("sealed"),
            )
            .unwrap();

            install_verified_upgrade_disc(&profile, &vm_dir, &lease, &verified, None, None)
                .unwrap();

            let screen = sheeppkg_v2::inspect_offline_payload_file(
                &disk,
                "/System Folder/StartupScreen",
            )
            .unwrap();
            assert_eq!(screen.data_fork, b"");
            assert_eq!(screen.resource_fork, startup_rsrc);
            assert_eq!(&screen.file_type, b"PICT");
            assert_eq!(&screen.creator, b"ttxt");

            let app = sheeppkg_v2::inspect_offline_payload_file(
                &disk,
                "/Applications (Mac OS 9)/SampleTool",
            )
            .unwrap();
            assert_eq!(app.data_fork, app_df);
            assert_eq!(app.resource_fork, app_rf);
            assert_eq!(
                sheeppkg_v2::detect_installed_os_version(&profile, &vm_dir).unwrap(),
                sheeppkg_v2::SheepStationOsVersion::V9_3_BETA_1
            );
        });
    }

    #[test]
    fn install_verified_upgrade_disc_installs_wallpapers_and_applies_default_prefs_only_when_untouched() {
        let dir = crate::test_support::TempDir::new("ss-pkg-upgrade-wallpapers");
        crate::vm::test_with_library_root(dir.path(), || {
            let startup_rsrc = b"PICT-beta1-splash".to_vec();
            let wp_93 = b"\xff\xd8\xff\xe0wallpaper-93".to_vec();
            let wp_classic = b"\xff\xd8\xff\xe0wallpaper-classic".to_vec();

            let disc_dir = dir.path().join("disc");
            std::fs::create_dir_all(&disc_dir).unwrap();
            let disc_img = disc_dir.join("upgrade-disc.dsk");
            crate::hfsplus_pkg_fs::test_support::write_synthetic_hfsplus_system_image_sized(
                &disc_img, 1024,
            );
            let about_bytes = b"About SheepStation OS 9.3\r";
            for (src_path, data, rsrc, ft, fc) in [
                ("/StartupScreen", b"".as_slice(), startup_rsrc.as_slice(), *b"PICT", *b"ttxt"),
                ("/SheepStation 9.3", wp_93.as_slice(), b"".as_slice(), *b"JPEG", *b"apcp"),
                ("/SheepStation 9.3 Classic", wp_classic.as_slice(), b"".as_slice(), *b"JPEG", *b"apcp"),
                ("/About SheepStation OS 9.3", about_bytes.as_slice(), b"".as_slice(), *b"TEXT", *b"ttxt"),
            ] {
                hfsplus_pkg_fs::install_file(
                    &disc_img,
                    &HfsPlusFileSpec {
                        install_path: src_path,
                        data_fork: data,
                        resource_fork: rsrc,
                        file_type: ft,
                        file_creator: fc,
                        fd_flags: 0,
                    },
                )
                .unwrap();
            }

            let disc_bytes = std::fs::read(&disc_img).unwrap();
            let cat = sheeppkg_v2::UpgradeDiscCatalog {
                schema: sheeppkg_v2::UPGRADE_DISC_SCHEMA.into(),
                disc_id: "org.sheepstation.upgrade-disc".into(),
                disc_version: "9.3.0-beta.1".into(),
                target_os_version: "9.3".into(),
                min_os_version: "9.2.2".into(),
                requires_profile: "enhanced".into(),
                requires_host_caps: vec![],
                media: sheeppkg_v2::PackageMediaDescriptor {
                    image_sha256: sheeppkg_v2::sha256_hex(&disc_bytes),
                    image_size_bytes: disc_bytes.len() as u64,
                    volume_name: "MacHD".into(),
                },
                guest_tools: None,
                packages: vec![sheeppkg_v2::UpgradeDiscEntry {
                    package_id: SHEEPSTATION_OS_PACKAGE_ID.into(),
                    version: "9.3.0-beta.1".into(),
                    kind: sheeppkg_v2::UPGRADE_KIND_OS.into(),
                    requires_profile: "enhanced".into(),
                    requires_host_caps: vec![],
                    restart_mode: crate::package_admission::RESTART_NONE.into(),
                    dependencies: vec![],
                    payloads: vec![
                        sheeppkg_v2::PackagePayloadDescriptor {
                            source_path: "/StartupScreen".into(),
                            install_path: "/System Folder/StartupScreen".into(),
                            data_fork_sha256: sheeppkg_v2::sha256_hex(b""),
                            data_fork_bytes: 0,
                            resource_fork_sha256: sheeppkg_v2::sha256_hex(&startup_rsrc),
                            resource_fork_bytes: startup_rsrc.len() as u64,
                            finder_metadata: sheeppkg_v2::FinderMetadata {
                                file_type: "PICT".into(),
                                creator: "ttxt".into(),
                                fd_flags: 0,
                            },
                        },
                        sheeppkg_v2::PackagePayloadDescriptor {
                            source_path: "/SheepStation 9.3".into(),
                            install_path: "/System Folder/Appearance/Desktop Pictures/SheepStation 9.3".into(),
                            data_fork_sha256: sheeppkg_v2::sha256_hex(&wp_93),
                            data_fork_bytes: wp_93.len() as u64,
                            resource_fork_sha256: sheeppkg_v2::sha256_hex(b""),
                            resource_fork_bytes: 0,
                            finder_metadata: sheeppkg_v2::FinderMetadata {
                                file_type: "JPEG".into(),
                                creator: "apcp".into(),
                                fd_flags: 0,
                            },
                        },
                        sheeppkg_v2::PackagePayloadDescriptor {
                            source_path: "/SheepStation 9.3 Classic".into(),
                            install_path: "/System Folder/Appearance/Desktop Pictures/SheepStation 9.3 Classic".into(),
                            data_fork_sha256: sheeppkg_v2::sha256_hex(&wp_classic),
                            data_fork_bytes: wp_classic.len() as u64,
                            resource_fork_sha256: sheeppkg_v2::sha256_hex(b""),
                            resource_fork_bytes: 0,
                            finder_metadata: sheeppkg_v2::FinderMetadata {
                                file_type: "JPEG".into(),
                                creator: "apcp".into(),
                                fd_flags: 0,
                            },
                        },
                        sheeppkg_v2::PackagePayloadDescriptor {
                            source_path: "/About SheepStation OS 9.3".into(),
                            install_path: "/System Folder/Apple Menu Items/About SheepStation OS 9.3".into(),
                            data_fork_sha256: sheeppkg_v2::sha256_hex(about_bytes),
                            data_fork_bytes: about_bytes.len() as u64,
                            resource_fork_sha256: sheeppkg_v2::sha256_hex(b""),
                            resource_fork_bytes: 0,
                            finder_metadata: sheeppkg_v2::FinderMetadata {
                                file_type: "TEXT".into(),
                                creator: "ttxt".into(),
                                fd_flags: 0,
                            },
                        },
                    ],
                }],
            };
            let cat_bytes = serde_json::to_vec_pretty(&cat).unwrap();
            let cat_sha = sheeppkg_v2::sha256_hex(&cat_bytes);

            // 1. Untouched stock disk gets both wallpapers + Desktop Pictures Prefs (without receipt entry).
            let id1 = "pkg-wp-untouched";
            let vm_dir1 = crate::vm::vm_dir_for(id1);
            std::fs::create_dir_all(&vm_dir1).unwrap();
            let disk1 = vm_dir1.join("system.dsk");
            crate::hfsplus_pkg_fs::test_support::write_synthetic_hfsplus_system_image_sized(
                &disk1, 1024,
            );
            let mut prof1 = make_profile(id1, &disk1);
            prof1.machine_capability = Some("enhanced".into());
            crate::vm::save_test_manifest(&[prof1.clone()]).unwrap();
            let lease1 = crate::vm::lock_storage(id1).unwrap();
            let verified1 = sheeppkg_v2::verify_and_pin_pinned_upgrade_disc(
                &prof1,
                &vm_dir1,
                &disc_img,
                &cat_bytes,
                &cat_sha,
                &sheeppkg_v2::PackageAdmissionContext::default(),
                &disc_dir.join("sealed-1"),
            )
            .unwrap();
            install_verified_upgrade_disc(&prof1, &vm_dir1, &lease1, &verified1, None, None)
                .unwrap();

            assert_eq!(
                sheeppkg_v2::inspect_offline_payload_file(
                    &disk1,
                    "/System Folder/Appearance/Desktop Pictures/SheepStation 9.3",
                )
                .unwrap()
                .data_fork,
                wp_93
            );
            assert_eq!(
                sheeppkg_v2::inspect_offline_payload_file(
                    &disk1,
                    "/System Folder/Appearance/Desktop Pictures/SheepStation 9.3 Classic",
                )
                .unwrap()
                .data_fork,
                wp_classic
            );
            let about = sheeppkg_v2::inspect_offline_payload_file(
                &disk1,
                "/System Folder/Apple Menu Items/About SheepStation OS 9.3",
            )
            .unwrap();
            assert_eq!(about.data_fork, about_bytes);
            assert_eq!(&about.file_type, b"TEXT");
            assert_eq!(&about.creator, b"ttxt");
            let dpp = sheeppkg_v2::inspect_offline_payload_file(
                &disk1,
                "/System Folder/Preferences/Desktop Pictures Prefs",
            )
            .unwrap();
            assert_eq!(&dpp.file_type, b"PREF");
            assert_eq!(&dpp.creator, b"dkpx");
            assert!(!dpp.resource_fork.is_empty());

            let os_receipt = load_installed_receipt(&vm_dir1, SHEEPSTATION_OS_PACKAGE_ID)
                .unwrap()
                .unwrap();
            assert!(!os_receipt
                .payloads
                .iter()
                .any(|p| p.install_path.contains("Desktop Pictures Prefs")));
            assert_eq!(os_receipt.payloads.len(), 4);
        });
    }
}
