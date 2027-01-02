//! Every eligible Mac gets its own NVRAM at its next cold start, unless its user said no.
//!
//! Technical: a Mac from before "Remember PRAM settings" became the default has neither a
//! device nor a recorded choice. Such a Mac has no working clock service, shows 12:00 AM while
//! it sleeps and forgets its PRAM settings, so the supervisor binds a device here, under the
//! bundle lease it already holds for the launch.
//!
//! Deliberate limits, so a later change does not widen them by accident:
//! - Cold starts only. A resumed or restored session keeps the machine it was saved with, and a
//!   Mac with a Suspended state waits until that session has been shut down.
//! - A failure never stops the Mac: it starts as it did before, and the next start tries again.
//! - No disk is opened or written, and nothing is imported from the legacy PRAM file.
use super::*;

/// Less free space than this on the Mac's volume, and no device is made.
///
/// The app's own small files still fit when almost nothing is free, but the engine's next write of
/// the store then fails: it stops, leaves an unfinished file behind, and refuses every later start
/// because of that file, also after space was freed (nvram_store_unix.cpp publish,
/// nvram_launch_owner.cpp census). The store needs well under 100 KB; the rest is for the logs and
/// disk writes of the same start. Nothing is reserved, so this does NOT help a Mac whose volume
/// fills up while it runs.
const SWITCH_ON_FREE_BYTES: u64 = 16 * 1024 * 1024;

/// What a start did about a Mac that has no NVRAM device.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum NvramAtStart {
    /// It has a device, its user said no, or it cannot have one (now).
    Unchanged,
    /// This start gave it a device. Mac OS begins with factory PRAM settings.
    TurnedOn,
    /// It should have one but creating it failed. The Mac starts without it, as before.
    Failed(String),
}

/// Whether a cold start of this Mac should give it a device.
///
/// A Spare Mac stays as it was copied: its baseline records whether a store existed, and a new
/// one would read as a change. New Classic has no NVRAM device to attach, so that Mac waits for
/// a Coherent start. What this does NOT check: Suspended states (`turn_on_native_nvram_at_start`)
/// and unfinished transitions on disk (`bind_new_native_nvram`).
pub fn native_nvram_due(profile: &VmProfile) -> bool {
    profile.native_nvram_device.is_none()
        && !profile.native_nvram_disabled
        && !profile.disposable
        && crate::system_architecture::effective(profile) != crate::system_architecture::NEWCLASSIC
        && profile_native_nvram_unavailable_reason(profile).is_none()
}

/// Move the leftover of an interrupted switch-on out of the way of a start. Admission refuses
/// any NVRAM folder without a binding, so without this a crash at the wrong moment would stop
/// the Mac for good. For every start, Resume and Restore included: they worked before too.
/// Whatever it does not recognise stays in place, and admission refuses it as before.
pub fn clear_unfinished_native_nvram(profile: &VmProfile, lease: &StorageLock) {
    if profile.native_nvram_device.is_none() {
        if let Err(error) = lease.set_aside_unused_creation(&vm_dir_for(&profile.id)) {
            eprintln!("[WARN] Unfinished NVRAM folder of '{}' stays: {error}", profile.id);
        }
    }
}

/// Give a Mac that is due its device. Call it for a cold start only, with this Mac's storage
/// lease held and its ROM already found, then read the profile again when it says `TurnedOn`.
pub fn turn_on_native_nvram_at_start(id: &str, lease: &StorageLock) -> NvramAtStart {
    let snapshots = crate::snapshots::snapshots_root(&vm_dir_for(id));
    let due = get_profile(id).is_ok_and(|profile| native_nvram_due(&profile))
        && crate::snapshots::has_suspended_snapshot(&snapshots) == Ok(false);
    if !due {
        return NvramAtStart::Unchanged;
    }
    match bind_new_native_nvram(id, lease, |_| {}) {
        Ok(()) => NvramAtStart::TurnedOn,
        Err(reason) => NvramAtStart::Failed(reason),
    }
}

/// Create a device and bind it to a Mac that has none. The one path for the Settings switch, a
/// cold start and OS 9.3 setup; `lease` must be this Mac's storage lease.
///
/// The intent is written first, then checked as the launch will check it, and one manifest save
/// binds it, together with what the caller changes in `also`. If a step fails, the files of this
/// attempt are renamed aside (never deleted) and neither change is saved, so the Mac can start as
/// before.
pub(super) fn bind_new_native_nvram(
    id: &str,
    lease: &StorageLock,
    also: impl FnOnce(&mut VmProfile),
) -> Result<(), String> {
    let bundle = vm_dir_for(id);
    let doing = "turn on Remember PRAM settings";
    lease
        .set_aside_unused_creation(&bundle)
        .map_err(|e| format!("Cannot {doing}: {e}"))?;
    crate::nvram_ownership::require_legacy_bundle(&bundle, doing)?;
    crate::nvram_ownership::require_no_full_state_transition(&bundle)?;
    if available_space(&bundle)? < SWITCH_ON_FREE_BYTES {
        return Err(format!(
            "There is not enough free space on the disk that holds this Mac. Free at least {} MB.",
            SWITCH_ON_FREE_BYTES / (1024 * 1024)
        ));
    }
    let bound = lease
        .begin_new_device(&bundle, crate::nvram_ownership::CONTEXT_DIGEST)
        .map_err(|e| format!("Could not create this Mac's NVRAM device: {e}"))
        .and_then(|journal| {
            let device = journal.identity.id.as_str().to_string();
            crate::nvram_ownership::admit_launch(&bundle, Some(&device))?;
            update_metadata(id, |vm| {
                vm.native_nvram_device = Some(device);
                vm.native_nvram_disabled = false;
                // As for Duplicate: a new device starts without the time zone that Guest Tools set.
                if let Some(tools) = vm.guest_tools_installed.as_mut() {
                    tools.tz_installed = false;
                }
                also(vm);
            })
        });
    let Err(error) = bound else { return Ok(()) };
    // A save can fail after the new library is already in place. Then the Mac IS bound, and
    // moving the folder away would leave it with a missing store that refuses every start.
    match get_profile(id) {
        Ok(vm) if vm.native_nvram_device.is_some() => Ok(()),
        Ok(_) => match lease.set_aside_unused_creation(&bundle) {
            Ok(_) => Err(error),
            Err(aside) => Err(format!("{error} ({aside})")),
        },
        Err(_) => Err(error),
    }
}
