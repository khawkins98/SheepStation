"""sse2e/install_patch_receipt.py: fail a passing 9.2.2 install whose #3245 patch did not apply.

Fixtures under fixtures/install_patch_receipt/<name>/ are excerpts of retained runs (case.json
names the source run, relative to the maintainer's /Users/Shared/macemu/dumps): every
[INSTALL-PSN-FIX] line, the [SYSV] line and the first DFA Server / Drive Setup / Apple Software
Restore [APP] line of installer-boot.log (as installer-boot.txt: `*.log` is git-ignored), and the
dry_run/profile lines plus the relevant env= tokens of the slot launch record.
"""
import json
import shutil
from pathlib import Path
from types import SimpleNamespace

import pytest

from sse2e import install_patch_receipt as receipt
from sse2e import install_stall
import run_native_atapi_install as native
import run_siliconsheep_install as installer

FIXTURES = Path(__file__).parent / "fixtures" / "install_patch_receipt"
STALL_FIXTURES = Path(__file__).parent / "fixtures" / "install_stall"
APPLIED = ["applied-env-f1", "applied-default-c1", "applied-lifecycle-l1"]
# The current summary format (page_end_prefix= since #3245's receipts change); the retained
# fixtures keep the earlier format, which must go on parsing.
EXIT_APPLIED = ("[INSTALL-PSN-FIX] summary boundary=exit enabled=1 compile_probes=9 applied=1 "
                "already_patched=0 refused_unfetchable=0 refused_target_state=0 "
                "refused_write_view=0 page_end_prefix=0 status=applied")


def case(name):
    directory = FIXTURES / name
    meta = json.loads((directory / "case.json").read_text())
    launch = directory / "installer-launch.txt"
    return directory, meta, (launch.read_text() if launch.is_file() else None)


def context(name, *, guest="922", outcome=None, environ=None, packaged=True, launch=...):
    _directory, meta, launch_text = case(name)
    env = {} if environ is None else dict(environ)
    if environ is None and meta["runnerArm"] is not None:
        env[receipt.RUNNER_ARM_ENV] = meta["runnerArm"]
    return receipt.build_context(
        guest_release=guest,
        copy_stage_outcome=meta["copyStageOutcome"] if outcome is None else outcome,
        launch_text=launch_text if launch is ... else launch, environ=env,
        packaged=packaged, runner="test")


def boot(name, file="installer-boot.txt"):
    return (FIXTURES / name / file).read_text()


def replace_exit(text, status):
    lines = [l for l in text.splitlines() if "summary boundary=exit" not in l]
    return "\n".join(lines + [EXIT_APPLIED.replace("status=applied", f"status={status}")]) + "\n"


# --- retained runs ----------------------------------------------------------------------------

@pytest.mark.parametrize("name", APPLIED)
def test_retained_patch_on_passes_are_ok(name):
    result = receipt.judge(boot(name), context(name))
    assert result["verdict"] == receipt.OK, result["reasons"]
    assert result["summarySource"] == "exit" and result["status"] == "applied"
    assert result["failing"] is False and receipt.failure(result) is None


def test_default_and_env_policy_sources_are_both_ok():
    assert receipt.judge(boot("applied-default-c1"), context("applied-default-c1"))[
        "policy"] == {"enabled": 1, "source": "default"}
    assert receipt.judge(boot("applied-env-f1"), context("applied-env-f1"))[
        "policy"] == {"enabled": 1, "source": "env"}


def test_retained_explicit_off_arm_is_expected_off():
    result = receipt.judge(boot("disabled-env-n1"), context("disabled-env-n1"))
    assert result["verdict"] == receipt.EXPECTED_OFF, result["reasons"]
    assert result["failing"] is False


def test_off_arm_named_only_in_the_launch_record_is_expected_off():
    # A packaged launch carries the emulator switch in its launch record, runner arm unset.
    result = receipt.judge(boot("disabled-env-n1"), context("disabled-env-n1", environ={}))
    assert result["verdict"] == receipt.EXPECTED_OFF
    assert result["context"]["emulatorEnv"]["NS_NW_INSTALLER_PSN_FIX"] == {
        "value": "0", "source": "launch-record"}


def test_retained_pre_patch_binary_is_missing():
    result = receipt.judge(boot("prepatch-x-94cd98226-rerun"),
                           context("prepatch-x-94cd98226-rerun"))
    assert result["verdict"] == receipt.MISSING and result["enforced"] is True
    assert receipt.failure(result) == (
        "installer patch did not apply (no [INSTALL-PSN-FIX] receipt; the emulator binary "
        "predates the patch); see NewSheep issue #3245 (private development archive)")


def test_pre_patch_fixture_agrees_with_the_stall_fixture_copy():
    # The install_stall pass fixture is the same run's full excerpt; it has no receipt either.
    text = (STALL_FIXTURES / "pass-x-94cd98226-rerun" / "installer-boot.log").read_text()
    assert receipt.judge(text, context("prepatch-x-94cd98226-rerun"))["verdict"] == receipt.MISSING


def test_installed_disk_boot_would_fail_which_is_why_only_the_installer_boot_is_judged():
    # L1's post-restart target boot never runs Mac OS Install: signature-not-seen is legitimate
    # there. Judged as if it were the installer boot it is NOT-APPLIED, so callers pass only
    # the installer boot's log.
    result = receipt.judge(boot("applied-lifecycle-l1", "post-restart-target-boot.txt"),
                           context("applied-lifecycle-l1"))
    assert result["verdict"] == receipt.NOT_APPLIED
    assert result["status"] == "signature-not-seen"


# --- every status ---------------------------------------------------------------------------

@pytest.mark.parametrize("status, verdict", [
    ("applied", receipt.OK), ("already-patched", receipt.OK),
    ("guard-refused", receipt.NOT_APPLIED), ("page-cut", receipt.NOT_APPLIED),
    ("signature-not-seen", receipt.NOT_APPLIED), ("hook-not-reached", receipt.NOT_APPLIED),
    ("disabled", receipt.NOT_APPLIED), ("mystery", receipt.NOT_APPLIED),
])
def test_every_exit_status(status, verdict):
    result = receipt.judge(replace_exit(boot("applied-default-c1"), status),
                           context("applied-default-c1"))
    assert result["verdict"] == verdict, result["reasons"]
    assert result["status"] == status
    if verdict == receipt.NOT_APPLIED:
        assert receipt.failure(result).startswith(
            f"installer patch did not apply (status={status}); see NewSheep issue #3245")


@pytest.mark.parametrize("field", ["", "page_end_prefix=3 "])
def test_page_end_prefix_is_a_count_not_a_status(field):
    # A non-zero page_end_prefix is a hint for a reader, never a verdict: the status decides,
    # with or without the field (logs from binaries before it lack it).
    line = EXIT_APPLIED.replace("page_end_prefix=0 ", field).replace(
        "applied=1 ", "applied=0 ").replace("status=applied", "status=signature-not-seen")
    assert ("page_end_prefix" in line) is bool(field)
    text = "\n".join(l for l in boot("applied-default-c1").splitlines()
                     if "summary boundary=exit" not in l) + "\n" + line + "\n"
    result = receipt.judge(text, context("applied-default-c1"))
    assert result["verdict"] == receipt.NOT_APPLIED
    assert result["status"] == "signature-not-seen" and result["summary"] == line


def test_disabled_by_default_is_named():
    text = replace_exit(boot("applied-default-c1"), "disabled").replace(
        "policy enabled=1 source=default", "policy enabled=0 source=default")
    result = receipt.judge(text, context("applied-default-c1"))
    assert result["verdict"] == receipt.NOT_APPLIED
    assert "disabled by default, unexpectedly" in " ".join(result["reasons"])


def test_disabled_without_an_off_request_fails():
    # N1's receipt, but nothing in the context asked for the stock code.
    result = receipt.judge(boot("disabled-env-n1"),
                           context("disabled-env-n1", environ={}, launch=None))
    assert result["verdict"] == receipt.NOT_APPLIED
    assert "no explicit off arm" in " ".join(result["reasons"])


def test_receipt_lines_without_a_summary_are_not_applied():
    text = "\n".join(l for l in boot("applied-default-c1").splitlines() if "summary" not in l)
    result = receipt.judge(text, context("applied-default-c1"))
    assert result["verdict"] == receipt.NOT_APPLIED and result["status"] is None


# --- summary selection ------------------------------------------------------------------------

def test_ready_summary_is_the_fallback_and_says_so():
    text = "\n".join(l for l in boot("applied-default-c1").splitlines()
                     if "boundary=exit" not in l)
    result = receipt.judge(text, context("applied-default-c1"))
    assert result["summarySource"] == "ready"
    assert result["status"] == "signature-not-seen"
    assert result["verdict"] == receipt.NOT_APPLIED
    joined = " ".join(result["reasons"])
    assert "no exit summary printed" in joined and "before Mac OS Install runs" in joined


def test_ready_summary_reporting_applied_is_ok_with_its_source():
    text = "\n".join(l for l in boot("applied-default-c1").splitlines()
                     if "boundary=exit" not in l)
    text += "\n" + EXIT_APPLIED.replace("boundary=exit", "boundary=ready") + "\n"
    result = receipt.judge(text, context("applied-default-c1"))
    assert result["verdict"] == receipt.OK and result["summarySource"] == "ready"


def test_exit_summary_wins_over_a_later_ready_summary():
    text = boot("applied-default-c1") + EXIT_APPLIED.replace(
        "boundary=exit", "boundary=ready").replace("status=applied", "status=hook-not-reached")
    result = receipt.judge(text, context("applied-default-c1"))
    assert result["summarySource"] == "exit" and result["verdict"] == receipt.OK


# --- scope ------------------------------------------------------------------------------------

@pytest.mark.parametrize("guest", ["921", None])
def test_other_guest_releases_are_not_applicable(guest):
    result = receipt.judge("", context("prepatch-x-94cd98226-rerun", guest=guest))
    assert result["verdict"] == receipt.NOT_APPLICABLE and result["failing"] is False


def test_interpreter_forced_by_the_launch_record_is_not_applicable():
    launch = "profile=x\nenv=NS_USE_JIT=0 NS_TERM_DUMP=1\n"
    result = receipt.judge("[INSTALL-PSN-FIX] summary boundary=exit status=hook-not-reached\n",
                           context("applied-default-c1", launch=launch))
    assert result["verdict"] == receipt.NOT_APPLICABLE
    assert "NS_USE_JIT=0 (launch-record)" in result["reasons"][0]


def test_interpreter_forced_by_an_inherited_runner_env_is_not_applicable_only_unpackaged():
    text = "[INSTALL-PSN-FIX] summary boundary=exit status=hook-not-reached\n"
    env = {"NS_USE_JIT": "0"}
    unpackaged = receipt.judge(text, context("applied-default-c1", environ=env, packaged=False))
    assert unpackaged["verdict"] == receipt.NOT_APPLICABLE
    # The packaged launcher forwards explicit overlays only: the runner's env never reaches it.
    packaged = receipt.judge(text, context("applied-default-c1", environ=env, packaged=True))
    assert packaged["verdict"] == receipt.NOT_APPLIED


def test_launch_record_last_assignment_wins_over_inherited_env():
    launch = "env=NS_USE_JIT=0 NS_USE_JIT=1\n"
    ctx = context("applied-default-c1", launch=launch, environ={"NS_USE_JIT": "0"},
                  packaged=False)
    assert ctx["emulatorEnv"]["NS_USE_JIT"] == {"value": "1", "source": "launch-record"}


def test_copy_stage_that_never_reached_the_launch_helper_is_not_applicable():
    # A failed copy stage before Drive Setup: only the ready summary's signature-not-seen.
    text = "\n".join(l for l in boot("applied-default-c1").splitlines()
                     if "[APP]" not in l and "boundary=exit" not in l
                     and "] applied" not in l)
    result = receipt.judge(text, context("applied-default-c1", outcome="copy-deadline-expired"))
    assert result["verdict"] == receipt.NOT_APPLICABLE
    assert "never reached its launch helper" in result["reasons"][0]


@pytest.mark.parametrize("keep", ["Drive Setup", "Apple Software Restore"])
def test_handoff_seen_in_app_lines_brings_a_failed_copy_into_scope(keep):
    text = "\n".join(l for l in boot("applied-default-c1").splitlines()
                     if "[APP]" not in l or keep in l)
    result = receipt.judge(text, context("applied-default-c1", outcome="copy-deadline-expired"))
    assert result["verdict"] == receipt.OK


def test_no_boot_log_is_not_applicable():
    assert receipt.judge(None, context("applied-default-c1"))["verdict"] == receipt.NOT_APPLICABLE


# --- arms and opt-out -------------------------------------------------------------------------

def test_off_arm_that_ran_applied_is_an_arm_mismatch():
    result = receipt.judge(boot("applied-default-c1"),
                           context("applied-default-c1", environ={"NS_E2E_INSTALL_PSN_FIX": "0"},
                                   packaged=False))
    assert result["verdict"] == receipt.ARM_MISMATCH and result["enforced"] is True
    assert "forwarded only to packaged launches" in " ".join(result["reasons"])
    assert "on an explicit off arm" in receipt.failure(result)


def test_off_arm_without_a_receipt_is_missing():
    result = receipt.judge(boot("prepatch-x-94cd98226-rerun"),
                           context("prepatch-x-94cd98226-rerun",
                                   environ={"NS_E2E_INSTALL_PSN_FIX": "0"}))
    assert result["verdict"] == receipt.MISSING


def test_off_arm_whose_policy_is_not_from_env_is_not_applied():
    text = boot("disabled-env-n1").replace("source=env", "source=default")
    result = receipt.judge(text, context("disabled-env-n1"))
    assert result["verdict"] == receipt.NOT_APPLIED


@pytest.mark.parametrize("value, enforced", [("0", False), ("1", True), ("", True), (None, True)])
def test_opt_out_records_but_never_fails(value, enforced):
    env = {} if value is None else {receipt.OPT_OUT_ENV: value}
    result = receipt.judge(boot("prepatch-x-94cd98226-rerun"),
                           context("prepatch-x-94cd98226-rerun", environ=env))
    assert result["verdict"] == receipt.MISSING and result["failing"] is True
    assert result["enforced"] is enforced
    assert (receipt.failure(result) is None) is (not enforced)
    if not enforced:
        assert f"{receipt.OPT_OUT_ENV}=0" in result["reasons"][-1]


def test_summary_line_names_verdict_and_source():
    result = receipt.judge(boot("applied-default-c1"), context("applied-default-c1"))
    line = receipt.summary(result)
    assert line.startswith("INSTALL-PSN-FIX-RECEIPT: OK status=applied source=exit ")


# --- runner wiring ----------------------------------------------------------------------------

def _native_slot(tmp_path, name, outcome="completed"):
    rundir = tmp_path / "ss-slots" / "slot0" / "runs" / "20261122-000000.1"
    rundir.mkdir(parents=True)
    (rundir / "boot.log").write_text(boot(name))
    _d, _meta, launch = case(name)
    if launch is not None:
        (rundir / "launch").write_text(launch)
    artifacts = tmp_path / "artifacts"
    artifacts.mkdir()
    (artifacts / "installer-copy-stage-result.json").write_text(
        json.dumps({"outcome": outcome}))
    return rundir, artifacts


@pytest.fixture
def native_state(monkeypatch):
    monkeypatch.setattr(native, "INSTALLER_PATCH_CONTEXT", {"guestRelease": "922",
                                                            "packaged": True})
    monkeypatch.setattr(native, "LAST_PATCH_RECEIPT", None)
    monkeypatch.setattr(native, "LAST_COPY_VERDICT", None)
    for key in (receipt.OPT_OUT_ENV, receipt.RUNNER_ARM_ENV, "NS_USE_JIT"):
        monkeypatch.delenv(key, raising=False)


@pytest.mark.parametrize("name, verdict, failure", [
    ("applied-default-c1", receipt.OK, False),
    ("prepatch-x-94cd98226-rerun", receipt.MISSING, True),
])
def test_native_run_evidence_records_the_receipt(tmp_path, native_state, capsys,
                                                 name, verdict, failure):
    rundir, artifacts = _native_slot(tmp_path, name)
    record = native.retain_installer_run_evidence(
        artifacts, rundir / "boot.log", SimpleNamespace(poll=lambda: 0),
        outcome="installer-shutdown-passed", stop_emulator=False)
    assert record["installerPatchReceipt"]["verdict"] == verdict
    on_disk = json.loads((artifacts / native.INSTALLER_RUN_EVIDENCE).read_text())
    assert on_disk["installerPatchReceipt"]["verdict"] == verdict
    assert on_disk["installerPatchReceipt"]["context"]["launchRecord"]["present"] is (
        (rundir / "launch").is_file())
    assert (native.installer_patch_failure() is not None) is failure
    assert f"INSTALL-PSN-FIX-RECEIPT: {verdict}" in capsys.readouterr().err


def test_native_failing_copy_records_the_receipt_and_the_stall_verdict(tmp_path, native_state):
    rundir, artifacts = _native_slot(tmp_path, "disabled-env-n1", "copy-deadline-expired")
    record = native.retain_installer_run_evidence(
        artifacts, rundir / "boot.log", SimpleNamespace(poll=lambda: 3),
        outcome="error-before-installer-shutdown", stop_emulator=False)
    assert record["installerPatchReceipt"]["verdict"] == receipt.EXPECTED_OFF
    assert "copyStageVerdict" in record          # the #3255 verdict is unchanged


def test_native_opt_out_and_unjudged_receipt(tmp_path, native_state, monkeypatch):
    assert native.installer_patch_failure().startswith("installer patch receipt was not judged")
    monkeypatch.setenv(receipt.OPT_OUT_ENV, "0")
    assert native.installer_patch_failure() is None
    rundir, artifacts = _native_slot(tmp_path, "prepatch-x-94cd98226-rerun")
    record = native.retain_installer_run_evidence(
        artifacts, rundir / "boot.log", SimpleNamespace(poll=lambda: 0),
        outcome="installer-shutdown-passed", stop_emulator=False)
    assert record["installerPatchReceipt"]["verdict"] == receipt.MISSING
    assert record["installerPatchReceipt"]["enforced"] is False
    assert native.installer_patch_failure() is None


def test_native_without_an_installer_launch_judges_nothing(tmp_path, native_state, monkeypatch):
    monkeypatch.setattr(native, "INSTALLER_PATCH_CONTEXT", None)
    rundir, artifacts = _native_slot(tmp_path, "applied-default-c1")
    record = native.retain_installer_run_evidence(
        artifacts, rundir / "boot.log", SimpleNamespace(poll=lambda: 0),
        outcome="installer-shutdown-passed", stop_emulator=False)
    assert "installerPatchReceipt" not in record
    assert native.installer_patch_failure() is None


def test_native_main_resets_the_receipt_state(monkeypatch):
    monkeypatch.setattr(native, "INSTALLER_PATCH_CONTEXT", {"guestRelease": "922"})
    monkeypatch.setattr(native, "LAST_PATCH_RECEIPT", {"verdict": receipt.MISSING})
    # The offline calibration branch returns before any launch; main() resets state first.
    with pytest.raises(SystemExit):
        native.main(["--recheck-prestart-calibration", "/nonexistent", "--receipt-sha256", "x"])
    assert native.INSTALLER_PATCH_CONTEXT is None and native.LAST_PATCH_RECEIPT is None


def test_legacy_runner_judges_its_installer_boot(tmp_path, monkeypatch, capsys):
    for key in (receipt.OPT_OUT_ENV, receipt.RUNNER_ARM_ENV, "NS_USE_JIT"):
        monkeypatch.delenv(key, raising=False)
    rundir, _artifacts = _native_slot(tmp_path, "applied-env-f1")
    result = installer.installer_patch_receipt(rundir / "boot.log", "completed")
    assert result["verdict"] == receipt.OK
    assert result["context"]["emulatorEnv"]["NS_NW_INSTALLER_PSN_FIX"]["value"] == "1"
    assert installer.installer_patch_failure(result) is None
    old = tmp_path / "old"
    old.mkdir()
    shutil.copy(FIXTURES / "prepatch-x-94cd98226-rerun" / "installer-boot.txt", old / "boot.log")
    missing = installer.installer_patch_receipt(old / "boot.log", "completed")
    assert missing["verdict"] == receipt.MISSING
    assert installer.installer_patch_failure(missing).startswith(
        "installer patch did not apply (no [INSTALL-PSN-FIX] receipt")
    assert installer.installer_patch_failure({"verdict": None}).startswith(
        "installer patch receipt was not judged")
    monkeypatch.setenv(receipt.OPT_OUT_ENV, "0")
    assert installer.installer_patch_failure({"verdict": None}) is None
    assert "INSTALL-PSN-FIX-RECEIPT: OK" in capsys.readouterr().err


def test_legacy_copy_failure_records_the_receipt(tmp_path, monkeypatch):
    for key in (receipt.OPT_OUT_ENV, receipt.RUNNER_ARM_ENV, "NS_USE_JIT"):
        monkeypatch.delenv(key, raising=False)
    directory = tmp_path / "x"
    shutil.copytree(STALL_FIXTURES / "stall-live-fix-n1-disabled", directory)
    verdict = installer.classify_copy_failure(
        tmp_path / "unused.sheepvm", SimpleNamespace(poll=lambda: 3),
        directory / "installer-boot.log", directory, deadline=float("inf"))
    saved = json.loads((directory / "installer-copy-verdict.json").read_text())
    assert saved["verdict"] == verdict["verdict"]
    # No launch record beside this excerpt and no runner arm: a disabled receipt nobody asked
    # for. Recorded only; the copy failure's own error and exit code are unchanged.
    assert saved["installerPatchReceipt"]["verdict"] == receipt.NOT_APPLIED
