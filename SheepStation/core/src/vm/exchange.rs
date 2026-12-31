use super::*;

/// The copy that an earlier version may have left under its temporary name.
fn leftover_exchange_disk(vm_dir: &Path) -> Option<PathBuf> {
    let leftover = vm_dir.join(".exchange.dsk.previous");
    fs::symlink_metadata(&leftover)
        .is_ok_and(|meta| meta.is_file())
        .then_some(leftover)
}

/// Settle a copy that an earlier version left under its temporary name.
///
/// Imports used to rename `exchange.dsk` to `.exchange.dsk.previous` before moving the new image
/// into place. Stopping between the two hid the only copy. Stopping just after them left an
/// outdated one. Once another disk is in place, nothing tells these apart, so a leftover is never
/// deleted: it goes back if the disk is missing, and otherwise gets a visible name. Imports now
/// replace the disk in one rename and never create this file. The caller must hold the storage
/// lock. A disk already in place is never replaced.
///
/// A leftover that cannot be read may be the only copy, and the error may pass. So it stays where
/// it is and the caller gets the error, unless `creating` says the user asked for a new disk.
fn settle_leftover_exchange_disk(vm_dir: &Path, creating: bool) -> Result<(), String> {
    let Some(leftover) = leftover_exchange_disk(vm_dir) else {
        return Ok(());
    };
    let disk = vm_dir.join("exchange.dsk");
    let readable = inspect_exchange_disk(&leftover);
    let target = if is_missing(&disk) && (readable.is_ok() || !creating) {
        readable.map_err(|e| {
            format!("Could not read the Exchange Disk left by an interrupted import: {e}")
        })?;
        disk
    } else {
        (1..1000)
            .map(|n| match n {
                1 => vm_dir.join("exchange-earlier-copy.dsk"),
                n => vm_dir.join(format!("exchange-earlier-copy-{n}.dsk")),
            })
            .find(|path| is_missing(path))
            .ok_or("Too many earlier copies of the Exchange Disk are in this Mac's folder.")?
    };
    fs::rename(&leftover, &target).map_err(|e| {
        format!("Could not recover the Exchange Disk from an interrupted import: {e}")
    })
}

/// Only "not found" counts. Any other error may hide a disk that is really there.
fn is_missing(path: &Path) -> bool {
    fs::symlink_metadata(path).is_err_and(|e| e.kind() == std::io::ErrorKind::NotFound)
}

/// Replace the managed disk with a verified staged image. `rename` swaps the directory entry in
/// one step, so an interruption leaves either the old disk or the new one, never neither.
fn publish_staged_exchange_disk(staged: &Path, disk: &Path) -> Result<(), String> {
    fs::File::open(staged)
        .and_then(|file| file.sync_all())
        .map_err(|e| format!("Could not make the imported Exchange Disk durable: {e}"))?;
    fs::rename(staged, disk)
        .map_err(|e| format!("Could not publish the imported Exchange Disk: {e}"))?;
    if let Some(parent) = disk.parent() {
        let _ = fs::File::open(parent).and_then(|dir| dir.sync_all());
    }
    Ok(())
}

/// The caller must hold the storage lock.
pub(super) fn exchange_disk_for_host_access(id: &str) -> Result<PathBuf, String> {
    settle_leftover_exchange_disk(&vm_dir_for(id), false)?;
    let profile = get_profile(id)?;
    if profile.exchange_disk_kind.as_deref() == Some(REMOVABLE_KIND_IMPORTED) {
        return Err("Host file import/export is available only for the generated Exchange Disk; imported removable images keep their own filesystem and metadata.".to_string());
    }
    let path = profile
        .exchange_disk
        .as_deref()
        .ok_or("Connect this Mac's managed Exchange Disk before transferring files.")?;
    let disk = PathBuf::from(path);
    let info = inspect_exchange_disk(&disk)?;
    if info.kind != "apm-hfsplus-ata" {
        return Err(
            "This Exchange Disk uses Classic HFS from an earlier version and cannot be accessed from the host. Disconnect and remove exchange.dsk to create a native HFS+ Exchange Disk, or copy files inside the Mac."
                .to_string(),
        );
    }
    Ok(disk)
}

pub(super) fn validate_exchange_name(name: &str) -> Result<(), String> {
    if name.is_empty()
        || name.len() > 31
        || !name.is_ascii()
        || name.contains([':', '/', '\\'])
        || name == "."
        || name == ".."
    {
        return Err(
            "The first Exchange Disk contract supports a 1-31 character ASCII root filename without ':', '/', or '\\'."
                .to_string(),
        );
    }
    Ok(())
}

pub(super) fn require_exchange_ditto() -> Result<&'static Path, String> {
    if !cfg!(target_os = "macos") {
        return Err(
            "Host-side Exchange Disk file transfer requires macOS native HFS+ and ditto."
                .to_string(),
        );
    }
    crate::volumes::require_host_hfs_tools()?;
    let ditto = Path::new("/usr/bin/ditto");
    if !ditto.is_file() {
        return Err(
            "The macOS metadata-preserving copy helper is missing (/usr/bin/ditto).".to_string(),
        );
    }
    Ok(ditto)
}

pub(super) fn ditto_copy_file(
    ditto: &Path,
    source: &Path,
    destination: &Path,
    action: &str,
) -> Result<(), String> {
    let output = std::process::Command::new(ditto)
        .args(["--rsrc", "--extattr"])
        .arg(source)
        .arg(destination)
        .output()
        .map_err(|e| format!("Could not run {}: {}", ditto.display(), e))?;
    if output.status.success() {
        return Ok(());
    }
    let detail = format!(
        "{}{}",
        String::from_utf8_lossy(&output.stdout),
        String::from_utf8_lossy(&output.stderr)
    )
    .trim()
    .to_string();
    Err(if detail.is_empty() {
        format!("{}.", action)
    } else {
        format!("{}: {}", action, detail)
    })
}

// Inspiration: pappadf's Granny Smith #416 and draft #511 (a13be00a96)
// highlighted files that look empty when only the data fork is counted.
// SheepStation #44 prompted this independent read-back check before publication.
// Keep the transfer receipt's public bytes and SHA-256 scoped to the data fork.
#[derive(Debug, PartialEq, Eq)]
pub(super) struct ExchangeFileIdentity {
    bytes: u64,
    sha256: String,
    resource_sha256: Option<String>,
    type_creator: [u8; 8],
}

pub(super) fn exchange_file_identity(path: &Path) -> Result<ExchangeFileIdentity, String> {
    let meta = fs::symlink_metadata(path).map_err(|e| e.to_string())?;
    if !meta.is_file() {
        return Err("Exchange Disk verification requires a regular file.".to_string());
    }
    let file = fs::File::open(path).map_err(|e| e.to_string())?;
    // The best-effort capacity estimate treats every metadata error as zero.
    // Verification must fail closed if either fork cannot be inspected.
    let resource_bytes = crate::volumes::resource_fork_len_from_file(&file)?;
    let resource_sha256 = if resource_bytes == 0 {
        None
    } else {
        Some(disk_sha256(&path.join("..namedfork/rsrc"))?)
    };
    Ok(ExchangeFileIdentity {
        bytes: meta.len(),
        sha256: disk_sha256(path)?,
        resource_sha256,
        type_creator: crate::volumes::finder_type_creator(&file)?,
    })
}

pub fn import_exchange_file(id: &str, source_path: &Path) -> Result<ExchangeTransfer, String> {
    import_exchange_with_copy(id, source_path, ditto_copy_file)
}

pub(super) fn import_exchange_with_copy(
    id: &str,
    source_path: &Path,
    copy: impl FnOnce(&Path, &Path, &Path, &str) -> Result<(), String>,
) -> Result<ExchangeTransfer, String> {
    let _storage_lock = lock_storage(id)?;
    let disk = exchange_disk_for_host_access(id)?;
    let ditto = require_exchange_ditto()?;
    let source = source_path
        .canonicalize()
        .map_err(|e| format!("Could not resolve the import file: {}", e))?;
    if !source.is_file() {
        return Err("Choose one regular file to import.".to_string());
    }
    let name = source
        .file_name()
        .and_then(|value| value.to_str())
        .ok_or("The import filename is not valid UTF-8.")?;
    validate_exchange_name(name)?;
    let bytes = fs::metadata(&source).map_err(|e| e.to_string())?.len();
    crate::volumes::check_host_file_forks(&source)?;
    let total_bytes = bytes.saturating_add(crate::volumes::resource_fork_len(&source));
    if total_bytes >= EXCHANGE_DISK_BYTES.saturating_sub(4 * 1024 * 1024) {
        return Err("The file is too large for the managed 256 MiB Exchange Disk.".to_string());
    }
    let expected = exchange_file_identity(&source)?;
    let vm_dir = vm_dir_for(id);
    let staged = vm_dir.join(".exchange.dsk.importing");
    // Reconcile any retained Exchange mount before touching `.exchange.dsk.importing` or
    // attaching again so a prior crash or failed detach cannot orphan a live macOS device.
    crate::volumes::reconcile_native_recovery(&vm_dir, &disk)?;
    crate::volumes::reconcile_native_recovery(&vm_dir, &staged)?;
    let _ = fs::remove_file(&staged);

    let available = available_space(&vm_dir)?;
    if available < EXCHANGE_DISK_BYTES.saturating_add(EXCHANGE_DISK_HEADROOM_BYTES) {
        return Err(
            "Import needs capacity for a staged Exchange Disk plus 0.25 GiB safety headroom."
                .to_string(),
        );
    }
    copy_or_clone(&disk, &staged, true)?;

    let _build_lock = crate::media_ops::NativeBuildLock::acquire()?;
    let mut home = crate::volumes::HfsHome::create(vm_dir.join(".exchange-hfs-home"))?;
    let verify = home.path().join("verify-output");
    let mounted_result = (|| -> Result<(), String> {
        crate::volumes::hfs_mount(&staged, home.path())?;
        let mounted_target = home.path().join("volume").join(name);
        if fs::symlink_metadata(&mounted_target).is_ok_and(|meta| meta.is_dir()) {
            return Err(format!(
                "A folder named '{}' already exists on the Exchange Disk.",
                name
            ));
        }
        copy(ditto, &source, &mounted_target, "Could not import the file")?;
        crate::volumes::hfs_get_path(name, &verify, home.path())?;
        if exchange_file_identity(&verify)? != expected {
            return Err(
                "The staged Exchange Disk failed verification of the file forks or Finder type and creator. The prior disk remains active."
                    .to_string(),
            );
        }
        Ok(())
    })();
    let _ = fs::remove_file(&verify);
    let detached = crate::volumes::hfs_unmount(home.path());
    if detached.is_err() {
        home.retain_recovery();
    }
    if let Err(error) = detached.and(mounted_result) {
        // Keep staged backing intact if macOS failed to detach so recovery state stays valid.
        if !home.path().join("mount.json").exists() {
            let _ = fs::remove_file(&staged);
        }
        return Err(error);
    }

    if let Err(error) = publish_staged_exchange_disk(&staged, &disk) {
        let _ = fs::remove_file(&staged);
        return Err(error);
    }
    Ok(ExchangeTransfer {
        guest_name: name.to_string(),
        host_path: source.to_string_lossy().into_owned(),
        bytes: expected.bytes,
        sha256: expected.sha256,
    })
}

pub fn export_exchange_file(
    id: &str,
    guest_name: &str,
    destination_dir: &Path,
) -> Result<ExchangeTransfer, String> {
    let _storage_lock = lock_storage(id)?;
    validate_exchange_name(guest_name)?;
    let disk = exchange_disk_for_host_access(id)?;
    let _ditto = require_exchange_ditto()?;
    let destination_dir = destination_dir
        .canonicalize()
        .map_err(|e| format!("Could not resolve the export folder: {}", e))?;
    if !destination_dir.is_dir() {
        return Err("Choose an existing export folder.".to_string());
    }
    let destination = destination_dir.join(guest_name);
    if destination.exists() {
        return Err(format!(
            "{} already exists; choose another folder or move the existing file.",
            destination.display()
        ));
    }
    let staged = destination_dir.join(format!(".{}.exporting", guest_name));
    if staged.exists() {
        return Err(format!(
            "An interrupted export staging file already exists: {}",
            staged.display()
        ));
    }
    let vm_dir = vm_dir_for(id);
    // Reconcile any retained Exchange mount before attaching the live disk again, so an
    // interrupted export or import cannot leave two native mounts racing on `exchange.dsk`.
    crate::volumes::reconcile_native_recovery(&vm_dir, &disk)?;
    crate::volumes::reconcile_native_recovery(&vm_dir, &vm_dir.join(".exchange.dsk.importing"))?;
    let _build_lock = crate::media_ops::NativeBuildLock::acquire()?;
    let mut home = crate::volumes::HfsHome::create(vm_dir.join(".exchange-hfs-home"))?;
    let copied = (|| -> Result<(), String> {
        crate::volumes::hfs_mount(&disk, home.path())?;
        crate::volumes::hfs_get_path(guest_name, &staged, home.path())
    })();
    let detached = crate::volumes::hfs_unmount(home.path());
    if detached.is_err() {
        // Preserve `.exchange-hfs-home-*` (`mount.json`) intact so launch stays blocked
        // until the exact device is reconciled.
        home.retain_recovery();
    }
    if let Err(error) = detached.and(copied) {
        if fs::symlink_metadata(&staged).is_ok_and(|meta| meta.is_dir()) {
            let _ = fs::remove_dir_all(&staged);
        } else {
            let _ = fs::remove_file(&staged);
        }
        return Err(error);
    }
    let meta = match fs::symlink_metadata(&staged) {
        Ok(meta) => meta,
        Err(e) => {
            return Err(format!("Could not export '{}': {}", guest_name, e));
        }
    };
    if !meta.is_file() {
        if meta.is_dir() {
            let _ = fs::remove_dir_all(&staged);
        } else {
            let _ = fs::remove_file(&staged);
        }
        return Err(format!(
            "Could not export '{}': choose one regular file rather than a folder.",
            guest_name
        ));
    }
    let bytes = meta.len();
    let sha256 = disk_sha256(&staged)?;
    if let Err(e) = fs::rename(&staged, &destination) {
        let _ = fs::remove_file(&staged);
        return Err(format!("Could not publish the exported file: {}", e));
    }
    Ok(ExchangeTransfer {
        guest_name: guest_name.to_string(),
        host_path: destination.to_string_lossy().into_owned(),
        bytes,
        sha256,
    })
}

pub fn exchange_disk_plan(id: &str) -> Result<ExchangeDiskPlan, String> {
    let profile = get_profile(id)?;
    if let Some(reason) = profile.removable_device_topology_reason() {
        return Err(reason);
    }
    if !profile.is_installed_newworld() {
        return Err(
            "Managed Exchange Disk requires a verified installed NewWorld Mac.".to_string(),
        );
    }
    if profile.runtime_optical_media.is_some() {
        return Err(
            "Eject the retained runtime disc before attaching an Exchange Disk; both use device 1."
                .to_string(),
        );
    }
    if let Some(path) = profile.exchange_disk.as_deref() {
        let info = inspect_exchange_disk(Path::new(path))?;
        return Ok(ExchangeDiskPlan {
            logical_bytes: info.size,
            available_bytes: available_space(&vm_dir_for(id))?,
            safety_headroom_bytes: EXCHANGE_DISK_HEADROOM_BYTES,
            can_complete_safely: true,
            disk_name: Path::new(path)
                .file_name()
                .unwrap_or_default()
                .to_string_lossy()
                .into_owned(),
            volume: info.volume,
        });
    }
    let mut reusable = vm_dir_for(id).join("exchange.dsk");
    // Creation puts a usable leftover back first, so it needs no new space either.
    if is_missing(&reusable) {
        if let Some(leftover) = leftover_exchange_disk(&vm_dir_for(id))
            .filter(|path| inspect_exchange_disk(path).is_ok())
        {
            reusable = leftover;
        }
    }
    if reusable.is_file() {
        let info = inspect_exchange_disk(&reusable)?;
        return Ok(ExchangeDiskPlan {
            logical_bytes: info.size,
            available_bytes: available_space(&vm_dir_for(id))?,
            safety_headroom_bytes: EXCHANGE_DISK_HEADROOM_BYTES,
            can_complete_safely: true,
            disk_name: "exchange.dsk".to_string(),
            volume: info.volume,
        });
    }
    let available = available_space(&vm_dir_for(id))?;
    Ok(ExchangeDiskPlan {
        logical_bytes: EXCHANGE_DISK_BYTES,
        available_bytes: available,
        safety_headroom_bytes: EXCHANGE_DISK_HEADROOM_BYTES,
        can_complete_safely: available
            >= EXCHANGE_DISK_BYTES.saturating_add(EXCHANGE_DISK_HEADROOM_BYTES),
        disk_name: "exchange.dsk".to_string(),
        volume: "NewSheep Exchange".to_string(),
    })
}

pub(super) fn pending_removable_import_path(id: &str) -> PathBuf {
    vm_dir_for(id).join(".removable-import.json")
}

pub(super) fn sync_vm_directory(id: &str, boundary: &str) -> Result<(), String> {
    #[cfg(any(test, feature = "test-support"))]
    {
        let mut state = TEST_DIRECTORY_SYNC_CALL.lock().unwrap();
        state.0 += 1;
        if state.1 == Some(state.0) {
            return Err(format!(
                "injected directory sync failure after {}",
                boundary
            ));
        }
    }
    fs::File::open(vm_dir_for(id))
        .and_then(|dir| dir.sync_all())
        .map_err(|e| format!("Could not make {} durable: {}", boundary, e))
}

pub(super) fn write_pending_removable_import(
    id: &str,
    provenance: &SystemDiskImport,
) -> Result<(), String> {
    let pending = pending_removable_import_path(id);
    let staged = vm_dir_for(id).join(".removable-import.json.writing");
    // A crash before the sidecar rename leaves only this non-authoritative scratch file. The VM
    // storage lock makes it safe to discard before publishing a fresh, fully synced record.
    let _ = fs::remove_file(&staged);
    let data = serde_json::to_vec_pretty(&PendingRemovableImport {
        provenance: provenance.clone(),
    })
    .map_err(|e| format!("Could not encode removable-import recovery state: {}", e))?;
    let result = (|| {
        let mut file = OpenOptions::new()
            .create_new(true)
            .write(true)
            .open(&staged)
            .map_err(|e| format!("Could not create removable-import recovery state: {}", e))?;
        file.write_all(&data)
            .map_err(|e| format!("Could not write removable-import recovery state: {}", e))?;
        file.sync_all()
            .map_err(|e| format!("Could not sync removable-import recovery state: {}", e))?;
        fs::rename(&staged, &pending)
            .map_err(|e| format!("Could not publish removable-import recovery state: {}", e))?;
        sync_vm_directory(id, "removable-import recovery state")?;
        Ok(())
    })();
    if result.is_err() {
        let _ = fs::remove_file(&staged);
    }
    result
}

pub(super) fn recover_pending_removable_import(id: &str) -> Result<bool, String> {
    let pending = pending_removable_import_path(id);
    if !pending.is_file() {
        return Ok(false);
    }
    let record: PendingRemovableImport = serde_json::from_slice(
        &fs::read(&pending)
            .map_err(|e| format!("Could not read interrupted removable import: {}", e))?,
    )
    .map_err(|e| format!("Could not decode interrupted removable import: {}", e))?;
    let destination = vm_dir_for(id).join("removable.dsk");
    let profile = get_profile(id)?;
    let manifest_matches = profile.exchange_disk_kind.as_deref() == Some(REMOVABLE_KIND_IMPORTED)
        && profile
            .exchange_disk_import
            .as_ref()
            .map(|value| &value.source_sha256)
            == Some(&record.provenance.source_sha256);
    if manifest_matches {
        // Manifest commit transfers ownership to the guest. A leftover marker is stale bookkeeping,
        // so never compare the disk with its original source SHA after this point: legitimate guest
        // writes make that hash differ. Validate only owned path/media/writability, clear the marker,
        // and let the normal reconnect path handle an intentionally detached disk.
        inspect_exchange_disk(&destination)?;
        OpenOptions::new()
            .read(true)
            .write(true)
            .open(&destination)
            .map_err(|e| format!("The retained managed removable disk is not writable: {}", e))?;
        fs::remove_file(&pending).map_err(|e| {
            format!(
                "Could not clear completed removable-import recovery state: {}",
                e
            )
        })?;
        return Ok(profile.exchange_disk.as_deref().map(Path::new) == Some(destination.as_path()));
    }
    if profile.exchange_disk.is_some() || profile.runtime_optical_media.is_some() {
        return Err("An interrupted removable import cannot be recovered while other device-1 media is attached.".to_string());
    }
    let staged = vm_dir_for(id).join(".removable.dsk.importing");
    if !destination.exists() && staged.is_file() {
        verify_pending_removable_copy(&staged, &record.provenance)?;
        fs::rename(&staged, &destination)
            .map_err(|e| format!("Could not recover the verified removable disk: {}", e))?;
        sync_vm_directory(id, "recovered removable disk publication")?;
    }
    if !destination.exists() {
        fs::remove_file(&pending).map_err(|e| {
            format!("The interrupted import has no managed copy, and its recovery marker could not be cleared: {}", e)
        })?;
        return Err("The interrupted removable import had no managed copy; its recovery state was cleared, so the import can be retried.".to_string());
    }
    verify_pending_removable_copy(&destination, &record.provenance)?;
    set_removable_disk(
        id,
        Some(destination),
        REMOVABLE_KIND_IMPORTED,
        Some(record.provenance),
    )?;
    fs::remove_file(&pending).map_err(|e| {
        format!(
            "Recovered the removable disk but could not clear its recovery state: {}",
            e
        )
    })?;
    Ok(true)
}

pub(super) fn verify_pending_removable_copy(
    path: &Path,
    provenance: &SystemDiskImport,
) -> Result<(), String> {
    let metadata = fs::metadata(path).map_err(|e| {
        format!(
            "The interrupted removable import is missing its managed copy: {}",
            e
        )
    })?;
    if metadata.len() != provenance.logical_bytes || disk_sha256(path)? != provenance.source_sha256
    {
        return Err("The managed copy from an interrupted removable import no longer matches its verified recovery record.".to_string());
    }
    inspect_exchange_disk(path)?;
    OpenOptions::new()
        .read(true)
        .write(true)
        .open(path)
        .map_err(|e| {
            format!(
                "The recovered managed removable disk is not writable: {}",
                e
            )
        })?;
    Ok(())
}

pub(super) fn removable_disk_import_plan_unlocked(
    id: &str,
    source_path: &str,
) -> Result<ImportPlan, String> {
    if recover_pending_removable_import(id)? {
        return Err("SheepStation recovered a previously interrupted removable-disk import. The verified managed copy is attached; review it before importing anything else.".to_string());
    }
    let profile = get_profile(id)?;
    if let Some(reason) = profile.removable_device_topology_reason() {
        return Err(reason);
    }
    if !profile.is_installed_newworld() {
        return Err("Removable disk images require a verified installed NewWorld Mac.".to_string());
    }
    if profile.runtime_optical_media.is_some() || profile.exchange_disk.is_some() {
        return Err(
            "Disconnect the current device-1 media before importing a removable disk image."
                .to_string(),
        );
    }
    let source = PathBuf::from(source_path)
        .canonicalize()
        .map_err(|e| format!("Could not resolve the removable disk image: {}", e))?;
    let vm_dir = vm_dir_for(id);
    if vm_dir.join("exchange.dsk").is_file() || vm_dir.join("removable.dsk").is_file() {
        return Err("This Mac already retains removable media. Reconnect that disk instead of replacing its guest-modified bytes.".to_string());
    }
    // macOS commonly canonicalizes /var to /private/var. Compare resolved paths so that aliasing
    // cannot make a bundle-local source look external and then be overwritten by publication.
    let resolved_vm_dir = vm_dir.canonicalize().unwrap_or_else(|_| vm_dir.clone());
    if source.starts_with(&resolved_vm_dir) {
        return Err("Choose a removable disk image outside this Mac's managed bundle.".to_string());
    }
    let info = inspect_exchange_disk(&source)?;
    let metadata = fs::metadata(&source)
        .map_err(|e| format!("Could not inspect {}: {}", source.display(), e))?;
    if metadata.len() != info.size {
        return Err("The removable disk changed while it was being inspected; try again when no other app is using it".to_string());
    }
    let allocated = allocated_bytes(&source)?;
    let available = available_space(&vm_dir)?;
    let required = info.size.saturating_add(BACKUP_SAFETY_HEADROOM_BYTES);
    Ok(ImportPlan {
        disk_name: source
            .file_name()
            .unwrap_or_default()
            .to_string_lossy()
            .into_owned(),
        volume: info.volume,
        logical_bytes: info.size,
        allocated_bytes: allocated,
        available_bytes: available,
        worst_case_additional_bytes: info.size,
        safety_headroom_bytes: BACKUP_SAFETY_HEADROOM_BYTES,
        requires_large_confirmation: info.size >= LARGE_BACKUP_BYTES,
        can_complete_safely: available >= required,
    })
}

pub fn removable_disk_import_plan(id: &str, source_path: &str) -> Result<ImportPlan, String> {
    let _storage_lock = lock_storage(id)?;
    removable_disk_import_plan_unlocked(id, source_path)
}

pub fn import_removable_disk_image(
    id: &str,
    source_path: &str,
    confirmed_full_copy: bool,
) -> Result<VmProfile, String> {
    let _storage_lock = lock_storage(id)?;
    let plan = removable_disk_import_plan_unlocked(id, source_path)?;
    if !plan.can_complete_safely {
        return Err(format!(
            "Import can require {:.2} GiB plus 0.25 GiB safety headroom, but only {:.2} GiB is available. Free space before importing.",
            plan.worst_case_additional_bytes as f64 / 1073741824.0,
            plan.available_bytes as f64 / 1073741824.0
        ));
    }
    if plan.requires_large_confirmation && !confirmed_full_copy {
        return Err(
            "This large removable disk requires explicit confirmation before import".to_string(),
        );
    }
    let source = PathBuf::from(source_path)
        .canonicalize()
        .map_err(|e| format!("Could not resolve the removable disk image: {}", e))?;
    let vm_dir = vm_dir_for(id);
    let staged = vm_dir.join(".removable.dsk.importing");
    let destination = vm_dir.join("removable.dsk");
    let source_sha256 = disk_sha256(&source)?;
    let copy_method = match copy_or_clone(&source, &staged, confirmed_full_copy) {
        Ok(method) => method,
        Err(error) => {
            remove_staged_import_file(&staged);
            return Err(error);
        }
    };
    let mut recovery_published = false;
    let result = (|| {
        if fs::metadata(&staged).map_err(|e| e.to_string())?.len() != plan.logical_bytes {
            return Err(
                "The managed removable copy has a different logical size from its source"
                    .to_string(),
            );
        }
        if disk_sha256(&staged)? != source_sha256 {
            return Err("The managed removable copy failed SHA-256 verification".to_string());
        }
        if disk_sha256(&source)? != source_sha256 {
            return Err("The source removable disk changed during import; the incomplete copy was discarded".to_string());
        }
        inspect_exchange_disk(&staged)?;
        clear_user_immutable_flag(&staged)
            .map_err(|e| format!("Could not unlock the Mac-owned removable copy: {}", e))?;
        let metadata = fs::metadata(&staged).map_err(|e| e.to_string())?;
        let mut permissions = metadata.permissions();
        permissions.set_mode(permissions.mode() | 0o200);
        fs::set_permissions(&staged, permissions).map_err(|e| {
            format!(
                "Could not make the Mac-owned removable copy writable: {}",
                e
            )
        })?;
        // Guest ATA writes require a writable host backend. Prove that contract against only the
        // managed stage; the selected source's permissions and bytes remain untouched.
        OpenOptions::new()
            .read(true)
            .write(true)
            .open(&staged)
            .map_err(|e| format!("The Mac-owned removable copy is not writable: {}", e))?;
        let provenance = SystemDiskImport {
            source_path: source.to_string_lossy().into_owned(),
            source_sha256: source_sha256.clone(),
            logical_bytes: plan.logical_bytes,
            allocated_bytes: plan.allocated_bytes,
            copy_method: copy_method.clone(),
            volume: plan.volume.clone(),
            imported_at: now_timestamp(),
        };
        write_pending_removable_import(id, &provenance)?;
        recovery_published = true;
        #[cfg(any(test, feature = "test-support"))]
        if *TEST_STOP_AFTER_REMOVABLE_SIDECAR.lock().unwrap() {
            return Err("injected stop after removable-import recovery publication".to_string());
        }
        fs::rename(&staged, &destination)
            .map_err(|e| format!("Could not publish the managed removable disk: {}", e))?;
        sync_vm_directory(id, "managed removable disk publication")?;
        Ok(provenance)
    })();
    let provenance = match result {
        Ok(provenance) => provenance,
        Err(error) => {
            if !recovery_published {
                let _ = fs::remove_file(pending_removable_import_path(id));
                remove_staged_import_file(&staged);
            }
            return Err(error);
        }
    };
    match set_removable_disk(
        id,
        Some(destination.clone()),
        REMOVABLE_KIND_IMPORTED,
        Some(provenance),
    ) {
        Ok(updated) => {
            // The manifest is now authoritative. Marker cleanup is best-effort because recovery
            // recognizes an exact manifest/provenance match as already committed; reporting the
            // whole import as failed here would invite a duplicate retry after guest ownership.
            let _ = fs::remove_file(pending_removable_import_path(id));
            Ok(updated)
        }
        Err(error) => {
            // The sidecar was durably written before publication. Keep both it and the verified
            // final disk so a later reconnect can finish the manifest commit; deleting here would
            // turn a cleanup failure or host crash into silent loss of a completed user import.
            Err(format!("Could not commit the removable-disk attachment: {}. The verified managed copy was retained for automatic recovery.", error))
        }
    }
}

pub fn reconnect_imported_removable_disk(id: &str) -> Result<VmProfile, String> {
    let _storage_lock = lock_storage(id)?;
    recover_pending_removable_import(id)?;
    let profile = get_profile(id)?;
    if profile.exchange_disk_kind.as_deref() != Some(REMOVABLE_KIND_IMPORTED)
        || profile.exchange_disk_import.is_none()
    {
        return Err("This Mac has no retained imported removable disk.".to_string());
    }
    if profile.exchange_disk.is_some() {
        let expected = vm_dir_for(id)
            .join("removable.dsk")
            .canonicalize()
            .map_err(|e| format!("Could not resolve retained removable media: {}", e))?;
        let attached = PathBuf::from(profile.exchange_disk.as_deref().unwrap())
            .canonicalize()
            .map_err(|e| format!("Could not resolve attached removable media: {}", e))?;
        if attached == expected {
            return Ok(profile);
        }
        return Err("A different removable attachment is already connected.".to_string());
    }
    set_removable_disk(
        id,
        Some(vm_dir_for(id).join("removable.dsk")),
        REMOVABLE_KIND_IMPORTED,
        profile.exchange_disk_import,
    )
}

pub fn create_managed_exchange_disk(id: &str) -> Result<VmProfile, String> {
    let _storage_lock = lock_storage(id)?;
    settle_leftover_exchange_disk(&vm_dir_for(id), true)?;
    let plan = exchange_disk_plan(id)?;
    let existing = get_profile(id)?;
    if existing.exchange_disk.is_some() {
        return Ok(existing);
    }
    if existing.exchange_disk_kind.as_deref() == Some(REMOVABLE_KIND_IMPORTED)
        || vm_dir_for(id).join("removable.dsk").is_file()
    {
        return Err("This Mac retains an imported removable disk. Reconnect it before creating an Exchange Disk.".to_string());
    }
    let destination = vm_dir_for(id).join("exchange.dsk");
    if destination.is_file() {
        crate::volumes::reconcile_native_recovery(&vm_dir_for(id), &destination)?;
        inspect_exchange_disk(&destination)?;
        return set_managed_exchange_disk(id, Some(destination));
    }
    if !plan.can_complete_safely {
        return Err(format!(
            "The Exchange Disk can consume 0.25 GiB plus 0.25 GiB safety headroom, but only {:.2} GiB is available. Free space before creating it.",
            plan.available_bytes as f64 / 1073741824.0
        ));
    }

    if !cfg!(target_os = "macos") {
        return Err(
            "Creating a managed Exchange Disk requires macOS native HFS+ support; no disk was created."
                .to_string(),
        );
    }
    crate::volumes::require_host_hfs_tools()?;
    let vm_dir = vm_dir_for(id);
    let bare = vm_dir.join(".exchange.hfs.creating");
    let staged = vm_dir.join(".exchange.dsk.creating");
    let destination = vm_dir.join("exchange.dsk");
    let _ = fs::remove_file(&bare);
    let _ = fs::remove_file(&staged);

    let result = (|| {
        format_flat_hfs_volume(&bare, "NewSheep Exchange", EXCHANGE_DISK_BYTES)?;
        crate::media_ops::wrap_media(&bare, &staged, true, true)
            .map_err(|e| format!("Could not add the ATA container: {e}"))?;
        let staged_info = inspect_exchange_disk(&staged)?;
        if staged_info.kind != "apm-hfsplus-ata" || staged_info.blessed_dir != 0 {
            return Err(format!(
                "The Exchange Disk unexpectedly staged kind '{}' with blessed directory {}.",
                staged_info.kind, staged_info.blessed_dir
            ));
        }
        crate::volumes::verify_native_hfsplus(&staged)?;
        fs::File::open(&staged)
            .and_then(|file| file.sync_all())
            .map_err(|e| format!("Could not make the staged Exchange Disk durable: {}", e))?;
        fs::rename(&staged, &destination)
            .map_err(|e| format!("Could not publish the Exchange Disk: {}", e))?;
        Ok(())
    })();
    let _ = fs::remove_file(&bare);
    if let Err(error) = result {
        let _ = fs::remove_file(&staged);
        return Err(error);
    }

    let cleanup = crate::nvram_ownership::PreparedPath::capture(&destination);
    match set_removable_disk_checked(id, Some(destination.clone()), REMOVABLE_KIND_EXCHANGE, None) {
        Ok(updated) => Ok(updated),
        Err(error) => {
            if !error.preserve_preparation() && cleanup.as_ref().is_some_and(|w| w.unchanged()) {
                let _ = fs::remove_file(&destination);
            }
            Err(error.into())
        }
    }
}

pub fn set_managed_exchange_disk(id: &str, path: Option<PathBuf>) -> Result<VmProfile, String> {
    if path.is_none() {
        let profile = get_profile(id)?;
        let kind = profile
            .exchange_disk_kind
            .as_deref()
            .unwrap_or(REMOVABLE_KIND_EXCHANGE);
        return set_removable_disk(id, None, kind, profile.exchange_disk_import);
    }
    set_removable_disk(id, path, REMOVABLE_KIND_EXCHANGE, None)
}

pub(super) fn set_removable_disk(
    id: &str,
    path: Option<PathBuf>,
    kind: &str,
    import: Option<SystemDiskImport>,
) -> Result<VmProfile, String> {
    set_removable_disk_checked(id, path, kind, import).map_err(Into::into)
}
pub(super) fn set_removable_disk_checked(
    id: &str,
    path: Option<PathBuf>,
    kind: &str,
    import: Option<SystemDiskImport>,
) -> Result<VmProfile, ManifestCommitError> {
    let prepare = || -> Result<(ManifestSnapshot, VmProfile), String> {
        if kind != REMOVABLE_KIND_EXCHANGE && kind != REMOVABLE_KIND_IMPORTED {
            return Err(format!("Unsupported removable disk kind '{}'.", kind));
        }
        if let Some(candidate) = path.as_deref() {
            let vm_dir = vm_dir_for(id);
            let resolved = candidate
                .canonicalize()
                .map_err(|e| format!("Could not resolve the Exchange Disk: {}", e))?;
            let resolved_vm = vm_dir.canonicalize().unwrap_or(vm_dir);
            let expected_name = if kind == REMOVABLE_KIND_IMPORTED {
                "removable.dsk"
            } else {
                "exchange.dsk"
            };
            if !resolved.starts_with(&resolved_vm)
                || resolved.file_name().and_then(|v| v.to_str()) != Some(expected_name)
            {
                return Err(format!(
                    "The removable disk must be this Mac's own {}.",
                    expected_name
                ));
            }
            inspect_exchange_disk(&resolved)?;
        }
        let mut vms = load_manifest();
        let vm = vms
            .iter_mut()
            .find(|profile| profile.id == id)
            .ok_or_else(|| format!("Mac '{}' not found", id))?;
        if let Some(reason) = vm.removable_device_topology_reason() {
            return Err(reason);
        }
        if !vm.is_installed_newworld() {
            return Err(
                "Managed Exchange Disk requires a verified installed NewWorld Mac.".to_string(),
            );
        }
        if path.is_some() && vm.runtime_optical_media.is_some() {
            return Err(
            "Eject the retained runtime disc before attaching an Exchange Disk; both use device 1."
                .to_string(),
        );
        }
        vm.exchange_disk = path.map(|value| value.to_string_lossy().into_owned());
        // Disconnect retains kind/provenance because the VM-owned bytes remain available for an
        // explicit reconnect. Old manifests with no kind still migrate as managed Exchange Disks.
        vm.exchange_disk_kind = Some(kind.to_string());
        if import.is_some() || kind == REMOVABLE_KIND_EXCHANGE {
            vm.exchange_disk_import = import;
        }
        vm.last_modified = Some(now_timestamp());
        let updated = vm.clone();
        Ok((vms, updated))
    };
    let (vms, updated) = prepare()?;
    save_manifest_checked(&vms)?;
    Ok(updated)
}
