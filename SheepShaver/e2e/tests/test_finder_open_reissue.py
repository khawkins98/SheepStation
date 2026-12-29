"""#2519: self-naming Finder open failures and the guarded container re-issue.

Offline only. Synthetic snapshots stand in for qualified guest replies; they test the
classifier, the re-issue guard and the receipts, not the guest.
"""
import json
from types import SimpleNamespace

import pytest

from sse2e import uidump

import run_siliconsheep_shared_folder as stage


def owner(name="Finder", psn=(0, 100), type_hex="464e4452", signature_hex="4d414353"):
    return SimpleNamespace(named=lambda expected: expected == name, psn=psn,
                           name_hex=name.encode("mac_roman").hex(),
                           type_hex=type_hex, signature_hex=signature_hex)


def window(title, role=None, visible=True, window_class="document"):
    return SimpleNamespace(title=title, role=role, visible=visible, window_class=window_class,
                           active=True, is_dialog=False, _d={"ptr": "0x100"})


DESKTOP = ("Desktop", "desktop")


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


def desktop(ticks=100, fg="finder"):
    return Snap(DESKTOP, fg=owner() if fg == "finder" else fg, ticks=ticks)


def unix(ticks=200, front=0, extra=None, fg="finder"):
    titles = [("Unix", None)] + ([extra] if extra else []) + [DESKTOP]
    return Snap(*titles, fg=owner() if fg == "finder" else fg, ticks=ticks, front=front)


MATCH = {"title": "Unix"}


# --- classifier ----------------------------------------------------------------------------

def test_classifier_names_not_acted_when_finder_still_owns_only_the_desktop():
    verdict, _ = uidump.classify_open_failure(desktop(), desktop(ticks=500), match=MATCH)
    assert verdict == uidump.OPEN_NOT_ACTED


def test_classifier_names_slow_when_target_arrived_after_the_budget():
    verdict, _ = uidump.classify_open_failure(desktop(), unix(), match=MATCH)
    assert verdict == uidump.OPEN_SLOW


@pytest.mark.parametrize("final", [
    Snap(DESKTOP, fg=owner("SimpleText", type_hex="4150504c", signature_hex="74747874")),
    Snap(DESKTOP, fg=owner(), modal=True),
    Snap(DESKTOP, fg=owner(), dialog=True),
    Snap(DESKTOP, fg=owner(psn=(0, 999))),
])
def test_classifier_names_owner_changed(final):
    verdict, _ = uidump.classify_open_failure(desktop(), final, match=MATCH)
    assert verdict == uidump.OWNER_CHANGED


def test_classifier_does_not_call_a_different_window_not_acted():
    final = Snap(("Users", None), DESKTOP, fg=owner())
    verdict, reason = uidump.classify_open_failure(desktop(), final, match=MATCH)
    assert verdict == uidump.OPEN_OTHER_WINDOW and "Users" in reason


@pytest.mark.parametrize("final", [None, Snap(DESKTOP, fg=None)])
def test_classifier_refuses_to_guess_without_a_qualified_owner(final):
    verdict, _ = uidump.classify_open_failure(desktop(), final, match=MATCH)
    assert verdict == uidump.OPEN_UNMEASURED


def test_desktop_only_is_strict():
    assert uidump.finder_desktop_only(desktop())
    assert not uidump.finder_desktop_only(Snap(("Desktop", None), fg=owner()))  # role unknown
    assert not uidump.finder_desktop_only(Snap(DESKTOP, ("x", None), fg=owner()))
    hidden = desktop()
    hidden.windows.append(window("Hidden", visible=False))
    assert not uidump.finder_desktop_only(hidden)


# --- the re-issue guard --------------------------------------------------------------------

class Input:
    def __init__(self):
        self.events = []

    def type_text(self, text, **kwargs):
        self.events.append(("type", text))

    def key(self, key):
        self.events.append(("key", key))

    def capture(self, path):
        self.events.append(("capture", path))
        open(path, "wb").write(b"png")


OPEN = [("type", "Unix"), ("key", "super-o")]
REISSUE = [("key", "esc")] + OPEN


def drive(monkeypatch, snapshots, waits, *, reissue=2, failure_dir=None, record=None):
    """snapshots: successive fresh snapshot() replies; waits: successive wait_for_window
    outcomes (a Snap, or None for a timeout)."""
    # Include the second, nonce-distinct owner sample immediately before dispatch.
    replies = []
    for sample in snapshots:
        replies.append(sample)
        if uidump.finder_desktop_only(sample):
            replies.append(desktop(sample.raw["ticks"]))
    snaps, outcomes = iter(replies), iter(waits)
    monkeypatch.setattr(uidump, "snapshot", lambda *a, **k: next(snaps))

    def wait(*a, **k):
        got = next(outcomes)
        if got is None:
            raise TimeoutError("no window")
        return got

    monkeypatch.setattr(uidump, "wait_for_window", wait)
    monkeypatch.setattr(uidump.time, "sleep", lambda _: None)
    vnc = Input()
    with uidump.foreground_snapshots():
        result = uidump.finder_open_and_wait(
            vnc, "/unused", "Unix", attempts=3, timeout=10.0, failure_dir=failure_dir,
            record=record, container_reissue=reissue)
    return vnc, result


def test_reissue_only_from_qualified_finder_desktop_only_then_pass(monkeypatch):
    record = []
    target = unix()
    vnc, result = drive(monkeypatch, [desktop(10), desktop(20)], [None, target], record=record)
    assert result is target
    assert vnc.events == OPEN + REISSUE
    issues = record[0]["issues"]
    assert record[0]["outcome"] == "PASS"
    assert [i["outcome"] for i in issues] == ["REISSUE", "PASS"]
    assert issues[0]["state"] == uidump.OPEN_NOT_ACTED and issues[0]["observedTicks"] == 20
    assert stage.describe_open(record[0]) == (
        "shared-folder: open 'Unix' succeeded on retry 1/2 (OPEN-NOT-ACTED then PASS)")


def test_no_reissue_needed_prints_nothing(monkeypatch):
    record = []
    vnc, _ = drive(monkeypatch, [desktop()], [unix()], record=record)
    assert vnc.events == OPEN and stage.describe_open(record[0]) is None


@pytest.mark.parametrize("state", [
    Snap(DESKTOP, fg=owner("SimpleText", type_hex="4150504c", signature_hex="74747874")),
    Snap(DESKTOP, fg=owner(), modal=True),
    Snap(("Users", None), DESKTOP, fg=owner()),
    Snap(DESKTOP, fg=None),
])
def test_any_other_state_fails_immediately_without_more_input(monkeypatch, state, tmp_path):
    record = []
    with pytest.raises(uidump.FinderOpenTimeout) as error:
        drive(monkeypatch, [desktop(), state], [None], failure_dir=tmp_path, record=record)
    assert error.value.receipt["verdict"] != uidump.OPEN_NOT_ACTED
    assert record[-1]["issues"][0]["outcome"] == "FAIL"


def test_failure_after_eligible_state_still_never_exceeds_two_reissues(monkeypatch, tmp_path):
    record = []
    vnc = None
    with pytest.raises(uidump.FinderOpenTimeout) as error:
        drive(monkeypatch, [desktop(1), desktop(2), desktop(3), desktop(4)],
              [None, None, None], failure_dir=tmp_path, record=record)
    receipt = error.value.receipt
    assert receipt["verdict"] == uidump.OPEN_NOT_ACTED
    assert [i["outcome"] for i in receipt["issues"]] == ["REISSUE", "REISSUE", "FAIL"]
    assert receipt["preSendTicks"] == 3 and receipt["giveUpTicks"] == 4
    assert "verdict=OPEN-NOT-ACTED" in str(error.value)
    assert "2/2 re-issues" in str(error.value)


def test_reissue_count_is_capped(monkeypatch):
    for bad in (3, -1):
        with pytest.raises(ValueError):
            drive(monkeypatch, [desktop()], [unix()], reissue=bad)


def test_reissue_refuses_document_opens_and_unqualified_navigation():
    with uidump.foreground_snapshots(), pytest.raises(ValueError):
        uidump.finder_open_and_wait(Input(), "/unused", "doc", require_front_window=True,
                                    container_reissue=1)
    with uidump.foreground_snapshots(), pytest.raises(ValueError):
        uidump.finder_open_and_wait(Input(), "/unused", "doc", title_contains="doc",
                                    container_reissue=1)
    with pytest.raises(ValueError):
        uidump.finder_open_and_wait(Input(), "/unused", "Unix", container_reissue=1)


def test_late_window_in_the_guard_snapshot_ends_the_loop_without_input(monkeypatch):
    record = []
    late = unix(ticks=30)
    vnc, result = drive(monkeypatch, [desktop(), late], [None], record=record)
    assert result is late and vnc.events == OPEN
    assert record[0]["issues"][0]["outcome"] == "LATE-PASS"


def test_reissued_pass_with_something_else_in_front_fails(monkeypatch, tmp_path):
    shifted = unix(front=1, extra=("host523.txt", None))
    with pytest.raises(uidump.FinderOpenTimeout) as error:
        drive(monkeypatch, [desktop(), desktop()], [None, shifted], failure_dir=tmp_path)
    assert error.value.receipt["verdict"] == uidump.OWNER_CHANGED


def test_pre_send_owner_refusal_is_unchanged(monkeypatch):
    stranger = Snap(DESKTOP, fg=owner("SimpleText", type_hex="4150504c"))
    with pytest.raises(AssertionError, match="keyboard owner"):
        drive(monkeypatch, [stranger], [])


# --- receipts and the default path ---------------------------------------------------------

def test_failure_writes_screenshot_snapshot_and_receipt(monkeypatch, tmp_path):
    with pytest.raises(uidump.FinderOpenTimeout) as error:
        drive(monkeypatch, [desktop(7), desktop(8), desktop(9)], [None, None], reissue=1,
              failure_dir=tmp_path)
    files = error.value.receipt["artifacts"]
    receipt = json.loads((tmp_path / "open-failure-01-Unix.json").read_text())
    assert (tmp_path / "open-failure-01-Unix.png").read_bytes() == b"png"
    assert (tmp_path / "open-failure-01-Unix.txt").read_text().startswith("render:")
    assert receipt["verdict"] == uidump.OPEN_NOT_ACTED and files["screenshot"].endswith(".png")
    assert receipt["preSendTicks"] == 8 and receipt["giveUpTicks"] == 9


def test_default_path_keeps_one_open_and_names_the_failure(monkeypatch):
    """No opt-ins: qualified navigation still sends exactly one Open, still raises a
    TimeoutError, and now names the verdict and ticks without writing anything."""
    snaps = iter([desktop(40), desktop(40), desktop(41)])
    monkeypatch.setattr(uidump, "snapshot", lambda *a, **k: next(snaps))
    monkeypatch.setattr(uidump, "wait_for_window",
                        lambda *a, **k: (_ for _ in ()).throw(TimeoutError("x")))
    monkeypatch.setattr(uidump.time, "sleep", lambda _: None)
    vnc = Input()
    with uidump.foreground_snapshots(), pytest.raises(TimeoutError) as error:
        uidump.finder_open_and_wait(vnc, "/unused", "Unix", attempts=3, timeout=10.0)
    assert vnc.events == OPEN
    text = str(error.value)
    assert "after 3 observation attempts (Open sent=True)" in text
    assert "verdict=OPEN-NOT-ACTED" in text and "pre-send=40 give-up=41" in text


def test_ledger_persists_failures_and_passes(monkeypatch, tmp_path):
    def fake_open(vnc, ui, proc, name, *, failure_dir, record, **kwargs):
        if name == "bad":
            record.append({"target": name, "outcome": "FAIL", "issues": [{"outcome": "FAIL"}]})
            raise stage.siliconsheep.AcceptanceError("no")
        record.append({"target": name, "outcome": "PASS", "issues": [
            {"state": uidump.OPEN_NOT_ACTED, "outcome": "REISSUE"}, {"outcome": "PASS"}]})
        return "snap"

    monkeypatch.setattr(stage.installer, "finder_open_and_wait", fake_open)
    ledger = stage.OpenLedger(tmp_path)
    assert ledger.open(None, tmp_path, None, "Unix", site="first-boot-open") == "snap"
    with pytest.raises(stage.siliconsheep.AcceptanceError):
        ledger.open(None, tmp_path, None, "bad", site="restart-open")
    saved = json.loads((tmp_path / "open-attempts.json").read_text())
    assert [(e["target"], e["site"], e["outcome"]) for e in saved] == [
        ("Unix", "first-boot-open", "PASS"), ("bad", "restart-open", "FAIL")]


def test_stage_overlays_arm_the_key_trace():
    overlays = stage.stage_overlays(stage.Path("/ui"))
    assert overlays["NS_ADB_KEY_TRACE"] == "1"
    assert overlays["NS_UI_FOREGROUND_SNAPSHOT"] == "1" and overlays["NS_UI_DUMP_DIR"] == "/ui"
