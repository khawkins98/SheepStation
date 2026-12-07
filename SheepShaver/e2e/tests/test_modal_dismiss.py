"""modal_alert.dismiss_known: answer only expected dialogs, by exact button, and confirm closure."""
import copy
import json
from pathlib import Path

import pytest

from sse2e import modal_alert, uidump

FIXTURES = Path(__file__).parent / "fixtures"


def fixture(name):
    return json.loads((FIXTURES / name).read_text())


def vm_alert():
    return uidump.Snapshot(fixture("uidump-vm-not-enough-alert.json"))


def desktop():
    return uidump.Snapshot(fixture("uidump-finder-desktop-idle.json"))


def save_changes(ptr="0x00c0ffee"):
    """A TCP/IP-style 'Save changes?' alert built from a real Backend-A dialog record."""
    data = fixture("uidump-vm-not-enough-alert.json")
    win = data["windows"][data["frontWindowIndex"]]
    win["ptr"] = ptr
    ok = next(i for i in win["items"] if i["type"] == "button")
    dont = copy.deepcopy(ok)
    dont["text"] = "Don’t Save"
    dont["default"] = False
    dont["index"] = 90
    dont["rect"] = {"left": ok["rect"]["left"] - 100, "top": ok["rect"]["top"],
                    "right": ok["rect"]["right"] - 100, "bottom": ok["rect"]["bottom"]}
    ok["text"] = "Save"
    win["items"].append(dont)
    text = next(i for i in win["items"] if i["type"] == "staticText")
    text["text"] = "Save changes to the current configuration?"
    return uidump.Snapshot(data)


VM_RULE = modal_alert.KnownModal("vm-not-enough", button="OK",
                                 text_contains=("not enough virtual memory",))
DONT_SAVE = modal_alert.KnownModal("tcpip-save-changes", button="Don't Save",
                                   text_contains=("save changes",))
SAVE = modal_alert.KnownModal("tcpip-save-changes", button="Save",
                              text_contains=("save changes",))


class FakeVnc:
    def __init__(self):
        self.clicks = []

    def held_click(self, x, y, *, settle=3.0, hold=0.35):
        self.clicks.append((x, y))


def feed(monkeypatch, sequence):
    items = list(sequence)

    def fake_snapshot(dump_dir, *, timeout=5.0, poll=0.05):
        item = items.pop(0) if len(items) > 1 else items[0]
        if item is None:
            raise TimeoutError("no dump")
        return item

    monkeypatch.setattr(uidump, "snapshot", fake_snapshot)


def test_no_modal_means_nothing_is_clicked(monkeypatch):
    vnc = FakeVnc()
    assert modal_alert.dismiss_known(vnc, "/x", [VM_RULE], snap=desktop()) is None
    assert vnc.clicks == []


def test_known_modal_is_answered_and_confirmed_closed(monkeypatch):
    vnc = FakeVnc()
    alert = vm_alert()
    feed(monkeypatch, [desktop(), desktop()])
    result = modal_alert.dismiss_known(vnc, "/x", [VM_RULE], snap=alert, poll=0)
    assert result.rule is VM_RULE and result.confirm_samples == 2
    ok = next(i for i in alert.front_window().items if i.text == "OK")
    assert vnc.clicks == [ok.rect.center]


def test_exact_label_never_confuses_save_with_dont_save(monkeypatch):
    for rule, label in ((DONT_SAVE, "Don’t Save"), (SAVE, "Save")):
        vnc = FakeVnc()
        snap = save_changes()
        feed(monkeypatch, [desktop(), desktop()])
        modal_alert.dismiss_known(vnc, "/x", [rule], snap=snap, poll=0)
        target = next(i for i in snap.front_window().items if i.text == label)
        assert vnc.clicks == [target.rect.center], label


def test_unknown_modal_is_unmeasured_and_untouched():
    vnc = FakeVnc()
    with pytest.raises(modal_alert.ModalUnmeasured, match="unhandled modal") as caught:
        modal_alert.dismiss_known(vnc, "/x", [DONT_SAVE], snap=vm_alert())
    assert vnc.clicks == []
    assert caught.value.verdict.awaiting_input


def test_a_dialog_that_stays_up_is_unmeasured(monkeypatch):
    vnc = FakeVnc()
    still = save_changes()
    feed(monkeypatch, [still])
    with pytest.raises(modal_alert.ModalUnmeasured, match="could not confirm"):
        modal_alert.dismiss_known(vnc, "/x", [SAVE], snap=save_changes(), timeout=0.2, poll=0)


def test_one_transient_absence_or_empty_dump_does_not_confirm(monkeypatch):
    empty = uidump.Snapshot({"windows": []})
    vnc = FakeVnc()
    feed(monkeypatch, [desktop(), save_changes(), empty, None, save_changes()])
    with pytest.raises(modal_alert.ModalUnmeasured):
        modal_alert.dismiss_known(vnc, "/x", [SAVE], snap=save_changes(), timeout=0.3, poll=0)


def test_offscreen_hidden_button_is_never_chosen():
    snap = save_changes()
    for item in snap.front_window().items:
        if item.text == "Save":
            item.rect.left += 16384
            item.rect.right += 16384
    assert modal_alert.match_known(snap, [SAVE]) is None


def test_a_rule_must_name_text_or_title():
    with pytest.raises(ValueError):
        modal_alert.KnownModal("any-ok", button="OK")
