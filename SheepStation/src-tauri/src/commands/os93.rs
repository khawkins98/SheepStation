//! The guest is the only writer during setup. The launcher owns the read-only
//! companion for one process (including Restart) and checks the stopped target
//! before telling the Library that any package is present.
use crate::{
    installed_state, machine_capability, rpc_client, sheeppkg_v2,
    supervisor::*,
    upgrade_disc::{self, LoadedUpgradeDiscBundle},
    vm::{self, Os93Setup, VmProfile},
    volumes,
};
use std::{
    collections::HashMap,
    fs,
    io::{Read, Write},
    os::unix::fs::{DirBuilderExt, OpenOptionsExt},
    path::{Path, PathBuf},
    sync::{atomic::{AtomicU64, Ordering}, Arc, OnceLock},
};
use tauri::{Emitter, Manager};

const STARTUP: &str = "NS_OS93_STARTUP";

fn bundle() -> Result<LoadedUpgradeDiscBundle, String> {
    let dir = upgrade_disc::locate_bundle_dir_with_resource_dir(None).ok_or(
        "The 9.3 companion is missing. Use a SheepStation build that includes the installer.",
    )?;
    upgrade_disc::load_pinned_upgrade_disc_bundle(&dir)
}

// The classic installer recognises the running Apple System Folder by
// its exact locked CD volume name. An equivalent ROM alone is insufficient.
fn check_cd(cd: &str) -> Result<usize, String> {
    let media = crate::media_ops::inspect_media(std::path::Path::new(cd))?;
    if media.volume != "Mac OS 9.2.2" || !media.is_bootable() {
        return Err("Choose the universal install CD named Mac OS 9.2.2.".into());
    }
    media.partition_index.ok_or("Choose a partitioned Mac OS 9.2.2 install CD.".into())
}

pub(crate) fn preflight(cd: &str) -> Result<(), String> {
    check_cd(cd)?;
    let rom = resolve_media_rom(cd)?;
    if rom.family != "v02.28" {
        return Err("Choose the universal Mac OS 9.2.2 install CD with its original ROM.".into());
    }
    run_native_newworld_preflight(Some(cd), None, None, None, Some(&media_rom_env(&rom)?))?;
    upgrade_disc::verify_guest_companion(&bundle()?)
}

/// Check everything, then begin setup on a stopped Mac. Also says whether this gave the Mac its
/// own PRAM, so that the caller can tell the user.
fn begin_stopped(id: &str, installer_path: &str) -> Result<(VmProfile, bool), String> {
    vm::require_plain_vm_id(id)?;
    let lease = vm::lock_storage(id)?;
    let profile = vm::get_profile(id)?;
    vm::require_os93_candidate(&profile)?;
    // A retry can still be on a blank target or require guest disk
    // repair after an interruption. Only new upgrades start on a
    // fully installed and clean 9.2.2 volume.
    if profile.os93_setup.is_none() && profile.is_installed_newworld() {
        upgrade_disc::verify_guest_target(&vm::owned_newworld_disk(&profile)?)?;
    }
    preflight(installer_path)?;
    let begun = vm::begin_os93_setup(id, installer_path, &lease)?;
    let pram_turned_on =
        profile.native_nvram_device.is_none() && begun.native_nvram_device.is_some();
    Ok((begun, pram_turned_on))
}

#[tauri::command]
pub async fn begin_os93_setup(
    app: tauri::AppHandle,
    id: String,
    installer_path: String,
) -> Result<VmProfile, crate::error::CommandError> {
    let (result, pram_turned_on) = run_stopped_vm_op(
        app.clone(),
        "prepare OS 9.3 setup",
        id,
        "Shut down this Mac before starting 9.3 setup.",
        "Wait for startup to finish before starting 9.3 setup.",
        "Wait for the current disk operation to finish.",
        move |id| begin_stopped(id, &installer_path),
    )
    .await?;
    // The same words as after the start that would have done it. That start now finds it done.
    if pram_turned_on {
        report_nvram_at_start(Some(&app), &result, &vm::NvramAtStart::TurnedOn);
    }
    let _ = app.emit("vm-updated", serde_json::json!({ "id": result.id }));
    Ok(result)
}

// A fresh disk can be initialized by Drive Setup during this very session.
// In that case bind the first verified ATA0 System boot on Restart, then
// check it against the stopped disk before any host receipt is published.
fn target_partition(profile: &VmProfile) -> Result<OnceLock<usize>, String> {
    let path = profile.system_disk.as_deref().ok_or("Missing 9.3 setup disk.")?;
    let partition = OnceLock::new();
    if profile.system_disk_format.as_deref() == Some(vm::SYSTEM_DISK_BLANK)
        && profile.system_disk_import.is_none()
    {
        let mut header = [0u8; 1024];
        fs::File::open(path)
            .and_then(|mut f| f.read_exact(&mut header))
            .map_err(|e| format!("Cannot read the 9.3 setup disk. {e}"))?;
        if header == [0; 1024] {
            return Ok(partition);
        }
    }
    let index = crate::media_ops::inspect_media(std::path::Path::new(path))?
        .partition_index
        .ok_or("The 9.3 setup disk needs an Apple Partition Map.")?;
    Ok(OnceLock::from(index))
}

/// The app may be replaced during a live install. Stage a private, bounded
/// copy and verify that exact image against the original pin before exposing
/// its path to the engine. Keep it out of the user's volume list and backups.
pub(crate) struct Companion {
    bundle: LoadedUpgradeDiscBundle,
    pub(crate) cd_partition: usize,
    pub(crate) target_partition: Arc<OnceLock<usize>>,
}

impl Drop for Companion {
    fn drop(&mut self) {
        let _ = fs::remove_file(&self.bundle.media_path);
        for name in [
            upgrade_disc::UPGRADE_DISC_CATALOG_FILENAME,
            upgrade_disc::UPGRADE_DISC_PIN_FILENAME,
        ] {
            let _ = fs::remove_file(self.bundle.dir.join(name));
        }
        let _ = fs::remove_dir(&self.bundle.dir);
    }
}

impl Companion {
    fn stage(
        mut source: LoadedUpgradeDiscBundle,
        cd_partition: usize,
        target_partition: OnceLock<usize>,
    ) -> Result<Self, String> {
        static NEXT: AtomicU64 = AtomicU64::new(0);
        let seq = NEXT.fetch_add(1, Ordering::Relaxed);
        let now = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .map_err(|e| e.to_string())?
            .as_nanos();
        let dir = std::env::temp_dir().join(format!("os93-{}-{now}-{seq}", std::process::id()));
        fs::DirBuilder::new()
            .mode(0o700)
            .create(&dir)
            .map_err(|e| format!("Could not prepare the 9.3 companion: {e}"))?;
        let image = std::mem::replace(&mut source.media_path, dir.join(&source.pin.image_filename));
        source.dir = dir;
        let staged = Self {
            bundle: source,
            cd_partition,
            target_partition: Arc::new(target_partition),
        };
        let b = &staged.bundle;
        let write = |path: PathBuf, data: &[u8]| {
            fs::OpenOptions::new()
                .write(true)
                .create_new(true)
                .mode(0o400)
                .open(path)
                .and_then(|mut f| f.write_all(data))
                .map_err(|e| format!("Cannot stage the 9.3 companion: {e}"))
        };
        write(
            b.dir.join(upgrade_disc::UPGRADE_DISC_CATALOG_FILENAME),
            &b.catalog_bytes,
        )?;
        write(
            b.dir.join(upgrade_disc::UPGRADE_DISC_PIN_FILENAME),
            &serde_json::to_vec(&b.pin).map_err(|e| e.to_string())?,
        )?;
        let mut bytes = vec![];
        fs::OpenOptions::new()
            .read(true)
            .custom_flags(libc::O_NOFOLLOW)
            .open(image)
            .and_then(|f| {
                f.take(b.catalog.media.image_size_bytes + 1)
                    .read_to_end(&mut bytes)
            })
            .map_err(|e| format!("Cannot read the 9.3 companion: {e}"))?;
        write(b.media_path.clone(), &bytes)?;
        drop(bytes);
        upgrade_disc::verify_guest_companion(b)?;
        Ok(staged)
    }

    fn media_path(&self) -> Result<&str, String> {
        self.bundle
            .media_path
            .to_str()
            .ok_or_else(|| "Invalid 9.3 companion path.".into())
    }
}

/// Read only host receipts here. Package recovery under this launch's lease
/// has already reconciled them against the stopped system disk.
/// Enforce the same deferred-setup and baseline guards as `detect_installed_os_version`
/// so launch title, live rename, and Dock icon agree without opening the running disk.
pub(crate) fn installed_version_in(
    profile: &VmProfile,
    vm_dir: &Path,
) -> Option<sheeppkg_v2::SheepStationOsVersion> {
    if profile.os93_setup.is_some()
        || profile.os93_setup_deferred
        || !profile.is_installed_newworld()
        || sheeppkg_v2::require_upgrade_baseline(profile).is_err()
    {
        return None;
    }
    let recorded = installed_state::recorded_for_display(profile, vm_dir).ok()?;
    let receipt = recorded.get(sheeppkg_v2::SHEEPSTATION_OS_PACKAGE_ID)?;
    sheeppkg_v2::SheepStationOsVersion::from_receipt(&receipt.version)
        .ok()
        .filter(|os| *os > sheeppkg_v2::SheepStationOsVersion::V9_2_2)
}

pub(crate) fn launch(
    profile: &VmProfile,
    rom: Option<&str>,
    env: &mut HashMap<String, String>,
) -> Result<Option<Companion>, String> {
    env.remove(STARTUP);
    if machine_capability::effective(profile) != machine_capability::ENHANCED {
        return Ok(None);
    }
    if profile.os93_setup.is_some()
        && matches!(
            profile.newworld_boot_role.as_deref(),
            Some(vm::NEWWORLD_BOOT_TARGET_PENDING | vm::NEWWORLD_BOOT_TARGET_FAILED)
        )
    {
        return Err("Retry OS 9.3 setup with the Mac OS 9.2.2 CD.".into());
    }
    if profile.os93_setup.is_none() || !profile.boots_native_newworld_installer() {
        return Ok(None);
    }
    vm::require_os93_machine(profile)?;
    if rom != Some("v02.28") {
        return Err("9.3 setup requires the universal Mac OS 9.2.2 CD.".into());
    }
    let cd_partition = check_cd(
        profile
            .installer_media
            .as_deref()
            .ok_or("Choose the Mac OS 9.2.2 CD again.")?,
    )?;
    let disc = Companion::stage(bundle()?, cd_partition, target_partition(profile)?)?;
    env.insert(STARTUP.into(), "installer".into());
    env.insert("NS_M18_DISK_CLASSIC".into(), "1".into());
    env.insert(
        "NS_M18_DISK_CLASSIC_IMAGE".into(),
        disc.media_path()?.into(),
    );
    env.insert("NS_M18_DISK_CLASSIC_RO".into(), "1".into());
    env.insert("NS_M18_DISK_CLASSIC_DELAY".into(), "3".into());
    Ok(Some(disc))
}

fn can_detach_setup(profile: &VmProfile, generation: &AtomicU64, run: u64) -> bool {
    profile.os93_setup == Some(Os93Setup::Checking)
        && profile.is_installed_newworld()
        && machine_capability::effective(profile) == machine_capability::ENHANCED
        && generation.load(Ordering::Acquire) == run
}

/// The engine asks the guest File Manager to put away the original Apple CD
/// when this exact companion detaches. Never use Force Eject or change the
/// runtime disc saved for a normal launch, even if the guest refuses.
pub(crate) fn detach_after_restart(app: tauri::AppHandle, id: String, run: u64) {
    std::thread::spawn(move || {
        for _ in 0..5 {
            let result = with_checked_rpc_context(
                app.state::<AppState>().inner(),
                &id,
                |rv| {
                    if rv.run_id.load(Ordering::Acquire) != run {
                        return Ok(None);
                    }
                    rv.os93_companion
                        .as_ref()
                        .map(|d| d.media_path().map(|p| (p.to_owned(), Arc::clone(&rv.run_id))))
                        .transpose()
                },
                |client, context| {
                    let Some((path, generation)) = context else {
                        return Ok(true);
                    };
                    // The log reader can advance the generation while this
                    // thread is opening RPC or reading the manifest.
                    if !can_detach_setup(&vm::get_profile(&id)?, &generation, run) {
                        return Ok(true);
                    }
                    let reply = client.with_read_timeout(VOLUME_RPC_TIMEOUT, |client| {
                        client.invoke_string(rpc_client::METHOD_VOLUME_DETACH, &path)
                    })?;
                    Ok(volumes::parse_status(&reply)?.ok)
                },
            );
            if matches!(result, Ok(None | Some(true))) {
                return;
            }
            std::thread::sleep(std::time::Duration::from_secs(2));
        }
        eprintln!("[OS93] {id}: companion still attached. A shutdown will release it.");
    });
}

/// Called while the stopped process still owns the storage lease. A child
/// exit code alone never authorises receipt publication. The target must
/// have reached Finder and the complete guest payload must match.
pub(crate) fn finish(
    id: &str,
    lease: &vm::StorageLock,
    disc: Option<&Companion>,
    clean_exit: bool,
) -> Result<(), String> {
    let profile = vm::get_profile(id)?;
    let Some(phase) = profile.os93_setup else {
        return Ok(());
    };
    if machine_capability::effective(&profile) != machine_capability::ENHANCED {
        return Ok(());
    }
    lease
        .owns_bundle(&vm::vm_dir_for(id))
        .map_err(|e| e.to_string())?;
    if !clean_exit {
        return vm::update_metadata(id, |p| p.os93_setup = Some(Os93Setup::Incomplete));
    }
    if phase != Os93Setup::Checking || !profile.is_installed_newworld() {
        return Ok(());
    }
    let result = (|| {
        let fallback;
        let loaded = match disc {
            Some(disc) => {
                let stopped = target_partition(&profile)?;
                if stopped.get().is_none() || stopped.get() != disc.target_partition.get() {
                    return Err("The startup partition differs from the 9.3 installation disk.".into());
                }
                &disc.bundle
            }
            None => {
                fallback = bundle()?;
                &fallback
            }
        };
        upgrade_disc::adopt_guest_install(&profile, &vm::vm_dir_for(id), lease, loaded)
    })();
    let next = if matches!(result, Ok(true)) {
        None
    } else {
        Some(Os93Setup::Incomplete)
    };
    vm::update_metadata(id, |p| p.os93_setup = next)?;
    result.map(|_| ())
}

#[cfg(test)]
mod tests {
    use super::*;
    use vm::test_fixtures::{installed_native_profile, with_temp_dir};

    #[test]
    fn setup_discs_are_retired_only_for_the_confirmed_hard_disk_generation() {
        with_temp_dir(|_| {
            let mut profile = installed_native_profile();
            profile.machine_capability = Some("enhanced".into());
            profile.runtime_optical_media = Some("/saved-for-next-boot.iso".into());
            let generation = AtomicU64::new(2);
            assert!(!can_detach_setup(&profile, &generation, 2));
            profile.os93_setup = Some(Os93Setup::Pending);
            profile.newworld_boot_role = Some(vm::NEWWORLD_BOOT_INSTALLER.into());
            vm::save_test_manifest(&[profile.clone()]).unwrap();
            assert!(!can_detach_setup(&profile, &generation, 2));
            let mut checking = vm::confirm_native_target_boot_from_installer(&profile.id).unwrap();
            assert!(can_detach_setup(&checking, &generation, 2));
            assert_eq!(checking.runtime_optical_media, profile.runtime_optical_media);
            generation.store(3, Ordering::Release);
            assert!(!can_detach_setup(&checking, &generation, 2));
            checking.machine_capability = None;
            assert!(!can_detach_setup(&checking, &generation, 3));
        });
    }

    #[test]
    fn only_a_fresh_uninitialized_disk_can_defer_its_partition_to_drive_setup() {
        with_temp_dir(|dir| {
            let path = dir.join("blank.dsk");
            fs::write(&path, [0; 4096]).unwrap();
            let mut profile = installed_native_profile();
            profile.system_disk = Some(path.to_str().unwrap().into());
            profile.system_disk_format = None;
            assert!(target_partition(&profile).is_err());
            profile.system_disk_format = Some(vm::SYSTEM_DISK_BLANK.into());
            let expected = target_partition(&profile).unwrap();
            assert!(expected.get().is_none());
            assert_eq!(*expected.get_or_init(|| 8), 8);
            assert_ne!(*expected.get_or_init(|| 6), 6);
            fs::write(&path, [1; 4096]).unwrap();
            assert!(target_partition(&profile).is_err());
        });
    }

    #[test]
    fn stale_setup_choices_never_activate_faithful_or_an_unrequested_install() {
        with_temp_dir(|_| {
            let mut profile = installed_native_profile();
            let mut env = HashMap::from([(STARTUP.to_string(), "installer".into())]);
            profile.os93_setup = Some(Os93Setup::Pending);
            profile.newworld_boot_role = Some(vm::NEWWORLD_BOOT_INSTALLER.into());
            assert!(launch(&profile, Some("v02.28"), &mut env)
                .unwrap()
                .is_none());
            assert!(env.is_empty());
            profile.machine_capability = Some("enhanced".into());
            profile.os93_setup = None;
            assert!(launch(&profile, Some("v02.28"), &mut env)
                .unwrap()
                .is_none());
            assert!(env.is_empty());
            profile.os93_setup = Some(Os93Setup::Pending);
            profile.ram_mb = 256;
            profile.native_nvram_device = Some("test".into());
            assert!(launch(&profile, Some("v02.27"), &mut env).is_err());
            assert!(env.is_empty());
            for role in [vm::NEWWORLD_BOOT_TARGET_PENDING, vm::NEWWORLD_BOOT_TARGET_FAILED] {
                profile.newworld_boot_role = Some(role.into());
                assert!(launch(&profile, Some("v02.28"), &mut env)
                    .is_err_and(|reason| reason.contains("Retry")));
            }
            profile.newworld_boot_role = Some(vm::NEWWORLD_BOOT_INSTALLED.into());
            profile.os93_setup = Some(Os93Setup::Checking);
            assert!(launch(&profile, Some("v02.28"), &mut env)
                .unwrap()
                .is_none());
            assert!(env.is_empty());
        });
    }

    #[test]
    fn a_cancelled_or_forced_stop_cannot_publish_receipts() {
        with_temp_dir(|_| {
            let mut profile = installed_native_profile();
            let id = profile.id.clone();
            let dir = vm::vm_dir_for(&id);
            let lease = vm::StorageLock::acquire(&dir).unwrap();
            profile.machine_capability = Some("enhanced".into());
            profile.os93_setup = Some(Os93Setup::Pending);
            profile.newworld_boot_role = Some(vm::NEWWORLD_BOOT_INSTALLER.into());
            vm::save_test_manifest(&[profile]).unwrap();
            finish(&id, &lease, None, true).unwrap();
            assert_eq!(
                vm::get_profile(&id).unwrap().os93_setup,
                Some(Os93Setup::Pending)
            );
            vm::confirm_native_target_boot_from_installer(&id).unwrap();
            finish(&id, &lease, None, false).unwrap();
            let stopped = vm::get_profile(&id).unwrap();
            assert_eq!(stopped.os93_setup, Some(Os93Setup::Incomplete));
            assert!(installed_state::recorded_for_display(&stopped, &dir)
                .unwrap()
                .is_empty());
        });
    }

    #[test]
    fn a_mac_that_is_due_its_pram_may_begin_but_never_run_setup_without_it() {
        with_temp_dir(|dir| {
            let mut profile = installed_native_profile();
            let id = profile.id.clone();
            profile.ram_mb = 256;
            profile.machine_capability = Some("enhanced".into());
            profile.media_rom = Some(
                serde_json::from_value(serde_json::json!({
                    "path": "/test/rom", "family": "v02.28", "asset": "rom-newworld-922",
                    "sha256": "", "md5": "", "source_path": "/test/cd", "source_size": 0,
                    "source_mtime_ns": 0, "filesystem": "hfs", "catalog_path": "ROM",
                }))
                .unwrap(),
            );
            // A retry, because a first setup also inspects a real disk before the CD.
            profile.os93_setup = Some(Os93Setup::Incomplete);
            vm::save_test_manifest(&[profile.clone()]).unwrap();
            assert!(vm::native_nvram_due(&vm::get_profile(&id).unwrap()));

            // The checks reach the CD, and a wrong one leaves the Mac without a device.
            let cd = dir.join("not-a-cd.iso");
            fs::write(&cd, b"text").unwrap();
            let refused = begin_stopped(&id, cd.to_str().unwrap()).unwrap_err();
            assert!(!refused.contains("PRAM"), "{refused}");
            let after = vm::get_profile(&id).unwrap();
            assert_eq!(after.native_nvram_device, None);
            assert_eq!(after.os93_setup, Some(Os93Setup::Incomplete));

            // Without the device its Restart could not find the hard disk.
            profile.os93_setup = Some(Os93Setup::Pending);
            profile.newworld_boot_role = Some(vm::NEWWORLD_BOOT_INSTALLER.into());
            let mut env = HashMap::new();
            let refused = launch(&profile, Some("v02.28"), &mut env).err().unwrap();
            assert!(refused.contains("turn on Remember PRAM settings"), "{refused}");
            assert!(env.is_empty());
        });
    }
}
