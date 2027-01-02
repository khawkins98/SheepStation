//! The boot role describes *which disk reached Finder*. It cannot certify the
//! files the guest installed. Only a separate, stopped-disk check can do that.
use super::*;
use crate::{machine_capability, native_target::NativeTarget, sheeppkg_v2};

#[derive(Debug, Copy, Clone, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum Os93Setup {
    Pending,
    Checking,
    Incomplete,
}

/// A disk backup can preserve the need to verify, never a live check.
/// A deferred attempt has no consent to attach setup media on restore.
#[derive(Debug, Copy, Clone, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum UnverifiedOs93Setup {
    Retry,
    Deferred,
}

pub(super) fn validate_os93_request(
    request: &CreateVmRequest,
    native: bool,
    capability: Option<&str>,
) -> Result<(), String> {
    let Some(cd) = request.os93_installer.as_deref() else {
        return Ok(());
    };
    if !native
        || capability != Some(machine_capability::ENHANCED)
        || request.os_target != "macos922"
        || request.machine_target != "newworld"
    {
        return Err(
            "Choose OS 9.3 (Enhanced) and a native Mac OS 9.2.2 disk for this setup.".into(),
        );
    }
    if !request.rom_override.is_empty() {
        return Err("Use the universal Mac OS 9.2.2 ROM for OS 9.3 setup.".into());
    }
    if cd.trim().is_empty()
        || match request.target_disk_mode.as_str() {
            "create" => request.disk_path != cd,
            "existing" => request.target_disk_path == cd,
            _ => true,
        }
    {
        return Err(
            "Supply the universal Mac OS 9.2.2 installer CD separately from the hard disk.".into(),
        );
    }
    require_reference_not_foreign("", Path::new(cd))?;
    Ok(())
}

/// The installer's Restart has to find the hard disk, and Startup Disk keeps that in PRAM.
const OS93_NEEDS_PRAM: &str = "Use the universal Mac OS 9.2.2 ROM and turn on Remember PRAM settings so Startup Disk can restart from the hard disk.";

/// What a Mac needs before 9.3 setup begins. Only the two-disc flow has a verified same-process
/// restart. A Mac that is due its own PRAM may begin, because `begin_os93_setup` gives it the
/// device that its next start would have given it. A recorded Off is refused, and so are memory
/// and graphics settings that do not fit: those are the user's choices, never changed silently.
pub fn require_os93_candidate(profile: &VmProfile) -> Result<(), String> {
    if !profile.is_native_separate_newworld()
        || profile.disposable
        || crate::system_architecture::effective(profile) != crate::system_architecture::COHERENT
        || machine_capability::effective(profile) != machine_capability::ENHANCED
        || NativeTarget::declared(profile.os_target.as_deref()) != Ok(NativeTarget::MacOs922)
        || profile
            .os_version
            .as_deref()
            .is_some_and(|v| v != "Mac OS 9.2.2")
    {
        return Err("Use an Enhanced Mac OS 9.2.2 Mac with its own hard disk.".into());
    }
    if profile.ram_mb != 256 {
        return Err("Choose 256 MB in Mac Memory before starting the 9.3 installer.".into());
    }
    if profile.hosted_opengl {
        return Err(
            "Restore Apple OpenGL and turn off Hosted OpenGL before starting the 9.3 installer."
                .into(),
        );
    }
    if (profile.native_nvram_device.is_none() && !native_nvram_due(profile))
        || profile.native_nvram_disabled
        || profile
            .rom_override
            .as_deref()
            .is_some_and(|s| !s.is_empty())
    {
        return Err(OS93_NEEDS_PRAM.into());
    }
    Ok(())
}

/// The same for a setup that starts now. By then the Mac must have its device: a start that could
/// not make one goes on without it, and setup must not.
pub fn require_os93_machine(profile: &VmProfile) -> Result<(), String> {
    require_os93_candidate(profile)?;
    if profile.native_nvram_device.is_none() {
        return Err(OS93_NEEDS_PRAM.into());
    }
    Ok(())
}

/// A session cannot carry the setup companion or the disk's verification state.
/// Saving a deferred disk would let a later restore claim a newer OS receipt
/// from a partial install. Suspend publishes the same snapshot before labeling
/// it, so even a failed suspend can leave such a session behind.
pub fn require_os93_snapshot_save(profile: &VmProfile) -> Result<(), String> {
    match profile.unverified_os93_setup() {
        None => Ok(()),
        Some(UnverifiedOs93Setup::Deferred) if profile.disposable => Err(
            "To save snapshots or suspend, finish OS 9.3 setup on the original Mac and create a new Spare Mac.".into(),
        ),
        Some(UnverifiedOs93Setup::Deferred) => Err(
            "OS 9.3 setup is unfinished. Shut down and finish setup in Enhanced mode or restore a disk backup from before setup to use snapshots and suspend.".into(),
        ),
        Some(UnverifiedOs93Setup::Retry) if profile.os93_setup == Some(Os93Setup::Incomplete)
            && profile.is_installed_newworld() => Err(
            "Shut down and choose Retry with CD in the Library to finish OS 9.3 setup before saving a snapshot or suspending.".into(),
        ),
        Some(UnverifiedOs93Setup::Retry) => Err(
            "Finish OS 9.3 setup and shut down normally before saving a snapshot or suspending.".into(),
        ),
    }
}

/// Begin or retry from the Library. The caller preflights the CD and companion
/// first. Commit the media, boot role and explicit consent together, and with them the NVRAM
/// device of a Mac that is still due one: a device that cannot be made leaves the Mac as it was,
/// instead of a setup whose start has to be refused.
pub fn begin_os93_setup(id: &str, cd: &str, lease: &StorageLock) -> Result<VmProfile, String> {
    let vm_dir = vm_dir_for(id);
    lease.owns_bundle(&vm_dir).map_err(|e| e.to_string())?;
    if crate::snapshots::has_suspended_snapshot(&crate::snapshots::snapshots_root(&vm_dir))? {
        return Err("Resume this Mac and shut it down before starting 9.3 setup.".into());
    }
    let profiles = load_manifest();
    require_reference_not_foreign_in(id, Path::new(cd), &profiles)?;
    let vm = profiles
        .iter()
        .find(|p| p.id == id)
        .ok_or_else(|| format!("Mac '{id}' not found"))?;
    require_os93_candidate(vm)?;
    if !vm.is_installed_newworld() && vm.os93_setup.is_none() {
        return Err("Finish setting up Mac OS 9.2.2 on this Mac first.".into());
    }
    let disk = owned_newworld_disk(vm)?;
    if cd.trim().is_empty() || disk == Path::new(cd) {
        return Err("Choose the universal Mac OS 9.2.2 installer CD.".into());
    }
    // Finder on the target does not certify an explicit setup attempt. Let it retry even
    // when an interrupted publication left an OS receipt; adoption owns completion.
    if vm.is_installed_newworld() && vm.os93_setup.is_none() {
        let receipts = crate::installed_state::installed_on_disk(vm, &vm_dir)?;
        if receipts.contains_key(sheeppkg_v2::SHEEPSTATION_OS_PACKAGE_ID) {
            return Err("SheepStation OS is already installed on this Mac.".into());
        }
    }
    let begin = |vm: &mut VmProfile| {
        vm.os93_setup = Some(Os93Setup::Pending);
        // The active attempt now suppresses receipts until adoption succeeds.
        vm.os93_setup_deferred = false;
        vm.installer_media = Some(cd.to_owned());
        vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLER.into());
        vm.newworld_boot_detail = None;
    };
    if native_nvram_due(vm) {
        bind_new_native_nvram(id, lease, begin)?;
    } else {
        update_metadata(id, begin)?;
    }
    get_profile(id)
}

#[cfg(test)]
mod tests {
    use super::super::test_fixtures::{installed_native_profile, sample_request, with_temp_dir};
    use super::*;
    use crate::upgrade_disc::{self, tests as disc};

    #[test]
    fn os93_setup_cannot_use_the_apple_only_boot_confirmation() {
        with_temp_dir(|_| {
            let mut profile = installed_native_profile();
            profile.machine_capability = Some("enhanced".into());
            profile.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLER.into());
            profile.os93_setup = Some(Os93Setup::Pending);
            let id = profile.id.clone();
            save_test_manifest(&[profile]).unwrap();
            assert!(mark_vm_installed(&id).is_err());
            assert!(get_profile(&id).unwrap().boots_native_newworld_installer());

            // A provisional role already saved by an earlier build cannot
            // certify a two-disc setup with just a 9.2.2 desktop either.
            update_metadata(&id, |p| {
                p.newworld_boot_role = Some(NEWWORLD_BOOT_TARGET_PENDING.into())
            })
            .unwrap();
            assert!(confirm_native_target_boot(&id).is_err());
            let unchanged = get_profile(&id).unwrap();
            assert!(!unchanged.is_installed_newworld());
            assert_eq!(unchanged.os93_setup, Some(Os93Setup::Pending));
        });
    }

    #[test]
    fn restored_partial_setup_cannot_borrow_a_later_verified_receipt() {
        with_temp_dir(|root| {
            let id = "partial-backup";
            let mut profile = disc::make_enhanced_mac(id);
            let dir = vm_dir_for(id);
            let disk = disc::disk_of(id);
            let bundle = disc::guest_bundle(&root.join("disc"));
            // Give the HFS+ fixture a real ATA partition map so restore can
            // exercise the installed role and its usual validation.
            let image = fs::read(&disk).unwrap();
            let (_, parts) = crate::apm::parse(&image).unwrap();
            let hfs = &parts[1];
            let mut ata = crate::apm::synthetic_apm_prefix(
                hfs.count,
                &crate::ata_driver::padded_driver_image(),
                true,
                b"MacHD",
                true,
            )
            .unwrap();
            ata.extend_from_slice(&image[hfs.start as usize * crate::apm::BS..]);
            ata.resize(ata.len() + 16 * crate::apm::BS, 0);
            fs::write(&disk, ata).unwrap();
            disc::guest_test_baseline(&disk);
            let copy = |index: usize| {
                let p = &bundle.catalog.packages[0].payloads[index];
                let file =
                    sheeppkg_v2::inspect_offline_payload_file(&bundle.media_path, &p.source_path)
                        .unwrap();
                crate::hfsplus_pkg_fs::install_file(
                    &disk,
                    &crate::hfsplus_pkg_fs::HfsPlusFileSpec {
                        install_path: &p.install_path,
                        data_fork: &file.data_fork,
                        resource_fork: &file.resource_fork,
                        file_type: file.file_type,
                        file_creator: file.creator,
                        fd_flags: file.fd_flags,
                    },
                )
                .unwrap();
            };
            profile.native_nvram_device = Some("test".into());
            profile.os93_setup = Some(Os93Setup::Incomplete);
            save_test_manifest(&[profile.clone()]).unwrap();
            // One Read Me can identify a previous release during normal
            // reconciliation. It cannot certify this unfinished setup.
            copy(1);
            assert!(require_os93_snapshot_save(&profile)
                .unwrap_err()
                .contains("Retry with CD"));
            let partial = create_disk_backup(id, true).unwrap();
            assert_eq!(partial.os93_unverified, Some(UnverifiedOs93Setup::Retry));
            copy(0);
            disc::write_guest_marker(&disk, b"SS93-v1 app=0");
            let lease = lock_storage(id).unwrap();
            assert!(upgrade_disc::adopt_guest_install(&profile, &dir, &lease, &bundle).unwrap());
            update_metadata(id, |p| p.os93_setup = None).unwrap();
            drop(lease);
            assert!(disc::status_of(id, &bundle).already_upgraded);
            let complete = create_disk_backup(id, true).unwrap();
            assert!(serde_json::to_value(&complete)
                .unwrap()
                .get("os93Unverified")
                .is_none());

            restore_disk_backup(id, &partial.id).unwrap();
            assert!(!disc::status_of(id, &bundle).already_upgraded);
            let restored = get_profile(id).unwrap();
            assert!(restored.is_installed_newworld());
            assert_eq!(restored.os93_setup, Some(Os93Setup::Incomplete));
            disc::start_check(id).unwrap();
            assert!(!disc::status_of(id, &bundle).already_upgraded);

            restore_disk_backup(id, &complete.id).unwrap();
            assert_eq!(get_profile(id).unwrap().os93_setup, None);
            require_os93_snapshot_save(&get_profile(id).unwrap()).unwrap();
            assert!(disc::status_of(id, &bundle).already_upgraded);

            let rollback = list_disk_backups(id)
                .unwrap()
                .into_iter()
                .find(|b| b.reason == "pre-restore" && b.sha256 == partial.sha256)
                .unwrap();
            assert_eq!(rollback.os93_unverified, Some(UnverifiedOs93Setup::Retry));
            set_machine_capability(id, None).unwrap();
            assert!(disc::status_of(id, &bundle).already_upgraded);
            restore_disk_backup(id, &rollback.id).unwrap();
            let faithful = get_profile(id).unwrap();
            assert_eq!(faithful.os93_setup, None);
            assert!(faithful.os93_setup_deferred);
            assert!(!disc::status_of(id, &bundle).already_upgraded);
            set_machine_capability(id, Some("enhanced".into())).unwrap();
            let status = disc::status_of(id, &bundle);
            assert!(!status.already_upgraded && status.eligible);
            // This disk could otherwise be saved, successfully upgraded, then
            // restored without the flag that keeps its newer receipt suppressed.
            assert!(require_os93_snapshot_save(&get_profile(id).unwrap()).is_err());
            // Opting out of an active attempt must also keep the later
            // receipt suppressed on this installed-role disk.
            restore_disk_backup(id, &rollback.id).unwrap();
            assert_eq!(
                get_profile(id).unwrap().os93_setup,
                Some(Os93Setup::Incomplete)
            );
            set_machine_capability(id, None).unwrap();
            assert!(!disc::status_of(id, &bundle).already_upgraded);
            set_machine_capability(id, Some("enhanced".into())).unwrap();
            assert!(!disc::status_of(id, &bundle).already_upgraded);
            let cd = root.join("apple.iso");
            fs::write(&cd, b"preflighted separately").unwrap();
            let lease = lock_storage(id).unwrap();
            let retry = begin_os93_setup(id, cd.to_str().unwrap(), &lease).unwrap();
            assert!(!retry.os93_setup_deferred);
            assert_eq!(retry.os93_setup, Some(Os93Setup::Pending));
            assert!(retry.boots_native_newworld_installer());
        });
    }

    #[test]
    fn snapshot_save_stays_blocked_after_opt_out_until_a_clean_disk_is_restored() {
        with_temp_dir(|_| {
            let mut profile = super::super::test_fixtures::small_native_profile();
            profile.machine_capability = Some("enhanced".into());
            save_test_manifest(&[profile.clone()]).unwrap();
            let id = &profile.id;
            let clean = create_disk_backup(id, true).unwrap();
            let can_save = || require_os93_snapshot_save(&get_profile(id).unwrap());
            can_save().unwrap();
            for phase in [
                Os93Setup::Pending,
                Os93Setup::Checking,
                Os93Setup::Incomplete,
            ] {
                update_metadata(id, |p| p.os93_setup = Some(phase)).unwrap();
                assert!(can_save().is_err());
            }
            set_machine_capability(id, None).unwrap();
            assert!(can_save().unwrap_err().contains("disk backup"));
            let deferred = get_profile(id).unwrap();
            let mut spare = deferred.clone();
            spare.disposable = true;
            assert!(require_os93_snapshot_save(&spare).unwrap_err().contains("original Mac"));
            assert!(set_system_architecture(id, Some("newclassic".into())).is_err());
            assert!(take_newclassic_snapshot_with(&deferred, |_, _| {
                panic!("an unverified disk must not replace the New Classic snapshot")
            })
            .unwrap_err()
            .contains("disk backup"));
            set_machine_capability(id, Some("enhanced".into())).unwrap();
            assert!(can_save().is_err());
            restore_disk_backup(id, &clean.id).unwrap();
            can_save().unwrap();
            set_machine_capability(id, None).unwrap();
            can_save().unwrap();
        });
    }

    #[test]
    fn opting_out_retains_verification_without_restoring_consent() {
        with_temp_dir(|_| {
            let mut profile = super::super::test_fixtures::small_native_profile();
            profile.machine_capability = Some("enhanced".into());
            profile.os93_setup = Some(Os93Setup::Pending);
            save_test_manifest(&[profile.clone()]).unwrap();
            let id = &profile.id;
            let active = create_disk_backup(id, true).unwrap();
            let duplicate = duplicate_profile(id, "Copy").unwrap();
            assert_eq!(duplicate.os93_setup, None);
            assert!(duplicate.os93_setup_deferred);
            assert!(require_os93_snapshot_save(&duplicate).is_err());
            set_machine_capability(id, None).unwrap();
            let deferred = create_disk_backup(id, true).unwrap();
            assert_eq!(
                deferred.os93_unverified,
                Some(UnverifiedOs93Setup::Deferred)
            );
            set_machine_capability(id, Some("enhanced".into())).unwrap();
            restore_disk_backup(id, &active.id).unwrap();
            let active = get_profile(id).unwrap();
            assert!(active.boots_native_newworld_installer());
            assert_eq!(active.os93_setup, Some(Os93Setup::Incomplete));
            restore_disk_backup(id, &deferred.id).unwrap();
            let inactive = get_profile(id).unwrap();
            assert!(inactive.boots_native_newworld_installer());
            assert_eq!(inactive.os93_setup, None);
            assert!(inactive.os93_setup_deferred);
        });
    }

    #[test]
    fn only_explicit_enhanced_native_setup_can_add_a_companion() {
        let mut req = sample_request();
        assert!(validate_os93_request(&req, false, None).is_ok());
        req.os93_installer = Some("apple.iso".into());
        req.os_target = "macos922".into();
        req.machine_target = "newworld".into();
        req.target_disk_mode = "create".into();
        req.disk_path = "apple.iso".into();
        assert!(validate_os93_request(&req, true, None).is_err());
        assert!(validate_os93_request(&req, false, Some("enhanced")).is_err());
        req.target_disk_mode = "existing".into();
        req.target_disk_path = req.disk_path.clone();
        assert!(validate_os93_request(&req, true, Some("enhanced")).is_err());
    }

    #[test]
    fn preferring_enhanced_does_not_opt_in_and_cannot_override_machine_refusals() {
        super::super::test_fixtures::with_temp_dir(|_| {
            let mut vm = installed_native_profile();
            vm.machine_capability = Some("enhanced".into());
            vm.native_nvram_device = Some("test".into());
            vm.ram_mb = 256;
            assert_eq!(vm.os93_setup, None);
            require_os93_machine(&vm).unwrap();
            vm.native_nvram_disabled = true;
            assert!(require_os93_machine(&vm).is_err());
            vm.native_nvram_disabled = false;
            vm.machine_capability = None;
            assert!(require_os93_machine(&vm).is_err());
            vm.machine_capability = Some("enhanced".into());
            vm.os_target = Some("macos921".into());
            assert!(require_os93_machine(&vm).is_err());
            vm.os_target = Some("macos922".into());
            vm.disposable = true;
            assert!(require_os93_machine(&vm).is_err());
        });
    }

    #[test]
    fn library_retry_uses_the_same_disk_and_does_not_certify_an_early_restart() {
        super::super::test_fixtures::with_temp_dir(|dir| {
            let mut profile = installed_native_profile();
            let id = profile.id.clone();
            profile.ram_mb = 256;
            profile.machine_capability = Some("enhanced".into());
            profile.native_nvram_device = Some("test".into());
            profile.runtime_optical_media = Some("/saved/data.iso".into());
            save_test_manifest(&[profile.clone()]).unwrap();
            let original = fs::read(profile.system_disk.as_ref().unwrap()).unwrap();
            let lease = StorageLock::acquire(&vm_dir_for(&id)).unwrap();
            let other = dir.join("other.sheepvm");
            fs::create_dir(&other).unwrap();
            let wrong = StorageLock::acquire(&other).unwrap();
            let cd = dir.join("Mac OS 9.2.2.iso");
            fs::write(&cd, b"preflighted separately").unwrap();
            let cd = cd.to_str().unwrap();
            assert!(begin_os93_setup(&id, cd, &wrong).is_err());
            assert!(
                begin_os93_setup(&id, profile.system_disk.as_deref().unwrap(), &lease).is_err()
            );
            assert_eq!(get_profile(&id).unwrap().os93_setup, None);
            let pending = begin_os93_setup(&id, cd, &lease).unwrap();
            assert!(pending.boots_native_newworld_installer());
            assert_eq!(pending.os93_setup, Some(Os93Setup::Pending));
            assert_eq!(pending.installer_media.as_deref(), Some(cd));
            assert_eq!(pending.runtime_optical_media, profile.runtime_optical_media);
            assert_eq!(pending.system_disk, profile.system_disk);
            let reached = confirm_native_target_boot_from_installer(&id).unwrap();
            assert!(reached.is_installed_newworld());
            assert_eq!(reached.os93_setup, Some(Os93Setup::Checking));
            assert!(writable_volumes_reason(&reached).is_some());
            assert!(create_work_disk_with_lock(&id, "Work", 64, &lease).is_err());
            assert!(get_profile(&id).unwrap().writable_volumes.is_empty());
            assert!(
                crate::installed_state::recorded_for_display(&reached, &vm_dir_for(&id))
                    .unwrap()
                    .is_empty()
            );
            update_metadata(&id, |p| p.os93_setup = Some(Os93Setup::Incomplete)).unwrap();
            let retry = begin_os93_setup(&id, cd, &lease).unwrap();
            assert_eq!(retry.os93_setup, Some(Os93Setup::Pending));
            assert_eq!(original, fs::read(retry.system_disk.unwrap()).unwrap());
        });
    }
}
