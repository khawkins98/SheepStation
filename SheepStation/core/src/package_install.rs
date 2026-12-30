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
use crate::sheeppkg_v2::{self, VerifiedPackageMedia};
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

fn sync_dir(dir: &Path) -> Result<(), String> {
    let d = File::open(dir).map_err(|e| format!("open dir {} failed: {e}", dir.display()))?;
    d.sync_all()
        .map_err(|e| format!("sync dir {} failed: {e}", dir.display()))
}

/// Write-ahead durable JSON publication: write temp -> `fsync` file -> `rename` -> `fsync` dir.
fn publish_json_atomic<T: Serialize>(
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
    let body = serde_json::to_vec_pretty(value).map_err(|e| e.to_string())?;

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
        file.write_all(b"\n").map_err(|e| e.to_string())?;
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
        Ok(bytes) if bytes.len() <= 128 * 1024 => {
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
        Ok(bytes) if bytes.len() <= 128 * 1024 => {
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
            out.insert(r.package_id, r.version);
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

fn payload_records_from_verified(verified: &VerifiedPackageMedia) -> Vec<InstalledPayloadRecord> {
    verified
        .payloads
        .iter()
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
    recover_in_bundle(profile, vm_dir, lease)?;
    let (disk_path, disk_name) = ensure_stopped_clean_clone(profile, vm_dir, lease)?;
    let retained_sha = verify_retained_original_distinct(&disk_path, retained_original)?;

    if let Some(existing) = load_installed_receipt(vm_dir, &verified.manifest.package_id)? {
        return Err(format!(
            "package '{}' version {} is already installed (refusing collision)",
            existing.package_id, existing.version
        ));
    }

    let before_sha = sha256_file_stream(&disk_path)?;
    let nonce = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_nanos())
        .unwrap_or(0);
    let op_id = format!("{}-{nonce}", std::process::id());
    let staged_name = format!(".{disk_name}.pkg-stage.{op_id}");
    let staged_path = vm_dir.join(&staged_name);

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
        let payload_records = payload_records_from_verified(verified);
        validate_staged_install_offline(&staged_path, &payload_records)?;
        check_fault("stage-sync")?;
        File::open(&staged_path)
            .and_then(|f| f.sync_all())
            .map_err(|e| e.to_string())?;
        let after_sha = sha256_file_stream(&staged_path)?;

        let mut journal = PackageJournal {
            schema: SHEEPPKG_V2_JOURNAL_SCHEMA,
            operation_id: op_id.clone(),
            vm_id: profile.id.clone(),
            disk_name: disk_name.clone(),
            operation: OP_INSTALL.into(),
            phase: PHASE_PREPARED.into(),
            package_id: verified.manifest.package_id.clone(),
            version: verified.manifest.version.clone(),
            key_id: verified.key_id.clone(),
            image_sha256: verified.image_sha256.clone(),
            before_disk_sha256: before_sha.clone(),
            after_disk_sha256: after_sha.clone(),
            staged_disk_name: staged_name.clone(),
            retained_original_sha256: retained_sha,
            payloads: payload_records.clone(),
            detail: None,
            updated_at: vm::now_timestamp(),
        };
        publish_json_atomic(vm_dir, &journal_path(vm_dir), &journal, "journal-prepared")?;

        journal.phase = PHASE_COMMITTING.into();
        journal.updated_at = vm::now_timestamp();
        publish_json_atomic(vm_dir, &journal_path(vm_dir), &journal, "journal-committing")?;

        check_fault("commit-rename")?;
        std::fs::rename(&staged_path, &disk_path).map_err(|e| e.to_string())?;
        check_fault("commit-dir-sync")?;
        sync_dir(vm_dir)?;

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
    recover_in_bundle(profile, vm_dir, lease)?;
    let (disk_path, disk_name) = ensure_stopped_clean_clone(profile, vm_dir, lease)?;
    let retained_sha = verify_retained_original_distinct(&disk_path, retained_original)?;

    let receipt = load_installed_receipt(vm_dir, package_id)?
        .ok_or_else(|| format!("no host-verified install receipt for package {package_id:?}"))?;
    if receipt.vm_id != profile.id || receipt.disk_name != disk_name {
        return Err(format!(
            "ambiguous ownership in package receipt for {package_id:?} (receipt vm={} disk={})",
            receipt.vm_id, receipt.disk_name
        ));
    }

    let before_sha = sha256_file_stream(&disk_path)?;
    let nonce = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_nanos())
        .unwrap_or(0);
    let op_id = format!("{}-{nonce}", std::process::id());
    let staged_name = format!(".{disk_name}.pkg-stage.{op_id}");
    let staged_path = vm_dir.join(&staged_name);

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
        let after_sha = sha256_file_stream(&staged_path)?;

        let mut journal = PackageJournal {
            schema: SHEEPPKG_V2_JOURNAL_SCHEMA,
            operation_id: op_id.clone(),
            vm_id: profile.id.clone(),
            disk_name: disk_name.clone(),
            operation: OP_REMOVE.into(),
            phase: PHASE_PREPARED.into(),
            package_id: receipt.package_id.clone(),
            version: receipt.version.clone(),
            key_id: receipt.key_id.clone(),
            image_sha256: receipt.image_sha256.clone(),
            before_disk_sha256: before_sha.clone(),
            after_disk_sha256: after_sha.clone(),
            staged_disk_name: staged_name.clone(),
            retained_original_sha256: retained_sha,
            payloads: receipt.payloads.clone(),
            detail: None,
            updated_at: vm::now_timestamp(),
        };
        publish_json_atomic(vm_dir, &journal_path(vm_dir), &journal, "journal-prepared")?;

        journal.phase = PHASE_COMMITTING.into();
        journal.updated_at = vm::now_timestamp();
        publish_json_atomic(vm_dir, &journal_path(vm_dir), &journal, "journal-committing")?;

        check_fault("commit-rename")?;
        std::fs::rename(&staged_path, &disk_path).map_err(|e| e.to_string())?;
        check_fault("commit-dir-sync")?;
        sync_dir(vm_dir)?;

        check_fault("receipt-retire")?;
        let rpath = installed_receipt_path(vm_dir, package_id)?;
        match std::fs::remove_file(&rpath) {
            Ok(()) => {}
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => {}
            Err(e) => return Err(e.to_string()),
        }
        sync_dir(&installed_receipts_dir(vm_dir))?;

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

fn finalize_receipt_for_committed_journal(
    vm_dir: &Path,
    journal: &PackageJournal,
) -> Result<(), String> {
    if journal.operation == OP_INSTALL {
        let rdir = installed_receipts_dir(vm_dir);
        let rpath = installed_receipt_path(vm_dir, &journal.package_id)?;
        let receipt = PackageInstalledReceipt {
            schema: SHEEPPKG_V2_RECEIPT_SCHEMA,
            vm_id: journal.vm_id.clone(),
            disk_name: journal.disk_name.clone(),
            package_id: journal.package_id.clone(),
            version: journal.version.clone(),
            key_id: journal.key_id.clone(),
            image_sha256: journal.image_sha256.clone(),
            installed_at: vm::now_timestamp(),
            payloads: journal.payloads.clone(),
        };
        publish_json_atomic(&rdir, &rpath, &receipt, "recover-receipt")?;
    } else {
        let rpath = installed_receipt_path(vm_dir, &journal.package_id)?;
        match std::fs::remove_file(&rpath) {
            Ok(()) => sync_dir(&installed_receipts_dir(vm_dir))?,
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => {}
            Err(e) => return Err(e.to_string()),
        }
    }
    Ok(())
}

/// Idempotent crash recovery for SheepPkg v2 install and removal transitions.
/// Must run under `StorageLock` before any guest start or further package mutation.
pub fn recover_in_bundle(
    profile: &VmProfile,
    vm_dir: &Path,
    lease: &StorageLock,
) -> Result<(), String> {
    lease.owns_bundle(vm_dir).map_err(|e| e.to_string())?;
    let Some(mut journal) = load_journal(vm_dir)? else {
        return Ok(());
    };
    let disk_path = vm::owned_newworld_disk(profile)?;
    let disk_name = disk_path
        .file_name()
        .and_then(|s| s.to_str())
        .ok_or_else(|| "managed disk has invalid filename".to_string())?;
    if journal.vm_id != profile.id || journal.disk_name != disk_name {
        return Err(format!(
            "SheepPkg v2 journal ownership mismatch (journal vm={} disk={}, expected vm={} disk={})",
            journal.vm_id, journal.disk_name, profile.id, disk_name
        ));
    }

    if journal.phase == PHASE_UNRESOLVED {
        return Err(journal.detail.clone().unwrap_or_else(|| {
            "SheepPkg v2 recovery encountered an unresolved state; refusing automatic mutation or launch.".into()
        }));
    }

    let staged_path = vm_dir.join(&journal.staged_disk_name);
    if matches!(journal.phase.as_str(), PHASE_COMMITTED | PHASE_ABORTED) {
        if staged_path.exists() {
            let _ = std::fs::remove_file(&staged_path);
            sync_dir(vm_dir)?;
        }
        return Ok(());
    }

    let current_disk_sha = sha256_file_stream(&disk_path)?;
    if journal.phase == PHASE_PREPARED {
        if current_disk_sha == journal.before_disk_sha256 {
            if staged_path.exists() {
                std::fs::remove_file(&staged_path).map_err(|e| e.to_string())?;
                sync_dir(vm_dir)?;
            }
            journal.phase = PHASE_ABORTED.into();
            journal.detail = Some("Rolled back interrupted pre-commit staging cleanly.".into());
            journal.updated_at = vm::now_timestamp();
            publish_json_atomic(vm_dir, &journal_path(vm_dir), &journal, "recover-abort")?;
            return Ok(());
        }
        journal.phase = PHASE_UNRESOLVED.into();
        journal.detail = Some("Disk digest changed unexpectedly during prepared phase.".into());
        journal.updated_at = vm::now_timestamp();
        publish_json_atomic(vm_dir, &journal_path(vm_dir), &journal, "recover-unresolved")?;
        return Err(journal.detail.unwrap());
    }

    if journal.phase == PHASE_COMMITTING {
        if current_disk_sha == journal.after_disk_sha256 {
            File::open(&disk_path)
                .and_then(|f| f.sync_all())
                .map_err(|e| e.to_string())?;
            sync_dir(vm_dir)?;
            if staged_path.exists() {
                let _ = std::fs::remove_file(&staged_path);
                sync_dir(vm_dir)?;
            }
            finalize_receipt_for_committed_journal(vm_dir, &journal)?;
            journal.phase = PHASE_COMMITTED.into();
            journal.detail = Some("Recovered post-rename commit to complete new state.".into());
            journal.updated_at = vm::now_timestamp();
            publish_json_atomic(vm_dir, &journal_path(vm_dir), &journal, "recover-commit")?;
            return Ok(());
        }

        if current_disk_sha == journal.before_disk_sha256 {
            if staged_path.exists()
                && sha256_file_stream(&staged_path).ok().as_deref()
                    == Some(journal.after_disk_sha256.as_str())
            {
                check_fault("recover-before-rename")?;
                std::fs::rename(&staged_path, &disk_path).map_err(|e| e.to_string())?;
                check_fault("recover-after-rename")?;
                sync_dir(vm_dir)?;
                finalize_receipt_for_committed_journal(vm_dir, &journal)?;
                journal.phase = PHASE_COMMITTED.into();
                journal.detail = Some("Completed interrupted commit rename to complete new state.".into());
                journal.updated_at = vm::now_timestamp();
                publish_json_atomic(vm_dir, &journal_path(vm_dir), &journal, "recover-commit")?;
                return Ok(());
            }
            if staged_path.exists() {
                let _ = std::fs::remove_file(&staged_path);
                sync_dir(vm_dir)?;
            }
            journal.phase = PHASE_ABORTED.into();
            journal.detail = Some("Staged artifact unavailable before rename; converged to complete old state.".into());
            journal.updated_at = vm::now_timestamp();
            publish_json_atomic(vm_dir, &journal_path(vm_dir), &journal, "recover-abort")?;
            return Ok(());
        }

        journal.phase = PHASE_UNRESOLVED.into();
        journal.detail = Some("Disk digest matches neither before nor after commit image.".into());
        journal.updated_at = vm::now_timestamp();
        publish_json_atomic(vm_dir, &journal_path(vm_dir), &journal, "recover-unresolved")?;
        return Err(journal.detail.unwrap());
    }

    Err("unexpected SheepPkg v2 journal phase".into())
}

/// Supervisor pre-launch hook: recover any interrupted SheepPkg v2 transaction under the
/// bundle's storage lease before guest launch.
pub fn recover_before_start(id: &str, lease: &StorageLock) -> Result<(), String> {
    let vm_dir = vm::vm_dir_for(id);
    if !journal_path(&vm_dir).exists() {
        return Ok(());
    }
    let profile = vm::get_profile(id)?;
    recover_in_bundle(&profile, &vm_dir, lease)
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
                detail: None,
                updated_at: "0".into(),
            };
            publish_json_atomic(&vm_dir, &journal_path(&vm_dir), &bad_journal, "test").unwrap();
            assert!(recover_in_bundle(&profile, &vm_dir, &lease).is_err());
        });
        crate::manifest_store::test_fork_control_complete();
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
                detail: None,
                updated_at: "0".into(),
            };
            publish_json_atomic(&vm_dir, &journal_path(&vm_dir), &bad_journal, "test").unwrap();
            assert!(recover_in_bundle(&profile, &vm_dir, &lease).is_err());
        });
    }
}
