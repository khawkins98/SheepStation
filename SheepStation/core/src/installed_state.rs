//! What SheepStation has really installed on a Mac's disk (#333).
//!
//! A receipt says what an install once wrote. A disk backup or snapshot restore changes the
//! disk without touching the receipts, so a receipt alone proves nothing. This module compares
//! receipts with the files on the disk before anything relies on them:
//!
//! - A receipt counts only when at least one of its files is on the disk with the same contents
//!   in both forks. Labels, other Finder flags and locks are ignored. The current OS receipt also
//!   counts when an app from the same disc does.
//! - Receipts that no longer match move to `sheeppkg-v2-retired/`, so a later restore of the
//!   newer disk can bring them back. A retired receipt counts only for a file that nothing else
//!   explains: not one that the current version has too, and not one that an upgrade can leave
//!   behind, such as a desktop picture. An old startup picture counts only when every file that
//!   speaks for the current version is in the old one too.
//! - An unverified OS setup suppresses OS receipts even after restoring the unfinished
//!   disk or switching to Faithful. Only successful adoption clears the attempt.
//! - A disk that cannot be read is an error, never "nothing is installed".
//!
//! What this does not establish: that an app or OS is complete or unmodified. Callers that
//! remove or replace files check each file themselves.

use std::collections::BTreeMap;
use std::path::{Path, PathBuf};

use crate::hfs_receipt::{CatalogItem, FileDiskReader, HfsPlusVolume};
use crate::hfsplus_pkg_fs;
use crate::mac_roman;
use crate::package_install::{
    self, InstalledPayloadRecord, PackageInstalledReceipt, SHEEPPKG_V2_RECEIPT_SCHEMA,
};
use crate::sheeppkg_v2::{
    sha256_hex, FinderMetadata, SheepStationOsVersion, SHEEPSTATION_OS_PACKAGE_ID,
};
use crate::vm::{self, StorageLock, VmProfile};

pub const RETIRED_RECEIPTS_DIR: &str = "sheeppkg-v2-retired";

/// Where the OS package puts pictures, folded.
pub(crate) const STARTUP_PICTURE: &str = "/system folder/startupscreen";
pub(crate) const DESKTOP_PICTURES: &str = "/system folder/appearance/desktop pictures/";

/// Finder sets this the first time it shows a file, so it is not a user's change.
const K_HAS_BEEN_INITED: u16 = 0x0100;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) enum FileState {
    /// Nothing has this name.
    Absent,
    /// Both forks, type, creator and Finder flags are as installed.
    Intact,
    /// Contents are as installed; the user locked the file or changed a label or another Finder
    /// flag.
    Marked,
    /// Something else is here: an edited file, another version, or a folder.
    Changed,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) enum FolderState {
    Missing,
    Folder,
    NotAFolder,
}

/// Read-only view of the HFS+ volume that packages are installed on.
pub(crate) struct DiskView {
    reader: FileDiskReader,
    volume: HfsPlusVolume,
    items: Vec<CatalogItem>,
}

impl DiskView {
    pub(crate) fn open(disk: &Path) -> Result<Self, String> {
        let mut reader = FileDiskReader::open(disk)?;
        let (start, count) = hfsplus_pkg_fs::locate_hfsplus_partition(&mut reader)?;
        let mut volume = HfsPlusVolume::open(&mut reader, start, count, true)?;
        let items = volume.catalog_inventory(&mut reader)?;
        Ok(Self { reader, volume, items })
    }

    /// Adoption requires a clean stopped volume and readable, nonempty system forks.
    /// This proves structural completeness only, not the identity of Apple's installation.
    pub(crate) fn verify_guest_baseline(&mut self) -> Result<(), String> {
        use crate::hfs_receipt::DiskReader;
        let header = self
            .reader
            .read_at(self.volume.base + 1024, 512, "HFS+ header")?;
        let attrs = crate::hfs_receipt::be32(&header, 4)?;
        if header[..4] != [0x48, 0x2b, 0, 4] || attrs & (1 << 8) == 0 || attrs & (1 << 11) != 0 {
            return Err("The target HFS+ volume was not cleanly unmounted.".into());
        }
        for path in [
            "/System Folder/System",
            "/System Folder/Finder",
            "/System Folder/Mac OS ROM",
        ] {
            let index = self
                .find(path)
                .ok_or_else(|| format!("Incomplete system: missing {path}"))?;
            let item = self.items[index].clone();
            let df = item
                .data_fork
                .as_ref()
                .ok_or("System destination is not a file")?;
            let rf = item
                .resource_fork
                .as_ref()
                .ok_or("Missing system resource fork")?;
            if df.size == 0 || (path.ends_with("/System") && rf.size == 0) {
                return Err(format!("Incomplete system forks: {path}"));
            }
            for (fork, kind) in [(df, 0), (rf, 255)] {
                self.volume
                    .read_fork_fact(&mut self.reader, item.cnid, kind, fork, path)?;
            }
        }
        Ok(())
    }

    /// The file or folder at `path`, matching names the way HFS+ does.
    fn find(&self, path: &str) -> Option<usize> {
        let mut parent = 2u32;
        let mut found = None;
        for segment in path.strip_prefix('/')?.split('/') {
            let folded = mac_roman::hfsplus_fold_name(segment);
            let index = self.items.iter().position(|item| {
                item.parent_cnid == parent && mac_roman::hfsplus_fold_name(&item.name) == folded
            })?;
            parent = self.items[index].cnid;
            found = Some(index);
        }
        found
    }

    pub(crate) fn folder_state(&self, path: &str) -> FolderState {
        match self.find(path) {
            None => FolderState::Missing,
            Some(index) if self.items[index].is_folder => FolderState::Folder,
            Some(_) => FolderState::NotAFolder,
        }
    }

    /// Compare one recorded file with the disk. Sizes are compared before contents, so a large
    /// file that took the name is never read.
    pub(crate) fn state_of(&mut self, want: &InstalledPayloadRecord) -> Result<FileState, String> {
        let Some(index) = self.find(&want.install_path) else {
            return Ok(FileState::Absent);
        };
        let item = self.items[index].clone();
        let (Some(data), Some(resource)) = (&item.data_fork, &item.resource_fork) else {
            return Ok(FileState::Changed);
        };
        if data.size != want.data_fork_bytes
            || resource.size != want.resource_fork_bytes
            || item.file_type != FinderMetadata::parse_fourcc(&want.file_type, "type")?
            || item.file_creator != FinderMetadata::parse_fourcc(&want.creator, "creator")?
        {
            return Ok(FileState::Changed);
        }
        for (fork, kind, digest) in [
            (data, 0u8, &want.data_fork_sha256),
            (resource, 255u8, &want.resource_fork_sha256),
        ] {
            let bytes =
                self.volume
                    .read_fork_fact(&mut self.reader, item.cnid, kind, fork, &want.install_path)?;
            if sha256_hex(&bytes) != *digest {
                return Ok(FileState::Changed);
            }
        }
        // The same rule as `hfsplus_pkg_fs::remove_file`, which must accept every intact file.
        let same_flags = item.fd_flags == want.fd_flags
            || item.fd_flags == want.fd_flags | K_HAS_BEEN_INITED;
        if same_flags && !item.locked {
            Ok(FileState::Intact)
        } else {
            Ok(FileState::Marked)
        }
    }
}

fn unreadable(detail: &str) -> String {
    format!(
        "SheepStation could not read this Mac's disk to check which SheepStation OS and apps are \
         on it, so nothing was changed. Start the Mac, shut it down from the Special menu and try \
         again. If that does not help, restore a disk backup. (Details: {detail})"
    )
}

fn json_stems(dir: &Path) -> Result<Vec<String>, String> {
    let entries = match std::fs::read_dir(dir) {
        Ok(entries) => entries,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(Vec::new()),
        Err(e) => return Err(format!("cannot read {}: {e}", dir.display())),
    };
    let mut stems = Vec::new();
    for entry in entries {
        let path = entry.map_err(|e| e.to_string())?.path();
        if path.extension().and_then(|s| s.to_str()) == Some("json") {
            let stem = path.file_stem().and_then(|s| s.to_str());
            stems.push(stem.ok_or("invalid receipt filename")?.to_string());
        }
    }
    stems.sort();
    Ok(stems)
}

/// The receipts in `sheeppkg-v2-installed/` as written, without looking at the disk.
fn load_recorded(vm_dir: &Path) -> Result<BTreeMap<String, PackageInstalledReceipt>, String> {
    let mut out = BTreeMap::new();
    for id in json_stems(&package_install::installed_receipts_dir(vm_dir))? {
        if let Some(receipt) = package_install::load_installed_receipt(vm_dir, &id)? {
            out.insert(id, receipt);
        }
    }
    Ok(out)
}

pub fn retired_receipts_dir(vm_dir: &Path) -> PathBuf {
    vm_dir.join(RETIRED_RECEIPTS_DIR)
}

/// Retired receipts are only candidates, so one that cannot be read is skipped.
fn load_retired(vm_dir: &Path) -> Result<Vec<PackageInstalledReceipt>, String> {
    let dir = retired_receipts_dir(vm_dir);
    let mut out = Vec::new();
    for stem in json_stems(&dir)? {
        let Ok(bytes) = std::fs::read(dir.join(format!("{stem}.json"))) else {
            continue;
        };
        if let Ok(receipt) = serde_json::from_slice::<PackageInstalledReceipt>(&bytes) {
            if receipt.schema == SHEEPPKG_V2_RECEIPT_SCHEMA {
                out.push(receipt);
            }
        }
    }
    Ok(out)
}

/// Keep a copy of `receipt` in case the disk it describes is restored later. The name depends
/// only on what was installed, so keeping the same install twice writes one file.
pub(crate) fn keep_retired_copy(
    vm_dir: &Path,
    receipt: &PackageInstalledReceipt,
) -> Result<(), String> {
    let identity = serde_json::to_vec(&(
        &receipt.package_id,
        &receipt.version,
        &receipt.image_sha256,
        &receipt.payloads,
    ))
    .map_err(|e| e.to_string())?;
    let dir = retired_receipts_dir(vm_dir);
    let name = format!("{}.{}.json", receipt.package_id, &sha256_hex(&identity)[..16]);
    package_install::publish_json_atomic(&dir, &dir.join(name), receipt, "retired-receipt")
}

/// How many of the receipt's files are on the disk, or `None` when they do not show that the
/// package is there. `current` is the receipt that a retired one competes with.
fn files_present(
    disk: &mut DiskView,
    receipt: &PackageInstalledReceipt,
    retired: bool,
    current: Option<&PackageInstalledReceipt>,
) -> Result<Option<usize>, String> {
    let is_os = receipt.package_id == SHEEPSTATION_OS_PACKAGE_ID;
    let (mut present, mut proof, mut old_startup_picture) = (0, false, false);
    for payload in &receipt.payloads {
        let state = disk.state_of(payload)?;
        if matches!(state, FileState::Intact | FileState::Marked) {
            present += 1;
            // An upgrade also leaves an OS file that is labelled or locked, but never a part of
            // an app.
            let left_behind = is_os && (is_picture(payload) || state == FileState::Marked);
            let shared = current.is_some_and(|c| c.payloads.contains(payload));
            proof |= !retired || !(left_behind || shared);
            old_startup_picture |=
                !shared && state == FileState::Intact && is_startup_picture(payload);
        }
    }
    // An upgrade replaces an untouched startup picture. The old one therefore does show the old
    // release when all that speaks for the current one is files that both have. An old desktop
    // picture never does, because upgrades leave it behind.
    if let (true, false, Some(current)) = (old_startup_picture, proof, current) {
        let mut held = Vec::new();
        for payload in &current.payloads {
            if matches!(disk.state_of(payload)?, FileState::Intact | FileState::Marked) {
                held.push(payload);
            }
        }
        proof = !held.is_empty() && held.iter().all(|p| receipt.payloads.contains(p));
    }
    Ok(proof.then_some(present))
}

/// Upgrades leave desktop pictures behind, and a startup picture is what people put back
/// themselves, so an old one does not show that the old release is there.
fn is_picture(payload: &InstalledPayloadRecord) -> bool {
    is_startup_picture(payload)
        || mac_roman::hfsplus_fold_name(&payload.install_path).starts_with(DESKTOP_PICTURES)
}

fn is_startup_picture(payload: &InstalledPayloadRecord) -> bool {
    mac_roman::hfsplus_fold_name(&payload.install_path) == STARTUP_PICTURE
}

fn on_disk(
    profile: &VmProfile,
    vm_dir: &Path,
    recorded: &BTreeMap<String, PackageInstalledReceipt>,
) -> Result<BTreeMap<String, PackageInstalledReceipt>, String> {
    let mut retired = load_retired(vm_dir)?;
    // Two retired receipts can match equally well. Take the older version: calling a disk too old
    // costs a repeated upgrade, but calling it too new would refuse the one it needs.
    retired.sort_by(|a, b| {
        let version = |r| comparable_version(r).unwrap_or_default();
        crate::app_updater::compare_semver(&version(a), &version(b))
            .unwrap_or(std::cmp::Ordering::Equal)
    });
    if recorded.is_empty() && retired.is_empty() {
        return Ok(BTreeMap::new());
    }
    let path = vm::owned_newworld_disk(profile).map_err(|e| unreadable(&e))?;
    let disk_name = path
        .file_name()
        .and_then(|s| s.to_str())
        .ok_or_else(|| unreadable("managed disk has invalid filename"))?
        .to_string();
    let mut disk = DiskView::open(&path).map_err(|e| unreadable(&e))?;

    // Take the receipt with the largest share of its files on the disk. Two versions of one
    // package share files, so a match alone does not say which one this is. On a tie the
    // current receipt wins: deleting a Read Me must not turn 9.3 back into Beta 1.
    let unverified = profile.unverified_os93_setup().is_some();
    let mut best: BTreeMap<String, (usize, PackageInstalledReceipt)> = BTreeMap::new();
    for (receipt, is_retired) in
        recorded.values().map(|r| (r, false)).chain(retired.iter().map(|r| (r, true)))
    {
        // During explicit setup even an intact old file can be a partial second install.
        // Only stopped-disk adoption may certify it; app receipts retain their usual rules.
        if unverified && receipt.package_id == SHEEPSTATION_OS_PACKAGE_ID {
            continue;
        }
        let current = recorded.get(&receipt.package_id).filter(|_| is_retired);
        let Some(present) = files_present(&mut disk, receipt, is_retired, current)
            .map_err(|e| unreadable(&e))?
        else {
            continue;
        };
        let better = best.get(&receipt.package_id).is_none_or(|(most, held)| {
            present * held.payloads.len() > most * receipt.payloads.len()
        });
        if better {
            best.insert(receipt.package_id.clone(), (present, receipt.clone()));
        }
    }
    // One disc installs its OS and its apps in one step. An app from that disc therefore proves
    // the OS too, even when the user deleted every cosmetic file the OS package came with. A
    // retired OS receipt gets no such help: its disk was replaced, and people copy apps back.
    if !unverified && !best.contains_key(SHEEPSTATION_OS_PACKAGE_ID) {
        let same_disc = recorded.get(SHEEPSTATION_OS_PACKAGE_ID).filter(|os| {
            best.values().any(|(_, app)| app.image_sha256 == os.image_sha256)
        });
        if let Some(os) = same_disc {
            best.insert(os.package_id.clone(), (0, os.clone()));
        }
    }
    Ok(best
        .into_iter()
        .map(|(id, (_, mut receipt))| {
            receipt.vm_id = profile.id.clone();
            receipt.disk_name = disk_name.clone();
            (id, receipt)
        })
        .collect())
}

/// The installed version in the form dependencies are compared in.
pub(crate) fn comparable_version(receipt: &PackageInstalledReceipt) -> Result<String, String> {
    if receipt.package_id == SHEEPSTATION_OS_PACKAGE_ID {
        return Ok(SheepStationOsVersion::from_receipt(&receipt.version)?.semver());
    }
    Ok(receipt.version.clone())
}

pub fn versions_of(
    installed: &BTreeMap<String, PackageInstalledReceipt>,
) -> Result<BTreeMap<String, String>, String> {
    installed.iter().map(|(id, receipt)| Ok((id.clone(), comparable_version(receipt)?))).collect()
}

/// The packages whose files are on the disk now. Reads only; the Mac must be stopped.
pub fn installed_on_disk(
    profile: &VmProfile,
    vm_dir: &Path,
) -> Result<BTreeMap<String, PackageInstalledReceipt>, String> {
    on_disk(profile, vm_dir, &load_recorded(vm_dir)?)
}

/// The packages recorded for this Mac and its current disk. For showing the state of a running
/// Mac, whose disk cannot be read safely. Never use it to allow a change.
pub fn recorded_for_display(
    profile: &VmProfile,
    vm_dir: &Path,
) -> Result<BTreeMap<String, PackageInstalledReceipt>, String> {
    let mut recorded = load_recorded(vm_dir)?;
    if !recorded.is_empty() {
        let disk = vm::owned_newworld_disk(profile)?;
        let name = disk.file_name().and_then(|s| s.to_str());
        recorded.retain(|_, r| r.vm_id == profile.id && Some(r.disk_name.as_str()) == name);
    }
    if profile.unverified_os93_setup().is_some() {
        recorded.remove(SHEEPSTATION_OS_PACKAGE_ID);
    }
    Ok(recorded)
}

/// Make `sheeppkg-v2-installed/` say what the disk holds. The result depends only on the disk
/// and the receipts, and every receipt is kept before it is replaced or deleted, so an
/// interrupted run is finished by the next one. Settle the package journal first.
pub(crate) fn reconcile(
    profile: &VmProfile,
    vm_dir: &Path,
) -> Result<BTreeMap<String, PackageInstalledReceipt>, String> {
    let recorded = load_recorded(vm_dir)?;
    let actual = on_disk(profile, vm_dir, &recorded)?;
    for (id, old) in &recorded {
        let same_install = actual.get(id).is_some_and(|new| {
            (&new.version, &new.image_sha256, &new.payloads)
                == (&old.version, &old.image_sha256, &old.payloads)
        });
        if !same_install {
            keep_retired_copy(vm_dir, old)?;
        }
    }
    for (id, receipt) in &actual {
        if recorded.get(id) != Some(receipt) {
            package_install::publish_receipt(vm_dir, receipt, "rebind-receipt")?;
        }
    }
    for id in recorded.keys().filter(|id| !actual.contains_key(*id)) {
        package_install::delete_receipt(vm_dir, id)?;
    }
    Ok(actual)
}

/// [`reconcile`] for callers that hold the Mac's storage lease.
pub fn reconcile_installed_packages(
    profile: &VmProfile,
    vm_dir: &Path,
    lease: &StorageLock,
) -> Result<BTreeMap<String, PackageInstalledReceipt>, String> {
    lease.owns_bundle(vm_dir).map_err(|e| e.to_string())?;
    reconcile(profile, vm_dir)
}
