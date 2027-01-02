use super::*;
use std::collections::{HashMap, HashSet};
use std::os::fd::AsRawFd;

pub const SPARE_BASELINE_FILE: &str = ".spare-baseline.json";
const MAX_HASHED_BASELINE_BYTES: u64 = 64 * 1024 * 1024;

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct SpareFileFingerprint {
    pub relative_path: String,
    pub bytes: u64,
    pub mtime_ns: i128,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub sha256: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct SpareBaseline {
    pub created_at: String,
    pub prefs_sha256: String,
    pub nvram_state_present: bool,
    pub files: Vec<SpareFileFingerprint>,
}

fn file_mtime_ns(meta: &fs::Metadata) -> i128 {
    i128::from(meta.mtime()) * 1_000_000_000 + i128::from(meta.mtime_nsec())
}

fn sha256_file(path: &Path) -> Result<String, String> {
    disk_sha256(path)
}

fn fingerprint_file(bundle: &Path, path: &Path) -> Result<SpareFileFingerprint, String> {
    let rel = path
        .strip_prefix(bundle)
        .map_err(|_| format!("File '{}' is outside the Spare Mac bundle.", path.display()))?;
    let meta = fs::symlink_metadata(path)
        .map_err(|e| format!("Could not inspect '{}': {}", path.display(), e))?;
    if meta.file_type().is_symlink() || !meta.is_file() {
        return Err(format!(
            "Spare Mac file '{}' must be a regular file.",
            path.display()
        ));
    }
    let sha256 = if meta.len() <= MAX_HASHED_BASELINE_BYTES {
        Some(sha256_file(path)?)
    } else {
        None
    };
    Ok(SpareFileFingerprint {
        relative_path: rel.to_string_lossy().into_owned(),
        bytes: meta.len(),
        mtime_ns: file_mtime_ns(&meta),
        sha256,
    })
}

fn collect_spare_writable_paths<'a>(profile: &'a VmProfile, pf: Option<&'a crate::prefs::PrefsFile>) -> Vec<PathBuf> {
    let mut paths = Vec::new();
    let is_disposable_newworld_source = profile.machine_target == "newworld"
        && !profile.has_persistent_newworld_disk()
        && profile.active_boot_partition.is_none();
    if !is_disposable_newworld_source {
        for disk in &profile.disk_paths {
            if !disk.is_empty() {
                paths.push(PathBuf::from(disk));
            }
        }
    }
    if let Some(sys) = profile.system_disk.as_deref().filter(|s| !s.is_empty()) {
        paths.push(PathBuf::from(sys));
    }
    if let Some(ex) = profile.exchange_disk.as_deref().filter(|s| !s.is_empty()) {
        paths.push(PathBuf::from(ex));
    }
    for vol in &profile.writable_volumes {
        if !vol.path.is_empty() {
            paths.push(PathBuf::from(&vol.path));
        }
    }
    if let Some(prefs) = pf {
        for entry in &prefs.entries {
            if matches!(entry.key.as_str(), "disk" | "floppy" | "scsi" | "ata")
                && !entry.value.trim().is_empty()
            {
                paths.push(PathBuf::from(entry.value.trim()));
            }
        }
    }
    paths
}

fn collect_readonly_media_paths<'a>(profile: &'a VmProfile, pf: Option<&'a crate::prefs::PrefsFile>) -> Vec<PathBuf> {
    let mut paths = Vec::new();
    let is_disposable_newworld_source = profile.machine_target == "newworld"
        && !profile.has_persistent_newworld_disk()
        && profile.active_boot_partition.is_none();
    if is_disposable_newworld_source {
        for disk in &profile.disk_paths {
            if !disk.is_empty() {
                paths.push(PathBuf::from(disk));
            }
        }
    }
    if !profile.cd_path.is_empty() {
        paths.push(PathBuf::from(&profile.cd_path));
    }
    if let Some(inst) = profile.installer_media.as_deref().filter(|s| !s.is_empty()) {
        paths.push(PathBuf::from(inst));
    }
    if let Some(opt) = profile.runtime_optical_media.as_deref().filter(|s| !s.is_empty()) {
        paths.push(PathBuf::from(opt));
    }
    if !profile.rom_path.is_empty() && !profile.rom_path.starts_with("@asset:") {
        paths.push(PathBuf::from(&profile.rom_path));
    }
    if let Some(rom) = profile.rom_override.as_deref().filter(|s| !s.is_empty()) {
        paths.push(PathBuf::from(rom));
    }
    if let Some(prefs) = pf {
        for entry in &prefs.entries {
            if entry.key == "cdrom" && !entry.value.trim().is_empty() {
                paths.push(PathBuf::from(entry.value.trim()));
            }
        }
    }
    paths
}

fn other_profile_media_identities(
    exclude_ids: &[&str],
    profiles: &[VmProfile],
) -> (Vec<PathBuf>, HashSet<(u64, u64)>, HashSet<PathBuf>) {
    let mut other_bundles = Vec::new();
    let mut other_inodes = HashSet::new();
    let mut other_paths = HashSet::new();

    for other in profiles.iter().filter(|p| !exclude_ids.contains(&p.id.as_str())) {
        let bundle = vm_dir_for(&other.id);
        let canon_bundle = bundle.canonicalize().unwrap_or(bundle);
        other_bundles.push(canon_bundle);

        let other_prefs = crate::prefs::load_prefs(&vm_dir_for(&other.id).join("prefs")).ok();
        for p in collect_spare_writable_paths(other, other_prefs.as_ref()) {
            if let Ok(canon) = p.canonicalize() {
                other_paths.insert(canon);
            } else {
                other_paths.insert(p.clone());
            }
            if let Ok(meta) = fs::metadata(&p) {
                other_inodes.insert((meta.dev(), meta.ino()));
            }
        }
    }
    (other_bundles, other_inodes, other_paths)
}

fn verify_bundle_ancestors_no_symlinks_or_parent(
    path: &Path,
    expected_bundle: &Path,
) -> Result<(), String> {
    if path
        .components()
        .any(|c| matches!(c, std::path::Component::ParentDir))
    {
        return Err(format!(
            "Refusing parent-traversal writable disk path '{}'.",
            path.display()
        ));
    }
    let rel = path.strip_prefix(expected_bundle).map_err(|_| {
        format!(
            "Refusing external writable disk '{}' outside Mac bundle '{}'.",
            path.display(),
            expected_bundle.display()
        )
    })?;
    let bundle_meta = fs::symlink_metadata(expected_bundle).map_err(|e| {
        format!(
            "Could not inspect Spare Mac bundle '{}': {}",
            expected_bundle.display(),
            e
        )
    })?;
    if bundle_meta.file_type().is_symlink() || !bundle_meta.is_dir() {
        return Err(format!(
            "Refusing non-directory or symlinked Spare Mac bundle '{}'.",
            expected_bundle.display()
        ));
    }
    let mut cur = expected_bundle.to_path_buf();
    let comps: Vec<_> = rel.components().collect();
    if comps.len() > 1 {
        for comp in &comps[..comps.len() - 1] {
            cur.push(comp);
            let meta = fs::symlink_metadata(&cur).map_err(|e| {
                format!(
                    "Could not inspect directory '{}' in writable disk path: {}",
                    cur.display(),
                    e
                )
            })?;
            if meta.file_type().is_symlink() || !meta.is_dir() {
                return Err(format!(
                    "Refusing symlinked directory '{}' in writable disk path '{}'.",
                    cur.display(),
                    path.display()
                ));
            }
        }
    }
    Ok(())
}

fn verify_private_writable_path(
    path: &Path,
    expected_bundle: &Path,
    expected_bundle_canon: &Path,
    other_bundles: &[PathBuf],
    other_inodes: &HashSet<(u64, u64)>,
    other_paths: &HashSet<PathBuf>,
    seen_inodes: &mut HashMap<(u64, u64), PathBuf>,
    check_flock: bool,
) -> Result<(), String> {
    verify_bundle_ancestors_no_symlinks_or_parent(path, expected_bundle)?;
    let sym_meta = fs::symlink_metadata(path).map_err(|e| {
        format!(
            "Writable disk '{}' is missing or inaccessible: {}",
            path.display(),
            e
        )
    })?;
    if sym_meta.file_type().is_symlink() {
        return Err(format!(
            "Refusing symlinked writable disk '{}'; Spare Mac requires private regular files.",
            path.display()
        ));
    }
    if !sym_meta.is_file() {
        return Err(format!(
            "Writable disk '{}' is not a regular file.",
            path.display()
        ));
    }
    if sym_meta.nlink() != 1 {
        return Err(format!(
            "Refusing aliased or hardlinked writable disk '{}' (link count {}).",
            path.display(),
            sym_meta.nlink()
        ));
    }
    let canon = path.canonicalize().map_err(|e| {
        format!(
            "Could not resolve writable disk '{}': {}",
            path.display(),
            e
        )
    })?;
    if !canon.starts_with(expected_bundle_canon) {
        return Err(format!(
            "Refusing external writable disk '{}' outside Mac bundle '{}'.",
            path.display(),
            expected_bundle.display()
        ));
    }
    if other_bundles.iter().any(|b| canon.starts_with(b)) || other_paths.contains(&canon) {
        return Err(format!(
            "Refusing shared writable disk '{}' that belongs to another Mac.",
            path.display()
        ));
    }
    let dev_ino = (sym_meta.dev(), sym_meta.ino());
    if other_inodes.contains(&dev_ino) {
        return Err(format!(
            "Refusing aliased writable disk '{}' sharing backing storage with another Mac.",
            path.display()
        ));
    }
    if let Some(prev) = seen_inodes.get(&dev_ino) {
        if *prev != canon {
            return Err(format!(
                "Refusing aliased writable disks '{}' and '{}' sharing one inode.",
                prev.display(),
                canon.display()
            ));
        }
    } else {
        seen_inodes.insert(dev_ino, canon.clone());
    }
    if check_flock {
        use std::os::unix::fs::OpenOptionsExt;
        let file = OpenOptions::new()
            .read(true)
            .write(true)
            .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC)
            .open(&canon)
            .map_err(|e| format!("Writable disk '{}' cannot be opened read-write: {}", path.display(), e))?;
        if unsafe { libc::flock(file.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } != 0 {
            return Err(format!(
                "Writable disk '{}' is currently leased by another process.",
                path.display()
            ));
        }
    }
    Ok(())
}

fn check_bundle_has_no_dirty_artifacts(bundle: &Path) -> Result<(), String> {
    if bundle.join(crate::newclassic_snapshot::STAGING_FILE).exists() {
        return Err("This Mac has an unfinished New Classic snapshot staging file.".into());
    }
    if fs::symlink_metadata(bundle.join(crate::native_launcher::LAUNCH_RECEIPT_FILE)).is_ok() {
        return Err("This Mac is running or has an uncleaned launch receipt from a previous run.".into());
    }
    if let Ok(sock_raw) = fs::read_to_string(bundle.join("rpc_socket")) {
        let sock_path = sock_raw.trim();
        if !sock_path.is_empty() && std::os::unix::net::UnixStream::connect(sock_path).is_ok() {
            return Err("This Mac still has an active RPC endpoint.".into());
        }
    }

    for entry in fs::read_dir(bundle)
        .map_err(|e| format!("Could not inspect Mac bundle '{}': {}", bundle.display(), e))?
    {
        let entry = entry.map_err(|e| e.to_string())?;
        let name = entry.file_name();
        let Some(name_str) = name.to_str() else {
            continue;
        };
        if name_str.starts_with(".nvram-recovery.")
            || name_str.starts_with(".nvram-reset.")
            || name_str.starts_with(".deleting-")
            || name_str.starts_with(".exchange-hfs-home-")
            || name_str.starts_with(".volume-hfs-home-")
            || matches!(
                name_str,
                ".policy-migrations"
                    | ".profile-migration.pending"
                    | ".storage-transition.pending"
                    | ".exchange.dsk.importing"
            )
        {
            return Err(format!(
                "This Mac has an unsettled recovery or staging artifact ({name_str}). Settle it before creating a Spare Mac."
            ));
        }
    }

    let volumes_dir = bundle.join("volumes");
    if volumes_dir.is_dir() {
        for entry in fs::read_dir(&volumes_dir)
            .map_err(|e| format!("Could not inspect volumes folder: {}", e))?
        {
            let entry = entry.map_err(|e| e.to_string())?;
            let Some(name_str) = entry.file_name().to_str().map(str::to_string) else {
                continue;
            };
            if name_str.starts_with(".volume-hfs-home-")
                || name_str == ".work.dsk.creating.dmg"
                || (name_str.starts_with('.') && name_str != ".DS_Store")
            {
                return Err(format!(
                    "This Mac has an unfinished volume staging file ({name_str})."
                ));
            }
        }
    }

    let overlays_dir = crate::snapshots::restore_overlays_dir(bundle);
    if overlays_dir.is_dir()
        && fs::read_dir(&overlays_dir)
            .map(|mut it| it.next().is_some())
            .unwrap_or(true)
    {
        return Err("This Mac has unsettled snapshot restore overlays.".into());
    }

    Ok(())
}

fn require_source_clean_for_spare(
    source: &VmProfile,
    source_dir: &Path,
    profiles: &[VmProfile],
) -> Result<(), String> {
    if source.newworld_boot_role.as_deref() == Some(NEWWORLD_BOOT_TARGET_FAILED) {
        return Err(
            "This Mac's last startup did not finish cleanly. Repair or start it cleanly first."
                .into(),
        );
    }
    if source.native_nvram_device.is_some() {
        crate::nvram_ownership::require_settled_bundle(source_dir, "create a Spare Mac")?;
        crate::nvram_ownership::admit_profile_launch(
            source_dir,
            source.native_nvram_device.as_deref(),
            source.native_nvram_disabled,
        )
        .map_err(|e| format!("Cannot create a Spare Mac while PRAM state is unsettled: {e}"))?;
    } else {
        crate::nvram_ownership::require_legacy_bundle(source_dir, "create a Spare Mac")?;
    }
    if crate::snapshots::has_suspended_snapshot(&crate::snapshots::snapshots_root(source_dir))? {
        return Err(
            "Cannot create a Spare Mac from a suspended Mac. Resume and shut down this Mac first, or delete its Suspended snapshot."
                .into(),
        );
    }
    check_bundle_has_no_dirty_artifacts(source_dir)?;

    if let Some(exchange) = source.exchange_disk.as_deref() {
        if crate::volumes::has_native_recovery_state(source_dir, Path::new(exchange))
            || crate::volumes::has_native_recovery_state(
                source_dir,
                &source_dir.join(".exchange.dsk.importing"),
            )
        {
            return Err(
                "This Mac's Removable Disk has an unfinished host transfer. Finish or discard it before creating a Spare Mac."
                    .into(),
            );
        }
    }

    for volume in &source.writable_volumes {
        let label = &volume.label;
        if volume.session_only {
            return Err(format!(
                "“{label}” is a session-only disk that has not been cleaned up yet."
            ));
        }
        if volume.is_handed_over() {
            return Err(format!(
                "“{label}” is open on this computer. Put it back first, then create a Spare Mac."
            ));
        }
        if volume.has_retained_recovery() {
            return Err(format!(
                "“{label}” has changes that are not back on the disk yet. Put them back or discard them first, then create a Spare Mac."
            ));
        }
        if volume.host_ownership_uncertain
            || crate::volumes::has_native_recovery_state(source_dir, Path::new(&volume.path))
        {
            return Err(format!(
                "macOS did not confirm that it released “{label}”. Reconcile it first, then create a Spare Mac."
            ));
        }
    }

    let source_prefs = crate::prefs::load_prefs(&source_dir.join("prefs")).ok();
    let source_canon = source_dir
        .canonicalize()
        .unwrap_or_else(|_| source_dir.to_path_buf());
    let (other_bundles, other_inodes, other_paths) =
        other_profile_media_identities(&[source.id.as_str()], profiles);
    let mut seen_inodes = HashMap::new();

    for path in collect_spare_writable_paths(source, source_prefs.as_ref()) {
        verify_private_writable_path(
            &path,
            source_dir,
            &source_canon,
            &other_bundles,
            &other_inodes,
            &other_paths,
            &mut seen_inodes,
            true,
        )?;
    }

    for ro_path in collect_readonly_media_paths(source, source_prefs.as_ref()) {
        if let Ok(canon) = ro_path.canonicalize() {
            if other_paths.contains(&canon) {
                return Err(format!(
                    "Media '{}' is a writable disk owned by another Mac.",
                    ro_path.display()
                ));
            }
            if let Ok(meta) = fs::metadata(&canon) {
                if other_inodes.contains(&(meta.dev(), meta.ino())) {
                    return Err(format!(
                        "Media '{}' aliases a writable disk owned by another Mac.",
                        ro_path.display()
                    ));
                }
            }
        }
    }

    Ok(())
}

fn copy_spare_bundle_dir(src: &Path, dst: &Path) -> Result<(), String> {
    copy_spare_bundle_dir_inner(src, dst, true)
}

fn copy_spare_bundle_dir_inner(src: &Path, dst: &Path, bundle_root: bool) -> Result<(), String> {
    fs::create_dir_all(dst)
        .map_err(|e| format!("Failed to create Spare Mac folder '{}': {}", dst.display(), e))?;
    for entry in fs::read_dir(src)
        .map_err(|e| format!("Failed to read source Mac folder '{}': {}", src.display(), e))?
    {
        let entry = entry.map_err(|e| e.to_string())?;
        let name = entry.file_name();
        let name_str = name.to_str();
        if bundle_root
            && matches!(
                name_str,
                Some(
                    "last_run.log"
                        | "logs"
                        | "rpc_socket"
                        | ".storage.lock"
                        | ".policy-migrations"
                        | ".profile-migration.pending"
                        | ".storage-transition.pending"
                        | "nvram-state"
                        | crate::newclassic_snapshot::SNAPSHOT_FILE
                        | crate::newclassic_snapshot::STAGING_FILE
                        | "handover"
                        | "unclassic"
                        | "unclassic-apps.dsk"
                        | "snapshots"
                        | "backups"
                        | "launch-receipt.json"
                        | "rom-launch-provenance.json"
                        | "software-update-schedule.json"
                        | SPARE_BASELINE_FILE
                )
            )
        {
            continue;
        }
        let src_path = entry.path();
        let meta = fs::symlink_metadata(&src_path)
            .map_err(|e| format!("Failed to inspect '{}': {}", src_path.display(), e))?;
        if meta.file_type().is_symlink() {
            return Err(format!(
                "Refusing symlink '{}' inside Mac bundle when creating a Spare Mac.",
                src_path.display()
            ));
        }
        let dst_path = dst.join(&name);
        if meta.is_dir() {
            copy_spare_bundle_dir_inner(&src_path, &dst_path, false)?;
        } else if meta.is_file() {
            #[cfg(target_os = "macos")]
            {
                let src_c = CString::new(src_path.as_os_str().as_bytes())
                    .map_err(|e| format!("Invalid path '{}': {e}", src_path.display()))?;
                let dst_c = CString::new(dst_path.as_os_str().as_bytes())
                    .map_err(|e| format!("Invalid path '{}': {e}", dst_path.display()))?;
                let ret = unsafe { clonefile(src_c.as_ptr(), dst_c.as_ptr(), 0) };
                if ret != 0 {
                    fs::copy(&src_path, &dst_path).map_err(|e| {
                        format!("Failed to copy '{}': {}", src_path.display(), e)
                    })?;
                }
            }
            #[cfg(not(target_os = "macos"))]
            {
                fs::copy(&src_path, &dst_path)
                    .map_err(|e| format!("Failed to copy '{}': {}", src_path.display(), e))?;
            }
        }
    }
    Ok(())
}

fn set_single_pref(pf: &mut crate::prefs::PrefsFile, key: &str, value: &str) {
    pf.remove_all(key);
    pf.set(key, value);
}

fn pref_is_off(val: &str) -> bool {
    matches!(
        val.trim().to_ascii_lowercase().as_str(),
        "off" | "false" | "0" | "no"
    )
}

/// Strip all host capability grants, network access, host shares, clipboard,
/// redirects, and host service preferences from a Spare Mac's `prefs` file.
pub fn strip_spare_prefs(
    pf: &mut crate::prefs::PrefsFile,
    spare_name: &str,
    machine_target: &str,
    is_native_separate_newworld: bool,
    transport: ConsoleTransport,
) {
    set_single_pref(pf, "title", &display_title(spare_name));
    if machine_target == "newworld" {
        normalize_newworld_prefs(pf);
        if is_native_separate_newworld {
            set_single_pref(pf, "nocdrom", "true");
        }
    }
    apply_console_transport_prefs(pf, transport);

    // Camera & Microphone
    pf.remove_all("camera");
    pf.remove_all("cameradevice");
    pf.remove_all("soundin");
    pf.remove_all("soundindevice");
    pf.remove_all("soundingain");

    // Networking, SheepSSL, and host-port printer.
    // Set explicit empty `ether` so `normalize_newworld_prefs` never backfills `slirp`.
    set_single_pref(pf, "ether", "");
    set_single_pref(pf, "nonet", "true");
    pf.remove_all("ethernet_adapter");
    pf.remove_all("sheepssl");
    pf.remove_all("sheepssl_simplify");
    set_single_pref(pf, "printer", "off");
    pf.remove_all("printer_dir");

    // Redirects & serial ports
    pf.remove_all("redir");
    set_single_pref(pf, "seriala", "/dev/null");
    set_single_pref(pf, "serialb", "/dev/null");

    // Host clipboard & Shared Folders (must be explicit false so SheepShaver never defaults to "/")
    set_single_pref(pf, "noclipboard", "true");
    set_single_pref(pf, "extfs", "false");
    pf.remove_all("extfs_root");

    // Inherited host services & Seamless Desktop window sharing
    set_single_pref(pf, "hybrid", "false");
    set_single_pref(pf, "webview", "false");
    pf.remove_all("webview_profile");
    set_single_pref(pf, "seamless", "false");
}

fn verify_spare_prefs_isolated(pf: &crate::prefs::PrefsFile) -> Result<(), String> {
    if pf.get_all("camera").iter().any(|v| !pref_is_off(v))
        || pf.get_all("cameradevice").iter().any(|v| !v.trim().is_empty())
    {
        return Err("Spare Mac refused: camera must be disabled.".into());
    }
    if pf.get_all("soundin").iter().any(|v| !pref_is_off(v))
        || pf.get_all("soundindevice").iter().any(|v| !v.trim().is_empty())
        || pf.get_all("soundingain").iter().any(|v| !v.trim().is_empty())
    {
        return Err("Spare Mac refused: microphone must be disabled.".into());
    }
    let nonet = pf.get_all("nonet");
    if nonet.len() != 1
        || nonet[0].trim().to_ascii_lowercase() != "true"
        || pf.get_all("ether").iter().any(|v| !v.trim().is_empty())
        || pf.get_all("ethernet_adapter").iter().any(|v| !v.trim().is_empty())
    {
        return Err("Spare Mac refused: networking must be disabled.".into());
    }
    if pf.get_all("sheepssl").iter().any(|v| !pref_is_off(v))
        || pf.get_all("sheepssl_simplify").iter().any(|v| !pref_is_off(v))
    {
        return Err("Spare Mac refused: SheepSSL must be disabled.".into());
    }
    let printer = pf.get_all("printer");
    if printer.len() != 1
        || printer[0].trim().to_ascii_lowercase() != "off"
        || pf.get_all("printer_dir").iter().any(|v| !v.trim().is_empty())
    {
        return Err("Spare Mac refused: host printer integration must be disabled.".into());
    }
    if !pf.get_all("redir").is_empty() {
        return Err("Spare Mac refused: network redirects must be disabled.".into());
    }
    for key in ["seriala", "serialb"] {
        for val in pf.get_all(key) {
            let trimmed = val.trim();
            if !trimmed.is_empty() && trimmed != "/dev/null" {
                return Err(format!("Spare Mac refused: serial redirect '{key}' must be disabled."));
            }
        }
    }
    let noclipboard = pf.get_all("noclipboard");
    if noclipboard.len() != 1 || noclipboard[0].trim().to_ascii_lowercase() != "true" {
        return Err("Spare Mac refused: clipboard sharing must be disabled.".into());
    }
    let extfs = pf.get_all("extfs");
    if extfs.len() != 1
        || extfs[0].trim().to_ascii_lowercase() != "false"
        || !pf.get_all("extfs_root").is_empty()
    {
        return Err("Spare Mac refused: shared folders must be disabled.".into());
    }
    if pf.get_all("hybrid").iter().any(|v| !pref_is_off(v))
        || pf.get_all("webview").iter().any(|v| !pref_is_off(v))
        || pf.get_all("webview_profile").iter().any(|v| !v.trim().is_empty())
    {
        return Err("Spare Mac refused: host service bridges must be disabled.".into());
    }
    if pf.get_all("seamless").iter().any(|v| !pref_is_off(v)) {
        return Err("Spare Mac refused: seamless mode must be disabled.".into());
    }
    Ok(())
}

fn verify_spare_profile_capabilities_disabled(profile: &VmProfile) -> Result<(), String> {
    if !profile.disposable {
        return Err("Expected a disposable Spare Mac profile.".into());
    }
    if profile.camera_enabled || profile.camera_device.is_some() {
        return Err("Spare Mac refused: camera grant is enabled.".into());
    }
    if profile.microphone_enabled || profile.microphone_device.is_some() {
        return Err("Spare Mac refused: microphone grant is enabled.".into());
    }
    if profile.allow_mcp_automation {
        return Err("Spare Mac refused: automation (MCP) is enabled.".into());
    }
    if profile.unclassic.is_some() {
        return Err("Spare Mac refused: UnClassic host companion is enabled.".into());
    }
    if profile.printer_open_preview == Some(true) {
        return Err("Spare Mac refused: printer Preview grant is enabled.".into());
    }
    if profile.seamless {
        return Err("Spare Mac refused: seamless mode must be off on a Spare Mac.".into());
    }
    Ok(())
}

fn collect_bundle_files_recursive(
    dir: &Path,
    other_paths: &mut HashSet<PathBuf>,
    other_inodes: &mut HashSet<(u64, u64)>,
) {
    let Ok(entries) = fs::read_dir(dir) else {
        return;
    };
    for entry in entries.flatten() {
        let p = entry.path();
        if let Ok(canon) = p.canonicalize() {
            other_paths.insert(canon);
        }
        if let Ok(sym_meta) = fs::symlink_metadata(&p) {
            if sym_meta.is_dir() && !sym_meta.file_type().is_symlink() {
                collect_bundle_files_recursive(&p, other_paths, other_inodes);
                continue;
            }
        }
        if let Ok(meta) = fs::metadata(&p) {
            if meta.is_file() {
                other_inodes.insert((meta.dev(), meta.ino()));
            }
        }
    }
}

fn verify_spare_isolation(
    profile: &VmProfile,
    bundle_dir: &Path,
    pf: &crate::prefs::PrefsFile,
    source_dir_hint: Option<&Path>,
    profiles: &[VmProfile],
) -> Result<(), String> {
    verify_spare_profile_capabilities_disabled(profile)?;
    verify_spare_prefs_isolated(pf)?;
    if pf.get(crate::machine_capability::PREF_KEY) != crate::machine_capability::pref_value(profile) {
        return Err("Spare Mac refused: machine_capability preference drifted from profile.".into());
    }

    let bundle_canon = bundle_dir.canonicalize().map_err(|e| {
        format!(
            "Could not resolve Spare Mac bundle '{}': {}",
            bundle_dir.display(),
            e
        )
    })?;
    let exclude_ids = [profile.id.as_str()];
    let (mut other_bundles, mut other_inodes, mut other_paths) =
        other_profile_media_identities(&exclude_ids, profiles);

    if let Some(src_dir) = source_dir_hint {
        let src_canon = src_dir
            .canonicalize()
            .unwrap_or_else(|_| src_dir.to_path_buf());
        if !other_bundles.contains(&src_canon) {
            other_bundles.push(src_canon.clone());
        }
        collect_bundle_files_recursive(&src_canon, &mut other_paths, &mut other_inodes);
    }
    if let Some(src_id) = profile.spare_source_id.as_deref() {
        let src_dir = vm_dir_for(src_id);
        let src_canon = src_dir.canonicalize().unwrap_or(src_dir);
        if !other_bundles.contains(&src_canon) {
            other_bundles.push(src_canon.clone());
        }
        // Collect every file inside source bundle (including subdirectories like disks/ and
        // volumes/) so even unreferenced files cannot be aliased via hardlink or symlink.
        collect_bundle_files_recursive(&src_canon, &mut other_paths, &mut other_inodes);
    }

    let mut seen_inodes = HashMap::new();
    for path in collect_spare_writable_paths(profile, Some(pf)) {
        verify_private_writable_path(
            &path,
            bundle_dir,
            &bundle_canon,
            &other_bundles,
            &other_inodes,
            &other_paths,
            &mut seen_inodes,
            false,
        )?;
    }

    for ro_path in collect_readonly_media_paths(profile, Some(pf)) {
        if let Ok(canon) = ro_path.canonicalize() {
            if other_paths.contains(&canon) {
                return Err(format!(
                    "Spare Mac refused: media '{}' aliases a writable disk owned by another Mac.",
                    ro_path.display()
                ));
            }
            if let Ok(meta) = fs::metadata(&canon) {
                if other_inodes.contains(&(meta.dev(), meta.ino())) {
                    return Err(format!(
                        "Spare Mac refused: media '{}' shares an inode with a writable disk owned by another Mac.",
                        ro_path.display()
                    ));
                }
            }
        }
    }

    Ok(())
}

/// Recheck effective Spare Mac permissions and disk isolation at launch time.
pub fn recheck_spare_mac_at_launch(
    profile: &VmProfile,
    bundle_dir: &Path,
    pf: &crate::prefs::PrefsFile,
) -> Result<(), String> {
    if !profile.disposable {
        return Ok(());
    }
    let profiles = load_manifest();
    let source_dir = profile.spare_source_id.as_deref().map(vm_dir_for);
    verify_spare_isolation(profile, bundle_dir, pf, source_dir.as_deref(), &profiles)
}

fn capture_spare_baseline(profile: &VmProfile, bundle_dir: &Path) -> Result<SpareBaseline, String> {
    let prefs_path = bundle_dir.join("prefs");
    let prefs_sha256 = sha256_file(&prefs_path)?;
    let nvram_state_present = fs::symlink_metadata(bundle_dir.join(crate::nvram_ownership::STATE_DIR)).is_ok();
    let pf = crate::prefs::load_prefs(&prefs_path)?;
    let mut seen_rel = HashSet::new();
    let mut files = Vec::new();
    for path in collect_spare_writable_paths(profile, Some(&pf)) {
        let fp = fingerprint_file(bundle_dir, &path)?;
        if seen_rel.insert(fp.relative_path.clone()) {
            files.push(fp);
        }
    }
    files.sort_by(|a, b| a.relative_path.cmp(&b.relative_path));
    Ok(SpareBaseline {
        created_at: now_timestamp(),
        prefs_sha256,
        nvram_state_present,
        files,
    })
}

fn write_spare_baseline(profile: &VmProfile, bundle_dir: &Path) -> Result<(), String> {
    let baseline = capture_spare_baseline(profile, bundle_dir)?;
    let bytes = serde_json::to_vec_pretty(&baseline)
        .map_err(|e| format!("Could not serialize Spare Mac baseline: {e}"))?;
    let path = bundle_dir.join(SPARE_BASELINE_FILE);
    fs::write(&path, bytes)
        .map_err(|e| format!("Could not write Spare Mac baseline: {e}"))?;
    Ok(())
}

/// Whether this disposable Spare Mac has changed since creation (booted, disks/prefs edited,
/// or snapshots/backups/files added). Fails closed (`true`) if baseline is missing or unreadable.
pub fn spare_mac_has_changes(id: &str) -> Result<bool, String> {
    require_plain_vm_id(id)?;
    let profile = get_profile(id)?;
    if !profile.disposable {
        return Err("That Mac is not a disposable Spare Mac.".into());
    }
    if profile.last_booted.is_some() {
        return Ok(true);
    }
    let bundle_dir = vm_dir_for(id);
    let baseline_path = bundle_dir.join(SPARE_BASELINE_FILE);
    let Ok(raw) = fs::read(&baseline_path) else {
        return Ok(true);
    };
    let Ok(baseline) = serde_json::from_slice::<SpareBaseline>(&raw) else {
        return Ok(true);
    };

    if fs::symlink_metadata(bundle_dir.join("last_run.log")).is_ok() {
        return Ok(true);
    }
    for dir_name in ["logs", "snapshots", "backups"] {
        let dir = bundle_dir.join(dir_name);
        if dir.is_dir()
            && fs::read_dir(&dir)
                .map(|mut it| it.next().is_some())
                .unwrap_or(true)
        {
            return Ok(true);
        }
    }
    let nvram_dir = bundle_dir.join(crate::nvram_ownership::STATE_DIR);
    let nvram_now = fs::symlink_metadata(&nvram_dir).is_ok();
    if nvram_now != baseline.nvram_state_present {
        return Ok(true);
    }
    if nvram_now && nvram_dir.join("creation-committed.json").exists() {
        return Ok(true);
    }

    let prefs_path = bundle_dir.join("prefs");
    let Ok(current_prefs_sha) = sha256_file(&prefs_path) else {
        return Ok(true);
    };
    if current_prefs_sha != baseline.prefs_sha256 {
        return Ok(true);
    }

    let Ok(pf) = crate::prefs::load_prefs(&prefs_path) else {
        return Ok(true);
    };
    let current_paths = collect_spare_writable_paths(&profile, Some(&pf));
    let mut current_fps = Vec::new();
    let mut seen_rel = HashSet::new();
    for path in current_paths {
        let Ok(fp) = fingerprint_file(&bundle_dir, &path) else {
            return Ok(true);
        };
        if seen_rel.insert(fp.relative_path.clone()) {
            current_fps.push(fp);
        }
    }
    current_fps.sort_by(|a, b| a.relative_path.cmp(&b.relative_path));
    if current_fps.len() != baseline.files.len() {
        return Ok(true);
    }
    for (now_fp, base_fp) in current_fps.iter().zip(baseline.files.iter()) {
        if now_fp.relative_path != base_fp.relative_path
            || now_fp.bytes != base_fp.bytes
            || now_fp.mtime_ns != base_fp.mtime_ns
        {
            return Ok(true);
        }
        if let (Some(now_sha), Some(base_sha)) = (&now_fp.sha256, &base_fp.sha256) {
            if now_sha != base_sha {
                return Ok(true);
            }
        }
    }

    Ok(false)
}

/// Create a cold-boot, disposable Spare Mac from a stopped, clean source Mac under exclusive
/// storage ownership. Preserves ordinary `duplicate_profile` behavior untouched.
pub fn create_spare_mac_profile(id: &str, new_name: Option<&str>) -> Result<VmProfile, String> {
    require_plain_vm_id(id)?;
    ensure_manifest_readable()?;
    let _lock = lock_storage(id)?;
    let source = get_profile(id)?;
    let source_dir = vm_dir_for(id);
    let mut vms = load_manifest();

    require_source_clean_for_spare(&source, &source_dir, &vms)?;
    // As for Duplicate: only the source Mac can recover its own interrupted package install.
    crate::package_install::recover_in_bundle(&source, &source_dir, &_lock)?;

    let spare_name = new_name
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .map(str::to_string)
        .unwrap_or_else(|| format!("{} (Spare)", source.name));
    if spare_name.chars().any(|c| c.is_control()) {
        return Err("Spare Mac name cannot contain control characters.".into());
    }

    // A source that is due its own device at its next start has a spare that starts with one: a
    // start never adds one to a Spare Mac (native_nvram_start.rs). No saved session is copied
    // into a spare, so there is none that would need the Mac without it.
    let copy_gets_device = (source.native_nvram_device.is_some() && !source.native_nvram_disabled)
        || native_nvram_due(&source);
    let new_id = make_vm_id(&spare_name);
    let dest_dir = vm_library_dir().join(&new_id);
    if fs::symlink_metadata(&dest_dir).is_ok() {
        return Err(format!("'{}' already exists.", dest_dir.display()));
    }

    let mut unpublished = UnpublishedCopy(Some(dest_dir.clone()));
    copy_spare_bundle_dir(&source_dir, &dest_dir)?;
    crate::package_install::rebind_copied_bundle(&dest_dir, &source.id, &new_id)?;

    let (copy_device, _copy_lease) = if copy_gets_device {
        match begin_native_nvram_device(&dest_dir) {
            Ok((device, lease)) => (Some(device), Some(lease)),
            Err(error) => return Err(error),
        }
    } else {
        (None, None)
    };

    let source_dir_str = source_dir.to_string_lossy().to_string();
    let dest_dir_str = dest_dir.to_string_lossy().to_string();
    let spare_transport = effective_console_transport(&source);

    let new_disk_paths: Vec<String> = source
        .disk_paths
        .iter()
        .map(|p| p.replace(&source_dir_str, &dest_dir_str))
        .collect();
    let new_cd_path = source.cd_path.replace(&source_dir_str, &dest_dir_str);

    let prefs_path = dest_dir.join("prefs");
    let mut pf = if prefs_path.exists() {
        let content = fs::read_to_string(&prefs_path)
            .map_err(|e| format!("Could not read copied Spare Mac preferences: {e}"))?;
        let rewritten = content.replace(&source_dir_str, &dest_dir_str);
        crate::prefs::PrefsFile::parse(&rewritten)
    } else {
        crate::prefs::PrefsFile::parse("")
    };
    strip_spare_prefs(
        &mut pf,
        &spare_name,
        &source.machine_target,
        source.is_native_separate_newworld(),
        spare_transport,
    );
    if source.machine_target == "newworld" {
        crate::system_architecture::apply_pref(&mut pf, &source);
        crate::machine_capability::apply_pref(&mut pf, &source);
    } else {
        pf.remove_all(crate::machine_capability::PREF_KEY);
    }
    crate::prefs::save_prefs(&prefs_path, &pf)?;

    let spare_machine_capability = (crate::machine_capability::effective(&source)
        == crate::machine_capability::ENHANCED)
        .then(|| crate::machine_capability::ENHANCED.to_string());

    let spare_installed = if copy_device.is_some() {
        source.guest_tools_installed.as_ref().and_then(|g| {
            let trimmed = crate::guest_tools::InstalledGuestTools {
                disc_version: g.disc_version,
                cert_installed: g.cert_installed,
                tz_installed: false,
            };
            if trimmed.disc_version.is_none() && !trimmed.cert_installed {
                None
            } else {
                Some(trimmed)
            }
        })
    } else {
        source.guest_tools_installed.clone()
    };

    let os93_setup_deferred = source.unverified_os93_setup().is_some();
    let spare_media_rom = source.media_rom.map(|mut mr| {
        mr.source_path = mr.source_path.replace(&source_dir_str, &dest_dir_str);
        mr
    });

    let new_profile = VmProfile {
        id: new_id,
        name: spare_name,
        rom_path: source.rom_path,
        rom_override: source.rom_override,
        media_rom: spare_media_rom,
        ram_mb: source.ram_mb,
        disk_paths: new_disk_paths,
        cd_path: new_cd_path,
        screen: source.screen,
        shared_disk_warning: None,
        os_version: source.os_version,
        os_target: source.os_target,
        machine_target: source.machine_target,
        ati_graphics: source.ati_graphics,
        graphics_adapter: source.graphics_adapter,
        graphics_choice_remembered: source.graphics_choice_remembered,
        r100_graphics: source.r100_graphics,
        graphics_policy_version: source.graphics_policy_version,
        graphics_adapter_screens: source.graphics_adapter_screens,
        seamless: false,
        microphone_enabled: false,
        microphone_device: None,
        camera_enabled: false,
        camera_device: None,
        allow_mcp_automation: false,
        hosted_opengl: source.hosted_opengl,
        host_3d_backend: source.host_3d_backend,
        disk_transfer_mode: source.disk_transfer_mode,
        auto_confirm_repair: source.auto_confirm_repair,
        printer_open_preview: Some(false),
        guest_virtual_memory: source.guest_virtual_memory,
        system_architecture: source.system_architecture,
        machine_type: source.machine_type,
        machine_capability: spare_machine_capability,
        newclassic_snapshot: None,
        description: source.description,
        created_at: Some(now_timestamp()),
        last_booted: None,
        last_modified: Some(now_timestamp()),
        installer_partition: source.installer_partition,
        installed_partition: source.installed_partition,
        active_boot_partition: source.active_boot_partition,
        storage_topology: source.storage_topology,
        installer_media: source.installer_media,
        system_disk: source
            .system_disk
            .map(|path| path.replace(&source_dir_str, &dest_dir_str)),
        runtime_optical_media: source.runtime_optical_media,
        exchange_disk: source
            .exchange_disk
            .map(|path| path.replace(&source_dir_str, &dest_dir_str)),
        exchange_disk_kind: source.exchange_disk_kind,
        exchange_disk_import: source.exchange_disk_import,
        os93_setup: None,
        os93_setup_deferred,
        newworld_boot_role: source.newworld_boot_role,
        newworld_boot_detail: source.newworld_boot_detail,
        system_disk_import: source.system_disk_import,
        system_disk_format: source.system_disk_format,
        unclassic: None,
        system_disk_bytes: source.system_disk_bytes,
        startup_sound: source.startup_sound,
        startup_sound_name: source.startup_sound_name,
        writable_volumes: duplicated_volumes(source.writable_volumes, &source_dir, &dest_dir),
        native_nvram_device: copy_device,
        native_nvram_disabled: source.native_nvram_disabled,
        guest_tools_seen: source.guest_tools_seen,
        guest_tools_installed: spare_installed,
        guest_tools_prompt_dismissed: source.guest_tools_prompt_dismissed,
        stage_guest_tools_on_next_boot: false,
        console_transport: source.console_transport,
        disposable: true,
        spare_source_id: Some(source.id),
    };

    verify_spare_isolation(&new_profile, &dest_dir, &pf, Some(&source_dir), &vms)?;
    write_spare_baseline(&new_profile, &dest_dir)?;

    vms.push(new_profile.clone());
    if let Err(error) = save_manifest_checked(&vms) {
        if error.preserve_preparation() {
            unpublished.0 = None;
        }
        return Err(error.into());
    }
    unpublished.0 = None;
    Ok(new_profile)
}

/// Discard a disposable Spare Mac. If it has changed since creation and `confirmed` is false,
/// refuses/returns `Ok(false)` without removing anything. Confirmed (or unchanged) discard
/// removes only resources owned by that copy via `delete_profile`.
pub fn discard_spare_mac_profile(id: &str, confirmed: bool) -> Result<bool, String> {
    require_plain_vm_id(id)?;
    let profile = get_profile(id)?;
    if !profile.disposable {
        return Err("Only a disposable Spare Mac can be discarded here.".into());
    }
    if !confirmed && spare_mac_has_changes(id)? {
        return Ok(false);
    }
    delete_profile(id)?;
    Ok(true)
}
