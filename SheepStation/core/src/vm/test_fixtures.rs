use super::*;

struct TestVmLibraryFixture {
    dir: PathBuf,
}

impl Drop for TestVmLibraryFixture {
    fn drop(&mut self) {
        // A failed assertion must not poison every later parallel cargo-test worker with
        // this process-global override. Drop runs during unwinding while the serial fixture
        // lock is still held, so no other VM test can observe a half-cleaned library.
        *TEST_DIR_OVERRIDE
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner()) = None;
        fs::remove_dir_all(&self.dir).ok();
    }
}

pub fn with_temp_dir<F: FnOnce(&Path)>(f: F) {
    // Several VM tests also temporarily set process-wide launcher environment
    // variables. Keep the whole fixture lifetime exclusive as well as keeping the
    // path override thread-local, so neither resource can leak between tests.
    let _serial = TEST_VM_LIBRARY_SERIAL
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner());
    let dir = std::env::temp_dir().join(format!(
        "silicon-sheep-test-{:x}",
        std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_nanos() as u64
    ));
    fs::create_dir_all(&dir).unwrap();
    let mut override_dir = TEST_DIR_OVERRIDE
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner());
    assert!(
        override_dir.replace(dir.clone()).is_none(),
        "nested Mac library test override"
    );
    drop(override_dir);
    let fixture = TestVmLibraryFixture { dir };
    let _space = test_fixture_free_space();
    f(&fixture.dir);
}

pub fn sample_request() -> CreateVmRequest {
    CreateVmRequest {
        name: "Test Mac".to_string(),
        rom_path: "/Users/Shared/macemu/test.rom".to_string(),
        rom_override: String::new(),
        media_rom: None,
        ram_mb: 256,
        disk_mode: "create".to_string(),
        disk_size_gb: 2.0,
        disk_path: String::new(),
        cd_path: String::new(),
        screen: "win/1024/768".to_string(),
        os_target: String::new(),
        machine_target: "oldworld".to_string(),
        target_disk_mode: "none".to_string(),
        target_disk_size_gb: 0.0,
        target_disk_path: String::new(),
        storage_topology: String::new(),
        confirmed_full_copy: false,
        install_unclassic: false,
        system_disk_gib: None,
        native_nvram: None,
        sheepssl: None,
        machine_type: None,
    }
}

#[cfg(target_os = "macos")]
pub fn formatted_exchange_fixture(dir: &Path) -> Option<PathBuf> {
    crate::volumes::require_host_hfs_tools().ok()?;
    let bare = dir.join("formatted-exchange.hfsplus.dsk");
    let _ = fs::remove_file(&bare);
    format_flat_hfs_volume(&bare, "NewSheep Exchange", 4 * 1024 * 1024).ok()?;
    let output = dir.join("formatted-exchange.dsk");
    crate::media_ops::wrap_media(&bare, &output, true, true)
        .ok()
        .map(|(_, path)| path)
}

/// Build a clean PATH carrying `/usr/bin:/bin`, guaranteeing no Homebrew directory
/// (`hfsutils`: `hformat`/`hmount`/`hcopy`/`humount`) is visible.
#[cfg(target_os = "macos")]
pub fn path_without_hfsutils(dir: &Path) -> std::ffi::OsString {
    let bin = dir.join("clean-bin");
    let _ = fs::create_dir_all(&bin);
    for tool in ["hformat", "hmount", "hcopy", "humount"] {
        assert!(!bin.join(tool).exists(), "{tool} must not exist in {bin:?}");
        assert!(
            !Path::new("/usr/bin").join(tool).exists(),
            "{tool} must not exist in /usr/bin"
        );
        assert!(
            !Path::new("/bin").join(tool).exists(),
            "{tool} must not exist in /bin"
        );
    }
    std::env::join_paths([bin, PathBuf::from("/usr/bin"), PathBuf::from("/bin")]).unwrap()
}

pub fn small_native_profile() -> VmProfile {
    small_native_profile_with_disk(LEGACY_SYSTEM_DISK_FILE)
}

/// `disk_file` is the bundle's system disk file: `system.dsk` for a pre-#2653 Mac, a
/// Mac-named file for one made after it.
pub fn small_native_profile_with_disk(disk_file: &str) -> VmProfile {
    let id = "small-native.sheepvm".to_string();
    let dir = vm_library_dir().join(&id);
    fs::create_dir_all(&dir).unwrap();
    let disk = dir.join(disk_file);
    fs::File::create(&disk)
        .unwrap()
        .set_len(1024 * 1024)
        .unwrap();
    fs::write(dir.join("prefs"), "machine newworld\nnocdrom true\n").unwrap();
    let profile = VmProfile {
        id,
        name: "Small Native Mac".to_string(),
        rom_path: String::new(),
        rom_override: None,
        media_rom: None,
        ram_mb: 256,
        disk_paths: vec![disk.to_string_lossy().into_owned()],
        cd_path: String::new(),
        screen: "win/640/480".to_string(),
        shared_disk_warning: None,
        os_version: None,
        os_target: Some("macos922".to_string()),
        machine_target: "newworld".to_string(),
        ati_graphics: false,
        graphics_adapter: None,
        graphics_choice_remembered: false,
        r100_graphics: false,
        graphics_policy_version: 1,
        graphics_adapter_screens: std::collections::BTreeMap::new(),
        seamless: false,
        microphone_enabled: false,
        microphone_device: None,
        camera_enabled: false,
        camera_device: None,
        allow_mcp_automation: false,
        hosted_opengl: false,
        host_3d_backend: None,
        disk_transfer_mode: None,
        auto_confirm_repair: None,
        printer_open_preview: None,
        guest_virtual_memory: None,
        system_architecture: None,
        machine_type: None,
        newclassic_snapshot: None,
        description: None,
        created_at: Some(now_timestamp()),
        last_booted: None,
        last_modified: Some(now_timestamp()),
        installer_partition: None,
        installed_partition: None,
        active_boot_partition: None,
        storage_topology: Some(NEWWORLD_STORAGE_NATIVE_SEPARATE_V1.to_string()),
        installer_media: Some("/external/read-only-installer.iso".to_string()),
        system_disk: Some(disk.to_string_lossy().into_owned()),
        runtime_optical_media: None,
        exchange_disk: None,
        exchange_disk_kind: None,
        exchange_disk_import: None,
        newworld_boot_role: Some(NEWWORLD_BOOT_INSTALLER.to_string()),
        newworld_boot_detail: None,
        system_disk_import: None,
        system_disk_format: None,
        unclassic: None,
        system_disk_bytes: None,
        startup_sound: None,
        startup_sound_name: None,
        writable_volumes: Vec::new(),
        native_nvram_device: None,
        native_nvram_disabled: false,
        guest_tools_seen: None,
        guest_tools_installed: None,
        guest_tools_prompt_dismissed: false,
        console_transport: None,
    };
    save_test_manifest(&[profile.clone()]).unwrap();
    profile
}
/// A profile that has finished installing, which is what writable volumes require.
pub fn installed_native_profile() -> VmProfile {
    let mut profile = small_native_profile();
    profile.newworld_boot_role = Some(NEWWORLD_BOOT_INSTALLED.to_string());
    save_test_manifest(&[profile.clone()]).unwrap();
    profile
}

pub fn native_hfsplus_fixture(path: &Path, fill: u8) -> Vec<u8> {
    let mut image = vec![fill; 64 * 512];
    image[0..2].copy_from_slice(b"ER");
    image[2..4].copy_from_slice(&512u16.to_be_bytes());
    image[4..8].copy_from_slice(&64u32.to_be_bytes());
    for (index, start, blocks, kind, status) in [
        (1usize, 1u32, 3u32, b"Apple_partition_map".as_slice(), 0u32),
        (2, 8, 40, b"Apple_HFS".as_slice(), 0x20),
        (3, 48, 16, b"Apple_Free".as_slice(), 0x20),
    ] {
        let offset = index * 512;
        image[offset..offset + 512].fill(0);
        image[offset..offset + 2].copy_from_slice(b"PM");
        image[offset + 4..offset + 8].copy_from_slice(&3u32.to_be_bytes());
        image[offset + 8..offset + 12].copy_from_slice(&start.to_be_bytes());
        image[offset + 12..offset + 16].copy_from_slice(&blocks.to_be_bytes());
        image[offset + 48..offset + 48 + kind.len()].copy_from_slice(kind);
        image[offset + 0x58..offset + 0x5c].copy_from_slice(&status.to_be_bytes());
    }
    image[10 * 512..10 * 512 + 2].copy_from_slice(b"H+");
    image[10 * 512 + 4..10 * 512 + 8].copy_from_slice(&0u32.to_be_bytes());
    fs::write(path, &image).unwrap();
    image
}
