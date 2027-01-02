use crate::commands::snapshots::SnapshotOpGuard;
use crate::supervisor::{run_blocking_state, staged_cache_dir, AppState, StoppedVmOpGuard};
use crate::{installed_state, package_install, sheeppkg_v2, snapshots, upgrade_disc, vm};
use std::path::{Path, PathBuf};
use tauri::{Emitter, Manager, State};

fn runtime_busy_reason(state: &AppState, id: &str) -> Option<String> {
    if state
        .running
        .lock()
        .map(|running| running.contains_key(id))
        .unwrap_or(true)
    {
        return Some(
            "Shut down this Mac before installing the OS upgrade.".to_string(),
        );
    }
    if state
        .launches_in_flight
        .lock()
        .map(|launching| launching.contains(id))
        .unwrap_or(true)
    {
        return Some(
            "Wait for startup to finish before installing the OS upgrade.".to_string(),
        );
    }
    if state
        .stopped_ops_in_flight
        .lock()
        .map(|ops| ops.contains(id))
        .unwrap_or(true)
    {
        return Some(
            "Wait for another disk operation on this Mac to finish before installing the OS upgrade."
                .to_string(),
        );
    }
    if state
        .snapshot_ops_in_flight
        .lock()
        .map(|ops| ops.contains(id))
        .unwrap_or(true)
    {
        return Some(
            "Wait for the snapshot operation on this Mac to finish before installing the OS upgrade."
                .to_string(),
        );
    }
    None
}

fn has_suspended_snapshot(vm_dir: &Path) -> Result<bool, String> {
    let snaps_root = snapshots::snapshots_root(vm_dir);
    snapshots::has_suspended_snapshot(&snaps_root)
}

pub(crate) fn get_upgrade_disc_status_for_impl(
    id: &str,
    bundle_dir: Option<&Path>,
    guest_tools_available: bool,
    runtime_busy_reason: Option<&str>,
    has_suspended: bool,
) -> Result<upgrade_disc::UpgradeDiscStatus, String> {
    vm::require_plain_vm_id(id)?;
    let profile = vm::get_profile(id)?;
    let vm_dir = vm::vm_dir_for(id);
    let bundle_res = match bundle_dir {
        Some(dir) => upgrade_disc::load_pinned_upgrade_disc_bundle(dir),
        None => Err("No bundled SheepStation OS Upgrade Disc was found in this build.".into()),
    };
    Ok(upgrade_disc::evaluate_upgrade_disc_status(
        &profile,
        &vm_dir,
        bundle_res.as_ref().map_err(Clone::clone),
        guest_tools_available,
        runtime_busy_reason,
        has_suspended,
    ))
}

/// The bundled disc, verified for one Mac, whose storage it holds.
struct ReadyUpgrade {
    profile: vm::VmProfile,
    vm_dir: PathBuf,
    storage_lock: vm::StorageLock,
    verified: sheeppkg_v2::VerifiedUpgradeDisc,
    package_ids: Vec<String>,
    catalog_sha256: String,
}

fn ready_bundled_upgrade(
    id: &str,
    selected_package_ids: &[String],
    bundle_dir: Option<&Path>,
    has_suspended: bool,
    sealed_dir: &Path,
) -> Result<ReadyUpgrade, String> {
    vm::require_plain_vm_id(id)?;
    let vm_dir = vm::vm_dir_for(id);
    let storage_lock = vm::lock_storage(id)?;
    storage_lock
        .owns_bundle(&vm_dir)
        .map_err(|e| format!("Storage reservation cannot be reused: {e}"))?;
    let profile = vm::get_profile(id)?;
    package_install::recover_in_bundle(&profile, &vm_dir, &storage_lock)?;
    let dir = bundle_dir
        .ok_or_else(|| "No bundled SheepStation OS Upgrade Disc was found in this build.".to_string())?;
    let loaded = upgrade_disc::load_pinned_upgrade_disc_bundle(dir)?;
    upgrade_disc::require_upgrade_install_eligible(
        &profile,
        &vm_dir,
        &loaded.catalog,
        has_suspended,
    )?;
    let package_ids =
        upgrade_disc::validate_selected_packages(&loaded.catalog, selected_package_ids)?;

    let mut ctx = sheeppkg_v2::PackageAdmissionContext::default();
    ctx.installed_versions =
        installed_state::versions_of(&installed_state::installed_on_disk(&profile, &vm_dir)?)?;
    let verified = sheeppkg_v2::verify_and_pin_pinned_upgrade_disc(
        &profile,
        &vm_dir,
        &loaded.media_path,
        &loaded.catalog_bytes,
        &loaded.pin.catalog_sha256,
        &ctx,
        sealed_dir,
    )?;
    let catalog_sha256 = loaded.pin.catalog_sha256;
    Ok(ReadyUpgrade { profile, vm_dir, storage_lock, verified, package_ids, catalog_sha256 })
}

/// What the install would leave as it is, or why it would refuse, before the user commits to it.
/// It settles an earlier interrupted install, and otherwise leaves the disk alone.
pub(crate) fn preview_bundled_os93_upgrade_impl(
    id: &str,
    selected_package_ids: &[String],
    bundle_dir: Option<&Path>,
    has_suspended: bool,
    sealed_dir: &Path,
) -> Result<Vec<String>, String> {
    let ready =
        ready_bundled_upgrade(id, selected_package_ids, bundle_dir, has_suspended, sealed_dir)?;
    let selected: Vec<&str> = ready.package_ids.iter().map(String::as_str).collect();
    package_install::preview_verified_upgrade_disc(
        &ready.profile,
        &ready.vm_dir,
        &ready.storage_lock,
        &ready.verified,
        Some(&selected),
    )
}

#[allow(clippy::too_many_arguments)]
pub(crate) fn install_bundled_os93_upgrade_impl(
    id: &str,
    selected_package_ids: Vec<String>,
    stage_guest_tools: bool,
    bundle_dir: Option<&Path>,
    guest_tools_available: bool,
    has_suspended: bool,
    sealed_dir: &Path,
) -> Result<upgrade_disc::UpgradeInstallResult, String> {
    if stage_guest_tools && !guest_tools_available {
        return Err("This SheepStation build does not include the Guest Tools disc.".into());
    }
    let ready =
        ready_bundled_upgrade(id, &selected_package_ids, bundle_dir, has_suspended, sealed_dir)?;
    let selected: Vec<&str> = ready.package_ids.iter().map(String::as_str).collect();
    let outcome = package_install::install_verified_upgrade_disc(
        &ready.profile,
        &ready.vm_dir,
        &ready.storage_lock,
        &ready.verified,
        Some(&selected),
        None,
    )?;
    if stage_guest_tools {
        vm::set_stage_guest_tools_on_next_boot_with_lock(id, true, &ready.storage_lock)?;
    }

    Ok(upgrade_disc::UpgradeInstallResult {
        vm_id: id.to_string(),
        new_os_version: ready.verified.target_os_version.to_string(),
        startup_picture_installed: outcome.has_startup_picture(),
        installed_packages: outcome.receipts.into_iter().map(|r| r.package_id).collect(),
        notes: outcome.notes,
        catalog_sha256: ready.catalog_sha256,
        guest_tools_staged: stage_guest_tools,
    })
}

pub(crate) fn remove_upgrade_package_impl(
    id: &str,
    package_id: &str,
    bundle_dir: Option<&Path>,
    guest_tools_available: bool,
    has_suspended: bool,
) -> Result<upgrade_disc::UpgradeDiscStatus, String> {
    vm::require_plain_vm_id(id)?;
    let vm_dir = vm::vm_dir_for(id);
    let storage_lock = vm::lock_storage(id)?;
    storage_lock
        .owns_bundle(&vm_dir)
        .map_err(|e| format!("Storage reservation cannot be reused: {e}"))?;
    let profile = vm::get_profile(id)?;
    package_install::recover_in_bundle(&profile, &vm_dir, &storage_lock)?;
    upgrade_disc::require_package_removal_eligible(&profile, &vm_dir, has_suspended)?;

    let catalog = bundle_dir
        .and_then(|dir| upgrade_disc::load_pinned_upgrade_disc_bundle(dir).ok())
        .map(|loaded| loaded.catalog);
    upgrade_disc::validate_package_removal(package_id, catalog.as_ref())?;
    package_install::remove_installed_package(&profile, &vm_dir, &storage_lock, package_id, None)?;

    get_upgrade_disc_status_for_impl(id, bundle_dir, guest_tools_available, None, has_suspended)
}

fn resolve_bundle_dir_from_resource(resource_dir: Option<&Path>) -> Option<PathBuf> {
    upgrade_disc::locate_bundle_dir_with_resource_dir(resource_dir)
}

#[tauri::command]
pub async fn get_upgrade_disc_status(
    id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<upgrade_disc::UpgradeDiscStatus, crate::error::CommandError> {
    let _ = &state;
    let resource_dir = app.path().resource_dir().ok();
    let result = run_blocking_state(app, "Check Upgrade Disc status", move |s| {
        vm::require_plain_vm_id(&id)?;
        let vm_dir = vm::vm_dir_for(&id);
        let has_suspended = has_suspended_snapshot(&vm_dir)?;
        let busy = runtime_busy_reason(s, &id);
        let bundle_dir = resolve_bundle_dir_from_resource(resource_dir.as_deref());
        let guest_tools_available = crate::commands::optical::load_guest_tools_bundle().is_ok();
        get_upgrade_disc_status_for_impl(
            &id,
            bundle_dir.as_deref(),
            guest_tools_available,
            busy.as_deref(),
            has_suspended,
        )
    })
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn preview_bundled_os93_upgrade(
    id: String,
    selected_package_ids: Vec<String>,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<Vec<String>, crate::error::CommandError> {
    let _ = &state;
    let resource_dir = app.path().resource_dir().ok();
    let result = run_blocking_state(app, "Check OS Upgrade", move |s| {
        vm::require_plain_vm_id(&id)?;
        let _snapshot_guard = SnapshotOpGuard::acquire(s, &id)?;
        let _stopped_guard = acquire_for_upgrade(s, &id)?;
        let has_suspended = has_suspended_snapshot(&vm::vm_dir_for(&id))?;
        preview_bundled_os93_upgrade_impl(
            &id,
            &selected_package_ids,
            resolve_bundle_dir_from_resource(resource_dir.as_deref()).as_deref(),
            has_suspended,
            &staged_cache_dir().join("sheepstation-disc-sealed"),
        )
    })
    .await;
    result.map_err(crate::error::CommandError::from)
}

fn acquire_for_upgrade<'a>(state: &'a AppState, id: &str) -> Result<StoppedVmOpGuard<'a>, String> {
    StoppedVmOpGuard::acquire(
        state,
        id,
        "Shut down this Mac before installing the OS upgrade.",
        "Wait for startup to finish before installing the OS upgrade.",
        "Wait for the current disk operation on this Mac to finish before installing the OS upgrade.",
    )
}

#[tauri::command]
pub async fn install_bundled_os93_upgrade(
    id: String,
    selected_package_ids: Vec<String>,
    stage_guest_tools: bool,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<upgrade_disc::UpgradeInstallResult, crate::error::CommandError> {
    let _ = &state;
    let resource_dir = app.path().resource_dir().ok();
    let app_emit = app.clone();
    let result = run_blocking_state(app, "Install OS 9.3 Upgrade", move |s| {
        vm::require_plain_vm_id(&id)?;
        let _snapshot_guard = SnapshotOpGuard::acquire(s, &id)?;
        let _stopped_guard = acquire_for_upgrade(s, &id)?;
        let has_suspended = has_suspended_snapshot(&vm::vm_dir_for(&id))?;
        let bundle_dir = resolve_bundle_dir_from_resource(resource_dir.as_deref());
        let guest_tools_available = crate::commands::optical::load_guest_tools_bundle().is_ok();
        let sealed_dir = staged_cache_dir().join("sheepstation-disc-sealed");
        let installed = install_bundled_os93_upgrade_impl(
            &id,
            selected_package_ids,
            stage_guest_tools,
            bundle_dir.as_deref(),
            guest_tools_available,
            has_suspended,
            &sealed_dir,
        )?;
        let _ = app_emit.emit("vm-updated", serde_json::json!({ "id": id }));
        Ok(installed)
    })
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[tauri::command]
pub async fn remove_upgrade_package(
    id: String,
    package_id: String,
    state: State<'_, AppState>,
    app: tauri::AppHandle,
) -> Result<upgrade_disc::UpgradeDiscStatus, crate::error::CommandError> {
    let _ = &state;
    let resource_dir = app.path().resource_dir().ok();
    let app_emit = app.clone();
    let result = run_blocking_state(app, "Remove upgrade package", move |s| {
        vm::require_plain_vm_id(&id)?;
        let _snapshot_guard = SnapshotOpGuard::acquire(s, &id)?;
        let _stopped_guard = StoppedVmOpGuard::acquire(
            s,
            &id,
            "Shut down this Mac before removing an upgrade package.",
            "Wait for startup to finish before removing an upgrade package.",
            "Wait for the current disk operation on this Mac to finish before removing an upgrade package.",
        )?;
        let has_suspended = has_suspended_snapshot(&vm::vm_dir_for(&id))?;
        let bundle_dir = resolve_bundle_dir_from_resource(resource_dir.as_deref());
        let guest_tools_available = crate::commands::optical::load_guest_tools_bundle().is_ok();
        let status = remove_upgrade_package_impl(
            &id,
            &package_id,
            bundle_dir.as_deref(),
            guest_tools_available,
            has_suspended,
        )?;
        let _ = app_emit.emit("vm-updated", serde_json::json!({ "id": id }));
        Ok(status)
    })
    .await;
    result.map_err(crate::error::CommandError::from)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::hfsplus_pkg_fs::{self, test_support as hfs_test, HfsPlusFileSpec};
    use crate::sheeppkg_v2::{
        self, FinderMetadata, PackageMediaDescriptor, PackagePayloadDescriptor, UpgradeDiscCatalog,
        UpgradeDiscEntry, UpgradeDiscGuestToolsHook, GUEST_TOOLS_V14_LOCK_COMMIT,
        SHEEPBATCHIMAGE_CREATOR, SHEEPBATCHIMAGE_FILE_TYPE, SHEEPBATCHIMAGE_PACKAGE_ID,
        SHEEPBATCHIMAGE_PEF_SHA256, SHEEPBATCHIMAGE_RESOURCE_SHA256, SHEEPSTATION_OS_PACKAGE_ID,
        UPGRADE_DISC_PINNED_SHA256_KEY_ID, UPGRADE_DISC_SCHEMA, UPGRADE_KIND_APP, UPGRADE_KIND_OS,
    };
    use crate::upgrade_disc::{
        UpgradeDiscPin, UPGRADE_DISC_CATALOG_FILENAME, UPGRADE_DISC_PIN_FILENAME,
        UPGRADE_DISC_PIN_SCHEMA,
    };
    use crate::vm::VmProfile;

    fn make_profile(id: &str, disk: &Path, cap: Option<&str>, disposable: bool) -> VmProfile {
        let mut v = serde_json::json!({
            "id": id,
            "name": "Upgrade Cmd Mac",
            "rom_path": "",
            "ram_mb": 256,
            "disk_paths": [disk.to_string_lossy()],
            "cd_path": "",
            "screen": "win/1024/768",
            "machine_target": "newworld",
            "storage_topology": "native-separate-v1",
            "system_disk": disk.to_string_lossy(),
            "newworld_boot_role": "installed",
            "os_target": "macos922",
            "os_version": "Mac OS 9.2.2",
            "disposable": disposable,
        });
        if let Some(c) = cap {
            v["machine_capability"] = serde_json::json!(c);
        }
        serde_json::from_value(v).unwrap()
    }

    fn build_pinned_test_bundle(dir: &Path) -> PathBuf {
        std::fs::create_dir_all(dir).unwrap();
        let img_path = dir.join("SheepStation-OS-9.3-Beta-1-Upgrade-Disc.dsk");
        hfs_test::write_synthetic_hfsplus_system_image_sized(&img_path, 1024);

        let startup_rsrc = b"PICT-beta1-splash".to_vec();
        let readme_data = b"SheepStation OS 9.3 Beta 1\rClean-room upgrade disc.".to_vec();
        let app_data = b"SampleTool-PEF".to_vec();
        let app_rsrc = b"SampleTool-RSRC".to_vec();

        crate::hfsplus_pkg_fs::install_file(
            &img_path,
            &HfsPlusFileSpec {
                install_path: "/StartupScreen",
                data_fork: &[],
                resource_fork: &startup_rsrc,
                file_type: *b"PICT",
                file_creator: *b"ttxt",
                fd_flags: 0x0100,
            },
        )
        .unwrap();
        crate::hfsplus_pkg_fs::install_file(
            &img_path,
            &HfsPlusFileSpec {
                install_path: "/Read Me (OS 9.3 Beta 1)",
                data_fork: &readme_data,
                resource_fork: &[],
                file_type: *b"TEXT",
                file_creator: *b"ttxt",
                fd_flags: 0x0100,
            },
        )
        .unwrap();
        crate::hfsplus_pkg_fs::install_file(
            &img_path,
            &HfsPlusFileSpec {
                install_path: "/SampleTool",
                data_fork: &app_data,
                resource_fork: &app_rsrc,
                file_type: *b"APPL",
                file_creator: *b"Smp1",
                fd_flags: 0x0100,
            },
        )
        .unwrap();

        let img_bytes = std::fs::read(&img_path).unwrap();
        let img_sha = sheeppkg_v2::sha256_hex(&img_bytes);
        let catalog = UpgradeDiscCatalog {
            schema: UPGRADE_DISC_SCHEMA.into(),
            disc_id: "org.sheepstation.upgrade-disc".into(),
            disc_version: "9.3.0-beta.1".into(),
            target_os_version: "9.3".into(),
            min_os_version: "9.2.2".into(),
            requires_profile: "enhanced".into(),
            requires_host_caps: vec![],
            media: PackageMediaDescriptor {
                image_sha256: img_sha.clone(),
                image_size_bytes: img_bytes.len() as u64,
                volume_name: "SheepStation Upgrade Disc".into(),
            },
            guest_tools: Some(UpgradeDiscGuestToolsHook {
                disc_version: 15,
                disc_path: None,
                guest_apps_lock_commit: GUEST_TOOLS_V14_LOCK_COMMIT.into(),
                optional: true,
            }),
            packages: vec![
                UpgradeDiscEntry {
                    package_id: SHEEPSTATION_OS_PACKAGE_ID.into(),
                    version: "9.3.0-beta.1".into(),
                    kind: UPGRADE_KIND_OS.into(),
                    requires_profile: "enhanced".into(),
                    requires_host_caps: vec![],
                    restart_mode: "none".into(),
                    dependencies: vec![],
                    payloads: vec![
                        PackagePayloadDescriptor {
                            source_path: "/StartupScreen".into(),
                            install_path: "/System Folder/StartupScreen".into(),
                            data_fork_sha256: sheeppkg_v2::sha256_hex(b""),
                            data_fork_bytes: 0,
                            resource_fork_sha256: sheeppkg_v2::sha256_hex(&startup_rsrc),
                            resource_fork_bytes: startup_rsrc.len() as u64,
                            finder_metadata: FinderMetadata {
                                file_type: "PICT".into(),
                                creator: "ttxt".into(),
                                fd_flags: 0x0100,
                            },
                        },
                        PackagePayloadDescriptor {
                            source_path: "/Read Me (OS 9.3 Beta 1)".into(),
                            install_path: "/Applications (Mac OS 9)/Read Me (OS 9.3 Beta 1)".into(),
                            data_fork_sha256: sheeppkg_v2::sha256_hex(&readme_data),
                            data_fork_bytes: readme_data.len() as u64,
                            resource_fork_sha256: sheeppkg_v2::sha256_hex(b""),
                            resource_fork_bytes: 0,
                            finder_metadata: FinderMetadata {
                                file_type: "TEXT".into(),
                                creator: "ttxt".into(),
                                fd_flags: 0x0100,
                            },
                        },
                    ],
                },
                UpgradeDiscEntry {
                    package_id: "org.sheepstation.sample-tool".into(),
                    version: "1.0.0".into(),
                    kind: UPGRADE_KIND_APP.into(),
                    requires_profile: "enhanced".into(),
                    requires_host_caps: vec![],
                    restart_mode: "none".into(),
                    dependencies: vec![],
                    payloads: vec![PackagePayloadDescriptor {
                        source_path: "/SampleTool".into(),
                        install_path: "/Applications (Mac OS 9)/SampleTool".into(),
                        data_fork_sha256: sheeppkg_v2::sha256_hex(&app_data),
                        data_fork_bytes: app_data.len() as u64,
                        resource_fork_sha256: sheeppkg_v2::sha256_hex(&app_rsrc),
                        resource_fork_bytes: app_rsrc.len() as u64,
                        finder_metadata: FinderMetadata {
                            file_type: "APPL".into(),
                            creator: "Smp1".into(),
                            fd_flags: 0x0100,
                        },
                    }],
                },
            ],
        };
        let cat_bytes = serde_json::to_vec_pretty(&catalog).unwrap();
        let cat_sha = sheeppkg_v2::sha256_hex(&cat_bytes);
        let pin = UpgradeDiscPin {
            schema: UPGRADE_DISC_PIN_SCHEMA.into(),
            disc_id: catalog.disc_id.clone(),
            target_os_version: catalog.target_os_version.clone(),
            verification: UPGRADE_DISC_PINNED_SHA256_KEY_ID.into(),
            catalog_sha256: cat_sha,
            image_sha256: img_sha,
            image_filename: "SheepStation-OS-9.3-Beta-1-Upgrade-Disc.dsk".into(),
        };
        std::fs::write(dir.join(UPGRADE_DISC_CATALOG_FILENAME), &cat_bytes).unwrap();
        std::fs::write(
            dir.join(UPGRADE_DISC_PIN_FILENAME),
            serde_json::to_vec_pretty(&pin).unwrap(),
        )
        .unwrap();
        let _ = (
            SHEEPBATCHIMAGE_PACKAGE_ID,
            SHEEPBATCHIMAGE_FILE_TYPE,
            SHEEPBATCHIMAGE_CREATOR,
            SHEEPBATCHIMAGE_PEF_SHA256,
            SHEEPBATCHIMAGE_RESOURCE_SHA256,
        );
        dir.to_path_buf()
    }

    /// The same test bundle, republished as another OS release.
    fn republish(bundle: &Path, dir: &Path, target: &str, version: &str) -> PathBuf {
        std::fs::create_dir_all(dir).unwrap();
        let read = |name: &str| -> serde_json::Value {
            serde_json::from_slice(&std::fs::read(bundle.join(name)).unwrap()).unwrap()
        };
        let mut catalog = read(UPGRADE_DISC_CATALOG_FILENAME);
        catalog["disc_version"] = version.into();
        catalog["target_os_version"] = target.into();
        catalog["packages"][0]["version"] = version.into();
        let catalog = serde_json::to_vec_pretty(&catalog).unwrap();
        let mut pin = read(UPGRADE_DISC_PIN_FILENAME);
        pin["target_os_version"] = target.into();
        pin["catalog_sha256"] = sheeppkg_v2::sha256_hex(&catalog).into();
        let image = pin["image_filename"].as_str().unwrap().to_string();
        std::fs::copy(bundle.join(&image), dir.join(&image)).unwrap();
        std::fs::write(dir.join(UPGRADE_DISC_CATALOG_FILENAME), catalog).unwrap();
        std::fs::write(dir.join(UPGRADE_DISC_PIN_FILENAME), serde_json::to_vec(&pin).unwrap())
            .unwrap();
        dir.to_path_buf()
    }

    #[test]
    fn guards_selective_install_badge_preservation_and_removal_work_cross_platform() {
        let root = sheepstation_core::test_support::TempDir::new("ss-cmd-upgrade-disc");
        vm::test_with_library_root(root.path(), || {
            let bundle_dir = build_pinned_test_bundle(&root.path().join("bundle"));
            let sealed_dir = root.path().join("sealed");
            let id = "cmd-upgrade-mac";
            let vm_dir = vm::vm_dir_for(id);
            std::fs::create_dir_all(&vm_dir).unwrap();
            let sys_disk = vm_dir.join("system.dsk");
            hfs_test::write_synthetic_hfsplus_system_image_sized(&sys_disk, 1024);

            // 1. Ineligible guards: disposable, faithful, suspended, unsettled native NVRAM, policy marker.
            vm::save_test_manifest(&[make_profile(id, &sys_disk, Some("enhanced"), true)]).unwrap();
            assert!(install_bundled_os93_upgrade_impl(
                id,
                vec![SHEEPSTATION_OS_PACKAGE_ID.into()],
                false,
                Some(&bundle_dir),
                true,
                false,
                &sealed_dir,
            )
            .unwrap_err()
            .contains("Spare Mac"));

            vm::save_test_manifest(&[make_profile(id, &sys_disk, None, false)]).unwrap();
            assert!(install_bundled_os93_upgrade_impl(
                id,
                vec![SHEEPSTATION_OS_PACKAGE_ID.into()],
                false,
                Some(&bundle_dir),
                true,
                false,
                &sealed_dir,
            )
            .unwrap_err()
            .contains("Enhanced"));

            vm::save_test_manifest(&[make_profile(id, &sys_disk, Some("enhanced"), false)])
                .unwrap();
            assert!(install_bundled_os93_upgrade_impl(
                id,
                vec![SHEEPSTATION_OS_PACKAGE_ID.into()],
                false,
                Some(&bundle_dir),
                true,
                true,
                &sealed_dir,
            )
            .unwrap_err()
            .contains("Suspended"));

            // Missing Guest Tools bundle when stage_guest_tools == true fails closed before install.
            assert!(install_bundled_os93_upgrade_impl(
                id,
                vec![SHEEPSTATION_OS_PACKAGE_ID.into()],
                true,
                Some(&bundle_dir),
                false,
                false,
                &sealed_dir,
            )
            .unwrap_err()
            .contains("Guest Tools"));
            assert!(package_install::list_installed_versions(&vm_dir)
                .unwrap()
                .is_empty());

            // Unsettled native NVRAM refuses install.
            let mut unsettled = make_profile(id, &sys_disk, Some("enhanced"), false);
            unsettled.native_nvram_device = Some("nvram.bin".into());
            vm::save_test_manifest(&[unsettled]).unwrap();
            let nvram_pending = vm_dir.join(".nvram-recovery.pending");
            std::fs::write(&nvram_pending, b"pending").unwrap();
            assert!(install_bundled_os93_upgrade_impl(
                id,
                vec![SHEEPSTATION_OS_PACKAGE_ID.into()],
                false,
                Some(&bundle_dir),
                true,
                false,
                &sealed_dir,
            )
            .is_err());
            std::fs::remove_file(&nvram_pending).unwrap();

            // Policy marker refuses install.
            vm::save_test_manifest(&[make_profile(id, &sys_disk, Some("enhanced"), false)])
                .unwrap();
            let marker_path = vm_dir.join(".profile-migration.pending");
            std::fs::write(&marker_path, b"marker").unwrap();
            assert!(install_bundled_os93_upgrade_impl(
                id,
                vec![SHEEPSTATION_OS_PACKAGE_ID.into()],
                false,
                Some(&bundle_dir),
                true,
                false,
                &sealed_dir,
            )
            .is_err());
            std::fs::remove_file(&marker_path).unwrap();

            // Unknown or missing-OS package selections fail closed.
            assert!(install_bundled_os93_upgrade_impl(
                id,
                vec!["org.sheepstation.sample-tool".into()],
                false,
                Some(&bundle_dir),
                true,
                false,
                &sealed_dir,
            )
            .is_err());
            assert!(install_bundled_os93_upgrade_impl(
                id,
                vec![
                    SHEEPSTATION_OS_PACKAGE_ID.into(),
                    "org.sheepstation.nonexistent".into(),
                ],
                false,
                Some(&bundle_dir),
                true,
                false,
                &sealed_dir,
            )
            .is_err());

            // The preview says what the install will leave out, and changes nothing.
            let preview = |ids: &[&str], disc: &Path, suspended: bool| {
                let ids: Vec<String> = ids.iter().map(|id| id.to_string()).collect();
                preview_bundled_os93_upgrade_impl(id, &ids, Some(disc), suspended, &sealed_dir)
            };
            let both = [SHEEPSTATION_OS_PACKAGE_ID, "org.sheepstation.sample-tool"];
            let disk_before = std::fs::read(&sys_disk).unwrap();
            assert_eq!(preview(&both, &bundle_dir, false), Ok(vec![]));
            assert!(preview(&both, &bundle_dir, true).unwrap_err().contains("Resume"));
            assert!(preview(&both[1..], &bundle_dir, false).is_err(), "the OS is not selected");
            assert!(std::fs::read(&sys_disk).unwrap() == disk_before);
            assert!(package_install::load_journal(&vm_dir).unwrap().is_none());
            assert!(package_install::list_installed_versions(&vm_dir).unwrap().is_empty());

            // 2. Selective install: OS 9.3 + SampleTool + stage_guest_tools=true.
            let res = install_bundled_os93_upgrade_impl(
                id,
                vec![
                    SHEEPSTATION_OS_PACKAGE_ID.into(),
                    "org.sheepstation.sample-tool".into(),
                ],
                true,
                Some(&bundle_dir),
                true,
                false,
                &sealed_dir,
            )
            .unwrap();
            assert_eq!(res.new_os_version, "9.3 Beta 1");
            assert!(res.guest_tools_staged);
            assert!(res.startup_picture_installed);
            assert_eq!(res.installed_packages.len(), 2);
            assert!(preview(&both, &bundle_dir, false).unwrap_err().contains("already has"));

            let after_profile = vm::get_profile(id).unwrap();
            assert_eq!(after_profile.os_version.as_deref(), Some("Mac OS 9.2.2"));
            assert!(after_profile.stage_guest_tools_on_next_boot);

            // Second install on same Mac is refused (already 9.3).
            assert!(install_bundled_os93_upgrade_impl(
                id,
                vec![SHEEPSTATION_OS_PACKAGE_ID.into()],
                false,
                Some(&bundle_dir),
                true,
                false,
                &sealed_dir,
            )
            .is_err());

            // The next release is offered, although this Mac is already upgraded.
            let disc_94 = republish(&bundle_dir, &root.path().join("bundle-9.4"), "9.4", "9.4.0");
            let offer =
                get_upgrade_disc_status_for_impl(id, Some(&disc_94), true, None, false).unwrap();
            assert!(offer.already_upgraded && offer.eligible, "{:?}", offer.ineligible_reason);
            assert_eq!(offer.target_os_version.as_deref(), Some("9.4"));

            // 3. Status preserves OS 9.3 badge + receipts across running, suspended, Faithful, and missing bundle.
            for (busy, susp, bundle_opt) in [
                (Some("running"), false, Some(bundle_dir.as_path())),
                (None, true, Some(bundle_dir.as_path())),
                (None, false, None),
            ] {
                let st =
                    get_upgrade_disc_status_for_impl(id, bundle_opt, true, busy, susp).unwrap();
                assert_eq!(st.current_os_version, "9.3 Beta 1");
                assert!(st.already_upgraded);
                assert!(st.guest_tools_staged_on_next_boot);
                assert!(!st.eligible);
                assert!(st
                    .packages
                    .iter()
                    .any(|p| p.package_id == SHEEPSTATION_OS_PACKAGE_ID && p.installed));
                assert!(st
                    .packages
                    .iter()
                    .any(|p| p.package_id == "org.sheepstation.sample-tool" && p.installed));
            }

            // Faithful switch still preserves OS 9.3 badge!
            vm::save_test_manifest(&[make_profile(id, &sys_disk, None, false)]).unwrap();
            let st_faithful =
                get_upgrade_disc_status_for_impl(id, Some(&bundle_dir), true, None, false).unwrap();
            assert_eq!(st_faithful.current_os_version, "9.3 Beta 1");
            assert!(st_faithful.already_upgraded);
            assert!(!st_faithful.eligible);

            // 4. Removal refuses OS package, succeeds for SampleTool even without bundle.
            vm::save_test_manifest(&[make_profile(id, &sys_disk, Some("enhanced"), false)])
                .unwrap();
            assert!(remove_upgrade_package_impl(
                id,
                SHEEPSTATION_OS_PACKAGE_ID,
                None,
                true,
                false,
            )
            .unwrap_err()
            .contains("restore a disk backup made before the upgrade"));
            let after_remove = remove_upgrade_package_impl(
                id,
                "org.sheepstation.sample-tool",
                None,
                true,
                false,
            )
            .unwrap();
            assert_eq!(after_remove.current_os_version, "9.3 Beta 1");
            assert!(after_remove.already_upgraded);
            assert!(after_remove
                .packages
                .iter()
                .any(|p| p.package_id == SHEEPSTATION_OS_PACKAGE_ID && p.installed));
            assert!(!after_remove
                .packages
                .iter()
                .any(|p| p.package_id == "org.sheepstation.sample-tool" && p.installed));

            // 5. Beta 1 -> 9.4, past 9.3. After that the Beta 1 disc is refused.
            let install = |disc: &Path| {
                install_bundled_os93_upgrade_impl(
                    id,
                    vec![SHEEPSTATION_OS_PACKAGE_ID.into(), "org.sheepstation.sample-tool".into()],
                    false,
                    Some(disc),
                    true,
                    false,
                    &sealed_dir,
                )
            };
            // The user's own startup picture stays, and both the preview and the result say so.
            let splash = "/System Folder/StartupScreen";
            let now = sheeppkg_v2::inspect_offline_payload_file(&sys_disk, splash).unwrap();
            hfsplus_pkg_fs::remove_file(
                &sys_disk,
                &hfsplus_pkg_fs::HfsPlusExpectedRemoval {
                    install_path: splash.into(),
                    expected_data_sha256: sheeppkg_v2::sha256_hex(&now.data_fork),
                    expected_resource_sha256: sheeppkg_v2::sha256_hex(&now.resource_fork),
                    expected_file_type: now.file_type,
                    expected_file_creator: now.creator,
                    expected_fd_flags: now.fd_flags,
                },
            )
            .unwrap();
            hfsplus_pkg_fs::install_file(
                &sys_disk,
                &HfsPlusFileSpec {
                    install_path: splash,
                    data_fork: b"",
                    resource_fork: b"my own picture",
                    file_type: *b"PICT",
                    file_creator: *b"ttxt",
                    fd_flags: 0,
                },
            )
            .unwrap();
            let expected = preview(&both, &disc_94, false).unwrap();
            assert_eq!(expected.len(), 1, "{expected:?}");
            assert!(expected[0].contains("StartupScreen"), "{expected:?}");
            let upgraded = install(&disc_94).unwrap();
            assert_eq!(upgraded.new_os_version, "9.4");
            assert_eq!(upgraded.notes, expected);
            assert!(!upgraded.startup_picture_installed);
            assert!(install(&bundle_dir).unwrap_err().contains("has the older 9.3 Beta 1"));
        });
    }

    /// The upgrade was interrupted, and the user then restores a snapshot from before it. The
    /// snapshot's disk replaces the one the install journal describes, under the same name.
    #[test]
    fn snapshot_restore_settles_an_interrupted_upgrade_before_it_swaps_the_disk() {
        let root = sheepstation_core::test_support::TempDir::new("ss-cmd-upgrade-snapshot");
        vm::test_with_library_root(root.path(), || {
            let bundle_dir = build_pinned_test_bundle(&root.path().join("bundle"));
            let id = "snapshot-upgrade-mac";
            let vm_dir = vm::vm_dir_for(id);
            std::fs::create_dir_all(&vm_dir).unwrap();
            let disk = vm_dir.join("system.dsk");
            hfs_test::write_synthetic_hfsplus_system_image_sized(&disk, 1024);
            let profile = make_profile(id, &disk, Some("enhanced"), false);
            vm::save_test_manifest(&[profile.clone()]).unwrap();

            let snapshot = snapshots::snapshots_root(&vm_dir).join("snap-1-before-upgrade");
            std::fs::create_dir_all(snapshot.join("disks")).unwrap();
            std::fs::copy(&disk, snapshot.join("disks/ata0.img")).unwrap();
            let fixture = sheepstation_core::test_support::repo_root()
                .join("SheepShaver/tools/fixtures/formats/snapshot-manifest-v1.json");
            let mut manifest =
                snapshots::parse_manifest_json(&std::fs::read_to_string(fixture).unwrap()).unwrap();
            manifest.disks = vec![snapshots::SnapshotDisk {
                role: "ata0".into(),
                path: "disks/ata0.img".into(),
                size_bytes: std::fs::metadata(&disk).unwrap().len(),
                sha256: String::new(),
                read_only: false,
                mounted: true,
            }];
            std::fs::write(
                snapshot.join(snapshots::MANIFEST_FILENAME),
                serde_json::to_vec(&manifest).unwrap(),
            )
            .unwrap();

            let status = || {
                let st =
                    get_upgrade_disc_status_for_impl(id, Some(&bundle_dir), true, None, false)
                        .unwrap();
                (st.current_os_version, st.eligible)
            };
            let start_check = || {
                let lease = vm::lock_storage(id).unwrap();
                package_install::recover_before_start(id, &lease)
            };

            package_install::set_install_fault(Some("commit-rename"));
            let interrupted = install_bundled_os93_upgrade_impl(
                id,
                vec![SHEEPSTATION_OS_PACKAGE_ID.into()],
                false,
                Some(&bundle_dir),
                true,
                false,
                &root.path().join("sealed"),
            );
            package_install::set_install_fault(None);
            assert!(interrupted.unwrap_err().contains("commit-rename"));

            let swapped = crate::commands::snapshots::swap_in_snapshot_disks(
                id, &profile, &vm_dir, &snapshot, true,
            )
            .unwrap();
            assert!(swapped.is_some());
            start_check().unwrap();
            assert_eq!(status(), ("9.2.2".to_string(), true));

            // The Mac did not confirm the restore, so its own disk comes back, upgrade finished.
            drop(swapped);
            start_check().unwrap();
            assert_eq!(status(), ("9.3 Beta 1".to_string(), false));
        });
    }
}
