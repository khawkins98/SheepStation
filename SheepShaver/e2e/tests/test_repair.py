from types import SimpleNamespace

import pytest
from PIL import Image

from sse2e import repair
from sse2e.repair import (
    DiskRepairStuckError,
    MAX_DISMISS_ATTEMPTS,
    completed_disk_repair_button,
    is_completed_disk_repair_frame,
)
from sse2e.uidump import Snapshot


def _repair_snapshot(*, completed: bool) -> Snapshot:
    status = (
        "Verification and repairs completed successfully."
        if completed else "Disk First Aid is checking your hard disk."
    )
    # Real guest behavior (#848/#852): the default button's live title flips Stop -> Done on
    # completion. The fixture mirrors that so tests exercise the button-title signal, not just
    # the (often-unavailable) inline status text.
    button_text = "Done" if completed else "Stop"
    return Snapshot({
        "backend": "A",
        "modalActive": True,
        "frontWindowIndex": 0,
        "windows": [{
            "index": 0,
            "title": "",
            "windowClass": "dialog",
            "isDialog": True,
            "active": True,
            "visible": True,
            "collapsed": False,
            "contentBounds": {"left": 88, "top": 45, "right": 550, "bottom": 300},
            "structBounds": {"left": 88, "top": 45, "right": 550, "bottom": 300},
            "items": [
                {
                    "index": 1,
                    "type": "staticText",
                    "text": "Your computer did not shut down properly. Disk First Aid "
                            "is checking your hard disk and will repair any problems.",
                    "rect": {"left": 166, "top": 84, "right": 520, "bottom": 112},
                },
                {
                    "index": 2,
                    "type": "staticText",
                    "text": status,
                    "rect": {"left": 166, "top": 220, "right": 520, "bottom": 240},
                },
                {
                    "index": 3,
                    "type": "button",
                    "text": button_text,
                    "default": True,
                    "rect": {"left": 468, "top": 250, "right": 532, "bottom": 277},
                },
            ],
        }],
    })


def test_completed_disk_repair_returns_done_button():
    button = completed_disk_repair_button(_repair_snapshot(completed=True))
    assert button is not None
    assert button.text == "Done"


def test_active_disk_repair_is_not_dismissed():
    assert completed_disk_repair_button(_repair_snapshot(completed=False)) is None


def test_unrelated_done_dialog_is_not_dismissed():
    snap = _repair_snapshot(completed=True)
    snap.windows[0].items[0].text = "Setup Assistant"
    snap.windows[0].items[1].text = "Setup completed successfully."
    assert completed_disk_repair_button(snap) is None


def test_completed_disk_repair_is_dismissed_by_button_title_alone():
    # #848: ui_introspect.cpp serializes the STATIC DITL bytes for staticText items, which never
    # change at runtime -- so in the real guest, the status text never actually contains "repairs
    # completed successfully" even after completion. The live default-button title (Stop -> Done)
    # is the only signal that actually changes. This pins that a dialog with the identity text,
    # NO completed-text phrase anywhere, and a live "Done" default button must still be confirmed.
    snap = _repair_snapshot(completed=True)
    snap.windows[0].items[1].text = "Disk First Aid is checking your hard disk."
    assert "repairs completed successfully" not in snap.windows[0].items[1].text.lower()
    button = completed_disk_repair_button(snap)
    assert button is not None
    assert button.text == "Done"


def test_was_not_shut_down_properly_without_disk_first_aid_text_is_dismissed():
    # Real guest wording is "was not shut down properly", not "did not" -- and the completed
    # alert can omit the literal "Disk First Aid" string entirely. This is the exact case
    # disk_repair_test.cpp pins as a C++ regression test; the Python identity check must catch
    # it too, since it is the independent second detection method for the same alert.
    snap = _repair_snapshot(completed=True)
    snap.windows[0].items[0].text = (
        "Your computer crashed or was not shut down properly the last time it was used."
    )
    snap.windows[0].items[1].text = "Verification and repairs completed successfully."
    button = completed_disk_repair_button(snap)
    assert button is not None
    assert button.text == "Done"


def test_visual_repair_signature_rejects_plain_desktop(tmp_path):
    frame = tmp_path / "plain.png"
    Image.new("RGB", (640, 480), (168, 112, 112)).save(frame)
    assert not is_completed_disk_repair_frame(frame)


def test_visual_repair_signature_reports_unsupported_size_instead_of_silent_false(tmp_path):
    """The hashes are calibrated only at 640x480 (see repair-e2e-86.prefs's 800x600 boot). A
    caller must be able to tell "this frame is not a repair alert" apart from "this frame could
    not be evaluated at all" -- the latter must not come back as a quiet False."""
    frame = tmp_path / "800x600.png"
    Image.new("RGB", (800, 600), (168, 112, 112)).save(frame)
    seen = []
    result = is_completed_disk_repair_frame(frame, on_unsupported_size=seen.append)
    assert result is False
    assert seen == [(800, 600)]


class _FakeVnc:
    """Records key/click actions; capture() writes a real image of the given fixed size, so
    is_completed_disk_repair_frame can actually open it."""
    def __init__(self, frame_size=(640, 480)):
        self.frame_size = frame_size
        self.actions = []

    def capture(self, path):
        Image.new("RGB", self.frame_size, (200, 200, 200)).save(path)

    def key(self, name):
        self.actions.append(("key", name))

    def held_click(self, x, y):
        self.actions.append(("click", (x, y)))


def _completed_snapshot() -> Snapshot:
    return _repair_snapshot(completed=True)


def test_check_and_dismiss_raises_named_error_after_attempt_cap(tmp_path, monkeypatch):
    """A completed alert that never actually clears must fail fast with a distinct, named error
    instead of retrying forever (each call is one poll's worth of dismiss attempt)."""
    monkeypatch.setattr(repair.uidump, "snapshot", lambda *a, **k: _completed_snapshot())
    runner = SimpleNamespace(dump_dir="unused")
    vnc = _FakeVnc()

    for _ in range(MAX_DISMISS_ATTEMPTS):
        assert repair.check_and_dismiss(runner, vnc, tmp_path) is True

    with pytest.raises(DiskRepairStuckError, match="four dismiss attempts"):
        repair.check_and_dismiss(runner, vnc, tmp_path)


def test_check_and_dismiss_alternates_enter_and_click(tmp_path, monkeypatch):
    monkeypatch.setattr(repair.uidump, "snapshot", lambda *a, **k: _completed_snapshot())
    runner = SimpleNamespace(dump_dir="unused")
    vnc = _FakeVnc()

    for _ in range(MAX_DISMISS_ATTEMPTS):
        repair.check_and_dismiss(runner, vnc, tmp_path)

    kinds = [kind for kind, _ in vnc.actions]
    assert kinds == ["key", "click", "key", "click"]


def test_check_and_dismiss_saves_evidence_on_first_detection(tmp_path, monkeypatch):
    monkeypatch.setattr(repair.uidump, "snapshot", lambda *a, **k: _completed_snapshot())
    runner = SimpleNamespace(dump_dir="unused")
    vnc = _FakeVnc()

    repair.check_and_dismiss(runner, vnc, tmp_path)

    assert (tmp_path / "00-disk-first-aid-complete.png").exists()
    assert (tmp_path / "00-disk-first-aid-complete.json").exists()


def test_check_and_dismiss_logs_unsupported_resolution_once_per_runner(
        tmp_path, monkeypatch, capsys):
    """repair-e2e-86.prefs boots 800x600, not the 640x480 the visual fallback is calibrated for.
    On that config, no UIDUMP snapshot AND a wrong-size frame must log the mismatch -- but only
    once per boot (runner), not once per 2s poll."""
    def _no_snapshot(*a, **k):
        raise TimeoutError

    monkeypatch.setattr(repair.uidump, "snapshot", _no_snapshot)
    runner = SimpleNamespace(dump_dir="unused")
    vnc = _FakeVnc(frame_size=(800, 600))

    assert repair.check_and_dismiss(runner, vnc, tmp_path) is False
    assert repair.check_and_dismiss(runner, vnc, tmp_path) is False

    out = capsys.readouterr().out
    assert out.count("cannot evaluate 800x600 frames") == 1


def test_check_and_dismiss_logs_unsupported_resolution_again_for_a_new_runner(
        tmp_path, monkeypatch, capsys):
    """The dedup must be scoped to one boot's runner, not leak into the next boot's -- a fresh
    runner (a new boot) must get its own warning, proving the state lives on the object rather
    than a module global that would carry over."""
    def _no_snapshot(*a, **k):
        raise TimeoutError

    monkeypatch.setattr(repair.uidump, "snapshot", _no_snapshot)
    vnc = _FakeVnc(frame_size=(800, 600))

    repair.check_and_dismiss(SimpleNamespace(dump_dir="unused"), vnc, tmp_path)
    repair.check_and_dismiss(SimpleNamespace(dump_dir="unused"), vnc, tmp_path)

    out = capsys.readouterr().out
    assert out.count("cannot evaluate 800x600 frames") == 2
