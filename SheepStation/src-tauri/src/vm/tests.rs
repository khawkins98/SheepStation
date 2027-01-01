use super::*;
use super::test_fixtures::*;
use std::collections::HashMap;
use std::fs;
use std::sync::Mutex;
use std::path::Path;

#[test]
fn whole_vm_delete_cannot_cross_a_paused_refusal_recovery() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::whole_vm_delete_cannot_cross_a_paused_refusal_recovery_isolated_worker",
    );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn whole_vm_delete_cannot_cross_a_paused_refusal_recovery_isolated_worker() {
    (|| {
        with_temp_dir(|dir| {
            let profile = installed_native_profile();
            let source = dir.join("paused-recovery-source.img");
            native_hfsplus_fixture(&source, 10);
            let (_, mut record) = materialize_library_volume(
                &profile.id,
                source.to_str().unwrap(),
                "Paused Recovery",
                false,
            )
            .unwrap();
            let folder = vm_dir_for(&profile.id).join("handover").join("paused");
            fs::create_dir_all(&folder).unwrap();
            let artifact = folder.join("change.txt");
            fs::write(&artifact, b"saved host change").unwrap();
            record.attach_at_start = false;
            record.handover_dir = Some(folder.to_string_lossy().into_owned());
            replace_writable_volume(&profile.id, &record).unwrap();

            let storage_lock = lock_storage(&profile.id).unwrap();
            let volume_path = record.path.clone();
            let mut direct_error = None;
            let mut command_error = None;
            let running = Mutex::<std::collections::HashMap<String, crate::RunningVm>>::new(
                std::collections::HashMap::new(),
            );
            let result = crate::recover_refused_put_back(
                &mut record,
                &volume_path,
                &folder,
                "unsupported filename",
                &disk_sha256(Path::new(&volume_path)).unwrap(),
                || Ok(None),
                |updated| {
                    replace_writable_volume(&profile.id, updated)?;
                    // This is the exact paused boundary: recovery has durably published retained
                    // ownership but still holds the storage lock before re-presentation. Both
                    // deletion entry points must stop before touching the manifest or bundle.
                    let manifest_before = fs::read(manifest_path()).unwrap();
                    let artifact_before = fs::read(&artifact).unwrap();
                    direct_error = Some(delete_profile(&profile.id).unwrap_err());
                    command_error =
                        Some(crate::delete_vm_when_stopped(&profile.id, &running).unwrap_err());
                    assert_eq!(fs::read(manifest_path()).unwrap(), manifest_before);
                    assert_eq!(fs::read(&artifact).unwrap(), artifact_before);
                    assert!(vm_dir_for(&profile.id).is_dir());
                    Ok(())
                },
            )
            .unwrap();
            assert_eq!(result.outcome, crate::volumes::OUTCOME_NAME_REFUSED);
            assert!(direct_error.unwrap().contains("storage transition"));
            assert!(command_error.unwrap().contains("storage transition"));
            drop(storage_lock);

            let post_recovery_delete_error = delete_profile(&profile.id).unwrap_err();
            println!("RECOVERY-DELETE-DIAGNOSTIC: returned_error={post_recovery_delete_error:?}");
            assert!(
                post_recovery_delete_error.contains("saved host changes"),
                "{post_recovery_delete_error}"
            );
            discard_retained_handover(&profile.id, &volume_path).unwrap();
            delete_profile(&profile.id).unwrap();
            assert!(!vm_dir_for(&profile.id).exists());
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[cfg(target_os = "macos")]
#[test]
fn exchange_detach_failure_retains_recovery_blocks_launch_and_reconciles() {
    crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::exchange_detach_failure_retains_recovery_blocks_launch_and_reconciles_isolated_worker",
        );
}
#[cfg(target_os = "macos")]
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn exchange_detach_failure_retains_recovery_blocks_launch_and_reconciles_isolated_worker() {
    (|| {
        with_temp_dir(|dir| {
            if crate::volumes::require_host_hfs_tools().is_err()
                || !Path::new("/usr/bin/ditto").is_file()
            {
                eprintln!("skipping: native macOS HFS+ tools (hdiutil/ditto) are unavailable");
                return;
            }
            std::env::set_var("PATH", path_without_hfsutils(dir));
            let source_disk = formatted_exchange_fixture(dir)
                .expect("formatted HFS+ exchange fixture must succeed without hfsutils");
            let sheep_cli = sheepstation_core::test_support::repo_root()
                .join("SheepShaver/tools/sheep");
            std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
            let profile = small_native_profile();
            update_metadata(&profile.id, |vm| {
                vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
            })
            .unwrap();
            let vm_dir = vm_dir_for(&profile.id);
            let managed = vm_dir.join("exchange.dsk");
            fs::copy(source_disk, &managed).unwrap();
            set_managed_exchange_disk(&profile.id, Some(managed.clone())).unwrap();

            let host_source = dir.join("host-seed.txt");
            fs::write(&host_source, b"exchange recovery roundtrip\n").unwrap();
            import_exchange_file(&profile.id, &host_source).unwrap();

            // Simulate a macOS detach failure during Exchange export: recovery state must remain
            // intact in `.exchange-hfs-home-*` and launch must fail closed until reconciled.
            let export_dir = dir.join("exports");
            fs::create_dir(&export_dir).unwrap();
            std::env::set_var("NS_NATIVE_HFSPLUS_FAULT", "detach");
            let export_err =
                export_exchange_file(&profile.id, "host-seed.txt", &export_dir).unwrap_err();
            std::env::remove_var("NS_NATIVE_HFSPLUS_FAULT");
            assert!(
                export_err.contains("could not detach") || export_err.contains("detach failure"),
                "unexpected export detach error: {export_err}"
            );
            assert!(!export_dir.join(".host-seed.txt.exporting").exists());
            assert!(crate::volumes::has_native_recovery_state(&vm_dir, &managed));

            let launch_err =
                crate::require_exchange_disk_attachable_at_launch(&vm_dir, &managed).unwrap_err();
            assert!(
                launch_err.contains("Exchange Disk") && launch_err.contains("quarantined"),
                "unexpected launch refusal: {launch_err}"
            );

            // Re-running an Exchange operation while stopped reconciles the exact device and clears
            // `.exchange-hfs-home-*`.
            let exported = export_exchange_file(&profile.id, "host-seed.txt", &export_dir).unwrap();
            assert_eq!(exported.bytes, fs::metadata(&host_source).unwrap().len());
            assert!(!crate::volumes::has_native_recovery_state(
                &vm_dir, &managed
            ));
            crate::require_exchange_disk_attachable_at_launch(&vm_dir, &managed).unwrap();

            // Unresolvable retained `.exchange.dsk.importing` recovery state must prevent
            // `import_exchange_file` from unlinking the staged backing file.
            let staged = vm_dir.join(".exchange.dsk.importing");
            fs::write(&staged, b"live-staged-backing").unwrap();
            let stale_home = vm_dir.join(".exchange-hfs-home-stale-import");
            fs::create_dir_all(&stale_home).unwrap();
            fs::write(
                stale_home.join("mount.json"),
                serde_json::to_vec(&serde_json::json!({
                    "version": 1,
                    "image": staged.canonicalize().unwrap(),
                    // Without its mountpoint the record cannot prove that nothing is attached.
                    "mountpoint": "",
                    "device": "",
                    "phase": "attaching"
                }))
                .unwrap(),
            )
            .unwrap();
            let import_err = import_exchange_file(&profile.id, &host_source).unwrap_err();
            assert!(
                import_err.contains("ownership is uncertain"),
                "{import_err}"
            );
            assert_eq!(fs::read(&staged).unwrap(), b"live-staged-backing");
            fs::remove_dir_all(&stale_home).unwrap();
            fs::remove_file(&staged).unwrap();
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

fn fake_running_vm(child: std::process::Child, lease: StorageLock) -> crate::RunningVm {
    crate::RunningVm {
        child,
        _companion: None,
        os93_companion: None,
        unclassic_disk_attached: false,
        guest_services: None,
        startup_sound: None,
        console_transport: ConsoleTransport::Sdl3,
        launched_at_ms: 0,
        run_id: std::sync::Arc::new(std::sync::atomic::AtomicU64::new(1)),
        rpc: None,
        rpc_borrowed: false,
        managed_by_sheep: false,
        rom_selection: None,
        _storage_lock: lease,
        env_vars: None,
        resolved_machine_type: None,
        resolved_machine_capability: None,
        guest_vm_runtime_status: std::sync::Arc::new(Mutex::new(
            crate::GuestVmRuntimeStatus::default(),
        )),
        launch_queue: std::sync::Arc::new(Mutex::new(crate::LaunchQueueState::default())),
        shutdown_watch: std::sync::Arc::new(Mutex::new(
            crate::shutdown_watch::ShutdownWatch::default(),
        )),
        thumbnail_stop: crate::ThumbnailStopSignal::new(),
        reader_thread: None,
        event_thread: None,
        thumbnail_thread: None,
        printer_watcher: None,
        pending_restore_swap_guard: None,
        log_path: None,
    }
}
#[test]
fn failed_child_inspection_retains_running_entry_and_exclusive_lease() {
    crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::failed_child_inspection_retains_running_entry_and_exclusive_lease_isolated_worker",
        );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn failed_child_inspection_retains_running_entry_and_exclusive_lease_isolated_worker() {
    (|| {
        with_temp_dir(|_| {
            let profile = create_profile(&sample_request()).unwrap();
            let child = std::process::Command::new("/bin/sh")
                .args(["-c", "exit 0"])
                .spawn()
                .unwrap();
            let pid = child.id();
            let mut status = 0;
            // Simulate an external reaper: Rust Child cannot authenticate exit
            // through its own wait anymore, so try_wait reports ECHILD.
            assert_eq!(
                unsafe { libc::waitpid(pid as i32, &mut status, 0) },
                pid as i32
            );
            let mut running = std::collections::HashMap::new();
            running.insert(
                profile.id.clone(),
                fake_running_vm(child, lock_storage(&profile.id).unwrap()),
            );
            let inspector = std::sync::Arc::new(Mutex::new(std::collections::HashMap::new()));
            let events = crate::refresh_running_vms(&mut running, &inspector);
            assert!(events.is_empty());
            assert!(running.contains_key(&profile.id));
            assert!(lock_storage(&profile.id).is_err());
            drop(running); // Test has its independent exact waitpid proof above.
            assert!(lock_storage(&profile.id).is_ok());
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

const DISK_REFUSAL: &str = "[ATA] IN-USE: holder=macos cannot open disk image '/x.dsk'";

/// A run whose engine ended with `code`, and whose log reader had got as far as `line`.
fn ended_run(profile: &VmProfile, code: i32, line: &str) -> crate::RunningVm {
    let mut child =
        std::process::Command::new("/bin/sh").args(["-c", &format!("exit {code}")]).spawn().unwrap();
    child.wait().unwrap();
    let mut vm = fake_running_vm(child, lock_storage(&profile.id).unwrap());
    vm.managed_by_sheep = true;
    read_line(&vm.launch_queue, line);
    vm
}
fn read_line(queue: &Mutex<crate::LaunchQueueState>, line: &str) {
    let mut queue = queue.lock().unwrap();
    if let Some(next) = crate::boot_admission::next_launch_queue(&queue, line, 0) {
        *queue = next;
    }
}
fn set_boot_role(role: &str) {
    let mut manifest = load_manifest();
    manifest[0].newworld_boot_role = Some(role.to_string());
    save_manifest_checked(&manifest).unwrap();
}
type Inspector = std::sync::Arc<Mutex<HashMap<String, crate::VmInspectorState>>>;

#[test]
fn a_busy_disk_does_not_mark_a_new_macs_first_start_as_failed() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::a_busy_disk_does_not_mark_a_new_macs_first_start_as_failed_isolated_worker",
    );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn a_busy_disk_does_not_mark_a_new_macs_first_start_as_failed_isolated_worker() {
    (|| {
        with_temp_dir(|_| {
            let profile = installed_native_profile();
            // The same exit code either way. Only the engine's refusal line makes the difference,
            // so the second case shows that a real early failure is still recorded.
            for (line, role) in [
                (DISK_REFUSAL, NEWWORLD_BOOT_TARGET_PENDING),
                ("fatal host remap failure", NEWWORLD_BOOT_TARGET_FAILED),
            ] {
                set_boot_role(NEWWORLD_BOOT_TARGET_PENDING);
                let vm = ended_run(&profile, 70, line);
                let mut running = HashMap::from([(profile.id.clone(), vm)]);
                assert_eq!(crate::refresh_running_vms(&mut running, &Inspector::default()).len(), 1);
                let after = get_profile(&profile.id).unwrap();
                assert_eq!(after.newworld_boot_role.as_deref(), Some(role), "{line}");
            }
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn a_stop_waits_a_moment_for_the_log_to_be_read() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::a_stop_waits_a_moment_for_the_log_to_be_read_isolated_worker",
    );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn a_stop_waits_a_moment_for_the_log_to_be_read_isolated_worker() {
    (|| {
        with_temp_dir(|_| {
            let profile = installed_native_profile();
            set_boot_role(NEWWORLD_BOOT_TARGET_PENDING);
            // The engine has ended, but its last lines are still on their way through the reader.
            let mut vm = ended_run(&profile, 70, "");
            let queue = std::sync::Arc::clone(&vm.launch_queue);
            vm.reader_thread = Some(std::thread::spawn(move || {
                std::thread::sleep(std::time::Duration::from_millis(100));
                read_line(&queue, DISK_REFUSAL);
            }));
            let mut running = HashMap::from([(profile.id.clone(), vm)]);
            let inspector = Inspector::default();
            crate::refresh_running_vms(&mut running, &inspector);
            let shown = inspector.lock().unwrap()[&profile.id].admission_timeout.clone().unwrap();
            assert_eq!(shown.disk_in_use.as_deref(), Some("macos"));
            let role = get_profile(&profile.id).unwrap().newworld_boot_role;
            assert_eq!(role.as_deref(), Some(NEWWORLD_BOOT_TARGET_PENDING));

            // A helper program can keep the log open after the engine is gone. The app must not
            // wait for that: every window asks for the running Macs through this function.
            let (release, held) = std::sync::mpsc::channel::<()>();
            let mut vm = ended_run(&profile, 70, "");
            vm.reader_thread = Some(std::thread::spawn(move || {
                let _ = held.recv_timeout(std::time::Duration::from_secs(60));
            }));
            let mut running = HashMap::from([(profile.id.clone(), vm)]);
            let began = std::time::Instant::now();
            let (events, threads) = crate::refresh_running_vms_collecting(&mut running, &inspector);
            assert!(began.elapsed() < std::time::Duration::from_secs(20), "{:?}", began.elapsed());
            assert_eq!((events.len(), threads.len(), running.len()), (1, 1, 0));
            drop(release);
            crate::join_reaped_threads(threads);
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn a_refused_start_never_writes_to_the_disk() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::a_refused_start_never_writes_to_the_disk_isolated_worker",
    );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn a_refused_start_never_writes_to_the_disk_isolated_worker() {
    use crate::software_update::{load_receipt, pending_journey_receipt, save_receipt};
    use std::os::fd::AsRawFd;
    (|| {
        with_temp_dir(|_| {
            // An installed Mac whose Software Update edit is due at its next stop.
            let profile = installed_native_profile();
            let mut manifest = load_manifest();
            manifest[0].os_target = Some("macos922".into());
            manifest[0].installer_media = Some("/media/922.iso".into());
            manifest[0].system_disk_import = None;
            save_manifest_checked(&manifest).unwrap();
            let dir = vm_dir_for(&profile.id);
            let disk = std::path::PathBuf::from(get_profile(&profile.id).unwrap().system_disk.unwrap());
            let schedule = [0, 0, 0xc0, 0, 0, 0x40, 7, 0xea, 0, 0x0b, 0, 6, 0, 0x12, 0, 7, 0, 0, 0, 6];
            // Each of the two guards alone must be enough: the refusal is known but the disk is
            // free again, and the disk is still held but the refusal line was never read.
            for (name, code, line, held, edited) in [
                ("refused, still held", 70, DISK_REFUSAL, true, false),
                ("refused, free again", 70, DISK_REFUSAL, false, false),
                ("held, refusal not seen", 70, "", true, false),
                ("an ordinary stop", 0, "", false, true),
            ] {
                sheepstation_core::guest_su_editor::test_support::write_synthetic_su_image(&disk, &schedule);
                save_receipt(&dir, &pending_journey_receipt("t0")).unwrap();
                let holder = fs::File::open(&disk).unwrap();
                if held {
                    assert_eq!(unsafe { libc::flock(holder.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) }, 0);
                }
                let before = fs::read(&disk).unwrap();
                let vm = ended_run(&profile, code, line);
                let mut running = HashMap::from([(profile.id.clone(), vm)]);
                crate::refresh_running_vms(&mut running, &Inspector::default());
                assert_eq!(fs::read(&disk).unwrap() != before, edited, "{name}");
                // Not done yet is not the same as refused: a later stop must still do it.
                let state = load_receipt(&dir).unwrap().unwrap().state;
                assert_eq!(state, if edited { "disabled" } else { "pending" }, "{name}");
                drop(holder);
            }
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn a_mac_whose_storage_is_still_held_keeps_its_first_start_pending() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::a_mac_whose_storage_is_still_held_keeps_its_first_start_pending_isolated_worker",
    );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn a_mac_whose_storage_is_still_held_keeps_its_first_start_pending_isolated_worker() {
    (|| {
        with_temp_dir(|_| {
            let profile = installed_native_profile();
            // The app ended without its engine, which inherited the lease and still has it.
            let lease = lock_storage(&profile.id).unwrap();
            let mut engine = std::process::Command::new("/bin/sleep");
            engine.arg("60");
            lease.inherit_for_command(&mut engine).unwrap();
            let mut child = engine.spawn().unwrap();
            drop((engine, lease));
            let start = |vars: Option<HashMap<String, String>>| {
                crate::commands::lifecycle::spawn_and_record_refusal(
                    &profile.id, vars, &Inspector::default(), &[], None,
                    &std::sync::Arc::new(std::sync::atomic::AtomicU64::new(1)), None, false,
                ).err().unwrap()
            };
            // Also after an earlier real failure: Start clears that before it tries again.
            for role in [NEWWORLD_BOOT_TARGET_PENDING, NEWWORLD_BOOT_TARGET_FAILED] {
                set_boot_role(role);
                let detail = start(None);
                let after = get_profile(&profile.id).unwrap();
                assert_eq!(after.newworld_boot_role.as_deref(), Some(NEWWORLD_BOOT_TARGET_PENDING), "{detail}");
                assert_eq!(after.newworld_boot_detail, None);
            }
            // Any other reason not to start is still recorded.
            start(Some(HashMap::from([("NS_RESTORE_SNAPSHOT".into(), "/x".into())])));
            let after = get_profile(&profile.id).unwrap();
            assert_eq!(after.newworld_boot_role.as_deref(), Some(NEWWORLD_BOOT_TARGET_FAILED));
            child.kill().unwrap();
            child.wait().unwrap();
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn nvram_owned_bundle_refuses_copy_and_disk_only_restore_before_mutation() {
    crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::nvram_owned_bundle_refuses_copy_and_disk_only_restore_before_mutation_isolated_worker",
        );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn nvram_owned_bundle_refuses_copy_and_disk_only_restore_before_mutation_isolated_worker() {
    (|| {
        with_temp_dir(|_| {
            let profile = create_profile(&sample_request()).unwrap();
            let bundle = vm_dir_for(&profile.id);
            let state = bundle.join(crate::nvram_ownership::STATE_DIR);
            fs::create_dir(&state).unwrap();
            fs::write(state.join("state.v1"), b"existing Store bytes").unwrap();
            assert!(duplicate_profile(&profile.id, "Forbidden Copy")
                .unwrap_err()
                .contains("NVRAM-owned"));
            assert!(restore_disk_backup(&profile.id, "missing-backup")
                .unwrap_err()
                .contains("NVRAM-owned"));
            let inspector = std::sync::Arc::new(Mutex::new(std::collections::HashMap::new()));
            let next_run_id = std::sync::Arc::new(std::sync::atomic::AtomicU64::new(1));
            let launch_error = crate::spawn_vm(
                &profile.id,
                None,
                &inspector,
                &std::collections::HashMap::new(),
                None,
                &next_run_id,
            )
            .err()
            .unwrap();
            assert!(launch_error.contains("NVRAM-owned"));
            assert_eq!(list_profiles().len(), 1);
            assert_eq!(
                fs::read(state.join("state.v1")).unwrap(),
                b"existing Store bytes"
            );
            rename_profile(&profile.id, "Renamed").unwrap();
            assert_eq!(
                fs::read(state.join("state.v1")).unwrap(),
                b"existing Store bytes"
            );
            assert!(
                !state.join("identity.json").exists(),
                "rename must not infer new-device authority"
            );
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}
