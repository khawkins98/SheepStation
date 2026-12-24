//! Fixed, private topology bridge for the native full-state owner. There is no
//! Tauri command or caller-authored role list: every capture reads the real
//! anchored manifest. Native custody must precede capture and outlive release.
use crate::{manifest_store, vm::VmProfile};
use serde_json::Value;
use std::collections::{BTreeMap, HashMap};
use std::ffi::{CStr, CString};
use std::fs::File;
use std::io::Read;
use std::os::fd::{AsRawFd, FromRawFd};
use std::os::unix::fs::MetadataExt;
use std::path::{Component, Path};
use std::sync::{
    atomic::{AtomicU64, Ordering},
    Mutex, OnceLock,
};

#[derive(PartialEq, Eq)]
struct Role {
    name: CString,
    path: CString,
    writable: bool,
}
struct Capture {
    id: String,
    publication: Option<(u64, manifest_store::AnchoredPublication<VmProfile>)>,
    _snapshot: manifest_store::Snapshot<VmProfile>,
    _bundle: File,
    _library: File,
    incarnation: String,
    storage: BTreeMap<String, Value>,
    roles: Vec<Role>,
}
// Integer handles are looked up before dereferencing. A stale/cross-owner handle
// cannot become a Rust pointer; release removes the only owning entry exactly once.
static CAPTURES: OnceLock<Mutex<HashMap<u64, Capture>>> = OnceLock::new();
static NEXT: AtomicU64 = AtomicU64::new(1);
fn captures() -> &'static Mutex<HashMap<u64, Capture>> {
    CAPTURES.get_or_init(|| Mutex::new(HashMap::new()))
}
fn guarded(f: impl FnOnce() -> Result<(), String>) -> i32 {
    match std::panic::catch_unwind(std::panic::AssertUnwindSafe(f)) {
        Ok(Ok(())) => 0,
        _ => 1,
    }
}
fn storage(raw: &Value) -> Result<BTreeMap<String, Value>, String> {
    let mut result: BTreeMap<_, _> = raw
        .as_object()
        .ok_or("profile object missing")?
        .iter()
        .map(|(k, v)| (k.clone(), v.clone()))
        .collect();
    // These fields cannot redirect storage. Everything else, including unknown
    // raw keys and missing-vs-null distinctions, participates in revalidation.
    for cosmetic in [
        "name",
        "description",
        "created_at",
        "last_booted",
        "last_modified",
    ] {
        result.remove(cosmetic);
    }
    if let Some(Value::Array(volumes)) = result.get_mut("writable_volumes") {
        // Session-only volumes are ephemeral and must never enter a full-state backup.
        volumes.retain(|entry| {
            entry.get("session_only").and_then(Value::as_bool) != Some(true)
        });
    }
    Ok(result)
}
fn local_component(root: &Path, path: &str) -> Result<CString, String> {
    let relative = Path::new(path)
        .strip_prefix(root)
        .map_err(|_| "external mutable media")?;
    if relative.as_os_str().is_empty()
        || relative
            .components()
            .any(|c| !matches!(c, Component::Normal(_)))
    {
        return Err("non-canonical media component".into());
    }
    CString::new(relative.to_str().ok_or("non-UTF8 media")?).map_err(|e| e.to_string())
}
fn descriptor_path(fd: i32) -> Result<std::path::PathBuf, String> {
    #[cfg(target_os = "macos")]
    {
        let mut bytes = [0i8; libc::PATH_MAX as usize];
        if unsafe { libc::fcntl(fd, libc::F_GETPATH, bytes.as_mut_ptr()) } != 0 {
            return Err(std::io::Error::last_os_error().to_string());
        }
        Ok(Path::new(
            unsafe { CStr::from_ptr(bytes.as_ptr()) }
                .to_str()
                .map_err(|e| e.to_string())?,
        )
        .to_path_buf())
    }
    #[cfg(not(target_os = "macos"))]
    {
        std::fs::read_link(format!("/proc/self/fd/{fd}")).map_err(|e| e.to_string())
    }
}
fn validate_storage_keys(raw: &Value, profile: &VmProfile) -> Result<(), String> {
    let typed = serde_json::to_value(profile).map_err(|e| e.to_string())?;
    for key in raw.as_object().ok_or("profile object missing")?.keys() {
        if typed.get(key).is_none()
            && ![
                "system_disk_import",
                "exchange_disk_import",
                "system_disk_format",
                "system_disk_bytes",
                "storage_topology",
                "installer_media",
                "system_disk",
                "runtime_optical_media",
                "exchange_disk",
                "exchange_disk_kind",
                "writable_volumes",
                "media_rom",
                "disk_paths",
                "shared_disk_warning",
            ]
            .contains(&key.as_str())
            && ["storage", "disk", "volume", "nvram", "media", "handover"]
                .iter()
                .any(|part| key.contains(part))
        {
            // Unknown cosmetic keys survive CAS; unknown storage keys cannot
            // silently omit an additional mutable role from an archive.
            return Err(format!("unsupported storage field {key}"));
        }
    }
    Ok(())
}
fn derive_roles(profile: &VmProfile, root: &Path) -> Result<Vec<Role>, String> {
    if !profile.is_native_separate_newworld()
        || profile.active_boot_partition.is_some()
        || profile.installer_partition.is_some()
        || profile.installed_partition.is_some()
    {
        return Err("unsupported full-state topology".into());
    }
    let system = profile.system_disk.as_ref().ok_or("system disk missing")?;
    if profile.disk_paths != vec![system.clone()] {
        return Err("unmodelled disk attachment".into());
    }
    let mut roles = Vec::new();
    let mut seen = std::collections::BTreeSet::new();
    let mut add = |name: String, path: &str, writable: bool| -> Result<(), String> {
        let path = if writable {
            local_component(&root, path)?
        } else {
            CString::new(path).map_err(|e| e.to_string())?
        };
        if writable && !seen.insert(path.as_bytes().to_vec()) {
            return Err("aliased media roles".into());
        }
        roles.push(Role {
            name: CString::new(name).map_err(|e| e.to_string())?,
            path,
            writable,
        });
        Ok(())
    };
    add("system".into(), system, true)?;
    add(
        "prefs".into(),
        root.join("prefs").to_str().ok_or("prefs path")?,
        true,
    )?;
    if let Some(sound) = &profile.startup_sound {
        add(
            "startup-sound".into(),
            root.join(sound).to_str().ok_or("sound path")?,
            true,
        )?;
    }
    if let Some(path) = &profile.exchange_disk {
        add("exchange".into(), path, true)?;
    }
    for (index, volume) in profile
        .writable_volumes
        .iter()
        .filter(|volume| !volume.session_only)
        .enumerate()
    {
        if !matches!(volume.kind.as_str(), "work-disk" | "library" | "local")
            || volume.handover_dir.is_some()
            || volume.retained_handover_dir.is_some()
            || volume.retained_baseline_sha256.is_some()
            || volume.host_ownership_uncertain
        {
            return Err("unsupported volume ownership".into());
        }
        // A detached volume still contains VM state and must be included.
        add(format!("volume-{index}"), &volume.path, !volume.read_only)?;
    }
    for (name, path) in [
        ("installer", profile.installer_media.as_ref()),
        ("runtime-optical", profile.runtime_optical_media.as_ref()),
    ] {
        if let Some(path) = path {
            add(name.into(), path, false)?;
        }
    }
    if !profile.cd_path.is_empty() {
        add("cd".into(), &profile.cd_path, false)?;
    }
    if !profile.rom_path.is_empty() {
        add("rom".into(), &profile.rom_path, false)?;
    }
    if let Some(path) = &profile.rom_override {
        if !path.is_empty() {
            add("rom-override".into(), path, false)?;
        }
    }
    Ok(roles)
}
// Read-only dependencies must not be files another profile is allowed to
// mutate. Bundle custody is per profile; an inode lock does not constrain
// legacy host HFS tools operating under a different profile's bundle lease.
// This screens the actual snapshot; native descriptor custody still validates
// every selected file independently and remains the publication authority.
fn validate_other_profile_media(
    roles: &[Role],
    root: &Path,
    library_root: &Path,
    id: &str,
    profiles: &[VmProfile],
) -> Result<(), String> {
    for role in roles {
        let path = Path::new(role.path.to_str().map_err(|e| e.to_string())?);
        let path = if role.writable {
            root.join(path)
        } else {
            path.to_path_buf()
        };
        let selected = std::fs::metadata(&path).map_err(|e| e.to_string())?;
        let resolved = path.canonicalize().map_err(|e| e.to_string())?;
        for other in profiles.iter().filter(|other| other.id != id) {
            let bundle = library_root.join(&other.id);
            let bundle = bundle.canonicalize().unwrap_or(bundle);
            if resolved.starts_with(&bundle) {
                return Err("full-state dependency belongs to another profile bundle".into());
            }
            let mut mutable = Vec::new();
            if other.machine_target != "newworld" || other.has_persistent_newworld_disk() {
                mutable.extend(other.disk_paths.iter().map(String::as_str));
            }
            mutable.extend(other.system_disk.as_deref());
            mutable.extend(other.exchange_disk.as_deref());
            // read_only controls guest presentation, not a later host handover.
            // Host HFS operations can write these records under the other lease.
            mutable.extend(other.writable_volumes.iter().map(|v| v.path.as_str()));
            for alias in mutable {
                if let Ok(metadata) = std::fs::metadata(alias) {
                    if metadata.dev() == selected.dev() && metadata.ino() == selected.ino() {
                        return Err("full-state media is writable through another profile".into());
                    }
                }
            }
        }
    }
    Ok(())
}

fn validate_prefs_text(text: &str) -> Result<(), String> {
    let prefs = crate::prefs::PrefsFile::parse(text);
    let extfs: Vec<_> = prefs.entries.iter().filter(|e| e.key == "extfs").collect();
    if extfs.is_empty()
        || extfs.iter().any(|e| e.value != "false")
        || prefs
            .entries
            .iter()
            .any(|e| e.key == "extfs_root" && !e.value.trim().is_empty())
        || prefs.entries.iter().any(|e| {
            matches!(e.key.as_str(), "disk" | "floppy" | "scsi" | "ata" | "cdrom")
                && !e.value.is_empty()
        })
    {
        return Err("unmodelled prefs storage or host folder".into());
    }
    Ok(())
}
fn capture(library: i32, id: &str, dev: u64, ino: u64) -> Result<Capture, String> {
    capture_using(library, id, dev, ino, false)
}
fn capture_using(
    library: i32,
    id: &str,
    dev: u64,
    ino: u64,
    inspect_pending: bool,
) -> Result<Capture, String> {
    let duplicate = unsafe { libc::fcntl(library, libc::F_DUPFD_CLOEXEC, 3) };
    if duplicate < 0 {
        return Err(std::io::Error::last_os_error().to_string());
    }
    let library_anchor = unsafe { File::from_raw_fd(duplicate) };
    if !library_anchor
        .metadata()
        .map_err(|e| e.to_string())?
        .is_dir()
    {
        return Err("library directory required".into());
    }
    let component = CString::new(id).map_err(|e| e.to_string())?;
    if id.is_empty() || id == "." || id == ".." || id.contains('/') || id.contains('\\') {
        return Err("invalid profile component".into());
    }
    let fd = unsafe {
        libc::openat(
            library,
            component.as_ptr(),
            libc::O_RDONLY | libc::O_DIRECTORY | libc::O_NOFOLLOW | libc::O_CLOEXEC,
        )
    };
    if fd < 0 {
        return Err(std::io::Error::last_os_error().to_string());
    }
    let bundle = unsafe { File::from_raw_fd(fd) };
    let metadata = bundle.metadata().map_err(|e| e.to_string())?;
    if metadata.dev() != dev || metadata.ino() != ino {
        return Err("bundle changed".into());
    }
    let snapshot = if inspect_pending {
        manifest_store::inspect_anchored::<VmProfile>(library)
    } else {
        manifest_store::load_anchored::<VmProfile>(library)
    }
    .map_err(|e| e.to_string())?;
    if !snapshot.has_stable_incarnations() {
        return Err("full-state ownership requires the settled schema-2 library".into());
    }
    let profile = snapshot
        .iter()
        .find(|p| p.id == id)
        .ok_or("profile missing")?;
    if !profile.is_native_separate_newworld()
        || profile.active_boot_partition.is_some()
        || profile.installer_partition.is_some()
        || profile.installed_partition.is_some()
    {
        return Err("unsupported full-state topology".into());
    }
    let system = profile.system_disk.as_ref().ok_or("system disk missing")?;
    if profile.disk_paths != vec![system.clone()] {
        return Err("unmodelled disk attachment".into());
    }
    let prefs_name = CString::new("prefs").unwrap();
    let prefs_fd = unsafe {
        libc::openat(
            bundle.as_raw_fd(),
            prefs_name.as_ptr(),
            libc::O_RDONLY | libc::O_NOFOLLOW | libc::O_NONBLOCK | libc::O_CLOEXEC,
        )
    };
    if prefs_fd < 0 {
        return Err("prefs missing or unavailable".into());
    }
    let mut prefs_file = unsafe { File::from_raw_fd(prefs_fd) };
    let prefs_metadata = prefs_file.metadata().map_err(|e| e.to_string())?;
    if !prefs_metadata.is_file()
        || prefs_metadata.nlink() != 1
        || prefs_metadata.len() > 1024 * 1024
    {
        return Err("unsupported prefs file".into());
    }
    let mut prefs_text = String::new();
    (&mut prefs_file)
        .take(1024 * 1024 + 1)
        .read_to_string(&mut prefs_text)
        .map_err(|e| e.to_string())?;
    if prefs_text.len() > 1024 * 1024 {
        return Err("prefs grew beyond read bound".into());
    }
    validate_prefs_text(&prefs_text)?;
    let raw = snapshot.raw_record(id).ok_or("raw profile missing")?;
    validate_storage_keys(raw, profile)?;
    let root = descriptor_path(bundle.as_raw_fd())?; // label conversion only; never reopened
    let roles = derive_roles(profile, &root)?;
    validate_other_profile_media(&roles, &root, &descriptor_path(library)?, id, &snapshot)?;
    let incarnation = snapshot
        .incarnation(id)
        .ok_or("incarnation missing")?
        .to_owned();
    let storage = storage(snapshot.raw_record(id).ok_or("raw profile missing")?)?;
    Ok(Capture {
        id: id.to_owned(),
        publication: None,
        _snapshot: snapshot,
        _bundle: bundle,
        _library: library_anchor,
        incarnation,
        storage,
        roles,
    })
}

// Symbols are fixed implementation details, not a callback registration surface.
// All pointers below originate in the linked native owner and are borrowed only
// during the call; role strings remain owned until that owner's capture release.
#[no_mangle]
unsafe extern "C" fn ns_full_state_capture_actual_profile(
    library: i32,
    id: *const libc::c_char,
    dev: u64,
    ino: u64,
    out: *mut u64,
) -> i32 {
    guarded(|| {
        if id.is_null() || out.is_null() {
            return Err("null bridge argument".into());
        }
        let id = CStr::from_ptr(id).to_str().map_err(|e| e.to_string())?;
        let captured = capture(library, id, dev, ino)?;
        let handle = NEXT
            .fetch_update(Ordering::Relaxed, Ordering::Relaxed, |n| n.checked_add(1))
            .map_err(|_| "capture handle exhausted")?;
        captures()
            .lock()
            .map_err(|_| "capture registry poisoned")?
            .insert(handle, captured);
        *out = handle;
        Ok(())
    })
}
#[no_mangle]
extern "C" fn ns_full_state_release_profile(handle: u64) -> i32 {
    guarded(|| {
        captures()
            .lock()
            .map_err(|_| "capture registry poisoned")?
            .remove(&handle)
            .map(|_| ())
            .ok_or("stale capture".into())
    })
}

#[no_mangle]
unsafe extern "C" fn ns_full_state_profile_role(
    handle: u64,
    index: usize,
    field: u32,
    output: *mut libc::c_char,
    capacity: usize,
    required: *mut usize,
    writable: *mut i32,
) -> i32 {
    guarded(|| {
        if required.is_null() || writable.is_null() {
            return Err("null role output".into());
        }
        let registry = captures().lock().map_err(|_| "capture registry poisoned")?;
        let capture = registry.get(&handle).ok_or("stale capture")?;
        let role = capture.roles.get(index).ok_or("role index")?;
        let bytes = match field {
            0 => role.name.as_bytes_with_nul(),
            1 => role.path.as_bytes_with_nul(),
            _ => return Err("role field".into()),
        };
        *required = bytes.len();
        *writable = i32::from(role.writable);
        if output.is_null() {
            return if capacity == 0 {
                Ok(())
            } else {
                Err("null role buffer".into())
            };
        }
        if capacity < bytes.len() {
            return Err("short role buffer".into());
        }
        std::ptr::copy_nonoverlapping(bytes.as_ptr(), output.cast(), bytes.len());
        Ok(())
    })
}
#[no_mangle]
unsafe extern "C" fn ns_full_state_profile_role_count(handle: u64, count: *mut usize) -> i32 {
    guarded(|| {
        if count.is_null() {
            return Err("null role count".into());
        }
        *count = captures()
            .lock()
            .map_err(|_| "capture registry poisoned")?
            .get(&handle)
            .ok_or("stale capture")?
            .roles
            .len();
        Ok(())
    })
}

extern "C" {
    fn ns_full_state_acquire(library: i32, id: *const libc::c_char, out: *mut u64) -> i32;
    fn ns_full_state_close(handle: u64) -> i32;
    fn ns_full_state_resume(
        library: i32,
        id: *const libc::c_char,
        out: *mut u64,
        visible: *mut i32,
    ) -> i32;
    fn ns_full_state_verify_archive(handle: u64, directory: i32) -> i32;
    fn ns_full_state_restore(handle: u64, directory: i32, visible: *mut i32) -> i32;
    fn ns_full_state_archive(
        handle: u64,
        output: *mut libc::c_char,
        capacity: usize,
        visible: *mut i32,
    ) -> i32;
}
// The constructor takes only an actual library directory and profile identifier.
// Neither serde nor callers can construct native custody from claimed role bytes.
#[derive(Debug)]
struct FullStateSession {
    handle: u64,
    #[cfg(any(test, feature = "test-support"))]
    fault: Option<Box<TestFault>>,
}
#[cfg(any(test, feature = "test-support"))]
#[derive(Debug)]
struct TestFault {
    target: Option<usize>,
    crash: bool,
    trace: Vec<String>,
    tamper: Option<(usize, std::path::PathBuf, std::path::PathBuf)>,
    tampered: Option<(std::path::PathBuf, Vec<u8>)>,
}
#[cfg(any(test, feature = "test-support"))]
unsafe extern "C" fn actual_restore_fault(
    stage: *const libc::c_char,
    context: *mut libc::c_void,
) -> i32 {
    let stage = CStr::from_ptr(stage).to_string_lossy();
    if !stage.starts_with("full_restore_") {
        return 0;
    }
    let control = &mut *context.cast::<TestFault>();
    let index = control.trace.len();
    control.trace.push(stage.into_owned());
    if let Some((target, bundle, source)) = &control.tamper {
        if *target == index {
            let archive = std::fs::read_dir(bundle.join(".full-state-archives"))
                .unwrap()
                .map(|entry| entry.unwrap().path())
                .find(|path| path != source)
                .unwrap();
            let path = archive.join("objects/media-0.bin");
            let bytes = std::fs::read(&path).unwrap();
            let mut changed = bytes.clone();
            changed[0] ^= 1;
            std::fs::write(&path, changed).unwrap();
            control.tampered = Some((path, bytes));
        }
    }
    if control.target == Some(index) {
        if control.crash {
            libc::_exit(86);
        }
        return libc::EIO;
    }
    0
}
impl FullStateSession {
    fn from_handle(handle: u64) -> Self {
        Self {
            handle,
            #[cfg(any(test, feature = "test-support"))]
            fault: None,
        }
    }
    #[cfg(any(test, feature = "test-support"))]
    fn acquire_fault(
        library: &File,
        id: &str,
        target: Option<usize>,
        crash: bool,
    ) -> Result<Self, String> {
        extern "C" {
            fn ns_full_state_acquire_fault(
                library: i32,
                id: *const libc::c_char,
                fault: unsafe extern "C" fn(*const libc::c_char, *mut libc::c_void) -> i32,
                context: *mut libc::c_void,
                out: *mut u64,
            ) -> i32;
        }
        let id = CString::new(id).unwrap();
        let mut handle = 0;
        let mut fault = Box::new(TestFault {
            target,
            crash,
            trace: Vec::new(),
            tamper: None,
            tampered: None,
        });
        let error = unsafe {
            ns_full_state_acquire_fault(
                library.as_raw_fd(),
                id.as_ptr(),
                actual_restore_fault,
                (&mut *fault as *mut TestFault).cast(),
                &mut handle,
            )
        };
        if error != 0 {
            return Err(format!("fault control acquisition refused {error}"));
        }
        Ok(Self {
            handle,
            fault: Some(fault),
        })
    }
    fn resume(library: &File, id: &str) -> Result<Self, String> {
        let id = CString::new(id).map_err(|e| e.to_string())?;
        let mut handle = 0;
        let mut visible = 0;
        let error = unsafe {
            ns_full_state_resume(library.as_raw_fd(), id.as_ptr(), &mut handle, &mut visible)
        };
        if error != 0 || handle == 0 {
            Err(format!(
                "Resume refused ({error}, visible={visible}); evidence retained"
            ))
        } else {
            Ok(Self::from_handle(handle))
        }
    }
    fn acquire(library: &File, id: &str) -> Result<Self, String> {
        let id = CString::new(id).map_err(|e| e.to_string())?;
        let mut handle = 0;
        let error = unsafe { ns_full_state_acquire(library.as_raw_fd(), id.as_ptr(), &mut handle) };
        if error != 0 {
            return Err(format!("Full-state custody refused ({error})"));
        }
        if handle == 0 {
            return Err("Native owner returned an invalid session".into());
        }
        Ok(Self::from_handle(handle))
    }
}
impl FullStateSession {
    fn restore(&mut self, directory: &File) -> Result<(), String> {
        let mut visible = 0;
        let error =
            unsafe { ns_full_state_restore(self.handle, directory.as_raw_fd(), &mut visible) };
        if error == 0 {
            Ok(())
        } else {
            Err(format!("Restore refused ({error}, visible={visible}); retained transition evidence requires explicit resume"))
        }
    }
    fn verify_archive(&mut self, directory: &File) -> Result<(), String> {
        let error = unsafe { ns_full_state_verify_archive(self.handle, directory.as_raw_fd()) };
        if error == 0 {
            Ok(())
        } else {
            Err(format!("Archive verification refused ({error})"))
        }
    }
    fn archive(&mut self) -> Result<String, String> {
        let mut component = [0i8; 33];
        let mut visible = 0;
        let error = unsafe {
            ns_full_state_archive(
                self.handle,
                component.as_mut_ptr(),
                component.len(),
                &mut visible,
            )
        };
        if error != 0 {
            return Err(format!(
                "Archive refused ({error}, visible={visible}); partial archives are retained"
            ));
        }
        unsafe { CStr::from_ptr(component.as_ptr()) }
            .to_str()
            .map(str::to_owned)
            .map_err(|e| e.to_string())
    }
}
impl Drop for FullStateSession {
    fn drop(&mut self) {
        unsafe {
            ns_full_state_close(self.handle);
        }
    }
}

#[cfg(test)]
mod tests {
    #[test]
    fn full_state_restores_the_hosted_opengl_choice_with_the_disk() {
        use serde_json::json;

        let hosted = json!({"hosted_opengl": true});
        let stock = json!({});
        assert_eq!(super::restored_config_fields(&stock, &hosted).unwrap()["hosted_opengl"], Some(json!(true)));
        assert_eq!(super::restored_config_fields(&hosted, &stock).unwrap()["hosted_opengl"], None);
    }

    use super::*;
    use std::io::{BufRead, BufReader, Write};
    use std::process::{Command, Stdio};
    fn producer() -> &'static std::path::PathBuf {
        static HELPER: OnceLock<std::path::PathBuf> = OnceLock::new();
        HELPER.get_or_init(|| {
            let source = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../SheepShaver/src");
            // OnceLock is process-local: the ordinary suite and self-exec
            // archive worker can compile concurrently. Each owns an exclusive
            // build directory so link/unlink cannot replace the other's live
            // producer (including the interval before its next exec).
            let stamp = std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos();
            let directory = std::env::current_exe().unwrap().parent().unwrap()
                .join(format!("full-state-fixture-{}-{stamp}", std::process::id()));
            std::fs::create_dir(&directory).unwrap();
            let output = directory.join("producer");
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
            let result = command.arg("-o").arg(&output).output().unwrap();
            assert!(
                result.status.success(),
                "producer {}: {}",
                output.display(),
                String::from_utf8_lossy(&result.stderr)
            );
            eprintln!("FULL-STATE-PRODUCER: pid={} path={}", std::process::id(), output.display());
            output
        })
    }
    struct ProcessFixture {
        root: std::path::PathBuf,
        bundle: std::path::PathBuf,
        archive: std::path::PathBuf,
    }
    impl ProcessFixture {
        fn new() -> Self {
            Self::with_genesis(false)
        }
        fn with_genesis(genesis: bool) -> Self {
            let stamp = std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap_or_default()
                .as_nanos();
            let root = std::env::temp_dir().join(format!(
                "full-state-process-{}-{}-{}",
                std::process::id(),
                stamp,
                NEXT.fetch_add(1, Ordering::Relaxed)
            ));
            std::fs::create_dir(&root).unwrap();
            let root = root.canonicalize().unwrap();
            let bundle = root.join("fixture.sheepvm");
            std::fs::create_dir(&bundle).unwrap();
            for (name, bytes) in [
                ("system.dsk", b"archived system".as_slice()),
                ("exchange.dsk", b"archived exchange".as_slice()),
                ("detached.dsk", b"archived detached".as_slice()),
                ("sound.wav", b"archived sound".as_slice()),
                ("prefs", b"machine newworld\nextfs false\n".as_slice()),
            ] {
                std::fs::write(bundle.join(name), bytes).unwrap();
            }
            let rom = root.join("rom");
            std::fs::write(&rom, b"immutable dependency").unwrap();
            let raw = serde_json::json!({"id":"fixture.sheepvm","name":"Fixture","rom_path":rom,"ram_mb":256,"disk_paths":[bundle.join("system.dsk")],"cd_path":"","screen":"win/640/480","machine_target":"newworld","storage_topology":"native-separate-v1","system_disk":bundle.join("system.dsk"),"exchange_disk":bundle.join("exchange.dsk"),"startup_sound":"sound.wav","startup_sound_name":"Fixture chime","writable_volumes":[{"path":bundle.join("detached.dsk"),"kind":"work-disk","label":"Detached","attach_at_start":false,"future_view":{"retained":"archived nested"}}],"system_disk_import":null,"future_cosmetic":{"retained":"archived"}});
            let manifest = root.join("vms.json");
            std::fs::write(&manifest, serde_json::to_vec(&vec![raw]).unwrap()).unwrap();
            manifest_store::commit(
                &manifest_store::load::<VmProfile>(&manifest).unwrap(),
                true,
                None,
            )
            .unwrap();
            let lease = crate::nvram_ownership::TransitionLease::acquire(&bundle).unwrap();
            lease
                .begin_new_device(&bundle, crate::nvram_ownership::CONTEXT_DIGEST)
                .unwrap();
            drop(lease);
            let seeded = Command::new(producer())
                .arg(&bundle)
                .arg("seed")
                .status()
                .unwrap();
            assert!(
                seeded.success(),
                "fixture seed failed ({seeded}) at {}",
                bundle.display()
            );
            if !genesis {
                assert!(Command::new(producer())
                    .arg(&bundle)
                    .arg("advance")
                    .status()
                    .unwrap()
                    .success());
            }
            let library = File::open(&root).unwrap();
            let mut owner = FullStateSession::acquire(&library, "fixture.sheepvm").unwrap();
            let nonce = owner.archive().unwrap();
            drop(owner);
            let archive = bundle.join(".full-state-archives").join(nonce);
            for name in ["system.dsk", "exchange.dsk", "detached.dsk", "sound.wav"] {
                std::fs::write(bundle.join(name), format!("new actual {name}")).unwrap();
            }
            std::fs::write(
                bundle.join("prefs"),
                "machine newworld\nextfs false\nramsize 536870912\n",
            )
            .unwrap();
            assert!(Command::new(producer())
                .arg(&bundle)
                .arg("advance")
                .status()
                .unwrap()
                .success());
            let mut snapshot = manifest_store::load::<VmProfile>(&manifest).unwrap();
            snapshot[0].screen = "win/800/600".into();
            snapshot
                .set_raw_field("fixture.sheepvm", "system_disk_import", None)
                .unwrap();
            snapshot
                .set_raw_field(
                    "fixture.sheepvm",
                    "future_cosmetic",
                    Some(serde_json::json!({"retained":"new unknown data"})),
                )
                .unwrap();
            let mut volumes =
                snapshot.raw_record("fixture.sheepvm").unwrap()["writable_volumes"].clone();
            volumes[0]["future_view"] = serde_json::json!({"retained":"new nested data"});
            snapshot
                .set_raw_field("fixture.sheepvm", "writable_volumes", Some(volumes))
                .unwrap();
            manifest_store::commit(&snapshot, false, None).unwrap();
            Self {
                root,
                bundle,
                archive,
            }
        }
        fn selected(&self) -> BTreeMap<String, Vec<u8>> {
            let mut files = BTreeMap::new();
            for name in [
                "system.dsk",
                "exchange.dsk",
                "detached.dsk",
                "sound.wav",
                "prefs",
            ] {
                files.insert(name.into(), std::fs::read(self.bundle.join(name)).unwrap());
            }
            for name in [
                "state.v1",
                "previous.v1",
                "creation.intent.v1",
                "creation.json",
                "identity.json",
                "creation-committed.json",
            ] {
                let path = self.bundle.join("nvram-state").join(name);
                if path.exists() {
                    files.insert(format!("native/{name}"), std::fs::read(path).unwrap());
                }
            }
            files
        }
        fn assert_restored(&self) {
            for (index, name) in [
                "system.dsk",
                "prefs",
                "sound.wav",
                "exchange.dsk",
                "detached.dsk",
            ]
            .iter()
            .enumerate()
            {
                assert_eq!(
                    std::fs::read(self.bundle.join(name)).unwrap(),
                    std::fs::read(self.archive.join(format!("objects/media-{index}.bin"))).unwrap()
                );
            }
            for name in [
                "state.v1",
                "previous.v1",
                "creation.intent.v1",
                "creation.json",
                "identity.json",
                "creation-committed.json",
            ] {
                let archived = self.archive.join("native").join(name);
                let selected = self.bundle.join("nvram-state").join(name);
                if archived.exists() {
                    assert_eq!(
                        std::fs::read(selected).unwrap(),
                        std::fs::read(archived).unwrap()
                    );
                } else {
                    assert!(!selected.exists());
                }
            }
            let snapshot = manifest_store::load::<VmProfile>(&self.root.join("vms.json")).unwrap();
            assert_eq!(snapshot[0].screen, "win/640/480");
            assert_eq!(snapshot[0].name, "Concurrent name");
            assert_eq!(
                snapshot
                    .raw_record("fixture.sheepvm")
                    .unwrap()
                    .get("system_disk_import"),
                Some(&Value::Null)
            );
            assert_eq!(
                snapshot.raw_record("fixture.sheepvm").unwrap()["future_cosmetic"]["retained"],
                "new unknown data"
            );
            assert_eq!(
                snapshot.raw_record("fixture.sheepvm").unwrap()["writable_volumes"][0]
                    ["future_view"]["retained"],
                "new nested data"
            );
        }
    }
    impl Drop for ProcessFixture {
        fn drop(&mut self) {
            if std::thread::panicking() {
                eprintln!("retained failed FullState fixture: {}", self.root.display());
            } else {
                let _ = std::fs::remove_dir_all(&self.root);
            }
        }
    }
    fn process_child(
        fixture: &ProcessFixture,
        action: &str,
        native: Option<usize>,
        cas: Option<usize>,
        crash: bool,
    ) -> std::process::Output {
        let mut command = Command::new(std::env::current_exe().unwrap());
        command
            .args([
                "--exact",
                "full_state::tests::full_state_process_child",
                "--ignored",
                "--nocapture",
            ])
            .env("NS_FULL_STATE_TEST_ROOT", &fixture.root)
            .env("NS_FULL_STATE_TEST_ARCHIVE", &fixture.archive)
            .env("NS_FULL_STATE_TEST_ACTION", action)
            .env("NS_FULL_STATE_TEST_CRASH", if crash { "1" } else { "0" });
        if let Some(index) = native {
            command.env("NS_FULL_STATE_TEST_NATIVE_INDEX", index.to_string());
        }
        if let Some(index) = cas {
            command.env("NS_FULL_STATE_TEST_CAS_INDEX", index.to_string());
        }
        command.output().unwrap()
    }
    #[test]
    #[ignore = "actual fresh-process full-state restore/resume entry point, invoked by owning matrix"]
    fn full_state_process_child() {
        let root = std::path::PathBuf::from(std::env::var_os("NS_FULL_STATE_TEST_ROOT").unwrap());
        let library = File::open(&root).unwrap();
        if std::env::var("NS_FULL_STATE_TEST_ACTION").unwrap() == "resume" {
            match FullStateSession::resume(&library, "fixture.sheepvm") {
                Ok(owner) => {
                    drop(owner);
                    println!("RESUME_OK");
                }
                Err(error) => println!("RESUME_REFUSED: {error}"),
            };
            return;
        }
        let native = std::env::var("NS_FULL_STATE_TEST_NATIVE_INDEX")
            .ok()
            .map(|v| v.parse::<usize>().unwrap());
        let cas = std::env::var("NS_FULL_STATE_TEST_CAS_INDEX")
            .ok()
            .map(|v| v.parse::<usize>().unwrap());
        let crash = std::env::var("NS_FULL_STATE_TEST_CRASH").unwrap() == "1";
        let mut owner =
            FullStateSession::acquire_fault(&library, "fixture.sheepvm", native, crash).unwrap();
        let mut rename = manifest_store::load::<VmProfile>(&root.join("vms.json")).unwrap();
        rename[0].name = "Concurrent name".into();
        manifest_store::commit(&rename, false, None).unwrap();
        let archive = File::open(std::env::var_os("NS_FULL_STATE_TEST_ARCHIVE").unwrap()).unwrap();
        let (result, _, hit) = manifest_store::test_effects(cas, crash, || owner.restore(&archive));
        assert!(
            result.is_err(),
            "requested effect did not interrupt restore"
        );
        assert!(
            hit || native.is_some_and(|index| owner.fault.as_ref().unwrap().trace.len() > index),
            "fault boundary was not reached"
        );
    }
    fn interrupt_fixture(fixture: &ProcessFixture, stage: &str) {
        static TRACE: OnceLock<Vec<String>> = OnceLock::new();
        let trace = TRACE.get_or_init(|| {
            let fixture = ProcessFixture::new();
            let library = File::open(&fixture.root).unwrap();
            let mut owner =
                FullStateSession::acquire_fault(&library, "fixture.sheepvm", None, false).unwrap();
            owner
                .restore(&File::open(&fixture.archive).unwrap())
                .unwrap();
            owner.fault.as_ref().unwrap().trace.clone()
        });
        let target = trace.iter().position(|value| value == stage).unwrap();
        let child = process_child(fixture, "restore", Some(target), None, false);
        assert!(
            child.status.success(),
            "{} {}",
            String::from_utf8_lossy(&child.stdout),
            String::from_utf8_lossy(&child.stderr)
        );
        assert!(fixture
            .bundle
            .join(crate::nvram_ownership::FULL_STATE_MARKER)
            .exists());
    }
    #[test]
    fn archive_handoff_releases_local_owner_before_verification() {
        manifest_store::test_run_isolated_fork_control(
            "full_state::tests::archive_handoff_fork_worker",
        );
    }
    #[test]
    #[ignore = "isolated actual archive producer/verifier fork control"]
    fn archive_handoff_fork_worker() {
        struct Control {
            bundle: std::path::PathBuf,
            original: std::path::PathBuf,
            published: Option<std::path::PathBuf>,
            child: Option<manifest_store::TestPausedForkChild>,
            live_contender_busy: bool,
            fail_release: bool,
        }
        unsafe extern "C" fn pause_archive(
            stage: *const libc::c_char,
            context: *mut libc::c_void,
        ) -> i32 {
            let control = &mut *context.cast::<Control>();
            if CStr::from_ptr(stage).to_bytes() == b"full_archive_lock_release"
                && control.fail_release
            {
                return libc::EIO;
            }
            if CStr::from_ptr(stage).to_bytes() != b"full_archive_manifest_published" {
                return 0;
            }
            let archive = std::fs::read_dir(control.bundle.join(".full-state-archives"))
                .unwrap()
                .map(|entry| entry.unwrap().path())
                .find(|path| path != &control.original)
                .unwrap();
            let contender = File::open(archive.join(".archive.lock")).unwrap();
            control.live_contender_busy =
                libc::flock(contender.as_raw_fd(), libc::LOCK_SH | libc::LOCK_NB) == -1
                    && std::io::Error::last_os_error().raw_os_error() == Some(libc::EWOULDBLOCK);
            control.published = Some(archive);
            // This callback runs in the ordinary parent, before producer close.
            // Only the helper's async-signal-safe pre_exec hook runs after fork.
            control.child = Some(manifest_store::test_pause_fork_child());
            0
        }
        extern "C" {
            fn ns_full_state_acquire_fault(
                library: i32,
                id: *const libc::c_char,
                fault: unsafe extern "C" fn(*const libc::c_char, *mut libc::c_void) -> i32,
                context: *mut libc::c_void,
                out: *mut u64,
            ) -> i32;
        }
        fn bytes_inventory(root: &Path) -> std::collections::BTreeMap<std::path::PathBuf, String> {
            use sha2::{Digest, Sha256};
            fn walk(
                root: &Path,
                path: &Path,
                out: &mut std::collections::BTreeMap<std::path::PathBuf, String>,
            ) {
                for entry in std::fs::read_dir(path).unwrap() {
                    let path = entry.unwrap().path();
                    if path.is_dir() {
                        walk(root, &path, out);
                    } else {
                        out.insert(
                            path.strip_prefix(root).unwrap().into(),
                            format!("{:x}", Sha256::digest(std::fs::read(&path).unwrap())),
                        );
                    }
                }
            }
            let mut result = std::collections::BTreeMap::new();
            walk(root, root, &mut result);
            result
        }
        for fail_release in [false, true] {
            let fixture = ProcessFixture::new();
            let library = File::open(&fixture.root).unwrap();
            let mut control = Control {
                bundle: fixture.bundle.clone(),
                original: fixture.archive.clone(),
                published: None,
                child: None,
                live_contender_busy: false,
                fail_release,
            };
            let id = CString::new("fixture.sheepvm").unwrap();
            let mut handle = 0;
            assert_eq!(
                unsafe {
                    ns_full_state_acquire_fault(
                        library.as_raw_fd(),
                        id.as_ptr(),
                        pause_archive,
                        (&mut control as *mut Control).cast(),
                        &mut handle,
                    )
                },
                0
            );
            let mut owner = FullStateSession::from_handle(handle);
            assert!(FullStateSession::acquire(&library, "fixture.sheepvm")
                .unwrap_err()
                .contains("(7)"));
            let result = owner.archive();
            if fail_release {
                assert!(
                    result.as_ref().unwrap_err().contains("(8, visible=1)"),
                    "{result:?}"
                );
            } else {
                assert!(result.is_ok(), "{result:?}");
            }
            assert!(
                control.live_contender_busy,
                "live exclusive archive producer did not exclude verifier"
            );
            let archive = control.published.as_ref().unwrap();
            let inventory = crate::nvram_ownership::PreparedPath::capture(archive).unwrap();
            let bytes = bytes_inventory(archive);
            let directory = File::open(archive).unwrap();
            owner.verify_archive(&directory).unwrap();
            assert!(inventory.unchanged());
            assert_eq!(bytes_inventory(archive), bytes);
            control.child.take().unwrap().finish();
            owner.verify_archive(&directory).unwrap();
            assert!(inventory.unchanged());
            assert_eq!(bytes_inventory(archive), bytes);
            println!("ARCHIVE-FORK: fail-release={fail_release} live-contender=busy producer={result:?} paused-verifier=verified after-exit=verified inventory-unchanged=true bytes={}", serde_json::to_string(&bytes).unwrap());
            println!("ARCHIVE-FORK-FIXTURE:{}", fixture.root.display());
            drop(owner);
            std::mem::forget(fixture); // Retain the exact measured archive for review.
        }
        let stamp = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap_or_default()
            .as_nanos();
        let directory = std::env::temp_dir().join(format!(
            "archive-guard-copy-{}-{stamp}",
            std::process::id()
        ));
        std::fs::create_dir(&directory).unwrap();
        let copied = Command::new(producer())
            .arg(&directory)
            .arg("archive-lock-copy-control")
            .output()
            .unwrap();
        assert!(
            copied.status.success()
                && String::from_utf8_lossy(&copied.stdout).contains("ARCHIVE-GUARD-COPY:"),
            "status={} stdout={} stderr={}",
            copied.status,
            String::from_utf8_lossy(&copied.stdout),
            String::from_utf8_lossy(&copied.stderr)
        );
        print!("{}", String::from_utf8_lossy(&copied.stdout));
        std::fs::remove_dir_all(directory).unwrap();
        manifest_store::test_fork_control_complete();
    }

    #[test]
    // Only these explicit close/reentry scenarios require a fresh process:
    // a transferable lease closes without LOCK_UN, so unrelated parallel test
    // Commands could otherwise retain its OFD before exec. Keep their original
    // bodies/assertions; this is not a rule for every fixture or future test.
    // The immediate closure preserves original early-return availability skips;
    // its completion token is emitted only after normal return, never on panic.
    fn full_state_tamper_resume_refuses_without_changing_evidence() {
        crate::manifest_store::test_run_isolated_fork_control(
            "full_state::tests::full_state_tamper_resume_refuses_without_changing_evidence_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn full_state_tamper_resume_refuses_without_changing_evidence_isolated_worker() {
        (|| {
        for mode in [
            "old-copy",
            "target-copy",
            "journal",
            "marker",
            "native-extra",
            "stage-extra",
            "selected-copy",
        ] {
            let fixture = ProcessFixture::new();
            interrupt_fixture(&fixture, "full_restore_install_begin");
            let transaction = std::fs::read_dir(fixture.bundle.join(".full-state-restores"))
                .unwrap()
                .next()
                .unwrap()
                .unwrap()
                .path();
            let old = std::fs::read_dir(fixture.bundle.join(".full-state-archives"))
                .unwrap()
                .map(|entry| entry.unwrap().path())
                .find(|path| path != &fixture.archive)
                .unwrap();
            let path = match mode {
                "old-copy" => old.join("objects/media-0.bin"),
                "target-copy" => transaction.join("target/objects/media-0.bin"),
                "journal" => transaction.join("journal.v1"),
                "marker" => fixture
                    .bundle
                    .join(crate::nvram_ownership::FULL_STATE_MARKER),
                "native-extra" => fixture.bundle.join("nvram-state/unknown-entry"),
                "stage-extra" => transaction.join("install/objects/extra"),
                _ => fixture.bundle.join("system.dsk"),
            };
            let original = std::fs::read(&path).ok();
            if let Some(bytes) = &original {
                let mut changed = bytes.clone();
                changed[0] ^= 1;
                std::fs::write(&path, changed).unwrap();
            } else {
                std::fs::write(&path, b"unknown evidence").unwrap();
            }
            let inventory = crate::nvram_ownership::PreparedPath::capture(&fixture.root).unwrap();
            let refused = process_child(&fixture, "resume", None, None, false);
            assert!(refused.status.success());
            assert!(
                String::from_utf8_lossy(&refused.stdout).contains("RESUME_REFUSED"),
                "{mode}: {}",
                String::from_utf8_lossy(&refused.stdout)
            );
            assert!(
                inventory.unchanged(),
                "tamper refusal changed {mode} evidence"
            );
            if let Some(bytes) = original {
                std::fs::write(&path, bytes).unwrap();
            } else {
                std::fs::remove_file(&path).unwrap();
            }
            let resumed = process_child(&fixture, "resume", None, None, false);
            assert!(resumed.status.success());
            assert!(
                String::from_utf8_lossy(&resumed.stdout).contains("RESUME_OK"),
                "{mode}: {}",
                String::from_utf8_lossy(&resumed.stdout)
            );
            fixture.assert_restored();
        }
        })();
        crate::manifest_store::test_fork_control_complete();
    }
    #[test]
    fn full_state_late_original_edit_refuses_before_native_install() {
        crate::manifest_store::test_run_isolated_fork_control(
            "full_state::tests::full_state_late_original_edit_refuses_before_native_install_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn full_state_late_original_edit_refuses_before_native_install_isolated_worker() {
        (|| {
        let fixture = ProcessFixture::new();
        let library = File::open(&fixture.root).unwrap();
        let mut tracing =
            FullStateSession::acquire_fault(&library, "fixture.sheepvm", None, false).unwrap();
        tracing
            .restore(&File::open(&fixture.archive).unwrap())
            .unwrap();
        let target = tracing
            .fault
            .as_ref()
            .unwrap()
            .trace
            .iter()
            .position(|stage| stage == "full_restore_native_previous")
            .unwrap();
        drop(tracing);
        drop(fixture);
        let fixture = ProcessFixture::new();
        let selected = fixture.selected();
        let library = File::open(&fixture.root).unwrap();
        let mut owner =
            FullStateSession::acquire_fault(&library, "fixture.sheepvm", None, false).unwrap();
        owner.fault.as_mut().unwrap().tamper =
            Some((target, fixture.bundle.clone(), fixture.archive.clone()));
        assert!(owner
            .restore(&File::open(&fixture.archive).unwrap())
            .is_err());
        let (path, original) = owner.fault.as_ref().unwrap().tampered.clone().unwrap();
        drop(owner);
        for name in ["state.v1", "previous.v1"] {
            assert_eq!(
                std::fs::read(fixture.bundle.join("nvram-state").join(name)).unwrap(),
                selected[&format!("native/{name}")]
            );
        }
        let inventory = crate::nvram_ownership::PreparedPath::capture(&fixture.root).unwrap();
        let refused = process_child(&fixture, "resume", None, None, false);
        assert!(refused.status.success());
        assert!(String::from_utf8_lossy(&refused.stdout).contains("RESUME_REFUSED"));
        assert!(inventory.unchanged());
        std::fs::write(path, original).unwrap();
        let resumed = process_child(&fixture, "resume", None, None, false);
        assert!(resumed.status.success());
        assert!(
            String::from_utf8_lossy(&resumed.stdout).contains("RESUME_OK"),
            "{}",
            String::from_utf8_lossy(&resumed.stdout)
        );
        })();
        crate::manifest_store::test_fork_control_complete();
    }
    #[test]
    fn full_state_unknown_nested_container_is_preserved_or_refused_before_effects() {
        crate::manifest_store::test_run_isolated_fork_control(
            "full_state::tests::full_state_unknown_nested_container_is_preserved_or_refused_before_effects_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn full_state_unknown_nested_container_is_preserved_or_refused_before_effects_isolated_worker() {
        (|| {
        let fixture = ProcessFixture::new();
        let manifest = fixture.root.join("vms.json");
        let mut snapshot = manifest_store::load::<VmProfile>(&manifest).unwrap();
        snapshot.set_raw_field("fixture.sheepvm","system_disk_import",Some(serde_json::json!({"source_path":"historical.dsk","source_sha256":"0".repeat(64),"logical_bytes":123,"allocated_bytes":123,"copy_method":"full","volume":"Fixture","imported_at":"fixture","future_view":{"retained":true}}))).unwrap();
        manifest_store::commit(&snapshot, false, None).unwrap();
        let library = File::open(&fixture.root).unwrap();
        let mut owner = FullStateSession::acquire(&library, "fixture.sheepvm").unwrap();
        let inventory = crate::nvram_ownership::PreparedPath::capture(&fixture.root).unwrap();
        assert!(owner
            .restore(&File::open(&fixture.archive).unwrap())
            .is_err());
        assert!(inventory.unchanged());
        assert!(!fixture
            .bundle
            .join(crate::nvram_ownership::FULL_STATE_MARKER)
            .exists());
        })();
        crate::manifest_store::test_fork_control_complete();
    }
    #[test]
    fn full_state_resume_cannot_settle_another_profiles_actual_cas() {
        crate::manifest_store::test_run_isolated_fork_control(
            "full_state::tests::full_state_resume_cannot_settle_another_profiles_actual_cas_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn full_state_resume_cannot_settle_another_profiles_actual_cas_isolated_worker() {
        (|| {
        let fixture = ProcessFixture::new();
        interrupt_fixture(&fixture, "full_restore_manifest_publish");
        let manifest = fixture.root.join("vms.json");
        let other_id = "other.sheepvm";
        let other_bundle = fixture.root.join(other_id);
        std::fs::create_dir(&other_bundle).unwrap();
        std::fs::write(
            other_bundle.join("prefs"),
            "machine oldworld\nextfs false\n",
        )
        .unwrap();
        let mut snapshot = manifest_store::load::<VmProfile>(&manifest).unwrap();
        let mut other = snapshot[0].clone();
        other.id = other_id.into();
        other.name = "Other".into();
        other.machine_target = "oldworld".into();
        other.storage_topology = None;
        other.system_disk = None;
        other.exchange_disk = None;
        other.startup_sound = None;
        other.writable_volumes.clear();
        other.disk_paths.clear();
        snapshot.push(other);
        manifest_store::commit(&snapshot, false, None).unwrap();
        let other_lease = crate::nvram_ownership::TransitionLease::acquire(&other_bundle).unwrap();
        let mut rename = manifest_store::load::<VmProfile>(&manifest).unwrap();
        rename.iter_mut().find(|p| p.id == other_id).unwrap().name = "Other concurrent name".into();
        let fault = |stage| {
            if matches!(stage, manifest_store::CommitStage::AfterRename) {
                Err(std::io::Error::other(
                    "actual unrelated publication interruption",
                ))
            } else {
                Ok(())
            }
        };
        assert!(manifest_store::commit(&rename, false, Some(&fault))
            .unwrap_err()
            .preserve_preparation());
        drop(other_lease);
        let inventory = crate::nvram_ownership::PreparedPath::capture(&fixture.root).unwrap();
        let refused = process_child(&fixture, "resume", None, None, false);
        assert!(refused.status.success());
        assert!(String::from_utf8_lossy(&refused.stdout).contains("RESUME_REFUSED"));
        assert!(inventory.unchanged());
        let pending: Value = serde_json::from_slice(
            &std::fs::read(fixture.root.join(".library-commit.pending")).unwrap(),
        )
        .unwrap();
        manifest_store::settle(&manifest, pending["nonce"].as_str().unwrap()).unwrap();
        let resumed = process_child(&fixture, "resume", None, None, false);
        assert!(resumed.status.success());
        assert!(
            String::from_utf8_lossy(&resumed.stdout).contains("RESUME_OK"),
            "{}",
            String::from_utf8_lossy(&resumed.stdout)
        );
        fixture.assert_restored();
        assert_eq!(
            manifest_store::load::<VmProfile>(&manifest)
                .unwrap()
                .iter()
                .find(|p| p.id == other_id)
                .unwrap()
                .name,
            "Other concurrent name"
        );
        })();
        crate::manifest_store::test_fork_control_complete();
    }
    #[test]
    fn full_state_genesis_previous_absence_is_truthful_in_both_directions() {
        crate::manifest_store::test_run_isolated_fork_control(
            "full_state::tests::full_state_genesis_previous_absence_is_truthful_in_both_directions_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn full_state_genesis_previous_absence_is_truthful_in_both_directions_isolated_worker() {
        (|| {
        let fixture = ProcessFixture::with_genesis(true);
        let library = File::open(&fixture.root).unwrap();
        let mut rename = manifest_store::load::<VmProfile>(&fixture.root.join("vms.json")).unwrap();
        rename[0].name = "Concurrent name".into();
        manifest_store::commit(&rename, false, None).unwrap();
        let mut owner = FullStateSession::acquire(&library, "fixture.sheepvm").unwrap();
        let advanced = owner.archive().unwrap();
        let advanced = fixture.bundle.join(".full-state-archives").join(advanced);
        owner
            .restore(&File::open(&fixture.archive).unwrap())
            .unwrap();
        drop(owner);
        fixture.assert_restored();
        assert!(!fixture.bundle.join("nvram-state/previous.v1").exists());
        let mut owner = FullStateSession::acquire(&library, "fixture.sheepvm").unwrap();
        owner.restore(&File::open(&advanced).unwrap()).unwrap();
        drop(owner);
        for name in ["state.v1", "previous.v1"] {
            assert_eq!(
                std::fs::read(fixture.bundle.join("nvram-state").join(name)).unwrap(),
                std::fs::read(advanced.join("native").join(name)).unwrap()
            );
        }
        assert!(Command::new(producer())
            .arg(&fixture.bundle)
            .arg("advance")
            .status()
            .unwrap()
            .success());
        })();
        crate::manifest_store::test_fork_control_complete();
    }
    #[test]
    fn full_state_actual_error_and_process_exit_matrix() {
        crate::manifest_store::test_run_isolated_fork_control(
            "full_state::tests::full_state_actual_error_and_process_exit_matrix_isolated_worker",
        );
    }
    #[test]
    #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
    fn full_state_actual_error_and_process_exit_matrix_isolated_worker() {
        (|| {
        let tracing = ProcessFixture::new();
        let library = File::open(&tracing.root).unwrap();
        let mut owner =
            FullStateSession::acquire_fault(&library, "fixture.sheepvm", None, false).unwrap();
        let mut rename = manifest_store::load::<VmProfile>(&tracing.root.join("vms.json")).unwrap();
        rename[0].name = "Concurrent name".into();
        manifest_store::commit(&rename, false, None).unwrap();
        let (result, cas_trace, _) = manifest_store::test_effects(None, false, || {
            owner.restore(&File::open(&tracing.archive).unwrap())
        });
        result.unwrap();
        let native_trace = owner.fault.as_ref().unwrap().trace.clone();
        drop(owner);
        tracing.assert_restored();
        drop(tracing);
        let mut settled = 0;
        let mut refused = 0;
        let mut before = 0;
        let mut fresh_resumed = 0;
        println!(
            "FULL-STATE-SEAMS: native={} CAS={}",
            native_trace.len(),
            cas_trace.len()
        );
        for (kind, trace) in [("native", native_trace), ("cas", cas_trace)] {
            for (index, stage) in trace.iter().enumerate() {
                for crash in [false, true] {
                    let fixture = ProcessFixture::new();
                    let selected = fixture.selected();
                    let child = process_child(
                        &fixture,
                        "restore",
                        (kind == "native").then_some(index),
                        (kind == "cas").then_some(index),
                        crash,
                    );
                    assert_eq!(
                        child.status.code(),
                        Some(if crash {
                            if kind == "native" {
                                86
                            } else {
                                97
                            }
                        } else {
                            0
                        }),
                        "{kind} {index} {stage} crash={crash}: {} {}",
                        String::from_utf8_lossy(&child.stdout),
                        String::from_utf8_lossy(&child.stderr)
                    );
                    let pending = fixture
                        .bundle
                        .join(crate::nvram_ownership::FULL_STATE_MARKER)
                        .symlink_metadata()
                        .is_ok();
                    if pending {
                        let library = File::open(&fixture.root).unwrap();
                        assert!(FullStateSession::acquire(&library, "fixture.sheepvm").is_err());
                        crate::vm::test_with_library_root(&fixture.root, || {
                            assert!(crate::vm::lock_storage("fixture.sheepvm").is_err());
                            assert!(crate::vm::test_lock_local_storage("fixture.sheepvm").is_err())
                        });
                        for mode in ["admit", "keep-current"] {
                            assert!(!Command::new(producer())
                                .arg(&fixture.bundle)
                                .arg(mode)
                                .status()
                                .unwrap()
                                .success());
                        }
                        let inventory =
                            crate::nvram_ownership::PreparedPath::capture(&fixture.root).unwrap();
                        let resume = process_child(&fixture, "resume", None, None, false);
                        assert!(
                            resume.status.success(),
                            "resume child {}",
                            String::from_utf8_lossy(&resume.stderr)
                        );
                        if String::from_utf8_lossy(&resume.stdout).contains("RESUME_OK") {
                            fixture.assert_restored();
                            settled += 1;
                            fresh_resumed += 1;
                        } else {
                            eprintln!(
                                "PRESERVED-REFUSAL: {kind}/{index}/{stage}/crash={crash}: {}",
                                String::from_utf8_lossy(&resume.stdout)
                            );
                            assert!(
                                inventory.unchanged(),
                                "refusal changed evidence: {kind}/{index}/{stage}/crash={crash}"
                            );
                            assert!(fixture
                                .bundle
                                .join(crate::nvram_ownership::FULL_STATE_MARKER)
                                .exists());
                            refused += 1;
                            continue;
                        }
                    } else if fixture.selected() == selected {
                        before += 1;
                    } else {
                        fixture.assert_restored();
                        settled += 1;
                    }
                    crate::vm::test_with_library_root(&fixture.root, || {
                        let lease = crate::vm::lock_storage("fixture.sheepvm").unwrap();
                        drop(lease);
                        crate::vm::test_lock_local_storage("fixture.sheepvm").unwrap().finish().unwrap();
                    });
                    for mode in ["admit", "inspect", "advance"] {
                        assert!(
                            Command::new(producer())
                                .arg(&fixture.bundle)
                                .arg(mode)
                                .status()
                                .unwrap()
                                .success(),
                            "post-settlement {mode}: {kind}/{index}/{stage}"
                        );
                    }
                }
            }
        }
        println!("FULL-STATE-MATRIX: settled={settled} fresh-resumed={fresh_resumed} preserved-refusal={refused} before-barrier={before}");
        assert!(fresh_resumed > 0 && before > 0);
        })();
        crate::manifest_store::test_fork_control_complete();
    }
    #[test]
    fn full_state_close_retains_actual_fork_custody() {
        manifest_store::test_run_isolated_fork_control(
            "full_state::tests::full_state_custody_fork_worker",
        );
    }
    #[test]
    #[ignore = "isolated actual FullState custody and paused-child control"]
    fn full_state_custody_fork_worker() {
        use std::os::unix::fs::MetadataExt;
        use sha2::{Digest, Sha256};
        fn inventory(root: &Path) -> BTreeMap<std::path::PathBuf, (u64, u64, String)> {
            fn walk(root: &Path, path: &Path, out: &mut BTreeMap<std::path::PathBuf, (u64, u64, String)>) {
                let meta = std::fs::symlink_metadata(path).unwrap();
                assert!(!meta.file_type().is_symlink());
                let digest = if meta.is_dir() { "directory".into() } else {
                    format!("{:x}", Sha256::digest(std::fs::read(path).unwrap()))
                };
                out.insert(path.strip_prefix(root).unwrap().into(), (meta.dev(), meta.ino(), digest));
                if meta.is_dir() {
                    for entry in std::fs::read_dir(path).unwrap() {
                        walk(root, &entry.unwrap().path(), out);
                    }
                }
            }
            let mut out = BTreeMap::new();
            walk(root, root, &mut out);
            out
        }
        let fixture = ProcessFixture::new();
        let library = File::open(&fixture.root).unwrap();
        let mut paths = vec![fixture.bundle.join(".storage.lock"),
            fixture.bundle.join("nvram-state/owner.lock"), fixture.root.join("rom")];
        for name in ["system.dsk", "exchange.dsk", "detached.dsk", "sound.wav", "prefs",
            "nvram-state/state.v1", "nvram-state/previous.v1",
            "nvram-state/creation.intent.v1", "nvram-state/identity.json",
            "nvram-state/creation.json", "nvram-state/creation-committed.json"] {
            paths.push(fixture.bundle.join(name));
        }
        // Separate opens, never duplicates of custody. Prove every contender
        // starts unlocked and release it before the actual factory is called.
        let probes: Vec<_> = paths.iter().map(|path| {
            let file = File::open(path).unwrap();
            let meta = file.metadata().unwrap();
            assert_eq!(unsafe { libc::flock(file.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) }, 0);
            assert_eq!(unsafe { libc::flock(file.as_raw_fd(), libc::LOCK_UN) }, 0);
            (path, file, meta.dev(), meta.ino())
        }).collect();
        let owner = FullStateSession::acquire(&library, "fixture.sheepvm").unwrap();
        let original = inventory(&fixture.root);
        let busy = || {
            for (path, file, dev, ino) in &probes {
                let named = std::fs::symlink_metadata(path).unwrap();
                assert_eq!((named.dev(), named.ino()), (*dev, *ino));
                assert_eq!(unsafe { libc::flock(file.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) }, -1);
                assert_eq!(std::io::Error::last_os_error().raw_os_error(), Some(libc::EWOULDBLOCK));
                println!("FULL-STATE-CUSTODY: busy path={} dev={dev} ino={ino}", path.display());
            }
        };
        busy();
        assert!(FullStateSession::acquire(&library, "fixture.sheepvm").unwrap_err().contains("(7)"));
        let child = manifest_store::test_pause_fork_child();
        // Native Store/media/bundle teardown is close-only. A child still
        // before exec retains actual OFDs after parent registry/session Drop.
        // This models that lifetime; it does not identify the old Linux child.
        drop(owner);
        busy();
        let marker = fixture.bundle.join(crate::nvram_ownership::FULL_STATE_MARKER);
        std::os::unix::fs::symlink("absent", &marker).unwrap();
        assert!(FullStateSession::acquire(&library, "fixture.sheepvm").is_err());
        std::fs::remove_file(marker).unwrap();
        let refusal = FullStateSession::acquire(&library, "fixture.sheepvm").unwrap_err();
        assert!(refusal.contains("(7)"), "{refusal}");
        assert_eq!(inventory(&fixture.root), original);
        let namespace = crate::nvram_ownership::PreparedPath::capture(&fixture.root).unwrap();
        child.finish();
        for (path, file, dev, ino) in &probes {
            let named = std::fs::symlink_metadata(path).unwrap();
            assert_eq!((named.dev(), named.ino()), (*dev, *ino));
            assert_eq!(unsafe { libc::flock(file.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) }, 0);
            // A successful probe is itself an owner. End it before the single
            // factory reacquisition so the control cannot manufacture Busy.
            assert_eq!(unsafe { libc::flock(file.as_raw_fd(), libc::LOCK_UN) }, 0);
            println!("FULL-STATE-CUSTODY: after-child-exit=acquired path={} dev={dev} ino={ino}", path.display());
        }
        let recovered = FullStateSession::acquire(&library, "fixture.sheepvm").unwrap();
        assert!(namespace.unchanged());
        assert_eq!(inventory(&fixture.root), original);
        drop(recovered);
        println!("FULL-STATE-CUSTODY: after-parent-close={refusal} after-marker-removal=busy after-child-exit=full-factory-acquired bytes-and-namespace-unchanged=true fixture={} inventory={}", fixture.root.display(), serde_json::to_string(&original).unwrap());
        std::mem::forget(fixture); // Retain measured inode/byte evidence.
        manifest_store::test_fork_control_complete();
    }
    #[test]
    fn independent_factory_cannot_enter_store_closed_launch_lease_window() {
        // This scenario requires immediate reacquisition after native owner
        // teardown. Other harness threads can fork-copy its close-only OFDs;
        // run only this long scenario after exec, without serializing the suite
        // or changing legitimate surviving Store/bundle/media custody.
        manifest_store::test_run_isolated_fork_control(
            "full_state::tests::independent_factory_boundary_worker",
        );
    }
    #[test]
    #[ignore = "isolated actual independent FullState factory boundary scenario"]
    fn independent_factory_boundary_worker() {
        let stamp = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap_or_default()
            .as_nanos();
        let root = std::env::temp_dir().join(format!(
            "full-state-boundary-{}-{}-{}",
            std::process::id(),
            stamp,
            NEXT.fetch_add(1, Ordering::Relaxed)
        ));
        std::fs::create_dir_all(&root).unwrap();
        let root = root.canonicalize().unwrap();
        let id = "fixture.sheepvm";
        let bundle = root.join(id);
        std::fs::create_dir(&bundle).unwrap();
        let system = bundle.join("system.dsk");
        std::fs::write(&system, b"real mutable disk fixture").unwrap();
        let exchange = bundle.join("exchange.dsk");
        std::fs::write(&exchange, b"asymmetric exchange media").unwrap();
        let rom = root.join("rom");
        std::fs::write(&rom, b"read-only host fixture").unwrap();
        std::fs::write(bundle.join("prefs"), b"machine newworld\nextfs false\n").unwrap();
        let raw = serde_json::json!({"id":id,"name":"Fixture","rom_path":rom,"ram_mb":256,"disk_paths":[system],"cd_path":"","screen":"win/640/480","machine_target":"newworld","storage_topology":"native-separate-v1","system_disk":system,"exchange_disk":exchange,"system_disk_import":null,"future_cosmetic":{"retained":true}});
        let _: VmProfile = serde_json::from_value(raw.clone()).unwrap();
        let manifest = root.join("vms.json");
        std::fs::write(&manifest, serde_json::to_vec(&vec![raw]).unwrap()).unwrap();
        let snapshot = manifest_store::load::<VmProfile>(&manifest).unwrap();
        manifest_store::commit(&snapshot, true, None).unwrap();
        let lease = crate::nvram_ownership::TransitionLease::acquire(&bundle).unwrap();
        lease
            .begin_new_device(&bundle, crate::nvram_ownership::CONTEXT_DIGEST)
            .unwrap();
        drop(lease);
        let seeded = Command::new(producer())
            .arg(&bundle)
            .arg("seed")
            .output()
            .unwrap();
        assert!(
            seeded.status.success(),
            "native producer {:?}",
            seeded.status
        );
        let library = File::open(&root).unwrap();
        let first = FullStateSession::acquire(&library, id).unwrap();
        assert!(FullStateSession::acquire(&library, id).is_err());
        drop(first);
        let mut holder = Command::new(producer())
            .arg(&bundle)
            .arg("hold-after-store-close")
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .spawn()
            .unwrap();
        let mut ready = String::new();
        BufReader::new(holder.stdout.take().unwrap())
            .read_line(&mut ready)
            .unwrap();
        assert_eq!(ready.trim(), "store-closed-lease-held");
        assert!(FullStateSession::acquire(&library, id)
            .unwrap_err()
            .contains("(7)"));
        holder
            .stdin
            .take()
            .unwrap()
            .write_all(b"release\n")
            .unwrap();
        assert!(holder.wait().unwrap().success());
        let mut after = FullStateSession::acquire(&library, id).unwrap();
        crate::vm::test_with_library_root(&root, || {
            assert!(crate::vm::lock_storage(id).is_err());
            assert!(crate::vm::test_lock_local_storage(id).is_err());
        });
        let mut concurrent = manifest_store::load::<VmProfile>(&manifest).unwrap();
        concurrent[0].name = "Concurrent display name".into();
        manifest_store::commit(&concurrent, false, None).unwrap();
        let archived = after.archive().unwrap();
        let selected = manifest_store::load::<VmProfile>(&manifest).unwrap();
        assert_eq!(selected[0].name, "Concurrent display name");
        assert_eq!(
            selected.raw_record(id).unwrap()["future_cosmetic"],
            serde_json::json!({"retained":true})
        );
        assert_eq!(
            selected.raw_record(id).unwrap()["system_disk_import"],
            Value::Null
        );
        let archived_directory = bundle.join(".full-state-archives").join(&archived);
        assert_eq!(
            std::fs::read(archived_directory.join("objects/media-0.bin")).unwrap(),
            std::fs::read(&system).unwrap()
        );
        assert_eq!(
            std::fs::read(archived_directory.join("native/state.v1")).unwrap(),
            std::fs::read(bundle.join("nvram-state/state.v1")).unwrap()
        );
        assert!(!archived_directory.join("native/previous.v1").exists());
        drop(after);
        let advanced = Command::new(producer())
            .arg(&bundle)
            .arg("advance")
            .output()
            .unwrap();
        assert!(
            advanced.status.success(),
            "native advance {:?}",
            advanced.status
        );
        // All writable volumes participate even when not attached at start.
        let detached = bundle.join("detached.dsk");
        std::fs::write(&detached, b"detached mutable state").unwrap();
        let mut edited = manifest_store::load::<VmProfile>(&manifest).unwrap();
        edited[0].writable_volumes.push(serde_json::from_value(serde_json::json!({"path":detached,"kind":"work-disk","label":"Detached","attach_at_start":false})).unwrap());
        manifest_store::commit(&edited, false, None).unwrap();
        let mut with_detached = FullStateSession::acquire(&library, id).unwrap();
        let later_archive = with_detached.archive().unwrap();
        let later = bundle.join(".full-state-archives").join(later_archive);
        assert_eq!(
            std::fs::read(later.join("native/previous.v1")).unwrap(),
            std::fs::read(bundle.join("nvram-state/previous.v1")).unwrap()
        );
        assert_ne!(
            std::fs::read(later.join("native/previous.v1")).unwrap(),
            std::fs::read(later.join("native/state.v1")).unwrap()
        );
        let archive_fd = File::open(&later).unwrap();
        with_detached.verify_archive(&archive_fd).unwrap();
        let object = later.join("objects/media-0.bin");
        let original = std::fs::read(&object).unwrap();
        std::fs::write(&object, b"same inode changed source").unwrap();
        assert!(with_detached.verify_archive(&archive_fd).is_err());
        std::fs::write(&object, &original).unwrap();
        std::fs::write(later.join("objects/extra"), b"unknown").unwrap();
        assert!(with_detached.verify_archive(&archive_fd).is_err());
        std::fs::remove_file(later.join("objects/extra")).unwrap();
        // Session-only volumes must be omitted from full-state backup roles and storage.
        let session_img = bundle.join("session.dsk");
        std::fs::write(&session_img, b"ephemeral session data").unwrap();
        let mut with_session = manifest_store::load::<VmProfile>(&manifest).unwrap();
        with_session[0].writable_volumes.push(
            serde_json::from_value(serde_json::json!({
                "path": session_img,
                "kind": "local",
                "label": "Session",
                "attach_at_start": false,
                "session_only": true
            }))
            .unwrap(),
        );
        let base_roles = derive_roles(&edited[0], &bundle).unwrap();
        let session_roles = derive_roles(&with_session[0], &bundle).unwrap();
        assert!(session_roles == base_roles);
        let raw_with_session = serde_json::to_value(&with_session[0]).unwrap();
        let captured_storage = storage(&raw_with_session).unwrap();
        let archived_vols = captured_storage["writable_volumes"].as_array().unwrap();
        assert!(!archived_vols.iter().any(|v| v["label"] == "Session"));
        std::fs::remove_file(&session_img).unwrap();

        let saved = later.join("saved-object");
        std::fs::rename(&object, &saved).unwrap();
        assert!(with_detached.verify_archive(&archive_fd).is_err());
        std::fs::rename(&saved, &object).unwrap();
        with_detached.verify_archive(&archive_fd).unwrap();
        let separate = File::open(&detached).unwrap();
        assert_ne!(
            unsafe { libc::flock(separate.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) },
            0
        );
        crate::vm::test_with_library_root(&root, || {
            let other_id = "other.sheepvm";
            let other_bundle = root.join(other_id);
            std::fs::create_dir(&other_bundle).unwrap();
            std::fs::write(
                other_bundle.join("prefs"),
                "machine oldworld\nextfs false\n",
            )
            .unwrap();
            let mut references = manifest_store::load::<VmProfile>(&manifest).unwrap();
            let mut other = references[0].clone();
            other.id = other_id.into();
            other.name = "Other".into();
            other.machine_target = "oldworld".into();
            other.storage_topology = None;
            other.system_disk = None;
            other.exchange_disk = None;
            other.writable_volumes.clear();
            other.startup_sound = None;
            other.disk_paths = vec![system.to_string_lossy().into_owned()];
            references.push(other);
            manifest_store::commit(&references, false, None).unwrap();
            let original = std::fs::read(&system).unwrap();
            assert!(crate::vm::resize_declared_disk(other_id, &system, 1.0 / 1024.0).is_err());
            assert!(
                crate::vm::lock_storage(other_id).is_err(),
                "ordinary launch/host admission accepted another bundle's image"
            );
            assert!(crate::vm::test_lock_local_storage(other_id).is_err());
            assert_eq!(std::fs::read(&system).unwrap(), original);
            assert!(crate::vm::set_startup_sound(id, None).is_err());
            assert!(crate::vm::use_default_startup_sound(id).is_err());
            let local = other_bundle.join("own.dsk");
            std::fs::write(&local, b"other profile original").unwrap();
            let mut references = manifest_store::load::<VmProfile>(&manifest).unwrap();
            references
                .iter_mut()
                .find(|p| p.id == other_id)
                .unwrap()
                .disk_paths = vec![local.to_string_lossy().into_owned()];
            manifest_store::commit(&references, false, None).unwrap();
            assert!(
                crate::vm::resize_declared_disk(other_id, &system, 1.0 / 1024.0).is_err(),
                "arbitrary undeclared target accepted"
            );
            std::fs::write(
                other_bundle.join("prefs"),
                format!("machine oldworld\nextfs false\ndisk {}\n", system.display()),
            )
            .unwrap();
            assert!(
                crate::vm::lock_storage(other_id).is_err(),
                "legacy prefs borrowed another bundle"
            );
            assert!(crate::vm::test_lock_local_storage(other_id).is_err());
            std::fs::write(
                other_bundle.join("prefs"),
                "machine oldworld\nextfs false\n",
            )
            .unwrap();
            let held = File::open(&local).unwrap();
            assert_eq!(
                unsafe { libc::flock(held.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) },
                0
            );
            assert!(
                crate::vm::resize_declared_disk(other_id, &local, 1.0 / 1024.0).is_err(),
                "image flock ignored"
            );
            assert_eq!(std::fs::metadata(&local).unwrap().len(), 22);
            drop(held);
            crate::vm::resize_declared_disk(other_id, &local, 1.0 / 1024.0).unwrap();
            assert_eq!(std::fs::metadata(&local).unwrap().len(), 1024 * 1024);
            assert_eq!(std::fs::read(&system).unwrap(), original);
        });
        let mut conflict = manifest_store::load::<VmProfile>(&manifest).unwrap();
        conflict[0].screen = "win/800/600".into();
        manifest_store::commit(&conflict, false, None).unwrap();
        assert!(with_detached.archive().unwrap_err().contains("visible=0"));
        drop(with_detached);
        assert_eq!(
            unsafe { libc::flock(separate.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) },
            0
        );
        drop(separate);
        // Actual anchored factory must reject a dependency owned by another
        // bundle, and an external dependency declared writable by another Mac.
        let shared = root.join("shared-external.rom");
        std::fs::write(&shared, b"shared dependency").unwrap();
        let mut references = manifest_store::load::<VmProfile>(&manifest).unwrap();
        let original_rom = references[0].rom_path.clone();
        references[0].rom_path = root
            .join("other.sheepvm/own.dsk")
            .to_string_lossy()
            .into_owned();
        manifest_store::commit(&references, false, None).unwrap();
        assert!(FullStateSession::acquire(&library, id).is_err());
        let mut references = manifest_store::load::<VmProfile>(&manifest).unwrap();
        references[0].rom_path = shared.to_string_lossy().into_owned();
        references
            .iter_mut()
            .find(|p| p.id == "other.sheepvm")
            .unwrap()
            .disk_paths = vec![shared.to_string_lossy().into_owned()];
        manifest_store::commit(&references, false, None).unwrap();
        assert!(FullStateSession::acquire(&library, id).is_err());
        let mut references = manifest_store::load::<VmProfile>(&manifest).unwrap();
        references[0].rom_path = original_rom;
        references
            .iter_mut()
            .find(|p| p.id == "other.sheepvm")
            .unwrap()
            .disk_paths = vec![root
            .join("other.sheepvm/own.dsk")
            .to_string_lossy()
            .into_owned()];
        manifest_store::commit(&references, false, None).unwrap();
        let unaffected = FullStateSession::acquire(&library, id).unwrap();
        drop(unaffected);
        // Restore a prior actual gen2/gen1 archive after real native writes and
        // distinct changes to every mutable role and the actual raw config.
        for (path, bytes) in [
            (&system, b"new system".as_slice()),
            (&exchange, b"new exchange".as_slice()),
            (&detached, b"new detached".as_slice()),
        ] {
            std::fs::write(path, bytes).unwrap();
        }
        std::fs::write(
            bundle.join("prefs"),
            "machine newworld\nextfs false\nramsize 536870912\n",
        )
        .unwrap();
        assert!(Command::new(producer())
            .arg(&bundle)
            .arg("advance")
            .status()
            .unwrap()
            .success());
        let mut new_config = manifest_store::load::<VmProfile>(&manifest).unwrap();
        new_config
            .set_raw_field(id, "system_disk_import", None)
            .unwrap();
        new_config
            .set_raw_field(
                id,
                "future_cosmetic",
                Some(serde_json::json!({"retained":"new unknown data"})),
            )
            .unwrap();
        let mut volumes = new_config.raw_record(id).unwrap()["writable_volumes"].clone();
        volumes[0]["future_view"] = serde_json::json!({"retained":"new nested data"});
        new_config
            .set_raw_field(id, "writable_volumes", Some(volumes))
            .unwrap();
        manifest_store::commit(&new_config, false, None).unwrap();
        let mut restore = FullStateSession::acquire(&library, id).unwrap();
        let mut concurrent_name = manifest_store::load::<VmProfile>(&manifest).unwrap();
        concurrent_name
            .iter_mut()
            .find(|p| p.id == id)
            .unwrap()
            .name = "Name after capture".into();
        manifest_store::commit(&concurrent_name, false, None).unwrap();
        restore.restore(&archive_fd).unwrap();
        for (index, path) in [
            (0, &system),
            (1, &bundle.join("prefs")),
            (2, &exchange),
            (3, &detached),
        ] {
            assert_eq!(
                std::fs::read(path).unwrap(),
                std::fs::read(later.join(format!("objects/media-{index}.bin"))).unwrap()
            );
        }
        for name in [
            "state.v1",
            "previous.v1",
            "creation.intent.v1",
            "identity.json",
            "creation.json",
            "creation-committed.json",
        ] {
            assert_eq!(
                std::fs::read(bundle.join("nvram-state").join(name)).unwrap(),
                std::fs::read(later.join("native").join(name)).unwrap()
            );
        }
        assert!(!bundle
            .join(crate::nvram_ownership::FULL_STATE_MARKER)
            .exists());
        let restored = manifest_store::load::<VmProfile>(&manifest).unwrap();
        let selected = restored.iter().find(|p| p.id == id).unwrap();
        assert_eq!(selected.screen, "win/640/480");
        assert_eq!(selected.name, "Name after capture");
        assert_eq!(
            restored.raw_record(id).unwrap().get("system_disk_import"),
            Some(&Value::Null)
        );
        assert_eq!(
            restored.raw_record(id).unwrap()["future_cosmetic"]["retained"],
            "new unknown data"
        );
        assert_eq!(
            restored.raw_record(id).unwrap()["writable_volumes"][0]["future_view"]["retained"],
            "new nested data"
        );
        drop(restore);
        // A real mid-native error leaves a mixed pair behind the canonical
        // barrier. Drop every prior owner before the separate resume factory.
        assert!(Command::new(producer())
            .arg(&bundle)
            .arg("advance")
            .status()
            .unwrap()
            .success());
        let mut tracing = FullStateSession::acquire_fault(&library, id, None, false).unwrap();
        tracing.restore(&archive_fd).unwrap();
        let trace = tracing.fault.as_ref().unwrap().trace.clone();
        let target = trace
            .iter()
            .position(|stage| stage == "full_restore_native_previous_done")
            .unwrap();
        drop(tracing);
        assert!(Command::new(producer())
            .arg(&bundle)
            .arg("advance")
            .status()
            .unwrap()
            .success());
        let mut interrupted =
            FullStateSession::acquire_fault(&library, id, Some(target), false).unwrap();
        assert!(interrupted.restore(&archive_fd).is_err());
        drop(interrupted);
        assert!(bundle
            .join(crate::nvram_ownership::FULL_STATE_MARKER)
            .exists());
        assert!(FullStateSession::acquire(&library, id).is_err());
        crate::vm::test_with_library_root(&root, || {
            assert!(crate::vm::lock_storage(id).is_err());
            assert!(crate::vm::test_lock_local_storage(id).is_err());
        });
        let resumed = FullStateSession::resume(&library, id).unwrap();
        drop(resumed);
        for name in ["state.v1", "previous.v1"] {
            assert_eq!(
                std::fs::read(bundle.join("nvram-state").join(name)).unwrap(),
                std::fs::read(later.join("native").join(name)).unwrap()
            );
        }
        assert!(!bundle
            .join(crate::nvram_ownership::FULL_STATE_MARKER)
            .exists());
        crate::vm::test_with_library_root(&root, || {
            let lease = crate::vm::lock_storage(id).unwrap();
            drop(lease);
            crate::vm::test_lock_local_storage(id).unwrap().finish().unwrap();
        });
        assert!(Command::new(producer())
            .arg(&bundle)
            .arg("inspect")
            .status()
            .unwrap()
            .success());
        assert!(Command::new(producer())
            .arg(&bundle)
            .arg("advance")
            .status()
            .unwrap()
            .success());
        assert_ne!(
            std::fs::read(bundle.join("nvram-state/state.v1")).unwrap(),
            std::fs::read(later.join("native/state.v1")).unwrap()
        );
        std::fs::write(bundle.join("nvram-state/unknown-entry"), b"must preserve").unwrap();
        assert!(FullStateSession::acquire(&library, id).is_err());
        assert_eq!(
            std::fs::read(bundle.join("nvram-state/unknown-entry")).unwrap(),
            b"must preserve"
        );
        std::fs::remove_file(bundle.join("nvram-state/unknown-entry")).unwrap();
        std::os::unix::fs::symlink(
            "absent",
            bundle.join(crate::nvram_ownership::FULL_STATE_MARKER),
        )
        .unwrap();
        assert!(FullStateSession::acquire(&library, id).is_err());
        std::fs::remove_file(bundle.join(crate::nvram_ownership::FULL_STATE_MARKER)).unwrap();
        let recovered = FullStateSession::acquire(&library, id).unwrap();
        drop(recovered);
        std::fs::remove_dir_all(root).unwrap();
        manifest_store::test_fork_control_complete();
    }

    #[test]
    fn restore_config_fields_restores_sheepstation_adapter_remember_and_geometries() {
        let archived = serde_json::json!({
            "id": "fixture.sheepvm",
            "name": "Archived Name",
            "rom_path": "/rom",
            "ram_mb": 256,
            "disk_paths": ["/disk.dsk"],
            "cd_path": "",
            "screen": "win/1280/800",
            "machine_target": "newworld",
            "ati_graphics": false,
            "r100_graphics": false,
            "graphics_policy_version": 1,
            "graphics_adapter": "sheepstation",
            "graphics_choice_remembered": true,
            "graphics_adapter_screens": {
                "default": "win/1024/768",
                "sheepstation": "win/1280/800"
            },
            "writable_volumes": []
        });
        let current = serde_json::json!({
            "id": "fixture.sheepvm",
            "name": "Current Name",
            "rom_path": "/rom",
            "ram_mb": 256,
            "disk_paths": ["/disk.dsk"],
            "cd_path": "",
            "screen": "win/800/600",
            "machine_target": "newworld",
            "ati_graphics": true,
            "r100_graphics": false,
            "graphics_policy_version": 1,
            "writable_volumes": []
        });

        let restored = restored_config_fields(&current, &archived).unwrap();
        assert_eq!(
            restored.get("graphics_adapter"),
            Some(&Some(serde_json::json!("sheepstation")))
        );
        assert_eq!(
            restored.get("graphics_choice_remembered"),
            Some(&Some(serde_json::json!(true)))
        );
        assert_eq!(
            restored.get("graphics_adapter_screens"),
            Some(&Some(serde_json::json!({
                "default": "win/1024/768",
                "sheepstation": "win/1280/800"
            })))
        );
        assert_eq!(
            restored.get("ati_graphics"),
            Some(&Some(serde_json::json!(false)))
        );

        // Restoring back to a pre-SheepStation archive removes optional adapter keys cleanly.
        let reverted = restored_config_fields(&archived, &current).unwrap();
        assert_eq!(reverted.get("graphics_adapter"), Some(&None));
        assert_eq!(reverted.get("graphics_choice_remembered"), Some(&None));
        assert_eq!(reverted.get("graphics_adapter_screens"), Some(&None));
        assert_eq!(
            reverted.get("ati_graphics"),
            Some(&Some(serde_json::json!(true)))
        );
    }
}

// Stream existing Sha256 over an actual native-owned descriptor. This is a
// computation service, never an archive/restore authorization or a supplied hash.
#[no_mangle]
unsafe extern "C" fn ns_full_state_hash_file(fd: i32, output: *mut libc::c_char) -> i32 {
    guarded(|| {
        use sha2::{Digest, Sha256};
        use std::os::unix::fs::FileExt;
        if output.is_null() {
            return Err("null digest output".into());
        }
        let duplicate = libc::fcntl(fd, libc::F_DUPFD_CLOEXEC, 3);
        if duplicate < 0 {
            return Err(std::io::Error::last_os_error().to_string());
        }
        let file = File::from_raw_fd(duplicate);
        let before = file.metadata().map_err(|e| e.to_string())?;
        if !before.is_file() {
            return Err("digest requires regular file".into());
        }
        let mut digest = Sha256::new();
        let mut offset = 0u64;
        let mut buffer = vec![0u8; 65536];
        while offset < before.len() {
            let request = std::cmp::min(buffer.len() as u64, before.len() - offset) as usize;
            let n = match file.read_at(&mut buffer[..request], offset) {
                Err(e) if e.kind() == std::io::ErrorKind::Interrupted => continue,
                result => result.map_err(|e| e.to_string())?,
            };
            if n == 0 {
                return Err("short digest read".into());
            }
            digest.update(&buffer[..n]);
            offset += n as u64;
        }
        let after = file.metadata().map_err(|e| e.to_string())?;
        if before.len() != after.len()
            || before.mtime() != after.mtime()
            || before.mtime_nsec() != after.mtime_nsec()
            || before.ctime() != after.ctime()
            || before.ctime_nsec() != after.ctime_nsec()
        {
            return Err("file changed during digest".into());
        }
        let text = format!("{:x}", digest.finalize());
        std::ptr::copy_nonoverlapping(text.as_ptr(), output.cast(), 64);
        *output.add(64) = 0;
        Ok(())
    })
}

#[no_mangle]
unsafe extern "C" fn ns_full_state_profile_field(
    handle: u64,
    field: u32,
    output: *mut u8,
    capacity: usize,
    required: *mut usize,
) -> i32 {
    guarded(|| {
        if required.is_null() {
            return Err("null profile size".into());
        }
        let registry = captures().lock().map_err(|_| "capture registry poisoned")?;
        let capture = registry.get(&handle).ok_or("stale capture")?;
        let profile = capture
            ._snapshot
            .iter()
            .find(|p| p.id == capture.id)
            .ok_or("captured profile missing")?;
        let bytes = match field {
            0 => serde_json::to_vec(
                capture
                    ._snapshot
                    .raw_record(&profile.id)
                    .ok_or("raw profile missing")?,
            )
            .map_err(|e| e.to_string())?,
            1 => capture.incarnation.as_bytes().to_vec(),
            _ => return Err("profile field".into()),
        };
        *required = bytes.len();
        if output.is_null() {
            return if capacity == 0 {
                Ok(())
            } else {
                Err("null profile buffer".into())
            };
        }
        if capacity < bytes.len() {
            return Err("short profile buffer".into());
        }
        std::ptr::copy_nonoverlapping(bytes.as_ptr(), output, bytes.len());
        Ok(())
    })
}
#[no_mangle]
unsafe extern "C" fn ns_full_state_archive_profile_valid(
    handle: u64,
    raw: *const u8,
    length: usize,
) -> i32 {
    guarded(|| {
        if raw.is_null() || length > 16 * 1024 * 1024 {
            return Err("invalid archived profile".into());
        }
        let bytes = std::slice::from_raw_parts(raw, length);
        let value: Value = serde_json::from_slice(bytes).map_err(|e| e.to_string())?;
        // Canonical serialization also rejects alternate encodings/duplicate keys.
        if serde_json::to_vec(&value).map_err(|e| e.to_string())? != bytes {
            return Err("noncanonical archived profile".into());
        }
        let profile: VmProfile =
            serde_json::from_value(value.clone()).map_err(|e| e.to_string())?;
        validate_storage_keys(&value, &profile)?;
        let registry = captures().lock().map_err(|_| "capture registry poisoned")?;
        let capture = registry.get(&handle).ok_or("stale capture")?;
        if profile.id != capture.id {
            return Err("archive belongs to another profile".into());
        }
        let root = descriptor_path(capture._bundle.as_raw_fd())?;
        if derive_roles(&profile, &root)? != capture.roles {
            return Err("archive topology differs from held destination".into());
        }
        restored_config_fields(
            capture
                ._snapshot
                .raw_record(&capture.id)
                .ok_or("selected raw profile missing")?,
            &value,
        )?;
        Ok(())
    })
}

fn matches_projection(
    capture: &Capture,
    snapshot: &manifest_store::Snapshot<VmProfile>,
) -> Result<(), String> {
    if snapshot.incarnation(&capture.id) != Some(capture.incarnation.as_str())
        || storage(
            snapshot
                .raw_record(&capture.id)
                .ok_or("selected profile missing")?,
        )? != capture.storage
    {
        return Err("selected storage projection or incarnation changed".into());
    }
    validate_other_profile_media(
        &capture.roles,
        &descriptor_path(capture._bundle.as_raw_fd())?,
        &descriptor_path(capture._library.as_raw_fd())?,
        &capture.id,
        snapshot,
    )?;
    Ok(())
}
#[no_mangle]
unsafe extern "C" fn ns_full_state_begin_publication(
    handle: u64,
    library: i32,
    out: *mut u64,
) -> i32 {
    guarded(|| {
        if out.is_null() {
            return Err("null publication output".into());
        }
        let mut registry = captures().lock().map_err(|_| "capture registry poisoned")?;
        let capture = registry.get_mut(&handle).ok_or("stale capture")?;
        if capture.publication.is_some() {
            return Err("publication already active".into());
        }
        let duplicate = unsafe { libc::fcntl(library, libc::F_DUPFD_CLOEXEC, 3) };
        if duplicate < 0 {
            return Err("library unavailable".into());
        }
        let current = unsafe { File::from_raw_fd(duplicate) }
            .metadata()
            .map_err(|e| e.to_string())?;
        let original = capture._library.metadata().map_err(|e| e.to_string())?;
        if current.dev() != original.dev() || current.ino() != original.ino() {
            return Err("wrong publication library".into());
        }
        let guard = manifest_store::lock_anchored_publication::<VmProfile>(library)
            .map_err(|e| e.to_string())?;
        matches_projection(capture, guard.snapshot())?;
        let nonce = NEXT
            .fetch_update(Ordering::Relaxed, Ordering::Relaxed, |n| n.checked_add(1))
            .map_err(|_| "publication handle exhausted")?;
        capture.publication = Some((nonce, guard));
        *out = nonce;
        Ok(())
    })
}
#[no_mangle]
extern "C" fn ns_full_state_check_publication(handle: u64, nonce: u64) -> i32 {
    guarded(|| {
        let registry = captures().lock().map_err(|_| "capture registry poisoned")?;
        let capture = registry.get(&handle).ok_or("stale capture")?;
        let (actual, guard) = capture
            .publication
            .as_ref()
            .ok_or("publication not active")?;
        if *actual != nonce {
            return Err("wrong publication owner".into());
        }
        matches_projection(capture, &guard.recheck().map_err(|e| e.to_string())?)
    })
}
#[no_mangle]
extern "C" fn ns_full_state_end_publication(handle: u64, nonce: u64) -> i32 {
    guarded(|| {
        let mut registry = captures().lock().map_err(|_| "capture registry poisoned")?;
        let capture = registry.get_mut(&handle).ok_or("stale capture")?;
        if capture.publication.as_ref().map(|v| v.0) != Some(nonce) {
            return Err("wrong publication owner".into());
        }
        capture.publication.take();
        Ok(())
    })
}

#[no_mangle]
unsafe extern "C" fn ns_full_state_archive_prefs_valid(fd: i32) -> i32 {
    guarded(|| {
        use std::os::unix::fs::FileExt;
        let duplicate = libc::fcntl(fd, libc::F_DUPFD_CLOEXEC, 3);
        if duplicate < 0 {
            return Err("archive prefs unavailable".into());
        }
        let file = File::from_raw_fd(duplicate);
        let metadata = file.metadata().map_err(|e| e.to_string())?;
        if !metadata.is_file() || metadata.len() > 1024 * 1024 {
            return Err("unsupported archived prefs".into());
        }
        let mut bytes = vec![0; metadata.len() as usize];
        let mut offset = 0;
        while offset < bytes.len() {
            let n = file
                .read_at(&mut bytes[offset..], offset as u64)
                .map_err(|e| e.to_string())?;
            if n == 0 {
                return Err("short archived prefs read".into());
            }
            offset += n;
        }
        validate_prefs_text(std::str::from_utf8(&bytes).map_err(|e| e.to_string())?)
    })
}

// Exact current VmProfile config schema. Unknown top-level raw fields are not
// restore intents, and survive the sole CAS unchanged. Add a newly modelled
// field here deliberately when its restore semantics have been reviewed.
// `native_nvram_device` (#2681) is deliberately absent: it names the bundle's live
// NVRAM device, so a config restore must never rebind it to another Store.
const RESTORE_CONFIG_FIELDS: &[&str] = &[
    "rom_path",
    "rom_override",
    "media_rom",
    "ram_mb",
    "disk_paths",
    "cd_path",
    "screen",
    "shared_disk_warning",
    "os_version",
    "os_target",
    "machine_target",
    "ati_graphics",
    "graphics_adapter",
    "graphics_choice_remembered",
    "r100_graphics",
    "graphics_policy_version",
    "hosted_opengl",
    "graphics_adapter_screens",
    "seamless",
    "microphone_enabled",
    "microphone_device",
    "camera_enabled",
    "camera_device",
    "host_3d_backend",
    "disk_transfer_mode",
    "auto_confirm_repair",
    "printer_open_preview",
    "guest_virtual_memory",
    "system_architecture",
    "machine_type",
    "installer_partition",
    "installed_partition",
    "active_boot_partition",
    "storage_topology",
    "installer_media",
    "system_disk",
    "runtime_optical_media",
    "exchange_disk",
    "exchange_disk_kind",
    "exchange_disk_import",
    "newworld_boot_role",
    "newworld_boot_detail",
    "system_disk_import",
    "system_disk_format",
    "system_disk_bytes",
    "startup_sound",
    "startup_sound_name",
    "writable_volumes",
];
#[no_mangle]
unsafe extern "C" fn ns_full_state_publish_restored_profile(
    handle: u64,
    nonce: u64,
    epoch: *const libc::c_char,
    raw: *const u8,
    length: usize,
    visible: *mut i32,
) -> i32 {
    guarded(|| {
        if visible.is_null() || epoch.is_null() || raw.is_null() || length > 16 * 1024 * 1024 {
            return Err("invalid restored projection".into());
        }
        *visible = 0;
        let epoch = CStr::from_ptr(epoch).to_str().map_err(|e| e.to_string())?;
        let bytes = std::slice::from_raw_parts(raw, length);
        let archived: Value = serde_json::from_slice(bytes).map_err(|e| e.to_string())?;
        if serde_json::to_vec(&archived).map_err(|e| e.to_string())? != bytes {
            return Err("noncanonical archived projection".into());
        }
        let target: VmProfile =
            serde_json::from_value(archived.clone()).map_err(|e| e.to_string())?;
        validate_storage_keys(&archived, &target)?;
        let mut registry = captures().lock().map_err(|_| "capture registry poisoned")?;
        let capture = registry.get_mut(&handle).ok_or("stale capture")?;
        if target.id != capture.id
            || derive_roles(&target, &descriptor_path(capture._bundle.as_raw_fd())?)?
                != capture.roles
        {
            return Err("restored role closure changed".into());
        }
        let current = {
            let (actual, guard) = capture.publication.as_ref().ok_or("publication missing")?;
            if *actual != nonce {
                return Err("wrong publication owner".into());
            }
            guard.recheck().map_err(|e| e.to_string())?
        };
        matches_projection(capture, &current)?;
        let fields = restored_config_fields(
            current
                .raw_record(&capture.id)
                .ok_or("selected raw profile missing")?,
            &archived,
        )?;
        let (_, guard) = capture.publication.as_mut().ok_or("publication missing")?;
        let snapshot = guard.snapshot_mut();
        for (key, value) in &fields {
            snapshot
                .set_raw_field(&capture.id, key, value.clone())
                .map_err(|e| e.to_string())?;
        }
        // A complete concrete native/media installation is already held by the
        // calling private owner. This is the existing sole CAS, under its actual
        // guard, never a separate writer or synthetic restored-generation record.
        if let Err(error) = guard.commit_for_transition(epoch) {
            if error.preserve_preparation() {
                *visible = 1;
            }
            return Err(error.to_string());
        }
        let committed = guard.recheck().map_err(|e| {
            *visible = 1;
            e.to_string()
        })?;
        let actual = committed
            .raw_record(&capture.id)
            .ok_or("restored profile missing")?;
        for (key, value) in &fields {
            if actual.get(key) != value.as_ref() {
                *visible = 1;
                return Err("restored raw intent differs".into());
            }
        }
        capture.storage = storage(actual)?;
        capture._snapshot = committed;
        Ok(())
    })
}

// Dedicated recovery inspection has no native Snapshot adoption and cannot
// publish anything. The concrete C++ resume factory checks the canonical actual
// marker/journal and both complete archives before it remints a private ticket.
#[no_mangle]
unsafe extern "C" fn ns_full_state_capture_pending_profile(
    library: i32,
    id: *const libc::c_char,
    dev: u64,
    ino: u64,
    out: *mut u64,
) -> i32 {
    guarded(|| {
        if id.is_null() || out.is_null() {
            return Err("null pending capture".into());
        }
        let id = CStr::from_ptr(id).to_str().map_err(|e| e.to_string())?;
        let capture = capture_using(library, id, dev, ino, true)?;
        let handle = NEXT
            .fetch_update(Ordering::Relaxed, Ordering::Relaxed, |n| n.checked_add(1))
            .map_err(|_| "capture handles exhausted")?;
        captures()
            .lock()
            .map_err(|_| "capture registry poisoned")?
            .insert(handle, capture);
        *out = handle;
        Ok(())
    })
}
#[no_mangle]
unsafe extern "C" fn ns_full_state_settle_own_publication(
    handle: u64,
    epoch: *const libc::c_char,
) -> i32 {
    guarded(|| {
        if epoch.is_null() {
            return Err("null restore epoch".into());
        }
        let epoch = CStr::from_ptr(epoch).to_str().map_err(|e| e.to_string())?;
        let registry = captures().lock().map_err(|_| "capture registry poisoned")?;
        let capture = registry.get(&handle).ok_or("stale capture")?;
        manifest_store::settle_transition_anchored(capture._library.as_raw_fd(), epoch)
            .map_err(|e| e.to_string())?;
        Ok(())
    })
}
#[no_mangle]
unsafe extern "C" fn ns_full_state_resume_projection_valid(
    handle: u64,
    old: *const u8,
    old_len: usize,
    target: *const u8,
    target_len: usize,
) -> i32 {
    guarded(|| {
        if old.is_null()
            || target.is_null()
            || old_len > 16 * 1024 * 1024
            || target_len > 16 * 1024 * 1024
        {
            return Err("invalid resume projections".into());
        }
        let old: Value = serde_json::from_slice(std::slice::from_raw_parts(old, old_len))
            .map_err(|e| e.to_string())?;
        let target: Value = serde_json::from_slice(std::slice::from_raw_parts(target, target_len))
            .map_err(|e| e.to_string())?;
        let registry = captures().lock().map_err(|_| "capture registry poisoned")?;
        let capture = registry.get(&handle).ok_or("stale capture")?;
        let mut restored = old.clone();
        let object = restored.as_object_mut().ok_or("old profile not object")?;
        for (key, value) in restored_config_fields(&old, &target)? {
            if let Some(value) = value {
                object.insert(key, value);
            } else {
                object.remove(&key);
            }
        }
        if capture.storage != storage(&old)? && capture.storage != storage(&restored)? {
            return Err(
                "actual resume projection is neither recorded old nor restored selection".into(),
            );
        }
        Ok(())
    })
}

// Unknown nested data belongs to the latest raw record. Restore only the
// reviewed typed keys within known objects, keeping missing/null distinctions.
// Refuse removal of a container holding unmodelled data instead of discarding it.
fn merge_restored_object(
    current: Option<&Value>,
    target: Option<&Value>,
    known: &[&str],
) -> Result<Option<Value>, String> {
    let unknown = current
        .and_then(Value::as_object)
        .map(|object| {
            object
                .iter()
                .filter(|(key, _)| !known.contains(&key.as_str()))
                .map(|(key, value)| (key.clone(), value.clone()))
                .collect::<serde_json::Map<_, _>>()
        })
        .unwrap_or_default();
    let Some(target_object) = target.and_then(Value::as_object) else {
        if !unknown.is_empty() {
            return Err("cannot remove a restored object with unmodelled current metadata".into());
        }
        return Ok(target.cloned());
    };
    let mut merged = unknown;
    for key in known {
        if let Some(value) = target_object.get(*key) {
            merged.insert((*key).into(), value.clone());
        }
    }
    Ok(Some(Value::Object(merged)))
}
fn restored_config_fields(
    current: &Value,
    target: &Value,
) -> Result<BTreeMap<String, Option<Value>>, String> {
    const MEDIAROM: &[&str] = &[
        "path",
        "family",
        "asset",
        "sha256",
        "md5",
        "source_path",
        "source_size",
        "source_mtime_ns",
        "filesystem",
        "catalog_path",
        "partition_index",
        "partition_offset_bytes",
        "partition_size_bytes",
    ];
    const SYSTEMDISKIMPORT: &[&str] = &[
        "source_path",
        "source_sha256",
        "logical_bytes",
        "allocated_bytes",
        "copy_method",
        "volume",
        "imported_at",
    ];
    const WRITABLEVOLUME: &[&str] = &[
        "path",
        "kind",
        "label",
        "read_only",
        "attach_at_start",
        "handover_dir",
        "retained_handover_dir",
        "retained_baseline_sha256",
        "host_ownership_uncertain",
        "source_path",
        "source_sha256",
        "bytes",
        "session_only",
    ];
    let mut fields = BTreeMap::new();
    for key in RESTORE_CONFIG_FIELDS {
        let current = current.get(*key);
        let target = target.get(*key);
        let value = match *key {
            "media_rom" => merge_restored_object(current, target, MEDIAROM)?,
            "system_disk_import" | "exchange_disk_import" => {
                merge_restored_object(current, target, SYSTEMDISKIMPORT)?
            }
            "writable_volumes" => match target.and_then(Value::as_array) {
                Some(target) => {
                    let current = current
                        .and_then(Value::as_array)
                        .map(Vec::as_slice)
                        .unwrap_or(&[]);
                    if current.len() != target.len() {
                        return Err("restored volume count changed".into());
                    }
                    let values = current
                        .iter()
                        .zip(target)
                        .map(|(current, target)| {
                            merge_restored_object(Some(current), Some(target), WRITABLEVOLUME)
                                .map(|value| value.unwrap())
                        })
                        .collect::<Result<Vec<_>, _>>()?;
                    Some(Value::Array(values))
                }
                None => target.cloned(),
            },
            _ => target.cloned(),
        };
        fields.insert((*key).into(), value);
    }
    Ok(fields)
}
