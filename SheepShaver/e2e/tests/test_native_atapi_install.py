import copy
import json
import os
import select
import shutil
import subprocess
import sys
import time
from pathlib import Path
from types import SimpleNamespace

import pytest
from PIL import Image

import run_native_atapi_install as native

def _native_all_source() -> str:
    from sse2e import install_evidence, install_lifecycle, install_stages
    return "\n".join(
        Path(mod.__file__).read_text()
        for mod in (native, install_evidence, install_lifecycle, install_stages)
    )
import run_siliconsheep_install as installer
from sse2e.uidump import Snapshot
from subprocess_diagnostics import run_with_timeout_diagnostics


def test_921_native_install_spec_pins_source_and_iso_free_target_identity():
    guest = native.guest_release("921")
    assert guest.asset == "iso-921"
    assert guest.iso_sha256 == (
        "279d29d84366c13ea3f3a808f82b306f109d85681d27c60a4c4c0109f87d00d0"
    )
    assert guest.sysv == "0921"
    assert guest.source_volume == "Mac OS 9.2.1"
    assert guest.installer_window == "Install Mac OS 9.2.1"
    assert guest.installer_profile == "newworld-native-atapi-921"
    assert guest.first_boot_assistant is False


def test_922_installer_window_contract_is_unchanged():
    assert native.guest_release("922").installer_window == "Install Macintosh Software"


def test_default_installer_rom_is_unchanged_v0227():
    # #2503: v02.28 is opt-in until a full install on it is run through this runner.
    for release in ("922", "921"):
        profile, prefs = native.installer_launch_config(release, "v02.27")
        assert profile == native.guest_release(release).installer_profile
        assert prefs == native.NATIVE_PREFS
    assert "rom @asset:rom-newworld@" in native.NATIVE_PREFS.read_text()


def test_v0228_installer_rom_is_922_only_and_binds_the_media_rom():
    profile, prefs = native.installer_launch_config("922", "v02.28")
    assert profile == "newworld-native-atapi-922-v0228"
    assert prefs.name == "newworld-native-atapi-922-v0228.prefs"
    assert "rom @asset:rom-newworld-922@" in prefs.read_text()
    with pytest.raises(native.JourneyError, match="only for Mac OS 9.2.2"):
        native.installer_launch_config("921", "v02.28")
    with pytest.raises(native.JourneyError, match="unsupported native installer ROM"):
        native.installer_launch_config("922", "v02.29")


def test_rom_choice_is_refused_for_packaged_runs(monkeypatch):
    monkeypatch.setenv("NS_BOOT_ADMITTED", "shared")
    with pytest.raises(SystemExit):
        native.main(["--packaged", "--rom", "v02.28"])
    with pytest.raises(SystemExit):
        native.main(["--guest-release", "921", "--rom", "v02.28"])


def test_one_rom_choice_reaches_the_installer_and_the_921_target_boot():
    source = Path(native.__file__).read_text()
    assert source.count("prefs=launch_prefs,") == 2
    assert "profile=guest.installer_profile" not in source


def test_installed_922_target_boots_through_the_product_launcher():
    # #2642: the installer profile skips the product hybrid VM policy, so installed 9.2.2
    # disks booted into the #1897 failed-VM state. 9.2.2 must use the shared product command;
    # the 9.2.1 target boot (no product path) keeps the installer profile, which arms the NK
    # window split that heavy-ata-aim-addbus lacks.
    source = _native_all_source()
    assert 'product_target_boot = adapter is None and args.guest_release == "922"' in source
    assert "launch_product_target(" in source
    assert "product_target.product_boot_command(" in source
    assert source.count("profile=installer_profile,") == 2  # installer + 9.2.1 target
    assert 'profile="heavy-ata-aim-addbus"' not in source


def test_direct_slot_install_uses_direct_launch_under_default_shm(tmp_path, monkeypatch):
    iso = tmp_path / "MacOS922.iso"
    iso.write_bytes(b"iso")
    work = tmp_path / "work"
    work.mkdir()
    monkeypatch.delenv("NS_E2E_CONSOLE_TRANSPORT", raising=False)
    monkeypatch.setenv("NS_BOOT_ADMITTED", "shared")
    monkeypatch.setattr(native, "validate_source_iso", lambda *_a, **_k: "sha-iso")
    monkeypatch.setattr(native, "fresh_work_dir", lambda *_a: work)
    monkeypatch.setattr(native, "resolve", lambda *_a, **_k: iso)
    monkeypatch.setattr(native.subprocess, "run", lambda *_a, **_k: None)

    def fail_packaged(*_a, **_k):
        raise AssertionError("direct-slot install must not enter PackagedAcceptance under default shm")

    monkeypatch.setattr(installer.siliconsheep, "PackagedAcceptance", fail_packaged)

    seen = {}

    def fake_launch(*, profile, label, env, expect, timeout, prefs):
        seen["profile"] = profile
        seen["label"] = label
        seen["env"] = dict(env)
        raise RuntimeError("direct-launch-boundary")

    monkeypatch.setattr(native, "launch", fake_launch)
    with pytest.raises(RuntimeError, match="direct-launch-boundary"):
        native.main(["--iso", str(iso), "--native-nvram", "off", "--rom", "v02.27", "--work", str(work)])
    assert seen["profile"] == "newworld-native-atapi-922"
    assert seen["label"] == "e2e-native-atapi-install-922"


def test_product_target_command_is_the_installed_target_checks_command(tmp_path):
    cmd = native.product_target.product_boot_command(
        tmp_path / "t.dsk", "p", "lbl", 300, tmp_path / "ui")
    assert cmd[1:4] == ["boot", "--system", str(tmp_path / "t.dsk")]
    assert "--gui" not in cmd and "NS_UI_AUTH=1" in cmd


def test_product_vm_policy_failure_is_named(monkeypatch, tmp_path):
    good = ("[VM-STATE] policy=hybrid source=NS_M18_GUEST_VM_OFF=1 (#1897, #3451)\n"
            "[VM-STATE] state=hybrid\n[VM-STATE] decision=declined\n")
    vmon = ("[VM-STATE] policy=guest-controlled source=default(scope=exact-v02.28/coherent/256MiB)"
            " (#1897, #3451)\n[VM-STATE] state=guest-controlled\n[XLATE] VM-SHADOW DECLINED x\n")
    forced = "[VM-STATE] state=forced-zero\n"
    modal = SimpleNamespace(awaiting_input=False, title="", text="")
    alert = SimpleNamespace(awaiting_input=True, title="Alert",
                                  text="There is not enough Virtual Memory")
    monkeypatch.setattr(native.uidump_modal_alert, "detect_live", lambda *a, **k: modal)
    native.assert_product_vm_policy(good, tmp_path)
    native.assert_product_vm_policy(vmon, tmp_path)   # #3451 product default
    with pytest.raises(native.JourneyError, match="forced-zero"):
        native.assert_product_vm_policy(forced, tmp_path)
    with pytest.raises(native.JourneyError, match="missing .*policy="):
        native.assert_product_vm_policy("", tmp_path)
    with pytest.raises(native.JourneyError, match="missing .*state=hybrid"):
        native.assert_product_vm_policy(good.split("\n")[0] + "\n", tmp_path)
    monkeypatch.setattr(native.uidump_modal_alert, "detect_live", lambda *a, **k: alert)
    with pytest.raises(native.JourneyError, match="not enough Virtual Memory"):
        native.assert_product_vm_policy(good, tmp_path)


def test_product_boot_skips_only_the_empty_drive_contract():
    native.assert_iso_free_atapi("[BOOT] x", "t", require_summary=True, product_boot=True)
    with pytest.raises(native.JourneyError, match="attached optical"):
        native.assert_iso_free_atapi("[ATAPI] backend: x", "t", require_summary=True,
                                     product_boot=True)
    with pytest.raises(native.JourneyError, match="empty-removable"):
        native.assert_iso_free_atapi("[BOOT] x", "t", require_summary=True)


def test_installer_quit_wait_requires_two_consecutive_finder_owners(monkeypatch, tmp_path):
    def sample(finder):
        return SimpleNamespace(
            menu_bar=SimpleNamespace(menus=[SimpleNamespace(title="Special" if finder else "File")]),
            modal_active=not finder,
            find=lambda **_kwargs: [] if finder else [object()],
            render=lambda: "finder" if finder else "installer",
        )

    # A brief Finder frame between installer-owned snapshots cannot certify Quit.
    samples = iter([sample(True), sample(False), sample(True), sample(True)])
    observed = []
    def next_sample(*_args, **_kwargs):
        value = next(samples)
        observed.append(value)
        return value
    monkeypatch.setattr(installer.uidump, "snapshot", next_sample)
    monkeypatch.setattr(installer.time, "sleep", lambda _seconds: None)
    proc = SimpleNamespace(poll=lambda: None)
    installer.wait_for_installer_quit(tmp_path, proc, timeout=5.0)
    assert len(observed) == 4


def test_921_source_identity_fails_closed(tmp_path):
    wrong = tmp_path / "wrong.iso"
    wrong.write_bytes(b"not the pinned Mac OS 9.2.1 installer")
    with pytest.raises(native.JourneyError, match="identity mismatch"):
        native.validate_source_iso(wrong, native.guest_release("921"))


def test_explicit_work_directory_must_be_fresh(tmp_path):
    work = tmp_path / "journey"
    assert native.fresh_work_dir(work) == work
    with pytest.raises(FileExistsError):
        native.fresh_work_dir(work)


@pytest.mark.skipif(sys.platform != "darwin", reason="uses cp -c (APFS clonefile), macOS-only")
def test_prepared_target_clone_binds_content_and_distinct_inode(tmp_path):
    source, clone = tmp_path / "prepared.dsk", tmp_path / "target.dsk"
    source.write_bytes(b"prepared target" * 1024)
    receipt = native.clone_prepared_target(source, clone)
    assert receipt["sourceSha256"] == receipt["cloneSha256"]
    assert (receipt["sourceDev"], receipt["sourceIno"]) != \
           (receipt["cloneDev"], receipt["cloneIno"])


def test_native_atapi_bootpath_is_derived_from_optical_apm(monkeypatch, tmp_path):
    output = (
        "image: APM disk\n"
        "   5 Apple_Driver_ATAPI 260 56 0x0000037f writable\n"
        "   9 Apple_HFS 968 1309744 0x40000077 writable vol='Mac OS 9.2.1' "
        "LK-boot blessed=17\n")
    monkeypatch.setattr(native.subprocess, "run", lambda *_args, **_kwargs:
                        SimpleNamespace(returncode=0, stdout=output, stderr=""))
    result = native.native_atapi_bootpath(tmp_path / "installer.iso")
    assert result["partition"] == 9
    assert result["path"] == "/pci/mac-io/ata-3/atapi-disk@0:9"


def test_native_atapi_bootpath_rejects_unblessed_hfs(monkeypatch, tmp_path):
    output = "5 Apple_Driver_ATAPI 260 56\n9 Apple_HFS 968 100\n"
    monkeypatch.setattr(native.subprocess, "run", lambda *_args, **_kwargs:
                        SimpleNamespace(returncode=0, stdout=output, stderr=""))
    with pytest.raises(native.JourneyError, match="blessed LK-boot"):
        native.native_atapi_bootpath(tmp_path / "installer.iso")


def test_copy_stage_reports_guest_exit_before_deadline(monkeypatch, tmp_path):
    monkeypatch.setattr(installer, "INSTALLER_COPY_TIMEOUT", 4200.0)
    clock = iter((3287.0,))
    monkeypatch.setattr(native.time, "monotonic", lambda: next(clock))

    def exited(*_args, **kwargs):
        assert kwargs["timeout"] == 4200.0
        kwargs["deadline_observer"](100.0, 4300.0)
        raise installer.siliconsheep.AcceptanceError(
            native.INSTALLER_COPY_DEADLINE_ERROR)

    monkeypatch.setattr(installer, "drive_installer", exited)
    proc = SimpleNamespace(poll=lambda: 70)
    with pytest.raises(native.JourneyError, match="guest exited before copy deadline") as failure:
        native.run_installer_copy_stage(None, tmp_path, proc, tmp_path)

    result = json.loads((tmp_path / "installer-copy-stage-result.json").read_text())
    assert result["outcome"] == "guest-exited-before-copy-deadline"
    assert result["deadlineBasis"] == "host-monotonic-wall"
    assert result["effectiveTimeoutSeconds"] == 4200.0
    assert result["startedMonotonic"] == 100.0
    assert result["deadlineMonotonic"] == 4300.0
    assert result["observedMonotonic"] == 3287.0
    assert result["guestProcessExitCode"] == 70
    assert result["error"] == str(failure.value)
    assert "did not complete within the timeout" not in result["error"]


def test_copy_stage_keeps_completed_copy_when_quit_is_unconfirmed(monkeypatch, tmp_path):
    monkeypatch.setattr(installer, "INSTALLER_COPY_TIMEOUT", 4200.0)
    monkeypatch.setattr(native.time, "monotonic", lambda: 150.0)

    def quit_unconfirmed(*_args, **kwargs):
        kwargs["deadline_observer"](100.0, 4300.0)
        (tmp_path / "installer-copy-phase.json").write_text('{"seconds": 40.0}\n')
        raise installer.siliconsheep.AcceptanceError(
            "installer Quit did not hand control back to Finder: still modal")

    monkeypatch.setattr(installer, "drive_installer", quit_unconfirmed)
    proc = SimpleNamespace(poll=lambda: None)
    with pytest.raises(installer.siliconsheep.AcceptanceError, match="Quit did not"):
        native.run_installer_copy_stage(None, tmp_path, proc, tmp_path)

    result = json.loads((tmp_path / "installer-copy-stage-result.json").read_text())
    assert result["outcome"] == "copy-completed-quit-unconfirmed"
    assert result["copyPhase"]["seconds"] == 40.0
    assert result["guestProcessExitCode"] is None
    assert result["error"] == "installer Quit did not hand control back to Finder: still modal"


def test_copy_stage_names_installer_error_dialog(monkeypatch, tmp_path):
    monkeypatch.setattr(installer, "INSTALLER_COPY_TIMEOUT", 4200.0)
    monkeypatch.setattr(native.time, "monotonic", lambda: 150.0)

    def error_dialog(*_args, **kwargs):
        kwargs["deadline_observer"](100.0, 4300.0)
        raise installer.siliconsheep.AcceptanceError(
            "installer error dialog during copy; screenshot=step-11.png")

    monkeypatch.setattr(installer, "drive_installer", error_dialog)
    proc = SimpleNamespace(poll=lambda: None)
    with pytest.raises(installer.siliconsheep.AcceptanceError,
                       match="installer error dialog"):
        native.run_installer_copy_stage(None, tmp_path, proc, tmp_path)

    result = json.loads((tmp_path / "installer-copy-stage-result.json").read_text())
    assert result["outcome"] == "installer-error-dialog"
    assert result["guestProcessExitCode"] is None
    assert result["error"] == "installer error dialog during copy; screenshot=step-11.png"


def test_copy_stage_records_soft_deadline_before_snapshot_overrun(monkeypatch, tmp_path):
    monkeypatch.setattr(installer, "INSTALLER_COPY_TIMEOUT", 5.0)
    clock = iter((55.4,))
    monkeypatch.setattr(native.time, "monotonic", lambda: next(clock))

    def expired(*_args, **kwargs):
        # The copy driver initialized its deadline at 50; the snapshot can return after it.
        kwargs["deadline_observer"](50.0, 55.0)
        raise installer.siliconsheep.AcceptanceError(native.INSTALLER_COPY_DEADLINE_ERROR)

    monkeypatch.setattr(installer, "drive_installer", expired)
    proc = SimpleNamespace(poll=lambda: None)
    with pytest.raises(native.JourneyError,
                       match="copy deadline expired.*guest still running") as failure:
        native.run_installer_copy_stage(None, tmp_path, proc, tmp_path)

    result = json.loads((tmp_path / "installer-copy-stage-result.json").read_text())
    assert result["outcome"] == "copy-deadline-expired"
    assert result["effectiveTimeoutSeconds"] == 5.0
    assert result["startedMonotonic"] == 50.0
    assert result["deadlineMonotonic"] == 55.0
    assert result["observedMonotonic"] == 55.4
    assert result["elapsedSeconds"] == pytest.approx(5.4)
    assert result["guestProcessExitCode"] is None
    assert result["error"] == str(failure.value)


def test_copy_stage_marks_exit_observed_after_deadline_ambiguous(monkeypatch, tmp_path):
    monkeypatch.setattr(installer, "INSTALLER_COPY_TIMEOUT", 5.0)
    clock = iter((55.1,))
    monkeypatch.setattr(native.time, "monotonic", lambda: next(clock))
    def exited_after_deadline(*_args, **kwargs):
        kwargs["deadline_observer"](50.0, 55.0)
        raise installer.siliconsheep.AcceptanceError(native.INSTALLER_COPY_DEADLINE_ERROR)

    monkeypatch.setattr(installer, "drive_installer", exited_after_deadline)
    proc = SimpleNamespace(poll=lambda: 70)
    with pytest.raises(native.JourneyError,
                       match="exit observed after copy deadline; cause is ambiguous") as failure:
        native.run_installer_copy_stage(None, tmp_path, proc, tmp_path)

    result = json.loads((tmp_path / "installer-copy-stage-result.json").read_text())
    assert result["outcome"] == "guest-exit-observed-after-copy-deadline"
    assert result["error"] == str(failure.value)
    assert result["effectiveTimeoutSeconds"] == 5.0
    assert result["deadlineMonotonic"] == 55.0
    assert result["observedMonotonic"] == 55.1
    assert result["guestProcessExitCode"] == 70


def test_journey_owns_host_exclusive_lease(monkeypatch):
    monkeypatch.setenv("NS_BOOT_ADMITTED", "exclusive")
    monkeypatch.delenv("NS_HOST_EXCLUSIVE_TOKEN", raising=False)
    events = []

    class Lease:
        def __init__(self, **kwargs):
            events.append(("init", kwargs))

        def __enter__(self):
            events.append(("enter", None))

        def __exit__(self, *_args):
            events.append(("exit", None))

    monkeypatch.setattr(native.run_newworld, "HostExclusiveLease", Lease)
    monkeypatch.setattr(native, "_main", lambda argv, *_: events.append(("run", argv)) or 17)
    monkeypatch.setattr(native, "cleanup", lambda: events.append(("cleanup", None)))
    monkeypatch.setattr(native.installer, "cleanup_active_launches",
                        lambda: events.append(("package-cleanup", None)))
    monkeypatch.setattr(native.installer.vnc_driver, "shutdown",
                        lambda: events.append(("vnc-cleanup", None)))
    assert native.main(["--copy-phase-only", "--guest-release", "921"]) == 17
    assert [event[0] for event in events] == [
        "init", "enter", "run", "cleanup", "package-cleanup", "vnc-cleanup", "exit",
    ]
    config = events[0][1]
    assert config["idle_seconds"] == 0.0
    assert config["max_other_cpu"] == 100.0
    assert config["record_load_only"] is True
    assert config.get("admit_busy", False) is False  # retain foreign-emulator admission refusal


def test_inherited_host_lease_is_reused(monkeypatch):
    monkeypatch.setenv("NS_BOOT_ADMITTED", "exclusive")
    monkeypatch.setenv("NS_HOST_EXCLUSIVE_TOKEN", "outer-owner")
    monkeypatch.setattr(native.run_newworld, "HostExclusiveLease",
                        lambda **_kwargs: pytest.fail("nested lease attempted"))
    monkeypatch.setattr(native, "_main", lambda *_: 9)
    monkeypatch.setattr(native, "cleanup", lambda: None)
    monkeypatch.setattr(native.installer, "cleanup_active_launches", lambda: None)
    monkeypatch.setattr(native.installer.vnc_driver, "shutdown", lambda: None)
    assert native.main([]) == 9


def test_owned_lease_final_evidence_is_persisted_after_release(monkeypatch, tmp_path):
    monkeypatch.setenv("NS_BOOT_ADMITTED", "exclusive")
    artifacts = tmp_path / "artifacts"
    artifacts.mkdir()

    class Lease:
        evidence = {"acquired_at": "before"}

        def __init__(self, **_kwargs):
            pass

        def __enter__(self):
            return self

        def __exit__(self, *_args):
            self.evidence["released_at"] = "after"

    def run(*_):
        native.LAST_ARTIFACTS = artifacts
        return 0

    monkeypatch.delenv("NS_HOST_EXCLUSIVE_TOKEN", raising=False)
    monkeypatch.setattr(native.run_newworld, "HostExclusiveLease", Lease)
    monkeypatch.setattr(native, "_main", run)
    monkeypatch.setattr(native, "cleanup", lambda: None)
    monkeypatch.setattr(native.installer, "cleanup_active_launches", lambda: None)
    monkeypatch.setattr(native.installer.vnc_driver, "shutdown", lambda: None)
    assert native.main(["--copy-phase-only"]) == 0
    evidence = json.loads((artifacts / "host-exclusive.json").read_text())
    assert evidence["released_at"] == "after"


@pytest.mark.parametrize(("admitted", "token", "args", "reason"), [
    ("shared", None, ["--copy-phase-only"], "mode requires exclusive boot admission"),
    ("1", None, ["--copy-phase-only"], "mode requires exclusive boot admission"),
    (None, "parent-token", [], "machine-wide lease without boot-pool admission"),
    (None, None, [], "requires shared boot admission"),
])
def test_incompatible_install_admission_refuses_before_journey(
        monkeypatch, admitted, token, args, reason):
    for key, value in (("NS_BOOT_ADMITTED", admitted), ("NS_HOST_EXCLUSIVE_TOKEN", token)):
        if value is None:
            monkeypatch.delenv(key, raising=False)
        else:
            monkeypatch.setenv(key, value)
    monkeypatch.setattr(native.run_newworld, "HostExclusiveLease",
                        lambda **_kwargs: pytest.fail("lease attempted before refusal"))
    monkeypatch.setattr(native, "_main", lambda *_: pytest.fail("journey invoked"))
    with pytest.raises(native.JourneyError, match=reason):
        native.main(args)


@pytest.mark.parametrize(("argv", "sample_seconds", "mode"), [
    ([], "0", "shared"),
    (["--packaged"], "0", "shared"),
    (["--existing-library", "/private/lib", "--existing-vm-id", "vm"], "0", "shared"),
    (["--existing-library", "/private/lib", "--existing-vm-id", "vm",
      "--copy-phase-only"], "0", "exclusive"),
    (["--copy-phase-only"], "0", "exclusive"),
    (["--initialize-only"], "0", "exclusive"),
    (["--inspect-installer-start-copy"], "0", "exclusive"),
    ([], "20", "exclusive"),
])
def test_install_admission_mode(monkeypatch, argv, sample_seconds, mode):
    monkeypatch.setenv("NS_E2E_INSTALL_HOST_SAMPLE_SECONDS", sample_seconds)
    assert native.install_admission_mode(native.live_parser().parse_args(argv)) == mode


def private_admission_env(tmp_path):
    env = {key: value for key, value in os.environ.items() if not key.startswith("NS_")}
    flock = str(tmp_path / "boot-flock")
    env.update(
        NS_BOOT_LOCK_ROOT=str(tmp_path / "boot-lock"),
        NS_BOOT_FLOCK_ROOT=flock,
        NS_BOOT_SHARED_ROOT=flock,
        NS_HOST_EXCLUSIVE_ROOT=flock,
        NS_HOST_WAIT="5",
    )
    return env


def test_native_install_cli_takes_shared_admission(tmp_path):
    # A rejected ROM/guest pair reaches semantic validation after admission.
    # No media or emulator is needed.
    result = subprocess.run(
        [sys.executable, native.__file__, "--guest-release", "921", "--rom", "v02.28"],
        cwd=native.HERE, env=private_admission_env(tmp_path), capture_output=True,
        text=True, timeout=20)
    assert result.returncode == 2, result.stderr
    assert "shared slot 0 of 6 acquired (native install journey)" in result.stderr
    assert "ROM v02.28 is offered only for Mac OS 9.2.2" in result.stderr
    assert not list((tmp_path / "boot-flock" / "holders").iterdir())


@pytest.mark.parametrize("pre_admit", [None, "shared", "exclusive"])
def test_install_admission_allows_nested_shared_request(tmp_path, pre_admit):
    # Use the real boot-pool wrapper on private roots. The two child calls
    # exercise the target query and launch without touching guest media.
    env = private_admission_env(tmp_path)
    driver = """
import os
from pathlib import Path
import subprocess
import sys

import run_native_atapi_install as native

def request_shared(wait="1"):
    return subprocess.run([str(native.HOST_LEASE), "shared", "--wait", wait,
                           "--", "true"]).returncode

def fake_journey(argv, parser, args):
    assert argv == ["--guest-release", "922"]
    flock_root = Path(os.environ["NS_BOOT_FLOCK_ROOT"])
    holders = sorted(p for p in (flock_root / "holders").iterdir() if p.name.isdigit())
    assert len(holders) == 1, holders
    owned = holders[0]
    expected_mode = "exclusive" if sys.argv[1] == "exclusive" else "shared"
    before = owned.read_bytes()
    fields = dict(line.split("=", 1) for line in before.decode().splitlines() if "=" in line)
    owner = int(fields["pid"])
    assert owner != os.getpid() and native.run_newworld._pid_is_ancestor(owner)
    assert fields["mode"] == expected_mode
    assert "NS_HOST_EXCLUSIVE_TOKEN" not in os.environ
    for _ in range(2):
        assert request_shared() == 0
        assert owned.read_bytes() == before
    return 0

native._main = fake_journey
sys.exit(native.main(["--guest-release", "922"], cli=True))
"""
    lease_driver = """
import signal
import subprocess
import sys

from sse2e import session

# Host telemetry is unrelated to lock ordering and pmset is macOS-only.
session._thermal_snapshot = lambda: "fixture: no thermal sample"
if sys.argv[1] == "hold":
    signal.signal(signal.SIGTERM, lambda *_args: sys.exit(0))
    with session.HostExclusiveLease(
            idle_seconds=0, max_other_cpu=100, wait_seconds=5, admit_busy=True):
        print("READY", flush=True)
        sys.stdin.read()
    sys.exit(0)

# #3696: a child running ns-host-lease shared under its own parent's
# HostExclusiveLease passes through via $HOSTX_ROOT/lock/owner_pid ancestry.
with session.HostExclusiveLease(
        idle_seconds=0, max_other_cpu=100, wait_seconds=5, admit_busy=True):
    sys.exit(subprocess.run([sys.argv[2], "shared", "--wait", "0", "--", "true"]).returncode)
"""
    command = [sys.executable, "-c", driver, pre_admit or "bare"]
    if pre_admit:
        payload = ["env", "-u", "NS_BOOT_ADMITTED", *command] if pre_admit == "exclusive" else command
        command = [str(native.HOST_LEASE), pre_admit, "--purpose", "parent fixture",
                   "--", *payload]
    else:
        # Negative control: a foreign (non-ancestor) sibling holding HostExclusiveLease
        # must still block shared boot admission (--wait 0 -> rc=3).
        holder = subprocess.Popen(
            [sys.executable, "-c", lease_driver, "hold"],
            cwd=native.HERE, env=env,
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            text=True,
        )
        try:
            ready_fds, _, _ = select.select([holder.stdout], [], [], 60)
            assert ready_fds, "sibling host lease did not become ready within 60s"
            assert holder.stdout.readline() == "READY\n", holder.stderr.read()
            control = run_with_timeout_diagnostics(
                [str(native.HOST_LEASE), "shared", "--wait", "0", "--", "true"],
                cwd=native.HERE, env=env, timeout=60, artifacts=tmp_path,
            )
            assert control.returncode == 3, control.stderr
            assert "waiting for shared lock" in control.stderr
        finally:
            if holder.stdin is not None:
                try:
                    holder.stdin.close()
                except OSError:
                    pass
            try:
                holder.wait(timeout=30)
            except subprocess.TimeoutExpired:
                holder.terminate()
                try:
                    holder.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    holder.kill()
                    holder.wait(timeout=5)
            holder_stderr = (
                holder.stderr.read()
                if holder.stderr is not None and holder.poll() is not None
                else ""
            )
            for stream in (holder.stdout, holder.stderr):
                if stream is not None:
                    try:
                        stream.close()
                    except OSError:
                        pass
        assert holder.returncode == 0, holder_stderr
        assert not list((tmp_path / "boot-flock" / "holders").glob("*"))

        # Positive #3696 integration check: a descendant under its own parent's
        # HostExclusiveLease passes through without self-deadlocking.
        descendant = subprocess.run(
            [sys.executable, "-c", lease_driver, "descendant", str(native.HOST_LEASE)],
            cwd=native.HERE, env=env, capture_output=True, text=True, timeout=60,
        )
        assert descendant.returncode == 0, descendant.stderr
        assert (
            "already admitted exclusive by a parent; running shared command directly"
            in descendant.stderr
        )
        assert not list((tmp_path / "boot-flock" / "holders").glob("*"))
    result = subprocess.run(command, cwd=native.HERE, env=env, capture_output=True,
                            text=True, timeout=60)
    assert result.returncode == 0, result.stderr
    assert result.stderr.count("command directly") == (3 if pre_admit == "exclusive" else 2)
    assert not (tmp_path / "boot-lock").exists()
    assert not list((tmp_path / "boot-flock" / "holders").glob("*"))


def test_functional_lease_admits_high_unrelated_cpu_without_quiet_wait(monkeypatch,
                                                                      tmp_path, virtual_time):
    from sse2e import session

    clock = virtual_time(session)
    lease = native.run_newworld.HostExclusiveLease(
        idle_seconds=0.0, max_other_cpu=100.0, wait_seconds=1.0, root=tmp_path,
        record_load_only=True)
    lease.lock.mkdir(parents=True)
    monkeypatch.setattr(native.run_newworld, "_host_processes",
                        lambda: {999: {"pid": 999, "args": "unrelated-build"}})
    monkeypatch.setattr(native.run_newworld, "_interval_process_cpu",
                        lambda *_args: {999: 1200.0})
    monkeypatch.setattr(native.run_newworld, "_top_other_consumers", lambda *_args: [])
    monkeypatch.setattr(native.run_newworld, "_is_descendant", lambda *_args: False)
    monkeypatch.setattr(lease, "_foreign_emulators", lambda _processes: [])
    lease._wait_for_idle(1.0)
    assert clock.sleeps == [1.0]
    assert lease.evidence["admitted_other_cpu_percent"] == 1200.0
    assert lease.evidence["load_policy"] == "record-only"
    assert lease.evidence["max_other_cpu_percent"] is None


def test_functional_admission_still_drains_foreign_guest_at_bounded_cadence(
        monkeypatch, tmp_path):
    clock = {"now": 0.0}
    sleeps = []
    def sleep(seconds):
        sleeps.append(seconds)
        clock["now"] += seconds
    monkeypatch.setattr(native.run_newworld.time, "monotonic", lambda: clock["now"])
    monkeypatch.setattr(native.run_newworld.time, "sleep", sleep)
    processes = {999: {"pid": 999, "ppid": 1, "cpu_seconds": 0.0,
                       "command": "/other/SheepShaver"}}
    monkeypatch.setattr(native.run_newworld, "_host_processes", lambda: processes)
    monkeypatch.setattr(native.run_newworld, "_interval_process_cpu", lambda *_: {999: 0.0})
    monkeypatch.setattr(native.run_newworld, "_top_other_consumers", lambda *_: [])
    monkeypatch.setattr(native.run_newworld, "_is_descendant", lambda *_: False)
    lease = native.run_newworld.HostExclusiveLease(
        idle_seconds=0, max_other_cpu=100, wait_seconds=2, root=tmp_path,
        record_load_only=True)
    lease.lock.mkdir(parents=True)
    with pytest.raises(TimeoutError, match="no foreign emulator"):
        lease._wait_for_idle(2.0)
    assert sleeps == [1.0, 1.0]
    assert "admitted_at" not in lease.evidence
    assert all(sample["foreign_emulator_pids"] == [999]
               for sample in lease.evidence["admission_samples"])


def _fake_hfs_endpoint(inventory):
    reader = SimpleNamespace(close=lambda: None)
    return {
        "catalogInventory": inventory, "_reader": reader,
        "cleanUnmounted": True,
        "unmountedBitSet": True, "bootVolumeInconsistent": False,
        "cleanUnmountReasons": ["unmounted-bit-set"],
        "identity": {"sha256": "a" * 64, "size": 4096},
        "layout": {"p6Blessed": True}, "volume": {"fileCount": 1},
        "volumeHeaders": {"primary": "p", "alternate": "a"},
        "wrapperHeaders": None, "catalogState": "c", "allocationState": "d",
    }


def test_memory_prerequisite_requires_exact_stopped_catalog_path(monkeypatch, tmp_path):
    fake = SimpleNamespace(produce_raw_endpoint=lambda _path: _fake_hfs_endpoint([]))
    monkeypatch.setitem(sys.modules, "ns_hfs_vm_off_delta", fake)
    _target, result = native.stopped_target_evidence(tmp_path / "target.dsk")
    assert result["status"] == "INCONCLUSIVE"
    assert result["matches"] == 0


def test_memory_prerequisite_passes_only_exact_catalog_file(monkeypatch, tmp_path):
    memory = {
        "type": "file", "path": "/System Folder/Control Panels/Memory",
        "cnid": 42, "parentCNID": 41, "dataFork": {"size": 0},
        "resourceFork": {"size": 1024, "extentCoverage": "full"},
    }
    fake = SimpleNamespace(produce_raw_endpoint=lambda _path: _fake_hfs_endpoint([memory]))
    monkeypatch.setitem(sys.modules, "ns_hfs_vm_off_delta", fake)
    target, result = native.stopped_target_evidence(tmp_path / "target.dsk")
    assert result["status"] == "PASS"
    assert result["cnid"] == 42
    assert target["contentIdentity"]["sha256"] == "a" * 64
    assert target["cleanUnmountStatus"]["status"] == "PASS"
    assert target["filesystemConsistency"]["status"] == "INCONCLUSIVE"


def test_memory_prerequisite_is_inconclusive_when_primary_header_is_dirty(
        monkeypatch, tmp_path):
    memory = {
        "type": "file", "path": "/System Folder/Control Panels/Memory",
        "cnid": 42, "parentCNID": 41, "dataFork": {"size": 0},
        "resourceFork": {"size": 1024, "extentCoverage": "full"},
    }
    endpoint = _fake_hfs_endpoint([memory])
    endpoint["cleanUnmounted"] = False
    endpoint["unmountedBitSet"] = False
    endpoint["cleanUnmountReasons"] = ["unmounted-bit-clear"]
    fake = SimpleNamespace(produce_raw_endpoint=lambda _path: endpoint)
    monkeypatch.setitem(sys.modules, "ns_hfs_vm_off_delta", fake)
    target, result = native.stopped_target_evidence(tmp_path / "target.dsk")
    assert result["status"] == "INCONCLUSIVE"
    assert result["cleanUnmounted"] is False
    assert target["cleanUnmounted"] is False
    assert target["cleanUnmountStatus"]["status"] == "INCONCLUSIVE"
    assert target["filesystemConsistency"]["status"] == "INCONCLUSIVE"


def test_stopped_lifecycle_verdict_requires_clean_primary_header():
    assert native.stopped_lifecycle_verdict("921", "PASS", True) == "PASS"
    assert native.stopped_lifecycle_verdict("922", "INCONCLUSIVE", True) == "PASS"
    assert native.stopped_lifecycle_verdict("921", "PASS", False) == "INCONCLUSIVE"
    assert native.stopped_lifecycle_verdict("922", "PASS", False) == "INCONCLUSIVE"
    assert native.stopped_lifecycle_verdict("921", "INCONCLUSIVE", True) == "INCONCLUSIVE"


@pytest.mark.parametrize("resource", [
    {"size": 0, "extentCoverage": "full"},
    {"size": 1024, "extentCoverage": "partial"},
])
def test_memory_prerequisite_rejects_unusable_resource_fork(monkeypatch, tmp_path,
                                                            resource):
    memory = {
        "type": "file", "path": "/System Folder/Control Panels/Memory",
        "cnid": 42, "parentCNID": 41, "dataFork": {"size": 0},
        "resourceFork": resource,
    }
    fake = SimpleNamespace(produce_raw_endpoint=lambda _path: _fake_hfs_endpoint([memory]))
    monkeypatch.setitem(sys.modules, "ns_hfs_vm_off_delta", fake)
    _target, result = native.stopped_target_evidence(tmp_path / "target.dsk")
    assert result["status"] == "INCONCLUSIVE"


def test_stopped_shutdown_requires_positive_powerdown_and_dump(tmp_path):
    log = tmp_path / "boot.log"
    log.write_text("[CUDA] authentic guest POWERDOWN acknowledged\n")
    proc = SimpleNamespace(poll=lambda: 0)
    with pytest.raises(native.JourneyError, match="DUMP-DONE"):
        native.authenticate_stopped_shutdown(proc, log, "target")


def test_packaged_stopped_shutdown_accepts_normal_powerdown_without_dump(tmp_path):
    log = tmp_path / "boot.log"
    log.write_text(
        "[ATAPI] empty removable drive at device 1\n"
        "[CUDA] authentic guest POWERDOWN acknowledged\n"
        "[ATAPI-SHARED] reads=0 present=0 blocks_read=0 read10=0 read12=0\n")
    assert native.authenticate_stopped_shutdown(
        SimpleNamespace(poll=lambda: 0), log, "packaged target", require_dump=False
    ) == {"present": 0, "blocks_read": 0, "berr": 0}


@pytest.mark.parametrize("exit_code, message", [
    (None, "still running"), (3, "process exited 3"), (-15, "process exited -15"),
])
def test_packaged_stopped_shutdown_rejects_live_or_failed_process(
        tmp_path, exit_code, message):
    log = tmp_path / "boot.log"
    log.write_text("[CUDA] authentic guest POWERDOWN acknowledged\n")
    with pytest.raises(native.JourneyError, match=message):
        native.authenticate_stopped_shutdown(
            SimpleNamespace(poll=lambda: exit_code), log, "target", require_dump=False)


@pytest.mark.parametrize("text, message", [
    ("[DUMP-DONE] atexit dumps complete\n", "POWERDOWN"),
    ("[CUDA] authentic guest POWERDOWN acknowledged\n", "empty-removable-drive"),
    ("[CUDA] authentic guest POWERDOWN acknowledged\n"
     "[ATAPI] empty removable drive at device 1\n", "final ATAPI summary"),
    ("[CUDA] authentic guest POWERDOWN acknowledged\n"
     "[ATAPI] empty removable drive at device 1\n"
     "[ATAPI-SHARED] reads=0 present=1 blocks_read=0 read10=0 read12=0\n", "present=0"),
])
def test_packaged_stopped_shutdown_keeps_guest_and_optical_checks(tmp_path, text, message):
    log = tmp_path / "boot.log"
    log.write_text(text)
    with pytest.raises(native.JourneyError, match=message):
        native.authenticate_stopped_shutdown(
            SimpleNamespace(poll=lambda: 0), log, "target", require_dump=False)


def test_installer_shutdown_records_positive_optical_receipt(tmp_path):
    log = tmp_path / "boot.log"
    log.write_text(
        "[CUDA] authentic guest POWERDOWN acknowledged\n"
        "[ATAPI-SHARED] reads=10 writes=2 packet=4 identify=1 bad_cdb=0 "
        "last_bad_opcode=0x00 berr=0 tur=1 inquiry=1 req_sense=0 read_cap=1 "
        "read10=3 read12=0 mode_sense=0 start_stop=0/last00 guest_eject=0 "
        "prevent_allow=0/locked0 read_toc=0 blocks_read=27 write10=0 "
        "blocks_written=0 present=1 status=0x50 sense=0/00/00 irq=0 "
        "pending=0 raises=1 lowers=1\n"
        "[DUMP-DONE] atexit dumps complete\n"
    )
    facts = native.authenticate_stopped_shutdown(
        SimpleNamespace(poll=lambda: 0), log, "installer", iso_free=False)
    assert facts == {
        "packet": 4, "read10": 3, "read12": 0,
        "blocks_read": 27, "present": 1, "berr": 0,
    }


def test_installer_shutdown_rejects_present_media_without_reads(tmp_path):
    log = tmp_path / "boot.log"
    log.write_text(
        "[CUDA] authentic guest POWERDOWN acknowledged\n"
        "[ATAPI-SHARED] reads=0 packet=0 read10=0 read12=0 blocks_read=0 "
        "present=1 berr=0\n[DUMP-DONE] atexit dumps complete\n")
    with pytest.raises(native.JourneyError, match="positive error-free"):
        native.authenticate_stopped_shutdown(
            SimpleNamespace(poll=lambda: 0), log, "installer", iso_free=False)


def test_initial_inspection_does_not_claim_opaque_drive_selection():
    source = Path(native.__file__).read_text()
    assert '"selectionInputs": ["Down", "Down"]' in source
    assert '"separateTargetAttached": True' in source
    assert '"verdict": "INCONCLUSIVE"' in source
    assert "initialLayoutSelected" not in source


def _drive_setup_calibration_snapshot(*, actionable):
    bounds = SimpleNamespace(left=162, top=82, right=477, bottom=310)
    button = SimpleNamespace(type="button", text="Initialize…", actionable=actionable)
    window = SimpleNamespace(content_bounds=bounds, items=[button])
    return SimpleNamespace(
        raw={"screen": {"width": 640, "height": 480}},
        front_window=lambda: window,
    )


def test_921_drive_selection_requires_row_pixels_explanation_and_live_button(tmp_path):
    before = Image.new("RGB", (640, 480), "white")
    after = before.copy()
    for x in range(175, 451):
        for y in range(148, 159):
            after.putpixel((x, y), (0, 0, 0))
    for x in range(190, 300):
        for y in range(225, 230):
            after.putpixel((x, y), (0, 0, 0))
    before_path, after_path = tmp_path / "before.png", tmp_path / "after.png"
    before.save(before_path)
    after.save(after_path)
    result = native.authenticate_921_drive_selection(
        before_path, after_path,
        _drive_setup_calibration_snapshot(actionable=False),
        _drive_setup_calibration_snapshot(actionable=True),
        require_calibrated_digest=False)
    assert result["verdict"] == "PASS"
    assert result["afterDarkFraction"] == 1.0


def test_921_drive_selection_fails_without_live_initialize(tmp_path):
    image = Image.new("RGB", (640, 480), "white")
    before_path, after_path = tmp_path / "before.png", tmp_path / "after.png"
    image.save(before_path)
    image.save(after_path)
    with pytest.raises(native.JourneyError, match="actionable Initialize"):
        native.authenticate_921_drive_selection(
            before_path, after_path,
            _drive_setup_calibration_snapshot(actionable=False),
            _drive_setup_calibration_snapshot(actionable=False))


def test_921_reversible_up_selects_source_and_disables_initialize(tmp_path):
    image = Image.new("RGB", (640, 480), "white")
    for x in range(175, 451):
        for y in range(137, 148):
            image.putpixel((x, y), (0, 0, 0))
    path = tmp_path / "source.png"
    image.save(path)
    result = native.authenticate_921_source_control(
        path, _drive_setup_calibration_snapshot(actionable=False))
    assert result["verdict"] == "PASS"
    assert result["sourceDarkFraction"] == 1.0


def test_921_reversible_up_rejects_actionable_initialize(tmp_path):
    path = tmp_path / "source.png"
    Image.new("RGB", (640, 480), "white").save(path)
    with pytest.raises(native.JourneyInconclusive, match="disable Initialize"):
        native.authenticate_921_source_control(
            path, _drive_setup_calibration_snapshot(actionable=True))


def test_initialize_only_stops_before_installer_navigation():
    source = Path(native.__file__).read_text()
    initialize_branch = source.index("if args.initialize_only:",
                                     source.index("initialized_layout ="))
    return_at = source.index("return 0", initialize_branch)
    navigation = source.index("Getting back to the installer CD", initialize_branch)
    assert return_at < navigation
    assert '"scope": "drive-setup-initialize-only"' in source[initialize_branch:return_at]


def test_initialize_only_never_uses_coordinate_repress_after_first_click():
    source = Path(native.__file__).read_text()
    first_click = source.index("raw_press(vnc)")
    confirmation = source.index(
        'uidump.click_item(vnc, init_prompt, init_dialog, text="Initialize"', first_click)
    convergence = source[first_click:confirmation]
    assert 'front.title == "Drive Setup" and not args.initialize_only' in convergence
    assert convergence.count("raw_press(vnc)") == 2  # initial + 922-only retry site
    assert "initialize-only click did not publish an authenticated confirmation" in source
    assert "initialize-only confirmation produced no stable target layout" in source


def test_inspect_installer_stops_before_drive_setup_or_installer_actions():
    source = Path(native.__file__).read_text()
    branch = source.index("if installer_inspection:",
                          source.index('"installer-volume-ui.txt"'))
    utilities = source.index('finder_open_and_wait(vnc, ui, proc, "Utilities")', branch)
    copy_stage = source.index("run_installer_copy_stage(", branch)
    bounded = source[branch:utilities]
    assert "return 0" in bounded and utilities < copy_stage
    assert '"destinationVerdict": "INCONCLUSIVE"' in bounded
    assert '"guestChanged": guest_changed' in bounded
    assert '"semanticLayoutPreserved": True' in bounded
    assert 'final_layout["apm"][1:] != prepared_layout["apm"][1:]' in bounded
    assert '"unchanged": True, "stoppedLayout"' not in bounded
    assert '"sourceUnchanged": source_unchanged' in bounded
    assert '"rawUidump": str(artifacts / "installer-first-ui.json")' in bounded
    assert 'button_state != [("Go Back", False), ("Continue", True)]' in bounded


def test_inspect_installer_requires_caller_supplied_receipt_hash():
    source = Path(native.__file__).read_text()
    assert 'parser.add_argument("--prepared-target-sha256"' in source
    assert 'r"[0-9a-f]{64}"' in source
    assert 'prepared_clone["sourceSha256"] != args.prepared_target_sha256' in source
    assert 'prepared_post["ino"] == prepared_clone["sourceIno"]' in source


def test_destination_inspection_advances_exactly_once_and_then_stops():
    source = Path(native.__file__).read_text()
    branch = source.index("if args.inspect_installer_destination or no_target_control or select_sequence:",
                          source.index("button_state !="))
    stop_at = source.index("if after_agree and verified_decision:", branch)
    bounded = source[branch:stop_at]
    select_branch = bounded.index("if select_sequence:")
    assert bounded[:select_branch].count('text="Continue"') == 1
    assert "structurallyDifferentFromWelcome" in bounded
    assert '"actionsAfterCapture": []' in bounded
    assert bounded.count('text="Select"') == 1
    assert bounded.index('text="Select"') > bounded.index("if select_sequence:")
    assert 'text="Agree"' not in bounded
    assert 'text="Start"' not in bounded
    assert '"installer-next-ui.json"' in bounded
    assert "candidate.modal_active" in bounded
    assert '"installer-next-abnormal-ui.json"' in bounded
    assert '"installer-next-abnormal.png"' in bounded
    assert 'continues = [item for item in front.items' in bounded
    assert 'item.live_state == "live"' in bounded
    assert 'token in item.text.casefold()' in bounded
    assert '("install", "start", "update", "erase"' in bounded
    assert 'nonce != stable[-1][0] and ticks > stable[-1][1]' in bounded
    assert '"consecutiveIdenticalSignatures": True' in bounded


def test_no_target_destination_control_creates_and_attaches_no_ata_media():
    source = Path(native.__file__).read_text()
    assert "target = None if no_target_control else work / \"target.dsk\"" in source
    assert 'if target is not None:\n        base_env["NS_M18_ATA_SLAVE_IMAGE"]' in source
    assert 'base_env["NS_M18_ATA_SLAVE_IMAGE"] = ""' in source
    stopped = source.index('"9.2.1 installer inspection"')
    control = source[source.index("if no_target_control:", stopped):
                     source.index("clone_post =", stopped)]
    assert '"attached": False, "created": False' in control
    assert '"selectActionsPerformed": 0' in control
    assert '"untitledCandidates": untitled' in control
    assert '"selectControls": selects' in control
    assert 'text="Select"' not in control
    assert 'line.startswith("[ATA] slave backend:")' in control
    assert '"slaveBackendMarkers": slave_markers' in control
    assert '"verdict": control_verdict' in control
    assert 'return 0 if control_verdict == "PASS" else 4' in control
    assert '"untitledAbsenceIsPixelProof": False' in control


def test_after_select_control_receipt_must_be_authentic(tmp_path):
    path = tmp_path / "control.json"
    path.write_text(json.dumps({
        "verdict": "PASS", "scope": "installer-destination-no-target-control",
        "guestRelease": "921",
        "source": {"sha256": native.guest_release("921").iso_sha256,
                   "unchanged": True},
        "bootSelection": {"path": "/pci/mac-io/ata-3/atapi-disk@0:9"},
        "secondaryAtaTarget": {"absenceVerdict": "PASS", "slaveBackendMarkers": []},
        "destinationControl": {"selectActionsPerformed": 0,
                               "selectControls": [{"actionable": False}]},
    }))
    assert native.validate_no_target_control_receipt(
        path, native.guest_release("921"))["verdict"] == "PASS"


def test_after_select_is_single_action_and_hash_bound_to_calibration():
    source = Path(native.__file__).read_text()
    branch = source.index("if select_sequence:", source.index("next_state ="))
    stop_at = source.index("stop(proc, boot_log=boot_log)", branch)
    bounded = source[branch:stop_at]
    assert bounded.count('text="Select"') == 1
    assert "1d31a372e327b2f18bc00bfb25ec3bcb53dd1d33e03a617c730575b702131936" in bounded
    assert "3e702a1a4413c36a014bc75aeb6d019f00e48f915918aa112506ce8ef394cb04" in bounded
    assert '"popupValue": 1' in bounded
    assert '"actionsAfterCapture": []' in bounded
    assert "974e1c4104b6a7bd1f2ebe2b44fc2fcb3566d59a65e3107e8c29f9bde18ce7e8" in source
    assert "ccef9dcb85379aca6b8b788b4aac14cdd6433d9e5159402328c0451738d3ef54" in source
    assert 'args.no_target_control_receipt_sha256' in source
    assert 'args.no_target_control_png_sha256' in source
    assert '"firstStableRawUidump"' in bounded
    assert '"post-Select lacks live actionable Go Back"' in bounded


def test_after_info_receipt_must_authenticate_quiescent_after_select(tmp_path):
    path = tmp_path / "after-select.json"
    path.write_text(json.dumps({
        "verdict": "PASS", "scope": "installer-after-select-inspection",
        "guestRelease": "921",
        "source": {"sha256": native.guest_release("921").iso_sha256,
                   "unchanged": True},
        "installerNextState": {"afterSelect": {
            "consecutiveIdenticalSignatures": True,
            "modal": False,
            "installerMenuIdentity": True,
            "actionsAfterCapture": [],
        }},
    }))
    assert native.validate_after_select_receipt(
        path, native.guest_release("921"))["verdict"] == "PASS"


def test_after_info_is_one_typed_continue_then_observation_only():
    source = _native_all_source()
    branch = source.index("if info_sequence:", source.index("if select_sequence:"))
    stop_at = source.index("if decision_sequence:", branch)
    bounded = source[branch:stop_at]
    assert bounded.count('text="Continue"') == 1
    assert 'text="Agree"' not in bounded
    assert bounded.count('text="Select"') == 0
    assert '"Save...", True, "live"' in bounded
    assert '"Print...", False, "live"' in bounded
    assert '"Go Back", True, "live"' in bounded
    assert "f839227acaf2831b6b1b36a1350d7ebdc754bb5b0b7be5350f85549f65e9e18b" in bounded
    assert "a81e83e17fa7c99146d072e614224d19b86b9d222741ebd8b7dbcf62d88d837d" in bounded
    assert 'f"installer-after-info-stable-{ordinal}-ui.json"' in bounded
    assert '"actionsAfterCapture": []' in bounded
    assert "classify_post_info_sample" in bounded
    assert '("install", "start", "update", "erase", "initialize",' in source
    assert '"agree"' in source


def test_after_info_binds_caller_supplied_after_select_artifacts():
    source = Path(native.__file__).read_text()
    assert 'parser.add_argument("--after-select-receipt"' in source
    assert 'parser.add_argument("--after-select-receipt-sha256")' in source
    assert 'parser.add_argument("--after-select-png"' in source
    assert 'parser.add_argument("--after-select-png-sha256")' in source
    assert "after-Select admission artifact differs from caller SHA-256" in source
    assert "after-Select admission artifact changed during treatment" in source
    assert '"scope": ("installer-after-info-inspection" if after_info else' in source


def test_after_info_transition_requires_structure_or_pixel_change_and_two_agree():
    source = Path(native.__file__).read_text()
    branch = source[source.index("if info_sequence:", source.index("if select_sequence:")):
                    source.index("stop(proc, boot_log=boot_log)", source.index("if info_sequence:"))]
    assert "changed = sample_crops != banked_info_crops" in branch
    assert "signature != info_signature or" not in branch
    assert "advance_post_info_convergence" in branch
    assert '"postSignaturesAgree"' in branch
    assert '"postCropHashesAgree"' in branch
    assert '"postCropDiffersFromImportantInformation"' in branch


def test_post_info_transient_resets_convergence_without_false_acceptance():
    state = {"stable": [], "previous": None, "transients": []}
    step = native.advance_post_info_convergence
    assert not step(state, classification="good", nonce="g1", ticks=10,
                    signature=("page", "pixels"), elapsed=0.1,
                    transient_metadata=None)
    assert not step(state, classification="transient", nonce="f", ticks=11,
                    signature=("finder", "pixels"), elapsed=0.2,
                    transient_metadata={"ordinal": 1, "nonce": "f", "ticks": 11,
                                        "cropHashes": {"page": "x"}})
    assert not step(state, classification="good", nonce="g2", ticks=12,
                    signature=("page", "pixels"), elapsed=0.3,
                    transient_metadata=None)
    assert len(state["stable"]) == 1  # good1 was invalidated by the switch
    assert step(state, classification="good", nonce="g3", ticks=13,
                signature=("page", "pixels"), elapsed=0.4,
                transient_metadata=None)
    assert state["transients"][0]["cropHashes"] == {"page": "x"}


def test_post_info_transient_caps_and_fatal_samples_fail_closed():
    step = native.advance_post_info_convergence
    for classification in ("fatal",):
        with pytest.raises(native.JourneyInconclusive):
            step({"stable": [], "previous": None, "transients": []},
                 classification=classification, nonce="x", ticks=1,
                 signature="x", elapsed=0.1, transient_metadata={})
    state = {"stable": [], "previous": None, "transients": [{}, {}]}
    with pytest.raises(native.JourneyInconclusive, match="bounded allowance"):
        step(state, classification="transient", nonce="x", ticks=1,
             signature="x", elapsed=0.2, transient_metadata={})
    with pytest.raises(native.JourneyInconclusive, match="bounded allowance"):
        step({"stable": [], "previous": None, "transients": []},
             classification="transient", nonce="x", ticks=1,
             signature="x", elapsed=3.1, transient_metadata={})


def test_post_info_classifier_whitelists_only_banked_finder_tuple():
    raw = {
        "backend": "A", "nonce": "finder", "ticks": 1231,
        "modalActive": False, "frontWindowIndex": 0,
        "screen": {"width": 640, "height": 480, "depth": 32},
        "menuBar": {"height": 20, "menus": [
            {"id": 256, "role": "apple", "title": "\uf8ff", "items": [
                {"index": 1, "enabled": True, "text": "About This Computer"}]},
            *[{"id": 257 + index, "title": title, "items": []}
              for index, title in enumerate(
                  ["File", "Edit", "View", "Window", "Special", "Help"])],
            {"id": -16489, "enabled": True, "title": "\x01\x0e–€t", "items": [
                {"index": 1, "enabled": True, "text": "Hide Mac OS Install"},
                {"index": 2, "enabled": True, "text": "Hide Others"},
                {"index": 3, "enabled": False, "text": "Show All"},
                {"index": 4, "enabled": True, "text": "-"},
                {"index": 5, "enabled": True, "text": "Finder"},
                {"index": 6, "enabled": True, "text": "Mac OS Install"}]},
        ]},
        "windows": [
            {"index": 0, "ptr": "0x0aecb30", "title": "Mac OS 9.2.1",
             "windowClass": "document", "isDialog": False, "active": False,
             "visible": True, "collapsed": False,
             "contentBounds": {"left": 8, "top": 46, "right": 396, "bottom": 277},
             "structBounds": {"left": 2, "top": 24, "right": 403, "bottom": 284},
             "items": []},
            {"index": 1, "ptr": "0x9022b0", "title": "Desktop",
             "windowClass": "document", "isDialog": False, "active": False,
             "visible": True, "collapsed": False,
             "contentBounds": {"left": 0, "top": 20, "right": 640, "bottom": 480},
             "structBounds": {"left": 0, "top": 20, "right": 640, "bottom": 480},
             "items": []},
        ],
    }
    snap = Snapshot(raw)
    classify = native.classify_post_info_sample
    assert classify(snap, installer_title="Install Mac OS 9.2.1",
                    source_title="Mac OS 9.2.1",
                    finder_event={"frontApp": "Finder"}) == "transient"
    alternate_tail = json.loads(json.dumps(raw))
    alternate_tail["menuBar"]["menus"][7]["title"] = "\x01\x0eŒ€T"
    assert classify(Snapshot(alternate_tail),
                    installer_title="Install Mac OS 9.2.1",
                    source_title="Mac OS 9.2.1",
                    finder_event={"frontApp": "Finder"}) == "transient"
    assert classify(snap, installer_title="Install Mac OS 9.2.1",
                    source_title="Mac OS 9.2.1", finder_event=None) == "fatal"
    modal_raw = json.loads(json.dumps(raw))
    modal_raw["modalActive"] = True
    assert classify(Snapshot(modal_raw), installer_title="Install Mac OS 9.2.1",
                    source_title="Mac OS 9.2.1",
                    finder_event={"frontApp": "Finder"}) == "fatal"
    destructive_raw = json.loads(json.dumps(raw))
    destructive_raw["windows"][1]["items"] = [{
        "index": 1, "type": "button", "text": "Install", "enabled": True,
        "actionable": True, "liveState": "live", "hidden": False,
        "rect": {"left": 1, "top": 1, "right": 80, "bottom": 20},
    }]
    assert classify(Snapshot(destructive_raw),
                    installer_title="Install Mac OS 9.2.1",
                    source_title="Mac OS 9.2.1",
                    finder_event={"frontApp": "Finder"}) == "fatal"
    unknown_raw = json.loads(json.dumps(raw))
    unknown_raw["windows"][0]["title"] = "Unknown"
    assert classify(Snapshot(unknown_raw), installer_title="Install Mac OS 9.2.1",
                    source_title="Mac OS 9.2.1",
                    finder_event={"frontApp": "Finder"}) == "fatal"
    for mutate in ("id", "menu_enabled", "order", "item_enabled", "item_text"):
        wrong_menu = json.loads(json.dumps(raw))
        tail = wrong_menu["menuBar"]["menus"][7]
        if mutate == "id":
            tail["id"] = -1
        elif mutate == "menu_enabled":
            tail["enabled"] = False
        elif mutate == "order":
            tail["items"][0], tail["items"][1] = tail["items"][1], tail["items"][0]
        elif mutate == "item_enabled":
            tail["items"][2]["enabled"] = True
        else:
            tail["items"][5]["text"] = "Unknown"
        assert classify(Snapshot(wrong_menu),
                        installer_title="Install Mac OS 9.2.1",
                        source_title="Mac OS 9.2.1",
                        finder_event={"frontApp": "Finder"}) == "fatal"


def test_post_info_classifier_requires_exact_license_button_inventory():
    items = []
    for index, (text, enabled, actionable) in enumerate([
            ("Save...", True, True), ("Print...", False, False),
            ("Go Back", True, True), ("Continue", True, True)], 1):
        items.append({"index": index, "type": "button", "text": text,
                      "enabled": enabled, "actionable": actionable,
                      "liveState": "live", "hidden": False,
                      "rect": {"left": index, "top": 1,
                               "right": index + 10, "bottom": 20}})
    raw = {
        "backend": "A", "nonce": "installer", "ticks": 1,
        "modalActive": False, "frontWindowIndex": 0,
        "screen": {"width": 640, "height": 480, "depth": 32},
        "menuBar": {"height": 20, "menus": [{"id": 1, "title": "app", "items": [
            {"index": 1, "enabled": True, "text": "About Mac OS Install..."},
            {"index": 2, "enabled": True, "text": "Hide Mac OS Install"},
            {"index": 3, "enabled": True, "text": "Mac OS Install"}]}]},
        "windows": [{"index": 0, "ptr": "0x1", "title": "Install Mac OS 9.2.1",
                     "windowClass": "document", "isDialog": False,
                     "active": True, "visible": True, "collapsed": False,
                     "contentBounds": {"left": 1, "top": 1, "right": 2, "bottom": 2},
                     "structBounds": {"left": 1, "top": 1, "right": 2, "bottom": 2},
                     "items": items}],
    }
    classify = native.classify_post_info_sample
    assert classify(Snapshot(raw), installer_title="Install Mac OS 9.2.1",
                    source_title="Mac OS 9.2.1", finder_event=None) == "good"
    wrong = json.loads(json.dumps(raw))
    wrong["windows"][0]["items"][1]["enabled"] = True
    assert classify(Snapshot(wrong), installer_title="Install Mac OS 9.2.1",
                    source_title="Mac OS 9.2.1", finder_event=None) == "fatal"


def test_after_info_license_modal_is_observation_only_and_inconclusive():
    source = Path(native.__file__).read_text()
    branch = source[source.index("if candidate.modal_active:",
                                 source.index("if info_sequence:")):
                    source.index("if len(info_stable) != 2:",
                                 source.index("if info_sequence:"))]
    assert '("Agree", True, "live", False)' in branch
    assert '("Disagree", True, "live", False)' in branch
    assert '"licenseActions": 0' in branch
    assert '"continueActions": 1' in branch
    assert '"authenticPowerdown": False' in source
    assert '"verdict": "INCONCLUSIVE"' in branch
    assert '"verdict": "VERIFIED"' in branch
    assert "proc.terminate()" in branch
    assert 'text="Agree"' not in branch
    assert 'text="Disagree"' not in branch


def test_license_decision_is_one_continue_and_zero_modal_actions():
    source = Path(native.__file__).read_text()
    start = source.index("if decision_sequence:", source.index('next_state["afterInfo"]'))
    branch = source[start:source.index("if after_agree and verified_decision:", start)]
    assert branch.count('text="Continue"') == 1
    assert 'text="Agree"' not in branch
    assert 'text="Disagree"' not in branch
    assert '("Agree", True, "live", False)' in branch
    assert '("Disagree", True, "live", False)' in branch
    assert '"licenseContinueActions": 1' in branch
    assert '"agreeActions": 0, "disagreeActions": 0' in branch
    assert '"licenseDecisionFrontier": frontier' in source
    assert '"authenticPowerdown": False' in source
    assert '"verdict": "INCONCLUSIVE"' in source


def test_license_decision_binds_banked_after_info_and_two_stable_frames():
    source = Path(native.__file__).read_text()
    assert 'parser.add_argument("--after-info-receipt"' in source
    assert 'parser.add_argument("--after-info-receipt-sha256")' in source
    assert 'parser.add_argument("--after-info-png"' in source
    assert 'parser.add_argument("--after-info-png-sha256")' in source
    assert "478cb949e8448b9d17d3fa4dccfed3a6deb440d36d4b342c32a47e3eebbf3514" in source
    assert "13303716271c56c88a9189e67e20697fe8a3ed324d8f067805505ca2d0580f11" in source
    assert "previous_decision == signature" in source
    assert '"consecutiveIdenticalState": decision_converged' in source
    assert "verified_decision = (decision_converged and exact_controls" in source
    assert "(aggregate_modal or nested_modal)" in source
    assert "license-decision admission artifact changed during treatment" in source


def test_recent_modal_app_event_binds_app_window_and_bounded_ticks(tmp_path):
    log = tmp_path / "boot.log"
    log.write_text(
        "[APP] frontApp='Mac OS Install' modal=1 win=0xed4e8c0 title='' ticks=1305\n")
    snap = Snapshot({
        "backend": "A", "nonce": "live-shaped", "ticks": 1368,
        "modalActive": False, "frontWindowIndex": 0,
        "screen": {"width": 640, "height": 480, "depth": 32},
        "windows": [{
            "index": 0, "ptr": "0x0ed4e8c0", "title": "",
            "windowClass": "dialog", "isDialog": True,
            "active": True, "visible": True, "collapsed": False,
            "contentBounds": {"left": 135, "top": 172, "right": 503, "bottom": 326},
            "structBounds": {"left": 129, "top": 166, "right": 510, "bottom": 333},
            "items": [],
        }],
    })
    event = native.recent_modal_app_event(log, snap)
    assert event["ageTicks"] == 63
    assert event["frontApp"] == "Mac OS Install"
    stale_raw = dict(snap.raw)
    stale_raw["ticks"] = 1500
    stale = Snapshot(stale_raw)
    assert native.recent_modal_app_event(log, stale) is None
    wrong_raw = json.loads(json.dumps(snap.raw))
    wrong_raw["windows"][0]["ptr"] = "0x0ed4ffff"
    assert native.recent_modal_app_event(log, Snapshot(wrong_raw)) is None


def test_held_agree_prepress_app_event_accepts_measured_settle_only(tmp_path):
    raw = {
        "backend": "A", "nonce": "post-settle", "ticks": 1695,
        "modalActive": False, "frontWindowIndex": 0,
        "screen": {"width": 640, "height": 480, "depth": 32},
        "windows": [{
            "index": 0, "ptr": "0x0ed4e8c0", "title": "",
            "windowClass": "dialog", "isDialog": True,
            "active": True, "visible": True, "collapsed": False,
            "contentBounds": {"left": 135, "top": 172, "right": 503, "bottom": 326},
            "structBounds": {"left": 129, "top": 166, "right": 510, "bottom": 333},
            "items": [],
        }],
    }
    snap = Snapshot(raw)

    def event(line):
        log = tmp_path / "boot.log"
        log.write_text(line + "\n")
        return native.recent_modal_app_event(
            log, snap, expected_app="Mac OS Install", expected_modal=1,
            max_age_ticks=300)

    measured = event(
        "[APP] frontApp='Mac OS Install' modal=1 win=0xed4e8c0 title='' ticks=1549")
    assert measured is not None and measured["ageTicks"] == 146
    assert event(
        "[APP] frontApp='Mac OS Install' modal=1 win=0xed4e8c0 title='' ticks=1394") is None
    assert event(
        "[APP] frontApp='Mac OS Install' modal=1 win=0xed4e8c0 title='' ticks=1696") is None
    assert event(
        "[APP] frontApp='Finder' modal=1 win=0xed4e8c0 title='' ticks=1549") is None
    assert event(
        "[APP] frontApp='Mac OS Install' modal=0 win=0xed4e8c0 title='' ticks=1549") is None
    assert event(
        "[APP] frontApp='Mac OS Install' modal=1 win=0xed4ffff title='' ticks=1549") is None


def test_recent_app_event_never_searches_past_newer_contradiction(tmp_path):
    log = tmp_path / "boot.log"
    log.write_text(
        "[APP] frontApp='Finder' modal=0 win=0xaecb30 title='Mac OS 9.2.1' ticks=1219\n"
        "[APP] frontApp='Mac OS Install' modal=0 win=0xed4b980 "
        "title='Install Mac OS 9.2.1' ticks=1230\n")
    raw = {
        "backend": "A", "nonce": "finder", "ticks": 1231,
        "modalActive": False, "frontWindowIndex": 0,
        "screen": {"width": 640, "height": 480, "depth": 32},
        "windows": [{"index": 0, "ptr": "0x0aecb30", "title": "Mac OS 9.2.1",
                     "windowClass": "document", "isDialog": False,
                     "active": False, "visible": True, "collapsed": False,
                     "contentBounds": {"left": 8, "top": 46,
                                       "right": 396, "bottom": 277},
                     "structBounds": {"left": 2, "top": 24,
                                      "right": 403, "bottom": 284}, "items": []}],
    }
    assert native.recent_modal_app_event(
        log, Snapshot(raw), expected_app="Finder", expected_modal=0) is None


def test_license_decision_records_truthful_modal_observer_disagreement():
    source = Path(native.__file__).read_text()
    assert "decision_front.is_dialog" in source
    assert 'decision_front.title == ""' in source
    assert "backgroundInstallerDisabled" in source
    assert '"bootLogAppEvent": app_modal_event' in source
    assert '"nestedCorroboration": nested_modal' in source
    assert '"observerDisagreement": bool(' in source
    assert "nested_modal and not aggregate_modal" in source
    assert "(aggregate_modal or nested_modal)" in source


def test_after_agree_binds_exact_decision_and_clicks_only_typed_agree():
    source = Path(native.__file__).read_text()
    assert "license-decision admission differs from caller hashes" in source
    assert "license-decision admission PNG differs from receipt pixels" in source
    start = source.index("if after_agree and verified_decision:")
    end = source.index("return 4", start)
    branch = source[start:end]
    assert branch.count('text="Agree"') == 1
    assert 'text="Disagree"' not in branch
    assert "vnc.key" not in branch and "mousePress" not in branch
    assert '"agreeActions": 1, "disagreeActions": 0' in branch
    assert '"startOrInstallActions": 0' in branch
    assert "post_front.is_dialog" in branch and "post.modal_active" in branch
    assert "previous_post == signature" in branch
    assert "expected_modal=0" in branch
    assert '"verdict": "INCONCLUSIVE"' in branch
    assert '"verdict": "CANDIDATE"' in branch
    assert '"startOrInstallActions": 0' in branch
    assert "post_crop_hashes[0] != post_crop_hashes[1]" in branch
    assert "post_event is None" in branch
    assert 'item.text in ("Agree", "Disagree")' in branch


def test_held_license_diagnostics_use_one_proven_held_action_only():
    source = Path(native.__file__).read_text()
    start = source.index("if held_decision is not None and verified_decision:")
    end = source.index("if after_agree and verified_decision:", start)
    branch = source[start:end]
    assert "vnc.held_click_capture" in branch
    assert "vnc.move(*candidate.rect.center, settle=3.0)" in branch
    assert "settle=0.0, hold=0.35" in branch
    assert branch.index("press_state = uidump.snapshot") < branch.index(
        "vnc.held_click_capture")
    assert 'expected_app="Mac OS Install"' in branch
    assert "expected_modal=1, max_age_ticks=300" in branch
    assert branch.index("press_raw.write_text") < branch.index("if not exact_press")
    assert branch.index("vnc.capture(str(press_png))") < branch.index("if not exact_press")
    assert branch.index("if not exact_press") < branch.index("vnc.held_click_capture")
    assert "license decision changed during pre-press settle" in branch
    assert 'press_default == [(1, "Agree")]' in branch
    assert "press_front.struct_bounds.left" in branch
    assert "press_controls == [" in branch
    assert "not press_state.clickable(press_front)" in branch
    assert "expected_item" in branch
    assert "vnc.key" not in branch and "mousePress" not in branch
    assert '"startOrInstall": 0, "retries": 0' in branch
    assert '"verdict": "INCONCLUSIVE"' in branch
    assert 'else "CANDIDATE"' in branch
    assert "deadline = time.monotonic() + 10.0" in branch
    assert "dialogPtrDisappeared" in branch
    assert "expected_modal=0" in branch
    assert "held decision admission artifact changed during run" in branch
    assert '"pressedVisualVerdict": "INCONCLUSIVE"' in branch
    assert '"unchangedDecision": retained_sample_truth(unchanged)' in branch
    assert '"unexpectedPostState": unexpected_sample' in branch
    assert '"stableWrongPostState": stable_wrong_samples' in branch
    assert '"authenticPowerdown": False' in branch
    assert '"method": "lease-scoped wrapper termination"' in branch
    assert '"boundFrames": stable_bound_samples' in branch
    assert "post_capture_ordinal += 1" in branch
    assert "post.png" not in branch
    assert '"VERIFIED_CONTROL"' in branch
    assert 'parser.add_argument("--inspect-installer-held-disagree"' in source
    assert 'parser.add_argument("--inspect-installer-held-agree"' in source


def test_stable_wrong_disagree_is_failure_receipt_path_without_retry():
    wrong = {"header": "wrong", "page": "wrong"}
    assert native.held_decision_failure_reason(
        "Disagree", modal_zero=True, crop_hashes=wrong,
        disagree_welcome_exact=False) == \
        "held Disagree did not return exact authenticated Welcome state"
    source = Path(native.__file__).read_text()
    branch = source[source.index("if held_decision is not None and verified_decision:"):
                    source.index("if after_agree and verified_decision:")]
    assert "observation_failure = wrong_reason" in branch
    assert '"verdict": "INCONCLUSIVE"' in branch
    assert '"retries": 0' in branch
    assert "proc.terminate()" in branch


def test_license_then_two_welcome_frames_keep_unique_bound_files(tmp_path):
    state = {"rows": [], "previous": None}
    paths = []
    for ordinal, (nonce, ticks, signature, color) in enumerate((
            ("a", 10, "License", "red"),
            ("b", 11, "Welcome", "blue"),
            ("c", 12, "Welcome", "blue")), 1):
        png = tmp_path / f"post-{ordinal}.png"
        Image.new("RGB", (640, 480), color).save(png)
        raw = tmp_path / f"post-{ordinal}.json"
        raw.write_text(json.dumps({"nonce": nonce, "ticks": ticks}) + "\n")
        sample = (nonce, ticks, raw, native.held_frame_crops(png), str(png))
        accepted = native.advance_held_post_convergence(
            state, nonce=nonce, ticks=ticks, signature=signature, sample=sample)
        paths.append((raw, png))
    assert accepted is True
    rows = state["rows"]
    assert [Path(row[4]).name for row in rows] == ["post-2.png", "post-3.png"]
    assert rows[0][4] != rows[1][4]
    bound = [native.bind_held_frame(paths[index][0], paths[index][1], rows[index - 1][3])
             for index in (1, 2)]
    assert bound[0]["png"] != bound[1]["png"]
    assert all(item["rawSha256"] and item["pngSha256"] for item in bound)


def test_held_agree_control_bundle_survives_source_deletion_and_detects_owned_mutation(tmp_path):
    source = tmp_path / "producer.json"
    source.write_bytes(b'{"formal":"control"}\n')
    identity, data = native.immutable_file_snapshot(source)
    bundle = {"callerSha256": identity["sha256"], "sourcePath": str(source),
              "snapshots": [{"name": "receipt", "identity": identity, "bytes": data}]}
    artifacts = tmp_path / "artifacts"
    artifacts.mkdir()
    provenance = native.own_control_bundle(bundle, artifacts)
    source.unlink()
    assert native.recheck_owned_control_bundle(provenance) is True
    Path(provenance["ownedArtifacts"][0]["path"]).write_bytes(b"tampered")
    assert native.recheck_owned_control_bundle(provenance) is False


def test_held_agree_cli_and_receipt_are_machine_gated_by_disagree_control():
    source = Path(native.__file__).read_text()
    assert 'parser.add_argument("--held-disagree-control-receipt"' in source
    assert 'parser.add_argument("--held-disagree-control-receipt-sha256"' in source
    assert "held Agree requires held-Disagree control receipt and SHA-256" in source
    assert "held Disagree cannot consume its own control receipt" in source
    assert "validate_held_disagree_control(" in source
    assert "own_control_bundle(disagree_control_bundle, artifacts)" in source
    assert '"heldDisagreeControlAdmission"' in source
    assert "recheck_owned_control_bundle(disagree_control_provenance)" in source


def test_held_disagree_control_rejects_tampered_hash_and_legacy_shape(tmp_path):
    receipt = tmp_path / "control.json"
    receipt.write_text('{"verdict":"INCONCLUSIVE"}\n')
    with pytest.raises(native.JourneyError, match="caller SHA-256"):
        native.validate_held_disagree_control(
            receipt, "0" * 64, native.guest_release("921"))
    digest = native.sha256(receipt)
    with pytest.raises(native.JourneyError, match="contract differs"):
        native.validate_held_disagree_control(
            receipt, digest, native.guest_release("921"))
    with pytest.raises((OSError, native.JourneyError)):
        native.validate_held_disagree_control(
            tmp_path / "missing.json", "0" * 64, native.guest_release("921"))


PRESTART_SOURCE = Path(
    "/private/tmp/ns1151-native921-held-agree.8Orlqd/inspect/artifacts/"
    "inspect-installer-held-agree.json")
PRESTART_TRANSITIVE_AVAILABLE = (PRESTART_SOURCE.is_file() and Path(
    "/tmp/ss-slots/slot0/runs/20260830-063352.92509/boot.log").is_file())


def test_prestart_calibration_rejects_tampered_and_legacy_receipts(tmp_path):
    source = tmp_path / "agree.json"
    source.write_text('{"verdict":"INCONCLUSIVE"}\n')
    with pytest.raises(native.JourneyError, match="caller SHA-256"):
        native.produce_prestart_calibration(source, "0" * 64, tmp_path / "owned-a")
    with pytest.raises(native.JourneyError, match="does not satisfy"):
        native.produce_prestart_calibration(
            source, native.sha256(source), tmp_path / "owned-b")


def test_prestart_calibration_contract_preserves_candidate_and_owns_evidence():
    source = _native_all_source()
    branch = source[source.index("def produce_prestart_calibration"):
                    source.index("def advance_held_post_convergence")]
    assert '"verdict": "INCONCLUSIVE"' in branch
    assert '"preStartCalibration": {"verdict": "VERIFIED_PRESTART_CALIBRATION"' in branch
    assert '"sourceVerdict": "CANDIDATE"' in branch
    assert '"actions": 0' in branch
    assert '"center": [515, 384]' in branch
    assert "immutable_file_snapshot" in branch and "os.fsync" in branch


@pytest.mark.skipif(not PRESTART_TRANSITIVE_AVAILABLE,
                    reason="complete retained 8Orlqd transitive evidence unavailable")
def test_prestart_calibration_executes_real_candidate_and_is_self_contained(tmp_path):
    # Use a byte-identical root copy so deleting the caller's source proves the
    # derived rechecker does not walk back into the producer tree.
    source_copy = tmp_path / "candidate.json"
    source_copy.write_bytes(PRESTART_SOURCE.read_bytes())
    output = tmp_path / "owned"
    result = native.produce_prestart_calibration(
        source_copy, native.PRESTART_SOURCE_SHA256, output)
    assert result["verdict"] == "INCONCLUSIVE"
    assert result["sourceVerdict"] == "CANDIDATE"
    assert result["preStartCalibration"]["verdict"] == \
        "VERIFIED_PRESTART_CALIBRATION"
    assert result["actions"]["startOrInstall"] == 0
    assert result["sourceArtifactsSelfContained"] is True
    assert result["media"]["mediaBytesOwned"] is False
    assert len(result["ownedArtifacts"]) == 18
    source_copy.unlink()
    assert native.recheck_prestart_calibration(
        Path(result["receiptPath"]), result["receiptSha256"]) is True


@pytest.mark.skipif(not PRESTART_TRANSITIVE_AVAILABLE,
                    reason="complete retained 8Orlqd transitive evidence unavailable")
def test_prestart_calibration_rechecker_invalidates_every_artifact_class(tmp_path):
    result = native.produce_prestart_calibration(
        PRESTART_SOURCE, native.PRESTART_SOURCE_SHA256, tmp_path / "owned")
    receipt_path, digest = Path(result["receiptPath"]), result["receiptSha256"]
    representatives = ["candidate-receipt.json", "candidate-frame-1.json",
                       "candidate-frame-1.png", "candidate-baseline.log",
                       "disagree-receipt", "disagree-frame-2.json",
                       "disagree-frame-2.png", "disagree-baseline.log",
                       "run-stopped-layout.txt", "run-host-exclusive.json",
                       "run-boot.log", "run-launch", "run-prefs", "run-verdict"]
    rows = {row["name"]: row for row in result["ownedArtifacts"]}
    for name in representatives:
        row, path = rows[name], Path(rows[name]["path"])
        original = path.read_bytes()
        path.write_bytes(original + b"mutation")
        assert native.recheck_prestart_calibration(receipt_path, digest) is False, name
        path.write_bytes(original)
        os.utime(path, ns=(row["identity"]["mtimeNs"], row["identity"]["mtimeNs"]))
        assert native.immutable_file_identity(path) == row["identity"]
    receipt_path.write_text(receipt_path.read_text().replace(
        '"sourceVerdict": "CANDIDATE"', '"sourceVerdict": "PASS"'))
    assert native.recheck_prestart_calibration(receipt_path, digest) is False


@pytest.mark.skipif(not PRESTART_TRANSITIVE_AVAILABLE,
                    reason="complete retained 8Orlqd transitive evidence unavailable")
def test_prestart_candidate_synthetic_copy_and_negative_contracts(tmp_path):
    receipt = json.loads(PRESTART_SOURCE.read_text())
    synthetic = tmp_path / "synthetic-equivalent.json"
    synthetic.write_text(json.dumps(receipt, indent=2) + "\n")
    snapshots = native._prestart_candidate_snapshots(
        synthetic, receipt, require_banked_source=False)
    assert len(snapshots) == 18

    mutations = (
        ("UI action", lambda row: row["actions"].__setitem__("startOrInstall", 1)),
        ("USB", lambda row: row["usbButtonTransitions"]["after"].__setitem__("out", 11)),
        ("media", lambda row: row["source"].__setitem__("sha256", "0" * 64)),
        ("layout", lambda row: row["targetClone"]["stoppedLayout"].__setitem__("apm", [])),
        ("shutdown", lambda row: row["shutdown"].__setitem__("authenticPowerdown", False)),
        ("modal", lambda row: row["postDecision"]["modalZeroAppEvent"].__setitem__("modal", 1)),
        ("inventory", lambda row: row["postDecision"]["inventory"][5].__setitem__(
            "text", "Install")),
    )
    for label, mutate in mutations:
        altered = json.loads(PRESTART_SOURCE.read_text())
        mutate(altered)
        candidate = tmp_path / f"negative-{label.replace(' ', '-')}.json"
        candidate.write_text(json.dumps(altered, indent=2) + "\n")
        with pytest.raises(native.JourneyError, match="does not satisfy"):
            native._prestart_candidate_snapshots(
                candidate, altered, require_banked_source=False)


PRESTART_CALIBRATION = Path(
    "/private/tmp/ns1151-prestart-calibration.be93b42c4/prestart-calibration.json")
CURSOR_REFERENCE = Path(
    "/private/tmp/ns1151-native921-one-start.493b3400a/artifacts/"
    "installer-held-agree-post-3.png")
CURSOR_PREPRESS = Path(
    "/private/tmp/ns1151-native921-one-start.493b3400a/artifacts/"
    "installer-start-prepress.png")
CLOCK_DRIFT_REFERENCE = Path(
    "/private/tmp/ns1151-native921-start-observer.242fe6834/artifacts/"
    "installer-held-agree-post-3.png")
CLOCK_DRIFT_PREPRESS = Path(
    "/private/tmp/ns1151-native921-start-observer.242fe6834/artifacts/"
    "installer-start-prepress.png")


@pytest.mark.skipif(not PRESTART_CALIBRATION.is_file(),
                    reason="banked preStart calibration unavailable")
def test_one_start_admission_owns_bundle_and_survives_source_root_deletion(tmp_path):
    source = tmp_path / "prestart-calibration.json"
    source.write_bytes(PRESTART_CALIBRATION.read_bytes())
    bundle = native.validate_prestart_calibration_bundle(
        source, native.PRESTART_CALIBRATION_SHA256)
    artifacts = tmp_path / "artifacts"
    artifacts.mkdir()
    owned = native.own_prestart_calibration_bundle(bundle, artifacts)
    source.unlink()
    assert native.recheck_owned_prestart_calibration(owned) is True
    victim = Path(owned["ownedArtifacts"][7]["path"])
    victim.write_bytes(victim.read_bytes() + b"tamper")
    assert native.recheck_owned_prestart_calibration(owned) is False


def test_one_start_admission_rejects_wrong_hash_and_legacy_shape(tmp_path):
    source = tmp_path / "calibration.json"
    source.write_text('{"verdict":"INCONCLUSIVE"}\n')
    with pytest.raises(native.JourneyError, match="caller SHA-256"):
        native.validate_prestart_calibration_bundle(source, "0" * 64)


@pytest.mark.skipif(not PRESTART_CALIBRATION.is_file(),
                    reason="banked preStart calibration unavailable")
def test_exact_prestart_snapshot_binds_full_ui_and_target_crop(tmp_path):
    receipt = json.loads(PRESTART_CALIBRATION.read_text())
    rows = {row["name"]: row for row in receipt["ownedArtifacts"]}
    raw = Path(rows["candidate-frame-1.json"]["path"])
    png = Path(rows["candidate-frame-1.png"]["path"])
    snapshot = Snapshot(json.loads(raw.read_text()))
    assert native.exact_prestart_snapshot(snapshot, png) is True
    wrong = tmp_path / "wrong.png"
    Image.new("RGB", (640, 480), "black").save(wrong)
    assert native.exact_prestart_snapshot(snapshot, wrong) is False


@pytest.mark.skipif(not CURSOR_REFERENCE.is_file() or not CURSOR_PREPRESS.is_file(),
                    reason="retained no-Start cursor fixture unavailable")
def test_prestart_cursor_relocation_authentic_fixture_and_mask_bound():
    proof = native.validate_prestart_cursor_relocation(
        CURSOR_REFERENCE, CURSOR_PREPRESS)
    assert proof["verdict"] == "VERIFIED_CURSOR_RELOCATION"
    assert proof["changedPixels"] == 180
    assert proof["differenceSha256"] == \
        "4a48fcfdfe1a19ac575ac58f20f0b904526c1d977ef088f1ec34ba27fd8f4266"
    assert [(row["box"], row["changedPixels"]) for row in proof["components"]] == [
        ([454, 311, 465, 327], 97), ([510, 378, 521, 394], 83)]
    assert proof["byteEqualityOutsideMasks"] is True
    assert proof["clockExclusion"] == {
        "box": [449, 5, 473, 14], "areaPixels": 216, "changedPixels": 0,
        "changedBoundingBox": None, "limitedToMenuClock": True}
    assert proof["maskedFrameSha256"] == native.PRESTART_MASKED_FRAME_SHA256
    assert proof["maskAreaPixels"] == 352
    assert proof["startControlAreaPixels"] == 1800
    assert proof["maskAreaPixels"] != proof["startControlAreaPixels"]
    assert "unobservable" in proof["boundedUnknown"]


@pytest.mark.skipif(not CLOCK_DRIFT_REFERENCE.is_file() or
                    not CLOCK_DRIFT_PREPRESS.is_file(),
                    reason="retained 242fe clock-drift fixture unavailable")
def test_prestart_cursor_relocation_accepts_measured_clock_drift_only():
    proof = native.validate_prestart_cursor_relocation(
        CLOCK_DRIFT_REFERENCE, CLOCK_DRIFT_PREPRESS)
    assert proof["changedPixels"] == 208
    assert proof["clockExclusion"] == {
        "box": [449, 5, 473, 14], "areaPixels": 216, "changedPixels": 28,
        "changedBoundingBox": [466, 5, 472, 14], "limitedToMenuClock": True}
    assert proof["maskedReferenceSha256"] == native.PRESTART_MASKED_FRAME_SHA256
    assert proof["maskedPrepressSha256"] == native.PRESTART_MASKED_FRAME_SHA256
    assert "no installer pixels" in proof["limitedExclusion"]


def test_all_retained_prestart_frames_share_exact_calibrated_masked_digest():
    paths = []
    for root_name in ("ns1151-native921-one-start.4463310ea",
                      "ns1151-native921-one-start.493b3400a",
                      "ns1151-native921-start-observer.a84f8b590",
                      "ns1151-native921-start-observer.f8d52409f",
                      "ns1151-native921-start-observer.242fe6834"):
        root = Path("/private/tmp") / root_name / "artifacts"
        paths.extend((root / "installer-held-agree-post-3.png",
                      root / "installer-start-prepress.png"))
    paths.extend((Path("/private/tmp/ns1151-prestart-calibration.be93b42c4/") /
                  "candidate-frame-1.png",
                  Path("/private/tmp/ns1151-prestart-calibration.be93b42c4/") /
                  "candidate-frame-2.png"))
    if not all(path.is_file() for path in paths):
        pytest.skip("complete twelve-frame preStart pixel control unavailable")
    assert len(paths) == 12
    assert {native.prestart_masked_frame_sha256(Image.open(path))
            for path in paths} == {native.PRESTART_MASKED_FRAME_SHA256}


@pytest.mark.skipif(not CURSOR_REFERENCE.is_file() or not CURSOR_PREPRESS.is_file(),
                    reason="retained no-Start cursor fixture unavailable")
def test_prestart_cursor_relocation_rejects_outside_and_missing_components(tmp_path):
    before = Image.open(CURSOR_REFERENCE).convert("RGB")
    after = Image.open(CURSOR_PREPRESS).convert("RGB")
    outside = after.copy()
    outside.putpixel((100, 100), tuple(channel ^ 0xff for channel in outside.getpixel((100, 100))))
    outside_path = tmp_path / "outside.png"
    outside.save(outside_path)
    with pytest.raises(native.JourneyError, match="outside exact cursor"):
        native.validate_prestart_cursor_relocation(CURSOR_REFERENCE, outside_path)
    for label, box in (("oldPageCursor", (454, 311, 465, 327)),
                       ("newStartCursor", (510, 378, 521, 394))):
        missing = after.copy()
        missing.paste(before.crop(box), box)
        path = tmp_path / f"missing-{label}.png"
        missing.save(path)
        with pytest.raises(native.JourneyError, match=label):
            native.validate_prestart_cursor_relocation(CURSOR_REFERENCE, path)


@pytest.mark.skipif(not CLOCK_DRIFT_REFERENCE.is_file() or
                    not CLOCK_DRIFT_PREPRESS.is_file(),
                    reason="retained 242fe clock-drift fixture unavailable")
def test_prestart_clock_mask_rejects_every_edge_and_installer_body(tmp_path):
    after = Image.open(CLOCK_DRIFT_PREPRESS).convert("RGB")
    for label, point in (("left", (448, 5)), ("right", (473, 5)),
                         ("top", (449, 4)), ("bottom", (449, 14)),
                         ("installer-body", (300, 250)),
                         ("start-control", (480, 385))):
        altered = after.copy()
        altered.putpixel(point, tuple(channel ^ 0xff for channel in altered.getpixel(point)))
        path = tmp_path / f"outside-{label}.png"
        altered.save(path)
        with pytest.raises(native.JourneyError):
            native.validate_prestart_cursor_relocation(CLOCK_DRIFT_REFERENCE, path)


@pytest.mark.skipif(not CURSOR_REFERENCE.is_file() or not CURSOR_PREPRESS.is_file(),
                    reason="retained no-Start cursor fixture unavailable")
def test_prestart_cursor_component_rejects_same_count_wrong_morphology(tmp_path):
    before = Image.open(CURSOR_REFERENCE).convert("RGB")
    after = Image.open(CURSOR_PREPRESS).convert("RGB")
    box = (454, 311, 465, 327)
    changed, unchanged = [], []
    for y in range(box[1] + 1, box[3] - 1):
        for x in range(box[0] + 1, box[2] - 1):
            (changed if before.getpixel((x, y)) != after.getpixel((x, y))
             else unchanged).append((x, y))
    altered = after.copy()
    altered.putpixel(changed[0], before.getpixel(changed[0]))
    altered.putpixel(unchanged[0], tuple(
        channel ^ 0xff for channel in before.getpixel(unchanged[0])))
    path = tmp_path / "wrong-cursor-morphology.png"
    altered.save(path)
    with pytest.raises(native.JourneyError, match="oldPageCursor"):
        native.validate_prestart_cursor_relocation(CURSOR_REFERENCE, path)


@pytest.mark.skipif(not PRESTART_CALIBRATION.is_file(),
                    reason="banked preStart calibration unavailable")
def test_prestart_cursor_relocation_does_not_replace_start_actionability():
    receipt = json.loads(PRESTART_CALIBRATION.read_text())
    row = next(item for item in receipt["ownedArtifacts"]
               if item["name"] == "candidate-frame-2.json")
    raw = json.loads(Path(row["path"]).read_text())
    raw["windows"][raw["frontWindowIndex"]]["items"][5]["actionable"] = False
    assert native.exact_prestart_structure(Snapshot(raw)) is False


@pytest.mark.skipif(not PRESTART_CALIBRATION.is_file(),
                    reason="banked preStart calibration unavailable")
def test_prestart_semantics_reject_start_identity_geometry_menu_and_modal():
    receipt = json.loads(PRESTART_CALIBRATION.read_text())
    row = next(item for item in receipt["ownedArtifacts"]
               if item["name"] == "candidate-frame-2.json")
    original = json.loads(Path(row["path"]).read_text())
    mutations = (
        lambda raw: raw["windows"][raw["frontWindowIndex"]]["items"][5].__setitem__(
            "index", 7),
        lambda raw: raw["windows"][raw["frontWindowIndex"]]["items"][5]["rect"].__setitem__(
            "left", 469),
        lambda raw: raw.__setitem__("modalActive", True),
        lambda raw: raw.__setitem__("menuBar", {"height": 20, "menus": []}),
    )
    for mutate in mutations:
        raw = copy.deepcopy(original)
        mutate(raw)
        assert native.exact_prestart_structure(Snapshot(raw)) is False


def _copy_summary(*, ata_write=5, ata_sec_wr=20, atapi_read12=2300,
                  atapi_blocks=13000):
    return ("[USB-HID] x button-transitions={in=12 out=12 coalesced=0 overflow=0} "
            "host={selected=1 motion=20 buttons=12 lock-failures=0}\n"
            "[ATA] reads=1 berr=0 order=x slave_sel=10 absent_slave_cmd=0 slave_cmd=80 "
            f"identify=5 init_params=2 read=60 write={ata_write} sec_rd=130 "
            f"sec_wr={ata_sec_wr} status=0\n"
            "[ATAPI-SHARED] reads=1 writes=0 "
            f"packet=2300 read10=0 read12={atapi_read12} blocks_read={atapi_blocks} "
            "present=1 berr=0\n[DUMP-DONE] atexit dumps complete\n")


def _snapshot_with_identity(snapshot, nonce, ticks):
    raw = copy.deepcopy(snapshot.raw)
    raw["nonce"], raw["ticks"] = nonce, ticks
    return Snapshot(raw)


def test_copy_io_delta_requires_independent_read_and_write_deltas():
    result = native.copy_io_delta(_copy_summary())
    assert result["verdict"] == "VERIFIED_COPY_IO"
    assert result["delta"]["ataSlave"]["write"] > 0
    assert result["delta"]["ataSlave"]["sec_wr"] > 0
    assert result["delta"]["atapi"]["read12"] > 0
    assert result["delta"]["atapi"]["blocks_read"] > 0
    assert native.copy_io_delta(_copy_summary(ata_write=4))["verdict"] == "INCONCLUSIVE"
    assert native.copy_io_delta(_copy_summary(ata_sec_wr=11))["verdict"] == "INCONCLUSIVE"
    assert native.copy_io_delta(_copy_summary(atapi_read12=2202))["verdict"] == "INCONCLUSIVE"
    assert native.copy_io_delta(_copy_summary(atapi_blocks=12712))["verdict"] == "INCONCLUSIVE"


def test_ata_slave_parser_does_not_confuse_duplicate_master_fields():
    text = ("[ATA] reads=1 write=999 sec_wr=999 berr=0 order=x geom=1/1 "
            "slave_sel=10 absent_slave_cmd=0 slave_cmd=67 identify=5 init_params=2 "
            "read=48 write=4 sec_rd=114 sec_wr=11 status=0\n")
    assert native.parse_ata_slave_summary(text) == native.ATA_SLAVE_BASELINE


@pytest.mark.skipif(not PRESTART_CALIBRATION.is_file(),
                    reason="banked preStart calibration unavailable")
def test_one_start_observer_executes_exactly_one_action_without_retry(monkeypatch, tmp_path):
    receipt = json.loads(PRESTART_CALIBRATION.read_text())
    rows = {row["name"]: row for row in receipt["ownedArtifacts"]}
    snapshots = [Snapshot(json.loads(Path(rows[f"candidate-frame-{n}.json"]["path"]).read_text()))
                 for n in (1, 2)]
    pngs = [Path(rows[f"candidate-frame-{n}.png"]["path"]) for n in (1, 2)]
    prestart_rows = [(snapshots[n].nonce, snapshots[n].raw["ticks"], snapshots[n],
                      native.PRESTART_CROPS, str(CURSOR_REFERENCE)) for n in range(2)]
    bundle = native.validate_prestart_calibration_bundle(
        PRESTART_CALIBRATION, native.PRESTART_CALIBRATION_SHA256)
    artifacts = tmp_path / "artifacts"
    artifacts.mkdir()
    provenance = native.own_prestart_calibration_bundle(bundle, artifacts)

    class Client:
        def __init__(self): self.moves = []
        def mouseMove(self, x, y): self.moves.append((x, y))

    class FakeVnc:
        def __init__(self): self._client, self.actions, self.captures = Client(), [], 0
        def capture(self, path):
            source = CURSOR_PREPRESS if self.captures == 0 else pngs[0]
            Path(path).write_bytes(source.read_bytes()); self.captures += 1
        def held_click_capture(self, x, y, path, *, settle, hold):
            self.actions.append((x, y, settle, hold)); self.capture(path)

    class Proc:
        def __init__(self): self.terminated = False
        def terminate(self): self.terminated = True
        def wait(self, timeout): return 0
        def poll(self): return 0 if self.terminated else None

    prepress = _snapshot_with_identity(snapshots[1], "fresh-prepress", 1700)
    progress_1 = _snapshot_with_identity(snapshots[0], "progress-1", 1710)
    progress_2 = _snapshot_with_identity(snapshots[1], "progress-2", 1720)
    sequence = iter((prepress, progress_1, progress_2))
    monkeypatch.setattr(native.uidump, "snapshot", lambda *_args, **_kwargs: next(sequence))
    monkeypatch.setattr(native.time, "sleep", lambda _seconds: None)
    monkeypatch.setattr(native, "copy_progress_signature", lambda _snapshot: ("copying",))
    monkeypatch.setattr(native, "recent_modal_app_event", lambda *_args, **_kwargs:
                        {"frontApp": "Mac OS Install", "modal": 0, "ticks": 1710})
    boot_log = tmp_path / "boot.log"
    boot_log.write_text(_copy_summary())
    vnc, proc = FakeVnc(), Proc()
    result = native.observe_one_start_copy(
        vnc, tmp_path / "ui", proc, artifacts, boot_log, prestart_rows, provenance)
    assert vnc._client.moves == [(515, 384)]
    assert vnc.actions == [(515, 384, 0.0, 0.35)]
    assert result["actions"] == {"agree": 1, "disagree": 0,
                                 "startOrInstall": 1, "retries": 0}
    assert result["usbButtonTransitions"]["verdict"] == "VERIFIED"
    assert result["copyPhase"]["verdict"] == "INCONCLUSIVE"
    assert result["copyPhase"]["uiVerdict"] == "INCONCLUSIVE"
    assert result["deviceDelta"]["role"] == "CORROBORATIVE_ONLY"
    assert result["deviceDelta"]["cannotPromoteWithout"] == [
        "VERIFIED_OBSERVED_COPY_PROGRESS", "USB10_TO_12"]
    assert result["shutdown"]["authenticPowerdown"] is False
    assert result["installCompletion"] == "UNMEASURED"


def test_one_start_cli_and_runtime_are_fail_closed_by_calibration():
    source = _native_all_source()
    assert 'parser.add_argument("--inspect-installer-start-copy"' in source
    assert 'parser.add_argument("--prestart-calibration-receipt"' in source
    assert 'parser.add_argument("--prestart-calibration-receipt-sha256"' in source
    branch = source[source.index("def observe_one_start_copy"):
                    source.index("def advance_held_post_convergence")]
    assert "time.sleep(3.0)" in branch
    assert "vnc.held_click_capture(515, 384" in branch
    assert '"holdSeconds": 0.35' in branch
    assert '"startOrInstall": 1, "retries": 0' in branch
    assert "proc.terminate()" in branch
    assert '"authenticPowerdown": False' in branch
    assert '"installCompletion": "UNMEASURED"' in branch


def test_copy_progress_rejects_modal_and_missing_grammar():
    front = SimpleNamespace(title="Install Mac OS 9.2.1", active=True, visible=True,
                            is_dialog=False, items=[])
    modal = SimpleNamespace(modal_active=True, front_window=lambda: front)
    assert native.copy_progress_signature(modal) is None
    nonmodal = SimpleNamespace(modal_active=False, front_window=lambda: front,
                               menu_bar=None)
    assert native.copy_progress_signature(nonmodal) is None


def test_post_start_finder_hidden_has_exact_nonmodal_label():
    zero = SimpleNamespace(left=0, top=0, right=0, bottom=0)
    blocked = [SimpleNamespace(actionable=False)]
    hidden = SimpleNamespace(title="Install Mac OS 9.2.1", visible=False, active=False,
                             content_bounds=zero, struct_bounds=zero, items=blocked)
    help_window = SimpleNamespace(title="Help", visible=False, active=False,
                                  content_bounds=zero, struct_bounds=zero, items=blocked)
    snapshot = SimpleNamespace(modal_active=False,
        raw={"frontWindowIndex": -1}, windows=[hidden, help_window], front_window=lambda: None)
    assert native.post_start_state(snapshot, {
        "frontApp": "Finder", "modal": 0}) == \
        "FINDER_FRONT_WITH_INSTALLER_HIDDEN_AFTER_START"
    assert native.post_start_state(snapshot, {
        "frontApp": "Mac OS Install", "modal": 0}) == \
        "NO_STRUCTURED_FRONT_WINDOW_AFTER_START"
    snapshot.modal_active = True
    assert native.post_start_state(snapshot, {"frontApp": "Finder", "modal": 1}) == \
        "MODAL_AFTER_START"


def test_post_start_progress_requires_installer_signature(monkeypatch):
    front = SimpleNamespace(is_dialog=False)
    snapshot = SimpleNamespace(modal_active=False, raw={"frontWindowIndex": 0},
                               windows=[], front_window=lambda: front)
    monkeypatch.setattr(native, "copy_progress_signature", lambda _snapshot: ("copying",))
    event = {"frontApp": "Mac OS Install", "modal": 0, "ticks": 100}
    assert native.post_start_state(snapshot, event) == "INSTALLER_PROGRESS"
    assert native.post_start_state(snapshot, None) == "AMBIGUOUS_AFTER_START"
    monkeypatch.setattr(native, "copy_progress_signature", lambda _snapshot: None)
    assert native.post_start_state(snapshot, None) == "AMBIGUOUS_AFTER_START"


@pytest.mark.skipif(not (Path(
    "/private/tmp/ns1151-native921-one-start.4463310ea/artifacts/"
    "installer-copy-observed-1-ui.json").is_file() and Path(
    "/tmp/ss-slots/slot0/runs/20260830-072121.99563/boot.log").is_file()),
    reason="authentic one-Start UI unavailable")
def test_authentic_finder_hidden_raw_and_app_log_reach_exact_label():
    raw = Path("/private/tmp/ns1151-native921-one-start.4463310ea/artifacts/"
               "installer-copy-observed-1-ui.json")
    boot = Path("/tmp/ss-slots/slot0/runs/20260830-072121.99563/boot.log")
    payload = json.loads(raw.read_text())
    # APP publication follows the first UIDUMP by one tick; the next zero-input
    # poll binds the retained raw structure to that organic Finder event.
    payload["ticks"] = 1876
    snapshot = Snapshot(payload)
    event = native.post_start_app_event(boot, snapshot, after_ticks=1838)
    assert event["line"] == (
        "[APP] frontApp='Finder' modal=0 win=0xaeb970 title='Mac OS 9.2.1' ticks=1875")
    assert native.post_start_state(snapshot, event) == \
        "FINDER_FRONT_WITH_INSTALLER_HIDDEN_AFTER_START"


def test_progress_app_selector_requires_modal_zero_and_correlated_pointer(
        monkeypatch, tmp_path):
    front = SimpleNamespace(is_dialog=False)
    snapshot = SimpleNamespace(raw={"ticks": 200}, front_window=lambda: front)
    event = {"frontApp": "Mac OS Install", "modal": 0, "ticks": 200}
    monkeypatch.setattr(native, "recent_modal_app_event",
                        lambda *_args, **kwargs: event if kwargs == {
                            "expected_app": "Mac OS Install", "expected_modal": 0,
                            "max_age_ticks": 300} else None)
    assert native.post_start_app_event(tmp_path / "boot.log", snapshot) == event


@pytest.mark.skipif(not Path(
    "/private/tmp/ns1151-native921-start-observer.a84f8b590/artifacts/"
    "installer-copy-observed-4-ui.json").is_file(),
    reason="banked 9.2.1 copy sheet unavailable")
def test_authentic_921_copy_sheet_binds_structure_and_pixels(tmp_path):
    root = Path("/private/tmp/ns1151-native921-start-observer.a84f8b590/artifacts")
    snapshot = Snapshot(json.loads((root / "installer-copy-observed-4-ui.json").read_text()))
    event = {"frontApp": "Mac OS Install", "modal": 1, "ticks": 1912}
    landmark = native.copy_sheet_landmark(
        snapshot, root / "installer-copy-observed-4.png", event)
    assert landmark["kind"] == "UPDATING_APPLE_HARD_DISK_DRIVERS"
    assert landmark["statusTextFromPixels"] == "Updating Apple hard disk drivers"
    assert landmark["etaTextFromPixels"].endswith("About 7 minutes")
    assert native.admitted_copy_sheet_landmark(
        snapshot, root / "installer-copy-observed-4.png", event, None) is None
    assert native.admitted_copy_sheet_landmark(
        snapshot, root / "installer-copy-observed-4.png", event,
        {"verdict": "VERIFIED_CONTROL", "ownedArtifacts": []}) is None

    moved = tmp_path / "moved.png"
    image = Image.open(root / "installer-copy-observed-4.png").convert("RGB")
    old = image.getpixel((200, 255))
    image.putpixel((200, 255), tuple(255 - channel for channel in old))
    image.save(moved)
    moved_landmark = native.copy_sheet_landmark(snapshot, moved, event)
    assert moved_landmark["barSha256"] != landmark["barSha256"]
    rows = []
    assert not native.advance_copy_sheet(rows, nonce="frame-1", ticks=1913, now=1.0,
                                         landmark=landmark, sample={"png": str(moved)})
    assert native.advance_copy_sheet(rows, nonce="frame-2", ticks=1933, now=11.0,
                                     landmark=moved_landmark, sample={"png": str(moved)})

    outside = tmp_path / "outside.png"
    image.putpixel((140, 225), (255, 0, 0))
    image.save(outside)
    assert native.copy_sheet_landmark(snapshot, outside, event) is None

    bad = copy.deepcopy(snapshot.raw)
    next(item for item in bad["windows"][1]["items"] if item.get("text") == "Start")[
        "enabled"] = True
    assert native.copy_sheet_landmark(Snapshot(bad), moved, event) is None

    for key, value in (("min", 1), ("min", True), ("max", 0), ("max", 32768),
                       ("max", False), ("value", -1), ("value", 396),
                       ("visible", False), ("source", "DITL")):
        invalid = copy.deepcopy(snapshot.raw)
        progress = invalid["windows"][0]["items"][1]["live"]
        progress[key] = value
        assert native.copy_sheet_landmark(Snapshot(invalid), moved, event) is None


def test_copy_sheet_requires_fresh_ten_second_bar_change():
    scale = {"min": 0, "value": 0, "max": 395}
    first = {"barSha256": "a", "controlRange": scale}
    changed = {"barSha256": "b", "controlRange": scale}
    rows = []
    assert not native.advance_copy_sheet(
        rows, nonce="one", ticks=100, now=1.0, landmark=first, sample={"ordinal": 1})
    assert not native.advance_copy_sheet(
        rows, nonce="two", ticks=101, now=10.9, landmark=changed, sample={"ordinal": 2})
    assert not native.advance_copy_sheet(
        rows, nonce="one", ticks=102, now=11.0, landmark=changed, sample={"ordinal": 2})
    assert not native.advance_copy_sheet(
        rows, nonce="two", ticks=100, now=11.0, landmark=changed, sample={"ordinal": 2})
    assert not native.advance_copy_sheet(
        rows, nonce="two", ticks=102, now=11.0, landmark=first, sample={"ordinal": 2})
    changed_scale = {"barSha256": "b",
                     "controlRange": {"min": 0, "value": 0, "max": 392}}
    scale_rows = list(rows)
    assert not native.advance_copy_sheet(
        scale_rows, nonce="two", ticks=102, now=11.0, landmark=changed_scale,
        sample={"ordinal": 2})
    assert len(scale_rows) == 1
    assert scale_rows[0]["landmark"]["controlRange"]["max"] == 392
    assert native.advance_copy_sheet(
        rows, nonce="two", ticks=102, now=11.0, landmark=changed, sample={"ordinal": 2})
    assert len(rows) == 2
    assert rows[1]["sample"] == {"ordinal": 2}


COPY_SHEET_SOURCE = Path(
    "/private/tmp/ns1151-native921-start-observer.a84f8b590/artifacts/"
    "inspect-installer-one-start-observer.json")


@pytest.mark.skipif(not (COPY_SHEET_SOURCE.is_file() and Path(
    "/tmp/ss-slots/slot0/runs/20260830-075640.17507/boot.log").is_file()),
                    reason="retained copy-sheet observer unavailable")
def test_copy_sheet_calibration_is_self_contained_and_mutation_invalidates(tmp_path):
    source_copy = tmp_path / "source.json"
    source_copy.write_bytes(COPY_SHEET_SOURCE.read_bytes())
    result = native.produce_copy_sheet_calibration(
        source_copy, native.COPY_SHEET_SOURCE_SHA256, tmp_path / "owned")
    receipt = Path(result["receiptPath"])
    assert native.recheck_copy_sheet_calibration(receipt, result["receiptSha256"])
    source_copy.unlink()
    assert native.recheck_copy_sheet_calibration(receipt, result["receiptSha256"])
    derived = json.loads(receipt.read_text())
    assert derived["verdict"] == "INCONCLUSIVE"
    assert derived["copySheetCalibration"]["verdict"] == \
        "VERIFIED_COPY_SHEET_CALIBRATION"
    assert [row["controlRange"]["max"]
            for row in derived["copySheetCalibration"]["controls"]] == [395, 392]
    assert derived["copySheetCalibration"]["nonClockPixelsEqual"] is True
    assert derived["sourceReceiptSha256"] == native.COPY_SHEET_SOURCE_SHA256
    assert derived["variationReceiptSha256"] == native.COPY_SHEET_SECOND_SHA256
    assert derived["copySheetCalibration"]["comparisonBox"] == [0, 20, 640, 480]
    for variation in (None, "0" * 64):
        changed = copy.deepcopy(derived)
        if variation is None:
            changed.pop("variationReceiptSha256")
        else:
            changed["variationReceiptSha256"] = variation
        changed_path = tmp_path / f"changed-{variation is None}.json"
        changed_path.write_text(json.dumps(changed, indent=2) + "\n")
        assert not native.recheck_copy_sheet_calibration(
            changed_path, native.sha256(changed_path))
    Path(derived["ownedArtifacts"][-1]["path"]).write_bytes(b"mutated")
    assert not native.recheck_copy_sheet_calibration(receipt, result["receiptSha256"])


@pytest.mark.skipif(not COPY_SHEET_SOURCE.is_file(),
                    reason="retained copy-sheet observer unavailable")
def test_copy_sheet_calibration_requires_exact_second_control(monkeypatch, tmp_path):
    monkeypatch.setattr(native, "COPY_SHEET_SECOND_SOURCE", tmp_path / "missing.json")
    with pytest.raises(OSError):
        native.produce_copy_sheet_calibration(
            COPY_SHEET_SOURCE, native.COPY_SHEET_SOURCE_SHA256, tmp_path / "missing-owned")
    second = tmp_path / "mutated-second.json"
    second.write_bytes(Path(
        "/private/tmp/ns1151-native921-start-observer.f8d52409f/artifacts/"
        "inspect-installer-one-start-observer.json").read_bytes() + b" ")
    monkeypatch.setattr(native, "COPY_SHEET_SECOND_SOURCE", second)
    with pytest.raises(native.JourneyError, match="second organic"):
        native.produce_copy_sheet_calibration(
            COPY_SHEET_SOURCE, native.COPY_SHEET_SOURCE_SHA256, tmp_path / "mutated-owned")
    altered = json.loads(Path(
        "/private/tmp/ns1151-native921-start-observer.f8d52409f/artifacts/"
        "inspect-installer-one-start-observer.json").read_text())
    altered["actions"]["retries"] = 1
    altered_path = tmp_path / "altered-contract.json"
    altered_path.write_text(json.dumps(altered, indent=2) + "\n")
    monkeypatch.setattr(native, "COPY_SHEET_SECOND_SOURCE", altered_path)
    monkeypatch.setattr(native, "COPY_SHEET_SECOND_SHA256", native.sha256(altered_path))
    with pytest.raises(native.JourneyError, match="semantic contract"):
        native.produce_copy_sheet_calibration(
            COPY_SHEET_SOURCE, native.COPY_SHEET_SOURCE_SHA256, tmp_path / "contract-owned")


def test_copy_sheet_candidate_resets_across_a_b_a():
    scale = {"min": 0, "value": 0, "max": 395}
    first = {"barSha256": "a", "controlRange": scale}
    changed = {"barSha256": "b", "controlRange": scale}
    rows = []
    native.advance_copy_sheet(rows, nonce="a1", ticks=1, now=0.0,
                              landmark=first, sample={"ordinal": 1})
    rows = []  # observer resets on every non-sheet/static-drift sample
    native.advance_copy_sheet(rows, nonce="a2", ticks=3, now=20.0,
                              landmark=changed, sample={"ordinal": 3})
    assert len(rows) == 1
    source = _native_all_source()
    assert "if sheet is None:\n            sheet_rows = []" in source


def test_sheet_dict_retention_key_is_hashable_stable_and_distinguishes_change():
    first = {"kind": "UPDATING_APPLE_HARD_DISK_DRIVERS",
             "controlRange": {"min": 0, "value": 0, "max": 392},
             "barSha256": "a"}
    same_different_order = {"barSha256": "a",
                            "controlRange": {"max": 392, "value": 0, "min": 0},
                            "kind": "UPDATING_APPLE_HARD_DISK_DRIVERS"}
    changed = copy.deepcopy(first)
    changed["barSha256"] = "b"
    first_key = native.retention_progress_key(first)
    assert isinstance(first_key, str)
    seen = {("INSTALLER_COPY_SHEET", first_key, "pixels-a")}
    assert ("INSTALLER_COPY_SHEET",
            native.retention_progress_key(same_different_order), "pixels-a") in seen
    assert ("INSTALLER_COPY_SHEET",
            native.retention_progress_key(changed), "pixels-a") not in seen
    assert first == {"kind": "UPDATING_APPLE_HARD_DISK_DRIVERS",
                     "controlRange": {"min": 0, "value": 0, "max": 392},
                     "barSha256": "a"}


@pytest.mark.parametrize("invalid", [
    {"value": float("nan")}, {"value": float("inf")},
    {"value": float("-inf")}, {"value": {1, 2}}, {"value": object()},
    {1: "integer-key"}, {"ok": {2: "nested-integer-key"}},
    {"ok": [{"valid": 1}, {3: "mixed-nested-key"}]},
])
def test_sheet_retention_key_rejects_noncanonical_values(invalid):
    with pytest.raises(native.JourneyError):
        native.retention_progress_key(invalid)


def test_sheet_retention_key_rejects_circular_containers():
    circular_list = []
    circular_list.append(circular_list)
    circular_dict = {"nested": {}}
    circular_dict["nested"]["root"] = circular_dict
    for invalid in (circular_list, circular_dict):
        with pytest.raises(native.JourneyError, match="cycle"):
            native.retention_progress_key(invalid)


def test_sheet_retention_a_b_a_keeps_original_evidence_and_records_return():
    sheet = {"kind": "copy", "controlRange": {"min": 0, "value": 0, "max": 392}}
    states = [("INSTALLER_COPY_SHEET", sheet), ("NO_STRUCTURED", None),
              ("INSTALLER_COPY_SHEET", sheet)]
    seen, transitions, retained = set(), [], []
    for ordinal, (state, evidence) in enumerate(states, 1):
        signature = (state, native.retention_progress_key(evidence), "same-pixels")
        state_changed = not transitions or transitions[-1]["state"] != state
        if state_changed or signature not in seen:
            seen.add(signature)
            retained.append({"ordinal": ordinal, "copySheetLandmark": evidence})
        if state_changed:
            transitions.append({"state": state, "sample": retained[-1]})
    assert [row["sample"]["ordinal"] for row in transitions] == [1, 2, 3]
    assert retained[0]["copySheetLandmark"] is sheet
    assert retained[2]["copySheetLandmark"] is sheet


def test_transition_retention_forces_fresh_sample_on_a_b_a():
    source = _native_all_source()
    branch = source[source.index("state_changed = not transitions"):
                    source.index("if state_changed:",
                                 source.index("state_changed = not transitions"))]
    assert "if state_changed or signature not in seen" in branch


ONE_START_CONTROL_BUNDLE = Path(
    "/private/tmp/ns1151-one-start-control-bundle.f238628c8/"
    "one-start-control-bundle.json")
ONE_START_CONTROL_SOURCE = Path(
    "/private/tmp/ns1151-native921-start-observer.4f1719b4c/artifacts/"
    "one-start-control-receipt.json")


@pytest.mark.skipif(not ONE_START_CONTROL_BUNDLE.is_file(),
                    reason="self-contained one-Start control unavailable")
def test_exact_one_start_bundle_is_owned_and_mutation_invalidates(tmp_path):
    bundle = native.validate_one_start_control_bundle(
        ONE_START_CONTROL_BUNDLE, native.ONE_START_CONTROL_BUNDLE_SHA256)
    assert len(bundle["snapshots"]) == 29
    artifacts = tmp_path / "artifacts"
    artifacts.mkdir()
    provenance = native.own_one_start_receipt(bundle, artifacts)
    assert native.recheck_owned_one_start(provenance)
    Path(provenance["ownedArtifacts"][-1]["path"]).write_bytes(b"mutated")
    assert not native.recheck_owned_one_start(provenance)


@pytest.mark.skipif(not ONE_START_CONTROL_SOURCE.is_file(),
                    reason="preserved one-Start owned closure unavailable")
def test_one_start_bundle_producer_survives_source_deletion_and_fails_mutation(tmp_path):
    source_root = tmp_path / "source"
    source_root.mkdir()
    for path in ONE_START_CONTROL_SOURCE.parent.glob("one-start-control-*"):
        shutil.copy2(path, source_root / path.name)
    result = native.produce_one_start_control_bundle(
        source_root / "one-start-control-receipt.json",
        native.ONE_START_RECEIPT_SHA256, tmp_path / "bundle")
    receipt = Path(result["receiptPath"])
    assert native.recheck_one_start_control_bundle(
        receipt, result["receiptSha256"], require_banked_sha=False)
    shutil.rmtree(source_root)
    assert native.recheck_one_start_control_bundle(
        receipt, result["receiptSha256"], require_banked_sha=False)
    payload = json.loads(receipt.read_text())
    for category in ("calibration-receipt.json", "prepress-png", "run-boot.log"):
        row = next(row for row in payload["ownedArtifacts"] if row["name"] == category)
        victim = Path(row["path"])
        original = victim.read_bytes()
        victim.write_bytes(original + b"tamper")
        assert not native.recheck_one_start_control_bundle(
            receipt, result["receiptSha256"], require_banked_sha=False)
        victim.write_bytes(original)


@pytest.mark.skipif(not ONE_START_CONTROL_SOURCE.is_file(),
                    reason="preserved one-Start owned closure unavailable")
def test_one_start_bundle_rejects_semantic_and_missing_source(tmp_path):
    source_root = tmp_path / "source"
    source_root.mkdir()
    for path in ONE_START_CONTROL_SOURCE.parent.glob("one-start-control-*"):
        shutil.copy2(path, source_root / path.name)
    source = source_root / "one-start-control-receipt.json"
    altered = json.loads(source.read_text())
    altered["actions"]["retries"] = 1
    assert not native._exact_one_start_contract(altered)
    missing = source_root / "one-start-control-run-boot.log"
    missing.unlink()
    with pytest.raises(FileNotFoundError):
        native.produce_one_start_control_bundle(
            source, native.ONE_START_RECEIPT_SHA256, tmp_path / "missing")


def test_observer_cli_and_branch_forbid_post_start_input():
    source = _native_all_source()
    assert 'parser.add_argument("--inspect-installer-start-observer"' in source
    branch = source[source.index("def observe_one_start_copy"):
                    source.index("def advance_held_post_convergence")]
    after_click = branch[branch.index("vnc.held_click_capture"):]
    assert ".click(" not in after_click
    assert "held_click_capture" not in after_click[len("vnc.held_click_capture"):]
    assert "keyPress" not in after_click
    assert "mouseMove" not in after_click
    assert '"startOrInstall": 1, "retries": 0' in after_click


def test_copy_io_remains_noncausal_without_ui_and_usb():
    result = native.copy_io_delta(_copy_summary(
        ata_write=20, ata_sec_wr=200, atapi_read12=5000, atapi_blocks=50000))
    assert result["verdict"] == "VERIFIED_COPY_IO"
    # The live arm labels this corroborative and gates promotion separately.
    source = _native_all_source()
    assert '"role": "CORROBORATIVE_ONLY"' in source
    assert 'ui_verdict == "VERIFIED_OBSERVED_COPY_PROGRESS"' in source
    assert 'usb_verdict == "VERIFIED"' in source


STAGE_TRANSITION_SOURCE = Path(
    "/private/tmp/ns1151-native921-start-observer.05351df0a/artifacts/"
    "inspect-installer-one-start-observer.json")


def _stage_transition_transitive_fixture_available():
    """Require the complete retained graph before exercising its custody path."""
    if not STAGE_TRANSITION_SOURCE.is_file():
        return False
    try:
        receipt = json.loads(STAGE_TRANSITION_SOURCE.read_text())
        observed = receipt["observed"]
        paths = [Path(sample[key]) for sample in observed
                 for key in ("rawUidump", "png", "text")]
        paths.extend((
            Path("/tmp/ss-slots/slot0/runs/20260830-091054.62842/boot.log"),
            Path(observed[0]["rawUidump"]).parent / "host-exclusive.json",
        ))
        for admission_name in ("preStartCalibrationAdmission",
                               "oneStartControlAdmission",
                               "copySheetCalibrationAdmission"):
            paths.extend(Path(row["path"]) for row in
                         receipt[admission_name]["ownedArtifacts"])
    except (OSError, IndexError, KeyError, TypeError, ValueError):
        return False
    return all(path.is_file() for path in paths)


def test_stage_transition_fixture_gate_rejects_empty_observed(monkeypatch, tmp_path):
    malformed = tmp_path / "stage-transition.json"
    malformed.write_text('{"observed": []}\n')
    monkeypatch.setattr(sys.modules[__name__], "STAGE_TRANSITION_SOURCE", malformed)
    assert _stage_transition_transitive_fixture_available() is False


@pytest.mark.skipif(not _stage_transition_transitive_fixture_available(),
                    reason="complete retained A/B/C transitive evidence unavailable")
def test_authentic_stage_transition_calibration_and_landmarks(tmp_path):
    receipt = json.loads(STAGE_TRANSITION_SOURCE.read_text())
    samples = receipt["observed"]
    a = samples[3]
    b = samples[4]
    c = samples[7]
    a_snap = Snapshot(json.loads(Path(a["rawUidump"]).read_text()))
    b_snap = Snapshot(json.loads(Path(b["rawUidump"]).read_text()))
    c_snap = Snapshot(json.loads(Path(c["rawUidump"]).read_text()))
    assert native.copy_sheet_landmark(a_snap, Path(a["png"]), a["appEvent"])[
        "controlRange"] == {"min": 0, "value": 0, "max": 395}
    worker = native.installer_worker_front_sheet_unobservable(b_snap)
    assert worker["kind"] == "INSTALLER_WORKER_FRONT_SHEET_UNOBSERVABLE"
    installing = native.installing_stage_landmark(c_snap, Path(c["png"]), c["appEvent"])
    assert installing["controlRange"] == {"min": 0, "value": 20, "max": 395}

    source = tmp_path / "source.json"
    source.write_bytes(STAGE_TRANSITION_SOURCE.read_bytes())
    result = native.produce_stage_transition_calibration(
        source, native.STAGE_TRANSITION_SOURCE_SHA256, tmp_path / "owned")
    bundle = Path(result["receiptPath"])
    assert native.recheck_stage_transition_calibration(
        bundle, result["receiptSha256"], banked=False)
    source.unlink()
    assert native.recheck_stage_transition_calibration(
        bundle, result["receiptSha256"], banked=False)
    derived = json.loads(bundle.read_text())
    assert derived["verdict"] == "INCONCLUSIVE"
    assert derived["actions"] == {"agree": 0, "disagree": 0,
                                  "startOrInstall": 0, "retries": 0}
    assert derived["stageCalibration"]["installingCandidate"]["controlRange"]["value"] == 20
    assert derived["stageCalibration"]["installerWorkerFrontSheetUnobservable"]

    victim = Path(derived["ownedArtifacts"][-1]["path"])
    victim.write_bytes(victim.read_bytes() + b"mutation")
    assert not native.recheck_stage_transition_calibration(
        bundle, result["receiptSha256"], banked=False)


def test_installing_progress_requires_continuous_same_scale_forward_epoch():
    base = {"kind": "INSTALLING_MAC_OS_9_2_1", "stageOrdinal": 2,
            "barSha256": "a", "dialogPtr": 1, "parentPtr": 2,
            "controlRange": {"min": 0, "value": 20, "max": 395}}
    later = copy.deepcopy(base)
    later["controlRange"]["value"] = 21
    later["barSha256"] = "b"
    rows = []
    assert not native.advance_installing_epoch(
        rows, nonce="c1", ticks=10, now=0.0, landmark=base, sample={"ordinal": 1})
    assert not native.advance_installing_epoch(
        rows, nonce="c2", ticks=11, now=9.9, landmark=later, sample={"ordinal": 2})
    assert native.advance_installing_epoch(
        rows, nonce="c2", ticks=12, now=10.0, landmark=later, sample={"ordinal": 2})

    changed_scale = copy.deepcopy(later)
    changed_scale["controlRange"]["max"] = 392
    scale_rows = [{"nonce": "c1", "ticks": 10, "monotonic": 0.0,
                   "landmark": base, "sample": {"ordinal": 1}}]
    assert not native.advance_installing_epoch(
        scale_rows, nonce="c3", ticks=13, now=20.0,
        landmark=changed_scale, sample={"ordinal": 3})
    assert len(scale_rows) == 1
    assert scale_rows[0]["landmark"]["controlRange"]["max"] == 392

    for mutation in ("value-only", "bar-only", "stage-only", "static"):
        candidate = copy.deepcopy(base)
        if mutation == "value-only":
            candidate["controlRange"]["value"] = 21
        elif mutation == "bar-only":
            candidate["barSha256"] = "b"
        elif mutation == "stage-only":
            candidate["stageOrdinal"] = 3
        rows = []
        native.advance_installing_epoch(rows, nonce="one", ticks=1, now=0.0,
                                        landmark=base, sample={"ordinal": 1})
        assert not native.advance_installing_epoch(
            rows, nonce="two", ticks=2, now=20.0,
            landmark=candidate, sample={"ordinal": 2})


def test_installing_epoch_cannot_stitch_across_worker_b():
    first = {"kind": "INSTALLING_MAC_OS_9_2_1", "stageOrdinal": 2,
             "barSha256": "a", "dialogPtr": 1, "parentPtr": 2,
             "controlRange": {"min": 0, "value": 20, "max": 395}}
    later = copy.deepcopy(first)
    later["barSha256"] = "b"
    rows = []
    native.advance_installing_epoch(rows, nonce="c1", ticks=10, now=0.0,
                                    landmark=first, sample={"ordinal": 1})
    rows = []  # exact worker-B/non-C state resets continuity in the observer
    assert not native.advance_installing_epoch(
        rows, nonce="c2", ticks=20, now=20.0, landmark=later, sample={"ordinal": 3})
    assert len(rows) == 1
    source = _native_all_source()
    assert "if installing is None:\n            installing_rows = []" in source


def test_observed_copy_checkpoint_is_scoped_and_terminal_actions_remain_forbidden():
    source = _native_all_source()
    branch = source[source.index("def observe_one_start_copy"):
                    source.index("def advance_held_post_convergence")]
    assert "freeze_observed_progress_once(" in branch
    assert '"verdict": "VERIFIED_OBSERVED_COPY_PROGRESS"' in source
    assert '"installCompletion": "UNMEASURED"' in branch
    assert '"verdict": "CANDIDATE_TERMINAL_UI"' in branch
    assert "forward_watchdog_seconds: float = 300.0" in branch
    after_start = branch[branch.index("vnc.held_click_capture"):]
    assert ".click(" not in after_start
    assert "keyPress" not in after_start


def test_observed_copy_checkpoint_is_one_shot_and_detached(tmp_path):
    rows = [{"nonce": "one", "landmark": {"controlRange": {"value": 20}}},
            {"nonce": "two", "landmark": {"controlRange": {"value": 21}}}]
    banked = native.bank_observed_copy_checkpoint(tmp_path, rows)
    original_sha = banked["sha256"]
    rows.append({"nonce": "three", "landmark": {"controlRange": {"value": 22}}})
    rows[0]["landmark"]["controlRange"]["value"] = 999
    assert native.sha256(Path(banked["path"])) == original_sha
    assert len(banked["receipt"]["rows"]) == 2
    assert banked["receipt"]["rows"][0]["landmark"]["controlRange"]["value"] == 20
    same = native.freeze_observed_progress_once(tmp_path, banked, rows)
    assert same is banked
    assert native.sha256(Path(banked["path"])) == original_sha
    with pytest.raises(FileExistsError):
        native.bank_observed_copy_checkpoint(tmp_path, rows)


def test_static_authenticated_frame_does_not_refresh_forward_watchdog():
    assert native.forward_watchdog_mark(100.0, 200.0, authenticated=False) == 100.0
    assert native.forward_watchdog_mark(100.0, 200.0, authenticated=True) == 200.0


def test_stage_transition_rechecker_rejects_name_and_chronology_drift(tmp_path):
    source = Path("/private/tmp/ns1151-stage-transition-calibration.prototype3/"
                  "stage-transition-calibration.json")
    if not source.is_file():
        pytest.skip("prototype3 stage bundle unavailable")
    original = json.loads(source.read_text())
    for label, alter in (
            ("missing", lambda rows: rows.pop()),
            ("duplicate", lambda rows: rows.append(copy.deepcopy(rows[-1]))),
            ("renamed", lambda rows: rows[-1].update(name="renamed"))):
        changed = copy.deepcopy(original)
        alter(changed["ownedArtifacts"])
        path = tmp_path / f"{label}.json"
        path.write_text(json.dumps(changed, indent=2) + "\n")
        assert not native.recheck_stage_transition_calibration(
            path, native.sha256(path), banked=False)

    changed = copy.deepcopy(original)
    boot_row = next(row for row in changed["ownedArtifacts"]
                    if row["name"] == "run-boot.log")
    boot = tmp_path / "boot.log"
    boot.write_text("[APP] frontApp='Finder' modal=0 win=0x0 title='' ticks=2000\n")
    boot_row["path"] = str(boot)
    boot_row["identity"] = native.immutable_file_identity(boot)
    path = tmp_path / "broken-chronology.json"
    path.write_text(json.dumps(changed, indent=2) + "\n")
    assert not native.recheck_stage_transition_calibration(
        path, native.sha256(path), banked=False)


@pytest.mark.skipif(not PRESTART_CALIBRATION.is_file(),
                    reason="banked preStart calibration unavailable")
def test_one_start_timeout_is_retained_without_retry_or_authentic_shutdown(
        monkeypatch, tmp_path):
    receipt = json.loads(PRESTART_CALIBRATION.read_text())
    rows = {row["name"]: row for row in receipt["ownedArtifacts"]}
    snapshots = [Snapshot(json.loads(Path(rows[f"candidate-frame-{n}.json"]["path"]).read_text()))
                 for n in (1, 2)]
    pngs = [Path(rows[f"candidate-frame-{n}.png"]["path"]) for n in (1, 2)]
    prestart = [(snapshots[n].nonce, snapshots[n].raw["ticks"], snapshots[n],
                 native.PRESTART_CROPS, str(CURSOR_REFERENCE)) for n in range(2)]
    bundle = native.validate_prestart_calibration_bundle(
        PRESTART_CALIBRATION, native.PRESTART_CALIBRATION_SHA256)
    artifacts = tmp_path / "artifacts"
    artifacts.mkdir()
    provenance = native.own_prestart_calibration_bundle(bundle, artifacts)

    class Client:
        def mouseMove(self, _x, _y): pass

    class Vnc:
        def __init__(self): self._client, self.actions, self.captures = Client(), 0, 0
        def capture(self, path):
            source = CURSOR_PREPRESS if self.captures == 0 else pngs[0]
            Path(path).write_bytes(source.read_bytes()); self.captures += 1
        def held_click_capture(self, _x, _y, path, *, settle, hold):
            assert (settle, hold) == (0.0, 0.35)
            self.actions += 1
            self.capture(path)

    class Proc:
        def __init__(self): self.done = False
        def terminate(self): self.done = True
        def wait(self, timeout): return 0
        def poll(self): return 0 if self.done else None

    prepress = _snapshot_with_identity(snapshots[1], "fresh-timeout", 1700)
    monkeypatch.setattr(native.uidump, "snapshot", lambda *_args, **_kwargs: prepress)
    monkeypatch.setattr(native.time, "sleep", lambda _seconds: None)
    monkeypatch.setattr(native, "recent_modal_app_event", lambda *_args, **_kwargs:
                        {"frontApp": "Mac OS Install", "modal": 0, "ticks": 1700})
    boot = tmp_path / "boot.log"
    boot.write_text(_copy_summary(ata_write=4, ata_sec_wr=11,
                                  atapi_read12=2202, atapi_blocks=12712))
    vnc = Vnc()
    result = native.observe_one_start_copy(
        vnc, tmp_path / "ui", Proc(), artifacts, boot, prestart, provenance,
        observation_seconds=0.0)
    assert vnc.actions == 1
    assert result["observationOutcome"] == "bounded-timeout"
    assert result["stableProgress"]["count"] == 0
    assert result["copyPhase"]["verdict"] == "INCONCLUSIVE"
    assert result["deviceDelta"]["verdict"] == "INCONCLUSIVE"
    assert result["actions"]["retries"] == 0
    assert result["shutdown"]["authenticPowerdown"] is False


@pytest.mark.skipif(not PRESTART_CALIBRATION.is_file(),
                    reason="banked preStart calibration unavailable")
@pytest.mark.parametrize(("nonce", "ticks"), (("b658da2c", 1700),
                                               ("new-but-regressed", 1606)))
def test_one_start_stale_prepress_fails_before_click(
        monkeypatch, tmp_path, nonce, ticks):
    receipt = json.loads(PRESTART_CALIBRATION.read_text())
    rows = {row["name"]: row for row in receipt["ownedArtifacts"]}
    snapshots = [Snapshot(json.loads(Path(rows[f"candidate-frame-{n}.json"]["path"]).read_text()))
                 for n in (1, 2)]
    png = CURSOR_REFERENCE
    prestart = [(snapshots[n].nonce, snapshots[n].raw["ticks"], snapshots[n],
                 native.PRESTART_CROPS, str(png)) for n in range(2)]
    bundle = native.validate_prestart_calibration_bundle(
        PRESTART_CALIBRATION, native.PRESTART_CALIBRATION_SHA256)
    artifacts = tmp_path / "artifacts"
    artifacts.mkdir()
    provenance = native.own_prestart_calibration_bundle(bundle, artifacts)

    class Client:
        def mouseMove(self, _x, _y): pass

    class Vnc:
        def __init__(self): self._client, self.actions = Client(), 0
        def capture(self, path): Path(path).write_bytes(CURSOR_PREPRESS.read_bytes())
        def held_click_capture(self, *_args, **_kwargs): self.actions += 1

    stale = _snapshot_with_identity(snapshots[1], nonce, ticks)
    monkeypatch.setattr(native.uidump, "snapshot", lambda *_args, **_kwargs: stale)
    monkeypatch.setattr(native.time, "sleep", lambda _seconds: None)
    monkeypatch.setattr(native, "recent_modal_app_event", lambda *_args, **_kwargs:
                        {"frontApp": "Mac OS Install", "modal": 0, "ticks": 1700})
    vnc = Vnc()
    with pytest.raises(native.JourneyError, match="fresh Start prepress"):
        native.observe_one_start_copy(
            vnc, tmp_path / "ui", SimpleNamespace(), artifacts,
            tmp_path / "boot.log", prestart, provenance)
    assert vnc.actions == 0


def test_disagree_verified_control_requires_exact_welcome_contract():
    def rect(left, top, right, bottom):
        return SimpleNamespace(left=left, top=top, right=right, bottom=bottom)
    buttons = [
        SimpleNamespace(index=2, text="Go Back", enabled=False, actionable=False,
                        live_state="live", hidden=False,
                        rect=rect(368, 374, 458, 394), type="button"),
        SimpleNamespace(index=3, text="Continue", enabled=True, actionable=True,
                        live_state="live", hidden=False,
                        rect=rect(470, 374, 560, 394), type="button")]
    front = SimpleNamespace(title="Install Mac OS 9.2.1", active=True, visible=True,
                            is_dialog=False, content_bounds=rect(66, 108, 572, 406),
                            struct_bounds=rect(60, 86, 579, 413), items=buttons)
    snapshot = SimpleNamespace(modal_active=False, front_window=lambda: front)
    crops = {"header":
        "b5b8a17842019548e7ae2c32f2a23364503350a051fb3b406f828e09f204bc17",
        "welcomeContent":
        "35e361c1f0d2ab4423ce9968e3b2269c35a4e8f87e3ecd4d72af42352a52190b"}
    kwargs = dict(installer_title="Install Mac OS 9.2.1",
                  expected_parent_ptr="0xed4b980", actual_parent_ptr="0xed4b980",
                  crop_hashes=crops, installer_menu=True)
    assert native.exact_921_welcome(snapshot, **kwargs)
    assert not native.exact_921_welcome(
        snapshot, **{**kwargs, "actual_parent_ptr": "0xdeadbeef"})
    buttons[0].actionable = True
    assert not native.exact_921_welcome(snapshot, **kwargs)


def test_one_retained_sample_manifest_does_not_claim_first_and_last():
    one = native.retained_sample_truth([{"nonce": "n1"}])
    assert one == {"samples": [{"nonce": "n1"}], "sampleCount": 1,
                   "firstAndLastRetained": False}
    two = native.retained_sample_truth([{"nonce": "n1"}, {"nonce": "n2"}])
    assert two["sampleCount"] == 2 and two["firstAndLastRetained"] is True


def test_usb_transition_parser_binds_complete_final_summary():
    text = ("noise\n[USB-HID] address=56 configured=1 protocol=report reports=18 "
            "units={in=905 out=682 superseded=223} clamped=3 "
            "button-transitions={in=8 out=8 coalesced=0 overflow=0} "
            "host={selected=1 motion=12 buttons=8 lock-failures=0}\n")
    assert native.parse_usb_button_transitions(text) == {
        "in": 8, "out": 8, "coalesced": 0, "overflow": 0,
        "hostSelected": 1, "hostMotion": 12, "hostButtons": 8,
        "hostLockFailures": 0}
    assert native.EXACT_ZERO_ACTION_USB == {
        "in": 8, "out": 8, "coalesced": 0, "overflow": 0,
        "hostSelected": 1, "hostMotion": 12, "hostButtons": 8,
        "hostLockFailures": 0}


@pytest.mark.parametrize("text", [
    "",
    ("[USB-HID] button-transitions={in=8 out=8 coalesced=0 overflow=0} "
     "host={selected=1 motion=12 buttons=8 lock-failures=0}\n") * 2,
])
def test_usb_transition_parser_rejects_missing_or_duplicate_summary(text):
    with pytest.raises(native.JourneyError, match="exactly one final USB"):
        native.parse_usb_button_transitions(text)


def test_held_usb_delta_requires_exact_one_host_action():
    before = {"in": 8, "out": 8, "coalesced": 0, "overflow": 0,
              "hostSelected": 1, "hostMotion": 12, "hostButtons": 8,
              "hostLockFailures": 0}
    after = {**before, "in": 10, "out": 10, "hostMotion": 13,
             "hostButtons": 10}
    delta = native.validate_single_usb_button_transition(before, after)
    assert delta["in"] == delta["out"] == delta["hostButtons"] == 2
    for bad in ({**after, "in": 9}, {**after, "coalesced": 1},
                {**after, "hostLockFailures": 1}, {**after, "hostButtons": 9}):
        with pytest.raises(native.JourneyError):
            native.validate_single_usb_button_transition(before, bad)


def zero_action_usb_text():
    return ("[USB-HID] address=56 configured=1 protocol=report reports=18 "
            "units={in=905 out=682 superseded=223} clamped=3 "
            "button-transitions={in=8 out=8 coalesced=0 overflow=0} "
            "host={selected=1 motion=12 buttons=8 lock-failures=0}\n")


def test_license_decision_receipt_accepts_nested_verified_top_inconclusive(tmp_path):
    path = tmp_path / "decision.json"
    baseline = native.write_owned_usb_baseline(
        zero_action_usb_text().encode(), tmp_path / "license-decision-usb-baseline.log")
    receipt = {
        "verdict": "INCONCLUSIVE", "scope": "installer-license-decision-frontier",
        "guestRelease": "921",
        "source": {"sha256": native.guest_release("921").iso_sha256,
                   "unchanged": True},
        "licenseDecisionFrontier": {
            "verdict": "VERIFIED", "consecutiveIdenticalState": True,
            "cropHashes": {
                "header": "f20ac6806fa155dcb1e5cb1eb7786ced275e4749f469b3c913023f4785e580a0",
                "page": "7ddcbdd6252d7ae3b489a75a229f05ea31743636f9b4a06e0b79f7201f16196c"},
            "controls": [["Agree", True, "live", False],
                         ["Disagree", True, "live", False]],
            "licenseContinueActions": 1, "agreeActions": 0, "disagreeActions": 0,
            "modalMethods": {
                "aggregateModalActive": False, "nestedCorroboration": True,
                "observerDisagreement": True,
                "frontWindow": {"ptr": "0x0ed2e8a0",
                                "blankTitleDialogActiveVisible": True},
                "backgroundInstallerDisabled": True,
                "bootLogAppEvent": {"frontApp": "Mac OS Install", "modal": 1,
                                    "window": "0xed2e8a0",
                                    "ageTicks": 64},
            },
        },
        "usbBaselineEvidence": baseline,
    }
    path.write_text(json.dumps(receipt))
    assert native.validate_license_decision_receipt(
        path, native.guest_release("921"))["verdict"] == "INCONCLUSIVE"


def test_legacy_license_decision_receipt_without_owned_usb_is_rejected(tmp_path):
    path = tmp_path / "decision.json"
    path.write_text(json.dumps({"verdict": "INCONCLUSIVE"}))
    with pytest.raises(native.JourneyError):
        native.validate_license_decision_receipt(path, native.guest_release("921"))


def test_owned_usb_baseline_survives_source_deletion_and_detects_mutation(tmp_path):
    source = tmp_path / "prunable-boot.log"
    source.write_text(zero_action_usb_text())
    owned = tmp_path / "owned.log"
    evidence = native.write_owned_usb_baseline(source.read_bytes(), owned)
    source.unlink()
    assert native.validate_owned_usb_baseline(
        owned, evidence["ownedIdentity"], native.EXACT_ZERO_ACTION_USB)["status"] == "VERIFIED"
    owned.write_text(zero_action_usb_text() + "mutation\n")
    assert native.validate_owned_usb_baseline(
        owned, evidence["ownedIdentity"], native.EXACT_ZERO_ACTION_USB)["status"] == "INVALID"


def test_zero_action_producer_creates_durable_evidence_before_receipt(tmp_path):
    boot_log = tmp_path / "boot.log"
    boot_log.write_text(zero_action_usb_text())
    artifacts = tmp_path / "artifacts"
    artifacts.mkdir()
    evidence = native.produce_license_decision_usb_evidence(boot_log, artifacts)
    receipt = {"scope": "installer-license-decision-frontier",
               "usbBaselineEvidence": evidence}
    receipt_path = artifacts / "inspect-installer-license-decision.json"
    receipt_path.write_text(json.dumps(receipt) + "\n")
    loaded = json.loads(receipt_path.read_text())
    assert loaded["usbBaselineEvidence"]["parsedTuple"] == native.EXACT_ZERO_ACTION_USB
    assert Path(loaded["usbBaselineEvidence"]["ownedPath"]).is_file()
    source = Path(native.__file__).read_text()
    producer = source[source.index('"scope": "installer-license-decision-frontier"') - 1800:
                      source.index('"scope": "installer-license-decision-frontier"') + 200]
    assert producer.index("produce_license_decision_usb_evidence") < producer.index("receipt = {")


def test_installer_source_transition_is_release_scoped():
    source = Path(installer.__file__).read_text()
    assert 'source_volume_title: str = "Mac OS 9.2.2"' in source
    assert 'front.title == source_volume_title' in source
    assert "any different installer state remains an" in source


def test_classic_initialization_button_is_held_across_guest_input_polls():
    calls = []
    button = SimpleNamespace(
        type="button", text="Initialize", enabled=True,
        rect=SimpleNamespace(center=(451, 231)),
    )
    dialog = SimpleNamespace(title="PACK2DLOG", items=[button])
    snap = SimpleNamespace(clickable=lambda candidate: candidate is dialog)
    vnc = SimpleNamespace(held_click=lambda x, y: calls.append((x, y)))

    installer.held_click_dialog_item(vnc, snap, dialog, text="Initialize")

    assert calls == [(451, 231)]


def test_packaged_install_storage_profile_is_forwarded_to_emulator(monkeypatch, tmp_path):
    monkeypatch.setenv("NS_E2E_STORAGE_IO_PROFILE", "1")
    assert installer.launch_overlays(tmp_path)["NS_STORAGE_IO_PROFILE"] == "1"


def test_combined_guest_eject_accepts_only_new_marker_and_counter():
    before = "boot\n[ATAPI-MEDIA] guest-ejected\n"
    installer.require_new_guest_eject(
        before + "[ATAPI-MEDIA] guest-ejected\n", len(before), 2, 3,
    )


@pytest.mark.parametrize("suffix,ejects_after", [
    ("", 3),  # A marker from before Command-E cannot supply acceptance.
    ("[ATAPI-MEDIA] guest-ejected\n", 2),  # A marker without its counter cannot replace ownership.
])
def test_combined_guest_eject_no_forge_controls(suffix, ejects_after):
    before = "boot\n[ATAPI-MEDIA] guest-ejected\n"
    with pytest.raises(installer.siliconsheep.AcceptanceError):
        installer.require_new_guest_eject(before + suffix, len(before), 2, ejects_after)


def test_packaged_install_storage_profile_is_default_off(monkeypatch, tmp_path):
    monkeypatch.delenv("NS_E2E_STORAGE_IO_PROFILE", raising=False)
    assert "NS_STORAGE_IO_PROFILE" not in installer.launch_overlays(tmp_path)


def test_packaged_install_ui_auth_does_not_drag_in_the_census(monkeypatch, tmp_path):
    # #2249: UI-AUTH arms on its own; the census would also arm a JIT chain break.
    monkeypatch.setenv("NS_E2E_INSTALL_UI_AUTH", "1")
    overlays = installer.launch_overlays(tmp_path)
    assert overlays["NS_UI_AUTH"] == "1"
    assert "NS_VM_SELECTOR_CENSUS" not in overlays


def test_packaged_install_ui_auth_is_default_off(monkeypatch, tmp_path):
    monkeypatch.delenv("NS_E2E_INSTALL_UI_AUTH", raising=False)
    overlays = installer.launch_overlays(tmp_path)
    assert "NS_UI_AUTH" not in overlays
    assert "NS_VM_SELECTOR_CENSUS" not in overlays


def test_packaged_install_idle_stat_requires_explicit_overlay(monkeypatch, tmp_path):
    monkeypatch.setenv("NS_IDLE_STAT", "1")
    monkeypatch.delenv("NS_E2E_INSTALL_IDLE_STAT", raising=False)
    assert "NS_IDLE_STAT" not in installer.launch_overlays(tmp_path)
    monkeypatch.setenv("NS_E2E_INSTALL_IDLE_STAT", "0")
    assert "NS_IDLE_STAT" not in installer.launch_overlays(tmp_path)
    monkeypatch.setenv("NS_E2E_INSTALL_IDLE_STAT", "1")
    assert installer.launch_overlays(tmp_path)["NS_IDLE_STAT"] == "1"


def test_packaged_install_atapi_dma_overlay_is_explicit_override(monkeypatch, tmp_path):
    # Packet DMA is default on in the emulator; the overlay only forces an arm.
    monkeypatch.setenv("NS_M18_ATAPI_DMA", "1")
    monkeypatch.delenv("NS_E2E_INSTALL_ATAPI_DMA", raising=False)
    assert "NS_M18_ATAPI_DMA" not in installer.launch_overlays(tmp_path)
    monkeypatch.setenv("NS_E2E_INSTALL_ATAPI_DMA", "0")
    assert installer.launch_overlays(tmp_path)["NS_M18_ATAPI_DMA"] == "0"
    monkeypatch.setenv("NS_E2E_INSTALL_ATAPI_DMA", "1")
    assert installer.launch_overlays(tmp_path)["NS_M18_ATAPI_DMA"] == "1"


def test_packaged_install_psn_fix_overlay_is_explicit_override(monkeypatch, tmp_path):
    # #3245: the emulator default is on; the overlay only names an arm for a matched pair, and
    # an ambient emulator variable never crosses the packaged launch boundary by itself.
    monkeypatch.setenv("NS_NW_INSTALLER_PSN_FIX", "0")
    monkeypatch.delenv("NS_E2E_INSTALL_PSN_FIX", raising=False)
    assert "NS_NW_INSTALLER_PSN_FIX" not in installer.launch_overlays(tmp_path)
    monkeypatch.setenv("NS_E2E_INSTALL_PSN_FIX", "yes")
    assert "NS_NW_INSTALLER_PSN_FIX" not in installer.launch_overlays(tmp_path)
    monkeypatch.setenv("NS_E2E_INSTALL_PSN_FIX", "0")
    assert installer.launch_overlays(tmp_path)["NS_NW_INSTALLER_PSN_FIX"] == "0"
    monkeypatch.setenv("NS_E2E_INSTALL_PSN_FIX", "1")
    assert installer.launch_overlays(tmp_path)["NS_NW_INSTALLER_PSN_FIX"] == "1"
    # Target boots of the journey carry the same arm.
    overlays = installer.launch_overlays(tmp_path, failure_evidence=tmp_path,
                                         evidence_image=installer.target_exit_ram_image(
                                             "restored-target"))
    assert overlays["NS_NW_INSTALLER_PSN_FIX"] == "1"


def test_packaged_install_key_trace_requires_explicit_overlay(monkeypatch, tmp_path):
    monkeypatch.setenv("NS_ADB_KEY_TRACE", "1")
    monkeypatch.setenv("NS_VNC_INPUT_TRACE", "1")
    monkeypatch.delenv("NS_E2E_INSTALL_KEY_TRACE", raising=False)
    overlays = installer.launch_overlays(tmp_path)
    assert "NS_ADB_KEY_TRACE" not in overlays and "NS_VNC_INPUT_TRACE" not in overlays
    monkeypatch.setenv("NS_E2E_INSTALL_KEY_TRACE", "1")
    overlays = installer.launch_overlays(tmp_path)
    assert overlays["NS_ADB_KEY_TRACE"] == "1" and overlays["NS_VNC_INPUT_TRACE"] == "1"


def test_packaged_install_pm4_overrun_map_requires_explicit_overlay(monkeypatch, tmp_path):
    monkeypatch.setenv("NS_ATI_PM4_OVERRUN_MAP", "1")
    monkeypatch.delenv("NS_E2E_INSTALL_ATI_PM4_OVERRUN_MAP", raising=False)
    assert "NS_ATI_PM4_OVERRUN_MAP" not in installer.launch_overlays(tmp_path)
    monkeypatch.setenv("NS_E2E_INSTALL_ATI_PM4_OVERRUN_MAP", "0")
    assert "NS_ATI_PM4_OVERRUN_MAP" not in installer.launch_overlays(tmp_path)
    monkeypatch.setenv("NS_E2E_INSTALL_ATI_PM4_OVERRUN_MAP", "1")
    assert installer.launch_overlays(tmp_path)["NS_ATI_PM4_OVERRUN_MAP"] == "1"
    # The post-install target boundaries pass failure evidence too (#2502).
    overlays = installer.launch_overlays(tmp_path, failure_evidence=tmp_path,
                                         evidence_image=installer.target_exit_ram_image(
                                             "restored-target"))
    assert overlays["NS_ATI_PM4_OVERRUN_MAP"] == "1"


def test_packaged_install_fatal_map_requires_explicit_overlay(monkeypatch, tmp_path):
    monkeypatch.setenv("NS_JIT_FATAL_MAP", "1")
    monkeypatch.delenv("NS_E2E_INSTALL_JIT_FATAL_MAP", raising=False)
    assert "NS_JIT_FATAL_MAP" not in installer.launch_overlays(tmp_path)
    monkeypatch.setenv("NS_E2E_INSTALL_JIT_FATAL_MAP", "0")
    assert "NS_JIT_FATAL_MAP" not in installer.launch_overlays(tmp_path)
    monkeypatch.setenv("NS_E2E_INSTALL_JIT_FATAL_MAP", "1")
    assert installer.launch_overlays(tmp_path)["NS_JIT_FATAL_MAP"] == "1"


def test_packaged_install_gap_target_requires_exact_overlay(monkeypatch, tmp_path):
    monkeypatch.setenv("NS_JIT_GAP_TARGET_ONCE", "1")
    monkeypatch.delenv("NS_E2E_INSTALL_JIT_GAP_TARGET_ONCE", raising=False)
    assert "NS_JIT_GAP_TARGET_ONCE" not in installer.launch_overlays(tmp_path)
    for value in ("0", "2", "true"):
        monkeypatch.setenv("NS_E2E_INSTALL_JIT_GAP_TARGET_ONCE", value)
        assert "NS_JIT_GAP_TARGET_ONCE" not in installer.launch_overlays(tmp_path)
    monkeypatch.setenv("NS_E2E_INSTALL_JIT_GAP_TARGET_ONCE", "1")
    assert installer.launch_overlays(tmp_path)["NS_JIT_GAP_TARGET_ONCE"] == "1"


def test_packaged_install_pointer_chase_requires_exact_overlay(monkeypatch, tmp_path):
    monkeypatch.setenv("NS_JIT_POINTER_CHASE_ONCE", "1")
    monkeypatch.setenv("NS_TERM_DUMP", "1")
    monkeypatch.delenv("NS_E2E_INSTALL_JIT_POINTER_CHASE_ONCE", raising=False)
    assert all(key not in installer.launch_overlays(tmp_path)
               for key in ("NS_JIT_POINTER_CHASE_ONCE", "NS_TERM_DUMP"))
    for value in ("0", "2", "true"):
        monkeypatch.setenv("NS_E2E_INSTALL_JIT_POINTER_CHASE_ONCE", value)
        assert all(key not in installer.launch_overlays(tmp_path)
                   for key in ("NS_JIT_POINTER_CHASE_ONCE", "NS_TERM_DUMP"))
    monkeypatch.setenv("NS_E2E_INSTALL_JIT_POINTER_CHASE_ONCE", "1")
    overlays = installer.launch_overlays(tmp_path)
    assert overlays["NS_JIT_POINTER_CHASE_ONCE"] == "1"
    assert overlays["NS_TERM_DUMP"] == "1"


TARGET_ENTRY_SIGNATURE = (
    "0x7c0802a6,0x93e1fffc,0x90010008,0x9421ffc0,0x39200000,"
    "0x7c7f1b78,0x809f0000,0x2c040000,0x40820020"
)


def test_packaged_install_target_entry_requires_explicit_complete_arm(monkeypatch, tmp_path):
    for key in ("NS_JIT_TARGET_WORDS", "NS_JIT_TARGET_WORDS_FOLLOW",
                "NS_JIT_TARGET_WORDS_QUIET", "NS_JIT_TARGET_WORDS_ENTRY_RING"):
        monkeypatch.setenv(key, "ambient-value")
    overlays = installer.launch_overlays(tmp_path)
    assert all(key not in overlays for key in (
        "NS_JIT_TARGET_WORDS", "NS_JIT_TARGET_WORDS_FOLLOW",
        "NS_JIT_TARGET_WORDS_QUIET", "NS_JIT_TARGET_WORDS_ENTRY_RING"))
    monkeypatch.setenv("NS_E2E_INSTALL_JIT_TARGET_WORDS_SIGNATURE", TARGET_ENTRY_SIGNATURE)
    with pytest.raises(installer.siliconsheep.AcceptanceError, match="explicit QUIET"):
        installer.launch_overlays(tmp_path)
    monkeypatch.setenv("NS_E2E_INSTALL_JIT_TARGET_WORDS_QUIET", "1")
    with pytest.raises(installer.siliconsheep.AcceptanceError, match="ENTRY_RING=1"):
        installer.launch_overlays(tmp_path)
    monkeypatch.setenv("NS_E2E_INSTALL_JIT_TARGET_WORDS_ENTRY_RING", "1")
    overlays = installer.launch_overlays(tmp_path)
    assert {key: overlays[key] for key in (
        "NS_JIT_TARGET_WORDS", "NS_JIT_TARGET_WORDS_FOLLOW",
        "NS_JIT_TARGET_WORDS_QUIET", "NS_JIT_TARGET_WORDS_ENTRY_RING",
    )} == {
        "NS_JIT_TARGET_WORDS": TARGET_ENTRY_SIGNATURE,
        "NS_JIT_TARGET_WORDS_FOLLOW": "0",
        "NS_JIT_TARGET_WORDS_QUIET": "1",
        "NS_JIT_TARGET_WORDS_ENTRY_RING": "1",
    }


@pytest.mark.parametrize("signature", [
    "0x809f0000",  # A short prologue can collide in an installer process.
    ",".join(["0x809f0000"] * 17),
    TARGET_ENTRY_SIGNATURE.replace("0x809f0000", "809f0000"),
    TARGET_ENTRY_SIGNATURE.replace("0x809f0000", "0xzzzzzzzz"),
])
def test_packaged_install_target_entry_rejects_unbounded_or_invalid_signature(
    monkeypatch, tmp_path, signature,
):
    monkeypatch.setenv("NS_E2E_INSTALL_JIT_TARGET_WORDS_SIGNATURE", signature)
    monkeypatch.setenv("NS_E2E_INSTALL_JIT_TARGET_WORDS_QUIET", "1")
    monkeypatch.setenv("NS_E2E_INSTALL_JIT_TARGET_WORDS_ENTRY_RING", "1")
    with pytest.raises(installer.siliconsheep.AcceptanceError, match="9..16"):
        installer.launch_overlays(tmp_path)


def test_packaged_install_operand_arm_forwards_exact_block_and_pc(monkeypatch, tmp_path):
    monkeypatch.setenv("NS_E2E_INSTALL_JIT_INTERP_RANGE", "0044de10-0044de48")
    monkeypatch.setenv("NS_E2E_INSTALL_DECODE_TRACE_PC", "0044de3c")
    overlays = installer.launch_overlays(tmp_path)
    assert overlays["NS_JIT_INTERP_RANGE"] == "0044de10-0044de48"
    assert overlays["NS_M18_DECODE_TRACE"] == "0x0044de3c:r7,r10,r9"


def test_packaged_install_operand_arm_is_default_off_even_with_ambient_flags(
    monkeypatch, tmp_path,
):
    monkeypatch.setenv("NS_JIT_INTERP_RANGE", "0044de10-0044de48")
    monkeypatch.setenv("NS_M18_DECODE_TRACE", "0x0044de3c:r7,r10,r9")
    monkeypatch.delenv("NS_E2E_INSTALL_JIT_INTERP_RANGE", raising=False)
    monkeypatch.delenv("NS_E2E_INSTALL_DECODE_TRACE_PC", raising=False)
    overlays = installer.launch_overlays(tmp_path)
    assert "NS_JIT_INTERP_RANGE" not in overlays
    assert "NS_M18_DECODE_TRACE" not in overlays


@pytest.mark.parametrize("bad_range", ["0044de34-0044de40", "0044de10-0044de40", "garbage"])
def test_packaged_install_operand_arm_refuses_other_ranges(monkeypatch, tmp_path, bad_range):
    monkeypatch.setenv("NS_E2E_INSTALL_JIT_INTERP_RANGE", bad_range)
    with pytest.raises(installer.siliconsheep.AcceptanceError, match="only JIT block range"):
        installer.launch_overlays(tmp_path)


def test_packaged_install_operand_arm_refuses_uninterpreted_trace(monkeypatch, tmp_path):
    monkeypatch.setenv("NS_E2E_INSTALL_DECODE_TRACE_PC", "0044de3c")
    with pytest.raises(installer.siliconsheep.AcceptanceError, match="requires JIT block range"):
        installer.launch_overlays(tmp_path)


def test_packaged_install_operand_arm_refuses_other_pc(monkeypatch, tmp_path):
    monkeypatch.setenv("NS_E2E_INSTALL_JIT_INTERP_RANGE", "0044de10-0044de48")
    monkeypatch.setenv("NS_E2E_INSTALL_DECODE_TRACE_PC", "0044de38")
    with pytest.raises(installer.siliconsheep.AcceptanceError, match="only decode-trace PC"):
        installer.launch_overlays(tmp_path)


def test_packaged_install_phase_ledger_is_forwarded_to_emulator(monkeypatch, tmp_path):
    monkeypatch.setenv("NS_E2E_INSTALL_PHASE_LEDGER", "1")
    overlays = installer.launch_overlays(tmp_path)
    assert overlays["NS_JIT_PHASE_LEDGER"] == "1"
    assert overlays["NS_STORAGE_IO_PROFILE"] == "1"


def test_packaged_install_phase_ledger_is_default_off(monkeypatch, tmp_path):
    monkeypatch.delenv("NS_E2E_INSTALL_PHASE_LEDGER", raising=False)
    assert "NS_JIT_PHASE_LEDGER" not in installer.launch_overlays(tmp_path)


def test_packaged_install_detailed_profile_reuses_phase_ledger_boundary(monkeypatch, tmp_path):
    monkeypatch.setenv("NS_E2E_INSTALL_PHASE_LEDGER", "1")
    monkeypatch.setenv("NS_E2E_INSTALL_JIT_PROFILE", "1")
    overlays = installer.launch_overlays(tmp_path)
    assert overlays["NS_JIT_PHASE_LEDGER"] == "1"
    assert overlays["NS_JIT_PROFILE"] == "1"


def test_packaged_install_rejects_unbounded_detailed_profile(monkeypatch, tmp_path):
    monkeypatch.delenv("NS_E2E_INSTALL_PHASE_LEDGER", raising=False)
    monkeypatch.setenv("NS_E2E_INSTALL_JIT_PROFILE", "1")
    with pytest.raises(installer.siliconsheep.AcceptanceError, match="requires"):
        installer.launch_overlays(tmp_path)


def test_installer_host_sample_stops_at_semantic_boundary():
    text = Path(installer.__file__).read_text()
    request = text.index("host_sample.request_boundary_stop()")
    freeze = text.index("phase_profile.PROFILE_STOP", request)
    finish = text.index("host_sample.finish_boundary_stop(timeout=8.0)", freeze)
    assert request < freeze < finish
    assert '"stoppedAtSemanticBoundary": True' in text


def test_storage_attribution_preserves_overlap_and_unknown():
    frozen = {
        "platform": {
            "coverage": "phase-local-storage-cumulative-delta",
            "frozen": True,
            "qualified": True,
            "monotonic": True,
            "hostThreadCpuClockValid": True,
            "hostThreadCpuNs": 2_000,
            "backend": {"observerArmed": True, "expectedMask": 6,
                        "qualifiedMask": 6, "readNs": 200, "writeNs": 300},
        }
    }
    result = installer.build_storage_attribution(frozen)
    assert result["classification"] == "overlapping-observations-not-an-exclusive-partition"
    assert result["emulatorThreadCpuNs"] == 2_000
    assert result["hostStorageElapsedNs"] == 500
    assert result["unclassified"]["status"] == "UNKNOWN"


@pytest.mark.parametrize("platform", [
    {"coverage": "phase-local-storage-cumulative-delta", "frozen": True, "qualified": False, "monotonic": True, "hostThreadCpuClockValid": True, "backend": {}},
    {"coverage": "phase-local-storage-cumulative-delta", "frozen": True, "qualified": True, "monotonic": False, "hostThreadCpuClockValid": True, "backend": {}},
    {"coverage": "phase-local-storage-cumulative-delta", "frozen": True, "qualified": True, "monotonic": True, "hostThreadCpuClockValid": False, "backend": {}},
    {"coverage": "phase-local-ata-cumulative-delta", "frozen": True, "qualified": True, "monotonic": True, "hostThreadCpuClockValid": True, "backend": {}},
])
def test_storage_attribution_rejects_unqualified_platform(platform):
    with pytest.raises(installer.siliconsheep.AcceptanceError):
        installer.build_storage_attribution({"platform": platform})


@pytest.mark.parametrize("backend", [
    {"observerArmed": False, "expectedMask": 6, "qualifiedMask": 6, "readNs": 1, "writeNs": 2},
    {"observerArmed": True, "expectedMask": 0, "qualifiedMask": 0, "readNs": 1, "writeNs": 2},
    {"observerArmed": True, "expectedMask": 6, "qualifiedMask": 2, "readNs": 1, "writeNs": 2},
    {"observerArmed": True, "expectedMask": 6, "qualifiedMask": 6, "readNs": "1", "writeNs": 2},
    {"observerArmed": True, "expectedMask": 6, "qualifiedMask": 6, "readNs": True, "writeNs": 2},
])
def test_storage_attribution_rejects_incomplete_backend_evidence(backend):
    with pytest.raises(installer.siliconsheep.AcceptanceError):
        installer.build_storage_attribution({"platform": {
            "coverage": "phase-local-storage-cumulative-delta",
            "frozen": True, "qualified": True, "monotonic": True,
            "hostThreadCpuClockValid": True,
            "hostThreadCpuNs": 10, "backend": backend,
        }})


def test_packaged_install_forwards_explicit_indexed_invalidation_arm(monkeypatch, tmp_path):
    monkeypatch.setenv("NS_E2E_INSTALL_INVALIDATION_INDEXED", "2")
    assert installer.launch_overlays(tmp_path)["NS_JIT_INVALIDATION_INDEXED"] == "2"


def test_packaged_install_rejects_ambiguous_indexed_invalidation_arm(monkeypatch, tmp_path):
    monkeypatch.setenv("NS_E2E_INSTALL_INVALIDATION_INDEXED", "1")
    with pytest.raises(installer.siliconsheep.AcceptanceError):
        installer.launch_overlays(tmp_path)


def test_packaged_install_forwards_mode2_shadow_audit(monkeypatch, tmp_path):
    monkeypatch.setenv("NS_E2E_INSTALL_INVALIDATION_INDEXED", "2")
    monkeypatch.setenv("NS_E2E_INSTALL_INVALIDATION_SHADOW", "1")
    overlays = installer.launch_overlays(tmp_path)
    assert overlays["NS_JIT_INVALIDATION_INDEXED"] == "2"
    assert overlays["NS_JIT_INVALIDATION_SHADOW_AUDIT"] == "1"


def test_packaged_install_rejects_shadow_audit_without_mode2(monkeypatch, tmp_path):
    monkeypatch.setenv("NS_E2E_INSTALL_INVALIDATION_INDEXED", "0")
    monkeypatch.setenv("NS_E2E_INSTALL_INVALIDATION_SHADOW", "1")
    with pytest.raises(installer.siliconsheep.AcceptanceError):
        installer.launch_overlays(tmp_path)


def test_packaged_install_forwards_quiet_observer_discriminators(monkeypatch, tmp_path):
    monkeypatch.setenv("NS_E2E_INSTALL_NO_HEARTBEAT", "1")
    monkeypatch.setenv("NS_E2E_INSTALL_PROGRESS_HWM", "0")
    overlays = installer.launch_overlays(tmp_path)
    assert overlays["NS_JIT_NO_HEARTBEAT"] == "1"
    assert overlays["NS_M18_PROGRESS_HWM"] == "0"


def test_packaged_install_forwards_mmio_site_lookup_arm(monkeypatch, tmp_path):
    monkeypatch.setenv("NS_E2E_INSTALL_MMIO_SITE_BINARY_SEARCH", "1")
    assert installer.launch_overlays(tmp_path)["NS_JIT_MMIO_SITE_BINARY_SEARCH"] == "1"


def test_packaged_install_forwards_mmio_site_census(monkeypatch, tmp_path):
    monkeypatch.setenv("NS_E2E_INSTALL_MMIO_SITE_CENSUS", "1")
    assert installer.launch_overlays(tmp_path)["NS_JIT_MMIO_SITE_CENSUS"] == "1"


def test_packaged_install_forwards_cumulative_mmio_direct_arm(monkeypatch, tmp_path):
    monkeypatch.setenv("NS_E2E_INSTALL_MMIO_SITE_DIRECT", "1")
    overlays = installer.launch_overlays(tmp_path)
    assert overlays["NS_JIT_MMIO_SITE_BINARY_SEARCH"] == "1"
    assert overlays["NS_JIT_MMIO_SITE_DIRECT"] == "1"


def test_install_forwards_guest_sampler_dir_when_existing_abs(monkeypatch, tmp_path):
    monkeypatch.setenv("NS_E2E_INSTALL_GUEST_SAMPLER_DIR", str(tmp_path))
    assert installer.guest_sampler_overlays() == {"NS_GUEST_SAMPLER_DIR": str(tmp_path)}
    assert installer.launch_overlays(tmp_path)["NS_GUEST_SAMPLER_DIR"] == str(tmp_path)


@pytest.mark.parametrize("bad_dir", ["relative/dir", "/nonexistent/guest_sampler_dir_xyz"])
def test_install_ignores_non_abs_or_missing_guest_sampler_dir(monkeypatch, tmp_path, bad_dir):
    monkeypatch.setenv("NS_E2E_INSTALL_GUEST_SAMPLER_DIR", bad_dir)
    assert installer.guest_sampler_overlays() == {}
    assert "NS_GUEST_SAMPLER_DIR" not in installer.launch_overlays(tmp_path)


def test_mmio_site_census_requires_exact_accounting_and_finds_ata_data(tmp_path):
    log = tmp_path / "boot.log"
    log.write_text(
        "[MMIO-SITE-CENSUS] armed (32 exact EAs per patched site)\n"
        "[MMIO-SITE-CENSUS] gen=0 reason=flush site=0x1000 op=read width=2 "
        "total=99 mmio=99 raw=0 distinct=1 overflow=0\n"
        "[MMIO-SITE-EA] gen=0 site=0x1000 ea=0xf3020000 hits=99 "
        "device=dev-ata offset=0x00000000\n"
        "[MMIO-SITE-CENSUS] gen=0 reason=flush site=0x2000 op=read width=1 "
        "total=40 mmio=8 raw=32 distinct=1 overflow=32\n"
        "[MMIO-SITE-EA] gen=0 site=0x2000 ea=0xf3016000 hits=8 "
        "device=via6522 offset=0x00000000\n"
    )
    result = native.parse_mmio_site_census(log)
    assert result["summary"] == "PASS"
    assert result["overflowSites"] == 1
    assert result["mixedMmioRawSites"] == 1
    assert result["ataDataSites"] == [{
        "generation": 0,
        "site": "0x1000",
        "op": "read",
        "width": 2,
        "dataHits": 99,
        "totalHits": 99,
        "monomorphic": True,
        "overflow": 0,
    }]


def test_mmio_site_census_fails_closed_without_ata_data(tmp_path):
    log = tmp_path / "boot.log"
    log.write_text("[MMIO-SITE-CENSUS] armed (32 exact EAs per patched site)\n")
    with pytest.raises(native.JourneyError, match="no site summaries"):
        native.parse_mmio_site_census(log)


def test_mmio_site_census_does_not_call_mixed_ata_site_monomorphic(tmp_path):
    log = tmp_path / "boot.log"
    log.write_text(
        "[MMIO-SITE-CENSUS] armed (32 exact EAs per patched site)\n"
        "[MMIO-SITE-CENSUS] gen=1 reason=exit site=0x3000 op=write width=2 "
        "total=100 mmio=99 raw=1 distinct=2 overflow=0\n"
        "[MMIO-SITE-EA] gen=1 site=0x3000 ea=0xf3020000 hits=99 "
        "device=dev-ata offset=0x00000000\n"
        "[MMIO-SITE-EA] gen=1 site=0x3000 ea=0x00100000 hits=1 "
        "device=raw offset=0x00000000\n"
    )
    site = native.parse_mmio_site_census(log)["ataDataSites"][0]
    assert site["dataHits"] == 99
    assert site["totalHits"] == 100
    assert site["monomorphic"] is False


def test_mmio_site_census_rejects_duplicate_ea_rows(tmp_path):
    log = tmp_path / "boot.log"
    row = (
        "[MMIO-SITE-EA] gen=0 site=0x1000 ea=0xf3020000 hits=5 "
        "device=dev-ata offset=0x00000000\n"
    )
    log.write_text(
        "[MMIO-SITE-CENSUS] armed (32 exact EAs per patched site)\n"
        "[MMIO-SITE-CENSUS] gen=0 reason=exit site=0x1000 op=read width=2 "
        "total=10 mmio=10 raw=0 unregistered=0 distinct=2 overflow=0\n"
        + row + row
    )
    with pytest.raises(native.JourneyError, match="duplicate MMIO site EA row"):
        native.parse_mmio_site_census(log)


def test_mmio_site_direct_requires_positive_reach_and_sums_generations(tmp_path):
    log = tmp_path / "boot.log"
    log.write_text(
        "[MMIO-SITE-DIRECT] guarded ATA Data treatment enabled\n"
        "[MMIO-SITE-DIRECT] summary gen=0 reason=flush armed=2 hits=90 misses=1\n"
        "[MMIO-SITE-DIRECT] summary gen=1 reason=exit armed=1 hits=10 misses=0\n"
    )
    result = native.parse_mmio_site_direct(log)
    assert result["summary"] == "PASS"
    assert result["armedSiteGenerations"] == 3
    assert result["hits"] == 100
    assert result["misses"] == 1


def test_mmio_site_direct_fails_closed_without_hits(tmp_path):
    log = tmp_path / "boot.log"
    log.write_text(
        "[MMIO-SITE-DIRECT] guarded ATA Data treatment enabled\n"
        "[MMIO-SITE-DIRECT] summary gen=0 reason=exit armed=0 hits=0 misses=0\n"
    )
    with pytest.raises(native.JourneyError, match="lacked positive reach"):
        native.parse_mmio_site_direct(log)


def test_packaged_install_rejects_progress_hwm_enable(monkeypatch, tmp_path):
    monkeypatch.setenv("NS_E2E_INSTALL_PROGRESS_HWM", "1")
    with pytest.raises(installer.siliconsheep.AcceptanceError):
        installer.launch_overlays(tmp_path)


def test_shadow_summary_requires_positive_calls(tmp_path):
    log = tmp_path / "boot.log"
    log.write_text(
        "[JIT-INVALIDATION-SHADOW] summary=PASS calls=7 "
        "block_identities=23 chain_identities=5 generations=0->1\n"
    )
    assert native.parse_invalidation_shadow_summary(log) == {
        "calls": 7,
        "blockIdentities": 23,
        "chainIdentities": 5,
        "generationFirst": 0,
        "generationLast": 1,
    }
    log.write_text(
        "[JIT-INVALIDATION-SHADOW] summary=PASS calls=0 "
        "block_identities=0 chain_identities=0 generations=0->0\n"
    )
    with pytest.raises(native.JourneyError):
        native.parse_invalidation_shadow_summary(log)


def test_packaged_install_native_map_has_scoped_output(monkeypatch, tmp_path):
    monkeypatch.setenv("NS_E2E_INSTALL_JIT_NATIVE_MAP", "1")
    monkeypatch.setenv("NS_E2E_INSTALL_HOST_SAMPLE_SECONDS", "30")
    assert installer.launch_overlays(tmp_path)["NS_JIT_NATIVE_MAP"] == str(
        tmp_path.parent / "artifacts" / "jit-native-map.tsv"
    )


def test_packaged_install_native_map_requires_host_sample(monkeypatch, tmp_path):
    monkeypatch.setenv("NS_E2E_INSTALL_JIT_NATIVE_MAP", "1")
    monkeypatch.delenv("NS_E2E_INSTALL_HOST_SAMPLE_SECONDS", raising=False)
    with pytest.raises(installer.siliconsheep.AcceptanceError):
        installer.launch_overlays(tmp_path)


def test_packaged_requests_use_native_size_and_explicit_combined_compat(tmp_path, capsys):
    native_request = tmp_path / "native.json"
    native.create_packaged_request(native_request, tmp_path / "installer.iso")
    native_payload = json.loads(native_request.read_text())
    assert native_payload["targetDiskMode"] == "create"
    assert "storageTopology" not in native_payload
    assert native_payload["systemDiskGib"] == 2
    assert "targetDiskSizeGb" not in native_payload
    report = capsys.readouterr().out.strip().split()
    assert report[0] == "PACKAGED-REQUEST:"
    expected = dict(field.split("=", 1) for field in report[1:])
    assert int(expected["systemDiskGib"]) == native_payload["systemDiskGib"]
    assert int(expected["expectedSystemDiskBytes"]) == native_payload["systemDiskGib"] * 1024 ** 3

    combined_request = tmp_path / "combined.json"
    installer.create_request(combined_request, tmp_path / "installer.iso")
    combined_payload = json.loads(combined_request.read_text())
    assert combined_payload["storageTopology"] == "legacy-combined-v1"
    assert combined_payload["targetDiskSizeGb"] == 2


def test_iso_free_atapi_accepts_guest_probes_of_an_empty_drive():
    text = "\n".join([
        "[ATAPI] empty removable drive at device 1",
        "[ATAPI-SHARED] reads=255 writes=203 packet=29 read10=0 read12=0 "
        "blocks_read=0 present=0 status=0x50",
    ])
    native.assert_iso_free_atapi(text, "target", require_summary=True)


@pytest.mark.parametrize("text", [
    "[ATAPI] backend: installer.iso (10 2048-byte blocks, read-only)",
    "NS_M18_ATAPI_IMAGE=/tmp/installer.iso",
])
def test_iso_free_atapi_rejects_attached_media(text):
    with pytest.raises(native.JourneyError, match="attached optical media"):
        native.assert_iso_free_atapi(text, "target", require_summary=False)


def test_visible_installer_buttons_use_the_measured_screen_bounds():
    snap = Snapshot({
        "backend": "A",
        "screen": {"width": 1024, "height": 768},
        "frontWindowIndex": 0,
        "windows": [{
            "index": 0,
            "title": "Install Macintosh Software",
            "windowClass": "document",
            "active": True,
            "visible": True,
            "contentBounds": {"left": 258, "top": 252, "right": 764, "bottom": 550},
            "structBounds": {"left": 252, "top": 230, "right": 771, "bottom": 557},
            "items": [{
                "index": 1,
                "type": "button",
                "rect": {"left": 660, "top": 518, "right": 753, "bottom": 539},
                "enabled": True,
                "text": "Continue",
            }],
        }],
    })
    assert list(installer.visible_buttons(snap)) == ["Continue"]


class _FakeReader:
    """Stands in for run_newworld.OutputReader: await_restart only calls .text()."""

    def __init__(self, text=""):
        self._text = text

    def text(self):
        return self._text


class _FakeProc:
    def __init__(self, returncode=None):
        self.returncode = returncode

    def poll(self):
        return self.returncode


def test_summarize_events_surfaces_the_stopped_exit_code():
    # The exit code is the whole discriminator between "the emulator never took the restart
    # path" and "the relaunch failed", so it must reach the error message.
    summary = installer.summarize_events([
        {"event": "launched", "id": "vm"},
        {"event": "stopped", "id": "vm", "code": 0},
    ])
    assert summary == "launched, stopped(code=0)"
    assert installer.summarize_events([]) == "<none>"
    assert "boom" in installer.summarize_events([
        {"event": "restartFailed", "detail": "boom"},
    ])


def test_await_restart_returns_once_the_wanted_count_is_reached(tmp_path):
    reader = _FakeReader('{"event": "restarted", "id": "vm"}\n')
    installer.await_restart(tmp_path, _FakeProc(), reader, None, 1, "first")


def test_await_restart_reports_events_when_the_supervisor_exits(tmp_path):
    reader = _FakeReader(
        '{"event": "launched", "id": "vm"}\n{"event": "stopped", "id": "vm", "code": 0}\n'
    )
    with pytest.raises(installer.siliconsheep.AcceptanceError) as excinfo:
        installer.await_restart(tmp_path, _FakeProc(returncode=3), reader, None, 1, "first")
    message = str(excinfo.value)
    assert "stopped(code=0)" in message
    assert "supervisor exit=3" in message


def test_await_restart_second_restart_needs_two_events(tmp_path):
    # One `restarted` must not satisfy the second Restart: the repeatability claim is the
    # entire point of signalling twice.
    reader = _FakeReader('{"event": "restarted", "id": "vm"}\n')
    with pytest.raises(installer.siliconsheep.AcceptanceError, match="second Restart"):
        installer.await_restart(tmp_path, _FakeProc(returncode=3), reader, None, 2, "second")


def test_await_restart_recognizes_samepid_event(tmp_path):
    reader = _FakeReader('{"event": "vm-samepid-restarted", "id": "vm", "runId": 2}\n')
    installer.await_restart(tmp_path, _FakeProc(), reader, None, 1, "first")


def test_await_restart_recognizes_boot_log_reset_marker(tmp_path):
    boot_log = tmp_path / "boot.log"
    boot_log.write_text("[BOOT] init\n[RESTART] machine reset/rebind complete; host resources preserved\n")
    reader = _FakeReader("")
    installer.await_restart(tmp_path, _FakeProc(), reader, None, 1, "first")


def test_wait_for_new_packaged_boot_log_supports_samepid(tmp_path):
    boot_log = tmp_path / "boot.log"
    boot_log.write_text("[BOOT] gen1\n[RESTART] machine reset/rebind complete; host resources preserved\n")
    # Same-PID in-process restart: same file with generation 2 marker returns boot_log
    res = installer.wait_for_new_packaged_boot_log(tmp_path, boot_log, _FakeProc(),
                                                   timeout=1.0, expected_generation=2)
    assert res == boot_log

    # Higher generation that has not happened yet times out
    res_gen3 = installer.wait_for_new_packaged_boot_log(tmp_path, boot_log, _FakeProc(),
                                                        timeout=0.2, expected_generation=3)
    assert res_gen3 is None


def test_wait_for_text_generation_count(tmp_path):
    import run_newworld
    path = tmp_path / "boot.log"
    path.write_text("[READY] desktop settled\nmiddle\n[READY] desktop settled\n")
    # count 1 succeeds immediately
    text, t = run_newworld.wait_for_text(path, "[READY] desktop settled", 0.5, _FakeProc(), expected_count=1)
    assert t is not None
    # count 2 succeeds
    text, t = run_newworld.wait_for_text(path, "[READY] desktop settled", 0.5, _FakeProc(), expected_count=2)
    assert t is not None
    # count 3 times out
    text, t = run_newworld.wait_for_text(path, "[READY] desktop settled", 0.2, _FakeProc(), expected_count=3)
    assert t is None


def _fixture_snapshot(name, **overrides):
    raw = json.loads((Path(__file__).parent / "fixtures" / name).read_text())
    raw.update(overrides)
    return Snapshot(raw)


def _owned_fixture_snapshot(name, owner_name):
    # Add modeled *new* qualification to old geometry; the raw historic fixture
    # remains unqualified and retains its original missing mechanical fields.
    from sse2e.process_census import Process
    snap = _fixture_snapshot(name)
    finder = owner_name == "Finder"
    encoded = owner_name.encode().hex()
    snap.foreground_process = Process((0, 4), encoded,
                                     "464e4452" if finder else "4150504c",
                                     "4d414353" if finder else "74657374",
                                     0, 0, 0, encoded)
    snap.front_window_is_dialog_record = not finder
    return snap


def test_assistant_is_gone_when_finder_owns_the_menu_bar_despite_a_stray_alert():
    # The real dump from the run that failed: Setup Assistant had quit long before (the guest log
    # carried exactly one of its [APP] frames in the whole boot), the Finder owned the menu bar,
    # and a BACKGROUND app's untitled modeless alert sat on screen with a default OK button.
    # The previous guard called that alert "the assistant still working" and could never converge.
    snap = _fixture_snapshot("uidump-finder-with-background-alert.json")
    assert snap.find(title="") and not snap.modal_active
    assert installer.assistant_still_owns_machine(snap) is False


def test_assistant_still_owns_the_machine_while_a_modal_is_up():
    # The case the guard exists for: believing "gone" here drove a Restart into a live modal and
    # exited 0 for a shutdown instead of 75 for a restart.
    snap = _fixture_snapshot("uidump-finder-with-background-alert.json", modalActive=True)
    assert installer.assistant_still_owns_machine(snap) is True


def test_assistant_still_owns_the_machine_when_the_menu_bar_is_not_the_finders():
    # Its untitled window hides it from a title lookup; the menu bar does not.
    snap = _fixture_snapshot("uidump-finder-with-background-alert.json",
                             menuBar={"height": 20, "menus": [{"id": 1, "title": "File",
                                                               "enabled": True, "items": []}]})
    assert installer.assistant_still_owns_machine(snap) is True


def test_an_unreadable_menu_bar_is_not_evidence_of_ownership():
    # Unknown menus do not establish Assistant ownership OR positive Finder handoff.
    snap = _fixture_snapshot("uidump-finder-with-background-alert.json", menuBar={"height": 0,
                                                                                  "menus": []})
    assert installer.assistant_still_owns_machine(snap) is False
    assert installer.assistant_finder_ready(snap) is False


def test_assistant_gathering_state_is_not_ready_for_quit_input():
    # Exact state from the failing first boot: the window exists, but its worker
    # still owns initialization and the button rects are unexpanded/off-screen.
    snap = Snapshot({
        "backend": "A", "modalActive": False, "frontWindowIndex": 0,
        "screen": {"width": 1152, "height": 900, "depth": 32},
        "windows": [{
            "index": 0, "title": "Mac OS Setup Assistant", "windowClass": "dialog",
            "isDialog": True, "active": True, "visible": True, "collapsed": False,
            "contentBounds": {"left": 30, "top": 60, "right": 430, "bottom": 376},
            "structBounds": {"left": 24, "top": 38, "right": 437, "bottom": 383},
            "items": [{"index": 1, "type": "staticText", "enabled": False,
                       "text": "One moment please…gathering system information.",
                       "rect": {"left": 54, "top": 104, "right": 381, "bottom": 136}}],
        }],
    })
    assert installer.assistant_is_gathering_system_information(snap) is True


def test_assistant_modal_requires_authoritative_post_request_log_evidence(tmp_path):
    boot_log = tmp_path / "boot.log"
    boot_log.write_text(
        "[APP] frontApp='Mac OS Setup Assistant' modal=1 win=0x1 title='' ticks=10\n"
    )
    offset = boot_log.stat().st_size
    # Pre-request history must not authorize blind input after a dropped Cmd-Q.
    assert installer.log_has_assistant_modal_after(boot_log, offset) is False
    with boot_log.open("a") as output:
        output.write("[APP] frontApp='Finder' modal=0 win=0x2 title='Desktop' ticks=11\n")
    assert installer.log_has_assistant_modal_after(boot_log, offset) is False
    with boot_log.open("a") as output:
        output.write(
            "[APP] frontApp='Mac OS Setup Assistant' modal=1 win=0x3 title='' ticks=12\n"
        )
    assert installer.log_has_assistant_modal_after(boot_log, offset) is True


def test_assistant_modal_fallback_uses_vnc_drivers_return_keysym_name():
    # vncdotool calls the physical Return key "enter"; "return" produced no
    # guest KeyEvents and left the assistant modal open in the authentic run.
    source = Path(installer.__file__).read_text()
    assert 'vnc.key("enter")' in source
    assert 'vnc.key("return")' not in source


def test_resume_hint_does_not_send_install_back_at_its_own_output():
    # Re-running `install` against the library it already installed into dies in two seconds on
    # "packaged create did not preserve explicit native storage roles". The hint must not print
    # that command as the way forward.
    import run_golden_path as golden
    install = next(s for s in golden.STAGES if s.name == "install")
    hint = golden.resume_hint(install, Path("/tmp/lib"), Path("/tmp/work"))
    assert "--stage install" not in hint
    assert "--all" in hint
    assert "/tmp/lib" in hint          # still say where the failed library is


def test_resume_hint_names_the_stage_for_resumable_stages():
    import run_golden_path as golden
    stage = next(s for s in golden.STAGES if s.name == "console-lifecycle")
    hint = golden.resume_hint(stage, Path("/tmp/lib"), Path("/tmp/work"))
    assert '--stage console-lifecycle --library /tmp/lib --work /tmp/work' in hint


def test_resume_hint_pins_the_work_dir_because_preconditions_live_there():
    # `return` writes <work>/shared into the VM prefs and `shared-folder` requires the prefs to
    # name its own run's path. Letting --work default mints a new one and dies in zero seconds on
    # "packaged setter did not persist one canonical ExtFS path", which reads as a broken setter.
    import run_golden_path as golden
    stage = next(s for s in golden.STAGES if s.name == "shared-folder")
    hint = golden.resume_hint(stage, Path("/tmp/lib"), Path("/tmp/work"))
    assert "--work /tmp/work" in hint


def test_finder_restart_reissues_a_dropped_selection_until_it_takes():
    # A dropped menu drag is indistinguishable from a slow guest until the whole restart budget
    # expires. Converge instead: re-issue while the guest has not begun restarting.
    import run_newworld_restart as restart_mod

    class _Vnc:
        def __init__(self): self.selections = 0
        def menu_select(self, *a): self.selections += 1

    vnc = _Vnc()
    calls = {"n": 0}

    def confirm():
        # The first selection is dropped; the guest only begins restarting after the second.
        calls["n"] += 1
        return vnc.selections >= 2

    restart_mod._finder_restart_select(vnc, confirm=confirm, timeout=10.0, settle=0.5)
    assert vnc.selections == 2, "a dropped selection must be re-issued"


def test_finder_restart_does_not_repeat_a_selection_that_landed():
    # Re-issuing is only safe because it is gated on evidence. One that took must never repeat.
    import run_newworld_restart as restart_mod

    class _Vnc:
        def __init__(self): self.selections = 0
        def menu_select(self, *a): self.selections += 1

    vnc = _Vnc()
    restart_mod._finder_restart_select(vnc, confirm=lambda: True, timeout=10.0, settle=5.0)
    assert vnc.selections == 1


def test_finder_restart_reports_how_many_selections_it_tried():
    import run_newworld_restart as restart_mod

    class _Vnc:
        def menu_select(self, *a): pass

    with pytest.raises(TimeoutError, match="never took effect after"):
        restart_mod._finder_restart_select(_Vnc(), confirm=lambda: False,
                                           timeout=0.6, settle=0.2)


def test_shared_folder_clears_a_previous_attempts_guest_copy(tmp_path):
    # The rename target is a fixed name, so a resumed run inherits its own earlier output and the
    # round trip would "pass" on a file the previous attempt made.
    import run_siliconsheep_shared_folder as sharedmod
    stale = tmp_path / sharedmod.GUEST_NAME
    stale.write_bytes(b"from a previous attempt")
    sharedmod.clear_stale_guest_copy(tmp_path)
    assert not stale.exists()
    sharedmod.clear_stale_guest_copy(tmp_path)  # absent is fine, not an error


def test_duplicate_reissues_when_the_guest_drops_the_command(tmp_path):
    # One run typed the name, pressed Cmd-D, and no copy was ever created.
    import run_siliconsheep_shared_folder as sharedmod
    (tmp_path / sharedmod.SOURCE_NAME).write_bytes(sharedmod.SOURCE_BYTES)

    class _Vnc:
        def __init__(self): self.duplicates = 0
        def type_text(self, *a, **k): pass
        def key(self, name):
            if name == "super-d":
                self.duplicates += 1
                if self.duplicates >= 2:      # the first Cmd-D is dropped
                    (tmp_path / "host523.txt copy").write_bytes(sharedmod.SOURCE_BYTES)

    vnc = _Vnc()
    import unittest.mock as mock
    with mock.patch.object(sharedmod.time, "sleep", lambda *_: None):
        found = sharedmod.duplicate_with_convergence(vnc, tmp_path, timeout=30.0, settle=0.4)
    assert found.name == "host523.txt copy"
    assert vnc.duplicates == 2


def test_duplicate_does_not_repeat_an_ambiguous_result(tmp_path):
    # More than one candidate means the guest did too much; repeating would compound it.
    import run_siliconsheep_shared_folder as sharedmod
    (tmp_path / sharedmod.SOURCE_NAME).write_bytes(sharedmod.SOURCE_BYTES)
    (tmp_path / "copy one").write_bytes(sharedmod.SOURCE_BYTES)
    (tmp_path / "copy two").write_bytes(sharedmod.SOURCE_BYTES)

    class _Vnc:
        def type_text(self, *a, **k): pass
        def key(self, name): pass

    import unittest.mock as mock
    with mock.patch.object(sharedmod.time, "sleep", lambda *_: None):
        with pytest.raises(sharedmod.siliconsheep.AcceptanceError, match="ambiguous"):
            sharedmod.duplicate_with_convergence(_Vnc(), tmp_path, timeout=30.0, settle=0.4)


def test_reap_asks_for_a_clean_shutdown_before_terminating(monkeypatch):
    # SIGTERM leaves the guest volume dirty, so the NEXT boot runs a disk repair: ~50s to desktop
    # becomes ~94s, and it can park on a confirmation dialog. Ask first.
    import run_golden_path as golden
    signals: list[tuple[int, int]] = []
    monkeypatch.setattr(golden, "_stage_guests", lambda _lib: [SimpleNamespace(pid=4242)])
    monkeypatch.setattr(golden, "_stage_guest_current", lambda *_: True)
    monkeypatch.setattr(golden.os, "kill", lambda pid, sig: signals.append((pid, sig)))
    # Alive for the first poll, gone after: a guest that honours the shutdown request.
    alive = iter([True, False, False, False])
    monkeypatch.setattr(golden, "process_is_alive", lambda _pid: next(alive, False))
    golden.reap_stage_leftovers(Path("/tmp/lib"), settle=5.0)
    assert signals == [(4242, __import__("signal").SIGUSR1)], signals


def test_reap_still_terminates_a_guest_that_will_not_shut_down(monkeypatch):
    # A guest wedged on a dialog cannot honour the request; the fallback must still fire.
    import signal as signal_mod
    import run_golden_path as golden
    signals: list[tuple[int, int]] = []
    monkeypatch.setattr(golden, "_stage_guests", lambda _lib: [SimpleNamespace(pid=99)])
    monkeypatch.setattr(golden, "_stage_guest_current", lambda *_: True)
    monkeypatch.setattr(golden.os, "kill", lambda pid, sig: signals.append((pid, sig)))
    monkeypatch.setattr(golden, "process_is_alive", lambda _pid: True)
    golden.reap_stage_leftovers(Path("/tmp/lib"), settle=0.2)
    assert signals == [(99, signal_mod.SIGUSR1), (99, signal_mod.SIGTERM)], signals


def test_reap_does_nothing_when_there_is_nothing_to_reap(monkeypatch):
    import run_golden_path as golden
    monkeypatch.setattr(golden, "_stage_guests", lambda _lib: [])
    monkeypatch.setattr(golden.os, "kill", lambda *_: pytest.fail("must not signal anything"))
    golden.reap_stage_leftovers(Path("/tmp/lib"))


class _FakeClock:
    """A monotonic clock the test advances itself, so a 90s convergence runs instantly."""

    def __init__(self, on_tick=None):
        self.now = 0.0
        self.on_tick = on_tick

    def monotonic(self):
        return self.now

    def sleep(self, seconds):
        self.now += seconds
        if self.on_tick is not None:
            self.on_tick()


def _assistant_snapshot():
    """The assistant's own window, present and past initialization, with no button to click."""
    snap = Snapshot({
        "backend": "A", "modalActive": True, "frontWindowIndex": 0,
        "screen": {"width": 1152, "height": 900, "depth": 32},
        "menus": ["File", "Edit"],
        "windows": [{
            "index": 0, "title": "Mac OS Setup Assistant", "windowClass": "dialog",
            "isDialog": True, "active": True, "visible": True, "collapsed": False,
            "contentBounds": {"left": 30, "top": 60, "right": 430, "bottom": 376},
            "structBounds": {"left": 24, "top": 38, "right": 437, "bottom": 383},
            "items": [{"index": 1, "type": "staticText", "enabled": False,
                       "text": "Introduction",
                       "rect": {"left": 54, "top": 104, "right": 381, "bottom": 136}}],
        }],
    })

    from sse2e.process_census import Process
    name = "Mac OS Setup Assistant".encode().hex()
    snap.foreground_process = Process((0, 5), name, "4150504c", "74657374", 0, 0, 0, name)
    return snap


def _drive_quit(monkeypatch, tmp_path, after_quit, *, keep_modal_after_press):
    """Run the quit convergence with the idle hook starved, as a live modal starves it.

    Up to our Cmd-Q the assistant's window is visible. `after_quit(state)` then decides what
    the sensor does -- raising TimeoutError models the starved idle hook the modal itself
    creates, which is the condition the fallback exists for.
    """
    boot_log = tmp_path / "boot.log"
    boot_log.write_text("")
    state = {"pressed": 0, "quit": 0, "keys": []}

    def guest_emits_a_frame():
        # The guest publishes [APP] frames continuously, independent of our input. Whether
        # they still say "modal" is the evidence the convergence reads.
        still_modal = keep_modal_after_press or state["pressed"] == 0
        line = (
            "[APP] frontApp='Mac OS Setup Assistant' modal=1 win=0x1 title='' ticks=1\n"
            if still_modal else
            "[APP] frontApp='Finder' modal=0 win=0x2 title='Desktop' ticks=1\n"
        )
        with boot_log.open("a") as output:
            output.write(line)

    clock = _FakeClock(on_tick=guest_emits_a_frame)
    monkeypatch.setattr(installer.time, "monotonic", clock.monotonic)
    monkeypatch.setattr(installer.time, "sleep", clock.sleep)

    class _Vnc:
        def key(self, name):
            state["keys"].append(name)
            if name == "enter":
                state["pressed"] += 1
            elif name == "super-q":
                state["quit"] += 1

        def click_when_converged(self, x, y):
            state["keys"].append(f"click:{x},{y}")

    def sensor(*args, **kwargs):
        if state["quit"] == 0:
            return _assistant_snapshot()
        return after_quit(state)

    monkeypatch.setattr(installer.uidump, "snapshot", sensor)
    installer.quit_first_boot_assistant(_Vnc(), tmp_path, _FakeProc(), boot_log)
    return state


def test_assistant_quit_keeps_pressing_while_the_log_shows_the_modal_still_up(
        monkeypatch, tmp_path):
    """The regression behind #1026: the fallback was a fixed budget, not a convergence.

    Two presses for the whole 90s, spent blind. The guest dropped one on the VNC input path
    and the modal then sat up for 337 log frames while the loop span out its remaining ~85s
    with nothing left to try; the run failed two minutes later naming the supervisor.
    """
    def starved(state):
        raise TimeoutError

    with pytest.raises(installer.siliconsheep.AcceptanceError) as caught:
        _drive_quit(monkeypatch, tmp_path, starved, keep_modal_after_press=True)
    assert "after 0 default-button presses" in str(caught.value)
    # A timeout cannot authenticate the foreground receiver, even with APP lines.
    assert installer.MAX_MODAL_RETURNS > 2


def test_assistant_quit_stops_pressing_as_soon_as_the_modal_clears(monkeypatch, tmp_path):
    """The other half of a convergence: it must not keep hammering a modal that is gone.

    A budget large enough to fix the stuck case would itself be a new bug if it were spent
    blind, so each press requires the log to show the modal still up AFTER the previous one.
    """
    settled = _owned_fixture_snapshot("uidump-finder-with-background-alert.json", "Finder")

    def starved_until_pressed(state):
        if state["pressed"] == 0:
            return _owned_fixture_snapshot("uidump-assistant-quit-alert.json", "Mac OS Setup Assistant")
        return settled

    state = _drive_quit(
        monkeypatch, tmp_path, starved_until_pressed, keep_modal_after_press=False)
    assert state["pressed"] == 1, f"pressed {state['pressed']} times: {state['keys']}"


def test_assistant_quit_presses_the_default_button_when_dumps_keep_arriving(
        monkeypatch, tmp_path):
    """#1026's real shape: the Return fallback was reachable only when the sensor timed out.

    Driven by the REAL dump captured from the failing run. Dumps kept arriving, so the loop
    took the click path -- clicking a rect from the static DITL template -- and never reached
    the Return fallback, which lived under the TimeoutError branch. The alert sat up for 196
    log frames and the run failed at the outer deadline.
    """
    alert = _owned_fixture_snapshot("uidump-assistant-quit-alert.json", "Mac OS Setup Assistant")

    with pytest.raises(installer.siliconsheep.AcceptanceError) as caught:
        _drive_quit(monkeypatch, tmp_path, lambda state: alert, keep_modal_after_press=True)

    # The discriminator: it must exhaust EARNED PRESSES, not the outer deadline. The old code
    # raised "did not return control to Finder" here, having never pressed anything at all.
    assert "stayed up" in str(caught.value)


def test_the_quit_alerts_items_are_unexpanded_ditl_template_bytes():
    """Why clicking the located default button did not dismiss the alert in #1026.

    The dump DOES flag OK as the default at an on-screen rect, so the old click path found a
    button -- and clicking it for 90s left the alert up for 196 log frames. These items come
    from the static DITL template rather than the live dialog: the staticText still reads the
    unexpanded '^0'/'^1' placeholders, the known tell that these are resource bytes. So the
    rect is not reliably where the live button is, and Return -- which needs no rect -- is the
    command that means "the default button".
    """
    snap = _fixture_snapshot("uidump-assistant-quit-alert.json")
    alert = snap.front_window()
    assert alert.title == ""
    default_buttons = [i for i in alert.items if i.type == "button" and i.is_default]
    assert [i.text for i in default_buttons] == ["OK"], "the click path did find a button"
    assert any(i.type == "staticText" and i.text in {"^0", "^1"} for i in alert.items)


def test_assistant_quit_alert_is_recognised_in_the_dump_that_failed_1026():
    """The real dump from the failing run: an untitled front alert with on-screen buttons.

    It also records why the two obvious signals cannot be used. The guest log line for this
    very moment says `modal=1`, yet the dump says modalActive False. #1045 names the mechanical
    fact `modal=1` measures (frontWindowIsDialogRecord) separately from the WDEF-variant inference
    modalActive is built from -- see UI-INTROSPECTION.md 4a. This fixture predates #1045, so its
    frontWindowIsDialogRecord is unmeasured (None), not the False that would misreport agreement.
    """
    snap = _fixture_snapshot("uidump-assistant-quit-alert.json")
    assert snap.modal_active is False
    assert snap.front_window_is_dialog_record is None
    assert installer.assistant_still_owns_machine(snap) is True
    assert installer.alert_is_awaiting_acknowledgement(snap) is True


def test_the_assistants_own_window_is_not_mistaken_for_its_alert():
    """Only the alert is untitled, so the main window must not draw a Return press."""
    assert installer.alert_is_awaiting_acknowledgement(_assistant_snapshot()) is False


def test_a_background_alert_with_no_on_screen_button_is_not_acknowledged():
    # Backend A reports some buttons at bogus off-screen rects (Don't Save at left=16589 in
    # the captured dump). A window offering only those is not something we can answer.
    snap = Snapshot({
        "backend": "A", "modalActive": False, "frontWindowIndex": 0,
        "screen": {"width": 640, "height": 480, "depth": 32},
        "windows": [{
            "index": 0, "title": "", "windowClass": "dialog", "isDialog": True,
            "active": True, "visible": True, "collapsed": False,
            "contentBounds": {"left": 100, "top": 100, "right": 500, "bottom": 200},
            "structBounds": {"left": 94, "top": 78, "right": 507, "bottom": 207},
            "items": [{"index": 1, "type": "button", "enabled": True, "text": "Don't Save",
                       "rect": {"left": 16589, "top": 164, "right": 16671, "bottom": 184}}],
        }],
    })
    assert installer.alert_is_awaiting_acknowledgement(snap) is False


def _shared_owner(name):
    from types import SimpleNamespace as NS
    return NS(named=lambda candidate: candidate == name,
              type_hex="464e4452" if name == "Finder" else "4150504c",
              signature_hex="4d414353" if name == "Finder" else "74747874")


@pytest.mark.parametrize("operation,budget", [("finder_focus_desktop", 32.0),
                                              ("quit_unmodified_viewer", 28.0)])
def test_shared_folder_delayed_owner_replies_share_transition_budget(monkeypatch, operation, budget):
    import run_siliconsheep_shared_folder as sharedmod
    from types import SimpleNamespace as NS
    clock = [0.0]
    observed = []
    finder = NS(foreground_process=_shared_owner("Finder"), modal_active=False,
                menu_bar=NS(menus=[NS(title="File"), NS(title="Special")]), windows=[])

    def snapshot(*args, timeout):
        observed.append(timeout)
        # A real qualified response after four seconds must fit its caller's
        # budget, without stale data or an input gesture completing the wait.
        assert timeout >= 4.0
        clock[0] += 4.0
        return finder

    monkeypatch.setattr(sharedmod.time, "monotonic", lambda: clock[0])
    monkeypatch.setattr(sharedmod.time, "sleep", lambda seconds: clock.__setitem__(0, clock[0] + seconds))
    monkeypatch.setattr(sharedmod.uidump, "snapshot", snapshot)
    args = [NS(), Path("/tmp/ui"), NS(poll=lambda: None)]
    if operation == "quit_unmodified_viewer":
        args.append(sharedmod.SOURCE_NAME)
    getattr(sharedmod, operation)(*args)
    assert observed == [budget, budget - 4.5, budget - 9.0]


@pytest.mark.parametrize("operation,budget", [("finder_focus_desktop", 32.0),
                                              ("quit_unmodified_viewer", 28.0)])
@pytest.mark.parametrize("late_reply", [False, True])
def test_shared_folder_absent_owner_exhausts_budget_without_input(monkeypatch, operation, budget, late_reply):
    import run_siliconsheep_shared_folder as sharedmod
    from types import SimpleNamespace as NS
    clock = [0.0]
    observed = []

    def snapshot(*args, timeout):
        observed.append(timeout)
        clock[0] += timeout
        if late_reply:
            return NS(render=lambda: "late authority")
        raise TimeoutError("owned reply missing")

    monkeypatch.setattr(sharedmod.time, "monotonic", lambda: clock[0])
    monkeypatch.setattr(sharedmod.time, "sleep", lambda seconds: clock.__setitem__(0, clock[0] + seconds))
    monkeypatch.setattr(sharedmod.uidump, "snapshot", snapshot)
    args = [NS(), Path("/tmp/ui"), NS(poll=lambda: None)]
    if operation == "quit_unmodified_viewer":
        args.append(sharedmod.SOURCE_NAME)
    with pytest.raises(sharedmod.siliconsheep.AcceptanceError):
        getattr(sharedmod, operation)(*args)
    assert observed == [budget]


@pytest.mark.parametrize("elapsed,may_type", [(4.0, True), (90.0, False)])
def test_shared_folder_duplicate_ownership_uses_remaining_budget(monkeypatch, tmp_path, elapsed, may_type):
    import run_siliconsheep_shared_folder as sharedmod
    from types import SimpleNamespace as NS
    clock = [0.0]
    input_events = []
    owner = NS(foreground_process=_shared_owner("Finder"), modal_active=False,
               menu_bar=NS(menus=[NS(title="File"), NS(title="Special")]),
               front_window=lambda: NS(title="Unix"), render=lambda: "late Unix reply")

    def snapshot(*args, timeout):
        assert timeout == 90.0
        clock[0] += elapsed
        return owner

    monkeypatch.setattr(sharedmod.time, "monotonic", lambda: clock[0])
    monkeypatch.setattr(sharedmod.time, "sleep", lambda seconds: clock.__setitem__(0, clock[0] + seconds))
    monkeypatch.setattr(sharedmod.uidump, "snapshot", snapshot)
    duplicate = tmp_path / "copy"
    monkeypatch.setattr(sharedmod, "wait_for_duplicate", lambda *a, **kw: duplicate)
    vnc = NS(type_text=lambda *a, **kw: input_events.append("type"),
             key=lambda *a: input_events.append("duplicate"))
    if may_type:
        assert sharedmod.duplicate_with_convergence(vnc, tmp_path, ui=tmp_path) == duplicate
        assert input_events == ["type", "duplicate"]
    else:
        with pytest.raises(sharedmod.siliconsheep.AcceptanceError, match="within 90.0s"):
            sharedmod.duplicate_with_convergence(vnc, tmp_path, ui=tmp_path)
        assert input_events == []


def test_shared_folder_dropped_viewer_quit_retries_before_finder_input(monkeypatch):
    import run_siliconsheep_shared_folder as sharedmod
    from types import SimpleNamespace as NS
    viewer = NS(foreground_process=_shared_owner("SimpleText"), modal_active=False,
                menu_bar=NS(menus=[NS(title="Apple", items=[NS(text="About SimpleText...")])]),
                front_window=lambda: NS(title=sharedmod.SOURCE_NAME), render=lambda: "viewer")
    finder = NS(foreground_process=_shared_owner("Finder"), modal_active=False, menu_bar=NS(menus=[NS(title="File", items=[]), NS(title="Special", items=[])]))
    snapshots = iter([viewer, viewer, finder, finder, finder])
    monkeypatch.setattr(sharedmod.uidump, "snapshot", lambda *a, **k: next(snapshots))
    monkeypatch.setattr(sharedmod.time, "sleep", lambda *_: None)
    keys = []
    sharedmod.quit_unmodified_viewer(NS(key=keys.append), Path("/tmp/ui"),
                                    NS(poll=lambda: None), sharedmod.SOURCE_NAME)
    assert keys == ["super-q", "super-q"]


def test_shared_folder_quit_refuses_unknown_document(monkeypatch):
    import run_siliconsheep_shared_folder as sharedmod
    from types import SimpleNamespace as NS
    snap = NS(modal_active=False,
              menu_bar=NS(menus=[NS(title="Apple", items=[NS(text="About SimpleText...")])]),
              front_window=lambda: NS(title="user-document"), render=lambda: "unknown viewer")
    monkeypatch.setattr(sharedmod.uidump, "snapshot", lambda *a, **k: snap)
    keys = []
    with pytest.raises(sharedmod.siliconsheep.AcceptanceError, match="ownership is unmeasured"):
        sharedmod.quit_unmodified_viewer(NS(key=keys.append), Path("/tmp/ui"),
                                        NS(poll=lambda: None), sharedmod.SOURCE_NAME)
    assert keys == []


def test_shared_folder_empty_foreign_window_list_is_not_finder(monkeypatch):
    import run_siliconsheep_shared_folder as sharedmod
    from types import SimpleNamespace as NS
    utility = NS(modal_active=False, menu_bar=NS(menus=[NS(title="Utility")]), windows=[],
                 raw={"screen": {"width": 640, "height": 480}}, render=lambda: "utility")
    finder = NS(foreground_process=_shared_owner("Finder"), modal_active=False, menu_bar=NS(menus=[NS(title="File"), NS(title="Special")]), windows=[])
    snapshots = iter([utility, finder, finder, finder])
    monkeypatch.setattr(sharedmod.uidump, "snapshot", lambda *a, **k: next(snapshots))
    monkeypatch.setattr(sharedmod.time, "sleep", lambda *_: None)
    clicks = []
    sharedmod.finder_focus_desktop(NS(click_when_converged=lambda *xy: clicks.append(xy)),
                                  Path("/tmp/ui"), NS(poll=lambda: None))
    assert clicks == [(620, 460)]


def test_shared_folder_focus_refuses_visible_nonfinder_document(monkeypatch):
    import run_siliconsheep_shared_folder as sharedmod
    from types import SimpleNamespace as NS
    doc = NS(visible=True, role=None, suspect=False,
             content_bounds=NS(left=4, top=40, right=575, bottom=461))
    snap = NS(modal_active=False, menu_bar=NS(menus=[NS(title="File")]),
              windows=[doc], render=lambda: "host523.txt")
    monkeypatch.setattr(sharedmod.uidump, "snapshot", lambda *a, **k: snap)
    with pytest.raises(sharedmod.siliconsheep.AcceptanceError, match="does not own"):
        sharedmod.finder_focus_desktop(NS(), Path("/tmp/ui"), NS(poll=lambda: None))


def test_shared_folder_quit_requires_finder_after_desktop_activation(monkeypatch):
    import run_siliconsheep_shared_folder as sharedmod
    from types import SimpleNamespace as NS
    utility = NS(modal_active=False, menu_bar=NS(menus=[]),
                 front_window=lambda: NS(title="", content_bounds=NS(left=0, top=0, right=0, bottom=0)),
                 raw={"screen": {"width": 640, "height": 480}}, windows=[])
    finder = NS(foreground_process=_shared_owner("Finder"), modal_active=False, menu_bar=NS(menus=[NS(title="File"), NS(title="Special")]))
    snapshots = iter([utility, utility, finder, finder, finder])
    monkeypatch.setattr(sharedmod.uidump, "snapshot", lambda *a, **k: next(snapshots))
    monkeypatch.setattr(sharedmod.time, "sleep", lambda *_: None)
    keys = []
    clicks = []
    sharedmod.quit_unmodified_viewer(NS(key=keys.append, click_when_converged=lambda *xy: clicks.append(xy)),
                                    Path("/tmp/ui"), NS(poll=lambda: None), sharedmod.SOURCE_NAME)
    assert keys == []
    assert clicks == [(620, 460), (620, 460)]


def test_shared_folder_desktop_requires_finder_after_unreadable_owner_activation(monkeypatch):
    import run_siliconsheep_shared_folder as sharedmod
    from types import SimpleNamespace as NS
    unknown = NS(modal_active=False, menu_bar=NS(menus=[]), windows=[],
                 raw={"screen": {"width": 640, "height": 480}})
    finder = NS(foreground_process=_shared_owner("Finder"), modal_active=False, menu_bar=NS(menus=[NS(title="File"), NS(title="Special")]), windows=[])
    snapshots = iter([unknown, unknown, finder, finder, finder])
    monkeypatch.setattr(sharedmod.uidump, "snapshot", lambda *a, **k: next(snapshots))
    monkeypatch.setattr(sharedmod.time, "sleep", lambda *_: None)
    clicks = []
    sharedmod.finder_focus_desktop(NS(click_when_converged=lambda *xy: clicks.append(xy)),
                                  Path("/tmp/ui"), NS(poll=lambda: None))
    assert clicks == [(620, 460), (620, 460)]


def test_shared_folder_desktop_activation_refuses_overlapping_window():
    import run_siliconsheep_shared_folder as sharedmod
    from types import SimpleNamespace as NS
    bounds = NS(left=0, top=0, right=640, bottom=480)
    snap = NS(raw={"screen": {"width": 640, "height": 480}},
              windows=[NS(visible=True, content_bounds=bounds, struct_bounds=bounds)])
    with pytest.raises(sharedmod.siliconsheep.AcceptanceError, match="overlaps"):
        sharedmod.activate_desktop_candidate(NS(), snap)


def test_shared_folder_desktop_activation_skips_desktop_backdrop_role():
    import run_siliconsheep_shared_folder as sharedmod
    from types import SimpleNamespace as NS
    calls = []
    vnc = NS(set_guest_geometry=lambda *xy: calls.append(("geometry", xy)),
             click_when_converged=lambda *xy: calls.append(("click", xy)))
    desktop_bounds = NS(left=0, top=20, right=640, bottom=480)
    zero_bounds = NS(left=0, top=0, right=0, bottom=0)
    snap = NS(raw={"screen": {"width": 640, "height": 480}},
              windows=[NS(visible=True, role="desktop",
                          content_bounds=desktop_bounds, struct_bounds=zero_bounds)])
    sharedmod.activate_desktop_candidate(vnc, snap)
    assert calls == [("geometry", (640, 480)), ("click", (620, 460))]


def test_shared_folder_desktop_activation_refuses_document_over_desktop_backdrop():
    import run_siliconsheep_shared_folder as sharedmod
    from types import SimpleNamespace as NS
    desktop_bounds = NS(left=0, top=20, right=640, bottom=480)
    doc_bounds = NS(left=500, top=400, right=640, bottom=480)
    snap = NS(raw={"screen": {"width": 640, "height": 480}},
              windows=[
                  NS(visible=True, role="desktop",
                     content_bounds=desktop_bounds, struct_bounds=desktop_bounds),
                  NS(visible=True, role="document",
                     content_bounds=doc_bounds, struct_bounds=doc_bounds),
              ])
    with pytest.raises(sharedmod.siliconsheep.AcceptanceError, match="overlaps"):
        sharedmod.activate_desktop_candidate(NS(), snap)


def test_exchange_disk_main_enables_foreground_snapshots(monkeypatch):
    import run_siliconsheep_exchange_disk as exchmod
    from sse2e import uidump
    observed = []

    def fake_main(argv=None):
        observed.append(uidump._foreground_requests.get())
        return 0

    monkeypatch.setattr(exchmod, "_main", fake_main)
    assert exchmod.main([]) == 0
    assert observed == [True]
    assert uidump._foreground_requests.get() is False


def test_webview_import_qualification_requires_owned_unique_rpc(monkeypatch):
    import os
    from types import SimpleNamespace
    import run_siliconsheep_exchange_disk as exchange

    opened = []
    monkeypatch.setattr(exchange.installer, "packaged_console", opened.append)
    owner = os.getpid()
    adapter = SimpleNamespace(console_owner_pid=owner)
    line = "[RPC] C2.0 server listening at /tmp/ss-rpc/slot0.sock\n"
    for pid, log in [(owner, ""), (owner, line + line), (None, line), (owner+1, line)]:
        adapter.console_owner_pid = pid
        with pytest.raises(exchange.siliconsheep.AcceptanceError, match="owned SDL3"):
            exchange.qualification_console(adapter, log)
    assert not opened
    adapter.console_owner_pid = owner
    exchange.qualification_console(adapter, line)
    assert opened == [Path("/tmp/ss-rpc/slot0.sock")]


def test_exchange_disk_qualify_imported_vm_enables_foreground_snapshots_directly(tmp_path, monkeypatch):
    import run_siliconsheep_exchange_disk as exchmod
    from sse2e import uidump
    from types import SimpleNamespace as NS

    log = tmp_path / "boot.log"
    log.write_text("[CUDA] authentic guest POWERDOWN acknowledged\n")
    observed = []

    monkeypatch.setattr(
        exchmod, "launch_to_finder",
        lambda *a, **k: (NS(), NS(), log, NS()),
    )
    monkeypatch.setattr(exchmod.installer, "quit_first_boot_assistant", lambda *a, **k: None)
    monkeypatch.setattr(exchmod.optical, "wait_for_installed", lambda *a, **k: None)
    monkeypatch.setattr(exchmod, "wait_for_content_indexing", lambda *a, **k: None)
    monkeypatch.setattr(
        exchmod.shared_gate, "finder_focus_desktop",
        lambda *a, **k: observed.append(uidump._foreground_requests.get()),
    )
    monkeypatch.setattr(exchmod.installer, "stop_authentically", lambda *a, **k: None)

    assert uidump._foreground_requests.get() is False
    got = exchmod.qualify_imported_vm(NS(), "vm1", tmp_path, tmp_path / "ui", 5900, focus_desktop=True)
    assert got == log
    assert observed == [True]
    assert uidump._foreground_requests.get() is False


def test_shared_folder_desktop_activation_syncs_guest_canvas_geometry():
    import run_siliconsheep_shared_folder as sharedmod
    from types import SimpleNamespace as NS
    calls = []
    vnc = NS(set_guest_geometry=lambda *xy: calls.append(("geometry", xy)),
             click_when_converged=lambda *xy: calls.append(("click", xy)))
    snap = NS(raw={"screen": {"width": 640, "height": 480}}, windows=[])
    sharedmod.activate_desktop_candidate(vnc, snap)
    assert calls == [("geometry", (640, 480)), ("click", (620, 460))]


def test_shared_folder_finder_qualification_ignores_missing_owner_but_needs_fresh_positive(monkeypatch):
    import run_siliconsheep_shared_folder as sharedmod
    from types import SimpleNamespace as NS
    unknown = NS(modal_active=False, menu_bar=NS(menus=[]), windows=[])
    finder = NS(foreground_process=_shared_owner("Finder"), modal_active=False, menu_bar=NS(menus=[NS(title="File"), NS(title="Special")]), windows=[])
    snapshots = iter([finder, unknown, finder, unknown, finder])
    monkeypatch.setattr(sharedmod.uidump, "snapshot", lambda *a, **k: next(snapshots))
    monkeypatch.setattr(sharedmod.time, "sleep", lambda *_: None)
    sharedmod.finder_focus_desktop(NS(), Path("/tmp/ui"), NS(poll=lambda: None))


def test_shared_folder_missing_terminal_owner_cannot_finish_qualification(monkeypatch):
    import run_siliconsheep_shared_folder as sharedmod
    from types import SimpleNamespace as NS
    unknown = NS(modal_active=False, menu_bar=NS(menus=[]), windows=[], render=lambda: "unknown")
    finder = NS(foreground_process=_shared_owner("Finder"), modal_active=False, menu_bar=NS(menus=[NS(title="File"), NS(title="Special")]), windows=[])
    snapshots = iter([finder, finder] + [unknown] * 6)
    monkeypatch.setattr(sharedmod.uidump, "snapshot", lambda *a, **k: next(snapshots))
    monkeypatch.setattr(sharedmod.time, "sleep", lambda *_: None)
    with pytest.raises(sharedmod.siliconsheep.AcceptanceError, match="did not close"):
        sharedmod.finder_focus_desktop(NS(), Path("/tmp/ui"), NS(poll=lambda: None))


# #2502: boot-log shapes copied from retained runs (trimmed). 10-18 post-Restart target
# stall: key down, then nothing from the idle hook while the guest naps.
_KEY_HELD_LOG = (
    "[GCLK] guest_s=30.481 wall_s=30.481 cpu_s=unread nap_s=4.488 ratio=1.000\n"
    "[BOOT] host shutdown requested — ADB Power key down\n"
    "[HB 40s] blocks=425M (2.1M/s) comp=115256 | cpu=51%\n"
    "[GCLK] guest_s=60.489 wall_s=60.489 cpu_s=unread nap_s=29.109 ratio=1.000\n"
)
# 10-17 installer stall: key released, no dialog, guest busy (nap frozen).
_NO_DIALOG_LOG = (
    "[BOOT] host shutdown requested — ADB Power key down\n"
    "[BOOT] Power key up; waiting for Shut Down dialog held_idle_samples=4 required=4\n"
    "[GCLK] guest_s=300.573 wall_s=300.575 cpu_s=unread nap_s=52.970 ratio=1.000\n"
)
# Passing Restart: one foreign-process settle sample is normal, not a stall.
_RESTART_PASS_LOG = (
    "[BOOT] host restart requested — ADB Power key down\n"
    "[BOOT] Power key up; waiting for Shut Down dialog held_idle_samples=4 required=4\n"
    "[APP] frontApp='Finder' modal=1 win=0x12e0930 title='' ticks=3565\n"
    "[BOOT] modal candidate fw=012e0930 visible=1 items=000430bc default=1\n"
    "[BOOT] Shut Down dialog settle: sample from another process context ignored (1 so far)\n"
    "[BOOT] action control ready fw=012e0930 item=4 control=012e5874 guest_ticks=30\n"
    "[BOOT] confirming stable Shut Down/Restart dialog (ADB 'R' key, attempt 1)\n"
    "[BOOT] dialog cleared; awaiting guest RESET\n"
    "[CUDA] authentic guest RESET acknowledged; exiting for relaunch (#460)\n"
)
_RESET_ACK = "[CUDA] authentic guest RESET acknowledged; exiting for relaunch (#460)\n"
# #2502: emulator receipts, shaped like the rep1 RAM image (Command held, NMI latched,
# no debugger). The request line is pre-press, so it carries verdict=none.
_RECEIPT_REQUEST = (
    "[POWER-RECEIPT] when=request kind=shutdown t=+0.0s phase=0 "
    "KeyMap=00000000000080000000000000000000 mods=cmd BFF=00 C2C=00 AF0=0000 "
    "MacJmp=00000000 SysErrPC=00000000 SysErrSR=0000 r24=5000b1a0 r24_microbug=0 verdict=none\n"
)
_RECEIPT_MICROBUG = (
    "[POWER-RECEIPT] when=waiting+20s kind=shutdown t=+20.0s phase=2 "
    "KeyMap=00000000000080000000000000000000 mods=cmd BFF=80 C2C=80 AF0=0000 "
    "MacJmp=00000000 SysErrPC=000ae39e SysErrSR=2000 r24=50004e10 r24_microbug=1 "
    "verdict=microbug-nmi\n"
)
_MICROBUG_LOG = (
    "[BOOT] host shutdown requested — ADB Power key down\n" + _RECEIPT_REQUEST +
    "[BOOT] Power key up; waiting for Shut Down dialog held_idle_samples=4 required=4\n" +
    _RECEIPT_MICROBUG
)


@pytest.mark.parametrize("text,signature", [
    ("[READY] desktop settled\n", "request-unconsumed"),
    (_KEY_HELD_LOG, "power-key-held"),
    (_NO_DIALOG_LOG, "no-dialog-after-key-up"),
    (_NO_DIALOG_LOG + "[BOOT] modal candidate fw=1 visible=1 items=2 default=1\n",
     "dialog-not-ready"),
    (_RESTART_PASS_LOG.replace(_RESET_ACK, ""), "confirmed-no-ack"),
    (_RESTART_PASS_LOG, "acknowledged"),
    (_MICROBUG_LOG, "microbug-nmi"),
    # A request-time receipt alone (verdict=none) does not name MicroBug.
    (_NO_DIALOG_LOG.replace("down\n", "down\n" + _RECEIPT_REQUEST, 1), "no-dialog-after-key-up"),
    # An NMI while the key is still held (the 10-08 captured shape) is still MicroBug.
    (_KEY_HELD_LOG + _RECEIPT_MICROBUG, "microbug-nmi"),
    # An acknowledged power-down outranks any receipt.
    (_RESTART_PASS_LOG + _RECEIPT_MICROBUG.replace("kind=shutdown", "kind=restart"),
     "acknowledged"),
])
def test_host_power_sequence_names_where_it_stopped(text, signature):
    assert native.classify_host_power_sequence(text)["signature"] == signature


def test_host_power_sequence_reads_the_last_request_and_its_own_ack():
    # A Restart's RESET ack must not satisfy a later Shut Down request in the same text.
    seq = native.classify_host_power_sequence(_RESTART_PASS_LOG + _KEY_HELD_LOG)
    assert seq["requestKind"] == "shutdown"
    assert seq["signature"] == "power-key-held"
    assert seq["napSecondsAtLastGclkBeforeRequest"] == (30.481, 4.488)
    assert seq["napSecondsAfterRequest"] == [(60.489, 29.109)]
    restart = native.classify_host_power_sequence(_RESTART_PASS_LOG)
    assert restart["foreignSettleSamples"] == 1
    assert restart["markerLines"]["keyUp"] == 2


def test_boundary_stop_timeout_still_fails_and_keeps_evidence(monkeypatch, tmp_path):
    log = tmp_path / "boot.log"
    log.write_text(_KEY_HELD_LOG)

    def timed_out(vm_home, proc, **_kwargs):
        raise installer.siliconsheep.AcceptanceError("authentic guest shutdown timed out")

    monkeypatch.setattr(installer, "stop_authentically", timed_out)
    with pytest.raises(native.JourneyError,
                       match="^post-restart-target: authentic guest shutdown timed out$"):
        native.stop_packaged_boundary(tmp_path, _FakeProc(None), log, tmp_path,
                                      "post-restart-target")
    receipt = json.loads((tmp_path / "post-restart-target-shutdown.json").read_text())
    assert receipt["error"] == "authentic guest shutdown timed out"
    assert receipt["supervisorExitCode"] is None
    assert receipt["powerSequence"]["signature"] == "power-key-held"
    assert (tmp_path / "post-restart-target-boot.log").read_text() == _KEY_HELD_LOG


def test_boundary_stop_success_writes_receipt_without_error(monkeypatch, tmp_path):
    log = tmp_path / "boot.log"
    log.write_text(_RESTART_PASS_LOG)
    monkeypatch.setattr(installer, "stop_authentically", lambda vm_home, proc, **_kwargs: None)
    native.stop_packaged_boundary(tmp_path, _FakeProc(0), log, tmp_path, "mutated-target")
    receipt = json.loads((tmp_path / "mutated-target-shutdown.json").read_text())
    assert receipt["error"] is None and receipt["supervisorExitCode"] == 0
    assert receipt["powerSequence"]["signature"] == "acknowledged"


# #2524: installer exit evidence (TERM-DUMP drain + exit RAM image) and its retention.
def test_installer_failure_evidence_is_default_on_and_installer_only(monkeypatch, tmp_path):
    monkeypatch.delenv(installer.FAILURE_EVIDENCE_ENV, raising=False)
    monkeypatch.delenv("NS_E2E_INSTALL_JIT_POINTER_CHASE_ONCE", raising=False)
    artifacts = tmp_path / "artifacts"
    armed = installer.launch_overlays(tmp_path / "ui", failure_evidence=artifacts)
    assert armed["NS_TERM_DUMP"] == "1"
    assert armed["NS_EXIT_RAMDUMP"] == str(artifacts / installer.INSTALLER_EXIT_RAM_IMAGE)
    assert armed["NS_M18_ATA_ACCESS_RING"] == "256"   # #2604/#2524 exit-only ring
    # #3161: the ring resolves exact access-time guest PCs directly without arming any
    # dispatch observer bit, so NS_M18_ATA_ACCESS_RING_PC and NS_E2E_INSTALL_ATA_RING_PC
    # are retired.
    assert "NS_M18_ATA_ACCESS_RING_PC" not in armed
    assert not hasattr(installer, "ATA_RING_PC_ENV")
    # Target boots pass no artifacts dir, so their shutdown contract (require_dump is
    # keyed on NS_TERM_DUMP in the target overlays) is unchanged.
    target = installer.launch_overlays(tmp_path / "target-ui")
    assert "NS_TERM_DUMP" not in target and "NS_EXIT_RAMDUMP" not in target


@pytest.mark.parametrize("limit", [0, 256])
def test_installer_ata_ring_overrides_only_the_ring(monkeypatch, tmp_path, limit):
    monkeypatch.delenv(installer.FAILURE_EVIDENCE_ENV, raising=False)
    default = installer.launch_overlays(tmp_path, failure_evidence=tmp_path / "evidence")
    selected = installer.launch_overlays(
        tmp_path, failure_evidence=tmp_path / "evidence", ata_access_ring_limit=limit)
    assert selected == {**default, "NS_M18_ATA_ACCESS_RING": str(limit)}


@pytest.mark.parametrize("argv, evidence, message", [
    (["--copy-phase-only"], "1", "fresh --packaged --copy-phase-only"),
    (["--packaged"], "1", "fresh --packaged --copy-phase-only"),
    (["--packaged", "--copy-phase-only", "--inspect-initial"], "1",
     "fresh --packaged --copy-phase-only"),
    (["--packaged", "--copy-phase-only"], "0", "TERM/RAM failure evidence"),
])
def test_installer_ata_ring_refuses_outside_copy_arm(monkeypatch, capsys, argv, evidence, message):
    monkeypatch.setenv(installer.FAILURE_EVIDENCE_ENV, evidence)
    parser = native.live_parser()
    argv = [*argv, "--ata-access-ring", "off"]
    with pytest.raises(SystemExit, match="2"):
        native._main(argv, parser, parser.parse_args(argv))
    assert message in capsys.readouterr().err


@pytest.mark.parametrize("value,forwarded", [("0", "0"), ("1", "1"), ("", None), ("yes", None), (None, None)])
def test_jump_cache_ram_switch_reaches_every_launch(monkeypatch, tmp_path, value, forwarded):
    # #2927 C4 stage 4: a matched OFF/ON pair runs one binary, so the runner must forward the
    # emulator switch into the installer AND the target boots, and only for 0/1 (unset keeps the
    # emulator default, which the boot log's [JIT-ILOOKUP-RAM] ram_tgt= line names).
    if value is None:
        monkeypatch.delenv(installer.JUMP_CACHE_RAM_ENV, raising=False)
    else:
        monkeypatch.setenv(installer.JUMP_CACHE_RAM_ENV, value)
    launches = (installer.launch_overlays(tmp_path / "ui", failure_evidence=tmp_path / "a"),
                installer.launch_overlays(tmp_path / "target-ui"))
    for overlays in launches:
        assert overlays.get("NS_JIT_JUMP_CACHE_RAM") == forwarded


@pytest.mark.parametrize("value,forwarded", [("0", "0"), ("1", "1"), ("verify", "verify"), ("", None), ("yes", None),
                                             (None, None)])
def test_jump_cache_ram_ir0_switch_reaches_every_launch(monkeypatch, tmp_path, value, forwarded):
    # #3218: the IR=0 arm's matched pair runs one binary, so the runner must forward its switch into
    # the installer AND the target boots, only for 0/1, and independently of the stage-1 switch.
    monkeypatch.delenv(installer.JUMP_CACHE_RAM_ENV, raising=False)
    if value is None:
        monkeypatch.delenv(installer.JUMP_CACHE_RAM_IR0_ENV, raising=False)
    else:
        monkeypatch.setenv(installer.JUMP_CACHE_RAM_IR0_ENV, value)
    launches = (installer.launch_overlays(tmp_path / "ui", failure_evidence=tmp_path / "a"),
                installer.launch_overlays(tmp_path / "target-ui"))
    for overlays in launches:
        assert overlays.get("NS_JIT_JUMP_CACHE_RAM_IR0") == forwarded
        assert "NS_JIT_JUMP_CACHE_RAM" not in overlays


@pytest.mark.parametrize("value,forwarded", [("1", "1"), ("0", None), ("", None), (None, None)])
def test_exc_rate_sample_switch_reaches_every_launch(monkeypatch, tmp_path, value, forwarded):
    # #3218 review: the once-per-second exception/sector receipt must reach the installer and the
    # target boots so a copy window can be cut exactly; only "1" arms it.
    if value is None:
        monkeypatch.delenv(installer.EXC_RATE_SAMPLE_ENV, raising=False)
    else:
        monkeypatch.setenv(installer.EXC_RATE_SAMPLE_ENV, value)
    launches = (installer.launch_overlays(tmp_path / "ui", failure_evidence=tmp_path / "a"),
                installer.launch_overlays(tmp_path / "target-ui"))
    for overlays in launches:
        assert overlays.get("NS_EXC_RATE_SAMPLE") == forwarded


@pytest.mark.parametrize("value,forwarded", [("100000", "100000"), ("0", None), ("x", None), (None, None)])
def test_exc_log_window_switch_reaches_every_launch(monkeypatch, tmp_path, value, forwarded):
    # #3218 review: a diagnostic run widens the per-exception detail print; only a positive integer.
    if value is None:
        monkeypatch.delenv(installer.EXC_LOG_WINDOW_ENV, raising=False)
    else:
        monkeypatch.setenv(installer.EXC_LOG_WINDOW_ENV, value)
    for overlays in (installer.launch_overlays(tmp_path / "ui", failure_evidence=tmp_path / "a"),
                     installer.launch_overlays(tmp_path / "target-ui")):
        assert overlays.get("NS_EXC_LOG_WINDOW") == forwarded


@pytest.mark.parametrize("value,forwarded", [("0", "0"), ("1", "1"), ("", None), ("yes", None), (None, None)])
def test_mmio_patch_reach_switch_reaches_every_launch(monkeypatch, tmp_path, value, forwarded):
    # #3174: the fixed/rollback comparison runs one binary, so the switch must reach the
    # installer AND the target boots, and only for 0/1 (unset keeps the emulator default).
    if value is None:
        monkeypatch.delenv(installer.MMIO_PATCH_REACH_ENV, raising=False)
    else:
        monkeypatch.setenv(installer.MMIO_PATCH_REACH_ENV, value)
    launches = (installer.launch_overlays(tmp_path / "ui", failure_evidence=tmp_path / "a"),
                installer.launch_overlays(tmp_path / "target-ui"))
    for overlays in launches:
        assert overlays.get("NS_JIT_MMIO_PATCH_REACH") == forwarded


@pytest.mark.parametrize("value,forwarded", [("0", "0"), ("1", "1"), ("", None), ("yes", None), (None, None)])
def test_mmio_patch_raw_load_switch_reaches_every_launch(monkeypatch, tmp_path, value, forwarded):
    # #3174: the raw-load on/rollback comparison runs one binary, so the switch must reach the
    # installer AND the target boots, and only for 0/1 (unset keeps the emulator default).
    if value is None:
        monkeypatch.delenv(installer.MMIO_PATCH_RAW_LOAD_ENV, raising=False)
    else:
        monkeypatch.setenv(installer.MMIO_PATCH_RAW_LOAD_ENV, value)
    launches = (installer.launch_overlays(tmp_path / "ui", failure_evidence=tmp_path / "a"),
                installer.launch_overlays(tmp_path / "target-ui"))
    for overlays in launches:
        assert overlays.get("NS_JIT_MMIO_PATCH_RAW_LOAD") == forwarded


@pytest.mark.parametrize("value,forwarded", [("0", "0"), ("1", "1"), ("", None), ("yes", None), (None, None)])
def test_mmio_site_id_switch_reaches_every_launch(monkeypatch, tmp_path, value, forwarded):
    # #3242: the site-id on/rollback comparison runs one binary, so the switch must reach the
    # installer AND the target boots, and only for 0/1 (unset keeps the emulator default).
    if value is None:
        monkeypatch.delenv(installer.MMIO_SITE_ID_ENV, raising=False)
    else:
        monkeypatch.setenv(installer.MMIO_SITE_ID_ENV, value)
    launches = (installer.launch_overlays(tmp_path / "ui", failure_evidence=tmp_path / "a"),
                installer.launch_overlays(tmp_path / "target-ui"))
    for overlays in launches:
        assert overlays.get("NS_JIT_MMIO_SITE_ID") == forwarded


@pytest.mark.parametrize("value,forwarded", [("0", "0"), ("1", "1"), ("", None), ("yes", None), (None, None)])
def test_xlate_fast_hit_switch_reaches_every_launch(monkeypatch, tmp_path, value, forwarded):
    # #3174 WP6: the on/rollback comparison runs one binary, so the switch must reach the
    # installer AND the target boots, and only for 0/1 (unset keeps the emulator default).
    if value is None:
        monkeypatch.delenv(installer.XLATE_FAST_HIT_ENV, raising=False)
    else:
        monkeypatch.setenv(installer.XLATE_FAST_HIT_ENV, value)
    launches = (installer.launch_overlays(tmp_path / "ui", failure_evidence=tmp_path / "a"),
                installer.launch_overlays(tmp_path / "target-ui"))
    for overlays in launches:
        assert overlays.get("NS_JIT_XLATE_FAST_HIT") == forwarded


@pytest.mark.parametrize("value,forwarded", [("1", "1"), ("0", None), ("", None), (None, None)])
def test_mmio_refusal_census_switch_reaches_every_launch(monkeypatch, tmp_path, value, forwarded):
    # #3174: the refused-site census is a diagnostic arm; only literal 1 arms it, in every launch.
    if value is None:
        monkeypatch.delenv(installer.MMIO_REFUSAL_CENSUS_ENV, raising=False)
    else:
        monkeypatch.setenv(installer.MMIO_REFUSAL_CENSUS_ENV, value)
    launches = (installer.launch_overlays(tmp_path / "ui", failure_evidence=tmp_path / "a"),
                installer.launch_overlays(tmp_path / "target-ui"))
    for overlays in launches:
        assert overlays.get("NS_JIT_MMIO_REFUSAL_CENSUS") == forwarded


@pytest.mark.parametrize("value,armed", [("0", False), ("1", True), ("", True)])
def test_installer_failure_evidence_opt_out_is_only_zero(monkeypatch, tmp_path, value, armed):
    monkeypatch.delenv("NS_E2E_INSTALL_JIT_POINTER_CHASE_ONCE", raising=False)
    monkeypatch.setenv(installer.FAILURE_EVIDENCE_ENV, value)
    overlays = installer.launch_overlays(tmp_path, failure_evidence=tmp_path)
    assert ("NS_EXIT_RAMDUMP" in overlays) is armed
    assert ("NS_TERM_DUMP" in overlays) is armed
    assert ("NS_M18_ATA_ACCESS_RING" in overlays) is armed


def _exit_ramdump_log(image: Path) -> str:
    # Shapes from ns_ram_image_write()/ns_exit_ramdump in sheepshaver_glue.cpp.
    return (f"[EXIT-RAMDUMP] ARMED file={image} (no ring; written at exit)\n"
            "[CUDA] authentic guest POWERDOWN acknowledged\n"
            f"[EXIT-RAMDUMP] file={image} RAMSize=10000000 wrote=268435456 unreadable=0 "
            "io_failed=0 image=268435456 COMPLETE\n")


def test_retire_installer_exit_image_deletes_on_pass_and_keeps_the_line(tmp_path):
    artifacts = tmp_path / "art dir"           # the printer path may contain spaces
    artifacts.mkdir()
    image = artifacts / installer.INSTALLER_EXIT_RAM_IMAGE
    image.write_bytes(b"\0" * 4096)
    log = tmp_path / "boot.log"
    log.write_text(_exit_ramdump_log(image))
    receipt = installer.retire_installer_exit_image(artifacts, log)
    assert not image.exists()
    assert receipt["retained"] is False and receipt["bytes"] == 4096
    assert receipt["armedInLog"] is True
    assert receipt["exitLine"].endswith(" COMPLETE")
    assert f"file={image} RAMSize=" in receipt["exitLine"]


def test_retire_installer_exit_image_ignores_another_runs_line(tmp_path):
    log = tmp_path / "boot.log"
    log.write_text(_exit_ramdump_log(tmp_path / "other" / installer.INSTALLER_EXIT_RAM_IMAGE))
    receipt = installer.retire_installer_exit_image(tmp_path, log)
    assert receipt["armedInLog"] is False and receipt["exitLine"] is None
    assert receipt["reason"].startswith("no image on disk")


def test_installer_copy_failure_never_reaches_image_retirement():
    # Retention is by construction: the PASS-only call sits after the copy stage and the
    # authentic-POWERDOWN check, so a FAIL/UNMEASURED raise keeps the image. Pin the order.
    import inspect
    source = inspect.getsource(native._main)
    copy = source.index("copy_timing = run_installer_copy_stage(")
    assert copy < source.index("stop_installer_after_copy(")
    assert ("ui, failure_evidence=artifacts, ata_access_ring_limit=ata_access_ring_limit)"
            in source)

def test_host_power_sequence_ignores_receipts_from_an_earlier_request():
    # A MicroBug receipt from a previous boot generation must not name a later request.
    seq = native.classify_host_power_sequence(_MICROBUG_LOG + _RESTART_PASS_LOG)
    assert seq["signature"] == "acknowledged"
    assert seq["powerReceipts"] == []


def test_boundary_microbug_timeout_names_the_signature_and_still_fails(monkeypatch, tmp_path):
    log = tmp_path / "boot.log"
    log.write_text(_MICROBUG_LOG)

    def timed_out(vm_home, proc, **_kwargs):
        raise installer.siliconsheep.AcceptanceError("authentic guest shutdown timed out")

    monkeypatch.setattr(installer, "stop_authentically", timed_out)
    with pytest.raises(native.JourneyError,
                       match=r"^restored-target: authentic guest shutdown timed out "
                             r"\(power-sequence signature: microbug-nmi\)$"):
        native.stop_packaged_boundary(tmp_path, _FakeProc(None), log, tmp_path,
                                      "restored-target")
    receipt = json.loads((tmp_path / "restored-target-shutdown.json").read_text())
    assert receipt["powerSequence"]["signature"] == "microbug-nmi"
    assert len(receipt["powerSequence"]["powerReceipts"]) == 2


# #2502: progress-aware shutdown wait, timeout capture and per-boundary target evidence.
def _wait_result(verdict, reason, *, exit_code=None):
    from sse2e import shutdown_wait
    result = shutdown_wait.WaitResult(policy=shutdown_wait.WaitPolicy(base_s=90.0),
                                      exit_code=exit_code, verdict=verdict, reason=reason)
    result.load = {"request": {"load1": 11.0, "load5": 11.7}, "confirm": None,
                   "timeout": {"load1": 12.0, "load5": 11.4}}
    return result


def test_boundary_load_confounded_timeout_is_unmeasured_and_keeps_its_image(monkeypatch,
                                                                            tmp_path):
    log = tmp_path / "boot.log"
    log.write_text(_RESTART_PASS_LOG.replace(_RESET_ACK, ""))
    image = tmp_path / installer.target_exit_ram_image("mutated-target")
    image.write_bytes(b"\0" * 4096)
    wait = _wait_result("UNMEASURED", "load-confounded shutdown: in-band progress continued "
                                      "to the 300 s cap at load5=11.40 > 4")
    capture = {"signal": "SIGTERM", "emulatorPid": 4242, "sent": True, "exited": True}
    seen = {}

    def timed_out(vm_home, proc, **kwargs):
        seen.update(kwargs)
        raise installer.ShutdownTimeout(wait.error_text(), wait, capture)

    monkeypatch.setattr(installer, "stop_authentically", timed_out)
    with pytest.raises(native.JourneyUnmeasured,
                       match="^mutated-target: UNMEASURED: load-confounded shutdown"):
        native.stop_packaged_boundary(tmp_path, _FakeProc(None), log, tmp_path,
                                      "mutated-target")
    assert seen == {"boot_log": log, "capture": True}
    receipt = json.loads((tmp_path / "mutated-target-shutdown.json").read_text())
    assert receipt["schema"] == "native-boundary-shutdown/2"
    assert receipt["shutdownWait"]["verdict"] == "UNMEASURED"
    assert receipt["shutdownWait"]["load"]["timeout"]["load5"] == 11.4
    assert receipt["timeoutCapture"] == capture
    assert receipt["exitRamImage"]["retained"] is True and image.exists()
    assert receipt["powerSequence"]["signature"] == "confirmed-no-ack"


def test_boundary_stall_timeout_stays_a_plain_fail(monkeypatch, tmp_path):
    log = tmp_path / "boot.log"
    log.write_text(_KEY_HELD_LOG)
    wait = _wait_result("FAIL", "shutdown stalled: no in-band progress for 89 s (window 60 s)")

    def timed_out(vm_home, proc, **_kwargs):
        raise installer.ShutdownTimeout(wait.error_text(), wait, None)

    monkeypatch.setattr(installer, "stop_authentically", timed_out)
    with pytest.raises(native.JourneyError) as excinfo:
        native.stop_packaged_boundary(tmp_path, _FakeProc(None), log, tmp_path,
                                      "restored-target")
    assert not isinstance(excinfo.value, native.JourneyUnmeasured)
    assert "authentic guest shutdown timed out (shutdown stalled" in str(excinfo.value)
    receipt = json.loads((tmp_path / "restored-target-shutdown.json").read_text())
    assert receipt["shutdownWait"]["verdict"] == "FAIL"


def test_boundary_pass_retires_its_target_image(monkeypatch, tmp_path):
    log = tmp_path / "boot.log"
    image = tmp_path / installer.target_exit_ram_image("post-restart-target")
    image.write_bytes(b"\0" * 4096)
    log.write_text(_exit_ramdump_log(image))
    monkeypatch.setattr(installer, "stop_authentically",
                        lambda vm_home, proc, **_kwargs: _wait_result("EXITED", "", exit_code=0))
    native.stop_packaged_boundary(tmp_path, _FakeProc(0), log, tmp_path, "post-restart-target")
    receipt = json.loads((tmp_path / "post-restart-target-shutdown.json").read_text())
    assert not image.exists()
    assert receipt["exitRamImage"]["retained"] is False
    assert receipt["exitRamImage"]["exitLine"].endswith(" COMPLETE")
    assert receipt["shutdownWait"]["outcome"] == "exited"


def test_target_boundaries_carry_per_boundary_exit_evidence(monkeypatch, tmp_path):
    monkeypatch.delenv(installer.FAILURE_EVIDENCE_ENV, raising=False)
    monkeypatch.delenv("NS_E2E_INSTALL_JIT_POINTER_CHASE_ONCE", raising=False)
    name = installer.target_exit_ram_image("mutated-target")
    assert name == "mutated-target-ram-exit.bin"
    armed = installer.launch_overlays(tmp_path / "target-ui", failure_evidence=tmp_path,
                                      evidence_image=name)
    assert armed["NS_TERM_DUMP"] == "1" and armed["NS_EXIT_RAMDUMP"] == str(tmp_path / name)
    assert armed["NS_M18_ATA_ACCESS_RING"] == "256"
    import inspect
    source = inspect.getsource(native._main)
    for boundary in ("post-restart-target", "mutated-target", "restored-target"):
        assert f'installer.target_exit_ram_image("{boundary}")' in source


def test_unmeasured_refusal_is_written_only_when_the_driver_asked(tmp_path):
    path = tmp_path / "refusal.json"
    assert native.write_unmeasured_refusal("x", env={}) is False
    assert native.write_unmeasured_refusal(
        "detail", env={native.REFUSAL_FILE_ENV: str(path), native.REFUSAL_NONCE_ENV: "n1"})
    record = json.loads(path.read_text())
    assert record == {"nonce": "n1", "state": "load-confounded-shutdown", "detail": "detail"}


class _WaitingProc:
    """A supervisor that never exits on its own; it exits once SIGTERM reached the emulator."""

    def __init__(self):
        self.killed = False

    def wait(self, timeout=None):
        import subprocess
        if self.killed:
            return 0
        raise subprocess.TimeoutExpired("slot", timeout)

    def poll(self):
        return 0 if self.killed else None


def test_stop_authentically_timeout_captures_the_exact_emulator(monkeypatch, tmp_path):
    proc = _WaitingProc()
    sent = []

    def fake_kill(pid, sig):
        sent.append((pid, sig))
        if sig == installer.signal.SIGTERM:
            proc.killed = True

    (tmp_path / "boot.log").write_text("")
    monkeypatch.setattr(installer, "managed_emulator_lease", lambda home: (4242, tmp_path))
    monkeypatch.setattr(installer.os, "kill", fake_kill)
    monkeypatch.setattr(installer, "PACKAGED_SHUTDOWN_BASE_S", 0.0)
    monkeypatch.setenv("NS_E2E_SHUTDOWN_PROGRESS_CAP_S", "0")
    with pytest.raises(installer.ShutdownTimeout) as excinfo:
        installer.stop_authentically(tmp_path, proc, capture=True)
    assert sent == [(4242, installer.signal.SIGUSR1), (4242, installer.signal.SIGTERM)]
    assert excinfo.value.wait.verdict == "FAIL"           # no request line: never extended
    assert excinfo.value.capture["exited"] is True
    assert isinstance(excinfo.value, installer.siliconsheep.AcceptanceError)


def test_stop_authentically_without_capture_does_not_signal_again(monkeypatch, tmp_path):
    proc = _WaitingProc()
    sent = []
    monkeypatch.setattr(installer, "managed_emulator_lease", lambda home: (4242, None))
    monkeypatch.setattr(installer.os, "kill", lambda pid, sig: sent.append(sig))
    monkeypatch.setattr(installer, "PACKAGED_SHUTDOWN_BASE_S", 0.0)
    monkeypatch.setenv("NS_E2E_SHUTDOWN_PROGRESS_CAP_S", "0")
    with pytest.raises(installer.ShutdownTimeout) as excinfo:
        installer.stop_authentically(tmp_path, proc)
    assert sent == [installer.signal.SIGUSR1]
    assert excinfo.value.capture is None


def test_preformatted_target_skips_drive_setup_and_refuses_an_initialize_prompt():
    """#2640: keyed on the recorded disk format, and a returning prompt FAILS, never gets clicked."""
    source = Path(native.__file__).read_text()
    key = source.index('profile.get("system_disk_format") == "preformatted"')
    branch = source.index("if preformatted:\n            selection_evidence", key)
    blank = source.index("        else:\n", branch)
    body = source[branch:blank]
    assert 'raise JourneyError("pre-formatted target still produced an Initialize/"' in body
    assert '"Initialize" in texts or "unreadable" in texts' in body
    assert "uidump.sync_guest_geometry(vnc, volume)" in body   # clicks follow (#2090)
    assert "finder_open_and_wait" not in body and "Drive Setup\", window_title" not in body
    assert source.index('finder_open_and_wait(vnc, ui, proc, "Utilities")') > blank


def test_lease_env_home_tolerates_a_mac_named_disk_path():
    """#2653: the lease env= line is unquoted; an apostrophe in the disk path must not abort."""
    lease = ("label=siliconsheep\n"
             "env=NS_M18_DEV_ATA=1 NS_M18_ATA_IMAGE=/L/k.sheepvm/Ken's Test Mac 9.dsk "
             "HOME=/L/k.sheepvm\nemu_pid=1\n")
    assert installer.lease_env_home(lease) == "/L/k.sheepvm"
    assert installer.lease_env_home("env=NS_X=1\n") is None
    assert installer.lease_env_home("label=x\n") is None


def test_packaged_log_cold_boot_refuses_stale_log_with_restart_marker(tmp_path):
    """Verify cold launches (expected_generation=1) refuse stale previous logs."""
    vm_home = tmp_path / "vm"
    vm_home.mkdir()
    boot_log = vm_home / "boot.log"
    # Even if previous log contains the restart marker and [SYSV]
    boot_log.write_text(
        "[SYSV] osVersion=0x0922\n[READY] desktop settled\n"
        "[RESTART] machine reset/rebind complete\n"
        "[SYSV] osVersion=0x0922\n[READY] desktop settled\n"
    )

    class DummyProc:
        def poll(self):
            return None

    proc = DummyProc()
    # Cold boot (expected_generation=1) MUST NOT return current == previous.
    res = installer.wait_for_new_packaged_boot_log(
        vm_home, boot_log, proc, timeout=0.1, expected_generation=1,
    )
    assert res is None

    # But restart validation (expected_generation=2) DOES accept the same boot.log.
    res2 = installer.wait_for_new_packaged_boot_log(
        vm_home, boot_log, proc, timeout=0.1, expected_generation=2,
    )
    assert res2 == boot_log


def test_direct_rust_packaged_boot_log_and_lease_discovery(tmp_path, monkeypatch):
    vm_home = (tmp_path / "mac.sheepvm").resolve()
    logs_dir = vm_home / "logs"
    logs_dir.mkdir(parents=True)
    log_a = logs_dir / "1700000001.log"
    log_b = logs_dir / "1700000002.log"
    log_a.write_text("[READY] desktop settled\n")
    log_b.write_text("[READY] desktop settled\n[RESTART] machine reset/rebind complete\n")
    (vm_home / "last_run.log").symlink_to(log_a)

    class DummyProc:
        def poll(self):
            return None

    proc = DummyProc()
    assert installer.wait_for_packaged_boot_log(vm_home, proc, timeout=0.2) == log_a

    # New direct-Rust launch updates last_run.log to a new timestamped log.
    (vm_home / "last_run.log").unlink()
    (vm_home / "last_run.log").symlink_to(log_b)
    assert installer.wait_for_new_packaged_boot_log(
        vm_home, log_a, proc, timeout=0.2, expected_generation=1,
    ) == log_b
    assert installer.wait_for_new_packaged_boot_log(
        vm_home, log_b, proc, timeout=0.2, expected_generation=2,
    ) == log_b

    # Direct-Rust emulator PID discovery works via launch-receipt.json and ps fallback.
    monkeypatch.setenv("NS_SLOTS_ROOT", str(tmp_path / "no-slots"))
    (vm_home / "launch-receipt.json").write_text(json.dumps({
        "schema": 1,
        "vmId": vm_home.name,
        "emulatorPid": 4242,
        "launcherPid": 4000,
        "emulatorPath": "/app/SheepShaver",
        "startedUnixMs": 1700000000000,
    }))
    monkeypatch.setattr(installer.os, "kill", lambda pid, sig: None)
    monkeypatch.setattr(
        installer.subprocess, "run",
        lambda cmd, **kw: SimpleNamespace(
            returncode=0,
            stdout=f"/app/SheepShaver --config {vm_home}/prefs --nvram-id x\n",
        ),
    )
    assert installer.managed_emulator_lease(vm_home) == (4242, None)

    # Foreign prefix must be rejected.
    monkeypatch.setattr(
        installer.subprocess, "run",
        lambda cmd, **kw: SimpleNamespace(
            returncode=0,
            stdout=f"/app/SheepShaver --config {vm_home}-foreign/prefs\n",
        ),
    )
    with pytest.raises(installer.siliconsheep.AcceptanceError):
        installer.managed_emulator_lease(vm_home)


def test_guest_console_is_vnc_for_a_port_and_rpc_for_a_socket(monkeypatch):
    # #29: direct slot boots keep VNC; packaged launches (no VNC listener) use RPC/SHM.
    made = {}
    monkeypatch.setattr(native, "Vnc", lambda port: made.setdefault("vnc", port))
    monkeypatch.setattr(installer, "packaged_console", lambda path: made.setdefault("rpc", path))
    native.open_guest_console(5901)
    native.open_guest_console(Path("/tmp/ss-rpc/slot0.sock"))
    assert made == {"vnc": 5901, "rpc": Path("/tmp/ss-rpc/slot0.sock")}


def test_unique_rpc_socket_is_unmeasured_without_one_listener():
    with pytest.raises(native.JourneyUnmeasured, match="no unique RPC listener"):
        native.unique_rpc_socket("[SYSV] osVersion=0x0922\n", "native installer")


def test_packaged_installer_endpoint_skips_vnc(tmp_path, monkeypatch):
    log = tmp_path / "boot.log"
    log.write_text("[RPC] C2.0 server listening at /tmp/ss-rpc/slot0.sock\n"
                   "[SYSV] osVersion=0x0922\n")
    monkeypatch.setattr(native.run_newworld, "wait_for_text",
                        lambda *a, **k: (log.read_text(), 1.0))
    monkeypatch.setattr(native, "vnc_port", lambda *_: pytest.fail("packaged path read VNC prefs"))
    guest = SimpleNamespace(sysv="0922", name="Mac OS 9.2.2")
    endpoint, sysv = native.wait_for_installer_endpoint(log, None, guest, rpc_console=True)
    assert endpoint == Path("/tmp/ss-rpc/slot0.sock") and sysv == 1.0


def test_power_receipts_accept_pmu_powerbook_tag():
    # #37: on a battery-powered host the app boots the PowerBook profile, whose engine
    # tags the same authentic receipts "[PMU]" instead of "[CUDA]".
    from sse2e import session
    pmu = ("[PMU] authentic guest RESET acknowledged; unwinding CPU\n"
           "[PMU] authentic guest POWERDOWN acknowledged; Shutdown complete.\n")
    cuda = pmu.replace("[PMU]", "[CUDA]")
    for text in (pmu, cuda):
        assert session.powerdown_ack_count(text) == 1
        assert session.reset_ack_count(text) == 1
    assert session.powerdown_ack_count(pmu + cuda) == 2
    assert session.powerdown_ack_count("[ADB] authentic guest POWERDOWN acknowledged\n") == 0


def test_power_sequence_marks_pmu_acknowledgement():
    import run_native_atapi_install as journey
    for tag, kind, what in (("[PMU]", "shutdown", "POWERDOWN"), ("[PMU]", "restart", "RESET"),
                            ("[CUDA]", "shutdown", "POWERDOWN")):
        text = (f"[BOOT] host {kind} requested - ADB Power key down\n"
                "[BOOT] Power key up\n"
                f"{tag} authentic guest {what} acknowledged; Shutdown complete.\n")
        markers = journey.classify_host_power_sequence(text)["markerLines"]
        assert markers["acknowledged"] == 3, (tag, kind)


@pytest.fixture
def product_slot(tmp_path, monkeypatch):
    slot = tmp_path / "slot0"
    run = slot / "runs" / "target"
    run.mkdir(parents=True)
    log = run / "boot.log"
    log.touch()
    lease = slot / "lease"
    binary = tmp_path / "SheepShaver"
    label = "e2e-native-atapi-target-boot"
    lease.write_text(
        f"rundir={run}\nstart=101\nwrapper_pid=202\nemu_pid=303\nlabel={label}\nbinary={binary}\n"
    )
    processes = {
        101: {"ppid": 1, "stat": "S", "command": "sheep"},
        202: {"ppid": 101, "stat": "S", "command": "ss-slot-boot.sh"},
        303: {"ppid": 202, "stat": "S", "command": str(binary)},
    }
    monkeypatch.setenv("NS_SLOTS_ROOT", str(tmp_path))
    monkeypatch.setattr(native.session, "_host_processes", lambda: processes)
    monkeypatch.setattr(native.session.HostExclusiveLease, "_pid_alive", staticmethod(processes.__contains__))
    events = []
    proc = SimpleNamespace(pid=101, poll=lambda: None,
                           send_signal=lambda sig: events.append(("wrapper", sig)),
                           wait=lambda timeout: events.append(("wait", 101)) or 0)
    monkeypatch.setattr(os, "kill", lambda pid, sig: events.append((pid, sig)))
    return proc, log, lease, events, dict(invocation_start=100, expected_binary=binary, label=label)


def test_product_shutdown_signals_leased_emulator_and_waits_for_relay(product_slot):
    proc, log, _, events, options = product_slot
    guard = native.bind_product_target(proc, log, **options)
    result = native.stop(proc, boot_log=log, product_guard=guard)
    assert result.exit_code == 0
    assert events == [(303, native.signal.SIGUSR1), ("wait", 101)]


def test_product_shutdown_refuses_replaced_lease(product_slot):
    proc, log, lease, events, options = product_slot
    guard = native.bind_product_target(proc, log, **options)
    lease.write_text(lease.read_text().replace("start=101", "start=102"))
    with pytest.raises(native.JourneyInconclusive, match="rolled over"):
        native.stop(proc, boot_log=log, product_guard=guard)
    assert not events


def test_product_shutdown_refuses_foreign_boot_log(product_slot, tmp_path):
    proc, _, _, events, options = product_slot
    foreign = tmp_path / "boot.log"
    foreign.touch()
    with pytest.raises(native.JourneyInconclusive, match="log differs"):
        native.bind_product_target(proc, foreign, **options)
    assert not events


def test_direct_slot_shutdown_still_signals_wrapper(product_slot):
    proc, log, _, events, _ = product_slot
    native.stop(proc, boot_log=log)
    assert events == [("wrapper", native.signal.SIGUSR1), ("wait", 101)]


def test_product_shutdown_refuses_another_launcher(product_slot):
    proc, log, _, events, options = product_slot
    guard = native.bind_product_target(proc, log, **options)
    other = SimpleNamespace(pid=404, poll=lambda: None)
    with pytest.raises(native.JourneyInconclusive, match="another launcher"):
        native.stop(other, boot_log=log, product_guard=guard)
    assert not events
