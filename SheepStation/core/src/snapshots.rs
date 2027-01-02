//! Immutable Mac snapshot bundle management, APFS copy-on-write disk cloning,
//! and restore overlay preparation.
//!
//! Snapshot bundles live under `<mac_bundle>/snapshots/<snapshot_id>/` and are
//! published atomically by the emulator (`vm_snapshot.cpp`). SheepStation treats
//! every published bundle as strictly immutable:
//! - Friendly names are stored in a sidecar `<mac_bundle>/snapshots/.labels.json`
//!   so `manifest.json` and canonical digests inside the bundle are never mutated.
//! - Restoring a snapshot clones writable bundle disks from their manifest paths into
//!   a per-instance file via `clonefile(2)` on macOS (falling back to byte copy
//!   only on `EXDEV`/`ENOTSUP`) without ever overwriting an existing destination
//!   or opening the golden template for writing.

use serde::{Deserialize, Serialize};
use std::collections::HashMap;
use std::fs::{self, OpenOptions};
use std::io;
use std::path::{Component, Path, PathBuf};
use std::sync::atomic::{AtomicU64, Ordering};
use std::time::{SystemTime, UNIX_EPOCH};

pub const SNAPSHOT_FORMAT_VERSION: u32 = 1;
pub const SHEEPSTATION_DISPLAY_CAPABILITY_VERSION: u32 = 1;
pub const SNAPSHOTS_DIR_NAME: &str = "snapshots";
pub const RESTORE_OVERLAYS_DIR_NAME: &str = "snapshot-overlays";
pub const SNAPSHOT_OPTICAL_DIR_NAME: &str = "snapshot-optical";
pub const MANIFEST_FILENAME: &str = "manifest.json";
const LABELS_FILENAME: &str = ".labels.json";

static SNAPSHOT_ID_NONCE: AtomicU64 = AtomicU64::new(1);

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum CloneMethod {
    ApfsClonefile,
    ByteCopy,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct RegionDescriptor {
    pub filename: String,
    pub size_bytes: u64,
    pub payload_bytes: u64,
    pub sha256: String,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct VramDescriptor {
    pub filename: String,
    pub size_bytes: u64,
    pub sha256: String,
    pub width: u32,
    pub height: u32,
    pub depth: u32,
    pub bytes_per_row: u32,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct RamLayout {
    pub ram: RegionDescriptor,
    pub emu_lowmem: RegionDescriptor,
    pub vram: VramDescriptor,
    pub nvram: RegionDescriptor,
    pub state: RegionDescriptor,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct SnapshotDisk {
    pub role: String,
    pub path: String,
    pub size_bytes: u64,
    pub sha256: String,
    pub read_only: bool,
    pub mounted: bool,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct ClockPolicy {
    pub mode: String,
    pub ticks_16a: u32,
    pub mac_time_20c: u32,
    pub tb_raw: u64,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct NetworkConfig {
    pub mac_address: String,
    pub mode: String,
}

fn deserialize_optional_non_null_string<'de, D>(
    deserializer: D,
) -> Result<Option<String>, D::Error>
where
    D: serde::Deserializer<'de>,
{
    String::deserialize(deserializer).map(Some)
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct SnapshotManifest {
    pub format_version: u32,
    pub snapshot_uuid: String,
    pub created_unix_ms: u64,
    pub build_id: String,
    pub profile: String,
    pub rom_digest_sha256: String,
    pub rom_version: String,
    pub machine_form_factor: String,
    #[serde(
        default,
        deserialize_with = "deserialize_optional_non_null_string",
        skip_serializing_if = "Option::is_none"
    )]
    pub machine_capability: Option<String>,
    #[serde(default)]
    pub pvr: u32,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub graphics_adapter: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub graphics_capability_version: Option<u32>,
    pub ram_size_bytes: u64,
    pub ram_page_size: u64,
    pub ram_offset: u64,
    pub ram_layout: RamLayout,
    pub disks: Vec<SnapshotDisk>,
    pub clock_policy: ClockPolicy,
    pub network: NetworkConfig,
    pub snapshot_digest: String,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct SnapshotSummary {
    pub id: String,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub name: Option<String>,
    pub path: String,
    pub snapshot_uuid: String,
    pub snapshot_digest: String,
    pub created_unix_ms: u64,
    pub ram_size_bytes: u64,
    pub rom_version: String,
    pub profile: String,
    pub machine_form_factor: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub machine_capability: Option<String>,
    pub clock_policy_mode: String,
    pub mac_address: String,
    pub disk_count: usize,
    pub writable_disk_count: usize,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub graphics_adapter: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub graphics_capability_version: Option<u32>,
}

pub const SUSPENDED_SNAPSHOT_NAME: &str = "Suspended";

pub fn snapshots_root(mac_dir: &Path) -> PathBuf {
    mac_dir.join(SNAPSHOTS_DIR_NAME)
}

pub fn restore_overlays_dir(mac_dir: &Path) -> PathBuf {
    mac_dir.join(RESTORE_OVERLAYS_DIR_NAME)
}

pub fn snapshot_optical_dir(mac_dir: &Path) -> PathBuf {
    mac_dir.join(SNAPSHOT_OPTICAL_DIR_NAME)
}

pub fn snapshot_optical_path(mac_dir: &Path, sha256: &str) -> Result<PathBuf, String> {
    if !is_valid_sha256_hex(sha256) {
        return Err(format!("Invalid optical SHA-256 digest '{}'.", sha256));
    }
    Ok(snapshot_optical_dir(mac_dir).join(format!("{}.img", sha256.to_ascii_lowercase())))
}

pub fn is_snapshot_optical_in(path: &Path, optical_dir: &Path) -> bool {
    let Some(parent) = path.parent() else {
        return false;
    };
    if parent == optical_dir {
        return true;
    }
    matches!(
        (fs::canonicalize(parent), fs::canonicalize(optical_dir)),
        (Ok(a), Ok(b)) if a == b
    )
}

fn sha256_regular_file(path: &Path) -> Result<(u64, String), String> {
    use sha2::{Digest, Sha256};
    let meta = fs::symlink_metadata(path)
        .map_err(|e| format!("Cannot inspect '{}': {}", path.display(), e))?;
    if meta.file_type().is_symlink() || !meta.is_file() {
        return Err(format!(
            "Refusing symlink or non-regular file '{}'.",
            path.display()
        ));
    }
    let mut opts = OpenOptions::new();
    opts.read(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        opts.custom_flags(libc::O_NOFOLLOW);
    }
    let mut file = opts
        .open(path)
        .map_err(|e| format!("Cannot open '{}': {}", path.display(), e))?;
    let mut hasher = Sha256::new();
    let len = io::copy(&mut file, &mut hasher)
        .map_err(|e| format!("Cannot hash '{}': {}", path.display(), e))?;
    Ok((len, format!("{:x}", hasher.finalize())))
}

#[cfg(unix)]
fn set_readonly_file_mode(path: &Path) -> Result<(), String> {
    use std::os::unix::fs::PermissionsExt;
    fs::set_permissions(path, fs::Permissions::from_mode(0o444)).map_err(|e| {
        format!(
            "Could not mark retained optical image '{}' read-only: {}",
            path.display(),
            e
        )
    })
}

#[cfg(not(unix))]
fn set_readonly_file_mode(_path: &Path) -> Result<(), String> {
    Ok(())
}

/// Ensures `snapshots_root` exists and accepts new files before asking a running
/// Mac to quiesce for snapshot capture.
pub fn ensure_snapshots_dir_writable(snapshots_root: &Path) -> Result<(), String> {
    fs::create_dir_all(snapshots_root)
        .map_err(|e| format!("Could not create snapshots folder: {}", e))?;
    let nonce = SNAPSHOT_ID_NONCE.fetch_add(1, Ordering::Relaxed);
    let probe = snapshots_root.join(format!(".write-probe-{}-{}.tmp", std::process::id(), nonce));
    OpenOptions::new()
        .write(true)
        .create_new(true)
        .open(&probe)
        .map_err(|e| {
            format!(
                "Snapshots folder '{}' is not writable: {}",
                snapshots_root.display(),
                e
            )
        })?;
    let _ = fs::remove_file(&probe);
    Ok(())
}

fn retain_snapshot_optical_inner(
    mac_dir: &Path,
    src: &Path,
    expected_len: u64,
    expected_sha: &str,
) -> Result<PathBuf, String> {
    if !is_valid_sha256_hex(expected_sha) {
        return Err(format!(
            "Invalid optical SHA-256 digest '{}'.",
            expected_sha
        ));
    }
    let expected_sha = expected_sha.to_ascii_lowercase();
    let optical_dir = snapshot_optical_dir(mac_dir);
    match fs::symlink_metadata(&optical_dir) {
        Ok(meta) => {
            if meta.file_type().is_symlink() || !meta.is_dir() {
                return Err(format!(
                    "Snapshot optical cache '{}' is not a real directory.",
                    optical_dir.display()
                ));
            }
        }
        Err(e) if e.kind() == io::ErrorKind::NotFound => {
            fs::create_dir_all(&optical_dir).map_err(|err| {
                format!(
                    "Could not create snapshot optical cache '{}': {}",
                    optical_dir.display(),
                    err
                )
            })?;
        }
        Err(e) => {
            return Err(format!(
                "Could not inspect snapshot optical cache '{}': {}",
                optical_dir.display(),
                e
            ));
        }
    }

    let dst = snapshot_optical_path(mac_dir, &expected_sha)?;
    if let Ok(meta) = fs::symlink_metadata(&dst) {
        if meta.file_type().is_symlink() || !meta.is_file() {
            return Err(format!(
                "Refusing symlink or non-regular retained optical image '{}'.",
                dst.display()
            ));
        }
        if meta.len() == expected_len {
            if let Ok((len, sha)) = sha256_regular_file(&dst) {
                if len == expected_len && sha == expected_sha {
                    set_readonly_file_mode(&dst)?;
                    return Ok(dst);
                }
            }
        }
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            let _ = fs::set_permissions(&dst, fs::Permissions::from_mode(0o644));
        }
        fs::remove_file(&dst).map_err(|e| {
            format!(
                "Could not replace stale retained optical image '{}': {}",
                dst.display(),
                e
            )
        })?;
    }

    let nonce = SNAPSHOT_ID_NONCE.fetch_add(1, Ordering::Relaxed);
    let tmp = optical_dir.join(format!(
        ".tmp-{}-{}-{}.img",
        &expected_sha[..16],
        std::process::id(),
        nonce
    ));
    clone_file_cow(src, &tmp)?;
    let (actual_len, actual_sha) = match sha256_regular_file(&tmp) {
        Ok(res) => res,
        Err(err) => {
            let _ = fs::remove_file(&tmp);
            return Err(err);
        }
    };
    if actual_len != expected_len || actual_sha != expected_sha {
        let _ = fs::remove_file(&tmp);
        return Err(format!(
            "Optical image '{}' changed while retaining snapshot copy (expected {}, got {}).",
            src.display(),
            expected_sha,
            actual_sha
        ));
    }
    if let Err(err) = set_readonly_file_mode(&tmp) {
        let _ = fs::remove_file(&tmp);
        return Err(err);
    }
    if let Err(err) = fs::rename(&tmp, &dst) {
        let _ = fs::remove_file(&tmp);
        return Err(format!(
            "Could not finalize retained optical image '{}': {}",
            dst.display(),
            err
        ));
    }
    Ok(dst)
}

/// Pre-retains a read-only optical image `src` under `<mac_dir>/snapshot-optical/<sha256>.img`
/// (`0444`, CoW-cloned via `clone_file_cow`) before asking the emulator to quiesce and save.
pub fn retain_snapshot_optical_path(mac_dir: &Path, src: &Path) -> Result<PathBuf, String> {
    let (expected_len, expected_sha) = sha256_regular_file(src)?;
    retain_snapshot_optical_inner(mac_dir, src, expected_len, &expected_sha)
}

/// Retains any read-only `atapi0` optical image referenced by `manifest` under
/// `<mac_dir>/snapshot-optical/<sha256>.img` (`0444`, CoW-cloned via `clone_file_cow`).
/// Returns `Ok(None)` when the snapshot has no `atapi0` disk.
pub fn retain_snapshot_optical(
    mac_dir: &Path,
    manifest: &SnapshotManifest,
) -> Result<Option<PathBuf>, String> {
    let Some(disk) = manifest
        .disks
        .iter()
        .find(|d| d.role == "atapi0" && d.read_only)
    else {
        return Ok(None);
    };
    if !is_valid_sha256_hex(&disk.sha256) {
        return Err(format!(
            "Snapshot manifest has an invalid SHA-256 digest for 'atapi0': '{}'.",
            disk.sha256
        ));
    }
    let retained = retain_snapshot_optical_inner(
        mac_dir,
        Path::new(&disk.path),
        disk.size_bytes,
        &disk.sha256,
    )?;
    Ok(Some(retained))
}

/// Resolves the exact `atapi0` optical image required to restore `manifest`.
///
/// Prefers `<mac_dir>/snapshot-optical/<sha256>.img` and falls back to `sd.path` or
/// `fallback_path` only when size and SHA-256 match `sd.sha256`.
pub fn resolve_snapshot_atapi0_image(
    mac_dir: &Path,
    manifest: &SnapshotManifest,
    fallback_path: Option<&Path>,
) -> Result<Option<PathBuf>, String> {
    let Some(disk) = manifest.disks.iter().find(|d| d.role == "atapi0") else {
        return Ok(None);
    };
    if !is_valid_sha256_hex(&disk.sha256) {
        return Err(format!(
            "Snapshot manifest has an invalid SHA-256 digest for 'atapi0': '{}'.",
            disk.sha256
        ));
    }
    let expected_sha = disk.sha256.to_ascii_lowercase();
    let matches_disk = |path: &Path| -> bool {
        sha256_regular_file(path)
            .is_ok_and(|(len, sha)| len == disk.size_bytes && sha == expected_sha)
    };

    let retained = snapshot_optical_path(mac_dir, &expected_sha)?;
    if let Ok(meta) = fs::symlink_metadata(&retained) {
        if meta.file_type().is_symlink() || !meta.is_file() {
            return Err(format!(
                "Refusing symlink or non-regular retained optical image '{}'.",
                retained.display()
            ));
        }
        if matches_disk(&retained) {
            return Ok(Some(retained));
        }
    }

    if !disk.path.is_empty() {
        let original = Path::new(&disk.path);
        if matches_disk(original) {
            return Ok(Some(original.to_path_buf()));
        }
    }

    if let Some(fb) = fallback_path {
        if matches_disk(fb) {
            return Ok(Some(fb.to_path_buf()));
        }
    }

    Err(format!(
        "Cannot restore this session: the CD image required by this snapshot (role 'atapi0', sha256 {}) is missing or changed. Reinsert the matching disc or delete the snapshot.",
        &expected_sha[..12]
    ))
}

/// Garbage-collects unreferenced `<mac_dir>/snapshot-optical/<sha256>.img` files after
/// snapshot deletion or pruning, while keeping anything referenced by remaining valid
/// snapshots or `active_optical`.
pub fn gc_snapshot_optical(snapshots_root: &Path, active_optical: Option<&Path>) {
    let Some(mac_dir) = snapshots_root.parent() else {
        return;
    };
    let optical_dir = snapshot_optical_dir(mac_dir);
    let Ok(dir_meta) = fs::symlink_metadata(&optical_dir) else {
        return;
    };
    if dir_meta.file_type().is_symlink() || !dir_meta.is_dir() {
        return;
    }
    let mut keep_hashes: std::collections::HashSet<String> = std::collections::HashSet::new();
    if let Ok(entries) = fs::read_dir(snapshots_root) {
        for entry in entries.flatten() {
            let file_name = entry.file_name();
            let Some(id) = file_name.to_str() else {
                continue;
            };
            if validate_snapshot_id(id).is_err() {
                continue;
            }
            let path = entry.path();
            if !fs::symlink_metadata(&path).is_ok_and(|m| m.is_dir()) {
                continue;
            }
            let Ok(manifest) = load_manifest(&path) else {
                continue;
            };
            for disk in &manifest.disks {
                if disk.role == "atapi0" && is_valid_sha256_hex(&disk.sha256) {
                    keep_hashes.insert(disk.sha256.to_ascii_lowercase());
                }
            }
        }
    }
    if let Some(active) = active_optical {
        if is_snapshot_optical_in(active, &optical_dir) {
            if let Some(stem) = active
                .file_name()
                .and_then(|n| n.to_str())
                .and_then(|n| n.strip_suffix(".img"))
            {
                if is_valid_sha256_hex(stem) {
                    keep_hashes.insert(stem.to_ascii_lowercase());
                }
            }
        }
    }
    let Ok(entries) = fs::read_dir(&optical_dir) else {
        return;
    };
    for entry in entries.flatten() {
        let path = entry.path();
        let Ok(meta) = fs::symlink_metadata(&path) else {
            continue;
        };
        if meta.file_type().is_symlink() || !meta.is_file() {
            continue;
        }
        let Some(fname) = entry.file_name().to_str().map(str::to_string) else {
            continue;
        };
        let Some(stem) = fname.strip_suffix(".img") else {
            continue;
        };
        if !is_valid_sha256_hex(stem) {
            continue;
        }
        if !keep_hashes.contains(&stem.to_ascii_lowercase()) {
            let _ = fs::remove_file(&path);
        }
    }
}

/// Validates that a snapshot identifier is a single safe directory component:
/// non-empty, no path separators, no NUL bytes, no leading dot, no `..`, and
/// restricted to ASCII `[A-Za-z0-9._-]`.
pub fn validate_snapshot_id(snapshot_id: &str) -> Result<(), String> {
    if snapshot_id.is_empty() {
        return Err("Snapshot ID cannot be empty.".to_string());
    }
    if snapshot_id.len() > 128 {
        return Err("Snapshot ID is too long.".to_string());
    }
    if snapshot_id.starts_with('.') || snapshot_id == ".." || snapshot_id.contains("..") {
        return Err(format!("Invalid snapshot ID '{}'.", snapshot_id));
    }
    if snapshot_id.contains('/') || snapshot_id.contains('\\') || snapshot_id.contains('\0') {
        return Err(format!("Invalid snapshot ID '{}'.", snapshot_id));
    }
    if !snapshot_id
        .bytes()
        .all(|b| b.is_ascii_alphanumeric() || matches!(b, b'-' | b'_' | b'.'))
    {
        return Err(format!(
            "Invalid snapshot ID '{}': unsupported characters.",
            snapshot_id
        ));
    }
    Ok(())
}

pub fn snapshot_dir_for(snapshots_root: &Path, snapshot_id: &str) -> Result<PathBuf, String> {
    validate_snapshot_id(snapshot_id)?;
    Ok(snapshots_root.join(snapshot_id))
}

fn sanitize_slug(input: &str) -> String {
    let mut slug = String::new();
    let mut last_dash = false;
    for ch in input.chars() {
        if ch.is_ascii_alphanumeric() {
            slug.push(ch.to_ascii_lowercase());
            last_dash = false;
        } else if !last_dash && !slug.is_empty() {
            slug.push('-');
            last_dash = true;
        }
        if slug.len() >= 40 {
            break;
        }
    }
    while slug.ends_with('-') {
        slug.pop();
    }
    slug
}

/// Allocates a unique, filesystem-safe snapshot ID that does not currently exist
/// under `snapshots_root`.
pub fn allocate_snapshot_id(snapshots_root: &Path, name: Option<&str>) -> Result<String, String> {
    let now_ms = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_millis() as u64)
        .unwrap_or(0);
    let slug = name.map(sanitize_slug).unwrap_or_default();
    let base = if slug.is_empty() {
        format!("snap-{}", now_ms)
    } else {
        format!("snap-{}-{}", now_ms, slug)
    };
    validate_snapshot_id(&base)?;
    if !snapshots_root.join(&base).exists() {
        return Ok(base);
    }
    for attempt in 1u64..10_000 {
        let nonce = SNAPSHOT_ID_NONCE.fetch_add(1, Ordering::Relaxed);
        let candidate = format!("{}-{}-{}", base, attempt, nonce);
        if validate_snapshot_id(&candidate).is_ok() && !snapshots_root.join(&candidate).exists() {
            return Ok(candidate);
        }
    }
    Err("Could not allocate a unique snapshot identifier.".to_string())
}

pub fn allocate_instance_id() -> String {
    let now_ms = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_millis() as u64)
        .unwrap_or(0);
    let nonce = SNAPSHOT_ID_NONCE.fetch_add(1, Ordering::Relaxed);
    format!("restore-{}-{}-{}", std::process::id(), now_ms, nonce)
}

/// Validates and normalizes an optional MAC address override (`XX:XX:XX:XX:XX:XX`)
/// to lowercase hex, matching `vm_snapshot::ParseMacAddress`.
pub fn normalize_mac_override(raw: Option<&str>) -> Result<Option<String>, String> {
    let Some(text) = raw.map(str::trim).filter(|s| !s.is_empty()) else {
        return Ok(None);
    };
    let parts: Vec<&str> = text.split(':').collect();
    if parts.len() != 6
        || !parts
            .iter()
            .all(|part| part.len() == 2 && part.bytes().all(|b| b.is_ascii_hexdigit()))
    {
        return Err(format!(
            "Invalid MAC address '{}': expected XX:XX:XX:XX:XX:XX.",
            text
        ));
    }
    Ok(Some(text.to_ascii_lowercase()))
}

fn is_valid_sha256_hex(s: &str) -> bool {
    s.len() == 64 && s.bytes().all(|b| b.is_ascii_hexdigit())
}

pub fn parse_manifest_json(raw: &str) -> Result<SnapshotManifest, String> {
    let manifest: SnapshotManifest =
        serde_json::from_str(raw).map_err(|e| format!("Invalid snapshot manifest JSON: {}", e))?;
    if manifest.format_version != SNAPSHOT_FORMAT_VERSION {
        return Err(format!(
            "Unsupported snapshot format version: {}",
            manifest.format_version
        ));
    }
    if manifest.snapshot_uuid.trim().is_empty() {
        return Err("Snapshot manifest is missing snapshot_uuid.".to_string());
    }
    if !is_valid_sha256_hex(&manifest.snapshot_digest) {
        return Err("Snapshot manifest has an invalid snapshot_digest.".to_string());
    }
    if !is_valid_sha256_hex(&manifest.rom_digest_sha256) {
        return Err("Snapshot manifest has an invalid rom_digest_sha256.".to_string());
    }
    if manifest.profile.trim().is_empty() || manifest.rom_version.trim().is_empty() {
        return Err("Snapshot manifest is missing profile or rom_version.".to_string());
    }
    if manifest.ram_size_bytes == 0
        || !manifest.ram_page_size.is_power_of_two()
        || !manifest.ram_size_bytes.is_multiple_of(manifest.ram_page_size)
        || !manifest.ram_offset.is_multiple_of(manifest.ram_page_size)
    {
        return Err("Snapshot manifest has invalid RAM alignment metadata.".to_string());
    }
    if let Some(adapter) = manifest.graphics_adapter.as_deref() {
        if adapter.is_empty() || adapter.chars().any(|c| c.is_whitespace() || c.is_control()) {
            return Err("Snapshot manifest has an invalid graphics_adapter.".to_string());
        }
    }
    if manifest.graphics_capability_version.unwrap_or(0) != 0 && manifest.graphics_adapter.is_none()
    {
        return Err(
            "Snapshot manifest sets graphics_capability_version without graphics_adapter."
                .to_string(),
        );
    }
    if let Some(cap) = manifest.machine_capability.as_deref() {
        if !matches!(
            cap,
            crate::machine_capability::FAITHFUL | crate::machine_capability::ENHANCED
        ) {
            return Err(format!(
                "Snapshot manifest has an invalid machine_capability ('{cap}')."
            ));
        }
    }
    Ok(manifest)
}

pub fn load_manifest(bundle_dir: &Path) -> Result<SnapshotManifest, String> {
    use std::io::Read;
    const MAX_MANIFEST_BYTES: u64 = 16 * 1024 * 1024;
    let manifest_path = bundle_dir.join(MANIFEST_FILENAME);
    let mut opts = OpenOptions::new();
    opts.read(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        opts.custom_flags(libc::O_NOFOLLOW);
    }
    let file = opts
        .open(&manifest_path)
        .map_err(|e| format!("Could not read {}: {}", manifest_path.display(), e))?;
    let meta = file
        .metadata()
        .map_err(|e| format!("Could not stat {}: {}", manifest_path.display(), e))?;
    if !meta.is_file() || meta.len() > MAX_MANIFEST_BYTES {
        return Err(format!(
            "Snapshot manifest '{}' is invalid or exceeds {} bytes.",
            manifest_path.display(),
            MAX_MANIFEST_BYTES
        ));
    }
    let mut raw = String::new();
    file.take(MAX_MANIFEST_BYTES + 1)
        .read_to_string(&mut raw)
        .map_err(|e| format!("Could not read {}: {}", manifest_path.display(), e))?;
    if raw.len() as u64 > MAX_MANIFEST_BYTES {
        return Err(format!(
            "Snapshot manifest '{}' exceeds maximum size.",
            manifest_path.display()
        ));
    }
    parse_manifest_json(&raw)
}

pub fn summary_from_manifest(
    snapshot_id: &str,
    bundle_dir: &Path,
    manifest: &SnapshotManifest,
    name: Option<String>,
) -> SnapshotSummary {
    let writable_disk_count = manifest
        .disks
        .iter()
        .filter(|d| !d.read_only && d.mounted)
        .count();
    SnapshotSummary {
        id: snapshot_id.to_string(),
        name: name.and_then(|n| {
            let trimmed = n.trim();
            (!trimmed.is_empty()).then(|| trimmed.to_string())
        }),
        path: bundle_dir.to_string_lossy().to_string(),
        snapshot_uuid: manifest.snapshot_uuid.clone(),
        snapshot_digest: manifest.snapshot_digest.to_ascii_lowercase(),
        created_unix_ms: manifest.created_unix_ms,
        ram_size_bytes: manifest.ram_size_bytes,
        rom_version: manifest.rom_version.clone(),
        profile: manifest.profile.clone(),
        machine_form_factor: manifest.machine_form_factor.clone(),
        machine_capability: manifest.machine_capability.clone(),
        clock_policy_mode: manifest.clock_policy.mode.clone(),
        mac_address: manifest.network.mac_address.clone(),
        disk_count: manifest.disks.len(),
        writable_disk_count,
        graphics_adapter: manifest.graphics_adapter.clone(),
        graphics_capability_version: manifest.graphics_capability_version,
    }
}

fn load_labels(snapshots_root: &Path) -> HashMap<String, String> {
    let path = snapshots_root.join(LABELS_FILENAME);
    fs::read_to_string(&path)
        .ok()
        .and_then(|raw| serde_json::from_str::<HashMap<String, String>>(&raw).ok())
        .unwrap_or_default()
}

fn save_labels(snapshots_root: &Path, labels: &HashMap<String, String>) -> Result<(), String> {
    fs::create_dir_all(snapshots_root)
        .map_err(|e| format!("Could not create snapshots directory: {}", e))?;
    let target = snapshots_root.join(LABELS_FILENAME);
    let nonce = SNAPSHOT_ID_NONCE.fetch_add(1, Ordering::Relaxed);
    let staging = snapshots_root.join(format!(
        ".labels.staging-{}-{}",
        std::process::id(),
        nonce
    ));
    let payload = serde_json::to_vec_pretty(labels)
        .map_err(|e| format!("Could not serialize snapshot labels: {}", e))?;
    let write_res = (|| -> io::Result<()> {
        let mut f = OpenOptions::new()
            .write(true)
            .create_new(true)
            .open(&staging)?;
        use io::Write;
        f.write_all(&payload)?;
        f.sync_all()?;
        fs::rename(&staging, &target)?;
        Ok(())
    })();
    if let Err(err) = write_res {
        let _ = fs::remove_file(&staging);
        return Err(format!("Could not save snapshot labels: {}", err));
    }
    Ok(())
}

pub fn set_snapshot_label(
    snapshots_root: &Path,
    snapshot_id: &str,
    label: &str,
) -> Result<(), String> {
    validate_snapshot_id(snapshot_id)?;
    let trimmed = label.trim();
    if trimmed.is_empty() {
        return Ok(());
    }
    let mut labels = load_labels(snapshots_root);
    labels.insert(snapshot_id.to_string(), trimmed.to_string());
    save_labels(snapshots_root, &labels)
}

fn remove_snapshot_label(snapshots_root: &Path, snapshot_id: &str) {
    let mut labels = load_labels(snapshots_root);
    if labels.remove(snapshot_id).is_some() {
        let _ = save_labels(snapshots_root, &labels);
    }
}

pub fn load_snapshot_summary(
    snapshots_root: &Path,
    snapshot_id: &str,
) -> Result<SnapshotSummary, String> {
    let bundle_dir = snapshot_dir_for(snapshots_root, snapshot_id)?;
    let manifest = load_manifest(&bundle_dir)?;
    let labels = load_labels(snapshots_root);
    let name = labels.get(snapshot_id).cloned();
    Ok(summary_from_manifest(
        snapshot_id,
        &bundle_dir,
        &manifest,
        name,
    ))
}

/// Lists all valid snapshot bundles under `snapshots_root`, sorted newest-first
/// by `created_unix_ms` (breaking ties by snapshot ID descending).
pub fn list_snapshots(snapshots_root: &Path) -> Result<Vec<SnapshotSummary>, String> {
    if !snapshots_root.exists() {
        return Ok(Vec::new());
    }
    let labels = load_labels(snapshots_root);
    let entries = fs::read_dir(snapshots_root).map_err(|e| {
        format!(
            "Could not read snapshots directory {}: {}",
            snapshots_root.display(),
            e
        )
    })?;

    let mut summaries = Vec::new();
    for entry in entries {
        let Ok(entry) = entry else { continue };
        let file_name = entry.file_name();
        let Some(id) = file_name.to_str() else {
            continue;
        };
        if validate_snapshot_id(id).is_err() {
            continue;
        }
        let path = entry.path();
        let Ok(meta) = fs::symlink_metadata(&path) else {
            continue;
        };
        if !meta.is_dir() {
            continue;
        }
        let Ok(manifest) = load_manifest(&path) else {
            continue;
        };
        let name = labels.get(id).cloned();
        summaries.push(summary_from_manifest(id, &path, &manifest, name));
    }

    summaries.sort_by(|a, b| {
        b.created_unix_ms
            .cmp(&a.created_unix_ms)
            .then_with(|| b.id.cmp(&a.id))
    });
    Ok(summaries)
}

/// Clones `src` to `dst` using copy-on-write (`clonefile(2)` on macOS APFS),
/// falling back cleanly to a byte copy ONLY on `EXDEV`/`ENOTSUP` (or on
/// non-macOS hosts). Never opens `src` for writing and never overwrites an
/// existing `dst`.
pub fn clone_file_cow(src: &Path, dst: &Path) -> Result<CloneMethod, String> {
    clone_file_cow_with(src, dst, system_clonefile)
}

fn system_clonefile(src: &Path, dst: &Path) -> io::Result<()> {
    #[cfg(target_os = "macos")]
    {
        use std::ffi::CString;
        use std::os::unix::ffi::OsStrExt;
        extern "C" {
            fn clonefile(
                src: *const std::os::raw::c_char,
                dst: *const std::os::raw::c_char,
                flags: u32,
            ) -> std::os::raw::c_int;
        }
        let src_c = CString::new(src.as_os_str().as_bytes())
            .map_err(|e| io::Error::new(io::ErrorKind::InvalidInput, e))?;
        let dst_c = CString::new(dst.as_os_str().as_bytes())
            .map_err(|e| io::Error::new(io::ErrorKind::InvalidInput, e))?;
        // SAFETY: both CStrings stay alive and NUL-terminated for the duration of the call.
        const CLONE_NOFOLLOW: u32 = 0x0001;
        if unsafe { clonefile(src_c.as_ptr(), dst_c.as_ptr(), CLONE_NOFOLLOW) } == 0 {
            return Ok(());
        }
        Err(io::Error::last_os_error())
    }
    #[cfg(not(target_os = "macos"))]
    {
        let _ = (src, dst);
        Err(io::Error::from_raw_os_error(libc::ENOTSUP))
    }
}

fn is_cow_fallback_errno(err: &io::Error) -> bool {
    match err.raw_os_error() {
        Some(code) if code == libc::EXDEV || code == libc::ENOTSUP => true,
        #[cfg(target_os = "linux")]
        Some(code) if code == libc::EOPNOTSUPP => true,
        _ => false,
    }
}

fn copy_file_exclusive(src: &Path, dst: &Path) -> io::Result<()> {
    let mut src_opts = OpenOptions::new();
    src_opts.read(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        src_opts.custom_flags(libc::O_NOFOLLOW);
    }
    let mut reader = src_opts.open(src)?;
    let mut writer = OpenOptions::new().write(true).create_new(true).open(dst)?;
    if let Err(err) = io::copy(&mut reader, &mut writer).and_then(|_| writer.sync_all()) {
        drop(writer);
        let _ = fs::remove_file(dst);
        return Err(err);
    }
    Ok(())
}

fn clone_file_cow_with(
    src: &Path,
    dst: &Path,
    clone_fn: impl FnOnce(&Path, &Path) -> io::Result<()>,
) -> Result<CloneMethod, String> {
    let src_meta = fs::symlink_metadata(src)
        .map_err(|e| format!("Cannot stat snapshot source '{}': {}", src.display(), e))?;
    if !src_meta.is_file() {
        return Err(format!(
            "Snapshot source '{}' is not a regular file.",
            src.display()
        ));
    }
    if fs::symlink_metadata(dst).is_ok() {
        return Err(format!(
            "Refusing to overwrite existing destination '{}'.",
            dst.display()
        ));
    }
    let Some(parent) = dst.parent() else {
        return Err(format!(
            "Destination '{}' has no parent directory.",
            dst.display()
        ));
    };
    if !fs::symlink_metadata(parent).map(|m| m.is_dir()).unwrap_or(false) {
        return Err(format!(
            "Destination parent '{}' is missing or is not a real directory.",
            parent.display()
        ));
    }

    match clone_fn(src, dst) {
        Ok(()) => Ok(CloneMethod::ApfsClonefile),
        Err(err) if is_cow_fallback_errno(&err) => {
            copy_file_exclusive(src, dst).map_err(|copy_err| {
                format!(
                    "Could not copy '{}' to '{}': {}",
                    src.display(),
                    dst.display(),
                    copy_err
                )
            })?;
            Ok(CloneMethod::ByteCopy)
        }
        Err(err) => Err(format!(
            "Could not clone '{}' to '{}': {}",
            src.display(),
            dst.display(),
            err
        )),
    }
}

fn validate_bundle_relative_disk_path(rel_path: &str) -> Option<PathBuf> {
    if rel_path.is_empty() || rel_path.contains('\0') || rel_path.contains('\\') {
        return None;
    }
    let path = Path::new(rel_path);
    if path.is_absolute() {
        return None;
    }
    let mut clean = PathBuf::new();
    let mut component_count = 0usize;
    for comp in path.components() {
        match comp {
            Component::Normal(part) => {
                clean.push(part);
                component_count += 1;
            }
            _ => return None,
        }
    }
    if component_count == 0 {
        return None;
    }
    Some(clean)
}

fn validate_safe_token(token: &str, label: &str) -> Result<(), String> {
    if token.is_empty() || token.len() > 128 {
        return Err(format!("Invalid {}: '{}'.", label, token));
    }
    if token.starts_with('.') || token.contains("..") || token.contains('/') || token.contains('\\') {
        return Err(format!("Invalid {}: '{}'.", label, token));
    }
    if !token
        .bytes()
        .all(|b| b.is_ascii_alphanumeric() || matches!(b, b'-' | b'_'))
    {
        return Err(format!("Invalid {}: '{}'.", label, token));
    }
    Ok(())
}

/// Whether `live` was written after the snapshot took its copy of that disk.
///
/// A clone keeps the source's modification time, and suspending parks the Mac until it has
/// stopped, so right after a suspend both times are equal. The one exception is a volume without
/// clone support: there the copy is stamped after `created_unix_ms`, and an older live disk is
/// unchanged. An unreadable time counts as changed, because the caller uses this to ask first.
fn disk_changed_since_copy(saved: &Path, live: &Path, created_unix_ms: u64) -> bool {
    let modified = |path: &Path| fs::metadata(path).and_then(|meta| meta.modified()).ok();
    let (Some(saved), Some(live)) = (modified(saved), modified(live)) else {
        return true;
    };
    let created = std::time::UNIX_EPOCH + std::time::Duration::from_millis(created_unix_ms);
    saved != live && !(saved > created && live <= created)
}

/// Whether restoring this bundle would replace a disk that has changed since it was saved.
/// `live_disk` maps a saved disk to the file a restore would replace, if there is one.
pub fn disks_changed_since(
    bundle_dir: &Path,
    live_disk: impl Fn(&SnapshotDisk) -> Option<PathBuf>,
) -> Result<bool, String> {
    let manifest = load_manifest(bundle_dir)?;
    Ok(manifest
        .disks
        .iter()
        .filter(|disk| disk.mounted && !disk.read_only)
        .filter_map(|disk| {
            let saved = bundle_dir.join(validate_bundle_relative_disk_path(&disk.path)?);
            Some((saved, live_disk(disk)?))
        })
        .any(|(saved, live)| disk_changed_since_copy(&saved, &live, manifest.created_unix_ms)))
}

impl SnapshotDisk {
    /// Whether this is the saved copy of the Work Disk or Library disk at `volume`. Such a copy
    /// is named after a digest of the disk's file name, because its position can change.
    pub fn is_copy_of_volume(&self, volume: &Path) -> bool {
        use sha2::{Digest, Sha256};
        volume.file_name().and_then(|name| name.to_str()).is_some_and(|name| {
            self.path == format!("disks/hle_disk_0-{:x}.img", Sha256::digest(name.as_bytes()))
        })
    }
}

/// The one classic volume the launcher can supply before restore begins.
/// A later poll can attach more disks, but cannot select a restore target.
pub struct ClassicRestoreTarget<'a> {
    pub mac_dir: &'a Path,
    pub launch_disk: Option<&'a Path>,
}

impl ClassicRestoreTarget<'_> {
    /// Validate before even creating ATA overlays. The engine hashes the
    /// already swapped image, so it cannot detect replacing another disk here.
    fn validate(&self, disks: &[SnapshotDisk]) -> Result<(), String> {
        use sha2::{Digest, Sha256};

        for disk in disks
            .iter()
            .filter(|disk| disk.role.to_ascii_lowercase().starts_with("hle_disk_"))
        {
            if disk.read_only {
                return Err(format!(
                    "Cannot restore disk '{}': snapshots with read-only .Disk media cannot be restored.",
                    disk.role
                ));
            }
            if !disk.mounted {
                continue;
            }
            if disk.role != "hle_disk_0" {
                return Err(format!(
                    "Cannot restore disk '{}'. Only one Work Disk or Library disk can be restored.",
                    disk.role
                ));
            }
            let missing = "Reconnect the original writable Work Disk or Library disk (hle_disk_0) before restoring this session.";
            let target = self.launch_disk.ok_or(missing)?;
            let dir = self.mac_dir.join("volumes");
            if target.parent() != Some(dir.as_path())
                || !fs::symlink_metadata(&dir).is_ok_and(|m| m.is_dir())
                || !fs::symlink_metadata(target).is_ok_and(|m| m.is_file())
            {
                return Err(missing.into());
            }
            target.file_name().and_then(|s| s.to_str()).ok_or(missing)?;
            if disk.is_copy_of_volume(target) {
                continue;
            }
            if disk.path != "disks/hle_disk_0.img" {
                return Err("The selected disk (hle_disk_0) differs from this session. Reconnect the original Work Disk or Library disk and try again.".into());
            }

            // An older bundle has only the position, which may now refer to
            // another volume. Permit identical bytes but never swap that file.
            let mut file = fs::File::open(target).map_err(|_| missing)?;
            let mut hash = Sha256::new();
            if file.metadata().map_err(|_| missing)?.len() != disk.size_bytes
                || io::copy(&mut file, &mut hash).map_err(|_| missing)? != disk.size_bytes
                || format!("{:x}", hash.finalize()) != disk.sha256
            {
                return Err("This older session cannot identify disk hle_disk_0. Reconnect an unchanged copy of its original Work Disk or Library disk to restore safely.".into());
            }
        }
        Ok(())
    }
}

/// Prepares independent per-instance writable disk overlays for every writable,
/// mounted disk stored inside `bundle_dir`. Classic clones include a filename
/// digest in their path. Identical unnamed legacy disks stay in place.
///
/// Read-only optical media and unmounted disks are preserved untouched. On any
/// failure, partially created overlays from this call are cleaned up before
/// returning `Err`.
pub fn prepare_restore_disk_overlays(
    bundle_dir: &Path,
    target_disks_dir: &Path,
    instance_id: &str,
    classic: Option<ClassicRestoreTarget<'_>>,
) -> Result<Vec<(String, PathBuf)>, String> {
    validate_safe_token(instance_id, "instance ID")?;
    let manifest = load_manifest(bundle_dir)?;
    if let Some(target) = &classic {
        target.validate(&manifest.disks)?;
    }
    fs::create_dir_all(target_disks_dir).map_err(|e| {
        format!(
            "Could not create restore disk directory {}: {}",
            target_disks_dir.display(),
            e
        )
    })?;

    let mut created: Vec<(String, PathBuf)> = Vec::new();
    for disk in &manifest.disks {
        if disk.read_only
            || !disk.mounted
            || (classic.is_some()
                && disk.role == "hle_disk_0"
                && disk.path == "disks/hle_disk_0.img")
        {
            continue;
        }
        let Some(rel_path) = validate_bundle_relative_disk_path(&disk.path) else {
            // Host-local absolute provenance paths outside the bundle are not
            // bundled golden disk copies.
            continue;
        };
        if let Err(err) = validate_safe_token(&disk.role, "disk role") {
            cleanup_created_overlays(&created);
            return Err(err);
        }
        let src = bundle_dir.join(&rel_path);
        let src_meta = fs::symlink_metadata(&src).map_err(|e| {
            cleanup_created_overlays(&created);
            format!(
                "Snapshot disk for role '{}' is missing: {} ({})",
                disk.role,
                src.display(),
                e
            )
        })?;
        if src_meta.file_type().is_symlink() || !src_meta.is_file() {
            cleanup_created_overlays(&created);
            return Err(format!(
                "Snapshot disk for role '{}' must be a regular file (symlinks are refused): {}",
                disk.role,
                src.display()
            ));
        }
        let dst = target_disks_dir.join(format!("{}-{}.img", instance_id, disk.role));
        if let Err(err) = clone_file_cow(&src, &dst) {
            cleanup_created_overlays(&created);
            return Err(err);
        }
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            let dst_meta = fs::symlink_metadata(&dst).map_err(|e| {
                let _ = fs::remove_file(&dst);
                cleanup_created_overlays(&created);
                format!(
                    "Could not stat restored disk overlay '{}': {}",
                    dst.display(),
                    e
                )
            })?;
            let mode = dst_meta.permissions().mode();
            if (mode & 0o200) == 0 {
                // Bundled golden disks are chmod 0444; make the per-instance overlay owner-writable
                // while leaving the golden bundle disk untouched and read-only.
                let mut perms = dst_meta.permissions();
                perms.set_mode((mode & 0o777) | 0o600);
                if let Err(err) = fs::set_permissions(&dst, perms) {
                    let _ = fs::remove_file(&dst);
                    cleanup_created_overlays(&created);
                    return Err(format!(
                        "Could not make restored disk overlay writable '{}': {}",
                        dst.display(),
                        err
                    ));
                }
            }
        }
        created.push((disk.role.clone(), dst));
    }

    Ok(created)
}

fn cleanup_created_overlays(created: &[(String, PathBuf)]) {
    for (_, path) in created {
        let _ = fs::remove_file(path);
    }
}

/// Atomically hides and removes a snapshot bundle under `snapshots_root`,
/// refusing path traversal, hidden names, and symlinks, and garbage-collects
/// unreferenced `snapshot-optical/*.img` files.
pub fn delete_snapshot(snapshots_root: &Path, snapshot_id: &str) -> Result<(), String> {
    delete_snapshot_preserving_optical(snapshots_root, snapshot_id, None)
}

pub fn delete_snapshot_preserving_optical(
    snapshots_root: &Path,
    snapshot_id: &str,
    active_optical: Option<&Path>,
) -> Result<(), String> {
    let target = snapshot_dir_for(snapshots_root, snapshot_id)?;
    let meta = fs::symlink_metadata(&target).map_err(|e| {
        if e.kind() == io::ErrorKind::NotFound {
            format!("Snapshot '{}' does not exist.", snapshot_id)
        } else {
            format!("Could not inspect snapshot '{}': {}", snapshot_id, e)
        }
    })?;
    if meta.file_type().is_symlink() || !meta.is_dir() {
        return Err(format!(
            "Refusing to delete '{}': not a snapshot directory.",
            snapshot_id
        ));
    }
    let nonce = SNAPSHOT_ID_NONCE.fetch_add(1, Ordering::Relaxed);
    let trash = snapshots_root.join(format!(
        ".deleting-{}-{}-{}",
        snapshot_id,
        std::process::id(),
        nonce
    ));
    fs::rename(&target, &trash).map_err(|e| {
        format!(
            "Could not stage deletion of snapshot '{}': {}",
            snapshot_id, e
        )
    })?;
    fs::remove_dir_all(&trash)
        .map_err(|e| format!("Could not remove snapshot '{}': {}", snapshot_id, e))?;
    remove_snapshot_label(snapshots_root, snapshot_id);
    gc_snapshot_optical(snapshots_root, active_optical);
    Ok(())
}

/// Returns true when `summary` represents an auto-saved "Suspended" state rather
/// than an explicit user-saved snapshot checkpoint.
pub fn is_suspended_snapshot(summary: &SnapshotSummary) -> bool {
    summary.name.as_deref() == Some(SUSPENDED_SNAPSHOT_NAME)
}

/// Returns true when `snapshots_root` currently holds an active `"Suspended"` snapshot
/// bundle on disk (checked via `.labels.json` + existing directory so even a suspended
/// snapshot whose manifest comes from another build blocks incompatible hardware changes).
pub fn has_suspended_snapshot(snapshots_root: &Path) -> Result<bool, String> {
    Ok(!suspended_snapshot_dirs(snapshots_root).is_empty())
}

/// Every `"Suspended"` bundle on disk, including any whose manifest cannot be read.
pub fn suspended_snapshot_dirs(snapshots_root: &Path) -> Vec<PathBuf> {
    load_labels(snapshots_root)
        .into_iter()
        .filter(|(id, label)| {
            label.trim() == SUSPENDED_SNAPSHOT_NAME && validate_snapshot_id(id).is_ok()
        })
        .map(|(id, _)| snapshots_root.join(id))
        .filter(|dir| fs::symlink_metadata(dir).is_ok_and(|meta| meta.is_dir()))
        .collect()
}

pub fn expected_capability_version_for_adapter(
    adapter: crate::vm::GraphicsAdapter,
) -> Option<u32> {
    match adapter {
        crate::vm::GraphicsAdapter::Sheepstation => Some(SHEEPSTATION_DISPLAY_CAPABILITY_VERSION),
        crate::vm::GraphicsAdapter::Default
        | crate::vm::GraphicsAdapter::Rage128
        | crate::vm::GraphicsAdapter::R100 => None,
    }
}

/// Pre-launch snapshot graphics-adapter and capability-version compatibility check.
///
/// Legacy v1 manifests without `graphics_adapter` remain compatible with `default`,
/// `rage128`, and `r100` (whose device state is verified inside `kDevices`), and are
/// refused on `sheepstation`. Snapshots recording `graphics_adapter` require an exact
/// adapter match and, for `sheepstation` (or any non-zero capability version), an exact
/// capability-version match.
pub fn verify_manifest_graphics_compat(
    manifest: &SnapshotManifest,
    active_adapter: crate::vm::GraphicsAdapter,
) -> Result<(), String> {
    let snap_adapter = manifest.graphics_adapter.as_deref();
    let snap_cap = manifest.graphics_capability_version.unwrap_or(0);
    if snap_cap != 0 && snap_adapter.is_none() {
        return Err(
            "Snapshot manifest sets graphics_capability_version without graphics_adapter."
                .to_string(),
        );
    }
    match snap_adapter {
        None => {
            if active_adapter == crate::vm::GraphicsAdapter::Sheepstation {
                return Err(
                    "Graphics adapter mismatch: this snapshot was saved on another graphics \
                     adapter and cannot be restored while SheepStation Display is selected. \
                     Switch back to its original adapter in Mac Settings -> Display while stopped."
                        .to_string(),
                );
            }
            Ok(())
        }
        Some(saved_adapter) => {
            if saved_adapter != active_adapter.as_str() {
                return Err(format!(
                    "Graphics adapter mismatch: this snapshot requires '{}', but this Mac is \
                     configured for '{}'. Switch the adapter in Mac Settings -> Display while \
                     stopped before restoring.",
                    saved_adapter,
                    active_adapter.as_str()
                ));
            }
            let expected_cap = expected_capability_version_for_adapter(active_adapter);
            if let Some(req_cap) = expected_cap {
                if snap_cap == 0 || snap_cap != req_cap {
                    return Err(format!(
                        "Graphics adapter capability version mismatch for '{}': snapshot has \
                         version {}, supported version is {}.",
                        saved_adapter, snap_cap, req_cap
                    ));
                }
            } else if snap_cap != 0 && snap_cap != 1 {
                return Err(format!(
                    "Graphics adapter capability version mismatch for '{}': snapshot has \
                     version {}, supported version is 1.",
                    saved_adapter, snap_cap
                ));
            }
            Ok(())
        }
    }
}

/// Pre-launch snapshot capability-profile compatibility check (#328).
///
/// Legacy v1 manifests without `machine_capability` are preserved as `faithful`
/// and remain compatible with `faithful` Macs, while refusing `enhanced` Macs
/// (and vice versa) before preparing overlays or modifying storage.
pub fn verify_manifest_capability_compat(
    manifest: &SnapshotManifest,
    active_capability: &str,
) -> Result<(), String> {
    if !matches!(
        active_capability,
        crate::machine_capability::FAITHFUL | crate::machine_capability::ENHANCED
    ) {
        return Err(format!(
            "Invalid runtime machine_capability '{active_capability}'."
        ));
    }
    let snap_cap = manifest
        .machine_capability
        .as_deref()
        .unwrap_or(crate::machine_capability::FAITHFUL);
    if !matches!(
        snap_cap,
        crate::machine_capability::FAITHFUL | crate::machine_capability::ENHANCED
    ) {
        return Err(format!(
            "Snapshot manifest has an invalid machine_capability ('{snap_cap}')."
        ));
    }
    if snap_cap != active_capability {
        return Err(format!(
            "Machine capability mismatch: this snapshot requires '{snap_cap}', but this Mac is \
             configured for '{active_capability}'. Switch the capability profile in Mac Settings \
             while stopped before restoring."
        ));
    }
    Ok(())
}

/// Removes any `"Suspended"` snapshots under `snapshots_root` other than `keep_id`
/// (or removes all of them when `keep_id` is `None`), leaving explicit named/unnamed
/// snapshots intact. Returns the number deleted.
pub fn prune_other_suspended_snapshots(snapshots_root: &Path, keep_id: Option<&str>) -> usize {
    prune_other_suspended_snapshots_preserving_optical(snapshots_root, keep_id, None)
}

pub fn prune_other_suspended_snapshots_preserving_optical(
    snapshots_root: &Path,
    keep_id: Option<&str>,
    active_optical: Option<&Path>,
) -> usize {
    let Ok(all) = list_snapshots(snapshots_root) else {
        return 0;
    };
    let mut removed = 0usize;
    for snap in all {
        if !is_suspended_snapshot(&snap) {
            continue;
        }
        if keep_id.is_some_and(|keep| keep == snap.id) {
            continue;
        }
        if delete_snapshot_preserving_optical(snapshots_root, &snap.id, active_optical).is_ok() {
            removed += 1;
        }
    }
    removed
}

/// Resolves which bundle-local active disk path a cloned snapshot disk role maps to.
/// Returns `None` if no explicit matching target exists inside `mac_dir`.
pub fn resolve_active_disk_target(
    mac_dir: &Path,
    primary_disk: Option<&str>,
    secondary_disk: Option<&str>,
    disk_paths: &[String],
    writable_volume_paths: &[String],
    role: &str,
) -> Option<PathBuf> {
    let lower = role.to_ascii_lowercase();
    let candidate = match lower.as_str() {
        "hd0" | "ata0" | "ata_primary" | "ata_master" | "system" | "disk0" | "primary" => {
            primary_disk
        }
        "hd1" | "ata1" | "ata_slave" | "ata_secondary" | "exchange" | "disk1" | "secondary" => {
            secondary_disk
        }
        _ => {
            if let Some(idx_str) = lower.strip_prefix("hle_disk_") {
                let idx = idx_str.parse::<usize>().ok()?;
                writable_volume_paths
                    .get(idx)
                    .map(String::as_str)
                    .or_else(|| {
                        if writable_volume_paths.is_empty() && primary_disk.is_none() {
                            disk_paths.get(idx).map(String::as_str)
                        } else {
                            None
                        }
                    })
            } else if let Some(idx_str) = lower.strip_prefix("disk") {
                idx_str
                    .parse::<usize>()
                    .ok()
                    .and_then(|idx| disk_paths.get(idx).map(String::as_str))
            } else {
                None
            }
        }
    }?;
    let target = PathBuf::from(candidate);
    if !path_stays_inside_dir(&target, mac_dir) {
        return None;
    }
    Some(target)
}

fn path_stays_inside_dir(target: &Path, root: &Path) -> bool {
    if target
        .components()
        .any(|c| matches!(c, Component::ParentDir))
    {
        return false;
    }
    if target.starts_with(root) {
        return true;
    }
    match (fs::canonicalize(root), target.parent().and_then(|p| fs::canonicalize(p).ok())) {
        (Ok(canon_root), Some(canon_parent)) => canon_parent.starts_with(&canon_root),
        _ => false,
    }
}

/// RAII transaction guard for swapping CoW-cloned snapshot disk overlays onto a
/// Mac's active disk files before launching the restored emulator.
///
/// If dropped without calling `commit()`, every replaced active disk is restored
/// from its rollback rename and any temporary overlay files are cleaned up.
pub struct RestoredDiskSwapGuard {
    overlays_dir: PathBuf,
    swapped: Vec<(PathBuf, Option<PathBuf>)>,
    unswapped_overlays: Vec<PathBuf>,
    nvram_dir: Option<PathBuf>,
    nvram_backup_dir: Option<PathBuf>,
    nvram_initial_names: std::collections::HashSet<std::ffi::OsString>,
    nvram_backups: Vec<(PathBuf, PathBuf)>,
    committed: bool,
}

impl RestoredDiskSwapGuard {
    pub fn apply(
        mac_dir: &Path,
        overlays_dir: PathBuf,
        instance_id: &str,
        overlays: Vec<(String, PathBuf)>,
        primary_disk: Option<&str>,
        secondary_disk: Option<&str>,
        disk_paths: &[String],
        writable_volume_paths: &[String],
    ) -> Result<Self, String> {
        let mut guard = Self {
            overlays_dir,
            swapped: Vec::new(),
            unswapped_overlays: Vec::new(),
            nvram_dir: None,
            nvram_backup_dir: None,
            nvram_initial_names: std::collections::HashSet::new(),
            nvram_backups: Vec::new(),
            committed: false,
        };
        let nvram_dir = mac_dir.join("nvram-state");
        match fs::symlink_metadata(&nvram_dir) {
            Ok(meta) => {
                if meta.file_type().is_symlink() || !meta.is_dir() {
                    for (_, overlay_path) in overlays {
                        guard.unswapped_overlays.push(overlay_path);
                    }
                    return Err(format!(
                        "Refusing restore: nvram-state is a symlink or non-directory at '{}'.",
                        nvram_dir.display()
                    ));
                }
                guard.nvram_dir = Some(nvram_dir.clone());
                let nvram_bak_dir = guard
                    .overlays_dir
                    .join(format!("{}-nvram-rollback", instance_id));
                if let Err(e) = fs::create_dir_all(&nvram_bak_dir) {
                    for (_, overlay_path) in overlays {
                        guard.unswapped_overlays.push(overlay_path);
                    }
                    return Err(format!(
                        "Could not stage nvram-state rollback folder '{}': {}",
                        nvram_bak_dir.display(),
                        e
                    ));
                }
                guard.nvram_backup_dir = Some(nvram_bak_dir.clone());
                let entries = fs::read_dir(&nvram_dir).map_err(|e| {
                    format!("Could not read nvram-state '{}': {}", nvram_dir.display(), e)
                });
                let entries = match entries {
                    Ok(rd) => rd,
                    Err(msg) => {
                        for (_, overlay_path) in overlays {
                            guard.unswapped_overlays.push(overlay_path);
                        }
                        return Err(msg);
                    }
                };
                for entry in entries {
                    let entry = match entry {
                        Ok(e) => e,
                        Err(e) => {
                            for (_, overlay_path) in overlays {
                                guard.unswapped_overlays.push(overlay_path);
                            }
                            return Err(format!("Could not scan nvram-state entry: {}", e));
                        }
                    };
                    let orig = entry.path();
                    let emeta = match fs::symlink_metadata(&orig) {
                        Ok(m) => m,
                        Err(e) => {
                            for (_, overlay_path) in overlays {
                                guard.unswapped_overlays.push(overlay_path);
                            }
                            return Err(format!(
                                "Could not stat nvram-state file '{}': {}",
                                orig.display(),
                                e
                            ));
                        }
                    };
                    if emeta.file_type().is_symlink() {
                        for (_, overlay_path) in overlays {
                            guard.unswapped_overlays.push(overlay_path);
                        }
                        return Err(format!(
                            "Refusing restore: nvram-state contains symlink '{}'.",
                            orig.display()
                        ));
                    }
                    if emeta.is_file() {
                        let fname = entry.file_name();
                        let bak = nvram_bak_dir.join(&fname);
                        if let Err(e) = copy_file_exclusive(&orig, &bak) {
                            for (_, overlay_path) in overlays {
                                guard.unswapped_overlays.push(overlay_path);
                            }
                            return Err(format!(
                                "Could not stage nvram-state backup for '{}': {}",
                                orig.display(),
                                e
                            ));
                        }
                        let _ = fs::set_permissions(&bak, emeta.permissions());
                        guard.nvram_initial_names.insert(fname);
                        guard.nvram_backups.push((orig, bak));
                    }
                }
            }
            Err(e) if e.kind() == io::ErrorKind::NotFound => {}
            Err(e) => {
                for (_, overlay_path) in overlays {
                    guard.unswapped_overlays.push(overlay_path);
                }
                return Err(format!(
                    "Could not inspect nvram-state '{}': {}",
                    nvram_dir.display(),
                    e
                ));
            }
        }
        let mut used_targets: Vec<PathBuf> = Vec::new();
        for (idx, (role, overlay_path)) in overlays.into_iter().enumerate() {
            let Some(target) = resolve_active_disk_target(
                mac_dir,
                primary_disk,
                secondary_disk,
                disk_paths,
                writable_volume_paths,
                &role,
            ) else {
                guard.unswapped_overlays.push(overlay_path);
                return Err(format!(
                    "Snapshot disk role '{}' does not map to any managed disk in this Mac.",
                    role
                ));
            };
            if used_targets.contains(&target) {
                guard.unswapped_overlays.push(overlay_path);
                return Err(format!(
                    "Multiple snapshot disks mapped to the same target disk '{}'.",
                    target.display()
                ));
            }
            let backup = match fs::symlink_metadata(&target) {
                Ok(meta) => {
                    if meta.file_type().is_symlink() || !meta.is_file() {
                        guard.unswapped_overlays.push(overlay_path);
                        return Err(format!(
                            "Refusing to overwrite symlink or non-regular disk target '{}'.",
                            target.display()
                        ));
                    }
                    let backup_path = guard
                        .overlays_dir
                        .join(format!("{}-rollback-{}.img", instance_id, idx));
                    fs::rename(&target, &backup_path).map_err(|e| {
                        guard.unswapped_overlays.push(overlay_path.clone());
                        format!(
                            "Could not stage rollback backup of '{}': {}",
                            target.display(),
                            e
                        )
                    })?;
                    Some(backup_path)
                }
                Err(e) if e.kind() == io::ErrorKind::NotFound => None,
                Err(e) => {
                    guard.unswapped_overlays.push(overlay_path);
                    return Err(format!(
                        "Could not inspect disk target '{}': {}",
                        target.display(),
                        e
                    ));
                }
            };
            if let Err(err) = fs::rename(&overlay_path, &target) {
                if let Some(ref b) = backup {
                    let _ = fs::rename(b, &target);
                }
                guard.unswapped_overlays.push(overlay_path);
                return Err(format!(
                    "Could not place restored snapshot disk '{}': {}",
                    target.display(),
                    err
                ));
            }
            used_targets.push(target.clone());
            guard.swapped.push((target, backup));
        }
        Ok(guard)
    }

    pub fn commit(mut self) {
        self.committed = true;
        for (_, backup) in self.swapped.drain(..) {
            if let Some(b) = backup {
                let _ = fs::remove_file(b);
            }
        }
        for leftover in self.unswapped_overlays.drain(..) {
            let _ = fs::remove_file(leftover);
        }
        self.nvram_backups.clear();
        if let Some(dir) = self.nvram_backup_dir.take() {
            let _ = fs::remove_dir_all(dir);
        }
        let _ = fs::remove_dir(&self.overlays_dir);
    }
}

impl Drop for RestoredDiskSwapGuard {
    fn drop(&mut self) {
        if self.committed {
            return;
        }
        for (target, backup) in self.swapped.drain(..).rev() {
            let _ = fs::remove_file(&target);
            if let Some(b) = backup {
                let _ = fs::rename(b, &target);
            }
        }
        for (orig, bak) in self.nvram_backups.drain(..) {
            let _ = fs::rename(bak, orig);
        }
        if let Some(ref nv_dir) = self.nvram_dir {
            if let Ok(entries) = fs::read_dir(nv_dir) {
                for entry in entries.flatten() {
                    if !self.nvram_initial_names.contains(&entry.file_name()) {
                        let p = entry.path();
                        if let Ok(m) = fs::symlink_metadata(&p) {
                            if !m.file_type().is_symlink() && m.is_file() {
                                let _ = fs::remove_file(p);
                            }
                        }
                    }
                }
            }
        }
        if let Some(dir) = self.nvram_backup_dir.take() {
            let _ = fs::remove_dir_all(dir);
        }
        for leftover in self.unswapped_overlays.drain(..) {
            let _ = fs::remove_file(leftover);
        }
        let _ = fs::remove_dir(&self.overlays_dir);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    struct TempDir(PathBuf);
    impl TempDir {
        fn new(tag: &str) -> Self {
            let nonce = SNAPSHOT_ID_NONCE.fetch_add(1, Ordering::Relaxed);
            let dir = std::env::temp_dir().join(format!(
                "ss-snapshots-test-{}-{}-{}",
                tag,
                std::process::id(),
                nonce
            ));
            fs::create_dir_all(&dir).unwrap();
            Self(dir)
        }
        fn path(&self) -> &Path {
            &self.0
        }
    }
    impl Drop for TempDir {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.0);
        }
    }

    fn hex64(ch: char) -> String {
        std::iter::repeat_n(ch, 64).collect()
    }

    fn sample_manifest(uuid: &str, created_unix_ms: u64, disks: Vec<SnapshotDisk>) -> SnapshotManifest {
        SnapshotManifest {
            format_version: 1,
            snapshot_uuid: uuid.to_string(),
            created_unix_ms,
            build_id: "sheepstation-test".to_string(),
            profile: "newworld-native-product-v0228".to_string(),
            rom_digest_sha256: hex64('a'),
            rom_version: "v02.28".to_string(),
            machine_form_factor: "desktop".to_string(),
            machine_capability: None,
            pvr: 0x000c_0000,
            graphics_adapter: None,
            graphics_capability_version: None,
            ram_size_bytes: 256 * 1024 * 1024,
            ram_page_size: 16384,
            ram_offset: 0,
            ram_layout: RamLayout {
                ram: RegionDescriptor {
                    filename: "ram.bin".to_string(),
                    size_bytes: 256 * 1024 * 1024,
                    payload_bytes: 256 * 1024 * 1024,
                    sha256: hex64('b'),
                },
                emu_lowmem: RegionDescriptor {
                    filename: "emu_lowmem.bin".to_string(),
                    size_bytes: 16384,
                    payload_bytes: 0x3000,
                    sha256: hex64('c'),
                },
                vram: VramDescriptor {
                    filename: "vram.bin".to_string(),
                    size_bytes: 1024 * 768 * 4,
                    sha256: hex64('d'),
                    width: 1024,
                    height: 768,
                    depth: 32,
                    bytes_per_row: 4096,
                },
                nvram: RegionDescriptor {
                    filename: "nvram.bin".to_string(),
                    size_bytes: 8192,
                    payload_bytes: 8192,
                    sha256: hex64('e'),
                },
                state: RegionDescriptor {
                    filename: "state.bin".to_string(),
                    size_bytes: 4096,
                    payload_bytes: 4096,
                    sha256: hex64('f'),
                },
            },
            disks,
            clock_policy: ClockPolicy {
                mode: "frozen".to_string(),
                ticks_16a: 1234,
                mac_time_20c: 3800000000,
                tb_raw: 987654321,
            },
            network: NetworkConfig {
                mac_address: "52:54:00:12:34:56".to_string(),
                mode: "slirp".to_string(),
            },
            snapshot_digest: hex64('1'),
        }
    }

    fn write_bundle(root: &Path, id: &str, manifest: &SnapshotManifest) -> PathBuf {
        let dir = root.join(id);
        fs::create_dir_all(dir.join("disks")).unwrap();
        let json = serde_json::to_string_pretty(manifest).unwrap();
        fs::write(dir.join(MANIFEST_FILENAME), json).unwrap();
        dir
    }

    #[test]
    fn manifest_round_trip_and_validation() {
        let manifest = sample_manifest(
            "11111111-2222-4333-8444-555555555555",
            1_733_800_000_000,
            vec![SnapshotDisk {
                role: "hd0".to_string(),
                path: "disks/hd0.img".to_string(),
                size_bytes: 4096,
                sha256: hex64('2'),
                read_only: false,
                mounted: true,
            }],
        );
        let json = serde_json::to_string(&manifest).unwrap();
        let parsed = parse_manifest_json(&json).unwrap();
        assert_eq!(parsed, manifest);

        let mut bad_ver = manifest.clone();
        bad_ver.format_version = 99;
        assert!(parse_manifest_json(&serde_json::to_string(&bad_ver).unwrap()).is_err());

        let mut bad_digest = manifest;
        bad_digest.snapshot_digest = "not-a-sha".to_string();
        assert!(parse_manifest_json(&serde_json::to_string(&bad_digest).unwrap()).is_err());
    }

    #[test]
    fn list_snapshots_sorts_newest_first_and_skips_invalid_entries() {
        let tmp = TempDir::new("list");
        let root = snapshots_root(tmp.path());
        fs::create_dir_all(&root).unwrap();

        let older = sample_manifest("uuid-1", 1_700_000_000_000, vec![]);
        let newer = sample_manifest("uuid-2", 1_750_000_000_000, vec![]);
        let middle = sample_manifest("uuid-3", 1_725_000_000_000, vec![]);

        write_bundle(&root, "snap-older", &older);
        write_bundle(&root, "snap-newer", &newer);
        write_bundle(&root, "snap-middle", &middle);
        set_snapshot_label(&root, "snap-newer", "Before Photoshop Install").unwrap();

        // Incomplete / hidden / stray entries must be ignored gracefully.
        fs::create_dir_all(root.join("snap-corrupt")).unwrap();
        fs::write(root.join("snap-corrupt").join(MANIFEST_FILENAME), "{bad").unwrap();
        fs::create_dir_all(root.join(".staging-tmp")).unwrap();
        fs::write(root.join("stray-file.txt"), b"x").unwrap();

        let listed = list_snapshots(&root).unwrap();
        let ids: Vec<&str> = listed.iter().map(|s| s.id.as_str()).collect();
        assert_eq!(ids, vec!["snap-newer", "snap-middle", "snap-older"]);
        assert_eq!(listed[0].name.as_deref(), Some("Before Photoshop Install"));
        assert_eq!(listed[1].name, None);
    }

    #[test]
    fn clone_file_cow_keeps_template_independent_and_refuses_overwrite() {
        let tmp = TempDir::new("cow");
        let src = tmp.path().join("golden.img");
        let dst = tmp.path().join("clone.img");
        fs::write(&src, b"GOLDEN-DISK-CONTENT-0123456789").unwrap();

        let method = clone_file_cow(&src, &dst).unwrap();
        #[cfg(target_os = "macos")]
        assert_eq!(method, CloneMethod::ApfsClonefile);
        #[cfg(not(target_os = "macos"))]
        assert_eq!(method, CloneMethod::ByteCopy);

        // Mutating the clone must never modify the golden template.
        fs::write(&dst, b"MUTATED-INSTANCE-DISK").unwrap();
        assert_eq!(fs::read(&src).unwrap(), b"GOLDEN-DISK-CONTENT-0123456789");
        assert_eq!(fs::read(&dst).unwrap(), b"MUTATED-INSTANCE-DISK");

        // Refusing to overwrite an existing destination is mandatory.
        let err = clone_file_cow(&src, &dst).unwrap_err();
        assert!(err.contains("overwrite"), "unexpected error: {}", err);
        assert_eq!(fs::read(&dst).unwrap(), b"MUTATED-INSTANCE-DISK");
    }

    #[test]
    fn clone_file_cow_falls_back_only_on_exdev_and_enotsup() {
        let tmp = TempDir::new("cow-fallback");
        let src = tmp.path().join("golden.img");
        fs::write(&src, b"payload").unwrap();

        let dst_exdev = tmp.path().join("exdev.img");
        let m1 = clone_file_cow_with(&src, &dst_exdev, |_, _| {
            Err(io::Error::from_raw_os_error(libc::EXDEV))
        })
        .unwrap();
        assert_eq!(m1, CloneMethod::ByteCopy);
        assert_eq!(fs::read(&dst_exdev).unwrap(), b"payload");

        let dst_enotsup = tmp.path().join("enotsup.img");
        let m2 = clone_file_cow_with(&src, &dst_enotsup, |_, _| {
            Err(io::Error::from_raw_os_error(libc::ENOTSUP))
        })
        .unwrap();
        assert_eq!(m2, CloneMethod::ByteCopy);
        assert_eq!(fs::read(&dst_enotsup).unwrap(), b"payload");

        // EACCES must NOT silently fall back.
        let dst_eacces = tmp.path().join("eacces.img");
        let err = clone_file_cow_with(&src, &dst_eacces, |_, _| {
            Err(io::Error::from_raw_os_error(libc::EACCES))
        })
        .unwrap_err();
        assert!(!dst_eacces.exists());
        assert!(err.contains("Could not clone"), "unexpected error: {}", err);
    }

    #[test]
    fn classic_restore_binds_launch_filename_before_creating_overlays() {
        let tmp = TempDir::new("classic-target");
        let volumes = tmp.path().join("volumes");
        fs::create_dir(&volumes).unwrap();
        let work = volumes.join("work.dsk");
        let library = volumes.join("library.dsk");
        let outside = tmp.path().join("work.dsk");
        for file in [&work, &library, &outside] {
            fs::write(file, b"live").unwrap();
        }
        let overlays = restore_overlays_dir(tmp.path());
        let root = snapshots_root(tmp.path());
        // SHA-256 of the filename bytes only. Moving the .sheepvm is safe.
        for (digest, expected, other) in [
            (
                "011cf06ce6d6d07853dfe491939ce27ca68d7ea1016109e805298029f04efa03",
                &work,
                &library,
            ),
            (
                "3c0662b14382c8d592a8efd5c1de9dc8b4f991dc3cd94f6db444b4df4d6fd0e1",
                &library,
                &work,
            ),
        ] {
            let path = format!("disks/hle_disk_0-{digest}.img");
            let disk = SnapshotDisk {
                role: "hle_disk_0".into(),
                path: path.clone(),
                size_bytes: 5,
                sha256: hex64('2'),
                read_only: false,
                mounted: true,
            };
            let manifest = sample_manifest("classic", 1_750_000_000_000, vec![disk]);
            let bundle = write_bundle(&root, digest, &manifest);
            fs::write(bundle.join(path), b"saved").unwrap();
            let prepare = |launch_disk: Option<&Path>| {
                prepare_restore_disk_overlays(
                    &bundle,
                    &overlays,
                    digest,
                    Some(ClassicRestoreTarget {
                        mac_dir: tmp.path(),
                        launch_disk,
                    }),
                )
            };
            for wrong in [None, Some(other.as_path()), Some(outside.as_path())] {
                assert!(prepare(wrong).unwrap_err().contains("hle_disk_0"));
                assert!(!overlays.exists());
            }
            let cloned = prepare(Some(expected)).unwrap();
            assert_eq!(cloned.len(), 1);
            assert_eq!(fs::read(&cloned[0].1).unwrap(), b"saved");
            assert_eq!(fs::read(other).unwrap(), b"live");
            assert_eq!(fs::read(expected).unwrap(), b"live");
            cleanup_created_overlays(&cloned);
            fs::remove_dir(&overlays).unwrap();
        }
    }

    #[test]
    fn unnamed_classic_restore_requires_unchanged_bytes_and_never_swaps() {
        use sha2::{Digest, Sha256};
        let tmp = TempDir::new("legacy-target");
        let volumes = tmp.path().join("volumes");
        fs::create_dir(&volumes).unwrap();
        let work = volumes.join("work.dsk");
        let overlays = restore_overlays_dir(tmp.path());
        let disk = SnapshotDisk {
            role: "hle_disk_0".into(),
            path: "disks/hle_disk_0.img".into(),
            size_bytes: 5,
            sha256: format!("{:x}", Sha256::digest(b"saved")),
            read_only: false,
            mounted: true,
        };
        let manifest = sample_manifest("legacy", 1_750_000_000_000, vec![disk]);
        let bundle = write_bundle(&snapshots_root(tmp.path()), "legacy", &manifest);
        fs::write(bundle.join("disks/hle_disk_0.img"), b"saved").unwrap();
        let prepare = || {
            prepare_restore_disk_overlays(
                &bundle,
                &overlays,
                "legacy",
                Some(ClassicRestoreTarget {
                    mac_dir: tmp.path(),
                    launch_disk: Some(&work),
                }),
            )
        };
        assert!(prepare().unwrap_err().contains("Reconnect"));
        #[cfg(unix)]
        {
            let outside = tmp.path().join("unmanaged.dsk");
            fs::write(&outside, b"saved").unwrap();
            std::os::unix::fs::symlink(&outside, &work).unwrap();
            assert!(prepare().unwrap_err().contains("Reconnect"));
            fs::remove_file(&work).unwrap();
        }
        for changed in [b"newer".as_slice(), b"longer"] {
            fs::write(&work, changed).unwrap();
            assert!(prepare().unwrap_err().contains("unchanged"));
            assert!(!overlays.exists());
        }
        fs::write(&work, b"saved").unwrap();
        assert!(prepare().unwrap().is_empty());
    }

    #[test]
    fn disks_changed_since_a_suspend_are_noticed() {
        use std::time::{Duration, UNIX_EPOCH};
        let tmp = TempDir::new("changed-since");
        let created = 1_750_000_000_000;
        let disk = |role: &str, read_only| SnapshotDisk {
            role: role.to_string(),
            path: format!("disks/{role}.img"),
            size_bytes: 4,
            sha256: hex64('2'),
            read_only,
            mounted: true,
        };
        let manifest = sample_manifest("uuid", created, vec![disk("ata0", false), disk("atapi0", true)]);
        let bundle = write_bundle(&snapshots_root(tmp.path()), "snap-1", &manifest);
        let live = tmp.path().join("system.dsk");
        let stamp = |path: &Path, offset_ms: i64| {
            fs::write(path, b"disk").unwrap();
            let at = UNIX_EPOCH + Duration::from_millis(created.saturating_add_signed(offset_ms));
            fs::File::options().write(true).open(path).unwrap().set_modified(at).unwrap();
        };
        let saved = bundle.join("disks/ata0.img");
        let changed = || {
            disks_changed_since(&bundle, |disk| (disk.role == "ata0").then(|| live.clone())).unwrap()
        };

        stamp(&saved, -4_000);
        stamp(&live, -4_000);
        assert!(!changed(), "a clone made by the suspend has the live disk's time");
        stamp(&live, 60_000);
        assert!(changed(), "files were added after the suspend");
        stamp(&live, -90_000);
        assert!(changed(), "an older snapshot was put back after the suspend");
        stamp(&saved, 500);
        assert!(!changed(), "a byte copy is stamped when it is made, after an unchanged disk");
        fs::remove_file(&saved).unwrap();
        assert!(changed(), "unknown means ask");
        assert!(!disks_changed_since(&bundle, |_| None).unwrap(), "nothing would be replaced");
    }

    #[test]
    fn prepare_restore_disk_overlays_clones_writable_and_preserves_readonly_optical() {
        let tmp = TempDir::new("overlays");
        let root = snapshots_root(tmp.path());
        let manifest = sample_manifest(
            "uuid-disks",
            1_750_000_000_000,
            vec![
                SnapshotDisk {
                    role: "hd0".to_string(),
                    path: "disks/hd0.img".to_string(),
                    size_bytes: 16,
                    sha256: hex64('2'),
                    read_only: false,
                    mounted: true,
                },
                SnapshotDisk {
                    role: "cd0".to_string(),
                    path: "disks/cd0.iso".to_string(),
                    size_bytes: 16,
                    sha256: hex64('3'),
                    read_only: true,
                    mounted: true,
                },
                SnapshotDisk {
                    role: "hd1".to_string(),
                    path: "disks/hd1.img".to_string(),
                    size_bytes: 16,
                    sha256: hex64('4'),
                    read_only: false,
                    mounted: false,
                },
            ],
        );
        let bundle = write_bundle(&root, "snap-1", &manifest);
        fs::write(bundle.join("disks/hd0.img"), b"golden-hd0-bytes").unwrap();
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            fs::set_permissions(bundle.join("disks/hd0.img"), fs::Permissions::from_mode(0o444))
                .unwrap();
        }
        fs::write(bundle.join("disks/cd0.iso"), b"readonly-cd-iso!").unwrap();

        let overlays_dir = restore_overlays_dir(tmp.path());
        let overlays_a = prepare_restore_disk_overlays(
            &bundle,
            &overlays_dir,
            "inst-a",
            Some(ClassicRestoreTarget {
                mac_dir: tmp.path(),
                launch_disk: None,
            }),
        )
        .unwrap();
        let overlays_b = prepare_restore_disk_overlays(&bundle, &overlays_dir, "inst-b", None).unwrap();

        assert_eq!(overlays_a.len(), 1);
        assert_eq!(overlays_a[0].0, "hd0");
        assert_eq!(overlays_b.len(), 1);
        assert_ne!(overlays_a[0].1, overlays_b[0].1);
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            assert_eq!(
                fs::symlink_metadata(bundle.join("disks/hd0.img"))
                    .unwrap()
                    .permissions()
                    .mode()
                    & 0o777,
                0o444
            );
            assert_ne!(
                fs::symlink_metadata(&overlays_a[0].1)
                    .unwrap()
                    .permissions()
                    .mode()
                    & 0o200,
                0
            );
        }

        // Mutating instance A never affects instance B or the golden snapshot bundle.
        fs::write(&overlays_a[0].1, b"mutated-inst-a!!").unwrap();
        assert_eq!(fs::read(&overlays_b[0].1).unwrap(), b"golden-hd0-bytes");
        assert_eq!(fs::read(bundle.join("disks/hd0.img")).unwrap(), b"golden-hd0-bytes");
        assert_eq!(fs::read(bundle.join("disks/cd0.iso")).unwrap(), b"readonly-cd-iso!");
    }

    #[test]
    fn path_traversal_ids_are_refused_and_delete_is_safe() {
        let tmp = TempDir::new("security");
        let root = snapshots_root(tmp.path());
        fs::create_dir_all(&root).unwrap();
        let sentinel = tmp.path().join("important.dsk");
        fs::write(&sentinel, b"must-survive").unwrap();

        for bad in ["", ".", "..", "../important.dsk", "a/b", "a\\b", "a\0b", ".hidden", "foo..bar"] {
            assert!(validate_snapshot_id(bad).is_err(), "should reject {:?}", bad);
            assert!(delete_snapshot(&root, bad).is_err(), "delete should reject {:?}", bad);
        }
        assert_eq!(fs::read(&sentinel).unwrap(), b"must-survive");

        // Valid snapshot deletes cleanly and removes label metadata.
        let manifest = sample_manifest("uuid-del", 1_750_000_000_000, vec![]);
        let bundle = write_bundle(&root, "snap-delete-me", &manifest);
        set_snapshot_label(&root, "snap-delete-me", "Temporary").unwrap();
        assert!(bundle.is_dir());

        delete_snapshot(&root, "snap-delete-me").unwrap();
        assert!(!bundle.exists());
        assert!(list_snapshots(&root).unwrap().is_empty());
        assert!(delete_snapshot(&root, "snap-delete-me").is_err());
    }

    #[test]
    fn disk_swap_guard_rolls_back_on_drop_and_persists_on_commit() {
        let tmp = TempDir::new("swap-guard");
        let mac_dir = tmp.path();
        let active = mac_dir.join("system.dsk");
        fs::write(&active, b"live-before-restore").unwrap();

        let overlays_dir = restore_overlays_dir(mac_dir);
        fs::create_dir_all(&overlays_dir).unwrap();
        let overlay = overlays_dir.join("inst-1-hd0.img");
        fs::write(&overlay, b"restored-from-snap").unwrap();

        // Dropping without commit must restore pre-restore disk and nvram-state byte-for-byte,
        // preserving file modes and cleaning up newly created .pending-* / previous.v1 files.
        let nvram_dir = mac_dir.join("nvram-state");
        fs::create_dir_all(&nvram_dir).unwrap();
        let nvram_state = nvram_dir.join("state.v1");
        fs::write(&nvram_state, b"live-nvram-before-restore").unwrap();
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            fs::set_permissions(&nvram_state, fs::Permissions::from_mode(0o600)).unwrap();
        }
        let stray_pending = nvram_dir.join(".pending-999-1");
        {
            let _guard = RestoredDiskSwapGuard::apply(
                mac_dir,
                overlays_dir.clone(),
                "inst-1",
                vec![("hd0".to_string(), overlay)],
                Some(active.to_str().unwrap()),
                None,
                &[],
                &[],
            )
            .unwrap();
            assert_eq!(fs::read(&active).unwrap(), b"restored-from-snap");
            fs::write(&nvram_state, b"mutated-nvram-during-failed-restore").unwrap();
            fs::write(&stray_pending, b"orphaned-pending-txn").unwrap();
        }
        assert_eq!(fs::read(&active).unwrap(), b"live-before-restore");
        assert_eq!(fs::read(&nvram_state).unwrap(), b"live-nvram-before-restore");
        assert!(!stray_pending.exists());
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            assert_eq!(fs::symlink_metadata(&nvram_state).unwrap().permissions().mode() & 0o777, 0o600);
        }

        // NewWorld Work Disk (`hle_disk_0`) resolves to writable_volumes without colliding with ata0 (`system.dsk`).
        fs::create_dir_all(&overlays_dir).unwrap();
        let work_disk = mac_dir.join("work.dsk");
        fs::write(&work_disk, b"live-work-disk").unwrap();
        let ata0_overlay = overlays_dir.join("inst-wd-ata0.img");
        let hle0_overlay = overlays_dir.join("inst-wd-hle0.img");
        fs::write(&ata0_overlay, b"snap-ata0").unwrap();
        fs::write(&hle0_overlay, b"snap-work").unwrap();
        {
            let _guard = RestoredDiskSwapGuard::apply(
                mac_dir,
                overlays_dir.clone(),
                "inst-wd",
                vec![
                    ("ata0".to_string(), ata0_overlay),
                    ("hle_disk_0".to_string(), hle0_overlay),
                ],
                Some(active.to_str().unwrap()),
                None,
                &[active.to_string_lossy().to_string()],
                &[work_disk.to_string_lossy().to_string()],
            )
            .unwrap();
            assert_eq!(fs::read(&active).unwrap(), b"snap-ata0");
            assert_eq!(fs::read(&work_disk).unwrap(), b"snap-work");
        }
        assert_eq!(fs::read(&active).unwrap(), b"live-before-restore");
        assert_eq!(fs::read(&work_disk).unwrap(), b"live-work-disk");

        // Unknown/unmapped writable roles must fail closed and leave active disk untouched.
        fs::create_dir_all(&overlays_dir).unwrap();
        let unknown_overlay = overlays_dir.join("inst-bad-usb.img");
        fs::write(&unknown_overlay, b"wrong-disk").unwrap();
        assert!(RestoredDiskSwapGuard::apply(
            mac_dir,
            overlays_dir.clone(),
            "inst-bad",
            vec![("usb_msd0".to_string(), unknown_overlay)],
            Some(active.to_str().unwrap()),
            None,
            &[],
            &[],
        )
        .is_err());
        assert_eq!(fs::read(&active).unwrap(), b"live-before-restore");

        // Committing keeps the restored disk and cleans up rollback backups.
        fs::create_dir_all(&overlays_dir).unwrap();
        let overlay2 = overlays_dir.join("inst-2-hd0.img");
        fs::write(&overlay2, b"restored-committed").unwrap();
        let guard = RestoredDiskSwapGuard::apply(
            mac_dir,
            overlays_dir.clone(),
            "inst-2",
            vec![("hd0".to_string(), overlay2)],
            Some(active.to_str().unwrap()),
            None,
            &[],
            &[],
        )
        .unwrap();
        guard.commit();
        assert_eq!(fs::read(&active).unwrap(), b"restored-committed");
        assert!(!overlays_dir.exists());
    }

    #[cfg(unix)]
    #[test]
    fn restore_refuses_symlinks_in_bundle_and_active_target() {
        use std::os::unix::fs::symlink;
        let tmp = TempDir::new("symlink-refuse");
        let root = snapshots_root(tmp.path());
        fs::create_dir_all(&root).unwrap();
        let outside = tmp.path().join("outside-secret.img");
        fs::write(&outside, b"secret-bytes").unwrap();

        let disk_entry = SnapshotDisk {
            role: "ata0".to_string(),
            path: "disks/ata0.img".to_string(),
            size_bytes: 12,
            sha256: "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855".to_string(),
            read_only: false,
            mounted: true,
        };
        let manifest = sample_manifest("uuid-sym", 1_750_000_000_000, vec![disk_entry]);
        let bundle = write_bundle(&root, "snap-symlink", &manifest);
        fs::create_dir_all(bundle.join("disks")).unwrap();
        symlink(&outside, bundle.join("disks/ata0.img")).unwrap();

        let overlays_dir = restore_overlays_dir(tmp.path());
        assert!(prepare_restore_disk_overlays(&bundle, &overlays_dir, "inst-sym", None).is_err());

        // Also refuse overwriting a symlink active target in RestoredDiskSwapGuard.
        fs::create_dir_all(&overlays_dir).unwrap();
        let real_overlay = overlays_dir.join("inst-sym-ata0.img");
        fs::write(&real_overlay, b"overlay").unwrap();
        let symlink_target = tmp.path().join("system.dsk");
        symlink(&outside, &symlink_target).unwrap();
        assert!(RestoredDiskSwapGuard::apply(
            tmp.path(),
            overlays_dir,
            "inst-sym",
            vec![("ata0".to_string(), real_overlay)],
            Some(symlink_target.to_str().unwrap()),
            None,
            &[],
            &[],
        )
        .is_err());
        assert_eq!(fs::read(&outside).unwrap(), b"secret-bytes");
    }

    #[test]
    fn mac_override_validation_accepts_hex_and_rejects_malformed() {
        assert_eq!(normalize_mac_override(None).unwrap(), None);
        assert_eq!(normalize_mac_override(Some("   ")).unwrap(), None);
        assert_eq!(
            normalize_mac_override(Some("52:54:00:AB:CD:ef")).unwrap(),
            Some("52:54:00:ab:cd:ef".to_string())
        );
        assert!(normalize_mac_override(Some("52:54:00:12:34")).is_err());
        assert!(normalize_mac_override(Some("ZZ:54:00:12:34:56")).is_err());
        assert!(normalize_mac_override(Some("52-54-00-12-34-56")).is_err());
    }

    #[test]
    fn prune_other_suspended_snapshots_keeps_one_or_zero_and_preserves_regular_snapshots() {
        let tmp = TempDir::new("prune-suspended");
        let root = snapshots_root(tmp.path());
        fs::create_dir_all(&root).unwrap();

        let m1 = sample_manifest("u1", 1_750_000_000_001, vec![]);
        let m2 = sample_manifest("u2", 1_750_000_000_002, vec![]);
        let m3 = sample_manifest("u3", 1_750_000_000_003, vec![]);
        let m4 = sample_manifest("u4", 1_750_000_000_004, vec![]);

        write_bundle(&root, "snap-regular", &m1);
        set_snapshot_label(&root, "snap-regular", "Golden").unwrap();

        write_bundle(&root, "snap-unnamed", &m2);

        write_bundle(&root, "snap-susp-old", &m3);
        set_snapshot_label(&root, "snap-susp-old", SUSPENDED_SNAPSHOT_NAME).unwrap();

        write_bundle(&root, "snap-susp-new", &m4);
        set_snapshot_label(&root, "snap-susp-new", SUSPENDED_SNAPSHOT_NAME).unwrap();

        assert_eq!(prune_other_suspended_snapshots(&root, Some("snap-susp-new")), 1);
        let remaining = list_snapshots(&root).unwrap();
        let ids: Vec<&str> = remaining.iter().map(|s| s.id.as_str()).collect();
        assert_eq!(ids, vec!["snap-susp-new", "snap-unnamed", "snap-regular"]);
        assert!(is_suspended_snapshot(&remaining[0]));
        assert!(!is_suspended_snapshot(&remaining[1]));
        assert!(!is_suspended_snapshot(&remaining[2]));

        assert_eq!(prune_other_suspended_snapshots(&root, None), 1);
        let after_resume = list_snapshots(&root).unwrap();
        let ids_after: Vec<&str> = after_resume.iter().map(|s| s.id.as_str()).collect();
        assert_eq!(ids_after, vec!["snap-unnamed", "snap-regular"]);
        assert!(!has_suspended_snapshot(&root).unwrap());
    }

    #[test]
    fn snapshot_graphics_adapter_and_capability_compat_with_legacy_v1_fixture() {
        let fixture_path = crate::test_support::repo_root()
            .join("SheepShaver/tools/fixtures/formats/snapshot-manifest-v1.json");
        let raw_fixture = fs::read_to_string(&fixture_path).unwrap();
        let legacy = parse_manifest_json(&raw_fixture).unwrap();
        assert_eq!(legacy.format_version, SNAPSHOT_FORMAT_VERSION);
        assert_eq!(legacy.graphics_adapter, None);
        assert_eq!(legacy.graphics_capability_version, None);

        // Legacy v1 manifests pass on Default and Rage128, and are refused on SheepStation Display.
        assert!(verify_manifest_graphics_compat(&legacy, crate::vm::GraphicsAdapter::Default).is_ok());
        assert!(verify_manifest_graphics_compat(&legacy, crate::vm::GraphicsAdapter::Rage128).is_ok());
        let legacy_on_ss =
            verify_manifest_graphics_compat(&legacy, crate::vm::GraphicsAdapter::Sheepstation)
                .unwrap_err();
        assert!(
            legacy_on_ss.contains("Graphics adapter mismatch"),
            "{legacy_on_ss}"
        );

        // SheepStation Display snapshot records adapter + capability version 1.
        let mut ss_manifest = sample_manifest("uuid-ss", 1_750_000_000_100, vec![]);
        ss_manifest.graphics_adapter = Some("sheepstation".to_string());
        ss_manifest.graphics_capability_version = Some(SHEEPSTATION_DISPLAY_CAPABILITY_VERSION);
        let encoded = serde_json::to_string(&ss_manifest).unwrap();
        let decoded = parse_manifest_json(&encoded).unwrap();
        assert_eq!(decoded, ss_manifest);

        assert!(
            verify_manifest_graphics_compat(&decoded, crate::vm::GraphicsAdapter::Sheepstation)
                .is_ok()
        );
        for other in [
            crate::vm::GraphicsAdapter::Default,
            crate::vm::GraphicsAdapter::Rage128,
            crate::vm::GraphicsAdapter::R100,
        ] {
            let err = verify_manifest_graphics_compat(&decoded, other).unwrap_err();
            assert!(err.contains("Graphics adapter mismatch"), "{err}");
        }

        // Missing or mismatched capability version on SheepStation Display is refused.
        let mut missing_cap = ss_manifest.clone();
        missing_cap.graphics_capability_version = None;
        assert!(
            verify_manifest_graphics_compat(&missing_cap, crate::vm::GraphicsAdapter::Sheepstation)
                .unwrap_err()
                .contains("capability version mismatch")
        );

        let mut future_cap = ss_manifest;
        future_cap.graphics_capability_version = Some(2);
        assert!(
            verify_manifest_graphics_compat(&future_cap, crate::vm::GraphicsAdapter::Sheepstation)
                .unwrap_err()
                .contains("capability version mismatch")
        );

        // Setting capability version without graphics_adapter is rejected at parse time.
        let mut orphan_cap = legacy.clone();
        orphan_cap.graphics_capability_version = Some(1);
        assert!(parse_manifest_json(&serde_json::to_string(&orphan_cap).unwrap()).is_err());
    }

    #[test]
    fn snapshot_machine_capability_compat_preserves_legacy_v1_as_faithful() {
        let fixture_path = crate::test_support::repo_root()
            .join("SheepShaver/tools/fixtures/formats/snapshot-manifest-v1.json");
        let raw_fixture = fs::read_to_string(&fixture_path).unwrap();
        let legacy = parse_manifest_json(&raw_fixture).unwrap();
        assert_eq!(legacy.machine_capability, None);

        // Legacy v1 manifests pass on faithful and refuse enhanced.
        assert!(verify_manifest_capability_compat(&legacy, "faithful").is_ok());
        let err = verify_manifest_capability_compat(&legacy, "enhanced").unwrap_err();
        assert!(err.contains("Machine capability mismatch"), "{err}");

        // Enhanced snapshot records machine_capability="enhanced" and carries through summary.
        let mut enh = sample_manifest("uuid-enh", 1_750_000_000_200, vec![]);
        enh.machine_capability = Some("enhanced".to_string());
        let decoded = parse_manifest_json(&serde_json::to_string(&enh).unwrap()).unwrap();
        assert_eq!(decoded, enh);
        let summary = summary_from_manifest("snap-enh", Path::new("/tmp/snap-enh"), &decoded, None);
        assert_eq!(summary.machine_capability.as_deref(), Some("enhanced"));

        assert!(verify_manifest_capability_compat(&decoded, "enhanced").is_ok());
        let err = verify_manifest_capability_compat(&decoded, "faithful").unwrap_err();
        assert!(err.contains("Machine capability mismatch"), "{err}");

        // Malformed or explicitly null machine_capability in manifest JSON fails closed on parse
        // (matching C++ ParseManifestJson RequireString parity).
        let mut bad_json: serde_json::Value = serde_json::from_str(&raw_fixture).unwrap();
        for bad_val in [
            serde_json::json!("bogus"),
            serde_json::json!(""),
            serde_json::Value::Null,
            serde_json::json!(1),
        ] {
            bad_json["machine_capability"] = bad_val;
            assert!(
                parse_manifest_json(&bad_json.to_string()).is_err(),
                "must reject machine_capability={}",
                bad_json["machine_capability"]
            );
        }
    }

    #[test]
    fn atapi0_retention_survives_app_update_and_gc_cleans_unreferenced() {
        use sha2::{Digest, Sha256};

        let tmp = TempDir::new("atapi0-retain");
        let mac_dir = tmp.path().join("test.sheepvm");
        let root = snapshots_root(&mac_dir);
        fs::create_dir_all(&root).unwrap();

        let bundled_cd_v1 = tmp.path().join("app-v1/SheepStation.img");
        fs::create_dir_all(bundled_cd_v1.parent().unwrap()).unwrap();
        let bytes_v1 = b"UNIFIED-SHEEPSTATION-CD-V1-BYTES".to_vec();
        fs::write(&bundled_cd_v1, &bytes_v1).unwrap();
        let sha_v1 = format!("{:x}", Sha256::digest(&bytes_v1));

        let cd_v2 = tmp.path().join("app-v2/SheepStation.img");
        fs::create_dir_all(cd_v2.parent().unwrap()).unwrap();
        let bytes_v2 = b"UNIFIED-SHEEPSTATION-CD-V2-UPDATED".to_vec();
        fs::write(&cd_v2, &bytes_v2).unwrap();
        let sha_v2 = format!("{:x}", Sha256::digest(&bytes_v2));

        let atapi_disk = SnapshotDisk {
            role: "atapi0".to_string(),
            path: bundled_cd_v1.to_string_lossy().into_owned(),
            size_bytes: bytes_v1.len() as u64,
            sha256: sha_v1.clone(),
            read_only: true,
            mounted: true,
        };
        let m1 = sample_manifest("u1", 1_750_000_000_001, vec![atapi_disk.clone()]);
        let m2 = sample_manifest("u2", 1_750_000_000_002, vec![atapi_disk.clone()]);
        write_bundle(&root, "snap-1", &m1);
        write_bundle(&root, "snap-2", &m2);
        set_snapshot_label(&root, "snap-1", SUSPENDED_SNAPSHOT_NAME).unwrap();

        let retained_path = retain_snapshot_optical(&mac_dir, &m1).unwrap().unwrap();
        assert_eq!(retained_path, snapshot_optical_path(&mac_dir, &sha_v1).unwrap());
        assert_eq!(fs::read(&retained_path).unwrap(), bytes_v1);
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            let meta = fs::symlink_metadata(&retained_path).unwrap();
            assert!(!meta.file_type().is_symlink());
            assert_eq!(meta.permissions().mode() & 0o777, 0o444);
        }

        // Simulate SheepStation app update: v1 bundled CD replaced by v2 with different SHA-256.
        fs::write(&bundled_cd_v1, &bytes_v2).unwrap();
        let resolved = resolve_snapshot_atapi0_image(&mac_dir, &m1, Some(&cd_v2))
            .unwrap()
            .unwrap();
        assert_eq!(resolved, retained_path);

        // Pruning snap-1 while keeping snap-2 (or active_optical) keeps sha_v1 retained.
        assert_eq!(
            prune_other_suspended_snapshots_preserving_optical(&root, None, Some(&retained_path)),
            1
        );
        assert!(retained_path.is_file());

        // Deleting snap-2 while active_optical is None removes the unreferenced retained file.
        delete_snapshot(&root, "snap-2").unwrap();
        assert!(!retained_path.exists());

        // Without retained copy, resolving against updated v2 path fails cleanly pre-launch.
        let err = resolve_snapshot_atapi0_image(&mac_dir, &m1, Some(&cd_v2)).unwrap_err();
        assert!(err.contains("atapi0") && err.contains(&sha_v1[..12]), "{err}");

        // Legacy fallback succeeds only when sd.path or fallback matches exact SHA-256.
        let legacy_cd = tmp.path().join("legacy/cd.img");
        fs::create_dir_all(legacy_cd.parent().unwrap()).unwrap();
        fs::write(&legacy_cd, &bytes_v2).unwrap();
        let m_legacy = sample_manifest(
            "u-legacy",
            1_750_000_000_003,
            vec![SnapshotDisk {
                role: "atapi0".to_string(),
                path: legacy_cd.to_string_lossy().into_owned(),
                size_bytes: bytes_v2.len() as u64,
                sha256: sha_v2,
                read_only: true,
                mounted: true,
            }],
        );
        assert_eq!(
            resolve_snapshot_atapi0_image(&mac_dir, &m_legacy, None)
                .unwrap()
                .unwrap(),
            legacy_cd
        );
    }

    #[test]
    fn classic_restore_target_rejects_readonly_hle_disk() {
        let tmp = TempDir::new("classic-ro-refuse");
        let volumes = tmp.path().join("volumes");
        fs::create_dir(&volumes).unwrap();
        let work = volumes.join("work.dsk");
        fs::write(&work, b"work").unwrap();
        let overlays = restore_overlays_dir(tmp.path());
        let root = snapshots_root(tmp.path());

        let disk = SnapshotDisk {
            role: "hle_disk_0".into(),
            path: "/tmp/SheepStation.img".into(),
            size_bytes: 16,
            sha256: hex64('4'),
            read_only: true,
            mounted: true,
        };
        let manifest = sample_manifest("classic-ro", 1_750_000_000_000, vec![disk]);
        let bundle = write_bundle(&root, "snap-ro-hle", &manifest);

        let err = prepare_restore_disk_overlays(
            &bundle,
            &overlays,
            "inst-ro",
            Some(ClassicRestoreTarget {
                mac_dir: tmp.path(),
                launch_disk: Some(&work),
            }),
        )
        .unwrap_err();
        assert!(err.contains("hle_disk_0") && err.contains("read-only"), "{err}");
        assert!(!overlays.exists());
    }
}
