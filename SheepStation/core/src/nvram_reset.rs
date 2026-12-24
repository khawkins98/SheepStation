//! Explicit stopped-Mac reset. All archives are retained indefinitely. This owner
//! moves existing bytes, never interprets/repairs banks or authors guest defaults.
//! The engine alone creates genesis on the next ordinary launch.
use crate::{manifest_store as library, nvram_ownership as native, vm};
use native::{CreationJournal, DeviceId, TransitionLease};
use serde::{Deserialize, Serialize};
use serde_json::Value;
use sha2::{Digest, Sha256};
use std::collections::BTreeMap;
use std::fs::{self, File, OpenOptions};
use std::io::{Read, Write};
use std::os::fd::AsRawFd;
use std::os::unix::fs::{MetadataExt, OpenOptionsExt};
use std::path::{Path, PathBuf};

pub(crate) const MARKER: &str = ".nvram-reset.pending";
const ARCHIVES: &str = ".nvram-resets";
const LIMIT: u64 = 2 * 1024 * 1024;
type Result<T> = std::result::Result<T, String>;
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct Node {
    dev: u64,
    ino: u64,
}
impl Node {
    fn at(path: &Path) -> Result<Self> {
        let m = fs::symlink_metadata(path).map_err(err)?;
        Ok(Self {
            dev: m.dev(),
            ino: m.ino(),
        })
    }
}
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct Fact {
    node: Node,
    size: u64,
    sha256: String,
}
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct Tree {
    node: Node,
    files: BTreeMap<String, Fact>,
}
#[derive(Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct Plan {
    schema: u32,
    nonce: DeviceId,
    profile: String,
    incarnation: String,
    projection: Value,
    old_device: DeviceId,
    new: CreationJournal,
    library: Node,
    bundle: Node,
    lease: Node,
    archive: Node,
    old: Option<Tree>,
    fresh: Tree,
    original_library_sha256: String,
}
#[derive(Debug, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct ResetResult {
    pub nonce: String,
    pub old_device: String,
    pub new_device: String,
    pub archive: PathBuf,
}
fn err(e: impl std::fmt::Display) -> String {
    e.to_string()
}
fn hash(bytes: &[u8]) -> String {
    format!("{:x}", Sha256::digest(bytes))
}
fn absent(path: &Path) -> Result<bool> {
    match fs::symlink_metadata(path) {
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(true),
        Err(e) => Err(err(e)),
        Ok(_) => Ok(false),
    }
}
fn dir(path: &Path) -> Result<File> {
    OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_NOFOLLOW | libc::O_DIRECTORY | libc::O_CLOEXEC)
        .open(path)
        .map_err(err)
}
fn read(path: &Path, links: u64) -> Result<Vec<u8>> {
    let file = OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK | libc::O_CLOEXEC)
        .open(path)
        .map_err(err)?;
    let m = file.metadata().map_err(err)?;
    if !m.is_file() || m.nlink() != links || m.len() > LIMIT {
        return Err(format!(
            "Unsafe or oversized reset record: {}",
            path.display()
        ));
    }
    let mut bytes = Vec::new();
    file.take(LIMIT + 1).read_to_end(&mut bytes).map_err(err)?;
    if bytes.len() as u64 != m.len() {
        return Err("Reset record changed during read".into());
    }
    Ok(bytes)
}
fn sync(path: &Path) -> Result<()> {
    step("directory_sync")?;
    dir(path)?.sync_all().map_err(err)?;
    step("directory_sync_done")
}
fn write(path: &Path, bytes: &[u8]) -> Result<()> {
    step("file_open")?;
    let mut f = OpenOptions::new()
        .write(true)
        .create_new(true)
        .mode(0o600)
        .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC)
        .open(path)
        .map_err(err)?;
    step("file_open_done")?;
    step("file_write")?;
    f.write_all(bytes).map_err(err)?;
    step("file_write_done")?;
    step("file_sync")?;
    f.sync_all().map_err(err)?;
    step("file_sync_done")
}
fn recognized(name: &str) -> bool {
    matches!(
        name,
        "identity.json"
            | "creation.json"
            | "creation.intent.v1"
            | "creation-committed.json"
            | "owner.lock"
            | "state.v1"
            | "previous.v1"
    )
}
fn tree(path: &Path, flush: bool) -> Result<Tree> {
    let held = dir(path)?;
    let mut files = BTreeMap::new();
    for e in fs::read_dir(path).map_err(err)? {
        let e = e.map_err(err)?;
        let name = e
            .file_name()
            .into_string()
            .map_err(|_| "Non-UTF8 reset entry")?;
        // Unknown pending histories have their own recovery owner. Reset can
        // preserve damaged/missing ordinary records but cannot guess that history.
        if !recognized(&name) || files.len() >= 7 {
            return Err("Unknown NVRAM history; reset preserved refusal".into());
        }
        let bytes = read(&e.path(), 1)?;
        if flush {
            OpenOptions::new()
                .read(true)
                .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK)
                .open(e.path())
                .map_err(err)?
                .sync_all()
                .map_err(err)?;
        }
        files.insert(
            name,
            Fact {
                node: Node::at(&e.path())?,
                size: bytes.len() as u64,
                sha256: hash(&bytes),
            },
        );
    }
    let node = Node::at(path)?;
    let m = held.metadata().map_err(err)?;
    if node
        != (Node {
            dev: m.dev(),
            ino: m.ino(),
        })
    {
        return Err("Reset directory changed".into());
    }
    if flush {
        held.sync_all().map_err(err)?;
    }
    Ok(Tree { node, files })
}
fn projection(profile: &vm::VmProfile) -> Result<Value> {
    let mut value = serde_json::to_value(profile).map_err(err)?;
    for key in [
        "native_nvram_device",
        "name",
        "description",
        "created_at",
        "last_booted",
        "last_modified",
    ] {
        value
            .as_object_mut()
            .ok_or("Invalid reset profile")?
            .remove(key);
    }
    Ok(value)
}
fn other_barriers(bundle: &Path) -> Result<()> {
    for name in [
        native::FULL_STATE_MARKER,
        ".profile-migration.pending",
        ".nvram-recovery.pending",
        ".nvram-recovery.archive-id",
    ] {
        if !absent(&bundle.join(name))? {
            return Err(format!(
                "Unsettled {name}; reset cannot replace another transaction"
            ));
        }
    }
    Ok(())
}
fn lock_old(path: &Path) -> Result<Option<File>> {
    let path = path.join("owner.lock");
    if absent(&path)? {
        return Ok(None);
    }
    let f = OpenOptions::new()
        .read(true)
        .write(true)
        .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK | libc::O_CLOEXEC)
        .open(&path)
        .map_err(err)?;
    let m = f.metadata().map_err(err)?;
    if !m.is_file() || m.nlink() != 1 {
        return Err("Unsafe old Store lock".into());
    }
    if unsafe { libc::flock(f.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } != 0 {
        return Err("NVRAM Store is in use".into());
    }
    Ok(Some(f)) // close only: no unlock of a copied OFD.
}
fn check_node(path: &Path, expected: &Node) -> Result<()> {
    if &Node::at(path)? != expected {
        return Err(format!("Reset identity changed: {}", path.display()));
    }
    Ok(())
}
fn profile_check(plan: &Plan, snapshot: &library::Snapshot<vm::VmProfile>) -> Result<()> {
    let p = snapshot
        .iter()
        .find(|p| p.id == plan.profile)
        .ok_or("Reset profile was removed")?;
    if snapshot.incarnation(&plan.profile) != Some(plan.incarnation.as_str())
        || projection(p)? != plan.projection
    {
        return Err("Reset profile incarnation or storage selection changed".into());
    }
    if p.native_nvram_device.as_deref() != Some(plan.old_device.as_str())
        && p.native_nvram_device.as_deref() != Some(plan.new.identity.id.as_str())
    {
        return Err("Reset binding is neither recorded old nor new identity".into());
    }
    vm::require_profile_references_local(p)
}

/// Called only by explicit Reset/Resume. Normal consumers never invoke recovery.
pub fn start(id: &str) -> Result<ResetResult> {
    let bundle = vm::vm_dir_for(id);
    // Checking only leaf records does not reject a symlink at the bundle root.
    // Refuse before even creating a lease/archive through that redirected path.
    let _bundle = dir(&bundle)?;
    let lease = vm::lock_storage(id)?;
    let library_dir = bundle.parent().ok_or("No Mac library")?;
    let library_file = dir(library_dir)?;
    let publication = library::lock_anchored_publication::<vm::VmProfile>(library_file.as_raw_fd())
        .map_err(err)?;
    let snapshot = publication.snapshot();
    let profile = snapshot
        .iter()
        .find(|p| p.id == id)
        .ok_or("Mac not found")?;
    if !snapshot.has_stable_incarnations() {
        return Err("Save the library before Reset PRAM".into());
    }
    if let Some(reason) = vm::profile_native_nvram_unavailable_reason(profile) {
        return Err(format!("Reset PRAM unavailable: {reason}"));
    }
    let old_device = DeviceId::parse(
        profile
            .native_nvram_device
            .as_deref()
            .ok_or("This Mac has no native PRAM device")?,
    )?;
    native::require_settled_bundle(&bundle, "reset PRAM")?;
    let old_path = bundle.join(native::STATE_DIR);
    let _store = if absent(&old_path)? {
        None
    } else {
        Some(lock_old(&old_path)?)
    };
    let old = if absent(&old_path)? {
        None
    } else {
        Some(tree(&old_path, true)?)
    };
    let nonce = DeviceId::random().map_err(err)?;
    let archives = bundle.join(ARCHIVES);
    if absent(&archives)? {
        fs::create_dir(&archives).map_err(err)?;
        sync(&bundle)?;
    }
    let _archives = dir(&archives)?;
    let archive = archives.join(nonce.as_str());
    fs::create_dir(&archive).map_err(err)?;
    sync(&archives)?;
    let fresh = archive.join("fresh");
    fs::create_dir(&fresh).map_err(err)?;
    let journal = native::fresh_journal(native::CONTEXT_DIGEST).map_err(err)?;
    native::write_creation_records(&fresh, &journal).map_err(err)?;
    let original = snapshot
        .original_bytes()
        .ok_or("Missing original library")?;
    if original.len() as u64 > LIMIT {
        return Err("Library exceeds reset archive inspection limit".into());
    }
    write(&archive.join("old.library.json"), original)?;
    let plan = Plan {
        schema: 1,
        nonce,
        profile: id.into(),
        incarnation: snapshot
            .incarnation(id)
            .ok_or("No profile incarnation")?
            .into(),
        projection: projection(profile)?,
        old_device,
        new: journal,
        library: Node::at(library_dir)?,
        bundle: Node::at(&bundle)?,
        lease: Node::at(&bundle.join(".storage.lock"))?,
        archive: Node::at(&archive)?,
        old,
        fresh: tree(&fresh, true)?,
        original_library_sha256: hash(original),
    };
    let bytes = serde_json::to_vec(&plan).map_err(err)?;
    write(&archive.join("plan.json"), &bytes)?;
    write(&archive.join("barrier"), &bytes)?;
    write(
        &archive.join("completion.expected"),
        hash(&bytes).as_bytes(),
    )?;
    sync(&archive)?;
    lease.owns_bundle(&bundle).map_err(err)?;
    if plan.old
        != if absent(&old_path)? {
            None
        } else {
            Some(tree(&old_path, false)?)
        }
    {
        return Err("Old NVRAM changed before reset barrier".into());
    }
    step("barrier_link")?;
    // link is no-overwrite and atomic: a crash cannot expose a partial plan.
    fs::hard_link(archive.join("barrier"), bundle.join(MARKER)).map_err(err)?;
    step("barrier_link_done")?;
    sync(&bundle)?;
    drop(publication);
    drop(_store); // Bundle lease continuously excludes every cooperative engine.
    finish(&bundle, &archive, &plan, &bytes, &lease)
}

/// Read-only selection for an explicit user retry. Absence never initializes a
/// device; only start(), after confirmation and custody, authorizes replacement.
pub fn pending_nonce(id: &str) -> Result<Option<String>> {
    let bundle = vm::vm_dir_for(id);
    let _bundle = dir(&bundle)?;
    let path = bundle.join(MARKER);
    if absent(&path)? {
        return Ok(None);
    }
    let plan: Plan = serde_json::from_slice(&read(&path, 2)?).map_err(err)?;
    if plan.schema != 1 || plan.profile != id {
        return Err("Foreign interrupted PRAM reset".into());
    }
    Ok(Some(plan.nonce.as_str().into()))
}

pub fn resume(id: &str, nonce: &str) -> Result<ResetResult> {
    DeviceId::parse(nonce)?;
    let bundle = vm::vm_dir_for(id);
    let _bundle = dir(&bundle)?;
    other_barriers(&bundle)?;
    let lease = TransitionLease::acquire(&bundle).map_err(err)?;
    other_barriers(&bundle)?;
    let archive = bundle.join(ARCHIVES).join(nonce);
    let bytes = read(&archive.join("plan.json"), 1)?;
    let plan: Plan = serde_json::from_slice(&bytes).map_err(err)?;
    if serde_json::to_vec(&plan).map_err(err)? != bytes
        || plan.schema != 1
        || plan.profile != id
        || plan.nonce.as_str() != nonce
    {
        return Err("Unknown or foreign reset plan".into());
    }
    native::encode_intent(&plan.new)?;
    finish(&bundle, &archive, &plan, &bytes, &lease)
}
fn finish(
    bundle: &Path,
    archive: &Path,
    plan: &Plan,
    bytes: &[u8],
    lease: &TransitionLease,
) -> Result<ResetResult> {
    let library_dir = bundle.parent().ok_or("Missing reset library")?;
    let library_file = dir(library_dir)?;
    // Only settle the manifest attempt cryptographically derived from THIS plan.
    // An unrelated library pending transaction remains a refusal, never cleanup.
    let pending = !absent(&library_dir.join(library::PENDING_NAME))?;
    validate(bundle, archive, plan, bytes, lease)?;
    if pending {
        library::settle_transition_anchored(library_file.as_raw_fd(), plan.nonce.as_str())
            .map_err(err)?;
    }
    let mut publication =
        library::lock_anchored_publication::<vm::VmProfile>(library_file.as_raw_fd())
            .map_err(err)?;
    profile_check(plan, publication.snapshot())?;
    let active = bundle.join(native::STATE_DIR);
    let old = archive.join("native");
    let fresh = archive.join("fresh");
    let marked = !absent(&bundle.join(MARKER))?;
    if !marked {
        // Completion can be retried after the final unlink/sync. A later guest
        // may have changed new Store bytes: historical completion never restores
        // staged bytes or rolls back an active device.
        if read(&archive.join("completion"), 2)? != hash(bytes).as_bytes()
            || publication
                .snapshot()
                .iter()
                .find(|p| p.id == plan.profile)
                .and_then(|p| p.native_nvram_device.as_deref())
                != Some(plan.new.identity.id.as_str())
        {
            return Err("Missing reset barrier is not completed reset".into());
        }
        sync(bundle)?;
        return Ok(result(plan, archive));
    }
    let _store = if !absent(&old)? {
        lock_old(&old)?
    } else if plan.old.is_some() {
        lock_old(&active)?
    } else {
        None
    };
    if let Some(expected) = &plan.old {
        if absent(&old)? {
            if tree(&active, false)? != *expected {
                return Err("Old NVRAM changed; reset evidence preserved".into());
            }
            step("archive_rename")?;
            fs::rename(&active, &old).map_err(err)?;
            step("archive_rename_done")?;
        }
        if tree(&old, false)? != *expected {
            return Err("Archived NVRAM differs from reset source".into());
        }
    } else if !absent(&old)? {
        return Err("Unexpected old namespace in missing-source reset".into());
    }
    sync(archive)?;
    sync(bundle)?;
    if !absent(&fresh)? {
        if tree(&fresh, false)? != plan.fresh || !absent(&active)? {
            return Err("Fresh reset selection is ambiguous".into());
        }
        step("select_rename")?;
        fs::rename(&fresh, &active).map_err(err)?;
        step("select_rename_done")?;
    }
    if tree(&active, false)? != plan.fresh {
        return Err("Selected reset metadata changed before settlement".into());
    }
    sync(archive)?;
    sync(bundle)?;
    validate(bundle, archive, plan, bytes, lease)?;
    let target = publication
        .snapshot_mut()
        .iter_mut()
        .find(|p| p.id == plan.profile)
        .ok_or("Reset profile disappeared")?;
    target.native_nvram_device = Some(plan.new.identity.id.as_str().into());
    step("manifest_commit")?;
    publication
        .commit_for_transition(plan.nonce.as_str())
        .map_err(err)?;
    step("manifest_commit_done")?;
    let actual = publication.recheck().map_err(err)?;
    profile_check(plan, &actual)?;
    if actual
        .iter()
        .find(|p| p.id == plan.profile)
        .and_then(|p| p.native_nvram_device.as_deref())
        != Some(plan.new.identity.id.as_str())
    {
        return Err("Reset binding was not published".into());
    }
    validate(bundle, archive, plan, bytes, lease)?;
    if absent(&archive.join("completion"))? {
        step("completion_link")?;
        fs::hard_link(
            archive.join("completion.expected"),
            archive.join("completion"),
        )
        .map_err(err)?;
        step("completion_link_done")?;
    }
    if read(&archive.join("completion"), 2)? != hash(bytes).as_bytes() {
        return Err("Reset completion changed".into());
    }
    sync(archive)?;
    validate(bundle, archive, plan, bytes, lease)?;
    step("barrier_unlink")?;
    fs::remove_file(bundle.join(MARKER)).map_err(err)?;
    step("barrier_unlink_done")?;
    sync(bundle)?;
    Ok(result(plan, archive))
}
fn validate(
    bundle: &Path,
    archive: &Path,
    plan: &Plan,
    bytes: &[u8],
    lease: &TransitionLease,
) -> Result<()> {
    lease.owns_bundle(bundle).map_err(err)?;
    let _bundle = dir(bundle)?;
    other_barriers(bundle)?;
    check_node(bundle, &plan.bundle)?;
    check_node(bundle.parent().ok_or("No library")?, &plan.library)?;
    check_node(&bundle.join(".storage.lock"), &plan.lease)?;
    let _a = dir(archive)?;
    for entry in fs::read_dir(archive).map_err(err)? {
        let entry = entry.map_err(err)?;
        if !matches!(
            entry.file_name().to_str(),
            Some(
                "plan.json"
                    | "barrier"
                    | "completion.expected"
                    | "old.library.json"
                    | "native"
                    | "fresh"
                    | "completion"
            )
        ) {
            return Err("Unknown reset archive entry; preserved refusal".into());
        }
    }
    let _parent = dir(archive.parent().ok_or("No archive parent")?)?;
    check_node(archive, &plan.archive)?;
    if read(&archive.join("plan.json"), 1)? != bytes
        || hash(&read(&archive.join("old.library.json"), 1)?) != plan.original_library_sha256
    {
        return Err("Reset plan or preserved library bytes changed".into());
    }
    if !absent(&bundle.join(MARKER))? {
        if read(&bundle.join(MARKER), 2)? != bytes
            || Node::at(&bundle.join(MARKER))? != Node::at(&archive.join("barrier"))?
        {
            return Err("Reset barrier does not belong to this plan".into());
        }
    }
    if let Some(expected) = &plan.old {
        let old = archive.join("native");
        if !absent(&old)? && tree(&old, false)? != *expected {
            return Err("Archived reset bytes changed".into());
        }
    }
    Ok(())
}
fn result(plan: &Plan, archive: &Path) -> ResetResult {
    ResetResult {
        nonce: plan.nonce.as_str().into(),
        old_device: plan.old_device.as_str().into(),
        new_device: plan.new.identity.id.as_str().into(),
        archive: archive.into(),
    }
}
#[cfg(any(test, feature = "test-support"))]
thread_local! { static FAULT: std::cell::RefCell<(Option<usize>, bool, Vec<String>)> = const { std::cell::RefCell::new((None, false, Vec::new())) }; }
fn step(name: &str) -> Result<()> {
    #[cfg(any(test, feature = "test-support"))]
    return FAULT.with(|cell| {
        let mut f = cell.borrow_mut();
        let i = f.2.len();
        f.2.push(name.into());
        if f.0 == Some(i) {
            if f.1 {
                unsafe { libc::_exit(97) }
            }
            return Err(format!("Injected reset seam {i}:{name}"));
        }
        Ok(())
    });
    #[cfg(not(any(test, feature = "test-support")))]
    {
        let _ = name;
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::process::Command;
    use std::sync::atomic::{AtomicU64, Ordering};
    use std::sync::OnceLock;
    static NEXT: AtomicU64 = AtomicU64::new(0);
    fn producer() -> &'static Path {
        static EXE: OnceLock<PathBuf> = OnceLock::new();
        EXE.get_or_init(|| {
            let source = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../SheepShaver/src");
            let out =
                std::env::temp_dir().join(format!("nvram-reset-producer-{}", std::process::id()));
            let mut command = Command::new("c++");
            command
                .args(["-std=c++17", "-pthread", "-I"])
                .arg(source.join("include"));
            for file in [
                "machine/nvram_full_state_fixture.cpp",
                "Unix/nvram_recovery_owner.cpp",
                "Unix/nvram_launch_owner.cpp",
                "Unix/nvram_store_unix.cpp",
                "Unix/nvram_durable_flash.cpp",
                "machine/nvram_image.cpp",
                "machine/nvram_micron_flash.cpp",
                "machine/nvram_firmware_format.cpp",
                "machine/nvram_firmware_transaction.cpp",
            ] {
                command.arg(source.join(file));
            }
            let output = command.arg("-o").arg(&out).output().unwrap();
            assert!(
                output.status.success(),
                "{}",
                String::from_utf8_lossy(&output.stderr)
            );
            out
        })
    }
    struct Fixture {
        root: PathBuf,
        bundle: PathBuf,
    }
    impl Fixture {
        fn new() -> Self {
            let root = std::env::temp_dir().join(format!(
                "nvram-reset-{}-{}",
                std::process::id(),
                NEXT.fetch_add(1, Ordering::Relaxed)
            ));
            fs::create_dir(&root).unwrap();
            let root = root.canonicalize().unwrap();
            let bundle = root.join("fixture.sheepvm");
            fs::create_dir(&bundle).unwrap();
            fs::write(bundle.join("system.dsk"), b"synthetic disk unchanged").unwrap();
            fs::write(bundle.join("exchange.dsk"), b"synthetic exchange unchanged").unwrap();
            fs::write(bundle.join("prefs"), b"machine newworld\n").unwrap();
            fs::write(bundle.join(".sheepshaver_nvram"), b"legacy unchanged").unwrap();
            let lease = TransitionLease::acquire(&bundle).unwrap();
            let pending = lease
                .begin_new_device(&bundle, native::CONTEXT_DIGEST)
                .unwrap();
            drop(lease);
            assert!(Command::new(producer())
                .arg(&bundle)
                .arg("seed")
                .status()
                .unwrap()
                .success());
            let raw = serde_json::json!({"id":"fixture.sheepvm","name":"Reset fixture","rom_path":"","ram_mb":256,"disk_paths":[bundle.join("system.dsk")],"cd_path":"","screen":"win/640/480","machine_target":"newworld","os_target":"macos922","storage_topology":"native-separate-v1","system_disk":bundle.join("system.dsk"),"exchange_disk":bundle.join("exchange.dsk"),"native_nvram_device":pending.identity.id.as_str(),"media_rom":{"path":"synthetic","family":"v02.28","asset":"rom-newworld-922","sha256":"0".repeat(64),"md5":"0".repeat(32),"source_path":"synthetic","source_size":0,"source_mtime_ns":0,"filesystem":"hfs","catalog_path":"System Folder:Mac OS ROM"},"future_field":{"retain":true}});
            let manifest = root.join("vms.json");
            fs::write(&manifest, serde_json::to_vec(&vec![raw]).unwrap()).unwrap();
            library::commit(
                &library::load::<vm::VmProfile>(&manifest).unwrap(),
                true,
                None,
            )
            .unwrap();
            Self { root, bundle }
        }
        fn pending(&self) -> Option<String> {
            if absent(&self.bundle.join(MARKER)).unwrap() {
                return None;
            }
            let plan: Plan =
                serde_json::from_slice(&read(&self.bundle.join(MARKER), 2).unwrap()).unwrap();
            Some(plan.nonce.as_str().into())
        }
        fn run(&self, f: impl FnOnce()) {
            vm::test_with_library_root(&self.root, f);
        }
        fn check(&self, old: &Tree, result: &ResetResult) {
            assert_eq!(&tree(&result.archive.join("native"), false).unwrap(), old);
            assert_ne!(result.old_device, result.new_device);
            let p = vm::get_profile("fixture.sheepvm").unwrap();
            assert_eq!(
                p.native_nvram_device.as_deref(),
                Some(result.new_device.as_str())
            );
            let launch = native::admit_launch(&self.bundle, p.native_nvram_device.as_deref())
                .unwrap()
                .unwrap();
            assert!(launch.create_transaction.is_some());
            assert!(absent(&self.bundle.join("nvram-state/state.v1")).unwrap());
            assert_eq!(
                fs::read(self.bundle.join("system.dsk")).unwrap(),
                b"synthetic disk unchanged"
            );
            assert_eq!(
                fs::read(self.bundle.join("prefs")).unwrap(),
                b"machine newworld\n"
            );
            assert_eq!(
                fs::read(self.bundle.join(".sheepshaver_nvram")).unwrap(),
                b"legacy unchanged"
            );
            let snapshot = library::load::<vm::VmProfile>(&self.root.join("vms.json")).unwrap();
            assert_eq!(
                snapshot.raw_record("fixture.sheepvm").unwrap()["future_field"],
                serde_json::json!({"retain":true})
            );
            assert!(absent(&self.bundle.join(MARKER)).unwrap());
        }
    }
    impl Drop for Fixture {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.root);
        }
    }
    fn configure(at: Option<usize>, crash: bool) {
        FAULT.with(|f| *f.borrow_mut() = (at, crash, Vec::new()));
    }
    #[test]
    fn reset_preserves_old_bytes_and_recovers_every_fault_seam() {
        library::test_run_isolated_fork_control("nvram_reset::tests::matrix_isolated_worker");
    }
    #[test]
    #[ignore = "self-exec isolated close-only lease matrix"]
    fn matrix_isolated_worker() {
        let baseline = Fixture::new();
        baseline.run(|| {
            configure(None, false);
            let old = tree(&baseline.bundle.join(native::STATE_DIR), false).unwrap();
            let result = start("fixture.sheepvm").unwrap();
            baseline.check(&old, &result);
            resume("fixture.sheepvm", &result.nonce).unwrap();
        });
        let stages = FAULT.with(|f| f.borrow().2.clone());
        // The baseline includes completion-resume sync; restrict fault injection
        // to the first start's effects (the final two are the resumed final sync).
        let stages = &stages[..stages.len() - 2];
        assert!(stages.iter().any(|s| s == "barrier_link_done"));
        assert!(stages.iter().any(|s| s == "select_rename_done"));
        assert!(stages.iter().any(|s| s == "manifest_commit_done"));
        for (at, stage) in stages.iter().enumerate() {
            for crash in [false, true] {
                let fixture = Fixture::new();
                let old = tree(&fixture.bundle.join(native::STATE_DIR), false).unwrap();
                if crash {
                    let output = Command::new(std::env::current_exe().unwrap())
                        .args([
                            "--ignored",
                            "--exact",
                            "nvram_reset::tests::crash_worker",
                            "--nocapture",
                            "--test-threads=1",
                        ])
                        .env("NS_RESET_TEST_ROOT", &fixture.root)
                        .env("NS_RESET_TEST_SEAM", at.to_string())
                        .output()
                        .unwrap();
                    assert_eq!(
                        output.status.code(),
                        Some(97),
                        "seam {at}:{stage}: {}",
                        String::from_utf8_lossy(&output.stderr)
                    );
                } else {
                    fixture.run(|| {
                        configure(Some(at), false);
                        assert!(start("fixture.sheepvm").is_err(), "seam {at}:{stage}");
                    });
                }
                fixture.run(|| {
                    configure(None, false);
                    if let Some(nonce) = fixture.pending() {
                        assert!(native::admit_profile_launch(
                            &fixture.bundle,
                            Some("0".repeat(32).as_str()),
                            true
                        )
                        .is_err());
                        let result = resume("fixture.sheepvm", &nonce)
                            .unwrap_or_else(|e| panic!("seam {at}:{stage} crash={crash}: {e}"));
                        fixture.check(&old, &result);
                    } else {
                        // Before publication the active generation is untouched;
                        // after unlink completion is durable and the binding new.
                        let active = tree(&fixture.bundle.join(native::STATE_DIR), false).unwrap();
                        if active != old {
                            let p = vm::get_profile("fixture.sheepvm").unwrap();
                            let archives = fs::read_dir(fixture.bundle.join(ARCHIVES)).unwrap();
                            let mut completed = false;
                            for archive in archives {
                                let archive = archive.unwrap().path();
                                if !absent(&archive.join("completion")).unwrap() {
                                    let plan: Plan = serde_json::from_slice(
                                        &read(&archive.join("plan.json"), 1).unwrap(),
                                    )
                                    .unwrap();
                                    assert_eq!(
                                        p.native_nvram_device.as_deref(),
                                        Some(plan.new.identity.id.as_str())
                                    );
                                    let result =
                                        resume("fixture.sheepvm", plan.nonce.as_str()).unwrap();
                                    fixture.check(&old, &result);
                                    completed = true;
                                }
                            }
                            assert!(completed, "unmarked half-state {at}:{stage}");
                        }
                    }
                });
            }
        }
        println!(
            "RESET-MATRIX: {} seams x error/crash; exact resume or unchanged prebarrier",
            stages.len()
        );
        library::test_fork_control_complete();
    }
    #[test]
    #[ignore = "crash-only child of isolated matrix"]
    fn crash_worker() {
        let root = PathBuf::from(std::env::var("NS_RESET_TEST_ROOT").unwrap());
        let at = std::env::var("NS_RESET_TEST_SEAM")
            .unwrap()
            .parse()
            .unwrap();
        vm::test_with_library_root(&root, || {
            if std::env::var_os("NS_RESET_TEST_MANIFEST").is_some() {
                configure(None, false);
                library::test_effects(Some(at), true, || start("fixture.sheepvm"))
                    .0
                    .unwrap();
            } else {
                configure(Some(at), true);
                start("fixture.sheepvm").unwrap();
            }
        });
        panic!("crash seam not reached");
    }
    #[test]
    fn nested_manifest_interruptions_preserve_reset_custody() {
        library::test_run_isolated_fork_control(
            "nvram_reset::tests::manifest_matrix_isolated_worker",
        );
    }
    #[test]
    #[ignore = "self-exec nested manifest publication matrix"]
    fn manifest_matrix_isolated_worker() {
        let baseline = Fixture::new();
        let mut stages = Vec::new();
        baseline.run(|| {
            configure(None, false);
            let (result, trace, _) =
                library::test_effects(None, false, || start("fixture.sheepvm"));
            result.unwrap();
            stages = trace;
        });
        assert!(stages.iter().any(|s| s == "rename_done:vms.json"));
        assert!(stages
            .iter()
            .any(|s| s == "write_prefix_done:.library-commit.pending"));
        let mut resumed = 0;
        let mut refused = 0;
        for (at, stage) in stages.iter().enumerate() {
            for crash in [false, true] {
                let fixture = Fixture::new();
                let old = tree(&fixture.bundle.join(native::STATE_DIR), false).unwrap();
                if crash {
                    let out = Command::new(std::env::current_exe().unwrap())
                        .args([
                            "--ignored",
                            "--exact",
                            "nvram_reset::tests::crash_worker",
                            "--nocapture",
                            "--test-threads=1",
                        ])
                        .env("NS_RESET_TEST_ROOT", &fixture.root)
                        .env("NS_RESET_TEST_SEAM", at.to_string())
                        .env("NS_RESET_TEST_MANIFEST", "1")
                        .output()
                        .unwrap();
                    assert_eq!(
                        out.status.code(),
                        Some(97),
                        "{at}:{stage}: {}",
                        String::from_utf8_lossy(&out.stderr)
                    );
                } else {
                    fixture.run(|| {
                        configure(None, false);
                        let (result, _, hit) =
                            library::test_effects(Some(at), false, || start("fixture.sheepvm"));
                        assert!(hit && result.is_err(), "{at}:{stage}");
                    });
                }
                fixture.run(|| {
                    configure(None, false);
                    let nonce = fixture
                        .pending()
                        .expect("nested failure must retain reset barrier");
                    let archive = fixture.bundle.join(ARCHIVES).join(&nonce);
                    assert_eq!(tree(&archive.join("native"), false).unwrap(), old);
                    match resume("fixture.sheepvm", &nonce) {
                        Ok(result) => {
                            fixture.check(&old, &result);
                            resumed += 1;
                        }
                        Err(_) => {
                            // The existing library protocol can retain a torn
                            // marker, original, or completion. Never infer a
                            // repair: exact old bytes and the reset barrier stay.
                            assert_eq!(tree(&archive.join("native"), false).unwrap(), old);
                            assert!(fixture.pending().is_some());
                            assert!(native::admit_launch(&fixture.bundle, Some(&"0".repeat(32)))
                                .is_err());
                            assert_eq!(
                                fs::read(fixture.bundle.join("system.dsk")).unwrap(),
                                b"synthetic disk unchanged"
                            );
                            refused += 1;
                        }
                    }
                });
            }
        }
        assert!(resumed > 0 && refused > 0);
        println!("RESET-NESTED-MANIFEST: {} seams x error/crash; resumed={resumed} preserved-refusal={refused}", stages.len());
        library::test_fork_control_complete();
    }
    #[test]
    fn reset_resume_refuses_substitution_and_preserves_disjoint_metadata() {
        library::test_run_isolated_fork_control("nvram_reset::tests::tamper_isolated_worker");
    }
    #[test]
    #[ignore = "self-exec reset substitution controls"]
    fn tamper_isolated_worker() {
        let baseline = Fixture::new();
        baseline.run(|| {
            configure(None, false);
            start("fixture.sheepvm").unwrap();
        });
        let seam = FAULT.with(|f| {
            f.borrow()
                .2
                .iter()
                .position(|s| s == "select_rename_done")
                .unwrap()
        });
        for change in [
            "old-bytes",
            "plan-bytes",
            "lease-inode",
            "foreign-marker",
            "storage-binding",
            "cosmetic",
        ] {
            let fixture = Fixture::new();
            fixture.run(|| {
                configure(Some(seam), false);
                assert!(start("fixture.sheepvm").is_err());
                configure(None, false);
                let nonce = fixture.pending().unwrap();
                let archive = fixture.bundle.join(ARCHIVES).join(&nonce);
                let old = tree(&archive.join("native"), false).unwrap();
                match change {
                    "old-bytes" => {
                        fs::write(archive.join("native/state.v1"), b"changed after archive")
                            .unwrap()
                    }
                    "plan-bytes" => {
                        let mut bytes = fs::read(archive.join("plan.json")).unwrap();
                        bytes.push(b' ');
                        fs::write(archive.join("plan.json"), bytes).unwrap();
                    }
                    "lease-inode" => {
                        fs::rename(
                            fixture.bundle.join(".storage.lock"),
                            fixture.bundle.join(".old-storage-lock"),
                        )
                        .unwrap();
                        File::create(fixture.bundle.join(".storage.lock")).unwrap();
                    }
                    "foreign-marker" => fs::write(
                        fixture.bundle.join(".nvram-recovery.pending"),
                        b"other owner",
                    )
                    .unwrap(),
                    _ => {
                        let file = File::open(&fixture.root).unwrap();
                        let mut publication =
                            library::lock_anchored_publication::<vm::VmProfile>(file.as_raw_fd())
                                .unwrap();
                        if change == "cosmetic" {
                            publication.snapshot_mut()[0].name = "Concurrent name".into();
                        } else {
                            publication.snapshot_mut()[0].native_nvram_device =
                                Some("0".repeat(32));
                        }
                        publication.commit().unwrap();
                    }
                }
                if change == "cosmetic" {
                    let result = resume("fixture.sheepvm", &nonce).unwrap();
                    fixture.check(&old, &result);
                    assert_eq!(
                        vm::get_profile("fixture.sheepvm").unwrap().name,
                        "Concurrent name"
                    );
                    // A later real engine checkpoint survives a historical resume.
                    assert!(Command::new(producer())
                        .arg(&fixture.bundle)
                        .arg("seed")
                        .status()
                        .unwrap()
                        .success());
                    assert!(Command::new(producer())
                        .arg(&fixture.bundle)
                        .arg("advance")
                        .status()
                        .unwrap()
                        .success());
                    let state = fs::read(fixture.bundle.join("nvram-state/state.v1")).unwrap();
                    resume("fixture.sheepvm", &nonce).unwrap();
                    assert_eq!(
                        fs::read(fixture.bundle.join("nvram-state/state.v1")).unwrap(),
                        state
                    );
                    // Another explicit reset is allowed, but the earlier operation
                    // is historical and can no longer clear/replace its selection.
                    let next = start("fixture.sheepvm").unwrap();
                    assert_ne!(next.new_device, result.new_device);
                    assert!(resume("fixture.sheepvm", &nonce).is_err());
                    assert_eq!(
                        vm::get_profile("fixture.sheepvm")
                            .unwrap()
                            .native_nvram_device
                            .as_deref(),
                        Some(next.new_device.as_str())
                    );
                } else {
                    assert!(resume("fixture.sheepvm", &nonce).is_err(), "{change}");
                    assert!(!absent(&fixture.bundle.join(MARKER)).unwrap());
                    assert_eq!(
                        fs::read(fixture.bundle.join("system.dsk")).unwrap(),
                        b"synthetic disk unchanged"
                    );
                }
            });
        }
        library::test_fork_control_complete();
    }
    #[test]
    fn damaged_missing_conflict_and_unsafe_reset_inputs() {
        library::test_run_isolated_fork_control("nvram_reset::tests::damage_isolated_worker");
    }
    #[test]
    #[ignore = "self-exec isolated reset input controls"]
    fn damage_isolated_worker() {
        for damage in [
            "missing-current",
            "damaged-current",
            "foreign-identity",
            "missing-namespace",
        ] {
            let fixture = Fixture::new();
            fixture.run(|| {
                configure(None, false);
                let path = fixture.bundle.join(native::STATE_DIR);
                match damage {
                    "missing-current" => fs::remove_file(path.join("state.v1")).unwrap(),
                    "damaged-current" => fs::write(path.join("state.v1"), b"bad checksum").unwrap(),
                    "foreign-identity" => {
                        fs::write(path.join("identity.json"), b"wrong device").unwrap()
                    }
                    _ => fs::remove_dir_all(&path).unwrap(),
                }
                let old = if absent(&path).unwrap() {
                    None
                } else {
                    Some(tree(&path, false).unwrap())
                };
                let result = start("fixture.sheepvm").unwrap();
                if let Some(old) = old {
                    fixture.check(&old, &result);
                } else {
                    assert!(absent(&result.archive.join("native")).unwrap());
                }
                // Actual engine builds genesis; no Rust-authored Store/receipt.
                assert!(Command::new(producer())
                    .arg(&fixture.bundle)
                    .arg("seed")
                    .status()
                    .unwrap()
                    .success());
                assert!(
                    native::admit_launch(&fixture.bundle, Some(&result.new_device))
                        .unwrap()
                        .unwrap()
                        .create_transaction
                        .is_none()
                );
            });
        }
        for unsafe_name in [
            "unknown",
            "symlink",
            "fifo",
            "hardlink",
            "busy-store",
            "bundle-symlink",
            "busy-bundle",
            "wrong-nonce",
            "barrier",
        ] {
            let fixture = Fixture::new();
            fixture.run(|| {
                configure(None, false);
                let path = fixture.bundle.join(native::STATE_DIR);
                let mut held = None;
                let mut lease = None;
                match unsafe_name {
                    "unknown" => fs::write(path.join("unknown"), b"retain").unwrap(),
                    "symlink" => {
                        fs::remove_file(path.join("state.v1")).unwrap();
                        std::os::unix::fs::symlink("missing", path.join("state.v1")).unwrap();
                    }
                    "fifo" => {
                        fs::remove_file(path.join("state.v1")).unwrap();
                        let c = std::ffi::CString::new(path.join("state.v1").to_str().unwrap())
                            .unwrap();
                        assert_eq!(unsafe { libc::mkfifo(c.as_ptr(), 0o600) }, 0);
                    }
                    "hardlink" => {
                        fs::hard_link(path.join("state.v1"), fixture.root.join("alias")).unwrap()
                    }
                    "busy-store" => held = lock_old(&path).unwrap(),
                    "bundle-symlink" => {
                        let moved = fixture.root.join("moved.sheepvm");
                        fs::rename(&fixture.bundle, &moved).unwrap();
                        std::os::unix::fs::symlink(&moved, &fixture.bundle).unwrap();
                    }
                    "busy-bundle" => {
                        lease = Some(TransitionLease::acquire(&fixture.bundle).unwrap())
                    }
                    "wrong-nonce" => {
                        assert!(resume("fixture.sheepvm", &"0".repeat(32)).is_err());
                        return;
                    }
                    _ => {
                        fs::write(fixture.bundle.join(native::FULL_STATE_MARKER), b"other").unwrap()
                    }
                }
                let rejected = start("fixture.sheepvm");
                if unsafe_name == "bundle-symlink" {
                    println!(
                        "RESET-BUNDLE-SYMLINK: {rejected:?}; archive_present={}",
                        fixture.bundle.join(ARCHIVES).exists()
                    );
                    assert!(
                        !fixture.bundle.join(ARCHIVES).exists(),
                        "bundle symlink must refuse before archive creation"
                    );
                    assert!(pending_nonce("fixture.sheepvm").is_err());
                    assert!(resume("fixture.sheepvm", &"0".repeat(32)).is_err());
                }
                assert!(rejected.is_err(), "{unsafe_name}");
                assert!(absent(&fixture.bundle.join(MARKER)).unwrap());
                drop((held, lease));
            });
        }
        library::test_fork_control_complete();
    }
}
