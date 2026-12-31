//! What an Upgrade Disc does with each file on the Mac (#333).
//!
//! SheepStation replaces only files it installed itself and that nobody has touched since:
//!
//! - An app is all or nothing. A newer version replaces the old one when every file of the old
//!   one that is still there is unmodified. Otherwise the old app stays whole.
//! - An app that already has the disc's version gets back the files that are gone.
//! - The OS package is decided file by file, because its files do not depend on each other.
//! - A file the user edited, labelled or locked, or that SheepStation did not install, is never
//!   written over. The plan has a sentence for each one. It stops the upgrade only when the OS
//!   package needs the app that stays old because of it.
//!
//! Planning only reads the disk. The caller applies the plan to a staged copy under the package
//! journal, so an interrupted upgrade leaves the whole old state or the whole new one.
//!
//! What this does not establish: which files a user is meant to change. An Upgrade Disc has no
//! mark for that, so a changed picture is treated the same as a damaged one: it is left alone.

use std::cmp::Ordering;
use std::collections::{BTreeMap, HashSet};
use std::path::Path;

use crate::app_updater::compare_semver;
use crate::installed_state::{self, DiskView, FileState, FolderState, DESKTOP_PICTURES};
use crate::mac_roman::hfsplus_fold_name;
use crate::package_install::{self, InstalledPayloadRecord, PackageInstalledReceipt};
use crate::sheeppkg_v2::{
    UpgradeDiscEntry, VerifiedPayload, VerifiedUpgradePackage, SHEEPSTATION_OS_PACKAGE_ID,
};
use crate::upgrade_disc::{app_title, package_title};

pub(crate) struct UpgradePlan<'a> {
    /// Files of older versions to take away first. All are as SheepStation installed them.
    pub(crate) remove: Vec<InstalledPayloadRecord>,
    pub(crate) packages: Vec<PlannedPackage<'a>>,
    /// What is left as it was and why, one sentence each, for the user.
    pub(crate) notes: Vec<String>,
}

pub(crate) struct PlannedPackage<'a> {
    pub(crate) entry: &'a UpgradeDiscEntry,
    pub(crate) write: Vec<&'a VerifiedPayload>,
    /// What the receipt lists: the files to write, and those that are already there.
    pub(crate) records: Vec<InstalledPayloadRecord>,
    remove: Vec<InstalledPayloadRecord>,
}

/// Each sentence with the id of the package it is about.
type Notes<'a> = Vec<(&'a str, String)>;

enum Obstacle {
    ChangedByUser,
    /// The path is that of the file in the way, which can be where a folder should be.
    NameTaken,
    NoFolder,
}

/// `installed` must come from [`installed_state::reconcile`], which has compared it with the disk.
pub(crate) fn plan_upgrade<'a>(
    disk: &Path,
    installed: &BTreeMap<String, PackageInstalledReceipt>,
    selected: &[&'a VerifiedUpgradePackage],
) -> Result<UpgradePlan<'a>, String> {
    let mut view = DiskView::open(disk)?;
    let mut packages = Vec::new();
    let mut notes = Notes::new();
    for pkg in selected {
        let entry = &pkg.entry;
        let is_os = entry.package_id == SHEEPSTATION_OS_PACKAGE_ID;
        let old = installed.get(&entry.package_id);
        if let (Some(old), false) = (old, is_os) {
            match compare_semver(&old.version, &entry.version)? {
                Ordering::Greater => continue,
                Ordering::Equal => match plan_repair(&mut view, old, pkg)? {
                    Repair::NotNeeded => continue,
                    Repair::Files(planned) => {
                        packages.push(planned);
                        continue;
                    }
                    Repair::AsOlder => {}
                },
                Ordering::Less => {}
            }
        }
        let others: HashSet<String> = installed
            .values()
            .filter(|r| r.package_id != entry.package_id)
            .flat_map(|r| &r.payloads)
            .map(|p| hfsplus_fold_name(&p.install_path))
            .collect();
        let (planned, obstacles) = plan_package(&mut view, old, pkg, &others)?;
        if is_os {
            let kept: Vec<_> = obstacles.iter().map(|(path, why)| os_file_note(path, why)).collect();
            if planned.records.is_empty() {
                return Err(format!(
                    "{} cannot be installed, because none of its files can be. {}",
                    package_title(entry), kept.join(" ")
                ));
            }
            notes.extend(kept.into_iter().map(|note| (&*entry.package_id, note)));
            packages.push(planned);
        } else if let Some((path, why)) = obstacles.first() {
            notes.push((&entry.package_id, app_note(entry, old, path, why)));
        } else {
            packages.push(planned);
        }
    }
    drop_apps_without_their_dependencies(installed, &mut packages, &mut notes)?;
    let remove = packages.iter_mut().flat_map(|p| std::mem::take(&mut p.remove)).collect();
    Ok(UpgradePlan { remove, packages, notes: notes.into_iter().map(|(_, note)| note).collect() })
}

enum Repair<'a> {
    NotNeeded,
    Files(PlannedPackage<'a>),
    /// Decide like for an older version. Either the disc has another build of this version, and
    /// files of two builds are not mixed, or a missing file has no place, and the note says so.
    AsOlder,
}

/// The files that are gone from an app that already has the disc's version. The rest of the app
/// stays, also the files that the user changed.
fn plan_repair<'a>(
    view: &mut DiskView,
    old: &PackageInstalledReceipt,
    pkg: &'a VerifiedUpgradePackage,
) -> Result<Repair<'a>, String> {
    let mut missing = HashSet::new();
    for record in &old.payloads {
        if view.state_of(record)? == FileState::Absent {
            missing.insert(hfsplus_fold_name(&record.install_path));
        }
    }
    if missing.is_empty() {
        return Ok(Repair::NotNeeded);
    }
    let records = package_install::payload_records(&pkg.payloads);
    let same_build = records.len() == old.payloads.len()
        && records.iter().all(|record| old.payloads.contains(record));
    if !same_build || records.iter().any(|r| place_for(view, &r.install_path).is_err()) {
        return Ok(Repair::AsOlder);
    }
    let write = pkg
        .payloads
        .iter()
        .filter(|p| missing.contains(&hfsplus_fold_name(&p.descriptor.install_path)))
        .collect();
    Ok(Repair::Files(PlannedPackage { entry: &pkg.entry, write, records, remove: vec![] }))
}

fn plan_package<'a>(
    view: &mut DiskView,
    old: Option<&PackageInstalledReceipt>,
    pkg: &'a VerifiedUpgradePackage,
    others: &HashSet<String>,
) -> Result<(PlannedPackage<'a>, Vec<(String, Obstacle)>), String> {
    let is_os = pkg.entry.package_id == SHEEPSTATION_OS_PACKAGE_ID;
    let new: Vec<_> = package_install::payload_records(&pkg.payloads)
        .into_iter()
        .zip(&pkg.payloads)
        .collect();
    // New files that are already there, for example a Read Me that both versions share.
    let mut there = HashSet::new();
    for (record, _) in &new {
        if matches!(view.state_of(record)?, FileState::Intact | FileState::Marked) {
            there.insert(hfsplus_fold_name(&record.install_path));
        }
    }

    let mut planned =
        PlannedPackage { entry: &pkg.entry, write: vec![], records: vec![], remove: vec![] };
    let mut obstacles = Vec::new();
    let mut freed = HashSet::new();
    let mut kept = HashSet::new();
    for record in old.iter().flat_map(|receipt| &receipt.payloads) {
        let path = hfsplus_fold_name(&record.install_path);
        if there.contains(&path) {
            continue;
        }
        match view.state_of(record)? {
            FileState::Absent => {}
            FileState::Intact => {
                let replaced = new.iter().any(|(r, _)| hfsplus_fold_name(&r.install_path) == path);
                // A desktop picture can be in use, and the disk does not reliably say so.
                if replaced || !(is_os && path.starts_with(DESKTOP_PICTURES)) {
                    planned.remove.push(record.clone());
                    freed.insert(path);
                }
            }
            FileState::Marked | FileState::Changed => {
                obstacles.push((record.install_path.clone(), Obstacle::ChangedByUser));
                kept.insert(path);
            }
        }
    }
    for (record, payload) in new {
        let path = hfsplus_fold_name(&record.install_path);
        if kept.contains(&path) {
            continue;
        }
        if there.contains(&path) && !others.contains(&path) {
            planned.records.push(record);
        } else if freed.contains(&path) {
            planned.records.push(record);
            planned.write.push(payload);
        } else if view.state_of(&record)? != FileState::Absent {
            obstacles.push((record.install_path, Obstacle::NameTaken));
        } else if let Err(obstacle) = place_for(view, &record.install_path) {
            obstacles.push(obstacle);
        } else {
            planned.records.push(record);
            planned.write.push(payload);
        }
    }
    Ok((planned, obstacles))
}

/// Whether a new file can go at `path`, and if not, what is in the way. Folders for apps are
/// created when missing. Apple's folders in the System Folder never are.
fn place_for(view: &DiskView, path: &str) -> Result<(), (String, Obstacle)> {
    let mut above = path;
    while let Some((folder, _)) = above.rsplit_once('/').filter(|(folder, _)| !folder.is_empty()) {
        match view.folder_state(folder) {
            FolderState::Folder => return Ok(()),
            FolderState::NotAFolder => return Err((folder.into(), Obstacle::NameTaken)),
            FolderState::Missing => {
                let folded = hfsplus_fold_name(folder);
                if folded == "/system folder" || folded.starts_with("/system folder/") {
                    return Err((path.into(), Obstacle::NoFolder));
                }
            }
        }
        above = folder;
    }
    Ok(())
}

/// An app that stayed old, or was left out, can be one that another package needs. Apps are left
/// out with it. The OS is never left out, so without its app the whole upgrade is refused.
fn drop_apps_without_their_dependencies<'a>(
    installed: &BTreeMap<String, PackageInstalledReceipt>,
    packages: &mut Vec<PlannedPackage<'a>>,
    notes: &mut Notes<'a>,
) -> Result<(), String> {
    loop {
        let mut versions = installed_state::versions_of(installed)?;
        versions.extend(
            packages.iter().map(|p| (p.entry.package_id.clone(), p.entry.version.clone())),
        );
        let mut app = None;
        let mut os = None;
        for (index, planned) in packages.iter().enumerate() {
            for dep in &planned.entry.dependencies {
                let met = match versions.get(&dep.package_id) {
                    Some(have) => compare_semver(have, &dep.min_version)?.is_ge(),
                    None => false,
                };
                if met {
                    continue;
                }
                if planned.entry.package_id == SHEEPSTATION_OS_PACKAGE_ID {
                    os = Some((planned.entry, dep));
                } else {
                    app = Some(index);
                }
            }
        }
        if let Some(index) = app {
            let entry = packages.remove(index).entry;
            notes.push((
                &entry.package_id,
                format!(
                    "{}, because it needs a newer version of an app that stays as it is.",
                    app_outcome(entry, installed.get(&entry.package_id))
                ),
            ));
        } else if let Some((entry, dep)) = os {
            let why: Vec<_> =
                notes.iter().filter(|(id, _)| *id == dep.package_id).map(|(_, note)| &**note).collect();
            return Err(format!(
                "{} cannot be installed, because it needs {} {} or later. {} Nothing was changed. \
                 Move, unlock or unlabel that file in the Finder and try again.",
                package_title(entry),
                app_title(&dep.package_id),
                dep.min_version,
                why.join(" ")
            ));
        } else {
            return Ok(());
        }
    }
}

/// `“StartupScreen” in “System Folder”`, the way the Finder shows it.
fn place(path: &str) -> String {
    let (folder, name) = path.rsplit_once('/').unwrap_or(("", path));
    match folder.rsplit('/').next() {
        Some("") | None => format!("“{name}”"),
        Some(folder) => format!("“{name}” in “{folder}”"),
    }
}

/// Shown before the install, as what will happen, and after it, as what did.
fn os_file_note(path: &str, why: &Obstacle) -> String {
    let place = place(path);
    match why {
        Obstacle::ChangedByUser => format!(
            "{place} stays as it is, because it was changed, labelled or locked after it was \
             installed."
        ),
        Obstacle::NameTaken => format!(
            "The new {place} is not installed, because something else already has that name."
        ),
        Obstacle::NoFolder => {
            format!("The new {place} is not installed, because that folder is missing.")
        }
    }
}

fn app_outcome(entry: &UpgradeDiscEntry, old: Option<&PackageInstalledReceipt>) -> String {
    let title = package_title(entry);
    match old {
        Some(old) => format!("{title} stays at version {}", old.version),
        None => format!("{title} is not installed"),
    }
}

fn app_note(
    entry: &UpgradeDiscEntry,
    old: Option<&PackageInstalledReceipt>,
    path: &str,
    why: &Obstacle,
) -> String {
    let (outcome, place) = (app_outcome(entry, old), place(path));
    match why {
        Obstacle::ChangedByUser => {
            format!(
                "{outcome}, because {place} was changed, labelled or locked after it was installed."
            )
        }
        Obstacle::NameTaken => {
            format!("{outcome}, because something else already has the name {place}.")
        }
        Obstacle::NoFolder => format!("{outcome}, because there is no folder for {place}."),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::hfsplus_pkg_fs::HfsPlusFileSpec;
    use crate::sheeppkg_v2::inspect_offline_payload_file;
    use crate::upgrade_disc::tests::*;
    use crate::upgrade_disc::LoadedUpgradeDiscBundle;
    use crate::{package_install::list_installed_versions, vm};

    const OS: &str = SHEEPSTATION_OS_PACKAGE_ID;
    const PAINT: &str = "org.sheepstation.paint";
    const TOOL: &str = "org.sheepstation.tool";
    const SPLASH: &str = "/System Folder/StartupScreen";
    const READ_ME: &str = "/Applications (Mac OS 9)/Read Me";
    /// The real disc names files after its release too, so the next disc has no such file.
    const BETA_NOTES: &str = "/Applications (Mac OS 9)/OS 9.3 Beta 1 Notes";
    const PICTURE: &str = "/System Folder/Appearance/Desktop Pictures/SheepStation 9.3";
    const PAINT_APP: &str = "/Applications (Mac OS 9)/Paint";
    const PAINT_HELP: &str = "/Applications (Mac OS 9)/Paint Help";
    const PAINT_DATA: &str = "/Applications (Mac OS 9)/Paint Data";
    const PAINT_GUIDE: &str = "/Applications (Mac OS 9)/Paint Guide";
    const TOOL_APP: &str = "/Applications (Mac OS 9)/Tool";

    const OS_1: TestPackage<'static> = TestPackage {
        id: OS,
        version: "9.3.0-beta.1",
        files: &[
            (SPLASH, b"", b"splash 1"),
            (READ_ME, b"read me 1", b""),
            (BETA_NOTES, b"beta notes", b""),
            (PICTURE, b"picture 1", b""),
        ],
        needs: None,
    };
    const OS_2: TestPackage<'static> = TestPackage {
        id: OS,
        version: "9.4.0",
        files: &[(SPLASH, b"", b"splash 2"), (READ_ME, b"read me 2", b"")],
        needs: None,
    };
    const PAINT_1: TestPackage<'static> = TestPackage {
        id: PAINT,
        version: "1.0.0",
        files: &[
            (PAINT_APP, b"paint 1", b"paint rsrc 1"),
            (PAINT_HELP, b"help", b"help rsrc"),
            (PAINT_DATA, b"data 1", b""),
        ],
        needs: None,
    };
    /// Changes one file, keeps one, drops one and adds one.
    const PAINT_2: TestPackage<'static> = TestPackage {
        id: PAINT,
        version: "2.0.0",
        files: &[
            (PAINT_APP, b"paint 2", b"paint rsrc 2"),
            (PAINT_HELP, b"help", b"help rsrc"),
            (PAINT_GUIDE, b"guide 2", b""),
        ],
        needs: None,
    };
    const TOOL_1: TestPackage<'static> = TestPackage {
        id: TOOL,
        version: "1.0.0",
        files: &[(TOOL_APP, b"tool 1", b"tool rsrc 1")],
        needs: None,
    };
    const TOOL_2: TestPackage<'static> = TestPackage {
        id: TOOL,
        version: "2.0.0",
        files: &[(TOOL_APP, b"tool 2", b"tool rsrc 2")],
        needs: Some((PAINT, "2.0.0")),
    };

    type Forks = (Vec<u8>, Vec<u8>);

    fn read(id: &str, path: &str) -> Option<Forks> {
        inspect_offline_payload_file(&disk_of(id), path).ok().map(|f| (f.data_fork, f.resource_fork))
    }

    fn write(id: &str, path: &str, data: &[u8], resource: &[u8], fd_flags: u16) {
        let spec = HfsPlusFileSpec {
            install_path: path,
            data_fork: data,
            resource_fork: resource,
            file_type: *b"TEST",
            file_creator: *b"ttxt",
            fd_flags,
        };
        if read(id, path).is_some() {
            change_file(id, path, Some(spec));
        } else {
            crate::hfsplus_pkg_fs::install_file(&disk_of(id), &spec).unwrap();
        }
    }

    /// What the user's label does to a file.
    fn label(id: &str, path: &str) {
        let (data, resource) = read(id, path).unwrap();
        write(id, path, &data, &resource, 0x0002);
    }

    #[track_caller]
    fn assert_whole(id: &str, package: &TestPackage<'_>) {
        for &(path, data, resource) in package.files {
            assert_eq!(read(id, path), Some((data.to_vec(), resource.to_vec())), "{path}");
        }
    }

    fn versions(id: &str) -> Vec<(String, String)> {
        list_installed_versions(&vm::vm_dir_for(id)).unwrap().into_iter().collect()
    }

    fn pairs(expected: &[(&str, &str)]) -> Vec<(String, String)> {
        expected.iter().map(|(id, version)| (id.to_string(), version.to_string())).collect()
    }

    /// A Mac on Beta 1 with both apps, and the disc for the next release.
    fn upgraded_mac(id: &str, root: &Path) -> LoadedUpgradeDiscBundle {
        make_enhanced_mac(id);
        let first = make_disc(&root.join("disc-1"), &[OS_1, PAINT_1, TOOL_1]);
        assert_eq!(install_with_notes(id, &first), Ok(vec![]));
        make_disc(&root.join("disc-2"), &[OS_2, PAINT_2, TOOL_2])
    }

    #[test]
    fn newer_app_replaces_an_unmodified_one() {
        let root = crate::test_support::TempDir::new("ss-plan-replace");
        vm::test_with_library_root(root.path(), || {
            let id = "replace-mac";
            let next = upgraded_mac(id, root.path());
            add_user_file(id, "/Applications (Mac OS 9)/My Drawing");
            // The Finder marks a file the first time it shows it. That is not a user's change.
            write(id, PAINT_APP, b"paint 1", b"paint rsrc 1", 0x0100);

            assert_eq!(install_with_notes(id, &next), Ok(vec![]));
            for package in [OS_2, PAINT_2, TOOL_2] {
                assert_whole(id, &package);
            }
            assert_eq!(read(id, PAINT_DATA), None, "version 2 has no such file");
            assert_eq!(read(id, BETA_NOTES), None, "9.4 has no such file");
            assert_eq!(
                versions(id),
                pairs(&[(OS, "9.4.0"), (PAINT, "2.0.0"), (TOOL, "2.0.0")])
            );
            // The user may have chosen the old release's picture for the desktop.
            assert_eq!(read(id, PICTURE).unwrap().0, b"picture 1");
            assert!(read(id, "/Applications (Mac OS 9)/My Drawing").is_some());
            start_check(id).unwrap();
        });
    }

    /// Stop at every point an install can stop at. Both apps are then wholly old or wholly new,
    /// in both forks, before and after the recovery that runs at the next start.
    #[test]
    fn interrupted_replacement_leaves_the_old_or_the_new_app_complete() {
        let root = crate::test_support::TempDir::new("ss-plan-faults");
        vm::test_with_library_root(root.path(), || {
            let id = "fault-mac";
            let next = upgraded_mac(id, root.path());
            let vm_dir = vm::vm_dir_for(id);
            let saved = root.path().join("saved");
            let copy = |from: &Path, to: &Path| {
                let _ = std::fs::remove_dir_all(to);
                let ok = std::process::Command::new("cp").arg("-R").args([from, to]).status();
                assert!(ok.unwrap().success());
            };
            copy(&vm_dir, &saved);

            // `true` when the new disk is in place at that point.
            let whole = |new: bool| {
                let (os, paint, tool) =
                    if new { (OS_2, PAINT_2, TOOL_2) } else { (OS_1, PAINT_1, TOOL_1) };
                for package in [os, paint, tool] {
                    assert_whole(id, &package);
                }
                assert_eq!(read(id, PAINT_DATA).is_none(), new);
                assert_eq!(read(id, PAINT_GUIDE).is_some(), new);
            };
            let mut stages = vec![];
            for (prefix, new) in [
                ("retired-receipt", false),
                ("journal-prepared", false),
                ("journal-committing", false),
                ("receipt", true),
                ("journal-final", true),
            ] {
                for step in ["write", "sync", "rename", "dir-sync"] {
                    stages.push((&*format!("{prefix}-{step}").leak(), new));
                }
            }
            stages.extend([("stage-create", false), ("stage-mutate", false)]);
            stages.extend([("stage-sync", false), ("commit-rename", false)]);
            stages.push(("commit-dir-sync", true));
            let mut finished_later = 0;
            for (stage, new) in stages {
                copy(&saved, &vm_dir);
                stop_install_at(id, &next, stage);
                whole(new);
                start_check(id).unwrap();
                // Recovery may finish an install that stopped with everything ready.
                let now_new = read(id, PAINT_GUIDE).is_some();
                assert!(now_new || !new, "{stage}: recovery went back");
                finished_later += usize::from(now_new && !new);
                whole(now_new);
                let version = if now_new { "2.0.0" } else { "1.0.0" };
                let os = if now_new { "9.4.0" } else { "9.3.0-beta.1" };
                assert_eq!(
                    versions(id),
                    pairs(&[(OS, os), (PAINT, version), (TOOL, version)]),
                    "{stage}"
                );
            }
            assert!(finished_later > 0, "no stage tested a recovery that finishes the install");
        });
    }

    #[test]
    fn files_the_user_changed_stay_and_never_stop_an_upgrade() {
        let root = crate::test_support::TempDir::new("ss-plan-changed");
        vm::test_with_library_root(root.path(), || {
            let id = "changed-mac";
            let next = upgraded_mac(id, root.path());
            write(id, SPLASH, b"", b"my own picture", 0);
            label(id, PAINT_HELP);
            // Moved: gone from where it was installed, and still there under another name.
            change_file(id, READ_ME, None);
            write(id, "/Applications (Mac OS 9)/Old Read Me", b"read me 1", b"", 0);

            let notes = install_with_notes(id, &next).unwrap();
            assert_eq!(os_version_of(id).unwrap().to_string(), "9.4");
            assert_eq!(read(id, SPLASH).unwrap().1, b"my own picture");
            assert_eq!(read(id, READ_ME).unwrap().0, b"read me 2");
            assert_eq!(read(id, "/Applications (Mac OS 9)/Old Read Me").unwrap().0, b"read me 1");
            // The labelled file is the same in both versions, so nothing is in the way.
            assert_whole(id, &PAINT_2);
            assert_whole(id, &TOOL_2);
            assert_eq!(notes.len(), 1, "{notes:?}");
            assert!(notes[0].starts_with("“StartupScreen” in “System Folder” stays"), "{notes:?}");
            start_check(id).unwrap();
        });
    }

    #[test]
    fn app_with_a_changed_file_stays_whole_and_so_does_the_app_that_needs_it() {
        for change in ["edited", "labelled"] {
            let root = crate::test_support::TempDir::new("ss-plan-kept");
            vm::test_with_library_root(root.path(), || {
                let id = "kept-mac";
                let next = upgraded_mac(id, root.path());
                match change {
                    "edited" => write(id, PAINT_DATA, b"my own data", b"", 0),
                    _ => label(id, PAINT_APP),
                }
                let before = PAINT_1.files.iter().map(|f| read(id, f.0)).collect::<Vec<_>>();

                let notes = install_with_notes(id, &next).unwrap();
                let after = PAINT_1.files.iter().map(|f| read(id, f.0)).collect::<Vec<_>>();
                assert_eq!(after, before);
                assert_eq!(read(id, PAINT_GUIDE), None, "half of version 2 was installed");
                assert_whole(id, &TOOL_1);
                assert_whole(id, &OS_2);
                assert_eq!(
                    versions(id),
                    pairs(&[(OS, "9.4.0"), (PAINT, "1.0.0"), (TOOL, "1.0.0")])
                );
                assert_eq!(notes.len(), 2, "{notes:?}");
                assert!(notes[0].contains("Paint stays at version 1.0.0"), "{notes:?}");
                assert!(notes[1].contains("Tool stays at version 1.0.0"), "{notes:?}");
                start_check(id).unwrap();
            });
        }
    }

    #[test]
    fn deleted_files_never_stop_an_upgrade() {
        let root = crate::test_support::TempDir::new("ss-plan-deleted");
        vm::test_with_library_root(root.path(), || {
            let id = "deleted-mac";
            let next = upgraded_mac(id, root.path());
            for path in [SPLASH, READ_ME, PAINT_DATA, TOOL_APP] {
                change_file(id, path, None);
            }
            assert_eq!(install_with_notes(id, &next), Ok(vec![]));
            for package in [OS_2, PAINT_2, TOOL_2] {
                assert_whole(id, &package);
            }
        });
    }

    #[test]
    fn names_in_use_are_never_written_over() {
        let root = crate::test_support::TempDir::new("ss-plan-taken");
        vm::test_with_library_root(root.path(), || {
            // A stock 9.2.2 Mac with the user's own splash screen and a program called Tool.
            let id = "taken-mac";
            make_enhanced_mac(id);
            write(id, SPLASH, b"", b"my own picture", 0);
            write(id, TOOL_APP, b"my own tool", b"", 0);
            let disc = make_disc(&root.path().join("disc-1"), &[OS_1, PAINT_1, TOOL_1]);
            let notes = install_with_notes(id, &disc).unwrap();
            assert_eq!(read(id, SPLASH).unwrap().1, b"my own picture");
            assert_eq!(read(id, TOOL_APP).unwrap().0, b"my own tool");
            assert_whole(id, &PAINT_1);
            assert_eq!(versions(id), pairs(&[(OS, "9.3.0-beta.1"), (PAINT, "1.0.0")]));
            assert_eq!(notes.len(), 2, "{notes:?}");
            assert!(notes[1].starts_with("Tool is not installed, because"), "{notes:?}");

            // Nothing of the OS fits: refuse, or the Mac would claim a version it does not have.
            let id = "all-taken-mac";
            make_enhanced_mac(id);
            for (path, ..) in OS_1.files {
                write(id, path, b"mine", b"", 0);
            }
            let before = std::fs::read(disk_of(id)).unwrap();
            let refusal = install_with_notes(id, &disc).unwrap_err();
            assert!(refusal.contains("none of its files can be"), "{refusal}");
            assert!(refusal.contains("“StartupScreen” in “System Folder”"), "{refusal}");
            assert!(std::fs::read(disk_of(id)).unwrap() == before);
            assert_eq!(versions(id), pairs(&[]));
        });
    }

    #[test]
    fn app_that_is_newer_than_the_one_on_the_disc_stays() {
        let root = crate::test_support::TempDir::new("ss-plan-newer");
        vm::test_with_library_root(root.path(), || {
            let id = "newer-mac";
            make_enhanced_mac(id);
            for (dir, packages) in [("disc-1", [OS_1, PAINT_2]), ("disc-2", [OS_2, PAINT_1])] {
                let disc = make_disc(&root.path().join(dir), &packages);
                assert_eq!(install_with_notes(id, &disc), Ok(vec![]));
            }
            assert_whole(id, &OS_2);
            assert_whole(id, &PAINT_2);
            assert_eq!(versions(id), pairs(&[(OS, "9.4.0"), (PAINT, "2.0.0")]));
        });
    }

    /// Removing one app must never take a file from another, so two apps cannot own one file.
    #[test]
    fn app_does_not_take_over_a_file_of_another_app() {
        let root = crate::test_support::TempDir::new("ss-plan-shared");
        vm::test_with_library_root(root.path(), || {
            let id = "shared-mac";
            upgraded_mac(id, root.path());
            let files: &[TestFile<'_>] =
                &[(TOOL_APP, b"tool 2", b""), (PAINT_HELP, b"help", b"help rsrc")];
            let tool = TestPackage { files, needs: None, ..TOOL_2 };
            let disc = make_disc(&root.path().join("disc-shared"), &[OS_2, tool]);
            let notes = install_with_notes(id, &disc).unwrap();
            assert_whole(id, &TOOL_1);
            assert_whole(id, &PAINT_1);
            assert_eq!(notes.len(), 1, "{notes:?}");
            assert!(notes[0].starts_with("Tool stays at version 1.0.0"), "{notes:?}");
        });
    }

    /// The disk of an upgraded Mac, moved to a new Mac that has no receipts for it.
    #[test]
    fn files_that_are_already_there_are_taken_over() {
        let root = crate::test_support::TempDir::new("ss-plan-adopt");
        vm::test_with_library_root(root.path(), || {
            upgraded_mac("first-mac", root.path());
            let id = "second-mac";
            let disk = std::fs::read(vm::vm_dir_for("first-mac").join("system.dsk")).unwrap();
            make_enhanced_mac(id);
            std::fs::write(disk_of(id), disk).unwrap();
            let disc = make_disc(&root.path().join("disc-1b"), &[OS_1, PAINT_1, TOOL_1]);
            assert_eq!(install_with_notes(id, &disc), Ok(vec![]));
            assert_eq!(
                versions(id),
                pairs(&[(OS, "9.3.0-beta.1"), (PAINT, "1.0.0"), (TOOL, "1.0.0")])
            );
        });
    }

    const EXTRA: &str = "org.sheepstation.extra";
    const EXTRA_APP: &str = "/Applications (Mac OS 9)/Extra";
    const EXTRA_2: TestPackage<'static> = TestPackage {
        id: EXTRA,
        version: "2.0.0",
        files: &[(EXTRA_APP, b"extra 2", b"")],
        needs: Some((TOOL, "2.0.0")),
    };

    /// Lock a file the way Get Info does: a bit in its catalog record.
    fn lock(id: &str, path: &str) {
        let (_, name) = path.rsplit_once('/').unwrap();
        let mut key = (name.len() as u16).to_be_bytes().to_vec();
        key.extend(name.encode_utf16().flat_map(u16::to_be_bytes));
        key.extend([0, 2]); // A file record follows, and its flags.
        let mut disk = std::fs::read(disk_of(id)).unwrap();
        let mut locked = 0;
        for at in 0..disk.len() - key.len() - 2 {
            if disk[at..].starts_with(&key) {
                disk[at + key.len() + 1] |= 1;
                locked += 1;
            }
        }
        assert_eq!(locked, 1, "{path}");
        std::fs::write(disk_of(id), disk).unwrap();
    }

    /// Nothing an upgrade writes: no changed disk, copy of it, journal or receipt.
    #[track_caller]
    fn assert_untouched(id: &str, disk: &[u8], installed: &[(&str, &str)]) {
        assert!(std::fs::read(disk_of(id)).unwrap() == disk, "the disk was changed");
        assert_eq!(staged_disks(id), 0);
        assert_eq!(versions(id), pairs(installed));
    }

    /// An upgrade leaves old desktop pictures behind, and the user can put an old startup picture
    /// back. Neither says which release the Mac has.
    #[test]
    fn pictures_from_an_older_release_do_not_turn_the_mac_back() {
        for old_splash in [false, true] {
            let root = crate::test_support::TempDir::new("ss-plan-pictures");
            vm::test_with_library_root(root.path(), || {
                let id = "pictures-mac";
                let next = upgraded_mac(id, root.path());
                write(id, SPLASH, b"", b"my own picture", 0);
                install_with_notes(id, &next).unwrap();
                if old_splash {
                    write(id, SPLASH, b"", b"splash 1", 0);
                }
                change_file(id, READ_ME, None);
                assert!(read(id, PICTURE).is_some());
                start_check(id).unwrap();
                let apps = [(OS, "9.4.0"), (PAINT, "2.0.0"), (TOOL, "2.0.0")];
                assert_eq!(versions(id), pairs(&apps));

                // With the apps gone too, nothing says that the Mac has 9.4. It does not have
                // Beta 1 either, and it can take the upgrade again.
                for path in [PAINT_APP, PAINT_HELP, PAINT_GUIDE, TOOL_APP] {
                    change_file(id, path, None);
                }
                start_check(id).unwrap();
                assert_eq!(os_version_of(id).unwrap().to_string(), "9.2.2");
                install_with_notes(id, &next).unwrap();
                assert_eq!(versions(id), pairs(&apps));
            });
        }
    }

    /// Beta 1 and a later release can share every OS file except the startup picture and the
    /// Read Me, and people delete a Read Me.
    #[test]
    fn restored_beta_without_its_read_me_is_not_taken_for_the_next_release() {
        const ABOUT: &str = "/System Folder/Apple Menu Items/About SheepStation OS 9.3";
        const BETA: &[TestFile<'_>] = &[
            (SPLASH, b"", b"splash 1"),
            (ABOUT, b"about", b""),
            (BETA_NOTES, b"beta notes", b""),
            (PICTURE, b"picture 1", b""),
        ];
        const FINAL: &[TestFile<'_>] = &[
            (SPLASH, b"", b"splash 2"),
            (ABOUT, b"about", b""),
            (READ_ME, b"read me 2", b""),
            (PICTURE, b"picture 1", b""),
        ];
        for deleted in [&[BETA_NOTES][..], &[BETA_NOTES, ABOUT]] {
            let root = crate::test_support::TempDir::new("ss-plan-no-read-me");
            vm::test_with_library_root(root.path(), || {
                let id = "no-read-me-mac";
                make_enhanced_mac(id);
                let beta = TestPackage { files: BETA, ..OS_1 };
                let disc = make_disc(&root.path().join("disc-1"), &[beta, PAINT_1]);
                install_with_notes(id, &disc).unwrap();
                for path in deleted {
                    change_file(id, path, None);
                }
                let backup = back_up(id);
                let packages = [TestPackage { version: "9.3.0", files: FINAL, ..OS_2 }, PAINT_2];
                let disc = make_disc(&root.path().join("disc-2"), &packages);
                install_with_notes(id, &disc).unwrap();
                change_file(id, READ_ME, None);
                start_check(id).unwrap();
                assert_eq!(os_version_of(id).unwrap().to_string(), "9.3");

                restore(id, &backup);
                start_check(id).unwrap();
                assert_eq!(os_version_of(id).unwrap().to_string(), "9.3 Beta 1");
                assert_eq!(install_with_notes(id, &disc), Ok(vec![]));
                assert_whole(id, &packages[0]);
            });
        }
    }

    /// The desktop picture from Beta 1 is next to a file that both releases have.
    #[test]
    fn old_desktop_picture_next_to_a_shared_file_does_not_turn_the_mac_back() {
        let root = crate::test_support::TempDir::new("ss-plan-shared-file");
        vm::test_with_library_root(root.path(), || {
            let id = "shared-file-mac";
            make_enhanced_mac(id);
            const NOTES: &str = "/Applications (Mac OS 9)/OS 9.4 Notes";
            let files: &[TestFile<'_>] =
                &[(SPLASH, b"", b"splash 2"), (READ_ME, b"read me 1", b""), (NOTES, b"notes", b"")];
            let next = TestPackage { files, ..OS_2 };
            for (dir, os) in [("disc-1", OS_1), ("disc-2", next)] {
                install_with_notes(id, &make_disc(&root.path().join(dir), &[os])).unwrap();
            }
            write(id, SPLASH, b"", b"my own picture", 0);
            change_file(id, NOTES, None);
            assert!(read(id, PICTURE).is_some());
            start_check(id).unwrap();
            assert_eq!(os_version_of(id).unwrap().to_string(), "9.4");
        });
    }

    /// A labelled file stays behind when the next release has a newer one.
    #[test]
    fn labelled_file_from_an_older_release_does_not_turn_the_mac_back() {
        let root = crate::test_support::TempDir::new("ss-plan-labelled");
        vm::test_with_library_root(root.path(), || {
            let id = "labelled-mac";
            let next = upgraded_mac(id, root.path());
            label(id, READ_ME);
            assert_eq!(install_with_notes(id, &next).unwrap().len(), 1);
            change_file(id, SPLASH, None);
            start_check(id).unwrap();
            assert_eq!(os_version_of(id).unwrap().to_string(), "9.4");
        });
    }

    /// Two versions of an app share files, and an app can write to its own.
    #[test]
    fn app_that_changed_itself_keeps_its_version() {
        let root = crate::test_support::TempDir::new("ss-plan-self-change");
        vm::test_with_library_root(root.path(), || {
            let id = "self-change-mac";
            make_enhanced_mac(id);
            // The help file is half of version 1 and a third of version 2.
            let small = TestPackage { files: &PAINT_1.files[..2], ..PAINT_1 };
            for (dir, packages) in [("disc-1", [OS_1, small]), ("disc-2", [OS_2, PAINT_2])] {
                install_with_notes(id, &make_disc(&root.path().join(dir), &packages)).unwrap();
            }
            write(id, PAINT_APP, b"paint 2", b"paint rsrc 2 and settings", 0);
            change_file(id, PAINT_GUIDE, None);
            start_check(id).unwrap();
            assert_eq!(versions(id), pairs(&[(OS, "9.4.0"), (PAINT, "2.0.0")]));
        });
    }

    #[test]
    fn app_copied_back_to_a_restored_disk_does_not_bring_the_upgrade_back() {
        let root = crate::test_support::TempDir::new("ss-plan-copied-back");
        vm::test_with_library_root(root.path(), || {
            let id = "copied-back-mac";
            make_enhanced_mac(id);
            let backup = back_up(id);
            let disc = make_disc(&root.path().join("disc-1"), &[OS_1, PAINT_1]);
            install_with_notes(id, &disc).unwrap();
            restore(id, &backup);
            write(id, PAINT_APP, b"paint 1", b"paint rsrc 1", 0);
            start_check(id).unwrap();
            assert_eq!(os_version_of(id).unwrap().to_string(), "9.2.2");
            assert_eq!(versions(id), pairs(&[(PAINT, "1.0.0")]));
            assert_eq!(install_with_notes(id, &disc), Ok(vec![]));
            for package in [OS_1, PAINT_1] {
                assert_whole(id, &package);
            }
        });
    }

    /// The only OS file on the disk is in two earlier releases. Calling the Mac too new would
    /// refuse the upgrade it needs.
    #[test]
    fn file_of_two_earlier_releases_counts_for_the_older_one() {
        let root = crate::test_support::TempDir::new("ss-plan-tie");
        vm::test_with_library_root(root.path(), || {
            let id = "tie-mac";
            make_enhanced_mac(id);
            let backup = back_up(id);
            let shared: TestFile<'_> = (READ_ME, b"read me", b"");
            let first = TestPackage { files: &[shared, (BETA_NOTES, b"notes", b"")], ..OS_1 };
            let second = TestPackage { files: &[shared, (SPLASH, b"", b"splash 2")], ..OS_2 };
            let next = make_disc(&root.path().join("disc-2"), &[second]);
            install_with_notes(id, &make_disc(&root.path().join("disc-1"), &[first])).unwrap();
            install_with_notes(id, &next).unwrap();
            restore(id, &backup);
            write(id, READ_ME, b"read me", b"", 0);
            start_check(id).unwrap();
            assert_eq!(os_version_of(id).unwrap().to_string(), "9.3 Beta 1");
            install_with_notes(id, &next).unwrap();
        });
    }

    /// The next OS release often has the same version of an app.
    #[test]
    fn missing_files_of_an_app_with_the_same_version_are_put_back() {
        let root = crate::test_support::TempDir::new("ss-plan-repair");
        vm::test_with_library_root(root.path(), || {
            let id = "repair-mac";
            upgraded_mac(id, root.path());
            change_file(id, PAINT_APP, None);
            write(id, PAINT_DATA, b"my own data", b"", 0);
            label(id, TOOL_APP);
            let next = make_disc(&root.path().join("next"), &[OS_2, PAINT_1, TOOL_1]);
            assert_eq!(install_with_notes(id, &next), Ok(vec![]));
            let whole = Some((b"paint 1".to_vec(), b"paint rsrc 1".to_vec()));
            assert_eq!(read(id, PAINT_APP), whole);
            assert_eq!(read(id, PAINT_DATA).unwrap().0, b"my own data");
            assert_eq!(versions(id), pairs(&[(OS, "9.4.0"), (PAINT, "1.0.0"), (TOOL, "1.0.0")]));
            start_check(id).unwrap();
        });
    }

    /// Two builds of one version. Their files are never mixed.
    #[test]
    fn rebuilt_app_replaces_one_of_the_same_version_only_when_a_file_is_missing() {
        let root = crate::test_support::TempDir::new("ss-plan-rebuilt");
        let files: &[TestFile<'_>] =
            &[(PAINT_APP, b"paint 1b", b"paint rsrc 1b"), (PAINT_HELP, b"help 1b", b"")];
        vm::test_with_library_root(root.path(), || {
            for missing in [false, true] {
                let id = &format!("rebuilt-mac-{missing}");
                let dir = root.path().join(id);
                std::fs::create_dir_all(&dir).unwrap();
                upgraded_mac(id, &dir);
                if missing {
                    change_file(id, PAINT_HELP, None);
                }
                let rebuilt = TestPackage { files, ..PAINT_1 };
                let next = make_disc(&dir.join("next"), &[OS_2, TestPackage { files, ..PAINT_1 }]);
                assert_eq!(install_with_notes(id, &next), Ok(vec![]));
                assert_whole(id, if missing { &rebuilt } else { &PAINT_1 });
                assert_eq!(read(id, PAINT_DATA).is_none(), missing);
            }
        });
    }

    #[test]
    fn os_is_refused_when_an_app_it_needs_stays_old() {
        let root = crate::test_support::TempDir::new("ss-plan-os-needs");
        vm::test_with_library_root(root.path(), || {
            let id = "os-needs-mac";
            upgraded_mac(id, root.path());
            write(id, PAINT_HELP, b"my notes", b"", 0);
            let before = std::fs::read(disk_of(id)).unwrap();
            let os = TestPackage { needs: Some((PAINT, "2.0.0")), ..OS_2 };
            let next = make_disc(&root.path().join("next"), &[os, PAINT_2]);
            let refusal = install_with_notes(id, &next).unwrap_err();
            for part in ["OS 9.4", "Paint 2.0.0 or later", "“Paint Help”", "was changed"] {
                assert!(refusal.contains(part), "no {part:?} in {refusal}");
            }
            let old = [(OS, "9.3.0-beta.1"), (PAINT, "1.0.0"), (TOOL, "1.0.0")];
            assert_untouched(id, &before, &old);

            // The way out that the message gives.
            change_file(id, PAINT_HELP, None);
            install_with_notes(id, &next).unwrap();
            assert_whole(id, &PAINT_2);
        });
    }

    /// Paint stays old, so Tool must, and so must the app that needs Tool.
    #[test]
    fn chain_of_apps_that_need_each_other_stays_old_together() {
        let root = crate::test_support::TempDir::new("ss-plan-chain");
        vm::test_with_library_root(root.path(), || {
            let id = "chain-mac";
            upgraded_mac(id, root.path());
            write(id, PAINT_DATA, b"my own data", b"", 0);
            let next = make_disc(&root.path().join("next"), &[OS_2, EXTRA_2, PAINT_2, TOOL_2]);
            let notes = install_with_notes(id, &next).unwrap();
            assert_eq!(notes.len(), 3, "{notes:?}");
            assert_eq!(read(id, EXTRA_APP), None);
            assert_eq!(versions(id), pairs(&[(OS, "9.4.0"), (PAINT, "1.0.0"), (TOOL, "1.0.0")]));
        });
    }

    #[test]
    fn locked_files_stay_and_are_not_removed() {
        let root = crate::test_support::TempDir::new("ss-plan-locked");
        vm::test_with_library_root(root.path(), || {
            let id = "locked-mac";
            let next = upgraded_mac(id, root.path());
            for path in [PAINT_APP, TOOL_APP, READ_ME] {
                lock(id, path);
            }
            let before = std::fs::read(disk_of(id)).unwrap();
            let lease = vm::lock_storage(id).unwrap();
            let refusal = package_install::remove_installed_package(
                &vm::get_profile(id).unwrap(), &vm::vm_dir_for(id), &lease, TOOL, None,
            );
            drop(lease);
            assert!(refusal.as_ref().unwrap_err().contains("locked"), "{refusal:?}");
            assert!(std::fs::read(disk_of(id)).unwrap() == before);

            let notes = install_with_notes(id, &next).unwrap();
            assert_whole(id, &PAINT_1);
            assert_whole(id, &TOOL_1);
            assert_eq!(read(id, READ_ME).unwrap().0, b"read me 1");
            assert_eq!(versions(id), pairs(&[(OS, "9.4.0"), (PAINT, "1.0.0"), (TOOL, "1.0.0")]));
            assert_eq!(notes.len(), 3, "{notes:?}");
            assert!(notes.iter().all(|note| note.contains("locked")), "{notes:?}");
        });
    }

    /// The user's file has the name of a folder the app goes in, at any depth.
    #[test]
    fn app_whose_folder_name_is_a_file_is_left_out() {
        let root = crate::test_support::TempDir::new("ss-plan-file-for-folder");
        vm::test_with_library_root(root.path(), || {
            for (n, path) in ["Stuff/Guide", "Stuff/Help/Guide", "Stuff/Help/More/Guide"]
                .map(|path| format!("/Applications (Mac OS 9)/{path}"))
                .iter()
                .enumerate()
            {
                let id = &format!("file-for-folder-mac-{n}");
                make_enhanced_mac(id);
                add_user_file(id, "/Applications (Mac OS 9)/Stuff");
                let files: &[TestFile<'_>] = &[(path, b"guide", b"")];
                let paint = TestPackage { files, ..PAINT_1 };
                let disc = make_disc(&root.path().join(id), &[OS_1, paint, TOOL_1]);
                let notes = install_with_notes(id, &disc).unwrap();
                assert_eq!(notes.len(), 1, "{notes:?}");
                assert!(notes[0].starts_with("Paint is not installed"), "{notes:?}");
                assert!(notes[0].contains("“Stuff” in “Applications (Mac OS 9)”"), "{notes:?}");
                assert!(read(id, "/Applications (Mac OS 9)/Stuff").is_some());
                assert_whole(id, &OS_1);
                assert_whole(id, &TOOL_1);
            }
        });
    }

    /// Apple's folders in the System Folder are never created: a missing one was removed or
    /// renamed by the user.
    #[test]
    fn os_file_is_left_out_when_its_system_folder_is_missing() {
        let root = crate::test_support::TempDir::new("ss-plan-no-folder");
        vm::test_with_library_root(root.path(), || {
            let id = "no-folder-mac";
            make_enhanced_mac(id);
            let name = |text: &str| -> Vec<u8> {
                text.encode_utf16().flat_map(u16::to_be_bytes).collect()
            };
            let (old, new) = (name("Desktop Pictures"), name("Desktop Pictured"));
            let mut disk = std::fs::read(disk_of(id)).unwrap();
            for at in 0..disk.len() - old.len() {
                if disk[at..].starts_with(&old) {
                    disk[at..at + new.len()].copy_from_slice(&new);
                }
            }
            std::fs::write(disk_of(id), disk).unwrap();
            let disc = make_disc(&root.path().join("disc-1"), &[OS_1]);
            let notes = install_with_notes(id, &disc).unwrap();
            assert_eq!(notes.len(), 1, "{notes:?}");
            assert!(notes[0].contains("“SheepStation 9.3” in “Desktop Pictures”"), "{notes:?}");
            assert!(notes[0].contains("that folder is missing"), "{notes:?}");
            assert_eq!(read(id, SPLASH).unwrap().1, b"splash 1");
            assert_eq!(read(id, PICTURE), None);
        });
    }

    /// The first upgrade sets the desktop picture. After that the desktop is the user's choice.
    #[test]
    fn later_upgrade_leaves_the_desktop_alone() {
        const PREFS: &str = "/System Folder/Preferences/Desktop Pictures Prefs";
        let root = crate::test_support::TempDir::new("ss-plan-desktop");
        vm::test_with_library_root(root.path(), || {
            let id = "desktop-mac";
            make_enhanced_mac(id);
            let plain = make_disc(&root.path().join("disc-1"), &[TestPackage { files: &OS_1.files[..2], ..OS_1 }]);
            install_with_notes(id, &plain).unwrap();
            // Only the later disc has the picture. The desktop still looks untouched.
            let files: &[TestFile<'_>] = &[(SPLASH, b"", b"splash 2"), (PICTURE, b"picture 1", b"")];
            let next = make_disc(&root.path().join("disc-2"), &[TestPackage { files, ..OS_2 }]);
            install_with_notes(id, &next).unwrap();
            assert_eq!(read(id, PREFS), None);

            // Control: the same disc does set it on a Mac that has no SheepStation OS yet.
            let id = "stock-desktop-mac";
            make_enhanced_mac(id);
            install_with_notes(id, &next).unwrap();
            assert!(read(id, PREFS).is_some());
        });
    }

    /// The next start reads the journal back and refuses one over the limit, so a disc that
    /// leads to a larger one must be refused before it is written.
    #[test]
    fn disc_with_too_many_files_is_refused_before_anything_is_written() {
        let root = crate::test_support::TempDir::new("ss-plan-many-files");
        vm::test_with_library_root(root.path(), || {
            // The synthetic catalog is small, so long folder names stand in for more files. Each
            // control character is one character on the disk and six bytes in the journal.
            let deep = ["\u{1}", "\u{2}", "\u{3}", "\u{4}"].map(|c| c.repeat(120)).join("/");
            let (mut installed, mut refused) = (0, 0);
            for count in 17..22 {
                let id = &format!("many-files-mac-{count}");
                make_enhanced_mac(id);
                let before = std::fs::read(disk_of(id)).unwrap();
                let names: Vec<String> = (0..count)
                    .map(|n| format!("/Applications (Mac OS 9)/{deep}/File {n:02}"))
                    .collect();
                let files: Vec<TestFile<'_>> =
                    names.iter().map(|n| (n.as_str(), &b""[..], &b""[..])).collect();
                let app = TestPackage { files: &files, ..PAINT_1 };
                let disc = make_disc(&root.path().join(id), &[OS_1, app]);
                let journal = package_install::journal_path(&vm::vm_dir_for(id));
                match install_with_notes(id, &disc) {
                    Ok(_) => {
                        installed += 1;
                        let size = std::fs::metadata(journal).unwrap().len();
                        assert!(size > 100 * 1024, "{size}");
                    }
                    Err(refusal) => {
                        refused += 1;
                        assert!(refusal.contains("too many files"), "{refusal}");
                        assert!(!journal.exists());
                        assert_untouched(id, &before, &[]);
                        // The OS alone fits.
                        install_selected(id, &disc, Some(&[OS])).unwrap();
                    }
                }
                start_check(id).unwrap_or_else(|e| panic!("{count} files: {e}"));
            }
            assert!(installed > 0 && refused > 0, "{installed} installed, {refused} refused");
        });
    }
}
