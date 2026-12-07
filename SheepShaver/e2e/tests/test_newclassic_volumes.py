"""Offline unit tests for `run_newclassic_volumes.py` (#3738)."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import signal
import subprocess
import time
from pathlib import Path
from types import SimpleNamespace

import machfs
import pytest

from sse2e.harness_boot import TEST_BOOT_ARG
import run_newclassic_volumes as rnv
from sse2e import disk, disk_probe, hle_disk, session, shutdown_wait, volumes


def _valid_log(*, refnum: int = -63, extfs_drive: int | None = None,
               fatal: bool = False, powerdown: bool = True,
               dump_done: bool = True) -> str:
    lines = [
        "[ARCHITECTURE] architecture=newclassic source=pref",
        f"[II-DISK] seam RETURNED stub=0x000fa9d0 refnum={refnum} installed=1 BootDrive[0x210]=ffff",
        "[SYSV] osVersion=0x0922",
        "[PK-SYSV] DSErr[$AF0]=0000 clean t=8.500s",
        "[READY] desktop settled frontApp='Finder' modal=0",
        "[RPC] C2.0 server listening at /tmp/sheepshaver-12345",
    ]
    if extfs_drive is not None:
        lines.append(f"[EXTFS] mounted drive={extfs_drive} fsid=25185 volume='Unix'")
        lines.append("[EXTFS-NEWWORLD] install mounted")
    if fatal:
        lines.append(hle_disk.FATAL_MARKER)
    if powerdown:
        lines.append(hle_disk.POWERDOWN_RECEIPT)
    if dump_done:
        lines.append(hle_disk.DUMP_DONE_RECEIPT)
    return "\n".join(lines) + "\n"


def test_render_prefs_text_preserves_or_overrides_extfs(tmp_path):
    template = "rom foo\nextfs false\narchitecture newclassic\n"
    assert rnv.render_prefs_text(template, None) == template
    shared = tmp_path / "shared"
    rendered = rnv.render_prefs_text(template, shared)
    assert "extfs false" not in rendered
    assert f"extfs {shared}" in rendered
    assert "architecture newclassic" in rendered


def test_build_boot_command_with_and_without_prefs(tmp_path):
    args = argparse.Namespace(timeout=240)
    probe = tmp_path / "probe"
    cmd = rnv.build_boot_command(args, probe_dir=probe, label="nc3738-test")
    assert cmd[:4] == [str(rnv.SHEEP), "boot", "--profile", "newclassic-disk-922"]
    assert f"NS_M18_DISK_VOLUME_PROBE_DIR={probe}" in cmd
    assert "NS_UI_AUTH=1" in cmd
    assert "--prefs" not in cmd
    assert cmd[-2:] == ["--", TEST_BOOT_ARG]

    prefs = tmp_path / "custom.prefs"
    cmd_prefs = rnv.build_boot_command(args, probe_dir=probe, label="nc3738-test", prefs_path=prefs)
    assert cmd_prefs[-4:] == ["--", TEST_BOOT_ARG, "--prefs", str(prefs)]


def test_flat_fixture_host_add_preserves_name_and_passes_hfs_verify(tmp_path):
    img = tmp_path / "flat.img"
    rnv.build_flat_fixture(img, name=rnv.FLAT_VOLUME, size_mb=2)
    assert img.stat().st_size == 2 * 1024 * 1024
    rnv.host_add_file(img, rnv.FLAT_VOLUME, rnv.HOST_FILE, rnv.HOST_BODY)

    report = rnv.verify_structure(img, "unit-test")
    assert report["ok"] is True
    assert report["violations"] == []

    vol = machfs.Volume()
    vol.read(img.read_bytes())
    assert "README.TXT" in vol
    assert vol[rnv.HOST_FILE].data == rnv.HOST_BODY


def test_verify_newclassic_arm_accepts_unit62_and_unit63_and_rejects_wrong_arm():
    ok_64 = rnv.verify_newclassic_arm(_valid_log(refnum=-64))
    assert ok_64 == {"architecture": "newclassic", "os_version": "0x0922",
                     "disk_refnum": -64, "dserr_clean": True}
    ok_63 = rnv.verify_newclassic_arm(_valid_log(refnum=-63))
    assert ok_63["disk_refnum"] == -63

    with pytest.raises(rnv.GateFailure, match="architecture=newclassic"):
        rnv.verify_newclassic_arm(_valid_log().replace("architecture=newclassic", "architecture=coherent"))
    with pytest.raises(rnv.GateFailure, match="0x0922"):
        rnv.verify_newclassic_arm(_valid_log().replace("0x0922", "0x0921"))
    with pytest.raises(rnv.GateFailure, match="DSErr"):
        rnv.verify_newclassic_arm(_valid_log().replace("DSErr[$AF0]=0000 clean", "DSErr[$AF0]=000a"))
    with pytest.raises(rnv.GateFailure, match="installed=1"):
        rnv.verify_newclassic_arm(_valid_log().replace("installed=1", "installed=0"))


def test_parse_extfs_mount_and_out_of_scope_contract():
    assert rnv.parse_extfs_mount(_valid_log(extfs_drive=None)) is None
    assert rnv.parse_extfs_mount(_valid_log(extfs_drive=3)) == 3
    assert set(rnv.OUT_OF_SCOPE) == {"multi_partition_apm", "apple_cd_optical_hle"}


def test_evaluate_shutdown_requires_authentic_receipts():
    assert rnv.evaluate_shutdown("guest-shutdown", _valid_log()) is None
    assert rnv.evaluate_shutdown("guest-shutdown", _valid_log(powerdown=False)) is not None
    assert rnv.evaluate_shutdown("guest-shutdown", _valid_log(dump_done=False)) is not None
    assert rnv.evaluate_shutdown("timeout", _valid_log()) == "timeout"
    assert rnv.evaluate_shutdown("guest-shutdown", _valid_log() + "SIGSEGV\n") is not None


def test_run_once_refuses_missing_binary(tmp_path):
    args = argparse.Namespace(
        binary=tmp_path / "missing-SheepShaver",
        timeout=60,
        stage_cache_dir=tmp_path / "cache",
        extfs=None,
        check_extfs=False,
    )
    art = tmp_path / "art"
    art.mkdir()
    rc = rnv.run_once(args, art, artifact_root=None)
    assert rc == 4
    result = json.loads((art / "result.json").read_text())
    assert result["verdict"] == "INCONCLUSIVE"
    assert "no emulator binary" in result["reason"]


def test_request_guest_shutdown_uses_lease_guard(monkeypatch, tmp_path):
    killed = []
    boot_log = tmp_path / "boot.log"
    boot_log.write_text("")
    identity = SimpleNamespace(emulator_pid=4242)

    class FakeGuard:
        def __init__(self):
            self.identity = identity

        def verify(self, *, require_live: bool = True):
            return None

        def action(self, callback, *, allow_clean_exit: bool = False):
            assert allow_clean_exit is True
            return callback()

    monkeypatch.setattr(rnv.os, "kill", lambda pid, sig: killed.append((pid, sig)))
    monkeypatch.setattr(
        rnv.shutdown_wait,
        "wait_for_shutdown",
        lambda **_: shutdown_wait.WaitResult(
            policy=shutdown_wait.WaitPolicy(base_s=120.0), exit_code=0, verdict="EXITED"
        ),
    )
    proc = SimpleNamespace(wait=lambda timeout=None: 0)
    ended, code = rnv.request_guest_shutdown(proc, FakeGuard(), boot_log)
    assert killed == [(4242, signal.SIGUSR1)]
    assert (ended, code) == ("guest-shutdown", 0)


def test_run_once_orchestration_and_shutdown_downgrades(monkeypatch, tmp_path):
    fake_bin = tmp_path / "SheepShaver"
    fake_bin.write_text("#!/bin/sh\n")
    art = tmp_path / "art"
    art.mkdir()
    run_dir = tmp_path / "slot0" / "runs" / "r1"
    run_dir.mkdir(parents=True)
    log_text = _valid_log(refnum=-63, extfs_drive=3)
    (run_dir / "boot.log").write_text(log_text)
    (run_dir / "prefs").write_text("architecture newclassic\n")
    (run_dir / "launch").write_text("label=nc3738\n")

    cache_img = tmp_path / "cache.dsk"
    cache_img.write_bytes(b"staged-apm-image-bytes")
    cache_digest = hashlib.sha256(cache_img.read_bytes()).hexdigest()
    staged_copy = art / "staged-working-copy.dsk"

    def fake_stage(work, *a, **kw):
        staged_copy.write_bytes(b"staged-apm-image-bytes")
        return staged_copy, cache_img, cache_digest

    monkeypatch.setattr(rnv, "stage_software_volume", fake_stage)

    class FakeProc:
        pid = 9999
        stdout = iter(())

        def poll(self):
            return 0

        def wait(self, timeout=None):
            return 0

    class FakeReader:
        def __init__(self, proc):
            self.thread = SimpleNamespace(join=lambda timeout=None: None)

    class FakeGuard:
        def __init__(self, identity, *_args):
            self.identity = identity

        def verify(self, *, require_live: bool = True):
            return None

        def read_text(self, path: Path, *, require_live: bool = True):
            return path.read_text()

    class FakeClient:
        def __init__(self):
            self.attached: list[str] = []

        def __enter__(self):
            return self

        def __exit__(self, *_args):
            return None

    def make_status(outcome: str, path: str, drive: int, *, ok: bool = True,
                    os_err: int = 0, was_mounted: bool = False) -> volumes.VolumeStatus:
        return volumes.VolumeStatus(
            ok=ok, outcome=outcome, path=path, drive=drive, os_err=os_err,
            was_mounted=was_mounted, blocks=32768, volume_name="", elapsed_ms=10,
            error="", request_id=1, mailbox_slot=0, enqueue_idle=0, dequeue_idle=1,
            mailbox_completed=True, mailbox_cleaned=True, loss_boundary="none",
        )

    attached_paths: set[str] = set()
    boot_path = "/tmp/boot.dsk"
    held_open = False

    def fake_volume_list(_client):
        entries = [
            volumes.VolumeEntry(path=boot_path, drive=1, read_only=False, installed=True,
                                host_window=False, blocks=4193071, mount_state="mounted",
                                volume_name="untitled"),
        ]
        for p in sorted(attached_paths):
            name = rnv.STAGED_VOLUME if p.endswith(".dsk") else rnv.FLAT_VOLUME
            entries.append(volumes.VolumeEntry(
                path=p, drive=2, read_only=False, installed=True, host_window=False,
                blocks=32768, mount_state="mounted", volume_name=name,
            ))
        return volumes.VolumeList(driver_open=True, refnum=-63, window_refusals=0,
                                  volumes=tuple(entries))

    def fake_attach(_client, path: str, read_only: bool = False):
        if path == boot_path:
            return make_status(volumes.OUTCOME_ALREADY, path, 1)
        attached_paths.add(path)
        return make_status(volumes.OUTCOME_OK, path, 2)

    def fake_detach(_client, path: str):
        if path == boot_path:
            return make_status(volumes.OUTCOME_BUSY, path, 1, ok=False, os_err=-47)
        attached_paths.discard(path)
        return make_status(volumes.OUTCOME_OK, path, 2, was_mounted=True)

    def fake_window_open(_client, path: str):
        if held_open:
            return make_status(volumes.OUTCOME_BUSY, path, 2, ok=False, os_err=-47)
        return make_status(volumes.OUTCOME_OK, path, 2, was_mounted=True)

    class FakeProbe:
        def __init__(self, _dir: Path):
            pass

        def ping(self, timeout=60.0):
            return disk_probe.ProbeReply(1, "ping", "pong")

        def list_volume(self, drive: int, timeout=30.0):
            if drive == 3:
                return disk_probe.ProbeReply(2, "list", f"vrefnum=-3 count=1 names={rnv.EXTFS_HOST_FILE}")
            if str(staged_copy) in attached_paths:
                return disk_probe.ProbeReply(2, "list", "vrefnum=-2 count=1 names=ABOUT.TXT")
            names = f"README.TXT,{rnv.HOST_FILE}" if (art / "flat_nc3738a.img").exists() else "README.TXT"
            return disk_probe.ProbeReply(2, "list", f"vrefnum=-2 count=2 names={names}")

        def write_file(self, drive: int, name: str, payload: bytes, timeout=30.0):
            if drive == 3:
                ((art / "extfs_shared") / name).write_bytes(payload)
            return disk_probe.ProbeReply(
                3, "write", f"create_err=0 open_err=0 write_err=0 close_err=0 wrote={len(payload)}"
            )

        def stat(self, drive: int, name: str, timeout=30.0):
            if drive == 3 and name == rnv.EXTFS_HOST_FILE:
                return disk_probe.ProbeReply(4, "stat", f"err=0 lglen={len('host-seeded-extfs-3738\n')}")
            if drive == 3 and name == rnv.EXTFS_GUEST_FILE:
                return disk_probe.ProbeReply(4, "stat", "err=0 lglen=18")
            n = len(rnv.HOST_BODY) if name == rnv.HOST_FILE else 21
            return disk_probe.ProbeReply(4, "stat", f"err=0 lglen={n}")

        def hold(self, drive: int, name: str, timeout=30.0):
            nonlocal held_open
            held_open = True
            return disk_probe.ProbeReply(5, "hold", "create_err=-48 open_err=0 fileref=102")

        def release(self, timeout=30.0):
            nonlocal held_open
            held_open = False
            return disk_probe.ProbeReply(6, "release", "close_err=0 fileref=102")

    monkeypatch.setattr(rnv.subprocess, "Popen", lambda *a, **kw: FakeProc())
    monkeypatch.setattr(session, "OutputReader", FakeReader)
    monkeypatch.setattr(session, "wait_for_lifecycle_lease", lambda *a, **kw: SimpleNamespace(
        run_dir=run_dir, emulator_pid=9999, to_dict=lambda: {"emu_pid": 9999, "rundir": str(run_dir)}
    ))
    monkeypatch.setattr(session, "LifecycleLeaseGuard", FakeGuard)
    monkeypatch.setattr(session, "wait_for_text", lambda p, *a, **kw: (p.read_text(), 1.0))
    monkeypatch.setattr(rnv.rpc.RpcClient, "connect", classmethod(lambda cls, *_a, **_kw: FakeClient()))
    monkeypatch.setattr(rnv.disk_probe, "GuestProbe", FakeProbe)
    monkeypatch.setattr(rnv.volumes, "volume_list", fake_volume_list)
    monkeypatch.setattr(rnv.volumes, "attach", fake_attach)
    monkeypatch.setattr(rnv.volumes, "detach", fake_detach)
    monkeypatch.setattr(rnv.volumes, "window_open", fake_window_open)
    monkeypatch.setattr(rnv.volumes, "window_close", lambda _c, path: make_status(volumes.OUTCOME_OK, path, 2))
    monkeypatch.setattr(rnv, "request_guest_shutdown", lambda *_a, **_kw: ("guest-shutdown", 0))

    args = argparse.Namespace(
        binary=fake_bin, timeout=240, stage_cache_dir=None, extfs=None, check_extfs=True,
    )
    assert rnv.run_once(args, art, artifact_root=None) == 0
    res = json.loads((art / "result.json").read_text())
    assert res["verdict"] == "PASS"
    assert res["arm"]["disk_refnum"] == -63
    assert res["extfs_coexistence"] == {"drive": 3, "ok": True}

    # Downgrade PASS -> FAIL when POWERDOWN receipt is absent.
    attached_paths.clear()
    (run_dir / "boot.log").write_text(_valid_log(refnum=-63, extfs_drive=3, powerdown=False))
    assert rnv.run_once(args, art, artifact_root=None) == 1
    assert json.loads((art / "result.json").read_text())["verdict"] == "FAIL"

    # Downgrade PASS -> INCONCLUSIVE on pre-S2b EXC-NK FATAL.
    attached_paths.clear()
    (run_dir / "boot.log").write_text(_valid_log(refnum=-63, extfs_drive=3, fatal=True))
    assert rnv.run_once(args, art, artifact_root=None) == 4
    assert json.loads((art / "result.json").read_text())["verdict"] == "INCONCLUSIVE"


def test_main_without_artifact_dir_prunes_orphans_and_allocates(monkeypatch, tmp_path):
    root = tmp_path / "artifacts"
    root.mkdir()
    stale = root / "stale-run"
    stale.mkdir()
    (stale / disk.ARTIFACT_SENTINEL).write_text("owned\n")
    old_mtime = time.time() - (rnv.ARTIFACT_MAX_AGE_HOURS + 1.0) * 3600.0
    os.utime(stale, (old_mtime, old_mtime))

    fresh = root / "fresh-run"
    fresh.mkdir()
    (fresh / disk.ARTIFACT_SENTINEL).write_text("owned\n")

    seen: list[tuple[argparse.Namespace, Path, Path | None]] = []

    def fake_run_once(args: argparse.Namespace, artifact_dir: Path, *, artifact_root: Path | None) -> int:
        seen.append((args, artifact_dir, artifact_root))
        return 0

    monkeypatch.setattr(rnv, "ARTIFACT_ROOT", root)
    monkeypatch.setattr(rnv, "run_once", fake_run_once)

    assert rnv.main(["--check-extfs"]) == 0
    assert not stale.exists()
    assert fresh.exists()
    assert len(seen) == 1
    args, allocated_dir, artifact_root = seen[0]
    assert args.check_extfs is True
    assert artifact_root == root
    assert allocated_dir.parent == root
    assert allocated_dir.is_dir()
    assert (allocated_dir / disk.ARTIFACT_SENTINEL).is_file()


def test_finally_teardown_passes_reader_and_escalates_hung_wrapper(monkeypatch, tmp_path):
    fake_bin = tmp_path / "SheepShaver"
    fake_bin.write_text("#!/bin/sh\n")
    art = tmp_path / "art"
    art.mkdir()
    staged_copy = art / "staged-working-copy.dsk"
    cache_img = tmp_path / "cache.dsk"
    cache_img.write_bytes(b"staged")

    def fake_stage(*_a, **_kw):
        staged_copy.write_bytes(b"staged")
        return staged_copy, cache_img, hashlib.sha256(b"staged").hexdigest()

    monkeypatch.setattr(rnv, "stage_software_volume", fake_stage)

    events: list[str] = []
    stop_calls: list[tuple[object, object]] = []

    class HungProc:
        pid = 8888
        stdout = iter(())

        def poll(self):
            return None if "killed" not in events else -9

        def terminate(self):
            events.append("terminate")

        def kill(self):
            events.append("kill")

        def wait(self, timeout=None):
            if "kill" in events:
                events.append("killed")
                return -9
            raise subprocess.TimeoutExpired(cmd="sheep", timeout=timeout or 10.0)

    class FakeReader:
        def __init__(self, proc):
            self.proc = proc
            self.thread = SimpleNamespace(join=lambda timeout=None: None)

    monkeypatch.setattr(rnv.subprocess, "Popen", lambda *a, **kw: HungProc())
    monkeypatch.setattr(session, "OutputReader", FakeReader)

    # Case 1: guard is None -> stop_unbound_relay receives actual reader, not None.
    monkeypatch.setattr(
        session,
        "wait_for_lifecycle_lease",
        lambda *a, **kw: (_ for _ in ()).throw(session.LifecycleLeaseError("no lease")),
    )
    monkeypatch.setattr(
        session,
        "stop_unbound_relay",
        lambda proc, reader: stop_calls.append((proc, reader)) or "stopped",
    )

    args = argparse.Namespace(
        binary=fake_bin, timeout=60, stage_cache_dir=None, extfs=None, check_extfs=False,
    )
    assert rnv.run_once(args, art, artifact_root=None) == 4
    assert len(stop_calls) == 1
    assert isinstance(stop_calls[0][1], FakeReader)
    assert json.loads((art / "result.json").read_text())["verdict"] == "INCONCLUSIVE"

    # Case 2: guard exists -> TimeoutExpired on proc.wait escalates to proc.kill().
    events.clear()
    run_dir = tmp_path / "slot0" / "runs" / "r2"
    run_dir.mkdir(parents=True)
    (run_dir / "boot.log").write_text("")

    class FailingGuard:
        def __init__(self, identity, *_args):
            self.identity = identity

        def verify(self, *, require_live: bool = True):
            return None

        def action(self, *_a, **_kw):
            raise session.LifecycleLeaseError("lease lost")

    monkeypatch.setattr(
        session,
        "wait_for_lifecycle_lease",
        lambda *a, **kw: SimpleNamespace(
            run_dir=run_dir, emulator_pid=8888, to_dict=lambda: {"emu_pid": 8888}
        ),
    )
    monkeypatch.setattr(session, "LifecycleLeaseGuard", FailingGuard)
    monkeypatch.setattr(session, "wait_for_text", lambda *a, **kw: ("", None))

    assert rnv.run_once(args, art, artifact_root=None) == 1
    assert events == ["terminate", "kill", "killed"]
    assert json.loads((art / "result.json").read_text())["verdict"] == "FAIL"
