//! Fault tests of the real publication/orchestration/helper seams, using private synthetic files.
use super::*;

fn temp(name: &str) -> PathBuf {
    let dir = std::env::temp_dir().join(format!("ss-su-recovery-{name}-{}-{}", std::process::id(),
        std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos()));
    std::fs::create_dir_all(&dir).unwrap();
    dir
}
fn plan() -> serde_json::Value {
    serde_json::json!({"schema":1,"binding":{"image":[1,2,3]},
        "before":"0000c000004007ea000b00060012002900180006",
        "after":"0000c000000007ea000b00060012002900180006"})
}
#[test]
fn prepare_is_durable_before_apply_and_original_survives_completion_failure() {
    let dir = temp("intent");
    let calls = std::cell::RefCell::new(Vec::new());
    let result = edit_operation(&pending_journey_receipt("t"), "m", &dir.join("M.dsk"),
        |action, expected| {
            calls.borrow_mut().push(action.to_string());
            if action == "prepare" { return Ok(serde_json::json!({"plan":plan()})); }
            let saved = load_receipt(&dir).unwrap().unwrap();
            assert_eq!(saved.state, STATE_PREPARED);
            assert_eq!(saved.operation.as_ref(), expected);
            assert_eq!(saved.before_record.as_deref(), plan()["before"].as_str());
            Ok(serde_json::json!({"state":"disabled"}))
        },
        |r| {
            if r.state == STATE_DISABLED { return Err("injected final publication".into()); }
            save_receipt(&dir, r)
        });
    assert!(result.is_err());
    assert_eq!(*calls.borrow(), vec!["prepare", "apply"]);
    let saved = load_receipt(&dir).unwrap().unwrap();
    assert_eq!(saved.state, STATE_PREPARED);
    assert_eq!(saved.before_record.as_deref(), plan()["before"].as_str());
    std::fs::remove_dir_all(dir).unwrap();
}

#[test]
fn every_prepare_publication_fault_prevents_apply_including_postrename_dir_sync() {
    for fault in ["create", "write", "file-sync", "rename", "dir-open", "dir-sync"] {
        let dir = temp(fault);
        PUBLICATION_FAULT.with(|f| *f.borrow_mut() = Some(fault));
        let mut applied = false;
        let result = edit_operation(&pending_journey_receipt("t"), "m", &dir.join("M.dsk"),
            |action, _| {
                if action == "apply" { applied = true; }
                Ok(serde_json::json!({"plan":plan(),"state":"disabled"}))
            }, |r| save_receipt(&dir, r));
        PUBLICATION_FAULT.with(|f| *f.borrow_mut() = None);
        assert!(result.is_err(), "{fault}");
        assert!(!applied, "{fault}");
        if matches!(fault, "dir-open" | "dir-sync") {
            let visible = load_receipt(&dir).unwrap().unwrap();
            assert_eq!(visible.state, STATE_PREPARED);
            assert_eq!(visible.operation, Some(plan()));
        }
        std::fs::remove_dir_all(dir).unwrap();
    }
}

#[test]
fn possible_postwrite_failure_retains_prepared_and_never_becomes_generic_refusal() {
    let dir = temp("possible");
    let r = edit_operation(&pending_journey_receipt("t"), "m", &dir.join("M.dsk"),
        |action, _| if action == "prepare" { Ok(serde_json::json!({"plan":plan()})) }
            else { Err("image fsync or helper reply failed after possible write".into()) },
        |r| save_receipt(&dir, r)).unwrap();
    assert_eq!(r.state, STATE_PREPARED);
    assert_eq!(r.before_record.as_deref(), plan()["before"].as_str());
    assert!(!r.detail.as_deref().unwrap().contains("unchanged"));
    std::fs::remove_dir_all(dir).unwrap();
}

#[test]
fn recovery_states_never_authorize_another_silent_edit() {
    // Compile-time source API and the same state predicate used at stop; even later exact
    // after-image observations must not turn terminal unresolved into another prepare/apply.
    let mut r = pending_journey_receipt("t");
    let mut p: crate::vm::VmProfile = serde_json::from_value(serde_json::json!({
        "id":"m","name":"M","rom_path":"","ram_mb":256,"disk_paths":[],"cd_path":"","screen":"win/800/600","machine_target":"newworld"
    })).unwrap();
    p.storage_topology = Some(crate::vm::NEWWORLD_STORAGE_NATIVE_SEPARATE_V1.into());
    p.newworld_boot_role = Some(crate::vm::NEWWORLD_BOOT_INSTALLED.into());
    p.installer_media = Some("922.iso".into());
    assert!(journey_step_due(&p, Some(&r)));
    for state in [STATE_PREPARED, STATE_UNRESOLVED, STATE_NOT_APPLIED] {
        r.state = state.into();
        assert!(!journey_step_due(&p, Some(&r)), "{state}");
    }
}

#[test]
fn malformed_receipts_do_not_authorize_edit_or_panic_on_unicode() {
    let dir = temp("invalid");
    for body in [r#"{"schema":99,"state":"pending","origin":"install-journey","updatedAt":""}"#,
        r#"{"schema":2,"state":"mystery","origin":"install-journey","updatedAt":""}"#] {
        std::fs::write(receipt_path(&dir), body).unwrap();
        assert!(load_receipt(&dir).is_err());
    }
    let bad = serde_json::json!({"ok":true,"receipt":{"before":"☃".repeat(13)+"x", "after":"0".repeat(40)}});
    assert!(matches!(parse_tool_output(true, &bad.to_string()), EditOutcome::Refused { .. }));
    std::fs::remove_dir_all(dir).unwrap();
}

fn profile(id: &str, image: &Path) -> crate::vm::VmProfile {
    let mut p: crate::vm::VmProfile = serde_json::from_value(serde_json::json!({
        "id":id,"name":"M","rom_path":"","ram_mb":256,"disk_paths":[image.to_str().unwrap()],
        "cd_path":"","screen":"win/800/600","machine_target":"newworld"
    })).unwrap();
    p.system_disk = Some(image.to_string_lossy().into());
    p.storage_topology = Some(crate::vm::NEWWORLD_STORAGE_NATIVE_SEPARATE_V1.into());
    p.newworld_boot_role = Some(crate::vm::NEWWORLD_BOOT_INSTALLED.into());
    p.installer_media = Some("922.iso".into());
    p
}
pub(super) fn image(path: &Path) {
    let fixture = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../SheepShaver/e2e/tests/gsu_transaction_fixture.py");
    assert!(std::process::Command::new(crate::python_runtime::interpreter()).arg(fixture).arg(path)
        .output().unwrap().status.success());
}
#[test]
fn recovery_of_real_helper_failures_is_terminal_before_guest_execution() {
    crate::manifest_store::test_run_isolated_fork_control(
        "software_update::recovery_tests::recovery_of_real_helper_failures_isolated_worker");
}
#[test]
#[ignore = "isolated storage-lease and subprocess custody fixture"]
fn recovery_of_real_helper_failures_isolated_worker() {
    let root = temp("real");
    crate::vm::test_with_library_root(&root, || {
        let id = "recovery";
        let dir = crate::vm::vm_dir_for(id);
        std::fs::create_dir_all(&dir).unwrap();
        let disk = dir.join("M.dsk");
        image(&disk);
        let p = profile(id, &disk);
        crate::vm::save_test_manifest(&[p.clone()]).unwrap();
        let lease = crate::vm::lock_storage(id).unwrap();
        // Real apply succeeds, but the simulated supervisor loses its reply after mutation.
        let r = edit_operation(&pending_journey_receipt("t"), id, &disk,
            |action, plan| {
                let v = run_operation(action, &disk, plan, &lease, &dir)?;
                if action == "apply" { Err("reply lost after actual write".into()) } else { Ok(v) }
            }, |r| save_receipt(&dir, r)).unwrap();
        assert_eq!(r.state, STATE_PREPARED);
        recover_before_start(id, &lease).unwrap();
        let complete = load_receipt(&dir).unwrap().unwrap();
        assert_eq!(complete.state, STATE_DISABLED);
        assert_eq!(complete.before_record, r.before_record);
        // New private operation, interrupted BEFORE its real write: recovery must not apply it.
        image(&disk);
        let r = edit_operation(&pending_journey_receipt("t"), id, &disk,
            |action, plan| if action == "prepare" { run_operation(action, &disk, plan, &lease, &dir) }
                else { Err("interrupted before write".into()) }, |r| save_receipt(&dir, r)).unwrap();
        let before = std::fs::read(&disk).unwrap();
        recover_before_start(id, &lease).unwrap();
        assert_eq!(load_receipt(&dir).unwrap().unwrap().state, STATE_NOT_APPLIED);
        assert_eq!(std::fs::read(&disk).unwrap(), before);
        // A changed unrelated record byte on the SAME inode is terminal unresolved.
        // Keeping the binding valid makes later exact-after guest bytes a load-bearing test.
        save_receipt(&dir, &r).unwrap();
        let original = hex_record(r.before_record.as_ref().unwrap());
        let mut changed = std::fs::read(&disk).unwrap();
        let at = changed.windows(20).position(|w| w == original.as_slice()).unwrap();
        changed[at + 19] ^= 1;
        std::fs::write(&disk, changed).unwrap();
        PUBLICATION_FAULT.with(|f| *f.borrow_mut() = Some("dir-sync"));
        assert!(recover_before_start(id, &lease).is_err(), "classification not durable: defer launch");
        PUBLICATION_FAULT.with(|f| *f.borrow_mut() = None);
        recover_before_start(id, &lease).unwrap();
        let unresolved = load_receipt(&dir).unwrap().unwrap();
        assert_eq!(unresolved.state, STATE_UNRESOLVED);
        assert_eq!(unresolved.operation, r.operation);
        // Simulated later guest bytes match AFTER, then disappear entirely: neither can certify
        // the old edit. Terminal recovery performs no image observation or new helper operation.
        let mut later = std::fs::read(&disk).unwrap();
        later[at..at + 20].copy_from_slice(&hex_record(r.after_record.as_ref().unwrap()));
        std::fs::write(&disk, later).unwrap();
        recover_before_start(id, &lease).unwrap();
        assert_eq!(load_receipt(&dir).unwrap(), Some(unresolved.clone()), "guest bytes cannot certify completion");
        std::fs::remove_file(&disk).unwrap();
        recover_before_start(id, &lease).unwrap();
        assert_eq!(load_receipt(&dir).unwrap(), Some(unresolved));
        assert!(!journey_step_due(&p, load_receipt(&dir).unwrap().as_ref()));
    });
    std::fs::remove_dir_all(root).unwrap();
    crate::manifest_store::test_fork_control_complete();
}
fn hex_record(s: &str) -> Vec<u8> {
    (0..s.len()).step_by(2).map(|i| u8::from_str_radix(&s[i..i+2], 16).unwrap()).collect()
}

#[test]
fn helper_keeps_the_same_lease_after_supervisor_death() {
    crate::manifest_store::test_run_isolated_fork_control(
        "software_update::recovery_tests::helper_lifetime_isolated_worker");
}
#[test]
#[ignore = "isolated supervisor/helper storage-lease custody fixture"]
fn helper_lifetime_isolated_worker() {
    let root = temp("custody");
    crate::vm::test_with_library_root(&root, || {
        let dir = crate::vm::vm_dir_for("custody");
        std::fs::create_dir_all(&dir).unwrap();
        let disk = dir.join("M.dsk");
        image(&disk);
        crate::vm::save_test_manifest(&[profile("custody", &disk)]).unwrap();
        let actual = script_path().unwrap();
        let wrapper = root.join("paused-helper.py");
        let ready = root.join("ready");
        let go = root.join("go");
        let done = root.join("done");
        // The wrapper executes the REAL helper with the inherited fd; it pauses only at apply,
        // after descriptor validation. It never creates or substitutes another storage lock.
        let py = format!(r#"import runpy, os, time, sys
from pathlib import Path
m = runpy.run_path({actual:?})
real = m['main'].__globals__['transaction']
def paused(*args, **kwargs):
    if args[1] == 'apply':
        Path({ready:?}).touch()
        deadline = time.monotonic() + 8
        while not Path({go:?}).exists() and time.monotonic() < deadline: time.sleep(.01)
    try:
        return real(*args, **kwargs)
    finally:
        if args[1] == 'apply': Path({done:?}).touch()
m['main'].__globals__['transaction'] = paused
if sys.argv[1] == 'apply': sys.stdout = open(os.devnull, 'w')
raise SystemExit(m['main']())
"#, actual=actual.to_str().unwrap(), ready=ready.to_str().unwrap(), go=go.to_str().unwrap(), done=done.to_str().unwrap());
        std::fs::write(&wrapper, py).unwrap();
        let mut supervisor = std::process::Command::new(std::env::current_exe().unwrap())
            .args(["--ignored", "--exact", "software_update::recovery_tests::lease_supervisor_worker", "--nocapture"])
            .env("SS_SU_CUSTODY_ROOT", &root).env("SS_SU_CUSTODY_SCRIPT", &wrapper)
            .spawn().unwrap();
        assert_eq!(supervisor.wait().unwrap().code(), Some(91));
        assert!(ready.exists(), "actual helper reached its mutation seam");
        assert!(crate::vm::lock_storage("custody").is_err(), "helper must retain the supervisor's lease");
        std::fs::write(&go, b"go").unwrap();
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(10);
        let lease = loop {
            if done.exists() {
                if let Ok(lease) = crate::vm::lock_storage("custody") { break lease; }
            }
            assert!(std::time::Instant::now() < deadline, "helper did not finish and release");
            std::thread::sleep(std::time::Duration::from_millis(10));
        };
        recover_before_start("custody", &lease).unwrap();
        assert_eq!(load_receipt(&dir).unwrap().unwrap().state, STATE_DISABLED);
    });
    std::fs::remove_dir_all(root).unwrap();
    crate::manifest_store::test_fork_control_complete();
}
#[test]
#[ignore = "owned subprocess exits deliberately; only its custody test invokes it"]
fn lease_supervisor_worker() {
    let root = PathBuf::from(std::env::var_os("SS_SU_CUSTODY_ROOT").unwrap());
    let script = PathBuf::from(std::env::var_os("SS_SU_CUSTODY_SCRIPT").unwrap());
    crate::vm::test_with_library_root(&root, || {
        TEST_SCRIPT.with(|p| *p.borrow_mut() = Some(script));
        let dir = crate::vm::vm_dir_for("custody");
        let disk = dir.join("M.dsk");
        let lease = crate::vm::lock_storage("custody").unwrap();
        let ready = root.join("ready");
        std::thread::spawn(move || {
            let deadline = std::time::Instant::now() + std::time::Duration::from_secs(10);
            while !ready.exists() {
                if std::time::Instant::now() >= deadline { std::process::exit(92); }
                std::thread::sleep(std::time::Duration::from_millis(10));
            }
            // Abrupt owned-process exit: no Rust destructors run, just as supervisor death.
            std::process::exit(91);
        });
        let _ = edit_operation(&pending_journey_receipt("t"), "custody", &disk,
            |action, plan| run_operation(action, &disk, plan, &lease, &dir), |r| save_receipt(&dir, r));
        panic!("supervisor must exit while the actual helper survives");
    });
}
