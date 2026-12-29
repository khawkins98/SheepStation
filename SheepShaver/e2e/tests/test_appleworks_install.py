"""#1880: the AppleWorks setup driver writes a result.json with a verdict.

Mirrors tests/test_photoshop_smoke.py (#1876 / PR #1877): only the slot runner
and its I/O edges are substituted; main() runs its real control flow.
"""

import pytest
import json
from pathlib import Path

from run_newworld_benchmark import LifecycleLeaseError, SlotRunner


def _run_main_with_runner(monkeypatch, tmp_path, runner_class, env=None):
    import run_appleworks_install as install

    media = tmp_path / "system.dsk"
    media.write_bytes(b"disk")
    monkeypatch.setenv("NS_E2E_APPLEWORKS_DISK", str(media))
    for name in ("NS_E2E_APPLEWORKS_PREPARE", "NS_E2E_APPLEWORKS_VERIFY",
                 "NS_E2E_APPLEWORKS_INSPECT", "NS_E2E_APPLEWORKS_TARGET",
                 "NS_E2E_APPLEWORKS_SHARED_SOURCE", "NS_E2E_APPLEWORKS_INSTALLER_DIR"):
        monkeypatch.delenv(name, raising=False)
    for name, value in (env or {}).items():
        monkeypatch.setenv(name, value)
    monkeypatch.setattr(install, "HERE", tmp_path)
    monkeypatch.setattr(install, "SlotRunner", runner_class)
    code = install.main()
    (artifacts,) = (tmp_path / "artifacts").iterdir()
    return code, json.loads((artifacts / "result.json").read_text()), artifacts


def test_guest_exit_first_records_fail_with_slot_exit(monkeypatch, tmp_path):
    class GuestExited(SlotRunner):
        def start(self):
            # What a live read or action raises once the emulator has gone.
            raise LifecycleLeaseError("slot lease names an exited wrapper or emulator")

        def log_text(self):
            return "[EXIT] skipping SDL teardown: exiting from a non-main thread\n"

        def slot_outcome(self):
            return {"exit": 70, "timed_out": False, "relay_exit": 70,
                    "lease_exit_status": "70"}

        def terminate(self):
            pass

    code, result, artifacts = _run_main_with_runner(monkeypatch, tmp_path, GuestExited)
    assert code == 1
    assert result["verdict"] == "FAIL"
    assert result["error"] == "slot lease names an exited wrapper or emulator"
    assert result["slot_outcome"]["exit"] == 70
    assert result["mode"] == "install"
    assert "non-main thread" in (artifacts / "boot.log").read_text()


def test_failure_path_lease_refusal_is_inconclusive_not_traceback(monkeypatch, tmp_path):
    class NeverSettles(SlotRunner):
        def start(self):
            raise RuntimeError("emulator did not expose VNC")

        def log_text(self):
            raise LifecycleLeaseError(
                "slot wrapper did not exit within 30s after its emulator exited")

        def terminate(self):
            pass

    code, result, artifacts = _run_main_with_runner(monkeypatch, tmp_path, NeverSettles)
    assert code == 4
    assert result["verdict"] == "INCONCLUSIVE"
    assert "did not exit within" in result["lease_refusal"]
    assert result["error"] == "emulator did not expose VNC"
    assert "slot_outcome" not in result
    assert not (artifacts / "boot.log").exists()


@pytest.mark.parametrize(("policy_log", "expected"), [
    ("[VM-STATE] policy=guest-controlled source=default (#1897, #3451)\n[VM-STATE] state=guest-controlled", 0),
    ("[VM-STATE] policy=hybrid source=NS_M18_GUEST_VM_OFF=1 (#1897, #3451)\n[VM-STATE] state=hybrid", 0),
    ("", 1),
    ("[VM-STATE] policy=hybrid source=NS_M18_GUEST_VM_OFF=1 (#1897, #3451)\n[VM-STATE] state=guest-controlled source=guest", 1),
])
def test_prepare_policy_verdict_and_outcome(monkeypatch, tmp_path, policy_log, expected):
    import run_appleworks_install as install

    class Passing(SlotRunner):
        def start(self):
            self.run_dir = None

        def vnc_port(self):
            return 5903

        def request_shutdown(self):
            pass

        def wait(self, _timeout):
            return 0

        def log_text(self):
            return policy_log + "\nclean shutdown\n"

        def slot_outcome(self):
            return {"exit": 0, "timed_out": False, "relay_exit": 0,
                    "lease_exit_status": "0"}

        def terminate(self):
            pass

        def attach_console(self, *_args, **_kwargs):
            return FakeVnc(self.vnc_port())

    class FakeVnc:
        def __init__(self, port):
            self.port = port

        def close(self):
            pass

    monkeypatch.setattr(install, "_capture", lambda *args, **kwargs: None)
    monkeypatch.setattr(install.drive, "_await_ready", lambda *args, **kwargs: True)
    monkeypatch.setattr(install.drive, "clean_shutdown", lambda _code, _log: True)
    monkeypatch.setattr(install.time, "sleep", lambda _s: None)
    code, result, _artifacts = _run_main_with_runner(
        monkeypatch, tmp_path, Passing, env={"NS_E2E_APPLEWORKS_PREPARE": "1"})
    assert code == expected
    if expected:
        assert result["verdict"] == "FAIL"
        assert "VM policy" in result["error"]
        return
    assert result["verdict"] == "PASS"
    assert result["mode"] == "prepare"
    assert result["clean_shutdown"] is True
    assert result["slot_outcome"]["exit"] == 0


def test_every_pass_path_goes_through_the_recorder():
    # prepare / inspect / verify / install: each PASS must be printed by the
    # one helper that first writes verdict + slot_outcome to result.json.
    text = Path(__import__("run_appleworks_install").__file__).read_text()
    main_body = text[text.index("def main() -> int:"):]
    assert 'print(f"PASS:' not in main_body
    assert main_body.count("return _finish_pass(") == 4


def test_ocr_unmeasured_is_inconclusive_not_a_guest_fail(monkeypatch, tmp_path):
    """sse2e/ocr.py: an OCR failure or misread may never score FAIL; the log is still kept."""
    from sse2e import ocr

    class OcrBlind(SlotRunner):
        def start(self):
            raise ocr.OcrUnmeasured("tesseract could not read installer UI: bad frame")

        def log_text(self):
            return "[boot] retained for diagnosis\n"

        def slot_outcome(self):
            return None

        def terminate(self):
            pass

    code, result, artifacts = _run_main_with_runner(monkeypatch, tmp_path, OcrBlind)
    assert code == 4
    assert result["verdict"] == "INCONCLUSIVE"
    assert "bad frame" in result["ocr_unmeasured"]
    assert "retained for diagnosis" in (artifacts / "boot.log").read_text()


def test_installer_destination_ignores_desktop_and_prefix_matches():
    from run_appleworks_install import _destination
    assert _destination('Applications on the disk “untitled”', 'untitled')
    assert not _destination('untitled\nApplications on the disk “untitled 2”', 'untitled')
    assert not _destination('untitled\nInstall Location', 'untitled')


def test_installer_requires_same_dialog_and_exact_action():
    from types import SimpleNamespace as NS
    import run_appleworks_install as lane
    owner = NS(psn=42, named=lambda name: name == lane.INSTALLER)
    action = NS(type="button", enabled=True, actionable=True, text="Install", rect=NS(center=(10, 10)))
    dialog = NS(title=lane.INSTALLER, _d={"ptr": "a"}, active=True, visible=True,
                suspect=False, items=[action])
    before = NS(nonce="a", foreground_process=owner, front_dialog=lambda: dialog)
    current = NS(nonce="b", foreground_process=owner, front_dialog=lambda: dialog)
    text = 'applications on the disk "untitled"'
    decide = lambda: lane._installer_action(before, current, text, "untitled", False)
    assert decide() is action
    with pytest.raises(lane.ocr.OcrUnmeasured):
        lane._installer_action(before, current, text, "other", False)
    action.text = "Uninstall"
    assert decide() is None
    action.text = "Install"
    action.actionable = False
    assert decide() is None
    action.actionable = True
    current.front_dialog = lambda: NS(**{**vars(dialog), "_d": {"ptr": "b"}})
    with pytest.raises(RuntimeError, match="dialog changed"):
        decide()
    current.front_dialog = lambda: dialog
    current.foreground_process = NS(psn=43, named=lambda _: False)
    with pytest.raises(RuntimeError, match="dialog changed"):
        decide()


@pytest.mark.parametrize("fresh", [True, False])
def test_installer_restart_requires_new_generation(monkeypatch, fresh):
    from types import SimpleNamespace as NS
    import run_appleworks_install as lane
    now = [0]
    monkeypatch.setattr(lane, "time", NS(monotonic=lambda: now[0],
                                        sleep=lambda _: now.__setitem__(0, 120)))
    ready = "[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=650 (10.8s)\n"
    history = [lane.session.RESET_ACK_MARKER, lane.session.RESTART_REBIND_MARKER, ready]
    log = ["\n".join(history)]
    vnc = NS(held_click=lambda *_: log.extend(history if fresh else [ready]))
    runner = NS(log_text=lambda: "\n".join(log))
    button = NS(rect=NS(center=(1, 2)))
    if fresh:
        lane._restart(runner, vnc, button)
    else:
        with pytest.raises(RuntimeError, match="fresh reset"):
            lane._restart(runner, vnc, button)
