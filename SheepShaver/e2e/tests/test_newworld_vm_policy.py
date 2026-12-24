"""Offline child lifecycle and final timing publication with VM receipts."""
import json
from types import SimpleNamespace
from unittest.mock import MagicMock

import pytest

import run_audio_922 as audio_runner
import run_newworld as nw


DEFAULT = "[VM-STATE] policy=guest-controlled source=default(scope=exact-v02.28/coherent/256MiB) (#1897, #3451)"
HYBRID = "[VM-STATE] policy=hybrid source=NS_M18_GUEST_VM_OFF=1 default_here=guest-controlled (#1897, #3451)"
EXPLICIT_ZERO = ("[VM-STATE] policy=guest-controlled source=NS_M18_GUEST_VM_OFF=0 "
                 "default_here=guest-controlled (#1897, #3451)")


@pytest.mark.parametrize("receipt,pin,foreign,ready,code,reason", [
    (DEFAULT, "", False, True, 0, "Finder"),
    (HYBRID, "1", False, True, 0, "Finder"),
    (DEFAULT, "0", False, True, 3, "expected source=NS_M18_GUEST_VM_OFF=0"),
    (DEFAULT, "0", False, False, 3, "did not reach settled Finder"),
    (DEFAULT, "0", "swap-after-name-check", True, 4, "missing owned boot.log"),
    (DEFAULT, "0", "replace-at-crash", False, 1, "guest exited"),
    (DEFAULT, "0", "replace-before-read", True, 4, "missing owned boot.log"),
    (DEFAULT, "0", "replace-before-read", False, 3, "did not reach settled Finder"),
    (DEFAULT, "0", "replace-after-read", True, 3, "expected source=NS_M18_GUEST_VM_OFF=0"),
    (EXPLICIT_ZERO, "0", "replace-after-read", True, 0, "Finder"),
    (EXPLICIT_ZERO, "0", False, True, 0, "Finder"),
    (HYBRID, "2", False, True, 3, "expected source=NS_M18_GUEST_VM_OFF=2"),
    (HYBRID.replace("OFF=1", "OFF=1234567890123456"), "12345678901234567",
     False, True, 0, "Finder"),
    (HYBRID.replace("OFF=1", "OFF=123456789012345\ufffd"), "123456789012345\u00e9",
     False, True, 0, "Finder"),
    (DEFAULT, "unset-arm", False, True, 0, "Finder"),
    ("[VM-STATE] policy=hybrid source=default(out-of-scope: 64MiB) (#1897, #3451)",
     "unset-arm", False, True, 0, "Finder"),
    (HYBRID, "unset-arm", False, True, 3, "unset VM treatment expected a default decision"),
    (HYBRID, "pinned-arm", False, True, 0, "Finder"),
    (HYBRID, "unset-arm", False, False, 3, "did not reach settled Finder"),
    (DEFAULT, "1", False, True, 3, "expected policy=hybrid"),
    (HYBRID, "0", False, True, 3, "expected policy=guest-controlled"),
    (DEFAULT + "\n[VM-STATE] decision=declined", "", False, True, 3, "declined"),
    (DEFAULT + "\n[CUDA] authentic guest RESET acknowledged", "", False, True, 4, "RESET"),
    ("", "", False, True, 3, "missing [VM-STATE]"),
    (None, "", False, True, 4, "missing owned boot.log"),
    (DEFAULT, "", True, True, 4, "missing owned boot.log"),
    ("", "", False, False, 3, "did not reach settled Finder"),
])
def test_child_finish(tmp_path, monkeypatch, receipt, pin, foreign, ready, code, reason):
    media = tmp_path / "medium"
    binary = tmp_path / "binary"
    media.touch()
    binary.touch()
    slot = tmp_path / "slot"
    slot.mkdir()
    log = slot / "boot.log"
    original_bytes = receipt.encode() if receipt is not None else None
    if foreign == "replace-after-read":
        # Analysis decodes stderr with replacement. Archival must keep its exact bytes.
        original_bytes += b"\nopaque stderr: \xff\n"
    if foreign is True:
        successor = tmp_path / "successor.log"
        successor.write_text(receipt)
        log.symlink_to(successor)
    elif original_bytes is not None:
        log.write_bytes(original_bytes)
    if isinstance(foreign, str):
        successor = tmp_path / "successor.log"
        successor.write_text(DEFAULT if receipt == EXPLICIT_ZERO else EXPLICIT_ZERO)
        original_snapshot = nw.AdmittedBootLog.snapshot
        def swap():
            log.rename(slot / "original.log")
            log.symlink_to(successor)
        def raced_snapshot(bound):
            if foreign in ("replace-before-read", "replace-at-crash"):
                swap()
            data = original_snapshot(bound)
            if foreign == "replace-after-read":
                swap()
            return data
        monkeypatch.setattr(nw.AdmittedBootLog, "snapshot", raced_snapshot)
        if foreign == "swap-after-name-check":
            original_stat = nw.os.stat
            def swap_after_check(path, *args, **kwargs):
                info = original_stat(path, *args, **kwargs)
                if path == "boot.log" and kwargs.get("dir_fd") is not None:
                    swap()
                return info
            monkeypatch.setattr(nw.os, "stat", swap_after_check)
    (slot / "prefs").write_text("vncport 5900\n")
    profile = "newworld-e2e-v0228"
    arm_flags = []
    if pin == "unset-arm":
        arm_flags = ["--arm-label", "off", "--measurement-kind", "control", "--vm-treatment-unset"]
        pin = ""
    elif pin in ("pinned-arm", "0"):
        arm_flags = ["--arm-label", "on", "--measurement-kind", "control"]
        if pin == "pinned-arm":
            pin = "1"
    overlay = f"NS_M18_GUEST_VM_OFF={pin}"
    audio = ["SDL_AUDIODRIVER=disk", "SDL_AUDIO_DISK_OUTPUT_FILE=capture.pcm",
             "NS_AUDIO_OUT_RECEIPT=1", "NS_QUIET_SHUTDOWN=0"]
    overlays = [*audio, *([overlay] if pin else [])]
    resolved = "assets=rom-newworld-922 iso-922\nenv=" + " ".join(overlays)
    def stub(obj, name, value):
        monkeypatch.setattr(obj, name, lambda *a, **kw: value)

    stub(nw, "prepare_baseline_manifest", (tmp_path / "baseline", {}))
    stub(nw, "scenario_and_binary_for", ({"key": "fixture"}, binary, resolved))
    proc = MagicMock(pid=100)
    proc.poll.return_value = None if ready else 0
    stub(nw.subprocess, "Popen", proc)
    reader = MagicMock()
    reader.text.return_value = "BOOT-VERDICT: PASS"
    stub(nw, "OutputReader", reader)
    identity = MagicMock(run_dir=slot, emulator_pid=101)
    identity.to_dict.return_value = {}
    stub(nw, "wait_for_lifecycle_lease", identity)
    stub(nw, "revalidate_lifecycle_lease", None)
    outcome = {"exit": 139, "timed_out": False} if foreign == "replace-at-crash" else None
    stub(nw.RelayExitEvidence, "slot_outcome", outcome)
    stub(nw, "wait_for_text", ("[READY] desktop settled", 1 if ready else None))
    stub(nw, "ready_sysv_error", None)
    stub(nw.observe, "parse_desktop_ready", SimpleNamespace(front_app="Finder", modal=False,
                                                           ticks=123, secs=2))
    stub(nw, "wait_for_socket", True)
    stub(nw, "Vnc", MagicMock())
    stub(nw.time, "sleep", None)
    frame = MagicMock(ok=True)
    frame.to_dict.return_value = {}
    stub(nw.newworld, "assess_frame", frame)
    stub(nw.newworld, "stable_frame_distance", 0)
    clock = MagicMock(valid=True)
    clock.to_dict.return_value = {}
    stub(nw, "wait_for_qualified_guest_clock", (clock, 1))
    stub(nw.guest_clock, "qualify", clock)
    stub(nw.os, "kill", None)
    waited = MagicMock(timed_out=False, exit_code=0)
    waited.to_dict.return_value = {}
    stub(nw.shutdown_wait, "wait_for_shutdown", waited)
    stub(nw, "missing_lifecycle_markers", [])
    stub(nw, "rom_cutover_contract_error", None)
    stub(nw.hle_span, "refusal_error", None)
    stub(nw, "validate_launch_provenance", "")
    stub(nw.newworld, "append_timing_history", None)
    out = tmp_path / "out"
    status = nw.main(["--profile", profile, "--artifact-dir", str(out), "--media", str(media),
                      "--binary", str(binary), "--native-nvram", "off", "--system-alert", "off",
                      "--console-transport", "vnc", "--skip-mouse-capture-rpc",
                      "--pref", "nosound=false", *arm_flags, *nw.env_cli_args(overlays)])
    result = json.loads((out / "timing.json").read_text())
    assert reason in result["reason"]
    assert status == code
    if isinstance(foreign, str):
        assert log.is_symlink()
        if foreign == "replace-after-read":
            assert (out / "boot.log").read_bytes() == original_bytes
        else:
            assert not (out / "boot.log").exists()

    if ready and receipt == DEFAULT and not pin and not foreign and not arm_flags:
        # Exercise the delegated entry: its nonce-bearing PCM overlay must
        # survive in the child launch record before the audio oracle is called.
        audio_out = tmp_path / "audio"
        identity.to_dict.return_value = {"rundir": str(slot)}
        stub(nw, "resolve_iso", str(media))
        def delegate(cmd, **kwargs):
            child = cmd[2:]
            recorded = [child[i + 1] for i, item in enumerate(child) if item == "--env"]
            (slot / "launch").write_text("env=" + " ".join(recorded))
            return SimpleNamespace(returncode=nw.main([
                *child, "--console-transport", "vnc", "--skip-mouse-capture-rpc", "--system-alert", "off"]))
        monkeypatch.setattr(audio_runner.subprocess, "run", delegate)
        stub(audio_runner, "score", {"verdict": "PASS", "reasons": []})
        assert audio_runner.main(["--artifact-dir", str(audio_out), "--binary", str(binary),
                                  "--native-nvram", "off"]) == 0


def test_measured_profile_and_intentionally_unset_arm(tmp_path):
    args = SimpleNamespace(profile="heavy-finder-v0227-vmon", env=[], ab_env=None,
                           ab_pref=None, observer_campaign=False, aa_calibration=False,
                           host_exclusive=True, arm_label=None, measurement_kind=None)
    nw.pin_measured_vm(args)
    assert args.env == []

    args.profile = "newworld-e2e-v0228"
    args.ab_env = "NS_M18_GUEST_VM_OFF"
    args.ab_kind = "control"
    args.boot_timeout = args.shutdown_timeout = 60
    nw.pin_measured_vm(args)
    cmd = nw.child_run_command(args, "medium", tmp_path, args.env, arm="off")
    assert "--vm-treatment-unset" in cmd
    pinned = nw.ab_arm_overlays(args.env, args.ab_env, "1")
    on_cmd = nw.child_run_command(args, "medium", tmp_path, pinned, arm="on")
    assert "--vm-treatment-unset" not in on_cmd
    assert "NS_M18_GUEST_VM_OFF=1" in on_cmd
    args.ab_env = None
    args.arm_label = "off"
    args.vm_treatment_unset = True
    nw.pin_measured_vm(args)
    assert args.env == []


@pytest.mark.parametrize("profile,asset", [
    ("newclassic-iso-922", "rom-newworld-922"),
    ("newworld-e2e", "rom-newworld"),
])
def test_other_contracts_keep_their_verdict(profile, asset):
    assert nw.qualify_vm_result({"profile": profile}, "PASS", "ready", 0, None,
                                f"assets={asset}") == ("PASS", "ready", 0)


def test_functional_lifecycle_consumes_hide_request_before_baseline_and_child(
        tmp_path, monkeypatch):
    # #3672: with NS_E2E_HIDE_WINDOW=1 exported, a baseline lane must pass the (still strict)
    # release-baseline check, launch with the recorded NS_SDL_HIDE_WINDOW=1 overlay, and hand
    # the emulator child an environment without the consumed request (PK-14 parity).
    for name in [name for name in nw.os.environ if name.startswith("NS_")]:
        monkeypatch.delenv(name)
    monkeypatch.setenv("NS_E2E_HIDE_WINDOW", "1")
    media = tmp_path / "medium"
    binary = tmp_path / "binary"
    media.touch()
    binary.touch()
    checked: list[dict] = []

    def generate_evidence(contract, *, ambient_env=None, **_kw):
        # The real validator, on the environment prepare_baseline_manifest really built.
        checked.append(nw.baseline_mod.validate_release_environment(ambient_env))
        return {"baseline": {"id": "fixture"}, "contract_sha256": "0"}

    monkeypatch.setattr(nw.baseline_mod, "generate_evidence", generate_evidence)
    monkeypatch.setattr(nw.baseline_mod, "write_evidence", lambda *_a, **_kw: None)
    monkeypatch.setattr(nw, "baseline_guest_os_error", lambda *_a, **_kw: None)
    monkeypatch.setattr(nw, "scenario_and_binary_for",
                        lambda *_a, **_kw: ({"key": "fixture"}, binary, "assets=\nenv="))
    launches: list[tuple[list[str], dict[str, str]]] = []

    def popen(cmd, **kwargs):
        launches.append((cmd, kwargs["env"]))
        proc = MagicMock(pid=100)
        proc.poll.return_value = 1
        return proc

    monkeypatch.setattr(nw.subprocess, "Popen", popen)
    monkeypatch.setattr(nw, "OutputReader", lambda *_a, **_kw: MagicMock())

    def no_lease(*_a, **_kw):
        raise nw.LifecycleLeaseNotPublished("fixture stops at launch")

    monkeypatch.setattr(nw, "wait_for_lifecycle_lease", no_lease)
    out = tmp_path / "out"
    nw.main(["--profile", "newworld-e2e-v0228", "--artifact-dir", str(out),
             "--media", str(media), "--binary", str(binary), "--native-nvram", "off",
             "--system-alert", "off", "--skip-mouse-capture-rpc"])
    assert checked == [{}]
    (cmd, env), = launches
    assert cmd.count("NS_SDL_HIDE_WINDOW=1") == 1
    assert cmd[cmd.index("NS_SDL_HIDE_WINDOW=1") - 1] == "--env"
    assert "NS_E2E_HIDE_WINDOW" not in env
    result = json.loads((out / "timing.json").read_text())
    assert result["window"] == "hidden (NS_SDL_HIDE_WINDOW=1)"
    assert "NS_SDL_HIDE_WINDOW=1" in result["env_overlays"]
