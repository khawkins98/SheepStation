//! Product ownership primitives for native NVRAM. The app creates only the
//! typed creation intent (never Store bytes or guest defaults) and, for a Mac
//! created with the explicit opt-in, selects the engine's typed launch handoff
//! (`admit_launch`). The engine validates its own envelope and Store.
use std::fs::{File, OpenOptions};
use std::io::{self, Read};
use std::os::fd::{AsRawFd, FromRawFd};
use std::os::unix::fs::{MetadataExt, OpenOptionsExt};
use std::os::unix::process::CommandExt;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::Arc;

/// A cleanup witness supplements publication status: failure before publication
/// does not authorize deleting a name that was replaced during the operation.
/// This detects namespace/in-place changes under cooperative bundle custody; it
/// is not protection against a hostile process racing the final unlink itself.
#[derive(PartialEq, Eq)]
struct PreparedFact {
    metadata: (u64, u64, u64, i64, i64, i64, i64, u32),
    link_target: Option<PathBuf>,
}
type PreparedInventory = std::collections::BTreeMap<PathBuf, PreparedFact>;
pub struct PreparedPath {
    held: File,
    path: PathBuf,
    entries: PreparedInventory,
}
impl PreparedPath {
    fn inventory(path: &Path) -> io::Result<PreparedInventory> {
        fn walk(path: &Path, out: &mut PreparedInventory) -> io::Result<()> {
            let m = std::fs::symlink_metadata(path)?;
            // A bundle normally contains log symlinks and may contain a stale
            // socket. Inventory their own names/types; never follow or traverse
            // them. remove_dir_all unlinks those leaves, not their targets.
            let link_target = if m.file_type().is_symlink() {
                Some(std::fs::read_link(path)?)
            } else {
                None
            };
            out.insert(
                path.into(),
                PreparedFact {
                    metadata: (
                        m.dev(),
                        m.ino(),
                        m.len(),
                        m.mtime(),
                        m.mtime_nsec(),
                        m.ctime(),
                        m.ctime_nsec(),
                        m.mode(),
                    ),
                    link_target,
                },
            );
            if m.is_dir() {
                for e in std::fs::read_dir(path)? {
                    walk(&e?.path(), out)?;
                }
            }
            Ok(())
        }
        let mut entries = std::collections::BTreeMap::new();
        walk(path, &mut entries)?;
        Ok(entries)
    }
    pub fn capture(path: &Path) -> Option<Self> {
        let held = OpenOptions::new()
            .read(true)
            .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK)
            .open(path)
            .ok()?;
        let root = held.metadata().ok()?;
        if !root.is_file() && !root.is_dir() {
            return None;
        }
        let entries = Self::inventory(path).ok()?;
        let witness = Self {
            held,
            path: path.into(),
            entries,
        };
        if witness.unchanged() {
            Some(witness)
        } else {
            None
        }
    }
    pub fn unchanged(&self) -> bool {
        let Ok(held) = self.held.metadata() else {
            return false;
        };
        let Some(original) = self.entries.get(&self.path) else {
            return false;
        };
        held.dev() == original.metadata.0
            && held.ino() == original.metadata.1
            && Self::inventory(&self.path).is_ok_and(|actual| actual == self.entries)
    }
}

#[derive(Clone, Debug, PartialEq, Eq, serde::Serialize)]
#[serde(transparent)]
pub struct DeviceId(String);
impl DeviceId {
    pub fn parse(value: &str) -> Result<Self, String> {
        if value.len() != 32
            || !value
                .bytes()
                .all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
        {
            return Err(
                "NVRAM identity must be exactly 32 lowercase hexadecimal ASCII characters".into(),
            );
        }
        Ok(Self(value.into()))
    }
    pub fn as_str(&self) -> &str {
        &self.0
    }
    /// OS randomness is identity material, not a uniqueness reservation or new-
    /// device authorization. Creation must separately reject existing artifacts.
    pub fn random() -> io::Result<Self> {
        let mut bytes = [0u8; 16];
        File::open("/dev/urandom")?.read_exact(&mut bytes)?;
        Ok(Self(bytes.iter().map(|b| format!("{b:02x}")).collect()))
    }
}
impl<'de> serde::Deserialize<'de> for DeviceId {
    fn deserialize<D: serde::Deserializer<'de>>(d: D) -> Result<Self, D::Error> {
        let value = <String as serde::Deserialize>::deserialize(d)?;
        Self::parse(&value).map_err(serde::de::Error::custom)
    }
}

#[derive(Debug)]
struct LeaseFile {
    file: File,
    path: PathBuf,
    dev: u64,
    ino: u64,
}
/// A reservation can outlive a RunningVm entry. Duplicates refer to the SAME
/// open-file description. Never flock(LOCK_UN) on Drop: that would unlock all
/// inherited holders, including a still-live engine after an app crash.
/// Source: Apple's flock(2) NOTES (dup/fork share a lock), and Rust CommandExt
/// pre_exec safety. This is cooperative exclusion, not hostile-file defense.
#[derive(Clone, Debug)]
pub struct TransitionLease(Arc<LeaseFile>);
impl TransitionLease {
    pub fn acquire(vm_dir: &Path) -> io::Result<Self> {
        let path = vm_dir.join(".storage.lock");
        let file = OpenOptions::new()
            .read(true)
            .write(true)
            .create(true)
            .mode(0o600)
            .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC)
            .open(&path)?;
        let meta = file.metadata()?;
        if !meta.is_file() || meta.nlink() != 1 {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                "Storage lease must be a regular, singly linked file",
            ));
        }
        if unsafe { libc::flock(file.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } != 0 {
            return Err(io::Error::last_os_error());
        }
        let lease = Self(Arc::new(LeaseFile {
            file,
            path,
            dev: meta.dev(),
            ino: meta.ino(),
        }));
        lease.validate_path()?;
        Ok(lease)
    }
    pub fn validate_path(&self) -> io::Result<()> {
        let m = std::fs::symlink_metadata(&self.0.path)?;
        if !m.is_file() || m.nlink() != 1 || m.dev() != self.0.dev || m.ino() != self.0.ino {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                "Storage lock inode changed; ownership cannot be transferred",
            ));
        }
        Ok(())
    }
    /// Prepare a dedicated duplicate, not a process-global inheritable FD.
    /// This only proves direct exec inheritance. The launcher MUST preserve it
    /// through every wrapper (`sheep` pass_fds, ss-slot-boot.sh EXTRA_ARGS) and
    /// the engine adopts/validates it before publication. The one app callsite
    /// is spawn_vm for a Mac whose profile carries a native-NVRAM binding.
    pub fn inherit_for_command(&self, command: &mut Command) -> io::Result<i32> {
        self.validate_path()?;
        // Allocate away from stdio and common shell scratch descriptors. This
        // does not qualify any wrapper; it prevents Command stdio setup from
        // overwriting our dedicated descriptor when the parent closed 0..2.
        let raw = unsafe { libc::fcntl(self.0.file.as_raw_fd(), libc::F_DUPFD_CLOEXEC, 64) };
        if raw == -1 {
            return Err(io::Error::last_os_error());
        }
        // SAFETY: fcntl returned a new descriptor, owned exclusively here.
        let duplicate = unsafe { File::from_raw_fd(raw) };
        let fd = duplicate.as_raw_fd();
        // SAFETY: the File keeps fd alive in the parent until Command is dropped;
        // the forked child changes only its own descriptor flags. The hook does
        // fcntl and raw OS-error capture only, with no allocation or mutex work.
        unsafe {
            command.pre_exec(move || {
                let fd = duplicate.as_raw_fd();
                let flags = libc::fcntl(fd, libc::F_GETFD);
                if flags == -1 || libc::fcntl(fd, libc::F_SETFD, flags & !libc::FD_CLOEXEC) == -1 {
                    return Err(io::Error::last_os_error());
                }
                Ok(())
            });
        }
        Ok(fd)
    }
}

// App-owned copy/clone/metadata work has no transferred writer lifetime. Use
// the SAME stable inode as TransitionLease, but end this local transaction even
// if an unrelated child copied its OFD before exec. This type is nonclone and
// exports no descriptor/conversion; it must never guard a surviving helper,
// mounted filesystem, RunningVm or Restart reservation.
#[derive(Debug)]
pub(crate) struct LocalStorageGuard {
    file: File,
    path: PathBuf,
    dev: u64,
    ino: u64,
    owned: bool,
    creator_pid: libc::pid_t,
}
#[cfg(any(test, feature = "test-support"))]
thread_local! {
    static LOCAL_RELEASE_FAILURE: std::cell::Cell<bool> = const { std::cell::Cell::new(false) };
}
impl LocalStorageGuard {
    pub(crate) fn acquire(bundle: &Path) -> io::Result<Self> {
        let path = bundle.join(".storage.lock");
        let file = OpenOptions::new()
            .read(true)
            .write(true)
            .create(true)
            .mode(0o600)
            .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC)
            .open(&path)?;
        let meta = file.metadata()?;
        let mut owner = Self {
            file,
            path,
            dev: meta.dev(),
            ino: meta.ino(),
            owned: false,
            creator_pid: 0,
        };
        owner.validate_names()?;
        if unsafe { libc::flock(owner.file.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } != 0 {
            return Err(io::Error::last_os_error());
        }
        owner.creator_pid = unsafe { libc::getpid() };
        owner.owned = true;
        owner.validate()?;
        Ok(owner)
    }
    fn owned_by_current_process(&self) -> bool {
        self.owned && self.creator_pid == unsafe { libc::getpid() }
    }
    fn validate_names(&self) -> io::Result<()> {
        let held = self.file.metadata()?;
        let named = std::fs::symlink_metadata(&self.path)?;
        if !held.is_file()
            || held.nlink() != 1
            || !named.is_file()
            || named.nlink() != 1
            || held.dev() != self.dev
            || held.ino() != self.ino
            || named.dev() != self.dev
            || named.ino() != self.ino
        {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                "Local storage lock inode changed",
            ));
        }
        Ok(())
    }
    pub(crate) fn validate(&self) -> io::Result<()> {
        // Allocation-free PID refusal precedes filesystem/path work so a raw
        // fork copy cannot authorize an operation or unlock its live creator.
        if !self.owned_by_current_process() {
            return Err(io::Error::from_raw_os_error(libc::EPERM));
        }
        self.validate_names()
    }
    fn release(&mut self) -> io::Result<()> {
        if !self.owned_by_current_process() {
            return Err(io::Error::from_raw_os_error(libc::EPERM));
        }
        #[cfg(any(test, feature = "test-support"))]
        if LOCAL_RELEASE_FAILURE.with(|failure| failure.get()) {
            return Err(io::Error::from_raw_os_error(libc::EIO));
        }
        loop {
            if unsafe { libc::flock(self.file.as_raw_fd(), libc::LOCK_UN) } == 0 {
                self.owned = false;
                return Ok(());
            }
            let error = io::Error::last_os_error();
            if error.raw_os_error() != Some(libc::EINTR) {
                return Err(error);
            }
        }
    }
    pub(crate) fn finish(mut self) -> io::Result<()> {
        self.validate()?;
        self.release()
    }
}
impl Drop for LocalStorageGuard {
    fn drop(&mut self) {
        // Fallback cleanup is not checked completion or rollback. In a copied
        // child only File::drop closes that child's descriptor; no LOCK_UN.
        if self.owned_by_current_process() {
            let _ = self.release();
        }
    }
}
#[cfg(any(test, feature = "test-support"))]
pub(crate) fn test_local_release_failure(fail: bool) {
    LOCAL_RELEASE_FAILURE.with(|failure| failure.set(fail));
}

/// These version domains are intentionally independent of each other and of
/// the ROM's bank generation. Only the engine can validate a Store envelope.
pub const MACHINE_CONTRACT: &str = "core99-mt28f008b3-bottom-x8-v1";
pub const STATE_DIR: &str = "nvram-state";
/// An interrupted switch-on that nothing ever used (`set_aside_unused_creation`). Kept for
/// inspection; no code reads it back.
pub const UNUSED_CREATION_PREFIX: &str = ".nvram-unused.";

pub const CONTEXT_POLICY: &str = "newsheep-core99-parameter-only-erased-context-v1";
pub const CONTEXT_DIGEST: &str = "6b50f4c4631bf4394a8c120c27dc65fb290f6ccb1d46fc7dc721973dbed10571";
pub const INTENT_BYTES: usize = 288;
pub fn selected_context_digest() -> String {
    use sha2::{Digest, Sha256};
    let mut context = vec![0xff; 0x100000];
    context[0x4000..0x8000].fill(0);
    format!("{:x}", Sha256::digest(context))
}
pub fn encode_intent(journal: &CreationJournal) -> Result<Vec<u8>, String> {
    journal.validate()?;
    if journal.identity.context_sha256 != CONTEXT_DIGEST {
        return Err("NVRAM intent context does not match selected virtual policy".into());
    }
    let mut bytes = vec![0u8; INTENT_BYTES];
    bytes[..8].copy_from_slice(b"NSNVI001");
    for (at, value) in [
        (8, 1u32),
        (12, INTENT_BYTES as u32),
        (16, 1),
        (20, 1),
        (24, 2),
        (28, 1),
    ] {
        bytes[at..at + 4].copy_from_slice(&value.to_le_bytes());
    }
    bytes[32..64].copy_from_slice(journal.identity.id.as_str().as_bytes());
    bytes[64..96].copy_from_slice(journal.transaction.as_str().as_bytes());
    bytes[96..160].copy_from_slice(CONTEXT_DIGEST.as_bytes());
    bytes[160..160 + MACHINE_CONTRACT.len()].copy_from_slice(MACHINE_CONTRACT.as_bytes());
    bytes[208..208 + CONTEXT_POLICY.len()].copy_from_slice(CONTEXT_POLICY.as_bytes());
    Ok(bytes)
}
pub fn decode_intent(bytes: &[u8]) -> Result<CreationJournal, String> {
    if bytes.len() != INTENT_BYTES {
        return Err("Invalid NVRAM intent length".into());
    }
    let text = |start, end| std::str::from_utf8(&bytes[start..end]).map_err(|e| e.to_string());
    let journal = CreationJournal {
        schema: 1,
        provenance: "explicit-new-vm-v1".into(),
        identity: Identity {
            schema: 1,
            id: DeviceId::parse(text(32, 64)?)?,
            machine_contract: MACHINE_CONTRACT.into(),
            format_version: 1,
            envelope_version: 1,
            store_layout: 2,
            context_sha256: text(96, 160)?.into(),
        },
        transaction: DeviceId::parse(text(64, 96)?)?,
    };
    if encode_intent(&journal)? != bytes {
        return Err("Noncanonical NVRAM creation intent".into());
    }
    Ok(journal)
}
#[derive(Clone, Debug, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Identity {
    pub schema: u32,
    pub id: DeviceId,
    pub machine_contract: String,
    pub format_version: u32,
    pub envelope_version: u32,
    pub store_layout: u32,
    pub context_sha256: String,
}
impl Identity {
    pub fn validate(&self) -> Result<(), String> {
        if self.schema != 1
            || self.machine_contract != MACHINE_CONTRACT
            || self.format_version != 1
            || self.envelope_version != 1
            || self.store_layout != 2
            || !hex_digest(&self.context_sha256)
        {
            return Err("Unknown or invalid NVRAM identity contract".into());
        }
        Ok(())
    }
}
fn hex_digest(s: &str) -> bool {
    s.len() == 64
        && s.bytes()
            .all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
}
#[derive(Clone, Debug, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
#[serde(deny_unknown_fields)]
pub struct CreationJournal {
    pub schema: u32,
    pub provenance: String,
    pub identity: Identity,
    pub transaction: DeviceId,
}
impl CreationJournal {
    fn validate(&self) -> Result<(), String> {
        self.identity.validate()?;
        if self.schema != 1 || self.provenance != "explicit-new-vm-v1" {
            return Err("Unknown NVRAM creation provenance".into());
        }
        Ok(())
    }
}
/// This is an engine-owned receipt, never written by the app. A matching JSON
/// record alone is NOT Ready: durable Store/reopen validation is still required.
#[derive(Clone, Debug, serde::Deserialize)]
#[serde(deny_unknown_fields)]
pub struct CreationReceipt {
    pub schema: u32,
    pub id: DeviceId,
    pub transaction: DeviceId,
    pub machine_contract: String,
    pub format_version: u32,
    pub context_sha256: String,
    pub store_generation: u64,
    pub store_payload_sha256: String,
}
impl CreationReceipt {
    pub fn matches_pending(&self, pending: &CreationJournal) -> Result<(), String> {
        pending.validate()?;
        let i = &pending.identity;
        if self.schema != 1
            || self.store_generation != 1 // Genesis attestation, never a current-generation status.
            || self.id != i.id
            || self.transaction != pending.transaction
            || self.machine_contract != i.machine_contract
            || self.format_version != i.format_version
            || self.context_sha256 != i.context_sha256
            || !hex_digest(&self.store_payload_sha256)
        {
            return Err("NVRAM creation receipt does not match its pending transaction".into());
        }
        Ok(())
    }
}
fn invalid(message: impl ToString) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, message.to_string())
}
/// Open one bounded NVRAM record for reading without ever blocking on a non-file.
///
/// Technical: open(2) of a FIFO with O_RDONLY blocks until a writer appears, and a
/// device node may block too, so a pre-open stat would race (the name can be swapped
/// between stat and open). O_NONBLOCK makes the open itself return immediately; the
/// caller's fstat on the HELD descriptor then refuses anything but a regular,
/// singly linked file. O_NONBLOCK has no effect on reads of a regular file.
/// Plain terms: a planted pipe in the NVRAM folder makes Start refuse at once instead
/// of hanging forever while holding this Mac's storage lock (#2759 review).
fn open_record(path: &Path) -> io::Result<File> {
    OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK)
        .open(path)
}
fn read_record<T: serde::de::DeserializeOwned>(path: &Path) -> io::Result<T> {
    let file = open_record(path)?;
    let m = file.metadata()?;
    if !m.is_file() || m.nlink() != 1 || m.len() > 16_384 {
        return Err(invalid("Invalid NVRAM record file"));
    }
    serde_json::from_reader(file.take(16_385)).map_err(invalid)
}
fn read_bounded_bytes(path: &Path) -> io::Result<Vec<u8>> {
    let file = open_record(path)?;
    let m = file.metadata()?;
    if !m.is_file() || m.nlink() != 1 || m.len() > 16_384 {
        return Err(invalid("Invalid NVRAM intent file"));
    }
    let mut bytes = Vec::new();
    file.take(16_385).read_to_end(&mut bytes)?;
    if bytes.len() > 16_384 {
        return Err(invalid("Oversized NVRAM intent"));
    }
    Ok(bytes)
}
fn create_record(path: &Path, value: &impl serde::Serialize) -> io::Result<()> {
    let bytes = serde_json::to_vec(value).map_err(invalid)?;
    create_bytes_record(path, &bytes)
}
fn create_bytes_record(path: &Path, bytes: &[u8]) -> io::Result<()> {
    use std::io::Write;
    let mut file = OpenOptions::new()
        .write(true)
        .create_new(true)
        .mode(0o600)
        .open(path)?;
    file.write_all(&bytes)?;
    file.sync_all()?;
    File::open(
        path.parent()
            .ok_or_else(|| invalid("Missing record parent"))?,
    )?
    .sync_all()
}
fn state_directory(bundle: &Path) -> io::Result<PathBuf> {
    let path = bundle.join(STATE_DIR);
    let m = std::fs::symlink_metadata(&path)?;
    if !m.is_dir() {
        return Err(invalid("NVRAM namespace must be an owned directory"));
    }
    Ok(path)
}
/// Shared metadata-only creator. Reset prepares the same typed intent in a private
/// archive staging directory; only the engine can format the new Store.
pub(crate) fn fresh_journal(context_sha256: &str) -> io::Result<CreationJournal> {
    let identity = Identity {
        schema: 1,
        id: DeviceId::random()?,
        machine_contract: MACHINE_CONTRACT.into(),
        format_version: 1,
        envelope_version: 1,
        store_layout: 2,
        context_sha256: context_sha256.into(),
    };
    identity.validate().map_err(invalid)?;
    let journal = CreationJournal {
        schema: 1,
        provenance: "explicit-new-vm-v1".into(),
        identity,
        transaction: DeviceId::random()?,
    };
    encode_intent(&journal).map_err(invalid)?;
    if selected_context_digest() != CONTEXT_DIGEST {
        return Err(invalid("Context policy digest mismatch"));
    }
    Ok(journal)
}
pub(crate) fn write_creation_records(dir: &Path, journal: &CreationJournal) -> io::Result<()> {
    let intent = encode_intent(journal).map_err(invalid)?;
    create_record(&dir.join("creation.json"), journal)?;
    create_bytes_record(&dir.join("creation.intent.v1"), &intent)?;
    create_record(&dir.join("identity.json"), &journal.identity)
}
impl TransitionLease {
    pub fn owns_bundle(&self, bundle: &Path) -> io::Result<()> {
        self.validate_path()?;
        if self.0.path != bundle.join(".storage.lock") {
            return Err(invalid("NVRAM transition lease belongs to another bundle"));
        }
        Ok(())
    }
    /// Explicit, unexposed new-device transition. Never called by profile load,
    /// rename, missing-file recovery or a formatter. create_dir is the namespace
    /// reservation; any failure retains artifacts for inspection, not rollback
    /// (`set_aside_unused_creation` renames an unused one before the next attempt).
    pub fn begin_new_device(
        &self,
        bundle: &Path,
        context_sha256: &str,
    ) -> io::Result<CreationJournal> {
        self.owns_bundle(bundle)?;
        require_no_recovery_marker(bundle)?;
        let journal = fresh_journal(context_sha256)?;
        let dir = bundle.join(STATE_DIR);
        std::fs::create_dir(&dir)?;
        File::open(bundle)?.sync_all()?;
        write_creation_records(&dir, &journal)?;
        Ok(journal)
    }
    /// Rename a creation that no Mac and no engine ever used out of the way, so the bundle is
    /// again what it was before the attempt. Returns whether a folder was moved.
    ///
    /// The CALLER must have seen that the profile binds no device. Here the folder may hold only
    /// the three files `write_creation_records` makes: an engine that opens a store creates
    /// `owner.lock` first (nvram_store_unix.cpp, Store::open), so such a folder keeps refusing
    /// as before, as does one with any name this app does not know. It is renamed, never
    /// deleted: a mistake here costs a rename back, not a Mac's settings.
    pub(crate) fn set_aside_unused_creation(&self, bundle: &Path) -> io::Result<bool> {
        self.owns_bundle(bundle)?;
        let dir = match state_directory(bundle) {
            Ok(dir) => dir,
            Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(false),
            Err(e) => return Err(e),
        };
        // A pending Reset PRAM or recovery owns this folder, whatever it holds.
        require_no_recovery_marker(bundle)?;
        require_no_full_state_transition(bundle).map_err(invalid)?;
        for entry in std::fs::read_dir(&dir)? {
            let entry = entry?;
            let ours = matches!(
                entry.file_name().to_str(),
                Some("creation.json" | "creation.intent.v1" | "identity.json")
            );
            if !ours || !entry.file_type()?.is_file() {
                return Ok(false);
            }
        }
        let aside = format!("{UNUSED_CREATION_PREFIX}{}", DeviceId::random()?.as_str());
        std::fs::rename(&dir, bundle.join(aside))?;
        File::open(bundle)?.sync_all()?;
        Ok(true)
    }
    /// Only resume the caller's exact known journal. No receipt or Store is
    /// interpreted here. Missing identity may be completed only before ANY
    /// engine-owned artifact exists; otherwise preserve the ambiguous state.
    pub fn resume_pending(&self, bundle: &Path, expected: &CreationJournal) -> io::Result<()> {
        self.owns_bundle(bundle)?;
        require_no_recovery_marker(bundle)?;
        expected.validate().map_err(invalid)?;
        let dir = state_directory(bundle)?;
        let actual: CreationJournal = read_record(&dir.join("creation.json"))?;
        actual.validate().map_err(invalid)?;
        if &actual != expected {
            return Err(invalid("NVRAM pending transaction mismatch"));
        }
        let intent = encode_intent(&actual).map_err(invalid)?;
        if std::fs::read(dir.join("creation.json"))?
            != serde_json::to_vec(&actual).map_err(invalid)?
        {
            return Err(invalid("Noncanonical NVRAM journal"));
        }
        let mut identity_present = false;
        let mut intent_present = false;
        for entry in std::fs::read_dir(&dir)? {
            let entry = entry?;
            match entry.file_name().to_str() {
                Some("creation.json") => {}
                Some("identity.json") => identity_present = true,
                Some("creation.intent.v1") => intent_present = true,
                _ => {
                    return Err(invalid(
                        "Engine or unknown NVRAM artifact requires engine recovery",
                    ))
                }
            }
        }
        // Verify every existing view before completing any missing publication.
        if intent_present {
            let raw = read_bounded_bytes(&dir.join("creation.intent.v1"))?;
            if decode_intent(&raw).map_err(invalid)? != actual {
                return Err(invalid("Intent/journal mismatch"));
            }
        }
        if identity_present {
            let identity: Identity = read_record(&dir.join("identity.json"))?;
            identity.validate().map_err(invalid)?;
            if std::fs::read(dir.join("identity.json"))?
                != serde_json::to_vec(&identity).map_err(invalid)?
            {
                return Err(invalid("Noncanonical NVRAM identity"));
            }
            if identity != actual.identity {
                return Err(invalid("NVRAM identity/journal mismatch"));
            }
        }
        if !intent_present {
            create_bytes_record(&dir.join("creation.intent.v1"), &intent)?;
        }
        if !identity_present {
            create_record(&dir.join("identity.json"), &actual.identity)?;
        }
        Ok(())
    }
}
pub const FULL_STATE_MARKER: &str = ".storage-transition.pending";
pub(crate) fn require_no_full_state_transition(bundle: &Path) -> Result<(), String> {
    for name in [FULL_STATE_MARKER, crate::nvram_reset::MARKER] {
        match std::fs::symlink_metadata(bundle.join(name)) {
            Err(e) if e.kind() == io::ErrorKind::NotFound => (),
            Err(e) => return Err(e.to_string()),
            Ok(_) => return Err("Storage transition requires explicit inspection and settlement".into()),
        }
    }
    Ok(())
}

fn require_no_recovery_marker(bundle: &Path) -> io::Result<()> {
    crate::vm::require_no_policy_marker(bundle).map_err(invalid)?;
    if let Some(library)=bundle.parent(){crate::manifest_store::require_settled(library).map_err(invalid)?;}

    // A partial journal or dangling symlink is still an unsettled transition.
    // Inspection/resume owns settlement; ordinary launch/create never cleans it.
    for name in [".nvram-recovery.pending", ".nvram-recovery.archive-id"] {
        match std::fs::symlink_metadata(bundle.join(name)) {
            Err(e) if e.kind() == io::ErrorKind::NotFound => (),
            Err(e) => return Err(e),
            Ok(_) => {
                return Err(invalid(
                    "NVRAM recovery requires explicit inspection and settlement",
                ))
            }
        }
    }
    Ok(())
}
/// All present namespaces, even dangling symlinks and corrupt partial creation,
/// require engine-qualified transitions. Missing metadata is never authority to
/// silently clone a Store, restore only a disk, or launch a fresh device.
pub fn require_legacy_bundle(bundle: &Path, operation: &str) -> Result<(), String> {
    require_no_recovery_marker(bundle).map_err(|e| format!("Cannot {operation}: {e}"))?;
    match std::fs::symlink_metadata(bundle.join(STATE_DIR)) {
        Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(()),
        Err(e) => Err(format!("Cannot inspect NVRAM ownership for {operation}: {e}")),
        Ok(_) => Err(format!("{operation} is unavailable for NVRAM-owned Macs until identity rebinding, full-state recovery and engine handoff are qualified")),
    }
}

/// The typed engine handoff for ONE launch of a Mac created with native NVRAM.
///
/// Technical: these are the scalar `--nvram-*` options the engine's
/// `LaunchOwner::open` requires (NVRAM-LAUNCH-INTENT.md), derived from the
/// bundle's own canonical journal rather than from caller text. The engine still
/// performs every authoritative check (lock identity, census, Store, receipt).
/// Plain terms: this lets SheepStation start the emulator so the Mac keeps its
/// PRAM, without the app ever writing PRAM bytes itself.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct NativeLaunch {
    pub id: DeviceId,
    pub store_dir: PathBuf,
    /// `Some` only while genesis is still pending (no engine receipt yet). After
    /// the engine publishes `creation-committed.json` the option is omitted, so a
    /// later launch can never re-authorize formatting a Store that went missing.
    pub create_transaction: Option<DeviceId>,
}

impl NativeLaunch {
    /// Emulator argv for this handoff. `fd` must come from
    /// `TransitionLease::inherit_for_command` on the SAME command, so the
    /// descriptor is the bundle lock the engine adopts and the child inherits it.
    pub fn engine_args(&self, fd: i32) -> Vec<String> {
        let mut args = vec![
            "--nvram-id".into(),
            self.id.as_str().into(),
            "--nvram-context-sha256".into(),
            CONTEXT_DIGEST.into(),
            "--nvram-store-dir".into(),
            self.store_dir.to_string_lossy().into_owned(),
        ];
        if let Some(transaction) = &self.create_transaction {
            args.push("--nvram-create-transaction".into());
            args.push(transaction.as_str().into());
        }
        args.push("--nvram-transition-fd".into());
        args.push(fd.to_string());
        args
    }
}

/// Read one bounded app-authored JSON view and require its exact canonical bytes.
/// One read serves both checks, so the parsed value and the compared bytes are
/// the same object (no second read can observe a different file).
fn read_canonical<T>(path: &Path) -> io::Result<T>
where
    T: serde::de::DeserializeOwned + serde::Serialize,
{
    let raw = read_bounded_bytes(path)?;
    let value: T = serde_json::from_slice(&raw).map_err(invalid)?;
    if serde_json::to_vec(&value).map_err(invalid)? != raw {
        return Err(invalid(format!("Noncanonical NVRAM record {}", path.display())));
    }
    Ok(value)
}

/// Launch admission from a profile's two NVRAM fields (device binding + explicit Off).
///
/// `disabled` is the user's recorded "Remember PRAM settings: Off" for a Mac that HAS a
/// device, or a restored session that was saved without one (snapshot_state.rs). That Mac launches on the legacy PRAM path WITHOUT the typed handoff, and its
/// retained namespace is neither read, validated, moved nor deleted: Off must work even
/// when the store is damaged, because Off is the remedy the refusal message offers.
/// Turning it back On reuses the same device through `admit_launch`.
/// What this does NOT do: it does not make the legacy guard accept an UNBOUND namespace.
/// A store with no binding is still unknown state and refuses exactly as before.
pub fn admit_profile_launch(
    bundle: &Path,
    binding: Option<&str>,
    disabled: bool,
) -> Result<Option<NativeLaunch>, String> {
    if disabled && binding.is_some() {
        require_no_recovery_marker(bundle).map_err(|e| format!("Cannot start this Mac: {e}"))?;
        require_no_full_state_transition(bundle).map_err(|e| format!("Cannot start this Mac: {e}"))?;
        return Ok(None);
    }
    admit_launch(bundle, binding)
}

/// Bundle-level checks shared by every transition that is not a launch: no recovery,
/// policy or library marker is pending. Unlike `require_legacy_bundle` it permits a
/// present namespace, so callers that already know the profile's binding can proceed.
pub fn require_settled_bundle(bundle: &Path, operation: &str) -> Result<(), String> {
    require_no_recovery_marker(bundle).map_err(|e| format!("Cannot {operation}: {e}"))?;
    require_no_full_state_transition(bundle).map_err(|e| format!("Cannot {operation}: {e}"))
}

/// Launch admission for every SheepStation launch. This replaces the former
/// blanket `require_legacy_bundle(.., "Launch")` with two disjoint lanes:
///
/// * `binding == None` (every existing Mac and every new Mac created without the
///   opt-in): exactly the old legacy guard. Any present namespace still refuses,
///   so a native store is never launched without its typed handoff.
/// * `binding == Some(id)` (a Mac created with the explicit native-NVRAM opt-in):
///   the bundle MUST hold that device's canonical journal/identity/intent. A
///   missing namespace refuses; this function never calls `begin_new_device`,
///   because a missing store on an existing Mac is damage, not a request for a
///   factory-fresh one (that would silently reset the user's settings).
///
/// What this does NOT establish: Store validity, receipt/Store agreement, owner
/// lock state or the absence of engine pending files. The engine's own census
/// under its held Store lock decides those and refuses; this is only the app's
/// typed selection of which handoff to send.
pub fn admit_launch(bundle: &Path, binding: Option<&str>) -> Result<Option<NativeLaunch>, String> {
    let Some(binding) = binding else {
        require_legacy_bundle(bundle, "Launch")?;
        return Ok(None);
    };
    let refuse = |detail: String| format!("Cannot start this native-NVRAM Mac: {detail}");
    let expected = DeviceId::parse(binding).map_err(refuse)?;
    require_no_recovery_marker(bundle).map_err(|e| refuse(e.to_string()))?;
    require_no_full_state_transition(bundle).map_err(refuse)?;
    if !bundle.is_absolute() {
        return Err(refuse("its folder path is not absolute".into()));
    }
    let dir = match state_directory(bundle) {
        Ok(dir) => dir,
        Err(e) if e.kind() == io::ErrorKind::NotFound => {
            return Err(refuse(
                "its NVRAM store is missing. SheepStation never creates a replacement at launch, \
                 because that would silently reset this Mac's settings."
                    .into(),
            ))
        }
        Err(e) => return Err(refuse(e.to_string())),
    };
    let io_refuse = |e: io::Error| refuse(e.to_string());
    let journal: CreationJournal = read_canonical(&dir.join("creation.json")).map_err(io_refuse)?;
    journal.validate().map_err(refuse)?;
    let identity: Identity = read_canonical(&dir.join("identity.json")).map_err(io_refuse)?;
    if identity != journal.identity {
        return Err(refuse("NVRAM identity/journal mismatch".into()));
    }
    let intent = read_bounded_bytes(&dir.join("creation.intent.v1")).map_err(io_refuse)?;
    if decode_intent(&intent).map_err(refuse)? != journal {
        return Err(refuse("NVRAM intent/journal mismatch".into()));
    }
    if journal.identity.id != expected {
        return Err(refuse("its NVRAM store belongs to a different device".into()));
    }
    let create_transaction = match read_record::<CreationReceipt>(&dir.join("creation-committed.json")) {
        Ok(receipt) => {
            receipt.matches_pending(&journal).map_err(refuse)?;
            None
        }
        Err(e) if e.kind() == io::ErrorKind::NotFound => Some(journal.transaction.clone()),
        Err(e) => return Err(refuse(e.to_string())),
    };
    Ok(Some(NativeLaunch {
        id: expected,
        store_dir: dir,
        create_transaction,
    }))
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::{BufRead, BufReader, Write};
    use std::process::{Child, ChildStdout, Stdio};
    use std::sync::atomic::{AtomicU64, Ordering};
    static NEXT: AtomicU64 = AtomicU64::new(1);
    struct Temp(PathBuf);
    impl Temp {
        fn new() -> Self {
            let p = std::env::temp_dir().join(format!(
                "ns-nvram-lease-{}-{}",
                std::process::id(),
                NEXT.fetch_add(1, Ordering::Relaxed)
            ));
            std::fs::create_dir(&p).unwrap();
            Self(p)
        }
    }
    impl Drop for Temp {
        fn drop(&mut self) {
            let _ = std::fs::remove_dir_all(&self.0);
        }
    }

    #[test]
    // #2681: this scenario acquires a close-only TransitionLease. Another test's
    // fork can retain its OFD until exec (#2735/#2739), so run the unchanged body in a
    // fresh process, as the audited scenarios do (tools/check_rust_lease_isolation.py).
    fn recovery_markers_block_legacy_and_creation_even_without_namespace() {
        crate::manifest_store::test_run_isolated_fork_control(
            "nvram_ownership::tests::recovery_markers_block_legacy_and_creation_even_without_namespace_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn recovery_markers_block_legacy_and_creation_even_without_namespace_isolated_worker() {
        (|| {
        use std::os::unix::fs::symlink;
        for name in [".nvram-recovery.pending", ".nvram-recovery.archive-id", crate::nvram_reset::MARKER] {
            for dangling in [false, true] {
                let d = Temp::new();
                let path = d.0.join(name);
                if dangling {
                    symlink("missing-target", &path).unwrap();
                } else {
                    std::fs::write(&path, b"partial journal").unwrap();
                }
                assert!(require_legacy_bundle(&d.0, "launch").is_err());
                let lease = TransitionLease::acquire(&d.0).unwrap();
                assert!(lease.begin_new_device(&d.0, CONTEXT_DIGEST).is_err());
                assert!(!d.0.join(STATE_DIR).exists());
                assert!(std::fs::symlink_metadata(path).is_ok());
            }
        }
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    fn intent_and_views_match_independent_cross_language_goldens() {
        let bytes =
            include_bytes!("../../../docs/newworld-boot/fixtures/nvram-creation-intent-v1.bin");
        let journal = decode_intent(bytes).unwrap();
        assert_eq!(encode_intent(&journal).unwrap(), bytes);
        assert_eq!(
            serde_json::to_vec(&journal.identity).unwrap(),
            include_bytes!("../../../docs/newworld-boot/fixtures/nvram-identity-v1.json")
        );
        assert_eq!(
            serde_json::to_vec(&journal).unwrap(),
            include_bytes!("../../../docs/newworld-boot/fixtures/nvram-creation-v1.json")
        );
        assert_eq!(selected_context_digest(), CONTEXT_DIGEST);
        for i in 0..bytes.len() {
            let mut bad = bytes.to_vec();
            bad[i] ^= 0x80;
            assert!(decode_intent(&bad).is_err());
        }
        for end in 0..bytes.len() {
            assert!(decode_intent(&bytes[..end]).is_err());
        }
        let mut bad = bytes.to_vec();
        bad.push(0);
        assert!(decode_intent(&bad).is_err());
    }
    #[test]
    // #2681: this scenario acquires a close-only TransitionLease. Another test's
    // fork can retain its OFD until exec (#2735/#2739), so run the unchanged body in a
    // fresh process, as the audited scenarios do (tools/check_rust_lease_isolation.py).
    fn pending_resume_rejects_partial_intent_without_rewriting_other_views() {
        crate::manifest_store::test_run_isolated_fork_control(
            "nvram_ownership::tests::pending_resume_rejects_partial_intent_without_rewriting_other_views_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn pending_resume_rejects_partial_intent_without_rewriting_other_views_isolated_worker() {
        (|| {
        let d = Temp::new();
        let lease = TransitionLease::acquire(&d.0).unwrap();
        let pending = lease.begin_new_device(&d.0, CONTEXT_DIGEST).unwrap();
        let dir = d.0.join(STATE_DIR);
        let identity = std::fs::read(dir.join("identity.json")).unwrap();
        std::fs::write(dir.join("creation.intent.v1"), b"partial").unwrap();
        assert!(lease.resume_pending(&d.0, &pending).is_err());
        assert_eq!(std::fs::read(dir.join("identity.json")).unwrap(), identity);
        assert_eq!(
            std::fs::read(dir.join("creation.intent.v1")).unwrap(),
            b"partial"
        );
        std::fs::remove_file(dir.join("creation.intent.v1")).unwrap();
        lease.resume_pending(&d.0, &pending).unwrap();
        assert_eq!(
            decode_intent(&std::fs::read(dir.join("creation.intent.v1")).unwrap()).unwrap(),
            pending
        );
        })();
        crate::manifest_store::test_fork_control_complete();
    }
    #[test]
    // #2681: this scenario acquires a close-only TransitionLease. Another test's
    // fork can retain its OFD until exec (#2735/#2739), so run the unchanged body in a
    // fresh process, as the audited scenarios do (tools/check_rust_lease_isolation.py).
    fn creation_is_explicit_strict_and_never_replaces_unknown_state() {
        crate::manifest_store::test_run_isolated_fork_control(
            "nvram_ownership::tests::creation_is_explicit_strict_and_never_replaces_unknown_state_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn creation_is_explicit_strict_and_never_replaces_unknown_state_isolated_worker() {
        (|| {
        let d = Temp::new();
        let lease = TransitionLease::acquire(&d.0).unwrap();
        assert!(lease.begin_new_device(&d.0, "bad").is_err());
        assert!(!d.0.join(STATE_DIR).exists());
        let pending = lease.begin_new_device(&d.0, CONTEXT_DIGEST).unwrap();
        assert_ne!(pending.identity.id, pending.transaction);
        let path = d.0.join(STATE_DIR).join("identity.json");
        let bytes = std::fs::read(&path).unwrap();
        assert!(lease.begin_new_device(&d.0, CONTEXT_DIGEST).is_err());
        lease.resume_pending(&d.0, &pending).unwrap();
        assert_eq!(std::fs::read(&path).unwrap(), bytes);
        let mut wrong = pending.clone();
        wrong.transaction = DeviceId::random().unwrap();
        assert!(lease.resume_pending(&d.0, &wrong).is_err());
        for change in [
            "schema",
            "format_version",
            "envelope_version",
            "store_layout",
        ] {
            let mut value = serde_json::to_value(&pending.identity).unwrap();
            value[change] = 99.into();
            let identity: Identity = serde_json::from_value(value).unwrap();
            assert!(identity.validate().is_err());
        }
        let mut value = serde_json::to_value(&pending).unwrap();
        value["unexpected"] = true.into();
        assert!(serde_json::from_value::<CreationJournal>(value).is_err());
        std::fs::write(&path, b"{partial").unwrap();
        assert!(lease.resume_pending(&d.0, &pending).is_err());
        assert_eq!(std::fs::read(path).unwrap(), b"{partial");
        })();
        crate::manifest_store::test_fork_control_complete();
    }
    #[test]
    // #2681: this scenario acquires a close-only TransitionLease. Another test's
    // fork can retain its OFD until exec (#2735/#2739), so run the unchanged body in a
    // fresh process, as the audited scenarios do (tools/check_rust_lease_isolation.py).
    fn journal_only_resume_preserves_identity_but_engine_artifacts_refuse() {
        crate::manifest_store::test_run_isolated_fork_control(
            "nvram_ownership::tests::journal_only_resume_preserves_identity_but_engine_artifacts_refuse_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn journal_only_resume_preserves_identity_but_engine_artifacts_refuse_isolated_worker() {
        (|| {
        let d = Temp::new();
        let lease = TransitionLease::acquire(&d.0).unwrap();
        let pending = lease.begin_new_device(&d.0, CONTEXT_DIGEST).unwrap();
        let dir = d.0.join(STATE_DIR);
        let path = dir.join("identity.json");
        std::fs::remove_file(&path).unwrap();
        lease.resume_pending(&d.0, &pending).unwrap();
        let resumed: Identity = read_record(&path).unwrap();
        assert_eq!(resumed, pending.identity);
        for artifact in [
            "state.v1",
            "previous.v1",
            "owner.lock",
            "creation-committed.json",
            "unknown",
        ] {
            std::fs::remove_file(&path).unwrap();
            std::fs::write(dir.join(artifact), b"untouched").unwrap();
            assert!(lease.resume_pending(&d.0, &pending).is_err());
            assert!(!path.exists());
            assert_eq!(std::fs::read(dir.join(artifact)).unwrap(), b"untouched");
            std::fs::remove_file(dir.join(artifact)).unwrap();
            lease.resume_pending(&d.0, &pending).unwrap();
        }
        let other = Temp::new();
        assert!(lease.begin_new_device(&other.0, CONTEXT_DIGEST).is_err());
        assert!(!other.0.join(STATE_DIR).exists());
        })();
        crate::manifest_store::test_fork_control_complete();
    }
    #[test]
    // #2681: this scenario acquires a close-only TransitionLease. Another test's
    // fork can retain its OFD until exec (#2735/#2739), so run the unchanged body in a
    // fresh process, as the audited scenarios do (tools/check_rust_lease_isolation.py).
    fn receipt_binds_transaction_but_cannot_establish_ready() {
        crate::manifest_store::test_run_isolated_fork_control(
            "nvram_ownership::tests::receipt_binds_transaction_but_cannot_establish_ready_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn receipt_binds_transaction_but_cannot_establish_ready_isolated_worker() {
        (|| {
        let d = Temp::new();
        let lease = TransitionLease::acquire(&d.0).unwrap();
        let pending = lease.begin_new_device(&d.0, CONTEXT_DIGEST).unwrap();
        let mut value = serde_json::json!({"schema":1,"id":pending.identity.id,"transaction":pending.transaction,
            "machine_contract":MACHINE_CONTRACT,"format_version":1,"context_sha256":pending.identity.context_sha256,
            "store_generation":1,"store_payload_sha256":"f".repeat(64)});
        let receipt: CreationReceipt = serde_json::from_value(value.clone()).unwrap();
        receipt.matches_pending(&pending).unwrap();
        assert_eq!(receipt.store_generation, 1);
        for generation in [0, 2] {
            let mut wrong = value.clone();
            wrong["store_generation"] = generation.into();
            assert!(serde_json::from_value::<CreationReceipt>(wrong)
                .unwrap()
                .matches_pending(&pending)
                .is_err());
        }
        // JSON correspondence is deliberately weaker than an engine Store/reopen
        // witness; even this matching receipt cannot enable launch.
        assert!(require_legacy_bundle(&d.0, "Launch").is_err());
        for key in [
            "id",
            "transaction",
            "machine_contract",
            "context_sha256",
            "store_payload_sha256",
        ] {
            let original = value[key].clone();
            value[key] = "bad".into();
            assert!(serde_json::from_value::<CreationReceipt>(value.clone())
                .and_then(|r| r
                    .matches_pending(&pending)
                    .map_err(serde::de::Error::custom))
                .is_err());
            value[key] = original;
        }
        })();
        crate::manifest_store::test_fork_control_complete();
    }

    fn receipt_for(pending: &CreationJournal) -> serde_json::Value {
        serde_json::json!({"schema":1,"id":pending.identity.id,"transaction":pending.transaction,
            "machine_contract":MACHINE_CONTRACT,"format_version":1,
            "context_sha256":pending.identity.context_sha256,
            "store_generation":1,"store_payload_sha256":"a".repeat(64)})
    }

    #[test]
    // #2681: this scenario acquires a close-only TransitionLease (or storage lock) and
    // may reacquire it; an unrelated parallel test's fork can retain the OFD before exec
    // (#2735/#2739). Run its unchanged body in a fresh process, as the audited scenarios do.
    fn unbound_launch_admission_is_exactly_the_legacy_guard() {
        crate::manifest_store::test_run_isolated_fork_control(
            "nvram_ownership::tests::unbound_launch_admission_is_exactly_the_legacy_guard_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn unbound_launch_admission_is_exactly_the_legacy_guard_isolated_worker() {
        let d = Temp::new();
        assert_eq!(admit_launch(&d.0, None).unwrap(), None);
        let lease = TransitionLease::acquire(&d.0).unwrap();
        lease.begin_new_device(&d.0, CONTEXT_DIGEST).unwrap();
        // A present native namespace without a profile binding is never launched
        // without its typed handoff: that would run the legacy XPRAM path beside it.
        let error = admit_launch(&d.0, None).unwrap_err();
        assert!(error.contains("unavailable for NVRAM-owned Macs"), "{error}");
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    // #2681: this scenario acquires a close-only TransitionLease (or storage lock) and
    // may reacquire it; an unrelated parallel test's fork can retain the OFD before exec
    // (#2735/#2739). Run its unchanged body in a fresh process, as the audited scenarios do.
    fn bound_launch_selects_pending_genesis_then_reopen() {
        crate::manifest_store::test_run_isolated_fork_control(
            "nvram_ownership::tests::bound_launch_selects_pending_genesis_then_reopen_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn bound_launch_selects_pending_genesis_then_reopen_isolated_worker() {
        let d = Temp::new();
        let lease = TransitionLease::acquire(&d.0).unwrap();
        let pending = lease.begin_new_device(&d.0, CONTEXT_DIGEST).unwrap();
        let id = pending.identity.id.as_str().to_string();
        let first = admit_launch(&d.0, Some(&id)).unwrap().unwrap();
        assert_eq!(first.id, pending.identity.id);
        assert_eq!(first.store_dir, d.0.join(STATE_DIR));
        assert_eq!(first.create_transaction.as_ref(), Some(&pending.transaction));
        let args = first.engine_args(77);
        assert_eq!(
            args,
            vec![
                "--nvram-id".to_string(), id.clone(),
                "--nvram-context-sha256".into(), CONTEXT_DIGEST.into(),
                "--nvram-store-dir".into(), d.0.join(STATE_DIR).to_string_lossy().into_owned(),
                "--nvram-create-transaction".into(), pending.transaction.as_str().into(),
                "--nvram-transition-fd".into(), "77".into(),
            ]
        );
        // Admission is read-only: it neither creates nor rewrites any view.
        let names: std::collections::BTreeSet<_> = std::fs::read_dir(d.0.join(STATE_DIR))
            .unwrap()
            .map(|e| e.unwrap().file_name().into_string().unwrap())
            .collect();
        assert_eq!(names.into_iter().collect::<Vec<_>>(), ["creation.intent.v1", "creation.json", "identity.json"]);

        // Once the engine has published its genesis receipt, a later launch (a
        // fresh app start) omits the create transaction, so a Store that later
        // goes missing can never be re-formatted.
        let receipt = serde_json::to_vec(&receipt_for(&pending)).unwrap();
        std::fs::write(d.0.join(STATE_DIR).join("creation-committed.json"), &receipt).unwrap();
        let reopen = admit_launch(&d.0, Some(&id)).unwrap().unwrap();
        assert_eq!(reopen.create_transaction, None);
        assert!(!reopen.engine_args(64).iter().any(|a| a == "--nvram-create-transaction"));

        let mut wrong = receipt_for(&pending);
        wrong["transaction"] = DeviceId::random().unwrap().as_str().into();
        std::fs::write(
            d.0.join(STATE_DIR).join("creation-committed.json"),
            serde_json::to_vec(&wrong).unwrap(),
        )
        .unwrap();
        assert!(admit_launch(&d.0, Some(&id)).is_err());
        crate::manifest_store::test_fork_control_complete();
    }

    /// Child half of the FIFO control: does nothing unless the parent names a bundle.
    #[test]
    fn fifo_admission_probe() {
        let Some(bundle) = std::env::var_os("NS_TEST_FIFO_BUNDLE") else {
            return;
        };
        let id = std::env::var("NS_TEST_FIFO_ID").unwrap();
        match admit_launch(Path::new(&bundle), Some(&id)) {
            Err(error) => println!("FIFO_REFUSED {error}"),
            Ok(launch) => println!("FIFO_ADMITTED {launch:?}"),
        }
    }

    /// A FIFO planted at any record admission reads must refuse promptly, never block
    /// open(2) while Start holds the storage lease. Run in a child with a hard bound, so a
    /// regression is a failed (killed) child rather than a hung test suite.
    #[test]
    // #2681: this scenario acquires a close-only TransitionLease (or storage lock) and
    // may reacquire it; an unrelated parallel test's fork can retain the OFD before exec
    // (#2735/#2739). Run its unchanged body in a fresh process, as the audited scenarios do.
    fn bound_launch_refuses_fifo_records_without_blocking() {
        crate::manifest_store::test_run_isolated_fork_control(
            "nvram_ownership::tests::bound_launch_refuses_fifo_records_without_blocking_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn bound_launch_refuses_fifo_records_without_blocking_isolated_worker() {
        use std::os::unix::ffi::OsStrExt;
        use std::os::unix::fs::FileTypeExt;
        for name in ["creation.json", "identity.json", "creation.intent.v1", "creation-committed.json"] {
            let d = Temp::new();
            let lease = TransitionLease::acquire(&d.0).unwrap();
            let pending = lease.begin_new_device(&d.0, CONTEXT_DIGEST).unwrap();
            let path = d.0.join(STATE_DIR).join(name);
            let _ = std::fs::remove_file(&path);
            let raw = std::ffi::CString::new(path.as_os_str().as_bytes()).unwrap();
            assert_eq!(unsafe { libc::mkfifo(raw.as_ptr(), 0o600) }, 0, "{name}");
            let mut child = Command::new(std::env::current_exe().unwrap())
                .args(["--exact", "nvram_ownership::tests::fifo_admission_probe", "--nocapture"])
                .env("NS_TEST_FIFO_BUNDLE", &d.0)
                .env("NS_TEST_FIFO_ID", pending.identity.id.as_str())
                .stdout(Stdio::piped())
                .spawn()
                .unwrap();
            let deadline = std::time::Instant::now() + std::time::Duration::from_secs(20);
            let status = loop {
                if let Some(status) = child.try_wait().unwrap() {
                    break status;
                }
                if std::time::Instant::now() >= deadline {
                    let _ = child.kill();
                    let _ = child.wait();
                    panic!("{name}: admission blocked on a FIFO for 20 s");
                }
                std::thread::sleep(std::time::Duration::from_millis(50));
            };
            let mut out = String::new();
            child.stdout.take().unwrap().read_to_string(&mut out).unwrap();
            assert!(status.success(), "{name}: {out}");
            assert!(out.contains("FIFO_REFUSED"), "{name}: {out}");
            // Refusal leaves the planted object in place for inspection.
            assert!(std::fs::symlink_metadata(&path).unwrap().file_type().is_fifo(), "{name}");
        }
        crate::manifest_store::test_fork_control_complete();
    }

    #[test]
    // #2681: this scenario acquires a close-only TransitionLease (or storage lock) and
    // may reacquire it; an unrelated parallel test's fork can retain the OFD before exec
    // (#2735/#2739). Run its unchanged body in a fresh process, as the audited scenarios do.
    fn bound_launch_refuses_missing_foreign_or_damaged_state_without_creating() {
        crate::manifest_store::test_run_isolated_fork_control(
            "nvram_ownership::tests::bound_launch_refuses_missing_foreign_or_damaged_state_without_creating_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn bound_launch_refuses_missing_foreign_or_damaged_state_without_creating_isolated_worker() {
        // Missing namespace on a bound Mac: refuse and create nothing.
        let d = Temp::new();
        let id = DeviceId::random().unwrap();
        let error = admit_launch(&d.0, Some(id.as_str())).unwrap_err();
        assert!(error.contains("missing"), "{error}");
        assert!(!d.0.join(STATE_DIR).exists());
        // Malformed binding text.
        assert!(admit_launch(&d.0, Some("NOT-A-DEVICE")).is_err());

        let d = Temp::new();
        let lease = TransitionLease::acquire(&d.0).unwrap();
        let pending = lease.begin_new_device(&d.0, CONTEXT_DIGEST).unwrap();
        let id = pending.identity.id.as_str().to_string();
        // Another device's binding.
        let other = DeviceId::random().unwrap();
        assert!(admit_launch(&d.0, Some(other.as_str())).unwrap_err().contains("different device"));
        // Relative bundle paths cannot satisfy sheep's absolute store-dir rule.
        assert!(admit_launch(Path::new("relative.sheepvm"), Some(&id)).is_err());
        // Recovery and full-state markers stop launch before any handoff.
        for marker in [".nvram-recovery.pending", FULL_STATE_MARKER] {
            std::fs::write(d.0.join(marker), b"x").unwrap();
            assert!(admit_launch(&d.0, Some(&id)).is_err(), "{marker}");
            std::fs::remove_file(d.0.join(marker)).unwrap();
        }
        assert!(admit_launch(&d.0, Some(&id)).is_ok());
        // Noncanonical views and an intent that disagrees refuse unchanged.
        let state = d.0.join(STATE_DIR);
        for name in ["creation.json", "identity.json"] {
            let original = std::fs::read(state.join(name)).unwrap();
            let mut padded = original.clone();
            padded.push(b' ');
            std::fs::write(state.join(name), &padded).unwrap();
            assert!(admit_launch(&d.0, Some(&id)).is_err(), "{name}");
            assert_eq!(std::fs::read(state.join(name)).unwrap(), padded);
            std::fs::write(state.join(name), original).unwrap();
        }
        let intent = std::fs::read(state.join("creation.intent.v1")).unwrap();
        let mut flipped = intent.clone();
        flipped[40] ^= 1;
        std::fs::write(state.join("creation.intent.v1"), &flipped).unwrap();
        assert!(admit_launch(&d.0, Some(&id)).is_err());
        std::fs::write(state.join("creation.intent.v1"), intent).unwrap();
        // A symlinked namespace is never followed.
        let real = d.0.join("elsewhere");
        std::fs::rename(&state, &real).unwrap();
        std::os::unix::fs::symlink(&real, &state).unwrap();
        assert!(admit_launch(&d.0, Some(&id)).is_err());
        crate::manifest_store::test_fork_control_complete();
    }
    #[test]
    // #2681: this scenario acquires a close-only TransitionLease. Another test's
    // fork can retain its OFD until exec (#2735/#2739), so run the unchanged body in a
    // fresh process, as the audited scenarios do (tools/check_rust_lease_isolation.py).
    fn absent_is_legacy_but_any_namespace_is_protected() {
        crate::manifest_store::test_run_isolated_fork_control(
            "nvram_ownership::tests::absent_is_legacy_but_any_namespace_is_protected_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn absent_is_legacy_but_any_namespace_is_protected_isolated_worker() {
        (|| {
        let d = Temp::new();
        assert!(require_legacy_bundle(&d.0, "Duplicate").is_ok());
        let path = d.0.join(STATE_DIR);
        std::os::unix::fs::symlink(d.0.join("missing"), &path).unwrap();
        assert!(require_legacy_bundle(&d.0, "Duplicate").is_err());
        std::fs::remove_file(&path).unwrap();
        std::fs::create_dir(&path).unwrap();
        assert!(require_legacy_bundle(&d.0, "Disk-only restore").is_err());
        let lease = TransitionLease::acquire(&d.0).unwrap();
        assert!(lease.begin_new_device(&d.0, CONTEXT_DIGEST).is_err());
        assert_eq!(std::fs::read_dir(&path).unwrap().count(), 0);
        })();
        crate::manifest_store::test_fork_control_complete();
    }
    #[test]
    fn identity_is_ascii_bounded_and_strict_through_serde() {
        let good = "0123456789abcdef0123456789abcdef";
        assert_eq!(DeviceId::parse(good).unwrap().as_str(), good);
        for bad in [
            "",
            "01234567",
            "0123456789ABCDEF0123456789ABCDEF",
            "../../../../../../../../../../..",
            "ａｂｃｄｅｆ01234567890123456789012345",
        ] {
            assert!(DeviceId::parse(bad).is_err());
            assert!(serde_json::from_str::<DeviceId>(&format!("{bad:?}")).is_err());
        }
        let id = DeviceId::random().unwrap();
        assert!(DeviceId::parse(id.as_str()).is_ok());
        assert_eq!(
            serde_json::from_str::<DeviceId>(&serde_json::to_string(&id).unwrap()).unwrap(),
            id
        );
    }
    #[test]
    // Only these explicit close/reentry scenarios require a fresh process:
    // a transferable lease closes without LOCK_UN, so unrelated parallel test
    // Commands could otherwise retain its OFD before exec. Keep their original
    // bodies/assertions; this is not a rule for every fixture or future test.
    // The immediate closure preserves original early-return availability skips;
    // its completion token is emitted only after normal return, never on panic.
    fn reservation_survives_running_owner_drop_and_keeps_inode() {
        crate::manifest_store::test_run_isolated_fork_control(
            "nvram_ownership::tests::reservation_survives_running_owner_drop_and_keeps_inode_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn reservation_survives_running_owner_drop_and_keeps_inode_isolated_worker() {
        (|| {
        let d = Temp::new();
        let owner = TransitionLease::acquire(&d.0).unwrap();
        let inode = std::fs::metadata(d.0.join(".storage.lock")).unwrap().ino();
        let restart_reservation = owner.clone();
        drop(owner);
        assert!(TransitionLease::acquire(&d.0).is_err());
        restart_reservation.validate_path().unwrap();
        drop(restart_reservation);
        let next = TransitionLease::acquire(&d.0).unwrap();
        next.validate_path().unwrap();
        assert_eq!(
            std::fs::metadata(d.0.join(".storage.lock")).unwrap().ino(),
            inode
        );
        })();
        crate::manifest_store::test_fork_control_complete();
    }
    #[test]
    fn lock_symlinks_hardlinks_and_replaced_inode_refuse() {
        let d = Temp::new();
        let victim = d.0.join("victim");
        std::fs::write(&victim, b"unchanged").unwrap();
        let lock = d.0.join(".storage.lock");
        std::os::unix::fs::symlink(&victim, &lock).unwrap();
        assert!(TransitionLease::acquire(&d.0).is_err());
        std::fs::remove_file(&lock).unwrap();
        std::fs::hard_link(&victim, &lock).unwrap();
        assert!(TransitionLease::acquire(&d.0).is_err());
        std::fs::remove_file(&lock).unwrap();
        let lease = TransitionLease::acquire(&d.0).unwrap();
        // External replacement is not allowed recovery. Never unlink/recreate a
        // live lock in production; this negative control proves path validation.
        std::fs::rename(&lock, d.0.join("old-lock")).unwrap();
        std::fs::write(&lock, b"").unwrap();
        assert!(lease.validate_path().is_err());
        assert_eq!(std::fs::read(&victim).unwrap(), b"unchanged");
    }
    #[test]
    fn local_storage_guard_fork_lifetimes() {
        crate::manifest_store::test_run_isolated_fork_control(
            "nvram_ownership::tests::local_storage_guard_fork_worker",
        );
    }
    #[test]
    #[ignore = "actual local owner/fork-copy/unwind control in a fresh worker"]
    fn local_storage_guard_fork_worker() {
        let d = Temp::new();
        let mut owner = LocalStorageGuard::acquire(&d.0).unwrap();
        let inode = std::fs::metadata(d.0.join(".storage.lock")).unwrap().ino();
        assert!(LocalStorageGuard::acquire(&d.0).is_err());
        assert!(TransitionLease::acquire(&d.0).is_err());
        owner.owned = false;
        assert_eq!(owner.validate().unwrap_err().raw_os_error(), Some(libc::EPERM));
        owner.owned = true;
        let pid = owner.creator_pid;
        owner.creator_pid = pid + 1;
        assert_eq!(owner.validate().unwrap_err().raw_os_error(), Some(libc::EPERM));
        owner.creator_pid = pid;
        owner.finish().unwrap();
        for finish in [false, true] {
            let mut owner = LocalStorageGuard::acquire(&d.0).unwrap();
            let child = unsafe { libc::fork() };
            assert!(child >= 0);
            if child == 0 {
                // Empty only the child's copied heap path without deallocation;
                // actual validation refuses by PID before any filesystem work.
                unsafe { std::ptr::write(&mut owner.path, PathBuf::new()); }
                if owner.validate().err().and_then(|e| e.raw_os_error()) != Some(libc::EPERM) {
                    unsafe { libc::_exit(31); }
                }
                if finish {
                    let refused = owner.finish().err().and_then(|e| e.raw_os_error()) == Some(libc::EPERM);
                    unsafe { libc::_exit(if refused { 0 } else { 32 }); }
                }
                unsafe { std::ptr::drop_in_place(&mut owner); libc::_exit(0); }
            }
            let mut status = 0;
            assert_eq!(unsafe { libc::waitpid(child, &mut status, 0) }, child);
            assert!(libc::WIFEXITED(status) && libc::WEXITSTATUS(status) == 0);
            owner.validate().unwrap();
            assert!(LocalStorageGuard::acquire(&d.0).is_err());
            assert!(TransitionLease::acquire(&d.0).is_err());
            owner.finish().unwrap();
        }
        let owner = LocalStorageGuard::acquire(&d.0).unwrap();
        let paused = crate::manifest_store::test_child_paused_after_fork(&d.0);
        let unwound = std::panic::catch_unwind(move || {
            let _owner = owner;
            panic!("intentional local storage unwind");
        });
        assert!(unwound.is_err());
        let after = LocalStorageGuard::acquire(&d.0).unwrap();
        assert_eq!(std::fs::metadata(d.0.join(".storage.lock")).unwrap().ino(), inode);
        after.finish().unwrap();
        paused.finish();
        let transfer = TransitionLease::acquire(&d.0).unwrap();
        assert!(LocalStorageGuard::acquire(&d.0).is_err());
        drop(transfer);
        LocalStorageGuard::acquire(&d.0).unwrap().finish().unwrap();
        let owner = LocalStorageGuard::acquire(&d.0).unwrap();
        std::fs::rename(d.0.join(".storage.lock"), d.0.join("original-lock")).unwrap();
        std::fs::write(d.0.join(".storage.lock"), b"replacement").unwrap();
        assert!(owner.validate().is_err());
        assert!(owner.finish().is_err());
        assert_eq!(std::fs::read(d.0.join(".storage.lock")).unwrap(), b"replacement");
        std::fs::remove_file(d.0.join(".storage.lock")).unwrap();
        std::os::unix::fs::symlink("original-lock", d.0.join(".storage.lock")).unwrap();
        assert!(LocalStorageGuard::acquire(&d.0).is_err());
        std::fs::remove_file(d.0.join(".storage.lock")).unwrap();
        std::fs::hard_link(d.0.join("original-lock"), d.0.join(".storage.lock")).unwrap();
        assert!(LocalStorageGuard::acquire(&d.0).is_err());
        println!("LOCAL-STORAGE-GUARD: live-exclusion copied-drop copied-finish creator-pid owned-state unwind inode symlink hardlink same-transfer-inode PASS");
        crate::manifest_store::test_fork_control_complete();
    }

    fn child_command() -> Command {
        let mut c = Command::new(std::env::current_exe().unwrap());
        c.args([
            "--exact",
            "nvram_ownership::tests::inherited_child_probe",
            "--nocapture",
        ]);
        c
    }
    fn wait_ready(child: &mut Child) -> BufReader<ChildStdout> {
        let mut reader = BufReader::new(child.stdout.take().unwrap());
        let mut line = String::new();
        loop {
            line.clear();
            assert!(
                reader.read_line(&mut line).unwrap() > 0,
                "child never ready"
            );
            if line.contains("NVRAM_LEASE_CHILD_READY") {
                return reader;
            }
        }
    }
    #[test]
    fn inherited_child_probe() {
        let Some(fd) = std::env::var("NS_TEST_LEASE_FD").ok() else {
            return;
        };
        let fd: i32 = fd.parse().unwrap();
        let path = PathBuf::from(std::env::var_os("NS_TEST_LEASE_DIR").unwrap());
        // SAFETY: the dedicated inherited FD is owned only by this test child.
        let held = unsafe { File::from_raw_fd(fd) };
        assert_eq!(
            unsafe { libc::fcntl(fd, libc::F_GETFD) } & libc::FD_CLOEXEC,
            0
        );
        assert_eq!(
            held.metadata().unwrap().ino(),
            std::fs::metadata(path.join(".storage.lock")).unwrap().ino()
        );
        assert!(TransitionLease::acquire(&path).is_err());
        println!("NVRAM_LEASE_CHILD_READY");
        std::io::stdout().flush().unwrap();
        let mut byte = [0];
        std::io::stdin().read_exact(&mut byte).unwrap();
        assert_eq!(byte[0], b'x');
        drop(held);
    }
    #[test]
    fn direct_exec_retains_lease_after_parent_guard_closes() {
        crate::manifest_store::test_run_isolated_fork_control(
            "nvram_ownership::tests::direct_exec_retains_lease_after_parent_guard_closes_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn direct_exec_retains_lease_after_parent_guard_closes_isolated_worker() {
        (|| {
        let d = Temp::new();
        let lease = TransitionLease::acquire(&d.0).unwrap();
        let original_flags = unsafe { libc::fcntl(lease.0.file.as_raw_fd(), libc::F_GETFD) };
        let mut c = child_command();
        let fd = lease.inherit_for_command(&mut c).unwrap();
        assert!(fd >= 64);
        c.env("NS_TEST_LEASE_FD", fd.to_string())
            .env("NS_TEST_LEASE_DIR", &d.0)
            .stdin(Stdio::piped())
            .stdout(Stdio::piped());
        let mut child = c.spawn().unwrap();
        drop(c);
        let mut output = wait_ready(&mut child);
        assert_eq!(
            unsafe { libc::fcntl(lease.0.file.as_raw_fd(), libc::F_GETFD) },
            original_flags
        );
        drop(lease);
        assert!(TransitionLease::acquire(&d.0).is_err());
        child.stdin.take().unwrap().write_all(b"x").unwrap();
        output.read_to_end(&mut Vec::new()).unwrap();
        assert!(child.wait().unwrap().success());
        assert!(TransitionLease::acquire(&d.0).is_ok());
        })();
        crate::manifest_store::test_fork_control_complete();
    }
    #[test]
    fn crashing_parent_probe() {
        let Some(path) = std::env::var_os("NS_TEST_LEASE_PARENT") else {
            return;
        };
        let path = PathBuf::from(path);
        let lease = TransitionLease::acquire(&path).unwrap();
        let mut c = child_command();
        let fd = lease.inherit_for_command(&mut c).unwrap();
        assert!(fd >= 64);
        c.env("NS_TEST_LEASE_FD", fd.to_string())
            .env("NS_TEST_LEASE_DIR", path)
            .env_remove("NS_TEST_LEASE_PARENT")
            .stdin(Stdio::inherit())
            .stdout(Stdio::inherit());
        let _child = c.spawn().unwrap();
        // Process exit bypasses Rust Drop, modeling app death. The engine-like
        // grandchild keeps the descriptor and root test's stdin pipe, not a PID-age lease.
        std::process::exit(0);
    }
    #[test]
    // #2681: this scenario acquires a close-only TransitionLease. Another test's
    // fork can retain its OFD until exec (#2735/#2739), so run the unchanged body in a
    // fresh process, as the audited scenarios do (tools/check_rust_lease_isolation.py).
    fn process_exit_does_not_release_live_grandchild_lease() {
        crate::manifest_store::test_run_isolated_fork_control(
            "nvram_ownership::tests::process_exit_does_not_release_live_grandchild_lease_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn process_exit_does_not_release_live_grandchild_lease_isolated_worker() {
        (|| {
        let d = Temp::new();
        let mut c = Command::new(std::env::current_exe().unwrap());
        c.args([
            "--exact",
            "nvram_ownership::tests::crashing_parent_probe",
            "--nocapture",
        ])
        .env("NS_TEST_LEASE_PARENT", &d.0)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped());
        let mut parent = c.spawn().unwrap();
        let mut release = parent.stdin.take().unwrap();
        let mut output = wait_ready(&mut parent);
        assert!(parent.wait().unwrap().success());
        assert!(TransitionLease::acquire(&d.0).is_err());
        release.write_all(b"x").unwrap();
        drop(release);
        // Keep its stdout open through harness exit; closing it at readiness
        // would turn the child's final test report into a broken-pipe failure.
        output.read_to_end(&mut Vec::new()).unwrap();
        assert!(TransitionLease::acquire(&d.0).is_ok());
        })();
        crate::manifest_store::test_fork_control_complete();
    }
}
