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
use std::collections::{BTreeMap, BTreeSet, HashSet};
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
    self, admit_package_with_trust, is_valid_package_id, is_valid_sha256_hex, HostCapabilityGrants,
    PackageAdmissionDecision, PackageManifest,
};
use crate::vm::VmProfile;

pub const SHEEPPKG_V2_SCHEMA: &str = "sheepstation-sheeppkg-v2/1";
pub const SHEEPPKG_V2_SIG_SCHEMA: &str = "sheepstation-sheeppkg-v2-sig/1";
pub const SHEEPPKG_V2_SIGNING_CONTEXT: &str = "SSPKG-V2-MANIFEST";
pub const SHEEPPKG_V2_SIG_ALGORITHM: &str = "ecdsa-p256-sha256";
pub const SHEEPPKG_TRUST_STORE_SCHEMA: &str = "sheepstation-sheeppkg-trust/1";
pub const SHEEPPKG_TRUST_UPDATE_CONTEXT: &str = "SSPKG-V2-TRUST-STORE-UPDATE";
pub const UPGRADE_DISC_SCHEMA: &str = "sheepstation-upgrade-disc/1";
pub const UPGRADE_DISC_SIGNING_CONTEXT: &str = "SSPKG-UPGRADE-DISC-V1";
pub const UPGRADE_DISC_PINNED_SHA256_KEY_ID: &str = "release-pinned-sha256";
pub const SHEEPSTATION_OS_PACKAGE_ID: &str = "org.sheepstation.os";
pub const SHEEPBATCHIMAGE_PACKAGE_ID: &str = "org.sheepstation.sheepbatchimage";
pub const SHEEPBATCHIMAGE_FILE_TYPE: &str = "APPL";
pub const SHEEPBATCHIMAGE_CREATOR: &str = "SbI1";
pub const SHEEPBATCHIMAGE_PEF_SHA256: &str =
    "6d62fd93f1874f48a6202788b304273960203fe52c7b7ff9f6e7df54151da2f9";
pub const SHEEPBATCHIMAGE_RESOURCE_SHA256: &str =
    "fb42566898c00f61d6d623558935bf839076e7307f051251a755852298e3e955";
pub const SHEEPSTATION_APPS_DISC_LOCK_JSON: &str =
    include_str!("../../../SheepShaver/tools/guest-tools/sheepstation-apps-disc.lock.json");
pub const GUEST_TOOLS_V14_LOCK_COMMIT: &str = "c53454be6d9624bb30b78d9287f87d08b438ad9e";

#[derive(Debug, Clone, Deserialize, PartialEq, Eq)]
pub struct DiscAppPin {
    pub package_id: String,
    pub name: String,
    pub install_path: String,
    pub source_commit: String,
    pub file_type: String,
    pub creator: String,
    pub pef_sha256: String,
    pub resource_sha256: String,
}

#[derive(Debug, Clone, Deserialize, PartialEq, Eq)]
pub struct SheepStationAppsDiscLock {
    pub schema: String,
    pub version: u32,
    pub content_sha256: String,
    pub repository: String,
    pub commit: String,
    pub disc_apps: std::collections::BTreeMap<String, DiscAppPin>,
}

pub fn sheepstation_apps_disc_lock() -> Result<SheepStationAppsDiscLock, String> {
    serde_json::from_str(SHEEPSTATION_APPS_DISC_LOCK_JSON)
        .map_err(|e| format!("invalid sheepstation-apps-disc.lock.json: {e}"))
}
pub const OS_VERSION_9_2_2: &str = "9.2.2";
pub const MAX_PACKAGE_MEDIA_BYTES: u64 = 64 * 1024 * 1024;
pub const MAX_MANIFEST_BYTES: usize = 256 * 1024;
pub const MAX_TRUST_STORE_BYTES: usize = 256 * 1024;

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

#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash)]
enum ReleaseStage {
    Beta(u32),
    Rc(u32),
    Final,
}

/// A SheepStation OS release, in the order Macs may move through them:
/// 9.2.2 < 9.3 Beta 1 < 9.3 < 9.4 < 9.5. Any 9.x release from 9.2.2 on is understood, so a new
/// release needs no change here.
#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub struct SheepStationOsVersion {
    major: u32,
    minor: u32,
    patch: u32,
    stage: ReleaseStage,
}

impl SheepStationOsVersion {
    const fn new(minor: u32, patch: u32, stage: ReleaseStage) -> Self {
        Self { major: 9, minor, patch, stage }
    }

    pub const V9_2_2: Self = Self::new(2, 2, ReleaseStage::Final);
    pub const V9_3_BETA_1: Self = Self::new(3, 0, ReleaseStage::Beta(1));
    pub const V9_3: Self = Self::new(3, 0, ReleaseStage::Final);
    pub const V9_4: Self = Self::new(4, 0, ReleaseStage::Final);
    pub const V9_5: Self = Self::new(5, 0, ReleaseStage::Final);

    /// Reads `9.4`, `9.4.0`, `9.4.0-beta.1` or `9.4.0-rc.1`.
    pub fn parse(raw: &str) -> Result<Self, String> {
        let number = |text: &str| -> Option<u32> {
            let canonical = !text.is_empty()
                && text.bytes().all(|b| b.is_ascii_digit())
                && (text == "0" || !text.starts_with('0'));
            canonical.then(|| text.parse().ok()).flatten()
        };
        let parsed = (|| {
            let (numbers, stage) = match raw.split_once('-') {
                None => (raw, ReleaseStage::Final),
                Some((numbers, stage)) => match stage.split_once('.')? {
                    ("beta", n) => (numbers, ReleaseStage::Beta(number(n)?)),
                    ("rc", n) => (numbers, ReleaseStage::Rc(number(n)?)),
                    _ => return None,
                },
            };
            let parts = numbers.split('.').map(number).collect::<Option<Vec<_>>>()?;
            let (major, minor, patch) = match parts[..] {
                [major, minor] => (major, minor, 0),
                [major, minor, patch] => (major, minor, patch),
                _ => return None,
            };
            Some(Self { major, minor, patch, stage })
        })();
        parsed.filter(|v| v.major == 9 && *v >= Self::V9_2_2).ok_or_else(|| {
            format!("unsupported SheepStation OS version {raw:?} (expected 9.2.2 or a later 9.x)")
        })
    }

    /// Reads the version in an installed OS receipt. Beta 1 is the only release recorded by its
    /// target alone, so `9.3` in a receipt means Beta 1, and 9.3 itself is `9.3.0`.
    pub fn from_receipt(raw: &str) -> Result<Self, String> {
        if raw == "9.3" {
            return Ok(Self::V9_3_BETA_1);
        }
        Self::parse(raw)
    }

    /// The spelling [`Self::from_receipt`] reads back. Builds that shipped Beta 1 can read `9.3`
    /// but no other spelling below, so Beta 1 keeps theirs.
    pub fn receipt_version(self) -> String {
        if self == Self::V9_3_BETA_1 {
            return "9.3".into();
        }
        self.semver()
    }

    pub fn semver(self) -> String {
        let Self { major, minor, patch, stage } = self;
        match stage {
            ReleaseStage::Beta(n) => format!("{major}.{minor}.{patch}-beta.{n}"),
            ReleaseStage::Rc(n) => format!("{major}.{minor}.{patch}-rc.{n}"),
            ReleaseStage::Final => format!("{major}.{minor}.{patch}"),
        }
    }

    /// The release that a beta or release candidate leads to.
    pub fn final_release(self) -> Self {
        Self { stage: ReleaseStage::Final, ..self }
    }
}

/// The name people see: `9.3 Beta 1`, `9.3`, `9.4`.
impl std::fmt::Display for SheepStationOsVersion {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "{}.{}", self.major, self.minor)?;
        if self.patch != 0 {
            write!(f, ".{}", self.patch)?;
        }
        match self.stage {
            ReleaseStage::Beta(n) => write!(f, " Beta {n}"),
            ReleaseStage::Rc(n) => write!(f, " RC {n}"),
            ReleaseStage::Final => Ok(()),
        }
    }
}

/// Clean catalog hook for stock Guest Tools alongside OS upgrade payloads and native Rust apps.
/// Beta 1 pins Guest Tools v14 untouched (`guest-apps.lock.json` at `c53454be6`).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct UpgradeDiscGuestToolsHook {
    pub disc_version: u32,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub disc_path: Option<String>,
    pub guest_apps_lock_commit: String,
    pub optional: bool,
}

pub const UPGRADE_KIND_OS: &str = "os_upgrade";
pub const UPGRADE_KIND_APP: &str = "app";
pub const UPGRADE_KIND_CORE_SYSTEM: &str = "core_system";
pub const UPGRADE_KIND_GUEST_INTEGRATION: &str = "guest_integration";

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct UpgradeDiscEntry {
    pub package_id: String,
    pub version: String,
    pub kind: String,
    pub requires_profile: String,
    #[serde(default)]
    pub requires_host_caps: Vec<String>,
    pub restart_mode: String,
    #[serde(default)]
    pub dependencies: Vec<PackageDependency>,
    pub payloads: Vec<PackagePayloadDescriptor>,
}

/// Unified forward-only SheepStation Upgrade Disc catalog (`sheepstation-upgrade-disc/1`).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct UpgradeDiscCatalog {
    pub schema: String,
    pub disc_id: String,
    pub disc_version: String,
    pub target_os_version: String,
    pub min_os_version: String,
    pub requires_profile: String,
    #[serde(default)]
    pub requires_host_caps: Vec<String>,
    pub media: PackageMediaDescriptor,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub guest_tools: Option<UpgradeDiscGuestToolsHook>,
    pub packages: Vec<UpgradeDiscEntry>,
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

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct PersistedTrustedKey {
    pub key_id: String,
    pub pubkey_x963_hex: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub allowed_packages: Option<Vec<String>>,
    pub added_epoch: u64,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct PersistedPackageTrustStore {
    pub schema: String,
    pub epoch: u64,
    pub keys: Vec<PersistedTrustedKey>,
    pub revoked_key_ids: Vec<String>,
}

/// Out-of-band / maintainer root trust authority public key used exclusively to
/// authorize trust-store updates (never package manifests or discs).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct TrustUpdateRootAuthority {
    pub root_key_id: String,
    pub pubkey_x963: [u8; 65],
}

/// Provenance of a proposed trust-store update. Only explicit out-of-band root-signed
/// updates are accepted; package discs and retiring/compromised package keys are refused.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum TrustUpdateSource<'a> {
    OutOfBandRoot {
        authority: &'a TrustUpdateRootAuthority,
        sig_bytes: &'a [u8],
    },
    PackageDisc {
        disc_package_id: &'a str,
    },
    PackageSigningKey {
        signer_key_id: &'a str,
    },
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct TrustStoreUpdateReport {
    pub previous_epoch: u64,
    pub new_epoch: u64,
    pub added_key_ids: Vec<String>,
    pub retired_key_ids: Vec<String>,
    pub newly_revoked_key_ids: Vec<String>,
    pub active_key_ids: Vec<String>,
    pub revoked_key_ids: Vec<String>,
}

#[cfg(any(test, feature = "test-support"))]
thread_local! {
    static TRUST_STORE_FAULT: std::cell::RefCell<Option<&'static str>> = const { std::cell::RefCell::new(None) };
}

#[cfg(any(test, feature = "test-support"))]
pub fn set_trust_store_fault(stage: Option<&'static str>) {
    TRUST_STORE_FAULT.with(|f| *f.borrow_mut() = stage);
}

fn check_trust_fault(stage: &str) -> Result<(), String> {
    #[cfg(any(test, feature = "test-support"))]
    {
        if TRUST_STORE_FAULT.with(|f| *f.borrow() == Some(stage)) {
            return Err(format!("injected trust-store fault at {stage}"));
        }
    }
    #[cfg(not(any(test, feature = "test-support")))]
    let _ = stage;
    Ok(())
}

fn is_valid_key_id(key_id: &str) -> bool {
    !key_id.is_empty()
        && key_id.len() <= 128
        && key_id
            .bytes()
            .all(|b| b.is_ascii_graphic() && b != b'/' && b != b'\\')
}

pub fn encode_pubkey_x963_lower_hex(pubkey_x963: &[u8; 65]) -> String {
    pubkey_x963.iter().map(|b| format!("{b:02x}")).collect()
}

pub fn parse_pubkey_x963_lower_hex(hex: &str) -> Result<[u8; 65], String> {
    if hex.len() != 130 {
        return Err(format!(
            "P-256 X9.63 pubkey hex must be 130 lowercase hex chars (got {})",
            hex.len()
        ));
    }
    if !hex
        .bytes()
        .all(|b| matches!(b, b'0'..=b'9' | b'a'..=b'f'))
    {
        return Err("P-256 X9.63 pubkey hex must use lowercase hexadecimal digits only".into());
    }
    let mut out = [0u8; 65];
    for i in 0..65 {
        out[i] = u8::from_str_radix(&hex[i * 2..i * 2 + 2], 16)
            .map_err(|e| format!("invalid pubkey hex byte: {e}"))?;
    }
    if out[0] != 0x04 {
        return Err("P-256 public key must be uncompressed X9.63 (04 prefix)".into());
    }
    Ok(out)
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

#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct PackageTrustStore {
    epoch: u64,
    keys: BTreeMap<String, TrustedPackageKey>,
    added_epochs: BTreeMap<String, u64>,
    revoked_key_ids: BTreeSet<String>,
}

impl PackageTrustStore {
    pub fn new() -> Self {
        Self::default()
    }

    pub fn epoch(&self) -> u64 {
        self.epoch
    }

    pub fn revoked_key_ids(&self) -> &BTreeSet<String> {
        &self.revoked_key_ids
    }

    pub fn is_revoked(&self, key_id: &str) -> bool {
        self.revoked_key_ids.contains(key_id)
            || self.keys.get(key_id).is_some_and(|k| k.revoked)
    }

    pub fn keys(&self) -> &BTreeMap<String, TrustedPackageKey> {
        &self.keys
    }

    pub fn added_epoch(&self, key_id: &str) -> Option<u64> {
        self.added_epochs.get(key_id).copied()
    }

    pub fn insert(&mut self, key: TrustedPackageKey) -> Result<(), String> {
        if !is_valid_key_id(&key.key_id) {
            return Err(format!("invalid trusted package key_id {:?}", key.key_id));
        }
        if key.pubkey_x963[0] != 0x04 {
            return Err("P-256 public key must be uncompressed X9.63 (0x04 prefix)".into());
        }
        if let Some(allowed) = &key.allowed_packages {
            for pkg in allowed {
                if !is_valid_package_id(pkg) {
                    return Err(format!(
                        "invalid allowed_packages entry {pkg:?} for key {:?}",
                        key.key_id
                    ));
                }
            }
        }
        if self.revoked_key_ids.contains(&key.key_id) {
            return Err(format!(
                "cannot insert revoked package signing key {:?}",
                key.key_id
            ));
        }
        if self.keys.contains_key(&key.key_id) {
            return Err(format!("duplicate trusted package key_id {:?}", key.key_id));
        }
        if key.revoked {
            self.revoked_key_ids.insert(key.key_id.clone());
        } else {
            self.added_epochs.insert(key.key_id.clone(), self.epoch);
        }
        self.keys.insert(key.key_id.clone(), key);
        Ok(())
    }

    pub fn get_active(&self, key_id: &str, package_id: &str) -> Result<&TrustedPackageKey, String> {
        if self.revoked_key_ids.contains(key_id) {
            return Err(format!("package signing key {key_id:?} is revoked"));
        }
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

    pub fn to_persisted(&self) -> Result<PersistedPackageTrustStore, String> {
        let mut keys = Vec::new();
        for (key_id, key) in &self.keys {
            if key.revoked || self.revoked_key_ids.contains(key_id) {
                continue;
            }
            if !is_valid_key_id(key_id) {
                return Err(format!("invalid key_id {key_id:?}"));
            }
            if key.pubkey_x963[0] != 0x04 {
                return Err(format!("key {key_id:?} is not uncompressed X9.63"));
            }
            let added_epoch = self.added_epochs.get(key_id).copied().unwrap_or(self.epoch);
            if added_epoch > self.epoch {
                return Err(format!(
                    "key {key_id:?} added_epoch {added_epoch} exceeds store epoch {}",
                    self.epoch
                ));
            }
            keys.push(PersistedTrustedKey {
                key_id: key_id.clone(),
                pubkey_x963_hex: encode_pubkey_x963_lower_hex(&key.pubkey_x963),
                allowed_packages: key.allowed_packages.clone(),
                added_epoch,
            });
        }
        Ok(PersistedPackageTrustStore {
            schema: SHEEPPKG_TRUST_STORE_SCHEMA.to_string(),
            epoch: self.epoch,
            keys,
            revoked_key_ids: self.revoked_key_ids.iter().cloned().collect(),
        })
    }

    pub fn from_persisted(persisted: PersistedPackageTrustStore) -> Result<Self, String> {
        if persisted.schema != SHEEPPKG_TRUST_STORE_SCHEMA {
            return Err(format!(
                "unsupported SheepPkg trust store schema {:?} (expected {SHEEPPKG_TRUST_STORE_SCHEMA:?})",
                persisted.schema
            ));
        }

        let mut revoked_key_ids = BTreeSet::new();
        for id in persisted.revoked_key_ids {
            if !is_valid_key_id(&id) {
                return Err(format!("invalid revoked key_id {id:?}"));
            }
            if !revoked_key_ids.insert(id.clone()) {
                return Err(format!("duplicate revoked key_id {id:?} in trust store"));
            }
        }

        let mut keys = BTreeMap::new();
        let mut added_epochs = BTreeMap::new();
        for k in persisted.keys {
            if !is_valid_key_id(&k.key_id) {
                return Err(format!("invalid trusted key_id {:?}", k.key_id));
            }
            if keys.contains_key(&k.key_id) {
                return Err(format!("duplicate key_id {:?} in trust store", k.key_id));
            }
            if k.added_epoch > persisted.epoch {
                return Err(format!(
                    "trusted key {:?} added_epoch {} exceeds store epoch {}",
                    k.key_id, k.added_epoch, persisted.epoch
                ));
            }
            let pubkey_x963 = parse_pubkey_x963_lower_hex(&k.pubkey_x963_hex)?;
            if let Some(allowed) = &k.allowed_packages {
                for pkg in allowed {
                    if !is_valid_package_id(pkg) {
                        return Err(format!(
                            "invalid allowed_packages entry {pkg:?} for key {:?}",
                            k.key_id
                        ));
                    }
                }
            }
            let is_revoked = revoked_key_ids.contains(&k.key_id);
            added_epochs.insert(k.key_id.clone(), k.added_epoch);
            keys.insert(
                k.key_id.clone(),
                TrustedPackageKey {
                    key_id: k.key_id,
                    pubkey_x963,
                    allowed_packages: k.allowed_packages,
                    revoked: is_revoked,
                },
            );
        }

        Ok(Self {
            epoch: persisted.epoch,
            keys,
            added_epochs,
            revoked_key_ids,
        })
    }

    pub fn load_from_file(path: &Path) -> Result<Self, String> {
        let mut opts = OpenOptions::new();
        opts.read(true);
        #[cfg(unix)]
        opts.custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK);
        let file = opts
            .open(path)
            .map_err(|e| format!("cannot open trust store {}: {e}", path.display()))?;
        let meta = file.metadata().map_err(|e| e.to_string())?;
        if !meta.is_file() {
            return Err("trust store path is not a regular file".into());
        }
        if meta.len() > MAX_TRUST_STORE_BYTES as u64 {
            return Err("trust store exceeds maximum allowed size".into());
        }
        let mut buf = Vec::with_capacity(meta.len() as usize);
        file.take(MAX_TRUST_STORE_BYTES as u64 + 1)
            .read_to_end(&mut buf)
            .map_err(|e| format!("failed reading trust store: {e}"))?;
        if buf.len() > MAX_TRUST_STORE_BYTES {
            return Err("trust store exceeds maximum allowed size".into());
        }
        let persisted: PersistedPackageTrustStore = serde_json::from_slice(&buf)
            .map_err(|e| format!("SheepPkg trust store is unreadable: {e}"))?;
        Self::from_persisted(persisted)
    }

    pub fn save_atomic(&self, path: &Path) -> Result<(), String> {
        let dir = path
            .parent()
            .filter(|p| !p.as_os_str().is_empty())
            .ok_or_else(|| format!("trust store path {} has no parent directory", path.display()))?;
        match std::fs::symlink_metadata(path) {
            Ok(meta) => {
                if meta.file_type().is_symlink() || !meta.file_type().is_file() {
                    return Err(format!(
                        "refusing to overwrite non-regular trust store path {}",
                        path.display()
                    ));
                }
            }
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => {}
            Err(e) => return Err(format!("cannot inspect trust store {}: {e}", path.display())),
        }

        let persisted = self.to_persisted()?;
        let body = serde_json::to_vec_pretty(&persisted).map_err(|e| e.to_string())?;
        if body.len() + 1 > MAX_TRUST_STORE_BYTES {
            return Err("serialized trust store exceeds maximum allowed size".into());
        }

        std::fs::create_dir_all(dir).map_err(|e| e.to_string())?;
        let nonce = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .map(|d| d.as_nanos())
            .unwrap_or(0);
        let fname = path
            .file_name()
            .and_then(|s| s.to_str())
            .unwrap_or("trust-store.json");
        let tmp = dir.join(format!(".{fname}.{}.{nonce}.tmp", std::process::id()));

        let mut leave_partial_tmp = false;
        let mut created = false;
        let res = (|| -> Result<(), String> {
            check_trust_fault("trust-write")?;
            let mut opts = OpenOptions::new();
            opts.write(true).create_new(true);
            #[cfg(unix)]
            opts.mode(0o600);
            let mut file = opts.open(&tmp).map_err(|e| e.to_string())?;
            created = true;
            if check_trust_fault("trust-crash-mid-write").is_err() {
                let half = (body.len() / 2).max(1);
                let _ = file.write_all(&body[..half]);
                let _ = file.flush();
                leave_partial_tmp = true;
                return Err("injected trust-store fault at trust-crash-mid-write".into());
            }
            if check_trust_fault("trust-truncate-write").is_err() {
                let half = (body.len() / 2).max(1);
                let _ = file.write_all(&body[..half]);
                let _ = file.flush();
                return Err("injected trust-store fault at trust-truncate-write".into());
            }
            file.write_all(&body).map_err(|e| e.to_string())?;
            file.write_all(b"\n").map_err(|e| e.to_string())?;
            check_trust_fault("trust-sync")?;
            file.sync_all().map_err(|e| e.to_string())?;
            check_trust_fault("trust-rename")?;
            std::fs::rename(&tmp, path).map_err(|e| e.to_string())?;
            check_trust_fault("trust-dir-sync")?;
            let dir_handle = File::open(dir).map_err(|e| e.to_string())?;
            dir_handle.sync_all().map_err(|e| e.to_string())
        })();
        if res.is_err() && created && !leave_partial_tmp {
            let _ = std::fs::remove_file(&tmp);
        }
        res
    }

    pub fn save_atomic_monotonic(&self, path: &Path) -> Result<(), String> {
        match std::fs::symlink_metadata(path) {
            Ok(meta) => {
                if meta.file_type().is_symlink() || !meta.file_type().is_file() {
                    return Err(format!(
                        "refusing non-regular trust store path {}",
                        path.display()
                    ));
                }
                let existing = Self::load_from_file(path)?;
                self.validate_successor_of(&existing)?;
            }
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => {}
            Err(e) => return Err(format!("cannot inspect trust store {}: {e}", path.display())),
        }
        self.save_atomic(path)
    }

    fn validate_successor_of(&self, previous: &Self) -> Result<(), String> {
        if self.epoch < previous.epoch {
            return Err(format!(
                "refusing trust store rollback from epoch {} to {}",
                previous.epoch, self.epoch
            ));
        }
        for revoked in &previous.revoked_key_ids {
            if !self.revoked_key_ids.contains(revoked) {
                return Err(format!(
                    "refusing trust store update that drops revoked key_id {revoked:?}"
                ));
            }
        }
        for (key_id, prev_key) in &previous.keys {
            if let Some(next_key) = self.keys.get(key_id) {
                if prev_key.pubkey_x963 != next_key.pubkey_x963
                    || prev_key.allowed_packages != next_key.allowed_packages
                    || previous.added_epochs.get(key_id) != self.added_epochs.get(key_id)
                {
                    return Err(format!(
                        "refusing in-place mutation of trusted key {key_id:?}; allocate a new key_id instead"
                    ));
                }
            }
        }
        Ok(())
    }

    /// Apply an explicit trust-store update. Fail-closed rules:
    /// - Refuses updates sourced from a package disc or signed solely by a retiring/compromised package key.
    /// - Verifies ECDSA P-256 signature under `SSPKG-V2-TRUST-STORE-UPDATE` against an independent root authority.
    /// - Refuses `epoch < current_epoch`, dropped revocations, active entries in `revoked_key_ids`,
    ///   and in-place key material mutations under an existing `key_id`.
    pub fn apply_authorized_update(
        &mut self,
        update_bytes: &[u8],
        source: TrustUpdateSource<'_>,
    ) -> Result<TrustStoreUpdateReport, String> {
        let (authority, sig_bytes) = match source {
            TrustUpdateSource::OutOfBandRoot {
                authority,
                sig_bytes,
            } => (authority, sig_bytes),
            TrustUpdateSource::PackageDisc { disc_package_id } => {
                return Err(format!(
                    "refusing trust store update sourced from package disc {disc_package_id:?}; out-of-band root authorization required"
                ));
            }
            TrustUpdateSource::PackageSigningKey { signer_key_id } => {
                return Err(format!(
                    "refusing trust store update signed solely by package key {signer_key_id:?}; out-of-band root authorization required"
                ));
            }
        };

        if update_bytes.len() > MAX_TRUST_STORE_BYTES || sig_bytes.len() > MAX_TRUST_STORE_BYTES {
            return Err("trust store update or signature exceeds size bound".into());
        }
        if !is_valid_key_id(&authority.root_key_id) || authority.pubkey_x963[0] != 0x04 {
            return Err("invalid out-of-band root trust authority key".into());
        }

        let sig: SheepPkgV2Signature = serde_json::from_slice(sig_bytes)
            .map_err(|e| format!("trust store signature envelope is unreadable: {e}"))?;
        if sig.schema != SHEEPPKG_V2_SIG_SCHEMA {
            return Err(format!(
                "unsupported trust store signature schema {:?}",
                sig.schema
            ));
        }
        if sig.algorithm != SHEEPPKG_V2_SIG_ALGORITHM {
            return Err(format!(
                "unsupported trust store signature algorithm {:?}",
                sig.algorithm
            ));
        }
        if sig.context != SHEEPPKG_TRUST_UPDATE_CONTEXT {
            return Err(format!(
                "trust store signature context mismatch: got {:?}, expected {SHEEPPKG_TRUST_UPDATE_CONTEXT:?}",
                sig.context
            ));
        }
        if sig.key_id != authority.root_key_id {
            return Err(format!(
                "trust store update signed by {:?}, expected root authority {:?}",
                sig.key_id, authority.root_key_id
            ));
        }
        if sig.manifest_sha256 != sha256_hex(update_bytes) {
            return Err("trust store signature manifest_sha256 does not match payload bytes".into());
        }

        let der_sig = decode_base64_standard(&sig.signature_der_b64)?;
        let digest = signing_digest(
            SHEEPPKG_TRUST_UPDATE_CONTEXT,
            &authority.root_key_id,
            update_bytes,
        );
        verify_p256_sha256_digest(&authority.pubkey_x963, &digest, &der_sig)?;

        let persisted: PersistedPackageTrustStore = serde_json::from_slice(update_bytes)
            .map_err(|e| format!("trust store update payload is unreadable: {e}"))?;
        let next = Self::from_persisted(persisted)?;

        // Strict authority separation: the out-of-band root authority key must not collide
        // with any package signing key (active, retired, or revoked).
        if self.revoked_key_ids.contains(&authority.root_key_id)
            || next.revoked_key_ids.contains(&authority.root_key_id)
            || self.keys.contains_key(&authority.root_key_id)
            || next.keys.contains_key(&authority.root_key_id)
            || self
                .keys
                .values()
                .chain(next.keys.values())
                .any(|k| k.pubkey_x963 == authority.pubkey_x963)
        {
            return Err(
                "trust store update root authority must remain strictly distinct from package signing keys"
                    .into(),
            );
        }

        for revoked in &next.revoked_key_ids {
            if next.keys.contains_key(revoked) {
                return Err(format!(
                    "trust store update must remove revoked key_id {revoked:?} from active keys"
                ));
            }
        }

        next.validate_successor_of(self)?;

        let added_key_ids: Vec<String> = next
            .keys
            .keys()
            .filter(|id| !self.keys.contains_key(*id))
            .cloned()
            .collect();
        let newly_revoked_key_ids: Vec<String> = next
            .revoked_key_ids
            .iter()
            .filter(|id| !self.revoked_key_ids.contains(*id))
            .cloned()
            .collect();
        let retired_key_ids: Vec<String> = self
            .keys
            .keys()
            .filter(|id| !next.keys.contains_key(*id) && !next.revoked_key_ids.contains(*id))
            .cloned()
            .collect();

        let report = TrustStoreUpdateReport {
            previous_epoch: self.epoch,
            new_epoch: next.epoch,
            added_key_ids,
            retired_key_ids,
            newly_revoked_key_ids,
            active_key_ids: next.keys.keys().cloned().collect(),
            revoked_key_ids: next.revoked_key_ids.iter().cloned().collect(),
        };
        *self = next;
        Ok(report)
    }
}

/// Load the persisted trust store (if present), apply an out-of-band authorized update
/// fail-closed, and persist atomically (`0o600` temp -> `fsync` -> `rename` -> dir `fsync`).
pub fn update_persisted_trust_store(
    store_path: &Path,
    update_bytes: &[u8],
    source: TrustUpdateSource<'_>,
) -> Result<(PackageTrustStore, TrustStoreUpdateReport), String> {
    let mut store = match std::fs::symlink_metadata(store_path) {
        Ok(meta) => {
            if meta.file_type().is_symlink() || !meta.file_type().is_file() {
                return Err(format!(
                    "refusing non-regular trust store path {}",
                    store_path.display()
                ));
            }
            PackageTrustStore::load_from_file(store_path)?
        }
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => PackageTrustStore::new(),
        Err(e) => {
            return Err(format!(
                "cannot inspect trust store {}: {e}",
                store_path.display()
            ))
        }
    };
    let report = store.apply_authorized_update(update_bytes, source)?;
    store.save_atomic_monotonic(store_path)?;
    Ok((store, report))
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

impl VerifiedPackageMedia {
    /// Re-check trust-store validity (including revocation) before acting on a
    /// previously verified or pinned package.
    pub fn reverify_trust(&self, trust_store: &PackageTrustStore) -> Result<(), String> {
        trust_store
            .get_active(&self.key_id, &self.manifest.package_id)
            .map(|_| ())
    }
}

#[derive(Debug, Clone)]
pub struct VerifiedUpgradePackage {
    pub entry: UpgradeDiscEntry,
    pub admission: PackageAdmissionDecision,
    pub payloads: Vec<VerifiedPayload>,
}

#[derive(Debug, Clone)]
pub struct VerifiedUpgradeDisc {
    pub catalog: UpgradeDiscCatalog,
    pub current_os_version: SheepStationOsVersion,
    pub target_os_version: SheepStationOsVersion,
    pub key_id: String,
    pub admission: PackageAdmissionDecision,
    pub packages: Vec<VerifiedUpgradePackage>,
    pub pinned_media_path: PathBuf,
    pub image_sha256: String,
}

impl VerifiedUpgradeDisc {
    /// Re-check trust-store validity (including revocation) before acting on a
    /// previously verified or pinned Upgrade Disc.
    pub fn reverify_trust(&self, trust_store: &PackageTrustStore) -> Result<(), String> {
        trust_store
            .get_active(&self.key_id, &self.catalog.disc_id)
            .map(|_| ())
    }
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

/// Detect the Mac's current SheepStation OS version strictly from host-verified
/// `VmProfile` metadata and host-owned receipts whose files are on the disk now.
/// Guest-writable `Preferences:SheepStation Receipts:` is never read as authority.
pub fn detect_installed_os_version(
    profile: &VmProfile,
    vm_dir: &Path,
) -> Result<SheepStationOsVersion, String> {
    require_upgrade_baseline(profile)?;
    os_version_of(&crate::installed_state::installed_on_disk(profile, vm_dir)?)
}

/// The SheepStation OS version these packages amount to. No OS package means Mac OS 9.2.2.
pub(crate) fn os_version_of(
    installed: &std::collections::BTreeMap<String, crate::package_install::PackageInstalledReceipt>,
) -> Result<SheepStationOsVersion, String> {
    installed
        .get(SHEEPSTATION_OS_PACKAGE_ID)
        .map_or(Ok(SheepStationOsVersion::V9_2_2), |receipt| {
            SheepStationOsVersion::from_receipt(&receipt.version)
        })
}

/// Refuse a Mac that was never a Mac OS 9.2.2 NewWorld install.
pub(crate) fn require_upgrade_baseline(profile: &VmProfile) -> Result<(), String> {
    if !profile.is_installed_newworld() {
        return Err("SheepStation Upgrade Disc requires an installed NewWorld Mac".into());
    }
    if crate::native_target::NativeTarget::declared(profile.os_target.as_deref())
        != Ok(crate::native_target::NativeTarget::MacOs922)
    {
        return Err("SheepStation Upgrade Disc requires a Mac OS 9.2.2 target Mac".into());
    }
    if let Some(observed) = profile.os_version.as_deref() {
        if observed != "Mac OS 9.2.2" {
            return Err(format!(
                "SheepStation Upgrade Disc requires Mac OS 9.2.2 baseline (observed {observed:?})"
            ));
        }
    }
    Ok(())
}

pub const OS_PACKAGE_STAYS: &str = "SheepStation OS cannot be removed from a Mac. To go back to an \
    earlier version, restore a disk backup made before the upgrade.";

/// Enforce forward-only OS upgrades. Jumping over a release is allowed; the same release or an
/// older one is refused with a step the user can take.
pub fn validate_forward_os_upgrade(
    current: SheepStationOsVersion,
    target: SheepStationOsVersion,
) -> Result<(), String> {
    const GO_BACK: &str =
        "To go back to an earlier version, restore a disk backup made before the upgrade.";
    match target.cmp(&current) {
        std::cmp::Ordering::Greater => Ok(()),
        std::cmp::Ordering::Equal => Err(format!(
            "This Mac already has SheepStation OS {current}, the version on this app's Upgrade \
             Disc. Newer versions come with SheepStation updates. {GO_BACK}"
        )),
        std::cmp::Ordering::Less => Err(format!(
            "This Mac has SheepStation OS {current}, and this app's Upgrade Disc has the older \
             {target}. Update SheepStation to get a newer disc. {GO_BACK}"
        )),
    }
}

/// The SheepStation OS release a disc installs, from its OS package.
///
/// `target_os_version` names only the release line, so it cannot tell Beta 1 from 9.3. It must
/// still agree with the package, because the builds that shipped Beta 1 rely on it.
pub fn upgrade_disc_os_release(
    catalog: &UpgradeDiscCatalog,
) -> Result<SheepStationOsVersion, String> {
    let os = catalog
        .packages
        .iter()
        .find(|e| e.package_id == SHEEPSTATION_OS_PACKAGE_ID && e.kind == UPGRADE_KIND_OS)
        .ok_or("Upgrade Disc has no SheepStation OS package")?;
    let release = SheepStationOsVersion::parse(&os.version)?;
    if release.final_release() != SheepStationOsVersion::parse(&catalog.target_os_version)? {
        return Err(format!(
            "Upgrade Disc OS package version {} does not belong to target_os_version {}",
            os.version, catalog.target_os_version
        ));
    }
    Ok(release)
}

/// Can this disc upgrade a Mac at `current`? The one rule behind every gate.
pub fn validate_upgrade_disc_for(
    current: SheepStationOsVersion,
    catalog: &UpgradeDiscCatalog,
) -> Result<SheepStationOsVersion, String> {
    let target = upgrade_disc_os_release(catalog)?;
    let min_os = SheepStationOsVersion::parse(&catalog.min_os_version)?;
    // A minimum names a release line, so a beta of that release meets it.
    if current.final_release() < min_os {
        return Err(format!(
            "This Upgrade Disc needs SheepStation OS {min_os} or later, and this Mac has \
             {current}. Install {min_os} first."
        ));
    }
    validate_forward_os_upgrade(current, target)?;
    Ok(target)
}

/// Verify that a `PackagePayloadDescriptor` matches the pinned `SheepBatchImage` build
/// (`SheepStation-Apps` `74e1d2086edd34e6e11198faa9aed351c8725c3d`, `SbI1` / `APPL`).
pub fn validate_pinned_sheepbatchimage_payload(
    desc: &PackagePayloadDescriptor,
) -> Result<(), String> {
    if desc.finder_metadata.file_type != SHEEPBATCHIMAGE_FILE_TYPE
        || desc.finder_metadata.creator != SHEEPBATCHIMAGE_CREATOR
    {
        return Err(format!(
            "SheepBatchImage Finder metadata mismatch: expected {SHEEPBATCHIMAGE_FILE_TYPE}/{SHEEPBATCHIMAGE_CREATOR}, got {}/{}",
            desc.finder_metadata.file_type, desc.finder_metadata.creator
        ));
    }
    if desc.data_fork_sha256 != SHEEPBATCHIMAGE_PEF_SHA256 {
        return Err(format!(
            "SheepBatchImage data_fork_sha256 mismatch: expected {SHEEPBATCHIMAGE_PEF_SHA256}, got {}",
            desc.data_fork_sha256
        ));
    }
    if desc.resource_fork_sha256 != SHEEPBATCHIMAGE_RESOURCE_SHA256 {
        return Err(format!(
            "SheepBatchImage resource_fork_sha256 mismatch: expected {SHEEPBATCHIMAGE_RESOURCE_SHA256}, got {}",
            desc.resource_fork_sha256
        ));
    }
    Ok(())
}

pub fn validate_upgrade_disc_catalog(catalog: &UpgradeDiscCatalog) -> Result<(), String> {
    if catalog.schema != UPGRADE_DISC_SCHEMA {
        return Err(format!(
            "unsupported Upgrade Disc catalog schema {:?} (expected {UPGRADE_DISC_SCHEMA:?})",
            catalog.schema
        ));
    }
    if !is_valid_package_id(&catalog.disc_id) {
        return Err(format!("invalid Upgrade Disc disc_id {:?}", catalog.disc_id));
    }
    app_updater::validate_semver(&catalog.disc_version)?;
    let target_os = SheepStationOsVersion::parse(&catalog.target_os_version)?;
    let min_os = SheepStationOsVersion::parse(&catalog.min_os_version)?;
    if min_os > target_os {
        return Err(format!(
            "Upgrade Disc min_os_version {} exceeds target_os_version {}",
            catalog.min_os_version, catalog.target_os_version
        ));
    }
    if catalog.requires_profile != crate::machine_capability::ENHANCED {
        return Err(format!(
            "Upgrade Disc requires_profile {:?} is invalid: SheepStation Upgrade Disc requires 'enhanced' capability",
            catalog.requires_profile
        ));
    }
    if !is_valid_sha256_hex(&catalog.media.image_sha256)
        || catalog.media.image_size_bytes == 0
        || catalog.media.image_size_bytes > MAX_PACKAGE_MEDIA_BYTES
        || catalog.media.volume_name.trim().is_empty()
    {
        return Err("invalid Upgrade Disc media descriptor".into());
    }
    if let Some(gt) = &catalog.guest_tools {
        if gt.disc_version == 0 {
            return Err("Upgrade Disc guest_tools.disc_version must be >= 1".into());
        }
        if gt.guest_apps_lock_commit.len() != 40
            || !gt
                .guest_apps_lock_commit
                .bytes()
                .all(|b| matches!(b, b'0'..=b'9' | b'a'..=b'f'))
        {
            return Err(format!(
                "invalid Upgrade Disc guest_tools.guest_apps_lock_commit {:?}",
                gt.guest_apps_lock_commit
            ));
        }
        if let Some(p) = gt.disc_path.as_deref() {
            if !p.starts_with('/') || p.len() < 2 {
                return Err(format!("invalid Upgrade Disc guest_tools.disc_path {p:?}"));
            }
        }
    }
    if catalog.packages.is_empty() {
        return Err("Upgrade Disc catalog must declare at least one package".into());
    }

    let mut seen_pkg_ids = HashSet::new();
    let mut seen_install = HashSet::new();
    for entry in &catalog.packages {
        if !is_valid_package_id(&entry.package_id) {
            return Err(format!("invalid Upgrade Disc package_id {:?}", entry.package_id));
        }
        if !seen_pkg_ids.insert(entry.package_id.clone()) {
            return Err(format!(
                "duplicate Upgrade Disc package_id {:?}",
                entry.package_id
            ));
        }
        app_updater::validate_semver(&entry.version)?;
        if !matches!(
            entry.kind.as_str(),
            UPGRADE_KIND_OS
                | UPGRADE_KIND_APP
                | UPGRADE_KIND_CORE_SYSTEM
                | UPGRADE_KIND_GUEST_INTEGRATION
        ) {
            return Err(format!(
                "invalid Upgrade Disc package kind {:?} for {:?}",
                entry.kind, entry.package_id
            ));
        }
        if entry.requires_profile != crate::machine_capability::ENHANCED {
            return Err(format!(
                "Upgrade Disc package {:?} requires_profile {:?} is invalid: Upgrade Disc entries require 'enhanced' capability",
                entry.package_id, entry.requires_profile
            ));
        }
        if !matches!(
            entry.restart_mode.as_str(),
            package_admission::RESTART_NONE
                | package_admission::RESTART_BATCH_SINGLE
                | package_admission::RESTART_IMMEDIATE
        ) {
            return Err(format!(
                "invalid restart_mode {:?} for {:?}",
                entry.restart_mode, entry.package_id
            ));
        }
        for dep in &entry.dependencies {
            if !is_valid_package_id(&dep.package_id) || dep.package_id == entry.package_id {
                return Err(format!(
                    "invalid package dependency {:?} in {:?}",
                    dep.package_id, entry.package_id
                ));
            }
            app_updater::validate_semver(&dep.min_version)?;
        }
        if entry.payloads.is_empty() {
            return Err(format!(
                "Upgrade Disc package {:?} must declare at least one payload",
                entry.package_id
            ));
        }
        for p in &entry.payloads {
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

        let looks_like_batch_image = entry.package_id == SHEEPBATCHIMAGE_PACKAGE_ID
            || entry.payloads.iter().any(|p| {
                p.finder_metadata.creator == SHEEPBATCHIMAGE_CREATOR
                    || (target_os == SheepStationOsVersion::V9_3
                        && (crate::mac_roman::hfsplus_fold_name(&p.install_path)
                            .ends_with("/sheepbatchimage")
                            || crate::mac_roman::hfsplus_fold_name(&p.source_path)
                                .ends_with("/sheepbatchimage")))
            });
        if looks_like_batch_image {
            if entry.package_id != SHEEPBATCHIMAGE_PACKAGE_ID {
                return Err(format!(
                    "SheepBatchImage payload must use package_id {SHEEPBATCHIMAGE_PACKAGE_ID:?} (got {:?})",
                    entry.package_id
                ));
            }
            if entry.payloads.len() != 1 {
                return Err(format!(
                    "SheepBatchImage package {:?} must declare exactly 1 pinned payload (got {})",
                    entry.package_id,
                    entry.payloads.len()
                ));
            }
            validate_pinned_sheepbatchimage_payload(&entry.payloads[0])?;
        }
    }
    upgrade_disc_os_release(catalog).map(|_| ())
}

/// Verifies a detached Upgrade Disc catalog + ECDSA P-256 signature under `SSPKG-UPGRADE-DISC-V1`.
pub fn verify_detached_upgrade_disc(
    catalog_bytes: &[u8],
    sig_bytes: &[u8],
    expected_context: Option<&str>,
    trust_store: &PackageTrustStore,
) -> Result<(UpgradeDiscCatalog, String), String> {
    if catalog_bytes.len() > MAX_MANIFEST_BYTES || sig_bytes.len() > MAX_MANIFEST_BYTES {
        return Err("Upgrade Disc catalog or signature exceeds size bound".into());
    }
    let sig: SheepPkgV2Signature = serde_json::from_slice(sig_bytes)
        .map_err(|e| format!("Upgrade Disc signature envelope is unreadable: {e}"))?;
    if sig.schema != SHEEPPKG_V2_SIG_SCHEMA {
        return Err(format!(
            "unsupported Upgrade Disc signature schema {:?}",
            sig.schema
        ));
    }
    if sig.algorithm != SHEEPPKG_V2_SIG_ALGORITHM {
        return Err(format!(
            "unsupported Upgrade Disc signature algorithm {:?}",
            sig.algorithm
        ));
    }
    let required_ctx = expected_context.unwrap_or(UPGRADE_DISC_SIGNING_CONTEXT);
    if sig.context != required_ctx {
        return Err(format!(
            "Upgrade Disc signature context mismatch: got {:?}, expected {required_ctx:?}",
            sig.context
        ));
    }
    let actual_manifest_sha = sha256_hex(catalog_bytes);
    if sig.manifest_sha256 != actual_manifest_sha {
        return Err("Upgrade Disc signature manifest_sha256 does not match catalog bytes".into());
    }

    let catalog: UpgradeDiscCatalog = serde_json::from_slice(catalog_bytes)
        .map_err(|e| format!("Upgrade Disc catalog is unreadable: {e}"))?;
    validate_upgrade_disc_catalog(&catalog)?;

    let key = trust_store.get_active(&sig.key_id, &catalog.disc_id)?;
    let der_sig = decode_base64_standard(&sig.signature_der_b64)?;
    let digest = signing_digest(&sig.context, &sig.key_id, catalog_bytes);
    verify_p256_sha256_digest(&key.pubkey_x963, &digest, &der_sig)?;

    Ok((catalog, sig.key_id))
}

/// Verifies an Upgrade Disc catalog against an exact release-pinned lowercase SHA-256 digest
/// without requiring any ECDSA P-256 signing key.
pub fn verify_pinned_upgrade_disc_catalog(
    catalog_bytes: &[u8],
    expected_catalog_sha256: &str,
) -> Result<UpgradeDiscCatalog, String> {
    if catalog_bytes.is_empty() || catalog_bytes.len() > MAX_MANIFEST_BYTES {
        return Err("Upgrade Disc catalog is empty or exceeds size bound".into());
    }
    if !is_valid_sha256_hex(expected_catalog_sha256) {
        return Err(
            "expected Upgrade Disc catalog SHA-256 must be 64 lowercase hex characters".into(),
        );
    }
    let actual_sha = sha256_hex(catalog_bytes);
    if actual_sha != expected_catalog_sha256 {
        return Err(format!(
            "Upgrade Disc catalog SHA-256 mismatch: expected {expected_catalog_sha256}, got {actual_sha}"
        ));
    }
    let catalog: UpgradeDiscCatalog = serde_json::from_slice(catalog_bytes)
        .map_err(|e| format!("Upgrade Disc catalog is unreadable: {e}"))?;
    validate_upgrade_disc_catalog(&catalog)?;
    Ok(catalog)
}

fn build_disc_admission_manifest(catalog: &UpgradeDiscCatalog) -> PackageManifest {
    PackageManifest {
        package_id: catalog.disc_id.clone(),
        version: catalog.disc_version.clone(),
        min_os_version: Some(OS_VERSION_9_2_2.to_string()),
        requires_profile: catalog.requires_profile.clone(),
        requires_host_caps: catalog.requires_host_caps.clone(),
        restart_mode: Some(package_admission::RESTART_NONE.to_string()),
        data_fork_sha256: None,
        resource_fork_sha256: None,
    }
}

/// Full host-side verification, forward-only OS upgrade admission, offline payload
/// inspection, and TOCTOU-free read-only pinning of a release-pinned SHA-256
/// SheepStation Upgrade Disc (zero ECDSA P-256 private keys required).
pub fn verify_and_pin_pinned_upgrade_disc(
    profile: &VmProfile,
    vm_dir: &Path,
    media_path: &Path,
    catalog_bytes: &[u8],
    expected_catalog_sha256: &str,
    ctx: &PackageAdmissionContext,
    sealed_dir: &Path,
) -> Result<VerifiedUpgradeDisc, String> {
    let catalog = verify_pinned_upgrade_disc_catalog(catalog_bytes, expected_catalog_sha256)?;
    let (current_os, target_os) = precheck_upgrade_disc_target(profile, vm_dir, &catalog)?;
    let disc_admission_manifest = build_disc_admission_manifest(&catalog);
    let admission =
        package_admission::admit_package(profile, &disc_admission_manifest, &ctx.host_caps)?;
    verify_and_pin_upgrade_disc_verified(
        profile,
        media_path,
        catalog,
        current_os,
        target_os,
        UPGRADE_DISC_PINNED_SHA256_KEY_ID.to_string(),
        admission,
        ctx,
        sealed_dir,
    )
}

/// Full host-side verification, forward-only OS upgrade admission, offline payload
/// inspection, and TOCTOU-free read-only pinning of a signed SheepStation Upgrade Disc.
pub fn verify_and_pin_upgrade_disc(
    profile: &VmProfile,
    vm_dir: &Path,
    media_path: &Path,
    catalog_bytes: &[u8],
    sig_bytes: &[u8],
    trust_store: &PackageTrustStore,
    ctx: &PackageAdmissionContext,
    sealed_dir: &Path,
) -> Result<VerifiedUpgradeDisc, String> {
    let expected_ctx = ctx
        .expected_context
        .as_deref()
        .unwrap_or(UPGRADE_DISC_SIGNING_CONTEXT);
    let (catalog, key_id) =
        verify_detached_upgrade_disc(catalog_bytes, sig_bytes, Some(expected_ctx), trust_store)?;
    let (current_os, target_os) = precheck_upgrade_disc_target(profile, vm_dir, &catalog)?;
    let disc_admission_manifest = build_disc_admission_manifest(&catalog);
    let admission = admit_package_with_trust(
        profile,
        &disc_admission_manifest,
        &ctx.host_caps,
        &key_id,
        trust_store,
    )?;
    verify_and_pin_upgrade_disc_verified(
        profile,
        media_path,
        catalog,
        current_os,
        target_os,
        key_id,
        admission,
        ctx,
        sealed_dir,
    )
}

fn precheck_upgrade_disc_target(
    profile: &VmProfile,
    vm_dir: &Path,
    catalog: &UpgradeDiscCatalog,
) -> Result<(SheepStationOsVersion, SheepStationOsVersion), String> {
    if crate::machine_capability::effective(profile) != crate::machine_capability::ENHANCED {
        return Err(
            "SheepStation Upgrade Disc requires the enhanced capability profile on this Mac. Opt in under Mac Settings before installing."
                .into(),
        );
    }

    let current_os = detect_installed_os_version(profile, vm_dir)?;
    let target_os = validate_upgrade_disc_for(current_os, catalog)?;
    Ok((current_os, target_os))
}

#[allow(clippy::too_many_arguments)]
fn verify_and_pin_upgrade_disc_verified(
    profile: &VmProfile,
    media_path: &Path,
    catalog: UpgradeDiscCatalog,
    current_os: SheepStationOsVersion,
    target_os: SheepStationOsVersion,
    key_id: String,
    admission: PackageAdmissionDecision,
    ctx: &PackageAdmissionContext,
    sealed_dir: &Path,
) -> Result<VerifiedUpgradeDisc, String> {

    let media_bytes =
        read_regular_file_nofollow_bounded(media_path, catalog.media.image_size_bytes)?;
    let actual_image_sha = sha256_hex(&media_bytes);
    if actual_image_sha != catalog.media.image_sha256 {
        return Err(format!(
            "Upgrade Disc media SHA-256 mismatch: expected {}, got {actual_image_sha}",
            catalog.media.image_sha256
        ));
    }

    let mut verified_packages = Vec::with_capacity(catalog.packages.len());
    for entry in &catalog.packages {
        if entry.package_id == SHEEPBATCHIMAGE_PACKAGE_ID {
            if entry.payloads.len() != 1 {
                return Err("SheepBatchImage package must declare exactly 1 pinned payload".into());
            }
            validate_pinned_sheepbatchimage_payload(&entry.payloads[0])?;
        }
        let entry_manifest = PackageManifest {
            package_id: entry.package_id.clone(),
            version: entry.version.clone(),
            min_os_version: Some(OS_VERSION_9_2_2.to_string()),
            requires_profile: entry.requires_profile.clone(),
            requires_host_caps: entry.requires_host_caps.clone(),
            restart_mode: Some(entry.restart_mode.clone()),
            data_fork_sha256: entry.payloads.first().map(|p| p.data_fork_sha256.clone()),
            resource_fork_sha256: entry.payloads.first().map(|p| p.resource_fork_sha256.clone()),
        };
        let entry_admission = package_admission::admit_package(profile, &entry_manifest, &ctx.host_caps)?;

        for dep in &entry.dependencies {
            // The disc can bring the package itself. The install checks this again for the
            // packages that were selected.
            let on_disc = catalog.packages.iter().find(|p| p.package_id == dep.package_id);
            if on_disc.is_some_and(|p| {
                app_updater::compare_semver(&p.version, &dep.min_version)
                    .is_ok_and(std::cmp::Ordering::is_ge)
            }) {
                continue;
            }
            let Some(have) = ctx.installed_versions.get(&dep.package_id) else {
                return Err(format!(
                    "missing required dependency '{}' (>= {}) for '{}'",
                    dep.package_id, dep.min_version, entry.package_id
                ));
            };
            if app_updater::compare_semver(have, &dep.min_version)? == std::cmp::Ordering::Less {
                return Err(format!(
                    "dependency '{}' version {} is below required {}",
                    dep.package_id, have, dep.min_version
                ));
            }
        }

        let mut payloads = Vec::with_capacity(entry.payloads.len());
        for desc in &entry.payloads {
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

        verified_packages.push(VerifiedUpgradePackage {
            entry: entry.clone(),
            admission: entry_admission,
            payloads,
        });
    }

    let pinned_media_path =
        pin_immutable_media_copy(sealed_dir, &actual_image_sha, &media_bytes)?;

    Ok(VerifiedUpgradeDisc {
        catalog,
        current_os_version: current_os,
        target_os_version: target_os,
        key_id,
        admission,
        packages: verified_packages,
        pinned_media_path,
        image_sha256: actual_image_sha,
    })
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
            if let Some(item) =
                crate::hfsplus_pkg_fs::find_hfsplus_file_folded(&mut vol, reader, target_path)?
            {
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
    let admission = admit_package_with_trust(
        profile,
        &admission_manifest,
        &ctx.host_caps,
        &key_id,
        trust_store,
    )?;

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

        pub fn persisted_key(
            &self,
            added_epoch: u64,
            allowed_packages: Option<Vec<String>>,
        ) -> PersistedTrustedKey {
            PersistedTrustedKey {
                key_id: self.key_id.clone(),
                pubkey_x963_hex: encode_pubkey_x963_lower_hex(&self.pub_x963),
                allowed_packages,
                added_epoch,
            }
        }

        pub fn root_authority(&self) -> TrustUpdateRootAuthority {
            TrustUpdateRootAuthority {
                root_key_id: self.key_id.clone(),
                pubkey_x963: self.pub_x963,
            }
        }

        pub fn sign_trust_store(
            &self,
            store: &PersistedPackageTrustStore,
        ) -> Result<(Vec<u8>, Vec<u8>), String> {
            let bytes = serde_json::to_vec_pretty(store).map_err(|e| e.to_string())?;
            let sig = self.sign_manifest(SHEEPPKG_TRUST_UPDATE_CONTEXT, &bytes)?;
            Ok((bytes, sig))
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

    /// Build a synthetic APM + HFS+ Upgrade Disc image containing multiple files (creating
    /// any required parent directories) without mounting.
    pub fn build_test_upgrade_disc_image(
        dest_image: &Path,
        files: &[crate::hfsplus_pkg_fs::HfsPlusFileSpec<'_>],
    ) -> Result<(), String> {
        crate::hfsplus_pkg_fs::test_support::write_synthetic_hfsplus_system_image_sized(
            dest_image, 512,
        );
        for spec in files {
            if let Some(slash) = spec.install_path.rfind('/') {
                if slash > 0 {
                    crate::hfsplus_pkg_fs::ensure_folder(
                        dest_image,
                        &spec.install_path[..slash],
                    )?;
                }
            }
            crate::hfsplus_pkg_fs::install_file(dest_image, spec)?;
        }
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

    #[test]
    fn trust_store_schema_validation_rollback_and_fault_injection_controls() {
        let dir = crate::test_support::TempDir::new("ss-trust-store-xplat");
        let store_path = dir.path().join("sheeppkg-v2-trust.json");

        let mut raw_pub_a = [0xabu8; 65];
        raw_pub_a[0] = 0x04;
        let hex_a = encode_pubkey_x963_lower_hex(&raw_pub_a);
        assert_eq!(hex_a.len(), 130);
        assert!(hex_a.starts_with("04"));

        // 1. Valid schema persists atomically with 0o600 permissions and round-trips cleanly.
        let mut store = PackageTrustStore::from_persisted(PersistedPackageTrustStore {
            schema: SHEEPPKG_TRUST_STORE_SCHEMA.into(),
            epoch: 2,
            keys: vec![PersistedTrustedKey {
                key_id: "prod-k1".into(),
                pubkey_x963_hex: hex_a.clone(),
                allowed_packages: Some(vec!["org.sheepstation.sheepcount".into()]),
                added_epoch: 1,
            }],
            revoked_key_ids: vec!["compromised-k0".into()],
        })
        .unwrap();
        store.save_atomic_monotonic(&store_path).unwrap();
        #[cfg(unix)]
        {
            let mode = std::fs::metadata(&store_path).unwrap().permissions().mode() & 0o777;
            assert_eq!(mode, 0o600, "trust store file must be 0o600");
        }
        let reloaded = PackageTrustStore::load_from_file(&store_path).unwrap();
        assert_eq!(reloaded.epoch(), 2);
        assert!(reloaded.is_revoked("compromised-k0"));
        assert!(reloaded
            .get_active("prod-k1", "org.sheepstation.sheepcount")
            .is_ok());
        assert!(reloaded
            .get_active("prod-k1", "org.sheepstation.other")
            .is_err());
        assert!(reloaded
            .get_active("compromised-k0", "org.sheepstation.sheepcount")
            .is_err());

        // 2. Rollback to epoch < current_epoch and dropping revoked_key_ids fail closed.
        let rollback_store = PackageTrustStore::from_persisted(PersistedPackageTrustStore {
            schema: SHEEPPKG_TRUST_STORE_SCHEMA.into(),
            epoch: 1,
            keys: vec![],
            revoked_key_ids: vec!["compromised-k0".into()],
        })
        .unwrap();
        assert!(rollback_store.save_atomic_monotonic(&store_path).is_err());

        let unrevoke_store = PackageTrustStore::from_persisted(PersistedPackageTrustStore {
            schema: SHEEPPKG_TRUST_STORE_SCHEMA.into(),
            epoch: 3,
            keys: vec![],
            revoked_key_ids: vec![],
        })
        .unwrap();
        assert!(unrevoke_store.save_atomic_monotonic(&store_path).is_err());

        // Re-inserting a revoked key_id in memory also fails closed.
        assert!(store
            .insert(TrustedPackageKey {
                key_id: "compromised-k0".into(),
                pubkey_x963: raw_pub_a,
                allowed_packages: None,
                revoked: false,
            })
            .is_err());

        // 3. Reject unknown fields, unknown schema, truncated/corrupt JSON, duplicate key_id,
        // uppercase hex, wrong prefix, and added_epoch > epoch.
        let bad_payloads = [
            // Unknown top-level field
            format!(
                r#"{{"schema":"{SHEEPPKG_TRUST_STORE_SCHEMA}","epoch":2,"keys":[],"revoked_key_ids":[],"extra":true}}"#
            ),
            // Unknown nested key field
            format!(
                r#"{{"schema":"{SHEEPPKG_TRUST_STORE_SCHEMA}","epoch":2,"keys":[{{"key_id":"k","pubkey_x963_hex":"{hex_a}","added_epoch":1,"note":"x"}}],"revoked_key_ids":[]}}"#
            ),
            // Unknown schema
            r#"{"schema":"sheepstation-sheeppkg-trust/99","epoch":2,"keys":[],"revoked_key_ids":[]}"#.into(),
            // Truncated JSON
            format!(r#"{{"schema":"{SHEEPPKG_TRUST_STORE_SCHEMA}","epoch":2,"ke"#),
            // Duplicate key_id
            format!(
                r#"{{"schema":"{SHEEPPKG_TRUST_STORE_SCHEMA}","epoch":2,"keys":[{{"key_id":"dup","pubkey_x963_hex":"{hex_a}","added_epoch":1}},{{"key_id":"dup","pubkey_x963_hex":"{hex_a}","added_epoch":2}}],"revoked_key_ids":[]}}"#
            ),
            // Uppercase hex rejected
            format!(
                r#"{{"schema":"{SHEEPPKG_TRUST_STORE_SCHEMA}","epoch":2,"keys":[{{"key_id":"upper","pubkey_x963_hex":"{}","added_epoch":1}}],"revoked_key_ids":[]}}"#,
                hex_a.to_ascii_uppercase()
            ),
            // Wrong prefix (02 instead of 04) rejected
            format!(
                r#"{{"schema":"{SHEEPPKG_TRUST_STORE_SCHEMA}","epoch":2,"keys":[{{"key_id":"comp","pubkey_x963_hex":"02{}","added_epoch":1}}],"revoked_key_ids":[]}}"#,
                &hex_a[2..]
            ),
            // added_epoch > epoch rejected
            format!(
                r#"{{"schema":"{SHEEPPKG_TRUST_STORE_SCHEMA}","epoch":2,"keys":[{{"key_id":"future","pubkey_x963_hex":"{hex_a}","added_epoch":9}}],"revoked_key_ids":[]}}"#
            ),
        ];
        for (idx, bad_json) in bad_payloads.iter().enumerate() {
            let bad_path = dir.path().join(format!("bad-{idx}.json"));
            std::fs::write(&bad_path, bad_json).unwrap();
            assert!(
                PackageTrustStore::load_from_file(&bad_path).is_err(),
                "bad payload #{idx} must fail closed: {bad_json}"
            );
        }

        // 4. Reject package-disc or package-key update sources fail-closed.
        let mut s_copy = reloaded.clone();
        assert!(s_copy
            .apply_authorized_update(
                b"{}",
                TrustUpdateSource::PackageDisc {
                    disc_package_id: "org.sheepstation.sheepcount",
                },
            )
            .is_err());
        assert!(s_copy
            .apply_authorized_update(
                b"{}",
                TrustUpdateSource::PackageSigningKey {
                    signer_key_id: "prod-k1",
                },
            )
            .is_err());

        // 5. Interrupted trust store save fault-injection leaves original intact and fail-closed.
        let before_bytes = std::fs::read(&store_path).unwrap();
        let next_store = PackageTrustStore::from_persisted(PersistedPackageTrustStore {
            schema: SHEEPPKG_TRUST_STORE_SCHEMA.into(),
            epoch: 3,
            keys: vec![PersistedTrustedKey {
                key_id: "prod-k1".into(),
                pubkey_x963_hex: hex_a,
                allowed_packages: Some(vec!["org.sheepstation.sheepcount".into()]),
                added_epoch: 1,
            }],
            revoked_key_ids: vec!["compromised-k0".into()],
        })
        .unwrap();

        for stage in [
            "trust-write",
            "trust-truncate-write",
            "trust-crash-mid-write",
            "trust-sync",
            "trust-rename",
            "trust-dir-sync",
        ] {
            set_trust_store_fault(Some(stage));
            let res = next_store.save_atomic_monotonic(&store_path);
            set_trust_store_fault(None);
            if stage == "trust-dir-sync" {
                // Rename already happened before dir-sync fault; restore epoch 2 store for next check.
                assert!(res.is_err());
                let loaded = PackageTrustStore::load_from_file(&store_path).unwrap();
                assert_eq!(loaded.epoch(), 3);
                std::fs::write(&store_path, &before_bytes).unwrap();
                continue;
            }
            assert!(res.is_err(), "stage {stage} should abort save");
            assert_eq!(
                std::fs::read(&store_path).unwrap(),
                before_bytes,
                "stage {stage} must leave live trust store untouched"
            );
            assert_eq!(
                PackageTrustStore::load_from_file(&store_path)
                    .unwrap()
                    .epoch(),
                2
            );
        }

        // Verify the leftover truncated .tmp file from trust-crash-mid-write itself fails closed!
        let leftover_tmps: Vec<PathBuf> = std::fs::read_dir(dir.path())
            .unwrap()
            .filter_map(|e| e.ok().map(|x| x.path()))
            .filter(|p| {
                p.file_name()
                    .and_then(|s| s.to_str())
                    .is_some_and(|s| s.starts_with(".sheeppkg-v2-trust.json.") && s.ends_with(".tmp"))
            })
            .collect();
        assert_eq!(leftover_tmps.len(), 1);
        assert!(PackageTrustStore::load_from_file(&leftover_tmps[0]).is_err());

        // Symlink trust store path must also be refused.
        #[cfg(unix)]
        {
            let link_path = dir.path().join("link-trust.json");
            std::os::unix::fs::symlink(&store_path, &link_path).unwrap();
            assert!(PackageTrustStore::load_from_file(&link_path).is_err());
            assert!(next_store.save_atomic(&link_path).is_err());
        }
    }

    #[test]
    #[cfg(target_os = "macos")]
    fn key_custody_rehearsals_rotation_lost_compromise_and_offline_mac() {
        let dir = crate::test_support::TempDir::new("ss-key-custody-rehearsals");
        let enhanced_mac = test_profile(Some("enhanced"));

        // Ephemeral out-of-band root authority (maintainer ceremony stand-in for test ONLY).
        let root_kp = test_support::EphemeralTestKeypair::generate("ephemeral-root-auth").unwrap();
        let root_auth = root_kp.root_authority();

        let mut transcript = Vec::<serde_json::Value>::new();

        // ------------------------------------------------------------------
        // Rehearsal 1: Planned Key Rotation (Epoch 1 -> Epoch 2 overlap -> Epoch 3 retire)
        // ------------------------------------------------------------------
        {
            let rdir = dir.path().join("rehearsal-1-planned-rotation");
            std::fs::create_dir_all(&rdir).unwrap();
            let trust_path = rdir.join("sheeppkg-v2-trust.json");
            let sealed = rdir.join("sealed");

            let k_old = test_support::EphemeralTestKeypair::generate("pkg-2026-q4").unwrap();
            let k_new = test_support::EphemeralTestKeypair::generate("pkg-2027-q1").unwrap();

            std::fs::create_dir_all(rdir.join("pkg-old")).unwrap();
            std::fs::create_dir_all(rdir.join("pkg-new")).unwrap();
            let (img_old, m_old, sig_old, _, _) =
                build_signed_fixture(&rdir.join("pkg-old"), &k_old, "enhanced", "9.3.0", vec![]);
            let (img_new, m_new, sig_new, _, _) =
                build_signed_fixture(&rdir.join("pkg-new"), &k_new, "enhanced", "9.3.1", vec![]);

            // Epoch 1: k_old active
            let p1 = PersistedPackageTrustStore {
                schema: SHEEPPKG_TRUST_STORE_SCHEMA.into(),
                epoch: 1,
                keys: vec![k_old.persisted_key(1, None)],
                revoked_key_ids: vec![],
            };
            let (u1, su1) = root_kp.sign_trust_store(&p1).unwrap();
            let (s1, rep1) = update_persisted_trust_store(
                &trust_path,
                &u1,
                TrustUpdateSource::OutOfBandRoot {
                    authority: &root_auth,
                    sig_bytes: &su1,
                },
            )
            .unwrap();
            assert_eq!(rep1.new_epoch, 1);
            assert!(verify_and_pin_package_media(
                &enhanced_mac,
                &img_old,
                &m_old,
                &sig_old,
                &s1,
                &PackageAdmissionContext::default(),
                &sealed,
            )
            .is_ok());

            // Epoch 2: dual-key overlap (k_old + k_new)
            let p2 = PersistedPackageTrustStore {
                schema: SHEEPPKG_TRUST_STORE_SCHEMA.into(),
                epoch: 2,
                keys: vec![k_old.persisted_key(1, None), k_new.persisted_key(2, None)],
                revoked_key_ids: vec![],
            };
            let (u2, su2) = root_kp.sign_trust_store(&p2).unwrap();
            let (s2, rep2) = update_persisted_trust_store(
                &trust_path,
                &u2,
                TrustUpdateSource::OutOfBandRoot {
                    authority: &root_auth,
                    sig_bytes: &su2,
                },
            )
            .unwrap();
            assert_eq!(rep2.added_key_ids, vec!["pkg-2027-q1"]);
            assert!(verify_and_pin_package_media(
                &enhanced_mac,
                &img_old,
                &m_old,
                &sig_old,
                &s2,
                &PackageAdmissionContext::default(),
                &sealed,
            )
            .is_ok());
            assert!(verify_and_pin_package_media(
                &enhanced_mac,
                &img_new,
                &m_new,
                &sig_new,
                &s2,
                &PackageAdmissionContext::default(),
                &sealed,
            )
            .is_ok());

            // Epoch 3: retire k_old cleanly (not revoked, just retired)
            let p3 = PersistedPackageTrustStore {
                schema: SHEEPPKG_TRUST_STORE_SCHEMA.into(),
                epoch: 3,
                keys: vec![k_new.persisted_key(2, None)],
                revoked_key_ids: vec![],
            };
            let (u3, su3) = root_kp.sign_trust_store(&p3).unwrap();
            let (s3, rep3) = update_persisted_trust_store(
                &trust_path,
                &u3,
                TrustUpdateSource::OutOfBandRoot {
                    authority: &root_auth,
                    sig_bytes: &su3,
                },
            )
            .unwrap();
            assert_eq!(rep3.retired_key_ids, vec!["pkg-2026-q4"]);
            assert!(rep3.revoked_key_ids.is_empty());
            assert!(verify_and_pin_package_media(
                &enhanced_mac,
                &img_old,
                &m_old,
                &sig_old,
                &s3,
                &PackageAdmissionContext::default(),
                &sealed,
            )
            .is_err());
            assert!(verify_and_pin_package_media(
                &enhanced_mac,
                &img_new,
                &m_new,
                &sig_new,
                &s3,
                &PackageAdmissionContext::default(),
                &sealed,
            )
            .is_ok());
            transcript.push(serde_json::json!({
                "rehearsal": "planned_rotation",
                "status": "PASS",
                "final_epoch": s3.epoch(),
                "retired_key_ids": rep3.retired_key_ids,
                "active_key_ids": rep3.active_key_ids,
            }));
        }

        // ------------------------------------------------------------------
        // Rehearsal 2: Lost Key Recovery (Epoch 1 -> Epoch 2 replacement without old sig)
        // ------------------------------------------------------------------
        {
            let rdir = dir.path().join("rehearsal-2-lost-key");
            std::fs::create_dir_all(&rdir).unwrap();
            let trust_path = rdir.join("sheeppkg-v2-trust.json");
            let sealed = rdir.join("sealed");

            let k_lost = test_support::EphemeralTestKeypair::generate("pkg-lost-key").unwrap();
            let k_rec = test_support::EphemeralTestKeypair::generate("pkg-recovery-key").unwrap();

            let p1 = PersistedPackageTrustStore {
                schema: SHEEPPKG_TRUST_STORE_SCHEMA.into(),
                epoch: 1,
                keys: vec![k_lost.persisted_key(1, None)],
                revoked_key_ids: vec![],
            };
            let (u1, su1) = root_kp.sign_trust_store(&p1).unwrap();
            update_persisted_trust_store(
                &trust_path,
                &u1,
                TrustUpdateSource::OutOfBandRoot {
                    authority: &root_auth,
                    sig_bytes: &su1,
                },
            )
            .unwrap();

            // Lost key cannot sign anything anymore; out-of-band root installs k_rec and retires k_lost.
            let p2 = PersistedPackageTrustStore {
                schema: SHEEPPKG_TRUST_STORE_SCHEMA.into(),
                epoch: 2,
                keys: vec![k_rec.persisted_key(2, None)],
                revoked_key_ids: vec![],
            };
            let (u2, su2) = root_kp.sign_trust_store(&p2).unwrap();
            let (s2, rep2) = update_persisted_trust_store(
                &trust_path,
                &u2,
                TrustUpdateSource::OutOfBandRoot {
                    authority: &root_auth,
                    sig_bytes: &su2,
                },
            )
            .unwrap();
            std::fs::create_dir_all(rdir.join("pkg-rec")).unwrap();
            std::fs::create_dir_all(rdir.join("pkg-lost")).unwrap();
            let (img_rec, m_rec, sig_rec, _, _) =
                build_signed_fixture(&rdir.join("pkg-rec"), &k_rec, "enhanced", "9.3.1", vec![]);
            let (img_lost, m_lost, sig_lost, _, _) =
                build_signed_fixture(&rdir.join("pkg-lost"), &k_lost, "enhanced", "9.3.0", vec![]);

            assert!(verify_and_pin_package_media(
                &enhanced_mac,
                &img_rec,
                &m_rec,
                &sig_rec,
                &s2,
                &PackageAdmissionContext::default(),
                &sealed,
            )
            .is_ok());
            assert!(verify_and_pin_package_media(
                &enhanced_mac,
                &img_lost,
                &m_lost,
                &sig_lost,
                &s2,
                &PackageAdmissionContext::default(),
                &sealed,
            )
            .is_err());
            // Rollback to epoch 1 must be refused.
            assert!(update_persisted_trust_store(
                &trust_path,
                &u1,
                TrustUpdateSource::OutOfBandRoot {
                    authority: &root_auth,
                    sig_bytes: &su1,
                },
            )
            .is_err());
            transcript.push(serde_json::json!({
                "rehearsal": "lost_key_recovery",
                "status": "PASS",
                "final_epoch": s2.epoch(),
                "retired_key_ids": rep2.retired_key_ids,
                "active_key_ids": rep2.active_key_ids,
            }));
        }

        // ------------------------------------------------------------------
        // Rehearsal 3: Suspected Compromise + Revocation (including cached/pinned rejection)
        // ------------------------------------------------------------------
        {
            let rdir = dir.path().join("rehearsal-3-compromise");
            std::fs::create_dir_all(&rdir).unwrap();
            let trust_path = rdir.join("sheeppkg-v2-trust.json");
            let sealed = rdir.join("sealed");

            let k_bad = test_support::EphemeralTestKeypair::generate("pkg-compromised").unwrap();
            let k_clean = test_support::EphemeralTestKeypair::generate("pkg-clean-2027").unwrap();

            let p1 = PersistedPackageTrustStore {
                schema: SHEEPPKG_TRUST_STORE_SCHEMA.into(),
                epoch: 1,
                keys: vec![k_bad.persisted_key(1, None)],
                revoked_key_ids: vec![],
            };
            let (u1, su1) = root_kp.sign_trust_store(&p1).unwrap();
            let (s1, _) = update_persisted_trust_store(
                &trust_path,
                &u1,
                TrustUpdateSource::OutOfBandRoot {
                    authority: &root_auth,
                    sig_bytes: &su1,
                },
            )
            .unwrap();

            // Verify & pin media BEFORE compromise is discovered, populating `sealed/<sha>.img`.
            std::fs::create_dir_all(rdir.join("pkg-bad")).unwrap();
            let (img_bad, m_bad, sig_bad, _, _) =
                build_signed_fixture(&rdir.join("pkg-bad"), &k_bad, "enhanced", "9.3.0", vec![]);
            let pinned_before_revocation = verify_and_pin_package_media(
                &enhanced_mac,
                &img_bad,
                &m_bad,
                &sig_bad,
                &s1,
                &PackageAdmissionContext::default(),
                &sealed,
            )
            .unwrap();
            assert!(pinned_before_revocation.pinned_media_path.exists());

            // Attacker tries: (a) disc-sourced trust update, (b) package-key-signed update,
            // (c) self-signed PersistedPackageTrustStore signed by k_bad, (d) wrong context.
            let p_evil = PersistedPackageTrustStore {
                schema: SHEEPPKG_TRUST_STORE_SCHEMA.into(),
                epoch: 2,
                keys: vec![k_bad.persisted_key(1, None), k_clean.persisted_key(2, None)],
                revoked_key_ids: vec![],
            };
            let (u_evil, su_evil_self) = k_bad.sign_trust_store(&p_evil).unwrap();
            assert!(update_persisted_trust_store(
                &trust_path,
                &u_evil,
                TrustUpdateSource::PackageDisc {
                    disc_package_id: "org.sheepstation.sheepcount",
                },
            )
            .is_err());
            assert!(update_persisted_trust_store(
                &trust_path,
                &u_evil,
                TrustUpdateSource::PackageSigningKey {
                    signer_key_id: "pkg-compromised",
                },
            )
            .is_err());
            // Even when wrapped in OutOfBandRoot pointing at k_bad's signature or key, must refuse!
            let fake_root = k_bad.root_authority();
            assert!(update_persisted_trust_store(
                &trust_path,
                &u_evil,
                TrustUpdateSource::OutOfBandRoot {
                    authority: &fake_root,
                    sig_bytes: &su_evil_self,
                },
            )
            .is_err());
            assert!(update_persisted_trust_store(
                &trust_path,
                &u_evil,
                TrustUpdateSource::OutOfBandRoot {
                    authority: &root_auth,
                    sig_bytes: &su_evil_self,
                },
            )
            .is_err());
            let wrong_ctx_sig = root_kp
                .sign_manifest(SHEEPPKG_V2_SIGNING_CONTEXT, &u_evil)
                .unwrap();
            assert!(update_persisted_trust_store(
                &trust_path,
                &u_evil,
                TrustUpdateSource::OutOfBandRoot {
                    authority: &root_auth,
                    sig_bytes: &wrong_ctx_sig,
                },
            )
            .is_err());

            // Root authority revokes k_bad and installs k_clean in Epoch 2.
            let p2 = PersistedPackageTrustStore {
                schema: SHEEPPKG_TRUST_STORE_SCHEMA.into(),
                epoch: 2,
                keys: vec![k_clean.persisted_key(2, None)],
                revoked_key_ids: vec!["pkg-compromised".into()],
            };
            let (u2, su2) = root_kp.sign_trust_store(&p2).unwrap();
            let (s2, rep2) = update_persisted_trust_store(
                &trust_path,
                &u2,
                TrustUpdateSource::OutOfBandRoot {
                    authority: &root_auth,
                    sig_bytes: &su2,
                },
            )
            .unwrap();
            assert_eq!(rep2.newly_revoked_key_ids, vec!["pkg-compromised"]);

            // Cached/pinned media signed by revoked key MUST be rejected!
            let err_cached = verify_and_pin_package_media(
                &enhanced_mac,
                &img_bad,
                &m_bad,
                &sig_bad,
                &s2,
                &PackageAdmissionContext::default(),
                &sealed,
            )
            .unwrap_err();
            assert!(err_cached.contains("revoked"), "unexpected err: {err_cached}");
            assert!(pinned_before_revocation.reverify_trust(&s2).is_err());

            // Package signed by k_clean verifies and pins cleanly.
            std::fs::create_dir_all(rdir.join("pkg-clean")).unwrap();
            let (img_clean, m_clean, sig_clean, _, _) =
                build_signed_fixture(&rdir.join("pkg-clean"), &k_clean, "enhanced", "9.3.2", vec![]);
            assert!(verify_and_pin_package_media(
                &enhanced_mac,
                &img_clean,
                &m_clean,
                &sig_clean,
                &s2,
                &PackageAdmissionContext::default(),
                &sealed,
            )
            .is_ok());
            transcript.push(serde_json::json!({
                "rehearsal": "compromise_and_revocation",
                "status": "PASS",
                "final_epoch": s2.epoch(),
                "revoked_key_ids": rep2.revoked_key_ids,
                "cached_pinned_rejected": true,
            }));
        }

        // ------------------------------------------------------------------
        // Rehearsal 4: Stale Offline Mac Returning With Outdated Epoch + Fault Injection
        // ------------------------------------------------------------------
        {
            let rdir = dir.path().join("rehearsal-4-offline-mac");
            let vm_dir = rdir.join("offline-mac.sheepvm");
            std::fs::create_dir_all(&vm_dir).unwrap();
            let trust_path = rdir.join("sheeppkg-v2-trust.json");
            let sealed = vm_dir.join("sealed");

            let k_v1 = test_support::EphemeralTestKeypair::generate("pkg-offline-v1").unwrap();
            let k_v3 = test_support::EphemeralTestKeypair::generate("pkg-fleet-v3").unwrap();

            // Seed offline Mac with Epoch 1 trust store, pinned media, installed user data & receipt.
            let p1 = PersistedPackageTrustStore {
                schema: SHEEPPKG_TRUST_STORE_SCHEMA.into(),
                epoch: 1,
                keys: vec![k_v1.persisted_key(1, None)],
                revoked_key_ids: vec![],
            };
            let (u1, su1) = root_kp.sign_trust_store(&p1).unwrap();
            let (s1, _) = update_persisted_trust_store(
                &trust_path,
                &u1,
                TrustUpdateSource::OutOfBandRoot {
                    authority: &root_auth,
                    sig_bytes: &su1,
                },
            )
            .unwrap();

            let disk_path = vm_dir.join("system.dsk");
            crate::hfsplus_pkg_fs::test_support::write_synthetic_hfsplus_system_image(&disk_path);
            crate::hfsplus_pkg_fs::install_file(
                &disk_path,
                &crate::hfsplus_pkg_fs::HfsPlusFileSpec {
                    install_path: "/Applications (Mac OS 9)/UserNote.txt",
                    data_fork: b"offline mac user work",
                    resource_fork: b"",
                    file_type: *b"TEXT",
                    file_creator: *b"ttxt",
                    fd_flags: 0,
                },
            )
            .unwrap();
            let user_before = inspect_offline_payload_file(
                &disk_path,
                "/Applications (Mac OS 9)/UserNote.txt",
            )
            .unwrap();

            // Install a receipt on the offline Mac from before it went offline.
            std::fs::create_dir_all(rdir.join("pkg-v1")).unwrap();
            let (img_v1, m_v1, sig_v1, _, _) =
                build_signed_fixture(&rdir.join("pkg-v1"), &k_v1, "enhanced", "9.3.0", vec![]);
            let pinned_v1 = verify_and_pin_package_media(
                &enhanced_mac,
                &img_v1,
                &m_v1,
                &sig_v1,
                &s1,
                &PackageAdmissionContext::default(),
                &sealed,
            )
            .unwrap();
            let receipt_dir = crate::package_install::installed_receipts_dir(&vm_dir);
            std::fs::create_dir_all(&receipt_dir).unwrap();
            let receipt_path =
                crate::package_install::installed_receipt_path(&vm_dir, "org.sheepstation.sheepcount")
                    .unwrap();
            let offline_receipt = crate::package_install::PackageInstalledReceipt {
                schema: crate::package_install::SHEEPPKG_V2_RECEIPT_SCHEMA,
                vm_id: "offline-mac.sheepvm".into(),
                disk_name: "system.dsk".into(),
                package_id: "org.sheepstation.sheepcount".into(),
                version: "9.3.0".into(),
                key_id: "pkg-offline-v1".into(),
                image_sha256: pinned_v1.image_sha256.clone(),
                installed_at: "2026-12-30T00:00:00Z".into(),
                payloads: vec![],
            };
            std::fs::write(
                &receipt_path,
                serde_json::to_vec_pretty(&offline_receipt).unwrap(),
            )
            .unwrap();
            let receipt_before = std::fs::read(&receipt_path).unwrap();

            // Mac returns from offline while fleet is at Epoch 4 (k_v1 revoked, k_v3 active).
            let p4 = PersistedPackageTrustStore {
                schema: SHEEPPKG_TRUST_STORE_SCHEMA.into(),
                epoch: 4,
                keys: vec![k_v3.persisted_key(4, None)],
                revoked_key_ids: vec!["pkg-offline-v1".into()],
            };
            let (u4, su4) = root_kp.sign_trust_store(&p4).unwrap();

            // Simulate interrupted update before atomic update succeeds.
            set_trust_store_fault(Some("trust-crash-mid-write"));
            assert!(update_persisted_trust_store(
                &trust_path,
                &u4,
                TrustUpdateSource::OutOfBandRoot {
                    authority: &root_auth,
                    sig_bytes: &su4,
                },
            )
            .is_err());
            set_trust_store_fault(None);
            assert_eq!(
                PackageTrustStore::load_from_file(&trust_path)
                    .unwrap()
                    .epoch(),
                1
            );

            // Clean reconnect update to Epoch 4 succeeds.
            let (s4, rep4) = update_persisted_trust_store(
                &trust_path,
                &u4,
                TrustUpdateSource::OutOfBandRoot {
                    authority: &root_auth,
                    sig_bytes: &su4,
                },
            )
            .unwrap();
            assert_eq!(rep4.previous_epoch, 1);
            assert_eq!(rep4.new_epoch, 4);

            // User data and installed receipts are preserved untouched.
            let user_after = inspect_offline_payload_file(
                &disk_path,
                "/Applications (Mac OS 9)/UserNote.txt",
            )
            .unwrap();
            assert_eq!(user_after, user_before);
            assert_eq!(std::fs::read(&receipt_path).unwrap(), receipt_before);

            // Previously pinned media from k_v1 is now refused; k_v3 media is admitted.
            assert!(verify_and_pin_package_media(
                &enhanced_mac,
                &img_v1,
                &m_v1,
                &sig_v1,
                &s4,
                &PackageAdmissionContext::default(),
                &sealed,
            )
            .is_err());
            std::fs::create_dir_all(rdir.join("pkg-v3")).unwrap();
            let (img_v3, m_v3, sig_v3, _, _) =
                build_signed_fixture(&rdir.join("pkg-v3"), &k_v3, "enhanced", "9.3.3", vec![]);
            assert!(verify_and_pin_package_media(
                &enhanced_mac,
                &img_v3,
                &m_v3,
                &sig_v3,
                &s4,
                &PackageAdmissionContext::default(),
                &sealed,
            )
            .is_ok());
            transcript.push(serde_json::json!({
                "rehearsal": "stale_offline_mac_recovery",
                "status": "PASS",
                "previous_epoch": rep4.previous_epoch,
                "new_epoch": rep4.new_epoch,
                "user_data_preserved": true,
                "receipts_preserved": true,
                "revoked_pinned_media_rejected": true,
            }));
        }

        if let Ok(report_path) = std::env::var("NS_TRUST_REHEARSAL_REPORT_PATH") {
            let p = PathBuf::from(report_path);
            if let Some(parent) = p.parent() {
                std::fs::create_dir_all(parent).unwrap();
            }
            let payload = serde_json::json!({
                "schema": SHEEPPKG_TRUST_STORE_SCHEMA,
                "ephemeral_keys_only": true,
                "rehearsals": transcript,
            });
            std::fs::write(&p, serde_json::to_vec_pretty(&payload).unwrap()).unwrap();
        }
    }

    #[test]
    fn upgrade_disc_os_ordering_and_catalog_validation() {
        use SheepStationOsVersion as Os;
        let path = [Os::V9_2_2, Os::V9_3_BETA_1, Os::V9_3, Os::V9_4, Os::V9_5];
        for (i, from) in path.into_iter().enumerate() {
            for (j, to) in path.into_iter().enumerate() {
                let verdict = validate_forward_os_upgrade(from, to);
                // Every later release is reachable, also when it jumps over one.
                assert_eq!(verdict.is_ok(), j > i, "{from} -> {to}");
                if let Err(message) = verdict {
                    assert!(message.contains(&from.to_string()), "{message}");
                    assert!(message.contains("restore a disk backup made before"), "{message}");
                }
            }
        }
        for (raw, version, label) in [
            ("9.2.2", Os::V9_2_2, "9.2.2"),
            ("9.3.0-beta.1", Os::V9_3_BETA_1, "9.3 Beta 1"),
            ("9.3", Os::V9_3, "9.3"),
            ("9.3.0", Os::V9_3, "9.3"),
            ("9.4", Os::V9_4, "9.4"),
            ("9.5.0", Os::V9_5, "9.5"),
        ] {
            assert_eq!(Os::parse(raw), Ok(version));
            assert_eq!(version.to_string(), label);
            assert_eq!(Os::from_receipt(&version.receipt_version()), Ok(version));
        }
        // Builds that shipped Beta 1 record it by its target alone, and read nothing else.
        assert_eq!(Os::from_receipt("9.3"), Ok(Os::V9_3_BETA_1));
        assert_eq!(Os::V9_3_BETA_1.receipt_version(), "9.3");
        // Releases nobody has listed anywhere are ordered too.
        let ordered = ["9.4.0-beta.2", "9.4.0-beta.10", "9.4.0-rc.1", "9.4", "9.4.1", "9.10"];
        assert!(ordered.map(|raw| Os::parse(raw).unwrap()).is_sorted());
        for bad in ["9.1", "9.2.1", "10.0", "9", "", "9.03", "9.3.0-", "9.3.0-alpha.1", "9.3 ", "+9.3"] {
            assert!(Os::parse(bad).is_err(), "{bad:?}");
        }

        // Reject unknown fields and unknown schema on UpgradeDiscCatalog.
        let bad_schema = format!(
            r#"{{"schema":"sheepstation-upgrade-disc/99","disc_id":"org.sheepstation.upgrade-disc","disc_version":"9.3.0","target_os_version":"9.3","min_os_version":"9.2.2","requires_profile":"enhanced","media":{{"image_sha256":"{}","image_size_bytes":1024,"volume_name":"MacHD"}},"packages":[]}}"#,
            "a".repeat(64)
        );
        let parsed_bad: UpgradeDiscCatalog = serde_json::from_str(&bad_schema).unwrap();
        assert!(validate_upgrade_disc_catalog(&parsed_bad).is_err());

        let unknown_field = format!(
            r#"{{"schema":"{UPGRADE_DISC_SCHEMA}","disc_id":"org.sheepstation.upgrade-disc","disc_version":"9.3.0","target_os_version":"9.3","min_os_version":"9.2.2","requires_profile":"enhanced","extra":1,"media":{{"image_sha256":"{}","image_size_bytes":1024,"volume_name":"MacHD"}},"packages":[]}}"#,
            "a".repeat(64)
        );
        assert!(serde_json::from_str::<UpgradeDiscCatalog>(&unknown_field).is_err());

        let pinned_desc = PackagePayloadDescriptor {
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
        validate_pinned_sheepbatchimage_payload(&pinned_desc).unwrap();

        let mut bad_hash = pinned_desc.clone();
        bad_hash.data_fork_sha256 = "0".repeat(64);
        assert!(validate_pinned_sheepbatchimage_payload(&bad_hash).is_err());
    }

    /// Record OS 9.3 on `disk` the way an install does: one file on the disk and its receipt.
    #[cfg(target_os = "macos")]
    fn record_os_93(vm_dir: &Path, disk: &Path, key_id: &str, image_sha256: &str) {
        let path = "/Applications (Mac OS 9)/OS 9.3 Read Me";
        crate::hfsplus_pkg_fs::install_file(
            disk,
            &crate::hfsplus_pkg_fs::HfsPlusFileSpec {
                install_path: path,
                data_fork: b"OS 9.3",
                resource_fork: b"",
                file_type: *b"TEXT",
                file_creator: *b"ttxt",
                fd_flags: 0,
            },
        )
        .unwrap();
        let receipt = crate::package_install::PackageInstalledReceipt {
            schema: crate::package_install::SHEEPPKG_V2_RECEIPT_SCHEMA,
            vm_id: "mac.sheepvm".into(),
            disk_name: "system.dsk".into(),
            package_id: SHEEPSTATION_OS_PACKAGE_ID.into(),
            version: SheepStationOsVersion::V9_3.receipt_version(),
            key_id: key_id.into(),
            image_sha256: image_sha256.into(),
            installed_at: "2026-12-30T00:00:00Z".into(),
            payloads: vec![crate::package_install::InstalledPayloadRecord {
                install_path: path.into(),
                data_fork_sha256: sha256_hex(b"OS 9.3"),
                data_fork_bytes: 6,
                resource_fork_sha256: sha256_hex(b""),
                resource_fork_bytes: 0,
                file_type: "TEXT".into(),
                creator: "ttxt".into(),
                fd_flags: 0,
            }],
        };
        crate::package_install::publish_receipt(vm_dir, &receipt, "test").unwrap();
    }

    #[test]
    #[cfg(target_os = "macos")]
    fn upgrade_disc_forward_only_detection_pinning_and_controls() {
        let dir = crate::test_support::TempDir::new("ss-upgrade-disc-v1");
        crate::vm::test_with_library_root(dir.path(), || check_forward_only_controls(&dir));
    }

    #[cfg(target_os = "macos")]
    fn check_forward_only_controls(dir: &crate::test_support::TempDir) {
        let vm_dir = dir.path().join("mac.sheepvm");
        std::fs::create_dir_all(&vm_dir).unwrap();
        let disk_path = vm_dir.join("system.dsk");
        crate::hfsplus_pkg_fs::test_support::write_synthetic_hfsplus_system_image(&disk_path);

        let enhanced_mac: VmProfile = serde_json::from_value(serde_json::json!({
            "id": "mac.sheepvm",
            "name": "Upgrade Test Mac",
            "rom_path": "",
            "ram_mb": 256,
            "disk_paths": [disk_path.to_string_lossy()],
            "cd_path": "",
            "screen": "win/800/600",
            "machine_target": "newworld",
            "storage_topology": "native-separate-v1",
            "system_disk": disk_path.to_string_lossy(),
            "newworld_boot_role": "installed",
            "os_target": "macos922",
            "machine_capability": "enhanced",
        }))
        .unwrap();
        let faithful_mac: VmProfile = serde_json::from_value(serde_json::json!({
            "id": "mac-faithful.sheepvm",
            "name": "Faithful Mac",
            "rom_path": "",
            "ram_mb": 256,
            "disk_paths": [disk_path.to_string_lossy()],
            "cd_path": "",
            "screen": "win/800/600",
            "machine_target": "newworld",
            "storage_topology": "native-separate-v1",
            "system_disk": disk_path.to_string_lossy(),
            "newworld_boot_role": "installed",
            "os_target": "macos922",
        }))
        .unwrap();

        // Baseline Mac with no OS upgrade receipt resolves 9.2.2 (ignoring any guest-side receipt!).
        assert_eq!(
            detect_installed_os_version(&enhanced_mac, &vm_dir).unwrap(),
            SheepStationOsVersion::V9_2_2
        );

        let kp = test_support::EphemeralTestKeypair::generate("upgrade-disc-k1").unwrap();
        let mut store = PackageTrustStore::new();
        store.insert(kp.trusted_key(None)).unwrap();

        let readme_df = b"SheepStation OS 9.3 Beta 1\r".to_vec();
        let app_df = b"SampleTool synthetic PEF payload".to_vec();
        let app_rf = b"SampleTool synthetic RSRC payload".to_vec();
        let disc_img = dir.path().join("UpgradeDisc-9.3.dsk");
        test_support::build_test_upgrade_disc_image(
            &disc_img,
            &[
                crate::hfsplus_pkg_fs::HfsPlusFileSpec {
                    install_path: "/Read Me (OS 9.3 Beta 1)",
                    data_fork: &readme_df,
                    resource_fork: b"",
                    file_type: *b"TEXT",
                    file_creator: *b"ttxt",
                    fd_flags: 0,
                },
                crate::hfsplus_pkg_fs::HfsPlusFileSpec {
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

        let make_catalog = |target_os: &str, min_os: &str, ver: &str| UpgradeDiscCatalog {
            schema: UPGRADE_DISC_SCHEMA.into(),
            disc_id: "org.sheepstation.upgrade-disc".into(),
            disc_version: ver.into(),
            target_os_version: target_os.into(),
            min_os_version: min_os.into(),
            requires_profile: "enhanced".into(),
            requires_host_caps: vec![],
            media: PackageMediaDescriptor {
                image_sha256: sha256_hex(&img_bytes),
                image_size_bytes: img_bytes.len() as u64,
                volume_name: "SheepStation Upgrade Disc".into(),
            },
            guest_tools: Some(UpgradeDiscGuestToolsHook {
                disc_version: 14,
                disc_path: None,
                guest_apps_lock_commit: GUEST_TOOLS_V14_LOCK_COMMIT.into(),
                optional: true,
            }),
            packages: vec![
                UpgradeDiscEntry {
                    package_id: SHEEPSTATION_OS_PACKAGE_ID.into(),
                    version: ver.into(),
                    kind: UPGRADE_KIND_OS.into(),
                    requires_profile: "enhanced".into(),
                    requires_host_caps: vec![],
                    restart_mode: package_admission::RESTART_NONE.into(),
                    dependencies: vec![],
                    payloads: vec![PackagePayloadDescriptor {
                        source_path: "/Read Me (OS 9.3 Beta 1)".into(),
                        install_path: "/Applications (Mac OS 9)/SheepStation OS 9.3 Beta 1 Read Me"
                            .into(),
                        data_fork_sha256: sha256_hex(&readme_df),
                        data_fork_bytes: readme_df.len() as u64,
                        resource_fork_sha256: sha256_hex(b""),
                        resource_fork_bytes: 0,
                        finder_metadata: FinderMetadata {
                            file_type: "TEXT".into(),
                            creator: "ttxt".into(),
                            fd_flags: 0,
                        },
                    }],
                },
                UpgradeDiscEntry {
                    package_id: "org.sheepstation.sample-tool".into(),
                    version: "1.0.0".into(),
                    kind: UPGRADE_KIND_APP.into(),
                    requires_profile: "enhanced".into(),
                    requires_host_caps: vec![],
                    restart_mode: package_admission::RESTART_NONE.into(),
                    dependencies: vec![],
                    payloads: vec![PackagePayloadDescriptor {
                        source_path: "/Applications/SampleTool".into(),
                        install_path: "/Applications (Mac OS 9)/SampleTool".into(),
                        data_fork_sha256: sha256_hex(&app_df),
                        data_fork_bytes: app_df.len() as u64,
                        resource_fork_sha256: sha256_hex(&app_rf),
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

        let cat_93 = make_catalog("9.3", "9.2.2", "9.3.0");
        let cat_93_bytes = serde_json::to_vec_pretty(&cat_93).unwrap();
        let sig_93 = kp
            .sign_manifest(UPGRADE_DISC_SIGNING_CONTEXT, &cat_93_bytes)
            .unwrap();
        let sealed = dir.path().join("sealed");

        // 1. 9.2.2 -> 9.3 admitted on enhanced Mac.
        let verified = verify_and_pin_upgrade_disc(
            &enhanced_mac,
            &vm_dir,
            &disc_img,
            &cat_93_bytes,
            &sig_93,
            &store,
            &PackageAdmissionContext::default(),
            &sealed,
        )
        .unwrap();
        assert_eq!(verified.current_os_version, SheepStationOsVersion::V9_2_2);
        assert_eq!(verified.target_os_version, SheepStationOsVersion::V9_3);
        assert_eq!(verified.packages.len(), 2);

        // 2. Faithful Mac refused before insertion.
        assert!(verify_and_pin_upgrade_disc(
            &faithful_mac,
            &vm_dir,
            &disc_img,
            &cat_93_bytes,
            &sig_93,
            &store,
            &PackageAdmissionContext::default(),
            &sealed,
        )
        .is_err());

        // 3. Wrong signing context refused.
        let bad_ctx = kp.sign_manifest(SHEEPPKG_V2_SIGNING_CONTEXT, &cat_93_bytes).unwrap();
        assert!(verify_and_pin_upgrade_disc(
            &enhanced_mac,
            &vm_dir,
            &disc_img,
            &cat_93_bytes,
            &bad_ctx,
            &store,
            &PackageAdmissionContext::default(),
            &sealed,
        )
        .is_err());

        // 4. Write host OS receipt for 9.3 -> detect_installed_os_version returns 9.3,
        //    and both 9.3 -> 9.2.2 downgrade AND 9.3 -> 9.3 same-version are refused,
        //    while 9.3 -> 9.5 is admitted!
        record_os_93(&vm_dir, &disk_path, &kp.key_id, &verified.image_sha256);
        assert_eq!(
            detect_installed_os_version(&enhanced_mac, &vm_dir).unwrap(),
            SheepStationOsVersion::V9_3
        );

        let cat_922 = make_catalog("9.2.2", "9.2.2", "9.2.2");
        let cat_922_bytes = serde_json::to_vec_pretty(&cat_922).unwrap();
        let sig_922 = kp
            .sign_manifest(UPGRADE_DISC_SIGNING_CONTEXT, &cat_922_bytes)
            .unwrap();
        let err_down = verify_and_pin_upgrade_disc(
            &enhanced_mac,
            &vm_dir,
            &disc_img,
            &cat_922_bytes,
            &sig_922,
            &store,
            &PackageAdmissionContext::default(),
            &sealed,
        )
        .unwrap_err();
        assert!(err_down.contains("has the older 9.2.2"), "{err_down}");

        assert!(verify_and_pin_upgrade_disc(
            &enhanced_mac,
            &vm_dir,
            &disc_img,
            &cat_93_bytes,
            &sig_93,
            &store,
            &PackageAdmissionContext::default(),
            &sealed,
        )
        .is_err());

        let cat_95 = make_catalog("9.5", "9.2.2", "9.5.0");
        let cat_95_bytes = serde_json::to_vec_pretty(&cat_95).unwrap();
        let sig_95 = kp
            .sign_manifest(UPGRADE_DISC_SIGNING_CONTEXT, &cat_95_bytes)
            .unwrap();
        let v95 = verify_and_pin_upgrade_disc(
            &enhanced_mac,
            &vm_dir,
            &disc_img,
            &cat_95_bytes,
            &sig_95,
            &store,
            &PackageAdmissionContext::default(),
            &sealed,
        )
        .unwrap();
        assert_eq!(v95.current_os_version, SheepStationOsVersion::V9_3);
        assert_eq!(v95.target_os_version, SheepStationOsVersion::V9_5);

        // 5. VerifiedUpgradeDisc::reverify_trust rejects newly revoked key on a pinned disc.
        v95.reverify_trust(&store).unwrap();
        let revoked_store = PackageTrustStore::from_persisted(PersistedPackageTrustStore {
            schema: SHEEPPKG_TRUST_STORE_SCHEMA.into(),
            epoch: 2,
            keys: vec![],
            revoked_key_ids: vec![kp.key_id.clone()],
        })
        .unwrap();
        assert!(v95.reverify_trust(&revoked_store).is_err());

        // 6. Blocking Red-Team controls on fresh 9.2.2 VM dir:
        let fresh_vm_dir = dir.path().join("fresh-vm");
        std::fs::create_dir_all(&fresh_vm_dir).unwrap();

        // 6a. Signed catalog claiming requires_profile: "faithful" MUST be rejected.
        let mut cat_faithful = make_catalog("9.3", "9.2.2", "9.3.0");
        cat_faithful.requires_profile = "faithful".into();
        let cat_faithful_bytes = serde_json::to_vec_pretty(&cat_faithful).unwrap();
        let sig_faithful = kp
            .sign_manifest(UPGRADE_DISC_SIGNING_CONTEXT, &cat_faithful_bytes)
            .unwrap();
        assert!(verify_and_pin_upgrade_disc(
            &faithful_mac,
            &fresh_vm_dir,
            &disc_img,
            &cat_faithful_bytes,
            &sig_faithful,
            &store,
            &PackageAdmissionContext::default(),
            &sealed,
        )
        .is_err());
        assert!(verify_and_pin_upgrade_disc(
            &enhanced_mac,
            &fresh_vm_dir,
            &disc_img,
            &cat_faithful_bytes,
            &sig_faithful,
            &store,
            &PackageAdmissionContext::default(),
            &sealed,
        )
        .is_err());

        // Entry-level requires_profile: "faithful" MUST also be rejected.
        let mut cat_entry_faithful = make_catalog("9.3", "9.2.2", "9.3.0");
        cat_entry_faithful.packages[1].requires_profile = "faithful".into();
        let cat_entry_bytes = serde_json::to_vec_pretty(&cat_entry_faithful).unwrap();
        let sig_entry = kp
            .sign_manifest(UPGRADE_DISC_SIGNING_CONTEXT, &cat_entry_bytes)
            .unwrap();
        assert!(verify_and_pin_upgrade_disc(
            &enhanced_mac,
            &fresh_vm_dir,
            &disc_img,
            &cat_entry_bytes,
            &sig_entry,
            &store,
            &PackageAdmissionContext::default(),
            &sealed,
        )
        .is_err());

        // 6b. Signed SheepBatchImage catalog with altered data_fork_sha256, altered
        //     resource_fork_sha256, or extra payload MUST be rejected by verify_and_pin_upgrade_disc.
        let base_sbi_payload = PackagePayloadDescriptor {
            source_path: "/Applications/SampleTool".into(),
            install_path: "/Applications (Mac OS 9)/SheepBatchImage".into(),
            data_fork_sha256: SHEEPBATCHIMAGE_PEF_SHA256.into(),
            data_fork_bytes: app_df.len() as u64,
            resource_fork_sha256: SHEEPBATCHIMAGE_RESOURCE_SHA256.into(),
            resource_fork_bytes: app_rf.len() as u64,
            finder_metadata: FinderMetadata {
                file_type: SHEEPBATCHIMAGE_FILE_TYPE.into(),
                creator: SHEEPBATCHIMAGE_CREATOR.into(),
                fd_flags: 0,
            },
        };
        let mut cat_bad_pef = make_catalog("9.3", "9.2.2", "9.3.0");
        cat_bad_pef.packages[1].package_id = SHEEPBATCHIMAGE_PACKAGE_ID.into();
        let mut bad_pef = base_sbi_payload.clone();
        bad_pef.data_fork_sha256 = sha256_hex(&app_df);
        cat_bad_pef.packages[1].payloads = vec![bad_pef];
        let cat_bad_pef_bytes = serde_json::to_vec_pretty(&cat_bad_pef).unwrap();
        let sig_bad_pef = kp
            .sign_manifest(UPGRADE_DISC_SIGNING_CONTEXT, &cat_bad_pef_bytes)
            .unwrap();
        assert!(verify_and_pin_upgrade_disc(
            &enhanced_mac,
            &fresh_vm_dir,
            &disc_img,
            &cat_bad_pef_bytes,
            &sig_bad_pef,
            &store,
            &PackageAdmissionContext::default(),
            &sealed,
        )
        .is_err());

        let mut cat_bad_rsrc = make_catalog("9.3", "9.2.2", "9.3.0");
        cat_bad_rsrc.packages[1].package_id = SHEEPBATCHIMAGE_PACKAGE_ID.into();
        let mut bad_rsrc = base_sbi_payload.clone();
        bad_rsrc.resource_fork_sha256 = sha256_hex(&app_rf);
        cat_bad_rsrc.packages[1].payloads = vec![bad_rsrc];
        let cat_bad_rsrc_bytes = serde_json::to_vec_pretty(&cat_bad_rsrc).unwrap();
        let sig_bad_rsrc = kp
            .sign_manifest(UPGRADE_DISC_SIGNING_CONTEXT, &cat_bad_rsrc_bytes)
            .unwrap();
        assert!(verify_and_pin_upgrade_disc(
            &enhanced_mac,
            &fresh_vm_dir,
            &disc_img,
            &cat_bad_rsrc_bytes,
            &sig_bad_rsrc,
            &store,
            &PackageAdmissionContext::default(),
            &sealed,
        )
        .is_err());

        let mut cat_extra_payload = make_catalog("9.3", "9.2.2", "9.3.0");
        cat_extra_payload.packages[1].package_id = SHEEPBATCHIMAGE_PACKAGE_ID.into();
        cat_extra_payload.packages[1].payloads = vec![
            base_sbi_payload,
            PackagePayloadDescriptor {
                source_path: "/Read Me (OS 9.3 Beta 1)".into(),
                install_path: "/Applications (Mac OS 9)/ExtraSmuggledFile".into(),
                data_fork_sha256: sha256_hex(&readme_df),
                data_fork_bytes: readme_df.len() as u64,
                resource_fork_sha256: sha256_hex(b""),
                resource_fork_bytes: 0,
                finder_metadata: FinderMetadata {
                    file_type: "TEXT".into(),
                    creator: "ttxt".into(),
                    fd_flags: 0,
                },
            },
        ];
        let cat_extra_bytes = serde_json::to_vec_pretty(&cat_extra_payload).unwrap();
        let sig_extra = kp
            .sign_manifest(UPGRADE_DISC_SIGNING_CONTEXT, &cat_extra_bytes)
            .unwrap();
        assert!(verify_and_pin_upgrade_disc(
            &enhanced_mac,
            &fresh_vm_dir,
            &disc_img,
            &cat_extra_bytes,
            &sig_extra,
            &store,
            &PackageAdmissionContext::default(),
            &sealed,
        )
        .is_err());
    }

    #[test]
    #[cfg(target_os = "macos")]
    fn upgrade_disc_pinned_sha256_zero_key_verification_and_controls() {
        let dir = crate::test_support::TempDir::new("ss-upgrade-disc-pinned-sha256");
        crate::vm::test_with_library_root(dir.path(), || check_pinned_sha256_controls(&dir));
    }

    #[cfg(target_os = "macos")]
    fn check_pinned_sha256_controls(dir: &crate::test_support::TempDir) {
        let vm_dir = dir.path().join("mac.sheepvm");
        std::fs::create_dir_all(&vm_dir).unwrap();
        let disk_path = vm_dir.join("system.dsk");
        crate::hfsplus_pkg_fs::test_support::write_synthetic_hfsplus_system_image(&disk_path);

        let enhanced_mac: VmProfile = serde_json::from_value(serde_json::json!({
            "id": "mac.sheepvm",
            "name": "Pinned Upgrade Test Mac",
            "rom_path": "",
            "ram_mb": 256,
            "disk_paths": [disk_path.to_string_lossy()],
            "cd_path": "",
            "screen": "win/800/600",
            "machine_target": "newworld",
            "storage_topology": "native-separate-v1",
            "system_disk": disk_path.to_string_lossy(),
            "newworld_boot_role": "installed",
            "os_target": "macos922",
            "machine_capability": "enhanced",
        }))
        .unwrap();
        let faithful_mac: VmProfile = serde_json::from_value(serde_json::json!({
            "id": "mac-faithful.sheepvm",
            "name": "Faithful Mac",
            "rom_path": "",
            "ram_mb": 256,
            "disk_paths": [disk_path.to_string_lossy()],
            "cd_path": "",
            "screen": "win/800/600",
            "machine_target": "newworld",
            "storage_topology": "native-separate-v1",
            "system_disk": disk_path.to_string_lossy(),
            "newworld_boot_role": "installed",
            "os_target": "macos922",
        }))
        .unwrap();

        let readme_df = b"SheepStation OS 9.3 Beta 1 pinned\r".to_vec();
        let app_df = b"SampleTool pinned PEF payload".to_vec();
        let app_rf = b"SampleTool pinned RSRC payload".to_vec();
        let disc_img = dir.path().join("UpgradeDisc-9.3-pinned.dsk");
        test_support::build_test_upgrade_disc_image(
            &disc_img,
            &[
                crate::hfsplus_pkg_fs::HfsPlusFileSpec {
                    install_path: "/Read Me (OS 9.3 Beta 1)",
                    data_fork: &readme_df,
                    resource_fork: b"",
                    file_type: *b"TEXT",
                    file_creator: *b"ttxt",
                    fd_flags: 0,
                },
                crate::hfsplus_pkg_fs::HfsPlusFileSpec {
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
        let img_sha = sha256_hex(&img_bytes);

        let make_catalog = |target_os: &str, min_os: &str, ver: &str| UpgradeDiscCatalog {
            schema: UPGRADE_DISC_SCHEMA.into(),
            disc_id: "org.sheepstation.upgrade-disc".into(),
            disc_version: ver.into(),
            target_os_version: target_os.into(),
            min_os_version: min_os.into(),
            requires_profile: "enhanced".into(),
            requires_host_caps: vec![],
            media: PackageMediaDescriptor {
                image_sha256: img_sha.clone(),
                image_size_bytes: img_bytes.len() as u64,
                volume_name: "SheepStation Upgrade Disc".into(),
            },
            guest_tools: Some(UpgradeDiscGuestToolsHook {
                disc_version: 14,
                disc_path: None,
                guest_apps_lock_commit: GUEST_TOOLS_V14_LOCK_COMMIT.into(),
                optional: true,
            }),
            packages: vec![
                UpgradeDiscEntry {
                    package_id: SHEEPSTATION_OS_PACKAGE_ID.into(),
                    version: ver.into(),
                    kind: UPGRADE_KIND_OS.into(),
                    requires_profile: "enhanced".into(),
                    requires_host_caps: vec![],
                    restart_mode: package_admission::RESTART_NONE.into(),
                    dependencies: vec![],
                    payloads: vec![PackagePayloadDescriptor {
                        source_path: "/Read Me (OS 9.3 Beta 1)".into(),
                        install_path: "/Applications (Mac OS 9)/SheepStation OS 9.3 Beta 1 Read Me"
                            .into(),
                        data_fork_sha256: sha256_hex(&readme_df),
                        data_fork_bytes: readme_df.len() as u64,
                        resource_fork_sha256: sha256_hex(b""),
                        resource_fork_bytes: 0,
                        finder_metadata: FinderMetadata {
                            file_type: "TEXT".into(),
                            creator: "ttxt".into(),
                            fd_flags: 0,
                        },
                    }],
                },
                UpgradeDiscEntry {
                    package_id: "org.sheepstation.sample-tool".into(),
                    version: "1.0.0".into(),
                    kind: UPGRADE_KIND_APP.into(),
                    requires_profile: "enhanced".into(),
                    requires_host_caps: vec![],
                    restart_mode: package_admission::RESTART_NONE.into(),
                    dependencies: vec![],
                    payloads: vec![PackagePayloadDescriptor {
                        source_path: "/Applications/SampleTool".into(),
                        install_path: "/Applications (Mac OS 9)/SampleTool".into(),
                        data_fork_sha256: sha256_hex(&app_df),
                        data_fork_bytes: app_df.len() as u64,
                        resource_fork_sha256: sha256_hex(&app_rf),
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

        let cat_93_bytes = serde_json::to_vec_pretty(&make_catalog("9.3", "9.2.2", "9.3.0")).unwrap();
        let cat_93_sha = sha256_hex(&cat_93_bytes);
        let sealed = dir.path().join("sealed");

        // 1. Happy path with zero P-256 keys.
        let verified = verify_and_pin_pinned_upgrade_disc(
            &enhanced_mac,
            &vm_dir,
            &disc_img,
            &cat_93_bytes,
            &cat_93_sha,
            &PackageAdmissionContext::default(),
            &sealed,
        )
        .unwrap();
        assert_eq!(verified.key_id, UPGRADE_DISC_PINNED_SHA256_KEY_ID);
        assert_eq!(verified.image_sha256, img_sha);
        assert_eq!(verified.packages.len(), 2);
        assert!(verified.pinned_media_path.exists());

        // 2. Reject empty catalog and malformed expected SHA-256 digests.
        assert!(verify_pinned_upgrade_disc_catalog(b"", &sha256_hex(b"")).is_err());
        for bad_sha in [
            "",
            "deadbeef",
            &cat_93_sha.to_uppercase(),
            &"g".repeat(64),
        ] {
            assert!(
                verify_pinned_upgrade_disc_catalog(&cat_93_bytes, bad_sha).is_err(),
                "expected digest {bad_sha:?} to be rejected"
            );
        }

        // 3. Reject 1-byte catalog tamper.
        let mut tampered_cat = cat_93_bytes.clone();
        tampered_cat[0] ^= 0x01;
        assert!(verify_and_pin_pinned_upgrade_disc(
            &enhanced_mac,
            &vm_dir,
            &disc_img,
            &tampered_cat,
            &cat_93_sha,
            &PackageAdmissionContext::default(),
            &sealed,
        )
        .is_err());

        // 4. Reject 1-byte media tamper.
        let tampered_img = dir.path().join("UpgradeDisc-9.3-tampered.dsk");
        let mut tampered_img_bytes = img_bytes.clone();
        let mid = tampered_img_bytes.len() / 2;
        tampered_img_bytes[mid] ^= 0x01;
        std::fs::write(&tampered_img, &tampered_img_bytes).unwrap();
        assert!(verify_and_pin_pinned_upgrade_disc(
            &enhanced_mac,
            &vm_dir,
            &tampered_img,
            &cat_93_bytes,
            &cat_93_sha,
            &PackageAdmissionContext::default(),
            &sealed,
        )
        .is_err());

        // 5. Faithful Mac refused before insertion.
        assert!(verify_and_pin_pinned_upgrade_disc(
            &faithful_mac,
            &vm_dir,
            &disc_img,
            &cat_93_bytes,
            &cat_93_sha,
            &PackageAdmissionContext::default(),
            &sealed,
        )
        .is_err());

        // 6. OS same-version (9.3 -> 9.3) and downgrade (9.3 -> 9.2.2) refused.
        record_os_93(&vm_dir, &disk_path, UPGRADE_DISC_PINNED_SHA256_KEY_ID, &img_sha);
        assert!(verify_and_pin_pinned_upgrade_disc(
            &enhanced_mac,
            &vm_dir,
            &disc_img,
            &cat_93_bytes,
            &cat_93_sha,
            &PackageAdmissionContext::default(),
            &sealed,
        )
        .is_err());

        let cat_922_bytes =
            serde_json::to_vec_pretty(&make_catalog("9.2.2", "9.2.2", "9.2.2")).unwrap();
        let cat_922_sha = sha256_hex(&cat_922_bytes);
        assert!(verify_and_pin_pinned_upgrade_disc(
            &enhanced_mac,
            &vm_dir,
            &disc_img,
            &cat_922_bytes,
            &cat_922_sha,
            &PackageAdmissionContext::default(),
            &sealed,
        )
        .is_err());
    }

    #[test]
    fn sheepstation_apps_disc_lock_matches_sheepbatchimage_pins() {
        let lock = sheepstation_apps_disc_lock().unwrap();
        assert_eq!(lock.schema, "sheepstation-guest-apps-lock/1");
        assert_eq!(lock.commit.len(), 40);
        let sbi = lock.disc_apps.get("sheepbatchimage").unwrap();
        assert_eq!(sbi.package_id, SHEEPBATCHIMAGE_PACKAGE_ID);
        assert_eq!(sbi.file_type, SHEEPBATCHIMAGE_FILE_TYPE);
        assert_eq!(sbi.creator, SHEEPBATCHIMAGE_CREATOR);
        assert_eq!(sbi.pef_sha256, SHEEPBATCHIMAGE_PEF_SHA256);
        assert_eq!(sbi.resource_sha256, SHEEPBATCHIMAGE_RESOURCE_SHA256);
    }
}
