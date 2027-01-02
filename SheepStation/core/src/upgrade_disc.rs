//! Tauri-free loader, metadata mapper, and eligibility logic for the bundled
//! release-pinned SHA-256 SheepStation Upgrade Disc (`sheepstation-upgrade-disc/1`).

use serde::{Deserialize, Serialize};
use std::collections::{BTreeMap, HashSet};
use std::fs::OpenOptions;
use std::io::Read;
#[cfg(unix)]
use std::os::unix::fs::OpenOptionsExt;
use std::path::{Path, PathBuf};

use crate::installed_state;
use crate::mac_roman;
use crate::machine_capability;
use crate::native_target::NativeTarget;
use crate::nvram_ownership;
use crate::package_admission::{is_valid_package_id, is_valid_sha256_hex};
use crate::package_install;
use crate::sheeppkg_v2::{
    self, SheepStationOsVersion, UpgradeDiscCatalog, UpgradeDiscEntry, MAX_MANIFEST_BYTES,
    MAX_PACKAGE_MEDIA_BYTES, SHEEPBATCHIMAGE_PACKAGE_ID, SHEEPSTATION_OS_PACKAGE_ID,
    UPGRADE_DISC_PINNED_SHA256_KEY_ID, UPGRADE_KIND_APP, UPGRADE_KIND_OS,
};
use crate::vm::{self, VmProfile};

pub const UPGRADE_DISC_PIN_SCHEMA: &str = "sheepstation-upgrade-disc-pin/1";
pub const UPGRADE_DISC_PIN_FILENAME: &str = "upgrade-disc-pin.json";
pub const UPGRADE_DISC_CATALOG_FILENAME: &str = "upgrade-disc.json";
pub const UPGRADE_DISC_README_PATH: &str = "/OS Upgrades/Read Me (OS 9.3)";
pub const GUEST_OS_RECEIPT_PATH: &str = "/System Folder/Preferences/SheepStation OS Receipt";
pub const MAX_UPGRADE_DISC_README_BYTES: usize = 64 * 1024;
/// `currentOsVersion` of a Mac whose disk could not be checked.
pub const UNKNOWN_OS_VERSION: &str = "unknown";
pub const UPGRADE_DISC_BUNDLE_ENV: &str = "NS_UPGRADE_DISC_BUNDLE";

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct UpgradeDiscPin {
    pub schema: String,
    pub disc_id: String,
    pub target_os_version: String,
    pub verification: String,
    pub catalog_sha256: String,
    pub image_sha256: String,
    pub image_filename: String,
}

#[derive(Debug, Clone)]
pub struct LoadedUpgradeDiscBundle {
    pub dir: PathBuf,
    pub pin: UpgradeDiscPin,
    pub catalog: UpgradeDiscCatalog,
    pub catalog_bytes: Vec<u8>,
    pub media_path: PathBuf,
    pub read_me_text: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct UpgradeDiscPackageStatus {
    pub package_id: String,
    pub title: String,
    pub description: String,
    pub category: String,
    pub version: String,
    pub kind: String,
    pub default_selected: bool,
    pub installed: bool,
    pub installed_version: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct UpgradeDiscStatus {
    pub bundled_available: bool,
    pub unavailable_reason: Option<String>,
    pub disc_id: Option<String>,
    pub disc_version: Option<String>,
    /// The release on the disc, as people see it: `9.3 Beta 1`, `9.4`.
    pub target_os_version: Option<String>,
    pub catalog_sha256: Option<String>,
    /// The release on the Mac, in the same form, or [`UNKNOWN_OS_VERSION`].
    pub current_os_version: String,
    /// A SheepStation OS is installed. A newer disc can still be `eligible`.
    pub already_upgraded: bool,
    pub eligible: bool,
    pub ineligible_reason: Option<String>,
    pub read_me_text: Option<String>,
    pub guest_tools_disc_version: Option<u32>,
    pub guest_tools_available: bool,
    pub guest_tools_staged_on_next_boot: bool,
    pub packages: Vec<UpgradeDiscPackageStatus>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct UpgradeInstallResult {
    pub vm_id: String,
    pub new_os_version: String,
    /// The OS and the apps that were installed or replaced by a newer version.
    pub installed_packages: Vec<String>,
    /// What was left as it was and why, one sentence each.
    pub notes: Vec<String>,
    /// False when the Mac keeps the startup picture it had.
    pub startup_picture_installed: bool,
    pub catalog_sha256: String,
    pub guest_tools_staged: bool,
}

fn exe_inside_dir(exe: &Path, dir: &Path) -> bool {
    if exe.starts_with(dir) {
        return true;
    }
    match (std::fs::canonicalize(exe), std::fs::canonicalize(dir)) {
        (Ok(exe_canon), Ok(dir_canon)) => exe_canon.starts_with(dir_canon),
        _ => false,
    }
}

pub fn locate_bundle_dir_with_resource_dir(resource_dir: Option<&Path>) -> Option<PathBuf> {
    let explicit = std::env::var(UPGRADE_DISC_BUNDLE_ENV).ok();
    let exe = std::env::current_exe().ok();
    let repo_root = crate::runtime_repo_root();
    locate_bundle_dir_with(
        explicit.as_deref(),
        resource_dir,
        exe.as_deref(),
        repo_root.as_deref(),
        cfg!(any(test, debug_assertions)),
    )
}

pub fn locate_bundle_dir_with(
    explicit: Option<&str>,
    resource_dir: Option<&Path>,
    exe: Option<&Path>,
    repo_root: Option<&Path>,
    allow_dev_fallback: bool,
) -> Option<PathBuf> {
    if let Some(explicit) = explicit {
        let trimmed = explicit.trim();
        if !trimmed.is_empty() {
            return Some(PathBuf::from(trimmed));
        }
    }
    let mut candidates = Vec::new();
    if let Some(res_dir) = resource_dir {
        candidates.push(res_dir.join("sheepstation-disc"));
    }
    if let Some(exe) = exe {
        if let Some(dir) = exe.parent() {
            candidates.push(dir.join("../Resources/sheepstation-disc"));
        }
    }
    if let Some(root) = repo_root {
        let target_dir = root.join("SheepStation/src-tauri/target");
        let in_checkout_target = exe.is_some_and(|p| exe_inside_dir(p, &target_dir));
        if allow_dev_fallback || in_checkout_target {
            candidates.push(root.join("SheepShaver/build/sheepstation-disc"));
        }
    }
    candidates
        .into_iter()
        .find(|dir| dir.join(UPGRADE_DISC_PIN_FILENAME).is_file())
}

fn read_regular_file_bounded(path: &Path, max_bytes: usize, label: &str) -> Result<Vec<u8>, String> {
    let mut opts = OpenOptions::new();
    opts.read(true);
    #[cfg(unix)]
    opts.custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK);
    let file = opts
        .open(path)
        .map_err(|e| format!("Cannot open {label} ({}): {e}", path.display()))?;
    let meta = file.metadata().map_err(|e| e.to_string())?;
    if !meta.is_file() {
        return Err(format!("{label} ({}) is not a regular file.", path.display()));
    }
    if meta.len() > max_bytes as u64 {
        return Err(format!("{label} exceeds maximum size ({max_bytes} bytes)."));
    }
    let mut buf = Vec::with_capacity(meta.len() as usize);
    file.take(max_bytes as u64 + 1)
        .read_to_end(&mut buf)
        .map_err(|e| format!("Failed reading {label}: {e}"))?;
    if buf.len() > max_bytes {
        return Err(format!("{label} exceeds maximum size ({max_bytes} bytes)."));
    }
    Ok(buf)
}

fn is_safe_single_filename(name: &str) -> bool {
    !name.is_empty()
        && name != "."
        && name != ".."
        && !name.contains('/')
        && !name.contains('\\')
        && !name.contains('\0')
}

fn extract_clean_room_readme(catalog: &UpgradeDiscCatalog, media_path: &Path) -> Option<String> {
    let source_path = catalog
        .packages
        .iter()
        .find(|entry| entry.package_id == SHEEPSTATION_OS_PACKAGE_ID)
        .and_then(|entry| {
            entry
                .payloads
                .iter()
                .find(|p| p.source_path == UPGRADE_DISC_README_PATH)
                .or_else(|| {
                    entry
                        .payloads
                        .iter()
                        .find(|p| p.finder_metadata.file_type == "TEXT")
                })
                .map(|p| p.source_path.as_str())
        })
        .unwrap_or(UPGRADE_DISC_README_PATH);
    let payload = sheeppkg_v2::inspect_offline_payload_file(media_path, source_path).ok()?;
    if payload.data_fork.len() > MAX_UPGRADE_DISC_README_BYTES {
        return None;
    }
    let decoded = mac_roman::decode(&payload.data_fork);
    let normalized = decoded.replace("\r\n", "\n").replace('\r', "\n");
    Some(normalized)
}

pub fn load_pinned_upgrade_disc_bundle(dir: &Path) -> Result<LoadedUpgradeDiscBundle, String> {
    if !dir.is_dir() {
        return Err(format!(
            "Bundled Upgrade Disc directory does not exist: {}",
            dir.display()
        ));
    }
    let pin_path = dir.join(UPGRADE_DISC_PIN_FILENAME);
    let pin_bytes = read_regular_file_bounded(&pin_path, MAX_MANIFEST_BYTES, "Upgrade Disc pin")?;
    let pin: UpgradeDiscPin = serde_json::from_slice(&pin_bytes)
        .map_err(|e| format!("Upgrade Disc pin is unreadable: {e}"))?;
    if pin.schema != UPGRADE_DISC_PIN_SCHEMA {
        return Err(format!(
            "Unsupported Upgrade Disc pin schema {:?} (expected {UPGRADE_DISC_PIN_SCHEMA:?}).",
            pin.schema
        ));
    }
    if pin.verification != UPGRADE_DISC_PINNED_SHA256_KEY_ID {
        return Err(format!(
            "Unsupported Upgrade Disc verification mode {:?} (expected {UPGRADE_DISC_PINNED_SHA256_KEY_ID:?}).",
            pin.verification
        ));
    }
    if !is_valid_package_id(&pin.disc_id) {
        return Err(format!("Invalid Upgrade Disc pin disc_id {:?}.", pin.disc_id));
    }
    SheepStationOsVersion::parse(&pin.target_os_version)?;
    if !is_valid_sha256_hex(&pin.catalog_sha256) || !is_valid_sha256_hex(&pin.image_sha256) {
        return Err("Upgrade Disc pin contains an invalid SHA-256 digest.".into());
    }
    if !is_safe_single_filename(&pin.image_filename) {
        return Err(format!(
            "Upgrade Disc pin specifies an unsafe image_filename {:?}.",
            pin.image_filename
        ));
    }

    let catalog_path = dir.join(UPGRADE_DISC_CATALOG_FILENAME);
    let catalog_bytes =
        read_regular_file_bounded(&catalog_path, MAX_MANIFEST_BYTES, "Upgrade Disc catalog")?;
    let catalog =
        sheeppkg_v2::verify_pinned_upgrade_disc_catalog(&catalog_bytes, &pin.catalog_sha256)?;
    if catalog.disc_id != pin.disc_id {
        return Err(format!(
            "Upgrade Disc catalog disc_id {:?} does not match pin {:?}.",
            catalog.disc_id, pin.disc_id
        ));
    }
    if catalog.target_os_version != pin.target_os_version {
        return Err(format!(
            "Upgrade Disc catalog target_os_version {:?} does not match pin {:?}.",
            catalog.target_os_version, pin.target_os_version
        ));
    }
    if catalog.media.image_sha256 != pin.image_sha256 {
        return Err(format!(
            "Upgrade Disc catalog image_sha256 {} does not match pin {}.",
            catalog.media.image_sha256, pin.image_sha256
        ));
    }
    if catalog.media.image_size_bytes == 0
        || catalog.media.image_size_bytes > MAX_PACKAGE_MEDIA_BYTES
    {
        return Err("Upgrade Disc catalog media size is out of bounds.".into());
    }

    let media_path = dir.join(&pin.image_filename);
    let media_meta = std::fs::symlink_metadata(&media_path)
        .map_err(|e| format!("Upgrade Disc media {} is missing: {e}", media_path.display()))?;
    if media_meta.file_type().is_symlink() || !media_meta.is_file() {
        return Err(format!(
            "Upgrade Disc media {} must be a regular file.",
            media_path.display()
        ));
    }
    if media_meta.len() != catalog.media.image_size_bytes {
        return Err(format!(
            "Upgrade Disc media size mismatch: got {} bytes, catalog expects {}.",
            media_meta.len(),
            catalog.media.image_size_bytes
        ));
    }

    let read_me_text = extract_clean_room_readme(&catalog, &media_path);

    Ok(LoadedUpgradeDiscBundle {
        dir: dir.to_path_buf(),
        pin,
        catalog,
        catalog_bytes,
        media_path,
        read_me_text,
    })
}

/// Verify the release pin, every package fork and the guest installer before launch.
/// The caller stages this verified medium read-only; no target or OS upgrade admission is needed.
pub fn verify_guest_companion(loaded: &LoadedUpgradeDiscBundle) -> Result<(), String> {
    verified_guest_bundle(loaded).map(|_| ())
}

fn verified_guest_bundle(
    loaded: &LoadedUpgradeDiscBundle,
) -> Result<LoadedUpgradeDiscBundle, String> {
    let fresh = load_pinned_upgrade_disc_bundle(&loaded.dir)?;
    if fresh.pin != loaded.pin
        || fresh.catalog_bytes != loaded.catalog_bytes
        || fresh.media_path != loaded.media_path
    {
        return Err("The setup companion changed. Select the current companion and retry.".into());
    }
    let bytes = read_regular_file_bounded(
        &fresh.media_path,
        MAX_PACKAGE_MEDIA_BYTES as usize,
        "setup companion",
    )?;
    if bytes.len() as u64 != fresh.catalog.media.image_size_bytes
        || sheeppkg_v2::sha256_hex(&bytes) != fresh.pin.image_sha256
    {
        return Err("Setup companion image SHA-256 or size mismatch.".into());
    }
    for entry in &fresh.catalog.packages {
        for p in &entry.payloads {
            let file = sheeppkg_v2::inspect_offline_payload_bytes(&bytes, &p.source_path)?;
            if file.data_fork.len() as u64 != p.data_fork_bytes
                || file.resource_fork.len() as u64 != p.resource_fork_bytes
                || sheeppkg_v2::sha256_hex(&file.data_fork) != p.data_fork_sha256
                || sheeppkg_v2::sha256_hex(&file.resource_fork) != p.resource_fork_sha256
                || file.file_type != p.finder_metadata.type_bytes()?
                || file.creator != p.finder_metadata.creator_bytes()?
                || file.fd_flags != p.finder_metadata.fd_flags
            {
                return Err(format!(
                    "Setup companion payload mismatch: {}",
                    p.source_path
                ));
            }
        }
    }
    let app = sheeppkg_v2::inspect_offline_payload_bytes(&bytes, "/OS Upgrades/Install SheepStation OS")?;
    if app.file_type != *b"APPL"
        || app.creator != *b"SS93"
        || app.fd_flags & 0x0400 == 0
        || !app.data_fork.starts_with(b"Joy!peffpwpc")
        || app.resource_fork.is_empty()
    {
        return Err("The companion has no valid guest installer application.".into());
    }
    let resources = crate::hfs_classic::parse_resource_fork(&app.resource_fork)
        .map_err(|detail| format!("Cannot read the guest installer's resources: {detail}"))?;
    if !resources
        .get(&("SS93".into(), 128))
        .is_some_and(|(_, body)| body == b"SHEEPSTATION-OS-RECEIPT/1")
    {
        return Err(
            "Use the current 9.3 companion. This installer lacks the SHEEPSTATION-OS-RECEIPT/1 completion record protocol."
                .into(),
        );
    }
    Ok(fresh)
}

/// Preflight an existing destination before starting the guest installer.
pub fn verify_guest_target(path: &std::path::Path) -> Result<(), String> {
    installed_state::DiskView::open(path)
        .and_then(|mut disk| disk.verify_guest_baseline())
        .map_err(|detail| format!("A clean Mac OS Extended (HFS+) 9.2.2 disk is required: {detail}"))
}

/// Adopt only a complete guest publication. The caller confirms the target, stops it under
/// this lease and checks explicit enhanced setup intent. This never writes the guest disk.
/// About is published last by the guest, but is not sufficient proof by itself.
pub fn adopt_guest_install(
    profile: &crate::vm::VmProfile,
    vm_dir: &std::path::Path,
    lease: &crate::vm::StorageLock,
    loaded: &LoadedUpgradeDiscBundle,
) -> Result<bool, String> {
    use installed_state::{DiskView, FileState};
    use package_install::{InstalledPayloadRecord, PackageInstalledReceipt};
    lease.owns_bundle(vm_dir).map_err(|e| e.to_string())?;
    if crate::snapshots::has_suspended_snapshot(&crate::snapshots::snapshots_root(vm_dir))? {
        return Err("Resume and shut down this Mac before verifying its guest install.".into());
    }
    if profile.machine_capability.as_deref() != Some("enhanced") {
        return Err("Guest OS adoption requires an explicit enhanced Mac.".into());
    }
    if !profile.is_installed_newworld() {
        return Err("Guest adoption requires a confirmed installed target.".into());
    }
    if std::fs::canonicalize(vm_dir).map_err(|e| e.to_string())?
        != std::fs::canonicalize(vm::vm_dir_for(&profile.id)).map_err(|e| e.to_string())?
    {
        return Err("Guest adoption profile and storage bundle differ.".into());
    }
    let fresh = verified_guest_bundle(loaded)?;
    if fresh.catalog.target_os_version != "9.3" {
        return Err("Guest adoption supports only OS 9.3.".into());
    }
    let disk_path = vm::owned_newworld_disk(profile)?;
    let _image_lock = crate::software_update::ImageLock::acquire(&disk_path)?;
    // An offline transaction must be settled by its owner, never implicitly adopted here.
    if package_install::load_journal(vm_dir)?.is_some_and(|j| {
        j.phase != package_install::PHASE_COMMITTED && j.phase != package_install::PHASE_ABORTED
    }) {
        return Err("An unfinished host package operation must be recovered first.".into());
    }
    let mut disk = DiskView::open(&disk_path)?;
    disk.verify_guest_baseline()?;
    let marker_record = |selected: bool, gt_preinstalled: bool| {
        let bytes: &[u8] = match (selected, gt_preinstalled) {
            (false, false) => b"SHEEPSTATION-OS-RECEIPT/1\rOS=9.3\rAPP=0\rGT_PREINSTALLED=0\r",
            (true, false) => b"SHEEPSTATION-OS-RECEIPT/1\rOS=9.3\rAPP=1\rGT_PREINSTALLED=0\r",
            (false, true) => b"SHEEPSTATION-OS-RECEIPT/1\rOS=9.3\rAPP=0\rGT_PREINSTALLED=1\r",
            (true, true) => b"SHEEPSTATION-OS-RECEIPT/1\rOS=9.3\rAPP=1\rGT_PREINSTALLED=1\r",
        };
        InstalledPayloadRecord {
            install_path: GUEST_OS_RECEIPT_PATH.into(),
            data_fork_sha256: sheeppkg_v2::sha256_hex(bytes),
            data_fork_bytes: bytes.len() as u64,
            resource_fork_sha256: sheeppkg_v2::sha256_hex(b""),
            resource_fork_bytes: 0,
            file_type: "TEXT".into(),
            creator: "SSOS".into(),
            fd_flags: 0,
        }
    };
    // Frozen versioned guest OS receipt published last after all selected payloads.
    // Zero legacy Beta 1 SheepStation 9.3 Install / SS93-v1 migration.
    let state_app0_gt0 = disk.state_of(&marker_record(false, false))?;
    let state_app0_gt1 = disk.state_of(&marker_record(false, true))?;
    let state_app1_gt0 = disk.state_of(&marker_record(true, false))?;
    let state_app1_gt1 = disk.state_of(&marker_record(true, true))?;
    let marker = match (state_app0_gt0, state_app0_gt1, state_app1_gt0, state_app1_gt1) {
        (FileState::Intact | FileState::Marked, _, _, _)
        | (_, FileState::Intact | FileState::Marked, _, _) => Some(false),
        (_, _, FileState::Intact | FileState::Marked, _)
        | (_, _, _, FileState::Intact | FileState::Marked) => Some(true),
        (FileState::Absent, FileState::Absent, FileState::Absent, FileState::Absent) => None,
        _ => {
            return Err(
                "The guest install completion record is invalid. Retry the installer.".into(),
            )
        }
    };

    let mut receipts = Vec::new();
    let mut os_complete = true;
    let mut os_evidence = marker.is_some();
    for entry in &fresh.catalog.packages {
        if entry.kind != UPGRADE_KIND_OS && marker != Some(true) {
            continue;
        }
        let records: Vec<_> = entry
            .payloads
            .iter()
            .map(|p| InstalledPayloadRecord {
                install_path: p.install_path.clone(),
                data_fork_sha256: p.data_fork_sha256.clone(),
                data_fork_bytes: p.data_fork_bytes,
                resource_fork_sha256: p.resource_fork_sha256.clone(),
                resource_fork_bytes: p.resource_fork_bytes,
                file_type: p.finder_metadata.file_type.clone(),
                creator: p.finder_metadata.creator.clone(),
                fd_flags: p.finder_metadata.fd_flags,
            })
            .collect();
        let states = records
            .iter()
            .map(|p| disk.state_of(p))
            .collect::<Result<Vec<_>, _>>()?;
        let complete = !states.is_empty()
            && states
                .iter()
                .all(|s| matches!(s, FileState::Intact | FileState::Marked));
        let present = states
            .iter()
            .any(|s| matches!(s, FileState::Intact | FileState::Marked));
        if entry.kind == UPGRADE_KIND_OS {
            os_complete &= complete;
            os_evidence |= present
                || records.iter().zip(&states).any(|(p, s)| {
                    mac_roman::hfsplus_fold_name(&p.install_path)
                        != installed_state::STARTUP_PICTURE
                        && *s != FileState::Absent
                });
        } else if !complete {
            return Err(format!("Guest install is incomplete or differs at {}. Retry the installer safely before continuing.", entry.package_id));
        }
        // A selected app without the required OS files is also a partial publication.
        os_evidence |= present;
        if complete {
            receipts.push(PackageInstalledReceipt {
                schema: package_install::SHEEPPKG_V2_RECEIPT_SCHEMA,
                vm_id: profile.id.clone(),
                disk_name: disk_path
                    .file_name()
                    .and_then(|s| s.to_str())
                    .ok_or("Invalid disk name")?
                    .into(),
                package_id: entry.package_id.clone(),
                version: entry.version.clone(),
                key_id: UPGRADE_DISC_PINNED_SHA256_KEY_ID.into(),
                image_sha256: fresh.pin.image_sha256.clone(),
                installed_at: vm::now_timestamp(),
                payloads: records,
            });
        }
    }
    if !os_complete || marker.is_none() {
        return if os_evidence {
            Err("Guest OS install is partial or changed. Retry the guest installer before continuing.".into())
        } else {
            Ok(false)
        };
    }
    if !receipts
        .iter()
        .any(|r| r.package_id == SHEEPSTATION_OS_PACKAGE_ID)
    {
        return Err("Companion does not contain the required OS package.".into());
    }
    // Verify everything before publishing anything. Each atomic receipt is independently
    // retryable, including a failure after another receipt has already reached disk.
    receipts.sort_by_key(|r| r.package_id == SHEEPSTATION_OS_PACKAGE_ID);
    for receipt in receipts {
        if let Some(old) = package_install::load_installed_receipt(vm_dir, &receipt.package_id)? {
            if old.vm_id == receipt.vm_id
                && old.disk_name == receipt.disk_name
                && old.version == receipt.version
                && old.image_sha256 == receipt.image_sha256
                && old.payloads == receipt.payloads
            {
                package_install::sync_dir(&package_install::installed_receipts_dir(vm_dir))?;
                continue;
            }
            installed_state::keep_retired_copy(vm_dir, &old)?;
        }
        package_install::publish_receipt(vm_dir, &receipt, "guest-adopt-receipt")?;
    }
    Ok(true)
}

fn title_case_slug(slug: &str) -> String {
    slug.split(['-', '_'])
        .filter(|part| !part.is_empty())
        .map(|part| {
            let mut chars = part.chars();
            match chars.next() {
                Some(first) => {
                    let mut s = first.to_uppercase().to_string();
                    s.push_str(chars.as_str());
                    s
                }
                None => String::new(),
            }
        })
        .collect::<Vec<_>>()
        .join(" ")
}

pub(crate) fn package_title(entry: &UpgradeDiscEntry) -> String {
    metadata_for_package_id(&entry.package_id, &entry.kind, &entry.version).0
}

pub(crate) fn app_title(package_id: &str) -> String {
    metadata_for_package_id(package_id, UPGRADE_KIND_APP, "").0
}

/// `version` is a full version: the disc's, or the installed one when the disc lacks the package.
fn metadata_for_package_id(
    package_id: &str,
    kind: &str,
    version: &str,
) -> (String, String, String, bool) {
    if package_id == SHEEPSTATION_OS_PACKAGE_ID {
        let (line, release) = SheepStationOsVersion::parse(version).map_or_else(
            |_| (version.to_string(), version.to_string()),
            |os| (os.final_release().to_string(), os.to_string()),
        );
        (
            format!("OS {line} Core"),
            format!("Adds the SheepStation OS {release} startup splash screen and Read Me."),
            "os_core".to_string(),
            true,
        )
    } else if package_id == SHEEPBATCHIMAGE_PACKAGE_ID {
        (
            "SheepBatchImage (Native Rust)".to_string(),
            "Native no_std PowerPC batch image processor from SheepStation-Apps.".to_string(),
            "native_rust_app".to_string(),
            true,
        )
    } else if kind == UPGRADE_KIND_APP {
        let leaf = package_id.rsplit('.').next().unwrap_or(package_id);
        let title = title_case_slug(leaf);
        let display_title = if title.is_empty() {
            package_id.to_string()
        } else {
            title
        };
        (
            display_title,
            "Optional Classic Mac OS application included on the Upgrade Disc.".to_string(),
            "classic_sheep_app".to_string(),
            false,
        )
    } else {
        let leaf = package_id.rsplit('.').next().unwrap_or(package_id);
        let title = title_case_slug(leaf);
        let display_title = if title.is_empty() {
            package_id.to_string()
        } else {
            title
        };
        (
            display_title,
            "Upgrade Disc system package.".to_string(),
            kind.to_string(),
            false,
        )
    }
}

pub fn package_status_from_entry(
    entry: &UpgradeDiscEntry,
    installed_versions: &BTreeMap<String, String>,
) -> UpgradeDiscPackageStatus {
    let (title, description, category, default_selected) =
        metadata_for_package_id(&entry.package_id, &entry.kind, &entry.version);
    let installed_version = installed_versions.get(&entry.package_id).cloned();
    let installed = installed_version.is_some();
    UpgradeDiscPackageStatus {
        package_id: entry.package_id.clone(),
        title,
        description,
        category,
        version: entry.version.clone(),
        kind: entry.kind.clone(),
        default_selected,
        installed,
        installed_version,
    }
}

pub fn package_statuses_from_receipts(
    installed_versions: &BTreeMap<String, String>,
) -> Vec<UpgradeDiscPackageStatus> {
    installed_versions
        .iter()
        .map(|(package_id, version)| {
            let kind = if package_id == SHEEPSTATION_OS_PACKAGE_ID {
                UPGRADE_KIND_OS
            } else {
                UPGRADE_KIND_APP
            };
            let (title, description, category, default_selected) =
                metadata_for_package_id(package_id, kind, version);
            UpgradeDiscPackageStatus {
                package_id: package_id.clone(),
                title,
                description,
                category,
                version: version.clone(),
                kind: kind.to_string(),
                default_selected,
                installed: true,
                installed_version: Some(version.clone()),
            }
        })
        .collect()
}

pub fn require_nvram_settled(
    profile: &VmProfile,
    vm_dir: &Path,
    operation: &str,
) -> Result<(), String> {
    if profile.native_nvram_device.is_some() {
        nvram_ownership::require_settled_bundle(vm_dir, operation)
    } else {
        nvram_ownership::require_legacy_bundle(vm_dir, operation)
    }
}

fn baseline_os_label(profile: &VmProfile) -> String {
    profile
        .os_version
        .as_deref()
        .map(|ver| ver.strip_prefix("Mac OS ").unwrap_or(ver).to_string())
        .or_else(|| match profile.os_target.as_deref() {
            Some("macos921") => Some("9.2.1".to_string()),
            Some("macos922") => Some("9.2.2".to_string()),
            _ => None,
        })
        .unwrap_or_else(|| "9.2.2".to_string())
}

pub fn evaluate_upgrade_disc_status(
    profile: &VmProfile,
    vm_dir: &Path,
    bundle_result: Result<&LoadedUpgradeDiscBundle, String>,
    guest_tools_available: bool,
    runtime_busy_reason: Option<&str>,
    has_suspended_snapshot: bool,
) -> UpgradeDiscStatus {
    // Strict evaluation order: determine current OS version, alreadyUpgraded,
    // next-boot Guest Tools flag, and installed receipts FIRST so badges and
    // receipts never disappear while running, suspended, Faithful, or unpackaged.
    //
    // A stopped Mac's disk is compared with the receipts. A busy Mac's disk may be changing, so
    // its recorded receipts are shown instead; `runtime_busy_reason` refuses any change there.
    let installed = if runtime_busy_reason.is_some() {
        installed_state::recorded_for_display(profile, vm_dir)
    } else {
        installed_state::installed_on_disk(profile, vm_dir)
    };
    let detected_os = installed.as_ref().map_err(Clone::clone).and_then(sheeppkg_v2::os_version_of);
    let installed_versions = installed
        .and_then(|receipts| installed_state::versions_of(&receipts))
        .unwrap_or_default();
    let (current_os_version, already_upgraded) = match &detected_os {
        _ if sheeppkg_v2::require_upgrade_baseline(profile).is_err() => {
            (baseline_os_label(profile), false)
        }
        Ok(os) => (os.to_string(), *os > SheepStationOsVersion::V9_2_2),
        // Naming a version here would present a guess as a fact.
        Err(_) => (UNKNOWN_OS_VERSION.to_string(), false),
    };
    let guest_tools_staged_on_next_boot = profile.stage_guest_tools_on_next_boot;

    let bundle = match bundle_result {
        Ok(bundle) => bundle,
        Err(reason) => {
            return UpgradeDiscStatus {
                bundled_available: false,
                unavailable_reason: Some(reason),
                disc_id: None,
                disc_version: None,
                target_os_version: None,
                catalog_sha256: None,
                current_os_version,
                already_upgraded,
                eligible: false,
                ineligible_reason: None,
                read_me_text: None,
                guest_tools_disc_version: None,
                guest_tools_available,
                guest_tools_staged_on_next_boot,
                packages: package_statuses_from_receipts(&installed_versions),
            };
        }
    };

    let mut packages: Vec<UpgradeDiscPackageStatus> = bundle
        .catalog
        .packages
        .iter()
        .map(|entry| package_status_from_entry(entry, &installed_versions))
        .collect();
    for (pkg_id, ver) in &installed_versions {
        if !packages.iter().any(|p| &p.package_id == pkg_id) {
            let kind = if pkg_id == SHEEPSTATION_OS_PACKAGE_ID {
                UPGRADE_KIND_OS
            } else {
                UPGRADE_KIND_APP
            };
            let (title, description, category, default_selected) =
                metadata_for_package_id(pkg_id, kind, ver);
            packages.push(UpgradeDiscPackageStatus {
                package_id: pkg_id.clone(),
                title,
                description,
                category,
                version: ver.clone(),
                kind: kind.to_string(),
                default_selected,
                installed: true,
                installed_version: Some(ver.clone()),
            });
        }
    }

    let ineligible_reason = compute_ineligibility_reason(
        profile,
        vm_dir,
        &bundle.catalog,
        detected_os,
        runtime_busy_reason,
        has_suspended_snapshot,
    );

    UpgradeDiscStatus {
        bundled_available: true,
        unavailable_reason: None,
        disc_id: Some(bundle.catalog.disc_id.clone()),
        disc_version: Some(bundle.catalog.disc_version.clone()),
        target_os_version: sheeppkg_v2::upgrade_disc_os_release(&bundle.catalog)
            .ok()
            .map(|os| os.to_string()),
        catalog_sha256: Some(bundle.pin.catalog_sha256.clone()),
        current_os_version,
        already_upgraded,
        eligible: ineligible_reason.is_none(),
        ineligible_reason,
        read_me_text: bundle.read_me_text.clone(),
        guest_tools_disc_version: bundle.catalog.guest_tools.as_ref().map(|g| g.disc_version),
        guest_tools_available,
        guest_tools_staged_on_next_boot,
        packages,
    }
}

#[allow(clippy::too_many_arguments)]
fn compute_ineligibility_reason(
    profile: &VmProfile,
    vm_dir: &Path,
    catalog: &UpgradeDiscCatalog,
    detected_os: Result<SheepStationOsVersion, String>,
    runtime_busy_reason: Option<&str>,
    has_suspended_snapshot: bool,
) -> Option<String> {
    if profile.disposable {
        return Some("Disposable Spare Macs cannot install OS upgrades.".to_string());
    }
    if !profile.is_native_separate_newworld() {
        return Some(
            "OS upgrades require a NewWorld Mac with its own standalone system disk."
                .to_string(),
        );
    }
    if profile.newworld_boot_role.as_deref() == Some(vm::NEWWORLD_BOOT_TARGET_FAILED) {
        return Some(
            "This Mac's last startup did not finish cleanly. Repair or start it cleanly before upgrading."
                .to_string(),
        );
    }
    if !profile.is_installed_newworld() {
        return Some(
            "Finish installing Mac OS 9.2.2 and start this Mac once before upgrading.".to_string(),
        );
    }
    if NativeTarget::declared(profile.os_target.as_deref()) != Ok(NativeTarget::MacOs922) {
        return Some("OS upgrades require a Mac OS 9.2.2 Mac.".to_string());
    }
    if let Some(observed) = profile.os_version.as_deref() {
        if observed != "Mac OS 9.2.2" {
            return Some(format!(
                "OS upgrades require a Mac OS 9.2.2 baseline (observed {observed:?})."
            ));
        }
    }
    if let Err(reason) =
        detected_os.and_then(|current| sheeppkg_v2::validate_upgrade_disc_for(current, catalog))
    {
        return Some(reason);
    }
    if machine_capability::effective(profile) != machine_capability::ENHANCED {
        return Some(
            "Opt into Enhanced capability in Mac Settings or use Clone & Upgrade to OS 9.3 first."
                .to_string(),
        );
    }
    if let Some(busy) = runtime_busy_reason {
        return Some(busy.to_string());
    }
    if has_suspended_snapshot {
        return Some(
            "Resume and shut down this Mac, or delete its Suspended snapshot, before installing an OS upgrade."
                .to_string(),
        );
    }
    if let Err(err) = vm::require_no_policy_marker(vm_dir) {
        return Some(err);
    }
    if let Err(err) = require_nvram_settled(profile, vm_dir, "install the OS upgrade") {
        return Some(err);
    }
    None
}

/// The gate in front of an install. It asks the same questions as the status, so the app never
/// offers an upgrade that this refuses.
pub fn require_upgrade_install_eligible(
    profile: &VmProfile,
    vm_dir: &Path,
    catalog: &UpgradeDiscCatalog,
    has_suspended_snapshot: bool,
) -> Result<(), String> {
    let installed = installed_state::installed_on_disk(profile, vm_dir);
    let detected_os = installed.as_ref().map_err(Clone::clone).and_then(sheeppkg_v2::os_version_of);
    compute_ineligibility_reason(
        profile,
        vm_dir,
        catalog,
        detected_os,
        None,
        has_suspended_snapshot,
    )
    .map_or(Ok(()), Err)
}

pub fn require_package_removal_eligible(
    profile: &VmProfile,
    vm_dir: &Path,
    has_suspended_snapshot: bool,
) -> Result<(), String> {
    if profile.disposable {
        return Err("Disposable Spare Macs cannot modify installed upgrade packages.".into());
    }
    if !profile.is_native_separate_newworld() {
        return Err(
            "Removing upgrade packages requires a NewWorld Mac with its own standalone system disk."
                .into(),
        );
    }
    if profile.newworld_boot_role.as_deref() == Some(vm::NEWWORLD_BOOT_TARGET_FAILED) {
        return Err(
            "This Mac's last startup did not finish cleanly. Repair or start it cleanly before removing packages."
                .into(),
        );
    }
    if !profile.is_installed_newworld() {
        return Err("This Mac has not finished Mac OS installation.".into());
    }
    vm::require_no_policy_marker(vm_dir)?;
    require_nvram_settled(profile, vm_dir, "remove an upgrade package")?;
    if has_suspended_snapshot {
        return Err(
            "Resume and shut down this Mac, or delete its Suspended snapshot, before removing an upgrade package."
                .into(),
        );
    }
    Ok(())
}

pub fn validate_selected_packages(
    catalog: &UpgradeDiscCatalog,
    selected_package_ids: &[String],
) -> Result<Vec<String>, String> {
    let mut seen = HashSet::new();
    let mut out = Vec::with_capacity(selected_package_ids.len());
    for pkg_id in selected_package_ids {
        if !seen.insert(pkg_id.as_str()) {
            return Err(format!(
                "Duplicate package selection {:?} in Upgrade Disc request.",
                pkg_id
            ));
        }
        if !catalog.packages.iter().any(|p| &p.package_id == pkg_id) {
            return Err(format!(
                "Requested package {:?} is not present in this Upgrade Disc catalog.",
                pkg_id
            ));
        }
        out.push(pkg_id.clone());
    }
    if catalog
        .packages
        .iter()
        .any(|p| p.package_id == SHEEPSTATION_OS_PACKAGE_ID)
        && !seen.contains(SHEEPSTATION_OS_PACKAGE_ID)
    {
        return Err(format!(
            "The base OS package ({}) must be selected to install the OS upgrade.",
            SHEEPSTATION_OS_PACKAGE_ID
        ));
    }
    Ok(out)
}

pub fn validate_package_removal(
    package_id: &str,
    catalog: Option<&UpgradeDiscCatalog>,
) -> Result<(), String> {
    if package_id == SHEEPSTATION_OS_PACKAGE_ID {
        return Err(
            sheeppkg_v2::OS_PACKAGE_STAYS.into(),
        );
    }
    if !is_valid_package_id(package_id) {
        return Err(format!("Invalid package identifier {package_id:?}."));
    }
    if let Some(cat) = catalog {
        if let Some(entry) = cat.packages.iter().find(|p| p.package_id == package_id) {
            if entry.kind != UPGRADE_KIND_APP {
                return Err(format!(
                    "Package {:?} cannot be removed individually.",
                    package_id
                ));
            }
        }
    }
    Ok(())
}

#[cfg(test)]
pub(crate) mod tests {
    use super::*;
    use crate::hfsplus_pkg_fs::HfsPlusFileSpec;
    use crate::package_install::{
        install_verified_upgrade_disc, list_installed_versions, remove_installed_package,
    };
    use crate::sheeppkg_v2::{
        test_support as pkg_test, FinderMetadata, PackageAdmissionContext, PackageMediaDescriptor,
        PackagePayloadDescriptor, UpgradeDiscGuestToolsHook, GUEST_TOOLS_V14_LOCK_COMMIT,
        SHEEPBATCHIMAGE_CREATOR, SHEEPBATCHIMAGE_FILE_TYPE, SHEEPBATCHIMAGE_PEF_SHA256,
        SHEEPBATCHIMAGE_RESOURCE_SHA256, UPGRADE_DISC_SCHEMA, UPGRADE_KIND_CORE_SYSTEM,
    };

    fn make_test_profile(id: &str, disk: &Path, capability: Option<&str>) -> VmProfile {
        let mut v = serde_json::json!({
            "id": id,
            "name": "Upgrade Unit Mac",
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
        });
        if let Some(cap) = capability {
            v["machine_capability"] = serde_json::json!(cap);
        }
        serde_json::from_value(v).unwrap()
    }

    fn build_pinned_bundle(dir: &Path, include_classic_app: bool) -> PathBuf {
        std::fs::create_dir_all(dir).unwrap();
        let disc_img = dir.join("SheepStation-OS-9.3-Beta-1-Upgrade-Disc.dsk");
        let startup_rsrc = b"synthetic-c2-pict-rsrc".to_vec();
        let readme_bytes = b"SheepStation OS 9.3 Beta 1\rClean-room Read Me.\rLine two.\r".to_vec();
        let batch_df = vec![0x42u8; 64];
        let batch_rf = vec![0x43u8; 16];
        let classic_df = b"ClassicAppDF".to_vec();

        let mut files = vec![
            HfsPlusFileSpec {
                install_path: "/StartupScreen",
                data_fork: b"",
                resource_fork: &startup_rsrc,
                file_type: *b"PICT",
                file_creator: *b"ttxt",
                fd_flags: 0,
            },
            HfsPlusFileSpec {
                install_path: UPGRADE_DISC_README_PATH,
                data_fork: &readme_bytes,
                resource_fork: b"",
                file_type: *b"TEXT",
                file_creator: *b"ttxt",
                fd_flags: 0,
            },
            HfsPlusFileSpec {
                install_path: "/Applications/SampleTool",
                data_fork: &batch_df,
                resource_fork: &batch_rf,
                file_type: *b"APPL",
                file_creator: *b"SmT1",
                fd_flags: 0,
            },
        ];
        if include_classic_app {
            files.push(HfsPlusFileSpec {
                install_path: "/Applications/ClassicTool",
                data_fork: &classic_df,
                resource_fork: b"",
                file_type: *b"APPL",
                file_creator: *b"ClT1",
                fd_flags: 0,
            });
        }
        pkg_test::build_test_upgrade_disc_image(&disc_img, &files).unwrap();
        let img_bytes = std::fs::read(&disc_img).unwrap();
        let img_sha = sheeppkg_v2::sha256_hex(&img_bytes);

        let mut packages = vec![
            UpgradeDiscEntry {
                package_id: SHEEPSTATION_OS_PACKAGE_ID.into(),
                version: "9.3.0-beta.1".into(),
                kind: UPGRADE_KIND_OS.into(),
                requires_profile: "enhanced".into(),
                requires_host_caps: vec![],
                restart_mode: crate::package_admission::RESTART_NONE.into(),
                dependencies: vec![],
                payloads: vec![
                    PackagePayloadDescriptor {
                        source_path: "/StartupScreen".into(),
                        install_path: "/System Folder/StartupScreen".into(),
                        data_fork_sha256: sheeppkg_v2::sha256_hex(b""),
                        data_fork_bytes: 0,
                        resource_fork_sha256: sheeppkg_v2::sha256_hex(&startup_rsrc),
                        resource_fork_bytes: startup_rsrc.len() as u64,
                        finder_metadata: FinderMetadata {
                            file_type: "PICT".into(),
                            creator: "ttxt".into(),
                            fd_flags: 0,
                        },
                    },
                    PackagePayloadDescriptor {
                        source_path: UPGRADE_DISC_README_PATH.into(),
                        install_path: "/Applications (Mac OS 9)/SheepStation OS 9.3 Beta 1 Read Me"
                            .into(),
                        data_fork_sha256: sheeppkg_v2::sha256_hex(&readme_bytes),
                        data_fork_bytes: readme_bytes.len() as u64,
                        resource_fork_sha256: sheeppkg_v2::sha256_hex(b""),
                        resource_fork_bytes: 0,
                        finder_metadata: FinderMetadata {
                            file_type: "TEXT".into(),
                            creator: "ttxt".into(),
                            fd_flags: 0,
                        },
                    },
                ],
            },
            UpgradeDiscEntry {
                package_id: "org.sheepstation.sample-tool".into(),
                version: "1.0.0".into(),
                kind: UPGRADE_KIND_APP.into(),
                requires_profile: "enhanced".into(),
                requires_host_caps: vec![],
                restart_mode: crate::package_admission::RESTART_NONE.into(),
                dependencies: vec![],
                payloads: vec![PackagePayloadDescriptor {
                    source_path: "/Applications/SampleTool".into(),
                    install_path: "/Applications (Mac OS 9)/SampleTool".into(),
                    data_fork_sha256: sheeppkg_v2::sha256_hex(&batch_df),
                    data_fork_bytes: batch_df.len() as u64,
                    resource_fork_sha256: sheeppkg_v2::sha256_hex(&batch_rf),
                    resource_fork_bytes: batch_rf.len() as u64,
                    finder_metadata: FinderMetadata {
                        file_type: "APPL".into(),
                        creator: "SmT1".into(),
                        fd_flags: 0,
                    },
                }],
            },
        ];
        if include_classic_app {
            packages.push(UpgradeDiscEntry {
                package_id: "org.sheepstation.classic-tool".into(),
                version: "1.2.0".into(),
                kind: UPGRADE_KIND_APP.into(),
                requires_profile: "enhanced".into(),
                requires_host_caps: vec![],
                restart_mode: crate::package_admission::RESTART_NONE.into(),
                dependencies: vec![],
                payloads: vec![PackagePayloadDescriptor {
                    source_path: "/Applications/ClassicTool".into(),
                    install_path: "/Applications (Mac OS 9)/ClassicTool".into(),
                    data_fork_sha256: sheeppkg_v2::sha256_hex(&classic_df),
                    data_fork_bytes: classic_df.len() as u64,
                    resource_fork_sha256: sheeppkg_v2::sha256_hex(b""),
                    resource_fork_bytes: 0,
                    finder_metadata: FinderMetadata {
                        file_type: "APPL".into(),
                        creator: "ClT1".into(),
                        fd_flags: 0,
                    },
                }],
            });
        }

        let catalog = UpgradeDiscCatalog {
            schema: UPGRADE_DISC_SCHEMA.into(),
            disc_id: "org.sheepstation.upgrade-disc".into(),
            disc_version: "9.3.0-beta.1".into(),
            target_os_version: "9.3".into(),
            min_os_version: "9.2.2".into(),
            requires_profile: "enhanced".into(),
            requires_host_caps: vec![],
            media: PackageMediaDescriptor {
                image_sha256: img_sha.clone(),
                image_size_bytes: img_bytes.len() as u64,
                volume_name: "SheepStation Upgrade Disc".into(),
            },
            guest_tools: Some(UpgradeDiscGuestToolsHook {
                disc_version: 15,
                disc_path: None,
                guest_apps_lock_commit: GUEST_TOOLS_V14_LOCK_COMMIT.into(),
                optional: true,
            }),
            packages,
        };
        let cat_bytes = serde_json::to_vec_pretty(&catalog).unwrap();
        let cat_sha = sheeppkg_v2::sha256_hex(&cat_bytes);
        let pin = UpgradeDiscPin {
            schema: UPGRADE_DISC_PIN_SCHEMA.into(),
            disc_id: catalog.disc_id.clone(),
            target_os_version: catalog.target_os_version.clone(),
            verification: UPGRADE_DISC_PINNED_SHA256_KEY_ID.into(),
            catalog_sha256: cat_sha,
            image_sha256: img_sha,
            image_filename: "SheepStation-OS-9.3-Beta-1-Upgrade-Disc.dsk".into(),
        };
        std::fs::write(dir.join(UPGRADE_DISC_CATALOG_FILENAME), &cat_bytes).unwrap();
        std::fs::write(
            dir.join(UPGRADE_DISC_PIN_FILENAME),
            serde_json::to_vec_pretty(&pin).unwrap(),
        )
        .unwrap();
        dir.to_path_buf()
    }

    #[test]
    fn locate_bundle_respects_packaged_and_dev_fallback_boundaries() {
        let tmp = crate::test_support::TempDir::new("ss-upgrade-locate");
        let res_dir = tmp.path().join("Resources");
        let res_bundle = res_dir.join("sheepstation-disc");
        std::fs::create_dir_all(&res_bundle).unwrap();
        std::fs::write(res_bundle.join(UPGRADE_DISC_PIN_FILENAME), b"{}").unwrap();

        let repo = tmp.path().join("repo");
        let dev_bundle = repo.join("SheepShaver/build/sheepstation-disc");
        std::fs::create_dir_all(&dev_bundle).unwrap();
        std::fs::write(dev_bundle.join(UPGRADE_DISC_PIN_FILENAME), b"{}").unwrap();

        // Explicit override wins over everything.
        assert_eq!(
            locate_bundle_dir_with(
                Some("/custom/upgrade-disc"),
                Some(&res_dir),
                None,
                Some(&repo),
                true,
            ),
            Some(PathBuf::from("/custom/upgrade-disc"))
        );

        // Resource dir wins over dev fallback.
        assert_eq!(
            locate_bundle_dir_with(None, Some(&res_dir), None, Some(&repo), true),
            Some(res_bundle.clone())
        );

        // Relocated release build (allow_dev_fallback=false, exe outside target/) NEVER falls back to checkout.
        let relocated_exe = tmp.path().join("Applications/SheepStation.app/Contents/MacOS/silicon-sheep");
        std::fs::create_dir_all(relocated_exe.parent().unwrap()).unwrap();
        std::fs::write(&relocated_exe, b"").unwrap();
        assert_eq!(
            locate_bundle_dir_with(None, None, Some(&relocated_exe), Some(&repo), false),
            None
        );

        // Checkout target/ binary falls back to dev bundle even when allow_dev_fallback=false.
        let target_exe = repo.join("SheepStation/src-tauri/target/release/silicon-sheep");
        std::fs::create_dir_all(target_exe.parent().unwrap()).unwrap();
        std::fs::write(&target_exe, b"").unwrap();
        assert_eq!(
            locate_bundle_dir_with(None, None, Some(&target_exe), Some(&repo), false),
            Some(dev_bundle)
        );
    }

    #[test]
    fn load_bundle_extracts_readme_and_fails_closed_on_tampering() {
        let tmp = crate::test_support::TempDir::new("ss-upgrade-load");
        let dir = build_pinned_bundle(tmp.path(), true);

        let loaded = load_pinned_upgrade_disc_bundle(&dir).unwrap();
        assert_eq!(loaded.pin.verification, UPGRADE_DISC_PINNED_SHA256_KEY_ID);
        assert_eq!(
            loaded.read_me_text.as_deref(),
            Some("SheepStation OS 9.3 Beta 1\nClean-room Read Me.\nLine two.\n")
        );
        assert_eq!(loaded.catalog.guest_tools.as_ref().unwrap().disc_version, 15);

        // Tamper with catalog -> SHA-256 pin mismatch fails closed.
        let orig_cat = std::fs::read(dir.join(UPGRADE_DISC_CATALOG_FILENAME)).unwrap();
        let mut tampered_cat = orig_cat.clone();
        tampered_cat.push(b' ');
        std::fs::write(dir.join(UPGRADE_DISC_CATALOG_FILENAME), &tampered_cat).unwrap();
        assert!(load_pinned_upgrade_disc_bundle(&dir)
            .unwrap_err()
            .contains("SHA-256 mismatch"));
        std::fs::write(dir.join(UPGRADE_DISC_CATALOG_FILENAME), &orig_cat).unwrap();

        // Unknown pin field rejected by deny_unknown_fields.
        let orig_pin = std::fs::read(dir.join(UPGRADE_DISC_PIN_FILENAME)).unwrap();
        let mut pin_val: serde_json::Value = serde_json::from_slice(&orig_pin).unwrap();
        pin_val["extra"] = serde_json::json!(true);
        std::fs::write(
            dir.join(UPGRADE_DISC_PIN_FILENAME),
            serde_json::to_vec(&pin_val).unwrap(),
        )
        .unwrap();
        assert!(load_pinned_upgrade_disc_bundle(&dir).is_err());
        std::fs::write(dir.join(UPGRADE_DISC_PIN_FILENAME), &orig_pin).unwrap();

        // Path traversal in image_filename rejected.
        let mut bad_pin: UpgradeDiscPin = serde_json::from_slice(&orig_pin).unwrap();
        bad_pin.image_filename = "../evil.dsk".into();
        std::fs::write(
            dir.join(UPGRADE_DISC_PIN_FILENAME),
            serde_json::to_vec(&bad_pin).unwrap(),
        )
        .unwrap();
        assert!(load_pinned_upgrade_disc_bundle(&dir).is_err());
    }

    #[test]
    fn metadata_mapping_assigns_expected_categories_and_defaults() {
        let mut installed = BTreeMap::new();
        installed.insert(SHEEPBATCHIMAGE_PACKAGE_ID.to_string(), "1.0.0".to_string());

        let os_entry = UpgradeDiscEntry {
            package_id: SHEEPSTATION_OS_PACKAGE_ID.into(),
            version: "9.3.0-beta.1".into(),
            kind: UPGRADE_KIND_OS.into(),
            requires_profile: "enhanced".into(),
            requires_host_caps: vec![],
            restart_mode: "none".into(),
            dependencies: vec![],
            payloads: vec![],
        };
        let os_status = package_status_from_entry(&os_entry, &installed);
        assert_eq!(os_status.category, "os_core");
        assert_eq!(os_status.title, "OS 9.3 Core");
        assert!(os_status.default_selected);
        assert!(!os_status.installed);

        let batch_entry = UpgradeDiscEntry {
            package_id: SHEEPBATCHIMAGE_PACKAGE_ID.into(),
            version: "1.0.0".into(),
            kind: UPGRADE_KIND_APP.into(),
            requires_profile: "enhanced".into(),
            requires_host_caps: vec![],
            restart_mode: "none".into(),
            dependencies: vec![],
            payloads: vec![],
        };
        let batch_status = package_status_from_entry(&batch_entry, &installed);
        assert_eq!(batch_status.category, "native_rust_app");
        assert_eq!(batch_status.title, "SheepBatchImage (Native Rust)");
        assert!(batch_status.default_selected);
        assert!(batch_status.installed);
        assert_eq!(batch_status.installed_version.as_deref(), Some("1.0.0"));

        let classic_entry = UpgradeDiscEntry {
            package_id: "org.sheepstation.sheep-paint".into(),
            version: "1.0.0".into(),
            kind: UPGRADE_KIND_APP.into(),
            requires_profile: "enhanced".into(),
            requires_host_caps: vec![],
            restart_mode: "none".into(),
            dependencies: vec![],
            payloads: vec![],
        };
        let classic_status = package_status_from_entry(&classic_entry, &installed);
        assert_eq!(classic_status.category, "classic_sheep_app");
        assert_eq!(classic_status.title, "Sheep Paint");
        assert!(!classic_status.default_selected);
        assert!(!classic_status.installed);
    }

    #[test]
    fn status_ordering_preserves_os93_badge_across_running_suspended_faithful_and_missing_bundle() {
        let root = crate::test_support::TempDir::new("ss-upgrade-status-order");
        crate::vm::test_with_library_root(root.path(), || {
            let bundle_dir = build_pinned_bundle(&root.path().join("bundle"), false);
            let loaded = load_pinned_upgrade_disc_bundle(&bundle_dir).unwrap();

            let id = "status-order-mac";
            let vm_dir = vm::vm_dir_for(id);
            std::fs::create_dir_all(&vm_dir).unwrap();
            let disk = vm_dir.join("system.dsk");
            crate::hfsplus_pkg_fs::test_support::write_synthetic_hfsplus_system_image_sized(
                &disk, 1024,
            );

            // 1. Before upgrade: Faithful vs Enhanced eligibility.
            let faithful = make_test_profile(id, &disk, None);
            vm::save_test_manifest(&[faithful.clone()]).unwrap();
            let st_faithful = evaluate_upgrade_disc_status(
                &faithful,
                &vm_dir,
                Ok(&loaded),
                true,
                None,
                false,
            );
            assert_eq!(st_faithful.current_os_version, "9.2.2");
            assert!(!st_faithful.already_upgraded);
            assert!(!st_faithful.eligible);
            assert!(st_faithful
                .ineligible_reason
                .as_deref()
                .is_some_and(|r| r.contains("Enhanced")));

            // Enhanced + stopped + clean => eligible!
            let mut enhanced = make_test_profile(id, &disk, Some("enhanced"));
            vm::save_test_manifest(&[enhanced.clone()]).unwrap();
            let st_eligible = evaluate_upgrade_disc_status(
                &enhanced,
                &vm_dir,
                Ok(&loaded),
                true,
                None,
                false,
            );
            assert!(st_eligible.eligible);
            assert_eq!(st_eligible.current_os_version, "9.2.2");
            assert!(!st_eligible.already_upgraded);
            assert_eq!(st_eligible.guest_tools_disc_version, Some(15));
            assert!(st_eligible.guest_tools_available);

            // Install OS + SampleTool using selective install + release-pinned verification.
            let verified = sheeppkg_v2::verify_and_pin_pinned_upgrade_disc(
                &enhanced,
                &vm_dir,
                &loaded.media_path,
                &loaded.catalog_bytes,
                &loaded.pin.catalog_sha256,
                &PackageAdmissionContext::default(),
                &root.path().join("sealed"),
            )
            .unwrap();
            let lease = vm::lock_storage(id).unwrap();
            install_verified_upgrade_disc(&enhanced, &vm_dir, &lease, &verified, None, None)
                .unwrap();
            drop(lease);

            // 2. Upgraded Mac switched back to Faithful, running, suspended, AND missing bundle:
            //    `currentOsVersion` = "9.3 Beta 1", `alreadyUpgraded` = true, and installed receipts MUST stay visible!
            enhanced.machine_capability = None;
            enhanced.stage_guest_tools_on_next_boot = true;
            let st_badge_preserved = evaluate_upgrade_disc_status(
                &enhanced,
                &vm_dir,
                Err("bundle missing in dev build".into()),
                false,
                Some("Shut down this Mac before installing an OS upgrade."),
                true,
            );
            assert!(!st_badge_preserved.bundled_available);
            assert_eq!(st_badge_preserved.current_os_version, "9.3 Beta 1");
            assert!(st_badge_preserved.already_upgraded);
            assert!(st_badge_preserved.guest_tools_staged_on_next_boot);
            assert!(!st_badge_preserved.eligible);
            assert!(st_badge_preserved
                .packages
                .iter()
                .any(|p| p.package_id == "org.sheepstation.sample-tool" && p.installed));
        });
    }

    #[test]
    fn selective_install_omits_unchecked_app_and_removal_works_without_bundle() {
        let root = crate::test_support::TempDir::new("ss-upgrade-selective");
        crate::vm::test_with_library_root(root.path(), || {
            let bundle_dir = build_pinned_bundle(&root.path().join("bundle"), true);
            let loaded = load_pinned_upgrade_disc_bundle(&bundle_dir).unwrap();

            // Validate selected_package_ids rules.
            assert!(validate_selected_packages(
                &loaded.catalog,
                &["org.sheepstation.sample-tool".into()]
            )
            .unwrap_err()
            .contains(SHEEPSTATION_OS_PACKAGE_ID));
            assert!(validate_selected_packages(
                &loaded.catalog,
                &[SHEEPSTATION_OS_PACKAGE_ID.into(), "org.sheepstation.bogus".into()]
            )
            .unwrap_err()
            .contains("not present"));
            assert!(validate_selected_packages(
                &loaded.catalog,
                &[
                    SHEEPSTATION_OS_PACKAGE_ID.into(),
                    SHEEPSTATION_OS_PACKAGE_ID.into()
                ]
            )
            .unwrap_err()
            .contains("Duplicate"));

            let selected = validate_selected_packages(
                &loaded.catalog,
                &[
                    SHEEPSTATION_OS_PACKAGE_ID.into(),
                    "org.sheepstation.sample-tool".into(),
                ],
            )
            .unwrap();
            let selected_refs: Vec<&str> = selected.iter().map(String::as_str).collect();

            let id = "selective-mac";
            let vm_dir = vm::vm_dir_for(id);
            std::fs::create_dir_all(&vm_dir).unwrap();
            let disk = vm_dir.join("system.dsk");
            crate::hfsplus_pkg_fs::test_support::write_synthetic_hfsplus_system_image_sized(
                &disk, 1024,
            );
            let profile = make_test_profile(id, &disk, Some("enhanced"));
            vm::save_test_manifest(&[profile.clone()]).unwrap();

            let verified = sheeppkg_v2::verify_and_pin_pinned_upgrade_disc(
                &profile,
                &vm_dir,
                &loaded.media_path,
                &loaded.catalog_bytes,
                &loaded.pin.catalog_sha256,
                &PackageAdmissionContext::default(),
                &root.path().join("sealed"),
            )
            .unwrap();
            let lease = vm::lock_storage(id).unwrap();
            install_verified_upgrade_disc(
                &profile,
                &vm_dir,
                &lease,
                &verified,
                Some(&selected_refs),
                None,
            )
            .unwrap();

            // StartupScreen + Read Me + SampleTool installed; unchecked ClassicTool NOT installed.
            assert!(sheeppkg_v2::inspect_offline_payload_file(
                &disk,
                "/System Folder/StartupScreen"
            )
            .is_ok());
            assert!(sheeppkg_v2::inspect_offline_payload_file(
                &disk,
                "/Applications (Mac OS 9)/SampleTool"
            )
            .is_ok());
            assert!(sheeppkg_v2::inspect_offline_payload_file(
                &disk,
                "/Applications (Mac OS 9)/ClassicTool"
            )
            .is_err());

            let installed = list_installed_versions(&vm_dir).unwrap();
            assert_eq!(installed.get(SHEEPSTATION_OS_PACKAGE_ID).map(String::as_str), Some("9.3.0-beta.1"));
            assert_eq!(installed.get("org.sheepstation.sample-tool").map(String::as_str), Some("1.0.0"));
            assert!(!installed.contains_key("org.sheepstation.classic-tool"));

            // OS removal refused; non-app catalog entry refused; app removal succeeds even with catalog=None.
            assert!(validate_package_removal(SHEEPSTATION_OS_PACKAGE_ID, Some(&loaded.catalog))
                .unwrap_err()
                .contains("restore a disk backup made before the upgrade"));
            let mut core_cat = loaded.catalog.clone();
            core_cat.packages.push(UpgradeDiscEntry {
                package_id: "org.sheepstation.core-sys".into(),
                version: "1.0.0".into(),
                kind: UPGRADE_KIND_CORE_SYSTEM.into(),
                requires_profile: "enhanced".into(),
                requires_host_caps: vec![],
                restart_mode: "none".into(),
                dependencies: vec![],
                payloads: vec![],
            });
            assert!(validate_package_removal("org.sheepstation.core-sys", Some(&core_cat)).is_err());

            validate_package_removal("org.sheepstation.sample-tool", None).unwrap();
            remove_installed_package(&profile, &vm_dir, &lease, "org.sheepstation.sample-tool", None)
                .unwrap();
            assert!(sheeppkg_v2::inspect_offline_payload_file(
                &disk,
                "/Applications (Mac OS 9)/SampleTool"
            )
            .is_err());
            assert_eq!(
                sheeppkg_v2::detect_installed_os_version(&profile, &vm_dir).unwrap(),
                SheepStationOsVersion::V9_3_BETA_1
            );
        });
    }

    #[test]
    fn sheepbatchimage_validation_pins_real_metadata() {
        let desc = PackagePayloadDescriptor {
            source_path: "/Applications/SheepBatchImage".into(),
            install_path: "/Applications (Mac OS 9)/SheepBatchImage".into(),
            data_fork_sha256: SHEEPBATCHIMAGE_PEF_SHA256.into(),
            data_fork_bytes: 171793,
            resource_fork_sha256: SHEEPBATCHIMAGE_RESOURCE_SHA256.into(),
            resource_fork_bytes: 436,
            finder_metadata: FinderMetadata {
                file_type: SHEEPBATCHIMAGE_FILE_TYPE.into(),
                creator: SHEEPBATCHIMAGE_CREATOR.into(),
                fd_flags: 0,
            },
        };
        sheeppkg_v2::validate_pinned_sheepbatchimage_payload(&desc).unwrap();
    }

    const SAMPLE_TOOL_ID: &str = "org.sheepstation.sample-tool";
    const SAMPLE_TOOL_PATH: &str = "/Applications (Mac OS 9)/SampleTool";
    const README_PATH: &str = "/Applications (Mac OS 9)/SheepStation OS 9.3 Beta 1 Read Me";

    // Fixture-only folder rename lets the real writer retain its Apple-path protection.
    fn fixture_system_name(disk: &Path, from: &str, to: &str) {
        use crate::hfs_receipt::{DiskReader, FileDiskReader, HfsPlusVolume};
        let mut reader = FileDiskReader::open(disk).unwrap();
        let (start, count) = crate::hfsplus_pkg_fs::locate_hfsplus_partition(&mut reader).unwrap();
        let mut volume = HfsPlusVolume::open(&mut reader, start, count, true).unwrap();
        let blessed = if to == "System Folder" {
            volume
                .catalog_inventory(&mut reader)
                .unwrap()
                .iter()
                .find(|i| i.is_folder && i.name == from)
                .unwrap()
                .cnid
        } else {
            0
        };
        let header = volume.base + 1024;
        let from: Vec<u8> = from.encode_utf16().flat_map(u16::to_be_bytes).collect();
        let to: Vec<u8> = to.encode_utf16().flat_map(u16::to_be_bytes).collect();
        use std::io::{Seek, SeekFrom, Write};
        let mut file = std::fs::OpenOptions::new()
            .read(true)
            .write(true)
            .open(disk)
            .unwrap();
        let spans = volume
            .fork_physical_spans(
                &volume.catalog,
                0,
                volume.catalog.logical_size,
                "fixture catalog",
                true,
            )
            .unwrap();
        for span in spans {
            let bytes = reader
                .read_at(
                    span.start,
                    (span.end - span.start) as usize,
                    "fixture catalog",
                )
                .unwrap();
            for i in 0..=bytes.len().saturating_sub(from.len()) {
                if bytes[i..i + from.len()] == from {
                    file.seek(SeekFrom::Start(span.start + i as u64)).unwrap();
                    file.write_all(&to).unwrap();
                }
            }
        }
        file.seek(SeekFrom::Start(header + 80)).unwrap();
        file.write_all(&blessed.to_be_bytes()).unwrap();
        file.seek(SeekFrom::Start(header + 92)).unwrap();
        file.write_all(&blessed.to_be_bytes()).unwrap();
        file.sync_all().unwrap();
    }

    pub(crate) fn guest_test_baseline(disk: &Path) {
        fixture_system_name(disk, "System Folder", "System Foldez");
        for name in ["System", "Finder", "Mac OS ROM"] {
            crate::hfsplus_pkg_fs::install_file(
                disk,
                &HfsPlusFileSpec {
                    install_path: &format!("/System Foldez/{name}"),
                    data_fork: b"test system data",
                    resource_fork: b"test resources",
                    file_type: *b"TEST",
                    file_creator: *b"TEST",
                    fd_flags: 0,
                },
            )
            .unwrap();
        }
        for path in [
            "/System Foldez/Apple Menu Items",
            "/System Foldez/Appearance/Desktop Pictures",
            "/System Foldez/Preferences",
        ] {
            crate::hfsplus_pkg_fs::ensure_folder(disk, path).unwrap();
        }
        fixture_system_name(disk, "System Foldez", "System Folder");
    }

    pub(crate) fn write_guest_marker(disk: &Path, bytes: &[u8]) {
        let payload = match bytes {
            b"SS93-v1 app=0" => b"SHEEPSTATION-OS-RECEIPT/1\rOS=9.3\rAPP=0\rGT_PREINSTALLED=0\r",
            b"SS93-v1 app=1" => b"SHEEPSTATION-OS-RECEIPT/1\rOS=9.3\rAPP=1\rGT_PREINSTALLED=0\r",
            other => other,
        };
        fixture_system_name(disk, "System Folder", "System Foldez");
        crate::hfsplus_pkg_fs::ensure_folder(disk, "/System Foldez/Preferences").unwrap();
        crate::hfsplus_pkg_fs::install_file(
            disk,
            &HfsPlusFileSpec {
                install_path: "/System Foldez/Preferences/SheepStation OS Receipt",
                data_fork: payload,
                resource_fork: b"",
                file_type: *b"TEXT",
                file_creator: *b"SSOS",
                fd_flags: 0,
            },
        )
        .unwrap();
        fixture_system_name(disk, "System Foldez", "System Folder");
    }

    /// Local release bytes never enter the repository. Target must be a disposable stopped copy.
    #[test]
    #[ignore = "requires SS409_COMPANION and optionally SS409_STOPPED_TARGET"]
    fn real_guest_companion_and_stopped_target() {
        let dir = std::env::var_os("SS409_COMPANION").expect("SS409_COMPANION");
        let b = load_pinned_upgrade_disc_bundle(Path::new(&dir)).unwrap();
        verify_guest_companion(&b).unwrap();
        let Some(target) = std::env::var_os("SS409_STOPPED_TARGET") else {
            return;
        };
        let root = crate::test_support::TempDir::new("real-guest-adoption");
        vm::test_with_library_root(root.path(), || {
            let mut p = make_enhanced_mac("real-guest");
            let dest = disk_of("real-guest");
            // APFS clone avoids changing or sharing a writable inode with the supplied copy.
            assert!(std::process::Command::new("cp")
                .args(["-c", "-f"])
                .arg(&target)
                .arg(&dest)
                .status()
                .unwrap()
                .success());
            p = vm::get_profile(&p.id).unwrap();
            let dir = vm::vm_dir_for(&p.id);
            let lease = vm::lock_storage(&p.id).unwrap();
            let before = package_install::sha256_file_stream(&dest).unwrap();
            // The real guest must publish its own selection record. Keep missing
            // and malformed marker controls in the synthetic tests below.
            assert!(adopt_guest_install(&p, &dir, &lease, &b).unwrap());
            assert!(adopt_guest_install(&p, &dir, &lease, &b).unwrap());
            assert_eq!(before, package_install::sha256_file_stream(&dest).unwrap());
        });
    }

    #[test]
    #[ignore = "requires SS409_COMPANION local release directory"]
    fn real_companion_payloads_on_disposable_target() {
        let source = std::env::var_os("SS409_COMPANION").expect("SS409_COMPANION");
        let b = load_pinned_upgrade_disc_bundle(Path::new(&source)).unwrap();
        verify_guest_companion(&b).unwrap();
        let root = crate::test_support::TempDir::new("real-payload-target");
        vm::test_with_library_root(root.path(), || {
            let p = make_enhanced_mac("release-payloads");
            let disk = disk_of(&p.id);
            guest_test_baseline(&disk);
            for entry in &b.catalog.packages {
                for desc in &entry.payloads {
                    let f =
                        sheeppkg_v2::inspect_offline_payload_file(&b.media_path, &desc.source_path)
                            .unwrap();
                    crate::hfsplus_pkg_fs::install_file(
                        &disk,
                        &HfsPlusFileSpec {
                            install_path: &desc.install_path,
                            data_fork: &f.data_fork,
                            resource_fork: &f.resource_fork,
                            file_type: f.file_type,
                            file_creator: f.creator,
                            fd_flags: f.fd_flags,
                        },
                    )
                    .unwrap();
                }
            }
            write_guest_marker(
                &disk,
                b"SHEEPSTATION-OS-RECEIPT/1\rOS=9.3\rAPP=1\rGT_PREINSTALLED=0\r",
            );
            let dir = vm::vm_dir_for(&p.id);
            let lease = vm::lock_storage(&p.id).unwrap();
            let before = package_install::sha256_file_stream(&disk).unwrap();
            assert!(adopt_guest_install(&p, &dir, &lease, &b).unwrap());
            assert!(adopt_guest_install(&p, &dir, &lease, &b).unwrap());
            assert_eq!(before, package_install::sha256_file_stream(&disk).unwrap());
            assert_eq!(
                installed_state::installed_on_disk(&p, &dir).unwrap().len(),
                2
            );
        });
    }

    pub(crate) fn guest_bundle(dir: &Path) -> LoadedUpgradeDiscBundle {
        let mut b = load_test_bundle(dir);
        let resources =
            crate::preformat::build_resource_fork(&[("SS93", 128, b"SHEEPSTATION-OS-RECEIPT/1")])
                .unwrap();
        add_guest_installer(&mut b, &resources);
        b
    }

    fn add_guest_installer(b: &mut LoadedUpgradeDiscBundle, resources: &[u8]) {
        let paths: Vec<_> = b
            .catalog
            .packages
            .iter()
            .flat_map(|e| &e.payloads)
            .collect();
        let files: Vec<_> = paths
            .iter()
            .map(|p| {
                sheeppkg_v2::inspect_offline_payload_file(&b.media_path, &p.source_path).unwrap()
            })
            .collect();
        let mut specs: Vec<_> = paths
            .iter()
            .zip(&files)
            .map(|(p, f)| HfsPlusFileSpec {
                install_path: &p.source_path,
                data_fork: &f.data_fork,
                resource_fork: &f.resource_fork,
                file_type: f.file_type,
                file_creator: f.creator,
                fd_flags: f.fd_flags,
            })
            .collect();
        specs.push(HfsPlusFileSpec {
            install_path: "/OS Upgrades/Install SheepStation OS",
            data_fork: b"Joy!peffpwpcinstaller",
            resource_fork: resources,
            file_type: *b"APPL",
            file_creator: *b"SS93",
            fd_flags: 0x0400,
        });
        pkg_test::build_test_upgrade_disc_image(&b.media_path, &specs).unwrap();
        let bytes = std::fs::read(&b.media_path).unwrap();
        b.pin.image_sha256 = sheeppkg_v2::sha256_hex(&bytes);
        b.catalog.media.image_sha256 = b.pin.image_sha256.clone();
        b.catalog.media.image_size_bytes = bytes.len() as u64;
        b.catalog_bytes = serde_json::to_vec(&b.catalog).unwrap();
        b.pin.catalog_sha256 = sheeppkg_v2::sha256_hex(&b.catalog_bytes);
        std::fs::write(
            b.dir.join(UPGRADE_DISC_PIN_FILENAME),
            serde_json::to_vec(&b.pin).unwrap(),
        )
        .unwrap();
        std::fs::write(b.dir.join(UPGRADE_DISC_CATALOG_FILENAME), &b.catalog_bytes).unwrap();
    }

    #[test]
    fn guest_target_preflight_requires_a_clean_922_hfsplus_disk() {
        vm::test_fixtures::with_temp_dir(|root| {
            let disk = root.join("target.dsk");
            std::fs::write(&disk, b"not an HFS+ disk").unwrap();
            assert!(verify_guest_target(&disk).unwrap_err().contains("clean Mac OS Extended (HFS+) 9.2.2"));
            crate::hfsplus_pkg_fs::test_support::write_synthetic_hfsplus_system_image_sized(&disk, 1024);
            guest_test_baseline(&disk);
            verify_guest_target(&disk).unwrap();
            let mut dirty = std::fs::read(&disk).unwrap();
            dirty[64 * 512 + 1024 + 6] &= !1;
            std::fs::write(&disk, dirty).unwrap();
            assert!(verify_guest_target(&disk).unwrap_err().contains("cleanly unmounted"));
        });
    }

    #[test]
    fn restored_os_receipts_cannot_certify_an_interrupted_second_setup() {
        vm::test_fixtures::with_temp_dir(|root| {
            let b = guest_bundle(&root.join("disc"));
            let mut p = make_enhanced_mac("retry-restored");
            p.ram_mb = 256;
            p.native_nvram_device = Some("test".into());
            let disk = disk_of(&p.id);
            guest_test_baseline(&disk);
            let baseline = std::fs::read(&disk).unwrap();
            let dir = vm::vm_dir_for(&p.id);
            let lease = vm::lock_storage(&p.id).unwrap();
            let copy = |desc: &sheeppkg_v2::PackagePayloadDescriptor| {
                // The retry retains the identical files already copied by the first attempt.
                if sheeppkg_v2::inspect_offline_payload_file(&disk, &desc.install_path).is_ok() {
                    return;
                }
                let f = sheeppkg_v2::inspect_offline_payload_file(&b.media_path, &desc.source_path)
                    .unwrap();
                crate::hfsplus_pkg_fs::install_file(
                    &disk,
                    &HfsPlusFileSpec {
                        install_path: &desc.install_path,
                        data_fork: &f.data_fork,
                        resource_fork: &f.resource_fork,
                        file_type: f.file_type,
                        file_creator: f.creator,
                        fd_flags: f.fd_flags,
                    },
                )
                .unwrap();
            };
            for entry in &b.catalog.packages {
                for desc in &entry.payloads {
                    copy(desc);
                }
            }
            write_guest_marker(
                &disk,
                b"SHEEPSTATION-OS-RECEIPT/1\rOS=9.3\rAPP=1\rGT_PREINSTALLED=0\r",
            );
            assert!(adopt_guest_install(&p, &dir, &lease, &b).unwrap());
            assert!(evaluate_upgrade_disc_status(&p, &dir, Ok(&b), true, None, false).already_upgraded);
            std::fs::write(&disk, baseline).unwrap();
            installed_state::reconcile_installed_packages(&p, &dir, &lease).unwrap();
            assert!(installed_state::installed_on_disk(&p, &dir)
                .unwrap()
                .is_empty());
            // A second installer copied one OS file and the app before Force Stop.
            copy(&b.catalog.packages[0].payloads[1]);
            for desc in &b.catalog.packages[1].payloads {
                copy(desc);
            }
            assert!(installed_state::installed_on_disk(&p, &dir)
                .unwrap()
                .contains_key(SHEEPSTATION_OS_PACKAGE_ID));
            for setup in [
                vm::Os93Setup::Pending,
                vm::Os93Setup::Checking,
                vm::Os93Setup::Incomplete,
            ] {
                p.os93_setup = Some(setup);
                let actual =
                    installed_state::reconcile_installed_packages(&p, &dir, &lease).unwrap();
                assert!(!actual.contains_key(SHEEPSTATION_OS_PACKAGE_ID));
                assert!(actual.contains_key(&b.catalog.packages[1].package_id));
                for busy in [None, Some("running")] {
                    let status = evaluate_upgrade_disc_status(&p, &dir, Ok(&b), true, busy, false);
                    assert!(!status.already_upgraded);
                    assert!(!status
                        .packages
                        .iter()
                        .any(|entry| entry.package_id == SHEEPSTATION_OS_PACKAGE_ID
                            && entry.installed));
                }
            }
            vm::save_test_manifest(&[p.clone()]).unwrap();
            let cd = root.join("apple.iso");
            std::fs::write(&cd, b"preflighted separately").unwrap();
            vm::begin_os93_setup(&p.id, cd.to_str().unwrap(), &lease).unwrap();
            assert!(adopt_guest_install(&p, &dir, &lease, &b).is_err());
            for entry in &b.catalog.packages {
                for desc in &entry.payloads {
                    copy(desc);
                }
            }
            write_guest_marker(
                &disk,
                b"SHEEPSTATION-OS-RECEIPT/1\rOS=9.3\rAPP=1\rGT_PREINSTALLED=0\r",
            );
            let clean = std::fs::read(&disk).unwrap();
            let mut dirty = clean.clone();
            dirty[64 * 512 + 1024 + 6] &= !1;
            std::fs::write(&disk, dirty).unwrap();
            assert!(adopt_guest_install(&p, &dir, &lease, &b)
                .unwrap_err()
                .contains("cleanly unmounted"));
            std::fs::write(&disk, &clean).unwrap();
            package_install::set_install_fault(Some("guest-adopt-receipt-dir-sync"));
            assert!(adopt_guest_install(&p, &dir, &lease, &b).is_err());
            package_install::set_install_fault(None);
            for busy in [None, Some("running")] {
                assert!(!evaluate_upgrade_disc_status(&p, &dir, Ok(&b), true, busy, false).already_upgraded);
            }
            vm::save_test_manifest(&[p.clone()]).unwrap();
            vm::begin_os93_setup(&p.id, cd.to_str().unwrap(), &lease).unwrap();
            assert!(adopt_guest_install(&p, &dir, &lease, &b).unwrap());
            assert!(adopt_guest_install(&p, &dir, &lease, &b).unwrap());
            p.os93_setup = None; // The setup owner clears this only after successful adoption.
            assert!(
                evaluate_upgrade_disc_status(&p, &dir, Ok(&b), true, None, false).already_upgraded
            );
            assert_eq!(std::fs::read(&disk).unwrap(), clean);
        });
    }

    #[test]
    fn guest_adoption_requires_every_os_fork_and_retries_receipts() {
        let root = crate::test_support::TempDir::new("guest-adoption");
        vm::test_with_library_root(root.path(), || {
            let b = guest_bundle(&root.path().join("disc"));
            verify_guest_companion(&b).unwrap();
            let p = make_enhanced_mac("guest");
            guest_test_baseline(&disk_of("guest"));
            let dir = vm::vm_dir_for("guest");
            let lease = vm::lock_storage("guest").unwrap();
            assert!(!adopt_guest_install(&p, &dir, &lease, &b).unwrap());
            let os = &b.catalog.packages[0];
            for (i, desc) in os.payloads.iter().enumerate() {
                let f = sheeppkg_v2::inspect_offline_payload_file(&b.media_path, &desc.source_path)
                    .unwrap();
                crate::hfsplus_pkg_fs::install_file(
                    &disk_of("guest"),
                    &HfsPlusFileSpec {
                        install_path: &desc.install_path,
                        data_fork: &f.data_fork,
                        resource_fork: &f.resource_fork,
                        file_type: f.file_type,
                        file_creator: f.creator,
                        fd_flags: f.fd_flags,
                    },
                )
                .unwrap();
                if i + 1 < os.payloads.len() {
                    assert!(adopt_guest_install(&p, &dir, &lease, &b).is_err());
                    assert!(!package_install::installed_receipts_dir(&dir).exists());
                }
            }
            assert!(adopt_guest_install(&p, &dir, &lease, &b).is_err());
            write_guest_marker(
                &disk_of("guest"),
                b"SHEEPSTATION-OS-RECEIPT/1\rOS=9.3\rAPP=0\rGT_PREINSTALLED=0\r",
            );
            let before = std::fs::read(disk_of("guest")).unwrap();
            package_install::set_install_fault(Some("guest-adopt-receipt-dir-sync"));
            assert!(adopt_guest_install(&p, &dir, &lease, &b).is_err());
            package_install::set_install_fault(None);
            assert!(adopt_guest_install(&p, &dir, &lease, &b).unwrap());
            let receipt = std::fs::read(
                package_install::installed_receipt_path(&dir, SHEEPSTATION_OS_PACKAGE_ID).unwrap(),
            )
            .unwrap();
            assert!(adopt_guest_install(&p, &dir, &lease, &b).unwrap());
            assert_eq!(
                receipt,
                std::fs::read(
                    package_install::installed_receipt_path(&dir, SHEEPSTATION_OS_PACKAGE_ID)
                        .unwrap()
                )
                .unwrap()
            );
            assert_eq!(before, std::fs::read(disk_of("guest")).unwrap());
            assert_eq!(
                installed_state::installed_on_disk(&p, &dir).unwrap().len(),
                1
            );
            let app = &b.catalog.packages[1].payloads[0];
            let f =
                sheeppkg_v2::inspect_offline_payload_file(&b.media_path, &app.source_path).unwrap();
            crate::hfsplus_pkg_fs::install_file(
                &disk_of("guest"),
                &HfsPlusFileSpec {
                    install_path: &app.install_path,
                    data_fork: &f.data_fork,
                    resource_fork: b"damaged",
                    file_type: f.file_type,
                    file_creator: f.creator,
                    fd_flags: f.fd_flags,
                },
            )
            .unwrap();
            assert!(adopt_guest_install(&p, &dir, &lease, &b).unwrap());
            assert!(package_install::load_installed_receipt(
                &dir,
                &b.catalog.packages[1].package_id
            )
            .unwrap()
            .is_none());
        });
    }

    #[test]
    fn guest_selection_record_and_receipt_order() {
        let root = crate::test_support::TempDir::new("guest-selection");
        vm::test_with_library_root(root.path(), || {
            let b = guest_bundle(&root.path().join("disc"));
            for (id, marker, app, success) in [
                (
                    "invalid",
                    b"SHEEPSTATION-OS-RECEIPT/1\rOS=9.3\rAPP=0\rGT_PREINSTALLED=0\n".as_slice(),
                    false,
                    false,
                ),
                (
                    "missing-app",
                    b"SHEEPSTATION-OS-RECEIPT/1\rOS=9.3\rAPP=1\rGT_PREINSTALLED=0\r".as_slice(),
                    false,
                    false,
                ),
                (
                    "selected",
                    b"SHEEPSTATION-OS-RECEIPT/1\rOS=9.3\rAPP=1\rGT_PREINSTALLED=0\r".as_slice(),
                    true,
                    true,
                ),
                (
                    "selected-gt1",
                    b"SHEEPSTATION-OS-RECEIPT/1\rOS=9.3\rAPP=1\rGT_PREINSTALLED=1\r".as_slice(),
                    true,
                    true,
                ),
                (
                    "unchecked-gt1",
                    b"SHEEPSTATION-OS-RECEIPT/1\rOS=9.3\rAPP=0\rGT_PREINSTALLED=1\r".as_slice(),
                    true,
                    true,
                ),
                (
                    "unchecked-identical",
                    b"SHEEPSTATION-OS-RECEIPT/1\rOS=9.3\rAPP=0\rGT_PREINSTALLED=0\r".as_slice(),
                    true,
                    true,
                ),
            ] {
                let p = make_enhanced_mac(id);
                let disk = disk_of(id);
                guest_test_baseline(&disk);
                for entry in &b.catalog.packages {
                    if entry.kind != UPGRADE_KIND_OS && !app {
                        continue;
                    }
                    for desc in &entry.payloads {
                        let f = sheeppkg_v2::inspect_offline_payload_file(
                            &b.media_path,
                            &desc.source_path,
                        )
                        .unwrap();
                        crate::hfsplus_pkg_fs::install_file(
                            &disk,
                            &HfsPlusFileSpec {
                                install_path: &desc.install_path,
                                data_fork: &f.data_fork,
                                resource_fork: &f.resource_fork,
                                file_type: f.file_type,
                                file_creator: f.creator,
                                fd_flags: f.fd_flags,
                            },
                        )
                        .unwrap();
                    }
                }
                write_guest_marker(&disk, marker);
                let dir = vm::vm_dir_for(id);
                let lease = vm::lock_storage(id).unwrap();
                if id.starts_with("unchecked") {
                    assert!(adopt_guest_install(&p, &dir, &lease, &b).unwrap());
                    assert_eq!(
                        installed_state::installed_on_disk(&p, &dir).unwrap().len(),
                        1
                    );
                    assert!(package_install::load_installed_receipt(
                        &dir,
                        &b.catalog.packages[1].package_id
                    )
                    .unwrap()
                    .is_none());
                    continue;
                }
                if success {
                    package_install::set_install_fault(Some("guest-adopt-receipt-dir-sync"));
                    assert!(adopt_guest_install(&p, &dir, &lease, &b).is_err());
                    package_install::set_install_fault(None);
                    assert!(package_install::load_installed_receipt(
                        &dir,
                        SHEEPSTATION_OS_PACKAGE_ID
                    )
                    .unwrap()
                    .is_none());
                    assert!(package_install::load_installed_receipt(
                        &dir,
                        &b.catalog.packages[1].package_id
                    )
                    .unwrap()
                    .is_some());
                    assert!(adopt_guest_install(&p, &dir, &lease, &b).unwrap());
                    assert!(adopt_guest_install(&p, &dir, &lease, &b).unwrap());
                    assert_eq!(
                        installed_state::installed_on_disk(&p, &dir).unwrap().len(),
                        2
                    );
                    let mut bytes = std::fs::read(&disk).unwrap();
                    bytes[64 * 512 + 1024 + 6] &= !1; // clear HFS+ clean-unmount bit
                    std::fs::write(&disk, bytes).unwrap();
                    assert!(adopt_guest_install(&p, &dir, &lease, &b)
                        .unwrap_err()
                        .contains("cleanly unmounted"));
                } else {
                    assert!(adopt_guest_install(&p, &dir, &lease, &b).is_err());
                    assert!(!package_install::installed_receipts_dir(&dir).exists());
                }
            }
        });
    }

    #[test]
    fn guest_companion_requires_the_completion_protocol_even_when_pinned() {
        let root = crate::test_support::TempDir::new("guest-protocol");
        // The #424 application has resources and the same APPL/SS93 identity.
        // The protocol must be at the declared type and ID, with an exact value.
        for (case, item) in [
            ("pr424", ("DLOG", 128, b"installer".as_slice())),
            ("wrong-id", ("SS93", 129, b"SHEEPSTATION-OS-RECEIPT/1".as_slice())),
            ("legacy-v1", ("SS93", 128, b"SS93-v1".as_slice())),
            ("future", ("SS93", 128, b"SHEEPSTATION-OS-RECEIPT/2".as_slice())),
        ] {
            let resources = crate::preformat::build_resource_fork(&[item]).unwrap();
            let mut b = load_test_bundle(&root.path().join(case));
            add_guest_installer(&mut b, &resources);
            assert!(verify_guest_companion(&b)
                .unwrap_err()
                .contains("SHEEPSTATION-OS-RECEIPT/1"));
        }
        verify_guest_companion(&guest_bundle(&root.path().join("current"))).unwrap();
    }

    #[test]
    fn guest_adoption_ignores_legacy_beta1_marker_file() {
        let root = crate::test_support::TempDir::new("guest-no-beta1-migration");
        vm::test_with_library_root(root.path(), || {
            let b = guest_bundle(&root.path().join("disc"));
            let p = make_enhanced_mac("legacy-beta1");
            let disk = disk_of(&p.id);
            guest_test_baseline(&disk);
            for desc in &b.catalog.packages[0].payloads {
                let f =
                    sheeppkg_v2::inspect_offline_payload_file(&b.media_path, &desc.source_path)
                        .unwrap();
                crate::hfsplus_pkg_fs::install_file(
                    &disk,
                    &HfsPlusFileSpec {
                        install_path: &desc.install_path,
                        data_fork: &f.data_fork,
                        resource_fork: &f.resource_fork,
                        file_type: f.file_type,
                        file_creator: f.creator,
                        fd_flags: f.fd_flags,
                    },
                )
                .unwrap();
            }
            fixture_system_name(&disk, "System Folder", "System Foldez");
            crate::hfsplus_pkg_fs::ensure_folder(&disk, "/System Foldez/Preferences").unwrap();
            crate::hfsplus_pkg_fs::install_file(
                &disk,
                &HfsPlusFileSpec {
                    install_path: "/System Foldez/Preferences/SheepStation 9.3 Install",
                    data_fork: b"SS93-v1 app=0",
                    resource_fork: b"",
                    file_type: *b"TEXT",
                    file_creator: *b"SS93",
                    fd_flags: 0,
                },
            )
            .unwrap();
            fixture_system_name(&disk, "System Foldez", "System Folder");
            let dir = vm::vm_dir_for(&p.id);
            let lease = vm::lock_storage(&p.id).unwrap();
            assert!(adopt_guest_install(&p, &dir, &lease, &b)
                .unwrap_err()
                .contains("partial or changed"));
        });
    }

    #[test]
    fn guest_companion_refuses_missing_installer_and_changed_image() {
        let root = crate::test_support::TempDir::new("guest-companion");
        assert!(verify_guest_companion(&load_test_bundle(&root.path().join("old"))).is_err());
        let b = guest_bundle(&root.path().join("new"));
        let mut bytes = std::fs::read(&b.media_path).unwrap();
        *bytes.last_mut().unwrap() ^= 1;
        std::fs::write(&b.media_path, bytes).unwrap();
        assert!(verify_guest_companion(&b).unwrap_err().contains("SHA-256"));
    }

    fn load_test_bundle(dir: &Path) -> LoadedUpgradeDiscBundle {
        load_pinned_upgrade_disc_bundle(&build_pinned_bundle(dir, false)).unwrap()
    }

    /// The same synthetic disc, republished as another OS release (a full version).
    pub(crate) fn load_test_bundle_for(version: &str, dir: &Path) -> LoadedUpgradeDiscBundle {
        let mut bundle = load_test_bundle(dir);
        republish(&mut bundle, version);
        bundle
    }

    pub(crate) fn republish(bundle: &mut LoadedUpgradeDiscBundle, version: &str) {
        let line = version.split('-').next().unwrap().trim_end_matches(".0");
        bundle.catalog.disc_version = version.into();
        bundle.catalog.target_os_version = line.into();
        bundle.catalog.packages[0].version = version.into();
        bundle.catalog_bytes = serde_json::to_vec_pretty(&bundle.catalog).unwrap();
        bundle.pin.catalog_sha256 = sheeppkg_v2::sha256_hex(&bundle.catalog_bytes);
    }

    pub(crate) fn make_enhanced_mac(id: &str) -> VmProfile {
        let vm_dir = vm::test_fixtures::fixture_vm_dir(id);
        std::fs::create_dir_all(&vm_dir).unwrap();
        let disk = vm_dir.join("system.dsk");
        crate::hfsplus_pkg_fs::test_support::write_synthetic_hfsplus_system_image_sized(
            &disk, 1024,
        );
        std::fs::write(vm_dir.join("prefs"), "machine newworld\n").unwrap();
        let profile = make_test_profile(id, &disk, Some("enhanced"));
        vm::save_test_manifest(&[profile.clone()]).unwrap();
        profile
    }

    fn install_disc(id: &str, bundle: &LoadedUpgradeDiscBundle) -> Result<(), String> {
        install_with_notes(id, bundle).map(|_| ())
    }

    pub(crate) fn install_with_notes(
        id: &str,
        bundle: &LoadedUpgradeDiscBundle,
    ) -> Result<Vec<String>, String> {
        install_selected(id, bundle, None)
    }

    pub(crate) fn install_selected(
        id: &str,
        bundle: &LoadedUpgradeDiscBundle,
        selected: Option<&[&str]>,
    ) -> Result<Vec<String>, String> {
        let profile = vm::get_profile(id)?;
        let vm_dir = vm::vm_dir_for(id);
        let lease = vm::lock_storage(id)?;
        let verified = sheeppkg_v2::verify_and_pin_pinned_upgrade_disc(
            &profile,
            &vm_dir,
            &bundle.media_path,
            &bundle.catalog_bytes,
            &bundle.pin.catalog_sha256,
            &PackageAdmissionContext::default(),
            &bundle.dir.join("sealed"),
        )?;
        install_verified_upgrade_disc(&profile, &vm_dir, &lease, &verified, selected, None)
            .map(|outcome| outcome.notes)
    }

    fn remove_sample_tool(id: &str) -> Result<(), String> {
        let lease = vm::lock_storage(id)?;
        remove_installed_package(
            &vm::get_profile(id)?,
            &vm::vm_dir_for(id),
            &lease,
            SAMPLE_TOOL_ID,
            None,
        )
    }

    /// The package check the supervisor makes before every guest start.
    pub(crate) fn start_check(id: &str) -> Result<(), String> {
        let lease = vm::lock_storage(id)?;
        package_install::recover_before_start(id, &lease)
    }

    pub(crate) fn disk_of(id: &str) -> PathBuf {
        PathBuf::from(vm::get_profile(id).unwrap().system_disk.unwrap())
    }

    fn has_sample_tool(id: &str) -> bool {
        sheeppkg_v2::inspect_offline_payload_file(&disk_of(id), SAMPLE_TOOL_PATH).is_ok()
    }

    pub(crate) fn os_version_of(id: &str) -> Result<SheepStationOsVersion, String> {
        sheeppkg_v2::detect_installed_os_version(&vm::get_profile(id)?, &vm::vm_dir_for(id))
    }

    /// Every fact a package operation can change, to prove a Mac was left alone.
    pub(crate) fn package_state(id: &str) -> (Vec<u8>, Vec<u8>, Vec<(PathBuf, Vec<u8>)>) {
        let vm_dir = vm::vm_dir_for(id);
        let mut receipts: Vec<_> =
            std::fs::read_dir(package_install::installed_receipts_dir(&vm_dir))
                .into_iter()
                .flatten()
                .map(|e| e.unwrap().path())
                .map(|p| (p.clone(), std::fs::read(p).unwrap()))
                .collect();
        receipts.sort();
        (
            std::fs::read(disk_of(id)).unwrap(),
            std::fs::read(package_install::journal_path(&vm_dir)).unwrap(),
            receipts,
        )
    }

    /// An installed file: its path on the Mac, data fork and resource fork.
    pub(crate) type TestFile<'a> = (&'a str, &'a [u8], &'a [u8]);

    pub(crate) struct TestPackage<'a> {
        pub(crate) id: &'a str,
        pub(crate) version: &'a str,
        pub(crate) files: &'a [TestFile<'a>],
        pub(crate) needs: Option<(&'a str, &'a str)>,
    }

    /// A pinned disc with exactly these packages. The first one is the OS.
    pub(crate) fn make_disc(dir: &Path, packages: &[TestPackage<'_>]) -> LoadedUpgradeDiscBundle {
        let mut bundle = load_test_bundle(dir);
        let mut specs = Vec::new();
        let mut entries = Vec::new();
        let sources: Vec<String> = (0..99).map(|n| format!("/File {n:02}")).collect();
        for package in packages {
            let mut payloads = Vec::new();
            for &(install_path, data_fork, resource_fork) in package.files {
                let source_path = &sources[specs.len()];
                specs.push(HfsPlusFileSpec {
                    install_path: source_path,
                    data_fork,
                    resource_fork,
                    file_type: *b"TEST",
                    file_creator: *b"ttxt",
                    fd_flags: 0,
                });
                payloads.push(PackagePayloadDescriptor {
                    source_path: source_path.clone(),
                    install_path: install_path.into(),
                    data_fork_sha256: sheeppkg_v2::sha256_hex(data_fork),
                    data_fork_bytes: data_fork.len() as u64,
                    resource_fork_sha256: sheeppkg_v2::sha256_hex(resource_fork),
                    resource_fork_bytes: resource_fork.len() as u64,
                    finder_metadata: FinderMetadata {
                        file_type: "TEST".into(),
                        creator: "ttxt".into(),
                        fd_flags: 0,
                    },
                });
            }
            let mut entry = bundle.catalog.packages[usize::from(!entries.is_empty())].clone();
            entry.package_id = package.id.into();
            entry.version = package.version.into();
            entry.dependencies = package
                .needs
                .iter()
                .map(|(id, min)| sheeppkg_v2::PackageDependency {
                    package_id: id.to_string(),
                    min_version: min.to_string(),
                })
                .collect();
            entry.payloads = payloads;
            entries.push(entry);
        }
        pkg_test::build_test_upgrade_disc_image(&bundle.media_path, &specs).unwrap();
        let image = std::fs::read(&bundle.media_path).unwrap();
        bundle.catalog.media.image_sha256 = sheeppkg_v2::sha256_hex(&image);
        bundle.catalog.media.image_size_bytes = image.len() as u64;
        bundle.catalog.packages = entries;
        republish(&mut bundle, packages[0].version);
        bundle
    }

    #[test]
    fn duplicate_of_upgraded_mac_starts_and_manages_its_own_packages() {
        let root = crate::test_support::TempDir::new("ss-upgrade-duplicate");
        vm::test_with_library_root(root.path(), || {
            let source = "upgraded-source";
            make_enhanced_mac(source);
            install_disc(source, &load_test_bundle(&root.path().join("disc-9.3"))).unwrap();
            let source_before = package_state(source);

            let copy = vm::duplicate_profile(source, "Copy").unwrap().id;
            start_check(&copy).unwrap();
            assert_eq!(os_version_of(&copy), Ok(SheepStationOsVersion::V9_3_BETA_1));

            // An interrupted removal on the copy recovers from the copy's own journal.
            package_install::set_install_fault(Some("commit-rename"));
            let interrupted = remove_sample_tool(&copy);
            package_install::set_install_fault(None);
            assert!(interrupted.unwrap_err().contains("commit-rename"));
            start_check(&copy).unwrap();
            assert!(!has_sample_tool(&copy));

            // A later install works too. Disc 9.5 carries the tool the copy just removed.
            install_disc(&copy, &load_test_bundle_for("9.5.0", &root.path().join("disc-9.5"))).unwrap();
            assert!(has_sample_tool(&copy));
            assert_eq!(os_version_of(&copy), Ok(SheepStationOsVersion::V9_5));
            start_check(&copy).unwrap();

            // None of it touched the source Mac's disk, journal or receipts.
            assert!(package_state(source) == source_before, "the source Mac changed");
            assert_eq!(os_version_of(source), Ok(SheepStationOsVersion::V9_3_BETA_1));
            start_check(source).unwrap();
        });
    }

    #[test]
    fn spare_of_upgraded_mac_starts_as_os_9_3() {
        let root = crate::test_support::TempDir::new("ss-upgrade-spare");
        vm::test_with_library_root(root.path(), || {
            let source = "upgraded-source";
            make_enhanced_mac(source);
            install_disc(source, &load_test_bundle(&root.path().join("disc"))).unwrap();
            let source_before = package_state(source);

            let spare = vm::create_spare_mac_profile(source, None).unwrap().id;
            start_check(&spare).unwrap();
            assert_eq!(os_version_of(&spare), Ok(SheepStationOsVersion::V9_3_BETA_1));
            assert!(package_state(source) == source_before, "the source Mac changed");
        });
    }

    /// Beta 1 is on real Macs, recorded the way the build that shipped it did. It must take every
    /// later release through every gate, one at a time or past some of them.
    #[test]
    fn upgraded_macs_take_every_later_release_and_refuse_the_rest() {
        let root = crate::test_support::TempDir::new("ss-upgrade-path");
        vm::test_with_library_root(root.path(), || {
            let disc = |version: &str| {
                load_test_bundle_for(version, &root.path().join(format!("disc-{version}")))
            };
            let paths: [&[(&str, &str)]; 3] = [
                &[("9.3.0", "9.3"), ("9.4.0", "9.4"), ("9.5.0", "9.5")],
                &[("9.4.0", "9.4")],
                &[("9.3.0", "9.3"), ("9.5.0", "9.5")],
            ];
            for (n, path) in paths.into_iter().enumerate() {
                let id = &format!("path-mac-{n}");
                make_enhanced_mac(id);
                install_disc(id, &load_test_bundle(&root.path().join("disc-beta"))).unwrap();
                let receipt = package_install::installed_receipts_dir(&vm::vm_dir_for(id))
                    .join(format!("{SHEEPSTATION_OS_PACKAGE_ID}.json"));
                let receipt = std::fs::read_to_string(receipt).unwrap();
                assert!(receipt.contains(r#""version": "9.3","#), "{receipt}");

                let mut older = vec![("9.3.0-beta.1", "9.3 Beta 1")];
                for &(version, label) in path {
                    let newer = disc(version);
                    let status = status_of(id, &newer);
                    assert!(status.eligible, "{version}: {:?}", status.ineligible_reason);
                    assert_eq!(status.target_os_version.as_deref(), Some(label));
                    install_disc(id, &newer).unwrap();
                    start_check(id).unwrap();
                    let status = status_of(id, &newer);
                    assert_eq!(status.current_os_version, label);
                    assert_eq!(installed_ids(&status), [SHEEPSTATION_OS_PACKAGE_ID, SAMPLE_TOOL_ID]);

                    // This release and every one before it is now refused, with a way back.
                    older.push((version, label));
                    let before = package_state(id);
                    for (version, target) in &older {
                        let disc = disc(version);
                        let reason = status_of(id, &disc).ineligible_reason.unwrap();
                        assert!(reason.contains(&format!("has SheepStation OS {label}")), "{reason}");
                        assert!(reason.contains(target), "{reason}");
                        assert!(reason.contains("restore a disk backup made before"), "{reason}");
                        assert_eq!(install_disc(id, &disc), Err(reason));
                    }
                    assert!(package_state(id) == before, "a refusal changed the Mac");
                }
            }
        });
    }

    /// The installer checks again itself: the Mac can change after the disc was verified for it.
    #[test]
    fn installer_refuses_a_disc_the_mac_has_caught_up_with() {
        let root = crate::test_support::TempDir::new("ss-upgrade-recheck");
        vm::test_with_library_root(root.path(), || {
            let id = "recheck-mac";
            let profile = make_enhanced_mac(id);
            let vm_dir = vm::vm_dir_for(id);
            let disc = load_test_bundle_for("9.3.0", &root.path().join("disc-9.3"));
            let verified = sheeppkg_v2::verify_and_pin_pinned_upgrade_disc(
                &profile,
                &vm_dir,
                &disc.media_path,
                &disc.catalog_bytes,
                &disc.pin.catalog_sha256,
                &PackageAdmissionContext::default(),
                &disc.dir.join("sealed"),
            )
            .unwrap();
            install_disc(id, &load_test_bundle_for("9.4.0", &root.path().join("disc-9.4"))).unwrap();
            let lease = vm::lock_storage(id).unwrap();
            let refusal =
                install_verified_upgrade_disc(&profile, &vm_dir, &lease, &verified, None, None)
                    .unwrap_err();
            assert!(refusal.contains("has the older 9.3"), "{refusal}");
        });
    }

    /// The synthetic disk has no Apple_Driver_ATA, which an installed Mac's backup must have.
    /// Hold the installer role across backup and restore to skip only that check.
    pub(crate) fn as_installer<T>(id: &str, action: impl FnOnce() -> T) -> T {
        let set_role = |role: &str| {
            vm::update_metadata(id, |v| v.newworld_boot_role = Some(role.to_string())).unwrap()
        };
        set_role(vm::NEWWORLD_BOOT_INSTALLER);
        let result = action();
        set_role(vm::NEWWORLD_BOOT_INSTALLED);
        result
    }

    pub(crate) fn back_up(id: &str) -> String {
        as_installer(id, || vm::create_disk_backup(id, true)).unwrap().id
    }

    pub(crate) fn restore(id: &str, backup: &str) {
        as_installer(id, || vm::restore_disk_backup(id, backup)).unwrap();
    }

    pub(crate) fn status_of(id: &str, bundle: &LoadedUpgradeDiscBundle) -> UpgradeDiscStatus {
        let profile = vm::get_profile(id).unwrap();
        evaluate_upgrade_disc_status(&profile, &vm::vm_dir_for(id), Ok(bundle), false, None, false)
    }

    fn installed_ids(status: &UpgradeDiscStatus) -> Vec<&str> {
        status.packages.iter().filter(|p| p.installed).map(|p| p.package_id.as_str()).collect()
    }

    #[track_caller]
    fn assert_stock(id: &str, bundle: &LoadedUpgradeDiscBundle) {
        let status = status_of(id, bundle);
        assert_eq!(status.current_os_version, "9.2.2");
        assert!(!status.already_upgraded);
        assert!(status.eligible, "{:?}", status.ineligible_reason);
        assert_eq!(installed_ids(&status), Vec::<&str>::new());
        assert!(!has_sample_tool(id));
    }

    #[track_caller]
    fn assert_upgraded(id: &str, bundle: &LoadedUpgradeDiscBundle) {
        let status = status_of(id, bundle);
        assert_eq!(status.current_os_version, "9.3 Beta 1");
        assert!(status.already_upgraded);
        assert!(!status.eligible);
        assert_eq!(installed_ids(&status), [SHEEPSTATION_OS_PACKAGE_ID, SAMPLE_TOOL_ID]);
        assert!(has_sample_tool(id));
    }

    #[test]
    fn disk_backup_restores_show_and_manage_what_is_on_the_restored_disk() {
        let root = crate::test_support::TempDir::new("ss-upgrade-restore");
        vm::test_with_library_root(root.path(), || {
            let id = "restored-mac";
            let disc = load_test_bundle(&root.path().join("disc"));
            make_enhanced_mac(id);
            let before_upgrade = back_up(id);
            install_disc(id, &disc).unwrap();
            let after_upgrade = back_up(id);

            // A backup from before the upgrade: stock 9.2.2, starts, and can upgrade again.
            restore(id, &before_upgrade);
            assert_stock(id, &disc);
            start_check(id).unwrap();
            assert_stock(id, &disc);
            assert!(remove_sample_tool(id).unwrap_err().contains("removed nothing"));

            // A backup from after it: OS 9.3 and its app are back.
            restore(id, &after_upgrade);
            assert_upgraded(id, &disc);
            start_check(id).unwrap();
            assert_upgraded(id, &disc);

            // The app can be removed, and the OS upgraded, on a restored disk.
            remove_sample_tool(id).unwrap();
            assert!(!has_sample_tool(id));
            install_disc(id, &load_test_bundle_for("9.5.0", &root.path().join("disc-9.5"))).unwrap();
            assert_eq!(os_version_of(id), Ok(SheepStationOsVersion::V9_5));
            start_check(id).unwrap();
        });
    }

    #[test]
    fn mac_restored_to_before_the_upgrade_can_upgrade_again() {
        let root = crate::test_support::TempDir::new("ss-upgrade-restore-again");
        vm::test_with_library_root(root.path(), || {
            let id = "restored-again";
            let disc = load_test_bundle(&root.path().join("disc"));
            make_enhanced_mac(id);
            let backup = back_up(id);
            install_disc(id, &disc).unwrap();
            // The same backup each time, with no other restore in between.
            for name in ["", ".2", ""] {
                restore(id, &backup);
                assert!(disk_of(id).ends_with(format!("restored-{backup}{name}.dsk")));
                assert_stock(id, &disc);
                start_check(id).unwrap();
                install_disc(id, &disc).unwrap();
                assert_upgraded(id, &disc);
                start_check(id).unwrap();
            }
        });
    }

    /// A restored disk is named after its backup, so restoring the same backup twice gives two
    /// different disks one name. A receipt that only names its disk would then look right.
    #[test]
    fn restoring_the_same_backup_again_does_not_bring_the_upgrade_back() {
        let root = crate::test_support::TempDir::new("ss-upgrade-restore-names");
        vm::test_with_library_root(root.path(), || {
            let id = "renamed-mac";
            let disc = load_test_bundle(&root.path().join("disc"));
            make_enhanced_mac(id);
            let (first, second) = (back_up(id), back_up(id));
            restore(id, &first);
            let name = disk_of(id);
            install_disc(id, &disc).unwrap();
            assert_upgraded(id, &disc);
            restore(id, &second);
            assert_stock(id, &disc);
            restore(id, &first);
            assert_eq!(disk_of(id), name, "the name was not used again");
            assert_stock(id, &disc);
            start_check(id).unwrap();
            install_disc(id, &disc).unwrap();
            assert_upgraded(id, &disc);
        });
    }

    #[test]
    fn copies_of_a_mac_restored_to_before_the_upgrade_can_upgrade() {
        let root = crate::test_support::TempDir::new("ss-upgrade-restore-copy");
        vm::test_with_library_root(root.path(), || {
            let id = "restored-source";
            let disc = load_test_bundle(&root.path().join("disc"));
            make_enhanced_mac(id);
            let backup = back_up(id);
            install_disc(id, &disc).unwrap();
            restore(id, &backup);
            let copy = vm::duplicate_profile(id, "Copy").unwrap().id;
            assert_stock(&copy, &disc);
            install_disc(&copy, &disc).unwrap();
            start_check(&copy).unwrap();
            assert_upgraded(&copy, &disc);
            assert_stock(id, &disc);
        });
    }

    /// "Revert to before last New Classic session" puts the old disk back under the same name.
    #[test]
    fn new_classic_revert_goes_back_to_before_the_upgrade() {
        let root = crate::test_support::TempDir::new("ss-upgrade-newclassic");
        vm::test_with_library_root(root.path(), || {
            let disc = load_test_bundle(&root.path().join("disc"));
            let copy = |from: &Path, to: &Path| std::fs::copy(from, to).map(|_| ());
            let stages = UNFINISHED_INSTALLS.iter().map(|(stage, _)| Some(*stage));
            for (n, stage) in stages.chain([None]).enumerate() {
                let id = &format!("newclassic-mac-{n}");
                let profile = make_enhanced_mac(id);
                vm::take_newclassic_snapshot_with(&profile, copy).unwrap();
                match stage {
                    Some(stage) => stop_install_at(id, &disc, stage),
                    None => install_disc(id, &disc).unwrap(),
                }
                vm::revert_newclassic_snapshot(id).unwrap();
                start_check(id).unwrap_or_else(|e| panic!("{stage:?}: {e}"));
                assert_stock(id, &disc);
                install_disc(id, &disc).unwrap();
                assert_upgraded(id, &disc);
            }
        });
    }

    /// The journal cannot be settled, because something else wrote to the disk after the stop.
    #[test]
    fn new_classic_revert_frees_a_mac_whose_disk_is_unknown() {
        let root = crate::test_support::TempDir::new("ss-upgrade-newclassic-unknown");
        vm::test_with_library_root(root.path(), || {
            let id = "newclassic-unknown-mac";
            let disc = load_test_bundle(&root.path().join("disc"));
            let profile = make_enhanced_mac(id);
            let copy = |from: &Path, to: &Path| std::fs::copy(from, to).map(|_| ());
            vm::take_newclassic_snapshot_with(&profile, copy).unwrap();
            stop_install_at(id, &disc, "commit-rename");
            add_user_file(id, "/Applications (Mac OS 9)/Written Later");
            assert!(start_check(id).is_err());
            vm::revert_newclassic_snapshot(id).unwrap();
            start_check(id).unwrap();
            assert_stock(id, &disc);
        });
    }

    /// A snapshot restore puts older bytes back under the same disk name, so ownership fields
    /// alone cannot show that the receipts are out of date.
    #[test]
    fn snapshot_restores_show_what_is_on_the_restored_disk() {
        let root = crate::test_support::TempDir::new("ss-upgrade-snapshot");
        vm::test_with_library_root(root.path(), || {
            let id = "snapshot-mac";
            let disc = load_test_bundle(&root.path().join("disc"));
            make_enhanced_mac(id);
            let before_upgrade = std::fs::read(disk_of(id)).unwrap();
            install_disc(id, &disc).unwrap();
            let after_upgrade = std::fs::read(disk_of(id)).unwrap();

            // The snapshot is from before the upgrade. The restore starts the Mac at once.
            std::fs::write(disk_of(id), &before_upgrade).unwrap();
            start_check(id).unwrap();
            assert_stock(id, &disc);

            // The restore failed and the app put the newer disk back.
            std::fs::write(disk_of(id), &after_upgrade).unwrap();
            assert_upgraded(id, &disc);

            std::fs::write(disk_of(id), &before_upgrade).unwrap();
            assert_stock(id, &disc);
            install_disc(id, &disc).unwrap();
            assert_upgraded(id, &disc);
        });
    }

    #[test]
    fn unreadable_disk_is_never_shown_as_a_version_and_refuses_changes() {
        let root = crate::test_support::TempDir::new("ss-upgrade-unreadable");
        vm::test_with_library_root(root.path(), || {
            let id = "unreadable-mac";
            let disc = load_test_bundle(&root.path().join("disc"));
            make_enhanced_mac(id);
            install_disc(id, &disc).unwrap();
            let mut disk = std::fs::read(disk_of(id)).unwrap();
            let good = disk.clone();
            // Erase every sector that could hold a volume header, on any partition layout.
            for sector in disk.chunks_mut(512) {
                if sector.starts_with(b"H+") {
                    sector.fill(0);
                }
            }
            assert!(disk != good, "the synthetic disk has no HFS+ header to erase");
            std::fs::write(disk_of(id), &disk).unwrap();
            let before = package_state(id);

            let status = status_of(id, &disc);
            assert_eq!(status.current_os_version, UNKNOWN_OS_VERSION);
            assert!(!status.already_upgraded && !status.eligible);
            assert_eq!(installed_ids(&status), Vec::<&str>::new());
            assert!(status.ineligible_reason.unwrap().contains("could not read this Mac's disk"));
            for refusal in [install_disc(id, &disc), remove_sample_tool(id)] {
                assert!(refusal.unwrap_err().contains("could not read this Mac's disk"));
            }
            // SheepStation cannot judge the disk, so the Mac still gets its chance to start.
            start_check(id).unwrap();
            assert!(package_state(id) == before, "a refusal changed the Mac");

            std::fs::write(disk_of(id), &good).unwrap();
            assert_upgraded(id, &disc);
        });
    }

    pub(crate) fn change_file(id: &str, path: &str, replacement: Option<HfsPlusFileSpec<'_>>) {
        let now = sheeppkg_v2::inspect_offline_payload_file(&disk_of(id), path).unwrap();
        crate::hfsplus_pkg_fs::remove_file(
            &disk_of(id),
            &crate::hfsplus_pkg_fs::HfsPlusExpectedRemoval {
                install_path: path.to_string(),
                expected_data_sha256: sheeppkg_v2::sha256_hex(&now.data_fork),
                expected_resource_sha256: sheeppkg_v2::sha256_hex(&now.resource_fork),
                expected_file_type: now.file_type,
                expected_file_creator: now.creator,
                expected_fd_flags: now.fd_flags,
            },
        )
        .unwrap();
        if let Some(spec) = replacement {
            crate::hfsplus_pkg_fs::install_file(&disk_of(id), &spec).unwrap();
        }
    }

    pub(crate) fn add_user_file(id: &str, path: &str) {
        let spec = HfsPlusFileSpec {
            install_path: path,
            data_fork: b"the user's own file",
            resource_fork: b"",
            file_type: *b"TEXT",
            file_creator: *b"ttxt",
            fd_flags: 0,
        };
        crate::hfsplus_pkg_fs::install_file(&disk_of(id), &spec).unwrap();
    }

    #[test]
    fn receipt_without_its_files_is_not_proof() {
        let root = crate::test_support::TempDir::new("ss-upgrade-no-files");
        vm::test_with_library_root(root.path(), || {
            let id = "emptied-mac";
            let disc = load_test_bundle(&root.path().join("disc"));
            make_enhanced_mac(id);
            install_disc(id, &disc).unwrap();

            // Another program took the app's name. The OS files are still there.
            change_file(
                id,
                SAMPLE_TOOL_PATH,
                Some(HfsPlusFileSpec {
                    install_path: SAMPLE_TOOL_PATH,
                    data_fork: b"another program",
                    resource_fork: b"",
                    file_type: *b"APPL",
                    file_creator: *b"SmT1",
                    fd_flags: 0,
                }),
            );
            let status = status_of(id, &disc);
            assert_eq!(status.current_os_version, "9.3 Beta 1");
            assert_eq!(installed_ids(&status), [SHEEPSTATION_OS_PACKAGE_ID]);

            // One of the two OS files is enough. With neither, this is a 9.2.2 disk.
            change_file(id, README_PATH, None);
            assert_eq!(os_version_of(id), Ok(SheepStationOsVersion::V9_3_BETA_1));
            change_file(id, "/System Folder/StartupScreen", None);
            assert_eq!(os_version_of(id), Ok(SheepStationOsVersion::V9_2_2));
        });
    }

    #[test]
    fn interrupted_receipt_changes_finish_on_the_next_check() {
        let root = crate::test_support::TempDir::new("ss-upgrade-reconcile-faults");
        vm::test_with_library_root(root.path(), || {
            let id = "reconcile-mac";
            let disc = load_test_bundle(&root.path().join("disc"));
            make_enhanced_mac(id);
            let before_upgrade = std::fs::read(disk_of(id)).unwrap();
            install_disc(id, &disc).unwrap();
            let after_upgrade = std::fs::read(disk_of(id)).unwrap();
            for prefix in ["retired-receipt", "rebind-receipt"] {
                for step in ["write", "sync", "rename", "dir-sync"] {
                    let stage: &'static str = format!("{prefix}-{step}").leak();
                    // Retiring happens on the way back, rebinding on the way forward.
                    for (disk, stock) in [(&before_upgrade, true), (&after_upgrade, false)] {
                        std::fs::write(disk_of(id), disk).unwrap();
                        package_install::set_install_fault(Some(stage));
                        start_check(id).unwrap();
                        package_install::set_install_fault(None);
                        start_check(id).unwrap();
                        let recorded = list_installed_versions(&vm::vm_dir_for(id)).unwrap();
                        assert_eq!(recorded.is_empty(), stock, "{stage}");
                        if stock { assert_stock(id, &disc) } else { assert_upgraded(id, &disc) }
                    }
                }
            }
        });
    }

    /// Where an install can stop with its journal unfinished: before the disk swap is decided,
    /// just before the swap, and just after it. `true` when the disk is then the new one.
    const UNFINISHED_INSTALLS: [(&str, bool); 3] = [
        ("journal-prepared-dir-sync", false),
        ("commit-rename", false),
        ("commit-dir-sync", true),
    ];

    pub(crate) fn stop_install_at(id: &str, disc: &LoadedUpgradeDiscBundle, stage: &'static str) {
        package_install::set_install_fault(Some(stage));
        let stopped = install_disc(id, disc);
        package_install::set_install_fault(None);
        assert!(stopped.unwrap_err().contains(stage));
    }

    fn unfinished_journal(id: &str) -> serde_json::Value {
        let path = package_install::journal_path(&vm::vm_dir_for(id));
        let journal: serde_json::Value =
            serde_json::from_slice(&std::fs::read(path).unwrap()).unwrap();
        assert!(["prepared", "committing"].contains(&journal["phase"].as_str().unwrap()));
        journal
    }

    fn write_journal(id: &str, journal: &serde_json::Value) {
        let path = package_install::journal_path(&vm::vm_dir_for(id));
        std::fs::write(path, serde_json::to_vec(journal).unwrap()).unwrap();
    }

    #[test]
    fn disk_backup_restore_after_a_stopped_install_starts() {
        for (stage, _) in UNFINISHED_INSTALLS {
            let root = crate::test_support::TempDir::new("ss-upgrade-stopped-restore");
            vm::test_with_library_root(root.path(), || {
                let id = "stopped-mac";
                let disc = load_test_bundle(&root.path().join("disc"));
                make_enhanced_mac(id);
                let backup = back_up(id);
                stop_install_at(id, &disc, stage);

                restore(id, &backup);
                start_check(id).unwrap_or_else(|e| panic!("{stage}: {e}"));
                assert_stock(id, &disc);
                install_disc(id, &disc).unwrap();
                assert_upgraded(id, &disc);
            });
        }
    }

    /// Builds before this fix restored the backup and kept the old disk's unfinished journal. A
    /// power cut between the restore and the clean-up leaves the same state, also when the backup
    /// was restored before and its disk has the next free name.
    #[test]
    fn mac_already_stuck_by_a_disk_backup_restore_starts_if_the_disk_is_intact() {
        let restored_before = UNFINISHED_INSTALLS.map(|(stage, _)| (stage, true));
        let first_time = UNFINISHED_INSTALLS.map(|(stage, _)| (stage, false));
        for (stage, again) in first_time.into_iter().chain(restored_before) {
            let root = crate::test_support::TempDir::new("ss-upgrade-stuck-restore");
            vm::test_with_library_root(root.path(), || {
                let id = "stuck-mac";
                let disc = load_test_bundle(&root.path().join("disc"));
                make_enhanced_mac(id);
                let older = back_up(id);
                if again {
                    restore(id, &older);
                }
                // Make the restored disk differ from both of the journal's states.
                add_user_file(id, "/Applications (Mac OS 9)/My Notes");
                stop_install_at(id, &disc, stage);
                let journal = unfinished_journal(id);
                restore(id, &older);
                let name = if again { ".2" } else { "" };
                assert!(disk_of(id).ends_with(format!("restored-{older}{name}.dsk")));
                write_journal(id, &journal);

                // One changed byte is enough: nothing proves that disk is complete.
                let good = std::fs::read(disk_of(id)).unwrap();
                let mut changed = good.clone();
                *changed.last_mut().unwrap() ^= 1;
                std::fs::write(disk_of(id), &changed).unwrap();
                let before = package_state(id);
                let refusal = start_check(id).unwrap_err();
                assert!(refusal.contains("Restore a disk backup"), "{stage}: {refusal}");
                assert!(package_state(id) == before, "{stage}: a refusal changed the Mac");

                std::fs::write(disk_of(id), &good).unwrap();
                start_check(id).unwrap_or_else(|e| panic!("{stage}: {e}"));
                assert!(std::fs::read(disk_of(id)).unwrap() == good, "{stage}: disk written");
                assert_stock(id, &disc);
                vm::duplicate_profile(id, "Copy").unwrap();
                install_disc(id, &disc).unwrap();
                assert_upgraded(id, &disc);
            });
        }
    }

    /// Builds before this fix checked the journal against a snapshot's disk, saved it as
    /// `unresolved`, and then put the Mac's own disk back.
    #[test]
    fn mac_already_stuck_by_a_snapshot_restore_starts_if_the_disk_is_intact() {
        for (stage, upgraded) in UNFINISHED_INSTALLS {
            let root = crate::test_support::TempDir::new("ss-upgrade-stuck-snapshot");
            vm::test_with_library_root(root.path(), || {
                let id = "stuck-mac";
                let disc = load_test_bundle(&root.path().join("disc"));
                make_enhanced_mac(id);
                stop_install_at(id, &disc, stage);
                let mut journal = unfinished_journal(id);
                journal["phase"] = package_install::PHASE_UNRESOLVED.into();
                journal["detail"] =
                    "Disk digest matches neither before nor after commit image.".into();
                write_journal(id, &journal);

                let good = std::fs::read(disk_of(id)).unwrap();
                let mut changed = good.clone();
                *changed.last_mut().unwrap() ^= 1;
                std::fs::write(disk_of(id), &changed).unwrap();
                let refusal = start_check(id).unwrap_err();
                assert!(refusal.contains("Restore a disk backup"), "{stage}: {refusal}");
                assert!(std::fs::read(disk_of(id)).unwrap() == changed, "{stage}: disk written");
                assert_eq!(unfinished_journal_phase(id), "unresolved");

                std::fs::write(disk_of(id), &good).unwrap();
                start_check(id).unwrap_or_else(|e| panic!("{stage}: {e}"));
                assert!(std::fs::read(disk_of(id)).unwrap() == good, "{stage}: disk written");
                if upgraded { assert_upgraded(id, &disc) } else { assert_stock(id, &disc) }
                vm::duplicate_profile(id, "Copy").unwrap();
            });
        }
    }

    fn unfinished_journal_phase(id: &str) -> String {
        package_install::load_journal(&vm::vm_dir_for(id)).unwrap().unwrap().phase
    }

    /// When nothing proves the disk is complete, restoring a backup is the way out.
    #[test]
    fn disk_backup_restore_frees_a_mac_whose_disk_is_unknown() {
        let root = crate::test_support::TempDir::new("ss-upgrade-restore-unknown");
        vm::test_with_library_root(root.path(), || {
            let id = "unknown-mac";
            let disc = load_test_bundle(&root.path().join("disc"));
            make_enhanced_mac(id);
            let backup = back_up(id);
            stop_install_at(id, &disc, "commit-rename");
            let mut disk = std::fs::read(disk_of(id)).unwrap();
            *disk.last_mut().unwrap() ^= 1;
            std::fs::write(disk_of(id), &disk).unwrap();
            start_check(id).unwrap_err();
            assert_eq!(staged_disks(id), 1);

            restore(id, &backup);
            assert_eq!(staged_disks(id), 0, "a full copy of the disk stayed behind");
            start_check(id).unwrap();
            assert_stock(id, &disc);
            install_disc(id, &disc).unwrap();
            assert_upgraded(id, &disc);
        });
    }

    /// The refusal gives this advice to people who have no backup.
    #[test]
    fn mac_whose_disk_is_unknown_starts_after_a_backup_made_now_is_restored() {
        let root = crate::test_support::TempDir::new("ss-upgrade-own-backup");
        vm::test_with_library_root(root.path(), || {
            let id = "own-backup-mac";
            make_enhanced_mac(id);
            stop_install_at(id, &load_test_bundle(&root.path().join("disc")), "commit-rename");
            add_user_file(id, "/Applications (Mac OS 9)/Written Later");
            let refusal = start_check(id).unwrap_err();
            assert!(refusal.contains("make a backup now and restore that one"), "{refusal}");
            let before = std::fs::read(disk_of(id)).unwrap();
            assert!(vm::list_disk_backups(id).unwrap().is_empty());

            let backup = back_up(id);
            restore(id, &backup);
            start_check(id).unwrap();
            assert!(std::fs::read(disk_of(id)).unwrap() == before, "the disk was changed");
            assert_eq!(staged_disks(id), 0);
        });
    }

    /// The app quit after the new disk was in place and before its receipts were written, and then
    /// the disk changed. Only the journal says what is on it, and a restore drops the journal.
    #[test]
    fn disk_replaced_by_a_restore_is_recognised_when_it_comes_back() {
        let root = crate::test_support::TempDir::new("ss-upgrade-replaced-disk");
        vm::test_with_library_root(root.path(), || {
            let id = "replaced-disk-mac";
            let disc = load_test_bundle(&root.path().join("disc"));
            make_enhanced_mac(id);
            let backup = back_up(id);
            stop_install_at(id, &disc, "commit-dir-sync");
            add_user_file(id, "/Applications (Mac OS 9)/Written Later");
            start_check(id).unwrap_err();
            restore(id, &backup);
            assert_stock(id, &disc);

            let replaced = vm::list_disk_backups(id).unwrap().remove(0);
            assert_eq!(replaced.reason, "pre-restore");
            restore(id, &replaced.id);
            assert_upgraded(id, &disc);
            start_check(id).unwrap();
        });
    }

    /// Recovery knows the disk only by its digest, so nothing may change the disk before an
    /// unfinished install is settled.
    #[test]
    fn disk_can_be_resized_after_a_stopped_install() {
        for (stage, _) in UNFINISHED_INSTALLS {
            let root = crate::test_support::TempDir::new("ss-upgrade-resize");
            vm::test_with_library_root(root.path(), || {
                let id = "resized-mac";
                let disc = load_test_bundle(&root.path().join("disc"));
                make_enhanced_mac(id);
                stop_install_at(id, &disc, stage);
                let old_size = std::fs::metadata(disk_of(id)).unwrap().len();
                vm::resize_declared_disk(id, &disk_of(id), 0.05).unwrap();
                assert!(std::fs::metadata(disk_of(id)).unwrap().len() > old_size);

                start_check(id).unwrap_or_else(|e| panic!("{stage}: {e}"));
                assert_eq!(staged_disks(id), 0, "{stage}");
                vm::duplicate_profile(id, "Copy").unwrap();
                if stage == "journal-prepared-dir-sync" {
                    assert_stock(id, &disc);
                    install_disc(id, &disc).unwrap();
                }
                assert_upgraded(id, &disc);
            });
        }
    }

    /// A disk that is neither the old nor the new one is not changed further.
    #[test]
    fn disk_in_an_unknown_state_is_not_resized() {
        let root = crate::test_support::TempDir::new("ss-upgrade-resize-unknown");
        vm::test_with_library_root(root.path(), || {
            let id = "unknown-size-mac";
            make_enhanced_mac(id);
            stop_install_at(id, &load_test_bundle(&root.path().join("disc")), "commit-rename");
            add_user_file(id, "/Applications (Mac OS 9)/Written Later");
            let before = std::fs::read(disk_of(id)).unwrap();
            let refusal = vm::resize_declared_disk(id, &disk_of(id), 0.05).unwrap_err();
            assert!(refusal.contains("Restore a disk backup"), "{refusal}");
            assert!(std::fs::read(disk_of(id)).unwrap() == before);
        });
    }

    /// Both ways SheepStation turns off Software Update's schedule write to the system disk: the
    /// question it asks for an existing Mac, and the step after a new Mac's first shutdown.
    #[test]
    fn software_update_schedule_can_be_turned_off_after_a_stopped_install() {
        use crate::guest_su_editor::test_support::write_synthetic_su_image;
        use crate::software_update as su;
        let on: Vec<u8> = [0, 0, 0xc0, 0, 0, 0x40, 7, 0xea, 0, 11, 0, 6, 0, 18, 0, 41, 0, 24, 0, 6].into();
        for (phase, offered) in
            [("prepared", true), ("committing", true), ("prepared", false), ("committing", false)]
        {
            let root = crate::test_support::TempDir::new("ss-upgrade-schedule");
            vm::test_with_library_root(root.path(), || {
                let id = "schedule-mac";
                make_enhanced_mac(id);
                let vm_dir = vm::vm_dir_for(id);
                // The new disk is the old one and one more block, so its size tells them apart.
                let staged = vm_dir.join(".system.dsk.pkg-stage.1-1");
                write_synthetic_su_image(&disk_of(id), &on);
                let old = std::fs::read(disk_of(id)).unwrap();
                let new = [old.as_slice(), &[0; 512]].concat();
                std::fs::write(&staged, &new).unwrap();
                write_journal(id, &serde_json::json!({
                    "schema": 1, "operationId": "1-1", "vmId": id, "diskName": "system.dsk",
                    "operation": "install", "phase": phase, "packageId": "org.sheepstation.disc",
                    "version": "9.3.0-beta.1", "keyId": "k", "imageSha256": "0".repeat(64),
                    "beforeDiskSha256": sheeppkg_v2::sha256_hex(&old),
                    "afterDiskSha256": sheeppkg_v2::sha256_hex(&new),
                    "stagedDiskName": ".system.dsk.pkg-stage.1-1", "payloads": [],
                    "updatedAt": "2026-12-31T00:00:00Z"
                }));

                let done = if offered {
                    su::apply_offer(id, false).unwrap()
                } else {
                    vm::update_metadata(id, |v| v.installer_media = Some("/Mac OS 9.2.2.iso".into()))
                        .unwrap();
                    let due = su::ScheduleReceipt {
                        schema: su::SCHEMA,
                        state: su::STATE_PENDING.into(),
                        origin: su::ORIGIN_JOURNEY.into(),
                        ..Default::default()
                    };
                    su::save_receipt(&vm_dir, &due).unwrap();
                    su::after_stop(id).unwrap().expect("the step was due")
                };
                assert_eq!(done.state, su::STATE_DISABLED, "{phase} {offered}");
                let kept = if phase == "committing" { &new } else { &old };
                assert_eq!(std::fs::metadata(disk_of(id)).unwrap().len(), kept.len() as u64);
                let lease = vm::lock_storage(id).unwrap();
                su::recover_before_start(id, &lease).unwrap();
                drop(lease);
                start_check(id).unwrap_or_else(|e| panic!("{phase} {offered}: {e}"));
                vm::duplicate_profile(id, "Copy").unwrap();
            });
        }
    }

    /// The minimum a disc asks for is a release, and a beta of that release is enough.
    #[test]
    fn beta_of_the_minimum_release_can_take_the_disc() {
        let root = crate::test_support::TempDir::new("ss-upgrade-minimum");
        vm::test_with_library_root(root.path(), || {
            let mut next = load_test_bundle_for("9.4.0", &root.path().join("next"));
            next.catalog.min_os_version = "9.3".into();
            republish(&mut next, "9.4.0");
            let id = "minimum-mac";
            make_enhanced_mac(id);
            let refusal = install_disc(id, &next).unwrap_err();
            assert!(refusal.contains("Install 9.3 first"), "{refusal}");
            assert_eq!(status_of(id, &next).ineligible_reason, Some(refusal));
            install_disc(id, &load_test_bundle(&root.path().join("beta"))).unwrap();
            assert!(status_of(id, &next).eligible);
            install_disc(id, &next).unwrap();
            assert_eq!(os_version_of(id).unwrap().to_string(), "9.4");
        });
    }

    /// The disk of a running Mac cannot be read, so only receipts of this Mac's current disk are
    /// shown.
    #[test]
    fn running_mac_shows_only_receipts_of_its_own_disk() {
        let root = crate::test_support::TempDir::new("ss-upgrade-running");
        vm::test_with_library_root(root.path(), || {
            let id = "running-mac";
            let disc = load_test_bundle(&root.path().join("disc"));
            make_enhanced_mac(id);
            install_disc(id, &disc).unwrap();
            let (profile, vm_dir) = (vm::get_profile(id).unwrap(), vm::vm_dir_for(id));
            let shown = || {
                let running = Some("Shut down this Mac first.");
                let status =
                    evaluate_upgrade_disc_status(&profile, &vm_dir, Ok(&disc), false, running, false);
                (status.current_os_version.clone(), installed_ids(&status).len())
            };
            assert_eq!(shown(), ("9.3 Beta 1".to_string(), 2));
            let (_, _, receipts) = package_state(id);
            for (field, other) in [("diskName", "restored-1.dsk"), ("vmId", "another-mac")] {
                for (path, bytes) in &receipts {
                    let mut receipt: serde_json::Value = serde_json::from_slice(bytes).unwrap();
                    receipt[field] = other.into();
                    std::fs::write(path, serde_json::to_vec(&receipt).unwrap()).unwrap();
                }
                assert_eq!(shown(), ("9.2.2".to_string(), 0), "{field}");
            }
        });
    }

    /// Staged disks beside the Mac's own. Each is as large as the disk.
    pub(crate) fn staged_disks(id: &str) -> usize {
        std::fs::read_dir(vm::vm_dir_for(id))
            .unwrap()
            .filter(|e| e.as_ref().unwrap().file_name().to_string_lossy().contains("pkg-stage"))
            .count()
    }

    #[test]
    fn copy_after_interrupted_install_has_one_complete_state() {
        let duplicate = |source: &str| vm::duplicate_profile(source, "Copy").unwrap().id;
        let spare = |source: &str| vm::create_spare_mac_profile(source, None).unwrap().id;
        // Interrupted just before, and just after, the staged disk replaces the real one.
        for (stage, make_copy) in [
            ("commit-rename", &duplicate as &dyn Fn(&str) -> String),
            ("commit-dir-sync", &duplicate),
            ("commit-rename", &spare),
            ("commit-dir-sync", &spare),
        ] {
            let root = crate::test_support::TempDir::new("ss-upgrade-interrupted-copy");
            vm::test_with_library_root(root.path(), || {
                let source = "interrupted-source";
                make_enhanced_mac(source);
                let bundle = load_test_bundle(&root.path().join("disc"));
                package_install::set_install_fault(Some(stage));
                let interrupted = install_disc(source, &bundle);
                package_install::set_install_fault(None);
                assert!(interrupted.unwrap_err().contains(stage));

                let copy = make_copy(source);
                let journal = package_install::journal_path(&vm::vm_dir_for(&copy));
                assert!(!journal.exists(), "the copy has the source Mac's journal");
                for id in [source, copy.as_str()] {
                    start_check(id).unwrap_or_else(|e| panic!("{stage} {id}: {e}"));
                    assert_eq!(os_version_of(id), Ok(SheepStationOsVersion::V9_3_BETA_1), "{stage} {id}");
                    assert!(has_sample_tool(id), "{stage} {id}");
                    assert_eq!(staged_disks(id), 0, "{stage} {id} kept a staged disk");
                }
            });
        }
    }

    /// Another program can hold the disk without this Mac's storage lease, for example macOS with
    /// the image attached. Swapping the disk under it would leave it writing to a deleted file.
    #[test]
    fn a_disk_that_another_program_holds_is_never_swapped() {
        use std::os::fd::AsRawFd;
        let root = crate::test_support::TempDir::new("ss-upgrade-held-disk");
        vm::test_with_library_root(root.path(), || {
            let bundle = load_test_bundle(&root.path().join("disc"));
            let refused_while_held = |id: &str, change: &dyn Fn() -> Result<(), String>| {
                let before = package_install::sha256_file_stream(&disk_of(id)).unwrap();
                let other = std::fs::File::open(disk_of(id)).unwrap();
                let locked = unsafe { libc::flock(other.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) };
                assert_eq!(locked, 0);
                let error = change().unwrap_err();
                assert!(error.contains("in use by another program"), "{error}");
                assert_eq!(package_install::sha256_file_stream(&disk_of(id)).unwrap(), before);
                drop(other);
                change().unwrap();
            };

            make_enhanced_mac("held");
            refused_while_held("held", &|| install_disc("held", &bundle));
            assert!(has_sample_tool("held"));
            refused_while_held("held", &|| remove_sample_tool("held"));
            assert!(!has_sample_tool("held"));

            // An upgrade that stopped just before the swap is finished by the next start.
            make_enhanced_mac("held-later");
            package_install::set_install_fault(Some("commit-rename"));
            let interrupted = install_disc("held-later", &bundle);
            package_install::set_install_fault(None);
            assert!(interrupted.unwrap_err().contains("commit-rename"));
            refused_while_held("held-later", &|| start_check("held-later"));
            assert_eq!(os_version_of("held-later"), Ok(SheepStationOsVersion::V9_3_BETA_1));
            assert_eq!(staged_disks("held-later"), 0);
        });
    }

    /// Copies made by builds without this fix still hold the source Mac's settled journal.
    #[test]
    fn settled_journal_from_another_mac_or_disk_is_ignored_and_left_alone() {
        let root = crate::test_support::TempDir::new("ss-upgrade-settled-journal");
        vm::test_with_library_root(root.path(), || {
            let id = "settled-journal";
            make_enhanced_mac(id);
            install_disc(id, &load_test_bundle(&root.path().join("disc"))).unwrap();
            let path = package_install::journal_path(&vm::vm_dir_for(id));
            let own: serde_json::Value =
                serde_json::from_slice(&std::fs::read(&path).unwrap()).unwrap();
            for (field, other) in [("vmId", "another-mac"), ("diskName", "another.dsk")] {
                for phase in [package_install::PHASE_COMMITTED, package_install::PHASE_ABORTED] {
                    let mut journal = own.clone();
                    journal[field] = other.into();
                    journal["phase"] = phase.into();
                    std::fs::write(&path, serde_json::to_vec(&journal).unwrap()).unwrap();
                    let before = package_state(id);
                    start_check(id).unwrap_or_else(|e| panic!("{field} {phase}: {e}"));
                    assert!(package_state(id) == before, "{field} {phase} changed the Mac");
                }
            }
        });
    }

    /// Control: an unfinished journal that names another Mac refuses, even when the disk is one
    /// the journal describes. One that names another disk refuses when nothing proves that this
    /// Mac's disk is complete. Neither changes anything.
    #[test]
    fn unfinished_journal_from_another_mac_or_unknown_disk_still_refuses_to_start() {
        let root = crate::test_support::TempDir::new("ss-upgrade-foreign-journal");
        vm::test_with_library_root(root.path(), || {
            let id = "foreign-journal";
            make_enhanced_mac(id);
            install_disc(id, &load_test_bundle(&root.path().join("disc"))).unwrap();
            let path = package_install::journal_path(&vm::vm_dir_for(id));
            let own: serde_json::Value =
                serde_json::from_slice(&std::fs::read(&path).unwrap()).unwrap();
            let unknown = "0".repeat(64);
            for (changes, expected) in [
                (vec![("vmId", "another-mac")], "ownership mismatch"),
                (
                    vec![
                        ("diskName", "another.dsk"),
                        ("beforeDiskSha256", unknown.as_str()),
                        ("afterDiskSha256", unknown.as_str()),
                    ],
                    "Restore a disk backup",
                ),
            ] {
                for phase in [
                    package_install::PHASE_PREPARED,
                    package_install::PHASE_COMMITTING,
                    package_install::PHASE_UNRESOLVED,
                ] {
                    let mut journal = own.clone();
                    for (field, value) in &changes {
                        journal[*field] = (*value).into();
                    }
                    journal["phase"] = phase.into();
                    write_journal(id, &journal);
                    let before = package_state(id);
                    let refusal = start_check(id).unwrap_err();
                    assert!(refusal.contains(expected), "{changes:?} {phase}: {refusal}");
                    assert!(package_state(id) == before, "{changes:?} {phase} changed the Mac");
                }
            }
        });
    }
}
