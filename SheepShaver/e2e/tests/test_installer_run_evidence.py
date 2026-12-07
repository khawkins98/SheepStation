"""#2524: the installer's slot rundir is retained on every outcome, after its exit drain.

Offline fakes only: a fabricated slot layout under tmp_path, a fake process and a fake capture.
No emulator, lease registry or signal is touched.
"""
import errno
import json
from pathlib import Path
from types import SimpleNamespace

import pytest

import run_native_atapi_install as native


def slot_run(tmp_path, *, lease_rundir=None, emu_pid="4242", end=False, snapshot=True):
    """Lay out /tmp/ss-slots/slotN/{lease,runs/<ts>.<pid>/...} under tmp_path."""
    slot = tmp_path / "ss-slots" / "slot3"
    rundir = slot / "runs" / "20261022-081041.39829"
    rundir.mkdir(parents=True)
    (rundir / "boot.log").write_text("[ATAPI] backend: macos-922-uni.iso\n")
    (rundir / "launch").write_text("boot_sig=abc\n")
    (rundir / "verdict").write_text("schema=ss-slot-verdict/1\nverdict=NONE\n")
    (rundir / "host-conditions").write_text("[before] load 1.0\n")
    (rundir / "prefs").write_text("ramsize 268435456\n")
    if snapshot:
        (rundir / "lease.snapshot").write_text("wrapper_pid=1\n")
    lease = [f"wrapper_pid=1", f"emu_pid={emu_pid}", "label=siliconsheep",
             f"rundir={lease_rundir if lease_rundir is not None else rundir}"]
    if end:
        lease.append("end=2026-10-22T08:20:00")
    (slot / "lease").write_text("\n".join(lease) + "\n")
    artifacts = tmp_path / "artifacts"
    artifacts.mkdir()
    return rundir, artifacts


def fake_proc(returncode=None):
    proc = SimpleNamespace(returncode=returncode)
    proc.poll = lambda: proc.returncode
    return proc


def draining_capture(rundir, proc, calls):
    """Stand-in for installer.capture_on_timeout: the SIGTERM drain appends the exit lines."""
    def capture(pid, live_proc):
        calls.append(pid)
        assert live_proc is proc
        with (rundir / "boot.log").open("a") as log:
            log.write("[TERM-DUMP] SIGTERM: draining atexit dumps\n"
                      "[ATA] reads=812 berr=0 aborts=13 proc_srst=0\n"
                      "[ATAPI-SHARED] reads=4410 berr=0 nonbenign_chk=0\n"
                      "[EXIT-RAMDUMP] file=/a/installer-ram-exit.bin RAMSize=10000000\n"
                      "[DUMP-DONE] atexit dumps complete\n")
        proc.returncode = 143
        return {"signal": "SIGTERM", "emulatorPid": pid, "sent": True, "exited": True}
    return capture


def test_copy_error_stops_exact_lease_pid_before_copying(tmp_path):
    rundir, artifacts = slot_run(tmp_path)
    (artifacts / "installer-copy-stage-result.json").write_text(
        json.dumps({"outcome": "installer-error-dialog"}))
    proc, calls = fake_proc(), []
    error = native.installer.siliconsheep.AcceptanceError(
        "installer error dialog during copy: Problems were encountered reading the source file")
    record = native.retain_installer_run_evidence(
        artifacts, rundir / "boot.log", proc, outcome="error-before-installer-shutdown",
        stop_emulator=True, error=error, capture=draining_capture(rundir, proc, calls))
    assert calls == [4242]
    assert record["stop"]["performed"] is True
    assert record["copyStageOutcome"] == "installer-error-dialog"
    assert record["error"]["type"] == "AcceptanceError"
    # The copy happened after the drain, so the counters are in the retained log.
    kept_log = (artifacts / "installer-boot.log").read_text()
    assert "[ATA] reads=812" in kept_log and "[DUMP-DONE]" in kept_log
    assert record["bootLogReceipts"] == {
        "termDump": True, "dumpDone": True, "ataExitSummaries": 1, "atapiExitSummaries": 1,
        "exitRamDumpLine": "[EXIT-RAMDUMP] file=/a/installer-ram-exit.bin RAMSize=10000000",
        # #3110: this fixture log predates the [JIT-FASTPATH] line (sse2e/fast_path.py).
        "jitFastPathLine": None, "jitFastPathState": None, "jitFastPathHeld": None}
    assert set(record["kept"]) == {
        "installer-boot.log", "installer-launch", "installer-lease.snapshot",
        "installer-verdict", "installer-host-conditions", "installer-prefs"}
    assert record["missing"] == []
    on_disk = json.loads((artifacts / native.INSTALLER_RUN_EVIDENCE).read_text())
    assert on_disk["kept"] == record["kept"]


def pin_ring_lease(rundir, *, snapshot_pid=4242):
    lease_path = rundir.parent.parent / "lease"
    identity = native.run_newworld.LifecycleLeaseIdentity(
        lease_path, rundir, str(rundir), 3210, 4242, 100, "siliconsheep", Path("/emu"))
    (rundir / "lease.snapshot").write_text(
        f"rundir={rundir}\nwrapper_pid=3210\nemu_pid={snapshot_pid}\nstart=100\n"
        "label=siliconsheep\nbinary=/emu\nend=200\n")
    return identity


def bind_boot_log(rundir):
    pin = native.InstallerBootLogPin(rundir / "boot.log")
    pin.bind()
    return pin


_RING_DUMP = "[ATA-ACCESS-RING] accesses=24 runs=16 showing_last=16 pc_source=access\n"
_DRAIN_DONE = "[DUMP-DONE] atexit dumps complete\n"


@pytest.mark.parametrize("limit, observed, dump, drain, status", [
    (0, 0, "", _DRAIN_DONE, "VERIFIED"),
    (256, 256, _RING_DUMP, _DRAIN_DONE, "VERIFIED"),
    (0, 256, _RING_DUMP, _DRAIN_DONE, "UNMEASURED"),
    (0, None, "", _DRAIN_DONE, "UNMEASURED"),
    (0, 0, _RING_DUMP, _DRAIN_DONE, "UNMEASURED"),
    (0, 0, "", "", "UNMEASURED"),
    (256, 256, "", _DRAIN_DONE, "UNMEASURED"),
    (256, 256, _RING_DUMP.replace("accesses=24", "accesses=0"), _DRAIN_DONE, "UNMEASURED"),
])
def test_ring_arm_uses_current_emulator_log(tmp_path, limit, observed, dump, drain, status):
    rundir, artifacts = slot_run(tmp_path)
    config = "" if observed is None else f"[ATA-ACCESS-RING-CONFIG] limit={observed}\n"
    (rundir / "boot.log").write_text(config + dump + drain)
    record = native.retain_installer_run_evidence(
        artifacts, rundir / "boot.log", fake_proc(0), outcome="installer-shutdown-passed",
        stop_emulator=False, ata_access_ring_limit=limit, ata_ring_lease=pin_ring_lease(rundir),
        boot_log_pin=bind_boot_log(rundir))
    on_disk = json.loads((artifacts / native.INSTALLER_RUN_EVIDENCE).read_text())
    assert record["ataAccessRing"] == on_disk["ataAccessRing"]
    assert record["ataAccessRing"]["status"] == status


@pytest.mark.parametrize("text, limit", [
    (_DRAIN_DONE + "[ATA-ACCESS-RING-CONFIG] limit=0\n", 0),
    ("[ATA-ACCESS-RING-CONFIG] limit=256\n" + _DRAIN_DONE + _RING_DUMP, 256),
    ("[ATA-ACCESS-RING-CONFIG] limit=0\n" * 2 + _DRAIN_DONE, 0),
])
def test_ring_arm_requires_one_ordered_receipt(text, limit):
    record = native.installer_ata_ring_receipt(text, limit, lease_matched=True)
    assert record["status"] == "UNMEASURED"


def test_ring_arm_does_not_use_stale_log_if_current_log_is_missing(tmp_path):
    rundir, artifacts = slot_run(tmp_path)
    pin = bind_boot_log(rundir)
    (rundir / "boot.log").unlink()
    (artifacts / "installer-boot.log").write_text(
        "[ATA-ACCESS-RING-CONFIG] limit=0\n" + _DRAIN_DONE)
    record = native.retain_installer_run_evidence(
        artifacts, rundir / "boot.log", fake_proc(0), outcome="installer-shutdown-passed",
        stop_emulator=False, ata_access_ring_limit=0, ata_ring_lease=pin_ring_lease(rundir),
        boot_log_pin=pin)
    assert record["ataAccessRing"]["status"] == "UNMEASURED"


def test_ring_arm_refuses_log_from_a_different_emulator_lease(tmp_path):
    rundir, artifacts = slot_run(tmp_path)
    (rundir / "boot.log").write_text("[ATA-ACCESS-RING-CONFIG] limit=0\n" + _DRAIN_DONE)
    record = native.retain_installer_run_evidence(
        artifacts, rundir / "boot.log", fake_proc(0), outcome="installer-shutdown-passed",
        stop_emulator=False, ata_access_ring_limit=0,
        ata_ring_lease=pin_ring_lease(rundir, snapshot_pid=4243), boot_log_pin=bind_boot_log(rundir))
    assert record["ataAccessRing"]["leaseMatched"] is False
    assert record["ataAccessRing"]["status"] == "UNMEASURED"


@pytest.mark.parametrize("symlink", [False, True])
def test_launch_refusal_retains_owned_records_before_cleanup(tmp_path, monkeypatch, symlink):
    rundir, artifacts = slot_run(tmp_path)
    identity = pin_ring_lease(rundir)
    boot_log = rundir / "boot.log"
    boot_log.unlink()
    if symlink:
        foreign_log = tmp_path / "foreign.log"
        foreign_log.write_text("[ATA-ACCESS-RING-CONFIG] limit=0\n" + _DRAIN_DONE)
        boot_log.symlink_to(foreign_log)
    guard = SimpleNamespace(identity=identity, verify=lambda: None)
    monkeypatch.setenv("NS_BOOT_ADMITTED", "exclusive")
    monkeypatch.setenv("NS_HOST_EXCLUSIVE_TOKEN", "test-token")
    monkeypatch.setattr(native, "cleanup", lambda: None)
    monkeypatch.setattr(native.installer, "cleanup_active_launches", lambda: None)
    monkeypatch.setattr(native.installer.vnc_driver, "shutdown", lambda: None)

    def launch_boundary(*_):
        native.remember_installer_launch(
            artifacts, boot_log, fake_proc(1), ata_access_ring_limit=0, ata_ring_guard=guard)

    monkeypatch.setattr(native, "_main", launch_boundary)
    with pytest.raises(native.JourneyUnmeasured, match="launch log unavailable"):
        native.main([])
    receipt = json.loads((artifacts / native.INSTALLER_RUN_EVIDENCE).read_text())
    assert receipt["error"]["type"] == "JourneyUnmeasured"
    assert receipt["ataAccessRing"]["pinnedLease"] == identity.to_dict()
    assert receipt["ataAccessRing"]["status"] == "UNMEASURED"
    assert "installer-prefs" in receipt["kept"]
    assert "installer-boot.log" not in receipt["kept"]
    assert not (artifacts / "installer-boot.log").exists()


@pytest.mark.parametrize(("guest_exit", "verdict", "code"), [
    (True, "FAIL", 1),
    (False, "INCONCLUSIVE", 4),
])
@pytest.mark.parametrize("fail_receipts", [False, True])
def test_installer_main_classifies_bound_launch_refusal(
        tmp_path, monkeypatch, capsys, guest_exit, verdict, code, fail_receipts):
    rundir, artifacts = slot_run(tmp_path)
    identity = pin_ring_lease(rundir)
    identity.lease_path.write_text("exit_status=139\n")
    proc = fake_proc(1)
    proc.pid = 1234
    reader = SimpleNamespace(
        thread=SimpleNamespace(join=lambda **_kw: None),
        text=lambda: f"SLOT=3 RUNDIR={rundir} EXIT=139 TIMED_OUT=0 LOG={rundir}/boot.log\n",
    )
    guard = native.run_newworld.LifecycleLeaseGuard(
        identity, proc.pid, identity.start, identity.binary, identity.label)

    def revalidate(*_args, require_live=True, **_kwargs):
        if require_live:
            if guest_exit:
                raise native.run_newworld.LifecycleLeaseExited("slot lease names an exited emulator")
            raise native.run_newworld.LifecycleLeaseError("slot lease rolled over")

    def launch_boundary(*_):
        native.LAST_ARTIFACTS = artifacts
        native.remember_installer_launch(
            artifacts, rundir / "boot.log", proc, ata_access_ring_limit=0,
            ata_ring_guard=guard, reader=reader)
        pytest.fail("installer must stop before any guest action")

    monkeypatch.setenv("NS_BOOT_ADMITTED", "exclusive")
    monkeypatch.setenv("NS_HOST_EXCLUSIVE_TOKEN", "test-token")
    monkeypatch.setattr(native.run_newworld, "revalidate_lifecycle_lease", revalidate)
    monkeypatch.setattr(native, "_main", launch_boundary)
    monkeypatch.setattr(native, "cleanup", lambda: None)
    monkeypatch.setattr(native.installer, "cleanup_active_launches", lambda: None)
    monkeypatch.setattr(native.installer.vnc_driver, "shutdown", lambda: None)
    monkeypatch.setattr(native, "write_unmeasured_refusal",
                        lambda *_: pytest.fail("lease failure is not a shutdown timeout"))
    if fail_receipts:
        original_write = Path.write_text
        short_writes = {}

        def partial_write(path, data, *args, **kwargs):
            if path.name in (native.INSTALLER_RUN_EVIDENCE, "host-exclusive-parent.json"):
                short_writes[path.name] = original_write(path, data[:7], *args, **kwargs)
                raise OSError(errno.ENOSPC, "installer receipt disk full", str(path))
            return original_write(path, data, *args, **kwargs)

        monkeypatch.setattr(Path, "write_text", partial_write)

    assert native.main([]) == code
    log = capsys.readouterr().err
    assert f"{verdict}: " in log
    if fail_receipts:
        assert short_writes == {native.INSTALLER_RUN_EVIDENCE: 7, "host-exclusive-parent.json": 7}
        assert "installer run evidence unavailable" in log
        assert "installer host-exclusive evidence unavailable" in log
        assert not any((artifacts / name).exists() for name in short_writes)
        return
    receipt = json.loads((artifacts / native.INSTALLER_RUN_EVIDENCE).read_text())
    assert receipt["stop"]["performed"] is False
    record = receipt["leaseRefusal"]
    if guest_exit:
        assert record["verdict"] == "FAIL"
        assert record["slot_outcome"]["exit"] == 139
    else:
        assert record == {"verdict": "FATAL-HARNESS", "reason": "slot lease rolled over"}


@pytest.mark.parametrize("lease_error", [
    native.run_newworld.LifecycleLeaseNotPublished,
    native.run_newworld.LifecycleLeaseExited,
])
@pytest.mark.parametrize("fail_receipt", [False, True])
def test_installer_cli_retains_unbound_discovery_refusal(
        tmp_path, monkeypatch, capsys, lease_error, fail_receipt):
    def discover(*_args, **_kwargs):
        raise lease_error("no bound installer lease")

    def launch_boundary(*_):
        native.bind_installer_ata_ring(fake_proc(1), 100, tmp_path / "emulator")

    monkeypatch.setenv("NS_BOOT_ADMITTED", "exclusive")
    monkeypatch.setenv("NS_HOST_EXCLUSIVE_TOKEN", "test-token")
    refusal = tmp_path / "golden-refusal.json"
    monkeypatch.setenv(native.REFUSAL_FILE_ENV, str(refusal))
    monkeypatch.setenv(native.REFUSAL_NONCE_ENV, "this-attempt")
    monkeypatch.setattr(native.run_newworld, "wait_for_lifecycle_lease", discover)
    monkeypatch.setattr(native, "_main", launch_boundary)
    monkeypatch.setattr(native, "cleanup", lambda: None)
    monkeypatch.setattr(native.installer, "cleanup_active_launches", lambda: None)
    monkeypatch.setattr(native.installer.vnc_driver, "shutdown", lambda: None)
    if fail_receipt:
        original_write = Path.write_text
        short_writes = []

        def partial_write(path, data, *args, **kwargs):
            if path.name == refusal.name:
                short_writes.append(original_write(path, data[:7], *args, **kwargs))
                raise OSError(errno.ENOSPC, "installer refusal disk full", str(path))
            return original_write(path, data, *args, **kwargs)

        monkeypatch.setattr(Path, "write_text", partial_write)

    detail = "installer ATA access-ring launch identity: no bound installer lease"
    assert native.cli_main([]) == 5
    log = capsys.readouterr().err
    assert f"UNMEASURED: {detail}" in log
    if fail_receipt:
        assert short_writes == [7]
        assert "installer refusal receipt unavailable" in log
        assert not refusal.exists()
        return
    assert json.loads(refusal.read_text()) == {
        "nonce": "this-attempt", "state": "load-confounded-shutdown", "detail": detail,
    }


def test_explicit_endpoint_uses_the_pinned_listener(tmp_path, monkeypatch):
    rundir, _ = slot_run(tmp_path)
    boot_log = rundir / "boot.log"
    boot_log.write_text("[SYSV] osVersion=0x0922 (9.2.2)\n"
                        "26/11/2026 07:59:27 Listening for VNC connections on TCP port 5900\n")
    (rundir / "prefs").write_text("vncport 5999\n")
    sockets = []
    verified = []
    monkeypatch.setattr(native.run_newworld, "wait_for_socket",
                        lambda port, _timeout: sockets.append(port) or True)
    pin = bind_boot_log(rundir)
    try:
        port, observed_sysv = native.wait_for_installer_endpoint(
            boot_log, fake_proc(), native.guest_release("922"), boot_log_pin=pin,
            installer_pid=lambda: verified.append(True))
        assert port == 5900 and observed_sysv > 0
    finally:
        pin.close()
    assert sockets == [5900] and verified == [True]


@pytest.mark.parametrize("replacement", ["missing", "symlink", "regular"])
@pytest.mark.parametrize("socket_already_discovered", [False, True])
def test_explicit_endpoint_refuses_a_lost_log_before_input(
        tmp_path, monkeypatch, replacement, socket_already_discovered):
    rundir, _ = slot_run(tmp_path)
    boot_log = rundir / "boot.log"
    boot_log.write_text("[SYSV] osVersion=0x0922 (9.2.2)\n"
                        "Listening for VNC connections on TCP port 5900\n")
    pin = bind_boot_log(rundir)
    foreign_log = tmp_path / "foreign.log"
    foreign_log.write_text("[SYSV] osVersion=0x0922 (9.2.2)\n"
                           "Listening for VNC connections on TCP port 5999\n")

    def replace():
        boot_log.unlink()
        if replacement == "symlink":
            boot_log.symlink_to(foreign_log)
        elif replacement == "regular":
            boot_log.write_text(foreign_log.read_text())

    sockets = []

    def wait_for_socket(port, _timeout):
        sockets.append(port)
        replace()
        return True

    monkeypatch.setattr(native.run_newworld, "wait_for_socket", wait_for_socket)
    if not socket_already_discovered:
        replace()
    try:
        with pytest.raises(native.JourneyUnmeasured, match="launch log unavailable"):
            native.wait_for_installer_endpoint(
                boot_log, fake_proc(), native.guest_release("922"), boot_log_pin=pin,
                installer_pid=lambda: pytest.fail("must not admit guest input"))
    finally:
        pin.close()
    assert sockets == ([5900] if socket_already_discovered else [])


def test_explicit_ready_observation_refuses_a_substitute_log(tmp_path):
    rundir, artifacts = slot_run(tmp_path)
    pin = bind_boot_log(rundir)
    pin.path.unlink()
    pin.path.write_text("[READY] desktop settled\n")
    lifecycle = native.LifecycleObservations(artifacts)
    try:
        lifecycle.installer_ready(pin.path, None, read_log=pin.read_available)
    finally:
        pin.close()
    assert [event["boundary"] for event in lifecycle.record["events"]] == ["READY-unmeasured"]


@pytest.mark.parametrize("replacement", ["missing", "unreadable", "symlink", "regular"])
@pytest.mark.parametrize("primary_unmeasured", [False, True])
def test_shutdown_preserves_primary_with_lost_pinned_log(
        tmp_path, monkeypatch, replacement, primary_unmeasured):
    rundir, artifacts = slot_run(tmp_path)
    boot_log = rundir / "boot.log"
    identity = pin_ring_lease(rundir)
    pin = bind_boot_log(rundir)
    old_log = rundir / "original.log"
    foreign_log = tmp_path / "foreign.log"
    foreign_log.write_text("[ATA-ACCESS-RING-CONFIG] limit=0\n" + _DRAIN_DONE
                           + "[CUDA] authentic guest POWERDOWN acknowledged\n")
    image = artifacts / native.installer.INSTALLER_EXIT_RAM_IMAGE
    image.write_bytes(b"keep exit RAM")
    exc_type = native.JourneyUnmeasured if primary_unmeasured else native.JourneyError
    original = exc_type("primary shutdown error")

    def failed_stop(*_args, read_boot_log, **_kwargs):
        if replacement == "unreadable":
            def refused_open():
                raise PermissionError("owned boot log is unreadable")

            monkeypatch.setattr(pin, "open", refused_open)
        else:
            boot_log.rename(old_log)
            if replacement == "symlink":
                boot_log.symlink_to(foreign_log)
            elif replacement == "regular":
                boot_log.write_text(foreign_log.read_text())
        assert read_boot_log() == ""
        raise original

    monkeypatch.setattr(native.installer, "stop_authentically", failed_stop)
    with pytest.raises(exc_type, match="primary shutdown error") as caught:
        native.stop_installer_after_copy(
            artifacts, boot_log, fake_proc(0), vm_home=tmp_path, packaged=True,
            ata_access_ring_limit=0, ata_ring_lease=identity, boot_log_pin=pin)
    assert type(caught.value) is exc_type
    assert (caught.value if primary_unmeasured else caught.value.__cause__) is original
    receipt = json.loads((artifacts / "installer-shutdown.json").read_text())
    assert receipt["copyCompleted"] and receipt["quitReturnedToFinder"]
    assert receipt["error"] == str(original)
    assert receipt["authenticPowerdown"] is None
    assert receipt["bootLogError"]
    assert "installer-prefs" in receipt["runEvidenceKept"]
    assert "installer-boot.log" not in receipt["runEvidenceKept"]
    ring = json.loads((artifacts / native.INSTALLER_RUN_EVIDENCE).read_text())["ataAccessRing"]
    assert ring["status"] == "UNMEASURED" and ring["config"] == []
    assert image.exists()


def test_stopped_explicit_arm_with_missing_log_is_unmeasured(tmp_path, monkeypatch):
    rundir, artifacts = slot_run(tmp_path)
    boot_log = rundir / "boot.log"
    identity, pin = pin_ring_lease(rundir), bind_boot_log(rundir)
    image = artifacts / native.installer.INSTALLER_EXIT_RAM_IMAGE
    image.write_bytes(b"keep exit RAM")

    def stopped(*_args, **_kwargs):
        boot_log.unlink()
        return SimpleNamespace(to_dict=lambda: {"exitCode": 0})

    monkeypatch.setattr(native.installer, "stop_authentically", stopped)
    with pytest.raises(native.JourneyUnmeasured, match="installer shutdown log unavailable"):
        native.stop_installer_after_copy(
            artifacts, boot_log, fake_proc(0), vm_home=tmp_path, packaged=True,
            ata_access_ring_limit=0, ata_ring_lease=identity, boot_log_pin=pin)
    receipt = json.loads((artifacts / "installer-shutdown.json").read_text())
    assert receipt["authenticPowerdown"] is None and receipt["bootLogError"]
    assert receipt["shutdownWait"] == {"exitCode": 0}
    assert image.exists()


def test_secondary_shutdown_diagnostics_do_not_replace_primary(tmp_path, monkeypatch):
    rundir, artifacts = slot_run(tmp_path)
    boot_log = rundir / "boot.log"
    original = native.JourneyError("primary shutdown failure")

    def failed_stop(*_args, **_kwargs):
        raise original

    def failed_retention(*_args, **_kwargs):
        raise OSError("cannot retain slot record")

    def failed_signature(*_args):
        raise ValueError("cannot classify power sequence")

    monkeypatch.setattr(native.installer, "stop_authentically", failed_stop)
    monkeypatch.setattr(native, "retain_installer_run_evidence", failed_retention)
    monkeypatch.setattr(native, "classify_host_power_sequence", failed_signature)
    with pytest.raises(native.JourneyError, match="primary shutdown failure") as caught:
        native.stop_installer_after_copy(
            artifacts, boot_log, fake_proc(0), vm_home=tmp_path, packaged=True)
    assert caught.value.__cause__ is original
    receipt = json.loads((artifacts / "installer-shutdown.json").read_text())
    assert receipt["runEvidenceError"] == "cannot retain slot record"
    assert receipt["powerSequenceError"] == "cannot classify power sequence"


def test_successful_pinned_arm_retires_ram_after_verification(tmp_path, monkeypatch):
    rundir, artifacts = slot_run(tmp_path)
    boot_log = rundir / "boot.log"
    image = artifacts / native.installer.INSTALLER_EXIT_RAM_IMAGE
    image.write_bytes(b"exit RAM")
    unrelated = tmp_path / "unrelated.log"
    unrelated.write_text("unrelated bytes")
    (artifacts / "installer-boot.log").symlink_to(unrelated)
    boot_log.write_text("[ATA-ACCESS-RING-CONFIG] limit=0\n"
                        "[CUDA] authentic guest POWERDOWN acknowledged\n"
                        f"[EXIT-RAMDUMP] file={image} RAMSize=10000000\n"
                        "[MMIO-SITE-DIRECT] guarded ATA Data treatment enabled\n"
                        "[MMIO-SITE-DIRECT] summary gen=0 reason=exit armed=1 hits=10 misses=0\n"
                        + _DRAIN_DONE)
    identity, pin = pin_ring_lease(rundir), bind_boot_log(rundir)

    def stopped(*_args, read_boot_log, **_kwargs):
        assert "limit=0" in read_boot_log()
        return SimpleNamespace(to_dict=lambda: {"exitCode": 0})

    monkeypatch.setattr(native.installer, "stop_authentically", stopped)
    copy_log = native.stop_installer_after_copy(
        artifacts, boot_log, fake_proc(0), vm_home=tmp_path, packaged=True,
        ata_access_ring_limit=0, ata_ring_lease=identity, boot_log_pin=pin)
    boot_log.unlink()
    boot_log.symlink_to(unrelated)
    assert copy_log == artifacts / "installer-boot.log"
    assert native.parse_mmio_site_direct(copy_log)["hits"] == 10
    receipt = json.loads((artifacts / "installer-shutdown.json").read_text())
    assert receipt["authenticPowerdown"] and receipt["bootLogError"] is None
    assert unrelated.read_text() == "unrelated bytes"
    assert not (artifacts / "installer-boot.log").is_symlink()
    assert not image.exists()
    retired = json.loads((artifacts / "installer-exit-ram-image.json").read_text())
    assert retired["exitLine"].startswith(f"[EXIT-RAMDUMP] file={image} ")


@pytest.mark.parametrize("lease_kwargs, reason", [
    ({"lease_rundir": "/tmp/ss-slots/slot3/runs/other.1"}, "names another run"),
    ({"emu_pid": ""}, "numeric emu_pid"),
    ({"end": True}, "already released"),
])
def test_foreign_or_released_lease_is_never_signalled(tmp_path, lease_kwargs, reason):
    rundir, artifacts = slot_run(tmp_path, **lease_kwargs)
    calls = []
    record = native.retain_installer_run_evidence(
        artifacts, rundir / "boot.log", fake_proc(), outcome="x", stop_emulator=True,
        capture=lambda pid, proc: calls.append(pid) or {})
    assert calls == []
    assert record["stop"]["performed"] is False and reason in record["stop"]["reason"]
    # The copy still happens; without a drain the counters are UNPRINTED, not zero.
    assert (artifacts / "installer-boot.log").exists()
    assert record["bootLogReceipts"]["dumpDone"] is False


def test_exited_process_is_copied_without_any_signal(tmp_path):
    rundir, artifacts = slot_run(tmp_path, snapshot=False)
    calls = []
    record = native.retain_installer_run_evidence(
        artifacts, rundir / "boot.log", fake_proc(0), outcome="installer-shutdown-passed",
        stop_emulator=True, capture=lambda pid, proc: calls.append(pid) or {})
    assert calls == []
    assert "already exited" in record["stop"]["reason"]
    # lease.snapshot not yet published: the live lease is kept because it names this rundir.
    assert "installer-slot-lease" in record["kept"]
    assert "rundir=" in (artifacts / "installer-slot-lease").read_text()
    assert any(m["source"].endswith("lease.snapshot") for m in record["missing"])


def test_no_stop_requested_only_copies(tmp_path):
    rundir, artifacts = slot_run(tmp_path)
    record = native.retain_installer_run_evidence(
        artifacts, rundir / "boot.log", fake_proc(), outcome="installer-shutdown-failed",
        stop_emulator=False, capture=lambda pid, proc: pytest.fail("must not signal"))
    assert record["stop"] is None
    assert "installer-boot.log" in record["kept"]


def test_missing_rundir_records_are_listed_not_raised(tmp_path):
    artifacts = tmp_path / "artifacts"
    artifacts.mkdir()
    gone = tmp_path / "ss-slots" / "slot1" / "runs" / "recycled" / "boot.log"
    record = native.retain_installer_run_evidence(
        artifacts, gone, fake_proc(), outcome="x", stop_emulator=True,
        capture=lambda pid, proc: pytest.fail("must not signal"))
    assert record["kept"] == {}
    assert len(record["missing"]) >= len(native.INSTALLER_RUNDIR_RECORDS)
    assert "no slot lease" in record["stop"]["reason"]


def test_capture_failure_is_recorded_and_copy_continues(tmp_path):
    rundir, artifacts = slot_run(tmp_path)

    def broken(pid, proc):
        raise PermissionError("kill refused")
    record = native.retain_installer_run_evidence(
        artifacts, rundir / "boot.log", fake_proc(), outcome="x", stop_emulator=True,
        capture=broken)
    assert record["stop"]["performed"] is False and "kill refused" in record["stop"]["reason"]
    assert "installer-boot.log" in record["kept"]


def test_pending_hook_runs_once_and_never_raises(tmp_path, monkeypatch):
    rundir, artifacts = slot_run(tmp_path)
    proc, calls = fake_proc(), []
    monkeypatch.setattr(native.installer, "capture_on_timeout",
                        draining_capture(rundir, proc, calls))
    monkeypatch.setattr(native, "PENDING_INSTALLER_EVIDENCE",
                        {"artifacts": artifacts, "boot_log": rundir / "boot.log", "proc": proc})
    record = native.retain_pending_installer_evidence(error=native.JourneyError("timeout"))
    assert record["outcome"] == "error-before-installer-shutdown"
    assert calls == [4242]
    assert native.PENDING_INSTALLER_EVIDENCE is None
    assert native.retain_pending_installer_evidence(error=None, returned=3) is None

    # A broken pending record is swallowed: the journey's own exception must surface.
    monkeypatch.setattr(native, "PENDING_INSTALLER_EVIDENCE", {"artifacts": artifacts})
    assert native.retain_pending_installer_evidence(error=RuntimeError("x")) is None


def test_run_and_cleanup_retains_before_cleanup_and_keeps_the_error(tmp_path, monkeypatch):
    order = []
    monkeypatch.setenv("NS_BOOT_ADMITTED", "exclusive")
    monkeypatch.setenv("NS_HOST_EXCLUSIVE_TOKEN", "test-token")

    def failing_main(*_):
        native.PENDING_INSTALLER_EVIDENCE = {"artifacts": tmp_path, "boot_log": tmp_path / "b",
                                             "proc": fake_proc(1)}
        raise native.JourneyError("installer error dialog during copy")

    monkeypatch.setattr(native, "_main", failing_main)
    monkeypatch.setattr(native, "retain_pending_installer_evidence",
                        lambda **kw: order.append(("retain", type(kw.get("error")).__name__)))
    monkeypatch.setattr(native, "cleanup", lambda: order.append(("cleanup",)))
    monkeypatch.setattr(native.installer, "cleanup_active_launches",
                        lambda: order.append(("cleanup_active",)))
    monkeypatch.setattr(native.installer.vnc_driver, "shutdown", lambda: None)
    with pytest.raises(native.JourneyError, match="error dialog"):
        native.main([])
    assert order == [("retain", "JourneyError"), ("cleanup",), ("cleanup_active",)]


def test_run_and_cleanup_return_code_is_unchanged(tmp_path, monkeypatch):
    seen = []
    monkeypatch.setenv("NS_BOOT_ADMITTED", "exclusive")
    monkeypatch.setenv("NS_HOST_EXCLUSIVE_TOKEN", "test-token")
    monkeypatch.setattr(native, "_main", lambda *_: 4)
    monkeypatch.setattr(native, "retain_pending_installer_evidence",
                        lambda **kw: seen.append(kw))
    monkeypatch.setattr(native, "cleanup", lambda: None)
    monkeypatch.setattr(native.installer, "cleanup_active_launches", lambda: None)
    monkeypatch.setattr(native.installer.vnc_driver, "shutdown", lambda: None)
    assert native.main([]) == 4
    assert seen == [{"returned": 4}]


def test_partial_lifecycle_keeps_exact_original_exception(tmp_path, monkeypatch):
    monkeypatch.setenv("NS_BOOT_ADMITTED", "exclusive")
    monkeypatch.setenv("NS_HOST_EXCLUSIVE_TOKEN", "test-token")
    original = native.JourneyError("original installation failure")

    def fail(*_):
        native.PENDING_LIFECYCLE = native.LifecycleObservations(tmp_path)
        native.PENDING_LIFECYCLE.observe("target-boot", "launch-requested")
        raise original

    monkeypatch.setattr(native, "_main", fail)
    monkeypatch.setattr(native, "retain_pending_installer_evidence", lambda **kw: None)
    monkeypatch.setattr(native, "cleanup", lambda: None)
    monkeypatch.setattr(native.installer, "cleanup_active_launches", lambda: None)
    monkeypatch.setattr(native.installer.vnc_driver, "shutdown", lambda: None)
    with pytest.raises(native.JourneyError) as caught:
        native.main([])
    assert caught.value is original
    record = json.loads((tmp_path / "lifecycle.json").read_text())
    assert record["terminalError"] == {
        "type": "JourneyError", "message": "original installation failure"}
    assert "verdict" not in record
    assert [e["boundary"] for e in record["phaseObservations"]["events"]] == [
        "launch-requested"]
