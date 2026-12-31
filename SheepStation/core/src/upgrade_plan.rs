//! What an Upgrade Disc does with each file on the Mac (#333).
//!
//! SheepStation replaces only files it installed itself and that nobody has touched since:
//!
//! - An app is all or nothing. A newer version replaces the old one when every file of the old
//!   one that is still there is unmodified. Otherwise the old app stays whole.
//! - The OS package is decided file by file, because its files do not depend on each other.
//! - A file the user edited or labelled, or that SheepStation did not install, is never written
//!   over and never stops the upgrade. The plan has a sentence for each one.
//!
//! Planning only reads the disk. The caller applies the plan to a staged copy under the package
//! journal, so an interrupted upgrade leaves the whole old state or the whole new one.
//!
//! What this does not establish: which files a user is meant to change. An Upgrade Disc has no
//! mark for that, so a changed picture is treated the same as a damaged one: it is left alone.

use std::collections::{BTreeMap, HashSet};
use std::path::Path;

use crate::app_updater::compare_semver;
use crate::installed_state::{self, DiskView, FileState, FolderState};
use crate::mac_roman::hfsplus_fold_name;
use crate::package_install::{self, InstalledPayloadRecord, PackageInstalledReceipt};
use crate::sheeppkg_v2::{
    UpgradeDiscEntry, VerifiedPayload, VerifiedUpgradePackage, SHEEPSTATION_OS_PACKAGE_ID,
};
use crate::upgrade_disc::package_title;

const DESKTOP_PICTURES: &str = "/system folder/appearance/desktop pictures/";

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

enum Obstacle {
    ChangedByUser,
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
    let mut notes = Vec::new();
    for pkg in selected {
        let entry = &pkg.entry;
        let is_os = entry.package_id == SHEEPSTATION_OS_PACKAGE_ID;
        let old = installed.get(&entry.package_id);
        if let (Some(old), false) = (old, is_os) {
            if compare_semver(&old.version, &entry.version)?.is_ge() {
                continue;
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
                    "{} {} was not installed, because none of its files could be. {}",
                    package_title(entry), entry.version, kept.join(" ")
                ));
            }
            notes.extend(kept);
            packages.push(planned);
        } else if let Some((path, why)) = obstacles.first() {
            notes.push(app_note(entry, old, path, why));
        } else {
            packages.push(planned);
        }
    }
    drop_apps_without_their_dependencies(installed, &mut packages, &mut notes)?;
    let remove = packages.iter_mut().flat_map(|p| std::mem::take(&mut p.remove)).collect();
    Ok(UpgradePlan { remove, packages, notes })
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
        } else if can_hold_new_file(view, &path) {
            planned.records.push(record);
            planned.write.push(payload);
        } else {
            obstacles.push((record.install_path, Obstacle::NoFolder));
        }
    }
    Ok((planned, obstacles))
}

/// Folders for apps are created when missing. Apple's folders in the System Folder never are.
fn can_hold_new_file(view: &DiskView, folded_path: &str) -> bool {
    let parent = folded_path.rsplit_once('/').map_or("", |(parent, _)| parent);
    match view.folder_state(parent) {
        FolderState::Folder => true,
        FolderState::Missing => !parent.starts_with("/system folder"),
        FolderState::NotAFolder => false,
    }
}

/// An app that stayed old, or was left out, can be one that another app needs.
fn drop_apps_without_their_dependencies(
    installed: &BTreeMap<String, PackageInstalledReceipt>,
    packages: &mut Vec<PlannedPackage<'_>>,
    notes: &mut Vec<String>,
) -> Result<(), String> {
    loop {
        let mut versions = installed_state::versions_of(installed)?;
        versions.extend(
            packages.iter().map(|p| (p.entry.package_id.clone(), p.entry.version.clone())),
        );
        let mut lacking = None;
        for (index, planned) in packages.iter().enumerate() {
            for dep in &planned.entry.dependencies {
                let met = match versions.get(&dep.package_id) {
                    Some(have) => compare_semver(have, &dep.min_version)?.is_ge(),
                    None => false,
                };
                if !met && planned.entry.package_id != SHEEPSTATION_OS_PACKAGE_ID {
                    lacking = Some(index);
                }
            }
        }
        let Some(index) = lacking else {
            return Ok(());
        };
        let entry = packages.remove(index).entry;
        notes.push(format!(
            "{}, because it needs a newer version of an app that was left as it was.",
            app_outcome(entry, installed.get(&entry.package_id))
        ));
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

fn os_file_note(path: &str, why: &Obstacle) -> String {
    let place = place(path);
    match why {
        Obstacle::ChangedByUser => format!(
            "{place} was left as it was, because it was changed or labelled after it was installed."
        ),
        Obstacle::NameTaken => format!(
            "The new {place} was not installed, because something else already has that name."
        ),
        Obstacle::NoFolder => {
            format!("The new {place} was not installed, because that folder is missing.")
        }
    }
}

fn app_outcome(entry: &UpgradeDiscEntry, old: Option<&PackageInstalledReceipt>) -> String {
    let title = package_title(entry);
    match old {
        Some(old) => format!("{title} stays at version {}", old.version),
        None => format!("{title} was not installed"),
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
            format!("{outcome}, because {place} was changed or labelled after it was installed.")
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
            assert!(notes[0].starts_with("“StartupScreen” in “System Folder” was left"), "{notes:?}");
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
            assert!(notes[1].starts_with("Tool was not installed, because"), "{notes:?}");

            // Nothing of the OS fits: refuse, or the Mac would claim a version it does not have.
            let id = "all-taken-mac";
            make_enhanced_mac(id);
            for (path, ..) in OS_1.files {
                write(id, path, b"mine", b"", 0);
            }
            let before = std::fs::read(disk_of(id)).unwrap();
            let refusal = install_with_notes(id, &disc).unwrap_err();
            assert!(refusal.contains("none of its files could be"), "{refusal}");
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
}
