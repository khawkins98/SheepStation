//! Pairing token issuance, SHA-256 verification, and per-client capability grants (#160 D1 §2-3).

use crate::mcp::audit::{ensure_private_dir, format_utc_now};
use crate::mcp::consent::McpCapability;
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::collections::{BTreeMap, BTreeSet, HashMap};
use std::fs::{self, OpenOptions};
use std::io::Write;
use std::path::{Path, PathBuf};
use std::sync::Mutex;
use std::time::{Duration, Instant};

pub const CLIENTS_FILE_NAME: &str = "clients.json";
pub const TOKEN_PREFIX_TAG: &str = "ssmcp_v1_";
const DENY_COOLDOWN: Duration = Duration::from_secs(30);

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
#[serde(deny_unknown_fields)]
pub struct PairedClientRecord {
    pub client_id: String,
    pub name: String,
    pub token_sha256: String,
    pub token_prefix: String,
    pub created_at_utc: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub last_used_at_utc: Option<String>,
    /// Persistent "Always Allow" grants: `vm_id -> capabilities`.
    #[serde(default)]
    pub grants: BTreeMap<String, BTreeSet<McpCapability>>,
}

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
#[serde(deny_unknown_fields)]
struct ClientsFile {
    schema: u32,
    clients: Vec<PairedClientRecord>,
}

#[derive(Debug, Clone)]
pub struct AuthenticatedClient {
    pub client_id: String,
    pub name: String,
    pub token_sha256: String,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum GrantStatus {
    Allowed,
    DeniedCooldown,
    PromptRequired,
}

/// From `record_live_decision`: the run the user was asked about has ended.
pub(super) const RUN_ENDED: &str = "run-ended";

struct StoreInner {
    dir: PathBuf,
    clients: Vec<PairedClientRecord>,
    /// In-memory "Allow This Session" grants: `(client_id, vm_id) -> set(cap)`.
    session_grants: HashMap<(String, String), BTreeSet<McpCapability>>,
    /// In-memory "Deny This Session" grants: `(client_id, vm_id) -> set(cap)`.
    session_denies: HashMap<(String, String), BTreeSet<McpCapability>>,
    /// Goes up whenever the session grants of a Mac end, so a late answer to a prompt cannot give one
    /// to the next run.
    runs: HashMap<String, u64>,
    /// Short per-session deny cooldown to stop prompt spam (`#160` D1 §6).
    deny_cooldowns: HashMap<(String, String, McpCapability), Instant>,
}

pub struct ClientStore {
    inner: Mutex<StoreInner>,
}

impl ClientStore {
    pub fn open(dir: &Path) -> Result<Self, String> {
        ensure_private_dir(dir)?;
        let path = dir.join(CLIENTS_FILE_NAME);
        let clients = if path.exists() {
            let meta = fs::symlink_metadata(&path)
                .map_err(|e| format!("Cannot inspect MCP clients store: {e}"))?;
            if meta.file_type().is_symlink() || !meta.is_file() {
                return Err("MCP clients store must be a regular non-symlink file".to_string());
            }
            let bytes = fs::read(&path)
                .map_err(|e| format!("Cannot read MCP clients store: {e}"))?;
            let parsed: ClientsFile = serde_json::from_slice(&bytes)
                .map_err(|e| format!("MCP clients store is malformed: {e}"))?;
            if parsed.schema != 1 {
                return Err(format!("Unsupported MCP clients schema {}", parsed.schema));
            }
            let mut clients = parsed.clients;
            // This app never saves these. If the file has one, it was edited, so it gives nothing.
            for client in &mut clients {
                for set in client.grants.values_mut() {
                    set.retain(|cap| !cap.session_only());
                }
                client.grants.retain(|_, set| !set.is_empty());
            }
            clients
        } else {
            Vec::new()
        };
        Ok(Self {
            inner: Mutex::new(StoreInner {
                dir: dir.to_path_buf(),
                clients,
                session_grants: HashMap::new(),
                runs: HashMap::new(),
                session_denies: HashMap::new(),
                deny_cooldowns: HashMap::new(),
            }),
        })
    }

    pub fn list_clients(&self) -> Vec<PairedClientRecord> {
        self.inner
            .lock()
            .map(|g| g.clients.clone())
            .unwrap_or_default()
    }

    pub fn pair_client(&self, name: &str) -> Result<(PairedClientRecord, String), String> {
        let trimmed = name.trim();
        if trimmed.is_empty() {
            return Err("Client name cannot be empty.".to_string());
        }
        if trimmed.len() > 80 || trimmed.chars().any(|c| c.is_control()) {
            return Err("Client name must be 1 to 80 printable characters.".to_string());
        }
        let client_id = generate_uuid_v4()?;
        let token = generate_mcp_token()?;
        let record = PairedClientRecord {
            client_id,
            name: trimmed.to_string(),
            token_sha256: sha256_hex(token.as_bytes()),
            token_prefix: token.chars().take(16).collect(),
            created_at_utc: format_utc_now(),
            last_used_at_utc: None,
            grants: BTreeMap::new(),
        };
        let mut guard = self
            .inner
            .lock()
            .map_err(|_| "MCP client store lock poisoned".to_string())?;
        guard.clients.push(record.clone());
        save_clients_file(&guard.dir, &guard.clients)?;
        Ok((record, token))
    }

    pub fn rotate_token(&self, client_id: &str) -> Result<(PairedClientRecord, String), String> {
        let token = generate_mcp_token()?;
        let hash = sha256_hex(token.as_bytes());
        let prefix: String = token.chars().take(16).collect();
        let mut guard = self
            .inner
            .lock()
            .map_err(|_| "MCP client store lock poisoned".to_string())?;
        let Some(idx) = guard.clients.iter().position(|c| c.client_id == client_id) else {
            return Err("Paired client was not found.".to_string());
        };
        guard.clients[idx].token_sha256 = hash;
        guard.clients[idx].token_prefix = prefix;
        let updated = guard.clients[idx].clone();
        save_clients_file(&guard.dir, &guard.clients)?;
        Ok((updated, token))
    }

    pub fn revoke_client(&self, client_id: &str) -> Result<bool, String> {
        let mut guard = self
            .inner
            .lock()
            .map_err(|_| "MCP client store lock poisoned".to_string())?;
        let before = guard.clients.len();
        guard.clients.retain(|c| c.client_id != client_id);
        let removed = guard.clients.len() != before;
        guard.session_grants.retain(|(cid, _), _| cid != client_id);
        guard.session_denies.retain(|(cid, _), _| cid != client_id);
        guard
            .deny_cooldowns
            .retain(|(cid, _, _), _| cid != client_id);
        if removed {
            save_clients_file(&guard.dir, &guard.clients)?;
        }
        Ok(removed)
    }

    pub fn revoke_all(&self) -> Result<(), String> {
        let mut guard = self
            .inner
            .lock()
            .map_err(|_| "MCP client store lock poisoned".to_string())?;
        guard.clients.clear();
        guard.session_grants.clear();
        guard.session_denies.clear();
        guard.deny_cooldowns.clear();
        save_clients_file(&guard.dir, &guard.clients)?;
        Ok(())
    }

    pub fn revoke_client_grant(
        &self,
        client_id: &str,
        vm_id: &str,
        capability: McpCapability,
    ) -> Result<(), String> {
        let mut guard = self
            .inner
            .lock()
            .map_err(|_| "MCP client store lock poisoned".to_string())?;
        if let Some(client) = guard.clients.iter_mut().find(|c| c.client_id == client_id) {
            if let Some(set) = client.grants.get_mut(vm_id) {
                set.remove(&capability);
                if set.is_empty() {
                    client.grants.remove(vm_id);
                }
            }
        }
        if let Some(set) = guard
            .session_grants
            .get_mut(&(client_id.to_string(), vm_id.to_string()))
        {
            set.remove(&capability);
        }
        save_clients_file(&guard.dir, &guard.clients)?;
        Ok(())
    }

    pub fn prune_vm_grants(&self, vm_id: &str) -> Result<(), String> {
        let mut guard = self.inner.lock()
            .map_err(|_| "MCP client store lock poisoned".to_string())?;
        let mut changed = false;
        for client in &mut guard.clients {
            changed |= client.grants.remove(vm_id).is_some();
        }
        if changed {
            save_clients_file(&guard.dir, &guard.clients)?;
        }
        Ok(())
    }

    /// The "Allow This Session" grants of a client, by Mac.
    pub fn session_grants(&self, client_id: &str) -> BTreeMap<String, BTreeSet<McpCapability>> {
        self.inner.lock().map_or_else(
            |_| BTreeMap::new(),
            |guard| {
                guard
                    .session_grants
                    .iter()
                    .filter(|((client, _), caps)| client == client_id && !caps.is_empty())
                    .map(|((_, vm_id), caps)| (vm_id.clone(), caps.clone()))
                    .collect()
            },
        )
    }

    /// Withdraw one permission from every client for the rest of this session.
    pub fn end_session_capability(&self, vm_id: &str, capability: McpCapability) {
        if let Ok(mut guard) = self.inner.lock() {
            for ((_, granted_vm), caps) in &mut guard.session_grants {
                if granted_vm == vm_id {
                    caps.remove(&capability);
                }
            }
        }
    }

    pub(super) fn vm_run(&self, vm_id: &str) -> u64 {
        self.inner.lock().map_or(0, |guard| guard.runs.get(vm_id).copied().unwrap_or(0))
    }

    /// Call when a run of the Mac ends or it is restarted in place.
    pub fn clear_session_grants_for_vm(&self, vm_id: &str) {
        if let Ok(mut guard) = self.inner.lock() {
            *guard.runs.entry(vm_id.to_string()).or_default() += 1;
            guard.session_grants.retain(|(_, vid), _| vid != vm_id);
            guard.session_denies.retain(|(_, vid), _| vid != vm_id);
            guard.deny_cooldowns.retain(|(_, vid, _), _| vid != vm_id);
        }
    }

    pub fn authenticate(&self, raw_token: &str) -> Option<AuthenticatedClient> {
        let trimmed = raw_token.trim();
        if trimmed.is_empty() || !trimmed.starts_with(TOKEN_PREFIX_TAG) {
            return None;
        }
        let presented_hash = sha256_hex(trimmed.as_bytes());
        let mut guard = self.inner.lock().ok()?;
        let mut matched_idx = None;
        for (idx, client) in guard.clients.iter().enumerate() {
            if constant_time_eq(client.token_sha256.as_bytes(), presented_hash.as_bytes()) {
                matched_idx = Some(idx);
            }
        }
        let idx = matched_idx?;
        let now = format_utc_now();
        guard.clients[idx].last_used_at_utc = Some(now);
        let auth = AuthenticatedClient {
            client_id: guard.clients[idx].client_id.clone(),
            name: guard.clients[idx].name.clone(),
            token_sha256: guard.clients[idx].token_sha256.clone(),
        };
        let _ = save_clients_file(&guard.dir, &guard.clients);
        Some(auth)
    }

    pub fn is_client_active(&self, client_id: &str) -> bool {
        self.inner
            .lock()
            .map(|g| g.clients.iter().any(|c| c.client_id == client_id))
            .unwrap_or(false)
    }

    pub fn is_client_token_current(&self, client_id: &str, token_sha256: &str) -> bool {
        self.inner
            .lock()
            .map(|g| {
                g.clients.iter().any(|c| {
                    c.client_id == client_id
                        && constant_time_eq(c.token_sha256.as_bytes(), token_sha256.as_bytes())
                })
            })
            .unwrap_or(false)
    }

    pub fn check_grant(
        &self,
        client_id: &str,
        vm_id: &str,
        capability: McpCapability,
    ) -> GrantStatus {
        let Ok(mut guard) = self.inner.lock() else {
            return GrantStatus::DeniedCooldown;
        };
        let Some(client) = guard.clients.iter().find(|c| c.client_id == client_id) else {
            return GrantStatus::DeniedCooldown;
        };
        if client
            .grants
            .get(vm_id)
            .is_some_and(|set| set.contains(&capability))
        {
            return GrantStatus::Allowed;
        }
        let key = (client_id.to_string(), vm_id.to_string());
        if guard
            .session_grants
            .get(&key)
            .is_some_and(|set| set.contains(&capability))
        {
            return GrantStatus::Allowed;
        }
        if guard
            .session_denies
            .get(&key)
            .is_some_and(|set| set.contains(&capability))
        {
            return GrantStatus::DeniedCooldown;
        }
        let cd_key = (client_id.to_string(), vm_id.to_string(), capability);
        if let Some(until) = guard.deny_cooldowns.get(&cd_key) {
            if Instant::now() < *until {
                return GrantStatus::DeniedCooldown;
            }
            guard.deny_cooldowns.remove(&cd_key);
        }
        GrantStatus::PromptRequired
    }

    pub fn record_decision(
        &self,
        client_id: &str,
        vm_id: &str,
        capability: McpCapability,
        decision: crate::mcp::consent::ConsentDecision,
    ) -> Result<(), String> {
        self.record_live_decision(client_id, vm_id, capability, decision, self.vm_run(vm_id), &|| false)
    }

    pub(super) fn record_live_decision(
        &self,
        client_id: &str,
        vm_id: &str,
        capability: McpCapability,
        decision: crate::mcp::consent::ConsentDecision,
        run: u64,
        disconnected: &dyn Fn() -> bool,
    ) -> Result<(), String> {
        use crate::mcp::consent::ConsentDecision;
        let mut guard = self
            .inner
            .lock()
            .map_err(|_| "MCP client store lock poisoned".to_string())?;
        // Deletion closes bound connections before pruning under this lock.
        // A waiter blocked behind pruning must not restore a deleted grant.
        if disconnected() {
            return Err("client-disconnected".into());
        }
        // Always Allow is for every run, so it does not matter which one was asked about.
        if decision != ConsentDecision::AllowAlways && guard.runs.get(vm_id).copied().unwrap_or(0) != run {
            return Err(RUN_ENDED.into());
        }
        let key = (client_id.to_string(), vm_id.to_string());
        let cd_key = (client_id.to_string(), vm_id.to_string(), capability);
        match decision {
            ConsentDecision::AllowAlways if capability.session_only() => {
                return Err(crate::mcp::consent::session_only_error(capability));
            }
            ConsentDecision::AllowAlways => {
                if let Some(client) = guard.clients.iter_mut().find(|c| c.client_id == client_id) {
                    client
                        .grants
                        .entry(vm_id.to_string())
                        .or_default()
                        .insert(capability);
                    save_clients_file(&guard.dir, &guard.clients)?;
                }
                guard.deny_cooldowns.remove(&cd_key);
            }
            ConsentDecision::AllowSession => {
                guard
                    .session_grants
                    .entry(key)
                    .or_default()
                    .insert(capability);
                guard.deny_cooldowns.remove(&cd_key);
            }
            ConsentDecision::DenySession => {
                guard
                    .session_denies
                    .entry(key)
                    .or_default()
                    .insert(capability);
            }
            ConsentDecision::Deny => {
                guard
                    .deny_cooldowns
                    .insert(cd_key, Instant::now() + DENY_COOLDOWN);
            }
        }
        Ok(())
    }
}

fn save_clients_file(dir: &Path, clients: &[PairedClientRecord]) -> Result<(), String> {
    ensure_private_dir(dir)?;
    let path = dir.join(CLIENTS_FILE_NAME);
    let tmp = dir.join(format!(".clients.tmp.{}", std::process::id()));
    let payload = ClientsFile {
        schema: 1,
        clients: clients.to_vec(),
    };
    let encoded = serde_json::to_vec_pretty(&payload).map_err(|e| e.to_string())?;
    let mut opts = OpenOptions::new();
    opts.write(true).create(true).truncate(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        opts.mode(0o600);
        opts.custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC);
    }
    let mut file = opts
        .open(&tmp)
        .map_err(|e| format!("Cannot write MCP clients file: {e}"))?;
    file.write_all(&encoded)
        .and_then(|()| file.sync_all())
        .map_err(|e| {
            let _ = fs::remove_file(&tmp);
            format!("Cannot flush MCP clients file: {e}")
        })?;
    fs::rename(&tmp, &path).map_err(|e| {
        let _ = fs::remove_file(&tmp);
        format!("Cannot commit MCP clients file: {e}")
    })
}

pub fn generate_random_bytes<const N: usize>() -> Result<[u8; N], String> {
    let mut buf = [0u8; N];
    #[cfg(target_os = "macos")]
    {
        if unsafe { libc::getentropy(buf.as_mut_ptr().cast(), N) } == 0 {
            return Ok(buf);
        }
    }
    use std::io::Read;
    let mut urandom = fs::File::open("/dev/urandom")
        .map_err(|e| format!("Cannot open /dev/urandom for CSPRNG: {e}"))?;
    urandom
        .read_exact(&mut buf)
        .map_err(|e| format!("Cannot read CSPRNG entropy: {e}"))?;
    Ok(buf)
}

pub fn generate_mcp_token() -> Result<String, String> {
    let bytes = generate_random_bytes::<32>()?;
    let hex: String = bytes.iter().map(|b| format!("{b:02x}")).collect();
    Ok(format!("{TOKEN_PREFIX_TAG}{hex}"))
}

/// 128-bit (32 lowercase hex chars) session nonce for `NS_GUEST_AGENT_NONCE` (`#158` C1 §1.2, §4.1).
pub fn generate_guest_agent_nonce() -> Result<String, String> {
    let bytes = generate_random_bytes::<16>()?;
    Ok(bytes.iter().map(|b| format!("{b:02x}")).collect())
}

/// Validate a 128-bit (32 lowercase hex chars) `NS_GUEST_AGENT_NONCE` value.
pub fn is_valid_guest_agent_nonce(nonce: &str) -> bool {
    nonce.len() == 32 && nonce.bytes().all(|b| matches!(b, b'0'..=b'9' | b'a'..=b'f'))
}

fn generate_uuid_v4() -> Result<String, String> {
    let mut b = generate_random_bytes::<16>()?;
    b[6] = (b[6] & 0x0f) | 0x40;
    b[8] = (b[8] & 0x3f) | 0x80;
    Ok(format!(
        "{:02x}{:02x}{:02x}{:02x}-{:02x}{:02x}-{:02x}{:02x}-{:02x}{:02x}-{:02x}{:02x}{:02x}{:02x}{:02x}{:02x}",
        b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]
    ))
}

pub fn sha256_hex(data: &[u8]) -> String {
    let digest = Sha256::digest(data);
    digest.iter().map(|b| format!("{b:02x}")).collect()
}

pub fn constant_time_eq(a: &[u8], b: &[u8]) -> bool {
    if a.len() != b.len() {
        return false;
    }
    let mut diff = 0u8;
    for (&x, &y) in a.iter().zip(b.iter()) {
        diff |= x ^ y;
    }
    diff == 0
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::mcp::consent::ConsentDecision;

    #[test]
    fn reject_unknown_schema_and_fields() {
        let dir = std::env::temp_dir().join(format!("ss-mcp-schema-{}", std::process::id()));
        ensure_private_dir(&dir).unwrap();
        for data in [r#"{"schema":2,"clients":[]}"#, r#"{"schema":1,"clients":[],"unknown":true}"#] {
            fs::write(dir.join(CLIENTS_FILE_NAME), data).unwrap();
            assert!(ClientStore::open(&dir).is_err());
        }
        fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn pair_authenticate_rotate_and_revoke_store_no_plaintext_tokens() {
        let dir = std::env::temp_dir().join(format!("ss-mcp-auth-test-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        let store = ClientStore::open(&dir).unwrap();
        let (rec, token) = store.pair_client("Claude Desktop").unwrap();
        assert!(token.starts_with(TOKEN_PREFIX_TAG));
        assert_eq!(token.len(), TOKEN_PREFIX_TAG.len() + 64);

        let on_disk = fs::read_to_string(dir.join(CLIENTS_FILE_NAME)).unwrap();
        assert!(!on_disk.contains(&token));
        assert!(on_disk.contains(&rec.token_sha256));

        let authed = store.authenticate(&token).unwrap();
        assert_eq!(authed.client_id, rec.client_id);
        assert!(store.authenticate("ssmcp_v1_wrong").is_none());

        let (_, rotated) = store.rotate_token(&rec.client_id).unwrap();
        assert_ne!(rotated, token);
        assert!(store.authenticate(&token).is_none());
        assert!(store.authenticate(&rotated).is_some());

        store
            .record_decision(
                &rec.client_id,
                "mac1",
                McpCapability::ObserveUi,
                ConsentDecision::AllowAlways,
            )
            .unwrap();
        assert_eq!(
            store.check_grant(&rec.client_id, "mac1", McpCapability::ObserveUi),
            GrantStatus::Allowed
        );
        // Screen sharing remains separate by default (Q2).
        assert_eq!(
            store.check_grant(&rec.client_id, "mac1", McpCapability::ShareScreen),
            GrantStatus::PromptRequired
        );

        assert!(store.revoke_client(&rec.client_id).unwrap());
        assert!(store.authenticate(&rotated).is_none());
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn a_session_only_permission_is_never_saved_or_loaded() {
        let dir = std::env::temp_dir().join(format!("ss-mcp-session-only-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        let store = ClientStore::open(&dir).unwrap();
        let (rec, _) = store.pair_client("Client").unwrap();
        let allowed = |store: &ClientStore, cap| store.check_grant(&rec.client_id, "mac1", cap);
        let (read, agent) = (McpCapability::ReadFiles, McpCapability::AgentVerbs);

        // Always Allow for the agent does not cover reading, and reading cannot have its own.
        store.record_decision(&rec.client_id, "mac1", agent, ConsentDecision::AllowAlways).unwrap();
        assert_eq!(allowed(&store, read), GrantStatus::PromptRequired);
        assert!(store.record_decision(&rec.client_id, "mac1", read, ConsentDecision::AllowAlways).is_err());
        assert_eq!(allowed(&store, read), GrantStatus::PromptRequired);

        store.record_decision(&rec.client_id, "mac1", read, ConsentDecision::AllowSession).unwrap();
        store.record_decision(&rec.client_id, "mac1", agent, ConsentDecision::AllowAlways).unwrap();
        assert_eq!(allowed(&store, read), GrantStatus::Allowed);
        let path = dir.join(CLIENTS_FILE_NAME);
        let saved = fs::read_to_string(&path).unwrap();
        assert!(saved.contains("agent_verbs") && !saved.contains("read_files"), "{saved}");
        assert_eq!(allowed(&ClientStore::open(&dir).unwrap(), read), GrantStatus::PromptRequired);

        // Written in by hand: ignored, and the client keeps its other grants.
        fs::write(&path, saved.replace("\"agent_verbs\"", "\"agent_verbs\", \"read_files\"")).unwrap();
        let edited = ClientStore::open(&dir).unwrap();
        assert_eq!(allowed(&edited, read), GrantStatus::PromptRequired);
        assert_eq!(allowed(&edited, agent), GrantStatus::Allowed);
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn guest_agent_nonce_is_32_lowercase_hex() {
        let nonce = generate_guest_agent_nonce().unwrap();
        assert_eq!(nonce.len(), 32);
        assert!(is_valid_guest_agent_nonce(&nonce));
        assert!(!is_valid_guest_agent_nonce(""));
        assert!(!is_valid_guest_agent_nonce("0123456789abcdef0123456789abcde"));
        assert!(!is_valid_guest_agent_nonce("0123456789ABCDEF0123456789ABCDEF"));
        assert!(!is_valid_guest_agent_nonce("0123456789abcdef0123456789abcdeg"));
    }
}
