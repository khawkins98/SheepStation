pub(super) use super::test_fixtures::*;
use super::*;
use std::io::{Seek, SeekFrom};
use std::path::Path;

fn minimal_wav() -> Vec<u8> {
    let mut bytes = Vec::new();
    bytes.extend_from_slice(b"RIFF");
    bytes.extend_from_slice(&38u32.to_le_bytes());
    bytes.extend_from_slice(b"WAVEfmt ");
    bytes.extend_from_slice(&16u32.to_le_bytes());
    bytes.extend_from_slice(&1u16.to_le_bytes()); // PCM
    bytes.extend_from_slice(&1u16.to_le_bytes()); // mono
    bytes.extend_from_slice(&44_100u32.to_le_bytes());
    bytes.extend_from_slice(&88_200u32.to_le_bytes());
    bytes.extend_from_slice(&2u16.to_le_bytes());
    bytes.extend_from_slice(&16u16.to_le_bytes());
    bytes.extend_from_slice(b"data");
    bytes.extend_from_slice(&2u32.to_le_bytes());
    bytes.extend_from_slice(&0i16.to_le_bytes());
    bytes
}

fn minimal_aiff() -> Vec<u8> {
    let mut bytes = Vec::new();
    bytes.extend_from_slice(b"FORM");
    bytes.extend_from_slice(&48u32.to_be_bytes());
    bytes.extend_from_slice(b"AIFFCOMM");
    bytes.extend_from_slice(&18u32.to_be_bytes());
    bytes.extend_from_slice(&1u16.to_be_bytes()); // mono
    bytes.extend_from_slice(&1u32.to_be_bytes()); // one sample frame
    bytes.extend_from_slice(&16u16.to_be_bytes());
    // 44,100 as an IEEE 754 80-bit extended value, the rate encoding AIFF requires.
    bytes.extend_from_slice(&[0x40, 0x0e, 0xac, 0x44, 0, 0, 0, 0, 0, 0]);
    bytes.extend_from_slice(b"SSND");
    bytes.extend_from_slice(&10u32.to_be_bytes());
    bytes.extend_from_slice(&0u32.to_be_bytes()); // offset
    bytes.extend_from_slice(&0u32.to_be_bytes()); // block size
    bytes.extend_from_slice(&0i16.to_be_bytes());
    bytes
}

#[test]
fn library_fixtures_fake_free_space_and_restore_the_real_reading() {
    // A test inside either library fixture must not depend on the runner's free disk.
    with_temp_dir(|root| {
        assert_eq!(
            available_space(root).unwrap(),
            TEST_FIXTURE_FREE_SPACE_BYTES
        );
        // A capacity test can still choose its own value inside the fixture.
        *TEST_AVAILABLE_SPACE.lock().unwrap() = Some(GIB);
        assert_eq!(available_space(root).unwrap(), GIB);
    });
    let root = std::env::temp_dir().join(format!("ns-free-space-{}", std::process::id()));
    fs::create_dir_all(&root).unwrap();
    test_with_library_root(&root, || {
        assert_eq!(
            available_space(&root).unwrap(),
            TEST_FIXTURE_FREE_SPACE_BYTES
        );
    });
    // Outside a fixture the override is gone (the next fixture cannot inherit a stale value).
    let _serial = TEST_VM_LIBRARY_SERIAL
        .lock()
        .unwrap_or_else(|e| e.into_inner());
    assert!(TEST_AVAILABLE_SPACE.lock().unwrap().is_none());
    drop(_serial);
    fs::remove_dir_all(&root).ok();
}

#[cfg(test)]
#[test]
fn available_space_probes_existing_ancestor_when_library_dir_not_created_yet() {
    let base = std::env::temp_dir().join(format!("ns-missing-vms-ancestor-{}", std::process::id()));
    let _ = fs::remove_dir_all(&base);
    fs::create_dir_all(&base).unwrap();
    let nonexistent = base.join("SheepStation").join("VMs");
    assert!(!nonexistent.exists());

    test_without_library_override(|| {
        let bytes = available_space(&nonexistent).expect(
            "available_space must walk to an existing ancestor when VMs does not exist yet",
        );
        assert!(bytes > 0);
        assert!(
            !nonexistent.exists(),
            "read-only space check must not create the VMs directory"
        );
    });
    fs::remove_dir_all(&base).ok();
}

#[test]
fn available_space_does_not_skip_non_directory_ancestors() {
    let base = std::env::temp_dir().join(format!("ns-invalid-vms-ancestor-{}", std::process::id()));
    fs::create_dir_all(&base).unwrap();
    let file = base.join("SheepStation");
    fs::write(&file, b"not a directory").unwrap();
    test_without_library_override(|| {
        let error = available_space(&file.join("VMs")).unwrap_err();
        assert!(
            error.starts_with("Could not measure available storage"),
            "{error}"
        );
    });
    fs::remove_dir_all(&base).unwrap();
}

#[test]
fn a_panicked_vm_fixture_clears_its_process_global_override() {
    let result =
        std::panic::catch_unwind(|| with_temp_dir(|_| panic!("intentional fixture failure")));
    assert!(result.is_err());
    // This used to panic with "nested VM library test override", hiding the first failure
    // behind every later VM test worker.
    with_temp_dir(|_| assert!(TEST_DIR_OVERRIDE.lock().unwrap().is_some()));
}

#[test]
fn newworld_persistent_target_defaults_to_native_separate_storage() {
    let mut req = sample_request();
    req.machine_target = "newworld".to_string();
    req.target_disk_mode = "create".to_string();
    assert_eq!(
        resolved_newworld_storage_topology(&req).unwrap(),
        Some(NEWWORLD_STORAGE_NATIVE_SEPARATE_V1)
    );

    req.storage_topology = NEWWORLD_STORAGE_LEGACY_COMBINED_V1.to_string();
    assert_eq!(
        resolved_newworld_storage_topology(&req).unwrap(),
        Some(NEWWORLD_STORAGE_LEGACY_COMBINED_V1)
    );
}

#[test]
fn newworld_storage_topology_rejects_unknown_or_targetless_values() {
    let mut req = sample_request();
    req.machine_target = "newworld".to_string();
    req.storage_topology = "future-layout".to_string();
    assert!(resolved_newworld_storage_topology(&req)
        .unwrap_err()
        .contains("Unsupported NewWorld storage topology"));

    req.storage_topology = NEWWORLD_STORAGE_LEGACY_COMBINED_V1.to_string();
    assert!(resolved_newworld_storage_topology(&req)
        .unwrap_err()
        .contains("requires targetDiskMode"));
}

fn writable_ata_fixture(dir: &Path, name: &str) -> PathBuf {
    let bare = dir.join(format!("{}.hfs", name));
    let mut bytes = vec![0u8; 24 * 512];
    bytes[0..2].copy_from_slice(&0x4c4bu16.to_be_bytes());
    let mdb = 2 * 512;
    bytes[mdb..mdb + 2].copy_from_slice(&0x4244u16.to_be_bytes());
    bytes[mdb + 0x24] = name.len() as u8;
    bytes[mdb + 0x25..mdb + 0x25 + name.len()].copy_from_slice(name.as_bytes());
    bytes[mdb + 0x5c..mdb + 0x60].copy_from_slice(&2u32.to_be_bytes());
    fs::write(&bare, bytes).unwrap();
    let output = dir.join(format!("{}.dsk", name));
    let sheep = crate::test_support::repo_root().join("SheepShaver/tools/sheep");
    let wrapped = std::process::Command::new(sheep)
        .args(["media", "wrap"])
        .arg(&bare)
        .args(["--output"])
        .arg(&output)
        .arg("--writable")
        .output()
        .unwrap();
    assert!(
        wrapped.status.success(),
        "{}",
        String::from_utf8_lossy(&wrapped.stderr)
    );
    output
}

/// Cross-platform synthetic `apm-hfsplus-ata` fixture built without `hdiutil`, so
/// Linux CI and macOS tests can both exercise Exchange Disk inspection/platform guards.
fn hfsplus_ata_fixture(dir: &Path, name: &str) -> PathBuf {
    let hfs_blocks = 16u32;
    let total_blocks = 64 + hfs_blocks;
    let mut spud = vec![0u8; total_blocks as usize * 512];
    // Block 0: DDM ('ER', block_size=512, block_count=total_blocks)
    spud[0..2].copy_from_slice(b"ER");
    spud[2..4].copy_from_slice(&512u16.to_be_bytes());
    spud[4..8].copy_from_slice(&total_blocks.to_be_bytes());
    // Partition 1: Apple_partition_map
    let p1 = 512;
    spud[p1..p1 + 2].copy_from_slice(b"PM");
    spud[p1 + 4..p1 + 8].copy_from_slice(&2u32.to_be_bytes());
    spud[p1 + 8..p1 + 12].copy_from_slice(&1u32.to_be_bytes());
    spud[p1 + 12..p1 + 16].copy_from_slice(&2u32.to_be_bytes());
    spud[p1 + 16..p1 + 21].copy_from_slice(b"Apple");
    spud[p1 + 48..p1 + 67].copy_from_slice(b"Apple_partition_map");
    spud[p1 + 88..p1 + 92].copy_from_slice(&0x3fu32.to_be_bytes());
    // Partition 2: Apple_HFS with non-journaled HFS+ ('H+') volume header
    let p2 = 2 * 512;
    spud[p2..p2 + 2].copy_from_slice(b"PM");
    spud[p2 + 4..p2 + 8].copy_from_slice(&2u32.to_be_bytes());
    spud[p2 + 8..p2 + 12].copy_from_slice(&64u32.to_be_bytes());
    spud[p2 + 12..p2 + 16].copy_from_slice(&hfs_blocks.to_be_bytes());
    let name_bytes = &name.as_bytes()[..name.len().min(31)];
    spud[p2 + 16..p2 + 16 + name_bytes.len()].copy_from_slice(name_bytes);
    spud[p2 + 48..p2 + 57].copy_from_slice(b"Apple_HFS");
    spud[p2 + 88..p2 + 92].copy_from_slice(&0x4000_037fu32.to_be_bytes());
    spud[(64 + 2) * 512..(64 + 2) * 512 + 2].copy_from_slice(b"H+");

    let spud_path = dir.join(format!("{}.spud.dsk", name));
    fs::write(&spud_path, spud).unwrap();
    let output = dir.join(format!("{}.hfsplus-ata.dsk", name));
    crate::media_ops::wrap_media(&spud_path, &output, true, true).unwrap();
    output
}


// ------------------------------------------------------- system disk file name (#2653)

// ------------------------------------------------ Remember PRAM settings (#2681)

fn native_nvram_request() -> CreateVmRequest {
    let mut req = sample_request();
    req.name = "NVRAM Mac".to_string();
    req.machine_target = "newworld".to_string();
    req.os_target = "macos922".to_string();
    req.disk_mode = "existing".to_string();
    req.disk_path = "/nonexistent/Mac OS 9.2.2.iso".to_string();
    req.target_disk_mode = "create".to_string();
    req.storage_topology.clear();
    req.system_disk_gib = Some(2);
    req.media_rom = Some(MediaRom {
        path: "/nonexistent/Mac OS ROM".to_string(),
        family: "v02.28".to_string(),
        asset: "rom-newworld-922".to_string(),
        sha256: "0".repeat(64),
        md5: "0".repeat(32),
        source_path: "/nonexistent/Mac OS 9.2.2.iso".to_string(),
        source_size: 0,
        source_mtime_ns: 0,
        filesystem: "hfs".to_string(),
        catalog_path: "System Folder:Mac OS ROM".to_string(),
        partition_index: None,
        partition_offset_bytes: None,
        partition_size_bytes: None,
    });
    // Absent: the product default decides.
    req.native_nvram = None;
    req
}

#[test]
fn unclassic_installation_is_staged_before_publication() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::unclassic_installation_is_staged_before_publication_isolated_worker",
    );
}

#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn unclassic_installation_is_staged_before_publication_isolated_worker() {
    with_temp_dir(|root| {
        with_sheep_cli(|| {
            let mut request = native_nvram_request();
            request.install_unclassic = true;
            let bundle_count = || {
                fs::read_dir(root)
                    .unwrap()
                    .map(|entry| entry.unwrap().path())
                    .filter(|path| path.extension() == Some("sheepvm".as_ref()))
                    .count()
            };
            let err = create_profile_with_installer(&request, || {
                assert_eq!(bundle_count(), 1);
                Err("runtime unavailable".into())
            })
            .unwrap_err();
            assert_eq!(err, "runtime unavailable");
            assert_eq!(bundle_count(), 0);
            assert!(load_manifest().is_empty());

            let profile = create_profile_with_installer(&request, || {
                Ok(crate::unclassic_model::Installation {
                    enabled: true,
                    token: "b".repeat(32),
                })
            })
            .unwrap();
            let saved = get_profile(&profile.id).unwrap().unclassic.unwrap();
            assert!(saved.enabled);
            assert_eq!(saved.token, "b".repeat(32));
        });
    });
    crate::manifest_store::test_fork_control_complete();
}

fn with_sheep_cli<F: FnOnce()>(f: F) {
    let prev = std::env::var_os("NS_SHEEP_CLI");
    struct Restore(Option<std::ffi::OsString>);
    impl Drop for Restore {
        fn drop(&mut self) {
            match self.0.take() {
                Some(v) => std::env::set_var("NS_SHEEP_CLI", v),
                None => std::env::remove_var("NS_SHEEP_CLI"),
            }
        }
    }
    let _restore = Restore(prev);
    let sheep_cli = crate::test_support::repo_root().join("SheepShaver/tools/sheep");
    std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
    f();
}

fn state_names(id: &str) -> Vec<String> {
    let mut names: Vec<_> = fs::read_dir(vm_dir_for(id).join(crate::nvram_ownership::STATE_DIR))
        .unwrap()
        .map(|e| e.unwrap().file_name().into_string().unwrap())
        .collect();
    names.sort();
    names
}

fn admit(profile: &VmProfile) -> Result<Option<crate::nvram_ownership::NativeLaunch>, String> {
    crate::nvram_ownership::admit_profile_launch(
        &vm_dir_for(&profile.id),
        profile.native_nvram_device.as_deref(),
        profile.native_nvram_disabled,
    )
}

#[test]
// #2681: this scenario acquires a close-only TransitionLease (or storage lock) and
// may reacquire it; an unrelated parallel test's fork can retain the OFD before exec
// (#2735/#2739). Run its unchanged body in a fresh process, as the audited scenarios do.
fn eligible_new_mac_is_on_by_default_with_one_pending_device_and_no_store_bytes() {
    crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::eligible_new_mac_is_on_by_default_with_one_pending_device_and_no_store_bytes_isolated_worker",
        );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn eligible_new_mac_is_on_by_default_with_one_pending_device_and_no_store_bytes_isolated_worker() {
    with_temp_dir(|_| {
        with_sheep_cli(|| {
            let profile = create_profile(&native_nvram_request()).unwrap();
            let id = profile
                .native_nvram_device
                .clone()
                .expect("default-on binds a device");
            assert!(!profile.native_nvram_disabled);
            // Only the app's typed intent exists: the engine creates genesis on first launch,
            // so no PRAM/NVRAM byte (and no receipt) is authored by the app.
            assert_eq!(
                state_names(&profile.id),
                ["creation.intent.v1", "creation.json", "identity.json"]
            );
            assert_eq!(
                get_profile(&profile.id)
                    .unwrap()
                    .native_nvram_device
                    .as_deref(),
                Some(id.as_str())
            );
            let launch = admit(&profile)
                .unwrap()
                .expect("bound Mac selects the typed handoff");
            assert_eq!(launch.id.as_str(), id);
            assert!(
                launch.create_transaction.is_some(),
                "first launch is pending genesis"
            );
            assert_eq!(
                native_nvram_status(&profile),
                NativeNvramStatus {
                    on: true,
                    retained: true,
                    unavailable: None
                }
            );
            // The creation lease was closed with create: an ordinary launch can take it.
            drop(lock_storage(&profile.id).expect("creation lease released"));
            // An unbound launch of this bundle still refuses (no handoff, native store).
            assert!(crate::nvram_ownership::admit_launch(&vm_dir_for(&profile.id), None).is_err());
            // Explicit true is the same result.
            let mut req = native_nvram_request();
            req.native_nvram = Some(true);
            assert!(create_profile(&req).unwrap().native_nvram_device.is_some());
        })
    });
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn journey_mac_is_created_with_a_pending_software_update_receipt() {
    // #3013: the receipt that admits the later silent schedule-off step exists from creation.
    with_temp_dir(|_| {
        with_sheep_cli(|| {
            let mut req = native_nvram_request();
            req.native_nvram = Some(false);
            let profile = create_profile(&req).unwrap();
            let receipt = crate::software_update::load_receipt(&vm_dir_for(&profile.id))
                .unwrap()
                .expect("journey Mac has a receipt");
            assert_eq!(receipt.state, crate::software_update::STATE_PENDING);
            assert_eq!(receipt.origin, crate::software_update::ORIGIN_JOURNEY);
            // Not due yet: the installed system has not booted, so the record cannot exist.
            assert!(!crate::software_update::journey_step_due(
                &profile,
                Some(&receipt)
            ));
        })
    });
}

#[test]
fn explicit_off_new_mac_has_no_device_and_its_choice_is_recorded() {
    with_temp_dir(|_| {
        with_sheep_cli(|| {
            let mut req = native_nvram_request();
            req.native_nvram = Some(false);
            let profile = create_profile(&req).unwrap();
            assert_eq!(profile.native_nvram_device, None);
            assert!(!vm_dir_for(&profile.id)
                .join(crate::nvram_ownership::STATE_DIR)
                .exists());
            let json = serde_json::to_value(get_profile(&profile.id).unwrap()).unwrap();
            assert!(
                json.get("native_nvram_device").is_none(),
                "absent field keeps old manifests byte-stable"
            );
            assert_eq!(json["native_nvram_disabled"], true, "the user's no is remembered");
            assert_eq!(admit(&profile).unwrap(), None);
            assert_eq!(
                native_nvram_status(&profile),
                NativeNvramStatus {
                    on: false,
                    retained: false,
                    unavailable: None
                }
            );
        })
    });
}

#[test]
fn ineligible_new_macs_default_off_and_an_explicit_on_refuses_before_any_bundle() {
    with_temp_dir(|_| {
        let cases: Vec<(&str, &str, Box<dyn Fn(&mut CreateVmRequest)>)> = vec![
            (
                "oldworld",
                "only for Mac OS 9.2.2 Macs",
                Box::new(|r| {
                    r.machine_target = "oldworld".into();
                    r.disk_mode = "create".into();
                }),
            ),
            (
                "plain media",
                "its own system disk",
                Box::new(|r| r.target_disk_mode = "none".into()),
            ),
            (
                "legacy combined",
                "its own system disk",
                Box::new(|r| r.storage_topology = NEWWORLD_STORAGE_LEGACY_COMBINED_V1.into()),
            ),
            (
                "9.2.1 target",
                "only for Mac OS 9.2.2",
                Box::new(|r| r.os_target = "macos921".into()),
            ),
            (
                "ROM override",
                "not a custom ROM",
                Box::new(|r| r.rom_override = "/Users/me/custom.rom".into()),
            ),
            (
                "v02.27 ROM",
                "not a custom ROM",
                Box::new(|r| r.media_rom.as_mut().unwrap().family = "v02.27".into()),
            ),
            (
                "no ROM binding",
                "not a custom ROM",
                Box::new(|r| r.media_rom = None),
            ),
        ];
        for (label, reason, mutate) in cases {
            let mut req = native_nvram_request();
            req.native_nvram = Some(true);
            mutate(&mut req);
            let error = create_profile(&req).unwrap_err();
            assert!(
                error.starts_with("Remember PRAM settings is unavailable for this Mac:"),
                "{label}: {error}"
            );
            assert!(error.contains(reason), "{label}: {error}");
            assert!(load_manifest().is_empty(), "{label}");
            let bundles = fs::read_dir(vm_library_dir())
                .map(|d| {
                    d.filter_map(Result::ok)
                        .filter(|e| e.path().is_dir())
                        .count()
                })
                .unwrap_or(0);
            assert_eq!(bundles, 0, "{label}: refused before creating a bundle");
        }
    });
    // With the default (absent) an ineligible Mac is simply created without a device.
    with_temp_dir(|_| {
        let mut req = native_nvram_request();
        req.rom_override = "/Users/me/custom.rom".into();
        req.target_disk_mode = "none".into();
        let profile = create_profile(&req).unwrap();
        assert_eq!(profile.native_nvram_device, None);
        let status = native_nvram_status(&profile);
        assert!(!status.on && !status.retained);
        assert!(status.unavailable.unwrap().contains("own system disk"));
    });
}

#[test]
// #2681: this scenario acquires a close-only TransitionLease (or storage lock) and
// may reacquire it; an unrelated parallel test's fork can retain the OFD before exec
// (#2735/#2739). Run its unchanged body in a fresh process, as the audited scenarios do.
fn settings_switch_on_off_on_retains_and_reuses_the_same_store() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::settings_switch_on_off_on_retains_and_reuses_the_same_store_isolated_worker",
    );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn settings_switch_on_off_on_retains_and_reuses_the_same_store_isolated_worker() {
    with_temp_dir(|_| {
        with_sheep_cli(|| {
            let profile = create_profile(&native_nvram_request()).unwrap();
            let device = profile.native_nvram_device.clone().unwrap();
            // Simulate engine-owned files so retention is byte-checkable.
            let state = vm_dir_for(&profile.id).join(crate::nvram_ownership::STATE_DIR);
            fs::write(state.join("state.v1"), b"engine bytes").unwrap();
            let before = state_names(&profile.id);

            let off = set_native_nvram(&profile.id, false).unwrap();
            assert_eq!(off.native_nvram_device.as_deref(), Some(device.as_str()));
            assert!(off.native_nvram_disabled);
            assert_eq!(
                admit(&off).unwrap(),
                None,
                "Off launches without the handoff"
            );
            assert_eq!(
                state_names(&profile.id),
                before,
                "Off never deletes or moves the store"
            );
            assert_eq!(fs::read(state.join("state.v1")).unwrap(), b"engine bytes");
            assert_eq!(
                native_nvram_status(&off),
                NativeNvramStatus {
                    on: false,
                    retained: true,
                    unavailable: None
                }
            );
            let json = serde_json::to_value(get_profile(&profile.id).unwrap()).unwrap();
            assert_eq!(json["native_nvram_disabled"], true);
            // Idempotent.
            assert!(
                set_native_nvram(&profile.id, false)
                    .unwrap()
                    .native_nvram_disabled
            );

            let on = set_native_nvram(&profile.id, true).unwrap();
            assert_eq!(
                on.native_nvram_device.as_deref(),
                Some(device.as_str()),
                "same device reused"
            );
            assert!(!on.native_nvram_disabled);
            assert_eq!(state_names(&profile.id), before);
            assert!(admit(&on).unwrap().is_some());
            let json = serde_json::to_value(get_profile(&profile.id).unwrap()).unwrap();
            assert!(
                json.get("native_nvram_disabled").is_none(),
                "On is written as absence"
            );
        })
    });
    crate::manifest_store::test_fork_control_complete();
}

#[test]
// #2681: this scenario acquires a close-only TransitionLease (or storage lock) and
// may reacquire it; an unrelated parallel test's fork can retain the OFD before exec
// (#2735/#2739). Run its unchanged body in a fresh process, as the audited scenarios do.
fn settings_switch_turns_a_legacy_mac_on_with_a_new_device_and_no_import() {
    crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::settings_switch_turns_a_legacy_mac_on_with_a_new_device_and_no_import_isolated_worker",
        );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn settings_switch_turns_a_legacy_mac_on_with_a_new_device_and_no_import_isolated_worker() {
    with_temp_dir(|_| {
        with_sheep_cli(|| {
            let mut req = native_nvram_request();
            req.native_nvram = Some(false);
            let profile = create_profile(&req).unwrap();
            // A legacy PRAM file is left alone: nothing is imported from it.
            let legacy = vm_dir_for(&profile.id).join(".sheepshaver_nvram");
            fs::write(&legacy, [0x5au8; 256]).unwrap();
            let on = set_native_nvram(&profile.id, true).unwrap();
            assert!(on.native_nvram_device.is_some());
            assert!(!on.native_nvram_disabled);
            assert_eq!(
                state_names(&profile.id),
                ["creation.intent.v1", "creation.json", "identity.json"]
            );
            assert_eq!(fs::read(&legacy).unwrap(), vec![0x5au8; 256]);
            let launch = admit(&on).unwrap().unwrap();
            assert!(
                launch.create_transaction.is_some(),
                "a new device starts at pending genesis"
            );
            // Off then keeps that device; On again reuses it (no second device).
            let off = set_native_nvram(&profile.id, false).unwrap();
            let again = set_native_nvram(&profile.id, true).unwrap();
            assert_eq!(again.native_nvram_device, on.native_nvram_device);
            assert_eq!(off.native_nvram_device, on.native_nvram_device);
        })
    });
    crate::manifest_store::test_fork_control_complete();
}

#[test]
// #2681: this scenario acquires a close-only TransitionLease (or storage lock) and
// may reacquire it; an unrelated parallel test's fork can retain the OFD before exec
// (#2735/#2739). Run its unchanged body in a fresh process, as the audited scenarios do.
fn settings_switch_refuses_ineligible_stray_namespace_and_a_held_lease() {
    crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::settings_switch_refuses_ineligible_stray_namespace_and_a_held_lease_isolated_worker",
        );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn settings_switch_refuses_ineligible_stray_namespace_and_a_held_lease_isolated_worker() {
    with_temp_dir(|_| {
        with_sheep_cli(|| {
            // Ineligible legacy Mac: On names the reason and changes nothing.
            let mut req = native_nvram_request();
            req.target_disk_mode = "none".into();
            let plain = create_profile(&req).unwrap();
            let error = set_native_nvram(&plain.id, true).unwrap_err();
            assert!(error.contains("own system disk"), "{error}");
            assert!(!vm_dir_for(&plain.id)
                .join(crate::nvram_ownership::STATE_DIR)
                .exists());
            // Turning Off a Mac without a device is a no-op.
            assert_eq!(
                set_native_nvram(&plain.id, false)
                    .unwrap()
                    .native_nvram_device,
                None
            );

            // An unbound namespace that is not just an unused creation is never adopted.
            let mut req = native_nvram_request();
            req.native_nvram = Some(false);
            let legacy = create_profile(&req).unwrap();
            let stray = vm_dir_for(&legacy.id).join(crate::nvram_ownership::STATE_DIR);
            fs::create_dir(&stray).unwrap();
            fs::write(stray.join("owner.lock"), b"").unwrap();
            assert!(set_native_nvram(&legacy.id, true).is_err());
            assert!(stray.join("owner.lock").exists());
            assert_eq!(get_profile(&legacy.id).unwrap().native_nvram_device, None);

            // A running Mac holds the lease: the switch refuses rather than re-bind a live store.
            let on = create_profile(&native_nvram_request()).unwrap();
            let held = lock_storage(&on.id).unwrap();
            assert!(set_native_nvram(&on.id, false).is_err());
            drop(held);
            assert!(
                set_native_nvram(&on.id, false)
                    .unwrap()
                    .native_nvram_disabled
            );
        })
    });
    crate::manifest_store::test_fork_control_complete();
}

#[test]
// #2681: this scenario acquires a close-only TransitionLease (or storage lock) and
// may reacquire it; an unrelated parallel test's fork can retain the OFD before exec
// (#2735/#2739). Run its unchanged body in a fresh process, as the audited scenarios do.
fn off_launches_even_with_a_damaged_or_missing_store_and_on_still_refuses() {
    crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::off_launches_even_with_a_damaged_or_missing_store_and_on_still_refuses_isolated_worker",
        );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn off_launches_even_with_a_damaged_or_missing_store_and_on_still_refuses_isolated_worker() {
    with_temp_dir(|_| {
        with_sheep_cli(|| {
            let profile = create_profile(&native_nvram_request()).unwrap();
            let state = vm_dir_for(&profile.id).join(crate::nvram_ownership::STATE_DIR);
            let mut journal = fs::read(state.join("creation.json")).unwrap();
            journal.push(b' ');
            fs::write(state.join("creation.json"), &journal).unwrap();
            assert!(admit(&profile).is_err(), "On refuses a damaged store");
            let off = set_native_nvram(&profile.id, false).unwrap();
            assert_eq!(
                admit(&off).unwrap(),
                None,
                "Off is the remedy and must launch"
            );
            assert_eq!(
                fs::read(state.join("creation.json")).unwrap(),
                journal,
                "damage retained for inspection"
            );
            // Missing store: On refuses and never recreates; Off still launches.
            fs::rename(&state, vm_dir_for(&profile.id).join("moved-aside")).unwrap();
            let on = set_native_nvram(&profile.id, true).unwrap();
            assert!(admit(&on).unwrap_err().contains("missing"));
            assert!(!state.exists(), "admission never recreates a device");
            let off = set_native_nvram(&profile.id, false).unwrap();
            assert_eq!(admit(&off).unwrap(), None);
            // Recovery markers still stop an Off launch.
            fs::write(
                vm_dir_for(&profile.id).join(".nvram-recovery.pending"),
                b"x",
            )
            .unwrap();
            assert!(admit(&off).is_err());
        })
    });
    crate::manifest_store::test_fork_control_complete();
}

// ------------------------------------- every eligible Mac has NVRAM (native_nvram_start.rs)

/// A Mac as releases before this change left it: eligible, no device, nothing recorded.
fn eligible_mac_without_device() -> VmProfile {
    let mut req = native_nvram_request();
    req.native_nvram = Some(false);
    let profile = create_profile(&req).unwrap();
    update_metadata(&profile.id, |vm| vm.native_nvram_disabled = false).unwrap();
    get_profile(&profile.id).unwrap()
}

fn cold_start_nvram(id: &str) -> NvramAtStart {
    let lease = lock_storage(id).unwrap();
    clear_unfinished_native_nvram(&get_profile(id).unwrap(), &lease);
    turn_on_native_nvram_at_start(id, &lease)
}

fn set_aside_folders(id: &str) -> Vec<PathBuf> {
    fs::read_dir(vm_dir_for(id))
        .unwrap()
        .map(|e| e.unwrap())
        .filter(|e| {
            let name = e.file_name().into_string().unwrap();
            name.starts_with(crate::nvram_ownership::UNUSED_CREATION_PREFIX)
        })
        .map(|e| e.path())
        .collect()
}

fn suspend(id: &str, label: &str) -> PathBuf {
    let root = crate::snapshots::snapshots_root(&vm_dir_for(id));
    fs::create_dir_all(root.join("snap-one")).unwrap();
    crate::snapshots::set_snapshot_label(&root, "snap-one", label).unwrap();
    root
}

// These scenarios take the Mac's storage lease again and again, so each runs in its own
// process (#2735/#2739), as the other lease scenarios in this file do.
macro_rules! isolated_nvram_scenario {
    ($name:ident, $worker:ident, $path:literal, $body:expr) => {
        #[test]
        fn $name() {
            crate::manifest_store::test_run_isolated_fork_control($path);
        }
        #[test]
        #[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
        fn $worker() {
            with_temp_dir(|_| with_sheep_cli($body));
            crate::manifest_store::test_fork_control_complete();
        }
    };
}

isolated_nvram_scenario!(
    cold_start_gives_an_existing_mac_a_device_once_without_touching_its_disk,
    cold_start_gives_an_existing_mac_a_device_once_without_touching_its_disk_isolated_worker,
    "vm::tests::cold_start_gives_an_existing_mac_a_device_once_without_touching_its_disk_isolated_worker",
    || {
        let mac = eligible_mac_without_device();
        record_guest_tools_installed(&mac.id, 7, true, true).unwrap();
        let disk = PathBuf::from(mac.system_disk.clone().unwrap());
        let disk_before = fs::metadata(&disk).unwrap();
        let prefs = vm_dir_for(&mac.id).join("prefs");
        let prefs_before = fs::read(&prefs).unwrap();
        // A named snapshot does not hold it back: restoring one follows the snapshot.
        suspend(&mac.id, "Before the update");

        assert_eq!(cold_start_nvram(&mac.id), NvramAtStart::TurnedOn);

        let on = get_profile(&mac.id).unwrap();
        let launch = admit(&on).unwrap().expect("this start already has the device");
        assert_eq!(Some(launch.id.as_str()), on.native_nvram_device.as_deref());
        assert!(launch.create_transaction.is_some(), "the engine makes the store");
        assert!(!on.native_nvram_disabled);
        let tools = on.guest_tools_installed.as_ref().unwrap();
        assert!(tools.cert_installed && !tools.tz_installed, "the time zone was in the old PRAM");
        let disk_after = fs::metadata(&disk).unwrap();
        use std::os::unix::fs::MetadataExt;
        assert_eq!(
            (disk_before.ino(), disk_before.len(), disk_before.mtime_nsec(), disk_before.ctime_nsec()),
            (disk_after.ino(), disk_after.len(), disk_after.mtime_nsec(), disk_after.ctime_nsec())
        );
        assert_eq!(fs::read(&prefs).unwrap(), prefs_before);
        // Once: the next start changes nothing and has nothing to tell.
        assert_eq!(cold_start_nvram(&mac.id), NvramAtStart::Unchanged);
        assert_eq!(get_profile(&mac.id).unwrap().native_nvram_device, on.native_nvram_device);
        assert!(set_aside_folders(&mac.id).is_empty());
    }
);

isolated_nvram_scenario!(
    an_opt_out_survives_every_start_and_every_copy,
    an_opt_out_survives_every_start_and_every_copy_isolated_worker,
    "vm::tests::an_opt_out_survives_every_start_and_every_copy_isolated_worker",
    || {
        let mut req = native_nvram_request();
        req.native_nvram = Some(false);
        let declined = create_profile(&req).unwrap();
        // Off in Settings on a Mac that never had a device, before its first start.
        let late = eligible_mac_without_device();
        assert!(set_native_nvram(&late.id, false).unwrap().native_nvram_disabled);
        // Off in Settings on a Mac that has one.
        let had = create_profile(&native_nvram_request()).unwrap();
        set_native_nvram(&had.id, false).unwrap();
        for source in [&declined, &late, &had] {
            let copy = duplicate_profile(&source.id, "Copy").unwrap();
            let spare = create_spare_mac_profile(&source.id, None).unwrap();
            assert_eq!((copy.native_nvram_device, spare.native_nvram_device), (None, None));
            for id in [&source.id, &copy.id, &spare.id] {
                let before = get_profile(id).unwrap();
                assert!(before.native_nvram_disabled, "Off is recorded for {id}");
                assert_eq!(cold_start_nvram(id), NvramAtStart::Unchanged);
                let after = get_profile(id).unwrap();
                assert_eq!(after.native_nvram_device, before.native_nvram_device);
                assert!(after.native_nvram_disabled);
                assert_eq!(admit(&after).unwrap(), None, "it still starts without one");
            }
        }
        // Changing one's mind works, and a start then finds it done.
        let on = set_native_nvram(&declined.id, true).unwrap();
        assert!(on.native_nvram_device.is_some() && !on.native_nvram_disabled);
        assert_eq!(cold_start_nvram(&declined.id), NvramAtStart::Unchanged);
        // A copy of a Mac nobody has decided about is not decided either.
        let open = eligible_mac_without_device();
        let copy = duplicate_profile(&open.id, "Open Copy").unwrap();
        assert!(!copy.native_nvram_disabled);
        assert_eq!(cold_start_nvram(&copy.id), NvramAtStart::TurnedOn);
        // A start never changes a Spare Mac, so its spare has the device from the beginning.
        let spare = create_spare_mac_profile(&open.id, None).unwrap();
        assert!(admit(&spare).unwrap().is_some());
        assert_eq!(cold_start_nvram(&spare.id), NvramAtStart::Unchanged);
        // An older Spare Mac without one stays Off until its user turns it on. That one choice is
        // enough, and the checks of a Spare Mac's start accept the result.
        let old_spare = create_spare_mac_profile(&late.id, None).unwrap();
        update_metadata(&old_spare.id, |vm| vm.native_nvram_disabled = false).unwrap();
        assert_eq!(cold_start_nvram(&old_spare.id), NvramAtStart::Unchanged);
        let on = set_native_nvram(&old_spare.id, true).unwrap();
        let bundle = vm_dir_for(&on.id);
        let prefs = crate::prefs::load_prefs(&bundle.join("prefs")).unwrap();
        recheck_spare_mac_at_launch(&on, &bundle, &prefs).unwrap();
        assert!(admit(&on).unwrap().is_some());
    }
);

isolated_nvram_scenario!(
    a_suspended_mac_gets_its_device_only_after_that_session_is_gone,
    a_suspended_mac_gets_its_device_only_after_that_session_is_gone_isolated_worker,
    "vm::tests::a_suspended_mac_gets_its_device_only_after_that_session_is_gone_isolated_worker",
    || {
        let mac = eligible_mac_without_device();
        let snapshots = suspend(&mac.id, crate::snapshots::SUSPENDED_SNAPSHOT_NAME);
        assert_eq!(cold_start_nvram(&mac.id), NvramAtStart::Unchanged);
        let after = get_profile(&mac.id).unwrap();
        assert_eq!((after.native_nvram_device, after.native_nvram_disabled), (None, false));
        assert!(!vm_dir_for(&mac.id).join(crate::nvram_ownership::STATE_DIR).exists());
        fs::remove_dir_all(snapshots).unwrap();
        assert_eq!(cold_start_nvram(&mac.id), NvramAtStart::TurnedOn);
    }
);

isolated_nvram_scenario!(
    macs_that_cannot_have_it_are_left_alone,
    macs_that_cannot_have_it_are_left_alone_isolated_worker,
    "vm::tests::macs_that_cannot_have_it_are_left_alone_isolated_worker",
    || {
        // An Old World Mac as the assistant makes it.
        let old = create_profile(&sample_request()).unwrap();
        assert_eq!(cold_start_nvram(&old.id), NvramAtStart::Unchanged);
        let old = set_native_nvram(&old.id, false).unwrap();
        assert!(old.native_nvram_device.is_none() && !old.native_nvram_disabled);
        assert!(native_nvram_status(&old).unavailable.unwrap().contains("Mac OS 9.2.2 Macs"));

        let changes: [(&str, Option<&str>, fn(&mut VmProfile)); 6] = [
            ("no own system disk", Some("its own system disk"), |vm| {
                vm.storage_topology = Some(NEWWORLD_STORAGE_LEGACY_COMBINED_V1.into());
            }),
            ("9.2.1", Some("only for Mac OS 9.2.2."), |vm| vm.os_target = Some("macos921".into())),
            ("own ROM", Some("not a custom ROM"), |vm| vm.rom_override = Some("/custom.rom".into())),
            ("other ROM", Some("not a custom ROM"), |vm| {
                vm.media_rom.as_mut().unwrap().family = "v02.27".into();
            }),
            // These two can have one in principle, but not at this start.
            ("Spare Mac", None, |vm| vm.disposable = true),
            ("New Classic", None, |vm| {
                vm.system_architecture = Some(crate::system_architecture::NEWCLASSIC.into());
            }),
        ];
        for (name, reason, change) in changes {
            let mac = eligible_mac_without_device();
            update_metadata(&mac.id, change).unwrap();
            let before = serde_json::to_value(get_profile(&mac.id).unwrap()).unwrap();
            assert_eq!(cold_start_nvram(&mac.id), NvramAtStart::Unchanged, "{name}");
            if reason.is_some() {
                // Off has nothing to record here, or a later fix of the Mac would stay without.
                set_native_nvram(&mac.id, false).unwrap();
            }
            let after = get_profile(&mac.id).unwrap();
            assert!(after.native_nvram_device.is_none() && !after.native_nvram_disabled, "{name}");
            assert_eq!(serde_json::to_value(&after).unwrap(), before, "{name}");
            let shown = native_nvram_status(&after).unavailable;
            assert_eq!(shown.is_some(), reason.is_some(), "{name}");
            if let Some(reason) = reason {
                assert!(shown.unwrap().contains(reason), "{name}");
            }
        }
        // The assistant sends false for a Mac that cannot have one; that is not an opt-out.
        let mut req = native_nvram_request();
        req.rom_override = "/Users/me/custom.rom".into();
        req.native_nvram = Some(false);
        assert!(!create_profile(&req).unwrap().native_nvram_disabled);
    }
);

isolated_nvram_scenario!(
    a_failed_switch_on_leaves_the_mac_as_it_was_and_the_next_start_tries_again,
    a_failed_switch_on_leaves_the_mac_as_it_was_and_the_next_start_tries_again_isolated_worker,
    "vm::tests::a_failed_switch_on_leaves_the_mac_as_it_was_and_the_next_start_tries_again_isolated_worker",
    || {
        use std::os::unix::fs::PermissionsExt;
        let mac = eligible_mac_without_device();
        let bundle = vm_dir_for(&mac.id);
        let starts_as_before = |what: &str| {
            let after = get_profile(&mac.id).unwrap();
            assert_eq!((&after.native_nvram_device, after.native_nvram_disabled), (&None, false), "{what}");
            assert_eq!(admit(&after).unwrap(), None, "{what}: the Mac still starts");
            assert!(!bundle.join(crate::nvram_ownership::STATE_DIR).exists(), "{what}");
        };

        // The library cannot be saved: the device exists by then and is renamed aside whole.
        *TEST_MANIFEST_SAVE_ERROR.lock().unwrap() = true;
        let outcome = cold_start_nvram(&mac.id);
        *TEST_MANIFEST_SAVE_ERROR.lock().unwrap() = false;
        let NvramAtStart::Failed(reason) = outcome else { panic!("{outcome:?}") };
        assert!(reason.contains("injected manifest save failure"), "{reason}");
        starts_as_before("library not saved");
        let aside = set_aside_folders(&mac.id);
        assert_eq!(aside.len(), 1);
        assert_eq!(fs::read_dir(&aside[0]).unwrap().count(), 3, "renamed, not deleted");

        // Hardly any space left. The small files of this attempt would still fit, but the engine's
        // first write would not, and it then refuses every later start as well.
        *TEST_AVAILABLE_SPACE.lock().unwrap() = Some(300 * 1024);
        let outcome = cold_start_nvram(&mac.id);
        *TEST_AVAILABLE_SPACE.lock().unwrap() = Some(TEST_FIXTURE_FREE_SPACE_BYTES);
        let NvramAtStart::Failed(reason) = outcome else { panic!("{outcome:?}") };
        assert!(reason.contains("free space"), "{reason}");
        starts_as_before("no space");
        assert_eq!(set_aside_folders(&mac.id).len(), 1, "nothing was written this time");

        // The folder cannot be made at all.
        fs::set_permissions(&bundle, fs::Permissions::from_mode(0o555)).unwrap();
        let outcome = cold_start_nvram(&mac.id);
        fs::set_permissions(&bundle, fs::Permissions::from_mode(0o755)).unwrap();
        assert!(matches!(outcome, NvramAtStart::Failed(_)), "{outcome:?}");
        starts_as_before("folder not made");

        // An unfinished transition: nothing is written, whoever owns the marker finds it as it was.
        for marker in [".nvram-recovery.pending", ".nvram-recovery.archive-id", crate::nvram_reset::MARKER] {
            let lease = lock_storage(&mac.id).unwrap();
            fs::write(bundle.join(marker), b"pending").unwrap();
            let outcome = turn_on_native_nvram_at_start(&mac.id, &lease);
            fs::remove_file(bundle.join(marker)).unwrap();
            assert!(matches!(outcome, NvramAtStart::Failed(_)), "{marker}: {outcome:?}");
            starts_as_before(marker);
        }

        assert_eq!(cold_start_nvram(&mac.id), NvramAtStart::TurnedOn, "the next start tries again");
        assert!(admit(&get_profile(&mac.id).unwrap()).unwrap().is_some());
    }
);

isolated_nvram_scenario!(
    a_library_saved_with_an_error_keeps_the_device_it_names,
    a_library_saved_with_an_error_keeps_the_device_it_names_isolated_worker,
    "vm::tests::a_library_saved_with_an_error_keeps_the_device_it_names_isolated_worker",
    || {
        // The new library is in place but its save reports an error. Renaming the folder aside
        // now would leave a Mac whose store is missing, which refuses every start.
        let mac = eligible_mac_without_device();
        let lease = lock_storage(&mac.id).unwrap();
        test_manifest_stage_error(Some(crate::manifest_store::CommitStage::AfterRename));
        let outcome = turn_on_native_nvram_at_start(&mac.id, &lease);
        test_manifest_stage_error(None);
        let on = get_profile(&mac.id).unwrap();
        assert!(on.native_nvram_device.is_some(), "{outcome:?}");
        assert_eq!(outcome, NvramAtStart::TurnedOn);
        assert!(vm_dir_for(&mac.id).join(crate::nvram_ownership::STATE_DIR).exists());
        assert!(set_aside_folders(&mac.id).is_empty());
    }
);

isolated_nvram_scenario!(
    an_interrupted_switch_on_never_stops_a_later_start,
    an_interrupted_switch_on_never_stops_a_later_start_isolated_worker,
    "vm::tests::an_interrupted_switch_on_never_stops_a_later_start_isolated_worker",
    || {
        // Every point a crash can leave behind, in the order the files are written.
        let files = ["creation.json", "creation.intent.v1", "identity.json"];
        for written in 0..=files.len() {
            for last_is_partial in [false, true] {
                let mac = eligible_mac_without_device();
                let state = vm_dir_for(&mac.id).join(crate::nvram_ownership::STATE_DIR);
                let lease = lock_storage(&mac.id).unwrap();
                lease
                    .begin_new_device(&vm_dir_for(&mac.id), crate::nvram_ownership::CONTEXT_DIGEST)
                    .unwrap();
                drop(lease);
                for name in &files[written..] {
                    fs::remove_file(state.join(name)).unwrap();
                }
                if last_is_partial && written > 0 {
                    fs::write(state.join(files[written - 1]), b"{").unwrap();
                }
                let case = format!("{written} files, last partial: {last_is_partial}");
                let profile = get_profile(&mac.id).unwrap();
                assert!(admit(&profile).is_err(), "{case}: why this needs clearing at all");
                // Resume and Restore clear it too, without turning anything on.
                let lease = lock_storage(&mac.id).unwrap();
                clear_unfinished_native_nvram(&profile, &lease);
                assert_eq!(admit(&profile).unwrap(), None, "{case}");
                assert_eq!(set_aside_folders(&mac.id).len(), 1, "{case}: nothing is deleted");
                drop(lease);
                assert_eq!(cold_start_nvram(&mac.id), NvramAtStart::TurnedOn, "{case}");
            }
        }
    }
);

isolated_nvram_scenario!(
    only_an_unused_creation_is_moved_and_a_store_never_is,
    only_an_unused_creation_is_moved_and_a_store_never_is_isolated_worker,
    "vm::tests::only_an_unused_creation_is_moved_and_a_store_never_is_isolated_worker",
    || {
        let extra: [(&str, fn(&Path)); 7] = [
            // What an engine that opened this folder leaves first, then what it writes later.
            ("owner.lock", |dir| fs::write(dir.join("owner.lock"), b"").unwrap()),
            ("state.v1", |dir| fs::write(dir.join("state.v1"), b"PRAM").unwrap()),
            ("receipt", |dir| fs::write(dir.join("creation-committed.json"), b"{}").unwrap()),
            ("temporary", |dir| fs::write(dir.join(".pending-state"), b"PRAM").unwrap()),
            ("unknown", |dir| fs::write(dir.join("notes.txt"), b"mine").unwrap()),
            ("link", |dir| {
                fs::remove_file(dir.join("identity.json")).unwrap();
                std::os::unix::fs::symlink("/etc/hosts", dir.join("identity.json")).unwrap();
            }),
            ("folder", |dir| {
                fs::remove_file(dir.join("identity.json")).unwrap();
                fs::create_dir(dir.join("identity.json")).unwrap();
            }),
        ];
        for (name, change) in extra {
            let mac = eligible_mac_without_device();
            let state = vm_dir_for(&mac.id).join(crate::nvram_ownership::STATE_DIR);
            let lease = lock_storage(&mac.id).unwrap();
            lease
                .begin_new_device(&vm_dir_for(&mac.id), crate::nvram_ownership::CONTEXT_DIGEST)
                .unwrap();
            drop(lease);
            change(&state);
            let before = state_names(&mac.id);
            let outcome = cold_start_nvram(&mac.id);
            assert!(matches!(outcome, NvramAtStart::Failed(_)), "{name}: {outcome:?}");
            assert_eq!(state_names(&mac.id), before, "{name} stays");
            assert!(set_aside_folders(&mac.id).is_empty(), "{name}");
            assert!(admit(&get_profile(&mac.id).unwrap()).is_err(), "{name} refuses as before");
        }
        // A Mac that names its device is never a candidate, used or not.
        let bound = create_profile(&native_nvram_request()).unwrap();
        let lease = lock_storage(&bound.id).unwrap();
        clear_unfinished_native_nvram(&bound, &lease);
        assert_eq!(state_names(&bound.id).len(), 3);
        // A pending Reset PRAM owns the folder, whatever it holds.
        let mac = eligible_mac_without_device();
        let bundle = vm_dir_for(&mac.id);
        let lease = lock_storage(&mac.id).unwrap();
        fs::create_dir(bundle.join(crate::nvram_ownership::STATE_DIR)).unwrap();
        fs::write(bundle.join(crate::nvram_reset::MARKER), b"pending").unwrap();
        clear_unfinished_native_nvram(&mac, &lease);
        assert!(bundle.join(crate::nvram_ownership::STATE_DIR).exists());
    }
);

isolated_nvram_scenario!(
    os93_setup_gives_a_mac_that_is_due_its_device_with_the_setup_or_changes_nothing,
    os93_setup_gives_a_mac_that_is_due_its_device_with_the_setup_or_changes_nothing_isolated_worker,
    "vm::tests::os93_setup_gives_a_mac_that_is_due_its_device_with_the_setup_or_changes_nothing_isolated_worker",
    || {
        // Settings shows "On" for such a Mac, and the start after this step would give it the
        // device, so refusing it here only sent its user away for one more start.
        let cd = vm_library_dir().join("Mac OS 9.2.2.iso");
        fs::write(&cd, b"checked by the caller").unwrap();
        let cd = cd.to_str().unwrap();
        let ready = || {
            let mac = eligible_mac_without_device();
            update_metadata(&mac.id, |vm| {
                vm.machine_capability = Some("enhanced".into());
                vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.into());
            })
            .unwrap();
            get_profile(&mac.id).unwrap()
        };
        let mac = ready();
        let begin = || begin_os93_setup(&mac.id, cd, &lock_storage(&mac.id).unwrap());
        let unchanged = |what: &str| {
            let after = get_profile(&mac.id).unwrap();
            assert_eq!(
                serde_json::to_value(&after).unwrap(),
                serde_json::to_value(&mac).unwrap(),
                "{what}"
            );
            assert_eq!(admit(&after).unwrap(), None, "{what}: the Mac still starts");
        };

        // A device that cannot be made leaves neither half behind, and says why.
        *TEST_MANIFEST_SAVE_ERROR.lock().unwrap() = true;
        let refused = begin();
        *TEST_MANIFEST_SAVE_ERROR.lock().unwrap() = false;
        assert!(refused.unwrap_err().contains("injected manifest save failure"));
        unchanged("library not saved");
        *TEST_AVAILABLE_SPACE.lock().unwrap() = Some(300 * 1024);
        let refused = begin();
        *TEST_AVAILABLE_SPACE.lock().unwrap() = Some(TEST_FIXTURE_FREE_SPACE_BYTES);
        let refused = refused.unwrap_err();
        assert!(refused.contains("free space"), "{refused}");
        unchanged("no space");

        // One save: after a crash between two, the Mac would have one half without the other.
        let saves = || TEST_MANIFEST_SAVES.load(std::sync::atomic::Ordering::Relaxed);
        let before = saves();
        let pending = begin().unwrap();
        assert_eq!(saves() - before, 1);
        assert_eq!(pending.os93_setup, Some(Os93Setup::Pending));
        assert!(pending.boots_native_newworld_installer());
        assert!(admit(&pending).unwrap().is_some(), "the start that follows has the device");
        require_os93_machine(&pending).unwrap();
        assert_eq!(cold_start_nvram(&mac.id), NvramAtStart::Unchanged, "once");

        // A recorded Off is the user's answer: refused, with the way to change it.
        let off = ready();
        set_native_nvram(&off.id, false).unwrap();
        let why = begin_os93_setup(&off.id, cd, &lock_storage(&off.id).unwrap()).unwrap_err();
        assert!(why.contains("turn on Remember PRAM settings"), "{why}");
        let off = get_profile(&off.id).unwrap();
        assert_eq!((off.native_nvram_device, off.os93_setup), (None, None));
        // The launch itself accepts no promise: without the device its Restart finds no hard disk.
        assert!(require_os93_machine(&ready()).is_err());
    }
);

#[test]
// #2681: this scenario acquires a close-only TransitionLease (or storage lock) and
// may reacquire it; an unrelated parallel test's fork can retain the OFD before exec
// (#2735/#2739). Run its unchanged body in a fresh process, as the audited scenarios do.
fn duplicate_gives_the_copy_a_fresh_device_and_never_copies_the_store() {
    crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::duplicate_gives_the_copy_a_fresh_device_and_never_copies_the_store_isolated_worker",
        );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn duplicate_gives_the_copy_a_fresh_device_and_never_copies_the_store_isolated_worker() {
    with_temp_dir(|_| {
        with_sheep_cli(|| {
            let source = create_profile(&native_nvram_request()).unwrap();
            let _ = record_guest_tools_installed(&source.id, 7, true, true).unwrap();
            let state = vm_dir_for(&source.id).join(crate::nvram_ownership::STATE_DIR);
            fs::write(state.join("state.v1"), b"source PRAM").unwrap();
            let copy = duplicate_profile(&source.id, "Copy").unwrap();
            assert_eq!(
                copy.guest_tools_installed,
                Some(crate::guest_tools::InstalledGuestTools {
                    disc_version: Some(7),
                    cert_installed: true,
                    tz_installed: false,
                }),
                "fresh-NVRAM duplicate resets tz_installed while preserving cert_installed"
            );
            let fresh = copy
                .native_nvram_device
                .clone()
                .expect("copy of an On Mac gets a device");
            assert_ne!(Some(fresh.as_str()), source.native_nvram_device.as_deref());
            assert!(!copy.native_nvram_disabled);
            assert_eq!(
                state_names(&copy.id),
                ["creation.intent.v1", "creation.json", "identity.json"],
                "only the copy's own intent; no source store bytes"
            );
            let launch = admit(&copy).unwrap().unwrap();
            assert_eq!(launch.id.as_str(), fresh);
            assert!(launch.create_transaction.is_some());
            assert_eq!(
                fs::read(state.join("state.v1")).unwrap(),
                b"source PRAM",
                "source untouched"
            );

            // A copy of an Off Mac has no device (its legacy PRAM file is copied, as before).
            set_native_nvram(&source.id, false).unwrap();
            let off_copy = duplicate_profile(&source.id, "Off Copy").unwrap();
            assert_eq!(off_copy.native_nvram_device, None);
            assert!(!vm_dir_for(&off_copy.id)
                .join(crate::nvram_ownership::STATE_DIR)
                .exists());
            assert_eq!(admit(&off_copy).unwrap(), None);

            // A source whose store is missing still duplicates (the copy is fresh anyway).
            set_native_nvram(&source.id, true).unwrap();
            fs::rename(&state, vm_dir_for(&source.id).join("moved-aside")).unwrap();
            assert!(duplicate_profile(&source.id, "Third")
                .unwrap()
                .native_nvram_device
                .is_some());
            assert_eq!(load_manifest().len(), 4);
        })
    });
    crate::manifest_store::test_fork_control_complete();
}

/// Every file under `nvram-state` with its exact bytes (owner.lock included).
fn store_bytes(id: &str) -> Option<std::collections::BTreeMap<String, Vec<u8>>> {
    let state = vm_dir_for(id).join(crate::nvram_ownership::STATE_DIR);
    state.exists().then(|| {
        fs::read_dir(&state)
            .unwrap()
            .map(|e| e.unwrap())
            .map(|e| {
                (
                    e.file_name().into_string().unwrap(),
                    fs::read(e.path()).unwrap(),
                )
            })
            .collect()
    })
}

/// #2681 decision (a): disk-only restore of an On, Off or never-on Mac replaces the disk
/// and leaves the PRAM store bytes and the profile's NVRAM binding exactly as they were.
#[test]
// #2681: this scenario acquires a close-only TransitionLease (or storage lock) and
// may reacquire it; an unrelated parallel test's fork can retain the OFD before exec
// (#2735/#2739). Run its unchanged body in a fresh process, as the audited scenarios do.
fn disk_only_restore_leaves_the_pram_store_and_binding_untouched() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::disk_only_restore_leaves_the_pram_store_and_binding_untouched_isolated_worker",
    );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn disk_only_restore_leaves_the_pram_store_and_binding_untouched_isolated_worker() {
    for state in ["on", "off", "never-on"] {
        with_temp_dir(|_| {
            let profile = small_native_profile();
            if state != "never-on" {
                // small_native_profile has no ROM binding, so bind a device directly with
                // the same primitive create/Settings use (the eligibility gate is tested
                // elsewhere; this test is about what restore touches).
                let lease = lock_storage(&profile.id).unwrap();
                let journal = lease
                    .begin_new_device(
                        &vm_dir_for(&profile.id),
                        crate::nvram_ownership::CONTEXT_DIGEST,
                    )
                    .unwrap();
                drop(lease);
                update_metadata(&profile.id, |vm| {
                    vm.native_nvram_device = Some(journal.identity.id.as_str().to_string());
                    vm.native_nvram_disabled = state == "off";
                })
                .unwrap();
                // Engine-owned files, so retention is byte-checkable.
                let dir = vm_dir_for(&profile.id).join(crate::nvram_ownership::STATE_DIR);
                fs::write(dir.join("state.v1"), b"PRAM generation 7").unwrap();
            }
            let disk = PathBuf::from(profile.system_disk.as_ref().unwrap());
            let mut file = fs::OpenOptions::new().write(true).open(&disk).unwrap();
            file.write_all(b"STATE-A").unwrap();
            drop(file);
            let backup = create_disk_backup(&profile.id, true).unwrap();
            let mut file = fs::OpenOptions::new().write(true).open(&disk).unwrap();
            file.write_all(b"STATE-B").unwrap();
            drop(file);

            let before_store = store_bytes(&profile.id);
            let before = get_profile(&profile.id).unwrap();
            restore_disk_backup(&profile.id, &backup.id).unwrap();
            let after = get_profile(&profile.id).unwrap();
            let restored = fs::read(after.system_disk.as_ref().unwrap()).unwrap();
            assert_eq!(&restored[..7], b"STATE-A", "{state}: the disk was restored");
            assert_eq!(
                store_bytes(&profile.id),
                before_store,
                "{state}: PRAM store untouched"
            );
            assert_eq!(
                after.native_nvram_device, before.native_nvram_device,
                "{state}"
            );
            assert_eq!(
                after.native_nvram_disabled, before.native_nvram_disabled,
                "{state}"
            );
            assert_eq!(before_store.is_some(), state != "never-on", "{state}");
            // An On Mac still selects its handoff afterwards.
            if state == "on" {
                assert!(admit(&after).unwrap().is_some());
            }
        });
    }
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn fresh_install_names_its_disk_file_after_the_mac() {
    with_temp_dir(|_| {
        let sheep_cli = crate::test_support::repo_root().join("SheepShaver/tools/sheep");
        std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
        let mut req = sample_request();
        req.name = "Ken's Test: Mac 9".to_string();
        req.machine_target = "newworld".to_string();
        req.os_target = "macos922".to_string();
        req.disk_mode = "existing".to_string();
        req.disk_path = "/nonexistent/Mac OS 9.2.2.iso".to_string();
        req.target_disk_mode = "create".to_string();
        req.storage_topology.clear();
        req.system_disk_gib = Some(2);
        let profile = create_profile(&req).unwrap();
        let system = PathBuf::from(profile.system_disk.as_deref().unwrap());
        assert_eq!(system.file_name().unwrap(), "Ken's Test Mac 9.dsk");
        assert_eq!(
            system.parent().unwrap().file_name().unwrap(),
            profile.id.as_str()
        );
        assert!(system.is_file());
        assert!(!vm_dir_for(&profile.id)
            .join(LEGACY_SYSTEM_DISK_FILE)
            .exists());
        // The metadata is what every reader uses; the manifest round-trips it.
        assert_eq!(
            get_profile(&profile.id).unwrap().system_disk,
            profile.system_disk
        );
        assert_eq!(
            profile.disk_paths,
            vec![system.to_string_lossy().into_owned()]
        );
        std::env::remove_var("NS_SHEEP_CLI");
    });
}

#[test]
fn pre_2653_manifest_keeps_system_dsk() {
    with_temp_dir(|_| {
        let mut value = serde_json::to_value(small_native_profile()).unwrap();
        // A manifest written before #2653 carries only the path; nothing new to migrate.
        assert!(value.get("system_disk_file").is_none());
        value["name"] = serde_json::json!("Renamed Since");
        let old: VmProfile = serde_json::from_value(value).unwrap();
        assert!(old.system_disk.as_deref().unwrap().ends_with("/system.dsk"));
        assert_eq!(
            backup_plan(&old.id).unwrap().disk_name,
            LEGACY_SYSTEM_DISK_FILE
        );
    });
}

#[test]
fn named_disk_is_read_from_metadata_by_backup_restore_rename_and_duplicate() {
    with_temp_dir(|_| {
        let profile = small_native_profile_with_disk("Ken's Test Mac 9.dsk");
        assert_eq!(
            backup_plan(&profile.id).unwrap().disk_name,
            "Ken's Test Mac 9.dsk"
        );
        let backup = create_disk_backup(&profile.id, true).unwrap();
        restore_disk_backup(&profile.id, &backup.id).unwrap();
        let restored = get_profile(&profile.id).unwrap();
        assert!(Path::new(restored.system_disk.as_deref().unwrap()).is_file());

        // Renaming a Mac keeps its disk file (and so its volume): no I/O on the disk.
        let before = get_profile(&profile.id).unwrap().system_disk;
        rename_profile(&profile.id, "Something Else").unwrap();
        assert_eq!(get_profile(&profile.id).unwrap().system_disk, before);

        let copy = duplicate_profile(&profile.id, "Copy").unwrap();
        let copied = PathBuf::from(copy.system_disk.unwrap());
        assert_eq!(
            copied.file_name(),
            PathBuf::from(before.unwrap()).file_name()
        );
        assert!(copied.starts_with(vm_dir_for(&copy.id)));
    });
}

// ------------------------------------------------------------ writable volumes (#1012)

#[test]
fn restricted_ram_refusals_leave_creation_and_installer_state_untouched() {
    for ram in [64, 128, 512] {
        with_temp_dir(|_| {
            let before = fs::read_dir(vm_library_dir()).unwrap().count();
            let mut req = native_nvram_request();
            req.ram_mb = ram;
            assert!(create_profile(&req).unwrap_err().contains("256 MB"));
            assert_eq!(fs::read_dir(vm_library_dir()).unwrap().count(), before);
            let mut profile = installed_native_profile();
            profile.ram_mb = ram;
            save_test_manifest(&[profile.clone()]).unwrap();
            assert!(return_to_native_installer(&profile.id)
                .unwrap_err()
                .contains("256 MB"));
            let after = get_profile(&profile.id).unwrap();
            assert_eq!(after.newworld_boot_role, profile.newworld_boot_role);
            assert_eq!(after.ram_mb, ram);
        });
    }
}

fn native_hfs_tools_available() -> bool {
    find_host_tool("hdiutil").is_some() && Path::new("/usr/bin/ditto").is_file()
}

fn native_copy_tool() -> PathBuf {
    PathBuf::from("/usr/bin/ditto")
}

fn install_tree(source_dir: &Path, image: &Path) {
    crate::volumes::install_tree_onto_volume_with(&native_copy_tool(), source_dir, image).unwrap();
}

fn host_writer_available() -> bool {
    native_hfs_tools_available() && native_copy_tool().is_file()
}

#[test]
fn a_work_disk_is_a_named_sized_hfs_volume_this_mac_owns() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::a_work_disk_is_a_named_sized_hfs_volume_this_mac_owns_isolated_worker",
    );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn a_work_disk_is_a_named_sized_hfs_volume_this_mac_owns_isolated_worker() {
    (|| {
        if !native_hfs_tools_available() {
            eprintln!("skipping: native macOS HFS+ tools (hdiutil/ditto) are unavailable");
            return;
        }
        with_temp_dir(|_| {
            let profile = installed_native_profile();
            let updated = create_work_disk(&profile.id, "Work Disk", 32).unwrap();
            assert_eq!(updated.writable_volumes.len(), 1);
            let record = &updated.writable_volumes[0];
            assert_eq!(record.kind, WRITABLE_VOLUME_WORK_DISK);
            assert_eq!(record.label, "Work Disk");
            assert!(!record.read_only);
            assert!(record.attach_at_start);
            assert!(!record.is_handed_over());
            let image = Path::new(&record.path);
            assert!(image.is_file());
            assert_eq!(fs::metadata(image).unwrap().len(), 32 * 1024 * 1024);

            // One Work Disk per Mac, and the second attempt must not touch the first.
            assert!(create_work_disk(&profile.id, "Another", 32).is_err());
            assert_eq!(get_profile(&profile.id).unwrap().writable_volumes.len(), 1);
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn work_disk_names_and_sizes_are_checked_before_anything_is_written() {
    assert!(validate_work_disk_name("Work Disk").is_ok());
    assert!(validate_work_disk_name("").is_err());
    assert!(validate_work_disk_name("Has:Colon").is_err());
    assert!(validate_work_disk_name(&"x".repeat(28)).is_err());
    assert_eq!(validate_work_disk_size(250).unwrap(), 250);
    assert!(validate_work_disk_size(WORK_DISK_MIN_MB - 1).is_err());
    // Past 2 GB is measured-good (see WORK_DISK_MAX_MB), so the sizes that used to be
    // refused are now accepted, and the ceiling is where the allocation-block tax --
    // not any 32-bit wall -- puts it.
    assert_eq!(validate_work_disk_size(3000).unwrap(), 3000);
    assert_eq!(
        validate_work_disk_size(WORK_DISK_MAX_MB).unwrap(),
        WORK_DISK_MAX_MB
    );
    assert!(validate_work_disk_size(WORK_DISK_MAX_MB + 1).is_err());
}

#[test]
fn a_mac_that_cannot_keep_anything_is_refused_a_work_disk() {
    with_temp_dir(|_| {
        let mut profile = small_native_profile();
        // Still installing: a Work Disk before the system exists has nothing to belong to.
        assert!(writable_volumes_reason(&profile).is_some());
        profile.machine_target = "oldworld".to_string();
        let reason = writable_volumes_reason(&profile).unwrap();
        assert!(reason.contains("New World"), "{}", reason);
    });
}

#[test]
fn new_classic_sessions_take_no_work_disk_but_the_mac_keeps_its_own() {
    with_temp_dir(|_| {
        let mut profile = small_native_profile();
        profile.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
        assert_eq!(writable_volumes_session_reason(&profile), None);
        profile.system_architecture =
            Some(crate::system_architecture::NEWCLASSIC.to_string());
        let reason = writable_volumes_session_reason(&profile).unwrap();
        assert!(reason.contains("Coherent Memory"), "{reason}");
        // Host-side work on disks the Mac already owns stays available.
        assert_eq!(writable_volumes_reason(&profile), None);
    });
}

/// COPY-ON-ATTACH, measured rather than claimed.
///
/// The guest writes through to whatever image it is given, so attaching the
/// content-addressed cache file itself would mutate it and the next "Get" would hand
/// back changed bytes under an unchanged content hash. This hashes the cache before
/// and after a working copy is made AND WRITTEN TO, which is the only version of this
/// test that proves anything.
#[test]
fn a_library_working_copy_leaves_the_cache_byte_identical_after_it_is_written_to() {
    with_temp_dir(|dir| {
        let profile = installed_native_profile();
        let cache = dir.join("0badc0de.img");
        let original = native_hfsplus_fixture(&cache, 0);
        let before = disk_sha256(&cache).unwrap();

        let (updated, record) =
            materialize_library_volume(&profile.id, cache.to_str().unwrap(), "Marathon", false)
                .unwrap();
        assert_eq!(record.kind, WRITABLE_VOLUME_LIBRARY);
        assert_eq!(record.source_sha256.as_deref(), Some(before.as_str()));
        assert_ne!(record.path, cache.to_string_lossy());
        assert_eq!(updated.writable_volumes.len(), 1);

        // Write to the working copy the way the guest would: in place, through the
        // same file the emulator was handed.
        let working = Path::new(&record.path);
        assert_eq!(fs::read(working).unwrap(), original);
        let mut handle = OpenOptions::new().write(true).open(working).unwrap();
        handle.seek(SeekFrom::Start(4096)).unwrap();
        handle.write_all(b"A GUEST WROTE HERE").unwrap();
        handle.sync_all().unwrap();

        assert_eq!(
            disk_sha256(&cache).unwrap(),
            before,
            "the content-addressed cache changed: copy-on-attach is not real"
        );
        assert_eq!(fs::read(&cache).unwrap(), original);
        assert_ne!(fs::read(working).unwrap(), original);
    });
}

#[test]
// Only these explicit close/reentry scenarios require a fresh process:
// a transferable lease closes without LOCK_UN, so unrelated parallel test
// Commands could otherwise retain its OFD before exec. Keep their original
// bodies/assertions; this is not a rule for every fixture or future test.
// The immediate closure preserves original early-return availability skips;
// its completion token is emitted only after normal return, never on panic.
fn attaching_the_same_library_title_twice_reuses_the_working_copy_and_its_saves() {
    crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::attaching_the_same_library_title_twice_reuses_the_working_copy_and_its_saves_isolated_worker",
        );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn attaching_the_same_library_title_twice_reuses_the_working_copy_and_its_saves_isolated_worker() {
    (|| {
        with_temp_dir(|dir| {
            let profile = installed_native_profile();
            let cache = dir.join("cafebabe.img");
            native_hfsplus_fixture(&cache, 7);

            let (_, first) =
                materialize_library_volume(&profile.id, cache.to_str().unwrap(), "Marathon", false)
                    .unwrap();
            // A saved game, written into the working copy after the first attach.
            let mut handle = OpenOptions::new().write(true).open(&first.path).unwrap();
            handle.seek(SeekFrom::Start(20 * 512)).unwrap();
            handle.write_all(b"SAVED GAME").unwrap();
            handle.sync_all().unwrap();

            let (updated, second) =
                materialize_library_volume(&profile.id, cache.to_str().unwrap(), "Marathon", true)
                    .unwrap();
            assert_eq!(
                second.path, first.path,
                "a second Get must not orphan the saves"
            );
            assert_eq!(updated.writable_volumes.len(), 1);
            assert!(
                second.read_only,
                "only the presentation changes, never the bytes"
            );
            let bytes = fs::read(&second.path).unwrap();
            assert_eq!(&bytes[20 * 512..20 * 512 + 10], b"SAVED GAME");
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn session_only_local_image_copies_into_bundle_and_prunes_cleanly() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::session_only_local_image_copies_into_bundle_and_prunes_cleanly_isolated_worker",
    );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn session_only_local_image_copies_into_bundle_and_prunes_cleanly_isolated_worker() {
    (|| {
        with_temp_dir(|dir| {
            let profile = installed_native_profile();
            let src = dir.join("scratch.dsk");
            native_hfsplus_fixture(&src, 9);
            let predicted =
                resolve_writable_volume_destination(&profile.id, src.to_str().unwrap(), "Scratch")
                    .unwrap();
            let (_, sess) = materialize_writable_image(
                &profile.id,
                src.to_str().unwrap(),
                WRITABLE_VOLUME_LOCAL,
                "Scratch",
                false,
                true,
            )
            .unwrap();
            assert_eq!(sess.path, predicted);
            assert!(sess.session_only);
            assert!(!sess.attach_at_start);
            assert_eq!(sess.kind, WRITABLE_VOLUME_LOCAL);
            assert!(Path::new(&sess.path).is_file());

            let after_prune = prune_session_only_volumes(&profile.id).unwrap();
            assert!(after_prune.writable_volumes.is_empty());
            assert!(!Path::new(&sess.path).exists());
            assert!(
                src.is_file(),
                "pruning bundle copy must leave external source intact"
            );
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn two_titles_from_different_cache_entries_get_their_own_working_copies() {
    crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::two_titles_from_different_cache_entries_get_their_own_working_copies_isolated_worker",
        );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn two_titles_from_different_cache_entries_get_their_own_working_copies_isolated_worker() {
    (|| {
        with_temp_dir(|dir| {
            let profile = installed_native_profile();
            let one = dir.join("one.img");
            let two = dir.join("two.img");
            native_hfsplus_fixture(&one, 1);
            native_hfsplus_fixture(&two, 2);
            let (_, a) =
                materialize_library_volume(&profile.id, one.to_str().unwrap(), "Title", false)
                    .unwrap();
            let (profile_after, b) =
                materialize_library_volume(&profile.id, two.to_str().unwrap(), "Title", false)
                    .unwrap();
            assert_ne!(
                a.path, b.path,
                "same title, different bytes: different working copies"
            );
            assert_eq!(profile_after.writable_volumes.len(), 2);
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn malformed_library_imports_are_rejected_before_record_publication() {
    crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::malformed_library_imports_are_rejected_before_record_publication_isolated_worker",
        );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn malformed_library_imports_are_rejected_before_record_publication_isolated_worker() {
    (|| {
        with_temp_dir(|dir| {
            let profile = installed_native_profile();
            let cases: [(&str, Box<dyn Fn(&mut [u8])>); 8] = [
                ("malformed", Box::new(|b| b[0..2].copy_from_slice(b"NO"))),
                (
                    "hfs-standard",
                    Box::new(|b| b[10 * 512..10 * 512 + 2].copy_from_slice(b"BD")),
                ),
                (
                    "hfsx",
                    Box::new(|b| b[10 * 512..10 * 512 + 2].copy_from_slice(b"HX")),
                ),
                (
                    "journaled",
                    Box::new(|b| {
                        b[10 * 512 + 4..10 * 512 + 8].copy_from_slice(&0x2000u32.to_be_bytes())
                    }),
                ),
                (
                    "multiple",
                    Box::new(|b| {
                        b[3 * 512 + 48..3 * 512 + 80].fill(0);
                        b[3 * 512 + 48..3 * 512 + 57].copy_from_slice(b"Apple_HFS");
                    }),
                ),
                (
                    "locked",
                    Box::new(|b| {
                        b[2 * 512 + 0x58..2 * 512 + 0x5c].copy_from_slice(&0u32.to_be_bytes())
                    }),
                ),
                (
                    "overlap",
                    Box::new(|b| {
                        b[3 * 512 + 8..3 * 512 + 12].copy_from_slice(&47u32.to_be_bytes())
                    }),
                ),
                (
                    "out-of-bounds",
                    Box::new(|b| {
                        b[3 * 512 + 8..3 * 512 + 12].copy_from_slice(&63u32.to_be_bytes())
                    }),
                ),
            ];
            for (name, mutate) in cases {
                let source = dir.join(format!("{name}.img"));
                let mut bytes = native_hfsplus_fixture(&source, 0);
                mutate(&mut bytes);
                if name == "out-of-bounds" {
                    bytes[3 * 512 + 12..3 * 512 + 16].copy_from_slice(&2u32.to_be_bytes());
                }
                fs::write(&source, bytes).unwrap();
                let error =
                    materialize_library_volume(&profile.id, source.to_str().unwrap(), name, false)
                        .unwrap_err();
                assert!(error.contains("not safe writable HFS+"), "{name}: {error}");
                assert!(
                    get_profile(&profile.id)
                        .unwrap()
                        .writable_volumes
                        .is_empty(),
                    "{name}"
                );
            }
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

/// The host write must be SURGICAL.
///
/// A whole-volume read-modify-write through `machfs` deletes `Desktop DB` and
/// `Desktop DF`, because they are not in the object it hands back -- shipping as
/// "icons randomly disappear after copying a file in". This is the positive control
/// for the native HFS+ writer (`hdiutil` + `ditto`): after adding a file with it,
/// both records are still in the raw catalog and the volume still has its name.
#[test]
fn a_host_write_keeps_the_desktop_database_and_the_volume_name() {
    if !host_writer_available() {
        eprintln!("skipping: native macOS HFS+ tools (hdiutil/ditto) are unavailable");
        return;
    }
    with_temp_dir(|dir| {
        let image = dir.join("work.dsk");
        format_flat_hfs_volume(&image, "Work Disk", 16 * 1024 * 1024).unwrap();
        let home = dir.join("hfs-home");
        fs::create_dir_all(&home).unwrap();

        // Stand in for what the Finder builds on the guest's first look at the volume.
        let seed_tree = dir.join("seed-tree");
        fs::create_dir_all(&seed_tree).unwrap();
        for name in ["Desktop DB", "Desktop DF"] {
            fs::write(seed_tree.join(name), b"desktop database stand-in").unwrap();
        }
        install_tree(&seed_tree, &image);

        // Now the host write the product actually makes, through the shipping path.
        let drop_tree = dir.join("drop-tree");
        fs::create_dir_all(&drop_tree).unwrap();
        fs::write(drop_tree.join("Notes.txt"), b"hello from the host").unwrap();
        install_tree(&drop_tree, &image);
        let listing = {
            let _build_lock = crate::media_ops::NativeBuildLock::acquire().unwrap();
            crate::volumes::hfs_mount(&image, &home).unwrap();
            let res = crate::volumes::hfs_list(":", &home);
            crate::volumes::hfs_unmount(&home).unwrap();
            res.unwrap()
        };

        let names: Vec<&str> = listing.iter().map(|entry| entry.name.as_str()).collect();
        assert!(
            names.contains(&"Notes.txt"),
            "the drop did not land: {:?}",
            names
        );
        assert!(
            names.contains(&"Desktop DB"),
            "the host write deleted Desktop DB"
        );
        assert!(
            names.contains(&"Desktop DF"),
            "the host write deleted Desktop DF"
        );
        let apm = fs::read(&image).unwrap();
        let volume_name = String::from_utf8_lossy(&apm[2 * 512 + 16..2 * 512 + 48])
            .trim_end_matches('\0')
            .to_string();
        assert_eq!(
            volume_name, "Work Disk",
            "the host write renamed the user's disk"
        );
    });
}

#[test]
fn a_handed_over_volume_cannot_be_forgotten_out_from_under_the_user() {
    crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::a_handed_over_volume_cannot_be_forgotten_out_from_under_the_user_isolated_worker",
        );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn a_handed_over_volume_cannot_be_forgotten_out_from_under_the_user_isolated_worker() {
    (|| {
        with_temp_dir(|dir| {
            let profile = installed_native_profile();
            let cache = dir.join("held.img");
            native_hfsplus_fixture(&cache, 3);
            let (_, mut record) =
                materialize_library_volume(&profile.id, cache.to_str().unwrap(), "Held", false)
                    .unwrap();
            record.handover_dir = Some(dir.join("handover").to_string_lossy().into_owned());
            replace_writable_volume(&profile.id, &record).unwrap();

            let error = forget_writable_volume(&profile.id, &record.path, true).unwrap_err();
            assert!(error.contains("Put it back"), "{}", error);
            assert!(
                Path::new(&record.path).is_file(),
                "the image was deleted anyway"
            );
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

fn retain_test_volume(profile: &VmProfile, record: &mut WritableVolume) -> PathBuf {
    let folder = vm_dir_for(&profile.id).join("handover").join("saved-test");
    fs::create_dir_all(&folder).unwrap();
    fs::write(folder.join("change.txt"), b"saved").unwrap();
    record.handover_dir = None;
    record.retained_handover_dir = Some(folder.to_string_lossy().into_owned());
    record.retained_baseline_sha256 = Some(disk_sha256(Path::new(&record.path)).unwrap());
    replace_writable_volume(&profile.id, record).unwrap();
    folder
}

#[test]
fn retained_recovery_blocks_direct_volume_and_whole_vm_removal() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::retained_recovery_blocks_direct_volume_and_whole_vm_removal_isolated_worker",
    );
}
#[cfg(test)]
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn retained_recovery_blocks_direct_volume_and_whole_vm_removal_isolated_worker() {
    (|| {
        with_temp_dir(|dir| {
            let profile = installed_native_profile();
            let source = dir.join("retained-source.img");
            native_hfsplus_fixture(&source, 7);
            let (_, mut record) = materialize_library_volume(
                &profile.id,
                source.to_str().unwrap(),
                "Retained",
                false,
            )
            .unwrap();
            let folder = retain_test_volume(&profile, &mut record);

            assert!(forget_writable_volume(&profile.id, &record.path, true)
                .unwrap_err()
                .contains("explicitly discard"));
            assert!(
                Path::new(&record.path).is_file(),
                "delete-image bypass removed the disk"
            );
            record.attach_at_start = false;
            replace_writable_volume(&profile.id, &record).unwrap();
            assert!(
                forget_writable_volume(&profile.id, &record.path, true)
                    .unwrap_err()
                    .contains("explicitly discard"),
                "a detach/remove sequence bypassed recovery ownership"
            );
            assert!(delete_profile(&profile.id)
                .unwrap_err()
                .contains("saved host changes"));
            assert!(
                folder.join("change.txt").is_file(),
                "whole-VM deletion orphaned the artifact"
            );
            assert!(
                get_profile(&profile.id).is_ok(),
                "whole-VM deletion removed the retry record"
            );
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn active_handover_blocks_whole_vm_delete_until_put_back_resolution() {
    crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::active_handover_blocks_whole_vm_delete_until_put_back_resolution_isolated_worker",
        );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn active_handover_blocks_whole_vm_delete_until_put_back_resolution_isolated_worker() {
    (|| {
        with_temp_dir(|dir| {
            let profile = installed_native_profile();
            let source = dir.join("active-handover-source.img");
            native_hfsplus_fixture(&source, 11);
            let (_, mut record) = materialize_library_volume(
                &profile.id,
                source.to_str().unwrap(),
                "On This Computer",
                false,
            )
            .unwrap();
            let folder = vm_dir_for(&profile.id).join("handover").join("active");
            fs::create_dir_all(&folder).unwrap();
            let artifact = folder.join("change.txt");
            fs::write(&artifact, b"host owns this").unwrap();
            record.attach_at_start = false;
            record.handover_dir = Some(folder.to_string_lossy().into_owned());
            replace_writable_volume(&profile.id, &record).unwrap();
            let manifest_before = fs::read(manifest_path()).unwrap();

            let error = delete_profile(&profile.id).unwrap_err();
            assert!(error.contains("Put them back"), "{}", error);
            assert_eq!(fs::read(manifest_path()).unwrap(), manifest_before);
            assert_eq!(fs::read(&artifact).unwrap(), b"host owns this");
            assert!(vm_dir_for(&profile.id).is_dir());

            // Model the explicit successful put-back resolution; deletion becomes legal only
            // after the ownership fields have been durably cleared.
            record.handover_dir = None;
            record.attach_at_start = true;
            replace_writable_volume(&profile.id, &record).unwrap();
            delete_profile(&profile.id).unwrap();
            assert!(!vm_dir_for(&profile.id).exists());
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn explicit_discard_is_rollback_safe_and_handles_missing_artifacts() {
    crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::explicit_discard_is_rollback_safe_and_handles_missing_artifacts_isolated_worker",
        );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn explicit_discard_is_rollback_safe_and_handles_missing_artifacts_isolated_worker() {
    (|| {
        with_temp_dir(|dir| {
            let profile = installed_native_profile();
            let source = dir.join("discard-source.img");
            native_hfsplus_fixture(&source, 8);
            let (_, mut record) =
                materialize_library_volume(&profile.id, source.to_str().unwrap(), "Discard", false)
                    .unwrap();
            let folder = retain_test_volume(&profile, &mut record);

            *TEST_MANIFEST_SAVE_ERROR.lock().unwrap() = true;
            let failed = discard_retained_handover(&profile.id, &record.path).unwrap_err();
            *TEST_MANIFEST_SAVE_ERROR.lock().unwrap() = false;
            assert!(failed.contains("saved changes were restored"), "{}", failed);
            assert!(folder.join("change.txt").is_file());
            assert!(get_profile(&profile.id).unwrap().writable_volumes[0].has_retained_recovery());

            discard_retained_handover(&profile.id, &record.path).unwrap();
            assert!(!folder.exists());
            assert!(!get_profile(&profile.id).unwrap().writable_volumes[0].has_retained_recovery());

            let missing = retain_test_volume(&profile, &mut record);
            fs::remove_dir_all(&missing).unwrap();
            discard_retained_handover(&profile.id, &record.path).unwrap();
            assert!(!get_profile(&profile.id).unwrap().writable_volumes[0].has_retained_recovery());
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn discard_refuses_a_tampered_artifact_path_outside_the_vm_bundle() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::discard_refuses_a_tampered_artifact_path_outside_the_vm_bundle_isolated_worker",
    );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn discard_refuses_a_tampered_artifact_path_outside_the_vm_bundle_isolated_worker() {
    (|| {
        with_temp_dir(|dir| {
            let profile = installed_native_profile();
            let source = dir.join("tampered-source.img");
            native_hfsplus_fixture(&source, 9);
            let (_, mut record) = materialize_library_volume(
                &profile.id,
                source.to_str().unwrap(),
                "Tampered",
                false,
            )
            .unwrap();
            let outside = dir.join("outside-recovery");
            fs::create_dir_all(&outside).unwrap();
            fs::write(outside.join("keep.txt"), b"keep").unwrap();
            record.retained_handover_dir = Some(outside.to_string_lossy().into_owned());
            record.retained_baseline_sha256 = Some("baseline".to_string());
            replace_writable_volume(&profile.id, &record).unwrap();

            assert!(discard_retained_handover(&profile.id, &record.path)
                .unwrap_err()
                .contains("outside this Mac's recovery area"));
            assert!(outside.join("keep.txt").is_file());
            assert!(get_profile(&profile.id).unwrap().writable_volumes[0].has_retained_recovery());
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn forgetting_a_volume_only_ever_deletes_this_macs_own_image() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::forgetting_a_volume_only_ever_deletes_this_macs_own_image_isolated_worker",
    );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn forgetting_a_volume_only_ever_deletes_this_macs_own_image_isolated_worker() {
    (|| {
        with_temp_dir(|dir| {
            let profile = installed_native_profile();
            let cache = dir.join("source.img");
            native_hfsplus_fixture(&cache, 4);
            let (_, record) =
                materialize_library_volume(&profile.id, cache.to_str().unwrap(), "Title", false)
                    .unwrap();

            let updated = forget_writable_volume(&profile.id, &record.path, true).unwrap();
            assert!(updated.writable_volumes.is_empty());
            assert!(
                !Path::new(&record.path).exists(),
                "the working copy should be gone"
            );
            // The content-addressed cache it came from is not ours to delete.
            assert!(
                cache.is_file(),
                "forgetting a title deleted the Library cache"
            );
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

/// #2503/#3451: the Virtual Memory setting lives in the manifest, defaults to Follow Mac OS
/// (absent), stores On and an explicit Off distinctly, and is carried by duplicate_profile
/// like the graphics adapter.
#[test]
fn guest_virtual_memory_three_meanings_round_trip_and_survive_duplicate() {
    crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::guest_virtual_memory_three_meanings_round_trip_and_survive_duplicate_isolated_worker",
        );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn guest_virtual_memory_three_meanings_round_trip_and_survive_duplicate_isolated_worker() {
    (|| {
        with_temp_dir(|_| {
            let profile = small_native_profile();
            assert_eq!(get_profile(&profile.id).unwrap().guest_virtual_memory, None);

            set_guest_virtual_memory(&profile.id, Some(true)).unwrap();
            assert_eq!(
                get_profile(&profile.id).unwrap().guest_virtual_memory,
                Some(true)
            );
            // A fresh read of the file, not a cached struct, carries it.
            let on_disk = fs::read_to_string(manifest_path()).unwrap();
            assert!(on_disk.contains("\"guest_virtual_memory\": true"));

            let copy = duplicate_profile(&profile.id, "Copy of Small Native Mac").unwrap();
            assert_eq!(copy.guest_virtual_memory, Some(true));
            assert_eq!(
                get_profile(&copy.id).unwrap().guest_virtual_memory,
                Some(true)
            );

            // #3451: an explicit Off is Some(false) on disk, distinct from Follow Mac OS.
            set_guest_virtual_memory(&profile.id, Some(false)).unwrap();
            assert_eq!(
                get_profile(&profile.id).unwrap().guest_virtual_memory,
                Some(false)
            );
            assert!(fs::read_to_string(manifest_path())
                .unwrap()
                .contains("\"guest_virtual_memory\": false"));
            assert_eq!(
                get_profile(&copy.id).unwrap().guest_virtual_memory,
                Some(true)
            );
            let off_copy = duplicate_profile(&profile.id, "Off copy").unwrap();
            assert_eq!(
                get_profile(&off_copy.id).unwrap().guest_virtual_memory,
                Some(false)
            );

            // Follow Mac OS returns the entry to absence, the pre-#3451 form.
            set_guest_virtual_memory(&profile.id, None).unwrap();
            assert_eq!(get_profile(&profile.id).unwrap().guest_virtual_memory, None);

            // Old World Macs cannot be switched On; Off and Follow stay harmless and store absence.
            let old_world = create_profile(&sample_request()).unwrap();
            assert!(set_guest_virtual_memory(&old_world.id, Some(true)).is_err());
            for choice in [Some(false), None] {
                set_guest_virtual_memory(&old_world.id, choice).unwrap();
                assert_eq!(
                    get_profile(&old_world.id).unwrap().guest_virtual_memory,
                    None
                );
            }
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn newclassic_256mb_rejects_guest_virtual_memory_on_and_allows_recovery() {
    crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::newclassic_256mb_rejects_guest_virtual_memory_on_and_allows_recovery_isolated_worker",
        );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn newclassic_256mb_rejects_guest_virtual_memory_on_and_allows_recovery_isolated_worker() {
    (|| {
        with_temp_dir(|_| {
            let profile = installed_native_profile();
            assert_eq!(profile.ram_mb, 256);
            set_system_architecture(&profile.id, Some("newclassic".into())).unwrap();

            let err = set_guest_virtual_memory(&profile.id, Some(true)).unwrap_err();
            assert!(err.contains("New Classic does not support"), "{err}");
            assert_eq!(get_profile(&profile.id).unwrap().guest_virtual_memory, None);

            set_guest_virtual_memory(&profile.id, Some(false)).unwrap();
            assert_eq!(
                get_profile(&profile.id).unwrap().guest_virtual_memory,
                Some(false)
            );
            set_guest_virtual_memory(&profile.id, None).unwrap();
            assert_eq!(get_profile(&profile.id).unwrap().guest_virtual_memory, None);

            // A pre-fix manifest carrying guest_virtual_memory = true on 256 MB New Classic
            // still lets the user recover to Off or Follow Mac OS.
            update_metadata(&profile.id, |vm| vm.guest_virtual_memory = Some(true)).unwrap();
            set_guest_virtual_memory(&profile.id, Some(false)).unwrap();
            assert_eq!(
                get_profile(&profile.id).unwrap().guest_virtual_memory,
                Some(false)
            );
            update_metadata(&profile.id, |vm| vm.guest_virtual_memory = Some(true)).unwrap();
            set_guest_virtual_memory(&profile.id, None).unwrap();
            assert_eq!(get_profile(&profile.id).unwrap().guest_virtual_memory, None);
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn system_architecture_defaults_coherent_round_trips_reaches_prefs_and_survives_duplicate() {
    crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::system_architecture_defaults_coherent_round_trips_reaches_prefs_and_survives_duplicate_isolated_worker",
        );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn system_architecture_defaults_coherent_round_trips_reaches_prefs_and_survives_duplicate_isolated_worker(
) {
    (|| {
        with_temp_dir(|_| {
            let profile = small_native_profile();
            assert_eq!(get_profile(&profile.id).unwrap().system_architecture, None);
            let prefs_path = vm_dir_for(&profile.id).join("prefs");
            let prefs_architecture = || {
                enforce_newworld_prefs_file(&profile.id).unwrap();
                crate::prefs::load_prefs(&prefs_path)
                    .unwrap()
                    .get("architecture")
                    .map(str::to_string)
            };
            assert_eq!(
                prefs_architecture(),
                None,
                "an existing Mac writes no architecture line"
            );

            // Retired Routed Memory writes are refused (#2871 Phase C), while a legacy saved
            // "routed" manifest migrates on read to Coherent Memory and strips any stale pref.
            assert!(set_system_architecture(&profile.id, Some("routed".into())).is_err());
            update_metadata(&profile.id, |vm| {
                vm.system_architecture = Some("routed".into())
            })
            .unwrap();
            assert_eq!(
                prefs_architecture(),
                None,
                "legacy routed migrates on read to coherent"
            );
            assert!(
                is_newworld_profile_owned_pref("architecture"),
                "the prefs editor cannot fork it"
            );

            set_system_architecture(&profile.id, None).unwrap();
            assert_eq!(get_profile(&profile.id).unwrap().system_architecture, None);
            assert_eq!(
                prefs_architecture(),
                None,
                "Coherent removes the line again"
            );

            // The fixture is still provisional (not installed), so New Classic is refused with
            // the Settings wording; Old World Macs cannot carry any architecture.
            let refused =
                set_system_architecture(&profile.id, Some("newclassic".into())).unwrap_err();
            assert!(refused.contains("Finish installing"), "{refused}");
            update_metadata(&profile.id, |vm| {
                vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.into())
            })
            .unwrap();
            set_system_architecture(&profile.id, Some("newclassic".into())).unwrap();
            assert!(fs::read_to_string(manifest_path())
                .unwrap()
                .contains("\"system_architecture\": \"newclassic\""));
            assert_eq!(prefs_architecture().as_deref(), Some("newclassic"));
            let copy = duplicate_profile(&profile.id, "Copy of Small Native Mac").unwrap();
            assert_eq!(
                get_profile(&copy.id)
                    .unwrap()
                    .system_architecture
                    .as_deref(),
                Some("newclassic")
            );

            let old_world = create_profile(&sample_request()).unwrap();
            assert_eq!(old_world.machine_type, None);
            assert!(set_system_architecture(&old_world.id, Some("newclassic".into())).is_err());
            set_system_architecture(&old_world.id, None).unwrap();

            // Per-Mac Machine type: new NewWorld Macs default to `auto`; legacy None stays
            // Desktop; explicit setting updates and copies on duplicate; OldWorld refuses.
            let ext_iso = vm_library_dir().with_file_name("external-machine-type-test.iso");
            fs::write(&ext_iso, vec![0u8; 4096]).unwrap();
            let mut nw_req = sample_request();
            nw_req.machine_target = "newworld".to_string();
            nw_req.disk_mode = "existing".to_string();
            nw_req.disk_path = ext_iso.to_string_lossy().into_owned();
            let new_nw = create_profile(&nw_req).unwrap();
            let _ = fs::remove_file(&ext_iso);
            assert_eq!(new_nw.machine_type.as_deref(), Some("auto"));
            set_machine_type(&new_nw.id, Some("laptop".into())).unwrap();
            assert_eq!(
                get_profile(&new_nw.id).unwrap().machine_type.as_deref(),
                Some("laptop")
            );
            let nw_copy = duplicate_profile(&new_nw.id, "Copy of NewWorld").unwrap();
            assert_eq!(
                get_profile(&nw_copy.id).unwrap().machine_type.as_deref(),
                Some("laptop")
            );
            assert!(set_machine_type(&old_world.id, Some("laptop".into())).is_err());
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn memory_mode_setters_cannot_commit_during_a_ram_transition() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::memory_mode_setters_cannot_commit_during_a_ram_transition_isolated_worker",
    );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn memory_mode_setters_cannot_commit_during_a_ram_transition_isolated_worker() {
    (|| {
        use std::sync::{Arc, Barrier};
        for ram in [64, 128, 512] {
            with_temp_dir(|_| {
                let mut profile = installed_native_profile();
                profile.media_rom = native_nvram_request().media_rom;
                save_test_manifest(&[profile.clone()]).unwrap();
                // Pause the RAM owner before its write. Direct/CLI setters must
                // refuse custody instead of reading a 256 MB snapshot and later
                // committing it over the owner's restricted RAM transition.
                let reservation = lock_storage(&profile.id).unwrap();
                let barrier = Arc::new(Barrier::new(2));
                let other_barrier = Arc::clone(&barrier);
                let id = profile.id.clone();
                let worker = std::thread::spawn(move || {
                    other_barrier.wait();
                    (
                        set_guest_virtual_memory(&id, Some(true)),
                        set_system_architecture(&id, Some("newclassic".into())),
                    )
                });
                barrier.wait();
                let (vm, arch) = worker.join().unwrap();
                assert!(
                    vm.is_err() && arch.is_err(),
                    "setters bypassed active RAM custody"
                );
                update_metadata(&profile.id, |p| p.ram_mb = ram).unwrap();
                drop(reservation);
                assert!(set_system_architecture(&profile.id, Some("newclassic".into())).is_err());
                if ram == 64 {
                    // #3379/#3451: 64 MB refuses an explicit On, but admits Off and Follow Mac OS
                    // (the emulator resolves Follow to hybrid at 64 MB).
                    assert!(set_guest_virtual_memory(&profile.id, Some(true)).is_err());
                    assert!(set_guest_virtual_memory(&profile.id, Some(false)).is_ok());
                    assert_eq!(
                        get_profile(&profile.id).unwrap().guest_virtual_memory,
                        Some(false)
                    );
                    assert!(set_guest_virtual_memory(&profile.id, None).is_ok());
                    let saved = get_profile(&profile.id).unwrap();
                    assert_eq!(saved.ram_mb, ram);
                    assert_eq!(saved.guest_virtual_memory, None);
                    assert_eq!(saved.system_architecture, None);
                } else {
                    // #2871 Phase B/C: 128 and 512 MB admit Virtual Memory on under Coherent Memory,
                    // while New Classic remains restricted to 256 MB and Routed writes are refused.
                    assert!(set_guest_virtual_memory(&profile.id, Some(true)).is_ok());
                    assert!(
                        set_system_architecture(&profile.id, Some("newclassic".into())).is_err()
                    );
                    assert!(set_system_architecture(&profile.id, Some("routed".into())).is_err());
                    let saved = get_profile(&profile.id).unwrap();
                    assert_eq!(saved.ram_mb, ram);
                    assert_eq!(saved.guest_virtual_memory, Some(true));
                    assert_eq!(saved.system_architecture, None);
                }
            });
        }
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn newclassic_snapshot_is_recorded_reverted_deleted_and_not_duplicated() {
    crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::newclassic_snapshot_is_recorded_reverted_deleted_and_not_duplicated_isolated_worker",
        );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn newclassic_snapshot_is_recorded_reverted_deleted_and_not_duplicated_isolated_worker() {
    (|| {
        with_temp_dir(|_| {
            let mut profile = small_native_profile();
            update_metadata(&profile.id, |vm| {
                vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.into())
            })
            .unwrap();
            profile = get_profile(&profile.id).unwrap();
            let disk = PathBuf::from(profile.system_disk.clone().unwrap());
            let snapshot = crate::newclassic_snapshot::snapshot_path(&vm_dir_for(&profile.id));
            fs::write(&disk, b"before New Classic").unwrap();

            // The real launch primitive (clonefile) on macOS; the Linux CI runner has no
            // clonefile, so it exercises the same bookkeeping with a plain copy.
            #[cfg(target_os = "macos")]
            let take = |p: &VmProfile| take_newclassic_snapshot(p);
            #[cfg(not(target_os = "macos"))]
            let take =
                |p: &VmProfile| take_newclassic_snapshot_with(p, |s, d| fs::copy(s, d).map(|_| ()));
            take(&profile).unwrap();
            let record = get_profile(&profile.id)
                .unwrap()
                .newclassic_snapshot
                .expect("recorded");
            assert!(!record.taken_at.is_empty());
            assert!(fs::read_to_string(manifest_path())
                .unwrap()
                .contains("\"newclassic_snapshot\""));
            fs::write(&disk, b"New Classic wrote this").unwrap();

            // Duplicate copies neither the file nor the record.
            let copy = duplicate_profile(&profile.id, "Copy of Small Native Mac").unwrap();
            assert_eq!(get_profile(&copy.id).unwrap().newclassic_snapshot, None);
            assert!(!crate::newclassic_snapshot::exists(&vm_dir_for(&copy.id)));

            // A refused clone keeps the earlier snapshot and its record, and says why.
            let refused = take_newclassic_snapshot_with(&profile, |_, _| {
                Err(std::io::Error::new(
                    std::io::ErrorKind::Unsupported,
                    "not APFS",
                ))
            })
            .unwrap_err();
            assert!(
                refused.contains("not APFS") && refused.contains("snapshot"),
                "{refused}"
            );
            assert_eq!(fs::read(&snapshot).unwrap(), b"before New Classic");
            assert_eq!(
                get_profile(&profile.id).unwrap().newclassic_snapshot,
                Some(record)
            );

            let reverted = revert_newclassic_snapshot(&profile.id).unwrap();
            assert_eq!(reverted.newclassic_snapshot, None);
            assert_eq!(fs::read(&disk).unwrap(), b"before New Classic");
            assert_eq!(
                reverted.system_disk, profile.system_disk,
                "same disk path after revert"
            );
            assert!(revert_newclassic_snapshot(&profile.id)
                .unwrap_err()
                .contains("no snapshot"));

            take(&profile).unwrap();
            let deleted = delete_newclassic_snapshot(&profile.id).unwrap();
            assert_eq!(deleted.newclassic_snapshot, None);
            assert!(!snapshot.exists());
            assert_eq!(
                fs::read(&disk).unwrap(),
                b"before New Classic",
                "delete keeps the disk"
            );
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

fn update_volume_for_test(id: &str, change: impl FnOnce(&mut WritableVolume)) {
    let mut vms = load_manifest();
    change(&mut vms.iter_mut().find(|vm| vm.id == id).unwrap().writable_volumes[0]);
    save_test_manifest(&vms).unwrap();
}

#[test]
fn a_duplicated_mac_owns_its_own_copy_of_the_work_disk() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::a_duplicated_mac_owns_its_own_copy_of_the_work_disk_isolated_worker",
    );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn a_duplicated_mac_owns_its_own_copy_of_the_work_disk_isolated_worker() {
    (|| {
        if !native_hfs_tools_available() {
            eprintln!("skipping: native macOS HFS+ tools (hdiutil/ditto) are unavailable");
            return;
        }
        with_temp_dir(|_| {
            let profile = installed_native_profile();
            create_work_disk(&profile.id, "Work Disk", 32).unwrap();
            let original = get_profile(&profile.id).unwrap().writable_volumes[0].clone();
            let clone = duplicate_profile(&profile.id, "Copy of Small Native Mac").unwrap();
            let copied = &clone.writable_volumes[0];
            assert_eq!((clone.writable_volumes.len(), copied.label.as_str()), (1, "Work Disk"));
            assert_ne!(copied.path, original.path, "two Macs must never share one writable image");
            assert!(std::path::Path::new(&copied.path).starts_with(vm_dir_for(&clone.id)));
            assert_eq!(
                std::path::Path::new(&copied.path).file_name(),
                std::path::Path::new(&original.path).file_name(),
                "a copied snapshot finds its disk by file name",
            );
            let before = std::fs::read(&original.path).unwrap();
            std::fs::write(&copied.path, b"changed on the copy").unwrap();
            assert_eq!(std::fs::read(&original.path).unwrap(), before);

            // A session-only disk is not copied, and leaves no stray image.
            update_volume_for_test(&profile.id, |volume| volume.session_only = true);
            let second = duplicate_profile(&profile.id, "Second Copy").unwrap();
            assert!(second.writable_volumes.is_empty());
            let left = std::fs::read_dir(vm_dir_for(&second.id).join("volumes")).unwrap().count();
            assert_eq!(left, 0);
            update_volume_for_test(&profile.id, |volume| volume.session_only = false);

            // While the host holds a disk, or may hold it, there is no complete copy to make.
            let folders = || std::fs::read_dir(vm_library_dir()).unwrap().count();
            let before = folders();
            let clean = original.clone();
            let held: [(fn(&mut WritableVolume), &str); 3] = [
                (|v| v.handover_dir = Some("/host/folder".into()), "open on this computer"),
                (|v| v.retained_handover_dir = Some("/host/folder".into()), "not back on the disk"),
                (|v| v.host_ownership_uncertain = true, "did not confirm"),
            ];
            for (hold, reason) in held {
                update_volume_for_test(&profile.id, hold);
                let refusal = duplicate_profile(&profile.id, "Refused").unwrap_err();
                assert!(refusal.contains(reason), "{refusal}");
                assert_eq!(folders(), before, "a refused copy leaves no folder");
                update_volume_for_test(&profile.id, |volume| *volume = clean.clone());
            }

            // A transfer cut off by a crash leaves only this folder. Copying past it would give
            // the copy a half-written disk; an unreadable record must refuse too.
            let home = vm_dir_for(&profile.id).join("volumes/.volume-hfs-home-crashed");
            std::fs::create_dir_all(&home).unwrap();
            std::fs::write(home.join("mount.json"), b"not json").unwrap();
            duplicate_profile(&profile.id, "After Crash").unwrap_err();
            assert_eq!(folders(), before);
            std::fs::remove_dir_all(&home).unwrap();
            duplicate_profile(&profile.id, "Settled").unwrap();
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn only_the_fixture_owner_can_seed_disks_and_replace_the_manifest() {
    test_without_library_override(|| assert!(fixture_library_dir().is_err()));
    // Exercise the refusal against disposable files, even if a guard regresses.
    with_temp_dir(|dir| {
        let profile = installed_native_profile();
        let disk = PathBuf::from(profile.system_disk.unwrap());
        fs::write(&disk, b"preserve").unwrap();
        let manifest = fs::read(manifest_path()).unwrap();
        std::thread::scope(|scope| {
            scope.spawn(|| {
                assert_eq!(vm_library_dir(), dir);
                assert!(save_test_manifest(&[]).is_err());
                assert!(std::panic::catch_unwind(installed_native_profile).is_err());
                assert!(std::panic::catch_unwind(|| {
                    crate::upgrade_disc::tests::make_enhanced_mac("enhanced");
                })
                .is_err());
            });
        });
        assert!(!dir.join("enhanced").exists());
        assert_eq!(fs::read(disk).unwrap(), b"preserve");
        assert_eq!(fs::read(manifest_path()).unwrap(), manifest);
    });
}

#[test]
fn parallel_vm_fixtures_are_serialized_and_isolated() {
    use std::sync::atomic::{AtomicUsize, Ordering};
    use std::sync::Arc;

    let active = Arc::new(AtomicUsize::new(0));
    let workers: Vec<_> = (0..2)
        .map(|_| {
            let active = Arc::clone(&active);
            std::thread::spawn(move || {
                with_temp_dir(|dir| {
                    assert_eq!(active.fetch_add(1, Ordering::SeqCst), 0);
                    std::thread::yield_now();
                    save_test_manifest(&[]).unwrap();
                    assert_eq!(manifest_path(), dir.join("vms.json"));
                    assert!(dir.join("vms.json").is_file());
                    assert_eq!(active.fetch_sub(1, Ordering::SeqCst), 1);
                });
            })
        })
        .collect();

    for worker in workers {
        worker.join().unwrap();
    }
}

#[cfg(test)]
#[test]
fn test_create_profile_produces_bootable_prefs() {
    with_temp_dir(|_| {
        let profile = create_profile(&sample_request()).unwrap();

        assert!(
            profile.id.ends_with(".sheepvm"),
            "VM dir must end with .sheepvm"
        );

        let prefs_path = vm_library_dir().join(&profile.id).join("prefs");
        assert!(prefs_path.exists(), "prefs file must exist");

        let content = fs::read_to_string(&prefs_path).unwrap();
        let pf = crate::prefs::PrefsFile::parse(&content);

        assert_eq!(pf.get("rom"), Some("/Users/Shared/macemu/test.rom"));
        assert_eq!(pf.get("ramsize"), Some("256M"));
        assert_eq!(pf.get("screen"), Some("win/1024/768"));
        assert_eq!(pf.get("mousegrabscale"), Some("150"));
        assert_eq!(pf.get("noclipboard"), Some("false"));
        assert_eq!(pf.get("sheepssl"), None, "a new Mac is on Automatic");
        assert_eq!(pf.get("extfs"), Some("false"));
        assert_eq!(pf.get("dynamic_resize"), None);
        assert_eq!(pf.get("video_mode_list"), None);
        assert_eq!(
            pf.get("fastappletalk"),
            None,
            "OldWorld profiles must not inherit a NewWorld-only policy"
        );
        assert!(pf.get("ether").is_some(), "networking should be configured");
        assert!(
            !pf.get_all("disk").is_empty(),
            "at least one disk must be attached"
        );
    });
}

#[test]
fn test_create_profile_with_cd_sets_bootdriver() {
    with_temp_dir(|_| {
        let mut req = sample_request();
        req.cd_path = "/path/to/install.iso".to_string();
        req.disk_mode = "existing".to_string();
        req.disk_path = String::new();

        let profile = create_profile(&req).unwrap();
        let prefs_path = vm_library_dir().join(&profile.id).join("prefs");
        let content = fs::read_to_string(&prefs_path).unwrap();
        let pf = crate::prefs::PrefsFile::parse(&content);

        assert_eq!(pf.get("cdrom"), Some("/path/to/install.iso"));
        assert_eq!(pf.get("title"), Some("Test Mac"));
        assert_eq!(
            pf.get("bootdriver"),
            Some("-62"),
            "CD boot must set bootdriver -62"
        );
    });
}

#[test]
fn test_create_newworld_profile_uses_media_source_not_disk_pref() {
    with_temp_dir(|_| {
        let mut req = sample_request();
        req.machine_target = "newworld".to_string();
        req.os_target = "macos921".to_string();
        req.disk_mode = "existing".to_string();
        req.disk_path = "/path/to/macos-9.2.1.iso".to_string();

        let profile = create_profile(&req).unwrap();
        let prefs_path = vm_library_dir().join(&profile.id).join("prefs");
        let pf = crate::prefs::load_prefs(&prefs_path).unwrap();

        assert_eq!(profile.machine_target, "newworld");
        assert!(!profile.ati_graphics);
        assert!(!profile.r100_graphics);
        assert_eq!(profile.graphics_adapter.as_deref(), Some("sheepstation"));
        assert!(profile.graphics_choice_remembered);
        assert_eq!(profile.graphics_policy_version, 1);
        assert_eq!(profile.disk_paths, vec!["/path/to/macos-9.2.1.iso"]);
        assert_eq!(pf.get("machine"), Some("newworld"));
        assert_eq!(pf.get("rom"), Some("@asset:rom-newworld@"));
        assert_eq!(pf.get("bootdriver"), Some("-62"));
        assert_eq!(pf.get("displaycolordepth"), Some("32"));
        assert_eq!(pf.get("nogui"), Some("true"));
        assert_eq!(pf.get("nocdrom"), Some("false"));
        assert_eq!(pf.get("idlewait"), Some("true"));
        assert_eq!(pf.get("vncserver"), None);
        assert_eq!(pf.get("vncport"), None);
        assert_eq!(pf.get("mousegrabscale"), Some("150"));
        assert_eq!(pf.get("noclipboard"), Some("false"));
        assert_eq!(pf.get("sheepssl"), None, "a new Mac is on Automatic");
        assert_eq!(pf.get("extfs"), Some("false"));
        assert_eq!(pf.get("dynamic_resize"), Some("true"));
        assert_eq!(pf.get("video_mode_list"), Some("full"));
        assert_eq!(
            pf.get("fastappletalk"),
            Some("true"),
            "new NAT profiles should skip the unreachable AppleTalk-router wait"
        );
        assert!(
            pf.get_all("disk").is_empty(),
            "source media must not be attached directly"
        );
    });
}

#[test]
fn chosen_system_disk_size_is_created_and_recorded() {
    with_temp_dir(|_| {
        let sheep_cli = crate::test_support::repo_root().join("SheepShaver/tools/sheep");
        std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
        let mut req = sample_request();
        req.machine_target = "newworld".to_string();
        req.os_target = "macos922".to_string();
        req.disk_mode = "existing".to_string();
        req.disk_path = "/nonexistent/Mac OS 9.2.2.iso".to_string();
        req.target_disk_mode = "create".to_string();
        req.storage_topology.clear();

        req.system_disk_gib = Some(3);
        let error = create_profile(&req).unwrap_err();
        assert!(error.contains("not offered"), "{}", error);
        assert!(list_profiles().is_empty());

        req.system_disk_gib = Some(2);
        let profile = create_profile(&req).unwrap();
        let system = Path::new(profile.system_disk.as_deref().unwrap());
        assert_eq!(fs::metadata(system).unwrap().len(), 2 * GIB);
        assert_eq!(profile.system_disk_bytes, Some(2 * GIB));
        // The installer does not exist, so this is the blank fallback at the chosen size.
        assert_eq!(
            profile.system_disk_format.as_deref(),
            Some(SYSTEM_DISK_BLANK)
        );
    });
}

#[test]
fn default_newworld_profile_keeps_iso_and_system_disk_as_explicit_roles() {
    with_temp_dir(|_| {
        let sheep_cli = crate::test_support::repo_root().join("SheepShaver/tools/sheep");
        std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
        let mut req = sample_request();
        req.machine_target = "newworld".to_string();
        req.os_target = "macos922".to_string();
        req.disk_mode = "existing".to_string();
        req.disk_path = "/path with spaces/Mac OS 9.2.2.iso".to_string();
        req.target_disk_mode = "create".to_string();
        req.target_disk_size_gb = 200.0; // ignored: the supported product target is fixed.
                                         // The backend default, not a WebView-only override, owns this topology.
        req.storage_topology.clear();

        let profile = create_profile(&req).unwrap();
        let system = Path::new(profile.system_disk.as_deref().unwrap());
        assert_eq!(
            profile.storage_topology.as_deref(),
            Some(NEWWORLD_STORAGE_NATIVE_SEPARATE_V1)
        );
        assert_eq!(
            profile.installer_media.as_deref(),
            Some(req.disk_path.as_str())
        );
        assert_eq!(
            profile.disk_paths,
            vec![system.to_string_lossy().to_string()]
        );
        assert_eq!(
            fs::metadata(system).unwrap().len(),
            NATIVE_SYSTEM_DISK_BYTES
        );
        // #2640: this "installer" does not exist, so the pre-format attempt must fall back
        // to the blank disk rather than fail the create, and the record must say so.
        assert_eq!(
            profile.system_disk_format.as_deref(),
            Some(SYSTEM_DISK_BLANK)
        );
        assert_eq!(profile.system_disk_bytes, Some(NATIVE_SYSTEM_DISK_BYTES));
        assert_eq!(
            profile.newworld_boot_role.as_deref(),
            Some(NEWWORLD_BOOT_INSTALLER)
        );
        assert_eq!(profile.installer_partition, None);
        assert_eq!(profile.installed_partition, None);

        let pf = crate::prefs::load_prefs(&vm_dir_for(&profile.id).join("prefs")).unwrap();
        assert_eq!(pf.get("nocdrom"), Some("true"));
        assert!(pf.get("disk").is_none());
        assert!(pf.get("cdrom").is_none());

        let provisional = mark_vm_installed(&profile.id).unwrap();
        assert_eq!(
            provisional.newworld_boot_role.as_deref(),
            Some(NEWWORLD_BOOT_TARGET_PENDING)
        );
        let failed = fail_native_target_boot(&profile.id, "Target stopped before Finder").unwrap();
        assert_eq!(
            failed.newworld_boot_role.as_deref(),
            Some(NEWWORLD_BOOT_TARGET_FAILED)
        );
        assert_eq!(
            failed.newworld_boot_detail.as_deref(),
            Some("Target stopped before Finder")
        );
        let stale_confirmation = confirm_native_target_boot(&profile.id).unwrap();
        assert_eq!(
            stale_confirmation.newworld_boot_role.as_deref(),
            Some(NEWWORLD_BOOT_TARGET_FAILED)
        );
        let stale_installer_confirmation =
            confirm_native_target_boot_from_installer(&profile.id).unwrap();
        assert_eq!(
            stale_installer_confirmation.newworld_boot_role.as_deref(),
            Some(NEWWORLD_BOOT_TARGET_FAILED)
        );
        let retried = retry_native_target_boot(&profile.id).unwrap();
        assert_eq!(
            retried.newworld_boot_role.as_deref(),
            Some(NEWWORLD_BOOT_TARGET_PENDING)
        );
        let verified = confirm_native_target_boot(&profile.id).unwrap();
        assert_eq!(
            verified.newworld_boot_role.as_deref(),
            Some(NEWWORLD_BOOT_INSTALLED)
        );
        let from_installer_source = return_to_native_installer(&profile.id).unwrap();
        assert_eq!(
            from_installer_source.newworld_boot_role.as_deref(),
            Some(NEWWORLD_BOOT_INSTALLER)
        );
        let confirmed_from_installer =
            confirm_native_target_boot_from_installer(&profile.id).unwrap();
        assert_eq!(
            confirmed_from_installer.newworld_boot_role.as_deref(),
            Some(NEWWORLD_BOOT_INSTALLED)
        );
        update_metadata(&profile.id, |vm| vm.hosted_opengl = true).unwrap();
        assert!(return_to_native_installer(&profile.id)
            .unwrap_err()
            .contains("Restore Apple OpenGL"));
        assert!(set_native_installer_media(&profile.id, "/new.iso".into())
            .unwrap_err()
            .contains("Restore Apple OpenGL"));
        let unchanged = get_profile(&profile.id).unwrap();
        assert_eq!(unchanged.newworld_boot_role, verified.newworld_boot_role);
        assert_eq!(unchanged.installer_media, verified.installer_media);
        update_metadata(&profile.id, |vm| vm.hosted_opengl = false).unwrap();
        let repair = return_to_native_installer(&profile.id).unwrap();
        assert_eq!(
            repair.newworld_boot_role.as_deref(),
            Some(NEWWORLD_BOOT_INSTALLER)
        );
        std::env::remove_var("NS_SHEEP_CLI");
    });
}

#[test]
fn runtime_optical_state_accepts_both_installed_newworld_topologies_only() {
    with_temp_dir(|_| {
        let profile = small_native_profile();
        let refused =
            set_runtime_optical_media(&profile.id, Some("/external/runtime.iso".to_string()))
                .unwrap_err();
        assert!(refused.contains("verified installed NewWorld Mac"));

        update_metadata(&profile.id, |vm| {
            vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
        })
        .unwrap();
        let inserted =
            set_runtime_optical_media(&profile.id, Some("/external/runtime.iso".to_string()))
                .unwrap();
        assert_eq!(
            inserted.runtime_optical_media.as_deref(),
            Some("/external/runtime.iso")
        );
        assert_eq!(
            get_profile(&profile.id).unwrap().runtime_optical_media,
            inserted.runtime_optical_media
        );

        let ejected = set_runtime_optical_media(&profile.id, None).unwrap();
        assert!(ejected.runtime_optical_media.is_none());

        let combined = VmProfile {
            id: "combined-installed".to_string(),
            storage_topology: Some(NEWWORLD_STORAGE_LEGACY_COMBINED_V1.to_string()),
            newworld_boot_role: None,
            installer_partition: Some(6),
            installed_partition: Some(7),
            active_boot_partition: Some(7),
            system_disk: None,
            disk_paths: vec!["/managed/combined.dsk".to_string()],
            ..small_native_profile()
        };
        save_test_manifest(&[combined.clone()]).unwrap();
        let inserted =
            set_runtime_optical_media(&combined.id, Some("/external/runtime.iso".to_string()))
                .unwrap();
        assert_eq!(inserted.active_boot_partition, Some(7));
        assert_eq!(inserted.disk_paths, vec!["/managed/combined.dsk"]);
    });
}

/// #1065: both NewWorld topologies provision the shared device-1 slot; Old World retains
/// its separate CD-ROM driver and therefore remains the only topology refusal here.
#[test]
fn optical_device_topology_reason_names_the_real_class_for_each_vm() {
    with_temp_dir(|_| {
        let native = small_native_profile();
        assert!(native.optical_device_topology_reason().is_none());

        let oldworld = VmProfile {
            machine_target: "oldworld".to_string(),
            storage_topology: None,
            ..native.clone()
        };
        let oldworld_reason = oldworld.optical_device_topology_reason().unwrap();
        assert!(oldworld_reason.contains("Old World"));

        // The combined image remains device 0; its launch now provisions packet device 1.
        let combined_installed = VmProfile {
            storage_topology: None,
            installed_partition: Some(7),
            active_boot_partition: Some(7),
            newworld_boot_role: None,
            ..native.clone()
        };
        assert!(combined_installed
            .optical_device_topology_reason()
            .is_none());
        assert!(combined_installed.is_installed_newworld());

        // Native-separate but not yet installed keeps device-1-exists but is still
        // gated by the caller's own installed-role check, so the topology reason alone
        // is None here -- callers layer the role check on top (see
        // set_runtime_optical_media above).
        let native_not_installed = VmProfile {
            newworld_boot_role: Some(NEWWORLD_BOOT_INSTALLER.to_string()),
            ..native.clone()
        };
        assert!(native_not_installed
            .optical_device_topology_reason()
            .is_none());
    });
}

#[test]
fn guest_tools_seen_persists_on_profile_and_roundtrips() {
    with_temp_dir(|_| {
        let profile = small_native_profile();
        assert_eq!(profile.guest_tools_seen, None);
        let seen = crate::guest_tools::SeenGuestTools {
            disc_version: 2,
            components: std::collections::BTreeMap::from([(
                "secure-web-certificate".to_string(),
                1,
            )]),
        };
        let updated = set_guest_tools_seen(&profile.id, seen.clone()).unwrap();
        assert_eq!(updated.guest_tools_seen.as_ref(), Some(&seen));
        assert_eq!(
            get_profile(&profile.id).unwrap().guest_tools_seen,
            Some(seen.clone())
        );
        assert!(set_guest_tools_seen("missing.sheepvm", seen).is_err());
    });
}

#[test]
fn guest_tools_installed_persists_backward_compatibly_on_profile() {
    with_temp_dir(|_| {
        let profile = small_native_profile();
        assert_eq!(profile.guest_tools_installed, None);
        let json = serde_json::to_value(&profile).unwrap();
        assert!(json.get("guest_tools_installed").is_none());

        let after_cert = record_guest_tools_installed(&profile.id, 0, true, false).unwrap();
        let expected_cert = crate::guest_tools::InstalledGuestTools {
            disc_version: None,
            cert_installed: true,
            tz_installed: false,
        };
        assert_eq!(
            after_cert.guest_tools_installed.as_ref(),
            Some(&expected_cert)
        );

        let after_wizard = record_guest_tools_installed(&profile.id, 7, false, true).unwrap();
        let expected_full = crate::guest_tools::InstalledGuestTools {
            disc_version: Some(7),
            cert_installed: true,
            tz_installed: true,
        };
        assert_eq!(
            after_wizard.guest_tools_installed.as_ref(),
            Some(&expected_full)
        );
        assert_eq!(
            get_profile(&profile.id).unwrap().guest_tools_installed,
            Some(expected_full)
        );
        assert!(record_guest_tools_installed("missing.sheepvm", 7, true, true).is_err());
    });
}

#[test]
fn guest_tools_prompt_dismissed_persists_on_profile_and_roundtrips() {
    with_temp_dir(|_| {
        let profile = small_native_profile();
        assert!(!profile.guest_tools_prompt_dismissed);
        let dismissed = set_guest_tools_prompt_dismissed(&profile.id, true).unwrap();
        assert!(dismissed.guest_tools_prompt_dismissed);
        assert!(
            get_profile(&profile.id)
                .unwrap()
                .guest_tools_prompt_dismissed
        );
        let cleared = set_guest_tools_prompt_dismissed(&profile.id, false).unwrap();
        assert!(!cleared.guest_tools_prompt_dismissed);
        assert!(
            !get_profile(&profile.id)
                .unwrap()
                .guest_tools_prompt_dismissed
        );
        assert!(set_guest_tools_prompt_dismissed("missing.sheepvm", true).is_err());
    });
}

#[cfg(test)]
#[test]
fn managed_exchange_disk_is_bundle_owned_reusable_and_excludes_optical() {
    with_temp_dir(|dir| {
        let sheep_cli = crate::test_support::repo_root().join("SheepShaver/tools/sheep");
        std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
        let profile = small_native_profile();
        update_metadata(&profile.id, |vm| {
            vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
        })
        .unwrap();
        let source = writable_ata_fixture(dir, "NewSheep Exchange");
        let managed = vm_dir_for(&profile.id).join("exchange.dsk");
        fs::copy(source, &managed).unwrap();

        let attached = set_managed_exchange_disk(&profile.id, Some(managed.clone())).unwrap();
        assert_eq!(
            attached.exchange_disk.as_deref().map(Path::new),
            Some(managed.as_path())
        );
        let optical_error =
            set_runtime_optical_media(&profile.id, Some("/external/runtime.iso".to_string()))
                .unwrap_err();
        // The FACT -- the removable disk holds the drive and must be disconnected -- not
        // one phrasing of it. Pinning "device 1" here failed when that jargon was taken
        // out of user-facing copy, on a change that altered no behaviour.
        assert!(optical_error.contains("removable disk"));
        assert!(optical_error.contains("Disconnect it"));

        let detached = set_managed_exchange_disk(&profile.id, None).unwrap();
        assert!(detached.exchange_disk.is_none());
        assert!(
            managed.is_file(),
            "disconnect must retain the VM-owned disk"
        );
        let plan = exchange_disk_plan(&profile.id).unwrap();
        assert_eq!(plan.volume, "NewSheep Exchange");
        assert!(plan.can_complete_safely);
        let reattached = create_managed_exchange_disk(&profile.id).unwrap();
        assert_eq!(
            reattached.exchange_disk.as_deref().map(Path::new),
            Some(managed.as_path())
        );
    });
}

/// `copy_or_clone`'s message when a full copy needs confirmation differs by platform:
/// macOS attempts a `clonefile` and reports why that failed; elsewhere there is no
/// clone to attempt, so the message says so directly (#1326). Same underlying
/// behavior (a full copy needs explicit confirmation), platform-appropriate wording.
fn assert_full_copy_confirmation_required(msg: &str) {
    #[cfg(target_os = "macos")]
    assert!(
        msg.contains("full-copy capacity plan"),
        "unexpected message: {msg}"
    );
    #[cfg(not(target_os = "macos"))]
    assert!(
        msg.contains("requires confirmation for a full disk copy"),
        "unexpected message: {msg}"
    );
}

#[test]
fn imported_removable_disk_is_verified_owned_and_reconnectable() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::imported_removable_disk_is_verified_owned_and_reconnectable_isolated_worker",
    );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn imported_removable_disk_is_verified_owned_and_reconnectable_isolated_worker() {
    (|| {
        with_temp_dir(|root| {
            let sheep_cli =
                crate::test_support::repo_root().join("SheepShaver/tools/sheep");
            std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
            let source_dir = root.join("outside-source");
            fs::create_dir(&source_dir).unwrap();
            let source = writable_ata_fixture(&source_dir, "Portable Work");
            let source_sha = disk_sha256(&source).unwrap();
            let mut source_permissions = fs::metadata(&source).unwrap().permissions();
            source_permissions.set_mode(0o444);
            fs::set_permissions(&source, source_permissions).unwrap();
            let profile = small_native_profile();
            update_metadata(&profile.id, |vm| {
                vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
            })
            .unwrap();

            let plan = removable_disk_import_plan(&profile.id, source.to_str().unwrap()).unwrap();
            assert_eq!(plan.volume, "Portable Work");
            *TEST_FORCE_CLONE_ERROR.lock().unwrap() = true;
            let confirmation_error =
                import_removable_disk_image(&profile.id, source.to_str().unwrap(), false)
                    .unwrap_err();
            assert_full_copy_confirmation_required(&confirmation_error);
            assert!(!vm_dir_for(&profile.id)
                .join(".removable.dsk.importing")
                .exists());
            let attached =
                import_removable_disk_image(&profile.id, source.to_str().unwrap(), true).unwrap();
            *TEST_FORCE_CLONE_ERROR.lock().unwrap() = false;
            let managed = PathBuf::from(attached.exchange_disk.as_ref().unwrap());
            assert_eq!(managed, vm_dir_for(&profile.id).join("removable.dsk"));
            assert_ne!(
                managed.canonicalize().unwrap(),
                source.canonicalize().unwrap()
            );
            assert_eq!(disk_sha256(&managed).unwrap(), source_sha);
            assert_eq!(disk_sha256(&source).unwrap(), source_sha);
            assert_eq!(
                fs::metadata(&source).unwrap().permissions().mode() & 0o777,
                0o444
            );
            assert_ne!(
                fs::metadata(&managed).unwrap().permissions().mode() & 0o200,
                0
            );
            OpenOptions::new()
                .read(true)
                .write(true)
                .open(&managed)
                .unwrap();
            assert_eq!(
                attached.exchange_disk_kind.as_deref(),
                Some(REMOVABLE_KIND_IMPORTED)
            );
            assert_eq!(
                attached
                    .exchange_disk_import
                    .as_ref()
                    .unwrap()
                    .source_sha256,
                source_sha
            );
            assert!(import_exchange_file(&profile.id, &root.join("host.txt"))
                .unwrap_err()
                .contains("only for the generated Exchange Disk"));
            assert!(set_runtime_optical_media(
                &profile.id,
                Some("/external/runtime.iso".to_string())
            )
            .unwrap_err()
            .contains("removable disk"));

            let detached = set_managed_exchange_disk(&profile.id, None).unwrap();
            assert!(detached.exchange_disk.is_none());
            assert_eq!(
                detached.exchange_disk_kind.as_deref(),
                Some(REMOVABLE_KIND_IMPORTED)
            );
            assert!(managed.is_file());
            let reattached = reconnect_imported_removable_disk(&profile.id).unwrap();
            assert_eq!(
                reattached.exchange_disk.as_deref().map(Path::new),
                Some(managed.as_path())
            );

            assert!(reconnect_imported_removable_disk(&profile.id).is_ok());
            update_metadata(&profile.id, |vm| {
                vm.exchange_disk_kind = Some(REMOVABLE_KIND_EXCHANGE.to_string());
                vm.exchange_disk_import = None;
            })
            .unwrap();
            assert!(reconnect_imported_removable_disk(&profile.id)
                .unwrap_err()
                .contains("no retained imported removable disk"));
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn interrupted_removable_manifest_commit_recovers_verified_media() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::interrupted_removable_manifest_commit_recovers_verified_media_isolated_worker",
    );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn interrupted_removable_manifest_commit_recovers_verified_media_isolated_worker() {
    (|| {
        with_temp_dir(|root| {
            let sheep_cli =
                crate::test_support::repo_root().join("SheepShaver/tools/sheep");
            std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
            let source_dir = root.join("outside-source");
            fs::create_dir(&source_dir).unwrap();
            let source = writable_ata_fixture(&source_dir, "Portable Work");
            let profile = small_native_profile();
            update_metadata(&profile.id, |vm| {
                vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
            })
            .unwrap();

            *TEST_MANIFEST_SAVE_ERROR.lock().unwrap() = true;
            let error = import_removable_disk_image(&profile.id, source.to_str().unwrap(), true)
                .unwrap_err();
            *TEST_MANIFEST_SAVE_ERROR.lock().unwrap() = false;
            assert!(error.contains("retained for automatic recovery"));
            assert!(vm_dir_for(&profile.id).join("removable.dsk").is_file());
            assert!(pending_removable_import_path(&profile.id).is_file());

            let recovered = reconnect_imported_removable_disk(&profile.id).unwrap();
            let expected = vm_dir_for(&profile.id).join("removable.dsk");
            assert_eq!(
                recovered.exchange_disk_kind.as_deref(),
                Some(REMOVABLE_KIND_IMPORTED)
            );
            assert!(recovered.exchange_disk_import.is_some());
            assert_eq!(
                recovered.exchange_disk.as_deref().map(Path::new),
                Some(expected.as_path()),
            );
            assert!(!pending_removable_import_path(&profile.id).exists());
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn interrupted_removable_publication_and_directory_sync_failures_are_recoverable() {
    crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::interrupted_removable_publication_and_directory_sync_failures_are_recoverable_isolated_worker",
        );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn interrupted_removable_publication_and_directory_sync_failures_are_recoverable_isolated_worker() {
    (|| {
        with_temp_dir(|root| {
            let sheep_cli =
                crate::test_support::repo_root().join("SheepShaver/tools/sheep");
            std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
            let source_dir = root.join("outside-source");
            fs::create_dir(&source_dir).unwrap();
            let source = writable_ata_fixture(&source_dir, "Portable Work");
            let profile = small_native_profile();
            update_metadata(&profile.id, |vm| {
                vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
            })
            .unwrap();

            *TEST_STOP_AFTER_REMOVABLE_SIDECAR.lock().unwrap() = true;
            let error = import_removable_disk_image(&profile.id, source.to_str().unwrap(), true)
                .unwrap_err();
            *TEST_STOP_AFTER_REMOVABLE_SIDECAR.lock().unwrap() = false;
            assert!(error.contains("after removable-import recovery publication"));
            assert!(vm_dir_for(&profile.id)
                .join(".removable.dsk.importing")
                .is_file());
            let recovered = reconnect_imported_removable_disk(&profile.id).unwrap();
            assert_eq!(
                recovered.exchange_disk_kind.as_deref(),
                Some(REMOVABLE_KIND_IMPORTED)
            );

            set_managed_exchange_disk(&profile.id, None).unwrap();
            let managed = vm_dir_for(&profile.id).join("removable.dsk");
            let provenance = get_profile(&profile.id)
                .unwrap()
                .exchange_disk_import
                .unwrap();
            let mut file = OpenOptions::new()
                .read(true)
                .write(true)
                .open(&managed)
                .unwrap();
            file.seek(SeekFrom::End(-1)).unwrap();
            let mut last = [0u8; 1];
            file.read_exact(&mut last).unwrap();
            file.seek(SeekFrom::End(-1)).unwrap();
            file.write_all(&[last[0] ^ 1]).unwrap();
            drop(file);
            write_pending_removable_import(&profile.id, &provenance).unwrap();
            let guest_modified_sha = disk_sha256(&managed).unwrap();
            assert_ne!(guest_modified_sha, provenance.source_sha256);
            let reconnected = reconnect_imported_removable_disk(&profile.id).unwrap();
            assert!(reconnected.exchange_disk.is_some());
            assert_eq!(disk_sha256(&managed).unwrap(), guest_modified_sha);
        });

        with_temp_dir(|root| {
            let sheep_cli =
                crate::test_support::repo_root().join("SheepShaver/tools/sheep");
            std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
            let source_dir = root.join("outside-source");
            fs::create_dir(&source_dir).unwrap();
            let source = writable_ata_fixture(&source_dir, "Portable Work");
            let profile = small_native_profile();
            update_metadata(&profile.id, |vm| {
                vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
            })
            .unwrap();

            *TEST_DIRECTORY_SYNC_CALL.lock().unwrap() = (0, Some(1));
            let first_error =
                import_removable_disk_image(&profile.id, source.to_str().unwrap(), true)
                    .unwrap_err();
            assert!(
                first_error
                    .contains("directory sync failure after removable-import recovery state"),
                "{}",
                first_error
            );
            assert!(!vm_dir_for(&profile.id).join("removable.dsk").exists());

            *TEST_DIRECTORY_SYNC_CALL.lock().unwrap() = (0, Some(2));
            let second_error =
                import_removable_disk_image(&profile.id, source.to_str().unwrap(), true)
                    .unwrap_err();
            assert!(
                second_error
                    .contains("directory sync failure after managed removable disk publication"),
                "{}",
                second_error
            );
            *TEST_DIRECTORY_SYNC_CALL.lock().unwrap() = (0, None);
            let recovered = reconnect_imported_removable_disk(&profile.id).unwrap();
            assert_eq!(
                recovered.exchange_disk_kind.as_deref(),
                Some(REMOVABLE_KIND_IMPORTED)
            );
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn removable_import_refuses_bundle_sources_and_existing_device_one_media() {
    crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::removable_import_refuses_bundle_sources_and_existing_device_one_media_isolated_worker",
        );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn removable_import_refuses_bundle_sources_and_existing_device_one_media_isolated_worker() {
    (|| {
        with_temp_dir(|root| {
            let sheep_cli =
                crate::test_support::repo_root().join("SheepShaver/tools/sheep");
            std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
            let source_dir = root.join("outside-source");
            fs::create_dir(&source_dir).unwrap();
            let source = writable_ata_fixture(&source_dir, "Portable Work");
            let profile = small_native_profile();
            update_metadata(&profile.id, |vm| {
                vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
            })
            .unwrap();

            let inside = vm_dir_for(&profile.id).join("inside.dsk");
            fs::copy(&source, &inside).unwrap();
            assert!(
                removable_disk_import_plan(&profile.id, inside.to_str().unwrap())
                    .unwrap_err()
                    .contains("outside this Mac's managed bundle")
            );
            fs::remove_file(&inside).unwrap();
            set_runtime_optical_media(&profile.id, Some("/external/runtime.iso".to_string()))
                .unwrap();
            assert!(
                removable_disk_import_plan(&profile.id, source.to_str().unwrap())
                    .unwrap_err()
                    .contains("current device-1 media")
            );
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn managed_exchange_host_access_fails_closed_while_storage_is_owned() {
    with_temp_dir(|dir| {
        let sheep_cli = crate::test_support::repo_root().join("SheepShaver/tools/sheep");
        std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
        let profile = small_native_profile();
        update_metadata(&profile.id, |vm| {
            vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
        })
        .unwrap();
        let source = writable_ata_fixture(dir, "NewSheep Exchange");
        let managed = vm_dir_for(&profile.id).join("exchange.dsk");
        fs::copy(source, &managed).unwrap();
        set_managed_exchange_disk(&profile.id, Some(managed)).unwrap();

        let owner = lock_storage(&profile.id).unwrap();
        let host_source = dir.join("locked.txt");
        fs::write(&host_source, b"must not enter a guest-owned disk").unwrap();
        let error = import_exchange_file(&profile.id, &host_source).unwrap_err();
        assert!(error.contains("storage transition"));
        drop(owner);
    });
}

#[cfg(target_os = "macos")]
#[test]
fn exchange_identity_distinguishes_forks_and_finder_codes() {
    with_temp_dir(|dir| {
        let make = |name: &str, data: &[u8], resource: &[u8], codes: &[u8; 8], flags: u8| {
            let path = dir.join(name);
            let mut finder_info = [0; 32];
            finder_info[..8].copy_from_slice(codes);
            finder_info[8] = flags;
            crate::volumes::write_native_mac_file(
                &path,
                &crate::volumes::MacFile {
                    data: data.to_vec(),
                    resource: resource.to_vec(),
                    finder_info,
                },
            )
            .unwrap();
            exchange_file_identity(&path).unwrap()
        };
        let plain = make("plain", b"", b"", b"APPLTEST", 0);
        let app = make("app", b"", b"1234", b"APPLTEST", 0);
        assert_ne!(plain, app);
        assert_ne!(app, make("changed", b"", b"1235", b"APPLTEST", 0));
        assert_ne!(app, make("data", b"x", b"1234", b"APPLTEST", 0));
        assert_ne!(app, make("type", b"", b"1234", b"TEXTTEST", 0));
        assert_ne!(app, make("creator", b"", b"1234", b"APPLMACS", 0));
        assert_eq!(app, make("flags", b"", b"1234", b"APPLTEST", 4));
    });
}

#[cfg(target_os = "macos")]
#[test]
fn exchange_transfer_stages_import_and_atomically_exports_exact_bytes() {
    crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::exchange_transfer_stages_import_and_atomically_exports_exact_bytes_isolated_worker",
        );
}
#[cfg(target_os = "macos")]
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn exchange_transfer_stages_import_and_atomically_exports_exact_bytes_isolated_worker() {
    (|| {
        with_temp_dir(|dir| {
            if crate::volumes::require_host_hfs_tools().is_err()
                || !Path::new("/usr/bin/ditto").is_file()
            {
                eprintln!("skipping: native macOS HFS+ tools (hdiutil/ditto) are unavailable");
                return;
            }
            // Strip Homebrew directories so hfsutils (hformat/hmount/hcopy/humount) cannot be resolved via PATH.
            std::env::set_var("PATH", path_without_hfsutils(dir));
            let source_disk = formatted_exchange_fixture(dir)
                .expect("formatted HFS+ exchange fixture must succeed without hfsutils");
            let sheep_cli =
                crate::test_support::repo_root().join("SheepShaver/tools/sheep");
            std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
            let profile = small_native_profile();
            update_metadata(&profile.id, |vm| {
                vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
            })
            .unwrap();
            let managed = vm_dir_for(&profile.id).join("exchange.dsk");
            fs::copy(source_disk, &managed).unwrap();
            set_managed_exchange_disk(&profile.id, Some(managed.clone())).unwrap();
            fs::write(
                vm_dir_for(&profile.id).join(".exchange.dsk.importing"),
                b"stale",
            )
            .unwrap();

            let host_source = dir.join("host-seed.txt");
            fs::write(&host_source, b"managed exchange exact-byte proof\n").unwrap();
            let imported = import_exchange_file(&profile.id, &host_source).unwrap();
            assert_eq!(imported.bytes, fs::metadata(&host_source).unwrap().len());
            assert_eq!(imported.sha256, disk_sha256(&host_source).unwrap());
            assert!(!vm_dir_for(&profile.id)
                .join(".exchange.dsk.importing")
                .exists());

            let export_dir = dir.join("exports");
            fs::create_dir(&export_dir).unwrap();
            let exported = export_exchange_file(&profile.id, "host-seed.txt", &export_dir).unwrap();
            let output = export_dir.join("host-seed.txt");
            assert_eq!(exported.sha256, imported.sha256);
            assert_eq!(fs::read(output).unwrap(), fs::read(&host_source).unwrap());

            let before_failed_import = disk_sha256(&managed).unwrap();
            // Simulate a copy helper reporting success after changing only resource bytes.
            // Neither the data hash nor either fork length can catch this.
            let application = dir.join("ResourceOnly");
            let mut finder_info = [0; 32];
            finder_info[..8].copy_from_slice(b"APPLTEST");
            crate::volumes::write_native_mac_file(
                &application,
                &crate::volumes::MacFile {
                    data: vec![],
                    resource: b"CODE1234".to_vec(),
                    finder_info,
                },
            )
            .unwrap();
            let failed =
                import_exchange_with_copy(&profile.id, &application, |ditto, src, dst, action| {
                    ditto_copy_file(ditto, src, dst, action)?;
                    fs::write(dst.join("..namedfork/rsrc"), b"CODE1235").unwrap();
                    Ok(())
                });
            assert!(failed.unwrap_err().contains("verification"));
            assert_eq!(disk_sha256(&managed).unwrap(), before_failed_import);
            assert!(!vm_dir_for(&profile.id)
                .join(".exchange.dsk.importing")
                .exists());

            let unsupported = dir.join("this-name-is-more-than-thirty-one.txt");
            fs::write(&unsupported, b"must not reach staging").unwrap();
            assert!(import_exchange_file(&profile.id, &unsupported).is_err());
            assert_eq!(disk_sha256(&managed).unwrap(), before_failed_import);

            import_exchange_file(&profile.id, &application).unwrap();
            export_exchange_file(&profile.id, "ResourceOnly", &export_dir).unwrap();
            let back = export_dir.join("ResourceOnly");
            assert_eq!(fs::metadata(&back).unwrap().len(), 0);
            assert_eq!(
                fs::read(back.join("..namedfork/rsrc")).unwrap(),
                b"CODE1234"
            );
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

/// Run `check` with a Mac that has a connected, formatted Exchange Disk. Passes the scratch folder,
/// the Mac's id, the disk, and the hidden name that earlier versions gave the disk mid-import.
#[cfg(target_os = "macos")]
fn with_exchange_fixture(check: impl FnOnce(&Path, &str, &Path, &Path)) {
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
        let sheep_cli = crate::test_support::repo_root().join("SheepShaver/tools/sheep");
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
        check(dir, &profile.id, &managed, &vm_dir.join(".exchange.dsk.previous"));
    });
}

#[cfg(target_os = "macos")]
#[test]
fn exchange_import_recovers_a_disk_stranded_by_an_interrupted_import() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::exchange_import_recovers_a_disk_stranded_by_an_interrupted_import_isolated_worker",
    );
}
/// Earlier versions renamed `exchange.dsk` to `.exchange.dsk.previous` before moving the new image
/// into place. Stopping between the two left the only copy under the hidden name.
#[cfg(target_os = "macos")]
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn exchange_import_recovers_a_disk_stranded_by_an_interrupted_import_isolated_worker() {
    with_exchange_fixture(|dir, id, managed, previous| {
        let first = dir.join("first.txt");
        fs::write(&first, b"the only copy\n").unwrap();
        import_exchange_file(id, &first).unwrap();
        assert!(!previous.exists());

        fs::rename(managed, previous).unwrap();
        let second = dir.join("second.txt");
        fs::write(&second, b"imported after the interruption\n").unwrap();
        import_exchange_file(id, &second).unwrap();
        assert!(!previous.exists());

        let exports = dir.join("exports");
        fs::create_dir(&exports).unwrap();
        export_exchange_file(id, "first.txt", &exports).unwrap();
        assert_eq!(fs::read(exports.join("first.txt")).unwrap(), b"the only copy\n");
    });
    crate::manifest_store::test_fork_control_complete();
}

#[cfg(target_os = "macos")]
#[test]
fn exchange_creation_recovers_a_stranded_disk_instead_of_a_blank_one() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::exchange_creation_recovers_a_stranded_disk_instead_of_a_blank_one_isolated_worker",
    );
}
#[cfg(target_os = "macos")]
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn exchange_creation_recovers_a_stranded_disk_instead_of_a_blank_one_isolated_worker() {
    with_exchange_fixture(|dir, id, managed, previous| {
        let _ = dir;
        set_managed_exchange_disk(id, None).unwrap();
        fs::rename(managed, previous).unwrap();
        let before = disk_sha256(previous).unwrap();
        // The app asks for this plan first and stops if it says there is no room. Putting a disk
        // back needs none.
        *TEST_AVAILABLE_SPACE.lock().unwrap() = Some(1024 * 1024);
        let plan = exchange_disk_plan(id).unwrap();
        *TEST_AVAILABLE_SPACE.lock().unwrap() = None;
        assert!(plan.can_complete_safely);
        create_managed_exchange_disk(id).unwrap();
        assert!(!previous.exists());
        assert_eq!(disk_sha256(managed).unwrap(), before);

        // An unreadable leftover may be the only copy, so host access leaves it alone.
        fs::remove_file(managed).unwrap();
        fs::write(previous, b"not a disk").unwrap();
        assert!(exchange_disk_for_host_access(id).is_err());
        assert_eq!(fs::read(previous).unwrap(), b"not a disk");
        assert!(!managed.exists());

        // It must not block a new disk either. It is kept, and so is an earlier kept copy.
        let kept = managed.with_file_name("exchange-earlier-copy.dsk");
        fs::write(&kept, b"kept before").unwrap();
        set_managed_exchange_disk(id, None).unwrap();
        create_managed_exchange_disk(id).unwrap();
        inspect_exchange_disk(managed).unwrap();
        assert_eq!(fs::read(&kept).unwrap(), b"kept before");
        assert_eq!(
            fs::read(managed.with_file_name("exchange-earlier-copy-2.dsk")).unwrap(),
            b"not a disk"
        );
    });
    crate::manifest_store::test_fork_control_complete();
}

#[cfg(target_os = "macos")]
#[test]
fn exchange_disk_in_place_is_never_replaced_by_a_leftover() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::exchange_disk_in_place_is_never_replaced_by_a_leftover_isolated_worker",
    );
}
#[cfg(target_os = "macos")]
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn exchange_disk_in_place_is_never_replaced_by_a_leftover_isolated_worker() {
    with_exchange_fixture(|dir, id, managed, previous| {
        let _ = dir;
        let before = disk_sha256(managed).unwrap();
        fs::write(previous, b"leftover").unwrap();
        assert_eq!(exchange_disk_for_host_access(id).unwrap(), managed);
        assert_eq!(disk_sha256(managed).unwrap(), before);
    });
    crate::manifest_store::test_fork_control_complete();
}

#[cfg(target_os = "macos")]
#[test]
fn exchange_import_keeps_a_leftover_and_needs_no_temporary_name() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::exchange_import_keeps_a_leftover_and_needs_no_temporary_name_isolated_worker",
    );
}
/// The leftover may be the only copy: someone whose disk was stranded could make a blank one with
/// the old version and update afterwards.
#[cfg(target_os = "macos")]
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn exchange_import_keeps_a_leftover_and_needs_no_temporary_name_isolated_worker() {
    with_exchange_fixture(|dir, id, managed, previous| {
        let only = dir.join("only.txt");
        fs::write(&only, b"the only copy\n").unwrap();
        let blank = dir.join("blank");
        fs::copy(managed, &blank).unwrap();
        import_exchange_file(id, &only).unwrap();
        let stranded = disk_sha256(managed).unwrap();
        fs::rename(managed, previous).unwrap();
        fs::rename(&blank, managed).unwrap();

        let next = dir.join("next.txt");
        fs::write(&next, b"next\n").unwrap();
        import_exchange_file(id, &next).unwrap();
        let kept = managed.with_file_name("exchange-earlier-copy.dsk");
        assert_eq!(disk_sha256(&kept).unwrap(), stranded);
        assert!(!previous.exists());

        // An import that still moved the old disk aside first would fail on this folder.
        fs::create_dir(previous).unwrap();
        fs::write(previous.join("keep"), b"").unwrap();
        import_exchange_file(id, &only).unwrap();
        assert!(previous.join("keep").exists());
    });
    crate::manifest_store::test_fork_control_complete();
}

#[cfg(target_os = "macos")]
#[test]
fn managed_exchange_creation_cleans_interrupted_staging_and_publishes_valid_media() {
    crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::managed_exchange_creation_cleans_interrupted_staging_and_publishes_valid_media_isolated_worker",
        );
}
#[cfg(target_os = "macos")]
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn managed_exchange_creation_cleans_interrupted_staging_and_publishes_valid_media_isolated_worker()
{
    (|| {
        with_temp_dir(|dir| {
            if crate::volumes::require_host_hfs_tools().is_err() {
                eprintln!("skipping: native macOS HFS+ tools (hdiutil) are unavailable");
                return;
            }
            // Strip Homebrew directories so hfsutils cannot participate on PATH.
            std::env::set_var("PATH", path_without_hfsutils(dir));
            let sheep_cli =
                crate::test_support::repo_root().join("SheepShaver/tools/sheep");
            std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
            let profile = small_native_profile();
            update_metadata(&profile.id, |vm| {
                vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
            })
            .unwrap();
            let vm_dir = vm_dir_for(&profile.id);
            fs::write(vm_dir.join(".exchange.hfs.creating"), b"stale").unwrap();
            fs::write(vm_dir.join(".exchange.dsk.creating"), b"stale").unwrap();

            let created = create_managed_exchange_disk(&profile.id).unwrap();
            let disk = PathBuf::from(created.exchange_disk.unwrap());
            let info = inspect_exchange_disk(&disk).unwrap();
            assert_eq!(info.kind, "apm-hfsplus-ata");
            assert!(info.has_ata_driver);
            assert_eq!(info.partition_locked, Some(false));
            assert_eq!(info.volume, "NewSheep Exchange");
            assert!(info.size >= EXCHANGE_DISK_BYTES);
            let hfs_start = info.hfs_start.unwrap();
            let mut file = fs::File::open(&disk).unwrap();
            file.seek(SeekFrom::Start((hfs_start + 2) * 512)).unwrap();
            let mut hfsplus_signature = [0u8; 2];
            file.read_exact(&mut hfsplus_signature).unwrap();
            assert_eq!(&hfsplus_signature, b"H+");
            assert_eq!(info.blessed_dir, 0);
            assert_eq!(info.size % 512, 0);
            crate::volumes::verify_native_hfsplus(&disk).unwrap();
            assert!(!vm_dir.join(".exchange.hfs.creating").exists());
            assert!(!vm_dir.join(".exchange.dsk.creating").exists());
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn exchange_host_access_refuses_legacy_classic_hfs_and_non_macos_without_hfsutils() {
    crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::exchange_host_access_refuses_legacy_classic_hfs_and_non_macos_without_hfsutils_isolated_worker",
        );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn exchange_host_access_refuses_legacy_classic_hfs_and_non_macos_without_hfsutils_isolated_worker()
{
    (|| {
        with_temp_dir(|dir| {
            let sheep_cli =
                crate::test_support::repo_root().join("SheepShaver/tools/sheep");
            std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
            let profile = small_native_profile();
            update_metadata(&profile.id, |vm| {
                vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
            })
            .unwrap();
            let legacy_source = writable_ata_fixture(dir, "NewSheep Exchange");
            let managed = vm_dir_for(&profile.id).join("exchange.dsk");
            fs::copy(legacy_source, &managed).unwrap();
            set_managed_exchange_disk(&profile.id, Some(managed.clone())).unwrap();

            let err = exchange_disk_for_host_access(&profile.id).unwrap_err();
            assert!(
                err.contains("Classic HFS from an earlier version"),
                "unexpected error: {err}"
            );
            let host_source = dir.join("seed.txt");
            fs::write(&host_source, b"data").unwrap();
            assert!(import_exchange_file(&profile.id, &host_source)
                .unwrap_err()
                .contains("Classic HFS from an earlier version"));
            assert!(export_exchange_file(&profile.id, "seed.txt", dir)
                .unwrap_err()
                .contains("Classic HFS from an earlier version"));

            let hfsplus_source = hfsplus_ata_fixture(dir, "NewSheep Exchange");
            fs::copy(hfsplus_source, &managed).unwrap();
            let hfsplus_info = inspect_exchange_disk(&managed).unwrap();
            assert_eq!(hfsplus_info.kind, "apm-hfsplus-ata");
            assert!(hfsplus_info.has_ata_driver);

            #[cfg(not(target_os = "macos"))]
            {
                assert!(import_exchange_file(&profile.id, &host_source)
                    .unwrap_err()
                    .contains("requires macOS"));
                assert!(export_exchange_file(&profile.id, "seed.txt", dir)
                    .unwrap_err()
                    .contains("requires macOS"));
                set_managed_exchange_disk(&profile.id, None).unwrap();
                fs::remove_file(&managed).unwrap();
                assert!(create_managed_exchange_disk(&profile.id)
                    .unwrap_err()
                    .contains("requires macOS"));
            }
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn native_newworld_import_copies_validates_and_records_provenance() {
    for force_full_copy in [false, true] {
        with_temp_dir(|dir| {
            let sheep_cli =
                crate::test_support::repo_root().join("SheepShaver/tools/sheep");
            std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
            let fixture = writable_ata_fixture(dir, "Imported System");
            let source = dir.join("Installed Mac Ω with spaces.dsk");
            fs::rename(fixture, &source).unwrap();
            fs::set_permissions(&source, fs::Permissions::from_mode(0o444)).unwrap();
            let before = disk_sha256(&source).unwrap();
            let mut req = sample_request();
            req.machine_target = "newworld".to_string();
            req.os_target = "macos922".to_string();
            req.disk_mode = "existing".to_string();
            req.disk_path = String::new();
            req.target_disk_mode = "existing".to_string();
            req.target_disk_path = source.to_string_lossy().into_owned();
            req.storage_topology.clear();
            req.confirmed_full_copy = true;

            *TEST_FORCE_CLONE_ERROR.lock().unwrap() = force_full_copy;
            let created = create_profile(&req);
            *TEST_FORCE_CLONE_ERROR.lock().unwrap() = false;
            let profile = created.unwrap();
            let managed = PathBuf::from(profile.system_disk.as_ref().unwrap());
            assert!(managed.starts_with(vm_dir_for(&profile.id)));
            assert_ne!(
                managed.canonicalize().unwrap(),
                source.canonicalize().unwrap()
            );
            assert_eq!(disk_sha256(&managed).unwrap(), before);
            assert_eq!(disk_sha256(&source).unwrap(), before);
            assert_eq!(
                fs::metadata(&source).unwrap().permissions().mode() & 0o777,
                0o444
            );
            assert_ne!(
                fs::metadata(&managed).unwrap().permissions().mode() & 0o200,
                0
            );
            OpenOptions::new()
                .read(true)
                .write(true)
                .open(&managed)
                .unwrap();
            assert_eq!(
                profile.disk_paths,
                vec![managed.to_string_lossy().into_owned()]
            );
            assert_eq!(profile.installer_media, None);
            assert_eq!(
                profile.newworld_boot_role.as_deref(),
                Some(NEWWORLD_BOOT_TARGET_PENDING)
            );
            let provenance = profile.system_disk_import.unwrap();
            assert_eq!(provenance.source_sha256, before);
            assert_eq!(provenance.volume, "Imported System");
            #[cfg(target_os = "macos")]
            assert_eq!(
                provenance.copy_method,
                if force_full_copy {
                    "full copy"
                } else {
                    "copy-on-write clone"
                }
            );
            #[cfg(not(target_os = "macos"))]
            assert_eq!(provenance.copy_method, "full copy");
        });
    }
}

#[cfg(target_os = "macos")]
#[test]
fn native_newworld_import_unlocks_apfs_immutable_stage_and_preserves_locked_source() {
    fn bsd_flags(path: &Path) -> u32 {
        let raw = CString::new(path.as_os_str().as_bytes()).unwrap();
        let mut stat: libc::stat = unsafe { std::mem::zeroed() };
        assert_eq!(unsafe { libc::stat(raw.as_ptr(), &mut stat) }, 0);
        stat.st_flags
    }
    fn set_bsd_flags(path: &Path, flags: u32) {
        let raw = CString::new(path.as_os_str().as_bytes()).unwrap();
        assert_eq!(
            unsafe { libc::chflags(raw.as_ptr(), flags) },
            0,
            "chflags failed on {}: {}",
            path.display(),
            std::io::Error::last_os_error()
        );
    }
    struct UnlockOnDrop(PathBuf);
    impl Drop for UnlockOnDrop {
        fn drop(&mut self) {
            let _ = clear_user_immutable_flag(&self.0);
            let _ = fs::set_permissions(&self.0, fs::Permissions::from_mode(0o644));
        }
    }

    with_temp_dir(|dir| {
        let sheep_cli = crate::test_support::repo_root().join("SheepShaver/tools/sheep");
        std::env::set_var("NS_SHEEP_CLI", &sheep_cli);

        let source = writable_ata_fixture(dir, "Finder Locked System");
        let source_sha = disk_sha256(&source).unwrap();
        let vm_dir = dir.join("locked-import.sheepvm");
        fs::create_dir(&vm_dir).unwrap();

        // Simulate Finder's "Locked" checkbox (UF_IMMUTABLE) plus read-only mode (0o444)
        // and an unrelated user flag (UF_NODUMP) that must stay intact when unlocking.
        fs::set_permissions(&source, fs::Permissions::from_mode(0o444)).unwrap();
        let initial_flags = bsd_flags(&source) | libc::UF_IMMUTABLE | libc::UF_NODUMP;
        set_bsd_flags(&source, initial_flags);
        let _unlock_guard = UnlockOnDrop(source.clone());

        assert_ne!(bsd_flags(&source) & libc::UF_IMMUTABLE, 0);
        assert_eq!(
            fs::metadata(&source).unwrap().permissions().mode() & 0o777,
            0o444
        );

        *TEST_FORCE_CLONE_ERROR.lock().unwrap() = false;
        let (published, provenance) =
            import_native_system_disk(source.to_str().unwrap(), &vm_dir, false).unwrap();
        let managed = PathBuf::from(&published);

        assert_eq!(provenance.copy_method, "copy-on-write clone");
        assert_eq!(provenance.source_sha256, source_sha);
        assert!(!vm_dir.join(".system.dsk.importing").exists());
        assert_eq!(disk_sha256(&managed).unwrap(), source_sha);

        // Imported VM-owned copy must be unlocked and writable, keeping unrelated flags.
        let managed_flags = bsd_flags(&managed);
        assert_eq!(managed_flags & libc::UF_IMMUTABLE, 0);
        assert_ne!(managed_flags & libc::UF_NODUMP, 0);
        assert_ne!(
            fs::metadata(&managed).unwrap().permissions().mode() & 0o200,
            0
        );
        OpenOptions::new()
            .read(true)
            .write(true)
            .open(&managed)
            .unwrap();

        // Original user source must remain locked (UF_IMMUTABLE) and read-only (0o444).
        let source_flags_after = bsd_flags(&source);
        assert_ne!(source_flags_after & libc::UF_IMMUTABLE, 0);
        assert_ne!(source_flags_after & libc::UF_NODUMP, 0);
        assert_eq!(
            fs::metadata(&source).unwrap().permissions().mode() & 0o777,
            0o444
        );
        assert_eq!(disk_sha256(&source).unwrap(), source_sha);

        // Error cleanup must also unlock before unlinking so a failed import cannot strand
        // a Finder-locked `.system.dsk.importing` clone in the VM directory.
        let stranded = vm_dir.join(".system.dsk.importing");
        assert_eq!(
            copy_or_clone(&source, &stranded, false).unwrap(),
            "copy-on-write clone"
        );
        assert_ne!(bsd_flags(&stranded) & libc::UF_IMMUTABLE, 0);
        remove_staged_import_file(&stranded);
        assert!(!stranded.exists());
    });
}

#[test]
fn native_newworld_import_refuses_bare_hfs_before_creating_a_bundle() {
    with_temp_dir(|dir| {
        let source = dir.join("bare.hfs");
        let mut bytes = vec![0u8; 24 * 512];
        bytes[0..2].copy_from_slice(&0x4c4bu16.to_be_bytes());
        bytes[1024..1026].copy_from_slice(&0x4244u16.to_be_bytes());
        bytes[1024 + 0x24] = 4;
        bytes[1024 + 0x25..1024 + 0x29].copy_from_slice(b"Bare");
        fs::write(&source, bytes).unwrap();
        let mut req = sample_request();
        req.machine_target = "newworld".to_string();
        req.disk_mode = "existing".to_string();
        req.target_disk_mode = "existing".to_string();
        req.target_disk_path = source.to_string_lossy().into_owned();
        req.storage_topology = NEWWORLD_STORAGE_NATIVE_SEPARATE_V1.to_string();
        req.confirmed_full_copy = true;
        let error = create_profile(&req).unwrap_err();
        assert!(error.contains("writable ATA/APM system disk"), "{}", error);
        assert!(list_profiles().is_empty());
    });
}

#[test]
fn native_capacity_reserves_headroom_before_creation() {
    let required = NATIVE_SYSTEM_DISK_BYTES + NATIVE_SYSTEM_DISK_HEADROOM_BYTES;
    assert!(check_native_system_capacity(required, NATIVE_SYSTEM_DISK_BYTES).is_ok());
    let error = check_native_system_capacity(required - 1, NATIVE_SYSTEM_DISK_BYTES).unwrap_err();
    // Assert the message states THE size, not one particular size -- pinning "2.00 GiB"
    // made this fail on a change that only moved the number it is supposed to report.
    assert!(error.contains(&format!(
        "{:.2} GiB",
        NATIVE_SYSTEM_DISK_BYTES as f64 / (1024.0 * 1024.0 * 1024.0)
    )));
    assert!(error.contains("0.25 GiB"));
}

#[test]
fn native_capacity_follows_the_chosen_size() {
    // Room for the default is not room for a larger choice: the check must use the size the
    // user picked, or an 8 GiB disk could be created on a host with 5 GiB free.
    let eight = native_system_disk_bytes_for(Some(8)).unwrap();
    let fits_default = NATIVE_SYSTEM_DISK_BYTES + NATIVE_SYSTEM_DISK_HEADROOM_BYTES;
    assert!(check_native_system_capacity(fits_default, NATIVE_SYSTEM_DISK_BYTES).is_ok());
    let error = check_native_system_capacity(fits_default, eight).unwrap_err();
    assert!(error.contains("8.00 GiB"), "{}", error);
    assert!(check_native_system_capacity(eight + NATIVE_SYSTEM_DISK_HEADROOM_BYTES, eight).is_ok());
}

#[test]
fn system_disk_size_choices_are_validated() {
    assert_eq!(
        native_system_disk_bytes_for(None).unwrap(),
        NATIVE_SYSTEM_DISK_BYTES
    );
    assert!(
        NATIVE_SYSTEM_DISK_GIB_CHOICES.contains(&4),
        "the default must be offered"
    );
    for &g in NATIVE_SYSTEM_DISK_GIB_CHOICES {
        assert_eq!(
            native_system_disk_bytes_for(Some(g)).unwrap(),
            g as u64 * GIB
        );
    }
    for bad in [0, 1, 3, 64, 128] {
        let error = native_system_disk_bytes_for(Some(bad)).unwrap_err();
        assert!(error.contains("not offered"), "{}", error);
    }
}

#[test]
fn system_disk_size_arg_is_exact() {
    assert_eq!(native_system_disk_size_arg(2 * GIB), "2G");
    assert_eq!(native_system_disk_size_arg(32 * GIB), "32G");
    assert_eq!(native_system_disk_size_arg(3 * GIB / 2), "1536M");
}

#[test]
fn backup_capacity_and_large_disk_confirmation_fail_before_copy() {
    let mut plan = BackupPlan {
        disk_name: "large.dsk".to_string(),
        logical_bytes: LARGE_BACKUP_BYTES,
        allocated_bytes: 1024,
        available_bytes: LARGE_BACKUP_BYTES + BACKUP_SAFETY_HEADROOM_BYTES,
        worst_case_additional_bytes: LARGE_BACKUP_BYTES,
        safety_headroom_bytes: BACKUP_SAFETY_HEADROOM_BYTES,
        requires_large_confirmation: true,
        can_complete_safely: true,
        retention_count: BACKUP_RETENTION_COUNT,
    };
    assert!(validate_backup_plan(&plan, false)
        .unwrap_err()
        .contains("large logical disk"));
    assert!(validate_backup_plan(&plan, true).is_ok());
    plan.can_complete_safely = false;
    plan.available_bytes = 1;
    let error = validate_backup_plan(&plan, true).unwrap_err();
    assert!(error.contains("Free space before backing up"));
}

/// An unreadable vms.json must not be able to destroy the profiles it still contains.
///
/// This reproduces a measured loss, not a hypothetical one: a truncated manifest decoded as an
/// empty library, the app offered to create a Mac, and that create replaced three profile
/// records with one. The bundles survived on disk with nothing referencing them.
///
/// The repair step at the end is the control. Without it this test would also pass if the
/// refusal were permanent, which would be its own bug.
#[test]
fn an_unreadable_manifest_refuses_writes_until_it_is_repaired() {
    with_temp_dir(|_root| {
        let mut first = sample_request();
        first.name = "Keep Me".to_string();
        create_profile(&first).expect("baseline create");
        let intact = fs::read_to_string(manifest_path()).unwrap();
        assert_eq!(load_manifest().len(), 1);

        // Truncate the way a partial write or a hand-edit does.
        fs::write(manifest_path(), &intact[..intact.len() / 2]).unwrap();
        let damaged = fs::read(manifest_path()).unwrap();

        assert!(
            load_manifest().is_empty(),
            "a damaged manifest still decodes to no profiles"
        );
        assert!(manifest_unreadable_reason()
            .expect("damage must be recorded, not silently defaulted")
            .contains("could not be read"),);

        let mut second = sample_request();
        second.name = "Should Not Land".to_string();
        let refusal = create_profile(&second).unwrap_err();
        assert!(
            refusal.contains("will not change the Mac library"),
            "expected a refusal naming the cause, got: {refusal}",
        );
        assert_eq!(
            fs::read(manifest_path()).unwrap(),
            damaged,
            "the damaged manifest was rewritten -- the profiles it holds are now unrecoverable",
        );

        // Repair, and prove the refusal lifts and the original profile is still there.
        fs::write(manifest_path(), &intact).unwrap();
        assert_eq!(load_manifest().len(), 1);
        assert!(manifest_unreadable_reason().is_none());
        create_profile(&second).expect("create must work again once the library is readable");
        let names: Vec<String> = load_manifest().into_iter().map(|vm| vm.name).collect();
        assert_eq!(names, vec!["Keep Me", "Should Not Land"]);
    });
}

#[test]
fn native_manifest_failure_removes_uncommitted_bundle() {
    with_temp_dir(|root| {
        let sheep_cli = crate::test_support::repo_root().join("SheepShaver/tools/sheep");
        std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
        let mut req = sample_request();
        req.machine_target = "newworld".to_string();
        req.os_target = "macos922".to_string();
        req.disk_mode = "existing".to_string();
        req.disk_path = "/path/to/Mac OS 9.2.2.iso".to_string();
        req.target_disk_mode = "create".to_string();
        req.storage_topology = NEWWORLD_STORAGE_NATIVE_SEPARATE_V1.to_string();

        *TEST_MANIFEST_SAVE_ERROR
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner()) = true;
        // This test is about manifest-failure cleanup, not host capacity; the
        // fixture's default free space (test_fixture_free_space) keeps the real
        // runner disk out of it.
        let result = create_profile(&req);
        *TEST_MANIFEST_SAVE_ERROR
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner()) = false;

        let err = result.unwrap_err();
        assert!(err.contains("injected manifest save failure"), "{err}");
        assert!(load_manifest().is_empty());
        assert_eq!(fs::read_dir(root).unwrap().count(), 0);
        std::env::remove_var("NS_SHEEP_CLI");
    });
}

#[test]
fn managed_native_backup_records_roles_and_restores_bytes_transactionally() {
    with_temp_dir(|_| {
        let profile = small_native_profile();
        let original_disk = PathBuf::from(profile.system_disk.as_ref().unwrap());
        let mut file = fs::OpenOptions::new()
            .write(true)
            .open(&original_disk)
            .unwrap();
        file.write_all(b"STATE-A").unwrap();
        let backup = create_disk_backup(&profile.id, true).unwrap();
        assert_eq!(backup.vm_id, profile.id);
        assert_eq!(
            backup.newworld_boot_role.as_deref(),
            Some(NEWWORLD_BOOT_INSTALLER)
        );
        assert!(!backups_dir(&profile.id)
            .join("read-only-installer.iso")
            .exists());

        file.seek(SeekFrom::Start(0)).unwrap();
        file.write_all(b"STATE-B").unwrap();
        drop(file);
        update_metadata(&profile.id, |vm| {
            vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
            vm.hosted_opengl = true;
        })
        .unwrap();
        restore_disk_backup(&profile.id, &backup.id).unwrap();
        let restored = get_profile(&profile.id).unwrap();
        assert!(!restored.hosted_opengl);
        assert_eq!(
            restored.newworld_boot_role.as_deref(),
            Some(NEWWORLD_BOOT_INSTALLER)
        );
        assert_ne!(
            restored.system_disk.as_deref(),
            Some(original_disk.to_str().unwrap())
        );
        let mut restored_file = fs::File::open(restored.system_disk.unwrap()).unwrap();
        let mut bytes = [0u8; 7];
        std::io::Read::read_exact(&mut restored_file, &mut bytes).unwrap();
        assert_eq!(&bytes, b"STATE-A");
        assert!(
            !original_disk.exists(),
            "old live disk is removed only after manifest commit"
        );
        assert!(
            list_disk_backups(&profile.id).unwrap().len() >= 2,
            "restore preserves a pre-restore rollback backup"
        );
    });
}

#[test]
fn storage_transition_close_retains_unrelated_fork_copy() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::storage_transition_fork_worker",
    );
}
#[test]
#[ignore = "isolated actual storage transition fork control"]
fn storage_transition_fork_worker() {
    with_temp_dir(|_| {
        let profile = small_native_profile();
        let owner = lock_storage(&profile.id).unwrap();
        let live = lock_storage(&profile.id).unwrap_err();
        assert!(
            live.contains("os error 11") || live.contains("os error 35"),
            "{live}"
        );
        let child = crate::manifest_store::test_pause_fork_child();
        drop(owner);
        let retained = lock_storage(&profile.id).unwrap_err();
        assert!(
            retained.contains("os error 11") || retained.contains("os error 35"),
            "{retained}"
        );
        let inventory =
            crate::nvram_ownership::PreparedPath::capture(&vm_dir_for(&profile.id)).unwrap();
        child.finish();
        let next = lock_storage(&profile.id).unwrap();
        assert!(
            inventory.unchanged(),
            "child release/reacquisition changed bundle inventory"
        );
        println!("STORAGE-FORK: actual-live-owner={live}; after-parent-close={retained}; after-child-exit=acquired inventory-unchanged=true");
        drop(next);
    });
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn local_storage_backup_reacquires_while_unrelated_child_is_paused() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::local_storage_backup_fork_worker",
    );
}
#[test]
#[ignore = "isolated actual local backup and paused-child completion control"]
fn local_storage_backup_fork_worker() {
    with_temp_dir(|root| {
        let profile = small_native_profile();
        let owner = lock_local_storage(&profile.id).unwrap();
        assert!(lock_storage(&profile.id).is_err());
        assert!(lock_local_storage(&profile.id).is_err());
        let paused = crate::manifest_store::test_child_paused_after_fork(root);
        owner.finish().unwrap();
        // Actual backup now completes and another operation reacquires the
        // same inode while the unrelated child is STILL before exec.
        let first = create_disk_backup(&profile.id, true).unwrap();
        let second = create_disk_backup(&profile.id, true).unwrap();
        assert_ne!(first.id, second.id);
        let owner = lock_local_storage(&profile.id).unwrap();
        let inventory =
            crate::nvram_ownership::PreparedPath::capture(&vm_dir_for(&profile.id)).unwrap();
        paused.finish();
        assert!(inventory.unchanged());
        owner.finish().unwrap();
        lock_storage(&profile.id).unwrap();
        println!("LOCAL-STORAGE-BACKUP: live-owner=busy paused-child=two-actual-backups-completed next-owner=acquired child-exit-inventory=unchanged");
    });
    crate::manifest_store::test_fork_control_complete();
}
#[test]
fn local_storage_admission_rechecks_markers_and_inode() {
    with_temp_dir(|root| {
        let profile = small_native_profile();
        lock_local_storage(&profile.id).unwrap().finish().unwrap();
        for marker in [
            root.join(".library-commit.pending"),
            vm_dir_for(&profile.id).join(POLICY_MARKER),
            vm_dir_for(&profile.id).join(crate::nvram_ownership::FULL_STATE_MARKER),
        ] {
            fs::write(&marker, b"unsettled evidence").unwrap();
            let inventory = crate::nvram_ownership::PreparedPath::capture(root).unwrap();
            assert!(lock_local_storage(&profile.id).is_err());
            assert!(lock_storage(&profile.id).is_err());
            assert!(inventory.unchanged());
            fs::remove_file(&marker).unwrap();
            let marker_copy = marker.clone();
            TEST_STORAGE_ACQUIRED.with(|hook| {
                *hook.borrow_mut() = Some(Box::new(move || {
                    fs::write(&marker_copy, b"post-acquire evidence").unwrap();
                }))
            });
            assert!(lock_local_storage(&profile.id).is_err());
            assert_eq!(fs::read(&marker).unwrap(), b"post-acquire evidence");
            fs::remove_file(&marker).unwrap();
            lock_local_storage(&profile.id).unwrap().finish().unwrap();
        }
        let bundle = vm_dir_for(&profile.id);
        let replaced = bundle.clone();
        TEST_STORAGE_ACQUIRED.with(|hook| {
            *hook.borrow_mut() = Some(Box::new(move || {
                fs::rename(
                    replaced.join(".storage.lock"),
                    replaced.join("old-storage-lock"),
                )
                .unwrap();
                fs::write(replaced.join(".storage.lock"), b"replaced inode").unwrap();
            }))
        });
        assert!(lock_local_storage(&profile.id).is_err());
        assert_eq!(
            fs::read(bundle.join(".storage.lock")).unwrap(),
            b"replaced inode"
        );
        lock_local_storage(&profile.id).unwrap().finish().unwrap();
    });
}
#[test]
fn both_storage_lifetimes_refuse_foreign_media_and_restore_markers() {
    crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::both_storage_lifetimes_refuse_foreign_media_and_restore_markers_isolated_worker",
        );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn both_storage_lifetimes_refuse_foreign_media_and_restore_markers_isolated_worker() {
    (|| {
        with_temp_dir(|root| {
            let profile = small_native_profile();
            let mut other = profile.clone();
            other.id = "other-storage.sheepvm".into();
            other.name = "Other storage".into();
            let bundle = vm_dir_for(&other.id);
            fs::create_dir(&bundle).unwrap();
            let disk = bundle.join("system.dsk");
            fs::write(&disk, b"other actual disk").unwrap();
            other.disk_paths = vec![disk.to_string_lossy().into_owned()];
            other.system_disk = Some(disk.to_string_lossy().into_owned());
            fs::write(bundle.join("prefs"), b"machine newworld\nextfs false\n").unwrap();
            save_test_manifest(&[profile.clone(), other.clone()]).unwrap();
            lock_storage(&profile.id).unwrap();
            lock_local_storage(&profile.id).unwrap().finish().unwrap();
            for prefs_only in [false, true] {
                if prefs_only {
                    fs::write(
                        vm_dir_for(&profile.id).join("prefs"),
                        format!("machine newworld\ndisk {}\n", disk.display()),
                    )
                    .unwrap();
                } else {
                    let mut borrowed = profile.clone();
                    borrowed.disk_paths = vec![disk.to_string_lossy().into_owned()];
                    borrowed.system_disk = Some(disk.to_string_lossy().into_owned());
                    save_test_manifest(&[borrowed, other.clone()]).unwrap();
                }
                let inventory = crate::nvram_ownership::PreparedPath::capture(root).unwrap();
                assert!(lock_storage(&profile.id).is_err());
                assert!(lock_local_storage(&profile.id).is_err());
                assert!(create_disk_backup(&profile.id, true).is_err());
                assert!(restore_disk_backup(&profile.id, "must-refuse").is_err());
                assert!(inventory.unchanged());
                fs::write(
                    vm_dir_for(&profile.id).join("prefs"),
                    b"machine newworld\nnocdrom true\n",
                )
                .unwrap();
                save_test_manifest(&[profile.clone(), other.clone()]).unwrap();
            }
            // A foreign projection introduced AFTER local acquisition must also
            // refuse before the caller receives authority for backup/restore.
            for local in [false, true] {
                let id = profile.id.clone();
                let foreign = disk.clone();
                TEST_STORAGE_ACQUIRED.with(|hook| {
                    *hook.borrow_mut() = Some(Box::new(move || {
                        let mut changed = get_profile(&id).unwrap();
                        changed.system_disk = Some(foreign.to_string_lossy().into_owned());
                        let mut snapshot = load_manifest();
                        *snapshot.iter_mut().find(|p| p.id == id).unwrap() = changed;
                        save_manifest_checked(&snapshot).unwrap();
                    }))
                });
                if local {
                    assert!(lock_local_storage(&profile.id).is_err());
                } else {
                    assert!(lock_storage(&profile.id).is_err());
                }
                save_test_manifest(&[profile.clone(), other.clone()]).unwrap();
            }
            for dangling in [false, true] {
                let marker =
                    vm_dir_for(&profile.id).join(crate::nvram_ownership::FULL_STATE_MARKER);
                if dangling {
                    std::os::unix::fs::symlink("missing-journal", &marker).unwrap();
                } else {
                    fs::write(&marker, b"partial restore").unwrap();
                }
                let inventory = crate::nvram_ownership::PreparedPath::capture(root).unwrap();
                assert!(lock_storage(&profile.id).is_err());
                assert!(lock_local_storage(&profile.id).is_err());
                assert!(create_disk_backup(&profile.id, true).is_err());
                assert!(restore_disk_backup(&profile.id, "must-refuse").is_err());
                assert!(inventory.unchanged());
                fs::remove_file(marker).unwrap();
            }
            lock_storage(&profile.id).unwrap();
            lock_local_storage(&profile.id).unwrap().finish().unwrap();
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn local_storage_release_failure_reports_committed_backup_and_restore() {
    // Injected release failure deliberately skips LOCK_UN, including Drop's
    // fallback. Isolate this immediate-reacquire contract so unrelated parent
    // test Commands cannot retain its close-only OFD before their exec.
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::local_storage_release_failure_worker",
    );
}
#[test]
#[ignore = "isolated actual backup/restore release-failure assertions"]
fn local_storage_release_failure_worker() {
    struct Reset;
    impl Drop for Reset {
        fn drop(&mut self) {
            crate::nvram_ownership::test_local_release_failure(false);
        }
    }
    with_temp_dir(|_| {
        let profile = small_native_profile();
        let first = create_disk_backup(&profile.id, true).unwrap();
        let old_disk = get_profile(&profile.id).unwrap().system_disk.unwrap();
        let _reset = Reset;
        crate::nvram_ownership::test_local_release_failure(true);
        let error = create_disk_backup(&profile.id, true).unwrap_err();
        assert!(
            error.contains("published changes remain committed")
                && error.contains("release failed"),
            "{error}"
        );
        assert_eq!(list_disk_backups(&profile.id).unwrap().len(), 2);
        let error = restore_disk_backup(&profile.id, &first.id).unwrap_err();
        assert!(
            error.contains("published changes remain committed")
                && error.contains("release failed"),
            "{error}"
        );
        let restored = get_profile(&profile.id).unwrap().system_disk.unwrap();
        assert_ne!(restored, old_disk);
        assert!(Path::new(&restored).is_file());
        assert!(!Path::new(&old_disk).exists());
        *TEST_FORCE_CLONE_ERROR.lock().unwrap() = true;
        let error = create_disk_backup(&profile.id, false).unwrap_err();
        *TEST_FORCE_CLONE_ERROR.lock().unwrap() = false;
        assert!(error.contains("release also failed"), "{error}");
        crate::nvram_ownership::test_local_release_failure(false);
        lock_local_storage(&profile.id).unwrap().finish().unwrap();
    });
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn failed_local_release_retains_fork_copy_until_child_exec() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::failed_local_release_fork_worker",
    );
}
#[test]
#[ignore = "isolated actual backup release-failure and inherited-holder control"]
fn failed_local_release_fork_worker() {
    use std::os::unix::fs::MetadataExt;
    // This inventory covers only our synthetic, symlink-free fixture; it
    // does not establish a production filesystem traversal contract.
    fn file_bytes(root: &Path) -> std::collections::BTreeMap<PathBuf, Vec<u8>> {
        let mut bytes = std::collections::BTreeMap::new();
        for entry in fs::read_dir(root).unwrap() {
            let path = entry.unwrap().path();
            assert!(!fs::symlink_metadata(&path)
                .unwrap()
                .file_type()
                .is_symlink());
            if path.is_dir() {
                bytes.extend(file_bytes(&path));
            } else {
                bytes.insert(path.clone(), fs::read(path).unwrap());
            }
        }
        bytes
    }
    struct Reset;
    impl Drop for Reset {
        fn drop(&mut self) {
            crate::nvram_ownership::test_local_release_failure(false);
            *TEST_FORCE_CLONE_ERROR
                .lock()
                .unwrap_or_else(|e| e.into_inner()) = false;
        }
    }
    with_temp_dir(|root| {
        let profile = small_native_profile();
        create_disk_backup(&profile.id, true).unwrap();
        let child = std::rc::Rc::new(std::cell::RefCell::new(None));
        let acquired_child = child.clone();
        // The one-shot hook runs after the REAL backup guard acquired its
        // lock. Pause only async-signal-safe child code, in this isolated
        // worker, to control precisely which OFD survives parent close.
        TEST_STORAGE_ACQUIRED.with(|hook| {
            *hook.borrow_mut() = Some(Box::new(move || {
                *acquired_child.borrow_mut() = Some(crate::manifest_store::test_pause_fork_child());
            }))
        });
        let _reset = Reset;
        crate::nvram_ownership::test_local_release_failure(true);
        *TEST_FORCE_CLONE_ERROR.lock().unwrap() = true;
        let error = create_disk_backup(&profile.id, false).unwrap_err();
        *TEST_FORCE_CLONE_ERROR.lock().unwrap() = false;
        assert_full_copy_confirmation_required(&error);
        assert!(error.contains("release also failed"), "{error}");
        crate::nvram_ownership::test_local_release_failure(false);
        let paused = child
            .borrow_mut()
            .take()
            .expect("actual acquire hook did not run");
        let lock = vm_dir_for(&profile.id).join(".storage.lock");
        let metadata = fs::metadata(&lock).unwrap();
        let inode = (metadata.dev(), metadata.ino());
        // Snapshot after staging cleanup: the two acquisition probes below
        // must change neither namespace metadata nor any fixture bytes.
        let inventory = crate::nvram_ownership::PreparedPath::capture(root).unwrap();
        let bytes = file_bytes(root);
        let busy = lock_local_storage(&profile.id).unwrap_err();
        assert!(
            busy.contains("Another local storage operation")
                && busy.contains(&format!("os error {}", libc::EWOULDBLOCK)),
            "{busy}"
        );
        assert!(inventory.unchanged());
        assert_eq!(file_bytes(root), bytes);
        // A failed release cannot promise immediate reacquisition while a
        // copied holder survives. This controlled mechanism does not name
        // the actual child, if any, in the historical parallel CI failure.
        paused.finish();
        lock_local_storage(&profile.id).unwrap().finish().unwrap();
        let after = fs::metadata(&lock).unwrap();
        assert_eq!((after.dev(), after.ino()), inode);
        assert!(inventory.unchanged());
        assert_eq!(file_bytes(root), bytes);
        println!("LOCAL-RELEASE-FAILURE: while-child-paused={busy:?} after-child-exec=acquired dev={} ino={} namespace-and-bytes-unchanged=true", inode.0, inode.1);
    });
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn managed_backup_retention_clone_fallback_and_cleanup_warning_are_visible() {
    with_temp_dir(|_| {
        let profile = small_native_profile();
        *TEST_FORCE_CLONE_ERROR.lock().unwrap() = true;
        let error = create_disk_backup(&profile.id, false).unwrap_err();
        assert_full_copy_confirmation_required(&error);
        assert!(list_disk_backups(&profile.id).unwrap().is_empty());

        let copied = create_disk_backup(&profile.id, true).unwrap();
        assert_eq!(copied.copy_method, "full copy");
        let first_id = copied.id;
        *TEST_FORCE_CLONE_ERROR.lock().unwrap() = false;

        for _ in 1..BACKUP_RETENTION_COUNT + 1 {
            create_disk_backup(&profile.id, true).unwrap();
        }
        let retained = list_disk_backups(&profile.id).unwrap();
        assert_eq!(retained.len(), BACKUP_RETENTION_COUNT);
        assert!(!retained.iter().any(|record| record.id == first_id));

        *TEST_PRUNE_ERROR.lock().unwrap() = true;
        let committed = create_disk_backup(&profile.id, true).unwrap();
        *TEST_PRUNE_ERROR.lock().unwrap() = false;
        assert_eq!(
            committed.cleanup_warning.as_deref(),
            Some("injected backup cleanup failure")
        );
        assert!(backups_dir(&profile.id)
            .join(&committed.id)
            .join("backup.json")
            .is_file());
    });
}

/// With the full number of backups, the safety backup that a restore makes first used to prune
/// the oldest one, also when that was the backup being restored: the restore failed and the
/// backup was gone.
#[test]
fn restoring_the_oldest_backup_keeps_it_and_brings_its_disk_back() {
    with_temp_dir(|_| {
        let profile = small_native_profile();
        let disk = profile.system_disk.clone().unwrap();
        let original = fs::read(&disk).unwrap();
        let oldest = create_disk_backup(&profile.id, true).unwrap();
        let mut changed = original.clone();
        *changed.last_mut().unwrap() ^= 0xff;
        fs::write(&disk, &changed).unwrap();
        for _ in 1..BACKUP_RETENTION_COUNT {
            create_disk_backup(&profile.id, true).unwrap();
        }
        assert_eq!(list_disk_backups(&profile.id).unwrap().last().unwrap().id, oldest.id);

        restore_disk_backup(&profile.id, &oldest.id).unwrap();

        let restored = get_profile(&profile.id).unwrap().system_disk.unwrap();
        assert_eq!(fs::read(&restored).unwrap(), original);
        let kept = list_disk_backups(&profile.id).unwrap();
        assert!(kept.iter().any(|record| record.id == oldest.id));
        assert_eq!(kept[0].reason, "pre-restore");
        assert_eq!(
            fs::read(backups_dir(&profile.id).join(&kept[0].id).join(&kept[0].disk_file)).unwrap(),
            changed
        );
        // The exception holds for that one restore: the next backup counts to five again.
        assert_eq!(kept.len(), BACKUP_RETENTION_COUNT + 1);
        create_disk_backup(&profile.id, true).unwrap();
        let after = list_disk_backups(&profile.id).unwrap();
        assert_eq!(after.len(), BACKUP_RETENTION_COUNT);
        assert!(!after.iter().any(|record| record.id == oldest.id));
    });
}

/// The restored disk is named after its backup, so restoring the same backup again, or trying
/// again after an interrupted restore, used to be refused, and each try cost one older backup.
#[test]
fn the_same_backup_can_be_restored_again_and_after_an_interrupted_restore() {
    with_temp_dir(|_| {
        let profile = small_native_profile();
        let original = fs::read(profile.system_disk.as_ref().unwrap()).unwrap();
        let backup = create_disk_backup(&profile.id, true).unwrap();
        let restore_after_a_change = |change: u8| {
            let current = get_profile(&profile.id).unwrap().system_disk.unwrap();
            let mut changed = original.clone();
            *changed.last_mut().unwrap() ^= change;
            fs::write(&current, &changed).unwrap();
            restore_disk_backup(&profile.id, &backup.id).unwrap();
            let restored = get_profile(&profile.id).unwrap().system_disk.unwrap();
            assert_eq!(fs::read(&restored).unwrap(), original);
            assert!(!Path::new(&current).exists(), "the replaced disk is removed");
        };
        restore_after_a_change(1);
        restore_after_a_change(2);

        // A restore that stopped after staging leaves a file no Mac uses. It is neither
        // trusted nor removed.
        let disks_dir = vm_dir_for(&profile.id).join("disks");
        let mut leftovers = Vec::new();
        for name in ["", ".2", ".3"] {
            let path = disks_dir.join(format!("restored-{}{name}.dsk", backup.id));
            if !path.exists() {
                fs::write(&path, b"half a disk").unwrap();
                leftovers.push(path);
            }
        }
        assert_eq!(leftovers.len(), 2, "the third name is the Mac's own disk");
        restore_after_a_change(3);
        for path in leftovers {
            assert_eq!(fs::read(path).unwrap(), b"half a disk");
        }
    });
}

#[test]
fn restore_manifest_failure_keeps_prior_disk_and_role_active() {
    with_temp_dir(|_| {
        let profile = small_native_profile();
        let disk = profile.system_disk.clone().unwrap();
        let backup = create_disk_backup(&profile.id, true).unwrap();
        update_metadata(&profile.id, |vm| {
            vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
        })
        .unwrap();
        *TEST_MANIFEST_SAVE_ERROR.lock().unwrap() = true;
        let error = restore_disk_backup(&profile.id, &backup.id).unwrap_err();
        *TEST_MANIFEST_SAVE_ERROR.lock().unwrap() = false;
        assert!(error.contains("prior disk and manifest remain active"));
        let after = get_profile(&profile.id).unwrap();
        assert_eq!(after.system_disk.as_deref(), Some(disk.as_str()));
        assert_eq!(
            after.newworld_boot_role.as_deref(),
            Some(NEWWORLD_BOOT_INSTALLED)
        );
        assert!(Path::new(&disk).exists());
    });
}

#[test]
#[ignore = "private Mac OS ISO integration; run with `pnpm test:private-storage`"]
fn private_media_graft_creates_one_combined_ata_disk() {
    // #446/#457: real end-to-end exercise of the sheep media graft subprocess call,
    // not just argv construction. It used to auto-run only when Ken's private ISO happened
    // to exist, which made the supposedly assets-free suite take a minute here and test less
    // on a clean clone. An ignored, explicitly named variation makes both outcomes honest.
    let source_iso = "/Users/Shared/macemu/macos-922-uni.iso";
    if !Path::new(source_iso).is_file() {
        eprintln!("skipping: {} not present in this environment", source_iso);
        return;
    }
    let sheep_cli = crate::test_support::repo_root().join("SheepShaver/tools/sheep");
    if !sheep_cli.is_file() {
        eprintln!("skipping: sheep CLI not found at {:?}", sheep_cli);
        return;
    }

    with_temp_dir(|_| {
        std::env::set_var("NS_SHEEP_CLI", &sheep_cli);
        let mut req = sample_request();
        req.machine_target = "newworld".to_string();
        req.os_target = "macos921".to_string();
        req.disk_mode = "existing".to_string();
        req.disk_path = source_iso.to_string();
        req.target_disk_mode = "create".to_string();
        req.target_disk_size_gb = 0.25; // 256 MB, keep the test fast
        req.storage_topology = NEWWORLD_STORAGE_LEGACY_COMBINED_V1.to_string();

        let profile = create_profile(&req).unwrap();
        std::env::remove_var("NS_SHEEP_CLI");

        assert_eq!(profile.disk_paths.len(), 1);
        let combined = Path::new(&profile.disk_paths[0]);
        assert!(combined.is_file(), "combined disk was not written");
        assert_eq!(profile.installer_partition, Some(6));
        assert!(profile.installed_partition.is_some());
        assert_eq!(profile.active_boot_partition, profile.installer_partition);
        assert_eq!(
            profile.storage_topology.as_deref(),
            Some(NEWWORLD_STORAGE_LEGACY_COMBINED_V1)
        );
    });
}

#[test]
#[ignore = "private Mac OS ISO integration; run with `pnpm test:private-storage`"]
fn private_media_mark_installed_physically_reorders_partition_map() {
    // #461: end-to-end exercise of the swap-order fix -- reuses the same real-asset
    // graft flow as the test above, then confirms mark_vm_installed physically moves
    // the target's Apple_HFS record to the slot the ROM's cold-boot GetStartupDevice
    // logic actually reads (the first Apple_HFS entry), not just a metadata flip.
    let source_iso = "/Users/Shared/macemu/macos-922-uni.iso";
    if !Path::new(source_iso).is_file() {
        eprintln!("skipping: {} not present in this environment", source_iso);
        return;
    }

    with_temp_dir(|_| {
        let mut req = sample_request();
        req.machine_target = "newworld".to_string();
        req.os_target = "macos921".to_string();
        req.disk_mode = "existing".to_string();
        req.disk_path = source_iso.to_string();
        req.target_disk_mode = "create".to_string();
        req.target_disk_size_gb = 0.25;
        req.storage_topology = NEWWORLD_STORAGE_LEGACY_COMBINED_V1.to_string();

        let profile = create_profile(&req).unwrap();
        let installer_idx = profile.installer_partition.unwrap();
        let installed_idx = profile.installed_partition.unwrap();
        assert_ne!(installer_idx, installed_idx);

        let manifest_id = profile.id.clone();
        let disk_path = profile.disk_paths[0].clone();

        // A commit failure after the physical swap must fail closed: the swap is undone and
        // the old manifest remains authoritative. This is the transaction boundary behind
        // the user-facing "backup, then switch" claim.
        let read_apm_head = |path: &str| {
            use std::io::Read;
            let mut bytes = vec![0; 64 * 512];
            fs::File::open(path)
                .unwrap()
                .read_exact(&mut bytes)
                .unwrap();
            bytes
        };
        let head_before_failed_commit = read_apm_head(&disk_path);
        *TEST_MANIFEST_SAVE_ERROR
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner()) = true;
        let commit_error = mark_vm_installed(&manifest_id).unwrap_err();
        *TEST_MANIFEST_SAVE_ERROR
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner()) = false;
        assert!(commit_error.contains("disk order was restored"));
        assert_eq!(read_apm_head(&disk_path), head_before_failed_commit);
        let after_failed_commit = get_profile(&manifest_id).unwrap();
        assert_eq!(after_failed_commit.installer_partition, Some(installer_idx));
        assert_eq!(after_failed_commit.installed_partition, Some(installed_idx));
        assert_eq!(
            after_failed_commit.active_boot_partition,
            Some(installer_idx)
        );

        let updated = mark_vm_installed(&manifest_id).unwrap();

        // fields traded places: the target's record now lives where the installer's did.
        assert_eq!(updated.installer_partition, Some(installed_idx));
        assert_eq!(updated.installed_partition, Some(installer_idx));
        assert_eq!(updated.active_boot_partition, Some(installer_idx));

        // confirm on-disk reality via native Rust APM inspection, not just in-memory metadata.
        let mut fh = fs::File::open(&updated.disk_paths[0]).unwrap();
        let (_bs, entries) = crate::apm::parse_reader(&mut fh).unwrap();
        let entry = entries
            .iter()
            .find(|e| e.idx as u32 == installer_idx)
            .expect("installer slot entry present");
        assert!(
            entry.writable(),
            "the target (now writable) should occupy the former installer slot: {:?}",
            entry
        );

        // idempotent: calling again is a no-op, does not re-swap.
        let again = mark_vm_installed(&manifest_id).unwrap();
        assert_eq!(again.installer_partition, updated.installer_partition);
        assert_eq!(again.installed_partition, updated.installed_partition);
        assert_eq!(again.active_boot_partition, updated.active_boot_partition);
    });
}

#[test]
fn newworld_normalization_restores_invariants_and_preserves_supported_preferences() {
    let mut pf = crate::prefs::PrefsFile::parse(
        "rom /wrong.rom\nmachine oldworld\nbootdriver 0\n\
             displaycolordepth 8\nnogui false\nnocdrom true\n\
             ramsize 512M\nscreen win/1024/768\nnosound false\nnoclipboard true\nidlewait false\n\
             vncserver false\nmousegrabscale 225\nfastappletalk false\ndynamic_resize false\n\
             video_mode_list full\ndisk /tmp/writable.dsk\n\
             cdrom /tmp/install.iso\n",
    );

    normalize_newworld_prefs(&mut pf);

    for (key, expected) in NEWWORLD_PROFILE_OWNED_PREFS {
        assert_eq!(pf.get(key), Some(*expected), "profile-owned {key}");
    }
    for (key, expected) in [
        ("ramsize", "512M"),
        ("screen", "win/1024/768"),
        ("nosound", "false"),
        ("noclipboard", "true"),
        ("idlewait", "false"),
        ("vncserver", "false"),
        ("mousegrabscale", "225"),
        ("fastappletalk", "false"),
        ("dynamic_resize", "false"),
        ("video_mode_list", "full"),
    ] {
        assert_eq!(pf.get(key), Some(expected), "supported preference {key}");
    }
    assert!(pf.get_all("disk").is_empty());
    assert!(pf.get_all("cdrom").is_empty());
}

#[test]
fn newworld_normalization_cleans_stale_machine_form_factor() {
    let mut pf = crate::prefs::PrefsFile::parse(
        "machine newworld\nmachine_form_factor laptop\ndisk /tmp/a.dsk\n",
    );
    normalize_newworld_prefs(&mut pf);
    assert!(pf.get_all("disk").is_empty());
    assert!(pf.get_all("machine_form_factor").is_empty());
}

#[test]
fn newworld_normalization_seeds_defaults_without_changing_appletalk_policy() {
    let mut pf = crate::prefs::PrefsFile::parse("machine newworld\n");
    normalize_newworld_prefs(&mut pf);

    for (key, expected) in NEWWORLD_USER_PREF_DEFAULTS {
        assert_eq!(pf.get(key), Some(*expected), "default {key}");
    }
    assert_eq!(pf.get("fastappletalk"), None);
    assert_eq!(pf.get("dynamic_resize"), None);
    assert_eq!(pf.get("video_mode_list"), None);
}

#[test]
fn newworld_normalization_leaves_sheepssl_on_automatic_and_keeps_explicit_choices() {
    // #3757: an existing Mac with no `sheepssl` line stays on Automatic (no key), so a
    // later default change reaches it; nothing is backfilled.
    let mut pf = crate::prefs::PrefsFile::parse("machine newworld\nnoclipboard true\n");
    normalize_newworld_prefs(&mut pf);
    assert_eq!(pf.get("sheepssl"), None);
    assert_eq!(pf.get("noclipboard"), Some("true"));
    // Explicit app choices survive normalization and a save/parse round trip, including on
    // a Mac whose networking is no longer Internet (NAT), with the adapter untouched.
    for choice in ["on", "off"] {
        for ether in ["slirp", "vde", ""] {
            let mut pf = crate::prefs::PrefsFile::parse(&format!(
                "machine newworld\nether {ether}\nethernet_adapter host-call\nsheepssl {choice}\n"
            ));
            normalize_newworld_prefs(&mut pf);
            let pf = crate::prefs::PrefsFile::parse(&pf.serialize());
            assert_eq!(pf.get_all("sheepssl"), vec![choice], "ether {ether:?}");
            assert_eq!(
                pf.get("ethernet_adapter"),
                Some("host-call"),
                "ether {ether:?}"
            );
        }
    }
}

#[test]
fn sheepssl_simplify_stores_three_choices_and_is_never_backfilled() {
    // #47: Automatic is no key, so the engine's product default (on) reaches every Mac that
    // never chose; normalization neither adds nor rewrites it.
    let mut pf = crate::prefs::PrefsFile::parse("machine newworld\nether slirp\n");
    normalize_newworld_prefs(&mut pf);
    assert_eq!(pf.get(SHEEPSSL_SIMPLIFY_PREF), None);
    for (value, stored) in [("on", Some("on")), ("off", Some("off")), ("auto", None)] {
        let mut pf = crate::prefs::PrefsFile::parse(
            "machine newworld\nsheepssl_simplify on\nsheepssl_simplify off\nsheepssl on\n",
        );
        apply_sheepssl_simplify_choice(&mut pf, value);
        normalize_newworld_prefs(&mut pf);
        let pf = crate::prefs::PrefsFile::parse(&pf.serialize());
        assert_eq!(
            pf.get_all(SHEEPSSL_SIMPLIFY_PREF),
            stored.into_iter().collect::<Vec<_>>(),
            "{value}"
        );
        assert_eq!(
            pf.get_all(SHEEPSSL_PREF),
            vec!["on"],
            "the SheepSSL choice is separate"
        );
    }
    for bad in ["", "true", "false", "yes", "Auto", "simplified"] {
        assert!(
            parse_sheepssl_simplify_choice(bad)
                .unwrap_err()
                .contains("Simplify modern web pages"),
            "{bad:?}"
        );
        let mut pf = crate::prefs::PrefsFile::parse("sheepssl_simplify off\n");
        apply_sheepssl_simplify_choice(&mut pf, bad);
        assert_eq!(
            pf.get_all(SHEEPSSL_SIMPLIFY_PREF),
            vec!["off"],
            "{bad:?} must not clear a choice"
        );
    }
}

#[test]
fn branch_era_sheepssl_booleans_migrate_to_automatic_or_on() {
    // The pre-#3757 build backfilled `sheepssl false` everywhere: never touched.
    let mut pf = crate::prefs::PrefsFile::parse("machine newworld\nsheepssl false\n");
    normalize_newworld_prefs(&mut pf);
    assert_eq!(pf.get("sheepssl"), None);
    // Its control wrote `true` only for a user's explicit On.
    let mut pf = crate::prefs::PrefsFile::parse("machine newworld\nsheepssl true\n");
    normalize_newworld_prefs(&mut pf);
    assert_eq!(pf.get_all("sheepssl"), vec!["on"]);
    // Bound: anything but one exact boolean line is left alone.
    for text in [
        "sheepssl auto\n",
        "sheepssl yes\n",
        "sheepssl false\nsheepssl true\n",
    ] {
        let mut pf = crate::prefs::PrefsFile::parse(text);
        let before = pf.serialize();
        migrate_branch_era_sheepssl(&mut pf);
        assert_eq!(pf.serialize(), before, "{text:?}");
    }
}

#[test]
fn create_request_can_pin_sheepssl_for_e2e_lanes() {
    with_temp_dir(|_| {
        for (choice, expected) in [
            (Some("off"), Some("off")),
            (Some("on"), Some("on")),
            (Some("auto"), None),
            (None, None),
        ] {
            let mut req = sample_request();
            req.name = format!("SheepSSL {choice:?}");
            req.sheepssl = choice.map(str::to_string);
            let profile = create_profile(&req).unwrap();
            let content =
                fs::read_to_string(vm_library_dir().join(&profile.id).join("prefs")).unwrap();
            let pf = crate::prefs::PrefsFile::parse(&content);
            assert_eq!(pf.get("sheepssl"), expected, "{choice:?}");
            assert!(pf.get_all("sheepssl").len() <= 1);
        }
        let mut req = sample_request();
        req.name = "SheepSSL bad".into();
        req.sheepssl = Some("false".into());
        assert!(create_profile(&req)
            .unwrap_err()
            .contains("'auto', 'on' or 'off'"));
    });
}

#[test]
fn newworld_normalization_defaults_networking_but_keeps_an_explicit_choice() {
    // #2670 B4: an existing 9.2.2 Mac with no `ether` line is given NAT networking.
    let mut pf = crate::prefs::PrefsFile::parse("machine newworld\n");
    normalize_newworld_prefs(&mut pf);
    assert_eq!(pf.get("ether"), Some("slirp"));

    // Settings "None" is an explicit empty value and must survive normalization,
    // including a save/parse round trip.
    let mut pf = crate::prefs::PrefsFile::parse("machine newworld\n");
    pf.set("ether", "");
    let mut pf = crate::prefs::PrefsFile::parse(&pf.serialize());
    normalize_newworld_prefs(&mut pf);
    assert_eq!(pf.get("ether"), Some(""));

    for vde in ["vde", "vde:/tmp/switch"] {
        let mut pf = crate::prefs::PrefsFile::parse(&format!("machine newworld\nether {vde}\n"));
        normalize_newworld_prefs(&mut pf);
        assert_eq!(pf.get("ether"), Some(vde));
    }
}

#[test]
fn enforce_newworld_prefs_file_backfills_extfs_false_and_preserves_explicit_dir() {
    with_temp_dir(|_| {
        // `small_native_profile()` creates a NewWorld prefs file without an `extfs` line.
        let profile = small_native_profile();
        let prefs_path = vm_dir_for(&profile.id).join("prefs");
        assert_eq!(
            crate::prefs::load_prefs(&prefs_path).unwrap().get("extfs"),
            None
        );

        enforce_newworld_prefs_file(&profile.id).unwrap();
        assert_eq!(
            crate::prefs::load_prefs(&prefs_path).unwrap().get("extfs"),
            Some("false")
        );

        // An explicit user `extfs <dir>` entry must survive enforcement untouched.
        let mut pf = crate::prefs::load_prefs(&prefs_path).unwrap();
        pf.set("extfs", "/Users/example/Shared Folder");
        crate::prefs::save_prefs(&prefs_path, &pf).unwrap();

        enforce_newworld_prefs_file(&profile.id).unwrap();
        assert_eq!(
            crate::prefs::load_prefs(&prefs_path).unwrap().get("extfs"),
            Some("/Users/example/Shared Folder")
        );
    });
}

#[test]
fn test_newworld_rejects_blank_disk_mode() {
    with_temp_dir(|_| {
        let mut req = sample_request();
        req.machine_target = "newworld".to_string();
        let err = create_profile(&req).unwrap_err();
        assert!(err.contains("existing bootable"));
    });
}

#[test]
fn test_newworld_prefs_sync_preserves_media_source() {
    with_temp_dir(|_| {
        let mut req = sample_request();
        req.machine_target = "newworld".to_string();
        req.disk_mode = "existing".to_string();
        req.disk_path = "/path/to/source.hfs".to_string();
        let profile = create_profile(&req).unwrap();

        let prefs_path = vm_library_dir().join(&profile.id).join("prefs");
        let mut pf = crate::prefs::load_prefs(&prefs_path).unwrap();
        pf.set("ramsize", "512M");
        crate::prefs::save_prefs(&prefs_path, &pf).unwrap();
        sync_profile_from_prefs(&profile.id).unwrap();

        let updated = get_profile(&profile.id).unwrap();
        assert_eq!(updated.disk_paths, vec!["/path/to/source.hfs"]);
        assert_eq!(updated.ram_mb, 512);
    });
}

#[test]
fn test_newworld_source_replacement_refuses_persistent_install_disk() {
    with_temp_dir(|_| {
        let mut req = sample_request();
        req.machine_target = "newworld".to_string();
        req.disk_mode = "existing".to_string();
        req.disk_path = "/path/to/source.hfs".to_string();
        let profile = create_profile(&req).unwrap();

        // Plain protected source media remains replaceable.
        set_newworld_media_source(&profile.id, "/path/to/replacement.iso".to_string()).unwrap();
        assert_eq!(
            get_profile(&profile.id).unwrap().disk_paths,
            vec!["/path/to/replacement.iso"]
        );

        // Any install-partition state changes the storage role: disk_paths[0] is now a
        // durable VM disk, and replacing just that path would orphan it while retaining
        // metadata for the old partition map.
        update_metadata(&profile.id, |vm| {
            vm.installer_partition = Some(6);
            vm.installed_partition = Some(7);
            vm.active_boot_partition = Some(6);
        })
        .unwrap();
        let before = get_profile(&profile.id).unwrap();
        let err = set_newworld_media_source(&profile.id, "/path/to/wrong-disk.iso".to_string())
            .unwrap_err();
        assert!(err.contains("owns a writable install disk"));

        let after = get_profile(&profile.id).unwrap();
        assert_eq!(after.disk_paths, before.disk_paths);
        assert_eq!(after.installer_partition, before.installer_partition);
        assert_eq!(after.installed_partition, before.installed_partition);
        assert_eq!(after.active_boot_partition, before.active_boot_partition);
    });
}

#[test]
fn test_create_disk_image() {
    with_temp_dir(|_| {
        let profile = create_profile(&sample_request()).unwrap();
        assert_eq!(profile.disk_paths.len(), 1);
        let disk = Path::new(&profile.disk_paths[0]);
        assert!(disk.exists(), "disk image must be created");
        let meta = fs::metadata(disk).unwrap();
        assert_eq!(meta.len(), 2 * 1024 * 1024 * 1024, "disk should be 2 GB");
    });
}

#[cfg(test)]
#[test]
fn test_create_delete_roundtrip() {
    with_temp_dir(|_| {
        let profile = create_profile(&sample_request()).unwrap();
        let id = profile.id.clone();

        assert_eq!(list_profiles().len(), 1);
        assert!(get_profile(&id).is_ok());

        delete_profile(&id).unwrap();
        assert_eq!(list_profiles().len(), 0);
        assert!(get_profile(&id).is_err());
        assert!(
            !vm_library_dir().join(&id).exists(),
            "VM dir should be removed"
        );
    });
}

#[test]
fn test_delete_manifest_failure_preserves_profile_and_bundle() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::test_delete_manifest_failure_preserves_profile_and_bundle_isolated_worker",
    );
}
#[cfg(test)]
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn test_delete_manifest_failure_preserves_profile_and_bundle_isolated_worker() {
    (|| {
        with_temp_dir(|_| {
            let profile = create_profile(&sample_request()).unwrap();
            let id = profile.id.clone();
            let vm_dir = vm_library_dir().join(&id);
            let marker = vm_dir.join("delete-ordering-marker");
            fs::write(&marker, b"must survive rollback").unwrap();
            let manifest_before = fs::read(manifest_path()).unwrap();

            *TEST_MANIFEST_SAVE_ERROR
                .lock()
                .unwrap_or_else(|poisoned| poisoned.into_inner()) = true;
            let error = delete_profile(&id).unwrap_err();
            *TEST_MANIFEST_SAVE_ERROR
                .lock()
                .unwrap_or_else(|poisoned| poisoned.into_inner()) = false;

            assert!(error.contains("Mac bundle was restored"));
            assert!(
                vm_dir.exists(),
                "failed deletion must preserve the VM bundle"
            );
            assert_eq!(fs::read(&marker).unwrap(), b"must survive rollback");
            assert_eq!(fs::read(manifest_path()).unwrap(), manifest_before);
            assert!(
                get_profile(&id).is_ok(),
                "failed deletion must preserve the profile"
            );

            delete_profile(&id).unwrap();
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn test_rename_profile() {
    with_temp_dir(|_| {
        let profile = create_profile(&sample_request()).unwrap();
        rename_profile(&profile.id, "Renamed Mac").unwrap();
        let updated = get_profile(&profile.id).unwrap();
        assert_eq!(updated.name, "Renamed Mac");

        sync_profile_display_title(&updated).unwrap();
        let prefs =
            crate::prefs::load_prefs(&vm_library_dir().join(&updated.id).join("prefs")).unwrap();
        assert_eq!(prefs.get("title"), Some("Renamed Mac"));

        delete_profile(&profile.id).unwrap();
    });
}

#[test]
fn display_title_is_safe_for_the_line_oriented_prefs_file() {
    assert_eq!(display_title("  Mac OS 9\nStudio  "), "Mac OS 9 Studio");
    assert_eq!(display_title("Studio\0Mac\u{7}"), "Studio Mac");
    assert_eq!(display_title("\t\n"), "Classic Mac");
}

#[test]
fn existing_profile_title_is_synced_before_launch() {
    with_temp_dir(|_| {
        let profile = create_profile(&sample_request()).unwrap();
        let prefs_path = vm_library_dir().join(&profile.id).join("prefs");
        let mut prefs = crate::prefs::load_prefs(&prefs_path).unwrap();
        prefs.set("title", "SheepShaver");
        crate::prefs::save_prefs(&prefs_path, &prefs).unwrap();

        sync_profile_display_title(&profile).unwrap();

        let prefs = crate::prefs::load_prefs(&prefs_path).unwrap();
        assert_eq!(prefs.get("title"), Some("Test Mac"));
    });
}

#[test]
fn test_duplicate_profile() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::test_duplicate_profile_isolated_worker",
    );
}
#[cfg(test)]
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn test_duplicate_profile_isolated_worker() {
    (|| {
        with_temp_dir(|root| {
            let original = create_profile(&sample_request()).unwrap();
            assert!(
                !original.ati_graphics,
                "new Macs retain the compatible default"
            );
            update_metadata(&original.id, |profile| profile.ati_graphics = true).unwrap();
            let original_dir = vm_library_dir().join(&original.id);
            let logs_dir = original_dir.join("logs");
            fs::create_dir_all(&logs_dir).unwrap();
            let prior_log = logs_dir.join("prior.log");
            fs::write(&prior_log, "prior run").unwrap();
            let external_log = root.join("external-log-preserved");
            fs::write(&external_log, b"outside bundle; never cleanup authority").unwrap();
            #[cfg(unix)]
            std::os::unix::fs::symlink(&external_log, original_dir.join("last_run.log")).unwrap();
            #[cfg(not(unix))]
            fs::write(original_dir.join("last_run.log"), "prior run").unwrap();
            fs::write(original_dir.join("rpc_socket"), "/tmp/stale.sock").unwrap();
            fs::write(original_dir.join(".storage.lock"), "").unwrap();
            let uc_dir = original_dir.join("unclassic");
            fs::create_dir_all(&uc_dir).unwrap();
            fs::write(uc_dir.join("uc-supervisor.log"), "stale").unwrap();
            #[cfg(unix)]
            {
                use std::os::unix::ffi::OsStrExt;
                let fifo =
                    std::ffi::CString::new(uc_dir.join("uc3").as_os_str().as_bytes()).unwrap();
                assert_eq!(unsafe { libc::mkfifo(fifo.as_ptr(), 0o600) }, 0);
            }
            fs::write(original_dir.join("unclassic-apps.dsk"), "apps-disk").unwrap();

            let copy = duplicate_profile(&original.id, "Copy of Test").unwrap();

            assert_ne!(original.id, copy.id);
            assert!(copy.id.ends_with(".sheepvm"));
            assert_eq!(copy.name, "Copy of Test");
            assert!(
                copy.ati_graphics,
                "duplication preserves explicit hardware intent"
            );
            let prefs =
                crate::prefs::load_prefs(&vm_library_dir().join(&copy.id).join("prefs")).unwrap();
            assert_eq!(prefs.get("title"), Some("Copy of Test"));
            assert_eq!(list_profiles().len(), 2);

            for disk in &copy.disk_paths {
                assert!(
                    disk.contains(&copy.id),
                    "disk path should reference the new VM dir"
                );
                assert!(
                    !disk.contains(&original.id),
                    "disk path must not reference the original"
                );
            }

            let copy_prefs_path = vm_library_dir().join(&copy.id).join("prefs");
            assert!(copy_prefs_path.exists());
            let copy_dir = vm_library_dir().join(&copy.id);
            assert!(fs::symlink_metadata(copy_dir.join("last_run.log")).is_err());
            assert!(fs::symlink_metadata(copy_dir.join("logs")).is_err());
            assert!(fs::symlink_metadata(copy_dir.join("rpc_socket")).is_err());
            assert!(fs::symlink_metadata(copy_dir.join(".storage.lock")).is_err());
            assert!(fs::symlink_metadata(copy_dir.join("unclassic")).is_err());
            assert!(fs::symlink_metadata(copy_dir.join("unclassic-apps.dsk")).is_err());
            let copy_prefs = crate::prefs::load_prefs(&copy_prefs_path).unwrap();
            assert_eq!(copy_prefs.get("vncserver"), None);
            assert_eq!(copy_prefs.get("vncport"), None);

            delete_profile(&original.id).unwrap();
            delete_profile(&copy.id).unwrap();
            assert_eq!(
                fs::read(&external_log).unwrap(),
                b"outside bundle; never cleanup authority"
            );
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn new_profiles_receive_the_original_default_chime_without_retrofitting_old_manifests() {
    with_temp_dir(|_| {
        let profile = create_profile(&sample_request()).unwrap();
        assert_eq!(
            profile.startup_sound.as_deref(),
            Some(DEFAULT_STARTUP_SOUND_FILE_NAME)
        );
        assert_eq!(
            profile.startup_sound_name.as_deref(),
            Some(DEFAULT_STARTUP_SOUND_DISPLAY_NAME)
        );
        let installed = startup_sound_path(&profile).expect("new Mac owns the default chime");
        assert_eq!(fs::read(installed).unwrap(), DEFAULT_STARTUP_SOUND_BYTES);
        assert_eq!(
            format!("{:x}", Sha256::digest(DEFAULT_STARTUP_SOUND_BYTES)),
            "f5742cfa6db90a3623fe8c1c57d5f3b84ac224cd765421f10e17d5d3283e504c",
            "the reviewed WAV and its deterministic generator must change together"
        );

        // Absence remains meaningful migration state. Deserializing an older manifest must
        // stay silent; treating a missing key as "built in" would surprise every existing VM
        // on its first launch after an upgrade.
        let mut old_manifest = serde_json::to_value(&profile).unwrap();
        old_manifest
            .as_object_mut()
            .unwrap()
            .remove("startup_sound");
        old_manifest
            .as_object_mut()
            .unwrap()
            .remove("startup_sound_name");
        let migrated: VmProfile = serde_json::from_value(old_manifest).unwrap();
        assert!(migrated.startup_sound.is_none());
        assert!(migrated.startup_sound_name.is_none());
    });
}

#[test]
fn startup_sound_is_validated_owned_and_copied_with_the_vm() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::startup_sound_is_validated_owned_and_copied_with_the_vm_isolated_worker",
    );
}
#[cfg(test)]
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn startup_sound_is_validated_owned_and_copied_with_the_vm_isolated_worker() {
    (|| {
        with_temp_dir(|root| {
            let profile = create_profile(&sample_request()).unwrap();
            let source = root.join("My Chime.wav");
            fs::write(&source, minimal_wav()).unwrap();

            let configured = set_startup_sound(&profile.id, source.to_str()).unwrap();
            assert_eq!(
                configured.startup_sound_name.as_deref(),
                Some("My Chime.wav")
            );
            let managed = startup_sound_path(&configured).expect("managed recording must exist");
            assert!(managed.starts_with(vm_dir_for(&profile.id)));
            assert_eq!(fs::read(&managed).unwrap(), fs::read(&source).unwrap());

            // The selected source is not a lifetime dependency after import.
            fs::remove_file(&source).unwrap();
            assert!(startup_sound_path(&get_profile(&profile.id).unwrap()).is_some());

            let copy = duplicate_profile(&profile.id, "Chiming Copy").unwrap();
            let copied_sound =
                startup_sound_path(&copy).expect("duplicate keeps its own recording");
            assert!(copied_sound.starts_with(vm_dir_for(&copy.id)));
            assert_eq!(fs::read(copied_sound).unwrap(), fs::read(&managed).unwrap());

            let cleared = set_startup_sound(&profile.id, None).unwrap();
            assert!(cleared.startup_sound.is_none());
            assert!(!managed.exists(), "clear removes only the VM-owned copy");

            let restored = use_default_startup_sound(&profile.id).unwrap();
            assert_eq!(
                restored.startup_sound_name.as_deref(),
                Some(DEFAULT_STARTUP_SOUND_DISPLAY_NAME)
            );
            assert_eq!(
                fs::read(startup_sound_path(&restored).unwrap()).unwrap(),
                DEFAULT_STARTUP_SOUND_BYTES,
                "the explicit default choice restores the embedded bytes"
            );
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn startup_sound_checks_file_contents_not_just_the_extension() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::startup_sound_checks_file_contents_not_just_the_extension_isolated_worker",
    );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn startup_sound_checks_file_contents_not_just_the_extension_isolated_worker() {
    (|| {
        with_temp_dir(|root| {
            let profile = create_profile(&sample_request()).unwrap();
            let disguised = root.join("not-a-sound.wav");
            fs::write(&disguised, b"this is not RIFF/WAVE").unwrap();
            assert!(set_startup_sound(&profile.id, disguised.to_str())
                .unwrap_err()
                .contains("file contents did not match"));

            let aiff = root.join("valid.aif");
            fs::write(&aiff, minimal_aiff()).unwrap();
            assert!(set_startup_sound(&profile.id, aiff.to_str()).is_ok());
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn test_sync_profile_from_prefs() {
    with_temp_dir(|_| {
        let profile = create_profile(&sample_request()).unwrap();

        let prefs_path = vm_library_dir().join(&profile.id).join("prefs");
        let mut pf = crate::prefs::load_prefs(&prefs_path).unwrap();
        pf.set("ramsize", "512M");
        pf.set("screen", "win/800/600");
        crate::prefs::save_prefs(&prefs_path, &pf).unwrap();

        sync_profile_from_prefs(&profile.id).unwrap();
        let updated = get_profile(&profile.id).unwrap();
        assert_eq!(updated.ram_mb, 512);
        assert_eq!(updated.screen, "win/800/600");

        delete_profile(&profile.id).unwrap();
    });
}

#[test]
fn test_duplicate_warns_on_external_disks() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::test_duplicate_warns_on_external_disks_isolated_worker",
    );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn test_duplicate_warns_on_external_disks_isolated_worker() {
    (|| {
        with_temp_dir(|_| {
            let mut req = sample_request();
            req.disk_mode = "existing".to_string();
            req.disk_path = "/Users/Shared/macemu/external.dsk".to_string();

            let original = create_profile(&req).unwrap();
            let copy = duplicate_profile(&original.id, "Copy").unwrap();

            assert!(
                copy.shared_disk_warning.is_some(),
                "should warn about shared external disk"
            );
            assert!(copy
                .shared_disk_warning
                .as_ref()
                .unwrap()
                .contains("external.dsk"));

            delete_profile(&original.id).unwrap();
            delete_profile(&copy.id).unwrap();
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn test_import_newworld_cd_becomes_single_managed_media_source() {
    with_temp_dir(|dir| {
        let imported = dir.join("imported_prefs");
        fs::write(
                &imported,
                "rom /legacy/newworld.rom\nmachine newworld\ncdrom /media/install.iso\nbootdriver -62\n",
            )
            .unwrap();

        let profile = import_from_prefs_file(imported.to_str().unwrap(), "Imported").unwrap();
        assert_eq!(profile.machine_target, "newworld");
        assert!(profile.ati_graphics);
        assert_eq!(
            profile.rom_override.as_deref(),
            Some("/legacy/newworld.rom")
        );
        assert_eq!(profile.disk_paths, vec!["/media/install.iso"]);
        assert!(profile.cd_path.is_empty());

        let pf =
            crate::prefs::load_prefs(&vm_library_dir().join(&profile.id).join("prefs")).unwrap();
        assert_eq!(pf.get("rom"), Some("@asset:rom-newworld@"));
        assert!(pf.get_all("disk").is_empty());
        assert!(pf.get_all("cdrom").is_empty());
        assert_eq!(pf.get("dynamic_resize"), Some("false"));
        assert_eq!(pf.get("video_mode_list"), None);
    });
}

#[test]
fn historical_media_rom_has_unrecorded_partition_provenance() {
    let historical = serde_json::json!({
        "path": "/cache/rom", "family": "v02.28", "asset": "rom-newworld-922",
        "sha256": "synthetic", "md5": "synthetic", "source_path": "/source/disk",
        "source_size": 4096, "source_mtime_ns": 1, "filesystem": "hfsplus",
        "catalog_path": "/System Folder/ROM"
    });
    let binding: MediaRom = serde_json::from_value(historical).unwrap();
    assert_eq!(binding.partition_index, None);
    assert_eq!(binding.partition_offset_bytes, None);
    assert_eq!(binding.partition_size_bytes, None);
    let encoded = serde_json::to_value(binding).unwrap();
    assert!(encoded["partition_index"].is_null());
    assert!(encoded["partition_offset_bytes"].is_null());
    assert!(encoded["partition_size_bytes"].is_null());
}

#[test]
fn implicit_existing_newworld_selection_can_bind_to_media_but_explicit_override_cannot() {
    with_temp_dir(|_| {
        crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::implicit_existing_newworld_selection_fork_control_child",
        )
    });
}
#[test]
#[ignore = "actual isolated media-ROM/fork control, invoked by its owning test"]
fn implicit_existing_newworld_selection_fork_control_child() {
    with_temp_dir(|_| {
        let mut req = sample_request();
        req.machine_target = "newworld".into();
        req.storage_topology = String::new();
        req.disk_mode = "existing".into();
        req.disk_path = "/source/boot.iso".into();
        let original = create_profile(&req).unwrap();
        let binding = MediaRom {
            path: "/cache/selected.rom".into(),
            family: "v02.28".into(),
            asset: "rom-newworld-922".into(),
            sha256: "synthetic".into(),
            md5: "synthetic".into(),
            source_path: "/source/boot.iso".into(),
            source_size: 1024,
            source_mtime_ns: 1,
            filesystem: "hfs".into(),
            catalog_path: "System Folder:ROM".into(),
            partition_index: Some(6),
            partition_offset_bytes: Some(512),
            partition_size_bytes: Some(512),
        };
        let inherited = crate::manifest_store::test_child_paused_after_fork(&vm_library_dir());
        let migrated = update_media_rom(&original.id, binding.clone());
        inherited.finish();
        let migrated = migrated.unwrap();
        assert_eq!(migrated.rom_path, binding.path);
        let persisted = get_profile(&original.id).unwrap().media_rom.unwrap();
        assert_eq!(persisted.source_path, binding.source_path);
        assert_eq!(persisted.partition_index, Some(6));
        assert_eq!(persisted.partition_offset_bytes, Some(512));
        assert_eq!(persisted.partition_size_bytes, Some(512));
        update_metadata(&original.id, |p| {
            p.rom_override = Some("/chosen.rom".into())
        })
        .unwrap();
        assert!(update_media_rom(&original.id, binding).is_err());
        assert_eq!(
            get_profile(&original.id).unwrap().rom_override.as_deref(),
            Some("/chosen.rom")
        );
    });
    crate::manifest_store::test_fork_control_complete();
}

fn prepare_policy_fixture() -> VmProfile {
    let mut req = sample_request();
    req.machine_target = "newworld".into();
    req.disk_mode = "existing".into();
    req.disk_path = "/synthetic/managed-source.iso".into();
    let p = create_profile(&req).unwrap();
    update_metadata(&p.id, |p| {
        p.ati_graphics = false;
        p.graphics_adapter = None;
        p.graphics_choice_remembered = false;
        p.graphics_policy_version = 0;
    })
    .unwrap();
    let path = vm_dir_for(&p.id).join("prefs");
    let mut prefs = crate::prefs::load_prefs(&path).unwrap();
    prefs.add("disk", "/synthetic/legacy.dsk");
    prefs.add("cdrom", "/synthetic/legacy.iso");
    prefs.set("dynamic_resize", "true");
    crate::prefs::save_prefs(&path, &prefs).unwrap();
    fs::write(vm_dir_for(&p.id).join("nvram"), [0, 255, 129, 0, 66]).unwrap();
    let mut raw = crate::manifest_store::load::<serde_json::Value>(&manifest_path()).unwrap();
    raw[0]["future_private"] = serde_json::json!({"zero":0,"opaque":[255,0,17]});
    crate::manifest_store::commit(&raw, false, None).unwrap();
    p
}
#[test]
fn explicit_policy_migration_requires_custody_and_read_views_do_not_write() {
    crate::manifest_store::test_run_isolated_fork_control(
            "vm::tests::explicit_policy_migration_requires_custody_and_read_views_do_not_write_isolated_worker",
        );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn explicit_policy_migration_requires_custody_and_read_views_do_not_write_isolated_worker() {
    (|| {
        with_temp_dir(|_| {
            let p = prepare_policy_fixture();
            let prefs = fs::read(vm_dir_for(&p.id).join("prefs")).unwrap();
            let manifest = fs::read(manifest_path()).unwrap();
            let lease = lock_storage(&p.id).unwrap();
            let _ = list_profiles();
            let _ = get_profile(&p.id).unwrap();
            assert!(migrate_profile_policies(&p.id).is_err());
            assert_eq!(fs::read(manifest_path()).unwrap(), manifest);
            assert_eq!(fs::read(vm_dir_for(&p.id).join("prefs")).unwrap(), prefs);
            drop(lease);
            migrate_profile_policies(&p.id).unwrap();
            assert_eq!(
                fs::read(vm_dir_for(&p.id).join("nvram")).unwrap(),
                [0, 255, 129, 0, 66]
            );
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}
#[test]
fn policy_original_library_edit_after_admission_keeps_marker() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::policy_original_library_edit_after_admission_keeps_marker_isolated_worker",
    );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn policy_original_library_edit_after_admission_keeps_marker_isolated_worker() {
    (|| {
        for stage in ["marker_unlink", "manifest_commit_done", "prefs_rename"] {
            with_temp_dir(|_| {
                let p = prepare_policy_fixture();
                let bundle = vm_dir_for(&p.id);
                profile_policy::configure_original_edit(&bundle, stage);
                let result = migrate_profile_policies(&p.id);
                let (hit, _) = profile_policy::take_fault();
                assert!(hit, "archive edit seam {stage}");
                assert!(
                    result.is_err(),
                    "changed exact original accepted at {stage}"
                );
                assert!(
                    bundle.join(POLICY_MARKER).is_file(),
                    "marker cleared at {stage}"
                );
                let pending: serde_json::Value =
                    serde_json::from_slice(&fs::read(bundle.join(POLICY_MARKER)).unwrap()).unwrap();
                let archive = bundle
                    .join(".policy-migrations")
                    .join(pending["nonce"].as_str().unwrap());
                let changed = fs::read(archive.join("old.library.json")).unwrap();
                assert_eq!(changed.last(), Some(&b' '));
                assert!(
                    resume_profile_policy_migration(&p.id, pending["nonce"].as_str().unwrap())
                        .is_err()
                );
                assert_eq!(fs::read(archive.join("old.library.json")).unwrap(), changed);
                assert!(bundle.join(POLICY_MARKER).is_file());
            });
        }
    })();
    crate::manifest_store::test_fork_control_complete();
}
#[test]
fn profile_policy_fault_matrix() {
    let mut stages = Vec::new();
    with_temp_dir(|_| {
        let p = prepare_policy_fixture();
        profile_policy::configure_fault(&vm_dir_for(&p.id), "", false);
        migrate_profile_policies(&p.id).unwrap();
        let (hit, trace) = profile_policy::take_fault();
        assert!(!hit && trace.len() > 50);
        stages = trace;
    });
    let mut count = 0;
    let mut resumed = 0;
    for crash in [false, true] {
        for stage in &stages {
            let root = std::env::temp_dir().join(format!(
                "ns-policy-cut-{}-{}",
                std::process::id(),
                count
            ));
            fs::create_dir(&root).unwrap();
            let cut = std::process::Command::new(std::env::current_exe().unwrap())
                .args([
                    "--ignored",
                    "--exact",
                    "vm::tests::profile_policy_fault_child",
                    "--nocapture",
                ])
                .env("NS_TEST_POLICY_ROOT", &root)
                .env("NS_TEST_POLICY_STAGE", stage)
                .env("NS_TEST_POLICY_CRASH", if crash { "1" } else { "0" })
                .status()
                .unwrap();
            assert_eq!(
                cut.code(),
                Some(if crash { 97 } else { 0 }),
                "cut {stage} crash{crash}"
            );
            let check = std::process::Command::new(std::env::current_exe().unwrap())
                .args([
                    "--ignored",
                    "--exact",
                    "vm::tests::profile_policy_resume_child",
                    "--nocapture",
                ])
                .env("NS_TEST_POLICY_ROOT", &root)
                .status()
                .unwrap();
            assert!(check.success(), "resume {stage} crash{crash}");
            let result: serde_json::Value =
                serde_json::from_slice(&fs::read(root.join("resume-result.json")).unwrap())
                    .unwrap();
            if result["resumed"] == true {
                resumed += 1;
            }
            fs::remove_dir_all(root).unwrap();
            count += 1;
        }
    }
    println!("POLICY-CRASH-MATRIX: {} indexed effect boundaries, {} error/actual-process-crash cases, {} resumed, {} unsupported preserved",stages.len(),count,resumed,count-resumed);
}
#[test]
#[ignore = "isolated actual policy error/crash child"]
fn profile_policy_fault_child() {
    let root = PathBuf::from(std::env::var_os("NS_TEST_POLICY_ROOT").unwrap());
    set_acceptance_vm_library(root.clone()).unwrap();
    let p = prepare_policy_fixture();
    let bundle = vm_dir_for(&p.id);
    let prefs = fs::read(bundle.join("prefs")).unwrap();
    let manifest = fs::read(manifest_path()).unwrap();
    fs::write(root.join("fixture.json"),serde_json::to_vec(&serde_json::json!({"id":p.id,"old_prefs_hex":prefs.iter().map(|b|format!("{b:02x}")).collect::<String>(),"old_library_sha256":format!("{:x}",Sha256::digest(&manifest))})).unwrap()).unwrap();
    let stage = std::env::var("NS_TEST_POLICY_STAGE").unwrap();
    let crash = std::env::var("NS_TEST_POLICY_CRASH").unwrap() == "1";
    profile_policy::configure_fault(&bundle, &stage, crash);
    let result = migrate_profile_policies(&p.id);
    let (hit, _) = profile_policy::take_fault();
    assert!(hit && result.is_err(), "unreached/non-refused cut {stage}");
}
#[test]
#[ignore = "fresh-owned policy resume and preservation child"]
fn profile_policy_resume_child() {
    let root = PathBuf::from(std::env::var_os("NS_TEST_POLICY_ROOT").unwrap());
    set_acceptance_vm_library(root.clone()).unwrap();
    let fixture: serde_json::Value =
        serde_json::from_slice(&fs::read(root.join("fixture.json")).unwrap()).unwrap();
    let id = fixture["id"].as_str().unwrap();
    let bundle = vm_dir_for(id);
    if root.join(crate::manifest_store::PENDING_NAME).exists() {
        let p: serde_json::Value = serde_json::from_slice(
            &fs::read(root.join(crate::manifest_store::PENDING_NAME)).unwrap(),
        )
        .unwrap();
        settle_manifest_publication(p["nonce"].as_str().unwrap()).unwrap();
    }
    let entries = fs::read_dir(bundle.join(".policy-migrations"))
        .ok()
        .into_iter()
        .flatten()
        .collect::<Result<Vec<_>, _>>()
        .unwrap();
    let resumed = entries.first().is_some_and(|entry| {
        resume_profile_policy_migration(id, entry.file_name().to_str().unwrap()).is_ok()
    });
    let active = fs::read(manifest_path()).unwrap();
    let actual: serde_json::Value = serde_json::from_slice(&active).unwrap();
    let record = actual["profiles"]
        .as_array()
        .unwrap()
        .iter()
        .find(|r| r["id"] == id)
        .unwrap();
    assert_eq!(
        record["future_private"],
        serde_json::json!({"zero":0,"opaque":[255,0,17]})
    );
    if resumed {
        assert_eq!(record["graphics_policy_version"], 1);
        assert_eq!(record["ati_graphics"], true);
        assert!(!bundle.join(POLICY_MARKER).exists());
    }
    let old_hex = fixture["old_prefs_hex"].as_str().unwrap();
    let current = fs::read(bundle.join("prefs")).unwrap();
    let mut prefs_reachable = current
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect::<String>()
        == old_hex;
    for entry in &entries {
        if let Ok(bytes) = fs::read(entry.path().join("old.prefs")) {
            prefs_reachable |=
                bytes.iter().map(|b| format!("{b:02x}")).collect::<String>() == old_hex;
        }
    }
    assert!(prefs_reachable);
    let old_hash = fixture["old_library_sha256"].as_str().unwrap();
    let library_reachable = format!("{:x}", Sha256::digest(&active)) == old_hash
        || fs::read(
            root.join(".manifest-originals")
                .join(format!("{old_hash}.json")),
        )
        .is_ok_and(|b| format!("{:x}", Sha256::digest(b)) == old_hash);
    assert!(library_reachable);
    assert_eq!(
        fs::read(bundle.join("nvram")).unwrap(),
        [0, 255, 129, 0, 66]
    );
    fs::write(
        root.join("resume-result.json"),
        serde_json::to_vec(&serde_json::json!({"resumed":resumed})).unwrap(),
    )
    .unwrap();
}

#[test]
fn test_existing_newworld_prefs_are_migrated_with_backup() {
    with_temp_dir(|_| {
        let mut req = sample_request();
        req.machine_target = "newworld".to_string();
        req.disk_mode = "existing".to_string();
        req.disk_path = "/media/managed-source.iso".to_string();
        let profile = create_profile(&req).unwrap();
        let prefs_path = vm_library_dir().join(&profile.id).join("prefs");
        let mut pf = crate::prefs::load_prefs(&prefs_path).unwrap();
        pf.add("disk", "/media/legacy-direct.dsk");
        pf.add("cdrom", "/media/legacy.iso");
        pf.remove_all("dynamic_resize");
        pf.remove_all("video_mode_list");
        crate::prefs::save_prefs(&prefs_path, &pf).unwrap();

        let prefs_before = fs::read(&prefs_path).unwrap();
        let manifest_before = fs::read(manifest_path()).unwrap();
        let _view = get_profile(&profile.id).unwrap();
        let _list = list_profiles();
        assert_eq!(
            fs::read(&prefs_path).unwrap(),
            prefs_before,
            "lookup must not rewrite prefs"
        );
        assert_eq!(
            fs::read(manifest_path()).unwrap(),
            manifest_before,
            "lookup must not migrate library"
        );
        let migrated = migrate_profile_policies(&profile.id).unwrap();
        assert_eq!(migrated.disk_paths, vec!["/media/managed-source.iso"]);
        let migrated_prefs = crate::prefs::load_prefs(&prefs_path).unwrap();
        assert!(migrated_prefs.get_all("disk").is_empty());
        assert!(migrated_prefs.get_all("cdrom").is_empty());
        assert_eq!(migrated_prefs.get("dynamic_resize"), None);
        assert_eq!(migrated_prefs.get("video_mode_list"), None);
        assert!(prefs_path.with_extension("pre-newworld-migration").exists());
    });
}

#[test]
fn legacy_newworld_profile_migrates_once_to_exact_ps_default() {
    with_temp_dir(|_| {
        let mut req = sample_request();
        req.machine_target = "newworld".to_string();
        req.disk_mode = "existing".to_string();
        req.disk_path = "/media/managed-source.iso".to_string();
        let profile = create_profile(&req).unwrap();
        update_metadata(&profile.id, |vm| {
            vm.ati_graphics = false;
            vm.graphics_adapter = None;
            vm.graphics_choice_remembered = false;
            vm.graphics_policy_version = 0;
        })
        .unwrap();
        let prefs_path = vm_library_dir().join(&profile.id).join("prefs");
        let mut prefs = crate::prefs::load_prefs(&prefs_path).unwrap();
        prefs.set("dynamic_resize", "true");
        crate::prefs::save_prefs(&prefs_path, &prefs).unwrap();

        let prefs_before = fs::read(&prefs_path).unwrap();
        let manifest_before = fs::read(manifest_path()).unwrap();
        let _view = get_profile(&profile.id).unwrap();
        let _list = list_profiles();
        assert_eq!(
            fs::read(&prefs_path).unwrap(),
            prefs_before,
            "lookup must not rewrite prefs"
        );
        assert_eq!(
            fs::read(manifest_path()).unwrap(),
            manifest_before,
            "lookup must not migrate library"
        );
        let migrated = migrate_profile_policies(&profile.id).unwrap();
        assert!(migrated.ati_graphics);
        assert!(!migrated.r100_graphics);
        assert_eq!(migrated.graphics_policy_version, 1);
        assert_eq!(
            crate::prefs::load_prefs(&prefs_path)
                .unwrap()
                .get("dynamic_resize"),
            Some("true")
        );
        assert!(prefs_path.with_extension("pre-newworld-migration").exists());

        update_metadata(&profile.id, |vm| vm.ati_graphics = false).unwrap();
        assert!(
            !get_profile(&profile.id).unwrap().ati_graphics,
            "version-1 Default Display is an explicit stable opt-out"
        );
    });
}

#[test]
fn test_intermediate_follow_profile_gets_full_mode_list() {
    with_temp_dir(|_| {
        let mut req = sample_request();
        req.machine_target = "newworld".to_string();
        req.disk_mode = "existing".to_string();
        req.disk_path = "/media/managed-source.iso".to_string();
        let profile = create_profile(&req).unwrap();
        let prefs_path = vm_library_dir().join(&profile.id).join("prefs");
        let mut pf = crate::prefs::load_prefs(&prefs_path).unwrap();
        pf.set("dynamic_resize", "true");
        pf.remove_all("video_mode_list");
        crate::prefs::save_prefs(&prefs_path, &pf).unwrap();

        let before = fs::read(&prefs_path).unwrap();
        let _ = get_profile(&profile.id).unwrap();
        assert_eq!(fs::read(&prefs_path).unwrap(), before);
        migrate_profile_policies(&profile.id).unwrap();
        let migrated_prefs = crate::prefs::load_prefs(&prefs_path).unwrap();
        assert_eq!(migrated_prefs.get("dynamic_resize"), Some("true"));
        assert_eq!(migrated_prefs.get("video_mode_list"), Some("full"));
        assert!(prefs_path.with_extension("pre-newworld-migration").exists());
    });
}

#[test]
fn test_follow_mode_list_migration_preserves_explicit_policy() {
    let mut explicit_legacy = crate::prefs::PrefsFile::parse(
        "machine newworld\ndynamic_resize true\nvideo_mode_list legacy\n",
    );
    normalize_newworld_prefs(&mut explicit_legacy);
    assert_eq!(explicit_legacy.get("video_mode_list"), Some("legacy"));

    let mut follow_off = crate::prefs::PrefsFile::parse("machine newworld\ndynamic_resize false\n");
    normalize_newworld_prefs(&mut follow_off);
    assert_eq!(follow_off.get("video_mode_list"), None);

    let mut no_resize_choice = crate::prefs::PrefsFile::parse("machine newworld\n");
    normalize_newworld_prefs(&mut no_resize_choice);
    assert_eq!(no_resize_choice.get("video_mode_list"), None);
}

#[test]
fn test_vm_id_has_sheepvm_suffix() {
    let id = make_vm_id("My Cool Mac");
    assert!(
        id.ends_with(".sheepvm"),
        "ID must end with .sheepvm, got: {}",
        id
    );
    assert!(
        id.starts_with("my-cool-mac-"),
        "ID should start with slugified name"
    );
}

#[test]
fn camera_prefs_round_trip_and_default_off() {
    with_temp_dir(|dir| {
        let off_path = dir.join("off.prefs");
        std::fs::write(&off_path, "ramsize 268435456\n").unwrap();
        let built_off = import_from_prefs_file(off_path.to_str().unwrap(), "Cam Off").unwrap();
        assert!(!built_off.camera_enabled);
        assert_eq!(built_off.camera_device, None);

        let on_path = dir.join("on.prefs");
        std::fs::write(
            &on_path,
            "ramsize 268435456\ncamera true\ncameradevice __test_pattern__\n",
        )
        .unwrap();
        let built_on = import_from_prefs_file(on_path.to_str().unwrap(), "Cam On").unwrap();
        assert!(built_on.camera_enabled);
        assert_eq!(built_on.camera_device.as_deref(), Some("__test_pattern__"));

        let synced_prefs = vm_dir_for(&built_on.id).join("prefs");
        let mut pf = crate::prefs::load_prefs(&synced_prefs).unwrap();
        pf.remove_all("camera");
        pf.remove_all("cameradevice");
        crate::prefs::save_prefs(&synced_prefs, &pf).unwrap();
        sync_profile_from_prefs(&built_on.id).unwrap();
        let after_disable = get_profile(&built_on.id).unwrap();
        assert!(!after_disable.camera_enabled);
        assert_eq!(after_disable.camera_device, None);

        let mut backfilled_pf = crate::prefs::PrefsFile::parse("ramsize 268435456\n");
        apply_camera_prefs_from_profile(&mut backfilled_pf, &built_on);
        assert_eq!(backfilled_pf.get("camera"), Some("true"));
        assert_eq!(backfilled_pf.get("cameradevice"), Some("__test_pattern__"));
    });
}

#[cfg(test)]
mod system_disk_preformat_tests {
    //! #2640 fallback contract and Mac-named file contract via pure-Rust media_ops.
    use super::*;

    fn scratch(name: &str) -> PathBuf {
        let dir =
            std::env::temp_dir().join(format!("ss-preformat-{}-{}", name, std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir_all(&dir).unwrap();
        dir
    }

    #[test]
    fn missing_installer_falls_back_to_blank_disk_at_exact_size() {
        let dir = scratch("missing-iso");
        let missing = dir.join("missing.iso");
        let made =
            create_native_system_disk(&dir, missing.to_str().unwrap(), 256 * 1024 * 1024, "")
                .unwrap();
        assert_eq!(made.format, SYSTEM_DISK_BLANK);
        let target = dir.join("system.dsk");
        assert_eq!(made.path, target.to_string_lossy());
        assert_eq!(fs::metadata(&target).unwrap().len(), 256 * 1024 * 1024);
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn no_installer_creates_blank_without_preformat_fallback_reason() {
        let dir = scratch("none");
        let made =
            create_native_system_disk(&dir, "", 256 * 1024 * 1024, "").unwrap();
        assert_eq!(made.format, SYSTEM_DISK_BLANK);
        assert!(dir.join("system.dsk").exists());
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn chosen_size_is_exact_on_created_blank_disk() {
        let dir = scratch("size");
        let size = 512 * 1024 * 1024;
        let made = create_native_system_disk(&dir, "/no-such-iso.iso", size, "").unwrap();
        assert_eq!(made.format, SYSTEM_DISK_BLANK);
        assert_eq!(fs::metadata(&made.path).unwrap().len(), size);
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn mac_name_names_the_file_and_sanitizes_volume_name() {
        let dir = scratch("named-blank");
        let made = create_native_system_disk(
            &dir,
            "/no-such-iso.iso",
            256 * 1024 * 1024,
            "Ken's Test: Mac 9",
        )
        .unwrap();
        assert_eq!(made.format, SYSTEM_DISK_BLANK);
        assert_eq!(made.path, dir.join("Ken's Test Mac 9.dsk").to_string_lossy());
        assert!(dir.join("Ken's Test Mac 9.dsk").exists());
        assert!(!dir.join(LEGACY_SYSTEM_DISK_FILE).exists());
        assert_eq!(
            crate::preformat::volume_name_for(Some("Ken's Test: Mac 9")),
            "Ken's Test Mac 9"
        );
        let _ = fs::remove_dir_all(&dir);
    }
}

#[cfg(test)]
mod system_disk_file_name_tests {
    //! #2653: the host file name sanitiser.
    use super::*;

    #[test]
    fn sanitising_rules() {
        let cases: &[(&str, &str)] = &[
            ("My Mac", "My Mac.dsk"),
            ("Ken's Test: Mac 9", "Ken's Test Mac 9.dsk"),
            ("10:30", "10-30.dsk"),
            ("Work/Play", "Work-Play.dsk"),
            ("a / b", "a b.dsk"),
            ("back\\slash", "back-slash.dsk"),
            ("...hidden", "hidden.dsk"),
            (". . .x", "x.dsk"),
            ("trailing...", "trailing.dsk"),
            ("tab\there\nnew", "tab here new.dsk"),
            ("\u{1F411} Sheep", "\u{1F411} Sheep.dsk"), // emoji are legal APFS names
            ("Caf\u{e9}", "Caf\u{e9}.dsk"),
        ];
        for (raw, want) in cases {
            assert_eq!(system_disk_file_name_for(raw), *want, "for {:?}", raw);
        }
    }

    #[test]
    fn long_names_are_cut_on_a_character_boundary() {
        let long = "\u{e9}".repeat(100);
        let file = system_disk_file_name_for(&long);
        assert_eq!(file.chars().count(), SYSTEM_DISK_STEM_MAX_CHARS + 4);
        assert!(file.ends_with(".dsk"));
        let cut_on_space = format!("{} tail", "a".repeat(SYSTEM_DISK_STEM_MAX_CHARS - 1));
        assert_eq!(
            system_disk_file_name_for(&cut_on_space),
            format!("{}.dsk", "a".repeat(SYSTEM_DISK_STEM_MAX_CHARS - 1))
        );
    }

    #[test]
    fn empty_or_reserved_results_fall_back_to_system_dsk() {
        for raw in [
            "",
            "   ",
            "...",
            "\u{0}\u{7}",
            "Exchange",
            "WORK",
            "removable",
            "combined",
            "disk",
        ] {
            assert_eq!(
                system_disk_file_name_for(raw),
                LEGACY_SYSTEM_DISK_FILE,
                "for {:?}",
                raw
            );
        }
    }

    #[test]
    fn never_yields_a_path_or_hidden_file() {
        for raw in ["../../etc/passwd", "/abs", ":", "./x", "a/../b", ".dsk"] {
            let file = system_disk_file_name_for(raw);
            assert!(
                !file.contains('/') && !file.contains(':'),
                "{:?} -> {:?}",
                raw,
                file
            );
            assert!(!file.starts_with('.'), "{:?} -> {:?}", raw, file);
            assert_eq!(
                Path::new(&file).file_name().unwrap().to_str(),
                Some(file.as_str())
            );
        }
    }

    #[test]
    fn console_transport_defaults_to_sdl3_and_migrates_legacy_novnc() {
        assert_eq!(
            ConsoleTransport::resolve(None, None),
            ConsoleTransport::Sdl3
        );
        assert_eq!(
            ConsoleTransport::resolve(Some(""), None),
            ConsoleTransport::Sdl3
        );
        assert_eq!(
            ConsoleTransport::resolve(Some("invalid"), None),
            ConsoleTransport::Sdl3
        );
        assert_eq!(
            ConsoleTransport::resolve(Some("sdl3"), None),
            ConsoleTransport::Sdl3
        );
        assert_eq!(
            ConsoleTransport::resolve(Some("SDL3"), Some(ConsoleTransport::Sdl3)),
            ConsoleTransport::Sdl3
        );
        assert_eq!(
            ConsoleTransport::resolve(Some("novnc"), Some(ConsoleTransport::Sdl3)),
            ConsoleTransport::Sdl3
        );
        assert_eq!(
            ConsoleTransport::resolve(None, Some(ConsoleTransport::Sdl3)),
            ConsoleTransport::Sdl3
        );

        let legacy: VmProfile = serde_json::from_value(serde_json::json!({
            "id": "legacy.sheepvm",
            "name": "Legacy Mac",
            "rom_path": "",
            "ram_mb": 256,
            "disk_paths": [],
            "cd_path": "",
            "screen": "win/800/600",
            "console_transport": "novnc",
        }))
        .expect("legacy novnc console_transport must still deserialize");
        assert_eq!(legacy.console_transport, Some(ConsoleTransport::Sdl3));
        assert_eq!(effective_console_transport(&legacy), ConsoleTransport::Sdl3);
    }

    #[test]
    fn apply_console_transport_prefs_strips_vnc_keys() {
        let mut sdl3_pf = crate::prefs::PrefsFile::parse("ramsize 268435456\n");
        normalize_newworld_prefs(&mut sdl3_pf);
        sdl3_pf.set("vncserver", "true");
        sdl3_pf.set("vncport", "5901");
        apply_console_transport_prefs(&mut sdl3_pf, ConsoleTransport::Sdl3);
        assert_eq!(sdl3_pf.get("vncserver"), None);
        assert_eq!(sdl3_pf.get("vncport"), None);
        assert_eq!(sdl3_pf.get("ramsize"), Some("268435456"));

        let mut oldworld_pf =
            crate::prefs::PrefsFile::parse("ramsize 134217728\nvncserver true\nvncport 5902\n");
        apply_console_transport_prefs(&mut oldworld_pf, ConsoleTransport::Sdl3);
        assert_eq!(oldworld_pf.get("vncserver"), None);
        assert_eq!(oldworld_pf.get("vncport"), None);
    }

    #[test]
    fn sheepstation_adapter_persistence_downgrade_and_policy_v0_migration() {
        // 1. Legacy v0-to-v1 migration never infers SheepStation Display.
        let v0_standard: VmProfile = serde_json::from_value(serde_json::json!({
            "id": "v0.sheepvm",
            "name": "Legacy v0",
            "rom_path": "",
            "ram_mb": 256,
            "disk_paths": [],
            "cd_path": "",
            "screen": "win/800/600",
            "machine_target": "newworld",
            "ati_graphics": false,
            "r100_graphics": false,
            "graphics_policy_version": 0,
        }))
        .unwrap();
        assert_eq!(
            resolve_graphics_adapter(&v0_standard).unwrap(),
            GraphicsAdapter::Rage128
        );

        let v0_r100: VmProfile = serde_json::from_value(serde_json::json!({
            "id": "v0-r100.sheepvm",
            "name": "Legacy v0 R100",
            "rom_path": "",
            "ram_mb": 256,
            "disk_paths": [],
            "cd_path": "",
            "screen": "win/640/480",
            "machine_target": "newworld",
            "ati_graphics": false,
            "r100_graphics": true,
            "graphics_policy_version": 0,
        }))
        .unwrap();
        assert_eq!(
            resolve_graphics_adapter(&v0_r100).unwrap(),
            GraphicsAdapter::R100
        );

        // 2. Two false legacy bits at v1 (with or without Remember) always mean Default, never SheepStation.
        for remembered in [false, true] {
            let v1_default: VmProfile = serde_json::from_value(serde_json::json!({
                "id": "v1-default.sheepvm",
                "name": "Standard",
                "rom_path": "",
                "ram_mb": 256,
                "disk_paths": [],
                "cd_path": "",
                "screen": "win/1024/768",
                "machine_target": "newworld",
                "ati_graphics": false,
                "r100_graphics": false,
                "graphics_choice_remembered": remembered,
                "graphics_policy_version": 1,
            }))
            .unwrap();
            assert_eq!(
                resolve_graphics_adapter(&v1_default).unwrap(),
                GraphicsAdapter::Default
            );
        }

        // 3. Downgrade-compatible fields written for SheepStation Display.
        let mut mac = v0_standard.clone();
        GraphicsAdapter::Sheepstation.apply_to_profile(&mut mac);
        assert!(!mac.ati_graphics);
        assert!(!mac.r100_graphics);
        assert_eq!(mac.graphics_policy_version, 1);
        assert_eq!(mac.graphics_adapter.as_deref(), Some("sheepstation"));
        assert_eq!(
            resolve_graphics_adapter(&mac).unwrap(),
            GraphicsAdapter::Sheepstation
        );

        // Simulate an older full-struct reader rewriting the record without unknown fields:
        // legacy bits see Standard Display and re-upgrading resolves to Default (never SheepStation).
        let mut older_json = serde_json::to_value(&mac).unwrap();
        older_json
            .as_object_mut()
            .unwrap()
            .remove("graphics_adapter");
        let after_older_rewrite: VmProfile = serde_json::from_value(older_json).unwrap();
        assert_eq!(
            resolve_graphics_adapter(&after_older_rewrite).unwrap(),
            GraphicsAdapter::Default
        );

        // Simulate an older field-delta reader toggling `ati_graphics = true` while preserving
        // unknown `"graphics_adapter": "sheepstation"`: current build rejects the conflict cleanly.
        let mut delta_conflict = mac.clone();
        delta_conflict.ati_graphics = true;
        let conflict_err = resolve_graphics_adapter(&delta_conflict).unwrap_err();
        assert!(conflict_err.contains("conflict"), "{conflict_err}");
        assert!(conflict_err.contains("Display"), "{conflict_err}");

        // Unknown adapter identifier and dual-true ATI booleans also fail closed with repair advice.
        let mut unknown = mac.clone();
        unknown.graphics_adapter = Some("voodoo5".to_string());
        let unknown_err = resolve_graphics_adapter(&unknown).unwrap_err();
        assert!(unknown_err.contains("unrecognized"), "{unknown_err}");

        let mut both_ati = v0_standard;
        both_ati.ati_graphics = true;
        both_ati.r100_graphics = true;
        both_ati.graphics_policy_version = 1;
        assert!(resolve_graphics_adapter(&both_ati)
            .unwrap_err()
            .contains("both"));
    }

    #[test]
    fn per_adapter_geometry_retention_validation_and_safe_mode_fallback() {
        let mut screens = std::collections::BTreeMap::new();

        // Standard ("win/1440/900") -> SheepStation inherits valid screen, then user picks 1280x800.
        let to_ss = transition_adapter_geometries(
            Some(GraphicsAdapter::Default),
            GraphicsAdapter::Sheepstation,
            "win/1440/900",
            &mut screens,
        );
        assert_eq!(to_ss.as_deref(), Some("win/1440/900"));
        assert_eq!(
            screens.get("default").map(String::as_str),
            Some("win/1440/900")
        );

        // SheepStation switches to Rage128 after confirming 1280x800.
        let to_rage = transition_adapter_geometries(
            Some(GraphicsAdapter::Sheepstation),
            GraphicsAdapter::Rage128,
            "win/1280/800",
            &mut screens,
        );
        assert_eq!(
            to_rage, None,
            "ATI transition leaves prefs screen untouched"
        );
        assert_eq!(
            screens.get("sheepstation").map(String::as_str),
            Some("win/1280/800")
        );

        // Returning to Default restores 1440x900; returning to SheepStation restores 1280x800.
        let back_default = transition_adapter_geometries(
            Some(GraphicsAdapter::Rage128),
            GraphicsAdapter::Default,
            "win/1280/800",
            &mut screens,
        );
        assert_eq!(back_default.as_deref(), Some("win/1440/900"));

        let back_ss = transition_adapter_geometries(
            Some(GraphicsAdapter::Default),
            GraphicsAdapter::Sheepstation,
            "win/1440/900",
            &mut screens,
        );
        assert_eq!(back_ss.as_deref(), Some("win/1280/800"));

        // Invalid or over-BAR0 remembered geometries (e.g. 3840x2160 > 16 MiB BAR0, 4096 > 14-bit pitch)
        // are rejected by validate_screen_for_adapter and fall back to safe mode (win/640/480).
        for bad in [
            "win/3840/2160",
            "win/4096/768",
            "win/100/100",
            "fullscreen",
            "",
        ] {
            assert!(
                validate_screen_for_adapter(GraphicsAdapter::Sheepstation, bad).is_err(),
                "{bad:?} should be rejected"
            );
        }
        screens.insert("sheepstation".to_string(), "win/3840/2160".to_string());
        let safe_fallback = transition_adapter_geometries(
            Some(GraphicsAdapter::Default),
            GraphicsAdapter::Sheepstation,
            "win/1440/900",
            &mut screens,
        );
        assert_eq!(safe_fallback.as_deref(), Some(SAFE_MODE_SCREEN));
        assert_eq!(
            screens.get("sheepstation").map(String::as_str),
            Some(SAFE_MODE_SCREEN)
        );
    }

    #[test]
    fn duplicate_profile_preserves_sheepstation_adapter_remember_and_geometries() {
        super::tests::with_temp_dir(|_| {
            let mut req = super::tests::sample_request();
            req.machine_target = "newworld".to_string();
            req.disk_mode = "existing".to_string();
            req.disk_path = "/media/managed-source.iso".to_string();
            let original = create_profile(&req).unwrap();
            update_metadata(&original.id, |mac| {
                GraphicsAdapter::Sheepstation.apply_to_profile(mac);
                mac.graphics_choice_remembered = true;
                mac.screen = "win/1280/800".to_string();
                mac.graphics_adapter_screens
                    .insert("default".to_string(), "win/1024/768".to_string());
                mac.graphics_adapter_screens
                    .insert("sheepstation".to_string(), "win/1280/800".to_string());
            })
            .unwrap();

            let cloned = duplicate_profile(&original.id, "Cloned SheepStation Mac").unwrap();
            assert_eq!(
                resolve_graphics_adapter(&cloned).unwrap(),
                GraphicsAdapter::Sheepstation
            );
            assert_eq!(cloned.graphics_adapter.as_deref(), Some("sheepstation"));
            assert!(!cloned.ati_graphics);
            assert!(!cloned.r100_graphics);
            assert!(cloned.graphics_choice_remembered);
            assert_eq!(cloned.graphics_policy_version, 1);
            assert_eq!(cloned.screen, "win/1280/800");
            assert_eq!(
                cloned
                    .graphics_adapter_screens
                    .get("default")
                    .map(String::as_str),
                Some("win/1024/768")
            );
            assert_eq!(
                cloned
                    .graphics_adapter_screens
                    .get("sheepstation")
                    .map(String::as_str),
                Some("win/1280/800")
            );
        });
    }
}

#[cfg(all(test, feature = "ui-test"))]
mod acceptance_identity_tests {
    use super::*;

    #[test]
    fn acceptance_vm_library_is_none_until_explicitly_set() {
        assert_eq!(acceptance_vm_library(), None);
    }
}

#[test]
fn plain_vm_id_rule_refuses_paths() {
    for good in ["mac-1", "3f2a9c1e-7b1d-4c58-9a0e-1d2f3a4b5c6d", "My Mac.sheepvm"] {
        assert!(require_plain_vm_id(good).is_ok(), "{good}");
    }
    for bad in ["", ".", "..", "/Applications/Foo.app", "../other", "a/b", "a\\b", "a\0b"] {
        assert!(require_plain_vm_id(bad).is_err(), "{bad:?}");
    }
}

#[test]
fn storage_admission_and_locks_refuse_traversal_vm_ids() {
    with_temp_dir(|lib| {
        let outside = lib.with_file_name(format!(
            "{}-outside",
            lib.file_name().unwrap().to_string_lossy()
        ));
        fs::create_dir_all(&outside).unwrap();
        fs::write(lib.join("vms.json"), b"[]").unwrap();

        let outside_str = outside.to_string_lossy().into_owned();
        for bad in ["", ".", "..", "../outside", "a/b", "a\\b", "a\0b", outside_str.as_str()] {
            assert!(
                require_storage_admission(bad).is_err(),
                "require_storage_admission must reject {bad:?}"
            );
            assert!(
                lock_storage(bad).is_err(),
                "lock_storage must reject {bad:?}"
            );
            assert!(
                lock_local_storage(bad).is_err(),
                "lock_local_storage must reject {bad:?}"
            );
        }
        assert!(
            !outside.join(".storage.lock").exists(),
            "refused traversal ID must never create .storage.lock outside library"
        );
        let _ = fs::remove_dir_all(&outside);
    });
}

#[test]
fn test_spare_mac_strips_grants_and_preserves_duplicate() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::test_spare_mac_strips_grants_and_preserves_duplicate_isolated_worker",
    );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn test_spare_mac_strips_grants_and_preserves_duplicate_isolated_worker() {
    (|| {
        with_temp_dir(|_| {
            let mut req = sample_request();
            req.name = "Source Hostful Mac".to_string();
            let src = create_profile(&req).unwrap();
            let src_dir = vm_dir_for(&src.id);
            update_metadata(&src.id, |m| {
                m.camera_enabled = true;
                m.camera_device = Some("FaceTime HD".to_string());
                m.microphone_enabled = true;
                m.microphone_device = Some("Built-in Mic".to_string());
                m.allow_mcp_automation = true;
                m.seamless = true;
                m.printer_open_preview = Some(true);
                m.unclassic = Some(crate::unclassic_model::Installation {
                    enabled: true,
                    token: "0123456789abcdef0123456789abcdef".to_string(),
                });
            })
            .unwrap();

            let src_prefs_path = src_dir.join("prefs");
            let mut src_pf = crate::prefs::load_prefs(&src_prefs_path).unwrap();
            src_pf.set("extfs", "true");
            src_pf.set("extfs_root", "/Users/test/shared");
            src_pf.set("noclipboard", "false");
            src_pf.add("noclipboard", "false");
            src_pf.set("ether", "slirp");
            src_pf.set("nonet", "false");
            src_pf.set("redir", "tcp:8080:80");
            src_pf.set("seriala", "/dev/tty.usb1");
            src_pf.set("serialb", "/dev/tty.usb2");
            src_pf.set("camera", "true");
            src_pf.set("cameradevice", "FaceTime HD");
            src_pf.set("soundin", "true");
            src_pf.set("soundindevice", "Built-in Mic");
            src_pf.set("soundingain", "0.8");
            src_pf.set("sheepssl", "on");
            src_pf.set("sheepssl_simplify", "true");
            src_pf.set("printer", "on");
            src_pf.set("printer_dir", "/tmp/printer-inbox");
            src_pf.set("hybrid", "true");
            src_pf.set("webview", "true");
            src_pf.set("webview_profile", "main-profile");
            src_pf.set("ethernet_adapter", "en0");
            crate::prefs::save_prefs(&src_prefs_path, &src_pf).unwrap();

            // Ordinary Duplicate preserves user grants and custom prefs.
            let normal_copy = duplicate_profile(&src.id, "Ordinary Copy").unwrap();
            assert!(!normal_copy.disposable);
            assert!(normal_copy.camera_enabled);
            assert!(normal_copy.microphone_enabled);
            assert!(normal_copy.allow_mcp_automation);
            let normal_pf = crate::prefs::load_prefs(&vm_dir_for(&normal_copy.id).join("prefs")).unwrap();
            assert_eq!(normal_pf.get("extfs"), Some("true"));
            assert_eq!(normal_pf.get("extfs_root"), Some("/Users/test/shared"));
            assert_eq!(normal_pf.get("redir"), Some("tcp:8080:80"));
            assert_eq!(normal_pf.get("ether"), Some("slirp"));

            // Disposable Spare Mac strips all host capability grants.
            let spare = create_spare_mac_profile(&src.id, Some("Isolated Spare")).unwrap();
            assert!(spare.disposable);
            assert_eq!(spare.spare_source_id.as_deref(), Some(src.id.as_str()));
            assert_ne!(spare.id, src.id);
            assert!(!spare.camera_enabled);
            assert!(spare.camera_device.is_none());
            assert!(!spare.microphone_enabled);
            assert!(spare.microphone_device.is_none());
            assert!(!spare.allow_mcp_automation);
            assert!(!spare.seamless);
            assert_eq!(spare.printer_open_preview, Some(false));
            assert!(spare.unclassic.is_none());
            assert!(spare.shared_disk_warning.is_none());

            let spare_dir = vm_dir_for(&spare.id);
            assert!(!spare.disk_paths.is_empty());
            for disk in &spare.disk_paths {
                let p = PathBuf::from(disk);
                assert!(
                    p.starts_with(&spare_dir),
                    "spare disk {disk} must live inside {}",
                    spare_dir.display()
                );
                assert!(!p.starts_with(&src_dir));
            }
            // Modifying the spare disk leaves the source disk intact.
            let spare_disk = PathBuf::from(&spare.disk_paths[0]);
            let src_disk = PathBuf::from(&src.disk_paths[0]);
            let src_before = fs::read(&src_disk).unwrap();
            fs::write(&spare_disk, b"spare-only-mutation").unwrap();
            assert_eq!(fs::read(&src_disk).unwrap(), src_before);

            let spare_pf = crate::prefs::load_prefs(&spare_dir.join("prefs")).unwrap();
            assert_eq!(spare_pf.get("nonet"), Some("true"));
            assert_eq!(spare_pf.get("ether"), Some(""));
            assert_eq!(spare_pf.get("extfs"), Some("false"));
            assert_eq!(spare_pf.get("noclipboard"), Some("true"));
            assert_eq!(spare_pf.get("printer"), Some("off"));
            assert_eq!(spare_pf.get("hybrid"), Some("false"));
            assert_eq!(spare_pf.get("webview"), Some("false"));
            assert_eq!(spare_pf.get("seamless"), Some("false"));
            assert_eq!(spare_pf.get("seriala"), Some("/dev/null"));
            assert_eq!(spare_pf.get("serialb"), Some("/dev/null"));
            for stripped in [
                "extfs_root",
                "redir",
                "camera",
                "cameradevice",
                "soundin",
                "soundindevice",
                "soundingain",
                "sheepssl",
                "sheepssl_simplify",
                "ethernet_adapter",
                "printer_dir",
                "webview_profile",
            ] {
                assert_eq!(spare_pf.get(stripped), None, "{stripped} should be removed");
            }

            // Clean up.
            assert!(discard_spare_mac_profile(&spare.id, true).unwrap());
            assert!(!spare_dir.exists());
            assert!(src_dir.exists());
            delete_profile(&normal_copy.id).unwrap();
            delete_profile(&src.id).unwrap();
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn test_spare_mac_refuses_dirty_leased_suspended_shared_sources() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::test_spare_mac_refuses_dirty_leased_suspended_shared_sources_isolated_worker",
    );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn test_spare_mac_refuses_dirty_leased_suspended_shared_sources_isolated_worker() {
    (|| {
        with_temp_dir(|root| {
            let src = create_profile(&sample_request()).unwrap();
            let src_dir = vm_dir_for(&src.id);

            let assert_no_spare_left = || {
                let ids: Vec<String> = load_manifest().into_iter().map(|m| m.id).collect();
                assert_eq!(ids, vec![src.id.clone()]);
                let dirs: Vec<String> = fs::read_dir(vm_library_dir())
                    .unwrap()
                    .flatten()
                    .filter_map(|e| e.file_name().to_str().map(str::to_string))
                    .filter(|name| name.starts_with("vm-") || name.ends_with(".sheepvm"))
                    .collect();
                assert_eq!(dirs.len(), 1, "unexpected leftover dirs: {dirs:?}");
            };

            // 1. Active transition lease refuses Spare Mac creation.
            {
                let _lease = crate::nvram_ownership::TransitionLease::acquire(&src_dir).unwrap();
                assert!(create_spare_mac_profile(&src.id, None).is_err());
            }
            assert_no_spare_left();

            // 2. Suspended snapshot refuses Spare Mac creation.
            let snaps_root = crate::snapshots::snapshots_root(&src_dir);
            let snap_dir = snaps_root.join("snap-suspended");
            fs::create_dir_all(&snap_dir).unwrap();
            crate::snapshots::set_snapshot_label(
                &snaps_root,
                "snap-suspended",
                crate::snapshots::SUSPENDED_SNAPSHOT_NAME,
            )
            .unwrap();
            assert!(create_spare_mac_profile(&src.id, None)
                .unwrap_err()
                .to_lowercase()
                .contains("suspended"));
            fs::remove_dir_all(&snaps_root).unwrap();
            assert_no_spare_left();

            // 3. Unclean boot target or dirty markers refuse Spare Mac creation.
            update_metadata(&src.id, |m| {
                m.newworld_boot_role = Some(NEWWORLD_BOOT_TARGET_FAILED.to_string());
            })
            .unwrap();
            assert!(create_spare_mac_profile(&src.id, None).is_err());
            update_metadata(&src.id, |m| m.newworld_boot_role = None).unwrap();
            assert_no_spare_left();

            fs::write(src_dir.join(".exchange.dsk.importing"), b"wip").unwrap();
            assert!(create_spare_mac_profile(&src.id, None).is_err());
            fs::remove_file(src_dir.join(".exchange.dsk.importing")).unwrap();
            assert_no_spare_left();

            fs::write(src_dir.join(crate::native_launcher::LAUNCH_RECEIPT_FILE), b"{}").unwrap();
            assert!(create_spare_mac_profile(&src.id, None).is_err());
            fs::remove_file(src_dir.join(crate::native_launcher::LAUNCH_RECEIPT_FILE)).unwrap();
            assert_no_spare_left();

            // 4. Handed-over / retained-recovery volume refuses Spare Mac creation.
            fs::create_dir_all(src_dir.join("volumes")).unwrap();
            let work_path = src_dir.join("volumes").join("work.dsk");
            fs::write(&work_path, b"disk").unwrap();
            let handed: crate::vm::WritableVolume = serde_json::from_value(serde_json::json!({
                "path": work_path.to_string_lossy(),
                "kind": "work-disk",
                "label": "Work",
                "handover_dir": src_dir.join("handover").join("Work").to_string_lossy(),
                "bytes": 4
            }))
            .unwrap();
            update_metadata(&src.id, |m| m.writable_volumes = vec![handed.clone()]).unwrap();
            assert!(create_spare_mac_profile(&src.id, None).is_err());
            update_metadata(&src.id, |m| m.writable_volumes.clear()).unwrap();
            fs::remove_dir_all(src_dir.join("volumes")).unwrap();
            assert_no_spare_left();

            // 5. External shared writable disk refuses Spare Mac creation.
            let outside_disk = root.join("outside.dsk");
            fs::write(&outside_disk, b"shared").unwrap();
            let orig_disks = src.disk_paths.clone();
            update_metadata(&src.id, |m| {
                m.disk_paths = vec![outside_disk.to_string_lossy().into_owned()];
            })
            .unwrap();
            assert!(create_spare_mac_profile(&src.id, None).is_err());
            assert_no_spare_left();

            // 6. Symlinked disk inside source bundle refuses Spare Mac creation.
            let sym_disk = src_dir.join("sym.dsk");
            std::os::unix::fs::symlink(&outside_disk, &sym_disk).unwrap();
            update_metadata(&src.id, |m| {
                m.disk_paths = vec![sym_disk.to_string_lossy().into_owned()];
            })
            .unwrap();
            assert!(create_spare_mac_profile(&src.id, None).is_err());
            fs::remove_file(&sym_disk).unwrap();
            assert_no_spare_left();

            // 7. Hardlinked disk inside source bundle refuses Spare Mac creation.
            let hard_disk = src_dir.join("hard.dsk");
            fs::hard_link(&outside_disk, &hard_disk).unwrap();
            update_metadata(&src.id, |m| {
                m.disk_paths = vec![hard_disk.to_string_lossy().into_owned()];
            })
            .unwrap();
            assert!(create_spare_mac_profile(&src.id, None).is_err());
            fs::remove_file(&hard_disk).unwrap();
            update_metadata(&src.id, |m| m.disk_paths = orig_disks).unwrap();
            assert_no_spare_left();

            delete_profile(&src.id).unwrap();
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn test_spare_mac_recheck_at_launch_blocks_aliases_and_grants() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::test_spare_mac_recheck_at_launch_blocks_aliases_and_grants_isolated_worker",
    );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn test_spare_mac_recheck_at_launch_blocks_aliases_and_grants_isolated_worker() {
    (|| {
        with_temp_dir(|root| {
            let src = create_profile(&sample_request()).unwrap();
            let spare = create_spare_mac_profile(&src.id, None).unwrap();
            let spare_dir = vm_dir_for(&spare.id);
            let spare_pf = crate::prefs::load_prefs(&spare_dir.join("prefs")).unwrap();

            assert!(recheck_spare_mac_at_launch(&spare, &spare_dir, &spare_pf).is_ok());

            // Reject external writable disk in profile or prefs.
            let external = root.join("external-writable.dsk");
            fs::write(&external, b"ext").unwrap();
            let mut bad_prof = spare.clone();
            bad_prof.disk_paths = vec![external.to_string_lossy().into_owned()];
            assert!(recheck_spare_mac_at_launch(&bad_prof, &spare_dir, &spare_pf).is_err());

            let mut bad_pf = spare_pf.clone();
            bad_pf.set("disk", external.to_str().unwrap());
            assert!(recheck_spare_mac_at_launch(&spare, &spare_dir, &bad_pf).is_err());

            // Reject parent traversal (`..`) inside lexical bundle prefix.
            let traversal_path = spare_dir.join("..").join("external-writable.dsk");
            let mut trav_prof = spare.clone();
            trav_prof.disk_paths = vec![traversal_path.to_string_lossy().into_owned()];
            assert!(
                recheck_spare_mac_at_launch(&trav_prof, &spare_dir, &spare_pf).is_err(),
                "recheck must reject parent-directory traversal"
            );

            // Reject symlinked intermediate directory pointing outside bundle.
            let outside_subdir = root.join("outside-subdir");
            fs::create_dir_all(&outside_subdir).unwrap();
            let outside_leaf = outside_subdir.join("leaf.dsk");
            fs::write(&outside_leaf, b"outside-leaf").unwrap();
            let symlink_dir = spare_dir.join("escape_dir");
            std::os::unix::fs::symlink(&outside_subdir, &symlink_dir).unwrap();
            let escaped_leaf = symlink_dir.join("leaf.dsk");
            let mut symdir_prof = spare.clone();
            symdir_prof.disk_paths = vec![escaped_leaf.to_string_lossy().into_owned()];
            assert!(
                recheck_spare_mac_at_launch(&symdir_prof, &spare_dir, &spare_pf).is_err(),
                "recheck must reject symlinked intermediate directory escaping bundle"
            );
            fs::remove_file(&symlink_dir).unwrap();

            // Reject aliasing a file in a subdirectory of the source bundle.
            let src_dir = vm_dir_for(&src.id);
            let src_sub = src_dir.join("disks");
            fs::create_dir_all(&src_sub).unwrap();
            let src_sub_file = src_sub.join("sub.dsk");
            fs::write(&src_sub_file, b"sub-disk").unwrap();
            let spare_disk_sub = spare_dir.join("sub-alias.dsk");
            fs::hard_link(&src_sub_file, &spare_disk_sub).unwrap();
            let mut sub_prof = spare.clone();
            sub_prof.disk_paths = vec![spare_disk_sub.to_string_lossy().into_owned()];
            assert!(
                recheck_spare_mac_at_launch(&sub_prof, &spare_dir, &spare_pf).is_err(),
                "recheck must reject hardlink to file in source bundle subdirectory"
            );
            fs::remove_file(&spare_disk_sub).unwrap();
            fs::remove_dir_all(&src_sub).unwrap();

            // Reject symlinked or hardlinked disk pointing back to source.
            let spare_disk = PathBuf::from(&spare.disk_paths[0]);
            let src_disk = PathBuf::from(&src.disk_paths[0]);
            let backup_bytes = fs::read(&spare_disk).unwrap();

            fs::remove_file(&spare_disk).unwrap();
            std::os::unix::fs::symlink(&src_disk, &spare_disk).unwrap();
            assert!(recheck_spare_mac_at_launch(&spare, &spare_dir, &spare_pf).is_err());

            fs::remove_file(&spare_disk).unwrap();
            fs::hard_link(&src_disk, &spare_disk).unwrap();
            assert!(recheck_spare_mac_at_launch(&spare, &spare_dir, &spare_pf).is_err());

            fs::remove_file(&spare_disk).unwrap();
            fs::write(&spare_disk, backup_bytes).unwrap();
            assert!(recheck_spare_mac_at_launch(&spare, &spare_dir, &spare_pf).is_ok());

            // Reject re-enabled host capability grants in profile or prefs.
            let mut cam_prof = spare.clone();
            cam_prof.camera_enabled = true;
            assert!(recheck_spare_mac_at_launch(&cam_prof, &spare_dir, &spare_pf).is_err());

            let mut mcp_prof = spare.clone();
            mcp_prof.allow_mcp_automation = true;
            assert!(recheck_spare_mac_at_launch(&mcp_prof, &spare_dir, &spare_pf).is_err());

            let mut seamless_prof = spare.clone();
            seamless_prof.seamless = true;
            assert!(recheck_spare_mac_at_launch(&seamless_prof, &spare_dir, &spare_pf).is_err());

            for (key, val) in [
                ("extfs", "true"),
                ("nonet", "false"),
                ("ether", "slirp"),
                ("noclipboard", "false"),
                ("redir", "tcp:2222:22"),
                ("printer", "on"),
                ("hybrid", "true"),
                ("webview", "true"),
                ("seamless", "true"),
            ] {
                let mut pf_grant = spare_pf.clone();
                pf_grant.set(key, val);
                assert!(
                    recheck_spare_mac_at_launch(&spare, &spare_dir, &pf_grant).is_err(),
                    "recheck should reject {key}={val}"
                );
                let mut pf_dup = spare_pf.clone();
                pf_dup.add(key, val);
                assert!(
                    recheck_spare_mac_at_launch(&spare, &spare_dir, &pf_dup).is_err(),
                    "recheck should reject duplicate trailing {key}={val}"
                );
            }

            assert!(discard_spare_mac_profile(&spare.id, true).unwrap());
            delete_profile(&src.id).unwrap();
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn test_spare_mac_discard_prompts_on_changes_and_preserves_on_cancel() {
    crate::manifest_store::test_run_isolated_fork_control(
        "vm::tests::test_spare_mac_discard_prompts_on_changes_and_preserves_on_cancel_isolated_worker",
    );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn test_spare_mac_discard_prompts_on_changes_and_preserves_on_cancel_isolated_worker() {
    (|| {
        with_temp_dir(|_| {
            let src = create_profile(&sample_request()).unwrap();
            let src_dir = vm_dir_for(&src.id);
            let src_disk = PathBuf::from(&src.disk_paths[0]);
            let src_disk_before = fs::read(&src_disk).unwrap();

            let spare = create_spare_mac_profile(&src.id, Some("Change Check")).unwrap();
            let spare_dir = vm_dir_for(&spare.id);
            assert!(!spare_mac_has_changes(&spare.id).unwrap());

            // Simulate a boot/write inside the disposable copy.
            let spare_disk = PathBuf::from(&spare.disk_paths[0]);
            fs::write(&spare_disk, b"guest wrote something").unwrap();
            assert!(spare_mac_has_changes(&spare.id).unwrap());

            // Cancel discard (confirmed=false): must refuse removal and keep copy intact.
            assert!(!discard_spare_mac_profile(&spare.id, false).unwrap());
            assert!(spare_dir.exists());
            assert!(get_profile(&spare.id).is_ok());

            // Confirm discard (confirmed=true): removes only the Spare Mac.
            assert!(discard_spare_mac_profile(&spare.id, true).unwrap());
            assert!(!spare_dir.exists());
            assert!(get_profile(&spare.id).is_err());

            // Original Mac and its disk bytes are completely untouched.
            assert!(src_dir.exists());
            assert!(get_profile(&src.id).is_ok());
            assert_eq!(fs::read(&src_disk).unwrap(), src_disk_before);

            // Also verify enhanced machine_capability (#328) is safely preserved without host grants.
            let mut nw_req = native_nvram_request();
            nw_req.name = "Enhanced Source Mac".to_string();
            nw_req.native_nvram = Some(false);
            let nw_src = create_profile(&nw_req).unwrap();
            set_machine_capability(&nw_src.id, Some("enhanced".to_string())).unwrap();
            update_metadata(&nw_src.id, |m| {
                m.allow_mcp_automation = true;
                m.camera_enabled = true;
            })
            .unwrap();
            let nw_spare = create_spare_mac_profile(&nw_src.id, None).unwrap();
            assert_eq!(nw_spare.machine_capability.as_deref(), Some("enhanced"));
            assert_eq!(crate::machine_capability::effective(&nw_spare), "enhanced");
            assert!(!nw_spare.allow_mcp_automation);
            assert!(!nw_spare.camera_enabled);
            let nw_spare_pf =
                crate::prefs::load_prefs(&vm_dir_for(&nw_spare.id).join("prefs")).unwrap();
            assert_eq!(nw_spare_pf.get("machine_capability"), Some("enhanced"));
            assert_eq!(nw_spare_pf.get("hybrid"), Some("false"));
            assert_eq!(nw_spare_pf.get("webview"), Some("false"));
            assert_eq!(nw_spare_pf.get("extfs"), Some("false"));
            assert!(recheck_spare_mac_at_launch(&nw_spare, &vm_dir_for(&nw_spare.id), &nw_spare_pf).is_ok());
            assert!(discard_spare_mac_profile(&nw_spare.id, true).unwrap());
            delete_profile(&nw_src.id).unwrap();

            delete_profile(&src.id).unwrap();
        });
    })();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn machine_capability_is_isolated_per_mac_leaves_guest_files_intact_and_gates_packages() {
    with_temp_dir(|_lib| {
        let mut req_a = native_nvram_request();
        req_a.name = "Mac Alpha".to_string();
        req_a.native_nvram = Some(false);
        let mac_a = create_profile(&req_a).unwrap();

        let mut req_b = native_nvram_request();
        req_b.name = "Mac Beta".to_string();
        req_b.native_nvram = Some(false);
        let mac_b = create_profile(&req_b).unwrap();

        // Mark both Macs as installed so package admission checks min_os_version cleanly.
        for id in [&mac_a.id, &mac_b.id] {
            update_metadata(id, |vm| {
                vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
            })
            .unwrap();
        }

        // Write sentinel bytes to Mac A's guest disk and verify switching preference leaves it intact.
        let disk_a = PathBuf::from(get_profile(&mac_a.id).unwrap().system_disk.unwrap());
        let sentinel = b"guest-system-bytes-preserved";
        fs::write(&disk_a, sentinel).unwrap();

        // Both start faithful by default.
        assert_eq!(crate::machine_capability::effective(&get_profile(&mac_a.id).unwrap()), "faithful");
        assert_eq!(crate::machine_capability::effective(&get_profile(&mac_b.id).unwrap()), "faithful");

        // Opt Mac A into enhanced; Mac B stays faithful and Mac A's guest files are untouched.
        set_machine_capability(&mac_a.id, Some("enhanced".to_string())).unwrap();
        let a_after = get_profile(&mac_a.id).unwrap();
        let b_after = get_profile(&mac_b.id).unwrap();
        assert_eq!(crate::machine_capability::effective(&a_after), "enhanced");
        assert_eq!(crate::machine_capability::effective(&b_after), "faithful");
        assert_eq!(fs::read(&disk_a).unwrap(), sentinel);
        assert_eq!(
            crate::prefs::load_prefs(&vm_dir_for(&mac_a.id).join("prefs"))
                .unwrap()
                .get("machine_capability"),
            Some("enhanced")
        );
        assert_eq!(
            crate::prefs::load_prefs(&vm_dir_for(&mac_b.id).join("prefs"))
                .unwrap()
                .get("machine_capability"),
            None
        );

        // Package admission requiring enhanced accepts Mac A and refuses Mac B.
        let pkg = crate::package_admission::PackageManifest {
            package_id: "org.sheepstation.os93".to_string(),
            version: "9.3.0".to_string(),
            min_os_version: Some("9.2.2".to_string()),
            requires_profile: "enhanced".to_string(),
            requires_host_caps: vec![],
            restart_mode: Some("none".to_string()),
            data_fork_sha256: None,
            resource_fork_sha256: None,
        };
        let grants = crate::package_admission::HostCapabilityGrants::default();
        assert!(crate::package_admission::admit_package(&a_after, &pkg, &grants).is_ok());
        assert!(crate::package_admission::admit_package(&b_after, &pkg, &grants).is_err());

        // Switching to New Classic refuses while enhanced is enabled.
        assert!(set_system_architecture(&mac_a.id, Some("newclassic".to_string())).is_err());

        // Switching Mac A back to faithful leaves guest disk intact and removes pref.
        set_machine_capability(&mac_a.id, Some("faithful".to_string())).unwrap();
        assert_eq!(fs::read(&disk_a).unwrap(), sentinel);
        assert_eq!(crate::machine_capability::effective(&get_profile(&mac_a.id).unwrap()), "faithful");
        assert_eq!(
            crate::prefs::load_prefs(&vm_dir_for(&mac_a.id).join("prefs"))
                .unwrap()
                .get("machine_capability"),
            None
        );
        assert!(crate::package_admission::admit_package(&get_profile(&mac_a.id).unwrap(), &pkg, &grants).is_err());

        // Malformed values and unsupported profiles (OldWorld, NewClassic) refuse enhancement.
        assert!(set_machine_capability(&mac_a.id, Some("Enhanced".to_string())).is_err());
        let mut ow_req = sample_request();
        ow_req.name = "OldWorld Mac".to_string();
        let ow = create_profile(&ow_req).unwrap();
        assert!(set_machine_capability(&ow.id, Some("enhanced".to_string())).is_err());
        set_system_architecture(&mac_b.id, Some("newclassic".to_string())).unwrap();
        assert!(set_machine_capability(&mac_b.id, Some("enhanced".to_string())).is_err());
    });
}

#[test]
fn newworld_normalization_and_prefs_import_scrub_stale_machine_capability() {
    with_temp_dir(|lib| {
        let mut pf = crate::prefs::PrefsFile::parse("machine newworld\nmachine_capability enhanced\n");
        normalize_newworld_prefs(&mut pf);
        assert_eq!(pf.get("machine_capability"), None);

        let prefs_file = lib.join("import.prefs");
        fs::write(&prefs_file, "machine newworld\nmachine_capability enhanced\nramsize 268435456\n").unwrap();
        let imported = import_from_prefs_file(&prefs_file.to_string_lossy(), "Imported Mac").unwrap();
        assert_eq!(imported.machine_capability, None);
        assert_eq!(crate::machine_capability::effective(&imported), "faithful");
        assert_eq!(
            crate::prefs::load_prefs(&vm_dir_for(&imported.id).join("prefs"))
                .unwrap()
                .get("machine_capability"),
            None
        );
    });
}

#[test]
fn create_profile_machine_capability_defaults_and_forces_faithful_on_ineligible() {
    with_temp_dir(|_lib| {
        // 1. Omitted machine_capability defaults to None (faithful).
        let mut req_default = native_nvram_request();
        req_default.name = "Default Faithful".to_string();
        req_default.native_nvram = Some(false);
        req_default.machine_capability = None;
        let default_mac = create_profile(&req_default).unwrap();
        assert_eq!(default_mac.machine_capability, None);
        assert_eq!(crate::machine_capability::effective(&default_mac), "faithful");
        assert_eq!(
            crate::prefs::load_prefs(&vm_dir_for(&default_mac.id).join("prefs"))
                .unwrap()
                .get("machine_capability"),
            None
        );

        // 2. Explicit "faithful" also normalizes to None (faithful).
        let mut req_faithful = native_nvram_request();
        req_faithful.name = "Explicit Faithful".to_string();
        req_faithful.native_nvram = Some(false);
        req_faithful.machine_capability = Some("faithful".to_string());
        let faithful_mac = create_profile(&req_faithful).unwrap();
        assert_eq!(faithful_mac.machine_capability, None);
        assert_eq!(crate::machine_capability::effective(&faithful_mac), "faithful");

        // 3. Eligible NewWorld 9.2.2 with "enhanced" persists capability & pref with zero host grants.
        let mut req_enh = native_nvram_request();
        req_enh.name = "OS 9.3 Enhanced".to_string();
        req_enh.native_nvram = Some(false);
        req_enh.machine_capability = Some("enhanced".to_string());
        let enh_mac = create_profile(&req_enh).unwrap();
        assert_eq!(enh_mac.machine_capability.as_deref(), Some("enhanced"));
        assert_eq!(crate::machine_capability::effective(&enh_mac), "enhanced");
        assert!(!enh_mac.allow_mcp_automation);
        assert!(enh_mac.unclassic.is_none());
        let enh_pf = crate::prefs::load_prefs(&vm_dir_for(&enh_mac.id).join("prefs")).unwrap();
        assert_eq!(enh_pf.get("machine_capability"), Some("enhanced"));
        assert_eq!(enh_pf.get("extfs"), Some("false"));

        // 4. OldWorld and macos921 deterministically force None (faithful), even if "enhanced" requested.
        let mut ow_req = sample_request();
        ow_req.name = "OldWorld Forced Faithful".to_string();
        ow_req.machine_capability = Some("enhanced".to_string());
        let ow_mac = create_profile(&ow_req).unwrap();
        assert_eq!(ow_mac.machine_capability, None);
        assert_eq!(crate::machine_capability::effective(&ow_mac), "faithful");

        let mut req_921 = native_nvram_request();
        req_921.name = "921 Forced Faithful".to_string();
        req_921.os_target = "macos921".to_string();
        req_921.native_nvram = Some(false);
        req_921.machine_capability = Some("enhanced".to_string());
        let mac_921 = create_profile(&req_921).unwrap();
        assert_eq!(mac_921.machine_capability, None);
        assert_eq!(crate::machine_capability::effective(&mac_921), "faithful");
        assert_eq!(
            crate::prefs::load_prefs(&vm_dir_for(&mac_921.id).join("prefs"))
                .unwrap()
                .get("machine_capability"),
            None
        );

        // 5. Malformed capability string is rejected.
        let mut req_bad = native_nvram_request();
        req_bad.name = "Malformed Cap".to_string();
        req_bad.native_nvram = Some(false);
        req_bad.machine_capability = Some("Enhanced".to_string());
        assert!(create_profile(&req_bad).is_err());
    });
}

#[test]
fn clone_and_upgrade_profile_isolates_bundle_and_refuses_ineligible() {
    with_temp_dir(|_lib| {
        let mut req = native_nvram_request();
        req.name = "Stock 9.2.2".to_string();
        req.native_nvram = Some(true);
        let src = create_profile(&req).unwrap();
        update_metadata(&src.id, |vm| {
            vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
        })
        .unwrap();
        let src_disk = PathBuf::from(get_profile(&src.id).unwrap().system_disk.unwrap());
        let sentinel = b"stock-922-disk-bytes-must-not-change";
        fs::write(&src_disk, sentinel).unwrap();

        // Eligible installed faithful 9.2.2 Mac clones into an enhanced OS 9.3 copy.
        let upgraded = clone_and_upgrade_profile(&src.id, "  Upgraded 9.3  ").unwrap();
        assert_ne!(upgraded.id, src.id);
        assert_eq!(upgraded.name, "Upgraded 9.3");
        assert_eq!(upgraded.machine_capability.as_deref(), Some("enhanced"));
        assert_eq!(crate::machine_capability::effective(&upgraded), "enhanced");
        assert!(!upgraded.disposable);
        assert!(upgraded.native_nvram_device.is_some());
        assert_ne!(upgraded.native_nvram_device, src.native_nvram_device);

        let up_disk = PathBuf::from(upgraded.system_disk.as_ref().unwrap());
        assert_ne!(up_disk, src_disk);
        assert_eq!(fs::read(&up_disk).unwrap(), sentinel);
        assert_eq!(
            crate::prefs::load_prefs(&vm_dir_for(&upgraded.id).join("prefs"))
                .unwrap()
                .get("machine_capability"),
            Some("enhanced")
        );

        // Original Mac remains completely untouched as faithful backup.
        let src_after = get_profile(&src.id).unwrap();
        assert_eq!(src_after.machine_capability, None);
        assert_eq!(crate::machine_capability::effective(&src_after), "faithful");
        assert_eq!(fs::read(&src_disk).unwrap(), sentinel);
        assert_eq!(
            crate::prefs::load_prefs(&vm_dir_for(&src.id).join("prefs"))
                .unwrap()
                .get("machine_capability"),
            None
        );

        // Already-enhanced Mac is refused with a clear message.
        let already_enhanced_err =
            clone_and_upgrade_profile(&upgraded.id, "Duplicate Enhanced").unwrap_err();
        assert!(
            already_enhanced_err.contains("already configured for SheepStation OS 9.3 (enhanced)"),
            "unexpected error: {already_enhanced_err}"
        );

        // Invalid names are rejected.
        assert!(clone_and_upgrade_profile(&src.id, "   ").is_err());
        assert!(clone_and_upgrade_profile(&src.id, "Bad\nName").is_err());

        // Disposable Spare Mac is refused.
        let spare = create_spare_mac_profile(&src.id, None).unwrap();
        assert!(clone_and_upgrade_profile(&spare.id, "Upgrade Spare")
            .unwrap_err()
            .contains("Spare Mac"));
        assert!(discard_spare_mac_profile(&spare.id, true).unwrap());

        // Suspended snapshot refuses clone-and-upgrade and set_machine_capability.
        let snaps_root = crate::snapshots::snapshots_root(&vm_dir_for(&src.id));
        fs::create_dir_all(snaps_root.join("snap-susp")).unwrap();
        crate::snapshots::set_snapshot_label(
            &snaps_root,
            "snap-susp",
            crate::snapshots::SUSPENDED_SNAPSHOT_NAME,
        )
        .unwrap();
        assert!(clone_and_upgrade_profile(&src.id, "Suspended Clone")
            .unwrap_err()
            .to_lowercase()
            .contains("suspended"));
        assert!(set_machine_capability(&src.id, Some("enhanced".to_string()))
            .unwrap_err()
            .to_lowercase()
            .contains("suspended"));
        fs::remove_dir_all(&snaps_root).unwrap();

        // New Classic, 9.2.1, installer-role, and OldWorld Macs are refused.
        set_system_architecture(&src.id, Some("newclassic".to_string())).unwrap();
        assert!(clone_and_upgrade_profile(&src.id, "NewClassic Clone").is_err());
        set_system_architecture(&src.id, None).unwrap();

        update_metadata(&src.id, |vm| vm.os_target = Some("macos921".to_string())).unwrap();
        assert!(clone_and_upgrade_profile(&src.id, "921 Clone").is_err());
        update_metadata(&src.id, |vm| vm.os_target = Some("macos922".to_string())).unwrap();

        update_metadata(&src.id, |vm| {
            vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLER.to_string());
        })
        .unwrap();
        assert!(clone_and_upgrade_profile(&src.id, "Installer Clone").is_err());

        let mut ow_req = sample_request();
        ow_req.name = "OldWorld Src".to_string();
        let ow = create_profile(&ow_req).unwrap();
        assert!(clone_and_upgrade_profile(&ow.id, "OldWorld Clone").is_err());
    });
}


#[test]
fn stage_guest_tools_on_next_boot_persists_and_resets_on_clones() {
    with_temp_dir(|_lib| {
        let mut req = native_nvram_request();
        req.name = "Stage GT Source".to_string();
        req.native_nvram = Some(true);
        let src = create_profile(&req).unwrap();
        update_metadata(&src.id, |vm| {
            vm.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
        })
        .unwrap();
        assert!(!src.stage_guest_tools_on_next_boot);
        let raw_before = fs::read_to_string(manifest_path()).unwrap();
        assert!(!raw_before.contains("stage_guest_tools_on_next_boot"));

        let staged = set_stage_guest_tools_on_next_boot(&src.id, true).unwrap();
        assert!(staged.stage_guest_tools_on_next_boot);
        assert!(get_profile(&src.id).unwrap().stage_guest_tools_on_next_boot);
        let raw_staged = fs::read_to_string(manifest_path()).unwrap();
        assert!(raw_staged.contains("stage_guest_tools_on_next_boot"));

        let dup = duplicate_profile(&src.id, "Duplicate Mac").unwrap();
        assert!(!dup.stage_guest_tools_on_next_boot);

        let upgraded = clone_and_upgrade_profile(&src.id, "Upgrade Clone").unwrap();
        assert!(!upgraded.stage_guest_tools_on_next_boot);

        let spare = create_spare_mac_profile(&src.id, None).unwrap();
        assert!(!spare.stage_guest_tools_on_next_boot);
        assert!(discard_spare_mac_profile(&spare.id, true).unwrap());

        assert!(get_profile(&src.id).unwrap().stage_guest_tools_on_next_boot);

        let cleared = set_stage_guest_tools_on_next_boot(&src.id, false).unwrap();
        assert!(!cleared.stage_guest_tools_on_next_boot);
        let raw_after = fs::read_to_string(manifest_path()).unwrap();
        assert!(!raw_after.contains("stage_guest_tools_on_next_boot"));
    });
}
