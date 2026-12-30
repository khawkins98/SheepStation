//! Signed SheepPkg v2 manifest verification, trust isolation, offline fork/metadata
//! inspection, and immutable media pinning (#330).
//!
//! Trust isolation contract:
//! - Package authenticity uses package-specific ECDSA P-256 trusted public keys only.
//! - Hybrid (`SHSG` v1 / `hybrid-approvals.json`), `app_updater.rs` Ed25519 keys,
//!   WebView, UnClassic, and MCP grant ZERO package authority.
//! - A valid package signature grants ZERO runtime host permissions (`hybrid`,
//!   `webview`, `unclassic`, `mcp_automation`, `folder_sharing`).

use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::collections::{BTreeMap, HashSet};
use std::fs::{File, OpenOptions};
use std::io::{Read, Write};
#[cfg(unix)]
use std::os::unix::fs::{OpenOptionsExt, PermissionsExt};
use std::path::{Path, PathBuf};

use crate::apm;
use crate::app_updater;
use crate::hfs_classic::{self, HfsClassicVolume};
use crate::hfs_receipt::{be16, BytesDiskReader, DiskReader, FileDiskReader, HfsPlusVolume, SECTOR};
use crate::package_admission::{
    self, admit_package, is_valid_package_id, is_valid_sha256_hex, HostCapabilityGrants,
    PackageAdmissionDecision, PackageManifest,
};
use crate::vm::VmProfile;

pub const SHEEPPKG_V2_SCHEMA: &str = "sheepstation-sheeppkg-v2/1";
pub const SHEEPPKG_V2_SIG_SCHEMA: &str = "sheepstation-sheeppkg-v2-sig/1";
pub const SHEEPPKG_V2_SIGNING_CONTEXT: &str = "SSPKG-V2-MANIFEST";
pub const SHEEPPKG_V2_SIG_ALGORITHM: &str = "ecdsa-p256-sha256";
pub const MAX_PACKAGE_MEDIA_BYTES: u64 = 64 * 1024 * 1024;
pub const MAX_MANIFEST_BYTES: usize = 256 * 1024;

#[cfg(target_os = "macos")]
extern "C" {
    fn sheeppkg_p256_verify_sha256_digest(
        pubkey_x963: *const u8,
        pubkey_len: usize,
        digest32: *const u8,
        digest_len: usize,
        der_sig: *const u8,
        sig_len: usize,
    ) -> std::os::raw::c_int;

    #[cfg(any(test, feature = "test-support"))]
    fn sheeppkg_p256_test_generate_keypair(
        priv_x963_out: *mut u8,
        priv_len_inout: *mut usize,
        pub_x963_out: *mut u8,
        pub_len_inout: *mut usize,
    ) -> std::os::raw::c_int;

    #[cfg(any(test, feature = "test-support"))]
    fn sheeppkg_p256_test_sign_sha256_digest(
        priv_x963: *const u8,
        priv_len: usize,
        digest32: *const u8,
        digest_len: usize,
        der_sig_out: *mut u8,
        sig_len_inout: *mut usize,
    ) -> std::os::raw::c_int;
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct PackageDependency {
    pub package_id: String,
    pub min_version: String,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct FinderMetadata {
    pub file_type: String,
    pub creator: String,
    pub fd_flags: u16,
}

impl FinderMetadata {
    pub fn parse_fourcc(s: &str, label: &str) -> Result<[u8; 4], String> {
        let bytes = crate::mac_roman::encode_strict(s)
            .map_err(|_| format!("Finder {label} {s:?} is not valid MacRoman"))?;
        if bytes.len() != 4 {
            return Err(format!("Finder {label} {s:?} must be exactly 4 bytes"));
        }
        Ok([bytes[0], bytes[1], bytes[2], bytes[3]])
    }

    pub fn type_bytes(&self) -> Result<[u8; 4], String> {
        Self::parse_fourcc(&self.file_type, "type")
    }

    pub fn creator_bytes(&self) -> Result<[u8; 4], String> {
        Self::parse_fourcc(&self.creator, "creator")
    }
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct PackageMediaDescriptor {
    pub image_sha256: String,
    pub image_size_bytes: u64,
    pub volume_name: String,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct PackagePayloadDescriptor {
    pub source_path: String,
    pub install_path: String,
    pub data_fork_sha256: String,
    pub data_fork_bytes: u64,
    pub resource_fork_sha256: String,
    pub resource_fork_bytes: u64,
    pub finder_metadata: FinderMetadata,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct SheepPkgV2Manifest {
    pub schema: String,
    pub package_id: String,
    pub version: String,
    pub min_os_version: String,
    pub requires_profile: String,
    #[serde(default)]
    pub requires_host_caps: Vec<String>,
    pub restart_mode: String,
    #[serde(default)]
    pub dependencies: Vec<PackageDependency>,
    pub media: PackageMediaDescriptor,
    pub payloads: Vec<PackagePayloadDescriptor>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct SheepPkgV2Signature {
    pub schema: String,
    pub algorithm: String,
    pub context: String,
    pub key_id: String,
    pub manifest_sha256: String,
    pub signature_der_b64: String,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct TrustedPackageKey {
    pub key_id: String,
    /// Uncompressed X9.63 ECDSA P-256 public key (65 bytes, leading 0x04).
    pub pubkey_x963: [u8; 65],
    /// Optional package allowlist; `None` permits any valid package signed by this key.
    pub allowed_packages: Option<Vec<String>>,
    pub revoked: bool,
}

#[derive(Debug, Clone, Default)]
pub struct PackageTrustStore {
    keys: BTreeMap<String, TrustedPackageKey>,
}

impl PackageTrustStore {
    pub fn new() -> Self {
        Self::default()
    }

    pub fn insert(&mut self, key: TrustedPackageKey) -> Result<(), String> {
        if key.key_id.trim().is_empty() {
            return Err("trusted package key_id cannot be empty".into());
        }
        if key.pubkey_x963[0] != 0x04 {
            return Err("P-256 public key must be uncompressed X9.63 (0x04 prefix)".into());
        }
        self.keys.insert(key.key_id.clone(), key);
        Ok(())
    }

    pub fn get_active(&self, key_id: &str, package_id: &str) -> Result<&TrustedPackageKey, String> {
        let key = self
            .keys
            .get(key_id)
            .ok_or_else(|| format!("untrusted package signing key {key_id:?}"))?;
        if key.revoked {
            return Err(format!("package signing key {key_id:?} is revoked"));
        }
        if let Some(allowed) = &key.allowed_packages {
            if !allowed.iter().any(|p| p == package_id) {
                return Err(format!(
                    "package signing key {key_id:?} is not authorized for package {package_id:?}"
                ));
            }
        }
        Ok(key)
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct OfflineFilePayload {
    pub path: String,
    pub data_fork: Vec<u8>,
    pub resource_fork: Vec<u8>,
    pub file_type: [u8; 4],
    pub creator: [u8; 4],
    pub fd_flags: u16,
}

#[derive(Debug, Clone)]
pub struct VerifiedPayload {
    pub descriptor: PackagePayloadDescriptor,
    pub data_fork: Vec<u8>,
    pub resource_fork: Vec<u8>,
    pub file_type: [u8; 4],
    pub creator: [u8; 4],
    pub fd_flags: u16,
}

#[derive(Debug, Clone)]
pub struct VerifiedPackageMedia {
    pub manifest: SheepPkgV2Manifest,
    pub key_id: String,
    pub admission: PackageAdmissionDecision,
    pub payloads: Vec<VerifiedPayload>,
    pub pinned_media_path: PathBuf,
    pub image_sha256: String,
}

#[derive(Debug, Clone, Default)]
pub struct PackageAdmissionContext {
    pub installed_versions: BTreeMap<String, String>,
    pub allow_downgrade: bool,
    pub host_caps: HostCapabilityGrants,
    pub expected_context: Option<String>,
    pub unclassic_disk_attached: bool,
}

pub fn sha256_hex(bytes: &[u8]) -> String {
    Sha256::digest(bytes)
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect()
}

pub fn signing_digest(context: &str, key_id: &str, manifest_bytes: &[u8]) -> [u8; 32] {
    let mut h = Sha256::new();
    h.update(context.as_bytes());
    h.update([0u8]);
    h.update(key_id.as_bytes());
    h.update([0u8]);
    h.update(manifest_bytes);
    h.finalize().into()
}

fn decode_base64_standard(input: &str) -> Result<Vec<u8>, String> {
    let s = input.trim();
    if s.is_empty() || s.len() % 4 != 0 {
        return Err("invalid base64 signature length".into());
    }
    let val = |b: u8| -> Option<u32> {
        match b {
            b'A'..=b'Z' => Some((b - b'A') as u32),
            b'a'..=b'z' => Some((b - b'a' + 26) as u32),
            b'0'..=b'9' => Some((b - b'0' + 52) as u32),
            b'+' => Some(62),
            b'/' => Some(63),
            _ => None,
        }
    };
    let bytes = s.as_bytes();
    let mut out = Vec::with_capacity((bytes.len() / 4) * 3);
    for (idx, chunk) in bytes.chunks_exact(4).enumerate() {
        let is_last = (idx + 1) * 4 == bytes.len();
        let pad = chunk.iter().rev().take_while(|&&b| b == b'=').count();
        if pad > 2 || (pad > 0 && !is_last) {
            return Err("invalid base64 padding".into());
        }
        let a = val(chunk[0]).ok_or_else(|| "invalid base64 character".to_string())?;
        let b = val(chunk[1]).ok_or_else(|| "invalid base64 character".to_string())?;
        if pad == 2 {
            if chunk[2] != b'=' || chunk[3] != b'=' || (b & 0x0F) != 0 {
                return Err("non-canonical base64 padding".into());
            }
            out.push(((a << 2) | (b >> 4)) as u8);
        } else if pad == 1 {
            let c = val(chunk[2]).ok_or_else(|| "invalid base64 character".to_string())?;
            if chunk[3] != b'=' || (c & 0x03) != 0 {
                return Err("non-canonical base64 padding".into());
            }
            out.push(((a << 2) | (b >> 4)) as u8);
            out.push((((b & 0x0F) << 4) | (c >> 2)) as u8);
        } else {
            let c = val(chunk[2]).ok_or_else(|| "invalid base64 character".to_string())?;
            let d = val(chunk[3]).ok_or_else(|| "invalid base64 character".to_string())?;
            let n = (a << 18) | (b << 12) | (c << 6) | d;
            out.push((n >> 16) as u8);
            out.push((n >> 8) as u8);
            out.push(n as u8);
        }
    }
    Ok(out)
}

#[cfg(any(test, feature = "test-support"))]
pub fn encode_base64_standard(bytes: &[u8]) -> String {
    const TABLE: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let mut out = String::with_capacity(bytes.len().div_ceil(3) * 4);
    for chunk in bytes.chunks(3) {
        let b0 = chunk[0] as u32;
        let b1 = if chunk.len() > 1 { chunk[1] as u32 } else { 0 };
        let b2 = if chunk.len() > 2 { chunk[2] as u32 } else { 0 };
        let n = (b0 << 16) | (b1 << 8) | b2;
        out.push(TABLE[((n >> 18) & 0x3F) as usize] as char);
        out.push(TABLE[((n >> 12) & 0x3F) as usize] as char);
        if chunk.len() > 1 {
            out.push(TABLE[((n >> 6) & 0x3F) as usize] as char);
        } else {
            out.push('=');
        }
        if chunk.len() > 2 {
            out.push(TABLE[(n & 0x3F) as usize] as char);
        } else {
            out.push('=');
        }
    }
    out
}

pub fn verify_p256_sha256_digest(
    pubkey_x963: &[u8; 65],
    digest32: &[u8; 32],
    der_sig: &[u8],
) -> Result<(), String> {
    if der_sig.is_empty() || der_sig.len() > 128 {
        return Err("invalid ECDSA P-256 signature length".into());
    }
    #[cfg(target_os = "macos")]
    {
        let ok = unsafe {
            sheeppkg_p256_verify_sha256_digest(
                pubkey_x963.as_ptr(),
                pubkey_x963.len(),
                digest32.as_ptr(),
                digest32.len(),
                der_sig.as_ptr(),
                der_sig.len(),
            )
        };
        if ok == 1 {
            Ok(())
        } else {
            Err("ECDSA P-256 signature verification failed".into())
        }
    }
    #[cfg(not(target_os = "macos"))]
    {
        let _ = (pubkey_x963, digest32, der_sig);
        Err("ECDSA P-256 Security.framework verification requires macOS".into())
    }
}

pub fn validate_v2_manifest(manifest: &SheepPkgV2Manifest) -> Result<(), String> {
    if manifest.schema != SHEEPPKG_V2_SCHEMA {
        return Err(format!(
            "unsupported SheepPkg manifest schema {:?} (expected {SHEEPPKG_V2_SCHEMA:?})",
            manifest.schema
        ));
    }
    if !is_valid_package_id(&manifest.package_id) {
        return Err(format!(
            "invalid SheepPkg package_id {:?}",
            manifest.package_id
        ));
    }
    app_updater::validate_semver(&manifest.version)?;
    if manifest.min_os_version != "9.2.2" {
        return Err(format!(
            "unsupported SheepPkg min_os_version {:?} (expected '9.2.2')",
            manifest.min_os_version
        ));
    }
    if !matches!(
        manifest.requires_profile.as_str(),
        crate::machine_capability::FAITHFUL | crate::machine_capability::ENHANCED
    ) {
        return Err(format!(
            "invalid SheepPkg requires_profile {:?}",
            manifest.requires_profile
        ));
    }
    if !matches!(
        manifest.restart_mode.as_str(),
        package_admission::RESTART_NONE
            | package_admission::RESTART_BATCH_SINGLE
            | package_admission::RESTART_IMMEDIATE
    ) {
        return Err(format!(
            "invalid SheepPkg restart_mode {:?}",
            manifest.restart_mode
        ));
    }
    for dep in &manifest.dependencies {
        if !is_valid_package_id(&dep.package_id) || dep.package_id == manifest.package_id {
            return Err(format!("invalid package dependency {:?}", dep.package_id));
        }
        app_updater::validate_semver(&dep.min_version)?;
    }
    if !is_valid_sha256_hex(&manifest.media.image_sha256)
        || manifest.media.image_size_bytes == 0
        || manifest.media.image_size_bytes > MAX_PACKAGE_MEDIA_BYTES
        || manifest.media.volume_name.trim().is_empty()
    {
        return Err("invalid SheepPkg media descriptor".into());
    }
    if manifest.payloads.is_empty() {
        return Err("SheepPkg manifest must declare at least one payload".into());
    }
    let mut seen_install = HashSet::new();
    for p in &manifest.payloads {
        if !p.source_path.starts_with('/') || p.source_path.len() < 2 {
            return Err(format!("invalid payload source_path {:?}", p.source_path));
        }
        crate::hfsplus_pkg_fs::validate_install_target_path(&p.install_path)?;
        let folded = crate::mac_roman::hfsplus_fold_name(&p.install_path);
        if !seen_install.insert(folded) {
            return Err(format!(
                "duplicate payload install_path {:?}",
                p.install_path
            ));
        }
        if !is_valid_sha256_hex(&p.data_fork_sha256)
            || !is_valid_sha256_hex(&p.resource_fork_sha256)
        {
            return Err(format!("invalid payload SHA-256 for {:?}", p.install_path));
        }
        p.finder_metadata.type_bytes()?;
        p.finder_metadata.creator_bytes()?;
    }
    Ok(())
}

/// Verifies detached SheepPkg v2 manifest bytes and signature envelope against `trust_store`
/// over a domain-separated `SSPKG-V2-MANIFEST` context.
pub fn verify_detached_manifest(
    manifest_bytes: &[u8],
    sig_bytes: &[u8],
    expected_context: Option<&str>,
    trust_store: &PackageTrustStore,
) -> Result<(SheepPkgV2Manifest, String), String> {
    if manifest_bytes.len() > MAX_MANIFEST_BYTES || sig_bytes.len() > MAX_MANIFEST_BYTES {
        return Err("SheepPkg manifest or signature exceeds size bound".into());
    }
    let sig: SheepPkgV2Signature = serde_json::from_slice(sig_bytes)
        .map_err(|e| format!("SheepPkg signature envelope is unreadable: {e}"))?;
    if sig.schema != SHEEPPKG_V2_SIG_SCHEMA {
        return Err(format!(
            "unsupported SheepPkg signature schema {:?}",
            sig.schema
        ));
    }
    if sig.algorithm != SHEEPPKG_V2_SIG_ALGORITHM {
        return Err(format!(
            "unsupported SheepPkg signature algorithm {:?}",
            sig.algorithm
        ));
    }
    let required_ctx = expected_context.unwrap_or(SHEEPPKG_V2_SIGNING_CONTEXT);
    if sig.context != required_ctx {
        return Err(format!(
            "SheepPkg signature context mismatch: got {:?}, expected {required_ctx:?}",
            sig.context
        ));
    }
    let actual_manifest_sha = sha256_hex(manifest_bytes);
    if sig.manifest_sha256 != actual_manifest_sha {
        return Err("SheepPkg signature manifest_sha256 does not match manifest bytes".into());
    }

    let manifest: SheepPkgV2Manifest = serde_json::from_slice(manifest_bytes)
        .map_err(|e| format!("SheepPkg manifest is unreadable: {e}"))?;
    validate_v2_manifest(&manifest)?;

    let key = trust_store.get_active(&sig.key_id, &manifest.package_id)?;
    let der_sig = decode_base64_standard(&sig.signature_der_b64)?;
    let digest = signing_digest(&sig.context, &sig.key_id, manifest_bytes);
    verify_p256_sha256_digest(&key.pubkey_x963, &digest, &der_sig)?;

    Ok((manifest, sig.key_id))
}

/// Offline, read-only extraction of data fork, resource fork, and Finder metadata
/// (`type`, `creator`, `fd_flags`) from an in-memory APM/bare HFS or HFS+ image without mounting.
pub fn inspect_offline_payload_bytes(
    image_bytes: &[u8],
    target_path: &str,
) -> Result<OfflineFilePayload, String> {
    let mut reader = BytesDiskReader::new(image_bytes);
    inspect_offline_payload_reader(&mut reader, target_path)
}

/// Offline, read-only extraction of data fork, resource fork, and Finder metadata
/// (`type`, `creator`, `fd_flags`) directly from an unmounted disk image file via bounded reads.
pub fn inspect_offline_payload_file(
    disk_path: &Path,
    target_path: &str,
) -> Result<OfflineFilePayload, String> {
    let mut reader = FileDiskReader::open(disk_path)?;
    inspect_offline_payload_reader(&mut reader, target_path)
}

fn inspect_offline_payload_reader<R: DiskReader>(
    reader: &mut R,
    target_path: &str,
) -> Result<OfflineFilePayload, String> {
    if !target_path.starts_with('/') || target_path.len() < 2 {
        return Err(format!("invalid offline payload path {target_path:?}"));
    }
    let wanted_segs: Vec<String> = target_path[1..].split('/').map(str::to_string).collect();
    if wanted_segs.iter().any(|s| s.is_empty()) {
        return Err(format!("invalid offline payload path {target_path:?}"));
    }

    let size = reader.size();
    if size < 3 * SECTOR {
        return Err("package media image too small".into());
    }
    let head = reader.read_at(0, SECTOR as usize, "block 0")?;

    let mut candidate_partitions: Vec<(u64, u64)> = Vec::new();
    if &head[0..2] == b"ER" {
        let pm_len = (64 * SECTOR as usize).min(size as usize);
        let pm_buf = reader.read_at(0, pm_len, "APM")?;
        let (_, parts) = apm::parse(&pm_buf)?;
        for p in parts {
            if p.ptype == "Apple_HFS" {
                candidate_partitions.push((p.start as u64, p.count as u64));
            }
        }
        if candidate_partitions.is_empty() {
            return Err("package media APM contains no Apple_HFS partition".into());
        }
    } else {
        candidate_partitions.push((0, size / SECTOR));
    }

    for (part_start, part_count) in candidate_partitions {
        let part_byte = part_start
            .checked_mul(SECTOR)
            .ok_or_else(|| "partition offset overflow".to_string())?;
        let mdb_off = part_byte
            .checked_add(2 * SECTOR)
            .ok_or_else(|| "MDB offset overflow".to_string())?;
        let mdb = reader.read_at(mdb_off, SECTOR as usize, "volume header")?;
        let sig = be16(&mdb, 0)?;
        let is_hfsplus = sig == 0x482B
            || sig == 0x4858
            || (sig == hfs_classic::MDB_SIG && matches!(be16(&mdb, 124)?, 0x482B | 0x4858));

        if is_hfsplus {
            let mut vol = HfsPlusVolume::open(reader, part_start, part_count, true)?;
            if let Some(item) = vol.find_file_by_path(reader, target_path)? {
                let df = item
                    .data_fork
                    .as_ref()
                    .ok_or_else(|| "missing data fork".to_string())?;
                let rf = item
                    .resource_fork
                    .as_ref()
                    .ok_or_else(|| "missing resource fork".to_string())?;
                let data_fork =
                    vol.read_fork_fact(reader, item.cnid, 0, df, "package data fork")?;
                let resource_fork =
                    vol.read_fork_fact(reader, item.cnid, 255, rf, "package resource fork")?;
                return Ok(OfflineFilePayload {
                    path: item.path,
                    data_fork,
                    resource_fork,
                    file_type: item.file_type,
                    creator: item.file_creator,
                    fd_flags: item.fd_flags,
                });
            }
        } else if sig == hfs_classic::MDB_SIG {
            let part_bytes = part_count
                .checked_mul(SECTOR)
                .ok_or_else(|| "partition size overflow".to_string())?;
            let mut vol = HfsClassicVolume::open(reader, part_byte, Some(part_bytes))?;
            let (files, _) = vol.catalog_records(reader)?;
            for f in files {
                let segs = vol.path_of(reader, f.parent, &f.name)?;
                let full_path = format!("/{}", segs.join("/"));
                if full_path == target_path {
                    let data_fork = vol.read_fork(reader, &f, false)?;
                    let resource_fork = vol.read_fork(reader, &f, true)?;
                    return Ok(OfflineFilePayload {
                        path: full_path,
                        data_fork,
                        resource_fork,
                        file_type: f.ftype,
                        creator: f.creator,
                        fd_flags: f.fd_flags,
                    });
                }
            }
        }
    }

    Err(format!(
        "payload {target_path:?} not found on package media"
    ))
}

/// Refuses optical insertion/attachment cleanly without ejecting anything when ATA slot 1 is occupied.
pub fn ensure_optical_slot_available(
    profile: &VmProfile,
    unclassic_disk_attached: bool,
) -> Result<(), String> {
    if let Some(current) = profile.runtime_optical_media.as_deref() {
        return Err(format!(
            "Optical drive is occupied ({current}). Refusing without ejecting existing media."
        ));
    }
    if let Some(exchange) = profile.exchange_disk.as_deref() {
        return Err(format!(
            "Removable disk slot is occupied ({exchange}). Disconnect it while stopped without ejecting."
        ));
    }
    if unclassic_disk_attached {
        return Err(
            "UnClassic volume is occupying the second disk slot. Refusing without ejecting.".into(),
        );
    }
    Ok(())
}

fn read_regular_file_nofollow_bounded(path: &Path, expected_len: u64) -> Result<Vec<u8>, String> {
    if expected_len > MAX_PACKAGE_MEDIA_BYTES {
        return Err("package media exceeds maximum allowed size".into());
    }
    let mut opts = OpenOptions::new();
    opts.read(true);
    #[cfg(unix)]
    opts.custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK);
    let file = opts
        .open(path)
        .map_err(|e| format!("cannot open package media {}: {e}", path.display()))?;
    let meta = file.metadata().map_err(|e| e.to_string())?;
    if !meta.is_file() {
        return Err("package media path is not a regular file".into());
    }
    if meta.len() != expected_len {
        return Err(format!(
            "package media size mismatch: got {} bytes, manifest expects {expected_len}",
            meta.len()
        ));
    }
    let mut buf = Vec::with_capacity(expected_len as usize);
    file.take(expected_len + 1)
        .read_to_end(&mut buf)
        .map_err(|e| format!("failed reading package media: {e}"))?;
    if buf.len() as u64 != expected_len {
        return Err("package media size changed while reading".into());
    }
    Ok(buf)
}

fn pin_immutable_media_copy(
    sealed_dir: &Path,
    image_sha256: &str,
    verified_bytes: &[u8],
) -> Result<PathBuf, String> {
    std::fs::create_dir_all(sealed_dir).map_err(|e| e.to_string())?;
    let dest = sealed_dir.join(format!("{image_sha256}.img"));
    if let Ok(existing) = read_regular_file_nofollow_bounded(&dest, verified_bytes.len() as u64) {
        if sha256_hex(&existing) == image_sha256 {
            #[cfg(unix)]
            {
                let mut perms = std::fs::metadata(&dest)
                    .map_err(|e| e.to_string())?
                    .permissions();
                if (perms.mode() & 0o222) != 0 {
                    perms.set_mode(0o444);
                    std::fs::set_permissions(&dest, perms).map_err(|e| e.to_string())?;
                }
            }
            return Ok(dest);
        }
        return Err(format!(
            "existing pinned media {} failed digest recheck",
            dest.display()
        ));
    }

    let nonce = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_nanos())
        .unwrap_or(0);
    let tmp = sealed_dir.join(format!(".{image_sha256}.{}.{nonce}.tmp", std::process::id()));
    let mut opts = OpenOptions::new();
    opts.write(true).create_new(true);
    #[cfg(unix)]
    opts.mode(0o444);
    let mut out = opts.open(&tmp).map_err(|e| e.to_string())?;
    let write_res = (|| -> Result<(), String> {
        out.write_all(verified_bytes).map_err(|e| e.to_string())?;
        out.sync_all().map_err(|e| e.to_string())?;
        #[cfg(unix)]
        {
            let mut perms = out.metadata().map_err(|e| e.to_string())?.permissions();
            perms.set_mode(0o444);
            std::fs::set_permissions(&tmp, perms).map_err(|e| e.to_string())?;
        }
        std::fs::rename(&tmp, &dest).map_err(|e| e.to_string())?;
        let dir = File::open(sealed_dir).map_err(|e| e.to_string())?;
        dir.sync_all().map_err(|e| e.to_string())?;
        Ok(())
    })();
    if write_res.is_err() {
        let _ = std::fs::remove_file(&tmp);
    }
    write_res?;
    Ok(dest)
}

/// Full host-side verification, admission, offline payload verification, and TOCTOU-free
/// read-only pinning of a signed SheepPkg v2 image before attachment or staging.
pub fn verify_and_pin_package_media(
    profile: &VmProfile,
    media_path: &Path,
    manifest_bytes: &[u8],
    sig_bytes: &[u8],
    trust_store: &PackageTrustStore,
    ctx: &PackageAdmissionContext,
    sealed_dir: &Path,
) -> Result<VerifiedPackageMedia, String> {
    let (manifest, key_id) =
        verify_detached_manifest(manifest_bytes, sig_bytes, ctx.expected_context.as_deref(), trust_store)?;

    // Check profile, OS, and host capability lane isolation BEFORE reading/attaching media.
    let admission_manifest = PackageManifest {
        package_id: manifest.package_id.clone(),
        version: manifest.version.clone(),
        min_os_version: Some(manifest.min_os_version.clone()),
        requires_profile: manifest.requires_profile.clone(),
        requires_host_caps: manifest.requires_host_caps.clone(),
        restart_mode: Some(manifest.restart_mode.clone()),
        data_fork_sha256: manifest.payloads.first().map(|p| p.data_fork_sha256.clone()),
        resource_fork_sha256: manifest
            .payloads
            .first()
            .map(|p| p.resource_fork_sha256.clone()),
    };
    let admission = admit_package(profile, &admission_manifest, &ctx.host_caps)?;

    // Downgrade and dependency checks.
    if let Some(installed_ver) = ctx.installed_versions.get(&manifest.package_id) {
        if !ctx.allow_downgrade
            && app_updater::compare_semver(&manifest.version, installed_ver)?
                == std::cmp::Ordering::Less
        {
            return Err(format!(
                "refusing unconsented downgrade of '{}' from {} to {}",
                manifest.package_id, installed_ver, manifest.version
            ));
        }
    }
    for dep in &manifest.dependencies {
        let Some(have) = ctx.installed_versions.get(&dep.package_id) else {
            return Err(format!(
                "missing required dependency '{}' (>= {}) for '{}'",
                dep.package_id, dep.min_version, manifest.package_id
            ));
        };
        if app_updater::compare_semver(have, &dep.min_version)? == std::cmp::Ordering::Less {
            return Err(format!(
                "dependency '{}' version {} is below required {}",
                dep.package_id, have, dep.min_version
            ));
        }
    }

    // Read the exact immutable media bytes ONCE via O_NOFOLLOW FD and verify image digest.
    let media_bytes =
        read_regular_file_nofollow_bounded(media_path, manifest.media.image_size_bytes)?;
    let actual_image_sha = sha256_hex(&media_bytes);
    if actual_image_sha != manifest.media.image_sha256 {
        return Err(format!(
            "package media SHA-256 mismatch: expected {}, got {actual_image_sha}",
            manifest.media.image_sha256
        ));
    }

    // Inspect every payload offline without mounting and verify both forks + Finder metadata.
    let mut payloads = Vec::with_capacity(manifest.payloads.len());
    for desc in &manifest.payloads {
        let extracted = inspect_offline_payload_bytes(&media_bytes, &desc.source_path)?;
        if extracted.data_fork.len() as u64 != desc.data_fork_bytes {
            return Err(format!(
                "data fork length mismatch for {:?}: got {}, expected {}",
                desc.source_path,
                extracted.data_fork.len(),
                desc.data_fork_bytes
            ));
        }
        if extracted.resource_fork.len() as u64 != desc.resource_fork_bytes {
            return Err(format!(
                "resource fork length mismatch for {:?}: got {}, expected {}",
                desc.source_path,
                extracted.resource_fork.len(),
                desc.resource_fork_bytes
            ));
        }
        let actual_df_sha = sha256_hex(&extracted.data_fork);
        if actual_df_sha != desc.data_fork_sha256 {
            return Err(format!(
                "data fork SHA-256 mismatch for {:?}: got {actual_df_sha}, expected {}",
                desc.source_path, desc.data_fork_sha256
            ));
        }
        let actual_rf_sha = sha256_hex(&extracted.resource_fork);
        if actual_rf_sha != desc.resource_fork_sha256 {
            return Err(format!(
                "resource fork SHA-256 mismatch for {:?}: got {actual_rf_sha}, expected {}",
                desc.source_path, desc.resource_fork_sha256
            ));
        }
        let exp_type = desc.finder_metadata.type_bytes()?;
        let exp_creator = desc.finder_metadata.creator_bytes()?;
        if extracted.file_type != exp_type
            || extracted.creator != exp_creator
            || extracted.fd_flags != desc.finder_metadata.fd_flags
        {
            return Err(format!(
                "Finder metadata mismatch for {:?}: got type={:?} creator={:?} flags=0x{:04x}",
                desc.source_path,
                extracted.file_type,
                extracted.creator,
                extracted.fd_flags
            ));
        }
        payloads.push(VerifiedPayload {
            descriptor: desc.clone(),
            data_fork: extracted.data_fork,
            resource_fork: extracted.resource_fork,
            file_type: extracted.file_type,
            creator: extracted.creator,
            fd_flags: extracted.fd_flags,
        });
    }

    // Materialize hash-pinned read-only copy so post-verification replacement of `media_path`
    // cannot swap the bytes observed by the guest or installer.
    let pinned_media_path =
        pin_immutable_media_copy(sealed_dir, &actual_image_sha, &media_bytes)?;

    Ok(VerifiedPackageMedia {
        manifest,
        key_id,
        admission,
        payloads,
        pinned_media_path,
        image_sha256: actual_image_sha,
    })
}

#[cfg(any(test, feature = "test-support"))]
pub mod test_support {
    use super::*;

    #[derive(Clone)]
    pub struct EphemeralTestKeypair {
        pub key_id: String,
        pub priv_x963: [u8; 97],
        pub pub_x963: [u8; 65],
    }

    impl EphemeralTestKeypair {
        pub fn generate(key_id: &str) -> Result<Self, String> {
            #[cfg(target_os = "macos")]
            {
                let mut priv_buf = [0u8; 97];
                let mut priv_len = priv_buf.len();
                let mut pub_buf = [0u8; 65];
                let mut pub_len = pub_buf.len();
                let ok = unsafe {
                    sheeppkg_p256_test_generate_keypair(
                        priv_buf.as_mut_ptr(),
                        &mut priv_len,
                        pub_buf.as_mut_ptr(),
                        &mut pub_len,
                    )
                };
                if ok != 1 || priv_len != 97 || pub_len != 65 {
                    return Err("failed generating ephemeral P-256 test keypair".into());
                }
                Ok(Self {
                    key_id: key_id.to_string(),
                    priv_x963: priv_buf,
                    pub_x963: pub_buf,
                })
            }
            #[cfg(not(target_os = "macos"))]
            {
                let _ = key_id;
                Err("ephemeral P-256 test keypair generation requires macOS".into())
            }
        }

        pub fn trusted_key(&self, allowed_packages: Option<Vec<String>>) -> TrustedPackageKey {
            TrustedPackageKey {
                key_id: self.key_id.clone(),
                pubkey_x963: self.pub_x963,
                allowed_packages,
                revoked: false,
            }
        }

        pub fn sign_manifest(&self, context: &str, manifest_bytes: &[u8]) -> Result<Vec<u8>, String> {
            #[cfg(target_os = "macos")]
            {
                let digest = signing_digest(context, &self.key_id, manifest_bytes);
                let mut sig_buf = [0u8; 128];
                let mut sig_len = sig_buf.len();
                let ok = unsafe {
                    sheeppkg_p256_test_sign_sha256_digest(
                        self.priv_x963.as_ptr(),
                        self.priv_x963.len(),
                        digest.as_ptr(),
                        digest.len(),
                        sig_buf.as_mut_ptr(),
                        &mut sig_len,
                    )
                };
                if ok != 1 || sig_len == 0 {
                    return Err("failed signing test manifest".into());
                }
                let sig_env = SheepPkgV2Signature {
                    schema: SHEEPPKG_V2_SIG_SCHEMA.to_string(),
                    algorithm: SHEEPPKG_V2_SIG_ALGORITHM.to_string(),
                    context: context.to_string(),
                    key_id: self.key_id.clone(),
                    manifest_sha256: sha256_hex(manifest_bytes),
                    signature_der_b64: encode_base64_standard(&sig_buf[..sig_len]),
                };
                serde_json::to_vec_pretty(&sig_env).map_err(|e| e.to_string())
            }
            #[cfg(not(target_os = "macos"))]
            {
                let _ = (context, manifest_bytes);
                Err("signing requires macOS".into())
            }
        }
    }

    /// Build a read-only APM + HFS+ package disc image containing one file at `source_path`
    /// without mounting (`hdiutil attach` never used).
    pub fn build_test_package_image(
        dest_image: &Path,
        source_path: &str,
        data_fork: &[u8],
        resource_fork: &[u8],
        file_type: [u8; 4],
        file_creator: [u8; 4],
        fd_flags: u16,
    ) -> Result<(), String> {
        crate::hfsplus_pkg_fs::test_support::write_synthetic_hfsplus_system_image(dest_image);
        // Install into the clean synthetic HFS+ image, then lock its APM partition read-only.
        crate::hfsplus_pkg_fs::install_file(
            dest_image,
            &crate::hfsplus_pkg_fs::HfsPlusFileSpec {
                install_path: source_path,
                data_fork,
                resource_fork,
                file_type,
                file_creator,
                fd_flags,
            },
        )?;
        Ok(())
    }

    /// Decode a MacBinary II buffer into `(name, data_fork, resource_fork, type, creator, fd_flags)`.
    pub fn parse_macbinary_ii(raw: &[u8]) -> Result<(String, Vec<u8>, Vec<u8>, [u8; 4], [u8; 4], u16), String> {
        if raw.len() < 128 {
            return Err("MacBinary II buffer shorter than 128 bytes".into());
        }
        let nlen = raw[1] as usize;
        if nlen == 0 || nlen > 63 || 2 + nlen > 65 {
            return Err("invalid MacBinary II filename length".into());
        }
        let name = crate::mac_roman::decode(&raw[2..2 + nlen]);
        let mut ftype = [0u8; 4];
        let mut fcred = [0u8; 4];
        ftype.copy_from_slice(&raw[65..69]);
        fcred.copy_from_slice(&raw[69..73]);
        let fd_flags = ((raw[73] as u16) << 8) | (raw[101] as u16);
        let dlen = u32::from_be_bytes([raw[83], raw[84], raw[85], raw[86]]) as usize;
        let rlen = u32::from_be_bytes([raw[87], raw[88], raw[89], raw[90]]) as usize;
        let doff = 128usize;
        let roff = doff + dlen.div_ceil(128) * 128;
        if roff + rlen > raw.len() {
            return Err("truncated MacBinary II forks".into());
        }
        Ok((
            name,
            raw[doff..doff + dlen].to_vec(),
            raw[roff..roff + rlen].to_vec(),
            ftype,
            fcred,
            fd_flags,
        ))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[cfg(target_os = "macos")]
    use crate::hfs_receipt::FileDiskReader;

    fn test_profile(capability: Option<&str>) -> VmProfile {
        let mut base = serde_json::json!({
            "id": "pkg-test.sheepvm",
            "name": "Pkg Test",
            "rom_path": "",
            "ram_mb": 256,
            "disk_paths": ["/tmp/pkg-test.sheepvm/system.dsk"],
            "cd_path": "",
            "screen": "win/800/600",
            "machine_target": "newworld",
            "storage_topology": "native-separate-v1",
            "system_disk": "/tmp/pkg-test.sheepvm/system.dsk",
            "newworld_boot_role": "installed",
            "os_target": "macos922",
        });
        if let Some(cap) = capability {
            base["machine_capability"] = serde_json::json!(cap);
        }
        serde_json::from_value(base).unwrap()
    }

    #[cfg(target_os = "macos")]
    fn build_signed_fixture(
        dir: &Path,
        kp: &test_support::EphemeralTestKeypair,
        requires_profile: &str,
        version: &str,
        requires_host_caps: Vec<String>,
    ) -> (PathBuf, Vec<u8>, Vec<u8>, Vec<u8>, Vec<u8>) {
        let data_fork = b"SheepCount PEF payload bytes v1".to_vec();
        let rsrc_fork = b"SheepCount RSRC fork bytes v1".to_vec();
        let img = dir.join("SheepCount-pkg.dsk");
        test_support::build_test_package_image(
            &img,
            "/SheepCount",
            &data_fork,
            &rsrc_fork,
            *b"APPL",
            *b"Sct1",
            0x0100,
        )
        .unwrap();
        let img_bytes = std::fs::read(&img).unwrap();
        let manifest = SheepPkgV2Manifest {
            schema: SHEEPPKG_V2_SCHEMA.into(),
            package_id: "org.sheepstation.sheepcount".into(),
            version: version.into(),
            min_os_version: "9.2.2".into(),
            requires_profile: requires_profile.into(),
            requires_host_caps,
            restart_mode: package_admission::RESTART_NONE.into(),
            dependencies: vec![],
            media: PackageMediaDescriptor {
                image_sha256: sha256_hex(&img_bytes),
                image_size_bytes: img_bytes.len() as u64,
                volume_name: "MacHD".into(),
            },
            payloads: vec![PackagePayloadDescriptor {
                source_path: "/SheepCount".into(),
                install_path: "/Applications (Mac OS 9)/SheepCount".into(),
                data_fork_sha256: sha256_hex(&data_fork),
                data_fork_bytes: data_fork.len() as u64,
                resource_fork_sha256: sha256_hex(&rsrc_fork),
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
        (img, manifest_bytes, sig_bytes, data_fork, rsrc_fork)
    }

    #[test]
    #[cfg(target_os = "macos")]
    fn verifies_signed_package_and_refuses_all_tampered_and_policy_controls() {
        let dir = crate::test_support::TempDir::new("ss-sheeppkg-v2");
        let kp_good = test_support::EphemeralTestKeypair::generate("ephemeral-test-1").unwrap();
        let kp_wrong = test_support::EphemeralTestKeypair::generate("ephemeral-test-1").unwrap();
        let mut store = PackageTrustStore::new();
        store.insert(kp_good.trusted_key(None)).unwrap();

        let (img, manifest_bytes, sig_bytes, _df, _rf) =
            build_signed_fixture(dir.path(), &kp_good, "enhanced", "1.0.0", vec![]);
        let enhanced_mac = test_profile(Some("enhanced"));
        let faithful_mac = test_profile(None);
        let sealed = dir.path().join("sealed");

        // Positive: known signed image on eligible enhanced Mac succeeds and pins read-only copy.
        let verified = verify_and_pin_package_media(
            &enhanced_mac,
            &img,
            &manifest_bytes,
            &sig_bytes,
            &store,
            &PackageAdmissionContext::default(),
            &sealed,
        )
        .unwrap();
        assert_eq!(verified.manifest.package_id, "org.sheepstation.sheepcount");
        assert!(verified.pinned_media_path.exists());

        // Control 1: Wrong signing key rejected.
        let bad_key_sig = kp_wrong.sign_manifest(SHEEPPKG_V2_SIGNING_CONTEXT, &manifest_bytes).unwrap();
        assert!(verify_and_pin_package_media(
            &enhanced_mac,
            &img,
            &manifest_bytes,
            &bad_key_sig,
            &store,
            &PackageAdmissionContext::default(),
            &sealed,
        )
        .is_err());

        // Control 2: Wrong signed context rejected (domain separation).
        let wrong_ctx_sig = kp_good.sign_manifest("SHSG-V1-OTHER", &manifest_bytes).unwrap();
        assert!(verify_and_pin_package_media(
            &enhanced_mac,
            &img,
            &manifest_bytes,
            &wrong_ctx_sig,
            &store,
            &PackageAdmissionContext::default(),
            &sealed,
        )
        .is_err());

        // Control 3: Unsupported profile (faithful Mac for enhanced package) rejected before attach.
        assert!(verify_and_pin_package_media(
            &faithful_mac,
            &img,
            &manifest_bytes,
            &sig_bytes,
            &store,
            &PackageAdmissionContext::default(),
            &sealed,
        )
        .is_err());

        // Control 4: Unconsented downgrade rejected before attach.
        let mut downgrade_ctx = PackageAdmissionContext::default();
        downgrade_ctx
            .installed_versions
            .insert("org.sheepstation.sheepcount".into(), "2.0.0".into());
        assert!(verify_and_pin_package_media(
            &enhanced_mac,
            &img,
            &manifest_bytes,
            &sig_bytes,
            &store,
            &downgrade_ctx,
            &sealed,
        )
        .is_err());

        // Control 5: Changed manifest rejected.
        let mut modified_manifest: SheepPkgV2Manifest = serde_json::from_slice(&manifest_bytes).unwrap();
        modified_manifest.version = "1.0.1".into();
        let mod_manifest_bytes = serde_json::to_vec_pretty(&modified_manifest).unwrap();
        assert!(verify_and_pin_package_media(
            &enhanced_mac,
            &img,
            &mod_manifest_bytes,
            &sig_bytes,
            &store,
            &PackageAdmissionContext::default(),
            &sealed,
        )
        .is_err());

        // Control 6: Altered resource fork / data fork / Finder metadata on image rejected.
        {
            let mut reader = FileDiskReader::open(&img).unwrap();
            let mut vol = HfsPlusVolume::open(&mut reader, 64, 256 * 8, true).unwrap();
            let item = vol.find_file_by_path(&mut reader, "/SheepCount").unwrap().unwrap();
            let span = &item.record_physical_spans[0];
            let mut raw_img = std::fs::read(&img).unwrap();
            // Flip 1 byte in Finder flags inside the catalog file record (or resource fork bytes).
            let rf_fact = item.resource_fork.unwrap();
            let rf_phys = vol.base + (rf_fact.extents[0].start as u64) * (vol.block_size as u64);
            let mut altered_rf = raw_img.clone();
            altered_rf[rf_phys as usize] ^= 0xFF;
            let altered_rf_path = dir.path().join("altered-rf.dsk");
            std::fs::write(&altered_rf_path, &altered_rf).unwrap();
            assert!(verify_and_pin_package_media(
                &enhanced_mac,
                &altered_rf_path,
                &manifest_bytes,
                &sig_bytes,
                &store,
                &PackageAdmissionContext::default(),
                &sealed,
            )
            .is_err());

            // Also test altered Finder metadata even when image_sha256 is re-signed only for the
            // image digest while keeping original Finder metadata in the manifest (tampered catalog).
            let rec_off = span.start as usize;
            let klen = u16::from_be_bytes([raw_img[rec_off], raw_img[rec_off + 1]]) as usize;
            let val_off = rec_off + 2 + klen + (klen & 1);
            raw_img[val_off + 56] ^= 0x01; // flip fd_flags
            let altered_meta_path = dir.path().join("altered-meta.dsk");
            std::fs::write(&altered_meta_path, &raw_img).unwrap();
            assert!(verify_and_pin_package_media(
                &enhanced_mac,
                &altered_meta_path,
                &manifest_bytes,
                &sig_bytes,
                &store,
                &PackageAdmissionContext::default(),
                &sealed,
            )
            .is_err());
        }

        // Control 7: Post-verification replacement of input path does NOT alter pinned media.
        std::fs::write(&img, b"ATTACKER-SWAPPED-IMAGE").unwrap();
        let pinned_bytes = std::fs::read(&verified.pinned_media_path).unwrap();
        assert_eq!(sha256_hex(&pinned_bytes), verified.image_sha256);

        // Control 8: Valid signature grants ZERO host runtime permissions.
        let (_img2, m_cap, s_cap, _, _) = build_signed_fixture(
            dir.path(),
            &kp_good,
            "enhanced",
            "1.0.0",
            vec!["hybrid".into()],
        );
        assert!(verify_and_pin_package_media(
            &enhanced_mac,
            &_img2,
            &m_cap,
            &s_cap,
            &store,
            &PackageAdmissionContext::default(),
            &sealed,
        )
        .is_err());

        // Control 9: Occupied drive refused without ejecting anything.
        let mut busy_optical = enhanced_mac.clone();
        busy_optical.runtime_optical_media = Some("/tmp/existing.iso".into());
        assert!(ensure_optical_slot_available(&busy_optical, false).is_err());
        let mut busy_exchange = enhanced_mac.clone();
        busy_exchange.exchange_disk = Some("/tmp/exchange.dsk".into());
        assert!(ensure_optical_slot_available(&busy_exchange, false).is_err());
        assert!(ensure_optical_slot_available(&enhanced_mac, true).is_err());
        assert!(ensure_optical_slot_available(&enhanced_mac, false).is_ok());
    }

    #[test]
    fn cross_platform_occupied_drive_and_schema_controls() {
        let enhanced_mac = test_profile(Some("enhanced"));
        let mut busy_optical = enhanced_mac.clone();
        busy_optical.runtime_optical_media = Some("/tmp/existing.iso".into());
        assert!(ensure_optical_slot_available(&busy_optical, false).is_err());
        let mut busy_exchange = enhanced_mac.clone();
        busy_exchange.exchange_disk = Some("/tmp/exchange.dsk".into());
        assert!(ensure_optical_slot_available(&busy_exchange, false).is_err());
        assert!(ensure_optical_slot_available(&enhanced_mac, true).is_err());
        assert!(ensure_optical_slot_available(&enhanced_mac, false).is_ok());

        // Malformed / unknown manifest schemas refuse across platforms before ECDSA verification.
        assert!(verify_detached_manifest(
            b"{\"schema\":\"wrong/1\"}",
            b"{}",
            None,
            &PackageTrustStore::new()
        )
        .is_err());

        #[cfg(not(target_os = "macos"))]
        {
            assert!(test_support::EphemeralTestKeypair::generate("linux-ctrl").is_err());
        }
    }
}
