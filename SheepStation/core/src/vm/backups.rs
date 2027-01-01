use super::*;

pub(super) fn validate_recovery_media(record: &DiskBackup, path: &Path) -> Result<(), String> {
    if record.newworld_boot_role.as_deref() != Some(NEWWORLD_BOOT_INSTALLED) {
        return Ok(());
    }
    let info = crate::media_ops::inspect_media(path)
        .map_err(|detail| format!("Recovery disk is not a bootable ATA/APM system disk: {detail}"))?;
    if !info.has_ata_driver {
        return Err("Recovery disk is not a bootable ATA/APM system disk: missing Apple_Driver_ATA".into());
    }
    Ok(())
}

pub(super) fn copy_or_clone(
    src: &Path,
    dst: &Path,
    allow_full_copy: bool,
) -> Result<String, String> {
    #[cfg(target_os = "macos")]
    {
        let src_c = CString::new(src.as_os_str().as_bytes()).map_err(|e| e.to_string())?;
        let dst_c = CString::new(dst.as_os_str().as_bytes()).map_err(|e| e.to_string())?;
        #[cfg(any(test, feature = "test-support"))]
        let force_clone_error = *TEST_FORCE_CLONE_ERROR.lock().unwrap();
        #[cfg(not(any(test, feature = "test-support")))]
        let force_clone_error = false;
        if !force_clone_error && unsafe { clonefile(src_c.as_ptr(), dst_c.as_ptr(), 0) } == 0 {
            return Ok("copy-on-write clone".to_string());
        }
        let clone_error = if force_clone_error {
            std::io::Error::new(std::io::ErrorKind::Unsupported, "injected clone failure")
        } else {
            std::io::Error::last_os_error()
        };
        let _ = fs::remove_file(dst);
        if !allow_full_copy {
            return Err(format!(
                "A copy-on-write clone is unavailable ({}). Review and confirm the full-copy capacity plan before continuing.",
                clone_error
            ));
        }
    }
    #[cfg(not(target_os = "macos"))]
    if !allow_full_copy {
        return Err("This filesystem requires confirmation for a full disk copy".to_string());
    }
    fs::copy(src, dst).map_err(|e| format!("Disk copy failed: {}", e))?;
    Ok("full copy".to_string())
}

pub fn backup_plan(id: &str) -> Result<BackupPlan, String> {
    let profile = get_profile(id)?;
    let disk = owned_newworld_disk(&profile)?;
    let metadata = fs::metadata(&disk).map_err(|e| e.to_string())?;
    let logical = metadata.len();
    let allocated = allocated_bytes(&disk)?;
    let available = available_space(&vm_dir_for(id))?;
    let required = logical.saturating_add(BACKUP_SAFETY_HEADROOM_BYTES);
    Ok(BackupPlan {
        disk_name: disk
            .file_name()
            .unwrap_or_default()
            .to_string_lossy()
            .into_owned(),
        logical_bytes: logical,
        allocated_bytes: allocated,
        available_bytes: available,
        worst_case_additional_bytes: logical,
        safety_headroom_bytes: BACKUP_SAFETY_HEADROOM_BYTES,
        requires_large_confirmation: logical >= LARGE_BACKUP_BYTES,
        can_complete_safely: available >= required,
        retention_count: BACKUP_RETENTION_COUNT,
    })
}

pub fn list_disk_backups(id: &str) -> Result<Vec<DiskBackup>, String> {
    let profile = get_profile(id)?;
    owned_newworld_disk(&profile)?;
    let dir = backups_dir(id);
    if !dir.exists() {
        return Ok(Vec::new());
    }
    let mut records = Vec::new();
    for entry in fs::read_dir(&dir).map_err(|e| format!("Could not list backups: {}", e))? {
        let path = entry.map_err(|e| e.to_string())?.path();
        if !path.is_dir()
            || path
                .file_name()
                .and_then(|value| value.to_str())
                .is_some_and(|value| value.starts_with(".creating-"))
        {
            continue;
        }
        let metadata_path = path.join("backup.json");
        let data = fs::read(&metadata_path)
            .map_err(|e| format!("Could not read {}: {}", metadata_path.display(), e))?;
        let record: DiskBackup = serde_json::from_slice(&data)
            .map_err(|e| format!("Invalid backup record {}: {}", metadata_path.display(), e))?;
        if record.vm_id == id {
            records.push(record);
        }
    }
    records.sort_by(|a, b| b.id.cmp(&a.id));
    Ok(records)
}

/// Keeps the newest backups. `keep` names one more that must survive: the backup a restore is
/// about to read, which is often the oldest. It counts as an ordinary backup again next time.
pub(super) fn prune_disk_backups(id: &str, keep: Option<&str>) -> Result<(), String> {
    #[cfg(any(test, feature = "test-support"))]
    if *TEST_PRUNE_ERROR.lock().unwrap() {
        return Err("injected backup cleanup failure".to_string());
    }
    let records = list_disk_backups(id)?;
    for record in records
        .into_iter()
        .skip(BACKUP_RETENTION_COUNT)
        .filter(|record| keep != Some(record.id.as_str()))
    {
        fs::remove_dir_all(backups_dir(id).join(&record.id))
            .map_err(|e| format!("Could not prune backup {}: {}", record.id, e))?;
    }
    Ok(())
}

pub fn create_disk_backup(id: &str, confirmed_full_copy: bool) -> Result<DiskBackup, String> {
    let owner = lock_local_storage(id)?;
    let outcome = create_disk_backup_with_reason(id, confirmed_full_copy, "manual", None);
    finish_local_storage(owner, outcome)
}

pub(super) fn validate_backup_plan(
    plan: &BackupPlan,
    confirmed_full_copy: bool,
) -> Result<(), String> {
    if !plan.can_complete_safely {
        return Err(format!(
            "Backup can require {:.2} GiB plus 0.25 GiB safety headroom, but only {:.2} GiB is available. Free space before backing up.",
            plan.worst_case_additional_bytes as f64 / 1073741824.0,
            plan.available_bytes as f64 / 1073741824.0
        ));
    }
    if plan.requires_large_confirmation && !confirmed_full_copy {
        return Err(
            "This large logical disk requires explicit confirmation before backup".to_string(),
        );
    }
    Ok(())
}

pub(super) fn create_disk_backup_with_reason(
    id: &str,
    confirmed_full_copy: bool,
    reason: &str,
    keep: Option<&str>,
) -> Result<DiskBackup, String> {
    let profile = get_profile(id)?;
    let src = owned_newworld_disk(&profile)?;
    let plan = backup_plan(id)?;
    validate_backup_plan(&plan, confirmed_full_copy)?;
    let timestamp = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .unwrap_or_default()
        .as_secs();
    let nonce = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .unwrap_or_default()
        .subsec_nanos();
    let backup_id = format!("{}-{:08x}", timestamp, nonce);
    let dir = backups_dir(id);
    fs::create_dir_all(&dir).map_err(|e| format!("Could not create backup directory: {}", e))?;
    let staging = dir.join(format!(".creating-{}", backup_id));
    let committed = dir.join(&backup_id);
    fs::create_dir(&staging).map_err(|e| format!("Could not stage backup: {}", e))?;
    let extension = src
        .extension()
        .and_then(|value| value.to_str())
        .unwrap_or("dsk");
    let disk_file = format!("disk.{}", extension);
    let dst = staging.join(&disk_file);
    let create_result = (|| -> Result<DiskBackup, String> {
        let copy_method = copy_or_clone(&src, &dst, confirmed_full_copy)?;
        fs::File::open(&dst)
            .and_then(|file| file.sync_all())
            .map_err(|e| format!("Could not sync backup disk: {}", e))?;
        let record = DiskBackup {
            id: backup_id.clone(),
            vm_id: profile.id.clone(),
            vm_name: profile.name.clone(),
            created_at: timestamp.to_string(),
            disk_file,
            logical_bytes: plan.logical_bytes,
            allocated_bytes: allocated_bytes(&dst)?,
            sha256: disk_sha256(&dst)?,
            copy_method,
            reason: reason.to_string(),
            cleanup_warning: None,
            storage_topology: profile.storage_topology.clone(),
            installer_partition: profile.installer_partition,
            installed_partition: profile.installed_partition,
            active_boot_partition: profile.active_boot_partition,
            newworld_boot_role: profile.newworld_boot_role.clone(),
            os93_unverified: profile.unverified_os93_setup(),
            hosted_opengl: profile.hosted_opengl,
        };
        let metadata_path = staging.join("backup.json");
        let metadata = serde_json::to_vec_pretty(&record).map_err(|e| e.to_string())?;
        let mut metadata_file = fs::File::create(&metadata_path)
            .map_err(|e| format!("Could not create backup record: {}", e))?;
        metadata_file
            .write_all(&metadata)
            .map_err(|e| format!("Could not write backup record: {}", e))?;
        metadata_file
            .sync_all()
            .map_err(|e| format!("Could not sync backup record: {}", e))?;
        fs::File::open(&staging)
            .and_then(|file| file.sync_all())
            .map_err(|e| format!("Could not sync staged backup: {}", e))?;
        fs::rename(&staging, &committed)
            .map_err(|e| format!("Could not publish backup atomically: {}", e))?;
        let _ = fs::File::open(&dir).and_then(|file| file.sync_all());
        Ok(record)
    })();
    let mut record = match create_result {
        Ok(record) => record,
        Err(error) => {
            let _ = fs::remove_dir_all(&staging);
            return Err(error);
        }
    };
    if let Err(error) = prune_disk_backups(id, keep) {
        record.cleanup_warning = Some(error);
    }
    Ok(record)
}

pub fn restore_disk_backup(id: &str, backup_id: &str) -> Result<String, String> {
    let owner = lock_local_storage(id)?;
    let outcome = restore_disk_backup_owned(id, backup_id);
    finish_local_storage(owner, outcome)
}

/// The digest of the backup that `disk` was restored from, while that backup still exists.
/// Backup ids have no dot: what follows one is the number a restore adds to a name in use.
pub(crate) fn restored_from_sha256(id: &str, disk: &Path) -> Option<String> {
    let backup_id = disk.file_stem()?.to_str()?.strip_prefix("restored-")?.split('.').next()?;
    let bytes = fs::read(backups_dir(id).join(backup_id).join("backup.json")).ok()?;
    let record: DiskBackup = serde_json::from_slice(&bytes).ok()?;
    (record.id == backup_id && record.vm_id == id).then_some(record.sha256)
}

// The only helper below is media inspect: the pinned sheep implementation opens
// the image read-only and mounts nothing. Copy/clone, sync, hashes and metadata
// publication are synchronous app-owned work; no external writer escapes here.
pub(super) fn restore_disk_backup_owned(id: &str, backup_id: &str) -> Result<String, String> {
    // #2681 (maintainer decision 2026-10-31, option a): a Mac with an NVRAM device (on or
    // off) may restore its disk, and its PRAM store is left exactly as it is, as on a real
    // Mac where restoring a disk does not touch PRAM. Technical: this function only stages
    // and replaces the system disk under `disks/`; it never opens, reads, moves or rewrites
    // `nvram-state` or the profile's NVRAM fields. What this does NOT establish: that the
    // restored guest and the current PRAM agree (for example a startup-disk setting); Mac
    // OS reconciles that itself at boot, as real hardware does. An UNBOUND namespace is
    // still unknown state and refuses through the legacy guard exactly as before.
    if get_profile(id).is_ok_and(|p| p.native_nvram_device.is_some()) {
        crate::nvram_ownership::require_settled_bundle(&vm_dir_for(id), "restore this disk")?;
    } else {
        crate::nvram_ownership::require_legacy_bundle(&vm_dir_for(id), "Disk-only restore")?;
    }
    let mut vms = load_manifest();
    let index = vms
        .iter()
        .position(|vm| vm.id == id)
        .ok_or_else(|| format!("Mac '{}' not found", id))?;
    let current = owned_newworld_disk(&vms[index])?;
    if backup_id.is_empty()
        || backup_id.contains('/')
        || backup_id.contains('\\')
        || backup_id.starts_with('.')
    {
        return Err("Backup ID is invalid".to_string());
    }
    let backup_dir = backups_dir(id).join(backup_id);
    let record_path = backup_dir.join("backup.json");
    let record: DiskBackup = serde_json::from_slice(
        &fs::read(&record_path).map_err(|e| format!("Backup record is unavailable: {}", e))?,
    )
    .map_err(|e| format!("Backup record is invalid: {}", e))?;
    if record.vm_id != id || record.storage_topology != vms[index].storage_topology {
        return Err("Backup does not belong to this Mac or storage topology".to_string());
    }
    if record.id != backup_id
        || Path::new(&record.disk_file)
            .file_name()
            .and_then(|value| value.to_str())
            != Some(record.disk_file.as_str())
    {
        return Err("Backup record contains an invalid disk identity".to_string());
    }
    let backup = backup_dir.join(&record.disk_file);
    if fs::metadata(&backup)
        .map_err(|e| format!("Backup disk is unavailable: {}", e))?
        .len()
        != record.logical_bytes
    {
        return Err("Backup disk size no longer matches its recovery record".to_string());
    }
    if disk_sha256(&backup)? != record.sha256 {
        return Err("Backup disk bytes no longer match its recovery record".to_string());
    }
    validate_recovery_media(&record, &backup)?;
    let available = available_space(&vm_dir_for(id))?;
    let required = record
        .logical_bytes
        .saturating_mul(2)
        .saturating_add(BACKUP_SAFETY_HEADROOM_BYTES);
    if available < required {
        return Err(format!(
            "Restore preserves a pre-restore backup and stages the replacement, requiring up to {:.2} GiB plus safety headroom; only {:.2} GiB is available.",
            record.logical_bytes.saturating_mul(2) as f64 / 1073741824.0,
            available as f64 / 1073741824.0
        ));
    }
    // Finish or roll back an interrupted package install, so the pre-restore backup holds one
    // complete state. If that is impossible, restoring is the way out, so carry on: the journal
    // is dropped below, once the disk it describes has been replaced.
    let settled = crate::package_install::recover_owned(&vms[index], &vm_dir_for(id));
    let _rollback = create_disk_backup_with_reason(id, true, "pre-restore", Some(backup_id))?;
    let disks_dir = vm_dir_for(id).join("disks");
    fs::create_dir_all(&disks_dir)
        .map_err(|e| format!("Could not create restore staging directory: {}", e))?;
    let extension = current
        .extension()
        .and_then(|value| value.to_str())
        .unwrap_or("dsk");
    // The name can be taken: by the Mac's own disk when this backup was restored before, or by
    // a restore that stopped halfway. Neither may be written over, so take the next free name.
    let mut staged = disks_dir.join(format!("restored-{}.{}", backup_id, extension));
    let mut attempt = 1;
    while fs::symlink_metadata(&staged).is_ok() {
        attempt += 1;
        staged = disks_dir.join(format!("restored-{}.{}.{}", backup_id, attempt, extension));
    }
    copy_or_clone(&backup, &staged, true)?;
    if disk_sha256(&staged)? != record.sha256 {
        let _ = fs::remove_file(&staged);
        return Err("Staged restore failed byte-integrity verification".to_string());
    }
    if let Err(error) = validate_recovery_media(&record, &staged) {
        let _ = fs::remove_file(&staged);
        return Err(error);
    }
    if let Err(error) = fs::File::open(&staged).and_then(|file| file.sync_all()) {
        let _ = fs::remove_file(&staged);
        return Err(format!("Could not sync the staged restore: {}", error));
    }
    let cleanup = crate::nvram_ownership::PreparedPath::capture(&staged);
    let prior_cleanup = crate::nvram_ownership::PreparedPath::capture(&current);
    vms[index].installer_partition = record.installer_partition;
    vms[index].installed_partition = record.installed_partition;
    vms[index].active_boot_partition = record.active_boot_partition;
    vms[index].newworld_boot_role = record.newworld_boot_role.clone();
    // A previous launch's Finder observation cannot authorise adoption of
    // these bytes. Preserve the boot role for Retry and suppress stale OS
    // receipts before reconciliation, even when Faithful hides setup.
    let resume = record.os93_unverified == Some(UnverifiedOs93Setup::Retry)
        && !vms[index].disposable
        && crate::machine_capability::effective(&vms[index]) == crate::machine_capability::ENHANCED;
    vms[index].os93_setup = resume.then_some(Os93Setup::Incomplete);
    vms[index].os93_setup_deferred = record.os93_unverified.is_some() && !resume;
    vms[index].newworld_boot_detail = None;
    // Older backups default to the Apple path. A disk-only restore cannot opt
    // the user in, and an installer cannot own the hosted bridge.
    vms[index].hosted_opengl &= record.hosted_opengl && vms[index].is_installed_newworld();
    vms[index].disk_paths[0] = staged.to_string_lossy().into_owned();
    if vms[index].is_native_separate_newworld() {
        vms[index].system_disk = Some(staged.to_string_lossy().into_owned());
    }
    vms[index].last_modified = Some(now_timestamp());
    if let Err(error) = save_manifest_checked(&vms) {
        if error.preserve_preparation() {
            return Err(format!(
                "{}. Both prior and staged restore disks are preserved at {} and {}.",
                error,
                current.display(),
                staged.display()
            ));
        }
        if cleanup.as_ref().is_some_and(|w| w.unchanged()) {
            let _ = fs::remove_file(&staged);
        }
        return Err(format!(
            "Could not commit restore: {}. The prior disk and manifest remain active.",
            error
        ));
    }
    // The restore is committed from here on, so package bookkeeping cannot fail it. Receipts
    // that could not be matched to the restored disk are checked again before anything uses them.
    let package_note =
        crate::package_install::follow_replaced_disk(&vms[index], &vm_dir_for(id), &settled)
            .err()
            .map(|detail| format!("\nThe apps on the restored disk were not checked: {detail}"))
            .unwrap_or_default();
    if !prior_cleanup.as_ref().is_some_and(|w| w.unchanged()) {
        return Ok(format!(
            "Restored backup {}. Prior disk identity changed; named contents remain at {}.{package_note}",
            record.id,
            current.display()
        ));
    }
    match fs::remove_file(&current) {
        Ok(()) => Ok(format!(
            "Restored backup {} ({}){package_note}",
            record.id, record.copy_method
        )),
        Err(error) => Ok(format!(
            "Restored backup {}. The prior disk remains at {} because cleanup failed: {}{package_note}",
            record.id,
            current.display(),
            error
        )),
    }
}

pub fn backup_disk(id: &str) -> Result<String, String> {
    let owner = lock_local_storage(id)?;
    let outcome = create_disk_backup_with_reason(id, false, "pre-role-swap", None).map(|record| {
        format!(
            "Backed up {} using {}",
            record.disk_file, record.copy_method
        )
    });
    finish_local_storage(owner, outcome)
}
