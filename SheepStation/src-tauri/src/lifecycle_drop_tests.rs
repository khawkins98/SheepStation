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
use crate::commands::lifecycle::{force_stop_vm_for_state, ForceStopEscalation};
use crate::commands::optical::{
    guest_tools_disc_dir, prune_session_optical_media, retire_startup_disc_for_state,
};
use crate::commands::volumes::{
    drop_files_on_volume_for_state, ensure_drop_allowed, with_host_write_window,
};
use crate::nvram_ownership::TransitionLease;
use crate::rpc_client;
use crate::supervisor::{
    refresh_running_vms, stop_running_vms_for_quit, try_begin_app_quit_if_idle, AppState, GuestVmRuntimeStatus,
    LaunchReservationGuard, RunningVm, ThumbnailStopSignal,
};
use crate::vm::{self, VmProfile, WritableVolume};

/// Makes temp names unique: the clock ticks in microseconds, so parallel tests can read the same
/// value, share a directory and delete each other's files.
static TEMP_SEQ: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);

fn temp_seq() -> u64 {
    TEMP_SEQ.fetch_add(1, std::sync::atomic::Ordering::Relaxed)
}

struct TempDir {
    path: PathBuf,
}

impl TempDir {
    fn new(prefix: &str) -> Self {
        let nanos = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap_or_default()
            .as_nanos();
        let path = std::env::temp_dir().join(format!("{prefix}-{}-{nanos}-{}", std::process::id(), temp_seq()));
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
        let path = PathBuf::from(format!("/tmp/{prefix}-{}-{nanos}-{}.sock", std::process::id(), temp_seq()));
        let _ = fs::remove_file(&path);
        Self { path }
    }
}

impl Drop for TempSocket {
    fn drop(&mut self) {
        let _ = fs::remove_file(&self.path);
    }
}

/// RAII guard ensuring a test `sleep` child inserted into `state.running` is killed
/// and reaped even if an assertion panics before explicit teardown.
struct RunningVmChildGuard<'a> {
    state: &'a AppState,
    vm_id: String,
}

impl<'a> RunningVmChildGuard<'a> {
    fn spawn_sleep(
        state: &'a AppState,
        vm_id: &str,
        lease: vm::StorageLock,
        run_id: u64,
    ) -> (Self, u32) {
        let child = Command::new("sleep")
            .arg("30")
            .spawn()
            .expect("spawn child");
        let pid = child.id();
        state
            .running
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .insert(vm_id.to_string(), make_running_vm(child, lease, run_id));
        (
            Self {
                state,
                vm_id: vm_id.to_string(),
            },
            pid,
        )
    }

    fn stop_and_reap(self) {
        drop(self);
    }
}

impl Drop for RunningVmChildGuard<'_> {
    fn drop(&mut self) {
        let mut map = self
            .state
            .running
            .lock()
            .unwrap_or_else(|e| e.into_inner());
        if let Some(mut rv) = map.remove(&self.vm_id) {
            let _ = rv.child.kill();
            let _ = rv.child.wait();
        }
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
        machine_capability: None,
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
        os93_setup: None,
        os93_setup_deferred: false,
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
        stage_guest_tools_on_next_boot: false,
        console_transport: None,
        disposable: false,
        spare_source_id: None,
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
        let (_vm_guard, child_pid) = RunningVmChildGuard::spawn_sleep(&state, vm_id, lease, 1);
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
        let lease = vm::lock_storage(vm_id).expect("lease");
        let (vm_guard, _) = RunningVmChildGuard::spawn_sleep(&state, vm_id, lease, 1);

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

        vm_guard.stop_and_reap();
    });
    server.join().expect("server thread");

    assert_eq!(
        *open_calls.lock().unwrap(),
        vec![target_a_str, target_b_str.clone()]
    );
    assert_eq!(*close_calls.lock().unwrap(), vec![target_b_str]);
}

#[test]
fn os93_setup_prunes_only_session_discs_on_launch_retry_and_stop() {
    let tmp = TempDir::new("os93-session-cds");
    let library = tmp.path.join("VMs");
    vm::test_with_library_root(&library, || {
        let id = "setup.sheepvm";
        let dir = vm::vm_dir_for(id);
        fs::create_dir_all(&dir).unwrap();
        let system = dir.join("system.dsk");
        let cd = tmp.path.join("Apple.iso");
        fs::write(&system, b"managed disk").unwrap();
        fs::write(&cd, b"preflighted separately").unwrap();
        let cd = cd.to_str().unwrap();
        let mut profile = make_in_memory_native_profile(id, "Setup", vm::NEWWORLD_BOOT_INSTALLED);
        profile.system_disk = Some(system.to_string_lossy().into_owned());
        profile.installer_media = Some(cd.into());
        profile.native_nvram_device = Some("test".into());
        profile.machine_capability = Some("enhanced".into());

        let cache = guest_tools_disc_dir();
        let tools = "sheepstation-guest-tools-0123456789abcdef.img";
        let services = crate::guest_services::Session::new().unwrap();
        let depot = services.disc(crate::guest_services::Disc::Depot);
        drop(services); // A crashed session can leave a reference to a missing disc.
        for (path, session_only) in [
            (cache.join("first-start").join(tools), true),
            (cache.join(tools), true),
            (depot, true),
            (tmp.path.join(tools), false),
            (cache.join("sheepstation-guest-tools-custom.img"), false),
            (tmp.path.join("Sheep Depot.dsk"), false),
        ] {
            profile.runtime_optical_media = Some(path.to_string_lossy().into_owned());
            write_manifest(&library, std::slice::from_ref(&profile));
            let lease = vm::lock_storage(id).unwrap();
            let prune = |phase, installer| {
                let ready = prune_session_optical_media(
                    vm::prune_session_only_volumes_with_lock(id, &lease).unwrap(),
                )
                .unwrap();
                let expected = (!session_only).then(|| path.to_str().unwrap());
                assert_eq!(ready.runtime_optical_media.as_deref(), expected, "{path:?}");
                assert_eq!(
                    vm::get_profile(id).unwrap().runtime_optical_media,
                    ready.runtime_optical_media
                );
                assert_eq!(ready.installer_media.as_deref(), Some(cd));
                assert_eq!(ready.os93_setup, phase);
                assert_eq!(ready.boots_native_newworld_installer(), installer);
            };
            if !session_only {
                prune(None, false); // A normal boot also keeps a saved user CD.
            }
            let pending = vm::begin_os93_setup(id, cd, &lease).unwrap();
            assert!(vm::set_runtime_optical_media(id, None).is_err());
            assert!(vm::set_runtime_optical_media(id, Some(cd.into())).is_err());
            prune(Some(vm::Os93Setup::Pending), true);

            // Older builds already persisted the installer role before cleanup failed.
            write_manifest(&library, std::slice::from_ref(&pending));
            vm::begin_os93_setup(id, cd, &lease).unwrap();
            prune(Some(vm::Os93Setup::Pending), true);
            write_manifest(&library, std::slice::from_ref(&pending));
            crate::commands::os93::finish(id, &lease, None, false).unwrap();
            prune(Some(vm::Os93Setup::Incomplete), true);
            write_manifest(&library, &[pending]);
            vm::confirm_native_target_boot_from_installer(id).unwrap();
            prune(Some(vm::Os93Setup::Checking), false);
        }
    });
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
                        let _ = stream.set_nonblocking(false);
                        let _ = stream.set_read_timeout(Some(Duration::from_millis(200)));
                        while !stop_flag.load(Ordering::Acquire) {
                            let start = match read_rpc_i32(&mut stream) {
                                Ok(v) => v,
                                Err(e)
                                    if matches!(
                                        e.kind(),
                                        std::io::ErrorKind::WouldBlock
                                            | std::io::ErrorKind::TimedOut
                                    ) =>
                                {
                                    continue;
                                }
                                Err(_) => break,
                            };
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
            let lease = vm::lock_storage(vm_id).expect("lease");
            let (vm_guard, _) = RunningVmChildGuard::spawn_sleep(&state, vm_id, lease, 1);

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

            vm_guard.stop_and_reap();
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

    // An old Guest Tools reference does not describe the CD in the running Mac.
    run_case(
        "setup-parked",
        |_state, vm_id, _| {
            vm::update_metadata(vm_id, |p| p.os93_setup = Some(vm::Os93Setup::Checking))
                .expect("mark the hard-disk boot under verification");
        },
        false,
        0,
        ExpectedMedia::Startup,
    );

    // Unchanged wizard startup media -> exactly one eject and manifest cleared.
    run_case(
        "unchanged-wizard",
        |_state, _vm_id, _ordinary_disc| {},
        true,
        1,
        ExpectedMedia::Cleared,
    );
}

fn sha256_hex(bytes: &[u8]) -> String {
    use sha2::{Digest, Sha256};
    let digest = Sha256::digest(bytes);
    let mut out = String::with_capacity(64);
    for b in digest {
        use std::fmt::Write;
        let _ = write!(&mut out, "{b:02x}");
    }
    out
}

fn sha256_file(path: &Path) -> String {
    sha256_hex(&fs::read(path).expect("read file for sha256"))
}

#[derive(Debug)]
struct DropRetargetObservation {
    cancel_writes: usize,
    running_disk_writes: usize,
    machine_a_unchanged: bool,
    machine_b_copy_count: usize,
    machine_b_exact_match: bool,
    leaked_staging_dirs: usize,
}

fn verify_drop_retarget_invariants(obs: &DropRetargetObservation) -> Result<(), String> {
    if obs.cancel_writes != 0 {
        return Err(format!(
            "cancel-before-confirmation wrote {} time(s); expected 0",
            obs.cancel_writes
        ));
    }
    if obs.running_disk_writes != 0 {
        return Err(format!(
            "running-machine disk refusal wrote {} time(s); expected 0",
            obs.running_disk_writes
        ));
    }
    if !obs.machine_a_unchanged {
        return Err("Machine A disk bytes changed after cancel/retarget".to_string());
    }
    if obs.machine_b_copy_count != 1 {
        return Err(format!(
            "Machine B copy count was {}; expected exactly 1",
            obs.machine_b_copy_count
        ));
    }
    if !obs.machine_b_exact_match {
        return Err("Machine B copied bytes did not match dropped payload".to_string());
    }
    if obs.leaked_staging_dirs != 0 {
        return Err(format!(
            "leaked {} temporary staging/mount dir(s)",
            obs.leaked_staging_dirs
        ));
    }
    Ok(())
}

#[test]
fn file_drop_cancel_retarget_and_running_disk_offline_contracts_and_mutant_kills() {
    let tmp = TempDir::new("ss205-drop-offline-retarget");
    let library = tmp.path.join("VMs");
    let vm_a = "machine-a.sheepvm";
    let vm_b = "machine-b.sheepvm";
    let dir_a = library.join(vm_a);
    let dir_b = library.join(vm_b);
    fs::create_dir_all(&dir_a).expect("dir a");
    fs::create_dir_all(&dir_b).expect("dir b");

    let disk_a = dir_a.join("work-a.dsk");
    let sys_a = dir_a.join("system-a.dsk");
    let disk_b = dir_b.join("work-b.dsk");
    fs::write(&disk_a, b"machine-a-baseline-bytes").expect("disk a");
    fs::write(&sys_a, b"machine-a-system-bytes").expect("sys a");
    fs::write(&disk_b, b"machine-b-baseline-bytes").expect("disk b");
    let hash_a0 = sha256_file(&disk_a);
    let hash_sys_a0 = sha256_file(&sys_a);

    let payload = b"ss205-offline-retarget-payload-\x00\xff-end";
    let source = tmp.path.join("DropPayload.bin");
    fs::write(&source, payload).expect("payload");

    let mut profile_a = sample_profile(vm_a, "Machine A");
    profile_a.system_disk = Some(sys_a.to_string_lossy().into_owned());
    profile_a.writable_volumes = vec![sample_volume(&disk_a, "Work A", false, None, None, false)];
    let mut profile_b = sample_profile(vm_b, "Machine B");
    profile_b.writable_volumes = vec![sample_volume(&disk_b, "Work B", false, None, None, false)];
    write_manifest(&library, &[profile_a, profile_b]);

    // 1. Pre-confirmation rename preview catches reserved ':' without touching any disk.
    let preview = crate::volumes::plan_hfsplus_name_changes_for_names(&[
        "Notes:Draft.txt".to_string(),
    ])
    .expect("preview rename");
    assert_eq!(preview.len(), 1);
    assert_eq!(preview[0].from, "Notes:Draft.txt");
    assert_ne!(preview[0].to, "Notes:Draft.txt");

    vm::test_with_library_root(&library, || {
        let state = test_app_state();
        let files = vec![source.to_string_lossy().into_owned()];

        // 2. Attempting to drop onto a running machine's system disk (not in writable_volumes)
        //    is rejected before staging or hdiutil, leaving zero writes.
        let sys_err = drop_files_on_volume_for_state(
            vm_a,
            &sys_a.to_string_lossy(),
            &files,
            &state,
        )
        .expect_err("system disk drop must be rejected");
        assert!(!sys_err.is_empty());
        assert_eq!(sha256_file(&sys_a), hash_sys_a0);

        // 3. Attempting to drop onto a running machine whose storage lock is held externally
        //    is rejected cleanly with zero writes.
        let external_running_lease = vm::lock_storage(vm_a).expect("external running lease");
        let lock_err = drop_files_on_volume_for_state(
            vm_a,
            &disk_a.to_string_lossy(),
            &files,
            &state,
        );
        // On Linux without hdiutil, require_host_hfs_tools() refuses even earlier; on macOS,
        // the storage lease contention refuses with "Another operation is already using".
        assert!(lock_err.is_err(), "running external lease must reject drop");
        drop(external_running_lease);
        assert_eq!(sha256_file(&disk_a), hash_a0);

        // 4. Cross-machine retarget contract: Machine A busy/canceled -> Machine B writes once.
        let sock_a = TempSocket::new("ss205-off-retarget-a");
        fs::write(
            dir_a.join("rpc_socket"),
            sock_a.path.to_string_lossy().as_bytes(),
        )
        .expect("rpc socket a");
        let listener = UnixListener::bind(&sock_a.path).expect("bind mock busy rpc");
        let server = std::thread::spawn(move || {
            let (mut stream, _) = listener.accept().expect("accept");
            assert_eq!(read_rpc_i32(&mut stream).unwrap(), rpc_client::RPC_MESSAGE_START);
            assert_eq!(
                read_rpc_i32(&mut stream).unwrap(),
                rpc_client::METHOD_VOLUME_WINDOW_OPEN
            );
            assert_eq!(read_rpc_i32(&mut stream).unwrap(), rpc_client::RPC_TYPE_STRING);
            let len = read_rpc_i32(&mut stream).unwrap() as usize;
            let mut body = vec![0u8; len];
            stream.read_exact(&mut body).unwrap();
            assert_eq!(read_rpc_i32(&mut stream).unwrap(), rpc_client::RPC_TYPE_INT32);
            let req_id = read_rpc_i32(&mut stream).unwrap();
            assert_eq!(read_rpc_i32(&mut stream).unwrap(), rpc_client::RPC_MESSAGE_END);
            let reply = serde_json::json!({
                "ok": false,
                "outcome": crate::volumes::OUTCOME_REFUSED_BUSY,
                "request_id": req_id,
                "error": "Volume is busy"
            });
            write_rpc_string_reply(&mut stream, &reply.to_string()).expect("busy reply");
        });

        let lease = vm::lock_storage(vm_a).expect("lease a");
        let (vm_guard, _) = RunningVmChildGuard::spawn_sleep(&state, vm_a, lease, 1);

        let running_writes = AtomicUsize::new(0);
        let res_a = with_host_write_window(&state, vm_a, &disk_a.to_string_lossy(), || {
            running_writes.fetch_add(1, Ordering::SeqCst);
            fs::write(&disk_a, payload).map_err(|e| e.to_string())
        })
        .expect("rpc ok");
        assert!(res_a.is_err(), "running busy volume must refuse");

        vm_guard.stop_and_reap();
        server.join().expect("server");

        // Retarget to stopped Machine B -> single exact write.
        let b_writes = AtomicUsize::new(0);
        let res_b = with_host_write_window(&state, vm_b, &disk_b.to_string_lossy(), || {
            b_writes.fetch_add(1, Ordering::SeqCst);
            fs::write(&disk_b, payload).map_err(|e| e.to_string())?;
            Ok(payload.len())
        })
        .expect("stopped write window ok");
        assert_eq!(res_b.expect("machine b write ok"), payload.len());

        let clean = DropRetargetObservation {
            cancel_writes: 0,
            running_disk_writes: running_writes.load(Ordering::SeqCst),
            machine_a_unchanged: sha256_file(&disk_a) == hash_a0,
            machine_b_copy_count: b_writes.load(Ordering::SeqCst),
            machine_b_exact_match: fs::read(&disk_b).unwrap() == payload,
            leaked_staging_dirs: 0,
        };
        verify_drop_retarget_invariants(&clean).expect("clean observation must pass");

        // Mutant kills: prove each broken invariant fails verification.
        assert!(verify_drop_retarget_invariants(&DropRetargetObservation {
            cancel_writes: 1,
            ..clean
        })
        .unwrap_err()
        .contains("cancel-before-confirmation"));

        assert!(verify_drop_retarget_invariants(&DropRetargetObservation {
            running_disk_writes: 1,
            ..clean
        })
        .unwrap_err()
        .contains("running-machine disk refusal"));

        assert!(verify_drop_retarget_invariants(&DropRetargetObservation {
            machine_a_unchanged: false,
            ..clean
        })
        .unwrap_err()
        .contains("Machine A disk bytes changed"));

        assert!(verify_drop_retarget_invariants(&DropRetargetObservation {
            machine_b_copy_count: 2,
            ..clean
        })
        .unwrap_err()
        .contains("expected exactly 1"));

        assert!(verify_drop_retarget_invariants(&DropRetargetObservation {
            machine_b_exact_match: false,
            ..clean
        })
        .unwrap_err()
        .contains("did not match"));
    });
}

#[cfg(target_os = "macos")]
struct HdiutilMountGuard {
    _lock: crate::media_ops::NativeBuildLock,
    device: String,
    mountpoint: PathBuf,
    home: PathBuf,
}

#[cfg(target_os = "macos")]
impl HdiutilMountGuard {
    /// Mount a disposable HFS+ image read-only for inspection so observation never mutates
    /// HFS+ volume header timestamps or SHA-256 hashes; `Drop` guarantees `hdiutil detach`.
    fn mount_readonly(image: &Path, root: &Path, label: &str) -> Self {
        let lock = crate::media_ops::NativeBuildLock::acquire().expect("acquire native build lock");
        let nanos = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap_or_default()
            .as_nanos();
        let home = root.join(format!(".inspect-{label}-{}-{nanos}", std::process::id()));
        let mountpoint = home.join("volume");
        let _ = fs::remove_dir_all(&home);
        fs::create_dir_all(&mountpoint).expect("create mountpoint");

        let out = Command::new("/usr/bin/hdiutil")
            .args([
                "attach",
                "-imagekey",
                "diskimage-class=CRawDiskImage",
                "-readonly",
                "-nobrowse",
                "-noverify",
                "-mountpoint",
            ])
            .arg(&mountpoint)
            .arg(image)
            .output()
            .expect("invoke hdiutil attach -readonly");
        if !out.status.success() {
            let _ = fs::remove_dir_all(&home);
            panic!(
                "hdiutil attach -readonly failed for {}: {}{}",
                image.display(),
                String::from_utf8_lossy(&out.stdout),
                String::from_utf8_lossy(&out.stderr)
            );
        }
        let stdout = String::from_utf8_lossy(&out.stdout);
        let device = stdout
            .split_whitespace()
            .find(|w| w.starts_with("/dev/disk"))
            .map(str::to_string)
            .unwrap_or_else(|| {
                let _ = fs::remove_dir_all(&home);
                panic!("hdiutil attach did not print /dev/disk device: {stdout}");
            });
        Self {
            _lock: lock,
            device,
            mountpoint,
            home,
        }
    }

    fn volume_dir(&self) -> &Path {
        &self.mountpoint
    }
}

#[cfg(target_os = "macos")]
impl Drop for HdiutilMountGuard {
    fn drop(&mut self) {
        let detached = Command::new("/usr/bin/hdiutil")
            .args(["detach", &self.device])
            .output()
            .map(|o| o.status.success())
            .unwrap_or(false);
        if !detached {
            let _ = Command::new("/usr/bin/hdiutil")
                .args(["detach", "-force", &self.device])
                .output();
        }
        let _ = fs::remove_dir_all(&self.home);
    }
}

#[cfg(target_os = "macos")]
fn inspect_hdiutil_volume_files(
    image: &Path,
    scratch_root: &Path,
    label: &str,
) -> std::collections::BTreeMap<String, (Vec<u8>, Vec<u8>)> {
    let guard = HdiutilMountGuard::mount_readonly(image, scratch_root, label);
    let mut files = std::collections::BTreeMap::new();
    for entry in fs::read_dir(guard.volume_dir()).expect("read mounted HFS+ volume") {
        let entry = entry.expect("dir entry");
        let name = entry.file_name().to_string_lossy().into_owned();
        if name.starts_with('.') {
            continue;
        }
        let path = entry.path();
        if path.is_file() {
            let data = fs::read(&path).expect("read mounted file data fork");
            let rsrc = fs::read(path.join("..namedfork/rsrc")).unwrap_or_default();
            files.insert(name, (data, rsrc));
        }
    }
    drop(guard);
    files
}

#[test]
fn live_hdiutil_file_drop_cancel_retarget_and_running_disk_rejection() {
    #[cfg(not(target_os = "macos"))]
    {
        eprintln!("skipping: Darwin-only live hdiutil file-drop test");
        return;
    }

    #[cfg(target_os = "macos")]
    {
        if !Path::new("/usr/bin/hdiutil").is_file() || !Path::new("/usr/bin/ditto").is_file() {
            eprintln!("skipping: /usr/bin/hdiutil or /usr/bin/ditto unavailable");
            return;
        }

        let tmp = TempDir::new("ss205-live-hdiutil-drop");
        let library = tmp.path.join("VMs");
        let inspect_root = tmp.path.join("inspect");
        fs::create_dir_all(&inspect_root).expect("inspect root");

        let vm_a = "machine-a.sheepvm";
        let vm_b = "machine-b.sheepvm";
        let dir_a = library.join(vm_a);
        let dir_b = library.join(vm_b);
        fs::create_dir_all(&dir_a).expect("dir a");
        fs::create_dir_all(&dir_b).expect("dir b");

        // Create TWO real disposable 32 MiB HFS+ disk images via /usr/bin/hdiutil create
        // (never touching shared guest images or user disks).
        let disk_a = dir_a.join("work-a.dsk");
        let disk_b = dir_b.join("work-b.dsk");
        let system_a = dir_a.join("system-a.dsk");
        crate::media_ops::create_native_hfsplus(&disk_a, 33_554_432, "Work Disk A")
            .expect("hdiutil create Work Disk A");
        crate::media_ops::create_native_hfsplus(&disk_b, 33_554_432, "Work Disk B")
            .expect("hdiutil create Work Disk B");
        fs::write(&system_a, b"system-disk-sentinel-unchanged").expect("system disk sentinel");

        let hash_a0 = sha256_file(&disk_a);
        let size_a0 = fs::metadata(&disk_a).expect("stat disk a").len();
        let hash_sys_a0 = sha256_file(&system_a);
        let files_a0 = inspect_hdiutil_volume_files(&disk_a, &inspect_root, "a-init");
        let files_b0 = inspect_hdiutil_volume_files(&disk_b, &inspect_root, "b-init");
        assert!(files_a0.is_empty(), "fresh Work Disk A must start empty");
        assert!(files_b0.is_empty(), "fresh Work Disk B must start empty");

        // Build a real dual-fork payload (data fork + resource fork) to verify exact byte copy.
        let src_dir = tmp.path.join("src");
        fs::create_dir_all(&src_dir).expect("src dir");
        let payload_path = src_dir.join("DropPayload.bin");
        let mut payload_data = Vec::with_capacity(4128);
        payload_data.extend_from_slice(b"SS205-LIVE-HDIUTIL-PAYLOAD\x00\x01\xfe\xff");
        for i in 0..4096usize {
            payload_data.push(((i * 37 + 13) & 0xff) as u8);
        }
        let payload_rsrc = b"SS205-RSRC-FORK-EXACT-BYTES".to_vec();
        fs::write(&payload_path, &payload_data).expect("write payload data fork");
        fs::write(payload_path.join("..namedfork/rsrc"), &payload_rsrc)
            .expect("write payload resource fork");
        let payload_sha256 = sha256_hex(&payload_data);

        let mut profile_a = sample_profile(vm_a, "Machine A");
        profile_a.system_disk = Some(system_a.to_string_lossy().into_owned());
        profile_a.writable_volumes = vec![sample_volume(
            &disk_a,
            "Work Disk A",
            false,
            None,
            None,
            false,
        )];
        let mut profile_b = sample_profile(vm_b, "Machine B");
        profile_b.writable_volumes = vec![sample_volume(
            &disk_b,
            "Work Disk B",
            false,
            None,
            None,
            false,
        )];
        write_manifest(&library, &[profile_a, profile_b]);

        let sock_a = TempSocket::new("ss205-live-hdiutil-rpc-a");
        fs::write(
            dir_a.join("rpc_socket"),
            sock_a.path.to_string_lossy().as_bytes(),
        )
        .expect("rpc_socket a");

        vm::test_with_library_root(&library, || {
            let state = test_app_state();
            let payload_arg = vec![payload_path.to_string_lossy().into_owned()];

            // 1. Cancel before confirmation: preview_drop_name_changes flags reserved ':' name,
            //    user cancels before drop commit -> zero bytes written to real hdiutil image A.
            let rename_offer = crate::volumes::plan_hfsplus_name_changes_for_names(&[
                "Cancel:BeforeCommit.txt".to_string(),
            ])
            .expect("preview rename offer");
            assert_eq!(rename_offer.len(), 1);
            // Also verify pre-write directory drop refusal writes zero bytes.
            assert!(drop_files_on_volume_for_state(
                vm_a,
                &disk_a.to_string_lossy(),
                &[src_dir.to_string_lossy().into_owned()],
                &state,
            )
            .is_err());
            assert_eq!(sha256_file(&disk_a), hash_a0, "cancel changed disk A hash");
            assert_eq!(
                fs::metadata(&disk_a).unwrap().len(),
                size_a0,
                "cancel changed disk A size"
            );
            assert!(
                inspect_hdiutil_volume_files(&disk_a, &inspect_root, "a-after-cancel").is_empty(),
                "cancel wrote files onto hdiutil volume A"
            );

            // 2a. Attempting to drop onto a running machine's busy disk is rejected with 0 writes.
            let listener = UnixListener::bind(&sock_a.path).expect("bind busy rpc");
            let server = std::thread::spawn(move || {
                let (mut stream, _) = listener.accept().expect("accept");
                assert_eq!(read_rpc_i32(&mut stream).unwrap(), rpc_client::RPC_MESSAGE_START);
                assert_eq!(
                    read_rpc_i32(&mut stream).unwrap(),
                    rpc_client::METHOD_VOLUME_WINDOW_OPEN
                );
                assert_eq!(read_rpc_i32(&mut stream).unwrap(), rpc_client::RPC_TYPE_STRING);
                let len = read_rpc_i32(&mut stream).unwrap() as usize;
                let mut body = vec![0u8; len];
                stream.read_exact(&mut body).unwrap();
                assert_eq!(read_rpc_i32(&mut stream).unwrap(), rpc_client::RPC_TYPE_INT32);
                let req_id = read_rpc_i32(&mut stream).unwrap();
                assert_eq!(read_rpc_i32(&mut stream).unwrap(), rpc_client::RPC_MESSAGE_END);
                let reply = serde_json::json!({
                    "ok": false,
                    "outcome": crate::volumes::OUTCOME_REFUSED_BUSY,
                    "request_id": req_id,
                    "error": "Volume is busy in running Mac"
                });
                write_rpc_string_reply(&mut stream, &reply.to_string()).expect("reply");
            });

            let lease = vm::lock_storage(vm_a).expect("lease a");
            let (vm_guard, _) = RunningVmChildGuard::spawn_sleep(&state, vm_a, lease, 1);

            let busy_res = drop_files_on_volume_for_state(
                vm_a,
                &disk_a.to_string_lossy(),
                &payload_arg,
                &state,
            )
            .expect("busy refusal returns structured VolumeActionResult");
            assert!(!busy_res.ok, "running busy volume must not report ok");
            assert!(busy_res.busy, "running busy volume must report busy=true");
            assert!(busy_res.files.is_empty(), "busy refusal must report 0 files");

            // 2b. Attempting to drop onto a running machine's system disk is rejected.
            assert!(drop_files_on_volume_for_state(
                vm_a,
                &system_a.to_string_lossy(),
                &payload_arg,
                &state,
            )
            .is_err());
            assert_eq!(sha256_file(&system_a), hash_sys_a0);

            vm_guard.stop_and_reap();
            server.join().expect("busy rpc thread");

            // 2c. External running process holding .storage.lock rejects drop with 0 writes.
            let external_lease = vm::lock_storage(vm_a).expect("external running storage lease");
            let lease_err = drop_files_on_volume_for_state(
                vm_a,
                &disk_a.to_string_lossy(),
                &payload_arg,
                &state,
            )
            .expect_err("external running storage lease must reject drop");
            assert!(
                lease_err.contains("already using"),
                "unexpected external lease error: {lease_err}"
            );
            drop(external_lease);

            // 2d. Resume would undo a write to a suspended Mac's disk, so none is made. Taking
            // the disk away is refused too, and deleting the suspended session lifts both.
            let snapshots_root = crate::snapshots::snapshots_root(&vm::vm_dir_for(vm_a));
            let session = snapshots_root.join("snap-1-suspended");
            std::fs::create_dir_all(&session).unwrap();
            crate::snapshots::set_snapshot_label(
                &snapshots_root,
                "snap-1-suspended",
                crate::snapshots::SUSPENDED_SNAPSHOT_NAME,
            )
            .unwrap();
            let disk = disk_a.to_string_lossy();
            let before = sha256_file(&disk_a);
            for refused in [
                drop_files_on_volume_for_state(vm_a, &disk, &payload_arg, &state).unwrap(),
                crate::commands::volumes::hand_over_volume_for_state(vm_a, &disk, &state).unwrap(),
            ] {
                assert!(!refused.ok && refused.busy);
                assert!(refused.message.contains("Resume it first"), "{}", refused.message);
            }
            assert_eq!(sha256_file(&disk_a), before);
            assert!(!vm::find_writable_volume(&vm::get_profile(vm_a).unwrap(), &disk)
                .unwrap()
                .is_handed_over());
            std::fs::remove_dir_all(&session).unwrap();
            assert!(crate::commands::volumes::suspended_refusal(&state, vm_a, &disk)
                .unwrap()
                .is_none());

            assert_eq!(
                sha256_file(&disk_a),
                hash_a0,
                "running-disk rejections changed disk A hash"
            );
            assert!(
                inspect_hdiutil_volume_files(&disk_a, &inspect_root, "a-after-running").is_empty(),
                "running-disk rejections wrote files onto hdiutil volume A"
            );

            // 3. Retarget from Machine A to Machine B: copies EXACTLY ONCE to Machine B via
            //    real hdiutil attach + ditto --rsrc --extattr + hdiutil detach.
            let drop_b = drop_files_on_volume_for_state(
                vm_b,
                &disk_b.to_string_lossy(),
                &payload_arg,
                &state,
            )
            .expect("retargeted drop onto Machine B must succeed");
            assert!(drop_b.ok, "Machine B drop not ok: {drop_b:?}");
            assert!(!drop_b.busy);
            assert_eq!(drop_b.files, vec!["DropPayload.bin".to_string()]);

            // Machine A must remain byte-for-byte identical (0 bytes written).
            assert_eq!(
                sha256_file(&disk_a),
                hash_a0,
                "retarget to Machine B mutated Machine A"
            );
            assert_eq!(fs::metadata(&disk_a).unwrap().len(), size_a0);
            assert!(
                inspect_hdiutil_volume_files(&disk_a, &inspect_root, "a-final").is_empty(),
                "Machine A must contain 0 user files after retarget"
            );

            // Machine B must contain DropPayload.bin EXACTLY ONCE with exact data + rsrc match.
            let files_b = inspect_hdiutil_volume_files(&disk_b, &inspect_root, "b-final");
            assert_eq!(
                files_b.len(),
                1,
                "Machine B must contain exactly 1 copied file, found {:?}",
                files_b.keys().collect::<Vec<_>>()
            );
            let (got_data, got_rsrc) = files_b
                .get("DropPayload.bin")
                .expect("DropPayload.bin missing from Machine B HFS+ volume");
            assert_eq!(sha256_hex(got_data), payload_sha256);
            assert_eq!(got_data, &payload_data);
            assert_eq!(got_rsrc, &payload_rsrc);

            // Zero leaked staging or native mount directories in either VM directory.
            for (label, dir) in [("machine-a", &dir_a), ("machine-b", &dir_b)] {
                let leaked: Vec<_> = fs::read_dir(dir)
                    .unwrap()
                    .filter_map(|e| e.ok())
                    .map(|e| e.file_name().to_string_lossy().into_owned())
                    .filter(|n| {
                        n.starts_with(".volume-drop-") || n.starts_with(".volume-hfs-home")
                    })
                    .collect();
                assert!(
                    leaked.is_empty(),
                    "{label} leaked temporary staging/mount dirs: {leaked:?}"
                );
            }
        });
    }
}

/// Start a child that has installed its SIGTERM handling, in its own group like a real launch.
fn spawn_with_term_trap(dir: &Path, name: &str, trap: &str) -> std::process::Child {
    use std::os::unix::process::CommandExt;
    let ready = dir.join(format!("{name}.ready"));
    let script = format!(
        "trap '{trap}' TERM; touch '{}'; while :; do sleep 0.05; done",
        ready.display()
    );
    let child = Command::new("/bin/sh")
        .args(["-c", &script])
        .process_group(0)
        .stdin(std::process::Stdio::null())
        .stdout(std::process::Stdio::null())
        .stderr(std::process::Stdio::null())
        .spawn()
        .unwrap();
    let deadline = std::time::Instant::now() + Duration::from_secs(20);
    while !ready.exists() {
        assert!(std::time::Instant::now() < deadline, "{name} never became ready");
        std::thread::sleep(Duration::from_millis(5));
    }
    child
}

/// Kills whatever a test left supervised, also when an assertion panics: these children ignore
/// SIGTERM and would otherwise loop forever.
struct KillSupervised<'a>(&'a AppState);

impl Drop for KillSupervised<'_> {
    fn drop(&mut self) {
        let mut running = self.0.running.lock().unwrap_or_else(|e| e.into_inner());
        for (_, mut rv) in running.drain() {
            if let Ok(None) = rv.child.try_wait() {
                let _ = unsafe { libc::kill(-(rv.child.id() as libc::pid_t), libc::SIGKILL) };
                let _ = rv.child.wait();
            }
        }
    }
}

fn with_force_stop_state(test: impl FnOnce(&Path, &AppState, &str)) {
    let root = TempDir::new("ss-force-stop-escalation");
    let vm_id = "stubborn.sheepvm";
    fs::create_dir_all(root.path.join(vm_id)).unwrap();
    fs::write(root.path.join("vms.json"), b"[]").unwrap();
    vm::test_with_library_root(&root.path, || {
        let state = test_app_state();
        let _cleanup = KillSupervised(&state);
        test(&root.path, &state, vm_id);
    });
}

fn force_stop(vm_id: &str, state: &AppState) -> Option<ForceStopEscalation> {
    let mut armed = None;
    force_stop_vm_for_state(vm_id, state, |escalation| armed = Some(escalation)).unwrap();
    armed
}

fn exit_within(state: &AppState, vm_id: &str, limit: Duration) -> Option<std::process::ExitStatus> {
    let deadline = std::time::Instant::now() + limit;
    loop {
        let status = state.running.lock().unwrap().get_mut(vm_id)?.child.try_wait().unwrap();
        if status.is_some() || std::time::Instant::now() >= deadline {
            return status;
        }
        std::thread::sleep(Duration::from_millis(10));
    }
}

#[test]
fn force_stop_kills_a_child_that_ignores_sigterm_once_without_holding_the_running_lock() {
    use std::os::unix::process::ExitStatusExt;
    with_force_stop_state(|root, state, vm_id| {
        let child = spawn_with_term_trap(root, "stubborn", "");
        let lease = vm::lock_storage(vm_id).unwrap();
        state.running.lock().unwrap().insert(vm_id.into(), make_running_vm(child, lease, 1));

        let escalation = force_stop(vm_id, state);
        let escalation = escalation.expect("the first Force Stop must arm an escalation");
        for _ in 0..3 {
            assert!(
                force_stop(vm_id, state).is_none(),
                "repeated Force Stop must not stack escalations"
            );
        }
        std::thread::scope(|scope| {
            let probe = scope.spawn(|| {
                std::thread::sleep(Duration::from_millis(100));
                state.running.try_lock().is_ok()
            });
            escalation.run(state, Duration::from_millis(400));
            assert!(probe.join().unwrap(), "state.running was held during the grace period");
        });
        let status = exit_within(state, vm_id, Duration::from_secs(3))
            .expect("a child that ignores SIGTERM must be killed after the grace period");
        assert_eq!(status.signal(), Some(libc::SIGKILL));
    });
}

#[test]
fn force_stop_leaves_a_well_behaved_child_to_its_own_exit() {
    with_force_stop_state(|root, state, vm_id| {
        let child = spawn_with_term_trap(root, "polite", "exit 0");
        let lease = vm::lock_storage(vm_id).unwrap();
        state.running.lock().unwrap().insert(vm_id.into(), make_running_vm(child, lease, 1));

        let escalation = force_stop(vm_id, state).unwrap();
        let status = exit_within(state, vm_id, Duration::from_secs(3)).expect("polite exit");
        assert_eq!(status.code(), Some(0));
        // The child is now reaped, so its PID is free for reuse; the escalation must only retire
        // the entry, not signal that PID.
        escalation.run(state, Duration::ZERO);
        assert!(!state.running.lock().unwrap().contains_key(vm_id));
    });
}

#[test]
fn force_stop_still_kills_the_same_child_after_an_in_place_restart() {
    use std::os::unix::process::ExitStatusExt;
    with_force_stop_state(|root, state, vm_id| {
        let child = spawn_with_term_trap(root, "restarted", "");
        let lease = vm::lock_storage(vm_id).unwrap();
        state.running.lock().unwrap().insert(vm_id.into(), make_running_vm(child, lease, 1));
        let escalation = force_stop(vm_id, state).unwrap();

        // Same process, new generation: the guest restarted in place.
        state.running.lock().unwrap()[vm_id].run_id.store(2, Ordering::Release);
        assert!(
            force_stop(vm_id, state).is_none(),
            "one escalation per child, not per generation"
        );
        escalation.run(state, Duration::ZERO);
        let status = exit_within(state, vm_id, Duration::from_secs(3))
            .expect("an in-place Restart must not cancel the kill");
        assert_eq!(status.signal(), Some(libc::SIGKILL));
    });
}

#[test]
fn force_stop_escalation_never_reaches_a_new_child() {
    with_force_stop_state(|root, state, vm_id| {
        let child = spawn_with_term_trap(root, "first", "");
        let lease = vm::lock_storage(vm_id).unwrap();
        state.running.lock().unwrap().insert(vm_id.into(), make_running_vm(child, lease, 1));
        let first = force_stop(vm_id, state).unwrap();

        let mut old = state.running.lock().unwrap().remove(vm_id).unwrap();
        let _ = unsafe { libc::kill(-(old.child.id() as libc::pid_t), libc::SIGKILL) };
        old.child.wait().unwrap();
        drop(old);
        // The same run id proves that it is the child, not a number, that is compared.
        let child = spawn_with_term_trap(root, "second", "");
        let lease = vm::lock_storage(vm_id).unwrap();
        state.running.lock().unwrap().insert(vm_id.into(), make_running_vm(child, lease, 1));
        first.run(state, Duration::ZERO);
        assert!(
            exit_within(state, vm_id, Duration::from_millis(200)).is_none(),
            "a new child must survive the old child's escalation"
        );
        assert!(
            force_stop(vm_id, state).is_some(),
            "a new child arms its own escalation"
        );
    });
}

#[test]
fn an_engine_killed_by_a_signal_before_admission_is_reported_but_a_force_stop_is_not() {
    with_force_stop_state(|_, state, vm_id| {
        let mut die = |run_id: u64, force_stopped: bool| {
            let mut child = Command::new("/bin/sh").args(["-c", "kill -KILL $$"]).spawn().unwrap();
            child.wait().unwrap();
            let mut rv = make_running_vm(child, vm::lock_storage(vm_id).unwrap(), run_id);
            rv.managed_by_sheep = true;
            if force_stopped {
                let mut states = state.inspector.lock().unwrap();
                states.entry(vm_id.into()).or_default().force_stopped_child =
                    Some(Arc::clone(&rv.run_id));
            }
            state.running.lock().unwrap().insert(vm_id.into(), rv);
            let events = refresh_running_vms(&mut state.running.lock().unwrap(), &state.inspector);
            assert_eq!(events.len(), 1);
            state.inspector.lock().unwrap()[vm_id].admission_timeout.clone()
        };
        let report = die(1, false).expect("a signal death before admission must be explained");
        assert!(report.failed);
        assert_eq!(report.exit_signal.as_deref(), Some("signal 9 (SIGKILL)"));
        assert_eq!(die(2, true), None, "Force Stop is an ordinary stop");
        assert!(die(3, false).is_some(), "a stale Force Stop must not hide a later crash");
    });
}

#[test]
fn snapshot_atapi0_retention_survives_app_update_and_prune_and_gcs_on_delete() {
    let tmp = TempDir::new("ss-atapi0-retain-e2e");
    let library = tmp.path.join("VMs");
    let vm_id = "retain-atapi0.sheepvm";
    let vm_dir = library.join(vm_id);
    fs::create_dir_all(&vm_dir).unwrap();
    let system = vm_dir.join("system.dsk");
    fs::write(&system, b"system-disk").unwrap();

    vm::test_with_library_root(&library, || {
        let services = crate::guest_services::Session::new().unwrap();
        let session_cd = services.disc(crate::guest_services::Disc::Updates);
        fs::create_dir_all(session_cd.parent().unwrap()).unwrap();
        let cd_v1_bytes = b"SHEEPSTATION-UNIFIED-CD-V1";
        fs::write(&session_cd, cd_v1_bytes).unwrap();
        let sha_v1 = sha256_hex(cd_v1_bytes);

        let mut profile = make_in_memory_native_profile(
            vm_id,
            "Atapi0 Retain",
            vm::NEWWORLD_BOOT_INSTALLED,
        );
        profile.system_disk = Some(system.to_string_lossy().into_owned());
        profile.runtime_optical_media = Some(session_cd.to_string_lossy().into_owned());
        write_manifest(&library, std::slice::from_ref(&profile));

        let snap_root = crate::snapshots::snapshots_root(&vm_dir);
        let snap_id = "snap-susp-1";
        let bundle_dir = snap_root.join(snap_id);
        fs::create_dir_all(&bundle_dir).unwrap();
        let manifest = serde_json::json!({
            "format_version": 1,
            "snapshot_uuid": "uuid-atapi0",
            "created_unix_ms": 1_750_000_000_000u64,
            "build_id": "test",
            "profile": "newworld-native-product-v0228",
            "rom_digest_sha256": "a".repeat(64),
            "rom_version": "v02.28",
            "machine_form_factor": "desktop",
            "pvr": 0x000c_0000u32,
            "ram_size_bytes": 256u64 * 1024 * 1024,
            "ram_page_size": 16384u64,
            "ram_offset": 0u64,
            "ram_layout": {
                "ram": { "filename": "ram.bin", "size_bytes": 16384, "payload_bytes": 16384, "sha256": "b".repeat(64) },
                "emu_lowmem": { "filename": "emu.bin", "size_bytes": 16384, "payload_bytes": 16384, "sha256": "c".repeat(64) },
                "vram": { "filename": "vram.bin", "size_bytes": 16384, "sha256": "d".repeat(64), "width": 640, "height": 480, "depth": 32, "bytes_per_row": 2560 },
                "nvram": { "filename": "nvram.bin", "size_bytes": 8192, "payload_bytes": 8192, "sha256": "e".repeat(64) },
                "state": { "filename": "state.bin", "size_bytes": 4096, "payload_bytes": 4096, "sha256": "f".repeat(64) },
            },
            "disks": [{
                "role": "atapi0",
                "path": session_cd.to_string_lossy(),
                "size_bytes": cd_v1_bytes.len() as u64,
                "sha256": sha_v1,
                "read_only": true,
                "mounted": true
            }],
            "clock_policy": { "mode": "frozen", "ticks_16a": 1, "mac_time_20c": 2, "tb_raw": 3 },
            "network": { "mac_address": "52:54:00:12:34:56", "mode": "slirp" },
            "snapshot_digest": "1".repeat(64),
        });
        fs::write(
            bundle_dir.join(crate::snapshots::MANIFEST_FILENAME),
            serde_json::to_vec_pretty(&manifest).unwrap(),
        )
        .unwrap();
        crate::snapshots::set_snapshot_label(
            &snap_root,
            snap_id,
            crate::snapshots::SUSPENDED_SNAPSHOT_NAME,
        )
        .unwrap();

        let parsed = crate::snapshots::load_manifest(&bundle_dir).unwrap();
        let retained = crate::snapshots::retain_snapshot_optical(&vm_dir, &parsed)
            .unwrap()
            .expect("retained atapi0 path");
        assert_eq!(
            retained,
            crate::snapshots::snapshot_optical_path(&vm_dir, &sha_v1).unwrap()
        );

        // Simulate VM exit + SheepStation app update: session disc dropped & pruned,
        // runtime_optical_media cleared (or replaced with new CD SHA-256).
        drop(services);
        assert!(!session_cd.exists());
        let pruned = prune_session_optical_media(vm::get_profile(vm_id).unwrap()).unwrap();
        assert_eq!(pruned.runtime_optical_media, None);
        assert!(retained.is_file(), "prune_session_optical_media must never unlink snapshot-optical/");

        let cd_v2 = tmp.path.join("app-v2/SheepStation.img");
        fs::create_dir_all(cd_v2.parent().unwrap()).unwrap();
        fs::write(&cd_v2, b"SHEEPSTATION-UNIFIED-CD-V2-DIFFERENT-HASH").unwrap();
        vm::set_runtime_optical_media(vm_id, Some(cd_v2.to_string_lossy().into_owned())).unwrap();

        // Preflight restore succeeds using retained snapshot-optical/<sha256>.img despite v2 mismatch.
        crate::commands::snapshots::preflight_restore_vm_snapshot(vm_id, snap_id).unwrap();
        let resolved = crate::snapshots::resolve_snapshot_atapi0_image(
            &vm_dir,
            &parsed,
            Some(&cd_v2),
        )
        .unwrap()
        .unwrap();
        assert_eq!(resolved, retained);

        // Post-Resume confirmed state updates runtime_optical_media and keeps retained image across
        // Suspended prune while the resumed VM runs.
        let resumed = vm::set_runtime_optical_media(
            vm_id,
            Some(retained.to_string_lossy().into_owned()),
        )
        .unwrap();
        assert_eq!(
            resumed.runtime_optical_media.as_deref(),
            Some(retained.to_str().unwrap())
        );
        assert_eq!(
            crate::snapshots::prune_other_suspended_snapshots_preserving_optical(
                &snap_root,
                None,
                Some(&retained),
            ),
            1
        );
        assert!(retained.is_file());

        // Cold-boot / VM-exit prune clears runtime_optical_media WITHOUT unlinking snapshot-optical/,
        // and explicit GC removes the now-unreferenced file.
        let after_exit = prune_session_optical_media(resumed).unwrap();
        assert_eq!(after_exit.runtime_optical_media, None);
        assert!(retained.is_file());
        crate::snapshots::gc_snapshot_optical(&snap_root, None);
        assert!(!retained.exists());
    });
}

#[test]
fn save_snapshot_refuses_transient_disk_in_hle_disk_0() {
    let tmp = TempDir::new("ss-save-transient-disk");
    let library = tmp.path.join("VMs");
    let vm_id = "transient-disk-save.sheepvm";
    let vm_dir = library.join(vm_id);
    fs::create_dir_all(&vm_dir).unwrap();
    let system = vm_dir.join("system.dsk");
    fs::write(&system, b"system-disk").unwrap();

    let mut profile = make_in_memory_native_profile(
        vm_id,
        "Transient Disk Save",
        vm::NEWWORLD_BOOT_INSTALLED,
    );
    profile.system_disk = Some(system.to_string_lossy().into_owned());
    write_manifest(&library, &[profile]);

    vm::test_with_library_root(&library, || {
        let state = test_app_state();
        let lease = vm::lock_storage(vm_id).unwrap();
        let (vm_guard, _) = RunningVmChildGuard::spawn_sleep(&state, vm_id, lease, 1);

        {
            let running = state.running.lock().unwrap();
            let rv = running.get(vm_id).unwrap();
            rv.set_transient_disk_attached(Some("/tmp/SheepStation.img".to_string()));
            assert!(rv.has_transient_disk_attached());
        }

        let err = crate::commands::snapshots::save_vm_snapshot_for_state(
            vm_id,
            Some("ShouldFail".to_string()),
            Some(false),
            true,
            &state,
        )
        .unwrap_err();
        assert!(err.contains(".Disk"), "unexpected error: {err}");

        {
            let running = state.running.lock().unwrap();
            let rv = running.get(vm_id).unwrap();
            rv.set_transient_disk_attached(None);
            assert!(!rv.has_transient_disk_attached());
        }

        vm_guard.stop_and_reap();
    });
}

#[test]
fn save_snapshot_keep_quiesced_pre_retains_optical_and_never_leaves_cpu_parked_on_post_save_failure() {
    let build_manifest_json = |cd_path: &Path, cd_bytes: &[u8], sha: &str| {
        serde_json::json!({
            "format_version": 1,
            "snapshot_uuid": "uuid-b1-test",
            "created_unix_ms": 1_750_000_000_000u64,
            "build_id": "test",
            "profile": "newworld-native-product-v0228",
            "rom_digest_sha256": "a".repeat(64),
            "rom_version": "v02.28",
            "machine_form_factor": "desktop",
            "pvr": 0x000c_0000u32,
            "ram_size_bytes": 256u64 * 1024 * 1024,
            "ram_page_size": 16384u64,
            "ram_offset": 0u64,
            "ram_layout": {
                "ram": { "filename": "ram.bin", "size_bytes": 16384, "payload_bytes": 16384, "sha256": "b".repeat(64) },
                "emu_lowmem": { "filename": "emu.bin", "size_bytes": 16384, "payload_bytes": 16384, "sha256": "c".repeat(64) },
                "vram": { "filename": "vram.bin", "size_bytes": 16384, "sha256": "d".repeat(64), "width": 640, "height": 480, "depth": 32, "bytes_per_row": 2560 },
                "nvram": { "filename": "nvram.bin", "size_bytes": 8192, "payload_bytes": 8192, "sha256": "e".repeat(64) },
                "state": { "filename": "state.bin", "size_bytes": 4096, "payload_bytes": 4096, "sha256": "f".repeat(64) },
            },
            "disks": [{
                "role": "atapi0",
                "path": cd_path.to_string_lossy(),
                "size_bytes": cd_bytes.len() as u64,
                "sha256": sha,
                "read_only": true,
                "mounted": true
            }],
            "clock_policy": { "mode": "frozen", "ticks_16a": 1, "mac_time_20c": 2, "tb_raw": 3 },
            "network": { "mac_address": "52:54:00:12:34:56", "mode": "slirp" },
            "snapshot_digest": "1".repeat(64),
        })
    };

    #[derive(Clone, Copy)]
    enum Case {
        PreRetainSuccess,
        MissingOpticalAbortsBeforeRpc,
        PostSaveLabelFailWakeSucceeds,
        PostSaveOpticalFailWakeSucceeds,
        PostSaveLabelFailWakeFailsStopsVm,
    }

    for case in [
        Case::PreRetainSuccess,
        Case::MissingOpticalAbortsBeforeRpc,
        Case::PostSaveLabelFailWakeSucceeds,
        Case::PostSaveOpticalFailWakeSucceeds,
        Case::PostSaveLabelFailWakeFailsStopsVm,
    ] {
        let tmp = TempDir::new("ss-b1-quiesced");
        let sock = TempSocket::new("ss-b1-rpc");
        let library = tmp.path.join("VMs");
        let vm_id = "b1-quiesced.sheepvm";
        let vm_dir = library.join(vm_id);
        fs::create_dir_all(&vm_dir).unwrap();
        let system = vm_dir.join("system.dsk");
        fs::write(&system, b"system-disk").unwrap();

        let cd_path = tmp.path.join("SheepStation.img");
        let cd_bytes = b"PRE-RETAIN-OPTICAL-CONTENT";
        let cd_sha = sha256_hex(cd_bytes);
        if !matches!(
            case,
            Case::MissingOpticalAbortsBeforeRpc | Case::PostSaveOpticalFailWakeSucceeds
        ) {
            fs::write(&cd_path, cd_bytes).unwrap();
        }

        let mut profile =
            make_in_memory_native_profile(vm_id, "B1 Test", vm::NEWWORLD_BOOT_INSTALLED);
        profile.system_disk = Some(system.to_string_lossy().into_owned());
        profile.runtime_optical_media = (!matches!(case, Case::PostSaveOpticalFailWakeSucceeds))
            .then(|| cd_path.to_string_lossy().into_owned());
        write_manifest(&library, &[profile]);
        fs::write(
            vm_dir.join("rpc_socket"),
            sock.path.to_string_lossy().as_bytes(),
        )
        .unwrap();

        if matches!(
            case,
            Case::PostSaveLabelFailWakeSucceeds | Case::PostSaveLabelFailWakeFailsStopsVm
        ) {
            // Make set_snapshot_label fail AFTER save_snapshot parks the guest CPU.
            fs::create_dir_all(crate::snapshots::snapshots_root(&vm_dir).join(".labels.json"))
                .unwrap();
        }

        let expected_retained =
            crate::snapshots::snapshot_optical_path(&vm_dir, &cd_sha).unwrap();
        let manifest_value = build_manifest_json(&cd_path, cd_bytes, &cd_sha);

        let save_calls = Arc::new(AtomicUsize::new(0));
        let wake_calls = Arc::new(AtomicUsize::new(0));
        let retained_before_rpc = Arc::new(AtomicBool::new(false));
        let cpu_parked = Arc::new(AtomicBool::new(false));

        let save_calls_srv = Arc::clone(&save_calls);
        let wake_calls_srv = Arc::clone(&wake_calls);
        let retained_srv = Arc::clone(&retained_before_rpc);
        let parked_srv = Arc::clone(&cpu_parked);
        let expected_retained_srv = expected_retained.clone();
        let wake_should_succeed = matches!(
            case,
            Case::PostSaveLabelFailWakeSucceeds | Case::PostSaveOpticalFailWakeSucceeds
        );

        let listener = UnixListener::bind(&sock.path).unwrap();
        let stop_srv = Arc::new(AtomicBool::new(false));
        let stop_flag = Arc::clone(&stop_srv);

        let server = std::thread::spawn(move || {
            let _ = listener.set_nonblocking(true);
            while !stop_flag.load(Ordering::Acquire) {
                match listener.accept() {
                    Ok((mut stream, _)) => {
                        let _ = stream.set_nonblocking(false);
                        let _ = stream.set_read_timeout(Some(Duration::from_millis(200)));
                        while !stop_flag.load(Ordering::Acquire) {
                            let start = match read_rpc_i32(&mut stream) {
                                Ok(v) => v,
                                Err(e)
                                    if matches!(
                                        e.kind(),
                                        std::io::ErrorKind::WouldBlock
                                            | std::io::ErrorKind::TimedOut
                                    ) =>
                                {
                                    continue;
                                }
                                Err(_) => break,
                            };
                            assert_eq!(start, rpc_client::RPC_MESSAGE_START);
                            let method = read_rpc_i32(&mut stream).unwrap();
                            if method == rpc_client::METHOD_SAVE_SNAPSHOT {
                                assert_eq!(
                                    read_rpc_i32(&mut stream).unwrap(),
                                    rpc_client::RPC_TYPE_STRING
                                );
                                let len = read_rpc_i32(&mut stream).unwrap() as usize;
                                let mut buf = vec![0u8; len];
                                stream.read_exact(&mut buf).unwrap();
                                let out_dir = PathBuf::from(String::from_utf8(buf).unwrap());
                                assert_eq!(
                                    read_rpc_i32(&mut stream).unwrap(),
                                    rpc_client::RPC_TYPE_INT32
                                );
                                let mode = read_rpc_i32(&mut stream).unwrap();
                                assert_eq!(mode & 2, 2, "keep_quiesced flag must be set");
                                assert_eq!(
                                    read_rpc_i32(&mut stream).unwrap(),
                                    rpc_client::RPC_MESSAGE_END
                                );

                                save_calls_srv.fetch_add(1, Ordering::SeqCst);
                                if expected_retained_srv.is_file() {
                                    retained_srv.store(true, Ordering::Release);
                                }
                                parked_srv.store(true, Ordering::Release);
                                fs::create_dir_all(&out_dir).unwrap();
                                fs::write(
                                    out_dir.join(crate::snapshots::MANIFEST_FILENAME),
                                    serde_json::to_vec_pretty(&manifest_value).unwrap(),
                                )
                                .unwrap();
                                let reply = serde_json::json!({
                                    "ok": true,
                                    "path": out_dir.to_string_lossy(),
                                    "snapshot_uuid": "uuid-b1-test",
                                    "snapshot_digest": "1".repeat(64),
                                });
                                write_rpc_string_reply(&mut stream, &reply.to_string()).unwrap();
                            } else if method == rpc_client::METHOD_SET_VM_SLEEP {
                                assert_eq!(
                                    read_rpc_i32(&mut stream).unwrap(),
                                    rpc_client::RPC_TYPE_INT32
                                );
                                let sleeping = read_rpc_i32(&mut stream).unwrap();
                                assert_eq!(
                                    read_rpc_i32(&mut stream).unwrap(),
                                    rpc_client::RPC_TYPE_STRING
                                );
                                let len = read_rpc_i32(&mut stream).unwrap() as usize;
                                let mut buf = vec![0u8; len];
                                stream.read_exact(&mut buf).unwrap();
                                assert_eq!(
                                    read_rpc_i32(&mut stream).unwrap(),
                                    rpc_client::RPC_MESSAGE_END
                                );
                                wake_calls_srv.fetch_add(1, Ordering::SeqCst);
                                let reply = if sleeping == 0 && wake_should_succeed {
                                    parked_srv.store(false, Ordering::Release);
                                    serde_json::json!({ "ok": true, "sleeping": false })
                                } else {
                                    serde_json::json!({ "ok": false, "sleeping": true })
                                };
                                write_rpc_string_reply(&mut stream, &reply.to_string()).unwrap();
                            } else {
                                panic!("unexpected RPC method {method}");
                            }
                        }
                    }
                    Err(e) if e.kind() == std::io::ErrorKind::WouldBlock => {
                        std::thread::sleep(Duration::from_millis(10));
                    }
                    Err(_) => break,
                }
            }
        });

        vm::test_with_library_root(&library, || {
            let state = test_app_state();
            let lease = vm::lock_storage(vm_id).unwrap();
            let (vm_guard, child_pid) = RunningVmChildGuard::spawn_sleep(&state, vm_id, lease, 1);

            let res = crate::commands::snapshots::save_vm_snapshot_for_state(
                vm_id,
                Some(crate::snapshots::SUSPENDED_SNAPSHOT_NAME.to_string()),
                Some(false),
                true,
                &state,
            );

            match case {
                Case::PreRetainSuccess => {
                    let summary = res.expect("pre-retain + save_snapshot should succeed");
                    assert_eq!(save_calls.load(Ordering::SeqCst), 1);
                    assert!(
                        retained_before_rpc.load(Ordering::Acquire),
                        "runtime_optical_media must be retained BEFORE save_snapshot parks the CPU"
                    );
                    assert!(expected_retained.is_file());
                    assert_eq!(summary.name.as_deref(), Some("Suspended"));
                    assert!(cpu_parked.load(Ordering::Acquire));
                    vm_guard.stop_and_reap();
                }
                Case::MissingOpticalAbortsBeforeRpc => {
                    assert!(res.is_err(), "missing runtime_optical_media must fail pre-retain");
                    assert_eq!(
                        save_calls.load(Ordering::SeqCst),
                        0,
                        "save_snapshot RPC must not be called when optical pre-retain fails"
                    );
                    assert!(!cpu_parked.load(Ordering::Acquire));
                    assert!(state.running.lock().unwrap().contains_key(vm_id));
                    assert!(pid_alive(child_pid));
                    vm_guard.stop_and_reap();
                }
                Case::PostSaveLabelFailWakeSucceeds | Case::PostSaveOpticalFailWakeSucceeds => {
                    assert!(res.is_err(), "post-save failure must return Err");
                    assert_eq!(save_calls.load(Ordering::SeqCst), 1);
                    assert_eq!(wake_calls.load(Ordering::SeqCst), 1);
                    assert!(
                        !cpu_parked.load(Ordering::Acquire),
                        "guest CPU must be unparked when post-save fails with keep_quiesced=true"
                    );
                    assert!(state.running.lock().unwrap().contains_key(vm_id));
                    assert!(pid_alive(child_pid));
                    assert!(
                        crate::snapshots::list_snapshots(&crate::snapshots::snapshots_root(&vm_dir))
                            .unwrap()
                            .is_empty(),
                        "failed snapshot bundle must be cleaned up"
                    );
                    vm_guard.stop_and_reap();
                }
                Case::PostSaveLabelFailWakeFailsStopsVm => {
                    assert!(res.is_err(), "post-save label failure must return Err");
                    assert_eq!(save_calls.load(Ordering::SeqCst), 1);
                    assert_eq!(wake_calls.load(Ordering::SeqCst), 1);
                    assert!(
                        !state.running.lock().unwrap().contains_key(vm_id),
                        "Mac must be removed and stopped if waking parked CPU fails"
                    );
                    assert!(
                        !pid_alive(child_pid),
                        "parked child pid {child_pid} must be stopped and reaped"
                    );
                    assert!(
                        crate::snapshots::list_snapshots(&crate::snapshots::snapshots_root(&vm_dir))
                            .unwrap()
                            .is_empty(),
                        "failed snapshot bundle must be cleaned up"
                    );
                    vm_guard.stop_and_reap();
                }
            }
        });

        stop_srv.store(true, Ordering::Release);
        server.join().unwrap();
    }
}
