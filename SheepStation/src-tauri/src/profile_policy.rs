//! Explicit preservation of the loader's historical metadata/prefs normalization.
//! No lookup calls this producer. It never reads or changes guest NVRAM/disk bytes.
use super::*;
use crate::manifest_store as library;
use std::fs::File;
use std::os::unix::fs::OpenOptionsExt;

pub(super) const MARKER: &str = ".profile-migration.pending";
#[derive(Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct Plan {
    schema: u32,
    id: String,
    nonce: String,
    incarnation: String,
    source_library_sha256: String,
    old_raw: serde_json::Value,
    old_typed: serde_json::Value,
    new_typed: serde_json::Value,
    old_prefs_sha256: String,
    new_prefs_sha256: String,
    bundle_dev: u64,
    bundle_ino: u64,
    parent_dev: u64,
    parent_ino: u64,
    archive_dev: u64,
    archive_ino: u64,
    lease_dev: u64,
    lease_ino: u64,
    old_prefs_dev: u64,
    old_prefs_ino: u64,
    new_prefs_dev: u64,
    new_prefs_ino: u64,
}
#[derive(Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct Completion {
    schema: u32,
    nonce: String,
    plan_sha256: String,
    prefs_sha256: String,
}
fn hash(b: &[u8]) -> String {
    format!("{:x}", Sha256::digest(b))
}
fn read(path: &Path) -> Result<Vec<u8>, String> {
    library::read_regular(path)?
        .ok_or_else(|| format!("Missing policy migration object: {}", path.display()))
}

#[cfg(test)]
struct FaultControl {
    root: PathBuf,
    target: String,
    crash: bool,
    edit_original: bool,
    hit: bool,
    stages: Vec<String>,
}
#[cfg(test)]
static FAULT: std::sync::Mutex<Option<FaultControl>> = std::sync::Mutex::new(None);
#[cfg(test)]
pub(super) fn configure_fault(root: &Path, target: &str, crash: bool) {
    *FAULT.lock().unwrap() = Some(FaultControl {
        root: root.into(),
        target: target.into(),
        crash,
        edit_original: false,
        hit: false,
        stages: Vec::new(),
    });
}
#[cfg(test)]
pub(super) fn configure_original_edit(root: &Path, stage: &str) {
    configure_fault(root, stage, false);
    FAULT.lock().unwrap().as_mut().unwrap().edit_original = true;
}
#[cfg(test)]
pub(super) fn take_fault() -> (bool, Vec<String>) {
    let f = FAULT.lock().unwrap().take().unwrap();
    (f.hit, f.stages)
}
fn step(path: &Path, stage: &str) -> Result<(), String> {
    #[cfg(test)]
    {
        let mut control = FAULT.lock().unwrap();
        if let Some(f) = control.as_mut() {
            if path.starts_with(&f.root) {
                let component = path.file_name().and_then(|v| v.to_str()).unwrap_or("root");
                let component = if path == f.root.as_path() {
                    "bundle-directory"
                } else if crate::nvram_ownership::DeviceId::parse(component).is_ok() {
                    "archive-directory"
                } else {
                    component
                };
                let name = format!("{}:{stage}:{component}", f.stages.len());
                f.stages.push(name.clone());
                if !f.hit && (f.target == name || (f.edit_original && f.target == stage)) {
                    f.hit = true;
                    let crash = f.crash;
                    let edit_original = f.edit_original;
                    let root = f.root.clone();
                    drop(control);
                    if edit_original {
                        let plan: Plan = serde_json::from_slice(&fs::read(root.join(MARKER)).unwrap()).unwrap();
                        let original = root.join(".policy-migrations").join(plan.nonce).join("old.library.json");
                        let before = fs::metadata(&original).unwrap();
                        let mut bytes = fs::read(&original).unwrap();
                        // Valid JSON with identical projections, but different exact
                        // original bytes: a projection-only check cannot detect this.
                        bytes.push(b' ');
                        fs::write(&original, bytes).unwrap();
                        assert_eq!(fs::metadata(&original).unwrap().ino(), before.ino());
                        return Ok(());
                    }
                    if crash {
                        unsafe { libc::_exit(97) }
                    }
                    return Err(format!("injected policy stage {name}"));
                }
            }
        }
    }
    let _ = (path, stage);
    Ok(())
}
fn write(path: &Path, bytes: &[u8]) -> Result<(), String> {
    step(path, "open")?;
    let mut file = OpenOptions::new()
        .write(true)
        .create_new(true)
        .mode(0o600)
        .custom_flags(libc::O_NOFOLLOW)
        .open(path)
        .map_err(|e| e.to_string())?;
    step(path, "open_done")?;
    step(path, "write")?;
    file.write_all(bytes).map_err(|e| e.to_string())?;
    step(path, "write_done")?;
    step(path, "file_sync")?;
    file.sync_all().map_err(|e| e.to_string())?;
    step(path, "file_sync_done")
}
fn sync(path: &Path) -> Result<(), String> {
    step(path, "directory_sync")?;
    library::sync_dir(path)?;
    step(path, "directory_sync_done")
}

fn dir_file(path: &Path) -> Result<File, String> {
    OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_DIRECTORY | libc::O_NOFOLLOW)
        .open(path)
        .map_err(|e| format!("Cannot own policy directory {}: {e}", path.display()))
}
pub(super) fn require_no_marker(bundle: &Path) -> Result<(), String> {
    match fs::symlink_metadata(bundle.join(MARKER)){Err(e) if e.kind()==std::io::ErrorKind::NotFound=>Ok(()),Err(e)=>Err(e.to_string()),Ok(_)=>Err("This profile has an unsettled explicit policy migration; inspect and resume it before another transition".into())}
}
fn expected(
    old_raw: &serde_json::Value,
    old_prefs: &[u8],
) -> Result<(VmProfile, crate::prefs::PrefsFile), String> {
    let mut profile: VmProfile =
        serde_json::from_value(old_raw.clone()).map_err(|e| e.to_string())?;
    let text = std::str::from_utf8(old_prefs)
        .map_err(|e| format!("Prefs are not a recognized UTF-8 policy source: {e}"))?;
    if text.as_bytes().contains(&0) {
        return Err("Unknown binary prefs input is preserved; policy migration refused".into());
    }
    let mut prefs = crate::prefs::PrefsFile::parse(text);
    normalize_profile_view(&mut profile, Some(&prefs));
    if profile.machine_target == "newworld" {
        normalize_newworld_prefs_for_profile(&mut prefs, &profile);
    }
    Ok((profile, prefs))
}
fn changed(plan: &Plan) -> Result<Vec<String>, String> {
    let old = plan
        .old_typed
        .as_object()
        .ok_or("Invalid old policy projection")?;
    let new = plan
        .new_typed
        .as_object()
        .ok_or("Invalid new policy projection")?;
    let keys: std::collections::BTreeSet<_> = old.keys().chain(new.keys()).cloned().collect();
    Ok(keys
        .into_iter()
        .filter(|k| old.get(k) != new.get(k))
        .collect())
}
fn validate_original_library(archive: &Path, plan: &Plan) -> Result<(), String> {
    let path = archive.join("old.library.json");
    let bytes = read(&path)?;
    // Admission is not a lasting receipt: later effect seams may edit an
    // archived file in place. Recheck the complete original byte hash as well
    // as the actual source incarnation/raw/typed projections before advancing.
    // This prevents a valid-JSON whitespace edit from being silently certified
    // as the exact preserved original merely because its policy fields match.
    if hash(&bytes) != plan.source_library_sha256 {
        return Err("Policy original library bytes changed; evidence preserved".into());
    }
    let original: ManifestSnapshot = library::load(&path)?;
    let profile = original.iter().find(|p| p.id == plan.id)
        .ok_or("Policy original library profile is missing")?;
    if original.incarnation(&plan.id) != Some(plan.incarnation.as_str())
        || original.raw_record(&plan.id) != Some(&plan.old_raw)
        || serde_json::to_value(profile).map_err(|e| e.to_string())? != plan.old_typed
        || read(&path)? != bytes
    {
        return Err("Policy original library provenance changed; evidence preserved".into());
    }
    Ok(())
}
pub(super) struct PolicyMigrationOwner {
    lease: StorageLock,
    bundle: PathBuf,
    parent: PathBuf,
    archive: PathBuf,
    bundle_file: File,
    parent_file: File,
    archive_file: File,
    plan: Plan,
    bytes: Vec<u8>,
    old_prefs: Vec<u8>,
    new_prefs: Vec<u8>,
}
impl PolicyMigrationOwner {
    pub(super) fn id(&self) -> &str {
        &self.plan.id
    }
    pub(super) fn validate(&self) -> Result<(), String> {
        crate::nvram_ownership::require_no_full_state_transition(&self.bundle)?;
        self.lease
            .owns_bundle(&self.bundle)
            .map_err(|e| e.to_string())?;
        for (file, path, dev, ino) in [
            (
                &self.bundle_file,
                &self.bundle,
                self.plan.bundle_dev,
                self.plan.bundle_ino,
            ),
            (
                &self.parent_file,
                &self.parent,
                self.plan.parent_dev,
                self.plan.parent_ino,
            ),
            (
                &self.archive_file,
                &self.archive,
                self.plan.archive_dev,
                self.plan.archive_ino,
            ),
        ] {
            let held = file.metadata().map_err(|e| e.to_string())?;
            let named = fs::symlink_metadata(path).map_err(|e| e.to_string())?;
            if !named.is_dir()
                || held.dev() != dev
                || held.ino() != ino
                || named.dev() != dev
                || named.ino() != ino
            {
                return Err("Policy directory identity changed; evidence preserved".into());
            }
        }
        let lease =
            fs::symlink_metadata(self.bundle.join(".storage.lock")).map_err(|e| e.to_string())?;
        if lease.dev() != self.plan.lease_dev || lease.ino() != self.plan.lease_ino {
            return Err("Policy source lease identity changed".into());
        }
        validate_original_library(&self.archive, &self.plan)?;
        match library::read_regular(&self.bundle.join(MARKER))? {
            Some(marker) if marker == self.bytes => (),
            Some(_) => return Err("Policy marker differs from the owned plan".into()),
            None => {
                let expected = serde_json::to_vec(&Completion {
                    schema: 1,
                    nonce: self.plan.nonce.clone(),
                    plan_sha256: hash(&self.bytes),
                    prefs_sha256: self.plan.new_prefs_sha256.clone(),
                })
                .map_err(|e| e.to_string())?;
                if read(&self.archive.join("completion.json"))? != expected
                    || !self.active_prefs()?
                {
                    return Err("Missing policy marker is not a completed operation".into());
                }
                let current = load_manifest();
                if current.incarnation(&self.plan.id) != Some(self.plan.incarnation.as_str()) {
                    return Err(
                        "Historical policy operation no longer matches current incarnation".into(),
                    );
                }
                let raw = current
                    .raw_record(&self.plan.id)
                    .ok_or("Historical policy profile is absent")?
                    .as_object()
                    .ok_or("Invalid policy current")?;
                let new = self
                    .plan
                    .new_typed
                    .as_object()
                    .ok_or("Invalid policy new projection")?;
                for key in changed(&self.plan)? {
                    if raw.get(&key) != new.get(&key) {
                        return Err(
                            "Policy completion is historical, not current rollback authority"
                                .into(),
                        );
                    }
                }
            }
        }
        let names = fs::read_dir(&self.archive)
            .map_err(|e| e.to_string())?
            .map(|e| e.map(|v| v.file_name()).map_err(|e| e.to_string()))
            .collect::<Result<Vec<_>, _>>()?;
        if names.len() > 7
            || names.iter().any(|n| {
                !matches!(
                    n.to_str(),
                    Some(
                        "old.library.json"
                            | "old.prefs"
                            | "new.prefs"
                            | "active.prefs"
                            | "plan.json"
                            | "completion.json"
                    )
                )
            })
        {
            return Err("Unknown policy archive entry; preserved refusal".into());
        }
        match library::read_regular(&self.archive.join("active.prefs"))? {
            Some(bytes) => {
                let m = fs::symlink_metadata(self.archive.join("active.prefs"))
                    .map_err(|e| e.to_string())?;
                if bytes != self.new_prefs
                    || m.dev() != self.plan.new_prefs_dev
                    || m.ino() != self.plan.new_prefs_ino
                    || self.active_prefs()?
                {
                    return Err("Unexpected prepared prefs alias or inode".into());
                }
            }
            None => {
                if !self.active_prefs()? {
                    return Err("Prepared prefs are absent before publication".into());
                }
            }
        }
        if read(&self.archive.join("plan.json"))? != self.bytes
            || read(&self.archive.join("old.prefs"))? != self.old_prefs
            || read(&self.archive.join("new.prefs"))? != self.new_prefs
        {
            return Err("Policy archive bytes changed".into());
        }
        Ok(())
    }
    fn active_prefs(&self) -> Result<bool, String> {
        let path = self.bundle.join("prefs");
        let bytes = read(&path)?;
        let m = fs::symlink_metadata(path).map_err(|e| e.to_string())?;
        if bytes == self.new_prefs
            && m.dev() == self.plan.new_prefs_dev
            && m.ino() == self.plan.new_prefs_ino
        {
            return Ok(true);
        }
        if bytes == self.old_prefs
            && m.dev() == self.plan.old_prefs_dev
            && m.ino() == self.plan.old_prefs_ino
        {
            return Ok(false);
        }
        // No byte-identical inode replacement or third candidate is guessed.
        Err("Active prefs are neither exact owned original nor published policy generation".into())
    }
    fn finish(self) -> Result<VmProfile, String> {
        self.validate()?;
        library::require_settled(&vm_library_dir())?;
        let mut snapshot = load_manifest();
        if snapshot.incarnation(&self.plan.id) != Some(self.plan.incarnation.as_str()) {
            return Err("Profile was removed or recreated since policy preparation".into());
        }
        let raw = snapshot
            .raw_record(&self.plan.id)
            .ok_or("Policy source profile is missing")?;
        let old = self
            .plan
            .old_raw
            .as_object()
            .ok_or("Invalid raw policy source")?;
        let new = self
            .plan
            .new_typed
            .as_object()
            .ok_or("Invalid policy destination")?;
        let keys = changed(&self.plan)?;
        let current = raw.as_object().ok_or("Invalid current raw profile")?;
        let is_old = keys.iter().all(|k| current.get(k) == old.get(k));
        let is_new = keys.iter().all(|k| current.get(k) == new.get(k));
        if !is_old && !is_new {
            return Err("Profile policy fields differ from both recorded generations".into());
        }
        let mut patched = serde_json::to_value(
            snapshot
                .iter()
                .find(|p| p.id == self.plan.id)
                .ok_or("Missing typed policy profile")?,
        )
        .map_err(|e| e.to_string())?;
        for key in keys {
            if let Some(value) = new.get(&key) {
                patched.as_object_mut().unwrap().insert(key, value.clone());
            } else {
                patched.as_object_mut().unwrap().remove(&key);
            }
        }
        let desired: VmProfile = serde_json::from_value(patched).map_err(|e| e.to_string())?;
        if !self.active_prefs()? {
            let staged = self.archive.join("active.prefs");
            let m = fs::symlink_metadata(&staged).map_err(|e| e.to_string())?;
            if read(&staged)? != self.new_prefs
                || m.dev() != self.plan.new_prefs_dev
                || m.ino() != self.plan.new_prefs_ino
            {
                return Err("Prepared active prefs inode/hash changed".into());
            }
            self.validate()?;
            step(&self.bundle, "prefs_rename")?;
            self.validate()?;
            if self.active_prefs()? {
                return Err("Prefs changed at publication seam".into());
            }
            fs::rename(&staged, self.bundle.join("prefs")).map_err(|e| {
                format!("Policy prefs publication failed; all originals retained: {e}")
            })?;
            step(&self.bundle, "prefs_rename_done")?;
            sync(&self.archive)?;
            sync(&self.bundle)?;
        }
        self.validate()?;
        if !self.active_prefs()? {
            return Err("Policy prefs publication was not observed".into());
        }
        *snapshot
            .iter_mut()
            .find(|p| p.id == self.plan.id)
            .ok_or("Profile disappeared")? = desired;
        step(&self.bundle, "manifest_commit")?;
        save_manifest_with_policy_permit(&snapshot, Some(&self))?;
        step(&self.bundle, "manifest_commit_done")?;
        self.validate()?;
        let actual = load_manifest();
        if actual.incarnation(&self.plan.id) != Some(self.plan.incarnation.as_str()) {
            return Err("Policy incarnation changed during publication".into());
        }
        let actual = actual
            .raw_record(&self.plan.id)
            .ok_or("Policy profile missing after commit")?
            .as_object()
            .ok_or("Invalid policy result")?;
        for key in changed(&self.plan)? {
            if actual.get(&key) != new.get(&key) {
                return Err("Actual policy metadata did not match publication".into());
            }
        }
        if !self.active_prefs()? {
            return Err("Actual prefs did not match publication".into());
        }
        let completion = serde_json::to_vec(&Completion {
            schema: 1,
            nonce: self.plan.nonce.clone(),
            plan_sha256: hash(&self.bytes),
            prefs_sha256: self.plan.new_prefs_sha256.clone(),
        })
        .map_err(|e| e.to_string())?;
        let path = self.archive.join("completion.json");
        match library::read_regular(&path)? {
            Some(bytes) if bytes != completion => {
                return Err("Policy completion collision; preserved".into())
            }
            Some(_) => (),
            None => write(&path, &completion)?,
        };
        sync(&self.archive)?;
        self.validate()?;
        step(&self.bundle, "marker_unlink")?;
        self.validate()?;
        match fs::remove_file(self.bundle.join(MARKER)) {
            Ok(()) => (),
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => (),
            Err(e) => {
                return Err(format!(
                    "Policy completed but marker cleanup is indeterminate: {e}"
                ))
            }
        }
        step(&self.bundle, "marker_unlink_done")?;
        step(&self.bundle, "final_sync")?;
        sync(&self.bundle).map_err(|e|format!("Policy marker absent but directory durability is indeterminate; retain nonce {}: {e}",self.plan.nonce))?;
        step(&self.bundle, "final_sync_done")?;
        get_profile(&self.plan.id)
    }
}
fn owner(id: &str, nonce: &str, lease: StorageLock) -> Result<PolicyMigrationOwner, String> {
    crate::nvram_ownership::DeviceId::parse(nonce)?;
    let bundle = vm_dir_for(id);
    let parent = bundle.join(".policy-migrations");
    let archive = parent.join(nonce);
    let bundle_file = dir_file(&bundle)?;
    let parent_file = dir_file(&parent)?;
    let archive_file = dir_file(&archive)?;
    let bytes = read(&archive.join("plan.json"))?;
    let plan: Plan = serde_json::from_slice(&bytes).map_err(|e| e.to_string())?;
    if plan.schema != 1
        || plan.id != id
        || plan.nonce != nonce
        || serde_json::to_vec(&plan).map_err(|e| e.to_string())? != bytes
    {
        return Err("Invalid canonical policy migration plan".into());
    }
    let old_prefs = read(&archive.join("old.prefs"))?;
    let new_prefs = read(&archive.join("new.prefs"))?;
    validate_original_library(&archive, &plan)?;
    if hash(&old_prefs) != plan.old_prefs_sha256 || hash(&new_prefs) != plan.new_prefs_sha256 {
        return Err("Policy archive provenance mismatch".into());
    }
    let (expected_profile, expected_prefs) = expected(&plan.old_raw, &old_prefs)?;
    if serde_json::to_value(expected_profile).map_err(|e| e.to_string())? != plan.new_typed
        || expected_prefs.serialize().as_bytes() != new_prefs
    {
        return Err("Policy destination is not the exact known normalizer output".into());
    }
    let owner = PolicyMigrationOwner {
        lease,
        bundle,
        parent,
        archive,
        bundle_file,
        parent_file,
        archive_file,
        plan,
        bytes,
        old_prefs,
        new_prefs,
    };
    owner.validate()?;
    Ok(owner)
}
pub(super) fn start(id: &str) -> Result<VmProfile, String> {
    let initial = load_manifest();
    if !initial.iter().any(|p| p.id == id) {
        return Err("Profile not found for explicit migration".into());
    }
    let lease = lock_storage(id)?;
    let bundle = vm_dir_for(id);
    crate::nvram_ownership::require_legacy_bundle(&bundle, "Policy migration")?;
    migrate_library_manifest_format()?;
    let snapshot = load_manifest();
    let raw = snapshot
        .raw_record(id)
        .ok_or("Missing actual policy profile")?;
    let old_shape = fs::symlink_metadata(bundle.join("prefs")).map_err(|e| e.to_string())?;
    let old_prefs = read(&bundle.join("prefs"))?;
    let after_read = fs::symlink_metadata(bundle.join("prefs")).map_err(|e| e.to_string())?;
    if old_shape.dev() != after_read.dev()
        || old_shape.ino() != after_read.ino()
        || old_shape.len() != after_read.len()
        || old_shape.mtime() != after_read.mtime()
        || old_shape.mtime_nsec() != after_read.mtime_nsec()
    {
        return Err("Prefs identity changed during source capture".into());
    }
    if old_prefs.len() > 1024 * 1024 {
        return Err("Prefs exceed bounded policy migration input".into());
    }
    let (profile, prefs) = expected(raw, &old_prefs)?;
    let new_prefs = prefs.serialize().into_bytes();
    let old_typed = serde_json::to_value(snapshot.iter().find(|p| p.id == id).unwrap())
        .map_err(|e| e.to_string())?;
    let new_typed = serde_json::to_value(&profile).map_err(|e| e.to_string())?;
    if old_typed == new_typed && old_prefs == new_prefs {
        return Ok(profile);
    }
    let nonce = crate::nvram_ownership::DeviceId::random()
        .map_err(|e| e.to_string())?
        .as_str()
        .to_string();
    let parent = bundle.join(".policy-migrations");
    match fs::create_dir(&parent) {
        Ok(()) => sync(&bundle)?,
        Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => (),
        Err(e) => return Err(e.to_string()),
    };
    let parent_file = dir_file(&parent)?;
    let archive = parent.join(&nonce);
    fs::create_dir(&archive).map_err(|e| e.to_string())?;
    sync(&parent)?;
    let archive_file = dir_file(&archive)?;
    let bundle_file = dir_file(&bundle)?;
    let source = snapshot
        .original_bytes()
        .ok_or("No source manifest for policy migration")?;
    write(&archive.join("old.library.json"), source)?;
    write(&archive.join("old.prefs"), &old_prefs)?;
    write(&archive.join("new.prefs"), &new_prefs)?;
    write(&archive.join("active.prefs"), &new_prefs)?;
    let bm = bundle_file.metadata().map_err(|e| e.to_string())?;
    let pm = parent_file.metadata().map_err(|e| e.to_string())?;
    let am = archive_file.metadata().map_err(|e| e.to_string())?;
    let lm = fs::symlink_metadata(bundle.join(".storage.lock")).map_err(|e| e.to_string())?;
    let om = old_shape;
    let named_old = fs::symlink_metadata(bundle.join("prefs")).map_err(|e| e.to_string())?;
    if named_old.dev() != om.dev() || named_old.ino() != om.ino() {
        return Err("Prefs inode changed during policy preparation".into());
    }
    let nm = fs::symlink_metadata(archive.join("active.prefs")).map_err(|e| e.to_string())?;
    let plan = Plan {
        schema: 1,
        id: id.into(),
        nonce: nonce.clone(),
        incarnation: snapshot
            .incarnation(id)
            .ok_or("Missing profile incarnation")?
            .into(),
        source_library_sha256: hash(source),
        old_raw: raw.clone(),
        old_typed,
        new_typed,
        old_prefs_sha256: hash(&old_prefs),
        new_prefs_sha256: hash(&new_prefs),
        bundle_dev: bm.dev(),
        bundle_ino: bm.ino(),
        parent_dev: pm.dev(),
        parent_ino: pm.ino(),
        archive_dev: am.dev(),
        archive_ino: am.ino(),
        lease_dev: lm.dev(),
        lease_ino: lm.ino(),
        old_prefs_dev: om.dev(),
        old_prefs_ino: om.ino(),
        new_prefs_dev: nm.dev(),
        new_prefs_ino: nm.ino(),
    };
    let bytes = serde_json::to_vec(&plan).map_err(|e| e.to_string())?;
    if bytes.len() > 1024 * 1024 {
        return Err("Policy plan exceeds bound; originals retained".into());
    }
    write(&archive.join("plan.json"), &bytes)?;
    sync(&archive)?;
    // The conventional old backup is only an extra copy, never authority. An
    // existing different backup is retained alongside this exact new archive.
    let backup = bundle
        .join("prefs")
        .with_extension("pre-newworld-migration");
    if fs::symlink_metadata(&backup).is_err_and(|e| e.kind() == std::io::ErrorKind::NotFound) {
        write(&backup, &old_prefs)?;
        sync(&bundle)?;
    }
    lease.owns_bundle(&bundle).map_err(|e| e.to_string())?;
    if read(&bundle.join("prefs"))? != old_prefs {
        return Err("Prefs changed during policy preparation".into());
    }
    library::with_commit_lock(&vm_library_dir(), || {
        // Bundle custody was acquired first. Serialize marker publication with
        // all manifest writers; stale policy fields are checked again by finish.
        lease
            .owns_bundle(&bundle)
            .map_err(|e| library::CommitError::BeforePublish(e.to_string()))?;
        write(&bundle.join(MARKER), &bytes).map_err(library::CommitError::BeforePublish)?;
        sync(&bundle).map_err(library::CommitError::BeforePublish)
    })?;
    owner(id, &nonce, lease)?.finish()
}
pub(super) fn resume(id: &str, nonce: &str) -> Result<VmProfile, String> {
    let current = load_manifest();
    if !current.iter().any(|p| p.id == id) {
        return Err("Profile not found for policy resume".into());
    }
    library::require_settled(&vm_library_dir())?;
    let bundle = vm_dir_for(id);
    crate::nvram_ownership::require_no_full_state_transition(&bundle)?;
    let lease = StorageLock::acquire(&bundle).map_err(|e| e.to_string())?;
    crate::nvram_ownership::require_no_full_state_transition(&bundle)?;
    // Resume alone may bypass its OWN policy marker; no NVRAM namespace or
    // unrelated recovery marker becomes authority for a metadata conversion.
    for name in [
        "nvram-state",
        ".nvram-recovery.pending",
        ".nvram-recovery.archive-id",
    ] {
        match fs::symlink_metadata(bundle.join(name)) {
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => (),
            Err(e) => return Err(e.to_string()),
            Ok(_) => return Err("Native/other recovery state refuses legacy policy resume".into()),
        }
    }
    owner(id, nonce, lease)?.finish()
}
