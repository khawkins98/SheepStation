use sheepstation_core::hfsplus_pkg_fs::{self, HfsPlusFileSpec};
use sheepstation_core::package_admission::{self, HostCapabilityGrants};
use sheepstation_core::package_install::{
    self, install_verified_package, install_verified_upgrade_disc, list_installed_versions,
    load_installed_receipt, recover_in_bundle, remove_installed_package, set_install_fault,
    sha256_file_stream, PackageInstalledReceipt, SHEEPPKG_V2_RECEIPT_SCHEMA,
};
use sheepstation_core::sheeppkg_v2::{
    self, detect_installed_os_version, ensure_optical_slot_available,
    inspect_offline_payload_file, test_support as pkg_test, validate_pinned_sheepbatchimage_payload,
    verify_and_pin_package_media, verify_and_pin_upgrade_disc, FinderMetadata,
    PackageAdmissionContext, PackageMediaDescriptor, PackagePayloadDescriptor, PackageTrustStore,
    SheepPkgV2Manifest, SheepStationOsVersion, TrustedPackageKey, UpgradeDiscCatalog, UpgradeDiscEntry,
    UpgradeDiscGuestToolsHook, GUEST_TOOLS_V14_LOCK_COMMIT, SHEEPBATCHIMAGE_CREATOR,
    SHEEPBATCHIMAGE_FILE_TYPE, SHEEPBATCHIMAGE_PACKAGE_ID, SHEEPPKG_V2_SCHEMA,
    SHEEPPKG_V2_SIGNING_CONTEXT, SHEEPSTATION_OS_PACKAGE_ID, UPGRADE_DISC_SCHEMA,
    UPGRADE_DISC_SIGNING_CONTEXT, UPGRADE_KIND_APP, UPGRADE_KIND_OS,
};
use sheepstation_core::vm::{self, VmProfile};
use std::path::Path;

fn hex_encode(bytes: &[u8]) -> String {
    bytes.iter().map(|b| format!("{b:02x}")).collect()
}

fn hex_decode_65(s: &str) -> Result<[u8; 65], String> {
    if s.len() != 130 {
        return Err("expected 130 hex chars for uncompressed P-256 pubkey".into());
    }
    let mut out = [0u8; 65];
    for i in 0..65 {
        out[i] = u8::from_str_radix(&s[i * 2..i * 2 + 2], 16).map_err(|e| e.to_string())?;
    }
    Ok(out)
}

fn make_profile(id: &str, disk: &Path, capability: Option<&str>) -> VmProfile {
    let mut v = serde_json::json!({
        "id": id,
        "name": "G93-2 SheepCount Trial",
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
    });
    if let Some(c) = capability {
        v["machine_capability"] = serde_json::json!(c);
    }
    serde_json::from_value(v).unwrap()
}

fn cmd_prepare_fixture(bin_path: &Path, out_dir: &Path) -> Result<(), String> {
    std::fs::create_dir_all(out_dir).map_err(|e| e.to_string())?;
    let bin_bytes = std::fs::read(bin_path).map_err(|e| format!("read {}: {e}", bin_path.display()))?;
    let (name, data_fork, rsrc_fork, file_type, creator, fd_flags) =
        pkg_test::parse_macbinary_ii(&bin_bytes)?;

    let pkg_img = out_dir.join("SheepCount-pkg.dsk");
    pkg_test::build_test_package_image(
        &pkg_img,
        &format!("/{name}"),
        &data_fork,
        &rsrc_fork,
        file_type,
        creator,
        fd_flags,
    )?;
    let img_bytes = std::fs::read(&pkg_img).map_err(|e| e.to_string())?;
    let img_sha = sheeppkg_v2::sha256_hex(&img_bytes);

    let type_str = String::from_utf8_lossy(&file_type).into_owned();
    let creator_str = String::from_utf8_lossy(&creator).into_owned();
    let manifest = SheepPkgV2Manifest {
        schema: SHEEPPKG_V2_SCHEMA.into(),
        package_id: "org.sheepstation.sheepcount".into(),
        version: "1.0.0".into(),
        min_os_version: "9.2.2".into(),
        requires_profile: "enhanced".into(),
        requires_host_caps: vec![],
        restart_mode: "none".into(),
        dependencies: vec![],
        media: PackageMediaDescriptor {
            image_sha256: img_sha.clone(),
            image_size_bytes: img_bytes.len() as u64,
            volume_name: "MacHD".into(),
        },
        payloads: vec![PackagePayloadDescriptor {
            source_path: format!("/{name}"),
            install_path: format!("/Applications (Mac OS 9)/{name}"),
            data_fork_sha256: sheeppkg_v2::sha256_hex(&data_fork),
            data_fork_bytes: data_fork.len() as u64,
            resource_fork_sha256: sheeppkg_v2::sha256_hex(&rsrc_fork),
            resource_fork_bytes: rsrc_fork.len() as u64,
            finder_metadata: FinderMetadata {
                file_type: type_str.clone(),
                creator: creator_str.clone(),
                fd_flags,
            },
        }],
    };
    let manifest_bytes = serde_json::to_vec_pretty(&manifest).map_err(|e| e.to_string())?;
    let kp = pkg_test::EphemeralTestKeypair::generate("g93-2-ephemeral-p256")?;
    let sig_bytes = kp.sign_manifest(SHEEPPKG_V2_SIGNING_CONTEXT, &manifest_bytes)?;

    std::fs::write(out_dir.join("SheepCount.sheeppkg.json"), &manifest_bytes)
        .map_err(|e| e.to_string())?;
    std::fs::write(out_dir.join("SheepCount.sheeppkg.sig.json"), &sig_bytes)
        .map_err(|e| e.to_string())?;
    let pubkey_json = serde_json::json!({
        "key_id": kp.key_id,
        "pubkey_x963_hex": hex_encode(&kp.pub_x963),
    });
    std::fs::write(
        out_dir.join("trust-pubkey.json"),
        serde_json::to_vec_pretty(&pubkey_json).map_err(|e| e.to_string())?,
    )
    .map_err(|e| e.to_string())?;

    // Run & record live admission controls against this exact SheepCount fixture.
    let mut store = PackageTrustStore::new();
    store.insert(kp.trusted_key(None))?;
    let enhanced_mac = make_profile("g93-2", Path::new("/tmp/sys.dsk"), Some("enhanced"));
    let faithful_mac = make_profile("g93-2-faithful", Path::new("/tmp/sys.dsk"), None);
    let sealed = out_dir.join("sealed");

    let accepted = verify_and_pin_package_media(
        &enhanced_mac,
        &pkg_img,
        &manifest_bytes,
        &sig_bytes,
        &store,
        &PackageAdmissionContext::default(),
        &sealed,
    )
    .is_ok();

    let kp_wrong = pkg_test::EphemeralTestKeypair::generate("g93-2-ephemeral-p256")?;
    let wrong_key_sig = kp_wrong.sign_manifest(SHEEPPKG_V2_SIGNING_CONTEXT, &manifest_bytes)?;
    let wrong_key_refused = verify_and_pin_package_media(
        &enhanced_mac,
        &pkg_img,
        &manifest_bytes,
        &wrong_key_sig,
        &store,
        &PackageAdmissionContext::default(),
        &sealed,
    )
    .is_err();

    let wrong_ctx_sig = kp.sign_manifest("WRONG-CONTEXT", &manifest_bytes)?;
    let wrong_ctx_refused = verify_and_pin_package_media(
        &enhanced_mac,
        &pkg_img,
        &manifest_bytes,
        &wrong_ctx_sig,
        &store,
        &PackageAdmissionContext::default(),
        &sealed,
    )
    .is_err();

    let faithful_refused = verify_and_pin_package_media(
        &faithful_mac,
        &pkg_img,
        &manifest_bytes,
        &sig_bytes,
        &store,
        &PackageAdmissionContext::default(),
        &sealed,
    )
    .is_err();

    let mut busy_mac = enhanced_mac.clone();
    busy_mac.runtime_optical_media = Some("/tmp/occupied.iso".into());
    let occupied_refused = ensure_optical_slot_available(&busy_mac, false).is_err()
        && busy_mac.runtime_optical_media.as_deref() == Some("/tmp/occupied.iso");

    let grants = HostCapabilityGrants::from_profile_with_host_stores(&enhanced_mac, false, false, false);
    let zero_host_perms = !grants.hybrid_enabled
        && !grants.webview_enabled
        && !grants.unclassic_enabled
        && !grants.mcp_automation_enabled
        && !grants.folder_sharing_enabled;

    let report = serde_json::json!({
        "package_id": manifest.package_id,
        "version": manifest.version,
        "image_sha256": img_sha,
        "data_fork_bytes": data_fork.len(),
        "data_fork_sha256": sheeppkg_v2::sha256_hex(&data_fork),
        "resource_fork_bytes": rsrc_fork.len(),
        "resource_fork_sha256": sheeppkg_v2::sha256_hex(&rsrc_fork),
        "finder_type": type_str,
        "finder_creator": creator_str,
        "fd_flags": format!("0x{fd_flags:04x}"),
        "controls": {
            "accepted_enhanced": accepted,
            "refused_wrong_key": wrong_key_refused,
            "refused_wrong_context": wrong_ctx_refused,
            "refused_faithful_profile": faithful_refused,
            "refused_occupied_drive_no_eject": occupied_refused,
            "zero_host_permissions_granted": zero_host_perms,
        }
    });
    std::fs::write(
        out_dir.join("admission-controls.json"),
        serde_json::to_vec_pretty(&report).map_err(|e| e.to_string())?,
    )
    .map_err(|e| e.to_string())?;
    println!("{}", serde_json::to_string_pretty(&report).unwrap());
    Ok(())
}

fn load_trust_store(pkg_dir: &Path) -> Result<PackageTrustStore, String> {
    let raw = std::fs::read(pkg_dir.join("trust-pubkey.json")).map_err(|e| e.to_string())?;
    let v: serde_json::Value = serde_json::from_slice(&raw).map_err(|e| e.to_string())?;
    let key_id = v["key_id"].as_str().ok_or("missing key_id")?.to_string();
    let pub_hex = v["pubkey_x963_hex"]
        .as_str()
        .ok_or("missing pubkey_x963_hex")?;
    let pubkey_x963 = hex_decode_65(pub_hex)?;
    let mut store = PackageTrustStore::new();
    store.insert(TrustedPackageKey {
        key_id,
        pubkey_x963,
        allowed_packages: None,
        revoked: false,
    })?;
    Ok(store)
}

fn cmd_install(
    lib_root: &Path,
    vm_id: &str,
    clone_disk: &Path,
    orig_disk: &Path,
    pkg_dir: &Path,
) -> Result<(), String> {
    let orig_sha = sha256_file_stream(orig_disk)?;
    let store = load_trust_store(pkg_dir)?;
    let manifest_bytes =
        std::fs::read(pkg_dir.join("SheepCount.sheeppkg.json")).map_err(|e| e.to_string())?;
    let sig_bytes =
        std::fs::read(pkg_dir.join("SheepCount.sheeppkg.sig.json")).map_err(|e| e.to_string())?;
    let pkg_img = pkg_dir.join("SheepCount-pkg.dsk");

    let mut inner_res = Ok(());
    vm::test_with_library_root(lib_root, || {
        inner_res = (|| -> Result<(), String> {
            let vm_dir = vm::vm_dir_for(vm_id);
            std::fs::create_dir_all(&vm_dir).map_err(|e| e.to_string())?;
            let target_disk = vm_dir.join("system.dsk");
            if clone_disk.canonicalize().map_err(|e| e.to_string())?
                != target_disk.canonicalize().unwrap_or_else(|_| target_disk.clone())
            {
                #[cfg(target_os = "macos")]
                {
                    let c_src = std::ffi::CString::new(
                        clone_disk.to_str().ok_or("non-utf8 clone path")?,
                    )
                    .map_err(|e| e.to_string())?;
                    let c_dst = std::ffi::CString::new(
                        target_disk.to_str().ok_or("non-utf8 target path")?,
                    )
                    .map_err(|e| e.to_string())?;
                    let rc = unsafe { libc::clonefile(c_src.as_ptr(), c_dst.as_ptr(), 0) };
                    if rc != 0 {
                        std::fs::copy(clone_disk, &target_disk).map_err(|e| e.to_string())?;
                    }
                }
                #[cfg(not(target_os = "macos"))]
                {
                    std::fs::copy(clone_disk, &target_disk).map_err(|e| e.to_string())?;
                }
            }
            let profile = make_profile(vm_id, &target_disk, Some("enhanced"));
            vm::save_test_manifest(&[profile.clone()])?;

            // Seed a user file that must survive installation and later removal untouched.
            if inspect_offline_payload_file(&target_disk, "/Applications (Mac OS 9)/UserKeep.txt")
                .is_err()
            {
                hfsplus_pkg_fs::install_file(
                    &target_disk,
                    &HfsPlusFileSpec {
                        install_path: "/Applications (Mac OS 9)/UserKeep.txt",
                        data_fork: b"User file preserved across SheepPkg v2 install and removal.\r",
                        resource_fork: b"",
                        file_type: *b"TEXT",
                        file_creator: *b"ttxt",
                        fd_flags: 0,
                    },
                )?;
            }

            let verified = verify_and_pin_package_media(
                &profile,
                &pkg_img,
                &manifest_bytes,
                &sig_bytes,
                &store,
                &PackageAdmissionContext::default(),
                &pkg_dir.join("sealed"),
            )?;
            let lease = vm::lock_storage(vm_id)?;
            let receipt = install_verified_package(
                &profile,
                &vm_dir,
                &lease,
                &verified,
                Some((orig_disk, &orig_sha)),
            )?;
            println!("{}", serde_json::to_string_pretty(&receipt).unwrap());
            Ok(())
        })();
    });
    inner_res
}

fn cmd_inspect(disk: &Path, path: &str) -> Result<(), String> {
    let report = match inspect_offline_payload_file(disk, path) {
        Ok(p) => serde_json::json!({
            "present": true,
            "path": p.path,
            "data_fork_bytes": p.data_fork.len(),
            "data_fork_sha256": sheeppkg_v2::sha256_hex(&p.data_fork),
            "resource_fork_bytes": p.resource_fork.len(),
            "resource_fork_sha256": sheeppkg_v2::sha256_hex(&p.resource_fork),
            "file_type": String::from_utf8_lossy(&p.file_type),
            "creator": String::from_utf8_lossy(&p.creator),
            "fd_flags": format!("0x{:04x}", p.fd_flags),
        }),
        Err(reason) => serde_json::json!({
            "present": false,
            "path": path,
            "reason": reason,
        }),
    };
    println!("{}", serde_json::to_string_pretty(&report).unwrap());
    Ok(())
}

fn cmd_remove(lib_root: &Path, vm_id: &str, orig_disk: &Path) -> Result<(), String> {
    let orig_sha = sha256_file_stream(orig_disk)?;
    let mut inner_res = Ok(());
    vm::test_with_library_root(lib_root, || {
        inner_res = (|| -> Result<(), String> {
            let vm_dir = vm::vm_dir_for(vm_id);
            let profile = vm::get_profile(vm_id)?;
            let target_disk = Path::new(
                profile
                    .system_disk
                    .as_deref()
                    .ok_or("missing profile.system_disk")?,
            )
            .to_path_buf();
            let lease = vm::lock_storage(vm_id)?;

            remove_installed_package(
                &profile,
                &vm_dir,
                &lease,
                "org.sheepstation.sheepcount",
                Some((orig_disk, &orig_sha)),
            )?;

            let app_gone =
                inspect_offline_payload_file(&target_disk, "/Applications (Mac OS 9)/SheepCount")
                    .is_err();
            let user_keep =
                inspect_offline_payload_file(&target_disk, "/Applications (Mac OS 9)/UserKeep.txt")?;
            let user_keep_ok = user_keep.data_fork
                == b"User file preserved across SheepPkg v2 install and removal.\r";
            let orig_unchanged = sha256_file_stream(orig_disk)? == orig_sha;

            if !app_gone || !user_keep_ok || !orig_unchanged {
                return Err("post-removal verification invariant failed".into());
            }
            let report = serde_json::json!({
                "removed": true,
                "app_gone": app_gone,
                "user_file_preserved": user_keep_ok,
                "original_byte_identical": orig_unchanged,
                "original_sha256": orig_sha,
                "post_remove_disk_sha256": sha256_file_stream(&target_disk)?,
            });
            println!("{}", serde_json::to_string_pretty(&report).unwrap());
            Ok(())
        })();
    });
    inner_res
}

fn clone_or_copy_disk(src: &Path, dst: &Path) -> Result<(), String> {
    if src.canonicalize().map_err(|e| e.to_string())?
        == dst.canonicalize().unwrap_or_else(|_| dst.to_path_buf())
    {
        return Ok(());
    }
    #[cfg(target_os = "macos")]
    {
        let c_src = std::ffi::CString::new(src.to_str().ok_or("non-utf8 clone path")?)
            .map_err(|e| e.to_string())?;
        let c_dst = std::ffi::CString::new(dst.to_str().ok_or("non-utf8 target path")?)
            .map_err(|e| e.to_string())?;
        let rc = unsafe { libc::clonefile(c_src.as_ptr(), c_dst.as_ptr(), 0) };
        if rc != 0 {
            std::fs::copy(src, dst).map_err(|e| e.to_string())?;
        }
    }
    #[cfg(not(target_os = "macos"))]
    {
        std::fs::copy(src, dst).map_err(|e| e.to_string())?;
    }
    Ok(())
}

fn ensure_user_keep_file(disk: &Path) -> Result<(), String> {
    if inspect_offline_payload_file(disk, "/Applications (Mac OS 9)/UserKeep.txt").is_err() {
        hfsplus_pkg_fs::install_file(
            disk,
            &HfsPlusFileSpec {
                install_path: "/Applications (Mac OS 9)/UserKeep.txt",
                data_fork: b"User file preserved across SheepPkg v2 install and removal.\r",
                resource_fork: b"",
                file_type: *b"TEXT",
                file_creator: *b"ttxt",
                fd_flags: 0,
            },
        )?;
    }
    Ok(())
}

fn parse_optional_fault(args: &[String], start_idx: usize) -> Result<Option<&'static str>, String> {
    if args.len() <= start_idx {
        return Ok(None);
    }
    if args.len() == start_idx + 2 && args[start_idx] == "--fault" {
        let leaked: &'static str = Box::leak(args[start_idx + 1].clone().into_boxed_str());
        return Ok(Some(leaked));
    }
    Err(format!("unexpected arguments: {:?}", &args[start_idx..]))
}

fn cmd_prepare_upgrade_disc(
    bin_path: &Path,
    out_dir: &Path,
    target_os: &str,
) -> Result<(), String> {
    std::fs::create_dir_all(out_dir).map_err(|e| e.to_string())?;
    let bin_bytes =
        std::fs::read(bin_path).map_err(|e| format!("read {}: {e}", bin_path.display()))?;
    let (name, data_fork, rsrc_fork, file_type, creator, fd_flags) =
        pkg_test::parse_macbinary_ii(&bin_bytes)?;

    let type_str = String::from_utf8_lossy(&file_type).into_owned();
    let creator_str = String::from_utf8_lossy(&creator).into_owned();
    if name != "SheepBatchImage"
        || type_str != SHEEPBATCHIMAGE_FILE_TYPE
        || creator_str != SHEEPBATCHIMAGE_CREATOR
    {
        return Err(format!(
            "unexpected MacBinary identity: name={name:?} type={type_str:?} creator={creator_str:?}"
        ));
    }

    let app_payload_desc = PackagePayloadDescriptor {
        source_path: format!("/Applications/{name}"),
        install_path: format!("/Applications (Mac OS 9)/{name}"),
        data_fork_sha256: sheeppkg_v2::sha256_hex(&data_fork),
        data_fork_bytes: data_fork.len() as u64,
        resource_fork_sha256: sheeppkg_v2::sha256_hex(&rsrc_fork),
        resource_fork_bytes: rsrc_fork.len() as u64,
        finder_metadata: FinderMetadata {
            file_type: type_str.clone(),
            creator: creator_str.clone(),
            fd_flags,
        },
    };
    validate_pinned_sheepbatchimage_payload(&app_payload_desc)?;

    let readme_bytes = format!(
        "SheepStation OS {target_os} Beta 1\rIncludes SheepBatchImage (SbI1) and Guest Tools v14 catalog hook.\r"
    )
    .into_bytes();
    let disc_img = out_dir.join("UpgradeDisc.dsk");
    pkg_test::build_test_upgrade_disc_image(
        &disc_img,
        &[
            HfsPlusFileSpec {
                install_path: "/Read Me (OS 9.3 Beta 1)",
                data_fork: &readme_bytes,
                resource_fork: b"",
                file_type: *b"TEXT",
                file_creator: *b"ttxt",
                fd_flags: 0,
            },
            HfsPlusFileSpec {
                install_path: &app_payload_desc.source_path,
                data_fork: &data_fork,
                resource_fork: &rsrc_fork,
                file_type,
                file_creator: creator,
                fd_flags,
            },
        ],
    )?;
    let img_bytes = std::fs::read(&disc_img).map_err(|e| e.to_string())?;
    let img_sha = sheeppkg_v2::sha256_hex(&img_bytes);

    let os_semver = match target_os {
        "9.3" => "9.3.0",
        "9.5" => "9.5.0",
        "9.6" => "9.6.0",
        "9.2.2" => "9.2.2",
        other => return Err(format!("unsupported target_os {other:?}")),
    };

    let lock = sheeppkg_v2::sheepstation_apps_disc_lock().unwrap();
    let catalog = UpgradeDiscCatalog {
        schema: UPGRADE_DISC_SCHEMA.into(),
        disc_id: "org.sheepstation.upgrade-disc".into(),
        disc_version: os_semver.into(),
        target_os_version: target_os.into(),
        min_os_version: "9.2.2".into(),
        requires_profile: "enhanced".into(),
        requires_host_caps: vec![],
        media: PackageMediaDescriptor {
            image_sha256: img_sha.clone(),
            image_size_bytes: img_bytes.len() as u64,
            volume_name: "SheepStation".into(),
        },
        guest_tools: Some(UpgradeDiscGuestToolsHook {
            disc_version: 21,
            disc_path: None,
            guest_apps_lock_commit: lock.commit,
            optional: true,
        }),
        packages: vec![
            UpgradeDiscEntry {
                package_id: SHEEPSTATION_OS_PACKAGE_ID.into(),
                version: os_semver.into(),
                kind: UPGRADE_KIND_OS.into(),
                requires_profile: "enhanced".into(),
                requires_host_caps: vec![],
                restart_mode: package_admission::RESTART_NONE.into(),
                dependencies: vec![],
                payloads: vec![PackagePayloadDescriptor {
                    source_path: "/Read Me (OS 9.3 Beta 1)".into(),
                    install_path: "/Applications (Mac OS 9)/SheepStation OS 9.3 Beta 1 Read Me"
                        .into(),
                    data_fork_sha256: sheeppkg_v2::sha256_hex(&readme_bytes),
                    data_fork_bytes: readme_bytes.len() as u64,
                    resource_fork_sha256: sheeppkg_v2::sha256_hex(b""),
                    resource_fork_bytes: 0,
                    finder_metadata: FinderMetadata {
                        file_type: "TEXT".into(),
                        creator: "ttxt".into(),
                        fd_flags: 0,
                    },
                }],
            },
            UpgradeDiscEntry {
                package_id: SHEEPBATCHIMAGE_PACKAGE_ID.into(),
                version: "1.0.0".into(),
                kind: UPGRADE_KIND_APP.into(),
                requires_profile: "enhanced".into(),
                requires_host_caps: vec![],
                restart_mode: package_admission::RESTART_NONE.into(),
                dependencies: vec![],
                payloads: vec![app_payload_desc.clone()],
            },
        ],
    };

    let catalog_bytes = serde_json::to_vec_pretty(&catalog).map_err(|e| e.to_string())?;
    let kp = pkg_test::EphemeralTestKeypair::generate("g93-2-upgrade-disc-p256")?;
    let sig_bytes = kp.sign_manifest(UPGRADE_DISC_SIGNING_CONTEXT, &catalog_bytes)?;

    std::fs::write(out_dir.join("UpgradeDisc.sheeppkg.json"), &catalog_bytes)
        .map_err(|e| e.to_string())?;
    std::fs::write(out_dir.join("UpgradeDisc.sheeppkg.sig.json"), &sig_bytes)
        .map_err(|e| e.to_string())?;
    let pubkey_json = serde_json::json!({
        "key_id": kp.key_id,
        "pubkey_x963_hex": hex_encode(&kp.pub_x963),
    });
    std::fs::write(
        out_dir.join("trust-pubkey.json"),
        serde_json::to_vec_pretty(&pubkey_json).map_err(|e| e.to_string())?,
    )
    .map_err(|e| e.to_string())?;

    // Exercise admission controls (positive 9.2.2 -> 9.3, negative downgrade 9.3 -> 9.2.2,
    // tampered disc, wrong key, wrong context, revoked key, faithful profile, occupied drive).
    let mut store = PackageTrustStore::new();
    store.insert(kp.trusted_key(None))?;
    let ctrl_vm_dir = out_dir.join("ctrl-vm");
    // SheepStation only reads a disk that is in the Mac's own folder in the library.
    let ctrl_93_lib = out_dir.join("ctrl-lib-93");
    let ctrl_93_vm_dir = ctrl_93_lib.join("g93-2-ctrl");
    std::fs::create_dir_all(&ctrl_vm_dir).map_err(|e| e.to_string())?;
    std::fs::create_dir_all(&ctrl_93_vm_dir).map_err(|e| e.to_string())?;
    let ctrl_disk = ctrl_vm_dir.join("system.dsk");
    let enhanced_mac = make_profile("g93-2-ctrl", &ctrl_disk, Some("enhanced"));
    let faithful_mac = make_profile("g93-2-faithful", &ctrl_disk, None);
    let sealed = out_dir.join("sealed");

    let accepted = verify_and_pin_upgrade_disc(
        &enhanced_mac,
        &ctrl_vm_dir,
        &disc_img,
        &catalog_bytes,
        &sig_bytes,
        &store,
        &PackageAdmissionContext::default(),
        &sealed,
    )
    .is_ok();

    // Simulate a Mac this disc already upgraded, to verify downgrade and same-version refusal.
    // A receipt counts only when one of its files is on the disk, so the Read Me has to be there.
    let ctrl_93_disk = ctrl_93_vm_dir.join("system.dsk");
    pkg_test::build_test_upgrade_disc_image(
        &ctrl_93_disk,
        &[HfsPlusFileSpec {
            install_path: &catalog.packages[0].payloads[0].install_path,
            data_fork: &readme_bytes,
            resource_fork: b"",
            file_type: *b"TEXT",
            file_creator: *b"ttxt",
            fd_flags: 0,
        }],
    )?;
    let upgraded_mac = make_profile("g93-2-ctrl", &ctrl_93_disk, Some("enhanced"));
    let rdir_93 = package_install::installed_receipts_dir(&ctrl_93_vm_dir);
    std::fs::create_dir_all(&rdir_93).map_err(|e| e.to_string())?;
    let os_93_receipt = PackageInstalledReceipt {
        schema: SHEEPPKG_V2_RECEIPT_SCHEMA,
        vm_id: "g93-2-ctrl".into(),
        disk_name: "system.dsk".into(),
        package_id: SHEEPSTATION_OS_PACKAGE_ID.into(),
        version: SheepStationOsVersion::parse(os_semver)?.receipt_version(),
        key_id: kp.key_id.clone(),
        image_sha256: img_sha.clone(),
        installed_at: "2026-12-30T00:00:00Z".into(),
        payloads: vec![package_install::InstalledPayloadRecord {
            install_path: catalog.packages[0].payloads[0].install_path.clone(),
            data_fork_sha256: sheeppkg_v2::sha256_hex(&readme_bytes),
            data_fork_bytes: readme_bytes.len() as u64,
            resource_fork_sha256: sheeppkg_v2::sha256_hex(b""),
            resource_fork_bytes: 0,
            file_type: "TEXT".into(),
            creator: "ttxt".into(),
            fd_flags: 0,
        }],
    };
    std::fs::write(
        package_install::installed_receipt_path(&ctrl_93_vm_dir, SHEEPSTATION_OS_PACKAGE_ID)?,
        serde_json::to_vec_pretty(&os_93_receipt).map_err(|e| e.to_string())?,
    )
    .map_err(|e| e.to_string())?;

    let mut down_cat = catalog.clone();
    down_cat.target_os_version = "9.2.2".into();
    down_cat.disc_version = "9.2.2".into();
    down_cat.packages[0].version = "9.2.2".into();
    let down_bytes = serde_json::to_vec_pretty(&down_cat).map_err(|e| e.to_string())?;
    let down_sig = kp.sign_manifest(UPGRADE_DISC_SIGNING_CONTEXT, &down_bytes)?;
    let try_on_upgraded_mac = |catalog: &[u8], sig: &[u8]| {
        let mut res = Ok(());
        vm::test_with_library_root(&ctrl_93_lib, || {
            res = verify_and_pin_upgrade_disc(
                &upgraded_mac,
                &ctrl_93_vm_dir,
                &disc_img,
                catalog,
                sig,
                &store,
                &PackageAdmissionContext::default(),
                &sealed,
            )
            .map(|_| ());
        });
        res
    };
    let downgrade_refused = try_on_upgraded_mac(&down_bytes, &down_sig)
        .is_err_and(|e| e.contains("older 9.2.2") && e.contains("restore a disk backup"));
    let same_version_refused = try_on_upgraded_mac(&catalog_bytes, &sig_bytes)
        .is_err_and(|e| e.contains("already has SheepStation OS"));

    let mut tampered = img_bytes.clone();
    let last = tampered.len() - 1;
    tampered[last] ^= 0xFF;
    let tampered_img = out_dir.join("tampered-disc.dsk");
    std::fs::write(&tampered_img, &tampered).map_err(|e| e.to_string())?;
    let tampered_disc_refused = verify_and_pin_upgrade_disc(
        &enhanced_mac,
        &ctrl_vm_dir,
        &tampered_img,
        &catalog_bytes,
        &sig_bytes,
        &store,
        &PackageAdmissionContext::default(),
        &sealed,
    )
    .is_err();
    let _ = std::fs::remove_file(&tampered_img);

    let kp_wrong = pkg_test::EphemeralTestKeypair::generate("g93-2-upgrade-disc-p256")?;
    let wrong_key_sig = kp_wrong.sign_manifest(UPGRADE_DISC_SIGNING_CONTEXT, &catalog_bytes)?;
    let wrong_key_refused = verify_and_pin_upgrade_disc(
        &enhanced_mac,
        &ctrl_vm_dir,
        &disc_img,
        &catalog_bytes,
        &wrong_key_sig,
        &store,
        &PackageAdmissionContext::default(),
        &sealed,
    )
    .is_err();

    let wrong_ctx_sig = kp.sign_manifest(SHEEPPKG_V2_SIGNING_CONTEXT, &catalog_bytes)?;
    let wrong_ctx_refused = verify_and_pin_upgrade_disc(
        &enhanced_mac,
        &ctrl_vm_dir,
        &disc_img,
        &catalog_bytes,
        &wrong_ctx_sig,
        &store,
        &PackageAdmissionContext::default(),
        &sealed,
    )
    .is_err();

    let mut revoked_store = PackageTrustStore::from_persisted(sheeppkg_v2::PersistedPackageTrustStore {
        schema: sheeppkg_v2::SHEEPPKG_TRUST_STORE_SCHEMA.into(),
        epoch: 2,
        keys: vec![],
        revoked_key_ids: vec![kp.key_id.clone()],
    })?;
    let _ = &mut revoked_store;
    let revoked_key_refused = verify_and_pin_upgrade_disc(
        &enhanced_mac,
        &ctrl_vm_dir,
        &disc_img,
        &catalog_bytes,
        &sig_bytes,
        &revoked_store,
        &PackageAdmissionContext::default(),
        &sealed,
    )
    .is_err();

    let faithful_refused = verify_and_pin_upgrade_disc(
        &faithful_mac,
        &ctrl_vm_dir,
        &disc_img,
        &catalog_bytes,
        &sig_bytes,
        &store,
        &PackageAdmissionContext::default(),
        &sealed,
    )
    .is_err();

    let mut busy_mac = enhanced_mac.clone();
    busy_mac.runtime_optical_media = Some("/tmp/occupied.iso".into());
    let occupied_refused = ensure_optical_slot_available(&busy_mac, false).is_err()
        && busy_mac.runtime_optical_media.as_deref() == Some("/tmp/occupied.iso");

    let grants =
        HostCapabilityGrants::from_profile_with_host_stores(&enhanced_mac, false, false, false);
    let zero_host_perms = !grants.hybrid_enabled
        && !grants.webview_enabled
        && !grants.unclassic_enabled
        && !grants.mcp_automation_enabled
        && !grants.folder_sharing_enabled;

    let _ = std::fs::remove_dir_all(&ctrl_vm_dir);
    let _ = std::fs::remove_dir_all(&ctrl_93_lib);

    let report = serde_json::json!({
        "schema": UPGRADE_DISC_SCHEMA,
        "disc_id": catalog.disc_id,
        "disc_version": catalog.disc_version,
        "target_os_version": catalog.target_os_version,
        "guest_tools_hook": catalog.guest_tools,
        "image_sha256": img_sha,
        "pinned_app": {
            "package_id": SHEEPBATCHIMAGE_PACKAGE_ID,
            "file_type": type_str,
            "creator": creator_str,
            "data_fork_bytes": data_fork.len(),
            "data_fork_sha256": app_payload_desc.data_fork_sha256,
            "resource_fork_bytes": rsrc_fork.len(),
            "resource_fork_sha256": app_payload_desc.resource_fork_sha256,
            "fd_flags": format!("0x{fd_flags:04x}"),
        },
        "controls": {
            "accepted_922_to_93_enhanced": accepted,
            "refused_downgrade_93_to_922": downgrade_refused,
            "refused_same_version_93_to_93": same_version_refused,
            "refused_tampered_disc_image": tampered_disc_refused,
            "refused_wrong_key": wrong_key_refused,
            "refused_wrong_context": wrong_ctx_refused,
            "refused_revoked_key": revoked_key_refused,
            "refused_faithful_profile": faithful_refused,
            "refused_occupied_drive_no_eject": occupied_refused,
            "zero_host_permissions_granted": zero_host_perms,
        }
    });
    std::fs::write(
        out_dir.join("admission-controls.json"),
        serde_json::to_vec_pretty(&report).map_err(|e| e.to_string())?,
    )
    .map_err(|e| e.to_string())?;
    println!("{}", serde_json::to_string_pretty(&report).unwrap());
    Ok(())
}

fn cmd_install_upgrade_disc(
    lib_root: &Path,
    vm_id: &str,
    clone_disk: &Path,
    orig_disk: &Path,
    disc_dir: &Path,
    fault: Option<&'static str>,
) -> Result<(), String> {
    let orig_sha = sha256_file_stream(orig_disk)?;
    let store = load_trust_store(disc_dir)?;
    let catalog_bytes =
        std::fs::read(disc_dir.join("UpgradeDisc.sheeppkg.json")).map_err(|e| e.to_string())?;
    let sig_bytes =
        std::fs::read(disc_dir.join("UpgradeDisc.sheeppkg.sig.json")).map_err(|e| e.to_string())?;
    let disc_img = disc_dir.join("UpgradeDisc.dsk");

    let mut inner_res = Ok(());
    vm::test_with_library_root(lib_root, || {
        inner_res = (|| -> Result<(), String> {
            let vm_dir = vm::vm_dir_for(vm_id);
            std::fs::create_dir_all(&vm_dir).map_err(|e| e.to_string())?;
            let target_disk = vm_dir.join("system.dsk");
            clone_or_copy_disk(clone_disk, &target_disk)?;
            let profile = make_profile(vm_id, &target_disk, Some("enhanced"));
            vm::save_test_manifest(&[profile.clone()])?;

            // Only seed UserKeep.txt when not resuming from a mid-install fault state.
            if package_install::load_journal(&vm_dir)?.is_none() {
                ensure_user_keep_file(&target_disk)?;
            }

            let verified = verify_and_pin_upgrade_disc(
                &profile,
                &vm_dir,
                &disc_img,
                &catalog_bytes,
                &sig_bytes,
                &store,
                &PackageAdmissionContext::default(),
                &disc_dir.join("sealed"),
            )?;
            let lease = vm::lock_storage(vm_id)?;
            set_install_fault(fault);
            let res = install_verified_upgrade_disc(
                &profile,
                &vm_dir,
                &lease,
                &verified,
                None,
                Some((orig_disk, &orig_sha)),
            );
            set_install_fault(None);
            let outcome = res?;
            let os_after = detect_installed_os_version(&profile, &vm_dir)?;
            let report = serde_json::json!({
                "installed": true,
                "os_version": os_after.to_string(),
                "receipts": outcome.receipts,
                "notes": outcome.notes,
                "original_sha256": orig_sha,
                "original_byte_identical": sha256_file_stream(orig_disk)? == orig_sha,
            });
            println!("{}", serde_json::to_string_pretty(&report).unwrap());
            Ok(())
        })();
    });
    inner_res
}

fn cmd_recover(lib_root: &Path, vm_id: &str) -> Result<(), String> {
    let mut inner_res = Ok(());
    vm::test_with_library_root(lib_root, || {
        inner_res = (|| -> Result<(), String> {
            let vm_dir = vm::vm_dir_for(vm_id);
            let profile = vm::get_profile(vm_id)?;
            let lease = vm::lock_storage(vm_id)?;
            recover_in_bundle(&profile, &vm_dir, &lease)?;
            recover_in_bundle(&profile, &vm_dir, &lease)?;
            let os_ver = detect_installed_os_version(&profile, &vm_dir)?;
            let installed = list_installed_versions(&vm_dir)?;
            let orphan_stages: Vec<String> = std::fs::read_dir(&vm_dir)
                .map_err(|e| e.to_string())?
                .filter_map(|e| e.ok())
                .filter_map(|e| e.file_name().into_string().ok())
                .filter(|name| name.contains(".pkg-stage."))
                .collect();
            let report = serde_json::json!({
                "recovered": true,
                "os_version": os_ver.to_string(),
                "installed_packages": installed,
                "orphan_stage_files": orphan_stages,
            });
            println!("{}", serde_json::to_string_pretty(&report).unwrap());
            Ok(())
        })();
    });
    inner_res
}

fn cmd_detect_os(lib_root: &Path, vm_id: &str) -> Result<(), String> {
    let mut inner_res = Ok(());
    vm::test_with_library_root(lib_root, || {
        inner_res = (|| -> Result<(), String> {
            let vm_dir = vm::vm_dir_for(vm_id);
            let profile = vm::get_profile(vm_id)?;
            let os_ver = detect_installed_os_version(&profile, &vm_dir)?;
            let installed = list_installed_versions(&vm_dir)?;
            let report = serde_json::json!({
                "vm_id": vm_id,
                "os_version": os_ver.to_string(),
                "installed_packages": installed,
            });
            println!("{}", serde_json::to_string_pretty(&report).unwrap());
            Ok(())
        })();
    });
    inner_res
}

fn cmd_seed_batch_work(disk: &Path, input_dir: &Path, collide_sentinel: Option<&Path>) -> Result<(), String> {
    ensure_user_keep_file(disk)?;
    hfsplus_pkg_fs::ensure_folder(disk, "/Applications (Mac OS 9)/BatchInput")?;
    hfsplus_pkg_fs::ensure_folder(disk, "/Applications (Mac OS 9)/BatchOutput")?;

    let mut seeded = Vec::new();
    let mut entries: Vec<_> = std::fs::read_dir(input_dir)
        .map_err(|e| e.to_string())?
        .filter_map(|e| e.ok())
        .filter(|e| e.path().is_file())
        .collect();
    entries.sort_by_key(|e| e.file_name());
    for entry in entries {
        let p = entry.path();
        let name = p
            .file_name()
            .and_then(|s| s.to_str())
            .ok_or("non-utf8 input filename")?;
        let bytes = std::fs::read(&p).map_err(|e| e.to_string())?;
        let dest = format!("/Applications (Mac OS 9)/BatchInput/{name}");
        hfsplus_pkg_fs::install_file(
            disk,
            &HfsPlusFileSpec {
                install_path: &dest,
                data_fork: &bytes,
                resource_fork: b"",
                file_type: *b"BMP ",
                file_creator: *b"SbI1",
                fd_flags: 0,
            },
        )?;
        seeded.push(dest);
    }

    if let Some(sentinel_path) = collide_sentinel {
        let bytes = std::fs::read(sentinel_path).map_err(|e| e.to_string())?;
        let name = sentinel_path
            .file_name()
            .and_then(|s| s.to_str())
            .ok_or("non-utf8 sentinel filename")?;
        let dest = format!("/Applications (Mac OS 9)/BatchOutput/{name}");
        hfsplus_pkg_fs::install_file(
            disk,
            &HfsPlusFileSpec {
                install_path: &dest,
                data_fork: &bytes,
                resource_fork: b"",
                file_type: *b"TEXT",
                file_creator: *b"ttxt",
                fd_flags: 0,
            },
        )?;
        seeded.push(dest);
    }

    let report = serde_json::json!({
        "seeded": seeded,
    });
    println!("{}", serde_json::to_string_pretty(&report).unwrap());
    Ok(())
}

fn cmd_remove_package(
    lib_root: &Path,
    vm_id: &str,
    orig_disk: &Path,
    package_id: &str,
    fault: Option<&'static str>,
) -> Result<(), String> {
    let orig_sha = sha256_file_stream(orig_disk)?;
    let mut inner_res = Ok(());
    vm::test_with_library_root(lib_root, || {
        inner_res = (|| -> Result<(), String> {
            let vm_dir = vm::vm_dir_for(vm_id);
            let profile = vm::get_profile(vm_id)?;
            let target_disk = Path::new(
                profile
                    .system_disk
                    .as_deref()
                    .ok_or("missing profile.system_disk")?,
            )
            .to_path_buf();
            let lease = vm::lock_storage(vm_id)?;
            let receipt = load_installed_receipt(&vm_dir, package_id)?;
            let expected_paths: Vec<String> = receipt
                .as_ref()
                .map(|r| r.payloads.iter().map(|p| p.install_path.clone()).collect())
                .unwrap_or_default();

            set_install_fault(fault);
            let res = remove_installed_package(
                &profile,
                &vm_dir,
                &lease,
                package_id,
                Some((orig_disk, &orig_sha)),
            );
            set_install_fault(None);
            res?;

            let all_gone = expected_paths
                .iter()
                .all(|p| inspect_offline_payload_file(&target_disk, p).is_err());
            let user_keep =
                inspect_offline_payload_file(&target_disk, "/Applications (Mac OS 9)/UserKeep.txt")?;
            let user_keep_ok = user_keep.data_fork
                == b"User file preserved across SheepPkg v2 install and removal.\r";
            let orig_unchanged = sha256_file_stream(orig_disk)? == orig_sha;
            let os_after = detect_installed_os_version(&profile, &vm_dir)?;
            let receipt_gone = load_installed_receipt(&vm_dir, package_id)?.is_none();

            if !all_gone || !user_keep_ok || !orig_unchanged || !receipt_gone {
                return Err("post-removal verification invariant failed".into());
            }
            let report = serde_json::json!({
                "removed": true,
                "package_id": package_id,
                "app_gone": all_gone,
                "receipt_gone": receipt_gone,
                "os_version_after": os_after.to_string(),
                "user_file_preserved": user_keep_ok,
                "original_byte_identical": orig_unchanged,
                "original_sha256": orig_sha,
                "post_remove_disk_sha256": sha256_file_stream(&target_disk)?,
            });
            println!("{}", serde_json::to_string_pretty(&report).unwrap());
            Ok(())
        })();
    });
    inner_res
}

fn cmd_inspect_file(disk: &Path, path: &str, extract_data: Option<&Path>) -> Result<(), String> {
    let report = match inspect_offline_payload_file(disk, path) {
        Ok(p) => {
            if let Some(out) = extract_data {
                if let Some(parent) = out.parent() {
                    std::fs::create_dir_all(parent).map_err(|e| e.to_string())?;
                }
                std::fs::write(out, &p.data_fork).map_err(|e| e.to_string())?;
            }
            serde_json::json!({
                "present": true,
                "path": p.path,
                "data_fork_bytes": p.data_fork.len(),
                "data_fork_sha256": sheeppkg_v2::sha256_hex(&p.data_fork),
                "resource_fork_bytes": p.resource_fork.len(),
                "resource_fork_sha256": sheeppkg_v2::sha256_hex(&p.resource_fork),
                "file_type": String::from_utf8_lossy(&p.file_type),
                "creator": String::from_utf8_lossy(&p.creator),
                "fd_flags": format!("0x{:04x}", p.fd_flags),
            })
        }
        Err(reason) => serde_json::json!({
            "present": false,
            "path": path,
            "reason": reason,
        }),
    };
    println!("{}", serde_json::to_string_pretty(&report).unwrap());
    Ok(())
}

#[cfg(any(test, feature = "test-support"))]
fn cmd_write_synthetic_hfsplus(dest: &Path, total_blocks: u32) -> Result<(), String> {
    if total_blocks < 256 {
        return Err(format!("total_blocks must be >= 256 (got {total_blocks})"));
    }
    if let Some(parent) = dest.parent().filter(|parent| !parent.as_os_str().is_empty()) {
        std::fs::create_dir_all(parent).map_err(|e| format!("mkdir {}: {e}", parent.display()))?;
    }
    hfsplus_pkg_fs::test_support::write_synthetic_hfsplus_system_image_sized(dest, total_blocks);
    println!(
        "{}",
        serde_json::json!({
            "dest": dest.to_string_lossy(),
            "total_blocks": total_blocks,
        })
    );
    Ok(())
}

#[cfg(not(any(test, feature = "test-support")))]
fn cmd_write_synthetic_hfsplus(_dest: &Path, _total_blocks: u32) -> Result<(), String> {
    Err("write-synthetic-hfsplus requires --features test-support".into())
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let res = match args.get(1).map(String::as_str) {
        Some("prepare-fixture") if args.len() == 4 => {
            cmd_prepare_fixture(Path::new(&args[2]), Path::new(&args[3]))
        }
        Some("install") if args.len() == 7 => cmd_install(
            Path::new(&args[2]),
            &args[3],
            Path::new(&args[4]),
            Path::new(&args[5]),
            Path::new(&args[6]),
        ),
        Some("inspect") if args.len() == 4 => cmd_inspect(Path::new(&args[2]), &args[3]),
        Some("remove") if args.len() == 5 => {
            cmd_remove(Path::new(&args[2]), &args[3], Path::new(&args[4]))
        }
        Some("prepare-upgrade-disc") if args.len() == 4 => {
            cmd_prepare_upgrade_disc(Path::new(&args[2]), Path::new(&args[3]), "9.3")
        }
        Some("prepare-upgrade-disc") if args.len() == 6 && args[4] == "--target-os" => {
            cmd_prepare_upgrade_disc(Path::new(&args[2]), Path::new(&args[3]), &args[5])
        }
        Some("install-upgrade-disc") if args.len() == 7 || args.len() == 9 => {
            match parse_optional_fault(&args, 7) {
                Ok(fault) => cmd_install_upgrade_disc(
                    Path::new(&args[2]),
                    &args[3],
                    Path::new(&args[4]),
                    Path::new(&args[5]),
                    Path::new(&args[6]),
                    fault,
                ),
                Err(e) => Err(e),
            }
        }
        Some("recover") if args.len() == 4 => cmd_recover(Path::new(&args[2]), &args[3]),
        Some("detect-os") if args.len() == 4 => cmd_detect_os(Path::new(&args[2]), &args[3]),
        Some("seed-batch-work") if args.len() == 4 => {
            cmd_seed_batch_work(Path::new(&args[2]), Path::new(&args[3]), None)
        }
        Some("seed-batch-work") if args.len() == 6 && args[4] == "--sentinel" => {
            cmd_seed_batch_work(
                Path::new(&args[2]),
                Path::new(&args[3]),
                Some(Path::new(&args[5])),
            )
        }
        Some("remove-package") if args.len() == 6 || args.len() == 8 => {
            match parse_optional_fault(&args, 6) {
                Ok(fault) => cmd_remove_package(
                    Path::new(&args[2]),
                    &args[3],
                    Path::new(&args[4]),
                    &args[5],
                    fault,
                ),
                Err(e) => Err(e),
            }
        }
        Some("inspect-file") if args.len() == 4 => {
            cmd_inspect_file(Path::new(&args[2]), &args[3], None)
        }
        Some("inspect-file") if args.len() == 6 && args[4] == "--extract-data" => {
            cmd_inspect_file(Path::new(&args[2]), &args[3], Some(Path::new(&args[5])))
        }
        Some("write-synthetic-hfsplus") if args.len() == 3 || args.len() == 4 => {
            let total_blocks = if args.len() == 4 {
                args[3]
                    .parse::<u32>()
                    .map_err(|e| format!("invalid total_blocks {:?}: {e}", args[3]))
            } else {
                Ok(2048)
            };
            match total_blocks {
                Ok(blocks) => cmd_write_synthetic_hfsplus(Path::new(&args[2]), blocks),
                Err(e) => Err(e),
            }
        }
        _ => Err(
            "usage: sheeppkg_v2_trial <prepare-fixture|install|inspect|remove|prepare-upgrade-disc|install-upgrade-disc|recover|detect-os|seed-batch-work|remove-package|inspect-file|write-synthetic-hfsplus> ...".to_string(),
        ),
    };
    if let Err(e) = res {
        eprintln!("sheeppkg_v2_trial error: {e}");
        std::process::exit(1);
    }
}
