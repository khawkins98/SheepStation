//! Host-owned JSON approval store for Hybrid Applications.
//!
//! Mirrors `SheepShaver/src/hybrid_approval.cpp` byte-for-byte on schema,
//! validation bounds, kill-switch semantics, and revocation precedence.
//! ZERO compiled-in allowlist: absent store means nothing is approved.

use serde::{Deserialize, Serialize};
use std::collections::HashSet;
use std::ffi::OsStr;
use std::fs::{self, DirBuilder, OpenOptions};
use std::io::{Read, Write};
use std::os::unix::fs::{DirBuilderExt, MetadataExt, OpenOptionsExt, PermissionsExt};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Mutex, OnceLock};

pub const MAX_STORE_BYTES: u64 = 4 * 1024 * 1024;
pub const MAX_ALLOWED_MEM_MIB: u32 = 4096;
pub const MAX_ALLOWED_TIMEOUT_MS: u32 = 300_000;
pub const MAX_PENDING_LINE_BYTES: usize = 2048;
pub const PENDING_APPROVAL_PREFIX: &str = "[HYBRID-PENDING-APPROVAL] ";

static TMP_SEQ: AtomicU64 = AtomicU64::new(0);
static STORE_MUTATION_LOCK: OnceLock<Mutex<()>> = OnceLock::new();

fn with_mutation_lock<T>(f: impl FnOnce() -> Result<T, String>) -> Result<T, String> {
    let lock = STORE_MUTATION_LOCK.get_or_init(|| Mutex::new(()));
    let _guard = lock
        .lock()
        .map_err(|_| "approval store mutation lock poisoned".to_string())?;
    f()
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum HybridApprovalStatus {
    Approved,
    Revoked,
    Pending,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum HybridTrustTier {
    Official,
    ThirdParty,
    LocalDev,
}

/// Exact on-disk entry matching `hybrid_approval.cpp` (7 required keys, zero extras).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct HybridApprovalEntryFile {
    pub package_digest: String,
    pub package_id: String,
    pub status: HybridApprovalStatus,
    pub trust_tier: HybridTrustTier,
    pub max_mem_mib: u32,
    pub max_timeout_ms: u32,
    pub allow_tiles: bool,
}

/// Exact on-disk trusted publisher entry matching `hybrid_approval.cpp` (6 required keys, zero extras).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct HybridPublisherPolicyFile {
    pub publisher_id: String,
    pub pubkey_sha256: String,
    pub trust_tier: HybridTrustTier,
    pub max_mem_mib: u32,
    pub max_timeout_ms: u32,
    pub allow_tiles: bool,
}

/// Exact on-disk JSON root matching `hybrid_approval.cpp` (4 allowed keys, zero extras).
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct HybridApprovalStoreFile {
    #[serde(default)]
    pub entries: Vec<HybridApprovalEntryFile>,
    #[serde(default)]
    pub trusted_publishers: Vec<HybridPublisherPolicyFile>,
    #[serde(default)]
    pub revoked_publishers: Vec<String>,
    #[serde(default)]
    pub kill_switch: bool,
}

/// IPC view DTO for a package entry.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct HybridApprovalEntryView {
    pub package_digest: String,
    pub package_id: String,
    pub status: String,
    pub trust_tier: String,
    pub max_mem_mib: u32,
    pub max_timeout_ms: u32,
    pub allow_tiles: bool,
}

/// IPC view DTO for a trusted publisher entry.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct HybridPublisherPolicyView {
    pub publisher_id: String,
    pub pubkey_sha256: String,
    pub trust_tier: String,
    pub max_mem_mib: u32,
    pub max_timeout_ms: u32,
    pub allow_tiles: bool,
}

/// IPC view DTO returned by `get_hybrid_policy` and mutating commands.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct HybridPolicyView {
    pub store_path: String,
    pub exists: bool,
    pub kill_switch_json: bool,
    pub kill_switch_env_active: bool,
    pub kill_switch_effective: bool,
    pub entries: Vec<HybridApprovalEntryView>,
    pub trusted_publishers: Vec<HybridPublisherPolicyView>,
    pub revoked_publishers: Vec<String>,
}

/// Strictly validated event emitted by `SheepShaver` on `stderr`.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct HybridPendingApproval {
    pub vm_id: String,
    pub package_digest: String,
    pub package_id: String,
    pub has_valid_sig: bool,
    pub publisher_id: String,
    pub pubkey_sha256: String,
    pub requested_mem_mib: u32,
    pub allow_tiles: bool,
}

#[derive(Debug, Deserialize)]
#[serde(deny_unknown_fields)]
struct RawPendingApprovalPayload {
    package_digest: String,
    package_id: String,
    has_valid_sig: bool,
    publisher_id: String,
    pubkey_sha256: String,
    requested_mem_mib: u32,
    allow_tiles: bool,
}

impl HybridApprovalStatus {
    pub fn as_str(self) -> &'static str {
        match self {
            Self::Approved => "approved",
            Self::Revoked => "revoked",
            Self::Pending => "pending",
        }
    }
}

impl HybridTrustTier {
    pub fn as_str(self) -> &'static str {
        match self {
            Self::Official => "official",
            Self::ThirdParty => "third_party",
            Self::LocalDev => "local_dev",
        }
    }

    pub fn parse(s: &str) -> Result<Self, String> {
        match s {
            "official" => Ok(Self::Official),
            "third_party" => Ok(Self::ThirdParty),
            "local_dev" => Ok(Self::LocalDev),
            _ => Err(format!("invalid trust_tier: {s}")),
        }
    }
}

impl From<&HybridApprovalEntryFile> for HybridApprovalEntryView {
    fn from(e: &HybridApprovalEntryFile) -> Self {
        Self {
            package_digest: e.package_digest.clone(),
            package_id: e.package_id.clone(),
            status: e.status.as_str().to_string(),
            trust_tier: e.trust_tier.as_str().to_string(),
            max_mem_mib: e.max_mem_mib,
            max_timeout_ms: e.max_timeout_ms,
            allow_tiles: e.allow_tiles,
        }
    }
}

impl From<&HybridPublisherPolicyFile> for HybridPublisherPolicyView {
    fn from(p: &HybridPublisherPolicyFile) -> Self {
        Self {
            publisher_id: p.publisher_id.clone(),
            pubkey_sha256: p.pubkey_sha256.clone(),
            trust_tier: p.trust_tier.as_str().to_string(),
            max_mem_mib: p.max_mem_mib,
            max_timeout_ms: p.max_timeout_ms,
            allow_tiles: p.allow_tiles,
        }
    }
}

/// Mirror `HybridApprovalStore::resolve_default_path()`.
pub fn resolve_default_path() -> Result<PathBuf, String> {
    if let Ok(env) = std::env::var("NS_HYBRID_APPROVAL_STORE") {
        if !env.is_empty() {
            return Ok(PathBuf::from(env));
        }
    }
    let home = std::env::var("HOME")
        .ok()
        .filter(|h| !h.is_empty())
        .ok_or_else(|| "HOME is not set; cannot resolve hybrid approval store path".to_string())?;
    Ok(PathBuf::from(home)
        .join("Library")
        .join("Application Support")
        .join("SheepStation")
        .join("hybrid-approvals.json"))
}

/// Fail-closed env parser mirroring `parse_kill_switch_env` in `hybrid_approval.cpp`.
/// Any non-empty unrecognized or non-UTF-8 value activates the kill-switch.
fn parse_kill_switch_env_os(val: Option<&OsStr>) -> bool {
    let Some(os) = val else {
        return false;
    };
    if os.is_empty() {
        return false;
    }
    let Some(s) = os.to_str() else {
        return true;
    };
    !matches!(s.to_ascii_lowercase().as_str(), "0" | "false" | "no")
}

/// Fail-closed env check mirroring `parse_kill_switch_env` in `hybrid_approval.cpp`.
pub fn is_env_kill_switch_active() -> bool {
    let val = std::env::var_os("NS_HYBRID_KILL_SWITCH");
    parse_kill_switch_env_os(val.as_deref())
}

/// Regex: `^[a-z0-9][a-z0-9._-]{0,63}$`
pub fn is_valid_package_id(id: &str) -> bool {
    let bytes = id.as_bytes();
    if bytes.is_empty() || bytes.len() > 64 {
        return false;
    }
    let is_first = |b: u8| b.is_ascii_lowercase() || b.is_ascii_digit();
    if !is_first(bytes[0]) {
        return false;
    }
    bytes[1..]
        .iter()
        .all(|&b| is_first(b) || matches!(b, b'.' | b'_' | b'-'))
}

/// Regex: `^[a-zA-Z0-9._-]{1,64}$`
pub fn is_valid_publisher_id(id: &str) -> bool {
    let bytes = id.as_bytes();
    if bytes.is_empty() || bytes.len() > 64 {
        return false;
    }
    bytes
        .iter()
        .all(|&b| b.is_ascii_alphanumeric() || matches!(b, b'.' | b'_' | b'-'))
}

/// Validate 64 hex chars (case-insensitive) and return normalized lowercase string.
pub fn normalize_hex_sha256(hex: &str) -> Result<String, String> {
    if hex.len() != 64 || !hex.bytes().all(|b| b.is_ascii_hexdigit()) {
        return Err("SHA-256 digest must be exactly 64 hexadecimal characters".to_string());
    }
    Ok(hex.to_ascii_lowercase())
}

/// Strict lowercase-only 64-char hex check (used for log event parsing).
pub fn is_valid_lowercase_hex_sha256(hex: &str) -> bool {
    hex.len() == 64
        && hex
            .bytes()
            .all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
}

fn validate_limits(max_mem_mib: u32, max_timeout_ms: u32) -> Result<(), String> {
    if max_mem_mib == 0 || max_mem_mib > MAX_ALLOWED_MEM_MIB {
        return Err(format!(
            "max_mem_mib must be between 1 and {MAX_ALLOWED_MEM_MIB}"
        ));
    }
    if max_timeout_ms == 0 || max_timeout_ms > MAX_ALLOWED_TIMEOUT_MS {
        return Err(format!(
            "max_timeout_ms must be between 1 and {MAX_ALLOWED_TIMEOUT_MS}"
        ));
    }
    Ok(())
}

/// Validate an entire in-memory store against every rule in `hybrid_approval.cpp`.
pub fn validate_store(store: &HybridApprovalStoreFile) -> Result<(), String> {
    let mut seen_digests = HashSet::new();
    for entry in &store.entries {
        let lower = normalize_hex_sha256(&entry.package_digest)
            .map_err(|_| "invalid package_digest in approval store".to_string())?;
        if !seen_digests.insert(lower) {
            return Err("duplicate package_digest in approval store".to_string());
        }
        if !is_valid_package_id(&entry.package_id) {
            return Err(format!("invalid package_id in approval store: {}", entry.package_id));
        }
        validate_limits(entry.max_mem_mib, entry.max_timeout_ms)?;
    }

    let mut seen_pubs = HashSet::new();
    for pub_entry in &store.trusted_publishers {
        if !is_valid_publisher_id(&pub_entry.publisher_id) {
            return Err(format!(
                "invalid publisher_id in trusted_publishers: {}",
                pub_entry.publisher_id
            ));
        }
        let lower = normalize_hex_sha256(&pub_entry.pubkey_sha256)
            .map_err(|_| "invalid pubkey_sha256 in trusted_publishers".to_string())?;
        let key = format!("{}\0{}", pub_entry.publisher_id, lower);
        if !seen_pubs.insert(key) {
            return Err("duplicate publisher_id+pubkey_sha256 in trusted_publishers".to_string());
        }
        validate_limits(pub_entry.max_mem_mib, pub_entry.max_timeout_ms)?;
    }

    for rev in &store.revoked_publishers {
        let is_hex = normalize_hex_sha256(rev).is_ok();
        let is_id = is_valid_publisher_id(rev);
        if !is_hex && !is_id {
            return Err("invalid revoked_publishers entry".to_string());
        }
    }

    Ok(())
}

/// Strictly parse and validate a `[HYBRID-PENDING-APPROVAL] {...}` line from `stderr`.
pub fn parse_pending_approval_line(vm_id: &str, line: &str) -> Option<HybridPendingApproval> {
    if line.len() > MAX_PENDING_LINE_BYTES {
        return None;
    }
    let json_part = line.strip_prefix(PENDING_APPROVAL_PREFIX)?;
    if json_part
        .bytes()
        .any(|b| b < 0x20 || b == 0x7F)
    {
        return None;
    }
    let raw: RawPendingApprovalPayload = serde_json::from_str(json_part).ok()?;
    if !is_valid_lowercase_hex_sha256(&raw.package_digest) {
        return None;
    }
    if !is_valid_package_id(&raw.package_id) {
        return None;
    }
    if raw.requested_mem_mib == 0 || raw.requested_mem_mib > MAX_ALLOWED_MEM_MIB {
        return None;
    }
    if raw.has_valid_sig {
        if !is_valid_publisher_id(&raw.publisher_id) {
            return None;
        }
        if !is_valid_lowercase_hex_sha256(&raw.pubkey_sha256) {
            return None;
        }
    } else if !raw.publisher_id.is_empty() || !raw.pubkey_sha256.is_empty() {
        return None;
    }
    Some(HybridPendingApproval {
        vm_id: vm_id.to_string(),
        package_digest: raw.package_digest,
        package_id: raw.package_id,
        has_valid_sig: raw.has_valid_sig,
        publisher_id: raw.publisher_id,
        pubkey_sha256: raw.pubkey_sha256,
        requested_mem_mib: raw.requested_mem_mib,
        allow_tiles: raw.allow_tiles,
    })
}

fn ensure_safe_parent_dir(path: &Path) -> Result<&Path, String> {
    if path.as_os_str().is_empty() || !path.is_absolute() {
        return Err("approval store path must be an absolute path".to_string());
    }
    let parent = path
        .parent()
        .ok_or_else(|| "approval store path has no parent directory".to_string())?;
    if parent.as_os_str().is_empty() {
        return Err("approval store parent directory is empty".to_string());
    }

    // Refuse symlinked parent directory; do not walk OS root symlinks like macOS /var -> /private/var.
    match fs::symlink_metadata(parent) {
        Ok(meta) => {
            if meta.file_type().is_symlink() {
                return Err("approval store parent directory must not be a symlink".to_string());
            }
            if !meta.file_type().is_dir() {
                return Err("approval store parent path is not a directory".to_string());
            }
        }
        Err(err) if err.kind() == std::io::ErrorKind::NotFound => {
            // Walk up to the first existing ancestor, refuse if it is a symlink, then create missing dirs.
            let mut cur = parent;
            while !cur.exists() && fs::symlink_metadata(cur).is_err() {
                match cur.parent() {
                    Some(p) if !p.as_os_str().is_empty() => cur = p,
                    _ => break,
                }
            }
            if let Ok(meta) = fs::symlink_metadata(cur) {
                if meta.file_type().is_symlink() {
                    return Err("approval store ancestor directory must not be a symlink".to_string());
                }
                if !meta.file_type().is_dir() {
                    return Err("approval store ancestor path is not a directory".to_string());
                }
            }
            DirBuilder::new()
                .recursive(true)
                .mode(0o700)
                .create(parent)
                .map_err(|e| format!("failed to create approval store directory: {e}"))?;
            let meta = fs::symlink_metadata(parent)
                .map_err(|e| format!("failed to inspect approval store directory: {e}"))?;
            if meta.file_type().is_symlink() || !meta.file_type().is_dir() {
                return Err("approval store parent directory is unsafe".to_string());
            }
        }
        Err(err) => {
            return Err(format!("failed to inspect approval store directory: {err}"));
        }
    }
    Ok(parent)
}

fn check_target_not_symlink(path: &Path) -> Result<bool, String> {
    match fs::symlink_metadata(path) {
        Ok(meta) => {
            if meta.file_type().is_symlink() {
                return Err("approval store path must not be a symlink".to_string());
            }
            if !meta.file_type().is_file() {
                return Err("approval store path must be a regular file".to_string());
            }
            Ok(true)
        }
        Err(err) if err.kind() == std::io::ErrorKind::NotFound => Ok(false),
        Err(err) => Err(format!("failed to inspect approval store: {err}")),
    }
}

/// Read and strictly parse the approval store from `path`.
/// Returns `(store, exists)`. Corrupt/unreadable/symlinked files return `Err`.
pub fn load_store_from_path(path: &Path) -> Result<(HybridApprovalStoreFile, bool), String> {
    if !path.is_absolute() {
        return Err("approval store path must be an absolute path".to_string());
    }
    if let Some(parent) = path.parent() {
        if let Ok(meta) = fs::symlink_metadata(parent) {
            if meta.file_type().is_symlink() {
                return Err("approval store parent directory must not be a symlink".to_string());
            }
            if !meta.file_type().is_dir() {
                return Err("approval store parent path is not a directory".to_string());
            }
        }
    }
    if !check_target_not_symlink(path)? {
        return Ok((HybridApprovalStoreFile::default(), false));
    }

    let mut file = OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC)
        .open(path)
        .map_err(|e| format!("failed to open approval store: {e}"))?;
    let meta = file
        .metadata()
        .map_err(|e| format!("failed to stat approval store: {e}"))?;
    if !meta.file_type().is_file() {
        return Err("approval store is not a regular file".to_string());
    }
    let euid = unsafe { libc::geteuid() };
    if meta.uid() != euid && meta.uid() != 0 {
        return Err("approval store must be owned by the current user or root".to_string());
    }
    if (meta.mode() & 0o022) != 0 {
        return Err("approval store must not be group- or world-writable".to_string());
    }
    if meta.len() > MAX_STORE_BYTES {
        return Err("approval store exceeds maximum allowed size".to_string());
    }

    let mut content = String::new();
    std::io::Read::by_ref(&mut file)
        .take(MAX_STORE_BYTES + 1)
        .read_to_string(&mut content)
        .map_err(|e| format!("failed to read approval store: {e}"))?;
    if content.len() as u64 > MAX_STORE_BYTES {
        return Err("approval store grew past maximum allowed size".to_string());
    }

    let store: HybridApprovalStoreFile = serde_json::from_str(&content)
        .map_err(|e| format!("approval store is corrupt or has invalid schema: {e}"))?;
    validate_store(&store)?;
    Ok((store, true))
}

/// Atomically write `store` to `path` with `0600` permissions, rejecting symlinks.
pub fn save_store_atomic(path: &Path, store: &HybridApprovalStoreFile) -> Result<(), String> {
    validate_store(store)?;
    let parent = ensure_safe_parent_dir(path)?;
    let _ = check_target_not_symlink(path)?;

    let mut normalized = store.clone();
    for entry in &mut normalized.entries {
        entry.package_digest = normalize_hex_sha256(&entry.package_digest)?;
    }
    for pub_entry in &mut normalized.trusted_publishers {
        pub_entry.pubkey_sha256 = normalize_hex_sha256(&pub_entry.pubkey_sha256)?;
    }
    for rev in &mut normalized.revoked_publishers {
        if let Ok(lower) = normalize_hex_sha256(rev) {
            *rev = lower;
        }
    }

    let mut json = serde_json::to_vec_pretty(&normalized)
        .map_err(|e| format!("failed to serialize approval store: {e}"))?;
    json.push(b'\n');
    if json.len() as u64 > MAX_STORE_BYTES {
        return Err("serialized approval store exceeds maximum allowed size".to_string());
    }

    let seq = TMP_SEQ.fetch_add(1, Ordering::Relaxed);
    let tmp_name = format!(
        ".hybrid-approvals.tmp.{}.{}",
        std::process::id(),
        seq
    );
    let tmp_path = parent.join(tmp_name);

    let mut tmp_file = OpenOptions::new()
        .write(true)
        .create_new(true)
        .mode(0o600)
        .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC)
        .open(&tmp_path)
        .map_err(|e| format!("failed to create temporary approval store file: {e}"))?;

    let write_res = (|| -> Result<(), String> {
        tmp_file
            .write_all(&json)
            .map_err(|e| format!("failed to write temporary approval store file: {e}"))?;
        tmp_file
            .set_permissions(fs::Permissions::from_mode(0o600))
            .map_err(|e| format!("failed to set permissions on temporary approval store file: {e}"))?;
        tmp_file
            .sync_all()
            .map_err(|e| format!("failed to sync temporary approval store file: {e}"))?;
        Ok(())
    })();
    drop(tmp_file);
    if let Err(err) = write_res {
        let _ = fs::remove_file(&tmp_path);
        return Err(err);
    }

    if let Err(err) = fs::rename(&tmp_path, path) {
        let _ = fs::remove_file(&tmp_path);
        return Err(format!("failed to replace approval store atomically: {err}"));
    }

    if let Ok(dir_file) = OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_DIRECTORY | libc::O_NOFOLLOW | libc::O_CLOEXEC)
        .open(parent)
    {
        let _ = dir_file.sync_all();
    }

    Ok(())
}

pub fn to_policy_view(
    path: &Path,
    store: &HybridApprovalStoreFile,
    exists: bool,
) -> HybridPolicyView {
    let env_active = is_env_kill_switch_active();
    HybridPolicyView {
        store_path: path.display().to_string(),
        exists,
        kill_switch_json: store.kill_switch,
        kill_switch_env_active: env_active,
        kill_switch_effective: store.kill_switch || env_active,
        entries: store.entries.iter().map(HybridApprovalEntryView::from).collect(),
        trusted_publishers: store
            .trusted_publishers
            .iter()
            .map(HybridPublisherPolicyView::from)
            .collect(),
        revoked_publishers: store.revoked_publishers.clone(),
    }
}

pub fn load_policy(path: &Path) -> Result<HybridPolicyView, String> {
    let (store, exists) = load_store_from_path(path)?;
    Ok(to_policy_view(path, &store, exists))
}

#[derive(Debug, Clone)]
pub struct ApprovePackageRequest {
    pub package_digest: String,
    pub package_id: String,
    pub trust_tier: String,
    pub max_mem_mib: u32,
    pub max_timeout_ms: u32,
    pub allow_tiles: bool,
}

pub fn approve_package(path: &Path, req: ApprovePackageRequest) -> Result<HybridPolicyView, String> {
    with_mutation_lock(|| {
        let digest = normalize_hex_sha256(&req.package_digest)?;
        if !is_valid_package_id(&req.package_id) {
            return Err("invalid package_id".to_string());
        }
        let tier = HybridTrustTier::parse(&req.trust_tier)?;
        validate_limits(req.max_mem_mib, req.max_timeout_ms)?;

        let (mut store, _) = load_store_from_path(path)?;
        if let Some(existing) = store.entries.iter_mut().find(|e| {
            normalize_hex_sha256(&e.package_digest).ok().as_deref() == Some(digest.as_str())
        }) {
            if existing.status == HybridApprovalStatus::Revoked {
                return Err(
                    "package digest is revoked; remove the revocation entry explicitly before approving"
                        .to_string(),
                );
            }
            existing.package_digest = digest;
            existing.package_id = req.package_id;
            existing.status = HybridApprovalStatus::Approved;
            existing.trust_tier = tier;
            existing.max_mem_mib = req.max_mem_mib;
            existing.max_timeout_ms = req.max_timeout_ms;
            existing.allow_tiles = req.allow_tiles;
        } else {
            store.entries.push(HybridApprovalEntryFile {
                package_digest: digest,
                package_id: req.package_id,
                status: HybridApprovalStatus::Approved,
                trust_tier: tier,
                max_mem_mib: req.max_mem_mib,
                max_timeout_ms: req.max_timeout_ms,
                allow_tiles: req.allow_tiles,
            });
        }

        save_store_atomic(path, &store)?;
        Ok(to_policy_view(path, &store, true))
    })
}

#[derive(Debug, Clone)]
pub struct TrustPublisherRequest {
    pub publisher_id: String,
    pub pubkey_sha256: String,
    pub trust_tier: String,
    pub max_mem_mib: u32,
    pub max_timeout_ms: u32,
    pub allow_tiles: bool,
}

pub fn trust_publisher(path: &Path, req: TrustPublisherRequest) -> Result<HybridPolicyView, String> {
    with_mutation_lock(|| {
        if !is_valid_publisher_id(&req.publisher_id) {
            return Err("invalid publisher_id".to_string());
        }
        let pubkey = normalize_hex_sha256(&req.pubkey_sha256)?;
        let tier = HybridTrustTier::parse(&req.trust_tier)?;
        validate_limits(req.max_mem_mib, req.max_timeout_ms)?;

        let (mut store, _) = load_store_from_path(path)?;
        // Revocation always takes precedence until explicitly unrevoked.
        let is_revoked = store.revoked_publishers.iter().any(|r| {
            r == &req.publisher_id || normalize_hex_sha256(r).ok().as_deref() == Some(pubkey.as_str())
        });
        if is_revoked {
            return Err(
                "publisher or key is revoked; unrevoke it explicitly before trusting".to_string(),
            );
        }

        if let Some(existing) = store.trusted_publishers.iter_mut().find(|p| {
            p.publisher_id == req.publisher_id
                && normalize_hex_sha256(&p.pubkey_sha256).ok().as_deref() == Some(pubkey.as_str())
        }) {
            existing.trust_tier = tier;
            existing.max_mem_mib = req.max_mem_mib;
            existing.max_timeout_ms = req.max_timeout_ms;
            existing.allow_tiles = req.allow_tiles;
        } else {
            store.trusted_publishers.push(HybridPublisherPolicyFile {
                publisher_id: req.publisher_id,
                pubkey_sha256: pubkey,
                trust_tier: tier,
                max_mem_mib: req.max_mem_mib,
                max_timeout_ms: req.max_timeout_ms,
                allow_tiles: req.allow_tiles,
            });
        }

        save_store_atomic(path, &store)?;
        Ok(to_policy_view(path, &store, true))
    })
}

pub fn revoke_entry(path: &Path, package_digest: &str) -> Result<HybridPolicyView, String> {
    with_mutation_lock(|| {
        let digest = normalize_hex_sha256(package_digest)?;
        let (mut store, _) = load_store_from_path(path)?;
        let entry = store
            .entries
            .iter_mut()
            .find(|e| normalize_hex_sha256(&e.package_digest).ok().as_deref() == Some(digest.as_str()))
            .ok_or_else(|| "package digest not found in approval store".to_string())?;
        entry.status = HybridApprovalStatus::Revoked;
        save_store_atomic(path, &store)?;
        Ok(to_policy_view(path, &store, true))
    })
}

pub fn remove_entry(path: &Path, package_digest: &str) -> Result<HybridPolicyView, String> {
    with_mutation_lock(|| {
        let digest = normalize_hex_sha256(package_digest)?;
        let (mut store, _) = load_store_from_path(path)?;
        let before = store.entries.len();
        store
            .entries
            .retain(|e| normalize_hex_sha256(&e.package_digest).ok().as_deref() != Some(digest.as_str()));
        if store.entries.len() == before {
            return Err("package digest not found in approval store".to_string());
        }
        save_store_atomic(path, &store)?;
        Ok(to_policy_view(path, &store, true))
    })
}

pub fn revoke_publisher(path: &Path, target: &str) -> Result<HybridPolicyView, String> {
    with_mutation_lock(|| {
        let normalized = match normalize_hex_sha256(target) {
            Ok(lower) => lower,
            Err(_) if is_valid_publisher_id(target) => target.to_string(),
            Err(_) => return Err("target must be a valid publisher_id or 64-char hex pubkey SHA-256".to_string()),
        };
        let (mut store, _) = load_store_from_path(path)?;
        let already_present = store.revoked_publishers.iter().any(|r| {
            if let Ok(lower) = normalize_hex_sha256(r) {
                lower == normalized
            } else {
                r == &normalized
            }
        });
        if !already_present {
            store.revoked_publishers.push(normalized);
        }
        save_store_atomic(path, &store)?;
        Ok(to_policy_view(path, &store, true))
    })
}

pub fn unrevoke_publisher(path: &Path, target: &str) -> Result<HybridPolicyView, String> {
    with_mutation_lock(|| {
        let normalized = match normalize_hex_sha256(target) {
            Ok(lower) => lower,
            Err(_) if is_valid_publisher_id(target) => target.to_string(),
            Err(_) => return Err("target must be a valid publisher_id or 64-char hex pubkey SHA-256".to_string()),
        };
        let (mut store, _) = load_store_from_path(path)?;
        let before = store.revoked_publishers.len();
        store.revoked_publishers.retain(|r| {
            if let Ok(lower) = normalize_hex_sha256(r) {
                lower != normalized
            } else {
                r != &normalized
            }
        });
        if store.revoked_publishers.len() == before {
            return Err("publisher or key not found in revoked_publishers".to_string());
        }
        save_store_atomic(path, &store)?;
        Ok(to_policy_view(path, &store, true))
    })
}

pub fn set_kill_switch(path: &Path, active: bool) -> Result<HybridPolicyView, String> {
    with_mutation_lock(|| {
        let (mut store, _) = load_store_from_path(path)?;
        store.kill_switch = active;
        save_store_atomic(path, &store)?;
        Ok(to_policy_view(path, &store, true))
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::os::unix::fs::{symlink, PermissionsExt};

    fn make_temp_dir(label: &str) -> PathBuf {
        let dir = std::env::temp_dir().join(format!(
            "sheepstation-hybrid-approvals-test-{label}-{}-{}",
            std::process::id(),
            TMP_SEQ.fetch_add(1, Ordering::Relaxed)
        ));
        fs::create_dir_all(&dir).unwrap();
        dir
    }

    fn digest_a() -> String {
        "a".repeat(64)
    }

    fn pubkey_b() -> String {
        "b".repeat(64)
    }

    #[test]
    fn absent_store_loads_empty_fail_closed() {
        let dir = make_temp_dir("absent");
        let path = dir.join("hybrid-approvals.json");
        let view = load_policy(&path).unwrap();
        assert!(!view.exists);
        assert!(view.entries.is_empty());
        assert!(view.trusted_publishers.is_empty());
        assert!(view.revoked_publishers.is_empty());
        assert!(!view.kill_switch_json);
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn round_trip_strict_schema_and_0600_perms() {
        let dir = make_temp_dir("roundtrip");
        let path = dir.join("hybrid-approvals.json");

        approve_package(
            &path,
            ApprovePackageRequest {
                package_digest: digest_a().to_ascii_uppercase(),
                package_id: "com.example.calc".to_string(),
                trust_tier: "local_dev".to_string(),
                max_mem_mib: 128,
                max_timeout_ms: 5000,
                allow_tiles: true,
            },
        )
        .unwrap();

        trust_publisher(
            &path,
            TrustPublisherRequest {
                publisher_id: "acme.dev".to_string(),
                pubkey_sha256: pubkey_b().to_ascii_uppercase(),
                trust_tier: "third_party".to_string(),
                max_mem_mib: 256,
                max_timeout_ms: 10000,
                allow_tiles: false,
            },
        )
        .unwrap();

        // Check exact 0600 permissions.
        let mode = fs::metadata(&path).unwrap().permissions().mode() & 0o777;
        assert_eq!(mode, 0o600);

        // Verify exact JSON keys match C++ strict schema (zero extra keys!).
        let raw = fs::read_to_string(&path).unwrap();
        let val: serde_json::Value = serde_json::from_str(&raw).unwrap();
        let root_keys: HashSet<_> = val.as_object().unwrap().keys().map(String::as_str).collect();
        assert_eq!(
            root_keys,
            HashSet::from(["entries", "trusted_publishers", "revoked_publishers", "kill_switch"])
        );
        let entry_keys: HashSet<_> = val["entries"][0]
            .as_object()
            .unwrap()
            .keys()
            .map(String::as_str)
            .collect();
        assert_eq!(
            entry_keys,
            HashSet::from([
                "package_digest",
                "package_id",
                "status",
                "trust_tier",
                "max_mem_mib",
                "max_timeout_ms",
                "allow_tiles",
            ])
        );
        assert_eq!(val["entries"][0]["package_digest"], digest_a());

        let pub_keys: HashSet<_> = val["trusted_publishers"][0]
            .as_object()
            .unwrap()
            .keys()
            .map(String::as_str)
            .collect();
        assert_eq!(
            pub_keys,
            HashSet::from([
                "publisher_id",
                "pubkey_sha256",
                "trust_tier",
                "max_mem_mib",
                "max_timeout_ms",
                "allow_tiles",
            ])
        );
        assert_eq!(val["trusted_publishers"][0]["pubkey_sha256"], pubkey_b());

        // Reload matches.
        let view = load_policy(&path).unwrap();
        assert!(view.exists);
        assert_eq!(view.entries.len(), 1);
        assert_eq!(view.trusted_publishers.len(), 1);

        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn refuses_unknown_fields_and_corrupt_files_without_overwriting() {
        let dir = make_temp_dir("corrupt");
        let path = dir.join("hybrid-approvals.json");

        let unknown_json = r#"{"entries":[],"trusted_publishers":[],"revoked_publishers":[],"kill_switch":false,"extra":1}"#;
        fs::write(&path, unknown_json).unwrap();
        assert!(load_policy(&path).is_err());
        assert!(set_kill_switch(&path, true).is_err());
        assert_eq!(fs::read_to_string(&path).unwrap(), unknown_json);

        let bad_json = "{not valid json";
        fs::write(&path, bad_json).unwrap();
        assert!(approve_package(
            &path,
            ApprovePackageRequest {
                package_digest: digest_a(),
                package_id: "com.example.app".to_string(),
                trust_tier: "local_dev".to_string(),
                max_mem_mib: 64,
                max_timeout_ms: 5000,
                allow_tiles: false,
            },
        )
        .is_err());
        assert_eq!(fs::read_to_string(&path).unwrap(), bad_json);

        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn refuses_symlinked_file_and_parent_dir() {
        let dir = make_temp_dir("symlink");
        let real_file = dir.join("real.json");
        fs::write(&real_file, "{}").unwrap();
        let link_file = dir.join("hybrid-approvals.json");
        symlink(&real_file, &link_file).unwrap();

        assert!(load_policy(&link_file).is_err());
        assert!(set_kill_switch(&link_file, true).is_err());

        let real_dir = dir.join("real_dir");
        fs::create_dir_all(&real_dir).unwrap();
        let link_dir = dir.join("link_dir");
        symlink(&real_dir, &link_dir).unwrap();
        let under_link_dir = link_dir.join("hybrid-approvals.json");
        assert!(set_kill_switch(&under_link_dir, true).is_err());

        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn revocation_precedence_and_kill_switch_toggle() {
        let dir = make_temp_dir("revoke");
        let path = dir.join("hybrid-approvals.json");

        approve_package(
            &path,
            ApprovePackageRequest {
                package_digest: digest_a(),
                package_id: "com.example.tool".to_string(),
                trust_tier: "local_dev".to_string(),
                max_mem_mib: 128,
                max_timeout_ms: 5000,
                allow_tiles: false,
            },
        )
        .unwrap();

        let revoked = revoke_entry(&path, &digest_a()).unwrap();
        assert_eq!(revoked.entries[0].status, "revoked");

        // Re-approving a revoked digest must fail until explicitly removed.
        assert!(approve_package(
            &path,
            ApprovePackageRequest {
                package_digest: digest_a(),
                package_id: "com.example.tool".to_string(),
                trust_tier: "local_dev".to_string(),
                max_mem_mib: 128,
                max_timeout_ms: 5000,
                allow_tiles: false,
            },
        )
        .is_err());

        let removed = remove_entry(&path, &digest_a()).unwrap();
        assert!(removed.entries.is_empty());

        // Publisher revocation blocks trust_publisher until unrevoked.
        revoke_publisher(&path, "evil.pub").unwrap();
        assert!(trust_publisher(
            &path,
            TrustPublisherRequest {
                publisher_id: "evil.pub".to_string(),
                pubkey_sha256: pubkey_b(),
                trust_tier: "third_party".to_string(),
                max_mem_mib: 128,
                max_timeout_ms: 5000,
                allow_tiles: false,
            },
        )
        .is_err());

        revoke_publisher(&path, &pubkey_b().to_ascii_uppercase()).unwrap();
        unrevoke_publisher(&path, "evil.pub").unwrap();
        // Still blocked because pubkey_sha256 is revoked!
        assert!(trust_publisher(
            &path,
            TrustPublisherRequest {
                publisher_id: "evil.pub".to_string(),
                pubkey_sha256: pubkey_b(),
                trust_tier: "third_party".to_string(),
                max_mem_mib: 128,
                max_timeout_ms: 5000,
                allow_tiles: false,
            },
        )
        .is_err());

        unrevoke_publisher(&path, &pubkey_b()).unwrap();
        let trusted = trust_publisher(
            &path,
            TrustPublisherRequest {
                publisher_id: "evil.pub".to_string(),
                pubkey_sha256: pubkey_b(),
                trust_tier: "third_party".to_string(),
                max_mem_mib: 128,
                max_timeout_ms: 5000,
                allow_tiles: false,
            },
        )
        .unwrap();
        assert_eq!(trusted.trusted_publishers.len(), 1);

        let ks_on = set_kill_switch(&path, true).unwrap();
        assert!(ks_on.kill_switch_json);
        let ks_off = set_kill_switch(&path, false).unwrap();
        assert!(!ks_off.kill_switch_json);

        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn parser_accepts_valid_and_rejects_injection_or_garbage() {
        let d = digest_a();
        let pk = pubkey_b();
        let unsigned = format!(
            r#"[HYBRID-PENDING-APPROVAL] {{"package_digest":"{d}","package_id":"com.example.calc","has_valid_sig":false,"publisher_id":"","pubkey_sha256":"","requested_mem_mib":128,"allow_tiles":true}}"#
        );
        let parsed = parse_pending_approval_line("vm-1", &unsigned).unwrap();
        assert_eq!(parsed.vm_id, "vm-1");
        assert_eq!(parsed.package_digest, d);
        assert_eq!(parsed.package_id, "com.example.calc");
        assert!(!parsed.has_valid_sig);
        assert_eq!(parsed.requested_mem_mib, 128);
        assert!(parsed.allow_tiles);

        let signed = format!(
            r#"[HYBRID-PENDING-APPROVAL] {{"package_digest":"{d}","package_id":"com.example.calc","has_valid_sig":true,"publisher_id":"Acme.Dev_1","pubkey_sha256":"{pk}","requested_mem_mib":256,"allow_tiles":false}}"#
        );
        let parsed_s = parse_pending_approval_line("vm-2", &signed).unwrap();
        assert!(parsed_s.has_valid_sig);
        assert_eq!(parsed_s.publisher_id, "Acme.Dev_1");
        assert_eq!(parsed_s.pubkey_sha256, pk);

        // Wrong prefix, extra field, control chars, uppercase digest, oversized line, invalid id, unsigned with publisher
        assert!(parse_pending_approval_line("vm", "[OTHER] {}").is_none());
        assert!(parse_pending_approval_line(
            "vm",
            &format!(r#"[HYBRID-PENDING-APPROVAL] {{"package_digest":"{d}","package_id":"com.example.calc","has_valid_sig":false,"publisher_id":"","pubkey_sha256":"","requested_mem_mib":128,"allow_tiles":true,"extra":1}}"#)
        ).is_none());
        assert!(parse_pending_approval_line(
            "vm",
            &format!(r#"[HYBRID-PENDING-APPROVAL] {{"package_digest":"{d}","package_id":"com.example.calc","has_valid_sig":false,"publisher_id":"spoof","pubkey_sha256":"","requested_mem_mib":128,"allow_tiles":true}}"#)
        ).is_none());
        assert!(parse_pending_approval_line(
            "vm",
            &format!(r#"[HYBRID-PENDING-APPROVAL] {{"package_digest":"{}","package_id":"com.example.calc","has_valid_sig":false,"publisher_id":"","pubkey_sha256":"","requested_mem_mib":128,"allow_tiles":true}}"#, "A".repeat(64))
        ).is_none());
        assert!(parse_pending_approval_line(
            "vm",
            &format!(r#"[HYBRID-PENDING-APPROVAL] {{"package_digest":"{d}","package_id":"<script>","has_valid_sig":false,"publisher_id":"","pubkey_sha256":"","requested_mem_mib":128,"allow_tiles":true}}"#)
        ).is_none());
        assert!(parse_pending_approval_line(
            "vm",
            &format!(r#"[HYBRID-PENDING-APPROVAL] {{"package_digest":"{d}","package_id":"com.example.calc","has_valid_sig":false,"publisher_id":"","pubkey_sha256":"","requested_mem_mib":9999,"allow_tiles":true}}"#)
        ).is_none());
        assert!(parse_pending_approval_line(
            "vm",
            &format!("{unsigned}\n")
        ).is_none());
        assert!(parse_pending_approval_line(
            "vm",
            &format!("[HYBRID-PENDING-APPROVAL] {}", "x".repeat(MAX_PENDING_LINE_BYTES))
        ).is_none());
        assert!(parse_pending_approval_line(
            "vm",
            &format!(r#"[HYBRID-PENDING-APPROVAL] {{"package_digest":"{d}","package_id":"com.example.calc","has_valid_sig":true,"publisher_id":"","pubkey_sha256":"{pk}","requested_mem_mib":128,"allow_tiles":false}}"#)
        ).is_none());
    }

    #[test]
    fn validators_match_cpp_rules() {
        assert!(is_valid_package_id("a"));
        assert!(is_valid_package_id("com.example.app_1-2"));
        assert!(!is_valid_package_id(""));
        assert!(!is_valid_package_id("Com.Example"));
        assert!(!is_valid_package_id(".hidden"));
        assert!(!is_valid_package_id(&"a".repeat(65)));

        assert!(is_valid_publisher_id("Acme.Dev_1-2"));
        assert!(!is_valid_publisher_id(""));
        assert!(!is_valid_publisher_id("bad id"));
        assert!(!is_valid_publisher_id("bad/id"));
        assert!(!is_valid_publisher_id(&"A".repeat(65)));
    }

    #[test]
    fn kill_switch_env_fails_closed_for_unrecognized_and_non_utf8() {
        use std::os::unix::ffi::OsStrExt;
        assert!(!parse_kill_switch_env_os(None));
        assert!(!parse_kill_switch_env_os(Some(OsStr::new(""))));
        assert!(!parse_kill_switch_env_os(Some(OsStr::new("0"))));
        assert!(!parse_kill_switch_env_os(Some(OsStr::new("FALSE"))));
        assert!(!parse_kill_switch_env_os(Some(OsStr::new("No"))));
        assert!(parse_kill_switch_env_os(Some(OsStr::new("1"))));
        assert!(parse_kill_switch_env_os(Some(OsStr::new("garbage"))));
        assert!(parse_kill_switch_env_os(Some(OsStr::from_bytes(&[0xFF, 0xFE]))));
    }

    #[test]
    fn refuses_group_or_world_writable_store() {
        let dir = make_temp_dir("perms");
        let path = dir.join("hybrid-approvals.json");
        let valid_json = r#"{"entries":[],"trusted_publishers":[],"revoked_publishers":[],"kill_switch":false}"#;
        fs::write(&path, valid_json).unwrap();
        fs::set_permissions(&path, fs::Permissions::from_mode(0o660)).unwrap();
        assert!(load_policy(&path).is_err());
        fs::set_permissions(&path, fs::Permissions::from_mode(0o642)).unwrap();
        assert!(load_policy(&path).is_err());
        fs::set_permissions(&path, fs::Permissions::from_mode(0o600)).unwrap();
        assert!(load_policy(&path).is_ok());
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn creates_missing_parent_dir_with_0700_perms() {
        let root = make_temp_dir("dir0700");
        let nested = root.join("sub").join("hybrid-approvals.json");
        set_kill_switch(&nested, true).unwrap();
        let mode = fs::metadata(root.join("sub")).unwrap().permissions().mode() & 0o777;
        assert_eq!(mode, 0o700);
        let file_mode = fs::metadata(&nested).unwrap().permissions().mode() & 0o777;
        assert_eq!(file_mode, 0o600);
        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn concurrent_mutations_preserve_every_update() {
        let dir = make_temp_dir("concurrent");
        let path = dir.join("hybrid-approvals.json");
        let mut handles = Vec::new();
        for i in 0..8u8 {
            let p = path.clone();
            handles.push(std::thread::spawn(move || {
                let digest = format!("{i:064x}");
                approve_package(
                    &p,
                    ApprovePackageRequest {
                        package_digest: digest,
                        package_id: format!("com.example.app{i}"),
                        trust_tier: "local_dev".to_string(),
                        max_mem_mib: 64,
                        max_timeout_ms: 5000,
                        allow_tiles: false,
                    },
                )
                .unwrap();
                revoke_publisher(&p, &format!("pub-{i}")).unwrap();
            }));
        }
        let ks_path = path.clone();
        handles.push(std::thread::spawn(move || {
            set_kill_switch(&ks_path, true).unwrap();
        }));
        for h in handles {
            h.join().unwrap();
        }
        let view = load_policy(&path).unwrap();
        assert_eq!(view.entries.len(), 8);
        assert_eq!(view.revoked_publishers.len(), 8);
        assert!(view.kill_switch_json);
        let _ = fs::remove_dir_all(&dir);
    }
}
