"""Offline tests for the modal-alert detector (no emulator/boot).

Proves the detector is falsifiable both ways: it names a blocking alert (and its text) as
MODAL-AWAITING-INPUT, and it stays clean on an idle Finder desktop and on early-boot noise
-- the two states a real boot cycles through that must NOT be scored as "awaiting input".
"""
import json
from pathlib import Path

from sse2e import modal_alert, uidump

FIX = Path(__file__).parent / "fixtures"


def _load(name):
    return uidump.Snapshot(json.loads((FIX / name).read_text()))


# ---- TRUE POSITIVES: a blocking dialog with a clickable button ---------------------------

def test_vm_not_enough_alert_awaits_input_and_surfaces_text():
    v = modal_alert.classify(_load("uidump-vm-not-enough-alert.json"))
    assert v.awaiting_input is True
    assert v.buttons == ["OK"]
    assert v.default_button == "OK"
    assert "not enough Virtual Memory" in v.text
    # It fires DESPITE the uncalibrated modality/modalActive fields saying "not modal".
    assert v.modality == "modeless"
    assert v.modal_active is False
    assert v.log_line().startswith('[MODAL] awaiting input: "There is not enough Virtual Memory')


def test_assistant_quit_alert_is_awaiting_input_pre1046():
    # Legacy pre-#1046 fixture (actionable=None on every item): the structural fallback
    # (enabled + not-hidden button) must still classify it as awaiting input.
    v = modal_alert.classify(_load("uidump-assistant-quit-alert.json"))
    assert v.awaiting_input is True
    assert "OK" in v.buttons and "Cancel" in v.buttons
    assert v.default_button == "OK"


def test_finder_with_background_alert_awaits_input():
    v = modal_alert.classify(_load("uidump-finder-with-background-alert.json"))
    assert v.awaiting_input is True
    assert v.buttons == ["OK"]


def test_classic_modal_save_dialog_awaits_input():
    v = modal_alert.classify(_load("ui_two_windows.json"))
    assert v.awaiting_input is True
    assert "Save" in v.buttons
    assert "Save changes?" in v.text


# ---- TRUE NEGATIVES: no blocking dialog -> must NOT fire ----------------------------------

def test_idle_finder_desktop_is_not_a_modal():
    v = modal_alert.classify(_load("uidump-finder-desktop-idle.json"))
    assert v.awaiting_input is False
    assert v.reason == "front-window-not-a-dialog"
    assert v.log_line() == "[MODAL] none (front-window-not-a-dialog)"


def test_empty_window_list_is_not_a_modal():
    snap = uidump.Snapshot({"schemaVersion": 1, "backend": "A", "windows": []})
    v = modal_alert.classify(snap)
    assert v.awaiting_input is False
    assert v.reason == "no-front-window"


def test_suspect_front_window_is_not_a_modal():
    # Early boot: WindowRecord pointers not valid yet. A suspect dialog must not be scored
    # as a parked alert (that is unsettled-guest noise, not user-input-blocked).
    snap = uidump.Snapshot({
        "schemaVersion": 1, "backend": "A", "frontWindowIndex": 0,
        "windows": [{
            "index": 0, "title": "", "windowClass": "dialog", "isDialog": True,
            "active": True, "visible": True, "suspect": True,
            "contentBounds": {"left": 0, "top": 0, "right": 0, "bottom": 0},
            "structBounds": {"left": 0, "top": 0, "right": 0, "bottom": 0},
            "items": [{"index": 1, "type": "button", "text": "OK", "enabled": True,
                       "rect": {"left": 0, "top": 0, "right": 10, "bottom": 10}}],
        }],
    })
    v = modal_alert.classify(snap)
    assert v.awaiting_input is False
    assert v.reason == "front-window-suspect"


def test_dialog_without_clickable_button_is_not_awaiting_input():
    # A bare progress dialog: frontmost dialog, but nothing to click. Reported, not claimed.
    snap = uidump.Snapshot({
        "schemaVersion": 1, "backend": "A", "frontWindowIndex": 0,
        "windows": [{
            "index": 0, "title": "", "windowClass": "dialog", "isDialog": True,
            "active": True, "visible": True,
            "contentBounds": {"left": 100, "top": 100, "right": 400, "bottom": 200},
            "structBounds": {"left": 100, "top": 100, "right": 400, "bottom": 200},
            "items": [{"index": 1, "type": "staticText", "text": "Copying files...",
                       "rect": {"left": 110, "top": 110, "right": 390, "bottom": 130}}],
        }],
    })
    v = modal_alert.classify(snap)
    assert v.awaiting_input is False
    assert v.reason == "front-dialog-has-no-clickable-button"
    assert v.text == "Copying files..."


# ---- #1045: DialogRecord mechanical fact vs WDEF-variant inference ------------------------

def test_dbox_proc_alert_dialog_record_and_variant_inference_agree():
    """Positive control: a dBoxProc-variant (1) alert. The mechanical fact
    (frontWindowIsDialogRecord) and the WDEF-variant inference (modality/modalActive) AGREE --
    the calibrated case, unlike the modeless alert below."""
    snap = uidump.Snapshot({
        "schemaVersion": 1, "backend": "A", "frontWindowIndex": 0,
        "modalActive": True, "frontWindowIsDialogRecord": True,
        "windows": [{
            "index": 0, "title": "Alert", "windowClass": "dialog", "isDialog": True,
            "modality": "modal", "wdefVariant": 1, "modalitySource": "wdefVariant",
            "active": True, "visible": True,
            "contentBounds": {"left": 100, "top": 100, "right": 400, "bottom": 200},
            "structBounds": {"left": 100, "top": 100, "right": 400, "bottom": 200},
            "items": [{"index": 1, "type": "button", "text": "OK", "enabled": True,
                       "rect": {"left": 300, "top": 170, "right": 380, "bottom": 190}}],
        }],
    })
    v = modal_alert.classify(snap)
    assert v.awaiting_input is True
    assert v.modality == "modal"
    assert v.modal_active is True
    assert v.front_window_is_dialog_record is True


def test_modeless_dialog_dialog_record_alone_does_not_assert_modal():
    """Negative control: a DialogRecord (frontWindowIsDialogRecord=True) whose WDEF variant does
    NOT decode to modal/movableModal -- modality/modalActive read "modeless"/False even though the
    window IS mechanically a dialog. Mirrors the captured Setup Assistant quit alert (#1028): a
    bare DialogRecord fact must never be read as an assertion of runtime modality."""
    snap = uidump.Snapshot({
        "schemaVersion": 1, "backend": "A", "frontWindowIndex": 0,
        "modalActive": False, "frontWindowIsDialogRecord": True,
        "windows": [{
            "index": 0, "title": "", "windowClass": "dialog", "isDialog": True,
            "modality": "modeless", "wdefVariant": 2, "modalitySource": "wdefVariant",
            "active": True, "visible": True,
            "contentBounds": {"left": 100, "top": 100, "right": 400, "bottom": 200},
            "structBounds": {"left": 100, "top": 100, "right": 400, "bottom": 200},
            "items": [{"index": 1, "type": "button", "text": "OK", "enabled": True,
                       "rect": {"left": 300, "top": 170, "right": 380, "bottom": 190}}],
        }],
    })
    v = modal_alert.classify(snap)
    # The structural detector still fires (a clickable button IS on screen) -- proving the
    # calibration-free decision never depended on modalActive/frontWindowIsDialogRecord.
    assert v.awaiting_input is True
    assert v.modality == "modeless"
    assert v.modal_active is False
    assert v.front_window_is_dialog_record is True


def test_legacy_fixture_has_no_front_window_is_dialog_record():
    """A pre-#1045 snapshot has no `frontWindowIsDialogRecord` key. Its absence must read as
    unmeasured (None), never coerced to False -- the same unmeasured-vs-false convention #1046
    established for `liveState`."""
    v = modal_alert.classify(_load("uidump-assistant-quit-alert.json"))
    assert v.front_window_is_dialog_record is None


# ---- from_file / CLI plumbing ------------------------------------------------------------

def test_from_file_matches_classify():
    p = FIX / "uidump-vm-not-enough-alert.json"
    assert modal_alert.from_file(p).awaiting_input is True


def test_cli_snapshot_exit_codes(capsys):
    rc = modal_alert._main(["--snapshot", str(FIX / "uidump-vm-not-enough-alert.json")])
    assert rc == 10                                   # 10 == awaiting input
    assert "awaiting input" in capsys.readouterr().out

    rc = modal_alert._main(["--snapshot", str(FIX / "uidump-finder-desktop-idle.json")])
    assert rc == 0
    assert "[MODAL] none" in capsys.readouterr().out
