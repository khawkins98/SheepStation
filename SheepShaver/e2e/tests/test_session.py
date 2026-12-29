"""Offline tests for ``sse2e.session``, layer hygiene, and runner shims (#3537)."""
from __future__ import annotations

import ast
import json
import os
from pathlib import Path
from types import SimpleNamespace

import pytest

from sse2e import guest_software_update, hilite, native_nvram, rpc, session, siliconsheep, uidump

E2E_DIR = Path(__file__).resolve().parents[1]
SSE2E_DIR = E2E_DIR / "sse2e"


def _imported_top_modules(path: Path) -> set[str]:
    tree = ast.parse(path.read_text(encoding="utf-8"), filename=str(path))
    found: set[str] = set()
    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            for alias in node.names:
                found.add(alias.name.split(".")[0])
        elif isinstance(node, ast.ImportFrom) and node.module:
            found.add(node.module.split(".")[0])
    return found


def test_sse2e_has_zero_up_imports_into_runners():
    """No file under sse2e/ may import any run_* CLI runner module (#3537)."""
    offenders: dict[str, list[str]] = {}
    for path in sorted(SSE2E_DIR.rglob("*.py")):
        up = sorted(name for name in _imported_top_modules(path) if name.startswith("run_"))
        if up:
            offenders[str(path.relative_to(E2E_DIR))] = up
    assert offenders == {}


def test_benchmark_and_photoshop_smoke_have_no_circular_import():
    """Neither run_newworld_benchmark nor run_photoshop_smoke imports the other."""
    bench_imports = _imported_top_modules(E2E_DIR / "run_newworld_benchmark.py")
    smoke_imports = _imported_top_modules(E2E_DIR / "run_photoshop_smoke.py")
    assert "run_photoshop_smoke" not in bench_imports
    assert "run_newworld_benchmark" not in smoke_imports


def test_stale_up_import_and_exit75_comments_removed():
    native_src = (SSE2E_DIR / "native_nvram.py").read_text(encoding="utf-8")
    nvram_app_src = (SSE2E_DIR / "nvram_app.py").read_text(encoding="utf-8")
    assert "nvram_lane imports run_newworld" not in native_src
    assert "exit-75 Restart" not in nvram_app_src


def test_backwards_compatible_runner_shims_and_monkeypatch_forwarding(monkeypatch):
    import run_golden_path
    import run_hilite_persistence
    import run_newworld
    import run_newworld_benchmark
    import run_photoshop_smoke
    import run_siliconsheep_import

    for name in (
        "HostExclusiveLease",
        "HostExclusiveError",
        "LifecycleLeaseGuard",
        "LifecycleLeaseIdentity",
        "LifecycleLeaseError",
        "LifecycleLeaseNotPublished",
        "LifecycleLeaseExited",
        "OutputReader",
        "lifecycle_lease_identity",
        "wait_for_lifecycle_lease",
        "revalidate_lifecycle_lease",
        "stop_unbound_relay",
        "final_artifact_refusal",
    ):
        assert getattr(run_newworld, name) is getattr(session, name)

    for name in (
        "SlotRunner",
        "LeaseBoundClient",
        "wait_for_port",
        "classify_lease_refusal",
        "format_slot_outcome",
        "slot_teardown_settle_s",
        "file_sha256",
        "git_revision",
        "validate_launch_provenance",
        "build_media",
    ):
        assert getattr(run_newworld_benchmark, name) is getattr(session, name)

    assert run_photoshop_smoke.BootAdmissionError is session.BootAdmissionError
    assert run_photoshop_smoke._shared_boot_admission is session._shared_boot_admission
    assert run_hilite_persistence.Run is hilite.Run
    assert run_hilite_persistence.drive is hilite.drive
    assert run_hilite_persistence.judge is hilite.judge
    assert run_siliconsheep_import.create_request is siliconsheep.create_request
    assert callable(run_golden_path._launch_home)

    monkeypatch.setattr(run_newworld_benchmark, "wait_for_port", lambda port, timeout=1.0: True)
    assert session.wait_for_port(5900, timeout=0.01) is True

    monkeypatch.setattr(run_hilite_persistence, "free_gib", lambda _p: 42.5)
    assert hilite.free_gib(Path(".")) == 42.5


def test_clone_disk_uses_apfs_clone_and_enforces_headroom(tmp_path, monkeypatch):
    src = tmp_path / "src.dsk"
    src.write_bytes(b"disk-image")
    dst = tmp_path / "out" / "clone.dsk"

    with pytest.raises(session.CloneRefused, match="onto itself"):
        session.clone_disk(src, src)

    seen_cmds: list[list[str]] = []

    def fake_cp_ok(cmd, **_kw):
        seen_cmds.append(cmd)
        Path(cmd[3]).write_bytes(Path(cmd[2]).read_bytes())
        return SimpleNamespace(returncode=0, stdout="", stderr="")

    monkeypatch.setattr(session.subprocess, "run", fake_cp_ok)
    cloned = session.clone_disk(src, dst)
    assert cloned == dst
    assert dst.read_bytes() == b"disk-image"
    assert seen_cmds == [["cp", "-c", str(src), str(dst)]]

    dst2 = tmp_path / "out" / "clone2.dsk"
    monkeypatch.setattr(
        session.subprocess,
        "run",
        lambda cmd, **_kw: SimpleNamespace(returncode=1, stdout="", stderr="cross-volume"),
    )
    with pytest.raises(session.CloneRefused, match="cross-volume"):
        session.clone_disk(src, dst2, allow_full_copy=False)

    monkeypatch.setattr(
        session.shutil,
        "disk_usage",
        lambda _p: SimpleNamespace(total=100, used=90, free=5),
    )
    with pytest.raises(session.CloneRefused, match="no APFS clone possible"):
        session.clone_disk(src, dst2, allow_full_copy=True, headroom_bytes=1024)


def test_clone_disk_makes_readonly_source_clone_writable(tmp_path, monkeypatch):
    src = tmp_path / "master.dsk"
    src.write_bytes(b"disk-image")
    src.chmod(0o444)
    dst = tmp_path / "clone.dsk"

    def fake_cp(cmd, **_kw):
        Path(cmd[3]).write_bytes(Path(cmd[2]).read_bytes())
        Path(cmd[3]).chmod(0o444)
        return SimpleNamespace(returncode=0, stdout="", stderr="")

    monkeypatch.setattr(session.subprocess, "run", fake_cp)
    session.clone_disk(src, dst)
    assert (dst.stat().st_mode & 0o200) != 0
    assert (src.stat().st_mode & 0o200) == 0


def test_apply_su_schedule_and_su_tokens(tmp_path, monkeypatch):
    src = tmp_path / "src.dsk"
    media = tmp_path / "clone.dsk"
    src.write_bytes(b"src")
    media.write_bytes(b"clone")

    result_as_installed: dict[str, object] = {}
    assert session.apply_su_schedule("as-installed", src, media, result_as_installed) is None
    assert result_as_installed["guest_su_schedule"] == "as-installed"
    assert session.su_schedule_token(result_as_installed) == "su_schedule=as-installed"

    monkeypatch.setattr(
        guest_software_update,
        "apply_off",
        lambda m, source=None: {
            "status": "edited",
            "mode": "off",
            "source": str(source),
            "target": str(m),
        },
    )
    monkeypatch.setattr(
        guest_software_update,
        "summary_token",
        lambda edit: f"su_schedule={edit['status']}",
    )

    result_off: dict[str, object] = {}
    edit = session.apply_su_schedule("off", src, media, result_off)
    assert edit is not None and edit["status"] == "edited"
    assert session.su_tokens(result_off) == "su_schedule=edited guest_su=unread"
    result_off["guest_su"] = guest_software_update.Report(
        ready=True,
        requested=True,
        dialog_cleared=True,
        engine_before_request=0,
        engine_after_request=1,
    ).to_dict()
    assert session.su_tokens(result_off) == "su_schedule=edited guest_su=running(engine=0+1 ui=0)"
    assert session.su_tokens(result_off, include_guest_su=False) == "su_schedule=edited"

    with pytest.raises(ValueError, match="unknown guest SU schedule mode"):
        session.apply_su_schedule("never", src, media, {})


def test_lifecycle_lease_identity_and_guard(tmp_path, monkeypatch):
    slot_dir = tmp_path / "slot1"
    run_dir = slot_dir / "runs" / "r1"
    run_dir.mkdir(parents=True)
    lease = slot_dir / "lease"
    binary = tmp_path / "SheepShaver"
    binary.write_text("bin")

    with pytest.raises(session.LifecycleLeaseNotPublished):
        fake_proc = SimpleNamespace(pid=os.getpid(), poll=lambda: None)
        session.wait_for_lifecycle_lease(
            fake_proc,
            invocation_start=100,
            expected_binary=binary,
            expected_label="test-slot",
            timeout=0.0,
            slots_root=tmp_path,
        )

    lease.write_text(
        f"rundir={run_dir}\n"
        "emu_pid=1111\n"
        "start=101\n"
        "wrapper_pid=2222\n"
        "label=test-slot\n"
        f"binary={binary}\n"
    )
    procs = {
        os.getpid(): {"pid": os.getpid(), "ppid": 1, "stat": "S", "cpu": "0:00.10", "command": "python"},
        1111: {"pid": 1111, "ppid": 2222, "stat": "S", "cpu": "0:01.00", "command": str(binary)},
        2222: {"pid": 2222, "ppid": os.getpid(), "stat": "S", "cpu": "0:00.10", "command": "ss-slot-boot.sh"},
    }
    monkeypatch.setattr(session, "_host_processes", lambda: procs)
    monkeypatch.setattr(session.HostExclusiveLease, "_pid_alive", staticmethod(lambda pid: pid in procs))
    ident = session.lifecycle_lease_identity(
        lease,
        invocation_pid=os.getpid(),
        invocation_start=100,
        expected_binary=binary,
        expected_label="test-slot",
        processes=procs,
    )
    assert ident.emulator_pid == 1111
    assert ident.start == 101
    assert ident.rundir_text == str(run_dir.resolve())

    guard = session.LifecycleLeaseGuard(ident, os.getpid(), 100, binary, "test-slot")
    monkeypatch.setattr(session, "revalidate_lifecycle_lease", lambda _id, **_kw: ident)
    guard.verify(require_live=True)

    def raise_exited(_id, **_kw):
        raise session.LifecycleLeaseExited("emulator exited")

    monkeypatch.setattr(session, "revalidate_lifecycle_lease", raise_exited)
    with pytest.raises(session.LifecycleLeaseExited):
        guard.verify(require_live=True)


def test_host_exclusive_lease_refuses_when_boot_lock_active(tmp_path, monkeypatch):
    lease_root = tmp_path / "exclusive"

    monkeypatch.setattr(session, "ns_boot_lock_blocks_exclusive", lambda: True)
    with pytest.raises(TimeoutError, match="ns-boot-lock"):
        with session.HostExclusiveLease(
            idle_seconds=0.0, max_other_cpu=50.0, wait_seconds=0.0, root=lease_root
        ):
            pass

    monkeypatch.setattr(session, "ns_boot_lock_blocks_exclusive", lambda: False)
    monkeypatch.setattr(session, "_host_processes", lambda: {})
    with session.HostExclusiveLease(
        idle_seconds=0.0, max_other_cpu=50.0, wait_seconds=0.0, root=lease_root, admit_busy=True
    ) as held:
        assert held.token
        assert (lease_root / "holders" / f"{os.getpid()}.token").exists()
    assert not (lease_root / "holders" / f"{os.getpid()}.token").exists()


def test_host_exclusive_lease_pcore_instant_admission_despite_high_ecore_or_load5(
    tmp_path, monkeypatch, virtual_time
):
    from sheeplib import host_load

    clock = virtual_time(session)
    # Simulate E-core background builds pushing ps other_cpu=450% and load5=18.0,
    # while dynamic P-core occupancy is quiet (12.0% <= 75.0%).
    monkeypatch.setattr(os, "getloadavg", lambda: (16.0, 18.0, 14.0))
    monkeypatch.setattr(
        session,
        "_host_processes",
        lambda: {900: {"pid": 900, "ppid": 1, "cpu_seconds": 4.5, "stat": "R", "command": "clang"}},
    )
    monkeypatch.setattr(session, "_interval_process_cpu", lambda *_a: {900: 450.0})
    monkeypatch.setattr(session, "_top_other_consumers", lambda *_a: [])

    lease = session.HostExclusiveLease(
        idle_seconds=0.0,
        max_other_cpu=100.0,
        wait_seconds=2.0,
        root=tmp_path / "hx",
        pcore_sampler=lambda _dt, _self_s: {
            "p_cores": [6, 7, 8, 9],
            "pcore_busy_pct": 12.0,
            "pcore_non_self_busy": 12.0,
            "overall_idle_pct": 55.0,
        },
    )
    lease.lock.mkdir(parents=True)
    lease._wait_for_idle(2.0)
    assert clock.sleeps == [1.0]
    assert lease.evidence["admitted_pcore_non_self_busy"] == 12.0

    # When P-core non-self busy > 75%, _wait_for_idle refuses without waiting on load5.
    busy_lease = session.HostExclusiveLease(
        idle_seconds=0.0,
        max_other_cpu=100.0,
        wait_seconds=2.0,
        root=tmp_path / "hx-busy",
        pcore_sampler=lambda _dt, _self_s: {
            "p_cores": [6, 7, 8, 9],
            "pcore_busy_pct": 88.0,
            "pcore_non_self_busy": 88.0,
            "overall_idle_pct": 20.0,
        },
    )
    busy_lease.lock.mkdir(parents=True)
    with pytest.raises(TimeoutError, match="P-core non-self busy <= 75%"):
        busy_lease._wait_for_idle(session.time.monotonic() + 2.0)

    # _monitor_host marks sustained_other_cpu when descendant emulator suffers
    # RUSAGE_INFO_V4 scheduler starvation even if overall P-core busy is moderate.
    emu_pid = 4242
    procs = {
        os.getpid(): {"pid": os.getpid(), "ppid": 1, "cpu_seconds": 0.0, "stat": "S", "command": "pytest"},
        emu_pid: {"pid": emu_pid, "ppid": os.getpid(), "cpu_seconds": 0.0, "stat": "R", "command": "/tmp/SheepShaver"},
    }
    monkeypatch.setattr(session, "_host_processes", lambda: procs)
    monkeypatch.setattr(session, "_interval_process_cpu", lambda *_a: {emu_pid: 20.0})
    step = {"t": 0.0}

    def fake_rusage(pid: int):
        assert pid == emu_pid
        idx = step["t"]
        step["t"] += 1.0
        # d_wall=1.0, d_cpu=0.20 (< 0.40), d_runnable=0.80 -> starvation=0.60 (> 0.30).
        return host_load.PidRusageSnapshot(
            pid=pid,
            monotonic_s=idx,
            user_s=idx * 0.20,
            system_s=0.0,
            cpu_s=idx * 0.20,
            runnable_s=idx * 0.80,
            instructions=int(idx * 1000),
        )

    mon_lease = session.HostExclusiveLease(
        idle_seconds=0.0,
        max_other_cpu=100.0,
        wait_seconds=2.0,
        root=tmp_path / "hx-starved",
        pcore_sampler=lambda _dt, _self_s: {
            "p_cores": [6, 7, 8, 9],
            "pcore_busy_pct": 40.0,
            "pcore_non_self_busy": 35.0,
            "overall_idle_pct": 60.0,
        },
        rusage_sampler=fake_rusage,
    )
    monkeypatch.setattr(mon_lease, "_write_evidence", lambda: None)
    waits = iter([False] * 6 + [True])
    monkeypatch.setattr(mon_lease._stop, "wait", lambda _s: next(waits))
    mon_lease._monitor_host()
    assert mon_lease.evidence["sustained_other_cpu"] is True
    assert mon_lease.evidence["sustained_emu_starvation"] is True


def test_snapshot_transports_and_lease_bound_client(tmp_path, monkeypatch):
    dump_dir = tmp_path / "ui"
    dump_dir.mkdir()
    sample_raw = {"sysVersion": "9.2.2", "ticks": 123, "frontWindow": None}

    monkeypatch.setattr(
        uidump, "snapshot", lambda d, timeout=5.0: uidump.Snapshot({**sample_raw, "dir": str(d)})
    )
    fp_transport = session.FilePollSnapshotTransport(dump_dir)
    fp_snap = fp_transport.snapshot(timeout=2.0)
    assert fp_snap.raw["sysVersion"] == "9.2.2"
    assert isinstance(fp_transport, session.SnapshotTransport)

    seen_methods: list[int] = []

    class FakeRpcClient:
        def invoke_get_string(self, method_id: int) -> str:
            seen_methods.append(method_id)
            return json.dumps(sample_raw)

        def close(self) -> None:
            pass

    rpc_transport = session.RpcMailboxSnapshotTransport(FakeRpcClient())
    rpc_snap = rpc_transport.snapshot()
    assert seen_methods == [session.METHOD_UI_SNAPSHOT]
    assert rpc_snap.raw["ticks"] == 123

    empty_rpc = session.RpcMailboxSnapshotTransport(
        SimpleNamespace(invoke_get_string=lambda _mid: "")
    )
    with pytest.raises(rpc.RpcError, match="empty UI snapshot"):
        empty_rpc.snapshot()

    # LeaseBoundClient gates attribute calls via runner.action() -> verify(require_live=True).
    verify_calls: list[bool] = []
    live = {"ok": True}

    class FakeRunner:
        def verify(self, *, require_live: bool = True) -> None:
            verify_calls.append(require_live)
            if not live["ok"]:
                raise session.LifecycleLeaseExited("stopped")

        def action(self, callback):
            self.verify(require_live=True)
            out = callback()
            self.verify(require_live=True)
            return out

    bound = session.LeaseBoundClient(FakeRunner(), SimpleNamespace(ping=lambda x: f"pong:{x}"))
    assert bound.ping(7) == "pong:7"
    assert verify_calls == [True, True]
    live["ok"] = False
    with pytest.raises(session.LifecycleLeaseExited):
        bound.ping(8)


def test_guest_session_lifecycle_attach_restart_and_shutdown(tmp_path, monkeypatch):
    media = tmp_path / "os922.dsk"
    media.write_bytes(b"disk")
    dump_dir = tmp_path / "ui"
    dump_dir.mkdir()
    run_dir = tmp_path / "slot" / "runs" / "r1"
    run_dir.mkdir(parents=True)
    boot_log = run_dir / "boot.log"
    sock_path = tmp_path / "c20.sock"
    binary = tmp_path / "SheepShaver"
    binary.write_text("bin")

    gen0_log = (
        "[SYSV] osVersion=0x0922\n"
        f"[RPC] C2.0 server listening at {sock_path}\n"
        "[READY] desktop settled\n"
    )
    boot_log.write_text(gen0_log)

    identity = session.LifecycleLeaseIdentity(
        lease_path=tmp_path / "slot" / "lease",
        run_dir=run_dir.resolve(),
        rundir_text=str(run_dir.resolve()),
        label="session-test",
        emulator_pid=43210,
        wrapper_pid=43200,
        start=777,
        binary=binary,
    )
    polls = iter([None, 0])

    class FakeSlotRunner:
        def __init__(self, media_arg, dump_arg, slot_arg, **_kw):
            self.media_arg = media_arg
            self.dump_arg = dump_arg
            self.slot_arg = slot_arg
            self.run_dir = run_dir
            self.boot_log = boot_log
            self.guard = SimpleNamespace(identity=identity)
            self.proc = SimpleNamespace(poll=lambda: next(polls, 0))
            self.started = False
            self.terminated = False
            self.shutdown_requested = False

        def start(self) -> None:
            self.started = True

        def verify(self, *, require_live: bool = True) -> None:
            assert require_live in (True, False)

        def action(self, cb):
            return cb()

        def is_running(self) -> bool:
            return True

        def log_text(self) -> str:
            return self.boot_log.read_text(encoding="utf-8")

        def vnc_port(self) -> int:
            return 5917

        def guarded_client(self, client):
            return session.LeaseBoundClient(self, client)

        def request_shutdown(self) -> None:
            self.shutdown_requested = True

        def wait(self, _timeout: float) -> int:
            return 0

        def slot_outcome(self) -> dict[str, object]:
            return {"status": "ok", "rc": 0}

        def terminate(self) -> None:
            self.terminated = True

    monkeypatch.setattr(session, "_shared_boot_admission", lambda allow_exclusive=False: {"mode": "shared"})
    monkeypatch.setattr(session, "wait_for_port", lambda port, timeout=15.0: port == 5917)
    monkeypatch.setattr(native_nvram, "witness", lambda log, mode: {"mode": mode, "admitted": True})
    monkeypatch.setattr(native_nvram, "store_witness", lambda _native: {"valid": True})

    fake_vnc = SimpleNamespace(closed=False, key=lambda k: k, close=lambda: None)
    fake_rpc = SimpleNamespace(
        invoke_get_string=lambda mid: json.dumps({"sysVersion": "9.2.2", "mid": mid}),
        close=lambda: None,
    )

    sess = session.GuestSession(
        media,
        dump_dir,
        slot=3,
        admission_mode="shared",
        console_transport="vnc",
        native=native_nvram.LaunchInputs(mode="on", bundle=tmp_path / "vm.sheepvm"),
        runner_factory=FakeSlotRunner,
        vnc_factory=lambda port: SimpleNamespace(port=port, raw=fake_vnc, close=lambda: None),
        rpc_factory=lambda endpoint, timeout: SimpleNamespace(
            endpoint=endpoint,
            timeout=timeout,
            invoke_get_string=fake_rpc.invoke_get_string,
            close=fake_rpc.close,
        ),
    )

    with sess:
        assert sess.lease_identity == identity
        assert sess.resolve_vnc_port() == 5917

        vnc_client = sess.attach_vnc()
        assert vnc_client.port == 5917

        rpc_client = sess.attach_rpc()
        assert rpc_client.endpoint == sock_path

        sess.snapshot_transport = session.RpcMailboxSnapshotTransport(rpc_client)
        snap = sess.snapshot()
        assert snap.raw["mid"] == session.METHOD_UI_SNAPSHOT

        # Same-PID Restart: append Reset/Unwind + gen1 Ready markers without changing PID/start/port.
        boot_log.write_text(
            gen0_log
            + f"{session.RESET_ACK_MARKER}\n"
            + f"{session.CUDA_UNWIND_MARKER}\n"
            + f"{session.NVRAM_RESTART_RETAINED_MARKER}\n"
            + "[SYSV] osVersion=0x0922\n"
            + f"{session.READY_MARKER}\n"
        )
        epoch = sess.await_same_pid_restart(unwind_timeout=1.0, ready_timeout=1.0)
        assert epoch.epoch == 1
        assert epoch.emu_pid == 43210
        assert epoch.start == 777
        assert epoch.vnc_port == 5917
        assert epoch.native_retained is True
        assert sess.epoch == 1

        # Shutdown completes cleanly via shutdown_wait.
        boot_log.write_text(boot_log.read_text() + f"{session.POWERDOWN_ACK_MARKER}\n")
        monkeypatch.setattr(
            session.shutdown_wait,
            "wait_for_shutdown",
            lambda **_kw: SimpleNamespace(to_dict=lambda: {"reason": "exited", "exit_code": 0}),
        )
        summary = sess.shutdown(timeout=10.0)
        assert summary["exit_code"] == 0
        assert summary["powerdown"] is True
        assert summary["epoch"] == 1
        assert summary["lease"]["emu_pid"] == 43210

    assert sess.runner.terminated is True


def test_guest_session_enter_and_start_release_exclusive_lease_on_failure(tmp_path, monkeypatch):
    media = tmp_path / "m.dsk"
    media.write_bytes(b"disk")
    lease_root = tmp_path / "excl"
    monkeypatch.setattr(session, "ns_boot_lock_blocks_exclusive", lambda: False)
    monkeypatch.setattr(session, "_host_processes", lambda: {})

    runners: list[SimpleNamespace] = []

    def failing_runner(*_a, **_kw):
        state = SimpleNamespace(terminated=False)

        def start():
            raise session.LifecycleLeaseNotPublished("boom")

        def terminate():
            state.terminated = True

        state.start = start
        state.terminate = terminate
        runners.append(state)
        return state

    # 1. Context-manager __enter__() failure must close the runner and release HostExclusiveLease.
    lease1 = session.HostExclusiveLease(
        idle_seconds=0.0,
        max_other_cpu=50.0,
        wait_seconds=1.0,
        root=lease_root,
        admit_busy=True,
    )
    sess1 = session.GuestSession(
        media,
        tmp_path / "ui1",
        admission_mode="exclusive",
        host_exclusive_lease=lease1,
        runner_factory=failing_runner,
    )
    with pytest.raises(session.LifecycleLeaseNotPublished, match="boom"):
        with sess1:
            pass
    assert not (lease_root / "holders" / f"{os.getpid()}.token").exists()
    assert lease1._monitor is not None and not lease1._monitor.is_alive()
    assert runners[0].terminated is True
    assert sess1.admission is None

    # 2. Direct start() failure (even after an earlier admit()) must release HostExclusiveLease.
    lease2 = session.HostExclusiveLease(
        idle_seconds=0.0,
        max_other_cpu=50.0,
        wait_seconds=1.0,
        root=lease_root,
        admit_busy=True,
    )
    sess2 = session.GuestSession(
        media,
        tmp_path / "ui2",
        admission_mode="exclusive",
        host_exclusive_lease=lease2,
        runner_factory=failing_runner,
    )
    sess2.admit()
    assert (lease_root / "holders" / f"{os.getpid()}.token").exists()
    with pytest.raises(session.LifecycleLeaseNotPublished, match="boom"):
        sess2.start()
    assert not (lease_root / "holders" / f"{os.getpid()}.token").exists()
    assert lease2._monitor is not None and not lease2._monitor.is_alive()
    assert runners[1].terminated is True
    assert sess2.admission is None


def test_guest_session_close_releases_exclusive_lease_when_terminate_raises(tmp_path, monkeypatch):
    media = tmp_path / "m.dsk"
    media.write_bytes(b"disk")
    lease_root = tmp_path / "excl"
    monkeypatch.setattr(session, "ns_boot_lock_blocks_exclusive", lambda: False)
    monkeypatch.setattr(session, "_host_processes", lambda: {})

    run_dir = tmp_path / "slot" / "runs" / "r1"
    run_dir.mkdir(parents=True)
    binary = tmp_path / "SheepShaver"
    binary.write_text("bin")
    identity = session.LifecycleLeaseIdentity(
        lease_path=tmp_path / "slot" / "lease",
        run_dir=run_dir,
        rundir_text=str(run_dir),
        label="close-test",
        emulator_pid=1234,
        wrapper_pid=1230,
        start=100,
        binary=binary,
    )

    def broken_terminate():
        raise RuntimeError("terminate failed")

    runner = SimpleNamespace(
        start=lambda: None,
        terminate=broken_terminate,
        guard=SimpleNamespace(identity=identity),
    )
    lease = session.HostExclusiveLease(
        idle_seconds=0.0,
        max_other_cpu=50.0,
        wait_seconds=1.0,
        root=lease_root,
        admit_busy=True,
    )
    sess = session.GuestSession(
        media,
        tmp_path / "ui",
        admission_mode="exclusive",
        host_exclusive_lease=lease,
        runner_factory=lambda *_a, **_kw: runner,
    )
    with pytest.raises(RuntimeError, match="terminate failed"):
        with sess:
            assert (lease_root / "holders" / f"{os.getpid()}.token").exists()
    assert not (lease_root / "holders" / f"{os.getpid()}.token").exists()
    assert lease._monitor is not None and not lease._monitor.is_alive()
    assert sess.admission is None


def test_slot_runner_start_cleans_up_unbound_relay_on_failure(tmp_path, monkeypatch):
    events: list[str] = []

    class RunningUnboundRelay:
        pid = 9999
        stdout = iter(())
        returncode = None

        def poll(self):
            return self.returncode

        def terminate(self):
            events.append("terminate")
            self.returncode = -15

        def wait(self, timeout=None):
            events.append(f"wait:{timeout}")
            return self.returncode

        def kill(self):
            pytest.fail("no SIGKILL without a bound lease")

    monkeypatch.setattr(session.subprocess, "Popen", lambda *_a, **_kw: RunningUnboundRelay())
    monkeypatch.setattr(
        session,
        "wait_for_lifecycle_lease",
        lambda *_a, **_kw: (_ for _ in ()).throw(session.LifecycleLeaseNotPublished("missing")),
    )
    runner = session.SlotRunner(tmp_path / "disk.dsk", tmp_path / "ui", slot=3)
    with pytest.raises(session.LifecycleLeaseNotPublished, match="missing"):
        runner.start()
    assert events == ["terminate", "wait:15.0"]
    assert runner.proc is not None and runner.proc.poll() == -15


def test_guest_session_attach_vnc_and_rpc_cleanup_on_verify_error_and_reattach(tmp_path, monkeypatch):
    media = tmp_path / "m.dsk"
    media.write_bytes(b"disk")
    run_dir = tmp_path / "slot" / "runs" / "r1"
    run_dir.mkdir(parents=True)
    sock_path = tmp_path / "c20.sock"
    boot_log = run_dir / "boot.log"
    boot_log.write_text(f"[RPC] C2.0 server listening at {sock_path}\n")
    binary = tmp_path / "SheepShaver"
    binary.write_text("bin")
    identity = session.LifecycleLeaseIdentity(
        lease_path=tmp_path / "slot" / "lease",
        run_dir=run_dir,
        rundir_text=str(run_dir),
        label="attach-test",
        emulator_pid=5678,
        wrapper_pid=5670,
        start=200,
        binary=binary,
    )

    fail_post_verify = {"vnc": False, "rpc": False}

    class VerifyFailingRunner:
        def __init__(self, *_a, **_kw):
            self.run_dir = run_dir
            self.guard = SimpleNamespace(identity=identity)

        def start(self):
            pass

        def terminate(self):
            pass

        def vnc_port(self):
            return 5920

        def log_text(self):
            return boot_log.read_text(encoding="utf-8")

        def verify(self, *, require_live=True):
            assert require_live in (True, False)

        def action(self, cb):
            out = cb()
            if fail_post_verify["vnc"] or fail_post_verify["rpc"]:
                raise session.LifecycleLeaseExited("lease exited after connect")
            return out

        def guarded_client(self, client):
            return session.LeaseBoundClient(self, client)

    monkeypatch.setattr(session, "wait_for_port", lambda _port, timeout=15.0: True)

    vnc_clients: list[SimpleNamespace] = []
    rpc_clients: list[SimpleNamespace] = []

    def make_vnc(port):
        client = SimpleNamespace(port=port, closed=False)
        client.close = lambda: setattr(client, "closed", True)
        vnc_clients.append(client)
        return client

    def make_rpc(endpoint, timeout):
        client = SimpleNamespace(endpoint=endpoint, timeout=timeout, closed=False)
        client.close = lambda: setattr(client, "closed", True)
        rpc_clients.append(client)
        return client

    sess = session.GuestSession(
        media,
        tmp_path / "ui",
        admission_mode="direct",
        runner_factory=VerifyFailingRunner,
        vnc_factory=make_vnc,
        rpc_factory=make_rpc,
    )
    with sess:
        # 1. Post-connect verify() failure closes newly opened raw VNC & RPC clients.
        fail_post_verify["vnc"] = True
        with pytest.raises(session.LifecycleLeaseExited):
            sess.attach_vnc()
        assert len(vnc_clients) == 1 and vnc_clients[0].closed is True
        assert sess._vnc_client is None
        fail_post_verify["vnc"] = False

        fail_post_verify["rpc"] = True
        with pytest.raises(session.LifecycleLeaseExited):
            sess.attach_rpc()
        assert len(rpc_clients) == 1 and rpc_clients[0].closed is True
        assert sess._rpc_client is None
        fail_post_verify["rpc"] = False

        # 2. Successful attach followed by re-attach closes the prior bound client first.
        first_vnc = sess.attach_vnc()
        assert len(vnc_clients) == 2 and vnc_clients[1].closed is False
        second_vnc = sess.attach_vnc()
        assert first_vnc is not second_vnc
        assert vnc_clients[1].closed is True
        assert vnc_clients[2].closed is False

        first_rpc = sess.attach_rpc()
        assert len(rpc_clients) == 2 and rpc_clients[1].closed is False
        second_rpc = sess.attach_rpc()
        assert first_rpc is not second_rpc
        assert rpc_clients[1].closed is True
        assert rpc_clients[2].closed is False

    assert vnc_clients[2].closed is True
    assert rpc_clients[2].closed is True


def _pid_alive(pid: int) -> bool:
    try:
        os.kill(pid, 0)
        return True
    except ProcessLookupError:
        return False


def test_slot_runner_terminate_reaps_process_group_grandchild(tmp_path, monkeypatch):
    import subprocess
    import sys
    import time

    grandchild_pid_file = tmp_path / "grandchild.pid"
    prog = (
        "import pathlib, subprocess, sys, time\n"
        "gc = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(30)'])\n"
        f"pathlib.Path({str(grandchild_pid_file)!r}).write_text(str(gc.pid))\n"
        "time.sleep(30)\n"
    )
    real_popen = subprocess.Popen

    def spawn_fake_relay(*_a, **kw):
        assert kw.get("start_new_session") is True
        return real_popen([sys.executable, "-c", prog], **kw)

    run_dir = tmp_path / "slot3" / "runs" / "owned"
    run_dir.mkdir(parents=True)
    identity = session.LifecycleLeaseIdentity(
        lease_path=run_dir.parents[1] / "lease",
        run_dir=run_dir,
        rundir_text=str(run_dir),
        label="pgid-test",
        emulator_pid=5678,
        wrapper_pid=5670,
        start=200,
        binary=tmp_path / "SheepShaver",
    )
    monkeypatch.setattr(session.subprocess, "Popen", spawn_fake_relay)
    monkeypatch.setattr(session, "wait_for_lifecycle_lease", lambda *_a, **_kw: identity)
    monkeypatch.setattr(session, "revalidate_lifecycle_lease", lambda *_a, **_kw: None)
    monkeypatch.setattr(session, "_shared_boot_admission", lambda **_kw: None)

    runner = session.SlotRunner(tmp_path / "disk.dsk", tmp_path / "ui", slot=3)
    runner.start()
    try:
        deadline = time.monotonic() + 5.0
        while not grandchild_pid_file.exists() and time.monotonic() < deadline:
            time.sleep(0.05)
        assert grandchild_pid_file.exists()
        gc_pid = int(grandchild_pid_file.read_text(encoding="utf-8"))
        assert runner._pgid == runner.proc.pid
        assert _pid_alive(gc_pid)
    finally:
        runner.terminate()

    deadline = time.monotonic() + 2.0
    while _pid_alive(gc_pid) and time.monotonic() < deadline:
        time.sleep(0.05)
    assert not _pid_alive(gc_pid)


def test_guest_session_exception_calls_slot_runner_terminate_and_reaps_grandchild(
    tmp_path, monkeypatch
):
    import subprocess
    import sys
    import time

    grandchild_pid_file = tmp_path / "grandchild.pid"
    prog = (
        "import pathlib, subprocess, sys, time\n"
        "gc = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(30)'])\n"
        f"pathlib.Path({str(grandchild_pid_file)!r}).write_text(str(gc.pid))\n"
        "time.sleep(30)\n"
    )
    real_popen = subprocess.Popen

    def spawn_fake_relay(cmd, *_a, **kw):
        if cmd and Path(cmd[0]) == session.SHEEP:
            return real_popen([sys.executable, "-c", prog], **kw)
        return real_popen(cmd, *_a, **kw)

    media = tmp_path / "m.dsk"
    media.write_bytes(b"disk")
    run_dir = tmp_path / "slot3" / "runs" / "owned"
    run_dir.mkdir(parents=True)
    identity = session.LifecycleLeaseIdentity(
        lease_path=run_dir.parents[1] / "lease",
        run_dir=run_dir,
        rundir_text=str(run_dir),
        label="exc-pgid-test",
        emulator_pid=5678,
        wrapper_pid=5670,
        start=200,
        binary=tmp_path / "SheepShaver",
    )
    monkeypatch.setattr(session.subprocess, "Popen", spawn_fake_relay)
    monkeypatch.setattr(session, "wait_for_lifecycle_lease", lambda *_a, **_kw: identity)
    monkeypatch.setattr(session, "revalidate_lifecycle_lease", lambda *_a, **_kw: None)
    monkeypatch.setattr(session, "_shared_boot_admission", lambda **_kw: None)

    gc_pid = None
    sess = session.GuestSession(media, tmp_path / "ui", slot=3, admission_mode="direct")
    with pytest.raises(RuntimeError, match="abort before shutdown"):
        with sess:
            deadline = time.monotonic() + 5.0
            while not grandchild_pid_file.exists() and time.monotonic() < deadline:
                time.sleep(0.05)
            assert grandchild_pid_file.exists()
            gc_pid = int(grandchild_pid_file.read_text(encoding="utf-8"))
            assert _pid_alive(gc_pid)
            raise RuntimeError("abort before shutdown")

    assert gc_pid is not None
    deadline = time.monotonic() + 2.0
    while _pid_alive(gc_pid) and time.monotonic() < deadline:
        time.sleep(0.05)
    assert not _pid_alive(gc_pid)


def test_slot_runner_terminate_kills_reparented_grandchild_when_relay_exits_first(
    tmp_path, monkeypatch
):
    import subprocess
    import sys
    import time

    grandchild_pid_file = tmp_path / "grandchild.pid"
    prog = (
        "import pathlib, signal, subprocess, sys, time\n"
        "gc = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(30)'])\n"
        f"pathlib.Path({str(grandchild_pid_file)!r}).write_text(str(gc.pid))\n"
        # Relay exits 0 on SIGTERM without signalling grandchild (simulating orphaned tree).
        "signal.signal(signal.SIGTERM, lambda *_a: sys.exit(0))\n"
        "time.sleep(30)\n"
    )
    real_popen = subprocess.Popen

    def spawn_fake_relay(cmd, *_a, **kw):
        if cmd and Path(cmd[0]) == session.SHEEP:
            return real_popen([sys.executable, "-c", prog], **kw)
        return real_popen(cmd, *_a, **kw)

    run_dir = tmp_path / "slot3" / "runs" / "owned"
    run_dir.mkdir(parents=True)
    lease_path = run_dir.parents[1] / "lease"
    comm_res = subprocess.run(
        [
            sys.executable,
            "-c",
            "import os, subprocess; "
            "print(subprocess.check_output(['ps', '-p', str(os.getpid()), '-o', 'comm='], "
            "text=True, timeout=5).strip())",
        ],
        capture_output=True,
        text=True,
        check=True,
        timeout=10,
    )
    comm_path = Path(comm_res.stdout.strip())
    # On macOS framework Python, sys.executable is a trampoline that re-execs
    # Python.app/Contents/MacOS/Python (reported as an absolute path by ps -o comm=).
    # On Linux, ps -o comm= prints only the process basename, so resolve sys.executable.
    binary = (comm_path if comm_path.is_absolute() else Path(sys.executable)).resolve()

    monkeypatch.setenv("NS_SLOT_BINARY", str(binary))
    monkeypatch.setattr(session.subprocess, "Popen", spawn_fake_relay)
    runner = session.SlotRunner(tmp_path / "disk.dsk", tmp_path / "ui", slot=3)

    gc_holder: dict[str, int] = {}

    def fake_wait(proc, *, invocation_start, expected_binary, expected_label, timeout, slots_root=None):
        deadline = time.monotonic() + 5.0
        while not grandchild_pid_file.exists() and time.monotonic() < deadline:
            time.sleep(0.05)
        gc_pid = int(grandchild_pid_file.read_text(encoding="utf-8"))
        gc_holder["pid"] = gc_pid
        lease_path.write_text(
            f"wrapper_pid={gc_pid}\nemu_pid={gc_pid}\nstart={invocation_start}\n"
            f"rundir={run_dir}\nlabel={expected_label}\nbinary={binary}\n",
            encoding="utf-8",
        )
        return session.LifecycleLeaseIdentity(
            lease_path=lease_path,
            run_dir=run_dir,
            rundir_text=str(run_dir),
            label=expected_label,
            emulator_pid=gc_pid,
            wrapper_pid=gc_pid,
            start=invocation_start,
            binary=binary,
        )

    monkeypatch.setattr(session, "wait_for_lifecycle_lease", fake_wait)
    runner.start()
    try:
        gc_pid = gc_holder["pid"]
        assert _pid_alive(gc_pid)
    finally:
        # Relay exits immediately leaving grandchild reparented; before the fix,
        # finally's revalidate_lifecycle_lease saw wrapper_pid not descending from
        # exited relay and skipped _kill_process_group(pgid, SIGKILL).
        runner.terminate()

    deadline = time.monotonic() + 2.0
    while _pid_alive(gc_pid) and time.monotonic() < deadline:
        time.sleep(0.05)
    assert not _pid_alive(gc_pid)


def test_host_processes_replaces_non_utf8_bytes(monkeypatch):
    """Unrelated host processes with non-UTF-8 argv bytes must not crash the ps census."""
    import subprocess as sp

    seen_kwargs: list[dict[str, object]] = []
    real_popen = sp.Popen

    def fake_run(cmd, **kwargs):
        seen_kwargs.append(kwargs)
        assert kwargs.get("errors") == "replace"
        assert isinstance(kwargs.get("timeout"), (int, float)) and kwargs["timeout"] > 0
        raw = (
            b"100 1 0:01.25 S /usr/bin/python3 clean\n"
            b"101 100 0:00.50 R /tmp/bad\xd5arg --flag\n"
        )
        encoding = kwargs.get("encoding") or "utf-8"
        text = raw.decode(encoding, errors=kwargs.get("errors") or "strict")
        return sp.CompletedProcess(cmd, 0, stdout=text, stderr="")

    monkeypatch.setattr(session.subprocess, "run", fake_run)
    processes = session._host_processes()
    assert len(seen_kwargs) == 1
    assert 100 in processes and 101 in processes
    assert "\ufffd" in str(processes[101]["command"])
    assert session._REAL_POPEN is real_popen
