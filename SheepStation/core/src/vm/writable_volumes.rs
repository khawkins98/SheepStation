use super::*;

// --------------------------------------------------------------------- writable volumes (#1012)

/// The one persistent writable volume per Mac. What the Exchange Disk wants to be
/// but cannot, because the Exchange Disk owns ATA device 1 and so blocks the CD tray.
pub const WRITABLE_VOLUME_WORK_DISK: &str = "work-disk";
/// A Software Library title, materialised as a writable working copy beside the VM.
pub const WRITABLE_VOLUME_LIBRARY: &str = "library";
/// A user-chosen local disk image, materialised as a writable working copy beside the VM.
pub const WRITABLE_VOLUME_LOCAL: &str = "local";

/// Work Disk sizes the UI offers. The floor is what an HFS volume with a Desktop
/// database is worth having at all.
///
/// The ceiling remains a USABILITY bound. Product media is now non-journaled HFS+, so
/// the former HFS Standard allocation-block ceiling does not apply; larger product sizes
/// have not yet received the same guest persistence coverage as the offered range.
///
/// Two things do NOT scale with this number and must not be assumed to: a single FORK
/// is limited to 2 GiB by `MAX_HOST_COPY_BYTES` (32-bit `ioLgEOF`, and signed in much
/// of classic Mac OS), and what the Finder DISPLAYS for free space above 4 GiB is the
/// guest's own `drFreeBks * drAlBlkSiz` arithmetic and is unverified.
pub const WORK_DISK_MIN_MB: u64 = 32;
pub const WORK_DISK_MAX_MB: u64 = 8000;
pub const WORK_DISK_DEFAULT_MB: u64 = 250;
pub(super) const WRITABLE_VOLUME_HEADROOM_BYTES: u64 = 256 * 1024 * 1024;
/// One writable volume this Mac owns, as the manifest records it.
///
/// The identity of a volume across every RPC verb is its HOST PATH -- never its
/// refnum (measured -96 on one profile and -95 on another) and never its guest drive
/// number, which Mac OS assigns and reuses.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct WritableVolume {
    pub path: String,
    /// `work-disk` or `library`.
    pub kind: String,
    /// What the user sees. For a Library title this is the title, not the cache key.
    pub label: String,
    #[serde(default)]
    pub read_only: bool,
    /// Present it as soon as Mac OS can take it. False while the volume is handed
    /// over to the host: a disk is on one machine or the other, never both.
    #[serde(default = "default_true")]
    pub attach_at_start: bool,
    /// Host folder currently holding this volume's contents, when handed over.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub handover_dir: Option<String>,
    /// Host changes retained after a refused put-back was safely re-presented unchanged.
    /// This is not an ownership marker: the disk is back on the Mac, and a retry must
    /// open a fresh coherence window before applying this folder.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub retained_handover_dir: Option<String>,
    /// Exact image identity at the instant the retained folder stopped owning the disk.
    /// Retry checks this after excluding the guest and before its first HFS mutation.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub retained_baseline_sha256: Option<String>,
    /// A native detach failed, so the host may still own the device. Never attach
    /// this image automatically; simultaneous writers are worse than a stranded disk.
    #[serde(default)]
    pub host_ownership_uncertain: bool,
    /// For a Library volume: the content-addressed cache file this working copy was
    /// made from, and that file's digest at the moment it was copied. Recorded so a
    /// mutated cache can be noticed rather than assumed impossible.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub source_path: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub source_sha256: Option<String>,
    #[serde(default)]
    pub bytes: u64,
    /// Ephemeral session-only disk: excluded from full-state backups, disallowed from host
    /// handover, and pruned when this Mac stops or before its next launch.
    #[serde(default, skip_serializing_if = "is_false")]
    pub session_only: bool,
}

pub(super) fn default_true() -> bool {
    true
}

impl WritableVolume {
    pub fn is_handed_over(&self) -> bool {
        self.handover_dir.is_some()
    }

    pub fn has_retained_recovery(&self) -> bool {
        self.retained_handover_dir.is_some()
    }
}

/// Why this Mac cannot have writable volumes, or `None` when it can.
///
/// Unlike the Exchange Disk and the optical drive, this path needs no ATA device and
/// no free slot -- it is the HLE `.Disk` driver, installed at the Process Manager idle
/// seam. What it does need is a NewWorld Mac running a system of its own: everything
/// in #1011 and #1012 was measured on NewWorld, and nothing was measured on Old World,
/// whose Device Manager this driver would reach through a different path entirely.
pub fn writable_volumes_reason(profile: &VmProfile) -> Option<String> {
    if profile.os93_setup.is_some() {
        return Some("Finish 9.3 setup before adding a Work Disk.".into());
    }
    if profile.machine_target != "newworld" {
        return Some(
            "Work Disks and writable Library titles need a New World Mac. Use Configure > \
             Disks & CDs for this Mac's storage instead."
                .to_string(),
        );
    }
    if profile.is_native_separate_newworld()
        && profile.newworld_boot_role.as_deref() != Some(NEWWORLD_BOOT_INSTALLED)
    {
        return Some("Finish installing Mac OS on this Mac before adding a Work Disk.".to_string());
    }
    if !profile.has_persistent_newworld_disk() {
        return Some(
            "This Mac boots from read-only source media and keeps nothing between starts, so a \
             Work Disk would have nothing to belong to. Install Mac OS onto a disk of its own \
             first."
                .to_string(),
        );
    }
    None
}

/// Why a running session of this Mac cannot take a writable volume, or `None` when it can.
///
/// Wider than [`writable_volumes_reason`]: a New Classic launch never installs the `.Disk`
/// driver, so no number of restarts brings a disk to that Mac. This stays separate because
/// the Mac still owns its disks: opening, duplicating and restoring them on this computer
/// must keep working while it is set to New Classic.
pub fn writable_volumes_session_reason(profile: &VmProfile) -> Option<String> {
    writable_volumes_reason(profile).or_else(|| {
        (crate::system_architecture::effective(profile) == crate::system_architecture::NEWCLASSIC)
            .then(|| {
                "New Classic cannot use Work Disks. Shut this Mac down and choose Coherent \
                 Memory in Settings > Advanced to use them."
                    .to_string()
            })
    })
}

/// Folder name for a hand-over. Derived from the record's own image filename, so two
/// volumes can be handed over at once without colliding and the folder is recognisable.
pub fn handover_folder_name(record: &WritableVolume) -> String {
    let stem = Path::new(&record.path)
        .file_stem()
        .map(|value| value.to_string_lossy().into_owned())
        .unwrap_or_else(|| "disk".to_string());
    format!("{} ({})", volume_file_stem(&record.label), stem)
}

pub(super) fn writable_volumes_dir(id: &str) -> PathBuf {
    vm_dir_for(id).join("volumes")
}

/// A filename-safe, collision-free stem for a user-supplied label.
pub(super) fn volume_file_stem(label: &str) -> String {
    let mut stem: String = label
        .chars()
        .map(|c| if c.is_ascii_alphanumeric() { c } else { '-' })
        .collect();
    while stem.contains("--") {
        stem = stem.replace("--", "-");
    }
    let stem = stem.trim_matches('-').to_lowercase();
    if stem.is_empty() {
        "volume".to_string()
    } else {
        stem.chars().take(48).collect()
    }
}

/// Keep the existing guest-facing 27-character volume-label policy. The native creator
/// writes the checked label exactly rather than silently truncating it.
pub fn validate_work_disk_name(name: &str) -> Result<String, String> {
    let trimmed = name.trim();
    if trimmed.is_empty() {
        return Err("Give this disk a name.".to_string());
    }
    if trimmed.chars().count() > 27 {
        return Err("Mac OS disk names are at most 27 characters.".to_string());
    }
    if trimmed.contains(':') {
        return Err("Mac OS disk names cannot contain ':'.".to_string());
    }
    if !trimmed.is_ascii() {
        return Err("Use plain ASCII for this disk's name.".to_string());
    }
    Ok(trimmed.to_string())
}

pub fn validate_work_disk_size(size_mb: u64) -> Result<u64, String> {
    if !(WORK_DISK_MIN_MB..=WORK_DISK_MAX_MB).contains(&size_mb) {
        return Err(format!(
            "Choose a Work Disk size between {} MB and {} MB.",
            WORK_DISK_MIN_MB, WORK_DISK_MAX_MB
        ));
    }
    Ok(size_mb)
}

/// Create the native product shape: case-insensitive, non-journaled HFS+ in an
/// Apple partition scheme. SPUD makes the partition-map self-entry macOS requires;
/// `HFS+` deliberately excludes both journaled HFS+ and case-sensitive HFSX.
pub(super) fn format_flat_hfs_volume(
    destination: &Path,
    volume_name: &str,
    bytes: u64,
) -> Result<(), String> {
    if !cfg!(target_os = "macos") {
        return Err(
            "Creating writable HFS+ product disks requires macOS; no disk was created.".to_string(),
        );
    }
    crate::media_ops::create_native_hfsplus(destination, bytes, volume_name).map_err(|e| {
        format!(
            "Could not create the native HFS+ disk; the prior disk remains unchanged: {e}"
        )
    })?;
    fs::File::open(destination)
        .and_then(|file| file.sync_all())
        .map_err(|e| format!("Could not make the disk durable: {}", e))?;
    Ok(())
}

/// Create this Mac's Work Disk: one persistent writable volume, sized and named by
/// the user, that survives restarts and coexists with an inserted disc.
pub fn create_work_disk(id: &str, name: &str, size_mb: u64) -> Result<VmProfile, String> {
    let storage_lock = lock_storage(id)?;
    create_work_disk_with_lock(id, name, size_mb, &storage_lock)
}

pub fn create_work_disk_with_lock(
    id: &str,
    name: &str,
    size_mb: u64,
    _storage_lock: &StorageLock,
) -> Result<VmProfile, String> {
    let profile = get_profile(id)?;
    if let Some(reason) = writable_volumes_reason(&profile) {
        return Err(reason);
    }
    if profile
        .writable_volumes
        .iter()
        .any(|volume| volume.kind == WRITABLE_VOLUME_WORK_DISK)
    {
        return Err("This Mac already has a Work Disk.".to_string());
    }
    let volume_name = validate_work_disk_name(name)?;
    let size_mb = validate_work_disk_size(size_mb)?;
    let bytes = size_mb * 1024 * 1024;

    let directory = writable_volumes_dir(id);
    fs::create_dir_all(&directory)
        .map_err(|e| format!("Could not create this Mac's disk folder: {}", e))?;
    let available = available_space(&directory)?;
    if available < bytes.saturating_add(WRITABLE_VOLUME_HEADROOM_BYTES) {
        return Err(format!(
            "A {} MB Work Disk needs {} MB plus 0.25 GiB of safety headroom, but only {:.2} GiB is free.",
            size_mb,
            size_mb,
            available as f64 / 1073741824.0
        ));
    }
    let destination = directory.join("work.dsk");
    if destination.exists() {
        return Err(
            "A Work Disk image already exists for this Mac but is not connected to it. Reconnect it instead of creating another."
                .to_string(),
        );
    }
    let staged = directory.join(".work.dsk.creating.dmg");
    let _ = fs::remove_file(&staged);
    let result = format_flat_hfs_volume(&staged, &volume_name, bytes).and_then(|_| {
        fs::rename(&staged, &destination)
            .map_err(|e| format!("Could not publish the Work Disk: {}", e))
    });
    if let Err(error) = result {
        let _ = fs::remove_file(&staged);
        return Err(error);
    }

    let record = WritableVolume {
        path: destination.to_string_lossy().into_owned(),
        kind: WRITABLE_VOLUME_WORK_DISK.to_string(),
        label: volume_name,
        read_only: false,
        attach_at_start: true,
        handover_dir: None,
        retained_handover_dir: None,
        retained_baseline_sha256: None,
        host_ownership_uncertain: false,
        source_path: None,
        source_sha256: None,
        bytes,
        session_only: false,
    };
    let cleanup = crate::nvram_ownership::PreparedPath::capture(&destination);
    match add_writable_volume(id, record) {
        Ok(updated) => Ok(updated),
        Err(error) => {
            if !error.preserve_preparation() && cleanup.as_ref().is_some_and(|w| w.unchanged()) {
                let _ = fs::remove_file(&destination);
            }
            Err(error.into())
        }
    }
}

/// Validate `source_path` and predict the bundle-owned working copy path without copying.
pub fn resolve_writable_volume_destination(
    id: &str,
    source_path: &str,
    label: &str,
) -> Result<String, String> {
    let profile = get_profile(id)?;
    if let Some(reason) = writable_volumes_reason(&profile) {
        return Err(reason);
    }
    let source = PathBuf::from(source_path)
        .canonicalize()
        .map_err(|e| format!("Could not find the disk image: {}", e))?;
    if !source.is_file() {
        return Err("The selected disk image is missing.".to_string());
    }
    crate::volumes::verify_native_hfsplus(&source)?;
    if let Some(existing) = profile
        .writable_volumes
        .iter()
        .find(|volume| Path::new(&volume.path).canonicalize().ok().as_ref() == Some(&source))
    {
        return Ok(existing.path.clone());
    }
    let source_sha256 = disk_sha256(&source)?;
    let destination = writable_volumes_dir(id).join(format!(
        "{}-{}.dsk",
        volume_file_stem(label),
        &source_sha256[..12]
    ));
    Ok(destination.to_string_lossy().into_owned())
}

/// Materialise a writable working copy of a Software Library title beside the VM.
///
/// COPY-ON-ATTACH IS MANDATORY, and this is it. The guest writes through to whatever
/// image it is given, measured across every run of both #1009 spikes -- so attaching
/// the content-addressed cache file itself would mutate it, and the next "Get" would
/// hand back a changed image under an unchanged content hash. The cache key would be
/// a lie. The copy is made once and then REUSED, which is what makes a saved game
/// still be there when the user comes back.
pub fn materialize_library_volume(
    id: &str,
    source_path: &str,
    label: &str,
    read_only: bool,
) -> Result<(VmProfile, WritableVolume), String> {
    materialize_writable_image(
        id,
        source_path,
        WRITABLE_VOLUME_LIBRARY,
        label,
        read_only,
        false,
    )
}

/// Materialise a writable copy of a Library title or local HFS+ image under `<vm>/volumes/`.
pub fn materialize_writable_image(
    id: &str,
    source_path: &str,
    kind: &str,
    label: &str,
    read_only: bool,
    session_only: bool,
) -> Result<(VmProfile, WritableVolume), String> {
    let storage_lock = lock_storage(id)?;
    materialize_writable_image_with_lock(
        id,
        source_path,
        kind,
        label,
        read_only,
        session_only,
        &storage_lock,
    )
}

pub fn materialize_writable_image_with_lock(
    id: &str,
    source_path: &str,
    kind: &str,
    label: &str,
    read_only: bool,
    session_only: bool,
    _storage_lock: &StorageLock,
) -> Result<(VmProfile, WritableVolume), String> {
    let profile = get_profile(id)?;
    if let Some(reason) = writable_volumes_reason(&profile) {
        return Err(reason);
    }
    let source = PathBuf::from(source_path)
        .canonicalize()
        .map_err(|e| format!("Could not find the staged disc image: {}", e))?;
    if !source.is_file() {
        return Err("The staged disc image is missing.".to_string());
    }
    let source_bytes = fs::metadata(&source).map_err(|e| e.to_string())?.len();
    let source_sha256 = disk_sha256(&source)?;

    let directory = writable_volumes_dir(id);
    fs::create_dir_all(&directory)
        .map_err(|e| format!("Could not create this Mac's disk folder: {}", e))?;
    // Name the working copy after the cache digest as well as the title, so two
    // different titles cannot collide and a re-fetched, genuinely different image is
    // a different working copy rather than a silent overwrite of the user's saves.
    let hashed_destination = directory.join(format!(
        "{}-{}.dsk",
        volume_file_stem(label),
        &source_sha256[..12]
    ));
    let existing = profile.writable_volumes.iter().find(|volume| {
        volume.path == hashed_destination.to_string_lossy()
            || Path::new(&volume.path).canonicalize().ok().as_ref() == Some(&source)
    });

    if let Some(existing) = existing {
        crate::volumes::verify_native_hfsplus(Path::new(&existing.path))?;
        // Already materialised: reuse it, saves and all. Only the read-only presentation
        // and promoting an ephemeral session-only disk to remembered may change.
        let mut updated = existing.clone();
        updated.read_only = read_only;
        updated.label = label.to_string();
        if !session_only && updated.session_only {
            updated.session_only = false;
            updated.attach_at_start = true;
        }
        let profile = replace_writable_volume(id, &updated)?;
        return Ok((profile, updated));
    }
    let destination = hashed_destination;
    if destination.exists() {
        let _ = fs::remove_file(&destination);
    }
    let available = available_space(&directory)?;
    if available < source_bytes.saturating_add(WRITABLE_VOLUME_HEADROOM_BYTES) {
        return Err(format!(
            "A writable copy of this title needs {:.2} GiB plus 0.25 GiB of safety headroom, but only {:.2} GiB is free.",
            source_bytes as f64 / 1073741824.0,
            available as f64 / 1073741824.0
        ));
    }
    copy_or_clone(&source, &destination, true)?;

    // Validate the materialized bytes, not merely the staged source: clone/copy races,
    // a tampered cache, or a persisted non-product image must never gain a durable record.
    if let Err(error) = crate::volumes::verify_native_hfsplus(&destination) {
        let _ = fs::remove_file(&destination);
        return Err(error);
    }

    // The cache must be byte-identical afterwards. This is the whole reason the copy
    // exists, so it is checked rather than asserted.
    if disk_sha256(&source)? != source_sha256 {
        let _ = fs::remove_file(&destination);
        return Err(
            "The Software Library cache changed while a writable copy was being made. Nothing was attached."
                .to_string(),
        );
    }

    let record = WritableVolume {
        path: destination.to_string_lossy().into_owned(),
        kind: kind.to_string(),
        label: label.to_string(),
        read_only,
        attach_at_start: !session_only,
        handover_dir: None,
        retained_handover_dir: None,
        retained_baseline_sha256: None,
        host_ownership_uncertain: false,
        source_path: Some(source.to_string_lossy().into_owned()),
        source_sha256: Some(source_sha256),
        bytes: source_bytes,
        session_only,
    };
    let cleanup = crate::nvram_ownership::PreparedPath::capture(&destination);
    match add_writable_volume(id, record.clone()) {
        Ok(updated) => Ok((updated, record)),
        Err(error) => {
            if !error.preserve_preparation() && cleanup.as_ref().is_some_and(|w| w.unchanged()) {
                let _ = fs::remove_file(&destination);
            }
            Err(error.into())
        }
    }
}

pub(super) fn mutate_writable_volumes<F>(
    id: &str,
    mutate: F,
) -> Result<VmProfile, ManifestCommitError>
where
    F: FnOnce(&mut Vec<WritableVolume>) -> Result<(), String>,
{
    static WRITABLE_VOLUMES_MANIFEST_LOCK: std::sync::Mutex<()> = std::sync::Mutex::new(());
    let _guard = WRITABLE_VOLUMES_MANIFEST_LOCK
        .lock()
        .unwrap_or_else(|e| e.into_inner());
    let mut vms = load_manifest();
    let vm = vms
        .iter_mut()
        .find(|profile| profile.id == id)
        .ok_or_else(|| format!("Mac '{}' not found", id))?;
    mutate(&mut vm.writable_volumes)?;
    vm.last_modified = Some(now_timestamp());
    let updated = vm.clone();
    save_manifest_checked(&vms)?;
    Ok(updated)
}

pub(super) fn add_writable_volume(
    id: &str,
    record: WritableVolume,
) -> Result<VmProfile, ManifestCommitError> {
    mutate_writable_volumes(id, |volumes| {
        if volumes.iter().any(|volume| volume.path == record.path) {
            return Err("That disk is already connected to this Mac.".to_string());
        }
        volumes.push(record);
        Ok(())
    })
}

pub fn replace_writable_volume(id: &str, record: &WritableVolume) -> Result<VmProfile, String> {
    replace_writable_volume_checked(id, record).map_err(Into::into)
}
pub fn replace_writable_volume_checked(
    id: &str,
    record: &WritableVolume,
) -> Result<VmProfile, ManifestCommitError> {
    mutate_writable_volumes(id, |volumes| {
        match volumes.iter_mut().find(|volume| volume.path == record.path) {
            Some(existing) => {
                *existing = record.clone();
                Ok(())
            }
            None => Err("That disk is not connected to this Mac.".to_string()),
        }
    })
}

pub fn find_writable_volume(profile: &VmProfile, path: &str) -> Result<WritableVolume, String> {
    profile
        .writable_volumes
        .iter()
        .find(|volume| volume.path == path)
        .cloned()
        .ok_or_else(|| "That disk is not connected to this Mac.".to_string())
}

/// Forget a writable volume, optionally deleting its image.
///
/// A handed-over volume is refused: its contents are sitting in a host folder the
/// user is still working in, and forgetting the volume would strand them.
pub fn forget_writable_volume(
    id: &str,
    path: &str,
    delete_image: bool,
) -> Result<VmProfile, String> {
    let storage_lock = lock_storage(id)?;
    forget_writable_volume_with_lock(id, path, delete_image, &storage_lock)
}

pub fn forget_writable_volume_with_lock(
    id: &str,
    path: &str,
    delete_image: bool,
    _storage_lock: &StorageLock,
) -> Result<VmProfile, String> {
    let profile = get_profile(id)?;
    let record = find_writable_volume(&profile, path)?;
    if record.is_handed_over() {
        return Err(
            "This disk is open on this computer. Put it back on the Mac before disconnecting it."
                .to_string(),
        );
    }
    if record.has_retained_recovery() {
        return Err(format!(
            "'{}' still has saved host changes. Retry them or explicitly discard them before removing this disk.",
            record.label
        ));
    }
    let updated = mutate_writable_volumes(id, |volumes| {
        volumes.retain(|volume| volume.path != path);
        Ok(())
    })?;
    if delete_image {
        remove_bundle_owned_volume_image(id, path);
    }
    Ok(updated)
}

pub(super) fn remove_bundle_owned_volume_image(id: &str, path: &str) {
    // Only ever this Mac's own bundle. A Library working copy, local copy, or Work Disk
    // is VM-owned; external user files and cache entries are not ours to delete.
    let vm_dir = writable_volumes_dir(id);
    let vm_dir = vm_dir.canonicalize().unwrap_or(vm_dir);
    let image = PathBuf::from(path);
    let resolved = image.canonicalize().unwrap_or(image);
    if resolved.starts_with(&vm_dir) {
        let _ = fs::remove_file(&resolved);
    }
}

/// Drop any `session_only` writable volumes from the manifest and remove their bundle copies.
///
/// Called when a running Mac is reaped and (via `prune_session_only_volumes_with_lock`) before
/// launch, so crash or Force Stop leftovers cannot survive into the next boot.
pub fn prune_session_only_volumes(id: &str) -> Result<VmProfile, String> {
    let storage_lock = lock_storage(id)?;
    prune_session_only_volumes_with_lock(id, &storage_lock)
}

pub fn prune_session_only_volumes_with_lock(
    id: &str,
    _storage_lock: &StorageLock,
) -> Result<VmProfile, String> {
    let profile = get_profile(id)?;
    let stale_paths: Vec<String> = profile
        .writable_volumes
        .iter()
        .filter(|volume| volume.session_only)
        .map(|volume| volume.path.clone())
        .collect();
    if stale_paths.is_empty() {
        return Ok(profile);
    }
    let updated = mutate_writable_volumes(id, |volumes| {
        volumes.retain(|volume| !volume.session_only);
        Ok(())
    })?;
    for path in &stale_paths {
        remove_bundle_owned_volume_image(id, path);
    }
    Ok(updated)
}

/// Remove one detached session-only volume record and its bundle-owned image.
/// Deliberately refuses to remove persistent (`session_only == false`) volumes.
pub fn remove_session_only_volume_with_lock(
    id: &str,
    path: &str,
    _storage_lock: &StorageLock,
) -> Result<VmProfile, String> {
    let profile = get_profile(id)?;
    let removable = profile
        .writable_volumes
        .iter()
        .any(|volume| volume.session_only && volume.path == path);
    if !removable {
        return Ok(profile);
    }
    let updated = mutate_writable_volumes(id, |volumes| {
        volumes.retain(|volume| !(volume.session_only && volume.path == path));
        Ok(())
    })?;
    remove_bundle_owned_volume_image(id, path);
    Ok(updated)
}

/// Explicitly abandon saved host edits without permitting an arbitrary recorded path to be
/// deleted. The folder is staged first and restored if the manifest commit fails, so either the
/// retry association or the artifact survives every persistence boundary.
pub fn discard_retained_handover(id: &str, path: &str) -> Result<VmProfile, String> {
    let _storage_lock = lock_storage(id)?;
    let profile = get_profile(id)?;
    let record = find_writable_volume(&profile, path)?;
    let retained = record
        .retained_handover_dir
        .as_deref()
        .map(PathBuf::from)
        .ok_or_else(|| format!("'{}' has no saved host changes to discard.", record.label))?;
    let root = vm_dir_for(id).join("handover");
    let resolved_root = root.canonicalize().unwrap_or_else(|_| root.clone());
    let within_recovery = if retained.exists() {
        retained
            .canonicalize()
            .map(|resolved| resolved.starts_with(&resolved_root) && resolved != resolved_root)
            .unwrap_or(false)
    } else {
        // Missing is a supported explicit resolution, but only for the exact recovery parent;
        // canonicalizing that existing parent also normalizes macOS /var -> /private/var.
        retained
            .parent()
            .and_then(|parent| parent.canonicalize().ok())
            .is_some_and(|parent| parent == resolved_root)
    };
    if !within_recovery {
        return Err(format!(
            "The saved-change path for '{}' is outside this Mac's recovery area. It was not deleted; preserve it manually and repair the profile.",
            record.label
        ));
    }

    let staged = retained.with_file_name(format!(
        ".discarding-{}-{}",
        retained
            .file_name()
            .and_then(|name| name.to_str())
            .unwrap_or("recovery"),
        std::process::id()
    ));
    let staged_artifact = retained.exists();
    if staged_artifact {
        fs::rename(&retained, &staged)
            .map_err(|error| format!("Could not stage the saved changes for discard: {}", error))?;
    }
    let cleanup = crate::nvram_ownership::PreparedPath::capture(&staged);
    let updated = mutate_writable_volumes(id, |volumes| {
        let current = volumes
            .iter_mut()
            .find(|volume| volume.path == path)
            .ok_or_else(|| "That disk is not connected to this Mac.".to_string())?;
        current.retained_handover_dir = None;
        current.retained_baseline_sha256 = None;
        Ok(())
    });
    let updated = match updated {
        Ok(updated) => updated,
        Err(error) if error.preserve_preparation() => {
            return Err(format!(
                "{}. Saved changes remain staged at {}.",
                error,
                staged.display()
            ))
        }
        Err(error)
            if staged_artifact
                && cleanup.as_ref().is_some_and(|w| w.unchanged())
                && fs::symlink_metadata(&retained)
                    .is_err_and(|e| e.kind() == std::io::ErrorKind::NotFound) =>
        {
            return match fs::rename(&staged, &retained) {
                Ok(()) => Err(format!(
                    "Could not save the discard: {}. The saved changes were restored.",
                    error
                )),
                Err(rollback) => Err(format!(
                    "Could not save the discard ({}) or restore the staged changes ({}). They remain at {}.",
                    error,
                    rollback,
                    staged.display()
                )),
            };
        }
        Err(error) => return Err(error.into()),
    };
    if staged_artifact {
        if !cleanup.as_ref().is_some_and(|w| w.unchanged()) {
            return Err(format!("Saved changes were disassociated; staged identity changed, so contents remain at {}.", staged.display()));
        }
        fs::remove_dir_all(&staged).map_err(|error| {
            format!(
                "The saved changes were disassociated, but cleanup failed. They remain at {}: {}",
                staged.display(),
                error
            )
        })?;
    }
    Ok(updated)
}
