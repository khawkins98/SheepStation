use sheepstation_core::hfsplus_pkg_fs::{self, HfsPlusFileSpec};
use sheepstation_core::package_admission::HostCapabilityGrants;
use sheepstation_core::package_install::{
    install_verified_package, remove_installed_package, sha256_file_stream,
};
use sheepstation_core::sheeppkg_v2::{
    self, ensure_optical_slot_available, inspect_offline_payload_file,
    test_support as pkg_test, verify_and_pin_package_media, FinderMetadata,
    PackageAdmissionContext, PackageMediaDescriptor, PackagePayloadDescriptor, PackageTrustStore,
    SheepPkgV2Manifest, TrustedPackageKey, SHEEPPKG_V2_SCHEMA, SHEEPPKG_V2_SIGNING_CONTEXT,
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
        _ => Err(
            "usage: sheeppkg_v2_trial <prepare-fixture|install|inspect|remove> ...".to_string(),
        ),
    };
    if let Err(e) = res {
        eprintln!("sheeppkg_v2_trial error: {e}");
        std::process::exit(1);
    }
}
