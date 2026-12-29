"""#2519 modes B and C: wrong-document recovery and the self-naming desktop focus.

Offline only. Synthetic snapshots stand in for qualified guest replies; these test the
classification, the recovery guard and the convergence loop, not the guest. The mode C shape
(SimpleText showing 'host523.txt' after an Open of 'guest523.txt') is copied from the retained
receipt /Users/Shared/macemu/dumps/i2519-analysis-20261021/C-guest523-i2559-20261019/.
"""
import json
from pathlib import Path
from types import SimpleNamespace as NS

import pytest

from sse2e import uidump

import run_siliconsheep_shared_folder as stage


def owner(name="Finder", psn=(0, 100)):
    finder = name == "Finder"
    return NS(named=lambda expected: expected == name, psn=psn,
              name_hex=name.encode("mac_roman").hex(),
              type_hex="464e4452" if finder else "4150504c",
              signature_hex="4d414353" if finder else "74747874")


def window(title, role=None, visible=True, window_class="document"):
    return NS(title=title, role=role, visible=visible, window_class=window_class,
                           active=True, is_dialog=False, _d={"ptr": "0x100"})


class Snap:
    def __init__(self, *titles, fg=None, ticks=100, modal=False, dialog=False, front=0):
        self.windows = [window(t, role) for t, role in
                        ((t if isinstance(t, tuple) else (t, None)) for t in titles)]
        self.foreground_process = fg
        self.modal_active = modal
        self.front_window_is_dialog_record = dialog
        self.raw = {"ticks": ticks}
        self.nonce = str(id(self))
        self._front = front

    def find(self, *, title=None, title_contains=None, visible=None, **_):
        return [w for w in self.windows
                if (title is None or w.title == title)
                and (title_contains is None or title_contains in w.title)
                and (visible is None or w.visible == visible)]

    def front_window(self):
        return self.windows[self._front] if self.windows else None

    def render(self):
        return "render:" + ",".join(w.title for w in self.windows)


DESKTOP = ("Desktop", "desktop")
MATCH = {"title": stage.GUEST_NAME}


def finder_unix(ticks=3290):
    return Snap("Unix", DESKTOP, fg=owner(), ticks=ticks)


def viewer(title, ticks=5067, **kw):
    return Snap(title, fg=owner("SimpleText"), ticks=ticks, **kw)


# --- OPEN-WRONG-ITEM classification --------------------------------------------------------

def test_observed_mode_c_is_named_wrong_item_not_owner_changed():
    verdict, reason = uidump.classify_open_failure(
        finder_unix(), viewer(stage.SOURCE_NAME), match=MATCH,
        require_front_window=True, siblings=stage.JOURNEY_DOCUMENTS)
    assert verdict == uidump.OPEN_WRONG_ITEM
    assert "host523.txt" in reason and "SimpleText" in reason


def test_without_siblings_the_classifier_is_unchanged():
    verdict, _ = uidump.classify_open_failure(
        finder_unix(), viewer(stage.SOURCE_NAME), match=MATCH, require_front_window=True)
    assert verdict == uidump.OWNER_CHANGED


@pytest.mark.parametrize("final", [
    viewer(stage.SOURCE_NAME, modal=True),            # a modal is never a wrong item
    viewer(stage.SOURCE_NAME, dialog=True),
    viewer("Untitled 1"),                             # unknown document
    Snap(stage.SOURCE_NAME, fg=None),                 # no qualified owner
    Snap(stage.SOURCE_NAME, fg=owner()),              # sibling but hidden -> see below
])
def test_wrong_item_needs_a_known_visible_front_sibling_and_an_owner(final):
    if final.foreground_process is not None and final.foreground_process.named("Finder"):
        final.windows[0].visible = False
    assert uidump.wrong_item_title(final, match=MATCH, siblings=stage.JOURNEY_DOCUMENTS) is None


def test_target_in_front_is_never_a_wrong_item():
    assert uidump.wrong_item_title(viewer(stage.GUEST_NAME), match=MATCH,
                                   siblings=stage.JOURNEY_DOCUMENTS) is None


def test_primitive_names_wrong_item_in_receipt(monkeypatch, tmp_path):
    """The real qualified single-Open path: still one Open, still a failure, now named."""
    snaps = iter([finder_unix(3290), finder_unix(3290), viewer(stage.SOURCE_NAME, 5067)])
    monkeypatch.setattr(uidump, "snapshot", lambda *a, **k: next(snaps))
    monkeypatch.setattr(uidump, "wait_for_window",
                        lambda *a, **k: (_ for _ in ()).throw(TimeoutError("x")))
    monkeypatch.setattr(uidump.time, "sleep", lambda _: None)
    events = []
    vnc = NS(type_text=lambda text, **k: events.append(("type", text)),
             key=lambda key: events.append(("key", key)),
             capture=lambda path: Path(path).write_bytes(b"png"))
    record = []
    with uidump.foreground_snapshots(), pytest.raises(uidump.FinderOpenTimeout) as error:
        uidump.finder_open_and_wait(vnc, "/unused", stage.GUEST_NAME,
                                    window_title=stage.GUEST_NAME, require_front_window=True,
                                    attempts=3, timeout=10.0, failure_dir=tmp_path,
                                    record=record, siblings=stage.JOURNEY_DOCUMENTS)
    assert events == [("type", stage.GUEST_NAME), ("key", "super-o")]
    receipt = error.value.receipt
    assert receipt["verdict"] == uidump.OPEN_WRONG_ITEM
    assert receipt["wrongItem"] == stage.SOURCE_NAME and receipt["finalOwner"] == "SimpleText"
    assert "verdict=OPEN-WRONG-ITEM" in str(error.value)
    assert json.loads(Path(receipt["receiptPath"]).read_text())["wrongItem"] == stage.SOURCE_NAME


# --- the recovery guard ---------------------------------------------------------------------

def failed(verdict=uidump.OPEN_WRONG_ITEM, owner_name="SimpleText", wrong=stage.SOURCE_NAME):
    return {"target": stage.GUEST_NAME, "outcome": "FAIL", "verdict": verdict,
            "finalOwner": owner_name, "wrongItem": wrong}


def test_recovery_only_for_the_other_journey_document_in_simpletext():
    assert stage.wrong_document_to_recover(failed(), stage.GUEST_NAME) == stage.SOURCE_NAME
    assert stage.wrong_document_to_recover(failed(verdict=uidump.OWNER_CHANGED),
                                           stage.GUEST_NAME) is None
    assert stage.wrong_document_to_recover(failed(owner_name="TeachText"),
                                           stage.GUEST_NAME) is None
    assert stage.wrong_document_to_recover(failed(wrong="Read Me"), stage.GUEST_NAME) is None
    assert stage.wrong_document_to_recover(failed(wrong=stage.GUEST_NAME),
                                           stage.GUEST_NAME) is None
    assert stage.wrong_document_to_recover({"outcome": "PASS"}, stage.GUEST_NAME) is None
    assert stage.wrong_document_to_recover(None, stage.GUEST_NAME) is None


class FakeLedger:
    def __init__(self, outcomes):
        self.entries = []
        self.outcomes = iter(outcomes)
        self.calls = []

    def open(self, vnc, ui, proc, name, *, site, **kwargs):
        self.calls.append((name, site, kwargs))
        outcome = next(self.outcomes)
        if isinstance(outcome, dict):
            self.entries.append(outcome)
            raise stage.siliconsheep.AcceptanceError("did not open")
        self.entries.append({"target": name, "outcome": "PASS"})
        return outcome


def drive_document(monkeypatch, tmp_path, outcomes, *, wrong_bytes=stage.SOURCE_BYTES):
    shared = tmp_path / "shared"
    shared.mkdir()
    (shared / stage.SOURCE_NAME).write_bytes(wrong_bytes)
    (shared / stage.GUEST_NAME).write_bytes(stage.SOURCE_BYTES)
    log = []
    monkeypatch.setattr(stage, "require_unix_owner", lambda ui, **k: log.append("unix-owner"))
    monkeypatch.setattr(stage, "quit_unmodified_viewer",
                        lambda vnc, ui, proc, title: log.append(("quit", title)))
    ledger = FakeLedger(outcomes)
    result = stage.open_journey_document(ledger, None, tmp_path, None, shared,
                                         stage.GUEST_NAME, site="restart-copy")
    return result, ledger, log


def test_wrong_document_is_quit_and_target_reopened_once(monkeypatch, tmp_path, capsys):
    result, ledger, log = drive_document(monkeypatch, tmp_path, [failed(), "opened"])
    assert result == "opened"
    assert log == ["unix-owner", ("quit", stage.SOURCE_NAME), "unix-owner"]
    assert [site for _, site, _ in ledger.calls] == ["restart-copy", "restart-copy-reopen1"]
    assert all(kw["require_front_window"] and kw["window_title"] == stage.GUEST_NAME and
               kw["siblings"] == stage.JOURNEY_DOCUMENTS for _, _, kw in ledger.calls)
    assert ledger.entries[0]["recovery"] == "quit-wrong-document-and-reopen"
    assert "opened 'host523.txt' instead (OPEN-WRONG-ITEM)" in capsys.readouterr().out


def test_second_wrong_document_still_fails(monkeypatch, tmp_path):
    with pytest.raises(stage.siliconsheep.AcceptanceError):
        drive_document(monkeypatch, tmp_path, [failed(), failed()])


@pytest.mark.parametrize("entry", [failed(verdict=uidump.OWNER_CHANGED),
                                   failed(verdict=uidump.OPEN_NOT_ACTED),
                                   failed(wrong="Untitled 1")])
def test_any_other_failure_is_not_recovered(monkeypatch, tmp_path, entry):
    with pytest.raises(stage.siliconsheep.AcceptanceError):
        drive_document(monkeypatch, tmp_path, [entry, "never"])


def test_changed_bytes_of_the_wrong_document_refuse_the_reopen(monkeypatch, tmp_path):
    with pytest.raises(stage.siliconsheep.AcceptanceError, match="changed while it was open"):
        drive_document(monkeypatch, tmp_path, [failed(), "never"], wrong_bytes=b"edited")


# --- desktop focus: self-naming failure and the observation-only extension -------------------

def finder_desktop():
    return NS(foreground_process=owner(), modal_active=False,
              menu_bar=NS(menus=[NS(title="File"), NS(title="Special")]), windows=[],
              raw={"ticks": 1}, render=lambda: "finder desktop")


def clocked(monkeypatch, replies):
    """replies: (seconds, snap-or-None) per snapshot call; None raises TimeoutError."""
    clock = [0.0]
    seq = iter(replies)
    monkeypatch.setattr(stage.time, "monotonic", lambda: clock[0])
    monkeypatch.setattr(stage.time, "sleep", lambda s: clock.__setitem__(0, clock[0] + s))

    def snapshot(*a, timeout):
        seconds, snap = next(seq)
        clock[0] += min(seconds, timeout)
        if snap is None or seconds > timeout:
            raise TimeoutError("no owned reply")
        return snap
    monkeypatch.setattr(stage.uidump, "snapshot", snapshot)
    return clock


def test_wanted_state_answering_slowly_gets_one_observation_only_extension(monkeypatch, capsys):
    clocked(monkeypatch, [(15.0, finder_desktop()), (15.0, finder_desktop()),
                          (15.0, finder_desktop()), (15.0, finder_desktop())])
    vnc = NS()  # any input attempt would raise AttributeError
    stage.finder_focus_desktop(vnc, Path("/tmp/ui"), NS(poll=lambda: None), site="restart-focus")
    assert "restart-focus: Finder seen on an empty desktop 2/3" in capsys.readouterr().out


def test_no_extension_when_finder_was_never_seen(monkeypatch, tmp_path):
    clocked(monkeypatch, [(40.0, None)])
    with pytest.raises(stage.siliconsheep.AcceptanceError) as error:
        stage.finder_focus_desktop(NS(capture=lambda p: Path(p).write_bytes(b"png")),
                                   Path("/tmp/ui"), NS(poll=lambda: None),
                                   failure_dir=tmp_path, site="restart-focus")
    text = str(error.value)
    assert text.startswith("Finder baseline windows did not close before desktop navigation")
    assert "verdict=FOCUS-UNMEASURED" in text and "extended=False" in text
    receipt = json.loads((tmp_path / "focus-failure-01-restart-focus.json").read_text())
    assert receipt["verdict"] == stage.FOCUS_UNMEASURED and receipt["rounds"][0]["state"] == "no-reply"
    assert (tmp_path / "focus-failure-01-restart-focus.png").read_bytes() == b"png"


def test_contradiction_during_extension_fails_without_input(monkeypatch):
    utility = NS(foreground_process=owner("Control Strip"), modal_active=False,
                 menu_bar=NS(menus=[NS(title="Utility")]), windows=[], raw={"ticks": 2},
                 render=lambda: "utility")
    clocked(monkeypatch, [(15.0, finder_desktop()), (15.0, finder_desktop()),
                          (15.0, None), (1.0, utility)])
    with pytest.raises(stage.siliconsheep.AcceptanceError) as error:
        stage.finder_focus_desktop(NS(), Path("/tmp/ui"), NS(poll=lambda: None))
    assert "verdict=FOCUS-FOREIGN-OWNER" in str(error.value)
    assert "'Control Strip'" in str(error.value) and "extended=True" in str(error.value)


@pytest.mark.parametrize("trail,verdict", [
    ([], stage.FOCUS_UNMEASURED),
    ([{"state": "no-reply"}, {"state": "late"}], stage.FOCUS_UNMEASURED),
    ([{"state": "not-finder"}, {"state": "finder-clear"}], stage.FOCUS_UNCONFIRMED),
    ([{"state": "finder-clear"}, {"state": "finder-windows", "visible": ["Unix"]}],
     stage.FOCUS_WINDOWS_REMAIN),
    ([{"state": "finder-clear"}, {"state": "not-finder", "owner": "X", "menus": []},
      {"state": "no-reply"}], stage.FOCUS_FOREIGN_OWNER),
])
def test_focus_classifier_keys_on_the_last_measured_round(trail, verdict):
    assert stage.classify_focus_failure(trail)[0] == verdict
