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

/// Only the two-disc flow has a verified same-process restart. Do not silently
/// enable PRAM for existing Macs, or change their memory or graphics settings.
pub fn require_os93_machine(profile: &VmProfile) -> Result<(), String> {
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
    if profile.native_nvram_device.is_none()
        || profile.native_nvram_disabled
        || profile
            .rom_override
            .as_deref()
            .is_some_and(|s| !s.is_empty())
    {
        return Err("Use the universal Mac OS 9.2.2 ROM and turn on Remember PRAM settings so Startup Disk can restart from the hard disk.".into());
    }
    Ok(())
}

/// Begin or retry from the Library. The caller preflights the CD and companion
/// first. Commit the media, boot role and explicit consent together.
pub fn begin_os93_setup(id: &str, cd: &str, lease: &StorageLock) -> Result<VmProfile, String> {
    let vm_dir = vm_dir_for(id);
    lease.owns_bundle(&vm_dir).map_err(|e| e.to_string())?;
    if crate::snapshots::has_suspended_snapshot(&crate::snapshots::snapshots_root(&vm_dir))? {
        return Err("Resume this Mac and shut it down before starting 9.3 setup.".into());
    }
    let mut profiles = load_manifest();
    require_reference_not_foreign_in(id, Path::new(cd), &profiles)?;
    let vm = profiles
        .iter_mut()
        .find(|p| p.id == id)
        .ok_or_else(|| format!("Mac '{id}' not found"))?;
    require_os93_machine(vm)?;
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
    vm.os93_setup = Some(Os93Setup::Pending);
    vm.installer_media = Some(cd.to_owned());
    vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLER.into());
    vm.newworld_boot_detail = None;
    vm.last_modified = Some(now_timestamp());
    let updated = vm.clone();
    save_manifest_checked(&profiles)?;
    Ok(updated)
}

#[cfg(test)]
mod tests {
    use super::super::test_fixtures::{installed_native_profile, sample_request};
    use super::*;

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

    #[test]
    fn sample_disk_cannot_be_created_without_a_private_library() {
        test_without_library_override(|| {
            assert!(save_test_manifest(&[]).is_err());
            assert!(std::panic::catch_unwind(installed_native_profile).is_err());
        });
    }
}
