"""sse2e/install_stall.py: the named copy-stage verdict for the #3245 driver-update stall.

Fixtures under fixtures/install_stall/<name>/ are tiny excerpts of retained 9.2.2 packaged
copy-only runs (each names its source run in SOURCE, relative to the maintainer's
/Users/Shared/macemu/dumps): the hand-off [APP] lines, AF0-LIVE lines, the [ATA] exit summary and
[DUMP-DONE] from installer-boot.log, the Start and post-Start installer-step-NN.txt renders, a
slim copy timeline and copy-stage result. status-crops.json holds the driver-update status-crop
digest each post-Start capture had, so no guest pixels are committed and the tests need no assets.
"""
import json
import shutil
from pathlib import Path
from types import SimpleNamespace

import pytest
from PIL import Image

from sse2e import install_stall
import run_native_atapi_install as native
import run_siliconsheep_install as installer

FIXTURES = Path(__file__).parent / "fixtures" / "install_stall"
STALLS = ["stall-clone04", "stall-clone08", "stall-x-c1-94cd98226", "stall-x-a1-d7f457acc",
          "stall-live-fix-n1-disabled"]
TIMEOUTS = ["timeout-driver-event02", "timeout-live-seek-s1", "timeout-r24-observer01"]
PASSES = ["pass-live-seek-z1", "pass-x-94cd98226-rerun"]


def fixture_digest(directory: Path):
    crops = json.loads((directory / "status-crops.json").read_text())
    return lambda png: crops.get(png.stem)


def judge(directory: Path, *, outcome=None, log=None, digest=None):
    stage = json.loads((directory / "installer-copy-stage-result.json").read_text())
    text = (directory / "installer-boot.log").read_text() if log is None else log
    facts = install_stall.collect(directory, text, stage["outcome"] if outcome is None else outcome,
                                  status_digest=digest or fixture_digest(directory))
    return install_stall.classify(facts)


def copy_fixture(tmp_path, name):
    dest = tmp_path / name
    shutil.copytree(FIXTURES / name, dest)
    return dest


@pytest.mark.parametrize("name", STALLS)
def test_retained_stalls_are_named(name):
    result = judge(FIXTURES / name)
    assert result["verdict"] == install_stall.DRIVER_UPDATE_STALL, result["reasons"]
    facts = result["facts"]
    assert facts["ataSectorsWritten"] == 947 and facts["ataSectorsRead"] == 9205
    assert facts["driverUpdateLabel"] is True and result["asrSeen"] is False
    assert result["stallDespiteFix"] is False


def test_stall_reports_dserr_reading_both_ways():
    measured = judge(FIXTURES / "stall-clone04")
    assert measured["facts"]["dsErr"]["status"] == "clean"
    unmeasured = judge(FIXTURES / "stall-x-c1-94cd98226")
    assert unmeasured["facts"]["dsErr"]["status"] == "unmeasured"
    assert any("NS_E2E_INSTALL_UI_AUTH=1" in r for r in unmeasured["reasons"])


@pytest.mark.parametrize("name", TIMEOUTS)
def test_downstream_timeouts_are_copy_timeouts(name):
    result = judge(FIXTURES / name)
    assert result["verdict"] == install_stall.COPY_TIMEOUT, result["reasons"]
    assert result["facts"]["ataSectorsWritten"] >= install_stall.COPY_STARTED_MIN_SECTORS


def test_r24_timeout_without_restore_window_rests_on_the_write_count():
    result = judge(FIXTURES / "timeout-r24-observer01")
    assert result["asrSeen"] is False
    assert any("write count is the hand-off witness" in r for r in result["reasons"])


@pytest.mark.parametrize("name", PASSES)
def test_passes_are_not_classified_and_never_look_like_a_stall(name):
    assert judge(FIXTURES / name)["verdict"] == install_stall.NOT_APPLICABLE
    # Even read as if the deadline had fired, a pass crossed the hand-off.
    forced = judge(FIXTURES / name, outcome=install_stall.DEADLINE_OUTCOME)
    assert forced["verdict"] == install_stall.COPY_TIMEOUT
    assert forced["asrSeen"] is True


def test_signature_with_guest_exit_is_unclassified():
    # Retained probe-stopped stall: every observable matches, but a guest that exited before
    # the deadline may have crashed, and the log cannot tell.
    result = judge(FIXTURES / "exited-early-stop-a1x")
    assert result["facts"]["outcome"] == "guest-exited-before-copy-deadline"
    assert result["verdict"] == install_stall.UNCLASSIFIED
    assert "exited before the deadline" in result["reasons"][-1]


def _stall_log():
    return (FIXTURES / "stall-clone04" / "installer-boot.log").read_text()


@pytest.mark.parametrize("mutate, why", [
    (lambda log: "\n".join(l for l in log.splitlines() if not l.startswith("[ATA] ")),
     "UNPRINTED"),
    (lambda log: "\n".join(l for l in log.splitlines() if not l.startswith("[APP] ")),
     "Apple Software Restore presence"),
    (lambda log: "\n".join(l for l in log.splitlines() if "'Drive Setup'" not in l),
     "Drive Setup"),
    (lambda log: log + "[UI-AUTH] AF0-LIVE t_ms=99 phase=0 from=0000 to=000a\n", "DSErrCode"),
    (lambda log: log.replace("sec_wr=947", "sec_wr=40000"), "between"),
    (lambda log: log + "[APP] frontApp='Apple Software Restore' modal=0 win=0x0 ticks=9\n",
     "contradictory"),
])
def test_missing_or_contradictory_boot_log_evidence_is_unclassified(mutate, why):
    result = judge(FIXTURES / "stall-clone04", log=mutate(_stall_log()))
    assert result["verdict"] == install_stall.UNCLASSIFIED
    assert why in " ".join(result["reasons"])


def test_no_boot_log_is_unclassified():
    directory = FIXTURES / "stall-clone04"
    facts = install_stall.collect(directory, None, install_stall.DEADLINE_OUTCOME,
                                  status_digest=fixture_digest(directory))
    assert install_stall.classify(facts)["verdict"] == install_stall.UNCLASSIFIED


@pytest.mark.parametrize("digest", [lambda png: None, lambda png: "0" * 64])
def test_missing_or_different_label_pixels_are_unclassified(digest):
    result = judge(FIXTURES / "stall-clone04", digest=digest)
    assert result["verdict"] == install_stall.UNCLASSIFIED
    assert "label pin" in " ".join(result["reasons"])


def test_missing_ui_steps_are_unclassified(tmp_path):
    directory = copy_fixture(tmp_path, "stall-clone04")
    for step in directory.glob("installer-step-*.txt"):
        step.unlink()
    (directory / "installer-copy-timeline.json").unlink()
    assert judge(directory)["verdict"] == install_stall.UNCLASSIFIED


def test_deadline_sample_off_the_cancel_sheet_is_unclassified(tmp_path):
    directory = copy_fixture(tmp_path, "stall-clone04")
    timeline = json.loads((directory / "installer-copy-timeline.json").read_text())
    timeline["lastSemanticState"]["state"]["buttons"] = ["OK"]
    (directory / "installer-copy-timeline.json").write_text(json.dumps(timeline))
    result = judge(directory)
    assert result["verdict"] == install_stall.UNCLASSIFIED
    assert result["facts"]["finalUiCancelOnly"] is False


@pytest.mark.parametrize("outcome", ["installer-error-dialog", "runner-error", None])
def test_other_copy_stage_outcomes_are_unclassified(outcome):
    directory = FIXTURES / "stall-clone04"
    facts = install_stall.collect(directory, _stall_log(), outcome,
                                  status_digest=fixture_digest(directory))
    assert install_stall.classify(facts)["verdict"] == install_stall.UNCLASSIFIED


POLICY = "[INSTALL-PSN-FIX] policy enabled=1 source=default"
READY = "[INSTALL-PSN-FIX] summary boundary=ready hits=0 status=hook-not-reached"


@pytest.mark.parametrize("status, applied", [
    ("applied", True), ("already-patched", True), ("guard-refused", False),
    ("page-cut", False), ("signature-not-seen", False), ("disabled", False),
    ("hook-not-reached", False), ("mystery", None),
])
def test_fix_exit_summary_status_decides_applied_and_flags_a_stall_despite_fix(status, applied):
    exit_summary = f"[INSTALL-PSN-FIX] summary boundary=exit hits=1 status={status}"
    log = _stall_log() + "\n".join([POLICY, READY, exit_summary]) + "\n"
    result = judge(FIXTURES / "stall-clone04", log=log)
    assert result["verdict"] == install_stall.DRIVER_UPDATE_STALL
    fix = result["facts"]["fix"]
    assert fix == {"present": True, "summary": exit_summary, "boundary": "exit",
                   "status": status, "reportedApplied": applied}
    assert result["stallDespiteFix"] is (applied is True)
    text = "\n".join(install_stall.explanation(result))
    assert f"fix receipt: {exit_summary}" in text
    assert ("STALL DESPITE FIX" in text) is (applied is True)
    assert ("STALL DESPITE FIX" in install_stall.fail_suffix(result)) is (applied is True)


def test_fix_exit_summary_with_page_end_prefix_parses():
    # The emulator's exact current format (ppc-jit.cpp) including page_end_prefix=, a count
    # that never changes the status.
    exit_summary = ("[INSTALL-PSN-FIX] summary boundary=exit enabled=1 compile_probes=24 "
                    "applied=0 already_patched=0 refused_unfetchable=0 refused_target_state=0 "
                    "refused_write_view=0 page_end_prefix=2 status=signature-not-seen")
    log = _stall_log() + "\n".join([POLICY, READY, exit_summary]) + "\n"
    fix = judge(FIXTURES / "stall-clone04", log=log)["facts"]["fix"]
    assert fix == {"present": True, "summary": exit_summary, "boundary": "exit",
                   "status": "signature-not-seen", "reportedApplied": False}


def test_real_fix_receipts_disabled_arm_is_a_plain_stall():
    # live-fix-r1/N1: fix binary with NS_NW_INSTALLER_PSN_FIX=0; real policy/ready/exit lines.
    result = judge(FIXTURES / "stall-live-fix-n1-disabled")
    fix = result["facts"]["fix"]
    assert result["verdict"] == install_stall.DRIVER_UPDATE_STALL
    assert fix["boundary"] == "exit" and fix["status"] == "disabled"
    assert fix["summary"].startswith("[INSTALL-PSN-FIX] summary boundary=exit enabled=0 ")
    assert fix["reportedApplied"] is False and result["stallDespiteFix"] is False


def test_real_exit_summary_reporting_applied_is_a_stall_despite_fix():
    log = (FIXTURES / "stall-live-fix-n1-disabled" / "installer-boot.log").read_text()
    log = log.replace("boundary=exit enabled=0", "boundary=exit enabled=1").replace(
        "status=disabled\n[DUMP", "status=applied\n[DUMP")
    lines = [l for l in log.splitlines() if "boundary=exit" in l]
    assert lines and lines[-1].endswith("status=applied")
    result = judge(FIXTURES / "stall-live-fix-n1-disabled", log=log)
    assert result["stallDespiteFix"] is True
    assert "STALL DESPITE FIX" in install_stall.fail_suffix(result)


def test_fix_ready_summary_is_used_only_without_an_exit_summary():
    result = judge(FIXTURES / "stall-clone04", log=_stall_log() + POLICY + "\n" + READY + "\n")
    fix = result["facts"]["fix"]
    assert fix["boundary"] == "ready" and fix["status"] == "hook-not-reached"
    assert fix["reportedApplied"] is False and result["stallDespiteFix"] is False


def test_fix_lines_without_a_summary_are_present_but_unparsed():
    line = "[INSTALL-PSN-FIX] applied pc=0eafd3dc frame=1 translated=1 old_bne=1 old_beq=0 new=1"
    result = judge(FIXTURES / "stall-clone04", log=_stall_log() + line + "\n")
    fix = result["facts"]["fix"]
    assert fix["present"] is True and fix["summary"] is None and fix["reportedApplied"] is None


def test_no_fix_receipt_is_reported_absent():
    result = judge(FIXTURES / "stall-clone04")
    assert result["facts"]["fix"]["present"] is False
    assert "fixReceipt=absent" in install_stall.summary(result)


def test_messages_name_the_verdict_issue_and_recovery():
    stall = judge(FIXTURES / "stall-clone04")
    line = install_stall.summary(stall)
    assert line.startswith("INSTALL-COPY-VERDICT: DRIVER-UPDATE-STALL ")
    for fact in ("label=True", "asrSeen=False", "ataSectorsWritten=947", "dsErr=clean"):
        assert fact in line
    text = "\n".join(install_stall.explanation(stall))
    assert install_stall.ISSUE_REF in text and install_stall.RECOVERY_DOC in text
    assert install_stall.fail_suffix(stall) == " [copy verdict: DRIVER-UPDATE-STALL, #3245]"
    timeout = judge(FIXTURES / "timeout-live-seek-s1")
    assert install_stall.fail_suffix(timeout) == " [copy verdict: COPY-TIMEOUT]"
    assert install_stall.ISSUE_REF not in "\n".join(install_stall.explanation(timeout))
    assert install_stall.fail_suffix(None) == ""


def test_label_pin_matches_the_runner_copy_sheet_pin():
    box, digest = native.COPY_SHEET_STATIC_CROPS["status"]
    assert tuple(box) == install_stall.DRIVER_UPDATE_STATUS_BOX
    assert digest == install_stall.DRIVER_UPDATE_STATUS_SHA256


def test_png_status_digest_reads_only_640x480_captures(tmp_path):
    good, small = tmp_path / "a.png", tmp_path / "b.png"
    Image.new("RGB", (640, 480), (255, 255, 255)).save(good)
    Image.new("RGB", (320, 240)).save(small)
    digest = install_stall.png_status_digest(good)
    assert digest is not None and digest != install_stall.DRIVER_UPDATE_STATUS_SHA256
    assert install_stall.png_status_digest(small) is None
    assert install_stall.png_status_digest(tmp_path / "missing.png") is None


# --- runner wiring ---------------------------------------------------------------------------

def _slot_with_fixture(tmp_path, name):
    slot = tmp_path / "ss-slots" / "slot0"
    rundir = slot / "runs" / "20261121-230520.82241"
    rundir.mkdir(parents=True)
    source = FIXTURES / name
    (rundir / "boot.log").write_text((source / "installer-boot.log").read_text())
    (slot / "lease").write_text(f"emu_pid=4242\nrundir={rundir}\n")
    artifacts = tmp_path / "artifacts"
    shutil.copytree(source, artifacts)
    (artifacts / "installer-boot.log").unlink()
    return rundir, artifacts


def test_native_retained_evidence_carries_the_verdict(tmp_path, monkeypatch, capsys):
    rundir, artifacts = _slot_with_fixture(tmp_path, "stall-clone04")
    crops = json.loads((artifacts / "status-crops.json").read_text())
    monkeypatch.setattr(install_stall, "png_status_digest", lambda png: crops.get(png.stem))
    monkeypatch.setattr(native, "LAST_COPY_VERDICT", None)
    proc = SimpleNamespace(poll=lambda: 3)
    record = native.retain_installer_run_evidence(
        artifacts, rundir / "boot.log", proc, outcome="error-before-installer-shutdown",
        stop_emulator=False)
    assert record["copyStageVerdict"]["verdict"] == install_stall.DRIVER_UPDATE_STALL
    on_disk = json.loads((artifacts / native.INSTALLER_RUN_EVIDENCE).read_text())
    assert on_disk["copyStageVerdict"]["verdict"] == install_stall.DRIVER_UPDATE_STALL
    stage = json.loads((artifacts / "installer-copy-stage-result.json").read_text())
    assert stage["outcome"] == "copy-deadline-expired"         # unchanged
    assert stage["verdict"] == install_stall.DRIVER_UPDATE_STALL
    assert native.LAST_COPY_VERDICT["verdict"] == install_stall.DRIVER_UPDATE_STALL
    err = capsys.readouterr().err
    assert "INSTALL-COPY-VERDICT: DRIVER-UPDATE-STALL" in err and "issue #3245" in err


def test_native_completed_copy_is_not_classified(tmp_path, monkeypatch):
    rundir, artifacts = _slot_with_fixture(tmp_path, "pass-live-seek-z1")
    monkeypatch.setattr(native, "LAST_COPY_VERDICT", None)
    record = native.retain_installer_run_evidence(
        artifacts, rundir / "boot.log", SimpleNamespace(poll=lambda: 0),
        outcome="installer-shutdown-passed", stop_emulator=False)
    assert "copyStageVerdict" not in record
    assert native.LAST_COPY_VERDICT is None


def test_legacy_runner_classifies_after_a_guest_exit(tmp_path, capsys):
    directory = copy_fixture(tmp_path, "stall-x-c1-94cd98226")
    boot_log = directory / "installer-boot.log"
    # The guest had already exited before the deadline: nothing is signalled.
    verdict = installer.classify_copy_failure(
        tmp_path / "unused.sheepvm", SimpleNamespace(poll=lambda: 3), boot_log, directory,
        deadline=float("inf"))
    assert verdict["facts"]["outcome"] == "guest-exited-before-copy-deadline"
    assert verdict["verdict"] == install_stall.UNCLASSIFIED
    saved = json.loads((directory / "installer-copy-verdict.json").read_text())
    assert saved["stop"] == {"performed": False}
    assert "INSTALL-COPY-VERDICT: UNCLASSIFIED" in capsys.readouterr().err


def test_legacy_runner_fault_yields_no_verdict(tmp_path, capsys):
    proc = SimpleNamespace(poll=lambda: None)
    # managed_emulator_pid finds no lease in an empty home: no verdict, no new exception.
    assert installer.classify_copy_failure(tmp_path, proc, tmp_path / "boot.log", tmp_path,
                                           deadline=0.0) is None
    assert "installer copy verdict unavailable" in capsys.readouterr().err


def _drive(monkeypatch, labels):
    clock = [100.0]
    proc = SimpleNamespace(returncode=None)
    proc.poll = lambda: proc.returncode
    monkeypatch.setattr(installer.time, "monotonic", lambda: clock[0])
    monkeypatch.setattr(installer.time, "time", lambda: clock[0] + 1000)
    monkeypatch.setattr(installer.time, "sleep", lambda n: clock.__setitem__(0, clock[0] + n))
    remaining = list(labels)

    def sample(*args, **kwargs):
        label = remaining.pop(0)
        if not remaining:
            proc.returncode = 3
        return SimpleNamespace(
            front_window=lambda: SimpleNamespace(title=""),
            buttons={label: SimpleNamespace(rect=SimpleNamespace(center=(20, 30)))},
            modal_active=False, raw={"nonce": label, "ticks": 6000}, render=lambda: label)

    monkeypatch.setattr(installer.uidump, "snapshot", sample)
    monkeypatch.setattr(installer, "visible_buttons", lambda snap: snap.buttons)
    vnc = SimpleNamespace(click_when_converged=lambda *p: None, capture=lambda path: None)
    return proc, vnc


@pytest.mark.parametrize("cancels, hinted", [(70, True), (20, False)])
def test_drive_installer_logs_a_persistent_driver_update_sheet_once(
        monkeypatch, tmp_path, capsys, cancels, hinted):
    proc, vnc = _drive(monkeypatch, ["Start"] + ["Cancel"] * cancels)
    with pytest.raises(installer.siliconsheep.AcceptanceError,
                       match="did not complete within the timeout"):
        installer.drive_installer(vnc, tmp_path, proc, tmp_path)
    out = capsys.readouterr().out
    assert out.count("matches the #3245 driver-update stall so far") == (1 if hinted else 0)
