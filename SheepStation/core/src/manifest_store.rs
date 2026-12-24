//! One cooperative library commit protocol. Reads never normalize or write.
//! A typed projection is retained alongside raw records: field deltas preserve
//! unknown fields and disjoint edits, rather than replacing a stale whole Vec.
use serde::de::DeserializeOwned;
use serde::{Deserialize, Serialize};
use serde_json::Value;
use sha2::{Digest, Sha256};
use std::collections::{BTreeMap, BTreeSet};
#[cfg(any(test, feature = "test-support"))]
use std::fs;
use std::fs::File;
#[path = "manifest_fs.rs"]
mod manifest_fs;
use manifest_fs::{Access, Metadata};
use std::io::{Read, Write};
use std::ops::{Deref, DerefMut};
use std::os::fd::AsRawFd;

use std::path::{Path, PathBuf};

const LIMIT: u64 = 16 * 1024 * 1024;
#[derive(Debug)]
pub enum CommitError {
    BeforePublish(String),
    Conflict(String),
    VisibleIndeterminate(String),
}
impl CommitError {
    // A conflict can mean another writer already references a prepared object.
    // Only a definite prepublication failure permits guarded local rollback.
    pub fn preserve_preparation(&self) -> bool {
        !matches!(self, Self::BeforePublish(_))
    }
    pub fn is_visible(&self) -> bool {
        matches!(self, Self::VisibleIndeterminate(_))
    }
}
impl std::fmt::Display for CommitError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::BeforePublish(s) => write!(f, "The library update was not saved: {s}"),
            Self::Conflict(s) => write!(f, "The library update cannot continue: {s}"),
            Self::VisibleIndeterminate(s) => write!(f, "The library update may already be saved. Prior and staged files are preserved; finish its recovery before changing storage: {s}"),
        }
    }
}
impl From<String> for CommitError {
    fn from(e: String) -> Self {
        Self::BeforePublish(e)
    }
}
impl From<CommitError> for String {
    fn from(e: CommitError) -> String {
        e.to_string()
    }
}
fn before(e: impl std::fmt::Display) -> CommitError {
    CommitError::BeforePublish(e.to_string())
}
fn conflict(e: impl Into<String>) -> CommitError {
    CommitError::Conflict(e.into())
}
fn digest(bytes: &[u8]) -> String {
    format!("{:x}", Sha256::digest(bytes))
}
fn random_token() -> Result<String, CommitError> {
    let mut bytes = [0u8; 16];
    File::open("/dev/urandom")
        .and_then(|mut f| f.read_exact(&mut bytes))
        .map_err(before)?;
    Ok(bytes.iter().map(|b| format!("{b:02x}")).collect())
}
fn token(s: &str) -> bool {
    s.len() == 32
        && s.bytes()
            .all(|c| c.is_ascii_digit() || (b'a'..=b'f').contains(&c))
}
#[derive(Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct Envelope {
    schema: u32,
    revision: String,
    // Record incarnation is stable through edits, new after deletion/recreation.
    // Global revision alone cannot detect an ID recreated with identical fields.
    incarnations: BTreeMap<String, String>,
    profiles: Vec<Value>,
}
struct Raw {
    bytes: Option<Vec<u8>>,
    revision: String,
    legacy: bool,
    records: BTreeMap<String, Value>,
    order: Vec<String>,
    incarnations: BTreeMap<String, String>,
}
fn profile_id(v: &Value) -> Result<String, CommitError> {
    let id = v
        .as_object()
        .and_then(|o| o.get("id"))
        .and_then(Value::as_str)
        .ok_or_else(|| before("profile has no string ID"))?;
    if id.is_empty()
        || id.len() > 255
        || id.contains('/')
        || id.contains('\\')
        || id == "."
        || id == ".."
        || id.contains('\0')
    {
        return Err(before("invalid profile ID"));
    }
    Ok(id.into())
}
fn read_bytes_using(io: &Access, path: &Path) -> Result<Option<Vec<u8>>, CommitError> {
    let file = match io.open(
        path,
        libc::O_RDONLY | libc::O_NOFOLLOW | libc::O_NONBLOCK,
        0,
    ) {
        Ok(f) => f,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(None),
        Err(e) => return Err(before(e)),
    };
    let a = file.metadata().map(Metadata::from).map_err(before)?;
    if !a.is_file() || a.nlink() != 1 || a.len() > LIMIT {
        return Err(before("unsafe or oversized library file"));
    }
    let mut bytes = Vec::new();
    (&file)
        .take(LIMIT + 1)
        .read_to_end(&mut bytes)
        .map_err(before)?;
    let b = file.metadata().map(Metadata::from).map_err(before)?;
    let named = io.metadata(path).map_err(before)?;
    let stable = |m: &Metadata| {
        a.dev() == m.dev()
            && a.ino() == m.ino()
            && a.len() == m.len()
            && a.nlink() == m.nlink()
            && a.mtime() == m.mtime()
            && a.mtime_nsec() == m.mtime_nsec()
    };
    if bytes.len() as u64 != a.len() || !stable(&b) || !stable(&named) {
        return Err(conflict("library changed during read"));
    }
    Ok(Some(bytes))
}
fn read_raw_using(io: &Access, path: &Path) -> Result<Raw, CommitError> {
    let bytes = read_bytes_using(io, path)?;
    let (legacy, revision, profiles, mut incarnations) = match bytes.as_ref() {
        None => (true, "missing".into(), Vec::new(), BTreeMap::new()),
        Some(b) => {
            let value: Value = serde_json::from_slice(b).map_err(before)?;
            if let Value::Array(profiles) = value {
                (true, digest(b), profiles, BTreeMap::new())
            } else {
                let e: Envelope = serde_json::from_value(value).map_err(before)?;
                if e.schema != 2 || !token(&e.revision) {
                    return Err(before("unsupported library schema/revision"));
                }
                (false, e.revision, e.profiles, e.incarnations)
            }
        }
    };
    let mut records = BTreeMap::new();
    let mut order = Vec::new();
    for value in profiles {
        let id = profile_id(&value)?;
        if records.insert(id.clone(), value).is_some() {
            return Err(before("duplicate profile ID"));
        }
        order.push(id.clone());
        if legacy {
            incarnations.insert(id.clone(), format!("legacy:{revision}:{id}"));
        }
    }
    if records.len() != incarnations.len()
        || records.keys().any(|id| !incarnations.contains_key(id))
        || (!legacy && incarnations.values().any(|v| !token(v)))
    {
        return Err(before("invalid profile incarnation set"));
    }
    Ok(Raw {
        bytes,
        revision,
        legacy,
        records,
        order,
        incarnations,
    })
}
pub struct Snapshot<P> {
    profiles: Vec<P>,
    read_error: Option<String>,
    base_projection: BTreeMap<String, Value>,
    raw_intents: BTreeMap<String, BTreeMap<String, Option<Value>>>,
    base: Raw,
    path: PathBuf,
    access: Access,
}
impl<P> Deref for Snapshot<P> {
    type Target = Vec<P>;
    fn deref(&self) -> &Vec<P> {
        &self.profiles
    }
}
impl<P> DerefMut for Snapshot<P> {
    fn deref_mut(&mut self) -> &mut Vec<P> {
        &mut self.profiles
    }
}
impl<P> IntoIterator for Snapshot<P> {
    type Item = P;
    type IntoIter = std::vec::IntoIter<P>;
    fn into_iter(self) -> Self::IntoIter {
        self.profiles.into_iter()
    }
}
impl<P> Snapshot<P> {
    // Explicit raw intent is separate from typed default normalization. None
    // means remove the key; Some(Null) means retain an explicit JSON null.
    // It carries no storage ownership authority: the caller still needs its
    // concrete owner and admission barrier before changing selected storage.
    pub(crate) fn set_raw_field(
        &mut self,
        id: &str,
        key: &str,
        value: Option<Value>,
    ) -> Result<(), CommitError> {
        if key == "id" || !self.base.records.contains_key(id) {
            return Err(before(
                "raw intent requires an existing unchanged profile ID",
            ));
        }
        self.raw_intents
            .entry(id.into())
            .or_default()
            .insert(key.into(), value);
        Ok(())
    }
    pub(crate) fn has_stable_incarnations(&self) -> bool {
        !self.base.legacy
    }
    pub(crate) fn original_bytes(&self) -> Option<&[u8]> {
        self.base.bytes.as_deref()
    }
    pub(crate) fn raw_record(&self, id: &str) -> Option<&Value> {
        self.base.records.get(id)
    }
    pub(crate) fn incarnation(&self, id: &str) -> Option<&str> {
        self.base.incarnations.get(id).map(String::as_str)
    }

    pub(crate) fn unreadable(path: &Path, error: String) -> Self {
        Self {
            profiles: Vec::new(),
            read_error: Some(error),
            base_projection: BTreeMap::new(),
            raw_intents: BTreeMap::new(),
            base: Raw {
                bytes: None,
                revision: String::new(),
                legacy: false,
                records: BTreeMap::new(),
                order: Vec::new(),
                incarnations: BTreeMap::new(),
            },
            path: path.into(),
            access: Access::default(),
        }
    }

    pub fn into_profiles(self) -> Vec<P> {
        self.profiles
    }
}
fn load_using<P: Serialize + DeserializeOwned>(
    io: &Access,
    path: &Path,
) -> Result<Snapshot<P>, CommitError> {
    let base = read_raw_using(io, path)?;
    let mut profiles = Vec::new();
    let mut base_projection = BTreeMap::new();
    for id in &base.order {
        let p: P = serde_json::from_value(base.records[id].clone()).map_err(before)?;
        base_projection.insert(id.clone(), serde_json::to_value(&p).map_err(before)?);
        profiles.push(p);
    }
    Ok(Snapshot {
        profiles,
        read_error: None,
        base_projection,
        raw_intents: BTreeMap::new(),
        base,
        path: path.into(),
        access: io.clone(),
    })
}
impl<P: Serialize> Snapshot<P> {
    pub(crate) fn changed_ids(&self) -> Result<Vec<String>, CommitError> {
        let mut desired = BTreeMap::new();
        for p in &self.profiles {
            let value = serde_json::to_value(p).map_err(before)?;
            let id = profile_id(&value)?;
            if desired.insert(id, value).is_some() {
                return Err(before("duplicate desired ID"));
            }
        }
        let ids: BTreeSet<_> = self
            .base_projection
            .keys()
            .chain(desired.keys())
            .cloned()
            .collect();
        Ok(ids
            .into_iter()
            .filter(|id| {
                self.base_projection.get(id) != desired.get(id) || self.raw_intents.contains_key(id)
            })
            .collect())
    }
}
fn read_regular_using(io: &Access, path: &Path) -> Result<Option<Vec<u8>>, CommitError> {
    read_bytes_using(io, path)
}
fn write_new_synced_using(io: &Access, path: &Path, bytes: &[u8]) -> Result<(), CommitError> {
    write_exclusive_using(io, path, bytes)
}
fn sync_dir_using(io: &Access, path: &Path) -> Result<(), CommitError> {
    sync_directory_using(io, path)
}

struct CommitLock {
    file: File,
    owned: bool,
    creator_pid: libc::pid_t,
    path: PathBuf,
    parent: File,
    parent_path: PathBuf,
    access: Access,
}
impl CommitLock {
    fn acquire(io: &Access, parent: &Path) -> Result<Self, CommitError> {
        io.create_dir_all(parent).map_err(before)?;
        let path = parent.join(".library-commit.lock");
        let file = io
            .open(
                &path,
                libc::O_RDWR | libc::O_CREAT | libc::O_NOFOLLOW,
                0o600,
            )
            .map_err(before)?;
        let parent_file = io
            .open(
                parent,
                libc::O_RDONLY | libc::O_DIRECTORY | libc::O_NOFOLLOW,
                0,
            )
            .map_err(before)?;
        let mut guard = Self {
            file,
            owned: false,
            creator_pid: unsafe { libc::getpid() },
            path,
            parent: parent_file,
            parent_path: parent.into(),
            access: io.clone(),
        };
        guard.validate_names()?;
        if unsafe { libc::flock(guard.file.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } != 0 {
            return Err(conflict("library commit owner is busy"));
        }
        guard.owned = true;
        guard.validate()?;
        Ok(guard)
    }
    // Pure, allocation-free preflight is also safe in the actual fork control.
    fn owned_by_current_process(&self) -> bool {
        self.owned && unsafe { libc::getpid() } == self.creator_pid
    }
    fn validate(&self) -> Result<(), CommitError> {
        if !self.owned_by_current_process() {
            return Err(conflict(
                "library commit owner is not active in this process",
            ));
        }
        self.validate_names()
    }
    // Before acquisition this checks only the named files. It never authorizes
    // a transaction: mutation paths must use validate(), including process ownership.
    fn validate_names(&self) -> Result<(), CommitError> {
        let io = &self.access;
        let held_parent = self.parent.metadata().map(Metadata::from).map_err(before)?;
        let named_parent = io.metadata(&self.parent_path).map_err(before)?;
        if !named_parent.is_dir()
            || named_parent.dev() != held_parent.dev()
            || named_parent.ino() != held_parent.ino()
        {
            return Err(conflict("library directory inode changed"));
        }
        let a = self.file.metadata().map(Metadata::from).map_err(before)?;
        let b = io.metadata(&self.path).map_err(before)?;
        if !a.is_file()
            || a.nlink() != 1
            || !b.is_file()
            || b.nlink() != 1
            || a.dev() != b.dev()
            || a.ino() != b.ino()
        {
            return Err(conflict("library lock inode changed"));
        }
        Ok(())
    }
}
impl Drop for CommitLock {
    fn drop(&mut self) {
        if !self.owned_by_current_process() {
            return;
        }
        // This non-transferable library transaction belongs to this guard.
        // CLOEXEC closes only at exec: an unrelated concurrently forked child
        // can retain the OFD after our close and make the next real transaction
        // falsely busy. End this completed owner's lock before closing its fd.
        // A fork-copy is not a new owner: its Drop closes only its own fd
        // and must never unlock the still-live creator's shared description.
        // Bundle/Store leases intentionally inherited by an engine have a
        // different lifetime contract and must remain close-only.
        loop {
            if unsafe { libc::flock(self.file.as_raw_fd(), libc::LOCK_UN) } == 0 {
                break;
            }
            if std::io::Error::last_os_error().raw_os_error() != Some(libc::EINTR) {
                break;
            }
        }
        self.owned = false;
    }
}
fn with_commit_lock_using<T>(
    io: &Access,
    parent: &Path,
    operation: impl FnOnce() -> Result<T, CommitError>,
) -> Result<T, CommitError> {
    let lock = CommitLock::acquire(io, parent)?;
    require_settled_using(io, parent)?;
    lock.validate()?;
    operation()
}
// Indexed seams surround real filesystem effects. They exist only in tests;
// subprocess exits exercise dropped custody without pretending to simulate power loss.
#[cfg(any(test, feature = "test-support"))]
#[derive(Default)]
struct EffectFault {
    target: Option<usize>,
    crash: bool,
    hit: bool,
    trace: Vec<String>,
}
#[cfg(any(test, feature = "test-support"))]
thread_local! {
    static EFFECT_FAULT: std::cell::RefCell<Option<EffectFault>> = const { std::cell::RefCell::new(None) };
}
#[cfg(any(test, feature = "test-support"))]
pub(crate) fn test_effects<T>(
    target: Option<usize>,
    crash: bool,
    operation: impl FnOnce() -> T,
) -> (T, Vec<String>, bool) {
    EFFECT_FAULT.with(|slot| {
        *slot.borrow_mut() = Some(EffectFault {
            target,
            crash,
            ..Default::default()
        })
    });
    struct Clear;
    impl Drop for Clear {
        fn drop(&mut self) {
            EFFECT_FAULT.with(|slot| *slot.borrow_mut() = None);
        }
    }
    let clear = Clear;
    let result = operation();
    let fault = EFFECT_FAULT.with(|slot| slot.borrow_mut().take().unwrap());
    drop(clear);
    (result, fault.trace, fault.hit)
}
fn effect(path: &Path, stage: &str) -> Result<(), CommitError> {
    #[cfg(any(test, feature = "test-support"))]
    EFFECT_FAULT.with(|slot| {
        let mut state = slot.borrow_mut();
        if let Some(f) = state.as_mut() {
            let index = f.trace.len();
            f.trace.push(format!(
                "{stage}:{}",
                path.file_name().unwrap_or_default().to_string_lossy()
            ));
            if f.target == Some(index) {
                f.hit = true;
                if f.crash {
                    unsafe { libc::_exit(97) }
                }
                return Err(before(format!("injected manifest effect {index}: {stage}")));
            }
        }
        Ok(())
    })?;
    let _ = (path, stage);
    Ok(())
}
fn write_exclusive_using(io: &Access, path: &Path, bytes: &[u8]) -> Result<(), CommitError> {
    effect(path, "open")?;
    let mut f = io
        .open(
            path,
            libc::O_WRONLY | libc::O_CREAT | libc::O_EXCL | libc::O_NOFOLLOW,
            0o600,
        )
        .map_err(before)?;
    effect(path, "open_done")?;
    effect(path, "write")?;
    let split = bytes.len() / 2;
    f.write_all(&bytes[..split]).map_err(before)?;
    effect(path, "write_prefix_done")?;
    f.write_all(&bytes[split..]).map_err(before)?;
    effect(path, "write_done")?;
    effect(path, "file_sync")?;
    f.sync_all().map_err(before)?;
    effect(path, "file_sync_done")
}
fn preserve_original_using(io: &Access, parent: &Path, bytes: &[u8]) -> Result<(), CommitError> {
    let dir = parent.join(".manifest-originals");
    effect(&dir, "mkdir")?;
    match io.create_dir(&dir) {
        Ok(()) => {
            effect(&dir, "mkdir_done")?;
            sync_directory_using(io, parent)?;
        }
        Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => (),
        Err(e) => return Err(before(e)),
    }
    let m = io.metadata(&dir).map_err(before)?;
    if !m.is_dir() {
        return Err(before("original manifest destination is not a directory"));
    }
    let path = dir.join(format!("{}.json", digest(bytes)));
    match read_bytes_using(io, &path)? {
        Some(existing) => {
            if existing != bytes {
                return Err(conflict("original manifest collision"));
            }
        }
        None => write_exclusive_using(io, &path, bytes)?,
    }
    sync_directory_using(io, &dir)
}

pub const PENDING_NAME: &str = ".library-commit.pending";
#[derive(Clone, Copy, Serialize, Deserialize, PartialEq, Eq)]
#[serde(deny_unknown_fields)]
struct FileIdentity {
    device: u64,
    inode: u64,
}
fn identity_using(io: &Access, path: &Path) -> Result<FileIdentity, CommitError> {
    let m = io.metadata(path).map_err(before)?;
    Ok(FileIdentity {
        device: m.dev(),
        inode: m.ino(),
    })
}
#[derive(Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct PublicationPlan {
    schema: u32,
    library_identity: FileIdentity,
    lock_identity: FileIdentity,
    journal_identity: FileIdentity,
    archive_identity: FileIdentity,
    old_identity: Option<FileIdentity>,
    new_identity: FileIdentity,
    nonce: String,
    old_sha256: Option<String>,
    new_sha256: String,
    new_revision: String,
}
#[derive(Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct PublicationCompletion {
    schema: u32,
    nonce: String,
    plan_sha256: String,
    selected_sha256: Option<String>,
    published: bool,
}
fn valid_digest(s: &str) -> bool {
    s.len() == 64
        && s.bytes()
            .all(|c| c.is_ascii_digit() || (b'a'..=b'f').contains(&c))
}
fn directory_using(io: &Access, path: &Path) -> Result<(), CommitError> {
    effect(path, "mkdir")?;
    match io.create_dir(path) {
        Ok(()) => (),
        Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => (),
        Err(e) => return Err(before(e)),
    }
    effect(path, "mkdir_done")?;
    if !io.metadata(path).map_err(before)?.is_dir() {
        return Err(before("transaction path is not a directory"));
    }
    Ok(())
}
fn sync_directory_using(io: &Access, path: &Path) -> Result<(), CommitError> {
    effect(path, "directory_sync")?;
    io.open(path, libc::O_RDONLY | libc::O_NOFOLLOW, 0)
        .and_then(|f| f.sync_all())
        .map_err(before)?;
    effect(path, "directory_sync_done")
}
fn publish_barrier_using(
    io: &Access,
    parent: &Path,
    old: Option<&[u8]>,
    new: &[u8],
    revision: &str,
    old_identity: Option<FileIdentity>,
    new_identity: FileIdentity,
    owned_nonce: Option<&str>,
) -> Result<(PublicationPlan, Vec<u8>, PathBuf), CommitError> {
    require_settled_using(io, parent)?;
    let nonce = match owned_nonce {
        Some(value) if token(value) => value.to_owned(),
        Some(_) => return Err(before("invalid owned publication nonce")),
        None => random_token()?,
    };
    let root = parent.join(".manifest-transactions");
    directory_using(io, &root)?;
    sync_directory_using(io, parent)?;
    let archive = root.join(&nonce);
    effect(&archive, "mkdir")?;
    io.create_dir(&archive).map_err(before)?;
    effect(&archive, "mkdir_done")?;
    sync_directory_using(io, &root)?;
    let plan = PublicationPlan {
        schema: 1,
        library_identity: identity_using(io, parent)?,
        lock_identity: identity_using(io, &parent.join(".library-commit.lock"))?,
        journal_identity: identity_using(io, &root)?,
        archive_identity: identity_using(io, &archive)?,
        old_identity,
        new_identity,
        nonce,
        old_sha256: old.map(digest),
        new_sha256: digest(new),
        new_revision: revision.into(),
    };
    let bytes = serde_json::to_vec(&plan).map_err(before)?;
    write_exclusive_using(io, &archive.join("new.json"), new)?;
    write_exclusive_using(io, &archive.join("plan.json"), &bytes)?;
    sync_directory_using(io, &archive)?;
    write_exclusive_using(io, &parent.join(PENDING_NAME), &bytes)?;
    sync_directory_using(io, parent)?;
    Ok((plan, bytes, archive))
}
fn require_settled_using(io: &Access, parent: &Path) -> Result<(), CommitError> {
    match io.metadata(parent.join(PENDING_NAME)) {
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(()),
        Err(e) => Err(before(e)),
        Ok(_) => Err(conflict(
            "library publication requires explicit inspection and settlement",
        )),
    }
}
fn validate_publication_identity_using(
    io: &Access,
    parent: &Path,
    archive: &Path,
    plan: &PublicationPlan,
) -> Result<(), CommitError> {
    if identity_using(io, parent)? != plan.library_identity
        || identity_using(io, &parent.join(".library-commit.lock"))? != plan.lock_identity
        || identity_using(io, &parent.join(".manifest-transactions"))? != plan.journal_identity
        || identity_using(io, archive)? != plan.archive_identity
    {
        return Err(conflict("publication directory or owner identity changed"));
    }
    let names = io
        .read_dir(archive)
        .map_err(before)?
        .map(|e| e.map_err(before))
        .collect::<Result<Vec<_>, _>>()?;
    if names.len() > 3
        || names.iter().any(|n| {
            !matches!(
                n.to_str(),
                Some("plan.json" | "new.json" | "completion.json")
            )
        })
    {
        return Err(conflict("unknown publication archive entry; preserved"));
    }
    Ok(())
}
fn complete_publication_using(
    io: &Access,
    parent: &Path,
    path: &Path,
    plan: &PublicationPlan,
    bytes: &[u8],
    archive: &Path,
    published: bool,
) -> Result<(), CommitError> {
    validate_publication_identity_using(io, parent, archive, plan)?;
    // Namespace custody and byte identity are separate obligations. A retained
    // inode may be modified in place; never clear the barrier for substituted
    // current bytes or an altered journal, even if the cooperative lock survived.
    let current = read_bytes_using(io, path)?;
    let expected_identity = if published {
        Some(plan.new_identity)
    } else {
        plan.old_identity
    };
    let expected_hash = if published {
        Some(plan.new_sha256.clone())
    } else {
        plan.old_sha256.clone()
    };
    if current.as_deref().map(digest) != expected_hash
        || (if current.is_some() {
            Some(identity_using(io, path)?)
        } else {
            None
        }) != expected_identity
        || read_bytes_using(io, &archive.join("plan.json"))?.as_deref() != Some(bytes)
        || read_bytes_using(io, &archive.join("new.json"))?
            .as_deref()
            .map(digest)
            != Some(plan.new_sha256.clone())
    {
        return Err(conflict(
            "selected manifest or publication evidence changed; barrier preserved",
        ));
    }
    if let Some(old) = &plan.old_sha256 {
        if read_bytes_using(
            io,
            &parent
                .join(".manifest-originals")
                .join(format!("{old}.json")),
        )?
        .as_deref()
        .map(digest)
        .as_ref()
            != Some(old)
        {
            return Err(conflict("preserved original changed; barrier retained"));
        }
    }
    let selected = if published {
        Some(plan.new_sha256.clone())
    } else {
        plan.old_sha256.clone()
    };
    let completion = serde_json::to_vec(&PublicationCompletion {
        schema: 1,
        nonce: plan.nonce.clone(),
        plan_sha256: digest(bytes),
        selected_sha256: selected,
        published,
    })
    .map_err(before)?;
    let dest = archive.join("completion.json");
    if let Some(existing) = read_bytes_using(io, &dest)? {
        if existing != completion {
            return Err(conflict("publication completion collision"));
        }
    } else {
        write_exclusive_using(io, &dest, &completion)?;
    }
    sync_directory_using(io, archive)?;
    match read_bytes_using(io, &parent.join(PENDING_NAME))? {
        Some(marker) => {
            if marker != bytes {
                return Err(conflict(
                    "another or malformed publication marker is present",
                ));
            }
            effect(&parent.join(PENDING_NAME), "unlink")?;
            io.remove_file(parent.join(PENDING_NAME)).map_err(before)?;
            effect(&parent.join(PENDING_NAME), "unlink_done")?;
        }
        None => (),
    }
    sync_directory_using(io, parent)
}
/// Explicit host-only settlement. It selects only the actual old/new manifest
/// proven by the retained plan; it never writes a prior manifest back over current.
/// A nonce/hash supplied by a caller is not authority without this actual archive.
fn settle_using(io: &Access, path: &Path, nonce: &str) -> Result<(), CommitError> {
    if !token(nonce) {
        return Err(before("invalid publication nonce"));
    }
    let parent = path
        .parent()
        .ok_or_else(|| before("library has no parent"))?;
    let lock = CommitLock::acquire(io, parent)?;
    let archive = parent.join(".manifest-transactions").join(nonce);
    for dir in [parent.join(".manifest-transactions"), archive.clone()] {
        if !io.metadata(dir).map_err(before)?.is_dir() {
            return Err(before("unsafe publication archive"));
        }
    }
    let bytes = read_bytes_using(io, &archive.join("plan.json"))?
        .ok_or_else(|| before("missing publication plan"))?;
    let plan: PublicationPlan = serde_json::from_slice(&bytes).map_err(before)?;
    if plan.schema != 1
        || plan.nonce != nonce
        || !valid_digest(&plan.new_sha256)
        || !token(&plan.new_revision)
        || plan.old_sha256.as_ref().is_some_and(|s| !valid_digest(s))
        || serde_json::to_vec(&plan).map_err(before)? != bytes
    {
        return Err(before("invalid publication plan"));
    }
    validate_publication_identity_using(io, parent, &archive, &plan)?;
    if plan.old_sha256.is_some() != plan.old_identity.is_some() {
        return Err(before("invalid original publication identity"));
    }
    let new = read_bytes_using(io, &archive.join("new.json"))?
        .ok_or_else(|| before("missing prepared manifest"))?;
    let candidate = read_raw_using(io, &archive.join("new.json"))?;
    if digest(&new) != plan.new_sha256
        || candidate.legacy
        || candidate.revision != plan.new_revision
    {
        return Err(before("prepared manifest does not match plan"));
    }
    if let Some(old) = plan.old_sha256.as_ref() {
        let saved = read_bytes_using(
            io,
            &parent
                .join(".manifest-originals")
                .join(format!("{old}.json")),
        )?
        .ok_or_else(|| before("missing preserved original manifest"))?;
        if digest(&saved) != *old {
            return Err(before("preserved original manifest mismatch"));
        }
    }
    let marker = read_bytes_using(io, &parent.join(PENDING_NAME))?;
    if marker.as_ref().is_some_and(|m| m != &bytes) {
        return Err(conflict("a different publication owns the barrier"));
    }
    if marker.is_none() && read_bytes_using(io, &archive.join("completion.json"))?.is_none() {
        return Err(conflict("missing barrier is not completed publication"));
    }
    let current = read_bytes_using(io, path)?;
    let hash = current.as_deref().map(digest);
    let current_identity = if current.is_some() {
        Some(identity_using(io, path)?)
    } else {
        None
    };
    let published =
        if hash.as_ref() == Some(&plan.new_sha256) && current_identity == Some(plan.new_identity) {
            true
        } else if hash == plan.old_sha256 && current_identity == plan.old_identity {
            false
        } else {
            return Err(conflict(
                "current manifest is neither recorded baseline; historical evidence preserved",
            ));
        };
    if let Some(raw) = current {
        let _ = serde_json::from_slice::<Value>(&raw).map_err(before)?;
        io.open(path, libc::O_RDONLY | libc::O_NOFOLLOW, 0)
            .and_then(|f| f.sync_all())
            .map_err(before)?;
    }
    sync_directory_using(io, parent)?;
    lock.validate()?;
    complete_publication_using(io, parent, path, &plan, &bytes, &archive, published)
}

#[derive(Clone, Copy)]
pub enum CommitStage {
    BeforePrepare,
    BeforeRename,
    AfterRename,
    DirectorySync,
}
/// Fault callback is used by actual-module process tests. Production uses None.
fn commit_using<P: Serialize + DeserializeOwned>(
    io: &Access,
    snapshot: &Snapshot<P>,
    force_format_migration: bool,
    fault: Option<&dyn Fn(CommitStage) -> std::io::Result<()>>,
) -> Result<(), CommitError> {
    commit_with_lock_using(io, snapshot, force_format_migration, fault, None, None)
}
fn commit_with_lock_using<P: Serialize + DeserializeOwned>(
    io: &Access,
    snapshot: &Snapshot<P>,
    force_format_migration: bool,
    fault: Option<&dyn Fn(CommitStage) -> std::io::Result<()>>,
    held_lock: Option<&CommitLock>,
    owned_nonce: Option<&str>,
) -> Result<(), CommitError> {
    if let Some(error) = snapshot.read_error.as_ref() {
        return Err(before(error));
    }
    let mut desired = BTreeMap::new();
    let mut desired_order = Vec::new();
    for p in &snapshot.profiles {
        let value = serde_json::to_value(p).map_err(before)?;
        let id = profile_id(&value)?;
        if desired.insert(id.clone(), value).is_some() {
            return Err(before("duplicate desired profile ID"));
        }
        desired_order.push(id);
    }
    let parent = snapshot
        .path
        .parent()
        .ok_or_else(|| before("library has no parent"))?;
    let acquired;
    let lock = if let Some(lock) = held_lock {
        lock
    } else {
        acquired = CommitLock::acquire(io, parent)?;
        &acquired
    };
    lock.validate()?;
    require_settled_using(io, parent)?;
    if let Some(f) = fault {
        f(CommitStage::BeforePrepare).map_err(before)?;
    }
    let mut latest = read_raw_using(io, &snapshot.path)?;
    for record in latest.records.values() {
        let _: P = serde_json::from_value(record.clone()).map_err(before)?;
    }
    let mut changed = false;
    for (id, base) in &snapshot.base_projection {
        let want = desired.get(id);
        let intents = snapshot.raw_intents.get(id);
        if want == Some(base) && intents.is_none() {
            continue;
        }
        if latest.incarnations.get(id) != snapshot.base.incarnations.get(id) {
            return Err(conflict(format!("profile {id} was removed/recreated")));
        }
        let current = latest
            .records
            .get_mut(id)
            .ok_or_else(|| conflict(format!("profile {id} was removed")))?;
        if want.is_none() {
            if current != &snapshot.base.records[id] {
                return Err(conflict(format!("profile {id} changed before deletion")));
            }
            latest.records.remove(id);
            latest.incarnations.remove(id);
            latest.order.retain(|v| v != id);
            changed = true;
            continue;
        }
        // Compare known typed fields, patch the latest RAW object. Unknown fields
        // and unrelated/profile-name edits survive a storage-field transaction.
        let old = base
            .as_object()
            .ok_or_else(|| before("profile projection is not an object"))?;
        let new = want
            .unwrap()
            .as_object()
            .ok_or_else(|| before("desired profile is not an object"))?;
        let expected_raw = snapshot.base.records[id]
            .as_object()
            .ok_or_else(|| before("base raw profile is not an object"))?;
        let keys: BTreeSet<_> = old
            .keys()
            .chain(new.keys())
            .chain(intents.into_iter().flat_map(|fields| fields.keys()))
            .cloned()
            .collect();
        let raw = current
            .as_object_mut()
            .ok_or_else(|| before("raw profile is not an object"))?;
        for key in keys {
            let intent = intents.and_then(|fields| fields.get(&key));
            if old.get(&key) == new.get(&key) && intent.is_none() {
                continue;
            }
            let desired_raw = match intent {
                Some(value) => value.as_ref(),
                None => new.get(&key),
            };
            if raw.get(&key) != expected_raw.get(&key) {
                return Err(conflict(format!("profile {id} field {key} changed")));
            }
            if raw.get(&key) == desired_raw {
                continue;
            }
            if let Some(value) = desired_raw {
                raw.insert(key, value.clone());
            } else {
                raw.remove(&key);
            }
            changed = true;
        }
    }
    for id in desired_order {
        if snapshot.base_projection.contains_key(&id) {
            continue;
        }
        if latest.records.contains_key(&id) {
            return Err(conflict(format!("new profile ID {id} already exists")));
        }
        latest.records.insert(id.clone(), desired[&id].clone());
        latest.incarnations.insert(id.clone(), random_token()?);
        latest.order.push(id);
        changed = true;
    }
    // Raw intents must still decode through the exact same typed reader.
    for record in latest.records.values() {
        let _: P = serde_json::from_value(record.clone()).map_err(before)?;
    }
    if !changed && !(force_format_migration && latest.legacy) {
        return Ok(());
    }
    if latest.legacy {
        for id in &latest.order {
            latest.incarnations.insert(id.clone(), random_token()?);
        }
    }
    let revision = random_token()?;
    let profiles = latest
        .order
        .iter()
        .map(|id| latest.records[id].clone())
        .collect();
    let data = serde_json::to_vec_pretty(&Envelope {
        schema: 2,
        revision: revision.clone(),
        incarnations: latest.incarnations,
        profiles,
    })
    .map_err(before)?;
    if data.len() as u64 > LIMIT {
        return Err(before("resulting library exceeds bound"));
    }
    // Save exact prior bytes durably BEFORE replacing their only active name.
    // This is mandatory for legacy format migration and also preserves evidence
    // for every later visible-but-indeterminate publication. Never auto-prune.
    if let Some(original) = latest.bytes.as_ref() {
        preserve_original_using(io, parent, original)?;
    }
    let old_identity = if latest.bytes.is_some() {
        Some(identity_using(io, &snapshot.path)?)
    } else {
        None
    };
    let temp = parent.join(format!(".vms.json.tmp-{}", random_token()?));
    write_exclusive_using(io, &temp, &data)?;
    let new_identity = identity_using(io, &temp)?;
    let (publication, plan_bytes, archive) = publish_barrier_using(
        io,
        parent,
        latest.bytes.as_deref(),
        &data,
        &revision,
        old_identity,
        new_identity,
        owned_nonce,
    )?;
    lock.validate()?;
    if let Some(f) = fault {
        f(CommitStage::BeforeRename).map_err(before)?;
    }
    lock.validate()?;
    // Cooperative writers hold this stable lock; still reread before publication
    // so an unexpected noncooperative replacement is a refusal, not lost data.
    validate_publication_identity_using(io, parent, &archive, &publication)?;
    let now_identity = if latest.bytes.is_some() {
        Some(identity_using(io, &snapshot.path)?)
    } else {
        None
    };
    if now_identity != old_identity
        || identity_using(io, &temp)? != new_identity
        || read_bytes_using(io, &temp)?.as_deref() != Some(data.as_slice())
        || read_bytes_using(io, &snapshot.path)? != latest.bytes
    {
        return Err(conflict("library changed before rename"));
    }
    effect(&snapshot.path, "rename")?;
    io.rename(&temp, &snapshot.path).map_err(before)?;
    let visible = |e| {
        CommitError::VisibleIndeterminate(format!(
            "{e}; preserved update record: {}",
            archive.display()
        ))
    };
    effect(&snapshot.path, "rename_done")
        .map_err(|e| visible(std::io::Error::other(e.to_string())))?;
    if let Some(f) = fault {
        f(CommitStage::AfterRename).map_err(visible)?;
        f(CommitStage::DirectorySync).map_err(visible)?;
    }
    sync_directory_using(io, parent).map_err(|e| visible(std::io::Error::other(e.to_string())))?;
    lock.validate()
        .map_err(|e| visible(std::io::Error::other(e.to_string())))?;
    complete_publication_using(
        io,
        parent,
        &snapshot.path,
        &publication,
        &plan_bytes,
        &archive,
        true,
    )
    .map_err(|e| visible(std::io::Error::other(e.to_string())))?;
    Ok(())
}

pub fn load<P: Serialize + DeserializeOwned>(
    path: &Path,
) -> Result<Snapshot<P>, CommitError> {
    load_using(&Access::default(), path)
}
// Retain the same stable cooperative library lock for a short concrete native
// publication. The native owner already holds bundle/Store/media custody; this
// guard is never acquired while waiting for those longer-lived owners.
pub(crate) struct AnchoredPublication<P> {
    lock: CommitLock,
    snapshot: Snapshot<P>,
}
impl<P: Serialize + DeserializeOwned> AnchoredPublication<P> {
    pub(crate) fn snapshot(&self) -> &Snapshot<P> {
        &self.snapshot
    }
    pub(crate) fn snapshot_mut(&mut self) -> &mut Snapshot<P> {
        &mut self.snapshot
    }
    pub(crate) fn commit(&self) -> Result<(), CommitError> {
        commit_with_lock_using(
            &self.lock.access,
            &self.snapshot,
            false,
            None,
            Some(&self.lock),
            None,
        )
    }
    pub(crate) fn commit_for_transition(&self, epoch: &str) -> Result<(), CommitError> {
        if !token(epoch) {
            return Err(before("invalid transition epoch"));
        }
        // Every attempt is deterministically bound to the actual durable owner
        // journal epoch. A settled before-rename attempt retains its archive;
        // retry chooses a fresh unused attempt, rather than overwriting evidence.
        for attempt in 0..1024 {
            let nonce = transition_nonce(epoch, attempt);
            let path = self
                .lock
                .parent_path
                .join(".manifest-transactions")
                .join(&nonce);
            match self.lock.access.metadata(&path) {
                Ok(_) => continue,
                Err(error) if error.kind() == std::io::ErrorKind::NotFound => {
                    return commit_with_lock_using(
                        &self.lock.access,
                        &self.snapshot,
                        false,
                        None,
                        Some(&self.lock),
                        Some(&nonce),
                    )
                }
                Err(error) => return Err(before(error)),
            }
        }
        Err(before("transition publication attempt limit reached"))
    }
    pub(crate) fn recheck(&self) -> Result<Snapshot<P>, CommitError> {
        self.lock.validate()?;
        require_settled_using(&self.lock.access, &self.lock.parent_path)?;
        let current = load_using(&self.lock.access, &self.lock.parent_path.join("vms.json"))?;
        self.lock.validate()?;
        Ok(current)
    }
}
pub(crate) fn lock_anchored_publication<P: Serialize + DeserializeOwned>(
    library_fd: i32,
) -> Result<AnchoredPublication<P>, CommitError> {
    let io = Access::anchored(library_fd).map_err(before)?;
    let parent = io.library_path();
    let lock = CommitLock::acquire(&io, &parent)?;
    require_settled_using(&io, &parent)?;
    let snapshot = load_using(&io, &parent.join("vms.json"))?;
    lock.validate()?;
    Ok(AnchoredPublication { lock, snapshot })
}
fn transition_nonce(epoch: &str, attempt: u32) -> String {
    let mut hash = Sha256::new();
    hash.update(b"NewSheep full-state sole CAS v1\0");
    hash.update(epoch.as_bytes());
    hash.update(attempt.to_le_bytes());
    format!("{:x}", hash.finalize())[..32].to_owned()
}
// Inspection only: no settlement and no storage authority. Dedicated recovery
// validates its exact durable journal and complete old/target inputs separately.
pub(crate) fn inspect_anchored<P: Serialize + DeserializeOwned>(
    library_fd: i32,
) -> Result<Snapshot<P>, CommitError> {
    let io = Access::anchored(library_fd).map_err(before)?;
    let parent = io.library_path();
    let lock = CommitLock::acquire(&io, &parent)?;
    let snapshot = load_using(&io, &parent.join("vms.json"))?;
    lock.validate()?;
    Ok(snapshot)
}
pub(crate) fn settle_transition_anchored(
    library_fd: i32,
    epoch: &str,
) -> Result<bool, CommitError> {
    if !token(epoch) {
        return Err(before("invalid transition epoch"));
    }
    let io = Access::anchored(library_fd).map_err(before)?;
    let parent = io.library_path();
    let Some(bytes) = read_bytes_using(&io, &parent.join(PENDING_NAME))? else {
        return Ok(false);
    };
    let plan: PublicationPlan = serde_json::from_slice(&bytes).map_err(before)?;
    if serde_json::to_vec(&plan).map_err(before)? != bytes
        || !(0..1024).any(|attempt| transition_nonce(epoch, attempt) == plan.nonce)
    {
        return Err(conflict("pending sole CAS belongs to another transaction"));
    }
    settle_using(&io, &parent.join("vms.json"), &plan.nonce)?;
    Ok(true)
}
pub(crate) fn load_anchored<P: Serialize + DeserializeOwned>(
    library_fd: i32,
) -> Result<Snapshot<P>, CommitError> {
    Ok(lock_anchored_publication(library_fd)?.snapshot)
}
pub(crate) fn read_regular(path: &Path) -> Result<Option<Vec<u8>>, CommitError> {
    read_regular_using(&Access::default(), path)
}
pub(crate) fn write_new_synced(path: &Path, bytes: &[u8]) -> Result<(), CommitError> {
    write_new_synced_using(&Access::default(), path, bytes)
}
pub(crate) fn sync_dir(path: &Path) -> Result<(), CommitError> {
    sync_dir_using(&Access::default(), path)
}
pub(crate) fn with_commit_lock<T>(
    parent: &Path,
    operation: impl FnOnce() -> Result<T, CommitError>,
) -> Result<T, CommitError> {
    with_commit_lock_using(&Access::default(), parent, operation)
}
pub fn require_settled(parent: &Path) -> Result<(), CommitError> {
    require_settled_using(&Access::default(), parent)
}
pub(crate) fn settle(path: &Path, nonce: &str) -> Result<(), CommitError> {
    settle_using(&Access::default(), path, nonce)
}
pub(crate) fn commit<P: Serialize + DeserializeOwned>(
    snapshot: &Snapshot<P>,
    force_format_migration: bool,
    fault: Option<&dyn Fn(CommitStage) -> std::io::Result<()>>,
) -> Result<(), CommitError> {
    commit_using(&snapshot.access, snapshot, force_format_migration, fault)
}
pub(crate) fn settle_anchored(library_fd: i32, nonce: &str) -> Result<(), CommitError> {
    let io = Access::anchored(library_fd).map_err(before)?;
    settle_using(&io, &io.library_path().join("vms.json"), nonce)
}
#[cfg(any(test, feature = "test-support"))]
fn read_raw(path: &Path) -> Result<Raw, CommitError> {
    read_raw_using(&Access::default(), path)
}

// Deliberately pausing before exec retains every inherited OFD, including
// unrelated parallel tests' correctly close-only creation/storage leases. Start
// these controls after a fresh exec so only their own descriptors are present.
// This isolates the test; it does not serialize CI or change production leases.
#[cfg(any(test, feature = "test-support"))]
pub fn test_run_isolated_fork_control(test: &str) {
    let run = random_token().unwrap();
    let output = std::process::Command::new(std::env::current_exe().unwrap())
        .args([
            "--exact",
            test,
            "--ignored",
            "--nocapture",
            "--test-threads=1",
        ])
        .env("NS_LIBRARY_FORK_CONTROL_RUN", &run)
        .output()
        .unwrap();
    let expected = format!("LIBRARY-FORK-CONTROL-DONE:{run}");
    assert!(
        output.status.success()
            && String::from_utf8_lossy(&output.stdout)
                .lines()
                .any(|line| line == expected),
        "isolated fork control {test} did not complete: status={} stdout={} stderr={}",
        output.status,
        String::from_utf8_lossy(&output.stdout),
        String::from_utf8_lossy(&output.stderr)
    );
    print!("{}", String::from_utf8_lossy(&output.stdout));
}
#[cfg(any(test, feature = "test-support"))]
pub fn test_fork_control_complete() {
    let run = std::env::var("NS_LIBRARY_FORK_CONTROL_RUN")
        .expect("fork control must run through its actual self-exec wrapper");
    println!("\nLIBRARY-FORK-CONTROL-DONE:{run}");
}

// The child is paused before exec, while CLOEXEC descriptors still exist in
// its fork copy. Only async-signal-safe read/write run in that child. This
// controls the real kernel lifetime window rather than depending on test load.
#[cfg(any(test, feature = "test-support"))]
pub(crate) struct TestPausedForkChild {
    channel: std::os::unix::net::UnixStream,
    worker: Option<std::thread::JoinHandle<std::io::Result<std::process::ExitStatus>>>,
}
#[cfg(any(test, feature = "test-support"))]
impl TestPausedForkChild {
    pub(crate) fn finish(mut self) {
        self.channel.write_all(b"release").unwrap();
        let status = self.worker.take().unwrap().join().unwrap().unwrap();
        assert!(
            status.success(),
            "controlled child did not complete after release"
        );
    }
}
#[cfg(any(test, feature = "test-support"))]
impl Drop for TestPausedForkChild {
    fn drop(&mut self) {
        let _ = self.channel.write_all(b"release");
        if let Some(worker) = self.worker.take() {
            let _ = worker.join();
        }
    }
}
#[cfg(any(test, feature = "test-support"))]
pub(crate) fn test_child_paused_after_fork(parent: &Path) -> TestPausedForkChild {
    let owner = CommitLock::acquire(&Access::default(), parent).unwrap();
    assert!(
        matches!(CommitLock::acquire(&Access::default(),parent),Err(CommitError::Conflict(ref e)) if e=="library commit owner is busy")
    );
    let flags = unsafe { libc::fcntl(owner.file.as_raw_fd(), libc::F_GETFD) };
    assert_ne!(
        flags & libc::FD_CLOEXEC,
        0,
        "ordinary library lock must be close-on-exec"
    );
    let paused = test_pause_fork_child();
    assert!(
        matches!(CommitLock::acquire(&Access::default(),parent),Err(CommitError::Conflict(ref e)) if e=="library commit owner is busy")
    );
    drop(owner);
    paused
}
#[cfg(any(test, feature = "test-support"))]
pub(crate) fn test_pause_fork_child() -> TestPausedForkChild {
    use std::os::unix::process::CommandExt;
    let (channel, child) = std::os::unix::net::UnixStream::pair().unwrap();
    channel
        .set_read_timeout(Some(std::time::Duration::from_secs(10)))
        .unwrap();
    let mut paused = TestPausedForkChild {
        channel,
        worker: None,
    };
    let worker = std::thread::spawn(move || {
        let raw = child.as_raw_fd();
        let mut command = std::process::Command::new(std::env::current_exe().unwrap());
        command.args(["--exact", "manifest_store::tests::child_process"]);
        unsafe {
            command.pre_exec(move || {
                let byte = [1u8];
                if libc::write(raw, byte.as_ptr().cast(), 1) != 1 {
                    return Err(std::io::Error::last_os_error());
                }
                let mut release = [0u8];
                loop {
                    let n = libc::read(raw, release.as_mut_ptr().cast(), 1);
                    if n == 1 {
                        return Ok(());
                    }
                    if n < 0 && std::io::Error::last_os_error().raw_os_error() == Some(libc::EINTR)
                    {
                        continue;
                    }
                    return Err(std::io::Error::from_raw_os_error(libc::EIO));
                }
            });
        }
        let mut process = command.spawn()?;
        drop(child);
        process.wait()
    });
    paused.worker = Some(worker);
    let mut ready = [0u8];
    paused.channel.read_exact(&mut ready).unwrap();
    paused
}
#[cfg(test)]
mod tests {
    use super::*;
    use std::process::Command;
    #[derive(Clone, Debug, Serialize, Deserialize)]
    struct Profile {
        id: String,
        name: String,
        disk: String,
    }
    struct Temp(PathBuf);
    impl Temp {
        fn new() -> Self {
            let p =
                std::env::temp_dir().join(format!("ns-library-cas-{}", random_token().unwrap()));
            fs::create_dir(&p).unwrap();
            Self(p)
        }
        fn path(&self) -> PathBuf {
            self.0.join("vms.json")
        }
        fn legacy(&self) {
            fs::write(self.path(),br#"[{"id":"a","name":"Original","disk":"old.dsk","future":{"zero":0,"opaque":[255,0,17]}}]"#).unwrap();
        }
        fn initialized(&self) {
            self.legacy();
            let s = load::<Profile>(&self.path()).unwrap();
            commit(&s, true, None).unwrap();
        }
    }
    impl Drop for Temp {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.0);
        }
    }
    #[test]
    fn reads_never_write_and_migration_retains_exact_original() {
        let t = Temp::new();
        let absent = load::<Profile>(&t.path()).unwrap();
        assert!(absent.is_empty());
        assert_eq!(fs::read_dir(&t.0).unwrap().count(), 0);
        t.legacy();
        let original = fs::read(t.path()).unwrap();
        let s = load::<Profile>(&t.path()).unwrap();
        assert_eq!(s[0].name, "Original");
        assert_eq!(fs::read(t.path()).unwrap(), original);
        assert_eq!(fs::read_dir(&t.0).unwrap().count(), 1);
        commit(&s, true, None).unwrap();
        let preserved =
            t.0.join(".manifest-originals")
                .join(format!("{}.json", digest(&original)));
        assert_eq!(fs::read(preserved).unwrap(), original);
        let bytes = fs::read(t.path()).unwrap();
        let outer: Value = serde_json::from_slice(&bytes).unwrap();
        assert_eq!(outer["schema"], 2);
        assert!(token(outer["revision"].as_str().unwrap()));
        assert_eq!(outer["profiles"][0]["future"]["zero"], 0);
        // The actual older app CLI is separately exercised against this shape;
        // this is the former Vec decoder's strict top-level refusal as well.
        assert!(serde_json::from_slice::<Vec<Profile>>(&bytes).is_err());
        assert_eq!(fs::read(t.path()).unwrap(), bytes);
    }
    #[test]
    fn explicit_raw_intent_distinguishes_absence_null_and_preserves_disjoint_edits() {
        let t = Temp::new();
        t.initialized();
        let mut first = load::<Profile>(&t.path()).unwrap();
        first
            .set_raw_field("a", "optional", Some(Value::Null))
            .unwrap();
        commit(&first, false, None).unwrap();
        let mut remove = load::<Profile>(&t.path()).unwrap();
        remove.set_raw_field("a", "optional", None).unwrap();
        let mut rename = load::<Profile>(&t.path()).unwrap();
        rename[0].name = "Concurrent name".into();
        commit(&rename, false, None).unwrap();
        commit(&remove, false, None).unwrap();
        let actual = load::<Profile>(&t.path()).unwrap();
        assert!(actual.raw_record("a").unwrap().get("optional").is_none());
        assert_eq!(actual[0].name, "Concurrent name");
        assert_eq!(actual.raw_record("a").unwrap()["future"]["zero"], 0);
        let mut stale = load::<Profile>(&t.path()).unwrap();
        stale
            .set_raw_field("a", "optional", Some(Value::Null))
            .unwrap();
        let mut other = load::<Profile>(&t.path()).unwrap();
        other
            .set_raw_field("a", "optional", Some(Value::String("new value".into())))
            .unwrap();
        commit(&other, false, None).unwrap();
        assert!(commit(&stale, false, None).is_err());
        assert_eq!(
            load::<Profile>(&t.path()).unwrap().raw_record("a").unwrap()["optional"],
            "new value"
        );
    }
    #[test]
    fn anchored_publication_ends_ownership_while_unrelated_child_is_before_exec() {
        test_run_isolated_fork_control(
            "manifest_store::tests::anchored_publication_fork_control_child",
        );
    }
    #[test]
    #[ignore = "actual isolated fork control, invoked by its owning test"]
    fn anchored_publication_fork_control_child() {
        let t = Temp::new();
        t.initialized();
        let anchor = File::open(&t.0).unwrap();
        let mut held = lock_anchored_publication::<Profile>(anchor.as_raw_fd()).unwrap();
        assert_ne!(
            unsafe { libc::fcntl(held.lock.file.as_raw_fd(), libc::F_GETFD) } & libc::FD_CLOEXEC,
            0
        );
        let paused = test_pause_fork_child();
        assert!(
            matches!(lock_anchored_publication::<Profile>(anchor.as_raw_fd()),Err(CommitError::Conflict(ref e)) if e=="library commit owner is busy")
        );
        held.snapshot_mut()[0].name = "Actual anchored parent".into();
        held.commit().unwrap();
        drop(held);
        let result = (|| -> Result<(), CommitError> {
            let mut next = lock_anchored_publication::<Profile>(anchor.as_raw_fd())?;
            assert_eq!(next.snapshot()[0].name, "Actual anchored parent");
            next.snapshot_mut()[0].disk = "after-completed-owner.dsk".into();
            next.commit()
        })();
        paused.finish();
        result.unwrap();
        let actual = load_anchored::<Profile>(anchor.as_raw_fd()).unwrap();
        assert_eq!(actual[0].name, "Actual anchored parent");
        assert_eq!(actual[0].disk, "after-completed-owner.dsk");
        test_fork_control_complete();
    }
    #[test]
    fn held_anchored_guard_uses_the_sole_cas_without_reacquiring_its_lock() {
        use std::os::fd::AsRawFd;
        let t = Temp::new();
        t.initialized();
        let anchor = File::open(&t.0).unwrap();
        let mut guard = lock_anchored_publication::<Profile>(anchor.as_raw_fd()).unwrap();
        guard.snapshot_mut()[0].disk = "restored.dsk".into();
        guard
            .snapshot_mut()
            .set_raw_field("a", "optional", Some(Value::Null))
            .unwrap();
        guard.commit().unwrap();
        let current = guard.recheck().unwrap();
        assert_eq!(current[0].disk, "restored.dsk");
        assert_eq!(
            current.raw_record("a").unwrap().get("optional"),
            Some(&Value::Null)
        );
        assert_eq!(current.raw_record("a").unwrap()["future"]["zero"], 0);
    }
    #[test]
    fn anchored_delta_and_settlement_never_reopen_replaced_library_path() {
        use std::os::fd::AsRawFd;
        let t = Temp::new();
        t.initialized();
        let selected = t.0.join("selected");
        fs::create_dir(&selected).unwrap();
        fs::copy(t.path(), selected.join("vms.json")).unwrap();
        let anchor = File::open(&selected).unwrap();
        let mut snapshot = load_anchored::<Profile>(anchor.as_raw_fd()).unwrap();
        snapshot[0].disk = "anchored.dsk".into();
        let moved = t.0.join("moved");
        fs::rename(&selected, &moved).unwrap();
        fs::create_dir(&selected).unwrap();
        fs::write(
            selected.join("vms.json"),
            b"replacement must not be read or written",
        )
        .unwrap();
        let mut disjoint = load::<Profile>(&moved.join("vms.json")).unwrap();
        disjoint[0].name = "Concurrent name".into();
        commit(&disjoint, false, None).unwrap();
        commit(&snapshot, false, None).unwrap();
        let actual = read_raw(&moved.join("vms.json")).unwrap();
        assert_eq!(actual.records["a"]["name"], "Concurrent name");
        assert_eq!(actual.records["a"]["disk"], "anchored.dsk");
        assert_eq!(
            actual.records["a"]["future"]["opaque"],
            serde_json::json!([255, 0, 17])
        );
        let mut uncertain = load_anchored::<Profile>(anchor.as_raw_fd()).unwrap();
        uncertain[0].disk = "visible.dsk".into();
        assert!(matches!(
            commit(
                &uncertain,
                false,
                Some(&|stage| if matches!(stage, CommitStage::DirectorySync) {
                    Err(std::io::Error::other("visible cut"))
                } else {
                    Ok(())
                })
            ),
            Err(CommitError::VisibleIndeterminate(_))
        ));
        let marker: Value =
            serde_json::from_slice(&fs::read(moved.join(PENDING_NAME)).unwrap()).unwrap();
        settle_anchored(anchor.as_raw_fd(), marker["nonce"].as_str().unwrap()).unwrap();
        assert!(!moved.join(PENDING_NAME).exists());
        assert_eq!(
            load::<Profile>(&moved.join("vms.json")).unwrap()[0].disk,
            "visible.dsk"
        );
        assert_eq!(
            fs::read(selected.join("vms.json")).unwrap(),
            b"replacement must not be read or written"
        );
        assert_eq!(fs::read_dir(&selected).unwrap().count(), 1);
    }

    #[test]
    fn disjoint_fields_and_unknowns_survive_but_same_field_conflicts() {
        let t = Temp::new();
        t.initialized();
        let mut a = load::<Profile>(&t.path()).unwrap();
        let mut b = load::<Profile>(&t.path()).unwrap();
        a[0].name = "Renamed".into();
        b[0].disk = "new.dsk".into();
        commit(&a, false, None).unwrap();
        commit(&b, false, None).unwrap();
        let raw = read_raw(&t.path()).unwrap();
        assert_eq!(raw.records["a"]["name"], "Renamed");
        assert_eq!(raw.records["a"]["disk"], "new.dsk");
        assert_eq!(
            raw.records["a"]["future"]["opaque"],
            serde_json::json!([255, 0, 17])
        );
        let mut x = load::<Profile>(&t.path()).unwrap();
        let mut y = load::<Profile>(&t.path()).unwrap();
        x[0].name = "one".into();
        y[0].name = "two".into();
        commit(&x, false, None).unwrap();
        let bytes = fs::read(t.path()).unwrap();
        assert!(matches!(
            commit(&y, false, None),
            Err(CommitError::Conflict(_))
        ));
        assert_eq!(fs::read(t.path()).unwrap(), bytes);
    }
    #[test]
    fn delete_recreate_and_concurrent_delete_conflict() {
        let t = Temp::new();
        t.initialized();
        let mut stale = load::<Profile>(&t.path()).unwrap();
        stale[0].disk = "stale.dsk".into();
        let mut remove = load::<Profile>(&t.path()).unwrap();
        remove.clear();
        commit(&remove, false, None).unwrap();
        let mut recreated = load::<Profile>(&t.path()).unwrap();
        recreated.push(Profile {
            id: "a".into(),
            name: "Original".into(),
            disk: "old.dsk".into(),
        });
        commit(&recreated, false, None).unwrap();
        assert!(matches!(
            commit(&stale, false, None),
            Err(CommitError::Conflict(_))
        ));
        let mut delete = load::<Profile>(&t.path()).unwrap();
        let mut rename = load::<Profile>(&t.path()).unwrap();
        delete.clear();
        rename[0].name = "keep renamed".into();
        commit(&rename, false, None).unwrap();
        assert!(matches!(
            commit(&delete, false, None),
            Err(CommitError::Conflict(_))
        ));
    }
    #[test]
    fn corrupt_unknown_symlink_and_hardlink_refuse_without_replacement() {
        use std::os::unix::fs::symlink;
        let t = Temp::new();
        fs::write(t.path(), b"corrupt").unwrap();
        assert!(load::<Profile>(&t.path()).is_err());
        assert_eq!(fs::read(t.path()).unwrap(), b"corrupt");
        fs::write(t.path(),br#"{"schema":99,"revision":"00000000000000000000000000000000","profiles":[],"incarnations":{}}"#).unwrap();
        assert!(load::<Profile>(&t.path()).is_err());
        fs::remove_file(t.path()).unwrap();
        fs::write(t.0.join("victim"), b"untouched").unwrap();
        symlink("victim", t.path()).unwrap();
        assert!(load::<Profile>(&t.path()).is_err());
        fs::remove_file(t.path()).unwrap();
        fs::hard_link(t.0.join("victim"), t.path()).unwrap();
        assert!(load::<Profile>(&t.path()).is_err());
        assert_eq!(fs::read(t.0.join("victim")).unwrap(), b"untouched");
    }
    #[test]
    fn publication_failures_distinguish_visible_state_and_keep_original() {
        for cut in [
            CommitStage::BeforeRename,
            CommitStage::AfterRename,
            CommitStage::DirectorySync,
        ] {
            let t = Temp::new();
            t.initialized();
            let old = fs::read(t.path()).unwrap();
            let mut s = load::<Profile>(&t.path()).unwrap();
            s[0].disk = "new.dsk".into();
            let fault = |stage: CommitStage| {
                if std::mem::discriminant(&stage) == std::mem::discriminant(&cut) {
                    Err(std::io::Error::other("injected sync/publication failure"))
                } else {
                    Ok(())
                }
            };
            let e = commit(&s, false, Some(&fault)).unwrap_err();
            let visible = !matches!(cut, CommitStage::BeforeRename);
            assert_eq!(e.is_visible(), visible);
            let current = load::<Profile>(&t.path()).unwrap();
            assert_eq!(current[0].disk, if visible { "new.dsk" } else { "old.dsk" });
            assert_eq!(
                fs::read(
                    t.0.join(".manifest-originals")
                        .join(format!("{}.json", digest(&old)))
                )
                .unwrap(),
                old
            );
        }
    }

    #[derive(Serialize, Deserialize)]
    struct Defaults {
        id: String,
        name: String,
        disk: String,
        #[serde(default)]
        optional: Option<String>,
    }
    #[test]
    fn raw_missing_null_default_and_duplicate_ids_are_distinct() {
        for originally_null in [false, true] {
            let t = Temp::new();
            t.legacy();
            if originally_null {
                let mut raw: Value = serde_json::from_slice(&fs::read(t.path()).unwrap()).unwrap();
                raw[0]["optional"] = Value::Null;
                fs::write(t.path(), serde_json::to_vec(&raw).unwrap()).unwrap();
            }
            let initial = load::<Defaults>(&t.path()).unwrap();
            commit(&initial, true, None).unwrap();
            let raw = read_raw(&t.path()).unwrap();
            assert_eq!(
                raw.records["a"].get("optional"),
                if originally_null {
                    Some(&Value::Null)
                } else {
                    None
                }
            );
            let mut stale = load::<Defaults>(&t.path()).unwrap();
            stale[0].optional = Some("chosen".into());
            let mut other = load::<Value>(&t.path()).unwrap();
            if originally_null {
                other[0].as_object_mut().unwrap().remove("optional");
            } else {
                other[0]["optional"] = Value::Null;
            }
            commit(&other, false, None).unwrap();
            let before = fs::read(t.path()).unwrap();
            assert!(matches!(
                commit(&stale, false, None),
                Err(CommitError::Conflict(_))
            ));
            assert_eq!(fs::read(t.path()).unwrap(), before);
        }
        let t = Temp::new();
        fs::write(
            t.path(),
            br#"[{"id":"a","name":"one","disk":"x"},{"id":"a","name":"two","disk":"y"}]"#,
        )
        .unwrap();
        assert!(load::<Profile>(&t.path()).is_err());
        t.legacy();
        let mut desired = load::<Profile>(&t.path()).unwrap();
        desired.push(Profile {
            id: "a".into(),
            name: "duplicate".into(),
            disk: "z".into(),
        });
        let bytes = fs::read(t.path()).unwrap();
        assert!(commit(&desired, false, None).is_err());
        assert_eq!(fs::read(t.path()).unwrap(), bytes);
    }
    #[test]
    fn explicit_settlement_and_partial_marker_refusal() {
        for stage in [CommitStage::BeforeRename, CommitStage::DirectorySync] {
            let t = Temp::new();
            t.initialized();
            let mut s = load::<Profile>(&t.path()).unwrap();
            s[0].disk = "new.dsk".into();
            let callback = |cut: CommitStage| {
                if std::mem::discriminant(&stage) == std::mem::discriminant(&cut) {
                    Err(std::io::Error::other("cut"))
                } else {
                    Ok(())
                }
            };
            assert!(commit(&s, false, Some(&callback)).is_err());
            assert!(require_settled(&t.0).is_err());
            let marker = fs::read(t.0.join(PENDING_NAME)).unwrap();
            let plan: PublicationPlan = serde_json::from_slice(&marker).unwrap();
            settle(&t.path(), &plan.nonce).unwrap();
            require_settled(&t.0).unwrap();
            settle(&t.path(), &plan.nonce).unwrap();
            let current = load::<Profile>(&t.path()).unwrap();
            assert_eq!(
                current[0].disk,
                if matches!(stage, CommitStage::BeforeRename) {
                    "old.dsk"
                } else {
                    "new.dsk"
                }
            );
        }
        let t = Temp::new();
        t.initialized();
        fs::write(t.0.join(PENDING_NAME), b"partial").unwrap();
        let mut s = load::<Profile>(&t.path()).unwrap();
        s[0].name = "refuse".into();
        assert!(commit(&s, false, None).is_err());
        assert_eq!(fs::read(t.0.join(PENDING_NAME)).unwrap(), b"partial");
    }
    #[test]
    fn publication_rechecks_temp_and_selected_bytes_and_archive_inventory() {
        for after in [false, true] {
            for replace in [false, true] {
                let t = Temp::new();
                t.initialized();
                let old = fs::read(t.path()).unwrap();
                let mut s = load::<Profile>(&t.path()).unwrap();
                s[0].disk = "requested.dsk".into();
                let callback = |stage| {
                    if (after && matches!(stage, CommitStage::AfterRename))
                        || (!after && matches!(stage, CommitStage::BeforeRename))
                    {
                        let target = if after {
                            t.path()
                        } else {
                            fs::read_dir(&t.0)
                                .unwrap()
                                .map(|e| e.unwrap().path())
                                .find(|p| {
                                    p.file_name()
                                        .unwrap()
                                        .to_string_lossy()
                                        .starts_with(".vms.json.tmp-")
                                })
                                .unwrap()
                        };
                        if replace {
                            fs::remove_file(&target).unwrap();
                        }
                        fs::write(
                            target,
                            br#"[{"id":"a","name":"Substituted","disk":"foreign.dsk"}]"#,
                        )
                        .unwrap();
                    }
                    Ok(())
                };
                let error = commit(&s, false, Some(&callback)).unwrap_err();
                assert_eq!(error.is_visible(), after);
                if !after {
                    assert_eq!(fs::read(t.path()).unwrap(), old);
                }
                assert!(require_settled(&t.0).is_err());
                let marker = fs::read(t.0.join(PENDING_NAME)).unwrap();
                let plan: PublicationPlan = serde_json::from_slice(&marker).unwrap();
                if after {
                    let inventory = file_inventory(&t.0);
                    assert!(settle(&t.path(), &plan.nonce).is_err());
                    assert_eq!(file_inventory(&t.0), inventory);
                } else {
                    settle(&t.path(), &plan.nonce).unwrap();
                }
            }
        }
        let t = Temp::new();
        t.initialized();
        let mut s = load::<Profile>(&t.path()).unwrap();
        s[0].disk = "new.dsk".into();
        let callback = |stage| {
            if matches!(stage, CommitStage::AfterRename) {
                let plan: PublicationPlan =
                    serde_json::from_slice(&fs::read(t.0.join(PENDING_NAME)).unwrap()).unwrap();
                fs::write(
                    t.0.join(".manifest-transactions")
                        .join(plan.nonce)
                        .join("unrecognized"),
                    b"preserve",
                )
                .unwrap();
            }
            Ok(())
        };
        assert!(commit(&s, false, Some(&callback)).unwrap_err().is_visible());
        let marker = fs::read(t.0.join(PENDING_NAME)).unwrap();
        let plan: PublicationPlan = serde_json::from_slice(&marker).unwrap();
        let inventory = file_inventory(&t.0);
        assert!(settle(&t.path(), &plan.nonce).is_err());
        assert_eq!(file_inventory(&t.0), inventory);
    }
    fn file_inventory(root: &Path) -> BTreeMap<PathBuf, Vec<u8>> {
        fn walk(root: &Path, dir: &Path, out: &mut BTreeMap<PathBuf, Vec<u8>>) {
            for e in fs::read_dir(dir).unwrap() {
                let e = e.unwrap();
                if e.file_type().unwrap().is_dir() {
                    walk(root, &e.path(), out);
                } else {
                    out.insert(
                        e.path().strip_prefix(root).unwrap().into(),
                        fs::read(e.path()).unwrap(),
                    );
                }
            }
        }
        let mut files = BTreeMap::new();
        walk(root, root, &mut files);
        files
    }
    #[test]
    fn publication_effect_error_and_process_crash_matrix() {
        let t = Temp::new();
        t.legacy();
        let mut s = load::<Profile>(&t.path()).unwrap();
        s[0].disk = "matrix-new.dsk".into();
        EFFECT_FAULT.with(|f| *f.borrow_mut() = Some(EffectFault::default()));
        commit(&s, true, None).unwrap();
        let trace = EFFECT_FAULT.with(|f| f.borrow_mut().take().unwrap().trace);
        assert!(trace.len() > 60);
        assert!(trace.iter().any(|s| s.starts_with("unlink_done:")));
        let mut resumed = 0;
        for crash in [false, true] {
            for (index, stage) in trace.iter().enumerate() {
                let t = Temp::new();
                t.legacy();
                let status = Command::new(std::env::current_exe().unwrap())
                    .args([
                        "--ignored",
                        "--exact",
                        "manifest_store::tests::effect_cut_child",
                    ])
                    .env("NS_MANIFEST_TEST_ROOT", &t.0)
                    .env("NS_MANIFEST_EFFECT_INDEX", index.to_string())
                    .env("NS_MANIFEST_EFFECT_CRASH", if crash { "1" } else { "0" })
                    .output()
                    .unwrap();
                assert_eq!(
                    status.status.code(),
                    Some(if crash { 97 } else { 0 }),
                    "cut {index} {stage}: {}",
                    String::from_utf8_lossy(&status.stdout)
                );
                let check = Command::new(std::env::current_exe().unwrap())
                    .args([
                        "--ignored",
                        "--exact",
                        "manifest_store::tests::effect_recovery_child",
                    ])
                    .env("NS_MANIFEST_TEST_ROOT", &t.0)
                    .output()
                    .unwrap();
                assert!(
                    check.status.success(),
                    "recovery {index} {stage}: {} {}",
                    String::from_utf8_lossy(&check.stdout),
                    String::from_utf8_lossy(&check.stderr)
                );
                if t.0.join("resumed").exists() {
                    resumed += 1;
                }
            }
        }
        println!("MANIFEST-CRASH-MATRIX: {} indexed effect boundaries, {} error/actual-process-crash cases, {resumed} settled, {} unsupported preserved", trace.len(), trace.len()*2, trace.len()*2-resumed);
    }
    #[test]
    #[ignore = "isolated actual manifest filesystem error/crash child"]
    fn effect_cut_child() {
        let root = PathBuf::from(std::env::var_os("NS_MANIFEST_TEST_ROOT").unwrap());
        let path = root.join("vms.json");
        let original = fs::read(&path).unwrap();
        let mut s = load::<Profile>(&path).unwrap();
        s[0].disk = "matrix-new.dsk".into();
        EFFECT_FAULT.with(|f| {
            *f.borrow_mut() = Some(EffectFault {
                target: Some(
                    std::env::var("NS_MANIFEST_EFFECT_INDEX")
                        .unwrap()
                        .parse()
                        .unwrap(),
                ),
                crash: std::env::var("NS_MANIFEST_EFFECT_CRASH").unwrap() == "1",
                ..Default::default()
            })
        });
        let result = commit(&s, true, None).unwrap_err();
        assert!(EFFECT_FAULT.with(|f| f.borrow_mut().take().unwrap().hit));
        let visible = fs::read(&path).unwrap() != original;
        assert_eq!(result.is_visible(), visible);
    }
    #[test]
    #[ignore = "fresh process exact settlement or byte-preserving refusal"]
    fn effect_recovery_child() {
        let root = PathBuf::from(std::env::var_os("NS_MANIFEST_TEST_ROOT").unwrap());
        let path = root.join("vms.json");
        let s = load::<Profile>(&path).unwrap();
        assert!(s[0].disk == "old.dsk" || s[0].disk == "matrix-new.dsk");
        let original = br#"[{"id":"a","name":"Original","disk":"old.dsk","future":{"zero":0,"opaque":[255,0,17]}}]"#;
        if s[0].disk == "matrix-new.dsk" {
            assert_eq!(
                fs::read(
                    root.join(".manifest-originals")
                        .join(format!("{}.json", digest(original)))
                )
                .unwrap(),
                original
            );
        } else {
            assert_eq!(fs::read(&path).unwrap(), original);
        }
        let mut did_settle = false;
        if let Ok(entries) = fs::read_dir(root.join(".manifest-transactions")) {
            for entry in entries {
                let entry = entry.unwrap();
                let nonce = entry.file_name();
                let before = file_inventory(&root);
                match settle(&path, nonce.to_str().unwrap()) {
                    Ok(()) => {
                        did_settle = true;
                        settle(&path, nonce.to_str().unwrap()).unwrap();
                        require_settled(&root).unwrap();
                    }
                    Err(_) => assert_eq!(
                        file_inventory(&root),
                        before,
                        "unsupported settlement changed evidence"
                    ),
                }
            }
        }
        assert_eq!(fs::read(&path).unwrap(), s.original_bytes().unwrap());
        if did_settle {
            fs::write(root.join("resumed"), b"settled").unwrap();
        }
        // A remaining partial/complete barrier must still exclude every writer.
        if fs::symlink_metadata(root.join(PENDING_NAME)).is_ok() {
            assert!(require_settled(&root).is_err());
            assert!(commit(&s, true, None).is_err());
        }
    }
    #[test]
    fn child_process() {
        let Ok(root) = std::env::var("NS_MANIFEST_TEST_ROOT") else {
            return;
        };
        let mode = std::env::var("NS_MANIFEST_TEST_MODE").unwrap();
        let path = Path::new(&root).join("vms.json");
        let mut s = load::<Profile>(&path).unwrap();
        if mode == "crash" {
            s[0].disk = "crash-new.dsk".into();
            let f = |stage| {
                if matches!(stage, CommitStage::AfterRename) {
                    unsafe { libc::_exit(97) }
                }
                Ok(())
            };
            commit(&s, false, Some(&f)).unwrap();
            panic!("crash seam not reached");
        }
        if mode == "name" {
            s[0].name = "process rename".into();
        } else {
            s[0].disk = "process disk".into();
        }
        fs::write(Path::new(&root).join(format!("ready-{mode}")), b"ready").unwrap();
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(15);
        while !Path::new(&root).join("go").exists() {
            assert!(std::time::Instant::now() < deadline);
            std::thread::sleep(std::time::Duration::from_millis(5));
        }
        loop {
            match commit(&s, false, None) {
                Ok(()) => break,
                Err(CommitError::Conflict(e)) if e == "library commit owner is busy" => {
                    assert!(std::time::Instant::now() < deadline);
                    std::thread::sleep(std::time::Duration::from_millis(5));
                }
                Err(e) => panic!("unexpected child commit: {e}"),
            }
        }
    }
    fn child(root: &Path, mode: &str) -> std::process::Child {
        Command::new(std::env::current_exe().unwrap())
            .args([
                "--exact",
                "manifest_store::tests::child_process",
                "--nocapture",
            ])
            .env("NS_MANIFEST_TEST_ROOT", root)
            .env("NS_MANIFEST_TEST_MODE", mode)
            .spawn()
            .unwrap()
    }
    #[test]
    fn library_validate_requires_actual_owned_creator_before_file_authority() {
        for anchored in [false, true] {
            let t = Temp::new();
            t.initialized();
            let anchor = File::open(&t.0).unwrap();
            let io = if anchored {
                Access::anchored(anchor.as_raw_fd()).unwrap()
            } else {
                Access::default()
            };
            let parent = if anchored {
                io.library_path()
            } else {
                t.0.clone()
            };
            let mut owner = CommitLock::acquire(&io, &parent).unwrap();
            let actual = owner.creator_pid;
            // Private corruption control only: no caller/API can assert a creator.
            // Calling actual validate catches a missing fence even when the shared
            // pure preflight itself correctly rejects the fork case.
            owner.creator_pid = if actual == 1 { 2 } else { 1 };
            assert!(!owner.owned_by_current_process());
            assert!(
                matches!(owner.validate(),Err(CommitError::Conflict(ref e)) if e=="library commit owner is not active in this process")
            );
            owner.creator_pid = actual;
            owner.owned = false;
            assert!(
                matches!(owner.validate(),Err(CommitError::Conflict(ref e)) if e=="library commit owner is not active in this process")
            );
            owner.owned = true;
            assert!(owner.validate().is_ok());
            assert!(
                matches!(CommitLock::acquire(&io,&parent),Err(CommitError::Conflict(ref e)) if e=="library commit owner is busy")
            );
            drop(owner);
            assert!(CommitLock::acquire(&io, &parent).is_ok());
        }
    }
    #[test]
    fn fork_child_dropping_a_copied_guard_cannot_unlock_live_parent() {
        test_run_isolated_fork_control(
            "manifest_store::tests::copied_guard_drop_fork_control_child",
        );
    }
    #[test]
    #[ignore = "actual isolated fork control, invoked by its owning test"]
    fn copied_guard_drop_fork_control_child() {
        for anchored in [false, true] {
            let t = Temp::new();
            t.initialized();
            let anchor = File::open(&t.0).unwrap();
            let io = if anchored {
                Access::anchored(anchor.as_raw_fd()).unwrap()
            } else {
                Access::default()
            };
            let parent = if anchored {
                io.library_path()
            } else {
                t.0.clone()
            };
            let mut owner = CommitLock::acquire(&io, &parent).unwrap();
            let child = unsafe { libc::fork() };
            assert!(child >= 0);
            if child == 0 {
                // Empty only the child-copy heap paths without deallocating their
                // inherited allocations. The actual guard and File destructors then
                // run using only getpid/flock/close; _exit avoids harness/stdio work.
                // CommitLock owns only these two heap paths, Files and scalar facts.
                unsafe {
                    let child_has_authority = owner.owned_by_current_process();
                    std::ptr::write(&mut owner.path, PathBuf::new());
                    std::ptr::write(&mut owner.parent_path, PathBuf::new());
                    // Only the child copy is forgotten; no inherited Arc allocator runs.
                    std::ptr::write(&mut owner.access, Access::default());
                    std::ptr::drop_in_place(&mut owner);
                    libc::_exit(if child_has_authority { 13 } else { 0 });
                }
            }
            let mut status = 0;
            loop {
                let reaped = unsafe { libc::waitpid(child, &mut status, 0) };
                if reaped == child {
                    break;
                }
                assert!(
                    reaped < 0
                        && std::io::Error::last_os_error().raw_os_error() == Some(libc::EINTR)
                );
            }
            assert_eq!(status, 0, "fork copy passed the actual ownership preflight");
            assert!(
                owner.validate().is_ok(),
                "live creator lost validation authority"
            );
            assert!(
                matches!(CommitLock::acquire(&io,&parent),Err(CommitError::Conflict(ref e)) if e=="library commit owner is busy"),
                "fork child's Drop released its still-live parent owner"
            );
            drop(owner);
            assert!(CommitLock::acquire(&io, &parent).is_ok());
        }
        test_fork_control_complete();
    }
    #[test]
    fn actual_process_disjoint_race_and_abrupt_exit() {
        let t = Temp::new();
        t.initialized();
        let mut a = child(&t.0, "name");
        let mut b = child(&t.0, "disk");
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(15);
        while !t.0.join("ready-name").exists() || !t.0.join("ready-disk").exists() {
            assert!(std::time::Instant::now() < deadline);
            std::thread::sleep(std::time::Duration::from_millis(5));
        }
        fs::write(t.0.join("go"), b"go").unwrap();
        assert!(a.wait().unwrap().success());
        assert!(b.wait().unwrap().success());
        let s = load::<Profile>(&t.path()).unwrap();
        assert_eq!(s[0].name, "process rename");
        assert_eq!(s[0].disk, "process disk");
        let old = fs::read(t.path()).unwrap();
        let mut crash = child(&t.0, "crash");
        assert_eq!(crash.wait().unwrap().code(), Some(97));
        let s = load::<Profile>(&t.path()).unwrap();
        assert_eq!(s[0].disk, "crash-new.dsk");
        assert_eq!(
            fs::read(
                t.0.join(".manifest-originals")
                    .join(format!("{}.json", digest(&old)))
            )
            .unwrap(),
            old
        );
    }
}
