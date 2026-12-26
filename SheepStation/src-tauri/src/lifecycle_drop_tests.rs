//! Discriminating host-side regression tests for Issue #205 Section 6 &
//! review/205-roadmap section 3:
//! 1. Double-open during startup, quit, single shutdown, and lease reacquisition;
//!    single writable owner across canonical, symlink, and non-canonical/relative
//!    path spellings of the same bundle path.
//! 2. File drop cancel / retarget before import with zero writes on cancel,
//!    one complete copy to the final eligible target, and running-disk restrictions.
//! 3. Stale Guest Tools startup-disc cleanup race paused before the checked RPC.

use std::collections::{HashMap, HashSet};
use std::fs;
use std::io::{Read, Write};
use std::os::unix::net::{UnixListener, UnixStream};
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::{AtomicBool, AtomicU64, AtomicUsize, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, SystemTime, UNIX_EPOCH};

use crate::boot_admission::LaunchQueueState;
use crate::commands::optical::retire_startup_disc_for_state;
use crate::commands::volumes::{
    drop_files_on_volume_for_state, ensure_drop_allowed, with_host_write_window,
};
use crate::nvram_ownership::TransitionLease;
use crate::rpc_client;
use crate::supervisor::{
    stop_running_vms_for_quit, try_begin_app_quit_if_idle, AppState, GuestVmRuntimeStatus,
    LaunchReservationGuard, RunningVm, ThumbnailStopSignal,
};
use crate::vm::{self, VmProfile, WritableVolume};

struct TempDir {
    path: PathBuf,
}

impl TempDir {
    fn new(prefix: &str) -> Self {
        let nanos = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap_or_default()
            .as_nanos();
        let path = std::env::temp_dir().join(format!("{prefix}-{}-{nanos}", std::process::id()));
        let _ = fs::remove_dir_all(&path);
        fs::create_dir_all(&path).expect("create temp dir");
        Self { path }
    }
}

impl Drop for TempDir {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.path);
    }
}

struct TempSocket {
    path: PathBuf,
}

impl TempSocket {
    fn new(prefix: &str) -> Self {
        let nanos = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap_or_default()
            .as_nanos();
        let path = PathBuf::from(format!("/tmp/{prefix}-{}-{nanos}.sock", std::process::id()));
        let _ = fs::remove_file(&path);
        Self { path }
    }
}

impl Drop for TempSocket {
    fn drop(&mut self) {
        let _ = fs::remove_file(&self.path);
    }
}

fn test_app_state() -> AppState {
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

fn make_running_vm(child: std::process::Child, lease: vm::StorageLock, run_id: u64) -> RunningVm {
    RunningVm {
        child,
        startup_sound: None,
        console_transport: vm::ConsoleTransport::Sdl3,
        launched_at_ms: 0,
        run_id: Arc::new(AtomicU64::new(run_id)),
        rpc: None,
        rpc_borrowed: false,
        managed_by_sheep: false,
        rom_selection: None,
        _companion: None,
        unclassic_disk_attached: false,
        guest_services: None,
        _storage_lock: lease,
        env_vars: None,
        resolved_machine_type: None,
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
    }
}

fn read_rpc_i32(stream: &mut UnixStream) -> std::io::Result<i32> {
    let mut buf = [0u8; 4];
    stream.read_exact(&mut buf)?;
    Ok(i32::from_be_bytes(buf))
}

fn write_rpc_i32(stream: &mut UnixStream, value: i32) -> std::io::Result<()> {
    stream.write_all(&value.to_be_bytes())
}

fn write_rpc_string_reply(stream: &mut UnixStream, payload: &str) -> std::io::Result<()> {
    write_rpc_i32(stream, rpc_client::RPC_MESSAGE_REPLY)?;
    write_rpc_i32(stream, rpc_client::RPC_TYPE_STRING)?;
    write_rpc_i32(stream, payload.len() as i32)?;
    stream.write_all(payload.as_bytes())?;
    write_rpc_i32(stream, rpc_client::RPC_MESSAGE_END)?;
    write_rpc_i32(stream, rpc_client::RPC_MESSAGE_ACK)?;
    stream.flush()
}

fn write_manifest(library: &Path, profiles: &[VmProfile]) {
    let json = serde_json::to_vec_pretty(profiles).expect("serialize manifest");
    fs::write(library.join("vms.json"), json).expect("write vms.json");
}

fn make_in_memory_native_profile(id: &str, name: &str, boot_role: &str) -> VmProfile {
    VmProfile {
        id: id.to_string(),
        name: name.to_string(),
        rom_path: String::new(),
        rom_override: None,
        media_rom: None,
        ram_mb: 256,
        disk_paths: Vec::new(),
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
        created_at: Some("2026-12-26T00:00:00Z".to_string()),
        last_booted: None,
        last_modified: Some("2026-12-26T00:00:00Z".to_string()),
        installer_partition: None,
        installed_partition: None,
        active_boot_partition: None,
        storage_topology: Some(vm::NEWWORLD_STORAGE_NATIVE_SEPARATE_V1.to_string()),
        installer_media: Some("/external/read-only-installer.iso".to_string()),
        system_disk: None,
        runtime_optical_media: None,
        exchange_disk: None,
        exchange_disk_kind: None,
        exchange_disk_import: None,
        newworld_boot_role: Some(boot_role.to_string()),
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
    }
}

fn sample_profile(id: &str, name: &str) -> VmProfile {
    make_in_memory_native_profile(id, name, vm::NEWWORLD_BOOT_INSTALLER)
}

fn sample_volume(
    path: &Path,
    label: &str,
    read_only: bool,
    handover_dir: Option<String>,
    retained_handover_dir: Option<String>,
    host_ownership_uncertain: bool,
) -> WritableVolume {
    WritableVolume {
        path: path.to_string_lossy().into_owned(),
        kind: vm::WRITABLE_VOLUME_WORK_DISK.to_string(),
        label: label.to_string(),
        read_only,
        attach_at_start: true,
        handover_dir,
        retained_handover_dir,
        retained_baseline_sha256: None,
        host_ownership_uncertain,
        source_path: None,
        source_sha256: None,
        bytes: 1024,
        session_only: false,
    }
}

fn pid_alive(pid: u32) -> bool {
    let rc = unsafe { libc::kill(pid as libc::pid_t, 0) };
    if rc == 0 {
        return true;
    }
    std::io::Error::last_os_error().raw_os_error() != Some(libc::ESRCH)
}

#[test]
fn lifecycle_double_open_during_startup_then_quit_and_reacquire() {
    let tmp = TempDir::new("ss205-lifecycle-double-open");
    let library = tmp.path.join("VMs");
    let vm_id = "double-open.sheepvm";
    fs::create_dir_all(library.join(vm_id)).expect("vm dir");
    write_manifest(&library, &[sample_profile(vm_id, "Double Open")]);

    vm::test_with_library_root(&library, || {
        let state = test_app_state();

        // First open starts launching.
        let reservation =
            LaunchReservationGuard::acquire(&state, vm_id).expect("first launch reservation");

        // Double-open during startup must be rejected cleanly with zero second spawn.
        let err = LaunchReservationGuard::acquire(&state, vm_id)
            .err()
            .expect("double-open during startup must fail");
        assert!(err.contains("already starting"), "unexpected error: {err}");

        // Idle quit must refuse while startup is still in flight.
        let idle_err = try_begin_app_quit_if_idle(&state)
            .err()
            .expect("idle quit must refuse while launch is in flight");
        assert_eq!(idle_err, vec![vm_id.to_string()]);
        assert!(!state.app_quitting.load(Ordering::Acquire));

        // Transition startup into exactly one running process holding the storage lease.
        let lease = vm::lock_storage(vm_id).expect("acquire storage lease");
        assert!(
            vm::lock_storage(vm_id).is_err(),
            "second lease while running must fail"
        );
        let child = Command::new("sleep").arg("30").spawn().expect("spawn child");
        let child_pid = child.id();
        state
            .running
            .lock()
            .unwrap()
            .insert(vm_id.to_string(), make_running_vm(child, lease, 1));
        drop(reservation);

        assert_eq!(state.running.lock().unwrap().len(), 1);
        assert!(state.launches_in_flight.lock().unwrap().is_empty());

        // Double-open while already running must also be rejected.
        let running_err = LaunchReservationGuard::acquire(&state, vm_id)
            .err()
            .expect("double-open while running must fail");
        assert!(
            running_err.contains("already running"),
            "unexpected error: {running_err}"
        );

        // Quit shuts down and reaps the single process exactly once.
        stop_running_vms_for_quit(&state, Duration::from_secs(2)).expect("quit shutdown");
        assert!(state.running.lock().unwrap().is_empty());
        assert!(state.launches_in_flight.lock().unwrap().is_empty());
        assert!(!pid_alive(child_pid), "child pid {child_pid} still alive after quit");

        // Lease must be immediately reacquirable after shutdown.
        let reacquired =
            vm::lock_storage(vm_id).expect("storage lease must be reacquirable after quit");
        drop(reacquired);
    });
}

#[test]
// #2681/#2739: acquires close-only TransitionLease and reacquires it; run in a fresh process.
fn storage_lease_path_spellings_enforce_single_writable_owner() {
    crate::manifest_store::test_run_isolated_fork_control(
        "lifecycle_drop_tests::storage_lease_path_spellings_enforce_single_writable_owner_isolated_worker",
    );
}

#[test]
#[ignore = "isolated close-only custody scenario; invoked by its owning wrapper"]
fn storage_lease_path_spellings_enforce_single_writable_owner_isolated_worker() {
    // True relative path child check runs first so it operates on the parent's locked bundle
    // without mutating the test runner's process-global cwd.
    let marker_env = "SS205_REL_LEASE_CHILD";
    if let Ok(bundle_name) = std::env::var(marker_env) {
        let rel_path = Path::new(&bundle_name);
        assert!(rel_path.is_relative());
        let err = TransitionLease::acquire(rel_path)
            .err()
            .expect("relative spelling must contend with canonical owner");
        assert_eq!(err.kind(), std::io::ErrorKind::WouldBlock);
        return;
    }

    let tmp = TempDir::new("ss205-lease-spellings");
    let real_parent = tmp.path.join("real");
    let real_bundle = real_parent.join("owned.sheepvm");
    let sym_parent = tmp.path.join("sym-parent");
    let sym_bundle = tmp.path.join("alias.sheepvm");
    fs::create_dir_all(&real_bundle).expect("create bundle");
    std::os::unix::fs::symlink(&real_parent, &sym_parent).expect("symlink parent");
    std::os::unix::fs::symlink(&real_bundle, &sym_bundle).expect("symlink bundle");

    let canonical = real_bundle.canonicalize().expect("canonical bundle");
    let dot_dot_spelling = real_parent
        .join(".")
        .join("..")
        .join("real")
        .join("owned.sheepvm");
    let via_sym_parent = sym_parent.join("owned.sheepvm");

    let assert_would_block = |res: std::io::Result<TransitionLease>, label: &str| {
        let err = res
            .err()
            .unwrap_or_else(|| panic!("{label} unexpectedly acquired a second writable lease"));
        assert_eq!(
            err.kind(),
            std::io::ErrorKind::WouldBlock,
            "{label}: expected WouldBlock, got {err}"
        );
    };

    let owner = TransitionLease::acquire(&canonical).expect("canonical owner lease");
    assert_would_block(
        TransitionLease::acquire(&sym_bundle),
        "symlink bundle spelling",
    );
    assert_would_block(
        TransitionLease::acquire(&via_sym_parent),
        "symlink parent spelling",
    );
    assert_would_block(
        TransitionLease::acquire(&dot_dot_spelling),
        "dot/dot-dot non-canonical spelling",
    );
    drop(owner);

    // After release, acquiring through the symlink spelling succeeds and blocks canonical.
    let sym_owner = TransitionLease::acquire(&sym_bundle).expect("symlink lease after release");
    assert_would_block(
        TransitionLease::acquire(&canonical),
        "canonical spelling while symlink holds lease",
    );
    drop(sym_owner);

    // Spawn child with cwd = real_parent and relative path "owned.sheepvm".
    let held_for_child = TransitionLease::acquire(&canonical).expect("canonical lease for child");
    let status = Command::new(std::env::current_exe().expect("current_exe"))
        .args([
            "--ignored",
            "--exact",
            "lifecycle_drop_tests::storage_lease_path_spellings_enforce_single_writable_owner_isolated_worker",
            "--nocapture",
        ])
        .current_dir(&real_parent)
        .env(marker_env, "owned.sheepvm")
        .status()
        .expect("spawn relative-lease child");
    assert!(
        status.success(),
        "relative path spelling child failed: {status}"
    );
    drop(held_for_child);

    // Reacquirable after final drop.
    let _final_lease = TransitionLease::acquire(&canonical).expect("reacquire final lease");
    crate::manifest_store::test_fork_control_complete();
}

#[test]
fn file_drop_running_disk_restrictions_and_invalid_inputs_leave_zero_writes() {
    let tmp = TempDir::new("ss205-drop-restrictions");
    let library = tmp.path.join("VMs");
    let vm_id = "drop-test.sheepvm";
    let vm_dir = library.join(vm_id);
    fs::create_dir_all(&vm_dir).expect("vm dir");

    let ro_disk = vm_dir.join("ro.dsk");
    let handover_disk = vm_dir.join("handover.dsk");
    let recovery_disk = vm_dir.join("recovery.dsk");
    let rw_disk = vm_dir.join("rw.dsk");
    for (p, tag) in [
        (&ro_disk, b"ro-original".as_slice()),
        (&handover_disk, b"ho-original".as_slice()),
        (&recovery_disk, b"rec-original".as_slice()),
        (&rw_disk, b"rw-original".as_slice()),
    ] {
        fs::write(p, tag).expect("write disk fixture");
    }

    let src_dir = tmp.path.join("sources");
    fs::create_dir_all(&src_dir).expect("src dir");
    let good_file = src_dir.join("ReadMe.txt");
    let dup_file_dir = src_dir.join("alt");
    fs::create_dir_all(&dup_file_dir).expect("alt dir");
    let dup_file = dup_file_dir.join("readme.txt");
    let sub_dir = src_dir.join("folder");
    fs::create_dir_all(&sub_dir).expect("sub dir");
    fs::write(&good_file, b"payload-1").expect("good file");
    fs::write(&dup_file, b"payload-2").expect("dup file");

    let handover_folder = tmp.path.join("handover-folder");
    let recovery_folder = tmp.path.join("recovery-folder");
    fs::create_dir_all(&handover_folder).expect("handover folder");
    fs::create_dir_all(&recovery_folder).expect("recovery folder");

    let ro_vol = sample_volume(&ro_disk, "Read Only", true, None, None, false);
    let ho_vol = sample_volume(
        &handover_disk,
        "Handed Over",
        false,
        Some(handover_folder.to_string_lossy().into_owned()),
        None,
        false,
    );
    let rec_vol = sample_volume(
        &recovery_disk,
        "Recovery",
        false,
        None,
        Some(recovery_folder.to_string_lossy().into_owned()),
        true,
    );
    let rw_vol = sample_volume(&rw_disk, "Work Disk", false, None, None, false);

    assert!(ensure_drop_allowed(&ro_vol).unwrap_err().contains("read-only"));
    assert!(ensure_drop_allowed(&ho_vol)
        .unwrap_err()
        .contains("open on this computer"));
    assert!(ensure_drop_allowed(&rec_vol)
        .unwrap_err()
        .contains("saved host changes"));
    assert!(ensure_drop_allowed(&rw_vol).is_ok());

    let mut profile = sample_profile(vm_id, "Drop Test");
    profile.writable_volumes = vec![ro_vol, ho_vol, rec_vol, rw_vol];
    write_manifest(&library, &[profile]);

    vm::test_with_library_root(&library, || {
        let state = test_app_state();
        let file_arg = vec![good_file.to_string_lossy().into_owned()];

        // Running-disk restrictions must reject before staging or touching any image.
        for disk in [&ro_disk, &handover_disk, &recovery_disk] {
            let err = drop_files_on_volume_for_state(
                vm_id,
                &disk.to_string_lossy(),
                &file_arg,
                &state,
            )
            .expect_err("restricted disk must refuse drop");
            assert!(!err.is_empty());
        }

        // Empty list, directory, and case-insensitive collision must reject cleanly.
        assert!(
            drop_files_on_volume_for_state(vm_id, &rw_disk.to_string_lossy(), &[], &state)
                .is_err()
        );
        assert!(drop_files_on_volume_for_state(
            vm_id,
            &rw_disk.to_string_lossy(),
            &[sub_dir.to_string_lossy().into_owned()],
            &state,
        )
        .is_err());
        assert!(drop_files_on_volume_for_state(
            vm_id,
            &rw_disk.to_string_lossy(),
            &[
                good_file.to_string_lossy().into_owned(),
                dup_file.to_string_lossy().into_owned(),
            ],
            &state,
        )
        .is_err());

        // Zero writes on all images and zero leaked .volume-drop-* staging dirs.
        assert_eq!(fs::read(&ro_disk).unwrap(), b"ro-original");
        assert_eq!(fs::read(&handover_disk).unwrap(), b"ho-original");
        assert_eq!(fs::read(&recovery_disk).unwrap(), b"rec-original");
        assert_eq!(fs::read(&rw_disk).unwrap(), b"rw-original");
        let leftovers: Vec<_> = fs::read_dir(&vm_dir)
            .unwrap()
            .filter_map(|e| e.ok())
            .filter(|e| e.file_name().to_string_lossy().starts_with(".volume-drop-"))
            .collect();
        assert!(leftovers.is_empty(), "leaked staging dirs: {leftovers:?}");
    });
}

#[test]
fn file_drop_cancel_and_retarget_write_only_final_eligible_target() {
    let tmp = TempDir::new("ss205-drop-retarget");
    let sock = TempSocket::new("ss205-drop-rpc");
    let library = tmp.path.join("VMs");
    let vm_id = "drop-rpc.sheepvm";
    let vm_dir = library.join(vm_id);
    fs::create_dir_all(&vm_dir).expect("vm dir");
    write_manifest(&library, &[sample_profile(vm_id, "Drop RPC")]);
    fs::write(
        vm_dir.join("rpc_socket"),
        sock.path.to_string_lossy().as_bytes(),
    )
    .expect("rpc_socket");

    let target_a = tmp.path.join("target-a.dsk");
    let target_b = tmp.path.join("target-b.dsk");
    fs::write(&target_a, b"target-a-original").expect("write target a");
    fs::write(&target_b, b"target-b-original").expect("write target b");
    let payload = b"complete-drop-payload-\x00-\r\n-end";
    let source = tmp.path.join("source.bin");
    fs::write(&source, payload).expect("write source");

    let target_a_str = target_a.to_string_lossy().into_owned();
    let target_b_str = target_b.to_string_lossy().into_owned();

    let open_calls = Arc::new(Mutex::new(Vec::<String>::new()));
    let close_calls = Arc::new(Mutex::new(Vec::<String>::new()));
    let open_srv = Arc::clone(&open_calls);
    let close_srv = Arc::clone(&close_calls);
    let busy_path = target_a_str.clone();
    let listener = UnixListener::bind(&sock.path).expect("bind mock rpc");

    let server = std::thread::spawn(move || {
        let (mut stream, _) = listener.accept().expect("accept");
        // Expect 3 RPCs: WINDOW_OPEN(target_a -> busy), WINDOW_OPEN(target_b -> ok),
        // WINDOW_CLOSE(target_b -> ok).
        for _ in 0..3 {
            let start = match read_rpc_i32(&mut stream) {
                Ok(v) => v,
                Err(_) => break,
            };
            assert_eq!(start, rpc_client::RPC_MESSAGE_START);
            let method = read_rpc_i32(&mut stream).expect("method");
            assert_eq!(read_rpc_i32(&mut stream).expect("str tag"), rpc_client::RPC_TYPE_STRING);
            let len = read_rpc_i32(&mut stream).expect("str len") as usize;
            let mut body = vec![0u8; len];
            stream.read_exact(&mut body).expect("str body");
            let path = String::from_utf8(body).expect("utf8 path");
            assert_eq!(read_rpc_i32(&mut stream).expect("id tag"), rpc_client::RPC_TYPE_INT32);
            let req_id = read_rpc_i32(&mut stream).expect("req id");
            assert_eq!(read_rpc_i32(&mut stream).expect("end"), rpc_client::RPC_MESSAGE_END);

            let reply = if method == rpc_client::METHOD_VOLUME_WINDOW_OPEN {
                open_srv.lock().unwrap().push(path.clone());
                if path == busy_path {
                    serde_json::json!({
                        "ok": false,
                        "outcome": crate::volumes::OUTCOME_REFUSED_BUSY,
                        "request_id": req_id,
                        "error": "Volume is busy"
                    })
                } else {
                    serde_json::json!({
                        "ok": true,
                        "outcome": crate::volumes::OUTCOME_OK,
                        "request_id": req_id
                    })
                }
            } else if method == rpc_client::METHOD_VOLUME_WINDOW_CLOSE {
                close_srv.lock().unwrap().push(path);
                serde_json::json!({
                    "ok": true,
                    "outcome": crate::volumes::OUTCOME_OK,
                    "request_id": req_id
                })
            } else {
                panic!("unexpected RPC method {method}");
            };
            write_rpc_string_reply(&mut stream, &reply.to_string()).expect("send reply");
        }
    });

    vm::test_with_library_root(&library, || {
        let state = test_app_state();
        let child = Command::new("sleep").arg("30").spawn().expect("child");
        let lease = vm::lock_storage(vm_id).expect("lease");
        state
            .running
            .lock()
            .unwrap()
            .insert(vm_id.to_string(), make_running_vm(child, lease, 1));

        // First attempt hits busy target A: writer must NOT run and target A stays untouched.
        let writes_a = AtomicUsize::new(0);
        let res_a = with_host_write_window(&state, vm_id, &target_a_str, || {
            writes_a.fetch_add(1, Ordering::SeqCst);
            fs::copy(&source, &target_a).map_err(|e| e.to_string())
        })
        .expect("rpc ok for busy refusal");
        let refusal_a = res_a.expect_err("busy target A must return refusal");
        assert_eq!(refusal_a.outcome, crate::volumes::OUTCOME_REFUSED_BUSY);
        assert_eq!(writes_a.load(Ordering::SeqCst), 0);
        assert_eq!(fs::read(&target_a).unwrap(), b"target-a-original");

        // Retarget to eligible target B: exactly one complete write + one WINDOW_CLOSE.
        let writes_b = AtomicUsize::new(0);
        let res_b = with_host_write_window(&state, vm_id, &target_b_str, || {
            writes_b.fetch_add(1, Ordering::SeqCst);
            let staged = tmp.path.join("staged.bin");
            crate::volumes::stage_file_with_forks(&source, &staged)?;
            let bytes = fs::read(&staged).map_err(|e| e.to_string())?;
            fs::write(&target_b, &bytes).map_err(|e| e.to_string())?;
            Ok(bytes.len())
        })
        .expect("rpc ok for target B");
        assert_eq!(res_b.expect("target B write ok"), payload.len());
        assert_eq!(writes_b.load(Ordering::SeqCst), 1);
        assert_eq!(fs::read(&target_a).unwrap(), b"target-a-original");
        assert_eq!(fs::read(&target_b).unwrap(), payload);

        let mut rv = state.running.lock().unwrap().remove(vm_id).unwrap();
        let _ = rv.child.kill();
        let _ = rv.child.wait();
    });
    server.join().expect("server thread");

    assert_eq!(
        *open_calls.lock().unwrap(),
        vec![target_a_str, target_b_str.clone()]
    );
    assert_eq!(*close_calls.lock().unwrap(), vec![target_b_str]);
}

#[test]
fn retire_startup_disc_paused_before_checked_rpc_guards_run_id_and_media_swap() {
    #[derive(Clone, Copy)]
    enum ExpectedMedia {
        Startup,
        Ordinary,
        Cleared,
    }

    let run_case = |label: &str,
                    mutate: fn(&AppState, &str, &Path),
                    expected_retired: bool,
                    expected_ejects: usize,
                    expected_media: ExpectedMedia| {
        let tmp = TempDir::new(&format!("ss205-gt-race-{label}"));
        let sock = TempSocket::new(&format!("ss205-gt-{label}"));
        let library = tmp.path.join("VMs");
        let vm_id = "gt-race.sheepvm";
        let vm_dir = library.join(vm_id);
        let disc_dir = tmp.path.join("guest-tools");
        let startup_disc = disc_dir
            .join("first-start")
            .join("sheepstation-guest-tools-0123456789abcdef.img");
        let ordinary_disc = disc_dir.join("sheepstation-guest-tools-0123456789abcdef.img");
        assert!(
            crate::guest_tools::is_startup_disc(&startup_disc, &disc_dir),
            "fixture startup disc path must match guest_tools::is_startup_disc"
        );
        assert!(
            !crate::guest_tools::is_startup_disc(&ordinary_disc, &disc_dir),
            "fixture ordinary disc path must not match guest_tools::is_startup_disc"
        );
        fs::create_dir_all(&vm_dir).expect("vm dir");
        fs::create_dir_all(startup_disc.parent().unwrap()).expect("startup dir");
        fs::write(&startup_disc, b"wizard-disc").expect("startup disc");
        fs::write(&ordinary_disc, b"ordinary-disc").expect("ordinary disc");

        let mut profile = make_in_memory_native_profile(
            vm_id,
            "GT Race",
            vm::NEWWORLD_BOOT_INSTALLED,
        );
        profile.runtime_optical_media = Some(startup_disc.to_string_lossy().into_owned());
        write_manifest(&library, &[profile]);
        fs::write(
            vm_dir.join("rpc_socket"),
            sock.path.to_string_lossy().as_bytes(),
        )
        .expect("rpc_socket");

        let eject_count = Arc::new(AtomicUsize::new(0));
        let eject_srv = Arc::clone(&eject_count);
        let listener = UnixListener::bind(&sock.path).expect("bind mock eject rpc");
        let stop_srv = Arc::new(AtomicBool::new(false));
        let stop_flag = Arc::clone(&stop_srv);

        let server = std::thread::spawn(move || {
            let _ = listener.set_nonblocking(true);
            while !stop_flag.load(Ordering::Acquire) {
                match listener.accept() {
                    Ok((mut stream, _)) => {
                        let _ = stream.set_read_timeout(Some(Duration::from_millis(200)));
                        while let Ok(start) = read_rpc_i32(&mut stream) {
                            assert_eq!(start, rpc_client::RPC_MESSAGE_START);
                            let method = read_rpc_i32(&mut stream).expect("method");
                            assert_eq!(
                                read_rpc_i32(&mut stream).expect("end"),
                                rpc_client::RPC_MESSAGE_END
                            );
                            assert_eq!(method, rpc_client::METHOD_OPTICAL_EJECT);
                            eject_srv.fetch_add(1, Ordering::SeqCst);
                            write_rpc_string_reply(&mut stream, r#"{"ok":true}"#)
                                .expect("eject reply");
                        }
                    }
                    Err(e) if e.kind() == std::io::ErrorKind::WouldBlock => {
                        std::thread::sleep(Duration::from_millis(10));
                    }
                    Err(_) => break,
                }
            }
        });

        let expected_final_media = match expected_media {
            ExpectedMedia::Startup => Some(startup_disc.to_string_lossy().into_owned()),
            ExpectedMedia::Ordinary => Some(ordinary_disc.to_string_lossy().into_owned()),
            ExpectedMedia::Cleared => None,
        };

        vm::test_with_library_root(&library, || {
            let state = test_app_state();
            let child = Command::new("sleep").arg("30").spawn().expect("child");
            let lease = vm::lock_storage(vm_id).expect("lease");
            state
                .running
                .lock()
                .unwrap()
                .insert(vm_id.to_string(), make_running_vm(child, lease, 1));

            let paused = AtomicBool::new(false);
            let retired =
                retire_startup_disc_for_state(&state, vm_id, 1, &disc_dir, || {
                    paused.store(true, Ordering::SeqCst);
                    mutate(&state, vm_id, &ordinary_disc);
                })
                .expect("retire_startup_disc_for_state");
            assert!(
                paused.load(Ordering::SeqCst),
                "case {label}: cleanup must reach pause point before checked RPC"
            );

            assert_eq!(retired, expected_retired, "case {label}: retired mismatch");
            assert_eq!(
                eject_count.load(Ordering::SeqCst),
                expected_ejects,
                "case {label}: eject RPC count mismatch"
            );
            let after = vm::get_profile(vm_id).expect("profile after");
            assert_eq!(
                after.runtime_optical_media, expected_final_media,
                "case {label}: runtime_optical_media mismatch"
            );

            let mut rv = state.running.lock().unwrap().remove(vm_id).unwrap();
            let _ = rv.child.kill();
            let _ = rv.child.wait();
        });

        stop_srv.store(true, Ordering::Release);
        server.join().expect("server thread");
    };

    // Case 1: Run ID advances (warm restart) while paused before checked RPC -> zero ejects.
    run_case(
        "run-id-changed",
        |state, vm_id, _| {
            state
                .running
                .lock()
                .unwrap()
                .get(vm_id)
                .unwrap()
                .run_id
                .store(2, Ordering::Release);
        },
        false,
        0,
        ExpectedMedia::Startup,
    );

    // Case 2: Wizard startup disc swapped for ordinary Guest Tools disc -> zero ejects.
    run_case(
        "swapped-ordinary-gt",
        |_state, vm_id, ordinary_disc| {
            vm::set_runtime_optical_media(vm_id, Some(ordinary_disc.to_string_lossy().into_owned()))
                .expect("swap to ordinary Guest Tools disc");
        },
        false,
        0,
        ExpectedMedia::Ordinary,
    );

    // Case 3: Unchanged wizard startup media -> exactly one eject and manifest cleared.
    run_case(
        "unchanged-wizard",
        |_state, _vm_id, _ordinary_disc| {},
        true,
        1,
        ExpectedMedia::Cleared,
    );
}
