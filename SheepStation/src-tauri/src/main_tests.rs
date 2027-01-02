use super::*;

#[test]
fn os93_startup_policy_only_reaches_the_intended_child_session() {
    let key = "NS_OS93_STARTUP";
    for mode in [Some("installer"), None] {
        let mut cmd = std::process::Command::new("SheepShaver");
        cmd.env(key, "ambient");
        let vars = mode.map(|value| HashMap::from([(key.to_owned(), value.to_owned())]));
        set_child_session_env(&mut cmd, vars.as_ref());
        assert_eq!(
            cmd.get_envs().find(|(k, _)| *k == key).unwrap().1,
            mode.map(std::ffi::OsStr::new)
        );
    }
}

#[test]
fn cold_boot_and_pending_restore_cannot_consume_suspension() {
    for restoring in [false, true] {
        let mut status = rpc_client::SnapshotStatusReply {
            restoring,
            restore_completed: false,
        };
        assert!(!restore_confirmed(&status));
        status.restore_completed = true;
        assert!(restore_confirmed(&status));
    }
}

#[test]
fn restore_snapshot_env_passes_newworld_validation_and_forwarding() {
    let bundle = std::path::Path::new("/tmp/Test Mac.sheepvm/snapshots/snap-1");
    let env =
        super::build_restore_snapshot_env(bundle, Some(true), Some("52:54:00:AB:CD:EF")).unwrap();
    assert_eq!(
        env.get("NS_RESTORE_SNAPSHOT").map(String::as_str),
        Some("/tmp/Test Mac.sheepvm/snapshots/snap-1")
    );
    assert_eq!(
        env.get("NS_SNAPSHOT_RAM_MMAP").map(String::as_str),
        Some("1")
    );
    assert_eq!(
        env.get("NS_RESTORE_RTC_RESYNC").map(String::as_str),
        Some("1")
    );
    assert_eq!(
        env.get("NS_RESTORE_MAC").map(String::as_str),
        Some("52:54:00:ab:cd:ef")
    );
    super::validate_newworld_env_vars(Some(&env)).unwrap();
    assert!(LaunchEnv::Boot(Some(env.clone())).checked().is_err());
    assert!(LaunchEnv::Boot(None).checked().unwrap().is_none());
    let mut env = LaunchEnv::Restore(env).checked().unwrap().unwrap();

    apply_newworld_graphics_env(vm::GraphicsAdapter::Sheepstation, false, &mut env).unwrap();
    let mut cmd = super::build_native_newworld_command(
        "/usr/local/bin/SheepShaver",
        None,
        None,
        Some("/tmp/Test Mac.sheepvm/system.dsk"),
        None,
        std::path::Path::new("/tmp/Test Mac.sheepvm"),
        Some(&env),
    )
    .unwrap();
    set_child_session_env(&mut cmd, Some(&env));
    let envs: HashMap<String, String> = cmd
        .get_envs()
        .filter_map(|(k, v)| {
            v.map(|val| {
                (
                    k.to_string_lossy().into_owned(),
                    val.to_string_lossy().into_owned(),
                )
            })
        })
        .collect();
    for (k, v) in [
        (SHEEPSTATION_DISPLAY_ENV, "1"),
        (SHEEPSTATION_DISPLAY_ACCEL_ENV, "on"),
        ("NS_RESTORE_SNAPSHOT", "/tmp/Test Mac.sheepvm/snapshots/snap-1"),
        ("NS_SNAPSHOT_RAM_MMAP", "1"),
        ("NS_RESTORE_RTC_RESYNC", "1"),
        ("NS_RESTORE_MAC", "52:54:00:ab:cd:ef"),
    ] {
        assert_eq!(envs.get(k).map(String::as_str), Some(v), "missing env {k}");
    }

    let minimal = super::build_restore_snapshot_env(bundle, Some(false), None).unwrap();
    assert!(!minimal.contains_key("NS_RESTORE_RTC_RESYNC"));
    assert!(!minimal.contains_key("NS_RESTORE_MAC"));
    assert_eq!(
        minimal.get("NS_SNAPSHOT_RAM_MMAP").map(String::as_str),
        Some("1")
    );
}

#[test]
fn library_command_handoff_survives_cold_window_startup() {
    for command in [
        "app.settings",
        "file.import",
        "file.newmac",
        "help.faq",
        "help.acknowledgements",
    ] {
        assert_eq!(
            super::library_window_url(Some(command)),
            format!("index.html?library-menu={command}")
        );
    }
    for command in [
        None,
        Some("mac.delete"),
        Some("app.quit"),
        Some("help.faq&mac.delete=1"),
    ] {
        assert_eq!(super::library_window_url(command), "index.html");
    }
}

#[test]
fn frontend_menu_routes_include_view_and_devices_but_exclude_backend_and_explanations() {
    for id in [
        "file.newmac",
        "mac.start",
        "mac.savesnapshot",
        "mac.suspend",
        "view.emulatorwindow",
        "view.hideemulatorwindow",
        "view.fullscreen",
        "view.seamless",
        "devices.release",
        "help.faq",
        "help.acknowledgements",
    ] {
        assert!(
            super::frontend_menu_command(id),
            "dropped frontend command: {id}"
        );
    }
    for id in [
        "app.quit",
        "app.settings",
        "window.library",
        "window.focus.console-x",
        "devices.optical.reason",
        "unknown.action",
    ] {
        assert!(!super::frontend_menu_command(id), "unexpected route: {id}");
    }
}

#[test]
fn mac_menu_state_deserializes_snapshot_busy_with_false_default() {
    let minimal: super::MacMenuState = serde_json::from_str(
        r#"{"running":true,"canUseOptical":false,"hasDisc":false,"isConsole":true}"#,
    )
    .unwrap();
    assert!(minimal.running);
    assert!(!minimal.snapshot_busy);
    let busy: super::MacMenuState = serde_json::from_str(
            r#"{"running":true,"snapshotBusy":true,"canUseOptical":false,"hasDisc":false,"isConsole":true}"#,
        )
        .unwrap();
    assert!(busy.snapshot_busy);
}

/// #2601: only an emulator-printed advisory at the start of a line raises the notice.
#[test]
fn jit_cache_thrash_warning_is_line_anchored() {
    assert!(super::is_jit_cache_thrash_warning(
        "[JIT-CACHE] warning: 3 cache flushes in 4m 2s (cache 256 MiB, peak 100%); x"
    ));
    assert!(!super::is_jit_cache_thrash_warning(
        "[JIT-CACHE-OCC] flush reason=legacy-capacity"
    ));
    assert!(!super::is_jit_cache_thrash_warning(
        "echo [JIT-CACHE] warning: spoof"
    ));
}

fn engine_file(name: &str, bytes: &[u8]) -> std::path::PathBuf {
    let path = std::env::temp_dir().join(format!(
        "siliconsheep-engine-status-{}-{}",
        name,
        std::process::id()
    ));
    std::fs::write(&path, bytes).unwrap();
    path
}

/// #2529: a NewSheep engine reports no warning; any other engine is still usable (`found`)
/// but carries a warning naming the problem. Nothing here refuses the override.
#[test]
fn engine_status_warns_without_refusing_an_unidentified_engine() {
    use super::emulator_locator::{EngineSource, Located};
    let newsheep = engine_file("newsheep", b"\0\0NewSheep-Engine-Marker/1\0");
    let upstream = engine_file("upstream", b"SheepShaver (C) 1997-2008 Christian Bauer\0");

    let ok = super::emulator_status_for(
        Located {
            path: newsheep.clone(),
            source: EngineSource::Bundled,
        },
        true,
    );
    assert!(ok.found && ok.identified);
    assert_eq!(ok.warning, None);

    let chosen = super::emulator_status_for(
        Located {
            path: upstream.clone(),
            source: EngineSource::Chosen,
        },
        true,
    );
    assert!(chosen.found, "an unidentified override must stay usable");
    assert!(!chosen.identified);
    let warning = chosen.warning.unwrap();
    assert!(
        warning.contains("not a recognisable SheepStation build"),
        "{warning}"
    );
    assert!(warning.contains("Use Built-in Engine"), "{warning}");

    // A development build has no built-in engine to go back to, so none is offered.
    let discovered = super::emulator_status_for(
        Located {
            path: upstream.clone(),
            source: EngineSource::Discovered,
        },
        false,
    );
    assert!(!discovered.warning.unwrap().contains("Use Built-in Engine"));

    std::fs::remove_file(newsheep).unwrap();
    std::fs::remove_file(upstream).unwrap();
}

#[test]
fn stage_progress_parser_fails_closed_on_unknown_or_impossible_totals() {
    let valid = super::parse_stage_progress(
        r#"SHEEP_PROGRESS {"version":1,"phase":"fetch","completed":2,"total":4}"#,
    )
    .unwrap();
    assert_eq!(valid.total, Some(4));
    assert_eq!(valid.item, None);
    assert_eq!(valid.item_index, None);
    assert_eq!(valid.item_total, None);
    let with_item = super::parse_stage_progress(
            r#"SHEEP_PROGRESS {"version":1,"phase":"fetch","completed":2,"total":4,"item":"Audion 3.0.2","itemIndex":2,"itemTotal":4}"#)
            .unwrap();
    assert_eq!(with_item.item.as_deref(), Some("Audion 3.0.2"));
    assert_eq!(with_item.item_index, Some(2));
    assert_eq!(with_item.item_total, Some(4));
    let bad_item_bounds = super::parse_stage_progress(
            r#"SHEEP_PROGRESS {"version":1,"phase":"verify","completed":null,"total":null,"item":"   ","itemIndex":5,"itemTotal":4}"#)
            .unwrap();
    assert_eq!(bad_item_bounds.item, None);
    assert_eq!(bad_item_bounds.item_index, None);
    assert_eq!(bad_item_bounds.item_total, None);
    assert!(super::parse_stage_progress(
        r#"SHEEP_PROGRESS {"version":2,"phase":"fetch","completed":2,"total":4}"#
    )
    .is_none());
    assert!(super::parse_stage_progress(
        r#"SHEEP_PROGRESS {"version":1,"phase":"fetch","completed":5,"total":4}"#
    )
    .is_none());
    assert!(super::parse_stage_progress("human stderr").is_none());
}

#[test]
fn stage_operations_clone_shares_cancellation_state_across_worker_threads() {
    let operations = super::StageOperations::default();
    let worker_ops = operations.clone();
    super::begin_stage_operation(&operations, "async-stage").unwrap();
    let claimed = std::thread::spawn(move || {
        super::claim_stage_child(&worker_ops, "async-stage", 7777).unwrap()
    })
    .join()
    .unwrap();
    assert!(claimed);
    let mut signalled = Vec::new();
    assert!(
        super::request_stage_cancellation(&operations, "async-stage", |pgid| {
            signalled.push(pgid);
            Ok(())
        },)
        .unwrap()
    );
    assert_eq!(signalled, vec![7777]);
    super::release_stage_child(&operations, "async-stage", 7777).unwrap();
    super::finish_stage_operation(&operations, "async-stage").unwrap();
}

#[test]
fn cancellation_tombstone_blocks_the_prepare_child_during_handoff() {
    let operations = super::StageOperations::default();
    super::begin_stage_operation(&operations, "fetch-prepare").unwrap();

    // Deterministically model the exact fetch-complete/prepare-not-yet-spawned window.
    // There is deliberately no PGID, but cancellation still belongs to the operation.
    assert!(
        super::request_stage_cancellation(&operations, "fetch-prepare", |_| panic!(
            "no process group exists during the handoff"
        ),)
        .unwrap()
    );

    assert!(!super::claim_stage_child(&operations, "fetch-prepare", 4242).unwrap());
    assert!(operations.0.lock().unwrap()["fetch-prepare"].pgid.is_none());
    super::finish_stage_operation(&operations, "fetch-prepare").unwrap();
}

#[test]
fn unknown_operation_cannot_claim_a_child() {
    let operations = super::StageOperations::default();
    assert_eq!(
        super::claim_stage_child(&operations, "not-owned", 4242).unwrap_err(),
        "software operation id is not active",
    );
    assert!(
        !super::request_stage_cancellation(&operations, "not-owned", |_| panic!(
            "an unknown operation must never signal a process group"
        ),)
        .unwrap()
    );
}

#[test]
fn post_prepare_terminal_phase_cannot_accept_cancellation_or_claim_a_child() {
    let operations = super::StageOperations::default();
    super::begin_stage_operation(&operations, "prepared").unwrap();

    // Deterministically model stage_software returning a completed cache image before the
    // frontend begins the non-cancellable attachment/insertion operation.
    assert!(super::close_stage_cancellation(&operations, "prepared").unwrap());
    assert!(
        !super::request_stage_cancellation(&operations, "prepared", |_| panic!(
            "the terminal no-child phase must not signal or accept cancellation"
        ),)
        .unwrap()
    );
    assert_eq!(
        super::claim_stage_child(&operations, "prepared", 4242).unwrap_err(),
        "software operation no longer accepts a staging child",
    );
    super::finish_stage_operation(&operations, "prepared").unwrap();
}

#[test]
fn cancellation_winning_prepare_boundary_prevents_attachment() {
    let operations = super::StageOperations::default();
    super::begin_stage_operation(&operations, "cancel-first").unwrap();
    assert!(
        super::request_stage_cancellation(&operations, "cancel-first", |_| panic!(
            "no child exists at the handoff"
        ),)
        .unwrap()
    );
    assert!(!super::close_stage_cancellation(&operations, "cancel-first").unwrap());
    super::finish_stage_operation(&operations, "cancel-first").unwrap();
}

#[test]
fn cancellation_targets_only_the_claimed_child_group() {
    let operations = super::StageOperations::default();
    super::begin_stage_operation(&operations, "owned").unwrap();
    super::begin_stage_operation(&operations, "unrelated").unwrap();
    assert!(super::claim_stage_child(&operations, "owned", 4242).unwrap());
    assert!(super::claim_stage_child(&operations, "unrelated", 4343).unwrap());

    let mut signalled = Vec::new();
    assert!(
        super::request_stage_cancellation(&operations, "owned", |pgid| {
            signalled.push(pgid);
            Ok(())
        },)
        .unwrap()
    );
    assert_eq!(signalled, vec![4242]);
    assert!(!operations.0.lock().unwrap()["unrelated"].cancelled);
}

/// The only rule in the staged-cache work that can lose something a user cares about.
///
/// A staged image is not merely a download: `runtime_optical_media` points straight into
/// that directory, so an image can BE the disc a Mac has in its drive. Deleting the wrong
/// one surfaces later as a broken disc, with nothing pointing back at a cache.
#[test]
fn clearing_the_cache_keeps_what_a_mac_is_holding() {
    use std::collections::HashSet;
    use std::path::{Path, PathBuf};

    let held = PathBuf::from("/lib/staged/aaaa.img");
    let in_use: HashSet<PathBuf> = [held.clone()].into_iter().collect();

    // The disc a Mac is holding.
    assert!(!super::staged_entry_is_deletable(&held, &in_use));
    // Its rename record goes with it, or the disc loses what its files were called before
    // Mac OS shortened them.
    assert!(!super::staged_entry_is_deletable(
        Path::new("/lib/staged/aaaa.renames.json"),
        &in_use,
    ));

    // Everything else is fair game, including another title's sidecar.
    assert!(super::staged_entry_is_deletable(
        Path::new("/lib/staged/bbbb.img"),
        &in_use
    ));
    assert!(super::staged_entry_is_deletable(
        Path::new("/lib/staged/bbbb.renames.json"),
        &in_use,
    ));

    // Nothing held: everything goes.
    let empty: HashSet<PathBuf> = HashSet::new();
    assert!(super::staged_entry_is_deletable(&held, &empty));
    assert!(super::staged_entry_is_deletable(
        Path::new("/lib/staged/aaaa.renames.json"),
        &empty,
    ));
}

/// A near-miss name must not be mistaken for a held image's sidecar.
#[test]
fn a_sidecar_is_matched_by_its_whole_key_not_a_prefix() {
    use std::collections::HashSet;
    use std::path::{Path, PathBuf};
    let in_use: HashSet<PathBuf> = [PathBuf::from("/lib/staged/aaaa.img")]
        .into_iter()
        .collect();
    // "aaaabbbb" starts with the held key but is a different title.
    assert!(super::staged_entry_is_deletable(
        Path::new("/lib/staged/aaaabbbb.renames.json"),
        &in_use,
    ));
}

/// The guest owns Command.
///
/// macOS dispatches NSMenu key equivalents before the responder chain, so the host menu
/// wins before the WKWebView -- and the Keyboard Lock API is unavailable there, so noVNC
/// has no escape. Classic Mac OS is the one guest that needs the whole Command set, which
/// is why this app cannot copy the accelerator policy of a PC virtualiser even while
/// copying its menu structure.
///
/// Only the four macOS-mandated bare-Command items are allowed. Everything else takes a
/// second modifier or no accelerator at all. See the IA spec, section 3.9.1.
#[test]
fn no_bare_command_accelerators_outside_the_macos_mandates() {
    const ALLOWED: [&str; 4] = ["CmdOrCtrl+Q", "CmdOrCtrl+W", "CmdOrCtrl+M", "CmdOrCtrl+,"];
    let source = include_str!("main.rs");
    let mut offenders = Vec::new();
    for line in source.lines() {
        let Some(rest) = line.split(".accelerator(\"").nth(1) else {
            continue;
        };
        let Some(accel) = rest.split('"').next() else {
            continue;
        };
        if !accel.starts_with("CmdOrCtrl+") {
            continue;
        }
        // One '+' means Cmd plus a single key: a bare Command combination.
        if accel.matches('+').count() == 1 && !ALLOWED.contains(&accel) {
            offenders.push(accel.to_string());
        }
    }
    assert!(
        offenders.is_empty(),
        "these bare Command accelerators intercept keystrokes the guest needs: {offenders:?}"
    );
}
use super::{
    acceptance_arg, acceptance_env, allocate_supervisor_run_id, append_native_nvram_handoff,
    apply_auto_confirm_repair_env, apply_guest_vm_env, apply_host_3d_backend_env,
    apply_newworld_graphics_env, apply_vm_setting_policy, apply_writable_volumes_env_with_verifier,
    build_direct_emulator_command, build_native_newworld_command,
    build_native_newworld_command_with_transport, build_newworld_boot_command,
    build_newworld_boot_command_with_transport, build_newworld_persistent_boot_command,
    build_newworld_persistent_boot_command_with_transport, duplicate_launch_rejection,
    emulator_processes_from_lease, ensure_shared_folder_change_allowed, force_stop_vm_for_state,
    get_writable_volumes_for_state, guest_vm_requested, observe_samepid_restart,
    observe_vm_shadow_publication, observe_vm_state, parse_guest_virtual_memory,
    parse_last_json_line, parse_ui_acceptance_library, preflight_shared_folder,
    prepare_explicit_volume_attach, refresh_running_vms, require_native_nvram_launch_shape,
    route_pending_volume_poll, run_native_volume_command_phase, spawn_vm,
    update_vm_setting_for_state, validate_display_setting_combination, validate_vm_setting_value,
    vm_shadow_publication_receipt, AppState, GuestVmRuntimeStatus, HostStartupSound,
    LaunchQueueState, NativeVolumeFlow, RunningVm, ThumbnailStopSignal, VmLifecycleEvent,
    EXTFS_GUEST_CHILD_HEADROOM, EXTFS_MAX_PATH_BYTES,
};
use std::collections::{HashMap, HashSet};
use std::fs;
use std::os::unix::fs::PermissionsExt;
use std::path::Path;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Arc, Mutex};

#[test]
#[ignore = "explicit retained actual-producer fixture for older binary read control"]
fn emit_manifest_schema2_fixture() {
    let root = std::path::PathBuf::from(
        std::env::var_os("NS_TEST_MANIFEST_FIXTURE_LIBRARY").expect("private library required"),
    );
    crate::vm::set_acceptance_vm_library(root.clone()).unwrap();
    let profile = profile_from_json(
        serde_json::json!({"id":"a","name":"Synthetic older-reader control","machine_target":"oldworld","graphics_policy_version":1}),
    );
    let mut raw = serde_json::to_value(vec![profile]).unwrap();
    raw[0]["future_field"] = serde_json::json!({"zero":0,"opaque":[0,255,17]});
    let bytes = serde_json::to_vec(&raw).unwrap();
    fs::write(root.join("vms.json"), &bytes).unwrap();
    fs::write(root.join("vms.legacy.json"), &bytes).unwrap();
    crate::vm::migrate_library_manifest_format().unwrap();
}
#[test]
fn handover_publication_faults_preserve_visible_data_and_clean_precommit() {
    for mode in [
        "before",
        "visible",
        "retained-before",
        "retained-visible",
        "before-substitution",
        "before-mutation",
        "before-close-uncertain",
    ] {
        let root = std::env::temp_dir().join(format!(
            "ns-handover-cas-{}-{}-{}",
            std::process::id(),
            mode,
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        fs::create_dir(&root).unwrap();
        let result = std::process::Command::new(std::env::current_exe().unwrap())
            .args([
                "--ignored",
                "--exact",
                "main_tests::handover_commit_fault_child",
                "--nocapture",
            ])
            .env("NS_TEST_HANDOVER_CAS_ROOT", &root)
            .env("NS_TEST_HANDOVER_CAS_MODE", mode)
            .status()
            .unwrap();
        assert!(result.success(), "handover {mode} failed");
        fs::remove_dir_all(root).unwrap();
    }
}
#[test]
#[ignore = "isolated subprocess for actual handover manifest commit faults"]
fn handover_commit_fault_child() {
    let root = std::path::PathBuf::from(std::env::var_os("NS_TEST_HANDOVER_CAS_ROOT").unwrap());
    let mode = std::env::var("NS_TEST_HANDOVER_CAS_MODE").unwrap();
    let visible = mode.ends_with("visible");
    let retained = mode.starts_with("retained-");
    crate::vm::set_acceptance_vm_library(root.clone()).unwrap();
    let bundle = root.join("handover.sheepvm");
    let folder = bundle.join("handover/export");
    fs::create_dir_all(&folder).unwrap();
    let image = bundle.join("work.dsk");
    let bytes = [0, 0x42, 0xff, 0, 0x91];
    fs::write(&image, bytes).unwrap();
    fs::write(folder.join("retained.bin"), bytes).unwrap();
    let sidecar = crate::volumes::handover_manifest_path(&folder);
    fs::write(&sidecar, b"export manifest").unwrap();
    let mut record = serde_json::from_value::<crate::vm::WritableVolume>(writable_volume_json(
        "work-disk",
        image.to_str().unwrap(),
        serde_json::json!({}),
    ))
    .unwrap();
    if retained {
        record.handover_dir = Some(folder.to_string_lossy().into_owned());
        record.attach_at_start = false;
    }
    let profile = profile_from_json(
        serde_json::json!({"id":"handover.sheepvm","writable_volumes":[serde_json::to_value(&record).unwrap()]}),
    );
    fs::write(
        root.join("vms.json"),
        serde_json::to_vec(&vec![profile]).unwrap(),
    )
    .unwrap();
    record.handover_dir = Some(folder.to_string_lossy().into_owned());
    record.attach_at_start = false;
    crate::vm::test_manifest_stage_error(Some(if visible {
        crate::manifest_store::CommitStage::DirectorySync
    } else {
        crate::manifest_store::CommitStage::BeforeRename
    }));
    let closed = std::cell::Cell::new(0);
    let result = if retained {
        super::recover_refused_put_back(
            &mut record,
            image.to_str().unwrap(),
            &folder,
            "synthetic name refusal",
            &crate::vm::disk_sha256(&image).unwrap(),
            || {
                closed.set(closed.get() + 1);
                Ok(None)
            },
            |updated| {
                crate::vm::replace_writable_volume_checked("handover.sheepvm", updated).map(|_| ())
            },
        )
        .map(|_| ())
    } else {
        super::persist_handover_record("handover.sheepvm", &record, &folder, || {
            closed.set(closed.get() + 1);
            if mode == "before-substitution" {
                fs::rename(&folder, root.join("original-export")).unwrap();
                fs::create_dir(&folder).unwrap();
                fs::write(folder.join("retained.bin"), b"foreign replacement").unwrap();
            }
            if mode == "before-mutation" {
                fs::write(folder.join("retained.bin"), b"foreign in-place edit").unwrap();
            }
            if mode == "before-close-uncertain" {
                return Err("actual close callback uncertainty".into());
            }
            Ok(())
        })
    };
    assert!(result.is_err());
    crate::vm::test_manifest_stage_error(None);
    let current = crate::vm::get_profile("handover.sheepvm").unwrap();
    assert_eq!(fs::read(&image).unwrap(), bytes);
    assert_eq!(closed.get(), if retained || visible { 0 } else { 1 });
    let substituted = mode == "before-substitution" || mode == "before-mutation";
    assert_eq!(
        folder.exists(),
        retained || visible || substituted || mode == "before-close-uncertain"
    );
    assert_eq!(
        sidecar.exists(),
        retained || visible || substituted || mode == "before-close-uncertain"
    );
    if substituted {
        assert_eq!(
            fs::read(folder.join("retained.bin")).unwrap(),
            if mode == "before-substitution" {
                b"foreign replacement".as_slice()
            } else {
                b"foreign in-place edit".as_slice()
            }
        );
    }
    if retained {
        assert_eq!(
            current.writable_volumes[0].retained_handover_dir.is_some(),
            visible
        );
        assert_eq!(record.retained_handover_dir.is_some(), visible);
    } else {
        assert_eq!(current.writable_volumes[0].handover_dir.is_some(), visible);
    }
    if retained || visible {
        assert_eq!(fs::read(folder.join("retained.bin")).unwrap(), bytes);
    }
    assert!(crate::vm::lock_storage("handover.sheepvm").is_err());
    let pending: serde_json::Value =
        serde_json::from_slice(&fs::read(root.join(crate::manifest_store::PENDING_NAME)).unwrap())
            .unwrap();
    crate::vm::settle_manifest_publication(pending["nonce"].as_str().unwrap()).unwrap();
    assert!(crate::vm::lock_storage("handover.sheepvm").is_ok());
    if visible {
        assert_eq!(fs::read(folder.join("retained.bin")).unwrap(), bytes);
    }
}

#[test]
fn background_publications_warn_and_stopped_prefs_respect_custody() {
    for mode in [
        "callback-before",
        "callback-visible",
        "prefs-library",
        "prefs-policy",
        "prefs-busy",
        "fullstate-regular",
        "fullstate-dangling",
    ] {
        let root = std::env::temp_dir().join(format!(
            "ns-callback-policy-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        fs::create_dir(&root).unwrap();
        let result = std::process::Command::new(std::env::current_exe().unwrap())
            .args([
                "--ignored",
                "--exact",
                "main_tests::background_and_prefs_child",
                "--nocapture",
            ])
            .env("NS_TEST_CALLBACK_ROOT", &root)
            .env("NS_TEST_CALLBACK_MODE", mode)
            .output()
            .unwrap();
        assert!(
            result.status.success(),
            "{mode}: {} {}",
            String::from_utf8_lossy(&result.stdout),
            String::from_utf8_lossy(&result.stderr)
        );
        fs::remove_dir_all(root).unwrap();
    }
}
#[test]
#[ignore = "isolated real background writer and stopped prefs consumer"]
fn background_and_prefs_child() {
    let root = std::path::PathBuf::from(std::env::var_os("NS_TEST_CALLBACK_ROOT").unwrap());
    let mode = std::env::var("NS_TEST_CALLBACK_MODE").unwrap();
    crate::vm::set_acceptance_vm_library(root.clone()).unwrap();
    let id = "callback.sheepvm";
    let bundle = root.join(id);
    fs::create_dir(&bundle).unwrap();
    let prefs_path = bundle.join("prefs");
    fs::write(&prefs_path, b"extfs original-host-path\n").unwrap();
    let prefs = fs::read(&prefs_path).unwrap();
    let profile = profile_from_json(serde_json::json!({"id": id, "name": "callback"}));
    fs::write(
        root.join("vms.json"),
        serde_json::to_vec(&vec![profile]).unwrap(),
    )
    .unwrap();
    let original = fs::read(root.join("vms.json")).unwrap();
    if mode.starts_with("fullstate-") {
        let marker = bundle.join(crate::nvram_ownership::FULL_STATE_MARKER);
        if mode == "fullstate-dangling" {
            std::os::unix::fs::symlink("missing-full-state-record", &marker).unwrap();
        } else {
            fs::write(&marker, b"partial complete-set transition").unwrap();
        }
        use std::os::unix::fs::MetadataExt;
        let marker_before = fs::symlink_metadata(&marker).unwrap();
        let host = root.join("host");
        fs::create_dir(&host).unwrap();
        let before = fs::metadata(&host).unwrap();
        assert!(crate::vm::lock_storage(id).is_err());
        assert!(crate::vm::update_os_version(id, "must refuse").is_err());
        assert!(crate::vm::rename_profile(id, "must refuse").is_err());
        assert!(crate::vm::migrate_library_manifest_format().is_err());
        assert!(crate::vm::migrate_profile_policies(id).is_err());
        assert!(crate::vm::duplicate_profile(id, "must refuse").is_err());
        assert!(crate::vm::delete_profile(id).is_err());
        assert!(super::set_shared_folder_impl(id, Some(&host)).is_err());
        let lease = crate::nvram_ownership::TransitionLease::acquire(&bundle).unwrap();
        assert!(lease
            .begin_new_device(&bundle, crate::nvram_ownership::CONTEXT_DIGEST)
            .is_err());
        drop(lease);
        assert!(!bundle.join(crate::nvram_ownership::STATE_DIR).exists());
        let after = fs::metadata(&host).unwrap();
        assert_eq!(
            (before.mtime(), before.mtime_nsec()),
            (after.mtime(), after.mtime_nsec())
        );
        assert_eq!(fs::read_dir(&host).unwrap().count(), 0);
        assert_eq!(fs::read(root.join("vms.json")).unwrap(), original);
        assert_eq!(fs::read(&prefs_path).unwrap(), prefs);
        let marker_after = fs::symlink_metadata(&marker).unwrap();
        assert_eq!(
            (
                marker_before.dev(),
                marker_before.ino(),
                marker_before.mode(),
                marker_before.len(),
                marker_before.mtime(),
                marker_before.mtime_nsec()
            ),
            (
                marker_after.dev(),
                marker_after.ino(),
                marker_after.mode(),
                marker_after.len(),
                marker_after.mtime(),
                marker_after.mtime_nsec()
            )
        );
        fs::remove_file(&marker).unwrap();
        crate::vm::rename_profile(id, "positive after settlement").unwrap();
        assert_eq!(
            crate::vm::get_profile(id).unwrap().name,
            "positive after settlement"
        );
        return;
    }
    if mode.starts_with("callback-") {
        let inspector =
            std::sync::Arc::new(std::sync::Mutex::new(std::collections::HashMap::new()));
        let log_path = root.join("callback.log");
        let mut log = fs::File::create(&log_path).unwrap();
        let visible = mode == "callback-visible";
        crate::vm::test_manifest_stage_error(Some(if visible {
            crate::manifest_store::CommitStage::DirectorySync
        } else {
            crate::manifest_store::CommitStage::BeforeRename
        }));
        assert!(super::record_background_manifest_result(
            id,
            "record OS version",
            crate::vm::update_os_version(id, "Mac OS synthetic"),
            &inspector,
            Some(&mut log)
        )
        .is_none());
        crate::vm::test_manifest_stage_error(None);
        assert!(
            super::record_background_manifest_result(
                id,
                "record boot time",
                crate::vm::update_last_booted(id),
                &inspector,
                Some(&mut log)
            )
            .is_none(),
            "pending publication must refuse the next actual callback"
        );
        let state = inspector.lock().unwrap();
        let state = &state[id];
        assert_eq!(state.signals.len(), 2);
        assert!(state.signals.iter().all(|w| w.kind == "WARN"
            && w.payload.contains("Library update")
            && w.payload.contains("failed")));
        assert_eq!(state.log_tail.len(), 2);
        assert_eq!(fs::read_to_string(log_path).unwrap().lines().count(), 2);
        let current = crate::vm::get_profile(id).unwrap();
        assert_eq!(
            current.os_version.as_deref(),
            if visible {
                Some("Mac OS synthetic")
            } else {
                None
            }
        );
        assert!(current.last_booted.is_none());
        assert_eq!(
            fs::read(root.join("vms.json")).unwrap() == original,
            !visible
        );
        assert!(crate::vm::lock_storage(id).is_err());
    } else {
        let host = root.join("host");
        fs::create_dir(&host).unwrap();
        let held = if mode == "prefs-busy" {
            Some(crate::vm::lock_storage(id).unwrap())
        } else {
            None
        };
        if mode == "prefs-library" {
            fs::write(
                root.join(crate::manifest_store::PENDING_NAME),
                b"partial library publication",
            )
            .unwrap();
        }
        if mode == "prefs-policy" {
            fs::write(
                bundle.join(".profile-migration.pending"),
                b"partial policy publication",
            )
            .unwrap();
        }
        use std::os::unix::fs::MetadataExt;
        let before = fs::metadata(&host).unwrap();
        assert!(super::set_shared_folder_impl(id, Some(&host)).is_err());
        let after = fs::metadata(&host).unwrap();
        assert_eq!(
            (before.mtime(), before.mtime_nsec()),
            (after.mtime(), after.mtime_nsec()),
            "no host write probe before custody"
        );
        assert_eq!(fs::read_dir(&host).unwrap().count(), 0);
        assert_eq!(fs::read(root.join("vms.json")).unwrap(), original);
        drop(held);
    }
    assert_eq!(fs::read(prefs_path).unwrap(), prefs);
}

#[test]
fn checkout_launcher_ethernet_pef_exists_for_tests() {
    let pef = crate::native_launcher::find_ethernet_pci_pef();
    assert!(pef.is_some(), "expected ethernet-pci.pef in checkout");
}

#[test]
fn legacy_iso_media_boot_preserves_wrapped_ata_and_cdrom_attachment() {
    let dir = std::env::temp_dir().join(format!("ss-legacy-iso-cd-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();
    let cmd = build_newworld_boot_command_with_transport(
        "/bin/SheepShaver",
        "/tmp/vm/logs/disposable-media.dsk",
        Some("/tmp/MacOS922.iso"),
        &dir,
        false,
        None,
        crate::vm::ConsoleTransport::Sdl3,
        "Mac OS 9.2.2 - Legacy ISO",
        None,
    )
    .unwrap();
    let envs: HashMap<String, Option<String>> = cmd
        .get_envs()
        .map(|(k, v)| {
            (
                k.to_string_lossy().into_owned(),
                v.map(|val| val.to_string_lossy().into_owned()),
            )
        })
        .collect();
    assert_eq!(
        envs.get("NS_M18_ATA_IMAGE").and_then(|v| v.as_deref()),
        Some("/tmp/vm/logs/disposable-media.dsk")
    );
    assert_eq!(
        envs.get("NS_M18_ATAPI_IMAGE").and_then(|v| v.as_deref()),
        Some("/tmp/MacOS922.iso")
    );
    assert_eq!(
        envs.get("NS_M18_ATAPI_DEVICE").and_then(|v| v.as_deref()),
        Some("1")
    );
    assert_eq!(
        envs.get("NS_M18_OFCI_BOOTPATH").and_then(|v| v.as_deref()),
        Some("/pci/mac-io/ata-3/ata-disk@0:6")
    );
    let _ = std::fs::remove_dir_all(&dir);
}

// ------------------------------------------------------------ writable volumes (#1012)

fn writable_volume_json(kind: &str, path: &str, extra: serde_json::Value) -> serde_json::Value {
    let mut value = serde_json::json!({
        "path": path,
        "kind": kind,
        "label": "Work Disk",
        "read_only": false,
        "attach_at_start": true,
        "bytes": 262144000u64
    });
    value
        .as_object_mut()
        .unwrap()
        .extend(extra.as_object().unwrap().clone());
    value
}

fn eligible_profile_from_json(extra: serde_json::Value) -> super::VmProfile {
    let mut value = serde_json::json!({"active_boot_partition": 6});
    value
        .as_object_mut()
        .unwrap()
        .extend(extra.as_object().unwrap().clone());
    profile_from_json(value)
}

fn apply_writable_volumes_env(
    id: &str,
    profile: &super::VmProfile,
    env: &mut HashMap<String, String>,
) {
    apply_writable_volumes_env_with_verifier(id, profile, None, env, |_| Ok(())).unwrap();
}

/// An eligible NewWorld Mac starts the backend empty when no Work volume is
/// present. Ineligible OldWorld and installer Macs contribute no `.Disk` env.
#[test]
fn an_eligible_mac_with_no_writable_volumes_arms_option_1a() {
    let profile = eligible_profile_from_json(serde_json::json!({}));
    let mut env = HashMap::new();
    apply_writable_volumes_env("test-vm", &profile, &mut env);
    assert_eq!(
        env.get("NS_M18_DISK_CLASSIC").map(String::as_str),
        Some("1")
    );
    assert!(!env.contains_key("NS_M18_DISK_CLASSIC_IMAGE"));
}

#[test]
fn first_supported_import_boot_arms_only_the_empty_driver() {
    let import = serde_json::json!({
        "source_path": "/tmp/source.dsk",
        "source_sha256": "test-hash",
        "logical_bytes": 2147483648u64,
        "allocated_bytes": 2147483648u64,
        "copy_method": "clone",
        "volume": "Mac OS",
        "imported_at": "test"
    });
    for (role, has_import, target, rom, should_arm) in [
        ("target-pending", true, "macos922", Some("v02.28"), true),
        ("target-pending", false, "macos922", Some("v02.28"), false),
        ("installer", true, "macos922", Some("v02.28"), false),
        ("target-pending", true, "macos921", Some("v02.28"), false),
        ("target-pending", true, "macos922", Some("v02.27"), false),
        ("target-pending", true, "macos922", None, false),
    ] {
        let profile = profile_from_json(serde_json::json!({
            "machine_target": "newworld",
            "storage_topology": "native-separate-v1",
            "newworld_boot_role": role,
            "os_target": target,
            "system_disk": "/tmp/test.sheepvm/system.dsk",
            "system_disk_import": has_import.then(|| import.clone()),
            "writable_volumes": [writable_volume_json(
                "work-disk", "/tmp/test.sheepvm/volumes/work.dsk", serde_json::json!({})
            )],
        }));
        assert!(super::vm::writable_volumes_reason(&profile).is_some());
        let mut env = HashMap::new();
        apply_writable_volumes_env_with_verifier("test-vm", &profile, rom, &mut env, |_| {
            panic!("an unconfirmed Mac must not present persisted writable media")
        })
        .unwrap();
        assert_eq!(
            env.get("NS_M18_DISK_CLASSIC").map(String::as_str),
            should_arm.then_some("1"),
            "role={role}, import={has_import}, target={target}, rom={rom:?}"
        );
        assert!(!env.contains_key("NS_M18_DISK_CLASSIC_IMAGE"));
    }
}

#[test]
fn an_ineligible_mac_contributes_no_disk_environment() {
    for extra in [
        serde_json::json!({"machine_target": "oldworld", "disk_paths": ["/tmp/86.dsk"]}),
        serde_json::json!({
            "machine_target": "newworld",
            "storage_topology": "native-separate-v1",
            "newworld_boot_role": "installer",
            "disk_paths": ["/tmp/system.dsk"],
        }),
    ] {
        let profile = profile_from_json(extra);
        let mut env = HashMap::new();
        apply_writable_volumes_env("test-vm", &profile, &mut env);
        assert!(env.is_empty(), "{:?}", env);
    }
}

#[test]
fn a_work_disk_rides_in_on_the_launch_env_alongside_option_1a() {
    let profile = eligible_profile_from_json(serde_json::json!({
        "writable_volumes": [writable_volume_json(
            "work-disk", "/tmp/test.sheepvm/volumes/work.dsk", serde_json::json!({}))]
    }));
    let mut env = HashMap::new();
    apply_writable_volumes_env("test-vm", &profile, &mut env);
    assert_eq!(
        env.get("NS_M18_DISK_CLASSIC_IMAGE").map(String::as_str),
        Some("/tmp/test.sheepvm/volumes/work.dsk"),
    );
    assert_eq!(
        env.get("NS_M18_DISK_CLASSIC").map(String::as_str),
        Some("1"),
        "{:?}",
        env
    );
    assert!(!env.contains_key("NS_M18_DISK_CLASSIC_RO"));
}

#[test]
fn the_work_disk_gets_the_launch_slot_ahead_of_a_library_title() {
    let profile = eligible_profile_from_json(serde_json::json!({
        "writable_volumes": [
            writable_volume_json("library", "/tmp/test.sheepvm/volumes/marathon.dsk",
                                 serde_json::json!({"label": "Marathon"})),
            writable_volume_json("work-disk", "/tmp/test.sheepvm/volumes/work.dsk",
                                 serde_json::json!({})),
        ]
    }));
    let mut env = HashMap::new();
    apply_writable_volumes_env("test-vm", &profile, &mut env);
    assert_eq!(
        env.get("NS_M18_DISK_CLASSIC_IMAGE").map(String::as_str),
        Some("/tmp/test.sheepvm/volumes/work.dsk"),
        "the disk the user expects to always be there takes the launch slot",
    );
}

#[test]
fn a_read_only_title_is_presented_write_protected() {
    let profile = eligible_profile_from_json(serde_json::json!({
        "writable_volumes": [writable_volume_json(
            "library", "/tmp/test.sheepvm/volumes/pristine.dsk",
            serde_json::json!({"read_only": true, "label": "Pristine"}))]
    }));
    let mut env = HashMap::new();
    apply_writable_volumes_env("test-vm", &profile, &mut env);
    assert_eq!(
        env.get("NS_M18_DISK_CLASSIC_RO").map(String::as_str),
        Some("1")
    );
}

/// A disk is on ONE machine or the other. While handed over to the host it must not
/// be presented to the guest at launch, or the boot would hand Mac OS a volume the
/// user is editing on this computer.
#[test]
fn a_handed_over_volume_is_not_presented_at_launch() {
    let profile = eligible_profile_from_json(serde_json::json!({
        "writable_volumes": [writable_volume_json(
            "work-disk", "/tmp/test.sheepvm/volumes/work.dsk",
            serde_json::json!({"attach_at_start": false, "handover_dir": "/tmp/handover"}))]
    }));
    let mut env = HashMap::new();
    apply_writable_volumes_env("test-vm", &profile, &mut env);
    // No image, because the disk is on the host. The flag IS set explicitly here, and
    // only here: it is the emulator's opt-in for installing the driver with no volume,
    // without which a mid-session "Put Back" would have no driver to put the disk into.
    assert_eq!(
        env.get("NS_M18_DISK_CLASSIC").map(String::as_str),
        Some("1")
    );
    assert!(!env.contains_key("NS_M18_DISK_CLASSIC_IMAGE"));
}

#[test]
fn an_explicit_env_override_still_wins_over_the_profile() {
    let profile = eligible_profile_from_json(serde_json::json!({
        "writable_volumes": [writable_volume_json(
            "work-disk", "/tmp/test.sheepvm/volumes/work.dsk", serde_json::json!({}))]
    }));
    let mut env = HashMap::new();
    env.insert("NS_M18_DISK_CLASSIC".to_string(), "0".to_string());
    env.insert(
        "NS_M18_DISK_CLASSIC_IMAGE".to_string(),
        "/elsewhere.img".to_string(),
    );
    apply_writable_volumes_env("test-vm", &profile, &mut env);
    assert_eq!(
        env.get("NS_M18_DISK_CLASSIC").map(String::as_str),
        Some("0")
    );
    assert_eq!(
        env.get("NS_M18_DISK_CLASSIC_IMAGE").map(String::as_str),
        Some("/elsewhere.img"),
    );
}

#[test]
fn tampered_persisted_images_fail_launch_without_publishing_an_attach() {
    let root = std::env::temp_dir().join(format!(
        "siliconsheep-launch-tamper-{}-{}",
        std::process::id(),
        std::thread::current().name().unwrap_or("test")
    ));
    fs::create_dir_all(&root).unwrap();

    for kind in ["work-disk", "library"] {
        let image = root.join(format!("{kind}.dsk"));
        fs::write(&image, b"persisted record changed after admission").unwrap();
        let profile = eligible_profile_from_json(serde_json::json!({
            "writable_volumes": [writable_volume_json(
                kind, image.to_str().unwrap(),
                serde_json::json!({"read_only": kind == "library"}))]
        }));
        let mut env = HashMap::new();
        let error = super::apply_writable_volumes_env("test-vm", &profile, None, &mut env)
            .expect_err("tampered persisted image must fail the launch boundary");
        assert!(error.contains("nothing was attached"), "{error}");
        assert!(
            !env.contains_key("NS_M18_DISK_CLASSIC_IMAGE")
                && !env.contains_key("NS_M18_DISK_CLASSIC_RO")
                && !env.contains_key("NS_M18_DISK_CLASSIC"),
            "{kind} failure published a guest attach environment: {env:?}"
        );
    }

    fs::remove_dir_all(root).unwrap();
}

#[test]
fn selected_persisted_image_is_verified_before_launch_publication() {
    let image = "/tmp/test.sheepvm/volumes/work.dsk";
    let profile = eligible_profile_from_json(serde_json::json!({
        "writable_volumes": [writable_volume_json(
            "work-disk", image, serde_json::json!({}))]
    }));
    let mut env = HashMap::new();
    let mut verified = None;
    apply_writable_volumes_env_with_verifier("test-vm", &profile, None, &mut env, |selected| {
        verified = Some(selected.to_path_buf());
        Ok(())
    })
    .unwrap();
    assert_eq!(verified.as_deref(), Some(Path::new(image)));
    assert_eq!(
        env.get("NS_M18_DISK_CLASSIC_IMAGE").map(String::as_str),
        Some(image)
    );
}

#[test]
fn session_only_volumes_never_ride_launch_env_and_refuse_host_handover() {
    let profile = eligible_profile_from_json(serde_json::json!({
        "writable_volumes": [writable_volume_json(
            "local", "/tmp/test.sheepvm/volumes/sess.dsk",
            serde_json::json!({"attach_at_start": true, "session_only": true}))]
    }));
    let mut env = HashMap::new();
    apply_writable_volumes_env("test-vm", &profile, &mut env);
    assert_eq!(
        env.get("NS_M18_DISK_CLASSIC").map(String::as_str),
        Some("1")
    );
    assert!(!env.contains_key("NS_M18_DISK_CLASSIC_IMAGE"));

    // Direct guard parity for hand_over_volume: session_only disks must be rejected.
    let root = std::env::temp_dir().join(format!("ns-session-handover-{}", std::process::id()));
    let _ = fs::remove_dir_all(&root);
    let vm_dir = root.join("sess.sheepvm");
    fs::create_dir_all(&vm_dir).unwrap();
    let mut sess_profile = profile_from_json(serde_json::json!({
        "id": "sess.sheepvm",
        "disk_paths": [vm_dir.join("system.dsk").to_string_lossy()],
        "active_boot_partition": 6,
        "writable_volumes": [writable_volume_json(
            "local", vm_dir.join("volumes/sess.dsk").to_string_lossy().as_ref(),
            serde_json::json!({"attach_at_start": false, "session_only": true}))]
    }));
    sess_profile.disk_paths = vec![vm_dir.join("system.dsk").to_string_lossy().into_owned()];
    fs::write(vm_dir.join("system.dsk"), b"sys").unwrap();
    fs::write(vm_dir.join("prefs"), "vncserver false\n").unwrap();
    fs::write(
        root.join("vms.json"),
        serde_json::to_vec(&vec![sess_profile]).unwrap(),
    )
    .unwrap();
    let mut guard_result: Result<(), String> = Ok(());
    crate::vm::test_with_library_root(&root, || {
        let prof = crate::vm::get_profile("sess.sheepvm").unwrap();
        let rec = crate::vm::find_writable_volume(
            &prof,
            vm_dir.join("volumes/sess.dsk").to_str().unwrap(),
        )
        .unwrap();
        assert!(rec.session_only);
        guard_result = super::ensure_volume_handover_allowed(&rec);
    });
    assert!(guard_result.unwrap_err().contains("session only"));
    let _ = fs::remove_dir_all(&root);
}

/// The host tools this feature needs at RUNTIME, and the promise that a missing one
/// produces an install instruction rather than a silent no-op.
///
/// hdiutil is a macOS host capability checked directly without a bundled wrapper.
/// #1003 shipped a feature that was dead in the packaged app because a dependency was
/// never checked anywhere; this is the equivalent check for a dependency that cannot
/// be bundled at all.
#[test]
fn every_host_tool_this_feature_needs_is_declared_and_explains_itself() {
    use crate::volumes::HOST_HFS_TOOLS;
    assert_eq!(HOST_HFS_TOOLS, &["hdiutil"],);
    for tool in HOST_HFS_TOOLS {
        let found = crate::vm::find_host_tool(tool);
        if found.is_none() {
            eprintln!("note: {} is not installed on this host", tool);
        }
    }
}

#[test]
fn memory_save_repairs_ambiguous_repeated_prefs() {
    use crate::{prefs, ram_policy};
    let mut pf = prefs::PrefsFile::parse("ramsize 256M\nramsize 128M\n");
    assert!(ram_policy::prefs_bytes(&pf).is_err());
    apply_vm_setting_policy(&mut pf, "newworld", "ramsize", "512M");
    let reparsed = prefs::PrefsFile::parse(&pf.serialize());
    assert_eq!(
        ram_policy::prefs_bytes(&reparsed),
        Ok(512 * ram_policy::MIB)
    );
    assert_eq!(reparsed.get_all("ramsize").len(), 1);
}

pub(super) fn profile_from_json(extra: serde_json::Value) -> crate::vm::VmProfile {
    let mut value = serde_json::json!({
        "id": "test.sheepvm",
        "name": "Test",
        "rom_path": "@asset:rom-newworld@",
        "ram_mb": 256,
        "disk_paths": ["/tmp/test.sheepvm/combined.dsk"],
        "cd_path": "",
        "screen": "win/640/480",
        "machine_target": "newworld",
        "ati_graphics": false,
        "graphics_policy_version": 1
    });
    value
        .as_object_mut()
        .unwrap()
        .extend(extra.as_object().unwrap().clone());
    serde_json::from_value(value).unwrap()
}

#[test]
fn hosted_opengl_explains_how_to_recover_from_a_rom_override() {
    let mut profile = profile_from_json(serde_json::json!({ "rom_override": "/tmp/custom.rom" }));
    let requirement = super::hosted_opengl_rom_requirement(&profile).unwrap();
    assert!(requirement.contains("Use Boot Media ROM"));
    assert!(super::verify_hosted_opengl_setting(&profile, None, true)
        .unwrap_err()
        .contains(requirement));

    profile.rom_override = None;
    assert!(super::hosted_opengl_rom_requirement(&profile).is_none());
    assert!(super::verify_hosted_opengl_setting(&profile, None, true)
        .unwrap_err()
        .contains("v02.28"));
}

#[test]
fn hosted_opengl_defaults_off_and_scrubs_unowned_launch_flag() {
    let mut profile = profile_from_json(serde_json::json!({}));
    assert!(!profile.hosted_opengl);
    let mut env = std::collections::HashMap::from([(super::HOSTED_OPENGL_ENV.into(), "1".into())]);
    super::apply_hosted_opengl_env(&profile, None, &mut env).unwrap();
    assert!(!env.contains_key(super::HOSTED_OPENGL_ENV));
    profile.hosted_opengl = true;
    assert!(super::apply_hosted_opengl_env(&profile, None, &mut env).is_err());

    let is_apple_silicon = cfg!(all(target_os = "macos", target_arch = "aarch64"));
    let standard_installed = profile_from_json(serde_json::json!({
        "storage_topology": "native-separate-v1",
        "newworld_boot_role": "installed",
        "os_target": "macos922",
        "ati_graphics": false,
        "r100_graphics": false,
    }));
    assert!(super::require_hosted_opengl_profile_for_host(&standard_installed, true).is_ok());
    assert!(super::require_hosted_opengl_profile_for_host(&standard_installed, false).is_err());
    assert_eq!(
        super::require_hosted_opengl_profile(&standard_installed).is_ok(),
        is_apple_silicon
    );

    // Phase 4 admits SheepStation Display alongside Standard Display while keeping
    // Hosted OpenGL off by default and excluding ATI Rage 128 Pro, R100, and non-Coherent/non-9.2.2 Macs.
    let sheepstation_installed = profile_from_json(serde_json::json!({
        "storage_topology": "native-separate-v1",
        "newworld_boot_role": "installed",
        "os_target": "macos922",
        "ati_graphics": false,
        "r100_graphics": false,
        "graphics_adapter": "sheepstation",
    }));
    assert!(!sheepstation_installed.hosted_opengl);
    assert!(super::require_hosted_opengl_profile_for_host(&sheepstation_installed, true).is_ok());
    assert!(super::require_hosted_opengl_profile_for_host(&sheepstation_installed, false).is_err());
    assert_eq!(
        super::require_hosted_opengl_profile(&sheepstation_installed).is_ok(),
        is_apple_silicon
    );

    let mut ss_env = std::collections::HashMap::new();
    super::apply_newworld_graphics_env(
        crate::vm::resolve_graphics_adapter(&sheepstation_installed).unwrap(),
        false,
        &mut ss_env,
    )
    .unwrap();
    ss_env.insert(super::HOSTED_OPENGL_ENV.into(), "1".into());
    let ss_cmd = super::build_newworld_persistent_boot_command_with_transport(
        "SheepShaver",
        "/tmp/system.dsk",
        None,
        6,
        std::path::Path::new("/tmp/Mac.sheepvm"),
        false,
        Some(&ss_env),
        super::vm::ConsoleTransport::Sdl3,
        "SheepStation GL Mac",
        None,
    )
    .unwrap();
    let ss_envs: HashMap<_, _> = ss_cmd
        .get_envs()
        .filter_map(|(k, v)| {
            v.map(|val| {
                (
                    k.to_string_lossy().into_owned(),
                    val.to_string_lossy().into_owned(),
                )
            })
        })
        .collect();
    assert_eq!(ss_envs.get("NS_SHEEPSTATION_DISPLAY").map(String::as_str), Some("1"));
    assert_eq!(ss_envs.get("NS_OPENGL_SPIKE").map(String::as_str), Some("1"));
    assert_eq!(ss_envs.get("NS_M18_DEV_ATI").map(String::as_str), Some("0"));
    assert_eq!(ss_envs.get("NS_M18_ATI_APERTURES").map(String::as_str), Some("0"));

    for ineligible in [
        serde_json::json!({
            "storage_topology": "native-separate-v1",
            "newworld_boot_role": "installed",
            "os_target": "macos922",
            "ati_graphics": true,
        }),
        serde_json::json!({
            "storage_topology": "native-separate-v1",
            "newworld_boot_role": "installed",
            "os_target": "macos922",
            "ati_graphics": false,
            "r100_graphics": true,
        }),
        serde_json::json!({
            "storage_topology": "native-separate-v1",
            "newworld_boot_role": "installer",
            "os_target": "macos922",
            "ati_graphics": false,
            "graphics_adapter": "sheepstation",
        }),
        serde_json::json!({
            "storage_topology": "native-separate-v1",
            "newworld_boot_role": "installed",
            "os_target": "macos922",
            "system_architecture": "newclassic",
            "ati_graphics": false,
            "graphics_adapter": "sheepstation",
        }),
        serde_json::json!({
            "storage_topology": "native-separate-v1",
            "newworld_boot_role": "installed",
            "os_target": "macos921",
            "ati_graphics": false,
            "graphics_adapter": "sheepstation",
        }),
    ] {
        let candidate = profile_from_json(ineligible);
        assert!(super::require_hosted_opengl_profile_for_host(&candidate, true).is_err());
        assert!(super::require_hosted_opengl_profile(&candidate).is_err());
    }
}

#[test]
#[ignore = "requires the private prepared and stock Quake startup disks"]
fn hosted_opengl_routes_the_prepared_fixture_through_the_managed_launcher() {
    let prepared = std::env::var("SS_OPENGL_PREPARED_FIXTURE").unwrap();
    let stock = std::env::var("SS_OPENGL_STOCK_FIXTURE").unwrap();
    let partition: u32 = std::env::var("SS_OPENGL_FIXTURE_PARTITION")
        .unwrap()
        .parse()
        .unwrap();
    let mut profile = profile_from_json(serde_json::json!({
        "disk_paths": [prepared],
        "installed_partition": partition,
        "active_boot_partition": partition,
        "ati_graphics": false,
        "hosted_opengl": true
    }));
    let prepared = &profile.disk_paths[0];
    let binding = super::resolve_media_rom_partition(prepared, Some(partition)).unwrap();
    assert!(super::verify_hosted_opengl_setting(&profile, Some(&binding), true).is_ok());
    assert!(
        super::verify_hosted_opengl_setting(&profile, Some(&binding), false)
            .unwrap_err()
            .contains("Restore Apple OpenGL")
    );
    let mut env = std::collections::HashMap::new();
    super::apply_newworld_graphics_env(
        crate::vm::resolve_graphics_adapter(&profile).unwrap(),
        false,
        &mut env,
    )
    .unwrap();
    super::apply_hosted_opengl_env(&profile, Some(&binding), &mut env).unwrap();
    let cmd = super::build_newworld_persistent_boot_command_with_transport(
        "SheepShaver",
        prepared,
        None,
        partition,
        std::path::Path::new("/tmp/Mac.sheepvm"),
        false,
        Some(&env),
        super::vm::ConsoleTransport::Sdl3,
        "Test Mac",
        None,
    )
    .unwrap();
    let envs: HashMap<_, _> = cmd
        .get_envs()
        .filter_map(|(k, v)| {
            v.map(|val| {
                (
                    k.to_string_lossy().into_owned(),
                    val.to_string_lossy().into_owned(),
                )
            })
        })
        .collect();
    assert_eq!(envs.get("NS_OPENGL_SPIKE").map(String::as_str), Some("1"));
    assert_eq!(envs.get("NS_M18_DEV_ATI").map(String::as_str), Some("0"));
    assert_eq!(envs.get("NS_M18_ATI_APERTURES").map(String::as_str), Some("0"));

    let mut ss_profile = profile.clone();
    ss_profile.graphics_adapter = Some("sheepstation".into());
    let mut ss_env = std::collections::HashMap::new();
    super::apply_newworld_graphics_env(
        crate::vm::resolve_graphics_adapter(&ss_profile).unwrap(),
        false,
        &mut ss_env,
    )
    .unwrap();
    super::apply_hosted_opengl_env(&ss_profile, Some(&binding), &mut ss_env).unwrap();
    let ss_cmd = super::build_newworld_persistent_boot_command_with_transport(
        "SheepShaver",
        prepared,
        None,
        partition,
        std::path::Path::new("/tmp/Mac.sheepvm"),
        false,
        Some(&ss_env),
        super::vm::ConsoleTransport::Sdl3,
        "Test Mac",
        None,
    )
    .unwrap();
    let ss_envs: HashMap<_, _> = ss_cmd
        .get_envs()
        .filter_map(|(k, v)| {
            v.map(|val| {
                (
                    k.to_string_lossy().into_owned(),
                    val.to_string_lossy().into_owned(),
                )
            })
        })
        .collect();
    assert_eq!(ss_envs.get("NS_SHEEPSTATION_DISPLAY").map(String::as_str), Some("1"));
    assert_eq!(ss_envs.get("NS_OPENGL_SPIKE").map(String::as_str), Some("1"));
    assert_eq!(ss_envs.get("NS_M18_DEV_ATI").map(String::as_str), Some("0"));

    let mut ati_profile = profile.clone();
    ati_profile.ati_graphics = true;
    let mut ati_env = std::collections::HashMap::new();
    assert!(
        super::apply_hosted_opengl_env(&ati_profile, Some(&binding), &mut ati_env)
            .unwrap_err()
            .contains("Standard Display or SheepStation Display")
    );

    let mut r100_profile = profile.clone();
    r100_profile.r100_graphics = true;
    let mut r100_env = std::collections::HashMap::new();
    assert!(
        super::apply_hosted_opengl_env(&r100_profile, Some(&binding), &mut r100_env)
            .unwrap_err()
            .contains("Standard Display or SheepStation Display")
    );

    env.insert("NS_RESTORE_SNAPSHOT".into(), "/tmp/snapshot".into());
    assert!(
        super::apply_hosted_opengl_env(&profile, Some(&binding), &mut env)
            .unwrap_err()
            .contains("saved session")
    );
    env.remove("NS_RESTORE_SNAPSHOT");
    let stock_binding = super::resolve_media_rom_partition(&stock, Some(partition)).unwrap();
    profile.disk_paths[0] = stock;
    assert!(super::verify_hosted_opengl_setting(&profile, Some(&stock_binding), false).is_ok());
    assert!(
        super::apply_hosted_opengl_env(&profile, Some(&stock_binding), &mut env)
            .unwrap_err()
            .contains("does not match the SheepRazor 0.2.2 release")
    );
    assert!(!env.contains_key(super::HOSTED_OPENGL_ENV));

    ss_profile.disk_paths[0] = profile.disk_paths[0].clone();
    assert!(super::verify_hosted_opengl_setting(&ss_profile, Some(&stock_binding), false).is_ok());
    assert!(
        super::apply_hosted_opengl_env(&ss_profile, Some(&stock_binding), &mut ss_env)
            .unwrap_err()
            .contains("does not match the SheepRazor 0.2.2 release")
    );

    if let Ok(staged) = std::env::var("SS_OPENGL_STAGED_FIXTURE") {
        let staged_binding = super::resolve_media_rom_partition(&staged, Some(partition)).unwrap();
        ss_profile.disk_paths[0] = staged;
        assert!(
            super::verify_hosted_opengl_setting(&ss_profile, Some(&staged_binding), false).is_ok()
        );
        assert!(
            super::apply_hosted_opengl_env(&ss_profile, Some(&staged_binding), &mut ss_env)
                .unwrap_err()
                .contains("Install Hosted OpenGL")
        );
    }

    if let Ok(damaged) = std::env::var("SS_OPENGL_DAMAGED_FIXTURE") {
        let damaged_binding =
            super::resolve_media_rom_partition(&damaged, Some(partition)).unwrap();
        ss_profile.disk_paths[0] = damaged;
        assert!(
            super::verify_hosted_opengl_setting(&ss_profile, Some(&damaged_binding), true)
                .unwrap_err()
                .contains("incomplete or unrecognized forks")
        );
        assert!(
            super::verify_hosted_opengl_setting(&ss_profile, Some(&damaged_binding), false)
                .unwrap_err()
                .contains("incomplete or unrecognized forks")
        );
    }
}

#[test]
fn guest_updates_prepare_before_finder_but_insert_only_on_confirmed_run() {
    let mut profile = profile_from_json(serde_json::json!({
        "storage_topology": "native-separate-v1", "newworld_boot_role": "target-pending"
    }));
    let prefs = crate::prefs::PrefsFile::parse("extfs false\n");
    assert!(super::prepare_guest_inbox(&profile, &prefs));
    assert!(!super::first_disc_allowed(&profile, 1, 1));
    assert!(!super::prepare_guest_inbox(
        &profile,
        &crate::prefs::PrefsFile::parse("extfs /tmp/shared\n")
    ));
    profile.os_target = Some("macos921".into());
    assert!(!super::prepare_guest_inbox(&profile, &prefs));
    profile.os_target = Some("macos922".into());
    for role in ["installer", "target-failed"] {
        profile.newworld_boot_role = Some(role.into());
        assert!(!super::prepare_guest_inbox(&profile, &prefs));
    }
    profile.newworld_boot_role = Some("installed".into());
    assert!(super::prepare_guest_inbox(&profile, &prefs));
    assert!(super::first_disc_allowed(&profile, 1, 1));
    assert!(!super::first_disc_allowed(&profile, 1, 2));
    profile.guest_tools_prompt_dismissed = true;
    assert!(!super::first_disc_allowed(&profile, 1, 1));
}

#[test]
fn optical_insert_refuses_startup_reads_and_allows_a_quiet_retry() {
    use super::{live_optical_preflight as check, optical_system_reads as reads};
    for stats in [
        "",
        "system_reads=1 ready=false",
        "not_ready=true system_reads=1",
        "ready=true",
        "ready=true system_reads=unknown",
    ] {
        assert!(reads(stats).is_err());
    }
    let first = reads("blocks=7 system_reads=88920 ready=true cpu_pct=94").unwrap();
    let later = reads("system_reads=99208 optical_reads=0 ready=true").unwrap();
    let mut samples = [first, later].into_iter();
    assert!(check(None, || Ok(samples.next().unwrap()), || Ok(()))
        .unwrap_err()
        .contains("insert the disc again"));
    assert!(check(None, || Ok(later), || Ok(())).is_ok());
}

#[test]
fn optical_first_start_rechecks_only_advancing_reads_on_the_original_run() {
    use super::live_optical_preflight as check;
    use std::sync::atomic::{AtomicU64, Ordering};
    let run = AtomicU64::new(7);
    let startup = Some(super::OpticalGuard::Startup(&run, 7));
    for (samples, ok) in [
        (vec![1, 1], true),
        (vec![1, 2, 2], true),
        (vec![1, 2, 3, 3], true),
        (vec![1, 2, 3, 4], false),
        (vec![2, 0], false),
    ] {
        let mut values = samples.into_iter();
        assert_eq!(
            check(startup, || Ok(values.next().unwrap()), || Ok(())).is_ok(),
            ok
        );
        assert!(values.next().is_none());
    }
    assert_eq!(
        check(startup, || Ok(1), || Err("bad image".into())).unwrap_err(),
        "bad image"
    );
    assert_eq!(
        check(startup, || Err("offline".into()), || panic!()).unwrap_err(),
        "offline"
    );
    assert!(check(
        startup,
        || Ok(1),
        || {
            run.store(8, Ordering::Release);
            Ok(())
        }
    )
    .is_err());
}

#[test]
fn optical_private_rechecks_authorization_after_the_final_read_without_retry() {
    use super::{live_optical_preflight as check, OpticalGuard};
    use std::cell::Cell;
    let calls = Cell::new(0);
    let authorize = || {
        assert_eq!(calls.get(), 2);
        Err("Guest session changed.".to_string())
    };
    let guard = Some(OpticalGuard::Private(&authorize));
    assert_eq!(
        check(
            guard,
            || {
                calls.set(calls.get() + 1);
                Ok(0)
            },
            || Ok(())
        )
        .unwrap_err(),
        "Guest session changed."
    );
    let mut busy = [1, 2].into_iter();
    assert!(check(guard, || Ok(busy.next().unwrap()), || Ok(()))
        .unwrap_err()
        .contains("insert the disc again"));
    assert!(check(Some(OpticalGuard::Private(&|| Ok(()))), || Ok(0), || Ok(())).is_ok());
}

#[test]
fn manual_ejection_belongs_to_the_selected_disc_and_session() {
    use super::check_eject_selection as check;
    assert!(check("a", None, Some("a"), None).is_ok());
    assert!(check("a", Some(7), Some("a"), Some(7)).is_ok());
    assert!(check("a", Some(7), Some("b"), Some(7)).is_err());
    assert!(check("a", Some(7), None, Some(7)).is_err());
    assert!(check("a", Some(7), Some("a"), Some(8)).is_err());
    assert!(check("a", Some(7), Some("a"), None).is_err());
    assert!(check("a", None, Some("a"), Some(8)).is_err());
}

#[test]
fn guest_tools_insert_refuses_a_stopped_mac_or_a_full_tray() {
    // #3757: Guest Tools goes in only while the Mac runs and only into an empty drive. A
    // disc at startup makes the ROM try to boot it, and the item never ejects on its own.
    let empty = profile_from_json(serde_json::json!({}));
    assert_eq!(
        super::guest_tools_insert_refusal(false, &empty).as_deref(),
        Some(super::GUEST_TOOLS_NOT_RUNNING)
    );
    assert_eq!(super::guest_tools_insert_refusal(true, &empty), None);
    let full = profile_from_json(serde_json::json!({"runtime_optical_media": "/tmp/other.iso"}));
    assert_eq!(
        super::guest_tools_insert_refusal(true, &full).as_deref(),
        Some(super::GUEST_TOOLS_TRAY_FULL)
    );
    assert_eq!(
        super::guest_tools_insert_refusal(false, &full).as_deref(),
        Some(super::GUEST_TOOLS_NOT_RUNNING)
    );
    let removable = profile_from_json(serde_json::json!({"exchange_disk": "/tmp/x.dsk"}));
    assert!(super::guest_tools_insert_refusal(true, &removable)
        .unwrap()
        .contains("removable disk"));
    assert_eq!(
        super::guest_tools_insert_refusal_for_run(true, true, &empty).as_deref(),
        Some(super::UNCLASSIC_GUEST_TOOLS_SLOT_BUSY)
    );
    assert_eq!(
        super::guest_tools_insert_refusal_for_run(false, true, &empty).as_deref(),
        Some(super::GUEST_TOOLS_NOT_RUNNING)
    );
    assert_eq!(
        super::guest_tools_insert_refusal_for_run(true, true, &full).as_deref(),
        Some(super::GUEST_TOOLS_TRAY_FULL)
    );
    assert!(
        super::guest_tools_insert_refusal_for_run(true, true, &removable)
            .unwrap()
            .contains("removable disk")
    );
    assert_eq!(
        super::guest_tools_insert_refusal_for_run(true, false, &empty),
        None
    );
    assert_eq!(
        super::guest_depot_insert_refusal(true, true),
        Some(super::UNCLASSIC_GUEST_SERVICES_SLOT_BUSY)
    );
    assert_eq!(super::guest_depot_insert_refusal(false, true), None);
    assert_eq!(super::guest_depot_insert_refusal(true, false), None);
    assert_eq!(super::guest_depot_insert_refusal(false, false), None);
    // A Guest Tools disc is recognised only inside the app's own folder (spawn_vm forgets it).
    crate::vm::test_without_library_override(|| {
        let disc =
            super::guest_tools_disc_dir().join("sheepstation-guest-tools-0123456789abcdef.img");
        assert!(super::is_guest_tools_disc(&disc));
        assert!(!super::is_guest_tools_disc(std::path::Path::new(
            "/tmp/sheepstation-guest-tools-0.img"
        )));
        assert!(!super::is_guest_tools_disc(
            &super::guest_tools_disc_dir().join("other.iso")
        ));
    });
    // The same sentences the UI shows before the click (src/shared/guest-tools.ts).
    let ts = include_str!("../../src/shared/guest-tools.ts");
    assert!(
        ts.contains(super::GUEST_TOOLS_NOT_RUNNING) && ts.contains(super::GUEST_TOOLS_TRAY_FULL)
    );
}

#[test]
fn guest_tools_mac_facts_follows_engine_automatic_marker() {
    let dir = std::env::temp_dir().join(format!("gt-auto-marker-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();

    let auto_on_bin = dir.join("engine-auto-on");
    let auto_off_bin = dir.join("engine-auto-off");
    let unbuilt_bin = dir.join("engine-unbuilt");
    std::fs::write(
            &auto_on_bin,
            b"NewSheep-Engine-Marker/1\0NewSheep-Engine-Capability/sheepssl/2\0NewSheep-Engine-SheepSSL-Auto/on\0",
        )
        .unwrap();
    std::fs::write(
            &auto_off_bin,
            b"NewSheep-Engine-Marker/1\0NewSheep-Engine-Capability/sheepssl/2\0NewSheep-Engine-SheepSSL-Auto/off\0",
        )
        .unwrap();
    std::fs::write(
        &unbuilt_bin,
        b"NewSheep-Engine-Marker/1\0NewSheep-Engine-SheepSSL-Auto/on\0",
    )
    .unwrap();

    let auto_on = crate::engine_identity::scan(&auto_on_bin).1;
    let auto_off = crate::engine_identity::scan(&auto_off_bin).1;
    let unbuilt = crate::engine_identity::scan(&unbuilt_bin).1;
    assert!(auto_on.automatic_on && !auto_off.automatic_on && unbuilt.contract.is_none());

    for auto_prefs in ["ether slirp\n", "ether slirp\nsheepssl auto\n"] {
        let pf = crate::prefs::PrefsFile::parse(auto_prefs);
        assert!(
            super::guest_tools_mac_facts_for(&pf, auto_on).sheepssl_on,
            "{auto_prefs:?}"
        );
        assert!(
            !super::guest_tools_mac_facts_for(&pf, auto_off).sheepssl_on,
            "{auto_prefs:?}"
        );
        assert!(
            !super::guest_tools_mac_facts_for(&pf, unbuilt).sheepssl_on,
            "{auto_prefs:?}"
        );
    }
    let explicit_on = crate::prefs::PrefsFile::parse("ether slirp\nsheepssl on\n");
    assert!(super::guest_tools_mac_facts_for(&explicit_on, auto_off).sheepssl_on);
    assert!(!super::guest_tools_mac_facts_for(&explicit_on, unbuilt).sheepssl_on);

    let explicit_off = crate::prefs::PrefsFile::parse("ether slirp\nsheepssl off\n");
    assert!(!super::guest_tools_mac_facts_for(&explicit_off, auto_on).sheepssl_on);

    for non_nat in ["ether vde\n", "ether slirp\nnonet true\n"] {
        let pf = crate::prefs::PrefsFile::parse(non_nat);
        assert!(
            !super::guest_tools_mac_facts_for(&pf, auto_on).sheepssl_on,
            "{non_nat:?}"
        );
    }

    let _ = std::fs::remove_dir_all(&dir);
}

#[test]
fn guest_tools_status_reads_seen_and_holding_older_disc_without_rebuilding() {
    let root = std::env::temp_dir().join(format!("gt-status-main-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&root);
    let bundle_dir = root.join("bundle");
    std::fs::create_dir_all(&bundle_dir).unwrap();
    let manifest_path = sheepstation_core::test_support::repo_root()
        .join("SheepShaver/tools/guest-tools/guest-tools.json");
    let manifest_bytes = std::fs::read(&manifest_path).unwrap();
    let manifest = crate::guest_tools::Manifest::parse(&manifest_bytes).unwrap();
    let template = vec![0u8; 64];
    std::fs::write(bundle_dir.join("guest-tools.json"), &manifest_bytes).unwrap();
    std::fs::write(bundle_dir.join("t.img"), &template).unwrap();
    use sha2::{Digest, Sha256};
    let hex = |b: &[u8]| format!("{:x}", Sha256::digest(b));
    let record = crate::guest_tools::BundleRecord {
        schema: crate::guest_tools::BUNDLE_SCHEMA.into(),
        disc_version: manifest.disc_version,
        components: manifest
            .components
            .iter()
            .map(|c| (c.id.clone(), c.version))
            .collect(),
        manifest_sha256: hex(&manifest_bytes),
        template: "t.img".into(),
        template_sha256: hex(&template),
        artifacts: std::collections::BTreeMap::new(),
    };
    std::fs::write(
        bundle_dir.join("guest-tools-bundle.json"),
        serde_json::to_vec(&record).unwrap(),
    )
    .unwrap();

    let lib_root = root.join("lib");
    std::fs::create_dir_all(lib_root.join("vms/vm1.sheepvm")).unwrap();
    crate::vm::test_with_library_root(&lib_root, || {
        let prev_bundle = std::env::var_os("NS_GUEST_TOOLS_BUNDLE");
        struct RestoreBundle(Option<std::ffi::OsString>);
        impl Drop for RestoreBundle {
            fn drop(&mut self) {
                match self.0.take() {
                    Some(v) => std::env::set_var("NS_GUEST_TOOLS_BUNDLE", v),
                    None => std::env::remove_var("NS_GUEST_TOOLS_BUNDLE"),
                }
            }
        }
        let _restore = RestoreBundle(prev_bundle);
        std::env::set_var("NS_GUEST_TOOLS_BUNDLE", &bundle_dir);
        let gt_dir = super::guest_tools_disc_dir();
        let old_img = gt_dir.join("sheepstation-guest-tools-1111111111111111.img");
        let mut profile = profile_from_json(serde_json::json!({
            "id": "vm1.sheepvm",
            "runtime_optical_media": old_img.to_string_lossy(),
            "guest_tools_seen": {
                "disc_version": 1,
                "components": { "secure-web-certificate": 1 }
            }
        }));
        profile.id = "vm1.sheepvm".into();
        crate::vm::save_test_manifest(&[profile]).unwrap();

        let st = super::guest_tools_status_for("vm1.sheepvm", false);
        assert!(st.available);
        assert!(st.update_available);
        assert_eq!(st.seen_disc_version, Some(1));
        assert!(st.holding_older_disc);
        assert_eq!(st.installed_disc_version, None);
        assert!(!st.cert_installed);
        assert!(!st.tz_installed);
        assert!(!st.unclassic_disk_attached);

        let st_unclassic = super::guest_tools_status_for("vm1.sheepvm", true);
        assert!(st_unclassic.unclassic_disk_attached);

        crate::vm::record_guest_tools_installed("vm1.sheepvm", 7, true, true).unwrap();
        let st_after = super::guest_tools_status_for("vm1.sheepvm", false);
        assert_eq!(st_after.installed_disc_version, Some(7));
        assert!(st_after.cert_installed);
        assert!(st_after.tz_installed);
        // Must not create or rebuild any disc during status check.
        assert!(!gt_dir.exists());
    });
    let _ = std::fs::remove_dir_all(&root);
}

#[test]
fn resolve_allowed_printer_dir_enforces_valid_mac_id_and_reads_custom_pref() {
    let root = std::env::temp_dir().join(format!("ss-printer-dir-resolve-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&root);
    std::fs::create_dir_all(root.join("mac1.sheepvm")).unwrap();
    let custom_dir = root.join("custom-prints");
    std::fs::create_dir_all(&custom_dir).unwrap();

    crate::vm::test_with_library_root(&root, || {
        let mut profile = profile_from_json(serde_json::json!({ "id": "mac1.sheepvm" }));
        profile.id = "mac1.sheepvm".into();
        crate::vm::save_test_manifest(&[profile]).unwrap();

        assert!(super::resolve_allowed_printer_dir(Some("../escape")).is_err());
        assert!(super::resolve_allowed_printer_dir(Some("unknown.sheepvm")).is_err());

        std::fs::write(
            root.join("mac1.sheepvm/prefs"),
            format!("printer_dir {}\n", custom_dir.display()),
        )
        .unwrap();
        assert_eq!(
            super::resolve_allowed_printer_dir(Some("mac1.sheepvm")).unwrap(),
            custom_dir
        );
        assert_eq!(
            super::resolve_allowed_printer_dir(None).unwrap(),
            crate::printer::default_printer_dir().unwrap()
        );
    });

    let _ = std::fs::remove_dir_all(&root);
}

fn poll_listing_driver_open() -> crate::volumes::VolumeListing {
    crate::volumes::VolumeListing {
        ok: true,
        driver_open: true,
        ..Default::default()
    }
}

#[test]
fn graphics_start_remember_is_explicit_and_roundtrips_without_migrating_old_profiles() {
    let mut p =
        profile_from_json(serde_json::json!({"machine_target":"newworld","ati_graphics":true}));
    assert!(!p.graphics_choice_remembered);
    assert!(serde_json::to_value(&p)
        .unwrap()
        .get("graphics_choice_remembered")
        .is_none());
    p.graphics_choice_remembered = true;
    let bytes = serde_json::to_vec(&p).unwrap();
    let decoded: crate::vm::VmProfile = serde_json::from_slice(&bytes).unwrap();
    assert!(decoded.graphics_choice_remembered && decoded.ati_graphics);
    p.graphics_choice_remembered = false;
    assert!(serde_json::to_value(&p)
        .unwrap()
        .get("graphics_choice_remembered")
        .is_none());
}

#[test]
fn production_poll_router_refuses_profile_quarantine() {
    let root = std::env::temp_dir().join(format!(
        "silicon-sheep-poll-quarantine-{}",
        std::process::id()
    ));
    let image = root.join("work.dsk");
    let record = serde_json::from_value::<crate::vm::WritableVolume>(writable_volume_json(
        "work-disk",
        image.to_str().unwrap(),
        serde_json::json!({"host_ownership_uncertain": true}),
    ))
    .unwrap();
    let profile = profile_from_json(serde_json::json!({
        "writable_volumes": [serde_json::to_value(record).unwrap()]
    }));
    let mut attaches = 0;
    assert!(!route_pending_volume_poll(
        &root,
        &profile,
        &poll_listing_driver_open(),
        |_| {
            attaches += 1;
            Ok(())
        }
    ));
    assert_eq!(attaches, 0);
}

#[test]
fn production_poll_router_refuses_retained_state_after_restart_or_crash() {
    let root = std::env::temp_dir().join(format!(
        "silicon-sheep-poll-recovery-{}-{}",
        std::process::id(),
        std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_nanos()
    ));
    let image = root.join("work.dsk");
    let home = root.join(".volume-hfs-home-crash");
    fs::create_dir_all(&home).unwrap();
    fs::write(&image, b"retained image identity").unwrap();
    fs::write(
        home.join("mount.json"),
        serde_json::to_vec(&serde_json::json!({
            "image": image,
            "device": "/dev/disk-test-crash",
            "mountpoint": home.join("volume"),
            "phase": "attaching"
        }))
        .unwrap(),
    )
    .unwrap();
    let record = serde_json::from_value::<crate::vm::WritableVolume>(writable_volume_json(
        "work-disk",
        image.to_str().unwrap(),
        serde_json::json!({}),
    ))
    .unwrap();
    let profile = profile_from_json(serde_json::json!({
        "writable_volumes": [serde_json::to_value(record).unwrap()]
    }));
    let listing = poll_listing_driver_open();
    assert!(
        listing.driver_open,
        "the no-safe-volume mode must still have an open driver"
    );
    let mut attaches = 0;
    assert!(!route_pending_volume_poll(
        &root,
        &profile,
        &listing,
        |_| {
            attaches += 1;
            Ok(())
        }
    ));
    assert_eq!(attaches, 0);
    fs::remove_dir_all(&root).unwrap();
}

#[test]
fn production_poll_router_waits_for_boot_volume_mount_before_next_attach() {
    let root = std::env::temp_dir().join(format!(
        "silicon-sheep-poll-boot-wait-{}",
        std::process::id()
    ));
    let work_path = root.join("work.dsk");
    let extra_path = root.join("extra.dsk");
    let work = serde_json::from_value::<crate::vm::WritableVolume>(writable_volume_json(
        "work-disk",
        work_path.to_str().unwrap(),
        serde_json::json!({}),
    ))
    .unwrap();
    let extra = serde_json::from_value::<crate::vm::WritableVolume>(writable_volume_json(
        "local",
        extra_path.to_str().unwrap(),
        serde_json::json!({}),
    ))
    .unwrap();
    let profile = profile_from_json(serde_json::json!({
        "writable_volumes": [
            serde_json::to_value(work).unwrap(),
            serde_json::to_value(extra).unwrap(),
        ]
    }));
    let mut pending_listing = poll_listing_driver_open();
    pending_listing.volumes.push(crate::volumes::VolumeEntry {
        path: work_path.to_string_lossy().into_owned(),
        drive: 1,
        installed: true,
        mount_state: crate::volumes::MOUNT_STATE_NOT_MOUNTED.to_string(),
        ..Default::default()
    });
    let mut attached_paths = Vec::new();
    assert!(!route_pending_volume_poll(
        &root,
        &profile,
        &pending_listing,
        |record| {
            attached_paths.push(record.path.clone());
            Ok(())
        }
    ));
    assert!(attached_paths.is_empty());

    pending_listing.volumes[0].mount_state = crate::volumes::MOUNT_STATE_MOUNTED.to_string();
    assert!(route_pending_volume_poll(
        &root,
        &profile,
        &pending_listing,
        |record| {
            attached_paths.push(record.path.clone());
            Ok(())
        }
    ));
    assert_eq!(
        attached_paths,
        vec![extra_path.to_string_lossy().into_owned()]
    );
}

/// Exercise the production command-phase router, including its real WINDOW_CLOSE decision.
/// Each row combines the application's copy/export/delete/profile fault with uncertain
/// cleanup. PutBackCopy is separate from its delete pass because each owns a distinct native
/// mount, and either one must withhold the guest window when cleanup is unconfirmed.
#[test]
fn native_cleanup_uncertainty_dominates_every_volume_command_fault() {
    let cases = [
        (
            NativeVolumeFlow::QuickDrop,
            "quick-drop copy",
            "missing device token; ownership is uncertain",
            false,
        ),
        (
            NativeVolumeFlow::HandOver,
            "hand-over export",
            "state write failed; ownership is uncertain",
            false,
        ),
        (
            NativeVolumeFlow::PutBackDelete,
            "put-back delete",
            "exact-device detach failed; ownership is uncertain",
            false,
        ),
        (
            NativeVolumeFlow::PutBackCopy,
            "put-back copy",
            "copy detach failed; ownership is uncertain",
            false,
        ),
        // A failed profile write cannot erase the helper's retained exact identity.
        (
            NativeVolumeFlow::HandOver,
            "hand-over profile write",
            "exact-device detach failed; ownership is uncertain",
            true,
        ),
    ];
    for (flow, ordinary, cleanup, profile_write_fails) in cases {
        let mut quarantines = 0;
        let mut volume_window_close = 0;
        let result = run_native_volume_command_phase::<()>(
            flow,
            "test.sheepvm",
            "/vm/work.dsk",
            Err(ordinary.to_string()),
            Err(cleanup.to_string()),
            |_, _| {
                quarantines += 1;
                if profile_write_fails {
                    Err("profile write fault".to_string())
                } else {
                    Ok(())
                }
            },
            || {
                volume_window_close += 1;
                Ok(())
            },
        );
        let error = result.unwrap_err();
        assert!(error.contains(cleanup), "{error}");
        assert_eq!(quarantines, 1, "{ordinary}");
        assert_eq!(volume_window_close, 0, "{ordinary}");
        if profile_write_fails {
            assert!(
                error.contains("retained native recovery identity"),
                "{error}"
            );
        }
    }
}

#[test]
fn application_command_phases_make_the_actual_clean_close_decisions() {
    for (flow, expected_closes) in [
        (NativeVolumeFlow::QuickDrop, 1),
        (NativeVolumeFlow::HandOver, 0),
        (NativeVolumeFlow::PutBackDelete, 0),
        (NativeVolumeFlow::PutBackCopy, 1),
    ] {
        let mut closes = 0;
        run_native_volume_command_phase(
            flow,
            "test.sheepvm",
            "/vm/work.dsk",
            Ok(()),
            Ok(()),
            |_, _| panic!("clean ownership must not quarantine"),
            || {
                closes += 1;
                Ok(())
            },
        )
        .unwrap();
        assert_eq!(closes, expected_closes, "{flow:?}");
    }
}

/// Ordinary operation errors are safe to distinguish only after native cleanup is confirmed.
/// Quick Drop returns its disk immediately, Hand Over returns its unchanged disk, Put Back's
/// delete pass stays between mounts, and Put Back Copy retains the handed-over window for retry.
#[test]
fn application_command_phases_make_the_actual_clean_ordinary_error_decisions() {
    for (flow, expected_closes) in [
        (NativeVolumeFlow::QuickDrop, 1),
        (NativeVolumeFlow::HandOver, 1),
        (NativeVolumeFlow::PutBackDelete, 0),
        (NativeVolumeFlow::PutBackCopy, 0),
    ] {
        let mut quarantines = 0;
        let mut closes = 0;
        let error = run_native_volume_command_phase::<()>(
            flow,
            "test.sheepvm",
            "/vm/work.dsk",
            Err(format!("{flow:?} ordinary operation fault")),
            Ok(()),
            |_, _| {
                quarantines += 1;
                Ok(())
            },
            || {
                closes += 1;
                Ok(())
            },
        )
        .unwrap_err();
        assert!(error.contains("ordinary operation fault"), "{error}");
        assert_eq!(quarantines, 0, "{flow:?}");
        assert_eq!(closes, expected_closes, "{flow:?}");
    }
}

/// Explicit reattach is the sole operation allowed to retire quarantine. The ordering here
/// is the application contract: exact-device reconciliation, durable profile clear, attach.
#[test]
fn explicit_reattach_reconciles_exact_device_before_presenting_it() {
    use std::cell::RefCell;
    let events = RefCell::new(Vec::new());
    let mut record = serde_json::from_value::<crate::vm::WritableVolume>(writable_volume_json(
        "work-disk",
        "/vm/work.dsk",
        serde_json::json!({"host_ownership_uncertain": true}),
    ))
    .unwrap();
    record = prepare_explicit_volume_attach(
        "test.sheepvm",
        record,
        |_| {
            events.borrow_mut().push("exact-device-detach");
            Ok(true)
        },
        |_, saved| {
            assert!(!saved.host_ownership_uncertain);
            events.borrow_mut().push("profile-clear");
            Ok(())
        },
    )
    .unwrap();
    events.borrow_mut().push("volume-attach");
    assert!(!record.host_ownership_uncertain);
    assert_eq!(
        events.into_inner(),
        ["exact-device-detach", "profile-clear", "volume-attach"]
    );
}

#[test]
fn retained_exact_device_withholds_the_volume_across_application_restart() {
    let root = std::env::temp_dir().join(format!(
        "silicon-sheep-app-restart-{}-{}",
        std::process::id(),
        std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_nanos()
    ));
    let vm_root = root.join("restart.sheepvm");
    let image = vm_root.join("work.dsk");
    let home = vm_root.join(".volume-hfs-home-restart");
    fs::create_dir_all(&home).unwrap();
    fs::write(&image, b"image").unwrap();
    fs::write(
        home.join("mount.json"),
        serde_json::to_vec(&serde_json::json!({
            "image": image,
            "device": "/dev/disk-test-exact",
            "mountpoint": home.join("volume")
        }))
        .unwrap(),
    )
    .unwrap();
    let record = serde_json::from_value::<crate::vm::WritableVolume>(writable_volume_json(
        "work-disk",
        image.to_str().unwrap(),
        serde_json::json!({}),
    ))
    .unwrap();
    let profile = eligible_profile_from_json(serde_json::json!({
        "id": "restart.sheepvm",
        "writable_volumes": [serde_json::to_value(&record).unwrap()]
    }));
    fs::write(
        root.join("vms.json"),
        serde_json::to_vec_pretty(&vec![profile]).unwrap(),
    )
    .unwrap();

    // Start a new test-process instance, point its acceptance library at the retained
    // on-disk profile, and let the real launch environment loader decide. This is a process
    // boundary: no record or predicate result from this parent can survive into the child.
    let status = std::process::Command::new(std::env::current_exe().unwrap())
        .args([
            "--ignored",
            "--exact",
            "main_tests::retained_exact_device_restart_child",
            "--nocapture",
        ])
        .env("NS_TEST_RESTART_LIBRARY", &root)
        .status()
        .unwrap();
    assert!(
        status.success(),
        "fresh application process rejected durable withholding"
    );
    fs::remove_dir_all(&root).unwrap();
}

#[test]
#[ignore = "spawned only by retained_exact_device_withholds_the_volume_across_application_restart"]
fn retained_exact_device_restart_child() {
    let root = std::env::var_os("NS_TEST_RESTART_LIBRARY")
        .map(std::path::PathBuf::from)
        .expect("restart child requires isolated durable library");
    crate::vm::set_acceptance_vm_library(root.clone()).unwrap();
    let profile = crate::vm::get_profile("restart.sheepvm").unwrap();
    let mut env = HashMap::new();
    apply_writable_volumes_env("restart.sheepvm", &profile, &mut env);
    assert!(!env.contains_key("NS_M18_DISK_CLASSIC_IMAGE"), "{env:?}");
    assert_eq!(
        env.get("NS_M18_DISK_CLASSIC").map(String::as_str),
        Some("1")
    );
}

#[test]
fn parse_last_json_line_skips_leading_progress_noise() {
    // The exact shape the Critical bug produced: install-hfs-tree.py's preflight
    // and per-file "copied N/M" progress lines ahead of the single JSON result
    // line. The old `serde_json::from_slice(&output.stdout)` over the whole
    // buffer failed on this fixture with "expected value at line 1 column 1";
    // the helper must instead find and parse just the JSON line.
    let stdout = "preflight: 3 directories, 68 files, 512000 data bytes, 4096 resource bytes\n\
                       # hmount\nvolume.hfs mounted\ncopied 1/68: readme.txt\n\
                       copied 68/68: last.bin\n\
                       {\"path\":\"/tmp/x.img\",\"volume\":\"Payload\",\"cached\":false,\"kind\":\"apm-hfs-data\"}\n";
    let parsed: super::StagedMedia = parse_last_json_line(stdout, "sheep stage").unwrap();
    assert_eq!(parsed.path, "/tmp/x.img");
    assert_eq!(parsed.volume, "Payload");
    assert!(!parsed.cached);
    assert_eq!(parsed.kind, "apm-hfs-data");
}

#[test]
fn parse_last_json_line_tolerates_trailing_blank_lines() {
    let stdout =
        "{\"path\":\"/tmp/y.img\",\"volume\":\"Vol\",\"cached\":true,\"kind\":\"media\"}\n\n\n";
    let parsed: super::StagedMedia = parse_last_json_line(stdout, "sheep stage").unwrap();
    assert!(parsed.cached);
}

#[test]
fn parse_last_json_line_errors_on_empty_output() {
    let result: Result<super::StagedMedia, String> = parse_last_json_line("\n  \n", "sheep stage");
    match result {
        Ok(_) => panic!("expected an error for empty output"),
        Err(message) => assert!(message.contains("produced no output")),
    }
}

#[test]
fn media_rom_follows_boot_role_not_inserted_optical_media() {
    let mut profile = profile_from_json(serde_json::json!({
        "storage_topology": "native-separate-v1",
        "newworld_boot_role": "installer",
        "installer_media": "/source/install.iso",
        "system_disk": "/managed/system.dsk",
        "runtime_optical_media": "/other/data.iso"
    }));
    assert_eq!(
        super::media_rom_source(&profile).unwrap(),
        "/source/install.iso"
    );
    for role in ["target-pending", "target-failed", "installed"] {
        profile.newworld_boot_role = Some(role.to_string());
        assert_eq!(
            super::media_rom_source(&profile).unwrap(),
            "/managed/system.dsk"
        );
    }
    profile.system_disk = None;
    assert!(super::media_rom_source(&profile).is_err());
    profile.newworld_boot_role = Some("unknown".to_string());
    assert!(super::media_rom_source(&profile).is_err());
}

#[test]
fn rom_override_precedence_is_explicit_and_never_uses_historical_rom_path() {
    let mut profile = profile_from_json(serde_json::json!({"rom_path": "/old/global.rom"}));
    assert_eq!(super::explicit_rom_override(&profile, None).unwrap(), None);
    profile.rom_override = Some("/chosen.rom".into());
    assert_eq!(
        super::explicit_rom_override(&profile, None).unwrap(),
        Some("/chosen.rom")
    );
    let vars = HashMap::from([("NS_SHEEP_ROM_NEWWORLD_922".into(), "/caller.rom".into())]);
    assert_eq!(
        super::explicit_rom_override(&profile, Some(&vars)).unwrap(),
        Some("/caller.rom")
    );
    let mut mixed = vars.clone();
    mixed.insert("NS_SHEEP_ROM_NEWWORLD".into(), "/other.rom".into());
    assert!(super::explicit_rom_override(&profile, Some(&mixed)).is_err());
    // The original caller input is unchanged; Restart retains it rather than generated selection.
    assert_eq!(vars.len(), 1);
}

#[test]
fn legacy_rom_source_is_selected_disk_not_inserted_cd() {
    let profile = profile_from_json(serde_json::json!({
        "disk_paths": ["/combined.dsk"], "active_boot_partition": 7,
        "runtime_optical_media": "/other.iso"
    }));
    assert_eq!(super::media_rom_source(&profile).unwrap(), "/combined.dsk");
}

#[test]
fn create_vm_import_uses_readable_original_and_publishes_writable_copy() {
    crate::manifest_store::test_run_isolated_fork_control(
            "main_tests::create_vm_import_uses_readable_original_and_publishes_writable_copy_isolated_worker",
        );
}

#[test]
#[ignore = "isolated creation with process-wide launcher environment"]
fn create_vm_import_uses_readable_original_and_publishes_writable_copy_isolated_worker() {
    let root = std::env::temp_dir().join(format!("ss-create-import-{}", std::process::id()));
    let _ = fs::remove_dir_all(&root);
    fs::create_dir(&root).unwrap();
    let library = root.join("library");
    fs::create_dir(&library).unwrap();
    let source = root.join("Installed Mac Ω with spaces.dsk");
    let bare = root.join("fixture.hfs");
    let mut bytes = vec![0u8; 24 * 512];
    bytes[..2].copy_from_slice(&0x4c4bu16.to_be_bytes());
    bytes[1024..1026].copy_from_slice(b"BD");
    bytes[1024 + 18..1024 + 20].copy_from_slice(&16u16.to_be_bytes());
    bytes[1024 + 20..1024 + 24].copy_from_slice(&512u32.to_be_bytes());
    bytes[1024 + 28..1024 + 30].copy_from_slice(&4u16.to_be_bytes());
    bytes[1024 + 0x24] = 7;
    bytes[1024 + 0x25..1024 + 0x2c].copy_from_slice(b"Fixture");
    bytes[1024 + 0x5c..1024 + 0x60].copy_from_slice(&2u32.to_be_bytes());
    fs::write(&bare, bytes).unwrap();
    crate::media_ops::wrap_media(&bare, &source, true, true).unwrap();
    fs::set_permissions(&source, fs::Permissions::from_mode(0o444)).unwrap();
    let original = fs::read(&source).unwrap();
    let rom = root.join("fixture.rom");
    fs::write(&rom, b"synthetic ROM identity fixture, never executed").unwrap();
    let rom_binding = crate::vm::MediaRom {
        path: rom.to_string_lossy().into_owned(),
        family: "v02.28".into(),
        asset: "rom-newworld-922".into(),
        sha256: "synthetic-test".into(),
        md5: "synthetic-test".into(),
        source_path: source.to_string_lossy().into_owned(),
        source_size: original.len() as u64,
        source_mtime_ns: 1,
        filesystem: "hfs".into(),
        catalog_path: "ROM".into(),
        partition_index: Some(6),
        partition_offset_bytes: Some(512),
        partition_size_bytes: Some(512),
    };
    let engine = root.join("SheepShaver");
    crate::vm::write_test_script(&engine, "#!/bin/sh\nexit 99\n");
    std::env::set_var("NS_SLOT_BINARY", &engine);
    crate::vm::test_with_library_root(&library, || {
        let plan = crate::vm::import_plan(&source.to_string_lossy()).unwrap();
        assert!(plan.can_complete_safely);
        let env = super::media_rom_env(&rom_binding).unwrap();
        super::run_system_import_preflight(&source.to_string_lossy(), &env).unwrap();

        let bad_source = root.join("bad-source.dsk");
        fs::write(&bad_source, vec![0u8; 4096]).unwrap();
        assert!(super::run_system_import_preflight(&bad_source.to_string_lossy(), &env).is_err());
        assert!(crate::vm::list_profiles().is_empty());

        let mut request = serde_json::from_value::<crate::vm::CreateVmRequest>(serde_json::json!({
            "name": "Imported Mac", "romPath": rom, "ramMb": 256, "osTarget": "macos922",
            "machineTarget": "newworld", "diskMode": "existing", "diskSizeGb": 0,
            "diskPath": "", "cdPath": "", "screen": "win/800/600",
            "targetDiskMode": "existing", "targetDiskPath": source,
            "confirmedFullCopy": true, "nativeNvram": false
        }))
        .unwrap();
        request.media_rom = Some(rom_binding.clone());
        let profile = crate::vm::create_profile(&request)
            .expect("create_profile must copy read-only original into writable bundle copy");
        let managed = std::path::PathBuf::from(profile.system_disk.as_ref().unwrap());
        assert_ne!(managed, source);
        assert_eq!(fs::read(&managed).unwrap(), original);
        assert_eq!(fs::read(&source).unwrap(), original);
        assert_eq!(
            fs::metadata(&source).unwrap().permissions().mode() & 0o777,
            0o444
        );
        std::fs::OpenOptions::new()
            .read(true)
            .write(true)
            .open(&managed)
            .unwrap();
        assert_eq!(crate::vm::list_profiles().len(), 1);
        assert!(!managed
            .parent()
            .unwrap()
            .join(".system.dsk.importing")
            .exists());
    });
    fs::remove_dir_all(&root).unwrap();
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn system_import_preflight_preserves_source_role_and_rom_environment() {
    let dir = std::env::temp_dir().join(format!("ss-import-preflight-{}", std::process::id()));
    let _ = fs::remove_dir_all(&dir);
    fs::create_dir_all(&dir).unwrap();
    let emu = dir.join("SheepShaver");
    crate::vm::write_test_script(&emu, "#!/bin/sh\nexit 0\n");
    let source = dir.join("Installed Mac Ω with spaces.dsk");
    let bare = dir.join("bare.hfs");
    let mut bytes = vec![0u8; 24 * 512];
    bytes[..2].copy_from_slice(&0x4c4bu16.to_be_bytes());
    bytes[1024..1026].copy_from_slice(b"BD");
    bytes[1024 + 18..1024 + 20].copy_from_slice(&16u16.to_be_bytes());
    bytes[1024 + 20..1024 + 24].copy_from_slice(&512u32.to_be_bytes());
    bytes[1024 + 28..1024 + 30].copy_from_slice(&4u16.to_be_bytes());
    bytes[1024 + 0x24] = 7;
    bytes[1024 + 0x25..1024 + 0x2c].copy_from_slice(b"Fixture");
    bytes[1024 + 0x5c..1024 + 0x60].copy_from_slice(&2u32.to_be_bytes());
    fs::write(&bare, bytes).unwrap();
    crate::media_ops::wrap_media(&bare, &source, true, true).unwrap();
    fs::set_permissions(&source, fs::Permissions::from_mode(0o444)).unwrap();
    let vars = HashMap::from([("NS_SHEEP_ROM_NEWWORLD_922".into(), "/admitted.rom".into())]);
    crate::native_launcher::preflight_native_newworld(
        &emu,
        None,
        None,
        None,
        None,
        false,
        Some(source.to_str().unwrap()),
        Some(&vars),
    )
    .unwrap();
    assert!(crate::native_launcher::preflight_native_newworld(
        &emu,
        Some(source.to_str().unwrap()),
        None,
        None,
        None,
        false,
        Some(source.to_str().unwrap()),
        Some(&vars),
    )
    .is_err());
    let _ = fs::remove_dir_all(&dir);
}

#[test]
fn media_rom_command_uses_matching_profile_and_preflight_environment() {
    let vars = std::collections::HashMap::from([(
        "NS_SHEEP_ROM_NEWWORLD_922".to_string(),
        "/cache with spaces/rom.rom".to_string(),
    )]);
    assert_eq!(
        super::selected_product_profile(true, Some(&vars)).unwrap(),
        "newworld-native-product-v0228"
    );
    let command = super::build_native_newworld_command(
        "/tools/SheepShaver",
        Some("/install.iso"),
        None,
        None,
        None,
        Path::new("/tmp/Test.sheepvm"),
        Some(&vars),
    )
    .unwrap();
    assert!(command
        .get_envs()
        .any(|(key, value)| key == "NS_SHEEP_ROM_NEWWORLD_922"
            && value == Some(std::ffi::OsStr::new("/cache with spaces/rom.rom"))));
}

#[test]
fn hosted_startup_sound_is_stopped_and_reaped_with_its_vm_owner() {
    let child = std::process::Command::new("/bin/sleep")
        .arg("30")
        .spawn()
        .unwrap();
    let pid = child.id();
    let mut sound = HostStartupSound { child: Some(child) };
    sound.stop();
    assert!(sound.child.is_none());
    #[cfg(unix)]
    assert_eq!(unsafe { libc::kill(pid as libc::pid_t, 0) }, -1);
}

#[test]
fn supported_rom_contract_is_independent_of_storage_topology() {
    for (key, family, expect_gmac) in [
        ("NS_SHEEP_ROM_NEWWORLD_921", "v0224", false),
        ("NS_SHEEP_ROM_NEWWORLD", "v0227", false),
        ("NS_SHEEP_ROM_NEWWORLD_922", "v0228", true),
    ] {
        let vars = HashMap::from([(key.to_string(), "/chosen ROM.rom".to_string())]);
        assert_eq!(
            super::selected_product_profile(true, Some(&vars)).unwrap(),
            format!("newworld-native-product-{family}")
        );
        assert_eq!(
            super::selected_product_profile(false, Some(&vars)).unwrap(),
            format!("newworld-legacy-product-{family}")
        );
        let native = build_native_newworld_command(
            "/emu",
            Some("/disc.iso"),
            None,
            None,
            None,
            Path::new("/vm"),
            Some(&vars),
        )
        .unwrap();
        let persistent = build_newworld_persistent_boot_command(
            "/emu",
            "/disk.dsk",
            None,
            7,
            Path::new("/vm"),
            Some(&vars),
        )
        .unwrap();
        for (command, gmac_expected) in [(&native, expect_gmac), (&persistent, false)] {
            assert_eq!(
                command.get_envs().any(|(k, v)| {
                    k == "NS_NW_GMAC" && v == Some(std::ffi::OsStr::new("1"))
                }),
                gmac_expected
            );
            assert!(command
                .get_envs()
                .any(|(k, v)| k == key && v == Some(std::ffi::OsStr::new("/chosen ROM.rom"))));
        }
    }
}

#[test]
fn a_second_launch_is_refused_for_the_vm_that_is_already_supervised() {
    // The library never offers Start for a running VM, so this guard is the
    // only thing standing between a double-invoke and a second emulator
    // holding the same disk. It had no test of any kind (#570).
    let mut running: HashMap<String, ()> = HashMap::new();
    running.insert("my-mac-bfc793c8.sheepvm".to_string(), ());

    assert_eq!(
        duplicate_launch_rejection(&running, "my-mac-bfc793c8.sheepvm"),
        Some("'my-mac-bfc793c8.sheepvm' is already running".to_string()),
    );
    // A different VM must still start while the first one runs -- refusing
    // by anything coarser than the exact id would break two-VM operation,
    // which the Console explicitly supports.
    assert_eq!(
        duplicate_launch_rejection(&running, "my-mac-other.sheepvm"),
        None
    );
    // Substring or prefix matching would reject these too.
    assert_eq!(duplicate_launch_rejection(&running, "my-mac"), None);
    assert_eq!(
        duplicate_launch_rejection(&running, "my-mac-bfc793c8.sheepvm.backup"),
        None,
    );
    assert_eq!(
        duplicate_launch_rejection(&HashMap::<String, ()>::new(), "anything"),
        None
    );
}

#[test]
fn ati_product_choice_owns_the_complete_optional_topology_and_legacy_ps_migration() {
    let mut vars = HashMap::from([
        ("NS_JIT_VERIFY".to_string(), "1".to_string()),
        ("NS_M18_DEV_ATI".to_string(), "stale".to_string()),
        ("NS_M18_ATI_APERTURES".to_string(), "stale".to_string()),
        ("NS_M18_ATI_AGP_TOPOLOGY".to_string(), "stale".to_string()),
        ("NS_M18_ATI_PM4_TRACE".to_string(), "stale".to_string()),
        ("NS_M18_ATI_PM4_2D".to_string(), "stale".to_string()),
        (super::RAGE128PS_NDRV_ENV.to_string(), "stale".to_string()),
        (
            super::RAGE128PS_LOWER_UPLOAD_ENV.to_string(),
            "stale".to_string(),
        ),
        (
            super::RAGE128PS_LARGE_UPLOAD_ENV.to_string(),
            "stale".to_string(),
        ),
        (
            super::RAGE128PS_GEOM_STAGES_ENV.to_string(),
            "stale".to_string(),
        ),
        (
            super::RAGE128PS_IDENTITY_ENV.to_string(),
            "stale".to_string(),
        ),
        (super::R100_IDENTITY_ENV.to_string(), "stale".to_string()),
    ]);

    apply_newworld_graphics_env(crate::vm::GraphicsAdapter::Default, false, &mut vars).unwrap();
    assert_eq!(vars.get("NS_JIT_VERIFY").map(String::as_str), Some("1"));
    assert!(!vars.contains_key(super::ATI_PM4_TRACE_ENV));
    for key in super::ATI_GRAPHICS_ENV {
        assert_eq!(vars.get(*key).map(String::as_str), Some("0"));
    }
    assert_eq!(
        vars.get(super::RAGE128PS_IDENTITY_ENV).map(String::as_str),
        Some("0")
    );
    assert_eq!(
        vars.get(super::RAGE128PS_FINDER_HOSTDATA_ENV)
            .map(String::as_str),
        Some("0")
    );
    assert_eq!(
        vars.get(super::R100_IDENTITY_ENV).map(String::as_str),
        Some("0")
    );

    apply_newworld_graphics_env(crate::vm::GraphicsAdapter::Rage128, false, &mut vars).unwrap();
    assert!(!vars.contains_key(super::ATI_PM4_TRACE_ENV));
    for key in super::ATI_GRAPHICS_ENV {
        assert_eq!(vars.get(*key).map(String::as_str), Some("1"));
    }
    assert_eq!(
        vars.get(super::RAGE128PS_IDENTITY_ENV).map(String::as_str),
        Some("1")
    );
    assert_eq!(
        vars.get(super::RAGE128PS_FINDER_HOSTDATA_ENV)
            .map(String::as_str),
        Some("1")
    );
    // `ati_graphics=true` predates adapter names and still maps to exact Ps. Upload behavior
    // belongs to that machine identity now; stale experiment flags must not redefine it.
    assert!(!vars.contains_key(super::RAGE128PS_LOWER_UPLOAD_ENV));
    assert!(!vars.contains_key(super::RAGE128PS_LARGE_UPLOAD_ENV));
    assert!(!vars.contains_key(super::RAGE128PS_NDRV_ENV));
    assert!(!vars.contains_key(super::RAGE128PS_GEOM_STAGES_ENV));
    assert_eq!(
        vars.get(super::R100_IDENTITY_ENV).map(String::as_str),
        Some("0")
    );
    assert_eq!(vars.get("NS_JIT_VERIFY").map(String::as_str), Some("1"));

    let ndrv = std::env::current_exe().unwrap();
    vars.insert(super::R100_NDRV_ENV.to_string(), ndrv.display().to_string());
    apply_newworld_graphics_env(crate::vm::GraphicsAdapter::R100, false, &mut vars).unwrap();
    assert!(!vars.contains_key(super::ATI_PM4_TRACE_ENV));
    for key in super::ATI_GRAPHICS_ENV {
        assert_eq!(vars.get(*key).map(String::as_str), Some("1"));
    }
    assert_eq!(
        vars.get(super::R100_IDENTITY_ENV).map(String::as_str),
        Some("1")
    );
    assert_eq!(
        vars.get(super::RAGE128PS_IDENTITY_ENV).map(String::as_str),
        Some("0")
    );
    assert_eq!(
        vars.get(super::RAGE128PS_FINDER_HOSTDATA_ENV)
            .map(String::as_str),
        Some("0")
    );
    assert!(!vars.contains_key(super::RAGE128PS_LOWER_UPLOAD_ENV));
    assert!(!vars.contains_key(super::RAGE128PS_LARGE_UPLOAD_ENV));
    assert!(!vars.contains_key(super::RAGE128PS_NDRV_ENV));
    assert!(!vars.contains_key(super::RAGE128PS_GEOM_STAGES_ENV));
    assert_eq!(
        vars.get(super::R100_NDRV_ENV).map(String::as_str),
        Some(ndrv.to_string_lossy().as_ref())
    );

    vars.remove(super::R100_NDRV_ENV);
    let error = apply_newworld_graphics_env(crate::vm::GraphicsAdapter::R100, false, &mut vars)
        .unwrap_err();
    assert!(error.contains("ATY,Rage6ag"));
}

#[test]
fn host_3d_product_choice_defaults_to_auto_and_owns_the_cpu_override() {
    let key = super::RAGE128PS_HOST_3D_BACKEND_ENV;
    let defer_key = super::RAGE128PS_HOST_3D_DEFER_ENV;
    let mut vars = HashMap::from([
        (key.to_string(), "metal".to_string()),
        (defer_key.to_string(), "0".to_string()),
    ]);

    apply_host_3d_backend_env(true, None, &mut vars).unwrap();
    assert!(
        !vars.contains_key(key),
        "Automatic is represented by emulator defaulting"
    );
    assert!(
        !vars.contains_key(defer_key),
        "Automatic owns the graduated queue default"
    );

    apply_host_3d_backend_env(true, Some("cpu"), &mut vars).unwrap();
    assert_eq!(vars.get(key).map(String::as_str), Some("cpu"));

    apply_host_3d_backend_env(false, Some("cpu"), &mut vars).unwrap();
    assert!(
        !vars.contains_key(key),
        "non-Ps adapters cannot inherit the renderer override"
    );

    assert!(apply_host_3d_backend_env(true, Some("opengl"), &mut vars).is_err());
}

#[test]
fn graphics_route_report_preserves_policy_and_liveness_evidence() {
    use crate::bug_report::graphics_route_report;
    let log = concat!(
        "noise\n",
        "CONFIG-FP: gates=x timescale=1 host3d=auto/metal/metal\n",
        "[ATI-HOST-3D] requested=auto platform=metal resolved=metal; fallback\n",
        "[ATI-PRIM-SINK] host={requested:auto,resolved:metal,handled:7}\n",
    );
    let report = graphics_route_report(log);
    assert!(report.contains("host3d=auto/metal/metal"));
    assert!(report.contains("requested=auto platform=metal resolved=metal"));
    assert!(report.contains("handled:7"));
    assert!(!report.contains("UNMEASURED"));
    assert!(
        graphics_route_report("old log\n").contains("UNMEASURED: last_run.log has no CONFIG-FP")
    );
}

#[test]
fn auto_confirm_repair_emits_explicit_override_for_manifest_choices() {
    // Unset (every pre-existing Mac) leaves the key absent so the emulator's own
    // `autorepair` pref / default decides.
    let mut vars = HashMap::new();
    apply_auto_confirm_repair_env(None, &mut vars);
    assert!(vars.is_empty());

    // Explicit Some(true) pushes NS_AUTO_CONFIRM_REPAIR=1 even on a fresh map so an
    // inherited `autorepair false` pref line cannot silently override manifest intent.
    apply_auto_confirm_repair_env(Some(true), &mut vars);
    assert_eq!(
        vars.get("NS_AUTO_CONFIRM_REPAIR").map(String::as_str),
        Some("1")
    );

    // Explicit Some(false) pushes NS_AUTO_CONFIRM_REPAIR=0.
    apply_auto_confirm_repair_env(Some(false), &mut vars);
    assert_eq!(
        vars.get("NS_AUTO_CONFIRM_REPAIR").map(String::as_str),
        Some("0")
    );

    // Switching back to Some(true) overwrites an earlier 0 value with 1.
    apply_auto_confirm_repair_env(Some(true), &mut vars);
    assert_eq!(
        vars.get("NS_AUTO_CONFIRM_REPAIR").map(String::as_str),
        Some("1")
    );
}

#[test]
fn update_vm_setting_acquires_storage_lock_for_host_3d_and_auto_confirm_repair() {
    crate::manifest_store::test_run_isolated_fork_control(
            "main_tests::update_vm_setting_acquires_storage_lock_for_host_3d_and_auto_confirm_repair_isolated_worker",
        );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn update_vm_setting_acquires_storage_lock_for_host_3d_and_auto_confirm_repair_isolated_worker() {
    let root = std::env::temp_dir().join(format!(
        "ns-update-setting-custody-{}-{}",
        std::process::id(),
        std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_nanos()
    ));
    let id = "custody.sheepvm";
    let bundle = root.join(id);
    fs::create_dir_all(&bundle).unwrap();
    crate::vm::set_acceptance_vm_library(root.clone()).unwrap();
    let profile = profile_from_json(serde_json::json!({
        "id": id,
        "name": "Custody",
        "machine_target": "newworld",
        "ati_graphics": true,
    }));
    fs::write(
        root.join("vms.json"),
        serde_json::to_vec(&vec![profile]).unwrap(),
    )
    .unwrap();

    let state = AppState {
        running: Mutex::new(HashMap::new()),
        inspector: Arc::new(Mutex::new(HashMap::new())),
        next_run_id: Arc::new(AtomicU64::new(1)),
        su_offer_deferred: Mutex::new(HashSet::new()),
        writable_converged: Mutex::new(HashMap::new()),
        writable_converging: Arc::new(Mutex::new(HashSet::new())),
        last_focused_sdl3_vm_id: Arc::new(Mutex::new(None)),
        sleeping_vm_ids: Arc::new(Mutex::new(HashSet::new())),
        host_sleep_paused_vm_ids: Arc::new(Mutex::new(HashSet::new())),
        guest_settings_state: Arc::new(Mutex::new(
            crate::guest_settings::HostGuestSettingsState::default(),
        )),
        snapshot_ops_in_flight: Mutex::new(HashSet::new()),
        launches_in_flight: Mutex::new(HashSet::new()),
        stopped_ops_in_flight: Mutex::new(HashSet::new()),
        pending_app_quit: std::sync::atomic::AtomicBool::new(false),
        library_ready: std::sync::atomic::AtomicBool::new(false),
        app_quitting: std::sync::atomic::AtomicBool::new(false),
        mcp: crate::mcp::McpRuntime::open_ephemeral(),
        mcp_frame_tracker: Arc::new(crate::mcp::rpc_backend::RpcFrameTracker::default()),
    };

    // External storage lock (e.g. running emulator or concurrent transition) rejects both
    // manifest-backed settings before mutating vms.json.
    let held = crate::vm::lock_storage(id).unwrap();
    assert!(update_vm_setting_for_state(id, "host_3d_backend", "cpu", &state).is_err());
    assert!(update_vm_setting_for_state(id, "auto_confirm_repair", "false", &state).is_err());
    let after_busy = crate::vm::get_profile(id).unwrap();
    assert_eq!(after_busy.host_3d_backend, None);
    assert_eq!(after_busy.auto_confirm_repair, None);
    drop(held);

    // Once released, stopped updates succeed.
    update_vm_setting_for_state(id, "host_3d_backend", "cpu", &state).unwrap();
    update_vm_setting_for_state(id, "auto_confirm_repair", "false", &state).unwrap();
    let after_update = crate::vm::get_profile(id).unwrap();
    assert_eq!(after_update.host_3d_backend.as_deref(), Some("cpu"));
    assert_eq!(after_update.auto_confirm_repair, Some(false));
    update_vm_setting_for_state(id, "auto_confirm_repair", "true", &state).unwrap();
    assert_eq!(
        crate::vm::get_profile(id).unwrap().auto_confirm_repair,
        Some(true)
    );

    // Running VM map + StorageLock custody also rejects both updates.
    let child = std::process::Command::new("/bin/sh")
        .args(["-c", "exit 0"])
        .spawn()
        .unwrap();
    let lease = crate::vm::lock_storage(id).unwrap();
    state.running.lock().unwrap().insert(
        id.to_string(),
        RunningVm {
            child,
            startup_sound: None,
            console_transport: crate::vm::ConsoleTransport::Sdl3,
            launched_at_ms: 0,
            run_id: Arc::new(AtomicU64::new(1)),
            rpc: None,
            rpc_borrowed: false,
            managed_by_sheep: false,
            rom_selection: None,
            _companion: None,
            os93_companion: None,
            unclassic_disk_attached: false,
            guest_services: None,
            _storage_lock: lease,
            env_vars: None,
            resolved_machine_type: None,
            resolved_machine_capability: None,
            guest_vm_runtime_status: Arc::new(Mutex::new(GuestVmRuntimeStatus::default())),
            launch_queue: Arc::new(Mutex::new(LaunchQueueState::default())),
            shutdown_watch: Arc::new(Mutex::new(crate::shutdown_watch::ShutdownWatch::default())),
            thumbnail_stop: ThumbnailStopSignal::new(),
            reader_thread: None,
            event_thread: None,
            thumbnail_thread: None,
            printer_watcher: None,
            pending_restore_swap_guard: None,
                log_path: None,
        },
    );
    assert!(
        update_vm_setting_for_state(id, "host_3d_backend", "auto", &state)
            .unwrap_err()
            .contains("Shut down this Mac")
    );
    assert!(
        update_vm_setting_for_state(id, "auto_confirm_repair", "false", &state)
            .unwrap_err()
            .contains("Shut down this Mac")
    );
    let still_unchanged = crate::vm::get_profile(id).unwrap();
    assert_eq!(still_unchanged.host_3d_backend.as_deref(), Some("cpu"));
    assert_eq!(still_unchanged.auto_confirm_repair, Some(true));

    // Machine type can be updated while running without mutating the running identity,
    // and any caller-supplied NS_MACHINE_FORM_FACTOR override is scrubbed before launch.
    let mut scrubbed =
        HashMap::from([("NS_MACHINE_FORM_FACTOR".to_string(), "laptop".to_string())]);
    crate::machine_type::scrub_env(&mut scrubbed);
    assert!(scrubbed.is_empty());
    update_vm_setting_for_state(id, "machine_type", "laptop", &state).unwrap();
    assert_eq!(
        crate::vm::get_profile(id).unwrap().machine_type.as_deref(),
        Some("laptop")
    );
    {
        let mut rv_map = state.running.lock().unwrap();
        let rv = rv_map.get_mut(id).unwrap();
        rv.resolved_machine_type = Some("desktop".to_string());
    }
    update_vm_setting_for_state(id, "machine_type", "auto", &state).unwrap();
    assert_eq!(
        crate::vm::get_profile(id).unwrap().machine_type.as_deref(),
        Some("auto")
    );
    assert_eq!(
        state
            .running
            .lock()
            .unwrap()
            .get(id)
            .unwrap()
            .resolved_machine_type
            .as_deref(),
        Some("desktop")
    );

    let mut rv = state.running.lock().unwrap().remove(id).unwrap();
    let _ = rv.child.wait();
    drop(rv);
    let _ = fs::remove_dir_all(&root);
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn rage128_can_follow_but_r100_stays_fixed() {
    assert!(
        validate_display_setting_combination("ati_graphics", "true", false, Some("true"),).is_ok()
    );
    assert!(validate_display_setting_combination("dynamic_resize", "true", true, None,).is_err());
    assert!(
        validate_display_setting_combination("ati_graphics", "true", false, Some("false"),).is_ok()
    );
    assert!(validate_display_setting_combination("dynamic_resize", "true", false, None,).is_ok());
}

#[test]
fn sheepssl_setting_stores_three_choices_and_automatic_is_no_key() {
    for value in ["auto", "on", "off"] {
        assert!(
            super::validate_vm_setting_value("sheepssl", value).is_ok(),
            "{value}"
        );
    }
    for value in [
        "",
        "true",
        "false",
        "ON",
        "on\nnonet true",
        "off extra",
        "default",
    ] {
        assert!(
            super::validate_vm_setting_value("sheepssl", value).is_err(),
            "{value:?}"
        );
    }
    let mut prefs = crate::prefs::PrefsFile::parse(
        "ether slirp\nethernet_adapter host-call\nnoclipboard true\nsheepssl on\nsheepssl off\n",
    );
    for (value, stored) in [
        ("on", Some("on")),
        ("auto", None),
        ("off", Some("off")),
        ("auto", None),
        ("on", Some("on")),
    ] {
        apply_vm_setting_policy(&mut prefs, "newworld", "sheepssl", value);
        let saved = crate::prefs::PrefsFile::parse(&prefs.serialize());
        assert_eq!(
            saved.get_all("sheepssl"),
            stored.into_iter().collect::<Vec<_>>(),
            "{value}"
        );
        assert!(!prefs.serialize().contains("sheepssl auto"));
        assert_eq!(saved.get("noclipboard"), Some("true"));
        assert_eq!(saved.get("ether"), Some("slirp"));
        assert_eq!(saved.get("ethernet_adapter"), Some("host-call"));
    }
}

#[test]
fn sheepssl_simplify_setting_is_its_own_tri_state_and_needs_nat_and_a_simplifier_engine() {
    // #47: stored like `sheepssl` (Automatic = no key) and independent of it.
    for value in ["auto", "on", "off"] {
        assert!(
            super::validate_vm_setting_value("sheepssl_simplify", value).is_ok(),
            "{value}"
        );
    }
    for value in ["", "true", "false", "ON", "on\nnonet true", "simplified"] {
        assert!(
            super::validate_vm_setting_value("sheepssl_simplify", value).is_err(),
            "{value:?}"
        );
    }
    let mut prefs =
        crate::prefs::PrefsFile::parse("ether slirp\nsheepssl off\nsheepssl_simplify on\n");
    for (value, stored) in [("off", Some("off")), ("auto", None), ("on", Some("on"))] {
        apply_vm_setting_policy(&mut prefs, "newworld", "sheepssl_simplify", value);
        let saved = crate::prefs::PrefsFile::parse(&prefs.serialize());
        assert_eq!(
            saved.get_all("sheepssl_simplify"),
            stored.into_iter().collect::<Vec<_>>(),
            "{value}"
        );
        assert_eq!(
            saved.get_all("sheepssl"),
            vec!["off"],
            "the SheepSSL choice is untouched"
        );
    }
    let check = |text: &str, value: &str, built: bool| {
        super::check_sheepssl_simplify_enable(value, &crate::prefs::PrefsFile::parse(text), || {
            built
        })
    };
    assert!(check("ether slirp\n", "on", true).is_ok());
    // A saved SheepSSL Off does not block it: the choice waits for SheepSSL to return.
    assert!(check("ether slirp\nsheepssl off\n", "on", true).is_ok());
    for text in ["ether vde\n", "", "ether slirp\nnonet true\n"] {
        assert_eq!(
            check(text, "on", true),
            Err(super::SHEEPSSL_NEEDS_NAT.into()),
            "{text:?}"
        );
        assert!(check(text, "off", false).is_ok(), "{text:?}");
        assert!(check(text, "auto", false).is_ok(), "{text:?}");
    }
    assert_eq!(
        check("ether slirp\n", "on", false),
        Err(super::SHEEPSSL_SIMPLIFY_NOT_BUILT.into())
    );
    assert_eq!(super::SHEEPSSL_SIMPLIFY_ENV, "NS_SHEEPSSL_SIMPLIFY");
}

#[test]
fn sheepssl_explicit_on_needs_internet_nat_and_a_sheepssl_engine() {
    let check = |text: &str, value: &str, built: bool| {
        super::check_sheepssl_enable(value, &crate::prefs::PrefsFile::parse(text), || built)
    };
    assert!(check("ether slirp\n", "on", true).is_ok());
    for adapter in ["gmac", "host-call"] {
        assert!(check(
            &format!("ether slirp\nethernet_adapter {adapter}\n"),
            "on",
            true
        )
        .is_ok());
    }
    // None (explicit empty), VDE, absent networking, and networking disabled with `nonet`.
    for text in [
        "ether \n",
        "ether vde\n",
        "ether vde:/tmp/switch\n",
        "",
        "ether slirp\nnonet true\n",
    ] {
        assert_eq!(
            check(text, "on", true),
            Err(super::SHEEPSSL_NEEDS_NAT.into()),
            "{text:?}"
        );
        // Off (the e2e pin) and Automatic stay possible, so a saved On is never stranded.
        assert!(check(text, "off", false).is_ok(), "{text:?}");
        assert!(check(text, "auto", false).is_ok(), "{text:?}");
    }
    assert_eq!(
        check("ether slirp\n", "on", false),
        Err(super::SHEEPSSL_NOT_BUILT.into())
    );
    // The engine is only scanned when the answer matters.
    let probed = std::cell::Cell::new(false);
    let pf = crate::prefs::PrefsFile::parse("ether vde\n");
    assert!(super::check_sheepssl_enable("off", &pf, || {
        probed.set(true);
        true
    })
    .is_ok());
    assert!(super::check_sheepssl_enable("on", &pf, || {
        probed.set(true);
        true
    })
    .is_err());
    assert!(!probed.get());
}

#[test]
fn leaving_internet_nat_keeps_a_saved_sheepssl_and_the_adapter() {
    for choice in ["on", "off"] {
        let mut prefs = crate::prefs::PrefsFile::parse(&format!(
            "ether slirp\nethernet_adapter host-call\nfastappletalk true\nsheepssl {choice}\n"
        ));
        for ether in ["vde", "", "vde:/tmp/switch", "slirp"] {
            apply_vm_setting_policy(&mut prefs, "newworld", "ether", ether);
            prefs = crate::prefs::PrefsFile::parse(&prefs.serialize());
            assert_eq!(prefs.get("sheepssl"), Some(choice), "ether {ether:?}");
            assert_eq!(
                prefs.get("ethernet_adapter"),
                Some("host-call"),
                "ether {ether:?}"
            );
            assert_eq!(
                super::sheepssl_network_allowed(&prefs),
                ether == "slirp",
                "ether {ether:?}"
            );
        }
    }
}

#[test]
fn ethernet_adapter_roundtrip_preserves_the_connection() {
    let pef = crate::native_launcher::find_ethernet_pci_pef().unwrap();
    let mut prefs =
        crate::prefs::PrefsFile::parse("ether vde:/private/switch\nfastappletalk false\n");
    let mut vars = std::collections::HashMap::new();
    super::apply_ethernet_adapter(prefs.get("ethernet_adapter"), true, Some(&pef), &mut vars)
        .unwrap();
    assert!(vars.is_empty());
    apply_vm_setting_policy(&mut prefs, "newworld", "ethernet_adapter", "host-call");
    super::apply_ethernet_adapter(prefs.get("ethernet_adapter"), true, Some(&pef), &mut vars)
        .unwrap();
    assert_eq!(vars["NS_2853_ETHER_NDRV"], "1");
    assert_eq!(vars["NS_2853_GUEST_IMPORTS"], "1");
    assert!(std::path::Path::new(&vars["NS_2853_PCI_PEF"]).is_file());
    apply_vm_setting_policy(&mut prefs, "newworld", "ethernet_adapter", "gmac");
    super::apply_ethernet_adapter(prefs.get("ethernet_adapter"), true, Some(&pef), &mut vars)
        .unwrap();
    assert!(vars.is_empty());
    assert_eq!(prefs.get("ether"), Some("vde:/private/switch"));
    assert_eq!(prefs.get("fastappletalk"), Some("false"));
}

#[test]
fn ethernet_adapter_admission_checks_profile_and_resolved_rom() {
    let mut profile =
        profile_from_json(serde_json::json!({"storage_topology":"native-separate-v1"}));
    assert!(super::host_call_supported(&profile, Some("v02.28"), true));
    assert!(!super::host_call_supported(&profile, Some("v02.27"), true));
    assert!(!super::host_call_supported(&profile, None, true));
    assert!(!super::host_call_supported(&profile, Some("v02.28"), false));
    profile.os_target = Some("macos921".into());
    assert!(!super::host_call_supported(&profile, Some("v02.28"), true));
    profile.os_target = None;
    profile.system_architecture = Some("newclassic".into());
    assert!(!super::host_call_supported(&profile, Some("v02.28"), true));
    profile.system_architecture = None;
    profile.storage_topology = None;
    assert!(!super::host_call_supported(&profile, Some("v02.28"), true));
}

#[test]
fn ethernet_adapter_refuses_incomplete_launch_without_setting_driver_flags() {
    let root = std::env::temp_dir().join(format!("ethernet-adapter-{}", std::process::id()));
    let dir = root.join("ether-ndrv");
    std::fs::create_dir_all(&dir).unwrap();
    let pef = dir.join("ethernet-pci.pef");
    let mut vars: HashMap<String, String> = super::ETHERNET_ADAPTER_ENV
        .map(|k| (k.to_string(), "stale".into()))
        .into();
    let choose = |supported, p: Option<&Path>, vars: &mut HashMap<String, String>| {
        super::apply_ethernet_adapter(Some("host-call"), supported, p, vars)
    };
    assert!(choose(false, Some(&pef), &mut vars)
        .unwrap_err()
        .contains("Coherent"));
    assert!(vars.is_empty());
    vars.insert("NS_NW_GMAC".into(), "0".into());
    assert!(choose(true, Some(&pef), &mut vars)
        .unwrap_err()
        .contains("PCI device"));
    vars.clear();
    assert!(choose(true, None, &mut vars)
        .unwrap_err()
        .contains("reinstall"));
    let mut damaged = vec![0; 12964];
    damaged[..12].copy_from_slice(b"Joy!peffpwpc");
    std::fs::write(&pef, damaged).unwrap();
    assert!(choose(true, Some(&pef), &mut vars)
        .unwrap_err()
        .contains("reinstall"));
    assert!(vars.is_empty());
    std::fs::remove_dir_all(root).unwrap();
}

#[test]
fn quarantine_target_resolves_helper_app_bundle_and_keeps_plain_binaries() {
    let helper_bin = Path::new(
            "/Applications/SheepStation.app/Contents/Helpers/SheepStation Machine.app/Contents/MacOS/SheepShaver",
        );
    assert_eq!(
        super::quarantine_target(helper_bin),
        Path::new("/Applications/SheepStation.app/Contents/Helpers/SheepStation Machine.app"),
    );

    let plain_bin = Path::new("/Users/dev/macemu/SheepShaver/src/Unix/SheepShaver");
    assert_eq!(super::quarantine_target(plain_bin), plain_bin);

    let legacy_bundled = Path::new("/Applications/SheepStation.app/Contents/MacOS/SheepShaver");
    assert_eq!(super::quarantine_target(legacy_bundled), legacy_bundled);
}

#[test]
fn newworld_vde_selection_restores_compatible_appletalk_discovery() {
    let mut pf =
        crate::prefs::PrefsFile::parse("machine newworld\nether slirp\nfastappletalk true\n");

    apply_vm_setting_policy(&mut pf, "newworld", "ether", "vde");

    assert_eq!(pf.get("ether"), Some("vde"));
    assert_eq!(pf.get("fastappletalk"), Some("false"));

    apply_vm_setting_policy(&mut pf, "newworld", "fastappletalk", "true");
    assert_eq!(pf.get("fastappletalk"), Some("true"));
}

#[test]
fn acceptance_cli_requires_explicit_values_and_parses_repeated_env() {
    let args = vec![
        "launch".to_string(),
        "--library".to_string(),
        "/tmp/isolated".to_string(),
        "--env".to_string(),
        "NS_UI_DUMP_DIR=/tmp/ui".to_string(),
        "--env".to_string(),
        "NS_INPUT_LOCKOUT=1".to_string(),
    ];
    assert_eq!(acceptance_arg(&args, "--library").unwrap(), "/tmp/isolated");
    assert!(acceptance_arg(&args, "--id").is_err());
    let env = acceptance_env(&args).unwrap();
    assert_eq!(
        env.get("NS_UI_DUMP_DIR").map(String::as_str),
        Some("/tmp/ui")
    );
    assert_eq!(env.get("NS_INPUT_LOCKOUT").map(String::as_str), Some("1"));
}

#[test]
fn newworld_commands_pin_the_product_launch_contract() {
    let mut overlays = HashMap::new();
    overlays.insert("NS_JIT_VERIFY".to_string(), "1".to_string());

    let boot = build_newworld_boot_command(
        "/bin/SheepShaver",
        "/tmp/Test Mac.sheepvm/logs/disposable-media.dsk",
        Path::new("/tmp/Test Mac.sheepvm"),
        Some(&overlays),
    )
    .unwrap();
    assert_eq!(boot.get_program(), "/bin/SheepShaver");
    let boot_args: Vec<_> = boot
        .get_args()
        .map(|arg| arg.to_string_lossy().into_owned())
        .collect();
    assert_eq!(boot_args, ["--config", "/tmp/Test Mac.sheepvm/prefs"]);
    assert_eq!(
        boot.get_current_dir(),
        Some(Path::new("/tmp/Test Mac.sheepvm"))
    );
    for (key, expected) in [
        ("HOME", "/tmp/Test Mac.sheepvm"),
        (
            "NS_M18_ATA_IMAGE",
            "/tmp/Test Mac.sheepvm/logs/disposable-media.dsk",
        ),
        ("NS_M18_ATAPI_DEVICE", "1"),
        (
            "NS_RPC_DISCOVERY_FILE",
            "/tmp/Test Mac.sheepvm/rpc_socket",
        ),
        ("NS_CONSOLE_MANAGED", "1"),
        ("NS_SDL_HIDE_WINDOW", "0"),
        ("NS_SHEEP_BOOT_NO_TOKEN", "1"),
        ("NS_JIT_VERIFY", "1"),
    ] {
        assert!(boot.get_envs().any(|(actual, value)| {
            actual == key && value == Some(std::ffi::OsStr::new(expected))
        }), "missing {key}={expected}");
    }
}

#[test]
fn newworld_persistent_boot_points_directly_at_the_combined_disk_no_media_copy() {
    let mut overlays = HashMap::new();
    overlays.insert("NS_JIT_VERIFY".to_string(), "1".to_string());

    let boot = build_newworld_persistent_boot_command(
        "/bin/SheepShaver",
        "/tmp/Test Mac.sheepvm/combined.dsk",
        Some("/tmp/runtime.iso"),
        7,
        Path::new("/tmp/Test Mac.sheepvm"),
        Some(&overlays),
    )
    .unwrap();
    assert_eq!(boot.get_program(), "/bin/SheepShaver");
    let boot_args: Vec<_> = boot
        .get_args()
        .map(|arg| arg.to_string_lossy().into_owned())
        .collect();
    assert_eq!(boot_args, ["--config", "/tmp/Test Mac.sheepvm/prefs"]);
    for (key, expected) in [
        ("NS_M18_ATA_IMAGE", "/tmp/Test Mac.sheepvm/combined.dsk"),
        (
            "NS_M18_OFCI_BOOTPATH",
            "/pci/mac-io/ata-3/ata-disk@0:7",
        ),
        ("NS_M18_DEV_ATA", "1"),
        ("NS_M18_ATAPI_DEVICE", "1"),
        ("NS_M18_ATAPI_IMAGE", "/tmp/runtime.iso"),
        ("NS_JIT_VERIFY", "1"),
    ] {
        assert!(boot.get_envs().any(|(actual, value)| {
            actual == key && value == Some(std::ffi::OsStr::new(expected))
        }), "missing {key}={expected}");
    }
}

#[test]
fn native_newworld_commands_use_first_class_storage_arguments() {
    let dir = Path::new("/tmp/Test Native Mac.sheepvm");
    let install = build_native_newworld_command(
        "/bin/SheepShaver",
        Some("/tmp/Mac OS 9.2.2.iso"),
        Some("/tmp/Test Native Mac.sheepvm/system.dsk"),
        None,
        None,
        dir,
        None,
    )
    .unwrap();
    assert_eq!(install.get_program(), "/bin/SheepShaver");
    let has_env = |cmd: &std::process::Command, key: &str, expected: &str| {
        cmd.get_envs()
            .any(|(k, v)| k == key && v == Some(std::ffi::OsStr::new(expected)))
    };
    assert!(has_env(&install, "NS_M18_ATAPI_IMAGE", "/tmp/Mac OS 9.2.2.iso"));
    assert!(has_env(
        &install,
        "NS_M18_ATA_SLAVE_IMAGE",
        "/tmp/Test Native Mac.sheepvm/system.dsk"
    ));
    assert!(!install
        .get_envs()
        .any(|(k, _)| k == "NS_M18_ATA_SLAVE_REMOVABLE"));
    assert!(
        !install
            .get_envs()
            .any(|(k, _)| k == "NS_M18_ATAPI_DEVICE"),
        "installer launch must keep ATAPI on device 0 so it does not collide with target on device 1"
    );
    assert!(has_env(
        &install,
        "NS_RPC_DISCOVERY_FILE",
        "/tmp/Test Native Mac.sheepvm/rpc_socket"
    ));
    assert!(has_env(&install, "NS_CONSOLE_MANAGED", "1"));

    for partition in [6, 8] {
        let setup = build_native_newworld_command_with_transport(
            "/bin/SheepShaver",
            Some("/tmp/Mac OS 9.2.2.iso"),
            Some("/tmp/Test Native Mac.sheepvm/system.dsk"),
            None,
            None,
            Some(crate::supervisor::NativeBootPath::Os93Installer(partition)),
            dir,
            false,
            None,
            crate::vm::ConsoleTransport::Sdl3,
            "Test Mac",
            None,
        )
        .unwrap();
        assert!(has_env(&setup, "NS_M18_ATA_IMAGE", "/tmp/Test Native Mac.sheepvm/system.dsk"));
        assert!(!setup.get_envs().any(|(k, _)| k == "NS_M18_ATA_SLAVE_IMAGE"));
        assert!(has_env(&setup, "NS_M18_ATAPI_IMAGE", "/tmp/Mac OS 9.2.2.iso"));
        assert!(has_env(&setup, "NS_M18_ATAPI_DEVICE", "1"));
        assert!(has_env(&setup, "NS_M18_OFCI_BOOTPATH", &format!("/pci/mac-io/ata-3/atapi-disk@1:{partition}")));
    }

    let target = build_native_newworld_command(
        "/bin/SheepShaver",
        None,
        None,
        Some("/tmp/Test Native Mac.sheepvm/system.dsk"),
        None,
        dir,
        None,
    )
    .unwrap();
    assert!(has_env(
        &target,
        "NS_M18_ATA_IMAGE",
        "/tmp/Test Native Mac.sheepvm/system.dsk"
    ));
    assert!(has_env(&target, "NS_M18_ATAPI_DEVICE", "1"));
    assert!(!target.get_envs().any(|(k, _)| k == "NS_M18_ATAPI_IMAGE"));
    assert!(has_env(
        &target,
        "NS_RPC_DISCOVERY_FILE",
        "/tmp/Test Native Mac.sheepvm/rpc_socket"
    ));

    let exchange = build_native_newworld_command(
        "/bin/SheepShaver",
        None,
        None,
        Some("/tmp/Test Native Mac.sheepvm/system.dsk"),
        Some("/tmp/Test Native Mac.sheepvm/exchange.dsk"),
        dir,
        None,
    )
    .unwrap();
    assert!(has_env(
        &exchange,
        "NS_M18_ATA_SLAVE_IMAGE",
        "/tmp/Test Native Mac.sheepvm/exchange.dsk"
    ));
    assert!(has_env(&exchange, "NS_M18_ATA_SLAVE_REMOVABLE", "1"));
    assert!(!exchange
        .get_envs()
        .any(|(k, _)| k == "NS_M18_ATAPI_DEVICE"));
}

#[test]
fn installed_native_newworld_command_respects_atapi_vs_slave_device1_topology() {
    let profile = shared_owner_app_profile(serde_json::json!({}));
    let pf = crate::prefs::PrefsFile::parse("extfs /tmp/owned-shared\n");
    let rom = rom_receipt_fixture().selection;
    let vars = super::media_rom_env(&rom).unwrap();

    let with_optical = super::build_installed_native_newworld_command_with_transport(
        "/bin/SheepShaver",
        Some("/tmp/runtime.iso"),
        "/tmp/test.sheepvm/system.dsk",
        None,
        Path::new("/tmp/test.sheepvm"),
        &profile,
        &pf,
        Some(&rom),
        &vars,
        &HashMap::new(),
        false,
        crate::vm::ConsoleTransport::Sdl3,
        "Test Mac",
        None,
    )
    .unwrap();
    assert!(with_optical.get_envs().any(|(k, v)| {
        k == "NS_M18_ATAPI_DEVICE" && v == Some(std::ffi::OsStr::new("1"))
    }));
    assert!(with_optical.get_envs().any(|(k, v)| {
        k == "NS_M18_ATAPI_IMAGE" && v == Some(std::ffi::OsStr::new("/tmp/runtime.iso"))
    }));

    let with_exchange = super::build_installed_native_newworld_command_with_transport(
        "/bin/SheepShaver",
        None,
        "/tmp/test.sheepvm/system.dsk",
        Some("/tmp/test.sheepvm/exchange.dsk"),
        Path::new("/tmp/test.sheepvm"),
        &profile,
        &pf,
        Some(&rom),
        &vars,
        &HashMap::new(),
        false,
        crate::vm::ConsoleTransport::Sdl3,
        "Test Mac",
        None,
    )
    .unwrap();
    assert!(!with_exchange
        .get_envs()
        .any(|(k, _)| k == "NS_M18_ATAPI_DEVICE"));
    assert!(with_exchange.get_envs().any(|(k, v)| {
        k == "NS_M18_ATA_SLAVE_IMAGE"
            && v == Some(std::ffi::OsStr::new("/tmp/test.sheepvm/exchange.dsk"))
    }));
}

fn shared_owner_app_profile(extra: serde_json::Value) -> super::VmProfile {
    let mut fields = serde_json::json!({
        "storage_topology": "native-separate-v1",
        "system_disk": "/tmp/test.sheepvm/system.dsk",
        "disk_paths": ["/tmp/test.sheepvm/system.dsk"],
        "newworld_boot_role": "installed",
        "os_target": "macos922"
    });
    fields
        .as_object_mut()
        .unwrap()
        .extend(extra.as_object().unwrap().clone());
    profile_from_json(fields)
}

/// Pins the app's single-owner default for this test thread, so the eligibility rules do
/// not depend on the shipped value (on since #38; it was off after #29 golden).
struct OwnerDefault;
impl OwnerDefault {
    fn pinned(value: bool) -> Self {
        super::SINGLE_DISK_OWNER_DEFAULT_OVERRIDE.with(|cell| cell.set(Some(value)));
        Self
    }
}
impl Drop for OwnerDefault {
    fn drop(&mut self) {
        super::SINGLE_DISK_OWNER_DEFAULT_OVERRIDE.with(|cell| cell.set(None));
    }
}

fn shared_owner_app_env(rom: &super::vm::MediaRom) -> HashMap<String, String> {
    let mut vars = super::media_rom_env(rom).unwrap();
    vars.insert("NS_M18_DISK_CLASSIC".into(), "1".into());
    vars
}

fn shared_owner_app_command(
    profile: &super::VmProfile,
    pf: &crate::prefs::PrefsFile,
    rom: Option<&super::vm::MediaRom>,
    explicit: &HashMap<String, String>,
    inherited: &HashMap<String, String>,
) -> std::process::Command {
    super::build_installed_native_newworld_command_with_transport(
        "/bin/SheepShaver",
        Some("/tmp/runtime.iso"),
        "/tmp/test.sheepvm/system.dsk",
        Some("/tmp/test.sheepvm/exchange.dsk"),
        Path::new("/tmp/test.sheepvm"),
        profile,
        pf,
        rom,
        explicit,
        inherited,
        false,
        crate::vm::ConsoleTransport::Sdl3,
        "Test Mac",
        None,
    )
    .unwrap()
}

fn shared_owner_app_values(command: &std::process::Command) -> Vec<String> {
    command
        .get_envs()
        .filter_map(|(key, value)| {
            if key == super::SINGLE_DISK_OWNER_ENV {
                value.map(|v| v.to_string_lossy().into_owned())
            } else {
                None
            }
        })
        .collect()
}

#[test]
fn single_owner_default_is_on_and_explicit_values_are_honoured() {
    // #38: the owner no longer needs unit 62 (it takes a free unit and the engine falls back
    // to the classic path if it cannot), so the shipped default is on again. The override
    // must not be set here: this test reads the real shipped value.
    assert!(super::SINGLE_DISK_OWNER_APP_DEFAULT);
    assert!(super::single_disk_owner_app_default());
    let rom = rom_receipt_fixture().selection;
    let profile = shared_owner_app_profile(serde_json::json!({}));
    let pf = crate::prefs::PrefsFile::parse("extfs /tmp/owned-shared\n");
    let vars = shared_owner_app_env(&rom);
    let none: Vec<String> = Vec::new();
    // Eligible Mac, nothing supplied: the shipped default opts in once.
    assert_eq!(
        shared_owner_app_values(&shared_owner_app_command(
            &profile,
            &pf,
            Some(&rom),
            &vars,
            &HashMap::new()
        )),
        ["1"]
    );
    // Explicit 0 still opts out; explicit 1 still opts in.
    for value in ["0", "1"] {
        let mut explicit = vars.clone();
        explicit.insert(super::SINGLE_DISK_OWNER_ENV.into(), value.into());
        assert_eq!(
            shared_owner_app_values(&shared_owner_app_command(
                &profile,
                &pf,
                Some(&rom),
                &explicit,
                &HashMap::new()
            )),
            [value]
        );
    }
    // An inherited parent 0 also beats the default.
    let inherited = HashMap::from([(super::SINGLE_DISK_OWNER_ENV.to_string(), "0".to_string())]);
    assert_eq!(
        shared_owner_app_values(&shared_owner_app_command(
            &profile,
            &pf,
            Some(&rom),
            &vars,
            &inherited
        )),
        ["0"]
    );
    // With the default pinned off (the #29 rc.1 policy), nothing is generated, but an
    // explicit opt-in is still honoured.
    let _default_off = OwnerDefault::pinned(false);
    assert_eq!(
        shared_owner_app_values(&shared_owner_app_command(
            &profile,
            &pf,
            Some(&rom),
            &vars,
            &HashMap::new()
        )),
        none
    );
    let mut explicit = vars.clone();
    explicit.insert(super::SINGLE_DISK_OWNER_ENV.into(), "1".into());
    assert_eq!(
        shared_owner_app_values(&shared_owner_app_command(
            &profile,
            &pf,
            Some(&rom),
            &explicit,
            &HashMap::new()
        )),
        ["1"]
    );
}

#[test]
fn shared_owner_app_connected_empty_and_startup_work_emit_one_wrapper_optin() {
    let _default_on = OwnerDefault::pinned(true);
    let rom = rom_receipt_fixture().selection;
    let inherited = HashMap::new();
    for work in [false, true] {
        let profile = shared_owner_app_profile(if work {
            serde_json::json!({
                "writable_volumes": [writable_volume_json("work-disk", "/tmp/owned-work.dsk", serde_json::json!({}))]
            })
        } else {
            serde_json::json!({})
        });
        // Start from only the resolved ROM env so this also verifies apply_writable_volumes_env
        // arms NS_M18_DISK_CLASSIC=1 for both empty and startup Work launches.
        let mut vars = super::media_rom_env(&rom).unwrap();
        apply_writable_volumes_env("test.sheepvm", &profile, &mut vars);
        let command = shared_owner_app_command(
            &profile,
            &crate::prefs::PrefsFile::parse("extfs /tmp/owned-shared\n"),
            Some(&rom),
            &vars,
            &inherited,
        );
        assert_eq!(shared_owner_app_values(&command), ["1"]);
        assert_eq!(command.get_program(), std::ffi::OsStr::new("/bin/SheepShaver"));
        let args: Vec<_> = command
            .get_args()
            .map(|a| a.to_string_lossy().into_owned())
            .collect();
        assert_eq!(args, ["--config", "/tmp/test.sheepvm/prefs"]);
        let has_env = |name: &str, expected: &str| {
            command.get_envs().any(|(key, value)| {
                key == name && value == Some(std::ffi::OsStr::new(expected))
            })
        };
        assert!(has_env("NS_M18_ATAPI_IMAGE", "/tmp/runtime.iso"));
        assert!(has_env("NS_M18_ATA_IMAGE", "/tmp/test.sheepvm/system.dsk"));
        assert!(has_env("NS_M18_ATA_SLAVE_IMAGE", "/tmp/test.sheepvm/exchange.dsk"));
        assert!(has_env("NS_M18_ATA_SLAVE_REMOVABLE", "1"));
        assert!(has_env("NS_M18_DISK_CLASSIC", "1"));
        assert_eq!(
            has_env("NS_M18_DISK_CLASSIC_IMAGE", "/tmp/owned-work.dsk"),
            work
        );
        assert!(has_env("NS_SHEEP_ROM_NEWWORLD_922", "/cache/rom"));
    }
}

#[test]
fn shared_owner_app_disconnect_and_reconnect_use_current_enforced_prefs() {
    let _default_on = OwnerDefault::pinned(true);
    let profile = shared_owner_app_profile(serde_json::json!({}));
    let rom = rom_receipt_fixture().selection;
    let vars = shared_owner_app_env(&rom);
    let inherited = HashMap::new();
    for (text, expected) in [
        ("extfs /tmp/owned-shared\n", vec!["1"]),
        ("extfs false\n", vec![]),
        ("", vec![]),
        ("extfs\n", vec![]),
        ("extfs /tmp/owned-shared\n", vec!["1"]),
        ("extfs /tmp/a\nextfs /tmp/b\n", vec![]),
    ] {
        let command = shared_owner_app_command(
            &profile,
            &crate::prefs::PrefsFile::parse(text),
            Some(&rom),
            &vars,
            &inherited,
        );
        assert_eq!(
            shared_owner_app_values(&command),
            expected,
            "prefs={text:?}"
        );
    }
}

#[test]
fn shared_owner_app_explicit_then_parent_then_default_precedence_preserves_optouts() {
    let _default_on = OwnerDefault::pinned(true);
    let profile = shared_owner_app_profile(serde_json::json!({}));
    let pf = crate::prefs::PrefsFile::parse("extfs /tmp/owned-shared\n");
    let rom = rom_receipt_fixture().selection;
    for (explicit_value, inherited_value, expected) in [
        (None, None, "1"),
        (Some("0"), None, "0"),
        (None, Some("0"), "0"),
        (None, Some(""), ""),
        (Some("0"), Some("1"), "0"),
        (Some("1"), Some("0"), "1"),
        (None, Some("1"), "1"),
        (Some(""), Some("1"), ""),
    ] {
        let mut vars = shared_owner_app_env(&rom);
        let mut inherited = HashMap::new();
        if let Some(value) = explicit_value {
            vars.insert(super::SINGLE_DISK_OWNER_ENV.into(), value.into());
        }
        if let Some(value) = inherited_value {
            inherited.insert(super::SINGLE_DISK_OWNER_ENV.into(), value.into());
        }
        let command = shared_owner_app_command(&profile, &pf, Some(&rom), &vars, &inherited);
        assert_eq!(shared_owner_app_values(&command), [expected]);
    }
    for key in ["NS_M18_DISK_CLASSIC", "NS_EXTFS_DISK_UNIT62"] {
        let mut vars = shared_owner_app_env(&rom);
        vars.insert(key.into(), "0".into());
        assert!(shared_owner_app_values(&shared_owner_app_command(
            &profile,
            &pf,
            Some(&rom),
            &vars,
            &HashMap::new()
        ))
        .is_empty());
        // An explicit owner=1 is retained, but cannot override the engine's policy guard.
        vars.insert(super::SINGLE_DISK_OWNER_ENV.into(), "1".into());
        assert_eq!(
            shared_owner_app_values(&shared_owner_app_command(
                &profile,
                &pf,
                Some(&rom),
                &vars,
                &HashMap::new()
            )),
            ["1"]
        );
        let inherited = HashMap::from([(key.into(), "0".into())]);
        let mut vars = shared_owner_app_env(&rom);
        vars.remove(key); // no per-launch winner: the inherited policy must control
        assert!(shared_owner_app_values(&shared_owner_app_command(
            &profile,
            &pf,
            Some(&rom),
            &vars,
            &inherited
        ))
        .is_empty());
        // An empty per-launch entry is omitted by the generic command builder, so the
        // child still inherits the parent's opt-out; do not generate an opt-in.
        vars.insert(key.into(), String::new());
        if key == "NS_M18_DISK_CLASSIC" {
            vars.insert(
                "NS_M18_DISK_CLASSIC_IMAGE".into(),
                "/tmp/owned-work.dsk".into(),
            );
        }
        assert!(shared_owner_app_values(&shared_owner_app_command(
            &profile,
            &pf,
            Some(&rom),
            &vars,
            &inherited
        ))
        .is_empty());
    }
    for off in ["off", "FALSE", "No"] {
        let mut vars = shared_owner_app_env(&rom);
        vars.insert("NS_EXTFS_DISK_UNIT62".into(), off.into());
        assert!(shared_owner_app_values(&shared_owner_app_command(
            &profile,
            &pf,
            Some(&rom),
            &vars,
            &HashMap::new()
        ))
        .is_empty());
    }
}

#[test]
fn shared_owner_app_does_not_generate_optin_outside_the_exact_installed_contract() {
    let _default_on = OwnerDefault::pinned(true);
    let rom = rom_receipt_fixture().selection;
    let pf = crate::prefs::PrefsFile::parse("extfs /tmp/owned-shared\n");
    let vars = shared_owner_app_env(&rom);
    for extra in [
        serde_json::json!({"newworld_boot_role": "installer"}),
        serde_json::json!({"newworld_boot_role": "target-pending"}),
        serde_json::json!({"newworld_boot_role": null}),
        serde_json::json!({"storage_topology": null}),
        serde_json::json!({"machine_target": "oldworld"}),
        serde_json::json!({"system_architecture": "newclassic"}),
        serde_json::json!({"os_target": "macos921"}),
        serde_json::json!({"os_target": "not-a-supported-target"}),
        serde_json::json!({"system_disk": ""}),
    ] {
        let profile = shared_owner_app_profile(extra.clone());
        assert!(
            shared_owner_app_values(&shared_owner_app_command(
                &profile,
                &pf,
                Some(&rom),
                &vars,
                &HashMap::new()
            ))
            .is_empty(),
            "{extra}"
        );
    }
    let profile = shared_owner_app_profile(serde_json::json!({}));
    let unarmed = super::media_rom_env(&rom).unwrap();
    assert!(shared_owner_app_values(&shared_owner_app_command(
        &profile,
        &pf,
        Some(&rom),
        &unarmed,
        &HashMap::new()
    ))
    .is_empty());
    let mut old_rom = rom.clone();
    old_rom.family = "v02.27".into();
    old_rom.asset = "rom-newworld".into();
    let old_vars = shared_owner_app_env(&old_rom);
    assert!(shared_owner_app_values(&shared_owner_app_command(
        &profile,
        &pf,
        Some(&old_rom),
        &old_vars,
        &HashMap::new()
    ))
    .is_empty());
    // A contradictory launch path/family cannot use cached v02.28 metadata to opt in.
    assert!(shared_owner_app_values(&shared_owner_app_command(
        &profile,
        &pf,
        Some(&rom),
        &old_vars,
        &HashMap::new()
    ))
    .is_empty());
    assert!(shared_owner_app_values(&shared_owner_app_command(
        &profile,
        &pf,
        None,
        &vars,
        &HashMap::new()
    ))
    .is_empty());
}

#[test]
fn shared_owner_app_historical_missing_target_keeps_the_qualified_922_contract() {
    let _default_on = OwnerDefault::pinned(true);
    let rom = rom_receipt_fixture().selection;
    let vars = shared_owner_app_env(&rom);
    let connected = crate::prefs::PrefsFile::parse("extfs /tmp/owned-shared\n");
    let disconnected = crate::prefs::PrefsFile::parse("extfs false\n");
    let mut old_rom = rom.clone();
    old_rom.family = "v02.27".into();
    old_rom.asset = "rom-newworld".into();
    let old_vars = shared_owner_app_env(&old_rom);
    for target in [serde_json::Value::Null, serde_json::json!("")] {
        let profile = shared_owner_app_profile(serde_json::json!({"os_target": target.clone()}));
        assert_eq!(
            shared_owner_app_values(&shared_owner_app_command(
                &profile,
                &connected,
                Some(&rom),
                &vars,
                &HashMap::new()
            )),
            ["1"]
        );
        assert!(shared_owner_app_values(&shared_owner_app_command(
            &profile,
            &disconnected,
            Some(&rom),
            &vars,
            &HashMap::new()
        ))
        .is_empty());
        assert!(shared_owner_app_values(&shared_owner_app_command(
            &profile,
            &connected,
            Some(&old_rom),
            &old_vars,
            &HashMap::new()
        ))
        .is_empty());
        for extra in [
            serde_json::json!({"newworld_boot_role": "target-pending"}),
            serde_json::json!({"system_architecture": "newclassic"}),
            serde_json::json!({"storage_topology": null}),
        ] {
            let mut fields = extra;
            fields["os_target"] = target.clone();
            let excluded = shared_owner_app_profile(fields);
            assert!(shared_owner_app_values(&shared_owner_app_command(
                &excluded,
                &connected,
                Some(&rom),
                &vars,
                &HashMap::new()
            ))
            .is_empty());
        }
        for key in ["NS_M18_DISK_CLASSIC", "NS_EXTFS_DISK_UNIT62"] {
            let mut disabled = vars.clone();
            disabled.insert(key.into(), "0".into());
            assert!(shared_owner_app_values(&shared_owner_app_command(
                &profile,
                &connected,
                Some(&rom),
                &disabled,
                &HashMap::new()
            ))
            .is_empty());
        }
    }
}

#[test]
fn shared_owner_app_conflicting_rom_inputs_cannot_generate_an_optin() {
    let _default_on = OwnerDefault::pinned(true);
    let profile = shared_owner_app_profile(serde_json::json!({}));
    let pf = crate::prefs::PrefsFile::parse("extfs /tmp/owned-shared\n");
    let rom = rom_receipt_fixture().selection;
    let mut vars = shared_owner_app_env(&rom);
    vars.insert("NS_SHEEP_ROM_NEWWORLD".into(), "/tmp/other-rom".into());
    let result = super::build_installed_native_newworld_command_with_transport(
        "/bin/SheepShaver",
        None,
        "/tmp/test.sheepvm/system.dsk",
        None,
        Path::new("/tmp/test.sheepvm"),
        &profile,
        &pf,
        Some(&rom),
        &vars,
        &HashMap::new(),
        false,
        crate::vm::ConsoleTransport::Sdl3,
        "Test",
        None,
    );
    assert!(result
        .unwrap_err()
        .contains("only one NewWorld ROM override"));
    let mut vars = shared_owner_app_env(&rom);
    vars.insert(
        "NS_SHEEP_ROM_NEWWORLD_922".into(),
        "/tmp/unresolved-rom".into(),
    );
    assert!(shared_owner_app_values(&shared_owner_app_command(
        &profile,
        &pf,
        Some(&rom),
        &vars,
        &HashMap::new()
    ))
    .is_empty());
}

#[test]
fn shared_owner_app_does_not_change_preflight_installer_legacy_or_newclassic_builders() {
    let _default_on = OwnerDefault::pinned(true);
    let dir = Path::new("/tmp/test.sheepvm");
    let vars = shared_owner_app_env(&rom_receipt_fixture().selection);
    let commands = [
        build_native_newworld_command(
            "/bin/SheepShaver",
            Some("/tmp/install.iso"),
            Some("/tmp/target.dsk"),
            None,
            None,
            dir,
            Some(&vars),
        )
        .unwrap(),
        build_newworld_boot_command("/bin/SheepShaver", "/tmp/source.iso", dir, Some(&vars))
            .unwrap(),
        build_newworld_persistent_boot_command(
            "/bin/SheepShaver",
            "/tmp/combined.dsk",
            None,
            6,
            dir,
            Some(&vars),
        )
        .unwrap(),
        crate::system_architecture::build_newclassic_boot_command(
            "/bin/SheepShaver",
            "/tmp/system.dsk",
            dir,
            Some(&vars),
        )
        .unwrap(),
        build_direct_emulator_command(
            Path::new("/bin/SheepShaver"),
            dir,
            crate::vm::ConsoleTransport::Sdl3,
            "OldWorld",
        ),
    ];
    for command in commands {
        assert!(shared_owner_app_values(&command).is_empty());
        assert!(!command
            .get_envs()
            .any(|(key, _)| key == super::SINGLE_DISK_OWNER_ENV));
    }
}

/// #39: every app boot runs uncapped via NS_SHEEP_BOOT_NO_TOKEN=1 (no dev-host boot token
/// cap or --admission-wait flag).
#[test]
fn every_app_boot_runs_uncapped_without_dev_host_tokens_and_preflights_do_not() {
    fn argv(command: &std::process::Command) -> Vec<String> {
        command
            .get_args()
            .map(|a| a.to_string_lossy().into_owned())
            .collect()
    }
    fn has_no_token_env(command: &std::process::Command) -> bool {
        command.get_envs().any(|(k, v)| {
            k == crate::boot_admission::UNLOCKED_BOOT_ENV.0
                && v == Some(std::ffi::OsStr::new(
                    crate::boot_admission::UNLOCKED_BOOT_ENV.1,
                ))
        })
    }
    let dir = Path::new("/tmp/Test Native Mac.sheepvm");
    let boots = [
        build_native_newworld_command(
            "/bin/SheepShaver",
            Some("/tmp/i.iso"),
            Some("/tmp/t.dsk"),
            None,
            None,
            dir,
            None,
        )
        .unwrap(),
        build_native_newworld_command(
            "/bin/SheepShaver",
            None,
            None,
            Some("/tmp/s.dsk"),
            None,
            dir,
            None,
        )
        .unwrap(),
        build_newworld_boot_command("/bin/SheepShaver", "/tmp/m.iso", dir, None).unwrap(),
        build_newworld_persistent_boot_command(
            "/bin/SheepShaver",
            "/tmp/c.dsk",
            None,
            1,
            dir,
            None,
        )
        .unwrap(),
        crate::system_architecture::build_newclassic_boot_command(
            "/bin/SheepShaver",
            "/tmp/s.dsk",
            dir,
            None,
        )
        .unwrap(),
    ];
    for boot in &boots {
        assert!(
            has_no_token_env(boot),
            "app boot missing NS_SHEEP_BOOT_NO_TOKEN=1: {:?}",
            argv(boot)
        );
        assert!(
            !argv(boot).iter().any(|a| a == "--admission-wait"),
            "unexpected --admission-wait: {:?}",
            argv(boot)
        );
    }
    let lease = crate::ns_flock::BootFlockLease::acquire_for_app(None).unwrap();
    assert!(lease.uncapped);
}

#[test]
fn newworld_commands_reject_launcher_owned_environment_overrides() {
    for key in [
        "HOME",
        "NS_SLOT_BINARY",
        "NS_M18_ATA_IMAGE",
        "NS_M18_ATA_SLAVE_IMAGE",
        "NS_M18_ATA_SECONDARY_IMAGE",
        "NS_M18_ATAPI_IMAGE",
        "NS_SILICONSHEEP_CONSOLE",
        "NS_CONSOLE_MANAGED",
        "NS_SDL_HIDE_WINDOW",
        "NS_VNC_MACOS_MODIFIERS",
        "NS_CONSOLE_TRANSPORT",
        "NS_CONSOLE_OWNER_PID",
        "NS_M18_ASSET",
        "NS_M18_OFCI_BOOTPATH",
        "NS_NVRAM_NATIVE_WIRE",
        "NS_NVRAM_NATIVE_WIRE_GENESIS",
    ] {
        let overlays = HashMap::from([(key.to_string(), "override".to_string())]);
        let error = build_newworld_boot_command(
            "/bin/SheepShaver",
            "/tmp/source.iso",
            Path::new("/tmp/Test.sheepvm"),
            Some(&overlays),
        )
        .unwrap_err();
        assert!(error.contains("owned by the NewWorld launcher"));
    }
}

#[test]
fn sdl3_transport_commands_set_managed_env_and_omit_siliconsheep_console_and_preserve_vnc() {
    let dir = Path::new("/tmp/Test Sdl3 Mac.sheepvm");
    let commands = [
        build_native_newworld_command_with_transport(
            "/bin/SheepShaver",
            None,
            None,
            Some("/tmp/s.dsk"),
            None,
            None,
            dir,
            false,
            None,
            crate::vm::ConsoleTransport::Sdl3,
            "Mac OS 9.2.2 - Test Mac",
            None,
        )
        .unwrap(),
        build_newworld_boot_command_with_transport(
            "/bin/SheepShaver",
            "/tmp/m.iso",
            None,
            dir,
            false,
            None,
            crate::vm::ConsoleTransport::Sdl3,
            "Mac OS 9.2.2 - Test Mac",
            None,
        )
        .unwrap(),
        build_newworld_persistent_boot_command_with_transport(
            "/bin/SheepShaver",
            "/tmp/c.dsk",
            None,
            1,
            dir,
            false,
            None,
            crate::vm::ConsoleTransport::Sdl3,
            "Mac OS 9.2.2 - Test Mac",
            None,
        )
        .unwrap(),
        crate::system_architecture::build_newclassic_boot_command_with_transport(
            crate::acceptance_cli::console_owner_pid(),
            "/bin/SheepShaver",
            "/tmp/s.dsk",
            dir,
            None,
            crate::vm::ConsoleTransport::Sdl3,
            "Mac OS 9.2.2 - Test Mac",
            None,
        )
        .unwrap(),
    ];
    for command in &commands {
        let envs: HashMap<String, Option<String>> = command
            .get_envs()
            .map(|(k, v)| {
                (
                    k.to_string_lossy().into_owned(),
                    v.map(|val| val.to_string_lossy().into_owned()),
                )
            })
            .collect();
        assert_eq!(envs.get("NS_CONSOLE_MANAGED").and_then(|v| v.as_deref()), Some("1"));
        assert_eq!(
            envs.get("NS_CONSOLE_OWNER_PID").and_then(|v| v.as_deref()),
            Some(std::process::id().to_string().as_str())
        );
        assert_eq!(envs.get("NS_SDL_HIDE_WINDOW").and_then(|v| v.as_deref()), Some("0"));
        assert_eq!(
            envs.get("NS_WINDOW_TITLE").and_then(|v| v.as_deref()),
            Some("Mac OS 9.2.2 - Test Mac")
        );
        assert!(!envs.contains_key("NS_SILICONSHEEP_CONSOLE"));
        assert!(
            !envs.contains_key("NS_SLOT_PRESERVE_VNC_PORT"),
            "SDL3 command must not set NS_SLOT_PRESERVE_VNC_PORT"
        );
    }
}

#[test]
fn direct_emulator_command_preserves_transport_env_vars_after_scrub() {
    let dir = Path::new("/tmp/Direct OldWorld Mac.sheepvm");
    let sdl3_cmd = build_direct_emulator_command(
        Path::new("/bin/SheepShaver"),
        dir,
        crate::vm::ConsoleTransport::Sdl3,
        "Mac OS 8.6 - OldWorld",
    );
    let sdl3_envs: HashMap<String, Option<String>> = sdl3_cmd
        .get_envs()
        .map(|(k, v)| {
            (
                k.to_string_lossy().into_owned(),
                v.map(|s| s.to_string_lossy().into_owned()),
            )
        })
        .collect();
    assert_eq!(
        sdl3_envs
            .get("NS_CONSOLE_MANAGED")
            .and_then(|v| v.as_deref()),
        Some("1")
    );
    assert_eq!(
        sdl3_envs
            .get("NS_SDL_HIDE_WINDOW")
            .and_then(|v| v.as_deref()),
        Some("0")
    );
    assert_eq!(
        sdl3_envs
            .get("NS_CONSOLE_OWNER_PID")
            .and_then(|v| v.as_deref()),
        Some(std::process::id().to_string().as_str())
    );
    assert_eq!(
        sdl3_envs.get("NS_WINDOW_TITLE").and_then(|v| v.as_deref()),
        Some("Mac OS 8.6 - OldWorld")
    );
    assert_eq!(
        sdl3_envs
            .get("NS_SILICONSHEEP_CONSOLE")
            .and_then(|v| v.as_deref()),
        None
    );
}

/// #2681 / #3360: native-NVRAM launch requires native separate storage.
#[test]
fn native_nvram_launch_shape_refuses_unmeasured_combinations() {
    let native = profile_from_json(serde_json::json!({
        "storage_topology": crate::vm::NEWWORLD_STORAGE_NATIVE_SEPARATE_V1,
        "native_nvram_device": "0123456789abcdef0123456789abcdef",
    }));
    assert_eq!(
        native.native_nvram_device.as_deref(),
        Some("0123456789abcdef0123456789abcdef")
    );
    require_native_nvram_launch_shape(&native, None).unwrap();
    let combined = profile_from_json(serde_json::json!({
        "native_nvram_device": "0123456789abcdef0123456789abcdef",
        "active_boot_partition": 7,
    }));
    assert!(require_native_nvram_launch_shape(&combined, None).is_err());
}

/// #2681: a refused native-On launch names both preserved-settings choices;
/// Off and unbound Macs retain their original diagnostic.
#[test]
fn native_nvram_refusal_names_both_remedies_only_where_they_help() {
    let on = profile_from_json(serde_json::json!({
        "storage_topology": crate::vm::NEWWORLD_STORAGE_NATIVE_SEPARATE_V1,
        "native_nvram_device": "0123456789abcdef0123456789abcdef",
    }));
    let message = super::native_nvram_refusal_message(&on, "its NVRAM store is missing.");
    assert!(
        message.starts_with("This Mac's saved PRAM settings can't be used right now"),
        "{message}"
    );
    assert!(message.contains("Mac Settings -> PRAM, turn off Remember PRAM settings"));
    assert!(message.contains("Settings -> PRAM, turn off Remember PRAM settings"));
    assert!(message.contains("keep your saved PRAM"));
    assert!(
        message.contains("Or choose Reset PRAM... to archive the old settings and start fresh.")
    );
    assert!(message.ends_with("Details: its NVRAM store is missing."));
    let mut off = on.clone();
    off.native_nvram_disabled = true;
    assert_eq!(
        super::native_nvram_refusal_message(&off, "marker"),
        "marker"
    );
    let unbound = profile_from_json(serde_json::json!({}));
    assert_eq!(
        super::native_nvram_refusal_message(&unbound, "legacy guard"),
        "legacy guard"
    );
}

#[test]
fn interrupted_nvram_reset_error_points_to_mac_settings_pram() {
    let message = super::format_interrupted_nvram_reset_error("archive move failed");
    assert!(
        message.contains("Retry Reset PRAM... in this Mac's Mac Settings -> PRAM to resume it.")
    );
    assert!(!message.contains("Configure"));
    assert!(!message.contains("Overview"));
    assert!(message.ends_with("Details: archive move failed"));
}

/// Every eligible Mac has NVRAM, at the level of the real launch: the emulator stub records
/// what it was started with. The child process owns the library and every storage lease.
#[test]
fn launches_follow_the_mac_and_the_session_they_open() {
    let root = sheepstation_core::test_support::TempDir::new("ss-nvram-launch");
    let root = root.path().canonicalize().unwrap();
    let (library, tools) = (root.join("library"), root.join("tools"));
    fs::create_dir_all(&library).unwrap();
    fs::create_dir_all(&tools).unwrap();
    fs::write(tools.join("MacOS.rom"), b"rom").unwrap();
    let stub = tools.join("SheepShaver");
    fs::write(
        &stub,
        "#!/bin/sh\nd=$(dirname \"$0\")\n{ echo \"wire=$NS_NVRAM_NATIVE_WIRE\"; for a in \"$@\"; do echo \"$a\"; done; } > \"$d/started.tmp\"\nmv \"$d/started.tmp\" \"$d/started\"\n",
    )
    .unwrap();
    fs::set_permissions(&stub, fs::Permissions::from_mode(0o755)).unwrap();
    let output = std::process::Command::new(std::env::current_exe().unwrap())
        .args([
            "--ignored",
            "--exact",
            "main_tests::launches_follow_the_mac_and_the_session_they_open_child",
            "--nocapture",
        ])
        .env("NS_TEST_NVRAM_LAUNCH_ROOT", &library)
        .env("NS_TEST_LAUNCH_HOOK_DIR", &tools)
        .env("NS_SLOT_BINARY", &stub)
        .output()
        .unwrap();
    assert!(
        output.status.success(),
        "{}\n{}",
        String::from_utf8_lossy(&output.stdout),
        String::from_utf8_lossy(&output.stderr)
    );
    // Without an app the start that changed something says so once, as one event line.
    let text = String::from_utf8_lossy(&output.stdout).into_owned();
    let told: Vec<serde_json::Value> = text
        .lines()
        .filter_map(|line| serde_json::from_str::<serde_json::Value>(line).ok())
        .filter(|event| event["event"] == "nativeNvramAtStart")
        .collect();
    let about = |id: &str| {
        told.iter()
            .filter(|event| event["profile"]["id"] == id)
            .map(|event| event["error"].as_str().map(str::to_string))
            .collect::<Vec<_>>()
    };
    assert_eq!(about("existing.sheepvm"), [None], "{told:?}");
    assert_eq!(about("suspended.sheepvm"), [None], "only once its session was gone");
    #[cfg(target_os = "macos")]
    {
        let failed = about("failing.sheepvm");
        assert_eq!(failed.len(), 2, "{failed:?}");
        assert!(failed[0].as_ref().is_some_and(|why| why.contains("NVRAM device")), "{failed:?}");
        assert_eq!(failed[1], None, "the next start tried again");
    }
    assert!(about("declined.sheepvm").is_empty() && about("other-rom.sheepvm").is_empty());
}

#[test]
#[ignore = "spawned only by launches_follow_the_mac_and_the_session_they_open"]
fn launches_follow_the_mac_and_the_session_they_open_child() {
    use super::{build_restore_snapshot_env, spawn_vm_with_companion_and_ids, LaunchEnv};
    use crate::{snapshot_state, snapshots, vm};
    let library = std::path::PathBuf::from(
        std::env::var_os("NS_TEST_NVRAM_LAUNCH_ROOT").expect("isolated library root required"),
    );
    let tools =
        std::path::PathBuf::from(std::env::var_os("NS_TEST_LAUNCH_HOOK_DIR").expect("hook dir"));
    vm::set_acceptance_vm_library(library.clone()).unwrap();

    let rom = |family: &str| vm::MediaRom {
        path: tools.join("MacOS.rom").to_string_lossy().into_owned(),
        family: family.into(),
        asset: if family == "v02.28" { "rom-newworld-922" } else { "rom-newworld" }.into(),
        sha256: "test-sha256".into(),
        md5: "test-md5".into(),
        source_path: "/test/system.dsk".into(),
        source_size: 4096,
        source_mtime_ns: 1,
        filesystem: "hfs".into(),
        catalog_path: "ROM".into(),
        partition_index: Some(6),
        partition_offset_bytes: Some(512),
        partition_size_bytes: Some(512),
    };
    let disk_has_rom = |family: &str| {
        fs::write(tools.join("rom.json"), serde_json::to_vec(&rom(family)).unwrap()).unwrap();
    };
    disk_has_rom("v02.28");
    let names =
        ["existing", "declined", "failing", "other-rom", "suspended", "named-only", "interrupted"];
    let profiles: Vec<_> = names
        .iter()
        .map(|name| {
            let id = format!("{name}.sheepvm");
            let dir = library.join(&id);
            fs::create_dir_all(dir.join("logs")).unwrap();
            let disk = dir.join("system.dsk");
            write_minimal_native_hfsplus_image(&disk);
            fs::write(dir.join("prefs"), "vncserver false\nnosound true\nramsize 268435456\n").unwrap();
            profile_from_json(serde_json::json!({
                "id": id,
                "name": name,
                "storage_topology": vm::NEWWORLD_STORAGE_NATIVE_SEPARATE_V1,
                "newworld_boot_role": vm::NEWWORLD_BOOT_INSTALLED,
                "os_target": "macos922",
                "system_disk": disk,
                "media_rom": rom("v02.28"),
                "native_nvram_disabled": *name == "declined",
            }))
        })
        .collect();
    fs::write(library.join("vms.json"), serde_json::to_vec(&profiles).unwrap()).unwrap();

    let inspector = Arc::new(Mutex::new(HashMap::new()));
    let next_run_id = Arc::new(AtomicU64::new(1));
    // Start, let the stub record its arguments and exit, and return them.
    let launch = |id: &str, env: LaunchEnv| -> Vec<String> {
        let started = tools.join("started");
        let _ = fs::remove_file(&started);
        let mut running = spawn_vm_with_companion_and_ids(
            id, env, &inspector, &[], None, &next_run_id, None, false,
        )
        .unwrap_or_else(|error| panic!("{id} did not start: {error}"));
        assert!(running.child.wait().unwrap().success(), "{id}");
        if let Some(reader) = running.reader_thread.take() {
            let _ = reader.join();
        }
        drop(running);
        fs::read_to_string(&started).unwrap().lines().map(str::to_string).collect()
    };
    let cold = |id: &str| launch(id, LaunchEnv::Boot(None));
    let has_device = |started: &[String]| {
        let wired = started[0] == "wire=1";
        assert_eq!(wired, started.iter().any(|arg| arg == "--nvram-id"), "{started:?}");
        wired
    };
    // The engine's own rule (native_wire_save_banks): banks are saved exactly when it has them.
    let save = |id: &str, name: &str, started: &[String]| {
        let snapshot = snapshots::snapshots_root(&vm::vm_dir_for(id)).join(name);
        fs::create_dir_all(&snapshot).unwrap();
        fs::copy(
            sheepstation_core::test_support::repo_root()
                .join("SheepShaver/tools/fixtures/formats/snapshot-manifest-v1.json"),
            snapshot.join(snapshots::MANIFEST_FILENAME),
        )
        .unwrap();
        fs::write(
            snapshot.join(snapshot_state::STATE_FILENAME),
            snapshot_state::test_state_bytes(has_device(started)),
        )
        .unwrap();
        snapshot
    };
    let restore = |id: &str, snapshot: &Path| {
        launch(id, LaunchEnv::Restore(build_restore_snapshot_env(snapshot, None, None).unwrap()))
    };
    let store = |id: &str| {
        let mut files: Vec<_> = fs::read_dir(vm::vm_dir_for(id).join("nvram-state"))
            .unwrap()
            .map(|e| e.unwrap().path())
            .map(|path| (path.clone(), fs::read(path).unwrap()))
            .collect();
        files.sort();
        files
    };

    // The user's no: no device, now or later.
    for _ in 0..2 {
        assert!(!has_device(&cold("declined.sheepvm")));
    }
    let declined = vm::get_profile("declined.sheepvm").unwrap();
    assert!(declined.native_nvram_device.is_none() && declined.native_nvram_disabled);

    // A session from before the device. `old` is what the previous release saved.
    let old = save("existing.sheepvm", "snap-old", &["wire=".to_string()]);
    let first = cold("existing.sheepvm");
    assert!(has_device(&first), "the start that creates the device already uses it");
    assert!(first.iter().any(|arg| arg == "--nvram-create-transaction"));
    assert!(vm::get_profile("existing.sheepvm").unwrap().native_nvram_device.is_some());
    let untouched = store("existing.sheepvm");

    // It still opens, and so do a suspended state and a snapshot saved in THAT session.
    let session = restore("existing.sheepvm", &old);
    assert!(!has_device(&session), "the engine refuses this state with the device attached");
    for name in ["snap-suspended-again", "snap-named-in-session"] {
        let again = save("existing.sheepvm", name, &session);
        let resumed = restore("existing.sheepvm", &again);
        assert!(!has_device(&resumed), "{name}");
        let third = save("existing.sheepvm", &format!("{name}-twice"), &resumed);
        assert!(!has_device(&restore("existing.sheepvm", &third)), "{name} once more");
    }
    assert_eq!(store("existing.sheepvm"), untouched, "the saved PRAM was not touched");

    // The next normal start has the device, and what it saves opens with the device.
    let normal = cold("existing.sheepvm");
    assert!(has_device(&normal));
    let new = save("existing.sheepvm", "snap-new", &normal);
    assert!(has_device(&restore("existing.sheepvm", &new)));

    // A state nobody can read for certain: started as before, so the engine refuses it.
    let whole = fs::read(old.join(snapshot_state::STATE_FILENAME)).unwrap();
    let mut flipped = whole.clone();
    flipped[40] ^= 1;
    let mut unknown = whole.clone();
    unknown[8] = 2;
    for bad in [&whole[..whole.len() - 1], &flipped, &unknown, &[]] {
        fs::write(old.join(snapshot_state::STATE_FILENAME), bad).unwrap();
        assert!(has_device(&restore("existing.sheepvm", &old)));
    }
    fs::remove_file(old.join(snapshot_state::STATE_FILENAME)).unwrap();
    assert!(has_device(&restore("existing.sheepvm", &old)));

    // A suspended Mac: neither resuming nor a start that passes its session by changes it.
    let suspended = save("suspended.sheepvm", "snap-sleep", &["wire=".to_string()]);
    let snapshots_dir = snapshots::snapshots_root(&vm::vm_dir_for("suspended.sheepvm"));
    snapshots::set_snapshot_label(&snapshots_dir, "snap-sleep", snapshots::SUSPENDED_SNAPSHOT_NAME)
        .unwrap();
    assert!(!has_device(&restore("suspended.sheepvm", &suspended)));
    assert!(!has_device(&cold("suspended.sheepvm")));
    assert!(vm::get_profile("suspended.sheepvm").unwrap().native_nvram_device.is_none());
    snapshots::delete_snapshot(&snapshots_dir, "snap-sleep").unwrap();
    assert!(has_device(&cold("suspended.sheepvm")));

    // Restoring a named snapshot is no cold start either. The start after it is one.
    let named = save("named-only.sheepvm", "snap-named", &["wire=".to_string()]);
    assert!(!has_device(&restore("named-only.sheepvm", &named)));
    assert!(vm::get_profile("named-only.sheepvm").unwrap().native_nvram_device.is_none());
    assert!(has_device(&cold("named-only.sheepvm")));
    assert!(!has_device(&restore("named-only.sheepvm", &named)));

    // The app stopped between creating a device and saving it. Every kind of start goes on.
    let interrupt = || {
        let id = "interrupted.sheepvm";
        let lease = vm::lock_storage(id).unwrap();
        lease
            .begin_new_device(&vm::vm_dir_for(id), crate::nvram_ownership::CONTEXT_DIGEST)
            .unwrap();
    };
    interrupt();
    let named = save("interrupted.sheepvm", "snap-named", &["wire=".to_string()]);
    assert!(!has_device(&restore("interrupted.sheepvm", &named)));
    interrupt();
    assert!(has_device(&cold("interrupted.sheepvm")));

    // The device cannot be made: the Mac starts as before, and the next start tries again.
    // Only an access list can refuse a new folder alone, without stopping the rest of the start.
    #[cfg(target_os = "macos")]
    {
        let bundle = vm::vm_dir_for("failing.sheepvm");
        let access = |change: &str| {
            assert!(std::process::Command::new("/bin/chmod")
                .args([change, "everyone deny add_subdirectory"])
                .arg(&bundle)
                .status()
                .unwrap()
                .success());
        };
        access("+a");
        let started = cold("failing.sheepvm");
        access("-a");
        assert!(!has_device(&started));
        assert!(vm::get_profile("failing.sheepvm").unwrap().native_nvram_device.is_none());
        assert!(has_device(&cold("failing.sheepvm")));
    }

    // The disk now has another ROM: a device would refuse a start that worked before.
    disk_has_rom("v02.27");
    assert!(!has_device(&cold("other-rom.sheepvm")));
    assert!(vm::get_profile("other-rom.sheepvm").unwrap().native_nvram_device.is_none());
}

/// #2681: the handoff lands after every ss-slot-boot.sh option, behind the slot's own
/// `--`, so the scalars reach the emulator argv and `sheep` sees the FD it must forward.
#[test]
// #2681: this scenario acquires a close-only TransitionLease (or storage lock) and
// may reacquire it; an unrelated parallel test's fork can retain the OFD before exec
// (#2735/#2739). Run its unchanged body in a fresh process, as the audited scenarios do.
fn native_nvram_handoff_appends_wire_and_inherited_lock_after_slot_options() {
    crate::manifest_store::test_run_isolated_fork_control(
            "main_tests::native_nvram_handoff_appends_wire_and_inherited_lock_after_slot_options_isolated_worker",
        );
}
#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn native_nvram_handoff_appends_wire_and_inherited_lock_after_slot_options_isolated_worker() {
    let bundle =
        std::env::temp_dir().join(format!("ns-nvram-handoff-{}.sheepvm", std::process::id()));
    let _ = std::fs::remove_dir_all(&bundle);
    std::fs::create_dir(&bundle).unwrap();
    let lease = crate::vm::StorageLock::acquire(&bundle).unwrap();
    let pending = lease
        .begin_new_device(&bundle, crate::nvram_ownership::CONTEXT_DIGEST)
        .unwrap();
    let native = crate::nvram_ownership::admit_launch(&bundle, Some(pending.identity.id.as_str()))
        .unwrap()
        .unwrap();
    let mut cmd = build_native_newworld_command(
        "/bin/SheepShaver",
        None,
        None,
        Some("/tmp/system.dsk"),
        None,
        &bundle,
        None,
    )
    .unwrap();
    let before = cmd.get_args().count();
    append_native_nvram_handoff(&mut cmd, &native, &lease).unwrap();
    let args: Vec<String> = cmd
        .get_args()
        .map(|arg| arg.to_string_lossy().into_owned())
        .collect();
    let tail = &args[before..];
    assert_eq!(
        tail[..tail.len() - 2],
        native.engine_args(0)[..native.engine_args(0).len() - 2]
    );
    assert_eq!(tail[tail.len() - 2], "--nvram-transition-fd");
    let fd: i32 = tail[tail.len() - 1].parse().unwrap();
    assert!(
        fd >= 64,
        "dedicated descriptor away from stdio and shell scratch FDs"
    );
    assert!(cmd
        .get_envs()
        .any(|(k, v)| k == "NS_NVRAM_NATIVE_WIRE" && v == Some(std::ffi::OsStr::new("1"))));
    drop(cmd);
    drop(lease);
    let _ = std::fs::remove_dir_all(&bundle);
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn app_nvram_launch_chain_closes_helpers_and_frees_lock_on_engine_exit() {
    crate::manifest_store::test_run_isolated_fork_control(
            "main_tests::app_nvram_launch_chain_closes_helpers_and_frees_lock_on_engine_exit_isolated_worker",
        );
}

#[test]
#[ignore = "direct Rust engine child FD stub invoked by app_nvram_launch_chain"]
fn app_nvram_direct_engine_fd_stub() {
    let ctrl = std::path::PathBuf::from(std::env::var_os("NS_APP_FD_TEST_CTRL").unwrap());
    let fd: i32 = std::env::var("NS_APP_FD_TEST_FD")
        .expect("missing NS_APP_FD_TEST_FD")
        .parse()
        .unwrap();
    assert!(fd >= 64, "fd={fd}");
    #[cfg(unix)]
    {
        let rc = unsafe { libc::flock(fd, libc::LOCK_EX | libc::LOCK_NB) };
        assert_eq!(
            rc,
            0,
            "inherited flock check failed: {}",
            std::io::Error::last_os_error()
        );
    }
    let tmp = ctrl.join("engine.pid.tmp");
    std::fs::write(&tmp, std::process::id().to_string()).unwrap();
    std::fs::rename(&tmp, ctrl.join("engine.pid")).unwrap();
    while !ctrl.join("release").exists() {
        std::thread::sleep(std::time::Duration::from_millis(20));
    }
}

#[test]
#[ignore = "isolated real-spawn app launch FD custody check; invoked by its owning wrapper"]
fn app_nvram_launch_chain_closes_helpers_and_frees_lock_on_engine_exit_isolated_worker() {
    use std::os::unix::fs::MetadataExt;
    use std::process::Stdio;
    let root = std::env::temp_dir().join(format!("ss-app-fd-custody-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&root);
    let bundle = root.join("Mac.sheepvm");
    let ctrl = root.join("ctrl");
    std::fs::create_dir_all(&bundle).unwrap();
    std::fs::create_dir_all(&ctrl).unwrap();
    let system = bundle.join("system.dsk");
    std::fs::write(&system, vec![0u8; 4096]).unwrap();
    std::fs::write(bundle.join("prefs"), "machine newworld\n").unwrap();

    let lease = crate::vm::StorageLock::acquire(&bundle).unwrap();
    let pending = lease
        .begin_new_device(&bundle, crate::nvram_ownership::CONTEXT_DIGEST)
        .unwrap();
    let native = crate::nvram_ownership::admit_launch(&bundle, Some(pending.identity.id.as_str()))
        .unwrap()
        .unwrap();

    let self_exe = std::env::current_exe().unwrap();
    let emu_trampoline = root.join("emu-trampoline.sh");
    crate::vm::write_test_script(
        &emu_trampoline,
        "#!/bin/sh\nfd=\"\"\nwhile [ \"$#\" -gt 0 ]; do\n  if [ \"$1\" = \"--nvram-transition-fd\" ]; then fd=\"$2\"; shift 2; continue; fi\n  shift\ndone\nexport NS_APP_FD_TEST_FD=\"$fd\"\nexec \"$NS_APP_FD_TEST_EXE\" --exact main_tests::app_nvram_direct_engine_fd_stub --ignored --nocapture\n",
    );
    let boot_flock = crate::ns_flock::BootFlockLease::acquire_for_app(None).unwrap();
    let mut cmd = build_native_newworld_command_with_transport(
        emu_trampoline.to_str().unwrap(),
        None,
        None,
        Some(system.to_str().unwrap()),
        None,
        None,
        &bundle,
        false,
        None,
        crate::vm::ConsoleTransport::Sdl3,
        "App FD Custody Test",
        Some(&boot_flock),
    )
    .unwrap();
    append_native_nvram_handoff(&mut cmd, &native, &lease).unwrap();
    cmd.env("NS_APP_FD_TEST_EXE", &self_exe)
        .env("NS_APP_FD_TEST_CTRL", &ctrl)
        .stdout(Stdio::piped())
        .stderr(Stdio::piped());
    let expected_fd: i32 = cmd
        .get_args()
        .last()
        .unwrap()
        .to_string_lossy()
        .parse()
        .unwrap();

    let mut child = cmd.spawn().unwrap();
    boot_flock.commit_inherited();
    drop(cmd);
    drop(boot_flock);
    drop(lease);

    let engine_pid = child.id();
    let deadline = std::time::Instant::now() + std::time::Duration::from_secs(15);
    while std::time::Instant::now() < deadline && !ctrl.join("engine.pid").exists() {
        if let Ok(Some(_)) = child.try_wait() {
            break;
        }
        std::thread::sleep(std::time::Duration::from_millis(20));
    }
    if !ctrl.join("engine.pid").exists() {
        let _ = child.kill();
        let out = child.wait_with_output().unwrap();
        panic!(
            "app direct engine stub did not start: status={:?}\nstdout:\n{}\nstderr:\n{}",
            out.status,
            String::from_utf8_lossy(&out.stdout),
            String::from_utf8_lossy(&out.stderr)
        );
    }
    let reported_pid: u32 = std::fs::read_to_string(ctrl.join("engine.pid"))
        .unwrap()
        .trim()
        .parse()
        .unwrap();
    assert_eq!(reported_pid, engine_pid);

    let lock_meta = std::fs::metadata(bundle.join(".storage.lock")).unwrap();
    let lsof_out = std::process::Command::new("lsof")
        .args(["-nP", "-p", &engine_pid.to_string(), "-F", "pfn"])
        .output()
        .unwrap();
    let mut fds = Vec::new();
    let mut cur_fd = None;
    for line in String::from_utf8_lossy(&lsof_out.stdout).lines() {
        if let Some(rest) = line.strip_prefix('f') {
            cur_fd = rest.parse::<i32>().ok();
        } else if let Some(path) = line.strip_prefix('n') {
            if let Some(fd) = cur_fd {
                if let Ok(m) = std::fs::metadata(path) {
                    if (m.dev(), m.ino()) == (lock_meta.dev(), lock_meta.ino()) {
                        fds.push(fd);
                    }
                }
            }
        }
    }
    assert_eq!(fds, vec![expected_fd], "direct child .storage.lock fds={fds:?}");
    assert!(
        crate::vm::StorageLock::acquire(&bundle).is_err(),
        "lock must be busy while direct engine runs"
    );

    std::fs::write(ctrl.join("release"), b"").unwrap();
    let status = child.wait().unwrap();
    assert!(status.success(), "direct engine child failed with {status:?}");
    let lock_after_exit = crate::vm::StorageLock::acquire(&bundle);
    assert!(
        lock_after_exit.is_ok(),
        ".storage.lock stayed held after direct engine exit: {:?}",
        lock_after_exit.err()
    );
    drop(lock_after_exit);

    let _ = std::fs::remove_dir_all(&root);
    crate::manifest_store::test_fork_control_complete();
}

/// #2503/#3451: the manifest, not the caller's launch variables, decides the Virtual Memory
/// variable, and what it decides reaches the emulator's command line.
#[test]
fn manifest_guest_virtual_memory_owns_the_forwarded_launch_variable() {
    // Absent in the manifest (every pre-#3451 Mac, including one whose user picked the old
    // Off, which was stored as absence) is Follow Mac OS: nothing is written, even when a
    // stale overlay from the old webview store still carries a value, so the emulator's own
    // scoped default applies.
    let follow = profile_from_json(serde_json::json!({}));
    assert_eq!(follow.guest_virtual_memory, None);
    for stale in ["0", "1"] {
        let mut vars = HashMap::from([
            ("NS_M18_GUEST_VM_OFF".to_string(), stale.to_string()),
            ("NS_M18_VECTOR_LANE".to_string(), "0".to_string()),
            ("NS_JIT_VERIFY".to_string(), "1".to_string()),
        ]);
        apply_guest_vm_env(follow.guest_virtual_memory, &mut vars);
        assert!(
            !vars.contains_key("NS_M18_GUEST_VM_OFF"),
            "stale {stale} survived"
        );
        assert!(!vars.contains_key("NS_M18_VECTOR_LANE"));
        assert_eq!(vars.get("NS_JIT_VERIFY").map(String::as_str), Some("1"));
        assert!(!guest_vm_requested(Some(&vars)));
    }

    // An explicit Off writes NS_M18_GUEST_VM_OFF=1 (hybrid opt-out), overriding a stale On.
    let off = profile_from_json(serde_json::json!({ "guest_virtual_memory": false }));
    assert_eq!(off.guest_virtual_memory, Some(false));
    let mut vars = HashMap::from([("NS_M18_GUEST_VM_OFF".to_string(), "0".to_string())]);
    apply_guest_vm_env(off.guest_virtual_memory, &mut vars);
    assert_eq!(
        vars.get("NS_M18_GUEST_VM_OFF").map(String::as_str),
        Some("1")
    );
    assert!(!guest_vm_requested(Some(&vars)));
    let off_command = build_native_newworld_command(
        "/bin/SheepShaver",
        None,
        None,
        Some("/tmp/Test Mac.sheepvm/system.dsk"),
        None,
        Path::new("/tmp/Test Mac.sheepvm"),
        Some(&vars),
    )
    .unwrap();
    assert!(off_command.get_envs().any(|(k, v)| {
        k == "NS_M18_GUEST_VM_OFF" && v == Some(std::ffi::OsStr::new("1"))
    }));

    // On writes NS_M18_GUEST_VM_OFF=0 (no longer the retired lane key, #2210), and the
    // NewWorld command forwards it to SheepShaver.
    let on = profile_from_json(serde_json::json!({ "guest_virtual_memory": true }));
    let mut vars = HashMap::new();
    apply_guest_vm_env(on.guest_virtual_memory, &mut vars);
    let command = build_native_newworld_command(
        "/bin/SheepShaver",
        None,
        None,
        Some("/tmp/Test Mac.sheepvm/system.dsk"),
        None,
        Path::new("/tmp/Test Mac.sheepvm"),
        Some(&vars),
    )
    .unwrap();
    assert!(command.get_envs().any(|(k, v)| {
        k == "NS_M18_GUEST_VM_OFF" && v == Some(std::ffi::OsStr::new("0"))
    }));
    assert!(!command
        .get_envs()
        .any(|(k, _)| k.to_string_lossy().starts_with("NS_M18_VECTOR_LANE")));
    assert!(guest_vm_requested(Some(&vars)));

    // Follow Mac OS is serialised as absence, so writing a manifest never invents the key;
    // an explicit Off and On round-trip as booleans.
    let json = serde_json::to_value(&follow).unwrap();
    assert!(json.get("guest_virtual_memory").is_none());
    assert_eq!(
        serde_json::to_value(&off).unwrap()["guest_virtual_memory"],
        serde_json::json!(false)
    );
    assert_eq!(
        serde_json::to_value(&on).unwrap()["guest_virtual_memory"],
        serde_json::json!(true)
    );
}

/// #3451: the Settings/CLI values map to the three stored meanings; anything else is refused.
#[test]
fn guest_virtual_memory_values_parse_to_three_meanings() {
    assert_eq!(parse_guest_virtual_memory("auto"), Ok(None));
    assert_eq!(parse_guest_virtual_memory("on"), Ok(Some(true)));
    assert_eq!(parse_guest_virtual_memory("off"), Ok(Some(false)));
    for bad in ["", "true", "false", "On", "follow", "1", "0"] {
        assert!(
            parse_guest_virtual_memory(bad).is_err(),
            "{bad:?} must be refused"
        );
    }
}

#[test]
fn newworld_commands_forward_the_guest_vm_variable() {
    // (#2210: the old pair's NS_M18_VECTOR_LANE=0 half is retired.)
    let overlays = HashMap::from([("NS_M18_GUEST_VM_OFF".to_string(), "0".to_string())]);
    let command = build_native_newworld_command(
        "/bin/SheepShaver",
        None,
        None,
        Some("/tmp/Test Mac.sheepvm/system.dsk"),
        None,
        Path::new("/tmp/Test Mac.sheepvm"),
        Some(&overlays),
    )
    .unwrap();
    assert!(command.get_envs().any(|(k, v)| {
        k == "NS_M18_GUEST_VM_OFF" && v == Some(std::ffi::OsStr::new("0"))
    }));
}

#[test]
fn guest_vm_runtime_status_follows_the_guest_vm_variable() {
    // #2210: NS_M18_VECTOR_LANE is retired and no longer part of the request.
    assert!(!guest_vm_requested(None));
    assert!(!guest_vm_requested(Some(&HashMap::new())));
    assert!(!guest_vm_requested(Some(&HashMap::from([(
        "NS_M18_GUEST_VM_OFF".to_string(),
        "1".to_string(),
    )]))));
    assert!(guest_vm_requested(Some(&HashMap::from([(
        "NS_M18_GUEST_VM_OFF".to_string(),
        "0".to_string(),
    )]))));
    assert!(guest_vm_requested(Some(&HashMap::from([
        ("NS_M18_GUEST_VM_OFF".to_string(), "0".to_string()),
        ("NS_M18_VECTOR_LANE".to_string(), "1".to_string()),
    ]))));
}

#[test]
fn shadow_publication_is_not_vm_activation_or_completion() {
    let mut status = GuestVmRuntimeStatus {
        run_id: 42,
        requested: true,
        ..GuestVmRuntimeStatus::default()
    };
    observe_vm_shadow_publication(&mut status, "[XLATE] VM-SHADOW DECLINED ea=003bb000");
    assert!(status.observed);
    assert_eq!(
        status.observation.as_deref(),
        Some("[XLATE] VM-SHADOW DECLINED")
    );
    observe_vm_shadow_publication(&mut status, "[NW-VM-PROVIDER] REFUSED after install");
    assert!(status.observed);
    assert_eq!(
        status.observation.as_deref(),
        Some("[XLATE] VM-SHADOW DECLINED")
    );
    assert_eq!(status.run_id, 42);
}

#[cfg(test)]
#[test]
fn coherent_vmon_shadow_declined_is_observed_and_distinguished() {
    let mut status = GuestVmRuntimeStatus {
        run_id: 99,
        requested: true,
        ..GuestVmRuntimeStatus::default()
    };
    observe_vm_state(
        &mut status,
        "[VM-STATE] state=guest-controlled source=NS_M18_GUEST_VM_OFF=0 (#1897)",
    );
    assert!(!status.observed);
    assert_eq!(status.observation, None);

    // Non-matching, partial, retired Routed, and interlock lines must NOT mark VM publication observed.
    for non_match in [
        "",
        "[XLATE] ARMED lanes=interp,ijit,jit,hle",
        "[XLATE] VM-SHADOW",
        "[XLATE] VM-SHADOW DECLINE",
        "[XLATE] INTERLOCK VM-shadow publish attempted ea=003bb000",
        "[NW-VM-SHADOW] INSTALLED selector=56",
        "[NW-VM-SHADOW] REFUSED selector=56",
        "[NW-VM-SHADOW] INSTALL",
    ] {
        assert_eq!(
            vm_shadow_publication_receipt(non_match),
            None,
            "must reject non-matching line: {non_match:?}"
        );
        observe_vm_shadow_publication(&mut status, non_match);
        assert!(!status.observed, "must stay unobserved for {non_match:?}");
        assert_eq!(status.observation, None);
    }

    let coherent_line = "[XLATE] VM-SHADOW DECLINED ea=003bb000 pa=003bf000 pages=00000100 \
            -- guest map serves the VM heap; no host alias, no tail copy, provider seam skipped \
            (RAM at physical zero) (#2847 B-prime E2)";
    assert_eq!(
        vm_shadow_publication_receipt(coherent_line),
        Some("[XLATE] VM-SHADOW DECLINED")
    );
    observe_vm_shadow_publication(&mut status, coherent_line);
    assert!(status.observed);
    assert_eq!(
        status.observation.as_deref(),
        Some("[XLATE] VM-SHADOW DECLINED")
    );
    assert_eq!(status.vm_state.as_deref(), Some("guest-controlled"));
    assert_eq!(status.run_id, 99);

    // Subsequent unrelated or refusal lines must not erase the observation.
    observe_vm_shadow_publication(&mut status, "[XLATE] UPPER-RAM-VM-FAULT #1");
    assert!(status.observed);
    assert_eq!(
        status.observation.as_deref(),
        Some("[XLATE] VM-SHADOW DECLINED")
    );
}

#[test]
fn vm_state_receipt_names_the_state_and_ignores_the_warning_block() {
    let mut status = GuestVmRuntimeStatus::default();
    observe_vm_state(
        &mut status,
        "[VM-STATE] ************************************",
    );
    assert_eq!(status.vm_state, None);
    observe_vm_state(
        &mut status,
        "[VM-STATE] state=forced-zero source=default (NS_M18_GUEST_VM_OFF unset) (#1897)",
    );
    assert_eq!(status.vm_state.as_deref(), Some("forced-zero"));
    observe_vm_state(
        &mut status,
        "[VM-STATE] state=switched-off source=NS_M18_VM_OFF_VMOFFERR=1 (#1897)",
    );
    assert_eq!(status.vm_state.as_deref(), Some("switched-off"));
}

/// #3451: the emulator's scoped default names its source as `default(...)`. Old and new
/// receipt forms must yield the same state name, and the bracketed source text (which may
/// itself contain `=`, `:` or spaces) must never leak into the state.
#[test]
fn vm_state_receipt_accepts_old_and_scoped_default_source_forms() {
    for (line, want) in [
            // Pre-#3451 forms.
            ("[VM-STATE] state=guest-controlled source=NS_M18_GUEST_VM_OFF=0 (#1897)", "guest-controlled"),
            ("[VM-STATE] state=hybrid source=default (NS_M18_GUEST_VM_OFF unset) (#1897)", "hybrid"),
            ("[VM-STATE] state=hybrid source=NS_M18_GUEST_VM_OFF=1 (#1897)", "hybrid"),
            // #3451 scoped-default forms.
            (
                "[VM-STATE] state=guest-controlled source=default(newworld v02.28 coherent ram=128MiB) (#1897)",
                "guest-controlled",
            ),
            ("[VM-STATE] state=guest-controlled source=default(...) (#1897)", "guest-controlled"),
            ("[VM-STATE] state=hybrid source=default(out-of-scope: ram=64MiB) (#1897)", "hybrid"),
            ("[VM-STATE] state=hybrid source=default(out-of-scope: rom=v02.27 state=routed) (#1897)", "hybrid"),
            ("[VM-STATE] state=hybrid source=default(out-of-scope: ...)", "hybrid"),
            // Prefixed by a slot or log timestamp.
            ("12:00:01 [VM-STATE] state=guest-controlled source=default(...)", "guest-controlled"),
        ] {
            let mut status = GuestVmRuntimeStatus::default();
            observe_vm_state(&mut status, line);
            assert_eq!(status.vm_state.as_deref(), Some(want), "{line}");
        }
    // The decline receipt and a line without `state=` leave the state as it was.
    let mut status = GuestVmRuntimeStatus::default();
    observe_vm_state(
        &mut status,
        "[VM-STATE] state=hybrid source=default(out-of-scope: ram=64MiB) (#1897)",
    );
    observe_vm_state(
        &mut status,
        "[VM-STATE] decision=declined disk-asked-for-VM (#1897)",
    );
    assert_eq!(status.vm_state.as_deref(), Some("hybrid"));
    observe_vm_state(&mut status, "[VM-STATE] state= source=default(...)");
    assert_eq!(status.vm_state.as_deref(), Some("hybrid"));
}

#[test]
fn vm_state_policy_receipt_populates_pre_startvm_status_and_persists_across_state_and_restart() {
    for (line, want) in [
            (
                "[VM-STATE] policy=guest-controlled source=default(scope=exact-v02.28/coherent/256MiB) (#1897, #3451)",
                "guest-controlled",
            ),
            (
                "[VM-STATE] policy=hybrid source=default(out-of-scope: 64MiB) (#1897, #3451)",
                "hybrid",
            ),
            (
                "[VM-STATE] policy=guest-controlled source=NS_M18_GUEST_VM_OFF=0 default_here=guest-controlled (#1897, #3451)",
                "guest-controlled",
            ),
            (
                "[VM-STATE] policy=hybrid source=NS_M18_GUEST_VM_OFF=1 default_here=hybrid(out-of-scope: 64MiB) (#1897, #3451)",
                "hybrid",
            ),
            (
                "12:00:01 [VM-STATE] policy=guest-controlled source=default(...) (#1897, #3451)",
                "guest-controlled",
            ),
        ] {
            let mut status = GuestVmRuntimeStatus::default();
            observe_vm_state(&mut status, line);
            assert_eq!(status.vm_policy.as_deref(), Some(want), "{line}");
            assert_eq!(status.vm_state, None, "{line}");
        }

    // Empty or non-policy lines must not clear or populate vm_policy, and StartVM `state=`
    // later updates `vm_state` without discarding `vm_policy`.
    let mut status = GuestVmRuntimeStatus {
        run_id: 7,
        ..GuestVmRuntimeStatus::default()
    };
    observe_vm_state(
        &mut status,
        "[VM-STATE] policy=hybrid source=default(out-of-scope: 64MiB) (#1897, #3451)",
    );
    observe_vm_state(&mut status, "[VM-STATE] policy= source=default(...)");
    observe_vm_state(
        &mut status,
        "[VM-STATE] decision=declined disk-asked-for-VM (#1897)",
    );
    observe_vm_state(
        &mut status,
        "[VM-STATE] ************************************",
    );
    assert_eq!(status.vm_policy.as_deref(), Some("hybrid"));
    assert_eq!(status.vm_state, None);

    let serialized = serde_json::to_value(&status).unwrap();
    assert_eq!(serialized["vmPolicy"], "hybrid");
    assert_eq!(serialized["vmState"], serde_json::Value::Null);

    observe_vm_state(
        &mut status,
        "[VM-STATE] state=forced-zero source=NS_M18_VM_FORCED_ZERO=1 (#1897)",
    );
    assert_eq!(status.vm_policy.as_deref(), Some("hybrid"));
    assert_eq!(status.vm_state.as_deref(), Some("forced-zero"));
}

#[test]
fn supervisor_run_ids_do_not_depend_on_the_wall_clock() {
    // A restart may occur in the same clock millisecond. The counter, rather than a display
    // timestamp, is what distinguishes its status replies from the previous process.
    let next = std::sync::atomic::AtomicU64::new(41);
    assert_eq!(allocate_supervisor_run_id(&next), 41);
    assert_eq!(allocate_supervisor_run_id(&next), 42);
}

#[test]
fn observe_samepid_restart_allocates_from_next_run_id_and_resets_runtime_status() {
    let run_id = AtomicU64::new(10);
    let next_run_id = AtomicU64::new(25);
    let status = Mutex::new(GuestVmRuntimeStatus {
        run_id: 10,
        requested: true,
        observed: true,
        observation: Some("[XLATE] VM-SHADOW DECLINED".to_string()),
        vm_state: Some("guest-controlled".to_string()),
        vm_policy: Some("guest-controlled".to_string()),
    });
    let mut active_watch = super::shutdown_watch::ShutdownWatch::default();
    active_watch.requested_at_ms = Some(100_000);
    active_watch.power_key_sent = true;
    active_watch.dialog_cleared = true;
    active_watch.engine_after_request = 2;
    let watch = Mutex::new(active_watch);
    let mut witness = super::native_target::NativeTargetWitness::new(
        super::native_target::NativeTarget::MacOs922,
    );
    assert!(!witness.observe("[SYSV] osVersion=0x0922"));

    // Unrelated lines do not advance run_id or touch status, watch, or target witness
    assert!(!observe_samepid_restart(
        "[CUDA] authentic guest RESET acknowledged",
        &run_id,
        &next_run_id,
        &status,
        &watch,
        &mut witness,
        None,
        "test-mac",
    ));
    assert_eq!(run_id.load(Ordering::Acquire), 10);
    assert_eq!(next_run_id.load(Ordering::Relaxed), 25);
    assert!(status.lock().unwrap().observed);
    assert_ne!(
        *watch.lock().unwrap(),
        super::shutdown_watch::ShutdownWatch::default()
    );

    // Authentic reset/rebind complete allocates from supervisor next_run_id
    assert!(observe_samepid_restart(
        "[RESTART] machine reset/rebind complete; host resources preserved",
        &run_id,
        &next_run_id,
        &status,
        &watch,
        &mut witness,
        None,
        "test-mac",
    ));
    assert_eq!(run_id.load(Ordering::Acquire), 25);
    assert_eq!(next_run_id.load(Ordering::Relaxed), 26);

    // Subsequent allocate_supervisor_run_id is strictly greater
    assert_eq!(allocate_supervisor_run_id(&next_run_id), 26);
    assert_eq!(next_run_id.load(Ordering::Relaxed), 27);

    let st = status.lock().unwrap();
    assert_eq!(st.run_id, 25);
    assert!(!st.observed);
    assert_eq!(st.observation, None);
    assert_eq!(st.vm_state, None);
    assert_eq!(st.vm_policy.as_deref(), Some("guest-controlled"));

    // Watch reset to clean default, and prior-gen SYSV does not satisfy fresh READY alone
    assert_eq!(
        *watch.lock().unwrap(),
        super::shutdown_watch::ShutdownWatch::default()
    );
    assert!(!witness.observe("[READY] desktop settled"));
    assert!(witness.observe("[SYSV] osVersion=0x0922"));
}

#[test]
fn observe_samepid_restart_resets_native_target_witness_partial_state() {
    let run_id = AtomicU64::new(1);
    let next_run_id = AtomicU64::new(2);
    let status = Mutex::new(GuestVmRuntimeStatus::default());
    let watch = Mutex::new(super::shutdown_watch::ShutdownWatch::default());
    let mut witness = super::native_target::NativeTargetWitness::new(
        super::native_target::NativeTarget::MacOs922,
    );
    // Pre-restart generation observed a matching SYSV then a wrong SYSV before restarting.
    assert!(!witness.observe("[SYSV] osVersion=0x0922"));
    assert!(!witness.observe("[SYSV] osVersion=0x0904"));

    assert!(observe_samepid_restart(
        "[RESTART] machine reset/rebind complete",
        &run_id,
        &next_run_id,
        &status,
        &watch,
        &mut witness,
        None,
        "test-mac",
    ));
    // Neither pre-restart 0922 nor wrong-version poison survives the restart boundary.
    assert!(!witness.observe("[READY] desktop settled"));
    assert!(witness.observe("[SYSV] osVersion=0x0922"));
}

#[test]
fn observe_samepid_restart_resets_installer_target_disk_tracking() {
    let run_id = AtomicU64::new(1);
    let next_run_id = AtomicU64::new(2);
    let status = Mutex::new(GuestVmRuntimeStatus::default());
    let watch = Mutex::new(super::shutdown_watch::ShutdownWatch::default());
    let mut witness = super::native_target::NativeTargetWitness::new(
        super::native_target::NativeTarget::MacOs922,
    );
    let mut booted_target_disk = false;

    // CD boot (gen 1 / gen 2) never confirms even with 0x0922 + READY.
    assert!(!super::native_target::is_nvram_bootpath_to_installer_target_disk(
        "[DISK-BOOTDEV] boot-volume block node disk@1 + /chosen bootpath '/pci/mac-io/ata-3/atapi-disk@0:8' exposed"
    ));
    assert!(!booted_target_disk);

    // Startup Disk redirect to ata-disk@1:6 arms confirmation for this generation.
    let redirect = "[OF-BOOTDEV] /chosen bootpath from NVRAM common boot-device='/pci@f2000000/mac-io@0/ata-3@f3020000/@1:6,\\\\:tbxi' -> '/pci/mac-io/ata-3/ata-disk@1:6'";
    assert!(super::native_target::is_nvram_bootpath_to_installer_target_disk(redirect));
    booted_target_disk = true;
    witness.reset();
    assert!(!witness.observe("[SYSV] osVersion=0x0922 (9.2.2)"));
    assert!(booted_target_disk && witness.observe("[READY] desktop settled"));

    // A same-PID restart clears both the witness and the target-disk flag.
    assert!(observe_samepid_restart(
        "[RESTART] machine reset/rebind complete",
        &run_id,
        &next_run_id,
        &status,
        &watch,
        &mut witness,
        None,
        "test-mac",
    ));
    booted_target_disk = false;
    assert!(!witness.observe("[SYSV] osVersion=0x0922 (9.2.2)"));
    assert!(!booted_target_disk);
}

#[test]
fn guest_restart_refusal_rejects_oldworld_and_newclassic() {
    assert!(super::guest_restart_refusal(true, crate::system_architecture::COHERENT).is_ok());
    let oldworld =
        super::guest_restart_refusal(false, crate::system_architecture::COHERENT).unwrap_err();
    assert!(oldworld.contains("Old World"), "{oldworld}");
    let newclassic =
        super::guest_restart_refusal(true, crate::system_architecture::NEWCLASSIC).unwrap_err();
    assert!(newclassic.contains("New Classic"), "{newclassic}");
}

#[test]
fn request_guest_restart_and_refresh_running_vms_handle_unsupported_and_exit70() {
    crate::manifest_store::test_run_isolated_fork_control(
            "main_tests::request_guest_restart_and_refresh_running_vms_handle_unsupported_and_exit70_isolated_worker",
        );
}

#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn request_guest_restart_and_refresh_running_vms_handle_unsupported_and_exit70_isolated_worker() {
    let root = std::env::temp_dir().join(format!(
        "ns-restart-hardening-{}-{}",
        std::process::id(),
        std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_nanos()
    ));
    fs::create_dir_all(&root).unwrap();
    crate::vm::set_acceptance_vm_library(root.clone()).unwrap();

    let old_id = "old.sheepvm";
    let nc_id = "newclassic.sheepvm";
    let coh_id = "coherent.sheepvm";
    for id in [old_id, nc_id, coh_id, "missing-profile.sheepvm"] {
        fs::create_dir_all(root.join(id)).unwrap();
    }
    let profiles = vec![
        profile_from_json(serde_json::json!({
            "id": old_id, "name": "Old", "machine_target": "oldworld",
        })),
        profile_from_json(serde_json::json!({
            "id": nc_id, "name": "NC", "machine_target": "newworld",
            "system_architecture": "newclassic",
        })),
        profile_from_json(serde_json::json!({
            "id": coh_id, "name": "Coh", "machine_target": "newworld",
        })),
    ];
    fs::write(
        root.join("vms.json"),
        serde_json::to_vec(&profiles).unwrap(),
    )
    .unwrap();

    let state = AppState {
        running: Mutex::new(HashMap::new()),
        inspector: Arc::new(Mutex::new(HashMap::new())),
        next_run_id: Arc::new(AtomicU64::new(1)),
        su_offer_deferred: Mutex::new(HashSet::new()),
        writable_converged: Mutex::new(HashMap::new()),
        writable_converging: Arc::new(Mutex::new(HashSet::new())),
        last_focused_sdl3_vm_id: Arc::new(Mutex::new(None)),
        sleeping_vm_ids: Arc::new(Mutex::new(HashSet::new())),
        host_sleep_paused_vm_ids: Arc::new(Mutex::new(HashSet::new())),
        guest_settings_state: Arc::new(Mutex::new(
            crate::guest_settings::HostGuestSettingsState::default(),
        )),
        snapshot_ops_in_flight: Mutex::new(HashSet::new()),
        launches_in_flight: Mutex::new(HashSet::new()),
        stopped_ops_in_flight: Mutex::new(HashSet::new()),
        pending_app_quit: std::sync::atomic::AtomicBool::new(false),
        library_ready: std::sync::atomic::AtomicBool::new(false),
        app_quitting: std::sync::atomic::AtomicBool::new(false),
        mcp: crate::mcp::McpRuntime::open_ephemeral(),
        mcp_frame_tracker: Arc::new(crate::mcp::rpc_backend::RpcFrameTracker::default()),
    };

    let make_running = |id: &str, managed_by_sheep: bool, cmd: &str, admitted: bool| {
        let mut child = std::process::Command::new("/bin/sh")
            .args(["-c", cmd])
            .spawn()
            .unwrap();
        if cmd.contains("exit 70") {
            let _ = child.wait();
        }
        let lease = crate::vm::lock_storage(id).unwrap();
        let mut queue = LaunchQueueState::default();
        if admitted {
            queue = crate::boot_admission::next_launch_queue(
                &queue,
                "[BOOT-ADMISSION] state=admitted waited_s=0",
                0,
            )
            .unwrap();
        }
        RunningVm {
            child,
            startup_sound: None,
            console_transport: crate::vm::ConsoleTransport::Sdl3,
            launched_at_ms: 0,
            run_id: Arc::new(AtomicU64::new(1)),
            rpc: None,
            rpc_borrowed: false,
            managed_by_sheep,
            rom_selection: None,
            _companion: None,
            os93_companion: None,
            unclassic_disk_attached: false,
            guest_services: None,
            _storage_lock: lease,
            env_vars: None,
            resolved_machine_type: None,
            resolved_machine_capability: None,
            guest_vm_runtime_status: Arc::new(Mutex::new(GuestVmRuntimeStatus::default())),
            launch_queue: Arc::new(Mutex::new(queue)),
            shutdown_watch: Arc::new(Mutex::new(crate::shutdown_watch::ShutdownWatch::default())),
            thumbnail_stop: ThumbnailStopSignal::new(),
            reader_thread: None,
            event_thread: None,
            thumbnail_thread: None,
            printer_watcher: None,
            pending_restore_swap_guard: None,
                log_path: None,
        }
    };

    {
        let mut running = state.running.lock().unwrap();
        running.insert(old_id.into(), make_running(old_id, false, "sleep 5", true));
        running.insert(nc_id.into(), make_running(nc_id, true, "sleep 5", true));
        running.insert(coh_id.into(), make_running(coh_id, true, "exit 70", true));
        running.insert(
            "missing-profile.sheepvm".into(),
            make_running("missing-profile.sheepvm", true, "sleep 5", true),
        );
    }
    {
        let mut insp = state.inspector.lock().unwrap();
        let entry = insp.entry(coh_id.into()).or_default();
        entry
            .log_tail
            .push("[RESTART] FATAL: NewWorld producers failed to restart".into());
        entry.log_tail.push("[DUMP-DONE] exit=70".into());
    }

    let err_old = super::request_guest_restart_for_state(old_id, &state).unwrap_err();
    assert!(err_old.contains("Old World"), "{err_old}");
    let err_nc = super::request_guest_restart_for_state(nc_id, &state).unwrap_err();
    assert!(err_nc.contains("New Classic"), "{err_nc}");
    let err_missing =
        super::request_guest_restart_for_state("missing-profile.sheepvm", &state).unwrap_err();
    assert!(err_missing.contains("not found"), "{err_missing}");

    // Sleep helper exits immediately when waited? Reap coherent exit-70 and verify report,
    // then kill the sleeping stand-ins before drop/cleanup.
    let events = {
        let mut running = state.running.lock().unwrap();
        // Wait until coherent's already-exited child is observed by try_wait().
        let events = refresh_running_vms(&mut running, &state.inspector);
        assert!(!running.contains_key(coh_id));
        for id in [old_id, nc_id, "missing-profile.sheepvm"] {
            if let Some(mut rv) = running.remove(id) {
                let _ = rv.child.kill();
                let _ = rv.child.wait();
            }
        }
        events
    };

    assert_eq!(events.len(), 1);
    match &events[0] {
        VmLifecycleEvent::Stopped {
            id,
            code,
            admission_timed_out,
        } => {
            assert_eq!(id, coh_id);
            assert_eq!(*code, Some(70));
            assert!(!admission_timed_out);
        }
    }
    let report = state
        .inspector
        .lock()
        .unwrap()
        .get(coh_id)
        .and_then(|s| s.admission_timeout.clone())
        .expect("post-admission exit 70 must populate inspector report");
    assert!(report.runtime_failed);
    assert!(report.restart_failed);
    assert!(!report.failed);
    assert_eq!(report.exit_code, Some(70));

    let _ = fs::remove_dir_all(&root);
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn fresh_installer_requires_922_unless_rom_is_explicit() {
    assert!(super::validate_fresh_installer_rom("v02.28", None).is_ok());
    for family in ["v02.24", "v02.27"] {
        for automatic in [None, Some("")] {
            let error = super::validate_fresh_installer_rom(family, automatic).unwrap_err();
            assert!(error.contains("Unsupported installer ROM"));
            assert!(error.contains(family));
        }
        assert!(super::validate_fresh_installer_rom(family, Some("/chosen/ROM")).is_ok());
    }
}

fn rom_receipt_fixture() -> super::RomLaunchReceipt {
    super::RomLaunchReceipt {
        supervisor_run_id: 7,
        automatic: true,
        launcher_pid: 10,
        launcher_uid: 1,
        launcher_birth: "fixture".into(),
        launched_at_ms: 100_000,
        selection: super::vm::MediaRom {
            path: "/cache/rom".into(),
            family: "v02.28".into(),
            asset: "rom-newworld-922".into(),
            sha256: "fixture".into(),
            md5: "fixture".into(),
            source_path: "/boot".into(),
            source_size: 8192,
            source_mtime_ns: 1,
            filesystem: "hfs".into(),
            catalog_path: "ROM".into(),
            partition_index: Some(6),
            partition_offset_bytes: Some(1024),
            partition_size_bytes: Some(4096),
        },
    }
}

#[test]
fn media_rom_environment_rejects_partial_or_out_of_source_partition_geometry() {
    let original = rom_receipt_fixture().selection;
    assert!(super::media_rom_env(&original).is_ok());
    for field in 0..5 {
        let mut malformed = original.clone();
        match field {
            0 => malformed.partition_size_bytes = None,
            1 => malformed.partition_offset_bytes = None,
            2 => malformed.partition_index = Some(0),
            3 => malformed.partition_size_bytes = Some(original.source_size),
            _ => malformed.filesystem = "rom-file".into(),
        }
        assert!(super::media_rom_env(&malformed).is_err());
    }
    let mut historical = original;
    historical.partition_index = None;
    historical.partition_offset_bytes = None;
    historical.partition_size_bytes = None;
    assert!(super::media_rom_env(&historical).is_ok());
    let mut bare = historical.clone();
    bare.partition_offset_bytes = Some(0);
    bare.partition_size_bytes = Some(bare.source_size);
    assert!(super::media_rom_env(&bare).is_ok());
    historical.filesystem = "rom-file".into();
    assert!(super::media_rom_env(&historical).is_ok());
}

#[test]
fn partition_provenance_requires_sector_geometry_and_literal_index_contract() {
    let original = rom_receipt_fixture().selection;
    for field in 0..6 {
        let mut invalid = original.clone();
        match field {
            0 => invalid.partition_offset_bytes = Some(1025),
            1 => invalid.partition_size_bytes = Some(4097),
            2 => invalid.partition_index = Some(4097),
            3 => invalid.partition_offset_bytes = Some(0),
            4 => {
                invalid.partition_index = None;
                invalid.partition_offset_bytes = Some(0);
            }
            _ => {
                invalid.partition_index = None;
            }
        }
        assert!(super::media_rom_env(&invalid).is_err());
    }
}

#[test]
fn historical_live_automatic_receipt_needs_rediscovery_but_manual_stays_eligible() {
    let mut receipt = rom_receipt_fixture();
    assert!(super::validate_live_rom_receipt_selection(&receipt).is_ok());
    receipt.selection.partition_index = None;
    receipt.selection.partition_offset_bytes = None;
    receipt.selection.partition_size_bytes = None;
    assert!(super::validate_live_rom_receipt_selection(&receipt)
        .unwrap_err()
        .contains("Restart"));
    receipt.automatic = false;
    receipt.selection.filesystem = "rom-file".into();
    assert!(super::validate_live_rom_receipt_selection(&receipt).is_ok());
    receipt.selection.partition_size_bytes = Some(4096);
    assert!(super::validate_live_rom_receipt_selection(&receipt).is_err());
}

#[test]
fn new_media_discovery_requires_geometry_and_matches_requested_apm_index() {
    let mut binding = rom_receipt_fixture().selection;
    assert!(super::validate_discovered_partition(&binding, Some(6)).is_ok());
    assert!(super::validate_discovered_partition(&binding, Some(7)).is_err());
    binding.partition_index = None;
    binding.partition_offset_bytes = Some(0);
    binding.partition_size_bytes = Some(binding.source_size);
    assert!(super::validate_discovered_partition(&binding, None).is_ok());
    assert!(super::validate_discovered_partition(&binding, Some(6)).is_err());
    binding.partition_offset_bytes = None;
    binding.partition_size_bytes = None;
    assert!(super::media_rom_env(&binding).is_ok());
    assert!(super::validate_discovered_partition(&binding, None).is_err());
}

#[test]
fn launch_receipt_preserves_partition_provenance_and_loads_historical_records() {
    let receipt = rom_receipt_fixture();
    let mut encoded = serde_json::to_value(&receipt).unwrap();
    assert_eq!(encoded["selection"]["partition_index"], 6);
    assert_eq!(encoded["selection"]["partition_offset_bytes"], 1024);
    assert_eq!(encoded["selection"]["partition_size_bytes"], 4096);
    let decoded: super::RomLaunchReceipt = serde_json::from_value(encoded.clone()).unwrap();
    assert_eq!(decoded.selection.partition_index, Some(6));
    for field in [
        "partition_index",
        "partition_offset_bytes",
        "partition_size_bytes",
    ] {
        encoded["selection"].as_object_mut().unwrap().remove(field);
    }
    let historical: super::RomLaunchReceipt = serde_json::from_value(encoded).unwrap();
    assert_eq!(historical.selection.partition_index, None);
    assert_eq!(historical.selection.partition_offset_bytes, None);
    assert_eq!(historical.selection.partition_size_bytes, None);
}

#[test]
fn exact_rom_lease_refuses_wrong_peer_stale_partial_and_duplicate_runs() {
    let receipt = rom_receipt_fixture();
    let lease = "dry_run=0\nlabel=siliconsheep\nwrapper_pid=11\nemu_pid=12\nstart=100\nemu_start=101\nrundir=/tmp/run-current\nbinary=/emu\nenv=HOME=/exact/home NS_X=1 NS_SHEEP_ROM_NEWWORLD_922=/cache/rom\n";
    assert_eq!(
        super::exact_rom_lease(lease, "/exact/home", &receipt, 12).unwrap(),
        (11, 12, "/tmp/run-current".into())
    );
    assert!(super::exact_rom_lease(lease, "/exact/home", &receipt, 13).is_err());
    assert!(super::exact_rom_lease(lease, "/exact", &receipt, 12).is_err());
    for bad in [
        lease.replace("start=100\n", "start=99\n"),
        lease.replace("emu_start=101\n", ""),
        format!("{}emu_pid=12\n", lease),
        lease.replace("rundir=/tmp/run-current", "rundir=relative"),
        lease.replace("HOME=/exact/home", "OTHER_HOME=/exact/home"),
        lease.replace("HOME=/exact/home", "HOME=/exact/home HOME=/exact/home"),
    ] {
        assert!(
            super::exact_rom_lease(&bad, "/exact/home", &receipt, 12).is_err(),
            "accepted {bad}"
        );
    }
}

#[test]
fn rom_lease_launch_refuses_wrong_rundir_record_and_duplicate_fields() {
    let lease = "dry_run=0\nlabel=siliconsheep\nbinary=/emu\nenv=HOME=/exact/home\n";
    assert!(super::rom_lease_launch_matches(lease, lease));
    for wrong in [
        lease.replace("/emu", "/other"),
        lease.replace("/exact/home", "/other/home"),
        lease.replace("dry_run=0", "dry_run=1"),
        format!("{}env=HOME=/exact/home\n", lease),
    ] {
        assert!(!super::rom_lease_launch_matches(lease, &wrong));
    }
}

#[test]
fn discovered_exact_candidate_families_keep_matching_product_contracts() {
    // HOST discovery-command output exercises the same parser used by automatic
    // media selection. It does not qualify a natural ROM/System pairing.
    for (asset, family, key, suffix) in [
        (
            "rom-newworld-921",
            "v02.24",
            "NS_SHEEP_ROM_NEWWORLD_921",
            "v0224",
        ),
        ("rom-newworld", "v02.27", "NS_SHEEP_ROM_NEWWORLD", "v0227"),
        (
            "rom-newworld-881",
            "v02.27",
            "NS_SHEEP_ROM_NEWWORLD",
            "v0227",
        ),
        (
            "rom-newworld-922",
            "v02.28",
            "NS_SHEEP_ROM_NEWWORLD_922",
            "v0228",
        ),
        (
            "rom-newworld-922-1021",
            "v02.28",
            "NS_SHEEP_ROM_NEWWORLD_922",
            "v0228",
        ),
    ] {
        let mut discovered = rom_receipt_fixture().selection;
        discovered.asset = asset.into();
        discovered.family = family.into();
        super::validate_discovered_partition(&discovered, Some(6)).unwrap();
        let vars = super::media_rom_env(&discovered).unwrap();
        assert_eq!(vars, HashMap::from([(key.into(), discovered.path.clone())]));
        for native in [true, false] {
            assert_eq!(
                super::selected_product_profile(native, Some(&vars)).unwrap(),
                format!(
                    "newworld-{}-product-{}",
                    if native { "native" } else { "legacy" },
                    suffix
                )
            );
        }
        let mut wrong = discovered.clone();
        wrong.family = "v02.13".into();
        assert!(super::media_rom_env(&wrong).is_err());
    }
}

#[test]
fn rom_selection_env_refuses_other_supported_family_path_and_duplicate_keys() {
    let binding = rom_receipt_fixture().selection;
    let env = "HOME=/home with spaces NS_SHEEP_ROM_NEWWORLD_922=/cache/rom";
    assert!(super::rom_selection_matches_env(env, &binding));
    for bad in [
        env.replace("_922", ""),
        env.replace("/cache/rom", "/cache/another"),
        format!("{} NS_SHEEP_ROM_NEWWORLD_922=/cache/rom", env),
        format!("{} NS_SHEEP_ROM_UNKNOWN=/cache/rom", env),
        env.replace("NS_SHEEP_ROM", "FOONS_SHEEP_ROM"),
    ] {
        assert!(
            !super::rom_selection_matches_env(&bad, &binding),
            "accepted {bad}"
        );
    }
    let mut wrong = binding.clone();
    wrong.family = "v02.27".into();
    assert!(!super::rom_selection_matches_env(env, &wrong));
}

#[test]
fn rom_launch_receipt_refused_publication_preserves_previous_generation() {
    let path = std::env::temp_dir().join(format!(
        "rom-receipt-{}-{}",
        std::process::id(),
        std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_nanos()
    ));
    fs::create_dir(&path).unwrap();
    fs::write(path.join("rom-source.json"), b"previous successful launch").unwrap();
    // An impossible PID cannot certify spawn success or overwrite a live receipt.
    assert!(super::publish_rom_launch_receipt(
        &path,
        u32::MAX,
        100_000,
        8,
        true,
        &rom_receipt_fixture().selection
    )
    .is_err());
    assert_eq!(
        fs::read(path.join("rom-source.json")).unwrap(),
        b"previous successful launch"
    );
    fs::remove_dir_all(path).unwrap();
}

#[test]
fn managed_lease_matches_the_exact_vm_home() {
    let lease = "label=siliconsheep\nwrapper_pid=3131\nenv=FOO=1 HOME=/Users/Test/Application Support/SheepStation/VMs/Mac.sheepvm NS_X=1\nemu_pid=4242\n";
    assert_eq!(
        emulator_processes_from_lease(
            lease,
            "/Users/Test/Application Support/SheepStation/VMs/Mac.sheepvm",
        ),
        Some((3131, 4242))
    );
    assert_eq!(
        emulator_processes_from_lease(
            lease,
            "/Users/Test/Application Support/SheepStation/VMs/Mac",
        ),
        None
    );
}

// macOS ps comm reports the executable path; other Unix platforms may only
// report a basename, so these controls do not claim cross-platform support.
// Use a real native child: a shell script reports its interpreter through
// ps, so it cannot certify matching a renamed executable's actual path.
#[cfg(target_os = "macos")]
struct ManagedIdentityFixture {
    dir: std::path::PathBuf,
    binary: std::path::PathBuf,
    child: std::process::Child,
}

#[cfg(target_os = "macos")]
impl ManagedIdentityFixture {
    fn new(name: &str) -> Self {
        static SERIAL: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
        let nonce = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_nanos();
        let dir = loop {
            let seq = SERIAL.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
            let candidate = std::env::temp_dir().join(format!(
                "managed identity {} {nonce} {seq}",
                std::process::id()
            ));
            match fs::create_dir(&candidate) {
                Ok(()) => break candidate,
                Err(err) if err.kind() == std::io::ErrorKind::AlreadyExists => continue,
                Err(err) => panic!("cannot create managed identity fixture dir: {err}"),
            }
        };
        let src = dir.join("stub.c");
        // Build a single-slice native Mach-O stub instead of copying /bin/sleep.
        // On macOS 27.0 (M5), /bin/sleep is a fat x86_64/arm64e/arm64e.x1 system
        // binary: executing an unsigned copy fails AMFI (SIGKILL Code Signature
        // Invalid) and triggers a NULL+8 SIGSEGV in syspolicyd
        // (Security::Universal::architecture), causing launchd to throttle
        // syspolicyd and deadlock WindowServer via tccd.
        fs::write(
            &src,
            "#include <unistd.h>\nint main(void) { sleep(60); return 0; }\n",
        )
        .unwrap();
        let binary = dir.join(name);
        let cc = std::process::Command::new("cc")
            .arg(&src)
            .arg("-o")
            .arg(&binary)
            .output()
            .expect("failed to invoke cc for ManagedIdentityFixture stub");
        assert!(
            cc.status.success(),
            "cc failed building ManagedIdentityFixture stub: {}",
            String::from_utf8_lossy(&cc.stderr)
        );
        let _ = fs::remove_file(&src);
        let child = std::process::Command::new(&binary).spawn().unwrap();
        Self { dir, binary, child }
    }

    fn matches(&self, expected: &Path) -> bool {
        super::lease_emulator_identity_matches(
            &format!("binary={}\n", expected.display()),
            self.child.id(),
        )
    }
}

#[cfg(target_os = "macos")]
impl Drop for ManagedIdentityFixture {
    fn drop(&mut self) {
        // Reap only this test's owned child, even when an assertion fails.
        let _ = self.child.kill();
        let _ = self.child.wait();
        let _ = fs::remove_dir_all(&self.dir);
    }
}

#[cfg(target_os = "macos")]
#[test]
fn managed_executable_identity_accepts_standard_and_renamed_builds() {
    for name in [
        "SheepShaver",
        "SheepShaver-qualified-e8cd",
        "Custom Emulator",
    ] {
        let fixture = ManagedIdentityFixture::new(name);
        assert!(fixture.matches(&fixture.binary), "rejected {name}");
    }
}

#[cfg(target_os = "macos")]
#[test]
fn managed_executable_identity_rejects_another_path_with_same_basename() {
    let fixture = ManagedIdentityFixture::new("SheepShaver");
    let other_dir = fixture.dir.join("other");
    fs::create_dir(&other_dir).unwrap();
    let other = other_dir.join("SheepShaver");
    fs::copy(&fixture.binary, &other).unwrap();
    assert!(!fixture.matches(&other));
}

#[cfg(target_os = "macos")]
#[test]
fn managed_executable_identity_resolves_configured_symlinks() {
    let fixture = ManagedIdentityFixture::new("Custom Emulator");
    let alias = fixture.dir.join("configured alias");
    std::os::unix::fs::symlink(&fixture.binary, &alias).unwrap();
    assert!(fixture.matches(&alias));
}

#[cfg(target_os = "macos")]
#[test]
fn managed_executable_identity_refuses_missing_or_relative_paths() {
    let fixture = ManagedIdentityFixture::new("SheepShaver");
    assert!(!fixture.matches(&fixture.dir.join("missing")));
    assert!(!fixture.matches(Path::new("SheepShaver")));
    assert!(!fixture.matches(Path::new("")));
    assert!(!super::lease_emulator_identity_matches(
        "",
        fixture.child.id()
    ));
}

#[cfg(target_os = "macos")]
#[test]
fn managed_executable_identity_refuses_an_exited_process() {
    let mut fixture = ManagedIdentityFixture::new("SheepShaver-qualified-e8cd");
    fixture.child.kill().unwrap();
    fixture.child.wait().unwrap();
    assert!(!fixture.matches(&fixture.binary));
}

#[cfg(unix)]
#[test]
fn managed_process_lineage_accepts_descendants_not_unrelated_pids() {
    use super::process_is_descendant_of;

    let current = std::process::id();
    let parent = unsafe { libc::getppid() as u32 };
    assert!(process_is_descendant_of(current, current));
    assert!(process_is_descendant_of(current, parent));
    assert!(!process_is_descendant_of(parent, current));
}

#[test]
fn mouse_grab_scale_validation_matches_emulator_range() {
    assert!(validate_vm_setting_value("mousegrabscale", "25").is_ok());
    assert!(validate_vm_setting_value("mousegrabscale", "150").is_ok());
    assert!(validate_vm_setting_value("mousegrabscale", "400").is_ok());
    assert!(validate_vm_setting_value("mousegrabscale", "24").is_err());
    assert!(validate_vm_setting_value("mousegrabscale", "401").is_err());
    assert!(validate_vm_setting_value("mousegrabscale", "fast").is_err());
    assert!(validate_vm_setting_value("frameskip", "anything").is_ok());
}

#[test]
fn altivec_validation_accepts_true_or_false_only() {
    assert!(validate_vm_setting_value("altivec", "true").is_ok());
    assert!(validate_vm_setting_value("altivec", "false").is_ok());
    for bad in ["", "1", "0", "yes", "TRUE", "False", "auto"] {
        let err = validate_vm_setting_value("altivec", bad)
            .expect_err(&format!("altivec={bad:?} must be refused"));
        assert!(
            err.contains("'true'") && err.contains("'false'"),
            "unexpected error for {bad:?}: {err}"
        );
    }
    assert!(!crate::vm::is_newworld_profile_owned_pref("altivec"));
}

#[test]
fn mouse_connection_and_usb_width_round_trip_independently() {
    let mut pf = crate::prefs::PrefsFile::parse(
        "mousebus usb\nmousebus adb\nusbmouse16bit true\nusbmouse16bit false\n",
    );
    for (key, value) in [
        ("usbmouse16bit", "false"),
        ("mousebus", "adb"),
        ("mousebus", "auto"),
    ] {
        validate_vm_setting_value(key, value).unwrap();
        apply_vm_setting_policy(&mut pf, "newworld", key, value);
    }
    let saved = pf.serialize();
    assert_eq!(saved.matches("mousebus ").count(), 1);
    assert_eq!(saved.matches("usbmouse16bit ").count(), 1);
    let restored = crate::prefs::PrefsFile::parse(&saved);
    assert_eq!(restored.get("mousebus"), Some("auto"));
    assert_eq!(restored.get_bool("usbmouse16bit"), Some(false));
    assert!(validate_vm_setting_value("mousebus", "usb").is_ok());
    assert!(validate_vm_setting_value("usbmouse16bit", "true").is_ok());
    assert!(validate_vm_setting_value("mousebus", "16").is_err());
    assert!(validate_vm_setting_value("usbmouse16bit", "adb").is_err());
}

#[test]
fn cpuclock_validation_and_policy_match_emulator_range() {
    assert!(validate_vm_setting_value("cpuclock", "").is_ok());
    assert!(validate_vm_setting_value("cpuclock", "0").is_ok());
    assert!(validate_vm_setting_value("cpuclock", "100").is_ok());
    assert!(validate_vm_setting_value("cpuclock", "400").is_ok());
    assert!(validate_vm_setting_value("cpuclock", "900").is_ok());
    assert!(validate_vm_setting_value("cpuclock", "2000").is_ok());
    for bad in ["99", "2001", "-100", "fast", "900M"] {
        assert!(
            validate_vm_setting_value("cpuclock", bad).is_err(),
            "cpuclock={bad:?} must be refused"
        );
    }
    assert!(!crate::vm::is_newworld_profile_owned_pref("cpuclock"));

    let mut pf = crate::prefs::PrefsFile::parse("cpuclock 400\ncpuclock 500\n");
    apply_vm_setting_policy(&mut pf, "newworld", "cpuclock", "733");
    let reparsed = crate::prefs::PrefsFile::parse(&pf.serialize());
    assert_eq!(reparsed.get_all("cpuclock"), vec!["733"]);

    apply_vm_setting_policy(&mut pf, "newworld", "cpuclock", "");
    let cleared = crate::prefs::PrefsFile::parse(&pf.serialize());
    assert!(cleared.get_all("cpuclock").is_empty());

    apply_vm_setting_policy(&mut pf, "newworld", "cpuclock", "400");
    apply_vm_setting_policy(&mut pf, "newworld", "cpuclock", "0");
    assert!(crate::prefs::PrefsFile::parse(&pf.serialize())
        .get_all("cpuclock")
        .is_empty());
}

#[test]
fn cpuspeed_validation_and_policy_match_pacer_range() {
    assert!(validate_vm_setting_value("cpuspeed", "").is_ok());
    assert!(validate_vm_setting_value("cpuspeed", "1").is_ok());
    assert!(validate_vm_setting_value("cpuspeed", "25").is_ok());
    assert!(validate_vm_setting_value("cpuspeed", "100").is_ok());
    for bad in ["0", "101", "-5", "fast", "50%"] {
        assert!(
            validate_vm_setting_value("cpuspeed", bad).is_err(),
            "cpuspeed={bad:?} must be refused"
        );
    }
    assert!(!crate::vm::is_newworld_profile_owned_pref("cpuspeed"));

    let mut pf = crate::prefs::PrefsFile::parse("cpuspeed 50\ncpuspeed 25\n");
    apply_vm_setting_policy(&mut pf, "newworld", "cpuspeed", "40");
    let reparsed = crate::prefs::PrefsFile::parse(&pf.serialize());
    assert_eq!(reparsed.get_all("cpuspeed"), vec!["40"]);

    apply_vm_setting_policy(&mut pf, "newworld", "cpuspeed", "100");
    assert!(crate::prefs::PrefsFile::parse(&pf.serialize())
        .get_all("cpuspeed")
        .is_empty());

    apply_vm_setting_policy(&mut pf, "newworld", "cpuspeed", "25");
    apply_vm_setting_policy(&mut pf, "newworld", "cpuspeed", "");
    assert!(crate::prefs::PrefsFile::parse(&pf.serialize())
        .get_all("cpuspeed")
        .is_empty());
}

#[test]
fn disk_transfer_mode_env_maps_all_modes_and_scrubs_stale_overlays() {
    let mut vars = HashMap::new();
    vars.insert(super::ATA_DISK_DMA_ENV.to_string(), "1".to_string());
    vars.insert(super::ATAPI_DMA_ENV.to_string(), "0".to_string());
    vars.insert("NS_JIT_VERIFY".to_string(), "1".to_string());

    // Automatic (None / Some("auto")) scrubs both keys so emulator defaults apply.
    super::apply_disk_transfer_mode_env(true, None, &mut vars).unwrap();
    assert!(!vars.contains_key(super::ATA_DISK_DMA_ENV));
    assert!(!vars.contains_key(super::ATAPI_DMA_ENV));
    assert_eq!(vars.get("NS_JIT_VERIFY").map(String::as_str), Some("1"));

    // Full DMA sets both fixed-disk MWDMA and ATAPI CD-ROM DMA to 1.
    super::apply_disk_transfer_mode_env(true, Some("dma"), &mut vars).unwrap();
    assert_eq!(
        vars.get(super::ATA_DISK_DMA_ENV).map(String::as_str),
        Some("1")
    );
    assert_eq!(
        vars.get(super::ATAPI_DMA_ENV).map(String::as_str),
        Some("1")
    );

    // Mixed CD-ROM DMA sets disk PIO (0) and CD-ROM DMA (1).
    super::apply_disk_transfer_mode_env(true, Some("cd-dma"), &mut vars).unwrap();
    assert_eq!(
        vars.get(super::ATA_DISK_DMA_ENV).map(String::as_str),
        Some("0")
    );
    assert_eq!(
        vars.get(super::ATAPI_DMA_ENV).map(String::as_str),
        Some("1")
    );

    // Compatibility PIO forces both to 0.
    super::apply_disk_transfer_mode_env(true, Some("pio"), &mut vars).unwrap();
    assert_eq!(
        vars.get(super::ATA_DISK_DMA_ENV).map(String::as_str),
        Some("0")
    );
    assert_eq!(
        vars.get(super::ATAPI_DMA_ENV).map(String::as_str),
        Some("0")
    );

    // Old World / New Classic scrubs both keys regardless of stored mode.
    super::apply_disk_transfer_mode_env(false, Some("dma"), &mut vars).unwrap();
    assert!(!vars.contains_key(super::ATA_DISK_DMA_ENV));
    assert!(!vars.contains_key(super::ATAPI_DMA_ENV));

    // Unknown values fail closed.
    assert!(super::apply_disk_transfer_mode_env(true, Some("udma66"), &mut vars).is_err());
}

#[test]
fn update_vm_setting_validates_and_persists_altivec_for_newworld_and_newclassic() {
    crate::manifest_store::test_run_isolated_fork_control(
            "main_tests::update_vm_setting_validates_and_persists_altivec_for_newworld_and_newclassic_isolated_worker",
        );
}

#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn update_vm_setting_validates_and_persists_altivec_for_newworld_and_newclassic_isolated_worker() {
    let root = std::env::temp_dir().join(format!(
        "ns-altivec-setting-{}-{}",
        std::process::id(),
        std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_nanos()
    ));
    let nw_id = "newworld.sheepvm";
    let nc_id = "newclassic.sheepvm";
    for id in [nw_id, nc_id] {
        let bundle = root.join(id);
        fs::create_dir_all(&bundle).unwrap();
        fs::write(bundle.join("prefs"), "machine newworld\nramsize 256M\n").unwrap();
    }
    crate::vm::set_acceptance_vm_library(root.clone()).unwrap();
    let profiles = vec![
        profile_from_json(serde_json::json!({
            "id": nw_id,
            "name": "Coherent NewWorld",
            "machine_target": "newworld",
        })),
        profile_from_json(serde_json::json!({
            "id": nc_id,
            "name": "New Classic",
            "machine_target": "newworld",
            "system_architecture": "newclassic",
        })),
    ];
    fs::write(
        root.join("vms.json"),
        serde_json::to_vec(&profiles).unwrap(),
    )
    .unwrap();

    let state = AppState {
        running: Mutex::new(HashMap::new()),
        inspector: Arc::new(Mutex::new(HashMap::new())),
        next_run_id: Arc::new(AtomicU64::new(1)),
        su_offer_deferred: Mutex::new(HashSet::new()),
        writable_converged: Mutex::new(HashMap::new()),
        writable_converging: Arc::new(Mutex::new(HashSet::new())),
        last_focused_sdl3_vm_id: Arc::new(Mutex::new(None)),
        sleeping_vm_ids: Arc::new(Mutex::new(HashSet::new())),
        host_sleep_paused_vm_ids: Arc::new(Mutex::new(HashSet::new())),
        guest_settings_state: Arc::new(Mutex::new(
            crate::guest_settings::HostGuestSettingsState::default(),
        )),
        snapshot_ops_in_flight: Mutex::new(HashSet::new()),
        launches_in_flight: Mutex::new(HashSet::new()),
        stopped_ops_in_flight: Mutex::new(HashSet::new()),
        pending_app_quit: std::sync::atomic::AtomicBool::new(false),
        library_ready: std::sync::atomic::AtomicBool::new(false),
        app_quitting: std::sync::atomic::AtomicBool::new(false),
        mcp: crate::mcp::McpRuntime::open_ephemeral(),
        mcp_frame_tracker: Arc::new(crate::mcp::rpc_backend::RpcFrameTracker::default()),
    };

    for id in [nw_id, nc_id] {
        let err = update_vm_setting_for_state(id, "altivec", "bogus", &state).unwrap_err();
        assert!(err.contains("'true'") && err.contains("'false'"), "{err}");
        assert_eq!(
            crate::prefs::load_prefs(&root.join(id).join("prefs"))
                .unwrap()
                .get("altivec"),
            None
        );

        update_vm_setting_for_state(id, "altivec", "false", &state).unwrap();
        crate::vm::enforce_newworld_prefs_file(id).unwrap();
        assert_eq!(
            crate::prefs::load_prefs(&root.join(id).join("prefs"))
                .unwrap()
                .get("altivec"),
            Some("false"),
            "launch normalization must preserve altivec=false for {id}"
        );

        update_vm_setting_for_state(id, "altivec", "true", &state).unwrap();
        crate::vm::enforce_newworld_prefs_file(id).unwrap();
        assert_eq!(
            crate::prefs::load_prefs(&root.join(id).join("prefs"))
                .unwrap()
                .get("altivec"),
            Some("true"),
            "launch normalization must preserve altivec=true for {id}"
        );
    }

    // Running Mac refuses altivec edits cleanly without changing prefs.
    let child = std::process::Command::new("/bin/sh")
        .args(["-c", "exit 0"])
        .spawn()
        .unwrap();
    let lease = crate::vm::lock_storage(nw_id).unwrap();
    state.running.lock().unwrap().insert(
        nw_id.to_string(),
        RunningVm {
            child,
            startup_sound: None,
            console_transport: crate::vm::ConsoleTransport::Sdl3,
            launched_at_ms: 0,
            run_id: Arc::new(AtomicU64::new(1)),
            rpc: None,
            rpc_borrowed: false,
            managed_by_sheep: false,
            rom_selection: None,
            _companion: None,
            os93_companion: None,
            unclassic_disk_attached: false,
            guest_services: None,
            _storage_lock: lease,
            env_vars: None,
            resolved_machine_type: None,
            resolved_machine_capability: None,
            guest_vm_runtime_status: Arc::new(Mutex::new(GuestVmRuntimeStatus::default())),
            launch_queue: Arc::new(Mutex::new(LaunchQueueState::default())),
            shutdown_watch: Arc::new(Mutex::new(crate::shutdown_watch::ShutdownWatch::default())),
            thumbnail_stop: ThumbnailStopSignal::new(),
            reader_thread: None,
            event_thread: None,
            thumbnail_thread: None,
            printer_watcher: None,
            pending_restore_swap_guard: None,
                log_path: None,
        },
    );
    let running_err = update_vm_setting_for_state(nw_id, "altivec", "false", &state).unwrap_err();
    assert!(running_err.contains("Shut down this Mac"), "{running_err}");
    assert_eq!(
        crate::prefs::load_prefs(&root.join(nw_id).join("prefs"))
            .unwrap()
            .get("altivec"),
        Some("true")
    );

    let mut rv = state.running.lock().unwrap().remove(nw_id).unwrap();
    let _ = rv.child.wait();
    drop(rv);
    let _ = fs::remove_dir_all(&root);
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn shared_folder_preflight_requires_a_writable_directory_and_cleans_its_probe() {
    let root = std::env::temp_dir().join(format!(
        "siliconsheep-shared-folder-test-{}",
        std::process::id()
    ));
    let _ = std::fs::remove_dir_all(&root);
    std::fs::create_dir_all(&root).unwrap();
    let canonical = preflight_shared_folder(&root).unwrap();
    assert_eq!(canonical, root.canonicalize().unwrap());
    assert_eq!(std::fs::read_dir(&root).unwrap().count(), 0);

    let file = root.join("not-a-directory");
    std::fs::write(&file, b"x").unwrap();
    assert!(preflight_shared_folder(&file)
        .unwrap_err()
        .contains("is not a directory"));
    assert!(preflight_shared_folder(&root.join("missing"))
        .unwrap_err()
        .contains("missing or inaccessible"));
    std::fs::remove_dir_all(&root).unwrap();
}

#[test]
fn shared_folder_path_limit_reserves_guest_child_headroom() {
    assert_eq!(EXTFS_MAX_PATH_BYTES, 1024);
    assert!(EXTFS_GUEST_CHILD_HEADROOM >= 32);
}

#[test]
fn shared_folder_changes_are_rejected_while_the_vm_is_running() {
    assert!(ensure_shared_folder_change_allowed(false).is_ok());
    assert_eq!(
        ensure_shared_folder_change_allowed(true).unwrap_err(),
        "Shut down this Mac before changing its shared folder."
    );
}

#[test]
fn guest_inbox_requires_all_shared_folders_disconnected() {
    use super::guest_inbox_shares_disconnected as allowed;
    use crate::prefs::PrefsFile;
    for primary in ["false", "/dev/null"] {
        let base = format!("extfs {primary}\n");
        assert!(allowed(&PrefsFile::parse(&base)));
        for root in ["/tmp/shared", "ro:Docs=/tmp/docs", "invalid"] {
            assert!(!allowed(&PrefsFile::parse(&format!(
                "{base}extfs_root {root}\n"
            ))));
        }
    }
    assert!(!allowed(&PrefsFile::parse("extfs /tmp/shared\n")));
    assert!(!allowed(&PrefsFile::parse("")));
}

#[test]
fn extfs_root_spec_parses_formats_and_allows_readonly_preflight() {
    assert_eq!(
        super::parse_extfs_root_spec("/Users/example/Docs"),
        Some((None, "/Users/example/Docs".to_string(), false))
    );
    assert_eq!(
        super::parse_extfs_root_spec("ro:/Users/example/Music"),
        Some((None, "/Users/example/Music".to_string(), true))
    );
    assert_eq!(
        super::parse_extfs_root_spec("ro:Archive=/Users/example/Old"),
        Some((
            Some("Archive".to_string()),
            "/Users/example/Old".to_string(),
            true
        ))
    );
    assert_eq!(super::parse_extfs_root_spec("relative/path"), None);
    assert_eq!(
        super::format_extfs_root_spec(Path::new("/tmp/a"), Some("Work:Dir=1"), true).unwrap(),
        "ro:Work-Dir-1=/tmp/a"
    );

    let base =
        std::env::temp_dir().join(format!("siliconsheep-extfs-ro-test-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&base);
    let dir = base.join("share");
    let lib = base.join("library");
    std::fs::create_dir_all(&dir).unwrap();
    std::fs::create_dir_all(&lib).unwrap();
    std::fs::write(lib.join("vms.json"), b"[]").unwrap();
    let canonical = super::preflight_shared_folder_with_mode(&dir, true).unwrap();
    assert_eq!(canonical, dir.canonicalize().unwrap());

    // Borrowed StorageLock path (matching with_vm_storage_lease while running):
    crate::vm::test_with_library_root(&lib, || {
        let vm_id = format!("extfs-root-lease-test-{}", std::process::id());
        let vm_dir = crate::vm::vm_dir_for(&vm_id);
        std::fs::create_dir_all(&vm_dir).unwrap();
        std::fs::write(vm_dir.join("prefs"), "").unwrap();
        let lock = crate::vm::lock_storage(&vm_id).unwrap();
        let (added_canon, added_spec) =
            super::add_shared_folder_root_prefs_impl(&vm_id, &dir, Some("Archive"), true, &lock)
                .unwrap();
        assert_eq!(added_canon, canonical.to_string_lossy());
        assert!(added_spec.starts_with("ro:Archive="));
        let pf = crate::prefs::load_prefs(&vm_dir.join("prefs")).unwrap();
        assert_eq!(pf.get_all("extfs_root"), vec![added_spec.as_str()]);
        super::remove_shared_folder_root_prefs_impl(&vm_id, &added_canon, &lock).unwrap();
        let pf_after = crate::prefs::load_prefs(&vm_dir.join("prefs")).unwrap();
        assert!(pf_after.get_all("extfs_root").is_empty());
        drop(lock);
    });
    std::fs::remove_dir_all(&base).unwrap();
}

fn handed_over_test_volume() -> crate::vm::WritableVolume {
    crate::vm::WritableVolume {
        path: "/tmp/work.dsk".to_string(),
        kind: crate::vm::WRITABLE_VOLUME_WORK_DISK.to_string(),
        label: "Work Disk".to_string(),
        read_only: false,
        attach_at_start: false,
        handover_dir: Some("/tmp/handover".to_string()),
        retained_handover_dir: None,
        retained_baseline_sha256: None,
        host_ownership_uncertain: false,
        source_path: None,
        source_sha256: None,
        bytes: 1024,
        session_only: false,
    }
}

#[test]
fn name_refusal_closes_before_restoring_guest_ownership_and_preserves_the_folder() {
    let events = std::rc::Rc::new(std::cell::RefCell::new(Vec::new()));
    let mut record = handed_over_test_volume();
    let close_events = events.clone();
    let persist_events = events.clone();
    let result = crate::recover_refused_put_back(
        &mut record,
        "/tmp/work.dsk",
        std::path::Path::new("/tmp/handover"),
        "bad character",
        "baseline-sha256",
        move || {
            close_events.borrow_mut().push("close");
            Ok(None)
        },
        move |updated: &crate::vm::WritableVolume| {
            assert!(!updated.is_handed_over());
            assert_eq!(
                updated.retained_handover_dir.as_deref(),
                Some("/tmp/handover")
            );
            persist_events.borrow_mut().push("persist");
            Ok(())
        },
    )
    .unwrap();
    assert_eq!(&*events.borrow(), &["persist", "close"]);
    assert_eq!(result.outcome, crate::volumes::OUTCOME_NAME_REFUSED);
    assert_eq!(result.folder.as_deref(), Some("/tmp/handover"));
}

#[test]
fn failed_re_presentation_remains_durably_retryable_without_active_host_ownership() {
    let mut record = handed_over_test_volume();
    let result = crate::recover_refused_put_back(
        &mut record,
        "/tmp/work.dsk",
        std::path::Path::new("/tmp/handover"),
        "bad character",
        "baseline-sha256",
        || {
            Ok(Some(crate::volumes::VolumeStatus {
                outcome: crate::volumes::OUTCOME_TIMEOUT.to_string(),
                error: Some("timed out".to_string()),
                ..Default::default()
            }))
        },
        |_| Ok(()),
    )
    .unwrap();
    assert!(!record.is_handed_over());
    assert_eq!(
        record.retained_handover_dir.as_deref(),
        Some("/tmp/handover")
    );
    assert_eq!(
        result.outcome,
        crate::volumes::OUTCOME_NAME_REFUSED_REPRESENT_FAILED
    );
    assert!(result.message.contains("will be offered again"));
}

#[test]
fn re_presentation_transport_failure_is_a_distinct_fail_closed_result() {
    let mut record = handed_over_test_volume();
    let result = crate::recover_refused_put_back(
        &mut record,
        "/tmp/work.dsk",
        std::path::Path::new("/tmp/handover"),
        "bad character",
        "baseline-sha256",
        || Err("RPC connection lost".to_string()),
        |_| Ok(()),
    )
    .unwrap();
    assert!(!record.is_handed_over());
    assert_eq!(
        record.retained_handover_dir.as_deref(),
        Some("/tmp/handover")
    );
    assert_eq!(
        result.outcome,
        crate::volumes::OUTCOME_NAME_REFUSED_REPRESENT_FAILED
    );
    assert!(result.message.contains("RPC connection lost"));
}

#[test]
fn persistence_failure_prevents_re_presentation_and_keeps_durable_host_ownership() {
    let mut record = handed_over_test_volume();
    let close_called = std::cell::Cell::new(false);
    let error = crate::recover_refused_put_back(
        &mut record,
        "/tmp/work.dsk",
        std::path::Path::new("/tmp/handover"),
        "bad character",
        "baseline-sha256",
        || {
            close_called.set(true);
            Ok(None)
        },
        |_| {
            Err(crate::manifest_store::CommitError::BeforePublish(
                "injected manifest persistence failure".into(),
            ))
        },
    )
    .unwrap_err();
    assert!(error.contains("injected manifest persistence failure"));
    assert!(
        !close_called.get(),
        "the guest must not receive a disk whose durable ownership transition failed"
    );
    assert!(record.is_handed_over());
    assert!(record.retained_handover_dir.is_none());
}

#[test]
fn retained_recovery_blocks_direct_add_files_and_baseline_drift_before_mutation() {
    let root = std::env::temp_dir().join(format!(
        "siliconsheep-retained-baseline-{}",
        std::process::id()
    ));
    let _ = std::fs::remove_dir_all(&root);
    std::fs::create_dir_all(&root).unwrap();
    let disk = root.join("work.dsk");
    std::fs::write(&disk, b"guest baseline").unwrap();
    let mut record = handed_over_test_volume();
    record.path = disk.to_string_lossy().into_owned();
    record.handover_dir = None;
    record.retained_handover_dir = Some(root.join("saved").to_string_lossy().into_owned());
    record.retained_baseline_sha256 = Some(crate::vm::disk_sha256(&disk).unwrap());

    assert!(crate::ensure_drop_allowed(&record)
        .unwrap_err()
        .contains("saved host changes"));
    assert!(crate::verify_retained_baseline(&record, &disk).is_ok());
    std::fs::write(&disk, b"guest changed after re-presentation").unwrap();
    let before_retry = std::fs::read(&disk).unwrap();
    assert!(crate::verify_retained_baseline(&record, &disk)
        .unwrap_err()
        .contains("refused before any disk mutation"));
    assert_eq!(std::fs::read(&disk).unwrap(), before_retry);
    let _ = std::fs::remove_dir_all(&root);
}

#[test]
fn ui_acceptance_requires_the_exact_isolated_library_shape() {
    let normal = vec!["silicon-sheep".to_string()];
    assert_eq!(parse_ui_acceptance_library(&normal).unwrap(), None);

    let valid = [
        "silicon-sheep",
        "--ui-acceptance",
        "--library",
        "/tmp/ui-vms",
    ]
    .map(str::to_string);
    assert_eq!(
        parse_ui_acceptance_library(&valid).unwrap(),
        Some("/tmp/ui-vms")
    );

    for invalid in [
        vec!["silicon-sheep", "--ui-acceptance"],
        vec!["silicon-sheep", "--ui-acceptance", "/tmp/ui-vms"],
        vec![
            "silicon-sheep",
            "--ui-acceptance",
            "--library",
            "/tmp/ui-vms",
            "extra",
        ],
    ] {
        let invalid = invalid.into_iter().map(str::to_string).collect::<Vec<_>>();
        assert!(parse_ui_acceptance_library(&invalid).is_err());
    }
}

fn write_minimal_native_hfsplus_image(path: &Path) {
    let mut image = vec![0u8; 6 * 512];
    // Block 0: Driver Descriptor Map ("ER", 512-byte blocks, 6 total blocks).
    image[0..2].copy_from_slice(b"ER");
    image[2..4].copy_from_slice(&512u16.to_be_bytes());
    image[4..8].copy_from_slice(&6u32.to_be_bytes());
    // Block 1: APM partition 1 (Apple_partition_map self-entry).
    let p1 = 512;
    image[p1..p1 + 2].copy_from_slice(b"PM");
    image[p1 + 4..p1 + 8].copy_from_slice(&2u32.to_be_bytes());
    image[p1 + 8..p1 + 12].copy_from_slice(&1u32.to_be_bytes());
    image[p1 + 12..p1 + 16].copy_from_slice(&2u32.to_be_bytes());
    image[p1 + 48..p1 + 48 + b"Apple_partition_map".len()].copy_from_slice(b"Apple_partition_map");
    // Block 2: APM partition 2 (writable Apple_HFS at blocks 3..6).
    let p2 = 2 * 512;
    image[p2..p2 + 2].copy_from_slice(b"PM");
    image[p2 + 4..p2 + 8].copy_from_slice(&2u32.to_be_bytes());
    image[p2 + 8..p2 + 12].copy_from_slice(&3u32.to_be_bytes());
    image[p2 + 12..p2 + 16].copy_from_slice(&3u32.to_be_bytes());
    image[p2 + 48..p2 + 48 + b"Apple_HFS".len()].copy_from_slice(b"Apple_HFS");
    image[p2 + 0x58..p2 + 0x5c].copy_from_slice(&0x20u32.to_be_bytes());
    // Block 5 (start + 2): minimal non-journaled HFS+ volume header ("H+").
    let vh = (3 + 2) * 512;
    image[vh..vh + 2].copy_from_slice(b"H+");
    fs::write(path, image).unwrap();
}

#[test]
fn gui_launch_arms_writable_volumes_for_get_writable_volumes() {
    let raw_root = std::env::temp_dir().join(format!(
        "siliconsheep-armed-volumes-{}-{}",
        std::process::id(),
        std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_nanos()
    ));
    fs::create_dir_all(&raw_root).unwrap();
    let root = raw_root.canonicalize().unwrap();
    let lib_dir = root.join("library");
    let tools_dir = root.join("tools");
    fs::create_dir_all(&lib_dir).unwrap();
    fs::create_dir_all(&tools_dir).unwrap();

    let helper_src = sheepstation_core::test_support::repo_root()
        .join("SheepShaver/tools/native-hfsplus.py");
    fs::copy(&helper_src, tools_dir.join("native-hfsplus.py")).unwrap();

    let armed_dir = lib_dir.join("armed-work.sheepvm");
    let armed_vols = armed_dir.join("volumes");
    let armed_combined = armed_dir.join("combined.dsk");
    let armed_work = armed_vols.join("work.dsk");
    fs::create_dir_all(&armed_vols).unwrap();
    fs::write(&armed_combined, b"combined").unwrap();
    write_minimal_native_hfsplus_image(&armed_work);
    fs::write(
        armed_dir.join("prefs"),
        "vncserver false\nnosound true\nramsize 268435456\n",
    )
    .unwrap();

    let handed_dir = lib_dir.join("handed-over.sheepvm");
    let handed_vols = handed_dir.join("volumes");
    let handed_combined = handed_dir.join("combined.dsk");
    let handed_work = handed_vols.join("work.dsk");
    fs::create_dir_all(&handed_vols).unwrap();
    fs::write(&handed_combined, b"combined").unwrap();
    write_minimal_native_hfsplus_image(&handed_work);
    fs::write(
        handed_dir.join("prefs"),
        "vncserver false\nnosound true\nramsize 268435456\n",
    )
    .unwrap();

    let unarmed_dir = lib_dir.join("unarmed.sheepvm");
    let unarmed_combined = unarmed_dir.join("combined.dsk");
    fs::create_dir_all(&unarmed_dir).unwrap();
    fs::write(&unarmed_combined, b"combined").unwrap();
    fs::write(
        unarmed_dir.join("prefs"),
        "vncserver false\nnosound true\nramsize 268435456\n",
    )
    .unwrap();

    let profiles = vec![
        profile_from_json(serde_json::json!({
            "id": "armed-work.sheepvm",
            "disk_paths": [armed_combined.to_string_lossy()],
            "active_boot_partition": 6,
            "writable_volumes": [writable_volume_json(
                "work-disk",
                armed_work.to_str().unwrap(),
                serde_json::json!({}),
            )],
        })),
        profile_from_json(serde_json::json!({
            "id": "handed-over.sheepvm",
            "disk_paths": [handed_combined.to_string_lossy()],
            "active_boot_partition": 6,
            "writable_volumes": [writable_volume_json(
                "work-disk",
                handed_work.to_str().unwrap(),
                serde_json::json!({
                    "attach_at_start": false,
                    "handover_dir": handed_dir.join("handover").to_string_lossy(),
                }),
            )],
        })),
        profile_from_json(serde_json::json!({
            "id": "unarmed.sheepvm",
            "disk_paths": [unarmed_combined.to_string_lossy()],
            "active_boot_partition": 6,
        })),
    ];
    fs::write(
        lib_dir.join("vms.json"),
        serde_json::to_vec_pretty(&profiles).unwrap(),
    )
    .unwrap();

    let rom_path = tools_dir.join("MacOS.rom");
    fs::write(&rom_path, b"rom").unwrap();
    let rom_json_path = tools_dir.join("rom.json");
    let rom_payload = serde_json::to_string(&crate::vm::MediaRom {
        path: rom_path.to_string_lossy().into_owned(),
        family: "v02.28".into(),
        asset: "rom-newworld-922".into(),
        sha256: "test-sha256".into(),
        md5: "test-md5".into(),
        source_path: armed_combined.to_string_lossy().into_owned(),
        source_size: 4096,
        source_mtime_ns: 1,
        filesystem: "hfs".into(),
        catalog_path: "ROM".into(),
        partition_index: Some(6),
        partition_offset_bytes: Some(512),
        partition_size_bytes: Some(512),
    })
    .unwrap();
    fs::write(&rom_json_path, rom_payload).unwrap();

    let emu_stub = tools_dir.join("SheepShaver");
    fs::write(&emu_stub, "#!/bin/sh\nexec sleep 30\n").unwrap();
    fs::set_permissions(&emu_stub, fs::Permissions::from_mode(0o755)).unwrap();

    let status = std::process::Command::new(std::env::current_exe().unwrap())
        .args([
            "--ignored",
            "--exact",
            "main_tests::gui_launch_arms_writable_volumes_child",
            "--nocapture",
        ])
        .env("NS_TEST_ARMED_VOLUMES_ROOT", &lib_dir)
        .env("NS_TEST_LAUNCH_HOOK_DIR", &tools_dir)
        .env("NS_SLOT_BINARY", &emu_stub)
        .status()
        .unwrap();
    assert!(
            status.success(),
            "GUI launch must populate RunningVm.env_vars so get_writable_volumes sees armed_at_launch=true"
        );
    let _ = fs::remove_dir_all(&raw_root);
}

#[cfg(test)]
#[test]
#[ignore = "spawned only by gui_launch_arms_writable_volumes_for_get_writable_volumes"]
fn gui_launch_arms_writable_volumes_child() {
    let root = std::path::PathBuf::from(
        std::env::var_os("NS_TEST_ARMED_VOLUMES_ROOT").expect("isolated library root required"),
    );
    crate::vm::set_acceptance_vm_library(root.clone()).unwrap();
    let state = AppState {
        running: Mutex::new(HashMap::new()),
        inspector: Arc::new(Mutex::new(HashMap::new())),
        next_run_id: Arc::new(AtomicU64::new(1)),
        su_offer_deferred: Mutex::new(HashSet::new()),
        writable_converged: Mutex::new(HashMap::new()),
        writable_converging: Arc::new(Mutex::new(HashSet::new())),
        last_focused_sdl3_vm_id: Arc::new(Mutex::new(None)),
        sleeping_vm_ids: Arc::new(Mutex::new(HashSet::new())),
        host_sleep_paused_vm_ids: Arc::new(Mutex::new(HashSet::new())),
        guest_settings_state: Arc::new(Mutex::new(
            crate::guest_settings::HostGuestSettingsState::default(),
        )),
        snapshot_ops_in_flight: Mutex::new(HashSet::new()),
        launches_in_flight: Mutex::new(HashSet::new()),
        stopped_ops_in_flight: Mutex::new(HashSet::new()),
        pending_app_quit: std::sync::atomic::AtomicBool::new(false),
        library_ready: std::sync::atomic::AtomicBool::new(false),
        app_quitting: std::sync::atomic::AtomicBool::new(false),
        mcp: crate::mcp::McpRuntime::open_ephemeral(),
        mcp_frame_tracker: Arc::new(crate::mcp::rpc_backend::RpcFrameTracker::default()),
    };

    let stop_child = |id: &str| {
        force_stop_vm_for_state(id, &state, |_| {}).unwrap();
        let mut rv = state.running.lock().unwrap().remove(id).unwrap();
        let status = rv.child.wait().unwrap();
        #[cfg(unix)]
        {
            use std::os::unix::process::ExitStatusExt;
            assert_eq!(status.signal(), Some(libc::SIGTERM));
        }
        #[cfg(not(unix))]
        let _ = status;
        if let Some(reader) = rv.reader_thread.take() {
            let _ = reader.join();
        }
    };

    // Case 1: GUI launch (env_vars = None) with a Work Disk arms NS_M18_DISK_CLASSIC_IMAGE.
    let stopped_status = get_writable_volumes_for_state("armed-work.sheepvm", &state).unwrap();
    assert!(!stopped_status.running && !stopped_status.armed_at_launch);
    let rv = {
        let running = state.running.lock().unwrap();
        spawn_vm(
            "armed-work.sheepvm",
            None,
            &state.inspector,
            &running,
            None,
            &state.next_run_id,
        )
        .unwrap()
    };
    state
        .running
        .lock()
        .unwrap()
        .insert("armed-work.sheepvm".into(), rv);
    let armed_status = get_writable_volumes_for_state("armed-work.sheepvm", &state).unwrap();
    assert!(armed_status.supported, "{:?}", armed_status.reason);
    assert!(armed_status.running);
    assert!(
        armed_status.armed_at_launch,
        "GUI launch with Work Disk must report armed_at_launch=true"
    );
    stop_child("armed-work.sheepvm");

    // Case 2: GUI launch with all volumes handed over arms NS_M18_DISK_CLASSIC=1.
    let rv = {
        let running = state.running.lock().unwrap();
        spawn_vm(
            "handed-over.sheepvm",
            None,
            &state.inspector,
            &running,
            None,
            &state.next_run_id,
        )
        .unwrap()
    };
    state
        .running
        .lock()
        .unwrap()
        .insert("handed-over.sheepvm".into(), rv);
    let handed_status = get_writable_volumes_for_state("handed-over.sheepvm", &state).unwrap();
    assert!(handed_status.supported, "{:?}", handed_status.reason);
    assert!(handed_status.running);
    assert!(
        handed_status.armed_at_launch,
        "GUI launch with handed-over Work Disk must report armed_at_launch=true"
    );
    stop_child("handed-over.sheepvm");

    // Case 3: GUI launch with no writable volumes still arms Option 1A on eligible NewWorld VMs,
    // while explicit NS_M18_DISK_CLASSIC=0 leaves an empty Mac unarmed.
    let rv = {
        let running = state.running.lock().unwrap();
        spawn_vm(
            "unarmed.sheepvm",
            None,
            &state.inspector,
            &running,
            None,
            &state.next_run_id,
        )
        .unwrap()
    };
    state
        .running
        .lock()
        .unwrap()
        .insert("unarmed.sheepvm".into(), rv);
    let unarmed_status = get_writable_volumes_for_state("unarmed.sheepvm", &state).unwrap();
    assert!(unarmed_status.running);
    assert!(
        unarmed_status.armed_at_launch,
        "Option 1A must arm `.Disk` on empty eligible NewWorld VMs"
    );
    stop_child("unarmed.sheepvm");

    // Case 4: Explicit NS_M18_DISK_CLASSIC=0 override with no attachable image stays unarmed.
    let override_env = HashMap::from([("NS_M18_DISK_CLASSIC".into(), "0".into())]);
    let rv = {
        let running = state.running.lock().unwrap();
        spawn_vm(
            "handed-over.sheepvm",
            Some(override_env),
            &state.inspector,
            &running,
            None,
            &state.next_run_id,
        )
        .unwrap()
    };
    state
        .running
        .lock()
        .unwrap()
        .insert("handed-over.sheepvm".into(), rv);
    let opted_out = get_writable_volumes_for_state("handed-over.sheepvm", &state).unwrap();
    assert!(opted_out.running);
    assert!(!opted_out.armed_at_launch);
    stop_child("handed-over.sheepvm");

    // Case 5: session_only disks are scrubbed on pre-launch spawn_vm (crash recovery) AND
    // on child reap inside refresh_running_vms.
    let session_src = root.join("session-source.dsk");
    write_minimal_native_hfsplus_image(&session_src);
    let (_, stale_vol) = crate::vm::materialize_writable_image(
        "unarmed.sheepvm",
        session_src.to_str().unwrap(),
        crate::vm::WRITABLE_VOLUME_LOCAL,
        "CrashSession",
        false,
        true,
    )
    .unwrap();
    assert!(Path::new(&stale_vol.path).exists());
    let rv = {
        let running = state.running.lock().unwrap();
        spawn_vm(
            "unarmed.sheepvm",
            None,
            &state.inspector,
            &running,
            None,
            &state.next_run_id,
        )
        .unwrap()
    };
    assert!(
        !Path::new(&stale_vol.path).exists(),
        "pre-launch spawn_vm must remove stale session-only disk image"
    );
    assert!(
        crate::vm::get_profile("unarmed.sheepvm")
            .unwrap()
            .writable_volumes
            .is_empty(),
        "pre-launch spawn_vm must remove stale session-only manifest entries"
    );
    state
        .running
        .lock()
        .unwrap()
        .insert("unarmed.sheepvm".into(), rv);

    let err = super::attach_local_writable_volume_for_state(
        "unarmed.sheepvm",
        session_src.to_str().unwrap(),
        "LiveSession",
        false,
        true,
        &state,
    )
    .expect_err("stub boot without rpc_socket reaches RPC after taking running storage lease");
    assert!(err.contains("RPC not available yet"), "{err}");
    let live_vol = crate::vm::get_profile("unarmed.sheepvm")
        .unwrap()
        .writable_volumes
        .into_iter()
        .next()
        .expect("session_only volume attached while RunningVm holds storage lock");
    assert!(live_vol.session_only);
    assert!(Path::new(&live_vol.path).exists());
    force_stop_vm_for_state("unarmed.sheepvm", &state, |_| {}).unwrap();
    let mut reaped = false;
    for _ in 0..100 {
        let events = {
            let mut running = state.running.lock().unwrap();
            refresh_running_vms(&mut running, &state.inspector)
        };
        if events
            .iter()
            .any(|e| matches!(e, VmLifecycleEvent::Stopped { id, .. } if id == "unarmed.sheepvm"))
        {
            reaped = true;
            break;
        }
        std::thread::sleep(std::time::Duration::from_millis(20));
    }
    assert!(reaped, "refresh_running_vms did not reap stopped child");
    assert!(
        !Path::new(&live_vol.path).exists(),
        "refresh_running_vms must delete session-only image after child exit"
    );
    assert!(
        crate::vm::get_profile("unarmed.sheepvm")
            .unwrap()
            .writable_volumes
            .is_empty(),
        "refresh_running_vms must prune session-only manifest entries after child exit"
    );
}

#[test]
fn exchange_recovery_state_blocks_native_launch_before_preflight() {
    let raw_root = std::env::temp_dir().join(format!(
        "siliconsheep-exchange-launch-guard-{}-{}",
        std::process::id(),
        std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_nanos()
    ));
    fs::create_dir_all(&raw_root).unwrap();
    let root = raw_root.canonicalize().unwrap();
    let lib_dir = root.join("library");
    let tools_dir = root.join("tools");
    fs::create_dir_all(&lib_dir).unwrap();
    fs::create_dir_all(&tools_dir).unwrap();

    let vm_dir = lib_dir.join("exchange-guard.sheepvm");
    fs::create_dir_all(&vm_dir).unwrap();
    let system = vm_dir.join("system.dsk");
    let exchange = vm_dir.join("exchange.dsk");
    fs::write(&system, vec![0u8; 4096]).unwrap();
    fs::write(&exchange, b"exchange").unwrap();
    fs::write(
        vm_dir.join("prefs"),
        "vncserver false\nnosound true\nramsize 268435456\n",
    )
    .unwrap();

    let home = vm_dir.join(".exchange-hfs-home-crash");
    fs::create_dir_all(&home).unwrap();
    fs::write(
        home.join("mount.json"),
        serde_json::to_vec(&serde_json::json!({
            "version": 1,
            "image": exchange,
            "mountpoint": home.join("volume"),
            "device": "/dev/disk-exchange-crash",
            "phase": "mounted"
        }))
        .unwrap(),
    )
    .unwrap();

    let rom_path = tools_dir.join("MacOS.rom");
    fs::write(&rom_path, b"rom").unwrap();
    let rom_json_path = tools_dir.join("rom.json");
    let rom_payload = serde_json::to_string(&crate::vm::MediaRom {
        path: rom_path.to_string_lossy().into_owned(),
        family: "v02.28".into(),
        asset: "rom-newworld-922".into(),
        sha256: "test-sha256".into(),
        md5: "test-md5".into(),
        source_path: system.to_string_lossy().into_owned(),
        source_size: 4096,
        source_mtime_ns: 1,
        filesystem: "hfs".into(),
        catalog_path: "ROM".into(),
        partition_index: Some(6),
        partition_offset_bytes: Some(512),
        partition_size_bytes: Some(512),
    })
    .unwrap();
    fs::write(&rom_json_path, rom_payload).unwrap();

    let marker = tools_dir.join("preflight-invoked");
    let emu_stub = tools_dir.join("SheepShaver");
    fs::write(&emu_stub, "#!/bin/sh\nexit 0\n").unwrap();
    fs::set_permissions(&emu_stub, fs::Permissions::from_mode(0o755)).unwrap();

    let profile = profile_from_json(serde_json::json!({
        "id": "exchange-guard.sheepvm",
        "storage_topology": "native-separate-v1",
        "newworld_boot_role": "installed",
        "system_disk": system.to_string_lossy(),
        "exchange_disk": exchange.to_string_lossy(),
    }));
    fs::write(
        lib_dir.join("vms.json"),
        serde_json::to_vec_pretty(&vec![profile]).unwrap(),
    )
    .unwrap();

    let status = std::process::Command::new(std::env::current_exe().unwrap())
        .args([
            "--ignored",
            "--exact",
            "main_tests::exchange_recovery_state_blocks_native_launch_child",
            "--nocapture",
        ])
        .env("NS_TEST_EXCHANGE_GUARD_ROOT", &lib_dir)
        .env("NS_TEST_EXCHANGE_MARKER", &marker)
        .env("NS_TEST_LAUNCH_HOOK_DIR", &tools_dir)
        .env("NS_SLOT_BINARY", &emu_stub)
        .status()
        .unwrap();
    assert!(
        status.success(),
        "retained Exchange recovery state must fail launch closed before preflight"
    );
    let _ = fs::remove_dir_all(&raw_root);
}

#[test]
#[ignore = "spawned only by exchange_recovery_state_blocks_native_launch_before_preflight"]
fn exchange_recovery_state_blocks_native_launch_child() {
    let root = std::path::PathBuf::from(
        std::env::var_os("NS_TEST_EXCHANGE_GUARD_ROOT").expect("isolated library root required"),
    );
    let marker = std::path::PathBuf::from(
        std::env::var_os("NS_TEST_EXCHANGE_MARKER").expect("marker path required"),
    );
    crate::vm::set_acceptance_vm_library(root.clone()).unwrap();
    let inspector = Arc::new(Mutex::new(HashMap::new()));
    let running = HashMap::new();
    let next_run_id = Arc::new(AtomicU64::new(1));
    let err = spawn_vm(
        "exchange-guard.sheepvm",
        None,
        &inspector,
        &running,
        None,
        &next_run_id,
    )
    .err()
    .expect("spawn_vm must refuse launch while .exchange-hfs-home-* exists");
    assert!(
        err.contains("Exchange Disk") && err.contains("quarantined"),
        "unexpected launch refusal: {err}"
    );
    assert!(
        !marker.exists(),
        "launch guard must fire before invoking sheep preflight/boot"
    );

    let vm_dir = root.join("exchange-guard.sheepvm");
    let exchange = vm_dir.join("exchange.dsk");
    fs::remove_dir_all(vm_dir.join(".exchange-hfs-home-crash")).unwrap();
    super::require_exchange_disk_attachable_at_launch(&vm_dir, &exchange).unwrap();

    // Interrupted import state (`.exchange.dsk.importing`) also blocks launch.
    let staged = vm_dir.join(".exchange.dsk.importing");
    fs::write(&staged, b"importing").unwrap();
    let import_home = vm_dir.join(".exchange-hfs-home-importing");
    fs::create_dir_all(&import_home).unwrap();
    fs::write(
        import_home.join("mount.json"),
        serde_json::to_vec(&serde_json::json!({
            "version": 1,
            "image": staged,
            "mountpoint": import_home.join("volume"),
            "device": "/dev/disk-exchange-import",
            "phase": "mounted"
        }))
        .unwrap(),
    )
    .unwrap();
    assert!(super::require_exchange_disk_attachable_at_launch(&vm_dir, &exchange).is_err());
}

#[cfg(test)]
mod tests {
    #[test]
    fn console_owner_pid_must_be_the_parent_or_grandparent_process() {
        assert!(check_console_owner_pid(4242, 4242, None).is_ok());
        assert!(check_console_owner_pid(4200, 4242, Some(4200)).is_ok());
        assert!(check_console_owner_pid(4241, 4242, Some(4200)).is_err());
        assert!(check_console_owner_pid(0, 0, Some(0)).is_err());
        assert!(check_console_owner_pid(1, 1, Some(1)).is_err());
    }

    #[test]
    fn acceptance_console_owner_is_optional_and_validated() {
        let args = |v: &[&str]| v.iter().map(|s| s.to_string()).collect::<Vec<_>>();
        assert_eq!(
            acceptance_console_owner(&args(&["--id", "x"])).unwrap(),
            None
        );
        assert!(acceptance_console_owner(&args(&["--id", "x", "--console-owner-pid"])).is_err());
        assert!(acceptance_console_owner(&args(&["--console-owner-pid", "abc"])).is_err());
        // Any PID other than this test process's parent or grandparent is refused in every build.
        let not_parent = (std::os::unix::process::parent_id() + 1).to_string();
        assert!(acceptance_console_owner(&args(&["--console-owner-pid", &not_parent])).is_err());
    }

    #[test]
    fn acceptance_console_owner_parent_is_accepted_only_in_ui_test_builds() {
        let parent = std::os::unix::process::parent_id().to_string();
        let args = vec!["--console-owner-pid".to_string(), parent.clone()];
        let result = acceptance_console_owner(&args);
        #[cfg(feature = "ui-test")]
        assert_eq!(result.unwrap(), Some(parent.parse::<u32>().unwrap()));
        #[cfg(not(feature = "ui-test"))]
        assert!(result.unwrap_err().contains("only in ui-test builds"));
    }

    #[test]
    fn console_owner_defaults_to_this_app() {
        // The override is never set in unit tests, so the engine is told to trust this process.
        assert_eq!(console_owner_pid(), std::process::id());
    }

    use super::*;

    #[test]
    fn test_observe_samepid_restart_cli_acceptance() {
        let run_id = AtomicU64::new(1);
        let next_run_id = AtomicU64::new(2);
        let status = Mutex::new(GuestVmRuntimeStatus {
            run_id: 1,
            requested: false,
            observed: true,
            observation: Some("gen1".into()),
            vm_state: Some("vm-on".into()),
            vm_policy: Some("guest-controlled".into()),
        });
        let watch = Mutex::new(shutdown_watch::ShutdownWatch::default());
        let mut witness =
            native_target::NativeTargetWitness::new(native_target::NativeTarget::MacOs922);

        assert!(!observe_samepid_restart(
            "unrelated line",
            &run_id,
            &next_run_id,
            &status,
            &watch,
            &mut witness,
            None,
            "vm-test",
        ));
        assert_eq!(run_id.load(Ordering::Acquire), 1);

        assert!(observe_samepid_restart(
            "[RESTART] machine reset/rebind complete",
            &run_id,
            &next_run_id,
            &status,
            &watch,
            &mut witness,
            None,
            "vm-test",
        ));
        assert_eq!(run_id.load(Ordering::Acquire), 2);
        let st = status.lock().unwrap();
        assert_eq!(st.run_id, 2);
        assert!(!st.observed);
        assert!(st.observation.is_none());
        assert!(st.vm_state.is_none());
        assert_eq!(st.vm_policy.as_deref(), Some("guest-controlled"));
    }

    #[cfg(feature = "ui-test")]
    #[test]
    fn ui_acceptance_identity_fails_when_acceptance_library_is_unset() {
        let err = ui_acceptance_identity().unwrap_err();
        assert!(
            err.to_string().contains("not configured"),
            "expected fail-closed error when acceptance library is unset, got: {err}"
        );
        assert!(require_ui_acceptance_configured().is_err());
    }

    #[cfg(feature = "ui-test")]
    #[test]
    fn ui_acceptance_identity_reports_canonical_library_and_pid() {
        let root = std::env::temp_dir().join(format!(
            "ns-ui-identity-test-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        std::fs::create_dir_all(&root).unwrap();
        let output = std::process::Command::new(std::env::current_exe().unwrap())
            .args([
                "--ignored",
                "--exact",
                "tests::ui_acceptance_identity_reports_canonical_library_and_pid_worker",
                "--nocapture",
            ])
            .env("NS_TEST_UI_ACCEPTANCE_IDENTITY_ROOT", &root)
            .output()
            .unwrap();
        let _ = std::fs::remove_dir_all(&root);
        assert!(
            output.status.success(),
            "identity worker failed: status={} stdout={} stderr={}",
            output.status,
            String::from_utf8_lossy(&output.stdout),
            String::from_utf8_lossy(&output.stderr)
        );
    }

    #[cfg(feature = "ui-test")]
    #[test]
    #[ignore = "isolated process so ACCEPTANCE_DIR_OVERRIDE does not leak across tests"]
    fn ui_acceptance_identity_reports_canonical_library_and_pid_worker() {
        let root = std::path::PathBuf::from(
            std::env::var_os("NS_TEST_UI_ACCEPTANCE_IDENTITY_ROOT").unwrap(),
        );
        let real_target = root.join("real-vms");
        let symlink_path = root.join("link-vms");
        std::fs::create_dir_all(&real_target).unwrap();
        #[cfg(unix)]
        std::os::unix::fs::symlink(&real_target, &symlink_path).unwrap();
        #[cfg(not(unix))]
        std::fs::create_dir_all(&symlink_path).unwrap();

        let expected = vm::set_acceptance_vm_library(symlink_path).unwrap();
        let identity = ui_acceptance_identity().unwrap();
        assert_eq!(identity.library, expected.to_string_lossy());
        assert_eq!(identity.pid, std::process::id());
        let json = serde_json::to_value(&identity).unwrap();
        assert_eq!(
            json,
            serde_json::json!({
                "library": expected.to_string_lossy(),
                "pid": std::process::id(),
            })
        );
    }

    // #3712: staging always names the cache this app reports and clears, which follows the
    // (isolated) library rather than the user's real Application Support folder.
    #[test]
    fn test_staging_names_the_library_staged_cache() {
        let root_dir = std::env::temp_dir().join(format!("ns-staged-cache-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root_dir);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = std::fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root_dir.clone());
        let library = root_dir.join("VMs");
        std::fs::create_dir_all(&library).expect("library");
        vm::test_with_library_root(&library, || {
            let cache = staged_cache_dir();
            assert_eq!(cache, root_dir.join("staged"));
            let stage =
                stage_software_args("/media/disc.iso".into(), Some("Disc".into()), false, &cache);
            assert!(
                !stage.iter().any(|a| a == "--allow-file"),
                "an ordinary stage must keep refusing lone files"
            );
            let lone = stage_software_args("/host/Marathon".into(), None, true, &cache);
            assert!(lone.iter().any(|a| a == "--allow-file"));
            let at = stage
                .iter()
                .position(|a| a == "--cache-dir")
                .expect("--cache-dir");
            assert_eq!(stage[at + 1], cache.to_string_lossy());
            assert_eq!(
                &stage[..2],
                &["stage".to_string(), "/media/disc.iso".to_string()]
            );
            assert!(stage.ends_with(&["--volume-name".to_string(), "Disc".to_string()]));
            let resolve = catalog_resolve_args("entry".into(), &cache);
            let at = resolve
                .iter()
                .position(|a| a == "--cache-dir")
                .expect("--cache-dir");
            assert_eq!(resolve[at + 1], cache.to_string_lossy());
        });
    }

    #[test]
    fn test_classic_software_stage_args_and_validation() {
        let cache = Path::new("/tmp/staged-cache");
        let template = Path::new("/tmp/guest-tools/sheepstation-guest-tools-template.img");

        let with_template = classic_software_stage_args(
            vec!["graphicconverter".into(), "stuffit".into()],
            cache,
            Some(template),
        );
        assert_eq!(
            with_template,
            vec![
                "classic-software",
                "stage",
                "--ids",
                "graphicconverter",
                "stuffit",
                "--cache-dir",
                "/tmp/staged-cache",
                "--guest-tools-template",
                "/tmp/guest-tools/sheepstation-guest-tools-template.img",
                "--volume-name",
                "Classic Software",
                "--json",
                "--progress-json",
            ]
        );

        let without_template =
            classic_software_stage_args(vec!["graphicconverter".into()], cache, None);
        assert_eq!(
            without_template,
            vec![
                "classic-software",
                "stage",
                "--ids",
                "graphicconverter",
                "--cache-dir",
                "/tmp/staged-cache",
                "--volume-name",
                "Classic Software",
                "--json",
                "--progress-json",
            ]
        );
        assert!(!without_template
            .iter()
            .any(|a| a == "--guest-tools-template"));

        let empty_ids = classic_software_stage_args(vec![], cache, None);
        assert!(!empty_ids.iter().any(|a| a == "--ids"));
        assert!(validate_classic_software_ids(&[]).is_err());
        assert!(validate_classic_software_ids(&["   ".into()]).is_err());
        assert!(validate_classic_software_ids(&["graphicconverter".into()]).is_ok());
    }

    // #3712: for a normal launch the cache is unchanged -- the same folder `sheep stage` used by
    // default (DEFAULT_STAGE_CACHE in SheepShaver/tools/sheep), so real users see no difference.
    // macOS only: the equivalence is a property of macOS's data dir (~/Library/Application
    // Support), which is where `sheep` hard-codes its default. SheepStation ships for macOS; on
    // Linux CI the app's data dir is ~/.local/share, and there passing --cache-dir simply makes
    // staging use the same folder the app already reports and clears.
    #[cfg(target_os = "macos")]
    #[test]
    fn test_default_staged_cache_is_sheeps_own_default() {
        // The real function with no library override in force, against `sheep`'s own default
        // (DEFAULT_STAGE_CACHE = Path.home() / "Library" / "Application Support" / "SheepStation"
        // / "staged"), so a normal launch stages exactly where it always did.
        let sheep = include_str!("../../../SheepShaver/tools/sheep");
        let parts = ["Library", "Application Support", "SheepStation", "staged"];
        let python = format!(
            "DEFAULT_STAGE_CACHE = Path.home() / {}",
            parts
                .iter()
                .map(|p| format!("\"{p}\""))
                .collect::<Vec<_>>()
                .join(" / ")
        );
        assert!(
            sheep.contains(&python),
            "sheep's DEFAULT_STAGE_CACHE changed: {python}"
        );
        let mut sheep_default = dirs::home_dir().expect("home dir");
        for part in parts {
            sheep_default.push(part);
        }
        crate::vm::test_without_library_override(|| {
            assert_eq!(staged_cache_dir(), sheep_default);
        });
    }

    #[test]
    fn test_rpc_ui_snapshot_releases_running_lock_during_io() {
        use std::fs;
        use std::io::{Read, Write};
        use std::os::unix::net::UnixListener;

        let root_dir =
            std::env::temp_dir().join(format!("ns-ui-snapshot-lock-{}", std::process::id()));
        let socket_path =
            std::path::PathBuf::from(format!("/tmp/ns-ui-snap-{}.sock", std::process::id()));
        let _ = fs::remove_dir_all(&root_dir);
        let _ = fs::remove_file(&socket_path);
        struct Cleanup(std::path::PathBuf, std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = fs::remove_dir_all(&self.0);
                let _ = fs::remove_file(&self.1);
            }
        }
        let _cleanup = Cleanup(root_dir.clone(), socket_path.clone());

        let library = root_dir.join("VMs");
        let vm_id = "snapshot-lock-test.sheepvm";
        let vm_dir = library.join(vm_id);
        fs::create_dir_all(&vm_dir).expect("vm dir");
        let listener = UnixListener::bind(&socket_path).expect("bind rpc socket");
        fs::write(
            vm_dir.join("rpc_socket"),
            socket_path.to_string_lossy().as_bytes(),
        )
        .expect("write rpc_socket");

        vm::test_with_library_root(&library, || {
            let state = Arc::new(AppState {
                running: Mutex::new(HashMap::new()),
                inspector: Arc::new(Mutex::new(HashMap::new())),
                next_run_id: Arc::new(AtomicU64::new(1)),
                su_offer_deferred: Mutex::new(HashSet::new()),
                writable_converged: Mutex::new(HashMap::new()),
                writable_converging: Arc::new(Mutex::new(HashSet::new())),
                last_focused_sdl3_vm_id: Arc::new(Mutex::new(None)),
                sleeping_vm_ids: Arc::new(Mutex::new(HashSet::new())),
                host_sleep_paused_vm_ids: Arc::new(Mutex::new(HashSet::new())),
                guest_settings_state: Arc::new(Mutex::new(
                    crate::guest_settings::HostGuestSettingsState::default(),
                )),
                snapshot_ops_in_flight: Mutex::new(HashSet::new()),
                launches_in_flight: Mutex::new(HashSet::new()),
                stopped_ops_in_flight: Mutex::new(HashSet::new()),
                pending_app_quit: AtomicBool::new(false),
                library_ready: AtomicBool::new(false),
                app_quitting: AtomicBool::new(false),
                mcp: crate::mcp::McpRuntime::open_ephemeral(),
                mcp_frame_tracker: Arc::new(crate::mcp::rpc_backend::RpcFrameTracker::default()),
            });

            assert_eq!(
                rpc_ui_snapshot_for_state(vm_id, &state).unwrap_err(),
                "That Mac is not running"
            );

            let child = std::process::Command::new("/bin/sh")
                .args(["-c", "exit 0"])
                .spawn()
                .expect("dummy child");
            let lease = vm::lock_storage(vm_id).expect("storage lock");
            state.running.lock().unwrap().insert(
                vm_id.to_string(),
                RunningVm {
                    child,
                    startup_sound: None,
                    console_transport: crate::vm::ConsoleTransport::Sdl3,
                    launched_at_ms: 0,
                    run_id: Arc::new(AtomicU64::new(1)),
                    rpc: None,
                    rpc_borrowed: false,
                    managed_by_sheep: false,
                    rom_selection: None,
                    _companion: None,
                    os93_companion: None,
                    unclassic_disk_attached: false,
                    guest_services: None,
                    _storage_lock: lease,
                    env_vars: None,
                    resolved_machine_type: None,
            resolved_machine_capability: None,
                    guest_vm_runtime_status: Arc::new(Mutex::new(GuestVmRuntimeStatus::default())),
                    launch_queue: Arc::new(Mutex::new(LaunchQueueState::default())),
                    shutdown_watch: Arc::new(Mutex::new(
                        crate::shutdown_watch::ShutdownWatch::default(),
                    )),
                    thumbnail_stop: ThumbnailStopSignal::new(),
                    reader_thread: None,
                    event_thread: None,
                    thumbnail_thread: None,
                    printer_watcher: None,
                    pending_restore_swap_guard: None,
                log_path: None,
                },
            );

            let state_srv = Arc::clone(&state);
            let payload = br#"{"schemaVersion":1,"frontApp":"Finder"}"#;
            let server = std::thread::spawn(move || {
                let (mut stream, _) = listener.accept().expect("accept");
                let mut req = [0u8; 12];
                stream.read_exact(&mut req).expect("read rpc frame");
                let method = i32::from_be_bytes(req[4..8].try_into().unwrap());
                assert_eq!(method, rpc_client::METHOD_UI_SNAPSHOT);

                // While the client is blocked awaiting our reply, state.running must NOT be locked.
                let lock_free = state_srv.running.try_lock().is_ok();

                for word in [-3003i32, -2004i32, payload.len() as i32] {
                    stream.write_all(&word.to_be_bytes()).expect("write header");
                }
                stream.write_all(payload).expect("write payload");
                stream
                    .write_all(&(-3002i32).to_be_bytes())
                    .expect("write ack");
                lock_free
            });

            let result = rpc_ui_snapshot_for_state(vm_id, &state).expect("snapshot");
            let lock_free_during_io = server.join().expect("server join");
            assert!(
                lock_free_during_io,
                "state.running.lock() must not be held across blocking UDS I/O"
            );
            assert_eq!(result, std::str::from_utf8(payload).unwrap());

            let mut running = state.running.lock().unwrap();
            let mut rv = running.remove(vm_id).unwrap();
            assert!(!rv.rpc_borrowed);
            assert!(rv.rpc.is_some());
            let _ = rv.child.wait();
        });
    }

    #[test]
    fn parse_snapshot_restore_refusal_extracts_reason_only_for_refused_lines() {
        assert_eq!(
            parse_snapshot_restore_refusal(
                "[SNAPSHOT-RESTORE] status=refused reason=disk 'ata0' sha256 mismatch (modified disk refused): snapshot=aa runtime=bb"
            ),
            Some("disk 'ata0' sha256 mismatch (modified disk refused): snapshot=aa runtime=bb".to_string())
        );
        assert_eq!(
            parse_snapshot_restore_refusal(
                "2026-12-11T12:00:00Z [SNAPSHOT-RESTORE] status=refused reason=RAM size mismatch   "
            ),
            Some("RAM size mismatch".to_string())
        );
        assert_eq!(
            parse_snapshot_restore_refusal("[SNAPSHOT-RESTORE] status=refused reason=   "),
            None
        );
        assert_eq!(
            parse_snapshot_restore_refusal("[SNAPSHOT-RESTORE] status=ok path=/tmp/bundle ms=758"),
            None
        );
    }

    #[test]
    fn parse_open_paths_handles_flags_urls_and_refuses_missing_values() {
        let s = |v: &[&str]| v.iter().map(|x| (*x).to_string()).collect::<Vec<_>>();
        assert_eq!(
            parse_open_paths_from_args(&s(&["SheepStation"])).unwrap(),
            Vec::<String>::new()
        );
        assert_eq!(
            parse_open_paths_from_args(&s(&[
                "SheepStation",
                "--open",
                "/Users/test/My Mac.sheepstation",
                "--open=/Users/test/Old.sheepvm",
                "--open",
                "file:///Users/test/Disk%201.dsk",
            ]))
            .unwrap(),
            vec![
                "/Users/test/My Mac.sheepstation",
                "/Users/test/Old.sheepvm",
                "/Users/test/Disk 1.dsk",
            ]
        );
        assert!(parse_open_paths_from_args(&s(&["SheepStation", "--open"])).is_err());
        assert!(parse_open_paths_from_args(&s(&["SheepStation", "--open="])).is_err());
        assert!(parse_open_paths_from_args(&s(&["SheepStation", "--open", "--other"])).is_err());
    }

    #[test]
    fn pending_open_queue_preserves_cold_start_and_drains_atomically() {
        let queue = PendingOpenQueue::new(vec!["/a.sheepstation".into()]);
        queue.enqueue(vec!["".into(), "/b.sheepvm".into()]);
        assert_eq!(queue.drain(), vec!["/a.sheepstation", "/b.sheepvm"]);
        assert!(queue.drain().is_empty());
    }

    #[cfg(target_os = "macos")]
    #[test]
    fn opened_urls_to_paths_decodes_file_urls_and_skips_non_file_schemes() {
        let urls = vec![
            tauri::Url::parse("file:///Users/test/My%20Mac.sheepstation").unwrap(),
            tauri::Url::parse("file:///Users/test/Legacy.sheepvm/").unwrap(),
            tauri::Url::parse("https://example.com/ignored").unwrap(),
        ];
        assert_eq!(
            opened_urls_to_paths(&urls),
            vec![
                "/Users/test/My Mac.sheepstation",
                "/Users/test/Legacy.sheepvm"
            ]
        );
    }

    #[test]
    fn view_menu_declares_zoom_items_with_accelerators_and_clamped_bounds() {
        assert!((WEBVIEW_ZOOM_MIN - 0.75).abs() < f64::EPSILON);
        assert!((WEBVIEW_ZOOM_MAX - 2.0).abs() < f64::EPSILON);
        assert!((WEBVIEW_ZOOM_DEFAULT - 1.0).abs() < f64::EPSILON);

        assert_eq!(
            webview_zoom_action_for_menu_id("view.zoom_in"),
            Some(WebviewZoomAction::In)
        );
        assert_eq!(
            webview_zoom_action_for_menu_id("view.zoom_out"),
            Some(WebviewZoomAction::Out)
        );
        assert_eq!(
            webview_zoom_action_for_menu_id("view.zoom_reset"),
            Some(WebviewZoomAction::Reset)
        );
        assert_eq!(webview_zoom_action_for_menu_id("view.fullscreen"), None);

        assert!(!frontend_menu_command("view.zoom_in"));
        assert!(!frontend_menu_command("view.zoom_out"));
        assert!(!frontend_menu_command("view.zoom_reset"));

        let up = next_webview_zoom(WEBVIEW_ZOOM_DEFAULT, WebviewZoomAction::In);
        assert!(up > WEBVIEW_ZOOM_DEFAULT && up <= WEBVIEW_ZOOM_MAX);
        assert!(
            (next_webview_zoom(WEBVIEW_ZOOM_MAX, WebviewZoomAction::In) - WEBVIEW_ZOOM_MAX).abs()
                < f64::EPSILON
        );

        let down = next_webview_zoom(WEBVIEW_ZOOM_DEFAULT, WebviewZoomAction::Out);
        assert!(down < WEBVIEW_ZOOM_DEFAULT && down >= WEBVIEW_ZOOM_MIN);
        assert!(
            (next_webview_zoom(WEBVIEW_ZOOM_MIN, WebviewZoomAction::Out) - WEBVIEW_ZOOM_MIN).abs()
                < f64::EPSILON
        );
        assert!(
            (next_webview_zoom(1.5, WebviewZoomAction::Reset) - WEBVIEW_ZOOM_DEFAULT).abs()
                < f64::EPSILON
        );

        let state = WebviewZoomState::default();
        let z1 = state.apply("main", WebviewZoomAction::In);
        assert!(z1 > 1.0);
        assert!((state.apply("help", WebviewZoomAction::Reset) - 1.0).abs() < f64::EPSILON);
        assert!((state.apply("main", WebviewZoomAction::Reset) - 1.0).abs() < f64::EPSILON);
        state.remove("main");

        let src = include_str!("main.rs");
        assert!(src.contains("MenuItemBuilder::with_id(\"view.zoom_in\", \"Zoom In\")"));
        assert!(src.contains("MenuItemBuilder::with_id(\"view.zoom_out\", \"Zoom Out\")"));
        assert!(src.contains("MenuItemBuilder::with_id(\"view.zoom_reset\", \"Actual Size\")"));
        assert!(src.contains(".accelerator(\"CmdOrCtrl+Shift+=\")"));
        assert!(src.contains(".accelerator(\"CmdOrCtrl+Shift+-\")"));
        assert!(src.contains(".accelerator(\"CmdOrCtrl+Shift+0\")"));
    }

    pub(super) fn test_app_state() -> AppState {
        AppState {
            running: Mutex::new(HashMap::new()),
            inspector: Arc::new(Mutex::new(HashMap::new())),
            next_run_id: Arc::new(AtomicU64::new(1)),
            su_offer_deferred: Mutex::new(HashSet::new()),
            writable_converged: Mutex::new(HashMap::new()),
            writable_converging: Arc::new(Mutex::new(HashSet::new())),
            last_focused_sdl3_vm_id: Arc::new(Mutex::new(None)),
            sleeping_vm_ids: Arc::new(Mutex::new(HashSet::new())),
            host_sleep_paused_vm_ids: Arc::new(Mutex::new(HashSet::new())),
            guest_settings_state: Arc::new(Mutex::new(
                crate::guest_settings::HostGuestSettingsState::default(),
            )),
            snapshot_ops_in_flight: Mutex::new(HashSet::new()),
            launches_in_flight: Mutex::new(HashSet::new()),
            stopped_ops_in_flight: Mutex::new(HashSet::new()),
            pending_app_quit: AtomicBool::new(false),
            library_ready: AtomicBool::new(false),
            app_quitting: AtomicBool::new(false),
            mcp: crate::mcp::McpRuntime::open_ephemeral(),
            mcp_frame_tracker: Arc::new(crate::mcp::rpc_backend::RpcFrameTracker::default()),
        }
    }

    #[test]
    fn unclassic_duplicate_launch_reservation_blocks_overlap_and_releases_on_drop() {
        let running: Mutex<HashMap<String, ()>> = Mutex::new(HashMap::new());
        let launches_in_flight: Mutex<HashSet<String>> = Mutex::new(HashSet::new());

        let first =
            LaunchReservationGuard::acquire_from_maps(&running, &launches_in_flight, "mac-a")
                .expect("first launch reservation should succeed");
        let overlap =
            LaunchReservationGuard::acquire_from_maps(&running, &launches_in_flight, "mac-a")
                .err()
                .expect("overlapping launch of same Mac must be refused");
        assert!(overlap.contains("already starting"), "{overlap}");

        // A different Mac can still launch concurrently.
        let other =
            LaunchReservationGuard::acquire_from_maps(&running, &launches_in_flight, "mac-b")
                .expect("distinct Mac reservation should succeed");
        drop(other);

        // Dropping the first guard (e.g. on prepare failure) releases the reservation for retry.
        drop(first);
        let retry =
            LaunchReservationGuard::acquire_from_maps(&running, &launches_in_flight, "mac-a")
                .expect("retry after guard drop should succeed");
        drop(retry);

        // Once inserted into running, reservation fails with already running.
        running.lock().unwrap().insert("mac-a".into(), ());
        let already_running =
            LaunchReservationGuard::acquire_from_maps(&running, &launches_in_flight, "mac-a")
                .err()
                .expect("already-running Mac must be refused");
        assert!(
            already_running.contains("already running"),
            "{already_running}"
        );
    }

    #[cfg(target_os = "macos")]
    #[test]
    fn unclassic_toggle_validates_eligibility_ram_and_runtime_on_reenable() {
        let root_dir = std::env::temp_dir().join(format!(
            "ns-unclassic-toggle-validation-{}",
            std::process::id()
        ));
        let _ = std::fs::remove_dir_all(&root_dir);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = std::fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root_dir.clone());

        let library = root_dir.join("VMs");
        let vm_id = "uc-toggle.sheepvm";
        let vm_dir = library.join(vm_id);
        std::fs::create_dir_all(&vm_dir).unwrap();

        let original_token = "a".repeat(32);
        let profile: vm::VmProfile = serde_json::from_value(serde_json::json!({
            "id": vm_id,
            "name": "UC Toggle Test",
            "rom_path": "",
            "ram_mb": 256,
            "disk_paths": [],
            "cd_path": "",
            "screen": "win/800/600",
            "machine_target": "newworld",
            "os_target": "macos922",
            "storage_topology": "native-separate-v1",
            "newworld_boot_role": "installed",
            "ati_graphics": true,
            "graphics_policy_version": 1,
            "unclassic": { "enabled": true, "token": original_token }
        }))
        .unwrap();
        std::fs::write(
            library.join("vms.json"),
            serde_json::to_vec(&vec![profile]).unwrap(),
        )
        .unwrap();

        let valid_kit = root_dir.join("valid-kit");
        unclassic_runtime::test_support::write_valid_runtime_kit(&valid_kit);
        let missing_kit = root_dir.join("missing-kit");

        let state = test_app_state();
        vm::test_with_library_root(&library, || {
            // 1. Turning off always succeeds, even when runtime is missing and RAM is low.
            unclassic_runtime::test_support::test_with_managed_runtime_dir(
                Some(missing_kit.clone()),
                || {
                    update_vm_setting_for_state(vm_id, "unclassic", "off", &state)
                        .expect("turning UnClassic off must always succeed");
                },
            );
            let after_off = vm::get_profile(vm_id).unwrap();
            assert!(!after_off.unclassic.as_ref().unwrap().enabled);

            // 2. Re-enabling fails when runtime is missing, even though profile.unclassic is Some.
            unclassic_runtime::test_support::test_with_managed_runtime_dir(
                Some(missing_kit.clone()),
                || {
                    let err =
                        update_vm_setting_for_state(vm_id, "unclassic", "on", &state).unwrap_err();
                    assert!(err.contains("Linux runtime"), "{err}");
                },
            );
            assert!(!vm::get_profile(vm_id).unwrap().unclassic.unwrap().enabled);

            // 3. Re-enabling fails when RAM was lowered below 128 MB, even with a valid runtime.
            vm::update_metadata(vm_id, |p| p.ram_mb = 64).unwrap();
            unclassic_runtime::test_support::test_with_managed_runtime_dir(
                Some(valid_kit.clone()),
                || {
                    let err =
                        update_vm_setting_for_state(vm_id, "unclassic", "on", &state).unwrap_err();
                    assert!(err.contains("at least 128 MB"), "{err}");
                },
            );
            assert!(!vm::get_profile(vm_id).unwrap().unclassic.unwrap().enabled);

            // 4. Re-enabling fails when profile is ineligible (e.g. New Classic), even with valid RAM/runtime.
            vm::update_metadata(vm_id, |p| {
                p.ram_mb = 256;
                p.system_architecture = Some("newclassic".into());
            })
            .unwrap();
            unclassic_runtime::test_support::test_with_managed_runtime_dir(
                Some(valid_kit.clone()),
                || {
                    let err =
                        update_vm_setting_for_state(vm_id, "unclassic", "on", &state).unwrap_err();
                    assert!(err.contains("Coherent Memory"), "{err}");
                },
            );
            assert!(!vm::get_profile(vm_id).unwrap().unclassic.unwrap().enabled);

            // 5. Restoring eligibility + valid runtime allows re-enabling and preserves original token.
            vm::update_metadata(vm_id, |p| {
                p.system_architecture = None;
            })
            .unwrap();
            unclassic_runtime::test_support::test_with_managed_runtime_dir(
                Some(valid_kit.clone()),
                || {
                    update_vm_setting_for_state(vm_id, "unclassic", "on", &state)
                        .expect("valid re-enable must succeed");
                },
            );
            let after_on = vm::get_profile(vm_id).unwrap();
            let uc_json = serde_json::to_value(after_on.unclassic.unwrap()).unwrap();
            assert_eq!(uc_json["enabled"], serde_json::json!(true));
            assert_eq!(uc_json["token"], serde_json::json!("a".repeat(32)));
        });
    }

    #[test]
    fn unclassic_has_active_mac_blocks_runtime_removal() {
        let root_dir =
            std::env::temp_dir().join(format!("ns-unclassic-active-guard-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root_dir);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = std::fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root_dir.clone());

        let library = root_dir.join("VMs");
        let vm_id = "uc-active.sheepvm";
        let vm_dir = library.join(vm_id);
        std::fs::create_dir_all(&vm_dir).unwrap();
        let profile: vm::VmProfile = serde_json::from_value(serde_json::json!({
            "id": vm_id,
            "name": "UC Active Test",
            "rom_path": "",
            "ram_mb": 256,
            "disk_paths": [],
            "cd_path": "",
            "screen": "win/800/600",
            "machine_target": "newworld",
            "os_target": "macos922",
            "storage_topology": "native-separate-v1",
            "newworld_boot_role": "installed",
            "ati_graphics": true,
            "graphics_policy_version": 1,
            "unclassic": { "enabled": true, "token": "b".repeat(32) }
        }))
        .unwrap();
        std::fs::write(
            library.join("vms.json"),
            serde_json::to_vec(&vec![profile]).unwrap(),
        )
        .unwrap();

        let kit = root_dir.join("runtime");
        unclassic_runtime::test_support::write_valid_runtime_kit(&kit);

        vm::test_with_library_root(&library, || {
            let state = test_app_state();
            assert!(!state.has_active_unclassic_mac());

            // In-flight launch of an UnClassic-enabled Mac blocks runtime removal, duplicate/delete guards, and a second concurrent UnClassic Mac.
            let guard = LaunchReservationGuard::acquire(&state, vm_id).unwrap();
            assert!(state.has_active_unclassic_mac());
            assert!(!state.conflicting_active_unclassic_mac(vm_id));
            assert!(state.conflicting_active_unclassic_mac("other-vm.sheepvm"));
            assert!(delete_vm_when_stopped_with_inflight(
                vm_id,
                &state.running,
                Some(&state.launches_in_flight),
            )
            .is_err());
            assert!(state.ensure_vm_idle(vm_id, "running", "launching").is_err());
            assert!(
                unclassic_runtime::remove_unclassic_runtime_in_checked(&kit, || {
                    state.has_active_unclassic_mac()
                })
                .is_err()
            );
            assert!(kit.exists());
            drop(guard);
            assert!(!state.has_active_unclassic_mac());
            assert!(!state.conflicting_active_unclassic_mac("other-vm.sheepvm"));
            assert!(snapshot_restore_unclassic_refusal(&vm::get_profile(vm_id).unwrap()).is_some());

            // Active running Mac with an UnClassic companion session blocks runtime removal.
            let child = std::process::Command::new("/bin/sh")
                .args(["-c", "exit 0"])
                .spawn()
                .unwrap();
            let lease = vm::lock_storage(vm_id).unwrap();
            state.running.lock().unwrap().insert(
                vm_id.to_string(),
                RunningVm {
                    child,
                    startup_sound: None,
                    console_transport: crate::vm::ConsoleTransport::Sdl3,
                    launched_at_ms: 0,
                    run_id: Arc::new(AtomicU64::new(1)),
                    rpc: None,
                    rpc_borrowed: false,
                    managed_by_sheep: true,
                    rom_selection: None,
                    _companion: Some(unclassic_mac::Session::test_stub()),
                    os93_companion: None,
                    unclassic_disk_attached: false,
                    guest_services: None,
                    _storage_lock: lease,
                    env_vars: None,
                    resolved_machine_type: None,
            resolved_machine_capability: None,
                    guest_vm_runtime_status: Arc::new(Mutex::new(GuestVmRuntimeStatus::default())),
                    launch_queue: Arc::new(Mutex::new(LaunchQueueState::default())),
                    shutdown_watch: Arc::new(Mutex::new(
                        crate::shutdown_watch::ShutdownWatch::default(),
                    )),
                    thumbnail_stop: ThumbnailStopSignal::new(),
                    reader_thread: None,
                    event_thread: None,
                    thumbnail_thread: None,
                    printer_watcher: None,
                    pending_restore_swap_guard: None,
                log_path: None,
                },
            );
            assert!(state.has_active_unclassic_mac());
            assert!(
                unclassic_runtime::remove_unclassic_runtime_in_checked(&kit, || {
                    state.has_active_unclassic_mac()
                })
                .is_err()
            );

            let mut rv = state.running.lock().unwrap().remove(vm_id).unwrap();
            let _ = rv.child.wait();
            assert!(!state.has_active_unclassic_mac());
            unclassic_runtime::remove_unclassic_runtime_in_checked(&kit, || {
                state.has_active_unclassic_mac()
            })
            .unwrap();
            assert!(!kit.exists());
        });
    }

    #[test]
    fn inspector_window_label_allows_only_inspector_windows() {
        assert!(is_inspector_window_label("inspector"));
        assert!(is_inspector_window_label("inspector-1"));
        assert!(!is_inspector_window_label("main"));
        assert!(!is_inspector_window_label("settings"));
        assert!(!is_inspector_window_label("inspector_foo"));
    }

    #[test]
    fn profile_sessions_dir_creates_private_directory_and_rejects_symlink() {
        let root_dir = std::env::temp_dir().join(format!("ns-profile-dir-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root_dir);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = std::fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root_dir.clone());
        let library = root_dir.join("VMs");
        std::fs::create_dir_all(&library).expect("library");

        vm::test_with_library_root(&library, || {
            let dir = profile_sessions_dir().expect("create profile_sessions_dir");
            assert_eq!(dir, root_dir.join("profile-sessions"));
            let meta = std::fs::symlink_metadata(&dir).expect("metadata");
            assert!(meta.is_dir());
            assert!(!meta.file_type().is_symlink());
            #[cfg(unix)]
            {
                use std::os::unix::fs::PermissionsExt;
                assert_eq!(meta.permissions().mode() & 0o777, 0o700);
            }

            std::fs::remove_dir_all(&dir).expect("remove dir");
            let decoy = root_dir.join("decoy-dir");
            std::fs::create_dir_all(&decoy).expect("decoy");
            #[cfg(unix)]
            {
                std::os::unix::fs::symlink(&decoy, &dir).expect("symlink");
                assert!(profile_sessions_dir().is_err());
            }
        });
    }

    #[test]
    fn save_profile_session_to_dir_hardens_permissions_uniqueness_size_and_symlinks() {
        let root_dir = std::env::temp_dir().join(format!("ns-save-prof-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root_dir);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = std::fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root_dir.clone());
        let sessions_dir = root_dir.join("sessions");
        std::fs::create_dir_all(&sessions_dir).expect("sessions dir");

        let p1 = save_profile_session_to_dir(&sessions_dir, r#"{"a":1}"#).expect("save 1");
        let p2 = save_profile_session_to_dir(&sessions_dir, r#"{"a":2}"#).expect("save 2");
        assert_ne!(p1, p2);
        assert_eq!(std::fs::read_to_string(&p1).unwrap(), r#"{"a":1}"#);
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            let mode = std::fs::symlink_metadata(&p1).unwrap().permissions().mode() & 0o777;
            assert_eq!(mode, 0o600);
        }

        let oversized = "x".repeat(MAX_PROFILE_SESSION_BYTES + 1);
        assert!(save_profile_session_to_dir(&sessions_dir, &oversized).is_err());

        let symlink_dir = root_dir.join("symlink-sessions");
        #[cfg(unix)]
        {
            std::os::unix::fs::symlink(&sessions_dir, &symlink_dir).expect("symlink dir");
            assert!(save_profile_session_to_dir(&symlink_dir, "{}").is_err());
        }
    }

    #[test]
    fn read_scoped_inspector_file_enforces_roots_traversal_symlinks_and_cap() {
        let root_dir = std::env::temp_dir().join(format!("ns-read-scoped-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root_dir);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = std::fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root_dir.clone());

        let allowed_sessions = root_dir.join("profile-sessions");
        let allowed_vms = root_dir.join("VMs");
        let vm_logs = allowed_vms.join("Mac.sheepvm").join("logs");
        let outside_dir = root_dir.join("outside");
        std::fs::create_dir_all(&allowed_sessions).expect("sessions");
        std::fs::create_dir_all(&vm_logs).expect("vm logs");
        std::fs::create_dir_all(&outside_dir).expect("outside");

        let ok_session = allowed_sessions.join("s1.sheepshaver-profile");
        let ok_log = vm_logs.join("run.log");
        let outside_file = outside_dir.join("secret.txt");
        std::fs::write(&ok_session, "session-ok").expect("write session");
        std::fs::write(&ok_log, "log-ok").expect("write log");
        std::fs::write(&outside_file, "secret").expect("write outside");

        let roots = vec![allowed_sessions.clone(), allowed_vms.clone()];

        assert_eq!(
            read_scoped_inspector_file(&ok_session, &roots, 1024).unwrap(),
            "session-ok"
        );
        assert_eq!(
            read_scoped_inspector_file(&ok_log, &roots, 1024).unwrap(),
            "log-ok"
        );
        assert!(read_scoped_inspector_file(Path::new(""), &roots, 1024).is_err());
        assert!(read_scoped_inspector_file(Path::new("relative.log"), &roots, 1024).is_err());
        assert!(read_scoped_inspector_file(&outside_file, &roots, 1024).is_err());

        let traversal = allowed_sessions
            .join("..")
            .join("outside")
            .join("secret.txt");
        assert!(read_scoped_inspector_file(&traversal, &roots, 1024).is_err());

        let sub_dir = allowed_sessions.join("sub");
        std::fs::create_dir_all(&sub_dir).expect("sub");
        let in_root_parent_dir = sub_dir.join("..").join("s1.sheepshaver-profile");
        assert!(read_scoped_inspector_file(&in_root_parent_dir, &roots, 1024).is_err());

        let big_file = allowed_sessions.join("big.json");
        std::fs::write(&big_file, "0123456789").expect("write big");
        assert!(read_scoped_inspector_file(&big_file, &roots, 5).is_err());
        assert_eq!(
            read_scoped_inspector_file(&big_file, &roots, 10).unwrap(),
            "0123456789"
        );

        #[cfg(unix)]
        {
            let link_out = allowed_sessions.join("escape.log");
            std::os::unix::fs::symlink(&outside_file, &link_out).expect("symlink leaf");
            assert!(read_scoped_inspector_file(&link_out, &roots, 1024).is_err());

            let link_dir = allowed_sessions.join("link-out-dir");
            std::os::unix::fs::symlink(&outside_dir, &link_dir).expect("symlink ancestor");
            assert!(
                read_scoped_inspector_file(&link_dir.join("secret.txt"), &roots, 1024).is_err()
            );
        }
    }

    #[test]
    fn vm_launch_info_serializes_unclassic_disk_attached() {
        let info = VmLaunchInfo {
            launched_at_ms: 1234,
            run_id: 7,
            unclassic_disk_attached: true,
        };
        let value = serde_json::to_value(&info).unwrap();
        assert_eq!(value["launchedAtMs"], 1234);
        assert_eq!(value["runId"], 7);
        assert_eq!(value["unclassicDiskAttached"], true);
    }

    #[test]
    fn launch_reservation_releases_on_panic_and_keeps_running_unlocked() {
        let state = Arc::new(test_app_state());
        let state_panic = Arc::clone(&state);
        let panicked = std::panic::catch_unwind(std::panic::AssertUnwindSafe(move || {
            let _guard = LaunchReservationGuard::acquire_with_messages(
                &state_panic,
                "mac-panic",
                "running",
                "starting",
            )
            .unwrap();
            assert!(
                state_panic.running.try_lock().is_ok(),
                "state.running must be released while launch reservation is held"
            );
            panic!("simulated spawn failure");
        }));
        assert!(panicked.is_err());

        // Panic unwind must drop the guard so the reservation can be re-acquired.
        let barrier = Arc::new(std::sync::Barrier::new(2));
        let mut handles = Vec::new();
        for _ in 0..2 {
            let s = Arc::clone(&state);
            let b = Arc::clone(&barrier);
            handles.push(std::thread::spawn(move || {
                b.wait();
                let res = LaunchReservationGuard::acquire_with_messages(
                    &s,
                    "mac-panic",
                    "running",
                    "starting",
                );
                let ok = res.is_ok();
                if let Ok(_g) = res {
                    std::thread::sleep(std::time::Duration::from_millis(25));
                }
                ok
            }));
        }
        let successes: usize = handles
            .into_iter()
            .map(|h| h.join().unwrap())
            .filter(|ok| *ok)
            .count();
        assert_eq!(
            successes, 1,
            "exactly one concurrent launcher must win reservation"
        );

        let reacquired = LaunchReservationGuard::acquire_with_messages(
            &state,
            "mac-panic",
            "running",
            "starting",
        );
        assert!(reacquired.is_ok());
    }

    #[cfg(unix)]
    #[test]
    fn app_quit_gates_on_live_running_vms_and_reaps_exited_children() {
        use std::fs;
        use std::time::Duration;

        let root_dir =
            std::env::temp_dir().join(format!("ns-app-quit-gate-{}", std::process::id()));
        let _ = fs::remove_dir_all(&root_dir);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root_dir.clone());
        let library = root_dir.join("VMs");
        let vm_id = "quit-gate.sheepvm";
        let vm_dir = library.join(vm_id);
        fs::create_dir_all(&vm_dir).unwrap();
        let profile: vm::VmProfile = serde_json::from_value(serde_json::json!({
            "id": vm_id,
            "name": "Quit Gate Test",
            "rom_path": "",
            "ram_mb": 256,
            "disk_paths": [],
            "cd_path": "",
            "screen": "win/800/600",
            "machine_target": "newworld",
            "os_target": "macos922",
            "storage_topology": "native-separate-v1",
            "newworld_boot_role": "installed",
            "ati_graphics": true,
            "graphics_policy_version": 1,
        }))
        .unwrap();
        fs::write(
            library.join("vms.json"),
            serde_json::to_vec(&vec![profile]).unwrap(),
        )
        .unwrap();

        vm::test_with_library_root(&library, || {
            let state = test_app_state();
            assert!(active_running_vm_ids_for_quit(&state).is_empty());

            // pending_app_quit swap returns true once then clears.
            state.pending_app_quit.store(true, Ordering::Release);
            assert!(state.pending_app_quit.swap(false, Ordering::AcqRel));
            assert!(!state.pending_app_quit.swap(false, Ordering::AcqRel));

            let make_rv = |cmd: &str| {
                let child = std::process::Command::new("/bin/sh")
                    .args(["-c", cmd])
                    .spawn()
                    .unwrap();
                let lease = vm::lock_storage(vm_id).unwrap();
                RunningVm {
                    child,
                    startup_sound: None,
                    console_transport: crate::vm::ConsoleTransport::Sdl3,
                    launched_at_ms: 0,
                    run_id: Arc::new(AtomicU64::new(1)),
                    rpc: None,
                    rpc_borrowed: false,
                    managed_by_sheep: false,
                    rom_selection: None,
                    _companion: None,
                    os93_companion: None,
                    unclassic_disk_attached: false,
                    guest_services: None,
                    _storage_lock: lease,
                    env_vars: None,
                    resolved_machine_type: None,
            resolved_machine_capability: None,
                    guest_vm_runtime_status: Arc::new(Mutex::new(GuestVmRuntimeStatus::default())),
                    launch_queue: Arc::new(Mutex::new(LaunchQueueState::default())),
                    shutdown_watch: Arc::new(Mutex::new(
                        crate::shutdown_watch::ShutdownWatch::default(),
                    )),
                    thumbnail_stop: ThumbnailStopSignal::new(),
                    reader_thread: None,
                    event_thread: None,
                    thumbnail_thread: None,
                    printer_watcher: None,
                    pending_restore_swap_guard: None,
                log_path: None,
                }
            };

            // Exited child must be reaped before deciding whether app.quit needs confirmation.
            let mut exited = make_rv("exit 0");
            let session = guest_services::Session::new().unwrap();
            let updates = session.disc(guest_services::Disc::Updates);
            fs::write(&updates, b"session disc").unwrap();
            exited.guest_services = Some(Arc::new(Mutex::new(session)));
            let run_id = exited.run_id.clone();
            exited.child.wait().unwrap();
            state
                .running
                .lock()
                .unwrap()
                .insert(vm_id.to_string(), exited);
            let owner = SessionOpticalOwner {
                state: &state,
                run_id: &run_id,
                epoch: 1,
            };

            // If publication wins, the reaper must see and clear the selection.
            owner.publish(vm_id, updates.to_str().unwrap()).unwrap();
            assert!(active_running_vm_ids_for_quit(&state).is_empty());
            assert!(!updates.exists(), "reaping must remove the staged image");
            assert!(vm::get_profile(vm_id)
                .unwrap()
                .runtime_optical_media
                .is_none());

            // If exit wins after the insert RPC, a late publication must fail
            // and the staged image must still be removed by its caller.
            let mut exiting = make_rv("exit 0");
            let session = Arc::new(Mutex::new(guest_services::Session::new().unwrap()));
            let updates = session.lock().unwrap().disc(guest_services::Disc::Updates);
            exiting.guest_services = Some(session.clone());
            exiting.rpc_borrowed = true;
            let run_id = exiting.run_id.clone();
            exiting.child.wait().unwrap();
            state
                .running
                .lock()
                .unwrap()
                .insert(vm_id.to_string(), exiting);
            let owner = SessionOpticalOwner {
                state: &state,
                run_id: &run_id,
                epoch: 1,
            };
            let result = guest_services::stage_and_insert(&updates, b"session disc", || {
                assert!(active_running_vm_ids_for_quit(&state).is_empty());
                owner.publish(vm_id, updates.to_str().unwrap()).map(|_| ())
            });
            assert_eq!(result.unwrap_err(), "Guest session changed.");
            assert!(!updates.exists());
            assert!(vm::get_profile(vm_id)
                .unwrap()
                .runtime_optical_media
                .is_none());

            // Live child must gate app.quit, and stop_running_vms_for_quit drains it cleanly.
            let live = make_rv("sleep 30");
            let ordinary = root_dir.join("Sheep Updates.dsk");
            fs::write(&ordinary, b"user disc").unwrap();
            let ordinary_path = ordinary.to_string_lossy().into_owned();
            vm::set_runtime_optical_media(vm_id, Some(ordinary_path.clone())).unwrap();
            state
                .running
                .lock()
                .unwrap()
                .insert(vm_id.to_string(), live);
            assert_eq!(
                active_running_vm_ids_for_quit(&state),
                vec![vm_id.to_string()]
            );
            assert!(stop_running_vms_for_quit(&state, Duration::from_secs(3)).is_ok());
            assert!(state.running.lock().unwrap().is_empty());
            assert_eq!(fs::read(&ordinary).unwrap(), b"user disc");
            assert_eq!(
                vm::get_profile(vm_id).unwrap().runtime_optical_media,
                Some(ordinary_path)
            );

            // In-flight launch reservation must gate app.quit and late-inserted children must be signaled.
            let state = Arc::new(state);
            let guard = LaunchReservationGuard::acquire(&state, vm_id).unwrap();
            assert_eq!(
                active_running_vm_ids_for_quit(&state),
                vec![vm_id.to_string()]
            );
            std::thread::scope(|scope| {
                let state_late = Arc::clone(&state);
                let late_thread = scope.spawn(move || {
                    let _g = guard;
                    std::thread::sleep(Duration::from_millis(120));
                    let child = std::process::Command::new("/bin/sh")
                        .args(["-c", "sleep 30"])
                        .spawn()
                        .unwrap();
                    let lease = vm::lock_storage(vm_id).unwrap();
                    state_late.running.lock().unwrap().insert(
                        vm_id.to_string(),
                        RunningVm {
                            child,
                            startup_sound: None,
                            console_transport: crate::vm::ConsoleTransport::Sdl3,
                            launched_at_ms: 0,
                            run_id: Arc::new(AtomicU64::new(2)),
                            rpc: None,
                            rpc_borrowed: false,
                            managed_by_sheep: false,
                            rom_selection: None,
                            _companion: None,
                            os93_companion: None,
                            unclassic_disk_attached: false,
                            guest_services: None,
                            _storage_lock: lease,
                            env_vars: None,
                            resolved_machine_type: None,
            resolved_machine_capability: None,
                            guest_vm_runtime_status: Arc::new(Mutex::new(
                                GuestVmRuntimeStatus::default(),
                            )),
                            launch_queue: Arc::new(Mutex::new(LaunchQueueState::default())),
                            shutdown_watch: Arc::new(Mutex::new(
                                crate::shutdown_watch::ShutdownWatch::default(),
                            )),
                            thumbnail_stop: ThumbnailStopSignal::new(),
                            reader_thread: None,
                            event_thread: None,
                            thumbnail_thread: None,
                            printer_watcher: None,
                            pending_restore_swap_guard: None,
                log_path: None,
                        },
                    );
                });
                assert!(stop_running_vms_for_quit(&state, Duration::from_secs(3)).is_ok());
                late_thread.join().unwrap();
            });
            assert!(state.running.lock().unwrap().is_empty());
            assert!(state.launches_in_flight.lock().unwrap().is_empty());

            // Stubborn SIGTERM-ignoring child must escalate to SIGKILL and be reaped.
            state
                .running
                .lock()
                .unwrap()
                .insert(vm_id.to_string(), make_rv("trap '' TERM; sleep 30"));
            assert!(stop_running_vms_for_quit(&state, Duration::from_millis(120)).is_ok());
            assert!(state.running.lock().unwrap().is_empty());

            // Unstoppable in-flight reservation must fail closed rather than allowing app.exit(0).
            let stuck_guard = LaunchReservationGuard::acquire(&state, vm_id).unwrap();
            let err = stop_running_vms_for_quit(&state, Duration::from_millis(60)).unwrap_err();
            assert!(err.contains("aborting quit"), "{err}");
            drop(stuck_guard);
        });
    }

    #[test]
    fn library_quit_handoff_survives_mid_creation_race_and_resets_on_build_error() {
        let state = test_app_state();

        // Scenario 1: Dock Reopen creates main (!library_ready), then Cmd+Q arrives before init().
        assert!(!plan_library_quit_handoff(false, &state, None));
        assert!(!state.library_ready.load(Ordering::Acquire));
        assert!(!state.pending_app_quit.load(Ordering::Acquire));

        assert!(!plan_library_quit_handoff(true, &state, Some("app.quit")));
        assert!(
            state.pending_app_quit.load(Ordering::Acquire),
            "Cmd+Q before library_ready must latch pending_app_quit instead of emitting early"
        );

        // Scenario 2: Double Cmd+Q while main is still initializing must NOT clear pending_app_quit.
        assert!(!plan_library_quit_handoff(true, &state, Some("app.quit")));
        assert!(state.pending_app_quit.load(Ordering::Acquire));

        // Once JS calls take_pending_app_quit, library_ready flips true and pending_app_quit drains once.
        state.library_ready.store(true, Ordering::Release);
        assert!(state.pending_app_quit.swap(false, Ordering::AcqRel));
        assert!(!state.pending_app_quit.swap(false, Ordering::AcqRel));

        // Scenario 3: Once library_ready is true, Cmd+Q emits immediately without latching.
        assert!(plan_library_quit_handoff(true, &state, Some("app.quit")));
        assert!(!state.pending_app_quit.load(Ordering::Acquire));

        // Scenario 4: Closing main clears library_ready; failed rebuild resets pending_app_quit.
        state.library_ready.store(false, Ordering::Release);
        assert!(!plan_library_quit_handoff(false, &state, Some("app.quit")));
        assert!(state.pending_app_quit.load(Ordering::Acquire));
        handle_library_window_build_result(&state, Some("app.quit"), false);
        assert!(!state.pending_app_quit.load(Ordering::Acquire));
        assert!(!state.library_ready.load(Ordering::Acquire));
    }

    #[cfg(unix)]
    #[test]
    fn rpc_get_stats_and_display_resize_release_running_lock_across_uds_io() {
        use std::fs;
        use std::io::{Read, Write};
        use std::os::unix::net::UnixListener;

        let root_dir = std::env::temp_dir().join(format!("ns-rpc-borrow-{}", std::process::id()));
        let _ = fs::remove_dir_all(&root_dir);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root_dir.clone());
        let library = root_dir.join("VMs");
        let vm_id = "rpc-borrow.sheepvm";
        let vm_dir = library.join(vm_id);
        fs::create_dir_all(&vm_dir).unwrap();
        fs::write(library.join("vms.json"), b"[]").unwrap();

        let socket_path = root_dir.join("rpc.sock");
        let listener = UnixListener::bind(&socket_path).unwrap();
        fs::write(
            vm_dir.join("rpc_socket"),
            socket_path.to_string_lossy().as_bytes(),
        )
        .unwrap();

        vm::test_with_library_root(&library, || {
            let state = Arc::new(test_app_state());
            assert_eq!(
                rpc_get_stats_for_state(vm_id, &state).unwrap_err(),
                "That Mac is not running"
            );
            assert_eq!(
                rpc_set_cpu_speed_for_state(vm_id, 0, &state).unwrap_err(),
                "CPU speed limit must be between 1% and 100%."
            );
            assert_eq!(
                rpc_display_resize_for_state(vm_id, 1, 1, 100, 100, &state).unwrap_err(),
                "Invalid display resize request"
            );

            let child = std::process::Command::new("/bin/sh")
                .args(["-c", "exit 0"])
                .spawn()
                .unwrap();
            let lease = vm::lock_storage(vm_id).unwrap();
            state.running.lock().unwrap().insert(
                vm_id.to_string(),
                RunningVm {
                    child,
                    startup_sound: None,
                    console_transport: crate::vm::ConsoleTransport::Sdl3,
                    launched_at_ms: 0,
                    run_id: Arc::new(AtomicU64::new(1)),
                    rpc: None,
                    rpc_borrowed: false,
                    managed_by_sheep: false,
                    rom_selection: None,
                    _companion: None,
                    os93_companion: None,
                    unclassic_disk_attached: false,
                    guest_services: None,
                    _storage_lock: lease,
                    env_vars: None,
                    resolved_machine_type: None,
            resolved_machine_capability: None,
                    guest_vm_runtime_status: Arc::new(Mutex::new(GuestVmRuntimeStatus::default())),
                    launch_queue: Arc::new(Mutex::new(LaunchQueueState::default())),
                    shutdown_watch: Arc::new(Mutex::new(
                        crate::shutdown_watch::ShutdownWatch::default(),
                    )),
                    thumbnail_stop: ThumbnailStopSignal::new(),
                    reader_thread: None,
                    event_thread: None,
                    thumbnail_thread: None,
                    printer_watcher: None,
                    pending_restore_swap_guard: None,
                log_path: None,
                },
            );

            let state_srv = Arc::clone(&state);
            let payload = b"blocks=42";
            let server = std::thread::spawn(move || {
                let (mut stream, _) = listener.accept().unwrap();
                let mut req = [0u8; 12];
                stream.read_exact(&mut req).unwrap();
                let lock_free = state_srv.running.try_lock().is_ok();
                for word in [-3003i32, -2004i32, payload.len() as i32] {
                    stream.write_all(&word.to_be_bytes()).unwrap();
                }
                stream.write_all(payload).unwrap();
                stream.write_all(&(-3002i32).to_be_bytes()).unwrap();
                lock_free
            });

            let result = rpc_get_stats_for_state(vm_id, &state).unwrap();
            assert!(
                server.join().unwrap(),
                "state.running must not be locked during UDS I/O"
            );
            assert_eq!(result, "blocks=42");

            // Simulate the single connection being checked out while Browse
            // polls. Release it during the wait, as the real borrow guard does.
            let occupy = || {
                let mut running = state.running.lock().unwrap();
                let vm = running.get_mut(vm_id).unwrap();
                vm.rpc_borrowed = true;
                vm.rpc.take().unwrap()
            };
            let mut held = Some(occupy());
            let mut dispatches = 0;
            let response = console_with_admission(
                &state,
                vm_id,
                || {
                    let mut running = state.running.try_lock().unwrap();
                    let vm = running.get_mut(vm_id).unwrap();
                    vm.rpc = Some(held.take().unwrap());
                    vm.rpc_borrowed = false;
                },
                |_| {
                    dispatches += 1;
                    Ok("ready".to_string())
                },
            );
            assert_eq!(response.unwrap(), "ready");
            assert_eq!(dispatches, 1);

            let held = occupy();
            let mut waits = 0;
            let busy = console_with_admission::<()>(
                &state,
                vm_id,
                || waits += 1,
                |_| panic!("still borrowed"),
            );
            assert!(busy.unwrap_err().contains("busy"));
            assert_eq!(waits, 12);
            let stale = console_with_admission::<()>(
                &state,
                vm_id,
                || {
                    state.running.lock().unwrap()[vm_id]
                        .run_id
                        .fetch_add(1, Ordering::Release);
                },
                |_| panic!("new guest"),
            );
            assert!(stale.unwrap_err().contains("restarted"));
            {
                let mut running = state.running.lock().unwrap();
                let vm = running.get_mut(vm_id).unwrap();
                vm.rpc_borrowed = false;
                vm.rpc = Some(held);
            }
            let lost = console_with_admission::<()>(
                &state,
                vm_id,
                || panic!("already sent"),
                |_| {
                    dispatches += 1;
                    Err("lost confirmation reply".into())
                },
            );
            assert_eq!(lost.unwrap_err(), "lost confirmation reply");
            assert_eq!(dispatches, 2);
            let mut rv = state.running.lock().unwrap().remove(vm_id).unwrap();
            assert!(!rv.rpc_borrowed);
            assert!(rv.rpc.is_none());
            let _ = rv.child.wait();
        });
    }

    #[cfg(unix)]
    #[test]
    fn rpc_set_mouse_grab_waits_through_brief_rpc_borrow() {
        use std::fs;
        use std::io::{Read, Write};
        use std::os::unix::net::UnixListener;

        let root_dir = std::env::temp_dir().join(format!(
            "ns-rpc-grab-borrow-{}",
            std::process::id()
        ));
        let _ = fs::remove_dir_all(&root_dir);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root_dir.clone());
        let library = root_dir.join("VMs");
        let vm_id = "rpc-grab-borrow.sheepvm";
        let vm_dir = library.join(vm_id);
        fs::create_dir_all(&vm_dir).unwrap();
        fs::write(library.join("vms.json"), b"[]").unwrap();

        let socket_path = root_dir.join("rpc.sock");
        let listener = UnixListener::bind(&socket_path).unwrap();
        fs::write(
            vm_dir.join("rpc_socket"),
            socket_path.to_string_lossy().as_bytes(),
        )
        .unwrap();

        vm::test_with_library_root(&library, || {
            let state = Arc::new(test_app_state());
            let child = std::process::Command::new("/bin/sh")
                .args(["-c", "exit 0"])
                .spawn()
                .unwrap();
            let lease = vm::lock_storage(vm_id).unwrap();
            state.running.lock().unwrap().insert(
                vm_id.to_string(),
                RunningVm {
                    child,
                    startup_sound: None,
                    console_transport: crate::vm::ConsoleTransport::Sdl3,
                    launched_at_ms: 0,
                    run_id: Arc::new(AtomicU64::new(1)),
                    rpc: None,
                    rpc_borrowed: true,
                    managed_by_sheep: false,
                    rom_selection: None,
                    _companion: None,
                    os93_companion: None,
                    unclassic_disk_attached: false,
                    guest_services: None,
                    _storage_lock: lease,
                    env_vars: None,
                    resolved_machine_type: None,
            resolved_machine_capability: None,
                    guest_vm_runtime_status: Arc::new(Mutex::new(GuestVmRuntimeStatus::default())),
                    launch_queue: Arc::new(Mutex::new(LaunchQueueState::default())),
                    shutdown_watch: Arc::new(Mutex::new(
                        crate::shutdown_watch::ShutdownWatch::default(),
                    )),
                    thumbnail_stop: ThumbnailStopSignal::new(),
                    reader_thread: None,
                    event_thread: None,
                    thumbnail_thread: None,
                    printer_watcher: None,
                    pending_restore_swap_guard: None,
                    log_path: None,
                },
            );

            let released = Arc::new(AtomicBool::new(false));
            let released_rel = Arc::clone(&released);
            let state_release = Arc::clone(&state);
            let releaser = std::thread::spawn(move || {
                std::thread::sleep(std::time::Duration::from_millis(60));
                let mut running = state_release.running.lock().unwrap();
                running.get_mut(vm_id).unwrap().rpc_borrowed = false;
                released_rel.store(true, Ordering::Release);
            });

            let released_srv = Arc::clone(&released);
            let state_srv = Arc::clone(&state);
            let server = std::thread::spawn(move || {
                let (mut stream, _) = listener.accept().unwrap();
                let mut req = [0u8; 20];
                stream.read_exact(&mut req).unwrap();
                let lock_free = state_srv.running.try_lock().is_ok();
                let saw_release = released_srv.load(Ordering::Acquire);
                let words: Vec<i32> = req
                    .chunks_exact(4)
                    .map(|c| i32::from_be_bytes(c.try_into().unwrap()))
                    .collect();
                stream.write_all(&(-3002i32).to_be_bytes()).unwrap();
                (words, lock_free, saw_release)
            });

            rpc_set_mouse_grab_for_state(vm_id, false, &state).unwrap();
            releaser.join().unwrap();
            let (words, lock_free, saw_release) = server.join().unwrap();
            assert!(lock_free, "state.running must not be locked during UDS I/O");
            assert!(saw_release, "rpc_set_mouse_grab must wait until rpc_borrowed clears");
            assert_eq!(
                words,
                vec![
                    rpc_client::RPC_MESSAGE_START,
                    rpc_client::METHOD_MOUSE_GRAB,
                    rpc_client::RPC_TYPE_INT32,
                    0,
                    rpc_client::RPC_MESSAGE_END,
                ]
            );
            let mut rv = state.running.lock().unwrap().remove(vm_id).unwrap();
            assert!(!rv.rpc_borrowed);
            let _ = rv.child.wait();
        });
    }

    #[cfg(unix)]
    #[test]
    fn inspector_rpc_commands_release_running_lock_across_uds_io() {
        use std::fs;
        use std::io::{Read, Write};
        use std::os::unix::net::UnixListener;

        let root_dir =
            std::env::temp_dir().join(format!("ns-insp-rpc-borrow-{}", std::process::id()));
        let _ = fs::remove_dir_all(&root_dir);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root_dir.clone());
        let library = root_dir.join("VMs");
        let vm_id = "insp-rpc-borrow.sheepvm";
        let vm_dir = library.join(vm_id);
        fs::create_dir_all(&vm_dir).unwrap();
        fs::write(library.join("vms.json"), b"[]").unwrap();

        let socket_path = root_dir.join("rpc.sock");
        let listener = UnixListener::bind(&socket_path).unwrap();
        fs::write(
            vm_dir.join("rpc_socket"),
            socket_path.to_string_lossy().as_bytes(),
        )
        .unwrap();

        vm::test_with_library_root(&library, || {
            let state = Arc::new(test_app_state());
            assert_eq!(
                rpc_dump_registers_for_state(vm_id, &state).unwrap_err(),
                "That Mac is not running"
            );
            assert_eq!(
                rpc_read_memory_for_state(vm_id, 0, 16, &state).unwrap_err(),
                "That Mac is not running"
            );
            assert_eq!(
                rpc_get_string_for_state(vm_id, &state, rpc_client::METHOD_GET_PROFILE)
                    .unwrap_err(),
                "That Mac is not running"
            );

            let child = std::process::Command::new("/bin/sh")
                .args(["-c", "exit 0"])
                .spawn()
                .unwrap();
            let lease = vm::lock_storage(vm_id).unwrap();
            state.running.lock().unwrap().insert(
                vm_id.to_string(),
                RunningVm {
                    child,
                    startup_sound: None,
                    console_transport: crate::vm::ConsoleTransport::Sdl3,
                    launched_at_ms: 0,
                    run_id: Arc::new(AtomicU64::new(1)),
                    rpc: None,
                    rpc_borrowed: false,
                    managed_by_sheep: false,
                    rom_selection: None,
                    _companion: None,
                    os93_companion: None,
                    unclassic_disk_attached: false,
                    guest_services: None,
                    _storage_lock: lease,
                    env_vars: None,
                    resolved_machine_type: None,
            resolved_machine_capability: None,
                    guest_vm_runtime_status: Arc::new(Mutex::new(GuestVmRuntimeStatus::default())),
                    launch_queue: Arc::new(Mutex::new(LaunchQueueState::default())),
                    shutdown_watch: Arc::new(Mutex::new(
                        crate::shutdown_watch::ShutdownWatch::default(),
                    )),
                    thumbnail_stop: ThumbnailStopSignal::new(),
                    reader_thread: None,
                    event_thread: None,
                    thumbnail_thread: None,
                    printer_watcher: None,
                    pending_restore_swap_guard: None,
                log_path: None,
                },
            );

            let state_srv = Arc::clone(&state);
            let server = std::thread::spawn(move || {
                let (mut stream, _) = listener.accept().unwrap();
                let mut all_lock_free = true;
                for expected_method in [
                    rpc_client::METHOD_DUMP_REGISTERS,
                    rpc_client::METHOD_GET_PROFILE,
                    rpc_client::METHOD_READ_MEMORY,
                ] {
                    let mut hdr = [0u8; 12];
                    stream.read_exact(&mut hdr).unwrap();
                    let method = i32::from_be_bytes(hdr[4..8].try_into().unwrap());
                    assert_eq!(method, expected_method);
                    all_lock_free &= state_srv.running.try_lock().is_ok();
                    if expected_method == rpc_client::METHOD_READ_MEMORY {
                        let mut args = [0u8; 16];
                        stream.read_exact(&mut args).unwrap();
                        let bytes = [0x41u8; 4];
                        for word in [-3003i32, -2005i32, -2000i32, bytes.len() as i32] {
                            stream.write_all(&word.to_be_bytes()).unwrap();
                        }
                        stream.write_all(&bytes).unwrap();
                    } else {
                        let payload = b"ok";
                        for word in [-3003i32, -2004i32, payload.len() as i32] {
                            stream.write_all(&word.to_be_bytes()).unwrap();
                        }
                        stream.write_all(payload).unwrap();
                    }
                    stream.write_all(&(-3002i32).to_be_bytes()).unwrap();
                }
                all_lock_free
            });

            assert_eq!(rpc_dump_registers_for_state(vm_id, &state).unwrap(), "ok");
            assert_eq!(
                rpc_get_string_for_state(vm_id, &state, rpc_client::METHOD_GET_PROFILE).unwrap(),
                "ok"
            );
            let hex = rpc_read_memory_for_state(vm_id, 0x100, 4, &state).unwrap();
            assert!(hex.contains("00000100  41 41 41 41"), "{hex}");
            assert!(
                server.join().unwrap(),
                "state.running must stay unlocked during inspector RPC"
            );

            let mut rv = state.running.lock().unwrap().remove(vm_id).unwrap();
            let _ = rv.child.wait();
        });
    }

    #[cfg(unix)]
    #[test]
    fn process_group_kills_descendants_holding_stderr_and_prevents_reader_hang() {
        use std::fs;
        use std::io::Read;
        use std::os::unix::process::CommandExt;
        use std::time::Duration;

        let root_dir =
            std::env::temp_dir().join(format!("ns-pgrp-descendant-{}", std::process::id()));
        let _ = fs::remove_dir_all(&root_dir);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root_dir.clone());
        let library = root_dir.join("VMs");
        let vm_id = "pgrp-desc.sheepvm";
        fs::create_dir_all(library.join(vm_id)).unwrap();
        fs::write(library.join("vms.json"), b"[]").unwrap();

        let spawn_tree = |pid_file: &Path| -> RunningVm {
            let script = format!(
                "sh -c 'trap \"\" TERM; sleep 30' &\necho $! > \"{}\"\nwait\n",
                pid_file.display()
            );
            let mut cmd = std::process::Command::new("/bin/sh");
            cmd.args(["-c", &script])
                .stderr(Stdio::piped())
                .process_group(0);
            let mut child = cmd.spawn().unwrap();
            let mut stderr = child.stderr.take().unwrap();
            let reader_thread = Some(std::thread::spawn(move || {
                let mut buf = Vec::new();
                let _ = stderr.read_to_end(&mut buf);
            }));
            let deadline = std::time::Instant::now() + Duration::from_secs(3);
            // The shell creates the file before it writes the number.
            let written = || fs::read_to_string(pid_file).is_ok_and(|pid| pid.ends_with('\n'));
            while !written() && std::time::Instant::now() < deadline {
                std::thread::sleep(Duration::from_millis(10));
            }
            assert!(written(), "descendant pid file was not written");
            let lease = vm::lock_storage(vm_id).unwrap();
            RunningVm {
                child,
                startup_sound: None,
                console_transport: crate::vm::ConsoleTransport::Sdl3,
                launched_at_ms: 0,
                run_id: Arc::new(AtomicU64::new(1)),
                rpc: None,
                rpc_borrowed: false,
                managed_by_sheep: false,
                rom_selection: None,
                _companion: None,
                os93_companion: None,
                unclassic_disk_attached: false,
                guest_services: None,
                _storage_lock: lease,
                env_vars: None,
                resolved_machine_type: None,
            resolved_machine_capability: None,
                guest_vm_runtime_status: Arc::new(Mutex::new(GuestVmRuntimeStatus::default())),
                launch_queue: Arc::new(Mutex::new(LaunchQueueState::default())),
                shutdown_watch: Arc::new(Mutex::new(
                    crate::shutdown_watch::ShutdownWatch::default(),
                )),
                thumbnail_stop: ThumbnailStopSignal::new(),
                reader_thread,
                event_thread: None,
                thumbnail_thread: None,
                printer_watcher: None,
                pending_restore_swap_guard: None,
                log_path: None,
            }
        };

        vm::test_with_library_root(&library, || {
            let state = test_app_state();

            // 1. stop_running_vms_for_quit kills descendant trapping SIGTERM and closes stderr.
            let pid_file_1 = root_dir.join("desc1.pid");
            let rv1 = spawn_tree(&pid_file_1);
            let desc1_pid: i32 = fs::read_to_string(&pid_file_1)
                .unwrap()
                .trim()
                .parse()
                .unwrap();
            state.running.lock().unwrap().insert(vm_id.to_string(), rv1);
            assert!(stop_running_vms_for_quit(&state, Duration::from_millis(120)).is_ok());
            assert!(state.running.lock().unwrap().is_empty());
            std::thread::sleep(Duration::from_millis(50));
            assert_eq!(unsafe { libc::kill(desc1_pid, 0) }, -1);
            assert_eq!(
                std::io::Error::last_os_error().raw_os_error(),
                Some(libc::ESRCH),
                "descendant process must not survive quit"
            );

            // 2. stop_uninserted_running_vm kills descendant and joins reader_thread cleanly.
            let pid_file_2 = root_dir.join("desc2.pid");
            let rv2 = spawn_tree(&pid_file_2);
            let desc2_pid: i32 = fs::read_to_string(&pid_file_2)
                .unwrap()
                .trim()
                .parse()
                .unwrap();
            stop_uninserted_running_vm(Some(vm_id), rv2);
            std::thread::sleep(Duration::from_millis(50));
            assert_eq!(unsafe { libc::kill(desc2_pid, 0) }, -1);
            assert_eq!(
                std::io::Error::last_os_error().raw_os_error(),
                Some(libc::ESRCH),
                "descendant process must not survive stop_uninserted_running_vm"
            );
        });
    }

    #[cfg(unix)]
    #[test]
    fn stop_running_vms_for_quit_gives_late_vm_sigterm_grace_even_after_first_vm_escalates() {
        use std::fs;
        use std::os::unix::process::CommandExt;
        use std::time::Duration;

        let root_dir = std::env::temp_dir().join(format!("ns-loop2-grace-{}", std::process::id()));
        let _ = fs::remove_dir_all(&root_dir);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root_dir.clone());
        let library = root_dir.join("VMs");
        let vm_a = "vm-a.sheepvm";
        let vm_b = "vm-b.sheepvm";
        fs::create_dir_all(library.join(vm_a)).unwrap();
        fs::create_dir_all(library.join(vm_b)).unwrap();
        fs::write(library.join("vms.json"), b"[]").unwrap();

        let term_marker = root_dir.join("vm-b-got-sigterm");
        let ready_b = root_dir.join("vm-b-ready");

        vm::test_with_library_root(&library, || {
            let state = Arc::new(test_app_state());
            let mut cmd_a = std::process::Command::new("/bin/sh");
            cmd_a
                .args(["-c", "trap '' TERM; sleep 30"])
                .process_group(0);
            let child_a = cmd_a.spawn().unwrap();
            let lease_a = vm::lock_storage(vm_a).unwrap();
            state.running.lock().unwrap().insert(
                vm_a.to_string(),
                RunningVm {
                    child: child_a,
                    startup_sound: None,
                    console_transport: crate::vm::ConsoleTransport::Sdl3,
                    launched_at_ms: 0,
                    run_id: Arc::new(AtomicU64::new(1)),
                    rpc: None,
                    rpc_borrowed: false,
                    managed_by_sheep: false,
                    rom_selection: None,
                    _companion: None,
                    os93_companion: None,
                    unclassic_disk_attached: false,
                    guest_services: None,
                    _storage_lock: lease_a,
                    env_vars: None,
                    resolved_machine_type: None,
            resolved_machine_capability: None,
                    guest_vm_runtime_status: Arc::new(Mutex::new(GuestVmRuntimeStatus::default())),
                    launch_queue: Arc::new(Mutex::new(LaunchQueueState::default())),
                    shutdown_watch: Arc::new(Mutex::new(
                        crate::shutdown_watch::ShutdownWatch::default(),
                    )),
                    thumbnail_stop: ThumbnailStopSignal::new(),
                    reader_thread: None,
                    event_thread: None,
                    thumbnail_thread: None,
                    printer_watcher: None,
                    pending_restore_swap_guard: None,
                log_path: None,
                },
            );

            let guard_b = LaunchReservationGuard::acquire(&state, vm_b).unwrap();
            std::thread::scope(|scope| {
                let s = Arc::clone(&state);
                let marker = term_marker.clone();
                let ready = ready_b.clone();
                let late_b = scope.spawn(move || {
                    let _g = guard_b;
                    // Sleep past VM A's 120ms SIGTERM deadline so VM A has already escalated to SIGKILL.
                    std::thread::sleep(Duration::from_millis(160));
                    let script = format!(
                        "trap 'touch \"{}\"; exit 0' TERM; touch \"{}\"; while :; do sleep 0.05; done",
                        marker.display(),
                        ready.display()
                    );
                    let mut cmd_b = std::process::Command::new("/bin/sh");
                    cmd_b.args(["-c", &script]).process_group(0);
                    let child_b = cmd_b.spawn().unwrap();
                    let deadline = std::time::Instant::now() + Duration::from_secs(3);
                    while !ready.exists() && std::time::Instant::now() < deadline {
                        std::thread::sleep(Duration::from_millis(10));
                    }
                    let lease_b = vm::lock_storage(vm_b).unwrap();
                    s.running.lock().unwrap().insert(
                        vm_b.to_string(),
                        RunningVm {
                            child: child_b,
                            startup_sound: None,
                            console_transport: crate::vm::ConsoleTransport::Sdl3,
                            launched_at_ms: 0,
                            run_id: Arc::new(AtomicU64::new(2)),
                            rpc: None,
                            rpc_borrowed: false,
                            managed_by_sheep: false,
                            rom_selection: None,
                            _companion: None,
                            os93_companion: None,
                            unclassic_disk_attached: false,
                            guest_services: None,
                            _storage_lock: lease_b,
                            env_vars: None,
                            resolved_machine_type: None,
            resolved_machine_capability: None,
                            guest_vm_runtime_status: Arc::new(Mutex::new(GuestVmRuntimeStatus::default())),
                            launch_queue: Arc::new(Mutex::new(LaunchQueueState::default())),
                            shutdown_watch: Arc::new(Mutex::new(crate::shutdown_watch::ShutdownWatch::default())),
                            thumbnail_stop: ThumbnailStopSignal::new(),
                            reader_thread: None,
                            event_thread: None,
                            thumbnail_thread: None,
                            printer_watcher: None,
                            pending_restore_swap_guard: None,
                log_path: None,
                        },
                    );
                });
                assert!(stop_running_vms_for_quit(&state, Duration::from_millis(120)).is_ok());
                late_b.join().unwrap();
            });
            assert!(
                term_marker.exists(),
                "late-inserted VM B must receive SIGTERM before any SIGKILL escalation"
            );
            assert!(state.running.lock().unwrap().is_empty());
        });
    }

    #[test]
    fn app_quitting_gates_launches_and_rejects_unconfirmed_mid_dialog_vm() {
        let state = test_app_state();

        // While idle, try_begin_app_quit_if_idle latches app_quitting and blocks new launches.
        assert!(try_begin_app_quit_if_idle(&state).is_ok());
        assert!(state.app_quitting.load(Ordering::Acquire));
        let err = LaunchReservationGuard::acquire(&state, "mac-new")
            .err()
            .expect("launch during app_quitting must fail");
        assert!(err.contains("quitting"), "{err}");

        // Resetting app_quitting allows launches again.
        state.app_quitting.store(false, Ordering::Release);
        let guard = LaunchReservationGuard::acquire(&state, "mac-a").unwrap();
        assert_eq!(
            try_begin_app_quit_if_idle(&state).unwrap_err(),
            vec!["mac-a".to_string()]
        );
        assert!(!state.app_quitting.load(Ordering::Acquire));

        // Confirmed with empty list must refuse when mac-a is active.
        assert!(try_begin_app_quit_confirmed(&state, &[]).is_err());
        assert!(!state.app_quitting.load(Ordering::Acquire));

        // Confirmed only for mac-b must refuse when mac-a is also active.
        assert!(try_begin_app_quit_confirmed(&state, &["mac-b".to_string()]).is_err());
        assert!(!state.app_quitting.load(Ordering::Acquire));

        // Confirmed for mac-a succeeds and sets app_quitting = true.
        assert!(try_begin_app_quit_confirmed(&state, &["mac-a".to_string()]).is_ok());
        assert!(state.app_quitting.load(Ordering::Acquire));
        drop(guard);
    }

    #[cfg(unix)]
    #[test]
    fn with_borrowed_rpc_resets_rpc_borrowed_on_panic_unwind() {
        use std::fs;
        use std::os::unix::net::UnixListener;

        let root_dir = std::env::temp_dir().join(format!("ns-rpc-unwind-{}", std::process::id()));
        let _ = fs::remove_dir_all(&root_dir);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root_dir.clone());
        let library = root_dir.join("VMs");
        let vm_id = "rpc-unwind.sheepvm";
        let vm_dir = library.join(vm_id);
        fs::create_dir_all(&vm_dir).unwrap();
        fs::write(library.join("vms.json"), b"[]").unwrap();

        let socket_path = root_dir.join("rpc.sock");
        let listener = UnixListener::bind(&socket_path).unwrap();
        fs::write(
            vm_dir.join("rpc_socket"),
            socket_path.to_string_lossy().as_bytes(),
        )
        .unwrap();

        vm::test_with_library_root(&library, || {
            let state = test_app_state();
            let child = std::process::Command::new("/bin/sh")
                .args(["-c", "exit 0"])
                .spawn()
                .unwrap();
            let lease = vm::lock_storage(vm_id).unwrap();
            state.running.lock().unwrap().insert(
                vm_id.to_string(),
                RunningVm {
                    child,
                    startup_sound: None,
                    console_transport: crate::vm::ConsoleTransport::Sdl3,
                    launched_at_ms: 0,
                    run_id: Arc::new(AtomicU64::new(1)),
                    rpc: None,
                    rpc_borrowed: false,
                    managed_by_sheep: false,
                    rom_selection: None,
                    _companion: None,
                    os93_companion: None,
                    unclassic_disk_attached: false,
                    guest_services: None,
                    _storage_lock: lease,
                    env_vars: None,
                    resolved_machine_type: None,
            resolved_machine_capability: None,
                    guest_vm_runtime_status: Arc::new(Mutex::new(GuestVmRuntimeStatus::default())),
                    launch_queue: Arc::new(Mutex::new(LaunchQueueState::default())),
                    shutdown_watch: Arc::new(Mutex::new(
                        crate::shutdown_watch::ShutdownWatch::default(),
                    )),
                    thumbnail_stop: ThumbnailStopSignal::new(),
                    reader_thread: None,
                    event_thread: None,
                    thumbnail_thread: None,
                    printer_watcher: None,
                    pending_restore_swap_guard: None,
                log_path: None,
                },
            );
            let _accept = std::thread::spawn(move || listener.accept());
            let panicked = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
                let _ = with_borrowed_rpc(&state, vm_id, |_client| -> Result<(), String> {
                    panic!("simulated RPC closure panic");
                });
            }));
            assert!(panicked.is_err());

            let mut rv = state.running.lock().unwrap().remove(vm_id).unwrap();
            assert!(
                !rv.rpc_borrowed,
                "rpc_borrowed must be cleared on panic unwind"
            );
            assert!(
                rv.rpc.is_none(),
                "client from panicked RPC call must be dropped"
            );
            let _ = rv.child.wait();
        });
    }

    #[cfg(unix)]
    #[test]
    fn test_eject_runtime_optical_releases_running_lock_during_io() {
        use std::fs;
        use std::io::{Read, Write};
        use std::os::unix::net::UnixListener;

        let root_dir = std::env::temp_dir().join(format!("ns-optical-lock-{}", std::process::id()));
        let socket_path =
            std::path::PathBuf::from(format!("/tmp/ns-opt-lock-{}.sock", std::process::id()));
        let _ = fs::remove_dir_all(&root_dir);
        let _ = fs::remove_file(&socket_path);
        struct Cleanup(std::path::PathBuf, std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = fs::remove_dir_all(&self.0);
                let _ = fs::remove_file(&self.1);
            }
        }
        let _cleanup = Cleanup(root_dir.clone(), socket_path.clone());

        let library = root_dir.join("VMs");
        let vm_id = "optical-lock-test.sheepvm";
        let vm_dir = library.join(vm_id);
        fs::create_dir_all(&vm_dir).expect("vm dir");
        let profile = super::main_tests::profile_from_json(serde_json::json!({
            "id": vm_id,
            "name": "Optical Lock Test",
            "machine_target": "newworld",
            "installed_partition": 9,
            "active_boot_partition": 9,
            "runtime_optical_media": "/tmp/fake-disc.iso",
        }));
        fs::write(
            library.join("vms.json"),
            serde_json::to_vec(&vec![profile]).unwrap(),
        )
        .unwrap();

        let listener = UnixListener::bind(&socket_path).expect("bind rpc socket");
        fs::write(
            vm_dir.join("rpc_socket"),
            socket_path.to_string_lossy().as_bytes(),
        )
        .expect("write rpc_socket");

        vm::test_with_library_root(&library, || {
            let state = Arc::new(test_app_state());
            let child = std::process::Command::new("/bin/sh")
                .args(["-c", "exit 0"])
                .spawn()
                .expect("dummy child");
            let lease = vm::lock_storage(vm_id).expect("storage lock");
            state.running.lock().unwrap().insert(
                vm_id.to_string(),
                RunningVm {
                    child,
                    startup_sound: None,
                    console_transport: crate::vm::ConsoleTransport::Sdl3,
                    launched_at_ms: 0,
                    run_id: Arc::new(AtomicU64::new(1)),
                    rpc: None,
                    rpc_borrowed: false,
                    managed_by_sheep: false,
                    rom_selection: None,
                    _companion: None,
                    os93_companion: None,
                    unclassic_disk_attached: false,
                    guest_services: None,
                    _storage_lock: lease,
                    env_vars: None,
                    resolved_machine_type: None,
            resolved_machine_capability: None,
                    guest_vm_runtime_status: Arc::new(Mutex::new(GuestVmRuntimeStatus::default())),
                    launch_queue: Arc::new(Mutex::new(LaunchQueueState::default())),
                    shutdown_watch: Arc::new(Mutex::new(
                        crate::shutdown_watch::ShutdownWatch::default(),
                    )),
                    thumbnail_stop: ThumbnailStopSignal::new(),
                    reader_thread: None,
                    event_thread: None,
                    thumbnail_thread: None,
                    printer_watcher: None,
                    pending_restore_swap_guard: None,
                log_path: None,
                },
            );

            let state_srv = Arc::clone(&state);
            let payload = br#"{"ok":true}"#;
            let server = std::thread::spawn(move || {
                let (mut stream, _) = listener.accept().expect("accept");
                let mut req = [0u8; 12];
                stream.read_exact(&mut req).expect("read eject frame");
                let method = i32::from_be_bytes(req[4..8].try_into().unwrap());
                assert_eq!(method, rpc_client::METHOD_OPTICAL_EJECT);

                // While the optical RPC is blocked awaiting reply, state.running must NOT be locked.
                let lock_free = state_srv.running.try_lock().is_ok();

                for word in [-3003i32, -2004i32, payload.len() as i32] {
                    stream.write_all(&word.to_be_bytes()).expect("write header");
                }
                stream.write_all(payload).expect("write payload");
                stream
                    .write_all(&(-3002i32).to_be_bytes())
                    .expect("write ack");
                lock_free
            });

            let updated =
                eject_runtime_optical_for_state(vm_id, Some("/tmp/fake-disc.iso"), Some(1), &state)
                    .expect("eject optical");
            let lock_free_during_io = server.join().expect("server join");
            assert!(
                lock_free_during_io,
                "state.running.lock() must not be held during eject_runtime_optical RPC"
            );
            assert!(updated.runtime_optical_media.is_none());

            let mut running = state.running.lock().unwrap();
            let rv = running.get_mut(vm_id).unwrap();
            assert!(!rv.rpc_borrowed);
            assert!(rv.rpc.is_some());
            rv.unclassic_disk_attached = true;
            drop(running);

            let busy_err = insert_runtime_optical_for_state(vm_id, "/tmp/other.iso", &state)
                .expect_err("unclassic slot busy must refuse");
            assert_eq!(busy_err, UNCLASSIC_OPTICAL_SLOT_BUSY);
            assert!(state.running.try_lock().is_ok());

            let mut rv = state.running.lock().unwrap().remove(vm_id).unwrap();
            let _ = rv.child.wait();
        });
    }

    #[cfg(unix)]
    #[test]
    fn test_window_control_and_menu_focus_release_running_lock_during_io() {
        use std::fs;
        use std::io::{Read, Write};
        use std::os::unix::net::UnixListener;

        let root_dir = std::env::temp_dir().join(format!("ns-window-lock-{}", std::process::id()));
        let socket_path =
            std::path::PathBuf::from(format!("/tmp/ns-win-lock-{}.sock", std::process::id()));
        let _ = fs::remove_dir_all(&root_dir);
        let _ = fs::remove_file(&socket_path);
        struct Cleanup(std::path::PathBuf, std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = fs::remove_dir_all(&self.0);
                let _ = fs::remove_file(&self.1);
            }
        }
        let _cleanup = Cleanup(root_dir.clone(), socket_path.clone());

        let library = root_dir.join("VMs");
        let vm_id = "window-lock-test.sheepvm";
        let vm_dir = library.join(vm_id);
        fs::create_dir_all(&vm_dir).expect("vm dir");
        fs::write(library.join("vms.json"), b"[]").unwrap();

        let listener = UnixListener::bind(&socket_path).expect("bind rpc socket");
        fs::write(
            vm_dir.join("rpc_socket"),
            socket_path.to_string_lossy().as_bytes(),
        )
        .expect("write rpc_socket");

        vm::test_with_library_root(&library, || {
            let state = Arc::new(test_app_state());
            let child = std::process::Command::new("/bin/sh")
                .args(["-c", "exit 0"])
                .spawn()
                .expect("dummy child");
            let expected_pid = child.id();
            let lease = vm::lock_storage(vm_id).expect("storage lock");
            state.running.lock().unwrap().insert(
                vm_id.to_string(),
                RunningVm {
                    child,
                    startup_sound: None,
                    console_transport: crate::vm::ConsoleTransport::Sdl3,
                    launched_at_ms: 0,
                    run_id: Arc::new(AtomicU64::new(1)),
                    rpc: None,
                    rpc_borrowed: false,
                    managed_by_sheep: false,
                    rom_selection: None,
                    _companion: None,
                    os93_companion: None,
                    unclassic_disk_attached: false,
                    guest_services: None,
                    _storage_lock: lease,
                    env_vars: None,
                    resolved_machine_type: None,
            resolved_machine_capability: None,
                    guest_vm_runtime_status: Arc::new(Mutex::new(GuestVmRuntimeStatus::default())),
                    launch_queue: Arc::new(Mutex::new(LaunchQueueState::default())),
                    shutdown_watch: Arc::new(Mutex::new(
                        crate::shutdown_watch::ShutdownWatch::default(),
                    )),
                    thumbnail_stop: ThumbnailStopSignal::new(),
                    reader_thread: None,
                    event_thread: None,
                    thumbnail_thread: None,
                    printer_watcher: None,
                    pending_restore_swap_guard: None,
                log_path: None,
                },
            );

            let state_srv = Arc::clone(&state);
            let server = std::thread::spawn(move || {
                let (mut stream, _) = listener.accept().expect("accept");
                let read_raise = |stream: &mut std::os::unix::net::UnixStream, expected: &[u8]| {
                    let mut hdr = [0u8; 16];
                    stream.read_exact(&mut hdr).expect("read raise hdr");
                    let words: Vec<i32> = hdr
                        .chunks_exact(4)
                        .map(|w| i32::from_be_bytes(w.try_into().unwrap()))
                        .collect();
                    assert_eq!(words[..3], [-3000, rpc_client::METHOD_RAISE_WINDOW, -2004]);
                    let len = words[3] as usize;
                    let mut body = vec![0u8; len];
                    stream.read_exact(&mut body).expect("read raise body");
                    assert_eq!(body, expected);
                    let mut tail = [0u8; 4];
                    stream.read_exact(&mut tail).expect("read raise end");
                    assert_eq!(i32::from_be_bytes(tail), -3001);
                    let lock_free = state_srv.running.try_lock().is_ok();
                    stream
                        .write_all(&(-3002i32).to_be_bytes())
                        .expect("write ack");
                    lock_free
                };

                let raise_free = read_raise(&mut stream, b"tok");

                let mut hide_req = [0u8; 20];
                stream.read_exact(&mut hide_req).expect("read hide frame");
                let hide_words: Vec<i32> = hide_req
                    .chunks_exact(4)
                    .map(|w| i32::from_be_bytes(w.try_into().unwrap()))
                    .collect();
                assert_eq!(
                    hide_words,
                    [-3000, rpc_client::METHOD_WINDOW_VISIBLE, -2002, 0, -3001]
                );
                let hide_free = state_srv.running.try_lock().is_ok();
                stream
                    .write_all(&(-3002i32).to_be_bytes())
                    .expect("write hide ack");

                let focus_free = read_raise(&mut stream, b"");
                (raise_free, hide_free, focus_free)
            });

            let raised_pid = raise_vm_window_for_state(vm_id, Some("tok"), &state).expect("raise");
            assert_eq!(raised_pid, expected_pid);
            hide_vm_window_for_state(vm_id, &state).expect("hide");
            let menu_pid = focus_running_vm_pid_for_menu(vm_id, &state);
            assert_eq!(menu_pid, Some(expected_pid));

            let (raise_free, hide_free, focus_free) = server.join().expect("server join");
            assert!(
                raise_free,
                "state.running.lock() held during raise_vm_window"
            );
            assert!(hide_free, "state.running.lock() held during hide_vm_window");
            assert!(
                focus_free,
                "state.running.lock() held during window.focus menu RPC"
            );

            let mut rv = state.running.lock().unwrap().remove(vm_id).unwrap();
            assert!(!rv.rpc_borrowed);
            assert!(rv.rpc.is_some());
            let _ = rv.child.wait();
        });
    }

    #[test]
    fn test_stopped_vm_op_guard_excludes_launch_without_locking_running_or_blocking_quit() {
        let state = test_app_state();

        let op_guard = StoppedVmOpGuard::acquire(&state, "mac-a", "running", "launching", "busy")
            .expect("stopped op guard should acquire when idle");

        // state.running must remain completely unlocked while the stopped op runs.
        assert!(
            state.running.try_lock().is_ok(),
            "StoppedVmOpGuard must not hold state.running.lock()"
        );

        // Concurrent launch or restore on the same VM must be refused.
        let launch_err = LaunchReservationGuard::acquire(&state, "mac-a")
            .err()
            .expect("launch during stopped disk op must be refused");
        assert!(launch_err.contains("disk operation"), "{launch_err}");

        // Concurrent stopped op on the same VM must be refused.
        let overlap_err =
            StoppedVmOpGuard::acquire(&state, "mac-a", "running", "launching", "busy")
                .err()
                .expect("overlapping stopped disk op on same VM must be refused");
        assert_eq!(overlap_err, "busy");

        // Unrelated VMs can launch concurrently.
        let other_launch = LaunchReservationGuard::acquire(&state, "mac-b")
            .expect("launch on distinct VM must not be blocked");
        drop(other_launch);

        // Stopped disk operations must NOT trigger Cmd+Q running-VM quit prompts or block idle quit.
        assert!(active_running_vm_ids_for_quit(&state).is_empty());
        assert!(try_begin_app_quit_if_idle(&state).is_ok());
        state.app_quitting.store(false, Ordering::Release);

        drop(op_guard);

        // Once the stopped op completes, launch reservation succeeds and blocks stopped ops.
        let launch_guard = LaunchReservationGuard::acquire(&state, "mac-a")
            .expect("launch after stopped op drop should succeed");
        let stopped_during_launch =
            StoppedVmOpGuard::acquire(&state, "mac-a", "running", "launching", "busy")
                .err()
                .expect("stopped op during launch must be refused");
        assert_eq!(stopped_during_launch, "launching");
        assert!(state
            .ensure_vm_idle("mac-a", "running", "launching")
            .is_err());
        drop(launch_guard);
    }

    #[test]
    fn test_stopped_vm_disk_ops_release_running_lock_and_exclude_launch() {
        let root = std::env::temp_dir().join(format!("ns-stopped-ops-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = std::fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root.clone());

        let vm_id = "stopped-op.sheepvm";
        let vm_dir = root.join(vm_id);
        std::fs::create_dir_all(&vm_dir).unwrap();
        let profile = super::main_tests::profile_from_json(serde_json::json!({
            "id": vm_id,
            "name": "Stopped Op",
            "machine_target": "newworld",
        }));
        std::fs::write(
            root.join("vms.json"),
            serde_json::to_vec(&vec![profile]).unwrap(),
        )
        .unwrap();

        vm::test_with_library_root(&root, || {
            let state = test_app_state();

            with_stopped_vm_op(&state, vm_id, "running", "launching", "busy", |_| {
                assert!(
                    state.running.try_lock().is_ok(),
                    "state.running must remain unlocked during stopped-VM disk op"
                );
                assert!(LaunchReservationGuard::acquire(&state, vm_id).is_err());
                let other = LaunchReservationGuard::acquire(&state, "other.sheepvm")
                    .expect("distinct VM launch must succeed");
                drop(other);
                Ok(())
            })
            .unwrap();

            let (client, _) = state.mcp.clients.pair_client("Client").unwrap();
            state.mcp.clients.record_decision(
                &client.client_id, vm_id, crate::mcp::McpCapability::ObserveUi,
                crate::mcp::ConsentDecision::AllowAlways,
            ).unwrap();

            // Launch in-flight blocks both restore_vm_backup_for_state and delete_vm_for_state.
            let launch_guard = LaunchReservationGuard::acquire(&state, vm_id).unwrap();
            assert!(restore_vm_backup_for_state(vm_id, "b1", &state)
                .unwrap_err()
                .contains("startup"));
            assert!(delete_vm_for_state(vm_id, &state)
                .unwrap_err()
                .contains("startup"));
            drop(launch_guard);

            assert!(state.mcp.clients.list_clients()[0].grants.contains_key(vm_id));
            // delete_vm_for_state deletes the stopped profile cleanly without holding running.
            delete_vm_for_state(vm_id, &state).expect("delete stopped profile");
            assert!(!state.mcp.clients.list_clients()[0].grants.contains_key(vm_id));
            assert!(state.running.try_lock().is_ok());
            assert!(vm::get_profile(vm_id).is_err());
        });
    }

    #[test]
    fn test_writable_converge_claim_deduplicates_and_releases_on_drop() {
        let state = test_app_state();
        let candidates = vec![("mac-a".to_string(), 7), ("mac-b".to_string(), 3)];

        let first = claim_pending_volume_convergences(&candidates, &state);
        assert_eq!(first.len(), 2);

        // Concurrent 2-second polls must not spawn duplicate RPC tasks while guards are alive.
        assert!(claim_pending_volume_convergences(&candidates, &state).is_empty());

        // Panic/unwind while holding a guard must release the slot cleanly via Drop.
        let mut iter = first.into_iter();
        let (_, _, guard_a) = iter.next().unwrap();
        let (_, _, guard_b) = iter.next().unwrap();
        let _ = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
            let _held = guard_a;
            panic!("simulated probe failure");
        }));

        // mac-a is re-claimable once its guard dropped; mac-b remains deduplicated until dropped.
        let second = claim_pending_volume_convergences(&candidates, &state);
        assert_eq!(second.len(), 1);
        assert_eq!(second[0].0, "mac-a");
        drop(second);
        drop(guard_b);

        // Marking (mac-a, 7) converged skips it while leaving a newer run_id=8 eligible.
        state
            .writable_converged
            .lock()
            .unwrap()
            .insert("mac-a".to_string(), 7);
        let third = claim_pending_volume_convergences(
            &[("mac-a".to_string(), 7), ("mac-a".to_string(), 8)],
            &state,
        );
        assert_eq!(third.len(), 1);
        assert_eq!(third[0].1, 8);
    }

    #[test]
    fn test_create_exchange_disk_for_state_respects_stopped_vm_guard() {
        let root = std::env::temp_dir().join(format!("ns-exchange-op-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = std::fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root.clone());

        let vm_id = "exchange-op.sheepvm";
        let vm_dir = root.join(vm_id);
        std::fs::create_dir_all(&vm_dir).unwrap();
        let profile = super::main_tests::profile_from_json(serde_json::json!({
            "id": vm_id,
            "name": "Exchange Op",
            "machine_target": "newworld",
            "storage_topology": crate::vm::NEWWORLD_STORAGE_NATIVE_SEPARATE_V1,
        }));
        std::fs::write(
            root.join("vms.json"),
            serde_json::to_vec(&vec![profile]).unwrap(),
        )
        .unwrap();

        vm::test_with_library_root(&root, || {
            let state = test_app_state();

            let launch_guard = LaunchReservationGuard::acquire(&state, vm_id).unwrap();
            let err = create_exchange_disk_for_state(vm_id, &state).unwrap_err();
            assert!(err.contains("startup"), "unexpected error: {err}");
            assert!(state.running.try_lock().is_ok());
            drop(launch_guard);

            let op_guard = StoppedVmOpGuard::acquire(&state, vm_id, "r", "l", "other").unwrap();
            let busy_err = create_exchange_disk_for_state(vm_id, &state).unwrap_err();
            assert!(
                busy_err.contains("current disk operation"),
                "unexpected error: {busy_err}"
            );
            drop(op_guard);

            let topology_err = create_exchange_disk_for_state(vm_id, &state).unwrap_err();
            assert!(
                topology_err.contains("Exchange Disk"),
                "expected inner create_managed_exchange_disk result, got: {topology_err}"
            );
            assert!(state.running.try_lock().is_ok());
        });
    }

    #[test]
    fn test_sheepstation_graphics_env_defaults_accel_on_and_allows_dev_override() {
        let mut vars = std::collections::HashMap::from([
            ("NS_JIT_VERIFY".to_string(), "1".to_string()),
            (
                SHEEPSTATION_DISPLAY_ACCEL_ENV.to_string(),
                "off".to_string(),
            ),
            (ATI_PM4_TRACE_ENV.to_string(), "1".to_string()),
        ]);

        // Without developer_tools, NS_SHEEPSTATION_DISPLAY=1 and ACCEL=on are enforced
        // regardless of caller override ("off", "0", "probe").
        for caller_override in ["off", "0", "probe"] {
            vars.insert(
                SHEEPSTATION_DISPLAY_ACCEL_ENV.to_string(),
                caller_override.to_string(),
            );
            apply_newworld_graphics_env(crate::vm::GraphicsAdapter::Sheepstation, false, &mut vars)
                .unwrap();
            assert_eq!(
                vars.get(SHEEPSTATION_DISPLAY_ENV).map(String::as_str),
                Some("1")
            );
            assert_eq!(
                vars.get(SHEEPSTATION_DISPLAY_ACCEL_ENV).map(String::as_str),
                Some("on")
            );
        }
        assert!(!vars.contains_key(ATI_PM4_TRACE_ENV));
        for key in ATI_GRAPHICS_ENV {
            assert_eq!(vars.get(*key).map(String::as_str), Some("0"));
        }
        assert_eq!(vars.get("NS_JIT_VERIFY").map(String::as_str), Some("1"));

        // With developer_tools=true and no override, ACCEL defaults to "on".
        vars.remove(SHEEPSTATION_DISPLAY_ACCEL_ENV);
        apply_newworld_graphics_env(crate::vm::GraphicsAdapter::Sheepstation, true, &mut vars)
            .unwrap();
        assert_eq!(
            vars.get(SHEEPSTATION_DISPLAY_ACCEL_ENV).map(String::as_str),
            Some("on")
        );

        // With developer_tools=true, explicit ACCEL aliases normalize cleanly.
        for on_val in ["1", "true", "on", "yes", "unknown"] {
            vars.insert(
                SHEEPSTATION_DISPLAY_ACCEL_ENV.to_string(),
                on_val.to_string(),
            );
            apply_newworld_graphics_env(crate::vm::GraphicsAdapter::Sheepstation, true, &mut vars)
                .unwrap();
            assert_eq!(
                vars.get(SHEEPSTATION_DISPLAY_ENV).map(String::as_str),
                Some("1")
            );
            assert_eq!(
                vars.get(SHEEPSTATION_DISPLAY_ACCEL_ENV).map(String::as_str),
                Some("on")
            );
        }

        vars.insert(
            SHEEPSTATION_DISPLAY_ACCEL_ENV.to_string(),
            "probe".to_string(),
        );
        apply_newworld_graphics_env(crate::vm::GraphicsAdapter::Sheepstation, true, &mut vars)
            .unwrap();
        assert_eq!(
            vars.get(SHEEPSTATION_DISPLAY_ACCEL_ENV).map(String::as_str),
            Some("probe")
        );

        for off_val in ["off", "0"] {
            vars.insert(
                SHEEPSTATION_DISPLAY_ACCEL_ENV.to_string(),
                off_val.to_string(),
            );
            apply_newworld_graphics_env(crate::vm::GraphicsAdapter::Sheepstation, true, &mut vars)
                .unwrap();
            assert_eq!(
                vars.get(SHEEPSTATION_DISPLAY_ACCEL_ENV).map(String::as_str),
                Some("off")
            );
        }

        // Switching to Default or Rage128 scrubs both NS_SHEEPSTATION_DISPLAY and ACCEL.
        for other in [
            crate::vm::GraphicsAdapter::Default,
            crate::vm::GraphicsAdapter::Rage128,
        ] {
            vars.insert(SHEEPSTATION_DISPLAY_ENV.to_string(), "1".to_string());
            vars.insert(SHEEPSTATION_DISPLAY_ACCEL_ENV.to_string(), "1".to_string());
            apply_newworld_graphics_env(other, true, &mut vars).unwrap();
            assert!(!vars.contains_key(SHEEPSTATION_DISPLAY_ENV));
            assert!(!vars.contains_key(SHEEPSTATION_DISPLAY_ACCEL_ENV));
        }
    }

    #[test]
    fn test_graphics_adapter_atomic_save_remember_legacy_toggle_repair_and_suspended_block() {
        let root = std::env::temp_dir().join(format!("ns-gfx-adapter-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = std::fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root.clone());

        let vm_id = "gfx-mac.sheepvm";
        let vm_dir = root.join(vm_id);
        std::fs::create_dir_all(&vm_dir).unwrap();
        std::fs::write(
            vm_dir.join("prefs"),
            "machine newworld\nscreen win/1280/800\ndynamic_resize true\n",
        )
        .unwrap();
        let profile = super::main_tests::profile_from_json(serde_json::json!({
            "id": vm_id,
            "name": "Graphics Mac",
            "machine_target": "newworld",
            "screen": "win/1280/800",
            "ati_graphics": false,
            "r100_graphics": false,
            "graphics_policy_version": 1,
        }));
        std::fs::write(
            root.join("vms.json"),
            serde_json::to_vec(&vec![profile]).unwrap(),
        )
        .unwrap();

        vm::test_with_library_root(&root, || {
            let state = test_app_state();

            // Atomic stopped-only save + Remember via apply_graphics_adapter.
            apply_graphics_adapter(vm_id, "sheepstation", Some(true), &state).unwrap();
            let saved = vm::get_profile(vm_id).unwrap();
            assert_eq!(
                vm::resolve_graphics_adapter(&saved).unwrap(),
                vm::GraphicsAdapter::Sheepstation
            );
            assert_eq!(saved.graphics_adapter.as_deref(), Some("sheepstation"));
            assert!(!saved.ati_graphics);
            assert!(!saved.r100_graphics);
            assert_eq!(saved.graphics_policy_version, 1);
            assert!(saved.graphics_choice_remembered);
            assert_eq!(saved.screen, "win/1280/800");

            // Change SheepStation Display geometry, then toggle legacy `ati_graphics`:
            // clears `"sheepstation"` and switches cleanly to Rage 128, then back to Default.
            update_vm_setting_for_state(vm_id, "screen", "win/1024/768", &state).unwrap();
            update_vm_setting_for_state(vm_id, "ati_graphics", "true", &state).unwrap();
            let after_ati = vm::get_profile(vm_id).unwrap();
            assert_eq!(after_ati.graphics_adapter, None);
            assert!(after_ati.ati_graphics);
            assert!(!after_ati.r100_graphics);
            assert_eq!(
                vm::resolve_graphics_adapter(&after_ati).unwrap(),
                vm::GraphicsAdapter::Rage128
            );

            // Returning to Default restores Default's remembered 1280x800 geometry;
            // returning to SheepStation restores SheepStation's remembered 1024x768 geometry.
            set_graphics_adapter_stopped(vm_id, "default", None).unwrap();
            assert_eq!(vm::get_profile(vm_id).unwrap().screen, "win/1280/800");
            assert_eq!(
                prefs::load_prefs(&vm_dir.join("prefs"))
                    .unwrap()
                    .get("screen"),
                Some("win/1280/800")
            );
            let returned_ss = set_graphics_adapter_stopped(vm_id, "sheepstation", None).unwrap();
            assert_eq!(returned_ss.screen, "win/1024/768");
            assert_eq!(
                prefs::load_prefs(&vm_dir.join("prefs"))
                    .unwrap()
                    .get("screen"),
                Some("win/1024/768")
            );

            // Live confirmed display resize updates both `vm_dir/prefs` and `vms.json`
            // (preserving `win/` vs `dga/` prefix), survives `sync_profile_from_prefs`,
            // and round-trips across adapter switches and return.
            let recorded = vm::record_confirmed_adapter_geometry(vm_id, 1440, 900).unwrap();
            assert_eq!(recorded, "win/1440/900");
            assert_eq!(
                prefs::load_prefs(&vm_dir.join("prefs"))
                    .unwrap()
                    .get("screen"),
                Some("win/1440/900")
            );
            vm::sync_profile_from_prefs(vm_id).unwrap();
            assert_eq!(vm::get_profile(vm_id).unwrap().screen, "win/1440/900");

            // Also verify `dga/` fullscreen prefix preservation across confirmed resize + switch + return.
            let mut pf = prefs::load_prefs(&vm_dir.join("prefs")).unwrap();
            pf.set("screen", "dga/1440/900");
            prefs::save_prefs(&vm_dir.join("prefs"), &pf).unwrap();
            let dga_recorded = vm::record_confirmed_adapter_geometry(vm_id, 1366, 768).unwrap();
            assert_eq!(dga_recorded, "dga/1366/768");
            assert_eq!(
                prefs::load_prefs(&vm_dir.join("prefs"))
                    .unwrap()
                    .get("screen"),
                Some("dga/1366/768")
            );

            set_graphics_adapter_stopped(vm_id, "rage128", None).unwrap();
            set_graphics_adapter_stopped(vm_id, "default", None).unwrap();
            assert_eq!(vm::get_profile(vm_id).unwrap().screen, "win/1280/800");
            assert_eq!(
                prefs::load_prefs(&vm_dir.join("prefs"))
                    .unwrap()
                    .get("screen"),
                Some("win/1280/800")
            );
            let roundtripped_ss =
                set_graphics_adapter_stopped(vm_id, "sheepstation", None).unwrap();
            assert_eq!(roundtripped_ss.screen, "dga/1366/768");
            assert_eq!(
                prefs::load_prefs(&vm_dir.join("prefs"))
                    .unwrap()
                    .get("screen"),
                Some("dga/1366/768")
            );

            // Inherited parent-shell SheepStation Display env vars are explicitly removed on child Command.
            let mut spawn_cmd = Command::new("true");
            set_child_session_env(&mut spawn_cmd, None);
            let removed: Vec<_> = spawn_cmd
                .get_envs()
                .filter_map(|(k, v)| v.is_none().then(|| k.to_string_lossy().into_owned()))
                .collect();
            assert!(removed.iter().any(|k| k == "NS_RESTORE_SNAPSHOT"));
            assert!(removed.iter().any(|k| k == SHEEPSTATION_DISPLAY_ENV));
            assert!(removed.iter().any(|k| k == SHEEPSTATION_DISPLAY_ACCEL_ENV));

            // Repairing a conflicting downgraded record works through the same stopped setter.
            vm::update_metadata(vm_id, |mac| {
                mac.ati_graphics = true;
                mac.graphics_adapter = Some("sheepstation".to_string());
            })
            .unwrap();
            assert!(vm::resolve_graphics_adapter(&vm::get_profile(vm_id).unwrap()).is_err());
            let repaired = set_graphics_adapter_stopped(vm_id, "default", Some(false)).unwrap();
            assert_eq!(
                vm::resolve_graphics_adapter(&repaired).unwrap(),
                vm::GraphicsAdapter::Default
            );
            assert!(!repaired.graphics_choice_remembered);

            // Suspended snapshot blocks adapter changes across every entry point.
            let snaps_root = snapshots::snapshots_root(&vm_dir);
            let susp_dir = snaps_root.join("snap-1-suspended");
            std::fs::create_dir_all(&susp_dir).unwrap();
            snapshots::set_snapshot_label(
                &snaps_root,
                "snap-1-suspended",
                snapshots::SUSPENDED_SNAPSHOT_NAME,
            )
            .unwrap();

            for attempt in [
                apply_graphics_adapter(vm_id, "sheepstation", Some(true), &state),
                update_vm_setting_for_state(vm_id, "graphics_adapter", "rage128", &state),
                update_vm_setting_for_state(vm_id, "ati_graphics", "true", &state),
                set_graphics_adapter_stopped(vm_id, "sheepstation", None).map(|_| ()),
            ] {
                let err = attempt.unwrap_err();
                assert!(err.contains("suspended"), "unexpected error: {err}");
            }
            assert_eq!(
                vm::resolve_graphics_adapter(&vm::get_profile(vm_id).unwrap()).unwrap(),
                vm::GraphicsAdapter::Default
            );
        });
    }

    #[test]
    fn installer_snapshot_restores_ata1_to_its_system_target() {
        let root = std::env::temp_dir().join(format!(
            "ns-installer-snapshot-disks-{}",
            std::process::id()
        ));
        let _ = std::fs::remove_dir_all(&root);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = std::fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root.clone());
        let overlays = snapshots::restore_overlays_dir(&root);
        std::fs::create_dir_all(&overlays).unwrap();
        let system_disk = root.join("system.dsk");
        let exchange_disk = root.join("exchange.dsk");
        std::fs::write(&system_disk, b"before").unwrap();
        std::fs::write(&exchange_disk, b"exchange").unwrap();
        let disk = |role: &str, read_only| snapshots::SnapshotDisk {
            role: role.to_string(),
            path: format!("{role}.img"),
            size_bytes: 0,
            sha256: String::new(),
            read_only,
            mounted: true,
        };
        let installer_disks = [disk("atapi0", true), disk("ata1", false)];
        let profile = super::main_tests::profile_from_json(serde_json::json!({
            "storage_topology": vm::NEWWORLD_STORAGE_NATIVE_SEPARATE_V1,
            "system_disk": system_disk,
            "exchange_disk": exchange_disk,
            "disk_paths": [system_disk],
            "newworld_boot_role": vm::NEWWORLD_BOOT_INSTALLER
        }));
        let system = system_disk.to_str();
        let exchange = exchange_disk.to_str();
        assert!(verify_snapshot_installer_topology(&profile, &installer_disks).is_ok());
        let (primary, secondary) = snapshot_restore_ata_disks(&profile);
        assert_eq!((primary, secondary), (None, system));
        let overlay = overlays.join("installer-ata1.img");
        std::fs::write(&overlay, b"saved").unwrap();
        let guard = snapshots::RestoredDiskSwapGuard::apply(
            &root,
            overlays,
            "installer",
            vec![("ata1".to_string(), overlay)],
            primary,
            secondary,
            &profile.disk_paths,
            &[],
        )
        .unwrap();
        assert_eq!(std::fs::read(&system_disk).unwrap(), b"saved");
        assert_eq!(std::fs::read(&exchange_disk).unwrap(), b"exchange");
        drop(guard);
        assert_eq!(std::fs::read(&system_disk).unwrap(), b"before");

        let installed_disks = [disk("ata0", false), disk("ata1", false)];
        let mut installed = profile;
        installed.newworld_boot_role = Some(vm::NEWWORLD_BOOT_INSTALLED.to_string());
        assert_eq!(snapshot_restore_ata_disks(&installed), (system, exchange));
        assert!(verify_snapshot_installer_topology(&installed, &installed_disks).is_ok());
        assert!(verify_snapshot_installer_topology(&installed, &installer_disks).is_err());
        installed.exchange_disk = None;
        assert_eq!(snapshot_restore_ata_disks(&installed), (system, None));
        installed.newworld_boot_role = None;
        assert_eq!(snapshot_restore_ata_disks(&installed), (None, system));
        assert!(verify_snapshot_installer_topology(&installed, &installed_disks).is_err());
        assert!(verify_snapshot_installer_topology(&installed, &[disk("hd0", false)]).is_err());

        let legacy = super::main_tests::profile_from_json(serde_json::json!({
            "disk_paths": [system_disk, exchange_disk],
        }));
        assert_eq!(snapshot_restore_ata_disks(&legacy), (system, exchange));
        assert!(verify_snapshot_installer_topology(&legacy, &[disk("hd0", false)]).is_ok());
    }

    #[test]
    fn test_prelaunch_snapshot_compat_refuses_without_deleting_snapshot_or_creating_overlays() {
        let root = std::env::temp_dir().join(format!("ns-snap-gfx-refusal-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = std::fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(root.clone());

        let vm_id = "snap-mac.sheepvm";
        let vm_dir = root.join(vm_id);
        let active_disk = vm_dir.join("system.dsk");
        std::fs::create_dir_all(&vm_dir).unwrap();
        std::fs::write(&active_disk, b"live-active-disk-bytes").unwrap();
        std::fs::write(vm_dir.join("prefs"), "machine newworld\nnocdrom true\n").unwrap();

        let profile = super::main_tests::profile_from_json(serde_json::json!({
            "id": vm_id,
            "name": "Snapshot Mac",
            "machine_target": "newworld",
            "storage_topology": crate::vm::NEWWORLD_STORAGE_NATIVE_SEPARATE_V1,
            "system_disk": active_disk,
            "disk_paths": [active_disk],
            "newworld_boot_role": crate::vm::NEWWORLD_BOOT_INSTALLED,
            "ati_graphics": false,
            "r100_graphics": false,
            "graphics_policy_version": 1,
        }));
        std::fs::write(
            root.join("vms.json"),
            serde_json::to_vec(&vec![profile]).unwrap(),
        )
        .unwrap();

        let fixture_path = sheepstation_core::test_support::repo_root()
            .join("SheepShaver/tools/fixtures/formats/snapshot-manifest-v1.json");
        let base_manifest =
            snapshots::parse_manifest_json(&std::fs::read_to_string(&fixture_path).unwrap())
                .unwrap();

        let snaps_root = snapshots::snapshots_root(&vm_dir);
        let ss_snap_id = "snap-100-sheepstation";
        let ss_snap_dir = snaps_root.join(ss_snap_id);
        std::fs::create_dir_all(ss_snap_dir.join("disks")).unwrap();
        std::fs::write(ss_snap_dir.join("disks/hd0.img"), b"golden-snap-disk").unwrap();
        let mut ss_manifest = base_manifest.clone();
        ss_manifest.graphics_adapter = Some("sheepstation".to_string());
        ss_manifest.graphics_capability_version =
            Some(snapshots::SHEEPSTATION_DISPLAY_CAPABILITY_VERSION);
        std::fs::write(
            ss_snap_dir.join(snapshots::MANIFEST_FILENAME),
            serde_json::to_vec_pretty(&ss_manifest).unwrap(),
        )
        .unwrap();
        snapshots::set_snapshot_label(&snaps_root, ss_snap_id, snapshots::SUSPENDED_SNAPSHOT_NAME)
            .unwrap();

        vm::test_with_library_root(&root, || {
            // Exercise restore_vm_snapshot_impl's exact pre-overlay admission barrier on a
            // Default Mac: must refuse cross-adapter restore before prepare_restore_disk_overlays
            // and without deleting the Suspended snapshot bundle or its label.
            let err = preflight_restore_vm_snapshot(vm_id, ss_snap_id).unwrap_err();
            assert!(err.contains("Graphics adapter mismatch"), "{err}");

            assert!(!snapshots::restore_overlays_dir(&vm_dir).exists());
            assert_eq!(
                std::fs::read(&active_disk).unwrap(),
                b"live-active-disk-bytes"
            );
            assert!(ss_snap_dir.join(snapshots::MANIFEST_FILENAME).is_file());
            assert!(ss_snap_dir.join("disks/hd0.img").is_file());
            assert!(snapshots::has_suspended_snapshot(&snaps_root).unwrap());

            // Also verify legacy v1 snapshot is refused when Mac is switched (after clearing
            // Suspended label) to SheepStation Display, without deleting the legacy snapshot.
            let legacy_snap_id = "snap-200-legacy";
            let legacy_snap_dir = snaps_root.join(legacy_snap_id);
            std::fs::create_dir_all(legacy_snap_dir.join("disks")).unwrap();
            std::fs::write(legacy_snap_dir.join("disks/hd0.img"), b"legacy-disk").unwrap();
            std::fs::write(
                legacy_snap_dir.join(snapshots::MANIFEST_FILENAME),
                serde_json::to_vec_pretty(&base_manifest).unwrap(),
            )
            .unwrap();
            snapshots::delete_snapshot(&snaps_root, ss_snap_id).unwrap();
            set_graphics_adapter_stopped(vm_id, "sheepstation", Some(true)).unwrap();

            let legacy_err = preflight_restore_vm_snapshot(vm_id, legacy_snap_id).unwrap_err();
            assert!(
                legacy_err.contains("Graphics adapter mismatch"),
                "{legacy_err}"
            );
            assert!(!snapshots::restore_overlays_dir(&vm_dir).exists());
            assert!(legacy_snap_dir.join(snapshots::MANIFEST_FILENAME).is_file());
            assert!(legacy_snap_dir.join("disks/hd0.img").is_file());

            // Also verify machine_capability mismatches refuse before preparing overlays
            // or modifying storage (faithful <-> enhanced in both directions).
            set_graphics_adapter_stopped(vm_id, "default", Some(true)).unwrap();
            let enh_snap_id = "snap-300-enhanced";
            let enh_snap_dir = snaps_root.join(enh_snap_id);
            std::fs::create_dir_all(enh_snap_dir.join("disks")).unwrap();
            std::fs::write(enh_snap_dir.join("disks/hd0.img"), b"enhanced-disk").unwrap();
            let mut enh_manifest = base_manifest.clone();
            enh_manifest.machine_capability = Some("enhanced".to_string());
            std::fs::write(
                enh_snap_dir.join(snapshots::MANIFEST_FILENAME),
                serde_json::to_vec_pretty(&enh_manifest).unwrap(),
            )
            .unwrap();

            // Enhanced snapshot refused on faithful Mac.
            let enh_err = preflight_restore_vm_snapshot(vm_id, enh_snap_id).unwrap_err();
            assert!(enh_err.contains("Machine capability mismatch"), "{enh_err}");
            assert!(!snapshots::restore_overlays_dir(&vm_dir).exists());
            assert_eq!(std::fs::read(&active_disk).unwrap(), b"live-active-disk-bytes");

            // Legacy/faithful snapshot refused on enhanced Mac, while enhanced snapshot passes.
            vm::set_machine_capability(vm_id, Some("enhanced".to_string())).unwrap();
            let cap_err = preflight_restore_vm_snapshot(vm_id, legacy_snap_id).unwrap_err();
            assert!(cap_err.contains("Machine capability mismatch"), "{cap_err}");
            assert!(!snapshots::restore_overlays_dir(&vm_dir).exists());
            assert!(preflight_restore_vm_snapshot(vm_id, enh_snap_id).is_ok());

            // Child session env scrubbing strips ambient NS_MACHINE_CAPABILITY when unset.
            let mut cmd = std::process::Command::new("/usr/bin/true");
            cmd.env("NS_MACHINE_CAPABILITY", "enhanced");
            set_child_session_env(&mut cmd, None);
            let removed = cmd
                .get_envs()
                .find(|(k, _)| *k == "NS_MACHINE_CAPABILITY")
                .map(|(_, v)| v);
            assert_eq!(removed, Some(None));
        });
    }

    #[test]
    fn force_stop_vm_drops_running_lock_before_mcp_chrome_sync() {
        use crate::mcp::gestures::SessionSnapshot;
        use crate::mcp::tools::{
            CapturedFrame, MacStatusInfo, MacSummary, McpBackend, ToolError,
        };
        use crate::rpc_client::{GuestAgentReply, GuestAgentRequest};
        use std::sync::mpsc;
        use std::time::Duration;

        struct RelockingMcpBackend {
            state: Arc<AppState>,
            synced: Arc<AtomicBool>,
        }

        impl McpBackend for RelockingMcpBackend {
            fn list_macs(&self) -> Result<Vec<MacSummary>, ToolError> {
                unimplemented!()
            }
            fn get_mac_summary(&self, _: &str) -> Result<MacSummary, ToolError> {
                unimplemented!()
            }
            fn read_session_snapshot(&self, _: &str) -> Result<(SessionSnapshot, bool), ToolError> {
                unimplemented!()
            }
            fn ui_snapshot(
                &self,
                _: &str,
                _: &str,
                _: Option<&str>,
            ) -> Result<serde_json::Value, ToolError> {
                unimplemented!()
            }
            fn volume_list(&self, _: &str) -> Result<serde_json::Value, ToolError> {
                unimplemented!()
            }
            fn extfs_list_roots(&self, _: &str) -> Result<serde_json::Value, ToolError> {
                unimplemented!()
            }
            fn get_vm_status(&self, _: &str) -> Result<MacStatusInfo, ToolError> {
                unimplemented!()
            }
            fn capture_frame(&self, _: &str) -> Result<CapturedFrame, ToolError> {
                unimplemented!()
            }
            fn input_pointer(&self, _: &str, _: i32, _: i32) -> Result<(), ToolError> {
                unimplemented!()
            }
            fn input_button(&self, _: &str, _: i32, _: bool) -> Result<(), ToolError> {
                unimplemented!()
            }
            fn input_key(&self, _: &str, _: i32, _: bool) -> Result<(), ToolError> {
                unimplemented!()
            }
            fn input_cursor_point(&self, _: &str) -> Result<(i32, i32), ToolError> {
                unimplemented!()
            }
            fn set_vm_sleep(&self, _: &str, _: bool) -> Result<bool, ToolError> {
                unimplemented!()
            }
            fn save_snapshot(&self, _: &str, _: Option<&str>) -> Result<serde_json::Value, ToolError> {
                unimplemented!()
            }
            fn restart_vm(&self, _: &str) -> Result<serde_json::Value, ToolError> {
                unimplemented!()
            }
            fn shutdown_vm(&self, _: &str) -> Result<serde_json::Value, ToolError> {
                unimplemented!()
            }
            fn agent_request(
                &self,
                _: &str,
                _: &GuestAgentRequest,
            ) -> Result<GuestAgentReply, ToolError> {
                unimplemented!()
            }
            fn sync_chrome_indicator(&self, _: &str) {
                // Mirrors production `sync_mcp_chrome_for_vm` -> `with_borrowed_rpc`.
                let _guard = self.state.running.lock().unwrap();
                self.synced.store(true, Ordering::Release);
            }
            #[cfg(feature = "mcp-dev-tools")]
            fn dev_read_memory(&self, _: &str, _: u32, _: u32) -> Result<Vec<u8>, ToolError> {
                unimplemented!()
            }
            #[cfg(feature = "mcp-dev-tools")]
            fn dev_dump_registers(&self, _: &str) -> Result<serde_json::Value, ToolError> {
                unimplemented!()
            }
            #[cfg(feature = "mcp-dev-tools")]
            fn dev_mem_search(
                &self,
                _: &str,
                _: u32,
                _: u32,
                _: u32,
            ) -> Result<serde_json::Value, ToolError> {
                unimplemented!()
            }
            #[cfg(feature = "mcp-dev-tools")]
            fn dev_set_pref(&self, _: &str, _: &str, _: &str) -> Result<serde_json::Value, ToolError> {
                unimplemented!()
            }
        }

        let root = std::env::temp_dir().join(format!(
            "ss-force-stop-reentry-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        let vm_id = "reentry.sheepvm";
        let vm_dir = root.join(vm_id);
        std::fs::create_dir_all(&vm_dir).unwrap();
        vm::test_with_library_root(&root, || {
            let lease = crate::vm::lock_storage(vm_id).unwrap();
            let state = Arc::new(test_app_state());
            let synced = Arc::new(AtomicBool::new(false));
            state.mcp.set_backend(Arc::new(RelockingMcpBackend {
                state: Arc::clone(&state),
                synced: Arc::clone(&synced),
            }));
            let child = std::process::Command::new("sleep")
                .arg("30")
                .spawn()
                .unwrap();
            state.running.lock().unwrap().insert(
                vm_id.into(),
                RunningVm {
                    child,
                    startup_sound: None,
                    console_transport: crate::vm::ConsoleTransport::Sdl3,
                    launched_at_ms: 0,
                    run_id: Arc::new(AtomicU64::new(1)),
                    rpc: None,
                    rpc_borrowed: false,
                    managed_by_sheep: false,
                    rom_selection: None,
                    _companion: None,
                    os93_companion: None,
                    unclassic_disk_attached: false,
                    guest_services: None,
                    _storage_lock: lease,
                    env_vars: None,
                    resolved_machine_type: None,
            resolved_machine_capability: None,
                    guest_vm_runtime_status: Arc::new(Mutex::new(GuestVmRuntimeStatus::default())),
                    launch_queue: Arc::new(Mutex::new(LaunchQueueState::default())),
                    shutdown_watch: Arc::new(Mutex::new(
                        crate::shutdown_watch::ShutdownWatch::default(),
                    )),
                    thumbnail_stop: ThumbnailStopSignal::new(),
                    reader_thread: None,
                    event_thread: None,
                    thumbnail_thread: None,
                    printer_watcher: None,
                    pending_restore_swap_guard: None,
                    log_path: None,
                },
            );
            let (tx, rx) = mpsc::channel();
            let state_bg = Arc::clone(&state);
            let synced_bg = Arc::clone(&synced);
            let (started, start_rx) = mpsc::channel();
            let handle = std::thread::spawn(move || {
                let res = force_stop_vm_for_state(vm_id, &state_bg, |_| {
                    // The MCP cleanup can block on a hung engine, so the kill timer must already
                    // be running by then, and it must not wait for `state.running` either.
                    let _ = started.send((
                        synced_bg.load(Ordering::Acquire),
                        state_bg.running.try_lock().is_ok(),
                    ));
                });
                let _ = tx.send(res);
            });
            let res = rx
                .recv_timeout(Duration::from_secs(2))
                .expect("force_stop_vm_for_state deadlocked on state.running.lock()");
            res.unwrap();
            handle.join().unwrap();
            assert!(state.mcp.control.wait_for_cleanup(vm_id, Duration::from_secs(10)));
            assert!(synced.load(Ordering::Acquire));
            assert_eq!(
                start_rx.recv().unwrap(),
                (false, true),
                "the escalation must start after `running` is released and before MCP cleanup"
            );
            let mut rv = state.running.lock().unwrap().remove(vm_id).unwrap();
            let _ = rv.child.wait();
        });
        let _ = std::fs::remove_dir_all(&root);
    }

    #[test]
    fn validate_revealable_volume_folder_enforces_registration_containment_and_no_bundles_or_symlinks() {
        use crate::commands::volumes::validate_revealable_volume_folder;

        let base = std::env::temp_dir().join(format!("ss-reveal-folder-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&base);
        let lib = base.join("library");
        let vm_dir = lib.join("mac-1");
        let handover_dir = vm_dir.join("handover");
        let active_child = handover_dir.join("work (work)");
        let retained_child = handover_dir.join("saved (work)");
        let unregistered_child = handover_dir.join("unregistered");
        let bundle_child = handover_dir.join("evil.app");
        let nested_child = active_child.join("sub");
        let outside_dir = base.join("outside");
        for d in [
            &active_child,
            &retained_child,
            &unregistered_child,
            &bundle_child,
            &nested_child,
            &outside_dir,
        ] {
            std::fs::create_dir_all(d).unwrap();
        }

        let allowed = vec![
            active_child.to_string_lossy().into_owned(),
            retained_child.to_string_lossy().into_owned(),
            bundle_child.to_string_lossy().into_owned(),
            outside_dir.to_string_lossy().into_owned(),
        ];

        // Positive controls: registered handover_dir and retained_handover_dir.
        let canon_active = validate_revealable_volume_folder(
            active_child.to_str().unwrap(),
            &allowed,
            &lib,
        )
        .expect("active handover dir allowed");
        assert_eq!(canon_active, std::fs::canonicalize(&active_child).unwrap());

        let canon_retained = validate_revealable_volume_folder(
            retained_child.to_str().unwrap(),
            &allowed,
            &lib,
        )
        .expect("retained handover dir allowed");
        assert_eq!(
            canon_retained,
            std::fs::canonicalize(&retained_child).unwrap()
        );

        // Negative controls: empty, NUL, relative, traversal, unregistered, wrong depth, outside lib.
        assert!(validate_revealable_volume_folder("", &allowed, &lib).is_err());
        assert!(validate_revealable_volume_folder("/tmp/a\0b", &allowed, &lib).is_err());
        assert!(validate_revealable_volume_folder("mac-1/handover/work (work)", &allowed, &lib).is_err());
        assert!(validate_revealable_volume_folder(
            &format!("{}/../handover/work (work)", handover_dir.display()),
            &allowed,
            &lib
        )
        .is_err());
        assert!(validate_revealable_volume_folder(
            &format!("{}/./work (work)", handover_dir.display()),
            &allowed,
            &lib
        )
        .is_err());
        assert!(validate_revealable_volume_folder(
            unregistered_child.to_str().unwrap(),
            &allowed,
            &lib
        )
        .is_err());
        assert!(validate_revealable_volume_folder(handover_dir.to_str().unwrap(), &allowed, &lib).is_err());
        assert!(validate_revealable_volume_folder(vm_dir.to_str().unwrap(), &allowed, &lib).is_err());
        assert!(validate_revealable_volume_folder(nested_child.to_str().unwrap(), &allowed, &lib).is_err());
        assert!(validate_revealable_volume_folder(outside_dir.to_str().unwrap(), &allowed, &lib).is_err());

        // Negative controls: bundle extensions on any component (even if registered!).
        for ext in [".app", ".bundle", ".pkg", ".action", ".workflow", ".scptd", ".APP"] {
            let evil = handover_dir.join(format!("payload{ext}"));
            std::fs::create_dir_all(&evil).unwrap();
            let allowed_with_evil = vec![evil.to_string_lossy().into_owned()];
            assert!(
                validate_revealable_volume_folder(evil.to_str().unwrap(), &allowed_with_evil, &lib)
                    .is_err(),
                "bundle extension {ext} must be rejected"
            );
        }

        #[cfg(unix)]
        {
            // Symlink leaf (including trailing slash) rejected even if registered.
            let link_child = handover_dir.join("link-child");
            std::os::unix::fs::symlink(&active_child, &link_child).unwrap();
            let allowed_with_link = vec![
                active_child.to_string_lossy().into_owned(),
                link_child.to_string_lossy().into_owned(),
            ];
            assert!(validate_revealable_volume_folder(
                link_child.to_str().unwrap(),
                &allowed_with_link,
                &lib
            )
            .is_err());
            assert!(validate_revealable_volume_folder(
                &format!("{}/", link_child.display()),
                &allowed_with_link,
                &lib
            )
            .is_err());

            // Symlinked `handover` parent directory rejected.
            let vm2 = lib.join("mac-2");
            std::fs::create_dir_all(&vm2).unwrap();
            let link_handover = vm2.join("handover");
            std::os::unix::fs::symlink(&handover_dir, &link_handover).unwrap();
            let through_link = link_handover.join("work (work)");
            assert!(validate_revealable_volume_folder(
                through_link.to_str().unwrap(),
                &allowed,
                &lib
            )
            .is_err());

            // Symlinked `vm_dir` rejected.
            let link_vm = lib.join("mac-link");
            std::os::unix::fs::symlink(&vm_dir, &link_vm).unwrap();
            let through_vm_link = link_vm.join("handover").join("work (work)");
            assert!(validate_revealable_volume_folder(
                through_vm_link.to_str().unwrap(),
                &allowed,
                &lib
            )
            .is_err());
        }

        let _ = std::fs::remove_dir_all(&base);
    }

    #[test]
    fn plain_vm_id_enforced_across_screenshot_prefs_vde_and_volume_helpers() {
        use crate::commands::lifecycle::read_vm_screenshot_for_id;
        use crate::commands::volumes::{
            add_shared_folder_root_prefs_impl, get_vde_host_status, get_vm_prefs,
            remove_shared_folder_root_prefs_impl, set_shared_folder_impl, with_vm_storage_lease,
        };

        let base = std::env::temp_dir().join(format!("ss-plain-id-cmds-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&base);
        let lib = base.join("library");
        let outside = base.join("outside");
        let mac_dir = lib.join("mac-1");
        std::fs::create_dir_all(&outside).unwrap();
        std::fs::create_dir_all(&mac_dir).unwrap();
        std::fs::write(lib.join("vms.json"), b"[]").unwrap();
        std::fs::write(outside.join("screenshot.png"), b"SECRET-PNG").unwrap();
        std::fs::write(outside.join("prefs"), b"ramsize 256M\n").unwrap();
        std::fs::write(mac_dir.join("screenshot.png"), b"VALID-PNG").unwrap();
        std::fs::write(mac_dir.join("prefs"), b"ramsize 256M\n").unwrap();

        vm::test_with_library_root(&lib, || {
            let state = test_app_state();

            // Positive controls.
            let shot = read_vm_screenshot_for_id("mac-1").unwrap();
            assert!(shot.is_some());
            assert!(get_vm_prefs("mac-1".to_string()).is_ok());
            assert!(get_vde_host_status("mac-1".to_string(), "".to_string()).is_ok());

            // Traversal IDs rejected everywhere.
            let outside_str = outside.to_string_lossy().into_owned();
            let lock = vm::lock_storage("mac-1").unwrap();
            for bad in ["../outside", "a/b", "", ".", "..", outside_str.as_str()] {
                assert!(read_vm_screenshot_for_id(bad).is_err(), "screenshot {bad:?}");
                assert!(get_vm_prefs(bad.to_string()).is_err(), "prefs {bad:?}");
                assert!(
                    get_vde_host_status(bad.to_string(), "".to_string()).is_err(),
                    "vde {bad:?}"
                );
                assert!(
                    with_vm_storage_lease(&state, bad, |_| Ok(())).is_err(),
                    "lease {bad:?}"
                );
                assert!(set_shared_folder_impl(bad, None).is_err(), "extfs {bad:?}");
                assert!(
                    add_shared_folder_root_prefs_impl(bad, &outside, None, true, &lock).is_err(),
                    "add_root {bad:?}"
                );
                assert!(
                    remove_shared_folder_root_prefs_impl(bad, outside.to_str().unwrap(), &lock)
                        .is_err(),
                    "rm_root {bad:?}"
                );
            }
            drop(lock);

            // Symlinked screenshot.png inside a valid VM dir is rejected.
            #[cfg(unix)]
            {
                std::fs::remove_file(mac_dir.join("screenshot.png")).unwrap();
                std::os::unix::fs::symlink(
                    outside.join("screenshot.png"),
                    mac_dir.join("screenshot.png"),
                )
                .unwrap();
                assert!(read_vm_screenshot_for_id("mac-1").is_err());
            }
        });

        let _ = std::fs::remove_dir_all(&base);
    }

    #[test]
    fn coherence_window_close_guard_closes_on_ordinary_error_and_respects_quarantine_disarm() {
        use crate::commands::volumes::{
            run_native_volume_command_phase, CoherenceWindowCloseGuard, NativeVolumeFlow,
        };

        // 1. Ordinary early error after WINDOW_OPEN triggers close on drop.
        let closed_count = std::cell::Cell::new(0usize);
        let err: Result<(), String> = (|| {
            let _guard = CoherenceWindowCloseGuard::arm(|| {
                closed_count.set(closed_count.get() + 1);
            });
            Err("scan failed".to_string())
        })();
        assert!(err.is_err());
        assert_eq!(closed_count.get(), 1);

        // 2. Ownership-uncertain error quarantines and disarms the guard -> NEVER closes.
        let closed_on_uncertain = std::cell::Cell::new(0usize);
        let quarantined = std::cell::Cell::new(false);
        let uncertain_res: Result<(), String> = (|| {
            let mut guard = CoherenceWindowCloseGuard::arm(|| {
                closed_on_uncertain.set(closed_on_uncertain.get() + 1);
            });
            let mut did_quarantine = false;
            let outcome = run_native_volume_command_phase(
                NativeVolumeFlow::PutBackDelete,
                "mac-1",
                "/tmp/disk.dsk",
                Ok(()),
                Err("macOS could not detach /dev/disk99".to_string()),
                |_, _| {
                    did_quarantine = true;
                    quarantined.set(true);
                    Ok(())
                },
                || Ok(()),
            );
            if did_quarantine {
                guard.disarm();
            }
            outcome
        })();
        assert!(uncertain_res.is_err());
        assert!(quarantined.get());
        assert_eq!(
            closed_on_uncertain.get(),
            0,
            "quarantined/ownership-uncertain path must never close coherence window"
        );

        // 3. Explicit close on success disarms guard -> closes exactly once.
        let closed_on_success = std::cell::Cell::new(0usize);
        let ok_res: Result<Vec<String>, String> = (|| {
            let mut guard = CoherenceWindowCloseGuard::arm(|| {
                closed_on_success.set(closed_on_success.get() + 1);
            });
            let mut explicitly_closed = false;
            let outcome = run_native_volume_command_phase(
                NativeVolumeFlow::PutBackCopy,
                "mac-1",
                "/tmp/disk.dsk",
                Ok(vec!["file.txt".to_string()]),
                Ok(()),
                |_, _| panic!("must not quarantine on success"),
                || {
                    explicitly_closed = true;
                    closed_on_success.set(closed_on_success.get() + 1);
                    Ok(())
                },
            );
            if explicitly_closed {
                guard.disarm();
            }
            outcome
        })();
        assert!(ok_res.is_ok());
        assert_eq!(closed_on_success.get(), 1);
    }

    #[test]
    fn volume_attach_detach_leases_and_stopped_settings_respect_idle_guards() {
        use crate::commands::lifecycle::update_vm_setting_for_state;
        use crate::commands::volumes::{
            attach_writable_volume_for_state, detach_writable_volume_for_state,
            detach_writable_volume_leased_for_state, with_vm_storage_lease,
        };

        let base = std::env::temp_dir().join(format!("ss-lease-idle-guards-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&base);
        let lib = base.join("library");
        let vm_id = "idle-guard-mac";
        let vm_id_nested = "idle-guard-mac-nested";
        let vm_dir = lib.join(vm_id);
        let vm_dir_nested = lib.join(vm_id_nested);
        std::fs::create_dir_all(&vm_dir).unwrap();
        std::fs::create_dir_all(&vm_dir_nested).unwrap();
        let vol_path = vm_dir.join("work.dsk");
        let vol_path_nested = vm_dir_nested.join("work.dsk");
        std::fs::write(&vol_path, b"dummy").unwrap();
        std::fs::write(&vol_path_nested, b"dummy").unwrap();
        std::fs::write(vm_dir.join("prefs"), "screen win/800/600\n").unwrap();
        std::fs::write(vm_dir_nested.join("prefs"), "screen win/800/600\n").unwrap();
        let profile = super::main_tests::profile_from_json(serde_json::json!({
            "id": vm_id,
            "name": "Idle Guard Mac",
            "machine_target": "newworld",
            "screen": "win/800/600",
            "writable_volumes": [{
                "path": vol_path.to_string_lossy(),
                "kind": "work-disk",
                "label": "Work",
                "read_only": false,
                "attach_at_start": false,
                "bytes": 5
            }]
        }));
        let profile_nested = super::main_tests::profile_from_json(serde_json::json!({
            "id": vm_id_nested,
            "name": "Idle Guard Mac Nested",
            "machine_target": "newworld",
            "screen": "win/800/600",
            "writable_volumes": [{
                "path": vol_path_nested.to_string_lossy(),
                "kind": "work-disk",
                "label": "Work",
                "read_only": false,
                "attach_at_start": false,
                "bytes": 5
            }]
        }));
        std::fs::write(
            lib.join("vms.json"),
            serde_json::to_vec(&vec![profile, profile_nested]).unwrap(),
        )
        .unwrap();

        vm::test_with_library_root(&lib, || {
            let state = test_app_state();

            // Holding an external storage lock refuses leased attach and top-level detach.
            let held_lease = vm::lock_storage(vm_id).unwrap();
            assert!(attach_writable_volume_for_state(vm_id, vol_path.to_str().unwrap(), &state).is_err());
            assert!(
                detach_writable_volume_leased_for_state(vm_id, vol_path.to_str().unwrap(), &state)
                    .is_err()
            );
            drop(held_lease);

            // Use a distinct VM ID so no `.storage.lock` inode is dropped and reacquired
            // in the parallel test harness (#2739). Inner detach_writable_volume_for_state
            // must not self-deadlock when called inside with_vm_storage_lease.
            let detached = with_vm_storage_lease(&state, vm_id_nested, |_| {
                detach_writable_volume_for_state(
                    vm_id_nested,
                    vol_path_nested.to_str().unwrap(),
                    &state,
                )
            })
            .expect("nested detach inside storage lease must not deadlock");
            assert!(detached.ok);

            // Stopped-VM settings commands refuse while a launch is in flight.
            let launch_guard = LaunchReservationGuard::acquire(&state, vm_id).unwrap();
            for (k, v) in [
                ("hosted_opengl", "true"),
                ("graphics_choice_remembered", "true"),
                ("native_nvram", "off"),
                ("system_architecture", "coherent"),
                ("machine_capability", "enhanced"),
                ("guest_virtual_memory", "off"),
                ("host_3d_backend", "cpu"),
                ("disk_transfer_mode", "pio"),
                ("ati_graphics", "true"),
                ("auto_confirm_repair", "true"),
                ("graphics_adapter", "default"),
                ("screen", "win/1024/768"),
            ] {
                let err = update_vm_setting_for_state(vm_id, k, v, &state)
                    .expect_err(&format!("setting {k} must refuse during launches_in_flight"));
                assert!(
                    err.contains("startup") || err.contains("starting"),
                    "setting {k} returned unexpected error: {err}"
                );
            }
            drop(launch_guard);

            // Stopped-VM settings commands also refuse while a stopped disk op is in flight.
            let op_guard = StoppedVmOpGuard::acquire(&state, vm_id, "r", "l", "busy").unwrap();
            for (k, v) in [
                ("hosted_opengl", "true"),
                ("native_nvram", "off"),
                ("machine_capability", "enhanced"),
                ("unclassic", "off"),
                ("screen", "win/1024/768"),
            ] {
                let err = update_vm_setting_for_state(vm_id, k, v, &state)
                    .expect_err(&format!("setting {k} must refuse during stopped_ops_in_flight"));
                assert!(
                    err.contains("disk operation"),
                    "setting {k} returned unexpected error: {err}"
                );
            }
            drop(op_guard);
        });

        let _ = std::fs::remove_dir_all(&base);
    }
}

#[test]
fn private_disc_restart_during_validation_cancels_publication() {
    use crate::commands::optical::{live_optical_preflight, OpticalGuard};
    use crate::guest_services::{Disc, Session, stage_and_insert};
    let session = std::cell::RefCell::new(Session::new_in(&std::env::temp_dir()).unwrap());
    session.borrow_mut().observe("[STATION-DISK] inbox protocol=1 ready").unwrap();
    let kind = Disc::Updates;
    let token = session.borrow().token();
    let path = session.borrow().authorize(&token, kind).unwrap();
    let authorize = || session.borrow().authorize(&token, kind).map(|_| ());
    let result = stage_and_insert(&path, b"fixture", || {
        live_optical_preflight(Some(OpticalGuard::Private(&authorize)), || Ok(0), || {
            session.borrow_mut().observe(SAMEPID_RESTART_RECEIPT).unwrap();
            Ok(())
        })?;
        panic!("stale disc reached insertion")
    });
    assert!(result.unwrap_err().contains("Guest session changed"));
    assert!(!path.exists());
}

#[test]
fn unarmed_mac_is_told_to_shut_down_not_to_wait_for_the_desktop() {
    let refusal = |outcome: &str| volumes::VolumeActionResult {
        outcome: outcome.to_string(),
        message: "engine sentence".to_string(),
        ..Default::default()
    };
    let missing = volumes::OUTCOME_DRIVER_NOT_INSTALLED;
    let unarmed = HashMap::new();
    let opted_out = HashMap::from([("NS_M18_DISK_CLASSIC".to_string(), "0".to_string())]);
    let armed = HashMap::from([("NS_M18_DISK_CLASSIC".to_string(), "1".to_string())]);

    for env in [&unarmed, &opted_out] {
        let message = explain_unarmed_driver(refusal(missing), Some(env), None).message;
        assert!(
            message.contains("Shut it down, then start it up again"),
            "{message}"
        );
    }
    // Armed but not open yet: waiting is right. Unknown environment: do not guess.
    assert_eq!(
        explain_unarmed_driver(refusal(missing), Some(&armed), None).message,
        "engine sentence"
    );
    assert_eq!(
        explain_unarmed_driver(refusal(missing), None, None).message,
        "engine sentence"
    );
    // Other refusals keep their own explanation.
    assert_eq!(
        explain_unarmed_driver(refusal("open-failed"), Some(&unarmed), None).message,
        "engine sentence"
    );
    // No start would help: say what would.
    let reason = Some("switch first".to_string());
    assert_eq!(
        explain_unarmed_driver(refusal(missing), Some(&unarmed), reason).message,
        "switch first"
    );
}

#[test]
fn spare_mac_launch_isolation_overrides_host_services_and_ambient_env() {
    use std::ffi::OsStr;
    let spare = profile_from_json(serde_json::json!({
        "id": "spare-iso-1",
        "name": "Spare Isolation",
        "machine_target": "newworld",
        "disposable": true
    }));
    let normal = profile_from_json(serde_json::json!({
        "id": "normal-iso-1",
        "name": "Normal Mac",
        "machine_target": "newworld",
        "disposable": false
    }));

    let seed = || {
        let vars = HashMap::from([
            ("NS_WEBCAM".to_string(), "1".to_string()),
            ("NS_SOUND_INPUT".to_string(), "1".to_string()),
            ("NS_SHEEPSSL".to_string(), "on".to_string()),
            ("NS_PRINTER".to_string(), "on".to_string()),
            ("NS_SLIRP_ALLOW_HOST_LOOPBACK".to_string(), "1".to_string()),
            ("NS_WEBVIEW".to_string(), "1".to_string()),
            ("NS_WEBVIEW_ALLOW_LOOPBACK".to_string(), "1".to_string()),
            ("NS_WEBVIEW_PROFILE_ID".to_string(), "profile-1".to_string()),
            ("NS_HYBRID".to_string(), "1".to_string()),
            ("NS_SEAMLESS".to_string(), "1".to_string()),
            ("NS_GUEST_AGENT_ARM".to_string(), "1".to_string()),
            ("NS_GUEST_AGENT_NONCE".to_string(), "secret-nonce".to_string()),
            ("NS_STATION_INBOX".to_string(), "/tmp/inbox".to_string()),
            ("NS_PK_ETHER".to_string(), "1".to_string()),
            ("NS_UNCLASSIC_DIR".to_string(), "/tmp/unc".to_string()),
            ("NS_CLIPBOARD_PASTEBOARD_NAME".to_string(), "pb".to_string()),
            ("NS_KEEP_BENIGN".to_string(), "yes".to_string()),
        ]);
        let mut cmd = std::process::Command::new("/usr/bin/true");
        for (k, v) in &vars {
            cmd.env(k, v);
        }
        (vars, cmd)
    };

    // Normal Mac keeps existing launch environment intact.
    let (mut normal_vars, mut normal_cmd) = seed();
    crate::supervisor::apply_spare_mac_launch_isolation(
        &normal,
        &mut normal_vars,
        &mut normal_cmd,
    );
    assert_eq!(normal_vars.get("NS_WEBCAM").map(String::as_str), Some("1"));
    assert_eq!(
        normal_vars.get("NS_GUEST_AGENT_ARM").map(String::as_str),
        Some("1")
    );

    // Disposable Spare Mac forces capability isolation in both map and Command env.
    let (mut spare_vars, mut spare_cmd) = seed();
    crate::supervisor::apply_spare_mac_launch_isolation(
        &spare,
        &mut spare_vars,
        &mut spare_cmd,
    );
    assert_eq!(spare_vars.get("NS_WEBCAM").map(String::as_str), Some("0"));
    assert_eq!(
        spare_vars.get("NS_SOUND_INPUT").map(String::as_str),
        Some("0")
    );
    assert_eq!(
        spare_vars.get("NS_SHEEPSSL").map(String::as_str),
        Some("off")
    );
    assert_eq!(
        spare_vars.get("NS_PRINTER").map(String::as_str),
        Some("off")
    );
    assert_eq!(
        spare_vars
            .get("NS_SLIRP_ALLOW_HOST_LOOPBACK")
            .map(String::as_str),
        Some("0")
    );
    assert_eq!(spare_vars.get("NS_WEBVIEW").map(String::as_str), Some("0"));
    assert_eq!(
        spare_vars
            .get("NS_WEBVIEW_ALLOW_LOOPBACK")
            .map(String::as_str),
        Some("0")
    );
    assert_eq!(
        spare_vars.get("NS_WEBVIEW_PROFILE_ID").map(String::as_str),
        Some("")
    );
    assert_eq!(spare_vars.get("NS_HYBRID").map(String::as_str), Some("0"));
    assert_eq!(spare_vars.get("NS_SEAMLESS").map(String::as_str), Some("0"));
    assert_eq!(
        spare_vars.get("NS_KEEP_BENIGN").map(String::as_str),
        Some("yes")
    );
    for removed in [
        "NS_GUEST_AGENT_ARM",
        "NS_GUEST_AGENT_NONCE",
        "NS_STATION_INBOX",
        "NS_PK_ETHER",
        "NS_UNCLASSIC_DIR",
        "NS_CLIPBOARD_PASTEBOARD_NAME",
    ] {
        assert!(!spare_vars.contains_key(removed), "{removed} should be removed");
    }

    let cmd_envs: HashMap<String, Option<String>> = spare_cmd
        .get_envs()
        .map(|(k, v)| {
            (
                k.to_string_lossy().into_owned(),
                v.map(|val| val.to_string_lossy().into_owned()),
            )
        })
        .collect();
    assert_eq!(cmd_envs.get("NS_WEBCAM"), Some(&Some("0".to_string())));
    assert_eq!(cmd_envs.get("NS_HYBRID"), Some(&Some("0".to_string())));
    assert_eq!(cmd_envs.get("NS_SEAMLESS"), Some(&Some("0".to_string())));
    assert_eq!(
        cmd_envs.get("NS_GUEST_AGENT_ARM"),
        Some(&None),
        "Command env must explicitly unset removed grant vars"
    );
    let _ = OsStr::new("");
}

#[test]
fn spare_mac_commands_refuse_host_grants_and_require_confirm_on_changed_discard() {
    use crate::commands::lifecycle::{
        delete_vm_for_state, discard_spare_mac_for_state, set_vm_seamless_for_state,
        update_vm_setting_for_state,
    };
    use crate::commands::volumes::{
        add_shared_folder_root_prefs_impl, add_vm_disk_for_state,
        attach_writable_volume_for_state, drop_files_on_volume_for_state,
        hand_over_volume_for_state, set_shared_folder_impl, set_vm_media_capture_for_state,
    };

    let base = std::env::temp_dir().join(format!("ss-spare-cmds-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&base);
    let lib = base.join("library");
    let vm_id = "spare-cmd-mac";
    let vm_dir = lib.join(vm_id);
    std::fs::create_dir_all(&vm_dir).unwrap();
    let disk_path = vm_dir.join("system.dsk");
    let extra_disk = base.join("extra.dsk");
    let shared_dir = base.join("shared");
    std::fs::create_dir_all(&shared_dir).unwrap();
    std::fs::write(&disk_path, b"disk").unwrap();
    std::fs::write(&extra_disk, b"extra").unwrap();
    std::fs::write(
        vm_dir.join("prefs"),
        "nonet true\nether \nextfs false\nnoclipboard true\nprinter off\nhybrid false\nwebview false\n",
    )
    .unwrap();

    let spare = profile_from_json(serde_json::json!({
        "id": vm_id,
        "name": "Spare Command Mac",
        "machine_target": "newworld",
        "disk_paths": [disk_path.to_string_lossy()],
        "last_booted": "2026-01-01T00:00:00Z",
        "disposable": true
    }));
    std::fs::write(lib.join("vms.json"), serde_json::to_vec(&vec![spare]).unwrap()).unwrap();

    vm::test_with_library_root(&lib, || {
        let state = tests::test_app_state();

        for (k, v) in [
            ("camera_enabled", "true"),
            ("microphone_enabled", "true"),
            ("allow_mcp_automation", "true"),
            ("seamless", "true"),
            ("printer_open_preview", "true"),
            ("unclassic", "on"),
            ("extfs", "true"),
            ("extfs_root", "/tmp"),
            ("noclipboard", "false"),
            ("ether", "slirp"),
            ("nonet", "false"),
            ("redir", "tcp:80:80"),
            ("printer", "on"),
            ("hybrid", "true"),
            ("webview", "true"),
            ("sheepssl", "on"),
            ("seriala", "/dev/ttyS0"),
        ] {
            let err = update_vm_setting_for_state(vm_id, k, v, &state)
                .expect_err(&format!("Spare Mac must refuse setting {k}={v}"));
            assert!(
                err.to_lowercase().contains("spare mac") || err.to_lowercase().contains("disposable"),
                "unexpected error for {k}: {err}"
            );
        }

        // Benign settings like screen resolution remain editable.
        assert!(update_vm_setting_for_state(vm_id, "screen", "win/1024/768", &state).is_ok());

        // Host sharing, disk handover, and adding disks are blocked on Spare Macs.
        assert!(set_shared_folder_impl(vm_id, Some(shared_dir.as_path())).is_err());
        let lock = vm::lock_storage(vm_id).unwrap();
        assert!(add_shared_folder_root_prefs_impl(vm_id, &shared_dir, None, false, &lock).is_err());
        drop(lock);
        assert!(hand_over_volume_for_state(vm_id, disk_path.to_str().unwrap(), &state).is_err());
        assert!(attach_writable_volume_for_state(vm_id, disk_path.to_str().unwrap(), &state).is_err());
        assert!(
            drop_files_on_volume_for_state(
                vm_id,
                disk_path.to_str().unwrap(),
                &["file.txt".to_string()],
                &state
            )
            .is_err()
        );
        assert!(add_vm_disk_for_state(vm_id, extra_disk.to_str().unwrap(), false, &state).is_err());

        // Runtime media capture and seamless RPC seams refuse on a Spare Mac before RPC.
        let cap_err = set_vm_media_capture_for_state(
            vm_id,
            true,
            Some("Mic".to_string()),
            true,
            Some("Cam".to_string()),
            &state,
        )
        .unwrap_err();
        assert!(cap_err.contains("Spare Mac"), "{cap_err}");
        let seamless_err = set_vm_seamless_for_state(vm_id, Some(true), &state).unwrap_err();
        assert!(seamless_err.contains("Seamless mode"), "{seamless_err}");

        // Direct delete_vm IPC also refuses to silently destroy a changed Spare Mac.
        assert!(delete_vm_for_state(vm_id, &state).is_err());
        assert!(vm_dir.exists());

        // Changed Spare Mac refuses unconfirmed discard and preserves its bundle.
        assert!(!discard_spare_mac_for_state(vm_id, false, &state).unwrap());
        assert!(vm_dir.exists());
        assert!(vm::get_profile(vm_id).is_ok());

        // Confirmed discard removes the Spare Mac.
        assert!(discard_spare_mac_for_state(vm_id, true, &state).unwrap());
        assert!(!vm_dir.exists());
        assert!(vm::get_profile(vm_id).is_err());
    });

    let _ = std::fs::remove_dir_all(&base);
}

#[test]
fn update_vm_setting_machine_capability_idle_guards_and_status_running_as() {
    use crate::commands::lifecycle::{
        get_machine_capability_status_for_state, update_vm_setting_for_state,
    };

    let base = std::env::temp_dir().join(format!(
        "ss-machine-capability-setting-{}",
        std::process::id()
    ));
    let _ = fs::remove_dir_all(&base);
    let lib = base.join("library");
    let nw_id = "cap-nw";
    let nc_id = "cap-nc";
    for id in [nw_id, nc_id] {
        let dir = lib.join(id);
        fs::create_dir_all(&dir).unwrap();
        fs::write(dir.join("prefs"), "screen win/800/600\n").unwrap();
    }
    let nw_profile = profile_from_json(serde_json::json!({
        "id": nw_id,
        "name": "Cap NewWorld",
        "machine_target": "newworld",
        "screen": "win/800/600"
    }));
    let nc_profile = profile_from_json(serde_json::json!({
        "id": nc_id,
        "name": "Cap NewClassic",
        "machine_target": "newworld",
        "system_architecture": "newclassic",
        "screen": "win/800/600"
    }));
    fs::write(
        lib.join("vms.json"),
        serde_json::to_vec(&vec![nw_profile, nc_profile]).unwrap(),
    )
    .unwrap();

    vm::test_with_library_root(&lib, || {
        let state = tests::test_app_state();

        let initial = get_machine_capability_status_for_state(nw_id, &state).unwrap();
        assert_eq!(initial.configured, "faithful");
        assert_eq!(initial.effective_next_start, "faithful");
        assert_eq!(initial.running_as, None);
        assert!(initial.supported);
        assert_eq!(initial.unavailable_reason, None);
        assert_eq!(serde_json::to_value(&initial).unwrap()["runningAs"], serde_json::Value::Null);

        // Unsupported New Classic profile refuses opt-in and reports unsupported status.
        assert!(update_vm_setting_for_state(nc_id, "machine_capability", "enhanced", &state).is_err());
        let nc_status = get_machine_capability_status_for_state(nc_id, &state).unwrap();
        assert!(!nc_status.supported);
        assert!(nc_status.unavailable_reason.is_some());
        assert_eq!(nc_status.effective_next_start, "faithful");
        assert_eq!(nc_status.running_as, None);

        // Stopped NewWorld Mac accepts valid values and rejects malformed values.
        assert!(update_vm_setting_for_state(nw_id, "machine_capability", "bogus", &state).is_err());
        update_vm_setting_for_state(nw_id, "machine_capability", "enhanced", &state).unwrap();
        let updated = get_machine_capability_status_for_state(nw_id, &state).unwrap();
        assert_eq!(updated.configured, "enhanced");
        assert_eq!(updated.effective_next_start, "enhanced");
        assert_eq!(updated.running_as, None);

        // Starting (launches_in_flight) refuses capability changes.
        let launch_guard = LaunchReservationGuard::acquire(&state, nw_id).unwrap();
        let starting_err =
            update_vm_setting_for_state(nw_id, "machine_capability", "faithful", &state)
                .unwrap_err();
        assert!(
            starting_err.contains("startup") || starting_err.contains("starting"),
            "{starting_err}"
        );
        drop(launch_guard);

        // Running Mac refuses capability changes while reporting runningAs from RunningVm.
        let child = std::process::Command::new("/bin/sh")
            .args(["-c", "exit 0"])
            .spawn()
            .unwrap();
        let lease = vm::lock_storage(nw_id).unwrap();
        state.running.lock().unwrap().insert(
            nw_id.to_string(),
            RunningVm {
                child,
                startup_sound: None,
                console_transport: vm::ConsoleTransport::Sdl3,
                launched_at_ms: 0,
                run_id: Arc::new(AtomicU64::new(1)),
                rpc: None,
                rpc_borrowed: false,
                managed_by_sheep: false,
                rom_selection: None,
                _companion: None,
                os93_companion: None,
                unclassic_disk_attached: false,
                guest_services: None,
                _storage_lock: lease,
                env_vars: None,
                resolved_machine_type: None,
                resolved_machine_capability: Some("enhanced".to_string()),
                guest_vm_runtime_status: Arc::new(Mutex::new(GuestVmRuntimeStatus::default())),
                launch_queue: Arc::new(Mutex::new(LaunchQueueState::default())),
                shutdown_watch: Arc::new(Mutex::new(crate::shutdown_watch::ShutdownWatch::default())),
                thumbnail_stop: ThumbnailStopSignal::new(),
                reader_thread: None,
                event_thread: None,
                thumbnail_thread: None,
                printer_watcher: None,
                pending_restore_swap_guard: None,
                log_path: None,
            },
        );
        let running_err =
            update_vm_setting_for_state(nw_id, "machine_capability", "faithful", &state)
                .unwrap_err();
        assert!(running_err.contains("Shut down this Mac"), "{running_err}");
        assert_eq!(
            vm::get_profile(nw_id).unwrap().machine_capability.as_deref(),
            Some("enhanced")
        );

        let running_status = get_machine_capability_status_for_state(nw_id, &state).unwrap();
        assert_eq!(running_status.running_as.as_deref(), Some("enhanced"));
        assert_eq!(
            serde_json::to_value(&running_status).unwrap()["runningAs"],
            serde_json::json!("enhanced")
        );

        let mut rv = state.running.lock().unwrap().remove(nw_id).unwrap();
        let _ = rv.child.wait();
        drop(rv);

        // Once stopped again, switching back to faithful succeeds.
        update_vm_setting_for_state(nw_id, "machine_capability", "faithful", &state).unwrap();
        let final_status = get_machine_capability_status_for_state(nw_id, &state).unwrap();
        assert_eq!(final_status.configured, "faithful");
        assert_eq!(final_status.effective_next_start, "faithful");
        assert_eq!(final_status.running_as, None);

        // Suspended snapshot refuses capability toggle at the backend too.
        let snaps_root = crate::snapshots::snapshots_root(&lib.join(nw_id));
        fs::create_dir_all(snaps_root.join("snap-susp")).unwrap();
        crate::snapshots::set_snapshot_label(
            &snaps_root,
            "snap-susp",
            crate::snapshots::SUSPENDED_SNAPSHOT_NAME,
        )
        .unwrap();
        let susp_err = update_vm_setting_for_state(nw_id, "machine_capability", "enhanced", &state)
            .unwrap_err();
        assert!(susp_err.to_lowercase().contains("suspended"), "{susp_err}");
        fs::remove_dir_all(&snaps_root).unwrap();
    });

    let _ = fs::remove_dir_all(&base);
}

fn write_test_os_receipt(vm_dir: &Path, vm_id: &str, disk_name: &str, version: &str) {
    let receipt = crate::package_install::PackageInstalledReceipt {
        schema: crate::package_install::SHEEPPKG_V2_RECEIPT_SCHEMA,
        vm_id: vm_id.to_string(),
        disk_name: disk_name.to_string(),
        package_id: crate::sheeppkg_v2::SHEEPSTATION_OS_PACKAGE_ID.to_string(),
        version: version.to_string(),
        key_id: crate::sheeppkg_v2::UPGRADE_DISC_PINNED_SHA256_KEY_ID.to_string(),
        image_sha256: "0".repeat(64),
        installed_at: "2027-01-01T00:00:00Z".to_string(),
        payloads: Vec::new(),
    };
    let path = crate::package_install::installed_receipt_path(
        vm_dir,
        crate::sheeppkg_v2::SHEEPSTATION_OS_PACKAGE_ID,
    )
    .unwrap();
    fs::create_dir_all(path.parent().unwrap()).unwrap();
    fs::write(path, serde_json::to_vec_pretty(&receipt).unwrap()).unwrap();
}

#[test]
fn os93_window_title_and_dock_identity_follow_canonical_receipt_and_fallbacks() {
    let base = std::env::temp_dir().join(format!(
        "ss-os93-title-dock-{}-{}",
        std::process::id(),
        std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_nanos()
    ));
    let lib = base.join("library");
    let nw_id = "nw-93";
    let nw_dir = lib.join(nw_id);
    fs::create_dir_all(&nw_dir).unwrap();
    let disk_path = nw_dir.join("system.dsk");
    fs::write(&disk_path, b"disk").unwrap();
    let restored_disk_path = nw_dir.join("restored-backup.dsk");
    fs::write(&restored_disk_path, b"restored").unwrap();

    let base_profile = profile_from_json(serde_json::json!({
        "id": nw_id,
        "name": "Aurora 9.3",
        "machine_target": "newworld",
        "storage_topology": crate::vm::NEWWORLD_STORAGE_NATIVE_SEPARATE_V1,
        "system_disk": disk_path.to_string_lossy(),
        "newworld_boot_role": crate::vm::NEWWORLD_BOOT_INSTALLED,
        "os_target": "macos922",
        "os_version": "Mac OS 9.2.2",
        "machine_capability": "enhanced"
    }));

    vm::test_with_library_root(&lib, || {
        // 1. Beta 1 ("9.3" receipt): launch NS_WINDOW_TITLE + NS_DOCK_OS + Gestalt baseline preserved.
        write_test_os_receipt(&nw_dir, nw_id, "system.dsk", "9.3");
        let title_beta1 = vm_window_title_for_profile(&base_profile, &nw_dir, None);
        assert_eq!(title_beta1, "SheepStation OS 9.3 Beta 1 \u{2014} Aurora 9.3");
        assert_eq!(
            dock_os_version_for_profile(&base_profile, &nw_dir),
            "SheepStation OS 9.3 Beta 1"
        );
        let mut launch_cmd = super::build_installed_native_newworld_command_with_transport(
            "/bin/SheepShaver",
            None,
            disk_path.to_str().unwrap(),
            None,
            &nw_dir,
            &base_profile,
            &crate::prefs::PrefsFile::parse(""),
            None,
            &HashMap::new(),
            &HashMap::new(),
            false,
            crate::vm::ConsoleTransport::Sdl3,
            &title_beta1,
            None,
        )
        .unwrap();
        apply_guest_dock_identity_env(&base_profile, &nw_dir, crate::vm::ConsoleTransport::Sdl3, &mut launch_cmd);
        let envs: HashMap<String, Option<String>> = launch_cmd
            .get_envs()
            .map(|(k, v)| (k.to_string_lossy().into_owned(), v.map(|s| s.to_string_lossy().into_owned())))
            .collect();
        assert_eq!(
            envs.get("NS_WINDOW_TITLE").and_then(|v| v.as_deref()),
            Some("SheepStation OS 9.3 Beta 1 \u{2014} Aurora 9.3")
        );
        assert_eq!(
            envs.get("NS_DOCK_OS").and_then(|v| v.as_deref()),
            Some("SheepStation OS 9.3 Beta 1")
        );
        assert_eq!(base_profile.os_version.as_deref(), Some("Mac OS 9.2.2"));

        // 2. Stage 2 / final ("9.3.0" receipt).
        write_test_os_receipt(&nw_dir, nw_id, "system.dsk", "9.3.0");
        assert_eq!(
            vm_window_title_for_profile(&base_profile, &nw_dir, None),
            "SheepStation OS 9.3 \u{2014} Aurora 9.3"
        );
        assert_eq!(
            dock_os_version_for_profile(&base_profile, &nw_dir),
            "SheepStation OS 9.3"
        );

        // 3. Baseline guard parity: require_upgrade_baseline failing rejects the receipt.
        let mut wrong_target = base_profile.clone();
        wrong_target.os_target = Some("macos904".into());
        assert_eq!(crate::commands::os93::installed_version_in(&wrong_target, &nw_dir), None);

        let mut wrong_gestalt = base_profile.clone();
        wrong_gestalt.os_version = Some("Mac OS 9.0.4".into());
        assert_eq!(crate::commands::os93::installed_version_in(&wrong_gestalt, &nw_dir), None);
        assert_eq!(
            vm_window_title_for_profile(&wrong_gestalt, &nw_dir, None),
            "Mac OS 9.0.4 \u{2014} Aurora 9.3"
        );
        assert_eq!(dock_os_version_for_profile(&wrong_gestalt, &nw_dir), "Mac OS 9.0.4");

        let mut not_installed = base_profile.clone();
        not_installed.newworld_boot_role = Some(crate::vm::NEWWORLD_BOOT_INSTALLER.into());
        assert_eq!(crate::commands::os93::installed_version_in(&not_installed, &nw_dir), None);

        // 4. Partial / deferred setup suppresses OS 9.3 receipt across title and Dock.
        let mut setup_active = base_profile.clone();
        setup_active.os93_setup = Some(crate::vm::Os93Setup::Incomplete);
        assert_eq!(crate::commands::os93::installed_version_in(&setup_active, &nw_dir), None);
        assert_eq!(
            vm_window_title_for_profile(&setup_active, &nw_dir, None),
            "Mac OS 9.2.2 \u{2014} Aurora 9.3"
        );
        assert_eq!(dock_os_version_for_profile(&setup_active, &nw_dir), "Mac OS 9.2.2");

        let mut setup_deferred = base_profile.clone();
        setup_deferred.os93_setup_deferred = true;
        assert_eq!(crate::commands::os93::installed_version_in(&setup_deferred, &nw_dir), None);
        assert_eq!(
            vm_window_title_for_profile(&setup_deferred, &nw_dir, None),
            "Mac OS 9.2.2 \u{2014} Aurora 9.3"
        );
        assert_eq!(dock_os_version_for_profile(&setup_deferred, &nw_dir), "Mac OS 9.2.2");

        // 5. Post-backup-restore rollback: disk changed to restored 9.2.2 image falls back cleanly.
        let mut restored = base_profile.clone();
        restored.system_disk = Some(restored_disk_path.to_string_lossy().into_owned());
        assert_eq!(crate::commands::os93::installed_version_in(&restored, &nw_dir), None);
        assert_eq!(
            vm_window_title_for_profile(&restored, &nw_dir, None),
            "Mac OS 9.2.2 \u{2014} Aurora 9.3"
        );
        assert_eq!(dock_os_version_for_profile(&restored, &nw_dir), "Mac OS 9.2.2");

        // 6. Classic Faithful 9.2.2, OldWorld 8.6, and pre-boot os_version: None preservation.
        let classic_dir = lib.join("classic-922");
        fs::create_dir_all(&classic_dir).unwrap();
        let classic = profile_from_json(serde_json::json!({
            "id": "classic-922",
            "name": "Faithful 9.2.2",
            "machine_target": "newworld",
            "os_version": "Mac OS 9.2.2"
        }));
        assert_eq!(
            vm_window_title_for_profile(&classic, &classic_dir, None),
            "Mac OS 9.2.2 \u{2014} Faithful 9.2.2"
        );
        assert_eq!(dock_os_version_for_profile(&classic, &classic_dir), "Mac OS 9.2.2");

        let mut oldworld = profile_from_json(serde_json::json!({
            "id": "ow-86",
            "name": "Performa 8.6",
            "machine_target": "oldworld",
            "os_version": "Mac OS 8.6"
        }));
        let ow_dir = lib.join("ow-86");
        fs::create_dir_all(&ow_dir).unwrap();
        assert_eq!(
            vm_window_title_for_profile(&oldworld, &ow_dir, None),
            "Mac OS 8.6 \u{2014} Performa 8.6"
        );
        assert_eq!(dock_os_version_for_profile(&oldworld, &ow_dir), "Mac OS 8.6");

        oldworld.os_version = None;
        assert_eq!(vm_window_title_for_profile(&oldworld, &ow_dir, None), "Performa 8.6");
        assert_eq!(dock_os_version_for_profile(&oldworld, &ow_dir), "Mac OS 8");

        let mut nw_preboot = classic.clone();
        nw_preboot.os_version = None;
        assert_eq!(vm_window_title_for_profile(&nw_preboot, &classic_dir, None), "Faithful 9.2.2");
        assert_eq!(dock_os_version_for_profile(&nw_preboot, &classic_dir), "Mac OS 9");
    });

    let _ = fs::remove_dir_all(&base);
}

#[test]
fn mcp_window_title_for_profile_formats_os93_across_all_control_states() {
    let base = std::env::temp_dir().join(format!(
        "ss-mcp-os93-title-{}-{}",
        std::process::id(),
        std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_nanos()
    ));
    let lib = base.join("library");
    let vm_id = "mcp-93";
    let vm_dir = lib.join(vm_id);
    fs::create_dir_all(&vm_dir).unwrap();
    let disk_path = vm_dir.join("system.dsk");
    fs::write(&disk_path, b"disk").unwrap();

    let profile = profile_from_json(serde_json::json!({
        "id": vm_id,
        "name": "Studio Mac",
        "machine_target": "newworld",
        "storage_topology": crate::vm::NEWWORLD_STORAGE_NATIVE_SEPARATE_V1,
        "system_disk": disk_path.to_string_lossy(),
        "newworld_boot_role": crate::vm::NEWWORLD_BOOT_INSTALLED,
        "os_target": "macos922",
        "os_version": "Mac OS 9.2.2",
        "machine_capability": "enhanced"
    }));

    vm::test_with_library_root(&lib, || {
        write_test_os_receipt(&vm_dir, vm_id, "system.dsk", "9.3");

        assert_eq!(
            crate::commands::mcp::mcp_window_title_for_profile(&profile, &vm_dir, None),
            "SheepStation OS 9.3 Beta 1 \u{2014} Studio Mac"
        );

        let active = crate::mcp::control::McpControlStatus {
            vm_id: vm_id.into(),
            active: true,
            client_id: "c1".into(),
            client_name: "Claude Desktop".into(),
            paused_by_user: false,
            manually_paused: false,
            paused_reason: None,
        };
        assert_eq!(
            crate::commands::mcp::mcp_window_title_for_profile(&profile, &vm_dir, Some(&active)),
            "SheepStation OS 9.3 Beta 1 \u{2014} Studio Mac [Remote Control: Claude Desktop]"
        );

        let paused_with_client = crate::mcp::control::McpControlStatus {
            paused_by_user: true,
            manually_paused: true,
            paused_reason: Some("User moved mouse".into()),
            ..active.clone()
        };
        assert_eq!(
            crate::commands::mcp::mcp_window_title_for_profile(
                &profile,
                &vm_dir,
                Some(&paused_with_client),
            ),
            "SheepStation OS 9.3 Beta 1 \u{2014} Studio Mac [Remote Control Paused: Claude Desktop]"
        );

        let orphaned_pause = crate::mcp::control::McpControlStatus {
            active: false,
            client_id: String::new(),
            client_name: String::new(),
            paused_by_user: true,
            manually_paused: true,
            paused_reason: Some("User clicked pause".into()),
            vm_id: vm_id.into(),
        };
        assert_eq!(
            crate::commands::mcp::mcp_window_title_for_profile(
                &profile,
                &vm_dir,
                Some(&orphaned_pause),
            ),
            "SheepStation OS 9.3 Beta 1 \u{2014} Studio Mac [Remote Control Paused]"
        );
    });

    let _ = fs::remove_dir_all(&base);
}

#[cfg(unix)]
#[test]
fn live_rename_on_os93_updates_sdl3_window_title_and_preserves_gestalt_baseline() {
    use std::io::{Read, Write};
    use std::os::unix::net::UnixListener;

    let base = std::env::temp_dir().join(format!(
        "ss-os93-rename-{}-{}",
        std::process::id(),
        std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_nanos()
    ));
    let socket_path =
        std::path::PathBuf::from(format!("/tmp/ns-os93-rename-{}.sock", std::process::id()));
    let _ = fs::remove_dir_all(&base);
    let _ = fs::remove_file(&socket_path);
    struct Cleanup(std::path::PathBuf, std::path::PathBuf);
    impl Drop for Cleanup {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.0);
            let _ = fs::remove_file(&self.1);
        }
    }
    let _cleanup = Cleanup(base.clone(), socket_path.clone());

    let lib = base.join("library");
    let vm_id = "rename-93";
    let vm_dir = lib.join(vm_id);
    fs::create_dir_all(&vm_dir).unwrap();
    let disk_path = vm_dir.join("system.dsk");
    fs::write(&disk_path, b"disk").unwrap();

    let profile = profile_from_json(serde_json::json!({
        "id": vm_id,
        "name": "Original 9.3",
        "machine_target": "newworld",
        "storage_topology": crate::vm::NEWWORLD_STORAGE_NATIVE_SEPARATE_V1,
        "system_disk": disk_path.to_string_lossy(),
        "newworld_boot_role": crate::vm::NEWWORLD_BOOT_INSTALLED,
        "os_target": "macos922",
        "os_version": "Mac OS 9.2.2",
        "machine_capability": "enhanced"
    }));
    fs::write(
        lib.join("vms.json"),
        serde_json::to_vec(&vec![profile]).unwrap(),
    )
    .unwrap();
    write_test_os_receipt(&vm_dir, vm_id, "system.dsk", "9.3");

    let listener = UnixListener::bind(&socket_path).unwrap();
    fs::write(
        vm_dir.join("rpc_socket"),
        socket_path.to_string_lossy().as_bytes(),
    )
    .unwrap();

    vm::test_with_library_root(&lib, || {
        let state = tests::test_app_state();
        let child = std::process::Command::new("/bin/sh")
            .args(["-c", "exit 0"])
            .spawn()
            .unwrap();
        let lease = vm::lock_storage(vm_id).unwrap();
        state.running.lock().unwrap().insert(
            vm_id.to_string(),
            RunningVm {
                child,
                startup_sound: None,
                console_transport: crate::vm::ConsoleTransport::Sdl3,
                launched_at_ms: 0,
                run_id: Arc::new(AtomicU64::new(1)),
                rpc: None,
                rpc_borrowed: false,
                managed_by_sheep: false,
                rom_selection: None,
                _companion: None,
                os93_companion: None,
                unclassic_disk_attached: false,
                guest_services: None,
                _storage_lock: lease,
                env_vars: None,
                resolved_machine_type: None,
                resolved_machine_capability: Some("enhanced".to_string()),
                guest_vm_runtime_status: Arc::new(Mutex::new(GuestVmRuntimeStatus::default())),
                launch_queue: Arc::new(Mutex::new(LaunchQueueState::default())),
                shutdown_watch: Arc::new(Mutex::new(
                    crate::shutdown_watch::ShutdownWatch::default(),
                )),
                thumbnail_stop: ThumbnailStopSignal::new(),
                reader_thread: None,
                event_thread: None,
                thumbnail_thread: None,
                printer_watcher: None,
                pending_restore_swap_guard: None,
                log_path: None,
            },
        );

        let server = std::thread::spawn(move || {
            let (mut stream, _) = listener.accept().unwrap();
            let mut captured: Vec<(i32, String)> = Vec::new();
            for _ in 0..2 {
                let mut hdr = [0u8; 16];
                if stream.read_exact(&mut hdr).is_err() {
                    break;
                }
                let method = i32::from_be_bytes(hdr[4..8].try_into().unwrap());
                let len = i32::from_be_bytes(hdr[12..16].try_into().unwrap()) as usize;
                let mut buf = vec![0u8; len];
                stream.read_exact(&mut buf).unwrap();
                let mut end = [0u8; 4];
                stream.read_exact(&mut end).unwrap();
                captured.push((method, String::from_utf8(buf).unwrap()));
                stream.write_all(&(-3002i32).to_be_bytes()).unwrap();
            }
            captured
        });

        update_vm_setting_for_state(vm_id, "name", "Renamed Mac", &state).unwrap();
        let mut rv = state.running.lock().unwrap().remove(vm_id).unwrap();
        let _ = rv.child.wait();
        drop(rv);

        let calls = server.join().unwrap();
        assert_eq!(
            calls.first(),
            Some(&(
                rpc_client::METHOD_SET_WINDOW_TITLE,
                "SheepStation OS 9.3 Beta 1 \u{2014} Renamed Mac".to_string()
            ))
        );
        assert_eq!(
            calls.get(1),
            Some(&(
                rpc_client::METHOD_SYNC_GUEST_NAME,
                "Renamed Mac".to_string()
            ))
        );

        let updated = vm::get_profile(vm_id).unwrap();
        assert_eq!(updated.name, "Renamed Mac");
        assert_eq!(updated.os_version.as_deref(), Some("Mac OS 9.2.2"));
    });
}
