//! One private inbox per emulator process. No grant ever comes from a VM bundle.
mod update_cache;
pub use update_cache::UpdateSource;
use std::{
    fs,
    io::{self, Read, Write},
    os::unix::fs::{DirBuilderExt, MetadataExt, OpenOptionsExt},
    path::{Path, PathBuf},
    sync::atomic::{AtomicU64, Ordering},
    time::{SystemTime, UNIX_EPOCH},
};
const REPORT: &str = "SheepDisk.txt";
pub struct Session {
    pub path: PathBuf,
    epoch: u64,
    ready: bool,
}
#[derive(serde::Serialize, Debug)]
pub struct Status {
    pub(crate) token: String,
    pub(crate) ready: bool,
    pub(crate) mode: String,
    pub(crate) report: Option<PathBuf>,
    pub depot: bool,
    pub updates: bool,
    pub runtime: bool,
    pub unclassic_disk_attached: bool,
    pub private_updates: bool,
}
fn private(path: &Path, directory: bool) -> io::Result<()> {
    let m = fs::symlink_metadata(path)?;
    if (if directory {
        m.is_dir()
    } else {
        m.is_file() && m.nlink() == 1
    }) && m.mode() & 0o077 == 0
        && m.uid() == unsafe { libc::geteuid() }
    {
        Ok(())
    } else {
        Err(io::Error::other("Unsafe guest service permissions"))
    }
}
fn write_new(path: &Path, data: &[u8]) -> io::Result<()> {
    let mut f = fs::OpenOptions::new()
        .write(true)
        .create_new(true)
        .mode(0o600)
        .open(path)?;
    if let Err(e) = f.write_all(data).and_then(|_| f.sync_all()) {
        let _ = fs::remove_file(path);
        return Err(e);
    }
    Ok(())
}
// The wall clock can repeat even for successive launches and downloads.
// Session names also scope access tokens, so keep them distinct after cleanup.
fn unique_suffix(now: SystemTime) -> String {
    static NEXT: AtomicU64 = AtomicU64::new(0);
    format!("{}-{}-{}", std::process::id(),
        now.duration_since(UNIX_EPOCH).unwrap_or_default().as_nanos(),
        NEXT.fetch_add(1, Ordering::Relaxed))
}

impl Session {
    pub fn new() -> io::Result<Self> {
        let root = root()?;
        Self::new_in(&root)
    }
    fn new_in(root: &Path) -> io::Result<Self> {
        Self::new_at(root, SystemTime::now())
    }
    fn new_at(root: &Path, now: SystemTime) -> io::Result<Self> {
        fs::create_dir_all(root)?;
        if !fs::symlink_metadata(root)?.is_dir() {
            return Err(io::Error::other("Invalid reports folder"));
        }
        let path = root.join(format!("Run-{}", unique_suffix(now)));
        fs::DirBuilder::new().mode(0o700).create(&path)?;
        private(&path, true)?;
        Ok(Self {
            path,
            epoch: 0,
            ready: false,
        })
    }
    fn revoke(&self) -> io::Result<()> {
        private(&self.path, true)?;
        match fs::remove_file(self.path.join("allow")) {
            Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(()),
            r => r,
        }
    }
    pub fn observe(&mut self, line: &str) -> io::Result<()> {
        if line.starts_with(super::SAMEPID_RESTART_RECEIPT) {
            self.epoch += 1;
            self.revoke()?;
        } else if line == "[STATION-DISK] inbox protocol=1 ready" {
            self.ready = true
        }
        Ok(())
    }
    pub fn request(
        &mut self,
        action: Option<&str>,
        token: Option<&str>,
        folder: Option<&Path>,
    ) -> io::Result<Status> {
        private(&self.path, true)?;
        let current = self.token();
        let grant = self.path.join("allow");
        let report = self.path.join(REPORT);
        if let Some(action) = action {
            if token != Some(current.as_str()) || !self.ready {
                return Err(io::Error::other(
                    "Guest session changed. Check access again.",
                ));
            }
            match action {
                "off" => self.revoke()?,
                "info" | "info+export" => {
                    let tmp = self.path.join("allow.tmp");
                    write_new(&tmp, format!("{action}\n").as_bytes())?;
                    if let Err(e) = fs::rename(&tmp, &grant) {
                        let _ = fs::remove_file(tmp);
                        return Err(e);
                    }
                }
                "save" => {
                    let dest = folder
                        .filter(|p| p.is_absolute() && p.is_dir())
                        .ok_or_else(|| io::Error::other("Select a folder"))?;
                    private(&report, false)?;
                    let mut bytes = Vec::new();
                    fs::OpenOptions::new()
                        .read(true)
                        .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK)
                        .open(&report)?
                        .take(100001)
                        .read_to_end(&mut bytes)?;
                    if bytes.is_empty() || bytes.len() > 100000 {
                        return Err(io::Error::other("Invalid report size"));
                    }
                    write_new(&dest.join(REPORT), &bytes).map_err(|e| {
                        if e.kind() == io::ErrorKind::AlreadyExists {
                            io::Error::other("SheepDisk.txt already exists. Choose another folder.")
                        } else {
                            e
                        }
                    })?;
                    fs::remove_file(&report)?;
                }
                _ => return Err(io::Error::other("Unknown guest service action")),
            }
        }
        let mode = match private(&grant, false) {
            Err(e) if e.kind() == io::ErrorKind::NotFound => "off",
            Err(e) => return Err(e),
            Ok(()) => match fs::read(&grant)?.as_slice() {
                b"info\n" => "info",
                b"info+export\n" => "info+export",
                _ => return Err(io::Error::other("Unexpected guest grant")),
            },
        };
        Ok(Status {
            token: current,
            depot: false,
            updates: false,
            runtime: false,
            unclassic_disk_attached: false,
            private_updates: update_cache::configured(),
            ready: self.ready,
            mode: mode.into(),
            report: private(&report, false).is_ok().then_some(report),
        })
    }
}
impl Drop for Session {
    fn drop(&mut self) {
        if self.revoke().is_ok() {
            for kind in Disc::ALL {
                let _ = fs::remove_file(self.disc(kind));
            }
            let _ = fs::remove_dir(&self.path);
        } // Never discard an unsaved report.
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    fn session() -> Session {
        Session::new_in(&std::env::temp_dir()).unwrap()
    }
    #[test]
    fn isolated_library_owns_guest_reports_and_depot_paths() {
        let sandbox = session();
        crate::vm::test_with_library_root(&sandbox.path, || {
            let dir = sandbox.path.join("Guest Reports");
            assert_eq!(root().unwrap(), dir);
            let run = Session::new().unwrap();
            assert_eq!(run.path.parent(), Some(dir.as_path()));
            assert!(is_session_disc(&run.disc(Disc::Depot)));
            assert!(is_session_disc(&run.disc(Disc::Updates)));
            assert!(is_session_disc(&run.disc(Disc::Runtime)));
            assert!(!is_session_disc(&run.path.join("other.dsk")));
            assert!(!is_session_disc(&sandbox.disc(Disc::Depot)));
            drop(run);
            fs::remove_dir(dir).unwrap();
        });
    }

    #[test]
    fn permission_requires_ready_and_current_run() {
        let mut s = session();
        let initial = s.request(None, None, None).unwrap();
        let token = Some(initial.token.as_str());
        assert_eq!(initial.mode, "off");
        assert!(s.request(Some("info"), token, None).is_err());
        s.observe("[STATION-DISK] inbox protocol=1 ready").unwrap();
        for mode in ["info", "info+export", "off", "info"] {
            assert_eq!(s.request(Some(mode), token, None).unwrap().mode, mode);
        }
        s.observe(crate::SAMEPID_RESTART_RECEIPT).unwrap();
        assert!(s.request(Some("info"), token, None).is_err());
        assert_eq!(s.request(None, None, None).unwrap().mode, "off");
    }
    #[test]
    fn save_is_exclusive_and_unsaved_reports_survive_shutdown() {
        let mut s = session();
        let dest = session();
        s.observe("[STATION-DISK] inbox protocol=1 ready").unwrap();
        let status = s.request(None, None, None).unwrap();
        let token = Some(status.token.as_str());
        let report = s.path.join(REPORT);
        let out = dest.path.join(REPORT);
        write_new(&out, b"old").unwrap();
        std::os::unix::fs::symlink(&out, &report).unwrap();
        assert!(s.request(Some("save"), token, Some(&dest.path)).is_err());
        fs::remove_file(&report).unwrap();
        write_new(&report, b"new").unwrap();
        assert!(s.request(Some("save"), token, Some(&dest.path)).is_err());
        assert_eq!(fs::read(&out).unwrap(), b"old");
        fs::remove_file(&out).unwrap();
        assert!(s
            .request(Some("save"), token, Some(&dest.path))
            .unwrap()
            .report
            .is_none());
        assert_eq!(fs::read(&out).unwrap(), b"new");
        fs::remove_file(&out).unwrap();
        write_new(&report, b"pending").unwrap();
        s.request(Some("info"), token, None).unwrap();
        let path = s.path.clone();
        drop(s);
        assert!(!path.join("allow").exists());
        assert_eq!(fs::read(&report).unwrap(), b"pending");
        fs::remove_file(report).unwrap();
        fs::remove_dir(path).unwrap();
    }
}
#[derive(Clone, Copy, serde::Deserialize, PartialEq, Eq)]
#[serde(rename_all = "lowercase")]
pub enum Disc {
    Depot,
    Updates,
    Runtime,
}

// The feed suffix pins the source catalog, not the bytes of this HFS image.
// Only the feed builder has the catalog and can check that pin.
fn updates_filename(name: &str) -> bool {
    name == Disc::Updates.filename()
        || name
            .strip_prefix("Sheep Updates-")
            .and_then(|s| s.strip_suffix(".dsk"))
            .is_some_and(|pin| {
                pin.len() == 64 && pin.bytes().all(|b| matches!(b, b'0'..=b'9' | b'a'..=b'f'))
            })
}

impl Disc {
    const ALL: [Self; 3] = [Self::Depot, Self::Updates, Self::Runtime];

    fn filename(self) -> &'static str {
        match self {
            Self::Depot => "Sheep Depot.dsk",
            Self::Updates => "Sheep Updates.dsk",
            Self::Runtime => "Runtime Installers.dsk",
        }
    }

    pub fn read(self, path: &Path) -> io::Result<Vec<u8>> {
        match self {
            Self::Depot => read_depot(path),
            Self::Runtime => {
                // system_profile.py lets the owner choose the output basename.
                // Identify the edition from the volume and catalog, never its name.
                if path.extension().and_then(|s| s.to_str()) != Some("dsk") {
                    return Err(io::Error::other("Choose a private .dsk file."));
                }
                let bytes = read_image(path, &[16, 32])?;
                crate::guest_tools::check_runtime_disc(&bytes).map_err(|_| {
                    io::Error::other("Choose a trusted System Profile or Sheep Workshop disc for English Mac OS 9.2.2.")
                })?;
                Ok(bytes)
            }
            Self::Updates => {
                let invalid = || {
                    io::Error::other(
                        "Choose a trusted Sheep Updates disc containing Sheep Update, SheepPkg and Packages.",
                    )
                };
                if !path
                    .file_name()
                    .and_then(|s| s.to_str())
                    .is_some_and(updates_filename)
                {
                    return Err(invalid());
                }
                let bytes = read_image(path, &[8])?;
                crate::guest_tools::check_updates_disc(&bytes).map_err(|_| invalid())?;
                Ok(bytes)
            }
        }
    }
}

fn root() -> io::Result<PathBuf> {
    // Foundation's test home does not redirect dirs::data_dir(). Keep both
    // session creation and recognition inside the selected test library.
    if let Some(library) = crate::vm::overridden_library_dir() {
        return Ok(library.join("Guest Reports"));
    }
    Ok(dirs::data_dir()
        .ok_or_else(|| io::Error::other("No application support directory"))?
        .join("SheepStation/Guest Reports"))
}

pub fn is_session_disc(path: &Path) -> bool {
    let Ok(root) = root() else { return false };
    let Ok(relative) = path.strip_prefix(root) else {
        return false;
    };
    let mut parts = relative.iter();
    matches!(parts.next().and_then(|s|s.to_str()),Some(name) if name.starts_with("Run-"))
        && parts
            .next()
            .is_some_and(|name| Disc::ALL.iter().any(|kind| name == kind.filename()))
        && parts.next().is_none()
}

// A content address catches damaged media. Authenticity depends on the trusted
// host catalog used to create it. Never take a URL or a file name from the guest.
pub fn read_depot(path: &Path) -> io::Result<Vec<u8>> {
    use sha2::{Digest, Sha256};
    let invalid = || {
        io::Error::other("Choose a trusted Sheep Depot disc with its original SHA-256 filename.")
    };
    let bytes = read_image(path, &[16])?;
    if &bytes[..2] != b"ER"
        || &bytes[512..514] != b"PM"
        || &bytes[560..569] != b"Apple_HFS"
        || &bytes[33792..33794] != b"BD"
        || &bytes[33828..33840] != b"\x0bSheep Depot"
    {
        return Err(invalid());
    }
    let expected = format!("Sheep Depot-{:x}.dsk", Sha256::digest(&bytes));
    if path.file_name().and_then(|s| s.to_str()) != Some(expected.as_str()) {
        return Err(invalid());
    }
    Ok(bytes)
}

// Only pass the checked snapshot to the emulator. Never reopen the selected path.
fn read_image(path: &Path, volumes_mib: &[usize]) -> io::Result<Vec<u8>> {
    if !path.is_absolute() || !fs::symlink_metadata(path)?.is_file() {
        return Err(io::Error::other("Choose a local file, not a link."));
    }
    let file = fs::OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK)
        .open(path)?;
    let metadata = file.metadata()?;
    let size = metadata.len();
    if !metadata.is_file()
        || !volumes_mib
            .iter()
            .any(|mib| size == (mib * 1024 * 1024 + 32768) as u64)
    {
        return Err(io::Error::other("Unexpected disc image size."));
    }
    let mut bytes = Vec::new();
    file.take(size + 1).read_to_end(&mut bytes)?;
    if bytes.len() as u64 != size {
        return Err(io::Error::other("Disc image changed while reading."));
    }
    Ok(bytes)
}

impl Session {
    pub fn disc(&self, kind: Disc) -> PathBuf {
        self.path.join(kind.filename())
    }
    pub fn authorize(&self, token: &str, kind: Disc) -> Result<PathBuf, String> {
        if !self.ready || token != self.token() {
            return Err("Guest session changed. Check access again.".into());
        }
        private(&self.path, true).map_err(|e| e.to_string())?;
        Ok(self.disc(kind))
    }
    fn token(&self) -> String {
        format!(
            "{}-{}",
            self.path.file_name().unwrap().to_string_lossy(),
            self.epoch
        )
    }
    pub fn allow_shared_root(&self, mounted: Option<&str>) -> Result<(), String> {
        if Disc::ALL.iter().any(|&kind| mounted.map(Path::new) == Some(self.disc(kind).as_path())) {
            return Err("Eject the private disc before adding a shared folder.".into());
        }
        Ok(())
    }
    #[cfg(test)]
    fn stage(&self, kind: Disc, bytes: &[u8]) -> io::Result<()> {
        stage(&self.disc(kind), bytes)
    }
}

fn stage(path: &Path, bytes: &[u8]) -> io::Result<()> {
    private(path.parent().ok_or_else(|| io::Error::other("Missing session"))?, true)?;
    // Only called after checking the supervisor's optical drive is empty.
    if private(path, false).is_ok() {
        fs::remove_file(path)?
    }
    write_new(path, bytes)
}

pub fn stage_and_insert(
    path: &Path, bytes: &[u8], insert: impl FnOnce() -> Result<(), String>,
) -> Result<(), String> {
    stage(path, bytes).map_err(|e| e.to_string())?;
    if let Err(error) = insert() {
        if let Err(cleanup) = fs::remove_file(path) {
            return Err(format!("{error} Could not remove the staged disc: {cleanup}"));
        }
        return Err(error);
    }
    Ok(())
}

#[cfg(test)]
#[test]
fn private_media_cleanup_and_shared_root_exclusion() {
    let session = Session::new_in(&std::env::temp_dir()).unwrap();
    for kind in Disc::ALL {
        let path = session.disc(kind);
        assert!(stage_and_insert(&path, b"fixture", || Err("rejected".into())).is_err());
        assert!(!path.exists());
        stage_and_insert(&path, b"fixture", || Ok(())).unwrap();
        assert_eq!(fs::read(&path).unwrap(), b"fixture");
        assert!(session.allow_shared_root(path.to_str()).is_err());
        fs::remove_file(&path).unwrap();
        session.allow_shared_root(None).unwrap();
        session.allow_shared_root(Some("/other/disc")).unwrap();
    }
}

#[cfg(test)]
mod depot_tests {
    use super::*;
    use sha2::{Digest, Sha256};
    #[test]
    fn private_disc_restart_during_validation_cancels_publication() {
        use super::super::{live_optical_preflight, OpticalGuard, SAMEPID_RESTART_RECEIPT};
        let session = std::cell::RefCell::new(Session::new_in(&std::env::temp_dir()).unwrap());
        session.borrow_mut().observe("[STATION-DISK] inbox protocol=1 ready").unwrap();
        let kind = Disc::Updates;
        let token = session.borrow().token();
        let path = session.borrow().authorize(&token, kind).unwrap();
        let authorize = || session.borrow().authorize(&token, kind).map(|_| ());
        let result = stage_and_insert(&path, b"fixture", || {
            live_optical_preflight(Some(OpticalGuard::Private(&authorize)), || Ok(0), || {
                session.borrow_mut().observe(SAMEPID_RESTART_RECEIPT).unwrap();
                Ok(())
            })?;
            panic!("stale disc reached insertion")
        });
        assert!(result.unwrap_err().contains("Guest session changed"));
        assert!(!path.exists());
    }

    #[test]
    fn simultaneous_sessions_keep_distinct_inboxes_and_tokens() {
        let root = std::env::temp_dir();
        let now = SystemTime::now();
        let first = Session::new_at(&root, now).unwrap();
        let second = Session::new_at(&root, now).unwrap();
        assert_ne!(first.path, second.path);
        assert_ne!(first.token(), second.token());
        drop(first);
        private(&second.path, true).unwrap();
    }

    #[test]
    fn runtime_session_keeps_disk_access_off_and_rejects_other_media() {
        let mut s = Session::new_in(&std::env::temp_dir()).unwrap();
        let kind = Disc::Runtime;
        let token = s.token();
        assert!(s.authorize(&token, kind).is_err());
        s.observe("[STATION-DISK] inbox protocol=1 ready").unwrap();
        let disc = s.authorize(&token, kind).unwrap();
        assert_ne!(disc, s.disc(Disc::Updates));
        assert_ne!(disc, s.disc(Disc::Depot));
        s.stage(kind, b"wrong size").unwrap();
        assert!(kind.read(&disc).is_err());
        fs::OpenOptions::new()
            .write(true)
            .open(&disc)
            .unwrap()
            .set_len(16 * 1024 * 1024 + 32768)
            .unwrap();
        assert!(kind.read(&disc).is_err());
        assert_eq!(s.request(None, None, None).unwrap().mode, "off");
        s.observe(super::super::SAMEPID_RESTART_RECEIPT).unwrap();
        assert!(s.authorize(&token, kind).is_err());
        drop(s);
        assert!(!disc.exists());
    }

    #[test]
    fn updates_accept_only_local_and_pinned_catalog_names() {
        assert!(updates_filename("Sheep Updates.dsk"));
        let pin = "0123456789abcdef".repeat(4);
        assert!(updates_filename(&format!("Sheep Updates-{pin}.dsk")));
        for wrong in [
            pin.to_uppercase(),
            "g".repeat(64),
            "0".repeat(63),
            "0".repeat(65),
            String::new(),
        ] {
            assert!(!updates_filename(&format!("Sheep Updates-{wrong}.dsk")));
        }
        for wrong in [
            "Updates.dsk",
            "Sheep Updates.DSK",
            "Sheep Updates.dsk.bak",
            "Upgrade.dsk",
        ] {
            assert!(!updates_filename(wrong));
        }
    }

    #[test]
    fn updates_are_private_and_reject_wrong_media_and_stale_sessions() {
        let mut s = Session::new_in(&std::env::temp_dir()).unwrap();
        let kind = Disc::Updates;
        let token = s.token();
        assert!(s.authorize(&token, kind).is_err());
        s.observe("[STATION-DISK] inbox protocol=1 ready").unwrap();
        let disc = s.authorize(&token, kind).unwrap();
        assert_ne!(disc, s.disc(Disc::Depot));
        s.stage(kind, b"short").unwrap();
        assert!(kind.read(&disc).is_err());
        assert_eq!(s.request(None, None, None).unwrap().mode, "off");
        fs::remove_file(&disc).unwrap();
        let dummy = s.path.join("untrusted.dsk");
        fs::File::create(&dummy)
            .unwrap()
            .set_len(8 * 1024 * 1024 + 32768)
            .unwrap();
        std::os::unix::fs::symlink(&dummy, &disc).unwrap();
        assert!(kind.read(&disc).is_err());
        fs::rename(&dummy, &disc).unwrap();
        assert!(kind.read(&disc).is_err());
        s.observe(super::super::SAMEPID_RESTART_RECEIPT).unwrap();
        assert!(s.authorize(&token, kind).is_err());
        drop(s);
        assert!(!disc.exists());
    }

    #[test]
    #[ignore = "requires a privately built Sheep Updates.dsk"]
    fn check_local_updates_image() {
        let path = PathBuf::from(std::env::var_os("SHEEP_UPDATES_IMAGE").unwrap());
        let bytes = Disc::Updates.read(&path).unwrap();
        assert!(Disc::Depot.read(&path).is_err());
        for item in [
            b"APPLSUd1".as_slice(), b"APPLShP1", b"SheepPkg", b"Packages", b"Monitor 2.shp",
        ] {
            let mut damaged = bytes.clone();
            for offset in bytes
                .windows(item.len())
                .enumerate()
                .filter_map(|(i, w)| (w == item).then_some(i))
            {
                damaged[offset] ^= 1;
            }
            assert!(crate::guest_tools::check_updates_disc(&damaged).is_err());
        }
    }

    #[test]
    fn depot_is_a_separate_session_capability() {
        let mut s = Session::new_in(&std::env::temp_dir()).unwrap();
        let token = s.token();
        assert!(s.authorize(&token, Disc::Depot).is_err());
        s.observe("[STATION-DISK] inbox protocol=1 ready").unwrap();
        let disc = s.authorize(&token, Disc::Depot).unwrap();
        let mut data = vec![0; 16 * 1024 * 1024 + 32768];
        data[..2].copy_from_slice(b"ER");
        data[512..514].copy_from_slice(b"PM");
        data[560..569].copy_from_slice(b"Apple_HFS");
        data[33792..33794].copy_from_slice(b"BD");
        data[33828..33840].copy_from_slice(b"\x0bSheep Depot");
        let source = s
            .path
            .join(format!("Sheep Depot-{:x}.dsk", Sha256::digest(&data)));
        write_new(&source, &data).unwrap();
        s.stage(Disc::Depot, &read_depot(&source).unwrap()).unwrap();
        data[66000] ^= 1;
        fs::write(&source, &data).unwrap();
        assert!(read_depot(&source).is_err());
        assert_ne!(fs::read(&disc).unwrap(), data);
        fs::remove_file(&source).unwrap();
        std::os::unix::fs::symlink(&disc, &source).unwrap();
        assert!(read_depot(&source).is_err());
        fs::remove_file(source).unwrap();
        assert_eq!(s.request(None, None, None).unwrap().mode, "off");
        s.observe(super::super::SAMEPID_RESTART_RECEIPT).unwrap();
        assert!(s.authorize(&token, Disc::Depot).is_err());
        drop(s);
        assert!(!disc.exists());
        assert!(!is_session_disc(Path::new("/other/Run-x/Sheep Depot.dsk")));
    }
}
