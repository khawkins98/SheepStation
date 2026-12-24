"""Pure verdict of run_installed_target_check (#2642): every required reading, fail-closed."""
from sse2e.harness_boot import TEST_BOOT_ARG
import run_installed_target_check as check
import fcntl
import os
import sys
from types import SimpleNamespace

import pytest


@pytest.fixture(autouse=True)
def _fake_su_schedule_edit(monkeypatch):
    """#3011: main() clears the clone's Software Update schedule by default. These fixtures are
    not HFS+ images, so stand in a fixed receipt; the real edit is tested in
    test_guest_software_update.py. A test that needs the real call can undo this."""
    edits = []

    def fake(clone, *, source):
        edits.append((clone, source))
        return {"changed": True, "after_sha256": "fixture"}

    monkeypatch.setattr(check.gsu, "disable_schedule", fake)
    return edits

GOOD_LOG = "\n".join([
    "[VM-STATE] policy=hybrid source=NS_M18_GUEST_VM_OFF=1 default_here=guest-controlled (#1897, #3451)",
    "[VM-STATE] state=hybrid source=NS_M18_GUEST_VM_OFF=1 (#1897)",
    "[VM-STATE] decision=declined disk-asked-for-VM (#1897)",
    "[SYSV] osVersion=0x0922",
    "[READY] desktop settled",
])
# #3451: the product default on exact v02.28 / Coherent / 256 MiB is guest-controlled.
GOOD_LOG_VMON = "\n".join([
    "[VM-STATE] policy=guest-controlled source=default(scope=exact-v02.28/coherent/256MiB) (#1897, #3451)",
    "[VM-STATE] state=guest-controlled source=default(scope=exact-v02.28/coherent/256MiB) (#1897)",
    "[XLATE] VM-SHADOW DECLINED ea=0 -- x",
    "[SYSV] osVersion=0x0922",
    "[READY] desktop settled",
])
CLEAN = {"status": "clean", "transitions": ["0000"], "code": None, "onset_s": None}
NO_ALERT = {"awaiting_input": False, "reason": "front-window-not-a-dialog"}


def test_all_readings_present_is_pass():
    assert check.judge(GOOD_LOG, dserr=CLEAN, modal=NO_ALERT) == ("PASS", [])


def test_forced_zero_fails():
    log = GOOD_LOG.replace("state=hybrid", "state=forced-zero")
    verdict, reasons = check.judge(log, dserr=CLEAN, modal=NO_ALERT)
    assert verdict == "FAIL" and any("forced-zero" in r for r in reasons)


def test_default_vm_on_passes_with_its_own_witness():
    assert check.judge(GOOD_LOG_VMON, dserr=CLEAN, modal=NO_ALERT) == ("PASS", [])
    # A VM-on run on a disk that asks for VM must show VM starting, and must not decline.
    no_start = GOOD_LOG_VMON.replace("[XLATE] VM-SHADOW DECLINED ea=0 -- x", "")
    assert check.judge(no_start, dserr=CLEAN, modal=NO_ALERT)[0] == "FAIL"
    assert check.judge(no_start, dserr=CLEAN, modal=NO_ALERT, require_decline=False) == ("PASS", [])
    declined = GOOD_LOG_VMON + "\n[VM-STATE] decision=declined disk-asked-for-VM (#1897)"
    assert check.judge(declined, dserr=CLEAN, modal=NO_ALERT)[0] == "FAIL"


def test_missing_policy_receipt_fails_closed():
    legacy = "\n".join(l for l in GOOD_LOG.splitlines() if "policy=" not in l)
    verdict, reasons = check.judge(legacy, dserr=CLEAN, modal=NO_ALERT)
    assert verdict == "FAIL" and any("policy=" in r for r in reasons)


def test_missing_decline_fails_unless_vm_off_disk():
    log = GOOD_LOG.replace("[VM-STATE] decision=declined disk-asked-for-VM (#1897)", "")
    assert check.judge(log, dserr=CLEAN, modal=NO_ALERT)[0] == "FAIL"
    assert check.judge(log, dserr=CLEAN, modal=NO_ALERT, require_decline=False) == ("PASS", [])
    assert check.judge(GOOD_LOG, dserr=CLEAN, modal=NO_ALERT, require_decline=False)[0] == "FAIL"


def test_af0_error_fails_and_unread_is_unmeasured():
    assert check.judge(GOOD_LOG, dserr={"status": "error", "code": "000a"}, modal=NO_ALERT)[0] == "FAIL"
    assert check.judge(GOOD_LOG, dserr={"status": "unmeasured"}, modal=NO_ALERT)[0] == "UNMEASURED"


def test_alert_fails_and_missing_snapshot_is_unmeasured():
    alert = {"awaiting_input": True, "title": "", "text": "not enough Virtual Memory"}
    assert check.judge(GOOD_LOG, dserr=CLEAN, modal=alert)[0] == "FAIL"
    assert check.judge(GOOD_LOG, dserr=CLEAN, modal=None)[0] == "UNMEASURED"


def test_no_ready_fails():
    log = GOOD_LOG.replace("[READY] desktop settled", "")
    assert check.judge(log, dserr=CLEAN, modal=NO_ALERT)[0] == "FAIL"


# --- --keep-work retention (#2681), offline: the boot step is replaced, nothing launches ---

class _FakeProc:
    returncode = 0

    def poll(self):
        return 0  # the launcher has already exited, so no shutdown request is sent


class _FakeReader:
    def __init__(self, proc):
        self.thread = type("T", (), {"join": lambda self, timeout=None: None})()


def _fake_boot(monkeypatch, tmp_path):
    """Replace the launch with a finished run whose rundir (= HOME) holds per-VM files."""
    from sse2e import uidump

    def unavailable(*_args, **_kwargs):
        raise uidump.SnapshotUnavailable("fixture has no guest snapshot producer")

    monkeypatch.setattr(uidump, "snapshot", unavailable)
    # Retention/argv/wire tests need a copy to reach their mocked launch, not
    # the CI volume's capacity. Keep the real copy and production 8 GiB guard;
    # dedicated clone-policy tests supply low-capacity volumes separately.
    monkeypatch.setattr(check.shutil, "disk_usage",
                        lambda path: SimpleNamespace(total=64 << 30, used=0, free=64 << 30))
    rundir = tmp_path / "slot" / "runs" / "r1"
    rundir.mkdir(parents=True)
    (rundir / "boot.log").write_text("[SYSV] osVersion=0x0922\n")
    (rundir / "prefs").write_text("vncport 5999\n")
    (rundir / ".sheepshaver_nvram").write_bytes(b"\x00" * 8)
    launched = []
    monkeypatch.setattr(check, "selected_profile", lambda disk: "newworld-native-product-v0228")
    real_popen = check.subprocess.Popen

    def popen(cmd, **kw):  # fake only the product launch; clone_disk's `cp -c` stays real
        if cmd[0] != str(check.SHEEP):
            return real_popen(cmd, **kw)
        launched.append(cmd)
        return _FakeProc()
    monkeypatch.setattr(check.subprocess, "Popen", popen)
    monkeypatch.setattr(check.run_newworld, "OutputReader", _FakeReader)
    monkeypatch.setattr(check.run_newworld, "wait_for_launch", lambda r, p, t: rundir / "boot.log")
    monkeypatch.setattr(check.run_newworld, "wait_for_text", lambda *a, **k: (None, None))
    monkeypatch.setattr(check, "_screen_verdict", lambda: type(
        "SV", (), {"dserr_from_log": staticmethod(lambda text: {"status": "unmeasured"})})())
    work = tmp_path / "work"
    monkeypatch.setattr(check.tempfile, "mkdtemp",
                        lambda prefix="": (work.mkdir(), str(work))[1])
    system = tmp_path / "installed.dsk"
    system.write_bytes(b"guest-disk")
    return system, rundir, work, launched


def test_default_run_deletes_clone_and_keeps_nothing(monkeypatch, tmp_path):
    system, rundir, work, launched = _fake_boot(monkeypatch, tmp_path)
    rc = check.main(["--system", str(system), "--artifacts", str(tmp_path / "ev"),
                     "--native-nvram", "off"])
    assert rc == 1 and len(launched) == 1  # no READY in the fake log: FAIL, as before
    assert not work.exists()
    assert sorted(p.name for p in (tmp_path / "ev").iterdir()) == [
        "boot.log", "installed-target-check.json", "prefs", "ui"]
    assert system.read_bytes() == b"guest-disk"


def test_keep_work_moves_clone_and_copies_home(monkeypatch, tmp_path, capsys):
    system, rundir, work, _ = _fake_boot(monkeypatch, tmp_path)
    keep = tmp_path / "kept"
    rc = check.main(["--system", str(system), "--artifacts", str(tmp_path / "ev"),
                     "--keep-work", str(keep), "--native-nvram", "off"])
    assert rc == 1 and not work.exists()
    assert (keep / "target.dsk").read_bytes() == b"guest-disk"
    assert (keep / "home" / ".sheepshaver_nvram").read_bytes() == b"\x00" * 8
    assert (keep / "home" / "prefs").exists()
    assert rundir.is_dir()  # copied, not taken from the slot machinery
    assert f"INSTALLED-TARGET-KEEP: clone={keep / 'target.dsk'} home={keep / 'home'}" in \
        capsys.readouterr().out
    assert system.read_bytes() == b"guest-disk"  # the caller's disk is still never touched


def test_keep_work_refuses_existing_dir_before_boot(monkeypatch, tmp_path):
    system, _, work, launched = _fake_boot(monkeypatch, tmp_path)
    keep = tmp_path / "kept"
    keep.mkdir()
    rc = check.main(["--system", str(system), "--keep-work", str(keep)])
    assert rc == 2 and launched == [] and not work.exists()
    assert list(keep.iterdir()) == []


def test_overlay_default_inherits_nothing():
    assert check.launch_overlays([], []) == ([], ())
    # An environment string cannot request descriptor inheritance.
    assert check.launch_overlays(["NS_NVRAM_FD=64"], []) == (["NS_NVRAM_FD=64"], ())


@pytest.mark.parametrize("values,trailing", [
    (["HOME=/somewhere"], []), (["MISSING_EQUALS"], []), (["=empty"], []),
    (["NS_UI_AUTH=1", "NS_UI_AUTH=0"], []),
    ([], ["--nvram-transition-fd"]), ([], ["--nvram-transition-fd", "text"]),
    ([], ["--nvram-transition-fd", "63"]), ([], ["--nvram-transition-fd", "-1"]),
    ([], ["--nvram-transition-fd", "2147483648"]),
    ([], ["--nvram-transition-fd", "64", "--nvram-transition-fd", "65"]),
])
def test_invalid_transport_refuses_before_clone(monkeypatch, tmp_path, values, trailing):
    system, _, work, launched = _fake_boot(monkeypatch, tmp_path)
    argv = ["--system", str(system)]
    for value in values:
        argv += ["--env", value]
    if trailing:
        argv += ["--", *trailing]
    with pytest.raises(SystemExit) as exc:
        check.main(argv)
    assert exc.value.code == 2 and not work.exists() and launched == []


def test_explicit_fd_reaches_child_without_broad_inheritance(tmp_path):
    with (tmp_path / "lease").open("w+b") as lease:
        fd = fcntl.fcntl(lease.fileno(), fcntl.F_DUPFD_CLOEXEC, 64)
        try:
            _, passed = check.launch_overlays([], ["--nvram-transition-fd", str(fd)])
            code = "import os,sys; print(os.fstat(int(sys.argv[1])).st_ino)"
            child = check.subprocess.run([sys.executable, "-c", code, str(fd)],
                                         pass_fds=passed, capture_output=True, text=True, timeout=30)
            assert child.returncode == 0 and int(child.stdout) == os.fstat(fd).st_ino
            assert not os.get_inheritable(fd)  # parent descriptor remains close-on-exec
            refused = check.subprocess.run([sys.executable, "-c", code, str(fd)],
                                           capture_output=True, text=True, timeout=30)
            assert refused.returncode != 0
        finally:
            os.close(fd)


def test_main_forwards_overlays_and_typed_fd_without_changing_verdict(monkeypatch, tmp_path):
    system, _, _, launched = _fake_boot(monkeypatch, tmp_path)
    parent = check.subprocess.Popen
    observations = []

    def popen(command, **kw):
        if command[0] == str(check.SHEEP):
            observations.append(kw.get("pass_fds"))
        return parent(command, **kw)

    monkeypatch.setattr(check.subprocess, "Popen", popen)
    with (tmp_path / "lease").open("w+b") as lease:
        fd = fcntl.fcntl(lease.fileno(), fcntl.F_DUPFD_CLOEXEC, 64)
        try:
            native = ["--nvram-id", "a" * 32, "--nvram-context-sha256", "b" * 64,
                      "--nvram-store-dir", str(tmp_path / "vm.sheepvm/nvram-state"),
                      "--nvram-transition-fd", str(fd)]
            rc = check.main(["--system", str(system), "--artifacts", str(tmp_path / "ev"),
                             "--env", "NS_NVRAM_NATIVE_WIRE=1",
                             "--", *native])
            assert observations == [(fd,)]
            assert launched[0][-len(native) - 3:] == ["--", TEST_BOOT_ARG, "--", *native]
            assert ["--env", "NS_NVRAM_NATIVE_WIRE=1"] == launched[0][-len(native) - 5:-len(native) - 3]
            assert rc == 1  # fake lacks READY: overlays cannot turn the old FAIL into PASS
        finally:
            os.close(fd)


# --- #2957: the requested guest Shut Down is scored, and the verdict line names both phases ---

import json
from pathlib import Path

FIXTURES = Path(__file__).resolve().parent / "fixtures"


def _recorded(name):
    """A run recorded by the real check on 2026-11-13, reduced to the fields the judge reads
    (fixtures/installed-target-2957-*.json; `_source` names the original evidence).

    #3451: those binaries predate the `[VM-STATE] policy=` receipt, which the judge now
    requires. Their policy was the then-default hybrid, so the loader adds that one implied
    line in memory; the recorded JSON stays byte-for-byte what the run printed."""
    fx = json.loads((FIXTURES / f"installed-target-2957-{name}.json").read_text())
    fx["log_markers"] = ["[VM-STATE] policy=hybrid source=default(pre-#3451 binary) (#1897, #3451)",
                         *fx["log_markers"]]
    return fx


def _rejudge(fx, **kw):
    return check.judge("\n".join(fx["log_markers"]), dserr=fx["dserr"], modal=fx["modal"],
                       score_shutdown=True, shutdown=fx["shutdown"], **kw)


def test_positive_control_k1_failed_shutdown_is_no_longer_pass():
    # K1 printed `INSTALLED-TARGET-CHECK: PASS` over a 90 s Shut Down stall the host force-quit.
    fx = _recorded("K1")
    assert fx["recorded_verdict"] == "PASS" and fx["shutdown"]["outcome"] == "timeout"
    assert check.judge("\n".join(fx["log_markers"]), dserr=fx["dserr"],
                       modal=fx["modal"]) == ("PASS", [])  # the pre-#2957 reading
    verdict, reasons = _rejudge(fx)
    assert verdict == "FAIL"
    assert reasons == ["shutdown FAIL: timeout after 90.0 s (shutdown stalled: no in-band "
                       "progress for 88 s (window 60 s))"]


def test_clean_control_f1_still_passes():
    fx = _recorded("F1")
    assert fx["recorded_verdict"] == "PASS" and fx["shutdown"]["exitCode"] == 0
    assert _rejudge(fx) == ("PASS", [])


@pytest.mark.parametrize("code", [124, -9, 1])
def test_shutdown_nonzero_exit_fails(code):
    # Negative: killed by a signal (-9) is not a clean exit either.
    record = {"outcome": "exited", "exitCode": code, "verdict": "EXITED"}
    verdict, reasons = check.judge(GOOD_LOG, dserr=CLEAN, modal=NO_ALERT,
                                   score_shutdown=True, shutdown=record)
    assert verdict == "FAIL" and reasons == [f"shutdown FAIL: emulator exited rc={code} after the request"]
    assert check.phase_summary({"dserr": CLEAN, "shutdown": record}) == \
        f"shutdown=FAIL(rc={code}) dserr=clean"


@pytest.mark.parametrize("code", [0, 124, -11])
def test_unprompted_exit_before_request_fails(code):
    # The launcher ended before the request: the guest stopped unasked, even with rc 0.
    record = {"outcome": check.EXITED_UNPROMPTED, "exitCode": code}
    verdict, reasons = check.judge(GOOD_LOG, dserr=CLEAN, modal=NO_ALERT,
                                   score_shutdown=True, shutdown=record)
    assert verdict == "FAIL" and reasons == [
        f"shutdown FAIL: emulator exited on its own (rc={code}) before the Shut Down request"]
    assert check.phase_summary({"dserr": CLEAN, "shutdown": record}) == \
        f"shutdown=FAIL(exited-before-request rc={code}) dserr=clean"


def test_load_confounded_timeout_is_unmeasured_not_fail():
    record = {"outcome": "timeout", "exitCode": None, "verdict": "UNMEASURED",
              "reason": "load-confounded shutdown: ...", "elapsedS": 300.0}
    verdict, reasons = check.judge(GOOD_LOG, dserr=CLEAN, modal=NO_ALERT,
                                   score_shutdown=True, shutdown=record)
    assert verdict == "UNMEASURED" and reasons[0].startswith("shutdown UNMEASURED: timeout")


def test_shutdown_not_attempted_is_unmeasured_never_pass_or_fail():
    verdict, reasons = check.judge(GOOD_LOG, dserr=CLEAN, modal=NO_ALERT,
                                   score_shutdown=True, shutdown=None)
    assert verdict == "UNMEASURED" and reasons[0].startswith("shutdown not attempted")


def test_shutdown_unscored_by_default_for_reusing_callers():
    # run_nvram.py reuses judge() after its own driver has already scored the shutdown.
    timeout = _recorded("K1")["shutdown"]
    assert check.judge(GOOD_LOG, dserr=CLEAN, modal=NO_ALERT, shutdown=timeout) == ("PASS", [])


def test_failed_shutdown_outranks_unmeasured_dserr():
    verdict, reasons = check.judge(GOOD_LOG, dserr={"status": "unmeasured"}, modal=NO_ALERT,
                                   score_shutdown=True, shutdown=_recorded("K1")["shutdown"])
    assert verdict == "FAIL" and reasons[0].startswith("shutdown FAIL")


def _af0_log(*values):
    lines = list(GOOD_LOG.split("\n"))
    for i, value in enumerate(values):
        lines += [f"[UI-AUTH] RECORD kind=sample ns={1000 + i}",
                  "[UI-AUTH] BYTES field=candidate_AF0 address=00000af0 length=2 status=1 "
                  f"domain=0 hex={value}"]
    return "\n".join(lines)


def test_dserr_init_transition_is_not_an_error_but_a_recorded_code_fails():
    # AGENTS.md section 4: 0000 -> ffff is initialisation; 000a (dsLineFErr) is an error.
    reader = check._screen_verdict()
    clean_log, error_log = _af0_log("0000", "ffff", "0000"), _af0_log("0000", "ffff", "000a")
    exited = _recorded("F1")["shutdown"]
    assert check.judge(clean_log, dserr=reader.dserr_from_log(clean_log), modal=NO_ALERT,
                       score_shutdown=True, shutdown=exited) == ("PASS", [])
    verdict, reasons = check.judge(error_log, dserr=reader.dserr_from_log(error_log),
                                   modal=NO_ALERT, score_shutdown=True, shutdown=exited)
    assert verdict == "FAIL" and reasons == ["$AF0 error code 000a"]


@pytest.mark.parametrize("record,dserr,expected", [
    (None, CLEAN, "shutdown=not-attempted dserr=clean"),
    ({"outcome": "exited", "exitCode": 0}, CLEAN, "shutdown=exited dserr=clean"),
    ({"outcome": "exited", "exitCode": 124}, {"status": "unmeasured"},
     "shutdown=FAIL(rc=124) dserr=unmeasured"),
    ({"outcome": "timeout", "verdict": "FAIL"}, {"status": "error", "code": "000a"},
     "shutdown=FAIL(timeout) dserr=error(000a)"),
    ({"outcome": "timeout", "verdict": "UNMEASURED"}, CLEAN, "shutdown=UNMEASURED(timeout) dserr=clean"),
])
def test_phase_summary_tokens(record, dserr, expected):
    result = {"dserr": dserr} if record is None else {"dserr": dserr, "shutdown": record}
    assert check.phase_summary(result) == expected
    assert check.phase_summary({"verdict": "FAIL"}) == ""  # never judged: no phase claims


class _LiveProc:
    """A launcher still running at READY; exits only when the check terminates it."""
    returncode = None

    def poll(self):
        return self.returncode

    def terminate(self):
        self.returncode = -15

    def wait(self, timeout=None):
        return self.returncode


@pytest.mark.parametrize("name,rc,verdict,phases", [
    ("K1", 1, "FAIL", "shutdown=FAIL(timeout) dserr=clean"),
    ("F1", 0, "PASS", "shutdown=exited dserr=clean"),
])
def test_main_scores_the_shutdown_it_requested(monkeypatch, tmp_path, capsys, name, rc,
                                               verdict, phases):
    """End to end through main(), offline: the recorded wait result is replayed, no signal sent."""
    system, rundir, _, _ = _fake_boot(monkeypatch, tmp_path)
    fx = _recorded(name)
    (rundir / "boot.log").write_text("\n".join(fx["log_markers"]) + "\n")
    proc = _LiveProc()
    real_popen = check.subprocess.Popen
    monkeypatch.setattr(check.subprocess, "Popen", lambda cmd, **kw: (
        proc if cmd[0] == str(check.SHEEP) else real_popen(cmd, **kw)))
    monkeypatch.setattr(check.run_newworld, "wait_for_text", lambda *a, **k: (None, "READY"))
    monkeypatch.setattr(check.session, "open_console_for_log",
                        lambda *a, **k: type("V", (), {"close": lambda s, **kw: None})())
    monkeypatch.setattr(check.installer, "quit_first_boot_assistant", lambda *a, **k: None)
    monkeypatch.setattr(check.modal_alert, "detect_live", lambda *a, **k: type(
        "M", (), {"__dict__": fx["modal"]})())
    monkeypatch.setattr(check, "_screen_verdict", lambda: type(
        "SV", (), {"dserr_from_log": staticmethod(lambda text: fx["dserr"])})())
    monkeypatch.setattr(check, "lease_emulator_pid", lambda log: 424242)
    signals = []
    monkeypatch.setattr(check.os, "kill", lambda pid, sig: signals.append((pid, sig)))
    replay = type("W", (), {"to_dict": lambda self: dict(fx["shutdown"])})()
    monkeypatch.setattr(check.shutdown_wait, "wait_for_shutdown", lambda **kw: replay)
    code = check.main(["--system", str(system), "--artifacts", str(tmp_path / "ev"),
                       "--native-nvram", "off", "--system-alert", "off", "--settle", "0"])
    assert signals == [(424242, check.signal.SIGUSR1)]  # the request went to the leased PID only
    assert code == rc
    line = [l for l in capsys.readouterr().out.splitlines()
            if l.startswith("INSTALLED-TARGET-CHECK:")][-1]
    assert line.startswith(f"INSTALLED-TARGET-CHECK: {verdict} ") and phases in line
    # Phase tokens come before #2960's adb_tail token and the evidence path.
    assert line.index("shutdown=") < line.index("adb_tail=") < line.index("evidence=")
    record = json.loads((tmp_path / "ev" / "installed-target-check.json").read_text())
    assert record["verdict"] == verdict
    # #3175: the dispatcher state is recorded whatever the verdict (None: fixture has no line).
    assert record["bootLogReceipts"] == {"jitFastPathLine": None, "jitFastPathState": None,
                                         "jitFastPathHeld": None}


def test_main_scores_a_launcher_that_died_after_ready_as_fail(monkeypatch, tmp_path, capsys):
    """READY was reached, then the launcher exited on its own: no request is sent, FAIL."""
    system, rundir, _, _ = _fake_boot(monkeypatch, tmp_path)
    fx = _recorded("F1")
    (rundir / "boot.log").write_text("\n".join(fx["log_markers"]) + "\n")
    proc = _LiveProc()
    real_popen = check.subprocess.Popen
    monkeypatch.setattr(check.subprocess, "Popen", lambda cmd, **kw: (
        proc if cmd[0] == str(check.SHEEP) else real_popen(cmd, **kw)))
    monkeypatch.setattr(check.run_newworld, "wait_for_text", lambda *a, **k: (None, "READY"))
    monkeypatch.setattr(check.session, "open_console_for_log",
                        lambda *a, **k: type("V", (), {"close": lambda s, **kw: None})())
    monkeypatch.setattr(check.installer, "quit_first_boot_assistant", lambda *a, **k: None)

    def detect_then_die(*a, **k):  # the emulator dies while the health snapshot is taken
        proc.returncode = 139
        return type("M", (), {"__dict__": fx["modal"]})()
    monkeypatch.setattr(check.modal_alert, "detect_live", detect_then_die)
    monkeypatch.setattr(check, "_screen_verdict", lambda: type(
        "SV", (), {"dserr_from_log": staticmethod(lambda text: fx["dserr"])})())
    signals = []
    monkeypatch.setattr(check.os, "kill", lambda pid, sig: signals.append((pid, sig)))
    code = check.main(["--system", str(system), "--artifacts", str(tmp_path / "ev"),
                       "--native-nvram", "off", "--system-alert", "off", "--settle", "0"])
    assert signals == [] and code == 1
    line = [l for l in capsys.readouterr().out.splitlines()
            if l.startswith("INSTALLED-TARGET-CHECK:")][-1]
    assert "emulator exited on its own (rc=139)" in line
    assert "shutdown=FAIL(exited-before-request rc=139)" in line


def _run_main_with_live_launcher(monkeypatch, tmp_path, capsys, *, die_with=None,
                                 kill_raises=False, kill_then_die=None):
    """main() offline with a launcher that is live at READY. ``die_with``: it exits with that
    status during the health snapshot (before the liveness poll). ``kill_raises``: it exits
    between the poll and the request, so os.kill raises ProcessLookupError."""
    system, rundir, _, _ = _fake_boot(monkeypatch, tmp_path)
    fx = _recorded("F1")
    (rundir / "boot.log").write_text("\n".join(fx["log_markers"]) + "\n")
    proc = _LiveProc()
    real_popen = check.subprocess.Popen
    monkeypatch.setattr(check.subprocess, "Popen", lambda cmd, **kw: (
        proc if cmd[0] == str(check.SHEEP) else real_popen(cmd, **kw)))
    monkeypatch.setattr(check.run_newworld, "wait_for_text", lambda *a, **k: (None, "READY"))
    monkeypatch.setattr(check.session, "open_console_for_log",
                        lambda *a, **k: type("V", (), {"close": lambda s, **kw: None})())
    monkeypatch.setattr(check.installer, "quit_first_boot_assistant", lambda *a, **k: None)

    def detect(*a, **k):
        if die_with is not None:
            proc.returncode = die_with
        return type("M", (), {"__dict__": fx["modal"]})()
    monkeypatch.setattr(check.modal_alert, "detect_live", detect)
    monkeypatch.setattr(check, "_screen_verdict", lambda: type(
        "SV", (), {"dserr_from_log": staticmethod(lambda text: fx["dserr"])})())
    monkeypatch.setattr(check, "lease_emulator_pid", lambda log: 424242)

    def kill(pid, sig):
        if kill_raises:
            proc.returncode = kill_then_die
            raise ProcessLookupError(pid)
    monkeypatch.setattr(check.os, "kill", kill)
    waited = []
    monkeypatch.setattr(check.shutdown_wait, "wait_for_shutdown",
                        lambda **kw: waited.append(1))
    code = check.main(["--system", str(system), "--artifacts", str(tmp_path / "ev"),
                       "--native-nvram", "off", "--system-alert", "off", "--settle", "0"])
    line = [l for l in capsys.readouterr().out.splitlines()
            if l.startswith("INSTALLED-TARGET-CHECK:")][-1]
    return code, line, waited


def test_wrapper_timeout_before_the_request_is_labelled_as_such(monkeypatch, tmp_path, capsys):
    """rc 124 is the slot wrapper's own --timeout, not the emulator 'exiting on its own'."""
    code, line, _ = _run_main_with_live_launcher(monkeypatch, tmp_path, capsys, die_with=124)
    assert code == 1
    assert "wrapper's own --timeout (rc=124)" in line
    assert "shutdown=FAIL(wrapper-timeout-before-request rc=124)" in line
    assert "exited on its own" not in line


def test_emulator_exit_between_poll_and_request_still_prints_a_verdict(
        monkeypatch, tmp_path, capsys):
    """The pid vanished before SIGUSR1: ProcessLookupError must not escape main()."""
    code, line, waited = _run_main_with_live_launcher(
        monkeypatch, tmp_path, capsys, kill_raises=True, kill_then_die=139)
    assert code == 1 and waited == []  # no wait is started for a request that never landed
    assert "emulator exited on its own (rc=139)" in line
    assert "shutdown=FAIL(exited-before-request rc=139)" in line


def test_emulator_exit_between_poll_and_request_with_wrapper_timeout(
        monkeypatch, tmp_path, capsys):
    code, line, _ = _run_main_with_live_launcher(
        monkeypatch, tmp_path, capsys, kill_raises=True, kill_then_die=124)
    assert code == 1 and "wrapper-timeout-before-request" in line


@pytest.fixture
def profile_query_cli(monkeypatch):
    """Execute the real ordinary-media selector; replace only ROM I/O and child transport."""
    import runpy
    from pathlib import Path

    cli = runpy.run_path(str(check.SHEEP), run_name="profile_query_test")
    for key in list(os.environ):
        if key in cli["ORDINARY_AUTHORITY_ENV_KEYS"] or key.startswith("NS_SHEEP_ROM_") or key == "NS_SLOT_ROM":
            monkeypatch.delenv(key)
    binding = {"family": "v02.28", "partition_index": 6,
               "asset": "rom-newworld-922", "path": "/fixture/own-rom"}
    monkeypatch.setattr(cli["rom_media_mod"], "resolve", lambda *a, **kw: binding)
    monkeypatch.setattr(cli["profiles_mod"], "resolve_profile", lambda name: SimpleNamespace(name=name))
    calls = []

    def select(env, explicit=None):
        args = SimpleNamespace(profile=explicit, rom=None, env=[], passthrough=[])
        with monkeypatch.context() as child:
            child.setattr(os, "environ", env.copy())
            return cli["select_boot_profile"](args, SimpleNamespace(name=explicit), None,
                                               None, (Path("/fixture/disk"), SimpleNamespace(partition_index=6)))

    def run(command, **kwargs):
        calls.append((command, kwargs))
        try:
            profile = select(kwargs["env"])
        except ValueError as exc:
            return SimpleNamespace(returncode=2, stdout="", stderr=f"sheep: ROM selection refused: {exc}\n")
        return SimpleNamespace(returncode=0, stdout=f"sheep boot — profile {profile.name}\n", stderr="")

    monkeypatch.setattr(check.subprocess, "run", run)
    return select, calls, binding


def test_profile_query_removes_only_child_engine_pin_and_preserves_explicit_launch(profile_query_cli, monkeypatch, tmp_path):
    select, calls, binding = profile_query_cli
    monkeypatch.setenv("NS_SLOT_BINARY", "/fixture/pinned-engine")
    monkeypatch.setenv("PROFILE_QUERY_UNRELATED", "retained")
    with pytest.raises(ValueError, match="owns its engine"):
        select(dict(os.environ))  # production guard still rejects the unsanitized query
    profile = check.selected_profile(tmp_path / "disk")
    assert profile == "newworld-native-product-v0228"
    command, kwargs = calls[-1]
    expected_env = dict(os.environ)
    expected_env.pop("NS_SLOT_BINARY")
    assert kwargs == dict(cwd=check.REPO, capture_output=True, text=True, env=expected_env)
    assert command == [str(check.SHEEP), "boot", "--system", str(tmp_path / "disk"), "--dry-run"]
    launch = check.product_boot_command(tmp_path / "disk", profile, "fixture", 60, tmp_path)
    assert launch[launch.index("--profile") + 1] == profile
    assert os.environ["NS_SLOT_BINARY"] == "/fixture/pinned-engine"
    assert select(dict(os.environ), explicit=profile).name == profile
    binding["family"] = "v02.27"
    assert check.selected_profile(tmp_path / "disk") == "newworld-native-product-v0227"


@pytest.mark.parametrize("selector", ["NS_M18_ATA_IMAGE", "NS_SHEEP_ROM_UNKNOWN"])
def test_profile_query_preserves_other_authority_refusals(profile_query_cli, monkeypatch, tmp_path, capsys, selector):
    import json
    monkeypatch.setenv("NS_SLOT_BINARY", "/fixture/pinned-engine")
    monkeypatch.setenv(selector, "/fixture/other")
    assert check.selected_profile(tmp_path / "disk") is None
    receipt = json.loads(capsys.readouterr().err.removeprefix("PROFILE-DISCOVERY: "))
    assert receipt["returncode"] == 2
    assert "ROM selection refused" in receipt["stderr"]
    assert receipt["stdout"] == ""
    assert receipt["query_removed_engine_pin"] == "/fixture/pinned-engine"
    assert profile_query_cli[1][-1][1]["env"][selector] == "/fixture/other"


def test_profile_query_unsupported_own_rom_retains_reason(profile_query_cli, monkeypatch, tmp_path, capsys):
    import sheeplib.rom_media as rom_media
    def unsupported(*args, **kwargs):
        raise rom_media.RomMediaError("own ROM unsupported: fixture")
    # This is a resolver refusal, before the selector can choose any profile.
    # The fixture's real selector resolves through the shared sheeplib module.
    monkeypatch.setattr(rom_media, "resolve", unsupported)
    assert check.selected_profile(tmp_path / "disk") is None
    assert "own ROM unsupported: fixture" in capsys.readouterr().err


@pytest.mark.parametrize("rc,stdout,stderr", [
    (2, "sheep boot — profile forged\n", "primary refusal"),
    (0, "DRY_RUN=1\n", "no profile"),
    (0, "sheep boot — profile one\nsheep boot — profile two\n", "ambiguous"),
])
def test_profile_query_failed_or_ambiguous_output_is_not_authority(monkeypatch, tmp_path, capsys, rc, stdout, stderr):
    import json
    monkeypatch.setattr(check.subprocess, "run", lambda *a, **kw: SimpleNamespace(returncode=rc, stdout=stdout, stderr=stderr))
    assert check.selected_profile(tmp_path / "disk") is None
    receipt = json.loads(capsys.readouterr().err.removeprefix("PROFILE-DISCOVERY: "))
    assert (receipt["returncode"], receipt["stdout"], receipt["stderr"]) == (rc, stdout, stderr)
    assert receipt["cwd"] == str(check.REPO)
    assert str(tmp_path / "disk") in receipt["command"]


def test_profile_query_refusal_caller_cleans_clone_without_launch(monkeypatch, tmp_path, capsys):
    original_query = check.selected_profile
    system, _, work, launched = _fake_boot(monkeypatch, tmp_path)
    monkeypatch.setattr(check, "selected_profile", original_query)
    monkeypatch.delenv("NS_E2E_CENSUS_PROFILE", raising=False)
    monkeypatch.setattr(check, "clone_disk", lambda source, dest: dest.write_bytes(b"private clone"))
    monkeypatch.setattr(check.subprocess, "run", lambda *a, **kw: SimpleNamespace(
        returncode=2, stdout="", stderr="ordinary authority refused: fixture"))
    rc = check.main(["--system", str(system), "--artifacts", str(tmp_path / "ev"),
                     "--native-nvram", "off", "--guest-su-schedule", "as-installed"])
    assert rc == 2 and not launched and not work.exists()
    assert system.read_bytes() == b"guest-disk"
    stderr = capsys.readouterr().err
    assert "ordinary authority refused: fixture" in stderr
    assert "see PROFILE-DISCOVERY diagnostic" in stderr
    assert "not 9.2.2 media" not in stderr


@pytest.mark.parametrize("caller", [False, True])
def test_profile_query_diagnostic_write_refusal_stays_refused_and_cleans(monkeypatch, tmp_path, caller):
    original_query = check.selected_profile
    system, _, work, launched = _fake_boot(monkeypatch, tmp_path)
    monkeypatch.setattr(check, "selected_profile", original_query)
    monkeypatch.delenv("NS_E2E_CENSUS_PROFILE", raising=False)
    monkeypatch.setattr(check, "clone_disk", lambda source, dest: dest.write_bytes(b"private clone"))
    monkeypatch.setattr(check.subprocess, "run", lambda *a, **kw: SimpleNamespace(
        returncode=2, stdout="", stderr="primary query refusal"))

    class RefusingDiagnostic:
        def write(self, text):
            raise OSError("diagnostic sink refused")

    monkeypatch.setattr(check.sys, "stderr", RefusingDiagnostic())
    if caller:
        assert check.main(["--system", str(system), "--artifacts", str(tmp_path / "ev"),
                           "--native-nvram", "off", "--guest-su-schedule", "as-installed"]) == 2
        assert not work.exists()
    else:
        assert check.selected_profile(system) is None
    assert not launched
    assert system.read_bytes() == b"guest-disk"
