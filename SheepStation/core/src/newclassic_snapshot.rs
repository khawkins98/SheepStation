//! The pre-New-Classic snapshot of a Mac's system disk (#2871, #2851; Ken 2026-11-07,
//! "do the middle path for now").
//!
//! Technical: New Classic attaches the Mac's real system disk read-write through the
//! experimental boot-time `.Disk` HLE (launcher profile `newclassic-product-v0228`, `--system`).
//! Before each New Classic session SheepStation takes an APFS `clonefile(2)` of that disk into
//! the Mac's bundle as `newclassic-snapshot.dsk`, replacing the previous one. A clone shares
//! every block with the disk until either side writes, so it is near-instant and costs almost no
//! space. Revert renames the snapshot over the system disk (one `rename(2)`, atomic on one
//! volume); Delete removes it.
//!
//! Plain terms: New Classic's changes are kept, and the Mac can go back to how its disk was just
//! before the last New Classic session started.
//!
//! Deliberate limits, so a later change does not widen them by accident:
//! - Clone only. If `clonefile` fails (not APFS, the disk on another volume, a full volume),
//!   the launch is refused with the reason. There is no fallback to a full byte copy and none to
//!   an unprotected write: either could surprise a user (minutes and gigabytes, or no way back).
//! - One snapshot per Mac: the state before the LATEST New Classic session. Coherent
//!   launches never take, replace or remove it.
//! - Duplicate does not copy it (vm.rs `copy_dir_recursive` skips the file and the manifest
//!   record starts empty); full-state capture does not model it (not a storage role).
//! - It is not a backup: it lives on the same volume as the disk, and it records only the
//!   moment before the last New Classic session. Changes made later under Coherent
//!   Memory are discarded by a revert too, which the confirmation says.

use std::fs;
use std::io;
use std::path::{Path, PathBuf};

use serde::{Deserialize, Serialize};

/// The snapshot file in the Mac's bundle, next to its prefs and system disk.
pub const SNAPSHOT_FILE: &str = "newclassic-snapshot.dsk";
/// Where a new clone is made before it replaces the old snapshot, so a failed clone never
/// leaves the Mac without its previous snapshot or with a half-made one under the real name.
pub const STAGING_FILE: &str = ".newclassic-snapshot.staging";

/// The manifest record (`VmProfile::newclassic_snapshot`). The file is the truth for revert;
/// the record is what the Settings UI reads, so it can show the time without a filesystem call.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct NewClassicSnapshot {
    /// Seconds since the Unix epoch, as a string like every other manifest timestamp.
    pub taken_at: String,
}

pub fn snapshot_path(vm_dir: &Path) -> PathBuf {
    vm_dir.join(SNAPSHOT_FILE)
}

pub fn exists(vm_dir: &Path) -> bool {
    snapshot_path(vm_dir).is_file()
}

/// Whether this launch must take a snapshot first. Only New Classic launches do;
/// Coherent leaves the snapshot alone.
pub fn required_for_launch(architecture: &str) -> bool {
    architecture == crate::system_architecture::NEWCLASSIC
}

/// `clonefile(2)` with no fallback. Fails when the destination exists, the two paths are on
/// different volumes, or the volume is not APFS.
pub fn clonefile_only(src: &Path, dst: &Path) -> io::Result<()> {
    #[cfg(target_os = "macos")]
    {
        use std::ffi::CString;
        use std::os::unix::ffi::OsStrExt;
        extern "C" {
            fn clonefile(
                src: *const std::os::raw::c_char,
                dst: *const std::os::raw::c_char,
                flags: u32,
            ) -> std::os::raw::c_int;
        }
        let src_c = CString::new(src.as_os_str().as_bytes())
            .map_err(|e| io::Error::new(io::ErrorKind::InvalidInput, e))?;
        let dst_c = CString::new(dst.as_os_str().as_bytes())
            .map_err(|e| io::Error::new(io::ErrorKind::InvalidInput, e))?;
        // SAFETY: both pointers are valid NUL-terminated strings for the call's duration.
        if unsafe { clonefile(src_c.as_ptr(), dst_c.as_ptr(), 0) } == 0 {
            return Ok(());
        }
        Err(io::Error::last_os_error())
    }
    #[cfg(not(target_os = "macos"))]
    {
        let _ = (src, dst);
        Err(io::Error::new(
            io::ErrorKind::Unsupported,
            "copy-on-write clones need macOS (APFS)",
        ))
    }
}

/// Take the snapshot with `clone`, replacing any previous one only once the new clone exists.
pub fn take_with(
    system_disk: &Path,
    vm_dir: &Path,
    clone: impl FnOnce(&Path, &Path) -> io::Result<()>,
) -> Result<(), String> {
    if !system_disk.is_file() {
        return Err(format!("the system disk is missing: {}", system_disk.display()));
    }
    let staging = vm_dir.join(STAGING_FILE);
    // A staging file can only be left by a crash mid-clone; clonefile refuses an existing name.
    match fs::remove_file(&staging) {
        Ok(()) => {}
        Err(e) if e.kind() == io::ErrorKind::NotFound => {}
        Err(e) => return Err(format!("could not clear an unfinished snapshot: {e}")),
    }
    if let Err(error) = clone(system_disk, &staging) {
        let _ = fs::remove_file(&staging);
        return Err(format!(
            "SheepStation could not take an instant APFS snapshot of this Mac's disk ({error}). \
             New Classic writes to the Mac's real disk, so it starts only after a snapshot \
             succeeds. Snapshots need the Mac to be on an APFS volume with some free space."
        ));
    }
    // rename(2) replaces the old snapshot in one step: there is always exactly one.
    fs::rename(&staging, snapshot_path(vm_dir)).map_err(|e| {
        let _ = fs::remove_file(&staging);
        format!("could not store the snapshot: {e}")
    })
}

/// Swap the snapshot back into place as the system disk. The snapshot is consumed: the disk now
/// IS that state, so there is nothing left to revert to until the next New Classic session.
pub fn revert(system_disk: &Path, vm_dir: &Path) -> Result<(), String> {
    let snapshot = snapshot_path(vm_dir);
    if !snapshot.is_file() {
        return Err("This Mac has no snapshot from before a New Classic session.".to_string());
    }
    if !system_disk.is_file() {
        return Err(format!("The system disk is missing: {}", system_disk.display()));
    }
    fs::rename(&snapshot, system_disk)
        .map_err(|e| format!("Could not put the snapshot back in place: {e}. The disk is unchanged."))?;
    // Make the directory entry change durable before reporting success.
    if let Some(parent) = system_disk.parent() {
        let _ = fs::File::open(parent).and_then(|dir| dir.sync_all());
    }
    Ok(())
}

/// Remove the snapshot (and any leftover staging clone). Missing is not an error.
pub fn delete(vm_dir: &Path) -> Result<(), String> {
    for path in [snapshot_path(vm_dir), vm_dir.join(STAGING_FILE)] {
        match fs::remove_file(&path) {
            Ok(()) => {}
            Err(e) if e.kind() == io::ErrorKind::NotFound => {}
            Err(e) => return Err(format!("Could not delete the snapshot: {e}")),
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    struct Dir(PathBuf);
    impl Drop for Dir {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.0);
        }
    }

    fn bundle(tag: &str) -> (Dir, PathBuf, PathBuf) {
        let dir = std::env::temp_dir().join(format!(
            "ss-ncsnap-{tag}-{}-{:x}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos() as u64
        ));
        fs::create_dir_all(&dir).unwrap();
        let disk = dir.join("Test Mac.dsk");
        fs::write(&disk, b"before").unwrap();
        (Dir(dir.clone()), dir, disk)
    }

    fn copy(src: &Path, dst: &Path) -> io::Result<()> {
        fs::copy(src, dst).map(|_| ())
    }

    #[test]
    fn only_new_classic_launches_take_a_snapshot() {
        use crate::system_architecture::{COHERENT, NEWCLASSIC};
        assert!(required_for_launch(NEWCLASSIC));
        assert!(!required_for_launch(COHERENT), "coherent leaves the snapshot alone");
    }

    #[test]
    fn a_snapshot_holds_the_disk_as_it_was_before_the_session() {
        let (_guard, dir, disk) = bundle("take");
        assert!(!exists(&dir));
        take_with(&disk, &dir, copy).unwrap();
        assert!(exists(&dir));
        fs::write(&disk, b"after").unwrap();
        assert_eq!(fs::read(snapshot_path(&dir)).unwrap(), b"before");
        assert!(!dir.join(STAGING_FILE).exists());
    }

    #[test]
    fn the_next_new_classic_session_replaces_the_snapshot() {
        let (_guard, dir, disk) = bundle("replace");
        take_with(&disk, &dir, copy).unwrap();
        fs::write(&disk, b"session one").unwrap();
        take_with(&disk, &dir, copy).unwrap();
        assert_eq!(fs::read(snapshot_path(&dir)).unwrap(), b"session one");
        let snapshots = fs::read_dir(&dir)
            .unwrap()
            .filter(|e| e.as_ref().unwrap().file_name().to_string_lossy().contains("snapshot"))
            .count();
        assert_eq!(snapshots, 1, "exactly one snapshot per Mac");
    }

    #[test]
    fn revert_swaps_the_snapshot_in_and_consumes_it() {
        let (_guard, dir, disk) = bundle("revert");
        take_with(&disk, &dir, copy).unwrap();
        fs::write(&disk, b"after").unwrap();
        revert(&disk, &dir).unwrap();
        assert_eq!(fs::read(&disk).unwrap(), b"before");
        assert!(!exists(&dir));
        let again = revert(&disk, &dir).unwrap_err();
        assert!(again.contains("no snapshot"), "{again}");
        assert_eq!(fs::read(&disk).unwrap(), b"before", "a refused revert changes nothing");
    }

    #[test]
    fn a_failed_clone_refuses_and_keeps_the_previous_snapshot() {
        let (_guard, dir, disk) = bundle("refuse");
        take_with(&disk, &dir, copy).unwrap();
        fs::write(&disk, b"session one").unwrap();
        let refused = take_with(&disk, &dir, |_, dst| {
            fs::write(dst, b"partial").unwrap();
            Err(io::Error::new(io::ErrorKind::Unsupported, "Operation not supported"))
        })
        .unwrap_err();
        assert!(refused.contains("APFS snapshot"), "{refused}");
        assert!(refused.contains("Operation not supported"), "{refused}");
        assert_eq!(fs::read(snapshot_path(&dir)).unwrap(), b"before");
        assert!(!dir.join(STAGING_FILE).exists(), "a partial clone is removed");
        assert_eq!(fs::read(&disk).unwrap(), b"session one", "the disk is never touched");
    }

    #[test]
    fn a_missing_disk_is_refused_before_cloning() {
        let (_guard, dir, disk) = bundle("missing");
        fs::remove_file(&disk).unwrap();
        let refused = take_with(&disk, &dir, |_, _| panic!("must not clone")).unwrap_err();
        assert!(refused.contains("missing"), "{refused}");
    }

    #[test]
    fn delete_removes_the_snapshot_and_is_idempotent() {
        let (_guard, dir, disk) = bundle("delete");
        take_with(&disk, &dir, copy).unwrap();
        fs::write(dir.join(STAGING_FILE), b"x").unwrap();
        delete(&dir).unwrap();
        assert!(!exists(&dir));
        assert!(!dir.join(STAGING_FILE).exists());
        delete(&dir).unwrap();
        assert_eq!(fs::read(&disk).unwrap(), b"before");
    }

    /// The real primitive on the test host's temp volume (APFS on every supported Mac).
    #[cfg(target_os = "macos")]
    #[test]
    fn the_real_clone_is_a_copy_on_write_clone() {
        let (_guard, dir, disk) = bundle("clonefile");
        take_with(&disk, &dir, clonefile_only).unwrap();
        fs::write(&disk, b"after").unwrap();
        assert_eq!(fs::read(snapshot_path(&dir)).unwrap(), b"before");
        // clonefile refuses an existing destination, which take_with clears first.
        take_with(&disk, &dir, clonefile_only).unwrap();
        assert_eq!(fs::read(snapshot_path(&dir)).unwrap(), b"after");
    }
}
