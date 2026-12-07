"""uidump.wait_window_absent: absence needs consecutive qualifying samples, not one read."""
import pytest

from sse2e import uidump


def snap(*windows):
    return uidump.Snapshot({"windows": [
        {"title": title, "visible": visible, "index": i,
         "contentBounds": {"left": 0, "top": 20, "right": 100, "bottom": 100},
         "structBounds": {"left": 0, "top": 0, "right": 100, "bottom": 100}}
        for i, (title, visible) in enumerate(windows)]})


DESKTOP = ("Desktop", True)
PICKER = ("Color Picker", True)


def feed(monkeypatch, sequence):
    """Serve `sequence` to uidump.snapshot; a None item is an unreadable (timed-out) dump."""
    items = list(sequence)
    served = []

    def fake_snapshot(dump_dir, *, timeout=5.0, poll=0.05):
        item = items.pop(0) if items else items_last[0]
        served.append(item)
        if item is None:
            raise TimeoutError("no dump")
        return item

    items_last = [sequence[-1]]
    monkeypatch.setattr(uidump, "snapshot", fake_snapshot)
    return served


def wait(**kwargs):
    kwargs.setdefault("poll", 0)
    kwargs.setdefault("timeout", 2.0)
    return uidump.wait_window_absent("/nonexistent", "Color Picker", **kwargs)


def test_two_consecutive_absences_are_required(monkeypatch):
    served = feed(monkeypatch, [snap(DESKTOP, PICKER), snap(DESKTOP), snap(DESKTOP)])
    result = wait()
    assert len(served) == 3 and result is served[-1]


def test_a_transient_absence_does_not_certify_closure(monkeypatch):
    # The 2026-10 picker incident: one read missed the window, the next still listed it.
    feed(monkeypatch, [snap(DESKTOP), snap(DESKTOP, PICKER)])
    with pytest.raises(uidump.WindowAbsenceUnproven) as caught:
        wait(timeout=0.2)
    assert caught.value.present
    assert "still listed" in str(caught.value)


def test_empty_or_unreadable_snapshots_are_not_absence(monkeypatch):
    feed(monkeypatch, [snap(), None, snap()])
    with pytest.raises(uidump.WindowAbsenceUnproven) as caught:
        wait(timeout=0.2)
    assert not caught.value.present
    assert "non-empty" in str(caught.value)


def test_an_unqualified_sample_resets_the_streak(monkeypatch):
    served = feed(monkeypatch, [snap(DESKTOP), snap(), snap(DESKTOP), snap(DESKTOP)])
    wait()
    assert len(served) == 4


def test_successor_must_be_present(monkeypatch):
    appearance = ("Appearance", True)
    has_appearance = lambda s: bool(s.find(title="Appearance"))
    feed(monkeypatch, [snap(DESKTOP), snap(DESKTOP)])
    with pytest.raises(uidump.WindowAbsenceUnproven):
        wait(timeout=0.2, successor=has_appearance)
    served = feed(monkeypatch, [snap(appearance), snap(appearance)])
    wait(successor=has_appearance)
    assert len(served) == 2


def test_hidden_window_counts_only_when_requested(monkeypatch):
    hidden = ("Color Picker", False)
    feed(monkeypatch, [snap(DESKTOP, hidden), snap(DESKTOP, hidden)])
    wait()  # the default matches the replaced helpers: invisible is absent
    feed(monkeypatch, [snap(DESKTOP, hidden)])
    with pytest.raises(uidump.WindowAbsenceUnproven):
        wait(timeout=0.2, include_hidden=True)


def test_emulator_exit_stops_the_wait(monkeypatch):
    feed(monkeypatch, [snap(DESKTOP, PICKER)])
    with pytest.raises(uidump.WindowAbsenceUnproven, match="emulator exited"):
        wait(alive=lambda: False)


def test_runner_wrappers_keep_their_acceptance_errors(monkeypatch):
    import run_siliconsheep_install as install
    import run_siliconsheep_optical as optical
    from sse2e import siliconsheep

    class Proc:
        def poll(self):
            return None

    for module, text in ((install, "kept the window"), (optical, "kept the ejected volume")):
        feed(monkeypatch, [snap(DESKTOP), snap(DESKTOP, ("Mac OS 9.2.2", True))])
        with pytest.raises(siliconsheep.AcceptanceError, match=text):
            module.wait_for_window_absent("/nonexistent", Proc(), "Mac OS 9.2.2", timeout=0.2)
        feed(monkeypatch, [snap(DESKTOP), snap(DESKTOP)])
        assert module.wait_for_window_absent("/nonexistent", Proc(), "Mac OS 9.2.2",
                                             timeout=2.0) is not None
